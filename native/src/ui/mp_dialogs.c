#include "mp_win32.h"

#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_MODAL_CLASS L"MarkpadModalDialog"

/* ============================================================================
 * Helpers
 * ============================================================================ */

static void dlg_copy_wstr(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = L'\0'; return; }
    size_t i = 0;
    while (i + 1 < cap && src[i] != L'\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = L'\0';
}

static void dlg_copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static wchar_t *dlg_utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

static char *dlg_get_edit_utf8(HWND edit) {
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

static void dlg_center_on_owner(HWND hwnd, HWND owner, int w, int h) {
    RECT ow;
    if (owner && IsWindow(owner)) {
        GetWindowRect(owner, &ow);
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &ow, 0);
    }
    HMONITOR mon = MonitorFromRect(&ow, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    RECT work = ow;
    if (GetMonitorInfoW(mon, &mi)) work = mi.rcWork;

    int x = ow.left + ((ow.right - ow.left) - w) / 2;
    int y = ow.top + ((ow.bottom - ow.top) - h) / 2;
    if (x + w > work.right) x = work.right - w;
    if (y + h > work.bottom) y = work.bottom - h;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

typedef struct {
    bool      done;
    int       result;
    MpPalette pal;
    MpFonts   fonts;
    HBRUSH    bg_brush;
    HBRUSH    edit_brush;
    void     *extra;
    LRESULT (*handler)(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx);
} ModalState;

static LRESULT CALLBACK modal_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ModalState *st = (ModalState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
        st = (ModalState *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
        return TRUE;
    }
    if (st && st->handler) {
        LRESULT r = st->handler(hwnd, msg, wParam, lParam, st);
        if (r != (LRESULT)-1) return r;
    }
    switch (msg) {
        case WM_ERASEBKGND: {
            if (!st) break;
            RECT rc;
            GetClientRect(hwnd, &rc);
            mp_fill_rect((HDC)wParam, &rc, st->pal.panel);
            return 1;
        }
        case WM_CTLCOLORSTATIC: {
            if (!st) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, st->pal.text);
            SetBkColor(hdc, st->pal.panel);
            return (LRESULT)st->bg_brush;
        }
        case WM_CTLCOLOREDIT: {
            if (!st) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, st->pal.text);
            SetBkColor(hdc, st->pal.bg);
            return (LRESULT)st->edit_brush;
        }
        case WM_CLOSE:
            if (st) {
                st->done = true;
                st->result = 0;
            }
            return 0;
        case WM_DESTROY:
        case WM_NCDESTROY:
            if (st) {
                if (!st->done) {
                    st->done = true;
                    st->result = 0;
                }
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void ensure_modal_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = modal_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_MODAL_CLASS;
    RegisterClassExW(&wc);
}

static int run_modal_dialog(HWND owner, const wchar_t *title, int w96, int h96,
                            const MpPalette *pal, const MpFonts *fonts,
                            void *extra,
                            LRESULT (*handler)(HWND, UINT, WPARAM, LPARAM, void *)) {
    HINSTANCE hinst = GetModuleHandleW(NULL);
    ensure_modal_class(hinst);

    UINT dpi = mp_os_get_dpi(owner);
    ModalState st;
    memset(&st, 0, sizeof(st));
    if (pal) st.pal = *pal;
    else mp_theme_get_palette(MP_THEME_SYSTEM, &st.pal);
    bool owns_fonts = false;
    if (fonts) {
        st.fonts = *fonts;
    } else {
        mp_fonts_init(&st.fonts, dpi, 100);
        owns_fonts = true;
    }
    st.bg_brush = CreateSolidBrush(st.pal.panel);
    st.edit_brush = CreateSolidBrush(st.pal.bg);
    st.extra = extra;
    st.handler = handler;

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    DWORD exstyle = WS_EX_DLGMODALFRAME;
    RECT adj = { 0, 0, mp_os_scale(w96, dpi), mp_os_scale(h96, dpi) };
    AdjustWindowRectEx(&adj, style, FALSE, exstyle);
    int win_w = adj.right - adj.left;
    int win_h = adj.bottom - adj.top;

    HWND dlg = CreateWindowExW(
        exstyle, MP_MODAL_CLASS, title, style,
        CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
        owner, NULL, hinst, &st);
    if (!dlg) {
        if (st.bg_brush) DeleteObject(st.bg_brush);
        if (st.edit_brush) DeleteObject(st.edit_brush);
        if (owns_fonts) mp_fonts_free(&st.fonts);
        return 0;
    }

    mp_os_apply_dark_titlebar(dlg, st.pal.is_dark);
    dlg_center_on_owner(dlg, owner, win_w, win_h);

    bool reenable_owner = false;
    if (owner && IsWindow(owner) && IsWindowEnabled(owner)) {
        EnableWindow(owner, FALSE);
        reenable_owner = true;
    }

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg;
    while (!st.done) {
        BOOL gm = GetMessageW(&msg, NULL, 0, 0);
        if (gm == 0) {
            /* Preserve WM_QUIT for outer wWinMain loop (never swallow on File -> Exit!) */
            PostQuitMessage((int)msg.wParam);
            st.done = true;
            st.result = 0;
            break;
        }
        if (gm < 0) {
            st.done = true;
            st.result = 0;
            break;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE &&
            (msg.hwnd == dlg || IsChild(dlg, msg.hwnd))) {
            st.done = true;
            st.result = 0;
            break;
        }
        if (IsWindow(dlg) && IsDialogMessageW(dlg, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (!IsWindow(dlg)) {
            st.done = true;
            break;
        }
    }

    if (reenable_owner && owner && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    if (IsWindow(dlg)) {
        DestroyWindow(dlg);
    }
    if (st.bg_brush) DeleteObject(st.bg_brush);
    if (st.edit_brush) DeleteObject(st.edit_brush);
    if (owns_fonts) mp_fonts_free(&st.fonts);
    return st.result;
}

/* ============================================================================
 * 1. Open & Save File Dialogs
 * ============================================================================ */

bool mp_dialog_open_file(HWND owner, wchar_t out_path[MP_RECOVERY_MAX_PATH]) {
    if (!out_path) return false;
    out_path[0] = L'\0';

    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = L"Markdown (*.md;*.markdown;*.txt)\0*.md;*.markdown;*.txt\0All Files (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile   = out_path;
    ofn.nMaxFile    = MP_RECOVERY_MAX_PATH;
    ofn.lpstrTitle  = L"Open Document";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) != FALSE;
}

bool mp_dialog_save_file(HWND owner, const wchar_t *suggested_name, wchar_t out_path[MP_RECOVERY_MAX_PATH]) {
    if (!out_path) return false;
    if (suggested_name && suggested_name[0]) {
        dlg_copy_wstr(out_path, MP_RECOVERY_MAX_PATH, suggested_name);
    } else {
        dlg_copy_wstr(out_path, MP_RECOVERY_MAX_PATH, L"Untitled.md");
    }

    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = L"Markdown (*.md;*.markdown;*.txt)\0*.md;*.markdown;*.txt\0All Files (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile   = out_path;
    ofn.nMaxFile    = MP_RECOVERY_MAX_PATH;
    ofn.lpstrDefExt = L"md";
    ofn.lpstrTitle  = L"Save Document";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
    return GetSaveFileNameW(&ofn) != FALSE;
}

/* ============================================================================
 * 2. Edit Link Modal Dialog (Ctrl+K)
 * ============================================================================ */

#define ID_LINK_LABEL  2001
#define ID_LINK_URL    2002
#define ID_LINK_ERR    2003
#define ID_LINK_REMOVE 2004

typedef struct {
    const char *init_label;
    const char *init_href;
    bool        label_readonly;
    HWND        edit_label;
    HWND        edit_url;
    HWND        lbl_err;
    char       *res_label;
    char       *res_href;
} LinkDlgCtx;

static LRESULT link_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    ModalState *st = (ModalState *)ctx_ptr;
    LinkDlgCtx *lc = (LinkDlgCtx *)st->extra;
    (void)lParam;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(16, dpi);
            int w   = mp_os_scale(430, dpi) - pad * 2;
            int y   = pad;

            HWND lbl1 = CreateWindowExW(0, L"STATIC", L"Link label:", WS_CHILD | WS_VISIBLE,
                                        pad, y, w, mp_os_scale(18, dpi), hwnd, NULL, hi, NULL);
            SendMessageW(lbl1, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);
            y += mp_os_scale(22, dpi);

            DWORD lbl_style = WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL |
                              (lc->label_readonly ? ES_READONLY : 0);
            wchar_t *wl = dlg_utf8_to_wide(lc->init_label ? lc->init_label : "");
            lc->edit_label = CreateWindowExW(0, L"EDIT", wl ? wl : L"", lbl_style,
                                             pad, y, w, mp_os_scale(26, dpi),
                                             hwnd, (HMENU)(intptr_t)ID_LINK_LABEL, hi, NULL);
            free(wl);
            SendMessageW(lc->edit_label, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);
            y += mp_os_scale(36, dpi);

            HWND lbl2 = CreateWindowExW(0, L"STATIC", L"URL (leave empty to remove link):", WS_CHILD | WS_VISIBLE,
                                        pad, y, w, mp_os_scale(18, dpi), hwnd, NULL, hi, NULL);
            SendMessageW(lbl2, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);
            y += mp_os_scale(22, dpi);

            wchar_t *wu = dlg_utf8_to_wide(lc->init_href ? lc->init_href : "");
            lc->edit_url = CreateWindowExW(0, L"EDIT", wu ? wu : L"",
                                           WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
                                           pad, y, w, mp_os_scale(26, dpi),
                                           hwnd, (HMENU)(intptr_t)ID_LINK_URL, hi, NULL);
            free(wu);
            SendMessageW(lc->edit_url, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);
            y += mp_os_scale(32, dpi);

            lc->lbl_err = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                          pad, y, w, mp_os_scale(20, dpi),
                                          hwnd, (HMENU)(intptr_t)ID_LINK_ERR, hi, NULL);
            SendMessageW(lc->lbl_err, WM_SETFONT, (WPARAM)st->fonts.ui_small, FALSE);
            y += mp_os_scale(24, dpi);

            int btn_w = mp_os_scale(84, dpi);
            int btn_h = mp_os_scale(28, dpi);
            int gap   = mp_os_scale(8, dpi);

            if (lc->init_href && lc->init_href[0]) {
                HWND brem = CreateWindowExW(0, L"BUTTON", L"Remove Link",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                            pad, y, mp_os_scale(104, dpi), btn_h,
                                            hwnd, (HMENU)(intptr_t)ID_LINK_REMOVE, hi, NULL);
                SendMessageW(brem, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);
            }

            HWND bcancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                           pad + w - btn_w, y, btn_w, btn_h,
                                           hwnd, (HMENU)(intptr_t)IDCANCEL, hi, NULL);
            SendMessageW(bcancel, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);

            HWND bok = CreateWindowExW(0, L"BUTTON", L"Save Link",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                       pad + w - btn_w * 2 - gap, y, btn_w, btn_h,
                                       hwnd, (HMENU)(intptr_t)IDOK, hi, NULL);
            SendMessageW(bok, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);

            if (lc->label_readonly || (lc->init_label && lc->init_label[0])) {
                SetFocus(lc->edit_url);
                SendMessageW(lc->edit_url, EM_SETSEL, 0, -1);
            } else {
                SetFocus(lc->edit_label);
                SendMessageW(lc->edit_label, EM_SETSEL, 0, -1);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            if ((HWND)lParam == lc->lbl_err) {
                HDC hdc = (HDC)wParam;
                SetTextColor(hdc, st->pal.danger);
                SetBkColor(hdc, st->pal.panel);
                return (LRESULT)st->bg_brush;
            }
            return (LRESULT)-1;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == IDOK) {
                char *lbl = dlg_get_edit_utf8(lc->edit_label);
                char *url = dlg_get_edit_utf8(lc->edit_url);
                /* Trim surrounding spaces on URL */
                char *u = url;
                while (*u == ' ' || *u == '\t') u++;
                size_t ulen = strlen(u);
                while (ulen > 0 && (u[ulen - 1] == ' ' || u[ulen - 1] == '\t')) ulen--;
                if (ulen > 0 && !mp_is_allowed_link_uri(u, ulen)) {
                    SetWindowTextW(lc->lbl_err, L"Unsupported URL scheme. Use https:, http:, mailto:, #anchor, or relative path.");
                    free(lbl);
                    free(url);
                    SetFocus(lc->edit_url);
                    return 0;
                }
                lc->res_label = lbl;
                lc->res_href = mp_strdup_n(u, ulen);
                free(url);
                st->result = 1;
                st->done = true;
                return 0;
            }
            if (id == ID_LINK_REMOVE) {
                lc->res_label = dlg_get_edit_utf8(lc->edit_label);
                lc->res_href = mp_strdup("");
                st->result = 1;
                st->done = true;
                return 0;
            }
            if (id == IDCANCEL) {
                st->result = 0;
                st->done = true;
                return 0;
            }
            return 0;
        }
        default:
            return (LRESULT)-1;
    }
}

bool mp_dialog_edit_link(HWND owner, const MpPalette *pal, const MpFonts *fonts,
                         const char *init_label, const char *init_href,
                         bool label_readonly, char **out_label, char **out_href) {
    if (out_label) *out_label = NULL;
    if (out_href) *out_href = NULL;

    LinkDlgCtx lc;
    memset(&lc, 0, sizeof(lc));
    lc.init_label = init_label;
    lc.init_href = init_href;
    lc.label_readonly = label_readonly;

    int res = run_modal_dialog(owner, L"Insert / Edit Link", 430, 210, pal, fonts, &lc, link_dlg_handler);
    if (res == 1) {
        if (out_label) *out_label = lc.res_label; else free(lc.res_label);
        if (out_href)  *out_href  = lc.res_href;  else free(lc.res_href);
        return true;
    }
    free(lc.res_label);
    free(lc.res_href);
    return false;
}

/* ============================================================================
 * 3. Recent Files & Drafts Modal Picker
 * ============================================================================ */

#define ID_REC_LIST    3001
#define ID_REC_OPEN    3002
#define ID_REC_FORGET  3003

typedef struct {
    const MpRecoveryListItem *items;
    size_t                    count;
    const char               *current_id;
    HWND                      list;
    HWND                      btn_open;
    HWND                      btn_forget;
    int                       selected_index;
} RecentDlgCtx;

static void recent_update_buttons(RecentDlgCtx *rc) {
    int sel = rc->list ? (int)SendMessageW(rc->list, LB_GETCURSEL, 0, 0) : LB_ERR;
    BOOL has = (sel != LB_ERR && (size_t)sel < rc->count) ? TRUE : FALSE;
    if (rc->btn_open) EnableWindow(rc->btn_open, has);
    if (rc->btn_forget) EnableWindow(rc->btn_forget, has);
}

static LRESULT recent_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    ModalState *st = (ModalState *)ctx_ptr;
    RecentDlgCtx *rc = (RecentDlgCtx *)st->extra;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(16, dpi);
            int w   = mp_os_scale(560, dpi) - pad * 2;
            int y   = pad;

            HWND hdr = CreateWindowExW(0, L"STATIC",
                L"Choose a recent file or recoverable draft. Forgetting removes only the draft record.",
                WS_CHILD | WS_VISIBLE, pad, y, w, mp_os_scale(20, dpi), hwnd, NULL, hi, NULL);
            SendMessageW(hdr, WM_SETFONT, (WPARAM)st->fonts.ui_small, FALSE);
            y += mp_os_scale(26, dpi);

            int list_h = mp_os_scale(290, dpi);
            rc->list = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                LBS_OWNERDRAWFIXED | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                pad, y, w, list_h, hwnd, (HMENU)(intptr_t)ID_REC_LIST, hi, NULL);
            SendMessageW(rc->list, LB_SETITEMHEIGHT, 0, (LPARAM)mp_os_scale(46, dpi));

            for (size_t i = 0; i < rc->count; i++) {
                SendMessageW(rc->list, LB_ADDSTRING, 0, (LPARAM)L"");
            }
            if (rc->count > 0) {
                SendMessageW(rc->list, LB_SETCURSEL, 0, 0);
            }
            y += list_h + mp_os_scale(14, dpi);

            int btn_h = mp_os_scale(28, dpi);
            int gap   = mp_os_scale(8, dpi);

            rc->btn_forget = CreateWindowExW(0, L"BUTTON", L"Forget Draft",
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                             pad, y, mp_os_scale(110, dpi), btn_h,
                                             hwnd, (HMENU)(intptr_t)ID_REC_FORGET, hi, NULL);
            SendMessageW(rc->btn_forget, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);

            HWND bclose = CreateWindowExW(0, L"BUTTON", L"Close",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                          pad + w - mp_os_scale(82, dpi), y, mp_os_scale(82, dpi), btn_h,
                                          hwnd, (HMENU)(intptr_t)IDCANCEL, hi, NULL);
            SendMessageW(bclose, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);

            rc->btn_open = CreateWindowExW(0, L"BUTTON", L"Open",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                           pad + w - mp_os_scale(82, dpi) * 2 - gap, y, mp_os_scale(82, dpi), btn_h,
                                           hwnd, (HMENU)(intptr_t)ID_REC_OPEN, hi, NULL);
            SendMessageW(rc->btn_open, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);

            recent_update_buttons(rc);
            SetFocus(rc->count > 0 ? rc->list : bclose);
            return 0;
        }
        case WM_CTLCOLORLISTBOX: {
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, st->pal.text);
            SetBkColor(hdc, st->pal.bg);
            return (LRESULT)st->edit_brush;
        }
        case WM_DRAWITEM: {
            DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lParam;
            if (dis->CtlID != ID_REC_LIST) return (LRESULT)-1;
            if ((int)dis->itemID < 0 || (size_t)dis->itemID >= rc->count) {
                mp_fill_rect(dis->hDC, &dis->rcItem, st->pal.bg);
                return TRUE;
            }
            const MpRecoveryListItem *it = &rc->items[dis->itemID];
            bool selected = (dis->itemState & ODS_SELECTED) != 0;
            bool is_cur = (rc->current_id && rc->current_id[0] && strcmp(rc->current_id, it->id) == 0);
            UINT dpi = mp_os_get_dpi(hwnd);

            COLORREF bg = selected ? st->pal.selected : st->pal.bg;
            mp_fill_rect(dis->hDC, &dis->rcItem, bg);
            RECT sep = { dis->rcItem.left, dis->rcItem.bottom - 1, dis->rcItem.right, dis->rcItem.bottom };
            mp_fill_rect(dis->hDC, &sep, st->pal.line);

            int px = dis->rcItem.left + mp_os_scale(10, dpi);
            int py = dis->rcItem.top + mp_os_scale(5, dpi);
            int rx = dis->rcItem.right - mp_os_scale(10, dpi);

            SetBkMode(dis->hDC, TRANSPARENT);

            /* Size + date on right of line 1 */
            char sz_buf[32];
            mp_format_bytes((uint64_t)it->size, sz_buf, sizeof(sz_buf));
            char meta_line[96];
            if (it->updated_at[0]) {
                snprintf(meta_line, sizeof(meta_line), "%s  |  %.10s", sz_buf, it->updated_at);
            } else {
                snprintf(meta_line, sizeof(meta_line), "%s", sz_buf);
            }
            wchar_t *wmeta = dlg_utf8_to_wide(meta_line);
            int meta_w = mp_os_scale(140, dpi);
            if (wmeta) {
                HGDIOBJ of = SelectObject(dis->hDC, st->fonts.ui_small);
                SetTextColor(dis->hDC, st->pal.muted);
                RECT mr = { rx - meta_w, py, rx, py + mp_os_scale(18, dpi) };
                DrawTextW(dis->hDC, wmeta, -1, &mr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dis->hDC, of);
                free(wmeta);
            }

            /* Title + draft dot + [Current] badge */
            char title_line[256];
            snprintf(title_line, sizeof(title_line), "%s%s%s",
                     it->is_draft ? "* " : "",
                     (it->name && it->name[0]) ? it->name : "Untitled",
                     is_cur ? "  [Current]" : "");
            wchar_t *wt = dlg_utf8_to_wide(title_line);
            if (wt) {
                HGDIOBJ of = SelectObject(dis->hDC, st->fonts.ui_bold);
                SetTextColor(dis->hDC, is_cur ? st->pal.accent : st->pal.text);
                RECT tr = { px, py, rx - meta_w - mp_os_scale(8, dpi), py + mp_os_scale(18, dpi) };
                DrawTextW(dis->hDC, wt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(dis->hDC, of);
                free(wt);
            }

            /* Line 2: path or "(unsaved draft)" + excerpt */
            char sub[320];
            if (it->path && it->path[0]) {
                if (it->excerpt && it->excerpt[0]) {
                    snprintf(sub, sizeof(sub), "%s  --  %s", it->path, it->excerpt);
                } else {
                    snprintf(sub, sizeof(sub), "%s", it->path);
                }
            } else {
                if (it->excerpt && it->excerpt[0]) {
                    snprintf(sub, sizeof(sub), "(unsaved draft)  --  %s", it->excerpt);
                } else {
                    snprintf(sub, sizeof(sub), "(unsaved draft)");
                }
            }
            wchar_t *ws = dlg_utf8_to_wide(sub);
            if (ws) {
                HGDIOBJ of = SelectObject(dis->hDC, st->fonts.ui_small);
                SetTextColor(dis->hDC, st->pal.muted);
                RECT sr = { px, py + mp_os_scale(20, dpi), rx, dis->rcItem.bottom - mp_os_scale(4, dpi) };
                DrawTextW(dis->hDC, ws, -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(dis->hDC, of);
                free(ws);
            }
            return TRUE;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == ID_REC_LIST) {
                if (code == LBN_SELCHANGE) {
                    recent_update_buttons(rc);
                } else if (code == LBN_DBLCLK) {
                    int sel = (int)SendMessageW(rc->list, LB_GETCURSEL, 0, 0);
                    if (sel != LB_ERR && (size_t)sel < rc->count) {
                        rc->selected_index = sel;
                        st->result = MP_RECENT_OPEN;
                        st->done = true;
                    }
                }
                return 0;
            }
            if (id == ID_REC_OPEN || id == IDOK) {
                int sel = (int)SendMessageW(rc->list, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t)sel < rc->count) {
                    rc->selected_index = sel;
                    st->result = MP_RECENT_OPEN;
                    st->done = true;
                }
                return 0;
            }
            if (id == ID_REC_FORGET) {
                int sel = (int)SendMessageW(rc->list, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t)sel < rc->count) {
                    rc->selected_index = sel;
                    st->result = MP_RECENT_FORGET;
                    st->done = true;
                }
                return 0;
            }
            if (id == IDCANCEL) {
                st->result = MP_RECENT_CANCEL;
                st->done = true;
                return 0;
            }
            return 0;
        }
        default:
            return (LRESULT)-1;
    }
}

MpRecentDialogAction mp_dialog_show_recents(HWND owner, const MpPalette *pal, const MpFonts *fonts,
                                            const MpRecoveryListItem *items, size_t count,
                                            const char *current_id, char out_selected_id[40]) {
    if (out_selected_id) out_selected_id[0] = '\0';
    RecentDlgCtx rc;
    memset(&rc, 0, sizeof(rc));
    rc.items = items;
    rc.count = count;
    rc.current_id = current_id;
    rc.selected_index = -1;

    int res = run_modal_dialog(owner, L"Recent Files & Drafts", 560, 390, pal, fonts, &rc, recent_dlg_handler);
    if ((res == MP_RECENT_OPEN || res == MP_RECENT_FORGET) &&
        rc.selected_index >= 0 && (size_t)rc.selected_index < count && out_selected_id) {
        dlg_copy_cstr(out_selected_id, 40, items[rc.selected_index].id);
        return (MpRecentDialogAction)res;
    }
    return MP_RECENT_CANCEL;
}

/* ============================================================================
 * 4. Keyboard Shortcuts & Help Modal
 * ============================================================================ */

static const wchar_t *HELP_TEXT =
    L"FILES & WINDOWS\r\n"
    L"  Ctrl+N                  New document\r\n"
    L"  Ctrl+Shift+N            New Markpad window\r\n"
    L"  Ctrl+O                  Open file\r\n"
    L"  Ctrl+S / Ctrl+Shift+S   Save / Save As\r\n"
    L"  Ctrl+W                  Close window (keeps recoverable draft)\r\n"
    L"  Ctrl+Tab                Toggle Formatted / Raw Markdown\r\n"
    L"  Ctrl+= / Ctrl+- / Ctrl+0  Zoom in / out / reset to 100%\r\n"
    L"\r\n"
    L"EDITING & FORMATTING\r\n"
    L"  Ctrl+Z / Ctrl+Y         Undo / Redo\r\n"
    L"  Ctrl+B / Ctrl+I / Ctrl+U  Bold / Italic / Underline\r\n"
    L"  Ctrl+K                  Insert or edit link\r\n"
    L"  Ctrl+F / Ctrl+H         Find / Find & Replace\r\n"
    L"\r\n"
    L"CALCULATOR & INLINE EVAL\r\n"
    L"  Alt+Shift+Up / Down     Show / hide Calculator\r\n"
    L"  Alt+Shift+Right         Send selection to Calculator\r\n"
    L"  Alt+Shift+Left          Insert Calculator result into document\r\n"
    L"  Alt+Shift+NumpadEnter   Insert Calculator result into document\r\n"
    L"  Ctrl+Alt+Shift+Right    Evaluate selection inline (= result)\r\n"
    L"\r\n"
    L"SPREADSHEET\r\n"
    L"  Ctrl+Alt+Up / Down      Show / hide Spreadsheet\r\n"
    L"  Ctrl+Alt+Right          Send selection to Spreadsheet\r\n"
    L"  Ctrl+Alt+Left           Insert Spreadsheet cell/range into document\r\n"
    L"  Ctrl+Alt+NumpadEnter    Insert Spreadsheet cell/range into document\r\n";

static LRESULT help_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    ModalState *st = (ModalState *)ctx_ptr;
    (void)lParam;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(16, dpi);
            int w   = mp_os_scale(520, dpi) - pad * 2;
            int y   = pad;

            HWND edit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", HELP_TEXT,
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                pad, y, w, mp_os_scale(320, dpi), hwnd, NULL, hi, NULL);
            SendMessageW(edit, WM_SETFONT, (WPARAM)st->fonts.code, FALSE);
            y += mp_os_scale(334, dpi);

            HWND bok = CreateWindowExW(
                0, L"BUTTON", L"Close",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                pad + w - mp_os_scale(84, dpi), y, mp_os_scale(84, dpi), mp_os_scale(28, dpi),
                hwnd, (HMENU)(intptr_t)IDOK, hi, NULL);
            SendMessageW(bok, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);
            SetFocus(bok);
            return 0;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == IDOK || id == IDCANCEL) {
                st->done = true;
                st->result = 0;
                return 0;
            }
            return 0;
        }
        default:
            return (LRESULT)-1;
    }
}

void mp_dialog_show_help(HWND owner, const MpPalette *pal, const MpFonts *fonts) {
    run_modal_dialog(owner, L"Keyboard Shortcuts — Markpad", 520, 396, pal, fonts, NULL, help_dlg_handler);
}

/* ============================================================================
 * 5. External File Conflict Dialog
 * ============================================================================ */

#define ID_CONF_OVERWRITE 4001
#define ID_CONF_SAVECOPY  4002

typedef struct {
    const char *file_name;
} ConflictCtx;

static LRESULT conflict_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    ModalState *st = (ModalState *)ctx_ptr;
    ConflictCtx *cc = (ConflictCtx *)st->extra;
    (void)lParam;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(18, dpi);
            int w   = mp_os_scale(450, dpi) - pad * 2;
            int y   = pad;

            char msg_u8[512];
            snprintf(msg_u8, sizeof(msg_u8),
                     "\"%s\" changed on disk since Markpad opened or last saved it.\r\n\r\n"
                     "Choose Overwrite to replace the file on disk with your version, "
                     "Save as copy to write to a new file, or Cancel to keep editing.",
                     (cc->file_name && cc->file_name[0]) ? cc->file_name : "This file");
            wchar_t *wmsg = dlg_utf8_to_wide(msg_u8);
            HWND lbl = CreateWindowExW(0, L"STATIC", wmsg ? wmsg : L"",
                                       WS_CHILD | WS_VISIBLE,
                                       pad, y, w, mp_os_scale(82, dpi), hwnd, NULL, hi, NULL);
            free(wmsg);
            SendMessageW(lbl, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);
            y += mp_os_scale(94, dpi);

            int btn_h = mp_os_scale(28, dpi);
            int gap   = mp_os_scale(8, dpi);
            int w_can = mp_os_scale(78, dpi);
            int w_cpy = mp_os_scale(108, dpi);
            int w_ovr = mp_os_scale(92, dpi);

            HWND bcan = CreateWindowExW(0, L"BUTTON", L"Cancel",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                        pad + w - w_can, y, w_can, btn_h,
                                        hwnd, (HMENU)(intptr_t)IDCANCEL, hi, NULL);
            SendMessageW(bcan, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);

            HWND bcpy = CreateWindowExW(0, L"BUTTON", L"Save as copy",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                        pad + w - w_can - gap - w_cpy, y, w_cpy, btn_h,
                                        hwnd, (HMENU)(intptr_t)ID_CONF_SAVECOPY, hi, NULL);
            SendMessageW(bcpy, WM_SETFONT, (WPARAM)st->fonts.ui_bold, FALSE);

            HWND bovr = CreateWindowExW(0, L"BUTTON", L"Overwrite",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                        pad + w - w_can - gap - w_cpy - gap - w_ovr, y, w_ovr, btn_h,
                                        hwnd, (HMENU)(intptr_t)ID_CONF_OVERWRITE, hi, NULL);
            SendMessageW(bovr, WM_SETFONT, (WPARAM)st->fonts.ui, FALSE);

            SetFocus(bcpy);
            return 0;
        }
        case WM_COMMAND: {
            WORD id = LOWORD(wParam);
            if (id == ID_CONF_OVERWRITE) {
                st->result = MP_CONFLICT_OVERWRITE;
                st->done = true;
                return 0;
            }
            if (id == ID_CONF_SAVECOPY || id == IDOK) {
                st->result = MP_CONFLICT_SAVE_COPY;
                st->done = true;
                return 0;
            }
            if (id == IDCANCEL) {
                st->result = MP_CONFLICT_CANCEL;
                st->done = true;
                return 0;
            }
            return 0;
        }
        default:
            return (LRESULT)-1;
    }
}

MpConflictChoice mp_dialog_external_conflict(HWND owner, const MpPalette *pal, const MpFonts *fonts,
                                             const char *file_name) {
    ConflictCtx cc;
    cc.file_name = file_name;
    int res = run_modal_dialog(owner, L"File Changed on Disk", 450, 160, pal, fonts, &cc, conflict_dlg_handler);
    if (res == MP_CONFLICT_OVERWRITE) return MP_CONFLICT_OVERWRITE;
    if (res == MP_CONFLICT_SAVE_COPY) return MP_CONFLICT_SAVE_COPY;
    return MP_CONFLICT_CANCEL;
}
