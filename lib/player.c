/*
 * <video> and <audio>: players from the media extension, their frames
 * and controls painted by the engine, their events sent to scripts.
 *
 * A player opens when the element is first played (a click, a script,
 * autoplay when the host allows it), never just because the element
 * is on the page: on old machines a page full of videos stays a page.
 * A script that attaches a MediaSource opens one at once: it feeds it.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "internal.h"
#include "css.h"
#include "image.h"
#include "paint.h"
#include "soie/ext.h"

#define BAR_H 32		/* the controls' height */

extern void soie_sw_cancel_url(const char *url);

/* The host's request function, with the page as first party: what
 * the player fetches is the page's subresource (cookies, blocking). */
struct preq {
	soie_request_fn fn;
	void *data;
	char *first_party;
	char *url;
};

static int page_request(void *data, const soie_request *req,
	soie_response *res)
{
	const struct preq *q = data;
	soie_request r = *req;

	r.first_party = q->first_party;
	return q->fn(q->data, &r, res);
}

#define MEDIA_HOOK(e, hook) SOIE_EXT_HOOK(e, struct soie_ext_media, hook)
#define SOURCE_HOOK MEDIA_HOOK

struct player {
	struct preq *req;	/* NULL: fed by a script */
	soie_node *el;
	const struct soie_ext_media *ext;
	void *p;
	soie_media_state last;	/* for events and repaints */
	double reported;	/* time of the last timeupdate */
	double volume;
	double rate;
	int muted;
	int meta_fired;
	/* What a paint shows, asked once per paint (pass): the extension
	 * may give another frame at each call, the bands of one paint
	 * show the same. fr: the pixels the frame goes to, x0, y0, x1,
	 * y1 in page coordinates. */
	unsigned pass;
	soie_media_state pst;
	struct image frame;
	int fr[4];
};

struct media {
	struct player *v;
	int n, cap;
};

static int is_media(const soie_node *el)
{
	return el->type == SOIE_ELEMENT && el->ns == SOIE_NS_HTML &&
		(!strcmp(el->name, "video") || !strcmp(el->name, "audio"));
}

static struct player *find(const soie_node *el)
{
	struct media *m = el->doc->u.doc->media;
	int i;

	for (i = 0; m && i < m->n; i++)
		if (m->v[i].el == el)
			return &m->v[i];
	return NULL;
}

int soie_media_can_play(const char *type)
{
	const struct soie_ext_media *e;
	int i;

	for (i = 0; (e = (const void *)soie_ext_get(SOIE_EXT_MEDIA, i)); i++)
		if (e->can_play && e->can_play(e->base.data, type))
			return 1;
	return 0;
}

/* The source: src, else the first <source> whose type may play. */
static const char *source_of(const soie_node *el)
{
	const char *src = soie_element_get_attr(el, "src"), *t;
	const soie_node *c;

	if (src && *src)
		return src;
	for (c = el->first; c; c = c->next) {
		if (c->type != SOIE_ELEMENT || c->ns != SOIE_NS_HTML ||
		    strcmp(c->name, "source"))
			continue;
		src = soie_element_get_attr(c, "src");
		t = soie_element_get_attr(c, "type");
		if (src && *src && (!t || soie_media_can_play(t)))
			return src;
	}
	return NULL;
}

/* el's player h, from extension e, in its document's list */
static struct player *add_player(soie_node *el,
	const struct soie_ext_media *e, void *h, struct preq *q)
{
	soie_node *doc = el->doc;
	struct media *m;
	struct player *p;

	m = doc->u.doc->media;
	if (!m) {
		m = xmalloc(sizeof(*m));
		memset(m, 0, sizeof(*m));
		doc->u.doc->media = m;
	}
	if (m->n == m->cap) {
		m->cap = m->cap ? m->cap * 2 : 4;
		m->v = xrealloc(m->v, (size_t)m->cap * sizeof(*m->v));
	}
	p = &m->v[m->n++];
	memset(p, 0, sizeof(*p));
	p->req = q;
	p->el = el;
	p->ext = e;
	p->p = h;
	p->last.paused = 1;
	p->volume = 1.0;
	p->rate = 1.0;
	p->muted = soie_element_get_attr(el, "muted") != NULL;
	p->ext->volume(p->p, p->volume, p->muted);
	return p;
}

static struct player *open_player(soie_node *el)
{
	soie_node *doc = el->doc;
	const struct soie_ext_media *e;
	const soie_style_options *o = style_saved_options(doc);
	const char *src = source_of(el);
	struct preq *q;
	char *base, *url;
	void *h = NULL;
	int i;

	if (!src || !o || !o->request)
		return NULL;
	base = document_base(doc, o->base_url);
	url = soie_url_resolve(base, src);
	free(base);
	if (!url || !*url) {
		free(url);
		return NULL;
	}
	q = xmalloc(sizeof(*q));
	q->fn = o->request;
	q->data = o->request_data;
	q->first_party = xstrndup(o->base_url ? o->base_url : "about:blank",
		strlen(o->base_url ? o->base_url : "about:blank"));
	q->url = xstrndup(url, strlen(url));
	if (getenv("SOIE_DEBUG_MEDIA"))
		fprintf(stderr, "media_open: <%s> url=%s\n", el->name, url);
	for (i = 0; !h && (e = (const void *)soie_ext_get(SOIE_EXT_MEDIA,
	     i)); i++)
		if (e->open)
			h = e->open(e->base.data, url, page_request, q);
	if (getenv("SOIE_DEBUG_MEDIA") && !h)
		fprintf(stderr, "media_open FAILED: <%s> url=%s\n", el->name, url);
	free(url);
	if (!h) {
		free(q->url);
		free(q->first_party);
		free(q);
		return NULL;
	}
	return add_player(el, (const struct soie_ext_media *)
		soie_ext_get(SOIE_EXT_MEDIA, i - 1), h, q);
}

static void close_player(struct player *p)
{
	/* Abort any pending ServiceWorker fetch for this player's URL before
	 * joining its decode thread, so close_player never blocks on main tick. */
	if (p->req && p->req->url)
		soie_sw_cancel_url(p->req->url);
	/* close joins the player's threads: then its requests end */
	p->ext->close(p->p);
	if (p->req) {
		free(p->req->url);
		free(p->req->first_party);
		free(p->req);
	}
}

void media_free(soie_node *doc)
{
	struct media *m = doc->u.doc->media;
	int i;

	if (!m)
		return;
	for (i = 0; i < m->n; i++)
		close_player(&m->v[i]);
	free(m->v);
	free(m);
	doc->u.doc->media = NULL;
}

/* el leaves its document: its player, if any, stops. */
void media_forget(soie_node *el)
{
	struct media *m = el->doc->u.doc->media;
	int i;

	for (i = 0; m && i < m->n; i++)
		if (m->v[i].el == el) {
			close_player(&m->v[i]);
			memmove(&m->v[i], &m->v[i + 1], (size_t)(m->n - i - 1) *
				sizeof(*m->v));
			m->n--;
			return;
		}
}

int soie_media_control(soie_node *el, int op, double value)
{
	struct player *p;
	soie_media_state st;

	if (!is_media(el))
		return -1;
	if (op == SOIE_MEDIA_CLOSE) {
		media_forget(el);
		return 0;
	}
	if (op == SOIE_MEDIA_LOAD) {
		p = find(el);
		if (!p)
			p = open_player(el);
		return p ? 0 : -1;
	}
	p = find(el);
	if (!p && (op == SOIE_MEDIA_PLAY || op == SOIE_MEDIA_TOGGLE))
		p = open_player(el);
	if (!p)
		return -1;
	switch (op) {
	case SOIE_MEDIA_TOGGLE:
		p->ext->state(p->p, &st);
		if (st.paused || st.ended)
			p->ext->play(p->p);
		else
			p->ext->pause(p->p);
		break;
	case SOIE_MEDIA_PLAY:
		p->ext->play(p->p);
		break;
	case SOIE_MEDIA_PAUSE:
		p->ext->pause(p->p);
		break;
	case SOIE_MEDIA_SEEK:
		p->ext->seek(p->p, value);
		break;
	case SOIE_MEDIA_VOLUME:
		p->volume = value < 0 ? 0 : value > 1 ? 1 : value;
		p->ext->volume(p->p, p->volume, p->muted);
		break;
	case SOIE_MEDIA_MUTE:
		p->muted = value != 0;
		p->ext->volume(p->p, p->volume, p->muted);
		break;
	case SOIE_MEDIA_RATE: {
		void (*set_rate)(void *, double) = MEDIA_HOOK(p->ext, rate);
		if (value < 0.25) value = 0.25;
		if (value > 4.0) value = 4.0;
		p->rate = value;
		if (set_rate)
			set_rate(p->p, p->rate);
		break;
	}
	}
	return 0;
}

int soie_media_get_state(soie_node *el, soie_media_state *st)
{
	struct player *p = is_media(el) ? find(el) : NULL;

	if (!p)
		return -1;
	memset(st, 0, sizeof(*st));
	p->ext->state(p->p, st);
	return 0;
}

/* Media Source Extensions */


int soie_media_source_supported(const char *type)
{
	const struct soie_ext_media *e;
	int (*can)(void *, const char *);
	int i;

	for (i = 0; (e = (const void *)soie_ext_get(SOIE_EXT_MEDIA, i)); i++)
		if ((can = SOURCE_HOOK(e, can_source)) &&
		    SOURCE_HOOK(e, source) && can(e->base.data, type))
			return 1;
	return 0;
}

int soie_media_source_open(soie_node *el)
{
	const struct soie_ext_media *e;
	void *(*open)(void *);
	void *h = NULL;
	int i;

	if (!is_media(el))
		return -1;
	media_forget(el);
	for (i = 0; !h && (e = (const void *)soie_ext_get(SOIE_EXT_MEDIA,
	     i)); i++)
		if ((open = SOURCE_HOOK(e, open_source)) && SOURCE_HOOK(e, source))
			h = open(e->base.data);
	if (!h)
		return -1;
	add_player(el, (const struct soie_ext_media *)
		soie_ext_get(SOIE_EXT_MEDIA, i - 1), h, NULL);
	return 0;
}

/* el's player when a script feeds it */
static struct player *source_of_el(const soie_node *el)
{
	struct player *p = is_media(el) ? find(el) : NULL;

	return p && !p->req ? p : NULL;
}

int soie_media_source_add(soie_node *el, const char *type)
{
	struct player *p = source_of_el(el);

	return p ? p->ext->add_buffer(p->p, type) : -1;
}

int soie_media_source_append(soie_node *el, int id, const void *bytes,
	size_t len, double offset, double start, double end)
{
	struct player *p = source_of_el(el);

	if (!p)
		return SOIE_SOURCE_ERROR;
	return p->ext->append(p->p, id, bytes, len, offset, start, end);
}

int soie_media_source_buffered(soie_node *el, int id, double *ranges,
	int max)
{
	struct player *p = source_of_el(el);

	return p ? p->ext->buffered(p->p, id, ranges, max) : 0;
}

int soie_media_source_control(soie_node *el, int op, int id, double a,
	double b)
{
	struct player *p = source_of_el(el);

	if (!p)
		return -1;
	p->ext->source(p->p, op, id, a, b);
	return 0;
}

int soie_media_click(soie_node *el, float x, float y)
{
	float bx, by, bw, bh;
	soie_media_state st;
	struct player *p;

	if (!is_media(el) || soie_element_rect(el, &bx, &by, &bw, &bh))
		return 0;
	p = find(el);
	if (soie_element_get_attr(el, "controls") && y >= by + bh - BAR_H &&
	    x > bx + BAR_H && p) {
		/* the seek bar */
		p->ext->state(p->p, &st);
		if (st.duration > 0 && bw > BAR_H + 16) {
			double f = (x - bx - BAR_H) / (bw - BAR_H - 8);

			f = f < 0 ? 0 : f > 1 ? 1 : f;
			p->ext->seek(p->p, f * st.duration);
		}
		return 1;
	}
	return soie_media_control(el, SOIE_MEDIA_TOGGLE, 0) == 0;
}

/* Events wait for the end of the tick: their listeners may open or
 * close players, the list changes under them. */
struct events {
	struct { soie_node *el; const char *type; } *v;
	int n, cap;
};

static void fire(struct events *q, soie_node *el, const char *type)
{
	if (q->n == q->cap) {
		q->cap = q->cap ? q->cap * 2 : 16;
		q->v = xrealloc(q->v, (size_t)q->cap * sizeof(*q->v));
	}
	q->v[q->n].el = el;
	q->v[q->n++].type = type;
}

/* Events and repaints from state changes. */
int soie_media_tick(soie_node *doc, int *repaint)
{
	float rect[4];
	int next = soie_media_tick_rect(doc, repaint, rect);

	if (*repaint)
		*repaint = 1;
	return next;
}

/* p's box joins rect (x0, y0, x1, y1); 0 when it has none */
static int add_rect(const struct player *p, float *u, int any)
{
	const struct box *b = element_box(p->el);
	float x, y, w, h;

	if (b && b->type == B_REPLACED) {
		/* frames and controls are in its content box: the border
		 * and its round corners' outside stay as they are */
		x = b->x;
		y = b->y;
		w = b->w;
		h = b->h;
	} else if (soie_element_rect(p->el, &x, &y, &w, &h)) {
		return any;
	}
	if (w <= 0 || h <= 0)
		return any;
	if (!any) {
		u[0] = x;
		u[1] = y;
		u[2] = x + w;
		u[3] = y + h;
		return 1;
	}
	u[0] = x < u[0] ? x : u[0];
	u[1] = y < u[1] ? y : u[1];
	u[2] = x + w > u[2] ? x + w : u[2];
	u[3] = y + h > u[3] ? y + h : u[3];
	return 1;
}

int soie_media_tick_rect(soie_node *doc, int *repaint, float *rect)
{
	struct media *m = doc->u.doc->media;
	struct events q = { NULL, 0, 0 };
	soie_media_state st;
	soie_event ev;
	struct player *p;
	int i, next = -1, full = 0, any = 0;
	float u[4] = { 0, 0, 0, 0 };

	*repaint = 0;
	for (i = 0; m && i < m->n; i++) {
		p = &m->v[i];
		memset(&st, 0, sizeof(st));
		p->ext->state(p->p, &st);
		if (st.changes != p->last.changes)
			any = add_rect(p, u, any);
		if ((st.width != p->last.width || st.height != p->last.height) &&
		    !strcmp(p->el->name, "video")) {
			doc->u.doc->gen++;	/* a new intrinsic size */
			layout_touch(p->el);
			full = 1;
		}
		if (st.duration != p->last.duration && st.duration > 0)
			fire(&q, p->el, "durationchange");
		if (!p->meta_fired && (st.duration > 0 || st.width > 0 ||
		    st.time > 0 || (!st.paused && !st.waiting && st.changes > 0))) {
			p->meta_fired = 1;
			fire(&q, p->el, "loadedmetadata");
			fire(&q, p->el, "loadeddata");
			fire(&q, p->el, "canplay");
			fire(&q, p->el, "canplaythrough");
		}
		if (st.paused != p->last.paused)
			fire(&q, p->el, st.paused ? "pause" :
				(st.waiting ? "waiting" : "playing"));
		else if (st.waiting != p->last.waiting && !st.paused)
			fire(&q, p->el, st.waiting ? "waiting" : "playing");
		if (st.seeks != p->last.seeks)
			fire(&q, p->el, "seeked");
		if (st.time < p->reported || st.time >= p->reported + 0.25) {
			p->reported = st.time;
			fire(&q, p->el, "timeupdate");
		}
		if (st.ended && !p->last.ended) {
			if (st.time != p->reported)
				fire(&q, p->el, "timeupdate");
			p->reported = st.time;
			fire(&q, p->el, "ended");
		}
		if (st.error && !p->last.error) {
			if (getenv("SOIE_DEBUG_MEDIA"))
				fprintf(stderr, "media_err: <%s> dur=%.2f %dx%d\n", p->el->name, st.duration, st.width, st.height);
			fire(&q, p->el, "error");
		}
		p->last = st;
		if (!st.paused && !st.ended && !st.error) {
			/* when the next frame is due: 60 a second show as
			 * 60, and 24 do not cost 50 ticks */
			int (*due)(void *) = MEDIA_HOOK(p->ext, next_frame);
			int d = due ? due(p->p) : -1;

			d = d < 0 || d > 20 ? 20 : d < 1 ? 1 : d;
			if (next < 0 || d < next)
				next = d;
		} else if ((!p->req || !p->meta_fired) && !st.error && !st.ended &&
			 (next < 0 || next > 20))
			next = 20;	/* a script feeds it or metadata pending */
	}
	/* the rest of the page did not change: its boxes are enough */
	if (full)
		*repaint = 1;
	else if (any) {
		*repaint = 2;
		rect[0] = u[0];
		rect[1] = u[1];
		rect[2] = u[2] - u[0];
		rect[3] = u[3] - u[1];
	}
	for (i = 0; i < q.n; i++) {
		memset(&ev, 0, sizeof(ev));
		ev.type = q.v[i].type;
		soie_script_event(doc, q.v[i].el, &ev);
	}
	free(q.v);
	return next;
}

/* Painting */

void media_size(const soie_node *el, float *w, float *h)
{
	struct player *p = find(el);
	const struct image *im;
	const char *poster;

	if (p && p->last.width > 0) {
		*w = (float)p->last.width;
		*h = (float)p->last.height;
	} else if ((poster = soie_element_get_attr(el, "poster")) &&
		   (im = image_get(el->doc, poster))) {
		*w = (float)im->w;
		*h = (float)im->h;
	}
}

static void triangle(struct canvas *c, float x, float y, float size,
	const unsigned char *rgba)
{
	float i;

	for (i = 0; i < size; i++) {
		float d = i < size / 2 ? i : size - i;

		fill_rect(c, x, y + i, d * 1.6f, 1, rgba);
	}
}

static void play_icon(struct canvas *c, float x, float y, float size,
	int paused)
{
	static const unsigned char white[4] = { 255, 255, 255, 230 };

	if (paused) {
		triangle(c, x + size * 0.3f, y + size * 0.2f, size * 0.6f,
			white);
	} else {
		fill_rect(c, x + size * 0.28f, y + size * 0.25f, size * 0.15f,
			size * 0.5f, white);
		fill_rect(c, x + size * 0.57f, y + size * 0.25f, size * 0.15f,
			size * 0.5f, white);
	}
}

/* p's state and frame for this paint, asked at its first use */
static void pass_begin(struct player *p, const struct box *b, int bgr)
{
	const unsigned char *(*frame_for)(void *, int, int, int, int *,
		int *, int *) = MEDIA_HOOK(p->ext, frame_for);
	float x, y, w, h;
	int flags = 0;

	if (p->pass == paint_pass)
		return;
	p->pass = paint_pass;
	memset(&p->pst, 0, sizeof(p->pst));
	p->ext->state(p->p, &p->pst);
	memset(&p->frame, 0, sizeof(p->frame));
	memset(p->fr, 0, sizeof(p->fr));
	if (strcmp(p->el->name, "video"))
		return;
	if (p->pst.width > 0 && p->pst.height > 0 && b->w > 0 && b->h > 0) {
		/* on whole pixels, as browsers place it: a frame made at
		 * that size is then copied, not sampled */
		fit_rect(b, (float)p->pst.width * doc_zoom(),
			(float)p->pst.height * doc_zoom(), &x, &y, &w, &h);
		p->fr[0] = (int)roundf(x);
		p->fr[1] = (int)roundf(y);
		p->fr[2] = (int)roundf(x + w);
		p->fr[3] = (int)roundf(y + h);
	}
	if (frame_for)
		p->frame.rgba = (unsigned char *)frame_for(p->p,
			p->fr[2] - p->fr[0], p->fr[3] - p->fr[1], bgr,
			&p->frame.w, &p->frame.h, &flags);
	else if (p->ext->frame)
		p->frame.rgba = (unsigned char *)p->ext->frame(p->p,
			&p->frame.w, &p->frame.h);
	p->frame.bgr = (flags & SOIE_FRAME_BGRA) != 0;
	p->frame.opaque = (flags & SOIE_FRAME_OPAQUE) != 0;
	if (p->frame.w <= 0 || p->frame.h <= 0 || p->fr[2] <= p->fr[0] ||
	    p->fr[3] <= p->fr[1])
		p->frame.rgba = NULL;
}

/*
 * For paint(): the i-th player's box when its frame is opaque (NULL
 * otherwise) and the pixels of its content box the frame fills, r =
 * x0, y0, x1, y1 in page coordinates. 0 past the last player.
 */
int media_frame_rect(soie_node *doc, int i, int bgr, const struct box **b,
	int *r)
{
	struct media *m = doc->u.doc->media;
	struct player *p;
	const struct box *k;

	if (!m || i >= m->n)
		return 0;
	p = &m->v[i];
	*b = NULL;
	k = element_box(p->el);
	if (!k || k->type != B_REPLACED || !k->style)
		return 1;
	pass_begin(p, k, bgr);
	if (!p->frame.rgba || !p->frame.opaque)
		return 1;
	r[0] = p->fr[0] > iceil(k->x) ? p->fr[0] : iceil(k->x);
	r[1] = p->fr[1] > iceil(k->y) ? p->fr[1] : iceil(k->y);
	r[2] = p->fr[2] < ifloor(k->x + k->w) ? p->fr[2] : ifloor(k->x + k->w);
	r[3] = p->fr[3] < ifloor(k->y + k->h) ? p->fr[3] : ifloor(k->y + k->h);
	*b = k;
	return 1;
}

/* Black where the frame (pixels r) leaves b's content box bare */
static void letterbox(struct canvas *c, const struct box *b, const int *r)
{
	static const unsigned char black[4] = { 0, 0, 0, 255 };
	float x0 = (float)r[0], y0 = (float)r[1], x1 = (float)r[2];
	float y1 = (float)r[3];

	if (y0 > b->y)
		fill_rect(c, b->x, b->y, b->w, y0 - b->y, black);
	if (y1 < b->y + b->h)
		fill_rect(c, b->x, y1, b->w, b->y + b->h - y1, black);
	y0 = y0 > b->y ? y0 : b->y;
	y1 = y1 < b->y + b->h ? y1 : b->y + b->h;
	if (x0 > b->x)
		fill_rect(c, b->x, y0, x0 - b->x, y1 - y0, black);
	if (x1 < b->x + b->w)
		fill_rect(c, x1, y0, b->x + b->w - x1, y1 - y0, black);
}

void paint_media(struct canvas *c, const struct box *b)
{
	static const unsigned char black[4] = { 0, 0, 0, 255 };
	static const unsigned char shade[4] = { 0, 0, 0, 150 };
	static const unsigned char track[4] = { 255, 255, 255, 90 };
	static const unsigned char done[4] = { 255, 255, 255, 230 };
	const soie_node *el = b->node;
	struct player *p = find(el);
	soie_media_state st;
	const char *poster;
	const struct image *im = NULL;
	int video = !strcmp(el->name, "video"), shown = 0;
	float bar = b->h < BAR_H ? b->h : BAR_H;

	memset(&st, 0, sizeof(st));
	st.paused = 1;
	if (p) {
		pass_begin(p, b, c->bgr);
		st = p->pst;
	}
	if (video) {
		if (p && p->frame.rgba) {
			const int *r = p->fr;

			/*
			 * The frame hides all this canvas shows: what was
			 * to be painted under it was not (paint.c, cover).
			 * Anything in the way, a clip, a mask, an opacity,
			 * and the canvas is painted again without that.
			 */
			if (c->cover == b && p->frame.opaque && c->alpha == 1 &&
			    !c->mask && !c->cx0 && !c->cy0 && c->cx1 == c->w &&
			    c->cy1 == c->h &&
			    (float)r[0] <= c->ox && (float)r[1] <= c->oy &&
			    (float)r[2] >= c->ox + (float)c->w &&
			    (float)r[3] >= c->oy + (float)c->h &&
			    ifloor(b->x - c->ox) <= 0 &&
			    ifloor(b->y - c->oy) <= 0 &&
			    iceil(b->x + b->w - c->ox) >= c->w &&
			    iceil(b->y + b->h - c->oy) >= c->h)
				c->cover = NULL;
			if (p->frame.opaque)
				letterbox(c, b, r);
			else
				fill_rect(c, b->x, b->y, b->w, b->h, black);
			draw_placed(c, b, &p->frame, (float)r[0], (float)r[1],
				(float)(r[2] - r[0]), (float)(r[3] - r[1]),
				NULL);
			shown = 1;
		} else if ((poster = soie_element_get_attr(el, "poster")) &&
			   (im = image_get(el->doc, poster))) {
			draw_fitted(c, b, im, NULL);
			shown = 1;
		}
		if (!shown)
			fill_rect(c, b->x, b->y, b->w, b->h, black);
		paint_emit_occluder(c, b->x, b->y, b->x + b->w, b->y + b->h);
		if (st.paused && !soie_element_get_attr(el, "controls")) {
			float s = b->w < b->h ? b->w : b->h;

			s = s > 64 ? 64 : s / 2;
			fill_rect(c, b->x + (b->w - s) / 2, b->y + (b->h - s) / 2,
				s, s, shade);
			play_icon(c, b->x + (b->w - s) / 2,
				b->y + (b->h - s) / 2, s, 1);
		}
	}
	if (!soie_element_get_attr(el, "controls"))
		return;
	/* the bar: play/pause, then the progress */
	{
		float y = b->y + b->h - bar, w = b->w - bar - 8;

		fill_rect(c, b->x, y, b->w, bar, video ? shade : black);
		play_icon(c, b->x, y, bar, st.paused || st.ended);
		if (w > 0) {
			fill_rect(c, b->x + bar, y + bar / 2 - 2, w, 4, track);
			if (st.duration > 0)
				fill_rect(c, b->x + bar, y + bar / 2 - 2,
					w * (float)(st.time / st.duration), 4,
					done);
		}
	}
}

/* Process-wide host clipboard bridge (fallback in-memory buffer when unregistered) */
static void (*soie_clip_write_fn)(void *, const char *, size_t);
static char *(*soie_clip_read_fn)(void *, size_t *);
static void *soie_clip_data;
static char *soie_clip_buf;
static size_t soie_clip_len;

void soie_clipboard_register(
	void (*write_fn)(void *data, const char *utf8, size_t len),
	char *(*read_fn)(void *data, size_t *len), void *data)
{
	soie_clip_write_fn = write_fn;
	soie_clip_read_fn = read_fn;
	soie_clip_data = data;
}

void soie_clipboard_write(const char *utf8, size_t len)
{
	char *cp;

	if (!utf8)
		return;
	if (soie_clip_write_fn) {
		soie_clip_write_fn(soie_clip_data, utf8, len);
		return;
	}
	cp = malloc(len + 1);
	if (!cp)
		return;
	if (len)
		memcpy(cp, utf8, len);
	cp[len] = '\0';
	free(soie_clip_buf);
	soie_clip_buf = cp;
	soie_clip_len = len;
}

char *soie_clipboard_read(size_t *len)
{
	char *cp;

	if (len)
		*len = 0;
	if (soie_clip_read_fn)
		return soie_clip_read_fn(soie_clip_data, len);
	if (!soie_clip_buf)
		return NULL;
	cp = malloc(soie_clip_len + 1);
	if (!cp)
		return NULL;
	if (soie_clip_len)
		memcpy(cp, soie_clip_buf, soie_clip_len);
	cp[soie_clip_len] = '\0';
	if (len)
		*len = soie_clip_len;
	return cp;
}
