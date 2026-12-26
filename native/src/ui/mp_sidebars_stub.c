#include "mp_win32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_CALC_PANE_CLASS  L"MarkpadCalcPaneStub"
#define MP_SHEET_PANE_CLASS L"MarkpadSheetPaneStub"

static wchar_t *stub_utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

/* ============================================================================
 * Phase 2 Calculator Pane Stub (live mp_calc_eval_inline + expression preview)
 * ============================================================================ */

struct MpCalcPane {
    HWND                hwnd;
    HWND                parent;
    HINSTANCE           hinst;
    MpPalette           pal;
    MpFonts             fonts;
    MpCalcPaneCallbacks cbs;
    MpCalcState         calc;
    char                last_expr[256];
    char                last_result[128];
    char                last_error[128];
    bool                has_result;
};

static void calc_stub_paint(MpCalcPane *cp) {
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

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, cp->pal.panel);
    RECT left_sep = { 0, 0, 1, h };
    mp_fill_rect(mem, &left_sep, cp->pal.line);
    RECT bot_sep = { 0, h - 1, w, h };
    mp_fill_rect(mem, &bot_sep, cp->pal.line);

    UINT dpi = mp_os_get_dpi(cp->hwnd);
    int pad = mp_os_scale(14, dpi);
    int y = pad;
    SetBkMode(mem, TRANSPARENT);

    HGDIOBJ of = SelectObject(mem, cp->fonts.ui_bold);
    SetTextColor(mem, cp->pal.text);
    RECT hdr = { pad, y, w - pad, y + mp_os_scale(22, dpi) };
    DrawTextW(mem, L"Calculator", -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += mp_os_scale(28, dpi);

    /* Result display card */
    RECT card = { pad, y, w - pad, y + mp_os_scale(74, dpi) };
    mp_draw_round_rect(mem, &card, mp_os_scale(6, dpi), cp->pal.bg, cp->pal.line_strong);

    SelectObject(mem, cp->fonts.code);
    SetTextColor(mem, cp->pal.muted);
    RECT er = { card.left + mp_os_scale(10, dpi), card.top + mp_os_scale(8, dpi),
                card.right - mp_os_scale(10, dpi), card.top + mp_os_scale(26, dpi) };
    wchar_t *we = stub_utf8_to_wide(cp->last_expr[0] ? cp->last_expr : "Select text and press Alt+Shift+Right");
    if (we) {
        DrawTextW(mem, we, -1, &er, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        free(we);
    }

    SelectObject(mem, cp->fonts.calc_result);
    SetTextColor(mem, cp->last_error[0] ? cp->pal.danger : cp->pal.accent);
    RECT rr = { card.left + mp_os_scale(10, dpi), card.top + mp_os_scale(30, dpi),
                card.right - mp_os_scale(10, dpi), card.bottom - mp_os_scale(8, dpi) };
    const char *disp = cp->last_error[0] ? cp->last_error : (cp->has_result ? cp->last_result : "0");
    wchar_t *wr = stub_utf8_to_wide(disp);
    if (wr) {
        DrawTextW(mem, wr, -1, &rr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        free(wr);
    }
    y = card.bottom + mp_os_scale(12, dpi);

    SelectObject(mem, cp->fonts.ui_small);
    SetTextColor(mem, cp->pal.muted);
    RECT note = { pad, y, w - pad, h - pad };
    DrawTextW(mem,
              L"Inline evaluation (Ctrl+Alt+Shift+Right) and send/insert shortcuts are active.\n\n"
              L"Full interactive keypad & history pane arrive in Phase 3.",
              -1, &note, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

    SelectObject(mem, of);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(cp->hwnd, &ps);
}

static LRESULT CALLBACK calc_stub_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpCalcPane *cp = (MpCalcPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            cp = (MpCalcPane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cp);
            cp->hwnd = hwnd;
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (cp) calc_stub_paint(cp);
            return 0;
        case WM_KEYDOWN:
            if (cp && wParam == VK_ESCAPE && cp->cbs.on_focus_editor) {
                cp->cbs.on_focus_editor(cp->cbs.user_data);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            SetFocus(hwnd);
            return 0;
        case WM_NCDESTROY:
            if (cp) cp->hwnd = NULL;
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool mp_calc_pane_register_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = calc_stub_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_CALC_PANE_CLASS;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

MpCalcPane *mp_calc_pane_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                                const MpFonts *fonts, const MpCalcPaneCallbacks *cbs) {
    MpCalcPane *cp = (MpCalcPane *)calloc(1, sizeof(*cp));
    if (!cp) return NULL;
    cp->parent = parent;
    cp->hinst = hinst;
    if (pal) cp->pal = *pal;
    if (fonts) cp->fonts = *fonts;
    if (cbs) cp->cbs = *cbs;
    mp_calc_init(&cp->calc);

    cp->hwnd = CreateWindowExW(
        0, MP_CALC_PANE_CLASS, L"",
        WS_CHILD | WS_CLIPSIBLINGS,
        0, 0, 260, 220, parent, NULL, hinst, cp);
    if (!cp->hwnd) {
        mp_calc_free(&cp->calc);
        free(cp);
        return NULL;
    }
    return cp;
}

void mp_calc_pane_destroy(MpCalcPane *cp) {
    if (!cp) return;
    if (cp->hwnd) DestroyWindow(cp->hwnd);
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
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
}

void mp_calc_pane_receive(MpCalcPane *cp, const char *expr_utf8) {
    if (!cp) return;
    if (!expr_utf8) expr_utf8 = "";
    snprintf(cp->last_expr, sizeof(cp->last_expr), "%s", expr_utf8);
    cp->last_error[0] = '\0';

    MpCalcResult res;
    if (mp_calc_eval(&cp->calc, expr_utf8, true, &res) && res.valid) {
        snprintf(cp->last_result, sizeof(cp->last_result), "%s", res.formatted);
        cp->has_result = true;
    } else {
        snprintf(cp->last_error, sizeof(cp->last_error), "%s",
                 res.error[0] ? res.error : "Invalid expression");
    }
    if (cp->hwnd) InvalidateRect(cp->hwnd, NULL, FALSE);
}

bool mp_calc_pane_insert_result(MpCalcPane *cp) {
    if (!cp || !cp->has_result || !cp->last_result[0]) {
        if (cp && cp->cbs.on_toast) cp->cbs.on_toast(cp->cbs.user_data, "No calculator result to insert");
        return false;
    }
    if (cp->cbs.on_insert_result) {
        cp->cbs.on_insert_result(cp->cbs.user_data, cp->last_result);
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
    if (cp && cp->hwnd) SetFocus(cp->hwnd);
}

/* ============================================================================
 * Phase 2 Spreadsheet Pane Stub (live MpWorkbook pointer storage)
 * ============================================================================ */

struct MpSheetPane {
    HWND                 hwnd;
    HWND                 parent;
    HINSTANCE            hinst;
    MpWorkbook          *wb;
    MpPalette            pal;
    MpFonts              fonts;
    MpSheetPaneCallbacks cbs;
    char                 last_received[256];
};

static void sheet_stub_paint(MpSheetPane *sp) {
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

    mp_fill_rect(mem, &rc, sp->pal.panel);
    RECT left_sep = { 0, 0, 1, h };
    mp_fill_rect(mem, &left_sep, sp->pal.line);
    RECT top_sep = { 0, 0, w, 1 };
    mp_fill_rect(mem, &top_sep, sp->pal.line);

    UINT dpi = mp_os_get_dpi(sp->hwnd);
    int pad = mp_os_scale(14, dpi);
    int y = pad;
    SetBkMode(mem, TRANSPARENT);

    HGDIOBJ of = SelectObject(mem, sp->fonts.ui_bold);
    SetTextColor(mem, sp->pal.text);
    RECT hdr = { pad, y, w - pad, y + mp_os_scale(22, dpi) };
    DrawTextW(mem, L"Spreadsheet", -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += mp_os_scale(28, dpi);

    size_t sheets = sp->wb ? sp->wb->sheet_count : 0;
    size_t cells = 0;
    size_t links = sp->wb ? sp->wb->linked_count : 0;
    if (sp->wb) {
        for (size_t i = 0; i < sp->wb->sheet_count; i++) {
            if (sp->wb->sheets[i]) cells += sp->wb->sheets[i]->cell_count;
        }
    }

    char summary[256];
    snprintf(summary, sizeof(summary),
             "Workbook loaded: %lu sheet(s), %lu cell(s), %lu live link(s).",
             (unsigned long)sheets, (unsigned long)cells, (unsigned long)links);

    RECT card = { pad, y, w - pad, y + mp_os_scale(64, dpi) };
    mp_draw_round_rect(mem, &card, mp_os_scale(6, dpi), sp->pal.bg, sp->pal.line_strong);

    SelectObject(mem, sp->fonts.ui_small);
    SetTextColor(mem, sp->pal.text);
    RECT sr = { card.left + mp_os_scale(10, dpi), card.top + mp_os_scale(8, dpi),
                card.right - mp_os_scale(10, dpi), card.bottom - mp_os_scale(8, dpi) };
    wchar_t *ws = stub_utf8_to_wide(summary);
    if (ws) {
        DrawTextW(mem, ws, -1, &sr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        free(ws);
    }
    y = card.bottom + mp_os_scale(12, dpi);

    SetTextColor(mem, sp->pal.muted);
    RECT note = { pad, y, w - pad, h - pad };
    DrawTextW(mem,
              L"Workbook metadata is preserved on open and save.\n\n"
              L"Full virtualized grid & formula editor arrive in Phase 3.",
              -1, &note, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);

    SelectObject(mem, of);
    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(sp->hwnd, &ps);
}

static LRESULT CALLBACK sheet_stub_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpSheetPane *sp = (MpSheetPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            sp = (MpSheetPane *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)sp);
            sp->hwnd = hwnd;
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (sp) sheet_stub_paint(sp);
            return 0;
        case WM_KEYDOWN:
            if (sp && wParam == VK_ESCAPE && sp->cbs.on_focus_editor) {
                sp->cbs.on_focus_editor(sp->cbs.user_data);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            SetFocus(hwnd);
            return 0;
        case WM_NCDESTROY:
            if (sp) sp->hwnd = NULL;
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool mp_sheet_pane_register_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = sheet_stub_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_SHEET_PANE_CLASS;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

MpSheetPane *mp_sheet_pane_create(HWND parent, HINSTANCE hinst, MpWorkbook *wb,
                                  const MpPalette *pal, const MpFonts *fonts,
                                  const MpSheetPaneCallbacks *cbs) {
    MpSheetPane *sp = (MpSheetPane *)calloc(1, sizeof(*sp));
    if (!sp) return NULL;
    sp->parent = parent;
    sp->hinst = hinst;
    sp->wb = wb;
    if (pal) sp->pal = *pal;
    if (fonts) sp->fonts = *fonts;
    if (cbs) sp->cbs = *cbs;

    sp->hwnd = CreateWindowExW(
        0, MP_SHEET_PANE_CLASS, L"",
        WS_CHILD | WS_CLIPSIBLINGS,
        0, 0, 260, 260, parent, NULL, hinst, sp);
    if (!sp->hwnd) {
        free(sp);
        return NULL;
    }
    return sp;
}

void mp_sheet_pane_destroy(MpSheetPane *sp) {
    if (!sp) return;
    if (sp->hwnd) DestroyWindow(sp->hwnd);
    free(sp);
}

HWND mp_sheet_pane_hwnd(const MpSheetPane *sp) {
    return sp ? sp->hwnd : NULL;
}

void mp_sheet_pane_set_theme(MpSheetPane *sp, const MpPalette *pal, const MpFonts *fonts) {
    if (!sp) return;
    if (pal) sp->pal = *pal;
    if (fonts) sp->fonts = *fonts;
    if (sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
}

void mp_sheet_pane_set_workbook(MpSheetPane *sp, MpWorkbook *wb) {
    if (!sp) return;
    sp->wb = wb;
    if (sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
}

MpWorkbook *mp_sheet_pane_workbook(MpSheetPane *sp) {
    return sp ? sp->wb : NULL;
}

bool mp_sheet_pane_commit_editing(MpSheetPane *sp) {
    (void)sp;
    return true;
}

void mp_sheet_pane_receive_text(MpSheetPane *sp, const char *text_utf8) {
    if (!sp) return;
    snprintf(sp->last_received, sizeof(sp->last_received), "%s", text_utf8 ? text_utf8 : "");
    if (sp->cbs.on_toast) {
        sp->cbs.on_toast(sp->cbs.user_data, "Spreadsheet grid arrives in Phase 3");
    }
    if (sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
}

void mp_sheet_pane_refresh(MpSheetPane *sp) {
    if (sp && sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
}

void mp_sheet_pane_focus(MpSheetPane *sp) {
    if (sp && sp->hwnd) SetFocus(sp->hwnd);
}

bool mp_sheet_pane_select_linked_cell(MpSheetPane *sp, const char *link_id) {
    if (!sp || !sp->wb || !link_id) return false;
    for (size_t i = 0; i < sp->wb->linked_count; i++) {
        if (sp->wb->linked_cells[i].id && strcmp(sp->wb->linked_cells[i].id, link_id) == 0) {
            if (sp->hwnd) InvalidateRect(sp->hwnd, NULL, FALSE);
            return true;
        }
    }
    return false;
}

bool mp_sheet_pane_get_selection_spec(MpSheetPane *sp, MpBuf *out_markdown, bool *out_is_table) {
    (void)sp;
    (void)out_markdown;
    if (out_is_table) *out_is_table = false;
    return false;
}
