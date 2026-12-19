/*
 * Unit tests for the public API: DOM mutation, charsets, entities;
 * and of one internal: div255().
 *
 * Copyright (C) 2026 Christophe Lincoln <pankso@slitaz.org>
 * Written with the assistance of Claude (Anthropic) and Opencode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <soie/soie.h>
#include "paint.h"		/* div255() */

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
			#cond); \
		failures++; \
	} \
} while (0)

/* Dump of a parse. */
static char *parse_dump(const char *html, size_t len, const char *charset)
{
	soie_html_options opts = { NULL, 0 };
	soie_node *doc;
	char *d;

	opts.charset = charset;
	doc = soie_html_parse(html, len, &opts);
	d = soie_node_dump(doc, NULL);
	soie_node_free(doc);
	return d;
}

/* The first text node in document order. */
static const char *first_text(soie_node *n)
{
	soie_node *c;
	const char *s;

	if (soie_node_get_type(n) == SOIE_TEXT)
		return soie_node_data(n, NULL);
	for (c = soie_node_first_child(n); c; c = soie_node_next_sibling(c))
		if ((s = first_text(c)))
			return s;
	return NULL;
}

static int text_is(const char *html, size_t len, const char *charset,
	const char *expect, const char *expect_charset)
{
	soie_html_options opts = { NULL, 0 };
	soie_node *doc;
	const char *t;
	int ok;

	opts.charset = charset;
	doc = soie_html_parse(html, len, &opts);
	t = first_text(doc);
	ok = t && !strcmp(t, expect) &&
		!strcmp(soie_document_charset(doc), expect_charset);
	if (!ok)
		printf("  got \"%s\" in %s\n", t ? t : "(null)",
			soie_document_charset(doc));
	soie_node_free(doc);
	return ok;
}

#define TEXT_IS(s, cs, e, ecs) text_is(s, sizeof(s) - 1, cs, e, ecs)

static void test_dom(void)
{
	soie_node *doc = soie_document_new();
	soie_node *html = soie_element_new(doc, SOIE_NS_HTML, "html");
	soie_node *body = soie_element_new(doc, SOIE_NS_HTML, "body");
	soie_node *a = soie_element_new(doc, SOIE_NS_HTML, "a");
	soie_node *t = soie_text_new(doc, "hello", 5);
	soie_node *other = soie_document_new();
	soie_node *alien = soie_element_new(other, SOIE_NS_HTML, "p");
	char *d;

	CHECK(soie_node_append(doc, html) == 0);
	CHECK(soie_node_append(html, body) == 0);
	CHECK(soie_node_append(body, t) == 0);
	CHECK(soie_node_insert_before(body, a, t) == 0);
	CHECK(soie_node_first_child(body) == a);
	CHECK(soie_node_next_sibling(a) == t);
	CHECK(soie_node_parent(t) == body);
	CHECK(soie_document_element(doc) == html);
	/* before itself: it stays where it is */
	CHECK(soie_node_insert_before(body, a, a) == 0);
	CHECK(soie_node_first_child(body) == a);
	CHECK(soie_node_next_sibling(a) == t);
	CHECK(soie_node_insert_before(body, t, t) == 0);
	CHECK(soie_node_last_child(body) == t);
	CHECK(soie_node_prev_sibling(t) == a);

	/* hierarchy errors */
	CHECK(soie_node_append(t, a) == -1);
	CHECK(soie_node_append(body, html) == -1);
	CHECK(soie_node_append(body, alien) == -1);
	CHECK(soie_node_insert_before(html, a, t) == -1);

	/* attributes */
	CHECK(soie_element_set_attr(a, "href", "/x") == 0);
	CHECK(soie_element_set_attr(a, "id", "l") == 0);
	CHECK(soie_element_set_attr(a, "href", "/y") == 0);
	CHECK(soie_element_attr_count(a) == 2);
	CHECK(!strcmp(soie_element_get_attr(a, "href"), "/y"));
	CHECK(soie_element_remove_attr(a, "href") == 0);
	CHECK(soie_element_remove_attr(a, "href") == -1);
	CHECK(soie_element_get_attr(a, "href") == NULL);
	CHECK(!strcmp(soie_element_attr_name(a, 0), "id"));

	/* moving and text */
	CHECK(soie_node_append(body, a) == 0);
	CHECK(soie_node_last_child(body) == a);
	CHECK(soie_node_set_data(t, "bye", 3) == 0);
	d = soie_node_dump(doc, NULL);
	CHECK(!strcmp(d, "| <html>\n|   <body>\n|     \"bye\"\n"
		"|     <a>\n|       id=\"l\"\n"));
	free(d);

	/* remove, then free the detached node ourselves */
	soie_node_remove(a);
	CHECK(soie_node_parent(a) == NULL);
	CHECK(soie_node_last_child(body) == t);
	soie_node_free(a);

	/* fragments move their children */
	{
		soie_node *f = soie_document_fragment_new(doc);
		soie_node *x = soie_element_new(doc, SOIE_NS_HTML, "i");
		soie_node *y = soie_element_new(doc, SOIE_NS_HTML, "u");

		soie_node_append(f, x);
		soie_node_append(f, y);
		CHECK(soie_node_append(body, f) == 0);
		CHECK(soie_node_first_child(f) == NULL);
		CHECK(soie_node_last_child(body) == y);
		soie_node_free(f);
	}
	soie_node_free(doc);
	soie_node_free(alien);
	soie_node_free(other);
}

static void test_parse_api(void)
{
	soie_node *doc, *frag, *n;
	const char *html = "<!DOCTYPE html PUBLIC \"-//W3C//DTD HTML 4.01//EN\">"
		"<title>T</title><p class=a>x<svg viewbox='0 0 1 1'>";

	doc = soie_html_parse(html, strlen(html), NULL);
	CHECK(soie_document_quirks(doc) == SOIE_NO_QUIRKS);
	n = soie_node_first_child(doc);
	CHECK(soie_node_get_type(n) == SOIE_DOCTYPE);
	CHECK(!strcmp(soie_doctype_name(n), "html"));
	CHECK(!strcmp(soie_doctype_public_id(n), "-//W3C//DTD HTML 4.01//EN"));
	CHECK(!strcmp(soie_doctype_system_id(n), ""));
	n = soie_node_last_child(soie_document_element(doc));	/* body */
	n = soie_node_first_child(n);				/* p */
	CHECK(!strcmp(soie_element_get_attr(n, "class"), "a"));
	n = soie_node_last_child(n);				/* svg */
	CHECK(soie_element_ns(n) == SOIE_NS_SVG);
	CHECK(!strcmp(soie_element_attr_name(n, 0), "viewBox"));
	soie_node_free(doc);

	html = "<!DOCTYPE html PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\">";
	doc = soie_html_parse(html, strlen(html), NULL);
	CHECK(soie_document_quirks(doc) == SOIE_QUIRKS);
	soie_node_free(doc);
	doc = soie_html_parse("x", 1, NULL);
	CHECK(soie_document_quirks(doc) == SOIE_QUIRKS);
	soie_node_free(doc);

	doc = soie_document_new();
	frag = soie_html_parse_fragment(doc, SOIE_NS_HTML, "tr",
		"<td>a<td>b", 10, NULL);
	n = soie_node_first_child(frag);
	CHECK(n && !strcmp(soie_element_name(n), "td"));
	CHECK(n && soie_node_next_sibling(n) &&
		!strcmp(soie_element_name(soie_node_next_sibling(n)), "td"));
	soie_node_free(frag);
	soie_node_free(doc);

	/* template contents live in a fragment */
	doc = soie_html_parse("<template><b>x</b></template>", 29, NULL);
	n = soie_node_first_child(soie_node_first_child(
		soie_document_element(doc)));
	CHECK(n && !strcmp(soie_element_name(n), "template"));
	CHECK(n && soie_node_first_child(n) == NULL);
	CHECK(n && soie_node_get_type(soie_template_content(n)) ==
		SOIE_DOCUMENT_FRAGMENT);
	soie_node_free(doc);
}

/* Shadow roots: made, rendered, styled, freed and adopted with their
 * host, never cloned nor serialized */
static void test_shadow(void)
{
	static const char html[] = "<style>p{color:red}</style>"
		"<div id=h><b>light</b><i slot=x>named</i></div>";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	soie_node *other = soie_document_new();
	soie_node *h, *r, *r2, *p, *c;
	char *s, *v;

	h = soie_node_last_child(soie_node_last_child(
		soie_document_element(doc)));
	CHECK(h && !strcmp(soie_element_name(h), "div"));
	r = soie_attach_shadow(h, 1);
	CHECK(r && soie_node_get_type(r) == SOIE_DOCUMENT_FRAGMENT);
	CHECK(soie_attach_shadow(h, 0) == NULL);
	CHECK(soie_attach_shadow(r, 1) == NULL);
	CHECK(soie_shadow_root(h) == r && soie_shadow_host(r) == h);
	CHECK(soie_shadow_open(r) && soie_shadow_host(h) == NULL);
	CHECK(soie_node_parent(r) == NULL);
	p = soie_element_new(doc, SOIE_NS_HTML, "p");
	CHECK(soie_node_append(r, p) == 0);
	CHECK(soie_node_append(p, soie_element_new(doc, SOIE_NS_HTML,
		"slot")) == 0);
	/* a host in its own shadow tree: a cycle */
	CHECK(soie_node_append(p, h) == -1);
	CHECK(soie_node_append(p, soie_document_element(doc)) == -1);
	soie_shadow_css(r, "p { color: blue } ::slotted(b) { color: green }");
	CHECK(soie_style_document(doc, NULL) == 0);
	v = soie_computed_value(p, NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 255)"));
	free(v);
	v = soie_computed_value(soie_node_first_child(h), NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 128, 0)"));
	free(v);
	/* a second root with the same adopted text shares its rules */
	c = soie_element_new(doc, SOIE_NS_HTML, "x-b");
	CHECK(soie_node_append(soie_node_parent(h), c) == 0);
	r2 = soie_attach_shadow(c, 0);
	CHECK(soie_node_append(r2, soie_element_new(doc, SOIE_NS_HTML,
		"p")) == 0);
	soie_shadow_css(r2, "p { color: blue } ::slotted(b) { color: green }");
	CHECK(soie_style_document(doc, NULL) == 0);
	v = soie_computed_value(soie_node_first_child(r2), NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 255)"));
	free(v);
	soie_shadow_css(r2, NULL);
	CHECK(soie_style_document(doc, NULL) == 0);
	v = soie_computed_value(soie_node_first_child(r2), NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 0)"));
	free(v);
	v = soie_computed_value(p, NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 255)"));
	free(v);
	soie_shadow_css(r2, "p { color: blue } ::slotted(b) { color: green }");
	CHECK(soie_layout_document(doc, 300, 200) == 0);
	s = soie_layout_dump(doc, NULL);
	CHECK(s && strstr(s, "block <p>") && strstr(s, "\"light\"") &&
		!strstr(s, "named"));
	free(s);
	s = soie_node_serialize(h, 1, NULL);
	CHECK(s && !strcmp(s, "<div id=\"h\"><b>light</b><i slot=\"x\">"
		"named</i></div>"));
	free(s);
	c = soie_node_clone(h, 1);
	CHECK(c && soie_shadow_root(c) == NULL);
	soie_node_free(c);
	/* adopted with its host, not alone */
	CHECK(soie_node_adopt(other, r) == -1);
	CHECK(soie_node_adopt(other, h) == 0);
	CHECK(soie_node_document(r) == other &&
		soie_node_document(p) == other);
	/* its adopted text with it, the other root's left */
	CHECK(soie_node_append(other, h) == 0);
	CHECK(soie_style_document(other, NULL) == 0);
	v = soie_computed_value(p, NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 255)"));
	free(v);
	CHECK(soie_style_document(doc, NULL) == 0);
	v = soie_computed_value(soie_node_first_child(r2), NULL, "color");
	CHECK(v && !strcmp(v, "rgb(0, 0, 255)"));
	free(v);
	/* a root alone is not freed: its host's boxes would keep it */
	soie_node_free(r);
	CHECK(soie_shadow_root(h) == r && soie_node_first_child(r) == p);
	soie_node_free(doc);
	/* freed with its host, the host with its document */
	c = soie_element_new(other, SOIE_NS_HTML, "span");
	CHECK(soie_attach_shadow(c, 0) != NULL);
	soie_node_free(c);
	/* DOM's hosts only: a <details> would show its summary */
	c = soie_element_new(other, SOIE_NS_HTML, "details");
	CHECK(soie_attach_shadow(c, 1) == NULL);
	soie_node_free(c);
	c = soie_element_new(other, SOIE_NS_SVG, "g");
	CHECK(soie_attach_shadow(c, 1) == NULL);
	soie_node_free(c);
	soie_node_free(other);
}

/* A declarative shadow root is a script's to take over, once */
static void test_shadow_claim(void)
{
	static const char html[] = "<x-a><template shadowrootmode=open>"
		"<p>ssr</p></template></x-a><x-b></x-b>";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	soie_node *b = soie_node_last_child(soie_node_last_child(
		soie_document_element(doc)));
	soie_node *a = soie_node_prev_sibling(b), *r;

	CHECK(a && (r = soie_shadow_root(a)) != NULL);
	CHECK(soie_shadow_claim(r) == 1 && soie_shadow_claim(r) == 0);
	CHECK(soie_shadow_claim(a) == 0);
	CHECK((r = soie_attach_shadow(b, 1)) && soie_shadow_claim(r) == 0);
	soie_node_free(doc);
}

static void test_charsets(void)
{
	/* BOM wins over everything */
	CHECK(TEXT_IS("\xef\xbb\xbf\xc3\xa9", "iso-8859-1",
		"\xc3\xa9", "UTF-8"));
	CHECK(TEXT_IS("\xff\xfe\xe9\x00\x3d\xd8\x00\xde", NULL,
		"\xc3\xa9\xf0\x9f\x98\x80", "UTF-16LE"));
	CHECK(TEXT_IS("\xfe\xff\x00\xe9", NULL, "\xc3\xa9", "UTF-16BE"));
	/* transport charset */
	CHECK(TEXT_IS("\xe9\x80", "latin1", "\xc3\xa9\xe2\x82\xac",
		"windows-1252"));
	CHECK(TEXT_IS("\xa4", "ISO-8859-15", "\xe2\x82\xac", "ISO-8859-15"));
	CHECK(TEXT_IS("\xb1", " Latin2 ", "\xc4\x85", "ISO-8859-2"));
	/* meta prescan */
	CHECK(TEXT_IS("<meta charset=\"windows-1252\">\xe9", NULL,
		"\xc3\xa9", "windows-1252"));
	CHECK(TEXT_IS("<!-- <meta charset=latin2> --><meta http-equiv="
		"Content-Type content='text/html; charset=iso-8859-15'>\xa4", NULL, "\xe2\x82\xac", "ISO-8859-15"));
	/* content charset without http-equiv is ignored */
	CHECK(TEXT_IS("<meta content='text/html; charset=latin2'>\xc3\xa9",
		NULL, "\xc3\xa9", "UTF-8"));
	/* meta utf-16 means utf-8 */
	CHECK(TEXT_IS("<meta charset=utf-16>\xc3\xa9", NULL,
		"\xc3\xa9", "UTF-8"));
	/* no declaration: valid UTF-8 or windows-1252 */
	CHECK(TEXT_IS("caf\xc3\xa9", NULL, "caf\xc3\xa9", "UTF-8"));
	CHECK(TEXT_IS("caf\xe9", NULL, "caf\xc3\xa9", "windows-1252"));
	/* invalid UTF-8: one U+FFFD per maximal subpart */
	CHECK(TEXT_IS("a\xe2\x82z\xc0\xafz\xed\xa0\x80", "utf-8",
		"a\xef\xbf\xbdz\xef\xbf\xbd\xef\xbf\xbdz"
		"\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", "UTF-8"));
	/* newlines */
	CHECK(TEXT_IS("a\r\nb\rc", NULL, "a\nb\nc", "UTF-8"));
}

static void test_entities(void)
{
	CHECK(TEXT_IS("&amp;&lt&notin;&notit;&#x1F600;&#128;&#0;&fjlig;",
		NULL, "&<\xe2\x88\x89\xc2\xacit;\xf0\x9f\x98\x80"
		"\xe2\x82\xac\xef\xbf\xbd" "fj", "UTF-8"));
	{
		static const char a[] = "<a href='?a=1&copy=2&amp;b=&copy'>";
		char *d = parse_dump(a, sizeof(a) - 1, NULL);

		CHECK(strstr(d, "href=\"?a=1&copy=2&b=\xc2\xa9\"") != NULL);
		free(d);
	}
}

static void test_url(void)
{
	/* RFC 3986 5.4, plus the WHATWG tolerances */
	static const char *const cases[][2] = {
		{ "g", "http://a/b/c/g" }, { "./g", "http://a/b/c/g" },
		{ "g/", "http://a/b/c/g/" }, { "/g", "http://a/g" },
		{ "//g", "http://g" }, { "?y", "http://a/b/c/d;p?y" },
		{ "g?y", "http://a/b/c/g?y" }, { "#s", "http://a/b/c/d;p?q#s" },
		{ "g#s", "http://a/b/c/g#s" }, { "../g", "http://a/b/g" },
		{ "../..", "http://a/" }, { "../../g", "http://a/g" },
		{ "../../../g", "http://a/g" }, { "", "http://a/b/c/d;p?q" },
		{ ".", "http://a/b/c/" }, { "..", "http://a/b/" },
		{ "g;x=1/../y", "http://a/b/c/y" }, { "http:g", "http://a/b/c/g" },
		{ "https:x/./y", "https:x/y" }, { " \tg\n ", "http://a/b/c/g" },
		{ "\\g", "http://a/g" }, { "mailto:me@x", "mailto:me@x" },
		{ NULL, NULL }
	};
	int i;

	for (i = 0; cases[i][0]; i++) {
		char *r = soie_url_resolve("http://a/b/c/d;p?q", cases[i][0]);

		if (strcmp(r, cases[i][1]))
			printf("  url \"%s\": got %s, expected %s\n",
				cases[i][0], r, cases[i][1]);
		CHECK(!strcmp(r, cases[i][1]));
		free(r);
	}
}

/* history.pushState()'s rule: the page keeps its origin */
static void test_url_rewritable(void)
{
	static const struct {
		const char *doc, *to;
		int ok;
	} cases[] = {
		{ "https://a.org/x", "https://a.org/y?q#f", 1 },
		{ "https://a.org/x", "https://A.ORG/y", 1 },
		{ "https://a.org/x", "https://b.org/x", 0 },
		{ "https://a.org/x", "http://a.org/x", 0 },
		{ "https://a.org/x", "https://a.org:8443/x", 0 },
		{ "https://a.org/x", "about:settings", 0 },
		{ "https://a.org/x", "file:///etc/passwd", 0 },
		{ "file:///home/a.html", "file:///home/a.html#f", 1 },
		{ "file:///home/a.html", "file:///etc/passwd", 0 },
		{ "about:blank", "about:blank#f", 1 },
		{ "about:blank", "about:settings", 0 },
		{ "about:settings", "about:settings?x", 0 },
		{ NULL, NULL, 0 }
	};
	int i;

	for (i = 0; cases[i].doc; i++) {
		int r = soie_url_rewritable(cases[i].doc, cases[i].to);

		if (r != cases[i].ok)
			printf("  rewritable %s -> %s: got %d\n", cases[i].doc,
				cases[i].to, r);
		CHECK(r == cases[i].ok);
	}
}

static void test_style_api(void)
{
	soie_node *doc;
	char *v;
	static const char html[] = "<!DOCTYPE html><style>p{--x: 3px;"
		"margin-top:var(--x)}</style><p id=p>t";

	doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	CHECK(soie_style_document(doc, NULL) == 0);
	{
		soie_node *p = soie_node_first_child(soie_node_last_child(
			soie_document_element(doc)));

		v = soie_computed_value(p, NULL, "margin-top");
		CHECK(v && !strcmp(v, "3px"));
		free(v);
		v = soie_computed_value(p, NULL, "--x");
		CHECK(v && !strcmp(v, "3px"));
		free(v);
		CHECK(soie_computed_value(p, NULL, "no-such-property") == NULL);
		CHECK(soie_computed_value(p, "before", "color") == NULL);
	}
	/* a second run starts from scratch */
	CHECK(soie_style_document(doc, NULL) == 0);
	soie_node_free(doc);
}

/* Another viewport: rules kept when the media queries say the same,
 * chosen again when one changes, viewport units computed again. */
static void test_resize(void)
{
	static const char html[] = "<!DOCTYPE html><style>"
		"p{color:blue;width:50vw}"
		"@media (min-width:800px){p{color:red}}</style>"
		"<style media='(max-width:500px)'>p{margin-top:7px}</style>"
		"<p id=p>t";
	static const struct { int w; const char *color, *width, *mt; } want[] = {
		{ 1000, "rgb(255, 0, 0)", "500px", "16px" },
		{ 900, "rgb(255, 0, 0)", "450px", "16px" },
		{ 600, "rgb(0, 0, 255)", "300px", "16px" },
		{ 400, "rgb(0, 0, 255)", "200px", "7px" },
		{ 1000, "rgb(255, 0, 0)", "500px", "16px" },
	};
	soie_style_options o;
	soie_node *doc, *p;
	char *v;
	size_t i, n;
	soie_node **q;

	doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	q = soie_query(doc, "#p", 1, &n);
	p = q && n ? q[0] : NULL;
	free(q);
	CHECK(p != NULL);
	memset(&o, 0, sizeof(o));
	for (i = 0; p && i < sizeof(want) / sizeof(*want); i++) {
		o.width = want[i].w;
		o.height = 600;
		CHECK(soie_style_document(doc, &o) == 0);
		v = soie_computed_value(p, NULL, "color");
		CHECK(v && !strcmp(v, want[i].color));
		free(v);
		v = soie_computed_value(p, NULL, "width");
		CHECK(v && !strcmp(v, want[i].width));
		free(v);
		v = soie_computed_value(p, NULL, "margin-top");
		CHECK(v && !strcmp(v, want[i].mt));
		free(v);
	}
	soie_node_free(doc);
}

/* Has el's property prop the computed value want? */
static int cv_is(soie_node *el, const char *prop, const char *want)
{
	char *v = soie_computed_value(el, NULL, prop);
	int r = v && !strcmp(v, want);

	if (!r)
		fprintf(stderr, "  %s: %s, not %s\n", prop, v ? v : "(null)",
			want);
	free(v);
	return r;
}

/* :target: the element the host made the document's target, restyled
 * with what a sibling combinator reaches (FreshRSS's menus:
 * .dropdown-target:target ~ .dropdown-menu), cleared when it goes. */
static void test_target(void)
{
	static const char html[] = "<!DOCTYPE html><style>"
		".m{display:none}.t:target~.m{display:block}"
		":target{color:red}</style>"
		"<div><a class=t id=a></a><ul class=m id=ma></ul></div>"
		"<div><a class=t id=b></a><ul class=m id=mb></ul></div>";
	soie_style_options o;
	soie_node *doc, *a, *ma, *b, *mb, **q;
	size_t n;

	doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	q = soie_query(doc, "#a, #ma, #b, #mb", 0, &n);
	CHECK(q && n == 4);
	if (!q || n != 4) {
		free(q);
		soie_node_free(doc);
		return;
	}
	a = q[0], ma = q[1], b = q[2], mb = q[3];
	free(q);
	memset(&o, 0, sizeof(o));
	o.width = 800;
	o.height = 600;
	CHECK(soie_style_document(doc, &o) == 0);
	CHECK(soie_layout_document(doc, 800, 600) == 0);
	CHECK(soie_element_matches(a, ":target") == 0);
	CHECK(cv_is(ma, "display", "none"));

	soie_document_set_target(doc, a);
	CHECK(soie_document_target(doc) == a);
	CHECK(soie_element_matches(a, ":target") == 1);
	CHECK(soie_element_matches(b, ":target") == 0);
	CHECK(soie_document_update(doc) == 1);
	CHECK(cv_is(ma, "display", "block"));
	CHECK(cv_is(a, "color", "rgb(255, 0, 0)"));
	CHECK(cv_is(mb, "display", "none"));

	/* another fragment: the first menu closes */
	soie_document_set_target(doc, b);
	CHECK(soie_document_update(doc) == 1);
	CHECK(cv_is(ma, "display", "none"));
	CHECK(cv_is(mb, "display", "block"));

	/* an element of another document is not a target */
	{
		soie_node *d2 = soie_html_parse("<p id=x>", 8, NULL);
		soie_node **r = soie_query(d2, "#x", 1, &n);

		soie_document_set_target(doc, r && n ? r[0] : NULL);
		CHECK(soie_document_target(doc) == NULL);
		free(r);
		soie_node_free(d2);
	}

	/* the target freed: the document forgets it */
	soie_document_set_target(doc, b);
	soie_node_free(b);
	CHECK(soie_document_target(doc) == NULL);
	CHECK(soie_document_update(doc) == 1);
	CHECK(cv_is(mb, "display", "none"));
	soie_node_free(doc);
}

/* Content Security Policy: sources, keywords, fallbacks, policies */
static void test_csp(void)
{
	static const char *const h256[] = { "sha256-AbC+/=", NULL };
	soie_node *doc = soie_html_parse("<p>", 3, NULL);
	const char *d;
	soie_node *d2;

#define URL(w, u, nonce, parser) soie_csp_allows(doc, w, u, nonce, NULL, \
	parser, &d)
	CHECK(!soie_document_has_csp(doc));
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://evil.org/x.js", NULL, 1));
	CHECK(soie_csp_allows(doc, SOIE_CSP_EVAL, NULL, NULL, NULL, 0, &d));

	soie_document_csp_headers(doc, "https://a.org/p/page.html",
		"content-type: text/html\r\n"
		"content-security-policy: default-src 'self'; script-src "
		"'self' https://cdn.org/lib/ *.b.org:8080 data: 'nonce-n1'"
		"\r\nx: y\r\n");
	CHECK(soie_document_has_csp(doc));
	/* 'self', an upgrade, not another port */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://a.org/x.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://a.org:444/x.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://evil.org/x.js", NULL, 1));
	CHECK(d && !strcmp(d, "script-src"));
	/* a path prefix */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://cdn.org/lib/a/b.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://cdn.org/other.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "http://cdn.org/lib/a.js?x", NULL, 1));
	/* wildcard host, its port; not the bare domain */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://x.b.org:8080/s.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://x.b.org/s.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://b.org:8080/s.js", NULL, 1));
	/* a scheme; blob: is not 'self' */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "data:text/javascript,1", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "blob:https://a.org/1-2", NULL, 1));
	/* a nonce lets any URL in, and blocks unsafe inline */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://evil.org/x.js", "n1", 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://evil.org/x.js", "n2", 1));
	CHECK(soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, "n1", NULL, 1,
		&d));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, NULL, NULL, 1,
		&d));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_SCRIPT_ATTR, NULL, "n1", NULL, 0,
		&d));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_EVAL, NULL, NULL, NULL, 0, &d));
	/* worker-src falls back to script-src */
	CHECK(URL(SOIE_CSP_WORKER, "https://a.org/w.js", NULL, 0));
	CHECK(!URL(SOIE_CSP_WORKER, "https://evil.org/w.js", NULL, 0));
	soie_node_free(doc);

	/* 'unsafe-inline' and 'unsafe-eval'; a second policy must agree */
	doc = soie_html_parse("<p>", 3, NULL);
	soie_document_add_csp(doc, "http://a.org/", "script-src "
		"'unsafe-inline' 'unsafe-eval' *, object-src 'none'", 0);
	CHECK(soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, NULL, NULL, 1,
		&d));
	CHECK(soie_csp_allows(doc, SOIE_CSP_SCRIPT_ATTR, NULL, NULL, NULL, 0,
		&d));
	CHECK(soie_csp_allows(doc, SOIE_CSP_EVAL, NULL, NULL, NULL, 0, &d));
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://any.org/x.js", NULL, 1));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "data:,1", NULL, 1));
	soie_document_add_csp(doc, "http://a.org/", "script-src 'self' "
		"'sha256-AbC-_' 'strict-dynamic'; script-src https://x", 1);
	CHECK(soie_csp_hashes(doc, SOIE_CSP_SCRIPT_ELEM) == SOIE_CSP_SHA256);
	/* the hash, base64url against base64; 'unsafe-inline' off */
	CHECK(soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, NULL, h256, 1,
		&d));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, NULL, NULL, 1,
		&d));
	/* an attribute's hash needs 'unsafe-hashes' */
	CHECK(!soie_csp_allows(doc, SOIE_CSP_SCRIPT_ATTR, NULL, NULL, h256, 0,
		&d));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_EVAL, NULL, NULL, NULL, 0, &d));
	/* 'strict-dynamic': what a script made, not the parser's */
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://any.org/x.js", NULL, 0));
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "http://a.org/x.js", NULL, 1));
	soie_node_free(doc);

	/* 'none', no directive for scripts, names in capitals */
	doc = soie_html_parse("<p>", 3, NULL);
	soie_document_add_csp(doc, "https://a.org/", "img-src 'none'", 0);
	CHECK(URL(SOIE_CSP_SCRIPT_ELEM, "https://evil.org/x.js", NULL, 1));
	soie_document_add_csp(doc, "https://a.org/", "Script-Src 'NONE'", 0);
	CHECK(!URL(SOIE_CSP_SCRIPT_ELEM, "https://a.org/x.js", NULL, 1));
	CHECK(!soie_csp_allows(doc, SOIE_CSP_SCRIPT_ELEM, NULL, NULL, NULL, 1,
		&d));
	soie_node_free(doc);
	/* a document's policies go with it */
	d2 = soie_html_parse("<p>", 3, NULL);
	CHECK(!soie_document_has_csp(d2));
	soie_node_free(d2);
#undef URL
}

/* A resize skips the cascade when no computed value has viewport
 * units; units met later, by a restyle of what a script changed, count
 * as well. */
static void test_resize_late_vw(void)
{
	static const char html[] = "<!DOCTYPE html><style>"
		"p{width:200px}.v{width:calc(10px + 10vw)}</style><p id=p>t";
	soie_style_options o;
	soie_node *doc, *p;
	char *v;
	size_t n;
	soie_node **q;

	doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	q = soie_query(doc, "#p", 1, &n);
	p = q && n ? q[0] : NULL;
	free(q);
	CHECK(p != NULL);
	if (!p)
		return;
	memset(&o, 0, sizeof(o));
	o.width = 1000;
	o.height = 600;
	CHECK(soie_style_document(doc, &o) == 0);
	soie_element_set_attr(p, "class", "v");
	CHECK(soie_style_document(doc, &o) == 0);
	v = soie_computed_value(p, NULL, "width");
	CHECK(v && !strcmp(v, "110px"));
	free(v);
	o.width = 500;
	CHECK(soie_style_document(doc, &o) == 0);
	v = soie_computed_value(p, NULL, "width");
	CHECK(v && !strcmp(v, "60px"));
	free(v);
	soie_node_free(doc);
}

/* Invalid calc()s with a tree inside (min() of a percentage cannot
 * fold): parsing them failed freeing the tree twice (YouTube's CSS). */
static void test_bad_calc(void)
{
	static const char html[] = "<!DOCTYPE html><style>p{"
		"width:calc(min(1px, 2%) + );"
		"width:calc(min(1px, 2%) +3px);"
		"width:calc(max(1px, 2%) 4px);"
		"width:calc((min(1px, 2%)) 4px);"
		"width:calc(min(1px, 2%) * min(3%, 4px));"
		"width:clamp(1px, calc(min(1px, 2%) + ), 3px);"
		"height:calc(min(10px, 20%))}</style><p id=p>t";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);

	CHECK(soie_style_document(doc, NULL) == 0);
	soie_node_free(doc);
}

/* What script engines use: queries, serialization, clones, updates. */
static void test_script_api(void)
{
	static const char html[] = "<!DOCTYPE html><style>.w{width:50px}"
		"</style><div id=a class=x><p>1</p><p class=x>2 &amp; "
		"<br>&nbsp;</p><template><i>t</i></template></div>";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	soie_node *a, *c, **v;
	size_t n;
	char *s;
	float x, y, w, h;
	unsigned long gen;
	soie_style_options so;

	v = soie_query(doc, ".x", 0, &n);
	CHECK(v && n == 2 && !v[2]);
	a = v ? v[0] : NULL;
	free(v);
	CHECK(a && !strcmp(soie_element_get_attr(a, "id"), "a"));
	v = soie_query(doc, "p", 1, &n);
	CHECK(v && n == 1);
	free(v);
	CHECK(soie_query(doc, "p[", 0, &n) == NULL);
	CHECK(soie_element_matches(a, "body > div.x") == 1);
	CHECK(soie_element_matches(a, "p") == 0);
	CHECK(soie_element_matches(a, "!!") == -1);

	s = soie_node_serialize(a, 0, NULL);
	CHECK(!strcmp(s, "<p>1</p><p class=\"x\">2 &amp; <br>&nbsp;</p>"
		"<template><i>t</i></template>"));
	free(s);
	c = soie_node_clone(a, 1);
	s = soie_node_serialize(c, 1, NULL);
	CHECK(!strncmp(s, "<div id=\"a\" class=\"x\"><p>1</p>", 30));
	CHECK(strstr(s, "<template><i>t</i></template></div>") != NULL);
	free(s);
	CHECK(soie_node_parent(c) == NULL);
	soie_node_remove(a);	/* detached: still the document's */

	/* restyle and relayout after a change */
	soie_node_append(soie_node_last_child(soie_document_element(doc)), a);
	memset(&so, 0, sizeof(so));
	so.width = 300;
	so.height = 200;
	CHECK(soie_style_document(doc, &so) == 0);
	CHECK(soie_layout_document(doc, 300, 200) == 0);
	CHECK(soie_document_update(doc) == 0);
	CHECK(!soie_element_rect(a, &x, &y, &w, &h) && w == 284);
	gen = soie_document_generation(doc);
	soie_element_set_attr(a, "class", "w");
	CHECK(soie_document_generation(doc) != gen);
	CHECK(soie_document_update(doc) == 1);
	CHECK(!soie_element_rect(a, &x, &y, &w, &h) && w == 50);
	CHECK(soie_media_matches(doc, "(max-width: 400px)") == 1);
	CHECK(soie_media_matches(doc, "print") == 0);

	/* a new style sheet: the update must keep the options it had */
	{
		soie_node *st = soie_element_new(doc, SOIE_NS_HTML, "style");
		const char css[] = ".w{width:70px}";

		soie_node_append(st, soie_text_new(doc, css, sizeof(css) - 1));
		soie_node_append(soie_document_element(doc), st);
	}
	CHECK(soie_document_update(doc) == 1);
	CHECK(!soie_element_rect(a, &x, &y, &w, &h) && w == 70);
	CHECK(soie_media_matches(doc, "(max-width: 400px)") == 1);
	soie_node_free(doc);
}

static void test_select(void)
{
	static const char html[] = "<style>body{margin:0;font:16px/20px x}"
		"p{margin:0}</style><p>hello world</p>"
		"<p>second line<br>third</p><ul><li>item</ul>";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	soie_style_options so;
	float r[8];
	char *t;
	/* 8 px a character, 20 px a line */
	const float in[] = { 17, 10, 35, 10 }, word[] = { 50, 10, 50, 10 },
		para[] = { 5, 30, 5, 30 }, across[] = { 16, 50, 48, 10 },
		none[] = { 17, 10, 17, 10 }, below[] = { 5, 1000, 5, 1000 };

	memset(&so, 0, sizeof(so));
	so.width = 400;
	so.height = 300;
	CHECK(soie_style_document(doc, &so) == 0);
	CHECK(soie_layout_document(doc, 400, 300) == 0);
	CHECK(soie_select(doc, in, SOIE_SELECT_CHAR, r, 2) == 1 &&
		r[0] == 16 && r[2] == 16);
	t = soie_select_text(doc, in, SOIE_SELECT_CHAR);
	CHECK(t && !strcmp(t, "ll"));
	free(t);
	t = soie_select_text(doc, word, SOIE_SELECT_WORD);
	CHECK(t && !strcmp(t, "world"));
	free(t);
	t = soie_select_text(doc, para, SOIE_SELECT_BLOCK);
	CHECK(t && !strcmp(t, "second line\nthird"));
	free(t);
	t = soie_select_text(doc, across, SOIE_SELECT_CHAR);
	CHECK(t && !strcmp(t, "world\nsecond line\nth"));
	free(t);
	/* no list marker */
	t = soie_select_text(doc, none, SOIE_SELECT_ALL);
	CHECK(t && !strcmp(t, "hello world\nsecond line\nthird\nitem"));
	free(t);
	CHECK(soie_select(doc, none, SOIE_SELECT_CHAR, r, 2) == 0);
	CHECK(soie_select_text(doc, none, SOIE_SELECT_CHAR) == NULL);
	t = soie_select_text(doc, below, SOIE_SELECT_BLOCK);
	CHECK(t && !strcmp(t, "item"));
	free(t);
	soie_node_free(doc);
}

/* A textarea's lines wrap at spaces: the caret moves and a click lands
 * by the lines it shows */
static void test_textarea_wrap(void)
{
	static const char html[] = "<style>body{margin:0}textarea{"
		"display:block;margin:0;padding:0;border:0;width:80px;"
		"height:60px;font:16px/20px x}</style>"
		"<textarea id=w>aaaa bbbb cccc\nzz</textarea>"
		"<textarea id=o wrap=off>aaaa bbbb cccc\nzz</textarea>"
		"<input id=i value=x>";
	soie_node *doc = soie_html_parse(html, sizeof(html) - 1, NULL);
	size_t nq;
	soie_node **w = soie_query(doc, "#w", 1, &nq),
		**o = soie_query(doc, "#o", 1, &nq),
		**in = soie_query(doc, "#i", 1, &nq);

	/* 8 px a character: lines "aaaa bbbb", "cccc", "zz" */
	CHECK(soie_style_document(doc, NULL) == 0);
	CHECK(soie_layout_document(doc, 400, 300) == 0);
	CHECK(soie_field_move(doc, w[0], 2, SOIE_FIELD_DOWN) == 12);
	CHECK(soie_field_move(doc, w[0], 12, SOIE_FIELD_DOWN) == 17);
	CHECK(soie_field_move(doc, w[0], 17, SOIE_FIELD_DOWN) == 17);
	CHECK(soie_field_move(doc, w[0], 12, SOIE_FIELD_UP) == 2);
	CHECK(soie_field_move(doc, w[0], 2, SOIE_FIELD_UP) == 0);
	CHECK(soie_field_move(doc, w[0], 12, SOIE_FIELD_HOME) == 10);
	CHECK(soie_field_move(doc, w[0], 12, SOIE_FIELD_END) == 14);
	/* the space it wraps at hangs after its line */
	CHECK(soie_field_move(doc, w[0], 3, SOIE_FIELD_END) == 9);
	CHECK(soie_field_move(doc, w[0], 10, SOIE_FIELD_HOME) == 10);
	CHECK(soie_field_offset(doc, w[0], 23, 1) == 3);
	/* wrap=off: one line a line of the text */
	CHECK(soie_field_move(doc, o[0], 2, SOIE_FIELD_DOWN) == 17);
	CHECK(soie_field_move(doc, o[0], 12, SOIE_FIELD_END) == 14);
	CHECK(soie_field_move(doc, in[0], 0, SOIE_FIELD_DOWN) == -1);
	free(w);
	free(o);
	free(in);
	soie_node_free(doc);
}

static void test_deep(void)
{
	/* Deep nesting must not exhaust the stack when freeing. */
	size_t n = 100000, i;
	char *s = malloc(n * 5);
	soie_node *doc;

	for (i = 0; i < n; i++)
		memcpy(s + i * 5, "<div>", 5);
	doc = soie_html_parse(s, n * 5, NULL);
	CHECK(doc != NULL);
	soie_node_free(doc);
	free(s);
}

static int xml_bad(const char *s)
{
	const char *err = NULL;
	size_t line = 0;
	soie_node *doc = soie_xml_parse(s, strlen(s), &err, &line);

	if (doc) {
		soie_node_free(doc);
		return 0;
	}
	return err && line >= 1;
}

static void test_xml(void)
{
	static const char xml[] = "\xef\xbb\xbf<?xml version=\"1.0\"?>\n"
		"<!DOCTYPE Cfg [ <!ENTITY x \"<y>\"> ]>\n<!-- top -->\n"
		"<Cfg xmlns:dc=\"urn:dc\">\r\n"
		"<maxEntries val='16' Val=\"a\tb &lt;&#x41;&#233;&gt;\"/>"
		"<dc:creator>R&amp;D <![CDATA[<b>&amp;]]></dc:creator>"
		"<svg xmlns=\"http://www.w3.org/2000/svg\"><circle/>"
		"<h:p xmlns:h=\"http://www.w3.org/1999/xhtml\">x</h:p>"
		"</svg><empty a=\"\"></empty></Cfg>\n<!-- end -->";
	const char *err = NULL;
	size_t line = 0, len;
	soie_node *doc = soie_xml_parse(xml, sizeof(xml) - 1, &err, &line);
	soie_node *root, *e, *t;

	CHECK(doc != NULL);
	if (!doc)
		return;
	/* a comment, the root, a comment: the DOCTYPE and its subset,
	 * the declaration and the BOM left nothing */
	CHECK(soie_node_get_type(soie_node_first_child(doc)) == SOIE_COMMENT);
	root = soie_document_element(doc);
	CHECK(root && !strcmp(soie_element_name(root), "Cfg"));
	CHECK(soie_element_ns(root) == SOIE_NS_NONE);
	CHECK(soie_node_get_type(soie_node_last_child(doc)) == SOIE_COMMENT);
	/* a line end is one newline */
	t = soie_node_first_child(root);
	CHECK(soie_node_get_type(t) == SOIE_TEXT &&
		!strcmp(soie_node_data(t, &len), "\n"));
	/* names keep their case, an empty element has no child */
	e = soie_node_next_sibling(t);
	CHECK(!strcmp(soie_element_name(e), "maxEntries"));
	CHECK(!soie_node_first_child(e));
	CHECK(!strcmp(soie_element_get_attr(e, "val"), "16"));
	CHECK(!strcmp(soie_element_get_attr(e, "Val"), "a b <A\xc3\xa9>"));
	/* an unknown vocabulary: the name as written; text and CDATA
	 * make one text node */
	e = soie_node_next_sibling(e);
	CHECK(!strcmp(soie_element_name(e), "dc:creator"));
	t = soie_node_first_child(e);
	CHECK(t && !soie_node_next_sibling(t) &&
		!strcmp(soie_node_data(t, &len), "R&D <b>&amp;"));
	/* the namespaces the DOM knows, by default and by prefix */
	e = soie_node_next_sibling(e);
	CHECK(soie_element_ns(e) == SOIE_NS_SVG);
	CHECK(soie_element_ns(soie_node_first_child(e)) == SOIE_NS_SVG);
	t = soie_node_last_child(e);
	CHECK(soie_element_ns(t) == SOIE_NS_HTML &&
		!strcmp(soie_element_name(t), "p"));
	e = soie_node_next_sibling(e);
	CHECK(!strcmp(soie_element_get_attr(e, "a"), ""));
	CHECK(!soie_node_next_sibling(e));
	soie_node_free(doc);

	CHECK(xml_bad(""));
	CHECK(xml_bad("text"));
	CHECK(xml_bad("<a>"));
	CHECK(xml_bad("<a></b>"));
	CHECK(xml_bad("<a></A>"));
	CHECK(xml_bad("<a/><b/>"));
	CHECK(xml_bad("<a/>text"));
	CHECK(xml_bad("<a b=c/>"));
	CHECK(xml_bad("<a b/>"));
	CHECK(xml_bad("<a b='1' b='2'/>"));
	CHECK(xml_bad("<a b='<'/>"));
	CHECK(xml_bad("<a>&nbsp;</a>"));
	CHECK(xml_bad("<a>&#0;</a>"));
	CHECK(xml_bad("<a>&#xD800;</a>"));
	CHECK(xml_bad("<a>&amp</a>"));
	CHECK(xml_bad("<a><!-- x</a>"));
	CHECK(xml_bad("<a><![CDATA[x</a>"));
	CHECK(xml_bad("<1a/>"));
	CHECK(xml_bad("<a/><!DOCTYPE a>"));
	CHECK(xml_bad("</a>"));
	/* an entity of the internal subset is not declared for us: no
	 * expansion, so no billion laughs */
	CHECK(xml_bad("<!DOCTYPE a [<!ENTITY x 'y'>]><a>&x;</a>"));
	/* where: the third line */
	doc = soie_xml_parse("<a>\n<b>\n</c>", 11, &err, &line);
	CHECK(!doc && line == 3);
	/* too deep is refused, not walked */
	{
		size_t n = 100000, i;
		char *s = malloc(n * 3);

		for (i = 0; i < n; i++)
			memcpy(s + i * 3, "<a>", 3);
		CHECK(!soie_xml_parse(s, n * 3, NULL, NULL));
		free(s);
	}
}

/* head, then unit n times, then tail: a hostile page */
static char *repeat(const char *head, const char *unit, size_t n,
	const char *tail, size_t *len)
{
	size_t h = strlen(head), u = strlen(unit), t = strlen(tail), i;
	char *s = malloc(h + u * n + t + 1);

	memcpy(s, head, h);
	for (i = 0; i < n; i++)
		memcpy(s + h + i * u, unit, u);
	memcpy(s + h + u * n, tail, t + 1);
	*len = h + u * n + t;
	return s;
}

/* Deep nesting of a page must not exhaust the stack anywhere else:
 * CSS blocks and functions, SVG groups, the hit test. */
static void test_hostile_depth(void)
{
	static const char *const pages[][3] = {
		{ "<style>", "a{", "</style><p>t" },
		{ "<p style=\"width:calc(", "(", "1px\">t" },
		{ "<style>", ":not(", "p{color:red}</style><p>t" },
		{ "<svg width=20 height=20>", "<g>", "<rect width=9 height=9>" },
		/* shadow trees in shadow trees: every walk of the cascade
		 * and the free went into each by recursion */
		{ "", "<x-a><template shadowrootmode=open><style>b{}</style>",
		  "t" },
		{ "", "<div>", "t" },
	};
	unsigned char px[20 * 20 * 4];
	size_t i, len;

	for (i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
		char *s = repeat(pages[i][0], pages[i][1], i < 5 ? 200000 :
			5000, pages[i][2], &len);
		soie_node *doc = soie_html_parse(s, len, NULL);

		CHECK(soie_style_document(doc, NULL) == 0);
		soie_layout_document(doc, 20, 20);
		soie_paint(doc, px, 20, 20, 20 * 4, 0, 0);
		soie_hit_test(doc, 5, 5);
		if (i == 4) {
			/* adopted, freed: the deep host alone */
			soie_node *other = soie_document_new();
			soie_node *h = soie_node_first_child(
				soie_node_last_child(
				soie_document_element(doc)));

			CHECK(h && soie_shadow_root(h));
			CHECK(soie_node_adopt(other, h) == 0);
			soie_node_free(h);
			soie_node_free(other);
		}
		soie_node_free(doc);
		free(s);
	}
}

/* The hit test in lines: a link inside a span is the link, and the
 * padding of nested inline boxes is the innermost one's. */
/* A change inside an SVG is damage: the old tree's signature is the
 * stamp its box had, not the node's, which has the change already */
static void test_damage_svg(void)
{
	static const char page[] = "<body style=\"margin:0\"><p>text</p>"
		"<svg width=100 height=100><g id=g><circle id=c cx=50 cy=20 "
		"r=10 fill=red /></g></svg>";
	soie_node *doc = soie_html_parse(page, sizeof(page) - 1, NULL), *g, *c;
	soie_node **q;
	float r[16];
	size_t n;
	int k;

	q = soie_query(doc, "#g", 1, &n);
	g = q && n ? q[0] : NULL;
	free(q);
	q = soie_query(doc, "#c", 1, &n);
	c = q && n ? q[0] : NULL;
	free(q);
	CHECK(g && c);
	CHECK(soie_style_document(doc, NULL) == 0);
	soie_layout_document(doc, 200, 200);
	CHECK(soie_layout_damage(doc, r, 4) == -1);	/* starts tracking */
	soie_element_set_attr(g, "transform", "translate(0,40)");
	CHECK(soie_style_document(doc, NULL) == 0);
	soie_layout_document(doc, 200, 200);
	k = soie_layout_damage(doc, r, 4);
	CHECK(k == 1 && r[2] >= 100 && r[3] >= 100);
	soie_element_set_attr(c, "cy", "60");
	CHECK(soie_style_document(doc, NULL) == 0);
	soie_layout_document(doc, 200, 200);
	CHECK(soie_layout_damage(doc, r, 4) == 1);
	soie_layout_document(doc, 200, 200);	/* nothing changed */
	CHECK(soie_layout_damage(doc, r, 4) == 0);
	soie_node_free(doc);
}

static void test_hit_inline(void)
{
	static const char page[] = "<body style=\"margin:0\">"
		"<span id=s><a id=a href=x>link</a> tail</span><br>"
		"<span id=t style=\"padding:0 10px\"><b id=b "
		"style=\"padding:0 10px\">ab</b></span>";
	soie_node *doc = soie_html_parse(page, sizeof(page) - 1, NULL), *n;
	const char *id;
	static const struct { float x, y; const char *id; } hits[] = {
		{ 4, 4, "a" }, { 60, 4, "s" }, { 5, 22, "t" }, { 15, 22, "b" },
		{ 25, 22, "b" },
	};
	size_t i;

	CHECK(soie_style_document(doc, NULL) == 0);
	soie_layout_document(doc, 200, 100);
	for (i = 0; i < sizeof(hits) / sizeof(hits[0]); i++) {
		n = soie_hit_test(doc, hits[i].x, hits[i].y);
		id = n ? soie_element_get_attr(n, "id") : NULL;
		CHECK(id && !strcmp(id, hits[i].id));
	}
	soie_node_free(doc);
}

/* url() in a sheet is against the sheet's URL: quoted, unquoted and
 * in custom properties alike */
static int sheet_fetch(void *data, const char *url, char **buf, size_t *len)
{
	static const char css[] = ".a{background-image:url(../i/x.png)}"
		".b{background-image:url('../i/x.png')}"
		".c{--u:url(\"../i/x.png\")} .c{background-image:var(--u)}";

	(void)data;
	if (strcmp(url, "http://h/css/s.css"))
		return -1;
	*buf = malloc(sizeof(css));
	memcpy(*buf, css, sizeof(css));
	*len = sizeof(css) - 1;
	return 0;
}

static void test_sheet_urls(void)
{
	static const char page[] = "<link rel=stylesheet href=css/s.css>"
		"<p class=a>a<p class=b>b<p class=c>c";
	soie_node *doc = soie_html_parse(page, sizeof(page) - 1, NULL), **p;
	soie_style_options o;
	size_t i, n = 0;
	char *v;

	memset(&o, 0, sizeof(o));
	o.base_url = "http://h/page.html";
	o.fetch = sheet_fetch;
	CHECK(soie_style_document(doc, &o) == 0);
	p = soie_query(doc, "p", 0, &n);
	CHECK(n == 3);
	for (i = 0; i < n; i++) {
		v = soie_computed_value(p[i], NULL, "background-image");
		CHECK(v && !strcmp(v, "url(\"http://h/i/x.png\")"));
		if (v && strcmp(v, "url(\"http://h/i/x.png\")"))
			fprintf(stderr, "  got %s\n", v);
		free(v);
	}
	free(p);
	soie_node_free(doc);
}

/* div255() is the division it stands for, for all it is given: a byte
 * times a byte, or the sum of two that blend to 255 * 255 at most */
static void test_div255(void)
{
	int x, bad = 0;

	for (x = 0; x <= 255 * 255; x++)
		if (div255(x) != x / 255)
			bad++;
	CHECK(bad == 0);
}

static void test_popover_and_supports(void)
{
	const char *html = "<!doctype html><div id=p popover>menu</div>"
		"<dialog id=d popover open>dlg</dialog>";
	soie_node *doc = soie_html_parse(html, strlen(html), NULL);
	soie_node **els;
	soie_style_options o;
	size_t n;
	char *v;

	memset(&o, 0, sizeof(o));
	o.width = 800;
	o.height = 600;

	CHECK(doc != NULL);
	CHECK(soie_style_document(doc, &o) == 0);
	els = soie_query(doc, "#p", 0, &n);
	CHECK(n == 1);
	v = soie_computed_value(els[0], NULL, "display");
	CHECK(v && !strcmp(v, "none"));
	free(v);
	CHECK(soie_element_popover_open(els[0]) == 0);

	soie_element_set_popover_open(els[0], 1);
	CHECK(soie_element_popover_open(els[0]) == 1);
	CHECK(soie_style_document(doc, &o) == 0);
	v = soie_computed_value(els[0], NULL, "display");
	CHECK(v && !strcmp(v, "block"));
	free(v);

	soie_element_set_popover_open(els[0], 0);
	CHECK(soie_style_document(doc, &o) == 0);
	v = soie_computed_value(els[0], NULL, "display");
	CHECK(v && !strcmp(v, "none"));
	free(v);
	free(els);

	/* <dialog popover open> stays visible even when not :popover-open */
	els = soie_query(doc, "#d", 0, &n);
	CHECK(n == 1);
	v = soie_computed_value(els[0], NULL, "display");
	CHECK(v && !strcmp(v, "block"));
	free(v);
	free(els);
	soie_node_free(doc);

	CHECK(soie_css_supports("(display: grid)") == 1);
	CHECK(soie_css_supports("(anchor-name: --a)") == 0);
	CHECK(soie_css_supports("(top: anchor(bottom))") == 0);
	CHECK(soie_css_supports("selector(:popover-open)") == 1);
}

static void test_sheet_cache_and_popover_rect(void)
{
	/* Large enough (>= 256 bytes) to exercise the parsed stylesheet LRU cache */
	const char *html = "<!doctype html><head><style>"
		"@layer base{body{margin:0;padding:0;font-size:16px}}"
		"@media screen{.a{color:#111}.b{color:#222}.c{color:#333}.d{color:#444}"
		".e{color:#555}.f{color:#666}.g{color:#777}.h{color:#888}"
		".i{color:#999}.j{color:#aaa}.k{color:#bbb}.l{color:#ccc}}"
		"#p{width:120px;height:40px;top:30px;left:50px;right:auto;bottom:auto;margin:0}"
		"</style></head><body><div id=p popover>menu</div></body>";
	soie_node *doc = soie_html_parse(html, strlen(html), NULL);
	soie_node **els, *head, *st, *tx;
	soie_style_options o;
	size_t n;
	float x = 0, y = 0, w = 0, h = 0;
	char *v;

	memset(&o, 0, sizeof(o));
	o.width = 800;
	o.height = 600;
	CHECK(doc != NULL);
	CHECK(soie_style_document(doc, &o) == 0);
	CHECK(soie_layout_document(doc, 800, 600) == 0);

	els = soie_query(doc, "#p", 0, &n);
	CHECK(n == 1);
	CHECK(soie_element_rect(els[0], &x, &y, &w, &h) != 0);

	/* Open popover and verify soie_document_update lays it out at (50, 30) */
	soie_element_set_popover_open(els[0], 1);
	CHECK(soie_document_update(doc) == 1);
	CHECK(soie_element_rect(els[0], &x, &y, &w, &h) == 0);
	CHECK(x == 50.0f && y == 30.0f && w >= 120.0f && h >= 40.0f);

	/* Append a new <style> so sheet_signature changes and exercises cache hit
	 * on the original >=256B stylesheet while applying the new rule */
	{
		soie_node **heads = soie_query(doc, "head", 1, &n);
		CHECK(heads && n == 1);
		head = heads[0];
		free(heads);
	}
	st = soie_element_new(doc, SOIE_NS_HTML, "style");
	tx = soie_text_new(doc, "#p{left:90px}", 13);
	soie_node_append(st, tx);
	soie_node_append(head, st);
	CHECK(soie_document_update(doc) == 1);
	CHECK(soie_element_rect(els[0], &x, &y, &w, &h) == 0);
	CHECK(x == 90.0f && y == 30.0f);
	v = soie_computed_value(els[0], NULL, "width");
	CHECK(v && !strcmp(v, "120px"));
	free(v);
	free(els);
	soie_node_free(doc);
}

int main(void)
{
	soie_fonts_stub(1);
	test_div255();
	test_dom();
	test_shadow();
	test_shadow_claim();
	test_parse_api();
	test_charsets();
	test_entities();
	test_url();
	test_url_rewritable();
	test_style_api();
	test_resize();
	test_target();
	test_csp();
	test_resize_late_vw();
	test_bad_calc();
	test_script_api();
	test_select();
	test_textarea_wrap();
	test_deep();
	test_xml();
	test_hostile_depth();
	test_hit_inline();
	test_damage_svg();
	test_sheet_urls();
	test_popover_and_supports();
	test_sheet_cache_and_popover_rect();
	printf("unit: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
	return failures != 0;
}
