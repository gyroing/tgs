/*
 * file_browser.c — TGS native-font TUI modal File Browser (Open / Upload / Drop / Save As).
 * Pure C99, POSIX, zero GUI/compositor dependencies.
 *
 * SPDX-License-Identifier: CC-BY-4.0
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "file_browser.h"
#include "octant_edit.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
	char      name[256];
	bool      is_dir;
	long long size;
} FbEntry;

typedef struct {
	FbEntry *items;
	size_t   count;
	size_t   cap;
} FbList;

static long long fb_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void fb_list_free(FbList *l) {
	free(l->items);
	l->items = NULL;
	l->count = 0;
	l->cap = 0;
}

static void fb_list_push(FbList *l, const char *name, bool is_dir, long long size) {
	if (l->count >= l->cap) {
		size_t ncap = l->cap ? l->cap * 2 : 64;
		FbEntry *ni = (FbEntry *)realloc(l->items, ncap * sizeof(FbEntry));
		if (!ni) return;
		l->items = ni;
		l->cap = ncap;
	}
	FbEntry *e = &l->items[l->count++];
	snprintf(e->name, sizeof(e->name), "%s", name);
	e->is_dir = is_dir;
	e->size = size;
}

static int fb_entry_cmp(const void *a, const void *b) {
	const FbEntry *ea = (const FbEntry *)a;
	const FbEntry *eb = (const FbEntry *)b;
	if (strcmp(ea->name, "..") == 0) return -1;
	if (strcmp(eb->name, "..") == 0) return 1;
	if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
	return strcasecmp(ea->name, eb->name);
}

static void fb_join_path(const char *dir, const char *name, char *out, size_t out_sz) {
	if (!out || out_sz == 0) return;
	if (!name || !name[0]) {
		snprintf(out, out_sz, "%s", dir && dir[0] ? dir : "/");
		return;
	}
	if (name[0] == '/') {
		snprintf(out, out_sz, "%s", name);
		return;
	}
	if (name[0] == '~' && (name[1] == '/' || name[1] == '\0')) {
		const char *home = getenv("HOME");
		if (home && home[0]) {
			snprintf(out, out_sz, "%s%s", home, name + 1);
			return;
		}
	}
	size_t dlen = dir ? strlen(dir) : 0;
	if (dlen == 0) {
		snprintf(out, out_sz, "%s", name);
	} else if (dir[dlen - 1] == '/') {
		snprintf(out, out_sz, "%s%s", dir, name);
	} else {
		snprintf(out, out_sz, "%s/%s", dir, name);
	}
}

static void fb_normalize_dir(const char *in, char *out, size_t out_sz) {
	char resolved[PATH_MAX];
	if (in && in[0] && realpath(in, resolved)) {
		snprintf(out, out_sz, "%s", resolved);
		return;
	}
	if (in && in[0]) {
		snprintf(out, out_sz, "%s", in);
		return;
	}
	if (getcwd(resolved, sizeof(resolved))) {
		snprintf(out, out_sz, "%s", resolved);
		return;
	}
	const char *home = getenv("HOME");
	snprintf(out, out_sz, "%s", (home && home[0]) ? home : "/");
}

static void fb_parent_dir(const char *dir, char *out, size_t out_sz) {
	char tmp[PATH_MAX];
	snprintf(tmp, sizeof(tmp), "%s", dir);
	size_t n = strlen(tmp);
	while (n > 1 && tmp[n - 1] == '/')
		tmp[--n] = '\0';
	char *slash = strrchr(tmp, '/');
	if (!slash) {
		snprintf(out, out_sz, "/");
	} else if (slash == tmp) {
		snprintf(out, out_sz, "/");
	} else {
		*slash = '\0';
		snprintf(out, out_sz, "%s", tmp);
	}
}

static bool fb_path_is_dir(const char *path) {
	struct stat st;
	return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool fb_path_exists(const char *path) {
	struct stat st;
	return path && path[0] && stat(path, &st) == 0;
}

static void fb_format_size(long long sz, char *out, size_t out_sz) {
	if (sz < 0) {
		snprintf(out, out_sz, "?");
	} else if (sz < 1024LL) {
		snprintf(out, out_sz, "%lld B", sz);
	} else if (sz < 1024LL * 1024LL) {
		snprintf(out, out_sz, "%.1f KB", (double)sz / 1024.0);
	} else if (sz < 1024LL * 1024LL * 1024LL) {
		snprintf(out, out_sz, "%.1f MB", (double)sz / (1024.0 * 1024.0));
	} else {
		snprintf(out, out_sz, "%.2f GB", (double)sz / (1024.0 * 1024.0 * 1024.0));
	}
}

void tgs_fb_auto_free_name(
	const char *dir,
	const char *name,
	char *out_name,
	size_t out_name_size
) {
	if (!out_name || out_name_size == 0) return;
	if (!name || !name[0]) name = "file";

	const char *dot = strrchr(name, '.');
	int base_len = (dot && dot != name) ? (int)(dot - name) : (int)strlen(name);
	const char *ext = (dot && dot != name) ? dot : "";

	char candidate[512];
	char full[PATH_MAX];
	snprintf(candidate, sizeof(candidate), "%s", name);
	fb_join_path(dir, candidate, full, sizeof(full));
	if (!fb_path_exists(full)) {
		snprintf(out_name, out_name_size, "%s", candidate);
		return;
	}
	for (int i = 1; i < 10000; i++) {
		snprintf(candidate, sizeof(candidate), "%.*s-%d%s", base_len, name, i, ext);
		fb_join_path(dir, candidate, full, sizeof(full));
		if (!fb_path_exists(full)) {
			snprintf(out_name, out_name_size, "%s", candidate);
			return;
		}
	}
	snprintf(out_name, out_name_size, "%.*s-new%s", base_len, name, ext);
}

static void fb_load_dir(FbList *list, const char *dir, bool show_hidden) {
	fb_list_free(list);
	if (strcmp(dir, "/") != 0) {
		fb_list_push(list, "..", true, 0);
	}
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		const char *n = de->d_name;
		if (strcmp(n, ".") == 0 || strcmp(n, "..") == 0) continue;
		if (!show_hidden && n[0] == '.') continue;
		char full[PATH_MAX];
		fb_join_path(dir, n, full, sizeof(full));
		struct stat st;
		bool is_dir = false;
		long long sz = 0;
		if (stat(full, &st) == 0) {
			is_dir = S_ISDIR(st.st_mode);
			sz = is_dir ? 0 : (long long)st.st_size;
		}
		fb_list_push(list, n, is_dir, sz);
	}
	closedir(d);
	if (list->count > 1) {
		qsort(list->items, list->count, sizeof(FbEntry), fb_entry_cmp);
	}
}

static void fb_draw_box(
	OctCellGrid *g,
	int x, int y, int w, int h,
	const char *title,
	const uint8_t fg[3], const uint8_t bg[3],
	const uint8_t brd[3]
) {
	if (w < 6 || h < 5) return;
	oct_grid_fill_rect(g, x, y, w, h, ' ', fg, bg, 0);
	for (int c = x + 1; c < x + w - 1; c++) {
		OctCell top = { 0x2500u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
		oct_grid_put_cell(g, (size_t)c, (size_t)y, &top);
		oct_grid_put_cell(g, (size_t)c, (size_t)(y + h - 1), &top);
	}
	for (int r = y + 1; r < y + h - 1; r++) {
		OctCell side = { 0x2502u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
		oct_grid_put_cell(g, (size_t)x, (size_t)r, &side);
		oct_grid_put_cell(g, (size_t)(x + w - 1), (size_t)r, &side);
	}
	OctCell tl = { 0x250Cu, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	OctCell tr = { 0x2510u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	OctCell bl = { 0x2514u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	OctCell br = { 0x2518u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	oct_grid_put_cell(g, (size_t)x, (size_t)y, &tl);
	oct_grid_put_cell(g, (size_t)(x + w - 1), (size_t)y, &tr);
	oct_grid_put_cell(g, (size_t)x, (size_t)(y + h - 1), &bl);
	oct_grid_put_cell(g, (size_t)(x + w - 1), (size_t)(y + h - 1), &br);

	if (title && title[0]) {
		char hdr[256];
		snprintf(hdr, sizeof(hdr), " %s ", title);
		oct_grid_draw_native_text(g, x + 2, y, w - 4, hdr, fg, bg, OCT_CELL_BOLD);
	}
}

static void fb_draw_hline(OctCellGrid *g, int x, int y, int w, const uint8_t brd[3], const uint8_t bg[3]) {
	OctCell lc = { 0x251Cu, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	OctCell rc = { 0x2524u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	OctCell mc = { 0x2500u, {0}, 0, {brd[0], brd[1], brd[2]}, {bg[0], bg[1], bg[2]}, OCT_CELL_HAS_FG | OCT_CELL_HAS_BG };
	oct_grid_put_cell(g, (size_t)x, (size_t)y, &lc);
	for (int c = x + 1; c < x + w - 1; c++)
		oct_grid_put_cell(g, (size_t)c, (size_t)y, &mc);
	oct_grid_put_cell(g, (size_t)(x + w - 1), (size_t)y, &rc);
}

static void fb_present(const OctCellGrid *canvas, OctCellGrid *prev_grid, OctColorMode mode) {
	OctByteBuf frame;
	oct_buf_init(&frame);
	if (oct_grid_render_ansi_diff(canvas, prev_grid, mode, true, &frame) == 0 && frame.len > 0) {
		size_t sent = 0;
		while (sent < frame.len) {
			ssize_t n = write(STDOUT_FILENO, frame.data + sent, frame.len - sent);
			if (n <= 0) {
				if (n < 0 && errno == EINTR) continue;
				break;
			}
			sent += (size_t)n;
		}
	}
	oct_buf_free(&frame);
}

int tgs_file_browser_run(
	const OctCellGrid *backdrop,
	OctCellGrid *prev_grid,
	const TgsFbOptions *opts,
	char *out_path,
	size_t out_path_size,
	char *out_last_dir,
	size_t out_last_dir_size
) {
	if (!backdrop || !backdrop->cells || !opts || !out_path || out_path_size == 0)
		return 0;

	char cur_dir[PATH_MAX];
	if (opts->initial_dir && opts->initial_dir[0] && fb_path_is_dir(opts->initial_dir)) {
		fb_normalize_dir(opts->initial_dir, cur_dir, sizeof(cur_dir));
	} else {
		fb_normalize_dir(NULL, cur_dir, sizeof(cur_dir));
	}

	bool is_save = (opts->mode == TGS_FB_SAVE_AS);
	bool show_hidden = false;
	bool focus_name = is_save;
	bool dup_prompt = false;
	char dup_full[PATH_MAX] = {0};
	char dup_auto_name[512] = {0};
	char err_msg[256] = {0};

	OctEditWidget name_box;
	oct_ed_widget_init(&name_box, true);
	name_box.layout = OCT_ED_LAYOUT_EN;
	name_box.shape_for_dumb_term = false;
	if (opts->suggested_name && opts->suggested_name[0]) {
		oct_ed_doc_set_text(&name_box.doc, opts->suggested_name, strlen(opts->suggested_name));
		name_box.doc.cur.off = strlen(opts->suggested_name);
	}

	FbList list = {0};
	fb_load_dir(&list, cur_dir, show_hidden);
	int sel = 0;
	int scroll = 0;

	if (opts->suggested_name && opts->suggested_name[0]) {
		for (size_t i = 0; i < list.count; i++) {
			if (!list.items[i].is_dir && strcmp(list.items[i].name, opts->suggested_name) == 0) {
				sel = (int)i;
				break;
			}
		}
	}

	OctCellGrid canvas;
	if (oct_grid_init(&canvas, backdrop->cols, backdrop->rows) != 0) {
		fb_list_free(&list);
		oct_ed_widget_free(&name_box);
		return 0;
	}

	long long last_click_ms = 0;
	int last_click_idx = -1;
	int result = -1;

	while (result < 0) {
		memcpy(canvas.cells, backdrop->cells, canvas.cols * canvas.rows * sizeof(OctCell));

		int cols = (int)canvas.cols;
		int rows = (int)canvas.rows;
		int mw = cols - 4;
		if (mw > 84) mw = 84;
		if (mw < 38) mw = cols;
		int mh = rows - 4;
		if (mh > 26) mh = 26;
		if (mh < 12) mh = rows;
		int mx = (cols - mw) / 2;
		int my = (rows - mh) / 2;
		if (mx < 0) mx = 0;
		if (my < 0) my = 0;

		uint8_t bg[3], fg[3], brd[3], hdr_bg[3], hdr_fg[3], dim_fg[3];
		uint8_t dir_fg[3], sel_bg[3], sel_fg[3], inp_bg[3], inp_bg_foc[3], inp_fg[3];
		uint8_t btn_bg[3], btn_fg[3], btn_c_bg[3], warn_bg[3], warn_fg[3];
		if (opts->dark_mode) {
			uint8_t t_bg[3] = {20, 24, 34}, t_fg[3] = {232, 236, 245}, t_brd[3] = {86, 150, 235};
			uint8_t t_hbg[3] = {30, 38, 54}, t_hfg[3] = {190, 215, 248}, t_dim[3] = {145, 155, 175};
			uint8_t t_dir[3] = {120, 195, 255}, t_sbg[3] = {42, 92, 168}, t_sfg[3] = {255, 255, 255};
			uint8_t t_ibg[3] = {34, 39, 52}, t_ibf[3] = {44, 58, 86}, t_ifg[3] = {255, 255, 255};
			uint8_t t_bbg[3] = {36, 118, 72}, t_bfg[3] = {255, 255, 255}, t_cbg[3] = {74, 80, 96};
			uint8_t t_wbg[3] = {145, 72, 16}, t_wfg[3] = {255, 245, 215};
			memcpy(bg, t_bg, 3); memcpy(fg, t_fg, 3); memcpy(brd, t_brd, 3);
			memcpy(hdr_bg, t_hbg, 3); memcpy(hdr_fg, t_hfg, 3); memcpy(dim_fg, t_dim, 3);
			memcpy(dir_fg, t_dir, 3); memcpy(sel_bg, t_sbg, 3); memcpy(sel_fg, t_sfg, 3);
			memcpy(inp_bg, t_ibg, 3); memcpy(inp_bg_foc, t_ibf, 3); memcpy(inp_fg, t_ifg, 3);
			memcpy(btn_bg, t_bbg, 3); memcpy(btn_fg, t_bfg, 3); memcpy(btn_c_bg, t_cbg, 3);
			memcpy(warn_bg, t_wbg, 3); memcpy(warn_fg, t_wfg, 3);
		} else {
			uint8_t t_bg[3] = {246, 248, 252}, t_fg[3] = {24, 30, 42}, t_brd[3] = {42, 102, 188};
			uint8_t t_hbg[3] = {228, 236, 248}, t_hfg[3] = {26, 56, 108}, t_dim[3] = {95, 105, 125};
			uint8_t t_dir[3] = {24, 88, 178}, t_sbg[3] = {38, 106, 206}, t_sfg[3] = {255, 255, 255};
			uint8_t t_ibg[3] = {232, 236, 244}, t_ibf[3] = {255, 255, 255}, t_ifg[3] = {15, 20, 30};
			uint8_t t_bbg[3] = {30, 125, 68}, t_bfg[3] = {255, 255, 255}, t_cbg[3] = {195, 202, 214};
			uint8_t t_wbg[3] = {184, 92, 12}, t_wfg[3] = {255, 252, 235};
			memcpy(bg, t_bg, 3); memcpy(fg, t_fg, 3); memcpy(brd, t_brd, 3);
			memcpy(hdr_bg, t_hbg, 3); memcpy(hdr_fg, t_hfg, 3); memcpy(dim_fg, t_dim, 3);
			memcpy(dir_fg, t_dir, 3); memcpy(sel_bg, t_sbg, 3); memcpy(sel_fg, t_sfg, 3);
			memcpy(inp_bg, t_ibg, 3); memcpy(inp_bg_foc, t_ibf, 3); memcpy(inp_fg, t_ifg, 3);
			memcpy(btn_bg, t_bbg, 3); memcpy(btn_fg, t_bfg, 3); memcpy(btn_c_bg, t_cbg, 3);
			memcpy(warn_bg, t_wbg, 3); memcpy(warn_fg, t_wfg, 3);
		}

		const char *def_title =
			(opts->mode == TGS_FB_SAVE_AS)     ? "Save File As" :
			(opts->mode == TGS_FB_UPLOAD_FILE) ? "Upload File" :
			(opts->mode == TGS_FB_DROP_FILE)   ? "Drop / Upload File Here" :
			                                     "Open Local File";
		char title_buf[192];
		if (opts->accept_hint && opts->accept_hint[0]) {
			snprintf(title_buf, sizeof(title_buf), "%s [%s]",
				opts->title && opts->title[0] ? opts->title : def_title,
				opts->accept_hint);
		} else {
			snprintf(title_buf, sizeof(title_buf), "%s",
				opts->title && opts->title[0] ? opts->title : def_title);
		}

		fb_draw_box(&canvas, mx, my, mw, mh, title_buf, fg, bg, brd);

		int inner_w = mw - 2;
		oct_grid_fill_rect(&canvas, mx + 1, my + 1, inner_w, 1, ' ', hdr_fg, hdr_bg, 0);
		char dir_line[PATH_MAX + 64];
		const char *hid_lbl = show_hidden ? "[.:Hidden ON]" : "[.:Hidden OFF]";
		int hid_w = (int)strlen(hid_lbl) + 1;
		int dir_max = inner_w - hid_w - 1;
		if (dir_max < 10) dir_max = inner_w;
		const char *dshow = cur_dir;
		int dlen = (int)strlen(dshow);
		if (dlen + 6 > dir_max && dir_max > 10) {
			dshow += (dlen + 9 - dir_max);
			snprintf(dir_line, sizeof(dir_line), " Dir: ...%s", dshow);
		} else {
			snprintf(dir_line, sizeof(dir_line), " Dir: %s", dshow);
		}
		oct_grid_draw_native_text(&canvas, mx + 1, my + 1, dir_max, dir_line, hdr_fg, hdr_bg, OCT_CELL_BOLD);
		if (inner_w > hid_w + 12) {
			oct_grid_draw_native_text(&canvas, mx + 1 + inner_w - hid_w, my + 1, hid_w,
				hid_lbl, dim_fg, hdr_bg, 0);
		}

		fb_draw_hline(&canvas, mx, my + 2, mw, brd, bg);

		int bottom_rows = dup_prompt ? 4 : 3;
		int list_y0 = my + 3;
		int sep_y = my + mh - 1 - bottom_rows;
		int list_h = sep_y - list_y0;
		if (list_h < 2) list_h = 2;
		int name_y = sep_y + 1;
		int warn_y = dup_prompt ? (sep_y + 2) : -1;
		int foot_y = my + mh - 2;

		if (list.count == 0) {
			sel = 0;
			scroll = 0;
		} else {
			if (sel < 0) sel = 0;
			if (sel >= (int)list.count) sel = (int)list.count - 1;
			if (sel < scroll) scroll = sel;
			if (sel >= scroll + list_h) scroll = sel - list_h + 1;
			if (scroll < 0) scroll = 0;
		}

		for (int i = 0; i < list_h; i++) {
			int idx = scroll + i;
			int ry = list_y0 + i;
			if (idx >= (int)list.count) break;
			const FbEntry *e = &list.items[idx];
			bool is_sel = (idx == sel);
			const uint8_t *rbg = is_sel ? sel_bg : bg;
			const uint8_t *rfg = is_sel ? sel_fg : (e->is_dir ? dir_fg : fg);
			const uint8_t *sfg = is_sel ? sel_fg : dim_fg;
			oct_grid_fill_rect(&canvas, mx + 1, ry, inner_w, 1, ' ', rfg, rbg, 0);

			char sz_str[24];
			if (e->is_dir) snprintf(sz_str, sizeof(sz_str), "<DIR>");
			else fb_format_size(e->size, sz_str, sizeof(sz_str));

			char left[300];
			snprintf(left, sizeof(left), " %c %s%s",
				is_sel ? '>' : ' ',
				e->name,
				(e->is_dir && strcmp(e->name, "..") != 0) ? "/" : "");

			int sz_w = 10;
			int left_w = inner_w - sz_w - 1;
			if (left_w < 8) left_w = inner_w;
			oct_grid_draw_native_text(&canvas, mx + 1, ry, left_w, left, rfg, rbg,
				is_sel ? OCT_CELL_BOLD : 0);
			if (inner_w > 18) {
				char right[32];
				snprintf(right, sizeof(right), "%9s ", sz_str);
				oct_grid_draw_native_text(&canvas, mx + 1 + inner_w - sz_w, ry, sz_w,
					right, sfg, rbg, 0);
			}
		}

		fb_draw_hline(&canvas, mx, sep_y, mw, brd, bg);

		const char *lbl = is_save ? " Filename: " : " Path/File: ";
		int lbl_w = (int)strlen(lbl);
		const char *ok_lbl = is_save ? " [Save] " : " [Open] ";
		const char *cn_lbl = " [Cancel] ";
		int ok_w = (int)strlen(ok_lbl);
		int cn_w = (int)strlen(cn_lbl);
		int btns_w = ok_w + cn_w + 2;
		int inp_x = mx + 1 + lbl_w;
		int inp_w = inner_w - lbl_w - btns_w - 1;
		if (inp_w < 10) {
			inp_w = inner_w - lbl_w - 1;
			btns_w = 0;
		}
		int ok_x = inp_x + inp_w + 1;
		int cn_x = ok_x + ok_w + 1;

		oct_grid_draw_native_text(&canvas, mx + 1, name_y, lbl_w, lbl,
			focus_name ? brd : fg, bg, focus_name ? OCT_CELL_BOLD : 0);
		name_box.focused = focus_name && !dup_prompt;
		memcpy(name_box.fg, inp_fg, 3);
		memcpy(name_box.bg, name_box.focused ? inp_bg_foc : inp_bg, 3);
		oct_ed_widget_render_native_grid(&name_box, &canvas, inp_x, name_y, inp_w, 1);

		if (btns_w > 0) {
			oct_grid_draw_native_text(&canvas, ok_x, name_y, ok_w, ok_lbl, btn_fg, btn_bg, OCT_CELL_BOLD);
			oct_grid_draw_native_text(&canvas, cn_x, name_y, cn_w, cn_lbl,
				opts->dark_mode ? btn_fg : fg, btn_c_bg, 0);
		}

		int w_ov_x = -1, w_ov_w = 0;
		int w_rn_x = -1, w_rn_w = 0;
		int w_au_x = -1, w_au_w = 0;
		int w_bk_x = -1, w_bk_w = 0;

		if (dup_prompt && warn_y > 0) {
			oct_grid_fill_rect(&canvas, mx + 1, warn_y, inner_w, 1, ' ', warn_fg, warn_bg, 0);
			const char *bn = strrchr(dup_full, '/');
			bn = bn ? (bn + 1) : dup_full;
			char wline[320];
			snprintf(wline, sizeof(wline), " ! File already exists: %.260s", bn);
			oct_grid_draw_native_text(&canvas, mx + 1, warn_y, inner_w, wline, warn_fg, warn_bg, OCT_CELL_BOLD);

			oct_grid_fill_rect(&canvas, mx + 1, foot_y, inner_w, 1, ' ', warn_fg, warn_bg, 0);
			int cx = mx + 2;
			const char *b_ov = "[O] Overwrite";
			const char *b_rn = "[R] Rename";
			char b_au[160];
			snprintf(b_au, sizeof(b_au), "[A] Auto (%.130s)", dup_auto_name);
			const char *b_bk = "[Esc] Back";

			w_ov_x = cx; w_ov_w = (int)strlen(b_ov);
			oct_grid_draw_native_text(&canvas, cx, foot_y, w_ov_w, b_ov, warn_fg, warn_bg, OCT_CELL_BOLD);
			cx += w_ov_w + 2;

			w_rn_x = cx; w_rn_w = (int)strlen(b_rn);
			oct_grid_draw_native_text(&canvas, cx, foot_y, w_rn_w, b_rn, warn_fg, warn_bg, OCT_CELL_BOLD);
			cx += w_rn_w + 2;

			w_au_x = cx; w_au_w = (int)strlen(b_au);
			int max_au = (mx + mw - 2) - cx - (int)strlen(b_bk) - 2;
			if (max_au > 8) {
				if (w_au_w > max_au) w_au_w = max_au;
				oct_grid_draw_native_text(&canvas, cx, foot_y, w_au_w, b_au, warn_fg, warn_bg, OCT_CELL_BOLD);
				cx += w_au_w + 2;
			}
			w_bk_x = cx; w_bk_w = (int)strlen(b_bk);
			if (cx < mx + mw - 2) {
				oct_grid_draw_native_text(&canvas, cx, foot_y, (mx + mw - 1) - cx, b_bk, warn_fg, warn_bg, 0);
			}
		} else {
			if (err_msg[0]) {
				oct_grid_fill_rect(&canvas, mx + 1, foot_y, inner_w, 1, ' ', warn_fg, warn_bg, 0);
				oct_grid_draw_native_text(&canvas, mx + 2, foot_y, inner_w - 2, err_msg, warn_fg, warn_bg, OCT_CELL_BOLD);
			} else {
				const char *hint = focus_name
					? " [Enter] Confirm  [Tab] File List  [Esc] Cancel"
					: " [Enter] Open  [Tab] Edit Name  [Bksp] Up  [~] Home  [.] Hidden  [Esc] Cancel";
				oct_grid_draw_native_text(&canvas, mx + 1, foot_y, inner_w, hint, dim_fg, bg, 0);
			}
		}

		fb_present(&canvas, prev_grid, opts->color_mode);

		struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
		int pr = poll(&pfd, 1, 100);
		if (pr <= 0) continue;

		OctEdKey k = oct_ed_read_key(0);
		if (k.kind == OCT_KEY_NONE) continue;
		err_msg[0] = '\0';

		if (dup_prompt) {
			bool do_overwrite = false, do_rename = false, do_auto = false, do_back = false;
			if (k.kind == OCT_KEY_ESC) do_back = true;
			else if (k.kind == OCT_KEY_UTF8 && k.utf8_len == 1) {
				int ch = tolower((unsigned char)k.utf8[0]);
				if (ch == 'o') do_overwrite = true;
				else if (ch == 'r') do_rename = true;
				else if (ch == 'a') do_auto = true;
			} else if (k.kind == OCT_KEY_MOUSE && !k.mouse_release && !k.mouse_motion && (k.mouse_btn & 3) == 0) {
				int mc = k.mouse_col - 1, mr = k.mouse_row - 1;
				if (mr == foot_y) {
					if (w_ov_x >= 0 && mc >= w_ov_x && mc < w_ov_x + w_ov_w) do_overwrite = true;
					else if (w_rn_x >= 0 && mc >= w_rn_x && mc < w_rn_x + w_rn_w) do_rename = true;
					else if (w_au_x >= 0 && mc >= w_au_x && mc < w_au_x + w_au_w) do_auto = true;
					else if (w_bk_x >= 0 && mc >= w_bk_x && mc < w_bk_x + w_bk_w) do_back = true;
				}
			}

			if (do_overwrite) {
				snprintf(out_path, out_path_size, "%s", dup_full);
				result = 1;
			} else if (do_auto) {
				char full_auto[PATH_MAX];
				char dir_part[PATH_MAX];
				const char *sl = strrchr(dup_full, '/');
				if (sl && sl != dup_full) {
					snprintf(dir_part, sizeof(dir_part), "%.*s", (int)(sl - dup_full), dup_full);
				} else if (sl == dup_full) {
					snprintf(dir_part, sizeof(dir_part), "/");
				} else {
					snprintf(dir_part, sizeof(dir_part), "%s", cur_dir);
				}
				fb_join_path(dir_part, dup_auto_name, full_auto, sizeof(full_auto));
				snprintf(out_path, out_path_size, "%s", full_auto);
				result = 1;
			} else if (do_rename) {
				dup_prompt = false;
				focus_name = true;
				size_t tlen = 0;
				char *txt = oct_ed_doc_get_text(&name_box.doc, &tlen);
				if (txt) {
					name_box.doc.sel_anchor.para = 0;
					name_box.doc.sel_anchor.off = 0;
					name_box.doc.cur.para = 0;
					name_box.doc.cur.off = tlen;
					name_box.doc.has_sel = (tlen > 0);
					free(txt);
				}
			} else if (do_back) {
				dup_prompt = false;
			}
			continue;
		}

		bool trigger_confirm = false;
		bool trigger_list_activate = false;

		if (k.kind == OCT_KEY_ESC || (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 'q')) {
			result = 0;
			continue;
		}

		if (k.kind == OCT_KEY_MOUSE) {
			int mc = k.mouse_col - 1;
			int mr = k.mouse_row - 1;
			if (!k.mouse_motion && (k.mouse_btn == 64 || k.mouse_btn == 65)) {
				if (!k.mouse_release) {
					sel += (k.mouse_btn == 64) ? -3 : 3;
					if (sel < 0) sel = 0;
					if (sel >= (int)list.count && list.count > 0) sel = (int)list.count - 1;
				}
				continue;
			}
			if (k.mouse_release || k.mouse_motion) continue;
			if ((k.mouse_btn & 3) != 0) continue;

			if (mc < mx || mc >= mx + mw || mr < my || mr >= my + mh) {
				result = 0;
				continue;
			}
			if (mr == name_y && btns_w > 0) {
				if (mc >= ok_x && mc < ok_x + ok_w) {
					trigger_confirm = true;
				} else if (mc >= cn_x && mc < cn_x + cn_w) {
					result = 0;
					continue;
				} else if (mc >= inp_x && mc < inp_x + inp_w) {
					focus_name = true;
					continue;
				}
			} else if (mr == name_y && mc >= inp_x && mc < inp_x + inp_w) {
				focus_name = true;
				continue;
			} else if (mr >= list_y0 && mr < list_y0 + list_h) {
				int idx = scroll + (mr - list_y0);
				if (idx >= 0 && idx < (int)list.count) {
					focus_name = false;
					long long tnow = fb_now_ms();
					bool dbl = (idx == last_click_idx && (tnow - last_click_ms) < 450);
					sel = idx;
					last_click_idx = idx;
					last_click_ms = tnow;
					if (!list.items[idx].is_dir) {
						oct_ed_doc_set_text(&name_box.doc, list.items[idx].name, strlen(list.items[idx].name));
						name_box.doc.cur.off = strlen(list.items[idx].name);
					}
					if (dbl) trigger_list_activate = true;
				}
			} else if (mr == my + 1 && mc >= mx + 1 + inner_w - hid_w) {
				show_hidden = !show_hidden;
				fb_load_dir(&list, cur_dir, show_hidden);
				sel = 0; scroll = 0;
			}
		} else if (k.kind == OCT_KEY_TAB) {
			focus_name = !focus_name;
			continue;
		} else if (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 'r') {
			focus_name = true;
			continue;
		} else if (!focus_name) {
			if (k.kind == OCT_KEY_UP) {
				if (sel > 0) sel--;
			} else if (k.kind == OCT_KEY_DOWN) {
				if (sel + 1 < (int)list.count) sel++;
			} else if (k.kind == OCT_KEY_PGUP) {
				sel -= list_h;
				if (sel < 0) sel = 0;
			} else if (k.kind == OCT_KEY_PGDN) {
				sel += list_h;
				if (sel >= (int)list.count && list.count > 0) sel = (int)list.count - 1;
			} else if (k.kind == OCT_KEY_HOME) {
				sel = 0;
			} else if (k.kind == OCT_KEY_END) {
				if (list.count > 0) sel = (int)list.count - 1;
			} else if (k.kind == OCT_KEY_BACKSPACE) {
				char par[PATH_MAX];
				fb_parent_dir(cur_dir, par, sizeof(par));
				snprintf(cur_dir, sizeof(cur_dir), "%s", par);
				fb_load_dir(&list, cur_dir, show_hidden);
				sel = 0; scroll = 0;
			} else if (k.kind == OCT_KEY_UTF8 && k.utf8_len == 1 && k.utf8[0] == '~') {
				const char *home = getenv("HOME");
				if (home && home[0] && fb_path_is_dir(home)) {
					fb_normalize_dir(home, cur_dir, sizeof(cur_dir));
					fb_load_dir(&list, cur_dir, show_hidden);
					sel = 0; scroll = 0;
				}
			} else if ((k.kind == OCT_KEY_UTF8 && k.utf8_len == 1 && k.utf8[0] == '.') ||
			           (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 'h')) {
				show_hidden = !show_hidden;
				fb_load_dir(&list, cur_dir, show_hidden);
				sel = 0; scroll = 0;
			} else if (k.kind == OCT_KEY_ENTER) {
				trigger_list_activate = true;
			}
			if (!is_save && list.count > 0 && sel >= 0 && sel < (int)list.count && !list.items[sel].is_dir) {
				oct_ed_doc_set_text(&name_box.doc, list.items[sel].name, strlen(list.items[sel].name));
				name_box.doc.cur.off = strlen(list.items[sel].name);
			}
		} else {
			if (k.kind == OCT_KEY_UP || k.kind == OCT_KEY_DOWN) {
				focus_name = false;
				if (k.kind == OCT_KEY_UP && sel > 0) sel--;
				if (k.kind == OCT_KEY_DOWN && sel + 1 < (int)list.count) sel++;
				continue;
			}
			oct_ed_widget_handle_key(&name_box, &k);
			if (name_box.submitted) {
				name_box.submitted = false;
				trigger_confirm = true;
			}
		}

		if (trigger_list_activate && list.count > 0 && sel >= 0 && sel < (int)list.count) {
			const FbEntry *e = &list.items[sel];
			if (e->is_dir) {
				char next_dir[PATH_MAX];
				if (strcmp(e->name, "..") == 0) {
					fb_parent_dir(cur_dir, next_dir, sizeof(next_dir));
				} else {
					fb_join_path(cur_dir, e->name, next_dir, sizeof(next_dir));
				}
				if (fb_path_is_dir(next_dir)) {
					fb_normalize_dir(next_dir, cur_dir, sizeof(cur_dir));
					fb_load_dir(&list, cur_dir, show_hidden);
					sel = 0; scroll = 0;
				}
				continue;
			} else {
				oct_ed_doc_set_text(&name_box.doc, e->name, strlen(e->name));
				name_box.doc.cur.off = strlen(e->name);
				trigger_confirm = true;
			}
		}

		if (trigger_confirm) {
			size_t tlen = 0;
			char *typed = oct_ed_doc_get_text(&name_box.doc, &tlen);
			if (!typed) continue;
			char *p = typed;
			while (*p && isspace((unsigned char)*p)) p++;
			size_t plen = strlen(p);
			while (plen > 0 && isspace((unsigned char)p[plen - 1])) p[--plen] = '\0';

			if (!p[0]) {
				if (!is_save && list.count > 0 && sel >= 0 && sel < (int)list.count) {
					const FbEntry *e = &list.items[sel];
					if (e->is_dir) {
						char next_dir[PATH_MAX];
						if (strcmp(e->name, "..") == 0) fb_parent_dir(cur_dir, next_dir, sizeof(next_dir));
						else fb_join_path(cur_dir, e->name, next_dir, sizeof(next_dir));
						if (fb_path_is_dir(next_dir)) {
							fb_normalize_dir(next_dir, cur_dir, sizeof(cur_dir));
							fb_load_dir(&list, cur_dir, show_hidden);
							sel = 0; scroll = 0;
						}
						free(typed);
						continue;
					}
					char full[PATH_MAX];
					fb_join_path(cur_dir, e->name, full, sizeof(full));
					snprintf(out_path, out_path_size, "%s", full);
					result = 1;
				} else {
					snprintf(err_msg, sizeof(err_msg), "Please enter a filename or select a file.");
				}
				free(typed);
				continue;
			}

			char full[PATH_MAX];
			fb_join_path(cur_dir, p, full, sizeof(full));
			free(typed);

			if (fb_path_is_dir(full)) {
				fb_normalize_dir(full, cur_dir, sizeof(cur_dir));
				fb_load_dir(&list, cur_dir, show_hidden);
				sel = 0; scroll = 0;
				if (!is_save) {
					oct_ed_doc_set_text(&name_box.doc, "", 0);
				} else if (opts->suggested_name && opts->suggested_name[0]) {
					oct_ed_doc_set_text(&name_box.doc, opts->suggested_name, strlen(opts->suggested_name));
					name_box.doc.cur.off = strlen(opts->suggested_name);
				}
				continue;
			}

			if (is_save) {
				char parent[PATH_MAX];
				fb_parent_dir(full, parent, sizeof(parent));
				if (!fb_path_is_dir(parent)) {
					snprintf(err_msg, sizeof(err_msg), "Directory does not exist: %.180s", parent);
					continue;
				}
				if (fb_path_exists(full)) {
					snprintf(dup_full, sizeof(dup_full), "%s", full);
					const char *bn = strrchr(full, '/');
					bn = bn ? (bn + 1) : full;
					tgs_fb_auto_free_name(parent, bn, dup_auto_name, sizeof(dup_auto_name));
					dup_prompt = true;
					continue;
				}
				snprintf(out_path, out_path_size, "%s", full);
				result = 1;
			} else {
				struct stat st;
				if (stat(full, &st) != 0) {
					snprintf(err_msg, sizeof(err_msg), "File not found: %.180s", full);
					continue;
				}
				if (!S_ISREG(st.st_mode)) {
					snprintf(err_msg, sizeof(err_msg), "Not a regular file: %.180s", full);
					continue;
				}
				if (access(full, R_OK) != 0) {
					snprintf(err_msg, sizeof(err_msg), "Permission denied: %.180s", full);
					continue;
				}
				snprintf(out_path, out_path_size, "%s", full);
				result = 1;
			}
		}
	}

	if (out_last_dir && out_last_dir_size > 0) {
		snprintf(out_last_dir, out_last_dir_size, "%s", cur_dir);
	}
	oct_grid_free(&canvas);
	fb_list_free(&list);
	oct_ed_widget_free(&name_box);
	return result == 1 ? 1 : 0;
}
