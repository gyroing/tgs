/*
 * file_browser.h — TGS native-font TUI modal File Browser (Open / Upload / Drop / Save As).
 * Pure C99, POSIX, zero GUI/compositor dependencies.
 *
 * SPDX-License-Identifier: CC-BY-4.0
 */
#ifndef TGS_FILE_BROWSER_H
#define TGS_FILE_BROWSER_H

#include <stdbool.h>
#include <stddef.h>

#include "octant_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	TGS_FB_OPEN_FILE = 0,
	TGS_FB_UPLOAD_FILE = 1,
	TGS_FB_DROP_FILE = 2,
	TGS_FB_SAVE_AS = 3
} TgsFbMode;

typedef struct {
	TgsFbMode    mode;
	const char  *title;          /* Optional custom modal title */
	const char  *initial_dir;    /* Starting directory (NULL -> cwd or $HOME) */
	const char  *suggested_name; /* Default filename for SAVE_AS (e.g. site-suggested name) */
	const char  *accept_hint;    /* Optional <input accept="..."> hint shown in header */
	bool         dark_mode;
	OctColorMode color_mode;
} TgsFbOptions;

int tgs_file_browser_run(
	const OctCellGrid *backdrop,
	OctCellGrid *prev_grid,
	const TgsFbOptions *opts,
	char *out_path,
	size_t out_path_size,
	char *out_last_dir,
	size_t out_last_dir_size
);

void tgs_fb_auto_free_name(
	const char *dir,
	const char *name,
	char *out_name,
	size_t out_name_size
);

#ifdef __cplusplus
}
#endif

#endif /* TGS_FILE_BROWSER_H */
