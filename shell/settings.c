/*
 * Settings: ~/.config/soie/settings (or $XDG_CONFIG_HOME/soie), one
 * key=value a line, '#' a comment; about:settings shows them in a form
 * that posts to itself, without a script. Unknown keys and bad values
 * are left out: the defaults stand.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#if defined(__GLIBC__) && !defined(SOIE_NO_NLS)
#include <libintl.h>
#endif
#include <soie/soie.h>
#include "net.h"
#include "proxy.h"
#include "settings.h"
#include "cache.h"
#include "pass.h"
#include "debug.h"

/* The pages' texts: translated when the front set a locale (po/) */
#if defined(__GLIBC__) && !defined(SOIE_NO_NLS)
#define _(s) dgettext("soie", s)
#else
#define _(s) (s)
#endif
#define N_(s) s

static struct shell_settings set = { "", "", "", "", "", 1,
	SHELL_COOKIES_NO_THIRD_PARTY, SHELL_COLORS_SYSTEM, 100, 1 };
static int loaded;

static const char *const cookie_names[] = { "all", "no-third-party",
	"none" };
static const char *const color_names[] = { "system", "light", "dark" };

/* ~/.config/soie/NAME (or $XDG_CONFIG_HOME/soie/NAME); 0 without $HOME */
static int config_path(char *out, size_t size, const char *name)
{
	const char *c = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");

	if (c && *c == '/')
		snprintf(out, size, "%s/soie/%s", c, name);
	else if (h && *h)
		snprintf(out, size, "%s/.config/soie/%s", h, name);
	else
		return 0;
	return 1;
}

static int name_of(const char *const *names, int n, const char *v)
{
	int i;

	for (i = 0; i < n; i++)
		if (!strcmp(names[i], v))
			return i;
	return -1;
}

/* What a URL setting may be: a page the user could type */
static int page_url(const char *v)
{
	return !strncmp(v, "https://", 8) || !strncmp(v, "http://", 7) ||
		!strncmp(v, "file:///", 8) || !strncmp(v, "about:", 6);
}

static int search_url(const char *v)
{
	const char *p = strstr(v, "%s");

	return (!strncmp(v, "https://", 8) || !strncmp(v, "http://", 7)) &&
		p && !strstr(p + 2, "%s") && !strchr(v, '\n');
}

/* One setting from the file or the form; 0 when the value is bad */
static int put(struct shell_settings *t, const char *k, const char *v)
{
	int n;

	if (!strcmp(k, "home") && (!*v || page_url(v)) &&
	    strlen(v) < sizeof(t->home))
		strcpy(t->home, v);
	else if (!strcmp(k, "search") && (!*v || search_url(v)) &&
	    strlen(v) < sizeof(t->search))
		strcpy(t->search, v);
	else if (!strcmp(k, "downloads") && (!*v || *v == '/') &&
	    strlen(v) < sizeof(t->downloads))
		strcpy(t->downloads, v);
	else if (!strcmp(k, "proxy") && strlen(v) < sizeof(t->proxy)) {
		struct proxy_cfg px;
		if (*v && proxy_parse_url(v, &px) < 0)
			return 0;
		strcpy(t->proxy, v);
	} else if (!strcmp(k, "no_proxy") && !strchr(v, '\n') &&
	    !strchr(v, '\r') && strlen(v) < sizeof(t->no_proxy))
		strcpy(t->no_proxy, v);
	else if (!strcmp(k, "scripts") && (!strcmp(v, "0") ||
	    !strcmp(v, "1")))
		t->scripts = *v == '1';
	else if (!strcmp(k, "block") && (!strcmp(v, "0") || !strcmp(v, "1")))
		t->block = *v == '1';
	else if (!strcmp(k, "cookies") && (n = name_of(cookie_names, 3, v)) >=
	    0)
		t->cookies = n;
	else if (!strcmp(k, "colors") && (n = name_of(color_names, 3, v)) >= 0)
		t->colors = n;
	else if (!strcmp(k, "zoom") && (n = atoi(v)) >= 30 && n <= 300)
		t->zoom = n;
	else
		return 0;
	return 1;
}

/* What the shell does itself with them */
static void apply(void)
{
	soie_cookies_policy(set.cookies == SHELL_COOKIES_ALL ?
		SOIE_COOKIES_ALL : set.cookies == SHELL_COOKIES_NONE ?
		SOIE_COOKIES_NONE : SOIE_COOKIES_NO_THIRD_PARTY);
	net_blocking(set.block);
	net_proxy_apply_settings(set.proxy, set.no_proxy);
}

static void load_file(void)
{
	char path[4096], line[2048];
	FILE *f;

	if (!config_path(path, sizeof(path), "settings") ||
	    !(f = fopen(path, "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		char *v = strchr(line, '=');

		line[strcspn(line, "\r\n")] = '\0';
		if (*line == '#' || !v)
			continue;
		*v++ = '\0';
		if (!put(&set, line, v))
			debug(1, "settings: %s=%s left out", line, v);
	}
	fclose(f);
}

/* The folders above path, made as mkdir -p does */
static void make_dirs(const char *path)
{
	char d[4096], *p;

	snprintf(d, sizeof(d), "%s", path);
	for (p = d + 1; (p = strchr(p, '/')); p++) {
		*p = '\0';
		mkdir(d, 0755);
		*p = '/';
	}
}

static int save_file(void)
{
	char path[4096], tmp[4200];
	FILE *f;

	if (!config_path(path, sizeof(path), "settings"))
		return -1;
	make_dirs(path);
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return -1;
	fprintf(f, "# Soie's settings, written by about:settings\n"
		"home=%s\nsearch=%s\nscripts=%d\ncookies=%s\ncolors=%s\n"
		"zoom=%d\nblock=%d\ndownloads=%s\nproxy=%s\nno_proxy=%s\n",
		set.home, set.search, set.scripts, cookie_names[set.cookies],
		color_names[set.colors], set.zoom, set.block, set.downloads,
		set.proxy, set.no_proxy);
	if (fclose(f) || rename(tmp, path)) {
		remove(tmp);
		return -1;
	}
	return 0;
}

const struct shell_settings *shell_settings(void)
{
	if (!loaded) {
		loaded = 1;
		load_file();
		apply();
	}
	return &set;
}

const struct shell_settings *settings_get(void)
{
	return loaded ? &set : NULL;
}

int shell_settings_dark(void)
{
	if (loaded && set.colors != SHELL_COLORS_SYSTEM)
		return set.colors == SHELL_COLORS_DARK;
	return shell_system_dark();
}

int settings_url(const char *url)
{
	size_t n = strlen(SETTINGS_URL);

	return !strncasecmp(url, SETTINGS_URL, n) && (!url[n] ||
		url[n] == '?' || url[n] == '#');
}

/* The page */

struct buf {
	char *s;
	size_t len, cap;
};

static void add(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		if (!(b->s = realloc(b->s, b->cap)))
			abort();
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

static void adds(struct buf *b, const char *s)
{
	add(b, s, strlen(s));
}

static void addesc(struct buf *b, const char *s)
{
	for (; *s; s++) {
		const char *e = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" :
			*s == '>' ? "&gt;" : *s == '"' ? "&quot;" : NULL;

		if (e)
			adds(b, e);
		else
			add(b, s, 1);
	}
}

/* A text field */
static void field(struct buf *b, const char *name, const char *label,
	const char *value, const char *hint)
{
	adds(b, "<p><label>");
	adds(b, label);
	adds(b, "<input type=text name=");
	adds(b, name);
	adds(b, " value=\"");
	addesc(b, value);
	adds(b, "\" placeholder=\"");
	addesc(b, hint);
	adds(b, "\"></label>");
}

/* Radio buttons, one of names */
static void choice(struct buf *b, const char *name, const char *const *names,
	const char *const *labels, int n, int cur)
{
	int i;

	for (i = 0; i < n; i++) {
		adds(b, "<label class=opt><input type=radio name=");
		adds(b, name);
		adds(b, " value=");
		adds(b, names[i]);
		adds(b, i == cur ? " checked> " : "> ");
		adds(b, _(labels[i]));
		adds(b, "</label>");
	}
}

static void check(struct buf *b, const char *name, const char *label,
	int on)
{
	adds(b, "<label class=opt><input type=checkbox name=");
	adds(b, name);
	adds(b, " value=1");
	adds(b, on ? " checked> " : "> ");
	adds(b, label);
	adds(b, "</label>");
}

/* %XX and + of a urlencoded value, in place */
void settings_decode(char *s)
{
	char *o = s;

	for (; *s; s++) {
		if (*s == '+')
			*o++ = ' ';
		else if (*s == '%' && isxdigit((unsigned char)s[1]) &&
		    isxdigit((unsigned char)s[2])) {
			char h[3] = { s[1], s[2], 0 };

			*o++ = (char)strtol(h, NULL, 16);
			s += 2;
		} else
			*o++ = *s;
	}
	*o = '\0';
}

/*
 * The form's body: the saving form sends every setting (an unchecked
 * box sends nothing: "save" says the form was there), the cookies
 * form "clear" alone. Returns what to say on the page, *ok 1 when all
 * went well.
 */

static int data_base_dir(char *out, size_t sz)
{
	const char *env = getenv("SOIE_STORAGE"), *b;

	if (env) {
		if (!*env)
			return 0;
		snprintf(out, sz, "%s", env);
		return 1;
	}
	if ((b = getenv("XDG_DATA_HOME")) && *b) {
		snprintf(out, sz, "%s/soie", b);
		return 1;
	}
	if ((b = getenv("HOME")) && *b) {
		snprintf(out, sz, "%s/.local/share/soie", b);
		return 1;
	}
	return 0;
}

static int http_cache_dir(char *out, size_t sz)
{
	const char *env = getenv("SOIE_HTTP_CACHE"), *b;

	if (env) {
		if (!*env)
			return 0;
		snprintf(out, sz, "%s", env);
		return 1;
	}
	if ((b = getenv("XDG_CACHE_HOME")) && *b) {
		snprintf(out, sz, "%s/soie/http", b);
		return 1;
	}
	if ((b = getenv("HOME")) && *b) {
		snprintf(out, sz, "%s/.cache/soie/http", b);
		return 1;
	}
	return 0;
}

static size_t dir_bytes(const char *path, int depth)
{
	struct stat st;
	DIR *d;
	struct dirent *de;
	char sub[1600];
	size_t total = 0;

	if (depth > 5 || !path || !*path || lstat(path, &st) != 0)
		return 0;
	if (S_ISREG(st.st_mode))
		return st.st_size > 0 ? (size_t)st.st_size : 0;
	if (!S_ISDIR(st.st_mode) || !(d = opendir(path)))
		return 0;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name) >= (int)sizeof(sub))
			continue;
		total += dir_bytes(sub, depth + 1);
	}
	closedir(d);
	return total;
}

static void rm_rf_dir(const char *path, int depth, int remove_self)
{
	DIR *d;
	struct dirent *de;
	char sub[1600];

	if (depth > 5 || !path || !*path || !(d = opendir(path)))
		return;
	while ((de = readdir(d))) {
		struct stat st;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name) >= (int)sizeof(sub))
			continue;
		if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode))
			rm_rf_dir(sub, depth + 1, 1);
		else
			unlink(sub);
	}
	closedir(d);
	if (remove_self)
		rmdir(path);
}

static void fmt_bytes(size_t b, char *out, size_t sz)
{
	if (b < 1024)
		snprintf(out, sz, "%zu B", b);
	else if (b < (1024u * 1024u))
		snprintf(out, sz, "%.1f KB", (double)b / 1024.0);
	else
		snprintf(out, sz, "%.2f MB", (double)b / (1024.0 * 1024.0));
}

static void clear_sub_dir(const char *subname)
{
	char base[512], dir[1024];

	if (!data_base_dir(base, sizeof(base)))
		return;
	snprintf(dir, sizeof(dir), "%s/%s", base, subname);
	rm_rf_dir(dir, 0, 0);
}

static void clear_history_file(void)
{
	char hp[1024];
	FILE *f;

	if (config_path(hp, sizeof(hp), "history.tsv") && (f = fopen(hp, "w")))
		fclose(f);
}

static const char *post_apply(const char *post, int *changed, int *ok)
{
	struct shell_settings t = set;
	char *body = strdup(post), *p, *next;
	int save = 0, clear = 0, clear_ck = 0, clear_pw = 0, bad = 0;
	int clear_http = 0, clear_cch = 0, clear_idb = 0, clear_ls = 0;
	int clear_hist = 0, clear_all_cache = 0, clear_all_data = 0;

	if (!body)
		return NULL;
	t.scripts = t.block = 0;
	for (p = body; p && *p; p = next) {
		char *v;

		if ((next = strchr(p, '&')))
			*next++ = '\0';
		if ((v = strchr(p, '=')))
			*v++ = '\0';
		else
			v = p + strlen(p);
		settings_decode(p);
		settings_decode(v);
		if (!strcmp(p, "save"))
			save = 1;
		else if (!strcmp(p, "clear"))
			clear = 1;
		else if (!strcmp(p, "clear_cookies"))
			clear_ck = 1;
		else if (!strcmp(p, "clear_passwords"))
			clear_pw = 1;
		else if (!strcmp(p, "clear_http"))
			clear_http = 1;
		else if (!strcmp(p, "clear_caches"))
			clear_cch = 1;
		else if (!strcmp(p, "clear_idb"))
			clear_idb = 1;
		else if (!strcmp(p, "clear_ls"))
			clear_ls = 1;
		else if (!strcmp(p, "clear_history"))
			clear_hist = 1;
		else if (!strcmp(p, "clear_all_cache"))
			clear_all_cache = 1;
		else if (!strcmp(p, "clear_all_data"))
			clear_all_data = 1;
		else if (!put(&t, p, v))
			bad = 1;
	}
	free(body);
	if (clear_ck) {
		soie_cookies_clear(0);
		net_auth_clear(0);
		net_tls_tickets_clear();
		debug(1, "settings: cookies cleared");
		*ok = 1;
		return _("Cookies and session logins are cleared.");
	}
	if (clear_pw) {
		pass_clear();
		debug(1, "settings: saved passwords cleared");
		*ok = 1;
		return _("Saved passwords are cleared.");
	}
	if (clear_http) {
		cache_clear();
		debug(1, "settings: HTTP cache cleared");
		*ok = 1;
		return _("HTTP cache cleared.");
	}
	if (clear_cch) {
		clear_sub_dir("caches");
		debug(1, "settings: CacheStorage cleared");
		*ok = 1;
		return _("CacheStorage cleared.");
	}
	if (clear_idb) {
		clear_sub_dir("idb");
		debug(1, "settings: IndexedDB cleared");
		*ok = 1;
		return _("IndexedDB cleared.");
	}
	if (clear_ls) {
		clear_sub_dir("storage");
		debug(1, "settings: localStorage cleared");
		*ok = 1;
		return _("localStorage cleared.");
	}
	if (clear_hist) {
		clear_history_file();
		debug(1, "settings: history cleared");
		*ok = 1;
		return _("Browsing history cleared.");
	}
	if (clear_all_cache) {
		cache_clear();
		clear_sub_dir("caches");
		debug(1, "settings: all caches cleared");
		*ok = 1;
		return _("HTTP cache and CacheStorage cleared (logins kept).");
	}
	if (clear_all_data) {
		soie_cookies_clear(0);
		net_auth_clear(0);
		net_tls_tickets_clear();
		pass_clear();
		cache_clear();
		clear_sub_dir("caches");
		clear_sub_dir("idb");
		clear_sub_dir("storage");
		clear_history_file();
		debug(1, "settings: all site data cleared");
		*ok = 1;
		return _("All site data, caches, cookies, and history cleared.");
	}
	if (clear) {
		soie_cookies_clear(0);
		net_auth_clear(0);
		net_tls_tickets_clear();
		pass_clear();
		debug(1, "settings: cookies and logins cleared");
		*ok = 1;
		return _("The cookies and logins are cleared.");
	}
	if (!save)
		return NULL;
	*changed = strcmp(t.home, set.home) || strcmp(t.search, set.search) ||
		strcmp(t.downloads, set.downloads) ||
		strcmp(t.proxy, set.proxy) ||
		strcmp(t.no_proxy, set.no_proxy) ||
		t.scripts != set.scripts ||
		t.cookies != set.cookies || t.colors != set.colors ||
		t.zoom != set.zoom || t.block != set.block;
	set = t;
	apply();
	if (save_file())
		return _("Could not write ~/.config/soie/settings.");
	debug(1, "settings saved");
	*ok = !bad;
	return bad ? _("Saved; what was not valid was left as it was.") :
		_("Saved.");
}

const char settings_style[] =
"<style>"
":root{color-scheme:light;--bg:#f2f4f7;--card:#fff;--text:#1f2937;"
"--muted:#6b7280;--line:#d8dee6;--ok:#1f8b4c;--danger:#d63939;--link:#2563eb}"
"@media(prefers-color-scheme:dark){:root{--bg:#12151a;--card:#1b2028;"
"--text:#e5e7eb;--muted:#9ca3af;--line:#2e3744;--ok:#2ea043;--danger:#e5534b;--link:#6cb6ff}}"
"*{box-sizing:border-box}"
"body{margin:0;background:var(--bg);color:var(--text);font:14px/1.35 sans-serif}"
"main{max-width:42em;margin:0 auto;padding:10px 12px 18px}"
".hdr{display:flex;justify-content:space-between;align-items:center;"
"flex-wrap:wrap;gap:6px;padding:0 0 8px;margin:0 0 10px;border-bottom:1px solid var(--line)}"
".hdr h1{font-size:1.25em;margin:0}"
".nav{display:flex;gap:6px;flex-wrap:wrap}"
".nav a{color:var(--link);text-decoration:none;padding:3px 8px;"
"border:1px solid var(--line);border-radius:4px;background:var(--card);font-size:.9em}"
".nav a.close{color:var(--danger)}"
".said{background:var(--danger);color:#fff;border-radius:6px;padding:6px 10px;margin:0 0 10px}"
".said.ok{background:var(--ok)}"
"section{background:var(--card);border:1px solid var(--line);"
"border-radius:6px;padding:10px 12px;margin:0 0 10px}"
"h2{font-size:1em;margin:0 0 8px;padding:0 0 4px;border-bottom:1px solid var(--line)}"
"label{display:block;margin:6px 0 2px;font-size:.92em}"
"label.opt{display:inline-block;margin:2px 12px 2px 0}"
"input[type=text],input[type=password]{display:block;width:100%;"
"margin-top:3px;padding:4px 7px;border:1px solid var(--line);"
"border-radius:4px;background:var(--bg);color:var(--text);font:13px sans-serif}"
"p{margin:5px 0}.hint{color:var(--muted);font-size:.85em;margin:4px 0 0}"
"button{font:13px sans-serif;padding:4px 10px;border-radius:4px;"
"border:1px solid var(--line);background:var(--bg);color:var(--text)}"
"button.save{background:var(--ok);border-color:var(--ok);color:#fff;padding:6px 16px;font-weight:bold}"
"button.danger{background:var(--danger);border-color:var(--danger);color:#fff}"
"button.clr{min-width:64px;text-align:center}"
".save-bar{display:flex;justify-content:space-between;align-items:center;"
"flex-wrap:wrap;gap:8px;padding:8px 12px;margin:0 0 14px;"
"background:var(--card);border:1px solid var(--line);border-radius:6px}"
".st-row{display:flex;justify-content:space-between;align-items:center;"
"gap:8px;padding:5px 0;border-bottom:1px solid var(--line)}"
".st-row:last-of-type{border-bottom:none}"
".st-sz{color:var(--muted);font-size:.9em}"
".st-foot{display:flex;justify-content:flex-end;flex-wrap:wrap;gap:8px;"
"margin-top:8px;padding-top:8px;border-top:1px solid var(--line)}"
"code{font-size:.88em;overflow-wrap:anywhere}"
"</style>";

static void storage_row(struct buf *b, const char *label, const char *size_str,
const char *btn_name)
{
adds(b, "<div class=st-row><span>");
adds(b, label);
if (size_str && *size_str) {
adds(b, " <span class=st-sz>(");
adds(b, size_str);
adds(b, ")</span>");
}
adds(b, "</span><button class=clr type=submit name=");
adds(b, btn_name);
adds(b, " value=1>");
adds(b, _("Clear"));
adds(b, "</button></div>");
}

char *settings_page(const char *post, int *changed)
{
static const char *const cookie_labels[] = { N_("All"),
N_("No third-party"), N_("None") };
static const char *const color_labels[] = {
N_("System"), N_("Light"), N_("Dark") };
struct buf b = { NULL, 0, 0 };
const char *said = NULL;
char zoom[16], block[4096];
int ok = 0;

*changed = 0;
if (post)
said = post_apply(post, changed, &ok);
adds(&b, "<!DOCTYPE html><html><head><meta charset=utf-8><title>");
adds(&b, _("Settings"));
adds(&b, "</title>");
adds(&b, settings_style);
adds(&b, "</head><body><main>");

/* Compact header + tab navigation */
adds(&b, "<div class=hdr><h1>");
adds(&b, _("Settings"));
adds(&b, "</h1><div class=nav>"
"<a href=\"tgs:back\">&lt; Back</a>"
"<a href=\"tgs:bookmarks\">Bookmarks</a>"
"<a href=\"tgs:history\">History</a>"
"<a class=close href=\"tgs:close\">Close</a>"
"</div></div>");

if (said) {
adds(&b, ok ? "<p class=\"said ok\">" : "<p class=said>");
adds(&b, said);
adds(&b, "</p>");
}

/* Part 1: All Preferences + Save bar */
adds(&b, "<form method=post action=\"" SETTINGS_URL "\">"
"<input type=hidden name=save value=1>");

adds(&b, "<section><h2>");
adds(&b, _("Browsing"));
adds(&b, "</h2>");
field(&b, "home", _("Start page"), set.home, "about:tgs");
/* xgettext:no-c-format */
field(&b, "search", _("Search URL (%s = query)"),
set.search, "https://lite.duckduckgo.com/lite/?q=%s");
adds(&b, "</section>");

adds(&b, "<section><h2>");
adds(&b, _("Pages &amp; Display"));
adds(&b, "</h2><p>");
check(&b, "scripts", "JavaScript", set.scripts);
adds(&b, "</p><p>");
adds(&b, _("Theme:"));
adds(&b, " ");
choice(&b, "colors", color_names, color_labels, 3, set.colors);
snprintf(zoom, sizeof(zoom), "%d", set.zoom);
adds(&b, "</p>");
field(&b, "zoom", _("Default zoom, % (30 to 300)"), zoom, "100");
adds(&b, "</section>");

adds(&b, "<section><h2>");
adds(&b, _("Privacy &amp; Downloads"));
adds(&b, "</h2><p>");
adds(&b, _("Cookies:"));
adds(&b, " ");
choice(&b, "cookies", cookie_names, cookie_labels, 3, set.cookies);
adds(&b, "</p><p>");
check(&b, "block", _("Block hosts in list"), set.block);
adds(&b, "</p><p class=hint>");
if (getenv("SOIE_BLOCK") && *getenv("SOIE_BLOCK"))
snprintf(block, sizeof(block), "%s", getenv("SOIE_BLOCK"));
else if (!config_path(block, sizeof(block), "block.txt"))
strcpy(block, "~/.config/soie/block.txt");
adds(&b, "<code>");
addesc(&b, block);
adds(&b, "</code></p>");
field(&b, "downloads", _("Download folder"), set.downloads, "~/Downloads");
adds(&b, "</section>");

adds(&b, "<section><h2>");
adds(&b, _("Network &amp; Proxy"));
adds(&b, "</h2>");
field(&b, "proxy", _("Proxy URL (socks5h://, socks5://, http://, or none)"),
set.proxy, "socks5h://127.0.0.1:1080 or http://127.0.0.1:8080");
field(&b, "no_proxy", _("Bypass proxy for (comma-separated hosts / CIDRs)"),
set.no_proxy, "localhost,127.0.0.1,.local,192.168.0.0/16");
{
const char *epx = proxy_env_summary();
adds(&b, "<p class=hint>");
if (set.proxy[0]) {
adds(&b, _("Using saved proxy setting (overrides environment)."));
} else if (epx) {
adds(&b, _("Leave blank to use environment proxy: "));
adds(&b, "<code>");
addesc(&b, epx);
adds(&b, "</code>");
} else {
adds(&b, _("Leave blank to auto-detect ALL_PROXY / HTTPS_PROXY / HTTP_PROXY / NO_PROXY."));
}
adds(&b, "</p>");
}
adds(&b, "</section>");

adds(&b, "<div class=save-bar><span class=hint>");
adds(&b, _("Scripts and cookie rules apply to newly loaded pages."));
adds(&b, "</span><button class=save type=submit>");
adds(&b, _("Save Settings"));
adds(&b, "</button></div></form>");

/* Part 2: Unified Storage, Cache & Site Data */
{
char hdir[512] = "", bdir[512] = "", sub[1024], hpath[1024];
char s_http[32], s_cch[32], s_idb[32], s_ls[32], s_hist[32], s_tot[32];
size_t b_http = 0, b_cch = 0, b_idb = 0, b_ls = 0, b_hist = 0;

if (http_cache_dir(hdir, sizeof(hdir)))
b_http = dir_bytes(hdir, 0);
if (data_base_dir(bdir, sizeof(bdir))) {
snprintf(sub, sizeof(sub), "%s/caches", bdir);
b_cch = dir_bytes(sub, 0);
snprintf(sub, sizeof(sub), "%s/idb", bdir);
b_idb = dir_bytes(sub, 0);
snprintf(sub, sizeof(sub), "%s/storage", bdir);
b_ls = dir_bytes(sub, 0);
}
if (config_path(hpath, sizeof(hpath), "history.tsv"))
b_hist = dir_bytes(hpath, 0);
fmt_bytes(b_http, s_http, sizeof(s_http));
fmt_bytes(b_cch, s_cch, sizeof(s_cch));
fmt_bytes(b_idb, s_idb, sizeof(s_idb));
fmt_bytes(b_ls, s_ls, sizeof(s_ls));
fmt_bytes(b_hist, s_hist, sizeof(s_hist));
fmt_bytes(b_http + b_cch + b_idb + b_ls + b_hist, s_tot, sizeof(s_tot));

adds(&b, "<section><h2>");
adds(&b, _("Storage &amp; Site Data"));
adds(&b, " — ");
adds(&b, s_tot);
adds(&b, "</h2><form method=post action=\"" SETTINGS_URL "\">");

storage_row(&b, _("HTTP Disk Cache"), s_http, "clear_http");
storage_row(&b, _("CacheStorage (media/assets)"), s_cch, "clear_caches");
storage_row(&b, _("IndexedDB (web app DBs)"), s_idb, "clear_idb");
storage_row(&b, _("localStorage"), s_ls, "clear_ls");
storage_row(&b, _("Browsing History"), s_hist, "clear_history");
storage_row(&b, _("Cookies &amp; Sessions"), NULL, "clear_cookies");
storage_row(&b, _("Saved Passwords"), NULL, "clear_passwords");

adds(&b, "<div class=st-foot>"
"<button type=submit name=clear_all_cache value=1>");
adds(&b, _("Clear Caches (Keep Logins)"));
adds(&b, "</button><button class=danger type=submit name=clear_all_data value=1>");
adds(&b, _("Clear All Site Data"));
adds(&b, "</button></div></form></section>");
}

adds(&b, "</main></body></html>");
return b.s;
}
