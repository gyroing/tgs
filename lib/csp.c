/*
 * Content Security Policy (CSP 3), the directives that guard scripts:
 * script-src, script-src-elem, script-src-attr, worker-src and their
 * fallbacks (child-src, default-src). The host gives a document its
 * policies (the response's Content-Security-Policy headers), <meta
 * http-equiv> adds to them; the script runner asks before it fetches
 * or runs a script, the script extension before inline code, handlers
 * and eval. Report-Only policies and reports are not done.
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
#include "soie/ext.h"

/* A directive: its name and its source expressions */
struct cspdir {
	char *name;
	char **src;
	int nsrc;
};

struct csppol {
	struct cspdir *dir;
	int ndir;
};

struct csp {
	char *self;		/* the document's URL: 'self' */
	struct csppol *pol;
	int npol;
};

/* A URL's parts, pointers into a copy */
struct curl {
	char buf[2048];
	const char *scheme, *host, *path;
	int port;		/* -1: none given */
};

static int default_port(const char *scheme)
{
	if (!strcmp(scheme, "http") || !strcmp(scheme, "ws"))
		return 80;
	if (!strcmp(scheme, "https") || !strcmp(scheme, "wss"))
		return 443;
	if (!strcmp(scheme, "ftp"))
		return 21;
	return -1;
}

/* 0 when url has a scheme; host NULL for those without an authority
 * (data:, blob:) */
static int url_parts(const char *url, struct curl *u)
{
	char *p, *e, *h;

	snprintf(u->buf, sizeof(u->buf), "%s", url);
	u->scheme = u->host = NULL;
	u->path = "";
	u->port = -1;
	p = strchr(u->buf, ':');
	if (!p || p == u->buf)
		return -1;
	*p++ = 0;
	for (e = u->buf; *e; e++)
		*e = (char)((*e >= 'A' && *e <= 'Z') ? *e + 32 : *e);
	u->scheme = u->buf;
	if (strncmp(p, "//", 2))
		return 0;
	h = p + 2;
	e = h + strcspn(h, "/?#");
	/* the path, up to the query: moved before the host is cut */
	if (*e == '/') {
		size_t n = strcspn(e, "?#");

		if ((size_t)(e - u->buf) + n + 2 > sizeof(u->buf))
			n = sizeof(u->buf) - (size_t)(e - u->buf) - 2;
		memmove(e + 1, e, n);
		e[n + 1] = 0;
		u->path = e + 1;
	}
	*e = 0;
	if ((p = strrchr(h, '@')))
		h = p + 1;
	if (*h == '[') {
		p = strchr(h, ']');
		p = p ? p + 1 : h + strlen(h);
	} else {
		p = h + strcspn(h, ":");
	}
	if (*p == ':') {
		*p++ = 0;
		if (*p)
			u->port = atoi(p);
	} else {
		*p = 0;
	}
	for (p = h; *p; p++)
		*p = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
	u->host = h;
	return 0;
}

static int port_of(const struct curl *u)
{
	return u->port >= 0 ? u->port : default_port(u->scheme);
}

/* CSP 3, 6.7.2.6 scheme-part match: a matches b, http https too */
static int scheme_match(const char *a, const char *b)
{
	return !strcasecmp(a, b) ||
		(!strcasecmp(a, "http") && !strcasecmp(b, "https")) ||
		(!strcasecmp(a, "ws") && (!strcasecmp(b, "wss") ||
		 !strcasecmp(b, "http") || !strcasecmp(b, "https"))) ||
		(!strcasecmp(a, "wss") && !strcasecmp(b, "https"));
}

static int network_scheme(const char *s)
{
	return !strcmp(s, "http") || !strcmp(s, "https") ||
		!strcmp(s, "ws") || !strcmp(s, "wss");
}

/* 'self': the same origin, or its secure upgrade */
static int self_match(const struct csp *c, const struct curl *u)
{
	struct curl s;

	if (!c->self || url_parts(c->self, &s) || !s.host || !u->host)
		return 0;
	if (strcmp(s.host, u->host))
		return 0;
	if (!strcmp(s.scheme, u->scheme))
		return port_of(&s) == port_of(u);
	/* http to https, ws, wss: default ports or the same */
	return scheme_match(s.scheme, u->scheme) && network_scheme(u->scheme) &&
		(port_of(&s) == port_of(u) || (u->port < 0 && s.port < 0));
}

/* A host-source or a scheme-source: [scheme:][//]host[:port][/path] */
static int expr_match(const struct csp *c, const char *ex,
	const struct curl *u)
{
	char scheme[32] = "", host[256], port[16] = "", *p;
	const char *e = ex, *path = "";
	size_t n;

	/* scheme-source: "https:" alone */
	n = strcspn(e, ":/");
	if (e[n] == ':' && n < sizeof(scheme) && strncmp(e + n, "://", 3) &&
	    !e[n + 1]) {
		memcpy(scheme, e, n);
		scheme[n] = 0;
		return scheme_match(scheme, u->scheme);
	}
	if (!u->host)
		return 0;	/* data:, blob: only by their scheme */
	if (!strncmp(e + n, "://", 3) && n < sizeof(scheme)) {
		memcpy(scheme, e, n);
		scheme[n] = 0;
		e += n + 3;
	}
	n = strcspn(e, ":/");
	if (n >= sizeof(host))
		return 0;
	memcpy(host, e, n);
	host[n] = 0;
	e += n;
	if (*e == ':') {
		n = strcspn(++e, "/");
		if (n >= sizeof(port))
			return 0;
		memcpy(port, e, n);
		port[n] = 0;
		e += n;
	}
	path = e;
	for (p = host; *p; p++)
		*p = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
	/* the scheme: the expression's, else the page's */
	if (*scheme) {
		if (!scheme_match(scheme, u->scheme))
			return 0;
	} else {
		struct curl s;

		if (c->self && !url_parts(c->self, &s)) {
			if (!scheme_match(s.scheme, u->scheme))
				return 0;
		} else if (!network_scheme(u->scheme)) {
			return 0;
		}
	}
	/* the host: *.example.com covers its subdomains, not itself */
	if (!strcmp(host, "*")) {
		;
	} else if (!strncmp(host, "*.", 2)) {
		size_t hl = strlen(u->host), sl = strlen(host + 1);

		if (hl <= sl || strcmp(u->host + hl - sl, host + 1))
			return 0;
	} else if (strcmp(host, u->host)) {
		return 0;
	}
	/* the port: the one given, else the default of the URL's
	 * scheme (and http's 80 for https's 443: an upgrade) */
	if (!strcmp(port, "*")) {
		;
	} else if (*port) {
		if (atoi(port) != port_of(u))
			return 0;
	} else if (u->port >= 0 && u->port != default_port(u->scheme)) {
		return 0;
	}
	/* the path: a prefix when it ends with '/', else the same */
	if (*path && strcmp(path, "/")) {
		size_t pl = strlen(path);

		if (path[pl - 1] == '/' ? strncmp(u->path, path, pl) :
		    strcmp(u->path, path))
			return 0;
	}
	return 1;
}

/* Does url match the source list? Keywords, nonces and hashes are
 * left to the callers. */
static int list_match_url(const struct csp *c, const struct cspdir *d,
	const char *url)
{
	struct curl u;
	int i;

	if (url_parts(url, &u))
		return 0;
	for (i = 0; i < d->nsrc; i++) {
		const char *s = d->src[i];

		if (!strcmp(s, "*")) {
			if (network_scheme(u.scheme))
				return 1;
			if (c->self) {
				struct curl me;

				if (!url_parts(c->self, &me) &&
				    !strcmp(me.scheme, u.scheme) && u.host)
					return 1;
			}
			continue;
		}
		if (*s == '\'') {
			if (!strcasecmp(s, "'self'") && self_match(c, &u))
				return 1;
			continue;
		}
		if (expr_match(c, s, &u))
			return 1;
	}
	return 0;
}

static int has_keyword(const struct cspdir *d, const char *kw)
{
	int i;

	for (i = 0; i < d->nsrc; i++)
		if (!strcasecmp(d->src[i], kw))
			return 1;
	return 0;
}

static int has_prefix(const struct cspdir *d, const char *pre)
{
	size_t n = strlen(pre);
	int i;

	for (i = 0; i < d->nsrc; i++)
		if (!strncasecmp(d->src[i], pre, n))
			return 1;
	return 0;
}

/* 'nonce-x' with x the element's nonce */
static int nonce_match(const struct cspdir *d, const char *nonce)
{
	int i;

	if (!nonce || !*nonce)
		return 0;
	for (i = 0; i < d->nsrc; i++) {
		const char *s = d->src[i];
		size_t n = strlen(s);

		if (n > 8 && !strncasecmp(s, "'nonce-", 7) && s[n - 1] == '\'' &&
		    strlen(nonce) == n - 8 && !strncmp(s + 7, nonce, n - 8))
			return 1;
	}
	return 0;
}

/* base64 and base64url, padding or none: the same digest */
static int b64_eq(const char *a, size_t na, const char *b, size_t nb)
{
	while (na && a[na - 1] == '=')
		na--;
	while (nb && b[nb - 1] == '=')
		nb--;
	if (na != nb)
		return 0;
	for (; na; na--, a++, b++) {
		char x = *a == '-' ? '+' : *a == '_' ? '/' : *a;
		char y = *b == '-' ? '+' : *b == '_' ? '/' : *b;

		if (x != y)
			return 0;
	}
	return 1;
}

/* 'sha256-...' among the digests the caller made ("sha256-...") */
static int hash_match(const struct cspdir *d, const char *const *hashes)
{
	int i, k;

	for (i = 0; hashes && i < d->nsrc; i++) {
		const char *s = d->src[i], *dash;
		size_t n = strlen(s);

		if (n < 10 || s[0] != '\'' || s[n - 1] != '\'' ||
		    strncasecmp(s + 1, "sha", 3) || !(dash = strchr(s, '-')))
			continue;
		for (k = 0; hashes[k]; k++) {
			const char *h = hashes[k], *hd = strchr(h, '-');

			if (hd && (size_t)(hd - h) == (size_t)(dash - s - 1) &&
			    !strncasecmp(h, s + 1, (size_t)(hd - h)) &&
			    b64_eq(dash + 1, n - (size_t)(dash - s) - 2,
				   hd + 1, strlen(hd + 1)))
				return 1;
		}
	}
	return 0;
}

/* The directive of a policy that governs what, by the fallback lists of
 * CSP 3, 6.8.3; NULL: the policy does not restrict it */
static const struct cspdir *effective(const struct csppol *p, int what)
{
	static const char *const elem[] = { "script-src-elem", "script-src",
		"default-src", NULL };
	static const char *const attr[] = { "script-src-attr", "script-src",
		"default-src", NULL };
	static const char *const worker[] = { "worker-src", "child-src",
		"script-src", "default-src", NULL };
	static const char *const eval[] = { "script-src", "default-src",
		NULL };
	const char *const *l = what == SOIE_CSP_SCRIPT_ATTR ? attr :
		what == SOIE_CSP_WORKER ? worker : what == SOIE_CSP_EVAL ?
		eval : elem;
	int i, k;

	for (k = 0; l[k]; k++)
		for (i = 0; i < p->ndir; i++)
			if (!strcmp(p->dir[i].name, l[k]))
				return &p->dir[i];
	return NULL;
}

/* 'unsafe-inline' counts only without a nonce, a hash or
 * 'strict-dynamic' beside it */
static int inline_ok(const struct cspdir *d)
{
	return has_keyword(d, "'unsafe-inline'") &&
		!has_prefix(d, "'nonce-") && !has_prefix(d, "'sha") &&
		!has_keyword(d, "'strict-dynamic'");
}

static int allows(const struct csp *c, const struct cspdir *d, int what,
	const char *url, const char *nonce, const char *const *hashes,
	int parser)
{
	if (what == SOIE_CSP_EVAL)
		return has_keyword(d, "'unsafe-eval'");
	if (url) {
		/* a script fetched: its nonce, 'strict-dynamic' for those
		 * a script made, else its URL */
		if (what == SOIE_CSP_SCRIPT_ELEM && nonce_match(d, nonce))
			return 1;
		if (what != SOIE_CSP_WORKER &&
		    has_keyword(d, "'strict-dynamic'"))
			return !parser;
		return list_match_url(c, d, url);
	}
	/* inline code: an element's text, an attribute (no nonce: an
	 * attribute's hash only with 'unsafe-hashes') */
	if (inline_ok(d))
		return 1;
	if (what == SOIE_CSP_SCRIPT_ELEM && nonce_match(d, nonce))
		return 1;
	if (what == SOIE_CSP_SCRIPT_ATTR &&
	    !has_keyword(d, "'unsafe-hashes'"))
		return 0;
	return hash_match(d, hashes);
}

int soie_csp_allows(const soie_node *doc, int what, const char *url,
	const char *nonce, const char *const *hashes, int parser,
	const char **directive)
{
	const struct csp *c;
	int i;

	if (directive)
		*directive = NULL;
	if (!doc || doc->type != SOIE_DOCUMENT || !(c = doc->u.doc->csp))
		return 1;
	for (i = 0; i < c->npol; i++) {
		const struct cspdir *d = effective(&c->pol[i], what);

		if (d && !allows(c, d, what, url, nonce, hashes, parser)) {
			if (directive)
				*directive = d->name;
			return 0;
		}
	}
	return 1;
}

int soie_csp_hashes(const soie_node *doc, int what)
{
	const struct csp *c;
	int i, k, r = 0;

	if (!doc || doc->type != SOIE_DOCUMENT || !(c = doc->u.doc->csp))
		return 0;
	for (i = 0; i < c->npol; i++) {
		const struct cspdir *d = effective(&c->pol[i], what);

		for (k = 0; d && k < d->nsrc; k++) {
			const char *s = d->src[k];

			if (!strncasecmp(s, "'sha256-", 8))
				r |= SOIE_CSP_SHA256;
			else if (!strncasecmp(s, "'sha384-", 8))
				r |= SOIE_CSP_SHA384;
			else if (!strncasecmp(s, "'sha512-", 8))
				r |= SOIE_CSP_SHA512;
		}
	}
	return r;
}

static int ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/* One serialized policy, s to e (CSP 3, 2.2.1): directives by ';',
 * the first of a name only */
static void parse_policy(struct csp *c, const char *s, const char *e)
{
	struct csppol p = { NULL, 0 };

	while (s < e) {
		const char *de = s, *t;
		struct cspdir d = { NULL, NULL, 0 };
		int i, dup = 0;

		while (de < e && *de != ';')
			de++;
		while (s < de && ws(*s))
			s++;
		for (t = s; t < de && !ws(*t); t++)
			;
		if (t > s) {
			d.name = xstrndup(s, (size_t)(t - s));
			for (i = 0; d.name[i]; i++)
				d.name[i] = (char)(d.name[i] >= 'A' &&
					d.name[i] <= 'Z' ? d.name[i] + 32 :
					d.name[i]);
			for (i = 0; i < p.ndir; i++)
				if (!strcmp(p.dir[i].name, d.name))
					dup = 1;
		}
		if (d.name && !dup) {
			for (s = t; s < de; s = t) {
				while (s < de && ws(*s))
					s++;
				for (t = s; t < de && !ws(*t); t++)
					;
				if (t == s)
					break;
				d.src = xrealloc(d.src, (size_t)(d.nsrc + 1) *
					sizeof(*d.src));
				d.src[d.nsrc++] = xstrndup(s, (size_t)(t - s));
			}
			/* 'none' matches nothing: a list of it allows none */
			p.dir = xrealloc(p.dir, (size_t)(p.ndir + 1) *
				sizeof(*p.dir));
			p.dir[p.ndir++] = d;
		} else {
			free(d.name);
		}
		s = de < e ? de + 1 : e;
	}
	if (!p.ndir)
		return;
	c->pol = xrealloc(c->pol, (size_t)(c->npol + 1) * sizeof(*c->pol));
	c->pol[c->npol++] = p;
}

static struct csp *csp_of(soie_node *doc, const char *url)
{
	struct docinfo *d = doc->u.doc;

	if (!d->csp) {
		d->csp = xmalloc(sizeof(*d->csp));
		memset(d->csp, 0, sizeof(*d->csp));
	}
	if (url && !d->csp->self)
		d->csp->self = xstrndup(url, strlen(url));
	return d->csp;
}

void soie_document_add_csp(soie_node *doc, const char *url,
	const char *policy, int meta)
{
	struct csp *c;
	const char *s, *e;

	if (!doc || doc->type != SOIE_DOCUMENT || !policy)
		return;
	c = csp_of(doc, url);
	if (meta) {
		/* one policy: a comma is no separator in <meta> */
		parse_policy(c, policy, policy + strlen(policy));
		return;
	}
	for (s = policy; *s; s = *e ? e + 1 : e) {
		e = s + strcspn(s, ",");
		parse_policy(c, s, e);
	}
}

void soie_document_csp_headers(soie_node *doc, const char *url,
	const char *headers)
{
	const char *h, *v, *e;
	char *one;

	for (h = headers; h && *h; h = strchr(h, '\n') ?
	     strchr(h, '\n') + 1 : NULL) {
		if (strncasecmp(h, "content-security-policy:", 24))
			continue;
		v = h + 24;
		e = v + strcspn(v, "\r\n");
		one = xstrndup(v, (size_t)(e - v));
		soie_document_add_csp(doc, url, one, 0);
		free(one);
	}
}

int soie_document_has_csp(const soie_node *doc)
{
	return doc && doc->type == SOIE_DOCUMENT && doc->u.doc->csp &&
		doc->u.doc->csp->npol > 0;
}

void csp_free(struct csp *c)
{
	int i, k, j;

	if (!c)
		return;
	for (i = 0; i < c->npol; i++) {
		for (k = 0; k < c->pol[i].ndir; k++) {
			struct cspdir *d = &c->pol[i].dir[k];

			for (j = 0; j < d->nsrc; j++)
				free(d->src[j]);
			free(d->src);
			free(d->name);
		}
		free(c->pol[i].dir);
	}
	free(c->pol);
	free(c->self);
	free(c);
}
