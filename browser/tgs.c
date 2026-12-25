/*
 * tgs.c — TGS (Text Graphic Soie): Pure Terminal Web Browser on Soie 0.2.1 + liboctant.
 * Zero GTK, X11, or Wayland dependencies.
 *
 * Features:
 *   - Multi-tab browsing (minimal [1/N] clickable pill + Tab Switcher overlay)
 *   - Private tabs (shell_private), Downloads manager (Ctrl+D), Settings (F12)
 *   - Persistent Bookmarks (Ctrl+K / Alt+Shift+B) & History (Alt+H / Ctrl+G h)
 *   - Full mouse support: hover URL & pointer cursor, drag/double/triple-click
 *     text selection, middle-click open in new tab, right-click context menu
 *   - Full clipboard: Ctrl+C/X/V/A, OSC 52 system copy, Bracketed Paste
 *   - Tab / Shift+Tab focus cycling across page links and form controls
 *   - Mode-aware selection highlight for both NATIVE and OCT-TTF modes
 *   - Dirty-rect video fast path + differential ANSI rendering (Cell-Diff)
 *   - Universal TTY-safe shortcuts (Ctrl+G leader + F1 Help/Command Palette)
 *     and internationalized (EN/FA/AR/RU) keyboard shortcut normalization
 *
 * SPDX-License-Identifier: CC-BY-4.0
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <soie/soie.h>
#include "shell.h"
#include "net.h"
#include <soie/ext.h>
#include "term_render.h"
#include "file_browser.h"
#include "octant_edit.h"

#define MAX_TABS        16
#define MAX_DOWNLOADS   32
#define MAX_CTX_ITEMS   16
#define MAX_CLOSED_TABS 16
#define MAX_URL_SUGS    6

typedef enum {
	FOCUS_PAGE = 0,
	FOCUS_URL  = 1,
	FOCUS_FIND = 2
} TermFocus;

typedef enum {
	OVERLAY_NONE      = 0,
	OVERLAY_TABS      = 1,
	OVERLAY_DOWNLOADS = 2,
	OVERLAY_CONTEXT   = 3,
	OVERLAY_HELP      = 4
} TermOverlay;

typedef enum {
	CMD_NONE = 0,
	CMD_HELP,
	CMD_URL_BAR,
	CMD_NEW_TAB,
	CMD_CLOSE_TAB,
	CMD_REOPEN_TAB,
	CMD_PRIVATE_TAB,
	CMD_TAB_SWITCHER,
	CMD_NEXT_TAB,
	CMD_PREV_TAB,
	CMD_BACK,
	CMD_FORWARD,
	CMD_RELOAD,
	CMD_FIND,
	CMD_DOWNLOADS,
	CMD_HISTORY,
	CMD_BOOKMARKS,
	CMD_TOGGLE_BOOKMARK,
	CMD_SETTINGS,
	CMD_OPEN_FILE,
	CMD_SAVE_PAGE,
	CMD_CONTEXT_MENU,
	CMD_DROP_FILE,
	CMD_CYCLE_IME,
	CMD_TOGGLE_TEXT_MODE,
	CMD_CYCLE_IMG_SPEC,
	CMD_CYCLE_GLYPH,
	CMD_CYCLE_UA,
	CMD_TOGGLE_DARK,
	CMD_TOGGLE_PINCH,
	CMD_TOGGLE_SHAPING,
	CMD_QUIT
} TgsCmdId;

typedef struct {
	TgsCmdId      id;
	unsigned char leader;   /* key after Ctrl+G (works in any TTY/SSH/FA/AR/RU) */
	const char   *keys;     /* standard terminal/browser shortcut */
	const char   *tty_key;  /* guaranteed TTY-safe fallback */
	const char   *desc;
} TgsCmdEntry;

/* Single Source of Truth for shortcuts, F1 Help/Command Palette, tgs:help & --help */
static const TgsCmdEntry TGS_COMMANDS[] = {
	{ CMD_HELP,             '?', "F1 / ?",            "Ctrl+G ?", "Help & Command Palette" },
	{ CMD_URL_BAR,          'l', "Ctrl+L / F6",       "Ctrl+G l", "Focus Address Bar" },
	{ CMD_NEW_TAB,          't', "Ctrl+T",            "Ctrl+G t", "New Tab (about:tgs)" },
	{ CMD_CLOSE_TAB,        'w', "Ctrl+W",            "Ctrl+G w", "Close Current Tab" },
	{ CMD_REOPEN_TAB,       'u', "Ctrl+Shift+T/Alt+U","Ctrl+G u", "Reopen Last Closed Tab" },
	{ CMD_PRIVATE_TAB,      'p', "Alt+Shift+N",       "Ctrl+G p", "New Private Tab" },
	{ CMD_TAB_SWITCHER,     'e', "Ctrl+E / F4",       "Ctrl+G e", "Tab Switcher Overlay" },
	{ CMD_NEXT_TAB,         ']', "Ctrl+Tab / Alt+Tab","Ctrl+G ]", "Next Tab" },
	{ CMD_PREV_TAB,         '[', "Ctrl+Shift+Tab",    "Ctrl+G [", "Previous Tab" },
	{ CMD_BACK,             'b', "Alt+Left / Ctrl+B", "Ctrl+G b", "Navigate Back" },
	{ CMD_FORWARD,          'n', "Alt+Right / Ctrl+N","Ctrl+G n", "Navigate Forward" },
	{ CMD_RELOAD,           'r', "Ctrl+R / F5",       "Ctrl+G r", "Reload Page" },
	{ CMD_FIND,             'f', "Ctrl+F / /",        "Ctrl+G f", "Find in Page (F3: Prev)" },
	{ CMD_DOWNLOADS,        'd', "Ctrl+D",            "Ctrl+G d", "Downloads Manager" },
	{ CMD_HISTORY,          'h', "Alt+H / Ctrl+H*",   "Ctrl+G h", "Browsing History (tgs:history)" },
	{ CMD_BOOKMARKS,        'k', "Ctrl+K",            "Ctrl+G k", "Bookmarks (tgs:bookmarks)" },
	{ CMD_TOGGLE_BOOKMARK,  'm', "Alt+Shift+B",       "Ctrl+G m", "Toggle Bookmark for Page" },
	{ CMD_SETTINGS,         's', "F12",               "Ctrl+G s", "Settings (about:settings)" },
	{ CMD_OPEN_FILE,        'o', "Ctrl+O",            "Ctrl+G o", "Open Local File" },
	{ CMD_SAVE_PAGE,        'a', "Ctrl+S",            "Ctrl+G a", "Save Page As" },
	{ CMD_CONTEXT_MENU,     'x', "F7 / Alt+Shift+M",  "Ctrl+G x", "Context Menu" },
	{ CMD_DROP_FILE,        'v', "Alt+Shift+F",       "Ctrl+G v", "Drop / Upload File Here" },
	{ CMD_CYCLE_IME,        'i', "F2 / Ctrl+Space",   "Ctrl+G i", "Cycle Built-in IME (EN/FA/AR/RU)" },
	{ CMD_TOGGLE_TEXT_MODE, 'T', "F9 / Alt+Shift+T",  "Ctrl+G T", "Toggle Text Mode (NATIVE/OCT-RAST)" },
	{ CMD_CYCLE_IMG_SPEC,   'R', "F8 / Alt+Shift+R",  "Ctrl+G R", "Cycle Image Render Spec" },
	{ CMD_CYCLE_GLYPH,      'G', "Alt+Shift+G",       "Ctrl+G G", "Cycle Glyph Mode (OCT/BRL/SEX/QUA/HLF)" },
	{ CMD_CYCLE_UA,         'U', "Alt+Shift+U",       "Ctrl+G U", "Cycle User-Agent Mode" },
	{ CMD_TOGGLE_DARK,      'D', "Alt+Shift+D",       "Ctrl+G D", "Toggle Dark / Light Theme" },
	{ CMD_TOGGLE_PINCH,     'P', "Alt+Shift+P",       "Ctrl+G P", "Toggle Pinch / Lock-Width Mode" },
	{ CMD_TOGGLE_SHAPING,   'S', "F10 / Alt+Shift+S", "Ctrl+G S", "Toggle Dumb-TTY Arabic/FA Shaping" },
	{ CMD_QUIT,             'q', "Ctrl+Q / q",        "Ctrl+G q", "Quit TGS Browser" },
};
#define TGS_CMD_COUNT ((int)(sizeof(TGS_COMMANDS) / sizeof(TGS_COMMANDS[0])))

typedef enum {
	CTX_OPEN_LINK_TAB = 1,
	CTX_COPY_LINK,
	CTX_OPEN_IMG_TAB,
	CTX_COPY_IMG,
	CTX_COPY_SEL,
	CTX_PASTE,
	CTX_CUT,
	CTX_BACK,
	CTX_FORWARD,
	CTX_RELOAD,
	CTX_DROP_FILE,
	CTX_SAVE_LINK,
	CTX_SAVE_IMG,
	CTX_SAVE_PAGE,
	CTX_OPEN_LOCAL,
	CTX_BOOKMARK,
	CTX_DUMP_PAGE
} CtxAction;

typedef struct {
	const char *label;
	CtxAction   action;
} CtxItem;

typedef struct TSoieApp TSoieApp;

typedef struct {
	TSoieApp *app;
	int       tab_id;
} TabCbCtx;

typedef struct {
	shell    *sh;
	int       id;
	TabCbCtx *cb;
	char      title[256];
	char      url[4096];
	bool      is_private;
	bool      bookmarked;
	int       find_total;
	int       find_cur;
} TSoieTab;

typedef struct {
	char url[1024];
	char title[192];
	bool is_bookmark;
} TgsUrlSug;

typedef struct {
	unsigned  id;
	char      url[1024];
	char      dest[1024];
	long long got;
	long long total;
	bool      done;
	bool      cancelled;
	char      error[128];
} TSoieDownload;

static const char *IMG_PRESETS[] = {
	"rgb2-fast-24c",
	"rgb2-fast-256c",
	"fs-err-16c",
	"bayer-lin-16c",
	"clahe-stroke-1bit",
	"luma-1bit",
	"lab-km-24c",
	"rgb2-exact-24c"
};
#define IMG_PRESET_COUNT (sizeof(IMG_PRESETS) / sizeof(IMG_PRESETS[0]))

struct TSoieApp {
	TSoieTab      tabs[MAX_TABS];
	int           ntabs;
	int           active_tab;
	int           next_tab_id;
	int           sh_fd;
	int           scripts_enabled;
	char          closed_urls[MAX_CLOSED_TABS][4096];
	int           nclosed;

	/* URL bar autocomplete suggestions (bookmarks + history) */
	TgsUrlSug     url_sugs[MAX_URL_SUGS];
	int           url_nsug;
	int           url_sug_sel;
	int           url_bar_x;
	int           url_bar_w;
	int           star_x;
	int           star_w;

	TermRenderer  tr;
	OctCellGrid   grid;
	OctCellGrid   prev_grid;
	OctColorMode  color_mode;
	OctEditWidget url_bar;
	OctEditWidget find_bar;
	TermFocus     focus;
	TermOverlay   overlay;
	int           overlay_sel;
	int           help_scroll;
	bool          leader_active;

	/* Context menu state */
	CtxItem       ctx_items[MAX_CTX_ITEMS];
	int           ctx_count;
	int           ctx_col;
	int           ctx_row;
	int           ctx_px;
	int           ctx_py;
	char          ctx_link[2048];
	char          ctx_img[2048];
	char          last_dir[4096];

	/* Downloads state */
	TSoieDownload dls[MAX_DOWNLOADS];
	int           ndls;

	/* Terminal & zoom state */
	size_t        term_cols;
	size_t        term_rows;
	size_t        base_cols;
	float         user_zoom;
	bool          pinch_zoom_mode;
	size_t        img_preset_idx;
	bool          dark_mode;
	bool          running;
	bool          need_paint;
	bool          dirty_rect_only;
	int           dirty_rect[4];
	bool          need_present;
	bool          need_clear_tty;
	bool          pending_close_tab;
	int           pending_close_tab_id;
	bool          pending_back_tab;
	bool          pending_open_settings;
	char          ua_mode[32];

	/* Top bar tab pill coordinates for mouse click */
	int           tab_pill_x;
	int           tab_pill_w;

	/* Mouse pointer, hover & drag-selection state */
	bool          mouse_dragging;
	bool          tab_focus_ring;
	bool          mouse_visible;
	int           mouse_col;
	int           mouse_row;
	int           hover_cursor; /* SHELL_ARROW / SHELL_HAND / SHELL_TEXT */
	long long     last_click_ms;
	int           last_click_col;
	int           last_click_row;
	int           click_streak;

	/* App-wide clipboard + Bracketed Paste accumulator */
	char         *clipboard;
	size_t        clip_len;
	bool          in_paste;
	OctByteBuf    paste_buf;

	char          hover_url[512];
	char          status_msg[256];
};

static TSoieApp *g_app = NULL;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static TSoieTab *app_cur_tab(TSoieApp *app) {
	if (!app || app->ntabs <= 0) return NULL;
	if (app->active_tab < 0) app->active_tab = 0;
	if (app->active_tab >= app->ntabs) app->active_tab = app->ntabs - 1;
	return &app->tabs[app->active_tab];
}

static shell *app_cur_sh(TSoieApp *app) {
	TSoieTab *t = app_cur_tab(app);
	return t ? t->sh : NULL;
}

static void app_status(TSoieApp *app, const char *msg) {
	if (!msg) msg = "";
	snprintf(app->status_msg, sizeof(app->status_msg), "%.255s", msg);
	app->need_present = true;
}

static size_t app_page_rows(const TSoieApp *app) {
	return (app->term_rows > 2) ? (app->term_rows - 2) : 1;
}

static float app_effective_zoom(const TSoieApp *app) {
	float z = app->user_zoom;
	if (app->pinch_zoom_mode && app->base_cols > 0 && app->term_cols > 0) {
		float pinch = (float)app->term_cols / (float)app->base_cols;
		if (pinch < 0.25f) pinch = 0.25f;
		if (pinch > 5.0f)  pinch = 5.0f;
		z *= pinch;
	} /* No auto-shrink zoom on narrow terminals */
	if (z < 0.2f) z = 0.2f;
	if (z > 6.0f) z = 6.0f;
	return z;
}

static int app_effective_css_w(const TSoieApp *app) {
	float ez = app_effective_zoom(app);
	if (ez < 0.1f) ez = 1.0f;
	int pw = (int)app->term_cols * app->tr.cell_px_w;
	int cw = (int)((float)pw / ez + 0.5f);
	return cw > 0 ? cw : 320;
}

static void app_sync_ua_viewport(const TSoieApp *app) {
	char buf[32];
	snprintf(buf, sizeof(buf), "%d", app_effective_css_w(app));
	setenv("SOIE_VIEW_CSS_W", buf, 1);
}


/* ---------------------------------------------------------------------------
 * Clipboard (Internal + System OSC 52)
 * --------------------------------------------------------------------------- */

static void app_clip_set(TSoieApp *app, const char *utf8, size_t len) {
	if (!app || !utf8 || len == 0)
		return;
	char *cp = (char *)malloc(len + 1);
	if (!cp) return;
	memcpy(cp, utf8, len);
	cp[len] = '\0';
	free(app->clipboard);
	app->clipboard = cp;
	app->clip_len = len;
	oct_ed_osc52_copy(utf8, len);
}

static void tgs_clip_write_cb(void *data, const char *utf8, size_t len) {
	TSoieApp *app = (TSoieApp *)data;
	if (!app || !utf8) return;
	if (len == 0) {
		free(app->clipboard);
		app->clipboard = NULL;
		app->clip_len = 0;
		return;
	}
	app_clip_set(app, utf8, len);
	app_status(app, "Copied to clipboard (OSC 52)");
}

static char *tgs_clip_read_cb(void *data, size_t *len) {
	TSoieApp *app = (TSoieApp *)data;
	if (len) *len = 0;
	if (!app || !app->clipboard || app->clip_len == 0)
		return NULL;
	char *cp = (char *)malloc(app->clip_len + 1);
	if (!cp) return NULL;
	memcpy(cp, app->clipboard, app->clip_len);
	cp[app->clip_len] = '\0';
	if (len) *len = app->clip_len;
	return cp;
}

/* ---------------------------------------------------------------------------
 * Local Relative File Resolution (HTML, Media, Images)
 * --------------------------------------------------------------------------- */

static void resolve_local_or_url(const char *input, char *out, size_t out_sz) {
	if (!input || !out || out_sz == 0) return;
	while (*input == ' ' || *input == '\t') input++;
	if (strstr(input, "://") ||
	    !strncasecmp(input, "about:", 6) ||
	    !strncasecmp(input, "tgs:", 4) ||
	    !strncasecmp(input, "data:", 5)) {
		snprintf(out, out_sz, "%s", input);
		return;
	}
	struct stat st;
	if (stat(input, &st) == 0 && S_ISREG(st.st_mode)) {
		char abs_p[PATH_MAX];
		if (realpath(input, abs_p)) {
			snprintf(out, out_sz, "file://%.*s", (int)(out_sz > 8 ? out_sz - 8 : 0), abs_p);
			return;
		}
	}
	snprintf(out, out_sz, "%s", input);
}

/* ---------------------------------------------------------------------------
 * Persistent Bookmarks & History (~/.config/soie/bookmarks.tsv & history.tsv) + `tsoie:` Scheme
 * --------------------------------------------------------------------------- */

static int config_file_path(const char *name, char *out, size_t sz) {
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	char dir[1024];
	if (xdg && *xdg) {
		snprintf(dir, sizeof(dir), "%s/soie", xdg);
	} else if (home && *home) {
		snprintf(dir, sizeof(dir), "%s/.config", home);
		mkdir(dir, 0700);
		snprintf(dir, sizeof(dir), "%s/.config/soie", home);
	} else {
		return -1;
	}
	mkdir(dir, 0700);
	snprintf(out, sz, "%s/%s", dir, name);
	return 0;
}

static void html_escape_append(OctByteBuf *b, const char *s) {
	if (!s) return;
	for (; *s; s++) {
		if (*s == '&')      oct_buf_append(b, "&amp;", 5);
		else if (*s == '<') oct_buf_append(b, "&lt;", 4);
		else if (*s == '>') oct_buf_append(b, "&gt;", 4);
		else if (*s == '"') oct_buf_append(b, "&quot;", 6);
		else                oct_buf_push_u8(b, (uint8_t)*s);
	}
}

static void sanitize_tsv(const char *in, char *out, size_t sz) {
	size_t j = 0;
	for (; in && *in && j + 1 < sz; in++) {
		char c = *in;
		out[j++] = (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
	}
	out[j] = '\0';
}

static void history_record(const char *url, const char *title) {
	if (!url || !*url) return;
	if (strncasecmp(url, "http://", 7) != 0 &&
	    strncasecmp(url, "https://", 8) != 0 &&
	    strncasecmp(url, "file://", 7) != 0)
		return;
	char path[1200];
	if (config_file_path("history.tsv", path, sizeof(path)) != 0) return;

	char su[1024], st[256];
	sanitize_tsv(url, su, sizeof(su));
	sanitize_tsv(title && *title ? title : url, st, sizeof(st));

	FILE *fp = fopen(path, "a");
	if (!fp) return;
	fprintf(fp, "%lld\t%s\t%s\n", (long long)time(NULL), su, st);
	fclose(fp);
}

static bool bookmark_contains(const char *url) {
	if (!url || !*url) return false;
	char path[1200];
	if (config_file_path("bookmarks.tsv", path, sizeof(path)) != 0) return false;
	char su[1024];
	sanitize_tsv(url, su, sizeof(su));
	size_t sulen = strlen(su);
	FILE *fp = fopen(path, "r");
	if (!fp) return false;
	bool found = false;
	char line[2048];
	while (fgets(line, sizeof(line), fp)) {
		char *tab = strchr(line, '\t');
		size_t ulen = tab ? (size_t)(tab - line) : strcspn(line, "\r\n");
		if (ulen == sulen && strncmp(line, su, ulen) == 0) {
			found = true;
			break;
		}
	}
	fclose(fp);
	return found;
}

static bool bookmark_toggle(const char *url, const char *title) {
	if (!url || !*url) return false;
	char path[1200];
	if (config_file_path("bookmarks.tsv", path, sizeof(path)) != 0) return false;

	char su[1024], st[256];
	sanitize_tsv(url, su, sizeof(su));
	sanitize_tsv(title && *title ? title : url, st, sizeof(st));

	OctByteBuf kept;
	oct_buf_init(&kept);
	bool removed = false;

	FILE *fp = fopen(path, "r");
	if (fp) {
		char line[2048];
		while (fgets(line, sizeof(line), fp)) {
			char *tab = strchr(line, '\t');
			size_t ulen = tab ? (size_t)(tab - line) : strcspn(line, "\r\n");
			if (ulen == strlen(su) && strncmp(line, su, ulen) == 0) {
				removed = true;
				continue;
			}
			oct_buf_append(&kept, line, strlen(line));
		}
		fclose(fp);
	}

	if (!removed) {
		oct_buf_printf(&kept, "%s\t%s\n", su, st);
	}

	fp = fopen(path, "w");
	if (fp) {
		if (kept.len > 0) fwrite(kept.data, 1, kept.len, fp);
		fclose(fp);
	}
	oct_buf_free(&kept);
	return !removed;
}

static void bookmark_delete_index(int del_idx) {
	char path[1200];
	if (del_idx < 0 || config_file_path("bookmarks.tsv", path, sizeof(path)) != 0) return;
	OctByteBuf kept;
	oct_buf_init(&kept);
	FILE *fp = fopen(path, "r");
	if (fp) {
		char line[2048];
		int idx = 0;
		while (fgets(line, sizeof(line), fp)) {
			if (idx != del_idx)
				oct_buf_append(&kept, line, strlen(line));
			idx++;
		}
		fclose(fp);
	}
	fp = fopen(path, "w");
	if (fp) {
		if (kept.len > 0) fwrite(kept.data, 1, kept.len, fp);
		fclose(fp);
	}
	oct_buf_free(&kept);
}

static int tgs_scheme_handler(void *data, const char *url, char **body,
                                size_t *len, char *type, size_t type_sz) {
	TSoieApp *app = (TSoieApp *)data;
	if (!url || strncasecmp(url, "tgs:", 4) != 0) return -1;
	const char *page = url + 4;
	if (!strncasecmp(page, "close", 5)) {
		if (app) app->pending_close_tab = true;
		*body = strdup("<!DOCTYPE html><body></body>");
		*len = strlen(*body);
		snprintf(type, type_sz, "text/html");
		return 0;
	}
	if (!strncasecmp(page, "back", 4)) {
		if (app) app->pending_back_tab = true;
		*body = strdup("<!DOCTYPE html><body></body>");
		*len = strlen(*body);
		snprintf(type, type_sz, "text/html");
		return 0;
	}
	if (!strncasecmp(page, "settings", 8)) {
		if (app) app->pending_open_settings = true;
		*body = strdup("<!DOCTYPE html><body></body>");
		*len = strlen(*body);
		snprintf(type, type_sz, "text/html");
		return 0;
	}
	OctByteBuf b;
	oct_buf_init(&b);

	oct_buf_append(&b,
		"<!DOCTYPE html><html><head><meta charset='utf-8'>"
		"<style>body{font-family:sans-serif;margin:10px;background:#161920;color:#e6ebf2}"
		"h2{margin:0 0 8px 0;color:#ffe082;border-bottom:1px solid #384252;padding-bottom:4px}"
		"a{color:#7cc4ff;text-decoration:none}a:hover{text-decoration:underline}"
		".row{padding:3px 0;border-bottom:1px solid #242b36}"
		".url{color:#8c98a8;font-size:12px}.del{color:#ff7b7b;margin-left:8px}"
		".nav{margin-bottom:10px}.nav a{margin-right:10px;color:#ffd180}</style></head><body>"
		"<div class='nav'><a href='tgs:bookmarks'>Bookmarks</a>"
		"<a href='tgs:history'>History</a><a href='tgs:settings'>Settings</a>"
		"<a href='tgs:help'>Help</a><a href='about:tgs'>Home</a></div>",
		strlen("<!DOCTYPE html><html><head><meta charset='utf-8'>"
		"<style>body{font-family:sans-serif;margin:10px;background:#161920;color:#e6ebf2}"
		"h2{margin:0 0 8px 0;color:#ffe082;border-bottom:1px solid #384252;padding-bottom:4px}"
		"a{color:#7cc4ff;text-decoration:none}a:hover{text-decoration:underline}"
		".row{padding:3px 0;border-bottom:1px solid #242b36}"
		".url{color:#8c98a8;font-size:12px}.del{color:#ff7b7b;margin-left:8px}"
		".nav{margin-bottom:10px}.nav a{margin-right:10px;color:#ffd180}</style></head><body>"
		"<div class='nav'><a href='tgs:bookmarks'>Bookmarks</a>"
		"<a href='tgs:history'>History</a><a href='tgs:settings'>Settings</a>"
		"<a href='tgs:help'>Help</a><a href='about:tgs'>Home</a></div>"));

	if (!strncasecmp(page, "bookmarks", 9)) {
		const char *q = strstr(page, "del=");
		if (q) bookmark_delete_index(atoi(q + 4));
		oct_buf_append(&b, "<h2>Bookmarks (Alt+Shift+B or Ctrl+G m to bookmark)</h2>", 56);
		char path[1200];
		int count = 0;
		if (config_file_path("bookmarks.tsv", path, sizeof(path)) == 0) {
			FILE *fp = fopen(path, "r");
			if (fp) {
				char line[2048];
				while (fgets(line, sizeof(line), fp)) {
					line[strcspn(line, "\r\n")] = '\0';
					if (!line[0]) continue;
					char *tab = strchr(line, '\t');
					const char *u = line;
					const char *t = tab ? (tab + 1) : line;
					if (tab) *tab = '\0';
					oct_buf_append(&b, "<div class='row'><a href=\"", 26);
					html_escape_append(&b, u);
					oct_buf_append(&b, "\">", 2);
					html_escape_append(&b, *t ? t : u);
					oct_buf_printf(&b, "</a> <a class='del' href='tgs:bookmarks?del=%d'>[x]</a>"
					                   "<div class='url'>", count);
					html_escape_append(&b, u);
					oct_buf_append(&b, "</div></div>", 12);
					count++;
				}
				fclose(fp);
			}
		}
		if (count == 0)
			oct_buf_append(&b, "<p>No bookmarks yet. Press Alt+Shift+B (or Ctrl+G then m) on any page to bookmark it.</p>", 89);
	} else if (!strncasecmp(page, "help", 4)) {
		oct_buf_append(&b,
			"<h2>TGS Shortcuts &amp; Universal TTY Leader (Ctrl+G)</h2>"
			"<p class='url'>All shortcuts work in Linux TTY, SSH, tmux, Termux, and under EN/FA/AR/RU keyboard layouts. "
			"Press <b>F1</b> anytime for the interactive Command Palette, or <b>Ctrl+G</b> followed by a key.</p>"
			"<table style='width:100%;border-collapse:collapse;font-size:13px'>"
			"<tr style='text-align:left;border-bottom:1px solid #384252;color:#ffd180'>"
			"<th style='padding:4px'>Action</th><th style='padding:4px'>Standard Key</th>"
			"<th style='padding:4px'>Universal TTY Key</th></tr>",
			strlen("<h2>TGS Shortcuts &amp; Universal TTY Leader (Ctrl+G)</h2>"
			"<p class='url'>All shortcuts work in Linux TTY, SSH, tmux, Termux, and under EN/FA/AR/RU keyboard layouts. "
			"Press <b>F1</b> anytime for the interactive Command Palette, or <b>Ctrl+G</b> followed by a key.</p>"
			"<table style='width:100%;border-collapse:collapse;font-size:13px'>"
			"<tr style='text-align:left;border-bottom:1px solid #384252;color:#ffd180'>"
			"<th style='padding:4px'>Action</th><th style='padding:4px'>Standard Key</th>"
			"<th style='padding:4px'>Universal TTY Key</th></tr>"));
		for (int i = 0; i < TGS_CMD_COUNT; i++) {
			oct_buf_append(&b, "<tr class='row'><td style='padding:3px 4px'>", 42);
			html_escape_append(&b, TGS_COMMANDS[i].desc);
			oct_buf_append(&b, "</td><td style='padding:3px 4px;color:#ffe082'>", 46);
			html_escape_append(&b, TGS_COMMANDS[i].keys);
			oct_buf_append(&b, "</td><td style='padding:3px 4px;color:#7cc4ff'>", 46);
			html_escape_append(&b, TGS_COMMANDS[i].tty_key);
			oct_buf_append(&b, "</td></tr>", 10);
		}
		oct_buf_append(&b,
			"</table><p class='url'>* In legacy TTYs where Ctrl+H sends Backspace, use Alt+H or Ctrl+G h for History. "
			"Ctrl+G 1..9 switches tabs directly; + / - / 0 zooms; [ / ] scales font; j/k/Space/PgUp/PgDn scrolls.</p>",
			strlen("</table><p class='url'>* In legacy TTYs where Ctrl+H sends Backspace, use Alt+H or Ctrl+G h for History. "
			"Ctrl+G 1..9 switches tabs directly; + / - / 0 zooms; [ / ] scales font; j/k/Space/PgUp/PgDn scrolls.</p>"));
	} else if (!strncasecmp(page, "history", 7)) {
		char path[1200];
		bool have_path = (config_file_path("history.tsv", path, sizeof(path)) == 0);
		if (strstr(page, "clear=1") && have_path) {
			FILE *fp = fopen(path, "w");
			if (fp) fclose(fp);
		}
		oct_buf_append(&b, "<h2>Browsing History <a class='del' href='tgs:history?clear=1'>[Clear]</a></h2>", 81);
		char *lines[200];
		int nlines = 0;
		if (have_path) {
			FILE *fp = fopen(path, "r");
			if (fp) {
				char line[2048];
				while (fgets(line, sizeof(line), fp)) {
					line[strcspn(line, "\r\n")] = '\0';
					if (!line[0]) continue;
					if (nlines == 200) {
						free(lines[0]);
						memmove(lines, lines + 1, 199 * sizeof(lines[0]));
						nlines--;
					}
					lines[nlines++] = strdup(line);
				}
				fclose(fp);
			}
		}
		for (int i = nlines - 1; i >= 0; i--) {
			char *t1 = strchr(lines[i], '\t');
			char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
			const char *u = t1 ? (t1 + 1) : lines[i];
			const char *t = t2 ? (t2 + 1) : u;
			if (t2) *t2 = '\0';
			oct_buf_append(&b, "<div class='row'><a href=\"", 26);
			html_escape_append(&b, u);
			oct_buf_append(&b, "\">", 2);
			html_escape_append(&b, *t ? t : u);
			oct_buf_append(&b, "</a><div class='url'>", 21);
			html_escape_append(&b, u);
			oct_buf_append(&b, "</div></div>", 12);
			free(lines[i]);
		}
		if (nlines == 0)
			oct_buf_append(&b, "<p>History is empty.</p>", 24);
	} else {
		oct_buf_free(&b);
		return -1;
	}

	oct_buf_append(&b, "</body></html>", 14);
	*body = (char *)b.data;
	*len = b.len;
	snprintf(type, type_sz, "text/html");
	return 0;
}

/* ---------------------------------------------------------------------------
 * Downloads Callbacks (shell_downloads + ui.download)
 * --------------------------------------------------------------------------- */

static TSoieDownload *dl_find(TSoieApp *app, unsigned id) {
	for (int i = 0; i < app->ndls; i++) {
		if (app->dls[i].id == id) return &app->dls[i];
	}
	return NULL;
}


static void fb_split_path(const char *full, char *dir, size_t dir_sz, char *name, size_t name_sz) {
	if (!full || !full[0]) {
		if (dir && dir_sz) dir[0] = '\0';
		if (name && name_sz) name[0] = '\0';
		return;
	}
	const char *sl = strrchr(full, '/');
	if (sl) {
		if (dir && dir_sz) {
			if (sl == full) snprintf(dir, dir_sz, "/");
			else snprintf(dir, dir_sz, "%.*s", (int)(sl - full), full);
		}
		if (name && name_sz) snprintf(name, name_sz, "%s", sl + 1);
	} else {
		if (dir && dir_sz) dir[0] = '\0';
		if (name && name_sz) snprintf(name, name_sz, "%s", full);
	}
}

static void suggest_page_filename(const TSoieTab *tab, char *out, size_t out_sz) {
	const char *src = (tab && tab->title[0]) ? tab->title : (tab && tab->url[0] ? tab->url : "page");
	char base[160];
	size_t j = 0;
	for (size_t i = 0; src[i] && j + 1 < sizeof(base) && j < 80; i++) {
		unsigned char c = (unsigned char)src[i];
		if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':' ||
		    c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
			if (j > 0 && base[j - 1] != '_') base[j++] = '_';
		} else if (c == ' ') {
			if (j > 0 && base[j - 1] != '_') base[j++] = '_';
		} else {
			base[j++] = (char)c;
		}
	}
	while (j > 0 && (base[j - 1] == '_' || base[j - 1] == '.')) j--;
	base[j] = '\0';
	if (!base[0]) snprintf(base, sizeof(base), "page");
	size_t bl = strlen(base);
	if (bl >= 5 && strcasecmp(base + bl - 5, ".html") == 0)
		snprintf(out, out_sz, "%s", base);
	else if (bl >= 4 && strcasecmp(base + bl - 4, ".htm") == 0)
		snprintf(out, out_sz, "%s", base);
	else
		snprintf(out, out_sz, "%s.html", base);
}

static int app_run_file_browser(
	TSoieApp *app,
	TgsFbMode mode,
	const char *title,
	const char *initial_dir,
	const char *suggested_name,
	const char *accept_hint,
	char *out_path,
	size_t out_path_sz
) {
	if (!app || !app->grid.cells) return 0;
	TgsFbOptions opts;
	memset(&opts, 0, sizeof(opts));
	opts.mode = mode;
	opts.title = title;
	opts.initial_dir = (initial_dir && initial_dir[0]) ? initial_dir
	                 : (app->last_dir[0] ? app->last_dir : NULL);
	opts.suggested_name = suggested_name;
	opts.accept_hint = accept_hint;
	opts.dark_mode = app->dark_mode;
	opts.color_mode = app->color_mode;

	int ok = tgs_file_browser_run(&app->grid, &app->prev_grid, &opts,
	                              out_path, out_path_sz,
	                              app->last_dir, sizeof(app->last_dir));
	app->need_present = true;
	return ok;
}

static TSoieApp *cb_app(void *data) {
	TabCbCtx *ctx = (TabCbCtx *)data;
	return ctx ? ctx->app : NULL;
}

static TSoieTab *app_find_tab_by_id(TSoieApp *app, int tab_id, bool *is_active) {
	if (is_active) *is_active = false;
	if (!app) return NULL;
	for (int i = 0; i < app->ntabs; i++) {
		if (app->tabs[i].id == tab_id) {
			if (is_active) *is_active = (i == app->active_tab);
			return &app->tabs[i];
		}
	}
	return NULL;
}

static void app_sync_url_bar(TSoieApp *app) {
	if (!app) return;
	TSoieTab *t = app_cur_tab(app);
	const char *u = "";
	if (t) {
		const char *su = t->sh ? shell_url(t->sh) : NULL;
		if (su && su[0])
			snprintf(t->url, sizeof(t->url), "%s", su);
		u = t->url;
		t->bookmarked = bookmark_contains(u);
	}
	oct_ed_doc_set_text(&app->url_bar.doc, u, strlen(u));
	app->url_bar.doc.cur.para = 0;
	app->url_bar.doc.cur.off = 0;
	app->url_bar.doc.has_sel = false;
	app->url_bar.scroll_col = 0;
}

static bool url_sug_has(const TSoieApp *app, const char *url) {
	for (int i = 0; i < app->url_nsug; i++) {
		if (strcmp(app->url_sugs[i].url, url) == 0)
			return true;
	}
	return false;
}

static void app_refresh_url_sugs(TSoieApp *app) {
	if (!app) return;
	app->url_nsug = 0;
	app->url_sug_sel = -1;
	size_t qlen = 0;
	char *raw = oct_ed_doc_get_text(&app->url_bar.doc, &qlen);
	const char *q = raw ? raw : "";
	while (*q == ' ' || *q == '\t') q++;
	/* If the entire URL is still selected (right after Ctrl+L), show top bookmarks/recent */
	if (app->url_bar.doc.has_sel)
		q = "";

	char path[1200];
	/* 1. Bookmarks first (starred) */
	if (config_file_path("bookmarks.tsv", path, sizeof(path)) == 0) {
		FILE *fp = fopen(path, "r");
		if (fp) {
			char line[2048];
			while (app->url_nsug < MAX_URL_SUGS && fgets(line, sizeof(line), fp)) {
				line[strcspn(line, "\r\n")] = '\0';
				if (!line[0]) continue;
				char *tab = strchr(line, '\t');
				const char *u = line;
				const char *t = tab ? (tab + 1) : "";
				if (tab) *tab = '\0';
				if (!u[0] || url_sug_has(app, u)) continue;
				if (!q[0] || oct_str_contains_ci(u, q) || (t[0] && oct_str_contains_ci(t, q))) {
					TgsUrlSug *s = &app->url_sugs[app->url_nsug++];
					snprintf(s->url, sizeof(s->url), "%.1023s", u);
					snprintf(s->title, sizeof(s->title), "%.191s", t[0] ? t : u);
					s->is_bookmark = true;
				}
			}
			fclose(fp);
		}
	}
	/* 2. Recent history (newest first) */
	if (app->url_nsug < MAX_URL_SUGS &&
	    config_file_path("history.tsv", path, sizeof(path)) == 0) {
		FILE *fp = fopen(path, "r");
		if (fp) {
			char *lines[256];
			int nlines = 0;
			char line[2048];
			while (fgets(line, sizeof(line), fp)) {
				line[strcspn(line, "\r\n")] = '\0';
				if (!line[0]) continue;
				if (nlines == 256) {
					free(lines[0]);
					memmove(lines, lines + 1, 255 * sizeof(lines[0]));
					nlines--;
				}
				lines[nlines++] = strdup(line);
			}
			fclose(fp);
			for (int i = nlines - 1; i >= 0 && app->url_nsug < MAX_URL_SUGS; i--) {
				char *t1 = strchr(lines[i], '\t');
				char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
				const char *u = t1 ? (t1 + 1) : lines[i];
				const char *t = t2 ? (t2 + 1) : "";
				if (t2) *t2 = '\0';
				if (u[0] && !url_sug_has(app, u) &&
				    (!q[0] || oct_str_contains_ci(u, q) || (t[0] && oct_str_contains_ci(t, q)))) {
					TgsUrlSug *s = &app->url_sugs[app->url_nsug++];
					snprintf(s->url, sizeof(s->url), "%.1023s", u);
					snprintf(s->title, sizeof(s->title), "%.191s", t[0] ? t : u);
					s->is_bookmark = false;
				}
			}
			for (int i = 0; i < nlines; i++) free(lines[i]);
		}
	}
	free(raw);
}

static void app_toggle_bookmark_cur(TSoieApp *app) {
	TSoieTab *tab = app_cur_tab(app);
	if (!tab) return;
	const char *u = (tab->sh && shell_url(tab->sh) && shell_url(tab->sh)[0])
		? shell_url(tab->sh) : tab->url;
	if (!u || !u[0]) return;
	bool added = bookmark_toggle(u, tab->title);
	tab->bookmarked = added;
	app_status(app, added ? "Bookmarked page (Ctrl+K to view)" : "Removed bookmark");
	app->need_present = true;
}

static int app_tab_new(TSoieApp *app, const char *url, bool is_private, bool switch_to);

static void app_reopen_closed_tab(TSoieApp *app) {
	if (!app || app->nclosed <= 0) {
		app_status(app, "No recently closed tab");
		return;
	}
	char url[4096];
	snprintf(url, sizeof(url), "%s", app->closed_urls[--app->nclosed]);
	if (app_tab_new(app, url, false, true) >= 0) {
		app->focus = FOCUS_PAGE;
		app_status(app, "Reopened closed tab");
	}
}

static int ui_on_pick_file(void *data, const char *accept, int multiple,
                           char *out, size_t size) {
	TSoieApp *app = cb_app(data);
	(void)multiple;
	if (!app || !out || size == 0) return 0;
	int ok = app_run_file_browser(app, TGS_FB_UPLOAD_FILE, "Upload File",
	                              NULL, NULL, accept, out, size);
	if (ok) {
		char msg[256];
		const char *bn = strrchr(out, '/');
		snprintf(msg, sizeof(msg), "Selected file: %.200s", bn ? (bn + 1) : out);
		app_status(app, msg);
		app->need_paint = true;
	} else {
		app_status(app, "File upload cancelled");
	}
	return ok;
}

static void ui_on_download(void *data, unsigned id, const char *url,
                           const char *type, long long total,
                           char *dest, size_t size) {
	TSoieApp *app = cb_app(data);
	if (!app || !dest || size == 0) return;
	char init_dir[4096] = "", sug_name[512] = "";
	fb_split_path(dest, init_dir, sizeof(init_dir), sug_name, sizeof(sug_name));
	char chosen[4096] = "";
	char title[192];
	if (type && type[0])
		snprintf(title, sizeof(title), "Save Download As (%s)", type);
	else
		snprintf(title, sizeof(title), "Save Download As");
	if (!app_run_file_browser(app, TGS_FB_SAVE_AS, title,
	                          init_dir[0] ? init_dir : NULL,
	                          sug_name[0] ? sug_name : "download",
	                          NULL, chosen, sizeof(chosen)) || !chosen[0]) {
		dest[0] = '\0';
		app_status(app, "Download cancelled");
		return;
	}
	snprintf(dest, size, "%s", chosen);
	if (app->ndls >= MAX_DOWNLOADS) {
		memmove(&app->dls[0], &app->dls[1], (MAX_DOWNLOADS - 1) * sizeof(app->dls[0]));
		app->ndls = MAX_DOWNLOADS - 1;
	}
	TSoieDownload *d = &app->dls[app->ndls++];
	memset(d, 0, sizeof(*d));
	d->id = id;
	d->total = total;
	snprintf(d->url, sizeof(d->url), "%s", url ? url : "");
	snprintf(d->dest, sizeof(d->dest), "%s", dest);
	char msg[256];
	snprintf(msg, sizeof(msg), "Downloading -> %.190s (Ctrl+D to view)", dest);
	app_status(app, msg);
}

static void dl_on_progress(void *data, unsigned id, long long got, long long total) {
	TSoieApp *app = (TSoieApp *)data;
	if (!app) return;
	TSoieDownload *d = dl_find(app, id);
	if (!d) return;
	d->got = got;
	if (total > 0) d->total = total;
	if (app->overlay == OVERLAY_DOWNLOADS)
		app->need_present = true;
}

static void dl_on_done(void *data, unsigned id, const char *error) {
	TSoieApp *app = (TSoieApp *)data;
	if (!app) return;
	TSoieDownload *d = dl_find(app, id);
	if (d) {
		d->done = true;
		if (error) snprintf(d->error, sizeof(d->error), "%s", error);
	}
	char msg[192];
	if (error)
		snprintf(msg, sizeof(msg), "Download failed: %s", error);
	else
		snprintf(msg, sizeof(msg), "Download complete: %s", d ? d->dest : "");
	app_status(app, msg);
}

/* ---------------------------------------------------------------------------
 * Tab Management & Shell UI Callbacks
 * --------------------------------------------------------------------------- */

static int app_tab_new(TSoieApp *app, const char *url, bool is_private, bool switch_to);
static void app_open_settings(TSoieApp *app);
static void app_tab_switch(TSoieApp *app, int idx);
static void app_tab_close(TSoieApp *app, int idx);

/* Per-tab callback context (`TabCbCtx`) keeps background tabs from ever
 * clobbering the active tab's URL bar or title. */
static void ui_on_title(void *data, const char *title) {
	TabCbCtx *ctx = (TabCbCtx *)data;
	if (!ctx || !ctx->app) return;
	TSoieApp *app = ctx->app;
	bool is_act = false;
	TSoieTab *t = app_find_tab_by_id(app, ctx->tab_id, &is_act);
	if (t) snprintf(t->title, sizeof(t->title), "%s", title ? title : "");
	if (is_act || app->overlay == OVERLAY_TABS)
		app->need_present = true;
}

static void ui_on_address(void *data, const char *url) {
	TabCbCtx *ctx = (TabCbCtx *)data;
	if (!ctx || !ctx->app) return;
	TSoieApp *app = ctx->app;
	if (!url) url = "";
	bool is_act = false;
	TSoieTab *t = app_find_tab_by_id(app, ctx->tab_id, &is_act);
	if (t) {
		bool changed = (strcmp(t->url, url) != 0);
		snprintf(t->url, sizeof(t->url), "%s", url);
		t->bookmarked = bookmark_contains(url);
		if (changed && !t->is_private)
			history_record(url, t->title);
	}
	if (is_act && app->focus != FOCUS_URL) {
		oct_ed_doc_set_text(&app->url_bar.doc, url, strlen(url));
		app->url_bar.doc.cur.para = 0;
		app->url_bar.doc.cur.off = 0;
		app->url_bar.doc.has_sel = false;
		app->url_bar.scroll_col = 0;
	}
	if (is_act || app->overlay == OVERLAY_TABS)
		app->need_present = true;
}

static void ui_on_open(void *data, const char *url) {
	TabCbCtx *ctx = (TabCbCtx *)data;
	if (!ctx || !ctx->app || !url || !url[0]) return;
	TSoieApp *app = ctx->app;
	if (!strncasecmp(url, "about:settings", 14)) {
		app_open_settings(app);
		return;
	}
	TSoieTab *src = app_find_tab_by_id(app, ctx->tab_id, NULL);
	if (!src) src = app_cur_tab(app);
	bool priv = src ? src->is_private : false;
	if (app_tab_new(app, url, priv, true) < 0 && src && src->sh) {
		shell_load(src->sh, url);
	}
}

static void draw_box_border(OctCellGrid *g, int x, int y, int w, int h,
                            const uint8_t fg[3], const uint8_t bg[3]);

static void app_flush_grid_now(TSoieApp *app) {
	OctByteBuf frame;
	oct_buf_init(&frame);
	if (oct_grid_render_ansi_diff(&app->grid, &app->prev_grid, app->color_mode,
	                              true, &frame) == 0 && frame.len > 0) {
		size_t sent = 0;
		while (sent < frame.len) {
			ssize_t n = write(STDOUT_FILENO, frame.data + sent, frame.len - sent);
			if (n <= 0) {
				if (n < 0 && errno == EINTR) continue;
				break;
			}
			sent += (size_t)n;
		}
	}
	oct_buf_free(&frame);
}

static void ui_on_alert(void *data, const char *text) {
	TSoieApp *app = cb_app(data);
	if (!app) return;
	const char *msg = (text && text[0]) ? text : "";
	if (!app->grid.cells || app->term_cols < 12 || app->term_rows < 6) {
		app_status(app, msg);
		return;
	}
	static const uint8_t M_BG[3]  = {24, 29, 38};
	static const uint8_t M_FG[3]  = {234, 240, 248};
	static const uint8_t M_HDR[3] = {38, 76, 122};
	static const uint8_t M_ACT[3] = {255, 224, 130};
	static const uint8_t M_SEL[3] = {44, 108, 184};

	int cols = (int)app->term_cols, rows = (int)app->term_rows;
	int w = cols - 8;
	if (w > 60) w = 60;
	if (w < 28) w = cols - 2;
	int inner = w - 4;
	if (inner < 4) inner = 4;

	/* Split message into up to 4 display lines (honoring '\n') */
	char lines[4][128];
	int nlines = 0;
	const char *p = msg;
	while (*p && nlines < 4) {
		const char *nl = strchr(p, '\n');
		size_t seg = nl ? (size_t)(nl - p) : strlen(p);
		size_t take = seg;
		if ((int)take > inner) take = (size_t)inner;
		if (take >= sizeof(lines[0])) take = sizeof(lines[0]) - 1;
		/* Avoid splitting mid-UTF-8 continuation byte */
		while (take > 0 && ((unsigned char)p[take] & 0xC0) == 0x80)
			take--;
		memcpy(lines[nlines], p, take);
		lines[nlines][take] = '\0';
		nlines++;
		p += take;
		if (*p == '\n') p++;
	}
	if (nlines == 0) {
		lines[0][0] = '\0';
		nlines = 1;
	}

	int h = nlines + 6;
	if (h < 7) h = 7;
	if (h > rows - 2) h = rows - 2;
	int x = (cols - w) / 2;
	int y = (rows - h) / 2;
	if (x < 0) x = 0;
	if (y < 1) y = 1;

	for (;;) {
		draw_box_border(&app->grid, x, y, w, h, M_FG, M_BG);
		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', M_ACT, M_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 2, y + 1, w - 4, "Alert", M_ACT, M_HDR, OCT_CELL_BOLD);
		for (int ln = 0; ln < nlines && y + 3 + ln < y + h - 2; ln++) {
			oct_grid_draw_native_text(&app->grid, x + 2, y + 3 + ln, inner,
				lines[ln], M_FG, M_BG, 0);
		}
		int by = y + h - 2;
		int ok_x = x + (w - 8) / 2;
		if (ok_x < x + 2) ok_x = x + 2;
		oct_grid_draw_native_text(&app->grid, ok_x, by, 8, "  [OK]  ",
			M_ACT, M_SEL, OCT_CELL_BOLD);
		app_flush_grid_now(app);

		OctEdKey k = oct_ed_read_key(100);
		if (k.kind == OCT_KEY_NONE) continue;
		if (k.kind == OCT_KEY_ESC || k.kind == OCT_KEY_ENTER) break;
		if (k.kind == OCT_KEY_UTF8 && k.utf8_len == 1 && k.utf8[0] == ' ') break;
		if (k.kind == OCT_KEY_MOUSE && !k.mouse_release && !k.mouse_motion && (k.mouse_btn & 3) == 0) {
			int mc = k.mouse_col - 1, mr = k.mouse_row - 1;
			if (mr == by && mc >= ok_x && mc < ok_x + 8) break;
		}
	}
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
}

static int ui_on_confirm(void *data, const char *text) {
	TSoieApp *app = cb_app(data);
	if (!app || !app->grid.cells) return 1;
	static const uint8_t M_BG[3]  = {24, 29, 38};
	static const uint8_t M_FG[3]  = {234, 240, 248};
	static const uint8_t M_HDR[3] = {38, 76, 122};
	static const uint8_t M_ACT[3] = {255, 224, 130};
	static const uint8_t M_SEL[3] = {44, 108, 184};
	static const uint8_t M_BTN[3] = {52, 60, 74};

	int cols = (int)app->term_cols, rows = (int)app->term_rows;
	int w = cols - 8;
	if (w > 60) w = 60;
	if (w < 28) w = cols - 2;
	int h = 8;
	if (h > rows - 2) h = rows - 2;
	int x = (cols - w) / 2;
	int y = (rows - h) / 2;
	if (x < 0) x = 0;
	if (y < 1) y = 1;
	int sel = 0; /* 0 = OK, 1 = Cancel */
	const char *msg = (text && text[0]) ? text : "Confirm action?";

	for (;;) {
		draw_box_border(&app->grid, x, y, w, h, M_FG, M_BG);
		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', M_ACT, M_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 2, y + 1, w - 4, "Confirm", M_ACT, M_HDR, OCT_CELL_BOLD);
		int inner = w - 4;
		if (inner < 4) inner = 4;
		size_t mlen = strlen(msg);
		for (int ln = 0; ln < 2 && (size_t)(ln * inner) < mlen; ln++) {
			oct_grid_draw_native_text(&app->grid, x + 2, y + 3 + ln, inner,
				msg + ln * inner, M_FG, M_BG, 0);
		}
		int by = y + h - 2;
		int ok_x = x + w / 2 - 11;
		int cn_x = x + w / 2 + 1;
		if (ok_x < x + 2) ok_x = x + 2;
		if (cn_x + 10 > x + w - 2) cn_x = x + w - 12;
		oct_grid_draw_native_text(&app->grid, ok_x, by, 8, "  [OK]  ",
			sel == 0 ? M_ACT : M_FG, sel == 0 ? M_SEL : M_BTN, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, cn_x, by, 10, " [Cancel] ",
			sel == 1 ? M_ACT : M_FG, sel == 1 ? M_SEL : M_BTN, OCT_CELL_BOLD);
		app_flush_grid_now(app);

		OctEdKey k = oct_ed_read_key(100);
		if (k.kind == OCT_KEY_NONE) continue;
		if (k.kind == OCT_KEY_ESC) { sel = 1; break; }
		if (k.kind == OCT_KEY_ENTER) break;
		if (k.kind == OCT_KEY_LEFT || k.kind == OCT_KEY_RIGHT || k.kind == OCT_KEY_TAB) {
			sel = 1 - sel;
		} else if (k.kind == OCT_KEY_UTF8 && k.utf8_len == 1) {
			if (k.utf8[0] == 'y' || k.utf8[0] == 'Y') { sel = 0; break; }
			if (k.utf8[0] == 'n' || k.utf8[0] == 'N') { sel = 1; break; }
		} else if (k.kind == OCT_KEY_MOUSE && !k.mouse_release && !k.mouse_motion && (k.mouse_btn & 3) == 0) {
			int mc = k.mouse_col - 1, mr = k.mouse_row - 1;
			if (mr == by && mc >= ok_x && mc < ok_x + 8) { sel = 0; break; }
			if (mr == by && mc >= cn_x && mc < cn_x + 10) { sel = 1; break; }
		}
	}
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
	return sel == 0 ? 1 : 0;
}

static int ui_on_prompt(void *data, const char *text, const char *def,
                        char *out, size_t size) {
	TSoieApp *app = cb_app(data);
	if (!app || !app->grid.cells || !out || size == 0) return 0;
	static const uint8_t M_BG[3]  = {24, 29, 38};
	static const uint8_t M_FG[3]  = {234, 240, 248};
	static const uint8_t M_HDR[3] = {38, 76, 122};
	static const uint8_t M_ACT[3] = {255, 224, 130};
	static const uint8_t M_DIM[3] = {152, 166, 184};
	static const uint8_t IN_BG[3] = {12, 42, 72};

	OctEditWidget ed;
	if (oct_ed_widget_init(&ed, true) != 0) return 0;
	ed.layout = app->url_bar.layout;
	if (def && def[0]) {
		oct_ed_doc_set_text(&ed.doc, def, strlen(def));
		ed.doc.sel_anchor.para = 0;
		ed.doc.sel_anchor.off = 0;
		ed.doc.has_sel = true;
	}
	int cols = (int)app->term_cols, rows = (int)app->term_rows;
	int w = cols - 8;
	if (w > 64) w = 64;
	if (w < 30) w = cols - 2;
	int h = 8;
	if (h > rows - 2) h = rows - 2;
	int x = (cols - w) / 2;
	int y = (rows - h) / 2;
	if (x < 0) x = 0;
	if (y < 1) y = 1;
	const char *msg = (text && text[0]) ? text : "Enter value:";
	int ok = 0;

	for (;;) {
		draw_box_border(&app->grid, x, y, w, h, M_FG, M_BG);
		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', M_ACT, M_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 2, y + 1, w - 4, "Prompt", M_ACT, M_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 2, y + 3, w - 4, msg, M_FG, M_BG, 0);
		ed.focused = true;
		memcpy(ed.fg, M_FG, 3);
		memcpy(ed.bg, IN_BG, 3);
		oct_ed_widget_render_native_grid(&ed, &app->grid, x + 2, y + 4, w - 4, 1);
		oct_grid_draw_native_text(&app->grid, x + 2, y + h - 2, w - 4,
			"[Enter: OK   Esc: Cancel]", M_DIM, M_BG, 0);
		app_flush_grid_now(app);

		OctEdKey k = oct_ed_read_key(100);
		if (k.kind == OCT_KEY_NONE) continue;
		if (k.kind == OCT_KEY_ESC) { ok = 0; break; }
		if (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 'v' && app->clipboard && app->clip_len > 0) {
			oct_ed_doc_insert(&ed.doc, app->clipboard, app->clip_len, true);
			continue;
		}
		oct_ed_widget_handle_key(&ed, &k);
		if (ed.submitted) {
			size_t len = 0;
			char *s = oct_ed_doc_get_text(&ed.doc, &len);
			snprintf(out, size, "%s", s ? s : "");
			free(s);
			ok = 1;
			break;
		}
	}
	oct_ed_widget_free(&ed);
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
	return ok;
}

static void ui_on_close(void *data) {
	TabCbCtx *ctx = (TabCbCtx *)data;
	if (!ctx || !ctx->app) return;
	ctx->app->pending_close_tab_id = ctx->tab_id;
}

static void ui_on_settings(void *data) {
	TSoieApp *app = cb_app(data);
	if (!app) return;
	const struct shell_settings *st = shell_settings();
	if (st) {
		app->dark_mode = shell_settings_dark() != 0;
		if (st->zoom >= 10 && st->zoom <= 500)
			app->user_zoom = (float)st->zoom / 100.0f;
		float ez = app_effective_zoom(app);
		for (int i = 0; i < app->ntabs; i++) {
			if (app->tabs[i].sh) {
				shell_dark(app->tabs[i].sh, app->dark_mode ? 1 : 0);
				shell_zoom(app->tabs[i].sh, ez);
			}
		}
		app->need_paint = true;
	}
}

static void app_open_settings(TSoieApp *app) {
	if (!app) return;
	for (int i = 0; i < app->ntabs; i++) {
		if (!strncasecmp(app->tabs[i].url, "about:settings", 14)) {
			app_tab_switch(app, i);
			if (app->tabs[i].sh) shell_reload(app->tabs[i].sh);
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			return;
		}
	}
	TSoieTab *cur = app_cur_tab(app);
	if (cur && cur->sh && (!cur->url[0] || !strcasecmp(cur->url, SHELL_HOME) ||
	    !strcasecmp(cur->url, "about:soie") || !strcasecmp(cur->url, "about:blank"))) {
		shell_go(cur->sh, "about:settings");
		app->focus = FOCUS_PAGE;
		app->need_paint = true;
		return;
	}
	if (app_tab_new(app, "about:settings", false, true) >= 0) {
		app->focus = FOCUS_PAGE;
		app_status(app, "Settings opened in new tab (Ctrl+W to close)");
	}
}

static int app_tab_new(TSoieApp *app, const char *url, bool is_private, bool switch_to) {
	if (!app || app->ntabs >= MAX_TABS) {
		app_status(app, "Max tabs reached (16)");
		return -1;
	}
	struct shell_ui ui;
	memset(&ui, 0, sizeof(ui));
	ui.title    = ui_on_title;
	ui.address  = ui_on_address;
	ui.alert    = ui_on_alert;
	ui.open     = ui_on_open;
	ui.download  = ui_on_download;
	ui.settings  = ui_on_settings;
	ui.pick_file = ui_on_pick_file;
	ui.confirm   = ui_on_confirm;
	ui.prompt    = ui_on_prompt;
	ui.close     = ui_on_close;

	TabCbCtx *cb = (TabCbCtx *)calloc(1, sizeof(*cb));
	if (!cb) return -1;
	int tab_id = ++app->next_tab_id;
	cb->app = app;
	cb->tab_id = tab_id;

	shell *sh = shell_new(&ui, cb, app->scripts_enabled);
	if (!sh) {
		free(cb);
		return -1;
	}
	if (is_private) shell_private(sh);
	shell_bgra(sh, 0);
	shell_dark(sh, app->dark_mode ? 1 : 0);

	size_t prows = app_page_rows(app);
	int pw = (int)app->term_cols * app->tr.cell_px_w;
	int ph = (int)prows * app->tr.cell_px_h;
	if (pw < 8) pw = 320;
	if (ph < 8) ph = 180;
	float ez = app_effective_zoom(app);
	app->tr.page_zoom = ez;
	term_renderer_sync_soie_metrics(&app->tr);
	shell_set_viewport(sh, pw, ph, ez);

	int idx = app->ntabs++;
	TSoieTab *t = &app->tabs[idx];
	memset(t, 0, sizeof(*t));
	t->sh = sh;
	t->id = tab_id;
	t->cb = cb;
	t->is_private = is_private;
	snprintf(t->title, sizeof(t->title), "%s", is_private ? "Private Tab" : "New Tab");

	if (switch_to) {
		if (app->ntabs > 1 && app->active_tab >= 0 && app->active_tab < idx) {
			shell *old = app->tabs[app->active_tab].sh;
			if (old) {
				shell_focus_out(old);
				shell_visible(old, 0);
			}
		}
		app->active_tab = idx;
		shell_visible(sh, 1);
	} else {
		shell_visible(sh, 0);
	}

	if (url && url[0]) {
		char resolved[4096];
		resolve_local_or_url(url, resolved, sizeof(resolved));
		snprintf(t->url, sizeof(t->url), "%s", resolved);
		t->bookmarked = bookmark_contains(resolved);
		shell_go(sh, resolved);
		if (switch_to)
			app_sync_url_bar(app);
	} else if (switch_to) {
		app_sync_url_bar(app);
	}
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
	return idx;
}

static void app_tab_switch(TSoieApp *app, int idx) {
	if (!app || idx < 0 || idx >= app->ntabs || idx == app->active_tab)
		return;
	shell *old = app_cur_sh(app);
	if (old) {
		shell_focus_out(old);
		shell_visible(old, 0);
	}
	app->active_tab = idx;
	TSoieTab *t = app_cur_tab(app);
	if (t && t->sh) {
		size_t prows = app_page_rows(app);
		int pw = (int)app->term_cols * app->tr.cell_px_w;
		int ph = (int)prows * app->tr.cell_px_h;
		shell_visible(t->sh, 1);
		shell_set_viewport(t->sh, pw, ph, app_effective_zoom(app));
	}
	app->hover_url[0] = '\0';
	app->overlay = OVERLAY_NONE;
	app->focus = FOCUS_PAGE;
	app->url_nsug = 0;
	app->url_sug_sel = -1;
	app_sync_url_bar(app);
	app->tab_focus_ring = false;
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
}

static void app_tab_close(TSoieApp *app, int idx) {
	if (!app || idx < 0 || idx >= app->ntabs)
		return;
	/* Remember closed tab URL for Ctrl+Shift+T / Alt+U reopen */
	if (!app->tabs[idx].is_private) {
		const char *cu = (app->tabs[idx].sh && shell_url(app->tabs[idx].sh) && shell_url(app->tabs[idx].sh)[0])
			? shell_url(app->tabs[idx].sh) : app->tabs[idx].url;
		if (cu && cu[0] && strcasecmp(cu, "about:blank") != 0 && strncasecmp(cu, "tgs:", 4) != 0) {
			if (app->nclosed >= MAX_CLOSED_TABS) {
				memmove(app->closed_urls[0], app->closed_urls[1],
					(MAX_CLOSED_TABS - 1) * sizeof(app->closed_urls[0]));
				app->nclosed = MAX_CLOSED_TABS - 1;
			}
			snprintf(app->closed_urls[app->nclosed++], sizeof(app->closed_urls[0]), "%s", cu);
		}
	}
	if (app->tabs[idx].sh) {
		shell_free(app->tabs[idx].sh);
		app->tabs[idx].sh = NULL;
	}
	free(app->tabs[idx].cb);
	app->tabs[idx].cb = NULL;
	for (int i = idx; i + 1 < app->ntabs; i++)
		app->tabs[i] = app->tabs[i + 1];
	app->ntabs--;
	if (app->ntabs <= 0) {
		app->running = false;
		return;
	}
	if (app->active_tab >= app->ntabs)
		app->active_tab = app->ntabs - 1;
	TSoieTab *t = app_cur_tab(app);
	if (t && t->sh) {
		size_t prows = app_page_rows(app);
		int pw = (int)app->term_cols * app->tr.cell_px_w;
		int ph = (int)prows * app->tr.cell_px_h;
		shell_visible(t->sh, 1);
		shell_set_viewport(t->sh, pw, ph, app_effective_zoom(app));
	}
	app->focus = FOCUS_PAGE;
	app->url_nsug = 0;
	app->url_sug_sel = -1;
	app_sync_url_bar(app);
	if (app->overlay_sel >= app->ntabs)
		app->overlay_sel = app->ntabs - 1;
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
}

/* ---------------------------------------------------------------------------
 * Resize & Floating Overlays (Tabs, Downloads, Context Menu)
 * --------------------------------------------------------------------------- */

static int app_resize(TSoieApp *app, bool is_pinch) {
	size_t c = 80, r = 24;
	oct_ed_term_get_size(&c, &r);
	if (c < 20) c = 20;
	if (r < 5) r = 5;
	if (c > 512) c = 512;
	if (r > 256) r = 256;

	OctCellGrid ng;
	memset(&ng, 0, sizeof(ng));
	if (oct_grid_init(&ng, c, r) != 0)
		return -1;

	if (app->base_cols == 0)
		app->base_cols = c;

	app->term_cols = c;
	app->term_rows = r;

	oct_grid_free(&app->grid);
	oct_grid_free(&app->prev_grid);
	app->grid = ng;

	size_t prows = app_page_rows(app);
	int pw = 0, ph = 0;
	if (term_renderer_prepare(&app->tr, c, prows, &pw, &ph) != 0)
		return -1;

	float ez = app_effective_zoom(app);
	app->tr.page_zoom = ez;
	term_renderer_sync_soie_metrics(&app->tr);
	app_sync_ua_viewport(app);
	shell *sh = app_cur_sh(app);
	if (sh) {
		shell_set_viewport(sh, pw, ph, ez);
	}

	if (is_pinch) {
		char msg[128];
		snprintf(msg, sizeof(msg), "%s: %zux%zu (zoom %.0f%%, %dx%d px)",
			app->pinch_zoom_mode ? "Pinch-LockW" : "Pinch-Zoom",
			c, r, (double)(ez * 100.0f), pw, ph);
		app_status(app, msg);
	}

	app->need_clear_tty = true;
	app->dirty_rect_only = false;
	app->need_paint = true;
	app->need_present = true;
	return 0;
}

static void draw_box_border(OctCellGrid *g, int x, int y, int w, int h,
                            const uint8_t fg[3], const uint8_t bg[3]) {
	if (w < 3 || h < 3) return;
	oct_grid_fill_rect(g, x, y, w, h, ' ', fg, bg, 0);
	for (int c = x + 1; c < x + w - 1; c++) {
		oct_grid_draw_native_text(g, c, y, 1, "-", fg, bg, 0);
		oct_grid_draw_native_text(g, c, y + h - 1, 1, "-", fg, bg, 0);
	}
	for (int r = y + 1; r < y + h - 1; r++) {
		oct_grid_draw_native_text(g, x, r, 1, "|", fg, bg, 0);
		oct_grid_draw_native_text(g, x + w - 1, r, 1, "|", fg, bg, 0);
	}
	oct_grid_draw_native_text(g, x, y, 1, "+", fg, bg, 0);
	oct_grid_draw_native_text(g, x + w - 1, y, 1, "+", fg, bg, 0);
	oct_grid_draw_native_text(g, x, y + h - 1, 1, "+", fg, bg, 0);
	oct_grid_draw_native_text(g, x + w - 1, y + h - 1, 1, "+", fg, bg, 0);
}

static void app_draw_overlays(TSoieApp *app) {
	if (app->overlay == OVERLAY_NONE)
		return;
	static const uint8_t P_BG[3]   = {24, 29, 38};
	static const uint8_t P_FG[3]   = {230, 236, 245};
	static const uint8_t P_HDR[3]  = {38, 76, 122};
	static const uint8_t P_SEL[3]  = {44, 108, 184};
	static const uint8_t P_DIM[3]  = {148, 160, 178};
	static const uint8_t P_ACT[3]  = {255, 224, 130};
	static const uint8_t P_DEL[3]  = {255, 130, 130};

	int cols = (int)app->term_cols;
	int rows = (int)app->term_rows;

	if (app->overlay == OVERLAY_TABS) {
		int w = cols - 6;
		if (w > 72) w = 72;
		if (w < 28) w = cols - 2;
		int h = app->ntabs + 5;
		if (h > rows - 3) h = rows - 3;
		if (h < 6) h = 6;
		int x = (cols - w) / 2;
		int y = 1;
		draw_box_border(&app->grid, x, y, w, h, P_FG, P_BG);

		char hdr[96];
		snprintf(hdr, sizeof(hdr), " Tabs (%d/%d)  [Enter:Switch  x:Close  +:New  Esc:Close] ",
			app->active_tab + 1, app->ntabs);
		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', P_ACT, P_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 1, y + 1, w - 2, hdr, P_ACT, P_HDR, OCT_CELL_BOLD);

		int list_h = h - 4;
		for (int i = 0; i < app->ntabs && i < list_h; i++) {
			const TSoieTab *t = &app->tabs[i];
			bool is_sel = (i == app->overlay_sel);
			bool is_cur = (i == app->active_tab);
			const uint8_t *rbg = is_sel ? P_SEL : P_BG;
			const uint8_t *rfg = is_sel ? P_ACT : (is_cur ? P_FG : P_DIM);
			int ry = y + 2 + i;
			oct_grid_fill_rect(&app->grid, x + 1, ry, w - 2, 1, ' ', rfg, rbg, 0);

			char line[256];
			snprintf(line, sizeof(line), " %c%d. %s%s - %s",
				is_cur ? '*' : ' ', i + 1,
				t->is_private ? "[P] " : "",
				t->title[0] ? t->title : "Untitled",
				t->url[0] ? t->url : "about:blank");
			oct_grid_draw_native_text(&app->grid, x + 1, ry, w - 6, line, rfg, rbg,
				is_cur ? OCT_CELL_BOLD : 0);
			oct_grid_draw_native_text(&app->grid, x + w - 5, ry, 4, "[x] ", P_DEL, rbg, OCT_CELL_BOLD);
		}

		int fy = y + h - 2;
		oct_grid_fill_rect(&app->grid, x + 1, fy, w - 2, 1, ' ', P_FG, P_HDR, 0);
		oct_grid_draw_native_text(&app->grid, x + 1, fy, w - 2,
			" [+New:Ctrl+T] [Reopen:u] [Priv:Ctrl+G p] [DL:Ctrl+D] [Bmk:Ctrl+K] [Help:F1]",
			P_FG, P_HDR, 0);
	} else if (app->overlay == OVERLAY_DOWNLOADS) {
		int w = cols - 6;
		if (w > 74) w = 74;
		if (w < 28) w = cols - 2;
		int n = app->ndls > 0 ? app->ndls : 1;
		int h = n + 4;
		if (h > rows - 3) h = rows - 3;
		if (h < 5) h = 5;
		int x = (cols - w) / 2;
		int y = 1;
		draw_box_border(&app->grid, x, y, w, h, P_FG, P_BG);

		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', P_ACT, P_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 1, y + 1, w - 2,
			" Downloads (Ctrl+D)   [x:Cancel active   Esc:Close]", P_ACT, P_HDR, OCT_CELL_BOLD);

		if (app->ndls == 0) {
			oct_grid_draw_native_text(&app->grid, x + 2, y + 2, w - 4,
				"No downloads in this session.", P_DIM, P_BG, 0);
		} else {
			int list_h = h - 3;
			for (int i = 0; i < app->ndls && i < list_h; i++) {
				const TSoieDownload *d = &app->dls[app->ndls - 1 - i];
				bool is_sel = (i == app->overlay_sel);
				const uint8_t *rbg = is_sel ? P_SEL : P_BG;
				int ry = y + 2 + i;
				oct_grid_fill_rect(&app->grid, x + 1, ry, w - 2, 1, ' ', P_FG, rbg, 0);
				const char *base = strrchr(d->dest, '/');
				base = base ? (base + 1) : (d->dest[0] ? d->dest : d->url);

				char st[64];
				if (d->cancelled) snprintf(st, sizeof(st), "CANCELLED");
				else if (d->error[0]) snprintf(st, sizeof(st), "ERR: %.24s", d->error);
				else if (d->done) snprintf(st, sizeof(st), "DONE (%.1f KB)", (double)d->got / 1024.0);
				else if (d->total > 0) snprintf(st, sizeof(st), "%d%% (%.0f/%.0f KB)",
					(int)(d->got * 100 / d->total), (double)d->got / 1024.0, (double)d->total / 1024.0);
				else snprintf(st, sizeof(st), "%.1f KB...", (double)d->got / 1024.0);

				char line[256];
				snprintf(line, sizeof(line), " %s  [%s]", base, st);
				oct_grid_draw_native_text(&app->grid, x + 1, ry, w - 6, line, P_FG, rbg, 0);
				if (!d->done && !d->cancelled)
					oct_grid_draw_native_text(&app->grid, x + w - 5, ry, 4, "[x] ", P_DEL, rbg, OCT_CELL_BOLD);
			}
		}
	} else if (app->overlay == OVERLAY_CONTEXT && app->ctx_count > 0) {
		int w = 32;
		int h = app->ctx_count + 2;
		int x = app->ctx_col;
		int y = app->ctx_row;
		if (x + w > cols) x = cols - w;
		if (y + h > rows - 1) y = rows - 1 - h;
		if (x < 0) x = 0;
		if (y < 1) y = 1;
		draw_box_border(&app->grid, x, y, w, h, P_FG, P_BG);
		for (int i = 0; i < app->ctx_count; i++) {
			bool is_sel = (i == app->overlay_sel);
			const uint8_t *rbg = is_sel ? P_SEL : P_BG;
			const uint8_t *rfg = is_sel ? P_ACT : P_FG;
			oct_grid_fill_rect(&app->grid, x + 1, y + 1 + i, w - 2, 1, ' ', rfg, rbg, 0);
			oct_grid_draw_native_text(&app->grid, x + 2, y + 1 + i, w - 4,
				app->ctx_items[i].label, rfg, rbg, is_sel ? OCT_CELL_BOLD : 0);
		}
	} else if (app->overlay == OVERLAY_HELP) {
		int w = cols - 4;
		if (w > 86) w = 86;
		if (w < 36) w = cols - 2;
		int h = rows - 3;
		if (h > TGS_CMD_COUNT + 4) h = TGS_CMD_COUNT + 4;
		if (h < 7) h = 7;
		int x = (cols - w) / 2;
		int y = 1;
		draw_box_border(&app->grid, x, y, w, h, P_FG, P_BG);

		oct_grid_fill_rect(&app->grid, x + 1, y + 1, w - 2, 1, ' ', P_ACT, P_HDR, OCT_CELL_BOLD);
		oct_grid_draw_native_text(&app->grid, x + 1, y + 1, w - 2,
			" Help & Command Palette (F1)  [Enter:Run  Up/Down:Move  Esc:Close]",
			P_ACT, P_HDR, OCT_CELL_BOLD);

		int list_h = h - 4;
		if (list_h < 1) list_h = 1;
		if (app->overlay_sel < 0) app->overlay_sel = 0;
		if (app->overlay_sel >= TGS_CMD_COUNT) app->overlay_sel = TGS_CMD_COUNT - 1;
		if (app->overlay_sel < app->help_scroll) app->help_scroll = app->overlay_sel;
		if (app->overlay_sel >= app->help_scroll + list_h)
			app->help_scroll = app->overlay_sel - list_h + 1;
		if (app->help_scroll < 0) app->help_scroll = 0;

		for (int i = 0; i < list_h; i++) {
			int idx = app->help_scroll + i;
			if (idx >= TGS_CMD_COUNT) break;
			const TgsCmdEntry *ce = &TGS_COMMANDS[idx];
			bool is_sel = (idx == app->overlay_sel);
			const uint8_t *rbg = is_sel ? P_SEL : P_BG;
			const uint8_t *rfg = is_sel ? P_ACT : P_FG;
			int ry = y + 2 + i;
			oct_grid_fill_rect(&app->grid, x + 1, ry, w - 2, 1, ' ', rfg, rbg, 0);
			char line[256];
			if (w >= 64) {
				snprintf(line, sizeof(line), " %-19s | %-9s | %s",
					ce->keys, ce->tty_key, ce->desc);
			} else {
				snprintf(line, sizeof(line), " %-9s %s", ce->tty_key, ce->desc);
			}
			oct_grid_draw_native_text(&app->grid, x + 1, ry, w - 2, line, rfg, rbg,
				is_sel ? OCT_CELL_BOLD : 0);
		}

		int fy = y + h - 2;
		oct_grid_fill_rect(&app->grid, x + 1, fy, w - 2, 1, ' ', P_FG, P_HDR, 0);
		oct_grid_draw_native_text(&app->grid, x + 1, fy, w - 2,
			" Universal TTY Leader: Ctrl+G + key (1-9:Tab, Works in TTY/SSH/FA/AR/RU)",
			P_FG, P_HDR, 0);
	}
}

static void app_draw_url_dropdown(TSoieApp *app) {
	if (app->focus != FOCUS_URL || app->overlay != OVERLAY_NONE || app->url_nsug <= 0)
		return;
	static const uint8_t D_BG[3]   = {22, 27, 36};
	static const uint8_t D_SEL[3]  = {38, 96, 168};
	static const uint8_t D_FG[3]   = {232, 238, 246};
	static const uint8_t D_DIM[3]  = {144, 158, 176};
	static const uint8_t D_STAR[3] = {255, 210, 66};

	int cols = (int)app->term_cols;
	int rows = (int)app->term_rows;
	int x = app->url_bar_x;
	int w = app->url_bar_w + 3;
	if (w < 20) { x = 0; w = cols; }
	if (x + w > cols) w = cols - x;
	int max_rows = rows - 2;
	if (max_rows < 1) return;
	int n = app->url_nsug < max_rows ? app->url_nsug : max_rows;

	for (int i = 0; i < n; i++) {
		const TgsUrlSug *s = &app->url_sugs[i];
		bool sel = (i == app->url_sug_sel);
		const uint8_t *bg = sel ? D_SEL : D_BG;
		const uint8_t *fg = sel ? D_FG : D_FG;
		const uint8_t *tcol = sel ? D_FG : D_DIM;
		int ry = 1 + i;
		oct_grid_fill_rect(&app->grid, x, ry, w, 1, ' ', fg, bg, 0);
		oct_grid_draw_native_text(&app->grid, x, ry, 2,
			s->is_bookmark ? "\xe2\x98\x85 " : "  ",
			s->is_bookmark ? D_STAR : D_DIM, bg, s->is_bookmark ? OCT_CELL_BOLD : 0);
		int avail = w - 2;
		if (avail <= 2) continue;
		if (s->title[0] && strcmp(s->title, s->url) != 0 && avail >= 32) {
			int uw = avail * 3 / 5;
			int tw = avail - uw - 3;
			oct_grid_draw_native_text(&app->grid, x + 2, ry, uw, s->url, fg, bg, sel ? OCT_CELL_BOLD : 0);
			oct_grid_draw_native_text(&app->grid, x + 2 + uw, ry, 3, " - ", tcol, bg, 0);
			oct_grid_draw_native_text(&app->grid, x + 2 + uw + 3, ry, tw, s->title, tcol, bg, 0);
		} else {
			oct_grid_draw_native_text(&app->grid, x + 2, ry, avail, s->url, fg, bg, sel ? OCT_CELL_BOLD : 0);
		}
	}
}

static const char *short_img_spec_name(const char *name) {
	if (!name || !name[0]) return "auto";
	if (strcmp(name, "rgb2-fast-24c") == 0)     return "24c";
	if (strcmp(name, "rgb2-fast-256c") == 0)    return "256c";
	if (strcmp(name, "fs-err-16c") == 0)        return "16c";
	if (strcmp(name, "bayer-lin-16c") == 0)     return "b16";
	if (strcmp(name, "clahe-stroke-1bit") == 0) return "1b";
	if (strcmp(name, "luma-1bit") == 0)         return "l1b";
	if (strcmp(name, "lab-km-24c") == 0)        return "lab";
	if (strcmp(name, "rgb2-exact-24c") == 0)    return "e24";
	return name;
}

static void app_draw_chrome(TSoieApp *app) {
	size_t cols = app->term_cols;
	size_t rows = app->term_rows;
	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);

	uint8_t bar_bg[3]     = {32, 36, 44};
	uint8_t bar_fg[3]     = {230, 235, 242};
	uint8_t btn_bg[3]     = {54, 62, 76};
	uint8_t btn_dim[3]    = {120, 128, 140};
	uint8_t tab_bg[3]     = {66, 84, 118};
	uint8_t tab_fg[3]     = {255, 236, 158};
	uint8_t priv_bg[3]    = {92, 46, 114};
	uint8_t bm_on_fg[3]   = {255, 224, 110};
	uint8_t bm_on_bg[3]   = {72, 62, 32};
	uint8_t bm_off_fg[3]  = {198, 208, 222};
	uint8_t pill_bg[3]    = {38, 46, 58};
	uint8_t pill_fg[3]    = {166, 198, 232};
	uint8_t url_bg[3]     = {18, 22, 28};
	uint8_t url_bg_foc[3] = {12, 42, 72};
	uint8_t url_fg[3]     = {245, 248, 252};
	uint8_t status_bg[3]  = {26, 30, 36};
	uint8_t status_fg[3]  = {190, 200, 212};

	oct_grid_fill_rect(&app->grid, 0, 0, (int)cols, 1, ' ', bar_fg, bar_bg, 0);

	oct_grid_draw_native_text(&app->grid, 0, 0, 3, "[<]",
		(sh && shell_can_go(sh, -1)) ? bar_fg : btn_dim, btn_bg, OCT_CELL_BOLD);
	oct_grid_draw_native_text(&app->grid, 4, 0, 3, "[>]",
		(sh && shell_can_go(sh, 1)) ? bar_fg : btn_dim, btn_bg, OCT_CELL_BOLD);
	oct_grid_draw_native_text(&app->grid, 8, 0, 3, "[R]",
		bar_fg, btn_bg, OCT_CELL_BOLD);

	/* Compact clickable tab pill [1/3] or [P1/3] */
	char pill[48];
	snprintf(pill, sizeof(pill), "[%s%d/%d]",
		(tab && tab->is_private) ? "P" : "",
		app->active_tab + 1, app->ntabs > 0 ? app->ntabs : 1);
	app->tab_pill_x = 12;
	app->tab_pill_w = (int)strlen(pill);
	oct_grid_draw_native_text(&app->grid, app->tab_pill_x, 0, app->tab_pill_w, pill,
		tab_fg, (tab && tab->is_private) ? priv_bg : tab_bg, OCT_CELL_BOLD);

	/* Clean 1-row top URL bar + clickable [Bookmark it] / [Bookmarked] button on the right */
	bool bm = (tab && tab->bookmarked);
	const char *bm_lbl = bm ? "[Bookmarked]" : "[Bookmark it]";
	int url_x = app->tab_pill_x + app->tab_pill_w + 1;
	int bm_w = (int)strlen(bm_lbl);
	int bm_x = (int)cols - bm_w;
	int url_w = bm_x - url_x - 1;
	if (url_w < 12) {
		bm_lbl = bm ? "[BM*]" : "[BM]";
		bm_w = (int)strlen(bm_lbl);
		bm_x = (int)cols - bm_w;
		url_w = bm_x - url_x - 1;
	}
	if (url_w < 6) {
		bm_x = (int)cols;
		bm_w = 0;
		url_w = (int)cols - url_x;
	}
	app->url_bar_x = url_x;
	app->url_bar_w = url_w > 0 ? url_w : 0;
	app->star_x = bm_x;
	app->star_w = bm_w;

	if (url_w > 4) {
		app->url_bar.focused = (app->focus == FOCUS_URL);
		if (!app->url_bar.focused) {
			app->url_bar.doc.cur.para = 0;
			app->url_bar.doc.cur.off = 0;
			app->url_bar.scroll_col = 0;
		}
		memcpy(app->url_bar.fg, url_fg, 3);
		memcpy(app->url_bar.bg, app->url_bar.focused ? url_bg_foc : url_bg, 3);
		oct_ed_widget_render_native_grid(&app->url_bar, &app->grid, url_x, 0, url_w, 1);
	}
	if (bm_w > 0 && bm_x + bm_w <= (int)cols) {
		oct_grid_draw_native_text(&app->grid, bm_x, 0, bm_w, bm_lbl,
			bm ? bm_on_fg : bm_off_fg,
			bm ? bm_on_bg : btn_bg,
			bm ? OCT_CELL_BOLD : 0);
	}

	/* Subtle hover pointer highlight on page (only when mouse is active and no overlay) */
	if (app->mouse_visible && app->overlay == OVERLAY_NONE &&
	    app->mouse_row >= 1 && (size_t)app->mouse_row < rows - 1 &&
	    app->mouse_col >= 0 && (size_t)app->mouse_col < cols) {
		OctCell *mc = &app->grid.cells[(size_t)app->mouse_row * app->grid.cols + (size_t)app->mouse_col];
		mc->flags |= OCT_CELL_INVERSE;
	}

	app_draw_url_dropdown(app);
	app_draw_overlays(app);

	int bot_y = (int)rows - 1;
	oct_grid_fill_rect(&app->grid, 0, bot_y, (int)cols, 1, ' ', status_fg, status_bg, 0);

	if (app->focus == FOCUS_FIND) {
		uint8_t flbl_bg[3] = {150, 90, 20};
		uint8_t flbl_fg[3] = {255, 255, 255};
		oct_grid_draw_native_text(&app->grid, 0, bot_y, 6, " Find:", flbl_fg, flbl_bg, OCT_CELL_BOLD);

		char match_info[72];
		snprintf(match_info, sizeof(match_info), " [%d/%d] [%s] Enter:Next F3:Prev Esc:Close ",
			tab ? tab->find_cur : 0, tab ? tab->find_total : 0,
			oct_ed_layout_name(app->find_bar.layout));
		int mw = (int)strlen(match_info);
		int fw = (int)cols - 7 - mw;
		if (fw < 8) fw = (int)cols - 7;

		app->find_bar.focused = true;
		memcpy(app->find_bar.fg, url_fg, 3);
		memcpy(app->find_bar.bg, url_bg_foc, 3);
		oct_ed_widget_render_native_grid(&app->find_bar, &app->grid, 7, bot_y, fw, 1);
		if (7 + fw < (int)cols) {
			oct_grid_draw_native_text(&app->grid, 7 + fw, bot_y, (int)cols - (7 + fw),
				match_info, status_fg, status_bg, 0);
		}
	} else {
		const char *load_txt = NULL;
		int loading = sh ? shell_loading(sh, &load_txt) : 0;
		int scroll = 0, ph = 0, vh = 0;
		if (sh) shell_view(sh, &scroll, &ph, &vh);
		int pct = (ph > vh && ph > 0) ? (scroll * 100 / (ph - vh)) : 100;
		if (pct < 0) pct = 0;
		if (pct > 100) pct = 100;

		/* Minimal, clean right-side engine info pill on the bottom status bar */
		int zoom_pct = (int)(app_effective_zoom(app) * 100.0f + 0.5f);
		int has_js  = soie_ext_present(SOIE_EXT_SCRIPT);
		int has_med = soie_ext_present(SOIE_EXT_MEDIA);
		const char *ua_tag;
		if (oct_str_eq_ci(app->ua_mode, "auto")) {
			const char *cur_u = (sh && shell_url(sh) && shell_url(sh)[0]) ? shell_url(sh) : (tab ? tab->url : "");
			bool yt = oct_str_contains_ci(cur_u, "youtube.com") ||
			          oct_str_contains_ci(cur_u, "youtu.be") ||
			          oct_str_contains_ci(cur_u, "youtube-nocookie.com");
			ua_tag = yt ? "AS" : (app_effective_css_w(app) < 300 ? "AM" : "AD");
		} else if (app->ua_mode[0] == 'd' || app->ua_mode[0] == 'D') {
			ua_tag = "D";
		} else if (app->ua_mode[0] == 's' || app->ua_mode[0] == 'S') {
			ua_tag = "S";
		} else if (app->ua_mode[0] == 'c' || app->ua_mode[0] == 'C') {
			ua_tag = "C";
		} else {
			ua_tag = "M";
		}
		const char *tmode = (app->tr.text_mode == TERM_TEXT_NATIVE) ? "NAT" : "OCT";
		const char *gbadge = (app->tr.glyph_mode == OCT_GLYPH_OCTANT)
			? "" : oct_glyph_mode_short(app->tr.glyph_mode);
		const char *ispec = short_img_spec_name(app->tr.img_spec.name);
		char rpill[72];
		snprintf(rpill, sizeof(rpill), " %s %d%% %s%s%s %s%s%s ",
			ua_tag, zoom_pct, tmode,
			gbadge[0] ? "/" : "", gbadge,
			ispec,
			has_js ? "" : " !JS",
			has_med ? "" : " !AV");
		int rpill_w = (int)strlen(rpill);
		int rpill_x = (int)cols - rpill_w;
		if (rpill_x < 24) {
			rpill_w = 0;
			rpill_x = (int)cols;
		}

		const char *cur_tag = (app->hover_cursor == SHELL_HAND) ? "LINK"
		                    : (app->hover_cursor == SHELL_TEXT) ? "TEXT" : "";
		const char *left = app->leader_active
		                 ? "CMD [Ctrl+G]: l:URL t:Tab w:Close u:Reopen p:Priv ]:Next [:Prev h:Hist k:Bmk m:Mark s:Set ?:Help (Esc)"
		                 : app->hover_url[0] ? app->hover_url
		                 : (loading && load_txt && load_txt[0]) ? load_txt
		                 : app->status_msg[0] ? app->status_msg
		                 : (tab && tab->title[0]) ? tab->title
		                 : "F1:Help  Ctrl+G:Cmd  Ctrl+L:URL  Ctrl+T:Tab  Ctrl+E:Tabs  F12:Set";

		char line[640];
		if (app->leader_active) {
			snprintf(line, sizeof(line), " %s", left);
		} else if (cur_tag[0]) {
			snprintf(line, sizeof(line), " %3d%% [%s][%s] %s",
				pct, oct_ed_layout_name(app->url_bar.layout), cur_tag, left);
		} else {
			snprintf(line, sizeof(line), " %3d%% [%s] %s",
				pct, oct_ed_layout_name(app->url_bar.layout), left);
		}
		oct_grid_draw_native_text(&app->grid, 0, bot_y, rpill_x, line,
			app->leader_active ? pill_fg : status_fg,
			app->leader_active ? pill_bg : status_bg,
			app->leader_active ? OCT_CELL_BOLD : 0);
		if (rpill_w > 0) {
			oct_grid_draw_native_text(&app->grid, rpill_x, bot_y, rpill_w, rpill,
				pill_fg, pill_bg, 0);
		}
	}
}

static long g_last_render_ms = 0;

static void app_render(TSoieApp *app) {
	long long rt0 = now_ms();
	shell *sh = app_cur_sh(app);
	if (app->need_paint && sh) {
		size_t prows = app_page_rows(app);
		int pw = 0, ph = 0;
		if (term_renderer_prepare(&app->tr, app->term_cols, prows, &pw, &ph) == 0) {
			/* Sync active text selection & Tab-focus rect for both NATIVE and OCT-TTF */
			float srects[128][4];
			int nsel = shell_selection_rects(sh, srects, 128);
			term_renderer_set_selection(&app->tr, srects, nsel);

			float frect[4];
			if (app->dirty_rect_only && app->prev_grid.cells &&
			    app->overlay == OVERLAY_NONE &&
			    app->dirty_rect[2] > 0 && app->dirty_rect[3] > 0) {
				/* Snap dirty rect to exact cell bounds */
			int cw = app->tr.cell_px_w > 0 ? app->tr.cell_px_w : 4;
			int ch = app->tr.cell_px_h > 0 ? app->tr.cell_px_h : 8;
			int dx = (app->dirty_rect[0] / cw) * cw;
			int dy = (app->dirty_rect[1] / ch) * ch;
			int x1 = ((app->dirty_rect[0] + app->dirty_rect[2] + cw - 1) / cw) * cw;
			int y1 = ((app->dirty_rect[1] + app->dirty_rect[3] + ch - 1) / ch) * ch;
			if (dx < 0) dx = 0;
			if (dy < 0) dy = 0;
			if (x1 > pw) x1 = pw;
			if (y1 > ph) y1 = ph;
			int dw = x1 - dx, dh = y1 - dy;
			if (dw > 0 && dh > 0) {
				term_renderer_begin_paint(&app->tr);
				shell_paint_rect(sh, app->tr.rgba_buf, pw * 4, dx, dy, dw, dh);
				bool has_foc = app->tab_focus_ring && (shell_focus_rect(sh, frect) != 0);
				term_renderer_set_focus_rect(&app->tr, has_foc, frect);
				term_renderer_composite_rect(&app->tr, &app->grid, 0, 1,
				                             app->term_cols, prows, dx, dy, dw, dh);
			}
			} else {
				shell_set_skip_iframe_text(sh, 1);
				term_renderer_begin_paint(&app->tr);
				shell_paint(sh, app->tr.rgba_buf, pw * 4);
				shell_collect_iframe_texts(sh);
				bool has_foc = app->tab_focus_ring && (shell_focus_rect(sh, frect) != 0);
				term_renderer_set_focus_rect(&app->tr, has_foc, frect);
				term_renderer_composite(&app->tr, &app->grid, 0, 1, app->term_cols, prows);
			}
		}
		app->need_paint = false;
		app->dirty_rect_only = false;
		app->need_present = true;
	}

	if (!app->need_present)
		return;

	app_draw_chrome(app);

	static OctByteBuf s_frame = {0};
	static int use_sync_out = -1;
	if (use_sync_out < 0) {
		const char *tm = getenv("TERM");
		use_sync_out = (tm && (!strcmp(tm, "linux") || !strcmp(tm, "fbterm") ||
		                       !strcmp(tm, "dumb") || !strcmp(tm, "vt100"))) ? 0 : 1;
	}
	s_frame.len = 0;
	if (app->need_clear_tty) {
		/* Atomic clear happens inside oct_grid_render_ansi */
		oct_grid_free(&app->prev_grid);
		app->need_clear_tty = false;
	}
	if (oct_grid_render_ansi_diff(&app->grid, &app->prev_grid, app->color_mode,
	                              use_sync_out != 0, &s_frame) == 0 && s_frame.len > 0) {
		size_t sent = 0;
		while (sent < s_frame.len) {
			ssize_t n = write(STDOUT_FILENO, s_frame.data + sent, s_frame.len - sent);
			if (n <= 0) {
				if (n < 0 && errno == EINTR) continue;
				if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
					struct pollfd wp = { STDOUT_FILENO, POLLOUT, 0 };
					(void)poll(&wp, 1, 50);
					continue;
				}
				break;
			}
			sent += (size_t)n;
		}
	}
	app->need_present = false;
	g_last_render_ms = (long)(now_ms() - rt0);
}

/* ---------------------------------------------------------------------------
 * Context Menu Execution
 * --------------------------------------------------------------------------- */


static void app_open_local_file(TSoieApp *app) {
	shell *sh = app_cur_sh(app);
	if (!sh) return;
	char chosen[4096] = "";
	if (app_run_file_browser(app, TGS_FB_OPEN_FILE, "Open Local File",
	                         NULL, NULL, NULL, chosen, sizeof(chosen)) && chosen[0]) {
		char url[4160];
		resolve_local_or_url(chosen, url, sizeof(url));
		shell_go(sh, url);
		app->focus = FOCUS_PAGE;
		app->need_paint = true;
		char msg[256];
		snprintf(msg, sizeof(msg), "Opening %.220s", chosen);
		app_status(app, msg);
	}
}

static void app_save_page_as(TSoieApp *app) {
	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);
	if (!sh) return;
	char sug[256];
	suggest_page_filename(tab, sug, sizeof(sug));
	char chosen[4096] = "";
	if (app_run_file_browser(app, TGS_FB_SAVE_AS, "Save Page As",
	                         NULL, sug, NULL, chosen, sizeof(chosen)) && chosen[0]) {
		if (shell_save_page(sh, chosen) == 0) {
			char msg[256];
			snprintf(msg, sizeof(msg), "Saved page: %.220s", chosen);
			app_status(app, msg);
		} else {
			app_status(app, "Failed to save page");
		}
	}
}

static void app_drop_file_at(TSoieApp *app, int px, int py) {
	shell *sh = app_cur_sh(app);
	if (!sh) return;
	char chosen[4096] = "";
	if (app_run_file_browser(app, TGS_FB_DROP_FILE, "Drop / Upload File Here",
	                         NULL, NULL, NULL, chosen, sizeof(chosen)) && chosen[0]) {
		if (shell_drop_file(sh, px, py, chosen)) {
			const char *bn = strrchr(chosen, '/');
			char msg[256];
			snprintf(msg, sizeof(msg), "Dropped file: %.210s", bn ? (bn + 1) : chosen);
			app_status(app, msg);
			app->need_paint = true;
		} else {
			app_status(app, "No target document for file drop");
		}
	}
}

static void app_current_target_pos(TSoieApp *app, int *out_col, int *out_row, int *out_px, int *out_py) {
	shell *sh = app_cur_sh(app);
	int col = (int)app->term_cols / 2;
	int row = (int)app->term_rows / 2;
	int px = col * app->tr.cell_px_w;
	int py = (row > 0 ? row - 1 : 0) * app->tr.cell_px_h;
	float frect[4];
	if (app->mouse_visible && app->mouse_row >= 1 && (size_t)app->mouse_row + 1 < app->term_rows) {
		col = app->mouse_col;
		row = app->mouse_row;
		px = col * app->tr.cell_px_w + app->tr.cell_px_w / 2;
		py = (row - 1) * app->tr.cell_px_h + app->tr.cell_px_h / 2;
	} else if (sh && shell_focus_rect(sh, frect)) {
		px = (int)((frect[0] + frect[2]) * 0.5f);
		py = (int)((frect[1] + frect[3]) * 0.5f);
		col = px / (app->tr.cell_px_w > 0 ? app->tr.cell_px_w : 4);
		row = 1 + py / (app->tr.cell_px_h > 0 ? app->tr.cell_px_h : 8);
	}
	if (out_col) *out_col = col;
	if (out_row) *out_row = row;
	if (out_px) *out_px = px;
	if (out_py) *out_py = py;
}

static void app_open_context_menu(TSoieApp *app, int col, int row, int px, int py) {
	shell *sh = app_cur_sh(app);
	if (!sh) return;
	app->ctx_link[0] = '\0';
	app->ctx_img[0] = '\0';
	app->ctx_px = px;
	app->ctx_py = py;
	int is_field = shell_hit(sh, px, py, app->ctx_link, app->ctx_img, sizeof(app->ctx_link));
	char *sel = shell_selection(sh);
	bool has_sel = (sel && sel[0] != '\0');
	free(sel);

	int n = 0;
	if (app->ctx_link[0]) {
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Open Link in New Tab",   CTX_OPEN_LINK_TAB };
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Save Link As...",        CTX_SAVE_LINK };
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Copy Link URL",          CTX_COPY_LINK };
	}
	if (app->ctx_img[0]) {
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Open Image in New Tab",  CTX_OPEN_IMG_TAB };
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Save Image As...",       CTX_SAVE_IMG };
		if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Copy Image URL",         CTX_COPY_IMG };
	}
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Drop / Upload File Here...", CTX_DROP_FILE };
	if (has_sel && n < MAX_CTX_ITEMS)
		app->ctx_items[n++] = (CtxItem){ "Copy Selection (Ctrl+C)", CTX_COPY_SEL };
	if (is_field && app->clipboard && app->clip_len > 0 && n < MAX_CTX_ITEMS)
		app->ctx_items[n++] = (CtxItem){ "Paste (Ctrl+V)",          CTX_PASTE };
	if (is_field && has_sel && n < MAX_CTX_ITEMS)
		app->ctx_items[n++] = (CtxItem){ "Cut (Ctrl+X)",            CTX_CUT };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Save Page As... (Ctrl+S)", CTX_SAVE_PAGE };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Open Local File (Ctrl+O)", CTX_OPEN_LOCAL };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Back",                     CTX_BACK };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Forward",                  CTX_FORWARD };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Reload (Ctrl+R)",          CTX_RELOAD };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Bookmark (Alt+Shift+B)",   CTX_BOOKMARK };
	if (n < MAX_CTX_ITEMS) app->ctx_items[n++] = (CtxItem){ "Save Debug Dump",          CTX_DUMP_PAGE };

	app->ctx_count = n;
	app->ctx_col = col;
	app->ctx_row = row;
	app->overlay = OVERLAY_CONTEXT;
	app->overlay_sel = 0;
	app->need_present = true;
}

static void app_exec_context_action(TSoieApp *app, CtxAction act) {
	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);
	app->overlay = OVERLAY_NONE;
	if (!sh) return;

	switch (act) {
		case CTX_OPEN_LINK_TAB:
			if (app->ctx_link[0] && shell_may_open(sh, app->ctx_link))
				app_tab_new(app, app->ctx_link, tab && tab->is_private, true);
			break;
		case CTX_COPY_LINK:
			if (app->ctx_link[0]) {
				app_clip_set(app, app->ctx_link, strlen(app->ctx_link));
				app_status(app, "Link URL copied");
			}
			break;
		case CTX_OPEN_IMG_TAB:
			if (app->ctx_img[0] && shell_may_open(sh, app->ctx_img))
				app_tab_new(app, app->ctx_img, tab && tab->is_private, true);
			break;
		case CTX_COPY_IMG:
			if (app->ctx_img[0]) {
				app_clip_set(app, app->ctx_img, strlen(app->ctx_img));
				app_status(app, "Image URL copied");
			}
			break;
		case CTX_COPY_SEL: {
			char *s = shell_selection(sh);
			if (s && s[0]) {
				size_t n = strlen(s);
				app_clip_set(app, s, n);
				char msg[64];
				snprintf(msg, sizeof(msg), "Copied %zu chars", n);
				app_status(app, msg);
			}
			free(s);
			break;
		}
		case CTX_PASTE:
			if (app->clipboard && app->clip_len > 0) {
				shell_paste(sh, app->clipboard);
				app->need_paint = true;
			}
			break;
		case CTX_CUT: {
			char *s = shell_cut(sh);
			if (s && s[0]) {
				app_clip_set(app, s, strlen(s));
				app_status(app, "Cut to clipboard");
				app->need_paint = true;
			}
			free(s);
			break;
		}
		case CTX_BACK:
			shell_history(sh, -1);
			app->need_paint = true;
			break;
		case CTX_FORWARD:
			shell_history(sh, 1);
			app->need_paint = true;
			break;
		case CTX_RELOAD:
			shell_reload(sh);
			app->need_paint = true;
			break;
		case CTX_DROP_FILE:
			app_drop_file_at(app, app->ctx_px, app->ctx_py);
			break;
		case CTX_SAVE_LINK:
			if (app->ctx_link[0])
				shell_download_url(sh, app->ctx_link);
			break;
		case CTX_SAVE_IMG:
			if (app->ctx_img[0])
				shell_download_url(sh, app->ctx_img);
			break;
		case CTX_SAVE_PAGE:
			app_save_page_as(app);
			break;
		case CTX_OPEN_LOCAL:
			app_open_local_file(app);
			break;
		case CTX_BOOKMARK:
			app_toggle_bookmark_cur(app);
			break;
		case CTX_DUMP_PAGE: {
			char path[512];
			if (shell_dump(sh, path, sizeof(path)) == 0) {
				char msg[600];
				snprintf(msg, sizeof(msg), "Saved dump: %.230s", path);
				app_status(app, msg);
			}
			break;
		}
	}
	app->need_paint = true;
}

/* ---------------------------------------------------------------------------
 * Input Handling (Mouse + Standardized Keyboard + Bracketed Paste)
 * --------------------------------------------------------------------------- */

static int key_to_soie_mods(const OctEdKey *k) {
	int m = 0;
	if (k->shift) m |= SOIE_MOD_SHIFT;
	if (k->ctrl)  m |= SOIE_MOD_CTRL;
	if (k->alt)   m |= SOIE_MOD_ALT;
	return m;
}

static void app_cycle_img_preset(TSoieApp *app) {
	app->img_preset_idx = (app->img_preset_idx + 1) % IMG_PRESET_COUNT;
	const OctImgSpec *sp = oct_img_find_spec(IMG_PRESETS[app->img_preset_idx]);
	if (sp) {
		app->tr.img_spec = *sp;
		char msg[96];
		snprintf(msg, sizeof(msg), "Image mode: %s", sp->name);
		app_status(app, msg);
		app->need_paint = true;
	}
}

static void app_toggle_text_mode(TSoieApp *app) {
	shell *sh = app_cur_sh(app);
	term_renderer_toggle_text_mode(&app->tr);
	if (sh)
		shell_relayout(sh);
	char msg[128];
	snprintf(msg, sizeof(msg), "Text mode: %s (cell %dx%d)",
		term_text_mode_name(&app->tr), app->tr.cell_px_w, app->tr.cell_px_h);
	app_status(app, msg);
	app->dirty_rect_only = false;
	app->need_paint = true;
}

static void app_cycle_ua_mode(TSoieApp *app) {
	shell *sh = app_cur_sh(app);
	if (oct_str_eq_ci(app->ua_mode, "auto"))
		snprintf(app->ua_mode, sizeof(app->ua_mode), "desktop");
	else if (oct_str_eq_ci(app->ua_mode, "desktop"))
		snprintf(app->ua_mode, sizeof(app->ua_mode), "mobile");
	else if (oct_str_eq_ci(app->ua_mode, "mobile"))
		snprintf(app->ua_mode, sizeof(app->ua_mode), "soie");
	else
		snprintf(app->ua_mode, sizeof(app->ua_mode), "auto");
	setenv("SOIE_UA_MODE", app->ua_mode, 1);
	unsetenv("SOIE_USER_AGENT");
	app_sync_ua_viewport(app);
	char msg[96];
	snprintf(msg, sizeof(msg), "User-Agent: %s (reloading...)", app->ua_mode);
	app_status(app, msg);
	if (sh) shell_reload(sh);
	app->dirty_rect_only = false;
	app->need_paint = true;
}

static void app_handle_overlay_mouse(TSoieApp *app, int col, int row, int btn, bool release) {
	if (release || btn != 0) return;
	int cols = (int)app->term_cols;
	int rows = (int)app->term_rows;

	if (app->overlay == OVERLAY_TABS) {
		int w = cols - 6; if (w > 72) w = 72; if (w < 28) w = cols - 2;
		int h = app->ntabs + 5; if (h > rows - 3) h = rows - 3; if (h < 6) h = 6;
		int x = (cols - w) / 2, y = 1;
		if (col < x || col >= x + w || row < y || row >= y + h) {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return;
		}
		int idx = row - (y + 2);
		if (idx >= 0 && idx < app->ntabs && row < y + h - 2) {
			if (col >= x + w - 5) app_tab_close(app, idx);
			else app_tab_switch(app, idx);
			return;
		}
		if (row == y + h - 2) {
			app->overlay = OVERLAY_NONE;
			int rel = col - (x + 1);
			if (rel < 14)      { app_tab_new(app, SHELL_HOME, false, true); app->focus = FOCUS_URL; }
			else if (rel < 32) { app_tab_new(app, SHELL_HOME, true, true);  app->focus = FOCUS_URL; }
			else if (rel < 44) { app->overlay = OVERLAY_DOWNLOADS; app->overlay_sel = 0; }
			else if (rel < 57) { if (app_cur_sh(app)) shell_go(app_cur_sh(app), "tgs:bookmarks"); }
			else if (rel < 71) { if (app_cur_sh(app)) shell_go(app_cur_sh(app), "tgs:history"); }
			else               { app_open_settings(app); }
			app->need_paint = true;
			return;
		}
	} else if (app->overlay == OVERLAY_DOWNLOADS) {
		int w = cols - 6; if (w > 74) w = 74; if (w < 28) w = cols - 2;
		int n = app->ndls > 0 ? app->ndls : 1;
		int h = n + 4; if (h > rows - 3) h = rows - 3; if (h < 5) h = 5;
		int x = (cols - w) / 2, y = 1;
		if (col < x || col >= x + w || row < y || row >= y + h) {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return;
		}
		int idx = row - (y + 2);
		if (idx >= 0 && idx < app->ndls && col >= x + w - 5) {
			TSoieDownload *d = &app->dls[app->ndls - 1 - idx];
			if (!d->done && !d->cancelled) {
				shell_download_cancel(d->id);
				d->cancelled = true;
				app->need_present = true;
			}
		}
	} else if (app->overlay == OVERLAY_CONTEXT) {
		int w = 32, h = app->ctx_count + 2;
		int x = app->ctx_col, y = app->ctx_row;
		if (x + w > cols) x = cols - w;
		if (y + h > rows - 1) y = rows - 1 - h;
		if (x < 0) x = 0;
		if (y < 1) y = 1;
		if (col < x || col >= x + w || row < y || row >= y + h) {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return;
		}
		int idx = row - (y + 1);
		if (idx >= 0 && idx < app->ctx_count)
			app_exec_context_action(app, app->ctx_items[idx].action);
	}
}

static void app_handle_mouse(TSoieApp *app, const OctEdKey *k) {
	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);
	if (!sh) return;

	int col = k->mouse_col - 1;
	int row = k->mouse_row - 1;
	int mods = key_to_soie_mods(k);
	int base_btn = k->mouse_btn & 3;
	size_t prows = app_page_rows(app);

	app->mouse_col = col;
	app->mouse_row = row;
	app->mouse_visible = true;

	/* Mouse wheel */
	if (k->mouse_btn == 64 && !k->mouse_release) {
		shell_scroll(sh, -(app->tr.cell_px_h * 3));
		app->need_paint = true;
		return;
	}
	if (k->mouse_btn == 65 && !k->mouse_release) {
		shell_scroll(sh, +(app->tr.cell_px_h * 3));
		app->need_paint = true;
		return;
	}

	/* Motion events: drag-selection or real-time hover pointer */
	if (k->mouse_motion) {
		if (app->overlay != OVERLAY_NONE)
			return;
		if (row >= 1 && (size_t)row < 1 + prows) {
			int px = col * app->tr.cell_px_w + app->tr.cell_px_w / 2;
			int py = (row - 1) * app->tr.cell_px_h + app->tr.cell_px_h / 2;
			if (app->mouse_dragging) {
				if (shell_select_to(sh, px, py))
					app->need_paint = true;
			} else {
				char prev_u[512];
				snprintf(prev_u, sizeof(prev_u), "%s", app->hover_url);
				int cur = shell_hover(sh, px, py, app->hover_url, sizeof(app->hover_url));
				if (cur != app->hover_cursor || strcmp(prev_u, app->hover_url) != 0) {
					app->hover_cursor = cur;
				}
				app->need_present = true;
			}
		} else {
			if (app->hover_url[0]) {
				app->hover_url[0] = '\0';
				app->hover_cursor = SHELL_ARROW;
				app->need_present = true;
			}
		}
		return;
	}

	/* Click on top chrome bar */
	if (row == 0 && !k->mouse_release && base_btn == 0) {
		app->mouse_dragging = false;
		if (col >= 0 && col <= 2) {
			app->overlay = OVERLAY_NONE;
			shell_history(sh, -1);
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			return;
		}
		if (col >= 4 && col <= 6) {
			app->overlay = OVERLAY_NONE;
			shell_history(sh, 1);
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			return;
		}
		if (col >= 8 && col <= 10) {
			app->overlay = OVERLAY_NONE;
			shell_reload(sh);
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			return;
		}
		if (col >= app->tab_pill_x && col < app->tab_pill_x + app->tab_pill_w) {
			app->overlay = (app->overlay == OVERLAY_TABS) ? OVERLAY_NONE : OVERLAY_TABS;
			app->overlay_sel = app->active_tab;
			app->need_paint = true;
			return;
		}
		if (app->star_w > 0 && col >= app->star_x && col < app->star_x + app->star_w) {
			app->overlay = OVERLAY_NONE;
			app_toggle_bookmark_cur(app);
			return;
		}
		if (col >= app->tab_pill_x + app->tab_pill_w + 1) {
			app->overlay = OVERLAY_NONE;
			bool was_url = (app->focus == FOCUS_URL);
			app->focus = FOCUS_URL;
			if (!was_url) {
				const char *cur_url = sh ? shell_url(sh) : (tab ? tab->url : "");
				if (cur_url && cur_url[0])
					oct_ed_doc_set_text(&app->url_bar.doc, cur_url, strlen(cur_url));
			}
			/* Move cursor to the end of the URL on mouse click */
			app->url_bar.doc.has_sel = false;
			OctEdKey endk;
			memset(&endk, 0, sizeof(endk));
			endk.kind = OCT_KEY_END;
			oct_ed_widget_handle_key(&app->url_bar, &endk);
			app_refresh_url_sugs(app);
			app->need_present = true;
			return;
		}
	}

	/* Click on URL autocomplete dropdown row */
	if (app->focus == FOCUS_URL && app->overlay == OVERLAY_NONE &&
	    app->url_nsug > 0 && !k->mouse_release && base_btn == 0 &&
	    row >= 1 && row <= app->url_nsug &&
	    col >= app->url_bar_x && col < app->url_bar_x + app->url_bar_w + 3) {
		const TgsUrlSug *s = &app->url_sugs[row - 1];
		if (s->url[0] && sh) {
			shell_go(sh, s->url);
			app->focus = FOCUS_PAGE;
			app->url_nsug = 0;
			app->url_sug_sel = -1;
			app->need_paint = true;
			app->need_present = true;
			return;
		}
	}

	if (app->overlay != OVERLAY_NONE) {
		app_handle_overlay_mouse(app, col, row, base_btn, k->mouse_release);
		return;
	}

	/* Page area mouse clicks */
	if (row >= 1 && (size_t)row < 1 + prows) {
		int px = col * app->tr.cell_px_w + app->tr.cell_px_w / 2;
		int py = (row - 1) * app->tr.cell_px_h + app->tr.cell_px_h / 2;

		if (k->mouse_release) {
			app->mouse_dragging = false;
			shell_release(sh, px, py, mods);
			app->need_paint = true;
			return;
		}

		if (base_btn == 1) {
			/* Middle-click: open link in new tab */
			char link[2048] = {0}, img[2048] = {0};
			shell_hit(sh, px, py, link, img, sizeof(link));
			if (link[0] && shell_may_open(sh, link)) {
				app_tab_new(app, link, tab && tab->is_private, false);
				app_status(app, "Opened link in background tab");
			}
			return;
		}

		if (base_btn == 2) {
			/* Right-click: context menu */
			app->mouse_dragging = false;
			if (!(mods & 1) && sh && shell_context_menu(sh, px, py, mods)) {
				app->need_paint = true;
				return;
			}
			app_open_context_menu(app, col, row, px, py);
			return;
		}

		if (base_btn == 0) {
			app->focus = FOCUS_PAGE;
			app->tab_focus_ring = false;
			long long tnow = now_ms();
			if (tnow - app->last_click_ms < 420 &&
			    abs(col - app->last_click_col) <= 1 &&
			    abs(row - app->last_click_row) <= 1) {
				app->click_streak = (app->click_streak % 3) + 1;
			} else {
				app->click_streak = 1;
			}
			app->last_click_ms = tnow;
			app->last_click_col = col;
			app->last_click_row = row;

			shell_hover(sh, px, py, app->hover_url, sizeof(app->hover_url));
			shell_click(sh, px, py, mods);
			int unit = (app->click_streak == 2) ? SOIE_SELECT_WORD
			         : (app->click_streak >= 3) ? SOIE_SELECT_BLOCK
			         : SOIE_SELECT_CHAR;
			shell_select_start(sh, px, py, unit);
			app->mouse_dragging = true;
			app->need_paint = true;
		}
	}
}

static void app_cycle_ime(TSoieApp *app) {
	OctEdLayout next = (OctEdLayout)((app->url_bar.layout + 1) % OCT_ED_LAYOUT_COUNT);
	app->url_bar.layout = next;
	app->find_bar.layout = next;
	char msg[64];
	snprintf(msg, sizeof(msg), "Keyboard IME: %s", oct_ed_layout_name(next));
	app_status(app, msg);
}

static void app_exec_cmd(TSoieApp *app, TgsCmdId cmd) {
	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);

	switch (cmd) {
		case CMD_HELP:
			if (app->overlay == OVERLAY_HELP) {
				app->overlay = OVERLAY_NONE;
				app->need_paint = true;
			} else {
				app->overlay = OVERLAY_HELP;
				app->overlay_sel = 0;
				app->help_scroll = 0;
				app->need_present = true;
			}
			break;
		case CMD_URL_BAR:
			app->overlay = OVERLAY_NONE;
			app->focus = FOCUS_URL;
			{
				const char *cur_url = (sh && shell_url(sh) && shell_url(sh)[0])
					? shell_url(sh) : (tab ? tab->url : "");
				if (cur_url && cur_url[0]) {
					oct_ed_doc_set_text(&app->url_bar.doc, cur_url, strlen(cur_url));
					app->url_bar.doc.sel_anchor.para = 0;
					app->url_bar.doc.sel_anchor.off = 0;
					app->url_bar.doc.has_sel = true;
				}
			}
			app_refresh_url_sugs(app);
			app->need_present = true;
			break;
		case CMD_NEW_TAB:
			app->overlay = OVERLAY_NONE;
			app_tab_new(app, SHELL_HOME, false, true);
			app->focus = FOCUS_URL;
			oct_ed_doc_set_text(&app->url_bar.doc, "", 0);
			app_refresh_url_sugs(app);
			break;
		case CMD_CLOSE_TAB:
			app->overlay = OVERLAY_NONE;
			app_tab_close(app, app->active_tab);
			break;
		case CMD_REOPEN_TAB:
			app->overlay = OVERLAY_NONE;
			app_reopen_closed_tab(app);
			break;
		case CMD_PRIVATE_TAB:
			app->overlay = OVERLAY_NONE;
			app_tab_new(app, SHELL_HOME, true, true);
			app->focus = FOCUS_URL;
			app_status(app, "Opened Private Tab");
			break;
		case CMD_TAB_SWITCHER:
			if (app->overlay == OVERLAY_TABS) {
				app->overlay = OVERLAY_NONE;
				app->need_paint = true;
			} else {
				app->overlay = OVERLAY_TABS;
				app->overlay_sel = app->active_tab;
				app->need_present = true;
			}
			break;
		case CMD_NEXT_TAB:
			if (app->ntabs > 1)
				app_tab_switch(app, (app->active_tab + 1) % app->ntabs);
			break;
		case CMD_PREV_TAB:
			if (app->ntabs > 1)
				app_tab_switch(app, (app->active_tab - 1 + app->ntabs) % app->ntabs);
			break;
		case CMD_BACK:
			if (sh) shell_history(sh, -1);
			app->need_paint = true;
			break;
		case CMD_FORWARD:
			if (sh) shell_history(sh, 1);
			app->need_paint = true;
			break;
		case CMD_RELOAD:
			if (sh) shell_reload(sh);
			app_status(app, "Reloading...");
			app->need_paint = true;
			break;
		case CMD_FIND:
			app->overlay = OVERLAY_NONE;
			app->focus = FOCUS_FIND;
			app->need_present = true;
			break;
		case CMD_DOWNLOADS:
			if (app->overlay == OVERLAY_DOWNLOADS) {
				app->overlay = OVERLAY_NONE;
				app->need_paint = true;
			} else {
				app->overlay = OVERLAY_DOWNLOADS;
				app->overlay_sel = 0;
				app->need_present = true;
			}
			break;
		case CMD_HISTORY:
			app->overlay = OVERLAY_NONE;
			if (sh) shell_go(sh, "tgs:history");
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			break;
		case CMD_BOOKMARKS:
			app->overlay = OVERLAY_NONE;
			if (sh) shell_go(sh, "tgs:bookmarks");
			app->focus = FOCUS_PAGE;
			app->need_paint = true;
			break;
		case CMD_TOGGLE_BOOKMARK:
			app_toggle_bookmark_cur(app);
			break;
		case CMD_SETTINGS:
			app->overlay = OVERLAY_NONE;
			app_open_settings(app);
			break;
		case CMD_OPEN_FILE:
			app->overlay = OVERLAY_NONE;
			app_open_local_file(app);
			break;
		case CMD_SAVE_PAGE:
			app->overlay = OVERLAY_NONE;
			app_save_page_as(app);
			break;
		case CMD_CONTEXT_MENU: {
			int c, r, px, py;
			app_current_target_pos(app, &c, &r, &px, &py);
			if (sh && shell_context_menu(sh, px, py, 0)) {
				app->need_paint = true;
				break;
			}
			app_open_context_menu(app, c, r, px, py);
			break;
		}
		case CMD_DROP_FILE: {
			int px, py;
			app_current_target_pos(app, NULL, NULL, &px, &py);
			app_drop_file_at(app, px, py);
			break;
		}
		case CMD_CYCLE_IME:
			app_cycle_ime(app);
			break;
		case CMD_TOGGLE_TEXT_MODE:
			app_toggle_text_mode(app);
			break;
		case CMD_CYCLE_IMG_SPEC:
			app_cycle_img_preset(app);
			break;
		case CMD_CYCLE_GLYPH: {
			OctGlyphMode gm = term_renderer_cycle_glyph_mode(&app->tr);
			size_t sw = 2, sh = 4;
			oct_glyph_subdims(gm, &sw, &sh);
			char msg[64];
			snprintf(msg, sizeof(msg), "Glyph mode: %s (%zux%zu)",
				oct_glyph_mode_name(gm), sw, sh);
			app_status(app, msg);
			app->dirty_rect_only = false;
			app->need_paint = true;
			break;
		}
		case CMD_CYCLE_UA:
			app_cycle_ua_mode(app);
			break;
		case CMD_TOGGLE_DARK:
			app->dark_mode = !app->dark_mode;
			for (int i = 0; i < app->ntabs; i++)
				if (app->tabs[i].sh) shell_dark(app->tabs[i].sh, app->dark_mode ? 1 : 0);
			app_status(app, app->dark_mode ? "Theme: Dark" : "Theme: Light");
			app->need_paint = true;
			break;
		case CMD_TOGGLE_PINCH:
			app->pinch_zoom_mode = !app->pinch_zoom_mode;
			app->base_cols = app->term_cols;
			if (sh) shell_zoom(sh, app_effective_zoom(app));
			app_status(app, app->pinch_zoom_mode ? "Pinch mode: Lock-Width HiDPI" : "Pinch mode: Pinch-Zoom");
			app->need_paint = true;
			break;
		case CMD_TOGGLE_SHAPING:
			app->tr.shape_dumb_term = !app->tr.shape_dumb_term;
			app_status(app, app->tr.shape_dumb_term ? "Dumb-TTY Shaping: ON" : "Dumb-TTY Shaping: OFF (Native BiDi)");
			app->need_paint = true;
			break;
		case CMD_QUIT:
			app->running = false;
			break;
		default:
			break;
	}
}

static void app_handle_leader_key(TSoieApp *app, const OctEdKey *k) {
	app->leader_active = false;
	app->need_present = true;

	if (k->kind == OCT_KEY_ESC ||
	    (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'g')) {
		app_status(app, "");
		return;
	}
	if (k->kind == OCT_KEY_F1) {
		app_exec_cmd(app, CMD_HELP);
		return;
	}
	unsigned char ch = oct_ed_key_latin_char(k);
	if (ch >= '1' && ch <= '9') {
		int idx = ch - '1';
		if (idx < app->ntabs) app_tab_switch(app, idx);
		return;
	}
	if (ch == '>') { app_exec_cmd(app, CMD_NEXT_TAB); return; }
	if (ch == '<') { app_exec_cmd(app, CMD_PREV_TAB); return; }
	if (ch == 'y') { app_exec_cmd(app, CMD_TOGGLE_TEXT_MODE); return; }
	if (ch == 'c') { app_exec_cmd(app, CMD_CYCLE_IMG_SPEC); return; }
	if (ch == '/') { app_exec_cmd(app, CMD_HELP); return; }

	/* Exact match first (distinguishes uppercase render toggles T/R/U/D/P/S) */
	for (int i = 0; i < TGS_CMD_COUNT; i++) {
		if (TGS_COMMANDS[i].leader == ch) {
			app_exec_cmd(app, TGS_COMMANDS[i].id);
			return;
		}
	}
	/* Case-insensitive fallback for lowercase-only commands */
	unsigned char lo = (unsigned char)tolower(ch);
	for (int i = 0; i < TGS_CMD_COUNT; i++) {
		if (TGS_COMMANDS[i].leader == lo) {
			app_exec_cmd(app, TGS_COMMANDS[i].id);
			return;
		}
	}
	app_status(app, "Unknown Ctrl+G command (press F1 or Ctrl+G ? for Help)");
}

static bool app_handle_overlay_key(TSoieApp *app, const OctEdKey *k) {
	if (app->overlay == OVERLAY_NONE)
		return false;

	if (k->kind == OCT_KEY_ESC) {
		app->overlay = OVERLAY_NONE;
		app->need_paint = true;
		return true;
	}

	unsigned char lc = oct_ed_key_latin_char(k);

	if (app->overlay == OVERLAY_HELP) {
		if (k->kind == OCT_KEY_F1 || (k->kind == OCT_KEY_UTF8 && (lc == 'q' || lc == '?'))) {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return true;
		}
		if (k->kind == OCT_KEY_UP || (k->kind == OCT_KEY_UTF8 && lc == 'k')) {
			if (app->overlay_sel > 0) app->overlay_sel--;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_DOWN || (k->kind == OCT_KEY_UTF8 && lc == 'j')) {
			if (app->overlay_sel + 1 < TGS_CMD_COUNT) app->overlay_sel++;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_PGUP) {
			app->overlay_sel -= 8;
			if (app->overlay_sel < 0) app->overlay_sel = 0;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_PGDN) {
			app->overlay_sel += 8;
			if (app->overlay_sel >= TGS_CMD_COUNT) app->overlay_sel = TGS_CMD_COUNT - 1;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_HOME) {
			app->overlay_sel = 0;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_END) {
			app->overlay_sel = TGS_CMD_COUNT - 1;
			app->need_present = true;
			return true;
		}
		if (k->kind == OCT_KEY_ENTER && app->overlay_sel >= 0 && app->overlay_sel < TGS_CMD_COUNT) {
			TgsCmdId id = TGS_COMMANDS[app->overlay_sel].id;
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			if (id != CMD_HELP)
				app_exec_cmd(app, id);
			return true;
		}
		return true;
	}

	if (app->overlay == OVERLAY_TABS) {
		if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'e') || k->kind == OCT_KEY_F4) {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return true;
		}
		if (k->kind == OCT_KEY_UP && app->overlay_sel > 0) {
			app->overlay_sel--; app->need_present = true; return true;
		}
		if (k->kind == OCT_KEY_DOWN && app->overlay_sel + 1 < app->ntabs) {
			app->overlay_sel++; app->need_present = true; return true;
		}
		if (k->kind == OCT_KEY_ENTER) {
			app_tab_switch(app, app->overlay_sel);
			return true;
		}
		if (k->kind == OCT_KEY_DELETE ||
		    (k->kind == OCT_KEY_UTF8 && (lc == 'x' || lc == 'd'))) {
			app_tab_close(app, app->overlay_sel);
			return true;
		}
		if (k->kind == OCT_KEY_UTF8 && lc) {
			if (lc >= '1' && lc <= '9') {
				int idx = lc - '1';
				if (idx < app->ntabs) app_tab_switch(app, idx);
				return true;
			}
			if (lc == '+' || lc == 'n') {
				app->overlay = OVERLAY_NONE;
				app_tab_new(app, SHELL_HOME, false, true);
				app->focus = FOCUS_URL;
				app_refresh_url_sugs(app);
				return true;
			}
			if (lc == 'u' || lc == 'U') {
				app->overlay = OVERLAY_NONE;
				app_reopen_closed_tab(app);
				return true;
			}
		}
		return false; /* let Ctrl+T / Ctrl+D / Ctrl+Q pass through */
	}

	if (app->overlay == OVERLAY_DOWNLOADS) {
		if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'd') {
			app->overlay = OVERLAY_NONE;
			app->need_paint = true;
			return true;
		}
		if (k->kind == OCT_KEY_UP && app->overlay_sel > 0) {
			app->overlay_sel--; app->need_present = true; return true;
		}
		if (k->kind == OCT_KEY_DOWN && app->overlay_sel + 1 < app->ndls) {
			app->overlay_sel++; app->need_present = true; return true;
		}
		if ((k->kind == OCT_KEY_DELETE ||
		    (k->kind == OCT_KEY_UTF8 && lc == 'x')) &&
		    app->ndls > 0 && app->overlay_sel < app->ndls) {
			TSoieDownload *d = &app->dls[app->ndls - 1 - app->overlay_sel];
			if (!d->done && !d->cancelled) {
				shell_download_cancel(d->id);
				d->cancelled = true;
				app->need_present = true;
			}
			return true;
		}
		return true;
	}

	if (app->overlay == OVERLAY_CONTEXT) {
		if (k->kind == OCT_KEY_UP && app->overlay_sel > 0) {
			app->overlay_sel--; app->need_present = true; return true;
		}
		if (k->kind == OCT_KEY_DOWN && app->overlay_sel + 1 < app->ctx_count) {
			app->overlay_sel++; app->need_present = true; return true;
		}
		if (k->kind == OCT_KEY_ENTER && app->overlay_sel >= 0 && app->overlay_sel < app->ctx_count) {
			app_exec_context_action(app, app->ctx_items[app->overlay_sel].action);
			return true;
		}
		app->overlay = OVERLAY_NONE;
		app->need_paint = true;
		return true;
	}
	return false;
}

static void app_apply_pasted_text(TSoieApp *app, const char *txt, size_t len) {
	if (!txt || len == 0) return;
	app_clip_set(app, txt, len);
	shell *sh = app_cur_sh(app);

	if (app->focus == FOCUS_URL) {
		oct_ed_doc_insert(&app->url_bar.doc, txt, len, true);
		app->need_present = true;
	} else if (app->focus == FOCUS_FIND) {
		oct_ed_doc_insert(&app->find_bar.doc, txt, len, true);
		app->need_present = true;
	} else if (sh && shell_field(sh)) {
		char *z = (char *)malloc(len + 1);
		if (z) {
			memcpy(z, txt, len);
			z[len] = '\0';
			shell_paste(sh, z);
			free(z);
			app->need_paint = true;
		}
	}
}

static void app_handle_key(TSoieApp *app, const OctEdKey *k) {
	if (k->kind == OCT_KEY_NONE)
		return;

	/* Handle Bracketed Paste (\x1b[200~ ... \x1b[201~) across OS/Termux clipboard */
	if (k->kind == OCT_KEY_PASTE_START) {
		app->in_paste = true;
		oct_buf_reset(&app->paste_buf);
		return;
	}
	if (k->kind == OCT_KEY_PASTE_END) {
		app->in_paste = false;
		if (app->paste_buf.len > 0) {
			app_apply_pasted_text(app, (const char *)app->paste_buf.data, app->paste_buf.len);
			oct_buf_reset(&app->paste_buf);
		}
		return;
	}
	if (app->in_paste) {
		if (k->kind == OCT_KEY_UTF8 && k->utf8_len > 0)
			oct_buf_append(&app->paste_buf, k->utf8, (size_t)k->utf8_len);
		else if (k->kind == OCT_KEY_ENTER)
			oct_buf_push_u8(&app->paste_buf, '\n');
		else if (k->kind == OCT_KEY_TAB)
			oct_buf_push_u8(&app->paste_buf, '\t');
		return;
	}

	if (k->kind == OCT_KEY_MOUSE) {
		app->leader_active = false;
		app_handle_mouse(app, k);
		return;
	}

	/* Hide hover pointer highlight on keyboard activity */
	app->mouse_visible = false;

	/* Universal TTY-safe Leader Key (Ctrl+G): works in Linux TTY, SSH, tmux, Termux */
	if (app->leader_active) {
		app_handle_leader_key(app, k);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'g') {
		app->leader_active = true;
		app->need_present = true;
		return;
	}

	if (app_handle_overlay_key(app, k))
		return;

	shell *sh = app_cur_sh(app);
	TSoieTab *tab = app_cur_tab(app);

	/* --- Universal Help / Command Palette (F1) --- */
	if (k->kind == OCT_KEY_F1) {
		app_exec_cmd(app, CMD_HELP);
		return;
	}

	/* --- Safe Special Engine / Render Toggles (Alt+Shift+<Key> + F-key + Ctrl+G fallbacks) --- */
	if ((k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'T' || k->ch == 't')) ||
	    k->kind == OCT_KEY_F9) {
		app_exec_cmd(app, CMD_TOGGLE_TEXT_MODE);
		return;
	}
	if ((k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'R' || k->ch == 'r')) ||
	    k->kind == OCT_KEY_F8) {
		app_exec_cmd(app, CMD_CYCLE_IMG_SPEC);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'G' || k->ch == 'g')) {
		app_exec_cmd(app, CMD_CYCLE_GLYPH);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'U' || k->ch == 'u')) {
		app_exec_cmd(app, CMD_CYCLE_UA);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'D' || k->ch == 'd')) {
		app_exec_cmd(app, CMD_TOGGLE_DARK);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'P' || k->ch == 'p')) {
		app_exec_cmd(app, CMD_TOGGLE_PINCH);
		return;
	}
	if ((k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'S' || k->ch == 's')) ||
	    k->kind == OCT_KEY_F10) {
		app_exec_cmd(app, CMD_TOGGLE_SHAPING);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'N' || k->ch == 'n')) {
		app_exec_cmd(app, CMD_PRIVATE_TAB);
		return;
	}
	if ((k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'M' || k->ch == 'm')) ||
	    k->kind == OCT_KEY_F7) {
		app_exec_cmd(app, CMD_CONTEXT_MENU);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'F' || k->ch == 'f')) {
		app_exec_cmd(app, CMD_DROP_FILE);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && k->shift && (k->ch == 'B' || k->ch == 'b')) {
		app_exec_cmd(app, CMD_TOGGLE_BOOKMARK);
		return;
	}

	/* --- Universal Standard Browser Shortcuts (Ctrl / Alt / Function Keys) --- */
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'q') {
		app_exec_cmd(app, CMD_QUIT);
		return;
	}
	if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'l') || k->kind == OCT_KEY_F6) {
		app_exec_cmd(app, CMD_URL_BAR);
		return;
	}
	if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 't' && k->shift) ||
	    (k->kind == OCT_KEY_ALT_CHAR && !k->shift && k->ch == 'u')) {
		app_exec_cmd(app, CMD_REOPEN_TAB);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 't') {
		app_exec_cmd(app, CMD_NEW_TAB);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'w') {
		app_exec_cmd(app, CMD_CLOSE_TAB);
		return;
	}
	if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'e') || k->kind == OCT_KEY_F4) {
		app_exec_cmd(app, CMD_TAB_SWITCHER);
		return;
	}
	if (((k->kind == OCT_KEY_TAB && (k->ctrl || k->alt)) && !k->shift) ||
	    (k->kind == OCT_KEY_PGDN && k->ctrl)) {
		app_exec_cmd(app, CMD_NEXT_TAB);
		return;
	}
	if (((k->kind == OCT_KEY_TAB && (k->ctrl || k->alt)) && k->shift) ||
	    (k->kind == OCT_KEY_PGUP && k->ctrl)) {
		app_exec_cmd(app, CMD_PREV_TAB);
		return;
	}
	if (k->kind == OCT_KEY_ALT_CHAR && !k->shift && k->ch >= '1' && k->ch <= '9') {
		int idx = k->ch - '1';
		if (idx < app->ntabs) app_tab_switch(app, idx);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'd') {
		app_exec_cmd(app, CMD_DOWNLOADS);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'f') {
		app_exec_cmd(app, CMD_FIND);
		return;
	}
	if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'r') || k->kind == OCT_KEY_F5) {
		app_exec_cmd(app, CMD_RELOAD);
		return;
	}
	if (k->kind == OCT_KEY_F12) {
		app_exec_cmd(app, CMD_SETTINGS);
		return;
	}
	if ((k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'h') ||
	    (k->kind == OCT_KEY_ALT_CHAR && !k->shift && (k->ch == 'h' || k->ch == 'H'))) {
		app_exec_cmd(app, CMD_HISTORY);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'k') {
		app_exec_cmd(app, CMD_BOOKMARKS);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'o') {
		app_exec_cmd(app, CMD_OPEN_FILE);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 's') {
		app_exec_cmd(app, CMD_SAVE_PAGE);
		return;
	}
	if ((k->kind == OCT_KEY_LEFT && k->alt) ||
	    (app->focus == FOCUS_PAGE && !(sh && shell_field(sh)) && k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'b')) {
		app_exec_cmd(app, CMD_BACK);
		return;
	}
	if ((k->kind == OCT_KEY_RIGHT && k->alt) ||
	    (app->focus == FOCUS_PAGE && !(sh && shell_field(sh)) && k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'n')) {
		app_exec_cmd(app, CMD_FORWARD);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_SPACE || k->kind == OCT_KEY_F2) {
		app_exec_cmd(app, CMD_CYCLE_IME);
		return;
	}

	/* --- URL Bar Focus --- */
	if (app->focus == FOCUS_URL) {
		if (k->kind == OCT_KEY_ESC) {
			app->focus = FOCUS_PAGE;
			app->url_nsug = 0;
			app->url_sug_sel = -1;
			app_sync_url_bar(app);
			app->need_paint = true;
			app->need_present = true;
			return;
		}
		if (k->kind == OCT_KEY_DOWN && app->url_nsug > 0) {
			app->url_sug_sel = (app->url_sug_sel + 1) % app->url_nsug;
			app->need_present = true;
			return;
		}
		if (k->kind == OCT_KEY_UP && app->url_nsug > 0) {
			app->url_sug_sel = (app->url_sug_sel <= 0) ? (app->url_nsug - 1) : (app->url_sug_sel - 1);
			app->need_present = true;
			return;
		}
		if (k->kind == OCT_KEY_ENTER && app->url_sug_sel >= 0 && app->url_sug_sel < app->url_nsug) {
			const char *su = app->url_sugs[app->url_sug_sel].url;
			if (su[0] && sh) {
				shell_go(sh, su);
				app->focus = FOCUS_PAGE;
				app->url_nsug = 0;
				app->url_sug_sel = -1;
				app->need_paint = true;
				app->need_present = true;
				return;
			}
		}
		if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'v' && app->clipboard && app->clip_len > 0) {
			oct_ed_doc_insert(&app->url_bar.doc, app->clipboard, app->clip_len, true);
			app_refresh_url_sugs(app);
			app->need_present = true;
			return;
		}
		oct_ed_widget_handle_key(&app->url_bar, k);
		if (k->kind == OCT_KEY_CTRL_CHAR && (k->ch == 'c' || k->ch == 'x') &&
		    app->url_bar.doc.clipboard && app->url_bar.doc.clip_len > 0) {
			app_clip_set(app, app->url_bar.doc.clipboard, app->url_bar.doc.clip_len);
		}
		if (app->url_bar.submitted) {
			app->url_bar.submitted = false;
			app->url_nsug = 0;
			app->url_sug_sel = -1;
			size_t ulen = 0;
			char *typed = oct_ed_doc_get_text(&app->url_bar.doc, &ulen);
			if (typed && typed[0] && sh) {
				char resolved[4096];
				resolve_local_or_url(typed, resolved, sizeof(resolved));
				if (!strncasecmp(resolved, "about:settings", 14)) {
					app_open_settings(app);
				} else if (!strncasecmp(resolved, "about:help", 10)) {
					shell_go(sh, "tgs:help");
					app->focus = FOCUS_PAGE;
					app->need_paint = true;
				} else {
					shell_go(sh, resolved);
					app->focus = FOCUS_PAGE;
					app->need_paint = true;
				}
			}
			free(typed);
		} else {
			app_refresh_url_sugs(app);
		}
		app->need_present = true;
		return;
	}

	/* --- Find Bar Focus --- */
	if (app->focus == FOCUS_FIND) {
		if (k->kind == OCT_KEY_ESC) {
			app->focus = FOCUS_PAGE;
			if (sh && tab) {
				shell_find(sh, NULL, 0, &tab->find_cur);
				tab->find_total = 0;
				tab->find_cur = 0;
			}
			app->need_paint = true;
			return;
		}
		int dir = 1;
		if (k->kind == OCT_KEY_F3 || (k->kind == OCT_KEY_ENTER && k->shift)) {
			dir = -1;
		} else {
			if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'v' && app->clipboard && app->clip_len > 0) {
				oct_ed_doc_insert(&app->find_bar.doc, app->clipboard, app->clip_len, true);
			} else {
				oct_ed_widget_handle_key(&app->find_bar, k);
			}
		}
		size_t qlen = 0;
		char *q = oct_ed_doc_get_text(&app->find_bar.doc, &qlen);
		if (q && sh && tab) {
			app->find_bar.submitted = false;
			tab->find_total = shell_find(sh, q, dir, &tab->find_cur);
			app->need_paint = true;
		}
		free(q);
		app->need_present = true;
		return;
	}

	if (!sh) return;

	/* --- Standard Clipboard & Selection Shortcuts on Page / Form Fields --- */
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'c') {
		char *sel = shell_selection(sh);
		if (sel && sel[0]) {
			size_t n = strlen(sel);
			app_clip_set(app, sel, n);
			char msg[64];
			snprintf(msg, sizeof(msg), "Copied %zu chars (OSC 52 + clipboard)", n);
			app_status(app, msg);
		} else {
			app_status(app, "Nothing selected (drag mouse or Ctrl+A to select)");
		}
		free(sel);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'x') {
		char *sel = shell_cut(sh);
		if (sel && sel[0]) {
			size_t n = strlen(sel);
			app_clip_set(app, sel, n);
			char msg[64];
			snprintf(msg, sizeof(msg), "Cut %zu chars", n);
			app_status(app, msg);
			app->need_paint = true;
		}
		free(sel);
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'v') {
		if (app->clipboard && app->clip_len > 0) {
			if (shell_paste(sh, app->clipboard)) {
				app->need_paint = true;
			} else {
				app_status(app, "Focus an input field to paste");
			}
		} else {
			app_status(app, "Clipboard is empty");
		}
		return;
	}
	if (k->kind == OCT_KEY_CTRL_CHAR && k->ch == 'a') {
		if (shell_field(sh) != NULL) {
			shell_key(sh, "a", "", SOIE_MOD_CTRL);
			app->need_paint = true;
			return;
		}
		shell_select_all(sh);
		app_status(app, "Selected all (Ctrl+C to copy, Esc to clear)");
		app->need_paint = true;
		return;
	}

	/* --- Tab / Shift+Tab Page Focus Navigation --- */
	if (k->kind == OCT_KEY_TAB && !k->ctrl && !k->alt) {
		if (shell_tab_focus(sh, k->shift ? -1 : 1)) {
			app->tab_focus_ring = true;
			app->need_paint = true;
			return;
		}
	}

	int mods = key_to_soie_mods(k);
	bool has_field = (shell_field(sh) != NULL);

	if (has_field) {
		if (k->kind == OCT_KEY_ESC) {
			app->tab_focus_ring = false;
			shell_blur(sh);
			app->need_paint = true;
			return;
		}
		if (k->kind == OCT_KEY_CTRL_SPACE || k->kind == OCT_KEY_F2) {
			app->url_bar.layout = (OctEdLayout)((app->url_bar.layout + 1) % OCT_ED_LAYOUT_COUNT);
			char msg[64];
			snprintf(msg, sizeof(msg), "Page IME: %s", oct_ed_layout_name(app->url_bar.layout));
			app_status(app, msg);
			return;
		}
		if (k->kind == OCT_KEY_UTF8) {
			char mapped[16];
			int mlen = 0;
			if (k->utf8_len == 1 && (unsigned char)k->utf8[0] < 0x80u) {
				mlen = oct_ed_map_ascii_to_layout(app->url_bar.layout, (unsigned char)k->utf8[0], mapped);
			} else {
				memcpy(mapped, k->utf8, (size_t)k->utf8_len);
				mlen = k->utf8_len;
				mapped[mlen] = '\0';
			}
			shell_key(sh, mapped, mapped, mods);
			shell_key_up(sh, mapped, mods);
			app->need_paint = true;
			return;
		}
		if (k->kind == OCT_KEY_BACKSPACE) { shell_key(sh, "Backspace", "", mods); shell_key_up(sh, "Backspace", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_DELETE)    { shell_key(sh, "Delete", "", mods); shell_key_up(sh, "Delete", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_ENTER)     { shell_key(sh, "Enter", "\n", mods); shell_key_up(sh, "Enter", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_LEFT)      { shell_key(sh, "ArrowLeft", "", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_RIGHT)     { shell_key(sh, "ArrowRight", "", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_UP)        { shell_key(sh, "ArrowUp", "", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_DOWN)      { shell_key(sh, "ArrowDown", "", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_HOME)      { shell_key(sh, "Home", "", mods); app->need_paint = true; return; }
		if (k->kind == OCT_KEY_END)       { shell_key(sh, "End", "", mods); app->need_paint = true; return; }
	}

	if (k->kind == OCT_KEY_ESC) {
		if (shell_select_clear(sh)) {
			app_status(app, "");
			app->need_paint = true;
		} else {
			app->tab_focus_ring = false;
			shell_key(sh, "Escape", "", mods);
			shell_key_up(sh, "Escape", mods);
			shell_blur(sh);
			app->need_paint = true;
		}
		return;
	}

	int step = app->tr.cell_px_h * 4;
	int page_step = (int)app_page_rows(app) * app->tr.cell_px_h * 4 / 5;
	switch (k->kind) {
		case OCT_KEY_UP:   shell_scroll(sh, -step); app->need_paint = true; break;
		case OCT_KEY_DOWN: shell_scroll(sh, +step); app->need_paint = true; break;
		case OCT_KEY_PGUP: shell_scroll(sh, -page_step); app->need_paint = true; break;
		case OCT_KEY_PGDN: shell_scroll(sh, +page_step); app->need_paint = true; break;
		case OCT_KEY_HOME: shell_scroll_to(sh, 0); app->need_paint = true; break;
		case OCT_KEY_END: {
			int sc = 0, ph = 0, vh = 0;
			shell_view(sh, &sc, &ph, &vh);
			shell_scroll_to(sh, ph);
			app->need_paint = true;
			break;
		}
		case OCT_KEY_ENTER:
			shell_key(sh, "Enter", "", mods);
			app->need_paint = true;
			break;
		case OCT_KEY_BACKSPACE:
			shell_history(sh, -1);
			app->need_paint = true;
			break;
		case OCT_KEY_UTF8: {
			/* Normalize FA/AR/RU physical keys so page shortcuts work under any OS layout */
			char ch = (char)oct_ed_key_latin_char(k);
			if (ch) {
				if (ch == '?') { app_exec_cmd(app, CMD_HELP); }
				else if (ch == '/') { app->focus = FOCUS_FIND; app->need_present = true; }
				else if (ch == ' ') {
					if (!(shell_has_focus(sh) && shell_key(sh, " ", " ", mods) == 1))
						shell_scroll(sh, +page_step);
					app->need_paint = true;
				}
				else if (ch == 'j') { shell_scroll(sh, +step); app->need_paint = true; }
				else if (ch == 'k') { shell_scroll(sh, -step); app->need_paint = true; }
				else if (ch == 'g') { shell_scroll_to(sh, 0); app->need_paint = true; }
				else if (ch == 'G') {
					int sc = 0, ph = 0, vh = 0;
					shell_view(sh, &sc, &ph, &vh);
					shell_scroll_to(sh, ph);
					app->need_paint = true;
				} else if (ch == '+' || ch == '=') {
					app->user_zoom *= 1.15f;
					if (app->user_zoom > 4.0f) app->user_zoom = 4.0f;
					float ez = app_effective_zoom(app);
					app->tr.page_zoom = ez;
					term_renderer_sync_soie_metrics(&app->tr);
					app_sync_ua_viewport(app);
					shell_zoom(sh, ez);
					if (app->tr.text_mode != TERM_TEXT_NATIVE) shell_relayout(sh);
					char msg[64];
					snprintf(msg, sizeof(msg), "Zoom: %.0f%%", (double)(ez * 100.0f));
					app_status(app, msg);
					app->dirty_rect_only = false;
					app->need_paint = true;
				} else if (ch == '-') {
					app->user_zoom /= 1.15f;
					if (app->user_zoom < 0.25f) app->user_zoom = 0.25f;
					float ez = app_effective_zoom(app);
					app->tr.page_zoom = ez;
					term_renderer_sync_soie_metrics(&app->tr);
					app_sync_ua_viewport(app);
					shell_zoom(sh, ez);
					if (app->tr.text_mode != TERM_TEXT_NATIVE) shell_relayout(sh);
					char msg[64];
					snprintf(msg, sizeof(msg), "Zoom: %.0f%%", (double)(ez * 100.0f));
					app_status(app, msg);
					app->dirty_rect_only = false;
					app->need_paint = true;
				} else if (ch == '0') {
					app->user_zoom = 1.0f;
					app->base_cols = app->term_cols;
					app->tr.font_scale = 1.0f;
					app->tr.page_zoom = 1.0f;
					term_renderer_sync_soie_metrics(&app->tr);
					app_sync_ua_viewport(app);
					shell_zoom(sh, 1.0f);
					if (app->tr.text_mode != TERM_TEXT_NATIVE) shell_relayout(sh);
					app_status(app, "Zoom & Font reset: 100%");
					app->dirty_rect_only = false;
					app->need_paint = true;
				} else if (ch == '[') {
					if (app->tr.text_mode == TERM_TEXT_NATIVE) {
						app->user_zoom /= 1.15f;
						if (app->user_zoom < 0.25f) app->user_zoom = 0.25f;
						float ez = app_effective_zoom(app);
						app->tr.page_zoom = ez;
						term_renderer_sync_soie_metrics(&app->tr);
						app_sync_ua_viewport(app);
						shell_zoom(sh, ez);
					if (app->tr.text_mode != TERM_TEXT_NATIVE) shell_relayout(sh);
						char msg[64];
						snprintf(msg, sizeof(msg), "Zoom (Native): %.0f%%", (double)(ez * 100.0f));
						app_status(app, msg);
					} else {
						app->tr.font_scale /= 1.15f;
						if (app->tr.font_scale < 0.4f) app->tr.font_scale = 0.4f;
						term_renderer_sync_soie_metrics(&app->tr);
						shell_relayout(sh);
						char msg[64];
						snprintf(msg, sizeof(msg), "Font scale (reflow): %.2fx", (double)app->tr.font_scale);
						app_status(app, msg);
					}
					app->dirty_rect_only = false;
					app->need_paint = true;
				} else if (ch == ']') {
					if (app->tr.text_mode == TERM_TEXT_NATIVE) {
						app->user_zoom *= 1.15f;
						if (app->user_zoom > 4.0f) app->user_zoom = 4.0f;
						float ez = app_effective_zoom(app);
						app->tr.page_zoom = ez;
						term_renderer_sync_soie_metrics(&app->tr);
						app_sync_ua_viewport(app);
						shell_zoom(sh, ez);
					if (app->tr.text_mode != TERM_TEXT_NATIVE) shell_relayout(sh);
						char msg[64];
						snprintf(msg, sizeof(msg), "Zoom (Native): %.0f%%", (double)(ez * 100.0f));
						app_status(app, msg);
					} else {
						app->tr.font_scale *= 1.15f;
						if (app->tr.font_scale > 4.0f) app->tr.font_scale = 4.0f;
						term_renderer_sync_soie_metrics(&app->tr);
						shell_relayout(sh);
						char msg[64];
						snprintf(msg, sizeof(msg), "Font scale (reflow): %.2fx", (double)app->tr.font_scale);
						app_status(app, msg);
					}
					app->dirty_rect_only = false;
					app->need_paint = true;
				} else if (ch == 'q') {
					app->running = false;
				}
			}
			break;
		}
		default:
			break;
	}
}

static void print_usage(const char *prog) {
	printf(
		"TGS (Text Graphic Soie) — Pure-C99 Terminal Web Browser\n"
		"Usage: %s [options] [url|about:tgs|local_file.html|video.webm]\n"
		"  --ua <mode|string>     User-Agent: mobile (default) | auto | desktop |\n"
		"                         mobile-strict | soie | custom UA string\n"
		"  --text-mode <m>        native (default) | octant (engine raster; --font uses liboctant TTF)\n"
		"  --mode <spec>          Image filter spec (rgb2-fast-24c, rgb2-fast-256c, fs-err-16c,\n"
		"                         clahe-stroke-1bit, luma-1bit, lab-km-24c, auto)\n"
		"  --glyph <mode>         Glyph mode: octant (default, 2x4) | braille (2x4) |\n"
		"                         sextant (2x3) | quadrant (2x2) | halfblock (1x2) [env: TGS_GLYPH]\n"
		"  --font <path.ttf>      External TTF override via separate liboctant TTF engine\n"
		"  --font-size <px>       Force fixed Octant-TTF px (default: 0 = follow CSS em)\n"
		"  --font-scale <mult>    Multiplier on Octant-TTF font size (default: 1.0)\n"
		"  --cell <WxH>           CSS pixels per terminal cell (default: 4x8)\n"
		"  --shape                Manual pure-C99 Arabic/FA shaping (dumb TTYs without BiDi)\n"
		"  --dark / --light       Force dark or light prefers-color-scheme\n"
		"  --proxy <url>          Proxy URL (socks5h://, socks5://, http://, or none)\n"
		"  --no-proxy <list>      Comma-separated hosts/CIDRs to bypass proxy\n"
		"  --no-scripts           Disable JavaScript & WebAssembly\n"
		"\n"
		"Universal Shortcuts (Standard + TTY-Safe Ctrl+G Leader; works in Linux TTY, SSH,\n"
		"tmux, Termux & under EN / FA / AR / RU keyboard layouts):\n",
		prog);
	for (int i = 0; i < TGS_CMD_COUNT; i++) {
		printf("  %-19s | %-9s : %s\n",
			TGS_COMMANDS[i].keys, TGS_COMMANDS[i].tty_key, TGS_COMMANDS[i].desc);
	}
	printf(
		"\n"
		"Page, Tab & Editing Shortcuts:\n"
		"  Alt+1..9 / Ctrl+G 1..9 : Jump directly to Tab 1..9\n"
		"  Ctrl+C / X / V / A     : Copy (OSC 52) / Cut / Paste / Select All\n"
		"  Tab / Shift+Tab        : Focus link/input/contenteditable/video (Space/Enter: Activate)\n"
		"  j / k / Arrows / PgUp  : Scroll page (g/Home: Top, G/End: Bottom)\n"
		"  + / - / 0              : Page Zoom (Reflow)   | [ / ]      : Font Scale (Reflow)\n"
		"  * In legacy TTYs where Ctrl+H sends Backspace, use Alt+H or Ctrl+G h for History.\n"
		"\n"
		"Built-in URLs: about:tgs (Home) | about:settings | about:help | tgs:bookmarks | tgs:history\n"
		"Mouse: Hover=URL+Cursor | Drag=Select | 2x/3x-Click=Word/Line | Mid=New Tab | Right=Menu\n"
		"Requires a Unicode 16.0 Octant font (font_octant/4x8-octant.ttf or Cascadia Code 2407.24+).\n"
		"Full manual & env reference: see USERGUIDE.md and README.md (or `make help`).\n");
}

int main(int argc, char **argv) {
	const char *start_url = SHELL_HOME;
	const char *font_path = NULL;
	const char *img_mode = NULL;
	const char *glyph_opt = NULL;
	const char *text_mode_s = NULL;
	const char *ua_opt = NULL;
	const char *proxy_opt = NULL;
	const char *no_proxy_opt = NULL;
	int cell_w = 4, cell_h = 8;
	int explicit_font_size = 0;
	float font_scale = 1.0f;
	int scripts = 1;
	int force_dark = -1;
	bool shape_dumb = false;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			print_usage(argv[0]);
			return 0;
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			img_mode = argv[++i];
		} else if (strcmp(argv[i], "--glyph") == 0 && i + 1 < argc) {
			glyph_opt = argv[++i];
		} else if (strncmp(argv[i], "--glyph=", 8) == 0) {
			glyph_opt = argv[i] + 8;
		} else if (strcmp(argv[i], "--text-mode") == 0 && i + 1 < argc) {
			text_mode_s = argv[++i];
		} else if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) {
			font_path = argv[++i];
		} else if ((strcmp(argv[i], "--font-size") == 0 || strcmp(argv[i], "--size") == 0) && i + 1 < argc) {
			explicit_font_size = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--font-scale") == 0 && i + 1 < argc) {
			float sc = strtof(argv[++i], NULL);
			if (sc > 0.1f && sc <= 8.0f) font_scale = sc;
		} else if (strcmp(argv[i], "--cell") == 0 && i + 1 < argc) {
			int w = 0, h = 0;
			if (sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 2 && h >= 4) {
				cell_w = w; cell_h = h;
			}
		} else if (strcmp(argv[i], "--shape") == 0) {
			shape_dumb = true;
		} else if (strcmp(argv[i], "--no-shape") == 0) {
			shape_dumb = false;
		} else if (strcmp(argv[i], "--dark") == 0) {
			force_dark = 1;
		} else if (strcmp(argv[i], "--light") == 0) {
			force_dark = 0;
		} else if (strcmp(argv[i], "--ua") == 0 && i + 1 < argc) {
			ua_opt = argv[++i];
		} else if (strcmp(argv[i], "--proxy") == 0 && i + 1 < argc) {
			proxy_opt = argv[++i];
		} else if (strcmp(argv[i], "--no-proxy") == 0 && i + 1 < argc) {
			no_proxy_opt = argv[++i];
		} else if (strcmp(argv[i], "--no-scripts") == 0) {
			scripts = 0;
		} else if (argv[i][0] != '-') {
			start_url = argv[i];
		}
	}

	TSoieApp app;
	memset(&app, 0, sizeof(app));
	g_app = &app;
	soie_clipboard_register(tgs_clip_write_cb, tgs_clip_read_cb, &app);
	setenv("SOIE_TERM_FIT", "1", 1);
	oct_buf_init(&app.paste_buf);
	term_renderer_init(&app.tr);
	app.tr.cell_px_w = cell_w;
	app.tr.cell_px_h = cell_h;
	app.tr.font_size = explicit_font_size;
	app.tr.font_scale = font_scale;
	app.tr.shape_dumb_term = shape_dumb;
	app.user_zoom = 1.0f;
	app.pinch_zoom_mode = false;
	app.scripts_enabled = scripts;
	app.color_mode = oct_detect_color_mode();

	if (ua_opt && ua_opt[0]) {
		if (oct_str_eq_ci(ua_opt, "auto") || oct_str_eq_ci(ua_opt, "desktop") ||
		    oct_str_eq_ci(ua_opt, "mobile") || oct_str_eq_ci(ua_opt, "mobile-strict") ||
		    oct_str_eq_ci(ua_opt, "soie")) {
			snprintf(app.ua_mode, sizeof(app.ua_mode), "%s", ua_opt);
			setenv("SOIE_UA_MODE", app.ua_mode, 1);
			unsetenv("SOIE_USER_AGENT");
		} else {
			snprintf(app.ua_mode, sizeof(app.ua_mode), "custom");
			setenv("SOIE_USER_AGENT", ua_opt, 1);
		}
	} else {
		const char *env_ua = getenv("SOIE_UA_MODE");
		snprintf(app.ua_mode, sizeof(app.ua_mode), "%s", (env_ua && env_ua[0]) ? env_ua : "mobile");
		if (!env_ua || !env_ua[0])
			setenv("SOIE_UA_MODE", "mobile", 1);
	}

	if (proxy_opt) {
		if (net_proxy_set(proxy_opt) < 0) {
			fprintf(stderr, "Invalid --proxy URL: %s\n"
				"Expected socks5h://host:port, socks5://host:port, http://host:port, or none.\n",
				proxy_opt);
			return 1;
		}
	}
	if (no_proxy_opt)
		net_no_proxy_set(no_proxy_opt);

	if (img_mode) {
		if (oct_str_eq_ci(img_mode, "auto")) {
			app.tr.img_spec = oct_img_resolve_auto_spec();
		} else {
			const OctImgSpec *sp = oct_img_find_spec(img_mode);
			if (sp) app.tr.img_spec = *sp;
		}
		app.color_mode = app.tr.img_spec.color_mode;
	}
	if (glyph_opt) {
		OctGlyphMode gm = OCT_GLYPH_OCTANT;
		if (oct_parse_glyph_mode(glyph_opt, &gm) != 0) {
			fprintf(stderr, "Invalid --glyph mode: %s\n"
				"Expected: octant, braille, sextant, quadrant, or halfblock.\n",
				glyph_opt);
			return 1;
		}
		term_renderer_set_glyph_mode(&app.tr, gm);
	}

	if (font_path) {
		if (term_renderer_load_font(&app.tr, font_path) != 0) {
			fprintf(stderr, "Warning: could not load override TTF '%s'; using Soie's auto-resolved fonts.\n", font_path);
		}
	}
	if (text_mode_s) {
		app.tr.text_mode = oct_str_eq_ci(text_mode_s, "native")
			? TERM_TEXT_NATIVE : TERM_TEXT_OCTANT;
	}

	if (oct_ed_widget_init(&app.url_bar, true) != 0 ||
	    oct_ed_widget_init(&app.find_bar, true) != 0) {
		fprintf(stderr, "Out of memory\n");
		return 1;
	}

	app.sh_fd = shell_init();
	if (app.sh_fd < 0) {
		fprintf(stderr, "Failed to initialize soie shell\n");
		return 1;
	}
	shell_scheme("tgs", tgs_scheme_handler, &app);
	shell_downloads(dl_on_progress, dl_on_done, &app);
	{
		const struct shell_settings *st = shell_settings();
		if (st) {
			if (st->zoom >= 10 && st->zoom <= 500)
				app.user_zoom = (float)st->zoom / 100.0f;
			if (strcmp(start_url, SHELL_HOME) == 0 && st->home[0])
				start_url = st->home;
		}
	}
	app.dark_mode = (force_dark >= 0) ? (force_dark != 0) : (shell_settings_dark() != 0);

	if (oct_ed_term_enter_raw() != 0) {
		fprintf(stderr, "tgs requires an interactive POSIX TTY (use tools/tgs-render for pipes).\n");
		term_renderer_free(&app.tr);
		oct_ed_widget_free(&app.url_bar);
		oct_ed_widget_free(&app.find_bar);
		return 1;
	}

	if (app_resize(&app, false) != 0 || app_tab_new(&app, start_url, false, true) < 0) {
		oct_ed_term_restore();
		term_renderer_free(&app.tr);
		return 1;
	}

	app.running = true;

	struct timespec last_sz_chk = {0, 0}, last_paint_ts = {0, 0}, last_tick_ts = {0, 0}, last_bg_ts = {0, 0};
	bool input_dirty = true;
	int zero_wait_streak = 0;
	clock_gettime(CLOCK_MONOTONIC, &last_sz_chk);
	last_paint_ts = last_sz_chk;
	last_tick_ts = last_sz_chk;
	last_bg_ts = last_sz_chk;

	while (app.running) {
		struct timespec now_ts = {0, 0};
		clock_gettime(CLOCK_MONOTONIC, &now_ts);

		/* 1. ALWAYS drain pending STDIN input FIRST so UI never lags behind JS! */
		{
			struct pollfd ipfd = { STDIN_FILENO, POLLIN, 0 };
			if (poll(&ipfd, 1, 0) > 0 && (ipfd.revents & POLLIN)) {
				input_dirty = true;
				int wheel_dy = 0;
				int wheel_step = app.tr.cell_px_h * 3;
				int max_burst = (int)app_page_rows(&app) * app.tr.cell_px_h * 2 / 3;
				if (max_burst < wheel_step * 2) max_burst = wheel_step * 2;
				int drained = 0;

				while (app.running && drained < 256) {
					if (drained > 0 && poll(&ipfd, 1, 0) <= 0)
						break;
					OctEdKey k = oct_ed_read_key(0);
					if (k.kind == OCT_KEY_NONE)
						break;
					drained++;

					if (k.kind == OCT_KEY_MOUSE && !k.mouse_motion &&
					    (k.mouse_btn == 64 || k.mouse_btn == 65)) {
						if (!k.mouse_release) {
							wheel_dy += (k.mouse_btn == 64) ? -wheel_step : +wheel_step;
						}
						continue;
					}
					if (wheel_dy != 0) {
						if (wheel_dy > max_burst) wheel_dy = max_burst;
						if (wheel_dy < -max_burst) wheel_dy = -max_burst;
						if (app_cur_sh(&app)) shell_scroll(app_cur_sh(&app), wheel_dy);
						app.need_paint = true;
						app.dirty_rect_only = false;
						wheel_dy = 0;
					}
					app_handle_key(&app, &k);
				}
				if (wheel_dy != 0) {
					if (wheel_dy > max_burst) wheel_dy = max_burst;
					if (wheel_dy < -max_burst) wheel_dy = -max_burst;
					if (app_cur_sh(&app)) shell_scroll(app_cur_sh(&app), wheel_dy);
					app.need_paint = true;
					app.dirty_rect_only = false;
				}
				if (app.pending_close_tab) {
					app.pending_close_tab = false;
					if (app.ntabs > 1) {
						app_tab_close(&app, app.active_tab);
					} else if (app_cur_sh(&app)) {
						shell_go(app_cur_sh(&app), SHELL_HOME);
						app.need_paint = true;
					}
				}
				if (app.pending_back_tab) {
					app.pending_back_tab = false;
					shell *csh = app_cur_sh(&app);
					if (csh && shell_can_go(csh, -1)) {
						shell_history(csh, -1);
						app.need_paint = true;
					} else if (app.ntabs > 1) {
						app_tab_close(&app, app.active_tab);
					}
				}
				if (app.pending_open_settings) {
					app.pending_open_settings = false;
					app_open_settings(&app);
				}
				if (!app.running)
					break;
			}
		}

		long sz_ms = (now_ts.tv_sec - last_sz_chk.tv_sec) * 1000L +
		             (now_ts.tv_nsec - last_sz_chk.tv_nsec) / 1000000L;
		static bool resize_pending = false;
		static size_t pend_c = 0, pend_r = 0;
		static long long resize_at = 0;
		if (oct_ed_term_consume_winch() || sz_ms >= 250) {
			size_t cur_c = app.term_cols, cur_r = app.term_rows;
			oct_ed_term_get_size(&cur_c, &cur_r);
			last_sz_chk = now_ts;
			if (cur_c != app.term_cols || cur_r != app.term_rows) {
				if (!resize_pending || cur_c != pend_c || cur_r != pend_r) {
					resize_pending = true;
					pend_c = cur_c;
					pend_r = cur_r;
					resize_at = now_ms();
				}
			} else {
				resize_pending = false;
			}
		}
		if (resize_pending && (now_ms() - resize_at) >= 30) {
			resize_pending = false;
			if (app_resize(&app, true) == 0) {
				app.dirty_rect_only = false;
				input_dirty = true;
			}
		}

		/* 2. Immediate paint for user interaction before heavy JS tick */
		if (!resize_pending && input_dirty && (app.need_paint || app.need_present)) {
			app.dirty_rect_only = false;
			app_render(&app);
			clock_gettime(CLOCK_MONOTONIC, &last_paint_ts);
			input_dirty = false;
		}

		/* 3. Tick active tab (+ gentle 500ms tick for background tabs) */
		shell *sh = app_cur_sh(&app);
		int repaint = 0;
		int wait_ms = 16;
		long since_tick_ms = (now_ts.tv_sec - last_tick_ts.tv_sec) * 1000L +
		                     (now_ts.tv_nsec - last_tick_ts.tv_nsec) / 1000000L;
		struct pollfd npfd = { app.sh_fd, POLLIN, 0 };
		bool net_ready = (poll(&npfd, 1, 0) > 0 && (npfd.revents & POLLIN));

		if (sh && (net_ready || since_tick_ms >= 4 || zero_wait_streak < 8)) {
			wait_ms = shell_tick(sh, &repaint);
			clock_gettime(CLOCK_MONOTONIC, &last_tick_ts);
			if (wait_ms == 0) zero_wait_streak++;
			else zero_wait_streak = 0;
		} else {
			wait_ms = (int)(4 - since_tick_ms);
		}

		long since_bg_ms = (now_ts.tv_sec - last_bg_ts.tv_sec) * 1000L +
		                   (now_ts.tv_nsec - last_bg_ts.tv_nsec) / 1000000L;
		if (app.ntabs > 1 && (net_ready || since_bg_ms >= 500)) {
			for (int i = 0; i < app.ntabs; i++) {
				if (i == app.active_tab || !app.tabs[i].sh) continue;
				int bg_rep = 0;
				shell_tick(app.tabs[i].sh, &bg_rep);
				const char *u = shell_url(app.tabs[i].sh);
				if (u && u[0]) snprintf(app.tabs[i].url, sizeof(app.tabs[i].url), "%s", u);
			}
			last_bg_ts = now_ts;
		}

		if (app.pending_close_tab_id) {
			int cid = app.pending_close_tab_id;
			app.pending_close_tab_id = 0;
			for (int i = 0; i < app.ntabs; i++) {
				if (app.tabs[i].id == cid) {
					if (app.ntabs > 1)
						app_tab_close(&app, i);
					else if (app.tabs[i].sh)
						shell_go(app.tabs[i].sh, SHELL_HOME);
					break;
				}
			}
		}

		if (repaint == 2 && !app.need_paint && sh) {
			int dx = 0, dy = 0, dw = 0, dh = 0;
			if (shell_dirty(sh, &dx, &dy, &dw, &dh)) {
				app.dirty_rect[0] = dx;
				app.dirty_rect[1] = dy;
				app.dirty_rect[2] = dw;
				app.dirty_rect[3] = dh;
				app.dirty_rect_only = true;
				app.need_paint = true;
			}
		} else if (repaint) {
			app.dirty_rect_only = false;
			app.need_paint = true;
		}

		/* 4. Paint at up to ~30 FPS */
		clock_gettime(CLOCK_MONOTONIC, &now_ts);
		long since_paint_ms = (now_ts.tv_sec - last_paint_ts.tv_sec) * 1000L +
		                      (now_ts.tv_nsec - last_paint_ts.tv_nsec) / 1000000L;
		long min_frame_ms = 30;
		if (g_last_render_ms > 35) {
			min_frame_ms = g_last_render_ms * 2;
			if (min_frame_ms > 160) min_frame_ms = 160;
		}
		if (!resize_pending && app.need_paint && (input_dirty || since_paint_ms >= min_frame_ms)) {
			app_render(&app);
			clock_gettime(CLOCK_MONOTONIC, &last_paint_ts);
			input_dirty = false;
			/* Immediately pump WS/network events that arrived during paint */
			if (sh && poll(&npfd, 1, 0) > 0 && (npfd.revents & POLLIN)) {
				int rep2 = 0;
				int w2 = shell_tick(sh, &rep2);
				if (rep2) app.need_paint = true;
				if (w2 >= 0 && (wait_ms < 0 || w2 < wait_ms)) wait_ms = w2;
			}
		} else if (!resize_pending && app.need_present) {
			app_render(&app);
		} else if (!resize_pending && app.need_paint) {
			int rem = (int)(min_frame_ms - since_paint_ms);
			if (rem > 0 && (wait_ms < 0 || rem < wait_ms))
				wait_ms = rem;
		}

		if (wait_ms == 0 && zero_wait_streak >= 16)
			wait_ms = 3;
		if (wait_ms < 0 || wait_ms > 80)
			wait_ms = 80;
		if (resize_pending) {
			long rrem = 30 - (long)(now_ms() - resize_at);
			if (rrem < 5) rrem = 5;
			if (wait_ms > (int)rrem) wait_ms = (int)rrem;
		}

		struct pollfd pfds[2];
		pfds[0].fd = STDIN_FILENO;
		pfds[0].events = POLLIN;
		pfds[1].fd = app.sh_fd;
		pfds[1].events = POLLIN;
		(void)poll(pfds, 2, wait_ms);
	}

	oct_ed_term_restore();
	for (int i = 0; i < app.ntabs; i++) {
		if (app.tabs[i].sh) shell_free(app.tabs[i].sh);
		free(app.tabs[i].cb);
	}
	free(app.clipboard);
	oct_buf_free(&app.paste_buf);
	oct_grid_free(&app.grid);
	oct_grid_free(&app.prev_grid);
	oct_ed_widget_free(&app.url_bar);
	oct_ed_widget_free(&app.find_bar);
	term_renderer_free(&app.tr);
	return 0;
}
