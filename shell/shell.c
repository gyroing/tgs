/*
 * The browser's shell: page views (struct shell), each with its page,
 * resources, history, forms, scripts and find, on libsoie, without a
 * toolkit (shell.h).
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _GNU_SOURCE		/* dladdr() */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <sys/stat.h>
#include <png.h>
#if defined(__GLIBC__) && !defined(SOIE_NO_NLS)
#include <libintl.h>
#endif
#include <soie/soie.h>
#include "net.h"
#include "ws.h"
#include "fetch.h"
#include "shell.h"
#include "settings.h"
#include "auth.h"
#include "pass.h"
#include "cache.h"
#include "debug.h"

#define HOME SHELL_HOME
/* The pages' texts: translated when the front set a locale (po/) */
#if defined(__GLIBC__) && !defined(SOIE_NO_NLS)
#define _(s) dgettext("soie", s)
#else
#define _(s) (s)
#endif
#define N_(s) s

static int is_home_url(const char *url)
{
	return url && (!strcasecmp(url, HOME) || !strcasecmp(url, "about:soie"));
}

static const char home_html[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>TGS</title><style>"
	"body{font-family:sans-serif;background:#12161f;color:#e6ebf2;margin:0;padding:10px 14px}"
	".wrap{max-width:560px;margin:0 auto}"
	".brand{text-align:center;margin:2px 0 10px}"
	".brand h1{margin:0;font-size:26px;letter-spacing:4px;color:#ffd166}"
	".brand p{margin:2px 0 0;color:#8e9db2;font-size:12px}"
	".search{display:flex;gap:8px;margin:0 0 14px}"
	".search input{flex:1;padding:6px 10px;background:#1c2331;color:#f0f4fa;"
	"border:1px solid #354259;border-radius:4px;font-size:13px}"
	".search button{padding:6px 14px;background:#2b6cb0;color:#ffffff;"
	"border:1px solid #3c82cc;border-radius:4px;font-size:13px;font-weight:bold}"
	".links{display:flex;gap:10px;justify-content:center;flex-wrap:wrap;margin:0 0 12px}"
	".links a{padding:4px 12px;background:#1a202c;border:1px solid #2d3748;"
	"border-radius:4px;color:#7cc4ff;text-decoration:none;font-size:13px}"
	".card{background:#181e29;border:1px solid #283142;border-radius:6px;padding:8px 12px}"
	".card h2{margin:0 0 6px;font-size:12px;color:#ffd166;letter-spacing:1px}"
	".row{margin:3px 0;font-size:12px;color:#b8c4d4;line-height:1.5}"
	".k{color:#ffe082;font-weight:bold}"
	"@media (prefers-color-scheme: light){"
	"body{background:#f5f7fb;color:#1a202c}"
	".brand h1{color:#2b6cb0}.brand p{color:#4a5568}"
	".search input{background:#ffffff;color:#1a202c;border-color:#cbd5e0}"
	".links a{background:#ffffff;border-color:#cbd5e0;color:#2b6cb0}"
	".card{background:#ffffff;border-color:#d8e0ea}.card h2{color:#2b6cb0}"
	".row{color:#2d3748}.k{color:#1a365d}}"
	"</style></head><body><div class=\"wrap\">"
	"<div class=\"brand\"><h1>TGS</h1><p>Terminal Graphical Browser</p></div>"
	"<form class=\"search\" action=\"https://www.google.com/search\" method=\"get\">"
	"<input type=\"text\" name=\"q\" placeholder=\"Search the web or press Ctrl+L for URL...\">"
	"<button type=\"submit\">Search</button></form>"
	"<div class=\"links\">"
	"<a href=\"tgs:bookmarks\">Bookmarks</a>"
	"<a href=\"tgs:history\">History</a>"
	"<a href=\"about:settings\">Settings</a>"
	"<a href=\"tgs:help\">Help</a></div>"
	"<div class=\"card\"><h2>SHORTCUTS (Works in TTY, SSH, Termux &amp; FA/AR/RU layouts)</h2>"
	"<div class=\"row\"><span class=\"k\">F1 / Ctrl+G ?</span> Help &amp; Command Palette &nbsp; "
	"<span class=\"k\">Ctrl+G &lt;key&gt;</span> Universal TTY Leader</div>"
	"<div class=\"row\"><span class=\"k\">Ctrl+L / F6</span> Address &nbsp; "
	"<span class=\"k\">Ctrl+T</span> New Tab &nbsp; "
	"<span class=\"k\">Ctrl+W</span> Close &nbsp; "
	"<span class=\"k\">Ctrl+G u</span> Reopen</div>"
	"<div class=\"row\"><span class=\"k\">Ctrl+E / F4</span> Tabs &nbsp; "
	"<span class=\"k\">Alt+1..9</span> Jump &nbsp; "
	"<span class=\"k\">Ctrl+B / Ctrl+N</span> Back/Fwd &nbsp; "
	"<span class=\"k\">Ctrl+G m</span> Bookmark</div>"
	"<div class=\"row\"><span class=\"k\">Ctrl+F / /</span> Find &nbsp; "
	"<span class=\"k\">Ctrl+R / F5</span> Reload &nbsp; "
	"<span class=\"k\">F12 / Ctrl+G s</span> Settings &nbsp; "
	"<span class=\"k\">Ctrl+Q</span> Quit</div>"
	"</div></div></body></html>";

/*
 * Resources of the current page, fetched once, in the background:
 * the page's style sheets and scripts first, then the rest.
 */
enum { K_DOC, K_STYLE, K_SCRIPT, K_IMAGE };	/* job kinds */
#define PRECONNECT 3	/* connections opened ahead to a page's server */
enum { R_PENDING, R_DONE, R_FAILED, R_GIVEN };	/* GIVEN: to the engine */
struct res {
	char *url;
	char *data;
	char *headers;		/* its answer's, for the scripts' requests
				 * (CORS is decided from them); may be NULL */
	size_t len;
	int state, kind;
};

/* Loading stages: the page's bytes, its style sheets (the first paint
 * waits for them), its scripts (they run in order once all are here) */
enum { L_NONE, L_DOC, L_STYLE, L_SCRIPTS };

/* A row of a select's pop-up list: an option, or an optgroup's label */
enum { R_LABEL = 1, R_OFF = 2, R_IN = 4 };	/* label, disabled, indented */
struct poprow {
	soie_node *opt;		/* the option, the optgroup of a label */
	soie_node *div;		/* its line in the list's page */
	int kind;		/* R_* */
	float y, h;		/* the line's, in the list's page */
};

/*
 * An iframe of the page (DECISIONS "Iframes"): its page is a shell of
 * its own, without scripts, that the page's shell ticks, paints into
 * px and gives the input to; the engine shows px in the iframe's box.
 */
#define FRAMES_MAX 32	/* iframes loaded in a page */
#define FRAMES_DEPTH 3	/* iframes in iframes */
/* What a sandbox attribute allows (none: all) */
enum { SB_TOP = 1, SB_POPUPS = 2, SB_FORMS = 4, SB_SCRIPTS = 8, SB_ALL = 15 };

/* Queued cross-frame postMessage or transferred MessagePort message */
struct xmsg {
	struct xmsg *next;
	unsigned int port_id;	/* 0: window message; >0: target MessagePort id */
	unsigned int source_win;
	char *origin;
	char *target_origin;
	unsigned char *data;
	size_t len;
	unsigned int *ports;
	int nports;
};

/* Cross-context MessagePort endpoint table entry */
struct xport {
	unsigned int id;
	unsigned int peer_id;
	unsigned int owner_win;	/* 0: closed / owner shell freed */
};

struct frame {
	soie_node *doc, *el;	/* the iframe, in that page */
	struct shell *kid;	/* its page; NULL: none (yet) */
	unsigned int win_id;	/* stable WindowProxy id across loads */
	int tried;		/* loaded from src, or found nothing to load */
	int loaded;		/* load event fired on el for current kid */
	char *src;		/* its src, or srcdoc's text, when loaded */
	int srcdoc;
	int box[4];		/* its content box at the last paint, x y w h
				 * in page px */
	unsigned char *px;	/* the kid's pixels, w x h */
	int w, h;
	int stale;		/* px is to paint again */
	struct xmsg *inbox, *inbox_tail;
};

struct shell {
	int skip_iframe_text;
	struct {
		char url[4096];
		soie_node *doc;
		float height;
		int scroll;
		struct res *res;
		int nres;
		struct { soie_node *el; char *path; } *uploads;
		int nuploads;
		char *user_css;		/* from the content extensions */
		unsigned gen;		/* each load's, unique among the
					 * shells: older jobs drop */
		int loading;		/* L_* */
		int push;		/* the history action of the load */
		char *want;		/* the URL being loaded */
		int restyle, relayout;	/* late style sheets, late images */
		double laid_out;	/* when the last pass ended (layout,
					 * then its paint), for throttling */
		double cost;		/* what it took, in seconds */
		int cost_open;		/* ...its paint is still to come */
		soie_node *old;		/* on screen until the new one is
					 * laid out */
		int old_scroll;
		double t_load;		/* when the load started, for
					 * debugging */
		int done;		/* everything in: told once */
		float dirty[4];		/* page rectangle of the players'
					 * frames */
		int level;		/* NET_*: where the page came from */
		int play;		/* a film opened by its address: to
					 * start once laid out */
		int js_can_back, js_can_fwd;
	} page;
	struct shell_ui ui;
	void *ui_data;
	soie_script_host host;	/* data: the shell */
	struct shell *next;	/* all of them */
	struct job *inbox;	/* finished jobs of its page, in order */
	int in_style;		/* page_fetch() called by the cascade */
	struct job *deferred;	/* a page that came while scripts ran */
	struct {
		char *url[256];
		int scroll[256];
		int n, cur;
	} hist;
	soie_node *focus;	/* focused page control */
	int caret;
	int anchor;		/* its selection from there to the caret */
	int fdrag;		/* the button pressed in it selects there */
	int view_w, view_h;
	float zoom;		/* the page's, 1 */
	int dark;		/* prefers-color-scheme: dark */
	int private;		/* SOIE_REQ_PRIVATE: a private window */
	int reload;		/* the next load is the user's reload */
	int pending_guard;	/* pending_nav is the page's own: guarded */
	int pending_submit;	/* a script's form.submit() to carry out */
	int quiet_submit;	/* ...without a submit event */
	int nav_guard;		/* the next load is a form the page sends:
				 * its guard (SOIE_REQ_NO_LAN...) */
	/* The front's pixels are B G R A (shell_bgra()); what shell_paint()
	 * showed last, at which scroll and document generation */
	int bgra, painted_scroll;
	soie_node *painted;
	unsigned long painted_gen;
	unsigned long painted_scrolls;	/* soie_layout_scrolls() then */
	/* Something changed that the engine's damage does not see: a page,
	 * a stage, a resource (images, fonts), another size */
	int damage_full;
	char title[512];	/* the one the front shows */
	int scripts;		/* 0: no JavaScript */
	char *pending_nav;	/* a script's navigation, done after it */
	char *pending_open;	/* a script's new window, after it too */
	char *drop_path;	/* temporary local path during shell_drop_file() */
	int in_input;		/* in the user's click or key */
	int hidden;		/* out of sight: shell_visible() */
	soie_node *pressed;	/* the page's document while a button is
				 * down on it: mouseup comes at the release */
	int press_md;		/* its mousedown was cancelled: no selection */
	/* the press' target and place: its click ran at the press, its
	 * default action may have hidden what was under the pointer (a
	 * menu's overlay): the release where it was goes to it as well */
	soie_node *press_node;
	int press_x, press_y;
	struct frame *press_frame;
	int pending_replace;
	char *refresh_url;	/* <meta http-equiv=refresh> */
	double refresh_at;
	/* The page that asked for a login (about:auth): its URL, its form
	 * body, the server's realm, its own 401 page for Cancel */
	struct {
		char *url, *post, *realm, *body;
		size_t len;
		char type[128], charset[64];
	} auth;
	/* Find in the page: the text, the current match (from 1), its
	 * rect */
	struct {
		char *text;
		int cur, n;
		float x, y, w, h;
	} found;
	/* The selection: its page points (where the button went down,
	 * where it is), its unit, its rects (n -1: to find again) */
	struct {
		soie_node *doc;
		float pt[4];
		int unit, n, cap;
		float *r;
	} sel;
	/* The pop-up list of a select, when open: a little page of its
	 * options that paint_view() paints over the page, the shell's
	 * clicks, keys and wheel going to it first (pop_*()) */
	struct {
		soie_node *sel;		/* NULL: closed */
		soie_node *page;	/* the document of sel */
		soie_node *doc;		/* the list */
		struct poprow *row;
		int n, cur;		/* rows, the highlighted one or -1 */
		char *src;		/* its HTML: other options close it */
		unsigned long gen;	/* the page's when it was checked */
		int page_scroll;	/* the page scrolled: it closes */
		int x, y, w, h;		/* in the view, its border included */
		int scroll, height;	/* the list's own, its page's height */
		int bar;		/* the scroll bar's width, 0 for none */
		int mx, my;		/* the pointer, last seen */
		int dark;
		int dmg[4], dirty;	/* to paint again: x0 y0 x1 y1 */
		int ate;		/* the last click was its */
		soie_node *want;	/* to open once scripts ran */
	} pop;
	/* Type-ahead in a select: what was typed, when last */
	struct {
		char s[64];
		size_t len;
		double at;
	} ta;
	char loading_text[64];	/* shell_loading()'s */
	struct download *page_dl;	/* the page load's, its job's */
	/* Iframes: an iframe's page knows its parent; a page its frames,
	 * the one that has the keys, what of them is to paint again */
	struct shell *parent;
	int depth;		/* iframes above it, 0 for a view */
	int sandbox;		/* SB_*: what its iframe allows it */
	int frame_guard;	/* its parent's guard: SOIE_REQ_NO_* */
	struct frame frames[FRAMES_MAX];
	int nframes;
	unsigned long frames_gen;	/* document gen at last DOM iframe scan */
	struct frame *kfocus;
	int fdirty;		/* fdmg is to paint: page px x0 y0 x1 y1 */
	int fdmg[4];
	unsigned int win_id;	/* unique window id for cross-frame messaging */
	unsigned int opener_win; /* window.opener win_id (0 if none) */
	struct xmsg *msg_inbox, *msg_tail;
	char ws_origin[300];	/* immutable snapshot for worker-thread ws_open */
	char ws_fp[4096];
	int mx, my;		/* the pointer, last seen: for the wheel */
};

/* A download: a page load that was not a page. They are the process's:
 * one goes on when the shell it came from is freed. */
struct sdl {
	unsigned id;
	struct shell *s;	/* where it came from, NULL once freed */
	struct download *d;	/* its job's, until the job is collected */
	char *url;
	char dest[4096];	/* "" when cancelled */
	long long told;		/* bytes last told the front */
	double told_at;
	struct sdl *next;
};
static unsigned dl_ids;
static struct sdl *downloads;
static struct sdl *dl_new(struct shell *s, struct download *d,
	const char *url, const char *headers, const char *type,
	long long total);
static const char *dl_write(const char *path, const void *body,
	size_t len);
static void dl_end(struct sdl *x, const char *err);
static struct {
	void (*progress)(void *data, unsigned id, long long got,
		long long total);
	void (*done)(void *data, unsigned id, const char *error);
	void *data;
} dl_ui;

/* Shared by the shells: the fetch threads, their descriptor */
static int fetch_fd = -1;	/* readable when jobs finish */
static pthread_t main_thread;	/* the shells': scripts' background
				 * requests come from others */
static struct shell *shells;
static unsigned gens;		/* the last load's gen */
static unsigned int next_win_id;
static unsigned int next_port_id;
static struct xport *xports;
static size_t nxports, capxports;

static int page_changed(struct shell *s);
static void frames_free(struct shell *s);
static int has_node(soie_node *root, const soie_node *want);
static void xmsg_free_list(struct xmsg *m);
static void xports_drop_owner(unsigned int win_id);
static void deliver_messages(struct shell *s);
static void deliver_ws_events(struct shell *s);
static unsigned int js_frame_info(void *data, unsigned int *parent_win,
	unsigned int *top_win, char *name, size_t name_sz,
	char *referrer, size_t ref_sz);
static unsigned int js_frame_win(void *data, soie_node *iframe_el);
static unsigned int js_frame_lookup(void *data, unsigned int win_id,
	const char *key, int index);
static int js_frame_count(void *data, unsigned int win_id);
static int js_frame_closed(void *data, unsigned int win_id);
static int js_frame_post(void *data, unsigned int target_win,
	const char *target_origin, const void *bytes, size_t len,
	const unsigned int *ports, int nports);
static int js_port_pair(void *data, unsigned int *id1, unsigned int *id2);
static int js_port_post(void *data, unsigned int port_id,
	const void *bytes, size_t len,
	const unsigned int *ports, int nports);
static void js_port_close(void *data, unsigned int port_id);
static unsigned int js_ws_open(void *data, const char *url,
	const char *protocols);
static int js_ws_send(void *data, unsigned int ws_id, const void *bytes,
	size_t len, int binary);
static void js_ws_close(void *data, unsigned int ws_id, int code,
	const char *reason);
static const unsigned char *frame_px(void *data, soie_node *el,
	const float *box, int bgra, int *w, int *h);
static const char *site_of(struct shell *s);
static const char *link_target(struct shell *s, soie_node *a);
static void frame_navigate_up(struct shell *s, const char *target,
	const char *href);
static void pop_close(struct shell *s);

/* Fetching */

static double now_s(void);

/* URL schemes of the front's own (toile://), answered in this thread */
#define NSCHEMES 8
static struct {
	char name[32];
	shell_scheme_fn fn;
	void *data;
} schemes[NSCHEMES];
static int nschemes;

void shell_scheme(const char *name, shell_scheme_fn fn, void *data)
{
	int i;

	for (i = 0; i < nschemes && strcasecmp(schemes[i].name, name); i++)
		;
	if (i == nschemes) {
		if (nschemes == NSCHEMES || strlen(name) >= sizeof(
		    schemes[0].name))
			return;
		nschemes++;
	}
	snprintf(schemes[i].name, sizeof(schemes[i].name), "%s", name);
	schemes[i].fn = fn;
	schemes[i].data = data;
}

/* The front's scheme of url, -1 when it has none */
static int scheme_of(const char *url)
{
	size_t n = strcspn(url, ":");
	int i;

	if (!url[n])
		return -1;
	for (i = 0; i < nschemes; i++)
		if (strlen(schemes[i].name) == n &&
		    !strncasecmp(url, schemes[i].name, n))
			return i;
	return -1;
}

/*
 * The flags of the page's requests: its window's jar, and the private
 * network guard: a page asks for nothing more private than itself, a
 * public page nothing of the local network or of this machine (its
 * router, printer, a model server on localhost), a local network page
 * nothing of this machine. What the user types is not guarded.
 */
static int headers_coi(const char *h)
{
	int coop = 0, coep = 0;

	for (; h && *h; h = strchr(h, '\n') ? strchr(h, '\n') + 1 : NULL) {
		const char *v;
		size_t n;

		if (!strncasecmp(h, "cross-origin-opener-policy:", 27)) {
			v = h + 27;
			while (*v == ' ' || *v == '\t') v++;
			n = strcspn(v, "; \t\r\n");
			if ((n == 11 && !strncasecmp(v, "same-origin", 11)) ||
			    (n == 21 && !strncasecmp(v, "same-origin-plus-coep", 21)))
				coop = 1;
		} else if (!strncasecmp(h, "cross-origin-embedder-policy:", 29)) {
			v = h + 29;
			while (*v == ' ' || *v == '\t') v++;
			n = strcspn(v, "; \t\r\n");
			if ((n == 12 && !strncasecmp(v, "require-corp", 12)) ||
			    (n == 14 && !strncasecmp(v, "credentialless", 14)))
				coep = 1;
		}
	}
	return coop && coep;
}

static int page_flags(struct shell *s)
{
	return s->private | s->frame_guard | (s->page.level == NET_PUBLIC ?
		SOIE_REQ_NO_LAN : s->page.level == NET_LAN ?
		SOIE_REQ_NO_LOOPBACK : 0);
}

/*
 * May the page at from have url? A front's scheme is for the front and
 * its own pages (what the user types, a toile:// page's links), never
 * for the web's (WebKit's display isolated schemes). file:// alike: a
 * link, a script, a refresh or a form of a web page never opens a
 * local file, only the user and local pages do. about:settings is the
 * user's and its own: a page that could post to it would change them.
 */
static int scheme_allowed(const char *from, const char *url)
{
	int k = scheme_of(url);

	if (!from || !*from)
		return 1;
	if (settings_url(url))
		return settings_url(from) || is_home_url(from) ||
			!strncasecmp(from, "tgs:", 4);
	if (!strncasecmp(url, "tgs:", 4) &&
	    (settings_url(from) || is_home_url(from)))
		return 1;
	if (auth_url(url))
		return auth_url(from);
	if (!strncasecmp(url, "file:", 5))
		return !strncasecmp(from, "file:", 5);
	return k < 0 || scheme_of(from) == k;
}

/* The answer of the front's scheme k for url, as a finished job */
static void scheme_answer(int k, const char *url, struct job *j)
{
	char *body = NULL;
	size_t len = 0;

	memset(j, 0, sizeof(*j));
	j->url = (char *)url;
	snprintf(j->r.url, sizeof(j->r.url), "%s", url);
	if (schemes[k].fn(schemes[k].data, url, &body, &len, j->r.type,
	    sizeof(j->r.type)) || !body) {
		free(body);
		snprintf(j->r.error, sizeof(j->r.error), N_("not found"));
		return;
	}
	j->ok = 1;
	j->r.status = 200;
	j->r.body = body;
	j->r.len = len;
	if (!*j->r.type)
		strcpy(j->r.type, "text/html");
	/* "text/html; charset=utf-8": the type, the charset apart */
	{
		char *c = strchr(j->r.type, ';'), *cs;

		if (c) {
			if ((cs = strstr(c, "charset=")))
				snprintf(j->r.charset, sizeof(j->r.charset),
					"%.*s", (int)strcspn(cs + 8, " ;"),
					cs + 8);
			while (c > j->r.type && c[-1] == ' ')
				c--;
			*c = '\0';
		}
	}
}

/* Ask for a resource: the front's scheme at once, else the network. */
static void res_fetch(struct shell *s, struct res *r, int urgent)
{
	int k = scheme_of(r->url);
	struct job j;

	if (k < 0) {
		fetch_add(r->url, NULL, site_of(s), r->kind, s->page.gen,
			urgent, page_flags(s), NULL);
		return;
	}
	if (!scheme_allowed(s->page.url, r->url)) {
		r->state = R_FAILED;
		return;
	}
	scheme_answer(k, r->url, &j);
	r->state = j.ok ? R_DONE : R_FAILED;
	r->data = j.r.body;
	r->len = j.r.len;
}

static struct res *res_find(struct shell *s, const char *url)
{
	int i;

	for (i = 0; i < s->page.nres; i++)
		if (!strcmp(s->page.res[i].url, url))
			return &s->page.res[i];
	return NULL;
}

/* Queue a resource of the page; urgent unless it is an image. */
static struct res *res_add(struct shell *s, const char *url, int kind)
{
	struct res *r;

	s->page.res = realloc(s->page.res, (size_t)(s->page.nres + 1) *
		sizeof(*s->page.res));
	if (!s->page.res)
		abort();
	r = &s->page.res[s->page.nres++];
	memset(r, 0, sizeof(*r));
	r->url = strdup(url);
	r->kind = kind;
	r->state = R_PENDING;
	res_fetch(s, r, kind != K_IMAGE);
	return r;
}

static int res_pending(struct shell *s, int kind)
{
	int i, n = 0;

	for (i = 0; i < s->page.nres; i++)
		if (s->page.res[i].state == R_PENDING &&
		    (kind < 0 || s->page.res[i].kind == kind))
			n++;
	return n;
}

/*
 * The engine's fetch: what has arrived, or "later" while it is on its
 * way (the engine asks again after the next restyle or relayout).
 */
extern int soie_blob_get(const char *url, char **buf, size_t *len);
extern unsigned long soie_blob_generation(void);
extern int soie_sw_fetch(const char *url, const char *method,
	const char *headers, int *out_status, char **out_headers,
	char **out_body, size_t *out_len);

static int page_fetch(void *data, const char *url, char **buf, size_t *len)
{
	struct shell *s = data;
	struct res *r;

	if (!strncasecmp(url, "blob:", 5))
		return soie_blob_get(url, buf, len);
	r = res_find(s, url);

	if (r && r->state == R_GIVEN) {
		/* asked twice: fetch it again */
		r->state = R_PENDING;
		res_fetch(s, r, 0);
	}
	if (!r)
		r = res_add(s, url, s->in_style ? K_STYLE : K_IMAGE);
	if (r->state == R_PENDING)
		return SOIE_FETCH_LATER;
	if (r->state == R_FAILED || !r->data)
		return -1;
	if (r->kind == K_IMAGE) {
		/* the engine keeps images: no second copy here */
		*buf = r->data;
		*len = r->len;
		r->data = NULL;
		r->state = R_GIVEN;
		return 0;
	}
	*buf = malloc(r->len + 1);
	if (!*buf)
		abort();
	memcpy(*buf, r->data, r->len);
	*len = r->len;
	return 0;
}

static void drop_resources(struct shell *s)
{
	int i;

	for (i = 0; i < s->page.nres; i++) {
		free(s->page.res[i].url);
		free(s->page.res[i].data);
		free(s->page.res[i].headers);
	}
	free(s->page.res);
	s->page.res = NULL;
	s->page.nres = 0;
	for (i = 0; i < s->page.nuploads; i++)
		free(s->page.uploads[i].path);
	free(s->page.uploads);
	s->page.uploads = NULL;
	s->page.nuploads = 0;
}

/* DOM helpers */

static soie_node *find_tag(soie_node *n, const char *tag)
{
	soie_node *c, *r;

	if (soie_node_get_type(n) == SOIE_ELEMENT &&
	    !strcmp(soie_element_name(n), tag))
		return n;
	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c))
		if ((r = find_tag(c, tag)))
			return r;
	return NULL;
}

static soie_node *find_id(soie_node *n, const char *id)
{
	soie_node *c, *r;
	const char *a;

	if (soie_node_get_type(n) == SOIE_ELEMENT &&
	    (((a = soie_element_get_attr(n, "id")) && !strcmp(a, id)) ||
	     (!strcmp(soie_element_name(n), "a") &&
	      (a = soie_element_get_attr(n, "name")) && !strcmp(a, id))))
		return n;
	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c))
		if ((r = find_id(c, id)))
			return r;
	return NULL;
}

static void text_of(soie_node *n, char *out, size_t size)
{
	soie_node *c;
	size_t len = strlen(out);

	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c)) {
		if (soie_node_get_type(c) == SOIE_TEXT) {
			size_t k;
			const char *d = soie_node_data(c, &k);

			if (len + k >= size)
				k = size - len - 1;
			memcpy(out + len, d, k);
			len += k;
			out[len] = '\0';
		} else {
			text_of(c, out, size);
			len = strlen(out);
		}
	}
}

/* A text field's value, kept in its value attribute: a <textarea> not
 * edited yet starts from the text inside it */
static int ce_state(soie_node *n)
{
	const char *ce;

	if (!n || soie_node_get_type(n) != SOIE_ELEMENT)
		return 0;
	ce = soie_element_get_attr(n, "contenteditable");
	if (!ce)
		return 0;
	if (!strcasecmp(ce, "false"))
		return -1;
	if (!*ce || !strcasecmp(ce, "true") || !strcasecmp(ce, "plaintext-only"))
		return 1;
	return 0;
}

static soie_node *editable_host(soie_node *n)
{
	soie_node *host = NULL, *p = n;

	while (p) {
		if (soie_node_get_type(p) == SOIE_ELEMENT) {
			int st = ce_state(p);

			if (st < 0)
				break;
			if (st > 0)
				host = p;
		}
		p = soie_node_parent(p);
	}
	return host;
}

static int is_editable_host(soie_node *n)
{
	return n && editable_host(n) == n;
}

static void set_editable_text(soie_node *doc, soie_node *el, const char *txt)
{
	soie_node *ch;

	while ((ch = soie_node_first_child(el)))
		soie_node_remove(ch);
	if (txt && *txt) {
		soie_node *tn = soie_text_new(doc, txt, strlen(txt));

		if (tn)
			soie_node_append(el, tn);
	}
}

static const char *field_value(soie_node *el)
{
	const char *v;

	if (is_editable_host(el)) {
		static char *ce_buf;
		static size_t ce_cap;

		if (!ce_buf) {
			ce_cap = 1 << 20;
			ce_buf = malloc(ce_cap);
			if (!ce_buf)
				abort();
		}
		ce_buf[0] = '\0';
		text_of(el, ce_buf, ce_cap);
		return ce_buf;
	}
	v = soie_element_get_attr(el, "value");

	if (!v && !strcmp(soie_element_name(el), "textarea")) {
		size_t max = 4 << 20;
		char *t = malloc(max);

		if (!t)
			abort();
		*t = '\0';
		text_of(el, t, max);
		soie_element_set_attr(el, "value", t);
		free(t);
		v = soie_element_get_attr(el, "value");
	}
	return v ? v : "";
}

/* The node above n on an event's way (DOM "get the parent"): the slot
 * that shows it, else its parent, the host for a shadow root */
static soie_node *up(soie_node *n)
{
	soie_node *p = soie_assigned_slot(n);

	if (p || (p = soie_node_parent(n)))
		return p;
	return soie_shadow_host(n);
}

/* The element of that tag around n, as the user sees it: a link or a
 * button around the slot that shows n, around the host of n's shadow
 * tree */
static soie_node *ancestor(soie_node *n, const char *tag)
{
	for (; n; n = up(n)) {
		if (soie_node_get_type(n) != SOIE_ELEMENT) {
			if (!soie_shadow_host(n))
				break;
		} else if (!strcmp(soie_element_name(n), tag)) {
			return n;
		}
	}
	return NULL;
}

/* The form of control n: one around it in its own tree only (a control
 * of a shadow tree is not in a form outside it) */
static soie_node *form_of(soie_node *n)
{
	for (; n && soie_node_get_type(n) == SOIE_ELEMENT;
	     n = soie_node_parent(n))
		if (!strcmp(soie_element_name(n), "form"))
			return n;
	return NULL;
}

/* Scripts */

static void clamp_scroll(struct shell *s);
static void set_title(struct shell *s);
static void navigate_to(struct shell *s, const char *href, int replace);
static void submit(struct shell *s, soie_node *form, soie_node *submitter);
static void save_form_login(struct shell *s, soie_node *form);
static void autofill_page(struct shell *s, int with_events);

/* The first element of doc that has attribute name */
static soie_node *marked(soie_node *doc, const char *name)
{
	soie_node *n = doc ? soie_node_first_child(doc) : NULL;

	while (n) {
		if (soie_node_get_type(n) == SOIE_ELEMENT &&
		    soie_element_get_attr(n, name))
			return n;
		if (soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n && n != doc && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = n && n != doc ? soie_node_next_sibling(n) : NULL;
	}
	return NULL;
}

/* page.url in the history: a new entry (push 1), the current one's
 * (push 2), none (0) */
static void hist_note(struct shell *s, int push)
{
	int i;

	if (push == 2 && s->hist.cur >= 0) {
		free(s->hist.url[s->hist.cur]);
		s->hist.url[s->hist.cur] = strdup(s->page.url);
		s->hist.scroll[s->hist.cur] = 0;
	} else if (push) {
		for (i = s->hist.cur + 1; i < s->hist.n; i++)
			free(s->hist.url[i]);
		if (s->hist.cur + 1 >= 256) {
			free(s->hist.url[0]);
			memmove(s->hist.url, s->hist.url + 1,
				255 * sizeof(char *));
			memmove(s->hist.scroll, s->hist.scroll + 1,
				255 * sizeof(int));
			s->hist.cur--;
		}
		s->hist.cur++;
		s->hist.url[s->hist.cur] = strdup(s->page.url);
		s->hist.scroll[s->hist.cur] = 0;
		s->hist.n = s->hist.cur + 1;
	}
}

/* history.pushState(), replaceState(): the address only, no load */
static void js_url(void *data, const char *url, int push)
{
	struct shell *s = data;
	int has_flags = (push & 8) != 0;
	int do_push = (push & 1) != 0;

	if (has_flags) {
		s->page.js_can_back = (push & 2) != 0;
		s->page.js_can_fwd = (push & 4) != 0;
	}
	if (!strcmp(url, s->page.url))
		return;
	if (!soie_url_rewritable(s->page.url, url)) {
		debug(1, "not this page's address: %s", url);
		return;
	}
	debug(2, "url %s%s", url, do_push ? "" : " (replaced)");
	snprintf(s->page.url, sizeof(s->page.url), "%s", url);
	hist_note(s, has_flags ? 2 : (do_push ? 1 : 2));
	debug_page(s->page.url);
	s->ui.address(s->ui_data, s->page.url);
}

static void js_navigate(void *data, const char *url, int replace)
{
	struct shell *s = data;

	if (replace == 3) {
		/* form.submit(): the form the script marked, sent by the
		 * shell as a click on its button would (a POST is guarded) */
		s->pending_submit = 1;
		return;
	}
	if (replace == 2) {
		/* a new window: for the user's click or key only, as
		 * browsers block pop-ups */
		if (!s->in_input) {
			debug(1, "no window without a click: %s", url);
			return;
		}
		if (s->ui.open) {
			free(s->pending_open);
			s->pending_open = strdup(url);
			return;
		}
		replace = 0;
	}
	free(s->pending_nav);
	s->pending_nav = strdup(url);
	s->pending_replace = replace;
	/* without a click or a key of the user it is the page's own
	 * request: guarded as such */
	s->pending_guard = !s->in_input;
}

/* <a download> to bytes the page holds (blob:, data:): a download
 * written at once, named by the link (else "download") */
static void js_download(void *data, const char *url, const char *name,
	const char *type, const void *bytes, size_t len)
{
	struct shell *s = data;
	char h[600], *p;
	struct sdl *x;

	snprintf(h, sizeof(h), "filename=\"%.500s\"", *name ? name :
		"download");
	for (p = h + 10; p[1]; p++)
		if (*p == '"' || *p == '\r' || *p == '\n')
			*p = '_';
	x = dl_new(s, NULL, url, h, type, (long long)len);
	dl_end(x, *x->dest ? dl_write(x->dest, bytes, len) : "cancelled");
}

static const char *file_basename(const char *path)
{
	const char *p = path, *s;

	if (!path)
		return "";
	for (s = path; *s; s++)
		if (*s == '/' || *s == '\\')
			p = s + 1;
	return p;
}

static const char *guess_mime(const char *path)
{
	const char *dot = path ? strrchr(path, '.') : NULL;

	if (!dot)
		return "application/octet-stream";
	if (!strcasecmp(dot, ".png")) return "image/png";
	if (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg")) return "image/jpeg";
	if (!strcasecmp(dot, ".gif")) return "image/gif";
	if (!strcasecmp(dot, ".webp")) return "image/webp";
	if (!strcasecmp(dot, ".svg")) return "image/svg+xml";
	if (!strcasecmp(dot, ".ico")) return "image/x-icon";
	if (!strcasecmp(dot, ".bmp")) return "image/bmp";
	if (!strcasecmp(dot, ".pdf")) return "application/pdf";
	if (!strcasecmp(dot, ".txt") || !strcasecmp(dot, ".log")) return "text/plain";
	if (!strcasecmp(dot, ".md")) return "text/markdown";
	if (!strcasecmp(dot, ".html") || !strcasecmp(dot, ".htm")) return "text/html";
	if (!strcasecmp(dot, ".css")) return "text/css";
	if (!strcasecmp(dot, ".js") || !strcasecmp(dot, ".mjs")) return "application/javascript";
	if (!strcasecmp(dot, ".json")) return "application/json";
	if (!strcasecmp(dot, ".xml")) return "application/xml";
	if (!strcasecmp(dot, ".csv")) return "text/csv";
	if (!strcasecmp(dot, ".mp3")) return "audio/mpeg";
	if (!strcasecmp(dot, ".wav")) return "audio/wav";
	if (!strcasecmp(dot, ".ogg")) return "audio/ogg";
	if (!strcasecmp(dot, ".mp4")) return "video/mp4";
	if (!strcasecmp(dot, ".webm")) return "video/webm";
	if (!strcasecmp(dot, ".zip")) return "application/zip";
	if (!strcasecmp(dot, ".gz")) return "application/gzip";
	if (!strcasecmp(dot, ".tar")) return "application/x-tar";
	if (!strcasecmp(dot, ".ttf")) return "font/ttf";
	if (!strcasecmp(dot, ".otf")) return "font/otf";
	if (!strcasecmp(dot, ".woff2")) return "font/woff2";
	return "application/octet-stream";
}

static void upload_set(struct shell *s, soie_node *el, const char *path)
{
	int i;
	char fake[540];
	const char *bn;

	if (!s || !el || !path || !*path)
		return;
	for (i = 0; i < s->page.nuploads; i++) {
		if (s->page.uploads[i].el == el) {
			free(s->page.uploads[i].path);
			s->page.uploads[i].path = strdup(path);
			goto set_val;
		}
	}
	s->page.uploads = realloc(s->page.uploads,
		(size_t)(s->page.nuploads + 1) * sizeof(*s->page.uploads));
	if (!s->page.uploads)
		abort();
	s->page.uploads[s->page.nuploads].el = el;
	s->page.uploads[s->page.nuploads].path = strdup(path);
	s->page.nuploads++;
set_val:
	bn = file_basename(path);
	snprintf(fake, sizeof(fake), "C:\\fakepath\\%s", bn);
	soie_element_set_attr(el, "value", fake);
}

static const char *upload_get(const struct shell *s, const soie_node *el)
{
	int i;

	if (!s || !el)
		return NULL;
	for (i = 0; i < s->page.nuploads; i++)
		if (s->page.uploads[i].el == el)
			return s->page.uploads[i].path;
	return NULL;
}

static int read_local_file_safe(const char *path, char *name, size_t name_sz,
	char *mime, size_t mime_sz, void **bytes, size_t *len,
	long long *mtime_ms)
{
	struct stat st;
	FILE *f;
	unsigned char *buf;
	size_t n;
	const size_t MAX_UPLOAD = 64u << 20;

	if (!path || !*path || stat(path, &st) != 0 || !S_ISREG(st.st_mode))
		return 0;
	if ((size_t)st.st_size > MAX_UPLOAD)
		return 0;
	f = fopen(path, "rb");
	if (!f)
		return 0;
	n = (size_t)st.st_size;
	buf = malloc(n ? n : 1);
	if (!buf) {
		fclose(f);
		return 0;
	}
	if (n > 0 && fread(buf, 1, n, f) != n) {
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);
	if (name && name_sz)
		snprintf(name, name_sz, "%s", file_basename(path));
	if (mime && mime_sz)
		snprintf(mime, mime_sz, "%s", guess_mime(path));
	if (bytes)
		*bytes = buf;
	else
		free(buf);
	if (len)
		*len = n;
	if (mtime_ms)
		*mtime_ms = (long long)st.st_mtime * 1000LL;
	return 1;
}

static int pick_for_input(struct shell *s, soie_node *el)
{
	char path[4096] = "";
	const char *accept;
	int multiple;

	if (!s || !el || !s->ui.pick_file)
		return 0;
	accept = soie_element_get_attr(el, "accept");
	multiple = soie_element_get_attr(el, "multiple") != NULL;
	if (!s->ui.pick_file(s->ui_data, accept, multiple, path, sizeof(path)) ||
	    !*path)
		return 0;
	upload_set(s, el, path);
	return 1;
}

static int js_pick_file(void *data, soie_node *el, const char *accept,
	int multiple)
{
	struct shell *s = data;
	char path[4096] = "";

	if (!s || !s->ui.pick_file)
		return 0;
	if (!s->ui.pick_file(s->ui_data, accept, multiple, path, sizeof(path)) ||
	    !*path)
		return 0;
	if (el)
		upload_set(s, el, path);
	else {
		free(s->drop_path);
		s->drop_path = strdup(path);
	}
	return 1;
}

static int js_read_file(void *data, soie_node *el, char *name, size_t name_sz,
	char *mime, size_t mime_sz, void **bytes, size_t *len,
	long long *mtime_ms)
{
	struct shell *s = data;
	const char *path;

	if (!s)
		return 0;
	path = el ? upload_get(s, el) : s->drop_path;
	if (!path || !*path)
		return 0;
	return read_local_file_safe(path, name, name_sz, mime, mime_sz,
		bytes, len, mtime_ms);
}


static void js_message(void *data, int kind, const char *text)
{
	struct shell *s = data;

	if (kind == SOIE_MSG_ALERT) {
		s->ui.alert(s->ui_data, text);
		debug(1, "alert: %s", text);
	} else {
		debug(kind == SOIE_MSG_ERROR ? 1 : 2, "js %s: %s",
			kind == SOIE_MSG_ERROR ? "error" : kind == SOIE_MSG_WARN ?
			"warn" : "log", text);
	}
}

static void js_viewport(void *data, int *w, int *h, float *sx, float *sy)
{
	struct shell *s = data;
	float z = s->zoom > 0.05f ? s->zoom : 1.0f;

	*w = (int)((float)s->view_w / z + 0.5f);
	*h = (int)((float)s->view_h / z + 0.5f);
	*sx = 0;
	*sy = (float)s->page.scroll / z;
}

static void js_scroll(void *data, float x, float y)
{
	struct shell *s = data;
	float z = s->zoom > 0.05f ? s->zoom : 1.0f;

	(void)x;
	s->page.scroll = (int)(y * z + 0.5f);
}

static void collect_jobs(struct shell *s, int nested);

/*
 * Scripts' requests: what the page already fetched (its scripts), waited
 * for if still on its way; anything else straight to the network.
 */
static int page_request(void *data, const soie_request *req,
	soie_response *res)
{
	struct shell *s = data;	/* only in its own thread */
	struct res *r = NULL;
	struct pollfd p;

	/* from the script engine's threads (fetch, async XHR): straight to
	 * the network, the page's resources are the main thread's */
	if (!pthread_equal(pthread_self(), main_thread)) {
		int r;

		if (scheme_of(req->url) >= 0)
			return -1;	/* the front's: in its thread only */
		r = net_request(NULL, req, res);

		debug(2, "script request %s %s: %s %d", req->method ? req->method :
			"GET", req->url, r ? "failed" : "HTTP", r ? 0 : res->status);
		return r;
	}
	if (scheme_of(req->url) >= 0) {
		struct job j;

		if (!scheme_allowed(s->page.url, req->url))
			return -1;
		scheme_answer(scheme_of(req->url), req->url, &j);
		if (!j.ok)
			return -1;
		memset(res, 0, sizeof(*res));
		res->status = 200;
		res->url = strdup(req->url);
		res->headers = malloc(strlen(j.r.type) + 20);
		if (!res->url || !res->headers)
			abort();
		sprintf(res->headers, "content-type: %s\r\n", j.r.type);
		res->body = j.r.body;
		res->len = j.r.len;
		return 0;
	}
	if (!req->body && (!req->method || !strcmp(req->method, "GET")))
		r = res_find(s, req->url);
	if (!r || r->state == R_GIVEN) {
		soie_request q = *req;

		q.flags |= page_flags(s);
		return net_request(NULL, &q, res);
	}
	while (r->state == R_PENDING) {
		p.fd = fetch_fd;
		p.events = POLLIN;
		poll(&p, 1, 50);
		collect_jobs(s, 1);
		deliver_ws_events(s);
		r = res_find(s, req->url);	/* the table may have moved */
	}
	if (r->state == R_FAILED)
		return -1;
	memset(res, 0, sizeof(*res));
	res->status = 200;
	res->url = strdup(req->url);
	/* with its headers: a module of another origin is the page's to
	 * run only if that origin allows it (script.c decides from them;
	 * without, GitHub's modules from its assets domain were refused) */
	res->headers = strdup(r->headers ? r->headers : "");
	if (!res->url || !res->headers)
		abort();
	res->len = r->len;
	if (r->kind == K_SCRIPT) {
		/* run once: no second copy here */
		res->body = r->data;
		r->data = NULL;
		r->state = R_GIVEN;
		return 0;
	}
	res->body = malloc(r->len + 1);
	if (!res->body)
		abort();
	memcpy(res->body, r->data, r->len);
	return 0;
}

/* Send a DOM event to the page; 1 when a script cancelled it. */
static int fire(struct shell *s, soie_node *target, const char *type, float x,
	float y, const char *key, int mods)
{
	soie_event ev;

	if (!s->page.doc)
		return 0;
	memset(&ev, 0, sizeof(ev));
	ev.type = type;
	ev.x = x;
	ev.y = y;
	ev.key = key;
	ev.mods = mods;
	return soie_script_event(s->page.doc, target, &ev);
}

static void layout_done(struct shell *s);
static void find_again(struct shell *s);

/* After scripts ran: their navigation, or their changes on screen. */
static int new_window(const char *target)
{
	return target && *target && strcasecmp(target, "_self") &&
		strcasecmp(target, "_top") && strcasecmp(target, "_parent");
}

int shell_may_open(struct shell *s, const char *url)
{
	return scheme_allowed(s->page.url, url);
}

/* The front opens url in a new window, when this page may have it */
static void open_window(struct shell *s, const char *url)
{
	if (!scheme_allowed(s->page.url, url)) {
		debug(1, "not from this page: %s", url);
		return;
	}
	debug(1, "new window %s", url);
	s->ui.open(s->ui_data, url);
}

static int after_scripts(struct shell *s)
{
	int moved = 0;

	/* a script's focus(): keys go there now */
	if (s->page.doc) {
		int c;
		soie_node *f = soie_get_focus(s->page.doc, &c);
		int a = soie_get_focus_anchor(s->page.doc);

		if (f != s->focus) {
			s->focus = f;
			s->fdrag = 0;
			moved = 1;
		}
		/* or its selection (setSelectionRange(), select()) */
		s->caret = c;
		s->anchor = a;
	}
	if (s->pending_open) {
		char *u = s->pending_open;

		s->pending_open = NULL;
		open_window(s, u);
		free(u);
	}
	if (s->pending_submit) {
		soie_node *form, *sm;

		s->pending_submit = 0;
		form = marked(s->page.doc, "data-soie-submit");
		sm = marked(s->page.doc, "data-soie-submitter");
		if (sm)
			soie_element_remove_attr(sm, "data-soie-submitter");
		if (form) {
			soie_element_remove_attr(form, "data-soie-submit");
			s->quiet_submit = 1;	/* no submit event: submit() */
			submit(s, form, sm);
			s->quiet_submit = 0;
			return 1;
		}
	}
	if (s->pending_nav) {
		char *u = s->pending_nav;

		s->pending_nav = NULL;
		if (s->pending_guard)
			s->nav_guard = page_flags(s) & ~SOIE_REQ_PRIVATE;
		navigate_to(s, u, s->pending_replace);
		s->nav_guard = 0;
		free(u);
		return 1;
	}
	if (s->page.doc && soie_document_update(s->page.doc)) {
		layout_done(s);
		return 1;
	}
	return moved;
}

/* Layout and drawing */

static int scripts_on(struct shell *s);

/* The players' requests, from their threads: data holds the page's
 * flags (page_flags()) */
static const char *sniff_media_mime(const unsigned char *b, size_t n)
{
	if (n >= 12 && !memcmp(b + 4, "ftyp", 4))
		return !memcmp(b + 8, "M4A", 3) ? "audio/mp4" : "video/mp4";
	if (n >= 4 && b[0] == 0x1a && b[1] == 0x45 && b[2] == 0xdf && b[3] == 0xa3) return "video/webm";
	if (n >= 4 && !memcmp(b, "OggS", 4)) return "audio/ogg";
	if ((n >= 3 && !memcmp(b, "ID3", 3)) ||
	    (n >= 2 && b[0] == 0xff && (b[1] & 0xe0) == 0xe0)) return "audio/mpeg";
	if (n >= 4 && !memcmp(b, "fLaC", 4)) return "audio/flac";
	if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) return "audio/wav";
	return "application/octet-stream";
}

static int player_request(void *data, const soie_request *req,
	soie_response *res)
{
	soie_request q = *req;

	if (req && req->url && !strncasecmp(req->url, "blob:", 5)) {
		char *buf = NULL;
		size_t len = 0;
		if (soie_blob_get(req->url, &buf, &len) != 0 || !buf) {
			debug(1, "media blob miss: %s", req->url);
			return -1;
		}
		memset(res, 0, sizeof(*res));
		const char *mime = sniff_media_mime((const unsigned char *)buf, len);
		int is_head = req->method && !strcasecmp(req->method, "HEAD");
		char hdr[256];
		res->status = 200;
		snprintf(hdr, sizeof(hdr),
			"Content-Type: %s\r\nContent-Length: %zu\r\n",
			mime, len);
		res->url = strdup(req->url);
		res->headers = strdup(hdr);
		if (is_head) {
			free(buf);
			res->body = NULL;
			res->len = 0;
		} else {
			res->body = buf;
			res->len = len;
		}
		debug(1, "media blob hit: %s (%s, %zu bytes)", req->url, mime, len);
		return 0;
	}
	if (req && req->url && !(req->flags & SOIE_REQ_NO_SW) &&
	    (!strncasecmp(req->url, "https://", 8) ||
	     !strncasecmp(req->url, "http://", 7))) {
		int st = 0;
		char *shdrs = NULL, *sbody = NULL;
		size_t slen = 0;
		const char *m = (req->method && *req->method) ? req->method : "GET";
		if (soie_sw_fetch(req->url, m, req->headers, &st, &shdrs,
		    &sbody, &slen) == 0) {
			memset(res, 0, sizeof(*res));
			res->status = st;
			res->url = strdup(req->url);
			res->headers = shdrs ? shdrs : strdup("");
			res->body = sbody;
			res->len = slen;
			debug(2, "media sw hit: %s -> HTTP %d (%zu bytes)",
				req->url, st, slen);
			return 0;
		}
	}
	q.flags |= (int)(intptr_t)data;
	return net_request(NULL, &q, res);
}

/* A pass of style and layout that began at t0 ends: what it cost,
 * the paint that follows counts too (paint_cost()). Late resources
 * wait according to it (apply_late()). */
static void pass_cost(struct shell *s, double t0)
{
	s->page.cost = now_s() - t0;
	s->page.cost_open = 1;
}

static void paint_cost(struct shell *s, double t0)
{
	if (!s->page.cost_open)
		return;
	s->page.cost_open = 0;
	s->page.laid_out = now_s();
	s->page.cost += s->page.laid_out - t0;
}

static void relayout(struct shell *s);

static void ce_sync_dom(struct shell *s)
{
	if (!s || !s->page.doc)
		return;
	relayout(s);
	s->damage_full = 1;
}

static void relayout(struct shell *s)
{
	soie_style_options so;

	memset(&so, 0, sizeof(so));
	so.width = s->view_w;
	so.height = s->view_h;
	so.base_url = s->page.url;
	so.fetch = page_fetch;
	so.fetch_data = s;
	so.user_css = s->page.user_css;
	so.scripting = scripts_on(s);	/* @media (scripting), <noscript> */
	so.zoom = s->zoom;
	so.dark = s->dark;
	/* audio and video */
	so.request = player_request;
	so.request_data = (void *)(intptr_t)page_flags(s);
	double t0 = now_s(), t1;

	s->in_style = 1;
	soie_style_document(s->page.doc, &so);
	s->in_style = 0;
	t1 = now_s();
	soie_layout_document(s->page.doc, s->view_w, s->view_h);
	debug(2, "relayout %dx%d: style %.3f s, layout %.3f s", s->view_w,
		s->view_h, t1 - t0, now_s() - t1);
	layout_done(s);
	pass_cost(s, t0);
}

static void layout_done(struct shell *s)
{
	s->page.laid_out = now_s();
	s->page.height = soie_layout_height(s->page.doc);
	soie_set_focus_range(s->page.doc, s->focus, s->anchor, s->caret);
	clamp_scroll(s);
	set_title(s);
	find_again(s);
	s->sel.n = -1;
}

/* The engine follows the view: position: sticky boxes move with it */
static void stick(struct shell *s)
{
	if (s->page.doc)
		soie_layout_scroll(s->page.doc, 0, (float)s->page.scroll);
}

extern int soie_viewport_scrolls_y(const soie_node *doc);

static void clamp_scroll(struct shell *s)
{
	int max = (int)s->page.height - s->view_h;
	if (s->page.doc && !soie_viewport_scrolls_y(s->page.doc))
		max = 0;

	if (s->page.scroll > max)
		s->page.scroll = max;
	if (s->page.scroll < 0)
		s->page.scroll = 0;
	stick(s);
}
/* Navigation */

static char *escape_html(const char *s)
{
	size_t n = strlen(s), i, k = 0;
	char *o = malloc(n * 6 + 1);

	for (i = 0; i < n; i++) {
		const char *r = s[i] == '<' ? "&lt;" : s[i] == '&' ? "&amp;" :
			s[i] == '>' ? "&gt;" : NULL;

		if (r) {
			strcpy(o + k, r);
			k += strlen(r);
		} else {
			o[k++] = s[i];
		}
	}
	o[k] = '\0';
	return o;
}

static void set_title(struct shell *s)
{
	soie_node *t = find_tag(s->page.doc, "title");
	char title[512] = "";

	if (t)
		text_of(t, title, sizeof(title));
	if (!*title)
		snprintf(title, sizeof(title), "%s", s->page.url);
	/* at each layout: the front only hears of a new one */
	if (strcmp(title, s->title)) {
		memcpy(s->title, title, sizeof(title));
		s->ui.title(s->ui_data, title);
	}
}

static double now_s(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/*
 * <meta http-equiv=refresh content="5; url=next.html"> (HTML 4.2.5.3):
 * a delay, then the URL (the page itself when there is none).
 */
static void meta_refresh(struct shell *s)
{
	soie_node **v;
	size_t n, i;
	const char *c, *e;
	double delay;
	char *u;

	free(s->refresh_url);
	s->refresh_url = NULL;
	v = soie_query(s->page.doc, "meta[http-equiv=refresh i][content]", 0,
		&n);
	for (i = 0; v && i < n && !s->refresh_url; i++) {
		c = soie_element_get_attr(v[i], "content");
		while (*c == ' ' || *c == '\t' || *c == '\n')
			c++;
		if (!(*c >= '0' && *c <= '9') && *c != '.')
			continue;
		delay = strtod(c, (char **)&c);
		while (*c == ' ' || *c == '\t' || *c == '\n' || *c == ';' ||
		       *c == ',')
			c++;
		if (!strncasecmp(c, "url", 3)) {
			e = c + 3;
			while (*e == ' ' || *e == '\t')
				e++;
			if (*e == '=') {
				c = e + 1;
				while (*c == ' ' || *c == '\t')
					c++;
			}
		}
		u = strdup(c);
		if (*u == '\'' || *u == '"') {
			char q = *u, *end;

			memmove(u, u + 1, strlen(u));
			if ((end = strchr(u, q)))
				*end = 0;
		}
		if (!*u) {
			free(u);
			u = strdup(s->page.url);
		}
		s->refresh_url = soie_url_resolve(s->page.url, u);
		s->refresh_at = now_s() + (delay > 0 ? delay : 0);
		free(u);
	}
	free(v);
}

/* A due refresh becomes a navigation that replaces this page. */
static int refresh_due(struct shell *s)
{
	if (!s->refresh_url || now_s() < s->refresh_at || s->pending_nav)
		return 0;
	s->pending_nav = s->refresh_url;
	s->pending_replace = 1;
	s->pending_guard = 1;	/* the page's doing, not the user's */
	s->refresh_url = NULL;
	return 1;
}

/* ms until the refresh, -1 without one */
static int refresh_wait(struct shell *s)
{
	double d;

	if (!s->refresh_url)
		return -1;
	d = (s->refresh_at - now_s()) * 1000;
	return d < 0 ? 0 : d > 1e9 ? 1000000000 : (int)d;
}

/* The element the fragment h (after its '#') names, made the
 * document's target (:target), laid out again if that changed */
static soie_node *go_fragment(struct shell *s, const char *h)
{
	soie_node *el = h && *h ? find_id(s->page.doc, h) : NULL;

	if (soie_document_target(s->page.doc) != el) {
		soie_document_set_target(s->page.doc, el);
		relayout(s);
	}
	return el;
}

static void scroll_to_fragment(struct shell *s)
{
	const char *h = strchr(s->page.url, '#');
	soie_node *el;
	float x, y, w, hh;

	s->page.scroll = 0;
	if ((el = go_fragment(s, h ? h + 1 : NULL)) &&
	    !soie_element_rect(el, &x, &y, &w, &hh))
		s->page.scroll = (int)y;
	clamp_scroll(s);
}
static void first_render(struct shell *s);
static struct shell *top_of(struct shell *s);
static void shell_url_origin(const char *url, char *out, size_t size);

static void start_scripts(struct shell *s);

static int scripts_on(struct shell *s)
{
	const struct shell_settings *st = settings_get();

	return s->scripts && (!st || st->scripts) &&
		soie_ext_get(SOIE_EXT_SCRIPT, 0) != NULL;
}

/* What the page needs, all asked for at once, sheets and scripts
 * first: the network works in parallel while we wait. */
static void prefetch(struct shell *s)
{
	static const char *const sel[] = {
		"link[rel~=stylesheet i][href]", "script[src]",
		"link[rel~=modulepreload i][href]",
		"link[rel~=preload i][as=script i][href]", "img[src]",
		"video[poster]", "input[type=image i][src]", NULL };
	static const int kind[] = { K_STYLE, K_SCRIPT, K_SCRIPT, K_SCRIPT,
		K_IMAGE, K_IMAGE, K_IMAGE };
	static const char *const attr[] = { "href", "src", "href", "href",
		"src", "poster", "src" };
	soie_node **v, *b;
	size_t n, i;
	char *base, *u;
	int k;

	v = soie_query(s->page.doc, "base[href]", 1, &n);
	b = v && n ? v[0] : NULL;
	base = b ? soie_url_resolve(s->page.url, soie_element_get_attr(b,
		"href")) : strdup(s->page.url);
	free(v);
	for (k = 0; sel[k]; k++) {
		if (kind[k] == K_SCRIPT && !scripts_on(s))
			continue;
		v = soie_query(s->page.doc, sel[k], 0, &n);
		for (i = 0; v && i < n; i++) {
			u = soie_url_resolve(base, soie_element_get_attr(v[i],
				attr[k]));
			if (u && strncmp(u, "data:", 5) && !res_find(s, u))
				res_add(s, u, kind[k]);
			free(u);
		}
		free(v);
	}
	free(base);
}

static void debug_js_start(struct shell *s);

/* The page's bytes arrived: parse them, ask for what it needs. */
static void doc_arrived(struct shell *s, struct job *j)
{
	soie_html_options ho = { NULL, 0 };
	struct response *r = &j->r;
	char *html = NULL;
	const char *src;
	size_t len;
	int push = s->page.push;

	if (j->ok)
		debug(1, "page %d %s, %zu bytes, %.2f s: %s", r->status, r->type,
			r->len, now_s() - s->page.t_load, r->url);
	else
		debug(1, "page failed, %s: %s", r->error, j->url);
	debug_page(j->ok ? r->url : j->url);
	/* Keep pre-load messages queued for an iframe's initial navigation;
	 * drop stale messages on top-level or subsequent navigations. */
	if (!s->parent || s->page.doc) {
		xmsg_free_list(s->msg_inbox);
		s->msg_inbox = s->msg_tail = NULL;
	}
	ws_close_owner(s->win_id);
	frames_free(s);
	drop_resources(s);
	s->focus = NULL;
	s->page.play = 0;
	s->page.js_can_back = 0;
	s->page.js_can_fwd = 0;
	if (s->page.old)
		soie_node_free(s->page.old);
	s->page.old = s->page.doc;
	s->page.old_scroll = s->page.scroll;
	if (s->page.old)
		soie_script_stop(s->page.old);	/* no more events, timers */
	s->page.doc = NULL;
	/* before its scripts: their requests take the host's flags */
	s->page.level = j->ok ? r->level : NET_PUBLIC;
	s->host.flags = page_flags(s) | (j->ok && headers_coi(r->headers) ?
		SOIE_HOST_COI : 0);
	if (!j->ok) {
		/* The errors are translated here, where they show (not
		 * "": gettext's header) */
		char *e = escape_html(*r->error ? _(r->error) : "");
		char *u = escape_html(j->url);
		char buf[9000];

		snprintf(s->page.url, sizeof(s->page.url), "%s", j->url);
		if (s->parent)
			/* an iframe: the reason, small, in its box */
			snprintf(buf, sizeof(buf), "<!DOCTYPE html><title>%s"
				"</title><body style='font:13px sans-serif;"
				"margin:8px;color:#666;background:#f4f4f4'>"
				"<p>%s</p>", _("Error"), e);
		else
			snprintf(buf, sizeof(buf), "<!DOCTYPE html><title>%s"
				"</title><body style='font-family:sans-serif;"
				"margin:3em'><h1>%s</h1><p>%s</p><p>%s</p>",
				_("Error"), _("Cannot open this page"), u, e);
		s->page.doc = soie_html_parse(buf, strlen(buf), NULL);
		free(e);
		free(u);
	} else {
		snprintf(s->page.url, sizeof(s->page.url), "%s", r->url);
		ho.charset = *r->charset ? r->charset : NULL;
		ho.scripting = scripts_on(s);
		src = r->body ? r->body : "";
		len = r->len;
		if ((!strncasecmp(r->type, "video/", 6) ||
		     !strncasecmp(r->type, "audio/", 6)) &&
		    soie_media_can_play(r->type)) {
			/* a film or a tune by its address: a page that
			 * plays it, as browsers make. Its player asks for
			 * it by ranges; the fetch took no body (net.c) */
			int film = !strncasecmp(r->type, "video/", 6);
			char *u = escape_html(r->url);

			html = malloc(strlen(u) + 200);
			sprintf(html, "<body style='margin:0;background:#%s'>"
				"<%s controls src=\"%s\" style='display:block;"
				"margin:%s;max-width:100%%;max-height:100vh'>",
				film ? "000" : "333", film ? "video" : "audio",
				u, film ? "0 auto" : "2em auto");
			free(u);
			s->page.play = 1;
			src = html;
			len = strlen(html);
		} else if (!strncmp(r->type, "image/", 6)) {
			char *u = escape_html(r->url);

			html = malloc(strlen(u) + 100);
			sprintf(html, "<body style='margin:0;background:#333'>"
				"<img src=\"%s\">", u);
			free(u);
			/* keep the bytes: the image comes from the cache */
			s->page.res = malloc(sizeof(*s->page.res));
			memset(s->page.res, 0, sizeof(*s->page.res));
			s->page.res[0].url = strdup(r->url);
			s->page.res[0].data = r->body;
			s->page.res[0].len = r->len;
			s->page.res[0].state = R_DONE;
			s->page.res[0].kind = K_IMAGE;
			s->page.nres = 1;
			r->body = NULL;
			src = html;
			len = strlen(html);
		} else if (r->status >= 400 && len == 0) {
			/* An empty HTTP error response (e.g. 429 Too Many
			 * Requests with Content-Length: 0) would otherwise
			 * render as a silent blank page. */
			const char *reason =
				r->status == 400 ? "Bad Request" :
				r->status == 401 ? "Unauthorized" :
				r->status == 403 ? "Forbidden" :
				r->status == 404 ? "Not Found" :
				r->status == 429 ? "Too Many Requests" :
				r->status == 500 ? "Internal Server Error" :
				r->status == 502 ? "Bad Gateway" :
				r->status == 503 ? "Service Unavailable" :
				r->status == 504 ? "Gateway Timeout" : "HTTP Error";
			char *u = escape_html(r->url);

			html = malloc(strlen(u) + 320);
			if (s->parent)
				sprintf(html, "<!DOCTYPE html><title>HTTP %d</title>"
					"<body style='font:13px sans-serif;margin:8px;"
					"color:#666;background:#f4f4f4'>"
					"<p>HTTP %d %s</p>", r->status, r->status, reason);
			else
				sprintf(html, "<!DOCTYPE html><title>HTTP %d %s</title>"
					"<body style='font-family:sans-serif;margin:3em'>"
					"<h1>HTTP %d %s</h1><p>%s</p>"
					"<p>The server returned an empty response body.</p>",
					r->status, reason, r->status, reason, u);
			free(u);
			src = html;
			len = strlen(html);
			ho.charset = "UTF-8";
		} else if (r->type[0] && strcasecmp(r->type, "text/html") &&
			   strcasecmp(r->type, "application/xhtml+xml") &&
			   !strstr(r->type, "xml")) {
			/* text, JSON, scripts: shown as text, never parsed
			 * as HTML (a JSON answer that echoes a <script> ran
			 * it with the site's cookies) */
			char *t = escape_html(src);

			html = malloc(strlen(t) + 64);
			sprintf(html, "<pre style='white-space:pre-wrap'>%s", t);
			free(t);
			src = html;
			len = strlen(html);
			ho.charset = "UTF-8";
		}
		s->page.doc = soie_html_parse(src, len, &ho);
		/* its Content-Security-Policy headers: what its scripts
		 * may load and run */
		soie_document_csp_headers(s->page.doc, s->page.url,
			r->headers);
		debug_js_start(s);
		free(html);
	}
	soie_document_frames(s->page.doc, frame_px, s);
	free(s->page.user_css);
	{
		static const char term_fit_css[] =
			"html,body{max-width:100vw!important;overflow-x:hidden!important}"
			"video{max-width:100%!important;object-fit:contain!important}"
			".html5-video-container{width:100%!important;height:100%!important}"
			"video.html5-main-video,.html5-video-container>video{"
			"width:100%!important;height:100%!important;left:0!important;top:0!important;object-fit:contain!important}"
			"ytd-watch-flexy,#columns,#primary,#primary-inner,#below,#meta,#description,"
			"ytd-watch-metadata,ytd-playlist-panel-renderer,#player,#player-container,"
			"#player-container-outer,#player-container-inner,.html5-video-player{"
			"min-width:0!important;max-width:100vw!important;box-sizing:border-box!important}";
		char *ext_css = soie_ext_user_css(NULL, s->page.url);
		const char *tf = getenv("SOIE_TERM_FIT");
		if (tf && tf[0] == '1') {
			size_t el = ext_css ? strlen(ext_css) : 0;
			size_t tl = sizeof(term_fit_css) - 1;
			char *comb = malloc(el + tl + 2);
			if (comb) {
				if (el) memcpy(comb, ext_css, el);
				comb[el] = '\n';
				memcpy(comb + el + 1, term_fit_css, tl + 1);
				free(ext_css);
				s->page.user_css = comb;
			} else {
				s->page.user_css = ext_css;
			}
		} else {
			s->page.user_css = ext_css;
		}
	}
	soie_ext_document(s->page.doc, s->page.url);
	hist_note(s, push);
	s->page.scroll = 0;
	prefetch(s);
	s->page.loading = L_STYLE;
	if (!res_pending(s, K_STYLE))
		first_render(s);
}

/* The style sheets are here: lay out and show the page. */
static void first_render(struct shell *s)
{
	double t = now_s();

	s->page.restyle = s->page.relayout = 0;
	relayout(s);
	debug(1, "first paint %.2f s (layout %.3f s), %d resources asked",
		now_s() - s->page.t_load, now_s() - t, s->page.nres);
	if (s->page.old) {
		soie_node_free(s->page.old);
		s->page.old = NULL;
	}
	if (s->page.play) {
		soie_node *el = find_tag(s->page.doc, "video");

		if (!el)
			el = find_tag(s->page.doc, "audio");
		if (el)
			soie_media_control(el, SOIE_MEDIA_PLAY, 0);
		s->page.play = 0;
	}
	meta_refresh(s);
	scroll_to_fragment(s);
	if (!s->page.push && s->hist.cur >= 0 && s->hist.cur < s->hist.n)
		s->page.scroll = s->hist.scroll[s->hist.cur];
	clamp_scroll(s);
	set_title(s);
	s->ui.address(s->ui_data, s->page.url);
	/* none on the shell's own pages: nothing to run, nothing to
	 * reach about:settings from inside it */
	s->page.loading = scripts_on(s) && !is_home_url(s->page.url) &&
		!settings_url(s->page.url) && !auth_url(s->page.url) ?
		L_SCRIPTS : L_NONE;
	if (s->page.loading == L_SCRIPTS && !res_pending(s, K_SCRIPT))
		start_scripts(s);
	else if (s->page.loading == L_NONE)
		autofill_page(s, 0);
}

static void start_scripts(struct shell *s)
{
	double t = now_s();

	s->page.loading = L_NONE;
	shell_url_origin(s->page.url, s->ws_origin, sizeof(s->ws_origin));
	snprintf(s->ws_fp, sizeof(s->ws_fp), "%s",
		top_of(s)->page.url[0] ? top_of(s)->page.url : s->page.url);
	debug(1, "scripts start");
	if (!soie_script_start(s->page.doc, s->page.url, &s->host))
		after_scripts(s);
	autofill_page(s, 1);
	/* a page loaded in a tab behind: it knows at once */
	if (s->hidden) {
		fire(s, NULL, "visibilitychange", 0, 0, "hidden", 0);
		after_scripts(s);
	}
	debug(1, "scripts ran %.2f s", now_s() - t);
	debug_busy(now_s() - t, "the page's scripts", s->page.url);
}

static void dl_adopt(struct shell *s, struct download *d, const char *url,
	const char *headers);

/* push: 1 adds a history entry, 2 replaces the current one. The page
 * on screen stays until the new one arrives. */
static void load_start(struct shell *s, const char *url, int push)
{
	/* the load before: a download goes on, a page stops */
	if (s->page_dl) {
		if (s->page_dl->state != DL_NONE)
			dl_adopt(s, s->page_dl, s->page.want, NULL);
		else
			s->page_dl->cancel = 1;
		s->page_dl = NULL;
	}
	if (s->page.doc && push && s->hist.cur >= 0)
		s->hist.scroll[s->hist.cur] = s->page.scroll;
	pop_close(s);
	s->page.t_load = now_s();
	s->page.done = 0;
	if (s->page.gen)
		fetch_drop(s->page.gen);
	s->page.gen = ++gens;
	s->page.push = push;
	free(s->page.want);
	s->page.want = strdup(url);
	free(s->refresh_url);
	s->refresh_url = NULL;
}

/* A page that is here already: html, at url */
static void load_here(struct shell *s, const char *url, const char *html)
{
	struct job j;

	memset(&j, 0, sizeof(j));
	j.url = (char *)url;
	j.ok = 1;
	snprintf(j.r.url, sizeof(j.r.url), "%s", url);
	strcpy(j.r.type, "text/html");
	strcpy(j.r.charset, "UTF-8");
	j.r.body = strdup(html);
	j.r.len = strlen(html);
	doc_arrived(s, &j);
	free(j.r.body);
}

/*
 * HTTP logins: a page that answers 401 with a Basic challenge is shown
 * as about:auth, a form; what the user types goes to net_auth_set() and
 * the page is asked again (its form body too), Cancel shows the
 * server's own 401 page. A login the server refused is forgotten.
 */
static void auth_forget(struct shell *s)
{
	free(s->auth.url);
	free(s->auth.post);
	free(s->auth.realm);
	free(s->auth.body);
	memset(&s->auth, 0, sizeof(s->auth));
}

static int auth_ask(struct shell *s, struct job *j)
{
	const char *url = *j->r.url ? j->r.url : j->url;
	char realm[256], *html;

	if (!j->ok || j->r.status != 401 || !j->r.headers ||
	    (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) ||
	    !net_auth_basic(j->r.headers, realm, sizeof(realm)))
		return 0;
	auth_forget(s);
	s->auth.url = strdup(url);
	s->auth.post = j->post ? strdup(j->post) : NULL;
	s->auth.realm = strdup(realm);
	if (!s->auth.url || (j->post && !s->auth.post) || !s->auth.realm)
		abort();
	s->auth.body = j->r.body;
	s->auth.len = j->r.len;
	j->r.body = NULL;
	snprintf(s->auth.type, sizeof(s->auth.type), "%s", j->r.type);
	snprintf(s->auth.charset, sizeof(s->auth.charset), "%s",
		j->r.charset);
	if (j->r.auth)
		net_auth_forget(url, s->private);
	debug(1, "login asked%s: %s", j->r.auth ? " again" : "", url);
	html = auth_page(url, realm, j->r.auth ?
		_("Wrong user name or password.") : NULL);
	load_here(s, AUTH_URL, html);
	free(html);
	return 1;
}

static void load_ex(struct shell *s, const char *url, const void *post,
	size_t post_len, const char *headers, int push);
static void load(struct shell *s, const char *url, const char *post,
	int push);

/* about:auth asked for, its form posted or not */
static void auth_answer(struct shell *s, const char *post)
{
	char *user, *password, *html;
	int r = post && s->auth.url ? auth_form(post, &user, &password) : -1;

	if (r == 1) {
		char *url = s->auth.url, *body = s->auth.post;
		int bad = net_auth_set(url, user, password, s->private);

		memset(password, 0, strlen(password));
		free(user);
		free(password);
		if (!bad) {
			s->auth.url = s->auth.post = NULL;
			load(s, url, body, 2);
			free(url);
			free(body);
			return;
		}
		html = auth_page(s->auth.url, s->auth.realm,
			"A user name cannot hold a colon.");
	} else if (r == 0) {
		/* the server's page, at its address, in place of the form */
		struct job j;

		memset(&j, 0, sizeof(j));
		j.url = s->auth.url;
		j.ok = 1;
		j.r.status = 401;
		snprintf(j.r.url, sizeof(j.r.url), "%s", s->auth.url);
		strcpy(j.r.type, *s->auth.type ? s->auth.type : "text/html");
		strcpy(j.r.charset, s->auth.charset);
		j.r.body = s->auth.body;
		j.r.len = s->auth.len;
		s->auth.body = NULL;
		s->page.push = 2;
		doc_arrived(s, &j);
		free(j.r.body);
		auth_forget(s);
		return;
	} else {
		html = auth_page(s->auth.url, s->auth.realm ? s->auth.realm :
			"", NULL);
	}
	load_here(s, AUTH_URL, html);
	free(html);
}

static void load(struct shell *s, const char *url, const char *post, int push)
{
	load_ex(s, url, post, post ? strlen(post) : 0, NULL, push);
}

static void load_ex(struct shell *s, const char *url, const void *post,
	size_t post_len, const char *headers, int push)
{
	int k;

	if (push == 1 && settings_url(s->page.url) && settings_url(url))
		push = 2;
	debug(1, "load%s %s", post ? " (POST)" : "", url);
	load_start(s, url, push);
	if (is_home_url(url)) {
		load_here(s, HOME, home_html);
		return;
	}
	/* about:blank, with a fragment or a query too: an empty page */
	if (!strncasecmp(url, "about:blank", 11) && strchr("#?", url[11])) {
		load_here(s, url, "");
		return;
	}
	if (settings_get() && settings_url(url)) {
		int changed;
		char *html = settings_page((const char *)post, &changed);

		load_here(s, SETTINGS_URL, html);
		free(html);
		if (changed && s->ui.settings)
			s->ui.settings(s->ui_data);
		return;
	}
	if (auth_url(url)) {
		auth_answer(s, (const char *)post);
		return;
	}
	if ((k = scheme_of(url)) >= 0) {
		struct job j;

		scheme_answer(k, url, &j);
		doc_arrived(s, &j);
		free(j.r.body);
		return;
	}
	/* a body that is not a page streams to a file in the cache */
	{
		const char *dir = debug_dir();
		struct download *d = NULL;

		if (dir && !s->parent && (d = calloc(1, sizeof(*d)))) {
			d->fd = -1;
			snprintf(d->path, sizeof(d->path), "%s/dl-XXXXXX", dir);
		}
		s->page_dl = d;
		fetch_add_ex(url, post, post_len, headers,
			s->parent ? site_of(s) : NULL, K_DOC,
			s->page.gen, 1, s->private | (s->reload ? NET_RELOAD :
			0) | s->nav_guard | s->frame_guard |
			(s->parent ? SOIE_REQ_IFRAME : 0), d);
		/* while the page comes, connections for its resources (not
		 * opened ahead where the guard may refuse them) */
		if (!s->nav_guard && !s->frame_guard)
			fetch_preconnect(url, PRECONNECT, s->page.gen);
	}
	s->page.loading = L_DOC;
	s->ui.address(s->ui_data, url);
}

/*
 * Downloads: a page load whose response is not shown (net_shown()) is
 * adopted as a download: the page on screen stays, the front picks the
 * file (in ~/Downloads by default), the body streams there through a
 * file in the cache (net.c), or is written from memory at the end
 * (chunked, compressed bodies).
 */

/* The settings' folder, $XDG_DOWNLOAD_DIR, ~/Downloads (made), ~ */
static void dl_dir(char *out, size_t size)
{
	const struct shell_settings *st = settings_get();
	const char *d = getenv("XDG_DOWNLOAD_DIR"), *home = getenv("HOME");

	if (st && *st->downloads) {
		snprintf(out, size, "%s", st->downloads);
		if (!mkdir(out, 0755) || errno == EEXIST)
			return;
	}
	if (d && *d == '/') {
		snprintf(out, size, "%s", d);
		return;
	}
	snprintf(out, size, "%s/Downloads", home ? home : "/tmp");
	if (mkdir(out, 0755) && errno != EEXIST)
		snprintf(out, size, "%s", home ? home : "/tmp");
}

/* The file's name: Content-Disposition's filename, else the URL's last
 * segment; no directory, no leading dot, no control bytes. */
static void dl_name(const char *url, const char *headers, char *out,
	size_t size)
{
	const char *v = NULL, *p;
	size_t n = 0, i;

	if (headers && (p = strcasestr(headers, "filename="))) {
		v = p + 9;
		if (*v == '"')
			n = strcspn(++v, "\"\r\n");
		else
			n = strcspn(v, "; \r\n");
	}
	if (!n) {
		size_t end = strcspn(url, "?#");

		for (v = url + end; v > url && v[-1] != '/'; v--)
			;
		n = (size_t)(url + end - v);
	}
	if (n >= size)
		n = size - 1;
	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)v[i];

		out[i] = c < 0x20 || c == 0x7f || c == '/' || c == '\\' ?
			'_' : (char)c;
	}
	out[n] = '\0';
	while (*out == '.')
		memmove(out, out + 1, strlen(out));
	if (!*out)
		snprintf(out, size, "download");
}

/* dir/name, or dir/name-1.ext... when it is taken */
static void dl_free_path(const char *dir, const char *name, char *out,
	size_t size)
{
	const char *dot = strrchr(name, '.');
	int i, base = dot && dot != name ? (int)(dot - name) :
		(int)strlen(name);

	snprintf(out, size, "%s/%s", dir, name);
	for (i = 1; i < 1000 && !access(out, F_OK); i++)
		snprintf(out, size, "%s/%.*s-%d%s", dir, base, name, i,
			name + base);
}

void shell_downloads(void (*progress)(void *data, unsigned id,
	long long got, long long total), void (*done)(void *data,
	unsigned id, const char *error), void *data)
{
	dl_ui.progress = progress;
	dl_ui.done = done;
	dl_ui.data = data;
}

static struct sdl *dl_of(const struct download *d)
{
	struct sdl *x;

	for (x = downloads; d && x && x->d != d; x = x->next)
		;
	return d ? x : NULL;
}

/* The page load d (or a finished one, d NULL) is a download: the
 * front tells where it goes; the page on screen stays. */
static struct sdl *dl_start(struct shell *s, struct download *d,
	const char *url, const char *headers, const char *type,
	long long total)
{
	if (s->page_dl == d)
		s->page_dl = NULL;
	/* the page that was there stays, its address too */
	if (s->page.loading == L_DOC)
		s->page.loading = L_NONE;
	s->ui.address(s->ui_data, s->page.url);
	return dl_new(s, d, url, headers, type, total);
}

/* A new download, its file named; the front tells where it goes */
static struct sdl *dl_new(struct shell *s, struct download *d,
	const char *url, const char *headers, const char *type,
	long long total)
{
	struct sdl *x = calloc(1, sizeof(*x));
	char dir[4096], name[512];

	if (!x)
		abort();
	x->id = ++dl_ids;
	x->s = s;
	x->d = d;
	x->url = strdup(url ? url : "");
	x->told = -1;
	dl_dir(dir, sizeof(dir));
	dl_name(x->url, headers, name, sizeof(name));
	if (s->ui.download)
		snprintf(x->dest, sizeof(x->dest), "%s/%s", dir, name);
	else
		dl_free_path(dir, name, x->dest, sizeof(x->dest));
	x->next = downloads;
	downloads = x;
	debug(1, "download %u: %s -> %s", x->id, x->url, x->dest);
	if (s->ui.download) {
		s->ui.download(s->ui_data, x->id, x->url, type, total, x->dest,
			sizeof(x->dest));
	} else {
		char msg[4200];

		snprintf(msg, sizeof(msg), _("Downloading to %s"), x->dest);
		s->ui.alert(s->ui_data, msg);
	}
	if (!*x->dest && d)
		d->cancel = 1;
	return x;
}

static void dl_adopt(struct shell *s, struct download *d, const char *url,
	const char *headers)
{
	const char *h = headers ? headers : d->headers;
	char type[128] = "";
	const char *v = h ? strcasestr(h, "content-type:") : NULL;

	if (dl_of(d))
		return;
	if (v) {
		v += 13;
		while (*v == ' ')
			v++;
		snprintf(type, sizeof(type), "%.*s",
			(int)strcspn(v, "; \r\n"), v);
	}
	dl_start(s, d, url, h, type, d->total);
}

/* Copy a file, for a destination on another file system */
static int copy_file(const char *from, const char *to)
{
	char buf[65536];
	int in = open(from, O_RDONLY), out, ok = 1;
	ssize_t n;

	if (in < 0)
		return -1;
	out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out < 0) {
		close(in);
		return -1;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0)
		if (write(out, buf, (size_t)n) != n) {
			ok = 0;
			break;
		}
	if (n < 0)
		ok = 0;
	close(in);
	if (close(out) || !ok) {
		unlink(to);
		return -1;
	}
	unlink(from);
	return 0;
}

/* Its job came: the file goes to its place, the front is told. */
static void dl_finish(struct sdl *x, struct job *j)
{
	struct download *d = j->r.dl;
	const char *err = NULL;

	if (!*x->dest) {
		err = N_("cancelled");
	} else if (!j->ok) {
		err = *j->r.error ? j->r.error : N_("failed");
	} else if (d && d->state == DL_DONE) {
		if (rename(d->path, x->dest) && (errno != EXDEV ||
		    copy_file(d->path, x->dest)))
			err = strerror(errno);
		else
			*d->path = '\0';	/* taken */
	} else if (d && d->state != DL_NONE) {
		err = N_("failed");
	} else {
		/* in memory: chunked, compressed */
		err = dl_write(x->dest, j->r.body, j->r.len);
	}
	dl_end(x, err);
}

/* Bytes in memory to their file: NULL, or what went wrong */
static const char *dl_write(const char *path, const void *body, size_t len)
{
	FILE *f;
	const char *err = NULL;

	errno = 0;
	f = fopen(path, "wb");
	if (!f || fwrite(body ? body : "", 1, len, f) != len)
		err = strerror(errno ? errno : EIO);
	if (f && fclose(f) && !err)
		err = strerror(errno);
	if (err)
		unlink(path);
	return err;
}

/* The download is over: the front is told, x freed */
static void dl_end(struct sdl *x, const char *err)
{
	struct sdl **p;

	debug(1, "download %u %s: %s", x->id, err ? err : "done", x->dest);
	if (dl_ui.done) {
		dl_ui.done(dl_ui.data, x->id, err);
	} else if (x->s) {
		char msg[4200];

		if (err)
			snprintf(msg, sizeof(msg), _("Download failed: %s"),
				_(err));
		else
			snprintf(msg, sizeof(msg), _("Saved to %s"), x->dest);
		x->s->ui.alert(x->s->ui_data, msg);
	}
	for (p = &downloads; *p && *p != x; p = &(*p)->next)
		;
	if (*p)
		*p = x->next;
	free(x->url);
	free(x);
}

/* How far the downloads are, told every quarter of a second */
static void dl_progress(struct shell *s)
{
	struct sdl *x;
	double t = now_s();

	for (x = downloads; x; x = x->next) {
		long long got = x->d ? x->d->got : 0;

		if (!dl_ui.progress || got == x->told ||
		    t - x->told_at < 0.25)
			continue;
		x->told = got;
		x->told_at = t;
		dl_ui.progress(dl_ui.data, x->id, got,
			x->d ? x->d->total : -1);
	}
	/* the page load streams: it is a download */
	if (s->page_dl && s->page_dl->state != DL_NONE)
		dl_adopt(s, s->page_dl, s->page.want, NULL);
}

void shell_download_cancel(unsigned id)
{
	struct sdl *x;

	for (x = downloads; x && x->id != id; x = x->next)
		;
	if (!x)
		return;
	*x->dest = '\0';
	if (x->d)
		x->d->cancel = 1;
}

/* The page's load, finished: a page, or a download after all */
/*
 * Iframes (DECISIONS "Iframes"). A paint that reaches an iframe asks
 * frame_px() for its pixels: that is how the shell learns that it
 * shows, where and at which size, so an iframe out of view is never
 * loaded. The next tick loads it in a shell of its own (no scripts),
 * ticks it with this one and paints it into px when it changed; the
 * page is then painted again there. Clicks, keys, the pointer and the
 * wheel over it go to it.
 */

static struct shell *top_of(struct shell *s)
{
	while (s->parent)
		s = s->parent;
	return s;
}

/* The page whose site the requests of s are made for: cookies and
 * the cache's partition are the top page's */
static const char *site_of(struct shell *s)
{
	return top_of(s)->page.url;
}

static struct frame *frame_of(struct shell *s, const soie_node *el)
{
	int i;

	for (i = 0; i < s->nframes; i++)
		if (s->frames[i].el == el &&
		    s->frames[i].doc == soie_node_document(el))
			return &s->frames[i];
	return NULL;
}

static void xmsg_free(struct xmsg *m)
{
	if (!m)
		return;
	free(m->origin);
	free(m->target_origin);
	free(m->data);
	free(m->ports);
	free(m);
}

static void xmsg_free_list(struct xmsg *m)
{
	struct xmsg *next;

	for (; m; m = next) {
		next = m->next;
		xmsg_free(m);
	}
}

static void xmsg_push(struct xmsg **head, struct xmsg **tail, struct xmsg *m)
{
	m->next = NULL;
	if (*tail)
		(*tail)->next = m;
	else
		*head = m;
	*tail = m;
}

static struct xport *xport_find(unsigned int id)
{
	size_t i;

	if (!id)
		return NULL;
	for (i = 0; i < nxports; i++)
		if (xports[i].id == id)
			return &xports[i];
	return NULL;
}

static void xports_compact(void)
{
	size_t i, out = 0;

	for (i = 0; i < nxports; i++) {
		struct xport *p = &xports[i];
		struct xport *peer = p->peer_id ? xport_find(p->peer_id) : NULL;

		if (!p->owner_win && (!peer || !peer->owner_win))
			p->id = 0;
	}
	for (i = 0; i < nxports; i++) {
		if (!xports[i].id)
			continue;
		if (out != i)
			xports[out] = xports[i];
		out++;
	}
	nxports = out;
}

static void xports_drop_owner(unsigned int win_id)
{
	size_t i;

	if (!win_id)
		return;
	for (i = 0; i < nxports; i++)
		if (xports[i].owner_win == win_id)
			xports[i].owner_win = 0;
	xports_compact();
}

static void shell_url_origin(const char *url, char *out, size_t size)
{
	static const char *const special[] = { "http", "80", "https", "443",
		"ws", "80", "wss", "443", "ftp", "21", "file", "", NULL };
	const char *h, *e, *p, *port;
	size_t n, i, k;
	int s;

	snprintf(out, size, "null");
	if (!url || !*url)
		return;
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
			h = p + 1;
	for (p = e; p > h && p[-1] != ':' && p[-1] != ']'; p--)
		;
	port = p > h && p[-1] == ':' ? p : NULL;
	k = (size_t)((port ? port - 1 : e) - h);
	if (n + 3 + (size_t)(e - h) + 1 > size)
		return;
	for (i = 0; i < n; i++)
		out[i] = (char)tolower((unsigned char)url[i]);
	memcpy(out + n, "://", 3);
	for (i = 0; i < k; i++)
		out[n + 3 + i] = (char)tolower((unsigned char)h[i]);
	out[n + 3 + k] = 0;
	if (port && e > port && ((size_t)(e - port) != strlen(special[s + 1])
	    || strncmp(port, special[s + 1], (size_t)(e - port))))
		snprintf(out + n + 3 + k, size - n - 3 - k, ":%.*s",
			(int)(e - port), port);
}

static struct shell *shell_by_win(unsigned int wid)
{
	struct shell *s;

	if (!wid)
		return NULL;
	for (s = shells; s; s = s->next)
		if (s->win_id == wid)
			return s;
	return NULL;
}

static struct frame *frame_by_win(unsigned int wid, struct shell **parent_out)
{
	struct shell *s;
	int i;

	if (!wid)
		return NULL;
	for (s = shells; s; s = s->next) {
		for (i = 0; i < s->nframes; i++) {
			if (s->frames[i].win_id == wid &&
			    s->frames[i].doc == s->page.doc) {
				if (parent_out)
					*parent_out = s;
				return &s->frames[i];
			}
		}
	}
	return NULL;
}

static struct frame *frame_ensure(struct shell *s, soie_node *el)
{
	struct frame *f;

	if (!s || !el || soie_node_document(el) != s->page.doc ||
	    s->depth >= FRAMES_DEPTH)
		return NULL;
	if ((f = frame_of(s, el)))
		return f;
	if (s->nframes >= FRAMES_MAX)
		return NULL;
	f = &s->frames[s->nframes++];
	memset(f, 0, sizeof(*f));
	f->doc = s->page.doc;
	f->el = el;
	f->win_id = ++next_win_id;
	fetch_wake();
	return f;
}

static void frame_drop(struct frame *f)
{
	shell_free(f->kid);
	f->kid = NULL;
	f->loaded = 0;
	free(f->px);
	f->px = NULL;
	f->w = f->h = 0;
	free(f->src);
	f->src = NULL;
}

static void frame_release(struct frame *f)
{
	frame_drop(f);
	xmsg_free_list(f->inbox);
	f->inbox = f->inbox_tail = NULL;
	xports_drop_owner(f->win_id);
	f->win_id = 0;
}

/* The page changed or went: its frames go with it */
static void frames_free(struct shell *s)
{
	int i;

	for (i = 0; i < s->nframes; i++)
		frame_release(&s->frames[i]);
	memset(s->frames, 0, sizeof(s->frames));
	s->nframes = 0;
	s->frames_gen = 0;
	s->kfocus = NULL;
	s->fdirty = 0;
}

/* The engine's paint asks for an iframe's pixels (soie_frame_fn) */
static const unsigned char *frame_px(void *data, soie_node *el,
	const float *box, int bgra, int *w, int *h)
{
	struct shell *s = data;
	struct frame *f = frame_ensure(s, el);
	int nw, nh;

	if (!f)
		return NULL;
	nw = (int)roundf(box[2]);
	nh = (int)roundf(box[3]);
	if (nw != f->box[2] || nh != f->box[3] ||
	    (!f->px && nw > 0 && nh > 0)) {
		f->stale = 1;
		fetch_wake();
	}
	f->box[0] = (int)roundf(box[0]);
	f->box[1] = (int)roundf(box[1]);
	f->box[2] = nw;
	f->box[3] = nh;
	if (!f->px || !bgra != !s->bgra)
		return NULL;
	*w = f->w;
	*h = f->h;
	return f->px;
}

/* Its box is to paint again in the page */
static void frame_damage(struct shell *s, const struct frame *f)
{
	int r[4];

	r[0] = f->box[0];
	r[1] = f->box[1];
	r[2] = f->box[0] + f->box[2];
	r[3] = f->box[1] + f->box[3];
	if (r[0] >= r[2] || r[1] >= r[3])
		return;
	if (!s->fdirty) {
		memcpy(s->fdmg, r, sizeof(r));
		s->fdirty = 1;
		return;
	}
	s->fdmg[0] = r[0] < s->fdmg[0] ? r[0] : s->fdmg[0];
	s->fdmg[1] = r[1] < s->fdmg[1] ? r[1] : s->fdmg[1];
	s->fdmg[2] = r[2] > s->fdmg[2] ? r[2] : s->fdmg[2];
	s->fdmg[3] = r[3] > s->fdmg[3] ? r[3] : s->fdmg[3];
}

static void noop_text_sink(void *data, const struct soie_text_span *sp)
{
	(void)data; (void)sp;
}

static void frame_paint(struct shell *s, struct frame *f)
{
	int w, h;

	if (!f->kid)
		return;
	w = f->kid->view_w;
	h = f->kid->view_h;
	if (f->box[2] <= 0 || f->box[3] <= 0) {
		f->stale = 0;
		return;
	}
	if (w <= 0 || h <= 0)
		return;
	if (w != f->w || h != f->h) {
		unsigned char *p = realloc(f->px, (size_t)w * (size_t)h * 4);

		if (!p)
			return;
		f->px = p;
		f->w = w;
		f->h = h;
	}
	f->kid->bgra = s->bgra;
	f->kid->skip_iframe_text = s->skip_iframe_text;
	if (s->skip_iframe_text && !soie_text_sink_active()) {
		soie_set_text_sink(noop_text_sink, NULL, 1);
		shell_paint(f->kid, f->px, w * 4);
		soie_set_text_sink(NULL, NULL, 0);
	} else {
		shell_paint(f->kid, f->px, w * 4);
	}
	f->stale = 0;
	frame_damage(s, f);
}

/* An iframe of the page whose address is url: a page inside itself */
static int frame_loop(struct shell *s, const char *url)
{
	size_t n = strcspn(url, "#");

	for (; s; s = s->parent)
		if (strcspn(s->page.url, "#") == n &&
		    !strncmp(s->page.url, url, n))
			return 1;
	return 0;
}

/* What the sandbox attribute of el allows (HTML 7.1.5) */
static int sandbox_of(soie_node *el)
{
	const char *v = soie_element_get_attr(el, "sandbox"), *p;
	int sb = 0;

	if (!v)
		return SB_ALL;
	for (p = v; *p; ) {
		size_t n;

		p += strspn(p, " \t\r\n\f");
		n = strcspn(p, " \t\r\n\f");
		if ((n == 20 && !strncasecmp(p, "allow-top-navigation", 20)) ||
		    (n == 36 && !strncasecmp(p,
		    "allow-top-navigation-by-user-activation", 36)))
			sb |= SB_TOP;
		else if (n == 12 && !strncasecmp(p, "allow-popups", 12))
			sb |= SB_POPUPS;
		else if (n == 11 && !strncasecmp(p, "allow-forms", 11))
			sb |= SB_FORMS;
		else if (n == 13 && !strncasecmp(p, "allow-scripts", 13))
			sb |= SB_SCRIPTS;
		p += n;
	}
	return sb;
}

/* A link of an iframe's page opens a new window: the view's front does */
static void frame_open(void *data, const char *url)
{
	struct shell *t = top_of(data);

	if (t->ui.open)
		t->ui.open(t->ui_data, url);
}

/* Load the page of f: its srcdoc, else its src (including about:blank). */
static void frame_start(struct shell *s, struct frame *f)
{
	const char *sd = soie_element_get_attr(f->el, "srcdoc");
	const char *src = soie_element_get_attr(f->el, "src");
	struct shell_ui ui;
	char *abs = NULL;
	struct shell *k;

	f->tried = 1;
	f->loaded = 0;
	free(f->src);
	f->src = strdup(sd ? sd : src ? src : "");
	f->srcdoc = sd != NULL;
	if (!sd) {
		if (!src || !*src ||
		    (!strncasecmp(src, "about:blank", 11) && strchr("#?", src[11])) ||
		    !strncasecmp(src, "javascript:", 11))
			return;
		if (!(abs = soie_url_resolve(s->page.url, src)))
			return;
		if ((strncasecmp(abs, "http://", 7) &&
		     strncasecmp(abs, "https://", 8) &&
		     strncasecmp(abs, "data:", 5) &&
		     strncasecmp(abs, "file://", 7)) ||
		    !scheme_allowed(s->page.url, abs) || frame_loop(s, abs)) {
			debug(1, "iframe not loaded: %s", abs);
			free(abs);
			return;
		}
	}
	{
		int sb = sandbox_of(f->el) & (s->parent ? s->sandbox : SB_ALL);
		memset(&ui, 0, sizeof(ui));
		k = shell_new(&ui, s, (s->scripts && s->depth < FRAMES_DEPTH && (sb & SB_SCRIPTS)) ? 1 : 0);
		k->parent = s;
		k->depth = s->depth + 1;
		k->sandbox = sb;
		if (f->win_id)
			k->win_id = f->win_id;
		else
			f->win_id = k->win_id;
		if (f->inbox) {
			k->msg_inbox = f->inbox;
			k->msg_tail = f->inbox_tail;
			f->inbox = f->inbox_tail = NULL;
		}
	}
	if (top_of(s)->ui.open && (k->sandbox & SB_POPUPS))
		k->ui.open = frame_open;
	/* nothing more private than its parent may have: its guard too */
	k->frame_guard = (page_flags(s) | s->frame_guard) & ~SOIE_REQ_PRIVATE;
	if (s->private)
		shell_private(k);
	k->bgra = s->bgra;
	k->zoom = s->zoom;
	k->dark = s->dark;
	k->view_w = f->box[2] > 0 ? f->box[2] : 300;
	k->view_h = f->box[3] > 0 ? f->box[3] : 150;
	f->kid = k;
	if (sd) {
		/* about:srcdoc, with its parent's address for its links */
		debug(1, "iframe srcdoc, %zu bytes", strlen(sd));
		load_start(k, s->page.url, 1);
		load_here(k, s->page.url, sd);
	} else {
		debug(1, "iframe %s", abs);
		load(k, abs, NULL, 1);
		free(abs);
	}
	f->stale = 1;
}

/* Its src or srcdoc changed (a script): what it loaded goes */
static int frame_moved(struct frame *f)
{
	const char *sd = soie_element_get_attr(f->el, "srcdoc");
	const char *src = soie_element_get_attr(f->el, "src");
	const char *now = sd ? sd : src ? src : "";

	return f->tried && (!f->src || !sd != !f->srcdoc ||
		strcmp(now, f->src));
}

/* Discover connected <iframe> elements (including hidden/0x0/offscreen
 * ones such as reCAPTCHA anchor/bframe) and drop detached ones. */
static void frames_scan_tree(struct shell *s, soie_node *root)
{
	soie_node *n, *sr;

	for (n = soie_node_first_child(root); n; ) {
		if (soie_node_get_type(n) == SOIE_ELEMENT) {
			if (!strcmp(soie_element_name(n), "iframe")) {
				const char *isd = soie_element_get_attr(n, "srcdoc");
				const char *isrc = soie_element_get_attr(n, "src");
				if (isd || (isrc && *isrc &&
				    !(!strncasecmp(isrc, "about:blank", 11) && strchr("#?", isrc[11])) &&
				    strncasecmp(isrc, "javascript:", 11)))
					frame_ensure(s, n);
			}
			if ((sr = soie_shadow_root(n)))
				frames_scan_tree(s, sr);
		}
		if (soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n && n != root && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = n && n != root ? soie_node_next_sibling(n) : NULL;
	}
}

static void frames_discover(struct shell *s)
{
	unsigned long gen;
	int i;

	if (!s || !s->page.doc || s->depth >= FRAMES_DEPTH)
		return;
	gen = soie_document_generation(s->page.doc);
	if (gen == s->frames_gen)
		return;
	s->frames_gen = gen;
	for (i = 0; i < s->nframes; i++) {
		if (s->frames[i].doc != s->page.doc ||
		    !has_node(s->page.doc, s->frames[i].el)) {
			if (s->kfocus == &s->frames[i])
				s->kfocus = NULL;
			frame_release(&s->frames[i]);
			if (i + 1 < s->nframes) {
				memmove(&s->frames[i], &s->frames[i + 1],
					(size_t)(s->nframes - i - 1) * sizeof(s->frames[0]));
				if (s->kfocus && s->kfocus > &s->frames[i])
					s->kfocus--;
			}
			s->nframes--;
			i--;
		}
	}
	frames_scan_tree(s, s->page.doc);
}

/* Count or locate connected <iframe> elements in tree order */
struct iframe_find {
	int want_index;
	const char *want_name;
	int count;
	soie_node *found;
};

static void iframes_walk(soie_node *root, struct iframe_find *q)
{
	soie_node *n, *sr;

	for (n = soie_node_first_child(root); n && !q->found; ) {
		if (soie_node_get_type(n) == SOIE_ELEMENT) {
			if (!strcmp(soie_element_name(n), "iframe")) {
				if (q->want_index >= 0 && q->count == q->want_index) {
					q->found = n;
					return;
				}
				if (q->want_name) {
					const char *nm = soie_element_get_attr(n, "name");
					const char *id = soie_element_get_attr(n, "id");
					if ((nm && !strcmp(nm, q->want_name)) ||
					    (id && !strcmp(id, q->want_name))) {
						q->found = n;
						return;
					}
				}
				q->count++;
			}
			if ((sr = soie_shadow_root(n)))
				iframes_walk(sr, q);
		}
		if (q->found)
			return;
		if (soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n && n != root && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = n && n != root ? soie_node_next_sibling(n) : NULL;
	}
}

static int enqueue_win_msg(unsigned int target_win, struct xmsg *m)
{
	struct shell *dst = shell_by_win(target_win);
	struct frame *f;

	if (dst) {
		xmsg_push(&dst->msg_inbox, &dst->msg_tail, m);
		fetch_wake();
		return 1;
	}
	if ((f = frame_by_win(target_win, NULL))) {
		xmsg_push(&f->inbox, &f->inbox_tail, m);
		fetch_wake();
		return 1;
	}
	xmsg_free(m);
	return 0;
}

static struct xmsg *xmsg_build(unsigned int port_id, unsigned int source_win,
	const char *origin, const char *target_origin, const void *bytes,
	size_t len, const unsigned int *ports, int nports)
{
	struct xmsg *m = calloc(1, sizeof(*m));

	if (!m)
		abort();
	m->port_id = port_id;
	m->source_win = source_win;
	m->origin = strdup(origin ? origin : "");
	m->target_origin = target_origin ? strdup(target_origin) : NULL;
	if (bytes && len > 0) {
		m->data = malloc(len);
		if (!m->data)
			abort();
		memcpy(m->data, bytes, len);
		m->len = len;
	}
	if (ports && nports > 0) {
		m->ports = malloc((size_t)nports * sizeof(unsigned int));
		if (!m->ports)
			abort();
		memcpy(m->ports, ports, (size_t)nports * sizeof(unsigned int));
		m->nports = nports;
	}
	return m;
}

static void xports_reassign(const unsigned int *ports, int nports,
	unsigned int new_owner)
{
	int i;

	for (i = 0; i < nports; i++) {
		struct xport *xp = xport_find(ports[i]);
		if (xp)
			xp->owner_win = new_owner;
	}
}

static unsigned int js_frame_info(void *data, unsigned int *parent_win,
	unsigned int *top_win, char *name, size_t name_sz,
	char *referrer, size_t ref_sz)
{
	struct shell *s = data;

	if (parent_win)
		*parent_win = s->parent ? s->parent->win_id : 0;
	if (top_win)
		*top_win = top_of(s)->win_id;
	if (name && name_sz) {
		name[0] = '\0';
		if (s->parent) {
			int i;
			for (i = 0; i < s->parent->nframes; i++) {
				if (s->parent->frames[i].kid == s) {
					const char *nm = soie_element_get_attr(
						s->parent->frames[i].el, "name");
					if (nm)
						snprintf(name, name_sz, "%s", nm);
					break;
				}
			}
		}
	}
	if (referrer && ref_sz) {
		referrer[0] = '\0';
		if (s->parent)
			snprintf(referrer, ref_sz, "%s", s->parent->page.url);
	}
	return s->win_id;
}

static unsigned int js_frame_win(void *data, soie_node *iframe_el)
{
	struct shell *s = data;
	struct frame *f;

	if (!s || !iframe_el || !s->page.doc ||
	    soie_node_get_type(iframe_el) != SOIE_ELEMENT ||
	    strcmp(soie_element_name(iframe_el), "iframe") ||
	    !has_node(s->page.doc, iframe_el))
		return 0;
	f = frame_ensure(s, iframe_el);
	return f ? f->win_id : 0;
}

static unsigned int js_frame_lookup(void *data, unsigned int win_id,
	const char *key, int index)
{
	struct shell *s = win_id ? shell_by_win(win_id) : (struct shell *)data;
	struct iframe_find q;
	struct frame *f;

	if (!s) {
		struct shell *parent = NULL;
		if (key && (!strcmp(key, "__parent__") || !strcmp(key, "__top__")) &&
		    frame_by_win(win_id, &parent) && parent)
			return !strcmp(key, "__parent__") ? parent->win_id :
				top_of(parent)->win_id;
		return 0;
	}
	if (key && !strcmp(key, "__parent__"))
		return s->parent ? s->parent->win_id : s->win_id;
	if (key && !strcmp(key, "__top__"))
		return top_of(s)->win_id;
	if (!s->page.doc)
		return 0;
	memset(&q, 0, sizeof(q));
	q.want_index = index;
	q.want_name = (index < 0 && key && *key) ? key : NULL;
	iframes_walk(s->page.doc, &q);
	if (!q.found)
		return 0;
	f = frame_ensure(s, q.found);
	return f ? f->win_id : 0;
}

static int js_frame_count(void *data, unsigned int win_id)
{
	struct shell *s = win_id ? shell_by_win(win_id) : (struct shell *)data;
	struct iframe_find q;

	if (!s || !s->page.doc)
		return 0;
	memset(&q, 0, sizeof(q));
	q.want_index = -1;
	iframes_walk(s->page.doc, &q);
	return q.count;
}

static int js_frame_closed(void *data, unsigned int win_id)
{
	(void)data;
	if (!win_id)
		return 1;
	return (shell_by_win(win_id) || frame_by_win(win_id, NULL)) ? 0 : 1;
}

static int js_frame_post(void *data, unsigned int target_win,
	const char *target_origin, const void *bytes, size_t len,
	const unsigned int *ports, int nports)
{
	struct shell *s = data;
	char origin[300];
	struct xmsg *m;

	if (!s || !target_win)
		return 0;
	if (!shell_by_win(target_win) && !frame_by_win(target_win, NULL))
		return 0;
	shell_url_origin(s->page.url, origin, sizeof(origin));
	xports_reassign(ports, nports, target_win);
	m = xmsg_build(0, s->win_id, origin,
		target_origin && *target_origin ? target_origin : "*",
		bytes, len, ports, nports);
	return enqueue_win_msg(target_win, m);
}

static int js_port_pair(void *data, unsigned int *id1, unsigned int *id2)
{
	struct shell *s = data;
	unsigned int a, b;

	if (!s || !id1 || !id2)
		return 0;
	if (nxports + 2 > capxports) {
		size_t ncap = capxports ? capxports * 2 : 32;
		struct xport *np = realloc(xports, ncap * sizeof(*np));
		if (!np)
			return 0;
		xports = np;
		capxports = ncap;
	}
	a = ++next_port_id;
	b = ++next_port_id;
	xports[nxports].id = a;
	xports[nxports].peer_id = b;
	xports[nxports].owner_win = s->win_id;
	nxports++;
	xports[nxports].id = b;
	xports[nxports].peer_id = a;
	xports[nxports].owner_win = s->win_id;
	nxports++;
	*id1 = a;
	*id2 = b;
	return 1;
}

static int js_port_post(void *data, unsigned int port_id,
	const void *bytes, size_t len,
	const unsigned int *ports, int nports)
{
	struct shell *s = data;
	struct xport *xp = xport_find(port_id), *peer;
	unsigned int dst_win;
	struct xmsg *m;

	if (!s || !xp || !xp->peer_id)
		return 0;
	peer = xport_find(xp->peer_id);
	if (!peer || !peer->owner_win)
		return 0;
	dst_win = peer->owner_win;
	xports_reassign(ports, nports, dst_win);
	m = xmsg_build(peer->id, s->win_id, "", NULL, bytes, len,
		ports, nports);
	return enqueue_win_msg(dst_win, m);
}

static void js_port_close(void *data, unsigned int port_id)
{
	struct xport *xp = xport_find(port_id);

	(void)data;
	if (!xp)
		return;
	xp->owner_win = 0;
	xports_compact();
}

static unsigned int js_ws_open(void *data, const char *url,
	const char *protocols)
{
	struct shell *s = data;

	if (!s || !url || !*url)
		return 0;
	return ws_open(s->win_id, url, s->ws_origin, s->ws_fp,
		protocols, s->host.flags);
}

static int js_ws_send(void *data, unsigned int ws_id, const void *bytes,
	size_t len, int binary)
{
	(void)data;
	return ws_send(ws_id, bytes, len, binary);
}

static void js_ws_close(void *data, unsigned int ws_id, int code,
	const char *reason)
{
	(void)data;
	ws_close(ws_id, code, reason);
}

static int js_confirm(void *data, const char *text)
{
	struct shell *s = data;

	if (!s || !s->ui.confirm)
		return 1;
	return s->ui.confirm(s->ui_data, text ? text : "") ? 1 : 0;
}

static int js_prompt(void *data, const char *text, const char *def,
	char *out, size_t size)
{
	struct shell *s = data;

	if (!s || !s->ui.prompt || !out || !size)
		return 0;
	return s->ui.prompt(s->ui_data, text ? text : "", def ? def : "",
		out, size) ? 1 : 0;
}

static unsigned int js_win_open(void *data, const char *url)
{
	struct shell *s = data;
	struct shell *prev = shells;

	if (!s || !url || !*url || !s->ui.open)
		return 0;
	if (!scheme_allowed(s->page.url, url))
		return 0;
	s->ui.open(s->ui_data, url);
	if (shells && shells != prev) {
		shells->opener_win = s->win_id;
		return shells->win_id;
	}
	return 0;
}

static unsigned int js_win_opener(void *data)
{
	struct shell *s = data;

	if (!s || !s->opener_win)
		return 0;
	return shell_by_win(s->opener_win) ? s->opener_win : 0;
}

static void js_win_close(void *data, unsigned int win_id)
{
	struct shell *s = data;
	struct shell *dst = win_id ? shell_by_win(win_id) : s;

	if (dst && dst->ui.close)
		dst->ui.close(dst->ui_data);
}

static int target_origin_ok(const struct shell *s, const struct xmsg *m)
{
	char my_origin[300], want_origin[300];

	if (!m->target_origin || !*m->target_origin ||
	    !strcmp(m->target_origin, "*"))
		return 1;
	shell_url_origin(s->page.url, my_origin, sizeof(my_origin));
	if (!strcmp(m->target_origin, "/"))
		return strcmp(my_origin, "null") != 0 &&
			m->origin && !strcmp(my_origin, m->origin);
	shell_url_origin(m->target_origin, want_origin, sizeof(want_origin));
	return strcmp(want_origin, "null") != 0 &&
		!strcmp(my_origin, want_origin);
}

static void deliver_messages(struct shell *s)
{
	struct xmsg *q, *m, *next;

	if (!s || !s->msg_inbox || !s->page.doc || s->page.loading != L_NONE ||
	    !soie_script_active(s->page.doc))
		return;
	q = s->msg_inbox;
	s->msg_inbox = s->msg_tail = NULL;
	for (m = q; m; m = next) {
		soie_node *src_el = NULL;
		int i;

		next = m->next;
		if (!s->page.doc || !soie_script_active(s->page.doc)) {
			xmsg_free(m);
			continue;
		}
		if (m->port_id == 0 && !target_origin_ok(s, m)) {
			xmsg_free(m);
			continue;
		}
		if (m->port_id == 0 && m->source_win) {
			for (i = 0; i < s->nframes; i++) {
				if (s->frames[i].doc == s->page.doc &&
				    s->frames[i].win_id == m->source_win) {
					src_el = s->frames[i].el;
					break;
				}
			}
		}
		soie_script_post_message(s->page.doc, m->port_id, m->source_win,
			src_el, m->origin, m->data, m->len, m->ports, m->nports);
		xmsg_free(m);
	}
}

static void deliver_ws_events(struct shell *s)
{
	struct ws_event *q, *ev, *next;

	if (!s || !s->page.doc || s->page.loading != L_NONE ||
	    !soie_script_active(s->page.doc))
		return;
	q = ws_take_events(s->win_id);
	for (ev = q; ev; ev = next) {
		next = ev->next;
		if (s->page.doc && soie_script_active(s->page.doc))
			soie_script_ws_event(s->page.doc, ev->ws_id, ev->kind,
				ev->code, ev->was_clean, ev->data, ev->len);
		ws_event_free(ev);
	}
}

/* Tick the frames: discover DOM iframes (even hidden/0x0), size them,
 * tick them, fire load on parent <iframe>, and paint visible boxes. */
static int frames_tick(struct shell *s, int *repaint)
{
	soie_node *doc0 = s->page.doc;
	int i, t = -1;

	frames_discover(s);
	for (i = 0; i < s->nframes; i++) {
		struct frame *f = &s->frames[i];
		int r = 0, m;

		if (f->doc != s->page.doc)
			continue;
		if (frame_moved(f)) {
			if (s->kfocus == f)
				s->kfocus = NULL;
			frame_drop(f);
			f->tried = 0;
			frame_damage(s, f);
		}
		if (!f->tried)
			frame_start(s, f);
		if (!f->kid)
			continue;
		if (f->box[2] > 0 && f->box[3] > 0 &&
		    (f->box[2] != f->kid->view_w ||
		     f->box[3] != f->kid->view_h)) {
			shell_resize(f->kid, f->box[2], f->box[3]);
			f->stale = 1;
		}
		m = shell_tick(f->kid, &r);
		if (!f->loaded && f->kid->page.doc &&
		    f->kid->page.loading == L_NONE) {
			f->loaded = 1;
			if (s->page.doc && soie_script_active(s->page.doc)) {
				fire(s, f->el, "load", 0, 0, NULL, 0);
				if (after_scripts(s))
					*repaint = 1;
				t = 0;
				if (s->page.doc != doc0)
					break;
				if (i >= s->nframes || !f->kid)
					continue;
			}
		}
		if (r)
			f->stale = 1;
		if (f->stale)
			frame_paint(s, f);
		if (m >= 0 && (t < 0 || m < t))
			t = m;
	}
	if (s->fdirty && !*repaint)
		*repaint = 1;
	return t;
}

/* Still loading, an iframe or one inside it (offscreen renders wait) */
static int frames_busy(struct shell *s)
{
	int i;

	for (i = 0; i < s->nframes; i++) {
		struct frame *f = &s->frames[i];

		if (f->doc != s->page.doc)
			continue;
		if (!f->tried || (f->kid && (f->kid->page.loading != L_NONE ||
		    res_pending(f->kid, -1) || frames_busy(f->kid))))
			return 1;
	}
	return 0;
}

/* The iframe at view point x, y with a page, and that page's point; not
 * when something of the page lies over it there */
static struct frame *frame_at(struct shell *s, int x, int y, int *kx,
	int *ky)
{
	soie_node *n;
	int i;

	if (!s->nframes || !s->page.doc)
		return NULL;
	n = soie_hit_test(s->page.doc, (float)x, (float)(y + s->page.scroll));
	for (i = 0; n && i < s->nframes; i++) {
		struct frame *f = &s->frames[i];

		if (f->el != n || f->doc != s->page.doc || !f->kid)
			continue;
		*kx = x - f->box[0];
		*ky = y + s->page.scroll - f->box[1];
		/* its border and padding are the page's */
		if (*kx < 0 || *ky < 0 || *kx >= f->box[2] ||
		    *ky >= f->box[3])
			return NULL;
		return f;
	}
	return NULL;
}

/* Input went to f: painted again at the next tick */
static void frame_touched(struct frame *f)
{
	f->stale = 1;
	fetch_wake();
}

/* The keys go to f now (NULL: the page), the one before loses its focus */
static void frame_focus(struct shell *s, struct frame *f)
{
	if (s->kfocus && s->kfocus != f && s->kfocus->kid) {
		shell_blur(s->kfocus->kid);
		frame_touched(s->kfocus);
	}
	s->kfocus = f && f->kid ? f : NULL;
}

/* A link of an iframe's page, target _top or _parent: that page goes
 * there, after the click (it may free this one) */
static void frame_navigate_up(struct shell *s, const char *target,
	const char *href)
{
	struct shell *to = !strcasecmp(target, "_top") ? top_of(s) : s->parent;
	char *abs = soie_url_resolve(s->page.url, href);

	if (!abs || !(s->sandbox & SB_TOP) ||
	    !scheme_allowed(s->page.url, abs)) {
		debug(1, "not from this frame: %s", abs ? abs : href);
		free(abs);
		return;
	}
	free(to->pending_nav);
	to->pending_nav = abs;
	to->pending_replace = 0;
	to->pending_guard = 1;
}

/* The target of a link of s: its own, else its page's <base target> */
static const char *link_target(struct shell *s, soie_node *a)
{
	const char *t = soie_element_get_attr(a, "target");
	soie_node *b;

	if (t || !s->parent)
		return t;
	b = find_tag(s->page.doc, "base");
	return b ? soie_element_get_attr(b, "target") : NULL;
}

/* May an iframe's page show this answer? The parent's sites allow it
 * (X-Frame-Options, frame-ancestors), and it is a page, not a file */
static int frame_allows(struct shell *s, struct job *j)
{
	const char *anc[FRAMES_DEPTH + 1];
	const char *url = *j->r.url ? j->r.url : j->url;
	struct shell *p;
	int n = 0;

	if (j->r.status / 100 == 2 && j->r.headers &&
	    !net_shown(j->r.headers)) {
		snprintf(j->r.error, sizeof(j->r.error), "%s",
			N_("Files are not downloaded from frames"));
		return 0;
	}
	for (p = s->parent; p && n < FRAMES_DEPTH + 1; p = p->parent)
		anc[n++] = p->page.url;
	if (!net_framable(j->r.headers, url, anc, n)) {
		snprintf(j->r.error, sizeof(j->r.error), "%s",
			N_("This site does not allow its pages in frames"));
		return 0;
	}
	return 1;
}

static void doc_or_download(struct shell *s, struct job *j)
{
	struct download *d = j->r.dl;
	struct sdl *x;

	if (d && d == s->page_dl)
		s->page_dl = NULL;
	/* an iframe's page: no login asked, no file saved, and only
	 * where its site allows it */
	if (s->parent) {
		if (j->ok && !frame_allows(s, j))
			j->ok = 0;
		doc_arrived(s, j);
		return;
	}
	if (auth_ask(s, j))
		return;
	if ((d && d->state != DL_NONE) || (j->ok && j->r.status / 100 == 2 &&
	    j->r.headers && !net_shown(j->r.headers))) {
		const char *url = j->ok && *j->r.url ? j->r.url : j->url;

		x = d && d->state != DL_NONE ? (dl_adopt(s, d, url, NULL),
			dl_of(d)) : dl_start(s, d, url, j->r.headers,
			j->r.type, (long long)j->r.len);
		if (x)
			dl_finish(x, j);
		return;
	}
	doc_arrived(s, j);
}

/* The finished jobs to the inboxes of the shells whose page asked for
 * them: gens are unique, a job no page has now is dropped. */
void shell_route(void)
{
	struct job *j, **in;
	struct shell *s;

	while ((j = fetch_done())) {
		struct sdl *x = dl_of(j->r.dl);

		/* a download, whatever its shell does now */
		if (x) {
			dl_finish(x, j);
			job_free(j);
			continue;
		}
		for (s = shells; s && s->page.gen != j->gen; s = s->next)
			;
		if (!s) {
			job_free(j);
			continue;
		}
		for (in = &s->inbox; *in; in = &(*in)->next)
			;
		j->next = NULL;
		*in = j;
	}
}

static struct job *next_job(struct shell *s)
{
	struct job *j;

	shell_route();
	if ((j = s->inbox))
		s->inbox = j->next;
	return j;
}

/* Finished jobs. nested: from inside a script (a script waiting for
 * a resource): a new page waits for the main loop. */
static void collect_jobs(struct shell *s, int nested)
{
	struct job *j;
	struct res *r;

	if (!nested && s->deferred) {
		j = s->deferred;
		s->deferred = NULL;
		if (j->gen == s->page.gen)
			doc_or_download(s, j);
		job_free(j);
	}
	while ((j = next_job(s))) {
		if (j->gen != s->page.gen) {
			job_free(j);
			continue;
		}
		if (j->kind == K_DOC) {
			if (nested) {
				job_free(s->deferred);
				s->deferred = j;
				continue;
			}
			doc_or_download(s, j);
			job_free(j);
			continue;
		}
		r = res_find(s, j->url);
		if (r && r->state == R_PENDING) {
			if (j->ok && j->r.status < 400) {
				r->data = j->r.body;
				r->len = j->r.len;
				j->r.body = NULL;
				free(r->headers);
				r->headers = j->r.headers;
				j->r.headers = NULL;
				r->state = R_DONE;
			} else {
				r->state = R_FAILED;
				if (j->ok)
					debug(1, "failed, HTTP %d: %s", j->r.status,
						j->url);
				else
					debug(1, "failed, %s: %s", j->r.error,
						j->url);
			}
			/* a style sheet or a font, whoever asked (a restyle
			 * from a script is not in_style): copied to the
			 * engine each time, never given, or every restyle
			 * would fetch it again */
			if (!strcmp(j->r.type, "text/css") ||
			    strstr(j->r.type, "font"))
				r->kind = K_STYLE;
			if (r->kind == K_STYLE)
				s->page.restyle = 1;
			else
				s->page.relayout = 1;
		}
		job_free(j);
	}
	if (nested || !s->page.doc)
		return;
	if (s->page.loading == L_STYLE && !res_pending(s, K_STYLE))
		first_render(s);
	else if (s->page.loading == L_SCRIPTS && !res_pending(s, K_SCRIPT))
		start_scripts(s);
}

/*
 * Late style sheets and fonts restyle and paint all. Late images are
 * given to the engine: those that change no box are painted alone
 * (their rects are in its damage), the others lay out again. A pass
 * waits for twice what the last one cost, layout and paint, counted
 * from the end of its paint, 200 ms at least and 2 s at most: a slow
 * machine takes more images per pass instead of painting back to back.
 * What came last does not wait. Returns ms until it should be called
 * again, -1: nothing to do. *repaint is set when there is something
 * to paint.
 */
static int apply_late(struct shell *s, int *repaint)
{
	double wait, t0;
	int im;

	if (s->page.loading == L_DOC || s->page.loading == L_STYLE ||
	    !s->page.doc || (!s->page.restyle && !s->page.relayout))
		return -1;
	wait = 2 * s->page.cost;
	wait = wait < 0.2 ? 0.2 : wait > 2 ? 2 : wait;
	wait -= now_s() - s->page.laid_out;
	if (s->page.restyle && res_pending(s, K_STYLE) && wait <= 0)
		wait = 0.12;
	if (wait > 0 && res_pending(s, -1))
		return (int)(wait * 1000) + 1;
	t0 = now_s();
	if (s->page.restyle) {
		relayout(s);
		s->damage_full = 1;
		*repaint = 1;
	} else if ((im = soie_layout_images(s->page.doc))) {
		if (im == 2) {
			soie_layout_document(s->page.doc, s->view_w,
				s->view_h);
			layout_done(s);
		}
		s->page.laid_out = now_s();
		pass_cost(s, t0);
		debug(2, "late images: %s %.3f s", im == 2 ? "layout" :
			"no layout", s->page.cost);
		*repaint = 1;
	}
	s->page.restyle = s->page.relayout = 0;
	return -1;
}

static void go_history(struct shell *s, int delta)
{
	int to;

	if (delta < 0 && s->page.js_can_back && s->page.doc && soie_script_active(s->page.doc)) {
		if (fire(s, NULL, "__soie_hist", 0, 0, "back", 0)) {
			after_scripts(s);
			return;
		}
	}
	if (delta > 0 && s->page.js_can_fwd && s->page.doc && soie_script_active(s->page.doc)) {
		if (fire(s, NULL, "__soie_hist", 0, 0, "fwd", 0)) {
			after_scripts(s);
			return;
		}
	}
	to = s->hist.cur + delta;
	if (to < 0 || to >= s->hist.n)
		return;
	s->hist.scroll[s->hist.cur] = s->page.scroll;
	s->hist.cur = to;
	load(s, s->hist.url[to], NULL, 0);
}

static void navigate(struct shell *s, const char *href)
{
	if (!href || !strncasecmp(href, "javascript:", 11))
		return;
	navigate_to(s, href, 0);
}

static void navigate_to(struct shell *s, const char *href, int replace)
{
	char *abs = soie_url_resolve(s->page.url, href);

	if (!abs || !scheme_allowed(s->page.url, abs) ||
	    (strncasecmp(abs, "http://", 7) && strncasecmp(abs, "https://", 8) &&
	     strncasecmp(abs, "file://", 7) && strncasecmp(abs, "data:", 5) &&
	     strncasecmp(abs, "about:", 6) && scheme_of(abs) < 0)) {
		debug(1, "ignored unsupported/disallowed URL: %s", abs ? abs : href);
		free(abs);
		return;
	}

	/* same document, other fragment: just scroll */
	{
		const char *h = strchr(abs, '#');
		size_t base = strcspn(s->page.url, "#");

		if (h && (size_t)(h - abs) == base &&
		    !strncmp(abs, s->page.url, base)) {
			soie_node *el;
			float x, y, w, hh;

			snprintf(s->page.url, sizeof(s->page.url), "%s", abs);
			el = go_fragment(s, h + 1);
			hist_note(s, replace ? 2 : 1);
			s->ui.address(s->ui_data, s->page.url);
			if (el && !soie_element_rect(el, &x, &y, &w, &hh)) {
				s->page.scroll = (int)y;
				clamp_scroll(s);
			}
			free(abs);
			return;
		}
	}
	load(s, abs, NULL, replace ? 2 : 1);
	free(abs);
}

/* Forms (HTML 4.10.21, the urlencoded part) */

static void urlencode(char **out, size_t *len, const char *s)
{
	static const char hex[] = "0123456789ABCDEF";

	/* room for the worst: every byte as %XX */
	*out = realloc(*out, *len + strlen(s) * 3 + 1);
	(*out)[*len] = '\0';
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '*' || c == '-' ||
		    c == '.' || c == '_') {
			(*out)[(*len)++] = (char)c;
		} else if (c == ' ') {
			(*out)[(*len)++] = '+';
		} else {
			(*out)[(*len)++] = '%';
			(*out)[(*len)++] = hex[c >> 4];
			(*out)[(*len)++] = hex[c & 15];
		}
		(*out)[*len] = '\0';
	}
}

static void pair(char **q, size_t *len, const char *name, const char *value)
{
	if (*len) {
		*q = realloc(*q, *len + 2);
		(*q)[(*len)++] = '&';
		(*q)[*len] = '\0';
	}
	urlencode(q, len, name);
	*q = realloc(*q, *len + 2);
	(*q)[(*len)++] = '=';
	(*q)[*len] = '\0';
	urlencode(q, len, value);
}

static void collect(soie_node *n, soie_node *submitter, char **q, size_t *len)
{
	soie_node *c;

	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c)) {
		const char *tag, *name, *type, *v;

		if (soie_node_get_type(c) != SOIE_ELEMENT)
			continue;
		tag = soie_element_name(c);
		name = soie_element_get_attr(c, "name");
		if (name && !soie_element_get_attr(c, "disabled")) {
			type = soie_element_get_attr(c, "type");
			v = soie_element_get_attr(c, "value");
			if (!strcmp(tag, "input")) {
				if (type && (!strcasecmp(type, "checkbox") ||
					     !strcasecmp(type, "radio"))) {
					if (soie_element_get_attr(c, "checked"))
						pair(q, len, name, v ? v : "on");
				} else if (type && (!strcasecmp(type, "submit") ||
						    !strcasecmp(type, "image") ||
						    !strcasecmp(type, "button") ||
						    !strcasecmp(type, "reset"))) {
					if (c == submitter)
						pair(q, len, name, v ? v : "");
				} else if (!type || strcasecmp(type, "file")) {
					pair(q, len, name, v ? v : "");
				}
			} else if (!strcmp(tag, "button")) {
				if (c == submitter)
					pair(q, len, name, v ? v : "");
			} else if (!strcmp(tag, "textarea")) {
				/* whole, whatever its length (a wiki page of
				 * more than 16 KB was saved cut) */
				if (v) {
					pair(q, len, name, v);
				} else {
					size_t max = 4 << 20;
					char *t = malloc(max);

					if (t) {
						*t = '\0';
						text_of(c, t, max);
						pair(q, len, name, t);
						free(t);
					}
				}
			} else if (!strcmp(tag, "select")) {
				soie_node *o, *pick = NULL;

				/* every option, those of an <optgroup> too */
				for (o = soie_node_first_child(c); o; ) {
					if (soie_node_get_type(o) == SOIE_ELEMENT &&
					    !strcmp(soie_element_name(o), "option") &&
					    (!pick || soie_element_get_attr(o,
						    "selected")))
						pick = o;
					if (soie_node_first_child(o) &&
					    soie_node_get_type(o) == SOIE_ELEMENT &&
					    strcmp(soie_element_name(o), "option")) {
						o = soie_node_first_child(o);
						continue;
					}
					while (o && o != c &&
					       !soie_node_next_sibling(o))
						o = soie_node_parent(o);
					o = o && o != c ?
						soie_node_next_sibling(o) : NULL;
				}
				if (pick) {
					char t[1024] = "";

					v = soie_element_get_attr(pick, "value");
					if (!v)
						text_of(pick, t, sizeof(t));
					pair(q, len, name, v ? v : t);
				}
			}
		}
		if (strcmp(tag, "select") && strcmp(tag, "textarea"))
			collect(c, submitter, q, len);
	}
}


struct mp_buf {
	char *data;
	size_t len, cap;
};

static void mp_add(struct mp_buf *b, const void *src, size_t n)
{
	if (!n)
		return;
	if (b->len + n + 1 > b->cap) {
		size_t ncap = b->cap ? b->cap * 2 : 4096;
		while (ncap < b->len + n + 1)
			ncap *= 2;
		b->data = realloc(b->data, ncap);
		if (!b->data)
			abort();
		b->cap = ncap;
	}
	memcpy(b->data + b->len, src, n);
	b->len += n;
	b->data[b->len] = '\0';
}

static void mp_adds(struct mp_buf *b, const char *s)
{
	mp_add(b, s, strlen(s));
}

static void mp_add_esc(struct mp_buf *b, const char *s)
{
	for (; *s; s++) {
		if (*s == '"') mp_adds(b, "%22");
		else if (*s == '\r') mp_adds(b, "%0D");
		else if (*s == '\n') mp_adds(b, "%0A");
		else mp_add(b, s, 1);
	}
}

static void mp_field(struct mp_buf *b, const char *bnd, const char *name,
	const char *val)
{
	mp_adds(b, "--");
	mp_adds(b, bnd);
	mp_adds(b, "\r\nContent-Disposition: form-data; name=\"");
	mp_add_esc(b, name);
	mp_adds(b, "\"\r\n\r\n");
	mp_adds(b, val ? val : "");
	mp_adds(b, "\r\n");
}

static void mp_file(struct mp_buf *b, const char *bnd, const char *name,
	const char *path)
{
	char fname[512] = "", mime[128] = "application/octet-stream";
	void *bytes = NULL;
	size_t flen = 0;

	if (path && *path)
		read_local_file_safe(path, fname, sizeof(fname), mime,
			sizeof(mime), &bytes, &flen, NULL);
	mp_adds(b, "--");
	mp_adds(b, bnd);
	mp_adds(b, "\r\nContent-Disposition: form-data; name=\"");
	mp_add_esc(b, name);
	mp_adds(b, "\"; filename=\"");
	mp_add_esc(b, fname);
	mp_adds(b, "\"\r\nContent-Type: ");
	mp_adds(b, mime);
	mp_adds(b, "\r\n\r\n");
	if (bytes && flen > 0)
		mp_add(b, bytes, flen);
	mp_adds(b, "\r\n");
	free(bytes);
}

static int form_has_upload(const struct shell *s, soie_node *n)
{
	soie_node *c;

	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c)) {
		if (soie_node_get_type(c) != SOIE_ELEMENT)
			continue;
		if (!strcmp(soie_element_name(c), "input")) {
			const char *t = soie_element_get_attr(c, "type");
			if (t && !strcasecmp(t, "file") && upload_get(s, c))
				return 1;
		}
		if (form_has_upload(s, c))
			return 1;
	}
	return 0;
}

static void collect_mp(const struct shell *s, soie_node *n, soie_node *submitter,
	struct mp_buf *b, const char *bnd)
{
	soie_node *c;
	const char *tag, *name, *type, *v;

	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c)) {
		if (soie_node_get_type(c) != SOIE_ELEMENT)
			continue;
		tag = soie_element_name(c);
		name = soie_element_get_attr(c, "name");
		if (name && !soie_element_get_attr(c, "disabled")) {
			type = soie_element_get_attr(c, "type");
			v = soie_element_get_attr(c, "value");
			if (!strcmp(tag, "input")) {
				if (type && (!strcasecmp(type, "checkbox") ||
					     !strcasecmp(type, "radio"))) {
					if (soie_element_get_attr(c, "checked"))
						mp_field(b, bnd, name, v ? v : "on");
				} else if (type && (!strcasecmp(type, "submit") ||
						    !strcasecmp(type, "image") ||
						    !strcasecmp(type, "button") ||
						    !strcasecmp(type, "reset"))) {
					if (c == submitter)
						mp_field(b, bnd, name, v ? v : "");
				} else if (type && !strcasecmp(type, "file")) {
					mp_file(b, bnd, name, upload_get(s, c));
				} else {
					mp_field(b, bnd, name, v ? v : "");
				}
			} else if (!strcmp(tag, "button")) {
				if (c == submitter)
					mp_field(b, bnd, name, v ? v : "");
			} else if (!strcmp(tag, "textarea")) {
				if (v) {
					mp_field(b, bnd, name, v);
				} else {
					size_t max = 4 << 20;
					char *t = malloc(max);
					if (t) {
						*t = '\0';
						text_of(c, t, max);
						mp_field(b, bnd, name, t);
						free(t);
					}
				}
			} else if (!strcmp(tag, "select")) {
				soie_node *o, *pick = NULL;
				for (o = soie_node_first_child(c); o; ) {
					if (soie_node_get_type(o) == SOIE_ELEMENT &&
					    !strcmp(soie_element_name(o), "option") &&
					    (!pick || soie_element_get_attr(o, "selected")))
						pick = o;
					if (soie_node_first_child(o) &&
					    soie_node_get_type(o) == SOIE_ELEMENT &&
					    strcmp(soie_element_name(o), "option")) {
						o = soie_node_first_child(o);
						continue;
					}
					while (o && o != c && !soie_node_next_sibling(o))
						o = soie_node_parent(o);
					o = o && o != c ? soie_node_next_sibling(o) : NULL;
				}
				if (pick) {
					char t[1024] = "";
					v = soie_element_get_attr(pick, "value");
					if (!v)
						text_of(pick, t, sizeof(t));
					mp_field(b, bnd, name, v ? v : t);
				}
			}
		}
		if (strcmp(tag, "select") && strcmp(tag, "textarea"))
			collect_mp(s, c, submitter, b, bnd);
	}
}

static void submit(struct shell *s, soie_node *form, soie_node *submitter)
{
	const char *action, *method, *enctype;
	char *q = NULL, *abs, *url;
	size_t len = 0;
	int is_post, is_mp;

	/* a sandboxed iframe's page sends none without allow-forms */
	if (s->parent && !(s->sandbox & SB_FORMS)) {
		debug(1, "form not sent from a sandboxed frame");
		return;
	}
	if (!s->quiet_submit && (fire(s, form, "submit", 0, 0, NULL, 0) ||
	    s->pending_nav))
		return;
	if (!s->private && s->page.url[0])
		save_form_login(s, form);
	action = submitter ? soie_element_get_attr(submitter, "formaction") : NULL;
	if (!action || !*action)
		action = soie_element_get_attr(form, "action");
	method = submitter ? soie_element_get_attr(submitter, "formmethod") : NULL;
	if (!method || !*method)
		method = soie_element_get_attr(form, "method");
	enctype = submitter ? soie_element_get_attr(submitter, "formenctype") : NULL;
	if (!enctype || !*enctype)
		enctype = soie_element_get_attr(form, "enctype");
	is_post = method && !strcasecmp(method, "post");
	is_mp = is_post && ((enctype && !strncasecmp(enctype, "multipart/form-data", 19)) ||
		form_has_upload(s, form));
	abs = soie_url_resolve(s->page.url, action && *action ? action :
		s->page.url);
	if (!abs || !scheme_allowed(s->page.url, abs)) {
		debug(1, "not from this page: %s", abs ? abs : "a form");
		free(abs);
		return;
	}
	if (is_mp) {
		struct mp_buf mb = { NULL, 0, 0 };
		char bnd[64], ct[128];
		snprintf(bnd, sizeof(bnd), "----TgsFormBoundary%08lx%08lx",
			(unsigned long)time(NULL), (unsigned long)(uintptr_t)form);
		collect_mp(s, form, submitter, &mb, bnd);
		mp_adds(&mb, "--");
		mp_adds(&mb, bnd);
		mp_adds(&mb, "--\r\n");
		snprintf(ct, sizeof(ct), "Content-Type: multipart/form-data; boundary=%s\r\n", bnd);
		s->nav_guard = page_flags(s) & ~SOIE_REQ_PRIVATE;
		load_ex(s, abs, mb.data, mb.len, ct, 1);
		s->nav_guard = 0;
		free(mb.data);
	} else if (is_post) {
		q = calloc(1, 1);
		collect(form, submitter, &q, &len);
		s->nav_guard = page_flags(s) & ~SOIE_REQ_PRIVATE;
		load(s, abs, q, 1);
		s->nav_guard = 0;
	} else {
		q = calloc(1, 1);
		collect(form, submitter, &q, &len);
		size_t n = strcspn(abs, "?#");

		url = malloc(n + len + 2);
		memcpy(url, abs, n);
		url[n] = '?';
		memcpy(url + n + 1, q, len + 1);
		load(s, url, NULL, 1);
		free(url);
	}
	free(abs);
	free(q);
}

/* Input */

/* HTML5 4.10.21.2: first non-disabled submit button in tree order */
static soie_node *default_submitter(soie_node *n)
{
	soie_node *c, *r;

	if (!n)
		return NULL;
	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c)) {
		if (soie_node_get_type(c) == SOIE_ELEMENT) {
			const char *tag = soie_element_name(c);
			if (tag && !strcmp(tag, "form"))
				continue;
			if (tag && !soie_element_get_attr(c, "disabled")) {
				const char *t = soie_element_get_attr(c, "type");
				if (!strcmp(tag, "button") &&
				    (!t || !*t || !strcasecmp(t, "submit")))
					return c;
				if (!strcmp(tag, "input") && t &&
				    (!strcasecmp(t, "submit") || !strcasecmp(t, "image")))
					return c;
			}
		}
		if ((r = default_submitter(c)))
			return r;
	}
	return NULL;
}

static void relayout(struct shell *s);

static int ci_contains(const char *hay, const char *needle)
{
	size_t n;

	if (!hay || !needle || !*needle)
		return 0;
	n = strlen(needle);
	for (; *hay; hay++)
		if (!strncasecmp(hay, needle, n))
			return 1;
	return 0;
}

static int is_pass_input(soie_node *n)
{
	const char *t;

	if (!n || soie_node_get_type(n) != SOIE_ELEMENT)
		return 0;
	if (strcmp(soie_element_name(n), "input"))
		return 0;
	if (soie_element_get_attr(n, "disabled") ||
	    soie_element_get_attr(n, "readonly"))
		return 0;
	t = soie_element_get_attr(n, "type");
	return t && !strcasecmp(t, "password");
}

static int is_user_input(soie_node *n)
{
	const char *t, *nm, *id;

	if (!n || soie_node_get_type(n) != SOIE_ELEMENT)
		return 0;
	if (strcmp(soie_element_name(n), "input"))
		return 0;
	if (soie_element_get_attr(n, "disabled") ||
	    soie_element_get_attr(n, "readonly"))
		return 0;
	t = soie_element_get_attr(n, "type");
	if (t && *t && strcasecmp(t, "text") && strcasecmp(t, "email") &&
	    strcasecmp(t, "tel"))
		return 0;
	nm = soie_element_get_attr(n, "name");
	id = soie_element_get_attr(n, "id");
	if (ci_contains(nm, "captcha") || ci_contains(id, "captcha"))
		return 0;
	return 1;
}

static int count_pass_inputs(soie_node *root)
{
	soie_node *c;
	int n = 0;

	if (!root)
		return 0;
	if (is_pass_input(root))
		n++;
	for (c = soie_node_first_child(root); c; c = soie_node_next_sibling(c))
		n += count_pass_inputs(c);
	return n;
}

static soie_node *find_first_pass(soie_node *root)
{
	soie_node *c, *r;

	if (!root)
		return NULL;
	if (is_pass_input(root))
		return root;
	for (c = soie_node_first_child(root); c; c = soie_node_next_sibling(c))
		if ((r = find_first_pass(c)))
			return r;
	return NULL;
}

static int find_user_before_pass(soie_node *root, soie_node *pass_el, soie_node **last)
{
	soie_node *c;

	if (!root)
		return 0;
	if (root == pass_el)
		return 1;
	if (is_user_input(root))
		*last = root;
	for (c = soie_node_first_child(root); c; c = soie_node_next_sibling(c))
		if (find_user_before_pass(c, pass_el, last))
			return 1;
	return 0;
}

static void save_form_login(struct shell *s, soie_node *form)
{
	soie_node *pass_el, *user_el = NULL;
	const char *pv, *uv;
	char origin[256];

	if (!form || count_pass_inputs(form) != 1)
		return;
	pass_el = find_first_pass(form);
	if (!pass_el)
		return;
	pv = soie_element_get_attr(pass_el, "value");
	if (!pv || !*pv)
		return;
	find_user_before_pass(form, pass_el, &user_el);
	uv = user_el ? soie_element_get_attr(user_el, "value") : NULL;
	shell_url_origin(s->page.url, origin, sizeof(origin));
	if (!origin[0])
		return;
	pass_save(origin, uv ? uv : "", pv);
	debug(1, "pass: saved login for %s", origin);
}

static void autofill_page(struct shell *s, int with_events)
{
	char origin[256], ubuf[512], pbuf[1024];
	soie_node *pass_el, *scope, *user_el = NULL;
	const char *cur;
	int filled = 0;

	if (s->private || !s->page.doc || !s->page.url[0])
		return;
	shell_url_origin(s->page.url, origin, sizeof(origin));
	if (!pass_lookup(origin, ubuf, sizeof(ubuf), pbuf, sizeof(pbuf)))
		return;
	pass_el = find_first_pass(s->page.doc);
	if (!pass_el)
		goto done;
	scope = form_of(pass_el);
	if (!scope)
		scope = s->page.doc;
	if (count_pass_inputs(scope) != 1)
		goto done;
	find_user_before_pass(scope, pass_el, &user_el);
	if (user_el && ubuf[0]) {
		cur = soie_element_get_attr(user_el, "value");
		if (!cur || !*cur) {
			soie_element_set_attr(user_el, "value", ubuf);
			if (s->focus == user_el) {
				s->caret = s->anchor = (int)strlen(ubuf);
				soie_set_focus_range(s->page.doc, s->focus, s->anchor, s->caret);
			}
			filled = 1;
			if (with_events) {
				fire(s, user_el, "input", 0, 0, NULL, 0);
				fire(s, user_el, "change", 0, 0, NULL, 0);
			}
		}
	}
	if (pass_el && pbuf[0]) {
		cur = soie_element_get_attr(pass_el, "value");
		if (!cur || !*cur) {
			soie_element_set_attr(pass_el, "value", pbuf);
			if (s->focus == pass_el) {
				s->caret = s->anchor = (int)strlen(pbuf);
				soie_set_focus_range(s->page.doc, s->focus, s->anchor, s->caret);
			}
			filled = 1;
			if (with_events) {
				fire(s, pass_el, "input", 0, 0, NULL, 0);
				fire(s, pass_el, "change", 0, 0, NULL, 0);
			}
		}
	}
	if (filled) {
		debug(1, "pass: autofilled login for %s", origin);
		relayout(s);
		if (with_events)
			after_scripts(s);
	}
done:
	memset(ubuf, 0, sizeof(ubuf));
	memset(pbuf, 0, sizeof(pbuf));
}

static int is_text_control(soie_node *n)
{
	const char *t;

	if (!n || soie_node_get_type(n) != SOIE_ELEMENT)
		return 0;
	if (is_editable_host(n))
		return 1;
	if (!strcmp(soie_element_name(n), "textarea"))
		return 1;
	if (strcmp(soie_element_name(n), "input"))
		return 0;
	t = soie_element_get_attr(n, "type");
	/* HTML5: any unknown/empty input type defaults to text */
	if (!t || !*t)
		return 1;
	if (!strcasecmp(t, "checkbox") || !strcasecmp(t, "radio") ||
	    !strcasecmp(t, "submit") || !strcasecmp(t, "reset") ||
	    !strcasecmp(t, "button") || !strcasecmp(t, "image") ||
	    !strcasecmp(t, "file") || !strcasecmp(t, "hidden") ||
	    !strcasecmp(t, "range") || !strcasecmp(t, "color"))
		return 0;
	return 1;
}

static soie_node *find_text_control_at(soie_node *root, float px, float py)
{
	soie_node *c, *r;
	float rx, ry, rw, rh;

	if (!root)
		return NULL;
	if (is_text_control(root) && !soie_element_get_attr(root, "disabled") &&
	    !soie_element_rect(root, &rx, &ry, &rw, &rh) && rw > 2.0f && rh > 2.0f &&
	    px >= rx - 4.0f && px <= rx + rw + 4.0f &&
	    py >= ry - 4.0f && py <= ry + rh + 4.0f)
		return root;
	for (c = soie_node_first_child(root); c; c = soie_node_next_sibling(c))
		if ((r = find_text_control_at(c, px, py)))
			return r;
	return NULL;
}

static void set_page_focus(struct shell *s, soie_node *n, int c)
{
	soie_node *old = s->focus;

	s->focus = n;
	s->caret = s->anchor = c;
	s->fdrag = 0;
	if (s->page.doc)
		soie_set_focus(s->page.doc, s->focus, s->caret);
	if (old != n) {
		if (old) {
			fire(s, old, "blur", 0, 0, NULL, 0);
			fire(s, old, "focusout", 0, 0, NULL, 0);
		}
		if (n) {
			fire(s, n, "focus", 0, 0, NULL, 0);
			fire(s, n, "focusin", 0, 0, NULL, 0);
		}
	}
}

/* A control changed by the user: input and change events. */
static void changed(struct shell *s, soie_node *n)
{
	fire(s, n, "input", 0, 0, NULL, 0);
	fire(s, n, "change", 0, 0, NULL, 0);
}

/* A click in summary sm of a <details>, at n: toggle it, 1 if done */
static int toggle_details(struct shell *s, soie_node *sm, soie_node *n)
{
	soie_node *d = soie_node_parent(sm), *c, *a;

	if (!d || soie_node_get_type(d) != SOIE_ELEMENT ||
	    strcmp(soie_element_name(d), "details"))
		return 0;
	for (c = soie_node_first_child(d); c; c = soie_node_next_sibling(c))
		if (soie_node_get_type(c) == SOIE_ELEMENT &&
		    !strcmp(soie_element_name(c), "summary"))
			break;
	if (c != sm)
		return 0;
	/* a link inside the summary is followed instead */
	for (a = n; a && a != sm; a = up(a))
		if (soie_node_get_type(a) == SOIE_ELEMENT &&
		    !strcmp(soie_element_name(a), "a") &&
		    soie_element_get_attr(a, "href"))
			return 0;
	if (soie_element_get_attr(d, "open"))
		soie_element_remove_attr(d, "open");
	else
		soie_element_set_attr(d, "open", "");
	fire(s, d, "toggle", 0, 0, NULL, 0);
	relayout(s);
	return 1;
}

static void toggle_box(soie_node *n, int on)
{
	if (on)
		soie_element_set_attr(n, "checked", "");
	else
		soie_element_remove_attr(n, "checked");
}

/* Check radio n, the others of its group unchecked; returns the one
 * that was checked */
static soie_node *check_radio(soie_node *n)
{
	const char *name = soie_element_get_attr(n, "name");
	soie_node *form = form_of(n), *in = form, *o, *was = NULL;

	/* no form: its group is in its tree, the document or a shadow
	 * tree */
	if (!in)
		for (in = n; soie_node_parent(in); in = soie_node_parent(in))
			;

	for (o = in; o; ) {
		const char *t;

		if (soie_node_get_type(o) == SOIE_ELEMENT &&
		    !strcmp(soie_element_name(o), "input") &&
		    (t = soie_element_get_attr(o, "type")) &&
		    !strcasecmp(t, "radio") &&
		    name && soie_element_get_attr(o, "name") &&
		    !strcmp(soie_element_get_attr(o, "name"), name) &&
		    soie_element_get_attr(o, "checked")) {
			was = o;
			soie_element_remove_attr(o, "checked");
		}
		if (soie_node_first_child(o)) {
			o = soie_node_first_child(o);
			continue;
		}
		while (o && o != in && !soie_node_next_sibling(o))
			o = soie_node_parent(o);
		o = o && o != in ? soie_node_next_sibling(o) : NULL;
	}
	if (!name && soie_element_get_attr(n, "checked"))
		was = n;
	soie_element_set_attr(n, "checked", "");
	return was;
}

/*
 * Selects. A drop-down one opens a pop-up list of its options: a little
 * page the shell lays out and paints itself over the page view (as the
 * fronts paint their bars), in the select's font and the system colours
 * of its scheme. It lives in the view: it never reaches out of it, a
 * select near the bottom opens it upwards, a long one scrolls. The
 * select's value is its first selected option, else its first, as
 * lib/forms.c paints it and the scripts read it.
 */

#define POP_BAR 8	/* the list's scroll bar, px */
#define POP_CSS "html{background:Field;color:FieldText;line-height:normal}" \
	"body{margin:0}#w{display:inline-block;min-width:100%}" \
	"#w div{padding:2px 6px;white-space:pre}#w .i{padding-left:20px}" \
	".g{font-weight:bold}.d{color:GrayText}" \
	"#w [h]{background:Highlight;color:HighlightText}"

static int paint_doc(struct shell *s, soie_node *doc, unsigned char *px, int w,
	int h, int stride, int sx, int sy);

static int is_el(soie_node *n, const char *tag)
{
	return n && soie_node_get_type(n) == SOIE_ELEMENT &&
		!strcmp(soie_element_name(n), tag);
}

/* A drop-down select, not a list box (multiple, a size above 1) */
static int is_dropdown(soie_node *n)
{
	const char *v;

	if (!is_el(n, "select") || soie_element_get_attr(n, "multiple"))
		return 0;
	v = soie_element_get_attr(n, "size");
	return !v || atoi(v) <= 1;
}

/* The node after n in tree order inside root, into n's children when
 * down; NULL past the end */
static soie_node *next_in(soie_node *n, soie_node *root, int down)
{
	soie_node *c;

	if (down && (c = soie_node_first_child(n)))
		return c;
	while (n != root && !soie_node_next_sibling(n))
		n = soie_node_parent(n);
	return n == root ? NULL : soie_node_next_sibling(n);
}

/* Is want in root's tree, its shadow trees included? want is only
 * compared: a script may have freed it. */
static int has_node(soie_node *root, const soie_node *want)
{
	soie_node *n, *r;

	for (n = root; n; n = next_in(n, root, 1)) {
		if (n == want)
			return 1;
		if (soie_node_get_type(n) == SOIE_ELEMENT &&
		    (r = soie_shadow_root(n)) && has_node(r, want))
			return 1;
	}
	return 0;
}

/* The option select sel shows */
static soie_node *sel_current(soie_node *sel)
{
	soie_node *o, *first = NULL;

	for (o = next_in(sel, sel, 1); o; o = next_in(o, sel, 1))
		if (is_el(o, "option")) {
			if (soie_element_get_attr(o, "selected"))
				return o;
			if (!first)
				first = o;
		}
	return first;
}

/* The rows of sel's list into *out (to free()): its options and its
 * optgroups' labels, the hidden ones left out; returns how many */
static int sel_rows(soie_node *sel, struct poprow **out)
{
	struct poprow *r = NULL;
	soie_node *o, *g;
	int n = 0, cap = 0;

	for (o = next_in(sel, sel, 1); o; ) {
		int opt = is_el(o, "option"), k = opt ? 0 : R_LABEL;

		if (!opt && !is_el(o, "optgroup")) {
			o = next_in(o, sel, !is_el(o, "select"));
			continue;
		}
		if (soie_element_get_attr(o, "hidden")) {
			o = next_in(o, sel, 0);
			continue;
		}
		if (soie_element_get_attr(o, "disabled"))
			k |= R_OFF;
		for (g = soie_node_parent(o); opt && g && g != sel;
		     g = soie_node_parent(g))
			if (is_el(g, "optgroup")) {
				k |= R_IN;
				if (soie_element_get_attr(g, "disabled"))
					k |= R_OFF;
				break;
			}
		if (n == cap) {
			cap = cap ? cap * 2 : 16;
			if (!(r = realloc(r, (size_t)cap * sizeof(*r))))
				abort();
		}
		memset(&r[n], 0, sizeof(*r));
		r[n].opt = o;
		r[n++].kind = k;
		/* nothing in an option is a row */
		o = next_in(o, sel, !opt);
	}
	*out = r;
	return n;
}

static int usable(const struct poprow *r)
{
	return !(r->kind & (R_LABEL | R_OFF));
}

/* The row of option o, -1 when it has none */
static int row_of(const struct poprow *r, int n, const soie_node *o)
{
	int i;

	for (i = 0; i < n; i++)
		if (r[i].opt == o && !(r[i].kind & R_LABEL))
			return i;
	return -1;
}

/* What row r shows: its label attribute, else an option's text, its
 * white space collapsed, cut to a whole character */
static void row_label(const struct poprow *r, char *out, size_t size)
{
	const char *l = soie_element_get_attr(r->opt, "label"), *p;
	char t[1024] = "";
	size_t k = 0;

	if ((!l || !*l) && !(r->kind & R_LABEL)) {
		text_of(r->opt, t, sizeof(t));
		l = t;
	}
	for (p = l ? l : ""; *p && k + 1 < size; p++)
		if (strchr(" \t\n\r\f", *p)) {
			if (k && out[k - 1] != ' ')
				out[k++] = ' ';
		} else {
			out[k++] = *p;
		}
	if (((unsigned char)*p & 0xc0) == 0x80)
		while (k && ((unsigned char)out[--k] & 0xc0) == 0x80)
			;
	if (k && out[k - 1] == ' ')
		k--;
	out[k] = '\0';
}

/*
 * The row a key moves to from row i (-1 for none): the next usable one
 * that way, page rows away for Page Up and Down, the first or the last
 * for Home and End; i when there is none or the key is not one of them.
 */
static int row_key(const struct poprow *r, int n, int i, const char *key,
	int page)
{
	int j, k, d = 1;

	if (!strcmp(key, "Home"))
		j = 0;
	else if (!strcmp(key, "End"))
		j = n - 1, d = -1;
	else if (!strcmp(key, "ArrowDown"))
		j = i + 1;
	else if (!strcmp(key, "ArrowUp"))
		j = i < 0 ? n - 1 : i - 1, d = -1;
	else if (!strcmp(key, "PageDown"))
		j = i + page;
	else if (!strcmp(key, "PageUp"))
		j = i - page, d = -1;
	else
		return i;
	j = j < 0 ? 0 : j >= n ? n - 1 : j;
	for (k = j; k >= 0 && k < n; k += d)
		if (usable(&r[k]))
			return k;
	/* none past it: the nearest before */
	for (k = j; k >= 0 && k < n; k -= d)
		if (usable(&r[k]))
			return k;
	return i;
}

/*
 * Type-ahead: the usable row from i on whose label starts with what was
 * typed, each key within a second of the last; the same letter again
 * goes on to the next row that starts with it (browsers do both).
 */
static int row_typed(struct shell *s, const struct poprow *r, int n, int i,
	const char *text)
{
	size_t k = strlen(text), j;
	double t = now_s();
	char label[256];
	int a, from, same = 1;

	if (t - s->ta.at > 1)
		s->ta.len = 0;
	s->ta.at = t;
	if (!k || s->ta.len + k >= sizeof(s->ta.s))
		return i;
	memcpy(s->ta.s + s->ta.len, text, k);
	s->ta.len += k;
	s->ta.s[s->ta.len] = '\0';
	for (j = k; j < s->ta.len; j++)
		if (s->ta.s[j] != s->ta.s[j - k])
			same = 0;
	if (!same)
		k = s->ta.len;
	/* a first letter, or the same again: from the next row */
	from = (same ? i + 1 : i < 0 ? 0 : i) % (n ? n : 1);
	for (a = 0; a < n; a++) {
		int x = (from + a) % n;

		if (!usable(&r[x]))
			continue;
		row_label(&r[x], label, sizeof(label));
		if (!strncasecmp(label, s->ta.s, k))
			return x;
	}
	return i;
}

/* A space typed within a second of another key is type-ahead */
static int typing(struct shell *s, const char *key)
{
	return !strcmp(key, " ") && s->ta.len && now_s() - s->ta.at <= 1;
}

/* A rect of the view (x0, y0, x1, y1) to paint again */
static void pop_damage(struct shell *s, int x0, int y0, int x1, int y1)
{
	int *d = s->pop.dmg;

	if (x0 >= x1 || y0 >= y1)
		return;
	if (!s->pop.dirty) {
		d[0] = x0, d[1] = y0, d[2] = x1, d[3] = y1;
	} else {
		d[0] = x0 < d[0] ? x0 : d[0];
		d[1] = y0 < d[1] ? y0 : d[1];
		d[2] = x1 > d[2] ? x1 : d[2];
		d[3] = y1 > d[3] ? y1 : d[3];
	}
	s->pop.dirty = 1;
}

static void pop_dirty(struct shell *s)
{
	pop_damage(s, s->pop.x, s->pop.y, s->pop.x + s->pop.w,
		s->pop.y + s->pop.h);
}

/* Select option o of sel, as the user does: input and change when it
 * was not the one shown; returns 1 then */
static int sel_set(struct shell *s, soie_node *sel, soie_node *o)
{
	soie_node *c;
	float x, y, w, h;

	if (!o || sel_current(sel) == o)
		return 0;
	for (c = next_in(sel, sel, 1); c; c = next_in(c, sel, 1))
		if (c != o && is_el(c, "option") &&
		    soie_element_get_attr(c, "selected"))
			soie_element_remove_attr(c, "selected");
	soie_element_set_attr(o, "selected", "");
	/* an option has no box: the engine's damage may miss the select */
	if (!soie_element_rect(sel, &x, &y, &w, &h))
		pop_damage(s, (int)floorf(x), (int)floorf(y) - s->page.scroll,
			(int)ceilf(x + w), (int)ceilf(y + h) - s->page.scroll);
	changed(s, sel);
	return 1;
}

static void cat(char **s, size_t *len, const char *t, int esc)
{
	size_t n = strlen(t);

	*s = realloc(*s, *len + n * 6 + 1);
	if (!*s)
		abort();
	for (; *t; t++) {
		const char *r = !esc ? NULL : *t == '<' ? "&lt;" : *t == '&' ?
			"&amp;" : *t == '>' ? "&gt;" : *t == '"' ? "&quot;" :
			NULL;

		if (r) {
			strcpy(*s + *len, r);
			*len += strlen(r);
		} else {
			(*s)[(*len)++] = *t;
		}
	}
	(*s)[*len] = '\0';
}

/* The list's page: a line a row, in the select's font, in the light or
 * the dark system colours */
static char *pop_html(soie_node *sel, const struct poprow *r, int n,
	int dark, float zoom)
{
	static const char *const font[] = { "font-family", "font-size",
		"font-style", "font-weight" };
	char *h = NULL, label[256], *v;
	size_t len = 0;
	int i;

	cat(&h, &len, "<!DOCTYPE html><html style=\"color-scheme:", 0);
	cat(&h, &len, dark ? "dark" : "light", 0);
	for (i = 0; i < 4; i++)
		if ((v = soie_computed_value(sel, NULL, font[i]))) {
			char px[32], *e;
			float f = strtof(v, &e);

			cat(&h, &len, ";", 0);
			cat(&h, &len, font[i], 0);
			cat(&h, &len, ":", 0);
			/* computed lengths are device px, the zoom in: the
			 * list's page has the zoom too */
			if (i == 1 && !strcmp(e, "px") && zoom > 0) {
				snprintf(px, sizeof(px), "%.2fpx", f / zoom);
				cat(&h, &len, px, 0);
			} else {
				cat(&h, &len, v, 1);
			}
			free(v);
		}
	cat(&h, &len, "\"><style>" POP_CSS "</style><body><div id=w>", 0);
	for (i = 0; i < n; i++) {
		cat(&h, &len, "<div class=\"", 0);
		cat(&h, &len, r[i].kind & R_LABEL ? "g" : r[i].kind & R_IN ?
			"i" : "", 0);
		cat(&h, &len, r[i].kind & R_OFF ? " d\">" : "\">", 0);
		row_label(&r[i], label, sizeof(label));
		/* an empty one keeps its line */
		cat(&h, &len, *label ? label : "\xc2\xa0", 1);
		cat(&h, &len, "</div>", 0);
	}
	cat(&h, &len, "</div>", 0);
	return h;
}

/* Is sel in the dark scheme? As the cascade decides (style_dark()) */
static int sel_dark(struct shell *s, soie_node *sel)
{
	char *v = soie_computed_value(sel, NULL, "color-scheme"), *w, *k;
	int dark = 0, light = 0;

	for (w = v ? strtok_r(v, " \t\n", &k) : NULL; w;
	     w = strtok_r(NULL, " \t\n", &k)) {
		dark |= !strcasecmp(w, "dark");
		light |= !strcasecmp(w, "light");
	}
	free(v);
	return dark && (!light || s->dark);
}

static void pop_close(struct shell *s)
{
	if (s->pop.sel)
		pop_dirty(s);
	if (s->pop.doc)
		soie_node_free(s->pop.doc);
	free(s->pop.row);
	free(s->pop.src);
	s->pop.sel = s->pop.page = s->pop.doc = NULL;
	s->pop.row = NULL;
	s->pop.src = NULL;
	s->pop.n = 0;
	s->pop.cur = -1;
}

static void pop_scroll(struct shell *s, int y)
{
	int max = s->pop.height - (s->pop.h - 2);

	y = y > max ? max : y;
	y = y < 0 ? 0 : y;
	if (y != s->pop.scroll) {
		s->pop.scroll = y;
		pop_dirty(s);
	}
}

/* Highlight row i, scrolled into the list's view when show */
static void pop_cur(struct shell *s, int i, int show)
{
	struct poprow *r = s->pop.row;

	if (i == s->pop.cur)
		return;
	if (s->pop.cur >= 0)
		soie_element_remove_attr(r[s->pop.cur].div, "h");
	s->pop.cur = i;
	if (i >= 0) {
		soie_element_set_attr(r[i].div, "h", "");
		if (show && r[i].y < s->pop.scroll)
			pop_scroll(s, (int)floorf(r[i].y));
		else if (show && r[i].y + r[i].h > s->pop.scroll +
			 s->pop.h - 2)
			pop_scroll(s, (int)ceilf(r[i].y + r[i].h) -
				(s->pop.h - 2));
	}
	soie_document_update(s->pop.doc);
	pop_dirty(s);
}

/* Open sel's list, under it if it fits there, else over it, else on
 * the larger side, scrolling */
static void pop_open(struct shell *s, soie_node *sel)
{
	soie_style_options so;
	soie_node *w, *c;
	float sx, sy, sw, sh, cx, cy, cw, ch, x, y;
	int i, top, bottom, need;

	pop_close(s);
	s->ta.len = 0;
	if (!s->page.doc || soie_element_rect(sel, &sx, &sy, &sw, &sh) ||
	    !(s->pop.n = sel_rows(sel, &s->pop.row)))
		goto fail;
	s->pop.dark = sel_dark(s, sel);
	s->pop.src = pop_html(sel, s->pop.row, s->pop.n, s->pop.dark,
		s->zoom);
	s->pop.doc = soie_html_parse(s->pop.src, strlen(s->pop.src), NULL);
	memset(&so, 0, sizeof(so));
	so.width = s->view_w;
	so.height = s->view_h;
	so.zoom = s->zoom;
	so.dark = s->dark;
	soie_style_document(s->pop.doc, &so);
	/* as wide as its widest row: an inline-block's width, its lines
	 * never wrapping (pre), its min-width nothing in a 1 px view */
	soie_layout_document(s->pop.doc, 1, s->view_h);
	if (!(w = find_id(s->pop.doc, "w")) ||
	    soie_element_rect(w, &cx, &cy, &cw, &ch))
		goto fail;
	for (c = soie_node_first_child(w), i = 0; c && i < s->pop.n;
	     c = soie_node_next_sibling(c))
		if (soie_node_get_type(c) == SOIE_ELEMENT)
			s->pop.row[i++].div = c;
	if (i < s->pop.n)
		goto fail;
	top = (int)floorf(sy) - s->page.scroll;
	bottom = (int)ceilf(sy + sh) - s->page.scroll;
	top = top < 0 ? 0 : top > s->view_h ? s->view_h : top;
	bottom = bottom < top ? top : bottom > s->view_h ? s->view_h : bottom;
	need = (int)ceilf(ch) + 2;
	if (need <= s->view_h - bottom || (need > top &&
	    s->view_h - bottom >= top)) {
		s->pop.y = bottom;
		s->pop.h = need < s->view_h - bottom ? need :
			s->view_h - bottom;
	} else {
		s->pop.h = need < top ? need : top;
		s->pop.y = top - s->pop.h;
	}
	s->pop.bar = s->pop.h < need ? POP_BAR : 0;
	s->pop.w = (int)ceilf(cw) + 2 + s->pop.bar;
	if (s->pop.w < (int)ceilf(sw))
		s->pop.w = (int)ceilf(sw);
	if (s->pop.w > s->view_w)
		s->pop.w = s->view_w;
	s->pop.x = (int)floorf(sx);
	if (s->pop.x + s->pop.w > s->view_w)
		s->pop.x = s->view_w - s->pop.w;
	if (s->pop.x < 0)
		s->pop.x = 0;
	if (s->pop.h < 3 || s->pop.w - 2 - s->pop.bar < 1)
		goto fail;
	/* the rows as wide as the list (min-width: 100%) */
	soie_layout_document(s->pop.doc, s->pop.w - 2 - s->pop.bar,
		s->pop.h - 2);
	s->pop.height = (int)ceilf(soie_layout_height(s->pop.doc));
	for (i = 0; i < s->pop.n; i++)
		if (soie_element_rect(s->pop.row[i].div, &x, &y, &cw,
		    &s->pop.row[i].h))
			goto fail;
		else
			s->pop.row[i].y = y;
	s->pop.sel = sel;
	s->pop.page = s->page.doc;
	s->pop.gen = soie_document_generation(s->page.doc);
	s->pop.page_scroll = s->page.scroll;
	s->pop.scroll = 0;
	s->pop.cur = -1;
	s->pop.mx = s->pop.my = -1;
	/* the option shown highlighted, in the middle when it scrolls */
	i = row_of(s->pop.row, s->pop.n, sel_current(sel));
	if (i >= 0 && usable(&s->pop.row[i])) {
		pop_scroll(s, (int)(s->pop.row[i].y - (s->pop.h - 2 -
			s->pop.row[i].h) / 2));
		pop_cur(s, i, 1);
	}
	pop_dirty(s);
	debug(2, "select list: %d rows, %dx%d at %d,%d", s->pop.n, s->pop.w,
		s->pop.h, s->pop.x, s->pop.y);
	return;
fail:
	s->pop.sel = NULL;
	pop_close(s);
}

/*
 * Is the list still of this page and this select? Scripts may have
 * moved the focus, removed the select or changed its options, the page
 * may have scrolled or gone: it closes then. 1 when open.
 */
static int pop_check(struct shell *s)
{
	struct poprow *r;
	unsigned long g;
	char *src = NULL;
	int n, i, same;

	if (!s->pop.sel)
		return 0;
	if (s->pop.page != s->page.doc || s->focus != s->pop.sel ||
	    s->page.scroll != s->pop.page_scroll) {
		pop_close(s);
		return 0;
	}
	g = soie_document_generation(s->page.doc);
	if (g == s->pop.gen)
		return 1;
	if (!has_node(s->page.doc, s->pop.sel)) {
		pop_close(s);
		return 0;
	}
	n = sel_rows(s->pop.sel, &r);
	same = n == s->pop.n;
	for (i = 0; same && i < n; i++)
		same = r[i].opt == s->pop.row[i].opt &&
			r[i].kind == s->pop.row[i].kind;
	if (same)
		src = pop_html(s->pop.sel, r, n, s->pop.dark, s->zoom);
	same = same && !strcmp(src, s->pop.src);
	free(r);
	free(src);
	if (!same) {
		pop_close(s);
		return 0;
	}
	s->pop.gen = g;
	return 1;
}

static int pop_in(struct shell *s, int x, int y)
{
	return x >= s->pop.x && x < s->pop.x + s->pop.w && y >= s->pop.y &&
		y < s->pop.y + s->pop.h;
}

/* The row at view x, y; -1 for none (the border, the scroll bar) */
static int pop_row_at(struct shell *s, int x, int y)
{
	float py = (float)(y - s->pop.y - 1 + s->pop.scroll);
	int i;

	if (x < s->pop.x + 1 || x >= s->pop.x + s->pop.w - 1 - s->pop.bar)
		return -1;
	for (i = 0; i < s->pop.n; i++)
		if (py >= s->pop.row[i].y &&
		    py < s->pop.row[i].y + s->pop.row[i].h)
			return i;
	return -1;
}

/* The pointer at x, y: the usable row under it highlighted; 1 when
 * the highlight moved */
static int pop_hover(struct shell *s, int x, int y)
{
	int i = s->pop.cur;

	s->pop.mx = x;
	s->pop.my = y;
	if (pop_in(s, x, y) && (i = pop_row_at(s, x, y)) >= 0 &&
	    usable(&s->pop.row[i]) && i != s->pop.cur) {
		pop_cur(s, i, 0);
		return 1;
	}
	return 0;
}

/* Row i picked: the list closes, the select takes it */
static void pop_pick(struct shell *s, int i)
{
	soie_node *sel = s->pop.sel, *o = i >= 0 ? s->pop.row[i].opt : NULL;

	pop_close(s);
	if (o)
		sel_set(s, sel, o);
}

/* A click while the list is open: on a row it picks it, on the scroll
 * bar it scrolls a page, anywhere else (the select too) it closes the
 * list, and goes no further */
static void pop_click(struct shell *s, int x, int y)
{
	int i, page = s->pop.h - 2;

	if (!pop_in(s, x, y)) {
		pop_close(s);
	} else if (s->pop.bar && x >= s->pop.x + s->pop.w - 1 - s->pop.bar) {
		pop_scroll(s, s->pop.scroll + (y < s->pop.y + s->pop.h / 2 ?
			-page : page));
	} else if ((i = pop_row_at(s, x, y)) >= 0 && usable(&s->pop.row[i])) {
		pop_pick(s, i);
	}
}

/* A key while the list is open; 1 when taken, 0 for the front's */
static int pop_key(struct shell *s, const char *key, const char *text,
	int mods)
{
	int alt = mods & SOIE_MOD_ALT, i = s->pop.cur, page;

	if (mods & (SOIE_MOD_CTRL | SOIE_MOD_META)) {
		pop_close(s);
		return 0;
	}
	if (!strcmp(key, "Escape")) {
		pop_close(s);
		return 1;
	}
	if (!strcmp(key, "Enter") || !strcmp(key, "Tab") ||
	    !strcmp(key, "F4") || (!strcmp(key, " ") && !typing(s, key)) ||
	    (alt && (!strcmp(key, "ArrowDown") || !strcmp(key, "ArrowUp")))) {
		pop_pick(s, i);
		return 1;
	}
	if (alt) {
		pop_close(s);
		return 0;
	}
	/* rows of the list's view a page */
	page = s->pop.h * s->pop.n / (s->pop.height + 1) - 1;
	i = row_key(s->pop.row, s->pop.n, i, key, page < 1 ? 1 : page);
	if (i == s->pop.cur && text && (unsigned char)*text >= 0x20 &&
	    *text != 0x7f)
		i = row_typed(s, s->pop.row, s->pop.n, i, text);
	if (i != s->pop.cur)
		pop_cur(s, i, 1);
	return 1;
}

/* A key to a focused select, its list closed: arrows and type-ahead
 * pick the next option at once, Space, Enter, F4, Alt+Down open the
 * list; 1 when taken, 0 for the front's */
static int sel_key(struct shell *s, const char *key, const char *text,
	int mods)
{
	soie_node *sel = s->focus;
	struct poprow *r;
	int alt = mods & SOIE_MOD_ALT, n, i, j;

	if (mods & (SOIE_MOD_CTRL | SOIE_MOD_META))
		return 0;
	if (!strcmp(key, "Escape")) {
		set_page_focus(s, NULL, 0);
		return 1;
	}
	if (soie_element_get_attr(sel, "disabled"))
		return 1;
	if (is_dropdown(sel) && (!strcmp(key, "F4") || (alt &&
	    (!strcmp(key, "ArrowDown") || !strcmp(key, "ArrowUp"))) ||
	    (!alt && (!strcmp(key, "Enter") || (!strcmp(key, " ") &&
	    !typing(s, key)))))) {
		s->pop.want = sel;
		return 1;
	}
	if (alt)
		return 0;
	n = sel_rows(sel, &r);
	i = j = row_of(r, n, sel_current(sel));
	if (strcmp(key, "PageUp") && strcmp(key, "PageDown"))
		j = row_key(r, n, i, key, 1);
	if (j == i && text && (unsigned char)*text >= 0x20 && *text != 0x7f)
		j = row_typed(s, r, n, i, text);
	if (j != i && j >= 0)
		sel_set(s, sel, r[j].opt);
	free(r);
	return 1;
}

/* Open the list a click or a key asked for, once their scripts ran:
 * when its select still has the focus */
static void pop_wanted(struct shell *s)
{
	soie_node *sel = s->pop.want;

	s->pop.want = NULL;
	if (sel && s->focus == sel && s->page.doc &&
	    has_node(s->page.doc, sel))
		pop_open(s, sel);
}

/* Fill view rect x0, y0, x1, y1 with rgb, inside clip (x0 y0 x1 y1) */
static void pop_fill(struct shell *s, unsigned char *rgba, int stride,
	const int *clip, int x0, int y0, int x1, int y1, unsigned rgb)
{
	int i, j, r = s->bgra ? 2 : 0;

	x0 = x0 < clip[0] ? clip[0] : x0;
	y0 = y0 < clip[1] ? clip[1] : y0;
	x1 = x1 > clip[2] ? clip[2] : x1;
	y1 = y1 > clip[3] ? clip[3] : y1;
	for (j = y0; j < y1; j++)
		for (i = x0; i < x1; i++) {
			unsigned char *p = rgba + (size_t)j * (size_t)stride +
				(size_t)i * 4;

			p[r] = (unsigned char)(rgb >> 16);
			p[1] = (unsigned char)(rgb >> 8);
			p[2 - r] = (unsigned char)rgb;
			p[3] = 255;
		}
}

/* The open list, over the page, in the view's rect x, y, w, h: a border
 * (ButtonBorder), its page, its scroll bar */
static void pop_paint(struct shell *s, unsigned char *rgba, int stride,
	int x, int y, int w, int h)
{
	int c[4] = { x, y, x + w, y + h }, px = s->pop.x, py = s->pop.y;
	int x1 = px + s->pop.w, y1 = py + s->pop.h, dx1 = x1 - 1 - s->pop.bar;
	int ix0, iy0, ix1, iy1;

	if (!s->pop.sel || s->pop.page != s->page.doc)
		return;
	pop_fill(s, rgba, stride, c, px, py, x1, y1, s->pop.dark ?
		0x8f8f9d : 0x767676);
	if (s->pop.bar) {
		int ih = s->pop.h - 2, th, ty;

		th = ih * ih / (s->pop.height > ih ? s->pop.height : ih);
		th = th < 16 ? (ih < 16 ? ih : 16) : th;
		ty = py + 1 + (s->pop.height > ih ? (ih - th) * s->pop.scroll /
			(s->pop.height - ih) : 0);
		pop_fill(s, rgba, stride, c, dx1, py + 1, x1 - 1, y1 - 1,
			s->pop.dark ? 0x2b2a33 : 0xf0f0f0);
		pop_fill(s, rgba, stride, c, dx1 + 1, ty, x1 - 2, ty + th,
			s->pop.dark ? 0x8f8f9d : 0xa0a0a0);
	}
	ix0 = px + 1 > c[0] ? px + 1 : c[0];
	iy0 = py + 1 > c[1] ? py + 1 : c[1];
	ix1 = dx1 < c[2] ? dx1 : c[2];
	iy1 = y1 - 1 < c[3] ? y1 - 1 : c[3];
	if (ix0 < ix1 && iy0 < iy1) {
		float pclip[4];
		pclip[0] = (float)ix0; pclip[1] = (float)iy0;
		pclip[2] = (float)ix1; pclip[3] = (float)iy1;
		soie_push_text_offset((float)ix0, (float)iy0, pclip);
		paint_doc(s, s->pop.doc, rgba + (size_t)iy0 * (size_t)stride +
			(size_t)ix0 * 4, ix1 - ix0, iy1 - iy0, stride,
			ix0 - px - 1, iy0 - py - 1 + s->pop.scroll);
		soie_pop_text_offset();
	}
}

/* The caret in text field n where the press at x, y is; Shift: the
 * selection goes on to there */
static void field_click(struct shell *s, soie_node *n, int x, int y,
	int mods)
{
	int k = soie_field_offset(s->page.doc, n, (float)x,
		(float)(y + s->page.scroll)), a = s->anchor;
	int keep = (mods & SOIE_MOD_SHIFT) && n == s->focus;
	size_t len = strlen(field_value(n));

	set_page_focus(s, n, k < 0 || k > (int)len ? (int)len : k);
	if (keep) {
		s->anchor = a;
		soie_set_focus_range(s->page.doc, n, a, s->caret);
	}
}

static int is_interactive_node(soie_node *n)
{
	for (; n; n = up(n)) {
		const char *tag, *role;

		if (soie_node_get_type(n) != SOIE_ELEMENT)
			continue;
		if (soie_element_get_attr(n, "disabled"))
			return 0;
		if (editable_host(n))
			return 1;
		tag = soie_element_name(n);
		if (!strcmp(tag, "a") && soie_element_get_attr(n, "href"))
			return 1;
		if (!strcmp(tag, "button") || !strcmp(tag, "input") ||
		    !strcmp(tag, "select") || !strcmp(tag, "textarea") ||
		    !strcmp(tag, "label") || !strcmp(tag, "summary") ||
		    !strcmp(tag, "video") || !strcmp(tag, "audio"))
			return 1;
		if (soie_element_get_attr(n, "onclick") ||
		    soie_element_get_attr(n, "tabindex"))
			return 1;
		role = soie_element_get_attr(n, "role");
		if (role && (!strcasecmp(role, "button") ||
		    !strcasecmp(role, "link") || !strcasecmp(role, "tab") ||
		    !strcasecmp(role, "menuitem")))
			return 1;
		{
			char *cur = soie_computed_value(n, NULL, "cursor");
			int ptr = cur && !strcasecmp(cur, "pointer");
			free(cur);
			if (ptr)
				return 1;
		}
	}
	return 0;
}

static soie_node *hit_smart(struct shell *s, int x, int y, int *ox, int *oy)
{
	static const int dx[12] = { 0, 0, -2, 2, -2, 2, -2, 2, 0, 0, -4, 4 };
	static const int dy[12] = { -3, 3, 0, 0, -3, -3, 3, 3, -5, 5, 0, 0 };
	soie_node *n, *c;
	int i;

	if (ox) *ox = x;
	if (oy) *oy = y;
	if (!s || !s->page.doc)
		return NULL;
	n = soie_hit_test(s->page.doc, (float)x, (float)(y + s->page.scroll));
	if (is_interactive_node(n))
		return n;
	for (i = 0; i < 12; i++) {
		int tx = x + dx[i], ty = y + dy[i];
		if (tx < 0 || ty < 0)
			continue;
		c = soie_hit_test(s->page.doc, (float)tx, (float)(ty + s->page.scroll));
		if (c && c != n && is_interactive_node(c)) {
			if (ox) *ox = tx;
			if (oy) *oy = ty;
			return c;
		}
	}
	return n;
}

static void complete_click(struct shell *s, soie_node *n, int x, int y,
	int mods, int md);

static void click(struct shell *s, int x, int y, int mods)
{
	soie_node *n = hit_smart(s, x, y, &x, &y);
	float cy = (float)y;
	int md = 0;

	if (n) {
		fire(s, n, "pointerdown", (float)x, cy, NULL, mods);
		md = fire(s, n, "mousedown", (float)x, cy, NULL, mods);
		/* W3C order: pointerup -> mouseup -> click run on shell_release() */
		s->pressed = s->page.doc;
		s->press_md = md;
		s->press_node = n;
		s->press_x = x;
		s->press_y = y;
		if (!md) {
			soie_node *tc = is_text_control(n) ? n : editable_host(n);
			if (tc)
				field_click(s, tc, x, y, mods);
		}
	} else {
		s->pressed = s->page.doc;
		s->press_md = 0;
		s->press_node = NULL;
		s->press_x = x;
		s->press_y = y;
	}
}

static void complete_click(struct shell *s, soie_node *n, int x, int y,
	int mods, int md)
{
	soie_node *a, *form, *sm;
	soie_node *foc_before = s->page.doc ? soie_get_focus(s->page.doc, NULL) : NULL;
	const char *t;
	float cy = (float)y;

	if (n) {
		soie_node *was = NULL;
		int box = 0;

		if (!strcmp(soie_element_name(n), "input") &&
		    (t = soie_element_get_attr(n, "type")) &&
		    !soie_element_get_attr(n, "disabled")) {
			if (!strcasecmp(t, "checkbox")) {
				box = soie_element_get_attr(n, "checked") ? 2 : 1;
				toggle_box(n, box == 1);
			} else if (!strcasecmp(t, "radio")) {
				box = 3;
				was = check_radio(n);
			}
		}
		if (fire(s, n, "click", (float)x, cy, NULL, mods)) {
			if (box == 3 && was != n) {
				soie_element_remove_attr(n, "checked");
				if (was)
					soie_element_set_attr(was, "checked", "");
			} else if (box && box != 3) {
				toggle_box(n, box == 2);
			}
			if (box)
				relayout(s);
			return;
		}
		if (box) {
			set_page_focus(s, NULL, 0);
			if (box != 3 || was != n)
				changed(s, n);
			relayout(s);
			return;
		}
		if (s->pending_nav)
			return;
		/* play, pause, seek: only intercept when native controls are enabled */
		if (((a = ancestor(n, "video")) || (a = ancestor(n, "audio"))) &&
		    soie_element_get_attr(a, "controls") &&
		    soie_media_click(a, (float)x, (float)(y + s->page.scroll))) {
			s->page.relayout = 1;
			s->damage_full = 1;
			return;
		}
	}
	/* a text field or contenteditable: ensure focus even if mousedown was prevented */
	{
		soie_node *tc = is_text_control(n) ? n : editable_host(n);
		if (tc) {
			soie_node *foc_now = s->page.doc ? soie_get_focus(s->page.doc, NULL) : NULL;
			if (foc_now == foc_before && s->focus != tc && !soie_element_get_attr(tc, "disabled"))
				field_click(s, tc, x, y, mods);
			return;
		}
	}
	/* Preserve focus if a JS handler explicitly focused a control (e.g. search modal/overlay) */
	if (s->page.doc) {
		soie_node *foc_now = soie_get_focus(s->page.doc, NULL);
		if (foc_now && foc_now != foc_before)
			return;
	}
	/* Clicking a <label> focuses its associated text input/textarea */
	if (n && !md && (a = ancestor(n, "label"))) {
		soie_node *ctl = NULL;
		const char *for_id = soie_element_get_attr(a, "for");
		if (for_id && *for_id && s->page.doc)
			ctl = find_id(s->page.doc, for_id);
		else if (!(ctl = find_tag(a, "input")))
			ctl = find_tag(a, "textarea");
		if (ctl && is_text_control(ctl) && !soie_element_get_attr(ctl, "disabled")) {
			field_click(s, ctl, x, y, mods);
			return;
		}
	}
	/* Clicking an icon/overlay sitting over a search input inside the same form/wrapper */
	if (n && !md && !ancestor(n, "a") && !ancestor(n, "button") && !is_dropdown(n)) {
		soie_node *scope = ancestor(n, "form");
		if (!scope) scope = soie_node_parent(n);
		soie_node *ctl = scope ? find_text_control_at(scope, (float)x, (float)(y + s->page.scroll)) : NULL;
		if (ctl) {
			field_click(s, ctl, x, y, mods);
			return;
		}
	}
	if (is_dropdown(n) && !soie_element_get_attr(n, "disabled")) {
		/* focused, its list opens; not when a script cancelled the
		 * mousedown (a page's own list), as browsers do */
		if (!md) {
			set_page_focus(s, n, 0);
			s->pop.want = n;
		}
		s->pop.ate = 1;
		return;
	}
	if (!md)
		set_page_focus(s, NULL, 0);
	if (!n)
		return;
	form = form_of(n);
	if (!strcmp(soie_element_name(n), "input")) {
		t = soie_element_get_attr(n, "type");
		if (t && !strcasecmp(t, "file") && !soie_element_get_attr(n, "disabled")) {
			if (pick_for_input(s, n)) {
				relayout(s);
				changed(s, n);
			}
			return;
		}
		if (t && (!strcasecmp(t, "submit") || !strcasecmp(t, "image")) &&
		    form) {
			submit(s, form, n);
			return;
		}
	}
	if (!s->scripts && (a = ancestor(n, "label"))) {
		soie_node *ctl = NULL;
		const char *for_id = soie_element_get_attr(a, "for");
		if (for_id && *for_id && s->page.doc)
			ctl = find_id(s->page.doc, for_id);
		else
			ctl = find_tag(a, "input");
		if (ctl && !strcmp(soie_element_name(ctl), "input")) {
			t = soie_element_get_attr(ctl, "type");
			if (t && !strcasecmp(t, "file") && !soie_element_get_attr(ctl, "disabled")) {
				if (pick_for_input(s, ctl)) {
					relayout(s);
					changed(s, ctl);
				}
				return;
			}
		}
	}
	if (!strcmp(soie_element_name(n), "select")) {
		/* a list box, painted without scrolling yet: a click
		 * cycles through its options */
		struct poprow *r;
		int k = sel_rows(n, &r), i = row_of(r, k, sel_current(n));
		int j = row_key(r, k, i, "ArrowDown", 1);

		if (j == i)
			j = row_key(r, k, -1, "Home", 1);
		if (j >= 0 && !soie_element_get_attr(n, "disabled"))
			sel_set(s, n, r[j].opt);
		free(r);
		return;
	}
	if ((a = ancestor(n, "button")) && (form = form_of(a))) {
		t = soie_element_get_attr(a, "type");
		if (!soie_element_get_attr(a, "disabled") && (!t || !*t || !strcasecmp(t, "submit")))
			submit(s, form, a);
		return;
	}
	/* a <details>' summary opens or closes it, but for a link in it */
	if ((sm = ancestor(n, "summary")) && toggle_details(s, sm, n))
		return;
	if ((a = ancestor(n, "a")) && soie_element_get_attr(a, "href")) {
		const char *h = soie_element_get_attr(a, "href");
		const char *tg = link_target(s, a);
		char *abs;

		/* an iframe's link to the page it is in */
		if (s->parent && tg && (!strcasecmp(tg, "_top") ||
		    !strcasecmp(tg, "_parent"))) {
			if (strncasecmp(h, "javascript:", 11))
				frame_navigate_up(s, tg, h);
			return;
		}
		if (s->ui.open && new_window(tg) &&
		    strncasecmp(h, "javascript:", 11) &&
		    (abs = soie_url_resolve(s->page.url, h))) {
			open_window(s, abs);
			free(abs);
		} else {
			navigate(s, h);
		}
	}
}


int shell_context_menu(struct shell *s, int x, int y, int mods)
{
	soie_node *n;
	int handled = 0;

	if (!s || !s->page.doc)
		return 0;
	n = soie_hit_test(s->page.doc, (float)x, (float)(y + s->page.scroll));
	if (!n)
		n = hit_smart(s, x, y, &x, &y);
	if (!n)
		n = find_tag(s->page.doc, "body");
	if (n)
		handled = fire(s, n, "contextmenu", (float)x, (float)y, NULL, mods);
	after_scripts(s);
	return handled != 0;
}

void shell_click(struct shell *s, int x, int y, int mods)
{
	struct frame *f;
	int kx, ky;
	double t = now_s();

	debug(2, "click %d,%d (scroll %d)", x, y, s->page.scroll);
	s->in_input++;
	s->pop.ate = 0;
	s->pressed = NULL;
	s->press_md = 0;
	if (pop_check(s)) {
		pop_click(s, x, y);
		s->pop.ate = 1;
	} else if ((f = frame_at(s, x, y, &kx, &ky))) {
		/* in an iframe: its page's click, and its keys after */
		set_page_focus(s, NULL, 0);
		frame_focus(s, f);
		s->press_frame = f;
		shell_click(f->kid, kx, ky, mods);
		frame_touched(f);
	} else {
		s->press_frame = NULL;
		frame_focus(s, NULL);
		click(s, x, y, mods);
	}
	after_scripts(s);
	pop_wanted(s);
	s->in_input--;
	clamp_scroll(s);
	debug_busy(now_s() - t, "a click", s->page.url);
}

/* Text fields: moves over their value v (len bytes) */

static int word_byte(unsigned char c)
{
	return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
		((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

static int next_char(const char *v, int len, int c)
{
	if (c < len)
		c++;
	while (c < len && ((unsigned char)v[c] & 0xc0) == 0x80)
		c++;
	return c;
}

static int prev_char(const char *v, int c)
{
	if (c > 0)
		c--;
	while (c > 0 && ((unsigned char)v[c] & 0xc0) == 0x80)
		c--;
	return c;
}

/* Ctrl+arrows: to the end of the next word, the start of the last */
static int word_right(const char *v, int len, int c)
{
	while (c < len && !word_byte((unsigned char)v[c]))
		c++;
	while (c < len && word_byte((unsigned char)v[c]))
		c++;
	return c;
}

static int word_left(const char *v, int c)
{
	while (c > 0 && !word_byte((unsigned char)v[c - 1]))
		c--;
	while (c > 0 && word_byte((unsigned char)v[c - 1]))
		c--;
	return c;
}

static int line_start(const char *v, int c)
{
	while (c > 0 && v[c - 1] != '\n')
		c--;
	return c;
}

static int line_end(const char *v, int len, int c)
{
	while (c < len && v[c] != '\n')
		c++;
	return c;
}

/* Up and down a textarea: as many characters into the line */
static int line_move(const char *v, int len, int c, int down)
{
	int ls = line_start(v, c), col = 0, k, to, end;

	for (k = ls; k < c; k = next_char(v, len, k))
		col++;
	if (down) {
		if ((to = line_end(v, len, c)) >= len)
			return len;
		to++;
	} else {
		if (!ls)
			return 0;
		to = line_start(v, ls - 1);
	}
	end = line_end(v, len, to);
	while (col-- > 0 && to < end)
		to = next_char(v, len, to);
	return to;
}

/* The word (or the run of spaces and signs) around c */
static void word_at(const char *v, int len, int c, int *a, int *z)
{
	int w = c < len && word_byte((unsigned char)v[c]);

	if (!w && c > 0 && word_byte((unsigned char)v[c - 1]))
		w = 1, c--;
	*a = *z = c;
	while (*a > 0 && word_byte((unsigned char)v[*a - 1]) == w &&
	    v[*a - 1] != '\n')
		(*a)--;
	while (*z < len && word_byte((unsigned char)v[*z]) == w &&
	    v[*z] != '\n')
		(*z)++;
}

/* A key in text field el: its caret *cp and the selection's other end
 * *ap move, the selection is replaced or deleted. 2 when the value
 * changed, 1 when only the caret or the selection did, 0 for a key it
 * does not know. */
static int field_key(soie_node *doc, soie_node *el, int *ap, int *cp,
	const char *key, const char *text, int mods)
{
	const char *v = field_value(el);
	int len = (int)strlen(v), c = *cp, a = *ap, lo, hi, nc = -1;
	int shift = mods & SOIE_MOD_SHIFT, ctrl = mods & SOIE_MOD_CTRL;
	int is_ta = !strcmp(soie_element_name(el), "textarea");
	int multi = is_ta || is_editable_host(el);
	const char *ins = NULL;
	size_t n;
	char *buf;

	c = c < 0 || c > len ? len : c;
	a = a < 0 || a > len ? c : a;
	lo = a < c ? a : c;
	hi = a < c ? c : a;
	if (mods & SOIE_MOD_ALT)
		return 0;
	if (!strcmp(key, "ArrowLeft") || !strcmp(key, "ArrowRight")) {
		int right = key[5] == 'R';

		if (lo != hi && !shift && !ctrl)
			nc = right ? hi : lo;
		else if (ctrl)
			nc = right ? word_right(v, len, c) : word_left(v, c);
		else
			nc = right ? next_char(v, len, c) : prev_char(v, c);
	} else if (!strcmp(key, "ArrowUp") || !strcmp(key, "ArrowDown")) {
		int down = key[5] == 'D';

		if (!multi)
			nc = down ? len : 0;
		else if (!doc || (nc = soie_field_move(doc, el, c, down ?
		    SOIE_FIELD_DOWN : SOIE_FIELD_UP)) < 0)
			nc = line_move(v, len, c, down);
	} else if (!strcmp(key, "Home") || !strcmp(key, "End")) {
		int end = key[0] == 'E';

		if (!multi || ctrl)
			nc = end ? len : 0;
		else if (!doc || (nc = soie_field_move(doc, el, c, end ?
		    SOIE_FIELD_END : SOIE_FIELD_HOME)) < 0)
			nc = end ? line_end(v, len, c) : line_start(v, c);
	} else if (ctrl && (!strcmp(key, "a") || !strcmp(key, "A"))) {
		if (!len || (a == 0 && c == len))
			return 1;
		*ap = 0;
		*cp = len;
		return 1;
	}
	if (nc >= 0) {
		if (nc == c && (shift || a == c))
			return 1;
		*cp = nc;
		*ap = shift ? a : nc;
		return 1;
	}
	/* what changes the value: the selection goes, the key's text
	 * comes in its place */
	if (!strcmp(key, "Backspace") || !strcmp(key, "Delete")) {
		if (lo == hi) {
			if (key[0] == 'B')
				lo = ctrl ? word_left(v, c) : prev_char(v, c);
			else
				hi = ctrl ? word_right(v, len, c) :
					next_char(v, len, c);
		}
		if (lo == hi)
			return 0;
	} else if (!strcmp(key, "Enter") && (is_ta || (is_editable_host(el) && shift)) && !ctrl) {
		ins = "\n";
	} else if (text && (unsigned char)text[0] >= 0x20 &&
		   text[0] != 0x7f) {
		ins = text;
	} else {
		return 0;
	}
	n = ins ? strlen(ins) : 0;
	if (!(buf = malloc((size_t)len + n + 1)))
		abort();
	memcpy(buf, v, (size_t)lo);
	if (n)
		memcpy(buf + lo, ins, n);
	memcpy(buf + lo + n, v + hi, (size_t)(len - hi) + 1);
	if (is_editable_host(el))
		set_editable_text(doc, el, buf);
	else
		soie_element_set_attr(el, "value", buf);
	free(buf);
	*cp = *ap = lo + (int)n;
	return 2;
}

int shell_edit(soie_node *el, int *cp, const char *key, const char *text)
{
	int a = *cp;

	return field_key(NULL, el, &a, cp, key, text, 0) != 0;
}

static int key_in(struct shell *s, const char *key, const char *text, int mods)
{
	int r = 2;

	debug(2, "key %s%s%s%s", mods & SOIE_MOD_CTRL ? "Ctrl+" : "",
		mods & SOIE_MOD_ALT ? "Alt+" : "", mods & SOIE_MOD_SHIFT ?
		"Shift+" : "", key);
	/* an open list takes the keys, the page sees none (a pop-up) */
	if (pop_check(s)) {
		r = pop_key(s, key, text, mods);
		after_scripts(s);
		return r;
	}
	if (s->page.doc && (fire(s, s->focus ? s->focus :
	    find_tag(s->page.doc, "body"), "keydown", 0, 0, key, mods) ||
	    s->pending_nav)) {
		after_scripts(s);
		return 1;
	}
	if (is_el(s->focus, "select")) {
		r = sel_key(s, key, text, mods);
		after_scripts(s);
		return r;
	}
	if (s->focus) {
		if (!strcmp(key, "Enter")) {
			const char *fname = soie_element_name(s->focus);
			soie_node *form = form_of(s->focus);

			if (fname && !strcmp(fname, "a")) {
				const char *href = soie_element_get_attr(s->focus, "href");
				if (!fire(s, s->focus, "click", 0, 0, NULL, mods) && href && *href)
					navigate(s, href);
				after_scripts(s);
				return 1;
			}
			if (fname && (!strcmp(fname, "video") || !strcmp(fname, "audio"))) {
				soie_media_control(s->focus, SOIE_MEDIA_TOGGLE, 0);
				fire(s, s->focus, "click", 0, 0, NULL, mods);
				after_scripts(s);
				return 1;
			}
			if (fname && !strcmp(fname, "input")) {
				const char *it = soie_element_get_attr(s->focus, "type");
				if (it && !strcasecmp(it, "file") && !soie_element_get_attr(s->focus, "disabled")) {
					if (!fire(s, s->focus, "click", 0, 0, NULL, mods) &&
					    pick_for_input(s, s->focus)) {
						relayout(s);
						changed(s, s->focus);
					}
					after_scripts(s);
					return 1;
				}
			}
			if (fname && !strcmp(fname, "button")) {
				const char *bt = soie_element_get_attr(s->focus, "type");
				if (!fire(s, s->focus, "click", 0, 0, NULL, mods) && form &&
				    (!bt || !strcasecmp(bt, "submit")))
					submit(s, form, s->focus);
				after_scripts(s);
				return 1;
			}
			if (form && fname && strcmp(fname, "textarea") && !is_editable_host(s->focus)) {
				soie_node *def = default_submitter(form);
				if (def) {
					if (!fire(s, def, "click", 0, 0, NULL, mods) && !s->pending_nav)
						submit(s, form, def);
				} else {
					submit(s, form, NULL);
				}
				after_scripts(s);
				return 1;
			}
		}
		if (!strcmp(key, " ") && !is_text_control(s->focus)) {
			const char *fname = soie_element_name(s->focus);
			if (fname && (!strcmp(fname, "video") || !strcmp(fname, "audio"))) {
				soie_media_control(s->focus, SOIE_MEDIA_TOGGLE, 0);
				after_scripts(s);
				return 1;
			}
			if (fname && !strcmp(fname, "button")) {
				soie_node *form = form_of(s->focus);
				const char *bt = soie_element_get_attr(s->focus, "type");
				if (!fire(s, s->focus, "click", 0, 0, NULL, mods) && form &&
				    (!bt || !strcasecmp(bt, "submit")))
					submit(s, form, s->focus);
				after_scripts(s);
				return 1;
			}
		}
		if (!strcmp(key, "Escape")) {
			set_page_focus(s, NULL, 0);
		} else if (is_editable_host(s->focus) && s->page.doc && soie_script_active(s->page.doc)) {
			if ((mods & (SOIE_MOD_CTRL | SOIE_MOD_ALT | SOIE_MOD_META)) &&
			    !((mods & SOIE_MOD_CTRL) && !(mods & (SOIE_MOD_ALT | SOIE_MOD_META)) &&
			      (!strcmp(key, "a") || !strcmp(key, "A") || !strcmp(key, "ArrowLeft") ||
			       !strcmp(key, "ArrowRight") || !strcmp(key, "Backspace") || !strcmp(key, "Delete")))) {
				after_scripts(s);
				return 0;
			}
			s->damage_full = 1;
		} else if ((r = field_key(s->page.doc, s->focus, &s->anchor,
		    &s->caret, key, text, mods))) {
			soie_set_focus_range(s->page.doc, s->focus, s->anchor,
				s->caret);
			if (r == 2) {
				int was_ce = is_editable_host(s->focus);
				int old_len = (int)strlen(field_value(s->focus));
				fire(s, s->focus, "input", 0, 0, key, 0);
				if (s->focus && is_text_control(s->focus)) {
					int new_len = (int)strlen(field_value(s->focus));
					if (new_len != old_len) {
						if (s->caret >= old_len)
							s->caret = new_len;
						else {
							s->caret += (new_len - old_len);
							if (s->caret < 0) s->caret = 0;
							if (s->caret > new_len) s->caret = new_len;
						}
						s->anchor = s->caret;
						soie_set_focus_range(s->page.doc, s->focus, s->anchor, s->caret);
					}
				}
				if (was_ce)
					ce_sync_dom(s);
			}
		} else if (mods & (SOIE_MOD_CTRL | SOIE_MOD_ALT |
		    SOIE_MOD_META)) {
			/* a shortcut the field does not know: the front's */
			after_scripts(s);
			return 0;
		}
		after_scripts(s);
		return 1;
	}
	/* with Ctrl, Alt or Meta a key is the front's shortcut (Ctrl+Page
	 * Up a tab), but Ctrl+Home and Ctrl+End */
	if ((mods & (SOIE_MOD_CTRL | SOIE_MOD_ALT | SOIE_MOD_META)) &&
	    strcmp(key, "Home") && strcmp(key, "End"))
		r = 0;
	else if (!strcmp(key, "ArrowDown"))
		s->page.scroll += 40;
	else if (!strcmp(key, "ArrowUp"))
		s->page.scroll -= 40;
	else if (!strcmp(key, "PageDown") || !strcmp(key, " "))
		s->page.scroll += s->view_h - 40;
	else if (!strcmp(key, "PageUp"))
		s->page.scroll -= s->view_h - 40;
	else if (!strcmp(key, "Home"))
		s->page.scroll = 0;
	else if (!strcmp(key, "End"))
		s->page.scroll = (int)s->page.height;
	else if (!strcmp(key, "Backspace")) {
		go_history(s, -1);
		r = 1;
	} else {
		r = 0;
	}
	if (after_scripts(s) && r)
		r = 1;
	clamp_scroll(s);
	return r;
}

int shell_key(struct shell *s, const char *key, const char *text, int mods)
{
	double t = now_s();
	int r;

	/* an iframe has the keys: what its page does not take is this
	 * page's (it scrolls, or the front's shortcuts) */
	if (s->kfocus && !s->pop.sel &&
	    (r = shell_key(s->kfocus->kid, key, text, mods))) {
		frame_touched(s->kfocus);
		return 1;
	}
	s->in_input++;
	r = key_in(s, key, text, mods);
	pop_wanted(s);
	s->in_input--;
	debug_busy(now_s() - t, "a key", s->page.url);
	return r;
}

/* Is n a node of doc's tree? n is only compared, never read: it may
 * be a freed node's address */
static int in_page(soie_node *doc, const soie_node *n)
{
	soie_node *c = doc;

	if (!n)
		return 0;
	while (c) {
		if (c == n)
			return 1;
		if (soie_node_first_child(c)) {
			c = soie_node_first_child(c);
			continue;
		}
		while (c && c != doc && !soie_node_next_sibling(c))
			c = soie_node_parent(c);
		c = c && c != doc ? soie_node_next_sibling(c) : NULL;
	}
	return 0;
}

/* The page's target at x,y: what is there, else the root (below the
 * content, or out of the view during a drag) */
static soie_node *pointer_target(struct shell *s, int x, int y)
{
	soie_node *n = soie_hit_test(s->page.doc, (float)x,
		(float)(y + s->page.scroll));

	return n ? n : find_tag(s->page.doc, "html");
}

/* pointermove and mousemove; buttons: those held (1 the main one) */
static void pointer_move(struct shell *s, soie_node *n, int x, int y,
	int buttons)
{
	soie_event ev;

	if (!n)
		return;
	memset(&ev, 0, sizeof(ev));
	ev.x = (float)x;
	ev.y = (float)y;
	ev.button = buttons;	/* a move's button is the buttons held */
	ev.type = "pointermove";
	soie_script_event(s->page.doc, n, &ev);
	ev.type = "mousemove";
	soie_script_event(s->page.doc, n, &ev);
	after_scripts(s);
}

void shell_release(struct shell *s, int x, int y, int mods)
{
	soie_node *n;
	int md, dx, dy, is_click;

	if (s->press_frame) {
		struct frame *f = s->press_frame;

		s->press_frame = NULL;
		if (f->doc == s->page.doc && f->kid) {
			shell_release(f->kid, x - f->box[0],
				y + s->page.scroll - f->box[1], mods);
			frame_touched(f);
		}
		return;
	}
	if (!s->pressed || s->pressed != s->page.doc) {
		s->pressed = NULL;
		s->press_node = NULL;
		return;
	}
	s->pressed = NULL;
	md = s->press_md;
	dx = x - s->press_x;
	dy = y - s->press_y;
	if (dx < 0) dx = -dx;
	if (dy < 0) dy = -dy;
	is_click = (dx <= 12 && dy <= 12);
	n = is_click && in_page(s->page.doc, s->press_node) ? s->press_node :
		pointer_target(s, x, y);
	s->press_node = NULL;
	s->in_input++;
	if (n) {
		fire(s, n, "pointerup", (float)x, (float)y, NULL, mods);
		fire(s, n, "mouseup", (float)x, (float)y, NULL, mods);
	}
	if (is_click) {
		/* Do not leave an accidental empty selection active on a normal click */
		if (s->sel.doc == s->page.doc && s->sel.unit == SOIE_SELECT_CHAR &&
		    s->sel.pt[0] == s->sel.pt[2] && s->sel.pt[1] == s->sel.pt[3])
			s->sel.doc = NULL;
		complete_click(s, (n && in_page(s->page.doc, n)) ? n :
			hit_smart(s, x, y, &x, &y), x, y, mods, md);
	}
	after_scripts(s);
	pop_wanted(s);
	s->in_input--;
	clamp_scroll(s);
}

void shell_visible(struct shell *s, int visible)
{
	if (s->hidden == !visible)
		return;
	s->hidden = !visible;
	debug(2, "page %s: %s", visible ? "shown" : "hidden", s->page.url);
	if (s->page.doc && s->page.loading == L_NONE) {
		fire(s, NULL, "visibilitychange", 0, 0, visible ? "visible" :
			"hidden", 0);
		after_scripts(s);
	}
}

/* A key let go: keyup to the focus, or the body */
int shell_key_up(struct shell *s, const char *key, int mods)
{
	int r;

	if (s->kfocus && !s->pop.sel)
		return shell_key_up(s->kfocus->kid, key, mods);
	if (!s->page.doc || pop_check(s))
		return 0;
	r = fire(s, s->focus ? s->focus : find_tag(s->page.doc, "body"),
		"keyup", 0, 0, key, mods);
	after_scripts(s);
	return r;
}

int shell_hover(struct shell *s, int x, int y, char *link, size_t size)
{
	soie_node *n, *a;
	struct frame *f;
	int kx, ky, moved = x != s->mx || y != s->my, r;

	*link = '\0';
	s->mx = x;
	s->my = y;
	if (pop_check(s)) {
		pop_hover(s, x, y);
		if (pop_in(s, x, y))
			return SHELL_ARROW;
	} else if ((f = frame_at(s, x, y, &kx, &ky))) {
		return shell_hover(f->kid, kx, ky, link, size);
	}
	n = hit_smart(s, x, y, NULL, NULL);
	r = (is_text_control(n) || editable_host(n)) ? SHELL_TEXT : SHELL_ARROW;
	if ((a = ancestor(n, "a")) && soie_element_get_attr(a, "href")) {
		char *abs = soie_url_resolve(s->page.url,
			soie_element_get_attr(a, "href"));

		snprintf(link, size, "%s", abs);
		free(abs);
		r = SHELL_HAND;
	}
	/* the page follows the pointer (games, drawing); below the
	 * content, the root has it. With a button held, shell_select_to() */
	if (s->page.doc && moved)
		pointer_move(s, n ? n : find_tag(s->page.doc, "html"), x, y, 0);
	return r;
}

int shell_hit(struct shell *s, int x, int y, char *link, char *image,
	size_t size)
{
	soie_node *n, *a;
	const char *v;
	char *abs;
	struct frame *f;
	int kx, ky;

	if ((f = frame_at(s, x, y, &kx, &ky)))
		return shell_hit(f->kid, kx, ky, link, image, size);
	n = hit_smart(s, x, y, NULL, NULL);

	*link = *image = '\0';
	if ((a = ancestor(n, "a")) && (v = soie_element_get_attr(a, "href")) &&
	    strncasecmp(v, "javascript:", 11) &&
	    (abs = soie_url_resolve(s->page.url, v))) {
		snprintf(link, size, "%s", abs);
		free(abs);
	}
	if ((a = ancestor(n, "img")) && (v = soie_element_get_attr(a, "src")) &&
	    (abs = soie_url_resolve(s->page.url, v))) {
		snprintf(image, size, "%s", abs);
		free(abs);
	}
	return is_text_control(n) || editable_host(n) != NULL;
}

void shell_scroll(struct shell *s, int dy)
{
	debug(3, "scroll %+d", dy);
	/* the wheel over an open list scrolls it, elsewhere closes it */
	if (pop_check(s)) {
		if (pop_in(s, s->pop.mx, s->pop.my)) {
			pop_scroll(s, s->pop.scroll + dy);
			pop_hover(s, s->pop.mx, s->pop.my);
			return;
		}
		pop_close(s);
	}
	/* over an iframe its page scrolls, the page when it cannot */
	{
		struct frame *f;
		int kx, ky, was;
		char link[8];

		if ((f = frame_at(s, s->mx, s->my, &kx, &ky))) {
			was = f->kid->page.scroll;
			/* its own iframes see where the pointer is */
			shell_hover(f->kid, kx, ky, link, sizeof(link));
			shell_scroll(f->kid, dy);
			if (f->kid->page.scroll != was) {
				frame_touched(f);
				return;
			}
		}
	}
	/* an element under the pointer whose overflow scrolls, while it
	 * can go that way; then the page */
	if (s->page.doc) {
		soie_node *n = soie_scroll_wheel(s->page.doc, (float)s->mx,
			(float)(s->my + s->page.scroll), 0, (float)dy);
		/* fallback: scroll active container at viewport center when cursor is on header/edge */
		if (!n && s->view_w > 0 && s->view_h > 0)
			n = soie_scroll_wheel(s->page.doc, (float)s->view_w * 0.5f,
				(float)s->view_h * 0.5f + (float)s->page.scroll, 0, (float)dy);

		if (n) {
			if (s->page.loading == L_NONE) {
				fire(s, n, "scroll", 0, 0, NULL, 0);
				after_scripts(s);
			}
			return;
		}
	}
	{
		int prev = s->page.scroll;

		s->page.scroll += dy;
		clamp_scroll(s);
		if (s->page.scroll != prev && s->page.doc && s->page.loading == L_NONE) {
			fire(s, s->page.doc, "scroll", 0, 0, NULL, 0);
			after_scripts(s);
		}
	}
}

void shell_scroll_to(struct shell *s, int y)
{
	int prev = s->page.scroll;

	pop_close(s);
	s->page.scroll = y;
	clamp_scroll(s);
	if (s->page.scroll != prev && s->page.doc && s->page.loading == L_NONE) {
		fire(s, s->page.doc, "scroll", 0, 0, NULL, 0);
		after_scripts(s);
	}
}

void shell_view(struct shell *s, int *scroll, int *height, int *view)
{
	*scroll = s->page.scroll;
	*height = (int)s->page.height;
	*view = s->view_h;
}

void shell_blur(struct shell *s)
{
	frame_focus(s, NULL);
	pop_close(s);
	set_page_focus(s, NULL, 0);
}

void shell_focus_out(struct shell *s)
{
	if (s->kfocus)
		shell_focus_out(s->kfocus->kid);
	pop_close(s);
}

/* The selection in the focused text control: from *lo to *hi, 0
 * without one */
static int field_range(struct shell *s, int *lo, int *hi)
{
	int len, a = s->anchor, c = s->caret;

	if (!is_text_control(s->focus))
		return 0;
	len = (int)strlen(field_value(s->focus));
	c = c < 0 || c > len ? len : c;
	a = a < 0 || a > len ? c : a;
	*lo = a < c ? a : c;
	*hi = a < c ? c : a;
	return *lo != *hi;
}

int shell_paste(struct shell *s, const char *text)
{
	const char *v;
	char *buf, *o;
	size_t len;
	int multi, lo, hi;

	if (s->kfocus) {
		frame_touched(s->kfocus);
		return shell_paste(s->kfocus->kid, text);
	}
	if (!is_text_control(s->focus))
		return 0;
	if (is_editable_host(s->focus) && s->page.doc && soie_script_active(s->page.doc)) {
		fire(s, s->focus, "paste", 0, 0, text, 0);
		s->damage_full = 1;
		after_scripts(s);
		return 1;
	}
	field_range(s, &lo, &hi);
	v = field_value(s->focus);
	len = strlen(v);
	multi = !strcmp(soie_element_name(s->focus), "textarea");
	buf = malloc(len + strlen(text) + 1);
	if (!buf)
		abort();
	memcpy(buf, v, (size_t)lo);
	o = buf + lo;
	for (; *text; text++) {
		if (*text == '\r' && multi)
			continue;
		if (*text == '\n' || *text == '\r')
			/* one line inputs: line breaks become spaces */
			*o++ = multi ? '\n' : ' ';
		else if ((unsigned char)*text >= 0x20 || *text == '\t')
			*o++ = *text;
	}
	strcpy(o, v + hi);
	s->caret = s->anchor = (int)(o - buf);
	if (is_editable_host(s->focus)) set_editable_text(s->page.doc, s->focus, buf); else soie_element_set_attr(s->focus, "value", buf);
	free(buf);
	soie_set_focus(s->page.doc, s->focus, s->caret);
	{
		int old_len = (int)strlen(field_value(s->focus));
		fire(s, s->focus, "input", 0, 0, NULL, 0);
		if (s->focus && is_text_control(s->focus)) {
			int new_len = (int)strlen(field_value(s->focus));
			if (new_len != old_len) {
				s->caret = s->anchor = new_len;
				soie_set_focus_range(s->page.doc, s->focus, s->anchor, s->caret);
			}
		}
		if (is_editable_host(s->focus)) ce_sync_dom(s);
	}
	after_scripts(s);
	return 1;
}

/* The text selected in the focused field, malloc()ed; not a
 * password's */
static char *field_selection(struct shell *s)
{
	const char *t;
	int lo, hi;

	if (!field_range(s, &lo, &hi))
		return NULL;
	t = soie_element_get_attr(s->focus, "type");
	if (t && !strcasecmp(t, "password"))
		return NULL;
	return strndup(field_value(s->focus) + lo, (size_t)(hi - lo));
}

char *shell_cut(struct shell *s)
{
	char *t;

	if (s->kfocus) {
		frame_touched(s->kfocus);
		return shell_cut(s->kfocus->kid);
	}
	if (is_editable_host(s->focus) && s->page.doc && soie_script_active(s->page.doc)) {
		t = field_selection(s);
		s->in_input++;
		fire(s, s->focus, "cut", 0, 0, NULL, 0);
		s->damage_full = 1;
		after_scripts(s);
		s->in_input--;
		return t;
	}
	t = field_selection(s);

	if (t) {
		s->in_input++;
		field_key(NULL, s->focus, &s->anchor, &s->caret, "Delete", "",
			0);
		soie_set_focus(s->page.doc, s->focus, s->caret);
		fire(s, s->focus, "input", 0, 0, NULL, 0);
		after_scripts(s);
		s->in_input--;
	}
	return t;
}

const char *shell_field(struct shell *s)
{
	const char *v;

	/* an open list takes Escape as a field would (front.c) */
	if (s->pop.sel)
		return "";
	if (s->kfocus)
		return shell_field(s->kfocus->kid);
	if (!is_text_control(s->focus))
		return NULL;
	v = field_value(s->focus);
	return v ? v : "";
}

/* Find */

/* The current match again, after a layout or a new page. */
static void find_again(struct shell *s)
{
	s->found.n = 0;
	if (!s->found.text || !s->page.doc)
		return;
	if (s->found.cur < 1)
		s->found.cur = 1;
	s->found.n = soie_find(s->page.doc, s->found.text, s->found.cur - 1,
		&s->found.x, &s->found.y, &s->found.w, &s->found.h);
	if (s->found.n && s->found.cur > s->found.n) {
		s->found.cur = s->found.n;
		soie_find(s->page.doc, s->found.text, s->found.cur - 1,
			&s->found.x, &s->found.y, &s->found.w, &s->found.h);
	}
}

int shell_find(struct shell *s, const char *text, int dir, int *cur)
{
	*cur = 0;
	if (!text || !*text) {
		free(s->found.text);
		s->found.text = NULL;
		s->found.n = s->found.cur = 0;
		return 0;
	}
	if (!s->found.text || strcmp(s->found.text, text)) {
		free(s->found.text);
		s->found.text = strdup(text);
		s->found.cur = 1;
		dir = 1;	/* show it */
	} else if (dir && s->found.n) {
		s->found.cur += dir;
		if (s->found.cur < 1)
			s->found.cur = s->found.n;
		if (s->found.cur > s->found.n)
			s->found.cur = 1;
	}
	find_again(s);
	if (!s->found.n)
		return 0;
	*cur = s->found.cur;
	if (dir && (s->found.y < (float)s->page.scroll ||
	    s->found.y + s->found.h > (float)(s->page.scroll + s->view_h))) {
		s->page.scroll = (int)s->found.y - s->view_h / 3;
		clamp_scroll(s);
	}
	return s->found.n;
}

/* Selection */

/* The rects of the selection, found again after a layout; 0 without
 * one */
static int sel_rects(struct shell *s)
{
	int n;

	if (!s->sel.doc || s->sel.doc != s->page.doc)
		return 0;
	if (s->sel.n >= 0)
		return s->sel.n;
	n = soie_select(s->page.doc, s->sel.pt, s->sel.unit, s->sel.r,
		s->sel.cap);
	if (n > s->sel.cap) {
		s->sel.cap = n;
		s->sel.r = realloc(s->sel.r, (size_t)n * 4 * sizeof(float));
		if (!s->sel.r) {
			s->sel.cap = 0;
			return 0;
		}
		n = soie_select(s->page.doc, s->sel.pt, s->sel.unit, s->sel.r,
			s->sel.cap);
	}
	return s->sel.n = n;
}

int shell_select_start(struct shell *s, int x, int y, int unit)
{
	char link[16];
	int had, kx, ky;

	/* the press was the list's (it opened, picked or closed it), or
	 * an iframe's: no selection there yet */
	if (s->pop.sel || s->pop.ate || frame_at(s, x, y, &kx, &ky))
		return 0;
	/* a page that cancelled the mousedown (a game, a drag of its own)
	 * gets no text selection, as in browsers */
	if (s->press_md)
		return 0;
	had = sel_rects(s) > 0;
	s->sel.doc = NULL;
	s->fdrag = 0;
	/* in the focused text field (the click put the caret there): a
	 * word, a line or all of it, then a selection as it drags */
	{
		soie_node *hit = s->page.doc ? soie_hit_test(s->page.doc, (float)x, (float)(y + s->page.scroll)) : NULL;
		if (s->page.doc && is_text_control(s->focus) &&
		    (hit == s->focus || (is_editable_host(s->focus) && editable_host(hit) == s->focus))) {
			if (is_editable_host(s->focus) && soie_script_active(s->page.doc))
				return had;
		const char *v = field_value(s->focus);
		int len = (int)strlen(v), c = s->caret > len ? len : s->caret;

		s->fdrag = 1;
		if (unit == SOIE_SELECT_WORD) {
			word_at(v, len, c, &s->anchor, &s->caret);
		} else if (unit != SOIE_SELECT_CHAR) {
			int multi = !strcmp(soie_element_name(s->focus),
				"textarea");

			s->anchor = multi ? line_start(v, c) : 0;
			s->caret = multi ? line_end(v, len, c) : len;
		}
		soie_set_focus_range(s->page.doc, s->focus, s->anchor,
			s->caret);
		return 1;
		}
	}
	/* a press on a link or a field is theirs */
	if (!s->page.doc || shell_hover(s, x, y, link, sizeof(link)) !=
	    SHELL_ARROW)
		return had;
	s->sel.doc = s->page.doc;
	s->sel.pt[0] = s->sel.pt[2] = (float)x;
	s->sel.pt[1] = s->sel.pt[3] = (float)(y + s->page.scroll);
	s->sel.unit = unit;
	s->sel.n = -1;
	return had || sel_rects(s) > 0;
}

int shell_select_to(struct shell *s, int x, int y)
{
	/* a drag on the page: its moves, the main button held */
	if (s->pressed && s->pressed == s->page.doc &&
	    (x != s->mx || y != s->my)) {
		s->mx = x;
		s->my = y;
		pointer_move(s, pointer_target(s, x, y), x, y, 1);
	}
	/* the button held over an open list: it follows the pointer */
	if (pop_check(s))
		return pop_hover(s, x, y);
	/* a drag in the focused text field */
	if (s->fdrag && s->page.doc && is_text_control(s->focus)) {
		int k = soie_field_offset(s->page.doc, s->focus, (float)x,
			(float)(y + s->page.scroll));

		if (k < 0 || k == s->caret)
			return 0;
		s->caret = k;
		soie_set_focus_range(s->page.doc, s->focus, s->anchor,
			s->caret);
		return 1;
	}
	if (!s->sel.doc || s->sel.doc != s->page.doc)
		return 0;
	if (s->sel.pt[2] == (float)x && s->sel.pt[3] == (float)(y +
	    s->page.scroll))
		return 0;
	s->sel.pt[2] = (float)x;
	s->sel.pt[3] = (float)(y + s->page.scroll);
	s->sel.n = -1;
	return 1;
}

void shell_select_all(struct shell *s)
{
	s->sel.doc = s->page.doc;
	s->sel.unit = SOIE_SELECT_ALL;
	s->sel.n = -1;
}

int shell_select_clear(struct shell *s)
{
	int had = sel_rects(s) > 0;

	s->sel.doc = NULL;
	return had;
}

char *shell_selection(struct shell *s)
{
	char *t;

	/* an iframe's field, the field's selection first, then the page's */
	if (s->kfocus && (t = shell_selection(s->kfocus->kid)))
		return t;
	if ((t = field_selection(s)))
		return t;
	if (!sel_rects(s))
		return NULL;
	return soie_select_text(s->page.doc, s->sel.pt, s->sel.unit);
}

/* The loop */

int shell_tick(struct shell *s, int *repaint)
{
	/* media events first: timers their listeners set count below */
	int r = 0, mt = s->page.doc ? soie_media_tick_rect(s->page.doc, &r,
		s->page.dirty) : -1;
	double t0 = now_s(), t1;
	int t, m;

	deliver_messages(s);
	deliver_ws_events(s);
	t = s->page.doc ? soie_script_tick(s->page.doc) : -1;
	deliver_ws_events(s);
	soie_node *d = s->page.doc;
	int l = s->page.loading, n = res_pending(s, -1);

	/* what keeps the window from answering */
	if ((t1 = now_s()) - t0 > 0.1) {
		debug(1, "busy %.2f s: timers and answers of scripts", t1 - t0);
		debug_busy(t1 - t0, "timers and answers of scripts",
			s->page.url);
	}
	*repaint = r;
	if (mt >= 0 && (t < 0 || mt < t))
		t = mt;
	/* a new page, a new stage, a resource: show it */
	collect_jobs(s, 0);
	if (d != s->page.doc || l != s->page.loading ||
	    n != res_pending(s, -1)) {
		/* a resource alone changes no pixel until apply_late()
		 * restyles or lays out with it: the loading line only */
		*repaint = 1;
		if (d != s->page.doc || l != s->page.loading)
			s->damage_full = 1;
		/* scripts may have started: their timers, asked above,
		 * are asked again at once */
		t = 0;
	}
	{
		static unsigned long _last_bg;
		unsigned long _bg = soie_blob_generation();
		if (_bg != _last_bg && s->page.doc) {
			_last_bg = _bg;
			s->page.relayout = 1;
			s->damage_full = 1;
			*repaint = 1;
		}
	}
	m = apply_late(s, repaint);
	if (m >= 0 && (t < 0 || m < t))
		t = m;
	/* an element scrolled (a script, the wheel): its damage to paint */
	if (s->page.doc && s->painted == s->page.doc &&
	    soie_layout_scrolls(s->page.doc) != s->painted_scrolls && !*repaint)
		*repaint = 1;
	m = refresh_wait(s);
	if (m >= 0 && (t < 0 || m < t))
		t = m;
	dl_progress(s);
	/* downloads on their way: told as they go */
	if ((downloads || s->page_dl) && (t < 0 || t > 250))
		t = 250;
	refresh_due(s);
	t1 = now_s();
	if (after_scripts(s)) {
		*repaint = 1;
	} else if (page_changed(s)) {
		/* the scripts laid the page out: its height too */
		layout_done(s);
		*repaint = 1;
	}
	if (now_s() - t1 > 0.1) {
		debug(1, "busy %.2f s: the scripts' changes (restyle, layout)",
			now_s() - t1);
		debug_busy(now_s() - t1, "the scripts' changes (restyle, "
			"layout)", s->page.url);
	}
	if (s->pending_nav)
		t = 0;
	/* the scripts' changes may close the list; the pointer or the
	 * wheel may have changed it: shown */
	pop_check(s);
	if (s->pop.dirty && !*repaint)
		*repaint = 1;
	m = frames_tick(s, repaint);
	if (m >= 0 && (t < 0 || m < t))
		t = m;
	if ((s->msg_inbox || ws_has_events(s->win_id)) &&
	    s->page.doc && s->page.loading == L_NONE &&
	    soie_script_active(s->page.doc))
		t = 0;
	if (s->page.doc && !s->page.done && s->page.loading == L_NONE &&
	    !res_pending(s, -1)) {
		int i, failed = 0;

		for (i = 0; i < s->page.nres; i++)
			failed += s->page.res[i].state == R_FAILED;
		s->page.done = 1;
		debug(1, "all in %.2f s: %d resources, %d failed, page %.0f px",
			now_s() - s->page.t_load, s->page.nres, failed,
			s->page.height);
		{
			long h, rv, m;
			size_t b;

			cache_stats(&h, &rv, &m, &b);
			debug(1, "cache: %ld hits, %ld revalidated, %ld misses, "
				"%zu KB", h, rv, m, b >> 10);
		}
	}
	return t;
}

int shell_dirty(struct shell *s, int *x, int *y, int *w, int *h)
{
	int x0 = (int)s->page.dirty[0], y0 = (int)s->page.dirty[1] -
		s->page.scroll;
	int x1 = (int)(s->page.dirty[0] + s->page.dirty[2] + 1);
	int y1 = (int)(s->page.dirty[1] + s->page.dirty[3] + 1) -
		s->page.scroll;

	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	x1 = x1 > s->view_w ? s->view_w : x1;
	y1 = y1 > s->view_h ? s->view_h : y1;
	if (x0 >= x1 || y0 >= y1)
		return 0;
	*x = x0;
	*y = y0;
	*w = x1 - x0;
	*h = y1 - y0;
	return 1;
}

void shell_bgra(struct shell *s, int on)
{
	s->bgra = on;
}

static int paint_doc(struct shell *s, soie_node *doc, unsigned char *px, int w,
	int h, int stride, int sx, int sy)
{
	return s->bgra ? soie_paint_bgra(doc, px, w, h, stride, sx, sy) :
		soie_paint(doc, px, w, h, stride, sx, sy);
}

/* The match found, an orange highlight, in the view's rect x, y, w, h */
static void highlight(struct shell *s, unsigned char *rgba, int stride, int x,
	int y, int w, int h)
{
	int x0 = (int)s->found.x, y0 = (int)s->found.y - s->page.scroll;
	int x1 = (int)(s->found.x + s->found.w + 1);
	int y1 = (int)(s->found.y + s->found.h + 1) - s->page.scroll, i, j;
	int r = s->bgra ? 2 : 0;

	if (!s->found.n)
		return;
	x0 = x0 < x ? x : x0;
	y0 = y0 < y ? y : y0;
	x1 = x1 > x + w ? x + w : x1;
	y1 = y1 > y + h ? y + h : y1;
	for (j = y0; j < y1; j++)
		for (i = x0; i < x1; i++) {
			unsigned char *p = rgba + (size_t)j * (size_t)stride +
				(size_t)i * 4;

			p[r] = (unsigned char)((p[r] + 255) / 2);
			p[1] = (unsigned char)((p[1] + 150) / 2);
			p[2 - r] = (unsigned char)(p[2 - r] / 2);
		}
}

/* The selection, in blue, in the view's rect x, y, w, h */
static void sel_paint(struct shell *s, unsigned char *rgba, int stride, int x,
	int y, int w, int h)
{
	int n = sel_rects(s), k, i, j;
	int r = s->bgra ? 2 : 0;

	for (k = 0; k < n; k++) {
		const float *f = s->sel.r + k * 4;
		/* rounded alike: rects side by side do not overlap */
		int x0 = (int)floorf(f[0] + 0.5f);
		int y0 = (int)floorf(f[1] + 0.5f) - s->page.scroll;
		int x1 = (int)floorf(f[0] + f[2] + 0.5f);
		int y1 = (int)floorf(f[1] + f[3] + 0.5f) - s->page.scroll;

		x0 = x0 < x ? x : x0;
		y0 = y0 < y ? y : y0;
		x1 = x1 > x + w ? x + w : x1;
		y1 = y1 > y + h ? y + h : y1;
		for (j = y0; j < y1; j++)
			for (i = x0; i < x1; i++) {
				unsigned char *p = rgba + (size_t)j *
					(size_t)stride + (size_t)i * 4;

				p[r] = (unsigned char)((p[r] + 0x3d) / 2);
				p[1] = (unsigned char)((p[1] + 0x8e) / 2);
				p[2 - r] = (unsigned char)((p[2 - r] + 0xe6) /
					2);
			}
	}
}

/*
 * Paint the view's rect x, y, w, h (rgba is the view's top left
 * corner): the page, or until the new one is laid out the old one, or
 * white. Returns the document shown.
 */
static soie_node *paint_view(struct shell *s, unsigned char *rgba,
        int stride, int x, int y, int w, int h)
{
        unsigned char *p = rgba + (size_t)y * (size_t)stride + (size_t)x * 4;
        int j;
        int pushed = (x != 0 || y != 0);

        if (pushed) {
                float clip[4] = { (float)x, (float)y, (float)(x + w), (float)(y + h) };
                soie_push_text_offset((float)x, (float)y, clip);
        }
        if (s->page.doc && !paint_doc(s, s->page.doc, p, w, h, stride, x,
            s->page.scroll + y)) {
                if (pushed)
                        soie_pop_text_offset();
                sel_paint(s, rgba, stride, x, y, w, h);
                highlight(s, rgba, stride, x, y, w, h);
                pop_paint(s, rgba, stride, x, y, w, h);
                return s->page.doc;
        }
        if (s->page.old && !paint_doc(s, s->page.old, p, w, h, stride, x,
            s->page.old_scroll + y)) {
                if (pushed)
                        soie_pop_text_offset();
                return s->page.old;
        }
        if (pushed)
                soie_pop_text_offset();
	for (j = 0; j < h; j++)
		memset(p + (size_t)j * (size_t)stride, 255, (size_t)w * 4);
	return NULL;
}

void shell_paint_rect(struct shell *s, unsigned char *rgba, int stride, int x,
	int y, int w, int h)
{
	paint_view(s, rgba, stride, x, y, w, h);
}

void shell_paint(struct shell *s, unsigned char *rgba, int stride)
{
	float r[4];
	double t0 = now_s();

	stick(s);
	s->painted = paint_view(s, rgba, stride, 0, 0, s->view_w, s->view_h);
	debug(3, "paint all %.3f s", now_s() - t0);
	paint_cost(s, t0);
	s->painted_scroll = s->page.scroll;
	s->painted_gen = s->painted ? soie_document_generation(s->painted) : 0;
	s->painted_scrolls = s->painted ? soie_layout_scrolls(s->painted) : 0;
	/* what changed until now is painted (the first call starts the
	 * engine's tracking) */
	if (s->page.doc)
		soie_layout_damage(s->page.doc, r, 0);
	s->damage_full = 0;
	s->pop.dirty = 0;
	s->fdirty = 0;
}

/* Add rect c (x0 y0 x1 y1) to the n of r. With one it meets it becomes
 * their union when that is no more pixels than the two: what they
 * share is painted once (a layout that moved the page gives rects one
 * over the other, each most of the view). Returns the new count. */
static int rect_add(int (*r)[4], int n, const int *c)
{
	int u[4], v[4], j;

	memcpy(v, c, sizeof(v));
	for (j = 0; j < n; j++) {
		u[0] = v[0] < r[j][0] ? v[0] : r[j][0];
		u[1] = v[1] < r[j][1] ? v[1] : r[j][1];
		u[2] = v[2] > r[j][2] ? v[2] : r[j][2];
		u[3] = v[3] > r[j][3] ? v[3] : r[j][3];
		if ((u[2] - u[0]) * (u[3] - u[1]) > (v[2] - v[0]) * (v[3] -
		    v[1]) + (r[j][2] - r[j][0]) * (r[j][3] - r[j][1]))
			continue;
		memcpy(v, u, sizeof(v));
		if (j != --n)
			memcpy(r[j], r[n], sizeof(*r));
		j = -1;
	}
	memcpy(r[n], v, sizeof(v));
	return n + 1;
}

int shell_paint_changed(struct shell *s, unsigned char *rgba, int stride,
	int (*r)[4], int max)
{
	float f[4 * 32];
	int n, i, k = 0, px = 0;
	double t0 = now_s();

	stick(s);
	/* room for the list's rect */
	if (s->damage_full || !s->page.doc || s->painted != s->page.doc ||
	    s->painted_scroll != s->page.scroll || max > 32 || max < 3 ||
	    (n = soie_layout_damage(s->page.doc, f, max - 2)) < 0) {
		debug(3, "repaint all");
		return -1;
	}
	if (s->pop.dirty) {
		/* the list opened, changed or closed */
		f[n * 4] = (float)s->pop.dmg[0];
		f[n * 4 + 1] = (float)(s->pop.dmg[1] + s->page.scroll);
		f[n * 4 + 2] = (float)(s->pop.dmg[2] - s->pop.dmg[0]);
		f[n * 4 + 3] = (float)(s->pop.dmg[3] - s->pop.dmg[1]);
		n++;
		s->pop.dirty = 0;
	}
	if (s->fdirty) {
		/* iframes' pages that changed */
		f[n * 4] = (float)s->fdmg[0];
		f[n * 4 + 1] = (float)s->fdmg[1];
		f[n * 4 + 2] = (float)(s->fdmg[2] - s->fdmg[0]);
		f[n * 4 + 3] = (float)(s->fdmg[3] - s->fdmg[1]);
		n++;
		s->fdirty = 0;
	}
	for (i = 0; i < n; i++) {
		int c[4];

		c[0] = (int)floorf(f[i * 4]);
		c[1] = (int)floorf(f[i * 4 + 1]) - s->page.scroll;
		c[2] = (int)ceilf(f[i * 4] + f[i * 4 + 2]);
		c[3] = (int)ceilf(f[i * 4 + 1] + f[i * 4 + 3]) - s->page.scroll;
		c[0] = c[0] < 0 ? 0 : c[0];
		c[1] = c[1] < 0 ? 0 : c[1];
		c[2] = c[2] > s->view_w ? s->view_w : c[2];
		c[3] = c[3] > s->view_h ? s->view_h : c[3];
		if (c[0] < c[2] && c[1] < c[3])
			k = rect_add(r, k, c);
	}
	for (i = 0; i < k; i++) {
		/* x y w h for the front */
		r[i][2] -= r[i][0];
		r[i][3] -= r[i][1];
		paint_view(s, rgba, stride, r[i][0], r[i][1], r[i][2],
			r[i][3]);
		px += r[i][2] * r[i][3];
	}
	s->painted_gen = soie_document_generation(s->page.doc);
	s->painted_scrolls = soie_layout_scrolls(s->page.doc);
	debug(3, "paint %d rects, %d px, %.3f s", k, px, now_s() - t0);
	paint_cost(s, t0);
	return k;
}

/* The page shown changed since it was painted: a script's layout (its
 * getBoundingClientRect()) leaves no update for after_scripts() to do */
static int page_changed(struct shell *s)
{
	return s->page.doc && s->painted == s->page.doc &&
		(soie_document_generation(s->page.doc) != s->painted_gen ||
		soie_layout_scrolls(s->page.doc) != s->painted_scrolls);
}

int shell_paint_scroll(struct shell *s, unsigned char *rgba, int stride,
	int *dy)
{
	int d = s->page.scroll - s->painted_scroll, y, n, i, k = 0, px = 0;
	size_t row = (size_t)s->view_w * 4;
	float f[4 * 8];
	int r[8][4];	/* x0 y0 x1 y1 in the view */

	*dy = 0;
	/* the list opened, changed or closed: its pixels are not the
	 * page's to move */
	if (page_changed(s) || s->pop.dirty || (s->pop.sel && d) || s->fdirty)
		return 0;
	/* the old page shown stays until the new one is laid out */
	if (!s->page.doc || s->painted != s->page.doc || !d)
		return 1;
	if (d >= s->view_h || -d >= s->view_h)
		return 0;
	/* sticky boxes moved in the page to stay in the view: where they
	 * were and where they are is painted again, over the moved pixels */
	stick(s);
	if ((n = soie_layout_damage(s->page.doc, f, 8)) < 0)
		return 0;
	if (d > 0) {
		for (y = 0; y < s->view_h - d; y++)
			memmove(rgba + (size_t)y * (size_t)stride, rgba +
				(size_t)(y + d) * (size_t)stride, row);
		paint_view(s, rgba, stride, 0, s->view_h - d, s->view_w, d);
	} else {
		for (y = s->view_h - 1; y >= -d; y--)
			memmove(rgba + (size_t)y * (size_t)stride, rgba +
				(size_t)(y + d) * (size_t)stride, row);
		paint_view(s, rgba, stride, 0, 0, s->view_w, -d);
	}
	for (i = 0; i < n; i++) {
		int c[4];

		c[0] = (int)floorf(f[i * 4]);
		c[1] = (int)floorf(f[i * 4 + 1]) - s->page.scroll;
		c[2] = (int)ceilf(f[i * 4] + f[i * 4 + 2]);
		c[3] = (int)ceilf(f[i * 4 + 1] + f[i * 4 + 3]) - s->page.scroll;
		/* in the view, less the band just painted: a bar at the
		 * bottom is in it already */
		c[0] = c[0] < 0 ? 0 : c[0];
		c[1] = c[1] < (d < 0 ? -d : 0) ? (d < 0 ? -d : 0) : c[1];
		c[2] = c[2] > s->view_w ? s->view_w : c[2];
		c[3] = c[3] > s->view_h - (d > 0 ? d : 0) ?
			s->view_h - (d > 0 ? d : 0) : c[3];
		if (c[0] < c[2] && c[1] < c[3])
			k = rect_add(r, k, c);
	}
	for (i = 0; i < k; i++) {
		paint_view(s, rgba, stride, r[i][0], r[i][1],
			r[i][2] - r[i][0], r[i][3] - r[i][1]);
		px += (r[i][2] - r[i][0]) * (r[i][3] - r[i][1]);
	}
	debug(3, "scroll %d: its band, %d rects, %d px", d, k, px);
	s->painted_scroll = s->page.scroll;
	*dy = d;
	return 1;
}

static char *slurp(const char *path, size_t *len);

/*
 * Debugging: $SOIE_DEBUG_JS_START, a script that runs before the page's
 * own ones (first in its <head>), to watch them from the start.
 */
static void debug_js_start(struct shell *s)
{
	const char *path = getenv("SOIE_DEBUG_JS_START");
	soie_node *head, *el;
	char *src;
	size_t len;

	if (!path || !s->page.doc || !(head = find_tag(s->page.doc, "head")) ||
	    !(src = slurp(path, &len)))
		return;
	el = soie_element_new(s->page.doc, SOIE_NS_HTML, "script");
	soie_node_append(el, soie_text_new(s->page.doc, src, len));
	soie_node_insert_before(head, el, soie_node_first_child(head));
	free(src);
	debug(1, "%s runs first", path);
}

/* A whole file, NULL when it cannot be read */
static char *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "r");
	char *s = NULL;
	size_t n;

	*len = 0;
	if (!f)
		return NULL;
	for (;;) {
		s = realloc(s, *len + 65536);
		if (!s)
			abort();
		n = fread(s + *len, 1, 65536, f);
		*len += n;
		if (n < 65536)
			break;
	}
	fclose(f);
	return s;
}

/*
 * Debugging: run the JavaScript of $SOIE_DEBUG_JS in the page, read
 * again each time, in a block; its console.log() shows with
 * SOIE_DEBUG=2. A script element appended to the body, removed after.
 */
int shell_debug_js(struct shell *s)
{
	const char *path = getenv("SOIE_DEBUG_JS");
	soie_node *body, *el, *t;
	char *src, *body_src;
	size_t len = 0, n;

	if (!path || !s->page.doc || !(body = find_tag(s->page.doc, "body")))
		return -1;
	if (!(body_src = slurp(path, &n)))
		return -1;
	/* in a block: its const and let are new at each run */
	src = malloc(n + 3);
	if (!src)
		abort();
	src[len++] = '{';
	memcpy(src + len, body_src, n);
	len += n;
	free(body_src);
	src[len++] = '\n';
	src[len++] = '}';
	debug(1, "running %s", path);
	el = soie_element_new(s->page.doc, SOIE_NS_HTML, "script");
	t = soie_text_new(s->page.doc, src, len);
	free(src);
	soie_node_append(el, t);
	soie_node_append(body, el);
	soie_script_element(el);
	soie_node_remove(el);
	after_scripts(s);
	return 0;
}

/*
 * Save the page for a bug report: its DOM as HTML (after the scripts)
 * and, beside it, the address, the trail, the DOM and box trees.
 */
int shell_dump(struct shell *s, char *path, size_t size)
{
	const char *dir = debug_dir();
	char *html, *dom, *boxes;
	size_t hl = 0, dl = 0, bl = 0;
	FILE *f;
	long t = (long)time(NULL);

	if (!dir || !s->page.doc)
		return -1;
	snprintf(path, size, "%s/page-%ld.html", dir, t);
	html = soie_node_serialize(s->page.doc, 1, &hl);
	if (!(f = fopen(path, "w")))
		return -1;
	fwrite(html ? html : "", 1, hl, f);
	fclose(f);
	free(html);
	snprintf(path, size, "%s/page-%ld.txt", dir, t);
	if (!(f = fopen(path, "w")))
		return -1;
	fprintf(f, "soie %s\nurl: %s\nview: %dx%d, scroll %d, page height "
		"%.0f\nreplay: soie-render -X -b '%s' -w %d -H %d -o out.png "
		"%s/page-%ld.html\n\nlast events:\n", soie_version(),
		s->page.url, s->view_w, s->view_h, s->page.scroll,
		s->page.height, s->page.url, s->view_w, s->view_h, dir, t);
	fflush(f);
	debug_trail(fileno(f));
	/* with what most rendering bugs come down to */
	dom = soie_node_dump_style(s->page.doc, "display,position,z-index,"
		"opacity,transform,visibility,pointer-events,overflow,width,"
		"height,min-width,max-width,box-sizing,flex-grow,flex-shrink,"
		"flex-basis,margin-left,margin-right,padding-left,padding-right,"
		"background-color,color", &dl);
	boxes = soie_layout_dump(s->page.doc, &bl);
	fprintf(f, "\nDOM, computed styles:\n");
	fwrite(dom ? dom : "", 1, dl, f);
	fprintf(f, "\nboxes:\n");
	fwrite(boxes ? boxes : "", 1, bl, f);
	fclose(f);
	free(dom);
	free(boxes);
	debug(1, "page saved: %s", path);
	return 0;
}

/*
 * The source tree path is in: a directory above it (three at most)
 * with the engine's sources (lib/soie/soie.h) and ext/. Its ext/ in
 * out; 0 when path is not in a tree (installed).
 */
static int tree_ext(const char *path, char *out, size_t size)
{
	char d[4096], t[4200];
	char *e;
	int up;

	if (!path || !realpath(path, d))
		return 0;
	for (up = 0; up < 4 && (e = strrchr(d, '/')) && e != d; up++) {
		*e = '\0';
		snprintf(t, sizeof(t), "%s/lib/soie/soie.h", d);
		if (access(t, F_OK))
			continue;
		snprintf(out, size, "%s/ext", d);
		return !access(out, F_OK);
	}
	return 0;
}

/*
 * The extensions of the build in use: $SOIE_EXT_DIR, else those of the
 * source tree the program (xsoie, a demo) or libsoie (a program built
 * on the tree's) runs from, else the installed ones.
 */
static const char *ext_dir(char *buf, size_t size)
{
	const char *dir = getenv("SOIE_EXT_DIR");
	const char *(*fn)(void) = soie_version;
	Dl_info info;
	void *at;

	if (dir && *dir)
		return dir;
	if (tree_ext("/proc/self/exe", buf, size))
		return buf;
	/* a function's address as data, without a cast ISO C forbids */
	memcpy(&at, &fn, sizeof(at));
	if (dladdr(at, &info) &&
	    tree_ext(info.dli_fname, buf, size))
		return buf;
	return SOIE_EXT_DIR;
}

int shell_init(void)
{
	char buf[4200];
	const char *dir;
	int k;

	if (fetch_fd >= 0)
		return fetch_fd;
	signal(SIGPIPE, SIG_IGN);
	debug_init();
	main_thread = pthread_self();
	dir = ext_dir(buf, sizeof(buf));
	k = soie_ext_load_dir(dir);
	debug(1, "soie %s, %d extensions from %s", soie_version(), k, dir);
	fetch_fd = fetch_start(6);
	return fetch_fd;
}

static void ui_none(void *data, const char *text)
{
	(void)data;
	(void)text;
}

struct shell *shell_new(const struct shell_ui *ui, void *data, int js)
{
	struct shell *s = calloc(1, sizeof(*s));

	if (!s)
		abort();
	if (ui)
		s->ui = *ui;
	if (!s->ui.title)
		s->ui.title = ui_none;
	if (!s->ui.address)
		s->ui.address = ui_none;
	if (!s->ui.alert)
		s->ui.alert = ui_none;
	s->ui_data = data;
	s->host.data = s;
	s->host.request = page_request;
	s->host.navigate = js_navigate;
	s->host.download = js_download;
	s->host.pick_file = js_pick_file;
	s->host.read_file = js_read_file;
	s->host.message = js_message;
	s->host.viewport = js_viewport;
	s->host.scroll = js_scroll;
	s->host.url = js_url;
	s->host.frame_info = js_frame_info;
	s->host.frame_win = js_frame_win;
	s->host.frame_lookup = js_frame_lookup;
	s->host.frame_count = js_frame_count;
	s->host.frame_closed = js_frame_closed;
	s->host.frame_post = js_frame_post;
	s->host.port_pair = js_port_pair;
	s->host.port_post = js_port_post;
	s->host.port_close = js_port_close;
	s->host.ws_open = js_ws_open;
	s->host.ws_send = js_ws_send;
	s->host.ws_close = js_ws_close;
	s->host.confirm = js_confirm;
	s->host.prompt = js_prompt;
	s->host.win_open = js_win_open;
	s->host.win_opener = js_win_opener;
	s->host.win_close = js_win_close;
	s->win_id = ++next_win_id;
	s->scripts = js;
	s->hist.cur = -1;
	s->view_w = 1024;
	s->view_h = 734;
	s->zoom = 1;
	s->damage_full = 1;
	s->next = shells;
	shells = s;
	return s;
}

void shell_free(struct shell *s)
{
	struct sdl *x;
	struct shell **p;
	struct job *j;
	int i;

	if (!s)
		return;
	for (p = &shells; *p && *p != s; p = &(*p)->next)
		;
	if (*p)
		*p = s->next;
	/* its page load stops, its downloads go on without it */
	if (s->page_dl)
		s->page_dl->cancel = 1;
	for (x = downloads; x; x = x->next)
		if (x->s == s)
			x->s = NULL;
	ws_close_owner(s->win_id);
	frames_free(s);
	xmsg_free_list(s->msg_inbox);
	s->msg_inbox = s->msg_tail = NULL;
	xports_drop_owner(s->win_id);
	/* soie_node_free() stops their scripts */
	if (s->page.doc)
		soie_node_free(s->page.doc);
	if (s->page.old)
		soie_node_free(s->page.old);
	drop_resources(s);
	free(s->page.user_css);
	free(s->page.want);
	for (i = 0; i < s->hist.n; i++)
		free(s->hist.url[i]);
	while ((j = s->inbox)) {
		s->inbox = j->next;
		job_free(j);
	}
	job_free(s->deferred);
	free(s->pending_nav);
	free(s->pending_open);
	free(s->drop_path);
	free(s->refresh_url);
	auth_forget(s);
	free(s->found.text);
	free(s->sel.r);
	pop_close(s);
	free(s);
}

void shell_relayout(struct shell *s)
{
	int i;
	if (!s)
		return;
	pop_close(s);
	s->damage_full = 1;
	for (i = 0; i < s->nframes; i++) {
		s->frames[i].stale = 1;
		if (s->frames[i].kid)
			shell_relayout(s->frames[i].kid);
	}
	if (s->page.doc) {
		relayout(s);
		clamp_scroll(s);
	}
}

static void fire_resize_event(struct shell *s)
{
	if (!s || !s->page.doc || s->page.loading != L_NONE)
		return;
	fire(s, NULL, "resize", 0, 0, NULL, 0);
	after_scripts(s);
}

void shell_set_viewport(struct shell *s, int w, int h, float zoom)
{
	int i, zchg;

	if (zoom < 0.1f)
		zoom = 0.1f;
	if (zoom > 10)
		zoom = 10;
	zchg = (zoom != s->zoom);
	if (!zchg && w == s->view_w && h == s->view_h)
		return;
	debug(2, "viewport %dx%d zoom %.2f", w, h, zoom);
	pop_close(s);
	memset(s->page.dirty, 0, sizeof(s->page.dirty));
	if (zchg) {
		s->page.scroll = (int)((float)s->page.scroll * zoom / s->zoom);
		s->zoom = zoom;
		for (i = 0; i < s->nframes; i++)
			if (s->frames[i].kid) {
				shell_zoom(s->frames[i].kid, zoom);
				s->frames[i].stale = 1;
			}
	}
	s->view_w = w;
	s->view_h = h;
	s->damage_full = 1;
	if (s->page.doc) {
		relayout(s);
		clamp_scroll(s);
		fire_resize_event(s);
	}
}

void shell_resize(struct shell *s, int w, int h)
{
	debug(2, "resize %dx%d", w, h);
	pop_close(s);
	memset(s->page.dirty, 0, sizeof(s->page.dirty));
	s->view_w = w;
	s->view_h = h;
	s->damage_full = 1;
	if (s->page.doc) {
		relayout(s);
		clamp_scroll(s);
		fire_resize_event(s);
	}
}

void shell_zoom(struct shell *s, float zoom)
{
	int i;

	if (zoom < 0.1f)
		zoom = 0.1f;
	if (zoom > 10)
		zoom = 10;
	if (zoom == s->zoom)
		return;
	debug(2, "zoom %.2f", zoom);
	pop_close(s);
	memset(s->page.dirty, 0, sizeof(s->page.dirty));
	/* the same place of the page stays at the top */
	s->page.scroll = (int)((float)s->page.scroll * zoom / s->zoom);
	s->zoom = zoom;
	s->damage_full = 1;
	for (i = 0; i < s->nframes; i++)
		if (s->frames[i].kid) {
			shell_zoom(s->frames[i].kid, zoom);
			s->frames[i].stale = 1;
		}
	if (s->page.doc) {
		relayout(s);
		clamp_scroll(s);
		fire_resize_event(s);
	} else {
		clamp_scroll(s);
	}
}

float shell_get_zoom(struct shell *s)
{
	return s->zoom;
}

void shell_dark(struct shell *s, int on)
{
	int i;

	if (!on == !s->dark)
		return;
	debug(2, "%s colours", on ? "dark" : "light");
	pop_close(s);
	s->dark = !!on;
	s->damage_full = 1;
	for (i = 0; i < s->nframes; i++)
		if (s->frames[i].kid) {
			shell_dark(s->frames[i].kid, on);
			s->frames[i].stale = 1;
		}
	if (s->page.doc)
		relayout(s);
}

/* "dark" in a theme's name, any case: Adwaita-dark, Adwaita:dark */
static int dark_name(const char *n)
{
	for (; *n; n++)
		if (!strncasecmp(n, "dark", 4))
			return 1;
	return 0;
}

/* Terminal dark-mode detection without any GUI/GTK dependency:
 * checks SOIE_DARK=1/0, else COLORFGBG ("fg;bg" where bg < 7 is dark). */
int shell_system_dark(void)
{
	/* Respect site default (light) unless dark mode is explicitly requested */
	const char *d = getenv("SOIE_DARK");

	if (d && *d)
		return *d == '1' || !strcasecmp(d, "true") || dark_name(d);
	return 0;
}

void shell_private(struct shell *s)
{
	s->private = SOIE_REQ_PRIVATE;
	s->host.flags = page_flags(s);
}

void shell_forget_logins(int private)
{
	net_auth_clear(private);
}

void shell_load(struct shell *s, const char *url)
{
	load(s, url, NULL, 1);
}

void shell_load_html(struct shell *s, const char *html, const char *url)
{
	if (!url || !*url)
		url = "about:blank";
	debug(1, "load html at %s", url);
	load_start(s, url, 1);
	load_here(s, url, html ? html : "");
}

void shell_go(struct shell *s, const char *typed)
{
	const char *e, *fmt, *pc;
	char *v, *q = NULL, *url;
	size_t n, qlen = 0;

	while (*typed == ' ' || *typed == '\t')
		typed++;
	for (e = typed + strlen(typed); e > typed && (e[-1] == ' ' ||
	     e[-1] == '\t'); e--)
		;
	if (e == typed)
		return;
	v = strndup(typed, (size_t)(e - typed));
	n = strlen(v);
	if (strstr(v, "://") || !strncasecmp(v, "about:", 6) ||
	    !strncasecmp(v, "data:", 5) || scheme_of(v) >= 0) {
		url = strdup(v);
	} else if (v[0] == '/') {
		/* a path, not a URL: its #, ? and % are the file's name */
		char *o;

		url = malloc(3 * n + 8);
		o = url + sprintf(url, "file://");
		for (pc = v; *pc; pc++) {
			if (*pc == '#' || *pc == '?' || *pc == '%')
				o += sprintf(o, "%%%02X", *pc);
			else
				*o++ = *pc;
		}
		*o = 0;
	} else if (!strchr(v, ' ') && (strchr(v, '.') || strchr(v, ':') ||
		   !strcmp(v, "localhost"))) {
		url = malloc(n + 9);
		sprintf(url, "https://%s", v);
	} else {
		/* words: a search, %s in the URL becomes them */
		const struct shell_settings *st = settings_get();

		fmt = st && *st->search ? st->search : getenv("SOIE_SEARCH");
		if (!fmt || !strstr(fmt, "%s"))
			fmt = "https://lite.duckduckgo.com/lite/?q=%s";
		pc = strstr(fmt, "%s");
		q = calloc(1, 1);
		urlencode(&q, &qlen, v);
		url = malloc(strlen(fmt) + qlen + 1);
		memcpy(url, fmt, (size_t)(pc - fmt));
		strcpy(url + (pc - fmt), q);
		strcat(url, pc + 2);
		free(q);
	}
	load(s, url, NULL, 1);
	free(url);
	free(v);
}

int shell_can_go(struct shell *s, int delta)
{
	int to = s->hist.cur + delta;

	if (delta < 0 && s->page.js_can_back)
		return 1;
	if (delta > 0 && s->page.js_can_fwd)
		return 1;
	return delta && to >= 0 && to < s->hist.n;
}

void shell_history(struct shell *s, int delta)
{
	go_history(s, delta);
}

void shell_reload(struct shell *s)
{
	s->reload = 1;
	load(s, s->page.url, NULL, 0);
	s->reload = 0;
}

const char *shell_url(struct shell *s)
{
	return s->page.url;
}

int shell_loading(struct shell *s, const char **text)
{
	int n = res_pending(s, -1) + (s->page.loading == L_DOC);

	snprintf(s->loading_text, sizeof(s->loading_text),
		"Loading%s (%d)...", s->page.loading == L_DOC ? " the page" :
		"", n);
	*text = s->loading_text;
	return n;
}

/* Offscreen: wait for the page and its resources, 60 s at most. */
static void pump(struct shell *s)
{
	double end = now_s() + 60;
	struct pollfd p;
	int r;

	while ((s->page.loading != L_NONE || res_pending(s, -1)) &&
	    now_s() < end) {
		p.fd = fetch_fd;
		p.events = POLLIN;
		poll(&p, 1, 200);
		collect_jobs(s, 0);
		apply_late(s, &r);
	}
	s->page.laid_out = 0;
	apply_late(s, &r);
}

/* Offscreen: the iframes the paint found, loaded and painted, 20 s at
 * most */
static void pump_frames(struct shell *s)
{
	double end = now_s() + 20;
	struct pollfd p;
	int r = 0;

	frames_tick(s, &r);
	while (frames_busy(s) && now_s() < end) {
		p.fd = fetch_fd;
		p.events = POLLIN;
		poll(&p, 1, 200);
		frames_tick(s, &r);
	}
	frames_tick(s, &r);
}

/* Offscreen: let scripts navigate and their timers run, 3 s at most. */
static void settle_offscreen(struct shell *s)
{
	struct timespec t0, t;
	int d, spent, hops = 0;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		if (refresh_wait(s) >= 0 && refresh_wait(s) <= 3000 &&
		    hops < 5) {
			struct timespec w;
			int ms = refresh_wait(s);

			w.tv_sec = ms / 1000;
			w.tv_nsec = (long)(ms % 1000) * 1000000;
			nanosleep(&w, NULL);
			refresh_due(s);
		}
		if (s->pending_nav && hops++ < 5) {
			after_scripts(s);
			pump(s);
			continue;
		}
		d = s->page.doc ? soie_script_tick(s->page.doc) : -1;
		if (after_scripts(s))
			pump(s);
		clock_gettime(CLOCK_MONOTONIC, &t);
		spent = (int)((t.tv_sec - t0.tv_sec) * 1000 +
			(t.tv_nsec - t0.tv_nsec) / 1000000);
		if (d < 0 || spent + d > 3000)
			break;
		t.tv_sec = d / 1000;
		t.tv_nsec = (long)(d % 1000) * 1000000;
		nanosleep(&t, NULL);
	}
}

/* Offscreen: render the page to a PNG, for tests and scripts. */
static int render_png(struct shell *s, const char *path)
{
	unsigned char *px = calloc((size_t)s->view_w * (size_t)s->view_h, 4);
	FILE *f = fopen(path, "wb");
	png_structp p;
	png_infop info;
	int y, h = s->view_h, round;

	if (!f || !px)
		return 1;
	/* background images are asked for when painted: paint again
	 * once they came */
	for (round = 0; round < 4; round++) {
		soie_paint(s->page.doc, px, s->view_w, h, s->view_w * 4, 0, 0);
		if (!res_pending(s, -1) && !frames_busy(s))
			break;
		pump(s);
		pump_frames(s);
	}
	p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	info = png_create_info_struct(p);
	if (setjmp(png_jmpbuf(p)))
		return 1;
	png_init_io(p, f);
	png_set_IHDR(p, info, (png_uint_32)s->view_w, (png_uint_32)h, 8,
		PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE,
		PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(p, info);
	for (y = 0; y < h; y++)
		png_write_row(p, px + (size_t)y * (size_t)s->view_w * 4);
	png_write_end(p, info);
	png_destroy_write_struct(&p, &info);
	fclose(f);
	free(px);
	return 0;
}


int shell_render_png(struct shell *s, const char *url, const char *path)
{
	load(s, url, NULL, 1);
	pump(s);
	settle_offscreen(s);
	return render_png(s, path);
}

void shell_set_skip_iframe_text(struct shell *s, int on)
{
	int i;
	if (!s)
		return;
	if (s->skip_iframe_text != (on != 0)) {
		s->skip_iframe_text = (on != 0);
		for (i = 0; i < s->nframes; i++) {
			s->frames[i].stale = 1;
			if (s->frames[i].kid)
				shell_set_skip_iframe_text(s->frames[i].kid, on);
		}
	}
}

void shell_collect_iframe_texts(struct shell *s)
{
	int i;
	if (!s || !s->page.doc || !soie_text_sink_active())
		return;
	for (i = 0; i < s->nframes; i++) {
		struct frame *f = &s->frames[i];
		float vx, vy, clip[4];
		int w, h;

		if (f->doc != s->page.doc || !f->kid || !f->kid->page.doc)
			continue;
		if (f->box[2] <= 0 || f->box[3] <= 0)
			continue;
		w = f->kid->view_w;
		h = f->kid->view_h;
		if (w <= 0 || h <= 0)
			continue;
		/* Always ensure f->px matches f->kid->view_w x f->kid->view_h
		 * before calling shell_paint() — prevents heap overflow / SIGSEGV! */
		if (!f->px || f->w != w || f->h != h) {
			unsigned char *np = realloc(f->px, (size_t)w * (size_t)h * 4u);
			if (!np)
				continue;
			f->px = np;
			f->w = w;
			f->h = h;
		}
		vx = (float)f->box[0];
		vy = (float)(f->box[1] - s->page.scroll);
		if (vx + (float)w <= 0 || vy + (float)h <= 0 ||
		    vx >= (float)s->view_w || vy >= (float)s->view_h)
			continue;
		clip[0] = vx;
		clip[1] = vy;
		clip[2] = vx + (float)w;
		clip[3] = vy + (float)h;
		soie_push_text_offset(vx, vy, clip);
		/* Paint cleanly OUTSIDE parent's paint() — zero re-entrancy! */
		shell_paint(f->kid, f->px, w * 4);
		shell_collect_iframe_texts(f->kid);
		soie_pop_text_offset();
	}
}


int shell_selection_rects(struct shell *s, float (*rects)[4], int max)
{
	int n, i, out = 0;

	if (!s || !rects || max <= 0 || !s->page.doc)
		return 0;
	n = sel_rects(s);
	for (i = 0; i < n && out < max; i++) {
		const float *f = &s->sel.r[i * 4];
		float x0 = f[0];
		float y0 = f[1] - (float)s->page.scroll;
		float x1 = f[0] + f[2];
		float y1 = f[1] + f[3] - (float)s->page.scroll;
		if (x1 <= 0 || y1 <= 0 || x0 >= (float)s->view_w || y0 >= (float)s->view_h)
			continue;
		rects[out][0] = x0 < 0 ? 0 : x0;
		rects[out][1] = y0 < 0 ? 0 : y0;
		rects[out][2] = x1 > (float)s->view_w ? (float)s->view_w : x1;
		rects[out][3] = y1 > (float)s->view_h ? (float)s->view_h : y1;
		out++;
	}
	if (out == 0 && s->focus && is_text_control(s->focus) && s->anchor != s->caret) {
		float x, y, w, h;
		if (!soie_element_rect(s->focus, &x, &y, &w, &h) && w > 0 && h > 0) {
			rects[0][0] = x;
			rects[0][1] = y - (float)s->page.scroll;
			rects[0][2] = x + w;
			rects[0][3] = y + h - (float)s->page.scroll;
			out = 1;
		}
	}
	return out;
}

static int node_visible_style(soie_node *n)
{
	char *v = soie_computed_value(n, NULL, "visibility");
	int ok = 1;
	if (v && (!strcasecmp(v, "hidden") || !strcasecmp(v, "collapse")))
		ok = 0;
	free(v);
	if (!ok) return 0;
	v = soie_computed_value(n, NULL, "opacity");
	if (v && *v && strtof(v, NULL) <= 0.01f)
		ok = 0;
	free(v);
	return ok;
}

static int is_tab_focusable(soie_node *doc, soie_node *n)
{
	const char *tag, *t, *ti;
	float x, y, w, h;
	soie_node *hit;

	if (!n || soie_node_get_type(n) != SOIE_ELEMENT)
		return 0;
	if (soie_element_get_attr(n, "disabled"))
		return 0;
	tag = soie_element_name(n);
	if (!tag)
		return 0;
	if ((ti = soie_element_get_attr(n, "tabindex")) && atoi(ti) < 0)
		return 0;

	int ok = 0;
	if (is_editable_host(n))
		ok = 1;
	else if (!strcmp(tag, "a") && soie_element_get_attr(n, "href"))
		ok = 1;
	else if (!strcmp(tag, "button") || !strcmp(tag, "textarea") || !strcmp(tag, "select") ||
	         !strcmp(tag, "video") || !strcmp(tag, "audio"))
		ok = 1;
	else if (!strcmp(tag, "input")) {
		t = soie_element_get_attr(n, "type");
		ok = (!t || strcasecmp(t, "hidden") != 0);
	} else if (ti && *ti) {
		ok = 1;
	}
	if (!ok)
		return 0;
	if (soie_element_rect(n, &x, &y, &w, &h) || w < 1.0f || h < 1.0f)
		return 0;
	if (!node_visible_style(n))
		return 0;
	hit = soie_hit_test(doc, x + w * 0.5f, y + h * 0.5f);
	if (!hit || (hit != n && !has_node(n, hit) && !has_node(hit, n)))
		return 0;
	return 1;
}

int shell_tab_focus(struct shell *s, int dir)
{
	soie_node *list[512];
	int count = 0, cur_idx = -1, next_idx;
	soie_node *n, *target;
	float x, y, w, h;

	if (!s || !s->page.doc)
		return 0;
	for (n = s->page.doc; n && count < 512; ) {
		if (is_tab_focusable(s->page.doc, n)) {
			if (n == s->focus)
				cur_idx = count;
			list[count++] = n;
		}
		if (soie_node_first_child(n)) {
			n = soie_node_first_child(n);
			continue;
		}
		while (n && n != s->page.doc && !soie_node_next_sibling(n))
			n = soie_node_parent(n);
		n = (n && n != s->page.doc) ? soie_node_next_sibling(n) : NULL;
	}
	if (count == 0)
		return 0;
	if (cur_idx < 0)
		next_idx = (dir < 0) ? (count - 1) : 0;
	else
		next_idx = (cur_idx + (dir < 0 ? -1 : 1) + count) % count;

	target = list[next_idx];
	set_page_focus(s, target, is_text_control(target) ? (int)strlen(field_value(target)) : 0);
	if (!soie_element_rect(target, &x, &y, &w, &h)) {
		if (y < (float)s->page.scroll + 16.0f) {
			s->page.scroll = (int)(y - 24.0f);
			clamp_scroll(s);
		} else if (y + h > (float)(s->page.scroll + s->view_h) - 16.0f) {
			s->page.scroll = (int)(y + h - (float)s->view_h + 24.0f);
			clamp_scroll(s);
		}
	}
	return 1;
}

int shell_focus_rect(struct shell *s, float out_rect[4])
{
	float x, y, w, h;

	if (!s || !s->page.doc || !s->focus || !out_rect)
		return 0;
	if (!has_node(s->page.doc, s->focus) || !node_visible_style(s->focus))
		return 0;
	if (soie_element_rect(s->focus, &x, &y, &w, &h) || w < 1.0f || h < 1.0f)
		return 0;
	out_rect[0] = x;
	out_rect[1] = y - (float)s->page.scroll;
	out_rect[2] = x + w;
	out_rect[3] = y + h - (float)s->page.scroll;
	if (out_rect[2] <= 0 || out_rect[3] <= 0 ||
	    out_rect[0] >= (float)s->view_w || out_rect[1] >= (float)s->view_h)
		return 0;
	return 1;
}

int shell_has_focus(struct shell *s)
{
	return s && s->focus != NULL;
}


int shell_save_page(struct shell *s, const char *path)
{
	char *html;
	size_t hl = 0;
	FILE *f;
	int ok = 0;

	if (!s || !s->page.doc || !path || !*path)
		return -1;
	html = soie_node_serialize(s->page.doc, 1, &hl);
	f = fopen(path, "wb");
	if (!f) {
		free(html);
		return -1;
	}
	if (hl > 0 && html)
		ok = (fwrite(html, 1, hl, f) == hl) ? 0 : -1;
	if (fclose(f) != 0)
		ok = -1;
	free(html);
	return ok;
}

void shell_download_url(struct shell *s, const char *url)
{
	const char *dir;
	struct download *d = NULL;
	struct sdl *x;
	struct res *r;

	if (!s || !url || !*url)
		return;
	if (!scheme_allowed(s->page.url, url))
		return;
	r = res_find(s, url);
	if (r && r->state == R_DONE && r->data) {
		x = dl_new(s, NULL, url, r->headers, "", (long long)r->len);
		dl_end(x, *x->dest ? dl_write(x->dest, r->data, r->len) : "cancelled");
		return;
	}
	dir = debug_dir();
	if (dir && (d = calloc(1, sizeof(*d)))) {
		d->fd = -1;
		snprintf(d->path, sizeof(d->path), "%s/dl-XXXXXX", dir);
	}
	x = dl_new(s, d, url, NULL, "", -1);
	if (!*x->dest) {
		dl_end(x, "cancelled");
		free(d);
		return;
	}
	fetch_add(url, NULL, s->page.url, K_DOC, 0, 1, s->private, d);
}

int shell_drop_file(struct shell *s, int x, int y, const char *path)
{
	soie_node *n, *inp = NULL;

	if (!s || !s->page.doc || !path || !*path)
		return 0;
	n = soie_hit_test(s->page.doc, (float)x, (float)(y + s->page.scroll));
	if (!n)
		n = s->focus;
	if (!n)
		n = find_tag(s->page.doc, "body");
	if (!n)
		n = s->page.doc;

	if (soie_node_get_type(n) == SOIE_ELEMENT && !strcmp(soie_element_name(n), "input")) {
		const char *t = soie_element_get_attr(n, "type");
		if (t && !strcasecmp(t, "file") && !soie_element_get_attr(n, "disabled"))
			inp = n;
	}
	if (inp) {
		upload_set(s, inp, path);
		relayout(s);
		changed(s, inp);
		after_scripts(s);
		return 1;
	}

	free(s->drop_path);
	s->drop_path = strdup(path);
	fire(s, n, "dragenter", (float)x, (float)y, NULL, 0);
	fire(s, n, "dragover", (float)x, (float)y, NULL, 0);
	fire(s, n, "drop", (float)x, (float)y, NULL, 0);
	free(s->drop_path);
	s->drop_path = NULL;
	after_scripts(s);
	return 1;
}
