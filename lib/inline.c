/*
 * Inline layout: white-space processing (CSS Text 3 4.1), line breaking
 * at spaces, line boxes and vertical alignment (CSS 2 10.8), text-align,
 * floats and absolute boxes met in the text.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "layout.h"
#include "font.h"

enum { I_TEXT, I_OPEN, I_CLOSE, I_ATOMIC, I_BREAK, I_FLOAT, I_ABS,
	I_MARKER };

struct item {
	int kind;
	struct box *box;
};

struct items {
	struct item *v;
	int n, cap;
};

static void add_item(struct items *it, int kind, struct box *b)
{
	if (it->n == it->cap) {
		it->cap = it->cap ? it->cap * 2 : 32;
		it->v = xrealloc(it->v, (size_t)it->cap * sizeof(*it->v));
	}
	it->v[it->n].kind = kind;
	it->v[it->n].box = b;
	it->n++;
}

static void collect(struct box *b, struct items *it)
{
	struct box *c;

	for (c = b->first; c; c = c->next) {
		if (c->flags & BF_ABS)
			add_item(it, I_ABS, c);
		else if (c->flags & BF_FLOAT)
			add_item(it, I_FLOAT, c);
		else if (c->type == B_TEXT)
			add_item(it, I_TEXT, c);
		else if (c->type == B_BREAK)
			add_item(it, I_BREAK, c);
		else if (c->type == B_INLINE && (c->flags & BF_OUTSIDE))
			add_item(it, I_MARKER, c);
		else if (c->type == B_INLINE) {
			add_item(it, I_OPEN, c);
			collect(c, it);
			add_item(it, I_CLOSE, c);
		} else {
			add_item(it, I_ATOMIC, c);
		}
	}
}

/* White-space processing, once per text box. */

static int ws_mode(const struct style *st)
{
	if (kw(st, P_WHITE_SPACE_COLLAPSE, "collapse") ||
	    kw(st, P_WHITE_SPACE_COLLAPSE, "discard"))
		return 'c';
	if (kw(st, P_WHITE_SPACE_COLLAPSE, "preserve-breaks"))
		return 'b';
	return 'p';
}

static int nowrap(const struct style *st)
{
	return kw(st, P_TEXT_WRAP_MODE, "nowrap");
}

static int is_space(int c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/* The other case of a two-byte letter (Latin-1, Latin Extended-A,
 * Greek, Cyrillic: both cases are two bytes in UTF-8), or c. */
unsigned other_case(unsigned c, int up)
{
	if (up) {
		if ((c >= 0xe0 && c <= 0xfe && c != 0xf7) ||
		    (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) ||
		    (c >= 0x430 && c <= 0x44f))
			return c - 0x20;
		if (c == 0x3c2)
			return 0x3a3;	/* final sigma */
		if (c == 0xff)
			return 0x178;
		if (c >= 0x450 && c <= 0x45f)
			return c - 0x50;
		if (((c >= 0x101 && c <= 0x137) || (c >= 0x14b &&
		    c <= 0x177)) && (c & 1))
			return c - 1;
		if (((c >= 0x13a && c <= 0x148) || (c >= 0x17a &&
		    c <= 0x17e)) && !(c & 1))
			return c - 1;
	} else {
		if ((c >= 0xc0 && c <= 0xde && c != 0xd7) ||
		    (c >= 0x391 && c <= 0x3a9 && c != 0x3a2) ||
		    (c >= 0x410 && c <= 0x42f))
			return c + 0x20;
		if (c == 0x178)
			return 0xff;
		if (c >= 0x400 && c <= 0x40f)
			return c + 0x50;
		if (((c >= 0x100 && c <= 0x136) || (c >= 0x14a &&
		    c <= 0x176)) && !(c & 1) && c != 0x130)
			return c + 1;
		if (((c >= 0x139 && c <= 0x147) || (c >= 0x179 &&
		    c <= 0x17d)) && (c & 1))
			return c + 1;
	}
	return c;
}

/* text-transform, in place: ASCII and the two-byte letters (the é of
 * debian.org's "LA COMMUNAUTÉ"); ß stays, its capital being two */
static void transform(const struct style *st, char *s, size_t n)
{
	int up = kw(st, P_TEXT_TRANSFORM, "uppercase");
	int low = kw(st, P_TEXT_TRANSFORM, "lowercase");
	int cap = kw(st, P_TEXT_TRANSFORM, "capitalize");
	size_t i;

	if (!up && !low && !cap)
		return;
	for (i = 0; i < n; i++) {
		int start = i == 0 || s[i - 1] == ' ';
		unsigned char c = (unsigned char)s[i];

		if ((c & 0xe0) == 0xc0 && i + 1 < n &&
		    ((unsigned char)s[i + 1] & 0xc0) == 0x80) {
			unsigned u = (unsigned)(c & 0x1f) << 6 |
				((unsigned char)s[i + 1] & 0x3f);
			unsigned v = up || (cap && start) ? other_case(u, 1) :
				low ? other_case(u, 0) : u;

			s[i] = (char)(0xc0 | v >> 6);
			s[i + 1] = (char)(0x80 | (v & 0x3f));
			i++;
		} else if ((up || (cap && start)) && c >= 'a' && c <= 'z') {
			s[i] = (char)(c - 32);
		} else if (low && c >= 'A' && c <= 'Z') {
			s[i] = (char)(c + 32);
		}
	}
}

/* prev: was the last character a collapsible space (or line start)? */
static void process_text(struct box *t, int *prev)
{
	int mode = ws_mode(t->style);
	struct buf b = { 0 };
	size_t i;

	buf_add(&b, "", 0);
	for (i = 0; i < t->len; i++) {
		int c = (unsigned char)t->text[i];

		/* a soft hyphen shows only where a line breaks at it: no
		 * hyphenation here, so never (fonts draw it as a hyphen) */
		if (c == 0xc2 && i + 1 < t->len &&
		    (unsigned char)t->text[i + 1] == 0xad) {
			i++;
			continue;
		}
		/* a preserved tab stays, its width is its place's on the
		 * line (tab_width()) */
		if (mode == 'c' || (mode == 'b' && c != '\n')) {
			if (is_space(c)) {
				if (!*prev)
					buf_putc(&b, ' ');
				*prev = 1;
				continue;
			}
		} else if (mode == 'b' && c == '\n') {
			/* spaces before a preserved newline go away */
			while (b.len && b.s[b.len - 1] == ' ')
				b.len--;
			buf_putc(&b, '\n');
			*prev = 1;
			continue;
		} else if (c == '\r' || c == '\f') {
			c = ' ';
		}
		buf_putc(&b, c);
		*prev = c == '\n';
	}
	b.s[b.len] = '\0';
	transform(t->style, b.s, b.len);
	free(t->text);
	t->text = b.s;
	t->len = b.len;
	t->ws_done = 1;
}

static void process_items(struct items *it)
{
	int prev = 1, i;

	for (i = 0; i < it->n; i++) {
		struct item *x = &it->v[i];

		if (x->kind == I_TEXT) {
			if (!x->box->ws_done)
				process_text(x->box, &prev);
			else if (x->box->len)
				prev = x->box->text[x->box->len - 1] == ' ' ||
					x->box->text[x->box->len - 1] == '\n';
		} else if (x->kind == I_ATOMIC) {
			prev = 0;
		} else if (x->kind == I_BREAK) {
			prev = 1;
		}
	}
}

/* Line building */

struct openbox {
	struct box *box;
	float x;
};

struct ls {
	struct box *b;
	struct bfc *f;
	float x0, w0;		/* content box of the container */
	float y;		/* top of the current line */
	float lx, lr;		/* line edges, after floats */
	float pen;
	float strut_h;		/* line height of the container */
	int first;		/* first line? */
	int start;		/* first fragment of the line */
	int content;		/* the line has something visible */
	struct openbox open[64];
	int nopen;
	float cbh;		/* the container's height when definite */
	struct box **pending;	/* floats for the next line */
	int npending, cappending;
	/* a line may break before what comes next: the text before
	 * ended with a space that wraps, an atomic box... */
	int can_break;
	/* the last place of the line where it may break, to go back to
	 * when what follows it without a break does not fit (a word in
	 * several inline boxes, a nowrap run) */
	struct {
		int valid, item;
		size_t off;		/* in the text of that item */
		int nfrags, nopen, content;
		float pen;
		unsigned flen;		/* the last fragment then */
		float fw;
		int fspaces;
		struct openbox open[64];
	} snap;
};

static struct frag *new_frag(struct box *b, int kind, struct box *of)
{
	struct frag *f;

	if (b->nfrags == b->capfrags) {
		b->capfrags = b->capfrags ? b->capfrags * 2 : 32;
		b->frags = xrealloc(b->frags,
			(size_t)b->capfrags * sizeof(*b->frags));
	}
	f = &b->frags[b->nfrags++];
	memset(f, 0, sizeof(*f));
	f->box = of;
	f->kind = (unsigned char)kind;
	return f;
}

static float line_height(const struct style *st, const struct fontm *m)
{
	const struct cval *v = &st->v[P_LINE_HEIGHT];
	float mlh = fonts_cell_min_lh();
	float raw_em = st->v[P_FONT_SIZE].u.len.px;
	float eff_em = text_effective_em(st);
	float lh;

	if (mlh > 0)
		return mlh;
	if (v->kw)
		return m->normal_lh;
	if (v->flag == 1) {
		lh = (float)v->u.num * eff_em;
	} else {
		float ratio = (raw_em > 0.1f) ? (eff_em / raw_em) : fonts_scale();
		lh = v->u.len.px * ratio;
	}
	if (fonts_octant_sy() > 0.0f && eff_em > raw_em + 0.5f && lh < m->normal_lh)
		lh = m->normal_lh;
	return lh;
}

static void edges_at(struct ls *s)
{
	float indent = 0;

	s->lx = bfc_left(s->f, s->y, s->strut_h, s->x0);
	s->lr = bfc_right(s->f, s->y, s->strut_h, s->x0 + s->w0);
	if (s->first)
		indent = len_val(&s->b->style->v[P_TEXT_INDENT], s->w0);
	s->pen = s->lx + indent;
}

/* vertical-align of box against its parent's font (CSS 2 10.8.1). */
static float va_shift(const struct box *b, const struct style *parent,
	float lh)
{
	const struct style *st = b->style;
	const struct cval *v = &st->v[P_VERTICAL_ALIGN];
	float pem = parent->v[P_FONT_SIZE].u.len.px;

	if (!v->kw)
		return -len_val(v, lh);
	if (kw(st, P_VERTICAL_ALIGN, "sub"))
		return pem * 0.2f;
	if (kw(st, P_VERTICAL_ALIGN, "super"))
		return -pem * 0.4f;
	return 0;
}

/* Baseline shift of everything inside inline box b, vs the line's. */
static float total_shift(const struct box *b, const struct box *root)
{
	float s = 0;

	for (; b && b != root; b = b->parent)
		if (b->type == B_INLINE && b->parent) {
			struct fontm m;

			font_metrics(b->style, &m);
			s += va_shift(b, b->parent->style,
				line_height(b->style, &m));
		}
	return s;
}

/* Top-aligned and middle boxes need the font of their parent. */
static int va_kind(const struct style *st)
{
	if (kw(st, P_VERTICAL_ALIGN, "middle"))
		return 'm';
	if (kw(st, P_VERTICAL_ALIGN, "top") ||
	    kw(st, P_VERTICAL_ALIGN, "text-top"))
		return 't';
	if (kw(st, P_VERTICAL_ALIGN, "bottom") ||
	    kw(st, P_VERTICAL_ALIGN, "text-bottom"))
		return 'b';
	return 0;
}

/* Trailing collapsible spaces hang: drop them from the last texts. */
static void trim_end(struct ls *s)
{
	int i;

	for (i = s->b->nfrags - 1; i >= s->start; i--) {
		struct frag *f = &s->b->frags[i];

		if (f->kind == F_INLINE)
			continue;
		if (f->kind != F_TEXT)
			break;
		if (ws_mode(f->box->style) == 'p' &&
		    !kw(f->box->style, P_WHITE_SPACE_COLLAPSE, "preserve"))
			break;
		while (f->len && f->box->text[f->start + f->len - 1] == ' ') {
			float w = text_width(f->box->style, " ", 1);

			f->len--;
			f->w -= w;
			s->pen -= w;
			if (f->spaces)
				f->spaces--;
		}
		if (f->len)
			break;
		if (i == s->b->nfrags - 1)
			s->b->nfrags--;		/* nothing left of it */
	}
}

static int text_starts_rtl(const struct box *b, int first, int n)
{
	int i;
	int rtl_cnt = 0, ltr_cnt = 0, first_strong = 0;

	for (i = first; i < first + n; i++) {
		const struct frag *f = &b->frags[i];
		size_t pos;

		if (f->kind != F_TEXT || !f->box || !f->box->text)
			continue;
		pos = f->start;
		while (pos < f->start + f->len) {
			unsigned char c = (unsigned char)f->box->text[pos];
			unsigned long cp;

			if (c < 0x80) {
				if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
					if (!first_strong) first_strong = -1;
					ltr_cnt++;
				}
				pos++;
				continue;
			}
			if ((c & 0xe0) == 0xc0 && pos + 1 < f->start + f->len) {
				cp = ((unsigned long)(c & 0x1f) << 6) |
				     ((unsigned char)f->box->text[pos + 1] & 0x3f);
				pos += 2;
			} else if ((c & 0xf0) == 0xe0 && pos + 2 < f->start + f->len) {
				cp = ((unsigned long)(c & 0x0f) << 12) |
				     (((unsigned long)(unsigned char)f->box->text[pos + 1] & 0x3f) << 6) |
				     ((unsigned char)f->box->text[pos + 2] & 0x3f);
				pos += 3;
			} else {
				pos++;
				continue;
			}
			if ((cp >= 0x0590ul && cp <= 0x06FFul) ||
			    (cp >= 0x0750ul && cp <= 0x077Ful) ||
			    (cp >= 0x08A0ul && cp <= 0x08FFul) ||
			    (cp >= 0xFB50ul && cp <= 0xFDFFul) ||
			    (cp >= 0xFE70ul && cp <= 0xFEFFul)) {
				if (!first_strong) first_strong = 1;
				rtl_cnt++;
			} else if (cp >= 0x00C0ul && cp <= 0x052Ful) {
				if (!first_strong) first_strong = -1;
				ltr_cnt++;
			}
		}
	}
	if (first_strong == 1)
		return 1;
	return rtl_cnt > 0 && rtl_cnt > ltr_cnt;
}

static void align(struct ls *s, struct line *l, int last)
{
	const struct style *st = s->b->style;
	int explicit_rtl = kw(st, P_DIRECTION, "rtl");
	/* Paragraph-level auto-RTL: check first strong char from paragraph start (UAX #9 P2/P3) */
	int auto_rtl = !explicit_rtl && text_starts_rtl(s->b, 0, l->first + l->n);
	int is_rtl = explicit_rtl || auto_rtl;
	int native_cells = fonts_cell_min_adv() > 0;
	float extra = s->lr - s->pen, off = 0;
	int i, spaces = 0;

	/* Reorder inline fragments right-to-left on RTL lines before alignment */
	if (is_rtl && l->n > 1 && s->pen > s->lx) {
		float line_end = s->pen;

		for (i = l->first; i < l->first + l->n; i++) {
			struct frag *f = &s->b->frags[i];
			f->x = s->lx + (line_end - (f->x + f->w));
		}
	}

	if (extra < 0)
		extra = 0;
	if (kw(st, P_TEXT_ALIGN, "right") || kw(st, P_TEXT_ALIGN, "-webkit-right"))
		off = extra;
	else if (kw(st, P_TEXT_ALIGN, "left") || kw(st, P_TEXT_ALIGN, "-webkit-left"))
		off = 0;
	else if (kw(st, P_TEXT_ALIGN, "end"))
		off = is_rtl ? 0 : extra;
	else if (kw(st, P_TEXT_ALIGN, "center") ||
		 kw(st, P_TEXT_ALIGN, "-webkit-center"))
		off = extra / 2;
	else if (kw(st, P_TEXT_ALIGN, "justify") && !last && !native_cells && !is_rtl) {
		for (i = l->first; i < l->first + l->n; i++)
			spaces += s->b->frags[i].spaces;
		if (spaces)
			l->jspace = extra / (float)spaces;
	} else if (kw(st, P_TEXT_ALIGN, "justify")) {
		/* Native cells & RTL blocks: align justify cleanly to start edge (right for RTL) */
		if (is_rtl)
			off = extra;
	} else {
		/* text-align: start / initial: right for RTL, left for LTR */
		if (is_rtl)
			off = extra;
	}
	if (!off && !l->jspace)
		return;
	for (i = l->first; i < l->first + l->n; i++) {
		struct frag *f = &s->b->frags[i];

		f->x += off;
		if (l->jspace && f->kind == F_TEXT) {
			f->w += f->spaces * l->jspace;
			off += f->spaces * l->jspace;
		}
	}
}

static void place_pending(struct ls *s);

/* Close the current line: vertical metrics, alignment, next line. */
static void finish_line(struct ls *s, int forced, int last)
{
	struct box *b = s->b;
	struct fontm m;
	struct line *l;
	float lh, half, top, bottom, base;
	int i, k;

	trim_end(s);
	/* inline boxes still open end at the line edge, if they began */
	for (k = 0; k < s->nopen; k++) {
		struct frag *f;

		if (s->open[k].x >= s->pen - 0.01f)
			continue;
		f = new_frag(b, F_INLINE, s->open[k].box);
		f->x = s->open[k].x;
		f->w = s->pen - s->open[k].x;
	}
	if (!s->content && !forced) {
		/* nothing but collapsed spaces: no line box */
		s->snap.valid = 0;
		b->nfrags = s->start;
		for (k = 0; k < s->nopen; k++)
			s->open[k].x = s->lx;
		edges_at(s);
		return;
	}
	font_metrics(b->style, &m);
	lh = line_height(b->style, &m);
	half = (lh - m.ascent - m.descent) / 2;
	top = -(m.ascent + half);
	bottom = m.descent + half;
	/* first pass: extents relative to the baseline */
	for (i = s->start; i < b->nfrags; i++) {
		struct frag *f = &b->frags[i];
		float t, bt, shift;

		if (f->kind == F_ATOMIC) {
			struct box *a = f->box;
			int k2 = va_kind(a->style);

			shift = va_shift(a, a->parent->style, lh);
			t = shift - f->baseline;
			bt = t + f->h;
			if (k2 == 't') {
				t = top;
				bt = t + f->h;
			} else if (k2 == 'b') {
				bt = bottom;
				t = bt - f->h;
			} else if (k2 == 'm') {
				float x = a->parent->style->v[P_FONT_SIZE].u.len.px *
					0.25f;

				t = -x - f->h / 2;
				bt = t + f->h;
			}
			f->y = t;	/* margin box top vs baseline, for now */
		} else {
			const struct style *st = f->box->style;
			float flh, fh;

			font_metrics(st, &m);
			flh = line_height(st, &m);
			fh = (flh - m.ascent - m.descent) / 2;
			shift = total_shift(f->kind == F_INLINE ? f->box :
				f->box->parent, b);
			t = shift - m.ascent - fh;
			bt = shift + m.descent + fh;
			f->y = shift - m.ascent;
			f->baseline = shift;	/* vs the line's, for now */
			f->h = m.ascent + m.descent;
			if (f->kind == F_INLINE) {
				f->y -= f->box->p[0] + f->box->b[0];
				f->h += f->box->p[0] + f->box->b[0] +
					f->box->p[2] + f->box->b[2];
			}
		}
		if (t < top)
			top = t;
		if (bt > bottom)
			bottom = bt;
	}
	base = s->y - top;
	if (b->nlines % 8 == 0)
		b->lines = xrealloc(b->lines, (size_t)(b->nlines + 8) *
			sizeof(*b->lines));
	l = &b->lines[b->nlines++];
	memset(l, 0, sizeof(*l));
	l->x = s->lx;
	l->y = s->y;
	l->w = s->lr - s->lx;
	l->h = bottom - top;
	l->baseline = base;
	l->first = s->start;
	l->n = b->nfrags - s->start;
	l->forced = forced;
	align(s, l, last || forced);
	for (i = s->start; i < b->nfrags; i++) {
		struct frag *f = &b->frags[i];

		/* texts and inline boxes on their own baseline, raised
		 * or lowered by vertical-align */
		f->baseline = f->kind == F_ATOMIC ? base : base + f->baseline;
		f->y += base;
		if (f->kind == F_ATOMIC) {
			float dx, dy;

			translate(f->box, f->x, f->y);
			/* position: relative and transforms that move */
			rel_offset(f->box, s->w0, &dx, &dy);
			if (dx || dy)
				translate(f->box, dx, dy);
		}
		{
			/* the inline boxes around it that are position:
			 * relative move it with them, the line stays as it is */
			const struct box *a = f->kind == F_INLINE ? f->box :
				f->box->parent;
			float dx = 0, dy = 0, ax, ay;

			for (; a && a != b && a->type == B_INLINE; a = a->parent)
				if (a->style && !kw(a->style, P_POSITION, "static")) {
					rel_offset(a, s->w0, &ax, &ay);
					dx += ax;
					dy += ay;
				}
			if (dx || dy) {
				f->x += dx;
				f->y += dy;
				f->baseline += dy;
				if (f->kind == F_ATOMIC)
					translate(f->box, dx, dy);
			}
		}
	}
	/* outside markers stick to the first line */
	if (b->nlines == 1)
		b->baseline = base;
	b->last_baseline = base;
	s->y += l->h;
	s->first = 0;
	s->start = b->nfrags;
	s->content = 0;
	s->can_break = 0;
	s->snap.valid = 0;
	edges_at(s);
	for (k = 0; k < s->nopen; k++)
		s->open[k].x = s->pen;
	place_pending(s);
}

static void place_pending(struct ls *s)
{
	int i;

	for (i = 0; i < s->npending; i++)
		place_float(s->pending[i], s->f, s->y, s->x0, s->x0 + s->w0,
			s->w0, s->cbh);
	if (s->npending) {
		s->npending = 0;
		edges_at(s);
	}
}

/* Does w more fit on the line? Wraps (once) if not. */
static void need(struct ls *s, float w, int can_wrap)
{
	if (s->pen + w <= s->lr + 0.01f || !can_wrap)
		return;
	if (s->content) {
		finish_line(s, 0, 0);
		return;
	}
	/* an empty line beside floats: go below them if that helps */
	while (s->pen + w > s->lr + 0.01f &&
	       (s->lx > s->x0 || s->lr < s->x0 + s->w0)) {
		float next = bfc_next(s->f, s->y);

		if (next <= s->y)
			break;
		s->y = next;
		edges_at(s);
	}
}

/* A preserved tab at pos px from the start of the line: up to the next
 * tab stop, every tab-size spaces (or that length), the next one when
 * that is closer than 0.5ch (CSS Text 3, 4.2) */
static float tab_width(const struct style *st, float pos)
{
	const struct cval *v = &st->v[P_TAB_SIZE];
	float tab = v->flag == 1 ? (float)v->u.num * text_width(st, " ", 1) :
		v->u.len.px, next;

	if (tab <= 0)
		return 0;
	next = (floorf(pos / tab) + 1) * tab;
	if (next - pos < text_width(st, "0", 1) / 2)
		next += tab;
	return next - pos;
}

static void add_text(struct ls *s, struct box *t, unsigned start,
	unsigned len, float w)
{
	struct frag *f;
	unsigned i;
	int sp = 0;

	for (i = 0; i < len; i++)
		if (t->text[start + i] == ' ')
			sp++;
	if (s->b->nfrags > s->start) {
		f = &s->b->frags[s->b->nfrags - 1];
		/* a tab is a fragment of its own: not shaped, nor drawn */
		if (f->kind == F_TEXT && f->box == t &&
		    f->start + f->len == start && t->text[start] != '\t' &&
		    t->text[start - 1] != '\t') {
			f->len += len;
			f->w += w;
			f->spaces += sp;
			s->pen += w;
			return;
		}
	}
	f = new_frag(s->b, F_TEXT, t);
	f->start = start;
	f->len = len;
	f->x = s->pen;
	f->w = w;
	f->spaces = sp;
	s->pen += w;
}

static int break_anywhere(const struct style *st)
{
	return kw(st, P_OVERFLOW_WRAP, "anywhere") ||
		kw(st, P_OVERFLOW_WRAP, "break-word") ||
		kw(st, P_WORD_BREAK, "break-all") ||
		kw(st, P_WORD_BREAK, "break-word");
}

static size_t utf8_next(const char *s, size_t i, size_t n)
{
	i++;
	while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80)
		i++;
	return i;
}

/* A word too long for any line: split it where it overflows. */
static void split_word(struct ls *s, struct box *t, size_t i, size_t j)
{
	const struct style *st = t->style;

	while (i < j) {
		size_t k = i, e;
		float w = 0;

		for (e = i; e < j; ) {
			size_t nx = utf8_next(t->text, e, j);
			float cw = text_width(st, t->text + e, nx - e);

			if (s->pen + w + cw > s->lr && k > i)
				break;
			w += cw;
			k = e = nx;
		}
		add_text(s, t, (unsigned)i, (unsigned)(k - i), w);
		s->content = 1;
		i = k;
		if (i < j)
			finish_line(s, 0, 0);
	}
}

/* Line breaking inside words (UAX 14, what Firefox does of it) */

static unsigned cp_at(const char *t, size_t i, size_t n, size_t *next)
{
	unsigned c = (unsigned char)t[i];
	int k = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;

	i++;
	if (k)
		c &= 0x3f >> k;
	while (k-- && i < n && ((unsigned char)t[i] & 0xc0) == 0x80)
		c = c << 6 | ((unsigned char)t[i++] & 0x3f);
	*next = i;
	return c;
}

/* Ideographs, kana, hangul, fullwidth forms: a line breaks between
 * any two of them */
static int cjk(unsigned c)
{
	return (c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7af) ||
		(c >= 0xf900 && c <= 0xfaff) || (c >= 0xff00 && c <= 0xff60) ||
		(c >= 0xffe0 && c <= 0xffe6) || (c >= 0x20000 && c <= 0x3ffff);
}

/* ...but not before closing punctuation nor after an opening one */
static int no_break_before(unsigned c)
{
	static const unsigned short v[] = { 0x3001, 0x3002, 0xff0c, 0xff0e,
		0xff1a, 0xff1b, 0xff1f, 0xff01, 0xff09, 0x300d, 0x300f, 0x3011,
		0x3015, 0x3009, 0x300b, 0x30fc, 0x30fb, 0x3005, 0xff3d, 0xff5d,
		0 };
	int i;

	for (i = 0; v[i]; i++)
		if (v[i] == c)
			return 1;
	return 0;
}

static int no_break_after(unsigned c)
{
	return c == 0x300c || c == 0x300e || c == 0x3010 || c == 0x3014 ||
		c == 0x3008 || c == 0x300a || c == 0xff08 || c == 0xff3b ||
		c == 0xff5b;
}

static int alnum(unsigned c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
		(c >= 'A' && c <= 'Z') || c >= 0xc0;
}

/*
 * May a line break between c and x (p before c), neither a space?
 * done and left: the characters of the word since the last place it
 * could break, x not counted, and those from x to its end. Hyphens as
 * Firefox takes them in running text: not near the ends of the word,
 * never before a digit (dates, version numbers and CVE-2026-1234 stay
 * whole).
 */
static int break_between(unsigned p, unsigned c, unsigned x, size_t done,
	size_t left)
{
	if (c == 0x200b)			/* zero width space */
		return 1;
	if (x == 0x2014 || c == 0x2014)		/* around an em dash */
		return c != x;
	if ((cjk(c) || cjk(x)) && !no_break_after(c) && !no_break_before(x))
		return c != 0xa0 && x != 0xa0;
	if ((c == ')' || c == ']' || c == '}') && (x == '(' || x == '[' ||
	    x == '{'))
		return 1;
	if (!alnum(x))
		return 0;
	if (c == '/')		/* a path, not a fraction */
		return x > '9' || x < '0';
	if (c == '-')		/* a hyphen in a word, not a minus sign */
		return (alnum(p) || p == '-') && (x > '9' || x < '0') &&
			done >= 3 && left >= 2;
	return c == '?' || c == '!' || c == '|' || c == 0x2013 || c == 0x2026;
}

/* The end of what cannot be broken from i on: a space, a newline, the
 * end of the text, or a place where a line may break inside a word */
static size_t piece_end(const char *t, size_t i, size_t n)
{
	unsigned p = 0, c, x;
	size_t k, nx, done = 1, e;

	if (i >= n || t[i] == ' ' || t[i] == '\n' || t[i] == '\t')
		return i;
	c = cp_at(t, i, n, &k);
	while (k < n && t[k] != ' ' && t[k] != '\n' && t[k] != '\t') {
		x = cp_at(t, k, n, &nx);
		/* ASCII letters and digits in a row: the common case */
		if (!(c < 0x80 && x < 0x80 && alnum(c) && alnum(x))) {
			size_t left = 0;

			/* two are enough to know: not to the end of the
			 * word at each hyphen (40000 times abc-: seconds) */
			if (c == '-')
				for (e = k; e < n && left < 2 && t[e] != ' ' &&
				     t[e] != '\n'; e++)
					left += ((unsigned char)t[e] & 0xc0) != 0x80;
			if (break_between(p, c, x, done, left))
				return k;
		}
		p = c;
		c = x;
		k = nx;
		done++;
	}
	return k;
}

/* Remember this place: before text offset off of item item */
static void snapshot(struct ls *s, int item, size_t off)
{
	s->snap.valid = 1;
	s->snap.item = item;
	s->snap.off = off;
	s->snap.nfrags = s->b->nfrags;
	s->snap.nopen = s->nopen;
	s->snap.content = s->content;
	s->snap.pen = s->pen;
	if (s->b->nfrags > s->start) {
		const struct frag *f = &s->b->frags[s->b->nfrags - 1];

		s->snap.flen = f->len;
		s->snap.fw = f->w;
		s->snap.fspaces = f->spaces;
	}
	memcpy(s->snap.open, s->open, (size_t)s->nopen * sizeof(*s->open));
}

/* Back to the place remembered, the line ended there: what came after
 * it goes to the next line. The caller goes on from snap.item. */
static void rewind_line(struct ls *s)
{
	s->b->nfrags = s->snap.nfrags;
	if (s->b->nfrags > s->start) {
		struct frag *f = &s->b->frags[s->b->nfrags - 1];

		f->len = s->snap.flen;
		f->w = s->snap.fw;
		f->spaces = s->snap.fspaces;
	}
	s->nopen = s->snap.nopen;
	memcpy(s->open, s->snap.open, (size_t)s->nopen * sizeof(*s->open));
	s->content = s->snap.content;
	s->pen = s->snap.pen;
	finish_line(s, 0, 0);
}

/* The text of item item, from offset from. Returns 1 when the line was
 * rewound: the caller goes on from s->snap. */
static int place_text(struct ls *s, struct box *t, int item, size_t from)
{
	const struct style *st = t->style;
	int mode = ws_mode(st), wrap = !nowrap(st);
	size_t i = from, n = t->len;
	int can = s->can_break;	/* a break before the next piece? */

	while (i < n) {
		size_t j, word_end;
		float w, ww;

		if (t->text[i] == '\n') {
			finish_line(s, 1, 1);
			i++;
			can = 0;
			continue;
		}
		if (t->text[i] == '\t') {
			/* breaks after it, as after a space, not before */
			add_text(s, t, (unsigned)i, 1,
				tab_width(st, s->pen - s->x0));
			s->content = 1;
			can = wrap;
			i++;
			continue;
		}
		/* a unit: what cannot be broken then spaces, up to a
		 * newline or a tab */
		if (wrap) {
			word_end = piece_end(t->text, i, n);
		} else {
			for (word_end = i; word_end < n &&
			     t->text[word_end] != '\n' &&
			     t->text[word_end] != '\t'; word_end++)
				;
		}
		for (j = word_end; j < n && t->text[j] == ' '; j++)
			;
		if (i == word_end && mode != 'p' && !s->content) {
			/* collapsible spaces at the start of a line */
			i = j;
			continue;
		}
		ww = text_width(st, t->text + i, word_end - i);
		w = ww + text_width(st, t->text + word_end, j - word_end);
		if (word_end > i && s->content) {
			if (can) {
				snapshot(s, item, i);
			} else if (s->pen + ww > s->lr + 0.01f &&
			    s->snap.valid) {
				/* no break here: at the last place there was */
				rewind_line(s);
				return 1;
			}
		}
		need(s, ww, (can || !s->content) && word_end > i);
		if (!s->content && mode != 'p' && t->text[i] == ' ') {
			/* the wrap left this unit at a line start */
			while (i < j && t->text[i] == ' ')
				i++;
			if (i == j) {
				can = 0;
				continue;
			}
			ww = text_width(st, t->text + i, word_end - i);
			w = ww + text_width(st, t->text + word_end,
				j - word_end);
		}
		if (s->pen + ww > s->lr + 0.01f && wrap && break_anywhere(st) &&
		    word_end > i) {
			split_word(s, t, i, word_end);
			i = word_end;
			if (j > word_end)
				add_text(s, t, (unsigned)i, (unsigned)(j - i),
					text_width(st, t->text + i, j - i));
			i = j;
			can = wrap;
			continue;
		}
		add_text(s, t, (unsigned)i, (unsigned)(j - i), w);
		if (word_end > i || mode == 'p')
			s->content = 1;
		/* after spaces, or where the piece ended in a word */
		can = wrap && (j > word_end || j < n);
		i = j;
	}
	if (n > from)
		s->can_break = can;
	return 0;
}

static void place_marker(struct ls *s, struct box *m)
{
	struct box *t = m->first;
	struct frag *f;
	float w;
	int prev = 1;

	if (!t || t->type != B_TEXT)
		return;
	if (!t->ws_done)
		process_text(t, &prev);
	w = text_width(t->style, t->text, t->len);
	f = new_frag(s->b, F_TEXT, t);
	f->len = (unsigned)t->len;
	f->x = s->lx - w;
	f->w = w;
}

float layout_inline(struct box *b, struct bfc *f, float x, float y, float w,
	float cbh)
{
	struct items it = { NULL, 0, 0 };
	struct ls s;
	struct fontm m;
	size_t resume = 0;
	int i;

	collect(b, &it);
	process_items(&it);
	memset(&s, 0, sizeof(s));
	s.b = b;
	s.f = f;
	s.x0 = x;
	s.w0 = w;
	s.y = y;
	s.cbh = cbh;
	s.first = 1;
	font_metrics(b->style, &m);
	s.strut_h = line_height(b->style, &m);
	free(b->lines);
	free(b->frags);
	b->lines = NULL;
	b->frags = NULL;
	b->nlines = b->nfrags = b->capfrags = 0;
	edges_at(&s);
	for (i = 0; i < it.n; i++) {
		struct box *c = it.v[i].box;
		size_t from = resume;

		resume = 0;
		switch (it.v[i].kind) {
		case I_TEXT:
			if (place_text(&s, c, i, from)) {
				i = s.snap.item - 1;
				resume = s.snap.off;
			}
			break;
		case I_OPEN:
			box_edges(c, w);
			if (s.nopen < 64) {
				s.open[s.nopen].box = c;
				s.open[s.nopen].x = s.pen;
				s.nopen++;
			}
			s.pen += c->m[3] + c->b[3] + c->p[3];
			if (c->m[3] + c->b[3] + c->p[3] > 0)
				s.content = 1;
			break;
		case I_CLOSE: {
			struct frag *fr;
			float e = c->p[1] + c->b[1] + c->m[1];

			need(&s, e, 0);
			s.pen += e;
			if (e > 0 || (!c->first && c->b[3] + c->p[3] > 0))
				s.content = 1;
			if (s.nopen && s.open[s.nopen - 1].box == c) {
				fr = new_frag(b, F_INLINE, c);
				fr->x = s.open[s.nopen - 1].x;
				fr->w = s.pen - fr->x;
				s.nopen--;
			}
			break;
		}
		case I_ATOMIC: {
			struct frag *fr;
			float mw;
			/* a line breaks before and after it, unless its
			 * parent does not wrap */
			int wraps = !c->parent || !c->parent->style ||
				!nowrap(c->parent->style);
			int can = wraps || s.can_break;

			layout_atomic(c, w, cbh);
			mw = c->w + c->p[1] + c->p[3] + c->b[1] + c->b[3] +
				c->m[1] + c->m[3];
			if (can && s.content) {
				snapshot(&s, i, 0);
			} else if (s.content && s.pen + mw > s.lr + 0.01f &&
			    s.snap.valid) {
				rewind_line(&s);
				i = s.snap.item - 1;
				resume = s.snap.off;
				break;
			}
			need(&s, mw, can || !s.content);
			s.can_break = wraps;
			fr = new_frag(b, F_ATOMIC, c);
			fr->x = s.pen;
			fr->w = mw;
			fr->h = c->h + c->p[0] + c->p[2] + c->b[0] + c->b[2] +
				c->m[0] + c->m[2];
			/* baseline from the margin box top (it is at 0): a
			 * flex or grid container's first baseline, else the
			 * bottom of its border box; an inline-block's last,
			 * at any depth, when its overflow is visible */
			fr->baseline = -1e30f;
			if (c->type == B_ATOMIC && is_flexgrid(c))
				fr->baseline = box_baseline(c, 0);
			else if (c->type == B_ATOMIC &&
				 kw(c->style, P_OVERFLOW_Y, "visible"))
				fr->baseline = box_baseline(c, 1);
			if (fr->baseline < -1e29f)
				fr->baseline = is_flexgrid(c) ?
					fr->h - c->m[2] : fr->h;
			s.pen += mw;
			s.content = 1;
			break;
		}
		case I_BREAK:
			finish_line(&s, 1, 1);
			break;
		case I_FLOAT: {
			float mn, mx;

			s.snap.valid = 0;	/* placed once: no going back */
			box_sizes(c, &mn, &mx);
			/* not above a float that waits for the next line: a
			 * float is never higher than one before it in the
			 * source (CSS 2 9.5.1, rule 5) */
			if (!s.npending && (!s.content || s.pen + mx <= s.lr)) {
				float old = s.lx, pen = s.pen;

				place_float(c, f, s.y, x, x + w, w, cbh);
				edges_at(&s);
				s.pen = pen + s.lx - old;
				if (s.lx != old) {
					/* a new left float pushes the line */
					int k;

					for (k = s.start; k < b->nfrags; k++)
						b->frags[k].x += s.lx - old;
					for (k = 0; k < s.nopen; k++)
						s.open[k].x += s.lx - old;
				}
			} else {
				if (s.npending == s.cappending) {
					s.cappending = s.cappending ?
						s.cappending * 2 : 8;
					s.pending = xrealloc(s.pending,
						(size_t)s.cappending *
						sizeof(*s.pending));
				}
				s.pending[s.npending++] = c;
			}
			break;
		}
		case I_ABS:
			box_edges(c, w);
			abs_static(c, s.pen, s.y);
			break;
		case I_MARKER:
			place_marker(&s, c);
			break;
		}
	}
	if (s.content || b->nfrags > s.start)
		finish_line(&s, 0, 1);
	place_pending(&s);
	free(s.pending);
	free(it.v);
	return b->nlines ? s.y - y : 0;
}

/* Intrinsic widths of an inline formatting context. */
void inline_sizes(struct box *b, float *mn, float *mx)
{
	struct items it = { NULL, 0, 0 };
	float line = 0, run = 0, cmin, cmax;
	int i, can = 0;

	collect(b, &it);
	process_items(&it);
	*mn = *mx = 0;
	for (i = 0; i < it.n; i++) {
		struct box *c = it.v[i].box;

		switch (it.v[i].kind) {
		case I_TEXT: {
			const struct style *st = c->style;
			int wrap = !nowrap(st);
			size_t k = 0, j, e;

			while (k < c->len) {
				if (c->text[k] == '\n') {
					if (line > *mx)
						*mx = line;
					if (run > *mn)
						*mn = run;
					line = run = 0;
					can = 0;
					k++;
					continue;
				}
				if (c->text[k] == '\t') {
					float tw = tab_width(st, line);

					line += tw;
					if (!wrap)
						run += tw;
					can = wrap;
					k++;
					continue;
				}
				if (wrap) {
					e = piece_end(c->text, k, c->len);
				} else {
					for (e = k; e < c->len &&
					     c->text[e] != '\n' &&
					     c->text[e] != '\t'; e++)
						;
				}
				for (j = e; j < c->len && c->text[j] == ' '; j++)
					;
				/* what holds together across inline boxes is
				 * one run: the min-content width is the widest */
				if (can && e > k) {
					if (run > *mn)
						*mn = run;
					run = 0;
				}
				run += text_width(st, c->text + k, e - k);
				line += text_width(st, c->text + k, j - k);
				can = wrap && (j > e || j < c->len);
				k = j;
			}
			break;
		}
		case I_OPEN:
		case I_CLOSE:
			box_edges(c, 0);
			cmax = it.v[i].kind == I_OPEN ?
				c->m[3] + c->b[3] + c->p[3] :
				c->m[1] + c->b[1] + c->p[1];
			line += cmax;
			run += cmax;
			break;
		case I_ATOMIC: {
			int wraps = !c->parent || !c->parent->style ||
				!nowrap(c->parent->style);

			box_sizes(c, &cmin, &cmax);
			if (wraps || can) {
				if (run > *mn)
					*mn = run;
				run = 0;
			}
			run += cmin;
			line += cmax;
			can = wraps;
			break;
		}
		case I_FLOAT:
			box_sizes(c, &cmin, &cmax);
			if (cmin > *mn)
				*mn = cmin;
			line += cmax;
			break;
		case I_BREAK:
			if (line > *mx)
				*mx = line;
			if (run > *mn)
				*mn = run;
			line = run = 0;
			can = 0;
			break;
		}
	}
	if (line > *mx)
		*mx = line;
	if (run > *mn)
		*mn = run;
	free(it.v);
}
