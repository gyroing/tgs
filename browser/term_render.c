#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "term_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *tr_strdup(const char *s) {
	if (!s) return NULL;
	size_t n = strlen(s);
	char *p = (char *)malloc(n + 1);
	if (p) memcpy(p, s, n + 1);
	return p;
}

static int span_band_of(float y) {
	int b = (int)floorf(y / (float)TERM_SPAN_BAND_PX);
	if (b < 0) b = 0;
	if (b >= TERM_SPAN_BANDS) b = TERM_SPAN_BANDS - 1;
	return b;
}

static void span_band_add(TermSpanList *sl, int band, uint32_t span_idx) {
	if (sl->band_count == sl->band_cap) {
		size_t ncap = sl->band_cap ? sl->band_cap * 2 : 256;
		TermSpanBandNode *nb = (TermSpanBandNode *)realloc(
			sl->band_nodes, ncap * sizeof(*nb));
		if (!nb) return;
		sl->band_nodes = nb;
		sl->band_cap = ncap;
	}
	int32_t idx = (int32_t)sl->band_count++;
	sl->band_nodes[idx].span_idx = span_idx;
	sl->band_nodes[idx].next = sl->band_head[band];
	sl->band_head[band] = idx;
}

static void span_list_clear(TermSpanList *sl) {
	for (size_t i = 0; i < sl->count; i++) {
		free(sl->items[i].utf8);
		free(sl->items[i].font_path);
	}
	sl->count = 0;
	sl->band_count = 0;
	sl->occ_stamp = 0;
	sl->has_caret = false;
	for (int b = 0; b < TERM_SPAN_BANDS; b++)
		sl->band_head[b] = -1;
}

static void span_list_free(TermSpanList *sl) {
	span_list_clear(sl);
	free(sl->items);
	free(sl->band_nodes);
	sl->items = NULL;
	sl->band_nodes = NULL;
	sl->cap = 0;
	sl->band_cap = 0;
}

static void term_text_sink_cb(void *data, const struct soie_text_span *sp) {
	TermSpanList *sl = (TermSpanList *)data;
	if (!sl || !sp)
		return;
	if (sp->clip[2] <= sp->clip[0] || sp->clip[3] <= sp->clip[1])
		return;

	/* Opaque rect occlusion event (sp->utf8 == NULL): hide earlier spans
	 * that sit behind a later opaque box (e.g. position: fixed footer/header/modal). */
	if (!(sp->flags & SOIE_TEXT_CARET) && (!sp->utf8 || sp->len == 0)) {
		float ox0 = sp->clip[0], oy0 = sp->clip[1];
		float ox1 = sp->clip[2], oy1 = sp->clip[3];
		if ((ox1 - ox0) < 4.0f || (oy1 - oy0) < 4.0f || sl->count == 0)
			return;
		int b0 = span_band_of(oy0);
		int b1 = span_band_of(oy1);
		uint32_t stamp = ++sl->occ_stamp;
		if (stamp == 0) {
			for (size_t k = 0; k < sl->count; k++)
				sl->items[k].occ_stamp = 0;
			stamp = ++sl->occ_stamp;
		}
		for (int b = b0; b <= b1; b++) {
			for (int32_t ni = sl->band_head[b]; ni >= 0; ni = sl->band_nodes[ni].next) {
				TermTextSpan *t = &sl->items[sl->band_nodes[ni].span_idx];
				if (t->occ_stamp == stamp)
					continue;
				t->occ_stamp = stamp;
				if (!t->utf8 || (t->len == 0 && !(t->flags & SOIE_TEXT_CARET)))
					continue;
				float top_y = t->y - t->ascent;
				float bot_y = t->y + t->descent;
				float mid_y = t->y - t->ascent * 0.45f;
				if (bot_y <= oy0 || top_y >= oy1)
					continue;
				float sx0 = fmaxf(t->x, t->clip[0]);
				float sx1 = fminf(t->x + (t->w > 0.0f ? t->w : 1.0f), t->clip[2]);
				if (sx1 <= sx0)
					continue;
				if (ox0 <= sx0 + 2.0f && ox1 >= sx1 - 2.0f) {
					if (mid_y >= oy0 - 1.0f && mid_y <= oy1 + 1.0f) {
						free(t->utf8);
						t->utf8 = NULL;
						t->len = 0;
					} else if (oy0 > t->clip[1] && oy0 < t->clip[3]) {
						t->clip[3] = oy0;
					} else if (oy1 > t->clip[1] && oy1 < t->clip[3]) {
						t->clip[1] = oy1;
					}
				} else if (mid_y >= oy0 - 1.0f && mid_y <= oy1 + 1.0f) {
					if (ox0 <= sx0 + 2.0f && ox1 > sx0 && ox1 < sx1) {
						if (ox1 > t->clip[0])
							t->clip[0] = ox1;
					} else if (ox1 >= sx1 - 2.0f && ox0 > sx0 && ox0 < sx1) {
						if (ox0 < t->clip[2])
							t->clip[2] = ox0;
					}
					if (t->clip[2] <= t->clip[0] + 1.0f) {
						free(t->utf8);
						t->utf8 = NULL;
						t->len = 0;
					}
				}
			}
		}
		return;
	}

	if (sl->count == sl->cap) {
		size_t ncap = sl->cap ? sl->cap * 2 : 128;
		TermTextSpan *ni = (TermTextSpan *)realloc(sl->items, ncap * sizeof(*ni));
		if (!ni)
			return;
		sl->items = ni;
		sl->cap = ncap;
	}
	char *copy = (char *)malloc(sp->len + 1);
	if (!copy)
		return;
	if (sp->utf8 && sp->len > 0)
		memcpy(copy, sp->utf8, sp->len);
	copy[sp->len] = '\0';

	uint32_t sidx = (uint32_t)sl->count++;
	TermTextSpan *dst = &sl->items[sidx];
	memset(dst, 0, sizeof(*dst));
	dst->utf8 = copy;
	dst->len = sp->len;
	dst->x = sp->x;
	dst->y = sp->y;
	dst->w = sp->w;
	dst->ascent = sp->ascent;
	dst->descent = sp->descent;
	dst->em = sp->em;
	memcpy(dst->clip, sp->clip, sizeof(dst->clip));
	memcpy(dst->rgba, sp->rgba, 4);
	dst->flags = sp->flags;
	dst->font_path = sp->font_path ? tr_strdup(sp->font_path) : NULL;
	dst->font_data = sp->font_data;
	dst->font_data_len = sp->font_data_len;
	dst->font_index = sp->font_index;
	if (sp->flags & SOIE_TEXT_CARET) {
		sl->has_caret = true;
	} else {
		int b0 = span_band_of(sp->y - sp->ascent);
		int b1 = span_band_of(sp->y + sp->descent);
		for (int b = b0; b <= b1; b++)
			span_band_add(sl, b, sidx);
	}
}

void term_renderer_init(TermRenderer *tr) {
	if (!tr)
		return;
	memset(tr, 0, sizeof(*tr));
	tr->text_mode = TERM_TEXT_NATIVE;  /* Default startup: crisp Native terminal font */
	tr->glyph_mode = oct_resolve_glyph_mode_env(); /* Default: OCT_GLYPH_OCTANT; override via TGS_GLYPH */
	tr->img_spec = oct_img_resolve_auto_spec();
	tr->cell_px_w = 4;                 /* Base CSS cell unit: 4x8 */
	tr->cell_px_h = 8;
	tr->font_size = 0;                 /* 0 = follow CSS em proportionally in OCT-TTF */
	tr->font_scale = 1.0f;
	tr->shape_dumb_term = false;       /* Termux/modern terminals shape Arabic/BiDi natively! */
	tr->has_override_ttf = false;
	tr->active_ttf_faces = 0;
	for (int b = 0; b < TERM_SPAN_BANDS; b++)
		tr->spans.band_head[b] = -1;
}

void term_renderer_free(TermRenderer *tr) {
	if (!tr)
		return;
	soie_set_text_sink(NULL, NULL, 0);
	soie_fonts_cell_min(0, 0);
	soie_fonts_scale(1.0f, 0.0f, 0.0f, 0.0f);
	span_list_free(&tr->spans);
	free(tr->used_buf);
	tr->used_buf = NULL;
	tr->used_cap = 0;
	free(tr->rgba_buf);
	tr->rgba_buf = NULL;
	tr->rgba_cap = 0;
#ifndef OCTANT_NO_TTF
	oct_canvas_free(&tr->txt_canvas);
	oct_canvas_free(&tr->span_tmp_canvas);
	oct_ttf_font_free(&tr->override_font);
	for (size_t i = 0; i < tr->font_cache_count; i++) {
		free(tr->font_cache[i].path);
		if (tr->font_cache[i].valid)
			oct_ttf_font_free(&tr->font_cache[i].font);
	}
#endif
	memset(tr, 0, sizeof(*tr));
}

void term_renderer_set_font_size(TermRenderer *tr, int size_px) {
	if (!tr)
		return;
	if (size_px <= 0) {
		tr->font_size = 0;
		return;
	}
	if (size_px < OCTANT_MIN_FONT_SIZE) size_px = OCTANT_MIN_FONT_SIZE;
	if (size_px > 96) size_px = 96;
	tr->font_size = size_px;
}

int term_renderer_load_font(TermRenderer *tr, const char *font_path) {
	if (!tr || !font_path || !font_path[0])
		return -1;
#ifndef OCTANT_NO_TTF
	oct_ttf_font_free(&tr->override_font);
	int init_sz = tr->font_size > 0 ? tr->font_size : OCTANT_DEFAULT_FONT_SIZE;
	if (oct_load_ui_font(font_path, init_sz, &tr->override_font) == 0) {
		const char *resolved = (tr->override_font.path && tr->override_font.path[0])
			? tr->override_font.path : font_path;
		tr->has_override_ttf = true;
		snprintf(tr->override_font_path, sizeof(tr->override_font_path), "%s", resolved);
		tr->text_mode = TERM_TEXT_OCTANT;
		term_renderer_sync_soie_metrics(tr);
		return 0;
	}
	tr->has_override_ttf = false;
	return -1;
#else
	(void)font_path;
	tr->has_override_ttf = false;
	return -1;
#endif
}

void term_renderer_sync_soie_metrics(const TermRenderer *tr) {
	if (!tr)
		return;
	if (tr->text_mode == TERM_TEXT_NATIVE) {
		soie_fonts_cell_min((float)tr->cell_px_w, (float)tr->cell_px_h);
		soie_fonts_scale(1.0f, 0.0f, 0.0f, 0.0f);
		soie_fonts_override(NULL);
	} else if (tr->has_override_ttf) {
		/* Separate liboctant TTF override engine (--font) */
		float sy = (tr->cell_px_h > 0) ? (4.0f / (float)tr->cell_px_h) : 0.5f;
		float scale = (tr->font_scale > 0.1f) ? tr->font_scale : 1.0f;
		float min_em = (float)OCTANT_MIN_FONT_SIZE / sy;
		float pz = (tr->page_zoom > 0.05f) ? tr->page_zoom : 1.0f;
		float fixed_em = (tr->font_size > 0) ? ((float)tr->font_size * scale * pz / sy) : 0.0f;
		soie_fonts_cell_min(0, 0);
		soie_fonts_scale(scale, min_em, fixed_em, sy);
		soie_fonts_override(tr->override_font_path[0] ? tr->override_font_path : NULL);
	} else {
		/* Engine-native rasterized text: Soie draws anti-aliased glyphs into RGBA */
		float scale = (tr->font_scale > 0.1f) ? tr->font_scale : 1.0f;
		float pz = (tr->page_zoom > 0.05f) ? tr->page_zoom : 1.0f;
		float fixed_em = (tr->font_size > 0) ? ((float)tr->font_size * scale * pz) : 0.0f;
		soie_fonts_cell_min(0, 0);
		soie_fonts_scale(scale, 0.0f, fixed_em, 0.0f);
		soie_fonts_override(NULL);
	}
}


void term_renderer_set_selection(TermRenderer *tr, const float (*rects)[4], int count) {
	if (!tr) return;
	if (!rects || count <= 0) {
		tr->sel_count = 0;
		return;
	}
	if (count > 128) count = 128;
	memcpy(tr->sel_rects, rects, (size_t)count * sizeof(tr->sel_rects[0]));
	tr->sel_count = count;
}

void term_renderer_set_focus_rect(TermRenderer *tr, bool active, const float rect[4]) {
	if (!tr) return;
	if (!active || !rect) {
		tr->has_focus_rect = false;
		return;
	}
	memcpy(tr->focus_rect, rect, sizeof(tr->focus_rect));
	tr->has_focus_rect = true;
}

static bool cell_is_selected(const TermRenderer *tr, int col, int row) {
	if (!tr || tr->sel_count <= 0)
		return false;
	float px = ((float)col + 0.5f) * (float)tr->cell_px_w;
	float py = ((float)row + 0.5f) * (float)tr->cell_px_h;
	for (int i = 0; i < tr->sel_count; i++) {
		if (px >= tr->sel_rects[i][0] && px <= tr->sel_rects[i][2] &&
		    py >= tr->sel_rects[i][1] && py <= tr->sel_rects[i][3])
			return true;
	}
	return false;
}

static void draw_focus_dashed_outline_rgba(TermRenderer *tr, int rx0, int ry0, int rx1, int ry1) {
	if (!tr || !tr->has_focus_rect || !tr->rgba_buf || tr->buf_w <= 0 || tr->buf_h <= 0)
		return;
	int x0 = (int)floorf(tr->focus_rect[0]) - 2;
	int y0 = (int)floorf(tr->focus_rect[1]) - 2;
	int x1 = (int)ceilf(tr->focus_rect[2]) + 2;
	int y1 = (int)ceilf(tr->focus_rect[3]) + 2;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > tr->buf_w) x1 = tr->buf_w;
	if (y1 > tr->buf_h) y1 = tr->buf_h;
	if (x1 - x0 < 4 || y1 - y0 < 4)
		return;
	if (x1 <= rx0 || x0 >= rx1 || y1 <= ry0 || y0 >= ry1)
		return;

	static const uint8_t RING[4] = { 56, 189, 248, 255 }; /* Standard focus blue #38BDF8 */
	size_t stride = (size_t)tr->buf_w * 4u;

	for (int x = x0; x < x1; x++) {
		if (x < rx0 || x >= rx1 || (((x - x0) / 4) & 1)) continue;
		for (int t = 0; t < 2; t++) {
			int yt = y0 + t, yb = y1 - 1 - t;
			if (yt < y1 && yt >= ry0 && yt < ry1)
				memcpy(tr->rgba_buf + (size_t)yt * stride + (size_t)x * 4u, RING, 4);
			if (yb >= y0 && yb >= ry0 && yb < ry1)
				memcpy(tr->rgba_buf + (size_t)yb * stride + (size_t)x * 4u, RING, 4);
		}
	}
	for (int y = y0; y < y1; y++) {
		if (y < ry0 || y >= ry1 || (((y - y0) / 4) & 1)) continue;
		for (int t = 0; t < 2; t++) {
			int xl = x0 + t, xr = x1 - 1 - t;
			if (xl < x1 && xl >= rx0 && xl < rx1)
				memcpy(tr->rgba_buf + (size_t)y * stride + (size_t)xl * 4u, RING, 4);
			if (xr >= x0 && xr >= rx0 && xr < rx1)
				memcpy(tr->rgba_buf + (size_t)y * stride + (size_t)xr * 4u, RING, 4);
		}
	}
}

const char *term_text_mode_name(const TermRenderer *tr) {
	if (!tr)
		return "NATIVE";
	if (tr->text_mode == TERM_TEXT_NATIVE)
		return "NATIVE";
#ifndef OCTANT_NO_TTF
	return tr->has_override_ttf ? "OCT-TTF*" : "OCT-RAST";
#else
	return "OCT-RAST";
#endif
}

TermTextMode term_renderer_toggle_text_mode(TermRenderer *tr) {
	if (!tr)
		return TERM_TEXT_NATIVE;
	tr->text_mode = (tr->text_mode == TERM_TEXT_OCTANT)
		? TERM_TEXT_NATIVE : TERM_TEXT_OCTANT;
	term_renderer_sync_soie_metrics(tr);
	return tr->text_mode;
}

void term_renderer_set_glyph_mode(TermRenderer *tr, OctGlyphMode mode) {
	if (!tr) return;
	if ((int)mode < 0 || (int)mode >= (int)OCT_GLYPH_COUNT)
		mode = OCT_GLYPH_OCTANT;
	tr->glyph_mode = mode;
}

OctGlyphMode term_renderer_cycle_glyph_mode(TermRenderer *tr) {
	if (!tr) return OCT_GLYPH_OCTANT;
	tr->glyph_mode = (OctGlyphMode)(((int)tr->glyph_mode + 1) % (int)OCT_GLYPH_COUNT);
	return tr->glyph_mode;
}

int term_renderer_prepare(TermRenderer *tr, size_t cols, size_t rows,
                          int *out_px_w, int *out_px_h) {
	if (!tr || cols == 0 || rows == 0)
		return -1;
	int pw = (int)cols * tr->cell_px_w;
	int ph = (int)rows * tr->cell_px_h;
	if (pw < 8) pw = 8;
	if (ph < 8) ph = 8;
	size_t need = (size_t)pw * (size_t)ph * 4u;
	if (need > tr->rgba_cap) {
		uint8_t *nb = (uint8_t *)malloc(need);
		if (!nb)
			return -1;
		free(tr->rgba_buf);
		tr->rgba_buf = nb;
		tr->rgba_cap = need;
	}
	tr->buf_w = pw;
	tr->buf_h = ph;
	if (out_px_w) *out_px_w = pw;
	if (out_px_h) *out_px_h = ph;
	return 0;
}

void term_renderer_begin_paint(TermRenderer *tr) {
	if (!tr)
		return;
	span_list_clear(&tr->spans);
	term_renderer_sync_soie_metrics(tr);
	if (tr->text_mode == TERM_TEXT_OCTANT) {
#ifndef OCTANT_NO_TTF
		/* Default render mode: let Soie rasterize anti-aliased text directly onto RGBA.
		 * External --font override keeps the separate liboctant TTF text_sink path. */
		if (!tr->has_override_ttf) {
			soie_set_text_sink(NULL, NULL, 0);
			return;
		}
#else
		soie_set_text_sink(NULL, NULL, 0);
		return;
#endif
	}
	soie_set_text_sink(term_text_sink_cb, &tr->spans, 1);
}

static void sample_cell_bg_rgb(const TermRenderer *tr, int col, int row, uint8_t out_bg[3]) {
	int x0 = col * tr->cell_px_w;
	int y0 = row * tr->cell_px_h;
	int x1 = x0 + tr->cell_px_w;
	int y1 = y0 + tr->cell_px_h;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > tr->buf_w) x1 = tr->buf_w;
	if (y1 > tr->buf_h) y1 = tr->buf_h;
	if (x0 >= x1 || y0 >= y1 || !tr->rgba_buf) {
		out_bg[0] = out_bg[1] = out_bg[2] = 255;
		return;
	}
	uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
	int step_y = (y1 - y0) >= 4 ? 2 : 1;
	int step_x = (x1 - x0) >= 4 ? 2 : 1;
	for (int y = y0; y < y1; y += step_y) {
		const uint8_t *rowp = tr->rgba_buf + (size_t)y * (size_t)tr->buf_w * 4u;
		for (int x = x0; x < x1; x += step_x) {
			sr += rowp[(size_t)x * 4u + 0];
			sg += rowp[(size_t)x * 4u + 1];
			sb += rowp[(size_t)x * 4u + 2];
			cnt++;
		}
	}
	if (cnt == 0) {
		const uint8_t *p = tr->rgba_buf + ((size_t)y0 * (size_t)tr->buf_w + (size_t)x0) * 4u;
		out_bg[0] = p[0]; out_bg[1] = p[1]; out_bg[2] = p[2];
		return;
	}
	out_bg[0] = (uint8_t)(sr / cnt);
	out_bg[1] = (uint8_t)(sg / cnt);
	out_bg[2] = (uint8_t)(sb / cnt);
}

static void blend_fg_over_bg(const uint8_t rgba[4], const uint8_t bg[3], uint8_t out_fg[3]) {
	uint32_t a = rgba[3];
	uint32_t ia = 255u - a;
	out_fg[0] = (uint8_t)((rgba[0] * a + bg[0] * ia + 127u) / 255u);
	out_fg[1] = (uint8_t)((rgba[1] * a + bg[1] * ia + 127u) / 255u);
	out_fg[2] = (uint8_t)((rgba[2] * a + bg[2] * ia + 127u) / 255u);
}

static bool cp_is_bidi_ctrl(uint32_t cp) {
	return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu ||
	       (cp >= 0x202Au && cp <= 0x202Eu) ||
	       (cp >= 0x2066u && cp <= 0x2069u);
}

static bool cp_is_zero_width(uint32_t cp) {
	return (cp >= 0x0300u && cp <= 0x036Fu) ||
	       (cp >= 0x064Bu && cp <= 0x065Fu) ||
	       cp == 0x0670u || cp == 0x200Bu || cp == 0x200Cu ||
	       cp == 0x200Du || cp == 0xFEFFu || cp_is_bidi_ctrl(cp);
}

static bool cp_is_wide(uint32_t cp) {
	return (cp >= 0x1100u && cp <= 0x115Fu) ||
	       (cp >= 0x2E80u && cp <= 0xA4CFu) ||
	       (cp >= 0xAC00u && cp <= 0xD7A3u) ||
	       (cp >= 0xF900u && cp <= 0xFAFFu) ||
	       (cp >= 0xFF00u && cp <= 0xFF60u) ||
	       (cp >= 0x1F300u && cp <= 0x1FAFFu);
}

typedef struct {
	int r;
	int c0, c1;
	float x0, x1;
	bool is_rtl;
} PlacedSpan;

static void overlay_native_spans(
	TermRenderer *tr,
	OctCellGrid *grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows,
	int lim_c0, int lim_r0, int lim_c1, int lim_r1
) {
	float cw = (float)tr->cell_px_w;
	float ch = (float)tr->cell_px_h;
	size_t need_used = cols * rows;
	if (need_used > tr->used_cap) {
		uint8_t *nb = (uint8_t *)realloc(tr->used_buf, need_used);
		if (nb) {
			tr->used_buf = nb;
			tr->used_cap = need_used;
		}
	}
	uint8_t *used = (tr->used_buf && tr->used_cap >= need_used) ? tr->used_buf : NULL;
	if (used)
		memset(used, 0, need_used);
	PlacedSpan *placed = (tr->spans.has_caret && tr->spans.count) ?
		(PlacedSpan *)malloc(tr->spans.count * sizeof(*placed)) : NULL;
	size_t nplaced = 0;

	for (size_t i = 0; i < tr->spans.count; i++) {
		const TermTextSpan *sp = &tr->spans.items[i];
		if (!sp->utf8 || sp->len == 0 || (sp->flags & SOIE_TEXT_CARET))
			continue;

		float top_y = sp->y - sp->ascent;
		float mid_y = top_y + 0.5f * (sp->ascent + sp->descent);
		int r = (int)floorf(mid_y / ch);

		int css_c0 = (int)floorf(sp->clip[0] / cw);
		int css_c1 = (int)ceilf(sp->clip[2] / cw);
		int css_r0 = (int)floorf(sp->clip[1] / ch);
		int css_r1 = (int)ceilf(sp->clip[3] / ch);

		if (css_c0 < 0) css_c0 = 0;
		if (css_r0 < 0) css_r0 = 0;
		if (css_c1 > (int)cols) css_c1 = (int)cols;
		if (css_r1 > (int)rows) css_r1 = (int)rows;

		int dirty_c0 = css_c0 > lim_c0 ? css_c0 : lim_c0;
		int dirty_c1 = css_c1 < lim_c1 ? css_c1 : lim_c1;
		int dirty_r0 = css_r0 > lim_r0 ? css_r0 : lim_r0;
		int dirty_r1 = css_r1 < lim_r1 ? css_r1 : lim_r1;
		if (dirty_c0 < 0) dirty_c0 = 0;
		if (dirty_r0 < 0) dirty_r0 = 0;
		if (dirty_c1 > (int)cols) dirty_c1 = (int)cols;
		if (dirty_r1 > (int)rows) dirty_r1 = (int)rows;

		if (r < dirty_r0 || r >= dirty_r1)
		continue;
		if (css_c0 >= css_c1 || dirty_c0 >= dirty_c1)
		continue;
		if ((sp->w > 0.0f && sp->x + sp->w <= sp->clip[0] + 0.5f) ||
		    sp->x >= sp->clip[2] - 0.5f)
		continue;

		OctTextDir dir = oct_text_detect_dir(sp->utf8, sp->len,
		(sp->flags & SOIE_TEXT_RTL) ? OCT_DIR_RTL : OCT_DIR_AUTO);
		bool is_rtl = (dir == OCT_DIR_RTL) || ((sp->flags & SOIE_TEXT_RTL) != 0);

		OctByteBuf shaped = {0};
		OctByteBuf visual = {0};
		const char *draw_s = sp->utf8;
		if (tr->shape_dumb_term && (is_rtl || oct_text_has_arabic_script(sp->utf8))) {
		if (oct_text_reshape_arabic_utf8(sp->utf8, false, true, &shaped) == 0 && shaped.data) {
		if (is_rtl &&
		    oct_text_visual_rtl_utf8((const char *)shaped.data, &visual) == 0 && visual.data) {
		draw_s = (const char *)visual.data;
		} else {
		draw_s = (const char *)shaped.data;
		}
		}
		}

		size_t slen = strlen(draw_s);
		int text_cols = (int)oct_text_measure_cells(draw_s, slen);
		if (text_cols <= 0) {
		oct_buf_free(&shaped);
		oct_buf_free(&visual);
		continue;
		}

		int box_c0 = (int)floorf(sp->x / cw + 0.25f);
		int c_start = box_c0;
		if ((sp->flags & SOIE_TEXT_ALIGN_RIGHT) || (is_rtl && !(sp->flags & SOIE_TEXT_ALIGN_CENTER))) {
		int right_anchor = (int)floorf((sp->x + sp->w) / cw + 0.5f);
		if (right_anchor > css_c1) right_anchor = css_c1;
		c_start = right_anchor - text_cols;
		} else if (sp->flags & SOIE_TEXT_ALIGN_CENTER) {
		int span_cols = (int)floorf(sp->w / cw + 0.5f);
		if (span_cols > text_cols)
		c_start = box_c0 + (span_cols - text_cols) / 2;
		}

		if (c_start < css_c0) {
		float vis_w = (sp->x + sp->w) - sp->clip[0];
		bool mostly_vis = (sp->w > 0.0f && vis_w >= sp->w * 0.35f &&
		                   sp->x + sp->w <= sp->clip[2] + cw * 4.0f);
		bool fits_clip  = (text_cols <= css_c1 - css_c0 &&
		                   sp->w > 0.0f && vis_w >= sp->w * 0.35f);
		if (sp->x >= sp->clip[0] - cw * 1.5f || mostly_vis || fits_clip)
		c_start = css_c0;
		}
		if (c_start + text_cols > css_c1 && sp->x + sp->w <= sp->clip[2] + cw * 1.5f) {
		int shifted = css_c1 - text_cols;
		if (shifted >= css_c0)
		c_start = shifted;
		}

		if (used) {
		if (is_rtl || (sp->flags & SOIE_TEXT_ALIGN_RIGHT)) {
		while (c_start > css_c0) {
		int s0 = c_start < 0 ? 0 : c_start;
		int s1 = c_start + text_cols;
		if (s1 > (int)cols) s1 = (int)cols;
		bool hit = false;
		for (int cc = s0; cc < s1; cc++) {
		if (used[(size_t)r * cols + (size_t)cc]) { hit = true; break; }
		}
		if (!hit) break;
		c_start--;
		}
		} else {
		if (c_start < 0) c_start = 0;
		while (c_start < css_c1) {
		int s1 = c_start + text_cols;
		if (s1 > (int)cols) s1 = (int)cols;
		bool hit = false;
		for (int cc = c_start; cc < s1; cc++) {
		if (used[(size_t)r * cols + (size_t)cc]) { hit = true; break; }
		}
		if (!hit) break;
		c_start++;
		}
		}
		}

		int draw_limit = css_c1;
		uint8_t style_flags = 0;
		if (sp->flags & SOIE_TEXT_BOLD)      style_flags |= OCT_CELL_BOLD;
		if (sp->flags & SOIE_TEXT_ITALIC)    style_flags |= OCT_CELL_ITALIC;
		if (sp->flags & SOIE_TEXT_UNDERLINE) style_flags |= OCT_CELL_UNDERLINE;
		if (sp->flags & SOIE_TEXT_STRIKE)    style_flags |= OCT_CELL_STRIKE;

		int mid_c = c_start + text_cols / 2;
		if (mid_c < css_c0) mid_c = css_c0;
		if (mid_c >= css_c1) mid_c = css_c1 - 1;
		if (mid_c < 0) mid_c = 0;
		if (mid_c >= (int)cols) mid_c = (int)cols - 1;
		uint8_t span_bg[3], span_fg[3];
		sample_cell_bg_rgb(tr, mid_c, r, span_bg);
		blend_fg_over_bg(sp->rgba, span_bg, span_fg);

		size_t pos = 0;
		int cur_c = c_start;
		int last_gc = -1, last_gr = -1;

		while (pos < slen && cur_c <= draw_limit) {
		uint32_t cp = 0;
		if (oct_utf8_decode_next(draw_s, slen, &pos, &cp) <= 0)
		break;
		if (cp == '\n' || cp == '\r')
		break;
		if (cp == '\t')
		cp = ' ';
		if (cp_is_zero_width(cp)) {
		bool keep = (cp != 0xFEFFu && cp != 0x200Bu && !cp_is_bidi_ctrl(cp)) &&
		            (!tr->shape_dumb_term || (cp != 0x200Cu && cp != 0x200Du));
		if (keep && last_gc >= 0 && last_gr >= 0 &&
		    (size_t)last_gc < grid->cols && (size_t)last_gr < grid->rows) {
		OctCell *pc = &grid->cells[(size_t)last_gr * grid->cols + (size_t)last_gc];
		if (pc->comb_len < OCT_CELL_MAX_COMB)
		pc->comb[pc->comb_len++] = cp;
		}
		continue;
		}
		if (cur_c >= draw_limit)
		break;
		int w = cp_is_wide(cp) ? 2 : 1;

		if (cur_c >= css_c0 && cur_c + w <= draw_limit) {
		if (used) {
		used[(size_t)r * cols + (size_t)cur_c] = 1;
		if (w == 2 && cur_c + 1 < (int)cols)
		used[(size_t)r * cols + (size_t)(cur_c + 1)] = 1;
		}
		int gc = dst_col + cur_c;
		int gr = dst_row + r;
		last_gc = -1; last_gr = -1;
		if (cur_c >= dirty_c0 && cur_c + w <= dirty_c1 &&
		    gc >= 0 && (size_t)gc < grid->cols &&
		    gr >= 0 && (size_t)gr < grid->rows) {
					OctCell cell;
					memset(&cell, 0, sizeof(cell));
					cell.cp = cp;
					if (cell_is_selected(tr, cur_c, r)) {
						static const uint8_t SEL_FG[3] = {255, 255, 255};
						static const uint8_t SEL_BG[3] = {34, 98, 198};
						memcpy(cell.fg, SEL_FG, 3);
						memcpy(cell.bg, SEL_BG, 3);
					} else {
						memcpy(cell.fg, span_fg, 3);
						memcpy(cell.bg, span_bg, 3);
					}
					cell.flags = (uint8_t)(style_flags | OCT_CELL_HAS_FG | OCT_CELL_HAS_BG);
					oct_grid_put_cell(grid, (size_t)gc, (size_t)gr, &cell);
					last_gc = gc; last_gr = gr;
					if (used) used[(size_t)r * cols + (size_t)cur_c] = 1;
					if (w == 2 && (size_t)(gc + 1) < grid->cols) {
						OctCell cont = cell;
						cont.cp = 0;
						cont.flags |= OCT_CELL_WIDE_CONT;
						oct_grid_put_cell(grid, (size_t)(gc + 1), (size_t)gr, &cont);
						if (used && (size_t)(cur_c + 1) < cols)
							used[(size_t)r * cols + (size_t)(cur_c + 1)] = 1;
					}
				} else {
					last_gc = -1; last_gr = -1;
				}
			} else {
				last_gc = -1; last_gr = -1;
			}
			cur_c += w;
		}

		if (placed && cur_c > c_start) {
			placed[nplaced].r = r;
			placed[nplaced].c0 = c_start;
			placed[nplaced].c1 = cur_c;
			placed[nplaced].x0 = sp->x;
			placed[nplaced].x1 = sp->x + sp->w;
			placed[nplaced].is_rtl = is_rtl;
			nplaced++;
		}

		oct_buf_free(&shaped);
		oct_buf_free(&visual);
	}

	/* Pass 2: render crisp terminal carets (inverse block on char, vertical bar on empty cell) */
	for (size_t i = 0; tr->spans.has_caret && i < tr->spans.count; i++) {
		const TermTextSpan *sp = &tr->spans.items[i];
		if (!(sp->flags & SOIE_TEXT_CARET))
			continue;
		float top_y = sp->y - sp->ascent;
		float mid_y = top_y + 0.5f * (sp->ascent + sp->descent);
		int r = (int)floorf(mid_y / ch);
		bool is_rtl = (sp->flags & SOIE_TEXT_RTL) != 0;
		int css_c0 = (int)floorf(sp->clip[0] / cw);
		int css_c1 = (int)ceilf(sp->clip[2] / cw);
		if (css_c0 < 0) css_c0 = 0;
		if (css_c1 > (int)cols) css_c1 = (int)cols;

		int best = -1;
		float best_d = 1e30f;
		if (placed) {
			for (size_t j = 0; j < nplaced; j++) {
				if (placed[j].r != r) continue;
				float d = 0.0f;
				if (sp->x < placed[j].x0) d = placed[j].x0 - sp->x;
				else if (sp->x > placed[j].x1) d = sp->x - placed[j].x1;
				if (d <= cw * 1.5f && d < best_d) {
					best_d = d;
					best = (int)j;
				}
			}
		}

		int c;
		if (best >= 0) {
			const PlacedSpan *ps = &placed[best];
			int span_cols = ps->c1 - ps->c0;
			int pfx_cols = (sp->utf8 && sp->len > 0) ?
				(int)oct_text_measure_cells(sp->utf8, sp->len) : 0;
			if (is_rtl) {
				if (pfx_cols >= span_cols) {
					c = ps->c0 - 1;
					if (c < css_c0)
						c = tr->shape_dumb_term ? ps->c0 : (ps->c1 - 1);
				} else {
					c = tr->shape_dumb_term ?
						(ps->c1 - 1 - pfx_cols) : (ps->c0 + pfx_cols);
				}
			} else {
				c = ps->c0 + pfx_cols;
				if (css_c1 > 0 && c >= css_c1)
					c = css_c1 - 1;
			}
		} else {
			c = is_rtl ? (int)floorf((sp->x - 0.5f) / cw) :
				(int)floorf(sp->x / cw + 0.25f);
			if (css_c0 < css_c1) {
				if (c < css_c0) c = css_c0;
				if (c >= css_c1) c = css_c1 - 1;
			}
		}
		if (c < 0) c = 0;
		if (c >= (int)cols) c = (int)cols - 1;
		if (r < lim_r0 || r >= lim_r1 || c < lim_c0 || c >= lim_c1)
			continue;
		if (sp->x < sp->clip[0] - cw || sp->x > sp->clip[2] + cw)
			continue;
		int gc = dst_col + c;
		int gr = dst_row + r;
		if (gc < 0 || (size_t)gc >= grid->cols || gr < 0 || (size_t)gr >= grid->rows)
			continue;
		if (used && used[(size_t)r * cols + (size_t)c]) {
			grid->cells[(size_t)gr * grid->cols + (size_t)gc].flags |= OCT_CELL_INVERSE;
		} else {
			uint8_t bg[3], fg[3];
			sample_cell_bg_rgb(tr, c, r, bg);
			blend_fg_over_bg(sp->rgba, bg, fg);
			OctCell cell;
			memset(&cell, 0, sizeof(cell));
			cell.cp = 0x2502u; /* '│' crisp vertical caret */
			memcpy(cell.fg, fg, 3);
			memcpy(cell.bg, bg, 3);
			cell.flags = (uint8_t)(OCT_CELL_BOLD | OCT_CELL_HAS_FG | OCT_CELL_HAS_BG);
			oct_grid_put_cell(grid, (size_t)gc, (size_t)gr, &cell);
		}
	}

	free(placed);
}

#ifndef OCTANT_NO_TTF
static OctTTFFont *resolve_span_oct_font(TermRenderer *tr, const TermTextSpan *sp) {
	if (tr->has_override_ttf && tr->override_font.initialized)
		return &tr->override_font;

	bool has_mem = (sp->font_data != NULL && sp->font_data_len > 0);
	bool has_path = (sp->font_path != NULL && sp->font_path[0] != '\0');
	if (!has_mem && !has_path) {
		for (size_t i = 0; i < tr->font_cache_count; i++) {
			if (tr->font_cache[i].valid)
				return &tr->font_cache[i].font;
		}
		return NULL;
	}

	for (size_t i = 0; i < tr->font_cache_count; i++) {
		TermFontCacheEntry *e = &tr->font_cache[i];
		if (e->index != sp->font_index)
			continue;
		if (has_mem && e->data_ptr == sp->font_data && e->data_len == sp->font_data_len)
			return e->valid ? &e->font : NULL;
		if (!has_mem && has_path && e->path && strcmp(e->path, sp->font_path) == 0)
			return e->valid ? &e->font : NULL;
	}

	size_t slot = tr->font_cache_count;
	if (slot >= TERM_FONT_CACHE_MAX) {
		slot = 0;
		free(tr->font_cache[0].path);
		if (tr->font_cache[0].valid)
			oct_ttf_font_free(&tr->font_cache[0].font);
		memmove(&tr->font_cache[0], &tr->font_cache[1],
		        (TERM_FONT_CACHE_MAX - 1) * sizeof(TermFontCacheEntry));
		slot = TERM_FONT_CACHE_MAX - 1;
	} else {
		tr->font_cache_count++;
	}

	TermFontCacheEntry *e = &tr->font_cache[slot];
	memset(e, 0, sizeof(*e));
	e->index = sp->font_index;
	e->data_ptr = has_mem ? sp->font_data : NULL;
	e->data_len = has_mem ? sp->font_data_len : 0;
	e->path = (!has_mem && has_path) ? tr_strdup(sp->font_path) : NULL;

	int rc = -1;
	if (has_mem) {
		rc = oct_load_font_memory(sp->font_data, sp->font_data_len,
		                          sp->font_index, OCTANT_DEFAULT_FONT_SIZE, &e->font);
	} else if (has_path) {
		rc = oct_load_font_index(sp->font_path, sp->font_index,
		                         OCTANT_DEFAULT_FONT_SIZE, &e->font);
	}
	e->valid = (rc == 0);
	if (e->valid)
		tr->active_ttf_faces++;
	return e->valid ? &e->font : NULL;
}

static int compute_span_octant_px_size(const TermRenderer *tr, const TermTextSpan *sp, double sy) {
	(void)tr;
	double base_px = (double)(sp->em > 0.0f ? sp->em : 16.0f) * sy;
	int fsz = (int)floor(base_px + 0.5);
	if (fsz < OCTANT_MIN_FONT_SIZE) fsz = OCTANT_MIN_FONT_SIZE;
	if (fsz > 96) fsz = 96;
	return fsz;
}

static void overlay_octant_ttf_spans(
	TermRenderer *tr,
	OctCellGrid *grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows,
	int lim_c0, int lim_r0, int lim_c1, int lim_r1
) {
	if (tr->txt_canvas.cols != cols || tr->txt_canvas.rows != rows ||
	    tr->txt_canvas.glyph_mode != tr->glyph_mode) {
		oct_canvas_free(&tr->txt_canvas);
		if (oct_canvas_init_mode(&tr->txt_canvas, cols, rows, tr->glyph_mode) != 0) {
			overlay_native_spans(tr, grid, dst_col, dst_row, cols, rows, lim_c0, lim_r0, lim_c1, lim_r1);
			return;
		}
	}

	static const uint8_t ZERO_RGB[3] = {0, 0, 0};
	oct_canvas_clear(&tr->txt_canvas, ZERO_RGB, ZERO_RGB);

	if (tr->span_tmp_canvas.cols != cols || tr->span_tmp_canvas.rows != rows ||
	    tr->span_tmp_canvas.glyph_mode != tr->glyph_mode) {
		oct_canvas_free(&tr->span_tmp_canvas);
		(void)oct_canvas_init_mode(&tr->span_tmp_canvas, cols, rows, tr->glyph_mode);
	}
	OctantCanvas *span_tmp = &tr->span_tmp_canvas;
	bool has_span_tmp = (span_tmp->bits != NULL && span_tmp->cols == cols && span_tmp->rows == rows);

	double sx = (double)tr->txt_canvas.px_w / (double)tr->buf_w;
	double sy = (double)tr->txt_canvas.px_h / (double)tr->buf_h;
	bool any_drawn = false;
	bool any_in_rect = false;

	int lim_px0 = (int)floor((double)(lim_c0 * tr->cell_px_w) * sx);
	int lim_py0 = (int)floor((double)(lim_r0 * tr->cell_px_h) * sy);
	int lim_px1 = (int)ceil((double)(lim_c1 * tr->cell_px_w) * sx);
	int lim_py1 = (int)ceil((double)(lim_r1 * tr->cell_px_h) * sy);
	if (lim_px0 < 0) lim_px0 = 0;
	if (lim_py0 < 0) lim_py0 = 0;
	if (lim_px1 > (int)tr->txt_canvas.px_w) lim_px1 = (int)tr->txt_canvas.px_w;
	if (lim_py1 > (int)tr->txt_canvas.px_h) lim_py1 = (int)tr->txt_canvas.px_h;

	for (size_t i = 0; i < tr->spans.count; i++) {
	const TermTextSpan *sp = &tr->spans.items[i];
	if (!sp->utf8 || sp->len == 0 || (sp->flags & SOIE_TEXT_CARET))
	continue;

	int css_cx0 = (int)floor((double)sp->clip[0] * sx);
	int css_cy0 = (int)floor((double)sp->clip[1] * sy);
	int css_cx1 = (int)ceil((double)sp->clip[2] * sx);
	int css_cy1 = (int)ceil((double)sp->clip[3] * sy);
	if (css_cx0 < 0) css_cx0 = 0;
	if (css_cy0 < 0) css_cy0 = 0;
	if (css_cx1 > (int)tr->txt_canvas.px_w) css_cx1 = (int)tr->txt_canvas.px_w;
	if (css_cy1 > (int)tr->txt_canvas.px_h) css_cy1 = (int)tr->txt_canvas.px_h;
	if (css_cx0 >= css_cx1 || css_cy0 >= css_cy1)
	continue;
	if ((sp->w > 0.0f && sp->x + sp->w <= sp->clip[0] + 0.5f) ||
	    sp->x >= sp->clip[2] - 0.5f)
	continue;

	int cx0 = css_cx0 > lim_px0 ? css_cx0 : lim_px0;
	int cy0 = css_cy0 > lim_py0 ? css_cy0 : lim_py0;
	int cx1 = css_cx1 < lim_px1 ? css_cx1 : lim_px1;
	int cy1 = css_cy1 < lim_py1 ? css_cy1 : lim_py1;
	if (cx0 >= cx1 || cy0 >= cy1)
	continue;

	double sp_top = (double)(sp->y - sp->ascent) * sy;
	double sp_bot = (double)(sp->y + sp->descent) * sy;
	if (sp_bot < (double)cy0 - 6.0 || sp_top > (double)cy1 + 6.0)
	continue;

	any_in_rect = true;

	OctTTFFont *font = resolve_span_oct_font(tr, sp);
	if (!font || !font->initialized)
	continue;

	int fsz = compute_span_octant_px_size(tr, sp, sy);
	oct_font_set_size(font, fsz);

	OctTextDir dir = oct_text_detect_dir(sp->utf8, sp->len,
	(sp->flags & SOIE_TEXT_RTL) ? OCT_DIR_RTL : OCT_DIR_AUTO);
	font->text_dir = dir;

	bool bold   = (sp->flags & SOIE_TEXT_BOLD) != 0;
	bool italic = (sp->flags & SOIE_TEXT_ITALIC) != 0;
	bool uline  = (sp->flags & SOIE_TEXT_UNDERLINE) != 0;
	bool strike = (sp->flags & SOIE_TEXT_STRIKE) != 0;

	int asc = (font->ft_face && font->ft_face->size)
	? (int)(font->ft_face->size->metrics.ascender >> 6)
	: (fsz * 3 / 4);

	int tw = 0;
	double ox = (double)sp->x * sx;
	if ((sp->flags & SOIE_TEXT_ALIGN_RIGHT) || (dir == OCT_DIR_RTL && !(sp->flags & SOIE_TEXT_ALIGN_CENTER))) {
	tw = oct_get_text_width(font, sp->utf8, fsz, bold, italic, uline, strike);
	double right_px = (double)(sp->x + sp->w) * sx;
	if (right_px > (double)css_cx1 && sp->x + sp->w <= sp->clip[2] + 2.0f)
	right_px = (double)css_cx1;
	if (tw > 0)
	ox = right_px - (double)tw;
	} else if (sp->flags & SOIE_TEXT_ALIGN_CENTER) {
	tw = oct_get_text_width(font, sp->utf8, fsz, bold, italic, uline, strike);
	double span_px = (double)sp->w * sx;
	if (tw > 0 && span_px > (double)tw)
	ox = (double)sp->x * sx + 0.5 * (span_px - (double)tw);
	}
	if (ox < (double)css_cx0 && sp->x >= sp->clip[0] - 2.0f)
	ox = (double)css_cx0;

	double est_w = (tw > 0) ? (double)tw
	             : (sp->w > 0.0f ? (double)sp->w * sx * 1.35 : (double)sp->len * (double)fsz);
	if (ox + est_w + (double)fsz < (double)cx0 || ox - (double)fsz > (double)cx1)
	continue;

	double oy = (double)sp->y * sy - (double)asc;

	float mid_x = fmaxf(sp->clip[0], fminf(sp->clip[2] - 1.0f, sp->x + sp->w * 0.5f));
	float mid_y = sp->y - sp->ascent * 0.45f;
	uint8_t bg_sample[3], fg_blend[3];
	int sc = (int)floorf(mid_x / (float)tr->cell_px_w);
	int sr = (int)floorf(mid_y / (float)tr->cell_px_h);
	sample_cell_bg_rgb(tr, sc, sr, bg_sample);
	blend_fg_over_bg(sp->rgba, bg_sample, fg_blend);

	if (has_span_tmp) {
	int by0 = (int)floor(oy) - 2;
	int by1 = (int)ceil(oy + (double)fsz * 1.45) + 8;
	if (by0 < 0) by0 = 0;
	if (by1 > (int)span_tmp->px_h) by1 = (int)span_tmp->px_h;

	int bx0 = (int)floor(ox) - fsz;
	int bx1 = (int)ceil(ox + est_w) + fsz;
	if (bx0 < 0) bx0 = 0;
	if (bx1 > (int)span_tmp->px_w) bx1 = (int)span_tmp->px_w;

	if (by1 > by0 && bx1 > bx0) {
	size_t span_bw = (size_t)(bx1 - bx0);
	for (int py = by0; py < by1; py++) {
	memset(span_tmp->bits + (size_t)py * span_tmp->px_w + (size_t)bx0,
	       0, span_bw);
	}
	}
	oct_draw_single_line_on_octant(
	span_tmp, font, sp->utf8, ox, oy, fsz,
	bold, italic, uline, strike, fg_blend, NULL
	);
	int scx0 = cx0 > bx0 ? cx0 : bx0;
	int scx1 = cx1 < bx1 ? cx1 : bx1;
	int py0 = by0 > cy0 ? by0 : cy0;
	int py1 = by1 < cy1 ? by1 : cy1;
	for (int py = py0; py < py1; py++) {
	size_t row_off = (size_t)py * span_tmp->px_w;
	for (int px = scx0; px < scx1; px++) {
	if (span_tmp->bits[row_off + (size_t)px]) {
	oct_canvas_set_pixel(&tr->txt_canvas, px, py, fg_blend);
	}
	}
	}
	} else {
	oct_draw_single_line_on_octant(
	&tr->txt_canvas, font, sp->utf8, ox, oy, fsz,
	bold, italic, uline, strike, fg_blend, NULL
	);
	}
	any_drawn = true;
	}

	if (any_in_rect && !any_drawn && tr->spans.count > 0) {
	overlay_native_spans(tr, grid, dst_col, dst_row, cols, rows, lim_c0, lim_r0, lim_c1, lim_r1);
	return;
	}

	size_t sw = tr->txt_canvas.sub_w ? tr->txt_canvas.sub_w : 2u;
	size_t sh = tr->txt_canvas.sub_h ? tr->txt_canvas.sub_h : 4u;
	uint8_t full_mask = oct_glyph_full_mask(tr->glyph_mode);
	if (lim_r0 < 0) lim_r0 = 0;
	if (lim_c0 < 0) lim_c0 = 0;
	for (size_t r = (size_t)lim_r0; r < (size_t)lim_r1 && r < rows; r++) {
		int gr = dst_row + (int)r;
		if (gr < 0 || (size_t)gr >= grid->rows)
			continue;
		for (size_t c = (size_t)lim_c0; c < (size_t)lim_c1 && c < cols; c++) {
			int gc = dst_col + (int)c;
			if (gc < 0 || (size_t)gc >= grid->cols)
				continue;

			uint8_t mask = 0;
			size_t x0 = c * sw, y0 = r * sh;
			for (size_t dy = 0; dy < sh; dy++) {
				for (size_t dx = 0; dx < sw; dx++) {
					if (tr->txt_canvas.bits[(y0 + dy) * tr->txt_canvas.px_w +
					                        x0 + dx] != 0) {
						mask |= (uint8_t)(1u << (dy * sw + dx));
					}
				}
			}
			if (mask == 0)
				continue;

			size_t idx = r * cols + c;
			uint8_t bg[3];
			sample_cell_bg_rgb(tr, (int)c, (int)r, bg);

			OctCell cell;
			memset(&cell, 0, sizeof(cell));
			cell.cp = tr->txt_canvas.octant_lut[mask];
			if (cell_is_selected(tr, (int)c, (int)r)) {
				static const uint8_t SEL_FG[3] = {255, 255, 255};
				static const uint8_t SEL_BG[3] = {34, 98, 198};
				memcpy(cell.fg, SEL_FG, 3);
				memcpy(cell.bg, SEL_BG, 3);
				cell.flags = OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
			} else {
				memcpy(cell.fg, &tr->txt_canvas.fg_rgb[idx * 3], 3);
				memcpy(cell.bg, bg, 3);
				cell.flags = OCT_CELL_HAS_FG;
				if (mask != full_mask || tr->glyph_mode == OCT_GLYPH_BRAILLE)
					cell.flags |= OCT_CELL_HAS_BG;
			}
			oct_grid_put_cell(grid, (size_t)gc, (size_t)gr, &cell);
		}
	}
}
#endif

static void overlay_selection_tint(
	const TermRenderer *tr,
	OctCellGrid *grid,
	int dst_col,
	int dst_row,
	int c0, int r0, int c1, int r1
) {
	if (!tr || tr->sel_count <= 0 || !grid || !grid->cells)
		return;
	static const uint8_t SEL_BG[3] = {34, 98, 198};
	for (int r = r0; r < r1; r++) {
		int gr = dst_row + r;
		if (gr < 0 || (size_t)gr >= grid->rows)
			continue;
		for (int c = c0; c < c1; c++) {
			int gc = dst_col + c;
			if (gc < 0 || (size_t)gc >= grid->cols)
				continue;
			if (!cell_is_selected(tr, c, r))
				continue;
			OctCell *cell = &grid->cells[(size_t)gr * grid->cols + (size_t)gc];
			if (cell->cp == 0x0020u || !(cell->flags & OCT_CELL_HAS_FG)) {
				memcpy(cell->bg, SEL_BG, 3);
				cell->flags |= OCT_CELL_HAS_BG;
			} else {
				if (cell->flags & OCT_CELL_HAS_BG) {
					for (int k = 0; k < 3; k++)
						cell->bg[k] = (uint8_t)(((uint32_t)cell->bg[k] * 110u + (uint32_t)SEL_BG[k] * 145u) / 255u);
				} else {
					memcpy(cell->bg, SEL_BG, 3);
					cell->flags |= OCT_CELL_HAS_BG;
				}
				for (int k = 0; k < 3; k++)
					cell->fg[k] = (uint8_t)(((uint32_t)cell->fg[k] * 140u + (uint32_t)SEL_BG[k] * 115u) / 255u);
			}
		}
	}
}

int term_renderer_composite_rect(
	TermRenderer *tr,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows,
	int px_x, int px_y, int px_w, int px_h
) {
	if (!tr || !dst_grid || !dst_grid->cells || !tr->rgba_buf)
		return -1;

	soie_set_text_sink(NULL, NULL, 0);

	int c0 = (px_x > 0) ? (px_x / tr->cell_px_w) : 0;
	int r0 = (px_y > 0) ? (px_y / tr->cell_px_h) : 0;
	int c1 = (px_x + px_w + tr->cell_px_w - 1) / tr->cell_px_w;
	int r1 = (px_y + px_h + tr->cell_px_h - 1) / tr->cell_px_h;
	if (c0 < 0) c0 = 0;
	if (r0 < 0) r0 = 0;
	if (c1 > (int)cols) c1 = (int)cols;
	if (r1 > (int)rows) r1 = (int)rows;
	if (c0 >= c1 || r0 >= r1) return 0;

	OctImgOptions iopt;
	oct_img_default_options(&iopt);
	iopt.spec = tr->img_spec;
	iopt.glyph_mode = tr->glyph_mode;
	iopt.cols = cols;
	iopt.rows = rows;
	iopt.trailing_newline = false;

	draw_focus_dashed_outline_rgba(tr, c0 * tr->cell_px_w, r0 * tr->cell_px_h,
	                               c1 * tr->cell_px_w, r1 * tr->cell_px_h);
	static const uint8_t WHITE_BG[3] = {255, 255, 255};
	if (oct_img_render_rgba_rect_to_grid(tr->rgba_buf, (size_t)tr->buf_w, (size_t)tr->buf_h,
	                                     WHITE_BG, &iopt, dst_grid, dst_col, dst_row,
	                                     (size_t)c0, (size_t)r0, (size_t)c1, (size_t)r1) != 0) {
		return -1;
	}

	if (tr->text_mode == TERM_TEXT_NATIVE) {
		if (tr->spans.count > 0)
			overlay_native_spans(tr, dst_grid, dst_col, dst_row, cols, rows, c0, r0, c1, r1);
	} else if (tr->has_override_ttf) {
#ifndef OCTANT_NO_TTF
		if (tr->spans.count > 0)
			overlay_octant_ttf_spans(tr, dst_grid, dst_col, dst_row, cols, rows, c0, r0, c1, r1);
#endif
	} else if (tr->sel_count > 0) {
		overlay_selection_tint(tr, dst_grid, dst_col, dst_row, c0, r0, c1, r1);
	}
	return 0;
}

int term_renderer_composite(
	TermRenderer *tr,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows
) {
	if (!tr || !dst_grid || !dst_grid->cells || !tr->rgba_buf)
		return -1;
	return term_renderer_composite_rect(tr, dst_grid, dst_col, dst_row, cols, rows,
	                                    0, 0, tr->buf_w, tr->buf_h);
}

int term_renderer_paint_doc(
	TermRenderer *tr,
	soie_node *doc,
	int scroll_x,
	int scroll_y,
	OctCellGrid *dst_grid,
	int dst_col,
	int dst_row,
	size_t cols,
	size_t rows
) {
	if (!tr || !doc || !dst_grid)
		return -1;
	int pw = 0, ph = 0;
	if (term_renderer_prepare(tr, cols, rows, &pw, &ph) != 0)
		return -1;
	term_renderer_begin_paint(tr);
	if (soie_paint(doc, tr->rgba_buf, pw, ph, pw * 4, scroll_x, scroll_y) != 0) {
		soie_set_text_sink(NULL, NULL, 0);
		return -1;
	}
	return term_renderer_composite(tr, dst_grid, dst_col, dst_row, cols, rows);
}
