/*
 * The HTTP cache, a private one (RFC 9111): what the pages load comes
 * back from memory while it is fresh (Cache-Control max-age, Expires,
 * or a tenth of its age since Last-Modified, a day at most), then is
 * asked again with its validators (ETag, Last-Modified): a 304 costs a
 * header, not the body. GET only, status 200, never with a Set-Cookie,
 * no-store, a Vary on what changes between requests, a body larger
 * than a quarter of the cache.
 *
 * Partitioned by the top page's origin, as browsers now do: a site
 * cannot tell from the timing of its requests what another site
 * loaded. Memory only, RAM/64 between 8 and 64 MB, the least recently
 * used entries go first; a private window's requests do not use it
 * (net.c).
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "cache.h"
#include "debug.h"

struct entry {
	char *key, *body, *headers;
	size_t len;
	char type[128], charset[64];
	char *etag, *lastmod;	/* the validators, or NULL */
	time_t expires;		/* fresh until */
	int level;		/* NET_*: the address it came from */
	unsigned long used;	/* LRU stamp */
	struct entry *next;
};

static struct entry *entries;
static size_t bytes, budget;
static unsigned long stamp;
static long hits, revalidated, misses;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static size_t entry_size(const struct entry *e)
{
	return e->len + strlen(e->headers) + strlen(e->key) + sizeof(*e);
}

static void entry_free(struct entry *e)
{
	free(e->key);
	free(e->body);
	free(e->headers);
	free(e->etag);
	free(e->lastmod);
	free(e);
}

static size_t cache_budget(void)
{
	long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
	unsigned long long ram = pages > 0 && size > 0 ?
		(unsigned long long)pages * (unsigned long long)size : 0;
	size_t b = (size_t)(ram / 32 > (64u << 20) ? 64u << 20 : ram / 32);

	return b < (16u << 20) ? 16u << 20 : b;
}

/* A header's value in a "name: value\r\n" block (names lower case),
 * its length in *n; NULL when absent */
static const char *header(const char *h, const char *name, size_t *n)
{
	size_t k = strlen(name);
	const char *p;

	for (p = h; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
		if (!strncmp(p, name, k) && p[k] == ':') {
			p += k + 1;
			p += strspn(p, " \t");
			*n = strcspn(p, "\r\n");
			while (*n && (p[*n - 1] == ' ' || p[*n - 1] == '\t'))
				(*n)--;
			return p;
		}
	}
	return NULL;
}

static char *header_dup(const char *h, const char *name)
{
	size_t n;
	const char *v = header(h, name, &n);

	return v && n ? strndup(v, n) : NULL;
}

/* Is token (lower case) in a comma list, ignoring parameters: its
 * "=value" in *arg (or NULL) */
static int has_directive(const char *v, size_t n, const char *tok,
	const char **arg)
{
	size_t k = strlen(tok), i = 0;

	while (i < n) {
		size_t s, e;

		i += strspn(v + i, " \t,");
		for (s = i; i < n && v[i] != ','; i++)
			;
		e = s;
		while (e < i && (isalnum((unsigned char)v[e]) || v[e] == '-'))
			e++;
		if (e - s == k && !strncasecmp(v + s, tok, k)) {
			if (arg)
				*arg = e < i && v[e] == '=' ? v + e + 1 : NULL;
			return 1;
		}
	}
	return 0;
}

/* An HTTP date (IMF-fixdate, RFC 850, asctime), -1 when it is not one */
static time_t http_date(const char *v, size_t n)
{
	static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
	long num[6];
	int nn = 0, mon = -1, before = 0, y, d, m, i;
	size_t p = 0;
	long days;

	while (p < n && nn < 6) {
		if (isdigit((unsigned char)v[p])) {
			num[nn++] = strtol(v + p, NULL, 10);
			while (p < n && isdigit((unsigned char)v[p]))
				p++;
		} else if (isalpha((unsigned char)v[p])) {
			size_t s = p;

			while (p < n && isalpha((unsigned char)v[p]))
				p++;
			for (i = 0; p - s == 3 && i < 12; i++)
				if (!strncasecmp(v + s, months + i * 3, 3)) {
					mon = i;
					before = nn == 0;
				}
		} else {
			p++;
		}
	}
	if (mon < 0 || nn != 5)
		return -1;
	if (before) {		/* asctime: Nov  6 08:49:37 1994 */
		d = (int)num[0];
		y = (int)num[4];
		memmove(num + 2, num + 1, 3 * sizeof(num[0]));
	} else {		/* 06 Nov 1994 08:49:37, 06-Nov-94 ... */
		d = (int)num[0];
		y = (int)num[1];
	}
	if (y < 100)
		y += y < 70 ? 2000 : 1900;
	if (d < 1 || d > 31 || num[2] > 23 || num[3] > 59 || num[4] > 60)
		return -1;
	/* days from 1970-01-01, civil calendar */
	m = mon + 1;
	y -= m <= 2;
	{
		long era = (y >= 0 ? y : y - 399) / 400;
		long yoe = y - era * 400;
		long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
		long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

		days = era * 146097 + doe - 719468;
	}
	return (time_t)(days * 86400 + num[2] * 3600 + num[3] * 60 + num[4]);
}

static time_t header_date(const char *h, const char *name)
{
	size_t n;
	const char *v = header(h, name, &n);

	return v ? http_date(v, n) : -1;
}

/*
 * How long a response stays fresh, from its headers (first those of
 * h, then of old for what h lacks: a 304's update a stored entry), and
 * when it was asked (t) and arrived (now); -1: not to be kept at all.
 */
static long lifetime(const char *h, const char *old, time_t t, time_t now)
{
	const char *cc, *arg, *a, *src;
	size_t ccn = 0, n;
	time_t date, exp, lm;
	long life = 0, age = 0;

	if (!(cc = header(h, "cache-control", &ccn)) && old)
		cc = header(old, "cache-control", &ccn);
	if (cc && has_directive(cc, ccn, "no-store", NULL))
		return -1;
	if ((date = header_date(h, "date")) < 0 &&
	    (!old || (date = header_date(old, "date")) < 0))
		date = now;
	src = header(h, "expires", &n) ? h : old && header(old, "expires",
		&n) ? old : NULL;
	if (cc && has_directive(cc, ccn, "no-cache", NULL)) {
		life = 0;
	} else if (cc && has_directive(cc, ccn, "max-age", &arg) && arg) {
		life = strtol(arg + (*arg == '"'), NULL, 10);
	} else if (src) {
		exp = header_date(src, "expires");
		life = exp < 0 ? 0 : (long)(exp - date);
	} else if ((lm = header_date(h, "last-modified")) >= 0 ||
		   (old && (lm = header_date(old, "last-modified")) >= 0)) {
		/* the heuristic: a tenth of its age, a day at most */
		life = date > lm ? (long)(date - lm) / 10 : 0;
		if (life > 86400)
			life = 86400;
	}
	if ((a = header(h, "age", &n)))
		age = strtol(a, NULL, 10);
	if (t > date && t - date > age)
		age = (long)(t - date);	/* apparent age */
	return life > age ? life - age : 0;
}

/* Only Vary on what never changes between our requests */
static int vary_ok(const char *h)
{
	size_t n, i = 0;
	const char *v = header(h, "vary", &n);

	while (v && i < n) {
		size_t s, e;

		i += strspn(v + i, " \t,");
		for (s = i; i < n && v[i] != ','; i++)
			;
		for (e = i; e > s && (v[e - 1] == ' ' || v[e - 1] == '\t');)
			e--;
		if (e > s && !(e - s == 15 &&
		    !strncasecmp(v + s, "accept-encoding", 15)) &&
		    !(e - s == 10 && !strncasecmp(v + s, "user-agent", 10)) &&
		    !(e - s == 15 && !strncasecmp(v + s, "accept-language", 15)) &&
		    !(e - s == 6 && !strncasecmp(v + s, "origin", 6)))
			return 0;
	}
	return 1;
}

static struct entry **find(const char *key)
{
	struct entry **p;

	for (p = &entries; *p; p = &(*p)->next)
		if (!strcmp((*p)->key, key))
			return p;
	return p;
}

static void unlink_entry(struct entry **p)
{
	struct entry *e = *p;

	*p = e->next;
	bytes -= entry_size(e);
	entry_free(e);
}

/* r gets a copy of e */
static void fill(struct response *r, struct entry *e)
{
	free(r->body);
	free(r->headers);
	r->status = 200;
	r->body = malloc(e->len + 1);
	r->headers = strdup(e->headers);
	if (!r->body || !r->headers)
		abort();
	memcpy(r->body, e->body, e->len);
	r->body[e->len] = '\0';
	r->len = r->cap = e->len;
	memcpy(r->type, e->type, sizeof(r->type));
	memcpy(r->charset, e->charset, sizeof(r->charset));
	r->auth = 0;
	r->level = e->level;
	e->used = ++stamp;
}


/* Persistent disk backing for HTTP cache ($SOIE_HTTP_CACHE or ~/.cache/soie/http) */
#define HC_MAGIC 0x31434348u /* "HCC1" */

struct hc_hdr {
	uint32_t magic;
	uint32_t key_len;
	uint32_t hdr_len;
	uint32_t etag_len;
	uint32_t lastmod_len;
	uint32_t body_len;
	int64_t expires;
	int32_t level;
	char type[128];
	char charset[64];
};

struct hc_file {
	char path[1024];
	size_t size;
	time_t mtime;
};

static unsigned hc_disk_writes;

static int hc_dir(char *out, size_t sz)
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

static void hc_mkdirs(char *path)
{
	char *p;

	for (p = strchr(path + 1, '/'); p; p = strchr(p + 1, '/')) {
		*p = '\0';
		mkdir(path, 0700);
		*p = '/';
	}
}

static void hc_hash128(const char *s, char out[33])
{
	uint64_t h1 = 14695981039346656037ULL;
	uint64_t h2 = 0x9e3779b97f4a7c15ULL;
	const unsigned char *p = (const unsigned char *)s;

	for (; *p; p++) {
		h1 ^= *p;
		h1 *= 1099511628211ULL;
		h2 ^= (uint64_t)(*p) + 0x517cc1b727220a95ULL;
		h2 = (h2 << 13) | (h2 >> 51);
		h2 *= 1099511628211ULL;
	}
	snprintf(out, 33, "%016llx%016llx",
		(unsigned long long)h1, (unsigned long long)h2);
}

static int hc_file_cmp(const void *a, const void *b)
{
	const struct hc_file *x = a, *y = b;

	return x->mtime < y->mtime ? -1 : x->mtime > y->mtime ? 1 : 0;
}

static size_t hc_disk_limit(void)
{
	const char *env = getenv("SOIE_HTTP_CACHE_MB");
	long mb = (env && *env) ? strtol(env, NULL, 10) : 128;

	if (mb < 16)
		mb = 16;
	if (mb > 1024)
		mb = 1024;
	return (size_t)mb << 20;
}

static void hc_disk_prune(const char *dir)
{
	size_t limit = hc_disk_limit(), total = 0, n = 0, cap = 0, i;
	struct hc_file *v = NULL;
	DIR *d;
	struct dirent *de;
	char fpath[1024];

	if (!(d = opendir(dir)))
		return;
	while ((de = readdir(d))) {
		struct stat st;
		size_t nl = strlen(de->d_name);

		if (nl < 4 || strcmp(de->d_name + nl - 3, ".hc"))
			continue;
		if (snprintf(fpath, sizeof(fpath), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(fpath))
			continue;
		if (stat(fpath, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 128;
			struct hc_file *nv = realloc(v, ncap * sizeof(*v));

			if (!nv)
				break;
			v = nv;
			cap = ncap;
		}
		snprintf(v[n].path, sizeof(v[n].path), "%s", fpath);
		v[n].size = (size_t)st.st_size;
		v[n].mtime = st.st_mtime;
		total += v[n].size;
		n++;
	}
	closedir(d);
	if ((total > limit || n > 4096) && n > 1) {
		size_t target = limit * 3 / 4;

		qsort(v, n, sizeof(*v), hc_file_cmp);
		for (i = 0; i < n && (total > target || n - i > 3072); i++) {
			if (unlink(v[i].path) == 0)
				total = total > v[i].size ? total - v[i].size : 0;
		}
	}
	free(v);
}

static void hc_disk_save(const struct entry *e)
{
	char dir[512], h[33], path[768], tmp[820];
	struct hc_hdr hd;
	int fd, ok = 1;
	size_t klen, hlen, elen, llen;

	if (!hc_dir(dir, sizeof(dir)))
		return;
	klen = strlen(e->key);
	hlen = strlen(e->headers);
	elen = e->etag ? strlen(e->etag) : 0;
	llen = e->lastmod ? strlen(e->lastmod) : 0;
	if (e->len > (16u << 20))
		return;
	memset(&hd, 0, sizeof(hd));
	hd.magic = HC_MAGIC;
	hd.key_len = (uint32_t)klen;
	hd.hdr_len = (uint32_t)hlen;
	hd.etag_len = (uint32_t)elen;
	hd.lastmod_len = (uint32_t)llen;
	hd.body_len = (uint32_t)e->len;
	hd.expires = (int64_t)e->expires;
	hd.level = (int32_t)e->level;
	memcpy(hd.type, e->type, sizeof(hd.type));
	memcpy(hd.charset, e->charset, sizeof(hd.charset));
	hc_hash128(e->key, h);
	snprintf(path, sizeof(path), "%s/%s.hc", dir, h);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lx", path, (unsigned long)pthread_self());
	hc_mkdirs(path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return;
	{
		const void *parts[6] = { &hd, e->key, e->headers,
			e->etag ? e->etag : "", e->lastmod ? e->lastmod : "", e->body };
		size_t lens[6] = { sizeof(hd), klen, hlen, elen, llen, e->len };
		int i;

		for (i = 0; i < 6 && ok; i++) {
			const unsigned char *p = (const unsigned char *)parts[i];
			size_t off = 0;

			while (off < lens[i]) {
				ssize_t w = write(fd, p + off, lens[i] - off);

				if (w < 0) {
					if (errno == EINTR)
						continue;
					ok = 0;
					break;
				}
				off += (size_t)w;
			}
		}
	}
	if (close(fd) != 0)
		ok = 0;
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
		return;
	}
	if ((++hc_disk_writes % 64u) == 0)
		hc_disk_prune(dir);
}

static void hc_disk_unlink(const char *key)
{
	char dir[512], h[33], path[768];

	if (!hc_dir(dir, sizeof(dir)))
		return;
	hc_hash128(key, h);
	snprintf(path, sizeof(path), "%s/%s.hc", dir, h);
	unlink(path);
}

static struct entry *hc_disk_load(const char *key)
{
	char dir[512], h[33], path[768];
	struct hc_hdr hd;
	struct entry *e = NULL;
	FILE *f;
	size_t klen = strlen(key);

	if (!hc_dir(dir, sizeof(dir)))
		return NULL;
	hc_hash128(key, h);
	snprintf(path, sizeof(path), "%s/%s.hc", dir, h);
	if (!(f = fopen(path, "rb")))
		return NULL;
	if (fread(&hd, 1, sizeof(hd), f) != sizeof(hd) || hd.magic != HC_MAGIC ||
	    hd.key_len != klen || hd.hdr_len > (1u << 20) ||
	    hd.etag_len > 4096 || hd.lastmod_len > 256 ||
	    hd.body_len > budget / 4) {
		fclose(f);
		return NULL;
	}
	e = calloc(1, sizeof(*e));
	if (!e) {
		fclose(f);
		return NULL;
	}
	e->key = malloc(hd.key_len + 1);
	e->headers = malloc(hd.hdr_len + 1);
	e->body = malloc(hd.body_len ? hd.body_len : 1);
	if (hd.etag_len)
		e->etag = malloc(hd.etag_len + 1);
	if (hd.lastmod_len)
		e->lastmod = malloc(hd.lastmod_len + 1);
	if (!e->key || !e->headers || !e->body ||
	    (hd.etag_len && !e->etag) || (hd.lastmod_len && !e->lastmod))
		goto fail;
	if (fread(e->key, 1, hd.key_len, f) != hd.key_len)
		goto fail;
	e->key[hd.key_len] = '\0';
	if (memcmp(e->key, key, klen) != 0)
		goto fail;
	if ((hd.hdr_len && fread(e->headers, 1, hd.hdr_len, f) != hd.hdr_len) ||
	    (hd.etag_len && fread(e->etag, 1, hd.etag_len, f) != hd.etag_len) ||
	    (hd.lastmod_len && fread(e->lastmod, 1, hd.lastmod_len, f) != hd.lastmod_len) ||
	    (hd.body_len && fread(e->body, 1, hd.body_len, f) != hd.body_len))
		goto fail;
	e->headers[hd.hdr_len] = '\0';
	if (e->etag) e->etag[hd.etag_len] = '\0';
	if (e->lastmod) e->lastmod[hd.lastmod_len] = '\0';
	e->len = hd.body_len;
	e->expires = (time_t)hd.expires;
	e->level = (int)hd.level;
	memcpy(e->type, hd.type, sizeof(e->type));
	memcpy(e->charset, hd.charset, sizeof(e->charset));
	fclose(f);
	utimensat(AT_FDCWD, path, NULL, 0);
	/* insert into in-memory LRU cache */
	while (entries && bytes + entry_size(e) > budget) {
		struct entry **q, **old = &entries;

		for (q = &entries; *q; q = &(*q)->next)
			if ((*q)->used < (*old)->used)
				old = q;
		unlink_entry(old);
	}
	e->used = ++stamp;
	e->next = entries;
	entries = e;
	bytes += entry_size(e);
	return e;
fail:
	fclose(f);
	entry_free(e);
	return NULL;
}

static void hc_disk_drop_url(const char *url)
{
	char dir[512], path[1024];
	DIR *d;
	struct dirent *de;
	size_t ulen = strlen(url);

	if (!hc_dir(dir, sizeof(dir)) || !(d = opendir(dir)))
		return;
	while ((de = readdir(d))) {
		FILE *f;
		struct hc_hdr hd;
		size_t nl = strlen(de->d_name);

		if (nl < 4 || strcmp(de->d_name + nl - 3, ".hc"))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) >=
		    (int)sizeof(path))
			continue;
		if (!(f = fopen(path, "rb")))
			continue;
		if (fread(&hd, 1, sizeof(hd), f) == sizeof(hd) &&
		    hd.magic == HC_MAGIC && hd.key_len > ulen &&
		    hd.key_len < 8192) {
			char *k = malloc(hd.key_len + 1);

			if (k && fread(k, 1, hd.key_len, f) == hd.key_len) {
				const char *sp;

				k[hd.key_len] = '\0';
				sp = strchr(k, ' ');
				if (sp && strlen(sp + 1) == ulen && !strcmp(sp + 1, url)) {
					fclose(f);
					free(k);
					unlink(path);
					continue;
				}
			}
			free(k);
		}
		fclose(f);
	}
	closedir(d);
}

int cache_get(const char *key, int revalidate, int max, struct response *r,
	char *cond, size_t size)
{
	struct entry **p, *e;
	int ret = CACHE_MISS;

	*cond = '\0';
	pthread_mutex_lock(&lock);
	if (!budget)
		budget = cache_budget();
	p = find(key);
	if (!*p && hc_disk_load(key))
		p = find(key);
	/* not for a page that may not reach where it came from */
	if ((e = *p) && e->level <= max) {
		if (!revalidate && time(NULL) < e->expires) {
			fill(r, e);
			hits++;
			ret = CACHE_FRESH;
		} else if (e->etag || e->lastmod) {
			snprintf(cond, size, "%s%s%s%s%s%s",
				e->etag ? "If-None-Match: " : "",
				e->etag ? e->etag : "", e->etag ? "\r\n" : "",
				e->lastmod ? "If-Modified-Since: " : "",
				e->lastmod ? e->lastmod : "",
				e->lastmod ? "\r\n" : "");
			ret = CACHE_STALE;
		} else {
			unlink_entry(p);
			hc_disk_unlink(key);
		}
	}
	if (ret == CACHE_MISS)
		misses++;
	pthread_mutex_unlock(&lock);
	if (ret != CACHE_MISS)
		debug(2, "cache %s: %s", ret == CACHE_FRESH ? "hit" : "stale",
			strchr(key, ' ') + 1);
	return ret;
}

void cache_put(const char *key, const struct response *r, time_t t)
{
	struct entry *e, **p, **old;
	size_t n;
	long life;
	time_t now = time(NULL);

	if (!budget)
		budget = cache_budget();
	if (r->status != 200 || !r->headers || r->auth ||
	    r->len > budget / 4 || header(r->headers, "set-cookie", &n) ||
	    !vary_ok(r->headers) ||
	    (life = lifetime(r->headers, NULL, t, now)) < 0)
		return;
	if (!(e = calloc(1, sizeof(*e))))
		abort();
	e->etag = header_dup(r->headers, "etag");
	e->lastmod = header_dup(r->headers, "last-modified");
	if (!life && !e->etag && !e->lastmod) {
		entry_free(e);	/* neither fresh nor to be asked again */
		return;
	}
	e->key = strdup(key);
	e->body = malloc(r->len ? r->len : 1);
	e->headers = strdup(r->headers);
	if (!e->key || !e->body || !e->headers)
		abort();
	if (r->len)
		memcpy(e->body, r->body, r->len);
	e->len = r->len;
	memcpy(e->type, r->type, sizeof(e->type));
	memcpy(e->charset, r->charset, sizeof(e->charset));
	e->level = r->level;
	e->expires = now + life;
	pthread_mutex_lock(&lock);
	if (*(p = find(key)))
		unlink_entry(p);
	/* room: the least recently used go */
	while (entries && bytes + entry_size(e) > budget) {
		struct entry **q;

		old = &entries;
		for (q = &entries; *q; q = &(*q)->next)
			if ((*q)->used < (*old)->used)
				old = q;
		unlink_entry(old);
	}
	e->used = ++stamp;
	e->next = entries;
	entries = e;
	bytes += entry_size(e);
	hc_disk_save(e);
	pthread_mutex_unlock(&lock);
	debug(2, "cache keeps %zu bytes for %ld s: %s", r->len, life,
		strchr(key, ' ') + 1);
}

int cache_revalidated(const char *key, struct response *r, time_t t)
{
	struct entry *e;
	long life;
	char *v;

	pthread_mutex_lock(&lock);
	if (!(e = *find(key))) {
		pthread_mutex_unlock(&lock);
		return -1;
	}
	life = r->headers ? lifetime(r->headers, e->headers, t, time(NULL)) :
		0;
	e->expires = time(NULL) + (life > 0 ? life : 0);
	if (r->headers && (v = header_dup(r->headers, "etag"))) {
		free(e->etag);
		e->etag = v;
	}
	if (r->headers && (v = header_dup(r->headers, "last-modified"))) {
		free(e->lastmod);
		e->lastmod = v;
	}
	e->level = r->level;
	fill(r, e);
	hc_disk_save(e);
	revalidated++;
	pthread_mutex_unlock(&lock);
	debug(2, "cache revalidated (304): %s", strchr(key, ' ') + 1);
	return 0;
}

void cache_drop(const char *url)
{
	struct entry **p;
	size_t n = strlen(url);

	pthread_mutex_lock(&lock);
	for (p = &entries; *p; ) {
		const char *u = strchr((*p)->key, ' ');

		if (u && strlen(u + 1) == n && !strcmp(u + 1, url))
			unlink_entry(p);
		else
			p = &(*p)->next;
	}
	hc_disk_drop_url(url);
	pthread_mutex_unlock(&lock);
}

void cache_clear(void)
{
	char dir[512], path[1024];
	DIR *d;
	struct dirent *de;

	pthread_mutex_lock(&lock);
	while (entries)
		unlink_entry(&entries);
	bytes = 0;
	if (hc_dir(dir, sizeof(dir)) && (d = opendir(dir))) {
		while ((de = readdir(d))) {
			size_t nl = strlen(de->d_name);
			if (nl < 4 || strcmp(de->d_name + nl - 3, ".hc"))
				continue;
			if (snprintf(path, sizeof(path), "%s/%s", dir, de->d_name) < (int)sizeof(path))
				unlink(path);
		}
		closedir(d);
	}
	pthread_mutex_unlock(&lock);
}

void cache_stats(long *h, long *rv, long *m, size_t *b)
{
	pthread_mutex_lock(&lock);
	*h = hits;
	*rv = revalidated;
	*m = misses;
	*b = bytes;
	pthread_mutex_unlock(&lock);
}
