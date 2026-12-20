#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "octant_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <float.h>

#ifndef OCTANT_NO_TTF
static int oct_clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}
#endif

/* ---------------------------------------------------------------------------
 * Line List
 * --------------------------------------------------------------------------- */

void oct_line_list_free(OctLineList *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) {
        free(list->lines[i]);
    }
    free(list->lines);
    list->lines = NULL;
    list->count = 0;
    list->cap = 0;
}

int oct_line_list_push(OctLineList *list, const char *s) {
    if (!list) return -1;
    if (!s) s = "";
    if (list->count == list->cap) {
        size_t ncap = (list->cap > 0) ? (list->cap * 2) : 16;
        if (ncap > SIZE_MAX / sizeof(char *)) return -1;
        char **p = (char **)realloc(list->lines, ncap * sizeof(char *));
        if (!p) return -1;
        list->lines = p;
        list->cap = ncap;
    }
    size_t n = strlen(s);
    char *copy = (char *)malloc(n + 1);
    if (!copy) return -1;
    memcpy(copy, s, n + 1);
    list->lines[list->count++] = copy;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Layer A: Native Terminal Font Text Utilities (Pure C99, Zero Dependencies)
 * --------------------------------------------------------------------------- */

bool oct_cp_is_arabic_script(uint32_t cp) {
    return (cp >= 0x0600u && cp <= 0x06FFu) ||
           (cp >= 0x0750u && cp <= 0x077Fu) ||
           (cp >= 0x08A0u && cp <= 0x08FFu) ||
           (cp >= 0xFB50u && cp <= 0xFDFFu) ||
           (cp >= 0xFE70u && cp <= 0xFEFFu);
}

static bool oct_cp_is_rtl_strong(uint32_t cp) {
    return oct_cp_is_arabic_script(cp) ||
           (cp >= 0x0590u && cp <= 0x05FFu); /* Hebrew */
}

static bool oct_cp_is_ltr_strong(uint32_t cp) {
    return (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x00C0u && cp <= 0x02AFu) ||
           (cp >= 0x0370u && cp <= 0x052Fu);
}

bool oct_text_has_arabic_script(const char *text) {
    if (!text) return false;
    size_t len = strlen(text);
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(text, len, &pos, &cp) > 0) {
            if (oct_cp_is_arabic_script(cp)) return true;
        }
    }
    return false;
}

OctTextDir oct_text_detect_dir(const char *text, size_t len, OctTextDir mode) {
    if (mode == OCT_DIR_RTL) return OCT_DIR_RTL;
    if (mode == OCT_DIR_LTR) return OCT_DIR_LTR;
    if (!text || len == 0) return OCT_DIR_LTR;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(text, len, &pos, &cp) <= 0) break;
        if (oct_cp_is_rtl_strong(cp)) return OCT_DIR_RTL;
        if (oct_cp_is_ltr_strong(cp)) return OCT_DIR_LTR;
    }
    return OCT_DIR_LTR;
}

static bool oct_is_arabic_harakat(uint32_t cp) {
    return (cp >= 0x064Bu && cp <= 0x065Fu) ||
           (cp == 0x0670) ||
           (cp >= 0x06D6 && cp <= 0x06ED);
}

typedef enum {
    OCT_JOIN_NONE = 0,
    OCT_JOIN_RIGHT = 1,
    OCT_JOIN_DUAL = 2
} OctJoinType;

typedef struct {
    uint32_t base_cp;
    OctJoinType join_type;
    uint32_t isolated;
    uint32_t final_form;
    uint32_t initial_form;
    uint32_t medial_form;
} OctArabicGlyphMap;

static const OctArabicGlyphMap OCT_ARABIC_MAP[] = {
    {0x0621, OCT_JOIN_NONE,  0xFE80, 0xFE80, 0xFE80, 0xFE80},
    {0x0622, OCT_JOIN_RIGHT, 0xFE81, 0xFE82, 0xFE81, 0xFE82},
    {0x0623, OCT_JOIN_RIGHT, 0xFE83, 0xFE84, 0xFE83, 0xFE84},
    {0x0624, OCT_JOIN_RIGHT, 0xFE85, 0xFE86, 0xFE85, 0xFE86},
    {0x0625, OCT_JOIN_RIGHT, 0xFE87, 0xFE88, 0xFE87, 0xFE88},
    {0x0626, OCT_JOIN_DUAL,  0xFE89, 0xFE8A, 0xFE8B, 0xFE8C},
    {0x0627, OCT_JOIN_RIGHT, 0xFE8D, 0xFE8E, 0xFE8D, 0xFE8E},
    {0x0628, OCT_JOIN_DUAL,  0xFE8F, 0xFE90, 0xFE91, 0xFE92},
    {0x0629, OCT_JOIN_RIGHT, 0xFE93, 0xFE94, 0xFE93, 0xFE94},
    {0x062A, OCT_JOIN_DUAL,  0xFE95, 0xFE96, 0xFE97, 0xFE98},
    {0x062B, OCT_JOIN_DUAL,  0xFE99, 0xFE9A, 0xFE9B, 0xFE9C},
    {0x062C, OCT_JOIN_DUAL,  0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0},
    {0x062D, OCT_JOIN_DUAL,  0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4},
    {0x062E, OCT_JOIN_DUAL,  0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8},
    {0x062F, OCT_JOIN_RIGHT, 0xFEA9, 0xFEAA, 0xFEA9, 0xFEAA},
    {0x0630, OCT_JOIN_RIGHT, 0xFEAB, 0xFEAC, 0xFEAB, 0xFEAC},
    {0x0631, OCT_JOIN_RIGHT, 0xFEAD, 0xFEAE, 0xFEAD, 0xFEAE},
    {0x0632, OCT_JOIN_RIGHT, 0xFEAF, 0xFEB0, 0xFEAF, 0xFEB0},
    {0x0633, OCT_JOIN_DUAL,  0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4},
    {0x0634, OCT_JOIN_DUAL,  0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8},
    {0x0635, OCT_JOIN_DUAL,  0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC},
    {0x0636, OCT_JOIN_DUAL,  0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0},
    {0x0637, OCT_JOIN_DUAL,  0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4},
    {0x0638, OCT_JOIN_DUAL,  0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8},
    {0x0639, OCT_JOIN_DUAL,  0xFEC9, 0xFECA, 0xFECB, 0xFECC},
    {0x063A, OCT_JOIN_DUAL,  0xFECD, 0xFECE, 0xFECF, 0xFED0},
    {0x0641, OCT_JOIN_DUAL,  0xFED1, 0xFED2, 0xFED3, 0xFED4},
    {0x0642, OCT_JOIN_DUAL,  0xFED5, 0xFED6, 0xFED7, 0xFED8},
    {0x0643, OCT_JOIN_DUAL,  0xFED9, 0xFEDA, 0xFEDB, 0xFEDC},
    {0x0644, OCT_JOIN_DUAL,  0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0},
    {0x0645, OCT_JOIN_DUAL,  0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4},
    {0x0646, OCT_JOIN_DUAL,  0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8},
    {0x0647, OCT_JOIN_DUAL,  0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC},
    {0x0648, OCT_JOIN_RIGHT, 0xFEED, 0xFEEE, 0xFEED, 0xFEEE},
    {0x0649, OCT_JOIN_DUAL,  0xFEEF, 0xFEF0, 0xFBE8, 0xFBE9},
    {0x064A, OCT_JOIN_DUAL,  0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4},
    {0x067E, OCT_JOIN_DUAL,  0xFB56, 0xFB57, 0xFB58, 0xFB59},
    {0x0686, OCT_JOIN_DUAL,  0xFB7A, 0xFB7B, 0xFB7C, 0xFB7D},
    {0x0698, OCT_JOIN_RIGHT, 0xFB8A, 0xFB8B, 0xFB8A, 0xFB8B},
    {0x06A9, OCT_JOIN_DUAL,  0xFB8E, 0xFB8F, 0xFB90, 0xFB91},
    {0x06AF, OCT_JOIN_DUAL,  0xFB92, 0xFB93, 0xFB94, 0xFB95},
    {0x06CC, OCT_JOIN_DUAL,  0xFBFC, 0xFBFD, 0xFBFE, 0xFBFF}
};

static const OctArabicGlyphMap *oct_find_arabic_map(uint32_t cp) {
    size_t n = sizeof(OCT_ARABIC_MAP) / sizeof(OCT_ARABIC_MAP[0]);
    for (size_t i = 0; i < n; i++) {
        if (OCT_ARABIC_MAP[i].base_cp == cp) {
            return &OCT_ARABIC_MAP[i];
        }
    }
    return NULL;
}

static bool oct_can_join_prev(const OctArabicGlyphMap *prev_m) {
    if (!prev_m) return false;
    return prev_m->join_type == OCT_JOIN_DUAL;
}

static bool oct_can_join_next(const OctArabicGlyphMap *next_m) {
    if (!next_m) return false;
    return next_m->join_type == OCT_JOIN_RIGHT || next_m->join_type == OCT_JOIN_DUAL;
}

int oct_text_reshape_arabic_utf8(const char *src_utf8, bool delete_harakat, bool support_ligatures, OctByteBuf *out_utf8) {
    size_t src_len = strlen(src_utf8);
    if (src_len == 0) {
        return oct_buf_push_u8(out_utf8, '\0');
    }

    uint32_t *cps = (uint32_t *)malloc((src_len + 1) * sizeof(uint32_t));
    if (!cps) return -1;

    size_t n_cps = 0;
    size_t pos = 0;
    while (pos < src_len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(src_utf8, src_len, &pos, &cp) > 0) {
            if (delete_harakat && oct_is_arabic_harakat(cp)) {
                continue;
            }
            cps[n_cps++] = cp;
        }
    }

    uint32_t *shaped = (uint32_t *)malloc((n_cps + 1) * sizeof(uint32_t));
    if (!shaped) {
        free(cps);
        return -1;
    }

    for (size_t i = 0; i < n_cps; i++) {
        uint32_t cp = cps[i];
        const OctArabicGlyphMap *m = oct_find_arabic_map(cp);
        if (!m) {
            shaped[i] = cp;
            continue;
        }
        if (m->join_type == OCT_JOIN_NONE) {
            shaped[i] = m->isolated;
            continue;
        }

        const OctArabicGlyphMap *prev_m = NULL;
        for (size_t k = i; k > 0; k--) {
            if (oct_is_arabic_harakat(cps[k - 1])) continue;
            prev_m = oct_find_arabic_map(cps[k - 1]);
            break;
        }

        const OctArabicGlyphMap *next_m = NULL;
        for (size_t k = i + 1; k < n_cps; k++) {
            if (oct_is_arabic_harakat(cps[k])) continue;
            next_m = oct_find_arabic_map(cps[k]);
            break;
        }

        bool j_prev = oct_can_join_prev(prev_m);
        bool j_next = oct_can_join_next(next_m);

        if (m->join_type == OCT_JOIN_RIGHT) {
            shaped[i] = j_prev ? m->final_form : m->isolated;
        } else {
            if (j_prev && j_next) {
                shaped[i] = m->medial_form;
            } else if (j_prev && !j_next) {
                shaped[i] = m->final_form;
            } else if (!j_prev && j_next) {
                shaped[i] = m->initial_form;
            } else {
                shaped[i] = m->isolated;
            }
        }
    }

    size_t out_n = 0;
    uint32_t *final_cps = (uint32_t *)malloc((n_cps + 1) * sizeof(uint32_t));
    if (!final_cps) {
        free(cps);
        free(shaped);
        return -1;
    }

    for (size_t i = 0; i < n_cps; i++) {
        if (support_ligatures && i + 1 < n_cps) {
            uint32_t a = shaped[i];
            uint32_t b = shaped[i + 1];
            uint32_t lig = 0;
            if (a == 0xFEDF && b == 0xFE8E) lig = 0xFEFC;
            else if (a == 0xFEE0 && b == 0xFE8E) lig = 0xFEFB;
            else if (a == 0xFEDF && b == 0xFE82) lig = 0xFEF6;
            else if (a == 0xFEE0 && b == 0xFE82) lig = 0xFEF5;
            else if (a == 0xFEDF && b == 0xFE84) lig = 0xFEF8;
            else if (a == 0xFEE0 && b == 0xFE84) lig = 0xFEF7;
            else if (a == 0xFEDF && b == 0xFE88) lig = 0xFEFA;
            else if (a == 0xFEE0 && b == 0xFE88) lig = 0xFEF9;

            if (lig != 0) {
                final_cps[out_n++] = lig;
                i++;
                continue;
            }
        }
        final_cps[out_n++] = shaped[i];
    }

    for (size_t i = 0; i < out_n; i++) {
        char u8[5];
        int n = oct_utf8_encode(final_cps[i], u8);
        if (oct_buf_append(out_utf8, u8, (size_t)n) != 0) {
            free(cps);
            free(shaped);
            free(final_cps);
            return -1;
        }
    }
    if (oct_buf_push_u8(out_utf8, '\0') != 0) {
        free(cps);
        free(shaped);
        free(final_cps);
        return -1;
    }

    free(cps);
    free(shaped);
    free(final_cps);
    return 0;
}


static bool oct_native_cp_zero_width(uint32_t cp) {
    return (cp >= 0x0300u && cp <= 0x036Fu) ||
           (cp >= 0x064Bu && cp <= 0x065Fu) ||
           (cp == 0x0670u) ||
           (cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu);
}

static bool oct_native_cp_wide(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           (cp >= 0x2E80u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE6Fu) ||
           (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0x1F300u && cp <= 0x1FAFFu);
}

static uint32_t oct_mirror_bracket(uint32_t cp) {
    switch (cp) {
        case '(': return ')'; case ')': return '(';
        case '[': return ']'; case ']': return '[';
        case '{': return '}'; case '}': return '{';
        case '<': return '>'; case '>': return '<';
        case 0x00ABu: return 0x00BBu;
        case 0x00BBu: return 0x00ABu;
        default: return cp;
    }
}

/* Reverses an RTL line while keeping embedded Latin/digit runs in LTR order */
int oct_text_visual_rtl_utf8(const char *src_utf8, OctByteBuf *out_utf8) {
    if (!src_utf8 || !out_utf8) return -1;
    size_t len = strlen(src_utf8);
    if (len == 0) return oct_buf_push_u8(out_utf8, '\0');

    uint32_t *cps = (uint32_t *)malloc((len + 1) * sizeof(uint32_t));
    if (!cps) return -1;
    size_t n = 0, pos = 0;
    while (pos < len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(src_utf8, len, &pos, &cp) <= 0) break;
        cps[n++] = cp;
    }

    /* Reverse full line */
    for (size_t a = 0, b = n ? n - 1 : 0; a < b; a++, b--) {
        uint32_t tmp = cps[a];
        cps[a] = oct_mirror_bracket(cps[b]);
        cps[b] = oct_mirror_bracket(tmp);
    }
    if (n % 2 == 1) cps[n / 2] = oct_mirror_bracket(cps[n / 2]);

    /* Re-reverse contiguous LTR/number runs back to LTR */
    size_t i = 0;
    while (i < n) {
        bool is_ltr_ch = oct_cp_is_ltr_strong(cps[i]) || (cps[i] >= '0' && cps[i] <= '9') ||
                         (cps[i] >= 0x06F0u && cps[i] <= 0x06F9u) ||
                         (cps[i] >= 0x0660u && cps[i] <= 0x0669u);
        if (!is_ltr_ch) { i++; continue; }
        size_t j = i;
        while (j < n) {
            uint32_t c = cps[j];
            bool cont = oct_cp_is_ltr_strong(c) || (c >= '0' && c <= '9') ||
                        (c >= 0x06F0u && c <= 0x06F9u) || (c >= 0x0660u && c <= 0x0669u) ||
                        c == '.' || c == '-' || c == '_' || c == '/' || c == ':';
            if (!cont) break;
            j++;
        }
        /* Trim trailing punctuation from LTR run */
        while (j > i && (cps[j - 1] == '.' || cps[j - 1] == '-' || cps[j - 1] == ':' || cps[j - 1] == '/')) j--;
        for (size_t a = i, b = j ? j - 1 : 0; a < b; a++, b--) {
            uint32_t tmp = cps[a]; cps[a] = cps[b]; cps[b] = tmp;
        }
        i = (j > i) ? j : (i + 1);
    }

    for (size_t k = 0; k < n; k++) {
        char u8[5];
        int ulen = oct_utf8_encode(cps[k], u8);
        if (oct_buf_append(out_utf8, u8, (size_t)ulen) != 0) {
            free(cps);
            return -1;
        }
    }
    free(cps);
    return oct_buf_push_u8(out_utf8, '\0');
}

size_t oct_text_measure_cells(const char *utf8_text, size_t len) {
    if (!utf8_text || len == 0) return 0;
    size_t pos = 0, cols = 0;
    while (pos < len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(utf8_text, len, &pos, &cp) <= 0) break;
        if (cp == '\n' || cp == '\r') break;
        if (oct_native_cp_zero_width(cp)) continue;
        cols += oct_native_cp_wide(cp) ? 2u : 1u;
    }
    return cols;
}

int oct_text_wrap_cells(const char *utf8_text, size_t max_cols, OctLineList *out_lines) {
    if (!out_lines) return -1;
    memset(out_lines, 0, sizeof(*out_lines));
    if (!utf8_text) return 0;

    size_t len = strlen(utf8_text);
    if (len == 0) return oct_line_list_push(out_lines, "");

    if (max_cols == 0) {
        size_t i = 0;
        while (i <= len) {
            size_t st = i;
            while (i < len && utf8_text[i] != '\n') i++;
            size_t en = i;
            if (en > st && utf8_text[en - 1] == '\r') en--;
            char *s = (char *)malloc(en - st + 1);
            if (!s) { oct_line_list_free(out_lines); return -1; }
            if (en > st) memcpy(s, utf8_text + st, en - st);
            s[en - st] = '\0';
            int rc = oct_line_list_push(out_lines, s);
            free(s);
            if (rc != 0) { oct_line_list_free(out_lines); return -1; }
            if (i == len) break;
            i++;
        }
        return 0;
    }

    OctByteBuf cur_line = {0};
    OctByteBuf cur_word = {0};
    size_t cur_line_cols = 0;

    for (size_t i = 0; i <= len; i++) {
        char ch = (i < len) ? utf8_text[i] : ' ';
        bool is_sep = (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || i == len);

        if (!is_sep) {
            if (oct_buf_push_u8(&cur_word, (uint8_t)ch) != 0) goto fail;
        } else {
            if (cur_word.len > 0) {
                size_t word_cols = oct_text_measure_cells((const char *)cur_word.data, cur_word.len);
                if (word_cols > max_cols) {
                    if (cur_line.len > 0) {
                        char *ls = NULL;
                        if (oct_buf_to_cstr(&cur_line, &ls) != 0) goto fail;
                        int rc = oct_line_list_push(out_lines, ls);
                        free(ls);
                        oct_buf_free(&cur_line);
                        cur_line_cols = 0;
                        if (rc != 0) goto fail;
                    }
                    /* Hard-break oversized word by cluster */
                    size_t pos = 0;
                    while (pos < cur_word.len) {
                        size_t chunk_end = pos;
                        size_t chunk_cols = 0;
                        while (chunk_end < cur_word.len) {
                            size_t cl = oct_cluster_len((const char *)(cur_word.data + chunk_end),
                                                        cur_word.len - chunk_end);
                            size_t cw = oct_text_measure_cells((const char *)(cur_word.data + chunk_end), cl);
                            if (chunk_cols > 0 && chunk_cols + cw > max_cols) break;
                            chunk_end += cl;
                            chunk_cols += cw;
                        }
                        if (chunk_end == pos) chunk_end = pos + 1;
                        if (chunk_end < cur_word.len) {
                            char *s = (char *)malloc(chunk_end - pos + 1);
                            if (!s) goto fail;
                            memcpy(s, cur_word.data + pos, chunk_end - pos);
                            s[chunk_end - pos] = '\0';
                            int rc = oct_line_list_push(out_lines, s);
                            free(s);
                            if (rc != 0) goto fail;
                        } else {
                            if (oct_buf_append(&cur_line, cur_word.data + pos, chunk_end - pos) != 0) goto fail;
                            cur_line_cols = chunk_cols;
                        }
                        pos = chunk_end;
                    }
                } else if (cur_line.len > 0 && cur_line_cols + 1 + word_cols > max_cols) {
                    char *ls = NULL;
                    if (oct_buf_to_cstr(&cur_line, &ls) != 0) goto fail;
                    int rc = oct_line_list_push(out_lines, ls);
                    free(ls);
                    oct_buf_free(&cur_line);
                    if (rc != 0) goto fail;
                    if (oct_buf_append(&cur_line, cur_word.data, cur_word.len) != 0) goto fail;
                    cur_line_cols = word_cols;
                } else {
                    if (cur_line.len > 0) {
                        if (oct_buf_push_u8(&cur_line, ' ') != 0) goto fail;
                        cur_line_cols += 1;
                    }
                    if (oct_buf_append(&cur_line, cur_word.data, cur_word.len) != 0) goto fail;
                    cur_line_cols += word_cols;
                }
                oct_buf_free(&cur_word);
            }
            if (ch == '\n') {
                char *ls = NULL;
                if (oct_buf_to_cstr(&cur_line, &ls) != 0) goto fail;
                int rc = oct_line_list_push(out_lines, ls);
                free(ls);
                oct_buf_free(&cur_line);
                cur_line_cols = 0;
                if (rc != 0) goto fail;
            }
        }
    }

    if (cur_line.len > 0 || out_lines->count == 0) {
        char *ls = NULL;
        if (oct_buf_to_cstr(&cur_line, &ls) != 0) goto fail;
        int rc = oct_line_list_push(out_lines, ls);
        free(ls);
        if (rc != 0) goto fail;
    }

    oct_buf_free(&cur_line);
    oct_buf_free(&cur_word);
    return 0;

fail:
    oct_buf_free(&cur_line);
    oct_buf_free(&cur_word);
    oct_line_list_free(out_lines);
    return -1;
}

int oct_text_draw_native_box(
    OctCellGrid *grid,
    int col, int row,
    int box_cols, int box_rows,
    const char *utf8_text,
    OctAlign align,
    OctTextDir dir_mode,
    bool wrap,
    bool shape_for_dumb_term,
    const uint8_t fg[3],
    const uint8_t bg[3],
    uint8_t style_flags
) {
    if (!grid || !grid->cells || !utf8_text || box_cols <= 0) return 0;

    OctLineList lines = {0};
    if (oct_text_wrap_cells(utf8_text, wrap ? (size_t)box_cols : 0, &lines) != 0) return 0;

    int rows_drawn = 0;
    for (size_t i = 0; i < lines.count; i++) {
        if (box_rows > 0 && rows_drawn >= box_rows) break;
        const char *src_line = lines.lines[i];
        OctTextDir ldir = oct_text_detect_dir(src_line, strlen(src_line), dir_mode);

        OctByteBuf shaped = {0};
        OctByteBuf visual = {0};
        const char *draw_line = src_line;

        if (shape_for_dumb_term && (ldir == OCT_DIR_RTL || oct_text_has_arabic_script(src_line))) {
            if (oct_text_reshape_arabic_utf8(src_line, false, true, &shaped) == 0 && shaped.data) {
                if (ldir == OCT_DIR_RTL &&
                    oct_text_visual_rtl_utf8((const char *)shaped.data, &visual) == 0 && visual.data) {
                    draw_line = (const char *)visual.data;
                } else {
                    draw_line = (const char *)shaped.data;
                }
            }
        }

        size_t line_cols = oct_text_measure_cells(draw_line, strlen(draw_line));
        int x = col;
        if (align == OCT_ALIGN_RIGHT && (int)line_cols < box_cols) {
            x = col + (box_cols - (int)line_cols);
        } else if (align == OCT_ALIGN_CENTER && (int)line_cols < box_cols) {
            x = col + (box_cols - (int)line_cols) / 2;
        }

        oct_grid_draw_native_text(grid, x, row + rows_drawn, box_cols - (x - col),
                                  draw_line, fg, bg, style_flags);

        oct_buf_free(&shaped);
        oct_buf_free(&visual);
        rows_drawn++;
    }

    oct_line_list_free(&lines);
    return rows_drawn;
}

/* ---------------------------------------------------------------------------
 * Layer B: OctantCanvas (Always Available)
 * --------------------------------------------------------------------------- */

int oct_canvas_init_mode(OctantCanvas *c, size_t cols, size_t rows, OctGlyphMode mode) {
    if (!c) return -1;
    memset(c, 0, sizeof(*c));
    if (cols == 0 || rows == 0) return -1;
    size_t sub_w = 2u, sub_h = 4u;
    oct_glyph_subdims(mode, &sub_w, &sub_h);
    if (cols > SIZE_MAX / sub_w || rows > SIZE_MAX / sub_h) return -1;
    size_t px_w = cols * sub_w;
    size_t px_h = rows * sub_h;
    if (px_w > SIZE_MAX / px_h) return -1;
    size_t n_px = px_w * px_h;
    size_t n_cells = cols * rows;
    if (n_cells > SIZE_MAX / 3) return -1;

    c->cols = cols;
    c->rows = rows;
    c->px_w = px_w;
    c->px_h = px_h;
    c->glyph_mode = mode;
    c->sub_w = sub_w;
    c->sub_h = sub_h;

    c->bits = (uint8_t *)calloc(n_px, 1);
    c->bg_rgb = (uint8_t *)calloc(n_cells * 3, 1);
    c->fg_rgb = (uint8_t *)calloc(n_cells * 3, 1);
    if (!c->bits || !c->bg_rgb || !c->fg_rgb) {
        free(c->bits); free(c->bg_rgb); free(c->fg_rgb);
        memset(c, 0, sizeof(*c));
        return -1;
    }

    static const uint8_t DEF_FG[3] = {255, 241, 204};
    static const uint8_t DEF_BG[3] = {7, 59, 99};
    oct_canvas_clear(c, DEF_FG, DEF_BG);
    oct_build_glyph_lut(mode, c->octant_lut);
    return 0;
}

int oct_canvas_init(OctantCanvas *c, size_t cols, size_t rows) {
    return oct_canvas_init_mode(c, cols, rows, OCT_GLYPH_OCTANT);
}

void oct_canvas_free(OctantCanvas *c) {
    if (!c) return;
    free(c->bits);
    free(c->bg_rgb);
    free(c->fg_rgb);
    memset(c, 0, sizeof(*c));
}

void oct_canvas_clear(OctantCanvas *c, const uint8_t fg[3], const uint8_t bg[3]) {
    if (!c || !c->bits) return;
    memset(c->bits, 0, c->px_w * c->px_h);
    size_t n_cells = c->cols * c->rows;
    uint8_t fr = fg ? fg[0] : 255u, fg_ = fg ? fg[1] : 241u, fb = fg ? fg[2] : 204u;
    uint8_t br = bg ? bg[0] : 7u,   bg_ = bg ? bg[1] : 59u,  bb = bg ? bg[2] : 99u;
    for (size_t i = 0; i < n_cells; i++) {
        c->fg_rgb[i * 3 + 0] = fr; c->fg_rgb[i * 3 + 1] = fg_; c->fg_rgb[i * 3 + 2] = fb;
        c->bg_rgb[i * 3 + 0] = br; c->bg_rgb[i * 3 + 1] = bg_; c->bg_rgb[i * 3 + 2] = bb;
    }
}

void oct_canvas_set_pixel(OctantCanvas *c, int x, int y, const uint8_t fg_rgb[3]) {
    if (!c || !c->bits || x < 0 || y < 0) return;
    size_t ux = (size_t)x;
    size_t uy = (size_t)y;
    if (ux >= c->px_w || uy >= c->px_h) return;
    c->bits[uy * c->px_w + ux] = 1u;
    if (fg_rgb && c->fg_rgb) {
        size_t sw = c->sub_w ? c->sub_w : 2u;
        size_t sh = c->sub_h ? c->sub_h : 4u;
        size_t cell = (uy / sh) * c->cols + (ux / sw);
        c->fg_rgb[cell * 3 + 0] = fg_rgb[0];
        c->fg_rgb[cell * 3 + 1] = fg_rgb[1];
        c->fg_rgb[cell * 3 + 2] = fg_rgb[2];
    }
}

void oct_canvas_set_cell_bg(OctantCanvas *c, size_t col, size_t row, const uint8_t bg_rgb[3]) {
    if (!c || !c->bg_rgb || !bg_rgb || col >= c->cols || row >= c->rows) return;
    size_t cell = row * c->cols + col;
    c->bg_rgb[cell * 3 + 0] = bg_rgb[0];
    c->bg_rgb[cell * 3 + 1] = bg_rgb[1];
    c->bg_rgb[cell * 3 + 2] = bg_rgb[2];
}

void oct_canvas_blit_to_grid(const OctantCanvas *canvas, OctCellGrid *dst_grid,
                             int dst_col, int dst_row) {
    if (!canvas || !canvas->bits || !dst_grid || !dst_grid->cells) return;
    size_t sw = canvas->sub_w ? canvas->sub_w : 2u;
    size_t sh = canvas->sub_h ? canvas->sub_h : 4u;
    uint8_t full_mask = oct_glyph_full_mask(canvas->glyph_mode);
    for (size_t r = 0; r < canvas->rows; r++) {
        int gr = dst_row + (int)r;
        if (gr < 0 || (size_t)gr >= dst_grid->rows) continue;
        for (size_t c = 0; c < canvas->cols; c++) {
            int gc = dst_col + (int)c;
            if (gc < 0 || (size_t)gc >= dst_grid->cols) continue;
            uint8_t mask = 0;
            size_t x = c * sw, y = r * sh;
            for (size_t dy = 0; dy < sh; dy++) {
                for (size_t dx = 0; dx < sw; dx++) {
                    if (canvas->bits[(y + dy) * canvas->px_w + x + dx] != 0)
                        mask |= (uint8_t)(1u << (dy * sw + dx));
                }
            }
            size_t idx = r * canvas->cols + c;
            OctCell cell;
            memset(&cell, 0, sizeof(cell));
            cell.cp = canvas->octant_lut[mask];
            if (mask != 0x00u) {
                memcpy(cell.fg, &canvas->fg_rgb[idx * 3], 3);
                cell.flags |= OCT_CELL_HAS_FG;
            }
            if (mask != full_mask || canvas->glyph_mode == OCT_GLYPH_BRAILLE) {
                memcpy(cell.bg, &canvas->bg_rgb[idx * 3], 3);
                cell.flags |= OCT_CELL_HAS_BG;
            }
            oct_grid_put_cell(dst_grid, (size_t)gc, (size_t)gr, &cell);
        }
    }
}

int oct_canvas_render_ansi(const OctantCanvas *canvas, OctColorMode mode,
                           bool emit_color, OctByteBuf *out_ansi) {
    if (!canvas || !canvas->bits || !out_ansi) return -1;
    OctCellGrid tmp;
    if (oct_grid_init(&tmp, canvas->cols, canvas->rows) != 0) return -1;
    oct_canvas_blit_to_grid(canvas, &tmp, 0, 0);
    int rc = oct_grid_render_ansi(&tmp, emit_color ? mode : OCT_COLOR_MONO, false, true, out_ansi);
    oct_grid_free(&tmp);
    if (rc == 0) rc = oct_buf_push_u8(out_ansi, '\0');
    return rc;
}

#ifndef OCTANT_NO_TTF
/* ---------------------------------------------------------------------------
 * Proportional TTF Shaping & Rasterization (FreeType + HarfBuzz + FriBidi)
 * --------------------------------------------------------------------------- */

/* Standard UAX #9 paragraph direction resolution via FriBidi */
static __attribute__((unused)) FriBidiParType oct_resolve_fribidi_par_type(const char *text, OctTextDir dir_mode) {
    if (dir_mode == OCT_DIR_RTL) return FRIBIDI_PAR_RTL;
    if (dir_mode == OCT_DIR_LTR) return FRIBIDI_PAR_LTR;
    if (!text || text[0] == '\0') return FRIBIDI_PAR_ON;

    size_t len = strlen(text);
    FriBidiChar *u32 = (FriBidiChar *)malloc((len + 1) * sizeof(FriBidiChar));
    if (!u32) return FRIBIDI_PAR_ON;

    FriBidiStrIndex u32_len = fribidi_charset_to_unicode(FRIBIDI_CHAR_SET_UTF8, text, (FriBidiStrIndex)len, u32);
    if (u32_len <= 0) {
        free(u32);
        return FRIBIDI_PAR_ON;
    }

    FriBidiCharType *types = (FriBidiCharType *)malloc((size_t)u32_len * sizeof(FriBidiCharType));
    if (!types) {
        free(u32);
        return FRIBIDI_PAR_ON;
    }

    fribidi_get_bidi_types(u32, u32_len, types);
    FriBidiParType ptype = fribidi_get_par_direction(types, u32_len);

    free(u32);
    free(types);
    return ptype;
}

/* Reorders logical UTF-8 text into visual left-to-right order using FriBidi UAX #9 */
static int oct_bidi_reorder_utf8_internal(const char *src_utf8, FriBidiParType ptype, OctByteBuf *out_utf8) {
    size_t src_len = strlen(src_utf8);
    if (src_len == 0) {
        return oct_buf_push_u8(out_utf8, '\0');
    }

    FriBidiChar *u32 = (FriBidiChar *)malloc((src_len + 1) * sizeof(FriBidiChar));
    if (!u32) return -1;

    FriBidiStrIndex u32_len = fribidi_charset_to_unicode(FRIBIDI_CHAR_SET_UTF8, src_utf8, (FriBidiStrIndex)src_len, u32);
    if (u32_len <= 0) {
        free(u32);
        return oct_buf_push_u8(out_utf8, '\0');
    }

    FriBidiCharType *types = (FriBidiCharType *)malloc((size_t)u32_len * sizeof(FriBidiCharType));
    FriBidiLevel *levels = (FriBidiLevel *)malloc((size_t)u32_len * sizeof(FriBidiLevel));
    if (!types || !levels) {
        free(u32);
        free(types);
        free(levels);
        return -1;
    }

    fribidi_get_bidi_types(u32, u32_len, types);
    FriBidiParType resolved = ptype;
    if (!fribidi_get_par_embedding_levels(types, u32_len, &resolved, levels))
        memset(levels, 0, (size_t)u32_len * sizeof(*levels));
    FriBidiLevel max_lvl = fribidi_reorder_line(0, types, u32_len, 0, resolved, levels, u32, NULL);
    (void)max_lvl;

    char *out_c = (char *)malloc((size_t)u32_len * 4 + 4);
    if (!out_c) {
        free(u32);
        free(types);
        free(levels);
        return -1;
    }

    FriBidiStrIndex out_bytes = fribidi_unicode_to_charset(FRIBIDI_CHAR_SET_UTF8, u32, u32_len, out_c);
    if (out_bytes < 0) {
        free(u32);
        free(types);
        free(levels);
        free(out_c);
        return -1;
    }

    int rc = oct_buf_append(out_utf8, out_c, (size_t)out_bytes);
    if (rc == 0) rc = oct_buf_push_u8(out_utf8, '\0');

    free(u32);
    free(types);
    free(levels);
    free(out_c);
    return rc;
}

static int oct_prepare_line_for_display(const char *line_text, OctTextDir dir_mode, OctByteBuf *out_display) {
    (void)dir_mode;
    if (!line_text) return oct_buf_push_u8(out_display, '\0');
    /* Keep Unicode in logical order. FriBidi visual reordering before HarfBuzz
       breaks Arabic joining and detaches combining marks. HarfBuzz shapes it. */
    return oct_buf_append(out_display, line_text, strlen(line_text) + 1);
}

void oct_ttf_font_init(OctTTFFont *font) {
    memset(font, 0, sizeof(*font));
    font->current_size = 0;
    font->initialized = false;
}

static void oct_font_cache_clear(OctTTFFont *font) {
    free(font->cache_text);  font->cache_text = NULL;
    free(font->cache_infos); font->cache_infos = NULL;
    free(font->cache_pos);   font->cache_pos = NULL;
    font->cache_cnt = 0;
}

void oct_ttf_font_free(OctTTFFont *font) {
    if (!font) return;
    oct_font_cache_clear(font);
    if (font->hb_font) {
        hb_font_destroy(font->hb_font);
        font->hb_font = NULL;
    }
    if (font->hb_face) {
        hb_face_destroy(font->hb_face);
        font->hb_face = NULL;
    }
    if (font->ft_face) {
        FT_Done_Face(font->ft_face);
        font->ft_face = NULL;
    }
    if (font->ft_lib) {
        FT_Done_FreeType(font->ft_lib);
        font->ft_lib = NULL;
    }
    if (font->hb_blob) {
        hb_blob_destroy(font->hb_blob);
        font->hb_blob = NULL;
    }
    free(font->font_bytes);
    font->font_bytes = NULL;
    font->font_bytes_len = 0;
    free(font->path);
    font->path = NULL;
    font->current_size = 0;
    font->initialized = false;
}

static void oct_noop_free(void *ptr) {
    (void)ptr;
}

int oct_load_font(const char *path, int size_opt, OctTTFFont *out_font) {
    oct_ttf_font_init(out_font);
    if (!path || path[0] == '\0') {
        fprintf(stderr, "[oct_load_font] empty path\n");
        return -1;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        perror("[oct_load_font] fopen");
        return -1;
    }

    long sz = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long end_pos = ftell(f);
        if (end_pos > 0) sz = end_pos;
        rewind(f);
    }

    OctByteBuf file_buf = {0};
    if (sz > 0 && oct_buf_reserve(&file_buf, (size_t)sz) != 0) {
        fclose(f);
        return -1;
    }

    uint8_t chunk[8192];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0 && oct_buf_append(&file_buf, chunk, n) != 0) {
            fclose(f);
            oct_buf_free(&file_buf);
            return -1;
        }
        if (n < sizeof(chunk)) {
            if (ferror(f)) {
                perror("[oct_load_font] fread");
                fclose(f);
                oct_buf_free(&file_buf);
                return -1;
            }
            break;
        }
    }
    fclose(f);

    if (file_buf.len == 0) {
        oct_buf_free(&file_buf);
        fprintf(stderr, "[oct_load_font] empty font file: %s\n", path);
        return -1;
    }

    out_font->font_bytes = (uint8_t *)malloc(file_buf.len);
    if (!out_font->font_bytes) {
        oct_buf_free(&file_buf);
        return -1;
    }
    memcpy(out_font->font_bytes, file_buf.data, file_buf.len);
    out_font->font_bytes_len = file_buf.len;
    oct_buf_free(&file_buf);

    FT_Error ft_err = FT_Init_FreeType(&out_font->ft_lib);
    if (ft_err != 0) {
        fprintf(stderr, "[oct_load_font] FT_Init_FreeType failed: %d\n", (int)ft_err);
        oct_ttf_font_free(out_font);
        return -1;
    }

    ft_err = FT_New_Memory_Face(out_font->ft_lib,
                                (const FT_Byte *)out_font->font_bytes,
                                (FT_Long)out_font->font_bytes_len,
                                0,
                                &out_font->ft_face);
    if (ft_err != 0) {
        fprintf(stderr, "[oct_load_font] FT_New_Memory_Face failed: %d\n", (int)ft_err);
        oct_ttf_font_free(out_font);
        return -1;
    }

    out_font->hb_blob = hb_blob_create((const char *)out_font->font_bytes,
                                       (unsigned int)out_font->font_bytes_len,
                                       HB_MEMORY_MODE_READONLY,
                                       out_font->font_bytes,
                                       oct_noop_free);
    if (!out_font->hb_blob || hb_blob_get_length(out_font->hb_blob) == 0) {
        fprintf(stderr, "[oct_load_font] hb_blob_create failed\n");
        oct_ttf_font_free(out_font);
        return -1;
    }

    out_font->hb_face = hb_face_create(out_font->hb_blob, 0);
    if (!out_font->hb_face) {
        fprintf(stderr, "[oct_load_font] hb_face_create failed\n");
        oct_ttf_font_free(out_font);
        return -1;
    }

    /* Use FreeType-backed HarfBuzz funcs so shaping metrics and rasterized
       glyphs come from the exact same face and size. */
    out_font->hb_font = hb_ft_font_create_referenced(out_font->ft_face);
    if (!out_font->hb_font) {
        fprintf(stderr, "[oct_load_font] hb_font_create failed\n");
        oct_ttf_font_free(out_font);
        return -1;
    }

    size_t plen = strlen(path);
    out_font->path = (char *)malloc(plen + 1);
    if (!out_font->path) {
        oct_ttf_font_free(out_font);
        return -1;
    }
    memcpy(out_font->path, path, plen + 1);
    out_font->initialized = true;

    if (size_opt > 0) {
        int s = (size_opt < OCTANT_MIN_FONT_SIZE) ? OCTANT_MIN_FONT_SIZE : size_opt;
        if (FT_Set_Pixel_Sizes(out_font->ft_face, 0, (FT_UInt)s) == 0) {
            hb_ft_font_changed(out_font->hb_font);
            hb_font_set_scale(out_font->hb_font, s * 64, s * 64);
            out_font->current_size = s;
        }
    }
    return 0;
}


int oct_load_font_memory(const uint8_t *data, size_t len, long face_index, int size_opt, OctTTFFont *out_font) {
    oct_ttf_font_init(out_font);
    if (!data || len == 0) return -1;

    out_font->font_bytes = (uint8_t *)malloc(len);
    if (!out_font->font_bytes) return -1;
    memcpy(out_font->font_bytes, data, len);
    out_font->font_bytes_len = len;

    if (FT_Init_FreeType(&out_font->ft_lib) != 0) {
        oct_ttf_font_free(out_font);
        return -1;
    }
    if (FT_New_Memory_Face(out_font->ft_lib,
                           (const FT_Byte *)out_font->font_bytes,
                           (FT_Long)out_font->font_bytes_len,
                           (FT_Long)(face_index >= 0 ? face_index : 0),
                           &out_font->ft_face) != 0) {
        oct_ttf_font_free(out_font);
        return -1;
    }

    out_font->hb_blob = hb_blob_create((const char *)out_font->font_bytes,
                                       (unsigned int)out_font->font_bytes_len,
                                       HB_MEMORY_MODE_READONLY,
                                       out_font->font_bytes,
                                       oct_noop_free);
    if (!out_font->hb_blob || hb_blob_get_length(out_font->hb_blob) == 0) {
        oct_ttf_font_free(out_font);
        return -1;
    }
    out_font->hb_face = hb_face_create(out_font->hb_blob, (unsigned int)(face_index >= 0 ? face_index : 0));
    if (!out_font->hb_face) {
        oct_ttf_font_free(out_font);
        return -1;
    }
    out_font->hb_font = hb_ft_font_create_referenced(out_font->ft_face);
    if (!out_font->hb_font) {
        oct_ttf_font_free(out_font);
        return -1;
    }
    out_font->path = (char *)malloc(9);
    if (out_font->path) memcpy(out_font->path, "<memory>", 9);
    out_font->initialized = true;

    if (size_opt > 0) {
        int s = (size_opt < OCTANT_MIN_FONT_SIZE) ? OCTANT_MIN_FONT_SIZE : size_opt;
        if (FT_Set_Pixel_Sizes(out_font->ft_face, 0, (FT_UInt)s) == 0) {
            hb_ft_font_changed(out_font->hb_font);
            hb_font_set_scale(out_font->hb_font, s * 64, s * 64);
            out_font->current_size = s;
        }
    }
    return 0;
}

int oct_load_font_index(const char *path, long face_index, int size_opt, OctTTFFont *out_font) {
    oct_ttf_font_init(out_font);
    if (!path || path[0] == '\0') return -1;
    OctByteBuf file_buf = {0};
    if (oct_read_entire_file(path, &file_buf) != 0 || file_buf.len == 0) {
        oct_buf_free(&file_buf);
        return -1;
    }
    int rc = oct_load_font_memory(file_buf.data, file_buf.len, face_index, size_opt, out_font);
    oct_buf_free(&file_buf);
    if (rc == 0) {
        free(out_font->path);
        size_t plen = strlen(path);
        out_font->path = (char *)malloc(plen + 1);
        if (out_font->path) memcpy(out_font->path, path, plen + 1);
    }
    return rc;
}

int oct_load_ui_font(const char *font_path, int size_opt, OctTTFFont *out_font) {
    if (!font_path || font_path[0] == '\0') return -1;
    /* Expand leading ~/ and try exact path (relative or absolute) first */
    const char *path = font_path;
    char *expanded = NULL;
    if (font_path[0] == '~' && (font_path[1] == '/' || font_path[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            size_t hlen = strlen(home), rlen = strlen(font_path + 1);
            expanded = (char *)malloc(hlen + rlen + 2);
            if (!expanded) return -1;
            snprintf(expanded, hlen + rlen + 2, "%s%s", home, font_path + 1);
            path = expanded;
        }
    }
    int rc = oct_load_font(path, size_opt, out_font);
    if (rc == 0) {
        free(expanded);
        return 0;
    }
    bool is_abs = (path[0] == '/');
    bool has_fonts_prefix = (strncmp(path, "fonts/", 6) == 0 || strncmp(path, "fonts\\", 6) == 0);
    if (!is_abs && !has_fonts_prefix) {
        size_t n = strlen(path);
        char *joined = (char *)malloc(6 + n + 2);
        if (joined) {
            snprintf(joined, 6 + n + 2, "fonts/%s", path);
            rc = oct_load_font(joined, size_opt, out_font);
            free(joined);
        }
    }
    free(expanded);
    return rc;
}

void oct_font_set_size(OctTTFFont *font, int size) {
    if (!font || !font->initialized) return;
    int target_size = (size > 0) ? size : OCTANT_DEFAULT_FONT_SIZE;
    if (target_size < OCTANT_MIN_FONT_SIZE) target_size = OCTANT_MIN_FONT_SIZE;
    if (target_size == font->current_size) return;

    if (FT_Set_Pixel_Sizes(font->ft_face, 0, (FT_UInt)target_size) == 0) {
        hb_ft_font_changed(font->hb_font);
        hb_font_set_scale(font->hb_font, target_size * 64, target_size * 64);
        font->current_size = target_size;
    }
}

static void oct_ensure_font_size(OctTTFFont *font, int font_size) {
    int target = (font_size > 0) ? font_size : OCTANT_DEFAULT_FONT_SIZE;
    oct_font_set_size(font, target);
}

typedef struct {
    size_t bs, be;   /* byte range in the logical UTF-8 line */
    int level;       /* UAX #9 embedding level */
    bool arabic;
} OctBidiRun;



/* Shapes one directional run (context = the whole line, so joining across run edges still works)
   and appends the glyphs, in visual order, to the output arrays. */
static int oct_shape_append_run(
    OctTTFFont *font, const char *text, size_t len, const OctBidiRun *run,
    hb_glyph_info_t **infos, hb_glyph_position_t **pos, size_t *cnt, size_t *cap
) {
    hb_buffer_t *buf = hb_buffer_create();
    if (!buf) return -1;

    hb_buffer_add_utf8(buf, text, (int)len, (unsigned int)run->bs, (int)(run->be - run->bs));
    hb_buffer_set_direction(buf, (run->level & 1) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
    if (run->arabic) {
        hb_buffer_set_script(buf, HB_SCRIPT_ARABIC);
        hb_buffer_set_language(buf, hb_language_from_string("fa", -1));
    } else {
        hb_buffer_set_script(buf, HB_SCRIPT_LATIN);
    }
    hb_shape(font->hb_font, buf, NULL, 0);

    unsigned int n = 0, m = 0;
    const hb_glyph_info_t *ri = hb_buffer_get_glyph_infos(buf, &n);
    const hb_glyph_position_t *rp = hb_buffer_get_glyph_positions(buf, &m);
    int rc = 0;
    if (n > 0 && n == m) {
        if (*cnt + n > *cap) {
            size_t ncap = (*cap ? *cap * 2 : 64);
            while (ncap < *cnt + n) ncap *= 2;
            hb_glyph_info_t *ni = (hb_glyph_info_t *)realloc(*infos, ncap * sizeof(**infos));
            if (ni) *infos = ni;
            hb_glyph_position_t *np = (hb_glyph_position_t *)realloc(*pos, ncap * sizeof(**pos));
            if (np) *pos = np;
            if (!ni || !np) rc = -1; else *cap = ncap;
        }
        if (rc == 0) {
            memcpy(*infos + *cnt, ri, n * sizeof(**infos));
            memcpy(*pos + *cnt, rp, n * sizeof(**pos));
            *cnt += n;
        }
    }
    hb_buffer_destroy(buf);
    return rc;
}

/* Full bidi-aware shaping: UAX #9 levels -> directional runs -> L2 visual run order -> HarfBuzz
   per run. Text stays in logical order inside each run (Arabic joining / marks stay intact),
   while Latin words and digits embedded in Persian text keep their own left-to-right order. */
int oct_font_shape(
    OctTTFFont *font,
    const char *text,
    hb_glyph_info_t **out_infos,
    unsigned int *out_info_count,
    hb_glyph_position_t **out_positions,
    unsigned int *out_pos_count
) {
    *out_infos = NULL;
    *out_info_count = 0;
    *out_positions = NULL;
    *out_pos_count = 0;

    if (!font || !font->initialized || !text || text[0] == '\0') return 0;

    if (font->cache_text && font->cache_size == font->current_size &&
        font->cache_dir == font->text_dir && strcmp(font->cache_text, text) == 0) {
        if (font->cache_cnt > 0) {
            *out_infos = (hb_glyph_info_t *)malloc(font->cache_cnt * sizeof(hb_glyph_info_t));
            *out_positions = (hb_glyph_position_t *)malloc(font->cache_cnt * sizeof(hb_glyph_position_t));
            if (!*out_infos || !*out_positions) {
                free(*out_infos); free(*out_positions);
                *out_infos = NULL; *out_positions = NULL;
                return -1;
            }
            memcpy(*out_infos, font->cache_infos, font->cache_cnt * sizeof(hb_glyph_info_t));
            memcpy(*out_positions, font->cache_pos, font->cache_cnt * sizeof(hb_glyph_position_t));
            *out_info_count = *out_pos_count = font->cache_cnt;
        }
        return 0;
    }

    size_t len = strlen(text);
    FriBidiChar *u32 = (FriBidiChar *)malloc((len + 1) * sizeof(FriBidiChar));
    size_t *boff = (size_t *)malloc((len + 2) * sizeof(size_t));
    FriBidiCharType *types = (FriBidiCharType *)malloc((len + 1) * sizeof(FriBidiCharType));
    FriBidiLevel *levels = (FriBidiLevel *)malloc((len + 1) * sizeof(FriBidiLevel));
    OctBidiRun *runs = (OctBidiRun *)malloc((len + 1) * sizeof(OctBidiRun));
    hb_glyph_info_t *infos = NULL;
    hb_glyph_position_t *pos = NULL;
    size_t cnt = 0, cap = 0;
    int rc = -1;

    if (!u32 || !boff || !types || !levels || !runs) goto done;

    size_t n = 0, p = 0;
    while (p < len) {
        uint32_t cp = 0;
        size_t start = p;
        if (oct_utf8_decode_next(text, len, &p, &cp) <= 0) break;
        boff[n] = start;
        u32[n++] = cp;
    }
    boff[n] = len;
    if (n == 0) { rc = 0; goto done; }

    fribidi_get_bidi_types(u32, (FriBidiStrIndex)n, types);
    FriBidiParType ptype = (font->text_dir == OCT_DIR_RTL) ? FRIBIDI_PAR_RTL
                         : (font->text_dir == OCT_DIR_LTR) ? FRIBIDI_PAR_LTR
                         : fribidi_get_par_direction(types, (FriBidiStrIndex)n);
    if (!fribidi_get_par_embedding_levels(types, (FriBidiStrIndex)n, &ptype, levels))
        memset(levels, 0, n * sizeof(*levels));

    /* split into runs of equal embedding level */
    size_t nr = 0;
    for (size_t i = 0; i < n; ) {
        size_t j = i;
        bool ar = false;
        while (j < n && levels[j] == levels[i]) {
            if (oct_cp_is_arabic_script(u32[j])) ar = true;
            j++;
        }
        runs[nr].bs = boff[i];
        runs[nr].be = boff[j];
        runs[nr].level = (int)levels[i];
        runs[nr].arabic = ar;
        nr++;
        i = j;
    }

    /* UAX #9 rule L2: reverse runs from the highest level down to the lowest odd level */
    int max_l = 0, min_odd = 1000;
    for (size_t i = 0; i < nr; i++) {
        if (runs[i].level > max_l) max_l = runs[i].level;
        if ((runs[i].level & 1) && runs[i].level < min_odd) min_odd = runs[i].level;
    }
    for (int lvl = max_l; min_odd <= max_l && lvl >= min_odd; lvl--) {
        for (size_t i = 0; i < nr; ) {
            if (runs[i].level >= lvl) {
                size_t j = i;
                while (j + 1 < nr && runs[j + 1].level >= lvl) j++;
                for (size_t a = i, b = j; a < b; a++, b--) {
                    OctBidiRun tmp = runs[a]; runs[a] = runs[b]; runs[b] = tmp;
                }
                i = j + 1;
            } else {
                i++;
            }
        }
    }

    for (size_t i = 0; i < nr; i++) {
        if (oct_shape_append_run(font, text, len, &runs[i], &infos, &pos, &cnt, &cap) != 0) goto done;
    }
    rc = 0;

done:
    free(u32); free(boff); free(types); free(levels); free(runs);
    if (rc != 0) {
        free(infos); free(pos);
        return -1;
    }

    /* refresh the cache (best effort) */
    oct_font_cache_clear(font);
    if (cnt > 0) {
        size_t tl = strlen(text);
        char *ct = (char *)malloc(tl + 1);
        hb_glyph_info_t *ci = (hb_glyph_info_t *)malloc(cnt * sizeof(*ci));
        hb_glyph_position_t *cp2 = (hb_glyph_position_t *)malloc(cnt * sizeof(*cp2));
        if (ct && ci && cp2) {
            memcpy(ct, text, tl + 1);
            memcpy(ci, infos, cnt * sizeof(*ci));
            memcpy(cp2, pos, cnt * sizeof(*cp2));
            font->cache_text = ct; font->cache_infos = ci; font->cache_pos = cp2;
            font->cache_cnt = (unsigned int)cnt;
            font->cache_size = font->current_size;
            font->cache_dir = font->text_dir;
        } else {
            free(ct); free(ci); free(cp2);
        }
    }

    *out_infos = infos;
    *out_positions = pos;
    *out_info_count = *out_pos_count = (unsigned int)cnt;
    return 0;
}

int oct_get_text_width(
    OctTTFFont *font,
    const char *text,
    int font_size,
    bool bold,
    bool italic,
    bool underline,
    bool strikethrough
) {
    (void)bold;
    (void)underline;
    (void)strikethrough;
    if (!text || text[0] == '\0' || !font || !font->initialized) return 0;

    int eff_size = (font_size > 0) ? font_size : OCTANT_DEFAULT_FONT_SIZE;
    oct_ensure_font_size(font, eff_size);

    hb_glyph_info_t *infos = NULL;
    hb_glyph_position_t *positions = NULL;
    unsigned int info_cnt = 0, pos_cnt = 0;

    if (oct_font_shape(font, text, &infos, &info_cnt, &positions, &pos_cnt) != 0) return 0;

    double total_width = 0.0;
    if (positions && pos_cnt > 0) {
        for (unsigned int i = 0; i < pos_cnt; i++) {
            total_width += ((double)positions[i].x_advance / 64.0);
        }
        total_width = fabs(total_width);
        if (italic) {
            total_width += ((double)eff_size * 0.1);
        }
    }

    free(infos);
    free(positions);
    return (int)ceil(total_width);
}

int oct_get_text_height(
    OctTTFFont *font,
    const char *text,
    int font_size,
    bool bold,
    bool italic,
    bool underline,
    bool strikethrough
) {
    (void)text;
    (void)bold;
    (void)italic;
    (void)strikethrough;
    if (!font || !font->initialized) return 0;

    int eff_size = (font_size > 0) ? font_size : OCTANT_DEFAULT_FONT_SIZE;
    oct_ensure_font_size(font, eff_size);

    int h = (int)(font->ft_face->size->metrics.height >> 6);
    if (h <= 0) h = eff_size + 2;
    if (underline) h += 2;
    return h;
}

/* Width in px of a logical-order string as it will be displayed. */
static int oct_measure_logical(OctTTFFont *font, const char *s, int font_size, OctTextDir dir_mode) {
    OctByteBuf disp = {0};
    int w;
    if (oct_prepare_line_for_display(s, dir_mode, &disp) == 0 && disp.data)
        w = oct_get_text_width(font, (const char *)disp.data, font_size, false, false, false, false);
    else
        w = oct_get_text_width(font, s, font_size, false, false, false, false);
    oct_buf_free(&disp);
    return w;
}

/* Standard proportional word-wrap: measures each word dynamically and breaks right
   before a word when adding it would exceed max_width_px. Never assumes monospaced width. */
int oct_wrap_text_proportional(
    OctTTFFont *font,
    const char *text,
    int font_size,
    OctTextDir dir_mode,
    bool enable_wrap,
    int max_width_px,
    OctLineList *out_lines
) {
    memset(out_lines, 0, sizeof(*out_lines));
    if (font) font->text_dir = dir_mode;
    if (!text) return 0;

    size_t len = strlen(text);
    if (len == 0) {
        return oct_line_list_push(out_lines, "");
    }

    if (!enable_wrap || max_width_px <= 0 || !font || !font->initialized) {
        OctByteBuf cur = {0};
        for (size_t i = 0; i < len; i++) {
            if (text[i] == '\n') {
                char *line_s = NULL;
                if (oct_buf_to_cstr(&cur, &line_s) != 0) {
                    oct_buf_free(&cur);
                    oct_line_list_free(out_lines);
                    return -1;
                }
                int rc = oct_line_list_push(out_lines, line_s);
                free(line_s);
                oct_buf_free(&cur);
                if (rc != 0) {
                    oct_line_list_free(out_lines);
                    return -1;
                }
            } else if (text[i] != '\r') {
                if (oct_buf_push_u8(&cur, (uint8_t)text[i]) != 0) {
                    oct_buf_free(&cur);
                    oct_line_list_free(out_lines);
                    return -1;
                }
            }
        }
        if (cur.len > 0 || out_lines->count == 0) {
            char *line_s = NULL;
            if (oct_buf_to_cstr(&cur, &line_s) != 0) {
                oct_buf_free(&cur);
                oct_line_list_free(out_lines);
                return -1;
            }
            int rc = oct_line_list_push(out_lines, line_s);
            free(line_s);
            oct_buf_free(&cur);
            if (rc != 0) {
                oct_line_list_free(out_lines);
                return -1;
            }
        }
        oct_buf_free(&cur);
        return 0;
    }

    OctByteBuf cur_line = {0};
    OctByteBuf cur_word = {0};

    for (size_t i = 0; i <= len; i++) {
        char ch = (i < len) ? text[i] : ' ';
        bool is_space = (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || i == len);

        if (!is_space) {
            if (oct_buf_push_u8(&cur_word, (uint8_t)ch) != 0) goto fail;
        } else {
            if (cur_word.len > 0) {
                char *word_s = NULL;
                if (oct_buf_to_cstr(&cur_word, &word_s) != 0) goto fail;

                /* Word wider than the whole line (URL, long token): hard-break it by cluster. */
                if (oct_measure_logical(font, word_s, font_size, dir_mode) > max_width_px) {
                    if (cur_line.len > 0) {
                        char *ls = NULL;
                        if (oct_buf_to_cstr(&cur_line, &ls) != 0) { free(word_s); goto fail; }
                        int rc = oct_line_list_push(out_lines, ls);
                        free(ls);
                        oct_buf_free(&cur_line);
                        if (rc != 0) { free(word_s); goto fail; }
                    }
                    size_t wl = strlen(word_s), pos = 0;
                    while (pos < wl) {
                        size_t end = pos;
                        char *chunk = NULL;
                        while (end < wl) {
                            size_t cl = oct_cluster_len(word_s + end, wl - end);
                            if (end > pos) {
                                char *t = (char *)malloc(end + cl - pos + 1);
                                if (!t) { free(word_s); goto fail; }
                                memcpy(t, word_s + pos, end + cl - pos);
                                t[end + cl - pos] = '\0';
                                int w = oct_measure_logical(font, t, font_size, dir_mode);
                                free(t);
                                if (w > max_width_px) break;
                            }
                            end += cl;
                        }
                        chunk = (char *)malloc(end - pos + 1);
                        if (!chunk) { free(word_s); goto fail; }
                        memcpy(chunk, word_s + pos, end - pos);
                        chunk[end - pos] = '\0';
                        pos = end;
                        if (pos < wl) {
                            int rc = oct_line_list_push(out_lines, chunk);
                            free(chunk);
                            if (rc != 0) { free(word_s); goto fail; }
                        } else {
                            oct_buf_free(&cur_line);
                            int rc = oct_buf_append(&cur_line, chunk, strlen(chunk));
                            free(chunk);
                            if (rc != 0) { free(word_s); goto fail; }
                        }
                    }
                    free(word_s);
                    oct_buf_free(&cur_word);
                    goto after_word;
                }

                OctByteBuf candidate = {0};
                if (cur_line.len > 0) {
                    if (oct_buf_append(&candidate, cur_line.data, cur_line.len) != 0 ||
                        oct_buf_push_u8(&candidate, ' ') != 0) {
                        free(word_s);
                        oct_buf_free(&candidate);
                        goto fail;
                    }
                }
                if (oct_buf_append(&candidate, word_s, strlen(word_s)) != 0) {
                    free(word_s);
                    oct_buf_free(&candidate);
                    goto fail;
                }

                char *cand_s = NULL;
                if (oct_buf_to_cstr(&candidate, &cand_s) != 0) {
                    free(word_s);
                    oct_buf_free(&candidate);
                    goto fail;
                }

                OctByteBuf cand_disp = {0};
                int cand_w = 0;
                if (oct_prepare_line_for_display(cand_s, dir_mode, &cand_disp) == 0 && cand_disp.data) {
                    cand_w = oct_get_text_width(font, (const char *)cand_disp.data, font_size, false, false, false, false);
                } else {
                    cand_w = oct_get_text_width(font, cand_s, font_size, false, false, false, false);
                }
                oct_buf_free(&cand_disp);
                free(cand_s);

                if (cur_line.len > 0 && cand_w > max_width_px) {
                    char *line_s = NULL;
                    if (oct_buf_to_cstr(&cur_line, &line_s) != 0) {
                        free(word_s);
                        oct_buf_free(&candidate);
                        goto fail;
                    }
                    int rc = oct_line_list_push(out_lines, line_s);
                    free(line_s);
                    if (rc != 0) {
                        free(word_s);
                        oct_buf_free(&candidate);
                        goto fail;
                    }

                    oct_buf_free(&cur_line);
                    if (oct_buf_append(&cur_line, word_s, strlen(word_s)) != 0) {
                        free(word_s);
                        oct_buf_free(&candidate);
                        goto fail;
                    }
                } else {
                    oct_buf_free(&cur_line);
                    if (oct_buf_append(&cur_line, candidate.data, candidate.len) != 0) {
                        free(word_s);
                        oct_buf_free(&candidate);
                        goto fail;
                    }
                }

                free(word_s);
                oct_buf_free(&candidate);
                oct_buf_free(&cur_word);
            }

            after_word:
            if (ch == '\n') {
                char *line_s = NULL;
                if (oct_buf_to_cstr(&cur_line, &line_s) != 0) goto fail;
                int rc = oct_line_list_push(out_lines, line_s);
                free(line_s);
                oct_buf_free(&cur_line);
                if (rc != 0) goto fail;
            }
        }
    }

    if (cur_line.len > 0) {
        char *line_s = NULL;
        if (oct_buf_to_cstr(&cur_line, &line_s) != 0) goto fail;
        int rc = oct_line_list_push(out_lines, line_s);
        free(line_s);
        if (rc != 0) goto fail;
    }

    oct_buf_free(&cur_line);
    oct_buf_free(&cur_word);
    return 0;

fail:
    oct_buf_free(&cur_line);
    oct_buf_free(&cur_word);
    oct_line_list_free(out_lines);
    return -1;
}

typedef struct {
    int x;
    int y;
} OctPt2I;

static int oct_pt_list_push(OctPt2I **arr, size_t *len, size_t *cap, int x, int y) {
    if (*len == *cap) {
        size_t ncap = (*cap > 0) ? (*cap * 2) : 256;
        if (ncap > SIZE_MAX / sizeof(OctPt2I)) return -1;
        OctPt2I *p = (OctPt2I *)realloc(*arr, ncap * sizeof(OctPt2I));
        if (!p) return -1;
        *arr = p;
        *cap = ncap;
    }
    (*arr)[*len].x = x;
    (*arr)[*len].y = y;
    (*len)++;
    return 0;
}

double oct_draw_single_line_on_octant(
    OctantCanvas *canvas,
    OctTTFFont *font,
    const char *text,
    double start_x,
    double start_y,
    int font_size,
    bool bold,
    bool italic,
    bool underline,
    bool strikethrough,
    const uint8_t fg_color[3],
    const uint8_t bg_color[3]
) {
    if (!canvas || !font || !font->initialized || !text || text[0] == '\0') return start_x;

    int eff_size = (font_size > 0) ? font_size : OCTANT_DEFAULT_FONT_SIZE;
    oct_ensure_font_size(font, eff_size);

    int total_h = oct_get_text_height(font, text, eff_size, bold, italic, underline, strikethrough);
    int full_w = oct_get_text_width(font, text, eff_size, bold, italic, underline, strikethrough);

    if (bg_color != NULL) {
        int c_y1_i = oct_clamp_int((int)start_y / 4, 0, (int)canvas->rows);
        int c_y2_i = oct_clamp_int(((int)start_y + total_h + 3) / 4, 0, (int)canvas->rows);
        int c_x1_i = oct_clamp_int((int)start_x / 2, 0, (int)canvas->cols);
        int c_x2_i = oct_clamp_int(((int)start_x + full_w + 1) / 2, 0, (int)canvas->cols);

        if (c_x2_i > c_x1_i && c_y2_i > c_y1_i) {
            for (int r = c_y1_i; r < c_y2_i; r++) {
                for (int c = c_x1_i; c < c_x2_i; c++) {
                    oct_canvas_set_cell_bg(canvas, (size_t)c, (size_t)r, bg_color);
                }
            }
        }
    }

    double cursor_x = start_x;
    int ascender = (int)(font->ft_face->size->metrics.ascender >> 6);
    double cursor_y = start_y + (double)ascender;

    OctPt2I *pts = NULL;
    size_t pts_len = 0;
    size_t pts_cap = 0;

    double shear_factor = italic ? 0.2 : 0.0;
    int bold_shift = (eff_size >= 18) ? 1 : 0;

    hb_glyph_info_t *infos = NULL;
    hb_glyph_position_t *positions = NULL;
    unsigned int info_cnt = 0, pos_cnt = 0;

    if (oct_font_shape(font, text, &infos, &info_cnt, &positions, &pos_cnt) == 0 &&
        infos != NULL && positions != NULL && info_cnt > 0 && pos_cnt == info_cnt) {
        double total_advance = 0.0;
        for (unsigned int i = 0; i < pos_cnt; i++)
            total_advance += (double)positions[i].x_advance / 64.0;
        /* RTL HarfBuzz runs advance toward the left; anchor their pen at the
           right edge while keeping the public start_x as the visual left edge. */
        if (total_advance < 0.0) cursor_x = start_x - total_advance;

        for (unsigned int idx = 0; idx < info_cnt; idx++) {
            hb_codepoint_t gid = infos[idx].codepoint;

            FT_Int32 ft_flags = (eff_size <= 11)
                ? (FT_LOAD_RENDER | FT_LOAD_TARGET_MONO | FT_LOAD_MONOCHROME)
                : (FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL);
            if (FT_Load_Glyph(font->ft_face, gid, ft_flags) == 0) {
                FT_GlyphSlot glyph = font->ft_face->glyph;
                FT_Bitmap *bitmap = &glyph->bitmap;
                int left = glyph->bitmap_left;
                int top = glyph->bitmap_top;

                if (bitmap->rows > 0 && bitmap->width > 0 && bitmap->buffer != NULL) {
                    const unsigned char *buffer = bitmap->buffer;
                    int pitch = bitmap->pitch;
                    int abs_pitch = pitch < 0 ? -pitch : pitch;

                    for (unsigned int r = 0; r < bitmap->rows; r++) {
                        const unsigned char *row = (pitch >= 0)
                            ? buffer + (size_t)r * (size_t)abs_pitch
                            : buffer + (size_t)(bitmap->rows - 1u - r) * (size_t)abs_pitch;
                        for (unsigned int c = 0; c < bitmap->width; c++) {
                            uint8_t cov = 0;
                            if (bitmap->pixel_mode == FT_PIXEL_MODE_GRAY) {
                                cov = row[c];
                                if (bitmap->num_grays > 1 && bitmap->num_grays != 256)
                                    cov = (uint8_t)((unsigned int)cov * 255u / (bitmap->num_grays - 1u));
                            } else if (bitmap->pixel_mode == FT_PIXEL_MODE_MONO) {
                                cov = (row[c >> 3] & (0x80u >> (c & 7u))) ? 255u : 0u;
                            } else {
                                continue;
                            }

                            /* Keep fine antialiased dots and diacritics. The final
                               1-bit decision is made at the octant pixel stage. */
                            if (cov < 56u) continue;

                            int px_x = (int)floor(cursor_x +
                                (double)positions[idx].x_offset / 64.0 +
                                (double)left + (double)c + ((double)(top - (int)r) * shear_factor));
                            int px_y = (int)floor(cursor_y -
                                (double)positions[idx].y_offset / 64.0 -
                                (double)top + (double)r);

                            oct_pt_list_push(&pts, &pts_len, &pts_cap, px_x, px_y);
                            if (bold) {
                                for (int i = 1; i <= bold_shift; i++)
                                    oct_pt_list_push(&pts, &pts_len, &pts_cap, px_x + i, px_y);
                            }
                        }
                    }
                }
            }

            cursor_x += ((double)positions[idx].x_advance / 64.0);
        }
        if (total_advance < 0.0) cursor_x = start_x - total_advance;
    }

    free(infos);
    free(positions);

    int height = (int)(font->ft_face->size->metrics.height >> 6);
    if (height <= 0) height = eff_size + 2;

    if (underline) {
        int ul_y = (int)(start_y + (double)ascender + 2.0);
        for (int x = (int)start_x; x < (int)cursor_x; x++) {
            oct_pt_list_push(&pts, &pts_len, &pts_cap, x, ul_y);
            if (bold) oct_pt_list_push(&pts, &pts_len, &pts_cap, x, ul_y + 1);
        }
    }

    if (strikethrough) {
        int middle_y = (int)(start_y + (double)ascender - (double)(height / 3));
        for (int x = (int)start_x; x < (int)cursor_x; x++) {
            oct_pt_list_push(&pts, &pts_len, &pts_cap, x, middle_y);
            if (bold) oct_pt_list_push(&pts, &pts_len, &pts_cap, x, middle_y + 1);
        }
    }

    for (size_t i = 0; i < pts_len; i++) {
        int fx = pts[i].x;
        int fy = pts[i].y;
        if (fx >= 0 && fy >= 0 && (size_t)fx < canvas->px_w && (size_t)fy < canvas->px_h) {
            oct_canvas_set_pixel(canvas, fx, fy, fg_color);
        }
    }

    free(pts);
    return cursor_x;
}

static double oct_compute_line_x(
    OctTTFFont *font,
    const char *display_line,
    int font_size,
    double start_x,
    int box_width_px,
    int canvas_px_w,
    OctAlign align,
    bool bold,
    bool italic,
    bool underline,
    bool strikethrough
) {
    int line_w = oct_get_text_width(font, display_line, font_size, bold, italic, underline, strikethrough);
    int container_w = (box_width_px > 0) ? box_width_px : line_w;
    double x = start_x;

    if (align == OCT_ALIGN_RIGHT) {
        x = start_x + (double)(container_w - line_w);
    } else if (align == OCT_ALIGN_CENTER) {
        x = start_x + (double)(container_w - line_w) * 0.5;
    }

    /* Prevent right-edge clipping when a shaped line is slightly wider than container_w */
    if (canvas_px_w > 0 && line_w > 0) {
        double max_allowed_x = (double)canvas_px_w - (double)line_w;
        if (max_allowed_x < 0.0) max_allowed_x = 0.0;
        if (x > max_allowed_x) x = max_allowed_x;
    }
    if (x < 0.0) x = 0.0;
    return x;
}

double oct_draw_text_styled_on_octant(
    OctantCanvas *canvas,
    OctTTFFont *font,
    const char *text,
    double start_x,
    double start_y,
    int font_size,
    OctWrapMode wrap_mode,
    int max_width_px,
    OctAlign align,
    OctTextDir dir_mode,
    bool bold,
    bool italic,
    bool underline,
    bool strikethrough,
    const uint8_t fg_color[3],
    const uint8_t bg_color[3]
) {
    if (!canvas || !font || !font->initialized || !text || text[0] == '\0') return start_x;

    font->text_dir = dir_mode;
    int eff_size = (font_size > 0) ? font_size : OCTANT_DEFAULT_FONT_SIZE;
    bool enable_wrap = (wrap_mode != OCT_WRAP_NONE);
    int effective_wrap_w = 0;

    if (wrap_mode == OCT_WRAP_COLS) {
        effective_wrap_w = (int)canvas->px_w - (int)start_x;
        if (effective_wrap_w <= 0) effective_wrap_w = (int)canvas->px_w;
    } else if (wrap_mode == OCT_WRAP_PX) {
        effective_wrap_w = max_width_px;
        if (effective_wrap_w <= 0) effective_wrap_w = (int)canvas->px_w;
    }

    int align_box_w = (wrap_mode == OCT_WRAP_PX && max_width_px > 0)
                        ? max_width_px
                        : ((int)canvas->px_w - (int)start_x);
    if (align_box_w < 0) align_box_w = 0;

    OctLineList lines = {0};
    if (oct_wrap_text_proportional(font, text, eff_size, dir_mode, enable_wrap, effective_wrap_w, &lines) != 0) {
        return start_x;
    }

    int line_h = oct_get_text_height(font, text, eff_size, bold, italic, underline, strikethrough);
    if (line_h <= 0) line_h = eff_size + 2;

    double y = start_y;
    double last_x = start_x;

    for (size_t i = 0; i < lines.count; i++) {
        OctByteBuf disp = {0};
        if (oct_prepare_line_for_display(lines.lines[i], dir_mode, &disp) == 0) {
            double line_x = oct_compute_line_x(
                font, (const char *)disp.data, eff_size,
                start_x, align_box_w, (int)canvas->px_w, align,
                bold, italic, underline, strikethrough
            );
            last_x = oct_draw_single_line_on_octant(
                canvas, font, (const char *)disp.data,
                line_x, y, eff_size,
                bold, italic, underline, strikethrough,
                fg_color, bg_color
            );
        }
        oct_buf_free(&disp);
        y += (double)line_h;
    }

    oct_line_list_free(&lines);
    return last_x;
}

int oct_bidi_reorder_utf8(const char *src_utf8, OctTextDir dir_mode, OctByteBuf *out_utf8) {
    if (!src_utf8 || !out_utf8) return -1;
    FriBidiParType ptype = oct_resolve_fribidi_par_type(src_utf8, dir_mode);
    return oct_bidi_reorder_utf8_internal(src_utf8, ptype, out_utf8);
}

#endif /* !OCTANT_NO_TTF */
