/*
 * Background fetches: a few threads run net_fetch() for queued jobs,
 * the main thread collects the finished ones.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_FETCH_H
#define SOIE_FETCH_H

#include "net.h"

struct job {
	char *url, *post, *headers, *first_party;
	size_t post_len;
	int kind;		/* the host's: what the bytes are for */
	int flags;		/* SOIE_REQ_* */
	unsigned gen;		/* the host's: which page asked */
	int ok;			/* net_fetch() succeeded */
	struct response r;
	struct job *next;
};

/* Start the threads; returns a descriptor that becomes readable when
 * jobs finish, -1 on failure. */
int fetch_start(int threads);
/* Queue a request; urgent ones go before the others. flags: SOIE_REQ_*.
 * dl (or NULL): a download the job owns from now on, job_free() frees
 * it. */
struct job *fetch_add(const char *url, const char *post,
	const char *first_party, int kind, unsigned gen, int urgent,
	int flags, struct download *dl);
struct job *fetch_add_ex(const char *url, const void *post, size_t post_len,
	const char *headers, const char *first_party, int kind, unsigned gen,
	int urgent, int flags, struct download *dl);
/* Open n connections to url's server ahead, for the resources of the
 * page it is loading (page generation gen): urgent, not reported. */
void fetch_preconnect(const char *url, int n, unsigned gen);
/* A finished job, or NULL when there is none yet. */
struct job *fetch_done(void);
void job_free(struct job *j);
/* Drop the jobs of page generation gen that no thread started. */
void fetch_drop(unsigned gen);
/* Make the descriptor readable, with no job: the shells' loop runs (an
 * iframe a paint found has to be loaded). */
void fetch_wake(void);

#endif
