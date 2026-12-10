/*
 * Fonts and shaping internals (font.c, text.c). Never installed.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_FONT_H
#define SOIE_FONT_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H
#include FT_OUTLINE_H
#include FT_ADVANCES_H
#ifdef SOIE_HARFBUZZ
#include <hb.h>
#include <hb-ft.h>
#endif
#include "layout.h"

struct face {
	char *family;		/* lowercase */
	char *path;		/* system font, or */
	unsigned char *data;	/* web font bytes */
	size_t len;
	long index;
	int weight, italic;
	int width;		/* OS/2 width class, 1-9, 5 normal */
	const void *doc;	/* web font: its document */
	FT_Face ft;
	int upem;
	int csize;		/* FT_Set_Char_Size() size set on ft */
	int failed;
	/* face_metrics() of ft, in font units: read once */
	FT_Face mft;
	float masc, mdesc, mgap;
#ifdef SOIE_HARFBUZZ
	hb_font_t *hb;
#endif
};

extern struct face *faces;
extern int nfaces;
extern const void *font_doc;	/* document laid out or painted */

int fonts_stub(void);
float fonts_cell_min_adv(void);
float fonts_cell_min_lh(void);
float fonts_scale(void);
float fonts_min_em(void);
float fonts_fixed_em(void);
float fonts_octant_sy(void);
unsigned long fonts_metrics_serial(void);
float text_effective_em(const struct style *st);
void fonts_scan(const char *extra);
int face_open(struct face *x);
void face_close(struct face *x);
struct face *font_add_memory(const void *doc, const char *family,
	unsigned char *data, size_t len, int weight, int italic);
void fonts_drop_document(const void *doc);
void font_cache_clear(void);
void width_cache_clear(void);
int font_pick(const struct style *st, unsigned long cp);
int font_primary(const struct style *st);
void face_metrics(int fi, float size, struct fontm *m);

/* A shaped glyph, positions in px from the start of the text. */
struct glyph {
	int face;		/* -1: stub font, draw a box */
	unsigned id;
	float x, y;		/* pen position plus offsets */
	float adv;
	float em;		/* its size: the font's, less for a small cap */
	unsigned cluster;	/* byte offset in the text */
};

int text_shape(const struct style *st, const char *s, size_t len,
	const struct glyph **out);
int glyph_outline(int fi, float size, unsigned id, int bold, int italic,
	const FT_Outline_Funcs *fn, void *data);

#endif
