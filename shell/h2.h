/*
 * Pure-C99 HTTP/2 (RFC 9113) + HPACK (RFC 7541) multiplexed client
 * over GnuTLS ALPN ("h2"). Zero extra external dependencies.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_H2_H
#define SOIE_H2_H

#include <stddef.h>
#include <stdint.h>

#ifndef SOIE_NO_TLS
#include <gnutls/gnutls.h>
#endif

struct response;
struct download;

/* Raw response buffer matching net.c's struct response layout */
struct h2_req {
	const char *method;
	const char *scheme;
	const char *authority;
	const char *path;
	const char *headers;	/* "Name: value\r\n..." */
	const char *body;
	size_t body_len;
	struct download *dl;	/* optional streaming download */
};

/*
 * Check whether an active multiplexed HTTP/2 session already exists for
 * key ("https://host:port") at privacy level <= max_level.
 * Returns 0 on success (raw populated as "HTTP/2 <status>\r\n...\r\n\r\n<body>"),
 * 1 if no reusable H2 session exists for key, or -1 on transport error.
 */
int h2_pool_request(const char *key, int max_level, const struct h2_req *req,
	struct response *raw, int *out_level);

#ifndef SOIE_NO_TLS
/*
 * Adopt a newly handshaked GnuTLS connection that negotiated ALPN "h2"
 * into the multiplexed HTTP/2 pool and execute one request on it.
 * Ownership of fd and tls transfers to the H2 session pool (caller must
 * not close them). Returns 0 on success, -1 on error.
 */
int h2_adopt_and_request(const char *key, int fd, gnutls_session_t tls,
	int level, const struct h2_req *req, struct response *raw);

/* Adopt a preconnected h2 TLS session into the pool without sending a request. */
int h2_adopt_preconnect(const char *key, int fd, gnutls_session_t tls, int level);
#endif

/* Evict all idle/active pooled HTTP/2 sessions (e.g., when proxy changes). */
void h2_pool_clear(void);

/* Check whether an active H2 session already exists for key. */
int h2_pool_has(const char *key);

/*
 * Single-flight handshake coalescing per origin key:
 * Returns 1 if an active H2 session is already ready in the pool (caller
 * should use h2_pool_request), 2 if caller won the dial slot (must call
 * h2_dial_leave(key) once done/failed), or 0 if caller should dial freely.
 */
int h2_dial_enter(const char *key, int max_level);
void h2_dial_leave(const char *key);

/* Self-test / unit-test helpers for HPACK (RFC 7541) & Huffman decoding */
int h2_huffman_decode(const uint8_t *in, size_t in_len, char **out, size_t *out_len);
int h2_selftest(void);

#endif
