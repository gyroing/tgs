/*
 * Pure-C99 HTTP/2 (RFC 9113) + HPACK (RFC 7541) multiplexed client
 * over GnuTLS ALPN ("h2"). Zero extra external dependencies.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <time.h>
#include <unistd.h>

#include "h2.h"
#include "net.h"
#include "debug.h"

/* HTTP/2 constants (RFC 9113) */
#define H2_PREFACE "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define H2_PREFACE_LEN 24

enum {
	H2_DATA          = 0x0,
	H2_HEADERS       = 0x1,
	H2_PRIORITY      = 0x2,
	H2_RST_STREAM    = 0x3,
	H2_SETTINGS      = 0x4,
	H2_PUSH_PROMISE  = 0x5,
	H2_PING          = 0x6,
	H2_GOAWAY        = 0x7,
	H2_WINDOW_UPDATE = 0x8,
	H2_CONTINUATION  = 0x9
};

#define H2_FLAG_ACK         0x01
#define H2_FLAG_END_STREAM  0x01
#define H2_FLAG_END_HEADERS 0x04
#define H2_FLAG_PADDED      0x08
#define H2_FLAG_PRIORITY    0x20

#define H2_SET_HEADER_TABLE_SIZE      0x1
#define H2_SET_ENABLE_PUSH            0x2
#define H2_SET_MAX_CONCURRENT_STREAMS 0x3
#define H2_SET_INITIAL_WINDOW_SIZE    0x4
#define H2_SET_MAX_FRAME_SIZE         0x5

#define H2_DEFAULT_WINDOW     65535
#define H2_LOCAL_WINDOW       (4 * 1024 * 1024)
#define H2_DEFAULT_MAX_FRAME  16384
#define H2_MAX_BODY           (256u << 20)
#define H2_IDLE_SEC           30
#define H2_REQ_TIMEOUT_MS     25000
#define H2_POOL_MAX           32
#define H2_DIAL_MAX           64

/* =========================================================================
 * RFC 7541 Appendix A: HPACK Static Table (1-indexed, 61 entries)
 * ========================================================================= */
static const struct {
	const char *name;
	const char *val;
} hpack_static[62] = {
	{ "", "" }, /* 0: unused */
	{ ":authority", "" },
	{ ":method", "GET" },
	{ ":method", "POST" },
	{ ":path", "/" },
	{ ":path", "/index.html" },
	{ ":scheme", "http" },
	{ ":scheme", "https" },
	{ ":status", "200" },
	{ ":status", "204" },
	{ ":status", "206" },
	{ ":status", "304" },
	{ ":status", "400" },
	{ ":status", "404" },
	{ ":status", "500" },
	{ "accept-charset", "" },
	{ "accept-encoding", "gzip, deflate" },
	{ "accept-language", "" },
	{ "accept-ranges", "" },
	{ "accept", "" },
	{ "access-control-allow-origin", "" },
	{ "age", "" },
	{ "allow", "" },
	{ "authorization", "" },
	{ "cache-control", "" },
	{ "content-disposition", "" },
	{ "content-encoding", "" },
	{ "content-language", "" },
	{ "content-length", "" },
	{ "content-location", "" },
	{ "content-range", "" },
	{ "content-type", "" },
	{ "cookie", "" },
	{ "date", "" },
	{ "etag", "" },
	{ "expect", "" },
	{ "expires", "" },
	{ "from", "" },
	{ "host", "" },
	{ "if-match", "" },
	{ "if-modified-since", "" },
	{ "if-none-match", "" },
	{ "if-range", "" },
	{ "if-unmodified-since", "" },
	{ "last-modified", "" },
	{ "link", "" },
	{ "location", "" },
	{ "max-forwards", "" },
	{ "proxy-authenticate", "" },
	{ "proxy-authorization", "" },
	{ "range", "" },
	{ "referer", "" },
	{ "refresh", "" },
	{ "retry-after", "" },
	{ "server", "" },
	{ "set-cookie", "" },
	{ "strict-transport-security", "" },
	{ "transfer-encoding", "" },
	{ "user-agent", "" },
	{ "vary", "" },
	{ "via", "" },
	{ "www-authenticate", "" }
};

/* =========================================================================
 * RFC 7541 Appendix B: Canonical Huffman Code Table (symbols 0..255 + EOS)
 * ========================================================================= */
static const struct {
	uint32_t code;
	uint8_t bits;
} hpack_huff[257] = {
	{ 0x1ff8, 13 }, { 0x7fffd8, 23 }, { 0xfffffe2, 28 }, { 0xfffffe3, 28 },
	{ 0xfffffe4, 28 }, { 0xfffffe5, 28 }, { 0xfffffe6, 28 }, { 0xfffffe7, 28 },
	{ 0xfffffe8, 28 }, { 0xffffea, 24 }, { 0x3ffffffc, 30 }, { 0xfffffe9, 28 },
	{ 0xfffffea, 28 }, { 0x3ffffffd, 30 }, { 0xfffffeb, 28 }, { 0xfffffec, 28 },
	{ 0xfffffed, 28 }, { 0xfffffee, 28 }, { 0xfffffef, 28 }, { 0xffffff0, 28 },
	{ 0xffffff1, 28 }, { 0xffffff2, 28 }, { 0x3ffffffe, 30 }, { 0xffffff3, 28 },
	{ 0xffffff4, 28 }, { 0xffffff5, 28 }, { 0xffffff6, 28 }, { 0xffffff7, 28 },
	{ 0xffffff8, 28 }, { 0xffffff9, 28 }, { 0xffffffa, 28 }, { 0xffffffb, 28 },
	{ 0x14, 6 }, { 0x3f8, 10 }, { 0x3f9, 10 }, { 0xffa, 12 },
	{ 0x1ff9, 13 }, { 0x15, 6 }, { 0xf8, 8 }, { 0x7fa, 11 },
	{ 0x3fa, 10 }, { 0x3fb, 10 }, { 0xf9, 8 }, { 0x7fb, 11 },
	{ 0xfa, 8 }, { 0x16, 6 }, { 0x17, 6 }, { 0x18, 6 },
	{ 0x0, 5 }, { 0x1, 5 }, { 0x2, 5 }, { 0x19, 6 },
	{ 0x1a, 6 }, { 0x1b, 6 }, { 0x1c, 6 }, { 0x1d, 6 },
	{ 0x1e, 6 }, { 0x1f, 6 }, { 0x5c, 7 }, { 0xfb, 8 },
	{ 0x7ffc, 15 }, { 0x20, 6 }, { 0xffb, 12 }, { 0x3fc, 10 },
	{ 0x1ffa, 13 }, { 0x21, 6 }, { 0x5d, 7 }, { 0x5e, 7 },
	{ 0x5f, 7 }, { 0x60, 7 }, { 0x61, 7 }, { 0x62, 7 },
	{ 0x63, 7 }, { 0x64, 7 }, { 0x65, 7 }, { 0x66, 7 },
	{ 0x67, 7 }, { 0x68, 7 }, { 0x69, 7 }, { 0x6a, 7 },
	{ 0x6b, 7 }, { 0x6c, 7 }, { 0x6d, 7 }, { 0x6e, 7 },
	{ 0x6f, 7 }, { 0x70, 7 }, { 0x71, 7 }, { 0x72, 7 },
	{ 0xfc, 8 }, { 0x73, 7 }, { 0xfd, 8 }, { 0x1ffb, 13 },
	{ 0x7fff0, 19 }, { 0x1ffc, 13 }, { 0x3ffc, 14 }, { 0x22, 6 },
	{ 0x7ffd, 15 }, { 0x3, 5 }, { 0x23, 6 }, { 0x4, 5 },
	{ 0x24, 6 }, { 0x5, 5 }, { 0x25, 6 }, { 0x26, 6 },
	{ 0x27, 6 }, { 0x6, 5 }, { 0x74, 7 }, { 0x75, 7 },
	{ 0x28, 6 }, { 0x29, 6 }, { 0x2a, 6 }, { 0x7, 5 },
	{ 0x2b, 6 }, { 0x76, 7 }, { 0x2c, 6 }, { 0x8, 5 },
	{ 0x9, 5 }, { 0x2d, 6 }, { 0x77, 7 }, { 0x78, 7 },
	{ 0x79, 7 }, { 0x7a, 7 }, { 0x7b, 7 }, { 0x7ffe, 15 },
	{ 0x7fc, 11 }, { 0x3ffd, 14 }, { 0x1ffd, 13 }, { 0xffffffc, 28 },
	{ 0xfffe6, 20 }, { 0x3fffd2, 22 }, { 0xfffe7, 20 }, { 0xfffe8, 20 },
	{ 0x3fffd3, 22 }, { 0x3fffd4, 22 }, { 0x3fffd5, 22 }, { 0x7fffd9, 23 },
	{ 0x3fffd6, 22 }, { 0x7fffda, 23 }, { 0x7fffdb, 23 }, { 0x7fffdc, 23 },
	{ 0x7fffdd, 23 }, { 0x7fffde, 23 }, { 0xffffeb, 24 }, { 0x7fffdf, 23 },
	{ 0xffffec, 24 }, { 0xffffed, 24 }, { 0x3fffd7, 22 }, { 0x7fffe0, 23 },
	{ 0xffffee, 24 }, { 0x7fffe1, 23 }, { 0x7fffe2, 23 }, { 0x7fffe3, 23 },
	{ 0x7fffe4, 23 }, { 0x1fffdc, 21 }, { 0x3fffd8, 22 }, { 0x7fffe5, 23 },
	{ 0x3fffd9, 22 }, { 0x7fffe6, 23 }, { 0x7fffe7, 23 }, { 0xffffef, 24 },
	{ 0x3fffda, 22 }, { 0x1fffdd, 21 }, { 0xfffe9, 20 }, { 0x3fffdb, 22 },
	{ 0x3fffdc, 22 }, { 0x7fffe8, 23 }, { 0x7fffe9, 23 }, { 0x1fffde, 21 },
	{ 0x7fffea, 23 }, { 0x3fffdd, 22 }, { 0x3fffde, 22 }, { 0xfffff0, 24 },
	{ 0x1fffdf, 21 }, { 0x3fffdf, 22 }, { 0x7fffeb, 23 }, { 0x7fffec, 23 },
	{ 0x1fffe0, 21 }, { 0x1fffe1, 21 }, { 0x3fffe0, 22 }, { 0x1fffe2, 21 },
	{ 0x7fffed, 23 }, { 0x3fffe1, 22 }, { 0x7fffee, 23 }, { 0x7fffef, 23 },
	{ 0xfffea, 20 }, { 0x3fffe2, 22 }, { 0x3fffe3, 22 }, { 0x3fffe4, 22 },
	{ 0x7ffff0, 23 }, { 0x3fffe5, 22 }, { 0x3fffe6, 22 }, { 0x7ffff1, 23 },
	{ 0x3ffffe0, 26 }, { 0x3ffffe1, 26 }, { 0xfffeb, 20 }, { 0x7fff1, 19 },
	{ 0x3fffe7, 22 }, { 0x7ffff2, 23 }, { 0x3fffe8, 22 }, { 0x1ffffec, 25 },
	{ 0x3ffffe2, 26 }, { 0x3ffffe3, 26 }, { 0x3ffffe4, 26 }, { 0x7ffffde, 27 },
	{ 0x7ffffdf, 27 }, { 0x3ffffe5, 26 }, { 0xfffff1, 24 }, { 0x1ffffed, 25 },
	{ 0x7fff2, 19 }, { 0x1fffe3, 21 }, { 0x3ffffe6, 26 }, { 0x7ffffe0, 27 },
	{ 0x7ffffe1, 27 }, { 0x3ffffe7, 26 }, { 0x7ffffe2, 27 }, { 0xfffff2, 24 },
	{ 0x1fffe4, 21 }, { 0x1fffe5, 21 }, { 0x3ffffe8, 26 }, { 0x3ffffe9, 26 },
	{ 0xffffffd, 28 }, { 0x7ffffe3, 27 }, { 0x7ffffe4, 27 }, { 0x7ffffe5, 27 },
	{ 0xfffec, 20 }, { 0xfffff3, 24 }, { 0xfffed, 20 }, { 0x1fffe6, 21 },
	{ 0x3fffe9, 22 }, { 0x1fffe7, 21 }, { 0x1fffe8, 21 }, { 0x7ffff3, 23 },
	{ 0x3fffea, 22 }, { 0x3fffeb, 22 }, { 0x1ffffee, 25 }, { 0x1ffffef, 25 },
	{ 0xfffff4, 24 }, { 0xfffff5, 24 }, { 0x3ffffea, 26 }, { 0x7ffff4, 23 },
	{ 0x3ffffeb, 26 }, { 0x7ffffe6, 27 }, { 0x3ffffec, 26 }, { 0x3ffffed, 26 },
	{ 0x7ffffe7, 27 }, { 0x7ffffe8, 27 }, { 0x7ffffe9, 27 }, { 0x7ffffea, 27 },
	{ 0x7ffffeb, 27 }, { 0xffffffe, 28 }, { 0x7ffffec, 27 }, { 0x7ffffed, 27 },
	{ 0x7ffffee, 27 }, { 0x7ffffef, 27 }, { 0x7fffff0, 27 }, { 0x3ffffee, 26 },
	{ 0x3fffffff, 30 } /* 256: EOS */
};

struct huff_node {
	int16_t child[2];
	int16_t sym; /* -1 internal, 0..255 byte, 256 EOS */
};

static struct huff_node huff_trie[520];
static int huff_nodes;
static pthread_once_t huff_once = PTHREAD_ONCE_INIT;

static void huff_build(void)
{
	int sym;

	huff_nodes = 1;
	huff_trie[0].child[0] = huff_trie[0].child[1] = -1;
	huff_trie[0].sym = -1;
	for (sym = 0; sym < 257; sym++) {
		uint32_t code = hpack_huff[sym].code;
		int bits = hpack_huff[sym].bits;
		int cur = 0, b;

		for (b = bits - 1; b >= 0; b--) {
			int bit = (int)((code >> b) & 1u);
			if (huff_trie[cur].child[bit] < 0) {
				int nx = huff_nodes++;
				huff_trie[nx].child[0] = huff_trie[nx].child[1] = -1;
				huff_trie[nx].sym = -1;
				huff_trie[cur].child[bit] = (int16_t)nx;
			}
			cur = huff_trie[cur].child[bit];
		}
		huff_trie[cur].sym = (int16_t)sym;
	}
}

int h2_huffman_decode(const uint8_t *in, size_t in_len, char **out, size_t *out_len)
{
	size_t cap = in_len * 2 + 16, len = 0, i;
	char *buf;
	int cur = 0, rem_bits = 0, pad_ok = 1;

	pthread_once(&huff_once, huff_build);
	buf = malloc(cap);
	if (!buf)
		return -1;
	for (i = 0; i < in_len; i++) {
		uint8_t byte = in[i];
		int b;

		for (b = 7; b >= 0; b--) {
			int bit = (byte >> b) & 1;
			int nx = huff_trie[cur].child[bit];

			if (nx < 0) {
				free(buf);
				return -1;
			}
			cur = nx;
			rem_bits++;
			if (bit == 0)
				pad_ok = 0;
			if (huff_trie[cur].sym >= 0) {
				if (huff_trie[cur].sym == 256) {
					/* EOS symbol inside stream is invalid per RFC 7541 5.2 */
					free(buf);
					return -1;
				}
				if (len + 2 >= cap) {
					char *nb;
					cap *= 2;
					nb = realloc(buf, cap);
					if (!nb) {
						free(buf);
						return -1;
					}
					buf = nb;
				}
				buf[len++] = (char)huff_trie[cur].sym;
				cur = 0;
				rem_bits = 0;
				pad_ok = 1;
			}
		}
	}
	/* Trailing padding must be <= 7 bits and all 1s (prefix of EOS) */
	if (rem_bits > 7 || !pad_ok) {
		free(buf);
		return -1;
	}
	buf[len] = '\0';
	*out = buf;
	*out_len = len;
	return 0;
}

/* =========================================================================
 * HPACK Dynamic Table & Decoder / Encoder (RFC 7541)
 * ========================================================================= */
struct hpack_ent {
	char *name;
	char *val;
	size_t nlen;
	size_t vlen;
};

struct hpack_ctx {
	struct hpack_ent *ents;
	size_t count;
	size_t cap;
	size_t size;
	size_t max_size;
	size_t proto_max;
};

static void hpack_init(struct hpack_ctx *ctx, size_t max_size)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->max_size = max_size;
	ctx->proto_max = max_size;
}

static void hpack_free(struct hpack_ctx *ctx)
{
	size_t i;

	for (i = 0; i < ctx->count; i++) {
		free(ctx->ents[i].name);
		free(ctx->ents[i].val);
	}
	free(ctx->ents);
	memset(ctx, 0, sizeof(*ctx));
}

static void hpack_evict(struct hpack_ctx *ctx, size_t target)
{
	while (ctx->count > 0 && ctx->size > target) {
		struct hpack_ent *e = &ctx->ents[ctx->count - 1];
		size_t esz = e->nlen + e->vlen + 32;

		free(e->name);
		free(e->val);
		ctx->count--;
		ctx->size = ctx->size > esz ? ctx->size - esz : 0;
	}
}

static int hpack_insert(struct hpack_ctx *ctx, const char *name, size_t nlen,
	const char *val, size_t vlen)
{
	size_t esz = nlen + vlen + 32;
	char *nc, *vc;

	if (esz > ctx->max_size) {
		hpack_evict(ctx, 0);
		return 0;
	}
	hpack_evict(ctx, ctx->max_size - esz);
	if (ctx->count == ctx->cap) {
		size_t ncap = ctx->cap ? ctx->cap * 2 : 32;
		struct hpack_ent *ne = realloc(ctx->ents, ncap * sizeof(*ne));

		if (!ne)
			return -1;
		ctx->ents = ne;
		ctx->cap = ncap;
	}
	nc = malloc(nlen + 1);
	vc = malloc(vlen + 1);
	if (!nc || !vc) {
		free(nc);
		free(vc);
		return -1;
	}
	memcpy(nc, name, nlen);
	nc[nlen] = '\0';
	memcpy(vc, val, vlen);
	vc[vlen] = '\0';
	if (ctx->count > 0)
		memmove(&ctx->ents[1], &ctx->ents[0], ctx->count * sizeof(*ctx->ents));
	ctx->ents[0].name = nc;
	ctx->ents[0].val = vc;
	ctx->ents[0].nlen = nlen;
	ctx->ents[0].vlen = vlen;
	ctx->count++;
	ctx->size += esz;
	return 0;
}

static int hpack_lookup(const struct hpack_ctx *ctx, size_t idx,
	const char **name, size_t *nlen, const char **val, size_t *vlen)
{
	if (idx == 0)
		return -1;
	if (idx <= 61) {
		*name = hpack_static[idx].name;
		*nlen = strlen(*name);
		if (val) {
			*val = hpack_static[idx].val;
			*vlen = strlen(*val);
		}
		return 0;
	}
	idx -= 62;
	if (idx >= ctx->count)
		return -1;
	*name = ctx->ents[idx].name;
	*nlen = ctx->ents[idx].nlen;
	if (val) {
		*val = ctx->ents[idx].val;
		*vlen = ctx->ents[idx].vlen;
	}
	return 0;
}

static int hpack_dec_int(const uint8_t *buf, size_t len, size_t *pos,
	int prefix_bits, size_t *out)
{
	uint8_t mask = (uint8_t)((1u << prefix_bits) - 1u);
	size_t val;
	unsigned shift = 0;

	if (*pos >= len)
		return -1;
	val = buf[(*pos)++] & mask;
	if (val < mask) {
		*out = val;
		return 0;
	}
	for (;;) {
		uint8_t b;
		if (*pos >= len || shift >= 28)
			return -1;
		b = buf[(*pos)++];
		val += (size_t)(b & 0x7fu) << shift;
		if (!(b & 0x80u))
			break;
		shift += 7;
	}
	*out = val;
	return 0;
}

static int hpack_dec_str(const uint8_t *buf, size_t len, size_t *pos,
	char **out, size_t *out_len)
{
	int huff;
	size_t slen = 0;

	if (*pos >= len)
		return -1;
	huff = (buf[*pos] & 0x80u) != 0;
	if (hpack_dec_int(buf, len, pos, 7, &slen) < 0 || slen > len - *pos)
		return -1;
	if (huff) {
		int rc = h2_huffman_decode(buf + *pos, slen, out, out_len);
		*pos += slen;
		return rc;
	}
	*out = malloc(slen + 1);
	if (!*out)
		return -1;
	if (slen)
		memcpy(*out, buf + *pos, slen);
	(*out)[slen] = '\0';
	*out_len = slen;
	*pos += slen;
	return 0;
}

typedef int (*hpack_cb_t)(void *ud, const char *name, size_t nlen,
	const char *val, size_t vlen);

static int hpack_decode(struct hpack_ctx *ctx, const uint8_t *buf, size_t len,
	hpack_cb_t cb, void *ud)
{
	size_t pos = 0;

	while (pos < len) {
		uint8_t b = buf[pos];

		if (b & 0x80u) {
			/* Indexed Header Field (6.1) */
			size_t idx = 0;
			const char *n, *v;
			size_t nl, vl;

			if (hpack_dec_int(buf, len, &pos, 7, &idx) < 0 ||
			    hpack_lookup(ctx, idx, &n, &nl, &v, &vl) < 0)
				return -1;
			if (cb(ud, n, nl, v, vl) < 0)
				return -1;
		} else if ((b & 0xe0u) == 0x20u) {
			/* Dynamic Table Size Update (6.3) */
			size_t nsz = 0;

			if (hpack_dec_int(buf, len, &pos, 5, &nsz) < 0 ||
			    nsz > ctx->proto_max)
				return -1;
			ctx->max_size = nsz;
			hpack_evict(ctx, nsz);
		} else {
			/* Literal Header Field (6.2.1 / 6.2.2 / 6.2.3) */
			int incr = (b & 0xc0u) == 0x40u;
			int pbits = incr ? 6 : 4;
			size_t idx = 0, nl = 0, vl = 0;
			char *n_alloc = NULL, *v_alloc = NULL;
			const char *n_ptr = NULL;

			if (hpack_dec_int(buf, len, &pos, pbits, &idx) < 0)
				return -1;
			if (idx > 0) {
				if (hpack_lookup(ctx, idx, &n_ptr, &nl, NULL, NULL) < 0)
					return -1;
				/* copy name before potential dynamic table eviction on insert */
				n_alloc = malloc(nl + 1);
				if (!n_alloc)
					return -1;
				memcpy(n_alloc, n_ptr, nl);
				n_alloc[nl] = '\0';
				n_ptr = n_alloc;
			} else {
				if (hpack_dec_str(buf, len, &pos, &n_alloc, &nl) < 0)
					return -1;
				n_ptr = n_alloc;
			}
			if (hpack_dec_str(buf, len, &pos, &v_alloc, &vl) < 0) {
				free(n_alloc);
				return -1;
			}
			if (cb(ud, n_ptr, nl, v_alloc, vl) < 0) {
				free(n_alloc);
				free(v_alloc);
				return -1;
			}
			if (incr && hpack_insert(ctx, n_ptr, nl, v_alloc, vl) < 0) {
				free(n_alloc);
				free(v_alloc);
				return -1;
			}
			free(n_alloc);
			free(v_alloc);
		}
	}
	return 0;
}

/* HPACK Encoder helpers */
struct h2_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

static int h2b_grow(struct h2_buf *b, size_t more)
{
	if (b->len + more + 1 > b->cap) {
		size_t ncap = b->cap ? b->cap * 2 : 512;
		uint8_t *nd;

		while (ncap < b->len + more + 1)
			ncap *= 2;
		nd = realloc(b->data, ncap);
		if (!nd)
			return -1;
		b->data = nd;
		b->cap = ncap;
	}
	return 0;
}

static int h2b_put(struct h2_buf *b, const void *src, size_t n)
{
	if (h2b_grow(b, n) < 0)
		return -1;
	if (n)
		memcpy(b->data + b->len, src, n);
	b->len += n;
	b->data[b->len] = 0;
	return 0;
}

static int h2b_putc(struct h2_buf *b, uint8_t c)
{
	return h2b_put(b, &c, 1);
}

static int hpack_enc_int(struct h2_buf *b, uint8_t first_bits, int prefix_bits,
	size_t val)
{
	size_t mask = (1u << prefix_bits) - 1u;

	if (val < mask)
		return h2b_putc(b, (uint8_t)(first_bits | val));
	if (h2b_putc(b, (uint8_t)(first_bits | mask)) < 0)
		return -1;
	val -= mask;
	while (val >= 128) {
		if (h2b_putc(b, (uint8_t)((val & 0x7fu) | 0x80u)) < 0)
			return -1;
		val >>= 7;
	}
	return h2b_putc(b, (uint8_t)val);
}

static int hpack_enc_str(struct h2_buf *b, const char *s, size_t len)
{
	if (hpack_enc_int(b, 0x00, 7, len) < 0)
		return -1;
	return h2b_put(b, s, len);
}

static int hpack_enc_hdr(struct h2_buf *b, const char *name, size_t nlen,
	const char *val, size_t vlen)
{
	char low[256];
	size_t i;
	int name_idx = 0;

	if (nlen == 0 || nlen >= sizeof(low))
		return 0;
	for (i = 0; i < nlen; i++)
		low[i] = (char)tolower((unsigned char)name[i]);
	low[nlen] = '\0';

	/* Skip HTTP/1.1 connection-specific headers forbidden in HTTP/2 (RFC 9113 8.2.2) */
	if (!strcmp(low, "host") || !strcmp(low, "connection") ||
	    !strcmp(low, "keep-alive") || !strcmp(low, "proxy-connection") ||
	    !strcmp(low, "transfer-encoding") || !strcmp(low, "upgrade"))
		return 0;
	if (!strcmp(low, "te") && (vlen != 8 || strncasecmp(val, "trailers", 8) != 0))
		return 0;

	/* Look for exact or name-only match in RFC 7541 static table */
	for (i = 1; i <= 61; i++) {
		if (strcmp(hpack_static[i].name, low) == 0) {
			if (!name_idx)
				name_idx = (int)i;
			if (hpack_static[i].val[0] &&
			    strlen(hpack_static[i].val) == vlen &&
			    memcmp(hpack_static[i].val, val, vlen) == 0)
				return hpack_enc_int(b, 0x80, 7, i);
		}
	}
	/* Literal Header Field without Indexing (0000xxxx) */
	if (name_idx > 0) {
		if (hpack_enc_int(b, 0x00, 4, (size_t)name_idx) < 0)
			return -1;
		return hpack_enc_str(b, val, vlen);
	}
	if (h2b_putc(b, 0x00) < 0 ||
	    hpack_enc_str(b, low, nlen) < 0 ||
	    hpack_enc_str(b, val, vlen) < 0)
		return -1;
	return 0;
}

static int hpack_encode_request(const struct h2_req *req, struct h2_buf *out)
{
	const char *p, *e, *col, *v;
	size_t nlen, vlen;

	/* Pseudo-headers MUST come first (RFC 9113 8.3.1) */
	if (hpack_enc_hdr(out, ":method", 7, req->method, strlen(req->method)) < 0 ||
	    hpack_enc_hdr(out, ":scheme", 7, req->scheme, strlen(req->scheme)) < 0 ||
	    hpack_enc_hdr(out, ":authority", 10, req->authority, strlen(req->authority)) < 0 ||
	    hpack_enc_hdr(out, ":path", 5, req->path, strlen(req->path)) < 0)
		return -1;

	for (p = req->headers; p && *p; p = *e ? e + 1 : e) {
		e = strchr(p, '\n');
		if (!e)
			e = p + strlen(p);
		if (e == p || (e == p + 1 && *p == '\r'))
			continue;
		col = memchr(p, ':', (size_t)(e - p));
		if (!col)
			continue;
		nlen = (size_t)(col - p);
		v = col + 1;
		while (v < e && (*v == ' ' || *v == '\t'))
			v++;
		vlen = (size_t)(e - v);
		while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == ' ' || v[vlen - 1] == '\t'))
			vlen--;
		if (hpack_enc_hdr(out, p, nlen, v, vlen) < 0)
			return -1;
	}
	return 0;
}

/* =========================================================================
 * Multiplexed HTTP/2 Session Pool over GnuTLS
 * ========================================================================= */
#ifndef SOIE_NO_TLS

struct h2_session;

struct h2_stream {
	uint32_t id;
	struct h2_session *sess;
	struct h2_stream *next;
	pthread_cond_t cond;

	char method[16];
	int status;
	int headers_done;
	int done;
	int failed;
	int cut;
	int is_1xx;

	struct h2_buf hdr_lines; /* "name: value\r\n..." */
	struct h2_buf body;
	struct download *dl;
	int dl_streaming;
	long long dl_want;
	long long dl_streamed;
	int dl_has_len;

	int64_t send_win;
	uint32_t recv_win;
};

struct h2_session {
	char key[384];
	int fd;
	gnutls_session_t tls;
	int level;

	pthread_mutex_t lock;
	pthread_mutex_t write_lock;
	pthread_t reader;
	int reader_started;
	int alive;
	int goaway;
	int refcount;
	time_t last_active;

	uint32_t next_stream_id;
	uint32_t peer_max_frame;
	int64_t peer_init_win;
	int64_t conn_send_win;
	uint32_t conn_recv_win;
	uint32_t peer_max_streams;
	uint32_t active_streams;

	struct hpack_ctx dec_hpack;
	struct h2_stream *streams;

	/* Header block reassembly across HEADERS + CONTINUATION */
	uint32_t cont_stream_id;
	int cont_end_stream;
	struct h2_buf cont_buf;
};

static struct h2_session *h2_pool[H2_POOL_MAX];
static int h2_npool;
static pthread_mutex_t h2_pool_lock = PTHREAD_MUTEX_INITIALIZER;

static void put_u24(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 16) & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)(v & 0xffu);
}

static void put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xffu);
	p[1] = (uint8_t)((v >> 16) & 0xffu);
	p[2] = (uint8_t)((v >> 8) & 0xffu);
	p[3] = (uint8_t)(v & 0xffu);
}

static uint32_t get_u24(const uint8_t *p)
{
	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static uint32_t get_u32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int h2_tls_write_all(struct h2_session *s, const void *buf, size_t n)
{
	const uint8_t *p = (const uint8_t *)buf;

	while (n > 0) {
		ssize_t k = gnutls_record_send(s->tls, p, n);
		if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED) {
			struct pollfd pfd;
			pfd.fd = s->fd;
			pfd.events = POLLOUT;
			if (poll(&pfd, 1, 10000) <= 0)
				return -1;
			continue;
		}
		if (k <= 0)
			return -1;
		p += (size_t)k;
		n -= (size_t)k;
	}
	return 0;
}

static int h2_tls_read_exact(struct h2_session *s, uint8_t *buf, size_t n,
	int timeout_ms)
{
	size_t got = 0;

	while (got < n) {
		ssize_t k;

		if (!gnutls_record_check_pending(s->tls)) {
			struct pollfd pfd;
			int pr;

			pfd.fd = s->fd;
			pfd.events = POLLIN;
			pr = poll(&pfd, 1, timeout_ms);
			if (pr == 0)
				return -2; /* timeout */
			if (pr < 0) {
				if (errno == EINTR)
					continue;
				return -1;
			}
		}
		k = gnutls_record_recv(s->tls, buf + got, n - got);
		if (k == GNUTLS_E_AGAIN || k == GNUTLS_E_INTERRUPTED ||
		    (k < 0 && !gnutls_error_is_fatal((int)k)))
			continue;
		if (k <= 0)
			return -1;
		got += (size_t)k;
	}
	return 0;
}

static int h2_send_frame_locked(struct h2_session *s, uint8_t type, uint8_t flags,
	uint32_t stream_id, const void *payload, uint32_t plen)
{
	uint8_t hdr[9];

	put_u24(hdr, plen);
	hdr[3] = type;
	hdr[4] = flags;
	put_u32(hdr + 5, stream_id & 0x7fffffffu);
	if (plen == 0)
		return h2_tls_write_all(s, hdr, 9);
	if (plen <= 4096) {
		uint8_t buf[9 + 4096];
		memcpy(buf, hdr, 9);
		memcpy(buf + 9, payload, plen);
		return h2_tls_write_all(s, buf, 9u + plen);
	}
	if (h2_tls_write_all(s, hdr, 9) < 0)
		return -1;
	return h2_tls_write_all(s, payload, plen);
}

static int h2_send_frame(struct h2_session *s, uint8_t type, uint8_t flags,
	uint32_t stream_id, const void *payload, uint32_t plen)
{
	int rc;

	pthread_mutex_lock(&s->write_lock);
	rc = h2_send_frame_locked(s, type, flags, stream_id, payload, plen);
	pthread_mutex_unlock(&s->write_lock);
	return rc;
}

static void h2_send_window_update(struct h2_session *s, uint32_t stream_id,
	uint32_t inc)
{
	uint8_t pl[4];

	if (!inc)
		return;
	put_u32(pl, inc & 0x7fffffffu);
	h2_send_frame(s, H2_WINDOW_UPDATE, 0, stream_id, pl, 4);
}

static void h2_session_unref(struct h2_session *s)
{
	int last;

	pthread_mutex_lock(&s->lock);
	last = (--s->refcount == 0);
	pthread_mutex_unlock(&s->lock);
	if (!last)
		return;
	if (s->tls) {
		gnutls_bye(s->tls, GNUTLS_SHUT_WR);
		net_tls_session_deinit(s->tls);
	}
	if (s->fd >= 0)
		close(s->fd);
	hpack_free(&s->dec_hpack);
	free(s->cont_buf.data);
	pthread_mutex_destroy(&s->lock);
	pthread_mutex_destroy(&s->write_lock);
	free(s);
}

static void h2_pool_remove(struct h2_session *s)
{
	int i, removed = 0;

	pthread_mutex_lock(&h2_pool_lock);
	for (i = 0; i < h2_npool; i++) {
		if (h2_pool[i] == s) {
			h2_pool[i] = h2_pool[--h2_npool];
			removed = 1;
			break;
		}
	}
	pthread_mutex_unlock(&h2_pool_lock);
	if (removed)
		h2_session_unref(s);
}

static struct h2_stream *h2_find_stream_locked(struct h2_session *s, uint32_t id)
{
	struct h2_stream *st;

	for (st = s->streams; st; st = st->next)
		if (st->id == id)
			return st;
	return NULL;
}

static int h2_hdr_cb(void *ud, const char *name, size_t nlen,
	const char *val, size_t vlen)
{
	struct h2_stream *st = ud;

	if (nlen == 7 && memcmp(name, ":status", 7) == 0) {
		int code = 0;
		size_t i;

		for (i = 0; i < vlen && isdigit((unsigned char)val[i]); i++)
			code = code * 10 + (val[i] - '0');
		st->status = code;
		st->is_1xx = (code >= 100 && code < 200);
		return 0;
	}
	if (nlen > 0 && name[0] == ':')
		return 0; /* ignore other pseudo-headers */
	if (st->is_1xx)
		return 0;
	if (h2b_put(&st->hdr_lines, name, nlen) < 0 ||
	    h2b_put(&st->hdr_lines, ": ", 2) < 0 ||
	    h2b_put(&st->hdr_lines, val, vlen) < 0 ||
	    h2b_put(&st->hdr_lines, "\r\n", 2) < 0)
		return -1;
	return 0;
}

static int h2_hdr_has(const char *h, const char *name)
{
	size_t n = strlen(name);

	for (; h && *h; h = strchr(h, '\n') ? strchr(h, '\n') + 1 : NULL)
		if (!strncasecmp(h, name, n) && h[n] == ':')
			return 1;
	return 0;
}

static const char *h2_hdr_val(const char *h, const char *name)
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

static void h2_finish_headers_locked(struct h2_stream *st, int end_stream)
{
	int prev_1xx = st->is_1xx;

	st->is_1xx = 0;
	if (hpack_decode(&st->sess->dec_hpack, st->sess->cont_buf.data,
	    st->sess->cont_buf.len, h2_hdr_cb, st) < 0) {
		st->failed = 1;
		st->done = 1;
		pthread_cond_signal(&st->cond);
		return;
	}
	(void)prev_1xx;
	if (st->is_1xx) {
		/* Informational 1xx headers (100/103): reset and keep reading */
		st->status = 0;
		st->hdr_lines.len = 0;
		if (st->hdr_lines.data)
			st->hdr_lines.data[0] = '\0';
		return;
	}
	if (!st->headers_done) {
		st->headers_done = 1;
		/* Check for streaming download */
		if (st->dl && st->status / 100 == 2 && strcmp(st->method, "HEAD") != 0 &&
		    st->hdr_lines.data) {
			const char *hdrs = (const char *)st->hdr_lines.data;
			if (!h2_hdr_has(hdrs, "content-encoding") && !net_shown(hdrs) &&
			    (st->dl->fd = mkstemp(st->dl->path)) >= 0) {
				const char *cl = h2_hdr_val(hdrs, "content-length");
				fchmod(st->dl->fd, 0644);
				st->dl->headers = strdup(hdrs);
				st->dl->total = cl ? strtoll(cl, NULL, 10) : -1;
				st->dl_want = st->dl->total;
				st->dl_has_len = (cl != NULL && st->dl->total >= 0);
				st->dl->state = DL_STREAMING;
				st->dl_streaming = 1;
			}
		}
	}
	if (end_stream) {
		st->done = 1;
		pthread_cond_signal(&st->cond);
	}
}

static void h2_stream_data_locked(struct h2_stream *st, const uint8_t *data,
	size_t len, int end_stream)
{
	if (len > 0) {
		if (st->dl_streaming && st->dl) {
			if (st->dl->cancel) {
				st->failed = 1;
				st->done = 1;
				pthread_cond_signal(&st->cond);
				return;
			}
			size_t off = 0;
			while (off < len) {
				ssize_t w = write(st->dl->fd, data + off, len - off);
				if (w <= 0) {
					if (w < 0 && errno == EINTR)
						continue;
					st->failed = 1;
					st->done = 1;
					pthread_cond_signal(&st->cond);
					return;
				}
				off += (size_t)w;
			}
			st->dl_streamed += (long long)len;
			st->dl->got = st->dl_streamed;
		} else {
			if (st->body.len + len > H2_MAX_BODY ||
			    h2b_put(&st->body, data, len) < 0) {
				st->failed = 1;
				st->done = 1;
				pthread_cond_signal(&st->cond);
				return;
			}
		}
	}
	if (end_stream) {
		st->done = 1;
		pthread_cond_signal(&st->cond);
	}
}

static void h2_fail_all_locked(struct h2_session *s)
{
	struct h2_stream *st;

	s->alive = 0;
	for (st = s->streams; st; st = st->next) {
		if (!st->done) {
			st->failed = 1;
			st->done = 1;
			pthread_cond_signal(&st->cond);
		}
	}
}

static void *h2_reader_main(void *arg)
{
	struct h2_session *s = arg;
	uint8_t hdr[9];
	uint8_t *payload = NULL;
	size_t pcap = 0;

	for (;;) {
		uint32_t plen, sid;
		uint8_t type, flags;
		int rc, timeout_ms;

		pthread_mutex_lock(&s->lock);
		if (!s->alive) {
			pthread_mutex_unlock(&s->lock);
			break;
		}
		timeout_ms = s->active_streams > 0 ? 5000 : 1000;
		if (s->active_streams == 0 &&
		    (s->goaway || time(NULL) - s->last_active >= H2_IDLE_SEC)) {
			s->alive = 0;
			pthread_mutex_unlock(&s->lock);
			break;
		}
		pthread_mutex_unlock(&s->lock);

		rc = h2_tls_read_exact(s, hdr, 9, timeout_ms);
		if (rc == -2)
			continue;
		if (rc < 0)
			break;

		plen = get_u24(hdr);
		type = hdr[3];
		flags = hdr[4];
		sid = get_u32(hdr + 5) & 0x7fffffffu;

		if (plen > (1u << 20))
			break; /* unreasonable frame size */
		if (plen > pcap) {
			uint8_t *np = realloc(payload, plen ? plen : 1);
			if (!np)
				break;
			payload = np;
			pcap = plen;
		}
		if (plen > 0 && h2_tls_read_exact(s, payload, plen, 15000) < 0)
			break;

		pthread_mutex_lock(&s->lock);
		s->last_active = time(NULL);

		/* Enforce CONTINUATION sequencing if in the middle of a header block */
		if (s->cont_stream_id && (type != H2_CONTINUATION || sid != s->cont_stream_id)) {
			h2_fail_all_locked(s);
			pthread_mutex_unlock(&s->lock);
			break;
		}

		if (type == H2_SETTINGS) {
			if (!(flags & H2_FLAG_ACK)) {
				uint32_t i;
				for (i = 0; i + 6 <= plen; i += 6) {
					uint16_t id = (uint16_t)((payload[i] << 8) | payload[i + 1]);
					uint32_t val = get_u32(payload + i + 2);
					if (id == H2_SET_INITIAL_WINDOW_SIZE && val <= 0x7fffffffu) {
						int64_t delta = (int64_t)val - s->peer_init_win;
						struct h2_stream *st;
						s->peer_init_win = (int64_t)val;
						for (st = s->streams; st; st = st->next) {
							st->send_win += delta;
							pthread_cond_signal(&st->cond);
						}
					} else if (id == H2_SET_MAX_FRAME_SIZE && val >= 16384 && val <= 16777215) {
						s->peer_max_frame = val;
					} else if (id == H2_SET_MAX_CONCURRENT_STREAMS) {
						s->peer_max_streams = val > 0 ? val : 1;
					}
				}
				pthread_mutex_unlock(&s->lock);
				h2_send_frame(s, H2_SETTINGS, H2_FLAG_ACK, 0, NULL, 0);
				continue;
			}
		} else if (type == H2_PING) {
			if (!(flags & H2_FLAG_ACK) && plen == 8) {
				uint8_t echo[8];
				memcpy(echo, payload, 8);
				pthread_mutex_unlock(&s->lock);
				h2_send_frame(s, H2_PING, H2_FLAG_ACK, 0, echo, 8);
				continue;
			}
		} else if (type == H2_WINDOW_UPDATE) {
			if (plen == 4) {
				uint32_t inc = get_u32(payload) & 0x7fffffffu;
				if (sid == 0) {
					struct h2_stream *st;
					s->conn_send_win += (int64_t)inc;
					for (st = s->streams; st; st = st->next)
						pthread_cond_signal(&st->cond);
				} else {
					struct h2_stream *st = h2_find_stream_locked(s, sid);
					if (st) {
						st->send_win += (int64_t)inc;
						pthread_cond_signal(&st->cond);
					}
				}
			}
		} else if (type == H2_GOAWAY) {
			uint32_t last_sid = plen >= 4 ? (get_u32(payload) & 0x7fffffffu) : 0;
			struct h2_stream *st;

			s->goaway = 1;
			for (st = s->streams; st; st = st->next) {
				if (st->id > last_sid && !st->done) {
					st->failed = 1;
					st->done = 1;
					pthread_cond_signal(&st->cond);
				}
			}
		} else if (type == H2_RST_STREAM) {
			struct h2_stream *st = h2_find_stream_locked(s, sid);
			if (st && !st->done) {
				st->failed = 1;
				st->done = 1;
				pthread_cond_signal(&st->cond);
			}
		} else if (type == H2_HEADERS || type == H2_CONTINUATION) {
			const uint8_t *frag = payload;
			size_t flen = plen;
			int end_s = (type == H2_HEADERS) ? ((flags & H2_FLAG_END_STREAM) != 0) : s->cont_end_stream;
			int end_h = (flags & H2_FLAG_END_HEADERS) != 0;

			if (type == H2_HEADERS) {
				size_t pad = 0;
				if (flags & H2_FLAG_PADDED) {
					if (flen < 1) { pthread_mutex_unlock(&s->lock); break; }
					pad = frag[0];
					frag++; flen--;
				}
				if (flags & H2_FLAG_PRIORITY) {
					if (flen < 5) { pthread_mutex_unlock(&s->lock); break; }
					frag += 5; flen -= 5;
				}
				if (pad > flen) { pthread_mutex_unlock(&s->lock); break; }
				flen -= pad;
				s->cont_buf.len = 0;
				s->cont_stream_id = end_h ? 0 : sid;
				s->cont_end_stream = end_s;
			} else if (end_h) {
				s->cont_stream_id = 0;
			}

			if (flen > 0)
				h2b_put(&s->cont_buf, frag, flen);

			if (end_h) {
				struct h2_stream *st = h2_find_stream_locked(s, sid);
				if (st && !st->done) {
					h2_finish_headers_locked(st, end_s);
				} else {
					/* Still decode to keep HPACK dynamic table synchronized! */
					struct h2_stream dummy;
					memset(&dummy, 0, sizeof(dummy));
					dummy.sess = s;
					hpack_decode(&s->dec_hpack, s->cont_buf.data,
						s->cont_buf.len, h2_hdr_cb, &dummy);
					free(dummy.hdr_lines.data);
				}
				s->cont_buf.len = 0;
			}
		} else if (type == H2_DATA) {
			const uint8_t *dp = payload;
			size_t dlen = plen;
			uint32_t conn_inc = 0, st_inc = 0;
			struct h2_stream *st;

			if (flags & H2_FLAG_PADDED) {
				if (dlen < 1 || payload[0] >= dlen) {
					pthread_mutex_unlock(&s->lock);
					break;
				}
				dp++;
				dlen -= 1u + (size_t)payload[0];
			}
			/* Flow control accounts for entire DATA payload length */
			if (plen > 0) {
				if (s->conn_recv_win > plen)
					s->conn_recv_win -= plen;
				else
					s->conn_recv_win = 0;
				if (s->conn_recv_win < (H2_LOCAL_WINDOW / 2)) {
					conn_inc = H2_LOCAL_WINDOW - s->conn_recv_win;
					s->conn_recv_win = H2_LOCAL_WINDOW;
				}
			}
			st = h2_find_stream_locked(s, sid);
			if (st && !st->done) {
				h2_stream_data_locked(st, dp, dlen, (flags & H2_FLAG_END_STREAM) != 0);
				if (!st->done && plen > 0) {
					if (st->recv_win > plen)
						st->recv_win -= plen;
					else
						st->recv_win = 0;
					if (st->recv_win < (H2_LOCAL_WINDOW / 2)) {
						st_inc = H2_LOCAL_WINDOW - st->recv_win;
						st->recv_win = H2_LOCAL_WINDOW;
					}
				}
			}
			pthread_mutex_unlock(&s->lock);
			if (conn_inc)
				h2_send_window_update(s, 0, conn_inc);
			if (st_inc)
				h2_send_window_update(s, sid, st_inc);
			continue;
		}
		pthread_mutex_unlock(&s->lock);
	}

	free(payload);
	pthread_mutex_lock(&s->lock);
	h2_fail_all_locked(s);
	pthread_mutex_unlock(&s->lock);
	h2_pool_remove(s);
	h2_session_unref(s); /* drop reader thread's own ref */
	return NULL;
}

static struct h2_session *h2_pool_find(const char *key, int max_level);

struct h2_dial_slot {
	char key[384];
	pthread_t owner;
};

static pthread_mutex_t h2_dial_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t h2_dial_cond = PTHREAD_COND_INITIALIZER;
static struct h2_dial_slot h2_dialing[H2_DIAL_MAX];
static int h2_ndial;

static int h2_dial_find_locked(const char *key)
{
	int i;

	for (i = 0; i < h2_ndial; i++)
		if (!strcmp(h2_dialing[i].key, key))
			return i;
	return -1;
}

void h2_dial_leave(const char *key)
{
	int i;
	pthread_t me = pthread_self();

	if (!key || !*key)
		return;
	pthread_mutex_lock(&h2_dial_lock);
	for (i = 0; i < h2_ndial; i++) {
		if (pthread_equal(h2_dialing[i].owner, me) &&
		    !strcmp(h2_dialing[i].key, key)) {
			h2_dialing[i] = h2_dialing[--h2_ndial];
			pthread_cond_broadcast(&h2_dial_cond);
			break;
		}
	}
	pthread_mutex_unlock(&h2_dial_lock);
}

int h2_pool_has(const char *key)
{
	struct h2_session *s;

	if (!key || !*key)
		return 0;
	s = h2_pool_find(key, 2);
	if (!s)
		return 0;
	h2_session_unref(s);
	return 1;
}

int h2_dial_enter(const char *key, int max_level)
{
	struct h2_session *s;
	struct timespec deadline;

	if (!key || !*key)
		return 0;
	s = h2_pool_find(key, max_level);
	if (s) {
		h2_session_unref(s);
		return 1;
	}
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += 5;

	pthread_mutex_lock(&h2_dial_lock);
	for (;;) {
		int idx = h2_dial_find_locked(key);
		if (idx < 0) {
			/* Re-check pool in case leader just published a session */
			pthread_mutex_unlock(&h2_dial_lock);
			s = h2_pool_find(key, max_level);
			if (s) {
				h2_session_unref(s);
				return 1;
			}
			pthread_mutex_lock(&h2_dial_lock);
			if (h2_dial_find_locked(key) >= 0)
				continue;
			if (h2_ndial < H2_DIAL_MAX) {
				snprintf(h2_dialing[h2_ndial].key,
					sizeof(h2_dialing[h2_ndial].key), "%s", key);
				h2_dialing[h2_ndial].owner = pthread_self();
				h2_ndial++;
				pthread_mutex_unlock(&h2_dial_lock);
				return 2;
			}
			pthread_mutex_unlock(&h2_dial_lock);
			return 0;
		}
		if (pthread_cond_timedwait(&h2_dial_cond, &h2_dial_lock,
		    &deadline) == ETIMEDOUT) {
			pthread_mutex_unlock(&h2_dial_lock);
			s = h2_pool_find(key, max_level);
			if (s) {
				h2_session_unref(s);
				return 1;
			}
			return 0;
		}
		/* Leader finished: check if an H2 session is now in pool */
		if (h2_dial_find_locked(key) < 0) {
			pthread_mutex_unlock(&h2_dial_lock);
			s = h2_pool_find(key, max_level);
			if (s) {
				h2_session_unref(s);
				return 1;
			}
			return 0; /* peer wasn't H2 or dial failed: dial independently */
		}
	}
}

static struct h2_session *h2_session_create(const char *key, int fd,
	gnutls_session_t tls, int level)
{
	struct h2_session *s = calloc(1, sizeof(*s));
	uint8_t settings[24];
	uint8_t wu[4];
	pthread_attr_t attr;

	if (!s)
		return NULL;
	{
		int one = 1;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	}
	snprintf(s->key, sizeof(s->key), "%s", key);
	s->fd = fd;
	s->tls = tls;
	s->level = level;
	s->alive = 1;
	s->refcount = 2; /* 1 for caller, 1 for reader thread */
	s->last_active = time(NULL);
	s->next_stream_id = 1;
	s->peer_max_frame = H2_DEFAULT_MAX_FRAME;
	s->peer_init_win = H2_DEFAULT_WINDOW;
	s->conn_send_win = H2_DEFAULT_WINDOW;
	s->conn_recv_win = H2_LOCAL_WINDOW;
	s->peer_max_streams = 100;
	pthread_mutex_init(&s->lock, NULL);
	pthread_mutex_init(&s->write_lock, NULL);
	hpack_init(&s->dec_hpack, 4096);

	/* Coalesce HTTP/2 client preface + initial SETTINGS + conn WINDOW_UPDATE
	 * into a single TLS record write to save syscalls and round-trip overhead. */
	settings[0] = 0; settings[1] = H2_SET_ENABLE_PUSH;
	put_u32(settings + 2, 0);
	settings[6] = 0; settings[7] = H2_SET_INITIAL_WINDOW_SIZE;
	put_u32(settings + 8, H2_LOCAL_WINDOW);
	settings[12] = 0; settings[13] = H2_SET_MAX_FRAME_SIZE;
	put_u32(settings + 14, H2_DEFAULT_MAX_FRAME);
	settings[18] = 0; settings[19] = H2_SET_MAX_CONCURRENT_STREAMS;
	put_u32(settings + 20, 100);
	put_u32(wu, H2_LOCAL_WINDOW - H2_DEFAULT_WINDOW);

	{
		uint8_t init_pkt[H2_PREFACE_LEN + 9 + 24 + 9 + 4];
		size_t pos = 0;

		memcpy(init_pkt + pos, H2_PREFACE, H2_PREFACE_LEN);
		pos += H2_PREFACE_LEN;
		put_u24(init_pkt + pos, 24);
		init_pkt[pos + 3] = H2_SETTINGS;
		init_pkt[pos + 4] = 0;
		put_u32(init_pkt + pos + 5, 0);
		pos += 9;
		memcpy(init_pkt + pos, settings, 24);
		pos += 24;
		put_u24(init_pkt + pos, 4);
		init_pkt[pos + 3] = H2_WINDOW_UPDATE;
		init_pkt[pos + 4] = 0;
		put_u32(init_pkt + pos + 5, 0);
		pos += 9;
		memcpy(init_pkt + pos, wu, 4);
		pos += 4;

		pthread_mutex_lock(&s->write_lock);
		if (h2_tls_write_all(s, init_pkt, pos) < 0) {
			pthread_mutex_unlock(&s->write_lock);
			s->refcount = 1;
			h2_session_unref(s);
			return NULL;
		}
		pthread_mutex_unlock(&s->write_lock);
	}

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&s->reader, &attr, h2_reader_main, s) != 0) {
		pthread_attr_destroy(&attr);
		s->refcount = 1;
		h2_session_unref(s);
		return NULL;
	}
	pthread_attr_destroy(&attr);
	s->reader_started = 1;

	/* Register in pool (pool holds an additional ref) */
	pthread_mutex_lock(&s->lock);
	s->refcount++;
	pthread_mutex_unlock(&s->lock);

	pthread_mutex_lock(&h2_pool_lock);
	if (h2_npool == H2_POOL_MAX) {
		struct h2_session *old = h2_pool[0];
		int i, old_i = 0;
		for (i = 1; i < h2_npool; i++)
			if (h2_pool[i]->last_active < old->last_active) {
				old = h2_pool[i];
				old_i = i;
			}
		h2_pool[old_i] = h2_pool[--h2_npool];
		pthread_mutex_unlock(&h2_pool_lock);
		pthread_mutex_lock(&old->lock);
		old->goaway = 1;
		pthread_mutex_unlock(&old->lock);
		h2_session_unref(old);
		pthread_mutex_lock(&h2_pool_lock);
	}
	h2_pool[h2_npool++] = s;
	pthread_mutex_unlock(&h2_pool_lock);
	h2_dial_leave(key);

	debug(2, "h2: new multiplexed session for %s", key);
	return s;
}

static struct h2_session *h2_pool_find(const char *key, int max_level)
{
	int i;
	struct h2_session *found = NULL;

	pthread_mutex_lock(&h2_pool_lock);
	for (i = h2_npool - 1; i >= 0; i--) {
		struct h2_session *s = h2_pool[i];
		int ok;

		pthread_mutex_lock(&s->lock);
		ok = s->alive && !s->goaway && s->level <= max_level &&
			s->active_streams < s->peer_max_streams &&
			s->next_stream_id < 0x7ffffff0u;
		if (ok && !strcmp(s->key, key)) {
			s->refcount++;
			s->last_active = time(NULL);
			found = s;
		}
		pthread_mutex_unlock(&s->lock);
		if (found)
			break;
	}
	pthread_mutex_unlock(&h2_pool_lock);
	return found;
}

static int h2_exec_on_session(struct h2_session *s, const struct h2_req *req,
	struct response *raw)
{
	struct h2_stream st;
	struct h2_buf hblock;
	uint32_t sid, max_f;
	size_t off;
	int rc = -1;

	memset(&st, 0, sizeof(st));
	memset(&hblock, 0, sizeof(hblock));
	if (hpack_encode_request(req, &hblock) < 0) {
		free(hblock.data);
		return -1;
	}

	snprintf(st.method, sizeof(st.method), "%s", req->method);
	st.sess = s;
	st.dl = req->dl;
	st.recv_win = H2_LOCAL_WINDOW;
	pthread_cond_init(&st.cond, NULL);

	/* Hold write_lock while allocating stream ID and transmitting HEADERS
	 * so client stream IDs always arrive in strictly increasing order
	 * (RFC 9113 §5.1.1). Lock order is always write_lock -> lock. */
	pthread_mutex_lock(&s->write_lock);
	pthread_mutex_lock(&s->lock);
	if (!s->alive || s->goaway || s->next_stream_id >= 0x7ffffff0u) {
		pthread_mutex_unlock(&s->lock);
		pthread_mutex_unlock(&s->write_lock);
		pthread_cond_destroy(&st.cond);
		free(hblock.data);
		return -1;
	}
	sid = s->next_stream_id;
	s->next_stream_id += 2;
	st.id = sid;
	st.send_win = s->peer_init_win;
	max_f = s->peer_max_frame ? s->peer_max_frame : H2_DEFAULT_MAX_FRAME;
	st.next = s->streams;
	s->streams = &st;
	s->active_streams++;
	s->last_active = time(NULL);
	pthread_mutex_unlock(&s->lock);

	/* Send HEADERS (+ CONTINUATION if needed) atomically under write_lock */
	off = 0;
	{
		int first = 1, has_body = (req->body && req->body_len > 0);
		do {
			size_t chunk = hblock.len - off;
			uint8_t flags = 0;

			if (chunk > max_f)
				chunk = max_f;
			if (off + chunk == hblock.len)
				flags |= H2_FLAG_END_HEADERS;
			if (first && !has_body)
				flags |= H2_FLAG_END_STREAM;
			if (h2_send_frame_locked(s, first ? H2_HEADERS : H2_CONTINUATION,
			    flags, sid, hblock.data + off, (uint32_t)chunk) < 0) {
				pthread_mutex_unlock(&s->write_lock);
				goto cleanup;
			}
			off += chunk;
			first = 0;
		} while (off < hblock.len);
	}
	pthread_mutex_unlock(&s->write_lock);

	/* Send request DATA frames if body present, respecting flow control */
	if (req->body && req->body_len > 0) {
		size_t sent = 0;

		while (sent < req->body_len) {
			size_t chunk;
			int64_t avail;

			pthread_mutex_lock(&s->lock);
			while (s->alive && !st.done &&
			       (s->conn_send_win <= 0 || st.send_win <= 0)) {
				struct timespec ts;
				clock_gettime(CLOCK_REALTIME, &ts);
				ts.tv_sec += 10;
				if (pthread_cond_timedwait(&st.cond, &s->lock, &ts) == ETIMEDOUT)
					break;
			}
			if (!s->alive || st.done || s->conn_send_win <= 0 || st.send_win <= 0) {
				pthread_mutex_unlock(&s->lock);
				goto cleanup;
			}
			avail = s->conn_send_win < st.send_win ? s->conn_send_win : st.send_win;
			chunk = req->body_len - sent;
			if (chunk > max_f)
				chunk = max_f;
			if ((int64_t)chunk > avail)
				chunk = (size_t)avail;
			s->conn_send_win -= (int64_t)chunk;
			st.send_win -= (int64_t)chunk;
			pthread_mutex_unlock(&s->lock);

			if (h2_send_frame(s, H2_DATA,
			    sent + chunk == req->body_len ? H2_FLAG_END_STREAM : 0,
			    sid, req->body + sent, (uint32_t)chunk) < 0)
				goto cleanup;
			sent += chunk;
		}
	}

	/* Wait for stream completion (with request timeout) */
	{
		struct timespec deadline;
		clock_gettime(CLOCK_REALTIME, &deadline);
		deadline.tv_sec += H2_REQ_TIMEOUT_MS / 1000;
		deadline.tv_nsec += (long)(H2_REQ_TIMEOUT_MS % 1000) * 1000000L;
		if (deadline.tv_nsec >= 1000000000L) {
			deadline.tv_sec++;
			deadline.tv_nsec -= 1000000000L;
		}
		pthread_mutex_lock(&s->lock);
		while (!st.done && s->alive) {
			if (pthread_cond_timedwait(&st.cond, &s->lock, &deadline) == ETIMEDOUT) {
				st.failed = 1;
				break;
			}
		}
		pthread_mutex_unlock(&s->lock);
	}

	if (!st.failed && st.done && st.headers_done && st.status > 0) {
		char sline[64];
		size_t slen, hlen = st.hdr_lines.len, blen = st.body.len, total;

		slen = (size_t)snprintf(sline, sizeof(sline), "HTTP/2 %d\r\n", st.status);
		total = slen + hlen + 2 + blen;
		raw->body = malloc(total + 1);
		if (raw->body) {
			memcpy(raw->body, sline, slen);
			if (hlen && st.hdr_lines.data)
				memcpy(raw->body + slen, st.hdr_lines.data, hlen);
			memcpy(raw->body + slen + hlen, "\r\n", 2);
			if (blen && st.body.data)
				memcpy(raw->body + slen + hlen + 2, st.body.data, blen);
			raw->body[total] = '\0';
			raw->len = total;
			raw->cap = total + 1;
			raw->cut = st.cut;
			rc = 0;
		}
	}

cleanup:
	/* Detach stream from session */
	pthread_mutex_lock(&s->lock);
	{
		struct h2_stream **pp;
		for (pp = &s->streams; *pp; pp = &(*pp)->next) {
			if (*pp == &st) {
				*pp = st.next;
				break;
			}
		}
		if (s->active_streams > 0)
			s->active_streams--;
		s->last_active = time(NULL);
	}
	pthread_mutex_unlock(&s->lock);

	if (rc < 0 && st.done == 0 && s->alive) {
		uint8_t rst[4] = { 0, 0, 0, 8 }; /* CANCEL */
		h2_send_frame(s, H2_RST_STREAM, 0, sid, rst, 4);
	}
	pthread_cond_destroy(&st.cond);
	free(hblock.data);
	free(st.hdr_lines.data);
	free(st.body.data);
	return rc;
}

int h2_pool_request(const char *key, int max_level, const struct h2_req *req,
	struct response *raw, int *out_level)
{
	struct h2_session *s = h2_pool_find(key, max_level);
	int rc;

	if (!s)
		return 1; /* no active H2 session in pool */
	if (out_level)
		*out_level = s->level;
	rc = h2_exec_on_session(s, req, raw);
	h2_session_unref(s);
	return rc;
}

int h2_adopt_and_request(const char *key, int fd, gnutls_session_t tls,
	int level, const struct h2_req *req, struct response *raw)
{
	struct h2_session *s = h2_session_create(key, fd, tls, level);
	int rc;

	if (!s)
		return -1;
	rc = h2_exec_on_session(s, req, raw);
	h2_session_unref(s);
	return rc;
}

int h2_adopt_preconnect(const char *key, int fd, gnutls_session_t tls, int level)
{
	struct h2_session *s = h2_session_create(key, fd, tls, level);

	if (!s)
		return -1;
	h2_session_unref(s);
	return 0;
}

void h2_pool_clear(void)
{
	struct h2_session *evict[H2_POOL_MAX];
	int n = 0, i;

	pthread_mutex_lock(&h2_pool_lock);
	while (h2_npool > 0)
		evict[n++] = h2_pool[--h2_npool];
	pthread_mutex_unlock(&h2_pool_lock);
	for (i = 0; i < n; i++) {
		pthread_mutex_lock(&evict[i]->lock);
		evict[i]->goaway = 1;
		pthread_mutex_unlock(&evict[i]->lock);
		h2_session_unref(evict[i]);
	}
}

#else /* SOIE_NO_TLS */

int h2_pool_request(const char *key, int max_level, const struct h2_req *req,
	struct response *raw, int *out_level)
{
	(void)key; (void)max_level; (void)req; (void)raw; (void)out_level;
	return 1;
}

void h2_pool_clear(void)
{
}

int h2_pool_has(const char *key)
{
	(void)key;
	return 0;
}

int h2_dial_enter(const char *key, int max_level)
{
	(void)key; (void)max_level;
	return 0;
}

void h2_dial_leave(const char *key)
{
	(void)key;
}

#endif /* SOIE_NO_TLS */

/* =========================================================================
 * Built-in RFC 7541 / HPACK / Huffman Self-Test (for unit & regression tests)
 * ========================================================================= */
struct st_collect {
	char out[2048];
	size_t len;
};

static int st_cb(void *ud, const char *n, size_t nl, const char *v, size_t vl)
{
	struct st_collect *c = ud;

	if (c->len + nl + vl + 4 >= sizeof(c->out))
		return -1;
	memcpy(c->out + c->len, n, nl); c->len += nl;
	c->out[c->len++] = ':';
	c->out[c->len++] = ' ';
	memcpy(c->out + c->len, v, vl); c->len += vl;
	c->out[c->len++] = '\n';
	c->out[c->len] = '\0';
	return 0;
}

int h2_selftest(void)
{
	/* 1. Verify exact Kraft sum == 2^30 for RFC 7541 Appendix B Huffman table */
	uint64_t kraft = 0;
	int i;

	for (i = 0; i < 257; i++) {
		if (hpack_huff[i].bits < 5 || hpack_huff[i].bits > 30)
			return -1;
		kraft += 1ULL << (30 - hpack_huff[i].bits);
	}
	if (kraft != (1ULL << 30))
		return -2;

	/* 2. Verify RFC 7541 Appendix C.4.1 Huffman-encoded header block:
	 * :method: GET, :scheme: http, :path: /, :authority: www.example.com */
	{
		static const uint8_t rfc_c41[] = {
			0x82, 0x86, 0x84, 0x41, 0x8c, 0xf1, 0xe3, 0xc2,
			0xe5, 0xf2, 0x3a, 0x6b, 0xa0, 0xab, 0x90, 0xf4, 0xff
		};
		/* Second request C.4.2 reusing dynamic table index 62 + cache-control: no-cache */
		static const uint8_t rfc_c42[] = {
			0x82, 0x86, 0x84, 0xbe, 0x58, 0x86, 0xa8, 0xeb,
			0x10, 0x64, 0x9c, 0xbf
		};
		struct hpack_ctx ctx;
		struct st_collect col;

		hpack_init(&ctx, 4096);
		memset(&col, 0, sizeof(col));
		if (hpack_decode(&ctx, rfc_c41, sizeof(rfc_c41), st_cb, &col) < 0) {
			hpack_free(&ctx);
			return -3;
		}
		if (strcmp(col.out, ":method: GET\n:scheme: http\n:path: /\n"
		    ":authority: www.example.com\n") != 0) {
			hpack_free(&ctx);
			return -4;
		}
		memset(&col, 0, sizeof(col));
		if (hpack_decode(&ctx, rfc_c42, sizeof(rfc_c42), st_cb, &col) < 0) {
			hpack_free(&ctx);
			return -5;
		}
		if (strcmp(col.out, ":method: GET\n:scheme: http\n:path: /\n"
		    ":authority: www.example.com\ncache-control: no-cache\n") != 0) {
			hpack_free(&ctx);
			return -6;
		}
		hpack_free(&ctx);
	}

	/* 3. Verify HPACK request encoder -> decoder round-trip & hop-by-hop stripping */
	{
		struct h2_req req;
		struct h2_buf enc;
		struct hpack_ctx ctx;
		struct st_collect col;

		memset(&req, 0, sizeof(req));
		memset(&enc, 0, sizeof(enc));
		req.method = "POST";
		req.scheme = "https";
		req.authority = "api.example.com";
		req.path = "/v1/items?a=1";
		req.headers = "Host: api.example.com\r\n"
			"Connection: keep-alive\r\n"
			"User-Agent: TGS-Test/1.0\r\n"
			"Accept-Encoding: gzip, deflate\r\n"
			"X-Custom-Header: hello-h2\r\n";
		if (hpack_encode_request(&req, &enc) < 0) {
			free(enc.data);
			return -7;
		}
		hpack_init(&ctx, 4096);
		memset(&col, 0, sizeof(col));
		if (hpack_decode(&ctx, enc.data, enc.len, st_cb, &col) < 0) {
			free(enc.data);
			hpack_free(&ctx);
			return -8;
		}
		free(enc.data);
		hpack_free(&ctx);
		if (strcmp(col.out,
		    ":method: POST\n:scheme: https\n:authority: api.example.com\n"
		    ":path: /v1/items?a=1\nuser-agent: TGS-Test/1.0\n"
		    "accept-encoding: gzip, deflate\nx-custom-header: hello-h2\n") != 0)
			return -9;
	}
	return 0;
}
