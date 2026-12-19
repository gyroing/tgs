/*
 * Native proxy support: SOCKS5 (RFC 1928 / RFC 1929), HTTP CONNECT
 * (RFC 9110), and HTTP forward proxy, with ALL_PROXY / HTTPS_PROXY /
 * HTTP_PROXY / NO_PROXY, SOIE_PROXY, settings, and CLI overrides.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_PROXY_H
#define SOIE_PROXY_H

#include <stddef.h>
#include <stdint.h>

enum {
	PROXY_NONE = 0,
	PROXY_HTTP,		/* http:// (plain HTTP forward + CONNECT tunnel) */
	PROXY_SOCKS5,		/* socks5:// (remote DNS first, local fallback on 0x08) */
	PROXY_SOCKS5H		/* socks5h:// (strictly remote DNS, never local lookup) */
};

struct proxy_cfg {
	int type;		/* PROXY_* */
	char host[256];
	char port[8];
	char user[256];
	char pass[256];
	int has_auth;
};

/* Parse a proxy URL into out. Accepts http://, socks5://, socks5h://,
 * socks://, bare host:port (treated as http://), or empty/"none"/"direct"
 * (sets out->type = PROXY_NONE). Returns 0 on success, -1 on invalid URL. */
int proxy_parse_url(const char *url, struct proxy_cfg *out);

/* Return 1 if (host, port) matches any entry in comma-separated no_proxy
 * (supports '*', exact hosts, '.domain' / 'domain' suffixes, ':port',
 * IPv4/IPv6 literals, and IPv4/IPv6 CIDR masks). */
int proxy_no_proxy_match(const char *no_proxy, const char *host,
	const char *port);

/* CLI / runtime override (highest priority). Passing NULL clears override;
 * "" / "none" / "direct" forces direct connections. Returns 0 or -1. */
int proxy_set_override(const char *url);
void proxy_set_no_proxy_override(const char *list);

/* Settings layer (from ~/.config/soie/settings / about:settings). */
void proxy_set_settings(const char *proxy_url, const char *no_proxy);

/* Resolve effective proxy for a target (scheme: "http", "https", "ws", "wss").
 * Precedence:
 *   1. NO_PROXY check (--no-proxy / SOIE_NO_PROXY / settings / NO_PROXY / no_proxy)
 *   2. --proxy override
 *   3. SOIE_PROXY env var
 *   4. about:settings proxy
 *   5. HTTPS_PROXY/https_proxy (for https/wss) or HTTP_PROXY/http_proxy (for http/ws)
 *   6. ALL_PROXY/all_proxy
 * Returns 0 on success (out->type may be PROXY_NONE), -1 if configured proxy
 * URL is malformed (fail closed: never silently bypass a broken proxy). */
int proxy_resolve(const char *scheme, const char *host, const char *port,
	struct proxy_cfg *out);

/* Stable 64-bit hash of cfg for connection pool key isolation. */
uint64_t proxy_cfg_hash(const struct proxy_cfg *cfg);

/* Format "Proxy-Authorization: Basic <base64>\r\n" into out (or "" if no auth).
 * Returns 0 on success, -1 if buffer is too small. */
int proxy_format_auth_header(const struct proxy_cfg *cfg, char *out,
	size_t out_sz);

/* Perform SOCKS5 greeting, optional RFC 1929 username/password auth, and
 * CONNECT to dst_host:dst_port on connected socket fd.
 * Returns 0 on success, -2 if proxy replied 0x08 (address type not supported)
 * while using ATYP=DOMAINNAME, or -1 on any other error. */
int proxy_socks5_handshake(int fd, const struct proxy_cfg *cfg,
	const char *dst_host, const char *dst_port, int timeout_ms,
	char *err, size_t err_sz);

/* Perform HTTP CONNECT dst_host:dst_port on connected socket fd.
 * Reads response strictly up to "\r\n\r\n" without over-reading tunnel bytes.
 * Returns 0 on 2xx success, -1 on error. */
int proxy_http_connect(int fd, const struct proxy_cfg *cfg,
	const char *dst_host, const char *dst_port, int timeout_ms,
	char *err, size_t err_sz);

/* Return active environment proxy string (for display in about:settings),
 * or NULL if none is set in the environment. */
const char *proxy_env_summary(void);

#endif
