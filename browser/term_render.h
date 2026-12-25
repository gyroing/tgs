/*
 * term_render.h — Hybrid Terminal Renderer for Soie built on liboctant.
 *
 * Two unified modes:
 *   - TERM_TEXT_OCTANT (Engine Raster / External TTF Override):
 *       By default, Soie rasterizes anti-aliased text directly onto the full
 *       RGBA viewport buffer and liboctant converts it using the active glyph
 *       mode (Octant, Braille, Rich Sextant, Rich Quadrant, Half-Block).
 *       When an external --font override is loaded (has_override_ttf), text
 *       continues to route through the separate liboctant_text TTF engine
 *       (FreeType+HarfBuzz+FriBidi) onto the sub-pixel canvas.
 *   - TERM_TEXT_NATIVE:
 *       Uses the terminal's native font with soie_fonts_cell_min() layout
 *       alignment (zero text clipping under any zoom), RTL/LTR & CSS alignment,
 *       true CSS background sampling, and pure-C99 Persian/Arabic shaping.
 *
 * Default CSS cell dimensions: 4x8 (1 octant subpixel = 2x2 CSS px).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_TERM_RENDER_H
#define SOIE_TERM_RENDER_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <soie/soie.h>
#include "octant_common.h"
#include "octant_img.h"
#include "octant_text.h"

typedef enum {
	TERM_TEXT_OCTANT = 0, /* Merged Octant-TTF using Soie's resolved fonts */
	TERM_TEXT_NATIVE = 1  /* Terminal native font with cell-aligned layout */
} TermTextMode;

typedef struct {
	char *utf8;
	size_t len;
	float x, y;
	float w;
	float ascent, descent;
	float em;
	float clip[4];
	uint8_t rgba[4];
	unsigned int flags;
	/* Resolved font reference from Soie (valid for the duration of this paint) */
	char *font_path;
	const unsigned char *font_data;
	size_t font_data_len;
	long font_index;
	uint32_t occ_stamp;
} TermTextSpan;

#define TERM_SPAN_BANDS 128
#define TERM_SPAN_BAND_PX 16

typedef struct {
	uint32_t span_idx;
	int32_t next;
} TermSpanBandNode;

typedef struct {
	TermTextSpan *items;
	size_t count;
	size_t cap;
	int32_t band_head[TERM_SPAN_BANDS];
	TermSpanBandNode *band_nodes;
	size_t band_count;
	size_t band_cap;
	uint32_t occ_stamp;
	bool has_caret;
} TermSpanList;

#ifndef OCTANT_NO_TTF
#define TERM_FONT_CACHE_MAX 32
typedef struct {
	char *path;
	const unsigned char *data_ptr;
	size_t data_len;
	long index;
	OctTTFFont font;
	bool valid;
} TermFontCacheEntry;
#endif

typedef struct {
	TermTextMode text_mode;
	OctGlyphMode glyph_mode; /* OCT_GLYPH_OCTANT (default), BRAILLE, SEXTANT, QUADRANT, HALFBLOCK */
	OctImgSpec img_spec;
	int cell_px_w;          /* CSS px per terminal column (default 4) */
	int cell_px_h;          /* CSS px per terminal row (default 8) */
	int font_size;          /* Explicit Octant-TTF px override (0 = follow CSS em) */
	float font_scale;
	float page_zoom;       /* Multiplier on Octant-TTF font size (default 1.0f) */
	bool shape_dumb_term;   /* pure-C99 Arabic/Persian shaping in native mode */
	bool has_override_ttf;  /* true if user explicitly passed --font */
	char override_font_path[1024];
	int active_ttf_faces;   /* number of Soie TTF faces cached in OCT-TTF mode */
#ifndef OCTANT_NO_TTF
	OctTTFFont override_font;
	TermFontCacheEntry font_cache[TERM_FONT_CACHE_MAX];
	size_t font_cache_count;
	OctantCanvas txt_canvas;
	OctantCanvas span_tmp_canvas;
#endif
	uint8_t *rgba_buf;
	size_t rgba_cap;
	int buf_w;
	int buf_h;
	TermSpanList spans;
	uint8_t *used_buf;
	size_t used_cap;
	/* Active selection rects & keyboard-focus rect (viewport CSS px) */
	float sel_rects[128][4];
	int sel_count;
	bool has_focus_rect;
	float focus_rect[4];
} TermRenderer;

void term_renderer_init(TermRenderer *tr);
void term_renderer_free(TermRenderer *tr);

/* Optional manual font override (--font); not required for OCT-TTF mode. */
int  term_renderer_load_font(TermRenderer *tr, const char *font_path);
void term_renderer_set_font_size(TermRenderer *tr, int size_px);
void term_renderer_sync_soie_metrics(const TermRenderer *tr);
void term_renderer_set_selection(TermRenderer *tr, const float (*rects)[4], int count);
void term_renderer_set_focus_rect(TermRenderer *tr, bool active, const float rect[4]);

const char *term_text_mode_name(const TermRenderer *tr);
TermTextMode term_renderer_toggle_text_mode(TermRenderer *tr);
void term_renderer_set_glyph_mode(TermRenderer *tr, OctGlyphMode mode);
OctGlyphMode term_renderer_cycle_glyph_mode(TermRenderer *tr);

int  term_renderer_prepare(TermRenderer *tr, size_t cols, size_t rows,
                           int *out_px_w, int *out_px_h);
void term_renderer_begin_paint(TermRenderer *tr);
int  term_renderer_composite(
	TermRenderer *tr,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows
);
int  term_renderer_composite_rect(
	TermRenderer *tr,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows,
	int px_x, int px_y, int px_w, int px_h
);

int  term_renderer_paint_doc(
	TermRenderer *tr,
	soie_node *doc,
	int scroll_x,
	int scroll_y,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows
);

#endif /* SOIE_TERM_RENDER_H */
