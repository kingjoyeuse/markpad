#include "mp_win32.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_SHEET_PANE_CLASS L"MarkpadSheetPane"
#define MP_SHEET_GRID_CLASS L"MarkpadSheetGrid"

#define ID_SHEET_FORMULA    2101
#define ID_SHEET_CELL_EDIT  2102
#define ID_SHEET_TAB_RENAME 2103

/* Context menu / command IDs */
#define IDM_SHEET_INSERT_ROW       4101
#define IDM_SHEET_DELETE_ROW       4102
#define IDM_SHEET_INSERT_COL       4103
#define IDM_SHEET_DELETE_COL       4104
#define IDM_SHEET_AUTOFIT_COL      4105
#define IDM_SHEET_AUTOFIT_ROW      4106
#define IDM_SHEET_COPY             4107
#define IDM_SHEET_CUT              4108
#define IDM_SHEET_PASTE            4109
#define IDM_SHEET_INSERT_LINK      4110
#define IDM_SHEET_ADD_TAB          4111
#define IDM_SHEET_RENAME_TAB       4112
#define IDM_SHEET_DELETE_TAB       4113
#define IDM_SHEET_INSERT_ROW_BELOW 4114
#define IDM_SHEET_INSERT_COL_RIGHT 4115
#define IDM_SHEET_CMD_MAX          IDM_SHEET_INSERT_COL_RIGHT

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

#define SHEET_KEY_EMPTY       UINT64_MAX
#define SHEET_KEY_TOMB        (UINT64_MAX - 1u)

#define SHEET_DEFAULT_COL_W   108.0
#define SHEET_DEFAULT_ROW_H   27.0
#define SHEET_MIN_COL_W       36.0
#define SHEET_MAX_COL_W       10000.0
#define SHEET_MIN_ROW_H       18.0
#define SHEET_MAX_ROW_H       10000.0
#define SHEET_AUTOFIT_MAX_W   600.0
#define SHEET_AUTOFIT_MAX_H   400.0

#define SHEET_VSCROLL_RANGE   65535
#define SHEET_UNDO_MAX        64
#define SHEET_MAX_CLIP_BYTES  (16u * 1024u * 1024u)
#define SHEET_MAX_AXIS_SPANS  64

typedef struct {
    int32_t start;
    int32_t end; /* inclusive */
} SheetAxisSpan;

/* ============================================================================
 * Internal Structures
 * ============================================================================ */

typedef struct {
    MpWorkbook *wb;
    char        active_sheet_id[132];
    int32_t     anchor_row;
    int32_t     anchor_col;
    int32_t     point_row;
    int32_t     point_col;
} SheetUndoEntry;

typedef enum {
    GRID_HIT_NONE = 0,
    GRID_HIT_CORNER,
    GRID_HIT_DEFAULT_COL_RESIZE,
    GRID_HIT_DEFAULT_ROW_RESIZE,
    GRID_HIT_COL_HEADER,
    GRID_HIT_ROW_HEADER,
    GRID_HIT_COL_RESIZE,
    GRID_HIT_ROW_RESIZE,
    GRID_HIT_CELL
} GridHitKind;

typedef struct {
    GridHitKind kind;
    int32_t     row;
    int32_t     col;
} GridHit;

typedef enum {
    PANE_BTN_NONE = -1,
    PANE_BTN_INSERT = 0,
    PANE_BTN_TAB_ADD,
    PANE_BTN_TAB_LEFT,
    PANE_BTN_TAB_RIGHT
} PaneBtnKind;

typedef struct {
    DWORD   clip_seq;
    bool    valid;
    bool    is_cut;
    int32_t origin_row;
    int32_t origin_col;
    size_t  rows;
    size_t  cols;
    char  **cells; /* row-major rows * cols */
} SheetClipCache;

struct MpSheetPane {
    HWND                 hwnd;
    HWND                 parent;
    HINSTANCE            hinst;
    HWND                 grid_hwnd;
    HWND                 edit_formula;
    HWND                 edit_cell;
    HWND                 edit_tab_rename;
    WNDPROC              orig_formula_proc;
    WNDPROC              orig_cell_proc;
    WNDPROC              orig_rename_proc;
    HBRUSH               edit_brush;
    HFONT                badge_font;
    HFONT                formula_font;

    MpWorkbook          *wb;
    MpWbEval            *eval;
    MpPalette            pal;
    MpFonts              fonts;
    MpSheetPaneCallbacks cbs;

    /* Selection & virtual scroll state */
    int32_t              anchor_row;
    int32_t              anchor_col;
    int32_t              point_row;
    int32_t              point_col;
    bool                 axis_sel_active;
    MpAxis               axis_sel_axis;
    int32_t              axis_sel_anchor;
    SheetAxisSpan        axis_spans[SHEET_MAX_AXIS_SPANS];
    size_t               axis_span_count;
    int32_t              scroll_row;
    int32_t              scroll_col;
    bool                 hscroll_hidden;
    int                  wheel_v_accum;
    int                  wheel_h_accum;

    /* Formula / inline cell editing state */
    bool                 editing;
    bool                 edit_in_formula_bar;
    bool                 suppress_edit_sync;
    bool                 suppress_blur_commit;
    char                 edit_sheet_id[132];
    int32_t              edit_row;
    int32_t              edit_col;
    char                *edit_original;

    /* '=' Formula reference pointing state */
    bool                 point_active;
    bool                 dragging_ref;
    size_t               point_tok_start; /* UTF-16 char offset */
    size_t               point_tok_end;   /* UTF-16 char offset */
    char                 point_sheet_id[132];
    int32_t              point_base_row;
    int32_t              point_base_col;
    int32_t              point_cur_row;
    int32_t              point_cur_col;

    /* Mouse drag state on grid */
    bool                 dragging_sel;
    bool                 resizing_axis;
    bool                 resize_all;
    MpAxis               resize_axis;
    int32_t              resize_index;
    int                  resize_start_px;
    double               resize_start_size;
    bool                 resize_moved;
    MpWorkbook          *resize_before_wb;

    /* Layout rects on outer pane */
    RECT                 rc_formula_bar;
    RECT                 rc_badge;
    RECT                 rc_fx;
    RECT                 rc_formula_box;
    RECT                 rc_grid;
    RECT                 rc_tab_bar;
    RECT                 rc_tabs_clip;
    RECT                 rc_tab_add;
    RECT                 rc_tab_left;
    RECT                 rc_tab_right;
    RECT                 rc_selection_info;
    RECT                 rc_insert_btn;
    bool                 is_compact;
    bool                 tabs_overflow;
    int                  tab_scroll_x;
    int                  tab_total_w;
    RECT                 tab_rects[MP_WB_MAX_SHEETS];
    size_t               tab_rect_count;

    /* Cached selection info / hint strip text */
    char                 sel_info_text[160];
    bool                 sel_info_dirty;

    /* Tab inline rename state */
    bool                 renaming_tab;
    char                 rename_sheet_id[132];
    int                  context_tab_index;

    /* Hover / pressed state on outer pane */
    int                  hover_btn;
    int                  hover_tab;
    int                  pressed_btn;
    bool                 tracking_pane_mouse;

    /* Spreadsheet-local Undo/Redo stacks */
    SheetUndoEntry       undo_stack[SHEET_UNDO_MAX];
    size_t               undo_count;
    SheetUndoEntry       redo_stack[SHEET_UNDO_MAX];
    size_t               redo_count;

    /* Internal clipboard cache for formula-shifting copy/paste */
    SheetClipCache       clip_cache;
    uint32_t             link_id_seq;
    uint16_t             pending_surrogate;
};

/* ============================================================================
 * Forward Declarations
 * ============================================================================ */

static void sheet_layout(MpSheetPane *sp);
static void sheet_update_scrollbars(MpSheetPane *sp);
static void sheet_sync_formula_bar(MpSheetPane *sp);
static void sheet_repaint_all(MpSheetPane *sp);
static void sheet_ensure_visible(MpSheetPane *sp, int32_t row, int32_t col);
static void sheet_cancel_editing(MpSheetPane *sp, bool focus_grid);
static void sheet_start_cell_edit(MpSheetPane *sp, const char *initial_override);
static void sheet_start_formula_bar_edit(MpSheetPane *sp);
static void sheet_cycle_f4(MpSheetPane *sp);
static void sheet_exec_cmd(MpSheetPane *sp, int cmd);
static void sheet_finish_tab_rename(MpSheetPane *sp, bool apply, bool focus_grid);
static void sheet_begin_tab_rename(MpSheetPane *sp, size_t tab_index);
static bool sheet_add_new_sheet(MpSheetPane *sp, bool start_rename);
static bool sheet_delete_sheet_at(MpSheetPane *sp, size_t idx);
static void sheet_switch_to_index(MpSheetPane *sp, size_t idx, bool allow_formula_point);

/* ============================================================================
 * UTF-8 / UTF-16 & Small Helpers
 * ============================================================================ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double clamp_f64(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static wchar_t *sheet_utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

static char *sheet_get_edit_utf8(HWND edit, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!edit) return mp_strdup("");
    int wlen = GetWindowTextLengthW(edit);
    if (wlen <= 0) return mp_strdup("");
    wchar_t *wbuf = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!wbuf) return mp_strdup("");
    int got = GetWindowTextW(edit, wbuf, wlen + 1);
    if (got < 0) got = 0;
    wbuf[got] = L'\0';
    size_t ulen = 0;
    char *u8 = mp_utf16_to_utf8((const uint16_t *)wbuf, (size_t)got, &ulen);
    free(wbuf);
    if (!u8) return mp_strdup("");
    if (out_len) *out_len = ulen;
    return u8;
}

static void sheet_set_edit_utf8(MpSheetPane *sp, HWND edit, const char *utf8) {
    if (!edit) return;
    wchar_t *w = sheet_utf8_to_wide(utf8 ? utf8 : "");
    if (!w) return;
    bool prev = sp ? sp->suppress_edit_sync : false;
    if (sp) sp->suppress_edit_sync = true;
    SetWindowTextW(edit, w);
    if (sp) sp->suppress_edit_sync = prev;
    free(w);
}

/* Convert a UTF-16 code-unit index inside an EDIT string to UTF-8 byte offset. */
static size_t sheet_utf16_pos_to_utf8(const char *u8, size_t u8_len, size_t target_u16) {
    size_t pos = 0;
    size_t u16 = 0;
    while (pos < u8_len && u16 < target_u16) {
        size_t before = pos;
        uint32_t cp = mp_utf8_next(u8, u8_len, &pos);
        size_t units = (cp > 0xFFFFu) ? 2u : 1u;
        if (u16 + units > target_u16) return before;
        u16 += units;
    }
    return pos;
}

/* Convert a UTF-8 byte offset to UTF-16 code-unit index. */
static size_t sheet_utf8_pos_to_utf16(const char *u8, size_t u8_len, size_t target_u8) {
    if (target_u8 > u8_len) target_u8 = u8_len;
    size_t pos = 0;
    size_t u16 = 0;
    while (pos < target_u8) {
        uint32_t cp = mp_utf8_next(u8, u8_len, &pos);
        u16 += (cp > 0xFFFFu) ? 2u : 1u;
    }
    return u16;
}

static void sheet_clip_cache_clear(SheetClipCache *cc) {
    if (!cc) return;
    if (cc->cells) {
        size_t n = cc->rows * cc->cols;
        for (size_t i = 0; i < n; i++) free(cc->cells[i]);
        free(cc->cells);
    }
    memset(cc, 0, sizeof(*cc));
}

static void sheet_invalidate_eval(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->eval) {
        mp_workbook_eval_free(sp->eval);
        sp->eval = NULL;
    }
}

static MpWbEval *sheet_get_eval(MpSheetPane *sp) {
    if (!sp || !sp->wb) return NULL;
    if (!sp->eval) {
        sp->eval = mp_workbook_eval_create(sp->wb);
    }
    return sp->eval;
}

static MpSheet *sheet_active(const MpSheetPane *sp) {
    if (!sp || !sp->wb || sp->wb->sheet_count == 0) return NULL;
    if (sp->wb->active_sheet_id) {
        MpSheet *s = mp_workbook_find_sheet_by_id(sp->wb, sp->wb->active_sheet_id);
        if (s) return s;
    }
    return sp->wb->sheets[0];
}

static void sheet_axis_clear(MpSheetPane *sp) {
    if (!sp) return;
    sp->axis_sel_active = false;
    sp->axis_span_count = 0;
}

static bool sheet_axis_contains(const MpSheetPane *sp, MpAxis axis, int32_t index) {
    if (!sp || !sp->axis_sel_active || sp->axis_sel_axis != axis) return false;
    for (size_t i = 0; i < sp->axis_span_count; i++) {
        if (index >= sp->axis_spans[i].start && index <= sp->axis_spans[i].end) return true;
    }
    return false;
}

static int64_t sheet_axis_count(const MpSheetPane *sp) {
    if (!sp || !sp->axis_sel_active) return 0;
    int64_t total = 0;
    for (size_t i = 0; i < sp->axis_span_count; i++) {
        total += (int64_t)sp->axis_spans[i].end - (int64_t)sp->axis_spans[i].start + 1;
    }
    return total;
}

static void sheet_axis_normalize(MpSheetPane *sp) {
    if (!sp || sp->axis_span_count == 0) return;
    for (size_t i = 0; i < sp->axis_span_count; i++) {
        if (sp->axis_spans[i].start > sp->axis_spans[i].end) {
            int32_t tmp = sp->axis_spans[i].start;
            sp->axis_spans[i].start = sp->axis_spans[i].end;
            sp->axis_spans[i].end = tmp;
        }
    }
    /* Insertion sort by start ascending */
    for (size_t i = 1; i < sp->axis_span_count; i++) {
        SheetAxisSpan key = sp->axis_spans[i];
        size_t j = i;
        while (j > 0 && sp->axis_spans[j - 1].start > key.start) {
            sp->axis_spans[j] = sp->axis_spans[j - 1];
            j--;
        }
        sp->axis_spans[j] = key;
    }
    /* Merge overlapping or adjacent spans */
    size_t out = 0;
    for (size_t i = 0; i < sp->axis_span_count; i++) {
        if (out > 0 && sp->axis_spans[i].start <= sp->axis_spans[out - 1].end + 1) {
            if (sp->axis_spans[i].end > sp->axis_spans[out - 1].end) {
                sp->axis_spans[out - 1].end = sp->axis_spans[i].end;
            }
        } else {
            sp->axis_spans[out++] = sp->axis_spans[i];
        }
    }
    sp->axis_span_count = out;
}

static void sheet_sel_bounds(const MpSheetPane *sp, int32_t *r0, int32_t *r1,
                             int32_t *c0, int32_t *c1) {
    if (sp && sp->axis_sel_active && sp->axis_span_count > 0) {
        const MpSheet *sh = sheet_active(sp);
        int32_t mr = 0, mc = 0;
        if (sh) mp_sheet_bounds(sh, &mr, &mc);
        int32_t first = sp->axis_spans[0].start;
        int32_t last  = sp->axis_spans[sp->axis_span_count - 1].end;
        if (sp->axis_sel_axis == MP_AXIS_ROW) {
            if (r0) *r0 = first;
            if (r1) *r1 = last;
            if (c0) *c0 = 0;
            if (c1) *c1 = mc > 0 ? mc - 1 : 0;
        } else {
            if (r0) *r0 = 0;
            if (r1) *r1 = mr > 0 ? mr - 1 : 0;
            if (c0) *c0 = first;
            if (c1) *c1 = last;
        }
        return;
    }
    int32_t ar = sp ? sp->anchor_row : 0;
    int32_t pr = sp ? sp->point_row : 0;
    int32_t ac = sp ? sp->anchor_col : 0;
    int32_t pc = sp ? sp->point_col : 0;
    if (r0) *r0 = ar < pr ? ar : pr;
    if (r1) *r1 = ar > pr ? ar : pr;
    if (c0) *c0 = ac < pc ? ac : pc;
    if (c1) *c1 = ac > pc ? ac : pc;
}

static bool sheet_is_cell_selected(const MpSheetPane *sp, int32_t row, int32_t col) {
    if (!sp) return false;
    if (sp->axis_sel_active && sp->axis_span_count > 0) {
        return sheet_axis_contains(sp, sp->axis_sel_axis,
                                   sp->axis_sel_axis == MP_AXIS_ROW ? row : col);
    }
    int32_t r0, r1, c0, c1;
    sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
    return row >= r0 && row <= r1 && col >= c0 && col <= c1;
}

static void sheet_axis_select(MpSheetPane *sp, MpAxis axis, int32_t index, bool ctrl, bool shift) {
    if (!sp) return;
    int32_t max_idx = (axis == MP_AXIS_ROW) ? (MP_WB_MAX_ROWS - 1) : (MP_WB_MAX_COLS - 1);
    index = clamp_i32(index, 0, max_idx);
    bool same_axis = (sp->axis_sel_active && sp->axis_sel_axis == axis && sp->axis_span_count > 0);

    if (shift && same_axis) {
        int32_t s = sp->axis_sel_anchor < index ? sp->axis_sel_anchor : index;
        int32_t e = sp->axis_sel_anchor > index ? sp->axis_sel_anchor : index;
        if (!ctrl) {
            sp->axis_span_count = 1;
            sp->axis_spans[0].start = s;
            sp->axis_spans[0].end = e;
        } else {
            if (sp->axis_span_count < SHEET_MAX_AXIS_SPANS) {
                sp->axis_spans[sp->axis_span_count].start = s;
                sp->axis_spans[sp->axis_span_count].end = e;
                sp->axis_span_count++;
            }
            sheet_axis_normalize(sp);
        }
    } else if (ctrl && same_axis) {
        if (sheet_axis_contains(sp, axis, index)) {
            for (size_t i = 0; i < sp->axis_span_count; i++) {
                int32_t a = sp->axis_spans[i].start;
                int32_t b = sp->axis_spans[i].end;
                if (index < a || index > b) continue;
                if (a == b) {
                    if (i + 1 < sp->axis_span_count) {
                        memmove(&sp->axis_spans[i], &sp->axis_spans[i + 1],
                                (sp->axis_span_count - i - 1) * sizeof(SheetAxisSpan));
                    }
                    sp->axis_span_count--;
                } else if (index == a) {
                    sp->axis_spans[i].start = index + 1;
                } else if (index == b) {
                    sp->axis_spans[i].end = index - 1;
                } else if (sp->axis_span_count < SHEET_MAX_AXIS_SPANS) {
                    if (i + 1 < sp->axis_span_count) {
                        memmove(&sp->axis_spans[i + 2], &sp->axis_spans[i + 1],
                                (sp->axis_span_count - i - 1) * sizeof(SheetAxisSpan));
                    }
                    sp->axis_spans[i].end = index - 1;
                    sp->axis_spans[i + 1].start = index + 1;
                    sp->axis_spans[i + 1].end = b;
                    sp->axis_span_count++;
                }
                break;
            }
            if (sp->axis_span_count == 0) {
                sp->axis_sel_active = false;
            } else {
                sp->axis_sel_anchor = index;
            }
        } else {
            if (sp->axis_span_count < SHEET_MAX_AXIS_SPANS) {
                sp->axis_spans[sp->axis_span_count].start = index;
                sp->axis_spans[sp->axis_span_count].end = index;
                sp->axis_span_count++;
                sheet_axis_normalize(sp);
                sp->axis_sel_anchor = index;
            }
        }
    } else {
        sp->axis_sel_active = true;
        sp->axis_sel_axis = axis;
        sp->axis_sel_anchor = index;
        sp->axis_span_count = 1;
        sp->axis_spans[0].start = index;
        sp->axis_spans[0].end = index;
    }

    if (axis == MP_AXIS_ROW) {
        sp->anchor_row = index;
        sp->anchor_col = 0;
        sp->point_row  = index;
        sp->point_col  = 0;
    } else {
        sp->anchor_row = 0;
        sp->anchor_col = index;
        sp->point_row  = 0;
        sp->point_col  = index;
    }
}

static void sheet_select_used(MpSheetPane *sp) {
    if (!sp || !sp->wb) return;
    mp_sheet_pane_commit_editing(sp);
    const MpSheet *sh = sheet_active(sp);
    int32_t mr = 0, mc = 0;
    if (sh) mp_sheet_bounds(sh, &mr, &mc);
    sheet_axis_clear(sp);
    sp->anchor_row = 0;
    sp->anchor_col = 0;
    sp->point_row  = mr > 0 ? mr - 1 : 0;
    sp->point_col  = mc > 0 ? mc - 1 : 0;
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
}

static void sheet_notify_changed(MpSheetPane *sp) {
    if (!sp) return;
    sheet_invalidate_eval(sp);
    if (sp->cbs.on_workbook_changed) {
        sp->cbs.on_workbook_changed(sp->cbs.user_data);
    }
}

static void sheet_notify_toast(MpSheetPane *sp, const char *msg) {
    if (sp && sp->cbs.on_toast && msg) {
        sp->cbs.on_toast(sp->cbs.user_data, msg);
    }
}

/* Swap contents of an MpWorkbook into *dst in-place so external holders (mp_main.c's
 * w->workbook pointer) stay valid without re-fetching. Frees the old contents & src shell. */
static void workbook_swap_in_place(MpWorkbook *dst, MpWorkbook *src) {
    if (!dst || !src || dst == src) return;
    MpWorkbook old = *dst;
    *dst = *src;
    *src = old;
    mp_workbook_free(src);
}

/* ============================================================================
 * Sparse Sheet Geometry Helpers
 * ============================================================================ */

static double sheet_get_col_width_logical(const MpSheet *sh, int32_t col) {
    if (!sh) return SHEET_DEFAULT_COL_W;
    for (size_t i = 0; i < sh->col_width_count; i++) {
        if ((int32_t)sh->col_widths[i].index == col) return sh->col_widths[i].size;
    }
    return sh->has_default_col_width ? sh->default_col_width : SHEET_DEFAULT_COL_W;
}

static double sheet_get_row_height_logical(const MpSheet *sh, int32_t row) {
    if (!sh) return SHEET_DEFAULT_ROW_H;
    for (size_t i = 0; i < sh->row_height_count; i++) {
        if ((int32_t)sh->row_heights[i].index == row) return sh->row_heights[i].size;
    }
    return sh->has_default_row_height ? sh->default_row_height : SHEET_DEFAULT_ROW_H;
}

static int sheet_get_col_width_px(const MpSheet *sh, int32_t col, UINT dpi) {
    int w = mp_os_scale((int)floor(sheet_get_col_width_logical(sh, col) + 0.5), dpi);
    return w < 16 ? 16 : w;
}

static int sheet_get_row_height_px(const MpSheet *sh, int32_t row, UINT dpi) {
    int h = mp_os_scale((int)floor(sheet_get_row_height_logical(sh, row) + 0.5), dpi);
    return h < 14 ? 14 : h;
}

static int sheet_col_header_h(const MpSheetPane *sp, UINT dpi) {
    return mp_os_scale((sp && sp->is_compact) ? 20 : 24, dpi);
}

static int sheet_row_header_w(const MpSheetPane *sp, UINT dpi) {
    /* Expand cleanly for 6-7 digit row numbers up to 1,048,576. */
    int32_t max_row = (sp ? sp->scroll_row : 0) + 60;
    if (max_row >= 100000) return mp_os_scale(62, dpi);
    if (max_row >= 10000)  return mp_os_scale(54, dpi);
    if (max_row >= 1000)   return mp_os_scale(46, dpi);
    return mp_os_scale(38, dpi);
}

/* ============================================================================
 * Spreadsheet-Local Undo / Redo Stack
 * ============================================================================ */

static void undo_stack_clear(SheetUndoEntry *stack, size_t *count) {
    for (size_t i = 0; i < *count; i++) {
        mp_workbook_free(stack[i].wb);
        stack[i].wb = NULL;
    }
    *count = 0;
}

static void undo_stack_push(SheetUndoEntry *stack, size_t *count, const MpSheetPane *sp,
                            MpWorkbook *snapshot) {
    if (!snapshot) return;
    if (*count >= SHEET_UNDO_MAX) {
        mp_workbook_free(stack[0].wb);
        memmove(&stack[0], &stack[1], (SHEET_UNDO_MAX - 1) * sizeof(SheetUndoEntry));
        *count = SHEET_UNDO_MAX - 1;
    }
    SheetUndoEntry *e = &stack[(*count)++];
    memset(e, 0, sizeof(*e));
    e->wb = snapshot;
    if (sp && sp->wb && sp->wb->active_sheet_id) {
        snprintf(e->active_sheet_id, sizeof(e->active_sheet_id), "%s", sp->wb->active_sheet_id);
    }
    if (sp) {
        e->anchor_row = sp->anchor_row;
        e->anchor_col = sp->anchor_col;
        e->point_row  = sp->point_row;
        e->point_col  = sp->point_col;
    }
}

static void sheet_push_undo(MpSheetPane *sp) {
    if (!sp || !sp->wb) return;
    MpWorkbook *snap = mp_workbook_clone(sp->wb);
    if (!snap) return;
    undo_stack_clear(sp->redo_stack, &sp->redo_count);
    undo_stack_push(sp->undo_stack, &sp->undo_count, sp, snap);
}

static void sheet_push_undo_snapshot(MpSheetPane *sp, MpWorkbook *snap) {
    if (!sp || !snap) {
        mp_workbook_free(snap);
        return;
    }
    undo_stack_clear(sp->redo_stack, &sp->redo_count);
    undo_stack_push(sp->undo_stack, &sp->undo_count, sp, snap);
}

static bool sheet_undo_or_redo(MpSheetPane *sp, bool is_redo) {
    if (!sp || !sp->wb) return false;
    mp_sheet_pane_commit_editing(sp);

    SheetUndoEntry *src_stack = is_redo ? sp->redo_stack : sp->undo_stack;
    size_t         *src_count = is_redo ? &sp->redo_count : &sp->undo_count;
    SheetUndoEntry *dst_stack = is_redo ? sp->undo_stack : sp->redo_stack;
    size_t         *dst_count = is_redo ? &sp->undo_count : &sp->redo_count;

    if (*src_count == 0) return false;

    MpWorkbook *cur_snap = mp_workbook_clone(sp->wb);
    if (!cur_snap) return false;

    SheetUndoEntry entry = src_stack[--(*src_count)];
    undo_stack_push(dst_stack, dst_count, sp, cur_snap);

    workbook_swap_in_place(sp->wb, entry.wb);
    if (entry.active_sheet_id[0] && mp_workbook_find_sheet_by_id(sp->wb, entry.active_sheet_id)) {
        char *dup = mp_strdup(entry.active_sheet_id);
        if (dup) {
            free(sp->wb->active_sheet_id);
            sp->wb->active_sheet_id = dup;
        }
    }
    sheet_axis_clear(sp);
    sp->anchor_row = clamp_i32(entry.anchor_row, 0, MP_WB_MAX_ROWS - 1);
    sp->anchor_col = clamp_i32(entry.anchor_col, 0, MP_WB_MAX_COLS - 1);
    sp->point_row  = clamp_i32(entry.point_row,  0, MP_WB_MAX_ROWS - 1);
    sp->point_col  = clamp_i32(entry.point_col,  0, MP_WB_MAX_COLS - 1);

    sheet_notify_changed(sp);
    sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
    return true;
}

/* ============================================================================
 * Linked Cell Helpers
 * ============================================================================ */

static bool sheet_is_cell_linked(const MpWorkbook *wb, const char *sheet_id, const char *addr) {
    if (!wb || !sheet_id || !addr || wb->linked_count == 0) return false;
    for (size_t i = 0; i < wb->linked_count; i++) {
        const MpLinkedCell *lc = &wb->linked_cells[i];
        if (lc->sheet_id && lc->address &&
            strcmp(lc->sheet_id, sheet_id) == 0 &&
            mp_ascii_casecmp(lc->address, addr) == 0) {
            return true;
        }
    }
    return false;
}

static const MpLinkedCell *sheet_find_linked_for_cell(const MpWorkbook *wb,
                                                      const char *sheet_id,
                                                      const char *addr) {
    if (!wb || !sheet_id || !addr) return NULL;
    for (size_t i = 0; i < wb->linked_count; i++) {
        const MpLinkedCell *lc = &wb->linked_cells[i];
        if (lc->sheet_id && lc->address &&
            strcmp(lc->sheet_id, sheet_id) == 0 &&
            mp_ascii_casecmp(lc->address, addr) == 0) {
            return lc;
        }
    }
    return NULL;
}

static bool sheet_link_id_exists(const MpWorkbook *wb, const char *id) {
    if (!wb || !id) return false;
    for (size_t i = 0; i < wb->linked_count; i++) {
        if (wb->linked_cells[i].id && strcmp(wb->linked_cells[i].id, id) == 0) return true;
    }
    return false;
}

static void sheet_generate_link_id(MpSheetPane *sp, const char *sheet_id, const char *addr,
                                   char out[48]) {
    uint64_t seed = mp_fnv1a64(sheet_id ? sheet_id : "", sheet_id ? strlen(sheet_id) : 0);
    seed ^= mp_fnv1a64(addr ? addr : "", addr ? strlen(addr) : 0) * UINT64_C(0x9e3779b97f4a7c15);
    seed ^= (uint64_t)GetTickCount();
    for (unsigned attempt = 0; attempt < 10000; attempt++) {
        sp->link_id_seq++;
        uint32_t h = (uint32_t)((seed ^ ((uint64_t)sp->link_id_seq * UINT64_C(0x517cc1b727220a95))) & 0xFFFFFFFFu);
        snprintf(out, 48, "cell-%08x-%u", h, (unsigned)sp->link_id_seq);
        if (!sheet_link_id_exists(sp->wb, out)) return;
    }
    snprintf(out, 48, "cell-%u", (unsigned)(++sp->link_id_seq));
}

/* ============================================================================
 * Scrolling & Visibility Calculations
 * ============================================================================ */

static int32_t sheet_visible_row_count(const MpSheetPane *sp, int grid_h, UINT dpi) {
    const MpSheet *sh = sheet_active(sp);
    int y = sheet_col_header_h(sp, dpi);
    int32_t count = 0;
    int32_t r = sp ? sp->scroll_row : 0;
    while (y < grid_h && r < MP_WB_MAX_ROWS) {
        int rh = sheet_get_row_height_px(sh, r, dpi);
        if (y + rh <= grid_h || count == 0) count++;
        y += rh;
        r++;
    }
    return count > 0 ? count : 1;
}

static int32_t sheet_visible_col_count(const MpSheetPane *sp, int grid_w, UINT dpi) {
    const MpSheet *sh = sheet_active(sp);
    int x = sheet_row_header_w(sp, dpi);
    int32_t count = 0;
    int32_t c = sp ? sp->scroll_col : 0;
    while (x < grid_w && c < MP_WB_MAX_COLS) {
        int cw = sheet_get_col_width_px(sh, c, dpi);
        if (x + cw <= grid_w || count == 0) count++;
        x += cw;
        c++;
    }
    return count > 0 ? count : 1;
}

static int32_t sheet_max_scroll_row(const MpSheetPane *sp, int grid_h, UINT dpi) {
    int32_t vis = sheet_visible_row_count(sp, grid_h, dpi);
    int32_t m = MP_WB_MAX_ROWS - vis;
    return m < 0 ? 0 : m;
}

static int32_t sheet_max_scroll_col(const MpSheetPane *sp, int grid_w, UINT dpi) {
    int32_t vis = sheet_visible_col_count(sp, grid_w, dpi);
    int32_t m = MP_WB_MAX_COLS - vis;
    return m < 0 ? 0 : m;
}

static void sheet_update_scrollbars(MpSheetPane *sp) {
    if (!sp || !sp->grid_hwnd) return;
    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    const MpSheet *sh = sheet_active(sp);

    /* Hide SB_HORZ in ultra-compact cards so grid_client_h - col_hdr_h >= row_h ALWAYS holds */
    int grid_outer_h = sp->rc_grid.bottom - sp->rc_grid.top;
    if (grid_outer_h <= 0) {
        RECT wrc;
        GetWindowRect(sp->grid_hwnd, &wrc);
        grid_outer_h = wrc.bottom - wrc.top;
    }
    int col_hdr_h = sheet_col_header_h(sp, dpi);
    int row_h = sheet_get_row_height_px(sh, sp->scroll_row, dpi);
    int hscroll_h = GetSystemMetrics(SM_CYHSCROLL);
    bool need_hide_h = (grid_outer_h > 0) && (grid_outer_h - col_hdr_h - hscroll_h < row_h);

    if (need_hide_h) {
        sp->hscroll_hidden = true;
        ShowScrollBar(sp->grid_hwnd, SB_HORZ, FALSE);
    } else if (sp->hscroll_hidden) {
        sp->hscroll_hidden = false;
        ShowScrollBar(sp->grid_hwnd, SB_HORZ, TRUE);
    }

    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    int32_t max_r = sheet_max_scroll_row(sp, h, dpi);
    sp->scroll_row = clamp_i32(sp->scroll_row, 0, max_r);

    int32_t max_c = sheet_max_scroll_col(sp, w, dpi);
    sp->scroll_col = clamp_i32(sp->scroll_col, 0, max_c);

    /* Vertical scrollbar scaled cleanly into 16-bit safe [0..SHEET_VSCROLL_RANGE] */
    int v_page = 16;
    int v_pos = 0;
    if (max_r > 0) {
        int64_t scaled = ((int64_t)sp->scroll_row * (int64_t)(SHEET_VSCROLL_RANGE - v_page)) / (int64_t)max_r;
        if (scaled < 0) scaled = 0;
        if (scaled > SHEET_VSCROLL_RANGE - v_page) scaled = SHEET_VSCROLL_RANGE - v_page;
        v_pos = (int)scaled;
    }
    SCROLLINFO si;
    memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin   = 0;
    si.nMax   = SHEET_VSCROLL_RANGE;
    si.nPage  = (UINT)v_page;
    si.nPos   = v_pos;
    SetScrollInfo(sp->grid_hwnd, SB_VERT, &si, TRUE);

    /* Horizontal scrollbar: 16,384 columns fits 1:1 in 16-bit range (skip SetScrollInfo while hidden) */
    if (!sp->hscroll_hidden) {
        int32_t vis_c = sheet_visible_col_count(sp, w, dpi);
        memset(&si, 0, sizeof(si));
        si.cbSize = sizeof(si);
        si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS;
        si.nMin   = 0;
        si.nMax   = MP_WB_MAX_COLS - 1;
        si.nPage  = (UINT)(vis_c > 0 ? vis_c : 1);
        si.nPos   = sp->scroll_col;
        SetScrollInfo(sp->grid_hwnd, SB_HORZ, &si, TRUE);
    }
}

static bool sheet_cell_rect(const MpSheetPane *sp, int32_t target_row, int32_t target_col,
                            RECT *out_rc) {
    if (!sp || !sp->grid_hwnd || !out_rc) return false;
    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    const MpSheet *sh = sheet_active(sp);
    int rh_w = sheet_row_header_w(sp, dpi);
    int ch_h = sheet_col_header_h(sp, dpi);

    if (target_row < sp->scroll_row || target_col < sp->scroll_col) return false;

    int y = ch_h;
    int32_t r = sp->scroll_row;
    while (y < h && r < target_row && r < MP_WB_MAX_ROWS) {
        y += sheet_get_row_height_px(sh, r, dpi);
        r++;
    }
    if (r != target_row || y >= h) return false;
    int cell_h = sheet_get_row_height_px(sh, target_row, dpi);

    int x = rh_w;
    int32_t c = sp->scroll_col;
    while (x < w && c < target_col && c < MP_WB_MAX_COLS) {
        x += sheet_get_col_width_px(sh, c, dpi);
        c++;
    }
    if (c != target_col || x >= w) return false;
    int cell_w = sheet_get_col_width_px(sh, target_col, dpi);

    SetRect(out_rc, x, y, x + cell_w, y + cell_h);
    return true;
}

static void sheet_ensure_visible(MpSheetPane *sp, int32_t row, int32_t col) {
    if (!sp || !sp->grid_hwnd) return;
    row = clamp_i32(row, 0, MP_WB_MAX_ROWS - 1);
    col = clamp_i32(col, 0, MP_WB_MAX_COLS - 1);

    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    const MpSheet *sh = sheet_active(sp);
    int ch_h = sheet_col_header_h(sp, dpi);
    int rh_w = sheet_row_header_w(sp, dpi);

    if (row < sp->scroll_row) {
        sp->scroll_row = row;
    } else {
        int y = ch_h;
        int32_t r = sp->scroll_row;
        while (r <= row && y < h) {
            y += sheet_get_row_height_px(sh, r, dpi);
            r++;
        }
        if (r <= row || y > h) {
            /* Walk backwards from row to fit it at the bottom */
            int avail = h - ch_h;
            int used = sheet_get_row_height_px(sh, row, dpi);
            int32_t top = row;
            while (top > 0) {
                int ph = sheet_get_row_height_px(sh, top - 1, dpi);
                if (used + ph > avail) break;
                used += ph;
                top--;
            }
            sp->scroll_row = top;
        }
    }

    if (col < sp->scroll_col) {
        sp->scroll_col = col;
    } else {
        int x = rh_w;
        int32_t c = sp->scroll_col;
        while (c <= col && x < w) {
            x += sheet_get_col_width_px(sh, c, dpi);
            c++;
        }
        if (c <= col || x > w) {
            int avail = w - rh_w;
            int used = sheet_get_col_width_px(sh, col, dpi);
            int32_t left = col;
            while (left > 0) {
                int pw = sheet_get_col_width_px(sh, left - 1, dpi);
                if (used + pw > avail) break;
                used += pw;
                left--;
            }
            sp->scroll_col = left;
        }
    }
    sheet_update_scrollbars(sp);
}

static void sheet_reposition_inline_edit(MpSheetPane *sp) {
    if (!sp || !sp->edit_cell) return;
    if (!sp->editing || sp->edit_in_formula_bar) {
        ShowWindow(sp->edit_cell, SW_HIDE);
        return;
    }
    const MpSheet *cur = sheet_active(sp);
    if (!cur || strcmp(cur->id, sp->edit_sheet_id) != 0) {
        ShowWindow(sp->edit_cell, SW_HIDE);
        return;
    }
    RECT crc;
    if (!sheet_cell_rect(sp, sp->edit_row, sp->edit_col, &crc)) {
        ShowWindow(sp->edit_cell, SW_HIDE);
        return;
    }
    RECT grc;
    GetClientRect(sp->grid_hwnd, &grc);
    int x = crc.left + 2;
    int y = crc.top + 2;
    int ew = (crc.right - crc.left) - 4;
    int eh = (crc.bottom - crc.top) - 4;
    if (x + ew > grc.right - 1) ew = grc.right - 1 - x;
    if (y + eh > grc.bottom - 1) eh = grc.bottom - 1 - y;
    if (ew < 12) ew = 12;
    if (eh < 12) eh = 12;
    MoveWindow(sp->edit_cell, x, y, ew, eh, TRUE);
    ShowWindow(sp->edit_cell, SW_SHOW);
}

/* ============================================================================
 * Formula Bar Sync, '=' Reference Pointing & F4 Lock Cycling
 * ============================================================================ */

static void sheet_sync_formula_bar(MpSheetPane *sp) {
    if (!sp || !sp->edit_formula) return;
    if (sp->editing) return;
    const MpSheet *sh = sheet_active(sp);
    const char *raw = sh ? mp_sheet_get_input(sh, sp->anchor_row, sp->anchor_col) : "";
    sheet_set_edit_utf8(sp, sp->edit_formula, raw ? raw : "");
    if (sp->hwnd) InvalidateRect(sp->hwnd, &sp->rc_badge, FALSE);
}

static HWND sheet_active_edit_hwnd(const MpSheetPane *sp) {
    if (!sp || !sp->editing) return NULL;
    return sp->edit_in_formula_bar ? sp->edit_formula : sp->edit_cell;
}

static bool sheet_is_formula_editing(const MpSheetPane *sp) {
    if (!sp || !sp->editing) return false;
    HWND ed = sheet_active_edit_hwnd(sp);
    if (!ed) return false;
    wchar_t first[4];
    first[0] = L'\0';
    GetWindowTextW(ed, first, 4);
    return first[0] == L'=';
}

static bool sheet_in_open_quote(const char *s, size_t upto) {
    bool in_q = false;
    for (size_t i = 0; i < upto; i++) {
        if (s[i] == '"') in_q = !in_q;
    }
    return in_q;
}

static bool sheet_is_formula_operator_before(const char *s, size_t caret) {
    size_t i = caret;
    while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) i--;
    if (i == 0) return false;
    char c = s[i - 1];
    return strchr("=+-*/^(,:&<>;", c) != NULL;
}

static bool sheet_name_needs_quotes(const char *name) {
    if (!name || !name[0]) return true;
    if (!(isalpha((unsigned char)name[0]) || name[0] == '_')) return true;
    for (const char *p = name; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) return true;
    }
    /* Avoid names that look like A1 cell addresses */
    MpCellCoord tmp;
    if (mp_parse_cell_address(name, strlen(name), &tmp)) return true;
    return false;
}

static void sheet_format_ref_token(const MpSheetPane *sp, const MpSheet *target_sheet,
                                   int32_t r0, int32_t c0, int32_t r1, int32_t c1,
                                   MpBuf *out) {
    mp_buf_clear(out);
    if (!target_sheet) return;

    if (strcmp(target_sheet->id, sp->edit_sheet_id) != 0) {
        if (sheet_name_needs_quotes(target_sheet->name)) {
            mp_buf_push_char(out, '\'');
            for (const char *p = target_sheet->name; *p; p++) {
                if (*p == '\'') mp_buf_push_bytes(out, "''", 2);
                else mp_buf_push_char(out, *p);
            }
            mp_buf_push_bytes(out, "'!", 2);
        } else {
            mp_buf_push_cstr(out, target_sheet->name);
            mp_buf_push_char(out, '!');
        }
    }

    int32_t mr0 = r0 < r1 ? r0 : r1;
    int32_t mr1 = r0 > r1 ? r0 : r1;
    int32_t mc0 = c0 < c1 ? c0 : c1;
    int32_t mc1 = c0 > c1 ? c0 : c1;
    char a0[16], a1[16];
    mp_format_cell_address(mr0, mc0, a0);
    if (mr0 == mr1 && mc0 == mc1) {
        mp_buf_push_cstr(out, a0);
    } else {
        mp_format_cell_address(mr1, mc1, a1);
        mp_buf_push_cstr(out, a0);
        mp_buf_push_char(out, ':');
        mp_buf_push_cstr(out, a1);
    }
}

static bool sheet_point_formula_ref(MpSheetPane *sp, int32_t row, int32_t col, bool extend) {
    if (!sp || !sheet_is_formula_editing(sp)) return false;
    HWND ed = sheet_active_edit_hwnd(sp);
    const MpSheet *cur = sheet_active(sp);
    if (!ed || !cur) return false;

    row = clamp_i32(row, 0, MP_WB_MAX_ROWS - 1);
    col = clamp_i32(col, 0, MP_WB_MAX_COLS - 1);

    size_t u8_len = 0;
    char *u8 = sheet_get_edit_utf8(ed, &u8_len);
    if (!u8) return false;

    DWORD sel_start = 0, sel_end = 0;
    SendMessageW(ed, EM_GETSEL, (WPARAM)&sel_start, (LPARAM)&sel_end);

    if (!sp->point_active) {
        size_t caret_u8 = sheet_utf16_pos_to_utf8(u8, u8_len, (size_t)sel_start);
        if (sheet_in_open_quote(u8, caret_u8)) {
            free(u8);
            return false;
        }
        size_t ts = 0, te = 0;
        if (sel_start == sel_end && mp_reference_at_caret(u8, u8_len, caret_u8, &ts, &te)) {
            sp->point_tok_start = sheet_utf8_pos_to_utf16(u8, u8_len, ts);
            sp->point_tok_end   = sheet_utf8_pos_to_utf16(u8, u8_len, te);
        } else if (sel_start != sel_end || sheet_is_formula_operator_before(u8, caret_u8)) {
            sp->point_tok_start = (size_t)sel_start;
            sp->point_tok_end   = (size_t)sel_end;
        } else {
            free(u8);
            return false;
        }
        sp->point_base_row = row;
        sp->point_base_col = col;
        sp->point_active = true;
    } else if (!extend) {
        sp->point_base_row = row;
        sp->point_base_col = col;
    }
    free(u8);

    sp->point_cur_row = row;
    sp->point_cur_col = col;
    snprintf(sp->point_sheet_id, sizeof(sp->point_sheet_id), "%s", cur->id);

    MpBuf tok;
    mp_buf_init(&tok);
    sheet_format_ref_token(sp, cur, sp->point_base_row, sp->point_base_col,
                           sp->point_cur_row, sp->point_cur_col, &tok);
    size_t tok_wlen = 0;
    uint16_t *wtok = mp_utf8_to_utf16(tok.data ? tok.data : "", tok.len, &tok_wlen);
    mp_buf_free(&tok);
    if (!wtok) return false;

    bool prev_sync = sp->suppress_edit_sync;
    sp->suppress_edit_sync = true;
    SendMessageW(ed, EM_SETSEL, (WPARAM)sp->point_tok_start, (LPARAM)sp->point_tok_end);
    SendMessageW(ed, EM_REPLACESEL, TRUE, (LPARAM)wtok);
    sp->point_tok_end = sp->point_tok_start + tok_wlen;
    SendMessageW(ed, EM_SETSEL, (WPARAM)sp->point_tok_end, (LPARAM)sp->point_tok_end);
    sp->suppress_edit_sync = prev_sync;
    free(wtok);

    /* Mirror into the paired edit box */
    char *updated = sheet_get_edit_utf8(ed, NULL);
    if (updated) {
        if (sp->edit_in_formula_bar) {
            if (sp->edit_cell && IsWindowVisible(sp->edit_cell)) {
                sheet_set_edit_utf8(sp, sp->edit_cell, updated);
            }
        } else {
            sheet_set_edit_utf8(sp, sp->edit_formula, updated);
        }
        free(updated);
    }

    sheet_ensure_visible(sp, row, col);
    sheet_repaint_all(sp);
    return true;
}

static void sheet_cycle_f4(MpSheetPane *sp) {
    if (!sp || !sp->editing) return;
    HWND ed = sheet_active_edit_hwnd(sp);
    if (!ed) return;

    size_t u8_len = 0;
    char *u8 = sheet_get_edit_utf8(ed, &u8_len);
    if (!u8) return;

    DWORD sel_start = 0, sel_end = 0;
    SendMessageW(ed, EM_GETSEL, (WPARAM)&sel_start, (LPARAM)&sel_end);
    size_t caret_u8 = sheet_utf16_pos_to_utf8(u8, u8_len, (size_t)sel_start);

    size_t ts = 0, te = 0;
    if (!mp_reference_at_caret(u8, u8_len, caret_u8, &ts, &te)) {
        free(u8);
        return;
    }

    char ref_in[24];
    size_t rlen = te - ts;
    if (rlen == 0 || rlen >= sizeof(ref_in)) {
        free(u8);
        return;
    }
    memcpy(ref_in, u8 + ts, rlen);
    ref_in[rlen] = '\0';

    char cycled[20];
    if (!mp_cycle_reference_locks(ref_in, cycled)) {
        free(u8);
        return;
    }

    size_t u16_s = sheet_utf8_pos_to_utf16(u8, u8_len, ts);
    size_t u16_e = sheet_utf8_pos_to_utf16(u8, u8_len, te);
    free(u8);

    size_t new_wlen = 0;
    uint16_t *wcyc = mp_utf8_to_utf16(cycled, strlen(cycled), &new_wlen);
    if (!wcyc) return;

    bool prev_sync = sp->suppress_edit_sync;
    sp->suppress_edit_sync = true;
    SendMessageW(ed, EM_SETSEL, (WPARAM)u16_s, (LPARAM)u16_e);
    SendMessageW(ed, EM_REPLACESEL, TRUE, (LPARAM)wcyc);
    SendMessageW(ed, EM_SETSEL, (WPARAM)(u16_s + new_wlen), (LPARAM)(u16_s + new_wlen));
    sp->suppress_edit_sync = prev_sync;
    free(wcyc);

    if (sp->point_active && u16_s >= sp->point_tok_start && u16_e <= sp->point_tok_end) {
        sp->point_tok_end = sp->point_tok_end - (u16_e - u16_s) + new_wlen;
    }

    /* Sync paired edit control */
    char *updated = sheet_get_edit_utf8(ed, NULL);
    if (updated) {
        if (sp->edit_in_formula_bar) {
            if (sp->edit_cell && IsWindowVisible(sp->edit_cell)) {
                sheet_set_edit_utf8(sp, sp->edit_cell, updated);
            }
        } else {
            sheet_set_edit_utf8(sp, sp->edit_formula, updated);
        }
        free(updated);
    }
    sheet_repaint_all(sp);
}

/* ============================================================================
 * Editing Lifecycle
 * ============================================================================ */

static void sheet_start_cell_edit(MpSheetPane *sp, const char *initial_override) {
    if (!sp || !sp->wb || !sp->edit_cell) return;
    if (sp->editing && !sp->edit_in_formula_bar) return;
    if (sp->editing && !mp_sheet_pane_commit_editing(sp)) return;

    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    const char *orig = mp_sheet_get_input(sh, sp->anchor_row, sp->anchor_col);
    if (!orig) orig = "";

    free(sp->edit_original);
    sp->edit_original = mp_strdup(orig);
    snprintf(sp->edit_sheet_id, sizeof(sp->edit_sheet_id), "%s", sh->id);
    sp->edit_row = sp->anchor_row;
    sp->edit_col = sp->anchor_col;
    sp->editing = true;
    sp->edit_in_formula_bar = false;
    sp->point_active = false;
    sp->dragging_ref = false;

    const char *init_text = initial_override ? initial_override : orig;
    sheet_set_edit_utf8(sp, sp->edit_cell, init_text);
    sheet_set_edit_utf8(sp, sp->edit_formula, init_text);

    sheet_reposition_inline_edit(sp);
    SetFocus(sp->edit_cell);
    int wlen = GetWindowTextLengthW(sp->edit_cell);
    SendMessageW(sp->edit_cell, EM_SETSEL, (WPARAM)wlen, (LPARAM)wlen);
    sheet_repaint_all(sp);
}

static void sheet_start_formula_bar_edit(MpSheetPane *sp) {
    if (!sp || !sp->wb || !sp->edit_formula) return;
    if (sp->editing && sp->edit_in_formula_bar) return;
    if (sp->editing && !mp_sheet_pane_commit_editing(sp)) return;

    MpSheet *sh = sheet_active(sp);
    if (!sh) return;
    const char *orig = mp_sheet_get_input(sh, sp->anchor_row, sp->anchor_col);
    if (!orig) orig = "";

    free(sp->edit_original);
    sp->edit_original = mp_strdup(orig);
    snprintf(sp->edit_sheet_id, sizeof(sp->edit_sheet_id), "%s", sh->id);
    sp->edit_row = sp->anchor_row;
    sp->edit_col = sp->anchor_col;
    sp->editing = true;
    sp->edit_in_formula_bar = true;
    sp->point_active = false;
    sp->dragging_ref = false;
    if (sp->edit_cell) ShowWindow(sp->edit_cell, SW_HIDE);
    sheet_repaint_all(sp);
}

static void sheet_cancel_editing(MpSheetPane *sp, bool focus_grid) {
    if (!sp) return;
    if (!sp->editing) return;
    char prev_sheet[132];
    snprintf(prev_sheet, sizeof(prev_sheet), "%s", sp->edit_sheet_id);

    sp->editing = false;
    sp->point_active = false;
    sp->dragging_ref = false;
    if (sp->edit_cell) ShowWindow(sp->edit_cell, SW_HIDE);

    /* Restore sheet if cross-sheet pointing switched tabs */
    if (sp->wb && prev_sheet[0] && mp_workbook_find_sheet_by_id(sp->wb, prev_sheet)) {
        if (!sp->wb->active_sheet_id || strcmp(sp->wb->active_sheet_id, prev_sheet) != 0) {
            char *dup = mp_strdup(prev_sheet);
            if (dup) {
                free(sp->wb->active_sheet_id);
                sp->wb->active_sheet_id = dup;
            }
        }
    }
    free(sp->edit_original);
    sp->edit_original = NULL;

    sheet_sync_formula_bar(sp);
    if (focus_grid && sp->grid_hwnd) SetFocus(sp->grid_hwnd);
    sheet_layout(sp);
    sheet_repaint_all(sp);
}

bool mp_sheet_pane_commit_editing(MpSheetPane *sp) {
    if (!sp) return true;
    if (sp->renaming_tab) {
        sheet_finish_tab_rename(sp, true, false);
    }
    if (!sp->editing) return true;

    HWND ed = sheet_active_edit_hwnd(sp);
    char *new_text = sheet_get_edit_utf8(ed, NULL);
    const char *orig = sp->edit_original ? sp->edit_original : "";
    bool changed = (new_text && strcmp(new_text, orig) != 0);

    char target_sheet[132];
    snprintf(target_sheet, sizeof(target_sheet), "%s", sp->edit_sheet_id);
    int32_t tr = sp->edit_row;
    int32_t tc = sp->edit_col;

    sp->editing = false;
    sp->point_active = false;
    sp->dragging_ref = false;
    if (sp->edit_cell) ShowWindow(sp->edit_cell, SW_HIDE);

    /* Switch back to origin sheet if user pointed across sheets */
    if (sp->wb && target_sheet[0] && mp_workbook_find_sheet_by_id(sp->wb, target_sheet)) {
        if (!sp->wb->active_sheet_id || strcmp(sp->wb->active_sheet_id, target_sheet) != 0) {
            char *dup = mp_strdup(target_sheet);
            if (dup) {
                free(sp->wb->active_sheet_id);
                sp->wb->active_sheet_id = dup;
            }
        }
    }

    bool ok = true;
    if (changed && sp->wb) {
        char addr[16];
        if (mp_format_cell_address(tr, tc, addr)) {
            sheet_push_undo(sp);
            MpErrCode err = MP_ERR_NONE;
            if (!mp_workbook_set_cell(sp->wb, target_sheet, addr, new_text, &err)) {
                ok = false;
                sheet_notify_toast(sp, "Cell edit exceeded workbook limits");
            } else {
                sheet_notify_changed(sp);
            }
        }
    }

    free(new_text);
    free(sp->edit_original);
    sp->edit_original = NULL;

    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_repaint_all(sp);
    return ok;
}

/* ============================================================================
 * Selection Mutation Operations (Clear, Fill, Auto-Fit, Structural Axis, Clipboard)
 * ============================================================================ */

static void sheet_clear_selection(MpSheetPane *sp) {
    if (!sp || !sp->wb) return;
    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    /* Only clear occupied cells inside selection so even a huge range is O(stored)! */
    bool any = false;
    for (size_t i = 0; i < sh->slot_cap; i++) {
        if (sh->slots[i].key == SHEET_KEY_EMPTY || sh->slots[i].key == SHEET_KEY_TOMB) continue;
        if (sheet_is_cell_selected(sp, sh->slots[i].row, sh->slots[i].col)) {
            any = true;
            break;
        }
    }
    if (!any) return;

    sheet_push_undo(sp);
    /* Collect coords first so slot mutations don't disturb iteration */
    size_t cap = sh->cell_count ? sh->cell_count : 1;
    MpCellCoord *coords = (MpCellCoord *)malloc(cap * sizeof(MpCellCoord));
    size_t n = 0;
    if (coords) {
        for (size_t i = 0; i < sh->slot_cap; i++) {
            if (sh->slots[i].key == SHEET_KEY_EMPTY || sh->slots[i].key == SHEET_KEY_TOMB) continue;
            if (sheet_is_cell_selected(sp, sh->slots[i].row, sh->slots[i].col)) {
                if (n < cap) {
                    coords[n].row = sh->slots[i].row;
                    coords[n].col = sh->slots[i].col;
                    n++;
                }
            }
        }
        for (size_t i = 0; i < n; i++) {
            char addr[16];
            if (mp_format_cell_address(coords[i].row, coords[i].col, addr)) {
                mp_workbook_set_cell(sp->wb, sh->id, addr, "", NULL);
            }
        }
        free(coords);
    }

    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
}

static void sheet_fill_axis(MpSheetPane *sp, bool down) {
    if (!sp || !sp->wb) return;
    mp_sheet_pane_commit_editing(sp);
    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    int32_t r0, r1, c0, c1;
    sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);

    int32_t src_r0 = r0, dst_r0 = r0, dst_r1 = r1;
    int32_t src_c0 = c0, dst_c0 = c0, dst_c1 = c1;

    if (down) {
        if (r1 == r0) {
            if (r0 == 0) return;
            src_r0 = r0 - 1;
            dst_r0 = r0;
            dst_r1 = r0;
        } else {
            src_r0 = r0;
            dst_r0 = r0 + 1;
            dst_r1 = r1;
        }
    } else {
        if (c1 == c0) {
            if (c0 == 0) return;
            src_c0 = c0 - 1;
            dst_c0 = c0;
            dst_c1 = c0;
        } else {
            src_c0 = c0;
            dst_c0 = c0 + 1;
            dst_c1 = c1;
        }
    }

    int64_t total = (int64_t)(dst_r1 - dst_r0 + 1) * (int64_t)(dst_c1 - dst_c0 + 1);
    if (total <= 0 || total > MP_WB_MAX_STORED_CELLS) {
        sheet_notify_toast(sp, "Fill range is too large");
        return;
    }

    sheet_push_undo(sp);
    MpBuf shifted;
    mp_buf_init(&shifted);
    bool any_err = false;

    if (down) {
        for (int32_t c = dst_c0; c <= dst_c1; c++) {
            const char *src_in = mp_sheet_get_input(sh, src_r0, c);
            char *src_copy = mp_strdup(src_in ? src_in : "");
            if (!src_copy) continue;
            for (int32_t r = dst_r0; r <= dst_r1; r++) {
                const char *val = src_copy;
                if (src_copy[0] == '=') {
                    mp_buf_clear(&shifted);
                    if (mp_shift_formula(src_copy, r - src_r0, 0, &shifted)) {
                        val = shifted.data ? shifted.data : "";
                    }
                }
                char addr[16];
                if (mp_format_cell_address(r, c, addr)) {
                    MpErrCode err = MP_ERR_NONE;
                    if (!mp_workbook_set_cell(sp->wb, sh->id, addr, val, &err)) any_err = true;
                }
            }
            free(src_copy);
        }
    } else {
        for (int32_t r = dst_r0; r <= dst_r1; r++) {
            const char *src_in = mp_sheet_get_input(sh, r, src_c0);
            char *src_copy = mp_strdup(src_in ? src_in : "");
            if (!src_copy) continue;
            for (int32_t c = dst_c0; c <= dst_c1; c++) {
                const char *val = src_copy;
                if (src_copy[0] == '=') {
                    mp_buf_clear(&shifted);
                    if (mp_shift_formula(src_copy, 0, c - src_c0, &shifted)) {
                        val = shifted.data ? shifted.data : "";
                    }
                }
                char addr[16];
                if (mp_format_cell_address(r, c, addr)) {
                    MpErrCode err = MP_ERR_NONE;
                    if (!mp_workbook_set_cell(sp->wb, sh->id, addr, val, &err)) any_err = true;
                }
            }
            free(src_copy);
        }
    }

    mp_buf_free(&shifted);
    if (any_err) sheet_notify_toast(sp, "Some cells could not be filled");
    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
}

static void sheet_autofit_col(MpSheetPane *sp, int32_t col) {
    if (!sp || !sp->wb || !sp->grid_hwnd) return;
    MpSheet *sh = sheet_active(sp);
    if (!sh || col < 0 || col >= MP_WB_MAX_COLS) return;

    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    HDC hdc = GetDC(sp->grid_hwnd);
    if (!hdc) return;

    HGDIOBJ old_font = SelectObject(hdc, sp->fonts.ui_tiny ? sp->fonts.ui_tiny : sp->fonts.sheet_cell);
    char cname[8];
    mp_column_name(col, cname);
    wchar_t *wcname = sheet_utf8_to_wide(cname);
    SIZE sz = { 0, 0 };
    int max_px = mp_os_scale(44, dpi);
    if (wcname) {
        GetTextExtentPoint32W(hdc, wcname, (int)wcslen(wcname), &sz);
        if (sz.cx + mp_os_scale(20, dpi) > max_px) max_px = sz.cx + mp_os_scale(20, dpi);
        free(wcname);
    }

    SelectObject(hdc, sp->fonts.sheet_cell);
    MpWbEval *ev = sheet_get_eval(sp);
    MpBuf disp;
    mp_buf_init(&disp);

    for (size_t i = 0; i < sh->slot_cap; i++) {
        if (sh->slots[i].key == SHEET_KEY_EMPTY || sh->slots[i].key == SHEET_KEY_TOMB) continue;
        if (sh->slots[i].col != col || !sh->slots[i].input || !sh->slots[i].input[0]) continue;

        const char *text = sh->slots[i].input;
        if (ev) {
            char addr[16];
            if (mp_format_cell_address(sh->slots[i].row, col, addr)) {
                MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
                mp_buf_clear(&disp);
                mp_val_format(&v, &disp);
                mp_val_free(&v);
                if (disp.data) text = disp.data;
            }
        }
        wchar_t *wt = sheet_utf8_to_wide(text);
        if (wt) {
            /* Measure longest line */
            const wchar_t *p = wt;
            while (*p) {
                const wchar_t *nl = wcschr(p, L'\n');
                int len = nl ? (int)(nl - p) : (int)wcslen(p);
                if (len > 0 && GetTextExtentPoint32W(hdc, p, len, &sz)) {
                    int w = sz.cx + mp_os_scale(18, dpi);
                    if (w > max_px) max_px = w;
                }
                if (!nl) break;
                p = nl + 1;
            }
            free(wt);
        }
    }

    mp_buf_free(&disp);
    SelectObject(hdc, old_font);
    ReleaseDC(sp->grid_hwnd, hdc);

    double logical = (double)max_px * 96.0 / (double)(dpi ? dpi : 96);
    logical = clamp_f64(ceil(logical), SHEET_MIN_COL_W, SHEET_AUTOFIT_MAX_W);

    sheet_push_undo(sp);
    mp_sheet_set_col_width(sh, (uint32_t)col, logical);
    sheet_notify_changed(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

static void sheet_autofit_row(MpSheetPane *sp, int32_t row) {
    if (!sp || !sp->wb || !sp->grid_hwnd) return;
    MpSheet *sh = sheet_active(sp);
    if (!sh || row < 0 || row >= MP_WB_MAX_ROWS) return;

    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    HDC hdc = GetDC(sp->grid_hwnd);
    if (!hdc) return;

    HGDIOBJ old_font = SelectObject(hdc, sp->fonts.sheet_cell);
    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    GetTextMetricsW(hdc, &tm);
    int line_h = tm.tmHeight + tm.tmExternalLeading;
    if (line_h < 12) line_h = 12;
    SelectObject(hdc, old_font);
    ReleaseDC(sp->grid_hwnd, hdc);

    MpWbEval *ev = sheet_get_eval(sp);
    MpBuf disp;
    mp_buf_init(&disp);

    int max_lines = 1;
    for (size_t i = 0; i < sh->slot_cap; i++) {
        if (sh->slots[i].key == SHEET_KEY_EMPTY || sh->slots[i].key == SHEET_KEY_TOMB) continue;
        if (sh->slots[i].row != row || !sh->slots[i].input || !sh->slots[i].input[0]) continue;

        const char *text = sh->slots[i].input;
        if (ev) {
            char addr[16];
            if (mp_format_cell_address(row, sh->slots[i].col, addr)) {
                MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
                mp_buf_clear(&disp);
                mp_val_format(&v, &disp);
                mp_val_free(&v);
                if (disp.data) text = disp.data;
            }
        }
        int lines = 1;
        for (const char *p = text; *p; p++) {
            if (*p == '\n') lines++;
        }
        if (lines > max_lines) max_lines = lines;
    }
    mp_buf_free(&disp);

    int px = max_lines * line_h + mp_os_scale(10, dpi);
    double logical = (double)px * 96.0 / (double)(dpi ? dpi : 96);
    logical = clamp_f64(ceil(logical), SHEET_MIN_ROW_H, SHEET_AUTOFIT_MAX_H);
    if (logical < SHEET_DEFAULT_ROW_H && max_lines == 1) logical = SHEET_DEFAULT_ROW_H;

    sheet_push_undo(sp);
    mp_sheet_set_row_height(sh, (uint32_t)row, logical);
    sheet_notify_changed(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

static void sheet_structural_edit(MpSheetPane *sp, MpAxis axis, bool remove, bool after) {
    if (!sp || !sp->wb) return;
    mp_sheet_pane_commit_editing(sp);
    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    MpWorkbook *work = NULL;
    int32_t first_at = 0;

    if (sp->axis_sel_active && sp->axis_sel_axis == axis && sp->axis_span_count > 0) {
        work = mp_workbook_clone(sp->wb);
        if (!work) return;
        first_at = sp->axis_spans[0].start;
        for (size_t idx = sp->axis_span_count; idx > 0; idx--) {
            SheetAxisSpan span = sp->axis_spans[idx - 1];
            int32_t pos = after ? (span.end + 1) : span.start;
            int32_t count = span.end - span.start + 1;
            if (count < 1) count = 1;
            MpWorkbook *next = mp_workbook_edit_axis(work, sh->id, axis, pos, count, remove);
            mp_workbook_free(work);
            if (!next) {
                sheet_notify_toast(sp, "Structural edit cannot exceed worksheet bounds");
                return;
            }
            work = next;
        }
    } else {
        int32_t r0, r1, c0, c1;
        sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
        int32_t pos = (axis == MP_AXIS_ROW) ? (after ? (r1 + 1) : r0) : (after ? (c1 + 1) : c0);
        int32_t count = (axis == MP_AXIS_ROW) ? (r1 - r0 + 1) : (c1 - c0 + 1);
        if (count < 1) count = 1;
        first_at = (axis == MP_AXIS_ROW) ? r0 : c0;
        work = mp_workbook_edit_axis(sp->wb, sh->id, axis, pos, count, remove);
        if (!work) {
            sheet_notify_toast(sp, "Structural edit cannot exceed worksheet bounds");
            return;
        }
    }

    sheet_push_undo(sp);
    workbook_swap_in_place(sp->wb, work);
    if (sp->axis_sel_active && sp->axis_sel_axis == axis) {
        sheet_axis_clear(sp);
        if (axis == MP_AXIS_ROW) {
            sp->anchor_row = sp->point_row = clamp_i32(first_at, 0, MP_WB_MAX_ROWS - 1);
        } else {
            sp->anchor_col = sp->point_col = clamp_i32(first_at, 0, MP_WB_MAX_COLS - 1);
        }
    }
    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

/* ============================================================================
 * Clipboard (TSV Copy/Cut & Bounded UTF-8 Validated Smart CSV/TSV Paste)
 * ============================================================================ */

static void sheet_push_tsv_field(MpBuf *out, const char *s) {
    if (!s) return;
    bool quote = false;
    for (const char *p = s; *p; p++) {
        if (*p == '\t' || *p == '\n' || *p == '\r' || *p == '"') { quote = true; break; }
    }
    if (!quote) {
        mp_buf_push_cstr(out, s);
        return;
    }
    mp_buf_push_char(out, '"');
    for (const char *p = s; *p; p++) {
        if (*p == '"') mp_buf_push_bytes(out, "\"\"", 2);
        else mp_buf_push_char(out, *p);
    }
    mp_buf_push_char(out, '"');
}

static void sheet_copy_selection(MpSheetPane *sp, bool is_cut) {
    if (!sp || !sp->wb) return;
    mp_sheet_pane_commit_editing(sp);
    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    int32_t r0, r1, c0, c1;
    sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
    int64_t nrows = (int64_t)r1 - (int64_t)r0 + 1;
    int64_t ncols = (int64_t)c1 - (int64_t)c0 + 1;
    if (nrows <= 0 || ncols <= 0 || nrows * ncols > MP_WB_MAX_EXPORTED_CELLS) {
        sheet_notify_toast(sp, "Selection too large to copy");
        return;
    }

    MpWbEval *ev = sheet_get_eval(sp);
    MpBuf tsv;
    mp_buf_init(&tsv);
    MpBuf disp;
    mp_buf_init(&disp);

    sheet_clip_cache_clear(&sp->clip_cache);
    size_t total = (size_t)(nrows * ncols);
    char **raw_cells = (char **)calloc(total, sizeof(char *));

    for (int32_t r = r0; r <= r1; r++) {
        if (r > r0) mp_buf_push_bytes(&tsv, "\r\n", 2);
        for (int32_t c = c0; c <= c1; c++) {
            if (c > c0) mp_buf_push_char(&tsv, '\t');
            const char *raw = mp_sheet_get_input(sh, r, c);
            if (!raw) raw = "";
            if (raw_cells) {
                raw_cells[(size_t)(r - r0) * (size_t)ncols + (size_t)(c - c0)] = mp_strdup(raw);
            }
            if (raw[0] != '\0' && ev) {
                char addr[16];
                if (mp_format_cell_address(r, c, addr)) {
                    MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
                    mp_buf_clear(&disp);
                    mp_val_format(&v, &disp);
                    mp_val_free(&v);
                    sheet_push_tsv_field(&tsv, disp.data ? disp.data : "");
                }
            }
        }
    }
    mp_buf_free(&disp);

    size_t wlen = 0;
    uint16_t *wtsv = mp_utf8_to_utf16(tsv.data ? tsv.data : "", tsv.len, &wlen);
    mp_buf_free(&tsv);
    if (!wtsv) {
        if (raw_cells) {
            for (size_t i = 0; i < total; i++) free(raw_cells[i]);
            free(raw_cells);
        }
        return;
    }

    if (OpenClipboard(sp->hwnd)) {
        EmptyClipboard();
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (wlen + 1) * sizeof(wchar_t));
        if (hg) {
            void *dst = GlobalLock(hg);
            if (dst) {
                memcpy(dst, wtsv, (wlen + 1) * sizeof(wchar_t));
                GlobalUnlock(hg);
                if (!SetClipboardData(CF_UNICODETEXT, hg)) {
                    GlobalFree(hg);
                }
            } else {
                GlobalFree(hg);
            }
        }
        CloseClipboard();

        if (raw_cells) {
            sp->clip_cache.valid      = true;
            sp->clip_cache.is_cut     = is_cut;
            sp->clip_cache.clip_seq   = GetClipboardSequenceNumber();
            sp->clip_cache.origin_row = r0;
            sp->clip_cache.origin_col = c0;
            sp->clip_cache.rows       = (size_t)nrows;
            sp->clip_cache.cols       = (size_t)ncols;
            sp->clip_cache.cells      = raw_cells;
            raw_cells = NULL;
        }
    }
    free(wtsv);
    if (raw_cells) {
        for (size_t i = 0; i < total; i++) free(raw_cells[i]);
        free(raw_cells);
    }

    if (is_cut) {
        sheet_clear_selection(sp);
    }
}

static bool sheet_paste_text_into_active(MpSheetPane *sp, const char *utf8, size_t len) {
    if (!sp || !sp->wb || !utf8) return false;
    MpSheet *sh = sheet_active(sp);
    if (!sh) return false;

    MpDelimitedTable tbl;
    if (!mp_parse_delimited_table(utf8, len, &tbl)) return false;
    if (tbl.row_count == 0) {
        mp_delimited_table_free(&tbl);
        return false;
    }

    size_t max_cols = 0;
    for (size_t r = 0; r < tbl.row_count; r++) {
        if (tbl.rows[r].count > max_cols) max_cols = tbl.rows[r].count;
    }
    if (max_cols == 0) {
        mp_delimited_table_free(&tbl);
        return false;
    }
    if ((int64_t)sp->anchor_row + (int64_t)tbl.row_count > MP_WB_MAX_ROWS ||
        (int64_t)sp->anchor_col + (int64_t)max_cols > MP_WB_MAX_COLS) {
        mp_delimited_table_free(&tbl);
        sheet_notify_toast(sp, "Pasted range extends beyond worksheet bounds");
        return false;
    }
    if (tbl.row_count * max_cols > MP_WB_MAX_STORED_CELLS) {
        mp_delimited_table_free(&tbl);
        sheet_notify_toast(sp, "Pasted range exceeds cell limit");
        return false;
    }

    sheet_push_undo(sp);
    for (size_t r = 0; r < tbl.row_count; r++) {
        for (size_t c = 0; c < tbl.rows[r].count; c++) {
            char addr[16];
            if (mp_format_cell_address(sp->anchor_row + (int32_t)r,
                                       sp->anchor_col + (int32_t)c, addr)) {
                const char *val = tbl.rows[r].cells[c] ? tbl.rows[r].cells[c] : "";
                mp_workbook_set_cell(sp->wb, sh->id, addr, val, NULL);
            }
        }
    }

    sp->point_row = clamp_i32(sp->anchor_row + (int32_t)tbl.row_count - 1, 0, MP_WB_MAX_ROWS - 1);
    sp->point_col = clamp_i32(sp->anchor_col + (int32_t)max_cols - 1, 0, MP_WB_MAX_COLS - 1);
    mp_delimited_table_free(&tbl);

    sheet_notify_changed(sp);
    sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
    return true;
}

static void sheet_paste_clipboard(MpSheetPane *sp) {
    if (!sp || !sp->wb) return;
    mp_sheet_pane_commit_editing(sp);
    MpSheet *sh = sheet_active(sp);
    if (!sh) return;

    /* If clipboard still holds our internal copy/cut, paste raw formulas with relative shift! */
    if (sp->clip_cache.valid && sp->clip_cache.cells &&
        GetClipboardSequenceNumber() == sp->clip_cache.clip_seq) {
        if ((int64_t)sp->anchor_row + (int64_t)sp->clip_cache.rows <= MP_WB_MAX_ROWS &&
            (int64_t)sp->anchor_col + (int64_t)sp->clip_cache.cols <= MP_WB_MAX_COLS) {
            sheet_push_undo(sp);
            MpBuf shifted;
            mp_buf_init(&shifted);
            int32_t dr = sp->anchor_row - sp->clip_cache.origin_row;
            int32_t dc = sp->anchor_col - sp->clip_cache.origin_col;
            for (size_t r = 0; r < sp->clip_cache.rows; r++) {
                for (size_t c = 0; c < sp->clip_cache.cols; c++) {
                    const char *raw = sp->clip_cache.cells[r * sp->clip_cache.cols + c];
                    if (!raw) raw = "";
                    const char *val = raw;
                    if (!sp->clip_cache.is_cut && raw[0] == '=') {
                        mp_buf_clear(&shifted);
                        if (mp_shift_formula(raw, dr, dc, &shifted)) {
                            val = shifted.data ? shifted.data : "";
                        }
                    }
                    char addr[16];
                    if (mp_format_cell_address(sp->anchor_row + (int32_t)r,
                                               sp->anchor_col + (int32_t)c, addr)) {
                        mp_workbook_set_cell(sp->wb, sh->id, addr, val, NULL);
                    }
                }
            }
            mp_buf_free(&shifted);
            sp->point_row = clamp_i32(sp->anchor_row + (int32_t)sp->clip_cache.rows - 1, 0, MP_WB_MAX_ROWS - 1);
            sp->point_col = clamp_i32(sp->anchor_col + (int32_t)sp->clip_cache.cols - 1, 0, MP_WB_MAX_COLS - 1);
            sheet_notify_changed(sp);
            sheet_sync_formula_bar(sp);
            sheet_repaint_all(sp);
            return;
        }
    }

    if (!OpenClipboard(sp->hwnd)) return;

    char  *u8 = NULL;
    size_t u8_len = 0;
    bool   utf8_ok = false;

    HANDLE h_uni = GetClipboardData(CF_UNICODETEXT);
    if (h_uni) {
        SIZE_T bytes = GlobalSize(h_uni);
        if (bytes > 0 && bytes <= SHEET_MAX_CLIP_BYTES) {
            const uint16_t *wptr = (const uint16_t *)GlobalLock(h_uni);
            if (wptr) {
                size_t max_wchars = (size_t)(bytes / sizeof(uint16_t));
                size_t wlen = 0;
                while (wlen < max_wchars && wptr[wlen] != 0) wlen++;
                u8 = mp_utf16_to_utf8(wptr, wlen, &u8_len);
                GlobalUnlock(h_uni);
                if (u8 && mp_utf8_validate((const uint8_t *)u8, u8_len)) {
                    utf8_ok = true;
                }
            }
        }
    } else {
        HANDLE h_ansi = GetClipboardData(CF_TEXT);
        if (h_ansi) {
            SIZE_T bytes = GlobalSize(h_ansi);
            if (bytes > 0 && bytes <= SHEET_MAX_CLIP_BYTES) {
                const char *aptr = (const char *)GlobalLock(h_ansi);
                if (aptr) {
                    size_t alen = 0;
                    while (alen < (size_t)bytes && aptr[alen] != '\0') alen++;
                    if (mp_utf8_validate((const uint8_t *)aptr, alen)) {
                        u8 = mp_strdup_n(aptr, alen);
                        if (u8) {
                            u8_len = alen;
                            utf8_ok = true;
                        }
                    }
                    GlobalUnlock(h_ansi);
                }
            }
        }
    }

    CloseClipboard();

    if (utf8_ok && u8) {
        sheet_paste_text_into_active(sp, u8, u8_len);
    } else if (u8) {
        sheet_notify_toast(sp, "Clipboard text is not valid UTF-8");
    }
    free(u8);
}

/* ============================================================================
 * Multi-Tab Operations (Add, Rename, Delete, Switch)
 * ============================================================================ */

static void sheet_switch_to_index(MpSheetPane *sp, size_t idx, bool allow_formula_point) {
    if (!sp || !sp->wb || idx >= sp->wb->sheet_count) return;
    MpSheet *target = sp->wb->sheets[idx];
    if (!target) return;

    bool formula_pointing = allow_formula_point && sheet_is_formula_editing(sp);
    if (!formula_pointing) {
        if (!mp_sheet_pane_commit_editing(sp)) return;
    }

    if (sp->wb->active_sheet_id && strcmp(sp->wb->active_sheet_id, target->id) == 0) {
        if (!formula_pointing && sp->grid_hwnd) SetFocus(sp->grid_hwnd);
        return;
    }

    char *dup = mp_strdup(target->id);
    if (!dup) return;
    free(sp->wb->active_sheet_id);
    sp->wb->active_sheet_id = dup;

    if (!formula_pointing) {
        sheet_axis_clear(sp);
        sp->anchor_row = 0;
        sp->anchor_col = 0;
        sp->point_row  = 0;
        sp->point_col  = 0;
        sp->scroll_row = 0;
        sp->scroll_col = 0;
        sheet_sync_formula_bar(sp);
        if (sp->grid_hwnd) SetFocus(sp->grid_hwnd);
    } else {
        /* When pointing cross-sheet, promote inline cell editing to the top formula bar
         * so the user keeps full visibility & caret control while picking cells on another tab. */
        if (!sp->edit_in_formula_bar && sp->edit_cell && sp->edit_formula) {
            DWORD s0 = 0, s1 = 0;
            SendMessageW(sp->edit_cell, EM_GETSEL, (WPARAM)&s0, (LPARAM)&s1);
            char *txt = sheet_get_edit_utf8(sp->edit_cell, NULL);
            sp->suppress_blur_commit = true;
            sp->edit_in_formula_bar = true;
            if (txt) {
                sheet_set_edit_utf8(sp, sp->edit_formula, txt);
                free(txt);
            }
            ShowWindow(sp->edit_cell, SW_HIDE);
            SetFocus(sp->edit_formula);
            SendMessageW(sp->edit_formula, EM_SETSEL, (WPARAM)s0, (LPARAM)s1);
            sp->suppress_blur_commit = false;
        } else {
            sheet_reposition_inline_edit(sp);
        }
    }

    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

static bool sheet_add_new_sheet(MpSheetPane *sp, bool start_rename) {
    if (!sp || !sp->wb) return false;
    mp_sheet_pane_commit_editing(sp);
    if (sp->wb->sheet_count >= MP_WB_MAX_SHEETS) {
        sheet_notify_toast(sp, "Workbook supports up to 128 sheets");
        return false;
    }

    char name[64];
    int num = (int)sp->wb->sheet_count + 1;
    for (;;) {
        snprintf(name, sizeof(name), "Sheet %d", num);
        if (!mp_workbook_find_sheet(sp->wb, name)) break;
        num++;
    }

    char id[64];
    int id_num = num;
    for (;;) {
        snprintf(id, sizeof(id), "sheet-%d", id_num);
        if (!mp_workbook_find_sheet_by_id(sp->wb, id)) break;
        id_num++;
    }

    sheet_push_undo(sp);
    MpSheet *ns = mp_workbook_add_sheet(sp->wb, id, name);
    if (!ns) return false;

    char *dup = mp_strdup(ns->id);
    if (dup) {
        free(sp->wb->active_sheet_id);
        sp->wb->active_sheet_id = dup;
    }
    sheet_axis_clear(sp);
    sp->anchor_row = 0;
    sp->anchor_col = 0;
    sp->point_row  = 0;
    sp->point_col  = 0;
    sp->scroll_row = 0;
    sp->scroll_col = 0;

    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);

    if (start_rename) {
        sheet_begin_tab_rename(sp, sp->wb->sheet_count - 1);
    }
    return true;
}

static bool sheet_rename_sheet_by_id(MpSheetPane *sp, const char *sheet_id, const char *raw_name) {
    if (!sp || !sp->wb || !sheet_id || !raw_name) return false;
    MpSheet *sh = mp_workbook_find_sheet_by_id(sp->wb, sheet_id);
    if (!sh) return false;

    /* Trim leading/trailing ASCII spaces */
    while (*raw_name == ' ' || *raw_name == '\t') raw_name++;
    size_t len = strlen(raw_name);
    while (len > 0 && (raw_name[len - 1] == ' ' || raw_name[len - 1] == '\t')) len--;

    if (len == 0 || len > 100) {
        sheet_notify_toast(sp, "Worksheet name must be 1 to 100 characters");
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (raw_name[i] == '\r' || raw_name[i] == '\n') {
            sheet_notify_toast(sp, "Worksheet name cannot contain line breaks");
            return false;
        }
    }
    char clean[104];
    memcpy(clean, raw_name, len);
    clean[len] = '\0';

    if (strcmp(sh->name, clean) == 0) return true;

    for (size_t i = 0; i < sp->wb->sheet_count; i++) {
        if (sp->wb->sheets[i] != sh &&
            mp_ascii_casecmp(sp->wb->sheets[i]->name, clean) == 0) {
            sheet_notify_toast(sp, "A worksheet with that name already exists");
            return false;
        }
    }

    sheet_push_undo(sp);
    char *old_name = mp_strdup(sh->name);
    char *new_name = mp_strdup(clean);
    if (!old_name || !new_name) {
        free(old_name);
        free(new_name);
        return false;
    }
    free(sh->name);
    sh->name = new_name;

    /* Rewrite cross-sheet references across all sheets in the workbook */
    MpBuf rewritten;
    mp_buf_init(&rewritten);
    for (size_t si = 0; si < sp->wb->sheet_count; si++) {
        MpSheet *ws = sp->wb->sheets[si];
        for (size_t j = 0; j < ws->slot_cap; j++) {
            if (ws->slots[j].key == SHEET_KEY_EMPTY || ws->slots[j].key == SHEET_KEY_TOMB) continue;
            if (!ws->slots[j].input || ws->slots[j].input[0] != '=') continue;
            mp_buf_clear(&rewritten);
            if (mp_rename_sheet_references(ws->slots[j].input, old_name, new_name, &rewritten)) {
                const char *ns = rewritten.data ? rewritten.data : "";
                if (strcmp(ns, ws->slots[j].input) != 0) {
                    char addr[16];
                    if (mp_format_cell_address(ws->slots[j].row, ws->slots[j].col, addr)) {
                        mp_workbook_set_cell(sp->wb, ws->id, addr, ns, NULL);
                    }
                }
            }
        }
    }
    mp_buf_free(&rewritten);
    free(old_name);

    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_repaint_all(sp);
    return true;
}

static bool sheet_delete_sheet_at(MpSheetPane *sp, size_t idx) {
    if (!sp || !sp->wb || sp->wb->sheet_count <= 1 || idx >= sp->wb->sheet_count) return false;
    mp_sheet_pane_commit_editing(sp);

    const char *del_id = sp->wb->sheets[idx]->id;
    MpWorkbook *next = (MpWorkbook *)calloc(1, sizeof(MpWorkbook));
    if (!next) return false;
    next->version = sp->wb->version;

    for (size_t i = 0; i < sp->wb->sheet_count; i++) {
        if (i == idx) continue;
        const MpSheet *src = sp->wb->sheets[i];
        MpSheet *dst = mp_workbook_add_sheet(next, src->id, src->name);
        if (!dst) { mp_workbook_free(next); return false; }
        dst->has_default_col_width  = src->has_default_col_width;
        dst->default_col_width      = src->default_col_width;
        dst->has_default_row_height = src->has_default_row_height;
        dst->default_row_height     = src->default_row_height;
        for (size_t j = 0; j < src->slot_cap; j++) {
            if (src->slots[j].key == SHEET_KEY_EMPTY || src->slots[j].key == SHEET_KEY_TOMB) continue;
            if (!src->slots[j].input) continue;
            char addr[16];
            if (mp_format_cell_address(src->slots[j].row, src->slots[j].col, addr)) {
                mp_workbook_set_cell(next, dst->id, addr, src->slots[j].input, NULL);
            }
        }
        for (size_t j = 0; j < src->col_width_count; j++) {
            mp_sheet_set_col_width(dst, src->col_widths[j].index, src->col_widths[j].size);
        }
        for (size_t j = 0; j < src->row_height_count; j++) {
            mp_sheet_set_row_height(dst, src->row_heights[j].index, src->row_heights[j].size);
        }
    }

    const char *next_active = sp->wb->active_sheet_id;
    if (!next_active || strcmp(next_active, del_id) == 0 ||
        !mp_workbook_find_sheet_by_id(next, next_active)) {
        size_t pick = (idx > 0) ? (idx - 1) : 0;
        if (pick >= next->sheet_count) pick = 0;
        next_active = next->sheets[pick]->id;
    }
    next->active_sheet_id = mp_strdup(next_active);
    if (!next->active_sheet_id) { mp_workbook_free(next); return false; }

    for (size_t i = 0; i < sp->wb->linked_count; i++) {
        const MpLinkedCell *lc = &sp->wb->linked_cells[i];
        const char *addr = (lc->sheet_id && strcmp(lc->sheet_id, del_id) == 0) ? NULL : lc->address;
        mp_workbook_set_linked_cell(next, lc->id, lc->sheet_id, addr, addr ? lc->last_text : "#REF!");
    }

    sheet_push_undo(sp);
    workbook_swap_in_place(sp->wb, next);
    sheet_axis_clear(sp);
    sp->anchor_row = 0;
    sp->anchor_col = 0;
    sp->point_row  = 0;
    sp->point_col  = 0;
    sp->scroll_row = 0;
    sp->scroll_col = 0;

    sheet_notify_changed(sp);
    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
    return true;
}

static void sheet_begin_tab_rename(MpSheetPane *sp, size_t tab_index) {
    if (!sp || !sp->wb || !sp->edit_tab_rename || tab_index >= sp->wb->sheet_count) return;
    if (!mp_sheet_pane_commit_editing(sp)) return;

    MpSheet *sh = sp->wb->sheets[tab_index];
    if (!sh) return;

    sheet_layout(sp);
    if (tab_index >= sp->tab_rect_count) return;

    RECT tr = sp->tab_rects[tab_index];
    /* Clamp inside visible tab clip region */
    int max_r = sp->tabs_overflow ? (sp->rc_tab_left.left - 2) : (sp->rc_tab_bar.right - 6);
    if (tr.left < sp->rc_tabs_clip.left) tr.left = sp->rc_tabs_clip.left;
    if (tr.right > max_r) tr.right = max_r;
    if (tr.right - tr.left < 48) tr.right = tr.left + 48;
    if (tr.right > max_r) tr.right = max_r;

    snprintf(sp->rename_sheet_id, sizeof(sp->rename_sheet_id), "%s", sh->id);
    sp->renaming_tab = true;
    sheet_set_edit_utf8(sp, sp->edit_tab_rename, sh->name);
    MoveWindow(sp->edit_tab_rename, tr.left + 2, tr.top + 3,
               (tr.right - tr.left) - 4, (tr.bottom - tr.top) - 6, TRUE);
    ShowWindow(sp->edit_tab_rename, SW_SHOW);
    SetFocus(sp->edit_tab_rename);
    SendMessageW(sp->edit_tab_rename, EM_SETSEL, 0, -1);
    InvalidateRect(sp->hwnd, &sp->rc_tab_bar, FALSE);
}

static void sheet_finish_tab_rename(MpSheetPane *sp, bool apply, bool focus_grid) {
    if (!sp || !sp->renaming_tab) return;
    sp->renaming_tab = false;
    char sid[132];
    snprintf(sid, sizeof(sid), "%s", sp->rename_sheet_id);
    char *txt = sheet_get_edit_utf8(sp->edit_tab_rename, NULL);
    if (sp->edit_tab_rename) ShowWindow(sp->edit_tab_rename, SW_HIDE);

    if (apply && txt) {
        sheet_rename_sheet_by_id(sp, sid, txt);
    }
    free(txt);
    if (focus_grid && sp->grid_hwnd) SetFocus(sp->grid_hwnd);
    sheet_layout(sp);
    sheet_repaint_all(sp);
}

/* ============================================================================
 * Outer Pane Layout (Formula Row, Grid, Tab Bar, Selection Info, Insert Button)
 * ============================================================================ */

static COLORREF sheet_blend_rgb(COLORREF a, COLORREF b, int num, int den) {
    int r  = (GetRValue(a) * num + GetRValue(b) * (den - num)) / den;
    int g  = (GetGValue(a) * num + GetGValue(b) * (den - num)) / den;
    int bl = (GetBValue(a) * num + GetBValue(b) * (den - num)) / den;
    return RGB(r, g, bl);
}

static void sheet_update_selection_info(MpSheetPane *sp) {
    if (!sp) return;
    if (!sp->sel_info_dirty && sp->sel_info_text[0] != '\0') return;
    sp->sel_info_dirty = false;

    if (sp->editing && sp->point_active) {
        char eaddr[16], pref[36];
        mp_format_cell_address(sp->edit_row, sp->edit_col, eaddr);
        int32_t pr0 = sp->point_base_row < sp->point_cur_row ? sp->point_base_row : sp->point_cur_row;
        int32_t pr1 = sp->point_base_row > sp->point_cur_row ? sp->point_base_row : sp->point_cur_row;
        int32_t pc0 = sp->point_base_col < sp->point_cur_col ? sp->point_base_col : sp->point_cur_col;
        int32_t pc1 = sp->point_base_col > sp->point_cur_col ? sp->point_base_col : sp->point_cur_col;
        if (pr0 == pr1 && pc0 == pc1) {
            mp_format_cell_address(pr0, pc0, pref);
        } else {
            char a0[16], a1[16];
            mp_format_cell_address(pr0, pc0, a0);
            mp_format_cell_address(pr1, pc1, a1);
            snprintf(pref, sizeof(pref), "%s:%s", a0, a1);
        }
        snprintf(sp->sel_info_text, sizeof(sp->sel_info_text),
                 "Point: %s \xC2\xB7 Editing %s \xC2\xB7 F4 locks reference", pref, eaddr);
        return;
    }

    int32_t r0, r1, c0, c1;
    sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
    bool is_multi = sp->axis_sel_active || (r0 != r1 || c0 != c1);
    const MpSheet *sh = sheet_active(sp);

    if (is_multi && sh) {
        MpWbEval *ev = sheet_get_eval(sp);
        size_t total_count = 0;
        size_t numeric_count = 0;
        double sum = 0.0;

        for (size_t i = 0; i < sh->slot_cap; i++) {
            const MpCellSlot *sl = &sh->slots[i];
            if (sl->key == SHEET_KEY_EMPTY || sl->key == SHEET_KEY_TOMB) continue;
            if (!sl->input || sl->input[0] == '\0') continue;
            if (!sheet_is_cell_selected(sp, sl->row, sl->col)) continue;
            total_count++;
            if (ev) {
                char addr[16];
                if (mp_format_cell_address(sl->row, sl->col, addr)) {
                    MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
                    if (v.type == MP_VAL_NUMBER) {
                        sum += v.u.num;
                        numeric_count++;
                    }
                    mp_val_free(&v);
                }
            }
        }

        if (numeric_count >= 2) {
            double avg = sum / (double)numeric_count;
            char s_sum[48], s_avg[48];
            if (!mp_format_number(sum, s_sum, sizeof(s_sum))) snprintf(s_sum, sizeof(s_sum), "0");
            if (!mp_format_number(avg, s_avg, sizeof(s_avg))) snprintf(s_avg, sizeof(s_avg), "0");
            snprintf(sp->sel_info_text, sizeof(sp->sel_info_text),
                     "Sum: %s \xC2\xB7 Avg: %s \xC2\xB7 Count: %u",
                     s_sum, s_avg, (unsigned)numeric_count);
            return;
        }

        char desc[48];
        if (sp->axis_sel_active) {
            int64_t ac = sheet_axis_count(sp);
            snprintf(desc, sizeof(desc), "%lld %s", (long long)ac,
                     sp->axis_sel_axis == MP_AXIS_ROW ? (ac == 1 ? "row" : "rows")
                                                      : (ac == 1 ? "column" : "columns"));
        } else {
            char a0[16], a1[16];
            mp_format_cell_address(r0, c0, a0);
            mp_format_cell_address(r1, c1, a1);
            snprintf(desc, sizeof(desc), "%s:%s", a0, a1);
        }
        if (numeric_count == 1) {
            char s_sum[48];
            if (!mp_format_number(sum, s_sum, sizeof(s_sum))) snprintf(s_sum, sizeof(s_sum), "0");
            snprintf(sp->sel_info_text, sizeof(sp->sel_info_text),
                     "%s \xC2\xB7 Count: %u \xC2\xB7 Sum: %s",
                     desc, (unsigned)total_count, s_sum);
        } else {
            snprintf(sp->sel_info_text, sizeof(sp->sel_info_text),
                     "%s \xC2\xB7 Count: %u", desc, (unsigned)total_count);
        }
        return;
    }

    snprintf(sp->sel_info_text, sizeof(sp->sel_info_text),
             "F2 to edit \xC2\xB7 Right-click headers to insert/delete");
}

static void sheet_layout(MpSheetPane *sp) {
    if (!sp || !sp->hwnd) return;
    RECT rc;
    GetClientRect(sp->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    UINT dpi = mp_os_get_dpi(sp->hwnd);

    SetRectEmpty(&sp->rc_formula_bar);
    SetRectEmpty(&sp->rc_badge);
    SetRectEmpty(&sp->rc_fx);
    SetRectEmpty(&sp->rc_formula_box);
    SetRectEmpty(&sp->rc_grid);
    SetRectEmpty(&sp->rc_tab_bar);
    SetRectEmpty(&sp->rc_tabs_clip);
    SetRectEmpty(&sp->rc_tab_add);
    SetRectEmpty(&sp->rc_tab_left);
    SetRectEmpty(&sp->rc_tab_right);
    SetRectEmpty(&sp->rc_selection_info);
    SetRectEmpty(&sp->rc_insert_btn);
    sp->tab_rect_count = 0;
    sp->tabs_overflow = false;

    if (w <= 4 || h <= 4) return;

    bool compact = (h < mp_os_scale(220, dpi));
    sp->is_compact = compact;

    int pad_top = mp_os_scale(compact ? 2 : 8, dpi);
    int pad_x   = mp_os_scale(compact ? 6 : 8, dpi);
    int frow_pb = mp_os_scale(compact ? 2 : 8, dpi);
    int gap     = mp_os_scale(5, dpi);

    HFONT ff = sp->formula_font ? sp->formula_font : sp->fonts.sheet_cell;
    int font_h = mp_os_scale(15, dpi);
    if (ff) {
        HDC hdc_m = GetDC(sp->hwnd);
        if (hdc_m) {
            HGDIOBJ of = SelectObject(hdc_m, ff);
            TEXTMETRICW tm;
            memset(&tm, 0, sizeof(tm));
            if (GetTextMetricsW(hdc_m, &tm) && tm.tmHeight > 0) font_h = tm.tmHeight;
            SelectObject(hdc_m, of);
            ReleaseDC(sp->hwnd, hdc_m);
        }
    }

    int ctrl_h;
    int fbar_bottom;
    if (compact) {
        fbar_bottom = mp_os_scale(26, dpi);
        ctrl_h = fbar_bottom - pad_top - frow_pb;
        if (ctrl_h < 14) ctrl_h = 14;
    } else {
        ctrl_h = mp_os_scale(26, dpi);
        if (ctrl_h < font_h + mp_os_scale(4, dpi)) ctrl_h = font_h + mp_os_scale(4, dpi);
        fbar_bottom = pad_top + ctrl_h + frow_pb;
    }

    int tab_h  = mp_os_scale(compact ? 22 : 32, dpi);
    int info_h = mp_os_scale(compact ? 18 : 23, dpi);
    int ins_h  = mp_os_scale(compact ? 22 : 29, dpi);
    int ins_mt = mp_os_scale(compact ? 2 : 5, dpi);
    int ins_mb = mp_os_scale(compact ? 2 : 7, dpi);
    int ins_mx = mp_os_scale(compact ? 6 : 8, dpi);

    /* Ensure the grid ALWAYS retains >= col_hdr_h + 1 full data row even at 130dp compact height */
    int col_hdr_h = sheet_col_header_h(sp, dpi);
    int row_h = sheet_get_row_height_px(sheet_active(sp), sp->scroll_row, dpi);
    int min_grid_h = col_hdr_h + row_h;
    int chrome_h = fbar_bottom + tab_h + info_h + ins_mt + ins_h + ins_mb;
    if (chrome_h + min_grid_h > h) {
        int excess = (chrome_h + min_grid_h) - h;
        while (excess > 0 && tab_h  > mp_os_scale(18, dpi)) { tab_h--;  excess--; }
        while (excess > 0 && ins_h  > mp_os_scale(18, dpi)) { ins_h--;  excess--; }
        while (excess > 0 && info_h > mp_os_scale(14, dpi)) { info_h--; excess--; }
        while (excess > 0 && fbar_bottom > mp_os_scale(22, dpi)) {
            fbar_bottom--;
            if (ctrl_h > 14) ctrl_h--;
            excess--;
        }
        while (excess > 0 && ins_mb > 1)  { ins_mb--;  excess--; }
        while (excess > 0 && ins_mt > 1)  { ins_mt--;  excess--; }
        while (excess > 0 && pad_top > 1) { pad_top--; fbar_bottom--; excess--; }
        while (excess > 0 && info_h > 0)  { info_h--;  excess--; }
    }

    int ins_bot  = h - ins_mb;
    int ins_top  = ins_bot - ins_h;
    int info_bot = ins_top - ins_mt;
    int info_top = info_bot - info_h;
    int tab_bot  = info_top;
    int tab_top  = tab_bot - tab_h;

    if (tab_top < fbar_bottom) {
        tab_top = fbar_bottom;
    }

    SetRect(&sp->rc_formula_bar,    1, 1, w - 1, fbar_bottom);
    SetRect(&sp->rc_grid,           1, fbar_bottom, w - 1, tab_top);
    SetRect(&sp->rc_tab_bar,        1, tab_top, w - 1, tab_bot);
    SetRect(&sp->rc_selection_info, 1, info_top, w - 1, info_bot);
    if (ins_bot > ins_top + 8 && w - ins_mx > ins_mx + 16) {
        SetRect(&sp->rc_insert_btn, ins_mx, ins_top, w - ins_mx, ins_bot);
    }

    if (sp->rc_grid.right < sp->rc_grid.left) sp->rc_grid.right = sp->rc_grid.left;
    if (sp->rc_grid.bottom < sp->rc_grid.top) sp->rc_grid.bottom = sp->rc_grid.top;

    /* Formula row controls: [D5 badge (48dp)] [fx] [FULL-WIDTH Formula EDIT] */
    int fy0 = pad_top;
    int fy1 = pad_top + ctrl_h;
    int badge_w = mp_os_scale(48, dpi);
    if (w < mp_os_scale(180, dpi)) badge_w = mp_os_scale(36, dpi);
    int fx_w = mp_os_scale(16, dpi);

    int x = pad_x + 1;
    SetRect(&sp->rc_badge, x, fy0, x + badge_w, fy1);
    x += badge_w + gap;

    SetRect(&sp->rc_fx, x, fy0, x + fx_w, fy1);
    x += fx_w + mp_os_scale(3, dpi);

    int fbox_right = w - pad_x - 1;
    if (fbox_right < x + 20) fbox_right = x + 20;
    if (fbox_right > w - 2) fbox_right = w - 2;
    SetRect(&sp->rc_formula_box, x, fy0, fbox_right, fy1);

    if (sp->edit_formula) {
        int inset_x = mp_os_scale(7, dpi);
        int box_h = sp->rc_formula_box.bottom - sp->rc_formula_box.top;
        int eh = (font_h <= box_h - 2) ? font_h : (box_h - 2);
        if (eh < 10) eh = 10;
        int inset_y = (box_h - eh) / 2;
        if (inset_y < 1) inset_y = 1;
        int ew = (sp->rc_formula_box.right - sp->rc_formula_box.left) - inset_x * 2;
        if (ew < 10) ew = 10;
        MoveWindow(sp->edit_formula, sp->rc_formula_box.left + inset_x,
                   sp->rc_formula_box.top + inset_y, ew, eh, TRUE);
    }

    if (sp->grid_hwnd) {
        MoveWindow(sp->grid_hwnd, sp->rc_grid.left, sp->rc_grid.top,
                   sp->rc_grid.right - sp->rc_grid.left,
                   sp->rc_grid.bottom - sp->rc_grid.top, TRUE);
        sheet_update_scrollbars(sp);
    }

    /* Bottom sheet tab bar: [Tabs...][+] immediately adjacent, or [Tabs...][<][>][+] on overflow */
    int tb_h = sp->rc_tab_bar.bottom - sp->rc_tab_bar.top;
    int tbtn_h = mp_os_scale(compact ? 22 : 26, dpi);
    if (tbtn_h > tb_h - 2) tbtn_h = tb_h - 2;
    if (tbtn_h < 12) tbtn_h = 12;
    int ty0 = sp->rc_tab_bar.top + (tb_h - tbtn_h) / 2;
    int ty1 = ty0 + tbtn_h;

    int add_w = mp_os_scale(compact ? 24 : 27, dpi);
    int add_h = mp_os_scale(compact ? 22 : 25, dpi);
    if (add_h > tb_h - 2) add_h = tb_h - 2;
    if (add_h < 12) add_h = 12;
    int ay0 = sp->rc_tab_bar.top + (tb_h - add_h) / 2;
    int ay1 = ay0 + add_h;
    int nav_w = mp_os_scale(18, dpi);

    /* Measure all tab widths */
    int widths[MP_WB_MAX_SHEETS];
    size_t scount = (sp->wb && sp->wb->sheet_count <= MP_WB_MAX_SHEETS) ? sp->wb->sheet_count : 0;
    int total_w = 0;
    int tab_gap = mp_os_scale(1, dpi);
    int min_tw  = mp_os_scale(48, dpi);
    int max_tw  = mp_os_scale(132, dpi);

    HDC hdc = GetDC(sp->hwnd);
    HGDIOBJ old_f = hdc ? SelectObject(hdc, sp->fonts.ui_small) : NULL;
    for (size_t i = 0; i < scount; i++) {
        const char *nm = sp->wb->sheets[i]->name ? sp->wb->sheets[i]->name : "Sheet";
        int tw = min_tw;
        if (hdc) {
            wchar_t *wn = sheet_utf8_to_wide(nm);
            if (wn) {
                SIZE sz = { 0, 0 };
                GetTextExtentPoint32W(hdc, wn, (int)wcslen(wn), &sz);
                tw = sz.cx + mp_os_scale(20, dpi);
                free(wn);
            }
        }
        if (tw < min_tw) tw = min_tw;
        if (tw > max_tw) tw = max_tw;
        widths[i] = tw;
        total_w += tw + (i > 0 ? tab_gap : 0);
    }
    if (hdc) {
        SelectObject(hdc, old_f);
        ReleaseDC(sp->hwnd, hdc);
    }

    sp->tab_total_w = total_w;
    int tabs_left = mp_os_scale(5, dpi) + 1;
    int right_lim = w - mp_os_scale(5, dpi) - 1;
    int add_gap   = mp_os_scale(2, dpi);
    int avail_plain = right_lim - add_w - add_gap - tabs_left;

    if (total_w > avail_plain && scount > 1 && avail_plain > nav_w * 2 + 24) {
        sp->tabs_overflow = true;
        SetRect(&sp->rc_tab_add, right_lim - add_w, ay0, right_lim, ay1);
        int rx = sp->rc_tab_add.left - mp_os_scale(3, dpi);
        SetRect(&sp->rc_tab_right, rx - nav_w, ay0, rx, ay1);
        rx -= nav_w + mp_os_scale(2, dpi);
        SetRect(&sp->rc_tab_left, rx - nav_w, ay0, rx, ay1);
        SetRect(&sp->rc_tabs_clip, tabs_left, sp->rc_tab_bar.top,
                sp->rc_tab_left.left - mp_os_scale(3, dpi), sp->rc_tab_bar.bottom);
    } else {
        sp->tabs_overflow = false;
        sp->tab_scroll_x = 0;
        int add_x = tabs_left + total_w + add_gap;
        if (add_x + add_w > right_lim) add_x = right_lim - add_w;
        if (add_x < tabs_left) add_x = tabs_left;
        SetRect(&sp->rc_tab_add, add_x, ay0, add_x + add_w, ay1);
        SetRect(&sp->rc_tabs_clip, tabs_left, sp->rc_tab_bar.top,
                sp->rc_tab_add.left, sp->rc_tab_bar.bottom);
    }

    int clip_w = sp->rc_tabs_clip.right - sp->rc_tabs_clip.left;
    if (clip_w < 0) clip_w = 0;
    int max_scroll = total_w - clip_w;
    if (max_scroll < 0) max_scroll = 0;
    if (sp->tab_scroll_x > max_scroll) sp->tab_scroll_x = max_scroll;
    if (sp->tab_scroll_x < 0) sp->tab_scroll_x = 0;

    /* Ensure active tab is scrolled into view */
    const MpSheet *active = sheet_active(sp);
    if (sp->tabs_overflow && active) {
        int cur_x = 0;
        for (size_t i = 0; i < scount; i++) {
            if (sp->wb->sheets[i] == active) {
                if (cur_x < sp->tab_scroll_x) sp->tab_scroll_x = cur_x;
                else if (cur_x + widths[i] > sp->tab_scroll_x + clip_w) {
                    sp->tab_scroll_x = cur_x + widths[i] - clip_w;
                }
                break;
            }
            cur_x += widths[i] + tab_gap;
        }
        if (sp->tab_scroll_x > max_scroll) sp->tab_scroll_x = max_scroll;
        if (sp->tab_scroll_x < 0) sp->tab_scroll_x = 0;
    }

    int tx = tabs_left - sp->tab_scroll_x;
    sp->tab_rect_count = scount;
    for (size_t i = 0; i < scount; i++) {
        SetRect(&sp->tab_rects[i], tx, ty0, tx + widths[i], ty1);
        tx += widths[i] + tab_gap;
    }

    sheet_reposition_inline_edit(sp);
}

static void sheet_repaint_all(MpSheetPane *sp) {
    if (!sp) return;
    sp->sel_info_dirty = true;
    if (sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
    if (sp->grid_hwnd) InvalidateRect(sp->grid_hwnd, NULL, FALSE);
}

/* ============================================================================
 * Grid Hit Testing & Painting (Zero Per-Cell HWNDs, Zero Offscreen Allocation)
 * ============================================================================ */

static GridHit sheet_grid_hit_test(const MpSheetPane *sp, POINT pt) {
    GridHit h = { GRID_HIT_NONE, 0, 0 };
    if (!sp || !sp->grid_hwnd) return h;

    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    int w = rc.right - rc.left;
    int h_px = rc.bottom - rc.top;
    if (w <= 0 || h_px <= 0) return h;

    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    const MpSheet *sh = sheet_active(sp);
    int rh_w = sheet_row_header_w(sp, dpi);
    int ch_h = sheet_col_header_h(sp, dpi);
    int edge_tol = mp_os_scale(4, dpi);

    /* Left-of-A seam (corner right edge / col 0 start) -> resize sheet-wide default col width */
    if (pt.y < ch_h && sp->scroll_col == 0 && abs(pt.x - rh_w) <= edge_tol) {
        h.kind = GRID_HIT_DEFAULT_COL_RESIZE;
        h.col = 0;
        return h;
    }
    /* Above-1 seam (corner bottom edge / row 0 start) -> resize sheet-wide default row height */
    if (pt.x < rh_w && sp->scroll_row == 0 && abs(pt.y - ch_h) <= edge_tol) {
        h.kind = GRID_HIT_DEFAULT_ROW_RESIZE;
        h.row = 0;
        return h;
    }

    if (pt.x < rh_w && pt.y < ch_h) {
        h.kind = GRID_HIT_CORNER;
        return h;
    }

    if (pt.y < ch_h) {
        int x = rh_w;
        for (int32_t c = sp->scroll_col; x < w && c < MP_WB_MAX_COLS; c++) {
            int cw = sheet_get_col_width_px(sh, c, dpi);
            int right = x + cw;
            if (abs(pt.x - right) <= edge_tol) {
                h.kind = GRID_HIT_COL_RESIZE;
                h.col = c;
                return h;
            }
            if (pt.x >= x && pt.x < right) {
                h.kind = GRID_HIT_COL_HEADER;
                h.col = c;
                return h;
            }
            x = right;
        }
        return h;
    }

    if (pt.x < rh_w) {
        int y = ch_h;
        for (int32_t r = sp->scroll_row; y < h_px && r < MP_WB_MAX_ROWS; r++) {
            int rh = sheet_get_row_height_px(sh, r, dpi);
            int bot = y + rh;
            if (abs(pt.y - bot) <= edge_tol) {
                h.kind = GRID_HIT_ROW_RESIZE;
                h.row = r;
                return h;
            }
            if (pt.y >= y && pt.y < bot) {
                h.kind = GRID_HIT_ROW_HEADER;
                h.row = r;
                return h;
            }
            y = bot;
        }
        return h;
    }

    int32_t found_col = sp->scroll_col;
    int x = rh_w;
    for (int32_t c = sp->scroll_col; x < w && c < MP_WB_MAX_COLS; c++) {
        int cw = sheet_get_col_width_px(sh, c, dpi);
        found_col = c;
        if (pt.x < x + cw) break;
        x += cw;
    }

    int32_t found_row = sp->scroll_row;
    int y = ch_h;
    for (int32_t r = sp->scroll_row; y < h_px && r < MP_WB_MAX_ROWS; r++) {
        int rh = sheet_get_row_height_px(sh, r, dpi);
        found_row = r;
        if (pt.y < y + rh) break;
        y += rh;
    }

    h.kind = GRID_HIT_CELL;
    h.row = found_row;
    h.col = found_col;
    return h;
}

static void draw_thick_border(HDC hdc, const RECT *rc, int thick, COLORREF color) {
    RECT top = { rc->left, rc->top, rc->right, rc->top + thick };
    RECT bot = { rc->left, rc->bottom - thick, rc->right, rc->bottom };
    RECT lft = { rc->left, rc->top, rc->left + thick, rc->bottom };
    RECT rgt = { rc->right - thick, rc->top, rc->right, rc->bottom };
    mp_fill_rect(hdc, &top, color);
    mp_fill_rect(hdc, &bot, color);
    mp_fill_rect(hdc, &lft, color);
    mp_fill_rect(hdc, &rgt, color);
}

static void draw_linked_corner(HDC hdc, const RECT *cell_rc, int sz, COLORREF color) {
    POINT pts[3];
    pts[0].x = cell_rc->right - 1 - sz;
    pts[0].y = cell_rc->top;
    pts[1].x = cell_rc->right - 1;
    pts[1].y = cell_rc->top;
    pts[2].x = cell_rc->right - 1;
    pts[2].y = cell_rc->top + sz;

    HBRUSH br = CreateSolidBrush(color);
    HPEN   pn = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ old_b = SelectObject(hdc, br);
    HGDIOBJ old_p = SelectObject(hdc, pn);
    Polygon(hdc, pts, 3);
    SelectObject(hdc, old_p);
    SelectObject(hdc, old_b);
    DeleteObject(pn);
    DeleteObject(br);
}

static void sheet_grid_paint(MpSheetPane *sp) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(sp->grid_hwnd, &ps);
    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(sp->grid_hwnd, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, sp->pal.bg);
    SetBkMode(mem, TRANSPARENT);

    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    const MpSheet *sh = sheet_active(sp);
    int rh_w = sheet_row_header_w(sp, dpi);
    int ch_h = sheet_col_header_h(sp, dpi);
    int pad_x = mp_os_scale(5, dpi);
    int corner_sz = mp_os_scale(5, dpi);

    int32_t sel_r0, sel_r1, sel_c0, sel_c1;
    sheet_sel_bounds(sp, &sel_r0, &sel_r1, &sel_c0, &sel_c1);
    bool multi_sel = sp->axis_sel_active || (sel_r0 != sel_r1 || sel_c0 != sel_c1);

    /* Formula pointing reference highlight bounds (if pointing on current sheet) */
    bool show_ref_hl = sp->editing && sp->point_active && sh &&
                       strcmp(sh->id, sp->point_sheet_id) == 0;
    int32_t ref_r0 = sp->point_base_row < sp->point_cur_row ? sp->point_base_row : sp->point_cur_row;
    int32_t ref_r1 = sp->point_base_row > sp->point_cur_row ? sp->point_base_row : sp->point_cur_row;
    int32_t ref_c0 = sp->point_base_col < sp->point_cur_col ? sp->point_base_col : sp->point_cur_col;
    int32_t ref_c1 = sp->point_base_col > sp->point_cur_col ? sp->point_base_col : sp->point_cur_col;

    MpWbEval *ev = sheet_get_eval(sp);
    MpBuf disp;
    mp_buf_init(&disp);

    /* Determine visible column spans (bounded to viewport) */
    int32_t vis_cols_start = sp->scroll_col;
    int col_x[256];
    int col_w[256];
    int32_t vis_col_cnt = 0;
    {
        int x = rh_w;
        for (int32_t c = vis_cols_start; x < w && c < MP_WB_MAX_COLS && vis_col_cnt < 256; c++) {
            int cw = sheet_get_col_width_px(sh, c, dpi);
            col_x[vis_col_cnt] = x;
            col_w[vis_col_cnt] = cw;
            vis_col_cnt++;
            x += cw;
        }
    }

    /* 1. Paint visible data rows & cells */
    HGDIOBJ old_font = SelectObject(mem, sp->fonts.sheet_cell);
    int cell_line_h = mp_os_scale(14, dpi);
    {
        TEXTMETRICW ctm;
        memset(&ctm, 0, sizeof(ctm));
        if (GetTextMetricsW(mem, &ctm) && ctm.tmHeight > 0) {
            cell_line_h = ctm.tmHeight + ctm.tmExternalLeading;
        }
    }
    RECT active_cell_rc;
    bool active_cell_visible = false;
    RECT origin_cell_rc;
    bool origin_cell_visible = false;
    RECT ref_hl_rc;
    bool ref_hl_visible = false;
    SetRectEmpty(&active_cell_rc);
    SetRectEmpty(&origin_cell_rc);
    SetRectEmpty(&ref_hl_rc);

    int y = ch_h;
    for (int32_t r = sp->scroll_row; y < h && r < MP_WB_MAX_ROWS; r++) {
        int rh = sheet_get_row_height_px(sh, r, dpi);
        bool row_sel = sp->axis_sel_active
                       ? (sp->axis_sel_axis == MP_AXIS_ROW && sheet_axis_contains(sp, MP_AXIS_ROW, r))
                       : (r >= sel_r0 && r <= sel_r1);

        /* Row header */
        RECT rhr = { 0, y, rh_w, y + rh };
        mp_fill_rect(mem, &rhr, row_sel ? sp->pal.selected : sp->pal.chrome);
        RECT rh_bot = { 0, y + rh - 1, rh_w, y + rh };
        mp_fill_rect(mem, &rh_bot, sp->pal.line);
        RECT rh_rgt = { rh_w - 1, y, rh_w, y + rh };
        mp_fill_rect(mem, &rh_rgt, sp->pal.line);

        wchar_t rnum[16];
        swprintf(rnum, 16, L"%d", (int)(r + 1));
        SelectObject(mem, sp->fonts.ui_tiny ? sp->fonts.ui_tiny : sp->fonts.sheet_cell);
        SetTextColor(mem, row_sel ? sp->pal.accent : sp->pal.muted);
        RECT rht = { 2, y, rh_w - 2, y + rh };
        DrawTextW(mem, rnum, -1, &rht, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        /* Data cells in this row */
        SelectObject(mem, sp->fonts.sheet_cell);
        for (int32_t ci = 0; ci < vis_col_cnt; ci++) {
            int32_t c = vis_cols_start + ci;
            RECT cr = { col_x[ci], y, col_x[ci] + col_w[ci], y + rh };
            bool is_anchor = (r == sp->anchor_row && c == sp->anchor_col);
            bool in_sel = sheet_is_cell_selected(sp, r, c);
            bool in_ref = show_ref_hl && (r >= ref_r0 && r <= ref_r1 && c >= ref_c0 && c <= ref_c1);

            if (in_ref) {
                mp_fill_rect(mem, &cr, sp->pal.selected);
                if (!ref_hl_visible) {
                    ref_hl_rc = cr;
                    ref_hl_visible = true;
                } else {
                    if (cr.left < ref_hl_rc.left) ref_hl_rc.left = cr.left;
                    if (cr.top < ref_hl_rc.top) ref_hl_rc.top = cr.top;
                    if (cr.right > ref_hl_rc.right) ref_hl_rc.right = cr.right;
                    if (cr.bottom > ref_hl_rc.bottom) ref_hl_rc.bottom = cr.bottom;
                }
            } else if (in_sel && multi_sel && !is_anchor) {
                mp_fill_rect(mem, &cr, sp->pal.accent_soft);
            }

            /* Cell gridlines */
            RECT gl_r = { cr.right - 1, cr.top, cr.right, cr.bottom };
            RECT gl_b = { cr.left, cr.bottom - 1, cr.right, cr.bottom };
            mp_fill_rect(mem, &gl_r, sp->pal.line);
            mp_fill_rect(mem, &gl_b, sp->pal.line);

            if (is_anchor) {
                active_cell_rc = cr;
                active_cell_visible = true;
            }
            if (sp->editing && sh && strcmp(sh->id, sp->edit_sheet_id) == 0 &&
                r == sp->edit_row && c == sp->edit_col) {
                origin_cell_rc = cr;
                origin_cell_visible = true;
            }

            if (sh) {
                char addr[16];
                mp_format_cell_address(r, c, addr);

                /* Subtle corner accent indicator on linked cells */
                if (sheet_is_cell_linked(sp->wb, sh->id, addr)) {
                    draw_linked_corner(mem, &cr, corner_sz, sp->pal.accent);
                }

                const char *raw = mp_sheet_get_input(sh, r, c);
                if (raw && raw[0] != '\0' && ev) {
                    MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
                    mp_buf_clear(&disp);
                    mp_val_format(&v, &disp);

                    UINT align = DT_LEFT;
                    COLORREF fg = sp->pal.text;
                    if (v.type == MP_VAL_ERROR) {
                        fg = sp->pal.danger;
                        align = DT_LEFT;
                    } else if (v.type == MP_VAL_NUMBER) {
                        align = DT_RIGHT;
                    } else if (v.type == MP_VAL_BOOL) {
                        fg = sp->pal.accent;
                        align = DT_CENTER;
                    }
                    mp_val_free(&v);

                    if (disp.data && disp.len > 0) {
                        bool multiline = (memchr(disp.data, '\n', disp.len) != NULL) ||
                                         (rh > (cell_line_h * 8) / 5);
                        wchar_t *wt = sheet_utf8_to_wide(disp.data);
                        if (wt) {
                            SetTextColor(mem, fg);
                            if (multiline) {
                                int py = mp_os_scale(2, dpi);
                                RECT tr = { cr.left + pad_x, cr.top + py, cr.right - pad_x, cr.bottom - py };
                                if (tr.right > tr.left && tr.bottom > tr.top) {
                                    DrawTextW(mem, wt, -1, &tr, align | DT_WORDBREAK | DT_NOPREFIX);
                                }
                            } else {
                                RECT tr = { cr.left + pad_x, cr.top + 1, cr.right - pad_x, cr.bottom - 1 };
                                if (tr.right > tr.left) {
                                    DrawTextW(mem, wt, -1, &tr,
                                              align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                                }
                            }
                            free(wt);
                        }
                    }
                }
            }
        }
        y += rh;
    }

    /* 2. Draw formula reference highlight border, formula origin border, and active cell border */
    if (ref_hl_visible) {
        draw_thick_border(mem, &ref_hl_rc, 2, sp->pal.accent);
    }
    if (sp->editing && origin_cell_visible) {
        draw_thick_border(mem, &origin_cell_rc, 2, sp->pal.accent);
    } else if (active_cell_visible) {
        draw_thick_border(mem, &active_cell_rc, 2, sp->pal.accent);
    }

    /* 3. Paint sticky column headers on top */
    for (int32_t ci = 0; ci < vis_col_cnt; ci++) {
        int32_t c = vis_cols_start + ci;
        bool col_sel = sp->axis_sel_active
                       ? (sp->axis_sel_axis == MP_AXIS_COL && sheet_axis_contains(sp, MP_AXIS_COL, c))
                       : (c >= sel_c0 && c <= sel_c1);
        RECT chr = { col_x[ci], 0, col_x[ci] + col_w[ci], ch_h };
        mp_fill_rect(mem, &chr, col_sel ? sp->pal.selected : sp->pal.chrome);
        RECT ch_rgt = { chr.right - 1, 0, chr.right, ch_h };
        mp_fill_rect(mem, &ch_rgt, sp->pal.line);
        RECT ch_bot = { chr.left, ch_h - 1, chr.right, ch_h };
        mp_fill_rect(mem, &ch_bot, sp->pal.line);

        char cname[8];
        mp_column_name(c, cname);
        wchar_t *wcn = sheet_utf8_to_wide(cname);
        if (wcn) {
            SelectObject(mem, sp->fonts.ui_tiny ? sp->fonts.ui_tiny : sp->fonts.sheet_cell);
            SetTextColor(mem, col_sel ? sp->pal.accent : sp->pal.muted);
            DrawTextW(mem, wcn, -1, &chr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            free(wcn);
        }
    }

    /* 4. Paint top-left sticky corner box */
    RECT corner = { 0, 0, rh_w, ch_h };
    mp_fill_rect(mem, &corner, sp->pal.chrome);
    RECT cb_r = { rh_w - 1, 0, rh_w, ch_h };
    RECT cb_b = { 0, ch_h - 1, rh_w, ch_h };
    mp_fill_rect(mem, &cb_r, sp->pal.line);
    mp_fill_rect(mem, &cb_b, sp->pal.line);

    mp_buf_free(&disp);
    SelectObject(mem, old_font);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(sp->grid_hwnd, &ps);
}

/* ============================================================================
 * Outer Pane Painting (Floating Card Chrome, Formula Row, Tabs, Info, Insert)
 * ============================================================================ */

static void sheet_pane_paint(MpSheetPane *sp) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(sp->hwnd, &ps);
    RECT rc;
    GetClientRect(sp->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(sp->hwnd, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    UINT dpi = mp_os_get_dpi(sp->hwnd);
    int card_rad = mp_os_scale(6, dpi);
    int ctrl_rad = mp_os_scale(4, dpi);
    int sm_rad   = mp_os_scale(3, dpi);
    SetBkMode(mem, TRANSPARENT);

    /* 1. Floating card chrome: pre-fill with line_strong so clipped rounded corners have 0 border gaps */
    mp_fill_rect(mem, &rc, sp->pal.line_strong);
    mp_draw_round_rect(mem, &rc, card_rad, sp->pal.panel, sp->pal.line_strong);

    /* Subtle 1px separator right above grid */
    if (!IsRectEmpty(&sp->rc_formula_bar)) {
        RECT fb_bot = { 1, sp->rc_formula_bar.bottom - 1, w - 1, sp->rc_formula_bar.bottom };
        mp_fill_rect(mem, &fb_bot, sp->pal.line);
    }

    /* 2. Top Formula Row: [D5] borderless accent_soft badge + italic fx + full-width formula box */
    HGDIOBJ old_f = SelectObject(mem, sp->badge_font ? sp->badge_font : sp->fonts.code_bold);
    if (!IsRectEmpty(&sp->rc_badge)) {
        mp_draw_round_rect(mem, &sp->rc_badge, sm_rad, sp->pal.accent_soft, sp->pal.accent_soft);
        char badge[20];
        if (sp->editing) {
            mp_format_cell_address(sp->edit_row, sp->edit_col, badge);
        } else {
            mp_format_cell_address(sp->anchor_row, sp->anchor_col, badge);
        }
        wchar_t *wb = sheet_utf8_to_wide(badge);
        if (wb) {
            SetTextColor(mem, sp->pal.accent);
            RECT br = sp->rc_badge;
            br.left += 2;
            br.right -= 2;
            DrawTextW(mem, wb, -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            free(wb);
        }
    }

    /* Italic muted fx label */
    if (!IsRectEmpty(&sp->rc_fx)) {
        SelectObject(mem, sp->fonts.sheet_italic ? sp->fonts.sheet_italic : sp->fonts.ui_italic);
        SetTextColor(mem, sp->pal.muted);
        DrawTextW(mem, L"fx", -1, &sp->rc_fx, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Full-width formula box frame */
    if (!IsRectEmpty(&sp->rc_formula_box)) {
        bool focused = (GetFocus() == sp->edit_formula) || (sp->editing && sp->edit_in_formula_bar);
        mp_draw_round_rect(mem, &sp->rc_formula_box, sm_rad, sp->pal.bg,
                           focused ? sp->pal.accent : sp->pal.line);
    }

    /* 3. Bottom Multi-Tab Sheet Bar (.sheet-tabs) */
    if (!IsRectEmpty(&sp->rc_tab_bar)) {
        mp_fill_rect(mem, &sp->rc_tab_bar, sp->pal.chrome);
        RECT tb_top = { 1, sp->rc_tab_bar.top, w - 1, sp->rc_tab_bar.top + 1 };
        mp_fill_rect(mem, &tb_top, sp->pal.line);

        const MpSheet *active = sheet_active(sp);
        if (!IsRectEmpty(&sp->rc_tabs_clip) && sp->wb) {
            int saved = SaveDC(mem);
            IntersectClipRect(mem, sp->rc_tabs_clip.left, sp->rc_tabs_clip.top,
                              sp->rc_tabs_clip.right, sp->rc_tabs_clip.bottom);

            for (size_t i = 0; i < sp->tab_rect_count && i < sp->wb->sheet_count; i++) {
                const RECT *tr = &sp->tab_rects[i];
                if (tr->right < sp->rc_tabs_clip.left || tr->left > sp->rc_tabs_clip.right) continue;
                bool is_act = (sp->wb->sheets[i] == active);
                bool is_hov = (sp->hover_tab == (int)i);

                if (is_act) {
                    mp_fill_rect(mem, tr, sp->pal.bg);
                    RECT ul = { tr->left, tr->bottom - 2, tr->right, tr->bottom };
                    mp_fill_rect(mem, &ul, sp->pal.accent);
                } else {
                    mp_fill_rect(mem, tr, is_hov ? sp->pal.hover : sp->pal.chrome);
                }

                if (!(sp->renaming_tab && strcmp(sp->wb->sheets[i]->id, sp->rename_sheet_id) == 0)) {
                    SelectObject(mem, sp->fonts.ui_small ? sp->fonts.ui_small : sp->fonts.sheet_cell);
                    SetTextColor(mem, is_act ? sp->pal.accent : sp->pal.text);
                    wchar_t *wn = sheet_utf8_to_wide(sp->wb->sheets[i]->name);
                    if (wn) {
                        RECT lbl = { tr->left + mp_os_scale(6, dpi), tr->top,
                                     tr->right - mp_os_scale(6, dpi), tr->bottom - (is_act ? 2 : 0) };
                        DrawTextW(mem, wn, -1, &lbl,
                                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                        free(wn);
                    }
                }
            }
            RestoreDC(mem, saved);
        }

        /* Tab overflow arrows (< and >) only when tabs overflow */
        if (sp->tabs_overflow) {
            SelectObject(mem, sp->fonts.ui_small);
            COLORREF fl = (sp->hover_btn == PANE_BTN_TAB_LEFT) ? sp->pal.hover : sp->pal.chrome;
            if (sp->hover_btn == PANE_BTN_TAB_LEFT) {
                mp_draw_round_rect(mem, &sp->rc_tab_left, ctrl_rad, fl, sp->pal.line);
            }
            SetTextColor(mem, sp->pal.muted);
            DrawTextW(mem, L"<", -1, &sp->rc_tab_left, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            COLORREF fr = (sp->hover_btn == PANE_BTN_TAB_RIGHT) ? sp->pal.hover : sp->pal.chrome;
            if (sp->hover_btn == PANE_BTN_TAB_RIGHT) {
                mp_draw_round_rect(mem, &sp->rc_tab_right, ctrl_rad, fr, sp->pal.line);
            }
            DrawTextW(mem, L">", -1, &sp->rc_tab_right, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }

        /* '+' Add Sheet button immediately next to last tab */
        if (!IsRectEmpty(&sp->rc_tab_add)) {
            bool add_press = (sp->pressed_btn == PANE_BTN_TAB_ADD);
            bool add_hover = (sp->hover_btn == PANE_BTN_TAB_ADD);
            if (add_press) {
                mp_draw_round_rect(mem, &sp->rc_tab_add, ctrl_rad, sp->pal.selected, sp->pal.selected);
            } else if (add_hover) {
                mp_draw_round_rect(mem, &sp->rc_tab_add, ctrl_rad, sp->pal.hover, sp->pal.hover);
            }
            SelectObject(mem, sp->fonts.ui_bold);
            SetTextColor(mem, (add_hover || add_press) ? sp->pal.text : sp->pal.muted);
            DrawTextW(mem, L"+", -1, &sp->rc_tab_add, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }

    /* 4. Selection Info / Hint Strip (.sheet-selection-info) */
    if (!IsRectEmpty(&sp->rc_selection_info)) {
        sheet_update_selection_info(sp);
        mp_fill_rect(mem, &sp->rc_selection_info, sp->pal.panel);
        RECT si_top = { 1, sp->rc_selection_info.top, w - 1, sp->rc_selection_info.top + 1 };
        mp_fill_rect(mem, &si_top, sp->pal.line);

        SelectObject(mem, sp->fonts.ui_tiny ? sp->fonts.ui_tiny : sp->fonts.ui_small);
        SetTextColor(mem, sp->pal.muted);
        RECT ir = sp->rc_selection_info;
        ir.left  += mp_os_scale(9, dpi);
        ir.right -= mp_os_scale(9, dpi);
        ir.top   += 1;
        if (ir.right > ir.left) {
            wchar_t *wi = sheet_utf8_to_wide(sp->sel_info_text);
            if (wi) {
                DrawTextW(mem, wi, -1, &ir,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                free(wi);
            }
        }
    }

    /* 5. Full-Width Bottom Insert Button (.sheet-insert) */
    if (!IsRectEmpty(&sp->rc_insert_btn)) {
        bool ins_press = (sp->pressed_btn == PANE_BTN_INSERT);
        bool ins_hover = (sp->hover_btn == PANE_BTN_INSERT);
        COLORREF subtle_bdr = sheet_blend_rgb(sp->pal.accent, sp->pal.panel, 28, 100);
        COLORREF hover_bdr  = sheet_blend_rgb(sp->pal.accent, sp->pal.panel, 55, 100);
        COLORREF fill = ins_press ? sp->pal.selected : sp->pal.accent_soft;
        COLORREF bdr  = ins_press ? sp->pal.accent : (ins_hover ? hover_bdr : subtle_bdr);

        mp_draw_round_rect(mem, &sp->rc_insert_btn, ctrl_rad, fill, bdr);

        HFONT hf_lbl  = sp->fonts.ui_small ? sp->fonts.ui_small : sp->fonts.sheet_cell;
        HFONT hf_hint = sp->fonts.ui_tiny  ? sp->fonts.ui_tiny  : hf_lbl;
        int pad_x = mp_os_scale(10, dpi);
        RECT br = sp->rc_insert_btn;
        br.left  += pad_x;
        br.right -= pad_x;
        if (br.right > br.left) {
            int32_t r0, r1, c0, c1;
            sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
            bool is_multi = sp->axis_sel_active || (r0 != r1 || c0 != c1);
            const wchar_t *left_lbl  = L"\x2190 Insert cell(s)";
            const wchar_t *right_lbl = is_multi ? L"Table" : L"Linked";

            SIZE sz_l = { 0, 0 }, sz_r = { 0, 0 };
            SelectObject(mem, hf_lbl);
            GetTextExtentPoint32W(mem, left_lbl, (int)wcslen(left_lbl), &sz_l);
            SelectObject(mem, hf_hint);
            GetTextExtentPoint32W(mem, right_lbl, (int)wcslen(right_lbl), &sz_r);
            bool show_right = ((br.right - br.left) >= sz_l.cx + sz_r.cx + mp_os_scale(8, dpi));

            SelectObject(mem, hf_lbl);
            SetTextColor(mem, sp->pal.accent);
            RECT lr = br;
            if (show_right) lr.right -= sz_r.cx + mp_os_scale(6, dpi);
            DrawTextW(mem, left_lbl, -1, &lr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            if (show_right) {
                SelectObject(mem, hf_hint);
                SetTextColor(mem, sp->pal.muted);
                DrawTextW(mem, right_lbl, -1, &br,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
    }

    SelectObject(mem, old_f);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(sp->hwnd, &ps);
}

/* ============================================================================
 * Context Menus & Unified Command Dispatcher
 * ============================================================================ */

static void sheet_exec_cmd(MpSheetPane *sp, int cmd) {
    if (!sp) return;
    switch (cmd) {
        case IDM_SHEET_INSERT_ROW:       sheet_structural_edit(sp, MP_AXIS_ROW, false, false); break;
        case IDM_SHEET_INSERT_ROW_BELOW: sheet_structural_edit(sp, MP_AXIS_ROW, false, true);  break;
        case IDM_SHEET_DELETE_ROW:       sheet_structural_edit(sp, MP_AXIS_ROW, true,  false); break;
        case IDM_SHEET_INSERT_COL:       sheet_structural_edit(sp, MP_AXIS_COL, false, false); break;
        case IDM_SHEET_INSERT_COL_RIGHT: sheet_structural_edit(sp, MP_AXIS_COL, false, true);  break;
        case IDM_SHEET_DELETE_COL:       sheet_structural_edit(sp, MP_AXIS_COL, true,  false); break;
        case IDM_SHEET_AUTOFIT_COL: {
            if (sp->axis_sel_active && sp->axis_sel_axis == MP_AXIS_COL && sp->axis_span_count > 0) {
                int done = 0;
                for (size_t i = 0; i < sp->axis_span_count && done < 32; i++) {
                    for (int32_t c = sp->axis_spans[i].start; c <= sp->axis_spans[i].end && done < 32; c++) {
                        sheet_autofit_col(sp, c);
                        done++;
                    }
                }
            } else {
                int32_t c0, c1;
                sheet_sel_bounds(sp, NULL, NULL, &c0, &c1);
                int32_t limit = c1 - c0 > 32 ? c0 + 32 : c1;
                for (int32_t c = c0; c <= limit; c++) sheet_autofit_col(sp, c);
            }
            break;
        }
        case IDM_SHEET_AUTOFIT_ROW: {
            if (sp->axis_sel_active && sp->axis_sel_axis == MP_AXIS_ROW && sp->axis_span_count > 0) {
                int done = 0;
                for (size_t i = 0; i < sp->axis_span_count && done < 32; i++) {
                    for (int32_t r = sp->axis_spans[i].start; r <= sp->axis_spans[i].end && done < 32; r++) {
                        sheet_autofit_row(sp, r);
                        done++;
                    }
                }
            } else {
                int32_t r0, r1;
                sheet_sel_bounds(sp, &r0, &r1, NULL, NULL);
                int32_t limit = r1 - r0 > 32 ? r0 + 32 : r1;
                for (int32_t r = r0; r <= limit; r++) sheet_autofit_row(sp, r);
            }
            break;
        }
        case IDM_SHEET_COPY:        sheet_copy_selection(sp, false); break;
        case IDM_SHEET_CUT:         sheet_copy_selection(sp, true);  break;
        case IDM_SHEET_PASTE:       sheet_paste_clipboard(sp);       break;
        case IDM_SHEET_INSERT_LINK:
            mp_sheet_pane_commit_editing(sp);
            if (sp->cbs.on_insert_linked) sp->cbs.on_insert_linked(sp->cbs.user_data);
            break;
        case IDM_SHEET_ADD_TAB:
            sheet_add_new_sheet(sp, false);
            break;
        case IDM_SHEET_RENAME_TAB: {
            int idx = sp->context_tab_index;
            if (idx < 0 && sp->wb) {
                const MpSheet *act = sheet_active(sp);
                for (size_t i = 0; i < sp->wb->sheet_count; i++) {
                    if (sp->wb->sheets[i] == act) { idx = (int)i; break; }
                }
            }
            if (idx >= 0) sheet_begin_tab_rename(sp, (size_t)idx);
            break;
        }
        case IDM_SHEET_DELETE_TAB: {
            int idx = sp->context_tab_index;
            if (idx < 0 && sp->wb) {
                const MpSheet *act = sheet_active(sp);
                for (size_t i = 0; i < sp->wb->sheet_count; i++) {
                    if (sp->wb->sheets[i] == act) { idx = (int)i; break; }
                }
            }
            if (idx >= 0) {
                sp->context_tab_index = -1;
                sheet_delete_sheet_at(sp, (size_t)idx);
            }
            break;
        }
        default:
            break;
    }
}

static void sheet_show_grid_context_menu(MpSheetPane *sp, POINT screen_pt) {
    if (!sp || !sp->grid_hwnd) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, IDM_SHEET_INSERT_ROW,       L"Insert Row Above");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_INSERT_ROW_BELOW, L"Insert Row Below");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_DELETE_ROW,       L"Delete Row");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_SHEET_INSERT_COL,       L"Insert Column Left");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_INSERT_COL_RIGHT, L"Insert Column Right");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_DELETE_COL,       L"Delete Column");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_SHEET_AUTOFIT_COL, L"Auto-fit Column");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_AUTOFIT_ROW, L"Auto-fit Row");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_SHEET_COPY,        L"Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_CUT,         L"Cut\tCtrl+X");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_PASTE,       L"Paste\tCtrl+V");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_SHEET_INSERT_LINK, L"Insert Live Link into Note");

    int cmd = (int)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                  screen_pt.x, screen_pt.y, 0, sp->hwnd, NULL);
    DestroyMenu(menu);
    if (cmd > 0) sheet_exec_cmd(sp, cmd);
}

static void sheet_show_tab_context_menu(MpSheetPane *sp, int tab_idx, POINT screen_pt) {
    if (!sp || !sp->wb || tab_idx < 0 || (size_t)tab_idx >= sp->wb->sheet_count) return;
    sp->context_tab_index = tab_idx;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, IDM_SHEET_RENAME_TAB, L"Rename Sheet");
    AppendMenuW(menu, MF_STRING, IDM_SHEET_ADD_TAB,    L"Add Sheet");
    UINT del_flags = MF_STRING | (sp->wb->sheet_count <= 1 ? MF_GRAYED : 0);
    AppendMenuW(menu, del_flags, IDM_SHEET_DELETE_TAB, L"Delete Sheet");

    int cmd = (int)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                  screen_pt.x, screen_pt.y, 0, sp->hwnd, NULL);
    DestroyMenu(menu);
    if (cmd > 0) sheet_exec_cmd(sp, cmd);
}

/* ============================================================================
 * Subclassed Edit Control WndProcs (Formula Bar, Inline Cell, Tab Rename)
 * ============================================================================ */

static void sheet_move_after_commit(MpSheetPane *sp, int32_t dr, int32_t dc) {
    if (!sp) return;
    sp->anchor_row = clamp_i32(sp->anchor_row + dr, 0, MP_WB_MAX_ROWS - 1);
    sp->anchor_col = clamp_i32(sp->anchor_col + dc, 0, MP_WB_MAX_COLS - 1);
    sp->point_row  = sp->anchor_row;
    sp->point_col  = sp->anchor_col;
    sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    sheet_sync_formula_bar(sp);
    if (sp->grid_hwnd) SetFocus(sp->grid_hwnd);
    sheet_repaint_all(sp);
}

static LRESULT CALLBACK sheet_edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpSheetPane *sp = (MpSheetPane *)GetPropW(hwnd, L"MpSheetPanePtr");
    bool is_formula = (sp && hwnd == sp->edit_formula);
    bool is_cell    = (sp && hwnd == sp->edit_cell);
    bool is_rename  = (sp && hwnd == sp->edit_tab_rename);
    WNDPROC orig = DefWindowProcW;
    if (sp) {
        if (is_formula) orig = sp->orig_formula_proc;
        else if (is_cell) orig = sp->orig_cell_proc;
        else if (is_rename) orig = sp->orig_rename_proc;
    }

    if (sp) {
        if (msg == WM_NCDESTROY) {
            RemovePropW(hwnd, L"MpSheetPanePtr");
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
            return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
        }

        if (is_rename) {
            if (msg == WM_KEYDOWN) {
                if (wParam == VK_RETURN) {
                    sheet_finish_tab_rename(sp, true, true);
                    return 0;
                }
                if (wParam == VK_ESCAPE) {
                    sheet_finish_tab_rename(sp, false, true);
                    return 0;
                }
            } else if (msg == WM_CHAR) {
                if (wParam == L'\r' || wParam == L'\n' || wParam == 0x1B) return 0;
            } else if (msg == WM_KILLFOCUS) {
                if (sp->renaming_tab) sheet_finish_tab_rename(sp, true, false);
            }
            return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
        }

        if (msg == WM_SETFOCUS) {
            if (is_formula && !sp->editing) {
                sheet_start_formula_bar_edit(sp);
            }
            if (sp->hwnd) InvalidateRect(sp->hwnd, &sp->rc_formula_box, FALSE);
        } else if (msg == WM_KILLFOCUS) {
            HWND next = (HWND)wParam;
            bool stay_editing = sp->suppress_blur_commit || sp->dragging_ref ||
                                (sheet_is_formula_editing(sp) &&
                                 (next == sp->grid_hwnd || next == sp->hwnd ||
                                  next == sp->edit_formula || next == sp->edit_cell));
            if (is_cell && sp->editing && !sp->edit_in_formula_bar && !stay_editing) {
                mp_sheet_pane_commit_editing(sp);
            } else if (is_formula && sp->editing && sp->edit_in_formula_bar && !stay_editing) {
                mp_sheet_pane_commit_editing(sp);
            }
            if (sp->hwnd) InvalidateRect(sp->hwnd, &sp->rc_formula_box, FALSE);
        } else if (msg == WM_KEYDOWN) {
            if (wParam == VK_F4) {
                sheet_cycle_f4(sp);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                sheet_cancel_editing(sp, true);
                return 0;
            }
            if (wParam == VK_RETURN) {
                bool is_numpad_enter = ((lParam & (1 << 24)) != 0);
                mp_sheet_pane_commit_editing(sp);
                if (is_numpad_enter) {
                    if (sp->cbs.on_insert_linked) sp->cbs.on_insert_linked(sp->cbs.user_data);
                } else {
                    int32_t dr = (GetKeyState(VK_SHIFT) < 0) ? -1 : 1;
                    sheet_move_after_commit(sp, dr, 0);
                }
                return 0;
            }
            if (wParam == VK_TAB) {
                mp_sheet_pane_commit_editing(sp);
                int32_t dc = (GetKeyState(VK_SHIFT) < 0) ? -1 : 1;
                sheet_move_after_commit(sp, 0, dc);
                return 0;
            }
        } else if (msg == WM_CHAR) {
            if (wParam == L'\r' || wParam == L'\n' || wParam == 0x1B || wParam == L'\t') {
                return 0;
            }
        }
    }
    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Grid Child Window Procedure
 * ============================================================================ */

static bool sheet_cell_occupied(const MpSheet *sh, int32_t r, int32_t c) {
    if (!sh) return false;
    const char *s = mp_sheet_get_input(sh, r, c);
    return s != NULL && s[0] != '\0';
}

/* O(stored cells) Excel-style Ctrl+Arrow data-boundary jump (safe across 1M x 16k grid) */
static void sheet_boundary_jump(const MpSheetPane *sp, int32_t dr, int32_t dc,
                                int32_t *out_r, int32_t *out_c) {
    int32_t r = sp ? sp->point_row : 0;
    int32_t c = sp ? sp->point_col : 0;
    const MpSheet *sh = sheet_active(sp);
    if (!sh || (dr == 0 && dc == 0)) {
        *out_r = r;
        *out_c = c;
        return;
    }

    int32_t nr = r + dr;
    int32_t nc = c + dc;
    if (nr < 0 || nr >= MP_WB_MAX_ROWS || nc < 0 || nc >= MP_WB_MAX_COLS) {
        *out_r = r;
        *out_c = c;
        return;
    }

    if (sheet_cell_occupied(sh, r, c) && sheet_cell_occupied(sh, nr, nc)) {
        /* Walk to end of contiguous populated run */
        while (nr >= 0 && nr < MP_WB_MAX_ROWS && nc >= 0 && nc < MP_WB_MAX_COLS &&
               sheet_cell_occupied(sh, nr, nc)) {
            r = nr;
            c = nc;
            nr = r + dr;
            nc = c + dc;
        }
        *out_r = r;
        *out_c = c;
        return;
    }

    /* Jump to nearest populated cell strictly in direction (dr, dc) along the same row/col */
    bool found = false;
    int32_t best_r = r;
    int32_t best_c = c;
    for (size_t i = 0; i < sh->slot_cap; i++) {
        const MpCellSlot *sl = &sh->slots[i];
        if (sl->key == SHEET_KEY_EMPTY || sl->key == SHEET_KEY_TOMB) continue;
        if (!sl->input || sl->input[0] == '\0') continue;
        if (dr > 0) {
            if (sl->col == c && sl->row > r && (!found || sl->row < best_r)) {
                found = true; best_r = sl->row; best_c = c;
            }
        } else if (dr < 0) {
            if (sl->col == c && sl->row < r && (!found || sl->row > best_r)) {
                found = true; best_r = sl->row; best_c = c;
            }
        } else if (dc > 0) {
            if (sl->row == r && sl->col > c && (!found || sl->col < best_c)) {
                found = true; best_r = r; best_c = sl->col;
            }
        } else if (dc < 0) {
            if (sl->row == r && sl->col < c && (!found || sl->col > best_c)) {
                found = true; best_r = r; best_c = sl->col;
            }
        }
    }

    if (found) {
        *out_r = best_r;
        *out_c = best_c;
        return;
    }

    /* No populated cell ahead: jump to sheet edge */
    if (dr > 0)      { *out_r = MP_WB_MAX_ROWS - 1; *out_c = c; }
    else if (dr < 0) { *out_r = 0;                  *out_c = c; }
    else if (dc > 0) { *out_r = r;                  *out_c = MP_WB_MAX_COLS - 1; }
    else             { *out_r = r;                  *out_c = 0; }
}

static void sheet_handle_grid_keydown(MpSheetPane *sp, WPARAM wParam, LPARAM lParam) {
    if (!sp || !sp->wb) return;
    bool ctrl  = (GetKeyState(VK_CONTROL) < 0);
    bool shift = (GetKeyState(VK_SHIFT) < 0);
    bool alt   = (GetKeyState(VK_MENU) < 0);

    if (ctrl && !alt) {
        if (wParam == 'A') { sheet_select_used(sp);           return; }
        if (wParam == 'C') { sheet_copy_selection(sp, false); return; }
        if (wParam == 'X') { sheet_copy_selection(sp, true);  return; }
        if (wParam == 'V') { sheet_paste_clipboard(sp);       return; }
        if (wParam == 'D') { sheet_fill_axis(sp, true);       return; }
        if (wParam == 'R') { sheet_fill_axis(sp, false);      return; }
        if (wParam == 'Z') { sheet_undo_or_redo(sp, shift);   return; }
        if (wParam == 'Y') { sheet_undo_or_redo(sp, true);    return; }
        if (wParam == VK_PRIOR || wParam == VK_NEXT) {
            if (sp->wb->sheet_count > 1) {
                const MpSheet *cur = sheet_active(sp);
                size_t idx = 0;
                for (size_t i = 0; i < sp->wb->sheet_count; i++) {
                    if (sp->wb->sheets[i] == cur) { idx = i; break; }
                }
                if (wParam == VK_PRIOR && idx > 0) {
                    sheet_switch_to_index(sp, idx - 1, false);
                } else if (wParam == VK_NEXT && idx + 1 < sp->wb->sheet_count) {
                    sheet_switch_to_index(sp, idx + 1, false);
                }
            }
            return;
        }
    }

    if (wParam == VK_SPACE && (ctrl || shift) && !alt) {
        if (ctrl && shift) {
            sheet_select_used(sp);
        } else if (ctrl) {
            sheet_axis_select(sp, MP_AXIS_COL, sp->anchor_col, false, false);
            sheet_sync_formula_bar(sp);
            sheet_repaint_all(sp);
        } else {
            sheet_axis_select(sp, MP_AXIS_ROW, sp->anchor_row, false, false);
            sheet_sync_formula_bar(sp);
            sheet_repaint_all(sp);
        }
        return;
    }

    if (wParam == VK_ESCAPE) {
        if (sp->editing) {
            sheet_cancel_editing(sp, true);
        } else if (sp->cbs.on_focus_editor) {
            sp->cbs.on_focus_editor(sp->cbs.user_data);
        }
        return;
    }

    if (wParam == VK_F2) {
        sheet_start_cell_edit(sp, NULL);
        return;
    }

    if (wParam == VK_DELETE || wParam == VK_BACK) {
        sheet_clear_selection(sp);
        return;
    }

    if (wParam == VK_RETURN) {
        bool is_numpad_enter = ((lParam & (1 << 24)) != 0);
        if (is_numpad_enter) {
            mp_sheet_pane_commit_editing(sp);
            if (sp->cbs.on_insert_linked) sp->cbs.on_insert_linked(sp->cbs.user_data);
            return;
        }
        sheet_axis_clear(sp);
        int32_t dr = shift ? -1 : 1;
        sp->anchor_row = clamp_i32(sp->anchor_row + dr, 0, MP_WB_MAX_ROWS - 1);
        sp->point_row  = sp->anchor_row;
        sp->point_col  = sp->anchor_col;
        sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
        sheet_sync_formula_bar(sp);
        sheet_repaint_all(sp);
        return;
    }

    if (wParam == VK_TAB) {
        sheet_axis_clear(sp);
        int32_t dc = shift ? -1 : 1;
        sp->anchor_col = clamp_i32(sp->anchor_col + dc, 0, MP_WB_MAX_COLS - 1);
        sp->point_row  = sp->anchor_row;
        sp->point_col  = sp->anchor_col;
        sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
        sheet_sync_formula_bar(sp);
        sheet_repaint_all(sp);
        return;
    }

    int32_t dr = 0, dc = 0;
    bool is_arrow = false;
    RECT rc;
    GetClientRect(sp->grid_hwnd, &rc);
    UINT dpi = mp_os_get_dpi(sp->grid_hwnd);
    int32_t page = sheet_visible_row_count(sp, rc.bottom - rc.top, dpi);

    if (wParam == VK_UP)         { dr = -1; is_arrow = true; }
    else if (wParam == VK_DOWN)  { dr = 1;  is_arrow = true; }
    else if (wParam == VK_LEFT)  { dc = -1; is_arrow = true; }
    else if (wParam == VK_RIGHT) { dc = 1;  is_arrow = true; }
    else if (wParam == VK_PRIOR) dr = -page;
    else if (wParam == VK_NEXT)  dr = page;
    else if (wParam == VK_HOME) {
        sheet_axis_clear(sp);
        if (ctrl) {
            if (shift) { sp->point_row = 0; sp->point_col = 0; }
            else { sp->anchor_row = sp->point_row = 0; sp->anchor_col = sp->point_col = 0; }
        } else if (shift) {
            sp->point_col = 0;
        } else {
            sp->anchor_col = 0;
            sp->point_col  = 0;
            sp->point_row  = sp->anchor_row;
        }
        sheet_ensure_visible(sp, shift ? sp->point_row : sp->anchor_row,
                             shift ? sp->point_col : sp->anchor_col);
        sheet_sync_formula_bar(sp);
        sheet_repaint_all(sp);
        return;
    } else if (wParam == VK_END && ctrl) {
        sheet_axis_clear(sp);
        const MpSheet *sh = sheet_active(sp);
        int32_t mr = 0, mc = 0;
        if (sh) mp_sheet_bounds(sh, &mr, &mc);
        int32_t tr = mr > 0 ? mr - 1 : 0;
        int32_t tc = mc > 0 ? mc - 1 : 0;
        if (shift) { sp->point_row = tr; sp->point_col = tc; }
        else { sp->anchor_row = sp->point_row = tr; sp->anchor_col = sp->point_col = tc; }
        sheet_ensure_visible(sp, tr, tc);
        sheet_sync_formula_bar(sp);
        sheet_repaint_all(sp);
        return;
    } else {
        return;
    }

    sheet_axis_clear(sp);
    if (ctrl && is_arrow) {
        int32_t tr = sp->point_row, tc = sp->point_col;
        sheet_boundary_jump(sp, dr, dc, &tr, &tc);
        if (shift) {
            sp->point_row = tr;
            sp->point_col = tc;
        } else {
            sp->anchor_row = sp->point_row = tr;
            sp->anchor_col = sp->point_col = tc;
        }
        sheet_ensure_visible(sp, tr, tc);
    } else if (shift) {
        sp->point_row = clamp_i32(sp->point_row + dr, 0, MP_WB_MAX_ROWS - 1);
        sp->point_col = clamp_i32(sp->point_col + dc, 0, MP_WB_MAX_COLS - 1);
        sheet_ensure_visible(sp, sp->point_row, sp->point_col);
    } else {
        sp->anchor_row = clamp_i32(sp->anchor_row + dr, 0, MP_WB_MAX_ROWS - 1);
        sp->anchor_col = clamp_i32(sp->anchor_col + dc, 0, MP_WB_MAX_COLS - 1);
        sp->point_row  = sp->anchor_row;
        sp->point_col  = sp->anchor_col;
        sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    }
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
}

static LRESULT CALLBACK sheet_grid_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpSheetPane *sp = (MpSheetPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            sp = (MpSheetPane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)sp);
            sp->grid_hwnd = hwnd;

            sp->edit_cell = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | ES_AUTOHSCROLL,
                0, 0, 80, 20, hwnd, (HMENU)(intptr_t)ID_SHEET_CELL_EDIT, sp->hinst, NULL);
            if (sp->edit_cell) {
                SendMessageW(sp->edit_cell, WM_SETFONT, (WPARAM)sp->fonts.sheet_cell, FALSE);
                SetPropW(sp->edit_cell, L"MpSheetPanePtr", (HANDLE)sp);
                sp->orig_cell_proc = (WNDPROC)SetWindowLongPtrW(
                    sp->edit_cell, GWLP_WNDPROC, (LONG_PTR)sheet_edit_subclass_proc);
            }
            sheet_update_scrollbars(sp);
            return 0;
        }
        case WM_SIZE:
            if (sp) {
                sheet_update_scrollbars(sp);
                sheet_reposition_inline_edit(sp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (sp) sheet_grid_paint(sp);
            return 0;
        case WM_CTLCOLOREDIT: {
            if (!sp) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, sp->pal.text);
            SetBkColor(hdc, sp->pal.bg);
            return (LRESULT)sp->edit_brush;
        }
        case WM_COMMAND: {
            if (!sp) break;
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == ID_SHEET_CELL_EDIT && code == EN_CHANGE && !sp->suppress_edit_sync) {
                sp->point_active = false;
                sp->sel_info_dirty = true;
                char *txt = sheet_get_edit_utf8(sp->edit_cell, NULL);
                if (txt) {
                    sheet_set_edit_utf8(sp, sp->edit_formula, txt);
                    free(txt);
                }
                if (sp->hwnd) InvalidateRect(sp->hwnd, &sp->rc_selection_info, FALSE);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (id >= IDM_SHEET_INSERT_ROW && id <= IDM_SHEET_CMD_MAX) {
                sheet_exec_cmd(sp, (int)id);
                return 0;
            }
            return 0;
        }
        case WM_VSCROLL: {
            if (!sp) break;
            RECT rc;
            GetClientRect(hwnd, &rc);
            UINT dpi = mp_os_get_dpi(hwnd);
            int32_t vis_r = sheet_visible_row_count(sp, rc.bottom - rc.top, dpi);
            int32_t max_r = sheet_max_scroll_row(sp, rc.bottom - rc.top, dpi);
            int32_t next_r = sp->scroll_row;
            WORD req = LOWORD(wParam);
            switch (req) {
                case SB_LINEUP:      next_r -= 1; break;
                case SB_LINEDOWN:    next_r += 1; break;
                case SB_PAGEUP:      next_r -= vis_r; break;
                case SB_PAGEDOWN:    next_r += vis_r; break;
                case SB_TOP:         next_r = 0; break;
                case SB_BOTTOM:      next_r = max_r; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: {
                    SCROLLINFO si;
                    memset(&si, 0, sizeof(si));
                    si.cbSize = sizeof(si);
                    si.fMask  = SIF_TRACKPOS | SIF_POS | SIF_PAGE | SIF_RANGE;
                    GetScrollInfo(hwnd, SB_VERT, &si);
                    int pos = (req == SB_THUMBTRACK) ? si.nTrackPos : (int)HIWORD(wParam);
                    if (req == SB_THUMBPOSITION && si.nTrackPos != si.nPos && pos == 0) {
                        pos = si.nTrackPos;
                    }
                    int denom = si.nMax - (int)si.nPage;
                    if (denom <= 0) next_r = 0;
                    else next_r = (int32_t)(((int64_t)pos * (int64_t)max_r) / (int64_t)denom);
                    break;
                }
                default:
                    return 0;
            }
            next_r = clamp_i32(next_r, 0, max_r);
            if (next_r != sp->scroll_row) {
                sp->scroll_row = next_r;
                sheet_update_scrollbars(sp);
                sheet_reposition_inline_edit(sp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_HSCROLL: {
            if (!sp) break;
            RECT rc;
            GetClientRect(hwnd, &rc);
            UINT dpi = mp_os_get_dpi(hwnd);
            int32_t vis_c = sheet_visible_col_count(sp, rc.right - rc.left, dpi);
            int32_t max_c = sheet_max_scroll_col(sp, rc.right - rc.left, dpi);
            int32_t next_c = sp->scroll_col;
            WORD req = LOWORD(wParam);
            switch (req) {
                case SB_LINELEFT:    next_c -= 1; break;
                case SB_LINERIGHT:   next_c += 1; break;
                case SB_PAGELEFT:    next_c -= vis_c; break;
                case SB_PAGERIGHT:   next_c += vis_c; break;
                case SB_LEFT:        next_c = 0; break;
                case SB_RIGHT:       next_c = max_c; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: {
                    SCROLLINFO si;
                    memset(&si, 0, sizeof(si));
                    si.cbSize = sizeof(si);
                    si.fMask  = SIF_TRACKPOS | SIF_POS;
                    GetScrollInfo(hwnd, SB_HORZ, &si);
                    next_c = (req == SB_THUMBTRACK) ? si.nTrackPos : (int)HIWORD(wParam);
                    if (req == SB_THUMBPOSITION && si.nTrackPos != si.nPos && next_c == 0) {
                        next_c = si.nTrackPos;
                    }
                    break;
                }
                default:
                    return 0;
            }
            next_c = clamp_i32(next_c, 0, max_c);
            if (next_c != sp->scroll_col) {
                sp->scroll_col = next_c;
                sheet_update_scrollbars(sp);
                sheet_reposition_inline_edit(sp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (!sp) break;
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            bool horiz = ((LOWORD(wParam) & MK_SHIFT) != 0) || (GetKeyState(VK_SHIFT) < 0);
            RECT rc;
            GetClientRect(hwnd, &rc);
            UINT dpi = mp_os_get_dpi(hwnd);
            if (horiz) {
                sp->wheel_h_accum += delta;
                int steps = sp->wheel_h_accum / WHEEL_DELTA;
                if (steps != 0) {
                    sp->wheel_h_accum -= steps * WHEEL_DELTA;
                    int32_t max_c = sheet_max_scroll_col(sp, rc.right - rc.left, dpi);
                    sp->scroll_col = clamp_i32(sp->scroll_col - steps, 0, max_c);
                    sheet_update_scrollbars(sp);
                    sheet_reposition_inline_edit(sp);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            } else {
                sp->wheel_v_accum += delta;
                int steps = sp->wheel_v_accum / WHEEL_DELTA;
                if (steps != 0) {
                    sp->wheel_v_accum -= steps * WHEEL_DELTA;
                    int32_t max_r = sheet_max_scroll_row(sp, rc.bottom - rc.top, dpi);
                    sp->scroll_row = clamp_i32(sp->scroll_row - steps * 3, 0, max_r);
                    sheet_update_scrollbars(sp);
                    sheet_reposition_inline_edit(sp);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        }
        case WM_MOUSEHWHEEL: {
            if (!sp) break;
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            sp->wheel_h_accum += delta;
            int steps = sp->wheel_h_accum / WHEEL_DELTA;
            if (steps != 0) {
                sp->wheel_h_accum -= steps * WHEEL_DELTA;
                RECT rc;
                GetClientRect(hwnd, &rc);
                UINT dpi = mp_os_get_dpi(hwnd);
                int32_t max_c = sheet_max_scroll_col(sp, rc.right - rc.left, dpi);
                sp->scroll_col = clamp_i32(sp->scroll_col + steps, 0, max_c);
                sheet_update_scrollbars(sp);
                sheet_reposition_inline_edit(sp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (sp && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                GridHit hit = sheet_grid_hit_test(sp, pt);
                if (hit.kind == GRID_HIT_COL_RESIZE || hit.kind == GRID_HIT_DEFAULT_COL_RESIZE) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_SIZEWE));
                    return TRUE;
                }
                if (hit.kind == GRID_HIT_ROW_RESIZE || hit.kind == GRID_HIT_DEFAULT_ROW_RESIZE) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_SIZENS));
                    return TRUE;
                }
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (!sp || !sp->wb) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            GridHit hit = sheet_grid_hit_test(sp, pt);

            /* Formula '=' reference pointing on cell click/drag */
            if (hit.kind == GRID_HIT_CELL && sheet_is_formula_editing(sp)) {
                sp->suppress_blur_commit = true;
                bool extend = (GetKeyState(VK_SHIFT) < 0) && sp->point_active;
                if (sheet_point_formula_ref(sp, hit.row, hit.col, extend)) {
                    sp->dragging_ref = true;
                    SetCapture(hwnd);
                    HWND ed = sheet_active_edit_hwnd(sp);
                    if (ed) SetFocus(ed);
                    sp->suppress_blur_commit = false;
                    return 0;
                }
                sp->suppress_blur_commit = false;
            }

            if (sp->editing) mp_sheet_pane_commit_editing(sp);
            if (sp->renaming_tab) sheet_finish_tab_rename(sp, true, false);
            SetFocus(hwnd);

            if (hit.kind == GRID_HIT_DEFAULT_COL_RESIZE || hit.kind == GRID_HIT_DEFAULT_ROW_RESIZE) {
                const MpSheet *sh = sheet_active(sp);
                bool is_col = (hit.kind == GRID_HIT_DEFAULT_COL_RESIZE);
                sp->resizing_axis     = true;
                sp->resize_all        = true;
                sp->resize_axis       = is_col ? MP_AXIS_COL : MP_AXIS_ROW;
                sp->resize_index      = 0;
                sp->resize_start_px   = is_col ? pt.x : pt.y;
                sp->resize_start_size = is_col
                                        ? (sh && sh->has_default_col_width ? sh->default_col_width : SHEET_DEFAULT_COL_W)
                                        : (sh && sh->has_default_row_height ? sh->default_row_height : SHEET_DEFAULT_ROW_H);
                sp->resize_moved = false;
                mp_workbook_free(sp->resize_before_wb);
                sp->resize_before_wb = mp_workbook_clone(sp->wb);
                SetCapture(hwnd);
                return 0;
            }

            if (hit.kind == GRID_HIT_COL_RESIZE || hit.kind == GRID_HIT_ROW_RESIZE) {
                const MpSheet *sh = sheet_active(sp);
                sp->resizing_axis    = true;
                sp->resize_all       = false;
                sp->resize_axis      = (hit.kind == GRID_HIT_COL_RESIZE) ? MP_AXIS_COL : MP_AXIS_ROW;
                sp->resize_index     = (hit.kind == GRID_HIT_COL_RESIZE) ? hit.col : hit.row;
                sp->resize_start_px  = (hit.kind == GRID_HIT_COL_RESIZE) ? pt.x : pt.y;
                sp->resize_start_size = (hit.kind == GRID_HIT_COL_RESIZE)
                                        ? sheet_get_col_width_logical(sh, hit.col)
                                        : sheet_get_row_height_logical(sh, hit.row);
                sp->resize_moved = false;
                mp_workbook_free(sp->resize_before_wb);
                sp->resize_before_wb = mp_workbook_clone(sp->wb);
                SetCapture(hwnd);
                return 0;
            }

            if (hit.kind == GRID_HIT_COL_HEADER) {
                bool ctrl_down  = (GetKeyState(VK_CONTROL) < 0);
                bool shift_down = (GetKeyState(VK_SHIFT) < 0);
                sheet_axis_select(sp, MP_AXIS_COL, hit.col, ctrl_down, shift_down);
                sheet_sync_formula_bar(sp);
                sheet_repaint_all(sp);
                return 0;
            }

            if (hit.kind == GRID_HIT_ROW_HEADER) {
                bool ctrl_down  = (GetKeyState(VK_CONTROL) < 0);
                bool shift_down = (GetKeyState(VK_SHIFT) < 0);
                sheet_axis_select(sp, MP_AXIS_ROW, hit.row, ctrl_down, shift_down);
                sheet_sync_formula_bar(sp);
                sheet_repaint_all(sp);
                return 0;
            }

            if (hit.kind == GRID_HIT_CORNER) {
                sheet_select_used(sp);
                return 0;
            }

            if (hit.kind == GRID_HIT_CELL) {
                sheet_axis_clear(sp);
                if (GetKeyState(VK_SHIFT) < 0) {
                    sp->point_row = hit.row;
                    sp->point_col = hit.col;
                } else {
                    sp->anchor_row = hit.row;
                    sp->anchor_col = hit.col;
                    sp->point_row  = hit.row;
                    sp->point_col  = hit.col;
                }
                sp->dragging_sel = true;
                SetCapture(hwnd);
                sheet_sync_formula_bar(sp);
                sheet_repaint_all(sp);
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!sp || !sp->wb) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            GridHit hit = sheet_grid_hit_test(sp, pt);
            if (hit.kind == GRID_HIT_COL_RESIZE || hit.kind == GRID_HIT_DEFAULT_COL_RESIZE) {
                sheet_autofit_col(sp, hit.col);
                return 0;
            }
            if (hit.kind == GRID_HIT_ROW_RESIZE || hit.kind == GRID_HIT_DEFAULT_ROW_RESIZE) {
                sheet_autofit_row(sp, hit.row);
                return 0;
            }
            if (hit.kind == GRID_HIT_CELL) {
                if (sp->editing) mp_sheet_pane_commit_editing(sp);
                sheet_axis_clear(sp);
                sp->anchor_row = hit.row;
                sp->anchor_col = hit.col;
                sp->point_row  = hit.row;
                sp->point_col  = hit.col;
                sheet_start_cell_edit(sp, NULL);
                return 0;
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            if (sp->resizing_axis) {
                int cur = (sp->resize_axis == MP_AXIS_COL) ? pt.x : pt.y;
                int diff = cur - sp->resize_start_px;
                if (!sp->resize_moved && abs(diff) < 2) return 0;
                sp->resize_moved = true;
                UINT dpi = mp_os_get_dpi(hwnd);
                double logical_diff = (double)diff * 96.0 / (double)(dpi ? dpi : 96);
                MpSheet *sh = sheet_active(sp);
                if (sh) {
                    if (sp->resize_all) {
                        if (sp->resize_axis == MP_AXIS_COL) {
                            double nw = clamp_f64(floor(sp->resize_start_size + logical_diff + 0.5),
                                                  SHEET_MIN_COL_W, SHEET_MAX_COL_W);
                            sh->has_default_col_width = true;
                            sh->default_col_width = nw;
                            sh->col_width_count = 0;
                        } else {
                            double nh = clamp_f64(floor(sp->resize_start_size + logical_diff + 0.5),
                                                  SHEET_MIN_ROW_H, SHEET_MAX_ROW_H);
                            sh->has_default_row_height = true;
                            sh->default_row_height = nh;
                            sh->row_height_count = 0;
                        }
                    } else if (sp->resize_axis == MP_AXIS_COL) {
                        double nw = clamp_f64(floor(sp->resize_start_size + logical_diff + 0.5),
                                              SHEET_MIN_COL_W, SHEET_MAX_COL_W);
                        if (sheet_axis_contains(sp, MP_AXIS_COL, sp->resize_index)) {
                            int applied = 0;
                            for (size_t i = 0; i < sp->axis_span_count && applied < 10000; i++) {
                                for (int32_t c = sp->axis_spans[i].start; c <= sp->axis_spans[i].end && applied < 10000; c++) {
                                    mp_sheet_set_col_width(sh, (uint32_t)c, nw);
                                    applied++;
                                }
                            }
                        } else {
                            mp_sheet_set_col_width(sh, (uint32_t)sp->resize_index, nw);
                        }
                    } else {
                        double nh = clamp_f64(floor(sp->resize_start_size + logical_diff + 0.5),
                                              SHEET_MIN_ROW_H, SHEET_MAX_ROW_H);
                        if (sheet_axis_contains(sp, MP_AXIS_ROW, sp->resize_index)) {
                            int applied = 0;
                            for (size_t i = 0; i < sp->axis_span_count && applied < 10000; i++) {
                                for (int32_t r = sp->axis_spans[i].start; r <= sp->axis_spans[i].end && applied < 10000; r++) {
                                    mp_sheet_set_row_height(sh, (uint32_t)r, nh);
                                    applied++;
                                }
                            }
                        } else {
                            mp_sheet_set_row_height(sh, (uint32_t)sp->resize_index, nh);
                        }
                    }
                    sheet_update_scrollbars(sp);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (sp->dragging_ref) {
                GridHit hit = sheet_grid_hit_test(sp, pt);
                if (hit.kind == GRID_HIT_CELL) {
                    if (hit.row != sp->point_cur_row || hit.col != sp->point_cur_col) {
                        sheet_point_formula_ref(sp, hit.row, hit.col, true);
                    }
                }
                return 0;
            }
            if (sp->dragging_sel) {
                GridHit hit = sheet_grid_hit_test(sp, pt);
                if (hit.kind == GRID_HIT_CELL) {
                    if (hit.row != sp->point_row || hit.col != sp->point_col) {
                        sp->point_row = hit.row;
                        sp->point_col = hit.col;
                        sheet_sync_formula_bar(sp);
                        sheet_repaint_all(sp);
                    }
                }
                return 0;
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!sp) break;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (sp->resizing_axis) {
                sp->resizing_axis = false;
                sp->resize_all = false;
                if (sp->resize_moved) {
                    sheet_push_undo_snapshot(sp, sp->resize_before_wb);
                    sp->resize_before_wb = NULL;
                    sheet_notify_changed(sp);
                } else {
                    mp_workbook_free(sp->resize_before_wb);
                    sp->resize_before_wb = NULL;
                }
                return 0;
            }
            if (sp->dragging_ref) {
                sp->dragging_ref = false;
                HWND ed = sheet_active_edit_hwnd(sp);
                if (ed) SetFocus(ed);
                return 0;
            }
            sp->dragging_sel = false;
            return 0;
        }
        case WM_RBUTTONDOWN: {
            if (!sp || !sp->wb) break;
            if (sp->editing) mp_sheet_pane_commit_editing(sp);
            SetFocus(hwnd);
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            GridHit hit = sheet_grid_hit_test(sp, pt);
            if (hit.kind == GRID_HIT_CELL) {
                if (!sheet_is_cell_selected(sp, hit.row, hit.col)) {
                    sheet_axis_clear(sp);
                    sp->anchor_row = sp->point_row = hit.row;
                    sp->anchor_col = sp->point_col = hit.col;
                    sheet_sync_formula_bar(sp);
                    sheet_repaint_all(sp);
                }
            } else if (hit.kind == GRID_HIT_COL_HEADER) {
                if (!sheet_axis_contains(sp, MP_AXIS_COL, hit.col)) {
                    sheet_axis_select(sp, MP_AXIS_COL, hit.col, false, false);
                }
                sheet_sync_formula_bar(sp);
                sheet_repaint_all(sp);
            } else if (hit.kind == GRID_HIT_ROW_HEADER) {
                if (!sheet_axis_contains(sp, MP_AXIS_ROW, hit.row)) {
                    sheet_axis_select(sp, MP_AXIS_ROW, hit.row, false, false);
                }
                sheet_sync_formula_bar(sp);
                sheet_repaint_all(sp);
            }
            return 0;
        }
        case WM_CONTEXTMENU: {
            if (!sp) break;
            POINT spt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            if (spt.x == -1 && spt.y == -1) {
                RECT crc;
                if (sheet_cell_rect(sp, sp->anchor_row, sp->anchor_col, &crc)) {
                    spt.x = crc.left + 8;
                    spt.y = crc.bottom;
                } else {
                    spt.x = 40;
                    spt.y = 40;
                }
                ClientToScreen(hwnd, &spt);
            }
            sheet_show_grid_context_menu(sp, spt);
            return 0;
        }
        case WM_KEYDOWN:
            if (sp) {
                sheet_handle_grid_keydown(sp, wParam, lParam);
                return 0;
            }
            break;
        case WM_CHAR: {
            if (!sp || !sp->wb) break;
            if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0) return 0;
            uint16_t ch = (uint16_t)wParam;
            if (ch >= 0xD800 && ch <= 0xDBFF) {
                sp->pending_surrogate = ch;
                return 0;
            }
            if (ch >= 0xDC00 && ch <= 0xDFFF) {
                if (sp->pending_surrogate) {
                    uint16_t u16[3] = { sp->pending_surrogate, ch, 0 };
                    sp->pending_surrogate = 0;
                    char *u8 = mp_utf16_to_utf8(u16, 2, NULL);
                    if (u8) {
                        sheet_start_cell_edit(sp, u8);
                        free(u8);
                    }
                }
                return 0;
            }
            sp->pending_surrogate = 0;
            if (ch < 32 || ch == 127) return 0;
            uint16_t u16[2] = { ch, 0 };
            char *u8 = mp_utf16_to_utf8(u16, 1, NULL);
            if (u8) {
                sheet_start_cell_edit(sp, u8);
                free(u8);
            }
            return 0;
        }
        case WM_NCDESTROY:
            if (sp) {
                sp->grid_hwnd = NULL;
                sp->edit_cell = NULL;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Outer Pane Hit Testing & Window Procedure
 * ============================================================================ */

static void sheet_pane_hit_test(const MpSheetPane *sp, POINT pt, int *out_btn, int *out_tab) {
    *out_btn = PANE_BTN_NONE;
    *out_tab = -1;
    if (!sp) return;
    if (!IsRectEmpty(&sp->rc_insert_btn) && PtInRect(&sp->rc_insert_btn, pt)) {
        *out_btn = PANE_BTN_INSERT;
        return;
    }
    if (!IsRectEmpty(&sp->rc_tab_add) && PtInRect(&sp->rc_tab_add, pt)) {
        *out_btn = PANE_BTN_TAB_ADD;
        return;
    }
    if (sp->tabs_overflow) {
        if (PtInRect(&sp->rc_tab_left, pt))  { *out_btn = PANE_BTN_TAB_LEFT;  return; }
        if (PtInRect(&sp->rc_tab_right, pt)) { *out_btn = PANE_BTN_TAB_RIGHT; return; }
    }
    if (PtInRect(&sp->rc_tabs_clip, pt)) {
        for (size_t i = 0; i < sp->tab_rect_count; i++) {
            if (PtInRect(&sp->tab_rects[i], pt)) {
                *out_tab = (int)i;
                return;
            }
        }
    }
}

static void sheet_free_local_fonts(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->badge_font) {
        DeleteObject(sp->badge_font);
        sp->badge_font = NULL;
    }
    if (sp->formula_font) {
        DeleteObject(sp->formula_font);
        sp->formula_font = NULL;
    }
}

static void sheet_rebuild_resources(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->edit_brush) {
        DeleteObject(sp->edit_brush);
        sp->edit_brush = NULL;
    }
    sp->edit_brush = CreateSolidBrush(sp->pal.bg);

    sheet_free_local_fonts(sp);
    UINT dpi = sp->fonts.dpi ? sp->fonts.dpi : (sp->hwnd ? mp_os_get_dpi(sp->hwnd) : 96);
    int badge_px   = (int)((105u * dpi + 480u) / 960u); /* 10.5dp -> exact 11px Consolas */
    int formula_px = (int)((115u * dpi) / 960u);        /* 11.5dp -> exact 12px Consolas */
    if (badge_px < 9) badge_px = 9;
    if (formula_px < 9) formula_px = 9;
    LOGFONTW lf;
    if (sp->fonts.code && GetObjectW(sp->fonts.code, sizeof(lf), &lf) == sizeof(lf)) {
        lf.lfHeight = -badge_px;
        lf.lfWeight = FW_NORMAL;
        sp->badge_font = CreateFontIndirectW(&lf);

        lf.lfHeight = -formula_px;
        lf.lfWeight = FW_NORMAL;
        sp->formula_font = CreateFontIndirectW(&lf);
    } else {
        memset(&lf, 0, sizeof(lf));
        lf.lfHeight         = -badge_px;
        lf.lfWeight         = FW_NORMAL;
        lf.lfCharSet        = DEFAULT_CHARSET;
        lf.lfOutPrecision   = OUT_DEFAULT_PRECIS;
        lf.lfClipPrecision  = CLIP_DEFAULT_PRECIS;
        lf.lfQuality        = CLEARTYPE_QUALITY;
        lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
        wcsncpy(lf.lfFaceName, L"Consolas", LF_FACESIZE - 1);
        sp->badge_font = CreateFontIndirectW(&lf);

        lf.lfHeight = -formula_px;
        sp->formula_font = CreateFontIndirectW(&lf);
    }
}

static LRESULT CALLBACK sheet_pane_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpSheetPane *sp = (MpSheetPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            sp = (MpSheetPane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)sp);
            sp->hwnd = hwnd;
            sp->sel_info_dirty = true;

            sheet_rebuild_resources(sp);

            sp->edit_formula = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                0, 0, 100, 20, hwnd, (HMENU)(intptr_t)ID_SHEET_FORMULA, sp->hinst, NULL);
            if (sp->edit_formula) {
                HFONT ff = sp->formula_font ? sp->formula_font : sp->fonts.sheet_cell;
                SendMessageW(sp->edit_formula, WM_SETFONT, (WPARAM)ff, FALSE);
                SendMessageW(sp->edit_formula, EM_SETCUEBANNER,
                             mp_os_caps()->is_vista_plus ? TRUE : FALSE,
                             (LPARAM)L"Value or =formula");
                SetPropW(sp->edit_formula, L"MpSheetPanePtr", (HANDLE)sp);
                sp->orig_formula_proc = (WNDPROC)SetWindowLongPtrW(
                    sp->edit_formula, GWLP_WNDPROC, (LONG_PTR)sheet_edit_subclass_proc);
            }

            sp->edit_tab_rename = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | ES_AUTOHSCROLL,
                0, 0, 80, 20, hwnd, (HMENU)(intptr_t)ID_SHEET_TAB_RENAME, sp->hinst, NULL);
            if (sp->edit_tab_rename) {
                SendMessageW(sp->edit_tab_rename, WM_SETFONT, (WPARAM)sp->fonts.ui_small, FALSE);
                SetPropW(sp->edit_tab_rename, L"MpSheetPanePtr", (HANDLE)sp);
                sp->orig_rename_proc = (WNDPROC)SetWindowLongPtrW(
                    sp->edit_tab_rename, GWLP_WNDPROC, (LONG_PTR)sheet_edit_subclass_proc);
            }

            sp->grid_hwnd = CreateWindowExW(
                0, MP_SHEET_GRID_CLASS, L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
                WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP,
                0, 0, 200, 200, hwnd, NULL, sp->hinst, sp);
            if (sp->grid_hwnd) {
                mp_os_apply_dark_scrollbars(sp->grid_hwnd, sp->pal.is_dark);
            }

            sheet_layout(sp);
            sheet_sync_formula_bar(sp);
            return 0;
        }
        case WM_SIZE:
            if (sp) {
                sheet_layout(sp);
                sheet_update_scrollbars(sp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (sp) sheet_pane_paint(sp);
            return 0;
        case WM_CTLCOLOREDIT: {
            if (!sp) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, sp->pal.text);
            SetBkColor(hdc, sp->pal.bg);
            return (LRESULT)sp->edit_brush;
        }
        case WM_COMMAND: {
            if (!sp) break;
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == ID_SHEET_FORMULA && code == EN_CHANGE && !sp->suppress_edit_sync) {
                if (!sp->editing) sheet_start_formula_bar_edit(sp);
                sp->point_active = false;
                sp->sel_info_dirty = true;
                InvalidateRect(hwnd, &sp->rc_selection_info, FALSE);
                if (sp->grid_hwnd) InvalidateRect(sp->grid_hwnd, NULL, FALSE);
                return 0;
            }
            if (id >= IDM_SHEET_INSERT_ROW && id <= IDM_SHEET_CMD_MAX) {
                sheet_exec_cmd(sp, (int)id);
                return 0;
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            if (!sp->tracking_pane_mouse) {
                TRACKMOUSEEVENT tme;
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                tme.dwHoverTime = 0;
                TrackMouseEvent(&tme);
                sp->tracking_pane_mouse = true;
            }
            int hb = PANE_BTN_NONE, ht = -1;
            sheet_pane_hit_test(sp, pt, &hb, &ht);
            if (hb != sp->hover_btn || ht != sp->hover_tab) {
                sp->hover_btn = hb;
                sp->hover_tab = ht;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (sp) {
                sp->tracking_pane_mouse = false;
                if (sp->hover_btn != PANE_BTN_NONE || sp->hover_tab != -1) {
                    sp->hover_btn = PANE_BTN_NONE;
                    sp->hover_tab = -1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_SETCURSOR: {
            if (sp && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                int hb = PANE_BTN_NONE, ht = -1;
                sheet_pane_hit_test(sp, pt, &hb, &ht);
                if (hb != PANE_BTN_NONE || ht >= 0) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hb = PANE_BTN_NONE, ht = -1;
            sheet_pane_hit_test(sp, pt, &hb, &ht);

            if (hb != PANE_BTN_NONE) {
                sp->pressed_btn = hb;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (ht >= 0) {
                sheet_switch_to_index(sp, (size_t)ht, true);
                return 0;
            }
            if (PtInRect(&sp->rc_formula_box, pt) && sp->edit_formula) {
                SetFocus(sp->edit_formula);
                return 0;
            }
            if (sp->grid_hwnd) SetFocus(sp->grid_hwnd);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int was = sp->pressed_btn;
            sp->pressed_btn = PANE_BTN_NONE;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);

            int hb = PANE_BTN_NONE, ht = -1;
            sheet_pane_hit_test(sp, pt, &hb, &ht);
            if (was != PANE_BTN_NONE && hb == was) {
                if (was == PANE_BTN_INSERT) {
                    sheet_exec_cmd(sp, IDM_SHEET_INSERT_LINK);
                } else if (was == PANE_BTN_TAB_ADD) {
                    sheet_add_new_sheet(sp, false);
                } else if (was == PANE_BTN_TAB_LEFT) {
                    sp->tab_scroll_x -= 64;
                    if (sp->tab_scroll_x < 0) sp->tab_scroll_x = 0;
                    sheet_layout(sp);
                    InvalidateRect(hwnd, &sp->rc_tab_bar, FALSE);
                } else if (was == PANE_BTN_TAB_RIGHT) {
                    sp->tab_scroll_x += 64;
                    sheet_layout(sp);
                    InvalidateRect(hwnd, &sp->rc_tab_bar, FALSE);
                }
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hb = PANE_BTN_NONE, ht = -1;
            sheet_pane_hit_test(sp, pt, &hb, &ht);
            if (ht >= 0) {
                sheet_switch_to_index(sp, (size_t)ht, false);
                sheet_begin_tab_rename(sp, (size_t)ht);
                return 0;
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            if (!sp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hb = PANE_BTN_NONE, ht = -1;
            sheet_pane_hit_test(sp, pt, &hb, &ht);
            if (ht >= 0) {
                POINT spt = pt;
                ClientToScreen(hwnd, &spt);
                sheet_show_tab_context_menu(sp, ht, spt);
                return 0;
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (sp) {
                sheet_handle_grid_keydown(sp, wParam, lParam);
                return 0;
            }
            break;
        case WM_SETFOCUS:
            if (sp && sp->grid_hwnd && !sp->editing && !sp->renaming_tab) {
                SetFocus(sp->grid_hwnd);
            }
            return 0;
        case WM_NCDESTROY:
            if (sp) {
                sheet_free_local_fonts(sp);
                if (sp->edit_brush) {
                    DeleteObject(sp->edit_brush);
                    sp->edit_brush = NULL;
                }
                sp->hwnd = NULL;
                sp->edit_formula = NULL;
                sp->edit_tab_rename = NULL;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Public API (exact match to native/include/mp_win32.h)
 * ============================================================================ */

bool mp_sheet_pane_register_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = sheet_pane_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_SHEET_PANE_CLASS;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = sheet_grid_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_SHEET_GRID_CLASS;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

MpSheetPane *mp_sheet_pane_create(HWND parent, HINSTANCE hinst, MpWorkbook *wb,
                                  const MpPalette *pal, const MpFonts *fonts,
                                  const MpSheetPaneCallbacks *cbs) {
    MpSheetPane *sp = (MpSheetPane *)calloc(1, sizeof(*sp));
    if (!sp) return NULL;
    sp->parent = parent;
    sp->hinst  = hinst;
    sp->wb     = wb;
    if (pal) sp->pal = *pal;
    if (fonts) sp->fonts = *fonts;
    if (cbs) sp->cbs = *cbs;
    sp->hover_btn = PANE_BTN_NONE;
    sp->hover_tab = -1;
    sp->pressed_btn = PANE_BTN_NONE;
    sp->context_tab_index = -1;

    sp->hwnd = CreateWindowExW(
        0, MP_SHEET_PANE_CLASS, L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP,
        0, 0, 320, 280, parent, NULL, hinst, sp);
    if (!sp->hwnd) {
        free(sp);
        return NULL;
    }
    return sp;
}

void mp_sheet_pane_destroy(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->hwnd) DestroyWindow(sp->hwnd);
    sheet_free_local_fonts(sp);
    if (sp->edit_brush) {
        DeleteObject(sp->edit_brush);
        sp->edit_brush = NULL;
    }
    sheet_invalidate_eval(sp);
    undo_stack_clear(sp->undo_stack, &sp->undo_count);
    undo_stack_clear(sp->redo_stack, &sp->redo_count);
    sheet_clip_cache_clear(&sp->clip_cache);
    mp_workbook_free(sp->resize_before_wb);
    sp->resize_before_wb = NULL;
    free(sp->edit_original);
    sp->edit_original = NULL;
    free(sp);
}

HWND mp_sheet_pane_hwnd(const MpSheetPane *sp) {
    return sp ? sp->hwnd : NULL;
}

void mp_sheet_pane_set_theme(MpSheetPane *sp, const MpPalette *pal, const MpFonts *fonts) {
    if (!sp) return;
    if (pal) sp->pal = *pal;
    if (fonts) sp->fonts = *fonts;
    sheet_rebuild_resources(sp);
    if (sp->grid_hwnd) {
        mp_os_apply_dark_scrollbars(sp->grid_hwnd, sp->pal.is_dark);
    }
    if (sp->edit_formula) {
        HFONT ff = sp->formula_font ? sp->formula_font : sp->fonts.sheet_cell;
        SendMessageW(sp->edit_formula, WM_SETFONT, (WPARAM)ff, TRUE);
    }
    if (sp->edit_cell) {
        SendMessageW(sp->edit_cell, WM_SETFONT, (WPARAM)sp->fonts.sheet_cell, TRUE);
    }
    if (sp->edit_tab_rename) {
        SendMessageW(sp->edit_tab_rename, WM_SETFONT, (WPARAM)sp->fonts.ui_small, TRUE);
    }
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

void mp_sheet_pane_set_workbook(MpSheetPane *sp, MpWorkbook *wb) {
    if (!sp) return;
    /* Update workbook pointer and invalidate evaluator BEFORE hiding child controls
     * so synchronous Win32 notifications can never dereference a freed workbook! */
    sheet_invalidate_eval(sp);
    sp->wb = wb;
    sp->editing = false;
    sp->renaming_tab = false;
    sp->point_active = false;
    sp->dragging_ref = false;
    sp->dragging_sel = false;
    sp->resizing_axis = false;
    sp->resize_all = false;
    sp->pending_surrogate = 0;
    if (sp->edit_cell) ShowWindow(sp->edit_cell, SW_HIDE);
    if (sp->edit_tab_rename) ShowWindow(sp->edit_tab_rename, SW_HIDE);
    free(sp->edit_original);
    sp->edit_original = NULL;
    mp_workbook_free(sp->resize_before_wb);
    sp->resize_before_wb = NULL;

    undo_stack_clear(sp->undo_stack, &sp->undo_count);
    undo_stack_clear(sp->redo_stack, &sp->redo_count);
    sheet_clip_cache_clear(&sp->clip_cache);

    sheet_axis_clear(sp);
    sp->anchor_row = 0;
    sp->anchor_col = 0;
    sp->point_row  = 0;
    sp->point_col  = 0;
    sp->scroll_row = 0;
    sp->scroll_col = 0;
    sp->tab_scroll_x = 0;

    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

MpWorkbook *mp_sheet_pane_workbook(MpSheetPane *sp) {
    return sp ? sp->wb : NULL;
}

static MpVal sheet_placeholder_resolve_ref(void *user, const char *ref, const char *sheet_name) {
    (void)user; (void)ref; (void)sheet_name;
    return mp_val_number(1.0);
}

static MpVal sheet_placeholder_resolve_range(void *user, const char *sref, const char *eref,
                                             const char *sheet_name) {
    (void)user; (void)sref; (void)eref; (void)sheet_name;
    MpVal r = mp_val_range_alloc(1, 1);
    if (r.type == MP_VAL_RANGE && r.u.range.items) {
        r.u.range.items[0] = mp_val_number(1.0);
    }
    return r;
}

static bool sheet_placeholder_resolve_var(void *user, const char *name_upper, MpVal *out) {
    (void)user; (void)name_upper; (void)out;
    return false;
}

static bool sheet_has_formula_syntax(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '+' || c == '*' || c == '/' || c == '^' || c == '%' || c == '=') {
            return true;
        }
        /* UTF-8 multiplication '×' (C3 97) or division '÷' (C3 B7) */
        if (c == 0xC3 && i + 1 < len && ((unsigned char)s[i + 1] == 0x97 || (unsigned char)s[i + 1] == 0xB7)) {
            return true;
        }
        /* UTF-8 minus '−' (E2 88 92) */
        if (c == 0xE2 && i + 2 < len && (unsigned char)s[i + 1] == 0x88 && (unsigned char)s[i + 2] == 0x92) {
            return true;
        }
        /* Digit followed by optional spaces and '-' */
        if (c >= '0' && c <= '9') {
            size_t j = i + 1;
            while (j < len && (s[j] == ' ' || s[j] == '\t')) j++;
            if (j < len && s[j] == '-') return true;
        }
        /* Function call syntax: [A-Za-z_]+ followed by optional spaces and '(' */
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_') {
            size_t j = i + 1;
            while (j < len && (((unsigned char)s[j] >= 'A' && (unsigned char)s[j] <= 'Z') ||
                               ((unsigned char)s[j] >= 'a' && (unsigned char)s[j] <= 'z') ||
                               s[j] == '_')) {
                j++;
            }
            while (j < len && (s[j] == ' ' || s[j] == '\t')) j++;
            if (j < len && s[j] == '(') return true;
        }
    }
    return false;
}

static bool sheet_store_single_received(MpSheetPane *sp, const char *value) {
    MpSheet *sh = sheet_active(sp);
    if (!sh) return false;
    char addr[16];
    if (!mp_format_cell_address(sp->anchor_row, sp->anchor_col, addr)) return false;

    sheet_push_undo(sp);
    MpErrCode err = MP_ERR_NONE;
    if (!mp_workbook_set_cell(sp->wb, sh->id, addr, value ? value : "", &err)) {
        sheet_notify_toast(sp, "Cell edit exceeded workbook limits");
        return false;
    }
    sheet_axis_clear(sp);
    sp->point_row = sp->anchor_row;
    sp->point_col = sp->anchor_col;
    sheet_notify_changed(sp);
    sheet_ensure_visible(sp, sp->anchor_row, sp->anchor_col);
    sheet_sync_formula_bar(sp);
    sheet_repaint_all(sp);
    return true;
}

void mp_sheet_pane_receive_text(MpSheetPane *sp, const char *text_utf8) {
    if (!sp || !sp->wb || !text_utf8) return;
    mp_sheet_pane_commit_editing(sp);
    size_t len = strlen(text_utf8);
    if (!mp_utf8_validate((const uint8_t *)text_utf8, len)) {
        sheet_notify_toast(sp, "Received text is not valid UTF-8");
        return;
    }

    /* Multi-line or tab-delimited text pastes as a CSV/TSV table */
    if (memchr(text_utf8, '\n', len) != NULL ||
        memchr(text_utf8, '\r', len) != NULL ||
        memchr(text_utf8, '\t', len) != NULL) {
        sheet_paste_text_into_active(sp, text_utf8, len);
        return;
    }

    /* Trim ASCII whitespace for single-cell equation / number detection (src/ui/spreadsheet.js:123-142) */
    size_t start = 0;
    while (start < len && isspace((unsigned char)text_utf8[start])) start++;
    size_t end = len;
    while (end > start && isspace((unsigned char)text_utf8[end - 1])) end--;
    size_t tlen = end - start;
    const char *trimmed = text_utf8 + start;

    if (tlen == 0) {
        sheet_store_single_received(sp, text_utf8);
        return;
    }

    /* 1. Pure number literal -> store normalized number */
    double num = 0.0;
    if (mp_parse_number_literal(trimmed, tlen, &num)) {
        char nbuf[64];
        if (mp_format_number(num, nbuf, sizeof(nbuf))) {
            sheet_store_single_received(sp, nbuf);
            return;
        }
    }

    /* 2. Already starts with '=' -> store trimmed formula */
    if (trimmed[0] == '=') {
        char *f = mp_strdup_n(trimmed, tlen);
        if (f) {
            sheet_store_single_received(sp, f);
            free(f);
        }
        return;
    }

    /* 3. Equation or function syntax -> store "=" + trimmed if evaluable or legitimate formula error */
    char *tcopy = mp_strdup_n(trimmed, tlen);
    if (!tcopy) return;

    bool as_formula = false;
    MpCalcResult cres;
    memset(&cres, 0, sizeof(cres));
    if (mp_calc_eval_inline(NULL, tcopy, &cres) && cres.valid && cres.is_equation && cres.unit[0] == '\0') {
        as_formula = true;
    } else if (sheet_has_formula_syntax(tcopy, tlen)) {
        MpEvalCtx pctx;
        memset(&pctx, 0, sizeof(pctx));
        pctx.resolve_ref          = sheet_placeholder_resolve_ref;
        pctx.resolve_range        = sheet_placeholder_resolve_range;
        pctx.resolve_range_matrix = sheet_placeholder_resolve_range;
        pctx.resolve_var          = sheet_placeholder_resolve_var;
        MpVal pv = mp_eval_expr(tcopy, tlen, &pctx);
        if (pv.type == MP_VAL_NUMBER || pv.type == MP_VAL_BOOL || pv.type == MP_VAL_STRING) {
            as_formula = true;
        } else if (pv.type == MP_VAL_ERROR &&
                   (pv.u.err == MP_ERR_DIV0 || pv.u.err == MP_ERR_REF ||
                    pv.u.err == MP_ERR_CYCLE || pv.u.err == MP_ERR_NUM)) {
            as_formula = true;
        }
        mp_val_free(&pv);
    }

    if (as_formula) {
        char *formula = (char *)malloc(tlen + 2);
        if (formula) {
            formula[0] = '=';
            memcpy(formula + 1, tcopy, tlen + 1);
            sheet_store_single_received(sp, formula);
            free(formula);
        }
    } else {
        sheet_store_single_received(sp, text_utf8);
    }
    free(tcopy);
}

void mp_sheet_pane_refresh(MpSheetPane *sp) {
    if (!sp) return;
    sheet_invalidate_eval(sp);
    sheet_sync_formula_bar(sp);
    sheet_layout(sp);
    sheet_update_scrollbars(sp);
    sheet_repaint_all(sp);
}

void mp_sheet_pane_focus(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->grid_hwnd) SetFocus(sp->grid_hwnd);
    else if (sp->hwnd) SetFocus(sp->hwnd);
}

bool mp_sheet_pane_select_linked_cell(MpSheetPane *sp, const char *link_id) {
    if (!sp || !sp->wb || !link_id) return false;
    for (size_t i = 0; i < sp->wb->linked_count; i++) {
        const MpLinkedCell *lc = &sp->wb->linked_cells[i];
        if (!lc->id || strcmp(lc->id, link_id) != 0) continue;
        if (!lc->sheet_id || !lc->address) return false;
        MpSheet *sh = mp_workbook_find_sheet_by_id(sp->wb, lc->sheet_id);
        MpCellCoord coord;
        if (!sh || !mp_parse_cell_address(lc->address, strlen(lc->address), &coord)) {
            return false;
        }

        mp_sheet_pane_commit_editing(sp);
        if (!sp->wb->active_sheet_id || strcmp(sp->wb->active_sheet_id, sh->id) != 0) {
            char *dup = mp_strdup(sh->id);
            if (!dup) return false;
            free(sp->wb->active_sheet_id);
            sp->wb->active_sheet_id = dup;
        }
        sheet_axis_clear(sp);
        sp->anchor_row = coord.row;
        sp->anchor_col = coord.col;
        sp->point_row  = coord.row;
        sp->point_col  = coord.col;

        sheet_layout(sp);
        sheet_ensure_visible(sp, coord.row, coord.col);
        sheet_sync_formula_bar(sp);
        sheet_repaint_all(sp);
        return true;
    }
    return false;
}

static bool sheet_append_live_cell_link(MpSheetPane *sp, MpSheet *sh, MpWbEval *ev,
                                        int32_t row, int32_t col, MpBuf *out, bool *out_changed) {
    char addr[16];
    if (!mp_format_cell_address(row, col, addr)) return false;

    MpVal v = mp_workbook_eval_context(ev, sh->id, addr);
    MpBuf disp;
    mp_buf_init(&disp);
    mp_val_format(&v, &disp);
    mp_val_free(&v);
    const char *disp_str = (disp.data && disp.len > 0) ? disp.data : "";

    char id_buf[84];
    const MpLinkedCell *existing = sheet_find_linked_for_cell(sp->wb, sh->id, addr);
    if (existing && existing->id) {
        snprintf(id_buf, sizeof(id_buf), "%s", existing->id);
        if (!existing->last_text || strcmp(existing->last_text, disp_str) != 0) {
            if (out_changed) *out_changed = true;
        }
    } else {
        sheet_generate_link_id(sp, sh->id, addr, id_buf);
        if (out_changed) *out_changed = true;
    }

    if (!mp_workbook_set_linked_cell(sp->wb, id_buf, sh->id, addr, disp_str)) {
        mp_buf_free(&disp);
        return false;
    }

    MpBuf escaped;
    mp_buf_init(&escaped);
    if (disp.len == 0) {
        /* Zero-width space U+200B keeps empty live link valid & clickable in Markdown */
        mp_buf_push_bytes(&escaped, "\xE2\x80\x8B", 3);
    } else {
        mp_escape_linked_text(disp_str, disp.len, &escaped);
    }

    bool ok = mp_buf_push_char(out, '[') &&
              mp_buf_push_bytes(out, escaped.data ? escaped.data : "", escaped.len) &&
              mp_buf_push_cstr(out, "](#markpad-cell-") &&
              mp_buf_push_cstr(out, id_buf) &&
              mp_buf_push_char(out, ')');

    mp_buf_free(&escaped);
    mp_buf_free(&disp);
    return ok && !out->oom;
}

static bool sheet_collect_selected_axes(const MpSheetPane *sp, const MpSheet *sh,
                                        int32_t **out_rows, size_t *out_nrows,
                                        int32_t **out_cols, size_t *out_ncols) {
    *out_rows = NULL; *out_nrows = 0;
    *out_cols = NULL; *out_ncols = 0;

    if (sp->axis_sel_active && sp->axis_span_count > 0) {
        int32_t mr = 0, mc = 0;
        if (sh) mp_sheet_bounds(sh, &mr, &mc);
        int32_t used_r = mr > 0 ? mr : 1;
        int32_t used_c = mc > 0 ? mc : 1;
        int64_t ac = sheet_axis_count(sp);
        if (ac <= 0) return false;

        if (sp->axis_sel_axis == MP_AXIS_ROW) {
            if (ac > 10000 || ac * (int64_t)used_c > 10000) return false;
            int32_t *rows = (int32_t *)malloc((size_t)ac * sizeof(int32_t));
            int32_t *cols = (int32_t *)malloc((size_t)used_c * sizeof(int32_t));
            if (!rows || !cols) { free(rows); free(cols); return false; }
            size_t ri = 0;
            for (size_t i = 0; i < sp->axis_span_count; i++) {
                for (int32_t r = sp->axis_spans[i].start; r <= sp->axis_spans[i].end; r++) {
                    rows[ri++] = r;
                }
            }
            for (int32_t c = 0; c < used_c; c++) cols[c] = c;
            *out_rows = rows; *out_nrows = ri;
            *out_cols = cols; *out_ncols = (size_t)used_c;
            return true;
        } else {
            if (ac > 10000 || (int64_t)used_r * ac > 10000) return false;
            int32_t *rows = (int32_t *)malloc((size_t)used_r * sizeof(int32_t));
            int32_t *cols = (int32_t *)malloc((size_t)ac * sizeof(int32_t));
            if (!rows || !cols) { free(rows); free(cols); return false; }
            for (int32_t r = 0; r < used_r; r++) rows[r] = r;
            size_t ci = 0;
            for (size_t i = 0; i < sp->axis_span_count; i++) {
                for (int32_t c = sp->axis_spans[i].start; c <= sp->axis_spans[i].end; c++) {
                    cols[ci++] = c;
                }
            }
            *out_rows = rows; *out_nrows = (size_t)used_r;
            *out_cols = cols; *out_ncols = ci;
            return true;
        }
    }

    int32_t r0, r1, c0, c1;
    sheet_sel_bounds(sp, &r0, &r1, &c0, &c1);
    int64_t nrows = (int64_t)r1 - (int64_t)r0 + 1;
    int64_t ncols = (int64_t)c1 - (int64_t)c0 + 1;
    if (nrows <= 0 || ncols <= 0 || nrows * ncols > 10000) return false;

    int32_t *rows = (int32_t *)malloc((size_t)nrows * sizeof(int32_t));
    int32_t *cols = (int32_t *)malloc((size_t)ncols * sizeof(int32_t));
    if (!rows || !cols) { free(rows); free(cols); return false; }
    for (int64_t i = 0; i < nrows; i++) rows[i] = r0 + (int32_t)i;
    for (int64_t i = 0; i < ncols; i++) cols[i] = c0 + (int32_t)i;
    *out_rows = rows; *out_nrows = (size_t)nrows;
    *out_cols = cols; *out_ncols = (size_t)ncols;
    return true;
}

bool mp_sheet_pane_get_selection_spec(MpSheetPane *sp, MpBuf *out_markdown, bool *out_is_table) {
    if (out_is_table) *out_is_table = false;
    if (!sp || !sp->wb || !out_markdown) return false;
    mp_sheet_pane_commit_editing(sp);

    MpSheet *sh = sheet_active(sp);
    if (!sh) return false;

    int32_t *rows = NULL, *cols = NULL;
    size_t nrows = 0, ncols = 0;
    if (!sheet_collect_selected_axes(sp, sh, &rows, &nrows, &cols, &ncols)) {
        sheet_notify_toast(sp, "Insert up to 10,000 cells at once.");
        return false;
    }

    size_t total = nrows * ncols;
    if (total == 0 || total > 10000) {
        free(rows);
        free(cols);
        sheet_notify_toast(sp, "Insert up to 10,000 cells at once.");
        return false;
    }

    /* Enforce Electron createLinkedInsertion 10,000 live-link ceiling for multi-cell tables */
    if (total > 1 && sp->wb->linked_count + total > MP_WB_MAX_LINKED_CELLS) {
        free(rows);
        free(cols);
        sheet_notify_toast(sp, "This document has reached its 10,000 cell-link limit.");
        return false;
    }

    MpWbEval *ev = sheet_get_eval(sp);
    if (!ev) {
        free(rows);
        free(cols);
        return false;
    }

    bool any_changed = false;
    mp_buf_clear(out_markdown);

    if (total == 1) {
        bool ok = sheet_append_live_cell_link(sp, sh, ev, rows[0], cols[0], out_markdown, &any_changed);
        free(rows);
        free(cols);
        if (!ok) return false;
        if (out_is_table) *out_is_table = false;
        if (any_changed) {
            sheet_notify_changed(sp);
            sheet_repaint_all(sp);
        }
        return true;
    }

    /* Multi-cell range -> 1:1 Electron createLinkedInsertion:
     * Column-letter header row (| A | B |), separator (| --- | --- |),
     * then ALL selected rows with every cell registered as a live bidirectional link. */
    mp_buf_push_char(out_markdown, '|');
    for (size_t ci = 0; ci < ncols; ci++) {
        char cname[8];
        if (!mp_column_name(cols[ci], cname)) snprintf(cname, sizeof(cname), "A");
        mp_buf_push_char(out_markdown, ' ');
        mp_buf_push_cstr(out_markdown, cname);
        mp_buf_push_cstr(out_markdown, " |");
    }
    mp_buf_push_char(out_markdown, '\n');

    mp_buf_push_char(out_markdown, '|');
    for (size_t ci = 0; ci < ncols; ci++) {
        mp_buf_push_cstr(out_markdown, " --- |");
    }
    mp_buf_push_char(out_markdown, '\n');

    for (size_t ri = 0; ri < nrows; ri++) {
        if (ri > 0) mp_buf_push_char(out_markdown, '\n');
        mp_buf_push_char(out_markdown, '|');
        for (size_t ci = 0; ci < ncols; ci++) {
            mp_buf_push_char(out_markdown, ' ');
            if (!sheet_append_live_cell_link(sp, sh, ev, rows[ri], cols[ci], out_markdown, &any_changed)) {
                free(rows);
                free(cols);
                return false;
            }
            mp_buf_push_cstr(out_markdown, " |");
        }
    }

    free(rows);
    free(cols);
    if (out_markdown->oom) return false;
    if (out_is_table) *out_is_table = true;
    sheet_notify_changed(sp);
    sheet_repaint_all(sp);
    return true;
}

bool mp_sheet_pane_has_focus(const MpSheetPane *sp) {
    if (!sp || !sp->hwnd) return false;
    HWND foc = GetFocus();
    return foc != NULL && (foc == sp->hwnd || IsChild(sp->hwnd, foc));
}

static HWND sheet_focused_edit(const MpSheetPane *sp) {
    if (!sp) return NULL;
    HWND foc = GetFocus();
    if (!foc) return NULL;
    if (foc == sp->edit_formula || foc == sp->edit_cell || foc == sp->edit_tab_rename) {
        return foc;
    }
    return NULL;
}

void mp_sheet_pane_undo(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, WM_UNDO, 0, 0);
        return;
    }
    sheet_undo_or_redo(sp, false);
}

void mp_sheet_pane_redo(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, WM_UNDO, 0, 0);
        return;
    }
    sheet_undo_or_redo(sp, true);
}

void mp_sheet_pane_copy(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, WM_COPY, 0, 0);
        return;
    }
    sheet_copy_selection(sp, false);
}

void mp_sheet_pane_cut(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, WM_CUT, 0, 0);
        return;
    }
    sheet_copy_selection(sp, true);
}

void mp_sheet_pane_paste(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, WM_PASTE, 0, 0);
        return;
    }
    sheet_paste_clipboard(sp);
}

void mp_sheet_pane_select_all(MpSheetPane *sp) {
    if (!sp) return;
    HWND ed = sheet_focused_edit(sp);
    if (ed) {
        SendMessageW(ed, EM_SETSEL, 0, -1);
        return;
    }
    sheet_select_used(sp);
}
