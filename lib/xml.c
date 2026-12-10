/*
 * Soie XML parser: a well-formed document into a DOM tree, for what
 * scripts read (XMLHttpRequest.responseXML, DOMParser). Elements,
 * attributes, text, CDATA, comments, the five predefined entities and
 * character references. No DTD: a DOCTYPE is skipped with its internal
 * subset, so no entity is ever declared nor fetched, and a reference
 * to one is an error. Processing instructions are skipped.
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdlib.h>
#include <string.h>
#include "soie/html.h"

#define MAX_DEPTH 512	/* open elements: the tree is walked by recursion */

struct buf {
	char *s;
	size_t len, cap;
};

struct xattr {
	char *name, *value;
};

struct xml {
	const char *p, *e;
	const char *err;
	soie_node *doc, *cur;
	struct buf text;
	struct xattr *attrs;
	size_t nattrs;
	/* the open elements' names, as written: an end tag repeats them */
	struct { const char *s; size_t len; } open[MAX_DEPTH];
	int depth, root;
};

static void put(struct buf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		b->s = realloc(b->s, b->cap);
		if (!b->s)
			abort();
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}

static int is_space(int c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void skip_space(struct xml *x)
{
	while (x->p < x->e && is_space(*x->p))
		x->p++;
}

static int starts(const struct xml *x, const char *s)
{
	size_t n = strlen(s);

	return (size_t)(x->e - x->p) >= n && !memcmp(x->p, s, n);
}

/* The position after the next s, NULL when there is none */
static const char *after(const struct xml *x, const char *s)
{
	size_t n = strlen(s);
	const char *p;

	for (p = x->p; (size_t)(x->e - p) >= n; p++)
		if (!memcmp(p, s, n))
			return p + n;
	return NULL;
}

/* A name: up to a space, '/', '>' or '=', and it does not start as a
 * number or a punctuation would. Its length, 0 for none. */
static size_t name_len(const struct xml *x)
{
	const char *p = x->p;
	unsigned char c = p < x->e ? (unsigned char)*p : 0;

	if (!(c >= 0x80 || c == '_' || c == ':' || (c >= 'a' && c <= 'z') ||
	    (c >= 'A' && c <= 'Z')))
		return 0;
	while (p < x->e && !is_space(*p) && !strchr("/>=<&\"'", *p) && *p)
		p++;
	return (size_t)(p - x->p);
}

static void put_utf8(struct buf *b, unsigned long c)
{
	char u[4];
	size_t n;

	if (c < 0x80) {
		u[0] = (char)c;
		n = 1;
	} else if (c < 0x800) {
		u[0] = (char)(0xc0 | c >> 6);
		u[1] = (char)(0x80 | (c & 0x3f));
		n = 2;
	} else if (c < 0x10000) {
		u[0] = (char)(0xe0 | c >> 12);
		u[1] = (char)(0x80 | (c >> 6 & 0x3f));
		u[2] = (char)(0x80 | (c & 0x3f));
		n = 3;
	} else {
		u[0] = (char)(0xf0 | c >> 18);
		u[1] = (char)(0x80 | (c >> 12 & 0x3f));
		u[2] = (char)(0x80 | (c >> 6 & 0x3f));
		u[3] = (char)(0x80 | (c & 0x3f));
		n = 4;
	}
	put(b, u, n);
}

/* The reference at s ('&'), up to e: its text goes to b. The position
 * after its ';', NULL when it is not one XML knows without a DTD. */
static const char *reference(struct buf *b, const char *s, const char *e)
{
	static const struct { const char *name; char c; } known[] = {
		{ "lt;", '<' }, { "gt;", '>' }, { "amp;", '&' },
		{ "quot;", '"' }, { "apos;", '\'' } };
	size_t i, n;

	s++;
	if (s < e && *s == '#') {
		unsigned long c = 0;
		int hex = s + 1 < e && s[1] == 'x', digits = 0;

		for (s += 1 + hex; s < e && *s != ';'; s++, digits++) {
			int d = *s >= '0' && *s <= '9' ? *s - '0' :
				hex && *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 :
				hex && *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 :
				-1;

			if (d < 0 || c > 0x10ffff)
				return NULL;
			c = c * (hex ? 16 : 10) + (unsigned long)d;
		}
		/* XML's Char: no control but tab and newlines, no
		 * surrogate, nothing past Unicode */
		if (s == e || !digits || c > 0x10ffff ||
		    (c < 0x20 && c != 9 && c != 10 && c != 13) ||
		    (c >= 0xd800 && c <= 0xdfff) || c == 0xfffe || c == 0xffff)
			return NULL;
		put_utf8(b, c);
		return s + 1;
	}
	for (i = 0; i < sizeof(known) / sizeof(*known); i++) {
		n = strlen(known[i].name);
		if ((size_t)(e - s) >= n && !memcmp(s, known[i].name, n)) {
			put(b, &known[i].c, 1);
			return s + n;
		}
	}
	return NULL;
}

/* Character data from s to e into b: references replaced, a line end
 * is one newline; in an attribute's value (attr) white space is a
 * space. -1 for a reference XML does not know. */
static int chars(struct xml *x, struct buf *b, const char *s, const char *e,
	int attr)
{
	const char *q;

	while (s < e) {
		for (q = s; q < e && *q != '&' && *q != '\r' &&
		     !(attr && (*q == '\n' || *q == '\t')); q++)
			;
		put(b, s, (size_t)(q - s));
		s = q;
		if (s == e)
			break;
		if (*s == '&') {
			s = reference(b, s, e);
			if (!s) {
				x->err = "unknown entity or bad character "
					"reference";
				return -1;
			}
			continue;
		}
		if (*s == '\r' && s + 1 < e && s[1] == '\n')
			s++;
		put(b, attr ? " " : "\n", 1);
		s++;
	}
	return 0;
}

static void flush_text(struct xml *x)
{
	if (x->text.len)
		soie_node_append(x->cur, soie_text_new(x->doc, x->text.s,
			x->text.len));
	x->text.len = 0;
}

static void free_attrs(struct xml *x)
{
	size_t i;

	for (i = 0; i < x->nattrs; i++) {
		free(x->attrs[i].name);
		free(x->attrs[i].value);
	}
	x->nattrs = 0;
}

static char *dup_n(const char *s, size_t n)
{
	char *d = malloc(n + 1);

	if (!d)
		abort();
	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

/*
 * The namespace of the element being opened, from its prefix (len
 * bytes, 0 for none): the nearest xmlns declaration, its own
 * attributes first, then its ancestors'. The DOM knows HTML, SVG and
 * MathML; an element of any other vocabulary, or of none, has no
 * namespace and keeps its name as written, prefix included.
 */
static soie_ns namespace_of(const struct xml *x, const char *prefix,
	size_t len)
{
	char key[80] = "xmlns";
	const char *uri = NULL;
	const soie_node *n;
	size_t i;

	if (len > sizeof(key) - 7)
		return SOIE_NS_NONE;
	if (len) {
		key[5] = ':';
		memcpy(key + 6, prefix, len);
		key[6 + len] = '\0';
	}
	for (i = 0; i < x->nattrs && !uri; i++)
		if (!strcmp(x->attrs[i].name, key))
			uri = x->attrs[i].value;
	for (n = x->cur; n && !uri && soie_node_get_type(n) == SOIE_ELEMENT;
	     n = soie_node_parent(n))
		uri = soie_element_get_attr(n, key);
	if (!uri)
		return SOIE_NS_NONE;
	if (!strcmp(uri, "http://www.w3.org/1999/xhtml"))
		return SOIE_NS_HTML;
	if (!strcmp(uri, "http://www.w3.org/2000/svg"))
		return SOIE_NS_SVG;
	if (!strcmp(uri, "http://www.w3.org/1998/Math/MathML"))
		return SOIE_NS_MATHML;
	return SOIE_NS_NONE;
}

/* The attributes of a start tag, up to its '>' or '/>' */
static int attributes(struct xml *x)
{
	struct buf v = { NULL, 0, 0 };
	const char *name;
	size_t n, i;
	char quote;

	for (;;) {
		skip_space(x);
		if (x->p == x->e) {
			x->err = "unfinished tag";
			return -1;
		}
		if (*x->p == '>' || *x->p == '/')
			return 0;
		n = name_len(x);
		if (!n) {
			x->err = "bad attribute name";
			return -1;
		}
		name = x->p;
		x->p += n;
		skip_space(x);
		if (x->p == x->e || *x->p != '=') {
			x->err = "attribute without a value";
			return -1;
		}
		x->p++;
		skip_space(x);
		if (x->p == x->e || (*x->p != '"' && *x->p != '\'')) {
			x->err = "attribute value without quotes";
			return -1;
		}
		quote = *x->p++;
		for (i = 0; x->p + i < x->e && x->p[i] != quote; i++)
			if (x->p[i] == '<') {
				x->err = "'<' in an attribute value";
				return -1;
			}
		if (x->p + i == x->e) {
			x->err = "unfinished attribute value";
			return -1;
		}
		put(&v, "", 0);	/* an empty value is still a string */
		if (chars(x, &v, x->p, x->p + i, 1)) {
			free(v.s);
			return -1;
		}
		x->p += i + 1;
		for (i = 0; i < x->nattrs; i++)
			if (strlen(x->attrs[i].name) == n &&
			    !memcmp(x->attrs[i].name, name, n)) {
				free(v.s);
				x->err = "attribute given twice";
				return -1;
			}
		x->attrs = realloc(x->attrs, (x->nattrs + 1) *
			sizeof(*x->attrs));
		if (!x->attrs)
			abort();
		x->attrs[x->nattrs].name = dup_n(name, n);
		x->attrs[x->nattrs++].value = v.s;
		v.s = NULL;
		v.len = v.cap = 0;
	}
}

/* A start tag, x->p after its '<' */
static int start_tag(struct xml *x)
{
	const char *name = x->p, *colon;
	size_t len = name_len(x), i;
	soie_node *el;
	soie_ns ns;
	char *nm;
	int empty;

	if (!len) {
		x->err = "bad element name";
		return -1;
	}
	if (x->cur == x->doc && x->root) {
		x->err = "more than one root element";
		return -1;
	}
	x->p += len;
	if (attributes(x))
		return -1;
	empty = *x->p == '/';
	x->p += empty;
	if (x->p == x->e || *x->p != '>') {
		x->err = "unfinished tag";
		return -1;
	}
	x->p++;
	colon = memchr(name, ':', len);
	ns = namespace_of(x, name, colon ? (size_t)(colon - name) : 0);
	if (ns != SOIE_NS_NONE && colon)
		nm = dup_n(colon + 1, len - (size_t)(colon + 1 - name));
	else
		nm = dup_n(name, len);
	el = soie_element_new(x->doc, ns, nm);
	free(nm);
	for (i = 0; i < x->nattrs; i++)
		soie_element_set_attr(el, x->attrs[i].name, x->attrs[i].value);
	free_attrs(x);
	flush_text(x);
	soie_node_append(x->cur, el);
	x->root = 1;
	if (empty)
		return 0;
	if (x->depth == MAX_DEPTH) {
		x->err = "elements nested too deep";
		return -1;
	}
	x->open[x->depth].s = name;
	x->open[x->depth++].len = len;
	x->cur = el;
	return 0;
}

/* An end tag, x->p after its "</" */
static int end_tag(struct xml *x)
{
	size_t len = name_len(x);

	if (!x->depth || len != x->open[x->depth - 1].len ||
	    memcmp(x->p, x->open[x->depth - 1].s, len)) {
		x->err = "end tag that closes no open element";
		return -1;
	}
	x->p += len;
	skip_space(x);
	if (x->p == x->e || *x->p != '>') {
		x->err = "unfinished tag";
		return -1;
	}
	x->p++;
	flush_text(x);
	x->depth--;
	x->cur = soie_node_parent(x->cur);
	return 0;
}

/* <!DOCTYPE ...>: skipped, with its internal subset between brackets
 * and the quoted strings that may hold a '>' */
static int doctype(struct xml *x)
{
	int depth = 0;
	char quote = 0;

	if (x->root || x->cur != x->doc) {
		x->err = "DOCTYPE after the root element";
		return -1;
	}
	for (; x->p < x->e; x->p++) {
		if (quote) {
			if (*x->p == quote)
				quote = 0;
		} else if (*x->p == '"' || *x->p == '\'') {
			quote = *x->p;
		} else if (*x->p == '[') {
			depth++;
		} else if (*x->p == ']') {
			depth--;
		} else if (*x->p == '>' && depth <= 0) {
			x->p++;
			return 0;
		}
	}
	x->err = "unfinished DOCTYPE";
	return -1;
}

static int markup(struct xml *x)
{
	const char *end;

	if (starts(x, "<!--")) {
		x->p += 4;
		end = after(x, "-->");
		if (!end) {
			x->err = "unfinished comment";
			return -1;
		}
		flush_text(x);
		soie_node_append(x->cur, soie_comment_new(x->doc, x->p,
			(size_t)(end - 3 - x->p)));
		x->p = end;
		return 0;
	}
	if (starts(x, "<![CDATA[")) {
		x->p += 9;
		end = after(x, "]]>");
		if (!end || x->cur == x->doc) {
			x->err = end ? "text outside the root element" :
				"unfinished CDATA section";
			return -1;
		}
		put(&x->text, x->p, (size_t)(end - 3 - x->p));
		x->p = end;
		return 0;
	}
	if (starts(x, "<?")) {
		end = after(x, "?>");
		if (!end) {
			x->err = "unfinished processing instruction";
			return -1;
		}
		x->p = end;
		return 0;
	}
	if (starts(x, "<!DOCTYPE")) {
		x->p += 9;
		return doctype(x);
	}
	if (starts(x, "</")) {
		x->p += 2;
		return end_tag(x);
	}
	x->p++;
	return start_tag(x);
}

soie_node *soie_xml_parse(const char *buf, size_t len, const char **err,
	size_t *line)
{
	struct xml *x = calloc(1, sizeof(*x));
	soie_node *doc;
	const char *q;

	if (!x)
		abort();
	if (len >= 3 && !memcmp(buf, "\xef\xbb\xbf", 3)) {
		buf += 3;
		len -= 3;
	}
	x->p = buf;
	x->e = buf + len;
	x->doc = x->cur = soie_document_new();
	while (x->p < x->e && !x->err) {
		if (*x->p == '<') {
			markup(x);
			continue;
		}
		q = memchr(x->p, '<', (size_t)(x->e - x->p));
		if (!q)
			q = x->e;
		if (x->cur != x->doc) {
			chars(x, &x->text, x->p, q, 0);
		} else {
			const char *s;

			for (s = x->p; s < q && is_space(*s); s++)
				;
			if (s < q)
				x->err = "text outside the root element";
		}
		if (!x->err)
			x->p = q;
	}
	if (!x->err && x->depth)
		x->err = "element left open";
	if (!x->err && !x->root)
		x->err = "no root element";
	doc = x->doc;
	if (x->err) {
		if (err)
			*err = x->err;
		if (line)
			for (*line = 1, q = buf; q < x->p; q++)
				*line += *q == '\n';
		soie_node_free(doc);
		doc = NULL;
	}
	free_attrs(x);
	free(x->attrs);
	free(x->text.s);
	free(x);
	return doc;
}
