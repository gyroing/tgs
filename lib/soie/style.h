/*
 * Soie styles: CSS cascade and computed values.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_STYLE_H
#define SOIE_STYLE_H

#include <stddef.h>
#include "dom.h"
#include "ext.h"

/*
 * Fetch the resource at url (style sheets, fonts, images). On success
 * return 0 with *buf a malloc'ed buffer the library frees, and *len
 * its size; -1 on failure. A host that loads in the background returns
 * SOIE_FETCH_LATER while the bytes are on their way: the library goes
 * on without them and asks again at the next soie_style_document()
 * (style sheets, fonts), layout or soie_layout_images() (images). The
 * engine never
 * opens a socket: this is the host's job.
 */
#define SOIE_FETCH_LATER 1
typedef int (*soie_fetch_fn)(void *data, const char *url, char **buf,
	size_t *len);

typedef struct {
	int width, height;	/* viewport in CSS px; 0 means 1024x768 */
	int dark;		/* prefers-color-scheme: dark */
	int print;		/* print media instead of screen */
	int scripting;		/* (scripting) media feature */
	const char *base_url;	/* document URL; <base href> overrides */
	soie_fetch_fn fetch;	/* NULL: no external style sheets */
	void *fetch_data;
	const char *user_css;	/* user style sheet, or NULL */
	/* Fetches for audio and video, from their own threads; NULL:
	 * no media. */
	soie_request_fn request;
	void *request_data;
	/* Page zoom: CSS px are zoom device pixels (0 is 1); media
	 * queries see a viewport of width / zoom. A browser's zoom, and
	 * a screen's scale (HiDPI). */
	float zoom;
} soie_style_options;

/*
 * Run the cascade: collect the style sheets of doc (<style>, <link>,
 * @import), match them and compute the style of every element.
 * Running it again recomputes everything. opts may be NULL.
 */
int soie_style_document(soie_node *doc, const soie_style_options *opts);

/*
 * Computed value of a property ("margin-top", "--custom") on an element,
 * or on its pseudo-element ("before", "after", or NULL for none), as
 * getComputedStyle() would serialize it. Returns a string to free(),
 * or NULL for an unknown property or a missing style.
 */
char *soie_computed_value(const soie_node *el, const char *pseudo,
	const char *property);

/*
 * Animations do not run, but scripts wait for their events: the
 * elements that got an animation-name since the last call (at most
 * max, the rest at the next call), in tree order. Returns how many.
 */
int soie_animations(soie_node *doc, soie_node **out, int max);

/*
 * The style sheet of a <link>, as the last soie_style_document() found
 * it: 1 when it came (or there is none to wait for), -1 when it could
 * not be fetched, 0 while it is on its way or not looked at yet.
 */
int soie_link_sheet(const soie_node *el);

/*
 * Like soie_node_dump(), with the computed values of the properties
 * named in props (comma separated) after each element's attributes.
 */
char *soie_node_dump_style(const soie_node *n, const char *props,
	size_t *len);

/* Whether a media query list matches the document's last cascade
 * (its viewport and preferences); matchMedia() for scripts. */
int soie_media_matches(const soie_node *doc, const char *query);
/* Whether a CSS @supports condition string is supported by the engine. */
int soie_css_supports(const char *cond);

/* Resolve a URL reference against a base URL; free() the result. */
char *soie_url_resolve(const char *base, const char *ref);
/* May a document at doc take the URL target without a load
 * (history.pushState(), HTML's "can have its URL rewritten")? http and
 * https keep their scheme, host and port, file its path, any other
 * scheme (about:, data:) all but the fragment. Both absolute. */
int soie_url_rewritable(const char *doc, const char *target);

#endif
