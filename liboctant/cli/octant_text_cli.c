#include "octant_text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static OctAlign parse_align(const char *s, OctTextDir dir) {
    if (s && s[0]) {
        if (oct_str_eq_ci(s, "right") || oct_str_eq_ci(s, "r")) return OCT_ALIGN_RIGHT;
        if (oct_str_eq_ci(s, "center") || oct_str_eq_ci(s, "c")) return OCT_ALIGN_CENTER;
        if (oct_str_eq_ci(s, "left") || oct_str_eq_ci(s, "l")) return OCT_ALIGN_LEFT;
    }
    return (dir == OCT_DIR_RTL) ? OCT_ALIGN_RIGHT : OCT_ALIGN_LEFT;
}

static OctTextDir parse_dir(const char *s) {
    if (!s || !s[0]) return OCT_DIR_AUTO;
    if (oct_str_eq_ci(s, "rtl")) return OCT_DIR_RTL;
    if (oct_str_eq_ci(s, "ltr")) return OCT_DIR_LTR;
    return OCT_DIR_AUTO;
}

int main(int argc, char **argv) {
    const char *text = "Hello liboctant / \xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 \xD8\xA7\xD9\x85\xDB\x8C\xD8\xB1";
#ifndef OCTANT_NO_TTF
    const char *font_path = NULL;
    int font_size = OCTANT_DEFAULT_FONT_SIZE;
#endif
    size_t cols = 60, rows = 0;
    OctTextDir dir = OCT_DIR_AUTO;
    const char *align_s = NULL;
    OctColorMode cm = OCT_COLOR_TRUE;
    uint8_t fg[3] = {255, 241, 204};
    uint8_t bg[3] = {7, 59, 99};
    bool wrap = true;
    bool dumb_shape = false;
    bool bold = false, italic = false, underline = false, strike = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: octant_text [--text STR] [--cols N] [--rows N] [--dir auto|rtl|ltr]\n"
                   "                   [--align left|right|center] [--fg RGB] [--bg RGB] [--mode true|256|16|mono]\n"
                   "                   [--shape] [--no-wrap] [--bold] [--italic] [--underline] [--strike]\n"
#ifndef OCTANT_NO_TTF
                   "                   [--font PATH] [--size N]\n"
#endif
            );
            return 0;
        } else if (strcmp(argv[i], "--text") == 0 && i + 1 < argc) text = argv[++i];
        else if (strcmp(argv[i], "--cols") == 0 && i + 1 < argc) cols = (size_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--rows") == 0 && i + 1 < argc) rows = (size_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) dir = parse_dir(argv[++i]);
        else if (strcmp(argv[i], "--align") == 0 && i + 1 < argc) align_s = argv[++i];
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) cm = oct_parse_color_mode(argv[++i]);
        else if (strcmp(argv[i], "--fg") == 0 && i + 1 < argc) oct_parse_rgb(argv[++i], fg);
        else if (strcmp(argv[i], "--bg") == 0 && i + 1 < argc) oct_parse_rgb(argv[++i], bg);
        else if (strcmp(argv[i], "--shape") == 0) dumb_shape = true;
        else if (strcmp(argv[i], "--no-wrap") == 0) wrap = false;
        else if (strcmp(argv[i], "--bold") == 0) bold = true;
        else if (strcmp(argv[i], "--italic") == 0) italic = true;
        else if (strcmp(argv[i], "--underline") == 0) underline = true;
        else if (strcmp(argv[i], "--strike") == 0) strike = true;
#ifndef OCTANT_NO_TTF
        else if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) font_path = argv[++i];
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) font_size = atoi(argv[++i]);
#endif
        else if (argv[i][0] != '-') text = argv[i];
    }

    if (cols < 4) cols = 60;
    OctAlign align = parse_align(align_s, dir);

#ifndef OCTANT_NO_TTF
    if (font_path) {
        OctTTFFont font;
        if (oct_load_ui_font(font_path, font_size, &font) != 0) {
            fprintf(stderr, "Failed to load font: %s\n", font_path);
            return 1;
        }
        size_t eff_rows = rows ? rows : 12;
        OctantCanvas canvas;
        if (oct_canvas_init(&canvas, cols, eff_rows) != 0) {
            oct_ttf_font_free(&font);
            return 1;
        }
        oct_canvas_clear(&canvas, fg, bg);
        oct_draw_text_styled_on_octant(&canvas, &font, text, 0.0, 2.0, font_size,
                                       wrap ? OCT_WRAP_COLS : OCT_WRAP_NONE, 0,
                                       align, dir, bold, italic, underline, strike, fg, bg);
        OctByteBuf out;
        oct_buf_init(&out);
        if (oct_canvas_render_ansi(&canvas, cm, cm != OCT_COLOR_MONO, &out) == 0 && out.data) {
            fwrite(out.data, 1, strlen((const char *)out.data), stdout);
        }
        oct_buf_free(&out);
        oct_canvas_free(&canvas);
        oct_ttf_font_free(&font);
        return 0;
    }
#endif

    OctLineList probe = {0};
    oct_text_wrap_cells(text, wrap ? cols : 0, &probe);
    size_t eff_rows = rows ? rows : (probe.count > 0 ? probe.count : 1);
    oct_line_list_free(&probe);

    OctCellGrid grid;
    if (oct_grid_init(&grid, cols, eff_rows) != 0) return 1;
    oct_grid_clear(&grid, ' ', fg, bg);

    uint8_t flags = 0;
    if (bold) flags |= OCT_CELL_BOLD;
    if (italic) flags |= OCT_CELL_ITALIC;
    if (underline) flags |= OCT_CELL_UNDERLINE;
    if (strike) flags |= OCT_CELL_STRIKE;

    oct_text_draw_native_box(&grid, 0, 0, (int)cols, (int)eff_rows,
                             text, align, dir, wrap, dumb_shape, fg, bg, flags);

    OctByteBuf out;
    oct_buf_init(&out);
    if (oct_grid_render_ansi(&grid, cm, false, true, &out) == 0 && out.len > 0) {
        fwrite(out.data, 1, out.len, stdout);
        fflush(stdout);
    }
    oct_buf_free(&out);
    oct_grid_free(&grid);
    return 0;
}
