#ifndef OCTANT_EDIT_H
#define OCTANT_EDIT_H

#include "octant_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Built-in Multilingual Keyboard Layouts (IME)
 * --------------------------------------------------------------------------- */

typedef enum {
    OCT_ED_LAYOUT_EN = 0,
    OCT_ED_LAYOUT_FA = 1, /* Persian ISIRI 9147 Standard */
    OCT_ED_LAYOUT_AR = 2, /* Arabic 101 Standard */
    OCT_ED_LAYOUT_RU = 3, /* Russian JCUKEN */
    OCT_ED_LAYOUT_COUNT
} OctEdLayout;

const char *oct_ed_layout_name(OctEdLayout l);
bool        oct_ed_layout_is_rtl(OctEdLayout l);
OctEdLayout oct_ed_parse_layout(const char *s);
int         oct_ed_map_ascii_to_layout(OctEdLayout layout, unsigned char ch, char out[16]);
/* Inverse layout map: normalize a Persian (ISIRI-9147), Arabic (101), or
 * Russian (JCUKEN) Unicode codepoint back to its physical QWERTY ASCII key
 * (returns 0 if unmapped). Used so keyboard shortcuts work under any OS layout. */
unsigned char oct_ed_cp_to_latin_key(uint32_t cp);

/* ---------------------------------------------------------------------------
 * POSIX Raw Terminal & Input Event Decoder (CSI-u, Bracketed Paste, SGR Mouse)
 * --------------------------------------------------------------------------- */

typedef enum {
    OCT_KEY_NONE = 0,
    OCT_KEY_UTF8,
    OCT_KEY_ENTER,
    OCT_KEY_TAB,
    OCT_KEY_BACKSPACE,
    OCT_KEY_DELETE,
    OCT_KEY_ESC,
    OCT_KEY_LEFT, OCT_KEY_RIGHT, OCT_KEY_UP, OCT_KEY_DOWN,
    OCT_KEY_HOME, OCT_KEY_END, OCT_KEY_PGUP, OCT_KEY_PGDN,
    OCT_KEY_CTRL_SPACE,
    OCT_KEY_SHIFT_SPACE,
    OCT_KEY_ALT_SPACE,
    OCT_KEY_CTRL_CHAR,
    OCT_KEY_ALT_CHAR,
    OCT_KEY_F1, OCT_KEY_F2, OCT_KEY_F3, OCT_KEY_F4,
    OCT_KEY_F5, OCT_KEY_F6, OCT_KEY_F7, OCT_KEY_F8, OCT_KEY_F9, OCT_KEY_F10,
    OCT_KEY_F11, OCT_KEY_F12,
    OCT_KEY_PASTE_START,
    OCT_KEY_PASTE_END,
    OCT_KEY_MOUSE
} OctEdKeyKind;

typedef struct {
    OctEdKeyKind  kind;
    char          utf8[8];
    int           utf8_len;
    unsigned char ch;
    bool          shift;
    bool          ctrl;
    bool          alt;
    int           mouse_btn;
    int           mouse_col; /* 1-based terminal column */
    int           mouse_row; /* 1-based terminal row */
    bool          mouse_release;
    bool          mouse_motion;
} OctEdKey;

int      oct_ed_term_enter_raw(void);
void     oct_ed_term_restore(void);
void     oct_ed_term_get_size(size_t *out_cols, size_t *out_rows);
bool     oct_ed_term_consume_winch(void);
void     oct_ed_parse_escape_seq(const char *seq, size_t len, OctEdKey *out_key);
OctEdKey oct_ed_read_key(int wait_ms);
/* Extract normalized ASCII key from an OCT_KEY_UTF8 / ALT_CHAR / CTRL_CHAR event
 * (returns 0 if not a printable/mapped character). */
unsigned char oct_ed_key_latin_char(const OctEdKey *k);
void     oct_ed_osc52_copy(const char *utf8, size_t len);

/* ---------------------------------------------------------------------------
 * Headless Document Model (Paragraph Array + BiDi Selection + Undo/Redo)
 * --------------------------------------------------------------------------- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} OctEdPara;

typedef struct {
    size_t para;
    size_t off; /* byte offset in para */
} OctEdPos;

typedef enum {
    OCT_ED_OP_INSERT = 0,
    OCT_ED_OP_DELETE = 1
} OctEdOpKind;

typedef struct {
    OctEdOpKind kind;
    OctEdPos    pos;
    char       *text;
    size_t      len;
    OctEdPos    cur_before;
    OctEdPos    cur_after;
} OctEdOp;

typedef struct {
    OctEdOp *ops;
    size_t   len;
    size_t   cap;
} OctEdOpStack;

typedef struct {
    OctEdPara   *paras;
    size_t       nparas;
    size_t       cap;
    OctEdPos     cur;
    bool         has_sel;
    OctEdPos     sel_anchor;
    bool         dirty;
    char        *filename;
    char        *clipboard;
    size_t       clip_len;
    OctEdOpStack undo;
    OctEdOpStack redo;
} OctEdDoc;

int   oct_ed_doc_init(OctEdDoc *d);
void  oct_ed_doc_free(OctEdDoc *d);
int   oct_ed_doc_set_text(OctEdDoc *d, const char *utf8_text, size_t len);
char *oct_ed_doc_get_text(const OctEdDoc *d, size_t *out_len);
bool  oct_ed_doc_get_sel_range(const OctEdDoc *d, OctEdPos *out_a, OctEdPos *out_b);
char *oct_ed_doc_extract_range(const OctEdDoc *d, OctEdPos a, OctEdPos b, size_t *out_len);
int   oct_ed_doc_insert(OctEdDoc *d, const char *text, size_t len, bool record_undo);
int   oct_ed_doc_delete_range(OctEdDoc *d, OctEdPos a, OctEdPos b, bool record_undo);
bool  oct_ed_doc_undo(OctEdDoc *d);
bool  oct_ed_doc_redo(OctEdDoc *d);
int   oct_ed_doc_load_file(OctEdDoc *d, const char *path);
int   oct_ed_doc_save_file(OctEdDoc *d, const char *path);

/* Word boundary helpers */
size_t oct_ed_utf8_word_left(const char *s, size_t len, size_t off);
size_t oct_ed_utf8_word_right(const char *s, size_t len, size_t off);

/* ---------------------------------------------------------------------------
 * Embeddable Editor Widget (Single-Line / Multi-Line, Native Grid or Octant)
 * --------------------------------------------------------------------------- */

typedef struct {
    size_t     para_idx;
    size_t     byte_start;
    size_t     byte_end;
    double     line_x;
    int        line_w;
    OctTextDir resolved_dir;
} OctEdVisLine;

typedef struct {
    OctEdVisLine *items;
    size_t        count;
    size_t        cap;
} OctEdVisLayout;

typedef struct {
    OctEdDoc       doc;
    OctEdLayout    layout;
    bool           single_line;     /* true: Enter sets submitted=true instead of '\n' */
    bool           submitted;       /* reset by caller after reading */
    bool           read_only;
    bool           in_paste;
    bool           focused;
    bool           shape_for_dumb_term; /* optional Arabic shaping for dumb terminals */
    OctTextDir     dir_mode;
    OctAlign       align;
    bool           align_explicit;
    OctWrapMode    wrap_mode;
    int            wrap_px;
    int            font_size;
    bool           bold, italic, underline, strike;
    uint8_t        fg[3];
    uint8_t        bg[3];
    uint8_t        sel_bg[3];
    uint8_t        caret_fg[3];
    size_t         scroll_row;
    size_t         scroll_col;
    double         preferred_x;
    bool           has_preferred_x;
    char           last_find[128];
    char           status_msg[160];
    OctEdVisLayout vlayout;
} OctEditWidget;

int  oct_ed_widget_init(OctEditWidget *w, bool single_line);
void oct_ed_widget_free(OctEditWidget *w);
void oct_ed_widget_copy_selection(OctEditWidget *w, bool cut);
bool oct_ed_widget_find_next(OctEditWidget *w, const char *needle);

/* Feed an input event from the host application (e.g. tgs / Text Graphic Soie).
 * Returns true if the event was handled/consumed by the widget. */
bool oct_ed_widget_handle_key(OctEditWidget *w, const OctEdKey *k);

/* Render widget using the terminal's native font into a sub-rectangle of OctCellGrid */
void oct_ed_widget_render_native_grid(
    OctEditWidget *w,
    OctCellGrid *grid,
    int dst_col, int dst_row,
    int box_cols, int box_rows
);

#ifndef OCTANT_NO_TTF
/* Render widget using the proportional TTF Octant engine into an OctantCanvas or OctCellGrid */
void oct_ed_widget_render_canvas(OctEditWidget *w, OctTTFFont *font, OctantCanvas *canvas);
void oct_ed_widget_render_octant_grid(
    OctEditWidget *w,
    OctTTFFont *font,
    OctCellGrid *grid,
    int dst_col, int dst_row,
    int box_cols, int box_rows
);
#endif

#ifdef __cplusplus
}
#endif

#endif /* OCTANT_EDIT_H */
