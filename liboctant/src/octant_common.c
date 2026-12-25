#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "octant_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>

/* ---------------------------------------------------------------------------
 * Dynamic Byte Buffer
 * --------------------------------------------------------------------------- */

void oct_buf_init(OctByteBuf *b) {
    if (!b) return;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void oct_buf_reset(OctByteBuf *b) {
    if (!b) return;
    b->len = 0;
}

void oct_buf_free(OctByteBuf *b) {
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

int oct_buf_reserve(OctByteBuf *b, size_t extra) {
    if (!b) return -1;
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

int oct_buf_append(OctByteBuf *b, const void *src, size_t n) {
    if (!b) return -1;
    if (n == 0) return 0;
    if (oct_buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

int oct_buf_push_u8(OctByteBuf *b, uint8_t v) {
    return oct_buf_append(b, &v, 1);
}

int oct_buf_printf(OctByteBuf *b, const char *fmt, ...) {
    if (!b || !fmt) return -1;
    va_list args, args2;
    va_start(args, fmt);
    va_copy(args2, args);
    int needed = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (needed < 0) {
        va_end(args2);
        return -1;
    }
    if (oct_buf_reserve(b, (size_t)needed + 1) != 0) {
        va_end(args2);
        return -1;
    }
    vsnprintf((char *)(b->data + b->len), (size_t)needed + 1, fmt, args2);
    va_end(args2);
    b->len += (size_t)needed;
    return 0;
}

int oct_buf_to_cstr(const OctByteBuf *b, char **out_str) {
    if (!b || !out_str) return -1;
    size_t n = b->len;
    char *s = (char *)malloc(n + 1);
    if (!s) return -1;
    if (n > 0 && b->data) memcpy(s, b->data, n);
    s[n] = '\0';
    *out_str = s;
    return 0;
}

int oct_read_entire_file(const char *path, OctByteBuf *out) {
    if (!path || !out) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz > 0) {
            if (oct_buf_reserve(out, (size_t)sz + 1) != 0) {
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
            if (oct_buf_append(out, chunk, n) != 0) {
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

/* ---------------------------------------------------------------------------
 * Unicode 16 Octant LUT
 * --------------------------------------------------------------------------- */

void oct_build_octant_lut(uint32_t table[256]) {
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

uint32_t oct_octant_codepoint(uint8_t mask) {
    static bool initialized = false;
    static uint32_t lut[256];
    if (!initialized) {
        oct_build_octant_lut(lut);
        initialized = true;
    }
    return lut[mask];
}

void oct_glyph_subdims(OctGlyphMode mode, size_t *out_sub_w, size_t *out_sub_h) {
    size_t sw = 2u, sh = 4u;
    switch (mode) {
        case OCT_GLYPH_BRAILLE:   sw = 2u; sh = 4u; break;
        case OCT_GLYPH_SEXTANT:   sw = 2u; sh = 3u; break;
        case OCT_GLYPH_QUADRANT:  sw = 2u; sh = 2u; break;
        case OCT_GLYPH_HALFBLOCK: sw = 1u; sh = 2u; break;
        case OCT_GLYPH_OCTANT:
        default:                  sw = 2u; sh = 4u; break;
    }
    if (out_sub_w) *out_sub_w = sw;
    if (out_sub_h) *out_sub_h = sh;
}

uint8_t oct_glyph_full_mask(OctGlyphMode mode) {
    switch (mode) {
        case OCT_GLYPH_SEXTANT:   return 0x3Fu;
        case OCT_GLYPH_QUADRANT:  return 0x0Fu;
        case OCT_GLYPH_HALFBLOCK: return 0x03u;
        case OCT_GLYPH_BRAILLE:
        case OCT_GLYPH_OCTANT:
        default:                  return 0xFFu;
    }
}

static void oct_build_braille_lut(uint32_t table[256]) {
    /* Row-major 2x4 mask bit (dy*2+dx) -> Unicode Braille dot bit:
     *   (0,0)=0 -> dot1 0x01, (1,0)=1 -> dot4 0x08
     *   (0,1)=2 -> dot2 0x02, (1,1)=3 -> dot5 0x10
     *   (0,2)=4 -> dot3 0x04, (1,2)=5 -> dot6 0x20
     *   (0,3)=6 -> dot7 0x40, (1,3)=7 -> dot8 0x80 */
    static const uint8_t BIT_TO_DOT[8] = {
        0x01u, 0x08u, 0x02u, 0x10u, 0x04u, 0x20u, 0x40u, 0x80u
    };
    table[0] = 0x0020u; /* space for empty/solid-bg cells */
    for (size_t mask = 1; mask < 256; mask++) {
        uint8_t dots = 0u;
        for (int b = 0; b < 8; b++) {
            if (mask & (1u << b)) dots |= BIT_TO_DOT[b];
        }
        table[mask] = 0x2800u + (uint32_t)dots;
    }
}

static void oct_build_sextant_lut(uint32_t table[256]) {
    /* Row-major 2x3 mask (0..63) -> Unicode 13.0 Symbols for Legacy Computing:
     *   0x00 -> SPACE, 0x15 -> ▌ (U+258C), 0x2A -> ▐ (U+2590), 0x3F -> █ (U+2588)
     *   all other 1..62 map sequentially to U+1FB00..U+1FB3B */
    for (size_t i = 0; i < 256; i++) {
        uint8_t m = (uint8_t)(i & 0x3Fu);
        uint32_t cp;
        if (m == 0x00u)      cp = 0x0020u;
        else if (m == 0x15u) cp = 0x258Cu;
        else if (m == 0x2Au) cp = 0x2590u;
        else if (m == 0x3Fu) cp = 0x2588u;
        else {
            uint32_t skip = 1u; /* 0x00 */
            if (m > 0x15u) skip++;
            if (m > 0x2Au) skip++;
            cp = 0x1FB00u + ((uint32_t)m - skip);
        }
        table[i] = cp;
    }
}

static void oct_build_quadrant_lut(uint32_t table[256]) {
    /* Row-major 2x2 mask (bit 0=TL, 1=TR, 2=BL, 3=BR) -> Block Elements U+2580..U+259F */
    static const uint32_t QUAD_CP[16] = {
        0x0020u, /* 0000: space */
        0x2598u, /* 0001: ▘ TL */
        0x259Du, /* 0010: ▝ TR */
        0x2580u, /* 0011: ▀ TL+TR */
        0x2596u, /* 0100: ▖ BL */
        0x258Cu, /* 0101: ▌ TL+BL */
        0x259Eu, /* 0110: ▞ TR+BL */
        0x259Bu, /* 0111: ▛ TL+TR+BL */
        0x2597u, /* 1000: ▗ BR */
        0x259Au, /* 1001: ▚ TL+BR */
        0x2590u, /* 1010: ▐ TR+BR */
        0x259Cu, /* 1011: ▜ TL+TR+BR */
        0x2584u, /* 1100: ▄ BL+BR */
        0x2599u, /* 1101: ▙ TL+BL+BR */
        0x259Fu, /* 1110: ▟ TR+BL+BR */
        0x2588u  /* 1111: █ full */
    };
    for (size_t i = 0; i < 256; i++) {
        table[i] = QUAD_CP[i & 0x0Fu];
    }
}

static void oct_build_halfblock_lut(uint32_t table[256]) {
    /* 1x2 mask (bit 0 = top, bit 1 = bottom) */
    for (size_t i = 0; i < 256; i++) {
        switch (i & 0x03u) {
            case 0u: table[i] = 0x0020u; break; /* space */
            case 1u: table[i] = 0x2580u; break; /* ▀ upper half block */
            case 2u: table[i] = 0x2584u; break; /* ▄ lower half block */
            default: table[i] = 0x2588u; break; /* █ full block */
        }
    }
}

void oct_build_glyph_lut(OctGlyphMode mode, uint32_t table[256]) {
    switch (mode) {
        case OCT_GLYPH_BRAILLE:   oct_build_braille_lut(table); break;
        case OCT_GLYPH_SEXTANT:   oct_build_sextant_lut(table); break;
        case OCT_GLYPH_QUADRANT:  oct_build_quadrant_lut(table); break;
        case OCT_GLYPH_HALFBLOCK: oct_build_halfblock_lut(table); break;
        case OCT_GLYPH_OCTANT:
        default:                  oct_build_octant_lut(table); break;
    }
}

uint32_t oct_glyph_codepoint(OctGlyphMode mode, uint8_t mask) {
    static bool init[OCT_GLYPH_COUNT] = { false };
    static uint32_t luts[OCT_GLYPH_COUNT][256];
    int idx = (int)mode;
    if (idx < 0 || idx >= (int)OCT_GLYPH_COUNT) idx = 0;
    if (!init[idx]) {
        oct_build_glyph_lut((OctGlyphMode)idx, luts[idx]);
        init[idx] = true;
    }
    return luts[idx][mask];
}

const char *oct_glyph_mode_name(OctGlyphMode mode) {
    switch (mode) {
        case OCT_GLYPH_BRAILLE:   return "braille";
        case OCT_GLYPH_SEXTANT:   return "sextant";
        case OCT_GLYPH_QUADRANT:  return "quadrant";
        case OCT_GLYPH_HALFBLOCK: return "halfblock";
        case OCT_GLYPH_OCTANT:
        default:                  return "octant";
    }
}

const char *oct_glyph_mode_short(OctGlyphMode mode) {
    switch (mode) {
        case OCT_GLYPH_BRAILLE:   return "BRL";
        case OCT_GLYPH_SEXTANT:   return "SEX";
        case OCT_GLYPH_QUADRANT:  return "QUA";
        case OCT_GLYPH_HALFBLOCK: return "HLF";
        case OCT_GLYPH_OCTANT:
        default:                  return "OCT";
    }
}

int oct_parse_glyph_mode(const char *s, OctGlyphMode *out_mode) {
    if (!s || !*s || !out_mode) return -1;
    if (oct_str_eq_ci(s, "octant") || oct_str_eq_ci(s, "oct") || oct_str_eq_ci(s, "2x4")) {
        *out_mode = OCT_GLYPH_OCTANT;
        return 0;
    }
    if (oct_str_eq_ci(s, "braille") || oct_str_eq_ci(s, "brl")) {
        *out_mode = OCT_GLYPH_BRAILLE;
        return 0;
    }
    if (oct_str_eq_ci(s, "sextant") || oct_str_eq_ci(s, "sex") || oct_str_eq_ci(s, "2x3")) {
        *out_mode = OCT_GLYPH_SEXTANT;
        return 0;
    }
    if (oct_str_eq_ci(s, "quadrant") || oct_str_eq_ci(s, "quad") ||
        oct_str_eq_ci(s, "qua") || oct_str_eq_ci(s, "qud") || oct_str_eq_ci(s, "2x2")) {
        *out_mode = OCT_GLYPH_QUADRANT;
        return 0;
    }
    if (oct_str_eq_ci(s, "halfblock") || oct_str_eq_ci(s, "half") ||
        oct_str_eq_ci(s, "hlf") || oct_str_eq_ci(s, "1x2")) {
        *out_mode = OCT_GLYPH_HALFBLOCK;
        return 0;
    }
    return -1;
}

OctGlyphMode oct_resolve_glyph_mode_env(void) {
    const char *env = getenv("TGS_GLYPH");
    if (!env || !*env) env = getenv("OCTANT_GLYPH");
    OctGlyphMode m = OCT_GLYPH_OCTANT;
    if (env && *env && oct_parse_glyph_mode(env, &m) == 0)
        return m;
    return OCT_GLYPH_OCTANT;
}

/* ---------------------------------------------------------------------------
 * UTF-8 & String Helpers
 * --------------------------------------------------------------------------- */

int oct_utf8_encode(uint32_t cp, char out[5]) {
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        out[1] = '\0';
        return 1;
    } else if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        out[2] = '\0';
        return 2;
    } else if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        out[3] = '\0';
        return 3;
    } else if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        out[4] = '\0';
        return 4;
    }
    out[0] = ' ';
    out[1] = '\0';
    return 1;
}

int oct_utf8_decode_next(const char *s, size_t len, size_t *io_pos, uint32_t *out_cp) {
    size_t pos = *io_pos;
    if (pos >= len) return 0;
    unsigned char b0 = (unsigned char)s[pos];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        *io_pos = pos + 1;
        return 1;
    } else if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 2 > len) { *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1; }
        unsigned char b1 = (unsigned char)s[pos + 1];
        if ((b1 & 0xC0u) != 0x80u) { *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1; }
        *out_cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        *io_pos = pos + 2;
        return 1;
    } else if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 3 > len) { *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1; }
        unsigned char b1 = (unsigned char)s[pos + 1];
        unsigned char b2 = (unsigned char)s[pos + 2];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1;
        }
        *out_cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                  ((uint32_t)(b1 & 0x3Fu) << 6) |
                  (uint32_t)(b2 & 0x3Fu);
        *io_pos = pos + 3;
        return 1;
    } else if ((b0 & 0xF8u) == 0xF0u) {
        if (pos + 4 > len) { *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1; }
        unsigned char b1 = (unsigned char)s[pos + 1];
        unsigned char b2 = (unsigned char)s[pos + 2];
        unsigned char b3 = (unsigned char)s[pos + 3];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
            *out_cp = 0xFFFDu; *io_pos = pos + 1; return 1;
        }
        *out_cp = ((uint32_t)(b0 & 0x07u) << 18) |
                  ((uint32_t)(b1 & 0x3Fu) << 12) |
                  ((uint32_t)(b2 & 0x3Fu) << 6) |
                  (uint32_t)(b3 & 0x3Fu);
        *io_pos = pos + 4;
        return 1;
    }
    *out_cp = 0xFFFDu;
    *io_pos = pos + 1;
    return 1;
}

size_t oct_utf8_prev(const char *s, size_t off) {
    if (!s || off == 0) return 0;
    size_t p = off - 1;
    while (p > 0 && (((unsigned char)s[p] & 0xC0u) == 0x80u)) p--;
    return p;
}

size_t oct_utf8_next(const char *s, size_t len, size_t off) {
    if (!s || off >= len) return len;
    size_t p = off + 1;
    while (p < len && (((unsigned char)s[p] & 0xC0u) == 0x80u)) p++;
    return p;
}

size_t oct_utf8_codepoint_col(const char *s, size_t byte_off) {
    if (!s) return 0;
    size_t col = 0;
    for (size_t i = 0; i < byte_off; i++) {
        if ((((unsigned char)s[i]) & 0xC0u) != 0x80u) col++;
    }
    return col;
}

size_t oct_cluster_len(const char *s, size_t avail) {
    if (!s || avail == 0) return 0;
    size_t n = 1;
    while (n < avail && ((unsigned char)s[n] & 0xC0u) == 0x80u) n++;
    for (;;) {
        if (n + 1 < avail) {
            unsigned char a = (unsigned char)s[n];
            unsigned char b = (unsigned char)s[n + 1];
            bool comb = (a == 0xCCu) || (a == 0xCDu && b <= 0xAFu) ||
                        (a == 0xD9u && b >= 0x8Bu && b <= 0x9Fu);
            if (comb) { n += 2; continue; }
        }
        break;
    }
    return n;
}

int oct_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

int oct_str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * Color Helpers
 * --------------------------------------------------------------------------- */

OctColorMode oct_detect_color_mode(void) {
    const char *colorterm = getenv("COLORTERM");
    if (colorterm && (oct_str_contains_ci(colorterm, "truecolor") ||
                      oct_str_contains_ci(colorterm, "24bit"))) {
        return OCT_COLOR_TRUE;
    }
    const char *term = getenv("TERM");
    if (term && oct_str_contains_ci(term, "256color")) {
        return OCT_COLOR_256;
    }
    if (term && term[0] != '\0' && strcmp(term, "dumb") != 0) {
        return OCT_COLOR_16;
    }
    return OCT_COLOR_MONO;
}

OctColorMode oct_parse_color_mode(const char *s) {
    if (!s || s[0] == '\0') return OCT_COLOR_TRUE;
    if (oct_str_eq_ci(s, "mono") || oct_str_eq_ci(s, "1bit") || oct_str_eq_ci(s, "none"))
        return OCT_COLOR_MONO;
    if (oct_str_eq_ci(s, "256") || oct_str_eq_ci(s, "8bit") || oct_str_eq_ci(s, "c256"))
        return OCT_COLOR_256;
    if (oct_str_eq_ci(s, "16") || oct_str_eq_ci(s, "4bit") || oct_str_eq_ci(s, "ansi") || oct_str_eq_ci(s, "c16"))
        return OCT_COLOR_16;
    return OCT_COLOR_TRUE;
}

static int oct_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

int oct_parse_rgb(const char *s, uint8_t out_rgb[3]) {
    if (!s || s[0] == '\0' || !out_rgb) return -1;
    const char *p = s;
    if (*p == '#') p++;

    if (strlen(p) == 6) {
        bool ok = true;
        for (int i = 0; i < 6; i++) {
            if (oct_hex_val(p[i]) < 0) { ok = false; break; }
        }
        if (ok) {
            out_rgb[0] = (uint8_t)((oct_hex_val(p[0]) << 4) | oct_hex_val(p[1]));
            out_rgb[1] = (uint8_t)((oct_hex_val(p[2]) << 4) | oct_hex_val(p[3]));
            out_rgb[2] = (uint8_t)((oct_hex_val(p[4]) << 4) | oct_hex_val(p[5]));
            return 0;
        }
    }

    int r = -1, g = -1, b = -1;
    char extra = 0;
    if (sscanf(s, "%d,%d,%d%c", &r, &g, &b, &extra) == 3 &&
        r >= 0 && r <= 255 && g >= 0 && g <= 255 && b >= 0 && b <= 255) {
        out_rgb[0] = (uint8_t)r;
        out_rgb[1] = (uint8_t)g;
        out_rgb[2] = (uint8_t)b;
        return 0;
    }
    return -1;
}

static const uint8_t OCT_PAL16[16][3] = {
    {0, 0, 0},       {128, 0, 0},     {0, 128, 0},     {128, 128, 0},
    {0, 0, 128},     {128, 0, 128},   {0, 128, 128},   {192, 192, 192},
    {128, 128, 128}, {255, 0, 0},     {0, 255, 0},     {255, 255, 0},
    {0, 0, 255},     {255, 0, 255},   {0, 255, 255},   {255, 255, 255}
};

uint8_t oct_rgb_to_256(const uint8_t rgb[3]) {
    static const int CUBE_LEVELS[6] = {0, 95, 135, 175, 215, 255};
    int r = rgb[0], g = rgb[1], b = rgb[2];

    int ri = 0, gi = 0, bi = 0;
    int best_rd = 100000000, best_gd = 100000000, best_bd = 100000000;
    for (int i = 0; i < 6; i++) {
        int rd = (r - CUBE_LEVELS[i]) * (r - CUBE_LEVELS[i]);
        int gd = (g - CUBE_LEVELS[i]) * (g - CUBE_LEVELS[i]);
        int bd = (b - CUBE_LEVELS[i]) * (b - CUBE_LEVELS[i]);
        if (rd < best_rd) { best_rd = rd; ri = i; }
        if (gd < best_gd) { best_gd = gd; gi = i; }
        if (bd < best_bd) { best_bd = bd; bi = i; }
    }
    int cube_idx = 16 + 36 * ri + 6 * gi + bi;
    int cr = CUBE_LEVELS[ri], cg = CUBE_LEVELS[gi], cb = CUBE_LEVELS[bi];
    int cube_err = (r - cr) * (r - cr) + (g - cg) * (g - cg) + (b - cb) * (b - cb);

    int gray_avg = (r + g + b) / 3;
    int gi_ramp = (gray_avg - 8 + 5) / 10;
    if (gi_ramp < 0) gi_ramp = 0;
    if (gi_ramp > 23) gi_ramp = 23;
    int gray_val = 8 + gi_ramp * 10;
    int gray_idx = 232 + gi_ramp;
    int gray_err = (r - gray_val) * (r - gray_val) +
                   (g - gray_val) * (g - gray_val) +
                   (b - gray_val) * (b - gray_val);

    return (uint8_t)((gray_err < cube_err) ? gray_idx : cube_idx);
}

uint8_t oct_rgb_to_16(const uint8_t rgb[3]) {
    int best_idx = 0;
    int best_dist = 100000000;
    for (int i = 0; i < 16; i++) {
        int dr = (int)rgb[0] - (int)OCT_PAL16[i][0];
        int dg = (int)rgb[1] - (int)OCT_PAL16[i][1];
        int db = (int)rgb[2] - (int)OCT_PAL16[i][2];
        int dist = dr * dr + dg * dg + db * db;
        if (dist < best_dist) {
            best_dist = dist;
            best_idx = i;
        }
    }
    return (uint8_t)best_idx;
}

int oct_fg_16_sgr(uint8_t idx16) {
    return (idx16 < 8) ? (30 + (int)idx16) : (90 + (int)(idx16 - 8));
}

int oct_bg_16_sgr(uint8_t idx16) {
    return (idx16 < 8) ? (40 + (int)idx16) : (100 + (int)(idx16 - 8));
}

void oct_palette_rgb(OctColorMode mode, int idx, uint8_t out[3]) {
    static const int CUBE[6] = {0, 95, 135, 175, 215, 255};
    if (mode == OCT_COLOR_16 || idx < 16) {
        out[0] = OCT_PAL16[idx & 15][0];
        out[1] = OCT_PAL16[idx & 15][1];
        out[2] = OCT_PAL16[idx & 15][2];
    } else if (idx < 232) {
        int n = idx - 16;
        out[0] = (uint8_t)CUBE[n / 36];
        out[1] = (uint8_t)CUBE[(n / 6) % 6];
        out[2] = (uint8_t)CUBE[n % 6];
    } else {
        int v = 8 + (idx - 232) * 10;
        out[0] = out[1] = out[2] = (uint8_t)v;
    }
}

int oct_luma(const uint8_t c[3]) {
    return (int)((2126 * (int)c[0] + 7152 * (int)c[1] + 722 * (int)c[2]) / 10000);
}

void oct_pair_guard(OctColorMode mode, const uint8_t fg[3], const uint8_t bg[3],
                    uint8_t *f, uint8_t *b) {
    if (*f != *b) return;
    if (fg[0] == bg[0] && fg[1] == bg[1] && fg[2] == bg[2]) return;
    int lf = oct_luma(fg), lb = oct_luma(bg);
    if (lf == lb) return;
    int want = (lf > lb) ? 1 : -1;
    uint8_t brgb[3];
    oct_palette_rgb(mode, *b, brgb);
    int lbq = oct_luma(brgb);
    int first = (mode == OCT_COLOR_256) ? 16 : 0;
    int last  = (mode == OCT_COLOR_256) ? 255 : 15;
    int best = -1, best_d = 0x7fffffff;
    for (int i = first; i <= last; i++) {
        if (i == *b) continue;
        uint8_t c[3];
        oct_palette_rgb(mode, i, c);
        if ((oct_luma(c) - lbq) * want <= 0) continue;
        int dr = (int)c[0] - fg[0], dg = (int)c[1] - fg[1], db = (int)c[2] - fg[2];
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) { best_d = d; best = i; }
    }
    if (best >= 0) *f = (uint8_t)best;
}

/* ---------------------------------------------------------------------------
 * Unified Terminal Cell Grid (Compositor Surface)
 * --------------------------------------------------------------------------- */

int oct_grid_init(OctCellGrid *g, size_t cols, size_t rows) {
    if (!g || cols == 0 || rows == 0 || cols > SIZE_MAX / rows) return -1;
    memset(g, 0, sizeof(*g));
    size_t n = cols * rows;
    if (n > SIZE_MAX / sizeof(OctCell)) return -1;
    g->cells = (OctCell *)calloc(n, sizeof(OctCell));
    if (!g->cells) return -1;
    g->cols = cols;
    g->rows = rows;
    for (size_t i = 0; i < n; i++) {
        g->cells[i].cp = ' ';
    }
    return 0;
}

void oct_grid_free(OctCellGrid *g) {
    if (!g) return;
    free(g->cells);
    g->cells = NULL;
    g->cols = 0;
    g->rows = 0;
}

void oct_grid_clear(OctCellGrid *g, uint32_t fill_cp, const uint8_t fg[3], const uint8_t bg[3]) {
    if (!g || !g->cells) return;
    OctCell tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.cp = fill_cp ? fill_cp : ' ';
    if (fg) {
        memcpy(tmpl.fg, fg, 3);
        tmpl.flags |= OCT_CELL_HAS_FG;
    }
    if (bg) {
        memcpy(tmpl.bg, bg, 3);
        tmpl.flags |= OCT_CELL_HAS_BG;
    }
    size_t n = g->cols * g->rows;
    for (size_t i = 0; i < n; i++) g->cells[i] = tmpl;
}

void oct_grid_fill_rect(OctCellGrid *g, int x, int y, int w, int h,
                        uint32_t fill_cp, const uint8_t fg[3], const uint8_t bg[3], uint8_t extra_flags) {
    if (!g || !g->cells || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > (int)g->cols) x1 = (int)g->cols;
    if (y1 > (int)g->rows) y1 = (int)g->rows;
    if (x0 >= x1 || y0 >= y1) return;

    OctCell tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.cp = fill_cp ? fill_cp : ' ';
    tmpl.flags = extra_flags;
    if (fg) { memcpy(tmpl.fg, fg, 3); tmpl.flags |= OCT_CELL_HAS_FG; }
    if (bg) { memcpy(tmpl.bg, bg, 3); tmpl.flags |= OCT_CELL_HAS_BG; }

    for (int r = y0; r < y1; r++) {
        size_t row_off = (size_t)r * g->cols;
        for (int c = x0; c < x1; c++) {
            g->cells[row_off + (size_t)c] = tmpl;
        }
    }
}

void oct_grid_put_cell(OctCellGrid *g, size_t col, size_t row, const OctCell *cell) {
    if (!g || !g->cells || !cell) return;
    if (col >= g->cols || row >= g->rows) return;
    g->cells[row * g->cols + col] = *cell;
}

void oct_grid_blit(OctCellGrid *dst, int dst_col, int dst_row, const OctCellGrid *src) {
    if (!dst || !dst->cells || !src || !src->cells) return;
    for (size_t r = 0; r < src->rows; r++) {
        int dr = dst_row + (int)r;
        if (dr < 0 || (size_t)dr >= dst->rows) continue;
        for (size_t c = 0; c < src->cols; c++) {
            int dc = dst_col + (int)c;
            if (dc < 0 || (size_t)dc >= dst->cols) continue;
            dst->cells[(size_t)dr * dst->cols + (size_t)dc] = src->cells[r * src->cols + c];
        }
    }
}

static bool oct_cp_is_bidi_ctrl(uint32_t cp) {
    return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu ||
           (cp >= 0x202Au && cp <= 0x202Eu) ||
           (cp >= 0x2066u && cp <= 0x2069u);
}

static bool oct_cp_is_zero_width(uint32_t cp) {
    return (cp >= 0x0300u && cp <= 0x036Fu) ||
           (cp >= 0x064Bu && cp <= 0x065Fu) ||
           (cp == 0x0670u) ||
           (cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu) ||
           oct_cp_is_bidi_ctrl(cp);
}

static bool oct_cp_is_wide(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           (cp >= 0x2E80u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE6Fu) ||
           (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0x1F300u && cp <= 0x1FAFFu);
}

int oct_grid_draw_native_text(
    OctCellGrid *g,
    int col,
    int row,
    int max_cols,
    const char *utf8_text,
    const uint8_t fg[3],
    const uint8_t bg[3],
    uint8_t style_flags
) {
    if (!g || !g->cells || !utf8_text) return 0;
    if (row < 0 || (size_t)row >= g->rows) return 0;
    if (max_cols <= 0) max_cols = (int)g->cols - col;
    if (max_cols <= 0) return 0;

    size_t len = strlen(utf8_text);
    size_t pos = 0;
    int written = 0;
    int last_dst_c = -1;

    while (pos < len && written <= max_cols) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(utf8_text, len, &pos, &cp) <= 0) break;
        if (cp == '\n' || cp == '\r') break;
        if (cp == '\t') cp = ' ';
        if (oct_cp_is_zero_width(cp)) {
            if (cp != 0xFEFFu && cp != 0x200Bu && !oct_cp_is_bidi_ctrl(cp) && last_dst_c >= 0 && (size_t)last_dst_c < g->cols) {
                OctCell *prev = &g->cells[(size_t)row * g->cols + (size_t)last_dst_c];
                if (prev->comb_len < OCT_CELL_MAX_COMB)
                    prev->comb[prev->comb_len++] = cp;
            }
            continue;
        }
        if (written >= max_cols) break;

        int w = oct_cp_is_wide(cp) ? 2 : 1;
        if (written + w > max_cols) break;

        int dst_c = col + written;
        if (dst_c >= 0 && (size_t)dst_c < g->cols) {
            OctCell *cell = &g->cells[(size_t)row * g->cols + (size_t)dst_c];
            cell->cp = cp;
            cell->comb_len = 0;
            cell->flags = (uint8_t)(style_flags & ~(OCT_CELL_HAS_FG | OCT_CELL_HAS_BG | OCT_CELL_WIDE_CONT));
            if (fg) {
                memcpy(cell->fg, fg, 3);
                cell->flags |= OCT_CELL_HAS_FG;
            }
            if (bg) {
                memcpy(cell->bg, bg, 3);
                cell->flags |= OCT_CELL_HAS_BG;
            } else {
                /* Preserve existing background when bg == NULL (transparent text overlay) */
                cell->flags |= (g->cells[(size_t)row * g->cols + (size_t)dst_c].flags & OCT_CELL_HAS_BG);
            }
            if (w == 2 && (size_t)(dst_c + 1) < g->cols) {
                OctCell *cont = &g->cells[(size_t)row * g->cols + (size_t)(dst_c + 1)];
                *cont = *cell;
                cont->cp = 0;
                cont->comb_len = 0;
                cont->flags |= OCT_CELL_WIDE_CONT;
            }
            last_dst_c = dst_c;
        } else {
            last_dst_c = -1;
        }
        written += w;
    }
    return written;
}

int oct_grid_render_ansi(
    const OctCellGrid *g,
    OctColorMode mode,
    bool synchronized_update,
    bool trailing_newline,
    OctByteBuf *out
) {
    if (!g || !g->cells || !out) return -1;

    if (synchronized_update) {
        if (oct_buf_append(out, "\x1b[?2026h\x1b[H", 11) != 0) return -1;
    }
    if (!trailing_newline) {
        /* Interactive full-screen overwrite: no \x1b[2J black flash */
        if (oct_buf_append(out, synchronized_update ? "\x1b[0m" : "\x1b[0m\x1b[H",
                           synchronized_update ? 4 : 7) != 0) return -1;
    }

    const uint8_t STYLE_MASK = OCT_CELL_BOLD | OCT_CELL_ITALIC | OCT_CELL_UNDERLINE |
                               OCT_CELL_STRIKE | OCT_CELL_INVERSE;

    for (size_t r = 0; r < g->rows; r++) {
        if (!trailing_newline) {
            if (oct_buf_printf(out, "\x1b[%zu;1H", r + 1) != 0) return -1;
        }
        bool has_fg = false, has_bg = false;
        uint32_t cur_fg = 0, cur_bg = 0;
        uint8_t cur_style = 0;

        for (size_t c = 0; c < g->cols; c++) {
            const OctCell *cell = &g->cells[r * g->cols + c];
            if (cell->flags & OCT_CELL_WIDE_CONT) continue;

            uint8_t style = cell->flags & STYLE_MASK;
            bool bg_space = (cell->cp == ' ' && cell->comb_len == 0 &&
                             (cell->flags & OCT_CELL_HAS_FG) == 0 &&
                             (style & (OCT_CELL_UNDERLINE | OCT_CELL_STRIKE | OCT_CELL_INVERSE)) == 0);
            bool want_bg = (mode != OCT_COLOR_MONO) && ((cell->flags & OCT_CELL_HAS_BG) != 0);
            /* Give pure background spaces fg=bg so terminals never merge them into adjacent RTL BiDi runs */
            bool want_fg = (mode != OCT_COLOR_MONO) &&
                           (bg_space ? want_bg : ((cell->flags & OCT_CELL_HAS_FG) != 0));
            const uint8_t *efg = bg_space ? cell->bg : cell->fg;

            uint32_t fcode = 0, bcode = 0;
            if (want_fg || want_bg) {
                if (mode == OCT_COLOR_TRUE) {
                    fcode = ((uint32_t)efg[0] << 16) | ((uint32_t)efg[1] << 8) | efg[2];
                    bcode = ((uint32_t)cell->bg[0] << 16) | ((uint32_t)cell->bg[1] << 8) | cell->bg[2];
                } else if (mode == OCT_COLOR_256) {
                    uint8_t f = want_fg ? oct_rgb_to_256(efg) : 0;
                    uint8_t b = want_bg ? oct_rgb_to_256(cell->bg) : 0;
                    if (want_fg && want_bg) oct_pair_guard(OCT_COLOR_256, efg, cell->bg, &f, &b);
                    fcode = f;
                    bcode = b;
                } else {
                    uint8_t f = want_fg ? oct_rgb_to_16(efg) : 0;
                    uint8_t b = want_bg ? oct_rgb_to_16(cell->bg) : 0;
                    if (want_fg && want_bg) oct_pair_guard(OCT_COLOR_16, efg, cell->bg, &f, &b);
                    fcode = (uint32_t)oct_fg_16_sgr(f);
                    bcode = (uint32_t)oct_bg_16_sgr(b);
                }
            }

            bool reset_needed = (style != cur_style) ||
                                (has_fg && !want_fg) ||
                                (has_bg && !want_bg);
            bool emit_fg = want_fg && (reset_needed || !has_fg || cur_fg != fcode);
            bool emit_bg = want_bg && (reset_needed || !has_bg || cur_bg != bcode);

            if (reset_needed || emit_fg || emit_bg) {
                if (oct_buf_append(out, "\x1b[", 2) != 0) return -1;
                bool first = true;
                if (reset_needed) {
                    if (oct_buf_push_u8(out, '0') != 0) return -1;
                    first = false;
                    if (style & OCT_CELL_BOLD)      { if (oct_buf_append(out, ";1", 2) != 0) return -1; }
                    if (style & OCT_CELL_ITALIC)    { if (oct_buf_append(out, ";3", 2) != 0) return -1; }
                    if (style & OCT_CELL_UNDERLINE) { if (oct_buf_append(out, ";4", 2) != 0) return -1; }
                    if (style & OCT_CELL_INVERSE)   { if (oct_buf_append(out, ";7", 2) != 0) return -1; }
                    if (style & OCT_CELL_STRIKE)    { if (oct_buf_append(out, ";9", 2) != 0) return -1; }
                    cur_style = style;
                    has_fg = false;
                    has_bg = false;
                }
                if (emit_fg) {
                    if (!first && oct_buf_push_u8(out, ';') != 0) return -1;
                    first = false;
                    if (mode == OCT_COLOR_TRUE) {
                        if (oct_buf_printf(out, "38;2;%u;%u;%u", efg[0], efg[1], efg[2]) != 0) return -1;
                    } else if (mode == OCT_COLOR_256) {
                        if (oct_buf_printf(out, "38;5;%u", (unsigned)fcode) != 0) return -1;
                    } else {
                        if (oct_buf_printf(out, "%u", (unsigned)fcode) != 0) return -1;
                    }
                    cur_fg = fcode;
                    has_fg = true;
                }
                if (emit_bg) {
                    if (!first && oct_buf_push_u8(out, ';') != 0) return -1;
                    first = false;
                    if (mode == OCT_COLOR_TRUE) {
                        if (oct_buf_printf(out, "48;2;%u;%u;%u", cell->bg[0], cell->bg[1], cell->bg[2]) != 0) return -1;
                    } else if (mode == OCT_COLOR_256) {
                        if (oct_buf_printf(out, "48;5;%u", (unsigned)bcode) != 0) return -1;
                    } else {
                        if (oct_buf_printf(out, "%u", (unsigned)bcode) != 0) return -1;
                    }
                    cur_bg = bcode;
                    has_bg = true;
                }
                if (oct_buf_push_u8(out, 'm') != 0) return -1;
            }

            char u8[5];
            uint32_t cp = cell->cp ? cell->cp : ' ';
            int ulen = oct_utf8_encode(cp, u8);
            if (oct_buf_append(out, u8, (size_t)ulen) != 0) return -1;
            for (uint8_t k = 0; k < cell->comb_len && k < OCT_CELL_MAX_COMB; k++) {
                int clen = oct_utf8_encode(cell->comb[k], u8);
                if (oct_buf_append(out, u8, (size_t)clen) != 0) return -1;
            }
        }

        if (oct_buf_append(out, "\x1b[0m", 4) != 0) return -1;
        if (trailing_newline) {
            if (oct_buf_push_u8(out, '\n') != 0) return -1;
        }
    }

    if (synchronized_update) {
        if (oct_buf_append(out, "\x1b[?2026l", 8) != 0) return -1;
    }
    return 0;
}

int oct_grid_render_ansi_diff(
    const OctCellGrid *cur,
    OctCellGrid *prev,
    OctColorMode mode,
    bool synchronized_update,
    OctByteBuf *out
) {
    if (!cur || !cur->cells || !prev || !out) return -1;

    size_t total = cur->cols * cur->rows;
    if (!prev->cells || prev->cols != cur->cols || prev->rows != cur->rows) {
        oct_grid_free(prev);
        if (oct_grid_init(prev, cur->cols, cur->rows) != 0)
            return oct_grid_render_ansi(cur, mode, synchronized_update, false, out);
        memcpy(prev->cells, cur->cells, total * sizeof(OctCell));
        return oct_grid_render_ansi(cur, mode, synchronized_update, false, out);
    }

    const uint8_t STYLE_MASK = OCT_CELL_BOLD | OCT_CELL_ITALIC | OCT_CELL_UNDERLINE |
                               OCT_CELL_STRIKE | OCT_CELL_INVERSE;

    bool began = false;
    bool has_fg = false, has_bg = false;
    uint32_t cur_fg = 0, cur_bg = 0;
    uint8_t cur_style = 0;
    size_t cursor_r = (size_t)-1, cursor_c = (size_t)-1;

    for (size_t r = 0; r < cur->rows; r++) {
        for (size_t c = 0; c < cur->cols; c++) {
            size_t idx = r * cur->cols + c;
            const OctCell *cell = &cur->cells[idx];
            if (cell->flags & OCT_CELL_WIDE_CONT) continue;

            bool wide = (c + 1 < cur->cols) && ((cur->cells[idx + 1].flags & OCT_CELL_WIDE_CONT) != 0);
            const OctCell *pcell = &prev->cells[idx];
            bool same = (cell->cp == pcell->cp &&
                         cell->comb_len == pcell->comb_len &&
                         (cell->comb_len == 0 || memcmp(cell->comb, pcell->comb, cell->comb_len * sizeof(uint32_t)) == 0) &&
                         cell->flags == pcell->flags &&
                         memcmp(cell->fg, pcell->fg, 3) == 0 &&
                         memcmp(cell->bg, pcell->bg, 3) == 0);
            if (same && wide) {
                const OctCell *nc = &cur->cells[idx + 1];
                const OctCell *pn = &prev->cells[idx + 1];
                same = (nc->cp == pn->cp && nc->flags == pn->flags &&
                        memcmp(nc->fg, pn->fg, 3) == 0 && memcmp(nc->bg, pn->bg, 3) == 0);
            }
            if (same) continue;

            if (!began) {
                if (synchronized_update) {
                    if (oct_buf_append(out, "\x1b[?2026h", 8) != 0) return -1;
                }
                began = true;
            }
            if (cursor_r != r || cursor_c != c) {
                /* Always use absolute CUP to avoid column drift on wide/octant/emoji glyphs */
                if (oct_buf_printf(out, "\x1b[%zu;%zuH", r + 1, c + 1) != 0) return -1;
            }

            uint8_t style = cell->flags & STYLE_MASK;
            bool bg_space = (cell->cp == ' ' && cell->comb_len == 0 &&
                             (cell->flags & OCT_CELL_HAS_FG) == 0 &&
                             (style & (OCT_CELL_UNDERLINE | OCT_CELL_STRIKE | OCT_CELL_INVERSE)) == 0);
            bool want_bg = (mode != OCT_COLOR_MONO) && ((cell->flags & OCT_CELL_HAS_BG) != 0);
            /* Give pure background spaces fg=bg so terminals never merge them into adjacent RTL BiDi runs */
            bool want_fg = (mode != OCT_COLOR_MONO) &&
                           (bg_space ? want_bg : ((cell->flags & OCT_CELL_HAS_FG) != 0));
            const uint8_t *efg = bg_space ? cell->bg : cell->fg;

            uint32_t fcode = 0, bcode = 0;
            if (want_fg || want_bg) {
                if (mode == OCT_COLOR_TRUE) {
                    fcode = ((uint32_t)efg[0] << 16) | ((uint32_t)efg[1] << 8) | efg[2];
                    bcode = ((uint32_t)cell->bg[0] << 16) | ((uint32_t)cell->bg[1] << 8) | cell->bg[2];
                } else if (mode == OCT_COLOR_256) {
                    uint8_t f = want_fg ? oct_rgb_to_256(efg) : 0;
                    uint8_t b = want_bg ? oct_rgb_to_256(cell->bg) : 0;
                    if (want_fg && want_bg) oct_pair_guard(OCT_COLOR_256, efg, cell->bg, &f, &b);
                    fcode = f;
                    bcode = b;
                } else {
                    uint8_t f = want_fg ? oct_rgb_to_16(efg) : 0;
                    uint8_t b = want_bg ? oct_rgb_to_16(cell->bg) : 0;
                    if (want_fg && want_bg) oct_pair_guard(OCT_COLOR_16, efg, cell->bg, &f, &b);
                    fcode = (uint32_t)oct_fg_16_sgr(f);
                    bcode = (uint32_t)oct_bg_16_sgr(b);
                }
            }

            bool reset_needed = (style != cur_style) ||
                                (has_fg && !want_fg) ||
                                (has_bg && !want_bg);
            bool emit_fg = want_fg && (reset_needed || !has_fg || cur_fg != fcode);
            bool emit_bg = want_bg && (reset_needed || !has_bg || cur_bg != bcode);

            if (reset_needed || emit_fg || emit_bg) {
                if (oct_buf_append(out, "\x1b[", 2) != 0) return -1;
                bool first = true;
                if (reset_needed) {
                    if (oct_buf_push_u8(out, '0') != 0) return -1;
                    first = false;
                    if (style & OCT_CELL_BOLD)      { if (oct_buf_append(out, ";1", 2) != 0) return -1; }
                    if (style & OCT_CELL_ITALIC)    { if (oct_buf_append(out, ";3", 2) != 0) return -1; }
                    if (style & OCT_CELL_UNDERLINE) { if (oct_buf_append(out, ";4", 2) != 0) return -1; }
                    if (style & OCT_CELL_INVERSE)   { if (oct_buf_append(out, ";7", 2) != 0) return -1; }
                    if (style & OCT_CELL_STRIKE)    { if (oct_buf_append(out, ";9", 2) != 0) return -1; }
                    cur_style = style;
                    has_fg = false;
                    has_bg = false;
                }
                if (emit_fg) {
                    if (!first && oct_buf_push_u8(out, ';') != 0) return -1;
                    first = false;
                    if (mode == OCT_COLOR_TRUE) {
                        if (oct_buf_printf(out, "38;2;%u;%u;%u", efg[0], efg[1], efg[2]) != 0) return -1;
                    } else if (mode == OCT_COLOR_256) {
                        if (oct_buf_printf(out, "38;5;%u", (unsigned)fcode) != 0) return -1;
                    } else {
                        if (oct_buf_printf(out, "%u", (unsigned)fcode) != 0) return -1;
                    }
                    cur_fg = fcode;
                    has_fg = true;
                }
                if (emit_bg) {
                    if (!first && oct_buf_push_u8(out, ';') != 0) return -1;
                    first = false;
                    if (mode == OCT_COLOR_TRUE) {
                        if (oct_buf_printf(out, "48;2;%u;%u;%u", cell->bg[0], cell->bg[1], cell->bg[2]) != 0) return -1;
                    } else if (mode == OCT_COLOR_256) {
                        if (oct_buf_printf(out, "48;5;%u", (unsigned)bcode) != 0) return -1;
                    } else {
                        if (oct_buf_printf(out, "%u", (unsigned)bcode) != 0) return -1;
                    }
                    cur_bg = bcode;
                    has_bg = true;
                }
                if (oct_buf_push_u8(out, 'm') != 0) return -1;
            }

            char u8[5];
            uint32_t cp = cell->cp ? cell->cp : ' ';
            int ulen = oct_utf8_encode(cp, u8);
            if (oct_buf_append(out, u8, (size_t)ulen) != 0) return -1;
            for (uint8_t k = 0; k < cell->comb_len && k < OCT_CELL_MAX_COMB; k++) {
                int clen = oct_utf8_encode(cell->comb[k], u8);
                if (oct_buf_append(out, u8, (size_t)clen) != 0) return -1;
            }

            prev->cells[idx] = *cell;
            if (wide)
                prev->cells[idx + 1] = cur->cells[idx + 1];
            cursor_r = r;
            cursor_c = c + (wide ? 2u : 1u);
        }
    }

    if (began) {
        if (oct_buf_append(out, "\x1b[0m", 4) != 0) return -1;
        if (synchronized_update) {
            if (oct_buf_append(out, "\x1b[?2026l", 8) != 0) return -1;
        }
    }
    return 0;
}
