/*
 * Fonts: system font discovery with FreeType (no fontconfig), CSS font
 * matching (CSS Fonts 4, simplified), per-character fallback, web
 * fonts from @font-face, and text shaping for measurement and drawing.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "layout.h"
#include "font.h"
#include "paint.h"

static FT_Library ft;
static int ft_ready;

struct face *faces;		/* system and web faces */
const void *font_doc;		/* document whose web fonts are visible */

float doc_zoom(void)
{
	const soie_node *d = font_doc;

	return d && d->type == SOIE_DOCUMENT && d->u.doc->zoom > 0 ?
		d->u.doc->zoom : 1;
}

float doc_vw(void)
{
	const soie_node *d = font_doc;

	return d && d->type == SOIE_DOCUMENT && d->u.doc->lay_w > 0 ?
		(float)d->u.doc->lay_w * 1.0f : 0;
}

float doc_vh(void)
{
	const soie_node *d = font_doc;

	return d && d->type == SOIE_DOCUMENT && d->u.doc->lay_h > 0 ?
		(float)d->u.doc->lay_h * 1.0f : 0;
}
int nfaces;
static int scanned;
static int stub_mode;
static float cell_min_adv;
static float cell_min_lh;
static int override_face = -1;
static float font_scale_mult = 1.0f;
static float font_min_em_px;
static float font_fixed_em_px;
static float font_octant_sy;
static unsigned long metrics_serial = 1;

void soie_fonts_stub(int on)
{
	stub_mode = on;
	metrics_serial++;
	font_cache_clear();
}

void soie_fonts_cell_min(float min_adv_px, float min_line_h_px)
{
	float a = min_adv_px > 0 ? min_adv_px : 0;
	float h = min_line_h_px > 0 ? min_line_h_px : 0;
	if (a == cell_min_adv && h == cell_min_lh)
		return;
	cell_min_adv = a;
	cell_min_lh = h;
	metrics_serial++;
	font_cache_clear();
}

void soie_fonts_scale(float scale, float min_em_px, float fixed_em_px, float octant_sy)
{
	float sc = scale > 0.05f ? scale : 1.0f;
	float mn = min_em_px > 0.0f ? min_em_px : 0.0f;
	float fx = fixed_em_px > 0.0f ? fixed_em_px : 0.0f;
	float sy = octant_sy > 0.0f ? octant_sy : 0.0f;
	if (sc == font_scale_mult && mn == font_min_em_px &&
	    fx == font_fixed_em_px && sy == font_octant_sy)
		return;
	font_scale_mult = sc;
	font_min_em_px = mn;
	font_fixed_em_px = fx;
	font_octant_sy = sy;
	metrics_serial++;
	font_cache_clear();
}

float fonts_cell_min_adv(void) { return cell_min_adv; }
float fonts_cell_min_lh(void)  { return cell_min_lh; }
float fonts_scale(void)        { return font_scale_mult; }
float fonts_min_em(void)       { return font_min_em_px; }
float fonts_fixed_em(void)     { return font_fixed_em_px; }
float fonts_octant_sy(void)    { return font_octant_sy; }
unsigned long fonts_metrics_serial(void) { return metrics_serial; }

int fonts_stub(void)
{
	if (stub_mode)
		return 1;
	if (!scanned)
		fonts_scan(NULL);
	return nfaces == 0;
}

static int lib_init(void)
{
	if (!ft_ready && FT_Init_FreeType(&ft) == 0)
		ft_ready = 1;
	return ft_ready;
}

static int os2_weight(FT_Face f)
{
	TT_OS2 *os2 = FT_Get_Sfnt_Table(f, FT_SFNT_OS2);

	if (os2 && os2->usWeightClass >= 1 && os2->usWeightClass <= 1000)
		return os2->usWeightClass;
	return f->style_flags & FT_STYLE_FLAG_BOLD ? 700 : 400;
}

/* The width class: DejaVu Sans Condensed is family "DejaVu Sans" too */
static int os2_width(FT_Face f)
{
	TT_OS2 *os2 = FT_Get_Sfnt_Table(f, FT_SFNT_OS2);

	if (os2 && os2->usWidthClass >= 1 && os2->usWidthClass <= 9)
		return os2->usWidthClass;
	return 5;
}

static struct face *add_face(void)
{
	faces = xrealloc(faces, (size_t)(nfaces + 1) * sizeof(*faces));
	memset(&faces[nfaces], 0, sizeof(*faces));
	return &faces[nfaces++];
}

/* Record every face of a font file. */
static void add_file(const char *path)
{
	FT_Face f;
	long i, n = 1;

	for (i = 0; i < n; i++) {
		struct face *x;

		if (FT_New_Face(ft, path, i, &f))
			return;
		n = f->num_faces;
		if (f->family_name && FT_IS_SCALABLE(f)) {
			x = add_face();
			x->family = lowdup(f->family_name);
			x->path = xstrndup(path, strlen(path));
			x->index = i;
			x->weight = os2_weight(f);
			x->width = os2_width(f);
			x->italic = (f->style_flags & FT_STYLE_FLAG_ITALIC) != 0;
		}
		FT_Done_Face(f);
	}
}

static void scan_dir(const char *dir, int depth)
{
	DIR *d;
	struct dirent *e;

	if (depth > 6 || !(d = opendir(dir)))
		return;
	while ((e = readdir(d))) {
		char path[1024];
		struct stat st;
		size_t n = strlen(e->d_name);

		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if (stat(path, &st))
			continue;
		if (S_ISDIR(st.st_mode))
			scan_dir(path, depth + 1);
		else if (n > 4 && (!strcmp(e->d_name + n - 4, ".ttf") ||
				   !strcmp(e->d_name + n - 4, ".otf") ||
				   !strcmp(e->d_name + n - 4, ".ttc") ||
				   !strcmp(e->d_name + n - 4, ".TTF") ||
				   !strcmp(e->d_name + n - 4, ".OTF")))
			add_file(path);
	}
	closedir(d);
}

void fonts_scan(const char *extra)
{
	const char *home = getenv("HOME");
	char path[1024];

	scanned = 1;
	if (!lib_init())
		return;
	if (extra)
		scan_dir(extra, 0);
	{
		const char *pfx = getenv("PREFIX");
		if (pfx && *pfx) {
			snprintf(path, sizeof(path), "%s/share/fonts", pfx);
			scan_dir(path, 0);
		}
	}
	scan_dir("/usr/share/fonts", 0);
	scan_dir("/usr/local/share/fonts", 0);
	scan_dir("/system/fonts", 0);
#if defined(__APPLE__)
	scan_dir("/System/Library/Fonts", 0);
	scan_dir("/Library/Fonts", 0);
#endif
	if (home) {
#if defined(__APPLE__)
		snprintf(path, sizeof(path), "%s/Library/Fonts", home);
		scan_dir(path, 0);
#endif
		snprintf(path, sizeof(path), "%s/.fonts", home);
		scan_dir(path, 0);
		snprintf(path, sizeof(path), "%s/.local/share/fonts", home);
		scan_dir(path, 0);
	}
}

int soie_fonts_add_dir(const char *dir)
{
	int before = nfaces;

	if (!lib_init())
		return -1;
	scanned = 1;
	scan_dir(dir, 0);
	return nfaces - before;
}

/* Web fonts: bytes kept with the face, which is per document. */
void font_cache_clear(void);

struct face *font_add_memory(const void *doc, const char *family,
	unsigned char *data, size_t len, int weight, int italic)
{
	struct face *x;
	FT_Face f;

	if (!lib_init() || FT_New_Memory_Face(ft, data, (FT_Long)len, 0, &f)) {
		free(data);
		return NULL;
	}
	if (!scanned)
		fonts_scan(NULL);
	x = add_face();
	x->family = lowdup(family);
	x->data = data;
	x->len = len;
	x->weight = weight ? weight : os2_weight(f);
	x->italic = italic;
	x->width = 5;	/* the font-stretch descriptor's default */
	x->doc = doc;
	x->ft = f;
	x->upem = f->units_per_EM ? f->units_per_EM : 1000;
	font_cache_clear();
	return x;
}

void fonts_drop_document(const void *doc)
{
	int i, j = 0;

	for (i = 0; i < nfaces; i++) {
		if (faces[i].doc == doc) {
			face_close(&faces[i]);
			free(faces[i].family);
			free(faces[i].data);
			continue;
		}
		if (i == override_face)
			override_face = j;
		faces[j++] = faces[i];
	}
	nfaces = j;
	font_cache_clear();
	glyph_cache_clear();
}

int soie_fonts_override(const char *path)
{
	int found = -1, i;

	if (!path || !*path) {
		if (override_face == -1)
			return 0;
		override_face = -1;
		metrics_serial++;
		font_cache_clear();
		glyph_cache_clear();
		return 0;
	}
	if (!lib_init())
		return -1;
	if (!scanned)
		fonts_scan(NULL);
	for (i = 0; i < nfaces; i++) {
		if (!faces[i].doc && faces[i].path &&
		    strcmp(faces[i].path, path) == 0) {
			found = i;
			break;
		}
	}
	if (found < 0) {
		int before = nfaces;
		add_file(path);
		if (nfaces > before)
			found = before;
	}
	if (found < 0)
		return -1;
	if (override_face == found)
		return 0;
	override_face = found;
	metrics_serial++;
	font_cache_clear();
	glyph_cache_clear();
	return 0;
}

int face_open(struct face *x)
{
	if (x->ft)
		return 1;
	if (x->failed || !x->path)
		return 0;
	if (FT_New_Face(ft, x->path, x->index, &x->ft)) {
		x->failed = 1;
		return 0;
	}
	x->upem = x->ft->units_per_EM ? x->ft->units_per_EM : 1000;
	return 1;
}

void face_close(struct face *x)
{
#ifdef SOIE_HARFBUZZ
	if (x->hb)
		hb_font_destroy(x->hb);
	x->hb = NULL;
#endif
	if (x->ft)
		FT_Done_Face(x->ft);
	x->ft = NULL;
	x->mft = NULL;
	x->csize = 0;
}

/* Matching */

static const char *const generics[][5] = {
	{ "serif", "dejavu serif", "liberation serif", "times new roman",
		"noto serif" },
	{ "sans-serif", "dejavu sans", "liberation sans", "arial",
		"noto sans" },
	{ "monospace", "dejavu sans mono", "liberation mono", "courier new",
		"noto sans mono" },
	{ "system-ui", "dejavu sans", "liberation sans", "noto sans", "arial" },
	{ "ui-sans-serif", "dejavu sans", "liberation sans", "noto sans",
		"arial" },
	{ "ui-serif", "dejavu serif", "liberation serif", "noto serif",
		"times new roman" },
	{ "ui-monospace", "dejavu sans mono", "liberation mono",
		"noto sans mono", "courier new" },
	{ "cursive", "dejavu serif", "liberation serif", "noto serif",
		"times new roman" },
	{ "fantasy", "dejavu sans", "liberation sans", "noto sans", "arial" },
	{ "math", "dejavu serif", "liberation serif", "noto serif", "serif" },
	{ "emoji", "noto color emoji", "dejavu sans", "symbola", "arial" },
	{ NULL, NULL, NULL, NULL, NULL }
};

/* CSS Fonts 4 5.2: the weight closest the right way. */
static int weight_cost(int want, int have)
{
	if (want == have)
		return 0;
	if (want >= 400 && want <= 500) {
		if (have >= want && have <= 500)
			return have - want;
		if (have < want)
			return 1000 + want - have;
		return 2000 + have - want;
	}
	if (want < 400)
		return have < want ? want - have : 1000 + have - want;
	return have > want ? have - want : 1000 + want - have;
}

/* CSS Fonts 4 5.2: the width closest, narrower first when the one
 * wanted is normal or narrower, wider first otherwise */
static int width_cost(int want, int have)
{
	if (want == have)
		return 0;
	if (want <= 5)
		return have < want ? want - have : 10 + have - want;
	return have > want ? have - want : 10 + want - have;
}

/* font-stretch as a width class: keywords, or a percentage */
static int stretch_class(const char *v)
{
	static const char *const kws[] = { "ultra-condensed",
		"extra-condensed", "condensed", "semi-condensed", "normal",
		"semi-expanded", "expanded", "extra-expanded",
		"ultra-expanded" };
	static const float pc[] = { 50, 62.5f, 75, 87.5f, 100, 112.5f, 125,
		150, 200 };
	char *e;
	float p;
	int i;

	if (!v || !*v)
		return 5;
	for (i = 0; i < 9; i++)
		if (!strcasecmp(v, kws[i]))
			return i + 1;
	p = strtof(v, &e);
	if (e == v || *e != '%')
		return 5;
	for (i = 0; i < 8 && p >= (pc[i] + pc[i + 1]) / 2; i++)
		;
	return i + 1;
}

/* Best face of a family for width, weight and italic, or -1: width
 * first, then style, then weight (CSS Fonts 4 5.2) */
static int find_family(const char *fam, int width, int weight, int italic,
	const void *doc)
{
	int i, best = -1, bc = 1 << 30;

	for (i = 0; i < nfaces; i++) {
		int c;

		if (strcmp(faces[i].family, fam) ||
		    (faces[i].doc && faces[i].doc != doc))
			continue;
		c = width_cost(width, faces[i].width) * 1000000 +
			weight_cost(weight, faces[i].weight) +
			(faces[i].italic != italic ? 100000 : 0) +
			(faces[i].doc ? 0 : 1);	/* web fonts first */
		if (c < bc) {
			bc = c;
			best = i;
		}
	}
	return best;
}

static int find_name(const char *name, int width, int weight, int italic,
	const void *doc)
{
	int i, k, r;

	r = find_family(name, width, weight, italic, doc);
	if (r >= 0)
		return r;
	for (i = 0; generics[i][0]; i++)
		if (!strcmp(name, generics[i][0]))
			for (k = 1; k < 5; k++)
				if ((r = find_family(generics[i][k], width,
						     weight, italic, doc)) >= 0)
					return r;
	return -1;
}

/* A font chain: the faces of font-family, in order, plus a default. */
struct chain {
	const char *family;	/* interned family list */
	int width, weight, italic;
	const void *doc;
	int face[8];
	int n;
};

#define NCHAINS 256
static struct chain chains[NCHAINS];
static int nchains;
static unsigned long pick_last_cp = (unsigned long)-1;
static int pick_last_face = -1;

void font_cache_clear(void)
{
	nchains = 0;
	pick_last_face = -1;
	pick_last_cp = 0;
	pick_last_cp = (unsigned long)-1;
	pick_last_face = -1;
	width_cache_clear();
}

static const struct chain *chain_for(const struct style *st)
{
	const char *fam = st->v[P_FONT_FAMILY].u.str;
	int weight = (int)st->v[P_FONT_WEIGHT].u.num;
	int italic = !kw(st, P_FONT_STYLE, "normal");
	int width = stretch_class(st->v[P_FONT_STRETCH].u.str);
	const void *doc = font_doc;
	struct chain *c;
	const char *p;
	int i;

	for (i = 0; i < nchains; i++)
		if (chains[i].family == fam && chains[i].weight == weight &&
		    chains[i].width == width &&
		    chains[i].italic == italic && chains[i].doc == doc)
			return &chains[i];
	if (nchains == NCHAINS)
		nchains = 0;	/* crude: start again */
	c = &chains[nchains++];
	memset(c, 0, sizeof(*c));
	c->family = fam;
	c->width = width;
	c->weight = weight;
	c->italic = italic;
	c->doc = doc;
	for (p = fam ? fam : ""; *p && c->n < 7; ) {
		char name[128];
		size_t n = 0;
		int f;

		while (*p == ' ' || *p == ',')
			p++;
		if (*p == '"') {
			p++;
			while (*p && *p != '"' && n < sizeof(name) - 1)
				name[n++] = (char)(*p >= 'A' && *p <= 'Z' ?
					*p + 32 : *p), p++;
			if (*p == '"')
				p++;
		} else {
			while (*p && *p != ',' && n < sizeof(name) - 1)
				name[n++] = (char)(*p >= 'A' && *p <= 'Z' ?
					*p + 32 : *p), p++;
			while (n && name[n - 1] == ' ')
				n--;
		}
		name[n] = '\0';
		while (*p && *p != ',')
			p++;
		if (n && (f = find_name(name, width, weight, italic, doc)) >= 0)
			c->face[c->n++] = f;
	}
	/* the default: serif, as browsers */
	if ((i = find_name("serif", width, weight, italic, doc)) >= 0 ||
	    (i = find_name("sans-serif", width, weight, italic, doc)) >= 0)
		c->face[c->n++] = i;
	else if (nfaces)
		c->face[c->n++] = 0;
	return c;
}


static int has_glyph(int fi, unsigned long cp)
{
	struct face *x = &faces[fi];

	if (!face_open(x))
		return 0;
	return FT_Get_Char_Index(x->ft, cp) != 0;
}

/* Face to draw cp with: the chain, then any face that has it. */
int font_pick(const struct style *st, unsigned long cp)
{
	const struct chain *c = chain_for(st);
	int i;

	if ((cp >= 0xE000UL && cp <= 0xF8FFUL) ||
	    (cp >= 0xF0000UL && cp <= 0x10FFFFUL)) {
		for (i = 0; i < c->n; i++)
			if (c->face[i] >= 0 && c->face[i] < nfaces &&
			    faces[c->face[i]].doc &&
			    (!font_doc || faces[c->face[i]].doc == font_doc) &&
			    has_glyph(c->face[i], cp))
				return c->face[i];
		for (i = 0; i < nfaces; i++)
			if (faces[i].doc &&
			    (!font_doc || faces[i].doc == font_doc) &&
			    has_glyph(i, cp))
				return i;
		for (i = 0; i < c->n; i++)
			if (c->face[i] >= 0 && c->face[i] < nfaces &&
			    has_glyph(c->face[i], cp))
				return c->face[i];
	}

	if (override_face >= 0 && override_face < nfaces &&
	    has_glyph(override_face, cp))
		return override_face;

	for (i = 0; i < c->n; i++)
		if (c->face[i] >= 0 && c->face[i] < nfaces &&
		    has_glyph(c->face[i], cp))
			return c->face[i];
	if (cp == pick_last_cp && pick_last_face >= 0 &&
	    pick_last_face < nfaces &&
	    (!faces[pick_last_face].doc || faces[pick_last_face].doc == font_doc))
		return pick_last_face;
	for (i = 0; i < nfaces; i++)
		if ((!faces[i].doc || faces[i].doc == font_doc) &&
		    has_glyph(i, cp)) {
			pick_last_cp = cp;
			pick_last_face = i;
			return i;
		}
	return (c->n && c->face[0] >= 0 && c->face[0] < nfaces) ? c->face[0] : -1;
}

int font_primary(const struct style *st)
{
	if (override_face >= 0 && override_face < nfaces)
		return override_face;
	const struct chain *c = chain_for(st);

	return c->n ? c->face[0] : -1;
}

/* Font metrics in px for a face at size px. */
void face_metrics(int fi, float size, struct fontm *m)
{
	struct face *x = &faces[fi];
	FT_Face f;
	TT_OS2 *os2;
	float s, asc, desc, gap;

	if (!face_open(x)) {
		m->ascent = size * 0.75f;
		m->descent = size * 0.25f;
		m->normal_lh = size * 1.25f;
		return;
	}
	f = x->ft;
	s = size / (float)x->upem;
	if (x->mft != f) {
		os2 = FT_Get_Sfnt_Table(f, FT_SFNT_OS2);
		if (os2 && (os2->fsSelection & 128)) {	/* USE_TYPO_METRICS */
			x->masc = os2->sTypoAscender;
			x->mdesc = -os2->sTypoDescender;
			x->mgap = os2->sTypoLineGap;
		} else {
			x->masc = f->ascender;
			x->mdesc = -f->descender;
			x->mgap = f->height - f->ascender + f->descender;
		}
		if (x->mgap < 0)
			x->mgap = 0;
		x->mft = f;
	}
	asc = x->masc;
	desc = x->mdesc;
	gap = x->mgap;
	/* whole pixels, each rounded up, as FreeType's size metrics that
	 * Firefox and Chrome take on Linux: DejaVu Sans at 16 px is 15 +
	 * 4 = 19 px a line, not 18.625 (a page of forty lines was 15 px
	 * shorter than in a browser) */
	m->ascent = ceilf(asc * s - 0.01f);
	m->descent = ceilf(desc * s - 0.01f);
	m->normal_lh = m->ascent + m->descent;
	if (gap > 0 && floorf((asc + desc + gap) * s + 0.5f) > m->normal_lh)
		m->normal_lh = floorf((asc + desc + gap) * s + 0.5f);
}
