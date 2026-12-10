#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "octant_edit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

int main(int argc, char **argv) {
    const char *file_path = NULL;
    OctEditWidget w;
    if (oct_ed_widget_init(&w, false) != 0) return 1;
    OctColorMode cm = oct_detect_color_mode();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: octant_edit [file.txt] [--layout en|fa|ar|ru] [--mode true|256|16|mono] [--shape]\n");
            oct_ed_widget_free(&w);
            return 0;
        } else if (strcmp(argv[i], "--layout") == 0 && i + 1 < argc) {
            w.layout = oct_ed_parse_layout(argv[++i]);
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            cm = oct_parse_color_mode(argv[++i]);
        } else if (strcmp(argv[i], "--shape") == 0) {
            w.shape_for_dumb_term = true;
        } else if (argv[i][0] != '-') {
            file_path = argv[i];
        }
    }

    if (file_path && oct_ed_doc_load_file(&w.doc, file_path) != 0) {
        fprintf(stderr, "Failed to open %s: %s\n", file_path, strerror(errno));
        oct_ed_widget_free(&w);
        return 1;
    }

    if (oct_ed_term_enter_raw() != 0) {
        fprintf(stderr, "Requires a POSIX TTY\n");
        oct_ed_widget_free(&w);
        return 1;
    }

    size_t cols = 80, rows = 24;
    oct_ed_term_get_size(&cols, &rows);
    OctCellGrid grid;
    if (oct_grid_init(&grid, cols, rows) != 0) {
        oct_ed_term_restore();
        oct_ed_widget_free(&w);
        return 1;
    }

    bool running = true;
    OctByteBuf frame;
    oct_buf_init(&frame);

    while (running) {
        if (oct_ed_term_consume_winch()) {
            oct_ed_term_get_size(&cols, &rows);
            oct_grid_free(&grid);
            if (oct_grid_init(&grid, cols, rows) != 0) break;
        }

        int edit_rows = (rows > 1) ? (int)(rows - 1) : 1;
        oct_ed_widget_render_native_grid(&w, &grid, 0, 0, (int)cols, edit_rows);

        uint8_t bar_fg[3] = {20, 20, 20};
        uint8_t bar_bg[3] = {210, 210, 210};
        oct_grid_fill_rect(&grid, 0, edit_rows, (int)cols, 1, ' ', bar_fg, bar_bg, 0);
        char status[256];
        snprintf(status, sizeof(status), " [%s] %s%s | Ln %zu/%zu | Ctrl+Spc:Lang Ctrl+S:Save Ctrl+Q:Quit | %s",
                 oct_ed_layout_name(w.layout),
                 w.doc.filename ? w.doc.filename : "[untitled]",
                 w.doc.dirty ? "*" : "",
                 w.doc.cur.para + 1, w.doc.nparas,
                 w.status_msg);
        oct_grid_draw_native_text(&grid, 0, edit_rows, (int)cols, status, bar_fg, bar_bg, 0);

        oct_buf_reset(&frame);
        if (oct_grid_render_ansi(&grid, cm, true, false, &frame) == 0 && frame.len > 0) {
            ssize_t ignored = write(STDOUT_FILENO, frame.data, frame.len);
            (void)ignored;
        }

        OctEdKey k = oct_ed_read_key(200);
        if (k.kind == OCT_KEY_NONE) continue;
        if (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 'q') {
            running = false;
            continue;
        }
        if (k.kind == OCT_KEY_CTRL_CHAR && k.ch == 's') {
            if (oct_ed_doc_save_file(&w.doc, NULL) == 0)
                snprintf(w.status_msg, sizeof(w.status_msg), "Saved");
            else
                snprintf(w.status_msg, sizeof(w.status_msg), "Save failed (no filename)");
            continue;
        }
        oct_ed_widget_handle_key(&w, &k);
    }

    oct_buf_free(&frame);
    oct_grid_free(&grid);
    oct_ed_term_restore();
    oct_ed_widget_free(&w);
    return 0;
}
