/*
 * Form controls, painted by the engine: text fields with their value,
 * placeholder and caret, checkboxes, radio buttons, push buttons and
 * selects. Their box (background, border) comes from the UA style.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdlib.h>
#include <string.h>
#include "paint.h"

static const char *option_text(const soie_node *sel, struct buf *b)
{
	const soie_node *n = sel->first, *pick = NULL, *first = NULL;

	/* the selected option, else the first one */
	while (n && n != sel) {
		if (is_html(n, TAG_OPTION)) {
			if (!first)
				first = n;
			if (soie_element_get_attr(n, "selected")) {
				pick = n;
				break;
			}
		}
		if (n->first) {
			n = n->first;
			continue;
		}
		while (n != sel && !n->next)
			n = n->parent;
		if (n != sel)
			n = n->next;
	}
	if (!pick)
		pick = first;
	if (pick) {
		const soie_node *t;

		for (t = pick->first; t; t = t->next)
			if (t->type == SOIE_TEXT)
				buf_add(b, t->u.text.data, t->u.text.len);
	}
	buf_add(b, "", 0);
	return b->s;
}

/* A number attribute of a control, dflt when missing or not one */
static float control_num(const soie_node *n, const char *name, float dflt)
{
	const char *a = soie_element_get_attr(n, name);
	char *e;
	float v;

	if (!a)
		return dflt;
	v = strtof(a, &e);
	return e == a ? dflt : v;
}


/* Text fields. What they show is their value, a password as bullets
 * (one a character); a line of an input is moved left to keep the
 * caret in sight, a textarea starts at the line that does. Painting
 * and soie_field_offset() place the text alike. */

static int is_password(const soie_node *n)
{
	const char *t = soie_element_get_attr(n, "type");

	return n->tag == TAG_INPUT && t && ascii_ieq(t, "password");
}

static int is_ce_el(const soie_node *n)
{
	const char *ce;

	if (!n || n->type != SOIE_ELEMENT)
		return 0;
	ce = soie_element_get_attr(n, "contenteditable");
	if (!ce)
		return 0;
	return !*ce || ascii_ieq(ce, "true") || ascii_ieq(ce, "plaintext-only");
}

static void ce_collect_text(const soie_node *n, struct buf *t)
{
	const soie_node *c;

	for (c = n->first; c; c = c->next) {
		if (c->type == SOIE_TEXT)
			buf_add(t, c->u.text.data, c->u.text.len);
		else if (c->type == SOIE_ELEMENT) {
			if (c->tag == TAG_BR)
				buf_add(t, "\n", 1);
			else
				ce_collect_text(c, t);
		}
	}
}

/* The text shown in field n into t */
static void field_shown(const soie_node *n, struct buf *t)
{
	const char *v = soie_element_get_attr(n, "value");
	const soie_node *c;

	t->len = 0;
	buf_add(t, "", 0);
	if (is_ce_el(n)) {
		ce_collect_text(n, t);
	} else if (n->tag == TAG_TEXTAREA && !v) {
		for (c = n->first; c; c = c->next)
			if (c->type == SOIE_TEXT)
				buf_add(t, c->u.text.data, c->u.text.len);
	} else if (v && is_password(n)) {
		for (; *v; v++)
			if (((unsigned char)*v & 0xc0) != 0x80)
				buf_add(t, "\xe2\x80\xa2", 3);
	} else if (v) {
		buf_add(t, v, strlen(v));
	}
}

/* Value offset off as an offset in the text shown (len bytes) */
static size_t shown_off(const soie_node *n, int off, size_t len)
{
	size_t k = 0;
	const char *v;

	if (off < 0)
		return len;
	if (is_password(n) && (v = soie_element_get_attr(n, "value"))) {
		int i;

		for (i = 0; v[i] && i < off; i++)
			if (((unsigned char)v[i] & 0xc0) != 0x80)
				k += 3;
	} else {
		k = (size_t)off;
	}
	return k < len ? k : len;
}

/* An offset in the text shown as one in the value */
static int value_off(const soie_node *n, size_t k)
{
	const char *v;
	size_t chars = k / 3;
	int i = 0;

	if (!is_password(n) || !(v = soie_element_get_attr(n, "value")))
		return (int)k;
	for (; v[i]; i++)
		if (((unsigned char)v[i] & 0xc0) != 0x80 && !chars--)
			break;
	return i;
}

/* How far an input's line moves left: its caret (at k) in sight */
static float field_shift(const struct style *st, const struct buf *t,
	size_t k, float avail)
{
	float w = text_width(st, t->s, k);

	return w > avail - 1 ? w - (avail - 1) : 0;
}

/* The start of the character after the one at k of t (len bytes) */
static size_t char_after(const char *t, size_t len, size_t k)
{
	if (k < len)
		k++;
	while (k < len && ((unsigned char)t[k] & 0xc0) == 0x80)
		k++;
	return k;
}

/* A line a textarea shows: len bytes of its text from at, the next
 * line from next (past the line break, or the spaces it was wrapped
 * at, which hang after it). */
struct row {
	size_t at, len, next;
};

/* The lines textarea n shows of text t (len bytes) in width w into
 * *rows (malloc()ed), their number returned: one a line of the text,
 * wrapped at spaces to fit, a word wider than w cut, unless wrap="off"
 * or text-wrap-mode: nowrap. Always one at least. */
static int wrap_rows(const soie_node *n, const struct style *st,
	const char *t, size_t len, float w, struct row **rows)
{
	const char *wa = soie_element_get_attr(n, "wrap");
	int wrap = w > 0 && !(wa && ascii_ieq(wa, "off")) &&
		!kw(st, P_TEXT_WRAP_MODE, "nowrap");
	size_t ls = 0, cap = 8;
	int nr = 0;
	struct row *r = xmalloc(cap * sizeof(*r));

	for (;;) {
		const char *e = memchr(t + ls, '\n', len - ls);
		size_t le = e ? (size_t)(e - t) : len, at = ls;

		for (;;) {
			size_t brk = 0, blen = 0, i, k;

			if ((size_t)nr == cap)
				r = xrealloc(r, (cap *= 2) * sizeof(*r));
			r[nr].at = at;
			if (!wrap || text_width(st, t + at, le - at) <= w) {
				r[nr].len = le - at;
				r[nr++].next = le + 1;
				break;
			}
			/* the last space run the line fits before */
			for (i = at + 1; i < le; i++) {
				if (t[i] != ' ' || t[i - 1] == ' ')
					continue;
				if (text_width(st, t + at, i - at) > w)
					break;
				blen = i - at;
				for (brk = i; brk < le && t[brk] == ' '; brk++)
					;
			}
			if (!brk) {
				/* a word too wide: as much of it as fits, one
				 * character at least */
				k = char_after(t, le, at);
				while (k < le && text_width(st, t + at,
				    (i = char_after(t, le, k)) - at) <= w)
					k = i;
				brk = k;
				blen = k - at;
			}
			r[nr].len = blen;
			r[nr++].next = brk;
			if (brk >= le) {
				r[nr - 1].next = le + 1;
				break;
			}
			at = brk;
		}
		if (le >= len)
			break;
		ls = le + 1;
	}
	*rows = r;
	return nr;
}

/* The line of offset k: the last one starting at or before it (at a
 * wrap, the line it starts) */
static int row_of(const struct row *r, int nr, size_t k)
{
	int i = 0;

	while (i + 1 < nr && r[i + 1].at <= k)
		i++;
	return i;
}

/* The first line a textarea of height h shows: the caret's (on line
 * cr) is one of them */
static int first_row(int cr, float h, float lh)
{
	int rows = lh > 0 ? (int)(h / lh) : 1;

	if (rows < 1)
		rows = 1;
	return cr >= rows ? cr - rows + 1 : 0;
}

/* A clip edge *e moved in to v: up for a low edge (lo), down for a
 * high one */
static void clip_to(int *e, int v, int lo)
{
	if (lo ? v > *e : v < *e)
		*e = v;
}

/* The x of offset k on line r, at most the box's width w */
static float row_x(const struct style *st, const char *t,
	const struct row *r, size_t k, float w)
{
	float x = text_width(st, t + r->at, k - r->at);

	return x > w && w > 0 ? w : x;
}

/* The character boundary of s (len bytes) nearest to x from its start */
static size_t nearest(const struct style *st, const char *s, size_t len,
	float x)
{
	size_t i = 0, best = 0;
	float bd = 1e30f;

	for (;;) {
		float w = text_width(st, s, i), d = fabsf(w - x);

		if (d < bd) {
			bd = d;
			best = i;
		}
		if (i >= len || w > x)
			break;
		i++;
		while (i < len && ((unsigned char)s[i] & 0xc0) == 0x80)
			i++;
	}
	return best;
}

/* The selection's background from a to z of s, at x on a line (of
 * total width lw); its line break selected too (nl), a space more */
static void paint_selected(struct canvas *c, const struct style *st,
	const char *s, size_t a, size_t z, float x, float lw, float top,
	float h, int nl, int rtl)
{
	static const unsigned char blue[4] = { 0, 120, 215, 102 };
	float x0 = text_width(st, s, a), x1 = text_width(st, s, z);

	if (nl)
		x1 += text_width(st, " ", 1);
	if (rtl) {
		float rx0 = x + lw - x1;
		if (rx0 < x) rx0 = x;
		fill_rect(c, rx0, top, x1 - x0, h, blue);
	} else {
		fill_rect(c, x + x0, top, x1 - x0, h, blue);
	}
}

int soie_field_offset(soie_node *doc, soie_node *el, float x, float y)
{
	const struct box *b;
	struct fontm m;
	struct buf t = { 0 };
	size_t k = 0;
	int r;

	if (doc->type != SOIE_DOCUMENT || !el || el->type != SOIE_ELEMENT ||
	    (el->tag != TAG_INPUT && el->tag != TAG_TEXTAREA && !is_ce_el(el)) ||
	    !(b = element_box(el)))
		return -1;
	font_metrics(b->style, &m);
	field_shown(el, &t);
	if (doc->u.doc->focus == el)
		k = shown_off(el, doc->u.doc->caret, t.len);
	if (el->tag == TAG_TEXTAREA || is_ce_el(el)) {
		float lh = m.ascent + m.descent;
		struct row *rw;
		int nr = wrap_rows(el, b->style, t.s, t.len, b->w, &rw);
		int i = first_row(row_of(rw, nr, k), b->h, lh) +
			(lh > 0 && y > b->y ? (int)((y - b->y) / lh) : 0);
		const char *ls;
		size_t ll;
		int dir_rtl, rtl;
		float dist;

		if (i >= nr)
			i = nr - 1;
		ls = t.s + rw[i].at;
		ll = rw[i].len;
		dir_rtl = kw(b->style, P_DIRECTION, "rtl");
		rtl = paint_text_is_rtl(b->style, ls, ll);
		if (rtl) {
			float lw = text_width(b->style, ls, ll);
			float right_x = (dir_rtl && lw < b->w) ?
				(b->x + b->w) : (b->x + lw);
			dist = right_x - x;
			if (dist < 0) dist = 0;
		} else {
			dist = x - b->x;
			if (dist < 0) dist = 0;
		}
		r = (int)(rw[i].at + nearest(b->style, ls, ll, dist));
		free(rw);
	} else {
		int dir_rtl = kw(b->style, P_DIRECTION, "rtl");
		int rtl = paint_text_is_rtl(b->style, t.s, t.len);

		if (rtl) {
			float total_w = text_width(b->style, t.s, t.len);
			float right_x = dir_rtl ? (b->x + b->w) :
				(total_w <= b->w ? b->x + total_w : b->x + b->w);
			if (doc->u.doc->focus == el && total_w > b->w) {
				float d = text_width(b->style, t.s, k);
				if (d > b->w)
					right_x += d - b->w;
			}
			float dist = right_x - x;
			if (dist < 0) dist = 0;
			r = value_off(el, nearest(b->style, t.s, t.len, dist));
		} else {
			float sh = doc->u.doc->focus == el ?
				field_shift(b->style, &t, k, b->w) : 0;

			r = value_off(el, nearest(b->style, t.s, t.len,
				x - (b->x - sh)));
		}
	}
	buf_free(&t);
	return r;
}

int soie_field_move(soie_node *doc, soie_node *el, int off, int how)
{
	const struct box *b;
	struct buf t = { 0 };
	struct row *rw;
	size_t k;
	int nr, i, r;

	if (doc->type != SOIE_DOCUMENT || !el || el->type != SOIE_ELEMENT ||
	    (el->tag != TAG_TEXTAREA && !is_ce_el(el)) || !(b = element_box(el)))
		return -1;
	field_shown(el, &t);
	k = off < 0 || (size_t)off > t.len ? t.len : (size_t)off;
	nr = wrap_rows(el, b->style, t.s, t.len, b->w, &rw);
	i = row_of(rw, nr, k);
	switch (how) {
	case SOIE_FIELD_HOME:
		r = (int)rw[i].at;
		break;
	case SOIE_FIELD_END:
		r = (int)(rw[i].at + rw[i].len);
		break;
	case SOIE_FIELD_UP:
	case SOIE_FIELD_DOWN: {
		float x = row_x(b->style, t.s, &rw[i], k, 0);
		int to = i + (how == SOIE_FIELD_UP ? -1 : 1);

		if (to < 0)
			r = 0;
		else if (to >= nr)
			r = (int)t.len;
		else
			r = (int)(rw[to].at + nearest(b->style, t.s + rw[to].at,
				rw[to].len, x));
		break;
	}
	default:
		r = (int)k;
	}
	free(rw);
	buf_free(&t);
	return r;
}

void paint_control(struct canvas *c, const struct box *b)
{
	const soie_node *n = b->node;
	const struct style *st = b->style;
	const char *type = soie_element_get_attr(n, "type"), *v;
	unsigned char fg[4];
	struct fontm m;
	struct buf text = { 0 };
	float base, x = b->x, tw;
	int focused = n->doc->u.doc->focus == n;

	color_to_rgba(st->v[P_COLOR].u.color, fg);
	font_metrics(st, &m);
	base = b->y + (b->h - m.ascent - m.descent) / 2 + m.ascent;
	if (n->tag == TAG_INPUT && type && (ascii_ieq(type, "checkbox") ||
					    ascii_ieq(type, "radio"))) {
		/* the colours of Firefox's and Chrome's, not the text's:
		 * a gray ring on white, the accent blue when checked */
		static const unsigned char ring[4] = { 118, 118, 118, 255 },
			white[4] = { 255, 255, 255, 255 },
			accent[4] = { 0, 117, 255, 255 };
		int checked = soie_element_get_attr(n, "checked") != NULL;
		float s = b->w < b->h ? b->w : b->h, x0 = b->x, y0 = b->y;

		if (ascii_ieq(type, "radio")) {
			fill_round(c, x0, y0, s, s, s / 2,
				checked ? accent : ring);
			fill_round(c, x0 + 1, y0 + 1, s - 2, s - 2,
				(s - 2) / 2, white);
			if (checked)
				fill_round(c, x0 + s * 0.25f, y0 + s * 0.25f,
					s * 0.5f, s * 0.5f, s * 0.25f, accent);
			return;
		}
		if (!checked) {
			fill_round(c, x0, y0, s, s, 2, ring);
			fill_round(c, x0 + 1, y0 + 1, s - 2, s - 2, 1.5f,
				white);
		} else {
			/* a tick, in fractions of the box */
			static const float tick[12] = { .20f, .52f, .40f, .70f,
				.78f, .28f, .88f, .40f, .40f, .88f, .10f, .62f };
			float p[12];
			int i;

			for (i = 0; i < 12; i += 2) {
				p[i] = x0 + tick[i] * s;
				p[i + 1] = y0 + tick[i + 1] * s;
			}
			fill_round(c, x0, y0, s, s, 2, accent);
			fill_polygon(c, p, 6, white);
		}
		return;
	}
	if (n->tag != TAG_INPUT && n->tag != TAG_SELECT &&
	    n->tag != TAG_TEXTAREA) {
		/* progress and meter: a rounded track, filled up to the
		 * value (none: nothing filled) */
		static const unsigned char track[4] = { 233, 233, 237, 255 },
			edge[4] = { 143, 143, 157, 255 },
			blue[4] = { 0, 96, 223, 255 },
			green[4] = { 23, 163, 74, 255 };
		float mn = n->name[0] == 'm' ? control_num(n, "min", 0) : 0;
		float mx = control_num(n, "max", 1);
		float val = control_num(n, "value", mn), f;

		f = mx > mn ? (val - mn) / (mx - mn) : 0;
		f = f < 0 ? 0 : f > 1 ? 1 : f;
		fill_round(c, b->x, b->y, b->w, b->h, b->h / 2, edge);
		fill_round(c, b->x + 1, b->y + 1, b->w - 2, b->h - 2,
			b->h / 2 - 1, track);
		if (f * b->w >= b->h)
			fill_round(c, b->x, b->y, f * b->w, b->h, b->h / 2,
				n->name[0] == 'm' ? green : blue);
		return;
	}
	if (n->tag == TAG_INPUT && type && ascii_ieq(type, "range")) {
		/* a track with its thumb where the value is */
		static const unsigned char track[4] = { 233, 233, 237, 255 },
			edge[4] = { 143, 143, 157, 255 },
			blue[4] = { 0, 96, 223, 255 },
			thumb[4] = { 103, 103, 116, 255 };
		float mn = control_num(n, "min", 0), mx = control_num(n, "max",
			100);
		float val = control_num(n, "value", (mn + mx) / 2), f;
		float th = b->h < 16 ? b->h : 16, ty = b->y + (b->h - 6) / 2;

		f = mx > mn ? (val - mn) / (mx - mn) : 0;
		f = f < 0 ? 0 : f > 1 ? 1 : f;
		fill_round(c, b->x, ty, b->w, 6, 3, edge);
		fill_round(c, b->x + 1, ty + 1, b->w - 2, 4, 2, track);
		fill_round(c, b->x, ty, th / 2 + f * (b->w - th), 6, 3, blue);
		fill_round(c, b->x + f * (b->w - th), b->y + (b->h - th) / 2,
			th, th, th / 2, thumb);
		return;
	}
	if (n->tag == TAG_INPUT && type && ascii_ieq(type, "color")) {
		/* the color it holds, black by default */
		static const unsigned char edge[4] = { 118, 118, 118, 255 };
		unsigned char col[4] = { 0, 0, 0, 255 };

		v = soie_element_get_attr(n, "value");
		if (v && *v == '#' && strlen(v) == 7) {
			unsigned long x24 = strtoul(v + 1, NULL, 16);

			col[0] = (unsigned char)(x24 >> 16);
			col[1] = (unsigned char)(x24 >> 8);
			col[2] = (unsigned char)x24;
		}
		fill_rect(c, b->x, b->y, b->w, b->h, edge);
		fill_rect(c, b->x + 1, b->y + 1, b->w - 2, b->h - 2, col);
		return;
	}
	if (n->tag == TAG_INPUT && type && ascii_ieq(type, "file")) {
		static const unsigned char face[4] = { 233, 233, 237, 255 },
			edge[4] = { 143, 143, 157, 255 };
		static const char label[] = "Browse\xe2\x80\xa6";
		static const char none[] = "No file selected.";
		const char *val = soie_element_get_attr(n, "value");
		const char *shown = none;
		float bw = text_width(st, label, sizeof(label) - 1) + 10;

		if (val && *val) {
			const char *p = val, *s;
			for (s = val; *s; s++)
				if (*s == '/' || *s == '\\')
					p = s + 1;
			if (*p)
				shown = p;
		}
		fill_round(c, b->x, b->y, bw, b->h, 4, edge);
		fill_round(c, b->x + 1, b->y + 1, bw - 2, b->h - 2, 3, face);
		paint_text(c, st, label, sizeof(label) - 1, b->x + 5, base);
		paint_text(c, st, shown, strlen(shown), b->x + bw + 5, base);
		return;
	}
	if (n->tag == TAG_SELECT && (soie_element_get_attr(n, "multiple") ||
	    control_num(n, "size", 1) > 1)) {
		/* a list box: its first options, one a row */
		const soie_node *o = n->first;
		float lh = m.normal_lh + 4, y = b->y;

		while (o && o != n && y + lh <= b->y + b->h + 1) {
			if (is_html(o, TAG_OPTION)) {
				const soie_node *t;

				text.len = 0;
				for (t = o->first; t; t = t->next)
					if (t->type == SOIE_TEXT)
						buf_add(&text, t->u.text.data,
							t->u.text.len);
				paint_text(c, st, text.s ? text.s : "", text.len,
					x + 4, y + 2 + m.ascent);
				y += lh;
			}
			if (o->first && !is_html(o, TAG_OPTION)) {
				o = o->first;
				continue;
			}
			while (o != n && !o->next)
				o = o->parent;
			if (o != n)
				o = o->next;
		}
		buf_free(&text);
		return;
	}
	if (n->tag == TAG_SELECT) {
		/* the chosen option and a chevron */
		float ax = b->x + b->w - 11, ay = b->y + b->h / 2 - 2;
		float p[12];

		option_text(n, &text);
		paint_text(c, st, text.s, text.len, x, base);
		p[0] = ax, p[1] = ay;
		p[2] = ax + 4, p[3] = ay + 4;
		p[4] = ax + 8, p[5] = ay;
		p[6] = ax + 8, p[7] = ay + 1.6f;
		p[8] = ax + 4, p[9] = ay + 5.6f;
		p[10] = ax, p[11] = ay + 1.6f;
		fill_polygon(c, p, 6, fg);
		buf_free(&text);
		return;
	}
	if (n->tag == TAG_TEXTAREA) {
		/* its lines, wrapped, from the first that keeps the caret
		 * in sight */
		float lh = m.ascent + m.descent;
		size_t k = 0, lo = 0, hi = 0;
		struct row *rw;
		int i, nr, cr, cx0, cy0, cx1, cy1;

		field_shown(n, &text);
		if (focused) {
			size_t a = shown_off(n, n->doc->u.doc->anchor, text.len);

			k = shown_off(n, n->doc->u.doc->caret, text.len);
			lo = a < k ? a : k;
			hi = a < k ? k : a;
		}
		nr = wrap_rows(n, st, text.s, text.len, b->w, &rw);
		cr = row_of(rw, nr, k);
		base = b->y + m.ascent;
		/* inside its padding box */
		cx0 = c->cx0, cy0 = c->cy0, cx1 = c->cx1, cy1 = c->cy1;
		clip_to(&c->cx0, (int)(b->x - b->p[3] - c->ox), 1);
		clip_to(&c->cx1, (int)(b->x + b->w + b->p[1] - c->ox + 1), 0);
		clip_to(&c->cy0, (int)(b->y - b->p[0] - c->oy), 1);
		clip_to(&c->cy1, (int)(b->y + b->h + b->p[2] - c->oy + 1), 0);
		int dir_rtl = kw(st, P_DIRECTION, "rtl");
		for (i = first_row(cr, b->h, lh);
		     i < nr && base < b->y + b->h + m.ascent; i++) {
			const char *s = text.s + rw[i].at;
			size_t at = rw[i].at, ll = rw[i].len;
			int rtl = paint_text_is_rtl(st, s, ll);
			float lw = text_width(st, s, ll);
			float lx = (dir_rtl && lw < b->w) ?
				(b->x + b->w - lw) : x;

			if (lo < hi && lo <= at + ll && hi > at)
				paint_selected(c, st, s, lo > at ? lo - at : 0,
					hi > at + ll ? ll : hi - at, lx, lw,
					base - m.ascent, lh, hi > at + ll, rtl);
			paint_text(c, st, s, ll, lx, base);
			if (focused && lo == hi && i == cr) {
				size_t sub = k > at ? (k - at <= ll ? k - at : ll) : 0;
				float cx;
				if (ll == 0 && rtl) {
					cx = b->x + b->w - 2.0f;
					if (cx < b->x) cx = b->x;
				} else if (rtl) {
					cx = lx + lw - text_width(st, s, sub);
					if (cx < lx) cx = lx;
				} else {
					cx = lx + row_x(st, text.s, &rw[i], k, b->w);
				}
				paint_caret(c, cx, base - m.ascent, lh, fg, rtl, s, sub);
			}
			base += lh;
		}
		c->cx0 = cx0, c->cy0 = cy0, c->cx1 = cx1, c->cy1 = cy1;
		free(rw);
		buf_free(&text);
		return;
	}
	if (type && (ascii_ieq(type, "submit") || ascii_ieq(type, "reset") ||
		     ascii_ieq(type, "button"))) {
		v = soie_element_get_attr(n, "value");
		if (!v)
			v = ascii_ieq(type, "reset") ? "Reset" :
				ascii_ieq(type, "submit") ? "Submit" : "";
		tw = text_width(st, v, strlen(v));
		paint_text(c, st, v, strlen(v), x + (b->w - tw) / 2, base);
		return;
	}
	field_shown(n, &text);
	v = text.s;
	if (!*v && !focused &&
	    (v = soie_element_get_attr(n, "placeholder"))) {
		/* the text's colour, faded as browsers do (Firefox 0.54) */
		float a = c->alpha;
		size_t pl = strlen(v);
		float px = x;

		if (kw(st, P_DIRECTION, "rtl")) {
			float pw = text_width(st, v, pl);
			if (pw < b->w)
				px = b->x + b->w - pw;
		}
		c->alpha *= 0.55f;
		paint_text(c, st, v, pl, px, base);
		c->alpha = a;
		buf_free(&text);
		return;
	}
	{
		int cx0 = c->cx0, cx1 = c->cx1;
		int l = (int)(b->x - b->p[3] - c->ox);
		int r = (int)(b->x + b->w + b->p[1] - c->ox + 1);
		size_t k = 0, a = 0;
		int dir_rtl = kw(st, P_DIRECTION, "rtl");
		int rtl = paint_text_is_rtl(st, v, text.len);
		float total_w = text_width(st, v, text.len);
		float tx = x;

		if (l > c->cx0)
			c->cx0 = l;
		if (r < c->cx1)
			c->cx1 = r;
		if (focused) {
			k = shown_off(n, n->doc->u.doc->caret, text.len);
			a = shown_off(n, n->doc->u.doc->anchor, text.len);
		}
		if (rtl) {
			float right_x = dir_rtl ? (b->x + b->w) :
				(total_w <= b->w ? x + total_w : b->x + b->w);
			if (focused && total_w > b->w) {
				float d = text_width(st, v, k);
				if (d > b->w)
					right_x += d - b->w;
			}
			tx = right_x - total_w;
		} else {
			float sh = focused ? field_shift(st, &text, k, b->w) : 0;
			tx = x - sh;
		}
		if (a != k)
			paint_selected(c, st, v, a < k ? a : k, a < k ? k : a,
				tx, total_w, base - m.ascent,
				m.ascent + m.descent, 0, rtl);
		paint_text(c, st, v, text.len, tx, base);
		if (focused && a == k) {
			float cx;
			if (text.len == 0 && rtl) {
				cx = b->x + b->w - 2.0f;
				if (cx < b->x) cx = b->x;
			} else if (rtl) {
				cx = tx + total_w - text_width(st, v, k);
				if (cx < tx) cx = tx;
			} else {
				cx = tx + text_width(st, v, k);
			}
			paint_caret(c, cx, base - m.ascent,
				m.ascent + m.descent, fg, rtl, v, k);
		}
		c->cx0 = cx0;
		c->cx1 = cx1;
	}
	buf_free(&text);
}
