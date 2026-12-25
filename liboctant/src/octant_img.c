#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "octant_img.h"

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <float.h>
#include <time.h>
#include <errno.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>
  #include <fcntl.h>
  #include <signal.h>
  #include <sys/ioctl.h>
  #include <sys/wait.h>
#endif

/* ---------------------------------------------------------------------------
 * Tunables
 * --------------------------------------------------------------------------- */

#define STILL_WORK_SCALE 4
#define VIDEO_WORK_SCALE 2
#define DITHER_AMP 20.0f
#define LINE_MIN_RESPONSE 12.0
#define LIGHT_LINE_MIN_RESPONSE 24.0

#define COLOR_CLUSTERS 10
#define MIN_LIGHTNESS_GAP 28.0f
#define ANSI16_MIN_CHROMA 28.0f

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440
#endif

/* ---------------------------------------------------------------------------
 * Dynamic byte buffer & string helpers
 * --------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} ByteBuf;

static int bytebuf_reserve(ByteBuf *b, size_t extra) {
    if (extra > SIZE_MAX - b->len) return -1;
    size_t needed = b->len + extra;
    if (needed <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < needed) {
        if (ncap > SIZE_MAX / 2) {
            ncap = needed;
            break;
        }
        ncap *= 2;
    }
    uint8_t *p = (uint8_t *)realloc(b->data, ncap);
    if (!p) return -1;
    b->data = p;
    b->cap = ncap;
    return 0;
}

static int bytebuf_append(ByteBuf *b, const void *src, size_t n) {
    if (n == 0) return 0;
    if (bytebuf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int bytebuf_push_u8(ByteBuf *b, uint8_t v) {
    return bytebuf_append(b, &v, 1);
}

static int bytebuf_printf(ByteBuf *b, const char *fmt, ...) {
    va_list args, args2;
    va_start(args, fmt);
    va_copy(args2, args);
    int needed = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (needed < 0) {
        va_end(args2);
        return -1;
    }
    if (bytebuf_reserve(b, (size_t)needed + 1) != 0) {
        va_end(args2);
        return -1;
    }
    vsnprintf((char *)(b->data + b->len), (size_t)needed + 1, fmt, args2);
    va_end(args2);
    b->len += (size_t)needed;
    return 0;
}

static int read_entire_file(const char *path, ByteBuf *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz > 0) {
            if (bytebuf_reserve(out, (size_t)sz + 1) != 0) {
                fclose(f);
                return -1;
            }
        }
        rewind(f);
    }
    uint8_t chunk[8192];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0) {
            if (bytebuf_append(out, chunk, n) != 0) {
                fclose(f);
                return -1;
            }
        }
        if (n < sizeof(chunk)) {
            if (ferror(f)) {
                fclose(f);
                return -1;
            }
            break;
        }
    }
    fclose(f);
    return 0;
}

static int utf8_encode(uint32_t cp, char out[5]) {
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        out[1] = '\0';
        return 1;
    } else if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = '\0';
        return 2;
    } else if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        out[3] = '\0';
        return 3;
    } else if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        out[4] = '\0';
        return 4;
    }
    out[0] = ' ';
    out[1] = '\0';
    return 1;
}

static int str_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (tolower(ca) != tolower(cb)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int str_contains_ci(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static int has_prefix(const uint8_t *d, size_t len, const uint8_t *pfx, size_t plen) {
    if (len < plen) return 0;
    return memcmp(d, pfx, plen) == 0;
}

/* ---------------------------------------------------------------------------
 * Pure-C99 Image / CV Primitives
 * --------------------------------------------------------------------------- */

typedef struct {
    size_t w;
    size_t h;
    uint8_t *data;
} GrayBuf;

typedef struct {
    size_t w;
    size_t h;
    uint8_t *data;
} RgbImage;

static void graybuf_init(GrayBuf *g) {
    g->w = 0;
    g->h = 0;
    g->data = NULL;
}

static void graybuf_free(GrayBuf *g) {
    free(g->data);
    g->data = NULL;
    g->w = 0;
    g->h = 0;
}

static int graybuf_zeros(GrayBuf *g, size_t w, size_t h) {
    g->w = 0;
    g->h = 0;
    g->data = NULL;
    if (w == 0 || h == 0 || w > SIZE_MAX / h) return -1;
    size_t n = w * h;
    uint8_t *p = (uint8_t *)calloc(n, 1);
    if (!p) return -1;
    g->w = w;
    g->h = h;
    g->data = p;
    return 0;
}

static void rgb_image_init(RgbImage *img) {
    img->w = 0;
    img->h = 0;
    img->data = NULL;
}

static void rgb_image_free(RgbImage *img) {
    free(img->data);
    img->data = NULL;
    img->w = 0;
    img->h = 0;
}

static int rgb_image_alloc(RgbImage *img, size_t w, size_t h, int zero_init) {
    img->w = 0;
    img->h = 0;
    img->data = NULL;
    if (w == 0 || h == 0 || w > SIZE_MAX / h || (w * h) > SIZE_MAX / 3) return -1;
    size_t n = w * h * 3;
    uint8_t *p = zero_init ? (uint8_t *)calloc(n, 1) : (uint8_t *)malloc(n);
    if (!p) return -1;
    img->w = w;
    img->h = h;
    img->data = p;
    return 0;
}

static inline uint8_t gray_get(const GrayBuf *g, size_t x, size_t y) {
    return g->data[y * g->w + x];
}

static inline void gray_set(GrayBuf *g, size_t x, size_t y, uint8_t v) {
    g->data[y * g->w + x] = v;
}

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static size_t max_size(size_t a, size_t b) { return a > b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }
static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float clamp_f32(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double clamp_f64(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int resize_area_rgb(const uint8_t *src, size_t sw, size_t sh, size_t dw, size_t dh, RgbImage *out) {
    if (rgb_image_alloc(out, dw, dh, 1) != 0) return -1;
    double sx_scale = (double)sw / (double)dw;
    double sy_scale = (double)sh / (double)dh;

    for (size_t dy = 0; dy < dh; dy++) {
        double y0 = (double)dy * sy_scale;
        double y1 = (double)(dy + 1) * sy_scale;
        size_t iy0 = min_size((size_t)floor(y0), sh - 1);
        size_t iy1 = min_size((size_t)ceil(y1), sh);

        for (size_t dx = 0; dx < dw; dx++) {
            double x0 = (double)dx * sx_scale;
            double x1 = (double)(dx + 1) * sx_scale;
            size_t ix0 = min_size((size_t)floor(x0), sw - 1);
            size_t ix1 = min_size((size_t)ceil(x1), sw);

            double acc[3] = {0.0, 0.0, 0.0};
            double wsum = 0.0;

            for (size_t sy = iy0; sy < iy1; sy++) {
                double top_bound = y1 < (double)(sy + 1) ? y1 : (double)(sy + 1);
                double bot_bound = y0 > (double)sy ? y0 : (double)sy;
                double wy = top_bound - bot_bound;
                if (wy < 0.0) wy = 0.0;
                if (wy == 0.0) continue;
                size_t row = sy * sw;
                for (size_t sx = ix0; sx < ix1; sx++) {
                    double right_bound = x1 < (double)(sx + 1) ? x1 : (double)(sx + 1);
                    double left_bound = x0 > (double)sx ? x0 : (double)sx;
                    double wx = right_bound - left_bound;
                    if (wx < 0.0) wx = 0.0;
                    double w = wx * wy;
                    if (w == 0.0) continue;
                    size_t idx = (row + sx) * 3;
                    acc[0] += (double)src[idx] * w;
                    acc[1] += (double)src[idx + 1] * w;
                    acc[2] += (double)src[idx + 2] * w;
                    wsum += w;
                }
            }

            size_t o = (dy * dw + dx) * 3;
            if (wsum > 0.0) {
                out->data[o]     = (uint8_t)clamp_f64(round(acc[0] / wsum), 0.0, 255.0);
                out->data[o + 1] = (uint8_t)clamp_f64(round(acc[1] / wsum), 0.0, 255.0);
                out->data[o + 2] = (uint8_t)clamp_f64(round(acc[2] / wsum), 0.0, 255.0);
            }
        }
    }
    return 0;
}

static int resize_area_gray(const GrayBuf *src, size_t dw, size_t dh, GrayBuf *out) {
    if (graybuf_zeros(out, dw, dh) != 0) return -1;
    double sx_scale = (double)src->w / (double)dw;
    double sy_scale = (double)src->h / (double)dh;

    for (size_t dy = 0; dy < dh; dy++) {
        double y0 = (double)dy * sy_scale;
        double y1 = (double)(dy + 1) * sy_scale;
        size_t iy0 = min_size((size_t)floor(y0), src->h - 1);
        size_t iy1 = min_size((size_t)ceil(y1), src->h);

        for (size_t dx = 0; dx < dw; dx++) {
            double x0 = (double)dx * sx_scale;
            double x1 = (double)(dx + 1) * sx_scale;
            size_t ix0 = min_size((size_t)floor(x0), src->w - 1);
            size_t ix1 = min_size((size_t)ceil(x1), src->w);

            double acc = 0.0;
            double wsum = 0.0;

            for (size_t sy = iy0; sy < iy1; sy++) {
                double top_bound = y1 < (double)(sy + 1) ? y1 : (double)(sy + 1);
                double bot_bound = y0 > (double)sy ? y0 : (double)sy;
                double wy = top_bound - bot_bound;
                if (wy < 0.0) wy = 0.0;
                if (wy == 0.0) continue;
                size_t row = sy * src->w;
                for (size_t sx = ix0; sx < ix1; sx++) {
                    double right_bound = x1 < (double)(sx + 1) ? x1 : (double)(sx + 1);
                    double left_bound = x0 > (double)sx ? x0 : (double)sx;
                    double wx = right_bound - left_bound;
                    if (wx < 0.0) wx = 0.0;
                    double w = wx * wy;
                    acc += (double)src->data[row + sx] * w;
                    wsum += w;
                }
            }

            if (wsum > 0.0) {
                gray_set(out, dx, dy, (uint8_t)clamp_f64(round(acc / wsum), 0.0, 255.0));
            }
        }
    }
    return 0;
}

static int rgb_to_gray(const uint8_t *rgb, size_t w, size_t h, GrayBuf *out) {
    if (graybuf_zeros(out, w, h) != 0) return -1;
    size_t n = w * h;
    for (size_t i = 0; i < n; i++) {
        float r = (float)rgb[i * 3];
        float g = (float)rgb[i * 3 + 1];
        float b = (float)rgb[i * 3 + 2];
        float v = roundf(0.299f * r + 0.587f * g + 0.114f * b);
        out->data[i] = (uint8_t)clamp_f32(v, 0.0f, 255.0f);
    }
    return 0;
}

static int clahe_8x8(const GrayBuf *src, float clip_limit, GrayBuf *out) {
    const size_t tiles_x = 8;
    const size_t tiles_y = 8;
    size_t w = src->w;
    size_t h = src->h;

    uint8_t (*cdfs)[256] = (uint8_t (*)[256])malloc(tiles_x * tiles_y * sizeof(uint8_t[256]));
    if (!cdfs) return -1;

    for (size_t ty = 0; ty < tiles_y; ty++) {
        size_t y0 = ty * h / tiles_y;
        size_t y1 = min_size(max_size((ty + 1) * h / tiles_y, y0 + 1), h);
        for (size_t tx = 0; tx < tiles_x; tx++) {
            size_t x0 = tx * w / tiles_x;
            size_t x1 = min_size(max_size((tx + 1) * w / tiles_x, x0 + 1), w);

            uint32_t hist[256];
            memset(hist, 0, sizeof(hist));
            uint32_t area = (uint32_t)((x1 - x0) * (y1 - y0));
            for (size_t y = y0; y < y1; y++) {
                for (size_t x = x0; x < x1; x++) {
                    hist[gray_get(src, x, y)] += 1;
                }
            }

            uint32_t limit = (uint32_t)roundf(clip_limit * (float)area / 256.0f);
            if (limit < 1) limit = 1;
            uint32_t excess = 0;
            for (size_t i = 0; i < 256; i++) {
                if (hist[i] > limit) {
                    excess += hist[i] - limit;
                    hist[i] = limit;
                }
            }
            uint32_t redist = excess / 256;
            size_t rem = (size_t)(excess % 256);
            for (size_t i = 0; i < 256; i++) {
                hist[i] += redist + (i < rem ? 1u : 0u);
            }

            uint32_t acc = 0;
            uint8_t *cdf = cdfs[ty * tiles_x + tx];
            for (size_t i = 0; i < 256; i++) {
                acc += hist[i];
                float val = roundf(((float)acc * 255.0f) / (float)area);
                cdf[i] = (uint8_t)clamp_f32(val, 0.0f, 255.0f);
            }
        }
    }

    if (graybuf_zeros(out, w, h) != 0) {
        free(cdfs);
        return -1;
    }

    for (size_t y = 0; y < h; y++) {
        float fy = ((float)y + 0.5f) * (float)tiles_y / (float)h - 0.5f;
        int ty0_i = clamp_int((int)floorf(fy), 0, (int)tiles_y - 1);
        size_t ty0 = (size_t)ty0_i;
        size_t ty1 = min_size(ty0 + 1, tiles_y - 1);
        float wy = clamp_f32(fy - (float)ty0_i, 0.0f, 1.0f);

        for (size_t x = 0; x < w; x++) {
            float fx = ((float)x + 0.5f) * (float)tiles_x / (float)w - 0.5f;
            int tx0_i = clamp_int((int)floorf(fx), 0, (int)tiles_x - 1);
            size_t tx0 = (size_t)tx0_i;
            size_t tx1 = min_size(tx0 + 1, tiles_x - 1);
            float wx = clamp_f32(fx - (float)tx0_i, 0.0f, 1.0f);

            size_t v = gray_get(src, x, y);
            float c00 = (float)cdfs[ty0 * tiles_x + tx0][v];
            float c10 = (float)cdfs[ty0 * tiles_x + tx1][v];
            float c01 = (float)cdfs[ty1 * tiles_x + tx0][v];
            float c11 = (float)cdfs[ty1 * tiles_x + tx1][v];

            float top = c00 * (1.0f - wx) + c10 * wx;
            float bot = c01 * (1.0f - wx) + c11 * wx;
            float final_v = roundf(top * (1.0f - wy) + bot * wy);
            gray_set(out, x, y, (uint8_t)clamp_f32(final_v, 0.0f, 255.0f));
        }
    }

    free(cdfs);
    return 0;
}

static inline size_t reflect101(ptrdiff_t i, size_t len) {
    if (len <= 1) return 0;
    ptrdiff_t idx = i;
    ptrdiff_t n = (ptrdiff_t)len;
    while (idx < 0 || idx >= n) {
        if (idx < 0) idx = -idx;
        if (idx >= n) idx = 2 * n - 2 - idx;
    }
    return (size_t)idx;
}

static int gaussian_blur(const GrayBuf *src, double sigma, GrayBuf *out) {
    int radius = max_int((int)ceil(sigma * 3.0), 1);
    size_t ksize = (size_t)(radius * 2 + 1);
    float *kernel = (float *)malloc(ksize * sizeof(float));
    float *tmp = (float *)malloc(src->w * src->h * sizeof(float));
    if (!kernel || !tmp) {
        free(kernel);
        free(tmp);
        return -1;
    }

    float sum = 0.0f;
    double denom = 2.0 * sigma * sigma;
    for (int i = -radius; i <= radius; i++) {
        float v = (float)exp(-(double)(i * i) / denom);
        kernel[i + radius] = v;
        sum += v;
    }
    for (size_t i = 0; i < ksize; i++) {
        kernel[i] /= sum;
    }

    for (size_t y = 0; y < src->h; y++) {
        size_t row = y * src->w;
        for (size_t x = 0; x < src->w; x++) {
            float acc = 0.0f;
            for (int k = -radius; k <= radius; k++) {
                size_t sx = reflect101((ptrdiff_t)x + k, src->w);
                acc += (float)src->data[row + sx] * kernel[k + radius];
            }
            tmp[row + x] = acc;
        }
    }

    if (graybuf_zeros(out, src->w, src->h) != 0) {
        free(kernel);
        free(tmp);
        return -1;
    }

    for (size_t y = 0; y < src->h; y++) {
        for (size_t x = 0; x < src->w; x++) {
            float acc = 0.0f;
            for (int k = -radius; k <= radius; k++) {
                size_t sy = reflect101((ptrdiff_t)y + k, src->h);
                acc += tmp[sy * src->w + x] * kernel[k + radius];
            }
            gray_set(out, x, y, (uint8_t)clamp_f32(roundf(acc), 0.0f, 255.0f));
        }
    }

    free(kernel);
    free(tmp);
    return 0;
}

static int morph_cross_3x3(const GrayBuf *src, bool dilate, GrayBuf *out) {
    if (graybuf_zeros(out, src->w, src->h) != 0) return -1;
    static const int offsets[5][2] = {
        {0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}
    };
    for (size_t y = 0; y < src->h; y++) {
        for (size_t x = 0; x < src->w; x++) {
            uint8_t best = dilate ? 0u : 255u;
            for (int i = 0; i < 5; i++) {
                ptrdiff_t nx = (ptrdiff_t)x + offsets[i][0];
                ptrdiff_t ny = (ptrdiff_t)y + offsets[i][1];
                if (nx >= 0 && nx < (ptrdiff_t)src->w && ny >= 0 && ny < (ptrdiff_t)src->h) {
                    uint8_t v = gray_get(src, (size_t)nx, (size_t)ny);
                    if (dilate) {
                        if (v > best) best = v;
                    } else {
                        if (v < best) best = v;
                    }
                }
            }
            gray_set(out, x, y, best);
        }
    }
    return 0;
}

static int morph_blackhat_3x3(const GrayBuf *src, GrayBuf *out) {
    GrayBuf d1, closed;
    graybuf_init(&d1);
    graybuf_init(&closed);
    if (morph_cross_3x3(src, true, &d1) != 0) return -1;
    if (morph_cross_3x3(&d1, false, &closed) != 0) {
        graybuf_free(&d1);
        return -1;
    }
    graybuf_free(&d1);
    if (graybuf_zeros(out, src->w, src->h) != 0) {
        graybuf_free(&closed);
        return -1;
    }
    size_t n = src->w * src->h;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = closed.data[i];
        uint8_t s = src->data[i];
        out->data[i] = (c > s) ? (uint8_t)(c - s) : 0u;
    }
    graybuf_free(&closed);
    return 0;
}

static int morph_tophat_3x3(const GrayBuf *src, GrayBuf *out) {
    GrayBuf e1, opened;
    graybuf_init(&e1);
    graybuf_init(&opened);
    if (morph_cross_3x3(src, false, &e1) != 0) return -1;
    if (morph_cross_3x3(&e1, true, &opened) != 0) {
        graybuf_free(&e1);
        return -1;
    }
    graybuf_free(&e1);
    if (graybuf_zeros(out, src->w, src->h) != 0) {
        graybuf_free(&opened);
        return -1;
    }
    size_t n = src->w * src->h;
    for (size_t i = 0; i < n; i++) {
        uint8_t s = src->data[i];
        uint8_t o = opened.data[i];
        out->data[i] = (s > o) ? (uint8_t)(s - o) : 0u;
    }
    graybuf_free(&opened);
    return 0;
}

static double otsu_threshold(const GrayBuf *src) {
    uint64_t hist[256];
    memset(hist, 0, sizeof(hist));
    size_t n = src->w * src->h;
    for (size_t i = 0; i < n; i++) {
        hist[src->data[i]] += 1;
    }
    double total = (double)n;
    if (total == 0.0) return 0.0;

    double sum_all = 0.0;
    for (size_t i = 0; i < 256; i++) {
        sum_all += (double)i * (double)hist[i];
    }

    double w_b = 0.0;
    double sum_b = 0.0;
    double max_var = -1.0;
    size_t best_t = 0;

    for (size_t t = 0; t < 256; t++) {
        w_b += (double)hist[t];
        if (w_b == 0.0) continue;
        double w_f = total - w_b;
        if (w_f == 0.0) break;
        sum_b += (double)t * (double)hist[t];
        double m_b = sum_b / w_b;
        double m_f = (sum_all - sum_b) / w_f;
        double diff = m_b - m_f;
        double var = w_b * w_f * diff * diff;
        if (var > max_var) {
            max_var = var;
            best_t = t;
        }
    }
    return (double)best_t;
}

static int threshold_binary(const GrayBuf *src, double thresh, GrayBuf *out) {
    uint8_t t = (uint8_t)floor(thresh);
    if (graybuf_zeros(out, src->w, src->h) != 0) return -1;
    size_t n = src->w * src->h;
    for (size_t i = 0; i < n; i++) {
        if (src->data[i] > t) out->data[i] = 255;
    }
    return 0;
}

static uint8_t *keep_coherent_strokes(const GrayBuf *mask, int min_area, int min_span) {
    size_t w = mask->w;
    size_t h = mask->h;
    if (w == 0 || h == 0 || w > SIZE_MAX / h) return NULL;
    size_t n = w * h;

    uint8_t *visited = (uint8_t *)calloc(n, 1);
    uint8_t *out = (uint8_t *)calloc(n, 1);
    size_t *qx = (size_t *)malloc(n * sizeof(size_t));
    size_t *qy = (size_t *)malloc(n * sizeof(size_t));
    size_t *comp = (size_t *)malloc(n * sizeof(size_t));

    if (!visited || !out || !qx || !qy || !comp) {
        free(visited);
        free(out);
        free(qx);
        free(qy);
        free(comp);
        return NULL;
    }

    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            size_t start = y * w + x;
            if (mask->data[start] == 0 || visited[start]) continue;

            visited[start] = 1;
            size_t head = 0, tail = 0;
            size_t comp_len = 0;
            qx[tail] = x;
            qy[tail] = y;
            tail++;

            size_t min_x = x, max_x = x;
            size_t min_y = y, max_y = y;

            while (head < tail) {
                size_t cx = qx[head];
                size_t cy = qy[head];
                head++;

                comp[comp_len++] = cy * w + cx;
                if (cx < min_x) min_x = cx;
                if (cx > max_x) max_x = cx;
                if (cy < min_y) min_y = cy;
                if (cy > max_y) max_y = cy;

                size_t y0 = cy > 0 ? cy - 1 : 0;
                size_t y1 = min_size(cy + 1, h - 1);
                size_t x0 = cx > 0 ? cx - 1 : 0;
                size_t x1 = min_size(cx + 1, w - 1);

                for (size_t ny = y0; ny <= y1; ny++) {
                    for (size_t nx = x0; nx <= x1; nx++) {
                        size_t ni = ny * w + nx;
                        if (mask->data[ni] != 0 && !visited[ni]) {
                            visited[ni] = 1;
                            qx[tail] = nx;
                            qy[tail] = ny;
                            tail++;
                        }
                    }
                }
            }

            int area = (int)comp_len;
            int bw = (int)(max_x - min_x + 1);
            int bh = (int)(max_y - min_y + 1);
            int span = max_int(bw, bh);
            if (area >= min_area && span >= min_span) {
                for (size_t i = 0; i < comp_len; i++) {
                    out[comp[i]] = 1;
                }
            }
        }
    }

    free(visited);
    free(qx);
    free(qy);
    free(comp);
    return out;
}

/* ---------------------------------------------------------------------------
 * EXIF Orientation
 * --------------------------------------------------------------------------- */

static uint16_t read_u16_endian(const uint8_t *data, size_t len, size_t offset, bool little) {
    if (offset + 2 > len) return 0;
    if (little) {
        return (uint16_t)data[offset] | ((uint16_t)data[offset + 1] << 8);
    } else {
        return ((uint16_t)data[offset] << 8) | (uint16_t)data[offset + 1];
    }
}

static uint32_t read_u32_endian(const uint8_t *data, size_t len, size_t offset, bool little) {
    if (offset + 4 > len) return 0;
    if (little) {
        return (uint32_t)data[offset]
             | ((uint32_t)data[offset + 1] << 8)
             | ((uint32_t)data[offset + 2] << 16)
             | ((uint32_t)data[offset + 3] << 24);
    } else {
        return ((uint32_t)data[offset] << 24)
             | ((uint32_t)data[offset + 1] << 16)
             | ((uint32_t)data[offset + 2] << 8)
             | (uint32_t)data[offset + 3];
    }
}

static uint16_t parse_tiff_orientation(const uint8_t *data, size_t len) {
    if (len < 8) return 1;
    bool little;
    if (data[0] == 'I' && data[1] == 'I') {
        little = true;
    } else if (data[0] == 'M' && data[1] == 'M') {
        little = false;
    } else {
        return 1;
    }

    if (read_u16_endian(data, len, 2, little) != 42) return 1;
    uint32_t ifd_offset = read_u32_endian(data, len, 4, little);
    size_t offset = (size_t)ifd_offset;
    if (offset + 2 > len) return 1;
    uint16_t count = read_u16_endian(data, len, offset, little);

    for (size_t i = 0; i < (size_t)count; i++) {
        if (i > (SIZE_MAX - offset - 2) / 12) return 1;
        size_t entry_offset = offset + 2 + i * 12;
        if (entry_offset + 12 > len) return 1;
        const uint8_t *entry = data + entry_offset;
        if (read_u16_endian(entry, 12, 0, little) == 0x0112u &&
            read_u16_endian(entry, 12, 2, little) == 3u &&
            read_u32_endian(entry, 12, 4, little) == 1u) {
            uint16_t value = read_u16_endian(entry, 12, 8, little);
            return (value >= 1 && value <= 8) ? value : 1;
        }
    }
    return 1;
}

static uint16_t read_exif_orientation(const char *path) {
    ByteBuf buf = {0};
    if (read_entire_file(path, &buf) != 0) {
        free(buf.data);
        return 1;
    }
    if (buf.len < 4 || buf.data[0] != 0xFF || buf.data[1] != 0xD8) {
        free(buf.data);
        return 1;
    }

    size_t pos = 2;
    uint16_t result = 1;
    while (pos + 4 <= buf.len) {
        if (buf.data[pos] != 0xFF) break;
        while (pos < buf.len && buf.data[pos] == 0xFF) pos++;
        if (pos >= buf.len) break;
        uint8_t marker = buf.data[pos];
        pos++;
        if (marker == 0xDA || marker == 0xD9) break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (pos + 2 > buf.len) break;
        size_t segment_length = ((size_t)buf.data[pos] << 8) | (size_t)buf.data[pos + 1];
        if (segment_length < 2) break;
        size_t segment_start = pos + 2;
        if (segment_length > SIZE_MAX - pos) break;
        size_t segment_end = pos + segment_length;
        if (segment_end > buf.len) break;
        if (marker == 0xE1) {
            size_t seg_len = segment_end - segment_start;
            const uint8_t *seg = buf.data + segment_start;
            if (seg_len >= 6 && memcmp(seg, "Exif\0\0", 6) == 0) {
                result = parse_tiff_orientation(seg + 6, seg_len - 6);
                break;
            }
        }
        pos = segment_end;
    }

    free(buf.data);
    return result;
}

static int apply_exif_orientation(const RgbImage *img, uint16_t o, RgbImage *out) {
    if (o < 2 || o > 8) {
        if (rgb_image_alloc(out, img->w, img->h, 0) != 0) return -1;
        memcpy(out->data, img->data, img->w * img->h * 3);
        return 0;
    }
    size_t w = img->w;
    size_t h = img->h;
    size_t nw = (o >= 5) ? h : w;
    size_t nh = (o >= 5) ? w : h;
    if (rgb_image_alloc(out, nw, nh, 1) != 0) return -1;

    for (size_t y = 0; y < nh; y++) {
        for (size_t x = 0; x < nw; x++) {
            size_t sx = x, sy = y;
            switch (o) {
                case 2: sx = w - 1 - x; sy = y; break;
                case 3: sx = w - 1 - x; sy = h - 1 - y; break;
                case 4: sx = x; sy = h - 1 - y; break;
                case 5: sx = y; sy = x; break;
                case 6: sx = y; sy = h - 1 - x; break;
                case 7: sx = w - 1 - y; sy = h - 1 - x; break;
                case 8: sx = w - 1 - y; sy = x; break;
                default: sx = x; sy = y; break;
            }
            size_t s = (sy * w + sx) * 3;
            size_t d = (y * nw + x) * 3;
            memcpy(out->data + d, img->data + s, 3);
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * zlib / inflate
 * --------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *d;
    size_t len;
    size_t pos;
    uint32_t buf;
    uint32_t cnt;
} Bits;

static int bits_get(Bits *br, uint32_t n, uint32_t *out_val) {
    while (br->cnt < n) {
        if (br->pos >= br->len) return -1;
        uint32_t b = (uint32_t)br->d[br->pos++];
        br->buf |= b << br->cnt;
        br->cnt += 8;
    }
    uint32_t mask = (n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1u);
    *out_val = br->buf & mask;
    br->buf >>= n;
    br->cnt -= n;
    return 0;
}

typedef struct {
    uint16_t count[16];
    uint16_t *sym;
    size_t sym_len;
} Huff;

static void huff_free(Huff *h) {
    free(h->sym);
    h->sym = NULL;
    h->sym_len = 0;
}

static int huff_build(const uint8_t *lens, size_t nlens, Huff *h) {
    memset(h->count, 0, sizeof(h->count));
    for (size_t i = 0; i < nlens; i++) {
        h->count[lens[i]] += 1;
    }
    h->count[0] = 0;
    uint16_t offs[16];
    offs[0] = 0;
    for (size_t i = 1; i < 15; i++) {
        offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    }
    h->sym = (uint16_t *)calloc(nlens ? nlens : 1, sizeof(uint16_t));
    if (!h->sym) return -1;
    h->sym_len = nlens;
    for (size_t s = 0; s < nlens; s++) {
        uint8_t l = lens[s];
        if (l != 0) {
            h->sym[offs[l]++] = (uint16_t)s;
        }
    }
    return 0;
}

static int huff_decode(Bits *br, const Huff *h, uint16_t *out_sym) {
    int code = 0, first = 0, index = 0;
    for (size_t len = 1; len <= 15; len++) {
        uint32_t b = 0;
        if (bits_get(br, 1, &b) != 0) return -1;
        code |= (int)b;
        int count = (int)h->count[len];
        if (code - count < first) {
            int idx = index + (code - first);
            if (idx < 0 || (size_t)idx >= h->sym_len) return -1;
            *out_sym = h->sym[(size_t)idx];
            return 0;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int inflate_buf(const uint8_t *data, size_t data_len, ByteBuf *out) {
    static const uint16_t LBASE[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
        131, 163, 195, 227, 258
    };
    static const uint8_t LEXT[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t DBASE[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
        2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t DEXT[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12,
        13, 13
    };
    static const size_t ORDER[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    Bits br;
    br.d = data;
    br.len = data_len;
    br.pos = 0;
    br.buf = 0;
    br.cnt = 0;

    if (bytebuf_reserve(out, data_len * 4 + 64) != 0) return -1;

    for (;;) {
        uint32_t last = 0, kind = 0;
        if (bits_get(&br, 1, &last) != 0 || bits_get(&br, 2, &kind) != 0) {
            return -1;
        }

        if (kind == 0) {
            br.buf = 0;
            br.cnt = 0;
            size_t p = br.pos;
            if (p + 4 > data_len) return -1;
            size_t len = (size_t)data[p] | ((size_t)data[p + 1] << 8);
            if (p + 4 + len > data_len) return -1;
            if (bytebuf_append(out, data + p + 4, len) != 0) return -1;
            br.pos = p + 4 + len;
        } else if (kind == 1 || kind == 2) {
            Huff lit = {0}, dist = {0};
            if (kind == 1) {
                uint8_t l[288];
                for (size_t i = 0; i < 288; i++) {
                    if (i <= 143) l[i] = 8;
                    else if (i <= 255) l[i] = 9;
                    else if (i <= 279) l[i] = 7;
                    else l[i] = 8;
                }
                uint8_t d_lens[30];
                memset(d_lens, 5, sizeof(d_lens));
                if (huff_build(l, 288, &lit) != 0 || huff_build(d_lens, 30, &dist) != 0) {
                    huff_free(&lit);
                    huff_free(&dist);
                    return -1;
                }
            } else {
                uint32_t hlit_v = 0, hdist_v = 0, hclen_v = 0;
                if (bits_get(&br, 5, &hlit_v) != 0 ||
                    bits_get(&br, 5, &hdist_v) != 0 ||
                    bits_get(&br, 4, &hclen_v) != 0) {
                    return -1;
                }
                size_t hlit = (size_t)hlit_v + 257;
                size_t hdist = (size_t)hdist_v + 1;
                size_t hclen = (size_t)hclen_v + 4;
                uint8_t cl[19];
                memset(cl, 0, sizeof(cl));
                for (size_t i = 0; i < hclen; i++) {
                    uint32_t v = 0;
                    if (bits_get(&br, 3, &v) != 0) return -1;
                    cl[ORDER[i]] = (uint8_t)v;
                }
                Huff clh = {0};
                if (huff_build(cl, 19, &clh) != 0) return -1;

                size_t total = hlit + hdist;
                uint8_t *lens = (uint8_t *)calloc(total, 1);
                if (!lens) {
                    huff_free(&clh);
                    return -1;
                }
                size_t i = 0;
                int err = 0;
                while (i < total) {
                    uint16_t s = 0;
                    if (huff_decode(&br, &clh, &s) != 0) { err = -1; break; }
                    uint8_t val = 0;
                    size_t rep = 0;
                    if (s <= 15) {
                        val = (uint8_t)s;
                        rep = 1;
                    } else if (s == 16) {
                        if (i == 0) { err = -1; break; }
                        uint32_t r = 0;
                        if (bits_get(&br, 2, &r) != 0) { err = -1; break; }
                        val = lens[i - 1];
                        rep = 3 + (size_t)r;
                    } else if (s == 17) {
                        uint32_t r = 0;
                        if (bits_get(&br, 3, &r) != 0) { err = -1; break; }
                        val = 0;
                        rep = 3 + (size_t)r;
                    } else if (s == 18) {
                        uint32_t r = 0;
                        if (bits_get(&br, 7, &r) != 0) { err = -1; break; }
                        val = 0;
                        rep = 11 + (size_t)r;
                    } else {
                        err = -1;
                        break;
                    }
                    if (i + rep > total) { err = -1; break; }
                    for (size_t k = 0; k < rep; k++) {
                        lens[i++] = val;
                    }
                }
                huff_free(&clh);
                if (err != 0) {
                    free(lens);
                    return -1;
                }
                if (huff_build(lens, hlit, &lit) != 0 || huff_build(lens + hlit, hdist, &dist) != 0) {
                    free(lens);
                    huff_free(&lit);
                    huff_free(&dist);
                    return -1;
                }
                free(lens);
            }

            int dec_err = 0;
            for (;;) {
                uint16_t s = 0;
                if (huff_decode(&br, &lit, &s) != 0) { dec_err = -1; break; }
                if (s < 256) {
                    if (bytebuf_push_u8(out, (uint8_t)s) != 0) { dec_err = -1; break; }
                } else if (s == 256) {
                    break;
                } else {
                    size_t idx = (size_t)(s - 257);
                    if (idx >= 29) { dec_err = -1; break; }
                    uint32_t extra_l = 0;
                    if (bits_get(&br, LEXT[idx], &extra_l) != 0) { dec_err = -1; break; }
                    size_t len = (size_t)LBASE[idx] + (size_t)extra_l;

                    uint16_t ds_raw = 0;
                    if (huff_decode(&br, &dist, &ds_raw) != 0) { dec_err = -1; break; }
                    size_t ds = (size_t)ds_raw;
                    if (ds >= 30) { dec_err = -1; break; }
                    uint32_t extra_d = 0;
                    if (bits_get(&br, DEXT[ds], &extra_d) != 0) { dec_err = -1; break; }
                    size_t d = (size_t)DBASE[ds] + (size_t)extra_d;
                    if (d > out->len) { dec_err = -1; break; }
                    if (bytebuf_reserve(out, len) != 0) { dec_err = -1; break; }
                    size_t start = out->len - d;
                    for (size_t k = 0; k < len; k++) {
                        out->data[out->len++] = out->data[start + k];
                    }
                }
            }

            huff_free(&lit);
            huff_free(&dist);
            if (dec_err != 0) return -1;
        } else {
            return -1;
        }

        if (last == 1) break;
    }

    return 0;
}

/* ---------------------------------------------------------------------------
 * PNG Decoder
 * --------------------------------------------------------------------------- */

static uint16_t png_sample(const uint8_t *row, size_t i, size_t bd) {
    if (bd == 8) return (uint16_t)row[i];
    if (bd == 16) return (uint16_t)(((uint16_t)row[2 * i] << 8) | (uint16_t)row[2 * i + 1]);
    size_t bit = i * bd;
    size_t shift = 8 - bd - (bit % 8);
    return (uint16_t)((row[bit / 8] >> shift) & ((1u << bd) - 1u));
}

static uint8_t png_to8(uint16_t v, size_t bd) {
    if (bd == 16) return (uint8_t)(v >> 8);
    if (bd == 8) return (uint8_t)v;
    return (uint8_t)(((uint32_t)v * 255u) / ((1u << bd) - 1u));
}

static uint8_t paeth_pred(uint8_t a, uint8_t b, uint8_t c) {
    int ia = (int)a, ib = (int)b, ic = (int)c;
    int p = ia + ib - ic;
    int pa = abs(p - ia);
    int pb = abs(p - ib);
    int pc = abs(p - ic);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int decode_png(const uint8_t *d, size_t dlen, RgbImage *out) {
    static const uint8_t PNG_SIG[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (dlen < 8 || memcmp(d, PNG_SIG, 8) != 0) return -1;

    size_t pos = 8;
    size_t w = 0, h = 0, bd = 0;
    uint8_t ct = 0, interlace = 0;
    ByteBuf plte = {0}, trns = {0}, idat = {0};

    while (pos + 8 <= dlen) {
        size_t len = ((size_t)d[pos] << 24) | ((size_t)d[pos + 1] << 16) | ((size_t)d[pos + 2] << 8) | (size_t)d[pos + 3];
        const uint8_t *ty = d + pos + 4;
        if (len > dlen - (pos + 8)) {
            free(plte.data); free(trns.data); free(idat.data);
            return -1;
        }
        const uint8_t *body = d + pos + 8;
        if (memcmp(ty, "IHDR", 4) == 0) {
            if (len < 13) { free(plte.data); free(trns.data); free(idat.data); return -1; }
            w = ((size_t)body[0] << 24) | ((size_t)body[1] << 16) | ((size_t)body[2] << 8) | (size_t)body[3];
            h = ((size_t)body[4] << 24) | ((size_t)body[5] << 16) | ((size_t)body[6] << 8) | (size_t)body[7];
            bd = body[8];
            ct = body[9];
            interlace = body[12];
        } else if (memcmp(ty, "PLTE", 4) == 0) {
            bytebuf_append(&plte, body, len);
        } else if (memcmp(ty, "tRNS", 4) == 0) {
            bytebuf_append(&trns, body, len);
        } else if (memcmp(ty, "IDAT", 4) == 0) {
            bytebuf_append(&idat, body, len);
        } else if (memcmp(ty, "IEND", 4) == 0) {
            break;
        }
        if (len > SIZE_MAX - 12 || pos > SIZE_MAX - (12 + len)) {
            free(plte.data); free(trns.data); free(idat.data);
            return -1;
        }
        pos += 12 + len;
    }

    if (w == 0 || h == 0 || w > SIZE_MAX / h || (w * h) > (1u << 28)) {
        free(plte.data); free(trns.data); free(idat.data);
        return -1;
    }

    size_t channels = 0;
    if (ct == 0) channels = 1;
    else if (ct == 2) channels = 3;
    else if (ct == 3) channels = 1;
    else if (ct == 4) channels = 2;
    else if (ct == 6) channels = 4;
    else { free(plte.data); free(trns.data); free(idat.data); return -1; }

    bool depth_ok = false;
    if (ct == 0) depth_ok = (bd == 1 || bd == 2 || bd == 4 || bd == 8 || bd == 16);
    else if (ct == 3) depth_ok = (bd == 1 || bd == 2 || bd == 4 || bd == 8);
    else depth_ok = (bd == 8 || bd == 16);

    if (!depth_ok || (ct == 3 && plte.len < 3) || idat.len < 3) {
        free(plte.data); free(trns.data); free(idat.data);
        return -1;
    }

    ByteBuf raw = {0};
    if (inflate_buf(idat.data + 2, idat.len - 2, &raw) != 0) {
        free(plte.data); free(trns.data); free(idat.data); free(raw.data);
        return -1;
    }

    size_t bits_per_px = channels * bd;
    size_t bpp = max_size((bits_per_px + 7) / 8, 1);

    static const size_t PASSES_NON_IL[1][4] = {{0, 0, 1, 1}};
    static const size_t PASSES_IL[7][4] = {
        {0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
        {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}
    };
    size_t num_passes = (interlace == 0) ? 1 : 7;
    const size_t (*passes)[4] = (interlace == 0) ? PASSES_NON_IL : PASSES_IL;

    if (rgb_image_alloc(out, w, h, 1) != 0) {
        free(plte.data); free(trns.data); free(idat.data); free(raw.data);
        return -1;
    }

    size_t rp = 0;
    for (size_t p = 0; p < num_passes; p++) {
        size_t xs = passes[p][0], ys = passes[p][1], dx = passes[p][2], dy = passes[p][3];
        if (w <= xs || h <= ys) continue;
        size_t pw = (w - xs + dx - 1) / dx;
        size_t ph = (h - ys + dy - 1) / dy;
        size_t stride = (pw * bits_per_px + 7) / 8;

        uint8_t *cur = (uint8_t *)calloc(stride ? stride : 1, 1);
        uint8_t *prev = (uint8_t *)calloc(stride ? stride : 1, 1);
        if (!cur || !prev) {
            free(cur); free(prev);
            free(plte.data); free(trns.data); free(idat.data); free(raw.data);
            rgb_image_free(out);
            return -1;
        }

        for (size_t y = 0; y < ph; y++) {
            if (rp >= raw.len || stride > raw.len - (rp + 1)) {
                free(cur); free(prev);
                free(plte.data); free(trns.data); free(idat.data); free(raw.data);
                rgb_image_free(out);
                return -1;
            }
            uint8_t ft = raw.data[rp];
            const uint8_t *line = raw.data + rp + 1;
            rp += 1 + stride;
            memcpy(cur, line, stride);

            for (size_t i = 0; i < stride; i++) {
                uint8_t a = (i >= bpp) ? cur[i - bpp] : 0;
                uint8_t b = prev[i];
                uint8_t c = (i >= bpp) ? prev[i - bpp] : 0;
                uint8_t add = 0;
                if (ft == 0) add = 0;
                else if (ft == 1) add = a;
                else if (ft == 2) add = b;
                else if (ft == 3) add = (uint8_t)(((uint16_t)a + (uint16_t)b) / 2);
                else if (ft == 4) add = paeth_pred(a, b, c);
                else {
                    free(cur); free(prev);
                    free(plte.data); free(trns.data); free(idat.data); free(raw.data);
                    rgb_image_free(out);
                    return -1;
                }
                cur[i] = (uint8_t)(cur[i] + add);
            }

            for (size_t x = 0; x < pw; x++) {
                uint8_t r = 0, g = 0, b = 0, a = 255;
                if (ct == 0) {
                    uint8_t v = png_to8(png_sample(cur, x, bd), bd);
                    r = g = b = v; a = 255;
                } else if (ct == 2) {
                    r = png_to8(png_sample(cur, x * 3, bd), bd);
                    g = png_to8(png_sample(cur, x * 3 + 1, bd), bd);
                    b = png_to8(png_sample(cur, x * 3 + 2, bd), bd);
                    a = 255;
                } else if (ct == 3) {
                    size_t idx = (size_t)png_sample(cur, x, bd);
                    if (idx * 3 + 3 > plte.len) {
                        free(cur); free(prev);
                        free(plte.data); free(trns.data); free(idat.data); free(raw.data);
                        rgb_image_free(out);
                        return -1;
                    }
                    r = plte.data[idx * 3];
                    g = plte.data[idx * 3 + 1];
                    b = plte.data[idx * 3 + 2];
                    a = (idx < trns.len) ? trns.data[idx] : 255;
                } else if (ct == 4) {
                    uint8_t v = png_to8(png_sample(cur, x * 2, bd), bd);
                    r = g = b = v;
                    a = png_to8(png_sample(cur, x * 2 + 1, bd), bd);
                } else {
                    r = png_to8(png_sample(cur, x * 4, bd), bd);
                    g = png_to8(png_sample(cur, x * 4 + 1, bd), bd);
                    b = png_to8(png_sample(cur, x * 4 + 2, bd), bd);
                    a = png_to8(png_sample(cur, x * 4 + 3, bd), bd);
                }
                size_t o = ((ys + y * dy) * w + xs + x * dx) * 3;
                out->data[o]     = (uint8_t)(((uint32_t)r * (uint32_t)a + 127u) / 255u);
                out->data[o + 1] = (uint8_t)(((uint32_t)g * (uint32_t)a + 127u) / 255u);
                out->data[o + 2] = (uint8_t)(((uint32_t)b * (uint32_t)a + 127u) / 255u);
            }

            uint8_t *tmp_row = cur;
            cur = prev;
            prev = tmp_row;
        }

        free(cur);
        free(prev);
    }

    free(plte.data);
    free(trns.data);
    free(idat.data);
    free(raw.data);
    return 0;
}

/* ---------------------------------------------------------------------------
 * BMP Decoder
 * --------------------------------------------------------------------------- */

static int decode_bmp(const uint8_t *d, size_t dlen, RgbImage *out) {
    if (dlen < 54 || d[0] != 'B' || d[1] != 'M') return -1;
    size_t off = (size_t)read_u32_endian(d, dlen, 10, true);
    size_t hs = (size_t)read_u32_endian(d, dlen, 14, true);
    if (hs < 40) return -1;
    int32_t w_raw = (int32_t)read_u32_endian(d, dlen, 18, true);
    int32_t h_raw = (int32_t)read_u32_endian(d, dlen, 22, true);
    uint16_t bpp_u16 = read_u16_endian(d, dlen, 28, true);
    uint32_t comp = read_u32_endian(d, dlen, 30, true);
    size_t ncolors = (size_t)read_u32_endian(d, dlen, 46, true);

    if (comp != 0 && !(comp == 3 && bpp_u16 == 32)) return -1;
    if (!(bpp_u16 == 1 || bpp_u16 == 4 || bpp_u16 == 8 || bpp_u16 == 24 || bpp_u16 == 32)) return -1;
    if (w_raw <= 0 || h_raw == 0) return -1;

    size_t w = (size_t)w_raw;
    bool top_down = (h_raw < 0);
    size_t h = (size_t)(h_raw < 0 ? -((int64_t)h_raw) : (int64_t)h_raw);
    size_t bpp = (size_t)bpp_u16;

    if (w > SIZE_MAX / h || (w * h) > (1u << 28)) return -1;

    uint8_t *palette = NULL;
    size_t pal_count = 0;
    if (bpp <= 8) {
        pal_count = (ncolors == 0) ? ((size_t)1u << bpp) : ncolors;
        if (pal_count > SIZE_MAX / 3) return -1;
        palette = (uint8_t *)malloc(pal_count * 3);
        if (!palette) return -1;
        if (14 > SIZE_MAX - hs) { free(palette); return -1; }
        size_t base = 14 + hs;
        for (size_t i = 0; i < pal_count; i++) {
            if (i > SIZE_MAX / 4 || base + i * 4 + 4 > dlen) {
                free(palette);
                return -1;
            }
            const uint8_t *e = d + base + i * 4;
            palette[i * 3]     = e[2];
            palette[i * 3 + 1] = e[1];
            palette[i * 3 + 2] = e[0];
        }
    }

    size_t stride = ((w * bpp + 31) / 32) * 4;
    if (rgb_image_alloc(out, w, h, 1) != 0) {
        free(palette);
        return -1;
    }

    for (size_t y = 0; y < h; y++) {
        size_t sy = top_down ? y : (h - 1 - y);
        if (sy > SIZE_MAX / stride || off > SIZE_MAX - sy * stride || off + sy * stride + stride > dlen) {
            free(palette);
            rgb_image_free(out);
            return -1;
        }
        const uint8_t *row = d + off + sy * stride;
        for (size_t x = 0; x < w; x++) {
            uint8_t rgb[3] = {0, 0, 0};
            if (bpp == 24) {
                rgb[0] = row[x * 3 + 2];
                rgb[1] = row[x * 3 + 1];
                rgb[2] = row[x * 3];
            } else if (bpp == 32) {
                rgb[0] = row[x * 4 + 2];
                rgb[1] = row[x * 4 + 1];
                rgb[2] = row[x * 4];
            } else {
                size_t bit = x * bpp;
                size_t idx = (size_t)((row[bit / 8] >> (8 - bpp - (bit % 8))) & (uint8_t)(((1u << bpp) - 1u)));
                if (idx >= pal_count) {
                    free(palette);
                    rgb_image_free(out);
                    return -1;
                }
                rgb[0] = palette[idx * 3];
                rgb[1] = palette[idx * 3 + 1];
                rgb[2] = palette[idx * 3 + 2];
            }
            memcpy(out->data + (y * w + x) * 3, rgb, 3);
        }
    }

    free(palette);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Baseline JPEG Decoder
 * --------------------------------------------------------------------------- */

static const size_t ZIGZAG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27,
    20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58,
    59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

typedef struct {
    int maxcode[17];
    int valptr[17];
    int mincode[17];
    uint8_t *vals;
    size_t vals_len;
    bool valid;
} JHuff;

static void jhuff_free(JHuff *h) {
    free(h->vals);
    h->vals = NULL;
    h->vals_len = 0;
    h->valid = false;
}

static int jhuff_build(const uint8_t counts[16], const uint8_t *vals, size_t nvals, JHuff *h) {
    jhuff_free(h);
    h->vals = (uint8_t *)malloc(nvals ? nvals : 1);
    if (!h->vals) return -1;
    if (nvals > 0) memcpy(h->vals, vals, nvals);
    h->vals_len = nvals;

    int code = 0, k = 0;
    for (size_t l = 1; l <= 16; l++) {
        int c = (int)counts[l - 1];
        h->valptr[l] = k;
        h->mincode[l] = code;
        code += c;
        k += c;
        h->maxcode[l] = (c > 0) ? (code - 1) : -1;
        code <<= 1;
    }
    h->valid = true;
    return 0;
}

typedef struct {
    const uint8_t *d;
    size_t len;
    size_t pos;
    uint32_t acc;
    uint32_t n;
} JBits;

static uint32_t jbits_bit(JBits *br) {
    if (br->n == 0) {
        uint8_t byte = 0;
        if (br->pos < br->len) {
            if (br->d[br->pos] == 0xFF) {
                if (br->pos + 1 < br->len && br->d[br->pos + 1] == 0x00) {
                    br->pos += 2;
                    byte = 0xFF;
                } else {
                    byte = 0;
                }
            } else {
                byte = br->d[br->pos++];
            }
        }
        br->acc = (uint32_t)byte;
        br->n = 8;
    }
    br->n -= 1;
    return (br->acc >> br->n) & 1u;
}

static int jbits_recv(JBits *br, uint32_t s) {
    int v = 0;
    for (uint32_t i = 0; i < s; i++) {
        v = (v << 1) | (int)jbits_bit(br);
    }
    return v;
}

static void jbits_restart(JBits *br) {
    br->n = 0;
    while (br->pos + 1 < br->len) {
        if (br->d[br->pos] == 0xFF && br->d[br->pos + 1] >= 0xD0 && br->d[br->pos + 1] <= 0xD7) {
            br->pos += 2;
            return;
        }
        br->pos += 1;
    }
}

static int jbits_decode(JBits *br, const JHuff *h, uint8_t *out_sym) {
    int code = 0;
    for (size_t l = 1; l <= 16; l++) {
        code = (code << 1) | (int)jbits_bit(br);
        if (code <= h->maxcode[l]) {
            int i = h->valptr[l] + code - h->mincode[l];
            if (i < 0 || (size_t)i >= h->vals_len) return -1;
            *out_sym = h->vals[(size_t)i];
            return 0;
        }
    }
    return -1;
}

static int jextend(int v, uint32_t s) {
    if (s == 0) return 0;
    int half = 1 << (s - 1);
    if (v < half) {
        return v - (1 << s) + 1;
    }
    return v;
}

typedef struct {
    uint8_t id;
    size_t h;
    size_t v;
    size_t tq;
    size_t td;
    size_t ta;
    size_t pw;
    uint8_t *plane;
    int pred;
} JComp;

static int decode_jpeg(const uint8_t *d, size_t dlen, RgbImage *out) {
    if (dlen < 4 || d[0] != 0xFF || d[1] != 0xD8) return -1;

    int qt[4][64];
    memset(qt, 0, sizeof(qt));
    JHuff dc[4], ac[4];
    for (int i = 0; i < 4; i++) {
        memset(&dc[i], 0, sizeof(JHuff));
        memset(&ac[i], 0, sizeof(JHuff));
    }

    JComp comps[4];
    memset(comps, 0, sizeof(comps));
    size_t num_comps = 0;

    size_t width = 0, height = 0;
    size_t restart_interval = 0;
    int adobe = -1;
    size_t pos = 2;
    size_t scan_start = 0;
    bool has_scan_start = false;

    int err = 0;
    while (!has_scan_start) {
        while (pos < dlen && d[pos] != 0xFF) pos++;
        while (pos < dlen && d[pos] == 0xFF) pos++;
        if (pos >= dlen) { err = -1; break; }
        uint8_t m = d[pos++];

        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
        if (m == 0xD9) { err = -1; break; }

        if (pos + 2 > dlen) { err = -1; break; }
        size_t len = ((size_t)d[pos] << 8) | (size_t)d[pos + 1];
        if (len < 2 || len > dlen - pos) { err = -1; break; }
        const uint8_t *seg = d + pos + 2;
        size_t seg_len = len - 2;

        if (m == 0xDB) {
            size_t i = 0;
            while (i < seg_len) {
                uint8_t pq = seg[i] >> 4;
                size_t tq = (size_t)(seg[i] & 15);
                i++;
                if (tq > 3) { err = -1; break; }
                for (size_t k = 0; k < 64; k++) {
                    int v = 0;
                    if (pq == 0) {
                        if (i >= seg_len) { err = -1; break; }
                        v = (int)seg[i++];
                    } else {
                        if (i + 2 > seg_len) { err = -1; break; }
                        v = ((int)seg[i] << 8) | (int)seg[i + 1];
                        i += 2;
                    }
                    qt[tq][ZIGZAG[k]] = v;
                }
                if (err != 0) break;
            }
            if (err != 0) break;
        } else if (m == 0xC0 || m == 0xC1) {
            if (seg_len < 6 || seg[0] != 8) { err = -1; break; }
            height = ((size_t)seg[1] << 8) | (size_t)seg[2];
            width = ((size_t)seg[3] << 8) | (size_t)seg[4];
            size_t n = (size_t)seg[5];
            if (width == 0 || height == 0 || (n != 1 && n != 3) || seg_len < 6 + n * 3) {
                err = -1;
                break;
            }
            for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
            memset(comps, 0, sizeof(comps));
            num_comps = n;
            for (size_t c = 0; c < n; c++) {
                const uint8_t *b = seg + 6 + c * 3;
                size_t h = (size_t)(b[1] >> 4);
                size_t v = (size_t)(b[1] & 15);
                if (h == 0 || v == 0 || h > 4 || v > 4 || (size_t)b[2] > 3) {
                    err = -1;
                    break;
                }
                comps[c].id = b[0];
                comps[c].h = h;
                comps[c].v = v;
                comps[c].tq = (size_t)b[2];
            }
            if (err != 0) break;
        } else if (m == 0xC2) {
            err = -1; break;
        } else if (m == 0xC3 || (m >= 0xC5 && m <= 0xC7) || (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
            err = -1; break;
        } else if (m == 0xC4) {
            size_t i = 0;
            while (i + 17 <= seg_len) {
                uint8_t tc = seg[i] >> 4;
                size_t th = (size_t)(seg[i] & 15);
                const uint8_t *counts = seg + i + 1;
                size_t total = 0;
                for (size_t c = 0; c < 16; c++) total += (size_t)counts[c];
                if (total > seg_len - (i + 17)) { err = -1; break; }
                const uint8_t *vals = seg + i + 17;
                i += 17 + total;
                if (th > 3) { err = -1; break; }
                JHuff *target = (tc == 0) ? &dc[th] : &ac[th];
                if (jhuff_build(counts, vals, total, target) != 0) { err = -1; break; }
            }
            if (err != 0) break;
        } else if (m == 0xDD) {
            if (seg_len >= 2) {
                restart_interval = ((size_t)seg[0] << 8) | (size_t)seg[1];
            }
        } else if (m == 0xEE) {
            if (seg_len >= 12 && memcmp(seg, "Adobe", 5) == 0) {
                adobe = (int)seg[11];
            }
        } else if (m == 0xDA) {
            if (seg_len < 1) { err = -1; break; }
            size_t ns = (size_t)seg[0];
            if (num_comps == 0 || ns != num_comps || seg_len < 1 + ns * 2) { err = -1; break; }
            for (size_t s = 0; s < ns; s++) {
                uint8_t cs = seg[1 + s * 2];
                uint8_t t = seg[2 + s * 2];
                size_t found = num_comps;
                for (size_t c = 0; c < num_comps; c++) {
                    if (comps[c].id == cs) { found = c; break; }
                }
                if (found >= num_comps) { err = -1; break; }
                comps[found].td = (size_t)((t >> 4) & 3);
                comps[found].ta = (size_t)(t & 15);
            }
            if (err != 0) break;
            scan_start = pos + len;
            has_scan_start = true;
        }

        pos += len;
    }

    if (err != 0 || !has_scan_start || num_comps == 0) {
        for (int i = 0; i < 4; i++) { jhuff_free(&dc[i]); jhuff_free(&ac[i]); }
        for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
        return -1;
    }

    size_t hmax = 1, vmax = 1;
    for (size_t c = 0; c < num_comps; c++) {
        if (comps[c].h > hmax) hmax = comps[c].h;
        if (comps[c].v > vmax) vmax = comps[c].v;
    }

    size_t mcux = (width + 8 * hmax - 1) / (8 * hmax);
    size_t mcuy = (height + 8 * vmax - 1) / (8 * vmax);
    for (size_t c = 0; c < num_comps; c++) {
        comps[c].pw = mcux * comps[c].h * 8;
        size_t ph_plane = mcuy * comps[c].v * 8;
        if (comps[c].pw > SIZE_MAX / ph_plane) { err = -1; break; }
        comps[c].plane = (uint8_t *)calloc(comps[c].pw * ph_plane, 1);
        if (!comps[c].plane) { err = -1; break; }
    }

    if (err != 0) {
        for (int i = 0; i < 4; i++) { jhuff_free(&dc[i]); jhuff_free(&ac[i]); }
        for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
        return -1;
    }

    float cosm[8][8];
    for (size_t x = 0; x < 8; x++) {
        for (size_t u = 0; u < 8; u++) {
            float cu = (u == 0) ? (float)M_SQRT1_2 : 1.0f;
            float angle = (float)((2 * (int)x + 1)) * (float)u * (float)M_PI / 16.0f;
            cosm[x][u] = (cu / 2.0f) * cosf(angle);
        }
    }

    JBits br;
    br.d = d;
    br.len = dlen;
    br.pos = scan_start;
    br.acc = 0;
    br.n = 0;
    size_t mcu_count = 0;

    for (size_t my = 0; my < mcuy && err == 0; my++) {
        for (size_t mx = 0; mx < mcux && err == 0; mx++) {
            if (restart_interval > 0 && mcu_count > 0 && mcu_count % restart_interval == 0) {
                jbits_restart(&br);
                for (size_t c = 0; c < num_comps; c++) {
                    comps[c].pred = 0;
                }
            }

            for (size_t c = 0; c < num_comps && err == 0; c++) {
                const JHuff *dct = &dc[comps[c].td];
                const JHuff *act = &ac[comps[c].ta];
                if (!dct->valid || !act->valid) { err = -1; break; }
                const int *q = qt[comps[c].tq];

                for (size_t by = 0; by < comps[c].v && err == 0; by++) {
                    for (size_t bx = 0; bx < comps[c].h && err == 0; bx++) {
                        float blk[64];
                        memset(blk, 0, sizeof(blk));

                        uint8_t t_sym = 0;
                        if (jbits_decode(&br, dct, &t_sym) != 0) { err = -1; break; }
                        uint32_t t = (uint32_t)t_sym;
                        if (t > 16) { err = -1; break; }
                        int diff = jextend(jbits_recv(&br, t), t);
                        comps[c].pred += diff;
                        blk[0] = (float)(comps[c].pred * q[0]);

                        size_t k = 1;
                        while (k < 64) {
                            uint8_t rs = 0;
                            if (jbits_decode(&br, act, &rs) != 0) { err = -1; break; }
                            size_t r = (size_t)(rs >> 4);
                            uint32_t s = (uint32_t)(rs & 15);
                            if (s == 0) {
                                if (r == 15) {
                                    k += 16;
                                    continue;
                                }
                                break;
                            }
                            k += r;
                            if (k > 63) break;
                            int v = jextend(jbits_recv(&br, s), s);
                            blk[ZIGZAG[k]] = (float)(v * q[ZIGZAG[k]]);
                            k += 1;
                        }
                        if (err != 0) break;

                        float tmp[64];
                        for (size_t v = 0; v < 8; v++) {
                            for (size_t x = 0; x < 8; x++) {
                                float sum_v = 0.0f;
                                for (size_t u = 0; u < 8; u++) {
                                    sum_v += cosm[x][u] * blk[v * 8 + u];
                                }
                                tmp[v * 8 + x] = sum_v;
                            }
                        }

                        size_t ox = (mx * comps[c].h + bx) * 8;
                        size_t oy = (my * comps[c].v + by) * 8;
                        for (size_t y = 0; y < 8; y++) {
                            for (size_t x = 0; x < 8; x++) {
                                float sum_v = 0.0f;
                                for (size_t v = 0; v < 8; v++) {
                                    sum_v += cosm[y][v] * tmp[v * 8 + x];
                                }
                                float px_val = roundf(sum_v + 128.0f);
                                comps[c].plane[(oy + y) * comps[c].pw + ox + x] = (uint8_t)clamp_f32(px_val, 0.0f, 255.0f);
                            }
                        }
                    }
                }
            }

            mcu_count += 1;
        }
    }

    if (err != 0) {
        for (int i = 0; i < 4; i++) { jhuff_free(&dc[i]); jhuff_free(&ac[i]); }
        for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
        return -1;
    }

    bool rgb_ids = (num_comps == 3 && comps[0].id == 'R' && comps[1].id == 'G' && comps[2].id == 'B');
    bool is_rgb = rgb_ids || (adobe == 0);

    if (rgb_image_alloc(out, width, height, 1) != 0) {
        for (int i = 0; i < 4; i++) { jhuff_free(&dc[i]); jhuff_free(&ac[i]); }
        for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
        return -1;
    }

    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < width; x++) {
            float s[3] = {0.0f, 0.0f, 0.0f};
            for (size_t i = 0; i < num_comps; i++) {
                size_t cx = x * comps[i].h / hmax;
                size_t cy = y * comps[i].v / vmax;
                s[i] = (float)comps[i].plane[cy * comps[i].pw + cx];
            }
            size_t o = (y * width + x) * 3;
            if (num_comps == 1) {
                uint8_t v = (uint8_t)s[0];
                out->data[o]     = v;
                out->data[o + 1] = v;
                out->data[o + 2] = v;
            } else if (is_rgb) {
                out->data[o]     = (uint8_t)s[0];
                out->data[o + 1] = (uint8_t)s[1];
                out->data[o + 2] = (uint8_t)s[2];
            } else {
                float yy = s[0];
                float cb = s[1] - 128.0f;
                float cr = s[2] - 128.0f;
                out->data[o]     = (uint8_t)clamp_f32(roundf(yy + 1.402f * cr), 0.0f, 255.0f);
                out->data[o + 1] = (uint8_t)clamp_f32(roundf(yy - 0.344136f * cb - 0.714136f * cr), 0.0f, 255.0f);
                out->data[o + 2] = (uint8_t)clamp_f32(roundf(yy + 1.772f * cb), 0.0f, 255.0f);
            }
        }
    }

    for (int i = 0; i < 4; i++) { jhuff_free(&dc[i]); jhuff_free(&ac[i]); }
    for (size_t c = 0; c < num_comps; c++) free(comps[c].plane);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Video probing & ffmpeg decoding (POSIX fork/exec + pipe)
 * --------------------------------------------------------------------------- */

static double clamp_fps(double fps) {
    if (!(fps >= 1.0)) return 1.0;
    if (fps > 60.0) return 60.0;
    return fps;
}

#ifndef _WIN32
static int probe_video_posix(const char *path, uint32_t *out_w, uint32_t *out_h, double *out_fps) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char *const argv[] = {
            "ffprobe",
            "-v", "error",
            "-select_streams", "v:0",
            "-show_entries", "stream=width,height,r_frame_rate",
            "-of", "csv=p=0:s=,",
            (char *)path,
            NULL
        };
        execvp("ffprobe", argv);
        _exit(127);
    }

    close(pipefd[1]);
    ByteBuf out = {0};
    uint8_t tmp[512];
    for (;;) {
        ssize_t r = read(pipefd[0], tmp, sizeof(tmp));
        if (r > 0) {
            bytebuf_append(&out, tmp, (size_t)r);
        } else {
            break;
        }
    }
    close(pipefd[0]);

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        free(out.data);
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(out.data);
        return -1;
    }

    if (bytebuf_push_u8(&out, '\0') != 0) {
        free(out.data);
        return -1;
    }

    char *line = (char *)out.data;
    while (*line && isspace((unsigned char)*line)) line++;
    char *end = line + strlen(line);
    while (end > line && isspace((unsigned char)end[-1])) *(--end) = '\0';

    char *p1 = strchr(line, ',');
    if (!p1) {
        free(out.data);
        return -1;
    }
    *p1 = '\0';
    char *p2 = strchr(p1 + 1, ',');
    char *fps_str = NULL;
    if (p2) {
        *p2 = '\0';
        fps_str = p2 + 1;
    }

    long w_val = strtol(line, NULL, 10);
    long h_val = strtol(p1 + 1, NULL, 10);
    uint32_t w = (w_val > 0) ? (uint32_t)w_val : 640u;
    uint32_t h = (h_val > 0) ? (uint32_t)h_val : 360u;

    double fps = 24.0;
    if (fps_str && *fps_str) {
        while (*fps_str && isspace((unsigned char)*fps_str)) fps_str++;
        char *slash = strchr(fps_str, '/');
        if (slash) {
            *slash = '\0';
            double num = strtod(fps_str, NULL);
            double den = strtod(slash + 1, NULL);
            if (num > 0.0 && den > 0.0) fps = num / den;
        } else {
            double val = strtod(fps_str, NULL);
            if (val > 0.0) fps = val;
        }
    }
    fps = clamp_fps(fps);

    free(out.data);
    *out_w = w;
    *out_h = h;
    *out_fps = fps;
    return 0;
}

static int decode_with_ffmpeg(const char *path, RgbImage *out) {
    uint32_t w_u = 0, h_u = 0;
    double fps_dummy = 24.0;
    if (probe_video_posix(path, &w_u, &h_u, &fps_dummy) != 0) return -1;
    size_t w = (size_t)w_u;
    size_t h = (size_t)h_u;
    if (w == 0 || h == 0 || w > SIZE_MAX / h || (w * h) > SIZE_MAX / 3) return -1;
    size_t expected = w * h * 3;

    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char *const argv[] = {
            "ffmpeg",
            "-v", "error",
            "-noautorotate",
            "-i", (char *)path,
            "-frames:v", "1",
            "-f", "rawvideo",
            "-pix_fmt", "rgb24",
            "-",
            NULL
        };
        execvp("ffmpeg", argv);
        _exit(127);
    }

    close(pipefd[1]);
    ByteBuf buf = {0};
    if (bytebuf_reserve(&buf, expected) != 0) {
        close(pipefd[0]);
        waitpid(pid, NULL, 0);
        free(buf.data);
        return -1;
    }

    uint8_t chunk[16384];
    for (;;) {
        ssize_t r = read(pipefd[0], chunk, sizeof(chunk));
        if (r > 0) {
            if (bytebuf_append(&buf, chunk, (size_t)r) != 0) {
                close(pipefd[0]);
                waitpid(pid, NULL, 0);
                free(buf.data);
                return -1;
            }
        } else {
            break;
        }
    }
    close(pipefd[0]);

    int status = 0;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf.data);
        return -1;
    }

    if (buf.len != expected) {
        free(buf.data);
        return -1;
    }

    out->w = w;
    out->h = h;
    out->data = buf.data;
    return 0;
}
#else
static int decode_with_ffmpeg(const char *path, RgbImage *out) {
    (void)path;
    (void)out;
    return -1;
}
#endif

static int load_image(const char *path, RgbImage *out) {
    ByteBuf bytes = {0};
    if (read_entire_file(path, &bytes) != 0) {
        fprintf(stderr, "%s: failed to read file\n", path);
        free(bytes.data);
        return -1;
    }

    int rc = -1;
    const char *why = "other format";
    if (has_prefix(bytes.data, bytes.len, (const uint8_t *)"\x89PNG", 4)) {
        rc = decode_png(bytes.data, bytes.len, out);
        why = "PNG decode error";
    } else if (has_prefix(bytes.data, bytes.len, (const uint8_t *)"\xFF\xD8", 2)) {
        rc = decode_jpeg(bytes.data, bytes.len, out);
        why = "JPEG decode error";
    } else if (has_prefix(bytes.data, bytes.len, (const uint8_t *)"BM", 2)) {
        rc = decode_bmp(bytes.data, bytes.len, out);
        why = "BMP decode error";
    }

    free(bytes.data);

    if (rc == 0) return 0;

    if (getenv("OCTANT_DEBUG") != NULL) {
        fprintf(stderr, "native decoder: %s; falling back to ffmpeg\n", why);
    }

    if (decode_with_ffmpeg(path, out) == 0) {
        return 0;
    }

    fprintf(stderr, "cannot decode %s: %s; ffmpeg fallback failed\n", path, why);
    return -1;
}

/* ---------------------------------------------------------------------------
 * Octant LUT + Bayer8 + Percentile
 * --------------------------------------------------------------------------- */

static void build_octant_lut(uint32_t table[256]) {
    static const uint8_t SPECIAL_MASKS[26] = {
        0x00, 0x01, 0x02, 0x03, 0x05, 0x0A, 0x0F,
        0x14, 0x28, 0x3F, 0x40, 0x50, 0x55,
        0x5A, 0x5F, 0x80, 0xA0, 0xA5, 0xAA,
        0xAF, 0xC0, 0xF0, 0xF5, 0xFA, 0xFC, 0xFF
    };

    for (size_t mask = 0; mask < 256; mask++) {
        uint32_t cp = 0;
        switch ((uint8_t)mask) {
            case 0x00: cp = 0x0020; break;
            case 0x01: cp = 0x1CEA8; break;
            case 0x02: cp = 0x1CEAB; break;
            case 0x03: cp = 0x1FB82; break;
            case 0x05: cp = 0x2598; break;
            case 0x0A: cp = 0x259D; break;
            case 0x0F: cp = 0x2580; break;
            case 0x14: cp = 0x1FBE6; break;
            case 0x28: cp = 0x1FBE7; break;
            case 0x3F: cp = 0x1FB85; break;
            case 0x40: cp = 0x1CEA3; break;
            case 0x50: cp = 0x2596; break;
            case 0x55: cp = 0x258C; break;
            case 0x5A: cp = 0x259E; break;
            case 0x5F: cp = 0x259B; break;
            case 0x80: cp = 0x1CEA0; break;
            case 0xA0: cp = 0x2597; break;
            case 0xA5: cp = 0x259A; break;
            case 0xAA: cp = 0x2590; break;
            case 0xAF: cp = 0x259C; break;
            case 0xC0: cp = 0x2582; break;
            case 0xF0: cp = 0x2584; break;
            case 0xF5: cp = 0x2599; break;
            case 0xFA: cp = 0x259F; break;
            case 0xFC: cp = 0x2586; break;
            case 0xFF: cp = 0x2588; break;
            default: {
                size_t skipped = 0;
                for (size_t i = 0; i < 26; i++) {
                    if (SPECIAL_MASKS[i] < (uint8_t)mask) skipped++;
                }
                cp = 0x1CD00u + (uint32_t)(mask - skipped);
                break;
            }
        }
        table[mask] = cp;
    }
}

static uint32_t OCTANT_TABLE[256];

static uint8_t percentile_u8(const uint8_t *bytes, size_t len, double p) {
    size_t hist[256];
    memset(hist, 0, sizeof(hist));
    for (size_t i = 0; i < len; i++) {
        hist[bytes[i]] += 1;
    }
    size_t target = (size_t)ceil(((double)len) * p / 100.0);
    if (target < 1) target = 1;
    size_t acc = 0;
    for (size_t v = 0; v < 256; v++) {
        acc += hist[v];
        if (acc >= target) return (uint8_t)v;
    }
    return 255;
}

static void build_bayer8(uint8_t m[8][8]) {
    memset(m, 0, 64);
    size_t size = 1;
    while (size < 8) {
        for (size_t y = 0; y < size; y++) {
            for (size_t x = 0; x < size; x++) {
                uint8_t v = m[y][x];
                m[y][x] = (uint8_t)(4 * v);
                m[y][x + size] = (uint8_t)(4 * v + 2);
                m[y + size][x] = (uint8_t)(4 * v + 3);
                m[y + size][x + size] = (uint8_t)(4 * v + 1);
            }
        }
        size *= 2;
    }
}

static uint8_t BAYER8[8][8];

static int process_work_frame(
    const uint8_t *work_rgb,
    size_t work_w,
    size_t work_h,
    size_t output_width,
    size_t output_height,
    bool want_color,
    bool debug,
    uint8_t **out_bits,
    RgbImage *out_rgb
) {
    *out_bits = NULL;
    rgb_image_init(out_rgb);

    GrayBuf gray;
    graybuf_init(&gray);
    if (rgb_to_gray(work_rgb, work_w, work_h, &gray) != 0) return -1;

    size_t gray_len = gray.w * gray.h;
    int lo = (int)percentile_u8(gray.data, gray_len, 1.0);
    int p99 = (int)percentile_u8(gray.data, gray_len, 99.0);
    int hi = max_int(p99, lo + 32);

    bool flat = ((hi - lo) < (8 + 32)) && ((p99 - lo) < 8);

    GrayBuf leveled;
    if (graybuf_zeros(&leveled, work_w, work_h) != 0) {
        graybuf_free(&gray);
        return -1;
    }

    if (flat) {
        memcpy(leveled.data, gray.data, gray_len);
    } else {
        int denom = hi - lo;
        for (size_t i = 0; i < gray_len; i++) {
            int scaled = (((int)gray.data[i] - lo) * 255) / denom;
            leveled.data[i] = (uint8_t)clamp_int(scaled, 0, 255);
        }
    }
    graybuf_free(&gray);

    GrayBuf tone, small;
    graybuf_init(&tone);
    graybuf_init(&small);
    if (clahe_8x8(&leveled, 2.0f, &tone) != 0) {
        graybuf_free(&leveled);
        return -1;
    }
    graybuf_free(&leveled);

    if (resize_area_gray(&tone, output_width, output_height, &small) != 0) {
        graybuf_free(&tone);
        return -1;
    }
    graybuf_free(&tone);

    if (want_color) {
        if (resize_area_rgb(work_rgb, work_w, work_h, output_width, output_height, out_rgb) != 0) {
            graybuf_free(&small);
            return -1;
        }
    }

    size_t out_n = output_width * output_height;
    uint8_t *bits = (uint8_t *)calloc(out_n, 1);
    if (!bits) {
        graybuf_free(&small);
        rgb_image_free(out_rgb);
        return -1;
    }

    for (size_t y = 0; y < output_height; y++) {
        for (size_t x = 0; x < output_width; x++) {
            size_t i = y * output_width + x;
            float b = (float)BAYER8[y % 8][x % 8];
            float threshold = 127.5f + DITHER_AMP * 2.0f * ((b + 0.5f) / 64.0f - 0.5f);
            bits[i] = ((float)small.data[i] > threshold) ? 1u : 0u;
        }
    }

    GrayBuf smooth, blackhat, dark_lines, tophat, light_lines;
    graybuf_init(&smooth);
    graybuf_init(&blackhat);
    graybuf_init(&dark_lines);
    graybuf_init(&tophat);
    graybuf_init(&light_lines);

    if (gaussian_blur(&small, 0.6, &smooth) != 0 ||
        morph_blackhat_3x3(&smooth, &blackhat) != 0 ||
        morph_tophat_3x3(&smooth, &tophat) != 0) {
        graybuf_free(&small); graybuf_free(&smooth); graybuf_free(&blackhat); graybuf_free(&tophat);
        free(bits); rgb_image_free(out_rgb);
        return -1;
    }
    graybuf_free(&small);
    graybuf_free(&smooth);

    double otsu = otsu_threshold(&blackhat);
    double otsu_light = otsu_threshold(&tophat);

    double d_thresh = otsu > LINE_MIN_RESPONSE ? otsu : LINE_MIN_RESPONSE;
    double l_thresh = otsu_light > LIGHT_LINE_MIN_RESPONSE ? otsu_light : LIGHT_LINE_MIN_RESPONSE;

    if (threshold_binary(&blackhat, d_thresh, &dark_lines) != 0 ||
        threshold_binary(&tophat, l_thresh, &light_lines) != 0) {
        graybuf_free(&blackhat); graybuf_free(&tophat);
        graybuf_free(&dark_lines); graybuf_free(&light_lines);
        free(bits); rgb_image_free(out_rgb);
        return -1;
    }
    graybuf_free(&blackhat);
    graybuf_free(&tophat);

    uint8_t *dark_strokes = keep_coherent_strokes(&dark_lines, 3, 3);
    uint8_t *light_strokes = keep_coherent_strokes(&light_lines, 3, 3);
    graybuf_free(&dark_lines);
    graybuf_free(&light_lines);

    if (!dark_strokes || !light_strokes) {
        free(dark_strokes); free(light_strokes);
        free(bits); rgb_image_free(out_rgb);
        return -1;
    }

    size_t drawn = 0;
    for (size_t i = 0; i < out_n; i++) {
        if (dark_strokes[i]) {
            if (bits[i] != 0) drawn++;
            bits[i] = 0;
        } else if (light_strokes[i]) {
            bits[i] = 1;
        }
    }

    free(dark_strokes);
    free(light_strokes);

    uint8_t *before = (uint8_t *)malloc(out_n);
    if (!before) {
        free(bits); rgb_image_free(out_rgb);
        return -1;
    }
    memcpy(before, bits, out_n);

    size_t removed = 0;
    if (output_height >= 2 && output_width >= 2) {
        for (size_t y = 1; y < output_height - 1; y++) {
            for (size_t x = 1; x < output_width - 1; x++) {
                uint8_t sum = 0;
                for (size_t dy = 0; dy < 3; dy++) {
                    for (size_t dx = 0; dx < 3; dx++) {
                        sum += before[(y + dy - 1) * output_width + (x + dx - 1)];
                    }
                }
                size_t i = y * output_width + x;
                if (before[i] == 1 && sum == 1) {
                    bits[i] = 0;
                    removed++;
                } else if (before[i] == 0 && sum == 8) {
                    bits[i] = 1;
                    removed++;
                }
            }
        }
    }
    free(before);

    if (debug) {
        fprintf(stderr, "levels: %d..%d, otsu: %.0f/%.0f, dark line px: %zu, specks removed: %zu\n",
                lo, hi, otsu, otsu_light, drawn, removed);
    }

    *out_bits = bits;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Colour Layer + Frame Renderer
 * --------------------------------------------------------------------------- */

typedef enum {
    COLOR_MONO = 0,
    COLOR_ANSI16,
    COLOR_ANSI256,
    COLOR_TRUE
} ColorMode;

static ColorMode detect_color_mode(void) {
    const char *colorterm = getenv("COLORTERM");
    if (colorterm && (str_contains_ci(colorterm, "truecolor") || str_contains_ci(colorterm, "24bit"))) {
        return COLOR_TRUE;
    }
    const char *term = getenv("TERM");
    if (term && str_contains_ci(term, "256color")) {
        return COLOR_ANSI256;
    }
    if (term && term[0] != '\0' && strcmp(term, "dumb") != 0) {
        return COLOR_ANSI16;
    }
    return COLOR_MONO;
}

static float srgb_to_linear(float c) {
    if (c <= 0.04045f) return c / 12.92f;
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb(float c) {
    c = clamp_f32(c, 0.0f, 1.0f);
    if (c <= 0.0031308f) return c * 12.92f;
    return 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

static float lab_f(float t) {
    if (t > 0.008856f) return cbrtf(t);
    return 7.787f * t + 16.0f / 116.0f;
}

static float lab_inv_f(float t) {
    float t3 = t * t * t;
    if (t3 > 0.008856f) return t3;
    return (t - 16.0f / 116.0f) / 7.787f;
}

static void lin_to_lab(const float lin[3], float out_lab[3]) {
    float r = lin[0];
    float g = lin[1];
    float b = lin[2];

    float x =(0.4124564f * r + 0.3575761f * g + 0.1804375f * b) / 0.95047f;
    float y = (0.2126729f * r + 0.7151522f * g + 0.0721750f * b);
    float z = (0.0193339f * r + 0.1191920f * g + 0.9503041f * b) / 1.08883f;

    float fx = lab_f(x);
    float fy = lab_f(y);
    float fz = lab_f(z);

    out_lab[0] = 116.0f * fy - 16.0f;
    out_lab[1] = 500.0f * (fx - fy);
    out_lab[2] = 200.0f * (fy - fz);
}

static void rgb_to_lab(const float rgb[3], float out_lab[3]) {
    float lin[3] = {
        srgb_to_linear(rgb[0]),
        srgb_to_linear(rgb[1]),
        srgb_to_linear(rgb[2])
    };
    lin_to_lab(lin, out_lab);
}

static void lab_to_rgb(const float lab[3], float out_rgb[3]) {
    float fy = (lab[0] + 16.0f) / 116.0f;
    float fx = fy + lab[1] / 500.0f;
    float fz = fy - lab[2] / 200.0f;

    float x = lab_inv_f(fx) * 0.95047f;
    float y = lab_inv_f(fy);
    float z = lab_inv_f(fz) * 1.08883f;

    out_rgb[0] = linear_to_srgb(3.2404542f * x - 1.5371385f * y - 0.4985314f * z);
    out_rgb[1] = linear_to_srgb(-0.9692660f * x + 1.8760108f * y + 0.0415560f * z);
    out_rgb[2] = linear_to_srgb(0.0556434f * x - 0.2040259f * y + 1.0572252f * z);
}

static float dist2_2d(const float a[2], const float b[2]) {
    float dx = a[0] - b[0];
    float dy = a[1] - b[1];
    return dx * dx + dy * dy;
}

static size_t nearest_center_2d(const float (*centers)[2], size_t k, const float p[2]) {
    size_t best = 0;
    float best_d = FLT_MAX;
    for (size_t i = 0; i < k; i++) {
        float d = dist2_2d(centers[i], p);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

static float (*kmeans_centers_2d(const float (*points)[2], size_t n, size_t k, size_t iters, size_t *out_k))[2] {
    *out_k = 0;
    if (n == 0 || k == 0) return NULL;
    size_t actual_k = min_size(k, n);
    if (actual_k < 1) actual_k = 1;

    float (*centers)[2] = (float (*)[2])malloc(actual_k * sizeof(float[2]));
    float *d_arr = (float *)malloc(n * sizeof(float));
    float (*sum)[2] = (float (*)[2])malloc(actual_k * sizeof(float[2]));
    size_t *cnt = (size_t *)malloc(actual_k * sizeof(size_t));

    if (!centers || !d_arr || !sum || !cnt) {
        free(centers); free(d_arr); free(sum); free(cnt);
        return NULL;
    }

    uint64_t state = 0x9E3779B97F4A7C15ULL;
    size_t c_len = 0;
    size_t idx0 = (size_t)((((double)((state ^ (state << 13)) >> 11)) / (double)(1ULL << 53)) * (double)n) % n;
    centers[c_len][0] = points[idx0][0];
    centers[c_len][1] = points[idx0][1];
    c_len++;

    while (c_len < actual_k) {
        double total = 0.0;
        for (size_t i = 0; i < n; i++) {
            float min_d = FLT_MAX;
            for (size_t c = 0; c < c_len; c++) {
                float dd = dist2_2d(points[i], centers[c]);
                if (dd < min_d) min_d = dd;
            }
            d_arr[i] = min_d;
            total += (double)min_d;
        }
        if (total <= 0.0) break;

        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        double rnd_val = (double)(state >> 11) / (double)(1ULL << 53);
        double target = rnd_val * total;
        size_t chosen = n - 1;
        for (size_t i = 0; i < n; i++) {
            target -= (double)d_arr[i];
            if (target <= 0.0) {
                chosen = i;
                break;
            }
        }
        centers[c_len][0] = points[chosen][0];
        centers[c_len][1] = points[chosen][1];
        c_len++;
    }

    for (size_t it = 0; it < iters; it++) {
        memset(sum, 0, c_len * sizeof(float[2]));
        memset(cnt, 0, c_len * sizeof(size_t));
        for (size_t i = 0; i < n; i++) {
            size_t ci = nearest_center_2d(centers, c_len, points[i]);
            sum[ci][0] += points[i][0];
            sum[ci][1] += points[i][1];
            cnt[ci] += 1;
        }
        for (size_t i = 0; i < c_len; i++) {
            if (cnt[i] > 0) {
                centers[i][0] = sum[i][0] / (float)cnt[i];
                centers[i][1] = sum[i][1] / (float)cnt[i];
            }
        }
    }

    free(d_arr);
    free(sum);
    free(cnt);
    *out_k = c_len;
    return centers;
}

static void separate_lightness(float (*fg)[3], float (*bg)[3], size_t count, float min_gap) {
    for (size_t i = 0; i < count; i++) {
        float gap = fg[i][0] - bg[i][0];
        if (gap < min_gap) {
            float half = (min_gap - gap) / 2.0f;
            fg[i][0] = clamp_f32(fg[i][0] + half, 0.0f, 100.0f);
            bg[i][0] = clamp_f32(bg[i][0] - half, 0.0f, 100.0f);
        }
    }
}

static int cell_colors_lab(
    const uint8_t *bits,
    const uint8_t *rgb,
    size_t width,
    size_t cols,
    size_t rows,
    size_t sub_w,
    size_t sub_h,
    float (**out_fg)[3],
    float (**out_bg)[3]
) {
    size_t ncells = cols * rows;
    float (*fg)[3] = (float (*)[3])malloc(ncells * sizeof(float[3]));
    float (*bg)[3] = (float (*)[3])malloc(ncells * sizeof(float[3]));
    if (!fg || !bg) {
        free(fg);
        free(bg);
        return -1;
    }

    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < cols; c++) {
            float sum_on[3] = {0.0f, 0.0f, 0.0f};
            float sum_off[3] = {0.0f, 0.0f, 0.0f};
            float n_on = 0.0f;
            float n_off = 0.0f;

            for (size_t dy = 0; dy < sub_h; dy++) {
                for (size_t dx = 0; dx < sub_w; dx++) {
                    size_t i = (r * sub_h + dy) * width + c * sub_w + dx;
                    float px[3] = {
                        (float)rgb[i * 3] / 255.0f,
                        (float)rgb[i * 3 + 1] / 255.0f,
                        (float)rgb[i * 3 + 2] / 255.0f
                    };
                    if (bits[i] != 0) {
                        for (int k = 0; k < 3; k++) sum_on[k] += px[k];
                        n_on += 1.0f;
                    } else {
                        for (int k = 0; k < 3; k++) sum_off[k] += px[k];
                        n_off += 1.0f;
                    }
                }
            }

            float total = n_on + n_off;
            float mean[3] = {
                (sum_on[0] + sum_off[0]) / total,
                (sum_on[1] + sum_off[1]) / total,
                (sum_on[2] + sum_off[2]) / total
            };
            float on_c[3], off_c[3];
            if (n_on > 0.0f) {
                on_c[0] = sum_on[0] / n_on;
                on_c[1] = sum_on[1] / n_on;
                on_c[2] = sum_on[2] / n_on;
            } else {
                on_c[0] = mean[0]; on_c[1] = mean[1]; on_c[2] = mean[2];
            }
            if (n_off > 0.0f) {
                off_c[0] = sum_off[0] / n_off;
                off_c[1] = sum_off[1] / n_off;
                off_c[2] = sum_off[2] / n_off;
            } else {
                off_c[0] = mean[0]; off_c[1] = mean[1]; off_c[2] = mean[2];
            }

            size_t cell = r * cols + c;
            rgb_to_lab(on_c, fg[cell]);
            rgb_to_lab(off_c, bg[cell]);
        }
    }

    separate_lightness(fg, bg, ncells, MIN_LIGHTNESS_GAP);

    size_t npts = ncells * 2;
    float (*points)[2] = (float (*)[2])malloc(npts * sizeof(float[2]));
    if (points) {
        for (size_t i = 0; i < ncells; i++) {
            points[i][0] = fg[i][1];
            points[i][1] = fg[i][2];
            points[ncells + i][0] = bg[i][1];
            points[ncells + i][1] = bg[i][2];
        }
        size_t actual_k = 0;
        float (*centers)[2] = kmeans_centers_2d(points, npts, COLOR_CLUSTERS, 16, &actual_k);
        if (centers && actual_k > 0) {
            for (size_t i = 0; i < ncells; i++) {
                float p_fg[2] = {fg[i][1], fg[i][2]};
                size_t cf = nearest_center_2d(centers, actual_k, p_fg);
                fg[i][1] = centers[cf][0];
                fg[i][2] = centers[cf][1];

                float p_bg[2] = {bg[i][1], bg[i][2]};
                size_t cb = nearest_center_2d(centers, actual_k, p_bg);
                bg[i][1] = centers[cb][0];
                bg[i][2] = centers[cb][1];
            }
            separate_lightness(fg, bg, ncells, MIN_LIGHTNESS_GAP);
        }
        free(centers);
        free(points);
    }

    *out_fg = fg;
    *out_bg = bg;
    return 0;
}

typedef struct {
    uint8_t idx;
    float lab[3];
} Palette256Entry;

typedef struct {
    uint32_t fg_code;
    uint32_t bg_code;
    float lab[3];
} Palette16Entry;

typedef struct {
    ColorMode mode;
    Palette256Entry palette256[240];
    size_t palette256_len;
    Palette16Entry palette16[16];
    float pal16_lin[16][3];
    /* mix16[f][b][i]: Lab of i/32 foreground + (32-i)/32 background, blended in linear light */
    float mix16[16][16][33][3];
    float lin_lut[256];
} Styler;

static void styler_init(Styler *st, ColorMode mode) {
    st->mode = mode;
    st->palette256_len = 0;

    static const uint8_t ansi16_rgb[16][3] = {
        {  0,   0,   0},
        {205,   0,   0},
        {  0, 205,   0},
        {205, 205,   0},
        {  0,   0, 238},
        {205,   0, 205},
        {  0, 205, 205},
        {229, 229, 229},
        {127, 127, 127},
        {255,   0,   0},
        {  0, 255,   0},
        {255, 255,   0},
        { 92,  92, 255},
        {255,   0, 255},
        {  0, 255, 255},
        {255, 255, 255}
    };

    for (size_t i = 0; i < 16; i++) {
        float rgb[3] = {
            (float)ansi16_rgb[i][0] / 255.0f,
            (float)ansi16_rgb[i][1] / 255.0f,
            (float)ansi16_rgb[i][2] / 255.0f
        };

        st->palette16[i].fg_code =
            i < 8 ? (uint32_t)(30 + i) : (uint32_t)(90 + i - 8);
        st->palette16[i].bg_code =
            i < 8 ? (uint32_t)(40 + i) : (uint32_t)(100 + i - 8);

        rgb_to_lab(rgb, st->palette16[i].lab);
        for (int k = 0; k < 3; k++) st->pal16_lin[i][k] = srgb_to_linear(rgb[k]);
    }

    if (mode == COLOR_ANSI16) {
        for (size_t v = 0; v < 256; v++) {
            st->lin_lut[v] = srgb_to_linear((float)v / 255.0f);
        }
        for (size_t f = 0; f < 16; f++) {
            for (size_t b = 0; b < 16; b++) {
                for (size_t k = 0; k <= 32; k++) {
                    float lin[3];
                    for (int c = 0; c < 3; c++) {
                        lin[c] = ((float)k * st->pal16_lin[f][c] +
                                  (float)(32 - k) * st->pal16_lin[b][c]) / 32.0f;
                    }
                    lin_to_lab(lin, st->mix16[f][b][k]);
                }
            }
        }
    }

    if (mode == COLOR_ANSI256) {
        static const uint8_t LEVELS[6] = {0, 95, 135, 175, 215, 255};
        size_t p_idx = 0;
        for (uint16_t i = 16; i <= 255; i++) {
            uint8_t rgb_u8[3];
            if (i < 232) {
                size_t n = (size_t)(i - 16);
                rgb_u8[0] = LEVELS[n / 36];
                rgb_u8[1] = LEVELS[(n / 6) % 6];
                rgb_u8[2] = LEVELS[n % 6];
            } else {
                uint8_t g = (uint8_t)(8 + 10 * (i - 232));
                rgb_u8[0] = g;
                rgb_u8[1] = g;
                rgb_u8[2] = g;
            }
            float rgb_f[3] = {
                (float)rgb_u8[0] / 255.0f,
                (float)rgb_u8[1] / 255.0f,
                (float)rgb_u8[2] / 255.0f
            };
            st->palette256[p_idx].idx = (uint8_t)i;
            rgb_to_lab(rgb_f, st->palette256[p_idx].lab);
            p_idx++;
        }
        st->palette256_len = p_idx;
    }
}

static uint32_t styler_rgb_code(const Styler *st, const float lab[3]) {
    if (st->mode == COLOR_TRUE) {
        float c[3];
        lab_to_rgb(lab, c);
        uint32_t r = (uint32_t)clamp_f32(roundf(c[0] * 255.0f), 0.0f, 255.0f);
        uint32_t g = (uint32_t)clamp_f32(roundf(c[1] * 255.0f), 0.0f, 255.0f);
        uint32_t b = (uint32_t)clamp_f32(roundf(c[2] * 255.0f), 0.0f, 255.0f);
        return (r << 16) | (g << 8) | b;
    } else if (st->mode == COLOR_ANSI256) {
        uint32_t best = 16;
        float best_d = FLT_MAX;
        for (size_t i = 0; i < st->palette256_len; i++) {
            const float *p = st->palette256[i].lab;
            float d0 = p[0] - lab[0];
            float d1 = p[1] - lab[1];
            float d2 = p[2] - lab[2];
            float d = d0 * d0 + d1 * d1 + d2 * d2;
            if (d < best_d) {
                best_d = d;
                best = (uint32_t)st->palette256[i].idx;
            }
        }
        return best;
    }
    return 0;
}

static float lab_chroma(const float lab[3]) {
    return sqrtf(lab[1] * lab[1] + lab[2] * lab[2]);
}

static size_t ansi16_nearest_index(const Styler *st, const float lab[3], bool is_fg) {
    float chroma = lab_chroma(lab);
    bool is_neutral = (chroma < ANSI16_MIN_CHROMA);

    size_t best = 0;
    float best_d = FLT_MAX;

    for (size_t i = 0; i < 16; i++) {
        const float *p = st->palette16[i].lab;
        float p_chroma = lab_chroma(p);

        /* Match neutral vs chromatic colors against the 16-color palette */
        if (is_neutral && p_chroma > ANSI16_MIN_CHROMA * 0.75f) continue;
        if (!is_neutral && p_chroma < ANSI16_MIN_CHROMA * 0.4f) continue;

        float d0 = p[0] - lab[0];
        float d1 = p[1] - lab[1];
        float d2 = p[2] - lab[2];
        float d = d0 * d0 + d1 * d1 + d2 * d2;

        /* Slight preference toward bright colors (8..15) for fg and dark/mid (0..7) for bg
           without overriding hue matching */
        if (is_fg && i < 8) d += 60.0f;
        if (!is_fg && i >= 8) d += 60.0f;

        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }

    /* Fallback across all 16 entries if filter found nothing */
    if (best_d == FLT_MAX) {
        for (size_t i = 0; i < 16; i++) {
            const float *p = st->palette16[i].lab;
            float d0 = p[0] - lab[0];
            float d1 = p[1] - lab[1];
            float d2 = p[2] - lab[2];
            float d = d0 * d0 + d1 * d1 + d2 * d2;
            if (d < best_d) {
                best_d = d;
                best = i;
            }
        }
    }

    return best;
}

static uint32_t styler_fg(const Styler *st, const float lab[3]) {
    if (st->mode == COLOR_ANSI16) {
        size_t idx = ansi16_nearest_index(st, lab, true);
        return st->palette16[idx].fg_code;
    }

    return styler_rgb_code(st, lab);
}

static uint32_t styler_bg(const Styler *st, const float lab[3]) {
    if (st->mode == COLOR_ANSI16) {
        size_t idx = ansi16_nearest_index(st, lab, false);
        return st->palette16[idx].bg_code;
    }

    return styler_rgb_code(st, lab);
}

static void styler_append_sgr(const Styler *st, ByteBuf *out, bool is_fg, uint32_t code, bool *first_param) {
    if (!(*first_param)) {
        bytebuf_push_u8(out, ';');
    }
    *first_param = false;
    if (st->mode == COLOR_TRUE) {
        bytebuf_printf(out, "%d;2;%u;%u;%u",
                       is_fg ? 38 : 48,
                       (code >> 16) & 255u,
                       (code >> 8) & 255u,
                       code & 255u);
    } else if (st->mode == COLOR_ANSI256) {
        bytebuf_printf(out, "%d;5;%u", is_fg ? 38 : 48, code);
    } else {
        bytebuf_printf(out, "%u", code);
    }
}

/* ANSI-16 cell colouring.
 * The 16-colour palette is saturated and has no mid tones, so a plain
 * nearest-colour match collapses everything desaturated to grey. Instead:
 *   - the target chroma is boosted so hue survives the match,
 *   - flat cells (mask 0x00/0xFF) are dithered between TWO palette colours
 *     (ordered pattern), which gives dark/pastel hues via blending,
 *   - edge cells keep the line/edge mask and only pick fg/bg for it. */
#define ANSI16_BRIGHT_BG 1      /* 0: restrict bg to colours 0..7 for old terminals */
#define ANSI16_FIDELITY 0.35f
#define ANSI16_CHROMA_BOOST 1.4f
#define ANSI16_L_WEIGHT 0.7f      /* <1: hue/chroma matter more than lightness -> less grey */
#define ANSI16_LEVEL_STEP 4       /* coverage steps in 1/32 units (4 = 1/8): coarser = less dot noise, more banding */
#define ANSI16_MIX_PENALTY 3.0f
#define ANSI16_PAIR_PENALTY 0.05f

static float lab_d2(const float a[3], const float b[3]) {
    float d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    return d0 * d0 + d1 * d1 + d2 * d2;
}

static float lab_d2w(const float a[3], const float b[3]) {
    float dl = a[0] - b[0], da = a[1] - b[1], db = a[2] - b[2];
    /* dl = target - mix; a mix brighter than the target (dl<0) shows up as glowing
     * dots on dark areas, so it is punished harder than a mix that is too dark */
    float wl = (dl < -6.0f) ? 3.0f * ANSI16_L_WEIGHT : ANSI16_L_WEIGHT;
    return wl * dl * dl + da * da + db * db;
}

static void ansi16_pick(const Styler *st, const uint8_t *pixels, const uint8_t *rgb,
                        size_t w, size_t r, size_t c, size_t sub_w, size_t sub_h,
                        uint8_t *mask, uint32_t *fg_code, uint32_t *bg_code) {
    size_t n_sub = sub_w * sub_h;
    uint8_t full_mask = (uint8_t)((1u << n_sub) - 1u);
    float on[3] = {0, 0, 0}, off[3] = {0, 0, 0};
    int n_on = 0, n_off = 0;

    for (size_t dy = 0; dy < sub_h; dy++) {
        for (size_t dx = 0; dx < sub_w; dx++) {
            size_t i = (r * sub_h + dy) * w + c * sub_w + dx;
            float *dst = pixels[i] ? on : off;
            for (int k = 0; k < 3; k++) dst[k] += st->lin_lut[rgb[i * 3 + k]];
            if (pixels[i]) n_on++; else n_off++;
        }
    }

    float mean_lin[3], mean_lab[3], on_lab[3] = {0, 0, 0}, off_lab[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) mean_lin[k] = (on[k] + off[k]) / (float)n_sub;
    lin_to_lab(mean_lin, mean_lab);
    mean_lab[1] *= ANSI16_CHROMA_BOOST; mean_lab[2] *= ANSI16_CHROMA_BOOST;
    if (n_on > 0) {
        float t[3] = {on[0] / n_on, on[1] / n_on, on[2] / n_on};
        lin_to_lab(t, on_lab);
        on_lab[1] *= ANSI16_CHROMA_BOOST; on_lab[2] *= ANSI16_CHROMA_BOOST;
    }
    if (n_off > 0) {
        float t[3] = {off[0] / n_off, off[1] / n_off, off[2] / n_off};
        lin_to_lab(t, off_lab);
        off_lab[1] *= ANSI16_CHROMA_BOOST; off_lab[2] *= ANSI16_CHROMA_BOOST;
    }

    size_t bmax = ANSI16_BRIGHT_BG ? 16 : 8;
    float best = FLT_MAX;
    size_t bf = 0, bb = 0, bk = 0;

    if (*mask == 0x00 || *mask == full_mask) {
        /* flat cell: pick the pair and a fine coverage (1/32 steps), then let the
         * global 8x8 Bayer matrix decide per pixel -> smooth tones, dark hues
         * (e.g. 1/32 blue over black) and no per-cell stripes */
        for (size_t f = 0; f < 16; f++) {
            for (size_t b = 0; b < bmax; b++) {
                if (ANSI16_BRIGHT_BG && f > b) continue; /* (f,b,i) == (b,f,32-i) */
                bool chroma_pair = false;
                float pair_pen = 0.0f;
                if (f != b) {
                    const float *pf = st->palette16[f].lab, *pb = st->palette16[b].lab;
                    if (lab_chroma(pf) > 30.0f && lab_chroma(pb) > 30.0f) {
                        float da = pf[1] - pb[1], db = pf[2] - pb[2];
                        pair_pen = ANSI16_PAIR_PENALTY * (da * da + db * db);
                        chroma_pair = true;
                    }
                }
                (void)chroma_pair;
                for (size_t i = 0; i <= 32; i += ANSI16_LEVEL_STEP) {
                    if ((i == 0 && f != 0) || (i == 32 && b != 0)) continue; /* unused colour */
                    if (f == b && i != 0 && i != 32) continue;
                    float cost = lab_d2w(mean_lab, st->mix16[f][b][i]);
                    if (i != 0 && i != 32) cost += ANSI16_MIX_PENALTY + pair_pen;
                    if (cost < best) { best = cost; bf = f; bb = b; bk = i; }
                }
            }
        }
        float alpha = (float)bk / 32.0f;
        uint8_t m = 0;
        for (size_t dy = 0; dy < sub_h; dy++) {
            for (size_t dx = 0; dx < sub_w; dx++) {
                size_t px = c * sub_w + dx;
                size_t py = r * sub_h + dy;
                float thr = ((float)BAYER8[py & 7][px & 7] + 0.5f) / 64.0f;
                if (alpha > thr) m |= (uint8_t)(1u << (dy * sub_w + dx));
            }
        }
        *mask = m;
    } else {
        float d_on[16], d_off[16];
        size_t cov = (size_t)((n_on * 32 + (int)(n_sub / 2)) / (int)n_sub);
        if (cov > 32u) cov = 32u;
        for (size_t i = 0; i < 16; i++) {
            d_on[i]  = lab_d2(on_lab,  st->palette16[i].lab);
            d_off[i] = lab_d2(off_lab, st->palette16[i].lab);
        }
        for (size_t f = 0; f < 16; f++) {
            for (size_t b = 0; b < bmax; b++) {
                float cost = lab_d2w(mean_lab, st->mix16[f][b][cov]) +
                             ANSI16_FIDELITY * ((float)n_on * d_on[f] + (float)n_off * d_off[b]) / (float)n_sub;
                if (cost < best) { best = cost; bf = f; bb = b; }
            }
        }
    }
    *fg_code = st->palette16[bf].fg_code;
    *bg_code = st->palette16[bb].bg_code;
}


/* ---- ANSI-16 mode 2: per-cell best colour pair + error diffusion --------------------
 * For every cell the 8 sub-pixels (error-adjusted) pick the best (fg,bg) pair out of all
 * 16x16 colours, then each pixel takes the nearer of the two and its residual is diffused
 * (Floyd-Steinberg, linear light) to the pixels to the right / below. Because the pair is
 * re-chosen per cell from the diffused values, a hue that is not in the palette (sky blue)
 * is built from several different pairs spread over space instead of one fixed pattern. */
#ifndef ANSI16_MODE
#define ANSI16_MODE 2          /* 1 = ordered-dither version, 2 = error-diffusion version */
#endif
#define ANSI16_DIFFUSE 0.70f   /* fraction of the residual that is diffused (lower = less grain, less exact colour) */
#define ANSI16_D_STICK 0.90f   /* cost factor when a cell keeps the left/upper neighbour's colour pair (<1 = calmer) */
#define ANSI16_D_SAT 1.30f      /* >1 pushes colours slightly more saturated before matching (fights grey) */
#define ANSI16_D_LW 0.8f       /* lightness weight in the pair search (colour weight is 1) */

static uint32_t GLYPH_TABLES[OCT_GLYPH_COUNT][256];

static inline const uint32_t *glyph_lut_for(OctGlyphMode mode) {
    int idx = (int)mode;
    if (idx < 0 || idx >= (int)OCT_GLYPH_COUNT) idx = 0;
    return GLYPH_TABLES[idx];
}

static int ansi16_diffuse_frame(const Styler *st, const uint8_t *rgb, size_t w,
                                size_t cols, size_t rows, size_t sub_w, size_t sub_h,
                                uint8_t *cmask, uint8_t *cfg, uint8_t *cbg) {
    size_t h = rows * sub_h;
    size_t n_sub = sub_w * sub_h;
    float *E = (float *)calloc(w * h * 3, sizeof(float));
    if (!E) return -1;
    const size_t bmax = ANSI16_BRIGHT_BG ? 16 : 8;
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < cols; c++) {
            float dist[8][16];
            for (size_t dy = 0; dy < sub_h; dy++) {
                for (size_t dx = 0; dx < sub_w; dx++) {
                    size_t p = dy * sub_w + dx;
                    size_t x = c * sub_w + dx, y = r * sub_h + dy;
                    size_t i = y * w + x;
                    float lin[3], lab[3];
                    for (int k = 0; k < 3; k++) {
                        float v = st->lin_lut[rgb[i * 3 + k]] + E[i * 3 + k];
                        lin[k] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
                    }
                    lin_to_lab(lin, lab); lab[1] *= ANSI16_D_SAT; lab[2] *= ANSI16_D_SAT;
                    for (size_t q = 0; q < 16; q++) {
                        const float *pl = st->palette16[q].lab;
                        float dl = lab[0] - pl[0], da = lab[1] - pl[1], db = lab[2] - pl[2];
                        dist[p][q] = ANSI16_D_LW * dl * dl + da * da + db * db;
                    }
                }
            }
            float best = FLT_MAX; size_t bf = 0, bb = 0;
            for (size_t f = 0; f < 16; f++) {
                for (size_t b = 0; b < bmax; b++) {
                    if (ANSI16_BRIGHT_BG && f > b) continue;
                    float sum = 0.0f;
                    for (size_t p = 0; p < n_sub; p++) sum += dist[p][f] < dist[p][b] ? dist[p][f] : dist[p][b];
                    if ((c > 0 && f == cfg[r * cols + c - 1] && b == cbg[r * cols + c - 1]) ||
                        (r > 0 && f == cfg[(r - 1) * cols + c] && b == cbg[(r - 1) * cols + c]))
                        sum *= ANSI16_D_STICK;
                    if (sum < best) { best = sum; bf = f; bb = b; }
                }
            }
            /* assign pixels in raster order inside the cell, diffusing as we go */
            uint8_t m = 0;
            for (size_t dy = 0; dy < sub_h; dy++) {
                for (size_t dx = 0; dx < sub_w; dx++) {
                    size_t p = dy * sub_w + dx;
                    size_t x = c * sub_w + dx, y = r * sub_h + dy;
                    size_t i = y * w + x;
                    float lin[3], lab[3];
                    for (int k = 0; k < 3; k++) {
                        float v = st->lin_lut[rgb[i * 3 + k]] + E[i * 3 + k];
                        lin[k] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
                    }
                    lin_to_lab(lin, lab); lab[1] *= ANSI16_D_SAT; lab[2] *= ANSI16_D_SAT;
                    float df, dbk;
                    {
                        const float *pl = st->palette16[bf].lab;
                        float dl = lab[0] - pl[0], da = lab[1] - pl[1], db = lab[2] - pl[2];
                        df = ANSI16_D_LW * dl * dl + da * da + db * db;
                        pl = st->palette16[bb].lab;
                        dl = lab[0] - pl[0]; da = lab[1] - pl[1]; db = lab[2] - pl[2];
                        dbk = ANSI16_D_LW * dl * dl + da * da + db * db;
                    }
                    size_t pick = (df <= dbk) ? bf : bb;
                    if (df <= dbk) m |= (uint8_t)(1u << p);
                    float res[3];
                    for (int k = 0; k < 3; k++) {
                        float want = st->lin_lut[rgb[i * 3 + k]] + E[i * 3 + k];
                        float r_ = (want - st->pal16_lin[pick][k]) * ANSI16_DIFFUSE;
                        if (r_ > 0.5f) r_ = 0.5f; else if (r_ < -0.5f) r_ = -0.5f;
                        res[k] = r_;
                    }
                    bool has_r = x + 1 < w, has_d = y + 1 < h;
                    size_t cell_x0 = c * sub_w;
                    bool bl_done = (x == cell_x0);
                    float wr = 7.0f / 16.0f, wbl = 3.0f / 16.0f, wb = 5.0f / 16.0f, wbr = 1.0f / 16.0f;
                    if (!has_r) { wb += wr; wr = 0; }
                    if (!has_d) { wr += wbl + wb + wbr; wbl = wb = wbr = 0; if (!has_r) wr = 0; }
                    else {
                        if (x == 0 || bl_done) { wb += wbl; wbl = 0; }
                        if (!has_r) { wb += wbr; wbr = 0; }
                    }
                    for (int k = 0; k < 3; k++) {
                        if (wr  > 0) E[(y * w + x + 1) * 3 + k] += res[k] * wr;
                        if (wbl > 0) E[((y + 1) * w + x - 1) * 3 + k] += res[k] * wbl;
                        if (wb  > 0) E[((y + 1) * w + x) * 3 + k] += res[k] * wb;
                        if (wbr > 0) E[((y + 1) * w + x + 1) * 3 + k] += res[k] * wbr;
                    }
                }
            }
            size_t cell = r * cols + c;
            cmask[cell] = m;
            cfg[cell] = (uint8_t)bf;
            cbg[cell] = (uint8_t)bb;
        }
    }
    free(E);
    return 0;
}

static int render_frame_into(
    ByteBuf *out,
    const uint8_t *pixels,
    const uint8_t *rgb,
    size_t w,
    size_t cols,
    size_t rows,
    const Styler *styler,
    bool want_color,
    int ansi16_algo,
    bool trailing_newline,
    OctGlyphMode glyph_mode
) {
    size_t sub_w = 2u, sub_h = 4u;
    oct_glyph_subdims(glyph_mode, &sub_w, &sub_h);
    uint8_t full_mask = oct_glyph_full_mask(glyph_mode);
    const uint32_t *lut = glyph_lut_for(glyph_mode);
    float (*cell_fg)[3] = NULL;
    float (*cell_bg)[3] = NULL;
    bool ansi16 = (styler->mode == COLOR_ANSI16);
    uint8_t *d_mask = NULL, *d_fg = NULL, *d_bg = NULL;
    if (ansi16 && want_color && ansi16_algo == 2) {
        size_t nc = rows * cols;
        d_mask = (uint8_t *)malloc(nc * 3);
        if (!d_mask) return -1;
        d_fg = d_mask + nc; d_bg = d_mask + 2 * nc;
        if (ansi16_diffuse_frame(styler, rgb, w, cols, rows, sub_w, sub_h, d_mask, d_fg, d_bg) != 0) { free(d_mask); return -1; }
    }
    if (want_color && !ansi16) {
        if (cell_colors_lab(pixels, rgb, w, cols, rows, sub_w, sub_h, &cell_fg, &cell_bg) != 0) {
            return -1;
        }
    }

    static const uint8_t MONO_PREFIX[] = "\x1b[38;2;255;241;204;48;2;7;59;99m";
    static const uint8_t RESET_SEQ[] = "\x1b[0m";

    for (size_t r = 0; r < rows; r++) {
        if (!want_color) {
            if (bytebuf_append(out, MONO_PREFIX, sizeof(MONO_PREFIX) - 1) != 0) {
                free(cell_fg); free(cell_bg); free(d_mask);
                return -1;
            }
        }

        bool has_fg = false;
        uint32_t cur_fg = 0;
        bool has_bg = false;
        uint32_t cur_bg = 0;

        for (size_t c = 0; c < cols; c++) {
            size_t x = c * sub_w;
            size_t y = r * sub_h;

            uint8_t mask = 0;
            for (size_t dy = 0; dy < sub_h; dy++) {
                for (size_t dx = 0; dx < sub_w; dx++) {
                    if (pixels[(y + dy) * w + x + dx] != 0) {
                        mask |= (uint8_t)(1u << (dy * sub_w + dx));
                    }
                }
            }

            if (want_color) {
                size_t cell = r * cols + c;
                bool any_param = false;
                bool first = true;
                uint32_t p_fg = 0, p_bg = 0;
                if (d_mask) {
                    mask = d_mask[cell];
                    p_fg = styler->palette16[d_fg[cell]].fg_code;
                    p_bg = styler->palette16[d_bg[cell]].bg_code;
                } else if (ansi16) {
                    ansi16_pick(styler, pixels, rgb, w, r, c, sub_w, sub_h, &mask, &p_fg, &p_bg);
                }

                if (mask != 0) {
                    uint32_t code = ansi16 ? p_fg : styler_fg(styler, cell_fg[cell]);
                    if (!has_fg || cur_fg != code) {
                        if (!any_param) {
                            bytebuf_append(out, "\x1b[", 2);
                            any_param = true;
                        }
                        styler_append_sgr(styler, out, true, code, &first);
                        cur_fg = code;
                        has_fg = true;
                    }
                }
                if (mask != full_mask || glyph_mode == OCT_GLYPH_BRAILLE) {
                    uint32_t code = ansi16 ? p_bg : styler_bg(styler, cell_bg[cell]);
                    if (!has_bg || cur_bg != code) {
                        if (!any_param) {
                            bytebuf_append(out, "\x1b[", 2);
                            any_param = true;
                        }
                        styler_append_sgr(styler, out, false, code, &first);
                        cur_bg = code;
                        has_bg = true;
                    }
                }
                if (any_param) {
                    bytebuf_push_u8(out, 'm');
                }
            }

            char utf8_ch[5];
            int ulen = utf8_encode(lut[mask], utf8_ch);
            if (bytebuf_append(out, utf8_ch, (size_t)ulen) != 0) {
                free(cell_fg); free(cell_bg); free(d_mask);
                return -1;
            }
        }

        if (bytebuf_append(out, RESET_SEQ, sizeof(RESET_SEQ) - 1) != 0) {
            free(cell_fg); free(cell_bg); free(d_mask);
            return -1;
        }
        if (trailing_newline || r + 1 < rows) {
            if (bytebuf_push_u8(out, '\n') != 0) {
                free(cell_fg); free(cell_bg); free(d_mask);
                return -1;
            }
        }
    }

    free(cell_fg);
    free(cell_bg);
    free(d_mask);
    return 0;
}

/* ---------------------------------------------------------------------------
 * UI Mode: Fast / Exact Per-Cell RGB 2-Color Clustering (ported from render.rs)
 * --------------------------------------------------------------------------- */

static inline bool ui_is_inverted_octant(uint8_t mask) {
    return mask == 0x01u || mask == 0x02u || mask == 0x14u ||
           mask == 0x28u || mask == 0x40u || mask == 0x80u;
}

static void ui_cluster_cell_fast(
    const uint8_t px[][3],
    size_t n_sub,
    OctGlyphMode glyph_mode,
    uint8_t *out_mask,
    uint8_t out_fg[3],
    uint8_t out_bg[3]
) {
    static const uint32_t RECIP[9] = {
        0u, 65536u, 32768u, 21846u, 16384u, 13108u, 10923u, 9363u, 8192u
    };

    if (n_sub == 2u) {
        int dr = (int)px[0][0] - (int)px[1][0];
        int dg = (int)px[0][1] - (int)px[1][1];
        int db = (int)px[0][2] - (int)px[1][2];
        if (dr >= -2 && dr <= 2 && dg >= -2 && dg <= 2 && db >= -2 && db <= 2) {
            uint8_t c[3] = {
                (uint8_t)(((uint16_t)px[0][0] + px[1][0] + 1u) >> 1),
                (uint8_t)(((uint16_t)px[0][1] + px[1][1] + 1u) >> 1),
                (uint8_t)(((uint16_t)px[0][2] + px[1][2] + 1u) >> 1)
            };
            *out_mask = 0u;
            memcpy(out_fg, c, 3);
            memcpy(out_bg, c, 3);
        } else {
            *out_mask = 1u; /* upper half block ▀: fg = top (px[0]), bg = bottom (px[1]) */
            memcpy(out_fg, px[0], 3);
            memcpy(out_bg, px[1], 3);
        }
        return;
    }

    uint8_t min_r = px[0][0], max_r = px[0][0];
    uint8_t min_g = px[0][1], max_g = px[0][1];
    uint8_t min_b = px[0][2], max_b = px[0][2];

    for (size_t i = 1; i < n_sub; i++) {
        uint8_t r = px[i][0], g = px[i][1], b = px[i][2];
        if (r < min_r) min_r = r; else if (r > max_r) max_r = r;
        if (g < min_g) min_g = g; else if (g > max_g) max_g = g;
        if (b < min_b) min_b = b; else if (b > max_b) max_b = b;
    }

    uint8_t dr = (uint8_t)(max_r - min_r);
    uint8_t dg = (uint8_t)(max_g - min_g);
    uint8_t db = (uint8_t)(max_b - min_b);

    if (dr <= 6u && dg <= 6u && db <= 6u) {
        uint32_t sr = 0, sg = 0, sb = 0;
        for (size_t i = 0; i < n_sub; i++) {
            sr += px[i][0];
            sg += px[i][1];
            sb += px[i][2];
        }
        uint32_t rc = RECIP[n_sub], h = (uint32_t)(n_sub >> 1);
        uint8_t c[3] = {
            (uint8_t)(((sr + h) * rc) >> 16),
            (uint8_t)(((sg + h) * rc) >> 16),
            (uint8_t)(((sb + h) * rc) >> 16)
        };
        *out_mask = 0u;
        memcpy(out_fg, c, 3);
        memcpy(out_bg, c, 3);
        return;
    }

    int axis = (dg >= dr && dg >= db) ? 1 : ((dr >= db) ? 0 : 2);
    uint8_t mid = (axis == 0) ? (uint8_t)(((uint16_t)min_r + (uint16_t)max_r) >> 1)
                : (axis == 1) ? (uint8_t)(((uint16_t)min_g + (uint16_t)max_g) >> 1)
                              : (uint8_t)(((uint16_t)min_b + (uint16_t)max_b) >> 1);

    uint32_t r1 = 0, g1 = 0, b1 = 0;
    uint32_t r2 = 0, g2 = 0, b2 = 0;
    size_t n1 = 0, n2 = 0;
    uint8_t mask = 0u;

    for (size_t k = 0; k < n_sub; k++) {
        if (px[k][axis] > mid) {
            mask |= (uint8_t)(1u << k);
            r1 += px[k][0]; g1 += px[k][1]; b1 += px[k][2];
            n1++;
        } else {
            r2 += px[k][0]; g2 += px[k][1]; b2 += px[k][2];
            n2++;
        }
    }

    if (n1 == 0 || n2 == 0) {
        *out_mask = 0u;
        memcpy(out_fg, px[0], 3);
        memcpy(out_bg, px[0], 3);
        return;
    }

    uint32_t rc1 = RECIP[n1], h1 = (uint32_t)(n1 >> 1);
    uint8_t fg[3] = {
        (uint8_t)(((r1 + h1) * rc1) >> 16),
        (uint8_t)(((g1 + h1) * rc1) >> 16),
        (uint8_t)(((b1 + h1) * rc1) >> 16)
    };
    uint32_t rc2 = RECIP[n2], h2 = (uint32_t)(n2 >> 1);
    uint8_t bg[3] = {
        (uint8_t)(((r2 + h2) * rc2) >> 16),
        (uint8_t)(((g2 + h2) * rc2) >> 16),
        (uint8_t)(((b2 + h2) * rc2) >> 16)
    };

    if (fg[0] == bg[0] && fg[1] == bg[1] && fg[2] == bg[2]) {
        *out_mask = 0u;
        memcpy(out_fg, bg, 3);
        memcpy(out_bg, bg, 3);
        return;
    }

    if (glyph_mode == OCT_GLYPH_OCTANT && ui_is_inverted_octant(mask)) {
        *out_mask = (uint8_t)(~mask);
        memcpy(out_fg, bg, 3);
        memcpy(out_bg, fg, 3);
    } else {
        *out_mask = mask;
        memcpy(out_fg, fg, 3);
        memcpy(out_bg, bg, 3);
    }
}

static void ui_cluster_cell_exact(
    const uint8_t px[][3],
    size_t n_sub,
    OctGlyphMode glyph_mode,
    uint8_t *out_mask,
    uint8_t out_fg[3],
    uint8_t out_bg[3]
) {
    static const uint64_t INV420[8] = { 0, 420, 210, 140, 105, 84, 70, 60 };

    if (n_sub == 2u) {
        ui_cluster_cell_fast(px, 2u, glyph_mode, out_mask, out_fg, out_bg);
        return;
    }

    bool flat = true;
    uint64_t tot_r = 0, tot_g = 0, tot_b = 0;
    for (size_t i = 0; i < n_sub; i++) {
        if (px[i][0] != px[0][0] || px[i][1] != px[0][1] || px[i][2] != px[0][2]) {
            flat = false;
        }
        tot_r += px[i][0];
        tot_g += px[i][1];
        tot_b += px[i][2];
    }

    if (flat) {
        *out_mask = 0u;
        memcpy(out_fg, px[0], 3);
        memcpy(out_bg, px[0], 3);
        return;
    }

    uint8_t max_half = (uint8_t)((1u << (n_sub - 1u)) - 1u);
    uint8_t best_mask = 0u;
    uint64_t best_score = 0;
    uint64_t best_r1 = 0, best_g1 = 0, best_b1 = 0, best_n1 = 1;

    for (uint8_t mask = 1u; mask <= max_half; mask++) {
        uint64_t r1 = 0, g1 = 0, b1 = 0;
        size_t n1 = 0;
        uint8_t m = mask;
        while (m != 0u) {
            int k = 0;
            while (((m >> k) & 1u) == 0u) k++;
            r1 += px[k][0];
            g1 += px[k][1];
            b1 += px[k][2];
            n1++;
            m &= (uint8_t)(m - 1u);
        }
        size_t n2 = n_sub - n1;
        uint64_t r2 = tot_r - r1;
        uint64_t g2 = tot_g - g1;
        uint64_t b2 = tot_b - b1;
        uint64_t score = (r1 * r1 + g1 * g1 + b1 * b1) * INV420[n1] +
                         (r2 * r2 + g2 * g2 + b2 * b2) * INV420[n2];
        if (score > best_score) {
            best_score = score;
            best_mask = mask;
            best_r1 = r1;
            best_g1 = g1;
            best_b1 = b1;
            best_n1 = (uint64_t)n1;
        }
    }

    uint64_t n2 = (uint64_t)n_sub - best_n1;
    uint8_t fg[3] = {
        (uint8_t)((best_r1 + best_n1 / 2u) / best_n1),
        (uint8_t)((best_g1 + best_n1 / 2u) / best_n1),
        (uint8_t)((best_b1 + best_n1 / 2u) / best_n1)
    };
    uint8_t bg[3] = {
        (uint8_t)(((tot_r - best_r1) + n2 / 2u) / n2),
        (uint8_t)(((tot_g - best_g1) + n2 / 2u) / n2),
        (uint8_t)(((tot_b - best_b1) + n2 / 2u) / n2)
    };

    if (fg[0] == bg[0] && fg[1] == bg[1] && fg[2] == bg[2]) {
        *out_mask = 0u;
        memcpy(out_fg, bg, 3);
        memcpy(out_bg, bg, 3);
        return;
    }

    if (glyph_mode == OCT_GLYPH_OCTANT && ui_is_inverted_octant(best_mask)) {
        *out_mask = (uint8_t)(~best_mask);
        memcpy(out_fg, bg, 3);
        memcpy(out_bg, fg, 3);
    } else {
        *out_mask = best_mask;
        memcpy(out_fg, fg, 3);
        memcpy(out_bg, bg, 3);
    }
}

/* ---------------------------------------------------------------------------
 * Rich Shape Matching for Quadrant (U+2580..U+259F, 8x8) and
 * Sextant (U+1FB00..U+1FB9B + U+2580..U+259F, 8x12)
 * --------------------------------------------------------------------------- */

typedef struct {
    uint32_t cp;
    uint8_t  fg[3];
    uint8_t  bg[3];
    bool     has_fg;
    bool     has_bg;
} UiRichCell;

typedef struct {
    uint32_t cp_pos;
    uint32_t cp_neg;
    uint8_t  x0[12];
    uint8_t  x1[12];
    uint8_t  n1;
} SextantSpanShape;

#define SEXTANT_SPAN_SHAPE_COUNT 27

static SextantSpanShape SEXTANT_SPAN_SHAPES[SEXTANT_SPAN_SHAPE_COUNT];
static uint64_t INV_Q24_96[97];

static inline uint64_t ui_wsq(uint64_t r, uint64_t g, uint64_t b) {
    /* Perceptual RGB weighting (3*R^2 + 4*G^2 + 2*B^2): exact variance
     * minimization under weighted Euclidean norm. */
    return 3u * r * r + 4u * g * g + 2u * b * b;
}

static inline void oct_ui_eval_dims(OctGlyphMode mode, size_t *out_ew, size_t *out_eh) {
    if (mode == OCT_GLYPH_QUADRANT) {
        *out_ew = 8u;
        *out_eh = 8u;
    } else if (mode == OCT_GLYPH_SEXTANT) {
        *out_ew = 8u;
        *out_eh = 12u;
    } else {
        oct_glyph_subdims(mode, out_ew, out_eh);
    }
}

static void oct_init_rich_shape_tables(void) {
    static const struct {
        uint32_t cp_pos;
        uint32_t cp_neg;
        int      x0_2, y0_3; /* point 0 = (x0_2 / 2, y0_3 / 3) */
        int      x1_2, y1_3; /* point 1 = (x1_2 / 2, y1_3 / 3) */
    } DIAGS[22] = {
        /* U+1FB3C..U+1FB51 (lower side); complements U+1FB52..U+1FB67 (upper side) */
        { 0x1FB3Cu, 0x1FB52u, 0, 2, 1, 3 },
        { 0x1FB3Du, 0x1FB53u, 0, 2, 2, 3 },
        { 0x1FB3Eu, 0x1FB54u, 0, 1, 1, 3 },
        { 0x1FB3Fu, 0x1FB55u, 0, 1, 2, 3 },
        { 0x1FB40u, 0x1FB56u, 0, 0, 1, 3 },
        { 0x1FB41u, 0x1FB57u, 0, 1, 1, 0 },
        { 0x1FB42u, 0x1FB58u, 0, 1, 2, 0 },
        { 0x1FB43u, 0x1FB59u, 0, 2, 1, 0 },
        { 0x1FB44u, 0x1FB5Au, 0, 2, 2, 0 },
        { 0x1FB45u, 0x1FB5Bu, 0, 3, 1, 0 },
        { 0x1FB46u, 0x1FB5Cu, 0, 2, 2, 1 },
        { 0x1FB47u, 0x1FB5Du, 1, 3, 2, 2 },
        { 0x1FB48u, 0x1FB5Eu, 0, 3, 2, 2 },
        { 0x1FB49u, 0x1FB5Fu, 1, 3, 2, 1 },
        { 0x1FB4Au, 0x1FB60u, 0, 3, 2, 1 },
        { 0x1FB4Bu, 0x1FB61u, 1, 3, 2, 0 },
        { 0x1FB4Cu, 0x1FB62u, 1, 0, 2, 1 },
        { 0x1FB4Du, 0x1FB63u, 0, 0, 2, 1 },
        { 0x1FB4Eu, 0x1FB64u, 1, 0, 2, 2 },
        { 0x1FB4Fu, 0x1FB65u, 0, 0, 2, 2 },
        { 0x1FB50u, 0x1FB66u, 1, 0, 2, 3 },
        { 0x1FB51u, 0x1FB67u, 0, 1, 2, 2 }
    };

    INV_Q24_96[0] = 0u;
    for (uint64_t k = 1u; k <= 96u; k++) {
        INV_Q24_96[k] = (((uint64_t)1u << 24) + (k >> 1)) / k;
    }

    for (int i = 0; i < 22; i++) {
        SextantSpanShape *sh = &SEXTANT_SPAN_SHAPES[i];
        sh->cp_pos = DIAGS[i].cp_pos;
        sh->cp_neg = DIAGS[i].cp_neg;
        /* Coordinates scaled to 8x12 grid (pixel centers at (x+0.5, y+0.5),
         * integer-scaled by 2 -> (2*x+1, 2*y+1), endpoints at (4*x_2*2, 4*y_3*2)). */
        int px0 = DIAGS[i].x0_2 * 8;
        int py0 = DIAGS[i].y0_3 * 8;
        int dx = (DIAGS[i].x1_2 - DIAGS[i].x0_2) * 8;
        int dy = (DIAGS[i].y1_3 - DIAGS[i].y0_3) * 8;
        uint8_t n1 = 0u;
        for (int y = 0; y < 12; y++) {
            int cy = 2 * y + 1;
            uint8_t lo = 8u, hi = 0u;
            for (int x = 0; x < 8; x++) {
                int cx = 2 * x + 1;
                if (dx * (cy - py0) - dy * (cx - px0) >= 0) {
                    if ((uint8_t)x < lo) lo = (uint8_t)x;
                    hi = (uint8_t)(x + 1);
                }
            }
            if (hi > lo) {
                sh->x0[y] = lo;
                sh->x1[y] = hi;
                n1 = (uint8_t)(n1 + (hi - lo));
            } else {
                sh->x0[y] = 0u;
                sh->x1[y] = 0u;
            }
        }
        sh->n1 = n1;
    }

    /* Quarter triangles U+1FB6C..U+1FB6F (complements U+1FB68..U+1FB6B)
     * and upper+lower triangular half block U+1FB9A (complement U+1FB9B) */
    static const uint32_t TRI_POS[5] = { 0x1FB6Cu, 0x1FB6Du, 0x1FB6Eu, 0x1FB6Fu, 0x1FB9Au };
    static const uint32_t TRI_NEG[5] = { 0x1FB68u, 0x1FB69u, 0x1FB6Au, 0x1FB6Bu, 0x1FB9Bu };
    for (int t = 0; t < 5; t++) {
        SextantSpanShape *sh = &SEXTANT_SPAN_SHAPES[22 + t];
        sh->cp_pos = TRI_POS[t];
        sh->cp_neg = TRI_NEG[t];
        uint8_t n1 = 0u;
        for (int y = 0; y < 12; y++) {
            /* Normalized centers: u = (2x+1)/16, v = (2y+1)/24.
             * Compare on common denominator 48: U = 3*(2x+1), V = 2*(2y+1), 1 = 48. */
            int V = 2 * (2 * y + 1);
            uint8_t lo = 8u, hi = 0u;
            for (int x = 0; x < 8; x++) {
                int U = 3 * (2 * x + 1);
                bool inside = false;
                if (t == 0)      inside = (U < V && U < 48 - V);             /* left 1/4 */
                else if (t == 1) inside = (V < U && V < 48 - U);             /* upper 1/4 */
                else if (t == 2) inside = (U > V && U > 48 - V);             /* right 1/4 */
                else if (t == 3) inside = (V > U && V > 48 - U);             /* lower 1/4 */
                else             inside = (V < U && V < 48 - U) ||
                                          (V > U && V > 48 - U);             /* upper+lower */
                if (inside) {
                    if ((uint8_t)x < lo) lo = (uint8_t)x;
                    hi = (uint8_t)(x + 1);
                }
            }
            if (hi > lo) {
                sh->x0[y] = lo;
                sh->x1[y] = hi;
                n1 = (uint8_t)(n1 + (hi - lo));
            } else {
                sh->x0[y] = 0u;
                sh->x1[y] = 0u;
            }
        }
        sh->n1 = n1;
    }
}

static void ui_match_quadrant_rich(
    const uint8_t px[64][3],
    bool want_color,
    bool exact,
    UiRichCell *out
) {
    /* All 19 unique solid shapes in Unicode Block Elements U+2580..U+259F:
     *   - 7 unique 2x2 quadrants (▀ ▌ ▘ ▝ ▖ ▗ ▞, covering all 14 non-trivial masks via swap)
     *   - 6 fractional lower horizontal eighths (▁ ▂ ▃ ▅ ▆ ▇, covering 1/8..7/8 top & bottom)
     *   - 6 fractional left vertical eighths    (▏ ▎ ▍ ▋ ▊ ▉, covering 1/8..7/8 left & right)
     * Every shape has pixel count n1 = 8*k (k=1..7), so INV420[k] = 420/k is exact. */
    static const uint64_t INV420[8] = { 0u, 420u, 210u, 140u, 105u, 84u, 70u, 60u };

    if (!want_color) {
        uint8_t row_on[8] = {0}, col_on[8] = {0}, q_on[4] = {0};
        uint8_t tot_on = 0u;
        for (int y = 0; y < 8; y++) {
            int qy = (y >= 4) ? 2 : 0;
            for (int x = 0; x < 8; x++) {
                const uint8_t *p = px[y * 8 + x];
                if (77u * p[0] + 150u * p[1] + 29u * p[2] >= 32768u) {
                    row_on[y]++;
                    col_on[x]++;
                    q_on[qy + (x >= 4 ? 1 : 0)]++;
                    tot_on++;
                }
            }
        }
        out->has_fg = true;
        out->has_bg = true;
        if (tot_on == 0u)  { out->cp = 0x0020u; return; }
        if (tot_on == 64u) { out->cp = 0x2588u; return; }

        int best_val = -1000;
        uint32_t best_cp = 0x0020u;
        /* Check all 14 non-trivial 2x2 quadrants (direct positive codepoints) */
        for (uint8_t m = 1u; m < 15u; m++) {
            int k1 = 0, n1 = 0;
            for (int q = 0; q < 4; q++) {
                if (m & (1u << q)) { k1 += q_on[q]; n1 += 16; }
            }
            int val = 2 * k1 - n1;
            if (val > best_val) { best_val = val; best_cp = GLYPH_TABLES[OCT_GLYPH_QUADRANT][m]; }
        }
        /* Fractional lower 1/8..7/8 (U+2581..2587, skip 4/8) + upper 1/8 (▔ U+2594) */
        static const uint32_t LH_CP[8] = { 0, 0x2581u, 0x2582u, 0x2583u, 0, 0x2585u, 0x2586u, 0x2587u };
        int acc = 0;
        for (int k = 1; k <= 7; k++) {
            acc += row_on[8 - k];
            if (k == 4) continue;
            int val = 2 * acc - k * 8;
            if (val > best_val) { best_val = val; best_cp = LH_CP[k]; }
        }
        {
            int val = 2 * (int)row_on[0] - 8;
            if (val > best_val) { best_val = val; best_cp = 0x2594u; } /* ▔ */
        }
        /* Fractional left 1/8..7/8 (U+258F..2589, skip 4/8) + right 1/8 (▕ U+2595) */
        static const uint32_t LV_CP[8] = { 0, 0x258Fu, 0x258Eu, 0x258Du, 0, 0x258Bu, 0x258Au, 0x2589u };
        acc = 0;
        for (int k = 1; k <= 7; k++) {
            acc += col_on[k - 1];
            if (k == 4) continue;
            int val = 2 * acc - k * 8;
            if (val > best_val) { best_val = val; best_cp = LV_CP[k]; }
        }
        {
            int val = 2 * (int)col_on[7] - 8;
            if (val > best_val) { best_val = val; best_cp = 0x2595u; } /* ▕ */
        }
        /* Compare against empty/full too */
        if (0 > best_val) { best_val = 0; best_cp = 0x0020u; }
        if (2 * (int)tot_on - 64 > best_val) { best_cp = 0x2588u; }
        out->cp = best_cp;
        return;
    }

    uint32_t row_s[8][3];
    uint32_t col_s[8][3];
    uint32_t q_s[4][3];
    memset(row_s, 0, sizeof(row_s));
    memset(col_s, 0, sizeof(col_s));
    memset(q_s, 0, sizeof(q_s));

    uint8_t min_r = px[0][0], max_r = min_r;
    uint8_t min_g = px[0][1], max_g = min_g;
    uint8_t min_b = px[0][2], max_b = min_b;
    uint32_t tot_r = 0, tot_g = 0, tot_b = 0;

    for (int y = 0; y < 8; y++) {
        int qy = (y >= 4) ? 2 : 0;
        for (int x = 0; x < 8; x++) {
            const uint8_t *p = px[y * 8 + x];
            uint8_t r = p[0], g = p[1], b = p[2];
            if (r < min_r) min_r = r; else if (r > max_r) max_r = r;
            if (g < min_g) min_g = g; else if (g > max_g) max_g = g;
            if (b < min_b) min_b = b; else if (b > max_b) max_b = b;
            tot_r += r; tot_g += g; tot_b += b;
            row_s[y][0] += r; row_s[y][1] += g; row_s[y][2] += b;
            col_s[x][0] += r; col_s[x][1] += g; col_s[x][2] += b;
            int qi = qy + (x >= 4 ? 1 : 0);
            q_s[qi][0] += r; q_s[qi][1] += g; q_s[qi][2] += b;
        }
    }

    uint8_t flat_tol = exact ? 0u : 3u;
    if ((uint8_t)(max_r - min_r) <= flat_tol &&
        (uint8_t)(max_g - min_g) <= flat_tol &&
        (uint8_t)(max_b - min_b) <= flat_tol) {
        out->cp = 0x0020u;
        out->bg[0] = (uint8_t)((tot_r + 32u) >> 6);
        out->bg[1] = (uint8_t)((tot_g + 32u) >> 6);
        out->bg[2] = (uint8_t)((tot_b + 32u) >> 6);
        memcpy(out->fg, out->bg, 3);
        out->has_fg = false;
        out->has_bg = true;
        return;
    }

    uint64_t best_score = 0u;
    uint32_t best_cp = 0x2580u;
    uint32_t best_r1 = 0u, best_g1 = 0u, best_b1 = 0u;
    uint32_t best_n1 = 32u;

    #define QUAD_TRY(CP_VAL, R1, G1, B1, K_EIGHTHS) do { \
        uint64_t _r1 = (R1), _g1 = (G1), _b1 = (B1); \
        uint64_t _r2 = tot_r - _r1, _g2 = tot_g - _g1, _b2 = tot_b - _b1; \
        uint64_t _sc = ui_wsq(_r1, _g1, _b1) * INV420[(K_EIGHTHS)] + \
                       ui_wsq(_r2, _g2, _b2) * INV420[8u - (K_EIGHTHS)]; \
        if (_sc > best_score) { \
            best_score = _sc; \
            best_cp = (CP_VAL); \
            best_r1 = (uint32_t)_r1; best_g1 = (uint32_t)_g1; best_b1 = (uint32_t)_b1; \
            best_n1 = (uint32_t)((K_EIGHTHS) * 8u); \
        } \
    } while (0)

    /* 1. Standard 2x2 Quadrants first (cleanest tie-breaking) */
    QUAD_TRY(0x2580u, q_s[0][0] + q_s[1][0], q_s[0][1] + q_s[1][1], q_s[0][2] + q_s[1][2], 4u); /* ▀ */
    QUAD_TRY(0x258Cu, q_s[0][0] + q_s[2][0], q_s[0][1] + q_s[2][1], q_s[0][2] + q_s[2][2], 4u); /* ▌ */
    QUAD_TRY(0x2598u, q_s[0][0], q_s[0][1], q_s[0][2], 2u); /* ▘ TL */
    QUAD_TRY(0x259Du, q_s[1][0], q_s[1][1], q_s[1][2], 2u); /* ▝ TR */
    QUAD_TRY(0x2596u, q_s[2][0], q_s[2][1], q_s[2][2], 2u); /* ▖ BL */
    QUAD_TRY(0x2597u, q_s[3][0], q_s[3][1], q_s[3][2], 2u); /* ▗ BR */
    QUAD_TRY(0x259Eu, q_s[1][0] + q_s[2][0], q_s[1][1] + q_s[2][1], q_s[1][2] + q_s[2][2], 4u); /* ▞ */

    /* 2. Fractional lower horizontal eighths ▁ ▂ ▃ ▅ ▆ ▇ (1/8..7/8 bottom; swap covers top) */
    {
        static const uint32_t LH_CP[8] = { 0, 0x2581u, 0x2582u, 0x2583u, 0, 0x2585u, 0x2586u, 0x2587u };
        uint32_t ar = 0, ag = 0, ab = 0;
        for (uint32_t k = 1u; k <= 7u; k++) {
            ar += row_s[8u - k][0];
            ag += row_s[8u - k][1];
            ab += row_s[8u - k][2];
            if (k == 4u) continue;
            QUAD_TRY(LH_CP[k], ar, ag, ab, k);
        }
    }

    /* 3. Fractional left vertical eighths ▏ ▎ ▍ ▋ ▊ ▉ (1/8..7/8 left; swap covers right) */
    {
        static const uint32_t LV_CP[8] = { 0, 0x258Fu, 0x258Eu, 0x258Du, 0, 0x258Bu, 0x258Au, 0x2589u };
        uint32_t ar = 0, ag = 0, ab = 0;
        for (uint32_t k = 1u; k <= 7u; k++) {
            ar += col_s[k - 1u][0];
            ag += col_s[k - 1u][1];
            ab += col_s[k - 1u][2];
            if (k == 4u) continue;
            QUAD_TRY(LV_CP[k], ar, ag, ab, k);
        }
    }

    #undef QUAD_TRY

    uint32_t n2 = 64u - best_n1;
    uint8_t fg[3] = {
        (uint8_t)((best_r1 + (best_n1 >> 1)) / best_n1),
        (uint8_t)((best_g1 + (best_n1 >> 1)) / best_n1),
        (uint8_t)((best_b1 + (best_n1 >> 1)) / best_n1)
    };
    uint8_t bg[3] = {
        (uint8_t)(((tot_r - best_r1) + (n2 >> 1)) / n2),
        (uint8_t)(((tot_g - best_g1) + (n2 >> 1)) / n2),
        (uint8_t)(((tot_b - best_b1) + (n2 >> 1)) / n2)
    };

    if (fg[0] == bg[0] && fg[1] == bg[1] && fg[2] == bg[2]) {
        out->cp = 0x0020u;
        memcpy(out->fg, bg, 3);
        memcpy(out->bg, bg, 3);
        out->has_fg = false;
        out->has_bg = true;
    } else {
        out->cp = best_cp;
        memcpy(out->fg, fg, 3);
        memcpy(out->bg, bg, 3);
        out->has_fg = true;
        out->has_bg = true;
    }
}

static void ui_match_sextant_rich(
    const uint8_t px[96][3],
    bool want_color,
    bool exact,
    UiRichCell *out
) {
    /* Enriched Sextant matcher on 8x12 grid (96 sub-pixels):
     *   1. Block Elements U+2580..U+259F: Quadrants + Fractional 1/8..7/8 H & V
     *   2. Unicode 13.0 Sextants U+1FB00..U+1FB3B (all 64 2x3 patterns)
     *   3. Thin 1/8 interior bars & L-corners U+1FB70..U+1FB80
     *   4. Smooth Mosaic Diagonals U+1FB3C..U+1FB67, Quarter Triangles U+1FB68..U+1FB6F,
     *      and Triangular Half Blocks U+1FB9A..U+1FB9B */

    if (!want_color) {
        uint8_t bits[96];
        uint8_t row_on[12] = {0}, col_on[8] = {0}, q_on[4] = {0}, s_on[6] = {0};
        uint8_t row_pre[12][9];
        uint8_t tot_on = 0u;
        for (int y = 0; y < 12; y++) {
            int qy = (y >= 6) ? 2 : 0;
            int sy = (y < 4) ? 0 : ((y < 8) ? 2 : 4);
            uint8_t acc = 0u;
            row_pre[y][0] = 0u;
            for (int x = 0; x < 8; x++) {
                const uint8_t *p = px[y * 8 + x];
                uint8_t b = (77u * p[0] + 150u * p[1] + 29u * p[2] >= 32768u) ? 1u : 0u;
                bits[y * 8 + x] = b;
                acc = (uint8_t)(acc + b);
                row_pre[y][x + 1] = acc;
                if (b) {
                    row_on[y]++;
                    col_on[x]++;
                    int hx = (x >= 4) ? 1 : 0;
                    q_on[qy + hx]++;
                    s_on[sy + hx]++;
                    tot_on++;
                }
            }
        }
        out->has_fg = true;
        out->has_bg = true;
        if (tot_on == 0u)  { out->cp = 0x0020u; return; }
        if (tot_on == 96u) { out->cp = 0x2588u; return; }

        int best_val = 0;
        uint32_t best_cp = 0x0020u;
        if (2 * (int)tot_on - 96 > best_val) { best_val = 2 * (int)tot_on - 96; best_cp = 0x2588u; }

        #define SEX_MONO_TRY(CP_V, K1, N1) do { \
            int _v = 2 * (int)(K1) - (int)(N1); \
            if (_v > best_val) { best_val = _v; best_cp = (CP_V); } \
        } while (0)

        /* 1. Quadrants */
        for (uint8_t m = 1u; m < 15u; m++) {
            int k1 = 0, n1 = 0;
            for (int q = 0; q < 4; q++) {
                if (m & (1u << q)) { k1 += q_on[q]; n1 += 24; }
            }
            SEX_MONO_TRY(GLYPH_TABLES[OCT_GLYPH_QUADRANT][m], k1, n1);
        }
        /* Lower & Upper eighths (rows 1,3,5,7,9,11 of 12) */
        {
            static const int LROWS[6] = { 1, 3, 5, 7, 9, 11 };
            static const uint32_t LH_CP[6] = { 0x2581u, 0x2582u, 0x2583u, 0x2585u, 0x2586u, 0x2587u };
            static const uint32_t UH_CP[6] = { 0x2594u, 0x1FB82u, 0x1FB83u, 0x1FB84u, 0x1FB85u, 0x1FB86u };
            for (int i = 0; i < 6; i++) {
                int nr = LROWS[i], k_lo = 0, k_hi = 0;
                for (int y = 0; y < nr; y++) {
                    k_hi += row_on[y];
                    k_lo += row_on[11 - y];
                }
                SEX_MONO_TRY(LH_CP[i], k_lo, nr * 8);
                SEX_MONO_TRY(UH_CP[i], k_hi, nr * 8);
            }
        }
        /* Left & Right eighths */
        {
            static const uint32_t LV_CP[8] = { 0, 0x258Fu, 0x258Eu, 0x258Du, 0, 0x258Bu, 0x258Au, 0x2589u };
            static const uint32_t RV_CP[8] = { 0, 0x2595u, 0x1FB87u, 0x1FB88u, 0, 0x1FB89u, 0x1FB8Au, 0x1FB8Bu };
            int kl = 0, kr = 0;
            for (int k = 1; k <= 7; k++) {
                kl += col_on[k - 1];
                kr += col_on[8 - k];
                if (k == 4) continue;
                SEX_MONO_TRY(LV_CP[k], kl, k * 12);
                SEX_MONO_TRY(RV_CP[k], kr, k * 12);
            }
        }
        /* 2. All 62 Sextants */
        for (uint8_t m = 1u; m < 63u; m++) {
            int k1 = 0, n1 = 0;
            for (int s = 0; s < 6; s++) {
                if (m & (1u << s)) { k1 += s_on[s]; n1 += 16; }
            }
            SEX_MONO_TRY(GLYPH_TABLES[OCT_GLYPH_SEXTANT][m], k1, n1);
        }
        /* 3. Thin 1/8 interior bars & corners */
        for (int x = 1; x <= 6; x++) {
            SEX_MONO_TRY(0x1FB70u + (uint32_t)(x - 1), col_on[x], 12);
        }
        {
            static const uint8_t HBAR_Y0[6] = { 1, 3, 5, 6, 7, 9 };
            static const uint8_t HBAR_Y1[6] = { 3, 5, 6, 7, 9, 11 };
            for (int i = 0; i < 6; i++) {
                int k1 = 0, nr = HBAR_Y1[i] - HBAR_Y0[i];
                for (int y = HBAR_Y0[i]; y < HBAR_Y1[i]; y++) k1 += row_on[y];
                SEX_MONO_TRY(0x1FB76u + (uint32_t)i, k1, nr * 8);
            }
            SEX_MONO_TRY(0x1FB7Cu, col_on[0] + row_on[11] - bits[11 * 8 + 0], 19);
            SEX_MONO_TRY(0x1FB7Du, col_on[0] + row_on[0]  - bits[0],          19);
            SEX_MONO_TRY(0x1FB7Eu, col_on[7] + row_on[0]  - bits[7],          19);
            SEX_MONO_TRY(0x1FB7Fu, col_on[7] + row_on[11] - bits[11 * 8 + 7], 19);
            SEX_MONO_TRY(0x1FB80u, row_on[0] + row_on[11],                    16);
        }
        /* 4. Smooth Mosaic Diagonals, Quarter/Three-Quarter Triangles & Double Triangles */
        for (int i = 0; i < SEXTANT_SPAN_SHAPE_COUNT; i++) {
            const SextantSpanShape *sh = &SEXTANT_SPAN_SHAPES[i];
            int k1 = 0;
            for (int y = 0; y < 12; y++) {
                if (sh->x1[y] > sh->x0[y]) {
                    k1 += row_pre[y][sh->x1[y]] - row_pre[y][sh->x0[y]];
                }
            }
            SEX_MONO_TRY(sh->cp_pos, k1, sh->n1);
            SEX_MONO_TRY(sh->cp_neg, (int)tot_on - k1, 96 - (int)sh->n1);
        }

        #undef SEX_MONO_TRY
        out->cp = best_cp;
        return;
    }

    uint32_t row_s[12][3];
    uint32_t col_s[8][3];
    uint32_t q_s[4][3];
    uint32_t s_s[6][3];
    uint32_t row_pre[12][9][3];
    memset(row_s, 0, sizeof(row_s));
    memset(col_s, 0, sizeof(col_s));
    memset(q_s, 0, sizeof(q_s));
    memset(s_s, 0, sizeof(s_s));

    uint8_t min_r = px[0][0], max_r = min_r;
    uint8_t min_g = px[0][1], max_g = min_g;
    uint8_t min_b = px[0][2], max_b = min_b;
    uint32_t tot_r = 0, tot_g = 0, tot_b = 0;

    for (int y = 0; y < 12; y++) {
        int qy = (y >= 6) ? 2 : 0;
        int sy = (y < 4) ? 0 : ((y < 8) ? 2 : 4);
        uint32_t pr = 0, pg = 0, pb = 0;
        row_pre[y][0][0] = 0u;
        row_pre[y][0][1] = 0u;
        row_pre[y][0][2] = 0u;
        for (int x = 0; x < 8; x++) {
            const uint8_t *p = px[y * 8 + x];
            uint8_t r = p[0], g = p[1], b = p[2];
            if (r < min_r) min_r = r; else if (r > max_r) max_r = r;
            if (g < min_g) min_g = g; else if (g > max_g) max_g = g;
            if (b < min_b) min_b = b; else if (b > max_b) max_b = b;
            tot_r += r; tot_g += g; tot_b += b;
            pr += r; pg += g; pb += b;
            row_pre[y][x + 1][0] = pr;
            row_pre[y][x + 1][1] = pg;
            row_pre[y][x + 1][2] = pb;
            col_s[x][0] += r; col_s[x][1] += g; col_s[x][2] += b;
            int hx = (x >= 4) ? 1 : 0;
            int qi = qy + hx;
            int si = sy + hx;
            q_s[qi][0] += r; q_s[qi][1] += g; q_s[qi][2] += b;
            s_s[si][0] += r; s_s[si][1] += g; s_s[si][2] += b;
        }
        row_s[y][0] = pr; row_s[y][1] = pg; row_s[y][2] = pb;
    }

    uint8_t flat_tol = exact ? 0u : 3u;
    if ((uint8_t)(max_r - min_r) <= flat_tol &&
        (uint8_t)(max_g - min_g) <= flat_tol &&
        (uint8_t)(max_b - min_b) <= flat_tol) {
        out->cp = 0x0020u;
        out->bg[0] = (uint8_t)((tot_r + 48u) / 96u);
        out->bg[1] = (uint8_t)((tot_g + 48u) / 96u);
        out->bg[2] = (uint8_t)((tot_b + 48u) / 96u);
        memcpy(out->fg, out->bg, 3);
        out->has_fg = false;
        out->has_bg = true;
        return;
    }

    uint64_t best_score = 0u;
    uint32_t best_cp = 0x2580u;
    uint32_t best_r1 = 0u, best_g1 = 0u, best_b1 = 0u;
    uint32_t best_n1 = 48u;

    #define SEX_TRY(CP_VAL, R1, G1, B1, N1) do { \
        uint32_t _n1 = (uint32_t)(N1); \
        uint32_t _n2 = 96u - _n1; \
        uint64_t _r1 = (R1), _g1 = (G1), _b1 = (B1); \
        uint64_t _r2 = tot_r - _r1, _g2 = tot_g - _g1, _b2 = tot_b - _b1; \
        uint64_t _sc = ui_wsq(_r1, _g1, _b1) * INV_Q24_96[_n1] + \
                       ui_wsq(_r2, _g2, _b2) * INV_Q24_96[_n2]; \
        if (_sc > best_score) { \
            best_score = _sc; \
            best_cp = (CP_VAL); \
            best_r1 = (uint32_t)_r1; best_g1 = (uint32_t)_g1; best_b1 = (uint32_t)_b1; \
            best_n1 = _n1; \
        } \
    } while (0)

    /* 1. Universal Block Elements U+2580..U+259F (Quadrants + 1/8..7/8 H & V) */
    SEX_TRY(0x2580u, q_s[0][0] + q_s[1][0], q_s[0][1] + q_s[1][1], q_s[0][2] + q_s[1][2], 48u); /* ▀ */
    SEX_TRY(0x258Cu, q_s[0][0] + q_s[2][0], q_s[0][1] + q_s[2][1], q_s[0][2] + q_s[2][2], 48u); /* ▌ */
    SEX_TRY(0x2598u, q_s[0][0], q_s[0][1], q_s[0][2], 24u); /* ▘ */
    SEX_TRY(0x259Du, q_s[1][0], q_s[1][1], q_s[1][2], 24u); /* ▝ */
    SEX_TRY(0x2596u, q_s[2][0], q_s[2][1], q_s[2][2], 24u); /* ▖ */
    SEX_TRY(0x2597u, q_s[3][0], q_s[3][1], q_s[3][2], 24u); /* ▗ */
    SEX_TRY(0x259Eu, q_s[1][0] + q_s[2][0], q_s[1][1] + q_s[2][1], q_s[1][2] + q_s[2][2], 48u); /* ▞ */

    {
        /* Lower eighths at 1, 3, 5, 7, 9, 11 of 12 rows (distinct from 4/12 & 8/12 sextant thirds) */
        static const int LROWS[6] = { 1, 3, 5, 7, 9, 11 };
        static const uint32_t LH_CP[6] = { 0x2581u, 0x2582u, 0x2583u, 0x2585u, 0x2586u, 0x2587u };
        uint32_t ar = 0, ag = 0, ab = 0;
        int cur_r = 0;
        for (int i = 0; i < 6; i++) {
            while (cur_r < LROWS[i]) {
                int ry = 11 - cur_r;
                ar += row_s[ry][0]; ag += row_s[ry][1]; ab += row_s[ry][2];
                cur_r++;
            }
            SEX_TRY(LH_CP[i], ar, ag, ab, (uint32_t)(cur_r * 8));
        }
    }
    {
        static const uint32_t LV_CP[8] = { 0, 0x258Fu, 0x258Eu, 0x258Du, 0, 0x258Bu, 0x258Au, 0x2589u };
        uint32_t ar = 0, ag = 0, ab = 0;
        for (int k = 1; k <= 7; k++) {
            ar += col_s[k - 1][0]; ag += col_s[k - 1][1]; ab += col_s[k - 1][2];
            if (k == 4) continue;
            SEX_TRY(LV_CP[k], ar, ag, ab, (uint32_t)(k * 12));
        }
    }

    /* 2. All 31 unique Sextant pairs (masks 1..31; 0x15 = ▌ already tested) */
    for (uint8_t m = 1u; m <= 31u; m++) {
        if (m == 0x15u) continue;
        uint32_t sr = 0, sg = 0, sb = 0, n1 = 0;
        for (int k = 0; k < 6; k++) {
            if (m & (1u << k)) {
                sr += s_s[k][0]; sg += s_s[k][1]; sb += s_s[k][2];
                n1 += 16u;
            }
        }
        SEX_TRY(GLYPH_TABLES[OCT_GLYPH_SEXTANT][m], sr, sg, sb, n1);
    }

    /* 3. Thin 1/8 interior vertical/horizontal bars & L-corners U+1FB70..U+1FB80 */
    for (int x = 1; x <= 6; x++) {
        SEX_TRY(0x1FB70u + (uint32_t)(x - 1), col_s[x][0], col_s[x][1], col_s[x][2], 12u);
    }
    {
        static const uint8_t HBAR_Y0[6] = { 1, 3, 5, 6, 7, 9 };
        static const uint8_t HBAR_Y1[6] = { 3, 5, 6, 7, 9, 11 };
        for (int i = 0; i < 6; i++) {
            uint32_t sr = 0, sg = 0, sb = 0;
            uint32_t nr = (uint32_t)(HBAR_Y1[i] - HBAR_Y0[i]);
            for (int y = HBAR_Y0[i]; y < HBAR_Y1[i]; y++) {
                sr += row_s[y][0]; sg += row_s[y][1]; sb += row_s[y][2];
            }
            SEX_TRY(0x1FB76u + (uint32_t)i, sr, sg, sb, nr * 8u);
        }
        SEX_TRY(0x1FB7Cu,
                col_s[0][0] + row_s[11][0] - px[11 * 8 + 0][0],
                col_s[0][1] + row_s[11][1] - px[11 * 8 + 0][1],
                col_s[0][2] + row_s[11][2] - px[11 * 8 + 0][2], 19u);
        SEX_TRY(0x1FB7Du,
                col_s[0][0] + row_s[0][0] - px[0][0],
                col_s[0][1] + row_s[0][1] - px[0][1],
                col_s[0][2] + row_s[0][2] - px[0][2], 19u);
        SEX_TRY(0x1FB7Eu,
                col_s[7][0] + row_s[0][0] - px[7][0],
                col_s[7][1] + row_s[0][1] - px[7][1],
                col_s[7][2] + row_s[0][2] - px[7][2], 19u);
        SEX_TRY(0x1FB7Fu,
                col_s[7][0] + row_s[11][0] - px[11 * 8 + 7][0],
                col_s[7][1] + row_s[11][1] - px[11 * 8 + 7][1],
                col_s[7][2] + row_s[11][2] - px[11 * 8 + 7][2], 19u);
        SEX_TRY(0x1FB80u,
                row_s[0][0] + row_s[11][0],
                row_s[0][1] + row_s[11][1],
                row_s[0][2] + row_s[11][2], 16u);
    }

    /* 4. Smooth Mosaic Diagonals U+1FB3C..U+1FB51 + Quarter/Double Triangles */
    for (int i = 0; i < SEXTANT_SPAN_SHAPE_COUNT; i++) {
        const SextantSpanShape *sh = &SEXTANT_SPAN_SHAPES[i];
        uint32_t sr = 0, sg = 0, sb = 0;
        for (int y = 0; y < 12; y++) {
            uint8_t a = sh->x0[y], b = sh->x1[y];
            if (b > a) {
                sr += row_pre[y][b][0] - row_pre[y][a][0];
                sg += row_pre[y][b][1] - row_pre[y][a][1];
                sb += row_pre[y][b][2] - row_pre[y][a][2];
            }
        }
        SEX_TRY(sh->cp_pos, sr, sg, sb, sh->n1);
    }

    #undef SEX_TRY

    uint32_t n2 = 96u - best_n1;
    uint8_t fg[3] = {
        (uint8_t)((best_r1 + (best_n1 >> 1)) / best_n1),
        (uint8_t)((best_g1 + (best_n1 >> 1)) / best_n1),
        (uint8_t)((best_b1 + (best_n1 >> 1)) / best_n1)
    };
    uint8_t bg[3] = {
        (uint8_t)(((tot_r - best_r1) + (n2 >> 1)) / n2),
        (uint8_t)(((tot_g - best_g1) + (n2 >> 1)) / n2),
        (uint8_t)(((tot_b - best_b1) + (n2 >> 1)) / n2)
    };

    if (fg[0] == bg[0] && fg[1] == bg[1] && fg[2] == bg[2]) {
        out->cp = 0x0020u;
        memcpy(out->fg, bg, 3);
        memcpy(out->bg, bg, 3);
        out->has_fg = false;
        out->has_bg = true;
    } else {
        out->cp = best_cp;
        memcpy(out->fg, fg, 3);
        memcpy(out->bg, bg, 3);
        out->has_fg = true;
        out->has_bg = true;
    }
}

static void sample_rgba_tile_to_grid(
    const uint8_t *rgba,
    size_t stride,
    size_t base_x,
    size_t base_y,
    size_t cw,
    size_t ch,
    uint8_t br, uint8_t bg, uint8_t bb,
    uint8_t dst[][3],
    size_t ew,
    size_t eh
) {
    if (cw == 4u && ch == 8u && ew == 8u && eh == 8u) {
        /* Ultra-fast browser default 4x8 -> 8x8 (exact 2x horizontal dup, zero div) */
        for (size_t y = 0; y < 8u; y++) {
            const uint8_t *rp = rgba + (base_y + y) * stride + base_x * 4u;
            for (size_t x = 0; x < 4u; x++, rp += 4u) {
                uint8_t r, g, b;
                if (rp[3] == 255u) {
                    r = rp[0]; g = rp[1]; b = rp[2];
                } else {
                    uint32_t a = rp[3], ia = 255u - a;
                    r = (uint8_t)((rp[0] * a + br * ia + 127u) / 255u);
                    g = (uint8_t)((rp[1] * a + bg * ia + 127u) / 255u);
                    b = (uint8_t)((rp[2] * a + bb * ia + 127u) / 255u);
                }
                size_t k = y * 8u + x * 2u;
                dst[k][0] = dst[k + 1u][0] = r;
                dst[k][1] = dst[k + 1u][1] = g;
                dst[k][2] = dst[k + 1u][2] = b;
            }
        }
        return;
    }

    if (cw == 4u && ch == 8u && ew == 8u && eh == 12u) {
        /* Ultra-fast browser default 4x8 -> 8x12 (2->3 vertical interp, zero div) */
        uint8_t tmp[8][4][3];
        for (size_t y = 0; y < 8u; y++) {
            const uint8_t *rp = rgba + (base_y + y) * stride + base_x * 4u;
            for (size_t x = 0; x < 4u; x++, rp += 4u) {
                if (rp[3] == 255u) {
                    tmp[y][x][0] = rp[0];
                    tmp[y][x][1] = rp[1];
                    tmp[y][x][2] = rp[2];
                } else {
                    uint32_t a = rp[3], ia = 255u - a;
                    tmp[y][x][0] = (uint8_t)((rp[0] * a + br * ia + 127u) / 255u);
                    tmp[y][x][1] = (uint8_t)((rp[1] * a + bg * ia + 127u) / 255u);
                    tmp[y][x][2] = (uint8_t)((rp[2] * a + bb * ia + 127u) / 255u);
                }
            }
        }
        for (size_t grp = 0; grp < 4u; grp++) {
            size_t sy0 = grp * 2u, sy1 = sy0 + 1u;
            size_t dy0 = grp * 3u, dy1 = dy0 + 1u, dy2 = dy0 + 2u;
            for (size_t x = 0; x < 4u; x++) {
                uint8_t r0 = tmp[sy0][x][0], g0 = tmp[sy0][x][1], b0 = tmp[sy0][x][2];
                uint8_t r1 = tmp[sy1][x][0], g1 = tmp[sy1][x][1], b1 = tmp[sy1][x][2];
                uint8_t rm = (uint8_t)(((uint16_t)r0 + r1 + 1u) >> 1);
                uint8_t gm = (uint8_t)(((uint16_t)g0 + g1 + 1u) >> 1);
                uint8_t bm = (uint8_t)(((uint16_t)b0 + b1 + 1u) >> 1);
                size_t k0 = dy0 * 8u + x * 2u;
                size_t k1 = dy1 * 8u + x * 2u;
                size_t k2 = dy2 * 8u + x * 2u;
                dst[k0][0] = dst[k0 + 1u][0] = r0; dst[k0][1] = dst[k0 + 1u][1] = g0; dst[k0][2] = dst[k0 + 1u][2] = b0;
                dst[k1][0] = dst[k1 + 1u][0] = rm; dst[k1][1] = dst[k1 + 1u][1] = gm; dst[k1][2] = dst[k1 + 1u][2] = bm;
                dst[k2][0] = dst[k2 + 1u][0] = r1; dst[k2][1] = dst[k2 + 1u][1] = g1; dst[k2][2] = dst[k2 + 1u][2] = b1;
            }
        }
        return;
    }

    /* General box/area sampling for arbitrary cw x ch -> ew x eh */
    for (size_t oy = 0; oy < eh; oy++) {
        size_t sy0 = (oy * ch) / eh;
        size_t sy1 = ((oy + 1u) * ch + eh - 1u) / eh;
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > ch) sy1 = ch;
        for (size_t ox = 0; ox < ew; ox++) {
            size_t sx0 = (ox * cw) / ew;
            size_t sx1 = ((ox + 1u) * cw + ew - 1u) / ew;
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > cw) sx1 = cw;
            uint32_t sr = 0, sg = 0, sb = 0;
            size_t cnt = (sy1 - sy0) * (sx1 - sx0);
            for (size_t iy = sy0; iy < sy1; iy++) {
                const uint8_t *rp = rgba + (base_y + iy) * stride + (base_x + sx0) * 4u;
                for (size_t ix = sx0; ix < sx1; ix++, rp += 4u) {
                    if (rp[3] == 255u) {
                        sr += rp[0]; sg += rp[1]; sb += rp[2];
                    } else {
                        uint32_t a = rp[3], ia = 255u - a;
                        sr += (rp[0] * a + br * ia + 127u) / 255u;
                        sg += (rp[1] * a + bg * ia + 127u) / 255u;
                        sb += (rp[2] * a + bb * ia + 127u) / 255u;
                    }
                }
            }
            size_t k = oy * ew + ox;
            dst[k][0] = (uint8_t)((sr + (cnt >> 1)) / cnt);
            dst[k][1] = (uint8_t)((sg + (cnt >> 1)) / cnt);
            dst[k][2] = (uint8_t)((sb + (cnt >> 1)) / cnt);
        }
    }
}

static inline uint8_t ui_rgb_to_ansi256(uint8_t r, uint8_t g, uint8_t b) {
    if (r == g && g == b) {
        if (r < 8u) return 16u;
        if (r > 248u) return 231u;
        return (uint8_t)(232u + (((uint16_t)(r - 8u) * 24u) / 247u));
    }
    uint8_t ri = (uint8_t)(((uint16_t)r * 5u + 127u) / 255u);
    uint8_t gi = (uint8_t)(((uint16_t)g * 5u + 127u) / 255u);
    uint8_t bi = (uint8_t)(((uint16_t)b * 5u + 127u) / 255u);
    return (uint8_t)(16u + 36u * ri + 6u * gi + bi);
}

#ifndef UI_PAIR_GUARD_MIN_LUMA_DIFF
#define UI_PAIR_GUARD_MIN_LUMA_DIFF 20
#endif

static const uint8_t UI_PAL16[16][3] = {
    {0, 0, 0}, {170, 0, 0}, {0, 170, 0}, {170, 85, 0},
    {0, 0, 170}, {170, 0, 170}, {0, 170, 170}, {170, 170, 170},
    {85, 85, 85}, {255, 85, 85}, {85, 255, 85}, {255, 255, 85},
    {85, 85, 255}, {255, 85, 255}, {85, 255, 255}, {255, 255, 255}
};

static inline uint8_t ui_rgb_to_ansi16(uint8_t r, uint8_t g, uint8_t b) {
    uint8_t best = 0u;
    uint32_t best_d = UINT32_MAX;
    for (uint8_t idx = 0; idx < 16u; idx++) {
        int dr = (int)r - (int)UI_PAL16[idx][0];
        int dg = (int)g - (int)UI_PAL16[idx][1];
        int db = (int)b - (int)UI_PAL16[idx][2];
        uint32_t d = (uint32_t)(dr * dr + dg * dg + db * db);
        if (d < best_d) {
            best_d = d;
            best = idx;
        }
    }
    return best;
}

static inline int ui_luma(const uint8_t c[3]) {
    return (2126 * (int)c[0] + 7152 * (int)c[1] + 722 * (int)c[2]) / 10000;
}

static void ui_palette_rgb(ColorMode mode, int idx, uint8_t out[3]) {
    static const uint8_t CUBE[6] = {0, 95, 135, 175, 215, 255};
    if (mode == COLOR_ANSI16 || idx < 16) {
        out[0] = UI_PAL16[idx & 15][0];
        out[1] = UI_PAL16[idx & 15][1];
        out[2] = UI_PAL16[idx & 15][2];
    } else if (idx < 232) {
        int n = idx - 16;
        out[0] = CUBE[n / 36];
        out[1] = CUBE[(n / 6) % 6];
        out[2] = CUBE[n % 6];
    } else {
        uint8_t v = (uint8_t)(8 + (idx - 232) * 10);
        out[0] = out[1] = out[2] = v;
    }
}

/* Smart Pair Guard for --ui in 16/256 color modes:
 * If fg and bg quantize to the same palette index on a non-flat cell,
 * separate fg onto the nearest palette entry on the correct side (lighter/darker)
 * of bg ONLY when the original luminance gap is >= UI_PAIR_GUARD_MIN_LUMA_DIFF.
 * This preserves UI text/edge legibility without adding banding to smooth gradients. */
static void ui_pair_guard(
    ColorMode mode,
    const uint8_t fg[3],
    const uint8_t bg[3],
    uint8_t *f,
    uint8_t *b
) {
    if (*f != *b) return;
    int dl = ui_luma(fg) - ui_luma(bg);
    if (dl > -UI_PAIR_GUARD_MIN_LUMA_DIFF && dl < UI_PAIR_GUARD_MIN_LUMA_DIFF) return;

    int want = (dl > 0) ? 1 : -1;
    uint8_t brgb[3];
    ui_palette_rgb(mode, (int)*b, brgb);
    int lbq = ui_luma(brgb);

    int first = (mode == COLOR_ANSI256) ? 16 : 0;
    int last  = (mode == COLOR_ANSI256) ? 255 : 15;
    int best = -1;
    int best_d = 0x7fffffff;

    for (int i = first; i <= last; i++) {
        if (i == (int)*b) continue;
        uint8_t c[3];
        ui_palette_rgb(mode, i, c);
        if ((ui_luma(c) - lbq) * want <= 0) continue;
        int dr = (int)c[0] - (int)fg[0];
        int dg = (int)c[1] - (int)fg[1];
        int db = (int)c[2] - (int)fg[2];
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    if (best >= 0) *f = (uint8_t)best;
}

static int render_ui_frame_into(
    ByteBuf *out,
    const uint8_t *rgb,
    size_t w,
    size_t cols,
    size_t rows,
    ColorMode mode,
    bool exact,
    bool trailing_newline,
    OctGlyphMode glyph_mode
) {
    static const uint8_t MONO_PREFIX[] = "\x1b[38;2;255;241;204;48;2;7;59;99m";
    static const uint8_t RESET_SEQ[] = "\x1b[0m";

    size_t sub_w = 2u, sub_h = 4u;
    oct_ui_eval_dims(glyph_mode, &sub_w, &sub_h);
    size_t n_sub = sub_w * sub_h;
    bool rich_mode = (glyph_mode == OCT_GLYPH_QUADRANT || glyph_mode == OCT_GLYPH_SEXTANT);
    uint8_t full_mask = oct_glyph_full_mask(glyph_mode);
    const uint32_t *lut = glyph_lut_for(glyph_mode);
    bool want_color = (mode != COLOR_MONO);

    for (size_t r = 0; r < rows; r++) {
        if (!want_color) {
            if (bytebuf_append(out, MONO_PREFIX, sizeof(MONO_PREFIX) - 1) != 0) return -1;
        }

        bool has_fg = false, has_bg = false;
        uint32_t cur_fg = 0, cur_bg = 0;

        for (size_t c = 0; c < cols; c++) {
            size_t x0 = c * sub_w;
            size_t y0 = r * sub_h;
            uint8_t px_cell[96][3];

            for (size_t dy = 0; dy < sub_h; dy++) {
                size_t row_off = (y0 + dy) * w + x0;
                for (size_t dx = 0; dx < sub_w; dx++) {
                    memcpy(px_cell[dy * sub_w + dx], rgb + (row_off + dx) * 3, 3);
                }
            }

            uint32_t cp = 0x0020u;
            bool cell_has_fg = false;
            bool cell_has_bg = true;
            uint8_t fg[3] = {0, 0, 0};
            uint8_t bg[3] = {0, 0, 0};

            if (rich_mode) {
                UiRichCell rc;
                if (glyph_mode == OCT_GLYPH_QUADRANT) {
                    ui_match_quadrant_rich((const uint8_t (*)[3])px_cell, want_color, exact, &rc);
                } else {
                    ui_match_sextant_rich((const uint8_t (*)[3])px_cell, want_color, exact, &rc);
                }
                cp = rc.cp;
                memcpy(fg, rc.fg, 3);
                memcpy(bg, rc.bg, 3);
                cell_has_fg = rc.has_fg;
                cell_has_bg = rc.has_bg;
            } else {
                uint8_t mask = 0u;
                if (!want_color) {
                    for (size_t k = 0; k < n_sub; k++) {
                        uint32_t luma = 77u * px_cell[k][0] + 150u * px_cell[k][1] + 29u * px_cell[k][2];
                        if (luma >= 32768u) mask |= (uint8_t)(1u << k);
                    }
                } else if (exact) {
                    ui_cluster_cell_exact((const uint8_t (*)[3])px_cell, n_sub, glyph_mode, &mask, fg, bg);
                } else {
                    ui_cluster_cell_fast((const uint8_t (*)[3])px_cell, n_sub, glyph_mode, &mask, fg, bg);
                }
                cp = lut[mask];
                cell_has_fg = (mask != 0u);
                cell_has_bg = (mask != full_mask || glyph_mode == OCT_GLYPH_BRAILLE);
            }

            if (want_color) {
                uint32_t fcode = 0, bcode = 0;
                if (mode == COLOR_TRUE) {
                    fcode = ((uint32_t)fg[0] << 16) | ((uint32_t)fg[1] << 8) | fg[2];
                    bcode = ((uint32_t)bg[0] << 16) | ((uint32_t)bg[1] << 8) | bg[2];
                } else if (mode == COLOR_ANSI256) {
                    uint8_t fi = ui_rgb_to_ansi256(fg[0], fg[1], fg[2]);
                    uint8_t bi = ui_rgb_to_ansi256(bg[0], bg[1], bg[2]);
                    if (cell_has_fg && cell_has_bg) {
                        ui_pair_guard(COLOR_ANSI256, fg, bg, &fi, &bi);
                    }
                    fcode = fi;
                    bcode = bi;
                } else {
                    uint8_t fi = ui_rgb_to_ansi16(fg[0], fg[1], fg[2]);
                    uint8_t bi = ui_rgb_to_ansi16(bg[0], bg[1], bg[2]);
                    if (cell_has_fg && cell_has_bg) {
                        ui_pair_guard(COLOR_ANSI16, fg, bg, &fi, &bi);
                    }
                    fcode = (fi < 8u) ? (30u + fi) : (90u + (fi - 8u));
                    bcode = (bi < 8u) ? (40u + bi) : (100u + (bi - 8u));
                }

                bool need_fg = cell_has_fg && (!has_fg || cur_fg != fcode);
                bool need_bg = cell_has_bg && (!has_bg || cur_bg != bcode);
                if (need_fg || need_bg) {
                    if (bytebuf_append(out, "\x1b[", 2) != 0) return -1;
                    if (need_fg) {
                        if (mode == COLOR_TRUE) {
                            if (bytebuf_printf(out, "38;2;%u;%u;%u", fg[0], fg[1], fg[2]) != 0) return -1;
                        } else if (mode == COLOR_ANSI256) {
                            if (bytebuf_printf(out, "38;5;%u", (unsigned)fcode) != 0) return -1;
                        } else {
                            if (bytebuf_printf(out, "%u", (unsigned)fcode) != 0) return -1;
                        }
                        cur_fg = fcode;
                        has_fg = true;
                        if (need_bg) {
                            if (bytebuf_push_u8(out, ';') != 0) return -1;
                        }
                    }
                    if (need_bg) {
                        if (mode == COLOR_TRUE) {
                            if (bytebuf_printf(out, "48;2;%u;%u;%u", bg[0], bg[1], bg[2]) != 0) return -1;
                        } else if (mode == COLOR_ANSI256) {
                            if (bytebuf_printf(out, "48;5;%u", (unsigned)bcode) != 0) return -1;
                        } else {
                            if (bytebuf_printf(out, "%u", (unsigned)bcode) != 0) return -1;
                        }
                        cur_bg = bcode;
                        has_bg = true;
                    }
                    if (bytebuf_push_u8(out, 'm') != 0) return -1;
                }
            }

            char utf8_ch[5];
            int ulen = utf8_encode(cp, utf8_ch);
            if (bytebuf_append(out, utf8_ch, (size_t)ulen) != 0) return -1;
        }

        if (bytebuf_append(out, RESET_SEQ, sizeof(RESET_SEQ) - 1) != 0) return -1;
        if (trailing_newline || r + 1 < rows) {
            if (bytebuf_push_u8(out, '\n') != 0) return -1;
        }
    }

    return 0;
}

/* ---------------------------------------------------------------------------
 * Render Mode Registry (Standard Algorithm + Color-Depth Specification)
 * --------------------------------------------------------------------------- */

typedef enum {
    PIPELINE_RGB2_FAST = 0,
    PIPELINE_RGB2_EXACT,
    PIPELINE_LAB_KM,
    PIPELINE_FS_ERR,
    PIPELINE_BAYER_LIN,
    PIPELINE_LUMA_1BIT,
    PIPELINE_CLAHE_STROKE_1BIT
} RenderPipeline;

typedef struct {
    const char *name;
    RenderPipeline pipeline;
    ColorMode color_mode;
} RenderSpec;

static const RenderSpec RENDER_SPECS[] = {
    { "rgb2-fast-24c",     PIPELINE_RGB2_FAST,         COLOR_TRUE    },
    { "rgb2-exact-24c",    PIPELINE_RGB2_EXACT,        COLOR_TRUE    },
    { "lab-km-24c",        PIPELINE_LAB_KM,            COLOR_TRUE    },
    { "rgb2-fast-256c",    PIPELINE_RGB2_FAST,         COLOR_ANSI256 },
    { "rgb2-exact-256c",   PIPELINE_RGB2_EXACT,        COLOR_ANSI256 },
    { "lab-km-256c",       PIPELINE_LAB_KM,            COLOR_ANSI256 },
    { "rgb2-fast-16c",     PIPELINE_RGB2_FAST,         COLOR_ANSI16  },
    { "rgb2-exact-16c",    PIPELINE_RGB2_EXACT,        COLOR_ANSI16  },
    { "fs-err-16c",        PIPELINE_FS_ERR,            COLOR_ANSI16  },
    { "bayer-lin-16c",     PIPELINE_BAYER_LIN,         COLOR_ANSI16  },
    { "luma-1bit",         PIPELINE_LUMA_1BIT,         COLOR_MONO    },
    { "clahe-stroke-1bit", PIPELINE_CLAHE_STROKE_1BIT, COLOR_MONO    }
};

#define RENDER_SPEC_COUNT (sizeof(RENDER_SPECS) / sizeof(RENDER_SPECS[0]))

static const RenderSpec *find_render_spec(const char *name) __attribute__((unused));
static const RenderSpec *find_render_spec(const char *name) {
    for (size_t i = 0; i < RENDER_SPEC_COUNT; i++) {
        if (str_eq_ci(name, RENDER_SPECS[i].name)) {
            return &RENDER_SPECS[i];
        }
    }
    return NULL;
}

static RenderSpec resolve_auto_spec(void) {
    ColorMode cm = detect_color_mode();
    RenderSpec spec;
    spec.color_mode = cm;
    if (cm == COLOR_TRUE) {
        spec.name = "rgb2-fast-24c";
        spec.pipeline = PIPELINE_RGB2_FAST;
    } else if (cm == COLOR_ANSI256) {
        spec.name = "rgb2-fast-256c";
        spec.pipeline = PIPELINE_RGB2_FAST;
    } else if (cm == COLOR_ANSI16) {
        spec.name = "fs-err-16c";
        spec.pipeline = PIPELINE_FS_ERR;
    } else {
        spec.name = "clahe-stroke-1bit";
        spec.pipeline = PIPELINE_CLAHE_STROKE_1BIT;
    }
    return spec;
}

static inline bool spec_uses_direct_cell_pipeline(RenderPipeline p) {
    return p == PIPELINE_RGB2_FAST ||
           p == PIPELINE_RGB2_EXACT ||
           p == PIPELINE_LUMA_1BIT;
}

/* ---------------------------------------------------------------------------
 * Video Playback via ffmpeg pipe
 * --------------------------------------------------------------------------- */

static bool is_video_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot || dot[1] == '\0') return false;
    const char *ext = dot + 1;
    return str_eq_ci(ext, "mp4") || str_eq_ci(ext, "mkv") || str_eq_ci(ext, "webm") ||
           str_eq_ci(ext, "mov") || str_eq_ci(ext, "avi") || str_eq_ci(ext, "flv") ||
           str_eq_ci(ext, "ts")  || str_eq_ci(ext, "m4v") || str_eq_ci(ext, "gif");
}

static size_t terminal_rows(void) {
    const char *lines_env = getenv("LINES");
    if (lines_env && lines_env[0] != '\0') {
        char *endp = NULL;
        unsigned long n = strtoul(lines_env, &endp, 10);
        if (endp != lines_env && n >= 4) return (size_t)n;
    }

#ifndef _WIN32
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row >= 4) {
        return (size_t)ws.ws_row;
    }
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row >= 4) {
        return (size_t)ws.ws_row;
    }
#endif

    return SIZE_MAX;
}

static void sleep_seconds(double sec) {
    if (sec <= 0.0) return;
#ifdef _WIN32
    DWORD ms = (DWORD)(sec * 1000.0);
    if (ms > 0) Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)floor(sec);
    double rem = sec - (double)ts.tv_sec;
    long nsec = (long)(rem * 1e9);
    if (nsec < 0) nsec = 0;
    if (nsec >= 1000000000L) nsec = 999999999L;
    ts.tv_nsec = nsec;
    nanosleep(&ts, NULL);
#endif
}

static double monotonic_seconds(void) {
#if defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    }
#endif
    return (double)clock() / (double)CLOCKS_PER_SEC;
}

static int write_all_stdout(const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        size_t n = fwrite(buf + sent, 1, len - sent, stdout);
        if (n == 0) return -1;
        sent += n;
    }
    return 0;
}

#ifndef _WIN32
static int play_video(const char *path, size_t cols, RenderSpec spec) {
    uint32_t vid_w = 0, vid_h = 0;
    double fps = 24.0;
    if (probe_video_posix(path, &vid_w, &vid_h, &fps) != 0) {
        return -1;
    }

    size_t max_rows = terminal_rows();
    double aspect = (double)vid_h / (double)max_size((size_t)vid_w, 1);

    size_t use_cols = cols;
    size_t px_w = use_cols * 2;
    size_t px_h = max_size((((size_t)round((double)px_w * aspect)) / 4) * 4, 4);
    size_t rows = px_h / 4;

    if (rows > max_rows) {
        rows = max_rows;
        px_h = rows * 4;
        px_w = max_size((((size_t)round((double)px_h / aspect)) / 2) * 2, 2);
        use_cols = max_size(min_size(px_w / 2, cols), 1);
        px_w = use_cols * 2;
    }

    bool direct_cell = spec_uses_direct_cell_pipeline(spec.pipeline);
    bool exact_mode = (spec.pipeline == PIPELINE_RGB2_EXACT);
    int ansi16_algo = (spec.pipeline == PIPELINE_BAYER_LIN) ? 1 : 2;

    size_t work_w = direct_cell ? px_w : (px_w * VIDEO_WORK_SCALE);
    size_t work_h = direct_cell ? px_h : (px_h * VIDEO_WORK_SCALE);
    if (work_w > SIZE_MAX / work_h || (work_w * work_h) > SIZE_MAX / 3) return -1;
    size_t frame_bytes = work_w * work_h * 3;

    char scale_filter[128];
    snprintf(scale_filter, sizeof(scale_filter), "scale=%zu:%zu:flags=area", work_w, work_h);

    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char *const argv[] = {
            "ffmpeg",
            "-v", "error",
            "-i", (char *)path,
            "-vf", scale_filter,
            "-f", "rawvideo",
            "-pix_fmt", "rgb24",
            "-",
            NULL
        };
        execvp("ffmpeg", argv);
        _exit(127);
    }

    close(pipefd[1]);

    uint8_t *work_rgb = (uint8_t *)malloc(frame_bytes);
    ByteBuf frame_buf = {0};
    if (!work_rgb || bytebuf_reserve(&frame_buf, rows * use_cols * 24 + 128) != 0) {
        free(work_rgb);
        free(frame_buf.data);
        close(pipefd[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }

    bool want_color = (spec.color_mode != COLOR_MONO);
    Styler styler;
    styler_init(&styler, spec.color_mode);

    double frame_dur = 1.0 / fps;
    double start_time = monotonic_seconds();
    size_t frame_idx = 0;

    static const uint8_t ENTER_ALT[] = "\x1b[?1049h\x1b[2J\x1b[?25l";
    static const uint8_t EXIT_ALT[] = "\x1b[0m\x1b[?25h\x1b[?1049l";

    if (write_all_stdout(ENTER_ALT, sizeof(ENTER_ALT) - 1) != 0) {
        free(work_rgb);
        free(frame_buf.data);
        close(pipefd[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    fflush(stdout);

    int result = 0;
    for (;;) {
        size_t got = 0;
        int read_err = 0;
        while (got < frame_bytes) {
            ssize_t r = read(pipefd[0], work_rgb + got, frame_bytes - got);
            if (r > 0) {
                got += (size_t)r;
            } else if (r == 0) {
                read_err = 1; /* EOF */
                break;
            } else {
                if (errno == EINTR) continue;
                read_err = -1;
                break;
            }
        }

        if (got < frame_bytes) {
            if (read_err == 1) {
                result = 0;
            } else {
                result = -1;
            }
            break;
        }

        frame_buf.len = 0;
        bytebuf_append(&frame_buf, "\x1b[?2026h\x1b[H", 11);
        if (direct_cell) {
            if (render_ui_frame_into(&frame_buf, work_rgb, px_w, use_cols, rows, spec.color_mode, exact_mode, false, OCT_GLYPH_OCTANT) != 0) {
                result = -1;
                break;
            }
        } else {
            uint8_t *pixels = NULL;
            RgbImage rgb;
            rgb_image_init(&rgb);
            if (process_work_frame(work_rgb, work_w, work_h, px_w, px_h, want_color, false, &pixels, &rgb) != 0) {
                result = -1;
                break;
            }
            if (render_frame_into(&frame_buf, pixels, rgb.data, px_w, use_cols, rows, &styler, want_color, ansi16_algo, false, OCT_GLYPH_OCTANT) != 0) {
                free(pixels);
                rgb_image_free(&rgb);
                result = -1;
                break;
            }
            free(pixels);
            rgb_image_free(&rgb);
        }
        bytebuf_append(&frame_buf, "\x1b[?2026l", 8);

        if (write_all_stdout(frame_buf.data, frame_buf.len) != 0) {
            result = -1;
            break;
        }
        fflush(stdout);

        frame_idx += 1;
        double target = frame_dur * (double)frame_idx;
        double elapsed = monotonic_seconds() - start_time;
        if (target > elapsed) {
            sleep_seconds(target - elapsed);
        }
    }

    write_all_stdout(EXIT_ALT, sizeof(EXIT_ALT) - 1);
    fflush(stdout);

    close(pipefd[0]);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);

    free(work_rgb);
    free(frame_buf.data);
    return result;
}
#else
static int play_video(const char *path, size_t cols, RenderSpec spec) {
    (void)path;
    (void)cols;
    (void)spec;
    fprintf(stderr, "Video playback via POSIX pipe is not supported on this platform.\n");
    return -1;
}
#endif


/* ---------------------------------------------------------------------------
 * Public Library API & OctCellGrid Compositor Bridge (liboctant_img)
 * --------------------------------------------------------------------------- */

static bool g_oct_img_tables_ready = false;

static void oct_img_ensure_tables(void) {
    if (!g_oct_img_tables_ready) {
        build_octant_lut(OCTANT_TABLE);
        for (int m = 0; m < (int)OCT_GLYPH_COUNT; m++) {
            oct_build_glyph_lut((OctGlyphMode)m, GLYPH_TABLES[m]);
        }
        oct_init_rich_shape_tables();
        build_bayer8(BAYER8);
        g_oct_img_tables_ready = true;
    }
}

static ColorMode oct_cm_to_internal(OctColorMode m) {
    switch (m) {
        case OCT_COLOR_16:   return COLOR_ANSI16;
        case OCT_COLOR_256:  return COLOR_ANSI256;
        case OCT_COLOR_TRUE: return COLOR_TRUE;
        default:             return COLOR_MONO;
    }
}

static OctColorMode internal_to_oct_cm(ColorMode m) {
    switch (m) {
        case COLOR_ANSI16:  return OCT_COLOR_16;
        case COLOR_ANSI256: return OCT_COLOR_256;
        case COLOR_TRUE:    return OCT_COLOR_TRUE;
        default:            return OCT_COLOR_MONO;
    }
}

static RenderPipeline oct_pipe_to_internal(OctImgPipeline p) {
    return (RenderPipeline)p;
}

static RenderSpec oct_spec_to_internal(OctImgSpec s) {
    RenderSpec r;
    r.name = s.name;
    r.pipeline = oct_pipe_to_internal(s.pipeline);
    r.color_mode = oct_cm_to_internal(s.color_mode);
    return r;
}

static const OctImgSpec OCT_IMG_PUBLIC_SPECS[] = {
    { "rgb2-fast-24c",     OCT_IMG_PIPE_RGB2_FAST,         OCT_COLOR_TRUE },
    { "rgb2-exact-24c",    OCT_IMG_PIPE_RGB2_EXACT,        OCT_COLOR_TRUE },
    { "lab-km-24c",        OCT_IMG_PIPE_LAB_KM,            OCT_COLOR_TRUE },
    { "rgb2-fast-256c",    OCT_IMG_PIPE_RGB2_FAST,         OCT_COLOR_256  },
    { "rgb2-exact-256c",   OCT_IMG_PIPE_RGB2_EXACT,        OCT_COLOR_256  },
    { "lab-km-256c",       OCT_IMG_PIPE_LAB_KM,            OCT_COLOR_256  },
    { "rgb2-fast-16c",     OCT_IMG_PIPE_RGB2_FAST,         OCT_COLOR_16   },
    { "rgb2-exact-16c",    OCT_IMG_PIPE_RGB2_EXACT,        OCT_COLOR_16   },
    { "fs-err-16c",        OCT_IMG_PIPE_FS_ERR,            OCT_COLOR_16   },
    { "bayer-lin-16c",     OCT_IMG_PIPE_BAYER_LIN,         OCT_COLOR_16   },
    { "luma-1bit",         OCT_IMG_PIPE_LUMA_1BIT,         OCT_COLOR_MONO },
    { "clahe-stroke-1bit", OCT_IMG_PIPE_CLAHE_STROKE_1BIT, OCT_COLOR_MONO }
};

void oct_img_init(OctImgRgb *img) {
    if (!img) return;
    img->w = 0;
    img->h = 0;
    img->data = NULL;
}

void oct_img_free(OctImgRgb *img) {
    if (!img) return;
    free(img->data);
    img->data = NULL;
    img->w = 0;
    img->h = 0;
}

int oct_img_alloc(OctImgRgb *img, size_t w, size_t h, bool zero_init) {
    if (!img) return -1;
    RgbImage tmp;
    if (rgb_image_alloc(&tmp, w, h, zero_init ? 1 : 0) != 0) return -1;
    img->w = tmp.w;
    img->h = tmp.h;
    img->data = tmp.data;
    return 0;
}

const OctImgSpec *oct_img_find_spec(const char *name) {
    if (!name) return NULL;
    size_t n = sizeof(OCT_IMG_PUBLIC_SPECS) / sizeof(OCT_IMG_PUBLIC_SPECS[0]);
    for (size_t i = 0; i < n; i++) {
        if (str_eq_ci(name, OCT_IMG_PUBLIC_SPECS[i].name)) {
            return &OCT_IMG_PUBLIC_SPECS[i];
        }
    }
    return NULL;
}

OctImgSpec oct_img_resolve_auto_spec(void) {
    RenderSpec r = resolve_auto_spec();
    OctImgSpec s;
    s.name = r.name;
    s.pipeline = (OctImgPipeline)r.pipeline;
    s.color_mode = internal_to_oct_cm(r.color_mode);
    return s;
}

void oct_img_default_options(OctImgOptions *opt) {
    if (!opt) return;
    opt->spec = oct_img_resolve_auto_spec();
    opt->glyph_mode = OCT_GLYPH_OCTANT;
    opt->cols = 80;
    opt->rows = 0;
    opt->trailing_newline = true;
    opt->debug = false;
}

uint16_t oct_img_exif_orientation_mem(const uint8_t *bytes, size_t len) {
    if (!bytes || len < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8) return 1;
    size_t pos = 2;
    while (pos + 4 <= len) {
        if (bytes[pos] != 0xFF) break;
        while (pos < len && bytes[pos] == 0xFF) pos++;
        if (pos >= len) break;
        uint8_t marker = bytes[pos++];
        if (marker == 0xDA || marker == 0xD9) break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (pos + 2 > len) break;
        size_t seg_len = ((size_t)bytes[pos] << 8) | (size_t)bytes[pos + 1];
        if (seg_len < 2 || seg_len > len - pos) break;
        if (marker == 0xE1 && seg_len >= 8 && memcmp(bytes + pos + 2, "Exif\0\0", 6) == 0) {
            return parse_tiff_orientation(bytes + pos + 8, seg_len - 8);
        }
        pos += seg_len;
    }
    return 1;
}

uint16_t oct_img_exif_orientation_file(const char *path) {
    if (!path) return 1;
    return read_exif_orientation(path);
}

int oct_img_apply_orientation(const OctImgRgb *src, uint16_t orientation, OctImgRgb *out) {
    if (!src || !src->data || !out) return -1;
    RgbImage in_img = { src->w, src->h, src->data };
    RgbImage res;
    rgb_image_init(&res);
    if (apply_exif_orientation(&in_img, orientation, &res) != 0) return -1;
    out->w = res.w;
    out->h = res.h;
    out->data = res.data;
    return 0;
}

int oct_img_decode_memory(const uint8_t *bytes, size_t len, OctImgRgb *out) {
    if (!bytes || len < 4 || !out) return -1;
    oct_img_init(out);
    RgbImage tmp;
    rgb_image_init(&tmp);
    int rc = -1;
    if (has_prefix(bytes, len, (const uint8_t *)"\x89PNG", 4)) {
        rc = decode_png(bytes, len, &tmp);
    } else if (has_prefix(bytes, len, (const uint8_t *)"\xFF\xD8", 2)) {
        rc = decode_jpeg(bytes, len, &tmp);
    } else if (has_prefix(bytes, len, (const uint8_t *)"BM", 2)) {
        rc = decode_bmp(bytes, len, &tmp);
    }
    if (rc != 0) {
        rgb_image_free(&tmp);
        return -1;
    }
    out->w = tmp.w;
    out->h = tmp.h;
    out->data = tmp.data;
    return 0;
}

int oct_img_load_file(const char *path, bool allow_ffmpeg_fallback, OctImgRgb *out) {
    if (!path || !out) return -1;
    oct_img_init(out);
    if (allow_ffmpeg_fallback) {
        RgbImage tmp;
        rgb_image_init(&tmp);
        if (load_image(path, &tmp) != 0) return -1;
        out->w = tmp.w;
        out->h = tmp.h;
        out->data = tmp.data;
        return 0;
    }
    ByteBuf bytes = {0};
    if (read_entire_file(path, &bytes) != 0) {
        free(bytes.data);
        return -1;
    }
    int rc = oct_img_decode_memory(bytes.data, bytes.len, out);
    free(bytes.data);
    return rc;
}

int oct_img_rgba_to_rgb(const uint8_t *rgba, size_t w, size_t h,
                        const uint8_t bg_rgb[3], OctImgRgb *out) {
    if (!rgba || w == 0 || h == 0 || !out) return -1;
    if (oct_img_alloc(out, w, h, false) != 0) return -1;
    uint8_t br = bg_rgb ? bg_rgb[0] : 255u;
    uint8_t bg = bg_rgb ? bg_rgb[1] : 255u;
    uint8_t bb = bg_rgb ? bg_rgb[2] : 255u;
    size_t n = w * h;
    for (size_t i = 0; i < n; i++) {
        uint32_t a = rgba[i * 4 + 3];
        uint32_t ia = 255u - a;
        out->data[i * 3 + 0] = (uint8_t)((rgba[i * 4 + 0] * a + br * ia + 127u) / 255u);
        out->data[i * 3 + 1] = (uint8_t)((rgba[i * 4 + 1] * a + bg * ia + 127u) / 255u);
        out->data[i * 3 + 2] = (uint8_t)((rgba[i * 4 + 2] * a + bb * ia + 127u) / 255u);
    }
    return 0;
}

int oct_img_resize_area(const OctImgRgb *src, size_t dw, size_t dh, OctImgRgb *out) {
    if (!src || !src->data || dw == 0 || dh == 0 || !out) return -1;
    RgbImage res;
    rgb_image_init(&res);
    if (resize_area_rgb(src->data, src->w, src->h, dw, dh, &res) != 0) return -1;
    out->w = res.w;
    out->h = res.h;
    out->data = res.data;
    return 0;
}

static void oct_img_compute_grid_dims(const OctImgRgb *src, const OctImgOptions *opt,
                                      size_t *out_cols, size_t *out_rows) {
    size_t cols = (opt && opt->cols > 0) ? opt->cols : 80;
    size_t rows = 0;
    if (opt && opt->rows > 0) {
        rows = opt->rows;
    } else {
        size_t px_w = cols * 2;
        double aspect = (double)src->h / (double)max_size(src->w, 1);
        size_t raw_h = (size_t)round((double)px_w * aspect);
        size_t px_h = max_size((raw_h / 4) * 4, 4);
        rows = px_h / 4;
    }
    *out_cols = cols;
    *out_rows = rows;
}

int oct_img_render_rgb_ansi(const OctImgRgb *src, const OctImgOptions *opt, OctByteBuf *out_ansi) {
    if (!src || !src->data || !out_ansi) return -1;
    oct_img_ensure_tables();

    OctImgOptions def;
    if (!opt) {
        oct_img_default_options(&def);
        opt = &def;
    }

    size_t cols = 0, rows = 0;
    oct_img_compute_grid_dims(src, opt, &cols, &rows);
    OctGlyphMode gmode = opt->glyph_mode;
    size_t sub_w = 2u, sub_h = 4u;
    oct_glyph_subdims(gmode, &sub_w, &sub_h);
    size_t px_w = cols * sub_w;
    size_t px_h = rows * sub_h;
    RenderSpec spec = oct_spec_to_internal(opt->spec);

    ByteBuf tmp = {0};
    int rc = 0;

    if (spec_uses_direct_cell_pipeline(spec.pipeline)) {
        size_t eval_w = sub_w, eval_h = sub_h;
        oct_ui_eval_dims(gmode, &eval_w, &eval_h);
        size_t epx_w = cols * eval_w;
        size_t epx_h = rows * eval_h;
        RgbImage cell_rgb;
        rgb_image_init(&cell_rgb);
        if (resize_area_rgb(src->data, src->w, src->h, epx_w, epx_h, &cell_rgb) != 0) return -1;
        bool exact_mode = (spec.pipeline == PIPELINE_RGB2_EXACT);
        rc = render_ui_frame_into(&tmp, cell_rgb.data, epx_w, cols, rows,
                                  spec.color_mode, exact_mode, opt->trailing_newline, gmode);
        rgb_image_free(&cell_rgb);
    } else {
        size_t work_w = px_w * STILL_WORK_SCALE;
        size_t work_h = px_h * STILL_WORK_SCALE;
        RgbImage work_rgb;
        rgb_image_init(&work_rgb);
        if (resize_area_rgb(src->data, src->w, src->h, work_w, work_h, &work_rgb) != 0) return -1;

        bool want_color = (spec.color_mode != COLOR_MONO);
        uint8_t *pixels = NULL;
        RgbImage out_rgb;
        rgb_image_init(&out_rgb);
        rc = process_work_frame(work_rgb.data, work_w, work_h, px_w, px_h,
                                want_color, opt->debug, &pixels, &out_rgb);
        rgb_image_free(&work_rgb);
        if (rc == 0) {
            Styler styler;
            styler_init(&styler, spec.color_mode);
            int ansi16_algo = (spec.pipeline == PIPELINE_BAYER_LIN) ? 1 : 2;
            rc = render_frame_into(&tmp, pixels, out_rgb.data, px_w, cols, rows,
                                   &styler, want_color, ansi16_algo, opt->trailing_newline, gmode);
        }
        free(pixels);
        rgb_image_free(&out_rgb);
    }

    if (rc == 0 && tmp.len > 0) {
        rc = oct_buf_append(out_ansi, tmp.data, tmp.len);
    }
    free(tmp.data);
    return rc;
}

static void oct_img_ansi16_index_to_rgb(size_t idx, uint8_t out[3]) {
    static const uint8_t ANSI16_RGB[16][3] = {
        {  0,   0,   0}, {205,   0,   0}, {  0, 205,   0}, {205, 205,   0},
        {  0,   0, 238}, {205,   0, 205}, {  0, 205, 205}, {229, 229, 229},
        {127, 127, 127}, {255,   0,   0}, {  0, 255,   0}, {255, 255,   0},
        { 92,  92, 255}, {255,   0, 255}, {  0, 255, 255}, {255, 255, 255}
    };
    idx &= 15u;
    out[0] = ANSI16_RGB[idx][0];
    out[1] = ANSI16_RGB[idx][1];
    out[2] = ANSI16_RGB[idx][2];
}

static void oct_img_sgr16_to_rgb(uint32_t code, bool is_fg, uint8_t out[3]) {
    size_t idx = 0;
    if (is_fg) {
        if (code >= 30 && code <= 37) idx = (size_t)(code - 30);
        else if (code >= 90 && code <= 97) idx = (size_t)(code - 90 + 8);
    } else {
        if (code >= 40 && code <= 47) idx = (size_t)(code - 40);
        else if (code >= 100 && code <= 107) idx = (size_t)(code - 100 + 8);
    }
    oct_img_ansi16_index_to_rgb(idx, out);
}

int oct_img_render_rgb_to_grid(
    const OctImgRgb *src,
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
) {
    if (!src || !src->data || !dst_grid || !dst_grid->cells) return -1;
    oct_img_ensure_tables();

    OctImgOptions def;
    if (!opt) {
        oct_img_default_options(&def);
        opt = &def;
    }

    size_t cols = 0, rows = 0;
    oct_img_compute_grid_dims(src, opt, &cols, &rows);
    OctGlyphMode gmode = opt->glyph_mode;
    size_t sub_w = 2u, sub_h = 4u;
    oct_glyph_subdims(gmode, &sub_w, &sub_h);
    size_t n_sub = sub_w * sub_h;
    uint8_t full_mask = oct_glyph_full_mask(gmode);
    const uint32_t *lut = glyph_lut_for(gmode);
    size_t px_w = cols * sub_w;
    size_t px_h = rows * sub_h;
    RenderSpec spec = oct_spec_to_internal(opt->spec);
    bool want_color = (spec.color_mode != COLOR_MONO);

    static const uint8_t MONO_FG[3] = {255, 241, 204};
    static const uint8_t MONO_BG[3] = {7, 59, 99};

    if (spec_uses_direct_cell_pipeline(spec.pipeline)) {
        bool rich_mode = (gmode == OCT_GLYPH_QUADRANT || gmode == OCT_GLYPH_SEXTANT);
        size_t eval_w = sub_w, eval_h = sub_h;
        oct_ui_eval_dims(gmode, &eval_w, &eval_h);
        size_t epx_w = cols * eval_w;
        size_t epx_h = rows * eval_h;
        RgbImage cell_rgb;
        rgb_image_init(&cell_rgb);
        if (resize_area_rgb(src->data, src->w, src->h, epx_w, epx_h, &cell_rgb) != 0) return -1;
        bool exact_mode = (spec.pipeline == PIPELINE_RGB2_EXACT);

        for (size_t r = 0; r < rows; r++) {
            int gr = dst_row + (int)r;
            if (gr < 0 || (size_t)gr >= dst_grid->rows) continue;
            for (size_t c = 0; c < cols; c++) {
                int gc = dst_col + (int)c;
                if (gc < 0 || (size_t)gc >= dst_grid->cols) continue;

                size_t x0 = c * eval_w, y0 = r * eval_h;
                uint8_t px_cell[96][3];
                for (size_t dy = 0; dy < eval_h; dy++) {
                    size_t row_off = (y0 + dy) * epx_w + x0;
                    for (size_t dx = 0; dx < eval_w; dx++) {
                        memcpy(px_cell[dy * eval_w + dx], cell_rgb.data + (row_off + dx) * 3, 3);
                    }
                }

                OctCell cell;
                memset(&cell, 0, sizeof(cell));
                if (rich_mode) {
                    UiRichCell rc;
                    if (gmode == OCT_GLYPH_QUADRANT) {
                        ui_match_quadrant_rich((const uint8_t (*)[3])px_cell, want_color, exact_mode, &rc);
                    } else {
                        ui_match_sextant_rich((const uint8_t (*)[3])px_cell, want_color, exact_mode, &rc);
                    }
                    cell.cp = rc.cp;
                    if (want_color) {
                        if (rc.has_fg) { memcpy(cell.fg, rc.fg, 3); cell.flags |= OCT_CELL_HAS_FG; }
                        if (rc.has_bg) { memcpy(cell.bg, rc.bg, 3); cell.flags |= OCT_CELL_HAS_BG; }
                    } else {
                        memcpy(cell.fg, MONO_FG, 3);
                        memcpy(cell.bg, MONO_BG, 3);
                        cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                    }
                } else {
                    uint8_t mask = 0u;
                    uint8_t fg[3] = {MONO_FG[0], MONO_FG[1], MONO_FG[2]};
                    uint8_t bg[3] = {MONO_BG[0], MONO_BG[1], MONO_BG[2]};

                    if (!want_color) {
                        for (size_t k = 0; k < n_sub; k++) {
                            uint32_t luma = 77u * px_cell[k][0] + 150u * px_cell[k][1] + 29u * px_cell[k][2];
                            if (luma >= 32768u) mask |= (uint8_t)(1u << k);
                        }
                    } else if (exact_mode) {
                        ui_cluster_cell_exact((const uint8_t (*)[3])px_cell, n_sub, gmode, &mask, fg, bg);
                    } else {
                        ui_cluster_cell_fast((const uint8_t (*)[3])px_cell, n_sub, gmode, &mask, fg, bg);
                    }

                    cell.cp = lut[mask];
                    if (want_color) {
                        if (mask != 0x00u) { memcpy(cell.fg, fg, 3); cell.flags |= OCT_CELL_HAS_FG; }
                        if (mask != full_mask || gmode == OCT_GLYPH_BRAILLE) {
                            memcpy(cell.bg, bg, 3);
                            cell.flags |= OCT_CELL_HAS_BG;
                        }
                    } else {
                        memcpy(cell.fg, MONO_FG, 3);
                        memcpy(cell.bg, MONO_BG, 3);
                        cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                    }
                }
                oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
            }
        }
        rgb_image_free(&cell_rgb);
    } else {
        size_t work_w = px_w * STILL_WORK_SCALE;
        size_t work_h = px_h * STILL_WORK_SCALE;
        RgbImage work_rgb;
        rgb_image_init(&work_rgb);
        if (resize_area_rgb(src->data, src->w, src->h, work_w, work_h, &work_rgb) != 0) return -1;

        uint8_t *pixels = NULL;
        RgbImage out_rgb;
        rgb_image_init(&out_rgb);
        if (process_work_frame(work_rgb.data, work_w, work_h, px_w, px_h,
                               want_color, opt->debug, &pixels, &out_rgb) != 0) {
            rgb_image_free(&work_rgb);
            return -1;
        }
        rgb_image_free(&work_rgb);

        Styler styler;
        styler_init(&styler, spec.color_mode);
        bool ansi16 = (spec.color_mode == COLOR_ANSI16);
        int ansi16_algo = (spec.pipeline == PIPELINE_BAYER_LIN) ? 1 : 2;

        float (*cell_fg)[3] = NULL;
        float (*cell_bg)[3] = NULL;
        uint8_t *d_mask = NULL, *d_fg = NULL, *d_bg = NULL;

        if (ansi16 && want_color && ansi16_algo == 2) {
            size_t nc = rows * cols;
            d_mask = (uint8_t *)malloc(nc * 3);
            if (!d_mask) { free(pixels); rgb_image_free(&out_rgb); return -1; }
            d_fg = d_mask + nc;
            d_bg = d_mask + 2 * nc;
            if (ansi16_diffuse_frame(&styler, out_rgb.data, px_w, cols, rows, sub_w, sub_h, d_mask, d_fg, d_bg) != 0) {
                free(d_mask); free(pixels); rgb_image_free(&out_rgb); return -1;
            }
        } else if (want_color && !ansi16) {
            if (cell_colors_lab(pixels, out_rgb.data, px_w, cols, rows, sub_w, sub_h, &cell_fg, &cell_bg) != 0) {
                free(pixels); rgb_image_free(&out_rgb); return -1;
            }
        }

        for (size_t r = 0; r < rows; r++) {
            int gr = dst_row + (int)r;
            if (gr < 0 || (size_t)gr >= dst_grid->rows) continue;
            for (size_t c = 0; c < cols; c++) {
                int gc = dst_col + (int)c;
                if (gc < 0 || (size_t)gc >= dst_grid->cols) continue;

                size_t x = c * sub_w, y = r * sub_h;
                uint8_t mask = 0u;
                for (size_t dy = 0; dy < sub_h; dy++) {
                    for (size_t dx = 0; dx < sub_w; dx++) {
                        if (pixels[(y + dy) * px_w + x + dx] != 0) {
                            mask |= (uint8_t)(1u << (dy * sub_w + dx));
                        }
                    }
                }

                OctCell cell;
                memset(&cell, 0, sizeof(cell));
                if (want_color) {
                    size_t idx_cell = r * cols + c;
                    uint8_t fg[3] = {0, 0, 0}, bg[3] = {0, 0, 0};
                    if (d_mask) {
                        mask = d_mask[idx_cell];
                        oct_img_ansi16_index_to_rgb(d_fg[idx_cell], fg);
                        oct_img_ansi16_index_to_rgb(d_bg[idx_cell], bg);
                    } else if (ansi16) {
                        uint32_t p_fg = 0, p_bg = 0;
                        ansi16_pick(&styler, pixels, out_rgb.data, px_w, r, c, sub_w, sub_h, &mask, &p_fg, &p_bg);
                        oct_img_sgr16_to_rgb(p_fg, true, fg);
                        oct_img_sgr16_to_rgb(p_bg, false, bg);
                    } else {
                        float fc[3], bc[3];
                        lab_to_rgb(cell_fg[idx_cell], fc);
                        lab_to_rgb(cell_bg[idx_cell], bc);
                        fg[0] = (uint8_t)clamp_f32(roundf(fc[0] * 255.0f), 0.0f, 255.0f);
                        fg[1] = (uint8_t)clamp_f32(roundf(fc[1] * 255.0f), 0.0f, 255.0f);
                        fg[2] = (uint8_t)clamp_f32(roundf(fc[2] * 255.0f), 0.0f, 255.0f);
                        bg[0] = (uint8_t)clamp_f32(roundf(bc[0] * 255.0f), 0.0f, 255.0f);
                        bg[1] = (uint8_t)clamp_f32(roundf(bc[1] * 255.0f), 0.0f, 255.0f);
                        bg[2] = (uint8_t)clamp_f32(roundf(bc[2] * 255.0f), 0.0f, 255.0f);
                    }
                    if (mask != 0x00u) { memcpy(cell.fg, fg, 3); cell.flags |= OCT_CELL_HAS_FG; }
                    if (mask != full_mask || gmode == OCT_GLYPH_BRAILLE) {
                        memcpy(cell.bg, bg, 3);
                        cell.flags |= OCT_CELL_HAS_BG;
                    }
                } else {
                    memcpy(cell.fg, MONO_FG, 3);
                    memcpy(cell.bg, MONO_BG, 3);
                    cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                }
                cell.cp = lut[mask];
                oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
            }
        }

        free(cell_fg);
        free(cell_bg);
        free(d_mask);
        free(pixels);
        rgb_image_free(&out_rgb);
    }

    if (out_used_cols) *out_used_cols = cols;
    if (out_used_rows) *out_used_rows = rows;
    return 0;
}

int oct_img_render_rgba_to_grid(
    const uint8_t *rgba, size_t w, size_t h,
    const uint8_t css_bg[3],
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
) {
    OctImgRgb rgb;
    oct_img_init(&rgb);
    if (oct_img_rgba_to_rgb(rgba, w, h, css_bg, &rgb) != 0) return -1;
    int rc = oct_img_render_rgb_to_grid(&rgb, opt, dst_grid, dst_col, dst_row, out_used_cols, out_used_rows);
    oct_img_free(&rgb);
    return rc;
}


int oct_img_render_rgba_rect_to_grid(
    const uint8_t *rgba, size_t w, size_t h,
    const uint8_t css_bg[3],
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t c0, size_t r0, size_t c1, size_t r1
) {
    if (!rgba || w == 0 || h == 0 || !dst_grid || !dst_grid->cells) return -1;
    oct_img_ensure_tables();

    OctImgOptions def;
    if (!opt) {
        oct_img_default_options(&def);
        opt = &def;
    }

    size_t cols = opt->cols;
    size_t rows = opt->rows;
    if (cols == 0 || rows == 0) {
        return oct_img_render_rgba_to_grid(rgba, w, h, css_bg, opt, dst_grid, dst_col, dst_row, NULL, NULL);
    }

    if (c1 > cols) c1 = cols;
    if (r1 > rows) r1 = rows;
    if (c0 >= c1 || r0 >= r1) return 0;

    RenderSpec spec = oct_spec_to_internal(opt->spec);
    OctGlyphMode gmode = opt->glyph_mode;
    size_t sub_w = 2u, sub_h = 4u;
    oct_glyph_subdims(gmode, &sub_w, &sub_h);
    size_t n_sub = sub_w * sub_h;
    uint8_t full_mask = oct_glyph_full_mask(gmode);
    const uint32_t *lut = glyph_lut_for(gmode);
    size_t px_w = cols * sub_w;
    size_t px_h = rows * sub_h;

    /* Fast zero-alloc rich path for Quadrant (8x8) and Sextant (8x12) whenever
     * source dimensions are exact cell multiples (e.g. default 4x8 browser cells). */
    if ((gmode == OCT_GLYPH_QUADRANT || gmode == OCT_GLYPH_SEXTANT) &&
        spec_uses_direct_cell_pipeline(spec.pipeline) &&
        (w % cols == 0) && (h % rows == 0)) {
        size_t cw = w / cols;
        size_t ch = h / rows;
        size_t ew = 8u, eh = (gmode == OCT_GLYPH_QUADRANT) ? 8u : 12u;
        bool want_color = (spec.color_mode != COLOR_MONO);
        bool exact_mode = (spec.pipeline == PIPELINE_RGB2_EXACT);
        uint8_t br = css_bg ? css_bg[0] : 255u;
        uint8_t bg = css_bg ? css_bg[1] : 255u;
        uint8_t bb = css_bg ? css_bg[2] : 255u;
        static const uint8_t MONO_FG[3] = {255, 241, 204};
        static const uint8_t MONO_BG[3] = {7, 59, 99};
        size_t stride = w * 4u;

        for (size_t r = r0; r < r1; r++) {
            int gr = dst_row + (int)r;
            if (gr < 0 || (size_t)gr >= dst_grid->rows) continue;
            size_t base_y = r * ch;

            for (size_t c = c0; c < c1; c++) {
                int gc = dst_col + (int)c;
                if (gc < 0 || (size_t)gc >= dst_grid->cols) continue;
                size_t base_x = c * cw;

                /* Ultra-fast solid opaque cell early exit */
                const uint8_t *first_px = rgba + base_y * stride + base_x * 4u;
                if (first_px[3] == 255u) {
                    uint32_t v0;
                    memcpy(&v0, first_px, 4u);
                    bool solid = true;
                    for (size_t sy = 0; sy < ch && solid; sy++) {
                        const uint8_t *rp = rgba + (base_y + sy) * stride + base_x * 4u;
                        for (size_t sx = 0; sx < cw; sx++, rp += 4u) {
                            uint32_t pv;
                            memcpy(&pv, rp, 4u);
                            if (pv != v0) { solid = false; break; }
                        }
                    }
                    if (solid) {
                        OctCell cell;
                        memset(&cell, 0, sizeof(cell));
                        if (want_color) {
                            cell.cp = 0x0020u;
                            cell.bg[0] = first_px[0];
                            cell.bg[1] = first_px[1];
                            cell.bg[2] = first_px[2];
                            cell.flags = OCT_CELL_HAS_BG;
                        } else {
                            uint32_t luma = 77u * first_px[0] + 150u * first_px[1] + 29u * first_px[2];
                            cell.cp = (luma >= 32768u) ? 0x2588u : 0x0020u;
                            memcpy(cell.fg, MONO_FG, 3);
                            memcpy(cell.bg, MONO_BG, 3);
                            cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                        }
                        oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
                        continue;
                    }
                }

                uint8_t px_cell[96][3];
                sample_rgba_tile_to_grid(rgba, stride, base_x, base_y, cw, ch,
                                         br, bg, bb, px_cell, ew, eh);

                UiRichCell rc;
                if (gmode == OCT_GLYPH_QUADRANT) {
                    ui_match_quadrant_rich((const uint8_t (*)[3])px_cell, want_color, exact_mode, &rc);
                } else {
                    ui_match_sextant_rich((const uint8_t (*)[3])px_cell, want_color, exact_mode, &rc);
                }

                OctCell cell;
                memset(&cell, 0, sizeof(cell));
                cell.cp = rc.cp;
                if (want_color) {
                    if (rc.has_fg) { memcpy(cell.fg, rc.fg, 3); cell.flags |= OCT_CELL_HAS_FG; }
                    if (rc.has_bg) { memcpy(cell.bg, rc.bg, 3); cell.flags |= OCT_CELL_HAS_BG; }
                } else {
                    memcpy(cell.fg, MONO_FG, 3);
                    memcpy(cell.bg, MONO_BG, 3);
                    cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                }
                oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
            }
        }
        return 0;
    }

    /* Fast zero-alloc integer path when direct cell pipeline & exact integer scale
     * (e.g. default 4x8 cell => 2x2 RGBA pixels per octant/braille subpixel,
     *  or 4x4 RGBA pixels per halfblock subpixel). */
    if (spec_uses_direct_cell_pipeline(spec.pipeline) &&
        (w % px_w == 0) && (h % px_h == 0)) {
        size_t bx = w / px_w;
        size_t by = h / px_h;
        size_t area = bx * by;
        size_t half = area >> 1;
        bool want_color = (spec.color_mode != COLOR_MONO);
        bool exact_mode = (spec.pipeline == PIPELINE_RGB2_EXACT);
        uint8_t br = css_bg ? css_bg[0] : 255u;
        uint8_t bg = css_bg ? css_bg[1] : 255u;
        uint8_t bb = css_bg ? css_bg[2] : 255u;
        static const uint8_t MONO_FG[3] = {255, 241, 204};
        static const uint8_t MONO_BG[3] = {7, 59, 99};
        size_t stride = w * 4u;

        for (size_t r = r0; r < r1; r++) {
            int gr = dst_row + (int)r;
            if (gr < 0 || (size_t)gr >= dst_grid->rows) continue;
            size_t base_y = r * sub_h * by;

            for (size_t c = c0; c < c1; c++) {
                int gc = dst_col + (int)c;
                if (gc < 0 || (size_t)gc >= dst_grid->cols) continue;
                size_t base_x = c * sub_w * bx;

                uint8_t px8[8][3];
                if (sub_w == 2u && sub_h == 4u && bx == 2u && by == 2u) {
                    /* Ultra-fast exact solid 4x8 opaque cell check */
                    const uint8_t *first_row = rgba + base_y * stride + base_x * 4u;
                    if (first_row[3] == 255u) {
                        uint32_t v0;
                        memcpy(&v0, first_row, 4u);
                        bool solid4x8 = true;
                        for (size_t sy = 0; sy < 8u; sy++) {
                            const uint8_t *rp = rgba + (base_y + sy) * stride + base_x * 4u;
                            uint32_t p0, p1, p2, p3;
                            memcpy(&p0, rp, 4u);
                            memcpy(&p1, rp + 4u, 4u);
                            memcpy(&p2, rp + 8u, 4u);
                            memcpy(&p3, rp + 12u, 4u);
                            if ((p0 ^ v0) | (p1 ^ v0) | (p2 ^ v0) | (p3 ^ v0)) {
                                solid4x8 = false;
                                break;
                            }
                        }
                        if (solid4x8) {
                            OctCell cell;
                            memset(&cell, 0, sizeof(cell));
                            if (want_color) {
                                cell.cp = lut[0x00u];
                                cell.bg[0] = first_row[0];
                                cell.bg[1] = first_row[1];
                                cell.bg[2] = first_row[2];
                                cell.flags = OCT_CELL_HAS_BG;
                            } else {
                                uint32_t luma = 77u * first_row[0] + 150u * first_row[1] + 29u * first_row[2];
                                cell.cp = (luma >= 32768u) ? lut[full_mask] : lut[0x00u];
                                memcpy(cell.fg, MONO_FG, 3);
                                memcpy(cell.bg, MONO_BG, 3);
                                cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                            }
                            oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
                            continue;
                        }
                    }
                    /* Ultra-fast specialized 4x8 cell (2x2 box filter, pure shifts) */
                    for (size_t dy = 0; dy < 4u; dy++) {
                        const uint8_t *row0 = rgba + (base_y + dy * 2u) * stride + base_x * 4u;
                        const uint8_t *row1 = row0 + stride;
                        for (size_t dx = 0; dx < 2u; dx++) {
                            const uint8_t *p00 = row0 + dx * 8u;
                            const uint8_t *p01 = p00 + 4u;
                            const uint8_t *p10 = row1 + dx * 8u;
                            const uint8_t *p11 = p10 + 4u;
                            uint32_t sr, sg, sb;
                            if ((p00[3] & p01[3] & p10[3] & p11[3]) == 255u) {
                                sr = (uint32_t)p00[0] + p01[0] + p10[0] + p11[0];
                                sg = (uint32_t)p00[1] + p01[1] + p10[1] + p11[1];
                                sb = (uint32_t)p00[2] + p01[2] + p10[2] + p11[2];
                            } else {
                                const uint8_t *ps[4] = { p00, p01, p10, p11 };
                                sr = sg = sb = 0;
                                for (int q = 0; q < 4; q++) {
                                    uint32_t a = ps[q][3], ia = 255u - a;
                                    sr += (ps[q][0] * a + br * ia + 127u) / 255u;
                                    sg += (ps[q][1] * a + bg * ia + 127u) / 255u;
                                    sb += (ps[q][2] * a + bb * ia + 127u) / 255u;
                                }
                            }
                            size_t k = dy * 2u + dx;
                            px8[k][0] = (uint8_t)((sr + 2u) >> 2);
                            px8[k][1] = (uint8_t)((sg + 2u) >> 2);
                            px8[k][2] = (uint8_t)((sb + 2u) >> 2);
                        }
                    }
                } else {
                    for (size_t dy = 0; dy < sub_h; dy++) {
                        for (size_t dx = 0; dx < sub_w; dx++) {
                            uint32_t sr = 0, sg = 0, sb = 0;
                            size_t sy0 = base_y + dy * by;
                            size_t sx0 = base_x + dx * bx;
                            for (size_t iy = 0; iy < by; iy++) {
                                const uint8_t *rp = rgba + (sy0 + iy) * stride + sx0 * 4u;
                                for (size_t ix = 0; ix < bx; ix++, rp += 4u) {
                                    if (rp[3] == 255u) {
                                        sr += rp[0]; sg += rp[1]; sb += rp[2];
                                    } else {
                                        uint32_t a = rp[3], ia = 255u - a;
                                        sr += (rp[0] * a + br * ia + 127u) / 255u;
                                        sg += (rp[1] * a + bg * ia + 127u) / 255u;
                                        sb += (rp[2] * a + bb * ia + 127u) / 255u;
                                    }
                                }
                            }
                            size_t k = dy * sub_w + dx;
                            px8[k][0] = (uint8_t)((sr + half) / area);
                            px8[k][1] = (uint8_t)((sg + half) / area);
                            px8[k][2] = (uint8_t)((sb + half) / area);
                        }
                    }
                }

                uint8_t mask = 0u;
                uint8_t fg_c[3] = {MONO_FG[0], MONO_FG[1], MONO_FG[2]};
                uint8_t bg_c[3] = {MONO_BG[0], MONO_BG[1], MONO_BG[2]};

                if (!want_color) {
                    for (size_t k = 0; k < n_sub; k++) {
                        uint32_t luma = 77u * px8[k][0] + 150u * px8[k][1] + 29u * px8[k][2];
                        if (luma >= 32768u) mask |= (uint8_t)(1u << k);
                    }
                } else {
                    /* Near-solid fast path: skip clustering on flat/low-noise blocks */
                    uint8_t rmin = px8[0][0], rmax = rmin;
                    uint8_t gmin = px8[0][1], gmax = gmin;
                    uint8_t bmin = px8[0][2], bmax = bmin;
                    uint32_t sr = rmin, sg = gmin, sb = bmin;
                    for (size_t k = 1; k < n_sub; k++) {
                        uint8_t r8 = px8[k][0], g8 = px8[k][1], b8 = px8[k][2];
                        sr += r8; sg += g8; sb += b8;
                        if (r8 < rmin) rmin = r8; else if (r8 > rmax) rmax = r8;
                        if (g8 < gmin) gmin = g8; else if (g8 > gmax) gmax = g8;
                        if (b8 < bmin) bmin = b8; else if (b8 > bmax) bmax = b8;
                    }
                    if ((unsigned)(rmax - rmin) <= 2u &&
                        (unsigned)(gmax - gmin) <= 2u &&
                        (unsigned)(bmax - bmin) <= 2u) {
                        mask = 0x00u;
                        bg_c[0] = (uint8_t)((sr + (n_sub >> 1)) / n_sub);
                        bg_c[1] = (uint8_t)((sg + (n_sub >> 1)) / n_sub);
                        bg_c[2] = (uint8_t)((sb + (n_sub >> 1)) / n_sub);
                    } else if (exact_mode) {
                        ui_cluster_cell_exact((const uint8_t (*)[3])px8, n_sub, gmode, &mask, fg_c, bg_c);
                    } else {
                        ui_cluster_cell_fast((const uint8_t (*)[3])px8, n_sub, gmode, &mask, fg_c, bg_c);
                    }
                }

                OctCell cell;
                memset(&cell, 0, sizeof(cell));
                cell.cp = lut[mask];
                if (want_color) {
                    if (mask != 0x00u) { memcpy(cell.fg, fg_c, 3); cell.flags |= OCT_CELL_HAS_FG; }
                    if (mask != full_mask || gmode == OCT_GLYPH_BRAILLE) {
                        memcpy(cell.bg, bg_c, 3);
                        cell.flags |= OCT_CELL_HAS_BG;
                    }
                } else {
                    memcpy(cell.fg, MONO_FG, 3);
                    memcpy(cell.bg, MONO_BG, 3);
                    cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                }
                oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
            }
        }
        return 0;
    }

    /* Crop sub-rect for full-frame pipelines (CLAHE/Bayer/FS-err/Lab-KM) so
     * video updates never overwrite native text or re-dither the whole screen. */
    if (c0 > 0 || r0 > 0 || c1 < cols || r1 < rows) {
        size_t x0 = (c0 * w) / cols;
        size_t x1 = (c1 * w + cols - 1u) / cols;
        size_t y0 = (r0 * h) / rows;
        size_t y1 = (r1 * h + rows - 1u) / rows;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x0 >= x1 || y0 >= y1) return 0;
        size_t sub_w = x1 - x0;
        size_t sub_h = y1 - y0;
        static uint8_t *s_sub_buf = NULL;
        static size_t s_sub_cap = 0;
        size_t need = sub_w * sub_h * 4u;
        if (need > s_sub_cap) {
            uint8_t *nb = (uint8_t *)realloc(s_sub_buf, need);
            if (nb) { s_sub_buf = nb; s_sub_cap = need; }
        }
        if (s_sub_buf && s_sub_cap >= need) {
            size_t src_stride = w * 4u;
            size_t dst_stride = sub_w * 4u;
            for (size_t yy = 0; yy < sub_h; yy++) {
                memcpy(s_sub_buf + yy * dst_stride,
                       rgba + (y0 + yy) * src_stride + x0 * 4u,
                       dst_stride);
            }
            OctImgOptions sub_opt = *opt;
            sub_opt.cols = c1 - c0;
            sub_opt.rows = r1 - r0;
            return oct_img_render_rgba_to_grid(s_sub_buf, sub_w, sub_h, css_bg, &sub_opt,
                                                 dst_grid, dst_col + (int)c0, dst_row + (int)r0,
                                                 NULL, NULL);
        }
    }

    return oct_img_render_rgba_to_grid(rgba, w, h, css_bg, opt, dst_grid, dst_col, dst_row, NULL, NULL);
}

int oct_img_render_memory_to_grid(
    const uint8_t *encoded_bytes, size_t len,
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
) {
    OctImgRgb decoded, oriented;
    oct_img_init(&decoded);
    oct_img_init(&oriented);
    if (oct_img_decode_memory(encoded_bytes, len, &decoded) != 0) return -1;
    uint16_t orient = oct_img_exif_orientation_mem(encoded_bytes, len);
    int rc = -1;
    if (orient >= 2 && orient <= 8) {
        if (oct_img_apply_orientation(&decoded, orient, &oriented) == 0) {
            rc = oct_img_render_rgb_to_grid(&oriented, opt, dst_grid, dst_col, dst_row, out_used_cols, out_used_rows);
        }
    } else {
        rc = oct_img_render_rgb_to_grid(&decoded, opt, dst_grid, dst_col, dst_row, out_used_cols, out_used_rows);
    }
    oct_img_free(&decoded);
    oct_img_free(&oriented);
    return rc;
}

bool oct_img_is_video_path(const char *path) {
    if (!path) return false;
    return is_video_path(path);
}

int oct_img_play_video_file(const char *path, size_t cols, OctImgSpec spec) {
    if (!path) return -1;
    oct_img_ensure_tables();
    return play_video(path, cols, oct_spec_to_internal(spec));
}
