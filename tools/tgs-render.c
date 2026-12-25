/*
 * tgs-render.c — TGS (Text Graphic Soie) headless single-frame terminal renderer.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <soie/soie.h>
#include "term_render.h"

static int local_fetch(void *data, const char *url, char **buf, size_t *len) {
	(void)data;
	if (!url || strncmp(url, "file://", 7) != 0)
		return -1;
	const char *path = url + 7;
	char clean[4096];
	size_t n = strcspn(path, "?#");
	if (n >= sizeof(clean))
		return -1;
	memcpy(clean, path, n);
	clean[n] = '\0';

	OctByteBuf raw;
	oct_buf_init(&raw);
	if (oct_read_entire_file(clean, &raw) != 0) {
		oct_buf_free(&raw);
		return -1;
	}
	if (oct_buf_push_u8(&raw, '\0') != 0) {
		oct_buf_free(&raw);
		return -1;
	}
	*buf = (char *)raw.data;
	*len = raw.len - 1;
	return 0;
}

static void usage(const char *prog) {
	fprintf(stderr,
		"Usage: %s [options] <file.html>\n"
		"  --cols N               Terminal columns (default 100)\n"
		"  --rows N               Terminal rows (default 36; 0 = full page height)\n"
		"  --cell WxH             CSS px per cell (default 4x8)\n"
		"  --zoom F               Page zoom factor (default 1.0)\n"
		"  --mode <spec>          Image filter spec (default rgb2-fast-24c)\n"
		"  --glyph <mode>         Glyph mode: octant (default) | braille | sextant | quadrant | halfblock [env: TGS_GLYPH]\n"
		"  --text-mode <m>        octant (engine raster; --font uses liboctant TTF) | native\n"
		"  --font <path.ttf>      External TTF override via separate liboctant TTF engine\n"
		"  --font-size <px>       Force Octant-TTF size in px (default 0 = CSS em)\n"
		"  --font-scale <mult>    Octant-TTF scale multiplier (default 1.0)\n"
		"  --no-shape             Disable pure-C99 Persian/Arabic shaping in native mode\n"
		"  --dark                 prefers-color-scheme: dark\n"
		"  -o <out.ansi>          Write ANSI output to file instead of stdout\n",
		prog);
}

int main(int argc, char **argv) {
	const char *html_path = NULL;
	const char *out_path = NULL;
	const char *font_path = NULL;
	const char *mode_s = "rgb2-fast-24c";
	const char *glyph_s = NULL;
	const char *tmode_s = NULL;
	size_t cols = 100, rows = 36;
	int cell_w = 4, cell_h = 8;
	int font_px = 0;
	float font_sc = 1.0f;
	float zoom = 1.0f;
	int dark = 0;
	bool shape_dumb = false;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
			return 0;
		} else if (strcmp(argv[i], "--cols") == 0 && i + 1 < argc) {
			cols = (size_t)atoi(argv[++i]);
		} else if (strcmp(argv[i], "--rows") == 0 && i + 1 < argc) {
			rows = (size_t)atoi(argv[++i]);
		} else if (strcmp(argv[i], "--cell") == 0 && i + 1 < argc) {
			int w = 0, h = 0;
			if (sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 2 && h >= 4) {
				cell_w = w; cell_h = h;
			}
		} else if (strcmp(argv[i], "--zoom") == 0 && i + 1 < argc) {
			float z = strtof(argv[++i], NULL);
			if (z >= 0.2f && z <= 6.0f) zoom = z;
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			mode_s = argv[++i];
		} else if (strcmp(argv[i], "--glyph") == 0 && i + 1 < argc) {
			glyph_s = argv[++i];
		} else if (strncmp(argv[i], "--glyph=", 8) == 0) {
			glyph_s = argv[i] + 8;
		} else if (strcmp(argv[i], "--text-mode") == 0 && i + 1 < argc) {
			tmode_s = argv[++i];
		} else if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) {
			font_path = argv[++i];
		} else if ((strcmp(argv[i], "--font-size") == 0 || strcmp(argv[i], "--size") == 0) && i + 1 < argc) {
			font_px = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--font-scale") == 0 && i + 1 < argc) {
			float sc = strtof(argv[++i], NULL);
			if (sc > 0.1f && sc <= 8.0f) font_sc = sc;
		} else if (strcmp(argv[i], "--shape") == 0) {
			shape_dumb = true;
		} else if (strcmp(argv[i], "--no-shape") == 0) {
			shape_dumb = false;
		} else if (strcmp(argv[i], "--dark") == 0) {
			dark = 1;
		} else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
			out_path = argv[++i];
		} else if (argv[i][0] != '-') {
			html_path = argv[i];
		}
	}

	if (!html_path) {
		usage(argv[0]);
		return 1;
	}
	if (cols < 10) cols = 80;

	char abs_path[PATH_MAX];
	char base_url[PATH_MAX + 16];
	if (realpath(html_path, abs_path)) {
		snprintf(base_url, sizeof(base_url), "file://%s", abs_path);
	} else {
		snprintf(base_url, sizeof(base_url), "file://%s", html_path);
	}

	OctByteBuf html;
	oct_buf_init(&html);
	if (oct_read_entire_file(html_path, &html) != 0) {
		fprintf(stderr, "Cannot read %s\n", html_path);
		return 1;
	}

	soie_node *doc = soie_html_parse((const char *)html.data, html.len, NULL);
	oct_buf_free(&html);
	if (!doc) {
		fprintf(stderr, "HTML parse failed\n");
		return 1;
	}

	TermRenderer tr;
	term_renderer_init(&tr);
	tr.cell_px_w = cell_w;
	tr.cell_px_h = cell_h;
	tr.font_size = font_px;
	tr.font_scale = font_sc;
	tr.shape_dumb_term = shape_dumb;

	if (oct_str_eq_ci(mode_s, "auto")) {
		tr.img_spec = oct_img_resolve_auto_spec();
	} else {
		const OctImgSpec *sp = oct_img_find_spec(mode_s);
		if (sp) tr.img_spec = *sp;
	}
	if (glyph_s) {
		OctGlyphMode gm = OCT_GLYPH_OCTANT;
		if (oct_parse_glyph_mode(glyph_s, &gm) != 0) {
			fprintf(stderr, "Invalid --glyph mode: %s (expected octant|braille|sextant|quadrant|halfblock)\n", glyph_s);
			term_renderer_free(&tr);
			soie_node_free(doc);
			return 1;
		}
		term_renderer_set_glyph_mode(&tr, gm);
	}
	if (font_path)
		term_renderer_load_font(&tr, font_path);
	if (tmode_s) {
		tr.text_mode = oct_str_eq_ci(tmode_s, "native")
			? TERM_TEXT_NATIVE : TERM_TEXT_OCTANT;
	}
	term_renderer_sync_soie_metrics(&tr);

	int vp_w = (int)cols * cell_w;
	int vp_h = (rows > 0 ? (int)rows : 40) * cell_h;

	soie_style_options opts;
	memset(&opts, 0, sizeof(opts));
	opts.width = vp_w;
	opts.height = vp_h;
	opts.dark = dark;
	opts.zoom = zoom;
	opts.base_url = base_url;
	opts.fetch = local_fetch;

	soie_style_document(doc, &opts);
	soie_layout_document(doc, vp_w, vp_h);

	if (rows == 0) {
		float dh = soie_layout_height(doc);
		rows = (size_t)((dh + (float)cell_h - 1.0f) / (float)cell_h);
		if (rows < 4) rows = 4;
		if (rows > 400) rows = 400;
	}

	OctCellGrid grid;
	if (oct_grid_init(&grid, cols, rows) != 0) {
		term_renderer_free(&tr);
		soie_node_free(doc);
		return 1;
	}

	if (term_renderer_paint_doc(&tr, doc, 0, 0, &grid, 0, 0, cols, rows) != 0) {
		fprintf(stderr, "Render failed\n");
		oct_grid_free(&grid);
		term_renderer_free(&tr);
		soie_node_free(doc);
		return 1;
	}

	OctByteBuf ansi;
	oct_buf_init(&ansi);
	int rc = oct_grid_render_ansi(&grid, tr.img_spec.color_mode, false, true, &ansi);
	if (rc == 0 && ansi.len > 0) {
		FILE *out = out_path ? fopen(out_path, "wb") : stdout;
		if (out) {
			fwrite(ansi.data, 1, ansi.len, out);
			if (out_path) fclose(out);
			else fflush(stdout);
		} else {
			rc = -1;
		}
	}

	oct_buf_free(&ansi);
	oct_grid_free(&grid);
	term_renderer_free(&tr);
	soie_node_free(doc);
	return rc == 0 ? 0 : 1;
}
