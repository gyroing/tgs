/*
 * Automated regression suite for TGS web-platform & networking features:
 *   1. Pure-C99 HTTP/2 + HPACK (RFC 7541 / RFC 9113) self-test
 *   2. Cross-tab localStorage StorageEvent synchronization & origin isolation
 *   3. Multilingual Intl (Persian/Jalali calendar, Asia/Tehran TZ, Persian collation)
 *   4. Single-process ServiceWorker lifecycle, Cache API, FetchEvent interception,
 *      two-way postMessage, and registration persistence across reload
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK ((uint32_t)0x7f000001u)
#endif
#include <arpa/inet.h>
#include <dirent.h>
#include <soie/soie.h>
#include <soie/ext.h>
#include "h2.h"
#include "net.h"
#include "proxy.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static void rm_rf_tmp(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *de;
	char sub[1024];

	if (!d)
		return;
	while ((de = readdir(d))) {
		struct stat st;
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name);
		if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode))
			rm_rf_tmp(sub);
		else
			unlink(sub);
	}
	closedir(d);
	rmdir(dir);
}

static char log_buf[16384];

static void test_msg(void *data, int kind, const char *text)
{
	const char *tag = data ? (const char *)data : "page";

	if (kind == SOIE_MSG_ERROR)
		fprintf(stderr, "[js-error %s] %s\n", tag, text ? text : "");
	if (text && strlen(log_buf) + strlen(text) + 32 < sizeof(log_buf)) {
		strcat(log_buf, tag);
		strcat(log_buf, ":");
		strcat(log_buf, text);
		strcat(log_buf, "\n");
	}
}

static void test_viewport(void *data, int *w, int *h, float *sx, float *sy)
{
	(void)data;
	*w = 800; *h = 600; *sx = 0; *sy = 0;
}

static const char *sw_js_source =
	"self.addEventListener('install', (e) => {\n"
	"  e.waitUntil(\n"
	"    caches.open('pwa-v1').then((c) =>\n"
	"      c.put('/cached.json', new Response(JSON.stringify({ ok: true, src: 'sw-cache' }), {\n"
	"        status: 200, headers: { 'content-type': 'application/json' }\n"
	"      }))\n"
	"    ).then(() => self.skipWaiting())\n"
	"  );\n"
	"});\n"
	"self.addEventListener('activate', (e) => {\n"
	"  e.waitUntil(self.clients.claim());\n"
	"});\n"
	"self.addEventListener('fetch', (e) => {\n"
	"  const u = new URL(e.request.url);\n"
	"  if (u.pathname === '/cached.json') {\n"
	"    e.respondWith(caches.match(e.request));\n"
	"  } else if (u.pathname === '/synth.txt') {\n"
	"    e.respondWith(new Response('from-sw-synth', { status: 201, headers: { 'x-sw': 'yes' } }));\n"
	"  } else if (u.pathname === '/stream/media.mp4') {\n"
	"    const rng = e.request.headers.get('Range') || 'bytes=0-15';\n"
	"    const m = /bytes=(\\d+)-(\\d*)/.exec(rng);\n"
	"    const s = m ? parseInt(m[1], 10) : 0;\n"
	"    const en = m && m[2] ? parseInt(m[2], 10) : 15;\n"
	"    const out = new Uint8Array(en - s + 1);\n"
	"    for (let i = 0; i < out.length; i++) out[i] = (s + i) & 255;\n"
	"    e.respondWith(new Response(out, {\n"
	"      status: 206,\n"
	"      statusText: 'Partial Content',\n"
	"      headers: {\n"
	"        'Accept-Ranges': 'bytes',\n"
	"        'Content-Range': 'bytes ' + s + '-' + en + '/64',\n"
	"        'Content-Length': String(out.length),\n"
	"        'Content-Type': 'video/mp4',\n"
	"      }\n"
	"    }));\n"
	"  }\n"
	"});\n"
	"self.addEventListener('message', (e) => {\n"
	"  if (e.data && e.data.ping && e.source)\n"
	"    e.source.postMessage({\n"
	"      echo: e.data.ping,\n"
	"      scope: self.registration.scope,\n"
	"      swScope: typeof ServiceWorkerGlobalScope !== 'undefined',\n"
	"      dedScope: typeof DedicatedWorkerGlobalScope !== 'undefined',\n"
	"      clientUrl: e.source.url,\n"
	"    });\n"
	"});\n";

static const char *ded_worker_source =
	"self.onmessage = () => {\n"
	"  self.postMessage({\n"
	"    dedScope: typeof DedicatedWorkerGlobalScope !== 'undefined',\n"
	"    swScope: typeof ServiceWorkerGlobalScope !== 'undefined',\n"
	"  });\n"
	"};\n";

static int mock_request(void *data, const soie_request *req, soie_response *res)
{
	(void)data;
	memset(res, 0, sizeof(*res));
	if (req->url && strstr(req->url, "/sw.js")) {
		res->status = 200;
		res->url = strdup(req->url);
		res->headers = strdup("content-type: application/javascript\r\n");
		res->body = strdup(sw_js_source);
		res->len = strlen(sw_js_source);
		return 0;
	}
	if (req->url && strstr(req->url, "/ded.js")) {
		res->status = 200;
		res->url = strdup(req->url);
		res->headers = strdup("content-type: application/javascript\r\n");
		res->body = strdup(ded_worker_source);
		res->len = strlen(ded_worker_source);
		return 0;
	}
	if (req->url && strstr(req->url, "/passthrough.txt")) {
		res->status = 200;
		res->url = strdup(req->url);
		res->headers = strdup("content-type: text/plain\r\n");
		res->body = strdup("from-network");
		res->len = 12;
		return 0;
	}
	res->status = 404;
	res->url = strdup(req->url ? req->url : "");
	res->headers = strdup("content-type: text/plain\r\n");
	res->body = strdup("not found");
	res->len = 9;
	return 0;
}

static void pump_docs(soie_node **docs, int ndocs, int max_ms, const char *stop_marker)
{
	int elapsed = 0;

	while (elapsed < max_ms) {
		int i;
		for (i = 0; i < ndocs; i++)
			if (docs[i])
				soie_script_tick(docs[i]);
		if (stop_marker && strstr(log_buf, stop_marker))
			break;
		{
			struct timespec ts = { 0, 5000000L };
			nanosleep(&ts, NULL);
		}
		elapsed += 5;
	}
}

static void test_h2_hpack(void)
{
	int rc = h2_selftest();

	if (rc != 0)
		fprintf(stderr, "h2_selftest() returned %d\n", rc);
	CHECK(rc == 0);
}

static void test_storage_event_sync(void)
{
	soie_script_host ha, hb, hc;
	soie_node *da, *db, *dc, *docs[3];
	const char *html_b =
		"<!doctype html><script>"
		"window._evs = [];"
		"localStorage.setItem('init', '0');"
		"window.addEventListener('storage', (e) => {"
		"  window._evs.push([e.key, e.oldValue, e.newValue, e.storageArea === localStorage, localStorage.getItem('token')]);"
		"  if (window._evs.length === 5) console.log('B_DONE=' + JSON.stringify(window._evs));"
		"});"
		"</script>";
	const char *html_c =
		"<!doctype html><script>"
		"window.addEventListener('storage', () => console.log('C_LEAK'));"
		"</script>";
	const char *html_a =
		"<!doctype html><script>"
		"window.addEventListener('storage', () => console.log('A_SELF_LEAK'));"
		"localStorage.setItem('token', 'abc123');"
		"localStorage.setItem('token', 'xyz789');"
		"localStorage.removeItem('token');"
		"localStorage.setItem('keep', '1');"
		"localStorage.clear();"
		"console.log('A_SENT');"
		"</script>";

	log_buf[0] = '\0';
	memset(&ha, 0, sizeof(ha));
	memset(&hb, 0, sizeof(hb));
	memset(&hc, 0, sizeof(hc));
	ha.data = "A"; ha.message = test_msg; ha.viewport = test_viewport; ha.request = mock_request;
	hb.data = "B"; hb.message = test_msg; hb.viewport = test_viewport; hb.request = mock_request;
	hc.data = "C"; hc.message = test_msg; hc.viewport = test_viewport; hc.request = mock_request;

	db = soie_html_parse(html_b, strlen(html_b), NULL);
	dc = soie_html_parse(html_c, strlen(html_c), NULL);
	CHECK(soie_script_start(db, "https://app.test/tabB", &hb) == 0);
	CHECK(soie_script_start(dc, "https://other.test/tabC", &hc) == 0);

	da = soie_html_parse(html_a, strlen(html_a), NULL);
	CHECK(soie_script_start(da, "https://app.test/tabA", &ha) == 0);

	docs[0] = da; docs[1] = db; docs[2] = dc;
	pump_docs(docs, 3, 500, "B_DONE=");

	CHECK(strstr(log_buf, "A:A_SENT") != NULL);
	CHECK(strstr(log_buf, "A_SELF_LEAK") == NULL);
	CHECK(strstr(log_buf, "C_LEAK") == NULL);
	CHECK(strstr(log_buf, "B:B_DONE=[[\"token\",null,\"abc123\",true,\"abc123\"],"
		"[\"token\",\"abc123\",\"xyz789\",true,\"xyz789\"],"
		"[\"token\",\"xyz789\",null,true,null],"
		"[\"keep\",null,\"1\",true,null],"
		"[null,null,null,true,null]]") != NULL);

	soie_node_free(da);
	soie_node_free(db);
	soie_node_free(dc);
}

static void test_intl_persian_and_locales(void)
{
	soie_script_host h;
	soie_node *doc;
	const char *html =
		"<!doctype html><script>"
		"const ok = [];"
		"const j = (iso, opts) => new Intl.DateTimeFormat('fa-IR', Object.assign({ timeZone: 'UTC' }, opts)).format(new Date(iso));"
		"ok.push(['nowruz1403', j('2024-03-20T12:00:00Z') === '۱۴۰۳/۱/۱']);"
		"ok.push(['leap1403', j('2025-03-20T12:00:00Z') === '۱۴۰۳/۱۲/۳۰']);"
		"ok.push(['nowruz1404', j('2025-03-21T12:00:00Z') === '۱۴۰۴/۱/۱']);"
		"ok.push(['azar1405', j('2026-12-19T12:00:00Z') === '۱۴۰۵/۹/۲۸']);"
		"ok.push(['longAzar', j('2026-12-19T12:00:00Z', { year:'numeric', month:'long', day:'numeric' }) === '۲۸ آذر ۱۴۰۵']);"
		"ok.push(['tehranTZ', new Intl.DateTimeFormat('en-US', { timeZone: 'Asia/Tehran', hour: '2-digit', minute: '2-digit', hour12: false }).format(new Date('2026-12-19T00:00:00Z')) === '03:30']);"
		"ok.push(['faNum', new Intl.NumberFormat('fa-IR').format(1234567) === '۱٬۲۳۴٬۵۶۷']);"
		"ok.push(['deNum', new Intl.NumberFormat('de-DE').format(1234.5) === '1.234,5']);"
		"ok.push(['faCompact', new Intl.NumberFormat('fa-IR', { notation: 'compact' }).format(2500000) === '۲٫۵ میلیون']);"
		"const faCmp = new Intl.Collator('fa').compare;"
		"ok.push(['faCol1', faCmp('پدر', 'تاب') < 0]);"
		"ok.push(['faCol2', faCmp('گلاب', 'لباس') < 0]);"
		"ok.push(['faColNorm', faCmp('كتاب', 'کتاب') === 0]);"
		"const rtf = new Intl.RelativeTimeFormat('fa', { numeric: 'auto' });"
		"ok.push(['rtfYest', rtf.format(-1, 'day') === 'دیروز']);"
		"ok.push(['rtfPast', rtf.format(-3, 'day') === '۳ روز پیش']);"
		"ok.push(['listFa', new Intl.ListFormat('fa').format(['سیب', 'موز', 'انار']) === 'سیب، موز و انار']);"
		"ok.push(['plAr', new Intl.PluralRules('ar').select(2) === 'two' && new Intl.PluralRules('ar').select(5) === 'few']);"
		"ok.push(['dispFa', new Intl.DisplayNames('fa', { type: 'language' }).of('fa') === 'فارسی']);"
		"ok.push(['supCal', Intl.supportedValuesOf('calendar').includes('persian')]);"
		"const bad = ok.filter(x => !x[1]).map(x => x[0]);"
		"console.log('INTL_RES=' + (bad.length ? 'FAIL:' + bad.join(',') : 'PASS'));"
		"</script>";

	log_buf[0] = '\0';
	memset(&h, 0, sizeof(h));
	h.data = "I"; h.message = test_msg; h.viewport = test_viewport; h.request = mock_request;
	doc = soie_html_parse(html, strlen(html), NULL);
	CHECK(soie_script_start(doc, "https://intl.test/", &h) == 0);
	pump_docs(&doc, 1, 200, "INTL_RES=");
	if (!strstr(log_buf, "I:INTL_RES=PASS"))
		fprintf(stderr, "Intl output:\n%s\n", log_buf);
	CHECK(strstr(log_buf, "I:INTL_RES=PASS") != NULL);
	soie_node_free(doc);
}

extern int soie_sw_fetch(const char *url, const char *method,
	const char *headers, int *out_status, char **out_headers,
	char **out_body, size_t *out_len);

struct sw_media_bg {
	int rc;
	int status;
	char *headers;
	char *body;
	size_t len;
	int passthrough_rc;
	volatile int done;
};

static void *sw_media_bg_thread(void *arg)
{
	struct sw_media_bg *m = (struct sw_media_bg *)arg;
	int st2 = 0;
	char *h2 = NULL, *b2 = NULL;
	size_t l2 = 0;

	m->rc = soie_sw_fetch("https://pwa.test/stream/media.mp4", "GET",
		"Range: bytes=4-19\r\n", &m->status, &m->headers, &m->body, &m->len);
	m->passthrough_rc = soie_sw_fetch("https://pwa.test/passthrough.txt", "GET",
		NULL, &st2, &h2, &b2, &l2);
	free(h2);
	free(b2);
	m->done = 1;
	return NULL;
}

static void test_service_worker(void)
{
	soie_script_host h;
	soie_node *doc1, *doc2;
	const char *html1 =
		"<!doctype html><script>"
		"(async () => {\n"
		"  const reg = await navigator.serviceWorker.register('/sw.js');\n"
		"  await navigator.serviceWorker.ready;\n"
		"  const r1 = await fetch('/cached.json').then(r => r.json());\n"
		"  const r2 = await fetch('/synth.txt').then(r => r.text());\n"
		"  const r3 = await fetch('/passthrough.txt').then(r => r.text());\n"
		"  const pong = await new Promise((resolve) => {\n"
		"    navigator.serviceWorker.onmessage = (e) => resolve(e.data);\n"
		"    navigator.serviceWorker.controller.postMessage({ ping: 'salam-tgs' });\n"
		"  });\n"
		"  const dw = await new Promise((resolve) => {\n"
		"    const w = new Worker('/ded.js');\n"
		"    w.onmessage = (e) => { w.terminate(); resolve(e.data); };\n"
		"    w.postMessage('check');\n"
		"  });\n"
		"  const xhrSw = await new Promise((resolve) => {\n"
		"    const x = new XMLHttpRequest();\n"
		"    x.open('GET', '/stream/media.mp4', true);\n"
		"    x.responseType = 'arraybuffer';\n"
		"    x.setRequestHeader('Range', 'bytes=4-19');\n"
		"    x.onload = () => {\n"
		"      const u = new Uint8Array(x.response || new ArrayBuffer(0));\n"
		"      resolve({ st: x.status, len: u.length, b0: u[0], b15: u[15], cr: x.getResponseHeader('content-range') });\n"
		"    };\n"
		"    x.onerror = () => resolve({ st: -1 });\n"
		"    x.send();\n"
		"  });\n"
		"  const xhrPass = await new Promise((resolve) => {\n"
		"    const x = new XMLHttpRequest();\n"
		"    x.open('GET', '/passthrough.txt', true);\n"
		"    x.onload = () => resolve(x.responseText);\n"
		"    x.onerror = () => resolve('ERR');\n"
		"    x.send();\n"
		"  });\n"
		"  const v = document.createElement('video');\n"
		"  const mConst = (HTMLMediaElement.HAVE_METADATA === 1 && v.HAVE_CURRENT_DATA === 2 && v.HAVE_FUTURE_DATA === 3 && v.HAVE_ENOUGH_DATA === 4 && HTMLMediaElement.NETWORK_LOADING === 2);\n"
		"  const detAutoLoad = await new Promise((resolve) => {\n"
		"    const dv = document.createElement('video');\n"
		"    let ok = false;\n"
		"    dv.addEventListener('loadstart', () => { ok = true; resolve(true); });\n"
		"    dv.setAttribute('autoplay', '');\n"
		"    dv.setAttribute('src', '/stream/media.mp4');\n"
		"    setTimeout(() => { if (!ok) resolve(false); }, 500);\n"
		"  });\n"
		"  console.log('SW1=' + JSON.stringify({ state: reg.active && reg.active.state, r1, r2, r3, pong, dw, xhrSw, xhrPass, mConst, detAutoLoad }));\n"
		"})().catch(e => console.error('SW1_ERR=' + e));\n"
		"</script>";
	const char *html2 =
		"<!doctype html><script>"
		"(async () => {\n"
		"  const regs = await navigator.serviceWorker.getRegistrations();\n"
		"  const ready = await navigator.serviceWorker.ready;\n"
		"  const r1 = await fetch('/cached.json').then(r => r.json());\n"
		"  const unreg = await ready.unregister();\n"
		"  const after = await navigator.serviceWorker.getRegistrations();\n"
		"  console.log('SW2=' + JSON.stringify({ n: regs.length, src: r1.src, unreg, after: after.length }));\n"
		"})().catch(e => console.error('SW2_ERR=' + e));\n"
		"</script>";

	log_buf[0] = '\0';
	memset(&h, 0, sizeof(h));
	h.data = "SW"; h.message = test_msg; h.viewport = test_viewport; h.request = mock_request;

	doc1 = soie_html_parse(html1, strlen(html1), NULL);
	CHECK(soie_script_start(doc1, "https://pwa.test/index.html", &h) == 0);
	pump_docs(&doc1, 1, 3000, "SW1=");
	if (!strstr(log_buf, "SW:SW1="))
		fprintf(stderr, "SW1 output:\n%s\n", log_buf);
	CHECK(strstr(log_buf, "\"state\":\"activated\"") != NULL);
	CHECK(strstr(log_buf, "\"src\":\"sw-cache\"") != NULL);
	CHECK(strstr(log_buf, "\"r2\":\"from-sw-synth\"") != NULL);
	CHECK(strstr(log_buf, "\"r3\":\"from-network\"") != NULL);
	CHECK(strstr(log_buf, "\"echo\":\"salam-tgs\"") != NULL);
	CHECK(strstr(log_buf, "\"swScope\":true,\"dedScope\":false") != NULL);
	CHECK(strstr(log_buf, "\"clientUrl\":\"https://pwa.test/index.html\"") != NULL);
	CHECK(strstr(log_buf, "\"dw\":{\"dedScope\":true,\"swScope\":false}") != NULL);
	CHECK(strstr(log_buf, "\"xhrSw\":{\"st\":206,\"len\":16,\"b0\":4,\"b15\":19,\"cr\":\"bytes 4-19/64\"}") != NULL);
	CHECK(strstr(log_buf, "\"xhrPass\":\"from-network\"") != NULL);
	CHECK(strstr(log_buf, "\"mConst\":true") != NULL);
	CHECK(strstr(log_buf, "\"detAutoLoad\":true") != NULL);

	/* Test C-to-ServiceWorker Range media fetch from background decoder thread */
	{
		struct sw_media_bg bg;
		pthread_t tid;
		int elapsed = 0;

		memset(&bg, 0, sizeof(bg));
		bg.rc = -99;
		bg.passthrough_rc = -99;
		pthread_create(&tid, NULL, sw_media_bg_thread, &bg);
		while (!bg.done && elapsed < 3000) {
			struct timespec ts = { 0, 5000000L };
			soie_script_tick(doc1);
			nanosleep(&ts, NULL);
			elapsed += 5;
		}
		pthread_join(tid, NULL);
		CHECK(bg.done == 1);
		CHECK(bg.rc == 0);
		CHECK(bg.status == 206);
		CHECK(bg.len == 16);
		CHECK(bg.headers != NULL && strstr(bg.headers, "bytes 4-19/64") != NULL);
		CHECK(bg.headers != NULL && strstr(bg.headers, "video/mp4") != NULL);
		if (bg.body && bg.len == 16) {
			int ok_bytes = 1;
			for (int bi = 0; bi < 16; bi++)
				if ((unsigned char)bg.body[bi] != (unsigned char)(4 + bi))
					ok_bytes = 0;
			CHECK(ok_bytes == 1);
		}
		CHECK(bg.passthrough_rc == 1);
		free(bg.headers);
		free(bg.body);
	}
	soie_node_free(doc1);

	/* Second page load on same origin verifies persistence of SW registration & Cache API */
	log_buf[0] = '\0';
	doc2 = soie_html_parse(html2, strlen(html2), NULL);
	CHECK(soie_script_start(doc2, "https://pwa.test/page2.html", &h) == 0);
	pump_docs(&doc2, 1, 3000, "SW2=");
	if (!strstr(log_buf, "SW:SW2="))
		fprintf(stderr, "SW2 output:\n%s\n", log_buf);
	CHECK(strstr(log_buf, "SW:SW2={\"n\":1,\"src\":\"sw-cache\",\"unreg\":true,\"after\":0}") != NULL);
	soie_node_free(doc2);
}

/* =========================================================================
 * Native Proxy Tests: URL parsing, NO_PROXY, env precedence, live SOCKS5
 * (no-auth + RFC 1929 user/pass + remote DNS), HTTP forward, HTTP CONNECT,
 * WebSocket tunnel (net_conn_open), and Private Network Guard enforcement.
 * ========================================================================= */

static int make_listen_loopback(int *out_port)
{
	struct sockaddr_in sa;
	socklen_t sl = sizeof(sa);
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = 0;
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
	    listen(fd, 16) < 0 ||
	    getsockname(fd, (struct sockaddr *)&sa, &sl) < 0) {
		close(fd);
		return -1;
	}
	*out_port = ntohs(sa.sin_port);
	return fd;
}

static int connect_loopback(int port)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = htons((uint16_t)port);
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void relay_bidirectional(int a, int b)
{
	struct pollfd pfds[2];
	char buf[4096];

	for (;;) {
		int pr;
		pfds[0].fd = a; pfds[0].events = POLLIN; pfds[0].revents = 0;
		pfds[1].fd = b; pfds[1].events = POLLIN; pfds[1].revents = 0;
		pr = poll(pfds, 2, 2000);
		if (pr <= 0)
			break;
		if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			ssize_t k = read(a, buf, sizeof(buf));
			if (k <= 0)
				break;
			if (write(b, buf, (size_t)k) != k)
				break;
		}
		if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
			ssize_t k = read(b, buf, sizeof(buf));
			if (k <= 0)
				break;
			if (write(a, buf, (size_t)k) != k)
				break;
		}
	}
}

struct mock_origin_srv {
	int listen_fd;
	volatile int stop;
	volatile int hits;
};

static void *origin_srv_thread(void *arg)
{
	struct mock_origin_srv *s = (struct mock_origin_srv *)arg;

	while (!s->stop) {
		struct pollfd p = { s->listen_fd, POLLIN, 0 };
		int cfd;
		char req[2048];
		ssize_t n;

		if (poll(&p, 1, 50) <= 0)
			continue;
		cfd = accept(s->listen_fd, NULL, NULL);
		if (cfd < 0)
			continue;
		s->hits++;
		n = read(cfd, req, sizeof(req) - 1);
		if (n > 0) {
			req[n] = '\0';
			if (!strncmp(req, "PING-TUNNEL", 11)) {
				const char *pong = "PONG-TUNNEL\n";
				(void)!write(cfd, pong, strlen(pong));
			} else {
				char target[256] = "/", body[320], resp[512];
				char *sp1 = strchr(req, ' ');
				if (sp1) {
					char *sp2 = strchr(sp1 + 1, ' ');
					if (sp2 && (size_t)(sp2 - sp1 - 1) < sizeof(target)) {
						memcpy(target, sp1 + 1, (size_t)(sp2 - sp1 - 1));
						target[sp2 - sp1 - 1] = '\0';
					}
				}
				snprintf(body, sizeof(body), "ORIGIN:%s", target);
				snprintf(resp, sizeof(resp),
					"HTTP/1.1 200 OK\r\n"
					"Content-Type: text/plain\r\n"
					"Content-Length: %zu\r\n"
					"Connection: close\r\n\r\n%s",
					strlen(body), body);
				(void)!write(cfd, resp, strlen(resp));
			}
		}
		close(cfd);
	}
	return NULL;
}

static int read_all_n(int fd, unsigned char *buf, size_t n)
{
	size_t got = 0;

	while (got < n) {
		struct pollfd p = { fd, POLLIN, 0 };
		ssize_t k;
		if (poll(&p, 1, 2000) <= 0)
			return -1;
		k = read(fd, buf + got, n - got);
		if (k <= 0)
			return -1;
		got += (size_t)k;
	}
	return 0;
}

struct mock_socks5_srv {
	int listen_fd;
	int origin_port;
	volatile int stop;
	volatile int require_auth;
	volatile int hits;
	volatile int last_atyp;
	char last_host[256];
};

static void *socks5_srv_thread(void *arg)
{
	struct mock_socks5_srv *s = (struct mock_socks5_srv *)arg;

	while (!s->stop) {
		struct pollfd p = { s->listen_fd, POLLIN, 0 };
		int cfd, upfd;
		unsigned char hdr[4], methods[256], reply[10];
		int need_auth, has_up = 0, i;

		if (poll(&p, 1, 50) <= 0)
			continue;
		cfd = accept(s->listen_fd, NULL, NULL);
		if (cfd < 0)
			continue;
		s->hits++;
		need_auth = s->require_auth;

		if (read_all_n(cfd, hdr, 2) < 0 || hdr[0] != 0x05 ||
		    read_all_n(cfd, methods, hdr[1]) < 0) {
			close(cfd);
			continue;
		}
		for (i = 0; i < hdr[1]; i++)
			if (methods[i] == 0x02)
				has_up = 1;
		if (need_auth) {
			unsigned char sel[2] = { 0x05, has_up ? 0x02 : 0xff };
			unsigned char ah[2], u[256], pw[256], ares[2] = { 0x01, 0x01 };
			unsigned char plen = 0;

			(void)!write(cfd, sel, 2);
			if (!has_up || read_all_n(cfd, ah, 2) < 0 || ah[0] != 0x01 ||
			    read_all_n(cfd, u, ah[1]) < 0 ||
			    read_all_n(cfd, &plen, 1) < 0 ||
			    read_all_n(cfd, pw, plen) < 0) {
				close(cfd);
				continue;
			}
			u[ah[1]] = '\0';
			pw[plen] = '\0';
			if (!strcmp((char *)u, "alice") && !strcmp((char *)pw, "s3cr3t"))
				ares[1] = 0x00;
			(void)!write(cfd, ares, 2);
			if (ares[1] != 0x00) {
				close(cfd);
				continue;
			}
		} else {
			unsigned char sel[2] = { 0x05, 0x00 };
			(void)!write(cfd, sel, 2);
		}

		if (read_all_n(cfd, hdr, 4) < 0 || hdr[0] != 0x05 || hdr[1] != 0x01) {
			close(cfd);
			continue;
		}
		s->last_atyp = hdr[3];
		if (hdr[3] == 0x03) {
			unsigned char dlen = 0, dp[2];
			if (read_all_n(cfd, &dlen, 1) < 0 ||
			    read_all_n(cfd, (unsigned char *)s->last_host, dlen) < 0 ||
			    read_all_n(cfd, dp, 2) < 0) {
				close(cfd);
				continue;
			}
			s->last_host[dlen] = '\0';
		} else if (hdr[3] == 0x01) {
			unsigned char ip[6];
			if (read_all_n(cfd, ip, 6) < 0) {
				close(cfd);
				continue;
			}
			snprintf(s->last_host, sizeof(s->last_host), "%u.%u.%u.%u",
				ip[0], ip[1], ip[2], ip[3]);
		} else {
			close(cfd);
			continue;
		}

		upfd = connect_loopback(s->origin_port);
		if (upfd < 0) {
			close(cfd);
			continue;
		}
		memset(reply, 0, sizeof(reply));
		reply[0] = 0x05; reply[1] = 0x00; reply[2] = 0x00; reply[3] = 0x01;
		reply[4] = 127; reply[7] = 1;
		(void)!write(cfd, reply, 10);
		relay_bidirectional(cfd, upfd);
		close(upfd);
		close(cfd);
	}
	return NULL;
}

struct mock_http_proxy_srv {
	int listen_fd;
	int origin_port;
	volatile int stop;
	volatile int connect_hits;
	volatile int forward_hits;
};

static void *http_proxy_srv_thread(void *arg)
{
	struct mock_http_proxy_srv *s = (struct mock_http_proxy_srv *)arg;
	/* Base64("bob:pw") == "Ym9iOnB3" */
	const char *want_auth = "Proxy-Authorization: Basic Ym9iOnB3";

	while (!s->stop) {
		struct pollfd p = { s->listen_fd, POLLIN, 0 };
		int cfd, upfd;
		char buf[4096];
		size_t len = 0;

		if (poll(&p, 1, 50) <= 0)
			continue;
		cfd = accept(s->listen_fd, NULL, NULL);
		if (cfd < 0)
			continue;
		while (len + 1 < sizeof(buf)) {
			struct pollfd rp = { cfd, POLLIN, 0 };
			ssize_t k;
			if (poll(&rp, 1, 2000) <= 0)
				break;
			k = read(cfd, buf + len, sizeof(buf) - 1 - len);
			if (k <= 0)
				break;
			len += (size_t)k;
			buf[len] = '\0';
			if (strstr(buf, "\r\n\r\n"))
				break;
		}
		if (!strstr(buf, want_auth)) {
			const char *r407 =
				"HTTP/1.1 407 Proxy Authentication Required\r\n"
				"Proxy-Authenticate: Basic realm=\"test\"\r\n"
				"Content-Length: 0\r\n"
				"Connection: close\r\n\r\n";
			(void)!write(cfd, r407, strlen(r407));
			close(cfd);
			continue;
		}
		if (!strncmp(buf, "CONNECT ", 8)) {
			const char *ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
			s->connect_hits++;
			upfd = connect_loopback(s->origin_port);
			if (upfd < 0) {
				close(cfd);
				continue;
			}
			(void)!write(cfd, ok, strlen(ok));
			relay_bidirectional(cfd, upfd);
			close(upfd);
		} else if (!strncmp(buf, "GET http://", 11)) {
			char *path = strchr(buf + 11, '/');
			char *end = path ? strchr(path, ' ') : NULL;
			char req[512];
			s->forward_hits++;
			if (path && end) {
				upfd = connect_loopback(s->origin_port);
				if (upfd >= 0) {
					snprintf(req, sizeof(req),
						"GET %.*s HTTP/1.1\r\n"
						"Host: localhost\r\n"
						"Connection: close\r\n\r\n",
						(int)(end - path), path);
					(void)!write(upfd, req, strlen(req));
					relay_bidirectional(cfd, upfd);
					close(upfd);
				}
			}
		}
		close(cfd);
	}
	return NULL;
}

static void clear_proxy_env(void)
{
	unsetenv("SOIE_PROXY");
	unsetenv("SOIE_NO_PROXY");
	unsetenv("ALL_PROXY");
	unsetenv("all_proxy");
	unsetenv("HTTPS_PROXY");
	unsetenv("https_proxy");
	unsetenv("HTTP_PROXY");
	unsetenv("http_proxy");
	unsetenv("NO_PROXY");
	unsetenv("no_proxy");
	net_proxy_set(NULL);
	net_no_proxy_set(NULL);
	net_proxy_apply_settings("", "");
}

static void test_proxy_support(void)
{
	struct proxy_cfg px;
	struct mock_origin_srv origin;
	struct mock_socks5_srv socks;
	struct mock_http_proxy_srv hprox;
	int origin_port = 0, socks_port = 0, hprox_port = 0;
	pthread_t t_origin, t_socks, t_hprox;
	char pbuf[256], url[256], port_str[16];

	/* 1. URL parser unit tests */
	CHECK(proxy_parse_url("socks5h://alice:p%40ss@127.0.0.1:9050", &px) == 0);
	CHECK(px.type == PROXY_SOCKS5H);
	CHECK(!strcmp(px.host, "127.0.0.1") && !strcmp(px.port, "9050"));
	CHECK(px.has_auth && !strcmp(px.user, "alice") && !strcmp(px.pass, "p@ss"));

	CHECK(proxy_parse_url("socks5://[::1]:1080", &px) == 0);
	CHECK(px.type == PROXY_SOCKS5 && !strcmp(px.host, "::1") && !strcmp(px.port, "1080"));
	CHECK(!px.has_auth);

	CHECK(proxy_parse_url("http://proxy.local:8080/", &px) == 0);
	CHECK(px.type == PROXY_HTTP && !strcmp(px.host, "proxy.local") && !strcmp(px.port, "8080"));

	CHECK(proxy_parse_url("127.0.0.1:3128", &px) == 0);
	CHECK(px.type == PROXY_HTTP && !strcmp(px.host, "127.0.0.1") && !strcmp(px.port, "3128"));

	CHECK(proxy_parse_url("none", &px) == 0 && px.type == PROXY_NONE);
	CHECK(proxy_parse_url("direct", &px) == 0 && px.type == PROXY_NONE);
	CHECK(proxy_parse_url("", &px) == 0 && px.type == PROXY_NONE);

	CHECK(proxy_parse_url("ftp://127.0.0.1:21", &px) < 0);
	CHECK(proxy_parse_url("http://127.0.0.1:99999", &px) < 0);
	CHECK(proxy_parse_url("socks5://u%0D:p@127.0.0.1:1080", &px) < 0);
	CHECK(proxy_parse_url("http://127.0.0.1:8080/badpath", &px) < 0);

	/* 2. NO_PROXY matching unit tests */
	CHECK(proxy_no_proxy_match("*", "any.example.com", "443") == 1);
	{
		const char *np = "localhost, 127.0.0.1, .example.com, internal.corp:8080, 10.0.0.0/8, fc00::/7";
		CHECK(proxy_no_proxy_match(np, "localhost", "80") == 1);
		CHECK(proxy_no_proxy_match(np, "127.0.0.1", "443") == 1);
		CHECK(proxy_no_proxy_match(np, "example.com", "443") == 1);
		CHECK(proxy_no_proxy_match(np, "api.example.com", "443") == 1);
		CHECK(proxy_no_proxy_match(np, "notexample.com", "443") == 0);
		CHECK(proxy_no_proxy_match(np, "internal.corp", "8080") == 1);
		CHECK(proxy_no_proxy_match(np, "internal.corp", "443") == 0);
		CHECK(proxy_no_proxy_match(np, "10.25.30.40", "80") == 1);
		CHECK(proxy_no_proxy_match(np, "11.0.0.1", "80") == 0);
		CHECK(proxy_no_proxy_match(np, "fc12::1", "443") == 1);
		CHECK(proxy_no_proxy_match(np, "2001:db8::1", "443") == 0);
	}

	/* 3. Env var & override precedence tests */
	clear_proxy_env();
	setenv("ALL_PROXY", "socks5h://127.0.0.1:1080", 1);
	CHECK(proxy_resolve("https", "example.com", "443", &px) == 0 && px.type == PROXY_SOCKS5H);
	CHECK(proxy_resolve("http", "example.com", "80", &px) == 0 && px.type == PROXY_SOCKS5H);
	CHECK(proxy_resolve("wss", "example.com", "443", &px) == 0 && px.type == PROXY_SOCKS5H);

	setenv("HTTPS_PROXY", "http://127.0.0.1:8080", 1);
	CHECK(proxy_resolve("https", "example.com", "443", &px) == 0 && px.type == PROXY_HTTP && !strcmp(px.port, "8080"));
	CHECK(proxy_resolve("wss", "example.com", "443", &px) == 0 && px.type == PROXY_HTTP && !strcmp(px.port, "8080"));
	CHECK(proxy_resolve("http", "example.com", "80", &px) == 0 && px.type == PROXY_SOCKS5H);

	setenv("HTTP_PROXY", "http://127.0.0.1:3128", 1);
	CHECK(proxy_resolve("http", "example.com", "80", &px) == 0 && px.type == PROXY_HTTP && !strcmp(px.port, "3128"));
	CHECK(proxy_resolve("ws", "example.com", "80", &px) == 0 && px.type == PROXY_HTTP && !strcmp(px.port, "3128"));

	setenv("NO_PROXY", "bypass.test", 1);
	CHECK(proxy_resolve("https", "bypass.test", "443", &px) == 0 && px.type == PROXY_NONE);
	CHECK(proxy_resolve("https", "other.test", "443", &px) == 0 && px.type == PROXY_HTTP);

	CHECK(net_proxy_set("none") == 0);
	CHECK(proxy_resolve("https", "other.test", "443", &px) == 0 && px.type == PROXY_NONE);
	clear_proxy_env();

	/* 4. Live loopback end-to-end SOCKS5 + HTTP forward + HTTP CONNECT tests */
	memset(&origin, 0, sizeof(origin));
	memset(&socks, 0, sizeof(socks));
	memset(&hprox, 0, sizeof(hprox));
	origin.listen_fd = make_listen_loopback(&origin_port);
	socks.listen_fd = make_listen_loopback(&socks_port);
	hprox.listen_fd = make_listen_loopback(&hprox_port);
	CHECK(origin.listen_fd >= 0 && socks.listen_fd >= 0 && hprox.listen_fd >= 0);
	if (origin.listen_fd < 0 || socks.listen_fd < 0 || hprox.listen_fd < 0)
		return;
	socks.origin_port = origin_port;
	hprox.origin_port = origin_port;
	snprintf(port_str, sizeof(port_str), "%d", origin_port);

	pthread_create(&t_origin, NULL, origin_srv_thread, &origin);
	pthread_create(&t_socks, NULL, socks5_srv_thread, &socks);
	pthread_create(&t_hprox, NULL, http_proxy_srv_thread, &hprox);

	/* 4a. SOCKS5h remote DNS (unresolvable .invalid domain) + SOIE_REQ_NO_LAN */
	snprintf(pbuf, sizeof(pbuf), "socks5h://127.0.0.1:%d", socks_port);
	setenv("ALL_PROXY", pbuf, 1);
	snprintf(url, sizeof(url), "http://proxy-test.invalid:%d/socks5-ok", origin_port);
	{
		soie_request rq;
		struct response r;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_LAN | SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) == 0);
		CHECK(r.status == 200);
		CHECK(r.level == NET_PUBLIC);
		CHECK(r.body && !strcmp(r.body, "ORIGIN:/socks5-ok"));
		CHECK(socks.hits >= 1 && socks.last_atyp == 0x03);
		CHECK(!strcmp(socks.last_host, "proxy-test.invalid"));
		response_free(&r);
	}

	/* 4b. Private network guard: public page must NOT reach 127.0.0.1 via proxy */
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/ssrf", origin_port);
	{
		soie_request rq;
		struct response r;
		int prev_hits = socks.hits;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_LAN | SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) < 0);
		CHECK(socks.hits == prev_hits);
		response_free(&r);
	}

	/* 4c. SOCKS5 RFC 1929 username/password auth (wrong fails, right succeeds) */
	socks.require_auth = 1;
	snprintf(pbuf, sizeof(pbuf), "socks5h://alice:wrong@127.0.0.1:%d", socks_port);
	setenv("ALL_PROXY", pbuf, 1);
	snprintf(url, sizeof(url), "http://proxy-test.invalid:%d/socks5-auth-bad", origin_port);
	{
		soie_request rq;
		struct response r;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) < 0);
		response_free(&r);
	}
	snprintf(pbuf, sizeof(pbuf), "socks5h://alice:s3cr3t@127.0.0.1:%d", socks_port);
	setenv("ALL_PROXY", pbuf, 1);
	snprintf(url, sizeof(url), "http://proxy-test.invalid:%d/socks5-auth-ok", origin_port);
	{
		soie_request rq;
		struct response r;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) == 0);
		CHECK(r.status == 200 && r.body && !strcmp(r.body, "ORIGIN:/socks5-auth-ok"));
		response_free(&r);
	}

	/* 4d. NO_PROXY bypasses SOCKS5 and hits origin directly */
	setenv("NO_PROXY", "127.0.0.1", 1);
	snprintf(url, sizeof(url), "http://127.0.0.1:%d/direct-bypass", origin_port);
	{
		soie_request rq;
		struct response r;
		int prev_socks = socks.hits;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) == 0);
		CHECK(r.status == 200 && r.body && !strcmp(r.body, "ORIGIN:/direct-bypass"));
		CHECK(socks.hits == prev_socks);
		response_free(&r);
	}
	unsetenv("NO_PROXY");

	/* 4e. WebSocket raw TCP tunnel (net_conn_open) over SOCKS5h with auth */
	{
		char err[128], buf[64];
		struct net_conn *nc = net_conn_open("proxy-test.invalid", port_str, 0, 0, err, sizeof(err));
		CHECK(nc != NULL);
		if (nc) {
			long k;
			CHECK(net_conn_write(nc, "PING-TUNNEL\n", 12) == 0);
			k = net_conn_read(nc, buf, sizeof(buf) - 1, 2000);
			CHECK(k > 0);
			if (k > 0) {
				buf[k] = '\0';
				CHECK(!strcmp(buf, "PONG-TUNNEL\n"));
			}
			net_conn_close(nc);
		}
	}

	/* 4f. HTTP forward proxy with Basic auth (wrong -> 407, right -> 200) */
	clear_proxy_env();
	snprintf(pbuf, sizeof(pbuf), "http://bob:wrong@127.0.0.1:%d", hprox_port);
	setenv("HTTP_PROXY", pbuf, 1);
	snprintf(url, sizeof(url), "http://proxy-test.invalid:%d/http-fwd-bad", origin_port);
	{
		soie_request rq;
		struct response r;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) == 0 && r.status == 407);
		response_free(&r);
	}
	snprintf(pbuf, sizeof(pbuf), "http://bob:pw@127.0.0.1:%d", hprox_port);
	setenv("HTTP_PROXY", pbuf, 1);
	snprintf(url, sizeof(url), "http://proxy-test.invalid:%d/http-fwd-ok", origin_port);
	{
		soie_request rq;
		struct response r;
		memset(&rq, 0, sizeof(rq));
		memset(&r, 0, sizeof(r));
		rq.url = url;
		rq.flags = SOIE_REQ_NO_COOKIES;
		CHECK(net_fetch(&rq, &r) == 0);
		CHECK(r.status == 200 && r.body && !strcmp(r.body, "ORIGIN:/http-fwd-ok"));
		CHECK(hprox.forward_hits >= 1);
		response_free(&r);
	}

	/* 4g. HTTP CONNECT tunnel (used by HTTPS / WSS / WS) via net_conn_open */
	{
		char err[128], buf[64];
		struct net_conn *nc = net_conn_open("proxy-test.invalid", port_str, 0, 0, err, sizeof(err));
		CHECK(nc != NULL);
		if (nc) {
			long k;
			CHECK(hprox.connect_hits >= 1);
			CHECK(net_conn_write(nc, "PING-TUNNEL\n", 12) == 0);
			k = net_conn_read(nc, buf, sizeof(buf) - 1, 2000);
			CHECK(k > 0);
			if (k > 0) {
				buf[k] = '\0';
				CHECK(!strcmp(buf, "PONG-TUNNEL\n"));
			}
			net_conn_close(nc);
		}
	}

	origin.stop = 1;
	socks.stop = 1;
	hprox.stop = 1;
	pthread_join(t_origin, NULL);
	pthread_join(t_socks, NULL);
	pthread_join(t_hprox, NULL);
	close(origin.listen_fd);
	close(socks.listen_fd);
	close(hprox.listen_fd);
	clear_proxy_env();
}

int main(void)
{
	const char *tmpbase = getenv("TMPDIR");
	char tmpdir[256];
	char *made;

	if (!tmpbase || !*tmpbase)
		tmpbase = "/tmp";
	snprintf(tmpdir, sizeof(tmpdir), "%s/tgs_platform_test_XXXXXX", tmpbase);
	made = mkdtemp(tmpdir);

	CHECK(made != NULL);
	if (made)
		setenv("SOIE_STORAGE", made, 1);

	test_h2_hpack();
	{
		int trc = net_tls_resume_selftest();
		if (trc != 0)
			fprintf(stderr, "net_tls_resume_selftest() returned %d\n", trc);
		CHECK(trc == 0);
	}
	{
		int drc = net_dns_cache_selftest();
		if (drc != 0)
			fprintf(stderr, "net_dns_cache_selftest() returned %d\n", drc);
		CHECK(drc == 0);
	}
	test_proxy_support();
	CHECK(soie_ext_load("./ext/script.so") == 0);
	test_storage_event_sync();
	test_intl_persian_and_locales();
	test_service_worker();

	if (made)
		rm_rf_tmp(made);

	if (failures) {
		fprintf(stderr, "test_platform: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_platform: all checks passed (HTTP/2+HPACK, TLS Resume, DNS Cache, Proxy SOCKS5/HTTP CONNECT, StorageEvent, Intl/Persian, ServiceWorker)\n");
	return 0;
}
