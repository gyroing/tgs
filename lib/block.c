/*
 * Block layout: normal flow with margin collapsing (CSS 2 8.3.1, 10.3,
 * 10.6), floats (9.5), relative and absolute positioning (9.3, 10.3.7).
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "layout.h"

/* Used values */

float len_val(const struct cval *v, float ref)
{
	if (v->u.len.calc)
		return calc_eval(v->u.len.calc, ref);
	return v->u.len.px + v->u.len.pct * ref / 100;
}

int is_auto(const struct style *st, int prop)
{
	return st->v[prop].kw != 0;	/* auto, none, *-content... */
}

static int is_pct(const struct style *st, int prop)
{
	const struct cval *v = &st->v[prop];

	return !v->kw && (v->u.len.pct != 0 || v->u.len.calc);
}

/* Floats of a block formatting context, page coordinates. */
struct flt {
	float x, y, w, h;	/* margin box */
	int left;
};

struct bfc {
	struct flt *v;
	int n, cap;
};

float bfc_left(const struct bfc *f, float y, float h, float x0)
{
	int i;

	for (i = 0; f && i < f->n; i++) {
		const struct flt *t = &f->v[i];

		if (t->left && t->y < y + (h > 0 ? h : 0.01f) &&
		    t->y + t->h > y && t->x + t->w > x0)
			x0 = t->x + t->w;
	}
	return x0;
}

float bfc_right(const struct bfc *f, float y, float h, float x1)
{
	int i;

	for (i = 0; f && i < f->n; i++) {
		const struct flt *t = &f->v[i];

		if (!t->left && t->y < y + (h > 0 ? h : 0.01f) &&
		    t->y + t->h > y && t->x < x1)
			x1 = t->x;
	}
	return x1;
}

/* The first float bottom below y, or y if none. */
float bfc_next(const struct bfc *f, float y)
{
	float next = 1e30f;
	int i;

	for (i = 0; f && i < f->n; i++)
		if (f->v[i].y + f->v[i].h > y && f->v[i].y + f->v[i].h < next)
			next = f->v[i].y + f->v[i].h;
	return next < 1e30f ? next : y;
}

/* Bottom of the floats on a side ('l', 'r' or 'b'oth). */
static float bfc_clear(const struct bfc *f, int side)
{
	float y = -1e30f;
	int i;

	for (i = 0; f && i < f->n; i++)
		if ((side == 'b' || (side == 'l') == f->v[i].left) &&
		    f->v[i].y + f->v[i].h > y)
			y = f->v[i].y + f->v[i].h;
	return y;
}

static float bfc_bottom(const struct bfc *f)
{
	return bfc_clear(f, 'b');
}

/* Absolutely positioned boxes, laid out once their parent's is done. */
static struct {
	struct layout *l;
	struct box **abs;
	int nabs, cap;
	unsigned pass;		/* this layout_root(), for abs_pass */
	int trial;		/* in a table's trial layouts (sizes) */
	struct box *measured;	/* box_content_height(): its height
				 * property is not used */
	unsigned pct;		/* percentage heights met, resolved or not */
	/* the static positions those met, as they were before */
	struct saved {
		struct box *b;
		float sx, sy;
	} *saved;
	int nsaved, capsaved;
	/* every abs_add(), twice when laid out twice: what a box held */
	struct box **log;
	int nlog, caplog;
} g;

static void abs_add(struct box *b);

/* An absolute box's static position, the last one when its flow is
 * laid out more than once (measures): it is laid out once, after */
void abs_static(struct box *b, float x, float y)
{
	if (g.trial) {
		/* a table measured: its real layout is another time, the
		 * static position comes back after */
		if (g.nsaved == g.capsaved) {
			g.capsaved = g.capsaved ? g.capsaved * 2 : 16;
			g.saved = xrealloc(g.saved, (size_t)g.capsaved *
				sizeof(*g.saved));
		}
		g.saved[g.nsaved].b = b;
		g.saved[g.nsaved].sx = b->sx;
		g.saved[g.nsaved++].sy = b->sy;
		return;
	}
	b->x = b->sx = x;
	b->y = b->sy = y;
	b->sw = -1;
	b->area = 0;
	abs_add(b);
}

/* Flex and grid, once their size is known: the static position
 * rectangle of an absolute child (its abs_static() came first) and
 * its alignment in it (CSS Align 3, 'f' 'c' or 'e' per axis). */
void abs_rect(struct box *b, float x, float y, float w, float h, int ax,
	int ay)
{
	if (g.trial)
		return;
	b->sx = x;
	b->sy = y;
	b->sw = w;
	b->sh = h;
	b->salign[0] = (unsigned char)ax;
	b->salign[1] = (unsigned char)ay;
}

/* A grid area, padding box coordinates of the page: the containing
 * block when the grid container is (CSS Grid 1, 9.1) */
void abs_area(struct box *b, float x, float y, float w, float h)
{
	if (g.trial)
		return;
	b->area = 1;
	b->ax = x;
	b->ay = y;
	b->aw = w;
	b->ah = h;
}

static void abs_add(struct box *b)
{
	if (g.nlog == g.caplog) {
		g.caplog = g.caplog ? g.caplog * 2 : 16;
		g.log = xrealloc(g.log, (size_t)g.caplog * sizeof(*g.log));
	}
	g.log[g.nlog++] = b;
	if (b->abs_pass == g.pass)
		return;
	b->abs_pass = g.pass;
	if (g.nabs == g.cap) {
		g.cap = g.cap ? g.cap * 2 : 16;
		g.abs = xrealloc(g.abs, (size_t)g.cap * sizeof(*g.abs));
	}
	g.abs[g.nabs++] = b;
}

static void move(struct box *b, float dx, float dy, int root)
{
	struct box *c;
	int i;

	b->x += dx;
	b->y += dy;
	b->lx += dx;
	b->ly += dy;
	if (!root) {
		/* a static position is in the parent's flow: the box
		 * placed itself does not move it, its ancestors do */
		b->sx += dx;
		b->sy += dy;
		b->ax += dx;
		b->ay += dy;
	}
	for (i = 0; i < b->nlines; i++) {
		b->lines[i].x += dx;
		b->lines[i].y += dy;
		b->lines[i].baseline += dy;
	}
	for (i = 0; i < b->nfrags; i++) {
		b->frags[i].x += dx;
		b->frags[i].y += dy;
		b->frags[i].baseline += dy;
	}
	b->baseline += dy;
	b->last_baseline += dy;
	for (c = b->first; c; c = c->next)
		move(c, dx, dy, 0);
}

void translate(struct box *b, float dx, float dy)
{
	move(b, dx, dy, 1);
}

void translate_flow(struct box *b, float dx, float dy)
{
	move(b, dx, dy, 0);
}

/* Margins, borders and paddings: percentages refer to the width. */
static void edges(struct box *b, float cbw)
{
	static const int bw[4] = { P_BORDER_TOP_WIDTH, P_BORDER_RIGHT_WIDTH,
		P_BORDER_BOTTOM_WIDTH, P_BORDER_LEFT_WIDTH };
	static const int pd[4] = { P_PADDING_TOP, P_PADDING_RIGHT,
		P_PADDING_BOTTOM, P_PADDING_LEFT };
	static const int mg[4] = { P_MARGIN_TOP, P_MARGIN_RIGHT,
		P_MARGIN_BOTTOM, P_MARGIN_LEFT };
	const struct style *st = b->style;
	int i;

	for (i = 0; i < 4; i++) {
		/* snapped as a border width (CSS Values 4): whole pixels,
		 * one at least */
		b->b[i] = st->v[bw[i]].u.len.px;
		if (b->b[i] > 0)
			b->b[i] = b->b[i] < 1 ? 1 : floorf(b->b[i]);
		b->p[i] = len_val(&st->v[pd[i]], cbw);
		if (b->p[i] < 0)	/* a calc() below 0: lwn.net's column */
			b->p[i] = 0;
		b->m[i] = is_auto(st, mg[i]) ? 0 : len_val(&st->v[mg[i]], cbw);
	}
	if (b->type == B_INLINE || b->type == B_TEXT || b->type == B_BREAK) {
		/* vertical margins of inline boxes do not apply */
		b->m[0] = b->m[2] = 0;
	}
}

void box_edges(struct box *b, float cbw)
{
	edges(b, cbw);
}

static float hedges(const struct box *b)
{
	return b->b[1] + b->b[3] + b->p[1] + b->p[3];
}

static float vedges(const struct box *b)
{
	return b->b[0] + b->b[2] + b->p[0] + b->p[2];
}

static int border_box(const struct style *st)
{
	return kw(st, P_BOX_SIZING, "border-box");
}

/* A width property as a content width, or -1 for auto. */
static float spec_width(const struct box *b, int prop, float cbw)
{
	const struct style *st = b->style;
	float w;

	if (is_auto(st, prop))
		return -1;
	if (cbw < 0 && is_pct(st, prop))
		return -1;
	w = len_val(&st->v[prop], cbw);
	if (border_box(st))
		w -= hedges(b);
	return w < 0 ? 0 : w;
}

/* Heights: percentages need a definite containing block height. */
static float spec_height(const struct box *b, int prop, float cbh)
{
	const struct style *st = b->style;
	float h;

	if (is_auto(st, prop))
		return -1;
	if (is_pct(st, prop)) {
		g.pct++;
		if (cbh < 0)
			return -1;
	}
	h = len_val(&st->v[prop], cbh);
	if (border_box(st))
		h -= vedges(b);
	return h < 0 ? 0 : h;
}

static float clamp_w(const struct box *b, float w, float cbw)
{
	float mx = spec_width(b, P_MAX_WIDTH, cbw);
	float mn = spec_width(b, P_MIN_WIDTH, cbw);

	if (mx >= 0 && w > mx)
		w = mx;
	if (mn >= 0 && w < mn)
		w = mn;
	return w;
}

static float clamp_h(const struct box *b, float h, float cbh)
{
	float mx = spec_height(b, P_MAX_HEIGHT, cbh);
	float mn = spec_height(b, P_MIN_HEIGHT, cbh);

	if (mx >= 0 && h > mx)
		h = mx;
	if (mn >= 0 && h < mn)
		h = mn;
	return h;
}

static int establishes_bfc(const struct box *b)
{
	const struct style *st = b->style;

	return (b->flags & (BF_BFC | BF_FLOAT | BF_ABS)) || b->role ||
		b->type == B_ATOMIC || !kw(st, P_OVERFLOW_X, "visible") ||
		!kw(st, P_OVERFLOW_Y, "visible") ||
		kw(st, P_DISPLAY, "flow-root") || kw(st, P_DISPLAY, "flex") ||
		kw(st, P_DISPLAY, "grid") || kw(st, P_DISPLAY, "table") ||
		kw(st, P_DISPLAY, "table-cell") ||
		kw(st, P_DISPLAY, "table-caption");
}

/* Intrinsic sizes (CSS Sizing 3): content widths, then outer. */

static int has_ratio(const struct box *b);
static float ratio_of(const struct box *b, int *own);
static float ratio_w(const struct box *b, float h);
static float ratio_width(const struct box *b, float cbh);

void content_sizes(struct box *b, float *mn, float *mx)
{
	float w, cmin, cmax;
	struct box *c;

	edges(b, 0);
	if (b->sized) {
		*mn = b->cmin;
		*mx = b->cmax;
		return;
	}
	if (b->type == B_REPLACED) {
		float h = spec_height(b, P_HEIGHT, -1);

		w = spec_width(b, P_WIDTH, -1);
		/* width auto, a height given: through the ratio (a 256 px
		 * SVG logo at height: 28px is 28 wide, not 256) */
		if (w < 0 && h >= 0 && ratio_of(b, NULL) > 0)
			w = ratio_w(b, clamp_h(b, h, -1));
		*mn = *mx = w >= 0 ? w : b->iw > 0 ? b->iw : 0;
		/* compressible (CSS Sizing 3, 5.2.2): a percentage width
		 * or max-width makes its min-content contribution 0
		 * (debian.org's 512 px icons, max-width: 96%, put its two
		 * columns one under the other) */
		if (is_pct(b->style, P_WIDTH) || is_pct(b->style, P_MAX_WIDTH))
			*mn = 0;
		return;
	}
	/* a cell's width is a wish its content may exceed: the table's
	 * layout weighs both (column_sizes()), so its content's sizes */
	w = b->role == R_CELL ? -1 : spec_width(b, P_WIDTH, -1);
	if (w < 0)
		w = ratio_width(b, -1);
	if (w >= 0) {
		*mn = *mx = w;
		return;
	}
	*mn = *mx = 0;
	if (b->role == R_TABLE) {
		int mark = g.nsaved;

		g.trial++;
		layout_table(b, 0);
		*mn = b->w;
		layout_table(b, 1e7f);
		*mx = b->w;
		g.trial--;
		while (g.nsaved > mark) {
			struct saved *v = &g.saved[--g.nsaved];

			v->b->sx = v->sx;
			v->b->sy = v->sy;
		}
		/* its geometry is the trials' now: whatever holds it is
		 * laid out again, not moved */
		for (c = b; c; c = c->parent)
			c->lok = 0;
		b->cmin = *mn;
		b->cmax = *mx;
		b->sized = 1;
		return;
	}
	if (is_flexgrid(b)) {
		if (kw(b->style, P_DISPLAY, "flex") ||
		    kw(b->style, P_DISPLAY, "inline-flex"))
			flex_sizes(b, mn, mx);
		else
			grid_sizes(b, mn, mx);
	} else if (b->flags & BF_INLINE_KIDS) {
		inline_sizes(b, mn, mx);
	} else {
		/* floats in a row sit side by side: their max-content
		 * widths add up until one clears them (two floated columns
		 * and a clearfix in a shrink-to-fit box were one under the
		 * other); not with the blocks beside them, as Firefox */
		float fl = 0;

		for (c = b->first; c; c = c->next) {
			if (c->flags & BF_ABS)
				continue;
			box_sizes(c, &cmin, &cmax);
			if (cmin > *mn)
				*mn = cmin;
			if (!kw(c->style, P_CLEAR, "none"))
				fl = 0;
			if (c->flags & BF_FLOAT) {
				fl += cmax;
				cmax = fl;
			}
			if (cmax > *mx)
				*mx = cmax;
		}
	}
	*mn = clamp_w(b, *mn, -1);
	*mx = clamp_w(b, *mx, -1);
	b->cmin = *mn;
	b->cmax = *mx;
	b->sized = 1;
}

/* Margin box intrinsic widths (percentages count as zero). */
void box_sizes(struct box *b, float *mn, float *mx)
{
	float e;

	content_sizes(b, mn, mx);
	if (b->type == B_REPLACED) {
		/* what it gives its container is within its min-width and
		 * max-width (a button of min-width: 40px counted for its 17
		 * px of text: the float around it was too narrow, its last
		 * word on a line of its own); its content size is not: a
		 * flex base size ignores them */
		*mn = clamp_w(b, *mn, -1);
		*mx = clamp_w(b, *mx, -1);
	}
	e = hedges(b) + b->m[1] + b->m[3];
	*mn += e;
	*mx += e;
}

/* min(max(min-content, available), max-content) */
static float shrink_to_fit(struct box *b, float avail)
{
	float mn, mx;

	content_sizes(b, &mn, &mx);
	if (avail < mn)
		avail = mn;
	return avail < mx ? avail : mx;
}

/* A width given as min-content, max-content or fit-content (in avail),
 * or -1 */
static float keyword_width(struct box *b, float avail)
{
	const struct style *st = b->style;
	float mn, mx;

	if (!is_auto(st, P_WIDTH) || kw(st, P_WIDTH, "auto"))
		return -1;
	if (kw(st, P_WIDTH, "fit-content"))
		return shrink_to_fit(b, avail);
	content_sizes(b, &mn, &mx);
	return kw(st, P_WIDTH, "min-content") ? mn : mx;
}

/* Margin collapsing */

struct strut {
	float pos, neg;
};

static void strut_add(struct strut *s, float m)
{
	if (m > s->pos)
		s->pos = m;
	if (m < s->neg)
		s->neg = m;
}

static float strut_val(const struct strut *s)
{
	return s->pos + s->neg;
}

static float layout_flow(struct box *b, struct bfc *f, float y,
	struct strut *s, float cbh);

/*
 * The content of a block container whose x, w and edges are set.
 * y is the flow position of its content top, before the margins in s
 * when collapse_top. Sets b->y and returns the content height. On
 * return s holds the margins still pending at the bottom.
 */
/* -webkit-line-clamp: the lines b keeps, when it has more, else 0.
 * The old WebKit box, vertical, is a flow-root (cascade.c fixups()) */
int line_clamp(const struct box *b)
{
	const struct cval *lc = b->style ?
		&b->style->v[P_WEBKIT_LINE_CLAMP] : NULL;

	if (lc && !lc->kw && lc->u.num >= 1 && b->nlines > lc->u.num &&
	    (b->flags & BF_INLINE_KIDS) &&
	    kw(b->style, P_DISPLAY, "flow-root") &&
	    (kw(b->style, P_WEBKIT_BOX_ORIENT, "vertical") ||
	    kw(b->style, P_WEBKIT_BOX_ORIENT, "block-axis")))
		return (int)lc->u.num;
	return 0;
}

static float layout_contents(struct box *b, struct bfc *f, float y,
	struct strut *s, int collapse_top, float cbh)
{
	struct box *c;
	float end, h;

	if (is_flexgrid(b)) {
		b->y = y;
		return kw(b->style, P_DISPLAY, "flex") ||
			kw(b->style, P_DISPLAY, "inline-flex") ?
			layout_flex(b, cbh) : layout_grid(b, cbh);
	}
	if (b->flags & BF_INLINE_KIDS) {
		float top = collapse_top ? y + strut_val(s) : y;
		int n;

		b->y = top;
		h = layout_inline(b, f, b->x, top, b->w, cbh);
		if (b->nlines && collapse_top)
			s->pos = s->neg = 0;
		/* -webkit-line-clamp: the first lines only (the others
		 * overflow, clipped by its overflow: hidden) */
		if ((n = line_clamp(b))) {
			const struct line *ln = &b->lines[n - 1];

			h = ln->y + ln->h - top;
		}
		return h;
	}
	if (!collapse_top) {
		b->y = y;
		end = layout_flow(b, f, y, s, cbh);
		return end - y;
	}
	end = layout_flow(b, f, y, s, cbh);
	/* the content top is where the first in-flow child landed */
	for (c = b->first; c; c = c->next)
		if (!(c->flags & (BF_FLOAT | BF_ABS)))
			break;
	if (c && (c->h || c->nlines || vedges(c))) {
		float dx, dy;

		/* where it landed in the flow: before position: relative */
		rel_offset(c, b->w, &dx, &dy);
		b->y = c->y - dy - c->p[0] - c->b[0];
		return end - b->y;
	}
	b->y = y + strut_val(s);	/* empty: margins go through */
	return end > b->y ? end - b->y : 0;
}

/* Lay out a box laid out alone at (x, y): floats, inline-blocks, abs. */
void layout_alone(struct box *b, float x, float y, float w,
	float cbh, float defh);

static void rel_position(const struct box *b, float cbw, float *dx,
	float *dy);

static float tr_expr_sum(const char **sp, const struct box *b, float ref);

static void tr_ws(const char **sp)
{
	while (**sp == ' ' || **sp == '\t' || **sp == '\n' || **sp == '\r')
		(*sp)++;
}

static float tr_expr_atom(const char **sp, const struct box *b, float ref)
{
	const char *s;
	char *e;
	float v;

	tr_ws(sp);
	s = *sp;
	if (*s == '+') { (*sp)++; return tr_expr_atom(sp, b, ref); }
	if (*s == '-') { (*sp)++; return -tr_expr_atom(sp, b, ref); }
	if (*s == '(') {
		(*sp)++;
		v = tr_expr_sum(sp, b, ref);
		tr_ws(sp);
		if (**sp == ')') (*sp)++;
		return v;
	}
	if (!strncmp(s, "calc(", 5)) {
		*sp = s + 5;
		v = tr_expr_sum(sp, b, ref);
		tr_ws(sp);
		if (**sp == ')') (*sp)++;
		return v;
	}
	if (!strncmp(s, "min(", 4) || !strncmp(s, "max(", 4)) {
		int is_max = s[1] == 'a';
		*sp = s + 4;
		v = tr_expr_sum(sp, b, ref);
		for (;;) {
			tr_ws(sp);
			if (**sp != ',') break;
			(*sp)++;
			float v2 = tr_expr_sum(sp, b, ref);
			if (is_max ? (v2 > v) : (v2 < v)) v = v2;
		}
		if (**sp == ')') (*sp)++;
		return v;
	}
	if (!strncmp(s, "clamp(", 6)) {
		float lo, hi;
		*sp = s + 6;
		lo = tr_expr_sum(sp, b, ref); tr_ws(sp); if (**sp == ',') (*sp)++;
		v = tr_expr_sum(sp, b, ref);  tr_ws(sp); if (**sp == ',') (*sp)++;
		hi = tr_expr_sum(sp, b, ref); tr_ws(sp); if (**sp == ')') (*sp)++;
		return v < lo ? lo : (v > hi ? hi : v);
	}
	v = strtof(s, &e);
	if (e == s)
		return 0;
	if (*e == '%') {
		v = v * ref / 100.0f;
		e++;
	} else if (!strncmp(e, "vmin", 4)) {
		float vw = doc_vw(), vh = doc_vh();
		v = v * (vw < vh ? vw : vh) / 100.0f;
		e += 4;
	} else if (!strncmp(e, "vmax", 4)) {
		float vw = doc_vw(), vh = doc_vh();
		v = v * (vw > vh ? vw : vh) / 100.0f;
		e += 4;
	} else if (!strncmp(e, "vw", 2)) {
		v = v * doc_vw() / 100.0f;
		e += 2;
	} else if (!strncmp(e, "vh", 2)) {
		v = v * doc_vh() / 100.0f;
		e += 2;
	} else if (!strncmp(e, "px", 2)) {
		v *= doc_zoom();
		e += 2;
	} else if (!strncmp(e, "rem", 3)) {
		v *= 16 * doc_zoom();
		e += 3;
	} else if (!strncmp(e, "em", 2)) {
		v *= b->style->v[P_FONT_SIZE].u.len.px;
		e += 2;
	}
	*sp = e;
	return v;
}

static float tr_expr_prod(const char **sp, const struct box *b, float ref)
{
	float v = tr_expr_atom(sp, b, ref);
	for (;;) {
		char op;
		tr_ws(sp);
		op = **sp;
		if (op != '*' && op != '/') break;
		(*sp)++;
		float r = tr_expr_atom(sp, b, ref);
		if (op == '*') v *= r;
		else if (r != 0) v /= r;
	}
	return v;
}

static float tr_expr_sum(const char **sp, const struct box *b, float ref)
{
	float v = tr_expr_prod(sp, b, ref);
	for (;;) {
		char op;
		tr_ws(sp);
		op = **sp;
		if (op != '+' && op != '-') break;
		(*sp)++;
		float r = tr_expr_prod(sp, b, ref);
		v = (op == '+') ? (v + r) : (v - r);
	}
	return v;
}

/* A length of a transform function: px, em, rem, vw, vh, %, calc() */
static float tr_len(const char **sp, const struct box *b, float ref)
{
	tr_ws(sp);
	if (!strncmp(*sp, "calc(", 5) || !strncmp(*sp, "min(", 4) ||
	    !strncmp(*sp, "max(", 4) || !strncmp(*sp, "clamp(", 6))
		return tr_expr_atom(sp, b, ref);
	return tr_expr_atom(sp, b, ref);
}

/* The numbers of a matrix() or matrix3d(), n at most */
static int tr_numbers(const char *s, float *v, int n)
{
	int k = 0;
	char *e;

	while (k < n && *s && *s != ')') {
		while (*s == ' ' || *s == ',')
			s++;
		v[k] = strtof(s, &e);
		if (e == s)
			break;
		s = e;
		k++;
	}
	return k;
}

/* a := a x b, 2D affine matrices (a b c d e f as CSS writes them) */
static void mat_mul(float *a, const float *b)
{
	float r[6];

	r[0] = a[0] * b[0] + a[2] * b[1];
	r[1] = a[1] * b[0] + a[3] * b[1];
	r[2] = a[0] * b[2] + a[2] * b[3];
	r[3] = a[1] * b[2] + a[3] * b[3];
	r[4] = a[0] * b[4] + a[2] * b[5] + a[4];
	r[5] = a[1] * b[4] + a[3] * b[5] + a[5];
	memcpy(a, r, sizeof(r));
}

/* An angle: deg, rad, turn, grad; a bare number is degrees */
static float tr_angle(const char **sp)
{
	char *e;
	float v = strtof(*sp, &e);

	if (e == *sp)
		return 0;
	if (!strncmp(e, "rad", 3))
		v = v * 180 / 3.14159265f;
	else if (!strncmp(e, "turn", 4))
		v *= 360;
	else if (!strncmp(e, "grad", 4))
		v *= 0.9f;
	while (*e >= 'a' && *e <= 'z')
		e++;
	*sp = e;
	return v * 3.14159265f / 180;
}

static void tr_skip(const char **sp)
{
	while (**sp == ' ' || **sp == ',')
		(*sp)++;
}

/*
 * The transform of b (CSS Transforms 1 and 2): translate, rotate and
 * scale, then the functions of transform, as a matrix in page pixels
 * without its origin. Returns 0 for none, 1 for a translation alone
 * (the layout moves the box: m[4], m[5]), 2 for anything else (the box
 * stays where it is laid out and is painted through the matrix,
 * paint.c). The 3D functions keep their 2D part.
 */
static int is_none(const char *s)
{
	return !s || (s[0] == 'n' && s[1] == 'o' && s[2] == 'n' &&
		s[3] == 'e' && !s[4]);
}

int box_transform(const struct box *b, float *m)
{
	const struct style *st = b->style;
	const char *s;
	float bw, bh, t[6], v[16];
	int kind = 0;

	m[0] = m[3] = 1;
	m[1] = m[2] = m[4] = m[5] = 0;
	if (!st || b->type == B_INLINE || b->type == B_TEXT)
		return 0;
	if (is_none(st->v[P_TRANSFORM].u.str) &&
	    is_none(st->v[P_TRANSLATE].u.str) &&
	    is_none(st->v[P_ROTATE].u.str) &&
	    is_none(st->v[P_SCALE].u.str))
		return 0;
	bw = b->w + hedges(b);
	bh = b->h + vedges(b);
	s = st->v[P_TRANSLATE].u.str;
	if (!is_none(s)) {
		m[4] = tr_len(&s, b, bw);
		tr_skip(&s);
		if (*s)
			m[5] = tr_len(&s, b, bh);
		kind = 1;
	}
	s = st->v[P_ROTATE].u.str;
	if (!is_none(s)) {
		float a;

		/* `x 90deg`, `1 0 0 90deg`: not in the plane, left out */
		while (*s == ' ')
			s++;
		if ((*s >= '0' && *s <= '9') || *s == '-' || *s == '.' ||
		    *s == 'z') {
			if (*s == 'z')
				s++;
			tr_skip(&s);
			a = tr_angle(&s);
			tr_skip(&s);
			if (!*s) {
				t[0] = t[3] = cosf(a);
				t[1] = sinf(a);
				t[2] = -t[1];
				t[4] = t[5] = 0;
				mat_mul(m, t);
				kind = 2;
			}
		}
	}
	s = st->v[P_SCALE].u.str;
	if (!is_none(s)) {
		char *e;

		t[0] = strtof(s, &e);
		if (e != s) {
			if (*e == '%')
				t[0] /= 100, e++;
			s = e;
			tr_skip(&s);
			t[3] = *s ? strtof(s, &e) : t[0];
			if (*s && *e == '%')
				t[3] /= 100;
			t[1] = t[2] = t[4] = t[5] = 0;
			mat_mul(m, t);
			kind = 2;
		}
	}
	s = st->v[P_TRANSFORM].u.str;
	if (is_none(s))
		return kind;
	while (*s) {
		const char *name = s, *a;
		size_t n;
		int k = 2;

		while (*s && *s != '(')
			s++;
		if (!*s)
			break;
		while (name < s && (*name == ' ' || *name == ','))
			name++;
		n = (size_t)(s - name);
		a = ++s;
		tr_skip(&a);
		t[0] = t[3] = 1;
		t[1] = t[2] = t[4] = t[5] = 0;
#define IS(x) (n == sizeof(x) - 1 && !strncmp(name, x, n))
		if (IS("translate") || IS("translate3d")) {
			t[4] = tr_len(&a, b, bw);
			tr_skip(&a);
			if (*a != ')')
				t[5] = tr_len(&a, b, bh);
			k = 1;
		} else if (IS("translateX")) {
			t[4] = tr_len(&a, b, bw);
			k = 1;
		} else if (IS("translateY")) {
			t[5] = tr_len(&a, b, bh);
			k = 1;
		} else if (IS("translateZ") || IS("perspective")) {
			k = 1;
		} else if (IS("scale") || IS("scale3d")) {
			if (tr_numbers(a, v, 2) >= 1) {
				t[0] = v[0];
				t[3] = tr_numbers(a, v, 2) == 2 ? v[1] : v[0];
			}
		} else if (IS("scaleX")) {
			if (tr_numbers(a, v, 1) == 1)
				t[0] = v[0];
		} else if (IS("scaleY")) {
			if (tr_numbers(a, v, 1) == 1)
				t[3] = v[0];
		} else if (IS("rotate") || IS("rotateZ")) {
			float r = tr_angle(&a);

			t[0] = t[3] = cosf(r);
			t[1] = sinf(r);
			t[2] = -t[1];
		} else if (IS("skew") || IS("skewX")) {
			t[2] = tanf(tr_angle(&a));
			tr_skip(&a);
			if (IS("skew") && *a != ')')
				t[1] = tanf(tr_angle(&a));
		} else if (IS("skewY")) {
			t[1] = tanf(tr_angle(&a));
		} else if (IS("matrix")) {
			if (tr_numbers(a, v, 6) == 6) {
				memcpy(t, v, 6 * sizeof(*t));
				t[4] *= doc_zoom();
				t[5] *= doc_zoom();
				k = t[0] == 1 && !t[1] && !t[2] && t[3] == 1 ?
					1 : 2;
			}
		} else if (IS("matrix3d")) {
			if (tr_numbers(a, v, 16) == 16) {
				t[0] = v[0];
				t[1] = v[1];
				t[2] = v[4];
				t[3] = v[5];
				t[4] = v[12] * doc_zoom();
				t[5] = v[13] * doc_zoom();
				k = t[0] == 1 && !t[1] && !t[2] && t[3] == 1 ?
					1 : 2;
			}
		} else {
			k = 1;	/* rotateX(), rotate3d()...: out of the plane */
		}
#undef IS
		mat_mul(m, t);
		if (k > kind)
			kind = k;
		{
			int pdepth = 1;
			while (*s && pdepth > 0) {
				if (*s == '(') pdepth++;
				else if (*s == ')') pdepth--;
				s++;
			}
		}
	}
	/* scale(1), rotate(0): nothing to paint through */
	if (kind == 2 && fabsf(m[0] - 1) < 1e-6f && fabsf(m[1]) < 1e-6f &&
	    fabsf(m[2]) < 1e-6f && fabsf(m[3] - 1) < 1e-6f)
		kind = 1;
	return kind;
}

/* What a transform that only moves gives the layout */
static void transform_offset(const struct box *b, float *dx, float *dy)
{
	float m[6];

	*dx = *dy = 0;
	if (box_transform(b, m) == 1) {
		*dx = m[4];
		*dy = m[5];
	}
}

/* Where position: relative and transform move b */
void rel_offset(const struct box *b, float cbw, float *dx, float *dy)
{
	float tx, ty;

	transform_offset(b, &tx, &ty);
	rel_position(b, cbw, dx, dy);
	*dx += tx;
	*dy += ty;
}

/* position: relative and sticky offsets alone */
static void rel_position(const struct box *b, float cbw, float *dx,
	float *dy)
{
	const struct style *st = b->style;

	*dx = *dy = 0;
	if (!kw(st, P_POSITION, "relative") && !kw(st, P_POSITION, "sticky"))
		return;
	if (!is_auto(st, P_LEFT))
		*dx = len_val(&st->v[P_LEFT], cbw);
	else if (!is_auto(st, P_RIGHT))
		*dx = -len_val(&st->v[P_RIGHT], cbw);
	if (!is_auto(st, P_TOP))
		*dy = len_val(&st->v[P_TOP], 0);
	else if (!is_auto(st, P_BOTTOM))
		*dy = -len_val(&st->v[P_BOTTOM], 0);
	if (kw(st, P_POSITION, "sticky"))
		*dx = *dy = 0;	/* laid out as static: stick_apply() moves it */
}

/* Form controls, <audio> and <iframe> have a size, not a ratio: a
 * button given a height keeps its width. */
static int has_ratio(const struct box *b)
{
	const soie_node *n = b->node;
	const char *t;

	if (!n || n->ns != SOIE_NS_HTML)
		return 1;
	if (!strcmp(n->name, "input")) {
		t = soie_element_get_attr(n, "type");
		return t && ascii_ieq(t, "image");
	}
	return strcmp(n->name, "textarea") && strcmp(n->name, "select") &&
		strcmp(n->name, "audio") && strcmp(n->name, "iframe") &&
		strcmp(n->name, "progress") && strcmp(n->name, "meter");
}

/*
 * The preferred aspect ratio (CSS Sizing 4, 5.1), width / height, 0 for
 * none: aspect-ratio, else a replaced box's natural one. `auto 16 / 9`
 * is the natural ratio when the box has one. *own is set when the
 * ratio comes from the property: box-sizing says which box it shapes.
 */
static float ratio_of(const struct box *b, int *own)
{
	const char *s = b->style ? b->style->v[P_ASPECT_RATIO].u.str : NULL;
	float nat = 0, r = 0;
	int autok = 0;

	if (own)
		*own = 0;
	if (b->type == B_REPLACED && b->iw > 0 && b->ih > 0 && has_ratio(b))
		nat = b->iw / b->ih;
	else if (b->type != B_REPLACED && (b->type == B_INLINE || !b->style ||
	    (b->flags & BF_ANON) || b->role))
		return 0;
	while (s && *s) {
		char *end;
		double x, y = 1;

		while (*s == ' ')
			s++;
		if (!strncmp(s, "auto", 4)) {
			autok = 1;
			s += 4;
			continue;
		}
		x = strtod(s, &end);
		if (end == s)
			break;
		s = end;
		while (*s == ' ')
			s++;
		if (*s == '/') {
			y = strtod(s + 1, &end);
			if (end == s + 1)
				break;
			s = end;
		}
		/* a zero or infinite ratio is no ratio (degenerate) */
		if (x > 0 && y > 0 && x / y < 1e6 && y / x < 1e6)
			r = (float)(x / y);
	}
	if (nat > 0 && (autok || r <= 0))
		return nat;
	if (r > 0 && own)
		*own = 1;
	return r;
}

/* The content height its ratio gives a content width, or -1 */
static float ratio_h(const struct box *b, float w)
{
	int own;
	float r = ratio_of(b, &own), h;

	if (r <= 0)
		return -1;
	if (!own || !border_box(b->style))
		return w / r;
	h = (w + hedges(b)) / r - vedges(b);
	return h < 0 ? 0 : h;
}

/* The content width its ratio gives a content height, or -1 */
static float ratio_w(const struct box *b, float h)
{
	int own;
	float r = ratio_of(b, &own), w;

	if (r <= 0)
		return -1;
	if (!own || !border_box(b->style))
		return h * r;
	w = (h + vedges(b)) * r - hedges(b);
	return w < 0 ? 0 : w;
}

/* A box whose ratio gives the height grows with its content all the
 * same (the automatic minimum size), unless it clips or scrolls it */
static int ratio_grows(const struct box *b)
{
	return kw(b->style, P_MIN_HEIGHT, "auto") &&
		kw(b->style, P_OVERFLOW_Y, "visible");
}

/* An automatic width from a definite height through the ratio (boxes
 * that are not replaced), or -1 */
static float ratio_width(const struct box *b, float cbh)
{
	float h;

	if (b->type == B_REPLACED || !kw(b->style, P_WIDTH, "auto"))
		return -1;
	h = spec_height(b, P_HEIGHT, cbh);
	if (h < 0)
		return -1;
	return ratio_w(b, clamp_h(b, h, cbh));
}

/* Replaced elements: CSS 2 10.3.2 and 10.6.2 */
/* Both auto, with a ratio: the min/max table of CSS 2 10.4 */
static void replaced_minmax(struct box *b, float w, float h, float cbw,
	float cbh)
{
	float maxw = spec_width(b, P_MAX_WIDTH, cbw);
	float minw = spec_width(b, P_MIN_WIDTH, cbw);
	float maxh = spec_height(b, P_MAX_HEIGHT, cbh);
	float minh = spec_height(b, P_MIN_HEIGHT, cbh);
	float rw, rh;

	if (minw < 0)
		minw = 0;
	if (minh < 0)
		minh = 0;
	if (maxw < 0)
		maxw = 1e30f;
	if (maxh < 0)
		maxh = 1e30f;
	if (maxw < minw)
		maxw = minw;
	if (maxh < minh)
		maxh = minh;
	if (w > maxw && h > maxh) {
		if (maxw / w <= maxh / h)
			rw = maxw, rh = fmaxf(minh, maxw * h / w);
		else
			rw = fmaxf(minw, maxh * w / h), rh = maxh;
	} else if (w < minw && h < minh) {
		if (minw / w <= minh / h)
			rw = fminf(maxw, minh * w / h), rh = minh;
		else
			rw = minw, rh = fminf(maxh, minw * h / w);
	} else if (w < minw && h > maxh) {
		rw = minw, rh = maxh;
	} else if (w > maxw && h < minh) {
		rw = maxw, rh = minh;
	} else if (w > maxw) {
		rw = maxw, rh = fmaxf(maxw * h / w, minh);
	} else if (w < minw) {
		rw = minw, rh = fminf(minw * h / w, maxh);
	} else if (h > maxh) {
		rw = fmaxf(maxh * w / h, minw), rh = maxh;
	} else if (h < minh) {
		rw = fminf(minh * w / h, maxw), rh = minh;
	} else {
		rw = w, rh = h;
	}
	b->w = rw;
	b->h = rh;
}

static void replaced_size(struct box *b, float cbw, float cbh)
{
	float w = spec_width(b, P_WIDTH, cbw), h = spec_height(b, P_HEIGHT,
		cbh);
	float iw = b->iw > 0 ? b->iw : 0, ih = b->ih > 0 ? b->ih : 0;

	float r = ratio_of(b, NULL);
	int ratio = r > 0;

	if (ratio && w < 0 && h < 0 && iw > 0 && ih > 0) {
		/* aspect-ratio against the natural one: the natural width */
		replaced_minmax(b, iw, iw / r, cbw, cbh);
		return;
	}
	/* the auto one from the other's used size (CSS 2 10.3.2, 10.6.2):
	 * width:100px;max-width:50px;height:auto is 50 wide, ratio high */
	if (w < 0 && h < 0) {
		w = iw;
		h = ih;
	} else if (w < 0) {
		h = clamp_h(b, h, cbh);
		w = ratio ? ratio_w(b, h) : iw;
	} else if (h < 0) {
		w = clamp_w(b, w, cbw);
		h = ratio ? ratio_h(b, w) : ih;
	}
	b->w = clamp_w(b, w, cbw);
	b->h = clamp_h(b, h, cbh);
}

/*
 * text-align: -webkit-center (<center>, <td align=center>) centers block
 * children too, unless they set their margins.
 */
static int webkit_center(const struct box *b)
{
	const struct style *ps = b->parent ? b->parent->style : NULL;

	return ps && kw(ps, P_TEXT_ALIGN, "-webkit-center") &&
		!b->m[1] && !b->m[3];
}

/* Width and horizontal margins in flow (CSS 2 10.3.3). */
static void block_width(struct box *b, float avail, float cbw, float cbh)
{
	const struct style *st = b->style;
	int center = webkit_center(b);
	int ml_auto = is_auto(st, P_MARGIN_LEFT) || center;
	int mr_auto = is_auto(st, P_MARGIN_RIGHT) || center;
	float w = spec_width(b, P_WIDTH, cbw), e = hedges(b), rest;

	if (b->type == B_REPLACED) {
		replaced_size(b, cbw, cbh);
		w = b->w;
	} else if (w < 0 && (w = ratio_width(b, cbh)) >= 0) {
		/* a definite height and a ratio: not stretched */
	} else if (w < 0 && is_auto(st, P_WIDTH) &&
		   !kw(st, P_WIDTH, "auto")) {
		/* min-content, max-content, fit-content */
		w = kw(st, P_WIDTH, "fit-content") ?
			shrink_to_fit(b, avail - e - b->m[1] - b->m[3]) : -1;
		if (w < 0) {
			float mn, mx;

			content_sizes(b, &mn, &mx);
			w = kw(st, P_WIDTH, "min-content") ? mn : mx;
		}
	}
	if (w < 0) {
		b->w = avail - b->m[1] - b->m[3] - e;
		if (b->w < 0)
			b->w = 0;
		w = clamp_w(b, b->w, cbw);
		if (w == b->w)
			return;
	}
	{
		int rtl = b->parent && b->parent->style &&
			kw(b->parent->style, P_DIRECTION, "rtl");
		b->w = clamp_w(b, w, cbw);
		rest = avail - b->w - e;
		if (rtl && b->type != B_REPLACED && b->w < avail * 1.6f) {
			float fixed_m = (ml_auto ? 0.0f : b->m[3]) + (mr_auto ? 0.0f : b->m[1]);
			if (rest - fixed_m < -0.5f && avail - e - fixed_m > 32.0f) {
				b->w = avail - e - fixed_m;
				rest = avail - b->w - e;
			}
		}
		if (ml_auto && mr_auto) {
			b->m[3] = b->m[1] = rest > 0 ? rest / 2 : 0;
			if (rest < 0) {
				if (rtl)
					b->m[3] = rest;
				else
					b->m[1] = rest;
			}
		} else if (ml_auto) {
			b->m[3] = rest - b->m[1];
		} else if (mr_auto) {
			b->m[1] = rest - b->m[3];
		} else if (rtl) {
			b->m[3] = rest - b->m[1];	/* over-constrained: rtl */
		} else {
			b->m[1] = rest - b->m[3];	/* over-constrained: ltr */
		}
	}
}

static int clear_side(const struct style *st)
{
	if (kw(st, P_CLEAR, "left") || kw(st, P_CLEAR, "inline-start"))
		return 'l';
	if (kw(st, P_CLEAR, "right") || kw(st, P_CLEAR, "inline-end"))
		return 'r';
	if (kw(st, P_CLEAR, "both"))
		return 'b';
	return 0;
}

/*
 * One in-flow block-level box placed at flow position y with pending
 * margins s. Returns the flow position after it; s holds its bottom
 * margin (collapsed with what came out of it).
 */
static float layout_block(struct box *b, struct bfc *f, float cbx, float cbw,
	float cbh, float y, struct strut *s)
{
	int bfc = establishes_bfc(b), side = clear_side(b->style);
	int ctop, cbot;
	float avail_x = cbx, avail_w = cbw, hspec, h, top, dx, dy, rh = -1;

	struct bfc own;

	edges(b, cbw);
	strut_add(s, b->m[0]);
	if (side) {
		float cy = bfc_clear(f, side);

		if (cy > y + strut_val(s)) {
			y = cy;
			s->pos = s->neg = 0;
		}
	}
	if (bfc && f && f->n) {
		/* BFC roots sit beside floats, or below them when they do
		 * not fit there (CSS 2 9.5): a width of their own, a
		 * replaced box, a table's smallest width */
		float ty = y + strut_val(s), want = -1, mn, mx, next;

		avail_x = bfc_left(f, ty, 1, cbx);
		avail_w = bfc_right(f, ty, 1, cbx + cbw) - avail_x;
		if (avail_w < cbw) {
			if (b->role == R_TABLE) {
				box_sizes(b, &mn, &mx);
				want = mn;
			} else if (b->type == B_REPLACED) {
				replaced_size(b, cbw, cbh);
				want = b->w + hedges(b) + b->m[1] + b->m[3];
			} else if ((want = spec_width(b, P_WIDTH, cbw)) >= 0) {
				want = clamp_w(b, want, cbw) + hedges(b) + b->m[1] +
					b->m[3];
			}
		}
		while (want > avail_w + 0.01f && avail_w < cbw &&
		       (next = bfc_next(f, ty)) > ty) {
			ty = next;
			avail_x = bfc_left(f, ty, 1, cbx);
			avail_w = bfc_right(f, ty, 1, cbx + cbw) - avail_x;
			y = ty;
			s->pos = s->neg = 0;
			b->m[0] = 0;	/* cleared: its margin is in the move */
		}
	}
	if (b->role == R_TABLE) {
		/* tables size themselves, then sit like a fixed width */
		float ml = is_auto(b->style, P_MARGIN_LEFT) ? 0 : b->m[3];
		float mr = is_auto(b->style, P_MARGIN_RIGHT) ? 0 : b->m[1];
		float rest, ty = y + strut_val(s);

		s->pos = s->neg = 0;
		layout_table(b, avail_w - ml - mr - hedges(b));
		rest = avail_w - b->w - hedges(b);
		if ((is_auto(b->style, P_MARGIN_LEFT) &&
		     is_auto(b->style, P_MARGIN_RIGHT)) || webkit_center(b))
			b->m[3] = b->m[1] = rest > 0 ? rest / 2 : 0;
		else if (is_auto(b->style, P_MARGIN_LEFT))
			b->m[3] = rest - b->m[1];
		translate(b, avail_x + b->m[3] + b->b[3] + b->p[3],
			ty + b->b[0] + b->p[0]);
		strut_add(s, b->m[2]);
		rel_offset(b, cbw, &dx, &dy);
		if (dx || dy)
			translate(b, dx, dy);
		return b->y - dy + b->h + b->p[2] + b->b[2];
	}
	block_width(b, avail_w, cbw, cbh);
	b->x = avail_x + b->m[3] + b->b[3] + b->p[3];
	ctop = !bfc && b->type == B_BLOCK && !b->b[0] && !b->p[0];
	hspec = b->type == B_REPLACED ? b->h : spec_height(b, P_HEIGHT, cbh);
	if (hspec < 0)
		hspec = rh = ratio_h(b, b->w);
	cbot = !bfc && b->type == B_BLOCK && hspec < 0 && !b->b[2] && !b->p[2];
	if (b->type == B_REPLACED) {
		top = y + strut_val(s);
		s->pos = s->neg = 0;
		b->y = top + b->b[0] + b->p[0];
		strut_add(s, b->m[2]);
		return b->y + b->h + b->p[2] + b->b[2];
	}
	if (ctop) {
		/* the margins above may collapse with the first child's */
		top = y;
	} else {
		top = y + strut_val(s);
		s->pos = s->neg = 0;
		top += b->b[0] + b->p[0];
	}
	memset(&own, 0, sizeof(own));
	h = layout_contents(b, bfc ? &own : f, top, s, ctop,
		hspec >= 0 ? hspec : -1);
	if (!cbot || hspec >= 0) {
		/* the bottom edge keeps the last child's margin inside */
		if (!(b->flags & BF_INLINE_KIDS))
			h += strut_val(s);
		s->pos = s->neg = 0;
	}
	if (bfc && own.n) {
		/* a BFC root contains its floats */
		float fb = bfc_bottom(&own) - b->y;

		if (fb > h)
			h = fb;
	}
	free(own.v);
	if (rh >= 0 && h > rh && ratio_grows(b))
		hspec = h;
	b->h = clamp_h(b, hspec >= 0 ? hspec : h, cbh);
	if (b->h != h)
		s->pos = s->neg = 0;
	strut_add(s, b->m[2]);
	if (ctop && cbot && !b->h && !b->nlines) {
		/* empty: its margins collapsed through, the flow stays */
		b->y = y + strut_val(s);
		return y;
	}
	rel_offset(b, cbw, &dx, &dy);
	if (dx || dy)
		translate(b, dx, dy);
	return b->y - dy + b->h + b->p[2] + b->b[2];
}

/* Children of a block container with block children. */
static float layout_flow(struct box *b, struct bfc *f, float y,
	struct strut *s, float cbh)
{
	struct box *c;

	for (c = b->first; c; c = c->next) {
		if (c->flags & BF_ABS) {
			edges(c, b->w);
			abs_static(c, b->x, y + strut_val(s));
			continue;
		}
		if (c->flags & BF_FLOAT) {
			place_float(c, f, y + strut_val(s), b->x, b->x + b->w,
				b->w, cbh);
			continue;
		}
		y = layout_block(c, f, b->x, b->w, cbh, y, s);
	}
	return y;
}

/* Floats (CSS 2 9.5.1, simplified): as high as possible, then sideways. */
void place_float(struct box *b, struct bfc *f, float y, float x0, float x1,
	float cbw, float cbh)
{
	int left = !kw(b->style, P_FLOAT, "right") &&
		!kw(b->style, P_FLOAT, "inline-end");
	int side = clear_side(b->style);
	float w, mw, mh, l, r, cy;
	struct flt *t;

	edges(b, cbw);
	if (b->type == B_REPLACED) {
		replaced_size(b, cbw, cbh);
		w = b->w;
	} else {
		w = spec_width(b, P_WIDTH, cbw);
		if (w < 0)
			w = ratio_width(b, cbh);
		if (w < 0)
			w = keyword_width(b, cbw - b->m[1] - b->m[3] -
				hedges(b));
		if (w < 0)
			w = shrink_to_fit(b, cbw - b->m[1] - b->m[3] -
				hedges(b));
		w = clamp_w(b, w, cbw);
	}
	mw = w + hedges(b) + b->m[1] + b->m[3];
	layout_alone(b, 0, 0, w, cbh, -1);
	mh = b->h + vedges(b) + b->m[0] + b->m[2];
	if (side && (cy = bfc_clear(f, side)) > y)
		y = cy;
	/* not above earlier floats */
	if (f && f->n && f->v[f->n - 1].y > y)
		y = f->v[f->n - 1].y;
	for (;;) {
		l = bfc_left(f, y, mh, x0);
		r = bfc_right(f, y, mh, x1);
		if (r - l >= mw || (l == x0 && r == x1))
			break;
		/* move below the float ending first */
		{
			float next = 1e30f;
			int i;

			for (i = 0; i < f->n; i++)
				if (f->v[i].y + f->v[i].h > y &&
				    f->v[i].y + f->v[i].h < next)
					next = f->v[i].y + f->v[i].h;
			if (next >= 1e30f)
				break;
			y = next;
		}
	}
	translate(b, (left ? l : r - mw) + b->m[3] + b->b[3] + b->p[3] - b->x,
		y + b->m[0] + b->b[0] + b->p[0] - b->y);
	if (f->n == f->cap) {
		f->cap = f->cap ? f->cap * 2 : 8;
		f->v = xrealloc(f->v, (size_t)f->cap * sizeof(*f->v));
	}
	t = &f->v[f->n++];
	t->x = left ? l : r - mw;
	t->y = y;
	t->w = mw;
	t->h = mh;
	t->left = left;
	{
		float dx, dy;

		rel_offset(b, cbw, &dx, &dy);
		if (dx || dy)
			translate(b, dx, dy);
	}
}

/*
 * A box that starts a new formatting context, at content position
 * (x, y) with content width w: floats, inline-blocks, abs boxes. defh,
 * when not -1, is its height when height is auto but set from outside
 * (an abs box between its top and bottom, a stretched flex or grid
 * item): definite for its children.
 */
void layout_alone(struct box *b, float x, float y, float w,
	float cbh, float defh)
{
	struct bfc own;
	struct strut s = { 0, 0 };
	float h, hspec, rh = -1;
	unsigned pct;
	int first, hown;

	if (b->type == B_REPLACED) {
		b->x = x;
		b->y = y;
		return;
	}
	if (b->role == R_TABLE) {
		layout_table(b, w);
		translate(b, x, y);
		return;
	}
	/* ...or with a height from outside that is the height it has
	 * anyway (or had, and none is given now), nothing in it depending
	 * on a percentage: a column's item is measured, then laid out at
	 * that very height, and each level of nested flex containers laid
	 * its content out twice (22 levels: 4.5 s) */
	if (b->lok && b->lw == w && b->lcbh == cbh && !g.trial &&
	    (b->ldefh == defh || (b->lsame && (defh < 0 ||
	    fabsf(defh - b->lh) < 0.01f)))) {
		/* laid out the same way before (incremental layout): its
		 * subtree is where lx, ly say (abs_static() set x, y) */
		int i;

		translate(b, x - b->lx, y - b->ly);
		b->x = x;
		b->y = y;
		b->w = w;	/* flex and grid may have set them since */
		b->h = b->lh;
		for (i = 0; i < b->nabsv; i++)
			abs_add(b->absv[i]);
		return;
	}
	b->x = x;
	b->y = y;
	b->w = w;
	pct = g.pct;
	hspec = b == g.measured ? -1 : spec_height(b, P_HEIGHT, cbh);
	hown = hspec >= 0;
	if (hspec < 0)
		hspec = defh;
	if (hspec < 0 && b != g.measured)
		hspec = rh = ratio_h(b, w);
	memset(&own, 0, sizeof(own));
	first = g.nlog;
	h = layout_contents(b, &own, y, &s, 0, hspec);
	/* the absolute boxes it holds, for the times it only moves */
	free(b->absv);
	b->absv = NULL;
	b->nabsv = 0;
	if (g.nlog > first) {
		int i, k;

		b->absv = xmalloc((size_t)(g.nlog - first) * sizeof(*b->absv));
		for (i = first; i < g.nlog; i++) {
			for (k = 0; k < b->nabsv && b->absv[k] != g.log[i]; k++)
				;
			if (k == b->nabsv)
				b->absv[b->nabsv++] = g.log[i];
		}
	}
	if (!(b->flags & BF_INLINE_KIDS))
		h += strut_val(&s);
	if (own.n && bfc_bottom(&own) - y > h)
		h = bfc_bottom(&own) - y;
	free(own.v);
	if (rh >= 0 && h > rh && ratio_grows(b))
		hspec = h;
	{
		/* the height its content alone gives it */
		float nat = clamp_h(b, hown ? hspec : rh >= 0 && !(h > rh &&
			ratio_grows(b)) ? rh : h, cbh);

		b->h = clamp_h(b, hspec >= 0 ? hspec : h, cbh);
		/* a flex or grid container given a height says that
		 * height, not its content's: only known without one */
		b->lsame = b != g.measured && g.pct == pct && !hown &&
			fabsf(nat - b->h) < 0.01f &&
			(defh < 0 || !is_flexgrid(b));
	}
	b->lok = !g.trial;	/* without its absolute boxes */
	b->lw = w;
	b->lcbh = cbh;
	b->ldefh = defh;
	b->lh = b->h;
	b->lx = b->x;
	b->ly = b->y;
}

/* A table cell or caption: a block formatting context of width w. */
void layout_cell(struct box *c, float x, float y, float w)
{
	edges(c, w);
	if (c->role == R_CAPTION) {
		float cw = w - c->m[1] - c->m[3] - hedges(c);

		layout_alone(c, x + c->m[3] + c->b[3] + c->p[3],
			y + c->m[0] + c->b[0] + c->p[0], cw < 0 ? 0 : cw, -1,
			-1);
		return;
	}
	c->m[0] = c->m[1] = c->m[2] = c->m[3] = 0;
	w -= hedges(c);
	{
		/* its content's height: the height property is a minimum
		 * for the row (table.c), not the cell's height (a cell of
		 * height: 20px with six lines was 20 px, the next row over
		 * its text) */
		struct box *save = g.measured;

		g.measured = c;
		c->lok = 0;
		layout_alone(c, x + c->b[3] + c->p[3], y + c->b[0] + c->p[0],
			w < 0 ? 0 : w, -1, -1);
		g.measured = save;
	}
}

/* For flex and grid */

/* A size that depends on whether the height around it is definite was
 * used (a percentage flex basis, a percentage row): the layout of the
 * boxes being laid out is not the same with and without one */
void box_pct_seen(void)
{
	g.pct++;
}

int box_has_ratio(const struct box *b)
{
	return ratio_of(b, NULL) > 0;
}

float box_ratio_w(const struct box *b, float h)
{
	return ratio_w(b, h);
}

float box_ratio_h(const struct box *b, float w)
{
	return ratio_h(b, w);
}

/* The height of b's content laid out at width w, its height property
 * left out (a flex item's content size suggestion) */
/* Per-pass O(1) memoization for box_content_height (eliminates O(3^N) nested flex blowup) */
#define NCHCACHE 8192
static struct {
	unsigned pass;
	const struct box *b;
	float w, h;
} ch_cache[NCHCACHE];

float box_content_height(struct box *b, float w)
{
	struct box *save = g.measured;
	float ww = w < 0 ? 0 : w;
	unsigned idx = (unsigned)(((uintptr_t)b >> 4) ^ ((uintptr_t)b >> 13)) & (NCHCACHE - 1);

	if (b->type == B_REPLACED)
		return b->ih > 0 ? b->ih : 0;
	if (!g.trial && ch_cache[idx].pass == g.pass &&
	    ch_cache[idx].b == b && fabsf(ch_cache[idx].w - ww) < 0.01f)
		return ch_cache[idx].h;
	if (spec_height(b, P_HEIGHT, -1) < 0) {
		/* Auto/intrinsic height: reuse and keep b->lok cached for the real layout pass */
		layout_alone(b, 0, 0, ww, -1, -1);
	} else {
		g.measured = b;
		b->lok = 0;
		layout_alone(b, 0, 0, ww, -1, -1);
		g.measured = save;
		b->lok = 0;	/* not its real layout */
	}
	if (!g.trial) {
		ch_cache[idx].pass = g.pass;
		ch_cache[idx].b = b;
		ch_cache[idx].w = ww;
		ch_cache[idx].h = b->h;
	}
	return b->h;
}

/* The first (or last) baseline of b, page coordinates: its own lines',
 * else its first (last) in-flow child's that has one; -1e30 when none
 * (replaced boxes, empty boxes: the caller synthesizes one). */
float box_baseline(const struct box *b, int last)
{
	const struct box *c;
	float y = -1e30f;

	if (b->type == B_REPLACED)
		return y;
	if (b->nlines)
		return last ? b->last_baseline : b->baseline;
	if (b->flags & BF_INLINE_KIDS)
		return y;
	if (b->role == R_ROW) {
		/* a row's (CSS 2 17.5.3): of its baseline-aligned cells,
		 * else the bottom content edge of its lowest cell (tabs
		 * that are inline-blocks around a middle-aligned cell
		 * stand side by side, one line of text or two). The last
		 * baseline, an inline-block's, is that edge in any case,
		 * as Firefox */
		float bot = y;
		int base = 0;

		for (c = b->first; c; c = c->next) {
			float k = last ||
				kw(c->style, P_VERTICAL_ALIGN, "top") ||
				kw(c->style, P_VERTICAL_ALIGN, "middle") ||
				kw(c->style, P_VERTICAL_ALIGN, "bottom") ?
				-1e30f : box_baseline(c, last);

			if (k > -1e29f && (!base || k > y)) {
				y = k;
				base = 1;
			}
			if (c->y + c->h > bot)
				bot = c->y + c->h;
		}
		return base ? y : bot;
	}
	for (c = b->first; c; c = c->next) {
		float k;

		if (c->flags & (BF_ABS | BF_FLOAT))
			continue;
		k = box_baseline(c, last);
		if (k > -1e29f) {
			y = k;
			if (!last)
				break;
		}
	}
	return y;
}

float box_spec_w(const struct box *b, int prop, float cbw)
{
	return spec_width(b, prop, cbw);
}

float box_spec_h(const struct box *b, int prop, float cbh)
{
	return spec_height(b, prop, cbh);
}

float box_clamp_w(const struct box *b, float w, float cbw)
{
	return clamp_w(b, w, cbw);
}

float box_clamp_h(const struct box *b, float h, float cbh)
{
	return clamp_h(b, h, cbh);
}

/*
 * A flex or grid item: content box at (x, y), width w; h >= 0 forces
 * the content height (stretch, definite sizes). Edges must be set.
 */
void layout_item(struct box *b, float x, float y, float w, float h)
{
	if (b->type == B_REPLACED) {
		b->x = x;
		b->y = y;
		b->w = w;
		/* no height given: the width's through the natural ratio, or
		 * the natural height (it was left 0: icons and images of
		 * flex rows vanished) */
		if (h < 0 && ratio_of(b, NULL) > 0)
			h = ratio_h(b, w);
		else if (h < 0)
			h = b->ih > 0 ? b->ih : 0;
		b->h = clamp_h(b, h, -1);
		return;
	}
	layout_alone(b, x, y, w < 0 ? 0 : w, -1, h);
	if (h >= 0)
		b->h = h;
}

/* Inline-blocks and inline replaced boxes, at the origin. */
void layout_atomic(struct box *b, float cbw, float cbh)
{
	float w;

	edges(b, cbw);
	if (b->type == B_REPLACED) {
		replaced_size(b, cbw, cbh);
		b->x = b->m[3] + b->b[3] + b->p[3];
		b->y = b->m[0] + b->b[0] + b->p[0];
		return;
	}
	w = spec_width(b, P_WIDTH, cbw);
	if (w < 0)
		w = ratio_width(b, cbh);
	if (w < 0)
		w = keyword_width(b, cbw - b->m[1] - b->m[3] - hedges(b));
	if (w < 0)
		w = shrink_to_fit(b, cbw - b->m[1] - b->m[3] - hedges(b));
	w = clamp_w(b, w, cbw);
	layout_alone(b, b->m[3] + b->b[3] + b->p[3],
		b->m[0] + b->b[0] + b->p[0], w, cbh, -1);
}

/* Where in its static position rectangle of size room an absolute
 * box of outer size size goes */
static float static_offset(int align, float room, float size, int rect)
{
	if (!rect)
		return 0;
	return align == 'c' ? (room - size) / 2 : align == 'e' ? room - size :
		0;
}

/* The padding box around the line pieces of inline box b */
static int inline_rect(const struct box *b, float *x, float *y, float *w,
	float *h)
{
	const struct box *blk;
	float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
	int i;

	for (blk = b->parent; blk && !blk->nfrags; blk = blk->parent)
		if (blk->type != B_INLINE)
			return 0;
	if (!blk)
		return 0;
	for (i = 0; i < blk->nfrags; i++) {
		const struct frag *f = &blk->frags[i];

		if (f->box != b || f->kind != F_INLINE)
			continue;
		if (f->x < x0)
			x0 = f->x;
		if (f->y < y0)
			y0 = f->y;
		if (f->x + f->w > x1)
			x1 = f->x + f->w;
		if (f->y + f->h > y1)
			y1 = f->y + f->h;
	}
	if (x1 < x0)
		return 0;
	*x = x0 + b->b[3];
	*y = y0 + b->b[0];
	*w = x1 - x0 - b->b[1] - b->b[3];
	*h = y1 - y0 - b->b[0] - b->b[2];
	if (*w < 0)
		*w = 0;
	if (*h < 0)
		*h = 0;
	return 1;
}

/* Absolute positioning (CSS 2 10.3.7, 10.6.4, simplified). */
static void layout_abs(struct box *b)
{
	const struct style *st = b->style;
	struct box *cb;
	float cx = 0, cy = 0, cw = g.l->width, ch = g.l->height;
	float sx = b->sx, sy = b->sy, w, x, y, l, r, t, bt, e, h;
	int fixed = kw(st, P_POSITION, "fixed");

	for (cb = b->parent; cb; cb = cb->parent) {
		float tm[6];

		/* a transformed box holds its absolute and fixed
		 * descendants (CSS Transforms 1, 3): they turn with it */
		if (!cb->style || (cb->flags & BF_ANON))
			continue;
		if ((fixed || kw(cb->style, P_POSITION, "static")) &&
		    (cb->type == B_INLINE || !box_transform(cb, tm)))
			continue;
		if (cb->type == B_INLINE) {
			/* a positioned inline box: around its pieces (CSS 2
			 * 10.1), when it has some on a line */
			if (inline_rect(cb, &cx, &cy, &cw, &ch))
				break;
			cx = cy = 0;
			cw = g.l->width;
			ch = g.l->height;
			continue;
		}
		cx = cb->x - cb->p[3];
		cy = cb->y - cb->p[0];
		cw = cb->w + cb->p[1] + cb->p[3];
		ch = cb->h + cb->p[0] + cb->p[2];
		break;
	}
	if (b->area && cb && cb == b->parent) {
		/* its grid area, and its static position in it */
		cx = sx = b->ax;
		cy = sy = b->ay;
		cw = b->aw;
		ch = b->ah;
		if (b->sw >= 0) {
			b->sw = cw;
			b->sh = ch;
		}
	}
	edges(b, cw);
	e = hedges(b);
	l = is_auto(st, P_LEFT) ? -1e30f : len_val(&st->v[P_LEFT], cw);
	r = is_auto(st, P_RIGHT) ? -1e30f : len_val(&st->v[P_RIGHT], cw);
	t = is_auto(st, P_TOP) ? -1e30f : len_val(&st->v[P_TOP], ch);
	bt = is_auto(st, P_BOTTOM) ? -1e30f : len_val(&st->v[P_BOTTOM], ch);
	if (b->type == B_REPLACED) {
		replaced_size(b, cw, ch);
		w = b->w;
	} else {
		w = spec_width(b, P_WIDTH, cw);
		if (w < 0 && (l <= -1e29f || r <= -1e29f)) {
			/* through the ratio, from its height or its top and
			 * bottom */
			w = ratio_width(b, ch);
			if (w < 0 && t > -1e29f && bt > -1e29f &&
			    is_auto(st, P_HEIGHT))
				w = ratio_w(b, clamp_h(b, ch - t - bt - vedges(b) -
					b->m[0] - b->m[2], ch));
		}
		if (w >= 0)
			;
		else if (l > -1e29f && r > -1e29f && kw(st, P_WIDTH, "auto"))
			w = cw - l - r - e - b->m[1] - b->m[3];
		else if (kw(st, P_WIDTH, "min-content") ||
			 kw(st, P_WIDTH, "max-content")) {
			float mn, mx;

			content_sizes(b, &mn, &mx);
			w = kw(st, P_WIDTH, "min-content") ? mn : mx;
		} else if (w < 0)
			w = shrink_to_fit(b, cw - (l > -1e29f ? l : 0) -
				(r > -1e29f ? r : 0) - e - b->m[1] - b->m[3]);
		w = clamp_w(b, w < 0 ? 0 : w, cw);
	}
	if (l > -1e29f && r > -1e29f) {
		/* left, right and the width set: the automatic margins take
		 * what is left (CSS 2 10.3.7), both the same: centred */
		int ml = is_auto(st, P_MARGIN_LEFT);
		int mr = is_auto(st, P_MARGIN_RIGHT);
		float rest = cw - l - r - w - e - b->m[1] - b->m[3];

		if (ml && mr && rest > 0)
			b->m[3] = b->m[1] = rest / 2;
		else if (ml && mr)
			b->m[1] = rest;
		else if (ml)
			b->m[3] = rest;
		else if (mr)
			b->m[1] = rest;
	}
	if (l > -1e29f)
		x = cx + l + b->m[3];
	else if (r > -1e29f)
		x = cx + cw - r - b->m[1] - w - e;
	else {
		/* Safe static-position alignment: never push abs box above/left of CB */
		float sox = static_offset(b->salign[0], b->sw, w + e +
			b->m[1] + b->m[3], b->sw >= 0);
		float min_x = cx > 0 ? cx : 0;
		if (sox < 0 && sx + b->m[3] + sox < min_x) {
			sox = min_x - (sx + b->m[3]);
			if (sox > 0) sox = 0;
		}
		x = sx + b->m[3] + sox;
	}
	x += b->b[3] + b->p[3];
	y = t > -1e29f ? cy + t + b->m[0] : sy + b->m[0];
	y += b->b[0] + b->p[0];
	if (b->type == B_REPLACED) {
		b->x = x;
		b->y = y;
	} else {
		float hspec = spec_height(b, P_HEIGHT, ch);

		if (hspec < 0 && t > -1e29f && bt > -1e29f &&
		    kw(st, P_HEIGHT, "auto"))
			hspec = ch - t - bt - vedges(b) - b->m[0] - b->m[2];
		layout_alone(b, x, y, w, ch, hspec >= 0 ? hspec : -1);
		if (hspec >= 0)
			b->h = clamp_h(b, hspec, ch);
	}
	h = b->h + vedges(b);
	if (t > -1e29f && bt > -1e29f) {
		/* Safe vertical centering: never push overflowing modal/dialog above top */
		int mt = is_auto(st, P_MARGIN_TOP);
		int mb = is_auto(st, P_MARGIN_BOTTOM);
		float rest = ch - t - bt - h - b->m[0] - b->m[2];

		if (mt && mb)
			rest = rest > 0 ? rest / 2 : 0;
		if (mt && rest) {
			b->m[0] += rest;
			translate(b, 0, rest);
		}
	}
	if (t <= -1e29f && bt > -1e29f) {
		float dy = cy + ch - bt - b->m[2] - h + b->b[0] + b->p[0] - b->y;
		translate(b, 0, dy);
	} else if (t <= -1e29f && b->sw >= 0) {
		float soy = static_offset(b->salign[1], b->sh, h +
			b->m[0] + b->m[2], 1);
		float top_edge = b->y - b->b[0] - b->p[0];
		float min_y = cy > 0 ? cy : 0;
		if (soy < 0 && top_edge + soy < min_y) {
			soy = min_y - top_edge;
			if (soy > 0) soy = 0;
		}
		if (soy)
			translate(b, 0, soy);
	}
	{
		float tx, ty;

		transform_offset(b, &tx, &ty);
		if (tx || ty)
			translate(b, tx, ty);
	}
}

/*
 * The page scrolls to what overflows the root too: html, body
 * { height: 100% } and a long page (html.duckduckgo.com). Not to what
 * a box clips (overflow, as paint.c's content_clip()), the root and
 * the body only for hidden or clip (the viewport's, CSS 2 11.1.1), nor
 * to what is fixed: it stays in the viewport (a drawer waiting below
 * it would make the page longer).
 */
static float overflow_bottom(const struct box *b, float bottom, int top)
{
	const struct box *c;
	float y;
	int i, clips;

	if (b->type != B_INLINE && b->style &&
	    kw(b->style, P_POSITION, "fixed"))
		return bottom;
	/* inline and text boxes lie in their block's lines: their own y
	 * is only what moved them, and adds up in a box kept from layout
	 * to layout (a page grew 230 px at each late image) */
	y = b->type == B_INLINE || b->type == B_TEXT || b->type == B_BREAK ?
		bottom : b->y + b->h + b->p[2] + b->b[2];
	if (y > bottom)
		bottom = y;
	for (i = 0; i < b->nlines; i++) {
		y = b->lines[i].y + b->lines[i].h;
		if (y > bottom)
			bottom = y;
	}
	if (top)
		clips = b->style && (kw(b->style, P_OVERFLOW_Y, "hidden") ||
			kw(b->style, P_OVERFLOW_Y, "clip"));
	else
		clips = b->type != B_INLINE && b->style &&
			(!kw(b->style, P_OVERFLOW_X, "visible") ||
			!kw(b->style, P_OVERFLOW_Y, "visible"));
	if (clips)
		return bottom;
	for (c = b->first; c; c = c->next)
		bottom = overflow_bottom(c, bottom, top && c->node &&
			is_html(c->node, TAG_BODY));
	return bottom;
}

void layout_root(struct layout *l)
{
	struct box *root = l->root;
	struct bfc f;
	struct strut s = { 0, 0 };
	float bottom;
	int i;

	g.l = l;
	g.nabs = 0;
	g.pass++;
	memset(&f, 0, sizeof(f));
	bottom = layout_block(root, &f, 0, l->width, l->height, 0, &s);
	bottom += strut_val(&s);
	if (bfc_bottom(&f) > bottom)
		bottom = bfc_bottom(&f);
	free(f.v);
	/* abs boxes found while laying out abs boxes join the list */
	for (i = 0; i < g.nabs; i++) {
		float b;

		layout_abs(g.abs[i]);
		b = g.abs[i]->y + g.abs[i]->h + g.abs[i]->p[2] +
			g.abs[i]->b[2] + g.abs[i]->m[2];
		/* a fixed one stays in the viewport (overflow_bottom()) */
		if (b > bottom && !kw(g.abs[i]->style, P_POSITION, "fixed"))
			bottom = b;
	}
	free(g.abs);
	g.abs = NULL;
	g.nabs = g.cap = 0;
	free(g.log);
	g.log = NULL;
	g.nlog = g.caplog = 0;
	free(g.saved);
	g.saved = NULL;
	g.nsaved = g.capsaved = 0;
	bottom = overflow_bottom(root, bottom, 1);
	l->doc_height = bottom;
}

/*
 * position: sticky (CSS Positioned Layout 3, 3.4). A sticky box is laid
 * out where the flow puts it, then moved to stay inside the view, less
 * its insets, as long as its margin box stays in its containing block.
 * The view is the only scrollport: below a box that clips its overflow
 * a sticky box is static, as it is in browsers when that box does not
 * scroll. Not for inline boxes. position: fixed moves the same way.
 */

/* What a box paints with what is below, x0 y0 x1 y1 */
static void stick_grow(float *r, float x0, float y0, float x1, float y1)
{
	r[0] = x0 < r[0] ? x0 : r[0];
	r[1] = y0 < r[1] ? y0 : r[1];
	r[2] = x1 > r[2] ? x1 : r[2];
	r[3] = y1 > r[3] ? y1 : r[3];
}

static void stick_extent(const struct box *b, float *r, int depth)
{
	const struct box *c;
	float m = b->style ? shadow_reach(b->style) + 2 : 2;
	int i;

	/* inline and text boxes lie in their block's fragments: they
	 * have no place of their own (a fixed bar's text, left where
	 * the page begins, had all the view painted at each step) */
	if (b->type != B_INLINE && b->type != B_TEXT && b->type != B_BREAK)
		stick_grow(r, b->x - b->p[3] - b->b[3] - m,
			b->y - b->p[0] - b->b[0] - m,
			b->x + b->w + b->p[1] + b->b[1] + m,
			b->y + b->h + b->p[2] + b->b[2] + m);
	for (i = 0; i < b->nfrags; i++) {
		const struct frag *f = &b->frags[i];
		const struct style *fs = f->box->style;
		float em = fs ? fs->v[P_FONT_SIZE].u.len.px : 16;

		/* glyphs reach out of their frag, as when painted */
		stick_grow(r, f->x - em, f->baseline - 2 * em,
			f->x + f->w + em, f->baseline + em);
		stick_grow(r, f->x, f->y, f->x + f->w, f->y + f->h);
	}
	if (depth < 512)
		for (c = b->first; c; c = c->next)
			stick_extent(c, r, depth + 1);
}

/* The offset on one axis: the box's border box from b0, n long, its
 * margins m0 and m1, in the container's content c0 to c1; the view
 * from v0, vn long; the insets before and after */
static float stick_axis(const struct style *st, int before, int after,
	float b0, float n, float m0, float m1, float c0, float c1, float v0,
	float vn)
{
	float d, lim;

	if (!is_auto(st, before)) {
		d = v0 + len_val(&st->v[before], vn) - b0;
		lim = c1 - (b0 + n + m1);
		d = d > lim ? lim : d;
		return d > 0 ? d : 0;
	}
	if (!is_auto(st, after)) {
		d = v0 + vn - len_val(&st->v[after], vn) - (b0 + n);
		lim = c0 - (b0 - m0);
		d = d < lim ? lim : d;
		return d < 0 ? d : 0;
	}
	return 0;
}

/* Moves a box to its new offset, what it covered and covers to paint */
static int stick_move(soie_node *doc, struct layout *l, struct box *b,
	float dx, float dy, int damage)
{
	float r[4];

	if (dx == b->stx && dy == b->sty)
		return dx || dy;
	r[0] = r[1] = 1e30f;
	r[2] = r[3] = -1e30f;
	if (damage)
		stick_extent(b, r, 0);
	translate(b, dx - b->stx, dy - b->sty);
	b->stx = dx;
	b->sty = dy;
	if (l->inked)
		ink_bounds(b);	/* the rows it paints moved with it */
	if (damage) {
		stick_extent(b, r, 0);
		damage_rect(doc, r);
	}
	return dx || dy;
}

static int stick_box(soie_node *doc, struct layout *l, struct box *b,
	int clipped, int damage)
{
	const struct box *cb = b->parent;
	float dx = 0, dy = 0;

	if (!clipped && cb) {
		/* a table's parts: all of the table is theirs to stay in */
		while (cb->parent && cb->role != R_TABLE && cb->role != R_NONE)
			cb = cb->parent;
		dx = stick_axis(b->style, P_LEFT, P_RIGHT,
			b->x - b->p[3] - b->b[3] - b->stx,
			b->w + b->p[1] + b->p[3] + b->b[1] + b->b[3],
			b->m[3], b->m[1], cb->x, cb->x + cb->w,
			doc->u.doc->scroll_x, l->width);
		dy = stick_axis(b->style, P_TOP, P_BOTTOM,
			b->y - b->p[0] - b->b[0] - b->sty,
			b->h + b->p[0] + b->p[2] + b->b[0] + b->b[2],
			b->m[0], b->m[2], cb->y, cb->y + cb->h,
			doc->u.doc->scroll_y, l->height);
	}
	return stick_move(doc, l, b, dx, dy, damage);
}

/* The boxes to move, parents first: a sticky box inside another moves
 * with it. up: the nearest one listed above. flags: 1 below a box that
 * clips, 2 below a transformed one (it holds its fixed boxes). */
static void stick_list(struct layout *l, struct box *b, int flags, int up,
	int depth)
{
	struct box *c;
	const soie_node *n = b->node;
	float tm[6];

	if (b->style && b->type != B_INLINE && b->type != B_TEXT) {
		int sticky = kw(b->style, P_POSITION, "sticky");

		if (sticky || (kw(b->style, P_POSITION, "fixed") &&
		    !(flags & 2))) {
			struct stick *s;

			if (l->nsticks == l->capsticks) {
				l->capsticks = l->capsticks ? l->capsticks * 2 : 8;
				l->sticks = xrealloc(l->sticks,
					(size_t)l->capsticks * sizeof(*l->sticks));
			}
			s = &l->sticks[l->nsticks];
			s->b = b;
			s->up = up;
			s->fixed = !sticky;
			s->clipped = flags & 1;
			s->ax = s->ay = 0;
			up = l->nsticks++;
		}
		if (!(b->flags & BF_ANON) && box_transform(b, tm))
			flags |= 2;
	}
	/* the root's and the body's overflow is the view's */
	if (b->style && b->parent && !(n && n->type == SOIE_ELEMENT &&
	    n->ns == SOIE_NS_HTML && (!strcmp(n->name, "html") ||
	    !strcmp(n->name, "body"))) &&
	    !kw(b->style, P_OVERFLOW_Y, "visible") &&
	    !kw(b->style, P_OVERFLOW_Y, "clip"))
		flags |= 1;
	if (depth < 512)
		for (c = b->first; c; c = c->next)
			stick_list(l, c, flags, up, depth + 1);
}

/* A fixed box is laid out in the view at the top of the page and
 * follows the scroll position, less what its ancestors moved (ax, ay:
 * only the listed ones move). The list is made once for a tree: its
 * boxes and their styles stay until the next layout. */
void stick_apply(soie_node *doc, struct layout *l, int damage)
{
	int i, moved = 0;

	if (!l->root)
		return;
	if (!l->listed) {
		stick_list(l, l->root, 0, -1, 0);
		l->listed = 1;
	}
	for (i = 0; i < l->nsticks; i++) {
		struct stick *s = &l->sticks[i];

		s->ax = s->ay = 0;
		if (s->up >= 0) {
			s->ax = l->sticks[s->up].ax + l->sticks[s->up].b->stx;
			s->ay = l->sticks[s->up].ay + l->sticks[s->up].b->sty;
		}
		if (s->fixed)
			moved |= stick_move(doc, l, s->b,
				doc->u.doc->scroll_x - s->ax,
				doc->u.doc->scroll_y - s->ay, damage);
		else
			moved |= stick_box(doc, l, s->b, s->clipped, damage);
	}
	l->sticky = moved;
}

/* Back where the flow left them, in the order they were moved */
void stick_undo(struct layout *l)
{
	int i;

	if (!l->sticky)
		return;
	for (i = 0; i < l->nsticks; i++) {
		struct box *b = l->sticks[i].b;

		if (b->stx || b->sty) {
			translate(b, -b->stx, -b->sty);
			b->stx = b->sty = 0;
		}
	}
}

/*
 * Element scrolling (CSS Overflow 3). A box whose overflow is hidden,
 * auto or scroll is a scroll container: after a layout its content is
 * moved by its element's offset (scx, scy of the node), as sticky boxes
 * are, so that painting, hit testing, rects and the selection see it
 * where it shows; the overflow clip hides what is out. Fixed boxes do
 * not move with it, they follow the view. The root's and the body's
 * overflow is the view's: the page scrolls them.
 */
int scroll_box(const struct box *b)
{
	const soie_node *n = b->node;

	return n && n->type == SOIE_ELEMENT && b->style && b->parent &&
		(b->type == B_BLOCK || b->type == B_ATOMIC) &&
		!(b->flags & BF_ANON) &&
		!(n->ns == SOIE_NS_HTML && (!strcmp(n->name, "html") ||
		!strcmp(n->name, "body"))) &&
		((!kw(b->style, P_OVERFLOW_X, "visible") &&
		!kw(b->style, P_OVERFLOW_X, "clip")) ||
		(!kw(b->style, P_OVERFLOW_Y, "visible") &&
		!kw(b->style, P_OVERFLOW_Y, "clip")));
}

static int fixed_box(const struct box *b)
{
	return b->style && b->type != B_INLINE && b->type != B_TEXT &&
		kw(b->style, P_POSITION, "fixed");
}

/* How far the content reaches right and down (r[0], r[1]): border
 * boxes and fragments; inside a scroll container only its own box */
static void scroll_reach(const struct box *b, float *r, int depth)
{
	const struct box *c;
	int i;

	for (i = 0; i < b->nfrags; i++) {
		const struct frag *f = &b->frags[i];

		if (f->x + f->w > r[0])
			r[0] = f->x + f->w;
		if (f->y + f->h > r[1])
			r[1] = f->y + f->h;
	}
	for (c = b->first; c; c = c->next) {
		if (fixed_box(c))
			continue;
		if (c->type != B_INLINE && c->type != B_TEXT &&
		    c->type != B_BREAK) {
			float x1 = c->x + c->w + c->p[1] + c->b[1] + c->m[1];
			float y1 = c->y + c->h + c->p[2] + c->b[2] + c->m[2];

			if (x1 > r[0])
				r[0] = x1;
			if (y1 > r[1])
				r[1] = y1;
			if (scroll_box(c))
				continue;
		}
		if (depth < 512)
			scroll_reach(c, r, depth + 1);
	}
}

/* Moves the content of b, not b: its lines, fragments and children */
static void scroll_move(struct box *b, float dx, float dy)
{
	struct box *c;
	int i;

	if (!dx && !dy)
		return;
	for (i = 0; i < b->nlines; i++) {
		b->lines[i].x += dx;
		b->lines[i].y += dy;
		b->lines[i].baseline += dy;
	}
	for (i = 0; i < b->nfrags; i++) {
		b->frags[i].x += dx;
		b->frags[i].y += dy;
		b->frags[i].baseline += dy;
	}
	for (c = b->first; c; c = c->next)
		if (!fixed_box(c))
			move(c, dx, dy, 0);
}

/* The offsets an element may have, from 0 to its scrollable size less
 * its padding box */
static void scroll_clamp(const struct box *b, float *x, float *y)
{
	float mx = b->ow - (b->w + b->p[1] + b->p[3]);
	float my = b->oh - (b->h + b->p[0] + b->p[2]);

	*x = *x > mx ? mx : *x;
	*y = *y > my ? my : *y;
	*x = *x > 0 ? *x : 0;
	*y = *y > 0 ? *y : 0;
	*x = floorf(*x + 0.5f);
	*y = floorf(*y + 0.5f);
}

static void scroll_list(struct layout *l, struct box *b, int depth)
{
	struct box *c;

	if (scroll_box(b)) {
		soie_node *n = b->node;
		float r[2], x0 = b->x - b->p[3], y0 = b->y - b->p[0];

		/* its size where the flow put the content: the padding box
		 * at least, the content's reach and the padding after it */
		r[0] = x0;
		r[1] = y0;
		scroll_reach(b, r, 0);
		b->ow = r[0] + b->p[1] - x0;
		b->oh = r[1] + b->p[2] - y0;
		if (b->ow < b->w + b->p[1] + b->p[3])
			b->ow = b->w + b->p[1] + b->p[3];
		if (b->oh < b->h + b->p[0] + b->p[2])
			b->oh = b->h + b->p[0] + b->p[2];
		scroll_clamp(b, &n->u.el.scx, &n->u.el.scy);
		b->scx = n->u.el.scx;
		b->scy = n->u.el.scy;
		scroll_move(b, -b->scx, -b->scy);
		if (l->nscrollers == l->capscrollers) {
			l->capscrollers = l->capscrollers ?
				l->capscrollers * 2 : 8;
			l->scrollers = xrealloc(l->scrollers,
				(size_t)l->capscrollers * sizeof(*l->scrollers));
		}
		l->scrollers[l->nscrollers++] = b;
	}
	if (depth < 512)
		for (c = b->first; c; c = c->next)
			scroll_list(l, c, depth + 1);
}

/* After a layout: each scroll container's content where its offset
 * puts it, parents first (a nested one measures what it holds after
 * its parent moved it, all of it moved alike) */
void scroll_apply(struct layout *l)
{
	l->nscrollers = 0;
	if (l->root)
		scroll_list(l, l->root, 0);
}

/* Before the next: back where the flow left them, children first */
void scroll_undo(struct layout *l)
{
	int i;

	for (i = l->nscrollers - 1; i >= 0; i--) {
		struct box *b = l->scrollers[i];

		scroll_move(b, b->scx, b->scy);
		b->scx = b->scy = 0;
	}
	l->nscrollers = 0;
}

/* An element scrolled to x, y: its content moves, its padding box is
 * painted again */
void scroll_set(soie_node *doc, struct layout *l, struct box *b, float x,
	float y)
{
	float r[4];

	scroll_clamp(b, &x, &y);
	b->node->u.el.scx = x;
	b->node->u.el.scy = y;
	if (x == b->scx && y == b->scy)
		return;
	scroll_move(b, b->scx - x, b->scy - y);
	b->scx = x;
	b->scy = y;
	doc->u.doc->scrolls++;
	if (l->inked)
		ink_bounds(b);
	r[0] = b->x - b->p[3];
	r[1] = b->y - b->p[0];
	r[2] = b->x + b->w + b->p[1];
	r[3] = b->y + b->h + b->p[2];
	damage_rect(doc, r);
}
