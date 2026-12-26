#include "mp_win32.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_CALC_PANE_CLASS       L"MarkpadCalcPane"
#define ID_CALC_EXPR_EDIT        1201
#define MP_CALC_MAX_VISIBLE_CHIPS 64
#define MP_CALC_KEY_ROWS         5
#define MP_CALC_KEY_COLS         4
#define MP_CALC_KEY_COUNT        (MP_CALC_KEY_ROWS * MP_CALC_KEY_COLS)

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

typedef enum {
    HIT_NONE = 0,
    HIT_CLEAR_BTN,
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
    int            kind;        /* 0=digit, 1=op, 2=action, 3=equals */
} CalcKeyDef;

static const CalcKeyDef k_keypad[MP_CALC_KEY_COUNT] = {
    { L"C",      NULL, 2 }, { L"(",      "(",  1 }, { L")",      ")",  1 }, { L"\x00F7", "/",  1 },
    { L"7",      "7",  0 }, { L"8",      "8",  0 }, { L"9",      "9",  0 }, { L"\x00D7", "*",  1 },
    { L"4",      "4",  0 }, { L"5",      "5",  0 }, { L"6",      "6",  0 }, { L"\x2212", "-",  1 },
    { L"1",      "1",  0 }, { L"2",      "2",  0 }, { L"3",      "3",  0 }, { L"+",      "+",  1 },
    { L"0",      "0",  0 }, { L".",      ".",  0 }, { L"\x2190", NULL, 2 }, { L"=",      NULL, 3 }
};

#define KEY_IDX_CLEAR     0
#define KEY_IDX_BACKSPACE 18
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
    bool                suppress_change;
    bool                in_history_nav;

    /* Layout rects */
    RECT                rc_header;
    RECT                rc_clear_btn;
    RECT                rc_expr_box;
    RECT                rc_result_card;
    RECT                rc_result_copy;
    RECT                rc_insert_btn;
    RECT                rc_chips_strip;
    RECT                rc_keypad[MP_CALC_KEY_COUNT];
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

static void calc_rebuild_brush(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->edit_brush) {
        DeleteObject(cp->edit_brush);
        cp->edit_brush = NULL;
    }
    cp->edit_brush = CreateSolidBrush(cp->pal.bg);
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

static const char *calc_current_display_result(const MpCalcPane *cp) {
    if (!cp) return NULL;
    if (cp->preview_has_input) {
        if (cp->preview_valid && cp->preview_result[0]) return cp->preview_result;
        return NULL;
    }
    if (cp->has_committed && cp->committed_result[0]) return cp->committed_result;
    return NULL;
}

static void calc_layout(MpCalcPane *cp);

static void calc_eval_preview_from_text(MpCalcPane *cp, const char *expr) {
    if (!cp) return;
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;

    if (calc_is_blank(expr)) {
        cp->preview_has_input = false;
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
                 res.error[0] ? res.error : "Invalid expression");
        cp->preview_valid = false;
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
        mp_calc_history_reset_nav(&cp->calc);
        calc_layout(cp);
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return true;
    }

    snprintf(cp->preview_error, sizeof(cp->preview_error), "%s",
             res.error[0] ? res.error : "Invalid expression");
    cp->preview_valid = false;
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

static void calc_backspace_edit(MpCalcPane *cp) {
    if (!cp || !cp->edit_expr) return;
    DWORD sel_start = 0, sel_end = 0;
    SendMessageW(cp->edit_expr, EM_GETSEL, (WPARAM)&sel_start, (LPARAM)&sel_end);
    if (sel_start == sel_end && sel_start > 0) {
        SendMessageW(cp->edit_expr, EM_SETSEL, (WPARAM)(sel_start - 1), (LPARAM)sel_end);
    }
    SendMessageW(cp->edit_expr, EM_REPLACESEL, TRUE, (LPARAM)L"");
    SetFocus(cp->edit_expr);
}

static void calc_clear_entry(MpCalcPane *cp) {
    if (!cp) return;
    calc_set_edit_utf8(cp, "", false);
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;
    cp->preview_has_input = false;
    cp->input_dirty = false;
    mp_calc_history_reset_nav(&cp->calc);
    if (cp->edit_expr) SetFocus(cp->edit_expr);
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
}

static void calc_clear_all(MpCalcPane *cp) {
    if (!cp) return;
    mp_calc_clear_vars(&cp->calc);
    mp_calc_history_reset_nav(&cp->calc);
    cp->committed_result[0] = '\0';
    cp->has_committed = false;
    cp->preview_result[0] = '\0';
    cp->preview_error[0] = '\0';
    cp->preview_valid = false;
    cp->preview_has_input = false;
    cp->input_dirty = false;
    calc_set_edit_utf8(cp, "", false);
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
        cp->input_dirty = true;
        calc_eval_preview_from_text(cp, recalled.data ? recalled.data : "");
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
    }
    mp_buf_free(&recalled);
    free(cur);
}

/* ============================================================================
 * Responsive Layout (Zero Clipping at 600x420 @ 150% DPI and 240x140)
 * ============================================================================ */

static void calc_build_chips(MpCalcPane *cp, UINT dpi) {
    cp->chip_count = 0;
    cp->chip_overflow = 0;
    if (!cp || IsRectEmpty(&cp->rc_chips_strip) || cp->calc.var_count == 0) return;

    HDC hdc = GetDC(cp->hwnd);
    if (!hdc) return;
    HGDIOBJ old_font = SelectObject(hdc, cp->fonts.ui_small);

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
    int gap_x = mp_os_scale(5, dpi);
    int max_pill_w = mp_os_scale(116, dpi);
    int min_pill_w = mp_os_scale(28, dpi);

    for (int k = 0; k < order_count; k++) {
        size_t vi = order[k];
        const MpCalcVar *v = &cp->calc.vars[vi];
        if (!v->name || !v->name[0]) continue;

        char num_str[48];
        if (!mp_format_number(v->value, num_str, sizeof(num_str))) {
            snprintf(num_str, sizeof(num_str), "0");
        }

        char label[72];
        snprintf(label, sizeof(label), "%s=%s", v->name, num_str);

        wchar_t *wlbl = calc_utf8_to_wide(label);
        SIZE sz = { 0, 0 };
        if (wlbl) {
            GetTextExtentPoint32W(hdc, wlbl, (int)wcslen(wlbl), &sz);
            free(wlbl);
        }

        int pill_w = sz.cx + pad_x * 2;
        if (pill_w < min_pill_w) pill_w = min_pill_w;
        if (pill_w > max_pill_w) pill_w = max_pill_w;

        /* Clean overflow clipping: never extend past right edge of strip */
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

static void calc_layout(MpCalcPane *cp) {
    if (!cp || !cp->hwnd) return;
    RECT rc;
    GetClientRect(cp->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    UINT dpi = mp_os_get_dpi(cp->hwnd);

    SetRectEmpty(&cp->rc_header);
    SetRectEmpty(&cp->rc_clear_btn);
    SetRectEmpty(&cp->rc_expr_box);
    SetRectEmpty(&cp->rc_result_card);
    SetRectEmpty(&cp->rc_result_copy);
    SetRectEmpty(&cp->rc_insert_btn);
    SetRectEmpty(&cp->rc_chips_strip);
    for (int i = 0; i < MP_CALC_KEY_COUNT; i++) SetRectEmpty(&cp->rc_keypad[i]);
    cp->keypad_visible = false;
    cp->chip_count = 0;
    cp->chip_overflow = 0;

    if (w <= 4 || h <= 4) {
        if (cp->edit_expr) ShowWindow(cp->edit_expr, SW_HIDE);
        return;
    }

    int pad_x  = mp_os_scale(10, dpi);
    int pad_y  = mp_os_scale(7, dpi);
    int gap    = mp_os_scale(6, dpi);
    int hdr_h  = mp_os_scale(22, dpi);
    int expr_h = mp_os_scale(28, dpi);
    int res_h  = mp_os_scale(36, dpi);
    int chip_h = mp_os_scale(22, dpi);

    if (pad_x * 2 + 40 > w) pad_x = 4;

    bool has_chips = (cp->calc.var_count > 0);
    int want_chips_h = has_chips ? chip_h : 0;
    int want_chips_gap = has_chips ? gap : 0;

    /* Compact height compression so expression box, result & chips NEVER clip even at 240x140 @ 150% DPI */
    int core_h = pad_y * 2 + hdr_h + gap + expr_h + gap + res_h + want_chips_gap + want_chips_h;
    if (core_h > h) {
        pad_y = mp_os_scale(4, dpi);
        gap   = mp_os_scale(4, dpi);
        if (pad_y > 4) pad_y = 4;
        if (gap > 4) gap = 4;
        want_chips_gap = has_chips ? gap : 0;
        core_h = pad_y * 2 + hdr_h + gap + expr_h + gap + res_h + want_chips_gap + want_chips_h;
    }
    if (core_h > h) {
        int fixed_chrome = pad_y * 2 + gap * (has_chips ? 3 : 2);
        int avail = h - fixed_chrome;
        if (avail < 40) {
            pad_y = 2;
            gap = 2;
            fixed_chrome = pad_y * 2 + gap * (has_chips ? 3 : 2);
            avail = h - fixed_chrome;
        }
        if (avail < 20) avail = 20;
        int sum = hdr_h + expr_h + res_h + want_chips_h;
        if (sum > 0) {
            hdr_h  = (hdr_h  * avail) / sum;
            expr_h = (expr_h * avail) / sum;
            res_h  = (res_h  * avail) / sum;
            if (has_chips) {
                want_chips_h = avail - hdr_h - expr_h - res_h;
                if (want_chips_h < 14) want_chips_h = 14;
            }
            if (hdr_h  < 14) hdr_h  = 14;
            if (expr_h < 18) expr_h = 18;
            if (res_h  < 20) res_h  = 20;
            /* Final clamp to strictly stay inside h */
            int excess = (pad_y * 2 + hdr_h + expr_h + res_h + want_chips_h + gap * (has_chips ? 3 : 2)) - h;
            while (excess > 0 && res_h > 18)  { res_h--;  excess--; }
            while (excess > 0 && expr_h > 16) { expr_h--; excess--; }
            while (excess > 0 && hdr_h > 12)  { hdr_h--;  excess--; }
            while (excess > 0 && has_chips && want_chips_h > 12) { want_chips_h--; excess--; }
        }
    }

    int left = pad_x + 1; /* keep 1px left border clean */
    int right = w - pad_x;
    if (right < left + 20) right = left + 20;
    if (right > w) right = w;

    int y = pad_y;

    /* 1. Header strip: "Calculator" + "Clear" button */
    SetRect(&cp->rc_header, left, y, right, y + hdr_h);
    int clear_w = mp_os_scale(46, dpi);
    if (clear_w > (right - left) / 2) clear_w = (right - left) / 2;
    SetRect(&cp->rc_clear_btn, right - clear_w, y, right, y + hdr_h);
    y += hdr_h + gap;

    /* 2. Expression input box */
    SetRect(&cp->rc_expr_box, left, y, right, y + expr_h);
    if (cp->edit_expr) {
        int inset_x = mp_os_scale(6, dpi);
        int inset_y = mp_os_scale(4, dpi);
        if (inset_y * 2 + 12 > expr_h) inset_y = (expr_h > 14) ? (expr_h - 14) / 2 : 1;
        if (inset_y < 1) inset_y = 1;
        int ex = cp->rc_expr_box.left + inset_x;
        int ey = cp->rc_expr_box.top + inset_y;
        int ew = (cp->rc_expr_box.right - cp->rc_expr_box.left) - inset_x * 2;
        int eh = (cp->rc_expr_box.bottom - cp->rc_expr_box.top) - inset_y * 2;
        if (ew < 8) ew = 8;
        if (eh < 8) eh = 8;
        MoveWindow(cp->edit_expr, ex, ey, ew, eh, TRUE);
        ShowWindow(cp->edit_expr, SW_SHOW);
    }
    y += expr_h + gap;

    /* 3. Result readout bar + compact Insert pill */
    SetRect(&cp->rc_result_card, left, y, right, y + res_h);
    int ins_w = mp_os_scale(50, dpi);
    int ins_pad = mp_os_scale(5, dpi);
    if (ins_pad * 2 + 16 > res_h) ins_pad = 2;
    if (ins_w > (right - left) / 2) ins_w = (right - left) / 3;
    int ins_h = res_h - ins_pad * 2;
    if (ins_h < 14) ins_h = 14;
    int ins_y = y + (res_h - ins_h) / 2;
    SetRect(&cp->rc_insert_btn, right - ins_pad - ins_w, ins_y, right - ins_pad, ins_y + ins_h);
    SetRect(&cp->rc_result_copy, left, y, cp->rc_insert_btn.left - mp_os_scale(4, dpi), y + res_h);
    y += res_h;

    /* 4. Variable chip strip (only when variables exist) */
    if (has_chips) {
        y += gap;
        int chip_bot = y + want_chips_h;
        if (chip_bot > h - 2) chip_bot = h - 2;
        if (chip_bot > y + 8) {
            SetRect(&cp->rc_chips_strip, left, y, right, chip_bot);
            calc_build_chips(cp, dpi);
            y = chip_bot;
        }
    }

    /* 5. 5x4 Keypad: strictly hidden when pane height < mp_os_scale(175, dpi) */
    int kp_min_pane_h = mp_os_scale(175, dpi);
    int kp_top = y + gap;
    int kp_bot = h - pad_y;
    int kp_avail_h = kp_bot - kp_top;
    int kp_min_grid_h = mp_os_scale(70, dpi);
    if (h >= kp_min_pane_h && kp_avail_h >= kp_min_grid_h && (right - left) >= mp_os_scale(80, dpi)) {
        cp->keypad_visible = true;
        int kgap = mp_os_scale(4, dpi);
        int kw_total = right - left;
        int kh_total = kp_avail_h;
        int cell_w = (kw_total - kgap * (MP_CALC_KEY_COLS - 1)) / MP_CALC_KEY_COLS;
        int cell_h = (kh_total - kgap * (MP_CALC_KEY_ROWS - 1)) / MP_CALC_KEY_ROWS;
        int max_cell_h = mp_os_scale(36, dpi);
        if (cell_h > max_cell_h) cell_h = max_cell_h;
        if (cell_w < 12) cell_w = 12;
        if (cell_h < 12) cell_h = 12;

        for (int r = 0; r < MP_CALC_KEY_ROWS; r++) {
            int ry = kp_top + r * (cell_h + kgap);
            for (int c = 0; c < MP_CALC_KEY_COLS; c++) {
                int cx = left + c * (cell_w + kgap);
                int cr = (c == MP_CALC_KEY_COLS - 1) ? right : (cx + cell_w);
                SetRect(&cp->rc_keypad[r * MP_CALC_KEY_COLS + c], cx, ry, cr, ry + cell_h);
            }
        }
    }
}

/* ============================================================================
 * Hit Testing
 * ============================================================================ */

static CalcHit calc_hit_test(const MpCalcPane *cp, POINT pt) {
    CalcHit none = { HIT_NONE, -1 };
    if (!cp) return none;

    if (!IsRectEmpty(&cp->rc_clear_btn) && PtInRect(&cp->rc_clear_btn, pt)) {
        CalcHit h = { HIT_CLEAR_BTN, 0 };
        return h;
    }
    if (!IsRectEmpty(&cp->rc_insert_btn) && PtInRect(&cp->rc_insert_btn, pt)) {
        CalcHit h = { HIT_INSERT_BTN, 0 };
        return h;
    }
    if (!IsRectEmpty(&cp->rc_result_copy) && PtInRect(&cp->rc_result_copy, pt)) {
        CalcHit h = { HIT_RESULT_COPY, 0 };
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
    int rad = mp_os_scale(5, dpi);
    int pill_rad = mp_os_scale(4, dpi);

    /* Background + crisp sidebar borders */
    mp_fill_rect(mem, &rc, cp->pal.panel);
    RECT left_sep = { 0, 0, 1, h };
    mp_fill_rect(mem, &left_sep, cp->pal.line);
    RECT bot_sep = { 0, h - 1, w, h };
    mp_fill_rect(mem, &bot_sep, cp->pal.line);

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ orig_font = SelectObject(mem, cp->fonts.ui_bold);

    /* 1. Header strip */
    if (!IsRectEmpty(&cp->rc_header)) {
        RECT title_rc = cp->rc_header;
        title_rc.right = cp->rc_clear_btn.left - mp_os_scale(6, dpi);
        SetTextColor(mem, cp->pal.text);
        DrawTextW(mem, L"Calculator", -1, &title_rc,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        /* Clear button */
        CalcHit clr_id = { HIT_CLEAR_BTN, 0 };
        bool clr_press = calc_hit_eq(cp->pressed, clr_id);
        bool clr_hover = calc_hit_eq(cp->hover, clr_id);
        COLORREF clr_fill = clr_press ? cp->pal.selected : (clr_hover ? cp->pal.hover : cp->pal.surface_subtle);
        COLORREF clr_bdr  = (clr_press || clr_hover) ? cp->pal.line_strong : cp->pal.line;
        mp_draw_round_rect(mem, &cp->rc_clear_btn, pill_rad, clr_fill, clr_bdr);
        SelectObject(mem, cp->fonts.ui_small);
        SetTextColor(mem, clr_hover ? cp->pal.text : cp->pal.muted);
        RECT tr = cp->rc_clear_btn;
        DrawTextW(mem, L"Clear", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* 2. Expression EDIT container box */
    if (!IsRectEmpty(&cp->rc_expr_box)) {
        HWND focused = GetFocus();
        COLORREF bdr = (focused == cp->edit_expr) ? cp->pal.accent : cp->pal.line_strong;
        mp_draw_round_rect(mem, &cp->rc_expr_box, rad, cp->pal.bg, bdr);
    }

    /* 3. Result readout card + Insert pill */
    if (!IsRectEmpty(&cp->rc_result_card)) {
        CalcHit res_id = { HIT_RESULT_COPY, 0 };
        bool res_hover = calc_hit_eq(cp->hover, res_id) && (calc_current_display_result(cp) != NULL);
        COLORREF card_fill = res_hover ? cp->pal.surface_subtle : cp->pal.bg;
        COLORREF card_bdr  = (cp->preview_has_input && !cp->preview_valid) ? cp->pal.danger : cp->pal.line_strong;
        mp_draw_round_rect(mem, &cp->rc_result_card, rad, card_fill, card_bdr);

        /* Result or error text */
        RECT txt_rc = cp->rc_result_copy;
        txt_rc.left  += mp_os_scale(8, dpi);
        txt_rc.right -= mp_os_scale(4, dpi);
        if (txt_rc.right > txt_rc.left) {
            bool is_err = (cp->preview_has_input && !cp->preview_valid && cp->preview_error[0] != '\0');
            const char *disp = is_err ? cp->preview_error
                             : (calc_current_display_result(cp) ? calc_current_display_result(cp) : "0");
            int avail_h = txt_rc.bottom - txt_rc.top;
            if (is_err) {
                SelectObject(mem, cp->fonts.ui_small);
                SetTextColor(mem, cp->pal.danger);
            } else {
                HFONT rf = (avail_h >= mp_os_scale(28, dpi)) ? cp->fonts.calc_result : cp->fonts.ui_bold;
                SelectObject(mem, rf);
                SetTextColor(mem, calc_current_display_result(cp) ? cp->pal.accent : cp->pal.muted);
            }
            wchar_t *wd = calc_utf8_to_wide(disp);
            if (wd) {
                UINT fmt = (is_err ? DT_LEFT : DT_RIGHT) | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
                DrawTextW(mem, wd, -1, &txt_rc, fmt);
                free(wd);
            }
        }

        /* Insert pill button */
        if (!IsRectEmpty(&cp->rc_insert_btn)) {
            CalcHit ins_id = { HIT_INSERT_BTN, 0 };
            bool can_ins = (calc_current_display_result(cp) != NULL);
            bool ins_press = calc_hit_eq(cp->pressed, ins_id) && can_ins;
            bool ins_hover = calc_hit_eq(cp->hover, ins_id) && can_ins;
            COLORREF fill = !can_ins ? cp->pal.surface_subtle
                          : ins_press ? cp->pal.selected
                          : ins_hover ? cp->pal.accent_soft
                          : cp->pal.panel;
            COLORREF bdr  = !can_ins ? cp->pal.line : cp->pal.accent;
            COLORREF txt  = !can_ins ? cp->pal.muted : cp->pal.accent;
            mp_draw_round_rect(mem, &cp->rc_insert_btn, pill_rad, fill, bdr);
            SelectObject(mem, cp->fonts.ui_small);
            SetTextColor(mem, txt);
            RECT ir = cp->rc_insert_btn;
            DrawTextW(mem, L"Insert", -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }

    /* 4. Variable chip strip (clipped strictly to strip bounds) */
    if (!IsRectEmpty(&cp->rc_chips_strip) && cp->chip_count > 0) {
        int saved = SaveDC(mem);
        IntersectClipRect(mem, cp->rc_chips_strip.left, cp->rc_chips_strip.top,
                          cp->rc_chips_strip.right, cp->rc_chips_strip.bottom);
        SelectObject(mem, cp->fonts.ui_small);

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
                fill = cp->pal.hover;
                bdr  = cp->pal.accent;
                txt  = cp->pal.text;
            } else if (ch->is_ans) {
                fill = cp->pal.accent_soft;
                bdr  = cp->pal.accent;
                txt  = cp->pal.accent;
            } else {
                fill = cp->pal.surface_subtle;
                bdr  = cp->pal.line_strong;
                txt  = cp->pal.text;
            }

            mp_draw_round_rect(mem, &ch->rc, pill_rad, fill, bdr);
            SetTextColor(mem, txt);
            RECT tr = ch->rc;
            tr.left  += mp_os_scale(4, dpi);
            tr.right -= mp_os_scale(4, dpi);
            wchar_t *wl = calc_utf8_to_wide(ch->label);
            if (wl) {
                DrawTextW(mem, wl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                free(wl);
            }
        }
        if (saved) RestoreDC(mem, saved);
    }

    /* 5. 5x4 Keypad */
    if (cp->keypad_visible) {
        for (int i = 0; i < MP_CALC_KEY_COUNT; i++) {
            const RECT *kr = &cp->rc_keypad[i];
            if (IsRectEmpty(kr)) continue;
            const CalcKeyDef *kd = &k_keypad[i];
            CalcHit kid = { HIT_KEYPAD, i };
            bool pressed = calc_hit_eq(cp->pressed, kid);
            bool hovered = calc_hit_eq(cp->hover, kid);

            COLORREF fill, bdr, txt;
            if (kd->kind == 3) { /* '=' primary button */
                fill = pressed ? cp->pal.selected : cp->pal.accent;
                bdr  = cp->pal.accent;
                txt  = pressed ? cp->pal.accent
                               : (cp->pal.is_dark ? RGB(0x10, 0x18, 0x16) : RGB(0xff, 0xff, 0xff));
            } else if (kd->kind == 0) { /* digits & decimal */
                fill = pressed ? cp->pal.selected : (hovered ? cp->pal.hover : cp->pal.bg);
                bdr  = pressed ? cp->pal.accent : cp->pal.line_strong;
                txt  = cp->pal.text;
            } else if (kd->kind == 1) { /* operators & parens */
                fill = pressed ? cp->pal.selected : (hovered ? cp->pal.hover : cp->pal.surface_subtle);
                bdr  = pressed ? cp->pal.accent : cp->pal.line_strong;
                txt  = cp->pal.text;
            } else { /* C and Backspace */
                fill = pressed ? cp->pal.selected : (hovered ? cp->pal.hover : cp->pal.surface_subtle);
                bdr  = pressed ? cp->pal.accent : cp->pal.line_strong;
                txt  = (i == KEY_IDX_CLEAR && hovered) ? cp->pal.danger : cp->pal.muted;
            }

            mp_draw_round_rect(mem, kr, pill_rad, fill, bdr);
            SelectObject(mem, (kd->kind == 0 || kd->kind == 3) ? cp->fonts.ui_bold : cp->fonts.ui);
            SetTextColor(mem, txt);
            RECT tr = *kr;
            DrawTextW(mem, kd->label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }

    SelectObject(mem, orig_font);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    EndPaint(cp->hwnd, &ps);
}

/* ============================================================================
 * Click Actions & Subclassed EDIT Control
 * ============================================================================ */

static void calc_activate_hit(MpCalcPane *cp, CalcHit hit) {
    if (!cp) return;
    switch (hit.kind) {
        case HIT_CLEAR_BTN:
            calc_clear_all(cp);
            break;
        case HIT_RESULT_COPY: {
            const char *res = calc_current_display_result(cp);
            if (res && res[0]) {
                if (calc_copy_utf8_to_clipboard(cp->hwnd, res)) {
                    if (cp->cbs.on_toast) cp->cbs.on_toast(cp->cbs.user_data, "Copied result");
                }
            }
            if (cp->edit_expr) SetFocus(cp->edit_expr);
            break;
        }
        case HIT_INSERT_BTN:
            mp_calc_pane_insert_result(cp);
            break;
        case HIT_CHIP:
            if (hit.index >= 0 && hit.index < cp->chip_count) {
                calc_insert_into_edit(cp, cp->chips[hit.index].name);
            }
            break;
        case HIT_KEYPAD:
            if (hit.index >= 0 && hit.index < MP_CALC_KEY_COUNT) {
                if (hit.index == KEY_IDX_CLEAR) {
                    calc_clear_entry(cp);
                } else if (hit.index == KEY_IDX_BACKSPACE) {
                    calc_backspace_edit(cp);
                } else if (hit.index == KEY_IDX_EQUALS) {
                    calc_commit_current(cp);
                    if (cp->edit_expr) SetFocus(cp->edit_expr);
                } else if (k_keypad[hit.index].insert_text) {
                    calc_insert_into_edit(cp, k_keypad[hit.index].insert_text);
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
                if (cp->cbs.on_focus_editor) cp->cbs.on_focus_editor(cp->cbs.user_data);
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

            cp->edit_expr = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                0, 0, 120, 22, hwnd, (HMENU)(intptr_t)ID_CALC_EXPR_EDIT, cp->hinst, NULL);
            if (cp->edit_expr) {
                SendMessageW(cp->edit_expr, WM_SETFONT, (WPARAM)cp->fonts.code, FALSE);
                SendMessageW(cp->edit_expr, EM_SETCUEBANNER,
                             mp_os_caps()->is_vista_plus ? TRUE : FALSE,
                             (LPARAM)L"Expression (e.g. 100 km to mi)");
                SetPropW(cp->edit_expr, L"MpCalcPanePtr", (HANDLE)cp);
                cp->orig_edit_proc = (WNDPROC)SetWindowLongPtrW(
                    cp->edit_expr, GWLP_WNDPROC, (LONG_PTR)calc_edit_subclass_proc);
            }
            calc_rebuild_brush(cp);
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
                    if (cp->cbs.on_focus_editor) cp->cbs.on_focus_editor(cp->cbs.user_data);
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
                    if (hit.kind == HIT_RESULT_COPY && !calc_current_display_result(cp)) {
                        break;
                    }
                    if (hit.kind == HIT_INSERT_BTN && !calc_current_display_result(cp)) {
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
    mp_calc_init(&cp->calc);

    cp->hwnd = CreateWindowExW(
        0, MP_CALC_PANE_CLASS, L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 260, 260, parent, NULL, hinst, cp);
    if (!cp->hwnd) {
        calc_free_backbuffer(cp);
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
    calc_rebuild_brush(cp);
    if (cp->edit_expr) {
        SendMessageW(cp->edit_expr, WM_SETFONT, (WPARAM)cp->fonts.code, TRUE);
    }
    if (cp->hwnd) {
        calc_layout(cp);
        InvalidateRect(cp->hwnd, NULL, TRUE);
    }
}

void mp_calc_pane_receive(MpCalcPane *cp, const char *expr_utf8) {
    if (!cp) return;
    const char *text = expr_utf8 ? expr_utf8 : "";
    mp_calc_history_reset_nav(&cp->calc);
    calc_set_edit_utf8(cp, text, true);
    if (calc_is_blank(text)) {
        cp->preview_result[0] = '\0';
        cp->preview_error[0] = '\0';
        cp->preview_valid = false;
        cp->preview_has_input = false;
        cp->input_dirty = false;
        if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
        return;
    }
    if (!calc_commit_expr(cp, text)) {
        cp->input_dirty = true;
    }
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

void mp_calc_pane_focus(MpCalcPane *cp) {
    if (!cp || !cp->hwnd) return;
    if (cp->edit_expr) {
        SetFocus(cp->edit_expr);
        SendMessageW(cp->edit_expr, EM_SETSEL, 0, -1);
    } else {
        SetFocus(cp->hwnd);
    }
}
