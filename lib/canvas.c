/*
 * The 2D canvas (soie/canvas.h): the bitmap of a <canvas> element and
 * what CanvasRenderingContext2D draws on it.
 *
 * A bitmap holds colors times alpha (premultiplied): compositing is
 * then one formula per operation, exact on transparent pixels. Every
 * shape goes the same way: a polygon in bitmap pixels (curves cut
 * into lines, strokes into their outline, by svg.c's filler), its
 * coverage as a mask of bytes, then the paint (a color, a gradient, a
 * pattern, an image) composited through the mask, the clip and the
 * global alpha. A shadow is the same mask moved and blurred.
 *
 * Paths are kept in bitmap pixels, transformed as they are built; the
 * width of a stroke takes the transform's scale when it is drawn (the
 * mean of the two axes: a stroke under a skew or two different scales
 * keeps a round pen, browsers flatten it).
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <png.h>		/* first: libpng 1.2 wants its own setjmp.h */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>
#include "internal.h"
#include "paint.h"
#include "image.h"
#include "font.h"
#include "soie/canvas.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAX_SIDE 8192
#define MAX_AREA ((size_t)16 << 20)	/* pixels of one bitmap */
#define BUDGET ((size_t)256 << 20)	/* bytes of all of them */
#define MAX_POINTS (1 << 20)		/* of a path */
#define MAX_EDGES (1 << 21)		/* of a stroke's outline */
#define MAX_SAVES (1 << 16)
#define MAX_BLUR 150
#define MAX_SHIFT 1e6		/* a shadow's offset */
#define TOL 0.1		/* pixels between a curve and its lines */

struct mat {
	double a, b, c, d, e, f;	/* x' = a x + c y + e */
};

struct pt {
	float x, y;
	unsigned char move;	/* a subpath starts here */
	unsigned char closed;	/* one ends here, closed */
};

struct path {
	struct pt *v;
	int n, cap;
};

/* A clip: the part of each pixel that drawing reaches, shared by the
 * states saved with it */
struct clip {
	int refs;
	unsigned char a[1];
};

enum { G_COLOR, G_LINEAR, G_RADIAL, G_CONIC, G_PATTERN, G_IMAGE };

struct paint {
	int kind;
	unsigned char rgba[4];		/* straight */
	double g[6];			/* a gradient's points */
	unsigned char (*lut)[4];	/* its 256 colors, premultiplied */
	unsigned char *px;		/* a pattern's pixels, its own */
	int pw, ph, repeat;
};

struct c2d {
	soie_node *el;
	int w, h;
	unsigned char *px;	/* NULL: too large, or no memory */
	int image;		/* a script's image, not a canvas */
	unsigned char *enc;	/* its file, to decode when it is drawn */
	size_t enclen;
	int drawn;		/* an image: a canvas took its pixels */
	int begged;		/* a canvas: its bitmap was asked for once */
	int tainted;		/* its pixels may not be read */
	int dirty;		/* drawn on since it was painted */
	struct mat m;
	float lw, miter, alpha, dash_off, sh_blur, sh_x, sh_y;
	int cap, join, comp, smooth;
	unsigned char sh[4];
	float *dash;
	int ndash;
	struct paint paint[2];	/* fill, stroke */
	struct clip *clip;	/* NULL: all of the bitmap */
	struct clip **saved;
	int nsaved, capsaved, oversaved;
	struct path path, spare;
	/* the style of its font, while the document's styles stay */
	char *font;
	const struct style *font_st;
	unsigned long font_rules, font_gen, font_changes;
};

static struct c2d **all;
static int nall, capall;
static struct c2d *last;
static struct c2d *fresh;	/* the image decoded last: its pixels wait
				 * for the next one */
static size_t total;		/* bytes of the bitmaps, patterns, clips, paths */

/* The pixels of something to draw */
struct bits {
	const unsigned char *px;
	int w, h;
	int straight;		/* alpha not multiplied in */
	int clean;
	unsigned char *own;	/* to free */
};

/* What is composited: its color at a pixel */
struct src {
	int kind;
	int col[4];		/* premultiplied, the alpha in */
	int alpha;		/* the global alpha, 0 to 256 */
	const struct paint *p;
	struct mat inv;		/* bitmap pixels to the paint's space */
	const unsigned char *px;
	int pw, ph, repeat, smooth, straight;
	double x0, y0, x1, y1;	/* an image: the rect its samples stay in */
};

struct mask {
	int x, y, w, h;
	unsigned char *a;
	/* by row, the columns with some coverage: from, to. NULL: not
	 * known, all of them may have. a's memory, when not NULL. */
	int *ext;
};

/* Matrices */

static const struct mat identity = { 1, 0, 0, 1, 0, 0 };

/* A double as a float: one past a float's reach stays at its end */
static float f32(double v)
{
	return v > 1e30 ? 1e30f : v < -1e30 ? -1e30f : (float)v;
}

static void apply(const struct mat *m, double x, double y, float *ox,
	float *oy)
{
	*ox = f32(m->a * x + m->c * y + m->e);
	*oy = f32(m->b * x + m->d * y + m->f);
}

static int invert(const struct mat *m, struct mat *o)
{
	double det = m->a * m->d - m->b * m->c;

	if (!isfinite(det) || fabs(det) < 1e-12)
		return 0;
	o->a = m->d / det;
	o->b = -m->b / det;
	o->c = -m->c / det;
	o->d = m->a / det;
	o->e = -(o->a * m->e + o->c * m->f);
	o->f = -(o->b * m->e + o->d * m->f);
	return 1;
}

/* m after n: n's space into m's */
static void mul(struct mat *o, const struct mat *m, const struct mat *n)
{
	struct mat r;

	r.a = m->a * n->a + m->c * n->b;
	r.b = m->b * n->a + m->d * n->b;
	r.c = m->a * n->c + m->c * n->d;
	r.d = m->b * n->c + m->d * n->d;
	r.e = m->a * n->e + m->c * n->f + m->e;
	r.f = m->b * n->e + m->d * n->f + m->f;
	*o = r;
}

/* Pixels a unit: the larger axis for curves, the mean for a pen */
static double scale_max(const struct mat *m)
{
	double x = m->a * m->a + m->b * m->b, y = m->c * m->c + m->d * m->d;

	return sqrt(x > y ? x : y);
}

static double scale_mean(const struct mat *m)
{
	return sqrt(fabs(m->a * m->d - m->b * m->c));
}

/* The canvases */

static int is_canvas(const soie_node *el)
{
	return el && el->type == SOIE_ELEMENT && el->ns == SOIE_NS_HTML &&
		!strcmp(el->name, "canvas");
}

static struct c2d *find(const soie_node *el)
{
	int i;

	if (last && last->el == el)
		return last;
	for (i = 0; i < nall; i++)
		if (all[i]->el == el)
			return last = all[i];
	return NULL;
}

/* A width or height attribute: HTML's non-negative integers */
static int attr_size(const soie_node *el, const char *name, int dflt)
{
	const char *a = soie_element_get_attr(el, name);
	long v = 0;

	if (!a)
		return dflt;
	while (*a == ' ' || *a == '\t' || *a == '\n' || *a == '\f' ||
	       *a == '\r')
		a++;
	if (*a == '+')
		a++;
	if (*a < '0' || *a > '9')
		return dflt;
	for (; *a >= '0' && *a <= '9' && v < 1 << 24; a++)
		v = v * 10 + (*a - '0');
	return (int)v;
}

static void clip_drop(struct c2d *c, struct clip *k)
{
	if (k && !--k->refs) {
		total -= (size_t)c->w * (size_t)c->h;
		free(k);
	}
}

static void paint_clear(struct paint *p)
{
	if (p->px)
		total -= (size_t)p->pw * (size_t)p->ph * 4;
	free(p->px);
	free(p->lut);
	memset(p, 0, sizeof(*p));
	p->rgba[3] = 255;	/* black */
}

static void pixels_drop(struct c2d *c)
{
	if (c->px)
		total -= (size_t)c->w * (size_t)c->h * 4;
	free(c->px);
	c->px = NULL;
}

static void file_drop(struct c2d *c)
{
	if (c->enc)
		total -= c->enclen;
	free(c->enc);
	c->enc = NULL;
	c->enclen = 0;
}

/* Pixels for a w x h bitmap, transparent, when it may have them */
static void bitmap(struct c2d *c, int w, int h)
{
	size_t size = (size_t)w * (size_t)h * 4;

	pixels_drop(c);
	c->w = w;
	c->h = h;
	if (w <= 0 || h <= 0 || w > MAX_SIDE || h > MAX_SIDE ||
	    (size_t)w * (size_t)h > MAX_AREA || total + size > BUDGET)
		return;
	if ((c->px = calloc(size, 1)))
		total += size;
}

/* The state of a new context; the bitmap's size is not set here */
static void state_reset(struct c2d *c)
{
	int i;

	clip_drop(c, c->clip);
	c->clip = NULL;
	for (i = 0; i < c->nsaved; i++)
		clip_drop(c, c->saved[i]);
	c->nsaved = c->oversaved = 0;
	c->path.n = c->spare.n = 0;
	c->m = identity;
	c->lw = 1;
	c->miter = 10;
	c->alpha = 1;
	c->dash_off = c->sh_blur = c->sh_x = c->sh_y = 0;
	c->cap = c->join = c->comp = 0;
	c->smooth = 1;
	memset(c->sh, 0, 4);
	c->ndash = 0;
	paint_clear(&c->paint[0]);
	paint_clear(&c->paint[1]);
}

static void touched(struct c2d *c)
{
	if (c->dirty)
		return;
	c->dirty = 1;
	/* what the host looks at to paint again without a layout */
	if (c->el->doc && c->el->doc->type == SOIE_DOCUMENT)
		c->el->doc->u.doc->scrolls++;
}

static void reset(struct c2d *c)
{
	/* the clips are as large as the old bitmap: dropped first */
	state_reset(c);
	c->begged = 0;
	bitmap(c, attr_size(c->el, "width", 300), attr_size(c->el, "height",
		150));
	/* tainted, it stays so: as the other browsers */
	touched(c);
}

static struct c2d *entry(soie_node *el)
{
	struct c2d *c = calloc(1, sizeof(*c));

	if (!c)
		return NULL;
	if (nall == capall) {
		capall = capall ? capall * 2 : 8;
		all = xrealloc(all, (size_t)capall * sizeof(*all));
	}
	c->el = el;
	all[nall++] = c;
	return c;
}

/* The canvas of el, made when it had none; its bitmap follows the
 * element's size (a width attribute set without the setter) */
static struct c2d *get(soie_node *el)
{
	struct c2d *c = find(el);

	if (!c) {
		if (!is_canvas(el) || !(c = entry(el)))
			return NULL;
		reset(c);
	} else if (c->image) {
		return NULL;
	} else if (attr_size(el, "width", 300) != c->w ||
		   attr_size(el, "height", 150) != c->h) {
		reset(c);
	}
	return c;
}

/* A path's points go, out of the budget they were counted in */
static void path_free(struct path *p)
{
	total -= (size_t)p->cap * sizeof(*p->v);
	free(p->v);
	memset(p, 0, sizeof(*p));
}

/* el goes: its canvas, or its image, with it */
void canvas_forget(const soie_node *el)
{
	struct c2d *c;
	int i;

	if (!nall || !(c = find(el)))
		return;
	state_reset(c);
	paint_clear(&c->paint[0]);
	paint_clear(&c->paint[1]);
	pixels_drop(c);
	file_drop(c);
	if (fresh == c)
		fresh = NULL;
	free(c->dash);
	free(c->saved);
	path_free(&c->path);
	path_free(&c->spare);
	free(c->font);
	for (i = 0; all[i] != c; i++)
		;
	all[i] = all[--nall];
	last = NULL;
	free(c);
}

/* For the painter: the bitmap of canvas el, premultiplied; painted,
 * it is not dirty any more */
const unsigned char *canvas_bitmap(const soie_node *el, int *w, int *h)
{
	struct c2d *c = nall ? find(el) : NULL;

	if (!c || c->image || !c->px)
		return NULL;
	c->dirty = 0;
	*w = c->w;
	*h = c->h;
	return c->px;
}

/* For the damage: the boxes of doc's canvases drawn on since they
 * were painted */
void canvas_damage(soie_node *doc)
{
	int i;

	for (i = 0; i < nall; i++)
		if (all[i]->dirty && !all[i]->image && all[i]->el->doc == doc &&
		    element_box(all[i]->el)) {
			damage_node(doc, all[i]->el);
			all[i]->dirty = 0;
		}
}

/* Paths */

/* A path's points count in the budget: a page keeps as many canvases
 * as it likes, each with a path */
static void path_add(struct path *p, float x, float y, int move)
{
	if (!isfinite(x) || !isfinite(y) || p->n >= MAX_POINTS)
		return;
	if (p->n == p->cap) {
		size_t more = (size_t)(p->cap ? p->cap : 64) * sizeof(*p->v);

		if (total + more > BUDGET)
			return;
		total += more;
		p->cap = p->cap ? p->cap * 2 : 64;
		p->v = xrealloc(p->v, (size_t)p->cap * sizeof(*p->v));
	}
	p->v[p->n].x = x;
	p->v[p->n].y = y;
	p->v[p->n].move = (unsigned char)(move || !p->n);
	p->v[p->n].closed = 0;
	p->n++;
}

static void move_to(struct c2d *c, double x, double y)
{
	float dx, dy;

	apply(&c->m, x, y, &dx, &dy);
	path_add(&c->path, dx, dy, 1);
}

static void line_to(struct c2d *c, double x, double y)
{
	float dx, dy;

	apply(&c->m, x, y, &dx, &dy);
	path_add(&c->path, dx, dy, 0);
}

/* A cubic curve from p's last point, in bitmap pixels: as many lines
 * as keep them TOL from it (Wang's bound) */
static void cubic(struct path *p, float x1, float y1, float x2, float y2,
	float x, float y)
{
	float x0, y0, ax, ay, bx, by, l, l2;
	int i, n;

	if (!p->n)
		path_add(p, x1, y1, 1);
	if (!p->n)
		return;
	x0 = p->v[p->n - 1].x;
	y0 = p->v[p->n - 1].y;
	ax = x0 - 2 * x1 + x2;
	ay = y0 - 2 * y1 + y2;
	bx = x1 - 2 * x2 + x;
	by = y1 - 2 * y2 + y;
	l = sqrtf(ax * ax + ay * ay);
	l2 = sqrtf(bx * bx + by * by);
	if (l2 > l)
		l = l2;
	l = sqrtf(0.75f * l / (float)TOL);
	n = !(l >= 1) ? 1 : l > 512 ? 512 : (int)ceilf(l);
	for (i = 1; i <= n; i++) {
		float t = (float)i / (float)n, u = 1 - t;

		path_add(p, u * u * u * x0 + 3 * u * u * t * x1 +
			3 * u * t * t * x2 + t * t * t * x,
			u * u * u * y0 + 3 * u * u * t * y1 +
			3 * u * t * t * y2 + t * t * t * y, 0);
	}
}

static void quad(struct path *p, float x1, float y1, float x, float y)
{
	float x0, y0;

	if (!p->n)
		path_add(p, x1, y1, 1);
	if (!p->n)
		return;
	x0 = p->v[p->n - 1].x;
	y0 = p->v[p->n - 1].y;
	cubic(p, x0 + 2.0f / 3 * (x1 - x0), y0 + 2.0f / 3 * (y1 - y0),
		x + 2.0f / 3 * (x1 - x), y + 2.0f / 3 * (y1 - y), x, y);
}

/* arc() and ellipse(): from angle a0 to a1, a line from the current
 * point to its start */
static void arc(struct c2d *c, double x, double y, double rx, double ry,
	double rot, double a0, double a1, int ccw)
{
	double d = a1 - a0, r, step, cr = cos(rot), sr = sin(rot);
	int i, n;

	if (rx < 0 || ry < 0)
		return;
	if (!ccw) {
		if (d >= 2 * M_PI) {
			d = 2 * M_PI;
		} else {
			d = fmod(d, 2 * M_PI);
			if (d < 0)
				d += 2 * M_PI;
		}
	} else if (d <= -2 * M_PI) {
		d = -2 * M_PI;
	} else {
		d = fmod(d, 2 * M_PI);
		if (d > 0)
			d -= 2 * M_PI;
	}
	r = (rx > ry ? rx : ry) * scale_max(&c->m);
	step = r > TOL ? 2 * acos(1 - TOL / r) : M_PI / 8;
	if (!(step < M_PI / 8))
		step = M_PI / 8;
	n = step > 0 && fabs(d) < step * 4096 ? (int)ceil(fabs(d) / step) :
		4096;
	n = n < 1 ? 1 : n;
	for (i = 0; i <= n; i++) {
		double t = a0 + d * i / n, ex = rx * cos(t), ey = ry * sin(t);

		line_to(c, x + cr * ex - sr * ey, y + sr * ex + cr * ey);
	}
}

static void arc_to(struct c2d *c, double x1, double y1, double x2, double y2,
	double r)
{
	struct mat inv;
	double x0, y0, ax, ay, bx, by, la, lb, cross, th, dist, cx, cy, hx,
		hy, lh, a0, a1, d;

	if (r < 0)
		return;
	if (!c->path.n) {
		move_to(c, x1, y1);
		return;
	}
	if (!invert(&c->m, &inv)) {
		line_to(c, x1, y1);
		return;
	}
	x0 = inv.a * c->path.v[c->path.n - 1].x +
		inv.c * c->path.v[c->path.n - 1].y + inv.e;
	y0 = inv.b * c->path.v[c->path.n - 1].x +
		inv.d * c->path.v[c->path.n - 1].y + inv.f;
	ax = x0 - x1;
	ay = y0 - y1;
	bx = x2 - x1;
	by = y2 - y1;
	la = sqrt(ax * ax + ay * ay);
	lb = sqrt(bx * bx + by * by);
	cross = ax * by - ay * bx;
	if (r == 0 || la < 1e-9 || lb < 1e-9 ||
	    fabs(cross) < 1e-9 * la * lb) {
		line_to(c, x1, y1);
		return;
	}
	ax /= la;
	ay /= la;
	bx /= lb;
	by /= lb;
	d = ax * bx + ay * by;
	th = acos(d < -1 ? -1 : d > 1 ? 1 : d);
	dist = r / tan(th / 2);
	hx = ax + bx;
	hy = ay + by;
	lh = sqrt(hx * hx + hy * hy);
	cx = x1 + hx / lh * (r / sin(th / 2));
	cy = y1 + hy / lh * (r / sin(th / 2));
	a0 = atan2(y1 + ay * dist - cy, x1 + ax * dist - cx);
	a1 = atan2(y1 + by * dist - cy, x1 + bx * dist - cx);
	d = a1 - a0;
	while (d > M_PI)
		d -= 2 * M_PI;
	while (d < -M_PI)
		d += 2 * M_PI;
	line_to(c, x1 + ax * dist, y1 + ay * dist);
	arc(c, cx, cy, r, r, 0, a0, a0 + d, d < 0);
}

/* closePath(): back to the subpath's start, where a new one begins */
static void close_path(struct c2d *c)
{
	struct path *p = &c->path;
	int i;

	if (!p->n)
		return;
	for (i = p->n - 1; !p->v[i].move; i--)
		;
	if (i == p->n - 1)
		return;
	path_add(p, p->v[i].x, p->v[i].y, 0);
	p->v[p->n - 1].closed = 1;
	path_add(p, p->v[i].x, p->v[i].y, 1);
}

static void rect(struct c2d *c, double x, double y, double w, double h)
{
	move_to(c, x, y);
	line_to(c, x + w, y);
	line_to(c, x + w, y + h);
	line_to(c, x, y + h);
	close_path(c);
}

static void swapd(double *a, double *b)
{
	double t = *a;

	*a = *b;
	*b = t;
}

/* r: the radii of the top left, top right, bottom right and bottom
 * left corners */
/* radii: x then y, for the top left, top right, bottom right and
 * bottom left corners */
static void round_rect(struct c2d *c, double x, double y, double w, double h,
	const double *radii)
{
	double r[8], s = 1, k;
	int i;

	memcpy(r, radii, sizeof(r));
	for (i = 0; i < 8; i++)
		if (!(r[i] >= 0))
			return;
	if (w < 0) {
		x += w;
		w = -w;
		for (i = 0; i < 2; i++) {
			swapd(&r[i], &r[2 + i]);
			swapd(&r[6 + i], &r[4 + i]);
		}
	}
	if (h < 0) {
		y += h;
		h = -h;
		for (i = 0; i < 2; i++) {
			swapd(&r[i], &r[6 + i]);
			swapd(&r[2 + i], &r[4 + i]);
		}
	}
	/* corners that meet shrink together */
	if ((k = r[0] + r[2]) > w && k > 0)
		s = w / k;
	if ((k = r[6] + r[4]) > w && k > 0 && w / k < s)
		s = w / k;
	if ((k = r[1] + r[7]) > h && k > 0 && h / k < s)
		s = h / k;
	if ((k = r[3] + r[5]) > h && k > 0 && h / k < s)
		s = h / k;
	for (i = 0; i < 8; i++)
		r[i] *= s;
	move_to(c, x + r[0], y);
	line_to(c, x + w - r[2], y);
	arc(c, x + w - r[2], y + r[3], r[2], r[3], 0, -M_PI / 2, 0, 0);
	line_to(c, x + w, y + h - r[5]);
	arc(c, x + w - r[4], y + h - r[5], r[4], r[5], 0, 0, M_PI / 2, 0);
	line_to(c, x + r[6], y + h);
	arc(c, x + r[6], y + h - r[7], r[6], r[7], 0, M_PI / 2, M_PI, 0);
	line_to(c, x, y + r[1]);
	arc(c, x + r[0], y + r[1], r[0], r[1], 0, M_PI, 3 * M_PI / 2, 0);
	close_path(c);
}

/* The edges of p's subpaths, each one closed, for the filler */
static void fill_edges(const struct path *p, struct poly *out)
{
	int i, s = 0;

	for (i = 1; i <= p->n; i++) {
		if (i < p->n && !p->v[i].move) {
			poly_edge(out, p->v[i - 1].x, p->v[i - 1].y, p->v[i].x,
				p->v[i].y);
			continue;
		}
		if (i - s > 2)
			poly_edge(out, p->v[i - 1].x, p->v[i - 1].y, p->v[s].x,
				p->v[s].y);
		s = i;
	}
}

/* The part of the segment from x0 y0 to x1 y1 that is in box (x0 y0
 * x1 y1): from *ta to *tb along it, 0 to 1; 0 when none of it is */
static int seg_in(const double *box, double x0, double y0, double x1,
	double y1, double *ta, double *tb)
{
	double p[2], d[2], t0 = 0, t1 = 1;
	int k;

	p[0] = x0;
	p[1] = y0;
	d[0] = x1 - x0;
	d[1] = y1 - y0;
	for (k = 0; k < 2; k++) {
		double a, b;

		if (d[k] == 0) {
			if (p[k] < box[k] || p[k] > box[k + 2])
				return 0;
			continue;
		}
		a = (box[k] - p[k]) / d[k];
		b = (box[k + 2] - p[k]) / d[k];
		if (a > b) {
			double t = a;

			a = b;
			b = t;
		}
		t0 = a > t0 ? a : t0;
		t1 = b < t1 ? b : t1;
	}
	if (!(t0 < t1))
		return 0;
	*ta = t0;
	*tb = t1;
	return 1;
}

/* l further along the dashes (all_ their whole length), nothing
 * drawn: *k the dash there, *rem what is left of it */
static void dash_skip(const struct c2d *c, double scale, double all_,
	double l, int *k, double *rem)
{
	int n;

	l = fmod(l, all_);
	for (n = 0; l >= *rem && n < 2 * c->ndash + 2; n++) {
		l -= *rem;
		*k = (*k + 1) % c->ndash;
		*rem = c->dash[*k] * scale;
	}
	*rem = *rem > l ? *rem - l : 0;
}

/*
 * The segments of p as a pen draws them, dashed: the pattern starts
 * again at each subpath. Only what is in box is kept, where the pen
 * can mark what is drawn: a line of a million pixels has a canvas'
 * width of dashes, the others are counted, not made.
 */
static void stroke_segs(const struct c2d *c, const struct path *p,
	struct poly *out, double scale, const double *box)
{
	double all_ = 0, rem = 0;
	int i, k = 0, nd = c->ndash, from = 0, steps = 0;

	for (i = 0; i < nd; i++)
		all_ += c->dash[i] * scale;
	if (!(all_ > 0.01) || !isfinite(all_))
		nd = 0;
	for (i = 0; i < p->n && steps < MAX_POINTS; i++) {
		double x0, y0, x1, y1, dx, dy, bx, by, len, t, end, ta, tb;

		/* the last segment says how its subpath ended: one that
		 * only comes back to its start has two ends, not a join */
		if (i && (p->v[i].move) && out->n > from)
			out->e[out->n - 1].dir = p->v[i - 1].closed ? 2 : 1;
		if (p->v[i].move) {
			from = out->n;
			if (nd) {
				double off = fmod(c->dash_off * scale, all_);

				k = 0;
				rem = c->dash[0] * scale;
				dash_skip(c, scale, all_, off < 0 ? off + all_ :
					off, &k, &rem);
			}
			continue;
		}
		x0 = p->v[i - 1].x;
		y0 = p->v[i - 1].y;
		x1 = p->v[i].x;
		y1 = p->v[i].y;
		dx = x1 - x0;
		dy = y1 - y0;
		len = nd ? hypot(dx, dy) : 0;
		if (!seg_in(box, x0, y0, x1, y1, &ta, &tb)) {
			if (nd)
				dash_skip(c, scale, all_, len, &k, &rem);
			continue;
		}
		/* an end that is not cut is the point itself: the next
		 * segment starts there, and they join */
		bx = tb < 1 ? x0 + dx * tb : x1;
		by = tb < 1 ? y0 + dy * tb : y1;
		if (!nd) {
			poly_seg(out, (float)(ta > 0 ? x0 + dx * ta : x0),
				(float)(ta > 0 ? y0 + dy * ta : y0), (float)bx,
				(float)by);
			continue;
		}
		if (!(len > 0))
			continue;
		dash_skip(c, scale, all_, ta * len, &k, &rem);
		t = ta * len;
		end = tb * len;
		while (end - t > rem && steps++ < MAX_POINTS) {
			if (!(k & 1))
				poly_seg(out, (float)(x0 + dx * t / len),
					(float)(y0 + dy * t / len),
					(float)(x0 + dx * (t + rem) / len),
					(float)(y0 + dy * (t + rem) / len));
			t += rem;
			k = (k + 1) % nd;
			rem = c->dash[k] * scale;
		}
		if (!(k & 1))
			poly_seg(out, (float)(x0 + dx * t / len),
				(float)(y0 + dy * t / len), (float)bx, (float)by);
		rem = rem > end - t ? rem - (end - t) : 0;
		dash_skip(c, scale, all_, (1 - tb) * len, &k, &rem);
	}
	if (p->n && out->n > from)
		out->e[out->n - 1].dir = p->v[p->n - 1].closed ? 2 : 1;
}

/*
 * The outline of p's stroke, to fill nonzero. The pen is round in the
 * context's space, as the transform is now. One that turns and scales
 * alike leaves it round: the path is stroked as it is, the width
 * scaled. Any other (scale(4, 1), a skew) makes it an ellipse: the path
 * goes back through the transform, less its scale, is stroked there
 * and the outline comes here through it.
 */
static void stroke_edges(const struct c2d *c, const struct path *p,
	struct poly *out)
{
	static const char joins[] = "mrb", caps[] = "brs";
	struct poly segs, o;
	struct path q = *p;
	struct mat n = c->m, inv;
	double scale = scale_mean(&c->m), box[4], reach;
	int i, bent;

	memset(&segs, 0, sizeof(segs));
	memset(&o, 0, sizeof(o));
	if (!(c->lw * scale > 0) || !isfinite(scale))
		return;
	/* how far from its path the pen marks: half its width, more at
	 * the corner of a square cap and at the tip of a miter */
	reach = c->lw * scale / 2 * (c->join ? 1.5 : c->miter > 64 ? 64 :
		c->miter > 1.5 ? c->miter : 1.5) + 2;
	box[0] = box[1] = -1e30;
	box[2] = box[3] = 1e30;
	if (out->boxed)
		for (i = 0; i < 4; i++)
			box[i] = out->box[i] + (i < 2 ? -reach : reach);
	n.a /= scale;
	n.b /= scale;
	n.c /= scale;
	n.d /= scale;
	n.e = n.f = 0;
	bent = fabs(n.a * n.a + n.b * n.b - 1) > 1e-3 ||
		fabs(n.a * n.c + n.b * n.d) > 1e-3;
	if (bent) {
		if (!invert(&n, &inv) || p->n <= 0 ||
		    !(q.v = malloc((size_t)p->n * sizeof(*q.v))))
			return;
		for (i = 0; i < p->n; i++) {
			q.v[i] = p->v[i];
			apply(&inv, p->v[i].x, p->v[i].y, &q.v[i].x, &q.v[i].y);
		}
		o.flat = 1;
		/* there, what holds the box */
		for (i = 0; i < 4 && out->boxed; i++) {
			double bx = out->box[i & 1 ? 2 : 0];
			double by = out->box[i & 2 ? 3 : 1];
			double x = inv.a * bx + inv.c * by;
			double y = inv.b * bx + inv.d * by;

			box[0] = !i || x - reach < box[0] ? x - reach : box[0];
			box[1] = !i || y - reach < box[1] ? y - reach : box[1];
			box[2] = !i || x + reach > box[2] ? x + reach : box[2];
			box[3] = !i || y + reach > box[3] ? y + reach : box[3];
		}
	}
	stroke_segs(c, &q, &segs, scale, box);
	(bent ? &o : out)->max = MAX_EDGES;
	poly_stroke(bent ? &o : out, &segs, f32(c->lw * scale),
		joins[c->join], caps[c->cap], c->miter);
	/* each edge the way it was drawn: the winding is the same, or
	 * all of it the other way under a mirror */
	for (i = 0; i < o.n; i++) {
		const struct edge *e = &o.e[i];
		float x0, y0, x1, y1;

		apply(&n, e->x0, e->y0, &x0, &y0);
		apply(&n, e->x1, e->y1, &x1, &y1);
		if (e->dir > 0)
			poly_edge(out, x0, y0, x1, y1);
		else
			poly_edge(out, x1, y1, x0, y0);
	}
	if (bent)
		free(q.v);
	free(o.e);
	free(segs.e);
}

/* Masks */

static void mask_row(void *data, int y, const float *acc, int lo, int hi)
{
	struct mask *m = data;
	unsigned char *o = m->a + (size_t)y * (size_t)m->w;
	int i;

	for (i = lo; i < hi; i++)
		o[i] = acc[i] >= 1 ? 255 : acc[i] > 0 ?
			(unsigned char)(acc[i] * 255 + 0.5f) : 0;
	m->ext[2 * y] = lo;
	m->ext[2 * y + 1] = hi;
}

/* The coverage of p within x0 y0 x1 y1: m (m->ext to free), or 0 when
 * it has none (m is then empty). p's edges are moved. */
static int mask_make(struct mask *m, struct poly *p, int evenodd, int x0,
	int y0, int x1, int y1)
{
	float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f;
	int i;

	memset(m, 0, sizeof(*m));
	for (i = 0; i < p->n; i++) {
		const struct edge *e = &p->e[i];

		bx0 = fminf(bx0, fminf(e->x0, e->x1));
		bx1 = fmaxf(bx1, fmaxf(e->x0, e->x1));
		by0 = fminf(by0, e->y0);
		by1 = fmaxf(by1, e->y1);
	}
	if (!p->n)
		return 0;
	if (ifloor(bx0) > x0)
		x0 = ifloor(bx0);
	if (ifloor(by0) > y0)
		y0 = ifloor(by0);
	if (iceil(bx1) < x1)
		x1 = iceil(bx1);
	if (iceil(by1) < y1)
		y1 = iceil(by1);
	if (x1 <= x0 || y1 <= y0)
		return 0;
	m->x = x0;
	m->y = y0;
	m->w = x1 - x0;
	m->h = y1 - y0;
	if (!(m->ext = calloc(1, (size_t)m->h * 2 * sizeof(*m->ext) +
	    (size_t)m->w * (size_t)m->h))) {
		memset(m, 0, sizeof(*m));
		return 0;
	}
	m->a = (unsigned char *)(m->ext + (size_t)m->h * 2);
	for (i = 0; i < p->n; i++) {
		p->e[i].x0 -= (float)x0;
		p->e[i].x1 -= (float)x0;
		p->e[i].y0 -= (float)y0;
		p->e[i].y1 -= (float)y0;
	}
	poly_scan(p, evenodd, 0, 0, m->w, m->h, m->w, mask_row, m);
	return 1;
}

/* Sources */

/* A color byte times its alpha, rounded up as Firefox does: a color
 * that is not black stays so, and what getImageData() gives back is
 * never under what putImageData() took */
#define PM(c, a) div255((c) * (a) + 254)

/* A straight pixel of four bytes, premultiplied, into four ints */
static void premul(const unsigned char *s, int *o)
{
	o[0] = PM(s[0], s[3]);
	o[1] = PM(s[1], s[3]);
	o[2] = PM(s[2], s[3]);
	o[3] = s[3];
}

/* Pixel (x, y) of s's bitmap, wrapped where it repeats; 0 out of it */
static int texel(const struct src *s, int x, int y, int *o)
{
	const unsigned char *q;

	if (s->kind == G_IMAGE) {
		/* the edge's pixels again past the source rect */
		x = x < (int)s->x0 ? (int)s->x0 : x >= (int)s->x1 ?
			(int)s->x1 - 1 : x;
		y = y < (int)s->y0 ? (int)s->y0 : y >= (int)s->y1 ?
			(int)s->y1 - 1 : y;
	} else {
		if (s->repeat & 1)
			x = (x % s->pw + s->pw) % s->pw;
		if (s->repeat & 2)
			y = (y % s->ph + s->ph) % s->ph;
	}
	if (x < 0 || y < 0 || x >= s->pw || y >= s->ph) {
		o[0] = o[1] = o[2] = o[3] = 0;
		return 0;
	}
	q = s->px + ((size_t)y * (size_t)s->pw + (size_t)x) * 4;
	if (s->straight) {
		premul(q, o);
	} else {
		o[0] = q[0];
		o[1] = q[1];
		o[2] = q[2];
		o[3] = q[3];
	}
	return 1;
}

/* A gradient's position at (u, v) of its space; 0 where it paints
 * nothing */
static int grad_t(const struct paint *p, double u, double v, double *t)
{
	const double *g = p->g;

	if (p->kind == G_LINEAR) {
		double dx = g[2] - g[0], dy = g[3] - g[1], l = dx * dx + dy * dy;

		if (!(l > 0))
			return 0;
		*t = ((u - g[0]) * dx + (v - g[1]) * dy) / l;
	} else if (p->kind == G_CONIC) {
		double a = atan2(v - g[2], u - g[1]) - g[0];

		a = fmod(a, 2 * M_PI);
		*t = (a < 0 ? a + 2 * M_PI : a) / (2 * M_PI);
	} else {
		/* the last circle between the two, growing or shrinking
		 * from one to the other, that goes through the point */
		double cdx = g[3] - g[0], cdy = g[4] - g[1], dr = g[5] - g[2];
		double pdx = u - g[0], pdy = v - g[1];
		double a = cdx * cdx + cdy * cdy - dr * dr;
		double b = pdx * cdx + pdy * cdy + g[2] * dr;
		double cc = pdx * pdx + pdy * pdy - g[2] * g[2], d, w;

		if (!cdx && !cdy && !dr)
			return 0;
		if (fabs(a) < 1e-9) {
			if (!b)
				return 0;
			w = cc / (2 * b);
		} else {
			if ((d = b * b - a * cc) < 0)
				return 0;
			d = sqrt(d);
			w = (b + d) / a;
			if ((b - d) / a > w)
				w = (b - d) / a;
			if (g[2] + w * dr < 0)
				w = w == (b + d) / a ? (b - d) / a : (b + d) / a;
		}
		if (g[2] + w * dr < 0)
			return 0;
		*t = w;
	}
	return 1;
}

/* The color of s at bitmap pixel (x, y): premultiplied, 0 to 255 */
/* A place in a bitmap, near enough for ints: a pattern that comes
 * back every n pixels is the same there, anything else is as far out */
static double within(double u, int n)
{
	if (fabs(u) < 1e9)
		return u;
	return n > 0 ? fmod(u, n) : u < 0 ? -1e9 : 1e9;
}

static void src_at(const struct src *s, int x, int y, int *o)
{
	double u, v, t;
	int k;

	if (s->kind == G_COLOR) {
		o[0] = s->col[0];
		o[1] = s->col[1];
		o[2] = s->col[2];
		o[3] = s->col[3];
		return;
	}
	u = s->inv.a * (x + 0.5) + s->inv.c * (y + 0.5) + s->inv.e;
	v = s->inv.b * (x + 0.5) + s->inv.d * (y + 0.5) + s->inv.f;
	if (s->kind < G_PATTERN) {
		const unsigned char *q;

		if (!s->p->lut || !grad_t(s->p, u, v, &t)) {
			o[0] = o[1] = o[2] = o[3] = 0;
			return;
		}
		q = s->p->lut[!(t > 0) ? 0 : t >= 1 ? 255 : (int)(t * 255 + 0.5)];
		for (k = 0; k < 4; k++)
			o[k] = q[k];
	} else if (u != u || v != v) {
		o[0] = o[1] = o[2] = o[3] = 0;
	} else if (!s->smooth) {
		/* the pixel the point is in; on the line between two, the
		 * one before, as Firefox takes it */
		u = within(u, s->kind == G_PATTERN && (s->repeat & 1) ? s->pw : 0);
		v = within(v, s->kind == G_PATTERN && (s->repeat & 2) ? s->ph : 0);
		texel(s, (int)ceil(u) - 1, (int)ceil(v) - 1, o);
	} else {
		/* between the four pixels around */
		int x0, y0, fx, fy, a[4], b[4], c[4], d[4];

		u = within(u, s->kind == G_PATTERN && (s->repeat & 1) ? s->pw : 0);
		v = within(v, s->kind == G_PATTERN && (s->repeat & 2) ? s->ph : 0);
		x0 = (int)floor(u - 0.5);
		y0 = (int)floor(v - 0.5);
		fx = (int)((u - 0.5 - x0) * 256);
		fy = (int)((v - 0.5 - y0) * 256);
		if (!fx && !fy) {
			texel(s, x0, y0, o);
		} else {
			texel(s, x0, y0, a);
			texel(s, x0 + 1, y0, b);
			texel(s, x0, y0 + 1, c);
			texel(s, x0 + 1, y0 + 1, d);
			for (k = 0; k < 4; k++)
				o[k] = ((a[k] * (256 - fx) + b[k] * fx) *
					(256 - fy) + (c[k] * (256 - fx) +
					d[k] * fx) * fy + 32768) >> 16;
		}
	}
	if (s->alpha < 256)
		for (k = 0; k < 4; k++)
			o[k] = (o[k] * s->alpha + 128) >> 8;
}

/* What fills (which 0) or strokes (1) now; 0 when it paints nothing */
static int src_paint(const struct c2d *c, struct src *s, int which)
{
	const struct paint *p = &c->paint[which];

	memset(s, 0, sizeof(*s));
	s->kind = p->kind;
	s->p = p;
	s->alpha = (int)(c->alpha * 256 + 0.5f);
	if (p->kind == G_COLOR) {
		unsigned char q[4];

		memcpy(q, p->rgba, 4);
		q[3] = (unsigned char)((float)q[3] * c->alpha + 0.5f);
		premul(q, s->col);
		return 1;
	}
	if (!invert(&c->m, &s->inv))
		return 0;
	if (p->kind == G_PATTERN) {
		if (!p->px)
			return 0;
		s->px = p->px;
		s->pw = p->pw;
		s->ph = p->ph;
		s->repeat = p->repeat;
		s->smooth = c->smooth && (c->m.a != 1 || c->m.d != 1 ||
			c->m.b || c->m.c || c->m.e != floor(c->m.e) ||
			c->m.f != floor(c->m.f));
	}
	return 1;
}

/* Compositing */

static int unbounded(int op)
{
	/* where the source is transparent these still change the
	 * bitmap: all of it, inside the clip */
	return op == SOIE_CANVAS_OP_IN || op == SOIE_CANVAS_OP_OUT ||
		op == SOIE_CANVAS_OP_DEST_IN ||
		op == SOIE_CANVAS_OP_DEST_ATOP || op == SOIE_CANVAS_OP_COPY;
}

/* A separable blend mode: source and backdrop colors, 0 to 1 */
static float blend_mode(int op, float s, float d)
{
	switch (op) {
	case SOIE_CANVAS_OP_MULTIPLY:
		return s * d;
	case SOIE_CANVAS_OP_SCREEN:
		return s + d - s * d;
	case SOIE_CANVAS_OP_OVERLAY:
		return d <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d);
	case SOIE_CANVAS_OP_DARKEN:
		return s < d ? s : d;
	case SOIE_CANVAS_OP_LIGHTEN:
		return s > d ? s : d;
	case SOIE_CANVAS_OP_DODGE:
		return d <= 0 ? 0 : s >= 1 ? 1 : fminf(1, d / (1 - s));
	case SOIE_CANVAS_OP_BURN:
		return d >= 1 ? 1 : s <= 0 ? 0 : 1 - fminf(1, (1 - d) / s);
	case SOIE_CANVAS_OP_HARD_LIGHT:
		return s <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d);
	case SOIE_CANVAS_OP_SOFT_LIGHT:
		if (s <= 0.5f)
			return d - (1 - 2 * s) * d * (1 - d);
		return d + (2 * s - 1) * ((d <= 0.25f ? ((16 * d - 12) * d +
			4) * d : sqrtf(d)) - d);
	case SOIE_CANVAS_OP_DIFFERENCE:
		return fabsf(s - d);
	case SOIE_CANVAS_OP_EXCLUSION:
		return s + d - 2 * s * d;
	}
	return s;
}

/* The blend modes that take the three channels together (Compositing
 * 1, 10.3): hue, saturation, color and luminosity of s on backdrop d */
static float lum(const float *c)
{
	return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2];
}

static float sat(const float *c)
{
	return fmaxf(c[0], fmaxf(c[1], c[2])) - fminf(c[0], fminf(c[1], c[2]));
}

/* c at luminosity l, kept in 0 to 1 */
static void set_lum(float *c, float l)
{
	float d = l - lum(c), n, x;
	int k;

	for (k = 0; k < 3; k++)
		c[k] += d;
	n = fminf(c[0], fminf(c[1], c[2]));
	x = fmaxf(c[0], fmaxf(c[1], c[2]));
	for (k = 0; k < 3; k++) {
		if (n < 0)
			c[k] = l + (c[k] - l) * l / (l - n);
		if (x > 1)
			c[k] = l + (c[k] - l) * (1 - l) / (x - l);
	}
}

/* c at saturation s */
static void set_sat(float *c, float s)
{
	float n = fminf(c[0], fminf(c[1], c[2]));
	float x = fmaxf(c[0], fmaxf(c[1], c[2]));
	int k;

	for (k = 0; k < 3; k++)
		c[k] = x > n ? (c[k] - n) * s / (x - n) : 0;
}

static void blend_color(int op, const float *s, const float *d, float *r)
{
	if (op == SOIE_CANVAS_OP_HUE || op == SOIE_CANVAS_OP_COLOR) {
		memcpy(r, s, 3 * sizeof(*r));
		if (op == SOIE_CANVAS_OP_HUE)
			set_sat(r, sat(d));
		set_lum(r, lum(d));
	} else {
		memcpy(r, d, 3 * sizeof(*r));
		if (op == SOIE_CANVAS_OP_SATURATION) {
			set_sat(r, sat(s));
			set_lum(r, lum(d));
		} else {
			set_lum(r, lum(s));
		}
	}
}

/* Source s over, in, out... backdrop d (Compositing 1, 9 and 10): all
 * premultiplied, 0 to 255 */
static void blend(int op, const int *s, const unsigned char *d, int *r)
{
	int sa = s[3], da = d[3], k;
	float fs[3], fd[3], fr[3] = { 0, 0, 0 };

	switch (op) {
	case SOIE_CANVAS_OP_OVER:
		for (k = 0; k < 4; k++)
			r[k] = s[k] + div255(d[k] * (255 - sa));
		break;
	case SOIE_CANVAS_OP_IN:
		for (k = 0; k < 4; k++)
			r[k] = div255(s[k] * da);
		break;
	case SOIE_CANVAS_OP_OUT:
		for (k = 0; k < 4; k++)
			r[k] = div255(s[k] * (255 - da));
		break;
	case SOIE_CANVAS_OP_ATOP:
		for (k = 0; k < 4; k++)
			r[k] = div255(s[k] * da + d[k] * (255 - sa));
		break;
	case SOIE_CANVAS_OP_DEST_OVER:
		for (k = 0; k < 4; k++)
			r[k] = d[k] + div255(s[k] * (255 - da));
		break;
	case SOIE_CANVAS_OP_DEST_IN:
		for (k = 0; k < 4; k++)
			r[k] = div255(d[k] * sa);
		break;
	case SOIE_CANVAS_OP_DEST_OUT:
		for (k = 0; k < 4; k++)
			r[k] = div255(d[k] * (255 - sa));
		break;
	case SOIE_CANVAS_OP_DEST_ATOP:
		for (k = 0; k < 4; k++)
			r[k] = div255(s[k] * (255 - da) + d[k] * sa);
		break;
	case SOIE_CANVAS_OP_LIGHTER:
		for (k = 0; k < 4; k++)
			r[k] = s[k] + d[k];
		break;
	case SOIE_CANVAS_OP_COPY:
		for (k = 0; k < 4; k++)
			r[k] = s[k];
		break;
	case SOIE_CANVAS_OP_XOR:
		for (k = 0; k < 4; k++)
			r[k] = div255(s[k] * (255 - da) + d[k] * (255 - sa));
		break;
	default:
		/* a blend mode, where the two overlap */
		for (k = 0; k < 3 && sa && da; k++) {
			fs[k] = (float)s[k] / (float)sa;
			fd[k] = (float)d[k] / (float)da;
			if (op < SOIE_CANVAS_OP_HUE)
				fr[k] = blend_mode(op, fs[k], fd[k]);
		}
		if (op >= SOIE_CANVAS_OP_HUE && sa && da)
			blend_color(op, fs, fd, fr);
		for (k = 0; k < 3; k++)
			r[k] = div255(s[k] * (255 - da) + d[k] * (255 - sa)) +
				(int)(fr[k] * (float)(sa * da) / 255 + 0.5f);
		r[3] = sa + da - div255(sa * da);
	}
	for (k = 0; k < 4; k++)
		if (r[k] > 255)
			r[k] = 255;
}

/* s through m onto the bitmap, by operation op */
static void composite(struct c2d *c, const struct mask *m,
	const struct src *s, int op)
{
	int all_ = unbounded(op);
	int solid = op == SOIE_CANVAS_OP_OVER && s->kind == G_COLOR;
	int x0 = all_ ? 0 : m->x, y0 = all_ ? 0 : m->y;
	int x1 = all_ ? c->w : m->x + m->w, y1 = all_ ? c->h : m->y + m->h;
	int x, y, k;

	if (x0 < 0)
		x0 = 0;
	if (y0 < 0)
		y0 = 0;
	if (x1 > c->w)
		x1 = c->w;
	if (y1 > c->h)
		y1 = c->h;
	for (y = y0; y < y1; y++) {
		const unsigned char *clip = c->clip ? c->clip->a + (size_t)y *
			(size_t)c->w : NULL;
		const unsigned char *cov = y >= m->y && y < m->y + m->h ?
			m->a + (size_t)(y - m->y) * (size_t)m->w : NULL;
		int xa = x0, xb = x1;
		unsigned char *d;

		/* only where the row has some of the shape */
		if (!all_ && m->ext) {
			const int *e = m->ext + (size_t)(y - m->y) * 2;

			if (m->x + e[0] > xa)
				xa = m->x + e[0];
			if (m->x + e[1] < xb)
				xb = m->x + e[1];
		}
		if (xa >= xb)
			continue;
		d = c->px + ((size_t)y * (size_t)c->w + (size_t)xa) * 4;
		for (x = xa; x < xb; x++, d += 4) {
			int a = cov && x >= m->x && x < m->x + m->w ?
				cov[x - m->x] : 0;
			int cl = clip ? clip[x] : 255, sc[4], r[4];

			if (!cl || (!a && !all_))
				continue;
			if (solid) {
				/* most of what is drawn, one color over the
				 * pixel: the same sums as below */
				const int *q = s->col;
				int sa = a < 255 ? div255(q[3] * a) : q[3];

				if (sa == 255 && cl == 255) {
					d[0] = (unsigned char)q[0];
					d[1] = (unsigned char)q[1];
					d[2] = (unsigned char)q[2];
					d[3] = 255;
					continue;
				}
				for (k = 0; k < 4; k++) {
					int v = (a < 255 ? div255(q[k] * a) :
						q[k]) + div255(d[k] * (255 - sa));

					if (cl < 255)
						v = div255(v * cl + d[k] *
							(255 - cl));
					d[k] = (unsigned char)v;
				}
				continue;
			}
			if (a) {
				src_at(s, x, y, sc);
				if (a < 255)
					for (k = 0; k < 4; k++)
						sc[k] = div255(sc[k] * a);
			} else {
				sc[0] = sc[1] = sc[2] = sc[3] = 0;
			}
			if (op == SOIE_CANVAS_OP_OVER && sc[3] == 255 &&
			    cl == 255) {
				d[0] = (unsigned char)sc[0];
				d[1] = (unsigned char)sc[1];
				d[2] = (unsigned char)sc[2];
				d[3] = 255;
				continue;
			}
			blend(op, sc, d, r);
			if (cl < 255)
				for (k = 0; k < 4; k++)
					r[k] = div255(r[k] * cl + d[k] *
						(255 - cl));
			for (k = 0; k < 4; k++)
				d[k] = (unsigned char)r[k];
		}
	}
}

static int has_shadow(const struct c2d *c)
{
	return c->sh[3] && (c->sh_blur > 0 || c->sh_x || c->sh_y);
}

/* The width of the boxes that blur a shadow; *pad how far they carry
 * it (SVG's width of a box for a deviation, three boxes for a
 * Gaussian of half the blur) */
static int shadow_boxes(const struct c2d *c, int *pad)
{
	int d = (int)floorf(c->sh_blur / 2 * 1.8799712f + 0.5f);

	*pad = d < 2 ? 0 : d * 3 / 2 + 1;
	return d;
}

/* Where what throws a shadow on the bitmap is: r, x0 y0 x1 y1. Never
 * more than the bitmap and the blur around it, however far the shadow
 * is thrown. */
static void shadow_from(const struct c2d *c, int *r)
{
	int pad, ox = (int)floorf(c->sh_x + 0.5f);
	int oy = (int)floorf(c->sh_y + 0.5f);

	shadow_boxes(c, &pad);
	r[0] = -ox - pad;
	r[1] = -oy - pad;
	r[2] = c->w - ox + pad;
	r[3] = c->h - oy + pad;
}

/* The shadow of s through m: the alpha of what is drawn, moved,
 * blurred, in the shadow's color */
static void shadow(struct c2d *c, const struct mask *m, const struct src *s)
{
	int pad, d = shadow_boxes(c, &pad), x, y, sc[4];
	struct mask sm;
	struct src ss;
	unsigned char q[4], *t;

	if (!has_shadow(c) || !m->a)
		return;
	sm.ext = NULL;
	sm.w = m->w + 2 * pad;
	sm.h = m->h + 2 * pad;
	sm.x = m->x - pad + (int)floorf(c->sh_x + 0.5f);
	sm.y = m->y - pad + (int)floorf(c->sh_y + 0.5f);
	if (!(sm.a = calloc((size_t)sm.w, (size_t)sm.h)))
		return;
	for (y = 0; y < m->h; y++)
		for (x = 0; x < m->w; x++) {
			int a = m->a[(size_t)y * (size_t)m->w + (size_t)x];

			if (!a)
				continue;
			src_at(s, m->x + x, m->y + y, sc);
			sm.a[(size_t)(y + pad) * (size_t)sm.w + (size_t)(x +
				pad)] = (unsigned char)div255(a * sc[3]);
		}
	if (pad && (t = malloc((size_t)(sm.w > sm.h ? sm.w : sm.h)))) {
		for (y = 0; y < sm.h; y++)
			blur_line(sm.a + (size_t)y * (size_t)sm.w, sm.w, 1, d, t);
		for (x = 0; x < sm.w; x++)
			blur_line(sm.a + x, sm.h, sm.w, d, t);
		free(t);
	}
	memset(&ss, 0, sizeof(ss));
	ss.kind = G_COLOR;
	ss.alpha = 256;
	memcpy(q, c->sh, 4);
	premul(q, ss.col);
	composite(c, &sm, &ss, c->comp);
	free(sm.a);
}

/* e, empty, for the edges of what is drawn in x0 y0 x1 y1: they are
 * cut to it, a pixel around */
static void poly_in(struct poly *e, int x0, int y0, int x1, int y1)
{
	memset(e, 0, sizeof(*e));
	e->boxed = 1;
	e->box[0] = (float)(x0 - 1);
	e->box[1] = (float)(y0 - 1);
	e->box[2] = (float)(x1 + 1);
	e->box[3] = (float)(y1 + 1);
}

/* The same in all that c's drawing needs: its bitmap, and where a
 * shadow on it comes from */
static void poly_for(const struct c2d *c, struct poly *e)
{
	int r[4], f[4];

	r[0] = r[1] = 0;
	r[2] = c->w;
	r[3] = c->h;
	if (has_shadow(c)) {
		shadow_from(c, f);
		r[0] = f[0] < r[0] ? f[0] : r[0];
		r[1] = f[1] < r[1] ? f[1] : r[1];
		r[2] = f[2] > r[2] ? f[2] : r[2];
		r[3] = f[3] > r[3] ? f[3] : r[3];
	}
	poly_in(e, r[0], r[1], r[2], r[3]);
}

/* p painted with s, shadow first: the shadow from a mask of its own,
 * where it comes from */
static void draw_poly(struct c2d *c, struct poly *p, int evenodd,
	const struct src *s, int op, int shadows)
{
	struct mask m;

	if (shadows && has_shadow(c) && p->n) {
		struct poly q = *p;
		int r[4];

		shadow_from(c, r);
		if ((q.e = malloc((size_t)p->n * sizeof(*q.e)))) {
			memcpy(q.e, p->e, (size_t)p->n * sizeof(*q.e));
			if (mask_make(&m, &q, evenodd, r[0], r[1], r[2], r[3])) {
				shadow(c, &m, s);
				free(m.ext);
			}
			free(q.e);
		}
	}
	mask_make(&m, p, evenodd, 0, 0, c->w, c->h);
	composite(c, &m, s, op);
	free(m.ext);
	touched(c);
}

static void fill_path(struct c2d *c, const struct path *p, int evenodd,
	int stroke)
{
	struct poly e;
	struct src s;

	if (!c->px || !src_paint(c, &s, stroke))
		return;
	poly_for(c, &e);
	if (stroke)
		stroke_edges(c, p, &e);
	else
		fill_edges(p, &e);
	draw_poly(c, &e, stroke ? 0 : evenodd, &s, c->comp, 1);
	free(e.e);
}

/* fillRect() and clearRect() on whole pixels, without a mask: what
 * games and charts do most. 0 when the general way is needed. */
static int rect_fast(struct c2d *c, double x, double y, double w, double h,
	int clear)
{
	const struct paint *p = &c->paint[0];
	double fx0 = c->m.a * x + c->m.e, fy0 = c->m.d * y + c->m.f;
	double fx1 = c->m.a * (x + w) + c->m.e, fy1 = c->m.d * (y + h) + c->m.f;
	int x0, y0, x1, y1, i, j, k, a, col[4];
	unsigned char q[4];

	if (c->m.b || c->m.c || fabs(fx0 - floor(fx0 + 0.5)) > 1e-4 ||
	    fabs(fy0 - floor(fy0 + 0.5)) > 1e-4 ||
	    fabs(fx1 - floor(fx1 + 0.5)) > 1e-4 ||
	    fabs(fy1 - floor(fy1 + 0.5)) > 1e-4 || !isfinite(fx0) ||
	    !isfinite(fx1) || !isfinite(fy0) || !isfinite(fy1))
		return 0;
	if (!clear && (p->kind != G_COLOR || has_shadow(c) ||
	    c->comp != SOIE_CANVAS_OP_OVER))
		return 0;
	/* as large as it likes: what is past the bitmap is past it */
	fx0 = fx0 < -1 ? -1 : fx0 > c->w + 1 ? c->w + 1 : fx0;
	fx1 = fx1 < -1 ? -1 : fx1 > c->w + 1 ? c->w + 1 : fx1;
	fy0 = fy0 < -1 ? -1 : fy0 > c->h + 1 ? c->h + 1 : fy0;
	fy1 = fy1 < -1 ? -1 : fy1 > c->h + 1 ? c->h + 1 : fy1;
	x0 = (int)floor((fx0 < fx1 ? fx0 : fx1) + 0.5);
	x1 = (int)floor((fx0 < fx1 ? fx1 : fx0) + 0.5);
	y0 = (int)floor((fy0 < fy1 ? fy0 : fy1) + 0.5);
	y1 = (int)floor((fy0 < fy1 ? fy1 : fy0) + 0.5);
	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	x1 = x1 > c->w ? c->w : x1;
	y1 = y1 > c->h ? c->h : y1;
	memcpy(q, p->rgba, 4);
	q[3] = (unsigned char)((float)q[3] * c->alpha + 0.5f);
	premul(q, col);
	a = clear ? 255 : col[3];
	if (clear)
		col[0] = col[1] = col[2] = col[3] = 0;
	for (j = y0; j < y1; j++) {
		unsigned char *d = c->px + ((size_t)j * (size_t)c->w +
			(size_t)x0) * 4;
		const unsigned char *clip = c->clip ? c->clip->a + (size_t)j *
			(size_t)c->w : NULL;

		for (i = x0; i < x1; i++, d += 4) {
			/* col over the pixel, or the pixel cleared, as
			 * far as the clip lets */
			int cl = clip ? clip[i] : 255;

			if (!cl)
				continue;
			for (k = 0; k < 4; k++) {
				int r = col[k] + div255(d[k] * (255 - a));

				d[k] = (unsigned char)(cl == 255 ? r :
					div255(r * cl + d[k] * (255 - cl)));
			}
		}
	}
	touched(c);
	return 1;
}

static void rect_edges(const struct c2d *c, double x, double y, double w,
	double h, struct poly *e)
{
	float v[8];
	int i;

	apply(&c->m, x, y, &v[0], &v[1]);
	apply(&c->m, x + w, y, &v[2], &v[3]);
	apply(&c->m, x + w, y + h, &v[4], &v[5]);
	apply(&c->m, x, y + h, &v[6], &v[7]);
	for (i = 0; i < 4; i++)
		poly_edge(e, v[2 * i], v[2 * i + 1], v[(2 * i + 2) % 8],
			v[(2 * i + 3) % 8]);
}

static void fill_rect_op(struct c2d *c, double x, double y, double w,
	double h, int clear)
{
	struct poly e;
	struct src s;

	if (!c->px || !w || !h || rect_fast(c, x, y, w, h, clear))
		return;
	poly_for(c, &e);
	rect_edges(c, x, y, w, h, &e);
	if (clear) {
		/* an opaque source out of the bitmap */
		memset(&s, 0, sizeof(s));
		s.kind = G_COLOR;
		s.alpha = 256;
		s.col[3] = 255;
		draw_poly(c, &e, 0, &s, SOIE_CANVAS_OP_DEST_OUT, 0);
	} else if (src_paint(c, &s, 0)) {
		draw_poly(c, &e, 0, &s, c->comp, 1);
	}
	free(e.e);
}

static void stroke_rect(struct c2d *c, double x, double y, double w,
	double h)
{
	struct path keep = c->path;

	memset(&c->path, 0, sizeof(c->path));
	if (!w && !h) {
		;
	} else if (!w || !h) {
		move_to(c, x, y);
		line_to(c, x + w, y + h);
	} else {
		rect(c, x, y, w, h);
	}
	fill_path(c, &c->path, 0, 1);
	path_free(&c->path);
	c->path = keep;
}

/* clip(): what was reached and is in the path stays */
static void clip_path(struct c2d *c, int evenodd)
{
	size_t size = (size_t)c->w * (size_t)c->h;
	struct poly e;
	struct mask m;
	struct clip *k;
	int x, y;

	if (!c->px || total + size > BUDGET ||
	    !(k = calloc(1, sizeof(*k) + size)))
		return;
	total += size;
	k->refs = 1;
	poly_in(&e, 0, 0, c->w, c->h);
	fill_edges(&c->path, &e);
	if (mask_make(&m, &e, evenodd, 0, 0, c->w, c->h)) {
		for (y = 0; y < m.h; y++)
			for (x = 0; x < m.w; x++) {
				size_t at = (size_t)(m.y + y) * (size_t)c->w +
					(size_t)(m.x + x);
				int a = m.a[(size_t)y * (size_t)m.w + (size_t)x];

				k->a[at] = (unsigned char)(c->clip ?
					div255(a * c->clip->a[at]) : a);
			}
		free(m.ext);
	}
	free(e.e);
	clip_drop(c, c->clip);
	c->clip = k;
}

static void save(struct c2d *c)
{
	if (c->nsaved == MAX_SAVES) {
		c->oversaved++;
		return;
	}
	if (c->nsaved == c->capsaved) {
		c->capsaved = c->capsaved ? c->capsaved * 2 : 16;
		c->saved = xrealloc(c->saved, (size_t)c->capsaved *
			sizeof(*c->saved));
	}
	if (c->clip)
		c->clip->refs++;
	c->saved[c->nsaved++] = c->clip;
}

static void restore(struct c2d *c)
{
	if (c->oversaved) {
		c->oversaved--;
	} else if (c->nsaved) {
		clip_drop(c, c->clip);
		c->clip = c->saved[--c->nsaved];
	}
}

/* isPointInPath(), isPointInStroke(): the coverage of one pixel */
static int point_in(struct c2d *c, double x, double y, int evenodd,
	int stroke)
{
	struct poly e;
	struct mask m;
	int in = 0;

	if (!isfinite(x) || !isfinite(y) || fabs(x) > 1e7 || fabs(y) > 1e7)
		return 0;
	poly_in(&e, (int)floor(x), (int)floor(y), (int)floor(x) + 1,
		(int)floor(y) + 1);
	if (stroke)
		stroke_edges(c, &c->path, &e);
	else
		fill_edges(&c->path, &e);
	if (mask_make(&m, &e, stroke ? 0 : evenodd, (int)floor(x),
	    (int)floor(y), (int)floor(x) + 1, (int)floor(y) + 1)) {
		in = m.a[0] >= 128;
		free(m.ext);
	}
	free(e.e);
	return in;
}

/* A gradient's 256 colors from its stops (offset r g b a each, by
 * offset): between two stops the straight colors, as the standard
 * says, then multiplied */
static void gradient(struct paint *p, int kind, const double *a, int n)
{
	int np = kind == G_LINEAR ? 4 : kind == G_RADIAL ? 6 : 3, i, k, ns;
	const double *st;

	paint_clear(p);
	if (n < np)
		return;
	p->kind = kind;
	memcpy(p->g, a, (size_t)np * sizeof(*a));
	st = a + np;
	ns = (n - np) / 5;
	if (ns < 1 || !(p->lut = malloc(256 * sizeof(*p->lut))))
		return;
	for (i = 0; i < 256; i++) {
		double t = i / 255.0, f = 0, v[4];
		unsigned char q[4];
		int o[4], j = 0;

		while (j < ns && st[5 * j] <= t)
			j++;
		/* j: the first stop after t */
		if (j == 0 || j == ns) {
			if (j)
				j--;
			for (k = 0; k < 4; k++)
				v[k] = st[5 * j + 1 + k];
		} else {
			double o0 = st[5 * (j - 1)], o1 = st[5 * j];

			f = o1 > o0 ? (t - o0) / (o1 - o0) : 1;
			for (k = 0; k < 4; k++)
				v[k] = st[5 * (j - 1) + 1 + k] * (1 - f) +
					st[5 * j + 1 + k] * f;
		}
		for (k = 0; k < 4; k++)
			q[k] = (unsigned char)(v[k] < 0 ? 0 : v[k] > 255 ?
				255 : v[k] + 0.5);
		premul(q, o);
		for (k = 0; k < 4; k++)
			p->lut[i][k] = (unsigned char)o[k];
	}
}

static double num(const double *a, int n, int i)
{
	return i < n ? a[i] : 0;
}

double soie_canvas_op(soie_node *el, int op, const double *a, int n)
{
	struct c2d *c;
	double v[12];
	int i;

	if (op == SOIE_CANVAS_TAINTED) {
		c = nall ? find(el) : NULL;
		return c && c->tainted;
	}
	if (!(c = get(el)))
		return 0;
	if (op == SOIE_CANVAS_GRADIENT) {
		for (i = 0; i < n; i++)
			if (!isfinite(a[i]))
				return 0;
		if (n >= 2 && (a[0] == 0 || a[0] == 1) && a[1] >= G_LINEAR &&
		    a[1] <= G_CONIC)
			gradient(&c->paint[(int)a[0]], (int)a[1], a + 2, n - 2);
		return 0;
	}
	if (op == SOIE_CANVAS_STATE) {
		int nd = n - 15;

		for (i = 0; i < n; i++)
			if (!isfinite(a[i]))
				return 0;
		if (n < 15)
			return 0;
		c->lw = f32(a[0]);
		c->cap = a[1] == 1 ? 1 : a[1] == 2 ? 2 : 0;
		c->join = a[2] == 1 ? 1 : a[2] == 2 ? 2 : 0;
		c->miter = f32(a[3]);
		c->alpha = (float)(a[4] < 0 ? 0 : a[4] > 1 ? 1 : a[4]);
		c->comp = a[5] >= 0 && a[5] <= SOIE_CANVAS_OP_LUMINOSITY ?
			(int)a[5] : 0;
		c->dash_off = f32(a[6]);
		c->sh_blur = (float)(a[7] < 0 ? 0 : a[7] > MAX_BLUR ? MAX_BLUR :
			a[7]);
		c->sh_x = (float)(fabs(a[8]) > MAX_SHIFT ? 0 : a[8]);
		c->sh_y = (float)(fabs(a[9]) > MAX_SHIFT ? 0 : a[9]);
		for (i = 0; i < 4; i++)
			c->sh[i] = (unsigned char)(a[10 + i] < 0 ? 0 :
				a[10 + i] > 255 ? 255 : a[10 + i]);
		c->smooth = a[14] != 0;
		c->ndash = 0;
		if (nd > 0 && nd <= 64 && !(nd & 1)) {
			c->dash = xrealloc(c->dash, (size_t)nd *
				sizeof(*c->dash));
			for (i = 0; i < nd; i++)
				c->dash[i] = f32(a[15 + i] < 0 ? 0 :
					a[15 + i]);
			c->ndash = nd;
		}
		return 0;
	}
	for (i = 0; i < 12; i++)
		if (!isfinite(v[i] = num(a, n, i)))
			return 0;
	switch (op) {
	case SOIE_CANVAS_RESET:
		reset(c);
		break;
	case SOIE_CANVAS_SAVE:
		save(c);
		break;
	case SOIE_CANVAS_RESTORE:
		restore(c);
		break;
	case SOIE_CANVAS_TRANSFORM:
		c->m.a = v[0];
		c->m.b = v[1];
		c->m.c = v[2];
		c->m.d = v[3];
		c->m.e = v[4];
		c->m.f = v[5];
		break;
	case SOIE_CANVAS_COLOR:
		if (v[0] == 0 || v[0] == 1) {
			struct paint *p = &c->paint[(int)v[0]];

			paint_clear(p);
			for (i = 0; i < 4; i++)
				p->rgba[i] = (unsigned char)(v[1 + i] < 0 ? 0 :
					v[1 + i] > 255 ? 255 : v[1 + i]);
		}
		break;
	case SOIE_CANVAS_BEGIN:
		c->path.n = 0;
		break;
	case SOIE_CANVAS_MOVE:
		move_to(c, v[0], v[1]);
		break;
	case SOIE_CANVAS_LINE:
		line_to(c, v[0], v[1]);
		break;
	case SOIE_CANVAS_QUAD: {
		float p[4];

		apply(&c->m, v[0], v[1], &p[0], &p[1]);
		apply(&c->m, v[2], v[3], &p[2], &p[3]);
		quad(&c->path, p[0], p[1], p[2], p[3]);
		break;
	}
	case SOIE_CANVAS_CUBIC: {
		float p[6];

		apply(&c->m, v[0], v[1], &p[0], &p[1]);
		apply(&c->m, v[2], v[3], &p[2], &p[3]);
		apply(&c->m, v[4], v[5], &p[4], &p[5]);
		cubic(&c->path, p[0], p[1], p[2], p[3], p[4], p[5]);
		break;
	}
	case SOIE_CANVAS_ARC:
		arc(c, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7] != 0);
		break;
	case SOIE_CANVAS_ARC_TO:
		arc_to(c, v[0], v[1], v[2], v[3], v[4]);
		break;
	case SOIE_CANVAS_RECT:
		rect(c, v[0], v[1], v[2], v[3]);
		break;
	case SOIE_CANVAS_ROUND_RECT:
		round_rect(c, v[0], v[1], v[2], v[3], v + 4);
		break;
	case SOIE_CANVAS_CLOSE:
		close_path(c);
		break;
	case SOIE_CANVAS_FILL:
		fill_path(c, &c->path, v[0] != 0, 0);
		break;
	case SOIE_CANVAS_STROKE:
		fill_path(c, &c->path, 0, 1);
		break;
	case SOIE_CANVAS_CLIP:
		clip_path(c, v[0] != 0);
		break;
	case SOIE_CANVAS_CLEAR_RECT:
		fill_rect_op(c, v[0], v[1], v[2], v[3], 1);
		break;
	case SOIE_CANVAS_FILL_RECT:
		fill_rect_op(c, v[0], v[1], v[2], v[3], 0);
		break;
	case SOIE_CANVAS_STROKE_RECT:
		if (c->px)
			stroke_rect(c, v[0], v[1], v[2], v[3]);
		break;
	case SOIE_CANVAS_IN_PATH:
		return point_in(c, v[0], v[1], v[2] != 0, 0);
	case SOIE_CANVAS_IN_STROKE:
		return point_in(c, v[0], v[1], 0, 1);
	case SOIE_CANVAS_SWAP_PATH: {
		struct path t = c->path;

		c->path = c->spare;
		c->spare = t;
		break;
	}
	}
	return 0;
}

int soie_canvas_color(const soie_node *el, const char *css,
	unsigned char rgba[4])
{
	struct cur k;
	struct color col;

	cur_init(&k, css_cached_values(css));
	if (!parse_color(&k, &col) || !cur_end(&k))
		return 0;
	if (col.current) {
		const struct style *st = el && el->type == SOIE_ELEMENT ?
			el->u.el.style : NULL;

		rgba[0] = rgba[1] = rgba[2] = 0;
		rgba[3] = 255;
		if (st && st->v[P_COLOR].u.color)
			color_to_rgba(st->v[P_COLOR].u.color, rgba);
		return 1;
	}
	color_to_rgba(&col, rgba);
	return 1;
}

/* Text */

/* The style of font for c's text, kept while the document's styles
 * are the same */
static const struct style *font_style(struct c2d *c, const char *font)
{
	const struct docinfo *d = c->el->doc->u.doc;

	if (c->font && c->font_st && c->font_rules == style_serial(c->el->doc) &&
	    c->font_gen == d->styled_gen &&
	    c->font_changes == style_font_changes() && !strcmp(c->font, font))
		return c->font_st;
	free(c->font);
	c->font = xstrndup(font, strlen(font));
	c->font_st = style_font(c->el, font);
	/* read after: style_font() may have put it in another's place */
	c->font_rules = style_serial(c->el->doc);
	c->font_gen = d->styled_gen;
	c->font_changes = style_font_changes();
	return c->font_st;
}

/* A glyph's outline, from FreeType (26.6 units, y up), into a path
 * through m */
struct outline {
	struct path *p;
	struct mat m;
};

static void out_pt(const struct outline *o, const FT_Vector *v, float *x,
	float *y)
{
	apply(&o->m, (double)v->x / 64, -(double)v->y / 64, x, y);
}

static int out_move(const FT_Vector *to, void *data)
{
	struct outline *o = data;
	float x, y;

	out_pt(o, to, &x, &y);
	path_add(o->p, x, y, 1);
	return 0;
}

static int out_line(const FT_Vector *to, void *data)
{
	struct outline *o = data;
	float x, y;

	out_pt(o, to, &x, &y);
	path_add(o->p, x, y, 0);
	return 0;
}

static int out_conic(const FT_Vector *ct, const FT_Vector *to, void *data)
{
	struct outline *o = data;
	float x1, y1, x, y;

	out_pt(o, ct, &x1, &y1);
	out_pt(o, to, &x, &y);
	quad(o->p, x1, y1, x, y);
	return 0;
}

static int out_cubic(const FT_Vector *c1, const FT_Vector *c2,
	const FT_Vector *to, void *data)
{
	struct outline *o = data;
	float x1, y1, x2, y2, x, y;

	out_pt(o, c1, &x1, &y1);
	out_pt(o, c2, &x2, &y2);
	out_pt(o, to, &x, &y);
	cubic(o->p, x1, y1, x2, y2, x, y);
	return 0;
}

static const FT_Outline_Funcs out_funcs = {
	out_move, out_line, out_conic, out_cubic, 0, 0
};

/* The outlines of text's glyphs into p: the text's origin (the left
 * end of its baseline) is m's */
static void text_path(const struct style *st, const char *text, size_t len,
	const struct mat *m, struct path *p)
{
	const struct glyph *gs;
	int n = text_shape(st, text, len, &gs), k;
	int want = (int)st->v[P_FONT_WEIGHT].u.num;
	int italic = !kw(st, P_FONT_STYLE, "normal");

	for (k = 0; k < n; k++) {
		const struct glyph *g = &gs[k];
		struct outline o;
		struct mat at = { 1, 0, 0, 1, 0, 0 };

		at.e = g->x;
		at.f = g->y;
		o.p = p;
		mul(&o.m, m, &at);
		if (g->face < 0) {
			/* the stub font: a box a visible character, as the
			 * painter's */
			float x, y;
			int i;

			if (g->id == ' ')
				continue;
			for (i = 0; i < 5; i++) {
				apply(&o.m, g->em * (i == 1 || i == 2 ? 0.4 : 0.1),
					g->em * (i % 4 < 2 ? -0.6 : 0), &x, &y);
				path_add(p, x, y, !i);
			}
			continue;
		}
		glyph_outline(g->face, g->em, g->id, want >= 600 &&
			faces[g->face].weight < 600, italic &&
			!faces[g->face].italic, &out_funcs, &o);
	}
	/* a glyph's contours are closed */
	for (k = 0; k < p->n; k++)
		if (k + 1 == p->n || p->v[k + 1].move)
			p->v[k].closed = 1;
}

int soie_canvas_text(soie_node *el, int how, const char *font,
	const char *text, size_t len, double x, double y, double max,
	int align, int baseline, double *metrics)
{
	struct c2d *c = get(el);
	const struct style *st;
	struct fontm fm;
	struct src s;
	double w, sx = 1, left, off, ema, emd, tw, th;
	int pad;

	if (!c || !c->el->doc || c->el->doc->type != SOIE_DOCUMENT ||
	    !(st = font_style(c, font)))
		return -1;
	if (how == 3)
		return 0;
	font_doc = c->el->doc;
	w = text_width(st, text, len);
	font_metrics(st, &fm);
	if (how < 2 && max > 0 && w > max)
		sx = max / w;
	left = align == 1 ? x - w * sx / 2 : align == 2 ? x - w * sx : x;
	/* top, middle and bottom are the em box's, the font's ascent and
	 * descent brought to the font size, as Firefox places them */
	emd = st->v[P_FONT_SIZE].u.len.px;
	ema = fm.ascent + fm.descent > 0 ? fm.ascent * emd /
		(fm.ascent + fm.descent) : 0;
	emd -= ema;
	off = baseline == 1 ? ema : baseline == 2 ? ema * 0.8 :
		baseline == 3 ? (ema - emd) / 2 : baseline >= 4 ? -emd : 0;
	if (metrics && how != 4) {
		metrics[0] = w;
		metrics[1] = x - left;
		metrics[2] = w - (x - left);
		metrics[3] = fm.ascent - off;
		metrics[4] = fm.descent + off;
		metrics[5] = off;
		metrics[6] = ema;
		metrics[7] = emd;
	}
	if (how == 4 && metrics) {
		/* the ink: what the glyphs' outlines reach around the
		 * point */
		struct mat at = { 1, 0, 0, 1, 0, 0 };
		float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		struct path p;
		int i;

		at.e = left - x;
		at.f = off;
		memset(&p, 0, sizeof(p));
		text_path(st, text, len, &at, &p);
		for (i = 0; i < p.n; i++) {
			x0 = !i || p.v[i].x < x0 ? p.v[i].x : x0;
			y0 = !i || p.v[i].y < y0 ? p.v[i].y : y0;
			x1 = !i || p.v[i].x > x1 ? p.v[i].x : x1;
			y1 = !i || p.v[i].y > y1 ? p.v[i].y : y1;
		}
		path_free(&p);
		metrics[0] = -x0;
		metrics[1] = x1;
		metrics[2] = -y0;
		metrics[3] = y1;
		return 0;
	}
	if (how >= 2 || !c->px || !len || !isfinite(x) || !isfinite(y) ||
	    !isfinite(max) || !src_paint(c, &s, how))
		return 0;
	/* the bitmap of a whole line, when one holds it */
	pad = (int)st->v[P_FONT_SIZE].u.len.px + 2;
	tw = ceil(w) + 2 * pad;
	th = ceil((double)fm.ascent + fm.descent) + 2 * pad;
	if (how == 0 && sx == 1 && c->m.a == 1 && c->m.d == 1 && !c->m.b &&
	    !c->m.c && fabs(left + c->m.e) <= 1e6 &&
	    fabs(y + off + c->m.f) <= 1e6 && tw > 0 && th > 0 &&
	    tw * th <= (double)MAX_AREA) {
		/* upright, at its own size: the painter's glyphs, as the
		 * page's text, their alpha the mask */
		/* whole glyphs sit on a row of pixels: the one the
		 * baseline is in */
		float dx = (float)(left + c->m.e);
		float dy = floorf((float)(y + off + c->m.f));
		struct canvas t;
		struct mask m;
		int i;

		memset(&t, 0, sizeof(t));
		t.w = (int)tw;
		t.h = (int)th;
		t.ox = floorf(dx) - (float)pad;
		t.oy = floorf(dy - fm.ascent) - (float)pad;
		if (!(t.px = calloc((size_t)t.w * (size_t)t.h, 4)))
			return 0;
		t.stride = t.w * 4;
		t.cx1 = t.w;
		t.cy1 = t.h;
		t.alpha = 1;
		paint_text(&t, st, text, len, dx, dy);
		m.x = (int)t.ox;
		m.y = (int)t.oy;
		m.w = t.w;
		m.h = t.h;
		m.ext = NULL;
		m.a = t.px;	/* in place: a pixel's alpha is read after
				 * the bytes it lands on */
		for (i = 0; i < t.w * t.h; i++)
			m.a[i] = t.px[(size_t)i * 4 + 3];
		shadow(c, &m, &s);
		composite(c, &m, &s, c->comp);
		free(t.px);
		touched(c);
	} else {
		struct mat at = { 1, 0, 0, 1, 0, 0 }, m;
		struct path p;
		struct poly e;

		at.a = sx;
		at.e = left;
		at.f = y + off;
		mul(&m, &c->m, &at);
		memset(&p, 0, sizeof(p));
		poly_for(c, &e);
		text_path(st, text, len, &m, &p);
		if (how)
			stroke_edges(c, &p, &e);
		else
			fill_edges(&p, &e);
		draw_poly(c, &e, 0, &s, c->comp, 1);
		free(e.e);
		path_free(&p);
	}
	return 0;
}

/* Images */

/* Straight pixels multiplied by their alpha, in place */
static void premul_all(unsigned char *px, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++, px += 4)
		if (px[3] != 255) {
			px[0] = (unsigned char)PM(px[0], px[3]);
			px[1] = (unsigned char)PM(px[1], px[3]);
			px[2] = (unsigned char)PM(px[2], px[3]);
		}
}

static int fits(int w, int h)
{
	return w > 0 && h > 0 && w <= MAX_SIDE && h <= MAX_SIDE &&
		(size_t)w * (size_t)h <= MAX_AREA;
}

/* The pixels of an image file, multiplied; *w and *h its size, 0 when
 * it is no image. NULL then, and for one too large for a canvas. */
static unsigned char *image_pixels(const void *data, size_t len, int *w,
	int *h)
{
	struct image im;

	memset(&im, 0, sizeof(im));
	*w = *h = 0;
	if (!decode_image(data, len, &im))
		return NULL;
	if (im.svg) {
		/* drawn once at its own size */
		static const unsigned char black[4] = { 0, 0, 0, 255 };
		struct canvas t;
		float fw = 0, fh = 0;

		svg_size(im.svg, 16, &fw, &fh);
		if (!(fw > 0) || !(fh > 0) || fw > 1e6f || fh > 1e6f)
			fw = 300, fh = 150;
		memset(&t, 0, sizeof(t));
		t.w = iceil(fw);
		t.h = iceil(fh);
		if (fits(t.w, t.h) && (t.px = calloc((size_t)t.w *
		    (size_t)t.h, 4))) {
			t.stride = t.w * 4;
			t.cx1 = t.w;
			t.cy1 = t.h;
			t.alpha = 1;
			svg_render(&t, im.svg, 0, 0, (float)t.w, (float)t.h,
				black, NULL, 1);
		}
		soie_node_free(im.svgdoc);
		im.rgba = t.px;		/* multiplied as it was painted */
		im.w = t.w;
		im.h = t.h;
	} else if (im.rgba && fits(im.w, im.h)) {
		premul_all(im.rgba, (size_t)im.w * (size_t)im.h);
	} else {
		free(im.rgba);
		im.rgba = NULL;
	}
	if (im.w > 0 && im.h > 0) {
		*w = im.w;
		*h = im.h;
	}
	return im.rgba;
}

/*
 * An image is loaded when its file is one: what a canvas can hold
 * does not make it fail. Its file is kept, in the budget, and decoded
 * again if a canvas draws it. Its pixels stay until the next image
 * comes (most are drawn as soon as they are loaded, or never: a page
 * that loads its photos ahead keeps their files, not their bitmaps),
 * and for good once a canvas took them.
 */
int soie_canvas_image(soie_node *el, const void *data, size_t len,
	int clean, int *w, int *h)
{
	unsigned char *px;
	struct c2d *c;
	size_t size;

	if (!el || el->type != SOIE_ELEMENT || is_canvas(el))
		return -1;
	px = image_pixels(data, len, w, h);
	if (*w <= 0 || *h <= 0 || (!(c = find(el)) && !(c = entry(el)))) {
		free(px);
		return -1;
	}
	pixels_drop(c);
	file_drop(c);
	c->image = 1;
	c->w = *w;
	c->h = *h;
	c->tainted = !clean;
	c->drawn = 0;
	if (len && total + len <= BUDGET && (c->enc = malloc(len))) {
		memcpy(c->enc, data, len);
		c->enclen = len;
		total += len;
	}
	if (fresh && fresh != c && !fresh->drawn && fresh->enc)
		pixels_drop(fresh);
	fresh = c;
	size = (size_t)*w * (size_t)*h * 4;
	if (px && total + size <= BUDGET) {
		c->px = px;
		total += size;
	} else {
		free(px);
	}
	return 0;
}

/* An image a canvas draws: its pixels, decoded again when they were
 * let go, and kept from now on (its file is not needed any more) */
static void image_wanted(struct c2d *c)
{
	if (!c->px && c->enc) {
		int w, h;
		unsigned char *px = image_pixels(c->enc, c->enclen, &w, &h);
		size_t size = (size_t)c->w * (size_t)c->h * 4;

		if (px && w == c->w && h == c->h && total + size <= BUDGET) {
			c->px = px;
			total += size;
		} else {
			free(px);
		}
	}
	c->drawn = 1;
	if (c->px)
		file_drop(c);
}

/* The pixels el draws as: a canvas' or a script's image's, else those
 * of an image the page shows (their origin is not known here: clean
 * only when they came with the page's own bytes, a data: URL) */
static int source(soie_node *el, struct bits *b)
{
	const struct image *im;
	struct c2d *c;
	const char *src;

	memset(b, 0, sizeof(*b));
	if (!el || el->type != SOIE_ELEMENT)
		return 0;
	if (is_canvas(el))
		get(el);
	if ((c = find(el))) {
		if (c->image)
			image_wanted(c);
		b->px = c->px;
		b->w = c->w;
		b->h = c->h;
		b->clean = !c->tainted;
		return c->px != NULL;
	}
	if (!el->doc || el->doc->type != SOIE_DOCUMENT || !(im = image_have(el->doc,
	    soie_element_get_attr(el, "src"))) ||
	    im->svg || !fits(im->w, im->h) || !(b->px = image_rgba(im)))
		return 0;
	b->w = im->w;
	b->h = im->h;
	b->straight = 1;
	src = soie_element_get_attr(el, "src");
	b->clean = src && !strncmp(src, "data:", 5);
	return 1;
}

/* For a host whose scripts are collected. No script holds el any
 * more and it is in no tree: nothing draws its canvas or its image
 * again, their memory goes back to the budget. */
void soie_canvas_forget(const soie_node *el)
{
	if (el && el->type == SOIE_ELEMENT && !el->parent)
		canvas_forget(el);
}

/* For the same host: 1 when el's canvas has no bitmap because the
 * budget is spent, once for each size it takes. The host frees what
 * it can (it collects), calls again, and the bitmap is tried again. */
int soie_canvas_starved(soie_node *el)
{
	struct c2d *c = is_canvas(el) ? get(el) : NULL;

	if (!c || c->px || !fits(c->w, c->h))
		return 0;
	bitmap(c, c->w, c->h);
	if (c->px || c->begged)
		return 0;
	c->begged = 1;
	return 1;
}

int soie_canvas_size(soie_node *el, int *w, int *h)
{
	const struct image *im;
	const struct c2d *c;

	if (!el || el->type != SOIE_ELEMENT)
		return -1;
	if (is_canvas(el)) {
		*w = attr_size(el, "width", 300);
		*h = attr_size(el, "height", 150);
		return 0;
	}
	if ((c = nall ? find(el) : NULL)) {
		*w = c->w;
		*h = c->h;
		return 0;
	}
	if (!el->doc || el->doc->type != SOIE_DOCUMENT || !(im = image_have(el->doc,
	    soie_element_get_attr(el, "src"))) ||
	    im->w <= 0 || im->h <= 0)
		return -1;
	*w = im->w;
	*h = im->h;
	return 0;
}

int soie_canvas_draw(soie_node *el, soie_node *from, const double *r)
{
	struct c2d *c = get(el);
	struct mat to = { 1, 0, 0, 1, 0, 0 }, inv;
	double sx, sy, sw, sh, dx, dy, dw, dh, kx, ky;
	struct bits b;
	struct poly e;
	struct src s;
	unsigned char *copy = NULL;
	int i;

	if (!c || !source(from, &b))
		return -1;
	for (i = 0; i < 8; i++)
		if (!isfinite(r[i]))
			return 0;
	if (!c->px || !r[2] || !r[3] || !r[6] || !r[7] || !invert(&c->m, &inv))
		return 0;
	/* a size under 0 names the same rect from its other side:
	 * nothing is turned over */
	sx = r[2] < 0 ? r[0] + r[2] : r[0];
	sy = r[3] < 0 ? r[1] + r[3] : r[1];
	sw = fabs(r[2]);
	sh = fabs(r[3]);
	dx = r[6] < 0 ? r[4] + r[6] : r[4];
	dy = r[7] < 0 ? r[5] + r[7] : r[5];
	kx = fabs(r[6]) / sw;
	ky = fabs(r[7]) / sh;
	/* the source rect cut to the image, the other one by as much */
	if (sx < 0) {
		dx -= sx * kx;
		sw += sx;
		sx = 0;
	}
	if (sy < 0) {
		dy -= sy * ky;
		sh += sy;
		sy = 0;
	}
	if (sx + sw > b.w)
		sw = b.w - sx;
	if (sy + sh > b.h)
		sh = b.h - sy;
	dw = sw * kx;
	dh = sh * ky;
	if (!(sw > 0) || !(sh > 0) || !(dw > 0) || !(dh > 0) || !isfinite(dw) ||
	    !isfinite(dh) || !isfinite(dx) || !isfinite(dy))
		return 0;
	if (b.px == c->px) {
		/* a canvas on itself: from what it was */
		size_t size = (size_t)c->w * (size_t)c->h * 4;

		if (!(copy = malloc(size)))
			return 0;
		memcpy(copy, c->px, size);
		b.px = copy;
	}
	memset(&s, 0, sizeof(s));
	s.kind = G_IMAGE;
	s.alpha = (int)(c->alpha * 256 + 0.5f);
	s.px = b.px;
	s.pw = b.w;
	s.ph = b.h;
	s.straight = b.straight;
	s.smooth = c->smooth;
	/* the samples stay in the source rect: its edge's pixels again
	 * where a blend would look past it */
	s.x0 = floor(sx);
	s.y0 = floor(sy);
	s.x1 = ceil(sx + sw);
	s.y1 = ceil(sy + sh);
	s.x0 = s.x0 > b.w - 1 ? b.w - 1 : s.x0;
	s.y0 = s.y0 > b.h - 1 ? b.h - 1 : s.y0;
	s.x1 = s.x1 > b.w ? b.w : s.x1 < s.x0 + 1 ? s.x0 + 1 : s.x1;
	s.y1 = s.y1 > b.h ? b.h : s.y1 < s.y0 + 1 ? s.y0 + 1 : s.y1;
	/* the context's space to the image's pixels */
	to.a = sw / dw;
	to.d = sh / dh;
	to.e = sx - dx * to.a;
	to.f = sy - dy * to.d;
	mul(&s.inv, &to, &inv);
	poly_for(c, &e);
	rect_edges(c, dx, dy, dw, dh, &e);
	if (!b.clean)
		c->tainted = 1;
	draw_poly(c, &e, 0, &s, c->comp, 1);
	free(e.e);
	free(copy);
	return 0;
}

int soie_canvas_pattern(soie_node *el, int which, soie_node *from,
	int repeat)
{
	struct c2d *c = get(el);
	struct paint *p;
	struct bits b;
	size_t size;

	if (!c || (which != 0 && which != 1) || !source(from, &b))
		return -1;
	size = (size_t)b.w * (size_t)b.h * 4;
	p = &c->paint[which];
	paint_clear(p);
	if (total + size > BUDGET || !(p->px = malloc(size)))
		return -1;
	total += size;
	memcpy(p->px, b.px, size);
	if (b.straight)
		premul_all(p->px, size / 4);
	p->kind = G_PATTERN;
	p->pw = b.w;
	p->ph = b.h;
	p->repeat = repeat & 3;
	if (!b.clean)
		c->tainted = 1;
	return 0;
}

int soie_canvas_pixels(soie_node *el, int put, int x, int y, int w, int h,
	unsigned char *rgba, const int *dirty)
{
	struct c2d *c = get(el);
	int x0 = 0, y0 = 0, x1 = w, y1 = h, i, j;

	if (w <= 0 || h <= 0)
		return 0;
	/* cleared whatever el is: nothing of the heap goes to a script */
	if (!put)
		memset(rgba, 0, (size_t)w * (size_t)h * 4);
	if (!c)
		return 0;
	if (!put && c->tainted)
		return -1;
	if (!c->px)
		return 0;
	if (put && dirty) {
		/* the rect of the data that is put, whatever its signs */
		long long a = dirty[0], b = dirty[1],
			cc = (long long)dirty[0] + dirty[2],
			d = (long long)dirty[1] + dirty[3], t;

		if (a > cc)
			t = a, a = cc, cc = t;
		if (b > d)
			t = b, b = d, d = t;
		x0 = a < 0 ? 0 : a > w ? w : (int)a;
		y0 = b < 0 ? 0 : b > h ? h : (int)b;
		x1 = cc < 0 ? 0 : cc > w ? w : (int)cc;
		y1 = d < 0 ? 0 : d > h ? h : (int)d;
	}
	for (j = y0; j < y1; j++) {
		long long py = (long long)y + j;

		if (py < 0 || py >= c->h)
			continue;
		for (i = x0; i < x1; i++) {
			long long px = (long long)x + i;
			unsigned char *p, *q;

			if (px < 0 || px >= c->w)
				continue;
			p = c->px + ((size_t)py * (size_t)c->w + (size_t)px) * 4;
			q = rgba + ((size_t)j * (size_t)w + (size_t)i) * 4;
			if (put) {
				p[0] = (unsigned char)PM(q[0], q[3]);
				p[1] = (unsigned char)PM(q[1], q[3]);
				p[2] = (unsigned char)PM(q[2], q[3]);
				p[3] = q[3];
			} else if (p[3]) {
				int k;

				for (k = 0; k < 3; k++) {
					int v = p[k] * 255 / p[3];

					q[k] = (unsigned char)(v > 255 ? 255 : v);
				}
				q[3] = p[3];
			}
		}
	}
	if (put)
		touched(c);
	return 0;
}

/* Encoding */

struct wbuf {
	unsigned char *d;
	size_t n, cap;
	int failed;
};

static void png_put(png_structp png, png_bytep data, png_size_t len)
{
	struct wbuf *b = png_get_io_ptr(png);

	if (b->failed)
		return;
	if (b->n + len > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 1 << 16;
		unsigned char *d;

		while (cap < b->n + len)
			cap *= 2;
		if (!(d = realloc(b->d, cap))) {
			b->failed = 1;
			return;
		}
		b->d = d;
		b->cap = cap;
	}
	memcpy(b->d + b->n, data, len);
	b->n += len;
}

static void png_noflush(png_structp png)
{
	(void)png;
}

static void png_fail(png_structp png, png_const_charp msg)
{
	(void)msg;
	longjmp(png_jmpbuf(png), 1);
}

static void png_quiet(png_structp png, png_const_charp msg)
{
	(void)png;
	(void)msg;
}

/* The rows written; -1 when libpng gave up. Apart from the others:
 * nothing set here is read after a longjmp. */
static int png_rows(png_structp png, png_infop info, const struct c2d *c,
	unsigned char *row)
{
	int x, y, k;

	if (setjmp(png_jmpbuf(png)))
		return -1;
	png_set_IHDR(png, info, (png_uint_32)c->w, (png_uint_32)c->h, 8,
		PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE,
		PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
	for (y = 0; y < c->h; y++) {
		const unsigned char *p = c->px + (size_t)y * (size_t)c->w * 4;

		for (x = 0; x < c->w; x++, p += 4) {
			for (k = 0; k < 3; k++) {
				int v = p[3] ? p[k] * 255 / p[3] : 0;

				row[x * 4 + k] = (unsigned char)(v > 255 ? 255 :
					v);
			}
			row[x * 4 + 3] = p[3];
		}
		png_write_row(png, row);
	}
	png_write_end(png, info);
	return 0;
}

static unsigned char *encode_png(const struct c2d *c, size_t *len)
{
	struct wbuf b = { NULL, 0, 0, 0 };
	png_structp png;
	png_infop info;
	unsigned char *row;
	int bad;

	png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_fail,
		png_quiet);
	if (!png)
		return NULL;
	info = png_create_info_struct(png);
	row = malloc((size_t)c->w * 4);
	png_set_write_fn(png, &b, png_put, png_noflush);
	bad = !info || !row || png_rows(png, info, c, row);
	png_destroy_write_struct(&png, &info);
	free(row);
	if (bad || b.failed) {
		free(b.d);
		return NULL;
	}
	*len = b.n;
	return b.d;
}

struct jerr {
	struct jpeg_error_mgr mgr;
	jmp_buf jb;
};

static void jpeg_fail(j_common_ptr j)
{
	longjmp(((struct jerr *)j->err)->jb, 1);
}

static void jpeg_quiet(j_common_ptr j, int level)
{
	(void)j;
	(void)level;
}

/* Where the JPEG goes: our buffer, through a small one of libjpeg's
 * kind */
struct jdest {
	struct jpeg_destination_mgr mgr;
	struct wbuf *b;
	JOCTET buf[4096];
};

static void jdest_add(struct jdest *d, size_t len)
{
	struct wbuf *b = d->b;

	if (!b->failed && b->n + len > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 1 << 16;
		unsigned char *n;

		while (cap < b->n + len)
			cap *= 2;
		if ((n = realloc(b->d, cap))) {
			b->d = n;
			b->cap = cap;
		} else {
			b->failed = 1;
		}
	}
	if (!b->failed && len) {
		memcpy(b->d + b->n, d->buf, len);
		b->n += len;
	}
	d->mgr.next_output_byte = d->buf;
	d->mgr.free_in_buffer = sizeof(d->buf);
}

static void jdest_init(j_compress_ptr j)
{
	jdest_add((struct jdest *)j->dest, 0);
}

static boolean jdest_full(j_compress_ptr j)
{
	jdest_add((struct jdest *)j->dest, sizeof(((struct jdest *)0)->buf));
	return TRUE;
}

static void jdest_term(j_compress_ptr j)
{
	struct jdest *d = (struct jdest *)j->dest;

	jdest_add(d, sizeof(d->buf) - d->mgr.free_in_buffer);
}

/* The rows written; -1 when libjpeg gave up. Apart, as png_rows(). */
static int jpeg_rows(j_compress_ptr j, struct jerr *err, struct jdest *dest,
	const struct c2d *c, double quality, unsigned char *row)
{
	int x;

	if (setjmp(err->jb))
		return -1;
	jpeg_create_compress(j);
	j->dest = &dest->mgr;
	j->image_width = (JDIMENSION)c->w;
	j->image_height = (JDIMENSION)c->h;
	j->input_components = 3;
	j->in_color_space = JCS_RGB;
	jpeg_set_defaults(j);
	jpeg_set_quality(j, quality >= 0 && quality <= 1 ?
		(int)(quality * 100 + 0.5) : 92, TRUE);
	jpeg_start_compress(j, TRUE);
	while (j->next_scanline < j->image_height) {
		const unsigned char *p = c->px + (size_t)j->next_scanline *
			(size_t)c->w * 4;
		JSAMPROW rows = row;

		for (x = 0; x < c->w; x++, p += 4) {
			row[x * 3] = p[0];
			row[x * 3 + 1] = p[1];
			row[x * 3 + 2] = p[2];
		}
		jpeg_write_scanlines(j, &rows, 1);
	}
	jpeg_finish_compress(j);
	return 0;
}

/* A JPEG has no alpha: over black, which the multiplied colors are */
static unsigned char *encode_jpeg(const struct c2d *c, double quality,
	size_t *len)
{
	struct wbuf b = { NULL, 0, 0, 0 };
	struct jpeg_compress_struct j;
	struct jerr err;
	struct jdest dest;
	unsigned char *row = malloc((size_t)c->w * 3);
	int bad;

	if (!row)
		return NULL;
	memset(&j, 0, sizeof(j));
	j.err = jpeg_std_error(&err.mgr);
	err.mgr.error_exit = jpeg_fail;
	err.mgr.emit_message = jpeg_quiet;
	dest.mgr.init_destination = jdest_init;
	dest.mgr.empty_output_buffer = jdest_full;
	dest.mgr.term_destination = jdest_term;
	dest.b = &b;
	bad = jpeg_rows(&j, &err, &dest, c, quality, row);
	jpeg_destroy_compress(&j);
	free(row);
	if (bad || b.failed) {
		free(b.d);
		return NULL;
	}
	*len = b.n;
	return b.d;
}

unsigned char *soie_canvas_encode(soie_node *el, int jpeg, double quality,
	size_t *len)
{
	struct c2d *c = get(el);

	if (!c || !c->px || c->tainted)
		return NULL;
	return jpeg ? encode_jpeg(c, quality, len) : encode_png(c, len);
}
