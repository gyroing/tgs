/*
 * Native proxy support: SOCKS5 (RFC 1928 / RFC 1929), HTTP CONNECT
 * (RFC 9110), and HTTP forward proxy, with ALL_PROXY / HTTPS_PROXY /
 * HTTP_PROXY / NO_PROXY, SOIE_PROXY, settings, and CLI overrides.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "proxy.h"
#include "debug.h"

#define HTTP_CONNECT_MAX_HDR 16384u

static pthread_mutex_t proxy_lock = PTHREAD_MUTEX_INITIALIZER;
static int override_set;
static char override_url[1024];
static int no_proxy_override_set;
static char no_proxy_override[1024];
static char settings_proxy[1024];
static char settings_no_proxy[1024];

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* Percent-decode src[0..len) into dst (dst_sz bytes). Rejects NUL/CR/LF. */
static int pct_decode(const char *src, size_t len, char *dst, size_t dst_sz)
{
	size_t i = 0, o = 0;

	while (i < len) {
		unsigned char ch;

		if (src[i] == '%' && i + 2 < len) {
			int hi = hexval((unsigned char)src[i + 1]);
			int lo = hexval((unsigned char)src[i + 2]);
			if (hi < 0 || lo < 0)
				return -1;
			ch = (unsigned char)((hi << 4) | lo);
			i += 3;
		} else {
			ch = (unsigned char)src[i++];
		}
		if (ch == '\0' || ch == '\r' || ch == '\n')
			return -1;
		if (o + 1 >= dst_sz)
			return -1;
		dst[o++] = (char)ch;
	}
	dst[o] = '\0';
	return 0;
}

static int is_direct_keyword(const char *s, size_t len)
{
	return (len == 4 && !strncasecmp(s, "none", 4)) ||
		(len == 6 && !strncasecmp(s, "direct", 6));
}

int proxy_parse_url(const char *url, struct proxy_cfg *out)
{
	const char *p, *end, *scheme_end, *auth_end, *at, *host_start, *host_end;
	const char *port_start = NULL;
	size_t len, hlen;
	int type = PROXY_HTTP;
	const char *def_port = "80";

	memset(out, 0, sizeof(*out));
	if (!url)
		return 0;
	p = url;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	end = p + strlen(p);
	while (end > p && (end[-1] == ' ' || end[-1] == '\t' ||
	       end[-1] == '\r' || end[-1] == '\n'))
		end--;
	len = (size_t)(end - p);
	if (!len || is_direct_keyword(p, len)) {
		out->type = PROXY_NONE;
		return 0;
	}

	scheme_end = strstr(p, "://");
	if (scheme_end && scheme_end < end) {
		size_t slen = (size_t)(scheme_end - p);
		if (slen == 4 && !strncasecmp(p, "http", 4)) {
			type = PROXY_HTTP;
			def_port = "80";
		} else if ((slen == 6 && !strncasecmp(p, "socks5", 6)) ||
			   (slen == 5 && !strncasecmp(p, "socks", 5))) {
			type = PROXY_SOCKS5;
			def_port = "1080";
		} else if (slen == 7 && !strncasecmp(p, "socks5h", 7)) {
			type = PROXY_SOCKS5H;
			def_port = "1080";
		} else {
			return -1;
		}
		p = scheme_end + 3;
	}

	/* Reject query/fragment or non-trivial path (allow optional trailing '/') */
	auth_end = p;
	while (auth_end < end && *auth_end != '/' && *auth_end != '?' &&
	       *auth_end != '#')
		auth_end++;
	if (auth_end < end) {
		if (*auth_end != '/' || auth_end + 1 != end)
			return -1;
	}
	if (auth_end == p)
		return -1;

	/* Optional user[:pass]@ (use last '@' in authority) */
	at = NULL;
	{
		const char *q;
		for (q = p; q < auth_end; q++)
			if (*q == '@')
				at = q;
	}
	if (at) {
		const char *colon = memchr(p, ':', (size_t)(at - p));
		if (colon) {
			if (pct_decode(p, (size_t)(colon - p), out->user,
			    sizeof(out->user)) < 0)
				return -1;
			if (pct_decode(colon + 1, (size_t)(at - (colon + 1)),
			    out->pass, sizeof(out->pass)) < 0)
				return -1;
		} else {
			if (pct_decode(p, (size_t)(at - p), out->user,
			    sizeof(out->user)) < 0)
				return -1;
			out->pass[0] = '\0';
		}
		out->has_auth = 1;
		p = at + 1;
	}
	if (p >= auth_end)
		return -1;

	/* Host (bracketed IPv6 or hostname/IPv4) + optional :port */
	if (*p == '[') {
		const char *rb = memchr(p + 1, ']', (size_t)(auth_end - p - 1));
		if (!rb || rb == p + 1)
			return -1;
		host_start = p + 1;
		host_end = rb;
		hlen = (size_t)(host_end - host_start);
		if (hlen >= sizeof(out->host) ||
		    strspn(host_start, "0123456789abcdefABCDEF:.") < hlen)
			return -1;
		if (rb + 1 < auth_end) {
			if (rb[1] != ':')
				return -1;
			port_start = rb + 2;
		}
	} else {
		const char *colon = memchr(p, ':', (size_t)(auth_end - p));
		host_start = p;
		host_end = colon ? colon : auth_end;
		hlen = (size_t)(host_end - host_start);
		if (!hlen || hlen >= sizeof(out->host) ||
		    strspn(host_start,
			"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
			"0123456789.-_") < hlen)
			return -1;
		if (colon)
			port_start = colon + 1;
	}
	memcpy(out->host, host_start, hlen);
	out->host[hlen] = '\0';

	if (port_start) {
		size_t plen = (size_t)(auth_end - port_start);
		long pv;
		if (!plen || plen >= sizeof(out->port) ||
		    strspn(port_start, "0123456789") != plen)
			return -1;
		memcpy(out->port, port_start, plen);
		out->port[plen] = '\0';
		pv = strtol(out->port, NULL, 10);
		if (pv <= 0 || pv > 65535)
			return -1;
	} else {
		snprintf(out->port, sizeof(out->port), "%s", def_port);
	}

	out->type = type;
	return 0;
}

static int cidr_match(const char *pat_ip, int prefix_len, const char *host_ip)
{
	unsigned char a[16], b[16];
	int bits, full, rem;

	if (inet_pton(AF_INET, pat_ip, a) == 1 &&
	    inet_pton(AF_INET, host_ip, b) == 1) {
		bits = 32;
	} else if (inet_pton(AF_INET6, pat_ip, a) == 1 &&
		   inet_pton(AF_INET6, host_ip, b) == 1) {
		bits = 128;
	} else {
		return 0;
	}
	if (prefix_len < 0 || prefix_len > bits)
		return 0;
	full = prefix_len / 8;
	rem = prefix_len % 8;
	if (full > 0 && memcmp(a, b, (size_t)full) != 0)
		return 0;
	if (rem > 0) {
		unsigned char mask = (unsigned char)(0xffu << (8 - rem));
		if ((a[full] & mask) != (b[full] & mask))
			return 0;
	}
	return 1;
}

int proxy_no_proxy_match(const char *no_proxy, const char *host,
	const char *port)
{
	char hbuf[260];
	size_t hlen;
	const char *p;

	if (!no_proxy || !*no_proxy || !host || !*host)
		return 0;

	/* Normalize host: strip optional IPv6 brackets and trailing FQDN dot */
	if (host[0] == '[') {
		size_t n = strlen(host);
		if (n >= 2 && host[n - 1] == ']') {
			if (n - 2 >= sizeof(hbuf))
				return 0;
			memcpy(hbuf, host + 1, n - 2);
			hbuf[n - 2] = '\0';
		} else {
			snprintf(hbuf, sizeof(hbuf), "%s", host);
		}
	} else {
		snprintf(hbuf, sizeof(hbuf), "%s", host);
	}
	hlen = strlen(hbuf);
	while (hlen > 0 && hbuf[hlen - 1] == '.')
		hbuf[--hlen] = '\0';
	if (!hlen)
		return 0;

	p = no_proxy;
	while (*p) {
		const char *s, *e;
		char tok[300], pat[300], pport[16] = "";
		char *slash;
		size_t tlen, plen;

		while (*p == ',' || *p == ' ' || *p == '\t')
			p++;
		s = p;
		while (*p && *p != ',')
			p++;
		e = p;
		while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
			e--;
		tlen = (size_t)(e - s);
		if (!tlen || tlen >= sizeof(tok))
			continue;
		memcpy(tok, s, tlen);
		tok[tlen] = '\0';

		if (tlen == 1 && tok[0] == '*')
			return 1;

		/* Extract optional IPv6 brackets and optional :port */
		if (tok[0] == '[') {
			char *rb = strchr(tok + 1, ']');
			if (!rb || rb == tok + 1)
				continue;
			plen = (size_t)(rb - (tok + 1));
			if (plen >= sizeof(pat))
				continue;
			memcpy(pat, tok + 1, plen);
			pat[plen] = '\0';
			if (rb[1] == ':') {
				snprintf(pport, sizeof(pport), "%s", rb + 2);
			} else if (rb[1] == '/') {
				/* [fc00::]/7 style */
				if (plen + strlen(rb + 1) < sizeof(pat))
					strcat(pat, rb + 1);
			} else if (rb[1] != '\0') {
				continue;
			}
		} else {
			char *c1 = strchr(tok, ':');
			char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
			if (c1 && !c2 && !strchr(c1 + 1, '/')) {
				plen = (size_t)(c1 - tok);
				if (!plen || plen >= sizeof(pat))
					continue;
				memcpy(pat, tok, plen);
				pat[plen] = '\0';
				snprintf(pport, sizeof(pport), "%s", c1 + 1);
			} else {
				snprintf(pat, sizeof(pat), "%s", tok);
			}
		}

		if (pport[0]) {
			if (!port || strcmp(port, pport) != 0)
				continue;
		}

		/* CIDR match: ip/prefix */
		slash = strchr(pat, '/');
		if (slash) {
			char *ep = NULL;
			long pfx;
			*slash = '\0';
			if (!slash[1])
				continue;
			pfx = strtol(slash + 1, &ep, 10);
			if (ep && *ep == '\0' &&
			    cidr_match(pat, (int)pfx, hbuf))
				return 1;
			continue;
		}

		/* Exact IPv4/IPv6 literal match (canonicalized) */
		{
			unsigned char a[16], b[16];
			if ((inet_pton(AF_INET, pat, a) == 1 &&
			     inet_pton(AF_INET, hbuf, b) == 1 &&
			     memcmp(a, b, 4) == 0) ||
			    (inet_pton(AF_INET6, pat, a) == 1 &&
			     inet_pton(AF_INET6, hbuf, b) == 1 &&
			     memcmp(a, b, 16) == 0))
				return 1;
		}

		/* Hostname exact or domain suffix match */
		{
			char *hp = pat;
			size_t pl;

			if (hp[0] == '*' && hp[1] == '.')
				hp += 2;
			while (*hp == '.')
				hp++;
			pl = strlen(hp);
			while (pl > 0 && hp[pl - 1] == '.')
				hp[--pl] = '\0';
			if (!pl)
				continue;
			if (!strcasecmp(hbuf, hp))
				return 1;
			if (hlen > pl && hbuf[hlen - pl - 1] == '.' &&
			    !strcasecmp(hbuf + hlen - pl, hp))
				return 1;
		}
	}
	return 0;
}

int proxy_set_override(const char *url)
{
	struct proxy_cfg tmp;

	if (url && proxy_parse_url(url, &tmp) < 0)
		return -1;
	pthread_mutex_lock(&proxy_lock);
	if (!url) {
		override_set = 0;
		override_url[0] = '\0';
	} else {
		override_set = 1;
		snprintf(override_url, sizeof(override_url), "%s", url);
	}
	pthread_mutex_unlock(&proxy_lock);
	return 0;
}

void proxy_set_no_proxy_override(const char *list)
{
	pthread_mutex_lock(&proxy_lock);
	if (!list) {
		no_proxy_override_set = 0;
		no_proxy_override[0] = '\0';
	} else {
		no_proxy_override_set = 1;
		snprintf(no_proxy_override, sizeof(no_proxy_override), "%s",
			list);
	}
	pthread_mutex_unlock(&proxy_lock);
}

void proxy_set_settings(const char *proxy_url, const char *no_proxy)
{
	pthread_mutex_lock(&proxy_lock);
	snprintf(settings_proxy, sizeof(settings_proxy), "%s",
		proxy_url ? proxy_url : "");
	snprintf(settings_no_proxy, sizeof(settings_no_proxy), "%s",
		no_proxy ? no_proxy : "");
	pthread_mutex_unlock(&proxy_lock);
}

static const char *env_nonempty(const char *a, const char *b)
{
	const char *v = a ? getenv(a) : NULL;

	if (v && *v)
		return v;
	v = b ? getenv(b) : NULL;
	return (v && *v) ? v : NULL;
}

const char *proxy_env_summary(void)
{
	const char *v;

	if ((v = env_nonempty("SOIE_PROXY", NULL)))
		return v;
	if ((v = env_nonempty("ALL_PROXY", "all_proxy")))
		return v;
	if ((v = env_nonempty("HTTPS_PROXY", "https_proxy")))
		return v;
	if ((v = env_nonempty("HTTP_PROXY", "http_proxy")))
		return v;
	return NULL;
}

int proxy_resolve(const char *scheme, const char *host, const char *port,
	struct proxy_cfg *out)
{
	int ov_set, np_ov_set;
	char ov_url[1024], np_ov[1024], st_px[1024], st_np[1024];
	const char *np_list = NULL;
	const char *raw = NULL;
	int is_secure;

	memset(out, 0, sizeof(*out));
	if (!scheme)
		scheme = "http";

	pthread_mutex_lock(&proxy_lock);
	ov_set = override_set;
	memcpy(ov_url, override_url, sizeof(ov_url));
	np_ov_set = no_proxy_override_set;
	memcpy(np_ov, no_proxy_override, sizeof(np_ov));
	memcpy(st_px, settings_proxy, sizeof(st_px));
	memcpy(st_np, settings_no_proxy, sizeof(st_np));
	pthread_mutex_unlock(&proxy_lock);

	/* 1. Determine NO_PROXY bypass list */
	if (np_ov_set)
		np_list = np_ov;
	else if ((np_list = env_nonempty("SOIE_NO_PROXY", NULL)) != NULL)
		;
	else if (st_np[0])
		np_list = st_np;
	else
		np_list = env_nonempty("NO_PROXY", "no_proxy");

	if (np_list && *np_list && proxy_no_proxy_match(np_list, host, port)) {
		out->type = PROXY_NONE;
		return 0;
	}

	/* 2. Determine proxy URL by precedence */
	is_secure = !strcasecmp(scheme, "https") || !strcasecmp(scheme, "wss");
	if (ov_set) {
		raw = ov_url;
	} else if ((raw = env_nonempty("SOIE_PROXY", NULL)) != NULL) {
		;
	} else if (st_px[0]) {
		raw = st_px;
	} else {
		if (is_secure)
			raw = env_nonempty("HTTPS_PROXY", "https_proxy");
		else
			raw = env_nonempty("HTTP_PROXY", "http_proxy");
		if (!raw)
			raw = env_nonempty("ALL_PROXY", "all_proxy");
	}

	if (!raw || !*raw) {
		out->type = PROXY_NONE;
		return 0;
	}
	return proxy_parse_url(raw, out);
}

static uint64_t fnv1a_feed(uint64_t h, const void *data, size_t n)
{
	const unsigned char *p = (const unsigned char *)data;
	size_t i;

	for (i = 0; i < n; i++) {
		h ^= (uint64_t)p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

uint64_t proxy_cfg_hash(const struct proxy_cfg *cfg)
{
	uint64_t h = 14695981039346656037ULL;
	unsigned char sep = 0xffu;

	if (!cfg || cfg->type == PROXY_NONE)
		return 0;
	h = fnv1a_feed(h, &cfg->type, sizeof(cfg->type));
	h = fnv1a_feed(h, cfg->host, strlen(cfg->host));
	h = fnv1a_feed(h, &sep, 1);
	h = fnv1a_feed(h, cfg->port, strlen(cfg->port));
	h = fnv1a_feed(h, &sep, 1);
	h = fnv1a_feed(h, &cfg->has_auth, sizeof(cfg->has_auth));
	if (cfg->has_auth) {
		h = fnv1a_feed(h, cfg->user, strlen(cfg->user));
		h = fnv1a_feed(h, &sep, 1);
		h = fnv1a_feed(h, cfg->pass, strlen(cfg->pass));
	}
	return h;
}

static void b64_encode(const unsigned char *in, size_t n, char *out)
{
	static const char t[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i;
	char *o = out;

	for (i = 0; i < n; i += 3) {
		unsigned v = ((unsigned)in[i] << 16) |
			(i + 1 < n ? (unsigned)in[i + 1] << 8 : 0u) |
			(i + 2 < n ? (unsigned)in[i + 2] : 0u);
		*o++ = t[(v >> 18) & 63u];
		*o++ = t[(v >> 12) & 63u];
		*o++ = i + 1 < n ? t[(v >> 6) & 63u] : '=';
		*o++ = i + 2 < n ? t[v & 63u] : '=';
	}
	*o = '\0';
}

int proxy_format_auth_header(const struct proxy_cfg *cfg, char *out,
	size_t out_sz)
{
	char pair[520];
	char b64[720];
	int plen, w;

	if (!out || !out_sz)
		return -1;
	out[0] = '\0';
	if (!cfg || !cfg->has_auth)
		return 0;
	plen = snprintf(pair, sizeof(pair), "%s:%s", cfg->user, cfg->pass);
	if (plen < 0 || (size_t)plen >= sizeof(pair))
		return -1;
	b64_encode((const unsigned char *)pair, (size_t)plen, b64);
	memset(pair, 0, sizeof(pair));
	w = snprintf(out, out_sz, "Proxy-Authorization: Basic %s\r\n", b64);
	memset(b64, 0, sizeof(b64));
	return (w < 0 || (size_t)w >= out_sz) ? -1 : 0;
}

static int write_all_timeout(int fd, const void *buf, size_t n,
	long long deadline)
{
	const unsigned char *p = (const unsigned char *)buf;

	while (n > 0) {
		struct pollfd pfd;
		long long rem = deadline - now_ms();
		ssize_t k;
		int pr;

		if (rem <= 0)
			return -1;
		pfd.fd = fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		pr = poll(&pfd, 1, (int)(rem > 60000 ? 60000 : rem));
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (pr == 0)
			return -1;
#ifdef MSG_NOSIGNAL
		k = send(fd, p, n, MSG_NOSIGNAL);
#else
		k = write(fd, p, n);
#endif
		if (k < 0) {
			if (errno == EINTR || errno == EAGAIN ||
			    errno == EWOULDBLOCK)
				continue;
			return -1;
		}
		if (k == 0)
			return -1;
		p += (size_t)k;
		n -= (size_t)k;
	}
	return 0;
}

static int read_exact_timeout(int fd, void *buf, size_t n, long long deadline)
{
	unsigned char *p = (unsigned char *)buf;

	while (n > 0) {
		struct pollfd pfd;
		long long rem = deadline - now_ms();
		ssize_t k;
		int pr;

		if (rem <= 0)
			return -1;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		pr = poll(&pfd, 1, (int)(rem > 60000 ? 60000 : rem));
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (pr == 0)
			return -1;
		k = read(fd, p, n);
		if (k < 0) {
			if (errno == EINTR || errno == EAGAIN ||
			    errno == EWOULDBLOCK)
				continue;
			return -1;
		}
		if (k == 0)
			return -1;
		p += (size_t)k;
		n -= (size_t)k;
	}
	return 0;
}

static void set_err(char *err, size_t err_sz, const char *msg)
{
	if (err && err_sz)
		snprintf(err, err_sz, "%s", msg);
}

static const char *socks5_rep_msg(unsigned char rep)
{
	switch (rep) {
	case 0x01: return "SOCKS5 general server failure";
	case 0x02: return "SOCKS5 connection not allowed by ruleset";
	case 0x03: return "SOCKS5 network unreachable";
	case 0x04: return "SOCKS5 host unreachable";
	case 0x05: return "SOCKS5 connection refused by destination";
	case 0x06: return "SOCKS5 TTL expired";
	case 0x07: return "SOCKS5 command not supported";
	case 0x08: return "SOCKS5 address type not supported";
	default:   return "SOCKS5 proxy error";
	}
}

int proxy_socks5_handshake(int fd, const struct proxy_cfg *cfg,
	const char *dst_host, const char *dst_port, int timeout_ms,
	char *err, size_t err_sz)
{
	long long deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 20000);
	unsigned char greet[4], rep[4], req[300], drain[260];
	size_t glen, rlen = 0;
	char clean_host[260];
	unsigned char v4[4], v6[16];
	long port_num;
	int used_domain = 0;

	if (!cfg || !dst_host || !*dst_host || !dst_port || !*dst_port) {
		set_err(err, err_sz, "SOCKS5 bad destination");
		return -1;
	}
	port_num = strtol(dst_port, NULL, 10);
	if (port_num <= 0 || port_num > 65535) {
		set_err(err, err_sz, "SOCKS5 bad port");
		return -1;
	}

	/* 1. Greeting: offer NO AUTH (0x00) and optionally USER/PASS (0x02) */
	greet[0] = 0x05;
	if (cfg->has_auth) {
		greet[1] = 0x02;
		greet[2] = 0x00;
		greet[3] = 0x02;
		glen = 4;
	} else {
		greet[1] = 0x01;
		greet[2] = 0x00;
		glen = 3;
	}
	if (write_all_timeout(fd, greet, glen, deadline) < 0 ||
	    read_exact_timeout(fd, rep, 2, deadline) < 0) {
		set_err(err, err_sz, "SOCKS5 proxy handshake failed");
		return -1;
	}
	if (rep[0] != 0x05) {
		set_err(err, err_sz, "SOCKS5 proxy protocol error");
		return -1;
	}
	if (rep[1] == 0x02) {
		/* RFC 1929 username/password subnegotiation */
		unsigned char auth[520];
		size_t ulen, plen, alen = 0;

		if (!cfg->has_auth) {
			set_err(err, err_sz,
				"SOCKS5 proxy requires authentication");
			return -1;
		}
		ulen = strlen(cfg->user);
		plen = strlen(cfg->pass);
		if (ulen > 255u || plen > 255u) {
			set_err(err, err_sz,
				"SOCKS5 credentials too long");
			return -1;
		}
		auth[alen++] = 0x01;
		auth[alen++] = (unsigned char)ulen;
		if (ulen) {
			memcpy(auth + alen, cfg->user, ulen);
			alen += ulen;
		}
		auth[alen++] = (unsigned char)plen;
		if (plen) {
			memcpy(auth + alen, cfg->pass, plen);
			alen += plen;
		}
		if (write_all_timeout(fd, auth, alen, deadline) < 0) {
			memset(auth, 0, sizeof(auth));
			set_err(err, err_sz, "SOCKS5 authentication send failed");
			return -1;
		}
		memset(auth, 0, sizeof(auth));
		if (read_exact_timeout(fd, rep, 2, deadline) < 0) {
			set_err(err, err_sz,
				"SOCKS5 authentication response failed");
			return -1;
		}
		if (rep[0] != 0x01 || rep[1] != 0x00) {
			set_err(err, err_sz, "SOCKS5 proxy authentication failed");
			return -1;
		}
	} else if (rep[1] == 0xffu) {
		set_err(err, err_sz,
			"SOCKS5 proxy rejected authentication methods");
		return -1;
	} else if (rep[1] != 0x00) {
		set_err(err, err_sz, "SOCKS5 proxy unsupported auth method");
		return -1;
	}

	/* 2. CONNECT request */
	if (dst_host[0] == '[') {
		size_t n = strlen(dst_host);
		if (n >= 2 && dst_host[n - 1] == ']' &&
		    n - 2 < sizeof(clean_host)) {
			memcpy(clean_host, dst_host + 1, n - 2);
			clean_host[n - 2] = '\0';
		} else {
			snprintf(clean_host, sizeof(clean_host), "%s", dst_host);
		}
	} else {
		snprintf(clean_host, sizeof(clean_host), "%s", dst_host);
	}

	req[rlen++] = 0x05;	/* VER */
	req[rlen++] = 0x01;	/* CMD = CONNECT */
	req[rlen++] = 0x00;	/* RSV */
	if (inet_pton(AF_INET, clean_host, v4) == 1) {
		req[rlen++] = 0x01;	/* ATYP = IPv4 */
		memcpy(req + rlen, v4, 4);
		rlen += 4;
	} else if (inet_pton(AF_INET6, clean_host, v6) == 1) {
		req[rlen++] = 0x04;	/* ATYP = IPv6 */
		memcpy(req + rlen, v6, 16);
		rlen += 16;
	} else {
		size_t hlen = strlen(clean_host);
		if (!hlen || hlen > 255u) {
			set_err(err, err_sz, "SOCKS5 destination host too long");
			return -1;
		}
		req[rlen++] = 0x03;	/* ATYP = DOMAINNAME */
		req[rlen++] = (unsigned char)hlen;
		memcpy(req + rlen, clean_host, hlen);
		rlen += hlen;
		used_domain = 1;
	}
	req[rlen++] = (unsigned char)((port_num >> 8) & 0xff);
	req[rlen++] = (unsigned char)(port_num & 0xff);

	if (write_all_timeout(fd, req, rlen, deadline) < 0 ||
	    read_exact_timeout(fd, rep, 4, deadline) < 0) {
		set_err(err, err_sz, "SOCKS5 CONNECT failed");
		return -1;
	}
	if (rep[0] != 0x05) {
		set_err(err, err_sz, "SOCKS5 proxy invalid CONNECT reply");
		return -1;
	}
	if (rep[1] != 0x00) {
		set_err(err, err_sz, socks5_rep_msg(rep[1]));
		if (rep[1] == 0x08 && used_domain)
			return -2;
		return -1;
	}

	/* 3. Consume BND.ADDR + BND.PORT */
	if (rep[3] == 0x01) {
		if (read_exact_timeout(fd, drain, 6, deadline) < 0) {
			set_err(err, err_sz, "SOCKS5 reply truncated");
			return -1;
		}
	} else if (rep[3] == 0x04) {
		if (read_exact_timeout(fd, drain, 18, deadline) < 0) {
			set_err(err, err_sz, "SOCKS5 reply truncated");
			return -1;
		}
	} else if (rep[3] == 0x03) {
		unsigned char alen = 0;
		if (read_exact_timeout(fd, &alen, 1, deadline) < 0 ||
		    read_exact_timeout(fd, drain, (size_t)alen + 2u,
			deadline) < 0) {
			set_err(err, err_sz, "SOCKS5 reply truncated");
			return -1;
		}
	} else {
		set_err(err, err_sz, "SOCKS5 invalid bind address type");
		return -1;
	}

	debug(2, "proxy: SOCKS5 tunnel ready to %s:%s via %s:%s",
		dst_host, dst_port, cfg->host, cfg->port);
	return 0;
}

int proxy_http_connect(int fd, const struct proxy_cfg *cfg,
	const char *dst_host, const char *dst_port, int timeout_ms,
	char *err, size_t err_sz)
{
	long long deadline = now_ms() + (timeout_ms > 0 ? timeout_ms : 20000);
	char target[280], auth_hdr[800], req[1600];
	char *resp;
	size_t rlen = 0;
	int n, status = 0;

	if (!cfg || !dst_host || !*dst_host || !dst_port || !*dst_port) {
		set_err(err, err_sz, "HTTP proxy bad destination");
		return -1;
	}
	if (strchr(dst_host, ':') && dst_host[0] != '[')
		snprintf(target, sizeof(target), "[%s]:%s", dst_host, dst_port);
	else
		snprintf(target, sizeof(target), "%s:%s", dst_host, dst_port);

	if (proxy_format_auth_header(cfg, auth_hdr, sizeof(auth_hdr)) < 0) {
		set_err(err, err_sz, "HTTP proxy credentials too long");
		return -1;
	}
	n = snprintf(req, sizeof(req),
		"CONNECT %s HTTP/1.1\r\n"
		"Host: %s\r\n"
		"Proxy-Connection: keep-alive\r\n"
		"%s"
		"\r\n",
		target, target, auth_hdr);
	memset(auth_hdr, 0, sizeof(auth_hdr));
	if (n <= 0 || (size_t)n >= sizeof(req)) {
		set_err(err, err_sz, "HTTP CONNECT request too large");
		return -1;
	}
	if (write_all_timeout(fd, req, (size_t)n, deadline) < 0) {
		memset(req, 0, sizeof(req));
		set_err(err, err_sz, "HTTP proxy CONNECT send failed");
		return -1;
	}
	memset(req, 0, sizeof(req));

	/* Read strictly 1 byte at a time until \r\n\r\n so zero tunneled
	 * bytes (e.g. TLS ServerHello or WebSocket frames) are over-read. */
	resp = malloc(HTTP_CONNECT_MAX_HDR + 1u);
	if (!resp) {
		set_err(err, err_sz, "out of memory");
		return -1;
	}
	for (;;) {
		char ch;
		if (rlen >= HTTP_CONNECT_MAX_HDR) {
			free(resp);
			set_err(err, err_sz,
				"HTTP proxy CONNECT response too large");
			return -1;
		}
		if (read_exact_timeout(fd, &ch, 1, deadline) < 0) {
			free(resp);
			set_err(err, err_sz,
				"HTTP proxy CONNECT response failed");
			return -1;
		}
		resp[rlen++] = ch;
		if (rlen >= 4 && resp[rlen - 4] == '\r' &&
		    resp[rlen - 3] == '\n' && resp[rlen - 2] == '\r' &&
		    resp[rlen - 1] == '\n')
			break;
	}
	resp[rlen] = '\0';

	if (strncasecmp(resp, "HTTP/", 5) != 0 ||
	    sscanf(resp, "HTTP/%*s %d", &status) != 1) {
		free(resp);
		set_err(err, err_sz, "HTTP proxy invalid CONNECT response");
		return -1;
	}
	free(resp);

	if (status >= 200 && status < 300) {
		debug(2, "proxy: HTTP CONNECT tunnel ready to %s via %s:%s",
			target, cfg->host, cfg->port);
		return 0;
	}
	if (status == 407) {
		set_err(err, err_sz,
			"HTTP proxy authentication required (407)");
		return -1;
	}
	if (err && err_sz)
		snprintf(err, err_sz,
			"HTTP proxy CONNECT failed (HTTP %d)", status);
	return -1;
}
