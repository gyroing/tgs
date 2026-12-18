/*
 * WebSocket client (RFC 6455): ws:// and wss:// over net_conn (TCP / GnuTLS).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "ws.h"
#include "net.h"
#include "fetch.h"
#include "debug.h"

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define WS_HANDSHAKE_TIMEOUT_MS 15000
#define WS_CLOSE_WAIT_MS        1500
#define WS_MAX_HEADER           32768u
#define WS_MAX_MSG              (32u << 20)
#define WS_MAX_OUT_QUEUE        (16u * 1024u * 1024u)
#define WS_MAX_SOCKETS          64

struct sha1_ctx {
	uint32_t h[5];
	uint64_t bits;
	uint8_t buf[64];
	size_t n;
};

static uint32_t rol32(uint32_t x, unsigned n)
{
	return (x << n) | (x >> (32u - n));
}

static void sha1_block(struct sha1_ctx *s, const uint8_t b[64])
{
	uint32_t w[80], a, bb, c, d, e;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[i * 4] << 24) |
			((uint32_t)b[i * 4 + 1] << 16) |
			((uint32_t)b[i * 4 + 2] << 8) |
			(uint32_t)b[i * 4 + 3];
	for (i = 16; i < 80; i++)
		w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	a = s->h[0]; bb = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4];
	for (i = 0; i < 80; i++) {
		uint32_t fv, k, tmp;
		if (i < 20) {
			fv = (bb & c) | ((~bb) & d);
			k = 0x5A827999u;
		} else if (i < 40) {
			fv = bb ^ c ^ d;
			k = 0x6ED9EBA1u;
		} else if (i < 60) {
			fv = (bb & c) | (bb & d) | (c & d);
			k = 0x8F1BBCDCu;
		} else {
			fv = bb ^ c ^ d;
			k = 0xCA62C1D6u;
		}
		tmp = rol32(a, 5) + fv + e + k + w[i];
		e = d; d = c; c = rol32(bb, 30); bb = a; a = tmp;
	}
	s->h[0] += a; s->h[1] += bb; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_digest(const void *data, size_t len, uint8_t out[20])
{
	struct sha1_ctx s;
	const uint8_t *p = (const uint8_t *)data;
	int i;

	s.h[0] = 0x67452301u; s.h[1] = 0xEFCDAB89u; s.h[2] = 0x98BADCFEu;
	s.h[3] = 0x10325476u; s.h[4] = 0xC3D2E1F0u;
	s.bits = (uint64_t)len * 8u;
	s.n = 0;
	while (len > 0) {
		size_t take = 64u - s.n;
		if (take > len)
			take = len;
		memcpy(s.buf + s.n, p, take);
		s.n += take; p += take; len -= take;
		if (s.n == 64u) {
			sha1_block(&s, s.buf);
			s.n = 0;
		}
	}
	s.buf[s.n++] = 0x80u;
	if (s.n > 56u) {
		memset(s.buf + s.n, 0, 64u - s.n);
		sha1_block(&s, s.buf);
		s.n = 0;
	}
	memset(s.buf + s.n, 0, 56u - s.n);
	for (i = 0; i < 8; i++)
		s.buf[56 + i] = (uint8_t)(s.bits >> (56 - i * 8));
	sha1_block(&s, s.buf);
	for (i = 0; i < 5; i++) {
		out[i * 4] = (uint8_t)(s.h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(s.h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(s.h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)(s.h[i]);
	}
}

static void ws_b64_encode(const uint8_t *in, size_t n, char *out)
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

static void ws_random(uint8_t *buf, size_t n)
{
	int fd = open("/dev/urandom", O_RDONLY);
	size_t got = 0;

	if (fd >= 0) {
		while (got < n) {
			ssize_t k = read(fd, buf + got, n - got);
			if (k <= 0)
				break;
			got += (size_t)k;
		}
		close(fd);
	}
	if (got < n) {
		static uint64_t st = 0;
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		st ^= ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^
			(uint64_t)(uintptr_t)buf;
		if (!st)
			st = 0x9E3779B97F4A7C15ULL;
		while (got < n) {
			st ^= st >> 12;
			st ^= st << 25;
			st ^= st >> 27;
			buf[got++] = (uint8_t)((st * 0x2545F4914F6CDD1DULL) >> 56);
		}
	}
}

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

struct ws_url {
	int tls;
	char host[256];
	char host_hdr[260];
	char port[8];
	char *path;
	char *http_url;
};

static void ws_url_free(struct ws_url *u)
{
	free(u->path);
	free(u->http_url);
	u->path = NULL;
	u->http_url = NULL;
}

static int ws_parse_url(const char *raw, struct ws_url *u)
{
	const char *s, *h, *e, *colon = NULL;
	size_t n, plen, i;
	char *o;

	memset(u, 0, sizeof(*u));
	if (!raw || strchr(raw, '#'))
		return -1;
	if (!strncasecmp(raw, "ws://", 5)) {
		u->tls = 0; h = raw + 5;
	} else if (!strncasecmp(raw, "wss://", 6)) {
		u->tls = 1; h = raw + 6;
	} else {
		return -1;
	}
	for (e = h; *e && *e != '/' && *e != '?'; e++)
		;
	if (memchr(h, '@', (size_t)(e - h)))
		return -1;
	if (*h == '[') {
		const char *rb = memchr(h, ']', (size_t)(e - h));
		if (!rb || rb == h + 1)
			return -1;
		n = (size_t)(rb - h - 1);
		if (n >= sizeof(u->host) ||
		    strspn(h + 1, "0123456789abcdefABCDEF:.") < n)
			return -1;
		memcpy(u->host, h + 1, n);
		u->host[n] = '\0';
		snprintf(u->host_hdr, sizeof(u->host_hdr), "[%s]", u->host);
		if (rb + 1 < e) {
			if (rb[1] != ':')
				return -1;
			colon = rb + 1;
		}
	} else {
		colon = memchr(h, ':', (size_t)(e - h));
		n = (size_t)((colon ? colon : e) - h);
		if (!n || n >= sizeof(u->host) ||
		    strspn(h, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
			"0123456789.-_") < n)
			return -1;
		memcpy(u->host, h, n);
		u->host[n] = '\0';
		snprintf(u->host_hdr, sizeof(u->host_hdr), "%s", u->host);
	}
	if (colon) {
		size_t pl = (size_t)(e - colon - 1);
		long pv;
		if (!pl || pl >= sizeof(u->port) ||
		    strspn(colon + 1, "0123456789") != pl)
			return -1;
		memcpy(u->port, colon + 1, pl);
		u->port[pl] = '\0';
		pv = strtol(u->port, NULL, 10);
		if (pv <= 0 || pv > 65535)
			return -1;
	} else {
		strcpy(u->port, u->tls ? "443" : "80");
	}
	plen = strlen(e);
	u->path = malloc(plen * 3 + 2);
	if (!u->path)
		return -1;
	o = u->path;
	if (*e != '/')
		*o++ = '/';
	for (i = 0; i < plen; i++) {
		unsigned char c = (unsigned char)e[i];
		if (c <= 0x20 || c >= 0x7f) {
			sprintf(o, "%%%02X", c);
			o += 3;
		} else {
			*o++ = (char)c;
		}
	}
	*o = '\0';
	s = u->tls ? "https" : "http";
	u->http_url = malloc(strlen(s) + 3 + strlen(u->host_hdr) + 1 +
		strlen(u->port) + strlen(u->path) + 1);
	if (!u->http_url) {
		ws_url_free(u);
		return -1;
	}
	if (!strcmp(u->port, u->tls ? "443" : "80"))
		sprintf(u->http_url, "%s://%s%s", s, u->host_hdr, u->path);
	else
		sprintf(u->http_url, "%s://%s:%s%s", s, u->host_hdr, u->port,
			u->path);
	return 0;
}

struct ws_out {
	int opcode;
	int close_code;
	unsigned char *data;
	size_t len;
	struct ws_out *next;
};

struct ws_conn {
	unsigned int id;
	unsigned int owner_win;
	char *url;
	char *origin;
	char *first_party;
	char *protocols;
	int flags;
	int wake[2];
	int refs;
	int active;
	int abandoned;
	int closing;
	size_t out_bytes;
	struct ws_out *out_head, *out_tail;
	struct ws_conn *next;
};

static pthread_mutex_t ws_lock = PTHREAD_MUTEX_INITIALIZER;
static struct ws_conn *ws_list;
static unsigned int ws_next_id;
static struct ws_event *ev_head, *ev_tail;

static void ws_out_free_list(struct ws_out *o)
{
	while (o) {
		struct ws_out *next = o->next;
		free(o->data);
		free(o);
		o = next;
	}
}

static void ws_conn_destroy(struct ws_conn *w)
{
	if (w->wake[0] >= 0) close(w->wake[0]);
	if (w->wake[1] >= 0) close(w->wake[1]);
	ws_out_free_list(w->out_head);
	free(w->url);
	free(w->origin);
	free(w->first_party);
	free(w->protocols);
	free(w);
}

static void ws_unref_locked(struct ws_conn *w)
{
	if (--w->refs <= 0)
		ws_conn_destroy(w);
}

static void ws_wake_thread(struct ws_conn *w)
{
	char b = 1;
	if (w->wake[1] >= 0)
		(void)!write(w->wake[1], &b, 1);
}

static void ws_push_event(struct ws_conn *w, int kind, int code,
	int was_clean, const void *data, size_t len)
{
	struct ws_event *ev;

	pthread_mutex_lock(&ws_lock);
	if (w->abandoned) {
		pthread_mutex_unlock(&ws_lock);
		return;
	}
	ev = calloc(1, sizeof(*ev));
	if (!ev) {
		pthread_mutex_unlock(&ws_lock);
		return;
	}
	ev->owner_win = w->owner_win;
	ev->ws_id = w->id;
	ev->kind = kind;
	ev->code = code;
	ev->was_clean = was_clean;
	ev->len = len;
	ev->data = malloc(len + 1);
	if (!ev->data) {
		free(ev);
		pthread_mutex_unlock(&ws_lock);
		return;
	}
	if (len && data)
		memcpy(ev->data, data, len);
	ev->data[len] = '\0';
	if (ev_tail)
		ev_tail->next = ev;
	else
		ev_head = ev;
	ev_tail = ev;
	pthread_mutex_unlock(&ws_lock);
	fetch_wake();
}

static int token_in_csv(const char *csv, const char *tok)
{
	const char *p = csv;
	size_t tlen;
	if (!csv || !tok || !*tok)
		return 0;
	tlen = strlen(tok);
	while (*p) {
		const char *s, *e;
		while (*p == ' ' || *p == '\t' || *p == ',') p++;
		s = p;
		while (*p && *p != ',') p++;
		e = p;
		while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
		if ((size_t)(e - s) == tlen && !strncasecmp(s, tok, tlen))
			return 1;
	}
	return 0;
}

static int token_exact_in_csv(const char *csv, const char *tok)
{
	const char *p = csv;
	size_t tlen;
	if (!csv || !tok || !*tok)
		return 0;
	tlen = strlen(tok);
	while (*p) {
		const char *s, *e;
		while (*p == ' ' || *p == '\t' || *p == ',') p++;
		s = p;
		while (*p && *p != ',') p++;
		e = p;
		while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
		if ((size_t)(e - s) == tlen && !memcmp(s, tok, tlen))
			return 1;
	}
	return 0;
}

static int append_buf(char **buf, size_t *len, size_t *cap,
	const void *src, size_t n)
{
	if (*len + n + 1 > *cap) {
		size_t ncap = *cap ? *cap * 2 : 1024;
		char *nb;
		while (ncap < *len + n + 1)
			ncap *= 2;
		nb = realloc(*buf, ncap);
		if (!nb)
			return -1;
		*buf = nb;
		*cap = ncap;
	}
	if (n)
		memcpy(*buf + *len, src, n);
	*len += n;
	(*buf)[*len] = '\0';
	return 0;
}

static int append_str(char **buf, size_t *len, size_t *cap, const char *s)
{
	return append_buf(buf, len, cap, s, strlen(s));
}

static int ws_write_frame(struct net_conn *nc, int opcode,
	const unsigned char *payload, size_t len)
{
	uint8_t hdr[14], mask[4];
	size_t hlen = 2, off = 0;

	hdr[0] = (uint8_t)(0x80u | ((unsigned)opcode & 0x0Fu));
	if (len < 126u) {
		hdr[1] = (uint8_t)(0x80u | len);
	} else if (len <= 0xFFFFu) {
		hdr[1] = 0x80u | 126u;
		hdr[2] = (uint8_t)(len >> 8);
		hdr[3] = (uint8_t)(len & 0xFFu);
		hlen = 4;
	} else {
		uint64_t l64 = (uint64_t)len;
		int i;
		hdr[1] = 0x80u | 127u;
		for (i = 0; i < 8; i++)
			hdr[2 + i] = (uint8_t)(l64 >> (56 - i * 8));
		hlen = 10;
	}
	ws_random(mask, 4);
	memcpy(hdr + hlen, mask, 4);
	hlen += 4;
	if (len <= 4096u) {
		uint8_t pkt[14 + 4096];
		size_t i;
		memcpy(pkt, hdr, hlen);
		for (i = 0; i < len; i++)
			pkt[hlen + i] = payload[i] ^ mask[i & 3u];
		return net_conn_write(nc, pkt, hlen + len);
	}
	if (net_conn_write(nc, hdr, hlen))
		return -1;
	while (off < len) {
		uint8_t chunk[8192];
		size_t n = len - off, i;
		if (n > sizeof(chunk))
			n = sizeof(chunk);
		for (i = 0; i < n; i++)
			chunk[i] = payload[off + i] ^ mask[(off + i) & 3u];
		if (net_conn_write(nc, chunk, n))
			return -1;
		off += n;
	}
	return 0;
}

static int ws_send_close_frame(struct net_conn *nc, int code,
	const unsigned char *reason, size_t rlen)
{
	unsigned char buf[125];
	size_t n = 0;

	if (code > 0) {
		buf[0] = (uint8_t)((code >> 8) & 0xFF);
		buf[1] = (uint8_t)(code & 0xFF);
		n = 2;
		if (reason && rlen) {
			if (rlen > 123u)
				rlen = 123u;
			memcpy(buf + 2, reason, rlen);
			n += rlen;
		}
	}
	return ws_write_frame(nc, 8, buf, n);
}

static int ws_handshake(struct ws_conn *w, struct ws_url *u,
	struct net_conn *nc, char *proto_out, size_t proto_sz,
	unsigned char **extra_out, size_t *extra_len)
{
	uint8_t key_raw[16], sha[20];
	char key_b64[32], accept_src[96], accept_exp[32];
	char *req = NULL, *resp = NULL, *hend = NULL, *cookie = NULL;
	size_t req_len = 0, req_cap = 0, resp_len = 0, resp_cap = 0;
	const char *fp = (w->first_party && *w->first_party) ?
		w->first_party : u->http_url;
	const char *ua = net_user_agent(u->host);
	int dflt = !strcmp(u->port, u->tls ? "443" : "80");
	long long deadline = now_ms() + WS_HANDSHAKE_TIMEOUT_MS;
	int status = 0, has_upgrade = 0, has_conn = 0, has_accept = 0;
	char *line, *p;

	*proto_out = '\0';
	*extra_out = NULL;
	*extra_len = 0;

	ws_random(key_raw, sizeof(key_raw));
	ws_b64_encode(key_raw, sizeof(key_raw), key_b64);
	snprintf(accept_src, sizeof(accept_src), "%s%s", key_b64, WS_GUID);
	sha1_digest(accept_src, strlen(accept_src), sha);
	ws_b64_encode(sha, sizeof(sha), accept_exp);

	if (append_str(&req, &req_len, &req_cap, "GET ") ||
	    append_str(&req, &req_len, &req_cap, u->path) ||
	    append_str(&req, &req_len, &req_cap, " HTTP/1.1\r\nHost: ") ||
	    append_str(&req, &req_len, &req_cap, u->host_hdr) ||
	    (!dflt && (append_str(&req, &req_len, &req_cap, ":") ||
	     append_str(&req, &req_len, &req_cap, u->port))) ||
	    append_str(&req, &req_len, &req_cap,
		"\r\nUpgrade: websocket\r\n"
		"Connection: Upgrade\r\n"
		"Sec-WebSocket-Key: ") ||
	    append_str(&req, &req_len, &req_cap, key_b64) ||
	    append_str(&req, &req_len, &req_cap,
		"\r\nSec-WebSocket-Version: 13\r\n"
		"User-Agent: ") ||
	    append_str(&req, &req_len, &req_cap, ua) ||
	    append_str(&req, &req_len, &req_cap, "\r\n")) {
		free(req);
		return -1;
	}
	if (w->origin && *w->origin && strcmp(w->origin, "null") != 0) {
		if (append_str(&req, &req_len, &req_cap, "Origin: ") ||
		    append_str(&req, &req_len, &req_cap, w->origin) ||
		    append_str(&req, &req_len, &req_cap, "\r\n")) {
			free(req);
			return -1;
		}
	}
	if (w->protocols && *w->protocols) {
		if (append_str(&req, &req_len, &req_cap,
			"Sec-WebSocket-Protocol: ") ||
		    append_str(&req, &req_len, &req_cap, w->protocols) ||
		    append_str(&req, &req_len, &req_cap, "\r\n")) {
			free(req);
			return -1;
		}
	}
	if (!(w->flags & SOIE_REQ_NO_COOKIES) &&
	    (cookie = soie_cookies_get(u->http_url, fp,
	     (w->flags & SOIE_REQ_PRIVATE) ? SOIE_COOKIE_PRIVATE : 0))) {
		int err = append_str(&req, &req_len, &req_cap, "Cookie: ") ||
			append_str(&req, &req_len, &req_cap, cookie) ||
			append_str(&req, &req_len, &req_cap, "\r\n");
		free(cookie);
		if (err) {
			free(req);
			return -1;
		}
	}
	if (append_str(&req, &req_len, &req_cap, "\r\n") ||
	    net_conn_write(nc, req, req_len)) {
		free(req);
		return -1;
	}
	free(req);

	while (!hend) {
		char tmp[2048];
		long k;
		long long rem = deadline - now_ms();
		int abandoned;

		pthread_mutex_lock(&ws_lock);
		abandoned = w->abandoned;
		pthread_mutex_unlock(&ws_lock);
		if (abandoned || rem <= 0 || resp_len >= WS_MAX_HEADER) {
			free(resp);
			return -1;
		}
		k = net_conn_read(nc, tmp, sizeof(tmp),
			rem > 500 ? 500 : (int)rem);
		if (k == -2)
			continue;
		if (k <= 0) {
			free(resp);
			return -1;
		}
		if (append_buf(&resp, &resp_len, &resp_cap, tmp, (size_t)k)) {
			free(resp);
			return -1;
		}
		hend = strstr(resp, "\r\n\r\n");
	}
	{
		size_t head_bytes = (size_t)(hend - resp) + 4u;
		if (resp_len > head_bytes) {
			size_t ex = resp_len - head_bytes;
			*extra_out = malloc(ex);
			if (!*extra_out) {
				free(resp);
				return -1;
			}
			memcpy(*extra_out, resp + head_bytes, ex);
			*extra_len = ex;
		}
		*hend = '\0';
	}
	p = strstr(resp, "\r\n");
	if (p)
		*p = '\0';
	if (strncasecmp(resp, "HTTP/1.", 7) != 0) {
		free(resp); free(*extra_out); *extra_out = NULL; *extra_len = 0;
		return -1;
	}
	line = strchr(resp, ' ');
	if (line) {
		while (*line == ' ') line++;
		status = atoi(line);
	}
	if (status != 101) {
		debug(1, "ws handshake HTTP %d: %s", status, w->url);
		free(resp); free(*extra_out); *extra_out = NULL; *extra_len = 0;
		return -1;
	}
	line = p ? p + 2 : NULL;
	while (line && *line) {
		char *eol = strstr(line, "\r\n");
		char *col;
		const char *val;
		if (eol) *eol = '\0';
		col = strchr(line, ':');
		if (col) {
			char *ve = col + strlen(col);
			*col = '\0';
			val = col + 1;
			while (*val == ' ' || *val == '\t') val++;
			while (ve > val && (ve[-1] == ' ' || ve[-1] == '\t')) *--ve = '\0';
			if (!strcasecmp(line, "Upgrade")) {
				if (token_in_csv(val, "websocket")) has_upgrade = 1;
			} else if (!strcasecmp(line, "Connection")) {
				if (token_in_csv(val, "upgrade")) has_conn = 1;
			} else if (!strcasecmp(line, "Sec-WebSocket-Accept")) {
				if (!strcmp(val, accept_exp)) has_accept = 1;
			} else if (!strcasecmp(line, "Sec-WebSocket-Protocol")) {
				if (!w->protocols || !*w->protocols ||
				    !token_exact_in_csv(w->protocols, val)) {
					free(resp); free(*extra_out);
					*extra_out = NULL; *extra_len = 0;
					return -1;
				}
				snprintf(proto_out, proto_sz, "%s", val);
			} else if (!strcasecmp(line, "Set-Cookie") &&
				   !(w->flags & SOIE_REQ_NO_COOKIES)) {
				soie_cookies_set(u->http_url, fp, val,
					(w->flags & SOIE_REQ_PRIVATE) ?
					SOIE_COOKIE_PRIVATE : 0);
			}
		}
		line = eol ? eol + 2 : NULL;
	}
	free(resp);
	if (!has_upgrade || !has_conn || !has_accept) {
		debug(1, "ws handshake invalid headers: %s", w->url);
		free(*extra_out); *extra_out = NULL; *extra_len = 0;
		return -1;
	}
	return 0;
}

static int rx_append(unsigned char **buf, size_t *len, size_t *cap,
	const unsigned char *src, size_t n)
{
	if (!n) return 0;
	if (*len + n > *cap) {
		size_t ncap = *cap ? *cap * 2 : 4096;
		unsigned char *nb;
		while (ncap < *len + n) ncap *= 2;
		nb = realloc(*buf, ncap);
		if (!nb) return -1;
		*buf = nb; *cap = ncap;
	}
	memcpy(*buf + *len, src, n);
	*len += n;
	return 0;
}

static void *ws_worker(void *arg)
{
	struct ws_conn *w = (struct ws_conn *)arg;
	struct ws_url u;
	struct net_conn *nc = NULL;
	char err[256], proto[256], close_reason[128];
	unsigned char *rx = NULL, *frag = NULL;
	size_t rx_len = 0, rx_cap = 0, rx_pos = 0;
	size_t frag_len = 0, frag_cap = 0;
	int frag_op = 0, close_code = 1006, was_clean = 0;
	int sent_close = 0, peer_closed = 0, errored = 0;
	long long close_deadline = 0;

	close_reason[0] = '\0';
	if (ws_parse_url(w->url, &u)) { errored = 1; goto done; }
	if (net_is_blocked(u.http_url,
	    (w->first_party && *w->first_party) ? w->first_party : u.http_url,
	    w->flags)) {
		debug(1, "ws blocked: %s", w->url);
		errored = 1; goto done;
	}
	nc = net_conn_open(u.host, u.port, u.tls, w->flags, err, sizeof(err));
	if (!nc) {
		debug(1, "ws connect failed (%s): %s", err, w->url);
		errored = 1; goto done;
	}
	{
		int fd = net_conn_fd(nc), one = 1, bsz = 262144;
		if (fd >= 0) {
			setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
			setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bsz, sizeof(bsz));
			setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bsz, sizeof(bsz));
		}
	}
	{
		unsigned char *extra = NULL;
		size_t extra_len = 0;
		if (ws_handshake(w, &u, nc, proto, sizeof(proto),
		    &extra, &extra_len)) {
			free(extra); errored = 1; goto done;
		}
		if (extra && extra_len &&
		    rx_append(&rx, &rx_len, &rx_cap, extra, extra_len)) {
			free(extra); errored = 1; goto done;
		}
		free(extra);
	}
	debug(1, "ws open: %s", w->url);
	ws_push_event(w, SOIE_WS_OPEN, 0, 0, proto, strlen(proto));

	for (;;) {
		struct ws_out *q = NULL;
		int abandoned = 0, io_err = 0;

		pthread_mutex_lock(&ws_lock);
		abandoned = w->abandoned;
		if (!abandoned && w->out_head) {
			q = w->out_head;
			w->out_head = w->out_tail = NULL;
			w->out_bytes = 0;
		}
		pthread_mutex_unlock(&ws_lock);
		if (abandoned) break;

		while (q) {
			struct ws_out *next = q->next;
			if (!io_err && !sent_close) {
				if (q->opcode == 8) {
					if (ws_send_close_frame(nc, q->close_code, q->data, q->len))
						io_err = 1;
					sent_close = 1;
					close_deadline = now_ms() + WS_CLOSE_WAIT_MS;
				} else if (ws_write_frame(nc, q->opcode, q->data, q->len)) {
					io_err = 1;
				}
			}
			free(q->data); free(q); q = next;
		}
		if (io_err) { errored = 1; close_code = 1006; was_clean = 0; break; }

		while (rx_len - rx_pos >= 2u) {
			const unsigned char *p = rx + rx_pos;
			size_t avail = rx_len - rx_pos, hdr_len = 2;
			unsigned b0 = p[0], b1 = p[1];
			int fin = (b0 >> 7) & 1, rsv = (b0 >> 4) & 7, op = b0 & 0x0F;
			int masked = (b1 >> 7) & 1;
			uint64_t plen = b1 & 0x7Fu;
			uint8_t mask[4] = { 0, 0, 0, 0 };
			unsigned char *pay;

			if (rsv != 0) {
				ws_send_close_frame(nc, 1002, NULL, 0);
				errored = 1; close_code = 1002; peer_closed = 1; break;
			}
			if (plen == 126u) {
				if (avail < 4u) break;
				plen = ((uint64_t)p[2] << 8) | p[3];
				hdr_len = 4;
			} else if (plen == 127u) {
				int i;
				if (avail < 10u) break;
				plen = 0;
				for (i = 0; i < 8; i++) plen = (plen << 8) | p[2 + i];
				if (plen & (1ULL << 63)) {
					ws_send_close_frame(nc, 1002, NULL, 0);
					errored = 1; close_code = 1002; peer_closed = 1; break;
				}
				hdr_len = 10;
			}
			if (masked) {
				if (avail < hdr_len + 4u) break;
				memcpy(mask, p + hdr_len, 4);
				hdr_len += 4;
			}
			if ((op >= 8 && (!fin || plen > 125u)) || plen > (uint64_t)WS_MAX_MSG) {
				int cc = plen > (uint64_t)WS_MAX_MSG ? 1009 : 1002;
				ws_send_close_frame(nc, cc, NULL, 0);
				errored = 1; close_code = cc; peer_closed = 1; break;
			}
			if (avail - hdr_len < (size_t)plen) break;
			pay = rx + rx_pos + hdr_len;
			if (masked) {
				size_t i;
				for (i = 0; i < (size_t)plen; i++) pay[i] ^= mask[i & 3u];
			}
			rx_pos += hdr_len + (size_t)plen;

			if (op == 9) {
				if (!sent_close && ws_write_frame(nc, 10, pay, (size_t)plen)) {
					io_err = 1; break;
				}
			} else if (op == 10) {
				/* Pong */
			} else if (op == 8) {
				if (plen == 0) {
					close_code = 1005; close_reason[0] = '\0';
				} else if (plen == 1) {
					close_code = 1002; close_reason[0] = '\0';
				} else {
					size_t rl = (size_t)plen - 2u;
					close_code = ((int)pay[0] << 8) | pay[1];
					if (rl >= sizeof(close_reason)) rl = sizeof(close_reason) - 1;
					memcpy(close_reason, pay + 2, rl);
					close_reason[rl] = '\0';
				}
				if (!sent_close) {
					ws_send_close_frame(nc, plen >= 2 ? close_code : 0, NULL, 0);
					sent_close = 1;
				}
				was_clean = (plen != 1);
				peer_closed = 1;
				break;
			} else if (op == 1 || op == 2) {
				if (frag_op) {
					ws_send_close_frame(nc, 1002, NULL, 0);
					errored = 1; close_code = 1002; peer_closed = 1; break;
				}
				if (fin) {
					ws_push_event(w, op == 1 ? SOIE_WS_TEXT : SOIE_WS_BINARY,
						0, 0, pay, (size_t)plen);
				} else {
					frag_op = op; frag_len = 0;
					if (rx_append(&frag, &frag_len, &frag_cap, pay, (size_t)plen)) {
						errored = 1; peer_closed = 1; break;
					}
				}
			} else if (op == 0) {
				if (!frag_op) {
					ws_send_close_frame(nc, 1002, NULL, 0);
					errored = 1; close_code = 1002; peer_closed = 1; break;
				}
				if (frag_len + (size_t)plen > WS_MAX_MSG) {
					ws_send_close_frame(nc, 1009, NULL, 0);
					errored = 1; close_code = 1009; peer_closed = 1; break;
				}
				if (rx_append(&frag, &frag_len, &frag_cap, pay, (size_t)plen)) {
					errored = 1; peer_closed = 1; break;
				}
				if (fin) {
					ws_push_event(w, frag_op == 1 ? SOIE_WS_TEXT : SOIE_WS_BINARY,
						0, 0, frag, frag_len);
					frag_op = 0; frag_len = 0;
				}
			} else {
				ws_send_close_frame(nc, 1002, NULL, 0);
				errored = 1; close_code = 1002; peer_closed = 1; break;
			}
		}

		if (rx_pos > 0) {
			if (rx_pos < rx_len)
				memmove(rx, rx + rx_pos, rx_len - rx_pos);
			rx_len -= rx_pos;
			rx_pos = 0;
		}
		if (peer_closed || io_err) break;
		if (sent_close && now_ms() >= close_deadline) {
			close_code = 1006; was_clean = 0; break;
		}

		if (!net_conn_pending(nc)) {
			struct pollfd pfds[2];
			int pr;
			pfds[0].fd = net_conn_fd(nc); pfds[0].events = POLLIN; pfds[0].revents = 0;
			pfds[1].fd = w->wake[0];      pfds[1].events = POLLIN; pfds[1].revents = 0;
			pr = poll(pfds, 2, sent_close ? 200 : 5000);
			if (pr < 0) {
				if (errno == EINTR) continue;
				errored = 1; break;
			}
			if (pfds[1].revents & POLLIN) {
				char drain[64];
				while (read(w->wake[0], drain, sizeof(drain)) > 0) ;
			}
			if (pr == 0 || !(pfds[0].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;
		}
		{
			unsigned char tmp[65536];
			long k = net_conn_read(nc, tmp, sizeof(tmp), 100);
			int eof = 0, burst = 0;
			if (k == -2) continue;
			if (k == 0) { close_code = 1006; was_clean = 0; break; }
			if (k < 0)  { errored = 1; close_code = 1006; was_clean = 0; break; }
			if (rx_append(&rx, &rx_len, &rx_cap, tmp, (size_t)k)) {
				errored = 1; break;
			}
			while (++burst < 8 && rx_len < (512u << 10)) {
				int more = net_conn_pending(nc);
				if (!more) {
					struct pollfd p0;
					p0.fd = net_conn_fd(nc); p0.events = POLLIN; p0.revents = 0;
					more = (poll(&p0, 1, 0) > 0 && (p0.revents & POLLIN));
				}
				if (!more) break;
				k = net_conn_read(nc, tmp, sizeof(tmp), 1);
				if (k == -2) break;
				if (k == 0) { eof = 1; break; }
				if (k < 0) { errored = 1; close_code = 1006; was_clean = 0; break; }
				if (rx_append(&rx, &rx_len, &rx_cap, tmp, (size_t)k)) {
					errored = 1; break;
				}
			}
			if (errored) break;
			if (eof && rx_len == 0) { close_code = 1006; was_clean = 0; break; }
		}
	}

done:
	if (nc) net_conn_close(nc);
	ws_url_free(&u);
	free(rx);
	free(frag);
	if (errored)
		ws_push_event(w, SOIE_WS_ERROR, 0, 0, "", 0);
	ws_push_event(w, SOIE_WS_CLOSE, close_code, was_clean,
		close_reason, strlen(close_reason));

	pthread_mutex_lock(&ws_lock);
	if (w->active) {
		struct ws_conn **pp;
		for (pp = &ws_list; *pp; pp = &(*pp)->next) {
			if (*pp == w) {
				*pp = w->next;
				w->active = 0;
				ws_unref_locked(w);
				break;
			}
		}
	}
	ws_unref_locked(w);
	pthread_mutex_unlock(&ws_lock);
	return NULL;
}

unsigned int ws_open(unsigned int owner_win, const char *url,
	const char *origin, const char *first_party,
	const char *protocols, int flags)
{
	struct ws_conn *w, *it;
	pthread_t tid;
	int count = 0;
	unsigned int id;

	if (!owner_win || !url || !*url || strchr(url, '#'))
		return 0;
	if (strncasecmp(url, "ws://", 5) && strncasecmp(url, "wss://", 6))
		return 0;
	w = calloc(1, sizeof(*w));
	if (!w) return 0;
	w->wake[0] = w->wake[1] = -1;
	if (pipe(w->wake) != 0) { free(w); return 0; }
	fcntl(w->wake[0], F_SETFL, O_NONBLOCK);
	fcntl(w->wake[1], F_SETFL, O_NONBLOCK);
	w->owner_win = owner_win;
	w->flags = flags;
	w->url = strdup(url);
	w->origin = origin ? strdup(origin) : NULL;
	w->first_party = first_party ? strdup(first_party) : NULL;
	w->protocols = (protocols && *protocols) ? strdup(protocols) : NULL;
	if (!w->url || (origin && !w->origin) ||
	    (first_party && !w->first_party) ||
	    (protocols && *protocols && !w->protocols)) {
		ws_conn_destroy(w);
		return 0;
	}
	pthread_mutex_lock(&ws_lock);
	for (it = ws_list; it; it = it->next)
		if (it->owner_win == owner_win) count++;
	if (count >= WS_MAX_SOCKETS) {
		pthread_mutex_unlock(&ws_lock);
		ws_conn_destroy(w);
		return 0;
	}
	id = ++ws_next_id;
	if (!id) id = ++ws_next_id;
	w->id = id;
	w->refs = 2;
	w->active = 1;
	w->next = ws_list;
	ws_list = w;
	pthread_mutex_unlock(&ws_lock);

	if (pthread_create(&tid, NULL, ws_worker, w) != 0) {
		pthread_mutex_lock(&ws_lock);
		if (w->active) {
			struct ws_conn **pp;
			for (pp = &ws_list; *pp; pp = &(*pp)->next) {
				if (*pp == w) {
					*pp = w->next; w->active = 0;
					ws_unref_locked(w); break;
				}
			}
		}
		ws_unref_locked(w);
		pthread_mutex_unlock(&ws_lock);
		return 0;
	}
	pthread_detach(tid);
	return id;
}

int ws_send(unsigned int ws_id, const void *data, size_t len, int binary)
{
	struct ws_conn *w;
	struct ws_out *o;

	if (!ws_id) return 0;
	pthread_mutex_lock(&ws_lock);
	for (w = ws_list; w && w->id != ws_id; w = w->next) ;
	if (!w || w->abandoned || w->closing || w->out_bytes + len > WS_MAX_OUT_QUEUE) {
		pthread_mutex_unlock(&ws_lock);
		return 0;
	}
	o = calloc(1, sizeof(*o));
	if (!o) { pthread_mutex_unlock(&ws_lock); return 0; }
	o->opcode = binary ? 2 : 1;
	o->len = len;
	if (len) {
		o->data = malloc(len);
		if (!o->data) { free(o); pthread_mutex_unlock(&ws_lock); return 0; }
		if (data) memcpy(o->data, data, len);
	}
	if (w->out_tail) w->out_tail->next = o; else w->out_head = o;
	w->out_tail = o;
	w->out_bytes += len;
	ws_wake_thread(w);
	pthread_mutex_unlock(&ws_lock);
	return 1;
}

void ws_close(unsigned int ws_id, int code, const char *reason)
{
	struct ws_conn *w;
	struct ws_out *o;
	size_t rlen = reason ? strlen(reason) : 0;

	if (!ws_id) return;
	if (rlen > 123u) rlen = 123u;
	pthread_mutex_lock(&ws_lock);
	for (w = ws_list; w && w->id != ws_id; w = w->next) ;
	if (!w || w->abandoned || w->closing) {
		pthread_mutex_unlock(&ws_lock);
		return;
	}
	w->closing = 1;
	o = calloc(1, sizeof(*o));
	if (o) {
		o->opcode = 8; o->close_code = code; o->len = rlen;
		if (rlen) {
			o->data = malloc(rlen);
			if (o->data) memcpy(o->data, reason, rlen);
			else o->len = 0;
		}
		if (w->out_tail) w->out_tail->next = o; else w->out_head = o;
		w->out_tail = o;
	}
	ws_wake_thread(w);
	pthread_mutex_unlock(&ws_lock);
}

void ws_close_owner(unsigned int owner_win)
{
	struct ws_conn **pp;
	struct ws_event **ep, *prev = NULL, *drop = NULL;

	if (!owner_win) return;
	pthread_mutex_lock(&ws_lock);
	for (pp = &ws_list; *pp; ) {
		struct ws_conn *w = *pp;
		if (w->owner_win == owner_win) {
			w->abandoned = 1;
			ws_wake_thread(w);
			*pp = w->next; w->active = 0;
			ws_unref_locked(w);
		} else {
			pp = &w->next;
		}
	}
	for (ep = &ev_head; *ep; ) {
		struct ws_event *ev = *ep;
		if (ev->owner_win == owner_win) {
			*ep = ev->next; ev->next = drop; drop = ev;
		} else {
			prev = ev; ep = &ev->next;
		}
	}
	ev_tail = prev;
	pthread_mutex_unlock(&ws_lock);
	while (drop) {
		struct ws_event *next = drop->next;
		ws_event_free(drop);
		drop = next;
	}
}

struct ws_event *ws_take_events(unsigned int owner_win)
{
	struct ws_event *out = NULL, *out_tail = NULL;
	struct ws_event **ep, *prev = NULL;

	if (!owner_win) return NULL;
	pthread_mutex_lock(&ws_lock);
	for (ep = &ev_head; *ep; ) {
		struct ws_event *ev = *ep;
		if (ev->owner_win == owner_win) {
			*ep = ev->next; ev->next = NULL;
			if (out_tail) out_tail->next = ev; else out = ev;
			out_tail = ev;
		} else {
			prev = ev; ep = &ev->next;
		}
	}
	ev_tail = prev;
	pthread_mutex_unlock(&ws_lock);
	return out;
}

int ws_has_events(unsigned int owner_win)
{
	struct ws_event *ev;
	int found = 0;

	if (!owner_win) return 0;
	pthread_mutex_lock(&ws_lock);
	for (ev = ev_head; ev; ev = ev->next) {
		if (ev->owner_win == owner_win) { found = 1; break; }
	}
	pthread_mutex_unlock(&ws_lock);
	return found;
}

void ws_event_free(struct ws_event *ev)
{
	if (!ev) return;
	free(ev->data);
	free(ev);
}
