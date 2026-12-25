#ifndef OCTANT_COMMON_H
#define OCTANT_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Color Depth Modes (unified across image, text, editor, and terminal grid)
 * --------------------------------------------------------------------------- */

typedef enum {
    OCT_COLOR_MONO = 0, /* 1-bit monochrome / no ANSI color escapes */
    OCT_COLOR_16   = 1, /* 16-color ANSI (30-37/90-97, 40-47/100-107) */
    OCT_COLOR_256  = 2, /* 256-color xterm palette (38;5;idx, 48;5;idx) */
    OCT_COLOR_TRUE = 3  /* 24-bit TrueColor RGB (38;2;r;g;b, 48;2;r;g;b) */
} OctColorMode;

/* ---------------------------------------------------------------------------
 * Dynamic Byte Buffer
 * --------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} OctByteBuf;

void oct_buf_init(OctByteBuf *b);
void oct_buf_reset(OctByteBuf *b);
void oct_buf_free(OctByteBuf *b);
int  oct_buf_reserve(OctByteBuf *b, size_t extra);
int  oct_buf_append(OctByteBuf *b, const void *src, size_t n);
int  oct_buf_push_u8(OctByteBuf *b, uint8_t v);
int  oct_buf_printf(OctByteBuf *b, const char *fmt, ...);
int  oct_buf_to_cstr(const OctByteBuf *b, char **out_str);
int  oct_read_entire_file(const char *path, OctByteBuf *out);

/* ---------------------------------------------------------------------------
 * Glyph Rendering Modes & Unicode LUTs
 *   - OCT_GLYPH_OCTANT    : Unicode 16.0 Octants (2x4 sub-pixels, default)
 *   - OCT_GLYPH_BRAILLE   : Unicode Braille Patterns (2x4 sub-pixels)
 *   - OCT_GLYPH_SEXTANT   : Unicode 13.0 Sextants + Smooth Mosaics / Eighths (2x3)
 *   - OCT_GLYPH_QUADRANT  : Unicode Block Elements Quadrants + Eighths (2x2)
 *   - OCT_GLYPH_HALFBLOCK : Unicode Half Blocks (1x2 sub-pixels)
 * --------------------------------------------------------------------------- */

typedef enum {
    OCT_GLYPH_OCTANT    = 0,
    OCT_GLYPH_BRAILLE   = 1,
    OCT_GLYPH_SEXTANT   = 2,
    OCT_GLYPH_QUADRANT  = 3,
    OCT_GLYPH_HALFBLOCK = 4,
    OCT_GLYPH_COUNT     = 5
} OctGlyphMode;

void         oct_build_octant_lut(uint32_t table[256]);
uint32_t     oct_octant_codepoint(uint8_t mask);
void         oct_glyph_subdims(OctGlyphMode mode, size_t *out_sub_w, size_t *out_sub_h);
uint8_t      oct_glyph_full_mask(OctGlyphMode mode);
void         oct_build_glyph_lut(OctGlyphMode mode, uint32_t table[256]);
uint32_t     oct_glyph_codepoint(OctGlyphMode mode, uint8_t mask);
const char  *oct_glyph_mode_name(OctGlyphMode mode);
const char  *oct_glyph_mode_short(OctGlyphMode mode);
int          oct_parse_glyph_mode(const char *s, OctGlyphMode *out_mode);
OctGlyphMode oct_resolve_glyph_mode_env(void);

/* ---------------------------------------------------------------------------
 * UTF-8 & String Utilities
 * --------------------------------------------------------------------------- */

int    oct_utf8_encode(uint32_t cp, char out[5]);
int    oct_utf8_decode_next(const char *s, size_t len, size_t *io_pos, uint32_t *out_cp);
size_t oct_utf8_prev(const char *s, size_t off);
size_t oct_utf8_next(const char *s, size_t len, size_t off);
size_t oct_utf8_codepoint_col(const char *s, size_t byte_off);
size_t oct_cluster_len(const char *s, size_t avail);
int    oct_str_eq_ci(const char *a, const char *b);
int    oct_str_contains_ci(const char *hay, const char *needle);

/* ---------------------------------------------------------------------------
 * Color Parsing, Detection & Palette Quantization
 * --------------------------------------------------------------------------- */

OctColorMode oct_detect_color_mode(void);
OctColorMode oct_parse_color_mode(const char *s);
int          oct_parse_rgb(const char *s, uint8_t out_rgb[3]);
uint8_t      oct_rgb_to_256(const uint8_t rgb[3]);
uint8_t      oct_rgb_to_16(const uint8_t rgb[3]);
int          oct_fg_16_sgr(uint8_t idx16);
int          oct_bg_16_sgr(uint8_t idx16);
void         oct_palette_rgb(OctColorMode mode, int idx, uint8_t out[3]);
int          oct_luma(const uint8_t c[3]);
void         oct_pair_guard(OctColorMode mode, const uint8_t fg[3], const uint8_t bg[3],
                            uint8_t *f, uint8_t *b);

/* ---------------------------------------------------------------------------
 * Unified Terminal Cell Grid (Compositor Surface for Terminal Browser / UI)
 *
 * Allows mixing:
 *   - Native terminal-font text (page text, links, headings, forms)
 *   - Unicode 16 Octant images (<img>, <video>, CSS backgrounds)
 *   - Embedded Octant canvases & widgets
 * in a single viewport with SGR state deduplication.
 * --------------------------------------------------------------------------- */

enum {
    OCT_CELL_HAS_FG    = 1u << 0,
    OCT_CELL_HAS_BG    = 1u << 1,
    OCT_CELL_BOLD      = 1u << 2,
    OCT_CELL_ITALIC    = 1u << 3,
    OCT_CELL_UNDERLINE = 1u << 4,
    OCT_CELL_STRIKE    = 1u << 5,
    OCT_CELL_INVERSE   = 1u << 6,
    OCT_CELL_WIDE_CONT = 1u << 7  /* trailing cell of a double-width glyph */
};

#define OCT_CELL_MAX_COMB 4

typedef struct {
    uint32_t cp;                        /* Base Unicode codepoint (space = 0x20, octant, or native char) */
    uint32_t comb[OCT_CELL_MAX_COMB];   /* Trailing zero-width chars (ZWNJ U+200C, ZWJ U+200D, marks) */
    uint8_t  comb_len;                  /* Number of trailing zero-width codepoints (0..OCT_CELL_MAX_COMB) */
    uint8_t  fg[3];                     /* 24-bit foreground RGB */
    uint8_t  bg[3];                     /* 24-bit background RGB */
    uint8_t  flags;                     /* OCT_CELL_* bitmask */
} OctCell;

typedef struct {
    size_t   cols;
    size_t   rows;
    OctCell *cells;
} OctCellGrid;

int  oct_grid_init(OctCellGrid *g, size_t cols, size_t rows);
void oct_grid_free(OctCellGrid *g);
void oct_grid_clear(OctCellGrid *g, uint32_t fill_cp, const uint8_t fg[3], const uint8_t bg[3]);
void oct_grid_fill_rect(OctCellGrid *g, int x, int y, int w, int h,
                        uint32_t fill_cp, const uint8_t fg[3], const uint8_t bg[3], uint8_t extra_flags);
void oct_grid_put_cell(OctCellGrid *g, size_t col, size_t row, const OctCell *cell);
void oct_grid_blit(OctCellGrid *dst, int dst_col, int dst_row, const OctCellGrid *src);

/* Draws UTF-8 text directly using the terminal's native font into cell grid cells.
 * Clips safely to [col, col + max_cols) on the given row. Returns columns written. */
int  oct_grid_draw_native_text(
    OctCellGrid *g,
    int col,
    int row,
    int max_cols,
    const char *utf8_text,
    const uint8_t fg[3],
    const uint8_t bg[3],
    uint8_t style_flags
);

/* Renders the entire cell grid into ANSI escape sequences + UTF-8.
 * If synchronized_update is true, wraps output with DEC ?2026h / ?2026l + cursor home. */
int  oct_grid_render_ansi(
    const OctCellGrid *g,
    OctColorMode mode,
    bool synchronized_update,
    bool trailing_newline,
    OctByteBuf *out
);

int  oct_grid_render_ansi_diff(
    const OctCellGrid *cur,
    OctCellGrid *prev,
    OctColorMode mode,
    bool synchronized_update,
    OctByteBuf *out
);

#ifdef __cplusplus
}
#endif

#endif /* OCTANT_COMMON_H */
