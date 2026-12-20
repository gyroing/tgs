#ifndef OCTANT_TEXT_H
#define OCTANT_TEXT_H

#include "octant_common.h"

#ifndef OCTANT_NO_TTF
  #include <ft2build.h>
  #include FT_FREETYPE_H
  #include <hb.h>
  #include <hb-ft.h>
  #include <fribidi.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef OCTANT_DEFAULT_FONT_SIZE
#define OCTANT_DEFAULT_FONT_SIZE 12
#endif

#ifndef OCTANT_MIN_FONT_SIZE
#define OCTANT_MIN_FONT_SIZE 6
#endif

typedef enum {
    OCT_WRAP_NONE = 0,
    OCT_WRAP_COLS = 1,
    OCT_WRAP_PX   = 2
} OctWrapMode;

typedef enum {
    OCT_ALIGN_LEFT   = 0,
    OCT_ALIGN_RIGHT  = 1,
    OCT_ALIGN_CENTER = 2
} OctAlign;

typedef enum {
    OCT_DIR_AUTO = 0,
    OCT_DIR_RTL  = 1,
    OCT_DIR_LTR  = 2
} OctTextDir;

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} OctLineList;

void oct_line_list_free(OctLineList *list);
int  oct_line_list_push(OctLineList *list, const char *s);

/* ---------------------------------------------------------------------------
 * Layer A: Native Terminal Font Text Engine (Zero external dependencies)
 * Used by tgs (Text Graphic Soie) for all page text rendered with the terminal's own font.
 * --------------------------------------------------------------------------- */

bool       oct_cp_is_arabic_script(uint32_t cp);
bool       oct_text_has_arabic_script(const char *text);
OctTextDir oct_text_detect_dir(const char *text, size_t len, OctTextDir mode);

/* Pure-C99 Persian/Arabic contextual shaping (Presentation Forms-B + Lam-Alef ligatures) */
int oct_text_reshape_arabic_utf8(
    const char *src_utf8,
    bool delete_harakat,
    bool support_ligatures,
    OctByteBuf *out_utf8
);

/* Pure-C99 visual RTL reversal helper for terminals without native BiDi */
int oct_text_visual_rtl_utf8(const char *src_utf8, OctByteBuf *out_utf8);

/* Measures terminal cell column width of a UTF-8 string */
size_t oct_text_measure_cells(const char *utf8_text, size_t len);

/* Word-wraps UTF-8 text to fit max_cols terminal columns */
int oct_text_wrap_cells(const char *utf8_text, size_t max_cols, OctLineList *out_lines);

/* Draws wrapped, aligned native-font text directly onto an OctCellGrid rectangle.
 * If shape_for_dumb_term is true, applies Arabic reshaping + RTL visual reorder.
 * Returns number of rows consumed. */
int oct_text_draw_native_box(
    OctCellGrid *grid,
    int col, int row,
    int box_cols, int box_rows,
    const char *utf8_text,
    OctAlign align,
    OctTextDir dir_mode,
    bool wrap,
    bool shape_for_dumb_term,
    const uint8_t fg[3],
    const uint8_t bg[3],
    uint8_t style_flags
);

/* ---------------------------------------------------------------------------
 * Layer B: Octant Canvas & Proportional TTF Engine (octant_text_engine.c)
 * --------------------------------------------------------------------------- */

typedef struct {
    size_t       cols;
    size_t       rows;
    size_t       px_w;
    size_t       px_h;
    OctGlyphMode glyph_mode;
    size_t       sub_w;
    size_t       sub_h;
    uint8_t     *bits;
    uint8_t     *bg_rgb;
    uint8_t     *fg_rgb;
    uint32_t     octant_lut[256];
} OctantCanvas;

int  oct_canvas_init(OctantCanvas *c, size_t cols, size_t rows);
int  oct_canvas_init_mode(OctantCanvas *c, size_t cols, size_t rows, OctGlyphMode mode);
void oct_canvas_free(OctantCanvas *c);
void oct_canvas_clear(OctantCanvas *c, const uint8_t fg[3], const uint8_t bg[3]);
void oct_canvas_set_pixel(OctantCanvas *c, int x, int y, const uint8_t fg_rgb[3]);
void oct_canvas_set_cell_bg(OctantCanvas *c, size_t col, size_t row, const uint8_t bg_rgb[3]);
int  oct_canvas_render_ansi(const OctantCanvas *canvas, OctColorMode mode,
                            bool emit_color, OctByteBuf *out_ansi);
void oct_canvas_blit_to_grid(const OctantCanvas *canvas, OctCellGrid *dst_grid,
                             int dst_col, int dst_row);

#ifndef OCTANT_NO_TTF

typedef struct {
    char                *path;
    uint8_t             *font_bytes;
    size_t               font_bytes_len;
    FT_Library           ft_lib;
    FT_Face              ft_face;
    hb_blob_t           *hb_blob;
    hb_face_t           *hb_face;
    hb_font_t           *hb_font;
    int                  current_size;
    bool                 initialized;
    OctTextDir           text_dir;
    char                *cache_text;
    int                  cache_size;
    OctTextDir           cache_dir;
    hb_glyph_info_t     *cache_infos;
    hb_glyph_position_t *cache_pos;
    unsigned int         cache_cnt;
} OctTTFFont;

void oct_ttf_font_init(OctTTFFont *font);
void oct_ttf_font_free(OctTTFFont *font);
int  oct_load_font(const char *path, int size_opt, OctTTFFont *out_font);
int  oct_load_font_index(const char *path, long face_index, int size_opt, OctTTFFont *out_font);
int  oct_load_font_memory(const uint8_t *data, size_t len, long face_index, int size_opt, OctTTFFont *out_font);
int  oct_load_ui_font(const char *font_path, int size_opt, OctTTFFont *out_font);
void oct_font_set_size(OctTTFFont *font, int size);

int  oct_font_shape(
    OctTTFFont *font,
    const char *text,
    hb_glyph_info_t **out_infos,
    unsigned int *out_info_count,
    hb_glyph_position_t **out_positions,
    unsigned int *out_pos_count
);

int  oct_get_text_width(OctTTFFont *font, const char *text, int font_size,
                        bool bold, bool italic, bool underline, bool strikethrough);
int  oct_get_text_height(OctTTFFont *font, const char *text, int font_size,
                         bool bold, bool italic, bool underline, bool strikethrough);

int  oct_wrap_text_proportional(
    OctTTFFont *font,
    const char *text,
    int font_size,
    OctTextDir dir_mode,
    bool enable_wrap,
    int max_width_px,
    OctLineList *out_lines
);

double oct_draw_single_line_on_octant(
    OctantCanvas *canvas,
    OctTTFFont *font,
    const char *text,
    double start_x,
    double start_y,
    int font_size,
    bool bold, bool italic, bool underline, bool strikethrough,
    const uint8_t fg_color[3],
    const uint8_t bg_color[3]
);

double oct_draw_text_styled_on_octant(
    OctantCanvas *canvas,
    OctTTFFont *font,
    const char *text,
    double start_x,
    double start_y,
    int font_size,
    OctWrapMode wrap_mode,
    int max_width_px,
    OctAlign align,
    OctTextDir dir_mode,
    bool bold, bool italic, bool underline, bool strikethrough,
    const uint8_t fg_color[3],
    const uint8_t bg_color[3]
);

int oct_bidi_reorder_utf8(const char *src_utf8, OctTextDir dir_mode, OctByteBuf *out_utf8);

#endif /* !OCTANT_NO_TTF */

#ifdef __cplusplus
}
#endif

#endif /* OCTANT_TEXT_H */
