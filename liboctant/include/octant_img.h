#ifndef OCTANT_IMG_H
#define OCTANT_IMG_H

#include "octant_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t   w;
    size_t   h;
    uint8_t *data; /* tightly packed RGB24: w * h * 3 */
} OctImgRgb;

typedef enum {
    OCT_IMG_PIPE_RGB2_FAST = 0,
    OCT_IMG_PIPE_RGB2_EXACT,
    OCT_IMG_PIPE_LAB_KM,
    OCT_IMG_PIPE_FS_ERR,
    OCT_IMG_PIPE_BAYER_LIN,
    OCT_IMG_PIPE_LUMA_1BIT,
    OCT_IMG_PIPE_CLAHE_STROKE_1BIT
} OctImgPipeline;

typedef struct {
    const char    *name;
    OctImgPipeline pipeline;
    OctColorMode   color_mode;
} OctImgSpec;

typedef struct {
    OctImgSpec   spec;
    OctGlyphMode glyph_mode;     /* OCT_GLYPH_OCTANT (default), BRAILLE, SEXTANT, QUADRANT, HALFBLOCK */
    size_t       cols;           /* target width in terminal columns */
    size_t       rows;           /* 0 = auto preserve aspect ratio; >0 = exact cell rows */
    bool         trailing_newline; /* for ANSI buffer output */
    bool         debug;
} OctImgOptions;

/* Lifecycle & image buffers */
void oct_img_init(OctImgRgb *img);
void oct_img_free(OctImgRgb *img);
int  oct_img_alloc(OctImgRgb *img, size_t w, size_t h, bool zero_init);

/* Spec lookup & defaults */
const OctImgSpec *oct_img_find_spec(const char *name);
OctImgSpec        oct_img_resolve_auto_spec(void);
void              oct_img_default_options(OctImgOptions *opt);

/* Pure-C99 decoding (PNG, Baseline JPEG, BMP) + EXIF orientation */
int      oct_img_decode_memory(const uint8_t *bytes, size_t len, OctImgRgb *out);
int      oct_img_load_file(const char *path, bool allow_ffmpeg_fallback, OctImgRgb *out);
uint16_t oct_img_exif_orientation_mem(const uint8_t *bytes, size_t len);
uint16_t oct_img_exif_orientation_file(const char *path);
int      oct_img_apply_orientation(const OctImgRgb *src, uint16_t orientation, OctImgRgb *out);

/* Utility for browser engines (soie): alpha-composite RGBA32 over CSS background RGB */
int oct_img_rgba_to_rgb(const uint8_t *rgba, size_t w, size_t h,
                        const uint8_t bg_rgb[3], OctImgRgb *out);
int oct_img_resize_area(const OctImgRgb *src, size_t dw, size_t dh, OctImgRgb *out);

/* Render directly into ANSI UTF-8 buffer */
int oct_img_render_rgb_ansi(const OctImgRgb *src, const OctImgOptions *opt, OctByteBuf *out_ansi);

/* Render and composite directly into an OctCellGrid at (dst_col, dst_row) */
int oct_img_render_rgb_to_grid(
    const OctImgRgb *src,
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
);

/* Convenience wrappers for soie <img> / <canvas> / <video> frames */
int oct_img_render_rgba_to_grid(
    const uint8_t *rgba, size_t w, size_t h,
    const uint8_t css_bg[3],
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
);

/* Zero-allocation fast path for dirty cell rectangle [c0..c1, r0..r1) */
int oct_img_render_rgba_rect_to_grid(
    const uint8_t *rgba, size_t w, size_t h,
    const uint8_t css_bg[3],
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t c0, size_t r0, size_t c1, size_t r1
);

int oct_img_render_memory_to_grid(
    const uint8_t *encoded_bytes, size_t len,
    const OctImgOptions *opt,
    OctCellGrid *dst_grid,
    int dst_col,
    int dst_row,
    size_t *out_used_cols,
    size_t *out_used_rows
);

/* Optional POSIX ffmpeg video player (from octant1bit.c) */
bool oct_img_is_video_path(const char *path);
int  oct_img_play_video_file(const char *path, size_t cols, OctImgSpec spec);

#ifdef __cplusplus
}
#endif

#endif /* OCTANT_IMG_H */
