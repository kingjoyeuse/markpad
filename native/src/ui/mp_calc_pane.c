#include "mp_win32.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_CALC_PANE_CLASS        L"MarkpadCalcPane"
#define ID_CALC_EXPR_EDIT         1201
#define MP_CALC_MAX_VISIBLE_CHIPS 64
#define MP_CALC_KEY_ROWS          5
#define MP_CALC_KEY_COLS          4
#define MP_CALC_KEY_COUNT         (MP_CALC_KEY_ROWS * MP_CALC_KEY_COLS)

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

typedef enum {
    HIT_NONE = 0,
    HIT_COPY_BTN,
    HIT_RESULT_COPY,
    HIT_INSERT_BTN,
    HIT_CHIP,
    HIT_KEYPAD
} CalcHitKind;

typedef struct {
    CalcHitKind kind;
    int         index;
} CalcHit;

typedef struct {
    RECT   rc;
    size_t var_index;
    char   name[40];
    char   label[72];
    bool   is_ans;
} CalcChip;

typedef struct {
    const wchar_t *label;
    const char    *insert_text; /* NULL for special actions */
    int            kind;        /* 0=digit, 1=operator, 2=equals */
} CalcKeyDef;

/* Exact 1:1 Electron 5x4 keypad layout (src/main.js) */
static const CalcKeyDef k_keypad[MP_CALC_KEY_COUNT] = {
    { L"C",      NULL, 1 }, { L"%",      "%",  1 }, { L"\x232B", NULL, 1 }, { L"\x00F7", "/",  1 },
    { L"7",      "7",  0 }, { L"8",      "8",  0 }, { L"9",      "9",  0 }, { L"\x00D7", "*",  1 },
    { L"4",      "4",  0 }, { L"5",      "5",  0 }, { L"6",      "6",  0 }, { L"\x2212", "-",  1 },
    { L"1",      "1",  0 }, { L"2",      "2",  0 }, { L"3",      "3",  0 }, { L"+",      "+",  1 },
    { L"\x00B1", NULL, 1 }, { L"0",      "0",  0 }, { L".",      ".",  0 }, { L"=",      NULL, 2 }
};

#define KEY_IDX_CLEAR     0
#define KEY_IDX_PERCENT   1
#define KEY_IDX_BACKSPACE 2
#define KEY_IDX_NEGATE    16
#define KEY_IDX_EQUALS    19

struct MpCalcPane {
    HWND                hwnd;
    HWND                parent;
    HINSTANCE           hinst;
    MpPalette           pal;
    MpFonts             fonts;
    MpCalcPaneCallbacks cbs;

    MpCalcState         calc;

    HWND                edit_expr;
    WNDPROC             orig_edit_proc;
    HBRUSH              edit_brush;
    HFONT               expr_font;

    /* Vertical scroll state for compact cards */
    int                 scroll_y;
    int                 content_h;

    /* Reusable offscreen backbuffer (zero GDI churn across repaints) */
    HDC                 bb_dc;
    HBITMAP             bb_bmp;
    HGDIOBJ             bb_old_bmp;
    int                 bb_w;
    int                 bb_h;

    /* Evaluation state: committed vs live preview */
    char                committed_result[128];
    bool                has_committed;

    char                preview_result[128];
    char                preview_error[128];
    bool                preview_valid;
    bool                preview_has_input;

    bool                input_dirty;
    bool                calc_after_equals;
    bool                suppress_change;
    bool                in_history_nav;
    bool                is_compact;

    /* Layout rects */
    RECT                rc_expr_box;
    RECT                rc_result_row;
    RECT                rc_copy_btn;
    RECT                rc_result_copy;
    RECT                rc_error_row;
    RECT                rc_chips_strip;
    RECT                rc_keypad[MP_CALC_KEY_COUNT];
    RECT                rc_insert_btn;
    bool                keypad_visible;

    CalcChip            chips[MP_CALC_MAX_VISIBLE_CHIPS];
    int                 chip_count;
    int                 chip_overflow;

    /* Pointer interaction state */
    CalcHit             hover;
    CalcHit             pressed;
    bool                tracking_mouse;
};

/* ============================================================================
 * Utilities & Resource Lifecycle
 * ============================================================================ */

static COLORREF calc_blend_rgb(COLORREF a, COLORREF b, int num, int den) {
    int r  = (GetRValue(a) * num + GetRValue(b) * (den - num)) / den;
    int g  = (GetGValue(a) * num + GetGValue(b) * (den - num)) / den;
    int bl = (GetBValue(a) * num + GetBValue(b) * (den - num)) / den;
    return RGB(r, g, bl);
}

static wchar_t *calc_utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

static char *calc_get_edit_utf8(HWND edit) {
    if (!edit) return mp_strdup("");
    int wlen = GetWindowTextLengthW(edit);
    if (wlen <= 0) return mp_strdup("");
    wchar_t *wbuf = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!wbuf) return mp_strdup("");
    int got = GetWindowTextW(edit, wbuf, wlen + 1);
    if (got < 0) got = 0;
    wbuf[got] = L'\0';
    char *u8 = mp_utf16_to_utf8((const uint16_t *)wbuf, (size_t)got, NULL);
    free(wbuf);
    return u8 ? u8 : mp_strdup("");
}

static void calc_set_edit_utf8(MpCalcPane *cp, const char *utf8, bool select_all) {
    if (!cp || !cp->edit_expr) return;
    wchar_t *w = calc_utf8_to_wide(utf8 ? utf8 : "");
    if (!w) return;
    cp->suppress_change = true;
    SetWindowTextW(cp->edit_expr, w);
    if (select_all) {
        SendMessageW(cp->edit_expr, EM_SETSEL, 0, -1);
    } else {
        int len = (int)wcslen(w);
        SendMessageW(cp->edit_expr, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    }
    cp->suppress_change = false;
    free(w);
}

static bool calc_is_blank(const char *s) {
    if (!s) return true;
    while (*s) {
        if (!isspace((unsigned char)*s)) return false;
        s++;
    }
    return true;
}

static void calc_free_backbuffer(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->bb_dc) {
        if (cp->bb_old_bmp) {
            SelectObject(cp->bb_dc, cp->bb_old_bmp);
            cp->bb_old_bmp = NULL;
        }
        if (cp->bb_bmp) {
            DeleteObject(cp->bb_bmp);
            cp->bb_bmp = NULL;
        }
        DeleteDC(cp->bb_dc);
        cp->bb_dc = NULL;
    }
    cp->bb_w = 0;
    cp->bb_h = 0;
}

static bool calc_ensure_backbuffer(MpCalcPane *cp, HDC hdc, int w, int h) {
    if (!cp || !hdc || w <= 0 || h <= 0) return false;
    if (cp->bb_dc && cp->bb_bmp && cp->bb_w == w && cp->bb_h == h) return true;
    calc_free_backbuffer(cp);
    HDC dc = CreateCompatibleDC(hdc);
    if (!dc) return false;
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    if (!bmp) {
        DeleteDC(dc);
        return false;
    }
    HGDIOBJ old_bmp = SelectObject(dc, bmp);
    if (!old_bmp) {
        DeleteObject(bmp);
        DeleteDC(dc);
        return false;
    }
    cp->bb_dc = dc;
    cp->bb_bmp = bmp;
    cp->bb_old_bmp = old_bmp;
    cp->bb_w = w;
    cp->bb_h = h;
    return true;
}

static void calc_free_local_fonts(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->expr_font) {
        DeleteObject(cp->expr_font);
        cp->expr_font = NULL;
    }
}

static void calc_rebuild_resources(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->edit_brush) {
        DeleteObject(cp->edit_brush);
        cp->edit_brush = NULL;
    }
    cp->edit_brush = CreateSolidBrush(cp->pal.bg);

    calc_free_local_fonts(cp);
    UINT dpi = cp->fonts.dpi ? cp->fonts.dpi : (cp->hwnd ? mp_os_get_dpi(cp->hwnd) : 96);
    LOGFONTW lf;
    if (cp->fonts.code && GetObjectW(cp->fonts.code, sizeof(lf), &lf) == sizeof(lf)) {
        lf.lfHeight = -mp_os_scale(13, dpi);
        lf.lfWeight = FW_NORMAL;
        cp->expr_font = CreateFontIndirectW(&lf);
    } else {
        memset(&lf, 0, sizeof(lf));
        lf.lfHeight         = -mp_os_scale(13, dpi);
        lf.lfWeight         = FW_NORMAL;
        lf.lfCharSet        = DEFAULT_CHARSET;
        lf.lfOutPrecision   = OUT_DEFAULT_PRECIS;
        lf.lfClipPrecision  = CLIP_DEFAULT_PRECIS;
        lf.lfQuality        = CLEARTYPE_QUALITY;
        lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
        wcsncpy(lf.lfFaceName, L"Consolas", LF_FACESIZE - 1);
        cp->expr_font = CreateFontIndirectW(&lf);
    }
}

static bool calc_copy_utf8_to_clipboard(HWND owner, const char *utf8) {
    if (!utf8 || !utf8[0]) return false;
    size_t wlen = 0;
    wchar_t *wide = (wchar_t *)mp_utf8_to_utf16(utf8, strlen(utf8), &wlen);
    if (!wide) return false;

    size_t bytes = (wlen + 1) * sizeof(wchar_t);
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hmem) {
        free(wide);
        return false;
    }
    if (GlobalSize(hmem) < bytes) {
        GlobalFree(hmem);
        free(wide);
        return false;
    }
    void *dst = GlobalLock(hmem);
    if (!dst) {
        GlobalFree(hmem);
        free(wide);
        return false;
    }
    memcpy(dst, wide, bytes);
    GlobalUnlock(hmem);
    free(wide);

    if (!OpenClipboard(owner)) {
        GlobalFree(hmem);
        return false;
    }
    if (!EmptyClipboard()) {
        CloseClipboard();
        GlobalFree(hmem);
        return false;
    }
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        CloseClipboard();
        GlobalFree(hmem);
        return false;
    }
    CloseClipboard();
    return true;
}

static bool calc_hit_eq(CalcHit a, CalcHit b) {
    return a.kind == b.kind && a.index == b.index;
}

/* ============================================================================
 * Evaluation Helpers (Live Preview vs Commit)
 * ============================================================================ */

static const char *calc_current_valid_result(const MpCalcPane *cp) {
    if (!cp) return NULL;
    if (cp->preview_has_input) {
        if (cp->preview_valid && cp->preview_result[0]) return cp->preview_result;
        return NULL;
    }
    if (cp->has_committed && cp->committed_result[0]) return cp->committed_result;
    return NULL;
}

static const char *calc_display_result_text(const MpCalcPane *cp) {
    if (!cp) return "0";
    if (cp->preview_has_input && cp->preview_valid && cp->preview_result[0]) {
        return cp->preview_result;
    }
    if (cp->has_committed && cp->committed_result[0]) {
        return cp->committed_result;
    }
    return "0";
}

static bool calc_has_error(const MpCalcPane *cp) {
    return cp && cp->preview_has_input && !cp->preview_valid && cp->preview_error[0] != '\0';
}

static void calc_layout(MpCalcPane *cp);

static void calc_eval_preview_from_text(MpCalcPane *cp, const char *expr) {
    if (!cp) return;
    bool had_err = calc_has_error(cp);
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;

    if (calc_is_blank(expr)) {
        cp->preview_has_input = false;
        if (had_err) calc_layout(cp);
        return;
    }

    cp->preview_has_input = true;
    MpCalcResult res;
    memset(&res, 0, sizeof(res));
    if (mp_calc_eval(&cp->calc, expr, false, &res) && res.valid && res.formatted[0]) {
        snprintf(cp->preview_result, sizeof(cp->preview_result), "%s", res.formatted);
        cp->preview_valid = true;
    } else {
        snprintf(cp->preview_error, sizeof(cp->preview_error), "%s",
                 res.error[0] ? res.error : "Enter a valid number or expression.");
        cp->preview_valid = false;
    }
    if (had_err != calc_has_error(cp)) {
        calc_layout(cp);
    }
}

static void calc_eval_preview(MpCalcPane *cp) {
    if (!cp) return;
    char *expr = calc_get_edit_utf8(cp->edit_expr);
    calc_eval_preview_from_text(cp, expr);
    free(expr);
}

static bool calc_commit_expr(MpCalcPane *cp, const char *expr) {
    if (!cp) return false;
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;

    if (calc_is_blank(expr)) {
        cp->preview_has_input = false;
        cp->input_dirty = false;
        cp->calc_after_equals = false;
        calc_layout(cp);
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return false;
    }

    cp->preview_has_input = true;
    MpCalcResult res;
    memset(&res, 0, sizeof(res));
    if (mp_calc_eval(&cp->calc, expr, true, &res) && res.valid && res.formatted[0]) {
        snprintf(cp->committed_result, sizeof(cp->committed_result), "%s", res.formatted);
        snprintf(cp->preview_result, sizeof(cp->preview_result), "%s", res.formatted);
        cp->has_committed = true;
        cp->preview_valid = true;
        cp->input_dirty = false;
        cp->calc_after_equals = true;
        mp_calc_history_reset_nav(&cp->calc);
        calc_layout(cp);
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return true;
    }

    snprintf(cp->preview_error, sizeof(cp->preview_error), "%s",
             res.error[0] ? res.error : "Enter a valid number or expression.");
    cp->preview_valid = false;
    calc_layout(cp);
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
    return false;
}

static bool calc_commit_current(MpCalcPane *cp) {
    if (!cp) return false;
    char *expr = calc_get_edit_utf8(cp->edit_expr);
    bool ok = calc_commit_expr(cp, expr);
    free(expr);
    return ok;
}

static void calc_insert_into_edit(MpCalcPane *cp, const char *text) {
    if (!cp || !cp->edit_expr || !text || !text[0]) return;
    wchar_t *w = calc_utf8_to_wide(text);
    if (!w) return;
    SendMessageW(cp->edit_expr, EM_REPLACESEL, TRUE, (LPARAM)w);
    free(w);
    SetFocus(cp->edit_expr);
}

static void calc_insert_var_chip(MpCalcPane *cp, const char *var_name) {
    if (!cp || !cp->edit_expr || !var_name || !var_name[0]) return;
    if (cp->calc_after_equals) {
        cp->calc_after_equals = false;
        cp->input_dirty = true;
        mp_calc_history_reset_nav(&cp->calc);
        calc_set_edit_utf8(cp, var_name, false);
        calc_eval_preview_from_text(cp, var_name);
        SetFocus(cp->edit_expr);
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return;
    }
    calc_insert_into_edit(cp, var_name);
}

static void calc_insert_keypad_token(MpCalcPane *cp, const char *text, bool is_digit) {
    if (!cp || !cp->edit_expr || !text || !text[0]) return;
    if (cp->calc_after_equals) {
        cp->calc_after_equals = false;
        cp->input_dirty = true;
        mp_calc_history_reset_nav(&cp->calc);
        if (is_digit) {
            calc_set_edit_utf8(cp, text, false);
            calc_eval_preview_from_text(cp, text);
        } else {
            char base[128];
            double ans = 0.0;
            if (mp_calc_get_var(&cp->calc, "ans", &ans) && mp_format_number(ans, base, sizeof(base))) {
                /* use numeric ans value */
            } else if (cp->has_committed && cp->committed_result[0]) {
                snprintf(base, sizeof(base), "%s", cp->committed_result);
            } else {
                snprintf(base, sizeof(base), "0");
            }
            char next[160];
            snprintf(next, sizeof(next), "%.127s%.31s", base, text);
            calc_set_edit_utf8(cp, next, false);
            calc_eval_preview_from_text(cp, next);
        }
        SetFocus(cp->edit_expr);
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return;
    }
    calc_insert_into_edit(cp, text);
}

static void calc_backspace_edit(MpCalcPane *cp) {
    if (!cp || !cp->edit_expr) return;
    cp->calc_after_equals = false;
    DWORD sel_start = 0, sel_end = 0;
    SendMessageW(cp->edit_expr, EM_GETSEL, (WPARAM)&sel_start, (LPARAM)&sel_end);
    if (sel_start == sel_end && sel_start > 0) {
        SendMessageW(cp->edit_expr, EM_SETSEL, (WPARAM)(sel_start - 1), (LPARAM)sel_end);
    }
    SendMessageW(cp->edit_expr, EM_REPLACESEL, TRUE, (LPARAM)L"");
    SetFocus(cp->edit_expr);
}

static bool calc_is_wrapped_negation(const char *s, size_t len) {
    if (!s || len < 4 || s[0] != '-' || s[1] != '(' || s[len - 1] != ')') return false;
    int depth = 0;
    for (size_t i = 1; i < len; i++) {
        if (s[i] == '(') {
            depth++;
        } else if (s[i] == ')') {
            depth--;
            if (depth == 0 && i < len - 1) return false;
        }
    }
    return depth == 0;
}

static void calc_negate_edit(MpCalcPane *cp) {
    if (!cp || !cp->edit_expr) return;
    char *cur = calc_get_edit_utf8(cp->edit_expr);
    if (!cur) return;
    size_t len = strlen(cur);
    char *next = NULL;
    if (calc_is_wrapped_negation(cur, len)) {
        next = mp_strdup_n(cur + 2, len - 3);
    } else {
        const char *inner = (len > 0) ? cur : "0";
        size_t cap = strlen(inner) + 4;
        next = (char *)malloc(cap);
        if (next) snprintf(next, cap, "-(%s)", inner);
    }
    free(cur);
    if (!next) return;

    cp->calc_after_equals = false;
    cp->input_dirty = true;
    mp_calc_history_reset_nav(&cp->calc);
    calc_set_edit_utf8(cp, next, false);
    calc_eval_preview_from_text(cp, next);
    free(next);
    SetFocus(cp->edit_expr);
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
}

static void calc_clear_entry(MpCalcPane *cp) {
    if (!cp) return;
    calc_set_edit_utf8(cp, "", false);
    snprintf(cp->committed_result, sizeof(cp->committed_result), "0");
    cp->has_committed = true;
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;
    cp->preview_has_input = false;
    cp->input_dirty = false;
    cp->calc_after_equals = false;
    mp_calc_history_reset_nav(&cp->calc);
    calc_layout(cp);
    if (cp->edit_expr) SetFocus(cp->edit_expr);
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
}

static void calc_history_step(MpCalcPane *cp, int direction) {
    if (!cp || !cp->edit_expr) return;
    char *cur = calc_get_edit_utf8(cp->edit_expr);
    MpBuf recalled;
    mp_buf_init(&recalled);
    if (mp_calc_history_recall(&cp->calc, direction, cur ? cur : "", &recalled)) {
        cp->in_history_nav = true;
        calc_set_edit_utf8(cp, recalled.data ? recalled.data : "", false);
        cp->in_history_nav = false;
        cp->calc_after_equals = false;
        cp->input_dirty = true;
        calc_eval_preview_from_text(cp, recalled.data ? recalled.data : "");
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
    }
    mp_buf_free(&recalled);
    free(cur);
}

/* ============================================================================
 * Responsive Layout (Exact 1:1 Electron Floating Card + Compact 170dp Parity)
 * ============================================================================ */

static void calc_build_chips(MpCalcPane *cp, UINT dpi) {
    cp->chip_count = 0;
    cp->chip_overflow = 0;
    if (!cp || IsRectEmpty(&cp->rc_chips_strip) || cp->calc.var_count == 0) return;

    HDC hdc = GetDC(cp->hwnd);
    if (!hdc) return;
    HFONT cf = cp->fonts.ui_tiny ? cp->fonts.ui_tiny : cp->fonts.ui_small;
    HGDIOBJ old_font = SelectObject(hdc, cf);

    /* Order: `ans` first (if present), then all user variables */
    size_t order[MP_CALC_MAX_VISIBLE_CHIPS];
    int order_count = 0;
    for (size_t i = 0; i < cp->calc.var_count && order_count < MP_CALC_MAX_VISIBLE_CHIPS; i++) {
        if (cp->calc.vars[i].name && strcmp(cp->calc.vars[i].name, "ans") == 0) {
            order[order_count++] = i;
            break;
        }
    }
    for (size_t i = 0; i < cp->calc.var_count && order_count < MP_CALC_MAX_VISIBLE_CHIPS; i++) {
        if (cp->calc.vars[i].name && strcmp(cp->calc.vars[i].name, "ans") != 0) {
            order[order_count++] = i;
        }
    }

    int x = cp->rc_chips_strip.left;
    int right_lim = cp->rc_chips_strip.right;
    int top = cp->rc_chips_strip.top;
    int bot = cp->rc_chips_strip.bottom;
    int pad_x = mp_os_scale(7, dpi);
    int gap_x = mp_os_scale(4, dpi);
    int max_pill_w = mp_os_scale(140, dpi);
    int min_pill_w = mp_os_scale(32, dpi);

    for (int k = 0; k < order_count; k++) {
        size_t vi = order[k];
        const MpCalcVar *v = &cp->calc.vars[vi];
        if (!v->name || !v->name[0]) continue;

        char num_str[48];
        if (!mp_format_number(v->value, num_str, sizeof(num_str))) {
            snprintf(num_str, sizeof(num_str), "0");
        }

        char label[72];
        snprintf(label, sizeof(label), "%s = %s", v->name, num_str);

        wchar_t *wlbl = calc_utf8_to_wide(label);
        SIZE sz = { 0, 0 };
        if (wlbl) {
            GetTextExtentPoint32W(hdc, wlbl, (int)wcslen(wlbl), &sz);
            free(wlbl);
        }

        int pill_w = sz.cx + pad_x * 2;
        if (pill_w < min_pill_w) pill_w = min_pill_w;
        if (pill_w > max_pill_w) pill_w = max_pill_w;

        if (x + pill_w > right_lim) {
            int rem = right_lim - x;
            if (cp->chip_count == 0 && rem >= min_pill_w) {
                pill_w = rem;
            } else {
                cp->chip_overflow = (int)cp->calc.var_count - cp->chip_count;
                break;
            }
        }

        CalcChip *ch = &cp->chips[cp->chip_count++];
        SetRect(&ch->rc, x, top, x + pill_w, bot);
        ch->var_index = vi;
        snprintf(ch->name, sizeof(ch->name), "%s", v->name);
        snprintf(ch->label, sizeof(ch->label), "%s", label);
        ch->is_ans = (strcmp(v->name, "ans") == 0);

        x += pill_w + gap_x;
        if (x >= right_lim) {
            cp->chip_overflow = (int)cp->calc.var_count - cp->chip_count;
            break;
        }
    }

    SelectObject(hdc, old_font);
    ReleaseDC(cp->hwnd, hdc);
}

static void calc_offset_rect_y(RECT *r, int dy) {
    if (r && !IsRectEmpty(r) && dy != 0) {
        OffsetRect(r, 0, dy);
    }
}

static void calc_layout(MpCalcPane *cp) {
    if (!cp || !cp->hwnd) return;
    RECT rc;
    GetClientRect(cp->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    UINT dpi = mp_os_get_dpi(cp->hwnd);

    SetRectEmpty(&cp->rc_expr_box);
    SetRectEmpty(&cp->rc_result_row);
    SetRectEmpty(&cp->rc_copy_btn);
    SetRectEmpty(&cp->rc_result_copy);
    SetRectEmpty(&cp->rc_error_row);
    SetRectEmpty(&cp->rc_chips_strip);
    SetRectEmpty(&cp->rc_insert_btn);
    for (int i = 0; i < MP_CALC_KEY_COUNT; i++) SetRectEmpty(&cp->rc_keypad[i]);
    cp->keypad_visible = false;
    cp->chip_count = 0;
    cp->chip_overflow = 0;
    cp->content_h = 0;

    if (w <= 4 || h <= 4) {
        cp->scroll_y = 0;
        if (cp->edit_expr) ShowWindow(cp->edit_expr, SW_HIDE);
        return;
    }

    bool compact = (h < mp_os_scale(220, dpi));
    cp->is_compact = compact;

    bool has_chips = (cp->calc.var_count > 0);
    bool has_err   = calc_has_error(cp);

    int margin_x = mp_os_scale(12, dpi);
    if (margin_x * 2 + 48 > w) margin_x = mp_os_scale(6, dpi);
    if (margin_x * 2 + 24 > w) margin_x = 3;

    int pad_top  = mp_os_scale(compact ? 3 : 9, dpi);
    int pad_bot  = mp_os_scale(compact ? 3 : 8, dpi);

    /* Measure fixed-DPI expression & keypad font heights so text never clips or collides */
    int expr_font_h = mp_os_scale(15, dpi);
    int key_font_h  = mp_os_scale(compact ? 11 : 13, dpi);
    {
        HDC hdc_m = GetDC(cp->hwnd);
        if (hdc_m) {
            HFONT ef = cp->expr_font ? cp->expr_font : cp->fonts.ui;
            if (ef) {
                HGDIOBJ of = SelectObject(hdc_m, ef);
                TEXTMETRICW tm;
                memset(&tm, 0, sizeof(tm));
                if (GetTextMetricsW(hdc_m, &tm) && tm.tmHeight > 0) expr_font_h = tm.tmHeight;
                SelectObject(hdc_m, of);
            }
            HFONT kf = (compact && cp->fonts.ui_small) ? cp->fonts.ui_small : cp->fonts.ui;
            if (kf) {
                HGDIOBJ of = SelectObject(hdc_m, kf);
                TEXTMETRICW tm;
                memset(&tm, 0, sizeof(tm));
                if (GetTextMetricsW(hdc_m, &tm) && tm.tmHeight > 0) key_font_h = tm.tmHeight;
                SelectObject(hdc_m, of);
            }
            ReleaseDC(cp->hwnd, hdc_m);
        }
    }

    int expr_h   = mp_os_scale(compact ? 22 : 29, dpi);
    if (expr_h < expr_font_h + 4 && !compact) expr_h = expr_font_h + 4;
    if (expr_h < expr_font_h + 2) expr_h = expr_font_h + 2;
    int res_h    = compact ? mp_os_scale(24, dpi)
                           : mp_os_scale(has_chips ? 36 : 42, dpi);
    int err_h    = has_err ? mp_os_scale(compact ? 11 : 14, dpi)
                           : (compact ? 0 : mp_os_scale(2, dpi));
    int chip_h   = has_chips ? mp_os_scale(compact ? 18 : 20, dpi) : 0;
    int chip_gap = has_chips ? mp_os_scale(compact ? 2 : 4, dpi) : 0;
    int ins_h    = mp_os_scale(compact ? 21 : 30, dpi);
    int ins_gap  = mp_os_scale(compact ? 2 : 6, dpi);
    int kp_gap   = mp_os_scale(compact ? 2 : 3, dpi);
    int top_gap  = mp_os_scale(compact ? 1 : 4, dpi);
    int kp_top_g = mp_os_scale(compact ? 1 : 3, dpi);

    /* Keep keypad rows readable (never crush below max(17dp, key_font_h + 4)) */
    int min_row_h = mp_os_scale(17, dpi);
    if (key_font_h + 4 > min_row_h) min_row_h = key_font_h + 4;

    bool allow_keypad = (h >= mp_os_scale(130, dpi)) && ((w - margin_x * 2) >= mp_os_scale(80, dpi));

    int left  = margin_x;
    int right = w - margin_x;
    if (right < left + 20) { left = 2; right = w - 2; }

    int y = pad_top;

    /* 1. Expression input box (#calc-expression) */
    SetRect(&cp->rc_expr_box, left, y, right, y + expr_h);
    y += expr_h + top_gap;

    /* 2. Result row (.calc-result-row): left 24x24 copy button + right big result */
    int copy_inset = mp_os_scale(10, dpi);
    int copy_sz = mp_os_scale(compact ? 20 : 24, dpi);
    if (copy_sz > res_h) copy_sz = res_h;
    if (copy_sz < 14) copy_sz = 14;
    int copy_y = y + (res_h - copy_sz) / 2;
    SetRect(&cp->rc_result_row, copy_inset, y, w - mp_os_scale(4, dpi), y + res_h);
    SetRect(&cp->rc_copy_btn, copy_inset, copy_y, copy_inset + copy_sz, copy_y + copy_sz);
    int res_left = cp->rc_copy_btn.right + mp_os_scale(4, dpi);
    int res_right = w - mp_os_scale(compact ? 12 : 16, dpi);
    if (res_right < res_left + 16) res_right = right;
    SetRect(&cp->rc_result_copy, res_left, y, res_right, y + res_h);
    y += res_h;

    /* 3. Thin right-aligned error line (#calc-error, collapses to 0-2px when empty) */
    if (err_h > 0) {
        int err_pad = mp_os_scale(15, dpi);
        int er_l = (err_pad < left) ? err_pad : left;
        int er_r = (w - err_pad > er_l + 16) ? (w - err_pad) : right;
        SetRect(&cp->rc_error_row, er_l, y, er_r, y + err_h);
        y += err_h;
    }

    /* 4. Variable chip strip (#calc-vars, hidden 0px when no vars) */
    if (has_chips && chip_h > 0) {
        SetRect(&cp->rc_chips_strip, left, y, right, y + chip_h);
        y += chip_h + chip_gap;
    }

    /* 5. Exact 5x4 Keypad (#calc-keys): always readable height, scrolling card vertically if compact */
    int ins_top = y + ins_gap;
    if (allow_keypad) {
        cp->keypad_visible = true;
        int kp_top = y + (has_chips ? 0 : kp_top_g);
        int fit_avail_h = (h - pad_bot - ins_h - ins_gap) - kp_top;
        int kw_total = right - left;
        int cell_w = (kw_total - kp_gap * (MP_CALC_KEY_COLS - 1)) / MP_CALC_KEY_COLS;
        int cell_h = (fit_avail_h - kp_gap * (MP_CALC_KEY_ROWS - 1)) / MP_CALC_KEY_ROWS;
        int target_row_h = compact ? mp_os_scale(17, dpi)
                                   : mp_os_scale(has_chips ? 24 : 26, dpi);
        if (target_row_h < min_row_h) target_row_h = min_row_h;
        if (cell_h > target_row_h) cell_h = target_row_h;
        if (cell_h < min_row_h) cell_h = min_row_h;
        if (cell_w < 12) cell_w = 12;

        for (int r = 0; r < MP_CALC_KEY_ROWS; r++) {
            int ry = kp_top + r * (cell_h + kp_gap);
            for (int c = 0; c < MP_CALC_KEY_COLS; c++) {
                int cx = left + c * (cell_w + kp_gap);
                int cr = (c == MP_CALC_KEY_COLS - 1) ? right : (cx + cell_w);
                SetRect(&cp->rc_keypad[r * MP_CALC_KEY_COLS + c], cx, ry, cr, ry + cell_h);
            }
        }
        int kp_used_bot = kp_top + MP_CALC_KEY_ROWS * cell_h + (MP_CALC_KEY_ROWS - 1) * kp_gap;
        ins_top = kp_used_bot + ins_gap;
    } else if (h - pad_bot - ins_h > ins_top) {
        ins_top = h - pad_bot - ins_h;
    }

    /* 6. Full-width Bottom Insert Button (#calc-insert) */
    SetRect(&cp->rc_insert_btn, left, ins_top, right, ins_top + ins_h);
    cp->content_h = ins_top + ins_h + pad_bot;

    /* Clamp vertical scroll offset (overflow-y: auto parity) */
    int max_scroll = cp->content_h - h;
    if (max_scroll <= 0) {
        cp->scroll_y = 0;
    } else {
        if (cp->scroll_y < 0) cp->scroll_y = 0;
        if (cp->scroll_y > max_scroll) cp->scroll_y = max_scroll;
    }

    if (cp->scroll_y != 0) {
        int dy = -cp->scroll_y;
        calc_offset_rect_y(&cp->rc_expr_box, dy);
        calc_offset_rect_y(&cp->rc_result_row, dy);
        calc_offset_rect_y(&cp->rc_copy_btn, dy);
        calc_offset_rect_y(&cp->rc_result_copy, dy);
        calc_offset_rect_y(&cp->rc_error_row, dy);
        calc_offset_rect_y(&cp->rc_chips_strip, dy);
        for (int i = 0; i < MP_CALC_KEY_COUNT; i++) {
            calc_offset_rect_y(&cp->rc_keypad[i], dy);
        }
        calc_offset_rect_y(&cp->rc_insert_btn, dy);
    }

    if (has_chips && !IsRectEmpty(&cp->rc_chips_strip)) {
        calc_build_chips(cp, dpi);
    }

    if (cp->edit_expr) {
        int inset_x = mp_os_scale(compact ? 6 : 9, dpi);
        int box_h = cp->rc_expr_box.bottom - cp->rc_expr_box.top;
        int eh = (expr_font_h <= box_h - 2) ? expr_font_h : (box_h - 2);
        if (eh < 10) eh = 10;
        int inset_y = (box_h - eh) / 2;
        if (inset_y < 1) inset_y = 1;
        int ex = cp->rc_expr_box.left + inset_x;
        int ey = cp->rc_expr_box.top + inset_y;
        int ew = (cp->rc_expr_box.right - cp->rc_expr_box.left) - inset_x * 2;
        if (ew < 8) ew = 8;
        MoveWindow(cp->edit_expr, ex, ey, ew, eh, TRUE);
        int bdr_inset = mp_os_scale(1, dpi);
        if (bdr_inset < 1) bdr_inset = 1;
        bool edit_vis = (ey + eh > bdr_inset) && (ey < h - bdr_inset);
        ShowWindow(cp->edit_expr, edit_vis ? SW_SHOW : SW_HIDE);
    }
}

static void calc_handle_wheel(MpCalcPane *cp, WPARAM wParam) {
    if (!cp || !cp->hwnd) return;
    RECT rc;
    GetClientRect(cp->hwnd, &rc);
    int h = rc.bottom - rc.top;
    int max_scroll = cp->content_h - h;
    if (max_scroll <= 0) {
        if (cp->scroll_y != 0) {
            cp->scroll_y = 0;
            calc_layout(cp);
            InvalidateRect(cp->hwnd, NULL, FALSE);
        }
        return;
    }
    int delta = GET_WHEEL_DELTA_WPARAM(wParam);
    UINT dpi = mp_os_get_dpi(cp->hwnd);
    int step = mp_os_scale(28, dpi);
    if (step < 12) step = 12;
    int dy = -(delta * step) / WHEEL_DELTA;
    if (dy == 0) dy = (delta > 0) ? -step : step;
    int next = cp->scroll_y + dy;
    if (next < 0) next = 0;
    if (next > max_scroll) next = max_scroll;
    if (next != cp->scroll_y) {
        cp->scroll_y = next;
        calc_layout(cp);
        InvalidateRect(cp->hwnd, NULL, FALSE);
    }
}

/* ============================================================================
 * Hit Testing
 * ============================================================================ */

static CalcHit calc_hit_test(const MpCalcPane *cp, POINT pt) {
    CalcHit none = { HIT_NONE, -1 };
    if (!cp) return none;

    if (!IsRectEmpty(&cp->rc_copy_btn) && PtInRect(&cp->rc_copy_btn, pt)) {
        CalcHit h = { HIT_COPY_BTN, 0 };
        return h;
    }
    if (!IsRectEmpty(&cp->rc_result_copy) && PtInRect(&cp->rc_result_copy, pt)) {
        CalcHit h = { HIT_RESULT_COPY, 0 };
        return h;
    }
    if (!IsRectEmpty(&cp->rc_insert_btn) && PtInRect(&cp->rc_insert_btn, pt)) {
        CalcHit h = { HIT_INSERT_BTN, 0 };
        return h;
    }
    for (int i = 0; i < cp->chip_count; i++) {
        if (PtInRect(&cp->chips[i].rc, pt)) {
            CalcHit h = { HIT_CHIP, i };
            return h;
        }
    }
    if (cp->keypad_visible) {
        for (int i = 0; i < MP_CALC_KEY_COUNT; i++) {
            if (!IsRectEmpty(&cp->rc_keypad[i]) && PtInRect(&cp->rc_keypad[i], pt)) {
                CalcHit h = { HIT_KEYPAD, i };
                return h;
            }
        }
    }
    return none;
}

/* ============================================================================
 * Vector Icon Helpers (Zero Missing-Glyph Tofu on WinXP..Win11, Zero GDI Leaks)
 * ============================================================================ */

static void calc_draw_copy_icon(HDC hdc, const RECT *btn_rc, COLORREF bg, COLORREF fg, UINT dpi) {
    int cx = (btn_rc->left + btn_rc->right) / 2;
    int cy = (btn_rc->top + btn_rc->bottom) / 2;
    int bw = mp_os_scale(7, dpi);
    int bh = mp_os_scale(8, dpi);
    int off = mp_os_scale(3, dpi);
    if (bw < 5) bw = 5;
    if (bh < 6) bh = 6;
    if (off < 2) off = 2;

    int total_w = bw + off;
    int total_h = bh + off;
    int x0 = cx - total_w / 2;
    int y0 = cy - total_h / 2;

    RECT back_rc  = { x0, y0, x0 + bw, y0 + bh };
    RECT front_rc = { x0 + off, y0 + off, x0 + off + bw, y0 + off + bh };
    mp_draw_rect_border(hdc, &back_rc, fg);
    mp_fill_rect(hdc, &front_rc, bg);
    mp_draw_rect_border(hdc, &front_rc, fg);
}

static void calc_draw_backspace_icon(HDC hdc, const RECT *key_rc, COLORREF fg, UINT dpi) {
    int cx = (key_rc->left + key_rc->right) / 2;
    int cy = (key_rc->top + key_rc->bottom) / 2;
    int kh = key_rc->bottom - key_rc->top;
    int kw = key_rc->right - key_rc->left;

    int iw = mp_os_scale(13, dpi);
    int ih = mp_os_scale(9, dpi);
    if (ih > kh - 6) ih = kh - 6;
    if (iw > kw - 8) iw = kw - 8;
    if (ih < 6) ih = 6;
    if (iw < 9) iw = 9;
    int tip = ih / 2;

    int left = cx - iw / 2;
    int right = left + iw;
    int top = cy - ih / 2;
    int bot = top + ih;

    POINT poly[6];
    poly[0].x = left;       poly[0].y = cy;
    poly[1].x = left + tip; poly[1].y = top;
    poly[2].x = right;      poly[2].y = top;
    poly[3].x = right;      poly[3].y = bot;
    poly[4].x = left + tip; poly[4].y = bot;
    poly[5].x = left;       poly[5].y = cy;

    HPEN pen = CreatePen(PS_SOLID, 1, fg);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    Polyline(hdc, poly, 6);

    /* Small 'x' inside the right box portion */
    int x_cx = (left + tip + right) / 2;
    int xr = ih / 4;
    if (xr < 2) xr = 2;
    MoveToEx(hdc, x_cx - xr, cy - xr, NULL);
    LineTo(hdc, x_cx + xr + 1, cy + xr + 1);
    MoveToEx(hdc, x_cx + xr, cy - xr, NULL);
    LineTo(hdc, x_cx - xr - 1, cy + xr + 1);

    SelectObject(hdc, old_pen);
    DeleteObject(pen);
}

/* ============================================================================
 * Double-Buffered GDI Painting (Zero Leaks)
 * ============================================================================ */

static void calc_paint(MpCalcPane *cp) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(cp->hwnd, &ps);
    RECT rc;
    GetClientRect(cp->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(cp->hwnd, &ps);
        return;
    }

    if (!calc_ensure_backbuffer(cp, hdc, w, h)) {
        EndPaint(cp->hwnd, &ps);
        return;
    }

    HDC mem = cp->bb_dc;
    UINT dpi = mp_os_get_dpi(cp->hwnd);
    int card_rad = mp_os_scale(6, dpi);
    int ctrl_rad = mp_os_scale(4, dpi);

    /* 1. Floating card chrome: pre-fill with line_strong so clipped rounded corners have 0 border gaps */
    mp_fill_rect(mem, &rc, cp->pal.line_strong);
    mp_draw_round_rect(mem, &rc, card_rad, cp->pal.panel, cp->pal.line_strong);

    int card_clip_saved = SaveDC(mem);
    int bdr_inset = mp_os_scale(1, dpi);
    if (bdr_inset < 1) bdr_inset = 1;
    IntersectClipRect(mem, bdr_inset, bdr_inset, w - bdr_inset, h - bdr_inset);

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ orig_font = SelectObject(mem, cp->fonts.ui);

    /* 2. Expression EDIT container box (#calc-expression) */
    if (!IsRectEmpty(&cp->rc_expr_box)) {
        HWND focused = GetFocus();
        COLORREF bdr = (focused == cp->edit_expr) ? cp->pal.accent : cp->pal.line;
        mp_draw_round_rect(mem, &cp->rc_expr_box, ctrl_rad, cp->pal.bg, bdr);
    }

    /* 3. Result row (.calc-result-row): copy icon button + big right-aligned result */
    if (!IsRectEmpty(&cp->rc_copy_btn)) {
        CalcHit cpy_id = { HIT_COPY_BTN, 0 };
        bool cpy_press = calc_hit_eq(cp->pressed, cpy_id);
        bool cpy_hover = calc_hit_eq(cp->hover, cpy_id);
        COLORREF cpy_bg = cp->pal.panel;
        if (cpy_press) {
            cpy_bg = cp->pal.selected;
            mp_draw_round_rect(mem, &cp->rc_copy_btn, ctrl_rad, cpy_bg, cp->pal.accent);
        } else if (cpy_hover) {
            cpy_bg = cp->pal.hover;
            mp_draw_round_rect(mem, &cp->rc_copy_btn, ctrl_rad, cpy_bg, cp->pal.line);
        }
        COLORREF icon_fg = (cpy_hover || cpy_press) ? cp->pal.text : cp->pal.muted;
        calc_draw_copy_icon(mem, &cp->rc_copy_btn, cpy_bg, icon_fg, dpi);
    }

    if (!IsRectEmpty(&cp->rc_result_copy)) {
        const char *disp = calc_display_result_text(cp);
        HFONT rf = cp->is_compact ? cp->fonts.calc_result_compact : cp->fonts.calc_result;
        if (!rf) rf = cp->fonts.ui_bold;
        SelectObject(mem, rf);
        SetTextColor(mem, cp->pal.text);
        wchar_t *wd = calc_utf8_to_wide(disp);
        if (wd) {
            RECT rr = cp->rc_result_copy;
            DrawTextW(mem, wd, -1, &rr,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            free(wd);
        }
    }

    /* 4. Thin right-aligned error line (#calc-error) */
    if (!IsRectEmpty(&cp->rc_error_row) && calc_has_error(cp)) {
        SelectObject(mem, cp->fonts.ui_tiny ? cp->fonts.ui_tiny : cp->fonts.ui_small);
        SetTextColor(mem, cp->pal.danger);
        wchar_t *we = calc_utf8_to_wide(cp->preview_error);
        if (we) {
            RECT er = cp->rc_error_row;
            DrawTextW(mem, we, -1, &er,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            free(we);
        }
    }

    /* 5. Variable chip strip (#calc-vars, clipped strictly to strip bounds) */
    if (!IsRectEmpty(&cp->rc_chips_strip) && cp->chip_count > 0) {
        int saved = SaveDC(mem);
        IntersectClipRect(mem, cp->rc_chips_strip.left, cp->rc_chips_strip.top,
                          cp->rc_chips_strip.right, cp->rc_chips_strip.bottom);
        SelectObject(mem, cp->fonts.ui_tiny ? cp->fonts.ui_tiny : cp->fonts.ui_small);

        for (int i = 0; i < cp->chip_count; i++) {
            const CalcChip *ch = &cp->chips[i];
            CalcHit cid = { HIT_CHIP, i };
            bool pressed = calc_hit_eq(cp->pressed, cid);
            bool hovered = calc_hit_eq(cp->hover, cid);

            COLORREF fill, bdr, txt;
            if (pressed) {
                fill = cp->pal.selected;
                bdr  = cp->pal.accent;
                txt  = cp->pal.accent;
            } else if (hovered) {
                fill = cp->pal.accent_soft;
                bdr  = cp->pal.accent;
                txt  = cp->pal.accent;
            } else {
                fill = cp->pal.chrome;
                bdr  = cp->pal.line;
                txt  = cp->pal.text;
            }

            mp_draw_round_rect(mem, &ch->rc, ctrl_rad, fill, bdr);
            SetTextColor(mem, txt);
            RECT tr = ch->rc;
            tr.left  += mp_os_scale(4, dpi);
            tr.right -= mp_os_scale(4, dpi);
            wchar_t *wl = calc_utf8_to_wide(ch->label);
            if (wl) {
                DrawTextW(mem, wl, -1, &tr,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                free(wl);
            }
        }
        if (saved) RestoreDC(mem, saved);
    }

    /* 6. Exact Electron 5x4 Keypad (#calc-keys) */
    if (cp->keypad_visible) {
        HFONT kf_norm = (cp->is_compact && cp->fonts.ui_small) ? cp->fonts.ui_small : cp->fonts.ui;
        HFONT kf_eq   = (cp->is_compact && cp->fonts.ui_small_bold) ? cp->fonts.ui_small_bold : cp->fonts.ui_bold;
        if (!kf_eq) kf_eq = cp->fonts.ui_bold;

        for (int i = 0; i < MP_CALC_KEY_COUNT; i++) {
            const RECT *kr = &cp->rc_keypad[i];
            if (IsRectEmpty(kr)) continue;
            const CalcKeyDef *kd = &k_keypad[i];
            CalcHit kid = { HIT_KEYPAD, i };
            bool pressed = calc_hit_eq(cp->pressed, kid);
            bool hovered = calc_hit_eq(cp->hover, kid);

            COLORREF fill, bdr, txt;
            if (kd->kind == 2) { /* '=' equals primary button */
                fill = pressed ? cp->pal.selected : cp->pal.accent;
                bdr  = cp->pal.accent;
                txt  = pressed ? cp->pal.accent : cp->pal.bg;
            } else if (kd->kind == 1) { /* operator keys */
                fill = pressed ? cp->pal.selected : (hovered ? cp->pal.hover : cp->pal.chrome);
                bdr  = pressed ? cp->pal.accent : (hovered ? cp->pal.line_strong : cp->pal.line);
                txt  = cp->pal.accent;
            } else { /* digit keys 0-9 and . */
                fill = pressed ? cp->pal.selected : (hovered ? cp->pal.hover : cp->pal.bg);
                bdr  = pressed ? cp->pal.accent : (hovered ? cp->pal.line_strong : cp->pal.line);
                txt  = cp->pal.text;
            }

            mp_draw_round_rect(mem, kr, ctrl_rad, fill, bdr);
            if (i == KEY_IDX_BACKSPACE) {
                calc_draw_backspace_icon(mem, kr, txt, dpi);
            } else {
                SelectObject(mem, (kd->kind == 2) ? kf_eq : kf_norm);
                SetTextColor(mem, txt);
                RECT tr = *kr;
                DrawTextW(mem, kd->label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
    }

    /* 7. Full-width Bottom Insert Button (#calc-insert) */
    if (!IsRectEmpty(&cp->rc_insert_btn)) {
        CalcHit ins_id = { HIT_INSERT_BTN, 0 };
        bool disabled  = calc_has_error(cp);
        bool ins_press = calc_hit_eq(cp->pressed, ins_id) && !disabled;
        bool ins_hover = calc_hit_eq(cp->hover, ins_id) && !disabled;

        COLORREF subtle_bdr = calc_blend_rgb(cp->pal.accent, cp->pal.panel, 28, 100);
        COLORREF hover_bdr  = calc_blend_rgb(cp->pal.accent, cp->pal.panel, 55, 100);
        COLORREF fill = disabled  ? cp->pal.surface_subtle
                      : ins_press ? cp->pal.selected
                      : cp->pal.accent_soft;
        COLORREF bdr  = disabled  ? cp->pal.line
                      : ins_press ? cp->pal.accent
                      : ins_hover ? hover_bdr
                      : subtle_bdr;
        COLORREF txt  = disabled  ? cp->pal.muted : cp->pal.accent;

        mp_draw_round_rect(mem, &cp->rc_insert_btn, ctrl_rad, fill, bdr);

        HFONT hf_lbl  = cp->fonts.ui_small ? cp->fonts.ui_small : cp->fonts.ui;
        HFONT hf_hint = cp->fonts.ui_tiny  ? cp->fonts.ui_tiny  : hf_lbl;
        int pad_x = mp_os_scale(10, dpi);
        RECT ir = cp->rc_insert_btn;
        ir.left  += pad_x;
        ir.right -= pad_x;
        if (ir.right > ir.left) {
            const wchar_t *left_lbl  = L"\x2190 Insert result";
            const wchar_t *right_lbl = L"Alt+Shift+\x2190";
            SIZE sz_l = { 0, 0 }, sz_r = { 0, 0 };
            SelectObject(mem, hf_lbl);
            GetTextExtentPoint32W(mem, left_lbl, (int)wcslen(left_lbl), &sz_l);
            SelectObject(mem, hf_hint);
            GetTextExtentPoint32W(mem, right_lbl, (int)wcslen(right_lbl), &sz_r);
            int avail_w = ir.right - ir.left;
            bool show_hint = (avail_w >= sz_l.cx + sz_r.cx + mp_os_scale(8, dpi));

            SelectObject(mem, hf_lbl);
            SetTextColor(mem, txt);
            RECT lr = ir;
            if (show_hint) lr.right -= sz_r.cx + mp_os_scale(6, dpi);
            DrawTextW(mem, left_lbl, -1, &lr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            if (show_hint) {
                SelectObject(mem, hf_hint);
                SetTextColor(mem, cp->pal.muted);
                DrawTextW(mem, right_lbl, -1, &ir,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }
    }

    SelectObject(mem, orig_font);
    if (card_clip_saved) RestoreDC(mem, card_clip_saved);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    EndPaint(cp->hwnd, &ps);
}

/* ============================================================================
 * Click Actions & Subclassed EDIT Control
 * ============================================================================ */

static void calc_copy_current_result(MpCalcPane *cp) {
    if (!cp || calc_has_error(cp)) return;
    const char *res = calc_current_valid_result(cp);
    if (!res || !res[0]) res = "0";
    if (calc_copy_utf8_to_clipboard(cp->hwnd, res)) {
        if (cp->cbs.on_toast) cp->cbs.on_toast(cp->cbs.user_data, "Copied result");
    }
}

static void calc_activate_hit(MpCalcPane *cp, CalcHit hit) {
    if (!cp) return;
    switch (hit.kind) {
        case HIT_COPY_BTN:
        case HIT_RESULT_COPY:
            calc_copy_current_result(cp);
            if (cp->edit_expr) SetFocus(cp->edit_expr);
            break;
        case HIT_INSERT_BTN:
            mp_calc_pane_insert_result(cp);
            break;
        case HIT_CHIP:
            if (hit.index >= 0 && hit.index < cp->chip_count) {
                calc_insert_var_chip(cp, cp->chips[hit.index].name);
            }
            break;
        case HIT_KEYPAD:
            if (hit.index >= 0 && hit.index < MP_CALC_KEY_COUNT) {
                if (hit.index == KEY_IDX_CLEAR) {
                    calc_clear_entry(cp);
                } else if (hit.index == KEY_IDX_BACKSPACE) {
                    calc_backspace_edit(cp);
                } else if (hit.index == KEY_IDX_NEGATE) {
                    calc_negate_edit(cp);
                } else if (hit.index == KEY_IDX_EQUALS) {
                    calc_commit_current(cp);
                    if (cp->edit_expr) SetFocus(cp->edit_expr);
                } else if (k_keypad[hit.index].insert_text) {
                    bool is_digit = (k_keypad[hit.index].kind == 0);
                    calc_insert_keypad_token(cp, k_keypad[hit.index].insert_text, is_digit);
                }
            }
            break;
        default:
            break;
    }
}

static LRESULT CALLBACK calc_edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpCalcPane *cp = (MpCalcPane *)GetPropW(hwnd, L"MpCalcPanePtr");
    WNDPROC orig = cp ? cp->orig_edit_proc : DefWindowProcW;

    if (cp) {
        if (msg == WM_KEYDOWN) {
            if (wParam == VK_ESCAPE) {
                char *cur = calc_get_edit_utf8(cp->edit_expr);
                bool has_text = (cur && cur[0] != '\0');
                free(cur);
                if (has_text) {
                    calc_clear_entry(cp);
                } else if (cp->cbs.on_focus_editor) {
                    cp->cbs.on_focus_editor(cp->cbs.user_data);
                }
                return 0;
            }
            if (wParam == VK_RETURN) {
                bool is_numpad_enter = ((lParam & (1L << 24)) != 0);
                if (is_numpad_enter) {
                    mp_calc_pane_insert_result(cp);
                } else {
                    calc_commit_current(cp);
                }
                return 0;
            }
            if (wParam == VK_UP) {
                calc_history_step(cp, -1);
                return 0;
            }
            if (wParam == VK_DOWN) {
                calc_history_step(cp, +1);
                return 0;
            }
        } else if (msg == WM_MOUSEWHEEL) {
            calc_handle_wheel(cp, wParam);
            return 0;
        } else if (msg == WM_CHAR) {
            if (wParam == L'\r' || wParam == L'\n' || wParam == 0x1B) {
                return 0;
            }
        } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
            if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        } else if (msg == WM_NCDESTROY) {
            RemovePropW(hwnd, L"MpCalcPanePtr");
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
            cp->edit_expr = NULL;
            cp->orig_edit_proc = NULL;
        }
    }
    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK calc_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpCalcPane *cp = (MpCalcPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            cp = (MpCalcPane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cp);
            cp->hwnd = hwnd;

            calc_rebuild_resources(cp);

            cp->edit_expr = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_RIGHT | ES_AUTOHSCROLL,
                0, 0, 120, 22, hwnd, (HMENU)(intptr_t)ID_CALC_EXPR_EDIT, cp->hinst, NULL);
            if (cp->edit_expr) {
                HFONT ef = cp->expr_font ? cp->expr_font : cp->fonts.ui;
                SendMessageW(cp->edit_expr, WM_SETFONT, (WPARAM)ef, FALSE);
                SendMessageW(cp->edit_expr, EM_SETCUEBANNER,
                             mp_os_caps()->is_vista_plus ? TRUE : FALSE,
                             (LPARAM)L"Enter a calculation");
                SetPropW(cp->edit_expr, L"MpCalcPanePtr", (HANDLE)cp);
                cp->orig_edit_proc = (WNDPROC)SetWindowLongPtrW(
                    cp->edit_expr, GWLP_WNDPROC, (LONG_PTR)calc_edit_subclass_proc);
            }
            calc_layout(cp);
            return 0;
        }
        case WM_SIZE:
            if (cp) {
                calc_layout(cp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (cp) calc_paint(cp);
            return 0;
        case WM_CTLCOLOREDIT: {
            if (!cp) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, cp->pal.text);
            SetBkColor(hdc, cp->pal.bg);
            return (LRESULT)cp->edit_brush;
        }
        case WM_COMMAND: {
            if (!cp) break;
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == ID_CALC_EXPR_EDIT && code == EN_CHANGE && !cp->suppress_change) {
                if (!cp->in_history_nav) {
                    mp_calc_history_reset_nav(&cp->calc);
                }
                cp->calc_after_equals = false;
                cp->input_dirty = true;
                calc_eval_preview(cp);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_SETFOCUS:
            if (cp && cp->edit_expr) {
                SetFocus(cp->edit_expr);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (cp) {
                if (wParam == VK_ESCAPE) {
                    char *cur = calc_get_edit_utf8(cp->edit_expr);
                    bool has_text = (cur && cur[0] != '\0');
                    free(cur);
                    if (has_text) {
                        calc_clear_entry(cp);
                    } else if (cp->cbs.on_focus_editor) {
                        cp->cbs.on_focus_editor(cp->cbs.user_data);
                    }
                    return 0;
                }
                if (wParam == VK_RETURN) {
                    bool is_numpad_enter = ((lParam & (1L << 24)) != 0);
                    if (is_numpad_enter) mp_calc_pane_insert_result(cp);
                    else calc_commit_current(cp);
                    return 0;
                }
                if (wParam == VK_UP)   { calc_history_step(cp, -1); return 0; }
                if (wParam == VK_DOWN) { calc_history_step(cp, +1); return 0; }
            }
            break;
        case WM_MOUSEWHEEL:
            if (cp) {
                calc_handle_wheel(cp, wParam);
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            if (!cp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            if (!cp->tracking_mouse) {
                TRACKMOUSEEVENT tme;
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                tme.dwHoverTime = 0;
                TrackMouseEvent(&tme);
                cp->tracking_mouse = true;
            }
            CalcHit hit = calc_hit_test(cp, pt);
            if (!calc_hit_eq(hit, cp->hover)) {
                cp->hover = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (cp) {
                cp->tracking_mouse = false;
                if (cp->hover.kind != HIT_NONE) {
                    cp->hover.kind = HIT_NONE;
                    cp->hover.index = -1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!cp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            CalcHit hit = calc_hit_test(cp, pt);
            if (hit.kind != HIT_NONE) {
                cp->pressed = hit;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (cp->edit_expr) {
                SetFocus(cp->edit_expr);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!cp) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            CalcHit was = cp->pressed;
            cp->pressed.kind = HIT_NONE;
            cp->pressed.index = -1;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (was.kind != HIT_NONE && calc_hit_eq(calc_hit_test(cp, pt), was)) {
                calc_activate_hit(cp, was);
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (cp && cp->pressed.kind != HIT_NONE) {
                cp->pressed.kind = HIT_NONE;
                cp->pressed.index = -1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_SETCURSOR: {
            if (cp && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                CalcHit hit = calc_hit_test(cp, pt);
                if (hit.kind != HIT_NONE) {
                    if ((hit.kind == HIT_COPY_BTN || hit.kind == HIT_RESULT_COPY || hit.kind == HIT_INSERT_BTN) &&
                        calc_has_error(cp)) {
                        break;
                    }
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
        case WM_NCDESTROY:
            if (cp) {
                calc_free_backbuffer(cp);
                calc_free_local_fonts(cp);
                if (cp->edit_brush) {
                    DeleteObject(cp->edit_brush);
                    cp->edit_brush = NULL;
                }
                cp->hwnd = NULL;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Public API (mp_win32.h)
 * ============================================================================ */

bool mp_calc_pane_register_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = calc_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_CALC_PANE_CLASS;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

MpCalcPane *mp_calc_pane_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                                const MpFonts *fonts, const MpCalcPaneCallbacks *cbs) {
    if (!mp_calc_pane_register_class(hinst)) return NULL;
    MpCalcPane *cp = (MpCalcPane *)calloc(1, sizeof(*cp));
    if (!cp) return NULL;
    cp->parent = parent;
    cp->hinst = hinst;
    if (pal) cp->pal = *pal;
    if (fonts) cp->fonts = *fonts;
    if (cbs) cp->cbs = *cbs;
    cp->hover.kind = HIT_NONE;
    cp->hover.index = -1;
    cp->pressed.kind = HIT_NONE;
    cp->pressed.index = -1;
    snprintf(cp->committed_result, sizeof(cp->committed_result), "0");
    cp->has_committed = true;
    mp_calc_init(&cp->calc);

    cp->hwnd = CreateWindowExW(
        0, MP_CALC_PANE_CLASS, L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 300, 286, parent, NULL, hinst, cp);
    if (!cp->hwnd) {
        calc_free_backbuffer(cp);
        calc_free_local_fonts(cp);
        if (cp->edit_brush) DeleteObject(cp->edit_brush);
        mp_calc_free(&cp->calc);
        free(cp);
        return NULL;
    }
    return cp;
}

void mp_calc_pane_destroy(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->hwnd) DestroyWindow(cp->hwnd);
    calc_free_backbuffer(cp);
    calc_free_local_fonts(cp);
    if (cp->edit_brush) {
        DeleteObject(cp->edit_brush);
        cp->edit_brush = NULL;
    }
    mp_calc_free(&cp->calc);
    free(cp);
}

HWND mp_calc_pane_hwnd(const MpCalcPane *cp) {
    return cp ? cp->hwnd : NULL;
}

void mp_calc_pane_set_theme(MpCalcPane *cp, const MpPalette *pal, const MpFonts *fonts) {
    if (!cp) return;
    if (pal) cp->pal = *pal;
    if (fonts) cp->fonts = *fonts;
    calc_rebuild_resources(cp);
    if (cp->edit_expr) {
        HFONT ef = cp->expr_font ? cp->expr_font : cp->fonts.ui;
        SendMessageW(cp->edit_expr, WM_SETFONT, (WPARAM)ef, TRUE);
    }
    if (cp->hwnd) {
        calc_layout(cp);
        InvalidateRect(cp->hwnd, NULL, TRUE);
    }
}

bool mp_calc_pane_receive(MpCalcPane *cp, const char *expr_utf8) {
    if (!cp || !expr_utf8 || calc_is_blank(expr_utf8)) return false;

    MpCalcResult res;
    memset(&res, 0, sizeof(res));
    if (!mp_calc_eval(&cp->calc, expr_utf8, false, &res) || !res.valid || !res.formatted[0]) {
        return false;
    }

    mp_calc_history_reset_nav(&cp->calc);
    calc_set_edit_utf8(cp, expr_utf8, true);
    snprintf(cp->preview_result, sizeof(cp->preview_result), "%s", res.formatted);
    cp->preview_error[0] = '\0';
    cp->preview_valid = true;
    cp->preview_has_input = true;
    cp->input_dirty = true;
    cp->calc_after_equals = false;
    calc_layout(cp);
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
    return true;
}

bool mp_calc_pane_insert_result(MpCalcPane *cp) {
    if (!cp) return false;

    if (cp->input_dirty) {
        char *expr = calc_get_edit_utf8(cp->edit_expr);
        bool blank = calc_is_blank(expr);
        if (!blank) {
            bool ok = calc_commit_expr(cp, expr);
            free(expr);
            if (!ok) {
                if (cp->cbs.on_toast) {
                    cp->cbs.on_toast(cp->cbs.user_data,
                                     cp->preview_error[0] ? cp->preview_error : "Invalid expression");
                }
                return false;
            }
        } else {
            free(expr);
            cp->input_dirty = false;
        }
    }

    if (!cp->has_committed || !cp->committed_result[0]) {
        if (cp->cbs.on_toast) {
            cp->cbs.on_toast(cp->cbs.user_data, "No calculator result to insert");
        }
        return false;
    }
    if (cp->cbs.on_insert_result) {
        cp->cbs.on_insert_result(cp->cbs.user_data, cp->committed_result);
        return true;
    }
    return false;
}

bool mp_calc_pane_eval_inline(MpCalcPane *cp, const char *expr_utf8, char *out_append, size_t cap) {
    if (!expr_utf8 || !out_append || cap < 4) return false;
    MpCalcState tmp;
    const MpCalcState *state = cp ? &cp->calc : NULL;
    if (!state) {
        mp_calc_init(&tmp);
        state = &tmp;
    }
    MpCalcResult res;
    bool ok = mp_calc_eval_inline(state, expr_utf8, &res);
    if (!cp) mp_calc_free(&tmp);
    if (!ok || !res.valid || !res.formatted[0]) return false;
    int n = snprintf(out_append, cap, " = %s", res.formatted);
    return n > 0 && (size_t)n < cap;
}

void mp_calc_pane_reset(MpCalcPane *cp) {
    if (!cp) return;
    mp_calc_free(&cp->calc);
    mp_calc_init(&cp->calc);
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;
    cp->preview_has_input = false;
    snprintf(cp->committed_result, sizeof(cp->committed_result), "0");
    cp->has_committed = true;
    cp->input_dirty = false;
    cp->calc_after_equals = false;
    cp->scroll_y = 0;
    cp->chip_count = 0;
    cp->hover.kind = HIT_NONE;
    cp->hover.index = -1;
    cp->pressed.kind = HIT_NONE;
    cp->pressed.index = -1;
    calc_set_edit_utf8(cp, "", false);
    if (cp->hwnd) {
        calc_layout(cp);
        InvalidateRect(cp->hwnd, NULL, FALSE);
    }
}

void mp_calc_pane_focus(MpCalcPane *cp) {
    if (!cp || !cp->hwnd) return;
    if (cp->edit_expr) {
        SetFocus(cp->edit_expr);
        SendMessageW(cp->edit_expr, EM_SETSEL, 0, -1);
    } else {
        SetFocus(cp->hwnd);
    }
}
