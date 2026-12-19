/*
 * Networking for the browser: HTTP/1.1 over TCP or TLS (GnuTLS, system
 * trust store, SNI, certificate and host name checks), redirects,
 * chunked bodies, gzip and deflate, file:// and data: URLs. Cookies, request
 * filters and other URL schemes come from the extensions.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#ifndef SOIE_NO_TLS
#include <gnutls/gnutls.h>
#endif
#include <zlib.h>
#ifdef SOIE_BROTLI
#include <brotli/decode.h>
#endif
#include "net.h"
#include "cache.h"
#include "debug.h"

/* Errors a page may show: marked for po/, translated where shown */
#define N_(s) s

#define TIMEOUT_MS 20000
#define NEXT_MS 3000		/* connecting, with other addresses left */
#define MAX_BODY (256u << 20)	/* response bodies, files */
#define MAX_INFLATED (64u << 20)	/* what gzip may grow into */

#ifndef SOIE_NO_TLS
static gnutls_certificate_credentials_t creds;

static int tls_ok;

static void tls_setup(void)
{
	if (gnutls_global_init() < 0 ||
	    gnutls_certificate_allocate_credentials(&creds) < 0)
		return;
	if (gnutls_certificate_set_x509_system_trust(creds) <= 0) {
		const char *pfx = getenv("PREFIX");
		char ca[1024];
		int ok = 0;
		if (pfx && *pfx) {
			snprintf(ca, sizeof(ca), "%s/etc/tls/cert.pem", pfx);
			if (gnutls_certificate_set_x509_trust_file(creds, ca,
			    GNUTLS_X509_FMT_PEM) > 0)
				ok = 1;
		}
		if (!ok) {
			static const char *const ca_paths[] = {
				"/etc/ssl/certs/ca-certificates.crt",
				"/etc/pki/tls/certs/ca-bundle.crt",
				"/usr/local/share/certs/ca-root-nss.crt",
				"/etc/ssl/cert.pem",
				NULL
			};
			for (int ci = 0; ca_paths[ci]; ci++) {
				if (gnutls_certificate_set_x509_trust_file(creds,
				    ca_paths[ci], GNUTLS_X509_FMT_PEM) > 0)
					break;
			}
		}
	}
	tls_ok = 1;
}

static int tls_init(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;

	pthread_once(&once, tls_setup);
	return tls_ok;
}
#endif

struct conn {
	int fd;
#ifndef SOIE_NO_TLS
	gnutls_session_t tls;
#else
	void *tls;
#endif
	int level;
};

static void set_error(struct response *r, const char *msg)
{
	snprintf(r->error, sizeof(r->error), "%s", msg);
}

/*
 * The private network guard: where an address is. 0.0.0.0 reaches this
 * machine on Linux; 100.64/10 is the operators' NAT and the VPNs'
 * (Tailscale): their machines are a local network too.
 */
static int address_level(const struct sockaddr *sa)
{
	static const unsigned char mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0xff, 0xff };
	const unsigned char *b;

	if (sa->sa_family == AF_INET) {
		b = (const unsigned char *)
			&((const struct sockaddr_in *)sa)->sin_addr;
	} else if (sa->sa_family == AF_INET6) {
		int i, zero = 1;

		b = ((const struct sockaddr_in6 *)sa)->sin6_addr.s6_addr;
		if (memcmp(b, mapped, 12)) {
			for (i = 0; i < 15; i++)
				zero &= !b[i];
			if (zero && b[15] <= 1)
				return NET_LOOPBACK;	/* ::1, :: */
			/* fc00::/7 unique local, fe80::/10 link local,
			 * fec0::/10 the old site local */
			if ((b[0] & 0xfe) == 0xfc ||
			    (b[0] == 0xfe && (b[1] & 0x80)))
				return NET_LAN;
			return NET_PUBLIC;
		}
		b += 12;	/* ::ffff:a.b.c.d is IPv4 */
	} else {
		return NET_LOOPBACK;
	}
	if (b[0] == 127 || b[0] == 0)
		return NET_LOOPBACK;
	if (b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) ||
	    (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254) ||
	    (b[0] == 100 && (b[1] & 0xc0) == 64))
		return NET_LAN;
	return NET_PUBLIC;
}

/* The most private level a request may reach */
static int level_max(int flags)
{
	return flags & SOIE_REQ_NO_LAN ? NET_PUBLIC :
		flags & SOIE_REQ_NO_LOOPBACK ? NET_LAN : NET_LOOPBACK;
}

/* Connect with a timeout, to an address no more private than max; the
 * level of the one connected to in *level. */
static int dial(const char *host, const char *port, int max, int *level,
	struct response *r)
{
	struct addrinfo hints, *res, *a;
	int fd = -1, err, refused = 0, tried = 0;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if ((err = getaddrinfo(host, port, &hints, &res))) {
		set_error(r, gai_strerror(err));
		return -1;
	}
	for (a = res; a; a = a->ai_next) {
		struct pollfd p;
		int flags, soerr = 0, l = address_level(a->ai_addr);
		socklen_t len = sizeof(soerr);

		/* checked here, on the address itself: a name that said
		 * public a minute ago may say 127.0.0.1 now */
		if (l > max) {
			refused = 1;
			continue;
		}
		tried = 1;
		fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
		if (fd < 0)
			continue;
		flags = fcntl(fd, F_GETFL);
		fcntl(fd, F_SETFL, flags | O_NONBLOCK);
		if (connect(fd, a->ai_addr, a->ai_addrlen) && errno !=
		    EINPROGRESS) {
			close(fd);
			fd = -1;
			continue;
		}
		p.fd = fd;
		p.events = POLLOUT;
		/* an address that does not answer (an IPv6 route that goes
		 * nowhere): the next one after a few seconds, not 20 */
		if (poll(&p, 1, a->ai_next ? NEXT_MS : TIMEOUT_MS) == 1 &&
		    !getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) &&
		    !soerr) {
			fcntl(fd, F_SETFL, flags);
			*level = l;
			break;
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	if (fd < 0 && refused && !tried) {
		debug(1, "private network guard: %s refused", host);
		set_error(r, max == NET_PUBLIC ?
			N_("a public page may not reach the local network") :
			N_("a local network page may not reach this machine"));
	} else if (fd < 0) {
		set_error(r, N_("could not connect"));
	}
	return fd;
}

static int conn_write(struct conn *c, const char *s, size_t n)
{
	while (n) {
#ifndef SOIE_NO_TLS
		ssize_t k = c->tls ? gnutls_record_send(c->tls, s, n) :
			write(c->fd, s, n);

		if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED ||
		    (k < 0 && !c->tls && errno == EINTR))
			continue;
#else
		ssize_t k = write(c->fd, s, n);

		if (k < 0 && errno == EINTR)
			continue;
#endif
		if (k <= 0)
			return -1;
		s += k;
		n -= (size_t)k;
	}
	return 0;
}

static ssize_t conn_read(struct conn *c, char *s, size_t n)
{
	struct pollfd p;
	ssize_t k;

	for (;;) {
#ifndef SOIE_NO_TLS
		if (!c->tls || !gnutls_record_check_pending(c->tls)) {
			p.fd = c->fd;
			p.events = POLLIN;
			if (poll(&p, 1, TIMEOUT_MS) != 1)
				return -1;
		}
		k = c->tls ? gnutls_record_recv(c->tls, s, n) :
			read(c->fd, s, n);
		if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED)
			continue;
		if (k == GNUTLS_E_PREMATURE_TERMINATION)
			return 0;
#else
		p.fd = c->fd;
		p.events = POLLIN;
		if (poll(&p, 1, TIMEOUT_MS) != 1)
			return -1;
		k = read(c->fd, s, n);
		if (k < 0 && errno == EINTR)
			continue;
#endif
		return k;
	}
}

static int tls_start(struct conn *c, const char *host, struct response *r)
{
#ifndef SOIE_NO_TLS
	int ret;

	if (!tls_init()) {
		set_error(r, N_("TLS unavailable"));
		return -1;
	}
	gnutls_init(&c->tls, GNUTLS_CLIENT);
	gnutls_set_default_priority(c->tls);
	gnutls_credentials_set(c->tls, GNUTLS_CRD_CERTIFICATE, creds);
	gnutls_server_name_set(c->tls, GNUTLS_NAME_DNS, host, strlen(host));
	gnutls_session_set_verify_cert(c->tls, host, 0);
	gnutls_transport_set_int(c->tls, c->fd);
	gnutls_handshake_set_timeout(c->tls, TIMEOUT_MS);
	do
		ret = gnutls_handshake(c->tls);
	while (ret < 0 && !gnutls_error_is_fatal(ret));
	if (ret < 0) {
		set_error(r, gnutls_strerror(ret));
		return -1;
	}
	return 0;
#else
	(void)c;
	(void)host;
	set_error(r, N_("HTTPS disabled (built without GnuTLS)"));
	return -1;
#endif
}

static void conn_close(struct conn *c)
{
#ifndef SOIE_NO_TLS
	if (c->tls) {
		gnutls_bye(c->tls, GNUTLS_SHUT_WR);
		gnutls_deinit(c->tls);
	}
#endif
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
	c->tls = NULL;
}

/* URL pieces */

struct url {
	char scheme[16], host[256], port[8];
	char *path;		/* path and query, malloc'ed */
};

static int parse_url(const char *u, struct url *p)
{
	const char *s = strstr(u, "://"), *h, *e, *colon;
	size_t n;

	memset(p, 0, sizeof(*p));
	if (!s || (size_t)(s - u) >= sizeof(p->scheme))
		return -1;
	memcpy(p->scheme, u, (size_t)(s - u));
	h = s + 3;
	for (e = h; *e && *e != '/' && *e != '?' && *e != '#'; e++)
		;
	colon = memchr(h, ':', (size_t)(e - h));
	n = (size_t)((colon ? colon : e) - h);
	if (memchr(h, '@', (size_t)(e - h)))
		return -1;	/* no credentials in URLs */
	if (!n || n >= sizeof(p->host) ||
	    strspn(h, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"0123456789.-_") < n)
		return -1;	/* only a host name goes on the wire */
	memcpy(p->host, h, n);
	if (colon && (size_t)(e - colon - 1) < sizeof(p->port) &&
	    e - colon > 1 &&
	    strspn(colon + 1, "0123456789") == (size_t)(e - colon - 1))
		memcpy(p->port, colon + 1, (size_t)(e - colon - 1));
	else if (colon)
		return -1;
	else
		strcpy(p->port, !strcmp(p->scheme, "https") ? "443" : "80");
	/* the request target: controls, spaces and 8-bit bytes encoded,
	 * so that nothing typed or pasted can end the request line */
	n = strcspn(e, "#");
	p->path = malloc(n * 3 + 2);
	if (!p->path)
		return -1;
	{
		char *o = p->path;
		size_t i;

		if (*e != '/')
			*o++ = '/';
		for (i = 0; i < n; i++) {
			unsigned char c = (unsigned char)e[i];

			if (c <= 0x20 || c >= 0x7f) {
				sprintf(o, "%%%02X", c);
				o += 3;
			} else {
				*o++ = (char)c;
			}
		}
		*o = '\0';
	}
	return 0;
}

/* Byte buffer */

static void grow(struct response *r, size_t more)
{
	if (r->len + more + 1 > r->cap) {
		while (r->len + more + 1 > r->cap)
			r->cap = r->cap ? r->cap * 2 : 16384;
		r->body = realloc(r->body, r->cap);
		if (!r->body)
			abort();
	}
}

static void add(struct response *r, const char *s, size_t n)
{
	grow(r, n);
	memcpy(r->body + r->len, s, n);
	r->len += n;
	r->body[r->len] = '\0';
}

static void adds(struct response *r, const char *s)
{
	add(r, s, strlen(s));
}

static const char *header(const char *h, const char *name)
{
	size_t n = strlen(name);

	for (; h && *h; h = strchr(h, '\n') ? strchr(h, '\n') + 1 : NULL)
		if (!strncasecmp(h, name, n) && h[n] == ':') {
			h += n + 1;
			while (*h == ' ' || *h == '\t')
				h++;
			return h;
		}
	return NULL;
}

static size_t header_len(const char *v)
{
	size_t n = strcspn(v, "\r\n");

	while (n && (v[n - 1] == ' ' || v[n - 1] == '\t'))
		n--;
	return n;
}

/*
 * Where a chunked body ends (just past its last CRLF), or 0 while it is
 * incomplete; *pos keeps the parsing between calls.
 */
static size_t chunked_end(const char *s, size_t n, size_t *pos)
{
	size_t p = *pos, size;
	const char *e;
	char *num_end;

	for (;;) {
		e = memchr(s + p, '\n', n - p);
		if (!e)
			return 0;
		size = strtoul(s + p, &num_end, 16);
		if (num_end == s + p)
			return (size_t)-1;	/* not a chunk size */
		if (!size) {
			/* trailers, then an empty line */
			p = (size_t)(e - s) + 1;
			for (;;) {
				e = memchr(s + p, '\n', n - p);
				if (!e)
					return 0;
				if (e == s + p || (e == s + p + 1 &&
				    s[p] == '\r'))
					return (size_t)(e - s) + 1;
				p = (size_t)(e - s) + 1;
			}
		}
		p = (size_t)(e - s) + 1;
		if (size > MAX_BODY)
			return (size_t)-1;	/* no chunk is that big */
		if (n - p < size + 2)
			return 0;
		if (s[p + size] != '\r' || s[p + size + 1] != '\n')
			return (size_t)-1;	/* data not followed by CRLF */
		p += size + 2;
		*pos = p;
	}
}

/* A token in a header's comma separated list ("close", "chunked") */
static int has_token(const char *v, size_t len, const char *tok)
{
	size_t n = strlen(tok), i = 0, k;

	while (i < len) {
		while (i < len && (v[i] == ' ' || v[i] == '\t' || v[i] == ','))
			i++;
		for (k = i; k < len && v[k] != ','; k++)
			;
		while (k > i && (v[k - 1] == ' ' || v[k - 1] == '\t'))
			k--;
		if (k - i == n && !strncasecmp(v + i, tok, n))
			return 1;
		while (i < len && v[i] != ',')
			i++;
	}
	return 0;
}

/* The last token of a list: Transfer-Encoding ends with chunked */
static int last_token(const char *v, size_t len, const char *tok)
{
	size_t n = strlen(tok), k = len;

	while (k && (v[k - 1] == ' ' || v[k - 1] == '\t'))
		k--;
	return k >= n && !strncasecmp(v + k - n, tok, n) &&
		(k == n || v[k - n - 1] == ',' || v[k - n - 1] == ' ' ||
		 v[k - n - 1] == '\t');
}

/* A film or a tune the media extension plays, not sent as a file to
 * keep: opened by its address, it gets a page that plays it. */
static int media_shown(const char *h)
{
	const char *v = header(h, "Content-Disposition");
	char type[128];
	size_t n;

	if ((v && !strncasecmp(v, "attachment", 10)) ||
	    !(v = header(h, "Content-Type")))
		return 0;
	n = strcspn(v, "; \t\r\n");
	snprintf(type, sizeof(type), "%.*s", (int)(n < sizeof(type) ? n :
		sizeof(type) - 1), v);
	return (!strncasecmp(type, "video/", 6) ||
		!strncasecmp(type, "audio/", 6)) && soie_media_can_play(type);
}

int net_shown(const char *h)
{
	const char *v = header(h, "Content-Disposition");
	char type[128];
	size_t n;

	if (v && !strncasecmp(v, "attachment", 10))
		return 0;
	if (!(v = header(h, "Content-Type")))
		return 1;
	n = strcspn(v, "; \t\r\n");
	snprintf(type, sizeof(type), "%.*s", (int)(n < sizeof(type) ? n :
		sizeof(type) - 1), v);
	return !*type || !strncasecmp(type, "text/", 5) ||
		!strncasecmp(type, "image/", 6) || strstr(type, "html") ||
		strstr(type, "xml") || strstr(type, "json") ||
		strstr(type, "javascript") || media_shown(h);
}

/*
 * Iframes: may a page be shown in another's? CSP frame-ancestors (CSP 3
 * 7.7.3, a source list each ancestor must match), else X-Frame-Options
 * (RFC 7034: DENY, SAMEORIGIN; anything else is ignored, as browsers
 * do). Paths in sources are not looked at: a source with one matches
 * the whole host, more than browsers allow, never less.
 */

static int same_origin(const char *a, const char *b);

/* Does the ancestor at a match source src (len bytes) of the policy of
 * the page at self? */
static int source_match(const char *src, size_t len, const char *a,
	const char *self)
{
	struct url u;
	char host[256], port[8] = "";
	const char *p = src, *e = src + len, *h, *c;
	size_t sl = 0;
	int ok, web;

	if (len == 6 && !strncasecmp(src, "'self'", 6))
		return same_origin(a, self);
	if (*src == '\'')
		return 0;	/* 'none', nonces, hashes: no ancestor */
	if (parse_url(a, &u))
		return 0;
	web = !strcasecmp(u.scheme, "http") || !strcasecmp(u.scheme, "https");
	free(u.path);
	if (len == 1 && *src == '*')
		return web;
	/* a scheme alone, "https:"; http: allows https too */
	if (src[len - 1] == ':' && !memchr(src, '/', len))
		return (len - 1 == strlen(u.scheme) &&
			!strncasecmp(src, u.scheme, len - 1)) ||
			(len == 5 && !strncasecmp(src, "http:", 5) &&
			 !strcasecmp(u.scheme, "https"));
	/* [scheme://]host[:port][/path] */
	if ((h = strstr(src, "://")) && h < e) {
		sl = (size_t)(h - src);
		if (!(sl == strlen(u.scheme) && !strncasecmp(src, u.scheme,
		    sl)) && !(sl == 4 && !strncasecmp(src, "http", 4) &&
		    !strcasecmp(u.scheme, "https")))
			return 0;
		p = h + 3;
	} else if (!web) {
		return 0;
	}
	for (h = p; h < e && *h != ':' && *h != '/'; h++)
		;
	if ((size_t)(h - p) >= sizeof(host) || h == p)
		return 0;
	memcpy(host, p, (size_t)(h - p));
	host[h - p] = '\0';
	if (h < e && *h == ':') {
		for (c = ++h; c < e && *c != '/'; c++)
			;
		if ((size_t)(c - h) >= sizeof(port))
			return 0;
		memcpy(port, h, (size_t)(c - h));
		port[c - h] = '\0';
	}
	if (*host == '*' && host[1] == '.') {
		size_t k = strlen(host + 1), m = strlen(u.host);

		/* *.example.com: its subdomains, not example.com */
		ok = m > k && !strcasecmp(u.host + m - k, host + 1);
	} else {
		ok = !strcasecmp(u.host, host);
	}
	if (ok && strcmp(port, "*")) {
		/* no port: the scheme's (of the source, else the page's) */
		if (!*port)
			strcpy(port, sl ? (sl == 5 && !strncasecmp(src,
				"https", 5) ? "443" : "80") :
				!strcasecmp(u.scheme, "https") ? "443" : "80");
		ok = !strcmp(port, u.port) || (!strcmp(port, "80") &&
			!strcmp(u.port, "443") && !strcasecmp(u.scheme,
			"https"));
	}
	return ok;
}

/* A frame-ancestors directive, v its sources: do all ancestors match? */
static int ancestors_match(const char *v, size_t len, const char *self,
	const char *const *anc, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		size_t k = 0, b;
		int ok = 0;

		while (k < len && !ok) {
			while (k < len && (v[k] == ' ' || v[k] == '\t'))
				k++;
			b = k;
			while (k < len && v[k] != ' ' && v[k] != '\t')
				k++;
			if (k > b)
				ok = source_match(v + b, k - b, anc[i], self);
		}
		if (!ok)
			return 0;
	}
	return 1;
}

/* The frame-ancestors policies in the CSP headers: -1 none, else 0 or 1 */
static int csp_ancestors(const char *h, const char *self,
	const char *const *anc, int n)
{
	int found = -1;

	for (; h && *h; h = strchr(h, '\n') ? strchr(h, '\n') + 1 : NULL) {
		const char *v, *e, *d;

		if (strncasecmp(h, "content-security-policy:", 24))
			continue;
		v = h + 24;
		e = v + strcspn(v, "\r\n");
		/* policies by commas, directives by semicolons */
		for (d = v; d < e; ) {
			const char *de = d, *name;
			size_t nl;

			while (de < e && *de != ';' && *de != ',')
				de++;
			while (d < de && (*d == ' ' || *d == '\t'))
				d++;
			name = d;
			while (d < de && *d != ' ' && *d != '\t')
				d++;
			nl = (size_t)(d - name);
			if (nl == 15 && !strncasecmp(name, "frame-ancestors",
			    15)) {
				if (!ancestors_match(d, (size_t)(de - d), self,
				    anc, n))
					return 0;
				found = 1;
			}
			d = de < e ? de + 1 : e;
		}
	}
	return found;
}

int net_framable(const char *h, const char *url, const char *const *anc,
	int n)
{
	const char *v;
	int c = csp_ancestors(h, url, anc, n), i;

	if (c >= 0)
		return c;
	for (; h && (v = header(h, "X-Frame-Options")); h = v) {
		size_t len = header_len(v);

		if (has_token(v, len, "deny"))
			return 0;
		if (has_token(v, len, "sameorigin"))
			for (i = 0; i < n; i++)
				if (!same_origin(anc[i], url))
					return 0;
	}
	return 1;
}

/* Downloads: the body bytes read so far to the file, at most up to
 * want with a Content-Length; -1 when the file cannot take them. */
static int dl_flush(struct response *raw, size_t head, size_t *streamed,
	int mode, size_t want)
{
	struct download *d = raw->dl;
	size_t n = raw->len - head, off = 0;
	ssize_t k;

	if (mode == 1 && *streamed + n > want)
		n = want - *streamed;
	while (off < n) {
		k = write(d->fd, raw->body + head + off, n - off);
		if (k <= 0) {
			if (k < 0 && errno == EINTR)
				continue;
			return -1;
		}
		off += (size_t)k;
	}
	*streamed += n;
	d->got = (long long)*streamed;
	raw->len = head;
	raw->body[head] = '\0';
	return 0;
}

/*
 * Read one response, headers and raw body, framed as HTTP/1.1 says:
 * chunked, Content-Length, nothing (HEAD, 204, 304), or until the peer
 * closes. *reuse: the connection can carry another request, only when
 * the frame is sure and nothing past it was read. Headers are looked
 * up in the header block only, never in the body. With raw->dl, a
 * body not shown goes to the file instead (identity bodies only:
 * chunked or compressed ones stay in memory).
 */
static int read_response(struct conn *c, struct response *raw,
	const char *method, int *reuse)
{
	char buf[16384], *hb = NULL;
	const char *v;
	size_t head = 0, want = 0, pos = 0, end, n, streamed = 0;
	ssize_t k;
	int status = 0, mode = 0, have = 0;	/* 0 close, 1 length, 2 chunked */
	int stream = 0;

	*reuse = 0;
	for (;;) {
		if (stream && raw->dl->cancel) {
			free(hb);
			return -1;
		}
		if (!have && raw->len && (v = strstr(raw->body, "\r\n\r\n"))) {
			head = (size_t)(v - raw->body) + 4;
			if (sscanf(raw->body, "HTTP/%*s %d", &status) == 1 &&
			    status >= 100 && status < 200) {
				/* 100 Continue and friends: skip */
				memmove(raw->body, raw->body + head,
					raw->len - head + 1);
				raw->len -= head;
				continue;
			}
			have = 1;
			hb = strndup(raw->body, head);
			if (!hb)
				abort();
			*reuse = !strncmp(hb, "HTTP/1.1", 8);
			if ((v = header(hb, "Connection"))) {
				n = header_len(v);
				if (has_token(v, n, "close"))
					*reuse = 0;
				else if (has_token(v, n, "keep-alive"))
					*reuse = 1;
			}
			if (!strcmp(method, "HEAD") || status == 204 ||
			    status == 304) {
				mode = 1;
				want = 0;
			} else if ((v = header(hb, "Transfer-Encoding"))) {
				/* chunked last, or the body ends with the
				 * connection; with a Content-Length too, the
				 * connection is not kept (RFC 9112 6.1) */
				mode = last_token(v, header_len(v), "chunked") ?
					2 : 0;
				if (!mode || header(hb, "Content-Length"))
					*reuse = 0;
			} else if ((v = header(hb, "Content-Length"))) {
				const char *l, *w;

				n = header_len(v);
				mode = n && n < 10 &&
					strspn(v, "0123456789") == n;
				want = mode ? strtoul(v, NULL, 10) : 0;
				if (want > MAX_BODY)
					mode = 0;
				/* every Content-Length must say the same */
				for (l = strchr(hb, '\n'); l && mode;
				     l = strchr(l + 1, '\n')) {
					if (strncasecmp(l + 1, "Content-Length:",
					    15))
						continue;
					for (w = l + 16; *w == ' ' || *w == '\t';
					     w++)
						;
					if (header_len(w) != n ||
					    strncmp(w, v, n))
						mode = 0;
				}
				if (!mode)
					*reuse = 0;
			} else {
				mode = 0;
				*reuse = 0;
			}
			if (raw->dl && status / 100 == 2 &&
			    !strcmp(method, "GET") && media_shown(hb)) {
				/* its page asks for it again, by ranges, as
				 * it plays: none of its bytes here */
				*reuse = 0;
				raw->len = head;
				raw->body[raw->len] = '\0';
				raw->cut = 1;
				free(hb);
				return 0;
			}
			if (raw->dl && status / 100 == 2 && mode != 2 &&
			    strcmp(method, "HEAD") &&
			    !header(hb, "Content-Encoding") && !net_shown(hb) &&
			    (raw->dl->fd = mkstemp(raw->dl->path)) >= 0) {
				/* mkstemp() made it 0600: a file as others */
				fchmod(raw->dl->fd, 0644);
				raw->dl->headers = strdup(hb);
				v = header(hb, "Content-Length");
				raw->dl->total = v ? strtoll(v, NULL, 10) : -1;
				raw->dl->state = DL_STREAMING;
				stream = 1;
			}
		}
		if (stream && raw->len > head &&
		    dl_flush(raw, head, &streamed, mode, want)) {
			free(hb);
			return -1;
		}
		if (have && mode == 1 && streamed + raw->len - head >= want) {
			if (streamed + raw->len - head > want)
				*reuse = 0;	/* more than ours: drop it */
			raw->len = head + want - streamed;
			raw->body[raw->len] = '\0';
			free(hb);
			return 0;
		}
		if (have && mode == 2) {
			end = chunked_end(raw->body + head, raw->len - head,
				&pos);
			if (end == (size_t)-1) {
				*reuse = 0;
				free(hb);
				return 0;
			}
			if (end) {
				if (head + end < raw->len)
					*reuse = 0;
				raw->len = head + end;
				raw->body[raw->len] = '\0';
				free(hb);
				return 0;
			}
		}
		k = conn_read(c, buf, sizeof(buf));
		if (k <= 0) {
			/* the peer closed: fine when that frames the body;
			 * before a Content-Length or the last chunk, it is
			 * a body cut short */
			*reuse = 0;
			free(hb);
			if (have && mode)
				raw->cut = 1;
			return raw->len && have ? 0 : -1;
		}
		add(raw, buf, (size_t)k);
		if (raw->len > MAX_BODY) {
			*reuse = 0;
			free(hb);
			return -1;
		}
	}
}

/* Idle connections, kept for the next request to the same server */
#define POOL 16
#define POOL_IDLE 30		/* seconds */

static struct {
	char key[300];
	struct conn c;
	time_t since;
} pool[POOL];
static int npool;
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;

/* A pooled connection to key, no more private than max (the guard: it
 * may have been opened for another page), still open, or -1. */
static int pool_take(const char *key, int max, struct conn *c)
{
	struct pollfd p;
	time_t now = time(NULL);
	int i, found = -1;

	pthread_mutex_lock(&pool_lock);
	/* the old ones go first: the last entry fills their place, it
	 * cannot be the one found, else it would be given and kept */
	for (i = npool - 1; i >= 0; i--)
		if (now - pool[i].since > POOL_IDLE) {
			conn_close(&pool[i].c);
			pool[i] = pool[--npool];
		}
	for (i = npool - 1; i >= 0 && found < 0; i--)
		if (!strcmp(pool[i].key, key) && pool[i].c.level <= max)
			found = i;
	if (found >= 0) {
		*c = pool[found].c;
		pool[found] = pool[--npool];
	}
	pthread_mutex_unlock(&pool_lock);
	if (found < 0)
		return -1;
	/* readable while idle: closed by the server, or garbage; but a
	 * TLS 1.3 server sends its session tickets once the handshake is
	 * over, and a connection opened ahead (net_preconnect()) has them
	 * waiting: read, they leave nothing to the application */
	p.fd = c->fd;
	p.events = POLLIN;
	while (poll(&p, 1, 0) != 0) {
		int flags = fcntl(c->fd, F_GETFL);
		ssize_t k = 0;
		char b;

#ifndef SOIE_NO_TLS
		if (c->tls) {
			fcntl(c->fd, F_SETFL, flags | O_NONBLOCK);
			k = gnutls_record_recv(c->tls, &b, 1);
			fcntl(c->fd, F_SETFL, flags);
		}
		if (k != GNUTLS_E_AGAIN) {
#else
		(void)flags; (void)k; (void)b;
		{
#endif
			conn_close(c);
			return -1;
		}
	}
	return 0;
}

/* Idle connections to key in the pool */
static int pool_count(const char *key)
{
	int i, n = 0;

	pthread_mutex_lock(&pool_lock);
	for (i = 0; i < npool; i++)
		n += !strcmp(pool[i].key, key);
	pthread_mutex_unlock(&pool_lock);
	return n;
}

static void pool_put(const char *key, struct conn *c)
{
	int i, old = 0;

	pthread_mutex_lock(&pool_lock);
	if (npool == POOL) {
		for (i = 1; i < npool; i++)
			if (pool[i].since < pool[old].since)
				old = i;
		conn_close(&pool[old].c);
		pool[old] = pool[--npool];
	}
	snprintf(pool[npool].key, sizeof(pool[npool].key), "%s", key);
	pool[npool].c = *c;
	pool[npool].since = time(NULL);
	npool++;
	pthread_mutex_unlock(&pool_lock);
}

int net_preconnect(const char *url, int n)
{
	struct conn c = { -1, NULL, 0 };
	struct response r;
	struct url u;
	char key[300];

	if (parse_url(url, &u))
		return -1;
	snprintf(key, sizeof(key), "%s://%s:%s", u.scheme, u.host, u.port);
	if (pool_count(key) >= n)
		return 0;
	memset(&r, 0, sizeof(r));
	c.fd = dial(u.host, u.port, NET_LOOPBACK, &c.level, &r);
	if (c.fd < 0)
		return -1;
	if (!strcmp(u.scheme, "https") && tls_start(&c, u.host, &r)) {
		conn_close(&c);
		return -1;
	}
	pool_put(key, &c);
	return 0;
}

static int dechunk(struct response *r, const char *s, size_t n)
{
	const char *end = s + n;

	while (s < end) {
		char *e;
		unsigned long size = strtoul(s, &e, 16);

		if (e == s)
			return -1;
		s = memchr(e, '\n', (size_t)(end - e));
		if (!s)
			return -1;
		s++;
		if (!size)
			return 0;
		if (size > (size_t)(end - s))
			size = (size_t)(end - s);
		add(r, s, size);
		s += size;
		if (s < end && *s == '\r')
			s++;
		if (s < end && *s == '\n')
			s++;
	}
	return 0;
}

static int inflate_body(struct response *r)
{
	z_stream z;
	struct response out;
	char buf[16384];
	int ret, raw = 0;

	memset(&z, 0, sizeof(z));
	memset(&out, 0, sizeof(out));
	if (inflateInit2(&z, 15 + 32) != Z_OK)	/* gzip or zlib */
		return -1;
	z.next_in = (unsigned char *)r->body;
	z.avail_in = (unsigned)r->len;
	do {
		z.next_out = (unsigned char *)buf;
		z.avail_out = sizeof(buf);
		ret = inflate(&z, Z_NO_FLUSH);
		if (ret == Z_DATA_ERROR && !out.len && !raw) {
			/* raw deflate, as some servers send: tried once (a
			 * body that is neither came back here for ever) */
			raw = 1;
			inflateEnd(&z);
			memset(&z, 0, sizeof(z));
			inflateInit2(&z, -15);
			z.next_in = (unsigned char *)r->body;
			z.avail_in = (unsigned)r->len;
			ret = Z_OK;
			continue;
		}
		if (ret != Z_OK && ret != Z_STREAM_END)
			break;
		add(&out, buf, sizeof(buf) - z.avail_out);
		if (out.len > MAX_INFLATED) {
			/* a compression bomb */
			inflateEnd(&z);
			free(out.body);
			return -1;
		}
	} while (ret != Z_STREAM_END && z.avail_in);
	inflateEnd(&z);
	if (ret != Z_OK && ret != Z_STREAM_END && !out.len && r->len) {
		/* not compressed at all, whatever the header says (an
		 * error page of a proxy): as it came */
		free(out.body);
		return 0;
	}
	free(r->body);
	r->body = out.body;
	r->len = out.len;
	r->cap = out.cap;
	return 0;
}

#ifdef SOIE_BROTLI
/* Content-Encoding: br, with gzip's limit and gzip's leniency */
static int brotli_body(struct response *r)
{
	BrotliDecoderState *st = BrotliDecoderCreateInstance(NULL, NULL, NULL);
	BrotliDecoderResult res;
	struct response out;
	const uint8_t *in = (const uint8_t *)r->body;
	uint8_t buf[16384], *o;
	size_t nin = r->len, nout;

	if (!st)
		return -1;
	memset(&out, 0, sizeof(out));
	do {
		o = buf;
		nout = sizeof(buf);
		res = BrotliDecoderDecompressStream(st, &nin, &in, &nout, &o,
			NULL);
		add(&out, (char *)buf, sizeof(buf) - nout);
		if (out.len > MAX_INFLATED) {
			/* a compression bomb */
			BrotliDecoderDestroyInstance(st);
			free(out.body);
			return -1;
		}
	} while (res == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
	BrotliDecoderDestroyInstance(st);
	if (res != BROTLI_DECODER_RESULT_SUCCESS && !out.len && r->len) {
		/* not brotli, whatever the header says: as it came */
		free(out.body);
		return 0;
	}
	/* a cut stream keeps what came, as a cut gzip does */
	free(r->body);
	r->body = out.body;
	r->len = out.len;
	r->cap = out.cap;
	return 0;
}
#endif

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ?
		c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The path of a file:// URL: without its query and fragment (a local
 * page opened at #anchor is the same file), percent-decoded. A Range
 * header (bytes=from-to, what the media player asks, 1 MB at a time)
 * is answered as a server would: a film is not read whole to play. */
static int fetch_file(const char *url, const char *headers,
	struct response *r)
{
	char path[4096];
	FILE *f;
	struct stat st;
	char buf[16384];
	size_t k, n = 0;
	const char *p, *range = NULL;
	long long from = 0, to = -1;

	for (p = url + 7; *p && *p != '#' && *p != '?' &&
	     n < sizeof(path) - 1; p++) {
		if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0 &&
		    (hexval(p[1]) || hexval(p[2]))) {
			path[n++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
			p += 2;
		} else {
			path[n++] = *p;
		}
	}
	path[n] = 0;
	f = fopen(path, "rb");
	if (!f) {
		set_error(r, strerror(errno));
		return -1;
	}
	for (p = headers; p && *p && !range; p = strchr(p, '\n') ?
	     strchr(p, '\n') + 1 : NULL)
		if (!strncasecmp(p, "Range:", 6) &&
		    sscanf(p + 6, " bytes=%lld-%lld", &from, &to) >= 1 &&
		    from >= 0)
			range = p;
	/* regular files only: not /dev/zero, not a FIFO */
	if (fstat(fileno(f), &st) || !S_ISREG(st.st_mode) ||
	    (!range && (unsigned long long)st.st_size > MAX_BODY)) {
		fclose(f);
		set_error(r, N_("not a readable file"));
		return -1;
	}
	if (range) {
		if (to < 0 || to >= (long long)st.st_size)
			to = (long long)st.st_size - 1;
		if (to - from >= (long long)MAX_BODY)
			to = from + MAX_BODY - 1;
		if (from > to || fseeko(f, (off_t)from, SEEK_SET)) {
			fclose(f);
			r->status = 416;
			return 0;
		}
		while (r->len < (size_t)(to - from + 1) && (k = fread(buf, 1,
		       (size_t)(to - from + 1) - r->len < sizeof(buf) ?
		       (size_t)(to - from + 1) - r->len : sizeof(buf), f)) > 0)
			add(r, buf, k);
		fclose(f);
		snprintf(buf, sizeof(buf), "content-range: bytes %lld-%lld/%lld"
			"\r\n", from, from + (long long)r->len - 1,
			(long long)st.st_size);
		r->headers = strdup(buf);
		r->status = 206;
		return 0;
	}
	while ((k = fread(buf, 1, sizeof(buf), f)) > 0 && r->len < MAX_BODY)
		add(r, buf, k);
	fclose(f);
	r->status = 200;
	if (n > 5 && !strcasecmp(path + n - 5, ".html"))
		strcpy(r->type, "text/html");
	else if (n > 4 && !strcasecmp(path + n - 4, ".htm"))
		strcpy(r->type, "text/html");
	else if (n > 4 && !strcasecmp(path + n - 4, ".css"))
		strcpy(r->type, "text/css");
	else if (n > 4 && !strcasecmp(path + n - 4, ".txt"))
		strcpy(r->type, "text/plain");
	else if (n > 5 && !strcasecmp(path + n - 5, ".webm"))
		strcpy(r->type, "video/webm");
	else if (n > 4 && !strcasecmp(path + n - 4, ".mp4"))
		strcpy(r->type, "video/mp4");
	else if (n > 4 && (!strcasecmp(path + n - 4, ".ogv") || !strcasecmp(path + n - 4, ".ogg")))
		strcpy(r->type, "video/ogg");
	else if (n > 4 && !strcasecmp(path + n - 4, ".mp3"))
		strcpy(r->type, "audio/mpeg");
	else if (n > 4 && !strcasecmp(path + n - 4, ".wav"))
		strcpy(r->type, "audio/wav");
	else if (n > 4 && !strcasecmp(path + n - 4, ".png"))
		strcpy(r->type, "image/png");
	else if ((n > 4 && !strcasecmp(path + n - 4, ".jpg")) ||
	         (n > 5 && !strcasecmp(path + n - 5, ".jpeg")))
		strcpy(r->type, "image/jpeg");
	else if (n > 4 && !strcasecmp(path + n - 4, ".gif"))
		strcpy(r->type, "image/gif");
	else if (n > 5 && !strcasecmp(path + n - 5, ".webp"))
		strcpy(r->type, "image/webp");
	else if (n > 4 && !strcasecmp(path + n - 4, ".svg"))
		strcpy(r->type, "image/svg+xml");
	return 0;
}

/*
 * data: URLs (RFC 2397, the Fetch standard's data: URL processor):
 * a media type, ;base64 or not, then the bytes percent-encoded. Fonts,
 * images and style sheets of pages come this way.
 */
static int fetch_data(const char *url, struct response *r)
{
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghij"
		"klmnopqrstuvwxyz0123456789+/";
	const char *comma = strchr(url, ','), *p, *cs;
	size_t mlen, n = 0, i;
	char *raw;
	int base64 = 0, h, l;
	unsigned v = 0, bits = 0;

	if (!comma || strlen(comma) > MAX_BODY) {
		set_error(r, N_("bad data: URL"));
		return -1;
	}
	url += 5;
	mlen = (size_t)(comma - url);
	while (mlen && url[mlen - 1] == ' ')
		mlen--;
	if (mlen >= 7 && !strncasecmp(url + mlen - 7, ";base64", 7)) {
		base64 = 1;
		mlen -= 7;
	}
	/* the bytes, percent-decoded first (base64 may be encoded too) */
	raw = malloc(strlen(comma));
	if (!raw)
		abort();
	for (p = comma + 1; *p; p++) {
		if (*p == '%' && (h = hexval(p[1])) >= 0 &&
		    (l = hexval(p[2])) >= 0) {
			raw[n++] = (char)(h * 16 + l);
			p += 2;
		} else {
			raw[n++] = *p;
		}
	}
	if (!base64) {
		add(r, raw, n);
	} else {
		for (i = 0; i < n; i++) {
			const char *k = raw[i] ? strchr(b64, raw[i]) : NULL;

			if (!k)
				continue;	/* spaces, '=' padding */
			v = v << 6 | (unsigned)(k - b64);
			bits += 6;
			if (bits >= 8) {
				char c = (char)(v >> (bits - 8) & 0xff);

				bits -= 8;
				add(r, &c, 1);
			}
		}
	}
	free(raw);
	r->status = 200;
	/* the type, before its parameters */
	i = strcspn(url, ";");
	snprintf(r->type, sizeof(r->type), "%.*s", (int)(i < mlen ? i : mlen),
		url);
	if (!*r->type)
		strcpy(r->type, "text/plain");
	for (i = 0; r->type[i]; i++)
		r->type[i] = (char)tolower((unsigned char)r->type[i]);
	if ((cs = strstr(url, "charset=")) && cs < url + mlen)
		snprintf(r->charset, sizeof(r->charset), "%.*s",
			(int)strcspn(cs + 8, ";,"), cs + 8);
	return 0;
}

/* RFC 9110 token characters: methods and header names */
static int is_token(const char *s, size_t n)
{
	static const char extra[] = "!#$%&'*+-.^_`|~";
	size_t i;

	if (!n)
		return 0;
	for (i = 0; i < n; i++)
		if (!(isalnum((unsigned char)s[i]) || (s[i] && strchr(extra,
		    s[i]))))
			return 0;
	return 1;
}

/*
 * The caller's headers (a page's, through scripts), kept only when
 * they cannot change how the request is framed or routed: names are
 * tokens, values have no control bytes, and the engine's own headers
 * (Host, lengths, encodings, cookies, connection) are not theirs.
 * Nor what says where the request comes from (Referer, Sec-*): an
 * Origin only when it is origin, the first party's (the script engine
 * sets it, a page cannot).
 */
static void add_headers(struct response *req, const char *h,
	const char *origin)
{
	static const char *const forbidden[] = { "host", "content-length",
		"transfer-encoding", "te", "trailer", "upgrade", "connection",
		"keep-alive", "cookie", "cookie2", "accept-encoding", "expect",
		"proxy-authorization", "proxy-connection", "referer", NULL };
	const char *e, *colon, *v, *ve;
	size_t n;
	int i, ok;

	for (; h && *h; h = *e ? e + 1 : e) {
		e = strchr(h, '\n');
		if (!e)
			e = h + strlen(h);
		colon = memchr(h, ':', (size_t)(e - h));
		if (!colon || !is_token(h, (size_t)(colon - h)))
			continue;
		n = (size_t)(colon - h);
		for (ok = 1, i = 0; forbidden[i]; i++)
			if (strlen(forbidden[i]) == n &&
			    !strncasecmp(h, forbidden[i], n))
				ok = 0;
		if ((n > 6 && !strncasecmp(h, "proxy-", 6)) ||
		    (n > 4 && !strncasecmp(h, "sec-", 4)))
			ok = 0;
		if (n == 6 && !strncasecmp(h, "origin", 6)) {
			for (v = colon + 1; *v == ' ' || *v == '\t'; v++)
				;
			for (ve = e; ve > v && (ve[-1] == '\r' ||
			     ve[-1] == ' ' || ve[-1] == '\t'); ve--)
				;
			if (strlen(origin) != (size_t)(ve - v) ||
			    strncmp(v, origin, (size_t)(ve - v)))
				ok = 0;
		}
		for (v = colon + 1; ok && v < e; v++)
			if (((unsigned char)*v < 0x20 && *v != '\t' &&
			     !(*v == '\r' && v + 1 == e)) || *v == 0x7f)
				ok = 0;
		if (!ok)
			continue;
		add(req, h, (size_t)(e - h));
		if (e[-1] != '\r')
			adds(req, "\r");
		adds(req, "\n");
	}
}

/*
 * Accept-Language from the locale (LC_ALL, LC_MESSAGES, LANG):
 * fr_CH.UTF-8 asks fr-CH, then fr, then en; C or none, en. Without it
 * Google answered in the language of the country of the address.
 */
static char lang_line[96];
static pthread_once_t lang_once = PTHREAD_ONCE_INIT;

static void lang_init(void)
{
	const char *l = getenv("LC_ALL");
	char tag[16];
	size_t n;

	if (!l || !*l)
		l = getenv("LC_MESSAGES");
	if (!l || !*l)
		l = getenv("LANG");
	for (n = 0; l && n < sizeof(tag) - 1 && (isalpha((unsigned char)l[n]) ||
	     (n == 2 && l[n] == '_')); n++)
		tag[n] = l[n] == '_' ? '-' : l[n];
	tag[n] = 0;
	if (n < 2 || (n == 2 && !strcmp(tag, "en")))
		strcpy(lang_line, "Accept-Language: en\r\n");
	else if (n == 2)
		snprintf(lang_line, sizeof(lang_line),
			"Accept-Language: %s,en;q=0.8\r\n", tag);
	else
		snprintf(lang_line, sizeof(lang_line),
			"Accept-Language: %s,%.2s;q=0.9%s\r\n", tag, tag,
			strncmp(tag, "en", 2) ? ",en;q=0.8" : "");
}

static const char *accept_language(void)
{
	pthread_once(&lang_once, lang_init);
	return lang_line;
}

/* Whether a "Name: value\r\n" list has the header. */

static int is_youtube_host(const char *url_or_host)
{
	if (!url_or_host)
		return 0;
	return strstr(url_or_host, "youtube.com") != NULL ||
	       strstr(url_or_host, "youtu.be") != NULL ||
	       strstr(url_or_host, "youtube-nocookie.com") != NULL;
}

static int view_is_very_small(void)
{
	const char *vw = getenv("SOIE_VIEW_CSS_W");
	if (!vw || !*vw)
		return 0;
	int w = atoi(vw);
	return w > 0 && w < 300;
}

static char active_ua_tag(const char *url_or_host)
{
	const char *custom = getenv("SOIE_USER_AGENT");
	const char *mode;

	if (custom && *custom)
		return 'C';
	mode = getenv("SOIE_UA_MODE");
	if (mode && !strcasecmp(mode, "desktop"))
		return 'D';
	if (mode && !strcasecmp(mode, "soie"))
		return 'S';
	if (mode && !strcasecmp(mode, "mobile-strict"))
		return 'M';
	if (is_youtube_host(url_or_host))
		return 'S';
	if (mode && !strcasecmp(mode, "mobile"))
		return 'M';
	/* Default ("auto"): Desktop UA, switching to Mobile only when viewport is very small (<300px) */
	return view_is_very_small() ? 'M' : 'D';
}

static const char *active_user_agent_for(const char *url_or_host)
{
	const char *custom = getenv("SOIE_USER_AGENT");
	char tag;

	if (custom && *custom)
		return custom;
	tag = active_ua_tag(url_or_host);
	if (tag == 'S')
		return "Mozilla/5.0 (X11; Linux) Soie/0.2";
	if (tag == 'M')
		return "Mozilla/5.0 (Android 13; Mobile; rv:128.0) Gecko/128.0 Firefox/128.0";
	return "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0";
}

static int has_header(const char *h, const char *name)
{
	size_t n = strlen(name);

	for (; h && *h; h = strchr(h, '\n') ? strchr(h, '\n') + 1 : NULL)
		if (!strncasecmp(h, name, n) && h[n] == ':')
			return 1;
	return 0;
}

/* Keep the response headers, names in lower case, and hand each
 * Set-Cookie to the jar: jar 0 none, 1 the jar, 3 the private one. */
static void keep_headers(const char *raw, const char *end, const char *url,
	const char *first_party, int jar, struct response *r)
{
	struct response h;
	const char *p = strchr(raw, '\n'), *e, *colon;
	char *line;
	int cookie;

	memset(&h, 0, sizeof(h));
	for (p = p ? p + 1 : end; p < end; p = e + 1) {
		e = memchr(p, '\n', (size_t)(end - p));
		if (!e)
			e = end;
		colon = memchr(p, ':', (size_t)(e - p));
		if (!colon || *p == '\r')
			continue;
		cookie = colon - p == 10 && !strncasecmp(p, "set-cookie", 10);
		grow(&h, (size_t)(e - p) + 2);
		for (; p < colon; p++)
			h.body[h.len++] = (char)tolower((unsigned char)*p);
		add(&h, colon, (size_t)(e - colon));
		if (h.body[h.len - 1] == '\r')
			h.len--;
		add(&h, "\r\n", 2);
		if (cookie && jar) {
			line = strndup(colon + 1, header_len(colon + 1));
			if (line) {
				char *v = line + strspn(line, " \t");

				soie_cookies_set(url, first_party ? first_party :
					url, v, jar & 2 ? SOIE_COOKIE_PRIVATE : 0);
				free(line);
			}
		}
	}
	free(r->headers);
	r->headers = h.body;
}

/*
 * HTTP authentication, Basic only: what the user typed on about:auth,
 * by origin (scheme://host:port, a single realm each), in memory only.
 * Sent with that origin's pages and what they load, never with another
 * site's requests to it (no ambient login for a page that is not the
 * server's), nor with credentials omitted.
 */
#define AUTHS 16

static struct auth {
	char origin[300];
	char *cred;		/* base64 of user:password */
	int priv;		/* a private window's */
} auths[AUTHS];
static pthread_mutex_t auth_lock = PTHREAD_MUTEX_INITIALIZER;

static int same_origin(const char *a, const char *b);

static int origin_of(const char *url, char *out, size_t size)
{
	struct url u;
	char *p;

	if (parse_url(url, &u))
		return -1;
	snprintf(out, size, "%s://%s:%s", u.scheme, u.host, u.port);
	for (p = out; *p; p++)
		*p = (char)tolower((unsigned char)*p);
	free(u.path);
	return 0;
}

/* A first party's origin as Origin says it (no port when it is the
 * scheme's, "null" when it has none), for add_headers() */
static void page_origin(const char *url, char *out, size_t size)
{
	struct url u;
	char *p;

	if (!strncasecmp(url, "blob:", 5))
		url += 5;
	if (!strncasecmp(url, "file:", 5)) {
		snprintf(out, size, "file://");
		return;
	}
	if (parse_url(url, &u)) {
		snprintf(out, size, "null");
		return;
	}
	if (!strcmp(u.port, !strcmp(u.scheme, "https") ? "443" : "80"))
		snprintf(out, size, "%s://%s", u.scheme, u.host);
	else
		snprintf(out, size, "%s://%s:%s", u.scheme, u.host, u.port);
	for (p = out; *p; p++)
		*p = (char)tolower((unsigned char)*p);
	free(u.path);
}

static char *base64(const char *s, size_t n)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
		"0123456789+/";
	const unsigned char *u = (const unsigned char *)s;
	char *out = malloc((n + 2) / 3 * 4 + 1), *o = out;
	size_t i;

	if (!out)
		abort();
	for (i = 0; i < n; i += 3) {
		unsigned v = (unsigned)u[i] << 16 |
			(i + 1 < n ? (unsigned)u[i + 1] << 8 : 0) |
			(i + 2 < n ? u[i + 2] : 0);

		*o++ = t[v >> 18 & 63];
		*o++ = t[v >> 12 & 63];
		*o++ = i + 1 < n ? t[v >> 6 & 63] : '=';
		*o++ = i + 2 < n ? t[v & 63] : '=';
	}
	*o = '\0';
	return out;
}

static void auth_drop(struct auth *a)
{
	if (a->cred) {
		memset(a->cred, 0, strlen(a->cred));
		free(a->cred);
	}
	memset(a, 0, sizeof(*a));
}

static struct auth *auth_find(const char *origin, int priv)
{
	int i;

	for (i = 0; i < AUTHS; i++)
		if (auths[i].cred && auths[i].priv == priv &&
		    !strcmp(auths[i].origin, origin))
			return &auths[i];
	return NULL;
}

int net_auth_set(const char *url, const char *user, const char *password,
	int priv)
{
	char origin[300], *pair;
	size_t n = strlen(user) + strlen(password) + 2;
	struct auth *a;

	if (strchr(user, ':') || origin_of(url, origin, sizeof(origin)))
		return -1;
	if (!(pair = malloc(n)))
		abort();
	snprintf(pair, n, "%s:%s", user, password);
	pthread_mutex_lock(&auth_lock);
	if (!(a = auth_find(origin, !!priv))) {
		/* the oldest goes when all are taken */
		auth_drop(&auths[AUTHS - 1]);
		memmove(&auths[1], &auths[0], sizeof(auths[0]) * (AUTHS - 1));
		memset(&auths[0], 0, sizeof(auths[0]));
		a = &auths[0];
	}
	auth_drop(a);
	snprintf(a->origin, sizeof(a->origin), "%s", origin);
	a->cred = base64(pair, n - 1);
	a->priv = !!priv;
	pthread_mutex_unlock(&auth_lock);
	memset(pair, 0, n);
	free(pair);
	return 0;
}

void net_auth_forget(const char *url, int priv)
{
	char origin[300];
	struct auth *a;

	if (origin_of(url, origin, sizeof(origin)))
		return;
	pthread_mutex_lock(&auth_lock);
	if ((a = auth_find(origin, !!priv)))
		auth_drop(a);
	pthread_mutex_unlock(&auth_lock);
}

void net_auth_clear(int priv)
{
	int i;

	pthread_mutex_lock(&auth_lock);
	for (i = 0; i < AUTHS; i++)
		if (auths[i].cred && auths[i].priv == !!priv)
			auth_drop(&auths[i]);
	pthread_mutex_unlock(&auth_lock);
}

/* "Authorization: Basic ...\r\n" for a request, malloc()ed, or NULL */
static char *auth_header(const char *url, const soie_request *rq)
{
	char origin[300], *h = NULL;
	struct auth *a;

	if ((rq->flags & SOIE_REQ_NO_COOKIES) ||
	    (rq->first_party && !same_origin(rq->first_party, url)) ||
	    origin_of(url, origin, sizeof(origin)))
		return NULL;
	pthread_mutex_lock(&auth_lock);
	if ((a = auth_find(origin, !!(rq->flags & SOIE_REQ_PRIVATE)))) {
		size_t n = strlen(a->cred) + 32;

		if (!(h = malloc(n)))
			abort();
		snprintf(h, n, "Authorization: Basic %s\r\n", a->cred);
	}
	pthread_mutex_unlock(&auth_lock);
	return h;
}

int net_auth_basic(const char *headers, char *realm, size_t size)
{
	const char *p, *v, *e, *b, *q;
	size_t n;

	*realm = '\0';
	for (p = headers; (p = strstr(p, "www-authenticate:")); p = e) {
		v = p + 17;
		e = v + strcspn(v, "\r\n");
		if (p != headers && p[-1] != '\n')
			continue;
		for (b = v; b + 5 <= e; b++) {
			if (strncasecmp(b, "basic", 5) || (b > v &&
			    !strchr(" \t,", b[-1])) || (b + 5 < e &&
			    !strchr(" \t,", b[5])))
				continue;
			for (q = b + 5; q + 6 <= e &&
			     strncasecmp(q, "realm=", 6); q++)
				;
			if (q + 6 > e)
				return 1;
			q += 6;
			if (*q == '"')
				n = strcspn(++q, "\"\r\n");
			else
				n = strcspn(q, ", \t\r\n");
			if (n >= size)
				n = size - 1;
			memcpy(realm, q, n);
			realm[n] = '\0';
			for (; *realm; realm++)
				if ((unsigned char)*realm < 0x20)
					*realm = ' ';
			return 1;
		}
	}
	return 0;
}

/*
 * Referer, for what a page asks: its URL (no fragment) to its own
 * origin, its origin alone to another, nothing from https to http nor
 * from a file: the browsers' strict-origin-when-cross-origin. Routers
 * (TP-Link) and hotlink guards refuse their own files without it.
 */
static void add_referer(struct response *req, const char *page,
	const struct url *to)
{
	struct url p;
	int dflt, https;

	if (parse_url(page, &p))
		return;
	https = !strcasecmp(p.scheme, "https");
	if ((https || !strcasecmp(p.scheme, "http")) &&
	    !(https && strcasecmp(to->scheme, "https"))) {
		dflt = !strcmp(p.port, https ? "443" : "80");
		adds(req, "Referer: ");
		adds(req, https ? "https://" : "http://");
		adds(req, p.host);
		if (!dflt) {
			adds(req, ":");
			adds(req, p.port);
		}
		adds(req, !strcasecmp(p.scheme, to->scheme) &&
			!strcasecmp(p.host, to->host) &&
			!strcmp(p.port, to->port) ? p.path : "/");
		adds(req, "\r\n");
	}
	free(p.path);
}

/*
 * W3C Fetch Metadata headers (Sec-Fetch-Dest/Mode/Site/User) for
 * potentially trustworthy origins (HTTPS and loopback HTTP). Servers
 * such as Meta/Instagram enforce these headers for modern browser UAs.
 */
static int is_trustworthy_url(const struct url *u)
{
	if (!strcasecmp(u->scheme, "https"))
		return 1;
	if (!strcasecmp(u->scheme, "http")) {
		if (!strcasecmp(u->host, "localhost") ||
		    !strcmp(u->host, "127.0.0.1") ||
		    !strcmp(u->host, "::1") ||
		    !strcmp(u->host, "[::1]"))
			return 1;
	}
	return 0;
}

static const char *registrable_site(const char *host)
{
	const char *dot1 = NULL, *dot2 = NULL, *dot3 = NULL, *p;
	int has_alpha = 0;

	if (!host || !*host || strchr(host, ':'))
		return host ? host : "";
	for (p = host; *p; p++) {
		if (isalpha((unsigned char)*p))
			has_alpha = 1;
		if (*p == '.') {
			dot3 = dot2;
			dot2 = dot1;
			dot1 = p;
		}
	}
	if (!has_alpha || !dot1)
		return host;
	if (!dot2)
		return host;
	/* Handle common two-label ccTLDs such as .co.uk, .com.br, .org.ir */
	if (strlen(dot1 + 1) == 2 && dot3) {
		size_t sld_len = (size_t)(dot1 - (dot2 + 1));
		if ((sld_len == 2 && (!strncasecmp(dot2 + 1, "co", 2) ||
		    !strncasecmp(dot2 + 1, "ac", 2) ||
		    !strncasecmp(dot2 + 1, "or", 2))) ||
		    (sld_len == 3 && (!strncasecmp(dot2 + 1, "com", 3) ||
		    !strncasecmp(dot2 + 1, "org", 3) ||
		    !strncasecmp(dot2 + 1, "net", 3) ||
		    !strncasecmp(dot2 + 1, "gov", 3) ||
		    !strncasecmp(dot2 + 1, "edu", 3) ||
		    !strncasecmp(dot2 + 1, "mil", 3))))
			return dot3 + 1;
	}
	return dot2 + 1;
}

static int path_ends_ci(const char *path, size_t len, const char *ext)
{
	size_t el = strlen(ext);

	return len >= el && !strncasecmp(path + len - el, ext, el);
}

static const char *infer_fetch_dest(const char *path)
{
	size_t len;

	if (!path)
		return "empty";
	len = strcspn(path, "?#");
	if (path_ends_ci(path, len, ".css"))
		return "style";
	if (path_ends_ci(path, len, ".js") || path_ends_ci(path, len, ".mjs"))
		return "script";
	if (path_ends_ci(path, len, ".png") || path_ends_ci(path, len, ".jpg") ||
	    path_ends_ci(path, len, ".jpeg") || path_ends_ci(path, len, ".gif") ||
	    path_ends_ci(path, len, ".webp") || path_ends_ci(path, len, ".svg") ||
	    path_ends_ci(path, len, ".ico") || path_ends_ci(path, len, ".avif"))
		return "image";
	if (path_ends_ci(path, len, ".woff2") || path_ends_ci(path, len, ".woff") ||
	    path_ends_ci(path, len, ".ttf") || path_ends_ci(path, len, ".otf"))
		return "font";
	return "empty";
}

static void add_fetch_metadata(struct response *req, const struct url *to,
	const soie_request *rq, const char *method, const char *headers)
{
	struct url p;
	const char *site = "cross-site";
	const char *mode, *dest;

	if (!is_trustworthy_url(to))
		return;
	if (!rq->first_party) {
		adds(req, "Upgrade-Insecure-Requests: 1\r\n"
			"Sec-Fetch-Dest: document\r\n"
			"Sec-Fetch-Mode: navigate\r\n"
			"Sec-Fetch-Site: none\r\n"
			"Sec-Fetch-User: ?1\r\n");
		return;
	}
	if (!parse_url(rq->first_party, &p)) {
		if (!strcasecmp(p.scheme, to->scheme) &&
		    !strcasecmp(p.host, to->host) &&
		    !strcmp(p.port, to->port))
			site = "same-origin";
		else if (!strcasecmp(p.scheme, to->scheme) &&
		    !strcasecmp(registrable_site(p.host),
		    registrable_site(to->host)))
			site = "same-site";
		free(p.path);
	}
	if (rq->flags & SOIE_REQ_IFRAME) {
		adds(req, "Upgrade-Insecure-Requests: 1\r\n"
			"Sec-Fetch-Dest: iframe\r\n"
			"Sec-Fetch-Mode: navigate\r\n"
			"Sec-Fetch-Site: ");
		adds(req, site);
		adds(req, "\r\n");
		return;
	}
	if ((rq->flags & SOIE_REQ_CORS) ||
	    has_header(headers, "Origin") ||
	    (strcmp(method, "GET") && strcmp(method, "HEAD")) ||
	    has_header(headers, "X-Requested-With") ||
	    has_header(headers, "X-CSRFToken") ||
	    has_header(headers, "X-IG-App-ID") ||
	    has_header(headers, "X-FB-LSD")) {
		mode = "cors";
		dest = infer_fetch_dest(to->path);
	} else {
		dest = infer_fetch_dest(to->path);
		mode = !strcmp(dest, "font") ? "cors" : "no-cors";
	}
	adds(req, "Sec-Fetch-Dest: ");
	adds(req, dest);
	adds(req, "\r\nSec-Fetch-Mode: ");
	adds(req, mode);
	adds(req, "\r\nSec-Fetch-Site: ");
	adds(req, site);
	adds(req, "\r\n");
}

/* One request; redirects are followed by net_fetch(). */
static int request(const char *url, const soie_request *rq,
	const char *method, const char *headers, const char *body_in,
	size_t body_len, struct response *r, char **location)
{
	struct url u;
	struct conn c = { -1, NULL, 0 };
	struct response raw, req;
	const char *body, *v, *fp = rq->first_party ? rq->first_party : url;
	char *cookie, *hend, *hb = NULL, key[300];
	int ret = -1, reused, reuse = 0, tries, max = level_max(rq->flags);

	*location = NULL;
	if (!is_token(method, strlen(method))) {
		set_error(r, N_("bad method"));
		return -1;
	}
	if (parse_url(url, &u)) {
		set_error(r, N_("bad URL"));
		return -1;
	}
	memset(&raw, 0, sizeof(raw));
	memset(&req, 0, sizeof(req));
	snprintf(key, sizeof(key), "%s://%s:%s", u.scheme, u.host, u.port);
	{
		char line[1024];
		const char *br = "";
		int dflt;

#ifdef SOIE_BROTLI
		/* over TLS only, as browsers do: a proxy on the way of
		 * plain HTTP may not know it */
		if (!strcmp(u.scheme, "https"))
			br = ", br";
#endif
		snprintf(line, sizeof(line), "%s ", method);
		adds(&req, line);
		adds(&req, u.path);
		/* the port with the host when it is not the scheme's (RFC
		 * 9110 7.2): servers build their redirects and check Origin
		 * against it */
		dflt = !strcmp(u.port, !strcmp(u.scheme, "https") ? "443" :
			"80");
		snprintf(line, sizeof(line), " HTTP/1.1\r\nHost: %s%s%s\r\n"
			"User-Agent: %s\r\n"
			"Accept-Encoding: gzip, deflate%s\r\n", u.host,
			dflt ? "" : ":", dflt ? "" : u.port, active_user_agent_for(u.host), br);
		adds(&req, line);
	}
	if (!has_header(headers, "Accept"))
		adds(&req, "Accept: text/html,application/xhtml+xml,*/*;"
			"q=0.8\r\n");
	if (!has_header(headers, "Accept-Language"))
		adds(&req, accept_language());
	if (rq->first_party)
		add_referer(&req, rq->first_party, &u);
	add_fetch_metadata(&req, &u, rq, method, headers);
	if (!(rq->flags & SOIE_REQ_NO_COOKIES) &&
	    (cookie = soie_cookies_get(url, fp, rq->flags & SOIE_REQ_PRIVATE ?
	    SOIE_COOKIE_PRIVATE : 0))) {
		adds(&req, "Cookie: ");
		adds(&req, cookie);
		adds(&req, "\r\n");
		free(cookie);
	}
	r->auth = 0;
	if (!has_header(headers, "Authorization") &&
	    (cookie = auth_header(url, rq))) {
		adds(&req, cookie);
		free(cookie);
		r->auth = 1;
	}
	{
		char origin[300];

		page_origin(fp, origin, sizeof(origin));
		add_headers(&req, headers, origin);
	}
	if (body_in) {
		char line[128];

		if (!has_header(headers, "Content-Type"))
			adds(&req, "Content-Type: application/"
				"x-www-form-urlencoded\r\n");
		snprintf(line, sizeof(line), "Content-Length: %zu\r\n",
			body_len);
		adds(&req, line);
	} else if (!strcmp(method, "POST") || !strcmp(method, "PUT") ||
		   !strcmp(method, "PATCH")) {
		/* an empty body still says so: servers answer 411 */
		adds(&req, "Content-Length: 0\r\n");
	}
	adds(&req, "\r\n");
	if (body_in)
		add(&req, body_in, body_len);
	/* a pooled connection the server dropped gets one more try, on
	 * a new connection */
	for (tries = 0; tries < 2; tries++) {
		reused = pool_take(key, max, &c) == 0;
		if (!reused) {
			c.fd = dial(u.host, u.port, max, &c.level, r);
			if (c.fd < 0)
				goto out;
			if (!strcmp(u.scheme, "https") &&
			    tls_start(&c, u.host, r))
				goto out;
		}
		r->level = c.level;
		raw.len = 0;
		raw.cut = 0;
		raw.dl = r->dl;
		if (!conn_write(&c, req.body, req.len) &&
		    !read_response(&c, &raw, method, &reuse) && raw.len)
			break;
		conn_close(&c);
		if (r->dl && r->dl->fd >= 0) {
			/* a download cut: not again from the start */
			set_error(r, r->dl->cancel ? N_("cancelled") :
				N_("download cut"));
			goto out;
		}
		if (!reused) {
			set_error(r, N_("no response"));
			goto out;
		}
	}
	if (tries == 2) {
		set_error(r, N_("no response"));
		goto out;
	}
	r->cut = raw.cut;
	if (sscanf(raw.body, "HTTP/%*s %d", &r->status) != 1) {
		set_error(r, N_("not HTTP"));
		goto out;
	}
	hend = strstr(raw.body, "\r\n\r\n");
	body = hend ? hend + 4 : raw.body + raw.len;
	/* the header block alone: no header is read from the body */
	hb = strndup(raw.body, (size_t)(body - raw.body));
	if (!hb)
		abort();
	keep_headers(raw.body, hend ? hend + 2 : raw.body + raw.len, url,
		rq->first_party, rq->flags & SOIE_REQ_NO_COOKIES ? 0 :
		rq->flags & SOIE_REQ_PRIVATE ? 3 : 1, r);
	if ((v = header(hb, "Location")) && r->status >= 300 &&
	    r->status < 400) {
		*location = strndup(v, header_len(v));
		ret = 0;
		goto out;
	}
	if ((v = header(hb, "Content-Type"))) {
		size_t n = header_len(v), k;
		const char *cs;

		k = strcspn(v, ";\r\n");
		if (k < sizeof(r->type)) {
			memcpy(r->type, v, k);
			r->type[k] = '\0';
		}
		cs = strstr(v, "charset=");
		if (cs && cs < v + n) {
			cs += 8;
			k = strcspn(cs, "; \"\r\n");
			if (*cs == '"')
				cs++, k = strcspn(cs, "\"\r\n");
			if (k < sizeof(r->charset)) {
				memcpy(r->charset, cs, k);
				r->charset[k] = '\0';
			}
		}
	}
	v = header(hb, "Transfer-Encoding");
	if (v && last_token(v, header_len(v), "chunked"))
		dechunk(r, body, (size_t)(raw.body + raw.len - body));
	else
		add(r, body, (size_t)(raw.body + raw.len - body));
	v = header(hb, "Content-Encoding");
	if (v && (!strncasecmp(v, "gzip", 4) || !strncasecmp(v, "deflate", 7)) &&
	    inflate_body(r)) {
		set_error(r, N_("body too large"));
		goto out;
	}
#ifdef SOIE_BROTLI
	if (v && !strncasecmp(v, "br", 2) && header_len(v) == 2 &&
	    brotli_body(r)) {
		set_error(r, N_("body too large"));
		goto out;
	}
#endif
	ret = 0;
out:
	if (ret == 0 && reuse && c.fd >= 0) {
		pool_put(key, &c);
		c.fd = -1;
		c.tls = NULL;
	}
	conn_close(&c);
	if (r->dl && r->dl->fd >= 0) {
		if (close(r->dl->fd) || ret) {
			unlink(r->dl->path);
			r->dl->state = DL_FAILED;
		} else {
			r->dl->state = DL_DONE;
		}
		r->dl->fd = -1;
	}
	free(raw.body);
	free(req.body);
	free(u.path);
	free(hb);
	return ret;
}

/* scheme://host:port of two URLs */
static int same_origin(const char *a, const char *b)
{
	struct url x, y;
	int same;

	if (parse_url(a, &x))
		return 0;
	if (parse_url(b, &y)) {
		free(x.path);
		return 0;
	}
	same = !strcasecmp(x.scheme, y.scheme) && !strcasecmp(x.host, y.host) &&
		!strcmp(x.port, y.port);
	free(x.path);
	free(y.path);
	return same;
}

/*
 * The caller's headers a redirection to another origin may keep: those
 * any page may send anywhere. Range above all: a player asks for a
 * megabyte of a film and, without it, was sent the whole film each
 * time (archive.org serves its files from other hosts). NULL when
 * none is left, else to free.
 */
static char *safe_headers(const char *h)
{
	static const char *const safe[] = { "range", "accept",
		"accept-language", NULL };
	const char *e, *colon;
	char *out, *o;
	size_t n;
	int i;

	if (!h || !*h)
		return NULL;
	out = o = malloc(2 * strlen(h) + 3);
	if (!out)
		abort();
	for (; *h; h = *e ? e + 1 : e) {
		e = strchr(h, '\n');
		if (!e)
			e = h + strlen(h);
		colon = memchr(h, ':', (size_t)(e - h));
		if (!colon)
			continue;
		n = (size_t)(colon - h);
		for (i = 0; safe[i]; i++)
			if (strlen(safe[i]) == n && !strncasecmp(h, safe[i], n))
				break;
		if (!safe[i])
			continue;
		memcpy(o, h, (size_t)(e - h));
		o += e - h;
		if (o[-1] != '\r')
			*o++ = '\r';
		*o++ = '\n';
	}
	*o = '\0';
	if (o == out) {
		free(out);
		return NULL;
	}
	return out;
}

static int blocking = 1;

void net_blocking(int on)
{
	__atomic_store_n(&blocking, !!on, __ATOMIC_RELAXED);
}

extern int soie_blob_get(const char *url, char **buf, size_t *len);

/* Allow HTTP cache when headers are empty or only benign fetch/CORS headers
 * (Origin, Accept-Language, Referer, Sec-Fetch-*, Priority, generic Accept). */
static int headers_cacheable(const char *h, int *has_origin)
{
	const char *p, *e, *colon, *v;
	size_t n, vn;

	*has_origin = 0;
	for (p = h; p && *p; p = *e ? e + 1 : e) {
		e = strchr(p, '\n');
		if (!e)
			e = p + strlen(p);
		if (e == p || (e == p + 1 && *p == '\r'))
			continue;
		colon = memchr(p, ':', (size_t)(e - p));
		if (!colon)
			return 0;
		n = (size_t)(colon - p);
		v = colon + 1;
		while (v < e && (*v == ' ' || *v == '\t'))
			v++;
		vn = (size_t)(e - v);
		while (vn && (v[vn - 1] == '\r' || v[vn - 1] == ' ' ||
		       v[vn - 1] == '\t'))
			vn--;
		if (n == 6 && !strncasecmp(p, "origin", 6)) {
			*has_origin = 1;
			continue;
		}
		if ((n == 15 && !strncasecmp(p, "accept-language", 15)) ||
		    (n == 7 && !strncasecmp(p, "referer", 7)) ||
		    (n == 8 && !strncasecmp(p, "priority", 8)) ||
		    (n >= 10 && !strncasecmp(p, "sec-fetch-", 10)))
			continue;
		if (n == 6 && !strncasecmp(p, "accept", 6) &&
		    ((vn == 3 && !strncmp(v, "*/*", 3)) ||
		     (vn >= 6 && !strncasecmp(v, "image/", 6))))
			continue;
		return 0;
	}
	return 1;
}

/* In-flight GET coalescing: when multiple threads ask for the same cacheable
 * key simultaneously (e.g. repeated avatar images), only one fetches it over
 * the network while peers wait and then hit the populated HTTP cache. */
struct inflight_req {
	char *key;
	struct inflight_req *next;
};
static pthread_mutex_t inflight_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t inflight_cond = PTHREAD_COND_INITIALIZER;
static struct inflight_req *inflight_head;

static int inflight_acquire_or_wait(const char *key)
{
	struct inflight_req *it, *node;
	int waited = 0;

	pthread_mutex_lock(&inflight_lock);
	for (;;) {
		for (it = inflight_head; it; it = it->next)
			if (!strcmp(it->key, key))
				break;
		if (!it)
			break;
		waited = 1;
		pthread_cond_wait(&inflight_cond, &inflight_lock);
	}
	if (waited) {
		pthread_mutex_unlock(&inflight_lock);
		return 1; /* peer finished; caller should re-check cache */
	}
	node = malloc(sizeof(*node));
	if (node) {
		node->key = strdup(key);
		if (node->key) {
			node->next = inflight_head;
			inflight_head = node;
		} else {
			free(node);
		}
	}
	pthread_mutex_unlock(&inflight_lock);
	return 0;
}

static void inflight_release(const char *key)
{
	struct inflight_req **pp, *it;

	pthread_mutex_lock(&inflight_lock);
	for (pp = &inflight_head; *pp; pp = &(*pp)->next) {
		if (!strcmp((*pp)->key, key)) {
			it = *pp;
			*pp = it->next;
			free(it->key);
			free(it);
			break;
		}
	}
	pthread_cond_broadcast(&inflight_cond);
	pthread_mutex_unlock(&inflight_lock);
}

int net_fetch(const soie_request *rq, struct response *r)
{
	const char *url = rq->url, *method, *body = rq->body;
	const char *headers = rq->headers;
	char *cur, *loc, *kept = NULL;
	soie_response er;
	struct download *dl = r->dl;
	int i, nocache = 0;

	memset(r, 0, sizeof(*r));
	r->dl = dl;
if (url && !strncasecmp(url, "blob:", 5)) {
char *bbuf = NULL;
size_t blen = 0;

if (soie_blob_get(url, &bbuf, &blen) == 0 && bbuf) {
const unsigned char *u8 = (const unsigned char *)bbuf;
const char *tp = "application/octet-stream";

if (blen > 3 && u8[0] == 0xff && u8[1] == 0xd8) tp = "image/jpeg";
else if (blen > 8 && !memcmp(u8, "\x89PNG", 4)) tp = "image/png";
else if (blen > 12 && !memcmp(u8, "RIFF", 4) && !memcmp(u8 + 8, "WEBP", 4)) tp = "image/webp";
else if (blen > 6 && !memcmp(u8, "GIF8", 4)) tp = "image/gif";
else if (blen > 8 && !memcmp(u8 + 4, "ftyp", 4)) tp = "video/mp4";
else if (blen > 4 && u8[0] == 0x1a && u8[1] == 0x45) tp = "video/webm";
else if (blen > 4 && !memcmp(u8, "OggS", 4)) tp = "audio/ogg";
else if (blen > 3 && (!memcmp(u8, "ID3", 3) || (u8[0] == 0xff && (u8[1] & 0xe0) == 0xe0))) tp = "audio/mpeg";
else if (blen > 4 && u8[0] == '<') tp = "image/svg+xml";
r->status = 200;
r->body = bbuf;
r->len = r->cap = blen;
snprintf(r->url, sizeof(r->url), "%s", url);
snprintf(r->type, sizeof(r->type), "%s", tp);
return 0;
}
set_error(r, N_("blob not found"));
return -1;
}
	if (__atomic_load_n(&blocking, __ATOMIC_RELAXED) &&
	    soie_ext_blocked(rq)) {
		set_error(r, N_("blocked"));
		return -1;
	}
	if (!soie_ext_fetch(rq, &er)) {
		char *t = soie_response_header(&er, "content-type");

		r->status = er.status;
		r->body = er.body;
		r->len = r->cap = er.len;
		r->headers = er.headers;
		snprintf(r->url, sizeof(r->url), "%s", er.url ? er.url : url);
		if (t) {
			snprintf(r->type, sizeof(r->type), "%.*s",
				(int)strcspn(t, ";"), t);
			free(t);
		}
		free(er.url);
		return 0;
	}
	if (!strncasecmp(url, "file://", 7)) {
		/* local files: for what the user opens, and what local
		 * pages load; never for a web page */
		if (rq->first_party && strncasecmp(rq->first_party, "file://", 7)) {
			set_error(r, N_("file:// from a web page"));
			return -1;
		}
		snprintf(r->url, sizeof(r->url), "%s", url);
		r->level = NET_LOOPBACK;
		return fetch_file(url, headers, r);
	}
	if (!strncasecmp(url, "data:", 5)) {
		snprintf(r->url, sizeof(r->url), "%s", url);
		return fetch_data(url, r);
	}
	if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8)) {
		set_error(r, N_("unsupported URL scheme"));
		return -1;
	}
	method = rq->method ? rq->method : body ? "POST" : "GET";
	cur = strdup(url);
	if (!cur)
		abort();
	for (i = 0; i < 10; i++) {
		char key[4400], cond[1024], merged[2048];
		const char *req_hdrs = headers;
		int st = CACHE_MISS, has_origin = 0, own_inflight = 0;
		time_t t = time(NULL);

		/* the cache: plain or CORS-safe GETs, not a private window's;
		 * partitioned by the top page's origin and CORS flag */
		if (!nocache && !strcmp(method, "GET") && !body &&
		    headers_cacheable(headers, &has_origin) &&
		    !(rq->flags & SOIE_REQ_PRIVATE) &&
		    !origin_of(rq->first_party ? rq->first_party : cur, key,
		    300) && strlen(cur) < sizeof(key) - 306) {
			{
				char uat[6];
				if (has_origin) {
					uat[0] = ' '; uat[1] = active_ua_tag(cur);
					uat[2] = 'C'; uat[3] = ' '; uat[4] = '\0';
				} else {
					uat[0] = ' '; uat[1] = active_ua_tag(cur);
					uat[2] = ' '; uat[3] = '\0';
				}
				strcat(key, uat);
			}
			strcat(key, cur);
			for (;;) {
				st = cache_get(key, (rq->flags & NET_RELOAD) &&
					!rq->first_party, level_max(rq->flags),
					r, cond, sizeof(cond));
				if (st == CACHE_FRESH) {
					loc = NULL;
					break;
				}
				if (inflight_acquire_or_wait(key) == 0) {
					own_inflight = 1;
					break;
				}
				/* Peer finished fetching this key: re-check cache */
			}
			if (st == CACHE_FRESH)
				break;
		} else {
			*key = '\0';
		}
		if (st == CACHE_STALE) {
			if (headers && *headers) {
				size_t hl = strlen(headers), cl = strlen(cond);
				if (hl + cl + 1 <= sizeof(merged)) {
					memcpy(merged, headers, hl);
					memcpy(merged + hl, cond, cl + 1);
					req_hdrs = merged;
				} else {
					req_hdrs = cond;
				}
			} else {
				req_hdrs = cond;
			}
		}
		if (request(cur, rq, method, req_hdrs,
			    body, rq->body_len, r, &loc)) {
			if (own_inflight)
				inflight_release(key);
			free(cur);
			free(kept);
			return -1;
		}
		if (st == CACHE_STALE && r->status == 304 && !loc) {
			int rrc = cache_revalidated(key, r, t);
			if (own_inflight)
				inflight_release(key);
			if (!rrc)
				break;
			/* gone meanwhile: once more, without validators */
			free(r->body);
			r->body = NULL;
			r->len = r->cap = 0;
			nocache = 1;
			i--;
			continue;
		}
		/* not a body that went to a file (a download) */
		if (*key && !loc && !r->cut && (!r->dl ||
		    r->dl->state == DL_NONE))
			cache_put(key, r, t);
		if (own_inflight)
			inflight_release(key);
		if (strcmp(method, "GET") && strcmp(method, "HEAD") &&
		    r->status < 400)
			cache_drop(cur);	/* what a POST changed */
		if (!loc)
			break;
		{
			char *next = soie_url_resolve(cur, loc);

			free(loc);
			if (!next || (strncasecmp(next, "http://", 7) &&
			    strncasecmp(next, "https://", 8))) {
				/* only to the web: no file://, no others */
				free(next);
				free(cur);
				free(kept);
				set_error(r, N_("bad redirection"));
				return -1;
			}
			/* another origin gets none of the caller's headers
			 * (Authorization...) but the harmless ones; a page's
			 * PUT or DELETE goes there only after a preflight,
			 * which a redirection did not have */
			if (!same_origin(cur, next)) {
				char *k = safe_headers(headers);

				free(kept);
				headers = kept = k;
				if (rq->first_party && (r->status == 307 ||
				    r->status == 308) && strcmp(method, "GET") &&
				    strcmp(method, "HEAD") &&
				    strcmp(method, "POST")) {
					free(next);
					free(cur);
					free(kept);
					set_error(r, N_("bad redirection"));
					return -1;
				}
			}
			free(cur);
			cur = next;
		}
		/* 303 and the old 301/302 habits: the next one is a GET */
		if (r->status != 307 && r->status != 308) {
			body = NULL;
			method = "GET";
		}
		free(r->body);
		r->body = NULL;
		r->len = r->cap = 0;
	}
	snprintf(r->url, sizeof(r->url), "%s", cur);
	free(cur);
	free(kept);
	return 0;
}

int net_request(void *data, const soie_request *req, soie_response *res)
{
	struct response r;

	(void)data;
	memset(res, 0, sizeof(*res));
	memset(&r, 0, sizeof(r));	/* no download */
	if (net_fetch(req, &r)) {
		response_free(&r);
		return -1;
	}
	res->status = r.status;
	res->url = strdup(r.url);
	res->headers = r.headers ? r.headers : strdup("");
	res->body = r.body ? r.body : malloc(1);
	res->len = r.len;
	if (!res->url || !res->headers || !res->body)
		abort();
	if (!r.headers && *r.type) {
		/* file:// and extension responses: give the type */
		free(res->headers);
		res->headers = malloc(strlen(r.type) + 20);
		if (!res->headers)
			abort();
		sprintf(res->headers, "content-type: %s\r\n", r.type);
	}
	return 0;
}

void response_free(struct response *r)
{
	free(r->body);
	free(r->headers);
	r->body = NULL;
	r->headers = NULL;
}

/* Raw TCP/TLS stream wrapper for upgraded protocols (WebSocket) */
struct net_conn {
	struct conn c;
};

struct net_conn *net_conn_open(const char *host, const char *port, int tls,
	int flags, char *err, size_t err_sz)
{
	struct net_conn *nc;
	struct response r;
	int max = level_max(flags);

	if (err && err_sz)
		err[0] = '\0';
	if (!host || !*host || !port || !*port) {
		if (err && err_sz)
			snprintf(err, err_sz, "bad host or port");
		return NULL;
	}
	nc = calloc(1, sizeof(*nc));
	if (!nc)
		return NULL;
	nc->c.fd = -1;
	memset(&r, 0, sizeof(r));
	nc->c.fd = dial(host, port, max, &nc->c.level, &r);
	if (nc->c.fd < 0) {
		if (err && err_sz)
			snprintf(err, err_sz, "%s", *r.error ? r.error : "could not connect");
		free(nc);
		return NULL;
	}
#ifdef SO_NOSIGPIPE
	{
		int one = 1;
		setsockopt(nc->c.fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	}
#endif
	if (tls && tls_start(&nc->c, host, &r)) {
		if (err && err_sz)
			snprintf(err, err_sz, "%s", *r.error ? r.error : "TLS handshake failed");
		conn_close(&nc->c);
		free(nc);
		return NULL;
	}
	return nc;
}

int net_conn_fd(const struct net_conn *c)
{
	return c ? c->c.fd : -1;
}

int net_conn_pending(const struct net_conn *c)
{
#ifndef SOIE_NO_TLS
	if (c && c->c.tls && gnutls_record_check_pending(c->c.tls) > 0)
		return 1;
#else
	(void)c;
#endif
	return 0;
}

int net_conn_write(struct net_conn *c, const void *buf, size_t n)
{
	const char *s = (const char *)buf;

	if (!c || c->c.fd < 0)
		return -1;
	while (n) {
		ssize_t k;
#ifndef SOIE_NO_TLS
		if (c->c.tls) {
			k = gnutls_record_send(c->c.tls, s, n);
			if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED)
				continue;
		} else
#endif
		{
#ifdef MSG_NOSIGNAL
			k = send(c->c.fd, s, n, MSG_NOSIGNAL);
#else
			k = write(c->c.fd, s, n);
#endif
			if (k < 0 && errno == EINTR)
				continue;
		}
		if (k <= 0)
			return -1;
		s += k;
		n -= (size_t)k;
	}
	return 0;
}

long net_conn_read(struct net_conn *c, void *buf, size_t n, int timeout_ms)
{
	struct pollfd p;
	ssize_t k;

	if (!c || c->c.fd < 0 || !buf || !n)
		return -1;
	for (;;) {
		if (!net_conn_pending(c)) {
			int pr;

			p.fd = c->c.fd;
			p.events = POLLIN;
			p.revents = 0;
			pr = poll(&p, 1, timeout_ms);
			if (pr == 0)
				return -2;
			if (pr < 0) {
				if (errno == EINTR)
					continue;
				return -1;
			}
		}
#ifndef SOIE_NO_TLS
		if (c->c.tls) {
			k = gnutls_record_recv(c->c.tls, buf, n);
			if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED) {
				if (timeout_ms == 0)
					return -2;
				continue;
			}
			if (k == GNUTLS_E_PREMATURE_TERMINATION)
				return 0;
			return (long)k;
		}
#endif
		k = read(c->c.fd, buf, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			if (timeout_ms == 0)
				return -2;
			continue;
		}
		return (long)k;
	}
}

void net_conn_close(struct net_conn *c)
{
	if (!c)
		return;
	conn_close(&c->c);
	free(c);
}

int net_is_blocked(const char *url, const char *first_party, int flags)
{
	soie_request rq;

	if (!__atomic_load_n(&blocking, __ATOMIC_RELAXED))
		return 0;
	memset(&rq, 0, sizeof(rq));
	rq.url = url;
	rq.first_party = first_party;
	rq.flags = flags;
	return soie_ext_blocked(&rq) != 0;
}

const char *net_user_agent(const char *host)
{
	return active_user_agent_for(host);
}
