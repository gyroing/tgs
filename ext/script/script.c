/*
 * The script extension: QuickJS, and the natives the DOM is built on.
 *
 * C gives a small set of functions over Soie nodes (tree walking,
 * attributes, mutation, queries, layout, the host's services) on an
 * internal object; dom.js, run first in every context, builds the web
 * platform (Node, Element, events, timers, fetch, XHR...) on them.
 * Each node a script touches gets one wrapper object, alive as long as
 * its tree can be reached (see Wrappers), so expandos and listeners
 * survive.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static void tgs_log_console(int kind, const char *text) {
    const char *en = getenv("TGS_LOG_CONSOLE");
    if (!en || !*en || strcmp(en, "0") == 0 || !text) return;
    const char *td = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof(path), "%s/tgs_console.log", (td && *td) ? td : ".");
    FILE *fp = fopen(path, "a");
    if (!fp) return;
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_now);
    fprintf(fp, "[%s][kind=%d] %s\n", tbuf, kind, text);
    fclose(fp);
}

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <pthread.h>
#include <quickjs.h>

#include <soie/soie.h>
#include <soie/ext.h>
#include "digest.h"
#include "sab.h"
#ifdef SOIE_WASM
extern const JSCFunctionListEntry soie_wamr_natives[];
extern const size_t soie_wamr_natives_count;
extern void soie_wamr_cleanup_ctx(JSContext *js);
#endif
extern const JSCFunctionListEntry soie_webaudio_natives[];
extern const size_t soie_webaudio_natives_count;
extern void soie_webaudio_cleanup_ctx(JSContext *js);

/* longest a script may run at once: a runaway loop stops there, but an
 * interrupted page is broken for good (its promises reject in silence),
 * so it is long enough for heavy pages on slow machines */
#define RUN_MS 30000
/* JavaScript heap per page: a quarter of the RAM, 256 MB to 1 GB */
#define MEMORY_MIN (256UL << 20)
#define MEMORY_MAX (1024UL << 20)
/* a worker's: a quarter of its page's, at least 64 MB */
#define WORKER_MEMORY_MIN (64UL << 20)
/* C stack for QuickJS: 4 MB main / 1 MB worker (capped at <= half of actual
 * OS thread stack). 512 KB was too small for YouTube Polymer/ShadyDOM. */
#define STACK_SIZE (4UL << 20)
#define WORKER_STACK_SIZE (1UL << 20)

extern const unsigned char dom_bc[];
extern const size_t dom_bc_len;

static size_t memory_limit(void)
{
	static size_t limit;
	long pages, size;
	unsigned long long ram;

	if (limit)
		return limit;
	pages = sysconf(_SC_PHYS_PAGES);
	size = sysconf(_SC_PAGESIZE);
	ram = pages > 0 && size > 0 ? (unsigned long long)pages * size : 0;
	limit = ram / 4 < MEMORY_MIN ? MEMORY_MIN : ram / 4 > MEMORY_MAX ?
		MEMORY_MAX : (size_t)(ram / 4);
	return limit;
}

struct sctx {
	JSRuntime *rt;
	JSContext *js;
	soie_node *doc;
	const soie_script_host *host;
	char *url;
	char origin[300];	/* the origin C gives its requests */
	JSValue api;
	JSValue proto_for, dispatch, tick, frame, next_timer, names;
	/* nodes with a wrapper (struct wref their user pointer) */
	soie_node **wrapped;
	size_t nwrapped, capwrapped;
	double swept;		/* when wrappers were last put in their tree */
	JSValue docw;		/* the page's document's wrapper, held */
	double deadline;
	double stopped;		/* the deadline already reported */
	unsigned int intr_tick;	/* throttle clock_gettime in interrupt() */
	soie_node *written;	/* document.write: the last inserted node */
	struct modmap {
		char *scope;	/* NULL for top-level imports, else scope prefix */
		char *from;
		char *to;
		size_t scope_len;
		size_t from_len;
		uint32_t from_hash;
	} *maps;
	int nmap;
	/* documents scripts made (createHTMLDocument, DOMParser): inert,
	 * freed with the context */
	soie_node **docs;
	size_t ndocs;
	/* requests out in the background (fetch, async XHR) */
	JSValue received;	/* api.received(id, response) */
	struct job *done;	/* answered, for tick() */
	int inflight, next_id;
	/* the bytes of the images asked for (requestAsync's image), kept
	 * from the scripts: an id each, until c2dImage() decodes them */
	struct imgres {
		struct imgres *next;
		int id, clean;
		char *data;
		size_t len;
	} *images;
	/* the heap measured last (every 10 s), in 32 MB steps logged */
	double heap_at;
	int heap_step;
	/* Web Workers: a page's, and a worker's own (self) */
	struct wk *workers, *self;
	struct wport *wports;
	int next_worker;
	int closing;		/* the worker called close() */
	JSValue wevent;		/* api.workerEvent(id, type, data) */
	JSValue fmessage;	/* api.frameMessage(portId, srcWin, srcEl, origin, data, ports) */
	JSValue wsevent;	/* api.wsEvent(id, kind, code, wasClean, data) */
	JSValue bcevent;	/* api.bcEvent(chan, senderId, data) */
	JSValue stevent;	/* api.stEvent(key, oldVal, newVal, url) */
	JSValue swcreq;		/* api.swCReq(id, url, method, headers) */
	pthread_t owner_tid;
	char sw_scope[1024];	/* active controlling ServiceWorker scope */
	struct bcmsg *bc_in, *bc_tail;
	struct stmsg *st_in, *st_tail;
	struct sw_c_req *sw_in, *sw_tail, *sw_inflight;
	struct sctx *ctx_next;
};

struct sw_c_req {
	unsigned int id;
	char *url;
	char *method;
	char *headers;
	int done;
	int handled;
	int status;
	int orphaned;
	char *res_headers;
	char *res_body;
	size_t res_len;
	pthread_cond_t cond;
	struct sw_c_req *next;
};

struct stmsg {
	struct stmsg *next;
	char *key;
	char *old_val;
	char *new_val;
	char *url;
};

struct bcmsg {
	struct bcmsg *next;
	char *chan;
	uint32_t sender_id;
	size_t len;
	char data[];
};
static struct sctx *all_ctxs;

/* Web Workers (see below): their messages, and a worker */
enum { W_MESSAGE, W_ERROR, W_LOG };

#define MAX_WMSG_PORTS 32
#define WPORT_BIT 0x40000000u

struct wmsg {
	struct wmsg *next;
	int kind, level;	/* W_*; a log's SOIE_MSG_* */
	int nports;
	unsigned int ports[MAX_WMSG_PORTS];
	uint8_t **sabs;
	size_t nsabs;
	size_t len;
	char data[];		/* serialized value, or text */
};

struct wport {
	unsigned int id;
	struct wport *peer;
	struct sctx *page;
	struct wk *wk;		/* NULL: owned by page */
	int transit;
	int closed;
	struct wmsg *inbox;
	struct wport *next;
};

struct wwsev {
	struct wwsev *next;
	unsigned int ws_id;
	int kind, code, was_clean;
	size_t len;
	unsigned char data[];
};

struct wk {
	int id;
	struct sctx *page;	/* its page's context */
	soie_script_host host;	/* the page's request, ws, and data */
	char *url, *src;	/* src: NULL until the page fetched it */
	char origin[300];	/* its page's, "null" for a data: URL */
	char *sw_scope;		/* non-NULL when this worker is a ServiceWorker */
	size_t srclen;
	int module;
	int is_sw;
	struct wmsg *in, *out;	/* to the worker, to the page */
	struct wwsev *ws_in, *ws_tail;	/* WebSocket events routed to this worker */
	unsigned int *ws_ids;	/* active ws_ids owned by this worker */
	size_t nws, capws;
	int started;		/* the thread runs */
	int stop;		/* terminate() or the page gone: atomic */
	int dropped;		/* terminate(): its messages are not told */
	int done;		/* the thread ended */
	pthread_t thread;
	pthread_cond_t wake;
	struct wk *next;	/* the page's workers */
};

#define WORKER_WAIT 3		/* ms a page looks for its workers' messages */

/* stop is read while the worker runs (interrupt()), unlocked */
static int stopped(struct wk *w)
{
	return __atomic_load_n(&w->stop, __ATOMIC_RELAXED);
}

static JSClassID node_class;

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1000 + (double)t.tv_nsec / 1e6;
}

static struct sctx *ctx_of(JSContext *js)
{
	return JS_GetContextOpaque(js);
}

static void wk_log(struct wk *w, int kind, const char *text, int error);

static void message(struct sctx *c, int kind, const char *text)
{
    tgs_log_console(kind, text);

	/* a worker's go to its page, the host is the main thread's */
	if (c->self)
		wk_log(c->self, kind, text, 0);
	else if (c->host->message)
		c->host->message(c->host->data, kind, text);
}

/*
 * Content Security Policy: may the page run this? kind is a
 * SOIE_CSP_*, url a script fetched (else text, inline code), nonce
 * its element's. Refused: said on the console, as browsers do. A
 * worker has no document: no policy (CSP 3 gives it its response's,
 * not done).
 */
static int csp_ok(struct sctx *c, int kind, const char *url,
	const char *nonce, const char *text, size_t len, int parser,
	int quiet)
{
	static const char *const algs[] = { "SHA-256", "SHA-384", "SHA-512" };
	static const char *const pre[] = { "sha256-", "sha384-", "sha512-" };
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"abcdefghijklmnopqrstuvwxyz0123456789+/";
	char hbuf[3][100], msg[600];
	const char *hashes[4], *dir;
	int want, i, n = 0, ok;

	if (!c->doc || !soie_document_has_csp(c->doc))
		return 1;
	want = url ? 0 : soie_csp_hashes(c->doc, kind);
	for (i = 0; i < 3; i++) {
		uint8_t d[64];
		int k, dl;
		char *o;

		if (!(want & (1 << i)) ||
		    (dl = digest(algs[i], text ? text : "", text ? len : 0,
		     d)) < 0)
			continue;
		o = hbuf[n] + sprintf(hbuf[n], "%s", pre[i]);
		for (k = 0; k < dl; k += 3) {
			unsigned v = (unsigned)d[k] << 16 |
				(k + 1 < dl ? (unsigned)d[k + 1] << 8 : 0) |
				(k + 2 < dl ? d[k + 2] : 0);

			*o++ = b64[v >> 18 & 63];
			*o++ = b64[v >> 12 & 63];
			*o++ = k + 1 < dl ? b64[v >> 6 & 63] : '=';
			*o++ = k + 2 < dl ? b64[v & 63] : '=';
		}
		*o = 0;
		hashes[n] = hbuf[n];
		n++;
	}
	hashes[n] = NULL;
	ok = soie_csp_allows(c->doc, kind, url, nonce, hashes, parser, &dir);
	if (!ok && !quiet) {
		snprintf(msg, sizeof(msg), "Refused to %s%s%.400s%s: it "
			"violates the Content Security Policy directive %s",
			kind == SOIE_CSP_EVAL ? "evaluate a string as "
			"JavaScript" : kind == SOIE_CSP_WORKER ?
			"create a worker" : url ? "load the script" :
			kind == SOIE_CSP_SCRIPT_ATTR ? "run an inline "
			"event handler or javascript: URL" :
			"run an inline script", url ? " '" : "",
			url ? url : "", url ? "'" : "", dir);
		message(c, SOIE_MSG_ERROR, msg);
	}
	return ok;
}

/* csp(kind, url, text, quiet): true when the policies allow it (dom.js asks
 * for handlers, javascript: URLs and eval) */
static JSValue n_csp(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const char *url = NULL, *text = NULL;
	size_t len = 0;
	int kind = 0, ok;

	(void)this;
	if (argc > 0)
		JS_ToInt32(js, &kind, argv[0]);
	if (argc > 1 && JS_IsString(argv[1]))
		url = JS_ToCString(js, argv[1]);
	if (argc > 2 && JS_IsString(argv[2]))
		text = JS_ToCStringLen(js, &len, argv[2]);
	ok = csp_ok(c, kind, url, NULL, text, len, 0,
		argc > 3 && JS_ToBool(js, argv[3]));
	JS_FreeCString(js, url);
	JS_FreeCString(js, text);
	return JS_NewBool(js, ok);
}

static void report(struct sctx *c)
{
	JSValue e = JS_GetException(c->js), stack;
	const char *msg = JS_ToCString(c->js, e), *st = NULL;
	char *line;

	if (JS_IsError(c->js, e)) {
		stack = JS_GetPropertyStr(c->js, e, "stack");
		if (!JS_IsUndefined(stack))
			st = JS_ToCString(c->js, stack);
		JS_FreeValue(c->js, stack);
	}
	line = malloc(strlen(msg ? msg : "?") + strlen(st ? st : "") + 2);
	if (line) {
		sprintf(line, "%s\n%s", msg ? msg : "?", st ? st : "");
		message(c, SOIE_MSG_ERROR, line);
		free(line);
	}
	/* a worker's uncaught error: an error event on its Worker */
	if (c->self)
		wk_log(c->self, 0, msg ? msg : "error", 1);
	JS_FreeCString(c->js, msg);
	if (st)
		JS_FreeCString(c->js, st);
	JS_FreeValue(c->js, e);
}


static void promise_rejection(JSContext *js, JSValueConst promise,
	JSValueConst reason, JS_BOOL is_handled, void *opaque)
{
	struct sctx *c = opaque;
	const char *msg = NULL, *stk = NULL;
	JSValue sv = JS_UNDEFINED;
	char buf[1024];

	(void)promise;
	if (is_handled || !c || !c->host)
		return;
	msg = JS_ToCString(js, reason);
	if (JS_IsObject(reason)) {
		sv = JS_GetPropertyStr(js, reason, "stack");
		if (JS_IsString(sv))
			stk = JS_ToCString(js, sv);
	}
	if (stk && *stk)
		snprintf(buf, sizeof(buf), "unhandled rejection: %s\n%s",
			msg ? msg : "(unknown)", stk);
	else
		snprintf(buf, sizeof(buf), "unhandled rejection: %s",
			msg ? msg : "(unknown)");
	message(c, SOIE_MSG_ERROR, buf);
	if (stk)
		JS_FreeCString(js, stk);
	JS_FreeValue(js, sv);
	if (msg)
		JS_FreeCString(js, msg);
}

/* After every entry into JS: promise jobs, errors reported. */
static void settle(struct sctx *c, JSValue v)
{
	JSContext *js;
	int r;

	if (JS_IsException(v))
		report(c);
	JS_FreeValue(c->js, v);
	while ((r = JS_ExecutePendingJob(c->rt, &js)) != 0)
		if (r < 0)
			report(c);
}

static int interrupt(JSRuntime *rt, void *opaque)
{
	struct sctx *c = opaque;

	(void)rt;
	/* a worker may compute as long as it likes, until terminated */
	if (c->self)
		return stopped(c->self);
	if (!c->deadline)
		return 0;
	if ((++c->intr_tick & 7u) != 0)
		return 0;
	if (now_ms() <= c->deadline)
		return 0;
	/* said once: inside a promise job the stop is a silent rejection,
	 * the page just stays half done (a loader spinning for ever) */
	if (c->stopped != c->deadline) {
		char line[96];

		c->stopped = c->deadline;
		snprintf(line, sizeof(line), "script stopped after %d s: the "
			"page may be left half done", RUN_MS / 1000);
		message(c, SOIE_MSG_ERROR, line);
	}
	return 1;
}

/*
 * Wrappers. A node keeps its wrapper, the same object with what the
 * page put on it, as long as its tree can be reached: the document,
 * or a tree out of it that a script holds a node of (its root, or a
 * node below whose root and siblings scripts reach through it). Each
 * wrapper holds its tree root's wrapper (the anchor), the root holds
 * the wrappers of its tree (members), and both are told to the
 * collector (mark()): a tree no script reaches is a cycle it frees.
 * The page's document is held for good. Kept forever instead, every
 * node a page touched held its wrapper and all it reached: YouTube grew
 * 60 MB a video, out of memory at the third. A shadow tree is a part
 * of its host's tree: its wrappers live as long as the host's.
 */
struct wref {
	JSValue obj;		/* the wrapper, not a reference */
	soie_node *n, *root;	/* its node, the root of its tree then */
	JSValue anchor;		/* the root's wrapper, unless it is it */
	size_t mi;		/* in the root's members */
	JSValue *members;	/* a root's: its tree's wrappers */
	size_t nm, cm;
	size_t i;		/* in c->wrapped */
};

static struct wref *wref_of(JSValueConst val)
{
	soie_node *n = JS_GetOpaque(val, node_class);
	struct wref *w = n ? soie_node_user(n) : NULL;

	return w && JS_VALUE_GET_PTR(w->obj) == JS_VALUE_GET_PTR(val) ? w :
		NULL;
}

/* What a wrapper holds, for the cycle collector */
static void mark(JSRuntime *rt, JSValueConst val, JS_MarkFunc *mf)
{
	struct wref *w = wref_of(val);
	size_t k;

	if (!w)
		return;
	JS_MarkValue(rt, w->anchor, mf);
	for (k = 0; k < w->nm; k++)
		JS_MarkValue(rt, w->members[k], mf);
}

/* A wrapper freed: its node lets go of it, it of what it held */
static void finalize(JSRuntime *rt, JSValue val)
{
	struct sctx *c = JS_GetRuntimeOpaque(rt);
	struct wref *w = wref_of(val);
	soie_node *last;
	size_t k;

	if (!c || !w)
		return;
	JS_FreeValueRT(rt, w->anchor);
	for (k = 0; k < w->nm; k++)
		JS_FreeValueRT(rt, w->members[k]);
	free(w->members);
	last = c->wrapped[--c->nwrapped];
	c->wrapped[w->i] = last;
	((struct wref *)soie_node_user(last))->i = w->i;
	soie_node_set_user(w->n, NULL);
	/* a canvas or an image no script holds, in no tree: its bitmap
	 * is of no use, and it lives as long as the document */
	soie_canvas_forget(w->n);
	free(w);
}

static JSValue wrap(struct sctx *c, soie_node *n);

/* The node above n: its parent, or its host for a shadow root */
static soie_node *above(const soie_node *n)
{
	soie_node *p = soie_node_parent(n);

	return p ? p : soie_shadow_host(n);
}

/* w in the members of the root of its tree now, out of the old one's:
 * the new hold first, w never goes in between; w is not touched once
 * the old is let go (it may be freed then) */
static void rehome(struct sctx *c, struct wref *w)
{
	soie_node *r = w->n, *old = w->root;
	struct wref *rw, *ow = NULL, *moved;
	JSValue anchor = JS_UNDEFINED, member = JS_UNDEFINED;
	JSValue old_anchor = w->anchor;
	size_t old_mi = w->mi;

	while (above(r))
		r = above(r);
	if (r == old)
		return;
	if (old && old != w->n)
		ow = soie_node_user(old);
	if (r != w->n) {
		anchor = wrap(c, r);
		if (JS_IsException(anchor))
			return;
		rw = soie_node_user(r);
		if (rw->nm == rw->cm) {
			rw->cm = rw->cm ? rw->cm * 2 : 16;
			rw->members = realloc(rw->members, rw->cm *
				sizeof(*rw->members));
			if (!rw->members)
				abort();
		}
		w->mi = rw->nm;
		rw->members[rw->nm++] = JS_DupValue(c->js, w->obj);
	}
	if (r == c->doc && JS_IsUndefined(c->docw))
		c->docw = JS_DupValue(c->js, ((struct wref *)
			soie_node_user(r))->obj);
	w->anchor = anchor;
	w->root = r;
	if (ow) {
		member = ow->members[old_mi];
		ow->members[old_mi] = ow->members[--ow->nm];
		if (old_mi < ow->nm && (moved = wref_of(
		    ow->members[old_mi])))
			moved->mi = old_mi;
		JS_FreeValue(c->js, old_anchor);
		JS_FreeValue(c->js, member);
	}
}

/* Each wrapper in its tree's members, once a second (a node taken out
 * stays held by the old tree until then). From the end: a wrapper
 * freed takes the last one's place, already looked at. */
static void sweep(struct sctx *c)
{
	size_t i;

	if (now_ms() - c->swept < 1000)
		return;
	c->swept = now_ms();
	for (i = c->nwrapped; i-- > 0;)
		if (i < c->nwrapped)
			rehome(c, soie_node_user(c->wrapped[i]));
}

/* The node after n below top in tree order, shadow trees included (a
 * host's right after it): without recursion, shadow trees nest as
 * deep as a page likes */
static soie_node *next_deep(soie_node *n, soie_node *top)
{
	soie_node *h;

	if ((h = soie_shadow_root(n)) || (h = soie_node_first_child(n)))
		return h;
	for (; n != top; n = h) {
		if ((h = soie_node_next_sibling(n)))
			return h;
		if ((h = soie_node_parent(n)))
			continue;
		/* out of a shadow tree: its host's children */
		if (!(h = soie_shadow_host(n)))
			break;
		if (soie_node_first_child(h))
			return soie_node_first_child(h);
	}
	return NULL;
}

/* Nodes inserted: their wrappers, and those below, in the new tree at
 * once (left in the old one, they could go with it before the sweep);
 * those of shadow trees below too */
static void strengthen(struct sctx *c, soie_node *top)
{
	soie_node *n;
	struct wref *w;

	for (n = top; n; n = next_deep(n, top))
		if ((w = soie_node_user(n)))
			rehome(c, w);
}

static JSValue wrap(struct sctx *c, soie_node *n)
{
	JSValue proto, obj, args[3];
	struct wref *w;
	const char *name = "";

	if (!n)
		return JS_NULL;
	if ((w = soie_node_user(n)))
		return JS_DupValue(c->js, w->obj);
	if (soie_node_get_type(n) == SOIE_ELEMENT)
		name = soie_element_name(n);
	else if (soie_shadow_host(n))
		name = "#shadow-root";	/* ShadowRoot's prototype */
	args[0] = JS_NewInt32(c->js, soie_node_get_type(n));
	args[1] = JS_NewString(c->js, name);
	args[2] = JS_NewInt32(c->js, soie_node_get_type(n) == SOIE_ELEMENT ?
		(int)soie_element_ns(n) : 0);
	proto = JS_Call(c->js, c->proto_for, JS_UNDEFINED, 3, args);
	JS_FreeValue(c->js, args[1]);
	if (JS_IsException(proto))
		return proto;
	obj = JS_NewObjectProtoClass(c->js, proto, node_class);
	JS_FreeValue(c->js, proto);
	if (JS_IsException(obj))
		return obj;
	JS_SetOpaque(obj, n);
	w = calloc(1, sizeof(*w));
	if (!w)
		abort();
	w->obj = obj;
	w->n = n;
	w->anchor = JS_UNDEFINED;
	w->i = c->nwrapped;
	soie_node_set_user(n, w);
	if (c->nwrapped == c->capwrapped) {
		c->capwrapped = c->capwrapped ? c->capwrapped * 2 : 256;
		c->wrapped = realloc(c->wrapped, c->capwrapped *
			sizeof(*c->wrapped));
		if (!c->wrapped)
			abort();
	}
	c->wrapped[c->nwrapped++] = n;
	rehome(c, w);
	return obj;
}

static soie_node *unwrap(JSValueConst v)
{
	return JS_GetOpaque(v, node_class);
}

/* Argument helpers: natives are only called by dom.js, which checks
 * what users pass; a wrong node here is a TypeError, not a crash. */
#define NODE(i, n) \
	soie_node *n = argc > (i) ? unwrap(argv[i]) : NULL; \
	if (!n) \
		return JS_ThrowTypeError(js, "not a node")
#define STR(i, s) \
	const char *s = argc > (i) ? JS_ToCString(js, argv[i]) : NULL; \
	if (!s) \
		return JS_EXCEPTION

static JSValue str_or_null(JSContext *js, const char *s)
{
	return s ? JS_NewString(js, s) : JS_NULL;
}

/* Natives: the tree */

static JSValue n_type(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	(void)this;
	return JS_NewInt32(js, soie_node_get_type(n));
}

static JSValue n_name(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	(void)this;
	switch (soie_node_get_type(n)) {
	case SOIE_ELEMENT:
		return JS_NewString(js, soie_element_name(n));
	case SOIE_DOCTYPE:
		return JS_NewString(js, soie_doctype_name(n));
	default:
		return JS_NewString(js, "");
	}
}

static JSValue n_ns(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	(void)this;
	return JS_NewInt32(js, soie_node_get_type(n) == SOIE_ELEMENT ?
		(int)soie_element_ns(n) : 0);
}

static JSValue n_rel(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv, int magic)
{
	soie_node *r = NULL;
	NODE(0, n);

	(void)this;
	switch (magic) {
	case 0: r = soie_node_parent(n); break;
	case 1: r = soie_node_first_child(n); break;
	case 2: r = soie_node_last_child(n); break;
	case 3: r = soie_node_next_sibling(n); break;
	case 4: r = soie_node_prev_sibling(n); break;
	case 5: r = soie_template_content(n); break;
	case 6: r = soie_document_element(n); break;
	case 7: r = soie_node_document(n); break;
	case 8: r = soie_shadow_host(n); break;
	case 9:	/* Element.shadowRoot */
		r = soie_shadow_root(n);
		if (r && !soie_shadow_open(r))
			r = NULL;
		break;
	case 10:	/* an event's way up: slot, parent, host */
		if (!(r = soie_assigned_slot(n)))
			r = above(n);
		break;
	case 11: r = soie_shadow_root(n); break;	/* closed too */
	}
	return wrap(ctx_of(js), r);
}

/* All the children at once: childNodes without a call per node. */
static JSValue n_children(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue a;
	soie_node *k;
	uint32_t i = 0;
	int elements = argc > 1 && JS_ToBool(js, argv[1]);
	NODE(0, n);

	(void)this;
	a = JS_NewArray(js);
	for (k = soie_node_first_child(n); k; k = soie_node_next_sibling(k))
		if (!elements || soie_node_get_type(k) == SOIE_ELEMENT)
			JS_SetPropertyUint32(js, a, i++, wrap(ctx_of(js), k));
	return a;
}

static JSValue n_data(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const char *d;
	size_t len;
	NODE(0, n);

	(void)this;
	d = soie_node_data(n, &len);
	return d ? JS_NewStringLen(js, d, len) : JS_NULL;
}

/* textContent of an element or fragment, without wrapping its nodes */
static JSValue n_text(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	char *out = NULL;
	size_t len = 0, cap = 0, k;
	soie_node *top, *n;
	const char *d;
	JSValue r;
	NODE(0, t);

	(void)this;
	top = t;
	for (n = soie_node_first_child(top); n; ) {
		if (soie_node_get_type(n) == SOIE_TEXT) {
			d = soie_node_data(n, &k);
			if (len + k + 1 > cap) {
				cap = (len + k + 1) * 2;
				out = realloc(out, cap);
				if (!out)
					abort();
			}
			memcpy(out + len, d, k);
			len += k;
		}
		if (soie_node_get_type(n) == SOIE_ELEMENT &&
		    soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n != top && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = n == top ? NULL : soie_node_next_sibling(n);
	}
	r = JS_NewStringLen(js, out ? out : "", len);
	free(out);
	return r;
}

static JSValue n_set_data(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	size_t len;
	const char *s;
	NODE(0, n);

	(void)this;
	s = argc > 1 ? JS_ToCStringLen(js, &len, argv[1]) : NULL;
	if (!s)
		return JS_EXCEPTION;
	soie_node_set_data(n, s, len);
	JS_FreeCString(js, s);
	return JS_UNDEFINED;
}

static JSValue n_attrs(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue a, e;
	size_t i, k;
	NODE(0, n);

	(void)this;
	a = JS_NewArray(js);
	if (soie_node_get_type(n) != SOIE_ELEMENT)
		return a;
	k = soie_element_attr_count(n);
	for (i = 0; i < k; i++) {
		e = JS_NewArray(js);
		JS_SetPropertyUint32(js, e, 0,
			JS_NewString(js, soie_element_attr_name(n, i)));
		JS_SetPropertyUint32(js, e, 1,
			JS_NewString(js, soie_element_attr_value(n, i)));
		JS_SetPropertyUint32(js, e, 2,
			JS_NewInt32(js, soie_element_attr_ns(n, i)));
		JS_SetPropertyUint32(js, a, (uint32_t)i, e);
	}
	return a;
}

static JSValue n_get_attr(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue r;
	NODE(0, n);
	STR(1, name);

	(void)this;
	r = soie_node_get_type(n) == SOIE_ELEMENT ?
		str_or_null(js, soie_element_get_attr(n, name)) : JS_NULL;
	JS_FreeCString(js, name);
	return r;
}

static JSValue n_set_attr(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const char *value;
	NODE(0, n);
	STR(1, name);

	(void)this;
	value = argc > 2 ? JS_ToCString(js, argv[2]) : NULL;
	if (!value) {
		JS_FreeCString(js, name);
		return JS_EXCEPTION;
	}
	soie_element_set_attr(n, name, value);
	JS_FreeCString(js, name);
	JS_FreeCString(js, value);
	return JS_UNDEFINED;
}

static JSValue n_remove_attr(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	STR(1, name);

	(void)this;
	soie_element_remove_attr(n, name);
	JS_FreeCString(js, name);
	return JS_UNDEFINED;
}

/* In the page: not in a fragment, nor in a document a script made; a
 * shadow tree is if its host is */
static int connected(struct sctx *c, soie_node *n)
{
	while (above(n))
		n = above(n);
	return n == c->doc;
}

static JSValue n_connected(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	return JS_NewBool(js, connected(ctx_of(js), n));
}

/* Scripts inside nodes just inserted run, in tree order: inline ones
 * now, external ones from a task (api.later) unless sync, as
 * document.write's do. */
static void run_inserted(struct sctx *c, soie_node **v, size_t n, int sync)
{
	JSValue later = JS_GetPropertyStr(c->js, c->api, "later"), el, r;

	soie_node *k, *top;
	size_t i;

	for (i = 0; i < n; i++) {
		if (!connected(c, v[i]))
			continue;
		for (k = top = v[i]; k; ) {
			if (soie_node_get_type(k) == SOIE_ELEMENT &&
			    !strcmp(soie_element_name(k), "script")) {
				if (sync || !soie_element_get_attr(k, "src")) {
					soie_script_element(k);
				} else {
					el = wrap(c, k);
					r = JS_Call(c->js, later, JS_UNDEFINED, 1,
						&el);
					JS_FreeValue(c->js, r);
					JS_FreeValue(c->js, el);
				}
			}
			if (soie_node_first_child(k)) {
				k = soie_node_first_child(k);
				continue;
			}
			while (k != top && !soie_node_next_sibling(k))
				k = soie_node_parent(k);
			k = k == top ? NULL : soie_node_next_sibling(k);
		}
	}
	JS_FreeValue(c->js, later);
}

static JSValue n_run_script(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, el);

	(void)this;
	soie_script_element(el);
	return JS_UNDEFINED;
}

static JSValue n_insert(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node *ref = argc > 2 ? unwrap(argv[2]) : NULL, **v, *k;
	size_t nv = 0;
	int r;
	NODE(0, parent);
	NODE(1, child);

	(void)this;
	/* what gets inserted: the child, or a fragment's children */
	if (soie_node_get_type(child) == SOIE_DOCUMENT_FRAGMENT) {
		for (k = soie_node_first_child(child); k;
		     k = soie_node_next_sibling(k))
			nv++;
	} else {
		nv = 1;
	}
	v = malloc((nv + 1) * sizeof(*v));
	if (!v)
		abort();
	if (soie_node_get_type(child) == SOIE_DOCUMENT_FRAGMENT) {
		nv = 0;
		for (k = soie_node_first_child(child); k;
		     k = soie_node_next_sibling(k))
			v[nv++] = k;
	} else {
		v[0] = child;
	}
	/* from another document: adopted first, as the DOM does */
	if (soie_node_document(child) != soie_node_document(parent))
		soie_node_adopt(soie_node_document(parent), child);
	r = soie_node_insert_before(parent, child, ref);
	if (!r) {
		size_t i;

		for (i = 0; i < nv; i++)
			strengthen(ctx_of(js), v[i]);
		run_inserted(ctx_of(js), v, nv, 0);
	}
	free(v);
	return JS_NewBool(js, r == 0);
}

static JSValue n_remove(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	soie_node_remove(n);
	return JS_UNDEFINED;
}

/* The document node d belongs to: a node argument's, else the page */
static soie_node *doc_arg(struct sctx *c, int argc, JSValueConst *argv,
	int i)
{
	soie_node *d = argc > i ? unwrap(argv[i]) : NULL;

	return d ? soie_node_document(d) : c->doc;
}

/* createElement(ns, name[, doc]), createText(s[, doc]),
 * createComment(s[, doc]), createFragment([doc]) */
static JSValue n_create(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv, int magic)
{
	struct sctx *c = ctx_of(js);
	soie_node *n = NULL, *doc = doc_arg(c, argc, argv,
		magic == 0 ? 2 : magic == 3 ? 0 : 1);
	size_t len = 0;
	const char *s = NULL;
	int32_t ns = 0;

	(void)this;
	if (magic == 0) {
		if (argc < 2 || JS_ToInt32(js, &ns, argv[0]))
			return JS_EXCEPTION;
		s = JS_ToCString(js, argv[1]);
		if (!s)
			return JS_EXCEPTION;
		n = soie_element_new(doc, (soie_ns)ns, s);
	} else if (magic == 1 || magic == 2) {
		s = argc > 0 ? JS_ToCStringLen(js, &len, argv[0]) : NULL;
		if (!s)
			return JS_EXCEPTION;
		n = magic == 1 ? soie_text_new(doc, s, len) :
			soie_comment_new(doc, s, len);
	} else {
		n = soie_document_fragment_new(doc);
	}
	if (s)
		JS_FreeCString(js, s);
	return wrap(c, n);
}

static JSValue n_clone(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node *k;
	NODE(0, n);

	(void)this;
	if (soie_node_get_type(n) == SOIE_DOCUMENT)
		return JS_ThrowTypeError(js, "cannot clone a document");
	k = soie_node_clone(n, argc > 1 && JS_ToBool(js, argv[1]));
	return wrap(ctx_of(js), k);
}

static JSValue n_serialize(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue r;
	size_t len;
	char *s;
	NODE(0, n);

	(void)this;
	s = soie_node_serialize(n, argc > 1 && JS_ToBool(js, argv[1]), &len);
	r = JS_NewStringLen(js, s, len);
	free(s);
	return r;
}

static void skip_scripts(soie_node *top)
{
	soie_node *k;

	for (k = soie_node_first_child(top); k; ) {
		if (soie_node_get_type(k) == SOIE_ELEMENT &&
		    !strcmp(soie_element_name(k), "script"))
			soie_script_skip(k);
		if (soie_node_first_child(k)) {
			k = soie_node_first_child(k);
			continue;
		}
		while (k != top && !soie_node_next_sibling(k))
			k = soie_node_parent(k);
		k = k == top ? NULL : soie_node_next_sibling(k);
	}
}

static soie_node *parse_fragment(struct sctx *c, soie_node *context,
	const char *html, size_t len)
{
	soie_html_options o = { "UTF-8", 1 };
	soie_ns ns = SOIE_NS_HTML;
	const char *name = "body";

	if (context && soie_node_get_type(context) == SOIE_ELEMENT) {
		ns = soie_element_ns(context);
		name = soie_element_name(context);
	}
	return soie_html_parse_fragment(context ? soie_node_document(context) :
		c->doc, ns, name, html, len, &o);
}

/* A document of its own (createHTMLDocument, DOMParser, responseXML):
 * inert, its scripts never run, freed with the context. A true second
 * argument parses XML: a SyntaxError when it is not well formed. */
static JSValue n_new_document(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_html_options o = { "UTF-8", 0 };
	soie_node *d, **v;
	size_t len;
	const char *s = argc > 0 ? JS_ToCStringLen(js, &len, argv[0]) : NULL;

	(void)this;
	if (!s)
		return JS_EXCEPTION;
	if (argc > 1 && JS_ToBool(js, argv[1])) {
		const char *err = "";
		size_t line = 0;

		d = soie_xml_parse(s, len, &err, &line);
		JS_FreeCString(js, s);
		if (!d)
			return JS_ThrowSyntaxError(js, "XML, line %lu: %s",
				(unsigned long)line, err);
	} else {
		d = soie_html_parse(s, len, &o);
		JS_FreeCString(js, s);
		if (!d)
			return JS_ThrowOutOfMemory(js);
	}
	skip_scripts(d);
	v = realloc(c->docs, (c->ndocs + 1) * sizeof(*v));
	if (!v)
		abort();
	c->docs = v;
	c->docs[c->ndocs++] = d;
	return wrap(c, d);
}

/* adopt(doc, node): node and its subtree move to doc's document */
static JSValue n_adopt(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, d);
	NODE(1, n);

	(void)this;
	if (soie_node_adopt(soie_node_document(d), n))
		return JS_ThrowTypeError(js,
			"cannot adopt a document or a shadow root");
	return JS_UNDEFINED;
}

/* innerHTML and friends: scripts in the markup never run. */
static JSValue n_parse(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *ctxnode = argc > 0 ? unwrap(argv[0]) : NULL, *f;
	size_t len;
	const char *s = argc > 1 ? JS_ToCStringLen(js, &len, argv[1]) : NULL;

	(void)this;
	if (!s)
		return JS_EXCEPTION;
	f = parse_fragment(c, ctxnode, s, len);
	JS_FreeCString(js, s);
	skip_scripts(f);
	return wrap(c, f);
}

/* document.write(): after the running script, whose scripts run. */
static JSValue n_write(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *cur = soie_script_current(c->doc), *parent, *f, *ref, **v;
	soie_node *k;
	size_t len, nv = 0;
	const char *s = argc > 0 ? JS_ToCStringLen(js, &len, argv[0]) : NULL;

	(void)this;
	if (!s)
		return JS_EXCEPTION;
	if (cur && soie_node_parent(cur)) {
		parent = soie_node_parent(cur);
		if (!c->written || soie_node_parent(c->written) != parent)
			c->written = cur;
	} else {
		/* after loading: at the end of <body> */
		parent = soie_document_element(c->doc);
		for (k = parent ? soie_node_last_child(parent) : NULL; k;
		     k = soie_node_prev_sibling(k))
			if (soie_node_get_type(k) == SOIE_ELEMENT &&
			    !strcmp(soie_element_name(k), "body"))
				break;
		parent = k ? k : parent;
		c->written = parent ? soie_node_last_child(parent) : NULL;
	}
	if (!parent) {
		JS_FreeCString(js, s);
		return JS_UNDEFINED;
	}
	f = parse_fragment(c, parent, s, len);
	JS_FreeCString(js, s);
	for (k = soie_node_first_child(f); k; k = soie_node_next_sibling(k))
		nv++;
	v = malloc((nv + 1) * sizeof(*v));
	if (!v)
		abort();
	nv = 0;
	for (k = soie_node_first_child(f); k; k = soie_node_next_sibling(k))
		v[nv++] = k;
	ref = c->written ? soie_node_next_sibling(c->written) :
		soie_node_first_child(parent);
	soie_node_insert_before(parent, f, ref);
	soie_node_free(f);
	if (nv)
		c->written = v[nv - 1];
	run_inserted(ctx_of(js), v, nv, 1);
	free(v);
	return JS_UNDEFINED;
}

static JSValue n_matches(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int m;
	NODE(0, n);
	STR(1, sel);

	(void)this;
	m = soie_element_matches(n, sel);
	JS_FreeCString(js, sel);
	if (m < 0)
		return JS_Throw(js, JS_NewError(js));
	return JS_NewBool(js, m);
}

static JSValue n_query(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node **v;
	size_t n, i;
	int32_t max = 0;
	JSValue a;
	NODE(0, root);
	STR(1, sel);

	(void)this;
	if (argc > 2)
		JS_ToInt32(js, &max, argv[2]);
	v = soie_query(root, sel, max > 0 ? (size_t)max : 0, &n);
	JS_FreeCString(js, sel);
	if (!v)
		return JS_Throw(js, JS_NewError(js));
	a = JS_NewArray(js);
	for (i = 0; i < n; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i, wrap(ctx_of(js), v[i]));
	free(v);
	return a;
}

/* Natives: shadow trees */

/* attachShadow(host, open): its new root, null if it has one */
static JSValue n_attach_shadow(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	return wrap(ctx_of(js), soie_attach_shadow(n, argc > 1 &&
		JS_ToBool(js, argv[1])));
}

static JSValue n_shadow_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	return JS_NewBool(js, soie_shadow_open(n));
}

/* shadowClaim(root): true once for a declarative root */
static JSValue n_shadow_claim(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	return JS_NewBool(js, soie_shadow_claim(n));
}

/* defined(el): its custom element class came, :defined */
static JSValue n_defined(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	soie_element_set_defined(n);
	return JS_UNDEFINED;
}

/* states(el, "a b"): its custom states, for :state() */
static JSValue n_states(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	STR(1, names);

	(void)this;
	soie_element_set_states(n, names);
	JS_FreeCString(js, names);
	return JS_UNDEFINED;
}

/* popoverOpen(el) / setPopoverOpen(el, open): :popover-open state */
static JSValue n_popover_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);

	(void)this;
	return JS_NewBool(js, soie_element_popover_open(n));
}

static JSValue n_set_popover_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	int open = argc > 1 ? JS_ToBool(js, argv[1]) : 0;

	(void)this;
	soie_element_set_popover_open(n, open > 0 ? 1 : 0);
	return JS_UNDEFINED;
}

/* shadowCss(root, text): its adopted style sheets */
static JSValue n_shadow_css(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, n);
	STR(1, css);

	(void)this;
	soie_shadow_css(n, css);
	JS_FreeCString(js, css);
	return JS_UNDEFINED;
}

static void shadows_in(struct sctx *c, soie_node *top, JSValue a,
	uint32_t *i)
{
	soie_node *k;

	for (k = top; k; k = next_deep(k, top))
		if (k != top && soie_shadow_host(k))
			JS_SetPropertyUint32(c->js, a, (*i)++, wrap(c, k));
}

/* shadows(n): the shadow roots of n and below, theirs too, in tree
 * order: where else custom elements may be */
static JSValue n_shadows(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	uint32_t i = 0;
	JSValue a;
	NODE(0, n);

	(void)this;
	a = JS_NewArray(js);
	shadows_in(ctx_of(js), n, a, &i);
	return a;
}

/* getElementById(): the first element below root in tree order with
 * this id, without a selector to parse */
static JSValue n_by_id(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node *k;
	const char *a;
	NODE(0, root);
	STR(1, id);

	(void)this;
	for (k = *id ? soie_node_first_child(root) : NULL; k; ) {
		if (soie_node_get_type(k) == SOIE_ELEMENT &&
		    (a = soie_element_get_attr(k, "id")) && !strcmp(a, id))
			break;
		if (soie_node_first_child(k)) {
			k = soie_node_first_child(k);
			continue;
		}
		while (k != root && !soie_node_next_sibling(k))
			k = soie_node_parent(k);
		k = k == root ? NULL : soie_node_next_sibling(k);
	}
	JS_FreeCString(js, id);
	return k ? wrap(ctx_of(js), k) : JS_NULL;
}

/* Natives: layout */

static JSValue n_rect(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	float r[4];
	JSValue a;
	int i;
	NODE(0, n);

	(void)this;
	soie_document_update(ctx_of(js)->doc);
	if (soie_element_rect(n, &r[0], &r[1], &r[2], &r[3]))
		return JS_NULL;
	a = JS_NewArray(js);
	for (i = 0; i < 4; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i,
			JS_NewFloat64(js, r[i]));
	return a;
}

/* api.scrollInfo(el): [scrollLeft, scrollTop, scrollWidth,
 * scrollHeight, clientWidth, clientHeight] of an element whose
 * overflow scrolls, else null */
static JSValue n_scroll_info(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	float v[6];
	JSValue a;
	int i;
	NODE(0, n);

	(void)this;
	soie_document_update(ctx_of(js)->doc);
	if (soie_element_scroll_info(n, v))
		return JS_NULL;
	a = JS_NewArray(js);
	for (i = 0; i < 6; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i,
			JS_NewFloat64(js, v[i]));
	return a;
}

/* api.scrollElement(el, x, y): false when el does not scroll */
static JSValue n_scroll_element(JSContext *js, JSValueConst this,
	int argc, JSValueConst *argv)
{
	double x = 0, y = 0;
	NODE(0, n);

	(void)this;
	if (argc > 2) {
		JS_ToFloat64(js, &x, argv[1]);
		JS_ToFloat64(js, &y, argv[2]);
	}
	soie_document_update(ctx_of(js)->doc);
	return JS_NewBool(js, !soie_element_scroll(n, (float)x, (float)y));
}

static JSValue n_style(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const char *pseudo = NULL;
	JSValue r;
	char *v;
	NODE(0, n);
	STR(1, prop);

	(void)this;
	if (argc > 2 && JS_IsString(argv[2]))
		pseudo = JS_ToCString(js, argv[2]);
	soie_document_update(ctx_of(js)->doc);
	v = soie_computed_value(n, pseudo, prop);
	r = v ? JS_NewString(js, v) : JS_NewString(js, "");
	free(v);
	JS_FreeCString(js, prop);
	if (pseudo)
		JS_FreeCString(js, pseudo);
	return r;
}

static JSValue n_page_height(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);

	(void)this;
	(void)argc;
	(void)argv;
	soie_document_update(c->doc);
	return JS_NewFloat64(js, soie_layout_height(c->doc));
}

static JSValue n_viewport(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	int w = 1024, h = 768;
	float sx = 0, sy = 0;
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	if (c->host->viewport)
		c->host->viewport(c->host->data, &w, &h, &sx, &sy);
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewInt32(js, w));
	JS_SetPropertyUint32(js, a, 1, JS_NewInt32(js, h));
	JS_SetPropertyUint32(js, a, 2, JS_NewFloat64(js, sx));
	JS_SetPropertyUint32(js, a, 3, JS_NewFloat64(js, sy));
	return a;
}

/* focus(el or null): el takes the focus, its caret at the end of its
 * value; the host follows (soie_get_focus()) */
static JSValue n_focus(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *el = argc > 0 ? unwrap(argv[0]) : NULL;
	const char *v;

	(void)this;
	if (el && soie_node_document(el) != c->doc)
		return JS_UNDEFINED;
	v = el && soie_node_get_type(el) == SOIE_ELEMENT ?
		soie_element_get_attr(el, "value") : NULL;
	/* -1: the end of a textarea's text */
	soie_set_focus(c->doc, el, v ? (int)strlen(v) : -1);
	return JS_UNDEFINED;
}

/* fieldSel(el): [anchor, caret] of focused field el, byte offsets in
 * its value (-1: its end); null when el is not focused */
static JSValue n_field_sel(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *el = argc > 0 ? unwrap(argv[0]) : NULL;
	int caret;
	JSValue a;

	(void)this;
	if (!el || soie_get_focus(c->doc, &caret) != el)
		return JS_NULL;
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0,
		JS_NewInt32(js, soie_get_focus_anchor(c->doc)));
	JS_SetPropertyUint32(js, a, 1, JS_NewInt32(js, caret));
	return a;
}

/* setFieldSel(el, anchor, caret): the selection of focused field el;
 * false when el is not focused */
static JSValue n_set_field_sel(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *el = argc > 0 ? unwrap(argv[0]) : NULL;
	int32_t a = 0, k = 0;

	(void)this;
	if (!el || argc < 3 || soie_get_focus(c->doc, NULL) != el ||
	    JS_ToInt32(js, &a, argv[1]) || JS_ToInt32(js, &k, argv[2]))
		return JS_FALSE;
	soie_set_focus_range(c->doc, el, a, k);
	return JS_TRUE;
}

/* document.all(i): the i-th element of the page, in tree order */
static JSValue n_all_call(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node **v;
	size_t n;
	int32_t i = 0;
	JSValue r = JS_NULL;

	(void)this;
	if (argc > 0 && JS_ToInt32(js, &i, argv[0]))
		return JS_EXCEPTION;
	v = soie_query(c->doc, "*", 0, &n);
	if (v && i >= 0 && (size_t)i < n)
		r = wrap(c, v[i]);
	free(v);
	return r;
}

/* htmlAll(): what document.all is, an object that reads as undefined
 * (HTML's [[IsHTMLDDA]]): typeof says "undefined", if () says false,
 * yet document.all === undefined does not hold */
static JSValue n_html_all(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue f = JS_NewCFunction(js, n_all_call, "all", 1);

	(void)this;
	(void)argc;
	(void)argv;
	if (!JS_IsException(f))
		JS_SetIsHTMLDDA(js, f);
	return f;
}

/* gen(): bumped by every change of the page */
extern unsigned long soie_layout_scrolls(const soie_node *doc);
static JSValue n_gen(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node *doc = ctx_of(js)->doc;
	(void)this;
	(void)argc;
	(void)argv;
	return JS_NewFloat64(js, (double)(soie_document_generation(doc) +
		(doc ? soie_layout_scrolls(doc) : 0)));
}

/* drain(): the microtask checkpoint, after each callback of the
 * rendering step */
static JSValue n_drain(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	JSContext *job;
	int r;

	(void)this;
	(void)argc;
	(void)argv;
	while ((r = JS_ExecutePendingJob(c->rt, &job)) != 0)
		if (r < 0)
			report(c);
	return JS_UNDEFINED;
}

/* hit(x, y): the element at viewport point x, y, laid out first */
static JSValue n_hit(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	int w, h;
	float sx = 0, sy = 0;
	double x = 0, y = 0;
	soie_node *n;

	(void)this;
	if (argc < 2 || JS_ToFloat64(js, &x, argv[0]) ||
	    JS_ToFloat64(js, &y, argv[1]))
		return JS_EXCEPTION;
	if (c->host->viewport)
		c->host->viewport(c->host->data, &w, &h, &sx, &sy);
	soie_document_update(c->doc);
	n = soie_hit_test(c->doc, (float)x + sx, (float)y + sy);
	if (n && soie_node_get_type(n) != SOIE_ELEMENT)
		n = soie_node_parent(n);
	return wrap(c, n);
}

static JSValue n_scroll(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	double x = 0, y = 0;

	(void)this;
	if (argc > 1) {
		JS_ToFloat64(js, &x, argv[0]);
		JS_ToFloat64(js, &y, argv[1]);
	}
	if (c->host->scroll)
		c->host->scroll(c->host->data, (float)x, (float)y);
	return JS_UNDEFINED;
}

static JSValue n_media(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int m;
	STR(0, q);

	(void)this;
	m = soie_media_matches(ctx_of(js)->doc, q);
	JS_FreeCString(js, q);
	return JS_NewBool(js, m);
}

static JSValue n_css_supports(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int ok;
	STR(0, q);

	(void)this;
	ok = soie_css_supports(q);
	JS_FreeCString(js, q);
	return JS_NewBool(js, ok);
}

/* Natives: the host */

static JSValue n_resolve(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue r;
	char *u;
	STR(0, base);
	STR(1, ref);

	(void)this;
	u = soie_url_resolve(base, ref);
	r = str_or_null(js, u);
	free(u);
	JS_FreeCString(js, base);
	JS_FreeCString(js, ref);
	return r;
}

/* rewritable(doc, url): may pushState() give the page that URL? */
static JSValue n_rewritable(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int r;
	STR(0, doc);
	STR(1, url);

	(void)this;
	r = soie_url_rewritable(doc, url);
	JS_FreeCString(js, doc);
	JS_FreeCString(js, url);
	return JS_NewBool(js, r);
}

/* request(method, url, headers, body, mode) -> {status, url, headers,
 * body}, an opaque one or null: see cors_fetch() */
/* A response for the scripts: status, url, headers, body */
static void free_bytes(JSRuntime *rt, void *opaque, void *ptr)
{
	(void)rt;
	(void)opaque;
	free(ptr);
}

static char *dup_or_null(const char *s, size_t n)
{
	char *d;

	if (!s)
		return NULL;
	d = malloc(n + 1);
	if (!d)
		abort();
	memcpy(d, s, n);
	d[n] = 0;
	return d;
}

static JSValue response_object(JSContext *js, soie_response *res,
	const char *url)
{
	JSValue o = JS_NewObject(js);

	JS_SetPropertyStr(js, o, "status", JS_NewInt32(js, res->status));
	JS_SetPropertyStr(js, o, "url", JS_NewString(js, res->url ? res->url :
		url));
	JS_SetPropertyStr(js, o, "headers", JS_NewString(js, res->headers ?
		res->headers : ""));
	JS_SetPropertyStr(js, o, "body", res->body ? JS_NewArrayBuffer(js,
		(uint8_t *)res->body, res->len, free_bytes, NULL, 0) :
		JS_NewArrayBufferCopy(js, (const uint8_t *)"", 0));
	res->body = NULL;	/* the ArrayBuffer's now */
	res->len = 0;
	return o;
}

/* Bytes of an ArrayBuffer or a view of one (NULL otherwise, no
 * exception): valid while v lives. */
static const uint8_t *bytes_of(JSContext *js, JSValueConst v, size_t *len)
{
	static JSClassID ab_class;
	size_t off, n, bpe;
	JSValue b;
	uint8_t *p;

	*len = 0;
	if (!JS_IsObject(v))
		return NULL;
	if (!ab_class) {
		/* QuickJS keeps its class ids to itself: ask an empty one */
		b = JS_NewArrayBufferCopy(js, NULL, 0);
		ab_class = JS_GetClassID(b);
		JS_FreeValue(js, b);
	}
	/* the wrong guess throws, with a backtrace: thousands a minute
	 * for a video's segments, all typed arrays */
	if (JS_GetClassID(v) == ab_class) {
		if (!(p = JS_GetArrayBuffer(js, &n, v)))
			JS_FreeValue(js, JS_GetException(js));	/* detached */
		*len = p ? n : 0;
		return p;
	}
	b = JS_GetTypedArrayBuffer(js, v, &off, &n, &bpe);
	if (JS_IsException(b)) {
		JS_FreeValue(js, JS_GetException(js));
		return NULL;
	}
	p = JS_GetArrayBuffer(js, &bpe, b);
	JS_FreeValue(js, b);	/* v keeps it */
	if (!p)
		return NULL;
	*len = n;
	return p + off;
}

/* A request body: a string (sent as UTF-8) or bytes; malloc'ed, NULL
 * when there is none. */
static char *body_arg(JSContext *js, JSValueConst v, size_t *len)
{
	const uint8_t *b;
	const char *s;
	char *d = NULL;

	*len = 0;
	if (JS_IsString(v)) {
		if ((s = JS_ToCStringLen(js, len, v))) {
			d = dup_or_null(s, *len);
			JS_FreeCString(js, s);
		}
	} else if ((b = bytes_of(js, v, len))) {
		d = dup_or_null((const char *)b, *len);
	}
	return d;
}

/*
 * Requests from scripts, as browsers make them: an Origin header off
 * the page's origin, a CORS preflight for what a form could not send,
 * and an answer from another origin readable only when it allows it.
 * Decided here, from the origin C knows (the page's address, a
 * worker's own), never from a value of the page's realm: a page may
 * rewrite every object dom.js reaches (URL.prototype.origin,
 * Headers.prototype.get...).
 */
#define R_OMIT 1		/* credentials 'omit' */
#define R_INCLUDE 2		/* 'include'; neither: 'same-origin' */
#define R_NO_CORS 4		/* mode 'no-cors': an opaque answer */
#define R_OPAQUE 1		/* cors_fetch(): an answer scripts may not read */

/* A growing string */
struct sbuf {
	char *s;
	size_t len, cap;
};

static void sb_add(struct sbuf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		if (!(b->s = realloc(b->s, b->cap)))
			abort();
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = 0;
}

static void sb_adds(struct sbuf *b, const char *s)
{
	sb_add(b, s, strlen(s));
}

/* A URL's origin as browsers serialize it, "null" when opaque. A blob:
 * URL has the origin it holds, file: one origin for all. */
static void url_origin(const char *url, char *out, size_t size)
{
	static const char *const special[] = { "http", "80", "https", "443",
		"ws", "80", "wss", "443", "ftp", "21", "file", "", NULL };
	const char *h, *e, *p, *port;
	size_t n, i, k;
	int s;

	snprintf(out, size, "null");
	if (!strncasecmp(url, "blob:", 5))
		url += 5;
	n = strcspn(url, ":/?#");
	if (url[n] != ':' || strncmp(url + n, "://", 3))
		return;
	for (s = 0; special[s] && (strlen(special[s]) != n ||
	     strncasecmp(url, special[s], n)); s += 2)
		;
	if (!special[s])
		return;
	h = url + n + 3;
	e = h + strcspn(h, "/?#\\");
	for (p = h; p < e; p++)
		if (*p == '@')
			h = p + 1;	/* no user and password */
	/* the port: after the last ':' not inside [an IPv6 address] */
	for (p = e; p > h && p[-1] != ':' && p[-1] != ']'; p--)
		;
	port = p > h && p[-1] == ':' ? p : NULL;
	k = (size_t)((port ? port - 1 : e) - h);
	if (n + 3 + (size_t)(e - h) + 1 > size)
		return;		/* too long to be told apart: opaque */
	for (i = 0; i < n; i++)
		out[i] = (char)tolower((unsigned char)url[i]);
	memcpy(out + n, "://", 3);
	for (i = 0; i < k; i++)
		out[n + 3 + i] = (char)tolower((unsigned char)h[i]);
	out[n + 3 + k] = 0;
	/* the scheme's own port is not said */
	if (port && e > port && ((size_t)(e - port) != strlen(special[s + 1])
	    || strncmp(port, special[s + 1], (size_t)(e - port))))
		snprintf(out + n + 3 + k, size - n - 3 - k, ":%.*s",
			(int)(e - port), port);
}

/* Is url of origin o? An opaque one has no other URL. */
static int origin_same(const char *o, const char *url)
{
	char u[300];

	url_origin(url, u, sizeof(u));
	return strcmp(o, "null") && !strcmp(o, u);
}

static int is_token(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (!isalnum((unsigned char)s[i]) &&
		    !strchr("!#$%&'*+.^_`|~-", s[i]))
			return 0;
	return n > 0;
}

static int name_is(const char *s, size_t n, const char *name)
{
	return strlen(name) == n && !strncasecmp(s, name, n);
}

/* Headers a script may not set: the engine's, or what would lie about
 * where the request comes from */
static int forbidden_header(const char *s, size_t n)
{
	static const char *const names[] = { "accept-charset",
		"accept-encoding", "access-control-request-headers",
		"access-control-request-method", "connection",
		"content-length", "cookie", "cookie2", "date", "dnt", "expect",
		"host", "keep-alive", "origin", "referer", "set-cookie", "te",
		"trailer", "transfer-encoding", "upgrade", "via", NULL };
	int i;

	for (i = 0; names[i]; i++)
		if (name_is(s, n, names[i]))
			return 1;
	return (n >= 6 && !strncasecmp(s, "proxy-", 6)) ||
		(n >= 4 && !strncasecmp(s, "sec-", 4));
}

/* What a form could send too: no preflight for it */
static int safelisted(const char *s, size_t n, const char *v, size_t vn)
{
	size_t t;

	if (vn > 128)
		return 0;
	if (name_is(s, n, "accept") || name_is(s, n, "accept-language") ||
	    name_is(s, n, "content-language"))
		return 1;
	if (!name_is(s, n, "content-type"))
		return 0;
	for (t = 0; t < vn && v[t] != ';' && v[t] != ' ' && v[t] != '\t'; t++)
		;
	return name_is(v, t, "application/x-www-form-urlencoded") ||
		name_is(v, t, "multipart/form-data") ||
		name_is(v, t, "text/plain");
}

/*
 * The script's "Name: value" lines that may go: forbidden names,
 * names that are not tokens and values with control bytes dropped,
 * and with only the safelisted kept only. The names that are not
 * safelisted go to unsafe, lower case, for the preflight.
 */
static void script_headers(const char *h, int only_safe, struct sbuf *out,
	struct sbuf *unsafe)
{
	const char *e, *colon, *v, *ve, *p;
	size_t n;
	int safe;

	for (; h && *h; h = *e ? e + 1 : e) {
		e = strchr(h, '\n');
		if (!e)
			e = h + strlen(h);
		colon = memchr(h, ':', (size_t)(e - h));
		if (!colon || !is_token(h, (size_t)(colon - h)))
			continue;
		n = (size_t)(colon - h);
		for (v = colon + 1; v < e && (*v == ' ' || *v == '\t'); v++)
			;
		for (ve = e; ve > v && (ve[-1] == '\r' || ve[-1] == ' ' ||
		     ve[-1] == '\t'); ve--)
			;
		for (p = v; p < ve; p++)
			if (((unsigned char)*p < 0x20 && *p != '\t') ||
			    *p == 0x7f)
				break;
		if (p < ve || forbidden_header(h, n))
			continue;
		safe = safelisted(h, n, v, (size_t)(ve - v));
		if (!safe && only_safe)
			continue;
		if (!safe) {
			if (unsafe->len)
				sb_add(unsafe, ",", 1);
			for (p = h; p < colon; p++) {
				char c = (char)tolower((unsigned char)*p);

				sb_add(unsafe, &c, 1);
			}
		}
		sb_add(out, h, n);
		sb_add(out, ": ", 2);
		sb_add(out, v, (size_t)(ve - v));
		sb_add(out, "\r\n", 2);
	}
}

/* Is item in a comma separated list ("*" too when star)? */
static int list_has(const char *list, const char *item, size_t n, int star)
{
	const char *p, *s, *e, *next;

	for (p = list; p && *p; p = *next ? next + 1 : next) {
		next = p + strcspn(p, ",");
		for (s = p; s < next && (*s == ' ' || *s == '\t'); s++)
			;
		for (e = next; e > s && (e[-1] == ' ' || e[-1] == '\t'); e--)
			;
		if (name_is(s, (size_t)(e - s), "*") ? star :
		    (size_t)(e - s) == n && !strncasecmp(s, item, n))
			return 1;
	}
	return 0;
}

/* Does the other origin let the script read its answer? */
static int cors_ok(const soie_response *res, const char *origin, int cred)
{
	char *o = soie_response_header(res, "access-control-allow-origin");
	char *c = soie_response_header(res,
		"access-control-allow-credentials");
	int ok = o && (cred ? !strcmp(o, origin) && c && !strcmp(c, "true") :
		!strcmp(o, "*") || !strcmp(o, origin));

	free(o);
	free(c);
	return ok;
}

/* Does a successful preflight allow method m and the unsafe headers? */
static int preflight_ok(const soie_response *p, const char *m,
	const char *unsafe, int cred)
{
	char *am = soie_response_header(p, "access-control-allow-methods");
	char *ah = soie_response_header(p, "access-control-allow-headers");
	const char *s, *e;
	int ok = !strcmp(m, "GET") || !strcmp(m, "HEAD") ||
		!strcmp(m, "POST") || list_has(am, m, strlen(m), !cred);

	for (s = unsafe; ok && s && *s; s = *e ? e + 1 : e) {
		e = s + strcspn(s, ",");
		/* "*" never stands for Authorization */
		ok = list_has(ah, s, (size_t)(e - s), !cred &&
			!name_is(s, (size_t)(e - s), "authorization"));
	}
	free(am);
	free(ah);
	return ok;
}

/* The response headers a script sees: never Set-Cookie (HttpOnly
 * cookies are there); from another origin, the safelisted ones and
 * what it exposes */
static void response_headers(soie_response *res, int cross, int cred)
{
	static const char *const safe[] = { "cache-control",
		"content-language", "content-length", "content-type",
		"expires", "last-modified", "pragma", NULL };
	struct sbuf b = { NULL, 0, 0 };
	char *expose = cross ? soie_response_header(res,
		"access-control-expose-headers") : NULL;
	const char *h, *e, *colon;
	size_t n;
	int i, keep;

	sb_add(&b, "", 0);
	for (h = res->headers; h && *h; h = *e ? e + 1 : e) {
		e = strchr(h, '\n');
		e = e ? e : h + strlen(h);
		if (!(colon = memchr(h, ':', (size_t)(e - h))))
			continue;
		n = (size_t)(colon - h);
		keep = !name_is(h, n, "set-cookie") &&
			!name_is(h, n, "set-cookie2");
		if (keep && cross) {
			for (keep = 0, i = 0; safe[i]; i++)
				keep |= name_is(h, n, safe[i]);
			keep |= list_has(expose, h, n, !cred);
		}
		if (keep)
			sb_add(&b, h, (size_t)(*e ? e + 1 - h : e - h));
	}
	free(expose);
	free(res->headers);
	res->headers = b.s;
}

/*
 * A script's request, the rules applied: 0 an answer the script may
 * read, R_OPAQUE one it may not (no-cors: C may still run it, as
 * importScripts() does), -1 a network error (res empty). rq->flags
 * are the page's; mode is R_*. Any thread: it uses its arguments only.
 */
static int cors_fetch(soie_request_fn fn, void *data, const soie_request *rq,
	const char *origin, int mode, soie_response *res)
{
	struct sbuf h = { NULL, 0, 0 }, unsafe = { NULL, 0, 0 };
	struct sbuf pre = { NULL, 0, 0 };
	soie_request q = *rq, o;
	soie_response p;
	const char *m = rq->method ? rq->method : rq->body ? "POST" : "GET";
	int same, cred, simple, ok, r = -1;

	memset(res, 0, sizeof(*res));
	if (!fn)
		return -1;
	/* a data: URL holds its bytes: nothing to ask anyone */
	if (!strncasecmp(rq->url, "data:", 5)) {
		q.headers = NULL;
		q.flags |= SOIE_REQ_NO_COOKIES;
		if ((r = fn(data, &q, res)))
			return -1;
		response_headers(res, 0, 0);
		return 0;
	}
	if (!is_token(m, strlen(m)) || !strcasecmp(m, "CONNECT") ||
	    !strcasecmp(m, "TRACE") || !strcasecmp(m, "TRACK"))
		return -1;
	same = origin_same(origin, rq->url);
	simple = !strcmp(m, "GET") || !strcmp(m, "HEAD") || !strcmp(m, "POST");
	if (!same && (mode & R_NO_CORS) && !simple)
		return -1;
	sb_add(&h, "", 0);
	script_headers(rq->headers, !same && (mode & R_NO_CORS), &h, &unsafe);
	cred = (mode & R_INCLUDE) || (!(mode & R_OMIT) && same);
	if (!same || (strcmp(m, "GET") && strcmp(m, "HEAD"))) {
		sb_adds(&h, "origin: ");
		sb_adds(&h, origin);
		sb_adds(&h, "\r\n");
	}
	q.method = m;
	q.headers = h.s;
	q.flags = (rq->flags & ~(SOIE_REQ_NO_COOKIES | SOIE_REQ_CORS)) |
		(cred ? 0 : SOIE_REQ_NO_COOKIES) |
		(!(mode & R_NO_CORS) ? SOIE_REQ_CORS : 0);
	if (!same && !(mode & R_NO_CORS) && (!simple || unsafe.len)) {
		sb_adds(&pre, "origin: ");
		sb_adds(&pre, origin);
		sb_adds(&pre, "\r\naccess-control-request-method: ");
		sb_adds(&pre, m);
		sb_adds(&pre, "\r\n");
		if (unsafe.len) {
			sb_adds(&pre, "access-control-request-headers: ");
			sb_adds(&pre, unsafe.s);
			sb_adds(&pre, "\r\n");
		}
		memset(&o, 0, sizeof(o));
		o.url = rq->url;
		o.method = "OPTIONS";
		o.headers = pre.s;
		o.first_party = rq->first_party;
		o.flags = q.flags | SOIE_REQ_NO_COOKIES;
		if (fn(data, &o, &p))
			goto out;
		/* a preflight is not redirected */
		ok = p.status >= 200 && p.status <= 299 && (!p.url ||
			!strcmp(p.url, rq->url)) && cors_ok(&p, origin, cred) &&
			preflight_ok(&p, m, unsafe.s, cred);
		soie_response_free(&p);
		if (!ok)
			goto out;
	}
	if (fn(data, &q, res)) {
		memset(res, 0, sizeof(*res));
		goto out;
	}
	/* a redirection to another origin needs its consent too, and
	 * same-origin credentials no longer count there: only 'include'
	 * asks the other origin to allow them (Fetch, CORS check) */
	if (same && origin_same(origin, res->url ? res->url : rq->url)) {
		response_headers(res, 0, cred);
		r = 0;
	} else if (mode & R_NO_CORS) {
		r = R_OPAQUE;
	} else if (cors_ok(res, origin, cred = (mode & R_INCLUDE) != 0)) {
		response_headers(res, 1, cred);
		r = 0;
	} else {
		soie_response_free(res);
		memset(res, 0, sizeof(*res));
	}
out:
	free(h.s);
	free(unsafe.s);
	free(pre.s);
	return r;
}

/* What a script gets of an answer it may not read */
static JSValue opaque_object(JSContext *js)
{
	JSValue o = JS_NewObject(js);

	JS_SetPropertyStr(js, o, "status", JS_NewInt32(js, 0));
	JS_SetPropertyStr(js, o, "url", JS_NewString(js, ""));
	JS_SetPropertyStr(js, o, "headers", JS_NewString(js, ""));
	JS_SetPropertyStr(js, o, "body", JS_NewArrayBufferCopy(js,
		(const uint8_t *)"", 0));
	JS_SetPropertyStr(js, o, "opaque", JS_TRUE);
	return o;
}

/*
 * Requests in the background: a few threads, shared by every page, run
 * the host's (blocking) request function; tick() hands the answers to
 * the scripts. A context that stops abandons its requests: their
 * threads free them when the network answers.
 */
struct job {
	struct sctx *c;		/* NULL: abandoned */
	int id;
	soie_request_fn fn;
	void *data;
	char *method, *url, *headers, *body, *first_party;
	char *origin;		/* the context's, for cors_fetch() */
	size_t blen;
	int flags, mode, r;	/* r: cors_fetch()'s */
	int image;		/* an image for a canvas: see deliver() */
	soie_response res;
	struct job *next;	/* in the queue or a context's answers */
	struct job *anext, *aprev;	/* every job */
};

#define WORKERS 12
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jobs_wake = PTHREAD_COND_INITIALIZER;
static struct job *queue, *queue_last, *all_jobs;
static int workers, idle;

/* Out of every list, freed; jobs_lock held */
static void job_free(struct job *j)
{
	if (j->aprev)
		j->aprev->anext = j->anext;
	else
		all_jobs = j->anext;
	if (j->anext)
		j->anext->aprev = j->aprev;
	if (j->r >= 0)
		soie_response_free(&j->res);
	free(j->method);
	free(j->url);
	free(j->headers);
	free(j->body);
	free(j->first_party);
	free(j->origin);
	free(j);
}

static void *worker(void *arg)
{
	struct job *j, **p;
	soie_request rq;

	(void)arg;
	pthread_mutex_lock(&jobs_lock);
	for (;;) {
		while (!queue) {
			idle++;
			pthread_cond_wait(&jobs_wake, &jobs_lock);
			idle--;
		}
		j = queue;
		queue = j->next;
		if (!queue)
			queue_last = NULL;
		j->next = NULL;
		if (!j->c) {
			job_free(j);
			continue;
		}
		pthread_mutex_unlock(&jobs_lock);
		memset(&rq, 0, sizeof(rq));
		rq.method = j->method;
		rq.url = j->url;
		rq.headers = j->headers;
		rq.body = j->body;
		rq.body_len = j->blen;
		rq.first_party = j->first_party;
		rq.flags = j->flags;
		j->r = cors_fetch(j->fn, j->data, &rq, j->origin, j->mode,
			&j->res);
		pthread_mutex_lock(&jobs_lock);
		if (!j->c) {
			job_free(j);
			continue;
		}
		for (p = &j->c->done; *p; p = &(*p)->next)
			;
		*p = j;
		/* a worker waits for its answers */
		if (j->c->self)
			pthread_cond_signal(&j->c->self->wake);
	}
	return NULL;
}

/* j in every job and in the queue, a thread to run it; jobs_lock
 * held */
static void job_queue(struct job *j)
{
	pthread_t t;
	pthread_attr_t a;

	j->anext = all_jobs;
	if (all_jobs)
		all_jobs->aprev = j;
	all_jobs = j;
	if (queue_last)
		queue_last->next = j;
	else
		queue = j;
	queue_last = j;
	if (!idle && workers < WORKERS) {
		pthread_attr_init(&a);
		pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
		if (!pthread_create(&t, &a, worker, NULL))
			workers++;
		pthread_attr_destroy(&a);
	}
	pthread_cond_signal(&jobs_wake);
}

/* requestAsync(method, url, headers, body, mode, image): an id, answered
 * by api.received(id, response, null or opaque) from tick(); for an
 * image true or null, its bytes kept here for c2dImage(el, id) */
static JSValue n_request_async(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct job *j = calloc(1, sizeof(*j));
	const char *s;
	size_t n;
	int32_t mode = 0;

	(void)this;
	if (!j)
		abort();
	j->c = c;
	j->id = ++c->next_id;
	j->fn = c->host->request;
	j->data = c->host->data;
	j->r = -1;
	j->first_party = dup_or_null(c->url, strlen(c->url));
	j->origin = dup_or_null(c->origin, strlen(c->origin));
	if (argc < 2 || !(s = JS_ToCStringLen(js, &n, argv[0])))
		goto fail;
	j->method = dup_or_null(s, n);
	JS_FreeCString(js, s);
	if (!(s = JS_ToCStringLen(js, &n, argv[1])))
		goto fail;
	j->url = dup_or_null(s, n);
	JS_FreeCString(js, s);
	if (argc > 2 && JS_IsString(argv[2]) &&
	    (s = JS_ToCStringLen(js, &n, argv[2]))) {
		j->headers = dup_or_null(s, n);
		JS_FreeCString(js, s);
	}
	if (argc > 3)
		j->body = body_arg(js, argv[3], &j->blen);
	if (argc > 4)
		JS_ToInt32(js, &mode, argv[4]);
	j->image = argc > 5 && JS_ToBool(js, argv[5]) > 0;
	/* the script says how (R_*), C what the page's requests carry */
	j->mode = mode;
	j->flags = c->host->flags & SOIE_REQ_PAGE;
	/* JS fetch() already ran _swInterceptFetch before api.requestAsync;
	 * ServiceWorker's own fetches must also bypass SW to avoid recursion.
	 * Keep SW interception enabled for Image() loads (j->image). */
	if (!j->image || (c->self && c->self->is_sw))
		j->flags |= SOIE_REQ_NO_SW;
	pthread_mutex_lock(&jobs_lock);
	job_queue(j);
	c->inflight++;
	pthread_mutex_unlock(&jobs_lock);
	return JS_NewInt32(js, j->id);
fail:
	pthread_mutex_lock(&jobs_lock);
	j->anext = all_jobs;
	if (all_jobs)
		all_jobs->aprev = j;
	all_jobs = j;
	job_free(j);
	pthread_mutex_unlock(&jobs_lock);
	return JS_EXCEPTION;
}

/* An image's answer: its bytes stay in C, whether the page may read
 * them (clean) or not: a canvas draws both, and is tainted by the
 * second kind */
static JSValue image_answer(struct sctx *c, struct job *j)
{
	struct imgres *r;

	if (j->r < 0 || j->res.status < 200 || j->res.status > 299 ||
	    !j->res.body || !(r = calloc(1, sizeof(*r))))
		return JS_NULL;
	r->id = j->id;
	r->clean = j->r != R_OPAQUE;
	r->data = j->res.body;
	r->len = j->res.len;
	j->res.body = NULL;
	j->res.len = 0;
	r->next = c->images;
	c->images = r;
	return JS_TRUE;
}

/* The answers that came: to the scripts (time-sliced so UI stays responsive).
 * Returns 1 if more completed jobs remain queued for the next tick. */
static int deliver(struct sctx *c)
{
	struct job *j, *next, *tail;
	JSValue args[2], v;
	double budget = now_ms() + 40.0;

	pthread_mutex_lock(&jobs_lock);
	j = c->done;
	c->done = NULL;
	pthread_mutex_unlock(&jobs_lock);
	for (; j; j = next) {
		next = j->next;
		c->inflight--;
		args[0] = JS_NewInt32(c->js, j->id);
		args[1] = j->image ? image_answer(c, j) : j->r < 0 ? JS_NULL :
			j->r == R_OPAQUE ? opaque_object(c->js) :
			response_object(c->js, &j->res, j->url);
		v = JS_Call(c->js, c->received, JS_UNDEFINED, 2, args);
		JS_FreeValue(c->js, args[1]);
		settle(c, v);
		pthread_mutex_lock(&jobs_lock);
		job_free(j);
		pthread_mutex_unlock(&jobs_lock);
		if (next && now_ms() >= budget) {
			/* Prepend remaining jobs back in order for next tick */
			for (tail = next; tail->next; tail = tail->next)
				;
			pthread_mutex_lock(&jobs_lock);
			tail->next = c->done;
			c->done = next;
			pthread_mutex_unlock(&jobs_lock);
			return 1;
		}
	}
	return 0;
}

static void wk_wait(struct wk *w, int ms);

/*
 * A script's request waited for (cors_fetch(), mode R_*): the host's,
 * called here; a worker's through the job threads, so that it stops at
 * once when its page goes.
 */
static int request_blocking(struct sctx *c, const soie_request *rq,
	int mode, soie_response *res)
{
	struct job *j, **p;
	int r;

	if (!c->self) {
		soie_request q = *rq;
		q.flags |= SOIE_REQ_NO_SW;
		return cors_fetch(c->host->request, c->host->data, &q,
			c->origin, mode, res);
	}
	if (!c->host->request || !(j = calloc(1, sizeof(*j))))
		return -1;
	j->c = c;
	j->fn = c->host->request;
	j->data = c->host->data;
	j->r = -1;
	j->method = dup_or_null(rq->method, rq->method ?
		strlen(rq->method) : 0);
	j->url = dup_or_null(rq->url, strlen(rq->url));
	j->headers = dup_or_null(rq->headers, rq->headers ?
		strlen(rq->headers) : 0);
	j->first_party = dup_or_null(rq->first_party, rq->first_party ?
		strlen(rq->first_party) : 0);
	if (rq->body && (j->body = malloc(rq->body_len + 1))) {
		memcpy(j->body, rq->body, rq->body_len);
		j->blen = rq->body_len;
	}
	j->flags = rq->flags;
	if (c->self && c->self->is_sw)
		j->flags |= SOIE_REQ_NO_SW;
	j->mode = mode;
	j->origin = dup_or_null(c->origin, strlen(c->origin));
	pthread_mutex_lock(&jobs_lock);
	job_queue(j);
	for (;;) {
		for (p = &c->done; *p && *p != j; p = &(*p)->next)
			;
		if (*p) {
			*p = j->next;
			break;
		}
		/* terminated: the job is the context's, stop() frees it */
		if (stopped(c->self)) {
			pthread_mutex_unlock(&jobs_lock);
			return -1;
		}
		wk_wait(c->self, -1);
	}
	r = j->r;
	if (r >= 0) {
		*res = j->res;
		j->r = -1;	/* the response is the caller's now */
	}
	job_free(j);
	pthread_mutex_unlock(&jobs_lock);
	return r;
}

static JSValue n_request(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_request rq;
	soie_response res;
	const char *headers = NULL;
	char *body = NULL;
	size_t blen = 0;
	JSValue o = JS_NULL;
	int32_t mode = 0;
	int r;
	STR(0, method);
	STR(1, url);

	(void)this;
	if (argc > 2 && JS_IsString(argv[2]))
		headers = JS_ToCString(js, argv[2]);
	if (argc > 3)
		body = body_arg(js, argv[3], &blen);
	memset(&rq, 0, sizeof(rq));
	rq.url = url;
	rq.method = method;
	rq.headers = headers;
	rq.body = body;
	rq.body_len = blen;
	rq.first_party = c->url;
	if (argc > 4)
		JS_ToInt32(js, &mode, argv[4]);
	rq.flags = c->host->flags & SOIE_REQ_PAGE;
	{
		/* waiting for the network is not running: the script's
		 * time limit stops while the request is out */
		double saved = c->deadline, left = saved - now_ms();

		c->deadline = 0;
		r = request_blocking(c, &rq, mode, &res);
		if (saved)
			c->deadline = now_ms() + left;
	}
	if (r == R_OPAQUE)
		o = opaque_object(js);
	else if (!r)
		o = response_object(js, &res, url);
	if (r >= 0)
		soie_response_free(&res);
	JS_FreeCString(js, method);
	JS_FreeCString(js, url);
	if (headers)
		JS_FreeCString(js, headers);
	free(body);
	return o;
}

/*
 * importScript(url), a worker's importScripts(): the script runs from
 * here, its text never reaches the scripts (a rewritten eval would
 * have it). Fetched as browsers do, no-cors with credentials: another
 * origin's runs, its errors muted (they quote its text). false when
 * it could not load, or failed muted.
 */
static JSValue n_import_script(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_request rq;
	soie_response res;
	JSValue v;
	char *src;
	int r;
	STR(0, url);

	(void)this;
	memset(&rq, 0, sizeof(rq));
	rq.url = url;
	rq.first_party = c->url;
	rq.flags = c->host->flags & SOIE_REQ_PAGE;
	r = request_blocking(c, &rq, R_INCLUDE | R_NO_CORS, &res);
	if (r < 0 || res.status >= 400) {
		if (r >= 0)
			soie_response_free(&res);
		JS_FreeCString(js, url);
		return JS_FALSE;
	}
	if (!(src = malloc(res.len + 1)))
		abort();
	memcpy(src, res.body, res.len);
	src[res.len] = 0;
	v = JS_Eval(js, src, res.len, url, JS_EVAL_TYPE_GLOBAL);
	free(src);
	soie_response_free(&res);
	JS_FreeCString(js, url);
	if (JS_IsException(v) && r == R_OPAQUE) {
		JS_FreeValue(js, JS_GetException(js));
		return JS_FALSE;
	}
	if (JS_IsException(v))
		return v;
	JS_FreeValue(js, v);
	return JS_TRUE;
}

/*
 * localStorage on disk: one JSON file per origin in $SOIE_STORAGE, else
 * $XDG_DATA_HOME/soie/storage, else ~/.local/share/soie/storage.
 * SOIE_STORAGE set to "" keeps it in memory. A file: page has its
 * folder for origin, so that two local games do not share their saves.
 * Private pages, opaque origins and names too long: memory only.
 */
static char *storage_path(const struct sctx *c)
{
	const char *env = getenv("SOIE_STORAGE"), *base, *u = c->url;
	char key[1024], dir[1024], *path;
	size_t n = 0, i;

	if (c->host->flags & SOIE_REQ_PRIVATE || (env && !*env))
		return NULL;
	if (!strncasecmp(u, "file://", 7)) {
		size_t end = strcspn(u, "?#");

		while (end > 7 && u[end - 1] != '/')
			end--;
		if (end >= sizeof(key))
			return NULL;
		memcpy(key, u, end);
		key[end] = 0;
	} else {
		url_origin(u, key, sizeof(key));
		if (!strcmp(key, "null"))
			return NULL;
	}
	if (env)
		snprintf(dir, sizeof(dir), "%s", env);
	else if ((base = getenv("XDG_DATA_HOME")) && *base)
		snprintf(dir, sizeof(dir), "%s/soie/storage", base);
	else if ((base = getenv("HOME")))
		snprintf(dir, sizeof(dir), "%s/.local/share/soie/storage", base);
	else
		return NULL;
	/* the key as a file name: letters, digits, '.' and '-' kept, the
	 * other bytes as _XX */
	path = malloc(strlen(dir) + 3 * strlen(key) + 8);
	if (!path)
		return NULL;
	n = (size_t)sprintf(path, "%s/", dir);
	for (i = 0; key[i]; i++) {
		unsigned char ch = (unsigned char)key[i];

		if (isalnum(ch) || ch == '.' || ch == '-')
			path[n++] = (char)ch;
		else
			n += (size_t)sprintf(path + n, "_%02X", ch);
	}
	path[n] = 0;
	if (n - strlen(dir) > 250) {
		free(path);
		return NULL;
	}
	return path;
}

/* mkdir -p of the folders above path, owner only */
static void storage_dirs(char *path)
{
	char *p;

	for (p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
		*p = 0;
		mkdir(path, 0700);
		*p = '/';
	}
}

/* api.storage(): the page's saved localStorage, a JSON string, or null;
 * api.storage(json): saves it, false when it cannot be kept */
static JSValue n_storage(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char *path = storage_path(c), *tmp, *buf;
	JSValue r = JS_NULL;
	FILE *f;
	long size;

	(void)this;
	if (!path)
		return argc > 0 ? JS_FALSE : JS_NULL;
	if (argc > 0) {
		size_t len;
		const char *s = JS_ToCStringLen(js, &len, argv[0]);
		int fd, ok = 0;

		if (!s) {
			free(path);
			return JS_EXCEPTION;
		}
		tmp = malloc(strlen(path) + 5);
		if (tmp) {
			storage_dirs(path);
			sprintf(tmp, "%s.new", path);
			fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
			f = fd < 0 ? NULL : fdopen(fd, "w");
			if (!f && fd >= 0)
				close(fd);
			if (f) {
				ok = fwrite(s, 1, len, f) == len;
				if (fclose(f) || !ok || rename(tmp, path)) {
					remove(tmp);
					ok = 0;
				}
			}
			free(tmp);
		}
		JS_FreeCString(js, s);
		free(path);
		return JS_NewBool(js, ok);
	}
	f = fopen(path, "r");
	free(path);
	if (!f)
		return JS_NULL;
	if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 0 &&
	    size <= 16 << 20 && !fseek(f, 0, SEEK_SET) &&
	    (buf = malloc((size_t)size + 1))) {
		if (fread(buf, 1, (size_t)size, f) == (size_t)size)
			r = JS_NewStringLen(js, buf, (size_t)size);
		free(buf);
	}
	fclose(f);
	return r;
}

/* document.cookie: never HttpOnly ones, a private page's jar */
static int cookie_flags(const struct sctx *c)
{
	return SOIE_COOKIE_SCRIPT | (c->host->flags & SOIE_REQ_PRIVATE ?
		SOIE_COOKIE_PRIVATE : 0);
}

static JSValue n_cookie(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	JSValue r;
	char *s;

	(void)this;
	if (argc > 0 && JS_IsString(argv[0])) {
		const char *v = JS_ToCString(js, argv[0]);

		if (!v)
			return JS_EXCEPTION;
		soie_cookies_set(c->url, c->url, v, cookie_flags(c));
		JS_FreeCString(js, v);
		return JS_UNDEFINED;
	}
	s = soie_cookies_get(c->url, c->url, cookie_flags(c));
	r = JS_NewString(js, s ? s : "");
	free(s);
	return r;
}

static JSValue n_navigate(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	int mode = 0;
	STR(0, url);

	(void)this;
	/* false, true or 2: a push, a replace, a new window */
	if (argc > 1 && JS_ToInt32(js, &mode, argv[1]))
		mode = 0;
	if (c->host->navigate)
		c->host->navigate(c->host->data, url, mode);
	JS_FreeCString(js, url);
	return JS_UNDEFINED;
}

/* download(url, name, type, bytes): a link's bytes the page holds
 * (blob:, data:) to save, as the host saves a download */
static JSValue n_download(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const uint8_t *b;
	const char *name, *type;
	size_t n;
	STR(0, url);

	(void)this;
	name = argc > 1 ? JS_ToCString(js, argv[1]) : NULL;
	type = argc > 2 ? JS_ToCString(js, argv[2]) : NULL;
	b = argc > 3 ? bytes_of(js, argv[3], &n) : NULL;
	if (c->host->download)
		c->host->download(c->host->data, url, name ? name : "",
			type ? type : "", b ? b : (const uint8_t *)"",
			b ? n : 0);
	JS_FreeCString(js, url);
	JS_FreeCString(js, name);
	JS_FreeCString(js, type);
	return JS_UNDEFINED;
}

static JSValue n_pick_file(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *el = (argc > 0 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0]))
		? unwrap(argv[0]) : NULL;
	const char *accept = (argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]))
		? JS_ToCString(js, argv[1]) : NULL;
	int multiple = argc > 2 && JS_ToBool(js, argv[2]);
	int ok = 0;

	(void)this;
	if (c->host->pick_file)
		ok = c->host->pick_file(c->host->data, el, accept, multiple);
	JS_FreeCString(js, accept);
	return JS_NewBool(js, ok != 0);
}

static JSValue n_read_file(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *el = (argc > 0 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0]))
		? unwrap(argv[0]) : NULL;
	char name[512] = "", mime[128] = "application/octet-stream";
	void *bytes = NULL;
	size_t len = 0;
	long long mtime_ms = 0;
	JSValue obj, ab, u8, ctor, glob;

	(void)this;
	if (!c->host->read_file ||
	    !c->host->read_file(c->host->data, el, name, sizeof(name),
		mime, sizeof(mime), &bytes, &len, &mtime_ms))
		return JS_NULL;
	obj = JS_NewObject(js);
	JS_SetPropertyStr(js, obj, "name", JS_NewString(js, name));
	JS_SetPropertyStr(js, obj, "type", JS_NewString(js, mime));
	JS_SetPropertyStr(js, obj, "lastModified", JS_NewFloat64(js, (double)mtime_ms));
	ab = JS_NewArrayBufferCopy(js, bytes ? (const uint8_t *)bytes : (const uint8_t *)"", len);
	free(bytes);
	glob = JS_GetGlobalObject(js);
	ctor = JS_GetPropertyStr(js, glob, "Uint8Array");
	JS_FreeValue(js, glob);
	u8 = JS_CallConstructor(js, ctor, 1, &ab);
	JS_FreeValue(js, ctor);
	JS_FreeValue(js, ab);
	JS_SetPropertyStr(js, obj, "bytes", u8);
	return obj;
}

static JSValue n_show_url(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	STR(0, url);

	(void)this;
	if (c->host->url) {
		int32_t mode = 0;
		if (argc > 1) {
			if (JS_IsBool(argv[1])) mode = JS_ToBool(js, argv[1]) ? 1 : 0;
			else JS_ToInt32(js, &mode, argv[1]);
		}
		c->host->url(c->host->data, url, mode);
	}
	JS_FreeCString(js, url);
	return JS_UNDEFINED;
}

static JSValue n_message(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	int32_t kind = 0;
	STR(1, text);

	(void)this;
	JS_ToInt32(js, &kind, argv[0]);
	if (kind == SOIE_MSG_ALERT) {
		double saved = c->deadline;
		c->deadline = 0; /* don't time out while user reads modal alert */
		message(c, kind, text);
		c->deadline = saved ? now_ms() + RUN_MS : 0;
	} else {
		message(c, kind, text);
	}
	JS_FreeCString(js, text);
	return JS_UNDEFINED;
}

static JSValue n_now(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	(void)this;
	(void)argc;
	(void)argv;
	return JS_NewFloat64(js, now_ms());
}

static JSValue n_current(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);

	(void)this;
	(void)argc;
	(void)argv;
	return wrap(c, soie_script_current(c->doc));
}

/* animations(): the elements whose animation just began */
static JSValue n_animations(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	soie_node *v[64];
	JSValue a = JS_NewArray(js);
	int i, n = soie_animations(c->doc, v, 64);

	(void)this;
	(void)argc;
	(void)argv;
	for (i = 0; i < n; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i, wrap(c, v[i]));
	return a;
}

/* ids(): the ids of the document's elements, and the names of its
 * forms, images and frames: what the window has as named properties */
static JSValue n_ids(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_node *doc = ctx_of(js)->doc, *n;
	JSValue a = JS_NewArray(js);
	uint32_t k = 0;

	(void)this;
	(void)argc;
	(void)argv;
	for (n = soie_node_first_child(doc); n; ) {
		if (soie_node_get_type(n) == SOIE_ELEMENT) {
			const char *t = soie_element_name(n), *v;

			if ((v = soie_element_get_attr(n, "id")) && *v)
				JS_SetPropertyUint32(js, a, k++,
					JS_NewString(js, v));
			if ((!strcmp(t, "form") || !strcmp(t, "img") ||
			     !strcmp(t, "iframe") || !strcmp(t, "embed") ||
			     !strcmp(t, "object")) &&
			    (v = soie_element_get_attr(n, "name")) && *v)
				JS_SetPropertyUint32(js, a, k++,
					JS_NewString(js, v));
		}
		if (soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n && n != doc && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = n && n != doc ? soie_node_next_sibling(n) : NULL;
	}
	return a;
}

/* Audio and video elements */
static JSValue n_player(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t op = 0;
	double v = 0;
	NODE(0, el);

	(void)this;
	if (argc > 1)
		JS_ToInt32(js, &op, argv[1]);
	if (argc > 2)
		JS_ToFloat64(js, &v, argv[2]);
	{
		struct sctx *c = ctx_of(js);
		if (c->doc && connected(c, el))
			soie_document_update(c->doc);
	}
	return JS_NewBool(js, soie_media_control(el, op, v) == 0);
}

static JSValue n_player_state(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	soie_media_state st;
	JSValue o;
	NODE(0, el);

	(void)this;
	if (soie_media_get_state(el, &st)) {
		struct sctx *c = ctx_of(js);
		if (!c->doc || !connected(c, el) ||
		    (soie_document_update(c->doc), soie_media_get_state(el, &st)))
			return JS_NULL;
	}
	o = JS_NewObject(js);
	JS_SetPropertyStr(js, o, "duration", JS_NewFloat64(js, st.duration));
	JS_SetPropertyStr(js, o, "time", JS_NewFloat64(js, st.time));
	JS_SetPropertyStr(js, o, "paused", JS_NewBool(js, st.paused));
	JS_SetPropertyStr(js, o, "ended", JS_NewBool(js, st.ended));
	JS_SetPropertyStr(js, o, "width", JS_NewInt32(js, st.width));
	JS_SetPropertyStr(js, o, "height", JS_NewInt32(js, st.height));
	JS_SetPropertyStr(js, o, "error", JS_NewBool(js, st.error));
	JS_SetPropertyStr(js, o, "waiting", JS_NewBool(js, st.waiting));
	JS_SetPropertyStr(js, o, "seeks", JS_NewInt32(js, st.seeks));
	JS_SetPropertyStr(js, o, "decoded", JS_NewInt32(js, st.decoded));
	JS_SetPropertyStr(js, o, "dropped", JS_NewInt32(js, st.dropped));
	return o;
}

static JSValue n_can_play(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int r;
	STR(0, type);

	(void)this;
	r = soie_media_can_play(type);
	JS_FreeCString(js, type);
	return JS_NewBool(js, r);
}

/* Media Source Extensions: the element's player, fed by dom.js */
static JSValue n_mse_supported(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int r;
	STR(0, type);

	(void)this;
	r = soie_media_source_supported(type);
	JS_FreeCString(js, type);
	return JS_NewBool(js, r);
}

/* mediaPresent(): a media extension is there, loaded or not yet */
static JSValue n_media_present(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	(void)this;
	(void)argc;
	(void)argv;
	return JS_NewBool(js, soie_ext_present(SOIE_EXT_MEDIA));
}

/* linkSheet(el, first): first runs the style pass that asks for it */
static JSValue n_link_sheet(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, el);

	(void)this;
	if (argc > 1 && JS_ToBool(js, argv[1]) && !soie_link_sheet(el))
		soie_document_update(ctx_of(js)->doc);
	return JS_NewInt32(js, soie_link_sheet(el));
}

static JSValue n_mse_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	NODE(0, el);

	(void)this;
	return JS_NewBool(js, soie_media_source_open(el) == 0);
}

static JSValue n_mse_add(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int r;
	NODE(0, el);
	STR(1, type);

	(void)this;
	r = soie_media_source_add(el, type);
	JS_FreeCString(js, type);
	return JS_NewInt32(js, r);
}

/* mseAppend(el, id, bytes, offset, window start, window end) */
static JSValue n_mse_append(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double t[3] = { 0, -1e300, 1e300 };
	const uint8_t *b;
	int32_t id = -1;
	size_t len;
	int i;
	NODE(0, el);

	(void)this;
	if (argc < 3 || !(b = bytes_of(js, argv[2], &len)))
		return JS_ThrowTypeError(js, "not bytes");
	JS_ToInt32(js, &id, argv[1]);
	for (i = 0; i < 3 && 3 + i < argc; i++)
		JS_ToFloat64(js, &t[i], argv[3 + i]);
	return JS_NewInt32(js, soie_media_source_append(el, id, b, len, t[0],
		t[1], t[2]));
}

static JSValue n_mse_buffered(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double r[2 * 64];
	int32_t id = -1;
	JSValue a;
	int i, n;
	NODE(0, el);

	(void)this;
	if (argc > 1)
		JS_ToInt32(js, &id, argv[1]);
	n = soie_media_source_buffered(el, id, r, 64);
	a = JS_NewArray(js);
	for (i = 0; i < 2 * n; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i, JS_NewFloat64(js, r[i]));
	return a;
}

/* mseControl(el, op, id, a, b) */
static JSValue n_mse_control(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t op = 0, id = -1;
	double a = 0, b = 0;
	NODE(0, el);

	(void)this;
	if (argc > 1)
		JS_ToInt32(js, &op, argv[1]);
	if (argc > 2)
		JS_ToInt32(js, &id, argv[2]);
	if (argc > 3)
		JS_ToFloat64(js, &a, argv[3]);
	if (argc > 4)
		JS_ToFloat64(js, &b, argv[4]);
	return JS_NewBool(js, soie_media_source_control(el, op, id, a, b) == 0);
}

/* UTF-8: bytes to a string (bad sequences become U+FFFD, a BOM goes),
 * a string to an ArrayBuffer */
static JSValue n_utf8_decode(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const uint8_t *b;
	size_t n;

	(void)this;
	b = argc > 0 ? bytes_of(js, argv[0], &n) : NULL;
	if (!b)
		return JS_NewString(js, "");
	if (n >= 3 && b[0] == 0xef && b[1] == 0xbb && b[2] == 0xbf) {
		b += 3;
		n -= 3;
	}
	return JS_NewStringLen(js, (const char *)b, n);
}

static JSValue n_utf8_encode(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue r;
	size_t n;
	const char *s = argc > 0 ? JS_ToCStringLen(js, &n, argv[0]) : NULL;

	(void)this;
	if (!s)
		return JS_EXCEPTION;
	r = JS_NewArrayBufferCopy(js, (const uint8_t *)s, n);
	JS_FreeCString(js, s);
	return r;
}

/* Bytes from the kernel, for crypto.getRandomValues() */
static JSValue n_random(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	uint8_t buf[65536];
	int32_t n = 0;
	size_t got = 0;
	FILE *f;

	(void)this;
	if (argc < 1 || JS_ToInt32(js, &n, argv[0]) || n < 0 ||
	    n > (int32_t)sizeof(buf))
		return JS_ThrowRangeError(js, "bad length");
	f = fopen("/dev/urandom", "rb");
	if (f) {
		got = fread(buf, 1, (size_t)n, f);
		fclose(f);
	}
	if (got != (size_t)n)
		return JS_ThrowInternalError(js, "no random source");
	return JS_NewArrayBufferCopy(js, buf, (size_t)n);
}

static char *mod_resolve_url(const struct sctx *c, const char *base,
	const char *name, int strict_bare);

static JSValue n_meta_resolve(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv, int magic, JSValue *data)
{
	struct sctx *c = ctx_of(js);
	const char *base, *spec;
	char *res;
	JSValue ret;

	(void)this;
	(void)magic;
	if (argc < 1)
		return JS_ThrowTypeError(js, "import.meta.resolve requires a specifier");
	spec = JS_ToCString(js, argv[0]);
	if (!spec)
		return JS_EXCEPTION;
	base = JS_ToCString(js, data[0]);
	res = mod_resolve_url(c, base ? base : "", spec, 1);
	if (base)
		JS_FreeCString(js, base);
	JS_FreeCString(js, spec);
	if (!res)
		return JS_ThrowTypeError(js, "failed to resolve module specifier");
	ret = JS_NewString(js, res);
	free(res);
	return ret;
}

/* An import map entry: a specifier, or a prefix ending with '/' */
/* import.meta.url & import.meta.resolve of a compiled module: its own
 * address and import-map-aware resolver (Vite/Rolldown preloads use
 * import.meta.resolve() to remap hashed CSS/JS chunks via importmap). */
static void module_meta(JSContext *js, JSValueConst f, const char *url)
{
	JSValue meta = JS_GetImportMeta(js, JS_VALUE_GET_PTR(f));
	JSValue uval, rfn;

	if (JS_IsException(meta))
		return;
	uval = JS_NewString(js, url);
	rfn = JS_NewCFunctionData(js, n_meta_resolve, 1, 0, 1, &uval);
	JS_DefinePropertyValueStr(js, meta, "url", uval, JS_PROP_C_W_E);
	JS_DefinePropertyValueStr(js, meta, "resolve", rfn, JS_PROP_C_W_E);
	JS_FreeValue(js, meta);
}

/* A script run, as a module (with its import.meta) or a classic one */
static JSValue eval_script(JSContext *js, const char *code, size_t len,
	const char *url, int module)
{
	JSValue f;

	if (!module)
		return JS_Eval(js, code, len, url, JS_EVAL_TYPE_GLOBAL);
	f = JS_Eval(js, code, len, url, JS_EVAL_TYPE_MODULE |
		JS_EVAL_FLAG_COMPILE_ONLY);
	if (JS_IsException(f))
		return f;
	module_meta(js, f, url);
	return JS_EvalFunction(js, f);
}

static uint32_t mod_str_hash(const char *s, size_t len)
{
	uint32_t h = 2166136261u;
	size_t i;

	for (i = 0; i < len; i++)
		h = (h ^ (unsigned char)s[i]) * 16777619u;
	return h;
}

static JSValue n_map_module(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	STR(0, from);
	STR(1, to);
	const char *scope = NULL;
	size_t flen = strlen(from), slen = 0;
	uint32_t fhash = mod_str_hash(from, flen);
	int i;

	(void)this;
	if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2]))
		scope = JS_ToCString(js, argv[2]);
	if (scope && !*scope) {
		JS_FreeCString(js, scope);
		scope = NULL;
	}
	if (scope)
		slen = strlen(scope);
	/* Overwrite existing identical (scope, from) entry if present */
	for (i = 0; i < c->nmap; i++) {
		int same_scope = (!c->maps[i].scope && !scope) ||
			(c->maps[i].scope && scope &&
			 c->maps[i].scope_len == slen &&
			 !strcmp(c->maps[i].scope, scope));
		if (same_scope && c->maps[i].from_hash == fhash &&
		    c->maps[i].from_len == flen &&
		    !strcmp(c->maps[i].from, from)) {
			free(c->maps[i].to);
			c->maps[i].to = strdup(to);
			JS_FreeCString(js, from);
			JS_FreeCString(js, to);
			if (scope)
				JS_FreeCString(js, scope);
			return JS_UNDEFINED;
		}
	}
	c->maps = realloc(c->maps, (size_t)(c->nmap + 1) * sizeof(*c->maps));
	if (!c->maps)
		abort();
	c->maps[c->nmap].scope = scope ? strdup(scope) : NULL;
	c->maps[c->nmap].from = strdup(from);
	c->maps[c->nmap].to = strdup(to);
	c->maps[c->nmap].scope_len = slen;
	c->maps[c->nmap].from_len = flen;
	c->maps[c->nmap].from_hash = fhash;
	c->nmap++;
	JS_FreeCString(js, from);
	JS_FreeCString(js, to);
	if (scope)
		JS_FreeCString(js, scope);
	return JS_UNDEFINED;
}

/*
 * Web Workers: each a thread with a runtime and a context of its own,
 * dom.js run in it without a document (api.worker). Messages go as
 * QuickJS's serialization (JS_WriteObject: objects, arrays, typed
 * arrays and their buffers, dates, cycles), copied, not transferred.
 * One lock for all, jobs_lock: a worker waits on its condition for a
 * message, an answer to its requests (the job threads signal it), its
 * next timer or its end. Its requests go through the job threads,
 * never the worker's own: a worker stops at once when its page does,
 * which waits for it (the host's data must outlive it).
 */

static struct sctx *ctx_new(soie_node *doc, const char *url,
	const soie_script_host *host, struct wk *self);
static void stop(void *ctx);
static int tick(void *ctx);
static void deliver_workers(struct sctx *c);
static void ws_dispatch(struct sctx *c, unsigned int ws_id, int kind,
	int code, int was_clean, const void *bytes, size_t len);
static int extract_port_ids(JSContext *js, JSValueConst arr,
	unsigned int *out, int cap);

/* SharedArrayBuffer allocator shared across the page and its workers.
 * Normal JS SharedArrayBuffers use calloc (magic == 0).
 * Wasm shared WebAssembly.Memory uses mmap (magic == SOIE_SAB_WASM_MAGIC)
 * with a leading header page so data stays page-aligned for mprotect grow. */
struct sab_hdr {
	uint32_t magic;
	int ref;
	void *map_base;
	size_t map_size;
	void *wamr_mem;
	soie_sab_wamr_dtor_t wamr_dtor;
	uint64_t align;
};

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

static void *sab_alloc(void *opaque, size_t size)
{
	struct sab_hdr *h = calloc(1, sizeof(*h) + size);

	(void)opaque;
	if (!h)
		return NULL;
	h->magic = 0;
	h->ref = 1;
	return h + 1;
}

static void sab_free(void *opaque, void *ptr)
{
	struct sab_hdr *h;

	(void)opaque;
	if (!ptr)
		return;
	h = (struct sab_hdr *)ptr - 1;
	if (__atomic_sub_fetch(&h->ref, 1, __ATOMIC_ACQ_REL) == 0) {
		if (h->magic == SOIE_SAB_WASM_MAGIC) {
			void *map_base = h->map_base;
			size_t map_size = h->map_size;
			void *wmem = h->wamr_mem;
			soie_sab_wamr_dtor_t dtor = h->wamr_dtor;
			if (wmem && dtor)
				dtor(wmem);
			if (map_base && map_size > 0)
				munmap(map_base, map_size);
		} else {
			free(h);
		}
	}
}

static void sab_dup(void *opaque, void *ptr)
{
	struct sab_hdr *h;

	(void)opaque;
	if (!ptr)
		return;
	h = (struct sab_hdr *)ptr - 1;
	__atomic_add_fetch(&h->ref, 1, __ATOMIC_RELAXED);
}

void *soie_sab_alloc_wasm(size_t init_bytes, size_t max_bytes,
	void *wamr_mem, soie_sab_wamr_dtor_t dtor)
{
	long ps = sysconf(_SC_PAGESIZE);
	size_t page_sz = ps > 0 ? (size_t)ps : 4096;
	size_t reserve = max_bytes > init_bytes ? max_bytes : init_bytes;
	size_t total;
	uint8_t *base, *data;
	struct sab_hdr *h;

	if (page_sz < sizeof(*h))
		page_sz = 4096;
	reserve = (reserve + page_sz - 1) & ~(page_sz - 1);
	if (reserve == 0)
		reserve = page_sz;
	total = page_sz + reserve;
	if (total < reserve)
		return NULL;

	base = mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED)
		return NULL;
	if (mprotect(base, page_sz, PROT_READ | PROT_WRITE) != 0) {
		munmap(base, total);
		return NULL;
	}
	if (init_bytes > 0) {
		size_t commit = (init_bytes + page_sz - 1) & ~(page_sz - 1);
		if (mprotect(base + page_sz, commit, PROT_READ | PROT_WRITE) != 0) {
			munmap(base, total);
			return NULL;
		}
	}
	data = base + page_sz;
	h = (struct sab_hdr *)data - 1;
	memset(h, 0, sizeof(*h));
	h->magic = SOIE_SAB_WASM_MAGIC;
	h->ref = 1;
	h->map_base = base;
	h->map_size = total;
	h->wamr_mem = wamr_mem;
	h->wamr_dtor = dtor;
	return data;
}

void soie_sab_dup(void *ptr)
{
	sab_dup(NULL, ptr);
}

void soie_sab_free(void *ptr)
{
	sab_free(NULL, ptr);
}

void *soie_sab_get_wamr_mem(void *ptr)
{
	struct sab_hdr *h;

	if (!ptr)
		return NULL;
	h = (struct sab_hdr *)ptr - 1;
	if (h->magic != SOIE_SAB_WASM_MAGIC)
		return NULL;
	return h->wamr_mem;
}

void soie_sab_set_wamr_mem(void *ptr, void *wamr_mem, soie_sab_wamr_dtor_t dtor)
{
	struct sab_hdr *h;

	if (!ptr)
		return;
	h = (struct sab_hdr *)ptr - 1;
	if (h->magic != SOIE_SAB_WASM_MAGIC)
		return;
	h->wamr_mem = wamr_mem;
	h->wamr_dtor = dtor;
}

/* Append m to *list; jobs_lock held */
static void wmsg_add(struct wmsg **list, struct wmsg *m)
{
	while (*list)
		list = &(*list)->next;
	m->next = NULL;
	*list = m;
}

static struct wmsg *wmsg_text(int kind, int level, const char *text)
{
	size_t n = strlen(text);
	struct wmsg *m = malloc(sizeof(*m) + n + 1);

	if (!m)
		abort();
	m->kind = kind;
	m->level = level;
	m->nports = 0;
	m->sabs = NULL;
	m->nsabs = 0;
	m->len = n;
	memcpy(m->data, text, n + 1);
	return m;
}

/* A worker's message, log or error, for its page or parent worker */
static void to_page(struct wk *w, struct wmsg *m)
{
	pthread_mutex_lock(&jobs_lock);
	wmsg_add(&w->out, m);
	if (w->page && w->page->self)
		pthread_cond_signal(&w->page->self->wake);
	pthread_mutex_unlock(&jobs_lock);
}

static void wmsg_free_all(struct wmsg *m)
{
	struct wmsg *next;
	size_t i;

	for (; m; m = next) {
		next = m->next;
		if (m->sabs) {
			for (i = 0; i < m->nsabs; i++)
				sab_free(NULL, m->sabs[i]);
			free(m->sabs);
		}
		free(m);
	}
}

static void wwsev_free_all(struct wwsev *e)
{
	struct wwsev *next;

	for (; e; e = next) {
		next = e->next;
		free(e);
	}
}

static void wk_ws_add(struct wk *w, unsigned int id)
{
	if (w->nws == w->capws) {
		size_t ncap = w->capws ? w->capws * 2 : 8;
		unsigned int *p = realloc(w->ws_ids, ncap * sizeof(*p));
		if (!p)
			abort();
		w->ws_ids = p;
		w->capws = ncap;
	}
	w->ws_ids[w->nws++] = id;
}

static int wk_ws_has(const struct wk *w, unsigned int id)
{
	size_t i;

	for (i = 0; i < w->nws; i++)
		if (w->ws_ids[i] == id)
			return 1;
	return 0;
}

static void wk_ws_del(struct wk *w, unsigned int id)
{
	size_t i;

	for (i = 0; i < w->nws; i++) {
		if (w->ws_ids[i] == id) {
			w->ws_ids[i] = w->ws_ids[--w->nws];
			return;
		}
	}
}

/* v serialized; NULL with an exception (a function, a symbol...) */
static struct wmsg *wmsg_value(JSContext *js, JSValueConst v)
{
	size_t len, nsabs = 0, i;
	uint8_t **sab_tab = NULL;
	int flags = JS_WRITE_OBJ_REFERENCE | JS_WRITE_OBJ_SAB;
	uint8_t *b = JS_WriteObject2(js, &len, v, flags, &sab_tab, &nsabs);
	struct wmsg *m;

	if (!b) {
		JS_FreeValue(js, JS_GetException(js));
		JS_RunGC(JS_GetRuntime(js));
		sab_tab = NULL;
		nsabs = 0;
		b = JS_WriteObject2(js, &len, v, flags, &sab_tab, &nsabs);
		if (!b)
			return NULL;
	}
	m = malloc(sizeof(*m) + len);
	if (!m)
		abort();
	m->next = NULL;
	m->kind = W_MESSAGE;
	m->level = 0;
	m->nports = 0;
	m->sabs = NULL;
	m->nsabs = 0;
	if (nsabs > 0) {
		m->sabs = malloc(nsabs * sizeof(*m->sabs));
		if (!m->sabs)
			abort();
		memcpy(m->sabs, sab_tab, nsabs * sizeof(*m->sabs));
		m->nsabs = nsabs;
		for (i = 0; i < nsabs; i++)
			sab_dup(NULL, m->sabs[i]);
	}
	m->len = len;
	memcpy(m->data, b, len);
	js_free(js, b);
	js_free(js, sab_tab);
	return m;
}

static JSValue wmsg_read(JSContext *js, const struct wmsg *m)
{
	return JS_ReadObject(js, (const uint8_t *)m->data, m->len,
		JS_READ_OBJ_REFERENCE | JS_READ_OBJ_SAB);
}

static int workers_pending(const struct sctx *c)
{
	const struct wk *w;

	for (w = c->workers; w; w = w->next)
		if (w->out || w->done)
			return 1;
	return 0;
}

static struct wk *worker_of(struct sctx *c, int id)
{
	struct wk *w;

	for (w = c->workers; w; w = w->next)
		if (w->id == id)
			return w;
	return NULL;
}

/* Wait on w's condition, at most ms (-1: until signalled); jobs_lock
 * held */
static void wk_wait(struct wk *w, int ms)
{
	struct timespec t;

	if (ms < 0) {
		pthread_cond_wait(&w->wake, &jobs_lock);
		return;
	}
	clock_gettime(CLOCK_REALTIME, &t);
	t.tv_sec += ms / 1000;
	t.tv_nsec += (long)(ms % 1000) * 1000000L;
	if (t.tv_nsec >= 1000000000L) {
		t.tv_sec++;
		t.tv_nsec -= 1000000000L;
	}
	pthread_cond_timedwait(&w->wake, &jobs_lock, &t);
}


static struct sctx *root_page(struct sctx *c)
{
	while (c && c->self)
		c = c->self->page;
	return c;
}

static struct wport *wport_find(struct sctx *page, unsigned int id)
{
	struct wport *wp;

	for (wp = page ? page->wports : NULL; wp; wp = wp->next)
		if (wp->id == id)
			return wp;
	return NULL;
}

static void wport_mark_transit(struct sctx *page, const unsigned int *ports,
	int nports)
{
	int i;

	for (i = 0; i < nports; i++) {
		struct wport *wp;

		if (!(ports[i] & WPORT_BIT))
			continue;
		if ((wp = wport_find(page, ports[i])) && !wp->closed) {
			wp->transit = 1;
			wp->wk = NULL;
		}
	}
}

static void wport_claim(struct sctx *c, const unsigned int *ports, int nports)
{
	struct sctx *page = root_page(c);
	int i;

	for (i = 0; i < nports; i++) {
		struct wport *wp;

		if (!(ports[i] & WPORT_BIT))
			continue;
		if ((wp = wport_find(page, ports[i])) && !wp->closed) {
			wp->wk = c->self;
			wp->transit = 0;
		}
	}
}

static int wport_pending(struct sctx *c)
{
	struct sctx *page = root_page(c);
	struct wport *wp;

	for (wp = page ? page->wports : NULL; wp; wp = wp->next)
		if (!wp->closed && !wp->transit && wp->wk == c->self && wp->inbox)
			return 1;
	return 0;
}

static JSValue make_port_array(JSContext *js, const unsigned int *ports,
	int nports)
{
	JSValue a;
	int i;

	if (nports <= 0)
		return JS_UNDEFINED;
	a = JS_NewArray(js);
	for (i = 0; i < nports; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i,
			JS_NewFloat64(js, (double)ports[i]));
	return a;
}

static void deliver_wports(struct sctx *c)
{
	struct sctx *page = root_page(c);
	int rounds;

	if (!page || JS_IsUndefined(c->fmessage))
		return;
	for (rounds = 0; rounds < 64; rounds++) {
		struct wport *wp;
		struct wmsg *in = NULL, *m;
		unsigned int pid = 0;

		pthread_mutex_lock(&jobs_lock);
		for (wp = page->wports; wp; wp = wp->next) {
			if (!wp->closed && !wp->transit && wp->wk == c->self &&
			    wp->inbox) {
				in = wp->inbox;
				wp->inbox = NULL;
				pid = wp->id;
				break;
			}
		}
		pthread_mutex_unlock(&jobs_lock);
		if (!in)
			break;
		for (m = in; m && !(c->self && stopped(c->self)) && !c->closing;
		     m = m->next) {
			JSValue v, args[6], res;
			int k;

			if (m->nports > 0) {
				pthread_mutex_lock(&jobs_lock);
				wport_claim(c, m->ports, m->nports);
				pthread_mutex_unlock(&jobs_lock);
			}
			v = wmsg_read(c->js, m);
			if (JS_IsException(v)) {
				settle(c, v);
				continue;
			}
			args[0] = JS_NewFloat64(c->js, (double)pid);
			args[1] = JS_NewInt32(c->js, 0);
			args[2] = JS_NULL;
			args[3] = JS_NewString(c->js, "");
			args[4] = v;
			args[5] = make_port_array(c->js, m->ports, m->nports);
			res = JS_Call(c->js, c->fmessage, JS_UNDEFINED, 6, args);
			for (k = 0; k < 6; k++)
				JS_FreeValue(c->js, args[k]);
			settle(c, res);
		}
		wmsg_free_all(in);
	}
}

static void wports_free_wk(struct wk *w)
{
	struct sctx *page = w ? root_page(w->page) : NULL;
	struct wport *wp;

	for (wp = page ? page->wports : NULL; wp; wp = wp->next) {
		if (wp->wk == w) {
			wp->closed = 1;
			wp->transit = 0;
			wp->wk = NULL;
			wmsg_free_all(wp->inbox);
			wp->inbox = NULL;
		}
	}
}

static void wports_free_page(struct sctx *page)
{
	struct wport *wp, *next;

	for (wp = page->wports; wp; wp = next) {
		next = wp->next;
		wmsg_free_all(wp->inbox);
		free(wp);
	}
	page->wports = NULL;
}

static void *wk_main(void *arg)
{
	struct wk *w = arg;
	struct sctx *c = ctx_new(NULL, w->url, &w->host, w);
	struct wmsg *in, *m;
	JSValue v, args[4];
	int d;

	if (!c) {
		to_page(w, wmsg_text(W_ERROR, 0, "the worker could not start"));
		goto out;
	}
	v = eval_script(c->js, w->src, w->srclen, w->url, w->module);
	settle(c, v);
	free(w->src);
	w->src = NULL;
	for (;;) {
		struct wwsev *wsin, *we;

		pthread_mutex_lock(&jobs_lock);
		in = w->in;
		w->in = NULL;
		wsin = w->ws_in;
		w->ws_in = w->ws_tail = NULL;
		pthread_mutex_unlock(&jobs_lock);
		for (m = in; m && !stopped(w) && !c->closing; m = m->next) {
			if (m->nports > 0) {
				pthread_mutex_lock(&jobs_lock);
				wport_claim(c, m->ports, m->nports);
				pthread_mutex_unlock(&jobs_lock);
			}
			v = wmsg_read(c->js, m);
			if (JS_IsException(v)) {
				settle(c, v);
				continue;
			}
			args[0] = JS_NewInt32(c->js, 0);
			args[1] = JS_NewString(c->js, "message");
			args[2] = v;
			args[3] = make_port_array(c->js, m->ports, m->nports);
			v = JS_Call(c->js, c->wevent, JS_UNDEFINED, 4, args);
			JS_FreeValue(c->js, args[1]);
			JS_FreeValue(c->js, args[2]);
			JS_FreeValue(c->js, args[3]);
			settle(c, v);
		}
		wmsg_free_all(in);
		for (we = wsin; we && !stopped(w) && !c->closing; we = we->next)
			ws_dispatch(c, we->ws_id, we->kind, we->code,
				we->was_clean, we->data, we->len);
		wwsev_free_all(wsin);
		deliver_wports(c);
		deliver_workers(c);
		d = tick(c);
		if (!stopped(w) && !c->closing && (wport_pending(c) || c->workers)) {
			deliver_wports(c);
			deliver_workers(c);
			d = tick(c);
		}
		pthread_mutex_lock(&jobs_lock);
		if (stopped(w) || c->closing) {
			pthread_mutex_unlock(&jobs_lock);
			break;
		}
		if (!w->in && !w->ws_in && !c->bc_in && !wport_pending(c) &&
		    !workers_pending(c) && !c->done && d != 0)
			wk_wait(w, d);
		pthread_mutex_unlock(&jobs_lock);
	}
	{
		unsigned int *ids;
		size_t n, i;

		pthread_mutex_lock(&jobs_lock);
		wports_free_wk(w);
		ids = w->ws_ids;
		n = w->nws;
		w->ws_ids = NULL;
		w->nws = w->capws = 0;
		pthread_mutex_unlock(&jobs_lock);
		if (w->host.ws_close)
			for (i = 0; i < n; i++)
				w->host.ws_close(w->host.data, ids[i], 1001, "worker closed");
		free(ids);
	}
	stop(c);
out:
	pthread_mutex_lock(&jobs_lock);
	w->done = 1;
	if (w->page && w->page->self)
		pthread_cond_signal(&w->page->self->wake);
	pthread_mutex_unlock(&jobs_lock);
	return NULL;
}

/* The worker's thread, once it has its source */
static void wk_start(struct wk *w)
{
	pthread_attr_t a;

	pthread_attr_init(&a);
	/* QuickJS takes the stack it is given (STACK_SIZE): room for it */
	pthread_attr_setstacksize(&a, 2 * WORKER_STACK_SIZE);
	if (!pthread_create(&w->thread, &a, wk_main, w))
		w->started = 1;
	else
		w->done = 1;
	pthread_attr_destroy(&a);
}

static void wk_free(struct wk *w)
{
	wmsg_free_all(w->in);
	wmsg_free_all(w->out);
	wwsev_free_all(w->ws_in);
	free(w->ws_ids);
	pthread_cond_destroy(&w->wake);
	free(w->url);
	free(w->src);
	free(w->sw_scope);
	free(w);
}

/* workerNew(url, module[, isSW, swScope]): the page's new worker, its id (0: refused,
 * another origin's); its source comes with workerRun() */
static JSValue n_worker_new(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct wk *w;
	int data;
	STR(0, url);

	(void)this;
	/* a worker runs with its page's origin: from its page's origin
	 * only, or from bytes the page holds (blob:, data:, opaque) */
	data = !strncasecmp(url, "data:", 5);
	if ((!data && strncasecmp(url, "blob:", 5) &&
	    !origin_same(c->origin, url)) ||
	    !csp_ok(c, SOIE_CSP_WORKER, url, NULL, NULL, 0, 0, 0)) {
		JS_FreeCString(js, url);
		return JS_NewInt32(js, 0);
	}
	if (!(w = calloc(1, sizeof(*w))) || !(w->url = strdup(url)))
		abort();
	JS_FreeCString(js, url);
	snprintf(w->origin, sizeof(w->origin), "%s", data ? "null" :
		c->origin);
	w->module = argc > 1 && JS_ToBool(js, argv[1]);
	w->is_sw = argc > 2 && JS_ToBool(js, argv[2]);
	if (w->is_sw && argc > 3 && JS_IsString(argv[3])) {
		const char *sc = JS_ToCString(js, argv[3]);
		if (sc) {
			w->sw_scope = strdup(sc);
			JS_FreeCString(js, sc);
		}
	}
	w->id = ++c->next_worker;
	w->page = c;
	w->host.data = c->host->data;
	w->host.request = c->host->request;
	w->host.flags = c->host->flags;
	w->host.ws_open = c->host->ws_open;
	w->host.ws_send = c->host->ws_send;
	w->host.ws_close = c->host->ws_close;
	pthread_cond_init(&w->wake, NULL);
	pthread_mutex_lock(&jobs_lock);
	w->next = c->workers;
	c->workers = w;
	pthread_mutex_unlock(&jobs_lock);
	return JS_NewInt32(js, w->id);
}

/* workerRun(id, source) */
static JSValue n_worker_run(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct wk *w;
	const char *s;
	size_t n;
	int32_t id = 0;

	(void)this;
	if (argc < 2 || JS_ToInt32(js, &id, argv[0]) ||
	    !(s = JS_ToCStringLen(js, &n, argv[1])))
		return JS_EXCEPTION;
	w = worker_of(c, id);
	if (w && !w->started && !w->done && !stopped(w)) {
		if (!(w->src = malloc(n + 1)))
			abort();
		memcpy(w->src, s, n + 1);
		w->srclen = n;
		wk_start(w);
	}
	JS_FreeCString(js, s);
	return JS_UNDEFINED;
}

/* workerPost(id, value): to worker id, or from a worker (id 0) to its
 * page */
static JSValue n_worker_post(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct wk *w = NULL;
	struct wmsg *m;
	unsigned int ports[MAX_WMSG_PORTS];
	int nports = 0;
	int32_t id = 0;

	(void)this;
	if (argc < 2 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	if (id ? !(w = worker_of(c, id)) : !c->self)
		return JS_UNDEFINED;
	if (argc > 2)
		nports = extract_port_ids(js, argv[2], ports, MAX_WMSG_PORTS);
	if (!(m = wmsg_value(js, argv[1])))
		return JS_EXCEPTION;
	m->nports = nports;
	if (nports > 0)
		memcpy(m->ports, ports, (size_t)nports * sizeof(*ports));
	pthread_mutex_lock(&jobs_lock);
	if (id && (w->done || stopped(w))) {
		wmsg_free_all(m);
	} else {
		if (nports > 0)
			wport_mark_transit(root_page(c), m->ports, nports);
		if (id) {
			wmsg_add(&w->in, m);
			pthread_cond_signal(&w->wake);
		} else {
			wmsg_add(&c->self->out, m);
			if (c->self->page && c->self->page->self)
				pthread_cond_signal(&c->self->page->self->wake);
		}
	}
	pthread_mutex_unlock(&jobs_lock);
	return JS_UNDEFINED;
}

/* workerStop(id): terminate(); workerStop() in a worker: close() */
static JSValue n_worker_stop(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct wk *w;
	int32_t id = 0;

	(void)this;
	if (argc < 1 || JS_ToInt32(js, &id, argv[0]))
		return JS_EXCEPTION;
	if (!id) {
		c->closing = 1;
		return JS_UNDEFINED;
	}
	if (!(w = worker_of(c, id)))
		return JS_UNDEFINED;
	pthread_mutex_lock(&jobs_lock);
	__atomic_store_n(&w->stop, 1, __ATOMIC_RELAXED);
	w->dropped = 1;
	if (!w->started)
		w->done = 1;
	pthread_cond_signal(&w->wake);
	pthread_mutex_unlock(&jobs_lock);
	return JS_UNDEFINED;
}

/* The workers' messages, logs and errors, to the page; the ended
 * ones freed */
static void deliver_workers(struct sctx *c)
{
	struct wk *w, **p;
	struct wmsg *out, *m;
	JSValue v, args[4];
	int id;

	for (p = &c->workers; (w = *p);) {
		pthread_mutex_lock(&jobs_lock);
		out = w->out;
		w->out = NULL;
		id = w->id;
		pthread_mutex_unlock(&jobs_lock);
		for (m = out; m && !w->dropped; m = m->next) {
			if (m->kind == W_LOG) {
				message(c, m->level, m->data);
				continue;
			}
			if (m->kind == W_MESSAGE && m->nports > 0) {
				pthread_mutex_lock(&jobs_lock);
				wport_claim(c, m->ports, m->nports);
				pthread_mutex_unlock(&jobs_lock);
			}
			v = m->kind == W_MESSAGE ? wmsg_read(c->js, m) :
				JS_NewStringLen(c->js, m->data, m->len);
			if (JS_IsException(v)) {
				settle(c, v);
				continue;
			}
			args[0] = JS_NewInt32(c->js, id);
			args[1] = JS_NewString(c->js, m->kind == W_MESSAGE ?
				"message" : "error");
			args[2] = v;
			args[3] = m->kind == W_MESSAGE ?
				make_port_array(c->js, m->ports, m->nports) : JS_UNDEFINED;
			v = JS_Call(c->js, c->wevent, JS_UNDEFINED, 4, args);
			JS_FreeValue(c->js, args[1]);
			JS_FreeValue(c->js, args[2]);
			JS_FreeValue(c->js, args[3]);
			settle(c, v);
		}
		wmsg_free_all(out);
		pthread_mutex_lock(&jobs_lock);
		if (!w->done || w->out) {
			pthread_mutex_unlock(&jobs_lock);
			p = &w->next;
			continue;
		}
		*p = w->next;
		pthread_mutex_unlock(&jobs_lock);
		if (w->started)
			pthread_join(w->thread, NULL);
		wk_free(w);
	}
}

/* The page goes: its workers stop, waited for */
static void stop_workers(struct sctx *c)
{
	struct wk *w, *next;

	pthread_mutex_lock(&jobs_lock);
	for (w = c->workers; w; w = w->next) {
		__atomic_store_n(&w->stop, 1, __ATOMIC_RELAXED);
		pthread_cond_signal(&w->wake);
	}
	pthread_mutex_unlock(&jobs_lock);
	for (w = c->workers; w; w = next) {
		next = w->next;
		if (w->started)
			pthread_join(w->thread, NULL);
		wk_free(w);
	}
	c->workers = NULL;
}

/* workerError(text): an uncaught error in a worker's listener */
static JSValue n_worker_error(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	STR(0, text);

	(void)this;
	if (c->self)
		wk_log(c->self, 0, text, 1);
	JS_FreeCString(js, text);
	return JS_UNDEFINED;
}

/* Cross-frame WindowProxy, postMessage, and MessagePort transfer natives */

static int extract_port_ids(JSContext *js, JSValueConst arr,
	unsigned int *out, int max)
{
	JSValue lv;
	uint32_t len = 0, i;
	int n = 0;

	if (!JS_IsObject(arr))
		return 0;
	lv = JS_GetPropertyStr(js, arr, "length");
	if (JS_IsException(lv)) {
		JS_FreeValue(js, JS_GetException(js));
		return 0;
	}
	if (JS_ToUint32(js, &len, lv)) {
		JS_FreeValue(js, JS_GetException(js));
		JS_FreeValue(js, lv);
		return 0;
	}
	JS_FreeValue(js, lv);
	for (i = 0; i < len && n < max; i++) {
		char key[16];
		JSValue v;
		uint32_t id = 0;

		snprintf(key, sizeof(key), "%u", i);
		v = JS_GetPropertyStr(js, arr, key);
		if (JS_IsException(v)) {
			JS_FreeValue(js, JS_GetException(js));
			continue;
		}
		if (!JS_ToUint32(js, &id, v) && id)
			out[n++] = id;
		else if (JS_IsException(v))
			JS_FreeValue(js, JS_GetException(js));
		JS_FreeValue(js, v);
	}
	return n;
}

static JSValue n_ws_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const char *url, *proto = NULL;
	unsigned int id;

	(void)this;
	if (argc < 1 || !c->host->ws_open)
		return JS_NewInt32(js, 0);
	if (!(url = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]))
		proto = JS_ToCString(js, argv[1]);
	if (c->self) {
		pthread_mutex_lock(&jobs_lock);
		if (stopped(c->self) || c->closing) {
			id = 0;
		} else {
			id = c->host->ws_open(c->host->data, url, proto);
			if (id)
				wk_ws_add(c->self, id);
		}
		pthread_mutex_unlock(&jobs_lock);
	} else {
		id = c->host->ws_open(c->host->data, url, proto);
	}
	JS_FreeCString(js, url);
	if (proto)
		JS_FreeCString(js, proto);
	return JS_NewFloat64(js, (double)id);
}

static JSValue n_ws_send(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	double id = 0;
	int bin, ok = 0;

	(void)this;
	if (argc < 3 || !c->host->ws_send || JS_ToFloat64(js, &id, argv[0]) ||
	    id <= 0)
		return JS_FALSE;
	bin = JS_ToBool(js, argv[2]);
	if (bin) {
		size_t len = 0;
		const uint8_t *b = bytes_of(js, argv[1], &len);
		if (!b && len > 0)
			return JS_FALSE;
		ok = c->host->ws_send(c->host->data, (unsigned int)id,
			b ? (const void *)b : "", len, 1);
	} else {
		size_t len = 0;
		const char *s = JS_ToCStringLen(js, &len, argv[1]);
		if (!s)
			return JS_EXCEPTION;
		ok = c->host->ws_send(c->host->data, (unsigned int)id, s, len, 0);
		JS_FreeCString(js, s);
	}
	return JS_NewBool(js, ok != 0);
}

static JSValue n_ws_close(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	double id = 0;
	int32_t code = 0;
	const char *reason = NULL;

	(void)this;
	if (argc < 1 || !c->host->ws_close || JS_ToFloat64(js, &id, argv[0]) ||
	    id <= 0)
		return JS_UNDEFINED;
	if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]))
		JS_ToInt32(js, &code, argv[1]);
	if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2]))
		reason = JS_ToCString(js, argv[2]);
	c->host->ws_close(c->host->data, (unsigned int)id, (int)code, reason);
	if (reason)
		JS_FreeCString(js, reason);
	return JS_UNDEFINED;
}

static JSValue n_frame_info(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	unsigned int wid, pwid = 0, twid = 0;
	char name[256] = "", ref[4096] = "";
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	if (!c->host->frame_info)
		return JS_NULL;
	wid = c->host->frame_info(c->host->data, &pwid, &twid,
		name, sizeof(name), ref, sizeof(ref));
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewFloat64(js, (double)wid));
	JS_SetPropertyUint32(js, a, 1, JS_NewFloat64(js, (double)pwid));
	JS_SetPropertyUint32(js, a, 2, JS_NewFloat64(js, (double)twid));
	JS_SetPropertyUint32(js, a, 3, JS_NewString(js, name));
	JS_SetPropertyUint32(js, a, 4, JS_NewString(js, ref));
	return a;
}

static JSValue n_frame_win(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	NODE(0, el);

	(void)this;
	if (!c->host->frame_win)
		return JS_NewFloat64(js, 0);
	return JS_NewFloat64(js, (double)c->host->frame_win(c->host->data, el));
}

static JSValue n_frame_lookup(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t wid = 0;
	int32_t idx = -1;
	const char *key = NULL;
	unsigned int r = 0;

	(void)this;
	if (!c->host->frame_lookup || argc < 2)
		return JS_NewFloat64(js, 0);
	JS_ToUint32(js, &wid, argv[0]);
	if (argc > 2 && JS_IsNumber(argv[2]))
		JS_ToInt32(js, &idx, argv[2]);
	if (JS_IsString(argv[1]))
		key = JS_ToCString(js, argv[1]);
	r = c->host->frame_lookup(c->host->data, wid, key, idx);
	if (key)
		JS_FreeCString(js, key);
	return JS_NewFloat64(js, (double)r);
}

static JSValue n_frame_count(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t wid = 0;

	(void)this;
	if (!c->host->frame_count)
		return JS_NewInt32(js, 0);
	if (argc > 0)
		JS_ToUint32(js, &wid, argv[0]);
	return JS_NewInt32(js, c->host->frame_count(c->host->data, wid));
}

static JSValue n_frame_closed(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t wid = 0;

	(void)this;
	if (!c->host->frame_closed || argc < 1)
		return JS_TRUE;
	JS_ToUint32(js, &wid, argv[0]);
	return JS_NewBool(js, c->host->frame_closed(c->host->data, wid) != 0);
}

static JSValue n_frame_post(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t target_win = 0;
	const char *target_origin = NULL;
	uint8_t *b;
	size_t len = 0;
	unsigned int ports[32];
	int nports = 0, ok;

	(void)this;
	if (!c->host->frame_post || argc < 2)
		return JS_FALSE;
	if (JS_ToUint32(js, &target_win, argv[0]) || !target_win)
		return JS_FALSE;
	if (argc > 2 && JS_IsString(argv[2]))
		target_origin = JS_ToCString(js, argv[2]);
	if (argc > 3)
		nports = extract_port_ids(js, argv[3], ports, 32);
	b = JS_WriteObject(js, &len, argv[1], JS_WRITE_OBJ_REFERENCE);
	if (!b) {
		if (target_origin)
			JS_FreeCString(js, target_origin);
		return JS_EXCEPTION;
	}
	ok = c->host->frame_post(c->host->data, target_win,
		target_origin ? target_origin : "*", b, len, ports, nports);
	js_free(js, b);
	if (target_origin)
		JS_FreeCString(js, target_origin);
	return JS_NewBool(js, ok != 0);
}

static JSValue n_wport_pair(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct sctx *page = root_page(c);
	struct wport *p1, *p2;
	static unsigned int next_wport = 1;
	unsigned int id1, id2;
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	if (!page)
		return JS_NULL;
	p1 = calloc(1, sizeof(*p1));
	p2 = calloc(1, sizeof(*p2));
	if (!p1 || !p2) {
		free(p1);
		free(p2);
		return JS_NULL;
	}
	pthread_mutex_lock(&jobs_lock);
	id1 = WPORT_BIT | (next_wport++ & 0x3fffffffu);
	if (!(id1 & 0x3fffffffu))
		id1 = WPORT_BIT | (next_wport++ & 0x3fffffffu);
	id2 = WPORT_BIT | (next_wport++ & 0x3fffffffu);
	if (!(id2 & 0x3fffffffu))
		id2 = WPORT_BIT | (next_wport++ & 0x3fffffffu);
	p1->id = id1;
	p2->id = id2;
	p1->peer = p2;
	p2->peer = p1;
	p1->page = p2->page = page;
	p1->wk = c->self;
	p1->transit = 0;
	p2->wk = NULL;
	p2->transit = 1;
	p1->next = p2;
	p2->next = page->wports;
	page->wports = p1;
	pthread_mutex_unlock(&jobs_lock);
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewFloat64(js, (double)id1));
	JS_SetPropertyUint32(js, a, 1, JS_NewFloat64(js, (double)id2));
	return a;
}

static JSValue n_port_pair(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	unsigned int id1 = 0, id2 = 0;
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	if (!c->host->port_pair ||
	    !c->host->port_pair(c->host->data, &id1, &id2))
		return JS_NULL;
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewFloat64(js, (double)id1));
	JS_SetPropertyUint32(js, a, 1, JS_NewFloat64(js, (double)id2));
	return a;
}

static JSValue n_port_post(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t port_id = 0;
	uint8_t *b;
	size_t len = 0;
	unsigned int ports[32];
	int nports = 0, ok;

	(void)this;
	if (argc < 2 || JS_ToUint32(js, &port_id, argv[0]) || !port_id)
		return JS_FALSE;
	if (port_id & WPORT_BIT) {
		struct sctx *page = root_page(c);
		struct wmsg *m;
		struct wport *src, *dst;

		if (argc > 2)
			nports = extract_port_ids(js, argv[2], ports, MAX_WMSG_PORTS);
		if (!(m = wmsg_value(js, argv[1])))
			return JS_EXCEPTION;
		m->nports = nports;
		if (nports > 0)
			memcpy(m->ports, ports, (size_t)nports * sizeof(*ports));
		pthread_mutex_lock(&jobs_lock);
		if (nports > 0)
			wport_mark_transit(page, m->ports, nports);
		src = wport_find(page, port_id);
		if (src && !src->closed && src->peer && !src->peer->closed) {
			dst = src->peer;
			wmsg_add(&dst->inbox, m);
			if (!dst->transit && dst->wk && !dst->wk->done &&
			    !stopped(dst->wk))
				pthread_cond_signal(&dst->wk->wake);
		} else {
			free(m);
		}
		pthread_mutex_unlock(&jobs_lock);
		return JS_TRUE;
	}
	if (!c->host->port_post)
		return JS_FALSE;
	if (argc > 2)
		nports = extract_port_ids(js, argv[2], ports, 32);
	b = JS_WriteObject(js, &len, argv[1], JS_WRITE_OBJ_REFERENCE);
	if (!b)
		return JS_EXCEPTION;
	ok = c->host->port_post(c->host->data, port_id, b, len, ports, nports);
	js_free(js, b);
	return JS_NewBool(js, ok != 0);
}

static JSValue n_port_close(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t port_id = 0;

	(void)this;
	if (argc < 1 || JS_ToUint32(js, &port_id, argv[0]) || !port_id)
		return JS_UNDEFINED;
	if (port_id & WPORT_BIT) {
		pthread_mutex_lock(&jobs_lock);
		{
			struct wport *wp = wport_find(root_page(c), port_id);
			if (wp) {
				wp->closed = 1;
				wp->transit = 0;
				wp->wk = NULL;
				wmsg_free_all(wp->inbox);
				wp->inbox = NULL;
			}
		}
		pthread_mutex_unlock(&jobs_lock);
		return JS_UNDEFINED;
	}
	if (c->host->port_close)
		c->host->port_close(c->host->data, port_id);
	return JS_UNDEFINED;
}

/* clone(value): structuredClone() */
static JSValue n_clone_value(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct wmsg *m;
	JSValue v;

	(void)this;
	if (argc < 1 || !(m = wmsg_value(js, argv[0])))
		return JS_EXCEPTION;
	v = wmsg_read(js, m);
	free(m);
	return v;
}

/* digest(algorithm, bytes): an ArrayBuffer, null for an algorithm we
 * do not have */
static JSValue n_digest(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	uint8_t out[64];
	const uint8_t *b;
	size_t n = 0;
	int k;
	STR(0, alg);

	(void)this;
	b = argc > 1 ? bytes_of(js, argv[1], &n) : NULL;
	k = digest(alg, b ? b : (const uint8_t *)"", n, out);
	JS_FreeCString(js, alg);
	return k < 0 ? JS_NULL : JS_NewArrayBufferCopy(js, out, (size_t)k);
}

/* hmac(algorithm, key, bytes): an ArrayBuffer, null for an algorithm
 * we do not have */
static JSValue n_hmac(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	uint8_t out[64];
	const uint8_t *k, *b;
	size_t kn = 0, n = 0;
	int r;
	STR(0, alg);

	(void)this;
	k = argc > 1 ? bytes_of(js, argv[1], &kn) : NULL;
	b = argc > 2 ? bytes_of(js, argv[2], &n) : NULL;
	r = hmac(alg, k ? k : (const uint8_t *)"", kn,
		b ? b : (const uint8_t *)"", n, out);
	JS_FreeCString(js, alg);
	return r < 0 ? JS_NULL : JS_NewArrayBufferCopy(js, out, (size_t)r);
}

/* pbkdf2(hash, password, salt, iterations, bytes): an ArrayBuffer of
 * that many bytes (64 KB at most), null for a hash we do not have */

/* Pure-C99 FIPS-197 AES-128/192/256 (32-bit T-tables) + CTR / CBC / GCM */
static pthread_once_t aes_once = PTHREAD_ONCE_INIT;
static uint8_t aes_sbox[256], aes_inv_sbox[256], aes_exp[256], aes_log[256], aes_rcon[11];
static uint32_t aes_te0[256], aes_te1[256], aes_te2[256], aes_te3[256];
static uint32_t aes_td0[256], aes_td1[256], aes_td2[256], aes_td3[256];

static uint8_t aes_xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

static uint32_t aes_rotr32(uint32_t v, unsigned n)
{
	return (v >> n) | (v << (32u - n));
}

static uint32_t aes_get32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void aes_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint8_t aes_gmul(uint8_t a, uint8_t b)
{
	int s;

	if (!a || !b)
		return 0;
	s = (int)aes_log[a] + (int)aes_log[b];
	if (s >= 255)
		s -= 255;
	return aes_exp[s];
}

static void aes_init_tables(void)
{
	uint8_t p = 1, r = 1;
	int i, x;

	for (i = 0; i < 255; i++) {
		aes_exp[i] = p;
		aes_log[p] = (uint8_t)i;
		p ^= aes_xtime(p);
	}
	aes_exp[255] = 1;
	for (x = 0; x < 256; x++) {
		uint8_t q = x ? aes_exp[255 - aes_log[x]] : 0;
		uint8_t s = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^
			((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4)) ^ 0x63);
		aes_sbox[x] = s;
		aes_inv_sbox[s] = (uint8_t)x;
	}
	for (i = 0; i < 11; i++, r = aes_xtime(r))
		aes_rcon[i] = r;
	for (x = 0; x < 256; x++) {
		uint8_t s = aes_sbox[x], s2 = aes_xtime(s), s3 = s2 ^ s;
		uint32_t te = ((uint32_t)s2 << 24) | ((uint32_t)s << 16) |
			((uint32_t)s << 8) | (uint32_t)s3;
		uint8_t is = aes_inv_sbox[x];
		uint32_t td = ((uint32_t)aes_gmul(is, 14) << 24) |
			((uint32_t)aes_gmul(is, 9) << 16) |
			((uint32_t)aes_gmul(is, 13) << 8) |
			(uint32_t)aes_gmul(is, 11);

		aes_te0[x] = te;
		aes_te1[x] = aes_rotr32(te, 8);
		aes_te2[x] = aes_rotr32(te, 16);
		aes_te3[x] = aes_rotr32(te, 24);
		aes_td0[x] = td;
		aes_td1[x] = aes_rotr32(td, 8);
		aes_td2[x] = aes_rotr32(td, 16);
		aes_td3[x] = aes_rotr32(td, 24);
	}
}

static int aes_expand(const uint8_t *key, size_t klen, uint32_t rk[60])
{
	int nk, nr, i, total;

	pthread_once(&aes_once, aes_init_tables);
	if (klen != 16 && klen != 24 && klen != 32)
		return 0;
	nk = (int)(klen >> 2);
	nr = nk + 6;
	for (i = 0; i < nk; i++)
		rk[i] = aes_get32(key + i * 4);
	total = 4 * (nr + 1);
	for (i = nk; i < total; i++) {
		uint32_t t = rk[i - 1];

		if (i % nk == 0) {
			t = ((uint32_t)aes_sbox[(t >> 16) & 255] << 24) |
				((uint32_t)aes_sbox[(t >> 8) & 255] << 16) |
				((uint32_t)aes_sbox[t & 255] << 8) |
				(uint32_t)aes_sbox[t >> 24];
			t ^= (uint32_t)aes_rcon[(i / nk) - 1] << 24;
		} else if (nk > 6 && i % nk == 4) {
			t = ((uint32_t)aes_sbox[t >> 24] << 24) |
				((uint32_t)aes_sbox[(t >> 16) & 255] << 16) |
				((uint32_t)aes_sbox[(t >> 8) & 255] << 8) |
				(uint32_t)aes_sbox[t & 255];
		}
		rk[i] = rk[i - nk] ^ t;
	}
	return nr;
}

static void aes_expand_dec(const uint32_t ek[60], int nr, uint32_t dk[60])
{
	int r, j;

	for (j = 0; j < 4; j++) {
		dk[j] = ek[nr * 4 + j];
		dk[nr * 4 + j] = ek[j];
	}
	for (r = 1; r < nr; r++) {
		const uint32_t *src = ek + (nr - r) * 4;
		uint32_t *dst = dk + r * 4;

		for (j = 0; j < 4; j++) {
			uint32_t w = src[j];
			dst[j] = aes_td0[aes_sbox[w >> 24]] ^
				aes_td1[aes_sbox[(w >> 16) & 255]] ^
				aes_td2[aes_sbox[(w >> 8) & 255]] ^
				aes_td3[aes_sbox[w & 255]];
		}
	}
}

static void aes_enc_block(const uint32_t *rk, int nr, const uint8_t inp[16], uint8_t out[16])
{
	uint32_t s0 = aes_get32(inp) ^ rk[0];
	uint32_t s1 = aes_get32(inp + 4) ^ rk[1];
	uint32_t s2 = aes_get32(inp + 8) ^ rk[2];
	uint32_t s3 = aes_get32(inp + 12) ^ rk[3];
	uint32_t t0, t1, t2, t3;
	int r;

	rk += 4;
	for (r = 1; r < nr; r++, rk += 4) {
		t0 = aes_te0[s0 >> 24] ^ aes_te1[(s1 >> 16) & 255] ^
			aes_te2[(s2 >> 8) & 255] ^ aes_te3[s3 & 255] ^ rk[0];
		t1 = aes_te0[s1 >> 24] ^ aes_te1[(s2 >> 16) & 255] ^
			aes_te2[(s3 >> 8) & 255] ^ aes_te3[s0 & 255] ^ rk[1];
		t2 = aes_te0[s2 >> 24] ^ aes_te1[(s3 >> 16) & 255] ^
			aes_te2[(s0 >> 8) & 255] ^ aes_te3[s1 & 255] ^ rk[2];
		t3 = aes_te0[s3 >> 24] ^ aes_te1[(s0 >> 16) & 255] ^
			aes_te2[(s1 >> 8) & 255] ^ aes_te3[s2 & 255] ^ rk[3];
		s0 = t0; s1 = t1; s2 = t2; s3 = t3;
	}
	t0 = (((uint32_t)aes_sbox[s0 >> 24] << 24) |
		((uint32_t)aes_sbox[(s1 >> 16) & 255] << 16) |
		((uint32_t)aes_sbox[(s2 >> 8) & 255] << 8) |
		(uint32_t)aes_sbox[s3 & 255]) ^ rk[0];
	t1 = (((uint32_t)aes_sbox[s1 >> 24] << 24) |
		((uint32_t)aes_sbox[(s2 >> 16) & 255] << 16) |
		((uint32_t)aes_sbox[(s3 >> 8) & 255] << 8) |
		(uint32_t)aes_sbox[s0 & 255]) ^ rk[1];
	t2 = (((uint32_t)aes_sbox[s2 >> 24] << 24) |
		((uint32_t)aes_sbox[(s3 >> 16) & 255] << 16) |
		((uint32_t)aes_sbox[(s0 >> 8) & 255] << 8) |
		(uint32_t)aes_sbox[s1 & 255]) ^ rk[2];
	t3 = (((uint32_t)aes_sbox[s3 >> 24] << 24) |
		((uint32_t)aes_sbox[(s0 >> 16) & 255] << 16) |
		((uint32_t)aes_sbox[(s1 >> 8) & 255] << 8) |
		(uint32_t)aes_sbox[s2 & 255]) ^ rk[3];
	aes_put32(out, t0);
	aes_put32(out + 4, t1);
	aes_put32(out + 8, t2);
	aes_put32(out + 12, t3);
}

static void aes_dec_block(const uint32_t *dk, int nr, const uint8_t inp[16], uint8_t out[16])
{
	uint32_t s0 = aes_get32(inp) ^ dk[0];
	uint32_t s1 = aes_get32(inp + 4) ^ dk[1];
	uint32_t s2 = aes_get32(inp + 8) ^ dk[2];
	uint32_t s3 = aes_get32(inp + 12) ^ dk[3];
	uint32_t t0, t1, t2, t3;
	int r;

	dk += 4;
	for (r = 1; r < nr; r++, dk += 4) {
		t0 = aes_td0[s0 >> 24] ^ aes_td1[(s3 >> 16) & 255] ^
			aes_td2[(s2 >> 8) & 255] ^ aes_td3[s1 & 255] ^ dk[0];
		t1 = aes_td0[s1 >> 24] ^ aes_td1[(s0 >> 16) & 255] ^
			aes_td2[(s3 >> 8) & 255] ^ aes_td3[s2 & 255] ^ dk[1];
		t2 = aes_td0[s2 >> 24] ^ aes_td1[(s1 >> 16) & 255] ^
			aes_td2[(s0 >> 8) & 255] ^ aes_td3[s3 & 255] ^ dk[2];
		t3 = aes_td0[s3 >> 24] ^ aes_td1[(s2 >> 16) & 255] ^
			aes_td2[(s1 >> 8) & 255] ^ aes_td3[s0 & 255] ^ dk[3];
		s0 = t0; s1 = t1; s2 = t2; s3 = t3;
	}
	t0 = (((uint32_t)aes_inv_sbox[s0 >> 24] << 24) |
		((uint32_t)aes_inv_sbox[(s3 >> 16) & 255] << 16) |
		((uint32_t)aes_inv_sbox[(s2 >> 8) & 255] << 8) |
		(uint32_t)aes_inv_sbox[s1 & 255]) ^ dk[0];
	t1 = (((uint32_t)aes_inv_sbox[s1 >> 24] << 24) |
		((uint32_t)aes_inv_sbox[(s0 >> 16) & 255] << 16) |
		((uint32_t)aes_inv_sbox[(s3 >> 8) & 255] << 8) |
		(uint32_t)aes_inv_sbox[s2 & 255]) ^ dk[1];
	t2 = (((uint32_t)aes_inv_sbox[s2 >> 24] << 24) |
		((uint32_t)aes_inv_sbox[(s1 >> 16) & 255] << 16) |
		((uint32_t)aes_inv_sbox[(s0 >> 8) & 255] << 8) |
		(uint32_t)aes_inv_sbox[s3 & 255]) ^ dk[2];
	t3 = (((uint32_t)aes_inv_sbox[s3 >> 24] << 24) |
		((uint32_t)aes_inv_sbox[(s2 >> 16) & 255] << 16) |
		((uint32_t)aes_inv_sbox[(s1 >> 8) & 255] << 8) |
		(uint32_t)aes_inv_sbox[s0 & 255]) ^ dk[3];
	aes_put32(out, t0);
	aes_put32(out + 4, t1);
	aes_put32(out + 8, t2);
	aes_put32(out + 12, t3);
}

static void ghash_mul(const uint8_t x[16], const uint8_t y[16], uint8_t z[16])
{
	uint8_t v[16];
	int i, j;

	memset(z, 0, 16);
	memcpy(v, y, 16);
	for (i = 0; i < 128; i++) {
		uint8_t lsb;
		if (x[i >> 3] & (0x80u >> (i & 7)))
			for (j = 0; j < 16; j++)
				z[j] ^= v[j];
		lsb = v[15] & 1;
		for (j = 15; j > 0; j--)
			v[j] = (uint8_t)((v[j] >> 1) | ((v[j - 1] & 1) << 7));
		v[0] >>= 1;
		if (lsb)
			v[0] ^= 0xe1;
	}
}

static void ghash_calc(const uint8_t h[16], const uint8_t *aad, size_t alen,
	const uint8_t *ct, size_t clen, uint8_t out[16])
{
	uint8_t y[16], tmp[16], lb[16];
	size_t off, n, i;
	uint64_t abits = (uint64_t)alen * 8, cbits = (uint64_t)clen * 8;

	memset(y, 0, 16);
	for (off = 0; off < alen; off += 16) {
		n = alen - off < 16 ? alen - off : 16;
		for (i = 0; i < n; i++) y[i] ^= aad[off + i];
		ghash_mul(y, h, tmp);
		memcpy(y, tmp, 16);
	}
	for (off = 0; off < clen; off += 16) {
		n = clen - off < 16 ? clen - off : 16;
		for (i = 0; i < n; i++) y[i] ^= ct[off + i];
		ghash_mul(y, h, tmp);
		memcpy(y, tmp, 16);
	}
	for (i = 0; i < 8; i++) {
		lb[i] = (uint8_t)(abits >> (56 - i * 8));
		lb[8 + i] = (uint8_t)(cbits >> (56 - i * 8));
	}
	for (i = 0; i < 16; i++) y[i] ^= lb[i];
	ghash_mul(y, h, out);
}

/* aesCipher(mode, key, data, iv, param, aad, isDec) -> ArrayBuffer or null */
static JSValue n_aes_cipher(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t mode = 0, param = 0;
	int is_dec = 0, nr;
	size_t klen = 0, dlen = 0, ivlen = 0, alen = 0;
	const uint8_t *kb, *db, *ivb, *ab = NULL;
	uint32_t rk[60];

	(void)this;
	if (argc < 7)
		return JS_NULL;
	JS_ToInt32(js, &mode, argv[0]);
	kb = bytes_of(js, argv[1], &klen);
	db = bytes_of(js, argv[2], &dlen);
	ivb = bytes_of(js, argv[3], &ivlen);
	JS_ToInt32(js, &param, argv[4]);
	if (!JS_IsNull(argv[5]) && !JS_IsUndefined(argv[5]))
		ab = bytes_of(js, argv[5], &alen);
	is_dec = JS_ToBool(js, argv[6]);
	if (!kb || (!db && dlen > 0) || !ivb || !(nr = aes_expand(kb, klen, rk)))
		return JS_NULL;

	if (mode == 1) { /* AES-CTR */
		uint8_t ctr[16], ks[16], *out;
		int full_bytes = param >> 3, rem_bits = param & 7;
		uint8_t rem_mask = (uint8_t)((1u << rem_bits) - 1u);
		size_t off;

		if (ivlen != 16 || param < 1 || param > 128)
			return JS_NULL;
		out = malloc(dlen ? dlen : 1);
		if (!out)
			return JS_ThrowOutOfMemory(js);
		memcpy(ctr, ivb, 16);
		for (off = 0; off < dlen; off += 16) {
			size_t n = dlen - off < 16 ? dlen - off : 16, i;
			int j, carry = 1;

			aes_enc_block(rk, nr, ctr, ks);
			for (i = 0; i < n; i++)
				out[off + i] = db[off + i] ^ ks[i];
			for (j = 15; j >= 16 - full_bytes && carry; j--) {
				int s = ctr[j] + carry;
				ctr[j] = (uint8_t)(s & 0xff);
				carry = s >> 8;
			}
			if (rem_bits && carry) {
				int idx = 15 - full_bytes;
				ctr[idx] = (uint8_t)((ctr[idx] & ~rem_mask) |
					((ctr[idx] + carry) & rem_mask));
			}
		}
		return JS_NewArrayBuffer(js, out, dlen, free_bytes, NULL, 0);
	}

	if (mode == 2) { /* AES-CBC */
		uint8_t blk[16];
		const uint8_t *prev = ivb;
		size_t off, i;

		if (ivlen != 16)
			return JS_NULL;
		if (!is_dec) {
			size_t pad = 16 - (dlen % 16), total = dlen + pad;
			uint8_t *out = malloc(total);

			if (!out)
				return JS_ThrowOutOfMemory(js);
			for (off = 0; off < total; off += 16) {
				for (i = 0; i < 16; i++) {
					uint8_t b = (off + i < dlen) ? db[off + i] : (uint8_t)pad;
					blk[i] = b ^ prev[i];
				}
				aes_enc_block(rk, nr, blk, out + off);
				prev = out + off;
			}
			return JS_NewArrayBuffer(js, out, total, free_bytes, NULL, 0);
		}
		if (dlen < 16 || (dlen % 16) != 0)
			return JS_NULL;
		{
			uint8_t *out = malloc(dlen), pad;
			uint32_t dk[60];

			if (!out)
				return JS_ThrowOutOfMemory(js);
			aes_expand_dec(rk, nr, dk);
			for (off = 0; off < dlen; off += 16) {
				aes_dec_block(dk, nr, db + off, blk);
				for (i = 0; i < 16; i++)
					out[off + i] = blk[i] ^ prev[i];
				prev = db + off;
			}
			pad = out[dlen - 1];
			if (pad < 1 || pad > 16) {
				free(out);
				return JS_NULL;
			}
			for (i = dlen - pad; i < dlen; i++) {
				if (out[i] != pad) {
					free(out);
					return JS_NULL;
				}
			}
			return JS_NewArrayBuffer(js, out, dlen - pad, free_bytes, NULL, 0);
		}
	}

	if (mode == 3) { /* AES-GCM */
		static const uint8_t z16[16] = { 0 };
		uint8_t h[16], j0[16], cb[16], ks[16], s[16], tmask[16];
		size_t tag_bytes, body_len, off;

		if (ivlen == 0)
			return JS_NULL;
		if (param != 32 && param != 64 && param != 96 && param != 104 &&
		    param != 112 && param != 120 && param != 128)
			return JS_NULL;
		tag_bytes = (size_t)(param >> 3);
		if (is_dec && dlen < tag_bytes)
			return JS_NULL;
		body_len = is_dec ? dlen - tag_bytes : dlen;
		aes_enc_block(rk, nr, z16, h);
		if (ivlen == 12) {
			memcpy(j0, ivb, 12);
			j0[12] = j0[13] = j0[14] = 0;
			j0[15] = 1;
		} else {
			ghash_calc(h, NULL, 0, ivb, ivlen, j0);
		}
		memcpy(cb, j0, 16);
		{
			uint8_t *out = malloc((is_dec ? body_len : body_len + tag_bytes) + 1);
			size_t i;

			if (!out)
				return JS_ThrowOutOfMemory(js);
			for (off = 0; off < body_len; off += 16) {
				int j, carry = 1;
				size_t n = body_len - off < 16 ? body_len - off : 16;

				for (j = 15; j >= 12 && carry; j--) {
					int sum = cb[j] + carry;
					cb[j] = (uint8_t)(sum & 0xff);
					carry = sum >> 8;
				}
				aes_enc_block(rk, nr, cb, ks);
				for (i = 0; i < n; i++)
					out[off + i] = db[off + i] ^ ks[i];
			}
			ghash_calc(h, ab, alen, is_dec ? db : out, body_len, s);
			aes_enc_block(rk, nr, j0, tmask);
			for (i = 0; i < 16; i++)
				s[i] ^= tmask[i];
			if (is_dec) {
				uint8_t diff = 0;
				for (i = 0; i < tag_bytes; i++)
					diff |= (uint8_t)(s[i] ^ db[body_len + i]);
				if (diff != 0) {
					free(out);
					return JS_NULL;
				}
				return JS_NewArrayBuffer(js, out, body_len, free_bytes, NULL, 0);
			}
			memcpy(out + body_len, s, tag_bytes);
			return JS_NewArrayBuffer(js, out, body_len + tag_bytes, free_bytes, NULL, 0);
		}
	}
	return JS_NULL;
}

static JSValue n_pbkdf2(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const uint8_t *p, *s;
	size_t pn = 0, sn = 0;
	uint32_t iter = 0, len = 0;
	uint8_t *out;
	JSValue v = JS_NULL;
	STR(0, alg);

	(void)this;
	p = argc > 1 ? bytes_of(js, argv[1], &pn) : NULL;
	s = argc > 2 ? bytes_of(js, argv[2], &sn) : NULL;
	if (argc > 4 && !JS_ToUint32(js, &iter, argv[3]) &&
	    !JS_ToUint32(js, &len, argv[4]) && len && len <= 65536 &&
	    (out = malloc(len))) {
		if (!pbkdf2(alg, p ? p : (const uint8_t *)"", pn,
		    s ? s : (const uint8_t *)"", sn, iter, out, len))
			v = JS_NewArrayBufferCopy(js, out, len);
		free(out);
	}
	JS_FreeCString(js, alg);
	return v;
}

/* Natives: the 2D canvas (soie/canvas.h). dom.js checks what pages
 * pass and keeps the context's state; these draw. */

/* c2d(el, op, numbers...): one SOIE_CANVAS_* call, its number back */
static JSValue n_c2d(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double buf[32], *a = buf, r;
	int32_t op = 0;
	int i, n = argc > 2 ? argc - 2 : 0;
	NODE(0, el);

	(void)this;
	if (argc < 2 || JS_ToInt32(js, &op, argv[1]))
		return JS_EXCEPTION;
	if (n > 32 && !(a = malloc((size_t)n * sizeof(*a))))
		return JS_ThrowOutOfMemory(js);
	for (i = 0; i < n; i++)
		if (JS_ToFloat64(js, &a[i], argv[2 + i])) {
			if (a != buf)
				free(a);
			return JS_EXCEPTION;
		}
	/* no memory left for its bitmap: the canvases and images that
	 * scripts dropped give theirs back when they are collected */
	if (soie_canvas_starved(el)) {
		JS_RunGC(JS_GetRuntime(js));
		soie_canvas_starved(el);
	}
	r = soie_canvas_op(el, op, a, n);
	if (a != buf)
		free(a);
	return JS_NewFloat64(js, r);
}

/* c2dColor(el, css): r, g, b, a packed in a number (r the high byte),
 * null when css is not a color */
static JSValue n_c2d_color(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	unsigned char q[4];
	int ok;
	NODE(0, el);
	STR(1, css);

	(void)this;
	ok = soie_canvas_color(el, css, q);
	JS_FreeCString(js, css);
	if (!ok)
		return JS_NULL;
	return JS_NewFloat64(js, (double)(((uint32_t)q[0] << 24) |
		((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3]));
}

/* c2dText(el, how, font, text, x, y, max, align, baseline): false when
 * font is no font; how 2 and 4 (measures) give soie_canvas_text()'s
 * numbers */
static JSValue n_c2d_text(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double v[3] = { 0, 0, 0 }, m[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	int32_t how = 0, align = 0, base = 0;
	const char *font, *text;
	size_t len;
	JSValue a;
	int i, r;
	NODE(0, el);

	(void)this;
	if (argc < 4 || JS_ToInt32(js, &how, argv[1]))
		return JS_EXCEPTION;
	for (i = 0; i < 3 && argc > 4 + i; i++)
		if (JS_ToFloat64(js, &v[i], argv[4 + i]))
			return JS_EXCEPTION;
	if (argc > 7)
		JS_ToInt32(js, &align, argv[7]);
	if (argc > 8)
		JS_ToInt32(js, &base, argv[8]);
	if (!(font = JS_ToCString(js, argv[2])))
		return JS_EXCEPTION;
	if (!(text = JS_ToCStringLen(js, &len, argv[3]))) {
		JS_FreeCString(js, font);
		return JS_EXCEPTION;
	}
	r = soie_canvas_text(el, how, font, text, len, v[0], v[1], v[2], align,
		base, how == 2 || how == 4 ? m : NULL);
	JS_FreeCString(js, font);
	JS_FreeCString(js, text);
	if (r < 0)
		return JS_FALSE;
	if (how != 2 && how != 4)
		return JS_TRUE;
	a = JS_NewArray(js);
	for (i = 0; i < 8; i++)
		JS_SetPropertyUint32(js, a, (uint32_t)i, JS_NewFloat64(js, m[i]));
	return a;
}

/* c2dDraw(el, source, sx, sy, sw, sh, dx, dy, dw, dh): false when the
 * source has nothing to draw */
static JSValue n_c2d_draw(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double r[8];
	int i;
	NODE(0, el);
	NODE(1, src);

	(void)this;
	for (i = 0; i < 8; i++)
		if (argc <= 2 + i || JS_ToFloat64(js, &r[i], argv[2 + i]))
			return JS_EXCEPTION;
	return JS_NewBool(js, soie_canvas_draw(el, src, r) == 0);
}

/* c2dSize(source): [width, height] of what it draws as, or null */
static JSValue n_c2d_size(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	JSValue a;
	int w, h;
	NODE(0, el);

	(void)this;
	if (soie_canvas_size(el, &w, &h))
		return JS_NULL;
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewInt32(js, w));
	JS_SetPropertyUint32(js, a, 1, JS_NewInt32(js, h));
	return a;
}

/* c2dPattern(el, which, source, repeat): false when the source has
 * nothing to draw */
static JSValue n_c2d_pattern(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t which = 0, repeat = 3;
	NODE(0, el);
	NODE(2, src);

	(void)this;
	if (JS_ToInt32(js, &which, argv[1]) ||
	    (argc > 3 && JS_ToInt32(js, &repeat, argv[3])))
		return JS_EXCEPTION;
	return JS_NewBool(js, soie_canvas_pattern(el, which, src, repeat) == 0);
}

/* the pixels one getImageData() or ImageData may hold */
#define C2D_PIXELS ((int64_t)64 << 20)

/* c2dGet(el, x, y, w, h): an ArrayBuffer of RGBA, null when the canvas
 * is tainted */
static JSValue n_c2d_get(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t r[4];
	uint8_t *buf;
	size_t size;
	int i;
	NODE(0, el);

	(void)this;
	for (i = 0; i < 4; i++)
		if (argc <= 1 + i || JS_ToInt32(js, &r[i], argv[1 + i]))
			return JS_EXCEPTION;
	if (r[2] <= 0 || r[3] <= 0 || (int64_t)r[2] * r[3] > C2D_PIXELS)
		return JS_ThrowRangeError(js, "too many pixels");
	size = (size_t)r[2] * (size_t)r[3] * 4;
	if (!(buf = calloc(size, 1)))
		return JS_ThrowOutOfMemory(js);
	if (soie_canvas_pixels(el, 0, r[0], r[1], r[2], r[3], buf, NULL)) {
		free(buf);
		return JS_NULL;
	}
	return JS_NewArrayBuffer(js, buf, size, free_bytes, NULL, 0);
}

/* c2dPut(el, buffer, offset, w, h, x, y[, dx, dy, dw, dh]): the w x h
 * RGBA pixels at offset of buffer to x, y, the dirty rect only */
static JSValue n_c2d_put(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	int32_t r[4], d[4];
	int64_t off = 0;
	uint8_t *buf;
	size_t len;
	int i;
	NODE(0, el);

	(void)this;
	/* the numbers first: converting one may run a script, which may
	 * free or move the buffer */
	if (argc < 7 || JS_ToInt64(js, &off, argv[2]))
		return JS_EXCEPTION;
	for (i = 0; i < 4; i++)
		if (JS_ToInt32(js, &r[i], argv[3 + i]))
			return JS_EXCEPTION;
	for (i = 0; i < 4 && argc >= 11; i++)
		if (JS_ToInt32(js, &d[i], argv[7 + i]))
			return JS_EXCEPTION;
	if (!(buf = JS_GetArrayBuffer(js, &len, argv[1])))
		return JS_EXCEPTION;
	if (off < 0 || r[0] <= 0 || r[1] <= 0 ||
	    (int64_t)r[0] * r[1] > C2D_PIXELS || (uint64_t)off > len ||
	    (uint64_t)r[0] * (uint64_t)r[1] * 4 > len - (uint64_t)off)
		return JS_ThrowRangeError(js, "not that many pixels");
	soie_canvas_pixels(el, 1, r[2], r[3], r[0], r[1], buf + off,
		argc >= 11 ? d : NULL);
	return JS_UNDEFINED;
}

/* c2dEncode(el, jpeg, quality): the bitmap as a file's bytes, null
 * when it has none or may not be read */
static JSValue n_c2d_encode(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	double q = -1;
	unsigned char *d;
	size_t len = 0;
	NODE(0, el);

	(void)this;
	if (argc > 2)
		JS_ToFloat64(js, &q, argv[2]);
	d = soie_canvas_encode(el, argc > 1 && JS_ToBool(js, argv[1]) > 0,
		q == q ? q : -1, &len);
	return d ? JS_NewArrayBuffer(js, d, len, free_bytes, NULL, 0) : JS_NULL;
}

/* c2dImage(el, what): an image for canvases to draw, decoded for el:
 * from the answer of an image request (what its id), or from bytes the
 * page has (an ArrayBuffer: a data: or blob: URL's). [width, height],
 * null when it is no image. */
extern void soie_blob_put(const char *url, const void *data, size_t len);
extern void soie_blob_del(const char *url);
extern int soie_blob_get(const char *url, char **buf, size_t *len);

static JSValue n_blob_put(JSContext *ctx, JSValueConst this_val,
	int argc, JSValueConst *argv)
{
	const char *url;
	size_t len = 0;
	const uint8_t *buf;
	(void)this_val;
	if (argc < 2)
		return JS_UNDEFINED;
	url = JS_ToCString(ctx, argv[0]);
	if (!url)
		return JS_UNDEFINED;
	buf = bytes_of(ctx, argv[1], &len);
	if (buf && len > 0)
		soie_blob_put(url, buf, len);
	JS_FreeCString(ctx, url);
	return JS_UNDEFINED;
}

static JSValue n_blob_del(JSContext *ctx, JSValueConst this_val,
	int argc, JSValueConst *argv)
{
	const char *url;
	(void)this_val;
	if (argc < 1)
		return JS_UNDEFINED;
	url = JS_ToCString(ctx, argv[0]);
	if (!url)
		return JS_UNDEFINED;
	soie_blob_del(url);
	JS_FreeCString(ctx, url);
	return JS_UNDEFINED;
}

static JSValue n_c2d_image(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	struct imgres **p, *r = NULL;
	uint8_t *buf;
	size_t len;
	int32_t id;
	int w = 0, h = 0, ok;
	JSValue a;
	NODE(0, el);

	(void)this;
	if (argc > 1 && JS_IsNumber(argv[1])) {
		if (JS_ToInt32(js, &id, argv[1]))
			return JS_EXCEPTION;
		for (p = &c->images; *p && (*p)->id != id; p = &(*p)->next)
			;
		if (!(r = *p))
			return JS_NULL;
		*p = r->next;
		ok = !soie_canvas_image(el, r->data, r->len, r->clean, &w, &h);
		free(r->data);
		free(r);
	} else {
		if (argc < 2 || !(buf = JS_GetArrayBuffer(js, &len, argv[1])))
			return JS_EXCEPTION;
		ok = !soie_canvas_image(el, buf, len, 1, &w, &h);
	}
	if (!ok)
		return JS_NULL;
	a = JS_NewArray(js);
	JS_SetPropertyUint32(js, a, 0, JS_NewInt32(js, w));
	JS_SetPropertyUint32(js, a, 1, JS_NewInt32(js, h));
	return a;
}

/* What a worker tells its page: a log line, or an uncaught error
 * (error) for its error event */
static void wk_log(struct wk *w, int kind, const char *text, int error)
{
	to_page(w, wmsg_text(error ? W_ERROR : W_LOG, kind, text));
}

static JSValue n_blob_get(JSContext *ctx, JSValueConst this_val,
	int argc, JSValueConst *argv)
{
	const char *url;
	char *buf = NULL;
	size_t len = 0;
	JSValue ab;
	(void)this_val;
	if (argc < 1)
		return JS_NULL;
	url = JS_ToCString(ctx, argv[0]);
	if (!url)
		return JS_NULL;
	if (soie_blob_get(url, &buf, &len) != 0 || !buf) {
		JS_FreeCString(ctx, url);
		return JS_NULL;
	}
	JS_FreeCString(ctx, url);
	ab = JS_NewArrayBufferCopy(ctx, (const uint8_t *)buf, len);
	free(buf);
	return ab;
}


/*
 * Persistent & cross-thread IndexedDB, CacheStorage, and BroadcastChannel
 * (zero-dependency pure C99/POSIX, protected by pstore_lock / jobs_lock).
 */
static pthread_mutex_t pstore_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned pstore_cache_writes;
static size_t pstore_cache_dirty_bytes;

#define PSTORE_IDB_MAGIC 0x32444953u   /* "SID2" */
#define PSTORE_CCH_MAGIC 0x48434353u   /* "SCCH" */
#define PSTORE_MAX_REC   (64u << 20)

struct mem_idb_ent {
	char *nkey;
	uint8_t *kbuf, *vbuf;
	size_t klen, vlen;
	struct mem_idb_ent *next;
};

struct mem_idb_store {
	char *name;
	struct mem_idb_ent *ents;
	struct mem_idb_store *next;
};

struct mem_idb_db {
	char *origin, *name, *meta;
	struct mem_idb_store *stores;
	struct mem_idb_db *next;
};

struct mem_cch_ent {
	char *url, *meta;
	uint8_t *body;
	size_t blen;
	unsigned long used;
	struct mem_cch_ent *next;
};

struct mem_cch {
	char *origin, *name;
	struct mem_cch_ent *ents;
	struct mem_cch *next;
};

struct mem_sw_reg {
	char *origin;
	char *json;
	struct mem_sw_reg *next;
};

static struct mem_idb_db *mem_idb_dbs;
static struct mem_cch *mem_caches;
static struct mem_sw_reg *mem_sw_regs;
static size_t mem_cch_bytes;
static unsigned long mem_cch_stamp;

static void pstore_sha256_hex(const void *data, size_t len, char out[65])
{
	static const char hx[] = "0123456789abcdef";
	uint8_t d[64];
	int i;

	memset(d, 0, sizeof(d));
	digest("SHA-256", data ? (const uint8_t *)data : (const uint8_t *)"", len, d);
	for (i = 0; i < 32; i++) {
		out[i * 2] = hx[d[i] >> 4];
		out[i * 2 + 1] = hx[d[i] & 15];
	}
	out[64] = '\0';
}

static void pstore_enc(const char *s, char *out, size_t sz)
{
	size_t n = 0, i, slen = s ? strlen(s) : 0;

	if (!s || !*s) {
		snprintf(out, sz, "_empty");
		return;
	}
	if (slen > 64) {
		char h[65];

		pstore_sha256_hex(s, slen, h);
		for (i = 0; i < 24 && i < slen && n + 40 < sz; i++) {
			unsigned char ch = (unsigned char)s[i];

			out[n++] = (isalnum(ch) || ch == '-' || ch == '.') ?
				(char)ch : '_';
		}
		snprintf(out + n, sz - n, "_%.32s", h);
		return;
	}
	for (i = 0; s[i] && n + 4 < sz; i++) {
		unsigned char ch = (unsigned char)s[i];

		if (isalnum(ch) || ch == '-' || ch == '.')
			out[n++] = (char)ch;
		else
			n += (size_t)snprintf(out + n, sz - n, "_%02X", ch);
	}
	out[n] = '\0';
	if (!strcmp(out, ".") || !strcmp(out, ".."))
		snprintf(out, sz, "_dot%zu", slen);
}

static int pstore_origin_info(const struct sctx *c, char *okey, size_t osz,
	char *base, size_t bsz)
{
	const char *env = getenv("SOIE_STORAGE"), *b;

	if (c->url && !strncasecmp(c->url, "file://", 7)) {
		size_t end = strcspn(c->url, "?#");

		while (end > 7 && c->url[end - 1] != '/')
			end--;
		if (end >= osz)
			snprintf(okey, osz, "file://");
		else {
			memcpy(okey, c->url, end);
			okey[end] = '\0';
		}
	} else {
		snprintf(okey, osz, "%s", c->origin[0] ? c->origin : "null");
	}
	if ((c->host->flags & SOIE_REQ_PRIVATE) || !strcmp(okey, "null") ||
	    (env && !*env)) {
		if (c->host->flags & SOIE_REQ_PRIVATE) {
			char tmp[320];

			snprintf(tmp, sizeof(tmp), "priv:%s", okey);
			snprintf(okey, osz, "%s", tmp);
		}
		base[0] = '\0';
		return 0;
	}
	if (env && *env) {
		snprintf(base, bsz, "%s", env);
	} else if ((b = getenv("XDG_DATA_HOME")) && *b) {
		snprintf(base, bsz, "%s/soie", b);
	} else if ((b = getenv("HOME")) && *b) {
		snprintf(base, bsz, "%s/.local/share/soie", b);
	} else {
		base[0] = '\0';
		return 0;
	}
	return 1;
}

static int pstore_write_atomic(const char *path, const void *buf, size_t len)
{
	char tmp[1600], dir[1600];
	int fd, ok = 0;
	const uint8_t *p = (const uint8_t *)buf;
	size_t off = 0;

	if (strlen(path) + 40 >= sizeof(tmp))
		return 0;
	snprintf(dir, sizeof(dir), "%s", path);
	storage_dirs(dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lx", path,
		(unsigned long)pthread_self());
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return 0;
	ok = 1;
	while (off < len) {
		ssize_t w = write(fd, p + off, len - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			ok = 0;
			break;
		}
		off += (size_t)w;
	}
	if (close(fd) != 0)
		ok = 0;
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
		return 0;
	}
	return 1;
}

static uint8_t *pstore_read_file(const char *path, size_t max_len,
	size_t *out_len)
{
	struct stat st;
	FILE *f;
	uint8_t *buf;
	size_t n;

	*out_len = 0;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
	    (size_t)st.st_size > max_len)
		return NULL;
	n = (size_t)st.st_size;
	f = fopen(path, "rb");
	if (!f)
		return NULL;
	buf = malloc(n + 1);
	if (!buf) {
		fclose(f);
		return NULL;
	}
	if (n > 0 && fread(buf, 1, n, f) != n) {
		free(buf);
		fclose(f);
		return NULL;
	}
	buf[n] = 0;
	fclose(f);
	*out_len = n;
	return buf;
}

static void pstore_rm_rf(const char *dir, int depth)
{
	DIR *d;
	struct dirent *de;
	char sub[1600];

	if (depth > 4 || !(d = opendir(dir)))
		return;
	while ((de = readdir(d))) {
		struct stat st;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(sub))
			continue;
		if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode))
			pstore_rm_rf(sub, depth + 1);
		else
			unlink(sub);
	}
	closedir(d);
	rmdir(dir);
}

static size_t pstore_dir_bytes(const char *dir, int depth)
{
	DIR *d;
	struct dirent *de;
	char sub[1600];
	size_t total = 0;

	if (depth > 4 || !(d = opendir(dir)))
		return 0;
	while ((de = readdir(d))) {
		struct stat st;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(sub))
			continue;
		if (lstat(sub, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode))
			total += pstore_dir_bytes(sub, depth + 1);
		else if (S_ISREG(st.st_mode) && st.st_size > 0)
			total += (size_t)st.st_size;
	}
	closedir(d);
	return total;
}

/* Memory-fallback helpers for Private mode / SOIE_STORAGE="" */
static struct mem_idb_db *mem_idb_find_db(const char *orig, const char *name,
	int create)
{
	struct mem_idb_db *d;

	for (d = mem_idb_dbs; d; d = d->next)
		if (!strcmp(d->origin, orig) && !strcmp(d->name, name))
			return d;
	if (!create)
		return NULL;
	d = calloc(1, sizeof(*d));
	if (!d)
		abort();
	d->origin = strdup(orig);
	d->name = strdup(name);
	d->next = mem_idb_dbs;
	mem_idb_dbs = d;
	return d;
}

static struct mem_idb_store *mem_idb_find_store(struct mem_idb_db *d,
	const char *sname, int create)
{
	struct mem_idb_store *st;

	for (st = d->stores; st; st = st->next)
		if (!strcmp(st->name, sname))
			return st;
	if (!create)
		return NULL;
	st = calloc(1, sizeof(*st));
	if (!st)
		abort();
	st->name = strdup(sname);
	st->next = d->stores;
	d->stores = st;
	return st;
}

static void mem_idb_ent_free(struct mem_idb_ent *e)
{
	free(e->nkey);
	free(e->kbuf);
	free(e->vbuf);
	free(e);
}

static void mem_idb_store_clear(struct mem_idb_store *st)
{
	struct mem_idb_ent *e, *nx;

	for (e = st->ents; e; e = nx) {
		nx = e->next;
		mem_idb_ent_free(e);
	}
	st->ents = NULL;
}

static struct mem_cch *mem_cch_find(const char *orig, const char *name,
	int create)
{
	struct mem_cch *c;

	for (c = mem_caches; c; c = c->next)
		if (!strcmp(c->origin, orig) && !strcmp(c->name, name))
			return c;
	if (!create)
		return NULL;
	c = calloc(1, sizeof(*c));
	if (!c)
		abort();
	c->origin = strdup(orig);
	c->name = strdup(name);
	c->next = mem_caches;
	mem_caches = c;
	return c;
}

static void mem_cch_evict_if_needed(size_t budget)
{
	while (mem_cch_bytes > budget) {
		struct mem_cch *c;
		struct mem_cch_ent **best = NULL, *e;

		for (c = mem_caches; c; c = c->next) {
			struct mem_cch_ent **p;

			for (p = &c->ents; *p; p = &(*p)->next)
				if (!best || (*p)->used < (*best)->used)
					best = p;
		}
		if (!best || !*best)
			break;
		e = *best;
		*best = e->next;
		mem_cch_bytes = mem_cch_bytes > e->blen ? mem_cch_bytes - e->blen : 0;
		free(e->url);
		free(e->meta);
		free(e->body);
		free(e);
	}
}

/* Disk CacheStorage LRU pruning */
struct cfile_ent {
	char path[1600];
	size_t size;
	time_t mtime;
};

static int cfile_cmp(const void *a, const void *b)
{
	const struct cfile_ent *x = a, *y = b;

	return x->mtime < y->mtime ? -1 : x->mtime > y->mtime ? 1 : 0;
}

static size_t pstore_cache_limit(void)
{
	const char *env = getenv("SOIE_CACHE_MAX_MB");
	long mb = (env && *env) ? strtol(env, NULL, 10) : 256;

	if (mb < 16)
		mb = 16;
	if (mb > 2048)
		mb = 2048;
	return (size_t)mb << 20;
}

static void pstore_cache_prune(const char *orig_dir)
{
	size_t limit = pstore_cache_limit(), total = 0;
	struct cfile_ent *v = NULL;
	size_t n = 0, cap = 0, i;
	DIR *od, *cd;
	struct dirent *ode, *cde;
	char cdir[1400], fpath[1600];

	if (!(od = opendir(orig_dir)))
		return;
	while ((ode = readdir(od))) {
		if (ode->d_name[0] == '.')
			continue;
		if (snprintf(cdir, sizeof(cdir), "%s/%s", orig_dir, ode->d_name) >=
		    (int)sizeof(cdir))
			continue;
		if (!(cd = opendir(cdir)))
			continue;
		while ((cde = readdir(cd))) {
			struct stat st;
			size_t nl = strlen(cde->d_name);

			if (nl < 5 || strcmp(cde->d_name + nl - 4, ".bin"))
				continue;
			if (snprintf(fpath, sizeof(fpath), "%s/%s", cdir, cde->d_name) >=
			    (int)sizeof(fpath))
				continue;
			if (stat(fpath, &st) != 0 || !S_ISREG(st.st_mode))
				continue;
			if (n == cap) {
				size_t ncap = cap ? cap * 2 : 64;
				struct cfile_ent *nv = realloc(v, ncap * sizeof(*v));

				if (!nv)
					break;
				v = nv;
				cap = ncap;
			}
			snprintf(v[n].path, sizeof(v[n].path), "%s", fpath);
			v[n].size = (size_t)st.st_size;
			v[n].mtime = st.st_mtime;
			total += v[n].size;
			n++;
		}
		closedir(cd);
	}
	closedir(od);
	if (total > limit && n > 1) {
		size_t target = limit * 4 / 5;

		qsort(v, n, sizeof(*v), cfile_cmp);
		for (i = 0; i < n && total > target; i++) {
			if (unlink(v[i].path) == 0)
				total = total > v[i].size ? total - v[i].size : 0;
		}
	}
	free(v);
}

/* IndexedDB C natives */
static JSValue n_idb_meta_load(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], path[1400];
	int disk;
	uint8_t *buf = NULL;
	size_t len = 0;
	JSValue r = JS_NULL;
	STR(0, db);

	(void)this;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		static struct {
			char path[512];
			time_t mtime;
			off_t size;
			char *data;
			size_t len;
		} mc[32];
		static int mc_next;
		struct stat st;
		int i, hit = -1;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		snprintf(path, sizeof(path), "%s/idb/%s/%s/_meta.json", base, oenc, denc);
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
			for (i = 0; i < 32; i++) {
				if (mc[i].data && !strcmp(mc[i].path, path)) {
					if (mc[i].mtime == st.st_mtime && mc[i].size == st.st_size) {
						len = mc[i].len;
						buf = (uint8_t *)dup_or_null(mc[i].data, len);
					}
					hit = i;
					break;
				}
			}
			if (!buf && (buf = pstore_read_file(path, 8u << 20, &len)) && strlen(path) < sizeof(mc[0].path)) {
				int slot = hit >= 0 ? hit : (mc_next++ & 31);
				free(mc[slot].data);
				snprintf(mc[slot].path, sizeof(mc[slot].path), "%s", path);
				mc[slot].mtime = st.st_mtime;
				mc[slot].size = st.st_size;
				mc[slot].data = dup_or_null((const char *)buf, len);
				mc[slot].len = len;
			}
		} else {
			for (i = 0; i < 32; i++)
				if (mc[i].data && !strcmp(mc[i].path, path)) {
					free(mc[i].data);
					mc[i].data = NULL;
					mc[i].path[0] = '\0';
				}
		}
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);

		if (d && d->meta) {
			len = strlen(d->meta);
			buf = (uint8_t *)strdup(d->meta);
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	if (buf) {
		r = JS_NewStringLen(js, (const char *)buf, len);
		free(buf);
	}
	return r;
}

static JSValue n_idb_meta_save(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], path[1400];
	size_t mlen = 0;
	const char *meta;
	int disk, ok = 0;
	STR(0, db);

	(void)this;
	if (argc < 2 || !(meta = JS_ToCStringLen(js, &mlen, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		snprintf(path, sizeof(path), "%s/idb/%s/%s/_meta.json", base, oenc, denc);
		ok = pstore_write_atomic(path, meta, mlen);
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 1);

		free(d->meta);
		d->meta = dup_or_null(meta, mlen);
		ok = 1;
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, meta);
	return JS_NewBool(js, ok);
}

static JSValue n_idb_delete_db(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], path[1400];
	int disk;
	STR(0, db);

	(void)this;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		snprintf(path, sizeof(path), "%s/idb/%s/%s", base, oenc, denc);
		pstore_rm_rf(path, 0);
	} else {
		struct mem_idb_db **p;

		for (p = &mem_idb_dbs; *p; p = &(*p)->next) {
			if (!strcmp((*p)->origin, okey) && !strcmp((*p)->name, db)) {
				struct mem_idb_db *d = *p;
				struct mem_idb_store *st, *nx;

				*p = d->next;
				for (st = d->stores; st; st = nx) {
					nx = st->next;
					mem_idb_store_clear(st);
					free(st->name);
					free(st);
				}
				free(d->origin);
				free(d->name);
				free(d->meta);
				free(d);
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	return JS_TRUE;
}

static JSValue n_idb_list_dbs(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], dir[1200], mpath[1500];
	char **list = NULL;
	size_t n = 0, cap = 0, i;
	int disk;
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		DIR *d;
		struct dirent *de;

		pstore_enc(okey, oenc, sizeof(oenc));
		snprintf(dir, sizeof(dir), "%s/idb/%s", base, oenc);
		if ((d = opendir(dir))) {
			while ((de = readdir(d))) {
				uint8_t *buf;
				size_t len = 0;

				if (de->d_name[0] == '.')
					continue;
				if (snprintf(mpath, sizeof(mpath), "%s/%s/_meta.json",
				    dir, de->d_name) >= (int)sizeof(mpath))
					continue;
				if ((buf = pstore_read_file(mpath, 4u << 20, &len))) {
					if (n == cap) {
						cap = cap ? cap * 2 : 16;
						list = realloc(list, cap * sizeof(*list));
					}
					if (list)
						list[n++] = (char *)buf;
					else
						free(buf);
				}
			}
			closedir(d);
		}
	} else {
		struct mem_idb_db *d;

		for (d = mem_idb_dbs; d; d = d->next) {
			if (!strcmp(d->origin, okey) && d->meta) {
				if (n == cap) {
					cap = cap ? cap * 2 : 16;
					list = realloc(list, cap * sizeof(*list));
				}
				if (list)
					list[n++] = strdup(d->meta);
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	a = JS_NewArray(js);
	for (i = 0; i < n; i++) {
		JS_SetPropertyUint32(js, a, (uint32_t)i, JS_NewString(js, list[i]));
		free(list[i]);
	}
	free(list);
	return a;
}

static uint8_t *js_ser_val(JSContext *js, JSValueConst v, size_t *len)
{
	uint8_t *b = JS_WriteObject(js, len, v, JS_WRITE_OBJ_REFERENCE);

	if (!b) {
		JS_FreeValue(js, JS_GetException(js));
		JS_RunGC(JS_GetRuntime(js));
		b = JS_WriteObject(js, len, v, JS_WRITE_OBJ_REFERENCE);
	}
	return b;
}

/* idbPut(db, store, normKey, keyVal, valVal, overwrite) -> 1 ok, 0 exists, -1 err */
static JSValue n_idb_put(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], kh[65], path[1600];
	const char *db, *store, *nkey;
	size_t nklen = 0, klen = 0, vlen = 0;
	uint8_t *kb = NULL, *vb = NULL, *rec = NULL;
	int overwrite, disk, res = -1;

	(void)this;
	if (argc < 6)
		return JS_NewInt32(js, -1);
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	if (!(nkey = JS_ToCStringLen(js, &nklen, argv[2]))) {
		JS_FreeCString(js, db);
		JS_FreeCString(js, store);
		return JS_EXCEPTION;
	}
	overwrite = JS_ToBool(js, argv[5]);
	kb = js_ser_val(js, argv[3], &klen);
	vb = kb ? js_ser_val(js, argv[4], &vlen) : NULL;
	if (!kb || !vb || nklen + klen + vlen + 16 > PSTORE_MAX_REC) {
		if (kb) js_free(js, kb);
		if (vb) js_free(js, vb);
		JS_FreeCString(js, db);
		JS_FreeCString(js, store);
		JS_FreeCString(js, nkey);
		return JS_NewInt32(js, -1);
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	if (disk) {
		uint32_t hdr[4] = { PSTORE_IDB_MAGIC, (uint32_t)nklen,
			(uint32_t)klen, (uint32_t)vlen };
		size_t total = 16 + nklen + klen + vlen;

		rec = malloc(total);
		if (rec) {
			memcpy(rec, hdr, 16);
			memcpy(rec + 16, nkey, nklen);
			memcpy(rec + 16 + nklen, kb, klen);
			memcpy(rec + 16 + nklen + klen, vb, vlen);
		}
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		pstore_sha256_hex(nkey, nklen, kh);
		snprintf(path, sizeof(path), "%s/idb/%s/%s/%s/%s.bin",
			base, oenc, denc, senc, kh);
		pthread_mutex_lock(&pstore_lock);
		if (!overwrite && access(path, F_OK) == 0) {
			res = 0;
		} else if (rec && pstore_write_atomic(path, rec, total)) {
			res = 1;
		}
		pthread_mutex_unlock(&pstore_lock);
		free(rec);
	} else {
		struct mem_idb_db *d;
		struct mem_idb_store *st;
		struct mem_idb_ent *e;

		pthread_mutex_lock(&pstore_lock);
		d = mem_idb_find_db(okey, db, 1);
		st = mem_idb_find_store(d, store, 1);
		for (e = st->ents; e; e = e->next)
			if (!strcmp(e->nkey, nkey))
				break;
		if (e && !overwrite) {
			res = 0;
		} else {
			if (!e) {
				e = calloc(1, sizeof(*e));
				e->nkey = dup_or_null(nkey, nklen);
				e->next = st->ents;
				st->ents = e;
			} else {
				free(e->kbuf);
				free(e->vbuf);
			}
			e->kbuf = malloc(klen ? klen : 1);
			e->vbuf = malloc(vlen ? vlen : 1);
			if (klen) memcpy(e->kbuf, kb, klen);
			if (vlen) memcpy(e->vbuf, vb, vlen);
			e->klen = klen;
			e->vlen = vlen;
			res = 1;
		}
		pthread_mutex_unlock(&pstore_lock);
	}
	js_free(js, kb);
	js_free(js, vb);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	JS_FreeCString(js, nkey);
	return JS_NewInt32(js, res);
}

/* idbGet(db, store, normKey) -> [keyVal, valVal] or null */
static JSValue n_idb_get(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], kh[65], path[1600];
	const char *db, *store, *nkey;
	size_t nklen = 0, klen = 0, vlen = 0;
	uint8_t *kb = NULL, *vb = NULL;
	int disk, found = 0;

	(void)this;
	if (argc < 3)
		return JS_NULL;
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	if (!(nkey = JS_ToCStringLen(js, &nklen, argv[2]))) {
		JS_FreeCString(js, db);
		JS_FreeCString(js, store);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		uint8_t *raw;
		size_t rlen = 0;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		pstore_sha256_hex(nkey, nklen, kh);
		snprintf(path, sizeof(path), "%s/idb/%s/%s/%s/%s.bin",
			base, oenc, denc, senc, kh);
		if ((raw = pstore_read_file(path, PSTORE_MAX_REC, &rlen)) && rlen >= 16) {
			uint32_t hdr[4];

			memcpy(hdr, raw, 16);
			if (hdr[0] == PSTORE_IDB_MAGIC &&
			    16u + (size_t)hdr[1] + (size_t)hdr[2] + (size_t)hdr[3] == rlen) {
				klen = hdr[2];
				vlen = hdr[3];
				kb = malloc(klen ? klen : 1);
				vb = malloc(vlen ? vlen : 1);
				if (kb && vb) {
					if (klen) memcpy(kb, raw + 16 + hdr[1], klen);
					if (vlen) memcpy(vb, raw + 16 + hdr[1] + klen, vlen);
					found = 1;
				}
			}
		}
		free(raw);
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);
		struct mem_idb_store *st = d ? mem_idb_find_store(d, store, 0) : NULL;
		struct mem_idb_ent *e;

		for (e = st ? st->ents : NULL; e; e = e->next) {
			if (!strcmp(e->nkey, nkey)) {
				klen = e->klen;
				vlen = e->vlen;
				kb = malloc(klen ? klen : 1);
				vb = malloc(vlen ? vlen : 1);
				if (kb && vb) {
					if (klen) memcpy(kb, e->kbuf, klen);
					if (vlen) memcpy(vb, e->vbuf, vlen);
					found = 1;
				}
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	JS_FreeCString(js, nkey);
	if (!found) {
		free(kb);
		free(vb);
		return JS_NULL;
	}
	{
		JSValue kv = JS_ReadObject(js, kb, klen, JS_READ_OBJ_REFERENCE);
		JSValue vv = JS_IsException(kv) ? JS_UNDEFINED :
			JS_ReadObject(js, vb, vlen, JS_READ_OBJ_REFERENCE);
		JSValue a;

		free(kb);
		free(vb);
		if (JS_IsException(kv) || JS_IsException(vv)) {
			if (JS_IsException(kv)) JS_FreeValue(js, JS_GetException(js));
			else JS_FreeValue(js, kv);
			if (JS_IsException(vv)) JS_FreeValue(js, JS_GetException(js));
			else JS_FreeValue(js, vv);
			return JS_NULL;
		}
		a = JS_NewArray(js);
		JS_SetPropertyUint32(js, a, 0, kv);
		JS_SetPropertyUint32(js, a, 1, vv);
		return a;
	}
}

/* idbDel(db, store, normKey) */
static JSValue n_idb_del(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], kh[65], path[1600];
	const char *db, *store, *nkey;
	size_t nklen = 0;
	int disk;

	(void)this;
	if (argc < 3)
		return JS_FALSE;
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	if (!(nkey = JS_ToCStringLen(js, &nklen, argv[2]))) {
		JS_FreeCString(js, db);
		JS_FreeCString(js, store);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		pstore_sha256_hex(nkey, nklen, kh);
		snprintf(path, sizeof(path), "%s/idb/%s/%s/%s/%s.bin",
			base, oenc, denc, senc, kh);
		unlink(path);
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);
		struct mem_idb_store *st = d ? mem_idb_find_store(d, store, 0) : NULL;
		struct mem_idb_ent **p;

		for (p = st ? &st->ents : NULL; p && *p; p = &(*p)->next) {
			if (!strcmp((*p)->nkey, nkey)) {
				struct mem_idb_ent *e = *p;

				*p = e->next;
				mem_idb_ent_free(e);
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	JS_FreeCString(js, nkey);
	return JS_TRUE;
}

/* idbClear(db, store) */
static JSValue n_idb_clear(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], dir[1500];
	const char *db, *store;
	int disk;

	(void)this;
	if (argc < 2)
		return JS_FALSE;
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		snprintf(dir, sizeof(dir), "%s/idb/%s/%s/%s", base, oenc, denc, senc);
		pstore_rm_rf(dir, 0);
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);
		struct mem_idb_store *st = d ? mem_idb_find_store(d, store, 0) : NULL;

		if (st)
			mem_idb_store_clear(st);
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	return JS_TRUE;
}

/* idbCount(db, store) */
static JSValue n_idb_count(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], dir[1500];
	const char *db, *store;
	int disk, cnt = 0;

	(void)this;
	if (argc < 2)
		return JS_NewInt32(js, 0);
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		DIR *d;
		struct dirent *de;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		snprintf(dir, sizeof(dir), "%s/idb/%s/%s/%s", base, oenc, denc, senc);
		if ((d = opendir(dir))) {
			while ((de = readdir(d))) {
				size_t nl = strlen(de->d_name);

				if (nl >= 5 && !strcmp(de->d_name + nl - 4, ".bin"))
					cnt++;
			}
			closedir(d);
		}
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);
		struct mem_idb_store *st = d ? mem_idb_find_store(d, store, 0) : NULL;
		struct mem_idb_ent *e;

		for (e = st ? st->ents : NULL; e; e = e->next)
			cnt++;
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	return JS_NewInt32(js, cnt);
}

struct idb_row {
	char *nkey;
	size_t nklen;
	uint8_t *kbuf, *vbuf;
	size_t klen, vlen;
};

/* idbAll(db, store, keysOnly) -> [[normKey, keyVal, valVal?], ...] */
static JSValue n_idb_all(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], denc[128], senc[128], dir[1500], fpath[1700];
	const char *db, *store;
	int keys_only, disk;
	struct idb_row *rows = NULL;
	size_t n = 0, cap = 0, i;
	JSValue arr;

	(void)this;
	if (argc < 2)
		return JS_NewArray(js);
	if (!(db = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(store = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, db);
		return JS_EXCEPTION;
	}
	keys_only = argc > 2 && JS_ToBool(js, argv[2]);
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		DIR *d;
		struct dirent *de;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(db, denc, sizeof(denc));
		pstore_enc(store, senc, sizeof(senc));
		snprintf(dir, sizeof(dir), "%s/idb/%s/%s/%s", base, oenc, denc, senc);
		if ((d = opendir(dir))) {
			while ((de = readdir(d))) {
				size_t nl = strlen(de->d_name), rlen = 0;
				uint8_t *raw;

				if (nl < 5 || strcmp(de->d_name + nl - 4, ".bin"))
					continue;
				if (snprintf(fpath, sizeof(fpath), "%s/%s", dir, de->d_name) >=
				    (int)sizeof(fpath))
					continue;
				if (!(raw = pstore_read_file(fpath, PSTORE_MAX_REC, &rlen)))
					continue;
				if (rlen >= 16) {
					uint32_t hdr[4];

					memcpy(hdr, raw, 16);
					if (hdr[0] == PSTORE_IDB_MAGIC &&
					    16u + (size_t)hdr[1] + (size_t)hdr[2] + (size_t)hdr[3] == rlen) {
						if (n == cap) {
							size_t ncap = cap ? cap * 2 : 32;
							struct idb_row *nr = realloc(rows, ncap * sizeof(*rows));

							if (!nr) {
								free(raw);
								break;
							}
							rows = nr;
							cap = ncap;
						}
						rows[n].nkey = dup_or_null((const char *)(raw + 16), hdr[1]);
						rows[n].nklen = hdr[1];
						rows[n].klen = hdr[2];
						rows[n].kbuf = malloc(hdr[2] ? hdr[2] : 1);
						if (hdr[2]) memcpy(rows[n].kbuf, raw + 16 + hdr[1], hdr[2]);
						if (!keys_only) {
							rows[n].vlen = hdr[3];
							rows[n].vbuf = malloc(hdr[3] ? hdr[3] : 1);
							if (hdr[3]) memcpy(rows[n].vbuf, raw + 16 + hdr[1] + hdr[2], hdr[3]);
						} else {
							rows[n].vlen = 0;
							rows[n].vbuf = NULL;
						}
						n++;
					}
				}
				free(raw);
			}
			closedir(d);
		}
	} else {
		struct mem_idb_db *d = mem_idb_find_db(okey, db, 0);
		struct mem_idb_store *st = d ? mem_idb_find_store(d, store, 0) : NULL;
		struct mem_idb_ent *e;

		for (e = st ? st->ents : NULL; e; e = e->next) {
			if (n == cap) {
				size_t ncap = cap ? cap * 2 : 32;
				struct idb_row *nr = realloc(rows, ncap * sizeof(*rows));

				if (!nr)
					break;
				rows = nr;
				cap = ncap;
			}
			rows[n].nklen = strlen(e->nkey);
			rows[n].nkey = dup_or_null(e->nkey, rows[n].nklen);
			rows[n].klen = e->klen;
			rows[n].kbuf = malloc(e->klen ? e->klen : 1);
			if (e->klen) memcpy(rows[n].kbuf, e->kbuf, e->klen);
			if (!keys_only) {
				rows[n].vlen = e->vlen;
				rows[n].vbuf = malloc(e->vlen ? e->vlen : 1);
				if (e->vlen) memcpy(rows[n].vbuf, e->vbuf, e->vlen);
			} else {
				rows[n].vlen = 0;
				rows[n].vbuf = NULL;
			}
			n++;
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, db);
	JS_FreeCString(js, store);
	arr = JS_NewArray(js);
	{
		uint32_t out_i = 0;

		for (i = 0; i < n; i++) {
			JSValue kv = JS_ReadObject(js, rows[i].kbuf, rows[i].klen,
				JS_READ_OBJ_REFERENCE);
			JSValue vv = JS_UNDEFINED;
			int ok = !JS_IsException(kv);

			if (!ok) {
				JS_FreeValue(js, JS_GetException(js));
			} else if (!keys_only) {
				vv = JS_ReadObject(js, rows[i].vbuf, rows[i].vlen,
					JS_READ_OBJ_REFERENCE);
				if (JS_IsException(vv)) {
					JS_FreeValue(js, JS_GetException(js));
					JS_FreeValue(js, kv);
					ok = 0;
				}
			}
			if (ok) {
				JSValue item = JS_NewArray(js);

				JS_SetPropertyUint32(js, item, 0,
					JS_NewStringLen(js, rows[i].nkey, rows[i].nklen));
				JS_SetPropertyUint32(js, item, 1, kv);
				if (!keys_only)
					JS_SetPropertyUint32(js, item, 2, vv);
				JS_SetPropertyUint32(js, arr, out_i++, item);
			}
			free(rows[i].nkey);
			free(rows[i].kbuf);
			free(rows[i].vbuf);
		}
	}
	free(rows);
	return arr;
}

/* CacheStorage C natives (independent of blob: store, zero spurious repaints) */
static JSValue n_cache_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], npath[1500];
	int disk;
	STR(0, cname);

	(void)this;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(cname, cenc, sizeof(cenc));
		snprintf(npath, sizeof(npath), "%s/caches/%s/%s/_name.txt",
			base, oenc, cenc);
		if (access(npath, F_OK) != 0)
			pstore_write_atomic(npath, cname, strlen(cname));
	} else {
		mem_cch_find(okey, cname, 1);
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, cname);
	return JS_TRUE;
}

static JSValue n_cache_put(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], uh[65];
	char npath[1500], fpath[1600], odir[1200];
	const char *cname, *url, *meta;
	size_t mlen = 0, blen = 0;
	const uint8_t *body = NULL;
	int disk, ok = 0;

	(void)this;
	if (argc < 4)
		return JS_FALSE;
	if (!(cname = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(url = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, cname);
		return JS_EXCEPTION;
	}
	if (!(meta = JS_ToCStringLen(js, &mlen, argv[2]))) {
		JS_FreeCString(js, cname);
		JS_FreeCString(js, url);
		return JS_EXCEPTION;
	}
	body = bytes_of(js, argv[3], &blen);
	if (blen > PSTORE_MAX_REC) {
		JS_FreeCString(js, cname);
		JS_FreeCString(js, url);
		JS_FreeCString(js, meta);
		return JS_FALSE;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	if (disk) {
		uint32_t hdr[4] = { PSTORE_CCH_MAGIC, (uint32_t)mlen,
			(uint32_t)(blen & 0xffffffffu),
			(uint32_t)((uint64_t)blen >> 32) };
		size_t total = 16 + mlen + blen;
		uint8_t *buf = malloc(total);

		if (buf) {
			memcpy(buf, hdr, 16);
			memcpy(buf + 16, meta, mlen);
			if (blen && body)
				memcpy(buf + 16 + mlen, body, blen);
			pstore_enc(okey, oenc, sizeof(oenc));
			pstore_enc(cname, cenc, sizeof(cenc));
			pstore_sha256_hex(url, strlen(url), uh);
			snprintf(odir, sizeof(odir), "%s/caches/%s", base, oenc);
			snprintf(npath, sizeof(npath), "%s/%s/_name.txt", odir, cenc);
			snprintf(fpath, sizeof(fpath), "%s/%s/%s.bin", odir, cenc, uh);
			pthread_mutex_lock(&pstore_lock);
			if (access(npath, F_OK) != 0)
				pstore_write_atomic(npath, cname, strlen(cname));
			ok = pstore_write_atomic(fpath, buf, total);
			if (ok) {
				pstore_cache_dirty_bytes += total;
				if (pstore_cache_dirty_bytes >= (16u << 20) || (++pstore_cache_writes % 256u) == 0) {
					pstore_cache_dirty_bytes = 0;
					pstore_cache_prune(odir);
				}
			}
			pthread_mutex_unlock(&pstore_lock);
			free(buf);
		}
	} else {
		struct mem_cch *mc;
		struct mem_cch_ent *e;

		pthread_mutex_lock(&pstore_lock);
		mc = mem_cch_find(okey, cname, 1);
		for (e = mc->ents; e; e = e->next)
			if (!strcmp(e->url, url))
				break;
		if (!e) {
			e = calloc(1, sizeof(*e));
			e->url = strdup(url);
			e->next = mc->ents;
			mc->ents = e;
		} else {
			mem_cch_bytes = mem_cch_bytes > e->blen ? mem_cch_bytes - e->blen : 0;
			free(e->meta);
			free(e->body);
		}
		e->meta = dup_or_null(meta, mlen);
		e->body = malloc(blen ? blen : 1);
		if (blen && body)
			memcpy(e->body, body, blen);
		e->blen = blen;
		e->used = ++mem_cch_stamp;
		mem_cch_bytes += blen;
		mem_cch_evict_if_needed(64u << 20);
		ok = 1;
		pthread_mutex_unlock(&pstore_lock);
	}
	JS_FreeCString(js, cname);
	JS_FreeCString(js, url);
	JS_FreeCString(js, meta);
	return JS_NewBool(js, ok);
}

static JSValue n_cache_get(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], uh[65], fpath[1600];
	const char *cname, *url;
	char *meta = NULL;
	size_t mlen = 0, blen = 0;
	uint8_t *body = NULL;
	int disk, found = 0;

	(void)this;
	if (argc < 2)
		return JS_NULL;
	if (!(cname = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(url = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, cname);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		uint8_t *raw;
		size_t rlen = 0;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(cname, cenc, sizeof(cenc));
		pstore_sha256_hex(url, strlen(url), uh);
		snprintf(fpath, sizeof(fpath), "%s/caches/%s/%s/%s.bin",
			base, oenc, cenc, uh);
		if ((raw = pstore_read_file(fpath, PSTORE_MAX_REC + (1u << 20), &rlen)) &&
		    rlen >= 16) {
			uint32_t hdr[4];
			uint64_t bsz;

			memcpy(hdr, raw, 16);
			bsz = (uint64_t)hdr[2] | ((uint64_t)hdr[3] << 32);
			if (hdr[0] == PSTORE_CCH_MAGIC &&
			    16u + (uint64_t)hdr[1] + bsz == (uint64_t)rlen) {
				mlen = hdr[1];
				blen = (size_t)bsz;
				meta = dup_or_null((const char *)(raw + 16), mlen);
				body = malloc(blen ? blen : 1);
				if (meta && body) {
					if (blen)
						memcpy(body, raw + 16 + mlen, blen);
					found = 1;
				}
				utimensat(AT_FDCWD, fpath, NULL, 0);
			}
		}
		free(raw);
	} else {
		struct mem_cch *mc = mem_cch_find(okey, cname, 0);
		struct mem_cch_ent *e;

		for (e = mc ? mc->ents : NULL; e; e = e->next) {
			if (!strcmp(e->url, url)) {
				mlen = strlen(e->meta);
				blen = e->blen;
				meta = dup_or_null(e->meta, mlen);
				body = malloc(blen ? blen : 1);
				if (meta && body) {
					if (blen)
						memcpy(body, e->body, blen);
					e->used = ++mem_cch_stamp;
					found = 1;
				}
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, cname);
	JS_FreeCString(js, url);
	if (!found) {
		free(meta);
		free(body);
		return JS_NULL;
	}
	{
		JSValue o = JS_NewObject(js);

		JS_SetPropertyStr(js, o, "meta", JS_NewStringLen(js, meta, mlen));
		JS_SetPropertyStr(js, o, "body", JS_NewArrayBuffer(js, body, blen,
			free_bytes, NULL, 0));
		free(meta);
		return o;
	}
}

static JSValue n_cache_del(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], uh[65], fpath[1600];
	const char *cname, *url;
	int disk, had = 0;

	(void)this;
	if (argc < 2)
		return JS_FALSE;
	if (!(cname = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	if (!(url = JS_ToCString(js, argv[1]))) {
		JS_FreeCString(js, cname);
		return JS_EXCEPTION;
	}
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(cname, cenc, sizeof(cenc));
		pstore_sha256_hex(url, strlen(url), uh);
		snprintf(fpath, sizeof(fpath), "%s/caches/%s/%s/%s.bin",
			base, oenc, cenc, uh);
		had = (unlink(fpath) == 0);
	} else {
		struct mem_cch *mc = mem_cch_find(okey, cname, 0);
		struct mem_cch_ent **p;

		for (p = mc ? &mc->ents : NULL; p && *p; p = &(*p)->next) {
			if (!strcmp((*p)->url, url)) {
				struct mem_cch_ent *e = *p;

				*p = e->next;
				mem_cch_bytes = mem_cch_bytes > e->blen ? mem_cch_bytes - e->blen : 0;
				free(e->url);
				free(e->meta);
				free(e->body);
				free(e);
				had = 1;
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, cname);
	JS_FreeCString(js, url);
	return JS_NewBool(js, had);
}

/* cacheScan(cacheName) -> array of metadata JSON strings (skips large bodies!) */
static JSValue n_cache_scan(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], dir[1500], fpath[1700];
	char **metas = NULL;
	size_t n = 0, cap = 0, i;
	int disk;
	JSValue a;
	STR(0, cname);

	(void)this;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		DIR *d;
		struct dirent *de;

		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(cname, cenc, sizeof(cenc));
		snprintf(dir, sizeof(dir), "%s/caches/%s/%s", base, oenc, cenc);
		if ((d = opendir(dir))) {
			while ((de = readdir(d))) {
				size_t nl = strlen(de->d_name);
				FILE *f;
				uint32_t hdr[4];

				if (nl < 5 || strcmp(de->d_name + nl - 4, ".bin"))
					continue;
				if (snprintf(fpath, sizeof(fpath), "%s/%s", dir, de->d_name) >=
				    (int)sizeof(fpath))
					continue;
				if (!(f = fopen(fpath, "rb")))
					continue;
				if (fread(hdr, 1, 16, f) == 16 && hdr[0] == PSTORE_CCH_MAGIC &&
				    hdr[1] > 0 && hdr[1] < (1u << 20)) {
					char *m = malloc((size_t)hdr[1] + 1);

					if (m && fread(m, 1, hdr[1], f) == hdr[1]) {
						m[hdr[1]] = '\0';
						if (n == cap) {
							cap = cap ? cap * 2 : 32;
							metas = realloc(metas, cap * sizeof(*metas));
						}
						if (metas)
							metas[n++] = m;
						else
							free(m);
					} else {
						free(m);
					}
				}
				fclose(f);
			}
			closedir(d);
		}
	} else {
		struct mem_cch *mc = mem_cch_find(okey, cname, 0);
		struct mem_cch_ent *e;

		for (e = mc ? mc->ents : NULL; e; e = e->next) {
			if (n == cap) {
				cap = cap ? cap * 2 : 32;
				metas = realloc(metas, cap * sizeof(*metas));
			}
			if (metas)
				metas[n++] = strdup(e->meta);
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, cname);
	a = JS_NewArray(js);
	for (i = 0; i < n; i++) {
		JS_SetPropertyUint32(js, a, (uint32_t)i, JS_NewString(js, metas[i]));
		free(metas[i]);
	}
	free(metas);
	return a;
}

static JSValue n_cache_names(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], dir[1300], npath[1600];
	char **names = NULL;
	size_t n = 0, cap = 0, i;
	int disk;
	JSValue a;

	(void)this;
	(void)argc;
	(void)argv;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		DIR *d;
		struct dirent *de;

		pstore_enc(okey, oenc, sizeof(oenc));
		snprintf(dir, sizeof(dir), "%s/caches/%s", base, oenc);
		if ((d = opendir(dir))) {
			while ((de = readdir(d))) {
				uint8_t *buf;
				size_t len = 0;

				if (de->d_name[0] == '.')
					continue;
				if (snprintf(npath, sizeof(npath), "%s/%s/_name.txt",
				    dir, de->d_name) >= (int)sizeof(npath))
					continue;
				if ((buf = pstore_read_file(npath, 4096, &len))) {
					if (n == cap) {
						cap = cap ? cap * 2 : 16;
						names = realloc(names, cap * sizeof(*names));
					}
					if (names)
						names[n++] = (char *)buf;
					else
						free(buf);
				}
			}
			closedir(d);
		}
	} else {
		struct mem_cch *mc;

		for (mc = mem_caches; mc; mc = mc->next) {
			if (!strcmp(mc->origin, okey)) {
				if (n == cap) {
					cap = cap ? cap * 2 : 16;
					names = realloc(names, cap * sizeof(*names));
				}
				if (names)
					names[n++] = strdup(mc->name);
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	a = JS_NewArray(js);
	for (i = 0; i < n; i++) {
		JS_SetPropertyUint32(js, a, (uint32_t)i, JS_NewString(js, names[i]));
		free(names[i]);
	}
	free(names);
	return a;
}

static JSValue n_cache_drop(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], cenc[128], dir[1500];
	int disk, had = 0;
	STR(0, cname);

	(void)this;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		pstore_enc(cname, cenc, sizeof(cenc));
		snprintf(dir, sizeof(dir), "%s/caches/%s/%s", base, oenc, cenc);
		had = (access(dir, F_OK) == 0);
		if (had)
			pstore_rm_rf(dir, 0);
	} else {
		struct mem_cch **p;

		for (p = &mem_caches; *p; p = &(*p)->next) {
			if (!strcmp((*p)->origin, okey) && !strcmp((*p)->name, cname)) {
				struct mem_cch *mc = *p;
				struct mem_cch_ent *e, *nx;

				*p = mc->next;
				for (e = mc->ents; e; e = nx) {
					nx = e->next;
					mem_cch_bytes = mem_cch_bytes > e->blen ?
						mem_cch_bytes - e->blen : 0;
					free(e->url);
					free(e->meta);
					free(e->body);
					free(e);
				}
				free(mc->origin);
				free(mc->name);
				free(mc);
				had = 1;
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, cname);
	return JS_NewBool(js, had);
}

static JSValue n_storage_estimate(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], dir[1300];
	size_t usage = 0, quota = 512u << 20;
	int disk;
	JSValue o;

	(void)this;
	(void)argc;
	(void)argv;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		snprintf(dir, sizeof(dir), "%s/idb/%s", base, oenc);
		usage += pstore_dir_bytes(dir, 0);
		snprintf(dir, sizeof(dir), "%s/caches/%s", base, oenc);
		usage += pstore_dir_bytes(dir, 0);
	} else {
		usage = mem_cch_bytes;
	}
	pthread_mutex_unlock(&pstore_lock);
	o = JS_NewObject(js);
	JS_SetPropertyStr(js, o, "usage", JS_NewFloat64(js, (double)usage));
	JS_SetPropertyStr(js, o, "quota", JS_NewFloat64(js, (double)quota));
	return o;
}

/* Persistent ServiceWorker registrations (disk via pstore, or RAM in Private mode) */
static JSValue n_sw_regs_load(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], path[1400];
	uint8_t *buf = NULL;
	size_t len = 0;
	int disk;
	JSValue r = JS_NULL;

	(void)this;
	(void)argc;
	(void)argv;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		snprintf(path, sizeof(path), "%s/sw/%s/regs.json", base, oenc);
		buf = pstore_read_file(path, 2u << 20, &len);
	} else {
		struct mem_sw_reg *e;
		for (e = mem_sw_regs; e; e = e->next) {
			if (!strcmp(e->origin, okey) && e->json) {
				len = strlen(e->json);
				buf = (uint8_t *)strdup(e->json);
				break;
			}
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	if (buf) {
		r = JS_NewStringLen(js, (const char *)buf, len);
		free(buf);
	}
	return r;
}

static JSValue n_sw_regs_save(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	char okey[320], base[512], oenc[128], path[1400];
	const char *json;
	size_t jlen = 0;
	int disk, ok = 0;

	(void)this;
	if (argc < 1 || !(json = JS_ToCStringLen(js, &jlen, argv[0])))
		return JS_EXCEPTION;
	disk = pstore_origin_info(c, okey, sizeof(okey), base, sizeof(base));
	pthread_mutex_lock(&pstore_lock);
	if (disk) {
		pstore_enc(okey, oenc, sizeof(oenc));
		snprintf(path, sizeof(path), "%s/sw/%s/regs.json", base, oenc);
		ok = pstore_write_atomic(path, json, jlen);
	} else {
		struct mem_sw_reg *e;
		for (e = mem_sw_regs; e; e = e->next)
			if (!strcmp(e->origin, okey))
				break;
		if (!e) {
			e = calloc(1, sizeof(*e));
			if (e) {
				e->origin = strdup(okey);
				e->next = mem_sw_regs;
				mem_sw_regs = e;
			}
		}
		if (e) {
			free(e->json);
			e->json = dup_or_null(json, jlen);
			ok = 1;
		}
	}
	pthread_mutex_unlock(&pstore_lock);
	JS_FreeCString(js, json);
	return JS_NewBool(js, ok);
}

/* C-to-ServiceWorker fetch bridge (for <video>/<audio> Range & <img> loaders) */
typedef int (*soie_sw_fetch_fn)(const char *url, const char *method,
	const char *headers, int *out_status, char **out_headers,
	char **out_body, size_t *out_len);
typedef void (*soie_sw_cancel_fn)(const char *url);
extern void soie_sw_set_hooks(soie_sw_fetch_fn fetch_fn,
	soie_sw_cancel_fn cancel_fn);

static unsigned int sw_c_req_seq;

static void sw_c_req_free(struct sw_c_req *r)
{
	if (!r)
		return;
	pthread_cond_destroy(&r->cond);
	free(r->url);
	free(r->method);
	free(r->headers);
	free(r->res_headers);
	free(r->res_body);
	free(r);
}

static JSValue n_sw_scope_set(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const char *sc = NULL;

	(void)this;
	if (c->self)
		return JS_UNDEFINED;
	if (argc > 0 && JS_IsString(argv[0]))
		sc = JS_ToCString(js, argv[0]);
	pthread_mutex_lock(&jobs_lock);
	snprintf(c->sw_scope, sizeof(c->sw_scope), "%s", sc ? sc : "");
	pthread_mutex_unlock(&jobs_lock);
	if (sc)
		JS_FreeCString(js, sc);
	return JS_UNDEFINED;
}

static JSValue n_sw_c_res(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t id = 0;
	int32_t status = 200;
	int handled = 0;
	const char *hdrs = NULL;
	uint8_t *ab = NULL;
	size_t blen = 0;
	struct sw_c_req **pp, *r = NULL;

	(void)this;
	if (argc < 2 || JS_ToUint32(js, &id, argv[0]))
		return JS_UNDEFINED;
	handled = JS_ToBool(js, argv[1]) > 0;
	if (handled && argc > 2)
		JS_ToInt32(js, &status, argv[2]);
	if (handled && argc > 3 && JS_IsString(argv[3]))
		hdrs = JS_ToCString(js, argv[3]);
	if (handled && argc > 4 && !JS_IsNull(argv[4]) && !JS_IsUndefined(argv[4])) {
		ab = JS_GetArrayBuffer(js, &blen, argv[4]);
		if (!ab) {
			size_t bo = 0, bl = 0, bpe = 0;
			JSValue tb = JS_GetTypedArrayBuffer(js, argv[4], &bo, &bl, &bpe);
			if (!JS_IsException(tb)) {
				size_t full = 0;
				uint8_t *raw = JS_GetArrayBuffer(js, &full, tb);
				if (raw && bo + bl <= full) {
					ab = raw + bo;
					blen = bl;
				}
				JS_FreeValue(js, tb);
			} else {
				JS_FreeValue(js, JS_GetException(js));
			}
		}
	}

	pthread_mutex_lock(&jobs_lock);
	for (pp = &c->sw_inflight; *pp; pp = &(*pp)->next) {
		if ((*pp)->id == id) {
			r = *pp;
			*pp = r->next;
			r->next = NULL;
			break;
		}
	}
	if (r) {
		if (r->orphaned) {
			pthread_mutex_unlock(&jobs_lock);
			if (hdrs)
				JS_FreeCString(js, hdrs);
			sw_c_req_free(r);
			return JS_UNDEFINED;
		}
		r->handled = handled;
		r->status = status > 0 ? status : 200;
		if (handled) {
			r->res_headers = strdup(hdrs ? hdrs : "");
			r->res_body = malloc(blen + 1);
			if (r->res_body) {
				if (blen && ab)
					memcpy(r->res_body, ab, blen);
				r->res_body[blen] = '\0';
				r->res_len = blen;
			} else {
				r->handled = 0;
			}
		}
		r->done = 1;
		pthread_cond_signal(&r->cond);
	}
	pthread_mutex_unlock(&jobs_lock);
	if (hdrs)
		JS_FreeCString(js, hdrs);
	return JS_UNDEFINED;
}

static void deliver_sw_reqs(struct sctx *c)
{
	if (!c || c->self || JS_IsUndefined(c->swcreq))
		return;
	for (;;) {
		struct sw_c_req *r;
		unsigned int id;
		char *u, *m, *h;
		JSValue args[4], res;

		pthread_mutex_lock(&jobs_lock);
		r = c->sw_in;
		if (!r) {
			pthread_mutex_unlock(&jobs_lock);
			break;
		}
		c->sw_in = r->next;
		if (!c->sw_in)
			c->sw_tail = NULL;
		r->next = c->sw_inflight;
		c->sw_inflight = r;
		id = r->id;
		u = strdup(r->url ? r->url : "");
		m = strdup(r->method ? r->method : "GET");
		h = strdup(r->headers ? r->headers : "");
		pthread_mutex_unlock(&jobs_lock);

		args[0] = JS_NewUint32(c->js, id);
		args[1] = JS_NewString(c->js, u ? u : "");
		args[2] = JS_NewString(c->js, m ? m : "GET");
		args[3] = JS_NewString(c->js, h ? h : "");
		free(u);
		free(m);
		free(h);
		res = JS_Call(c->js, c->swcreq, JS_UNDEFINED, 4, args);
		JS_FreeValue(c->js, args[0]);
		JS_FreeValue(c->js, args[1]);
		JS_FreeValue(c->js, args[2]);
		JS_FreeValue(c->js, args[3]);
		settle(c, res);
	}
}

static size_t sw_origin_prefix_len(const char *url)
{
	const char *p, *s;

	if (!url)
		return 0;
	p = strstr(url, "://");
	if (!p)
		return 0;
	s = strchr(p + 3, '/');
	return s ? (size_t)(s - url + 1) : strlen(url);
}

static int sw_c_fetch_hook(const char *url, const char *method,
	const char *headers, int *out_status, char **out_headers,
	char **out_body, size_t *out_len)
{
	struct sctx *c, *best = NULL, *orig_best = NULL;
	size_t best_len = 0, orig_len = 0, ulen;
	struct sw_c_req *r;
	struct timespec ts;
	int handled = 0;

	if (!url || !*url)
		return 1;
	ulen = strlen(url);
	pthread_mutex_lock(&jobs_lock);
	for (c = all_ctxs; c; c = c->ctx_next) {
		size_t slen, olen;
		if (c->self || !c->sw_scope[0])
			continue;
		if (pthread_equal(pthread_self(), c->owner_tid))
			continue;
		slen = strlen(c->sw_scope);
		if (slen <= ulen && !memcmp(url, c->sw_scope, slen) &&
		    slen > best_len) {
			best = c;
			best_len = slen;
		} else if (!best) {
			olen = sw_origin_prefix_len(c->sw_scope);
			if (olen > 0 && olen <= ulen &&
			    !memcmp(url, c->sw_scope, olen) &&
			    olen > orig_len) {
				orig_best = c;
				orig_len = olen;
			}
		}
	}
	if (!best)
		best = orig_best;
	if (!best) {
		pthread_mutex_unlock(&jobs_lock);
		return 1;
	}
	r = calloc(1, sizeof(*r));
	if (!r) {
		pthread_mutex_unlock(&jobs_lock);
		return 1;
	}
	r->id = ++sw_c_req_seq;
	r->url = strdup(url);
	r->method = strdup((method && *method) ? method : "GET");
	r->headers = headers ? strdup(headers) : strdup("");
	pthread_cond_init(&r->cond, NULL);
	if (best->sw_tail)
		best->sw_tail->next = r;
	else
		best->sw_in = r;
	best->sw_tail = r;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 25;
	while (!r->done) {
		if (pthread_cond_timedwait(&r->cond, &jobs_lock, &ts) == ETIMEDOUT)
			break;
	}
	if (r->done) {
		handled = r->handled;
		if (handled) {
			*out_status = r->status;
			*out_headers = r->res_headers;
			*out_body = r->res_body;
			*out_len = r->res_len;
			r->res_headers = NULL;
			r->res_body = NULL;
			r->res_len = 0;
		}
		pthread_mutex_unlock(&jobs_lock);
		sw_c_req_free(r);
		return handled ? 0 : 1;
	}
	/* Timed out: detach from sw_in if still queued, else mark orphaned */
	{
		struct sw_c_req **pp;
		int found_in = 0;
		for (c = all_ctxs; c; c = c->ctx_next) {
			for (pp = &c->sw_in; *pp; pp = &(*pp)->next) {
				if (*pp == r) {
					*pp = r->next;
					if (c->sw_tail == r) {
						struct sw_c_req *t = c->sw_in;
						while (t && t->next) t = t->next;
						c->sw_tail = t;
					}
					found_in = 1;
					break;
				}
			}
			if (found_in)
				break;
		}
		if (found_in) {
			pthread_mutex_unlock(&jobs_lock);
			sw_c_req_free(r);
			return 1;
		}
		r->orphaned = 1;
		pthread_mutex_unlock(&jobs_lock);
		return 1;
	}
}

static void sw_c_cancel_hook(const char *url)
{
	struct sctx *c;
	struct sw_c_req **pp, *r;

	pthread_mutex_lock(&jobs_lock);
	for (c = all_ctxs; c; c = c->ctx_next) {
		for (pp = &c->sw_in; *pp; ) {
			r = *pp;
			if (!url || (r->url && !strcmp(r->url, url))) {
				*pp = r->next;
				r->next = NULL;
				r->done = 1;
				r->handled = 0;
				pthread_cond_signal(&r->cond);
			} else {
				pp = &(*pp)->next;
			}
		}
		{
			struct sw_c_req *t = c->sw_in;
			while (t && t->next) t = t->next;
			c->sw_tail = t;
		}
		for (pp = &c->sw_inflight; *pp; ) {
			r = *pp;
			if (!url || (r->url && !strcmp(r->url, url))) {
				*pp = r->next;
				r->next = NULL;
				if (r->orphaned) {
					sw_c_req_free(r);
				} else {
					r->done = 1;
					r->handled = 0;
					pthread_cond_signal(&r->cond);
				}
			} else {
				pp = &(*pp)->next;
			}
		}
	}
	pthread_mutex_unlock(&jobs_lock);
}

/* Cross-context BroadcastChannel (Main Thread <-> Workers <-> same-origin tabs) */
static void bcmsg_free_all(struct bcmsg *m)
{
	struct bcmsg *nx;

	for (; m; m = nx) {
		nx = m->next;
		free(m->chan);
		free(m);
	}
}

static void deliver_bc(struct sctx *c)
{
	struct bcmsg *in, *m;

	if (!c || JS_IsUndefined(c->bcevent))
		return;
	pthread_mutex_lock(&jobs_lock);
	in = c->bc_in;
	c->bc_in = c->bc_tail = NULL;
	pthread_mutex_unlock(&jobs_lock);
	for (m = in; m && !(c->self && stopped(c->self)) && !c->closing; m = m->next) {
		JSValue v = JS_ReadObject(c->js, (const uint8_t *)m->data, m->len,
			JS_READ_OBJ_REFERENCE);
		JSValue args[3], res;

		if (JS_IsException(v)) {
			settle(c, v);
			continue;
		}
		args[0] = JS_NewString(c->js, m->chan);
		args[1] = JS_NewFloat64(c->js, (double)m->sender_id);
		args[2] = v;
		res = JS_Call(c->js, c->bcevent, JS_UNDEFINED, 3, args);
		JS_FreeValue(c->js, args[0]);
		JS_FreeValue(c->js, args[1]);
		JS_FreeValue(c->js, args[2]);
		settle(c, res);
	}
	bcmsg_free_all(in);
}

static JSValue n_bc_post(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js), *dst;
	const char *chan;
	uint32_t sid = 0;
	uint8_t *b;
	size_t len = 0;
	int priv;

	(void)this;
	if (argc < 3 || !strcmp(c->origin, "null"))
		return JS_UNDEFINED;
	if (!(chan = JS_ToCString(js, argv[0])))
		return JS_EXCEPTION;
	JS_ToUint32(js, &sid, argv[1]);
	b = js_ser_val(js, argv[2], &len);
	if (!b) {
		JS_FreeCString(js, chan);
		return JS_EXCEPTION;
	}
	priv = (c->host->flags & SOIE_REQ_PRIVATE) != 0;
	pthread_mutex_lock(&jobs_lock);
	for (dst = all_ctxs; dst; dst = dst->ctx_next) {
		struct bcmsg *m;

		if (dst == c)
			continue;
		if (((dst->host->flags & SOIE_REQ_PRIVATE) != 0) != priv)
			continue;
		if (strcmp(dst->origin, c->origin) != 0)
			continue;
		if (dst->self && (dst->self->done || stopped(dst->self)))
			continue;
		m = malloc(sizeof(*m) + len);
		if (!m)
			continue;
		m->next = NULL;
		m->chan = strdup(chan);
		m->sender_id = sid;
		m->len = len;
		if (len)
			memcpy(m->data, b, len);
		if (dst->bc_tail)
			dst->bc_tail->next = m;
		else
			dst->bc_in = m;
		dst->bc_tail = m;
		if (dst->self)
			pthread_cond_signal(&dst->self->wake);
	}
	pthread_mutex_unlock(&jobs_lock);
	js_free(js, b);
	JS_FreeCString(js, chan);
	return JS_UNDEFINED;
}

/* Cross-tab localStorage StorageEvent synchronization */
static void stmsg_free_all(struct stmsg *m)
{
	struct stmsg *nx;

	for (; m; m = nx) {
		nx = m->next;
		free(m->key);
		free(m->old_val);
		free(m->new_val);
		free(m->url);
		free(m);
	}
}

static void deliver_st(struct sctx *c)
{
	struct stmsg *in, *m;

	if (!c || c->self || JS_IsUndefined(c->stevent))
		return;
	pthread_mutex_lock(&jobs_lock);
	in = c->st_in;
	c->st_in = c->st_tail = NULL;
	pthread_mutex_unlock(&jobs_lock);
	for (m = in; m && !c->closing; m = m->next) {
		JSValue args[4], res;

		args[0] = m->key ? JS_NewString(c->js, m->key) : JS_NULL;
		args[1] = m->old_val ? JS_NewString(c->js, m->old_val) : JS_NULL;
		args[2] = m->new_val ? JS_NewString(c->js, m->new_val) : JS_NULL;
		args[3] = JS_NewString(c->js, m->url ? m->url : "");
		res = JS_Call(c->js, c->stevent, JS_UNDEFINED, 4, args);
		JS_FreeValue(c->js, args[0]);
		JS_FreeValue(c->js, args[1]);
		JS_FreeValue(c->js, args[2]);
		JS_FreeValue(c->js, args[3]);
		settle(c, res);
	}
	stmsg_free_all(in);
}

static void storage_origin_key(const struct sctx *c, char *out, size_t sz)
{
	if (c->url && !strncasecmp(c->url, "file://", 7)) {
		size_t end = strcspn(c->url, "?#");

		while (end > 7 && c->url[end - 1] != '/')
			end--;
		if (end >= sz)
			snprintf(out, sz, "file://");
		else {
			memcpy(out, c->url, end);
			out[end] = '\0';
		}
	} else {
		snprintf(out, sz, "%s", c->origin[0] ? c->origin : "null");
	}
}

static JSValue n_storage_notify(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js), *dst;
	char skey[320], dkey[320];
	const char *key = NULL, *old_v = NULL, *new_v = NULL, *url = NULL;
	int priv;

	(void)this;
	if (c->self)
		return JS_UNDEFINED;
	storage_origin_key(c, skey, sizeof(skey));
	if (!strcmp(skey, "null"))
		return JS_UNDEFINED;
	if (argc > 0 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0]))
		key = JS_ToCString(js, argv[0]);
	if (argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]))
		old_v = JS_ToCString(js, argv[1]);
	if (argc > 2 && !JS_IsNull(argv[2]) && !JS_IsUndefined(argv[2]))
		new_v = JS_ToCString(js, argv[2]);
	if (argc > 3 && !JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3]))
		url = JS_ToCString(js, argv[3]);
	priv = (c->host->flags & SOIE_REQ_PRIVATE) != 0;
	pthread_mutex_lock(&jobs_lock);
	for (dst = all_ctxs; dst; dst = dst->ctx_next) {
		struct stmsg *m;

		if (dst == c || dst->self)
			continue;
		if (((dst->host->flags & SOIE_REQ_PRIVATE) != 0) != priv)
			continue;
		storage_origin_key(dst, dkey, sizeof(dkey));
		if (strcmp(dkey, skey) != 0)
			continue;
		m = calloc(1, sizeof(*m));
		if (!m)
			continue;
		m->key = key ? strdup(key) : NULL;
		m->old_val = old_v ? strdup(old_v) : NULL;
		m->new_val = new_v ? strdup(new_v) : NULL;
		m->url = strdup(url ? url : (c->url ? c->url : ""));
		if (dst->st_tail)
			dst->st_tail->next = m;
		else
			dst->st_in = m;
		dst->st_tail = m;
	}
	pthread_mutex_unlock(&jobs_lock);
	if (key) JS_FreeCString(js, key);
	if (old_v) JS_FreeCString(js, old_v);
	if (new_v) JS_FreeCString(js, new_v);
	if (url) JS_FreeCString(js, url);
	return JS_UNDEFINED;
}

static JSValue n_clip_write(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	const char *s;
	size_t len = 0;

	(void)this;
	if (argc < 1)
		return JS_UNDEFINED;
	s = JS_ToCStringLen(js, &len, argv[0]);
	if (!s)
		return JS_EXCEPTION;
	pthread_mutex_lock(&jobs_lock);
	soie_clipboard_write(s, len);
	pthread_mutex_unlock(&jobs_lock);
	JS_FreeCString(js, s);
	return JS_UNDEFINED;
}

static JSValue n_clip_read(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	char *s;
	size_t len = 0;
	JSValue v;

	(void)this;
	(void)argc;
	(void)argv;
	pthread_mutex_lock(&jobs_lock);
	s = soie_clipboard_read(&len);
	pthread_mutex_unlock(&jobs_lock);
	if (!s)
		return JS_NewString(js, "");
	v = JS_NewStringLen(js, s, len);
	free(s);
	return v;
}

static JSValue n_confirm(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const char *msg = argc > 0 ? JS_ToCString(js, argv[0]) : NULL;
	int ok = 1;

	(void)this;
	if (!c->self && c->host && c->host->confirm) {
		double saved = c->deadline;
		c->deadline = 0; /* don't time out while user reads modal dialog */
		ok = c->host->confirm(c->host->data, msg ? msg : "");
		c->deadline = saved ? now_ms() + RUN_MS : 0;
	}
	if (msg)
		JS_FreeCString(js, msg);
	return JS_NewBool(js, ok != 0);
}

static JSValue n_prompt(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	const char *msg = argc > 0 ? JS_ToCString(js, argv[0]) : NULL;
	const char *def = argc > 1 ? JS_ToCString(js, argv[1]) : NULL;
	char out[2048];
	int ok = 0;

	(void)this;
	out[0] = '\0';
	if (!c->self && c->host && c->host->prompt) {
		double saved = c->deadline;
		c->deadline = 0;
		ok = c->host->prompt(c->host->data, msg ? msg : "",
			def ? def : "", out, sizeof(out));
		c->deadline = saved ? now_ms() + RUN_MS : 0;
	}
	if (msg)
		JS_FreeCString(js, msg);
	if (def)
		JS_FreeCString(js, def);
	return ok ? JS_NewString(js, out) : JS_NULL;
}

static JSValue n_win_open(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	unsigned int wid = 0;
	STR(0, url);

	(void)this;
	if (!c->self && c->host && c->host->win_open)
		wid = c->host->win_open(c->host->data, url);
	else if (!c->self && c->host && c->host->navigate)
		c->host->navigate(c->host->data, url, 2);
	JS_FreeCString(js, url);
	return JS_NewUint32(js, wid);
}

static JSValue n_win_opener(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	unsigned int wid = 0;

	(void)this;
	(void)argc;
	(void)argv;
	if (!c->self && c->host && c->host->win_opener)
		wid = c->host->win_opener(c->host->data);
	return JS_NewUint32(js, wid);
}

static JSValue n_win_close(JSContext *js, JSValueConst this, int argc,
	JSValueConst *argv)
{
	struct sctx *c = ctx_of(js);
	uint32_t wid = 0;

	(void)this;
	if (argc > 0)
		JS_ToUint32(js, &wid, argv[0]);
	if (!c->self && c->host && c->host->win_close)
		c->host->win_close(c->host->data, wid);
	return JS_UNDEFINED;
}

static const JSCFunctionListEntry natives[] = {
	JS_CFUNC_DEF("type", 1, n_type),
	JS_CFUNC_DEF("name", 1, n_name),
	JS_CFUNC_DEF("ns", 1, n_ns),
	JS_CFUNC_MAGIC_DEF("parent", 1, n_rel, 0),
	JS_CFUNC_MAGIC_DEF("first", 1, n_rel, 1),
	JS_CFUNC_MAGIC_DEF("last", 1, n_rel, 2),
	JS_CFUNC_MAGIC_DEF("next", 1, n_rel, 3),
	JS_CFUNC_MAGIC_DEF("prev", 1, n_rel, 4),
	JS_CFUNC_MAGIC_DEF("content", 1, n_rel, 5),
	JS_CFUNC_MAGIC_DEF("root", 1, n_rel, 6),
	JS_CFUNC_MAGIC_DEF("ownerDoc", 1, n_rel, 7),
	JS_CFUNC_MAGIC_DEF("host", 1, n_rel, 8),
	JS_CFUNC_MAGIC_DEF("shadowRoot", 1, n_rel, 9),
	JS_CFUNC_MAGIC_DEF("up", 1, n_rel, 10),
	JS_CFUNC_MAGIC_DEF("shadow", 1, n_rel, 11),
	JS_CFUNC_DEF("attachShadow", 2, n_attach_shadow),
	JS_CFUNC_DEF("shadowOpen", 1, n_shadow_open),
	JS_CFUNC_DEF("shadowClaim", 1, n_shadow_claim),
	JS_CFUNC_DEF("shadowCss", 2, n_shadow_css),
	JS_CFUNC_DEF("defined", 1, n_defined),
	JS_CFUNC_DEF("states", 2, n_states),
	JS_CFUNC_DEF("popoverOpen", 1, n_popover_open),
	JS_CFUNC_DEF("setPopoverOpen", 2, n_set_popover_open),
	JS_CFUNC_DEF("shadows", 1, n_shadows),
	JS_CFUNC_DEF("connected", 1, n_connected),
	JS_CFUNC_DEF("newDocument", 2, n_new_document),
	JS_CFUNC_DEF("adopt", 2, n_adopt),
	JS_CFUNC_DEF("hit", 2, n_hit),
	JS_CFUNC_DEF("focus", 1, n_focus),
	JS_CFUNC_DEF("fieldSel", 1, n_field_sel),
	JS_CFUNC_DEF("setFieldSel", 3, n_set_field_sel),
	JS_CFUNC_DEF("htmlAll", 0, n_html_all),
	JS_CFUNC_DEF("gen", 0, n_gen),
	JS_CFUNC_DEF("drain", 0, n_drain),
	JS_CFUNC_DEF("children", 2, n_children),
	JS_CFUNC_DEF("data", 1, n_data),
	JS_CFUNC_DEF("text", 1, n_text),
	JS_CFUNC_DEF("setData", 2, n_set_data),
	JS_CFUNC_DEF("attrs", 1, n_attrs),
	JS_CFUNC_DEF("getAttr", 2, n_get_attr),
	JS_CFUNC_DEF("setAttr", 3, n_set_attr),
	JS_CFUNC_DEF("removeAttr", 2, n_remove_attr),
	JS_CFUNC_DEF("insert", 3, n_insert),
	JS_CFUNC_DEF("runScript", 1, n_run_script),
	JS_CFUNC_DEF("remove", 1, n_remove),
	JS_CFUNC_MAGIC_DEF("createElement", 2, n_create, 0),
	JS_CFUNC_MAGIC_DEF("createText", 1, n_create, 1),
	JS_CFUNC_MAGIC_DEF("createComment", 1, n_create, 2),
	JS_CFUNC_MAGIC_DEF("createFragment", 0, n_create, 3),
	JS_CFUNC_DEF("clone", 2, n_clone),
	JS_CFUNC_DEF("serialize", 2, n_serialize),
	JS_CFUNC_DEF("parse", 2, n_parse),
	JS_CFUNC_DEF("write", 1, n_write),
	JS_CFUNC_DEF("matches", 2, n_matches),
	JS_CFUNC_DEF("query", 3, n_query),
	JS_CFUNC_DEF("byId", 2, n_by_id),
	JS_CFUNC_DEF("rect", 1, n_rect),
	JS_CFUNC_DEF("scrollInfo", 1, n_scroll_info),
	JS_CFUNC_DEF("scrollElement", 3, n_scroll_element),
	JS_CFUNC_DEF("linkSheet", 2, n_link_sheet),
	JS_CFUNC_DEF("style", 3, n_style),
	JS_CFUNC_DEF("pageHeight", 0, n_page_height),
	JS_CFUNC_DEF("viewport", 0, n_viewport),
	JS_CFUNC_DEF("scroll", 2, n_scroll),
	JS_CFUNC_DEF("media", 1, n_media),
	JS_CFUNC_DEF("cssSupports", 1, n_css_supports),
	JS_CFUNC_DEF("clipWrite", 1, n_clip_write),
	JS_CFUNC_DEF("clipRead", 0, n_clip_read),
	JS_CFUNC_DEF("resolve", 2, n_resolve),
	JS_CFUNC_DEF("rewritable", 2, n_rewritable),
	JS_CFUNC_DEF("request", 5, n_request),
	JS_CFUNC_DEF("requestAsync", 6, n_request_async),
	JS_CFUNC_DEF("importScript", 1, n_import_script),
	JS_CFUNC_DEF("cookie", 1, n_cookie),
	JS_CFUNC_DEF("storage", 1, n_storage),
	JS_CFUNC_DEF("navigate", 2, n_navigate),
	JS_CFUNC_DEF("download", 4, n_download),
	JS_CFUNC_DEF("pickFile", 3, n_pick_file),
	JS_CFUNC_DEF("readFile", 1, n_read_file),
	JS_CFUNC_DEF("showURL", 2, n_show_url),
	JS_CFUNC_DEF("message", 2, n_message),
	JS_CFUNC_DEF("now", 0, n_now),
	JS_CFUNC_DEF("currentScript", 0, n_current),
	JS_CFUNC_DEF("ids", 0, n_ids),
	JS_CFUNC_DEF("animations", 0, n_animations),
	JS_CFUNC_DEF("random", 1, n_random),
	JS_CFUNC_DEF("player", 3, n_player),
	JS_CFUNC_DEF("playerState", 1, n_player_state),
	JS_CFUNC_DEF("canPlay", 1, n_can_play),
	JS_CFUNC_DEF("mseSupported", 1, n_mse_supported),
	JS_CFUNC_DEF("mediaPresent", 0, n_media_present),
	JS_CFUNC_DEF("mseOpen", 1, n_mse_open),
	JS_CFUNC_DEF("mseAdd", 2, n_mse_add),
	JS_CFUNC_DEF("mseAppend", 6, n_mse_append),
	JS_CFUNC_DEF("mseBuffered", 2, n_mse_buffered),
	JS_CFUNC_DEF("mseControl", 5, n_mse_control),
	JS_CFUNC_DEF("utf8Decode", 1, n_utf8_decode),
	JS_CFUNC_DEF("utf8Encode", 1, n_utf8_encode),
	JS_CFUNC_DEF("mapModule", 3, n_map_module),
	JS_CFUNC_DEF("workerNew", 4, n_worker_new),
	JS_CFUNC_DEF("csp", 4, n_csp),
	JS_CFUNC_DEF("workerRun", 2, n_worker_run),
	JS_CFUNC_DEF("workerPost", 3, n_worker_post),
	JS_CFUNC_DEF("workerStop", 1, n_worker_stop),
	JS_CFUNC_DEF("workerError", 1, n_worker_error),
	JS_CFUNC_DEF("cloneValue", 1, n_clone_value),
	JS_CFUNC_DEF("digest", 2, n_digest),
	JS_CFUNC_DEF("hmac", 3, n_hmac),
	JS_CFUNC_DEF("c2d", 2, n_c2d),
	JS_CFUNC_DEF("c2dColor", 2, n_c2d_color),
	JS_CFUNC_DEF("c2dText", 9, n_c2d_text),
	JS_CFUNC_DEF("c2dDraw", 10, n_c2d_draw),
	JS_CFUNC_DEF("c2dSize", 1, n_c2d_size),
	JS_CFUNC_DEF("c2dPattern", 4, n_c2d_pattern),
	JS_CFUNC_DEF("c2dGet", 5, n_c2d_get),
	JS_CFUNC_DEF("c2dPut", 11, n_c2d_put),
	JS_CFUNC_DEF("c2dEncode", 3, n_c2d_encode),
	JS_CFUNC_DEF("c2dImage", 2, n_c2d_image),
	JS_CFUNC_DEF("blobPut", 2, n_blob_put),
	JS_CFUNC_DEF("blobDel", 1, n_blob_del),
	JS_CFUNC_DEF("blobGet", 1, n_blob_get),
	JS_CFUNC_DEF("pbkdf2", 5, n_pbkdf2),
	JS_CFUNC_DEF("aesCipher", 7, n_aes_cipher),
	JS_CFUNC_DEF("frameInfo", 0, n_frame_info),
	JS_CFUNC_DEF("frameWin", 1, n_frame_win),
	JS_CFUNC_DEF("frameLookup", 3, n_frame_lookup),
	JS_CFUNC_DEF("frameCount", 1, n_frame_count),
	JS_CFUNC_DEF("frameClosed", 1, n_frame_closed),
	JS_CFUNC_DEF("framePost", 4, n_frame_post),
	JS_CFUNC_DEF("portPair", 0, n_port_pair),
	JS_CFUNC_DEF("wportPair", 0, n_wport_pair),
	JS_CFUNC_DEF("portPost", 3, n_port_post),
	JS_CFUNC_DEF("portClose", 1, n_port_close),
	JS_CFUNC_DEF("wsOpen", 2, n_ws_open),
	JS_CFUNC_DEF("wsSend", 3, n_ws_send),
	JS_CFUNC_DEF("wsClose", 3, n_ws_close),
	JS_CFUNC_DEF("confirm", 1, n_confirm),
	JS_CFUNC_DEF("prompt", 2, n_prompt),
	JS_CFUNC_DEF("winOpen", 1, n_win_open),
	JS_CFUNC_DEF("winOpener", 0, n_win_opener),
	JS_CFUNC_DEF("winClose", 1, n_win_close),
	JS_CFUNC_DEF("idbMetaLoad", 1, n_idb_meta_load),
	JS_CFUNC_DEF("idbMetaSave", 2, n_idb_meta_save),
	JS_CFUNC_DEF("idbDeleteDb", 1, n_idb_delete_db),
	JS_CFUNC_DEF("idbListDbs", 0, n_idb_list_dbs),
	JS_CFUNC_DEF("idbPut", 6, n_idb_put),
	JS_CFUNC_DEF("idbGet", 3, n_idb_get),
	JS_CFUNC_DEF("idbDel", 3, n_idb_del),
	JS_CFUNC_DEF("idbClear", 2, n_idb_clear),
	JS_CFUNC_DEF("idbCount", 2, n_idb_count),
	JS_CFUNC_DEF("idbAll", 3, n_idb_all),
	JS_CFUNC_DEF("cacheOpen", 1, n_cache_open),
	JS_CFUNC_DEF("cachePut", 4, n_cache_put),
	JS_CFUNC_DEF("cacheGet", 2, n_cache_get),
	JS_CFUNC_DEF("cacheDel", 2, n_cache_del),
	JS_CFUNC_DEF("cacheScan", 1, n_cache_scan),
	JS_CFUNC_DEF("cacheNames", 0, n_cache_names),
	JS_CFUNC_DEF("cacheDrop", 1, n_cache_drop),
	JS_CFUNC_DEF("storageEstimate", 0, n_storage_estimate),
	JS_CFUNC_DEF("swRegsLoad", 0, n_sw_regs_load),
	JS_CFUNC_DEF("swRegsSave", 1, n_sw_regs_save),
	JS_CFUNC_DEF("swScopeSet", 1, n_sw_scope_set),
	JS_CFUNC_DEF("swCRes", 5, n_sw_c_res),
	JS_CFUNC_DEF("bcPost", 3, n_bc_post),
	JS_CFUNC_DEF("storageNotify", 4, n_storage_notify),
};

/* Modules: specifiers are URLs, fetched through the host. */

static int mod_is_url_like(const char *s)
{
	const char *p;

	if (!s || !*s)
		return 0;
	if (s[0] == '/' ||
	    (s[0] == '.' && (s[1] == '/' || (s[1] == '.' && s[2] == '/'))))
		return 1;
	if ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) {
		for (p = s + 1; *p; p++) {
			if (*p == ':')
				return 1;
			if (!((*p >= 'a' && *p <= 'z') ||
			      (*p >= 'A' && *p <= 'Z') ||
			      (*p >= '0' && *p <= '9') ||
			      *p == '+' || *p == '-' || *p == '.'))
				break;
		}
	}
	return 0;
}

/* Look up norm in the import map entries belonging to scope (NULL = top-level).
 * Exact match wins; else longest trailing-'/' prefix match. */
static char *mod_map_lookup(const struct sctx *c, const char *scope,
	size_t scope_len, const char *norm, size_t norm_len, uint32_t norm_hash)
{
	size_t len, best = 0;
	int i, k = -1;

	for (i = 0; i < c->nmap; i++) {
		if (scope ? (!c->maps[i].scope || c->maps[i].scope_len != scope_len ||
			     strcmp(c->maps[i].scope, scope))
			  : (c->maps[i].scope != NULL))
			continue;
		len = c->maps[i].from_len;
		if (c->maps[i].from_hash == norm_hash && len == norm_len &&
		    !strcmp(norm, c->maps[i].from)) {
			k = i;
			best = len;
			break;
		}
		if (len > best && len > 0 && len <= norm_len &&
		    c->maps[i].from[len - 1] == '/' &&
		    !strncmp(norm, c->maps[i].from, len)) {
			best = len;
			k = i;
		}
	}
	if (k < 0)
		return NULL;
	if (c->maps[k].from_len == norm_len && !strcmp(norm, c->maps[k].from))
		return strdup(c->maps[k].to);
	{
		char *u = malloc(strlen(c->maps[k].to) + (norm_len - best) + 1);
		if (u)
			sprintf(u, "%s%s", c->maps[k].to, norm + best);
		return u;
	}
}

static char *mod_resolve_url(const struct sctx *c, const char *base,
	const char *name, int strict_bare)
{
	const char *ref = (base && *base) ? base : (c->url ? c->url : "");
	size_t ref_len = strlen(ref), norm_len;
	uint32_t norm_hash;
	char *as_url = NULL, *u = NULL;
	const char *norm;

	/* HTML Import Maps: resolve URL-like specifiers against referring URL
	 * first so URL-keyed imports and scopes match relative imports. */
	if (mod_is_url_like(name))
		as_url = soie_url_resolve(ref, name);
	norm = as_url ? as_url : name;
	norm_len = strlen(norm);
	norm_hash = mod_str_hash(norm, norm_len);

	/* 1. Check matching scopes, longest (most specific) scope prefix first. */
	if (c->nmap > 0 && ref_len > 0) {
		size_t prev_max = (size_t)-1;
		for (;;) {
			const char *best_scope = NULL;
			size_t best_len = 0;
			int i;
			for (i = 0; i < c->nmap; i++) {
				const char *sc = c->maps[i].scope;
				size_t sl = c->maps[i].scope_len;
				if (!sc)
					continue;
				if (sl >= prev_max || sl <= best_len || sl > ref_len)
					continue;
				if ((sl == ref_len && !strcmp(sc, ref)) ||
				    (sl > 0 && sc[sl - 1] == '/' &&
				     !strncmp(ref, sc, sl))) {
					best_len = sl;
					best_scope = sc;
				}
			}
			if (!best_scope)
				break;
			u = mod_map_lookup(c, best_scope, best_len, norm,
				norm_len, norm_hash);
			if (u)
				break;
			prev_max = best_len;
		}
	}

	/* 2. Check top-level "imports". */
	if (!u && c->nmap > 0)
		u = mod_map_lookup(c, NULL, 0, norm, norm_len, norm_hash);

	/* 3. Fallback to resolved URL. */
	if (!u) {
		if (as_url)
			return as_url;
		return strict_bare ? NULL : soie_url_resolve(ref, name);
	}
	free(as_url);
	return u;
}

static char *mod_normalize(JSContext *js, const char *base, const char *name,
	void *opaque)
{
	struct sctx *c = opaque;
	char *u = mod_resolve_url(c, base, name, 0);
	char *r = js_strdup(js, u ? u : name);

	free(u);
	return r;
}

static JSModuleDef *mod_load(JSContext *js, const char *name, void *opaque)
{
	struct sctx *c = opaque;
	soie_request rq;
	soie_response res;
	JSValue f;
	JSModuleDef *m;
	char *src;

	/* an import: as a script a script made ('strict-dynamic') */
	if (!csp_ok(c, SOIE_CSP_SCRIPT_ELEM, name, NULL, NULL, 0, 0, 0)) {
		JS_ThrowReferenceError(js, "cannot load module %s", name);
		return NULL;
	}
	memset(&rq, 0, sizeof(rq));
	rq.url = name;
	rq.first_party = c->url;
	rq.flags = c->host->flags & SOIE_REQ_PAGE;
	/* modules are fetched as CORS requests: another origin's only
	 * when it allows it (its exports are the page's to read) */
	if (request_blocking(c, &rq, 0, &res)) {
		JS_ThrowReferenceError(js, "cannot load module %s", name);
		return NULL;
	}
	if (res.status >= 400) {
		soie_response_free(&res);
		JS_ThrowReferenceError(js, "cannot load module %s", name);
		return NULL;
	}
	src = malloc(res.len + 1);
	if (!src)
		abort();
	memcpy(src, res.body, res.len);
	src[res.len] = 0;
	f = JS_Eval(js, src, res.len, name,
		JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
	free(src);
	soie_response_free(&res);
	if (JS_IsException(f))
		return NULL;
	module_meta(js, f, name);
	m = JS_VALUE_GET_PTR(f);
	JS_FreeValue(js, f);
	return m;
}

/* The hooks */

/*
 * dom.js, compiled to QuickJS bytecode at build time (dom-js.c): each
 * page and worker context reads it without parsing 160 KB of JS.
 */
static JSValue eval_dom_js(JSContext *js)
{
	JSValue f = JS_ReadObject(js, dom_bc, dom_bc_len,
		JS_READ_OBJ_BYTECODE);

	if (JS_IsException(f))
		return f;
	return JS_EvalFunction(js, f);
}

/* A page's context, or with self a worker's (no document) */
static struct sctx *ctx_new(soie_node *doc, const char *url,
	const soie_script_host *host, struct wk *self)
{
	struct sctx *c = calloc(1, sizeof(*c));
	JSValue global, v;

	if (!c)
		return NULL;
	c->doc = doc;
	c->docw = JS_UNDEFINED;
	c->wevent = JS_UNDEFINED;
	c->fmessage = JS_UNDEFINED;
	c->wsevent = JS_UNDEFINED;
	c->bcevent = JS_UNDEFINED;
	c->stevent = JS_UNDEFINED;
	c->swcreq = JS_UNDEFINED;
	c->owner_tid = pthread_self();
	c->host = host;
	c->self = self;
	c->url = strdup(url);
	if (self)
		snprintf(c->origin, sizeof(c->origin), "%s", self->origin);
	else
		url_origin(url, c->origin, sizeof(c->origin));
	c->rt = JS_NewRuntime();
	if (!c->url || !c->rt) {
		free(c->url);
		free(c);
		return NULL;
	}
	{
		JSSharedArrayBufferFunctions sf;

		memset(&sf, 0, sizeof(sf));
		sf.sab_alloc = sab_alloc;
		sf.sab_free = sab_free;
		sf.sab_dup = sab_dup;
		JS_SetSharedArrayBufferFunctions(c->rt, &sf);
	}
	JS_SetCanBlock(c->rt, self ? 1 : 0);
	JS_SetHostPromiseRejectionTracker(c->rt, promise_rejection, c);
	(void)self;
	JS_SetMemoryLimit(c->rt, memory_limit());
	{
		struct rlimit rl;
		size_t st = self ? WORKER_STACK_SIZE : STACK_SIZE;

#if defined(__linux__)
		{
			pthread_attr_t attr;
			void *saddr = NULL;
			size_t ssz = 0;
			if (pthread_getattr_np(pthread_self(), &attr) == 0) {
				if (pthread_attr_getstack(&attr, &saddr, &ssz) == 0 && ssz > 0) {
					if (ssz / 2 < st)
						st = ssz / 2;
				}
				pthread_attr_destroy(&attr);
			}
		}
#elif defined(__APPLE__)
		{
			size_t ssz = pthread_get_stacksize_np(pthread_self());
			if (ssz > 0 && ssz / 2 < st)
				st = ssz / 2;
		}
#endif
		if (!getrlimit(RLIMIT_STACK, &rl) && rl.rlim_cur !=
		    RLIM_INFINITY && rl.rlim_cur / 2 < st)
			st = rl.rlim_cur / 2;
		if (st < (128UL << 10))
			st = (128UL << 10);
		JS_SetMaxStackSize(c->rt, st);
	}
	JS_SetInterruptHandler(c->rt, interrupt, c);
	JS_SetModuleLoaderFunc(c->rt, mod_normalize, mod_load, c);
	if (!node_class)
		JS_NewClassID(&node_class);
	{
		JSClassDef def = { "Node", finalize, mark, NULL, NULL };

		JS_NewClass(c->rt, node_class, &def);
		JS_SetRuntimeOpaque(c->rt, c);
	}
	c->js = JS_NewContext(c->rt);
	JS_SetContextOpaque(c->js, c);
	c->api = JS_NewObject(c->js);
	JS_SetPropertyFunctionList(c->js, c->api, natives,
		sizeof(natives) / sizeof(natives[0]));
#ifdef SOIE_WASM
	JS_SetPropertyFunctionList(c->js, c->api, soie_wamr_natives,
		soie_wamr_natives_count);
#endif
	JS_SetPropertyFunctionList(c->js, c->api, soie_webaudio_natives,
		soie_webaudio_natives_count);
	JS_SetPropertyStr(c->js, c->api, "url", JS_NewString(c->js, url));
	JS_SetPropertyStr(c->js, c->api, "worker", JS_NewBool(c->js, !!self));
	JS_SetPropertyStr(c->js, c->api, "serviceWorker",
		JS_NewBool(c->js, !!(self && self->is_sw)));
	if (self && self->is_sw && self->sw_scope)
		JS_SetPropertyStr(c->js, c->api, "swScope",
			JS_NewString(c->js, self->sw_scope));
	if (self && self->is_sw && self->page && self->page->url)
		JS_SetPropertyStr(c->js, c->api, "swClientUrl",
			JS_NewString(c->js, self->page->url));
	JS_SetPropertyStr(c->js, c->api, "coi",
		JS_NewBool(c->js, host && (host->flags & SOIE_HOST_COI)));
	{
		const char *custom_ua = getenv("SOIE_USER_AGENT");
		const char *ua_mode = getenv("SOIE_UA_MODE");
		const char *ua_str, *plat_str;
		int touch_pts;
		const char *vw_env = getenv("SOIE_VIEW_CSS_W");
		int vw_px = (vw_env && *vw_env) ? atoi(vw_env) : 0;
		int very_small = (vw_px > 0 && vw_px < 300);
		int is_yt = url && (strstr(url, "youtube.com") || strstr(url, "youtu.be") ||
		                    strstr(url, "youtube-nocookie.com"));
		if (custom_ua && *custom_ua) {
			ua_str = custom_ua;
			plat_str = strstr(custom_ua, "Mobile") ? "Linux armv8l" : "Linux x86_64";
			touch_pts = strstr(custom_ua, "Mobile") ? 5 : 0;
		} else if (ua_mode && !strcasecmp(ua_mode, "soie")) {
			ua_str = "Mozilla/5.0 (X11; Linux) Soie/0.2";
			plat_str = "Linux";
			touch_pts = 0;
		} else if (ua_mode && !strcasecmp(ua_mode, "mobile-strict")) {
			ua_str = "Mozilla/5.0 (Android 13; Mobile; rv:128.0) Gecko/128.0 Firefox/128.0";
			plat_str = "Linux armv8l";
			touch_pts = 5;
		} else if (ua_mode && !strcasecmp(ua_mode, "desktop")) {
			ua_str = "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0";
			plat_str = "Linux x86_64";
			touch_pts = 0;
		} else if (is_yt) {
			ua_str = "Mozilla/5.0 (X11; Linux) Soie/0.2";
			plat_str = "Linux";
			touch_pts = 0;
		} else if ((ua_mode && !strcasecmp(ua_mode, "mobile")) || very_small) {
			ua_str = "Mozilla/5.0 (Android 13; Mobile; rv:128.0) Gecko/128.0 Firefox/128.0";
			plat_str = "Linux armv8l";
			touch_pts = 5;
		} else {
			ua_str = "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0";
			plat_str = "Linux x86_64";
			touch_pts = 0;
		}
		JS_SetPropertyStr(c->js, c->api, "ua", JS_NewString(c->js, ua_str));
		JS_SetPropertyStr(c->js, c->api, "platform", JS_NewString(c->js, plat_str));
		JS_SetPropertyStr(c->js, c->api, "touchPoints", JS_NewInt32(c->js, touch_pts));
		{
			const char *ce = getenv("SOIE_CPUS");
			int hc = (ce && *ce) ? atoi(ce) : 2;
			if (hc < 1) hc = 1;
			if (hc > 4) hc = 4;
			JS_SetPropertyStr(c->js, c->api, "cpus", JS_NewInt32(c->js, hc));
		}
	}
	global = JS_GetGlobalObject(c->js);
	JS_SetPropertyStr(c->js, global, "__soie", JS_DupValue(c->js,
		c->api));
	JS_FreeValue(c->js, global);
	c->deadline = now_ms() + RUN_MS;
	v = eval_dom_js(c->js);
	if (JS_IsException(v)) {
		report(c);
		JS_FreeValue(c->js, v);
		JS_FreeValue(c->js, c->api);
		JS_SetHostPromiseRejectionTracker(c->rt, NULL, NULL);
	JS_FreeContext(c->js);
		JS_FreeRuntime(c->rt);
		free(c->url);
		free(c);
		return NULL;
	}
	JS_FreeValue(c->js, v);
	c->proto_for = JS_GetPropertyStr(c->js, c->api, "protoFor");
	c->dispatch = JS_GetPropertyStr(c->js, c->api, "dispatch");
	c->tick = JS_GetPropertyStr(c->js, c->api, "tick");
	c->names = JS_GetPropertyStr(c->js, c->api, "names");
	c->frame = JS_GetPropertyStr(c->js, c->api, "frame");
	c->next_timer = JS_GetPropertyStr(c->js, c->api, "nextTimer");
	c->received = JS_GetPropertyStr(c->js, c->api, "received");
	c->wevent = JS_GetPropertyStr(c->js, c->api, "workerEvent");
	c->fmessage = JS_GetPropertyStr(c->js, c->api, "frameMessage");
	c->wsevent = JS_GetPropertyStr(c->js, c->api, "wsEvent");
	c->bcevent = JS_GetPropertyStr(c->js, c->api, "bcEvent");
	c->stevent = JS_GetPropertyStr(c->js, c->api, "stEvent");
	c->swcreq = JS_GetPropertyStr(c->js, c->api, "swCReq");
	pthread_mutex_lock(&jobs_lock);
	c->ctx_next = all_ctxs;
	all_ctxs = c;
	pthread_mutex_unlock(&jobs_lock);
	/* the document object */
	if (doc) {
		JSValue set = JS_GetPropertyStr(c->js, c->api, "setDocument");
		JSValue d = wrap(c, doc);

		v = JS_Call(c->js, set, JS_UNDEFINED, 1, &d);
		settle(c, v);
		JS_FreeValue(c->js, d);
		JS_FreeValue(c->js, set);
	}
	c->deadline = 0;
	return c;
}

static void *start(void *data, soie_node *doc, const char *url,
	const soie_script_host *host)
{
	(void)data;
	return ctx_new(doc, url, host, NULL);
}

static void stop(void *ctx)
{
	struct sctx *c = ctx;
	struct wref *w;
	size_t i;

	/* the localStorage changes not saved yet */
	{
		JSValue f = JS_GetPropertyStr(c->js, c->api, "storageFlush");

		if (JS_IsFunction(c->js, f)) {
			JSValue v = JS_Call(c->js, f, JS_UNDEFINED, 0, NULL);

			if (JS_IsException(v))
				JS_FreeValue(c->js, JS_GetException(c->js));
			JS_FreeValue(c->js, v);
		}
		JS_FreeValue(c->js, f);
	}
	/* its workers end first: they use the host */
	stop_workers(c);
	/* finalizers called from here on find no node, the collector no
	 * edges: all wrappers first, then what they held */
	JS_SetRuntimeOpaque(c->rt, NULL);
	for (i = 0; i < c->nwrapped; i++) {
		w = soie_node_user(c->wrapped[i]);
		JS_SetOpaque(w->obj, NULL);
	}
	for (i = 0; i < c->nwrapped; i++) {
		size_t k;

		w = soie_node_user(c->wrapped[i]);
		soie_node_set_user(c->wrapped[i], NULL);
		JS_FreeValue(c->js, w->anchor);
		for (k = 0; k < w->nm; k++)
			JS_FreeValue(c->js, w->members[k]);
		free(w->members);
		free(w);
	}
	free(c->wrapped);
	while (c->images) {
		struct imgres *r = c->images;

		c->images = r->next;
		free(r->data);
		free(r);
	}
	JS_FreeValue(c->js, c->docw);
	while (c->nmap--) {
		free(c->maps[c->nmap].scope);
		free(c->maps[c->nmap].from);
		free(c->maps[c->nmap].to);
	}
	free(c->maps);
	JS_FreeValue(c->js, c->proto_for);
	JS_FreeValue(c->js, c->dispatch);
	JS_FreeValue(c->js, c->tick);
	JS_FreeValue(c->js, c->names);
	JS_FreeValue(c->js, c->frame);
	JS_FreeValue(c->js, c->next_timer);
	JS_FreeValue(c->js, c->received);
	JS_FreeValue(c->js, c->wevent);
	JS_FreeValue(c->js, c->fmessage);
	JS_FreeValue(c->js, c->wsevent);
	JS_FreeValue(c->js, c->bcevent);
	JS_FreeValue(c->js, c->stevent);
	JS_FreeValue(c->js, c->swcreq);
	JS_FreeValue(c->js, c->api);
	/* requests still out: abandoned, their threads free them */
	{
		struct job *j, *next;
		struct sw_c_req *sr, *snx;

		pthread_mutex_lock(&jobs_lock);
		c->sw_scope[0] = '\0';
		for (sr = c->sw_in; sr; sr = snx) {
			snx = sr->next;
			sr->next = NULL;
			if (sr->orphaned) {
				sw_c_req_free(sr);
			} else {
				sr->done = 1;
				sr->handled = 0;
				pthread_cond_signal(&sr->cond);
			}
		}
		c->sw_in = c->sw_tail = NULL;
		for (sr = c->sw_inflight; sr; sr = snx) {
			snx = sr->next;
			sr->next = NULL;
			if (sr->orphaned) {
				sw_c_req_free(sr);
			} else {
				sr->done = 1;
				sr->handled = 0;
				pthread_cond_signal(&sr->cond);
			}
		}
		c->sw_inflight = NULL;
		{
			struct sctx **cp;
			for (cp = &all_ctxs; *cp; cp = &(*cp)->ctx_next)
				if (*cp == c) {
					*cp = c->ctx_next;
					break;
				}
			bcmsg_free_all(c->bc_in);
			c->bc_in = c->bc_tail = NULL;
			stmsg_free_all(c->st_in);
			c->st_in = c->st_tail = NULL;
		}
		for (j = all_jobs; j; j = j->anext)
			if (j->c == c)
				j->c = NULL;
		for (j = c->done; j; j = next) {
			next = j->next;
			job_free(j);
		}
		c->done = NULL;
		if (!c->self)
			wports_free_page(c);
		pthread_mutex_unlock(&jobs_lock);
	}
#ifdef SOIE_WASM
	soie_wamr_cleanup_ctx(c->js);
#endif
	soie_webaudio_cleanup_ctx(c->js);
	JS_FreeContext(c->js);
	JS_FreeRuntime(c->rt);
	/* no wrapper points to them any more */
	while (c->ndocs)
		soie_node_free(c->docs[--c->ndocs]);
	free(c->docs);
	free(c->url);
	free(c);
}

static void run(void *ctx, soie_node *el, const char *src, size_t len,
	const char *url, int module)
{
	struct sctx *c = ctx;
	char *code;
	JSValue v;

	/* an element's own text: inline, by the policies (one fetched
	 * was checked before its request) */
	if (el && !soie_element_get_attr(el, "src") &&
	    !csp_ok(c, SOIE_CSP_SCRIPT_ELEM, NULL,
		    soie_element_get_attr(el, "nonce"), src, len, 0, 0))
		return;
	if (!(code = malloc(len + 1)))
		abort();
	memcpy(code, src, len);
	code[len] = 0;
	c->deadline = now_ms() + RUN_MS;
	c->written = NULL;
	/* the elements parsed so far, by their id, for this script */
	if (JS_IsFunction(c->js, c->names))
		JS_FreeValue(c->js, JS_Call(c->js, c->names, JS_UNDEFINED, 0,
			NULL));
	v = eval_script(c->js, code, len, url, module);
	free(code);
	settle(c, v);
	c->deadline = 0;
}

static int event(void *ctx, soie_node *target, const soie_event *ev)
{
	struct sctx *c = ctx;
	JSValue args[3], init, v;
	int prevented = 0;

	c->deadline = now_ms() + RUN_MS;
	init = JS_NewObject(c->js);
	JS_SetPropertyStr(c->js, init, "clientX", JS_NewFloat64(c->js, ev->x));
	JS_SetPropertyStr(c->js, init, "clientY", JS_NewFloat64(c->js, ev->y));
	JS_SetPropertyStr(c->js, init, "button", JS_NewInt32(c->js,
		ev->button));
	JS_SetPropertyStr(c->js, init, "mods", JS_NewInt32(c->js, ev->mods));
	if (ev->key)
		JS_SetPropertyStr(c->js, init, "key", JS_NewString(c->js,
			ev->key));
	args[0] = target ? wrap(c, target) : JS_NULL;
	args[1] = JS_NewString(c->js, ev->type);
	args[2] = init;
	v = JS_Call(c->js, c->dispatch, JS_UNDEFINED, 3, args);
	if (!JS_IsException(v))
		prevented = JS_ToBool(c->js, v);
	settle(c, v);
	JS_FreeValue(c->js, args[0]);
	JS_FreeValue(c->js, args[1]);
	JS_FreeValue(c->js, args[2]);
	c->deadline = 0;
	return prevented;
}

/* A warning when the heap crosses a 32 MB step, up or down: what the
 * memory limit is near, and the wrappers and documents it holds; and a
 * collection past half of it */
static void heap_trees(struct sctx *c);

static void heap_watch(struct sctx *c)
{
	JSMemoryUsage u;
	char line[160];
	int step;

	if (now_ms() - c->heap_at < 10000)
		return;
	c->heap_at = now_ms();
	JS_ComputeMemoryUsage(c->rt, &u);
	/* past half the limit, the cycles (trees dropped) collected now,
	 * not when the threshold grown with the heap is reached */
	if ((size_t)u.malloc_size > memory_limit() / 2) {
		JS_RunGC(c->rt);
		JS_ComputeMemoryUsage(c->rt, &u);
	}
	step = (int)(u.malloc_size >> 25);
	if (step == c->heap_step && !getenv("SOIE_DEBUG_HEAP"))
		return;
	c->heap_step = step;
	snprintf(line, sizeof(line), "js heap %lld MB of %d: %lld objects, "
		"%zu nodes wrapped, %zu documents made",
		(long long)(u.malloc_size >> 20), (int)(memory_limit() >> 20),
		(long long)u.obj_count, c->nwrapped, c->ndocs);
	message(c, SOIE_MSG_WARN, line);
	if (getenv("SOIE_DEBUG_HEAP")) {
		heap_trees(c);
		/* what the heap is made of: objects, strings, bytecode... */
		JS_DumpMemoryUsage(stderr, &u, c->rt);
	}
}

/* $SOIE_DEBUG_HEAP: with each heap line, the trees out of the page its
 * wrappers still hold, the biggest first: what a page keeps that it
 * dropped (a cache, an observer, a listener of ours) */
static void heap_trees(struct sctx *c)
{
	struct { soie_node *root; size_t n; } top[8];
	char line[300];
	size_t i, k, nt = 0, out = 0;

	memset(top, 0, sizeof(top));
	for (i = 0; i < c->nwrapped; i++) {
		struct wref *w = soie_node_user(c->wrapped[i]);

		if (w->root == c->doc || w->root != w->n || !w->nm)
			continue;
		nt++;
		out += w->nm;
		for (k = 0; k < 8 && top[k].n >= w->nm; k++)
			;
		if (k < 8) {
			memmove(top + k + 1, top + k, (7 - k) * sizeof(*top));
			top[k].root = w->n;
			top[k].n = w->nm;
		}
	}
	snprintf(line, sizeof(line), "js heap: %zu trees out of the page "
		"hold %zu wrappers", nt, out);
	message(c, SOIE_MSG_WARN, line);
	for (k = 0; k < 8 && top[k].root; k++) {
		soie_node *r = top[k].root, *e = r;
		const char *id, *cl;

		/* a fragment: its first element tells what it was */
		while (e && soie_node_get_type(e) != SOIE_ELEMENT)
			e = soie_node_first_child(e);
		id = e ? soie_element_get_attr(e, "id") : NULL;
		cl = e ? soie_element_get_attr(e, "class") : NULL;
		snprintf(line, sizeof(line), "  %zu wrappers: %s<%s> "
			"id=%.40s class=%.80s", top[k].n,
			soie_node_get_type(r) == SOIE_ELEMENT ? "" : "fragment ",
			e ? soie_element_name(e) : "?", id ? id : "",
			cl ? cl : "");
		message(c, SOIE_MSG_WARN, line);
	}
}

static int tick(void *ctx)
{
	struct sctx *c = ctx;
	JSValue v;
	double d = -1, f = -1;
	int more;

	heap_watch(c);
	c->deadline = now_ms() + RUN_MS;
	sweep(c);
	more = deliver(c);
	deliver_workers(c);
	deliver_wports(c);
	deliver_bc(c);
	deliver_st(c);
	deliver_sw_reqs(c);
	if (more) {
		c->deadline = 0;
		return 0; /* yield to UI/STDIN, continue immediately next turn */
	}
	settle(c, JS_Call(c->js, c->tick, JS_UNDEFINED, 0, NULL));
	/* then the rendering step, its own microtasks after it */
	c->deadline = now_ms() + RUN_MS;
	v = JS_Call(c->js, c->frame, JS_UNDEFINED, 0, NULL);
	if (!JS_IsException(v))
		JS_ToFloat64(c->js, &f, v);
	settle(c, v);
	/* the next timer once all microtasks ran: they may set some */
	v = JS_Call(c->js, c->next_timer, JS_UNDEFINED, 0, NULL);
	if (!JS_IsException(v))
		JS_ToFloat64(c->js, &d, v);
	settle(c, v);
	if (f >= 0 && (d < 0 || f < d))
		d = f;
	c->deadline = 0;
	/* answers are looked for while requests are out */
	if (c->inflight && (d < 0 || d > 20))
		d = 20;
	/* and while workers run, their messages */
	if (c->workers && (d < 0 || d > WORKER_WAIT))
		d = WORKER_WAIT;
	return d < 0 ? -1 : d > 1e9 ? 1000000000 : (int)d;
}

static void post_message(void *ctx, unsigned int port_id,
	unsigned int source_win, soie_node *source_el, const char *origin,
	const void *bytes, size_t len, const unsigned int *ports, int nports)
{
	struct sctx *c = ctx;
	JSValue val, parr, args[6], v;
	int i;

	if (!c || !JS_IsFunction(c->js, c->fmessage))
		return;
	c->deadline = now_ms() + RUN_MS;
	val = (bytes && len > 0) ?
		JS_ReadObject(c->js, (const uint8_t *)bytes, len,
			JS_READ_OBJ_REFERENCE) : JS_UNDEFINED;
	if (JS_IsException(val)) {
		settle(c, val);
		c->deadline = 0;
		return;
	}
	parr = JS_NewArray(c->js);
	for (i = 0; i < nports; i++)
		JS_SetPropertyUint32(c->js, parr, (uint32_t)i,
			JS_NewFloat64(c->js, (double)ports[i]));
	args[0] = JS_NewFloat64(c->js, (double)port_id);
	args[1] = JS_NewFloat64(c->js, (double)source_win);
	args[2] = source_el ? wrap(c, source_el) : JS_NULL;
	args[3] = JS_NewString(c->js, origin ? origin : "");
	args[4] = val;
	args[5] = parr;
	v = JS_Call(c->js, c->fmessage, JS_UNDEFINED, 6, args);
	settle(c, v);
	for (i = 0; i < 6; i++)
		JS_FreeValue(c->js, args[i]);
	c->deadline = 0;
}

static void ws_dispatch(struct sctx *c, unsigned int ws_id, int kind,
	int code, int was_clean, const void *bytes, size_t len)
{
	JSValue args[5], v;
	int i;

	if (!c || !JS_IsFunction(c->js, c->wsevent))
		return;
	c->deadline = now_ms() + RUN_MS;
	args[0] = JS_NewFloat64(c->js, (double)ws_id);
	args[1] = JS_NewInt32(c->js, kind);
	args[2] = JS_NewInt32(c->js, code);
	args[3] = JS_NewBool(c->js, was_clean != 0);
	if (kind == SOIE_WS_BINARY)
		args[4] = JS_NewArrayBufferCopy(c->js,
			bytes ? (const uint8_t *)bytes : (const uint8_t *)"",
			len);
	else
		args[4] = JS_NewStringLen(c->js,
			bytes ? (const char *)bytes : "", len);
	v = JS_Call(c->js, c->wsevent, JS_UNDEFINED, 5, args);
	settle(c, v);
	for (i = 0; i < 5; i++)
		JS_FreeValue(c->js, args[i]);
	c->deadline = 0;
}

static void ws_event(void *ctx, unsigned int ws_id, int kind, int code,
	int was_clean, const void *bytes, size_t len)
{
	struct sctx *c = ctx;

	if (!c)
		return;
	if (c->workers) {
		struct wk *w;

		pthread_mutex_lock(&jobs_lock);
		for (w = c->workers; w; w = w->next) {
			if (wk_ws_has(w, ws_id)) {
				if (kind == SOIE_WS_CLOSE)
					wk_ws_del(w, ws_id);
				if (!w->done && !stopped(w) && !w->dropped) {
					struct wwsev *ev = malloc(sizeof(*ev) + len + 1);
					if (ev) {
						ev->next = NULL;
						ev->ws_id = ws_id;
						ev->kind = kind;
						ev->code = code;
						ev->was_clean = was_clean;
						ev->len = len;
						if (len && bytes)
							memcpy(ev->data, bytes, len);
						ev->data[len] = '\0';
						if (w->ws_tail)
							w->ws_tail->next = ev;
						else
							w->ws_in = ev;
						w->ws_tail = ev;
						pthread_cond_signal(&w->wake);
					}
				}
				pthread_mutex_unlock(&jobs_lock);
				return;
			}
		}
		pthread_mutex_unlock(&jobs_lock);
	}
	ws_dispatch(c, ws_id, kind, code, was_clean, bytes, len);
}

static struct soie_ext_script hooks = {
	{ SOIE_EXT_ABI, sizeof(hooks), SOIE_EXT_SCRIPT, "quickjs", NULL },
	start, stop, run, event, tick, post_message, ws_event
};

int soie_ext_init(void)
{
	soie_sw_set_hooks(sw_c_fetch_hook, sw_c_cancel_hook);
	return soie_ext_register(&hooks.base);
}
