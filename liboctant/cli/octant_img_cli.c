#include "octant_img.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(void) {
    fprintf(stderr,
        "Usage: octant_img <image|video> [cols] [--mode <spec>] [--glyph <mode>] [--video]\n"
        "\n"
        "Render specifications:\n"
        "  rgb2-fast-24c, rgb2-exact-24c, lab-km-24c,\n"
        "  rgb2-fast-256c, rgb2-exact-256c, lab-km-256c,\n"
        "  rgb2-fast-16c, rgb2-exact-16c, fs-err-16c, bayer-lin-16c,\n"
        "  luma-1bit, clahe-stroke-1bit (default), auto\n"
        "\n"
        "Glyph modes (--glyph / TGS_GLYPH):\n"
        "  octant (default, 2x4), braille (2x4), sextant (2x3), quadrant (2x2), halfblock (1x2)\n");
}

int main(int argc, char **argv) {
    const char *path = NULL;
    OctImgOptions opt;
    oct_img_default_options(&opt);
    const OctImgSpec *def_spec = oct_img_find_spec("clahe-stroke-1bit");
    if (def_spec) opt.spec = *def_spec;
    opt.glyph_mode = oct_resolve_glyph_mode_env();
    opt.cols = 80;
    opt.rows = 0;
    opt.trailing_newline = true;
    opt.debug = (getenv("OCTANT_DEBUG") != NULL);
    bool force_video = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage();
            return 0;
        }
        if (strcmp(a, "--video") == 0) {
            force_video = true;
            continue;
        }
        const char *gval = NULL;
        if ((strcmp(a, "--glyph") == 0 || strcmp(a, "-g") == 0) && i + 1 < argc) {
            gval = argv[++i];
        } else if (strncmp(a, "--glyph=", 8) == 0) {
            gval = a + 8;
        }
        if (gval) {
            OctGlyphMode gm = OCT_GLYPH_OCTANT;
            if (oct_parse_glyph_mode(gval, &gm) != 0) {
                fprintf(stderr, "Unknown glyph mode: %s (expected octant|braille|sextant|quadrant|halfblock)\n", gval);
                return 1;
            }
            opt.glyph_mode = gm;
            continue;
        }
        const char *val = NULL;
        if ((strcmp(a, "--mode") == 0 || strcmp(a, "-m") == 0) && i + 1 < argc) {
            val = argv[++i];
        } else if (strncmp(a, "--mode=", 7) == 0) {
            val = a + 7;
        }
        if (val) {
            if (oct_str_eq_ci(val, "auto")) {
                opt.spec = oct_img_resolve_auto_spec();
            } else {
                const OctImgSpec *sp = oct_img_find_spec(val);
                if (!sp) {
                    fprintf(stderr, "Unknown mode: %s\n", val);
                    return 1;
                }
                opt.spec = *sp;
            }
        } else if (!path) {
            path = a;
        } else {
            char *endp = NULL;
            unsigned long n = strtoul(a, &endp, 10);
            if (endp != a && *endp == '\0' && n > 0) {
                opt.cols = (size_t)n;
            } else if (oct_str_eq_ci(a, "auto")) {
                opt.spec = oct_img_resolve_auto_spec();
            } else {
                const OctImgSpec *sp = oct_img_find_spec(a);
                if (sp) opt.spec = *sp;
                else {
                    fprintf(stderr, "Invalid argument: %s\n", a);
                    return 1;
                }
            }
        }
    }

    if (!path) {
        print_usage();
        return 1;
    }

    if (force_video || oct_img_is_video_path(path)) {
        return oct_img_play_video_file(path, opt.cols, opt.spec) == 0 ? 0 : 1;
    }

    OctImgRgb img, oriented;
    oct_img_init(&img);
    oct_img_init(&oriented);
    if (oct_img_load_file(path, true, &img) != 0) return 1;

    uint16_t orient = oct_img_exif_orientation_file(path);
    const OctImgRgb *use_img = &img;
    if (orient >= 2 && orient <= 8) {
        if (oct_img_apply_orientation(&img, orient, &oriented) == 0) {
            use_img = &oriented;
        }
    }

    OctByteBuf out;
    oct_buf_init(&out);
    int rc = oct_img_render_rgb_ansi(use_img, &opt, &out);
    if (rc == 0 && out.len > 0) {
        fwrite(out.data, 1, out.len, stdout);
        fflush(stdout);
    }

    oct_buf_free(&out);
    oct_img_free(&oriented);
    oct_img_free(&img);
    return rc == 0 ? 0 : 1;
}
