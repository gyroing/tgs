#include "octant_common.h"
#include "octant_img.h"
#include "octant_text.h"
#include "octant_edit.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void make_test_bmp(uint8_t *buf, size_t *out_len) {
    const uint32_t w = 4, h = 4;
    const uint32_t row_bytes = 12;
    const uint32_t px_bytes = row_bytes * h;
    const uint32_t file_size = 54 + px_bytes;
    memset(buf, 0, file_size);
    buf[0] = 'B'; buf[1] = 'M';
    buf[2] = (uint8_t)(file_size & 0xFF);
    buf[10] = 54;
    buf[14] = 40;
    buf[18] = (uint8_t)w;
    buf[22] = (uint8_t)h;
    buf[26] = 1;
    buf[28] = 24;
    uint8_t *px = buf + 54;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t o = (size_t)y * row_bytes + (size_t)x * 3;
            bool bright = ((x + y) & 1u) == 0;
            px[o + 0] = bright ? 240 : 20;
            px[o + 1] = bright ? 200 : 40;
            px[o + 2] = bright ? 30  : 220;
        }
    }
    *out_len = file_size;
}

int main(void) {
    /* 1. OctCellGrid + Native Text + Pure-C99 Persian/Arabic Shaper */
    OctCellGrid grid;
    assert(oct_grid_init(&grid, 64, 16) == 0);
    uint8_t bg[3] = {15, 25, 40};
    uint8_t fg[3] = {240, 240, 240};
    oct_grid_clear(&grid, ' ', fg, bg);

    const char *fa_sample = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 soie \xD8\xAF\xD9\x86\xDB\x8C\xD8\xA7";
    assert(oct_text_has_arabic_script(fa_sample));
    assert(oct_text_detect_dir(fa_sample, strlen(fa_sample), OCT_DIR_AUTO) == OCT_DIR_RTL);

    OctByteBuf shaped = {0};
    assert(oct_text_reshape_arabic_utf8(fa_sample, false, true, &shaped) == 0);
    assert(shaped.len > 4);
    oct_buf_free(&shaped);

    int rows_used = oct_text_draw_native_box(
        &grid, 2, 1, 30, 4,
        "Soie Terminal Browser Engine: Native terminal text + Octant 2x4 images!",
        OCT_ALIGN_LEFT, OCT_DIR_AUTO, true, false, fg, bg, OCT_CELL_BOLD
    );
    assert(rows_used >= 2);

    /* 2. octant_img: BMP decode + RGBA alpha-blend + all pipelines -> OctCellGrid */
    uint8_t bmp_mem[256];
    size_t bmp_len = 0;
    make_test_bmp(bmp_mem, &bmp_len);

    OctImgRgb decoded;
    oct_img_init(&decoded);
    assert(oct_img_decode_memory(bmp_mem, bmp_len, &decoded) == 0);
    assert(decoded.w == 4 && decoded.h == 4);

    OctImgOptions iopt;
    oct_img_default_options(&iopt);
    iopt.cols = 12;
    iopt.rows = 6;
    const char *specs[] = {
        "rgb2-fast-24c", "rgb2-exact-24c", "lab-km-24c",
        "rgb2-fast-256c", "fs-err-16c", "bayer-lin-16c",
        "luma-1bit", "clahe-stroke-1bit"
    };
    for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        const OctImgSpec *sp = oct_img_find_spec(specs[i]);
        assert(sp != NULL);
        iopt.spec = *sp;
        size_t uc = 0, ur = 0;
        assert(oct_img_render_rgb_to_grid(&decoded, &iopt, &grid, 36, 1, &uc, &ur) == 0);
        assert(uc == 12 && ur == 6);
    }
    oct_img_free(&decoded);

    uint8_t rgba[4 * 4 * 4];
    for (size_t i = 0; i < 16; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 0;
        rgba[i * 4 + 2] = 0;
        rgba[i * 4 + 3] = 128;
    }
    iopt.spec = *oct_img_find_spec("rgb2-fast-24c");
    assert(oct_img_render_rgba_to_grid(rgba, 4, 4, bg, &iopt, &grid, 36, 8, NULL, NULL) == 0);

    /* 3. octant_edit: IME FA ISIRI-9147 + Undo/Redo + Single-line submit + Grid Render */
    OctEditWidget url_bar;
    assert(oct_ed_widget_init(&url_bar, true) == 0);
    assert(oct_ed_doc_set_text(&url_bar.doc, "https://slitaz.org", 18) == 0);

    OctEdKey k_sw = {0};
    k_sw.kind = OCT_KEY_CTRL_SPACE;
    assert(oct_ed_widget_handle_key(&url_bar, &k_sw));
    assert(url_bar.layout == OCT_ED_LAYOUT_FA);

    OctEdKey k_fa = {0};
    k_fa.kind = OCT_KEY_UTF8;
    k_fa.utf8[0] = 's';
    k_fa.utf8_len = 1;
    assert(oct_ed_widget_handle_key(&url_bar, &k_fa));

    size_t tlen = 0;
    char *txt = oct_ed_doc_get_text(&url_bar.doc, &tlen);
    assert(txt != NULL && strstr(txt, "\xD8\xB3") != NULL);
    free(txt);

    assert(oct_ed_doc_undo(&url_bar.doc));
    txt = oct_ed_doc_get_text(&url_bar.doc, &tlen);
    assert(strcmp(txt, "https://slitaz.org") == 0);
    free(txt);

    assert(oct_ed_doc_redo(&url_bar.doc));

    OctEdKey k_ent = {0};
    k_ent.kind = OCT_KEY_ENTER;
    assert(oct_ed_widget_handle_key(&url_bar, &k_ent));
    assert(url_bar.submitted == true);

    oct_ed_widget_render_native_grid(&url_bar, &grid, 2, 14, 60, 1);
    oct_ed_widget_free(&url_bar);

    /* 4. SGR mouse escape parser + Linux TTY / CSI-u / Kitty / i18n keyboard tests */
    OctEdKey km = {0};
    oct_ed_parse_escape_seq("[<0;25;10M", 10, &km);
    assert(km.kind == OCT_KEY_MOUSE && km.mouse_col == 25 && km.mouse_row == 10 && !km.mouse_release);

    /* Linux VT /dev/tty F1-F5: ESC [ [ A..E */
    {
        OctEdKey kf;
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[[A", 3, &kf); assert(kf.kind == OCT_KEY_F1);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[[B", 3, &kf); assert(kf.kind == OCT_KEY_F2);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[[C", 3, &kf); assert(kf.kind == OCT_KEY_F3);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[[D", 3, &kf); assert(kf.kind == OCT_KEY_F4);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[[E", 3, &kf); assert(kf.kind == OCT_KEY_F5);
        /* xterm/tmux CSI 1;5P (Ctrl+F1) and SS3 1;2Q (Shift+F2) */
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[1;5P", 5, &kf); assert(kf.kind == OCT_KEY_F1 && kf.ctrl);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("O1;2Q", 5, &kf); assert(kf.kind == OCT_KEY_F2 && kf.shift);
        /* Kitty CSI-u: Ctrl+Shift+T (116;6u), Ctrl+H (104;5u), Persian Ctrl+ف with base 't' (1601::116;5u), release ignored */
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[116;6u", 7, &kf);
        assert(kf.kind == OCT_KEY_CTRL_CHAR && kf.ch == 't' && kf.ctrl && kf.shift);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[104;5u", 7, &kf);
        assert(kf.kind == OCT_KEY_CTRL_CHAR && kf.ch == 'h' && kf.ctrl);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[1601::116;5u", 13, &kf);
        assert(kf.kind == OCT_KEY_CTRL_CHAR && kf.ch == 't' && kf.ctrl);
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("[116;5:3u", 9, &kf);
        assert(kf.kind == OCT_KEY_NONE);
        /* Alt + Persian UTF-8 'ف' (U+0641 = 0xD9 0x81) -> Alt+t */
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("\xD9\x81", 2, &kf);
        assert(kf.kind == OCT_KEY_ALT_CHAR && kf.ch == 't' && kf.alt);
        /* Alt + Russian UTF-8 'й' (U+0439 = 0xD0 0xB9) -> Alt+q */
        memset(&kf, 0, sizeof(kf)); oct_ed_parse_escape_seq("\xD0\xB9", 2, &kf);
        assert(kf.kind == OCT_KEY_ALT_CHAR && kf.ch == 'q' && kf.alt);
        /* Inverse layout normalization for FA / AR / RU page & leader shortcuts */
        assert(oct_ed_cp_to_latin_key(0x0636u) == 'q'); /* FA/AR ض -> q */
        assert(oct_ed_cp_to_latin_key(0x061Fu) == '?'); /* FA/AR ؟ -> ? */
        assert(oct_ed_cp_to_latin_key(0x06F5u) == '5'); /* FA ۵ -> 5 */
        assert(oct_ed_cp_to_latin_key(0x0663u) == '3'); /* AR ٣ -> 3 */
        assert(oct_ed_cp_to_latin_key(0x0435u) == 't'); /* RU е -> t */
        assert(oct_ed_cp_to_latin_key(0x0415u) == 'T'); /* RU Е -> T */
        OctEdKey ku = {0};
        ku.kind = OCT_KEY_UTF8;
        memcpy(ku.utf8, "\xD8\xB6", 2); /* ض */
        ku.utf8_len = 2;
        assert(oct_ed_key_latin_char(&ku) == 'q');
    }

    /* 5. Full composited ANSI output */
    OctByteBuf frame = {0};
    assert(oct_grid_render_ansi(&grid, OCT_COLOR_TRUE, true, false, &frame) == 0);
    assert(frame.len > 100);
    assert(memcmp(frame.data, "\x1b[?2026h\x1b[H", 11) == 0);

    /* 6. Multi-glyph modes (Octant, Braille 2x4, Sextant 2x3, Quadrant 2x2, Halfblock 1x2) + all filters */
    {
        OctGlyphMode gm = OCT_GLYPH_OCTANT;
        size_t sw = 0, sh = 0;

        assert(oct_parse_glyph_mode("octant", &gm) == 0 && gm == OCT_GLYPH_OCTANT);
        assert(oct_parse_glyph_mode("braille", &gm) == 0 && gm == OCT_GLYPH_BRAILLE);
        assert(oct_parse_glyph_mode("sextant", &gm) == 0 && gm == OCT_GLYPH_SEXTANT);
        assert(oct_parse_glyph_mode("quadrant", &gm) == 0 && gm == OCT_GLYPH_QUADRANT);
        assert(oct_parse_glyph_mode("quad", &gm) == 0 && gm == OCT_GLYPH_QUADRANT);
        assert(oct_parse_glyph_mode("qua", &gm) == 0 && gm == OCT_GLYPH_QUADRANT);
        assert(oct_parse_glyph_mode("2x2", &gm) == 0 && gm == OCT_GLYPH_QUADRANT);
        assert(oct_parse_glyph_mode("halfblock", &gm) == 0 && gm == OCT_GLYPH_HALFBLOCK);
        assert(oct_parse_glyph_mode("half", &gm) == 0 && gm == OCT_GLYPH_HALFBLOCK);
        assert(oct_parse_glyph_mode("invalid-mode", &gm) != 0);

        assert(strcmp(oct_glyph_mode_name(OCT_GLYPH_QUADRANT), "quadrant") == 0);
        assert(strcmp(oct_glyph_mode_short(OCT_GLYPH_QUADRANT), "QUA") == 0);
        assert(oct_glyph_full_mask(OCT_GLYPH_QUADRANT) == 0x0Fu);

        oct_glyph_subdims(OCT_GLYPH_OCTANT, &sw, &sh);    assert(sw == 2 && sh == 4);
        oct_glyph_subdims(OCT_GLYPH_BRAILLE, &sw, &sh);   assert(sw == 2 && sh == 4);
        oct_glyph_subdims(OCT_GLYPH_SEXTANT, &sw, &sh);   assert(sw == 2 && sh == 3);
        oct_glyph_subdims(OCT_GLYPH_QUADRANT, &sw, &sh);  assert(sw == 2 && sh == 2);
        oct_glyph_subdims(OCT_GLYPH_HALFBLOCK, &sw, &sh); assert(sw == 1 && sh == 2);

        /* Braille LUT spot checks */
        assert(oct_glyph_codepoint(OCT_GLYPH_BRAILLE, 0x00) == 0x0020u);
        assert(oct_glyph_codepoint(OCT_GLYPH_BRAILLE, 0x01) == 0x2801u); /* dot 1 */
        assert(oct_glyph_codepoint(OCT_GLYPH_BRAILLE, 0x02) == 0x2808u); /* dot 4 */
        assert(oct_glyph_codepoint(OCT_GLYPH_BRAILLE, 0x04) == 0x2802u); /* dot 2 */
        assert(oct_glyph_codepoint(OCT_GLYPH_BRAILLE, 0xFF) == 0x28FFu); /* all 8 dots */

        /* Sextant LUT spot checks (Unicode 13.0) */
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x00) == 0x0020u);
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x01) == 0x1FB00u);
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x15) == 0x258Cu); /* ▌ */
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x2A) == 0x2590u); /* ▐ */
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x3E) == 0x1FB3Bu);
        assert(oct_glyph_codepoint(OCT_GLYPH_SEXTANT, 0x3F) == 0x2588u); /* █ */

        /* Complete 16-entry Quadrant LUT verification (Unicode Block Elements U+2580..U+259F) */
        static const uint32_t EXP_QUAD[16] = {
            0x0020u, 0x2598u, 0x259Du, 0x2580u,
            0x2596u, 0x258Cu, 0x259Eu, 0x259Bu,
            0x2597u, 0x259Au, 0x2590u, 0x259Cu,
            0x2584u, 0x2599u, 0x259Fu, 0x2588u
        };
        for (uint8_t qm = 0; qm < 16u; qm++) {
            assert(oct_glyph_codepoint(OCT_GLYPH_QUADRANT, qm) == EXP_QUAD[qm]);
        }

        /* Halfblock LUT spot checks */
        assert(oct_glyph_codepoint(OCT_GLYPH_HALFBLOCK, 0x00) == 0x0020u);
        assert(oct_glyph_codepoint(OCT_GLYPH_HALFBLOCK, 0x01) == 0x2580u); /* ▀ */
        assert(oct_glyph_codepoint(OCT_GLYPH_HALFBLOCK, 0x02) == 0x2584u); /* ▄ */
        assert(oct_glyph_codepoint(OCT_GLYPH_HALFBLOCK, 0x03) == 0x2588u); /* █ */

        /* Synthetic 32x32 RGBA & RGB pattern across all 5 glyph modes x all filter pipelines */
        OctImgRgb pat;
        oct_img_init(&pat);
        assert(oct_img_alloc(&pat, 32, 32, false) == 0);
        uint8_t rgba32[32 * 32 * 4];
        for (size_t y = 0; y < 32; y++) {
            for (size_t x = 0; x < 32; x++) {
                uint8_t r = (uint8_t)(x * 8);
                uint8_t g = (uint8_t)(y * 8);
                uint8_t b = (uint8_t)(((x ^ y) & 15) * 16);
                size_t i = y * 32 + x;
                pat.data[i * 3 + 0] = r;
                pat.data[i * 3 + 1] = g;
                pat.data[i * 3 + 2] = b;
                rgba32[i * 4 + 0] = r;
                rgba32[i * 4 + 1] = g;
                rgba32[i * 4 + 2] = b;
                rgba32[i * 4 + 3] = 255;
            }
        }
        static const char *SPECS[] = {
            "rgb2-fast-24c", "rgb2-exact-24c", "lab-km-24c",
            "rgb2-fast-256c", "fs-err-16c", "bayer-lin-16c",
            "luma-1bit", "clahe-stroke-1bit"
        };
        static const uint8_t WHITE[3] = {255, 255, 255};
        for (int m = 0; m < (int)OCT_GLYPH_COUNT; m++) {
            OctGlyphMode mode = (OctGlyphMode)m;
            OctCellGrid tg;
            assert(oct_grid_init(&tg, 8, 4) == 0);
            for (size_t s = 0; s < sizeof(SPECS) / sizeof(SPECS[0]); s++) {
                OctImgOptions opt;
                oct_img_default_options(&opt);
                const OctImgSpec *sp = oct_img_find_spec(SPECS[s]);
                assert(sp != NULL);
                opt.spec = *sp;
                opt.glyph_mode = mode;
                opt.cols = 8;
                opt.rows = 4;
                assert(oct_img_render_rgb_to_grid(&pat, &opt, &tg, 0, 0, NULL, NULL) == 0);
                assert(oct_img_render_rgba_rect_to_grid(rgba32, 32, 32, WHITE, &opt, &tg, 0, 0, 1, 1, 7, 3) == 0);
                OctByteBuf ansi_out = {0};
                assert(oct_img_render_rgb_ansi(&pat, &opt, &ansi_out) == 0);
                assert(ansi_out.len > 16);
                oct_buf_free(&ansi_out);
            }
            /* OctantCanvas mode init & blit */
            OctantCanvas cv;
            assert(oct_canvas_init_mode(&cv, 6, 3, mode) == 0);
            oct_glyph_subdims(mode, &sw, &sh);
            assert(cv.px_w == 6 * sw && cv.px_h == 3 * sh);
            oct_canvas_set_pixel(&cv, 0, 0, WHITE);
            oct_canvas_blit_to_grid(&cv, &tg, 0, 0);
            assert(tg.cells[0].cp == oct_glyph_codepoint(mode, 0x01));
            oct_canvas_free(&cv);
            oct_grid_free(&tg);
        }
        oct_img_free(&pat);

        /* 7. Rich related-character selection checks for Quadrant (U+2580..U+259F)
         *    and Sextant (Block Elements + Thin 1/8 Bars + Smooth Mosaic Diagonals) */
        {
            OctCellGrid rg;
            assert(oct_grid_init(&rg, 1, 1) == 0);
            OctImgOptions ropt;
            oct_img_default_options(&ropt);
            ropt.spec = *oct_img_find_spec("rgb2-fast-24c");
            ropt.cols = 1;
            ropt.rows = 1;

            /* 7a. Quadrant: bottom 1/8 horizontal bar -> ▁ (U+2581) */
            OctImgRgb qh;
            oct_img_init(&qh);
            assert(oct_img_alloc(&qh, 8, 8, false) == 0);
            memset(qh.data, 250, 8 * 8 * 3);
            for (size_t x = 0; x < 8; x++) {
                size_t i = (7 * 8 + x) * 3;
                qh.data[i] = 10; qh.data[i + 1] = 20; qh.data[i + 2] = 30;
            }
            ropt.glyph_mode = OCT_GLYPH_QUADRANT;
            assert(oct_img_render_rgb_to_grid(&qh, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp == 0x2581u); /* ▁ */
            oct_img_free(&qh);

            /* 7b. Quadrant: left 1/8 vertical bar -> ▏ (U+258F) */
            OctImgRgb qv;
            oct_img_init(&qv);
            assert(oct_img_alloc(&qv, 8, 8, false) == 0);
            memset(qv.data, 250, 8 * 8 * 3);
            for (size_t y = 0; y < 8; y++) {
                size_t i = (y * 8 + 0) * 3;
                qv.data[i] = 200; qv.data[i + 1] = 20; qv.data[i + 2] = 20;
            }
            assert(oct_img_render_rgb_to_grid(&qv, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp == 0x258Fu); /* ▏ */
            oct_img_free(&qv);

            /* 7c. Sextant: 50% horizontal split -> ▀ (U+2580) from Block Elements */
            OctImgRgb shalf;
            oct_img_init(&shalf);
            assert(oct_img_alloc(&shalf, 8, 12, false) == 0);
            for (size_t y = 0; y < 12; y++) {
                for (size_t x = 0; x < 8; x++) {
                    size_t i = (y * 8 + x) * 3;
                    uint8_t v = (y < 6) ? 240u : 20u;
                    shalf.data[i] = shalf.data[i + 1] = shalf.data[i + 2] = v;
                }
            }
            ropt.glyph_mode = OCT_GLYPH_SEXTANT;
            assert(oct_img_render_rgb_to_grid(&shalf, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp == 0x2580u); /* ▀ */
            oct_img_free(&shalf);

            /* 7d. Sextant: interior 1/8 vertical bar at col 3 -> U+1FB72 */
            OctImgRgb sbar;
            oct_img_init(&sbar);
            assert(oct_img_alloc(&sbar, 8, 12, false) == 0);
            memset(sbar.data, 245, 8 * 12 * 3);
            for (size_t y = 0; y < 12; y++) {
                size_t i = (y * 8 + 3) * 3;
                sbar.data[i] = 20; sbar.data[i + 1] = 20; sbar.data[i + 2] = 20;
            }
            assert(oct_img_render_rgb_to_grid(&sbar, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp == 0x1FB72u);
            oct_img_free(&sbar);

            /* 7e. Sextant: Smooth Mosaic Diagonal (UL (0,0) to LMR (1, 2/3) -> U+1FB4F) */
            OctImgRgb sdiag;
            oct_img_init(&sdiag);
            assert(oct_img_alloc(&sdiag, 8, 12, false) == 0);
            for (size_t y = 0; y < 12; y++) {
                for (size_t x = 0; x < 8; x++) {
                    size_t i = (y * 8 + x) * 3;
                    /* below line (0,0)->(8,8): y >= x */
                    bool below = (2 * (int)y + 1) >= (2 * (int)x + 1);
                    sdiag.data[i + 0] = below ? 20u : 240u;
                    sdiag.data[i + 1] = below ? 90u : 240u;
                    sdiag.data[i + 2] = below ? 220u : 240u;
                }
            }
            assert(oct_img_render_rgb_to_grid(&sdiag, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp == 0x1FB4Fu);
            /* Also verify luma-1bit mono mode emits a valid non-zero codepoint */
            ropt.spec = *oct_img_find_spec("luma-1bit");
            assert(oct_img_render_rgb_to_grid(&sdiag, &ropt, &rg, 0, 0, NULL, NULL) == 0);
            assert(rg.cells[0].cp >= 0x1FB3Cu && rg.cells[0].cp <= 0x1FB67u);
            oct_img_free(&sdiag);

            oct_grid_free(&rg);
        }
    }

    printf("ALL LIBOCTANT TESTS PASSED! (composited frame = %zu bytes)\n", frame.len);

    oct_buf_free(&frame);
    oct_grid_free(&grid);
    return 0;
}
