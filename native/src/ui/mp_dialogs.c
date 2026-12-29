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

static void dlg_draw_themed_button(const ModalState *st, const DRAWITEMSTRUCT *dis) {
    if (!st || !dis || dis->CtlType != ODT_BUTTON) return;
    UINT dpi = mp_os_get_dpi(dis->hwndItem);
    int rad = mp_os_scale(4, dpi);
    bool is_primary = (dis->CtlID == IDOK || dis->CtlID == 4002);
    bool pressed    = (dis->itemState & ODS_SELECTED) != 0;
    bool focused    = (dis->itemState & ODS_FOCUS) != 0;
    bool disabled   = (dis->itemState & ODS_DISABLED) != 0;

    COLORREF fill   = is_primary ? st->pal.accent : st->pal.chrome;
    COLORREF border = is_primary ? st->pal.accent : st->pal.line_strong;
    COLORREF txt    = is_primary ? st->pal.bg     : st->pal.text;

    if (disabled) {
        fill   = st->pal.chrome;
        border = st->pal.line;
        txt    = st->pal.muted;
    } else if (pressed) {
        fill   = st->pal.selected;
        border = st->pal.accent;
        txt    = st->pal.text;
    } else if (focused) {
        border = st->pal.accent;
    }

    mp_fill_rect(dis->hDC, &dis->rcItem, st->pal.panel);
    mp_draw_round_rect(dis->hDC, &dis->rcItem, rad, fill, border);

    wchar_t text[128];
    text[0] = L'\0';
    GetWindowTextW(dis->hwndItem, text, 128);
    HGDIOBJ old_font = SelectObject(dis->hDC, is_primary ? st->fonts.ui_bar_bold : st->fonts.ui_bar);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, txt);
    RECT tr = dis->rcItem;
    DrawTextW(dis->hDC, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dis->hDC, old_font);
}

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
        case WM_DRAWITEM: {
            if (st && lParam) {
                const DRAWITEMSTRUCT *dis = (const DRAWITEMSTRUCT *)lParam;
                if (dis->CtlType == ODT_BUTTON) {
                    dlg_draw_themed_button(st, dis);
                    return TRUE;
                }
            }
            break;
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
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN &&
            (msg.hwnd == dlg || IsChild(dlg, msg.hwnd))) {
            wchar_t cls[32];
            cls[0] = L'\0';
            if (GetClassNameW(msg.hwnd, cls, 32) > 0 && _wcsicmp(cls, L"Button") == 0) {
                SendMessageW(msg.hwnd, BM_CLICK, 0, 0);
            } else {
                SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
            }
            continue;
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
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                            pad, y, mp_os_scale(104, dpi), btn_h,
                                            hwnd, (HMENU)(intptr_t)ID_LINK_REMOVE, hi, NULL);
                SendMessageW(brem, WM_SETFONT, (WPARAM)st->fonts.ui_bar, FALSE);
            }

            HWND bcancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                           pad + w - btn_w, y, btn_w, btn_h,
                                           hwnd, (HMENU)(intptr_t)IDCANCEL, hi, NULL);
            SendMessageW(bcancel, WM_SETFONT, (WPARAM)st->fonts.ui_bar, FALSE);

            HWND bok = CreateWindowExW(0, L"BUTTON", L"Save Link",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                       pad + w - btn_w * 2 - gap, y, btn_w, btn_h,
                                       hwnd, (HMENU)(intptr_t)IDOK, hi, NULL);
            SendMessageW(bok, WM_SETFONT, (WPARAM)st->fonts.ui_bar_bold, FALSE);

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
 * 3. About Markpad Modal (Dark/Light Themed)
 * ============================================================================ */

typedef struct {
    HICON hicon;
} AboutDlgCtx;

static LRESULT about_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    (void)lParam;
    ModalState *st = (ModalState *)ctx_ptr;
    AboutDlgCtx *ac = (AboutDlgCtx *)st->extra;
    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(20, dpi);
            int cw  = mp_os_scale(420, dpi);
            int ch  = mp_os_scale(216, dpi);
            int ico = mp_os_scale(32, dpi);
            if (ac) {
                ac->hicon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(IDI_MARKPAD_APP), IMAGE_ICON, ico, ico, 0);
            }
            int btn_w = mp_os_scale(82, dpi);
            int btn_h = mp_os_scale(28, dpi);
            HWND bok = CreateWindowExW(0, L"BUTTON", L"OK",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                cw - pad - btn_w, ch - pad - btn_h, btn_w, btn_h,
                hwnd, (HMENU)(intptr_t)IDOK, hi, NULL);
            SendMessageW(bok, WM_SETFONT, (WPARAM)st->fonts.ui_bar_bold, FALSE);
            SetFocus(bok);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            mp_fill_rect(hdc, &rc, st->pal.panel);

            UINT dpi = mp_os_get_dpi(hwnd);
            int pad = mp_os_scale(20, dpi);
            int ico = mp_os_scale(32, dpi);
            int tx  = pad + ico + mp_os_scale(14, dpi);
            int rw  = rc.right - pad;

            if (ac && ac->hicon) {
                DrawIconEx(hdc, pad, pad, ac->hicon, ico, ico, 0, NULL, DI_NORMAL);
            }

            SetBkMode(hdc, TRANSPARENT);
            HGDIOBJ of = SelectObject(hdc, st->fonts.h3);
            SetTextColor(hdc, st->pal.text);
            RECT tr = { tx, pad - mp_os_scale(2, dpi), rw, pad + mp_os_scale(22, dpi) };
            DrawTextW(hdc, L"Markpad 0.2.0", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            SelectObject(hdc, st->fonts.ui_small);
            SetTextColor(hdc, st->pal.muted);
            RECT sr = { tx, pad + mp_os_scale(20, dpi), rw, pad + mp_os_scale(38, dpi) };
            DrawTextW(hdc, L"Local Markdown notepad", -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            int div_y = pad + ico + mp_os_scale(16, dpi);
            RECT div_rc = { pad, div_y, rw, div_y + 1 };
            mp_fill_rect(hdc, &div_rc, st->pal.line);

            SelectObject(hdc, st->fonts.ui_bar);
            SetTextColor(hdc, st->pal.text);
            RECT br = { pad, div_y + mp_os_scale(12, dpi), rw, rc.bottom - pad - mp_os_scale(38, dpi) };
            DrawTextW(hdc,
                L"A local Markdown notepad with a calculator, spreadsheet, and recoverable drafts.\r\n\r\n"
                L"Closing a window preserves its document in Recent Files & Drafts. Saving writes a plain Markdown file.",
                -1, &br, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);

            SelectObject(hdc, of);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
                st->result = 0;
                st->done = true;
                return 0;
            }
            return 0;
        case WM_DESTROY:
            if (ac && ac->hicon) {
                DestroyIcon(ac->hicon);
                ac->hicon = NULL;
            }
            return (LRESULT)-1;
        default:
            return (LRESULT)-1;
    }
}

void mp_dialog_show_about(HWND owner, const MpPalette *pal, const MpFonts *fonts) {
    AboutDlgCtx ac;
    memset(&ac, 0, sizeof(ac));
    run_modal_dialog(owner, L"About Markpad", 420, 216, pal, fonts, &ac, about_dlg_handler);
    if (ac.hicon) DestroyIcon(ac.hicon);
}

/* ============================================================================
 * 4. Keyboard Shortcuts & Help Modal
 * ============================================================================ */

static const wchar_t *HELP_TEXT =
    L"EDITOR\r\n"
    L"  Ctrl+Tab                       Switch formatted / raw\r\n"
    L"  Ctrl+N                         New Markpad in this window\r\n"
    L"  Ctrl+Shift+N                   New Markpad Window\r\n"
    L"  Ctrl+O                         Open file\r\n"
    L"  Ctrl+S / Ctrl+Shift+S          Save / Save As\r\n"
    L"  Ctrl+W                         Close window (keeps recoverable draft)\r\n"
    L"  Ctrl+B / I / U / K             Bold / Italic / Underline / Link\r\n"
    L"  Ctrl+E / Ctrl+Shift+C          Inline code / Code block\r\n"
    L"  Ctrl+Shift+7 / 8 / 9           Numbered list / Bulleted list (or Ctrl+Shift+L) / Quote\r\n"
    L"  Ctrl+Alt+0 / 1 / 2 / 3         Paragraph / Heading 1 / 2 / 3\r\n"
    L"  Ctrl+Shift+X                   Strikethrough\r\n"
    L"  Ctrl+= / - / 0 / Ctrl+wheel    Zoom in / out / reset to 100%\r\n"
    L"  Ctrl+F / H                     Find / Replace\r\n"
    L"\r\n"
    L"CALCULATOR \x00B7 ALT+SHIFT\r\n"
    L"  Alt+Shift+Right                Send selected number or equation to calculator\r\n"
    L"  Alt+Shift+Left / keypad Enter  Insert calculator result in document\r\n"
    L"  Alt+Shift+Up / Down            Show / Hide calculator\r\n"
    L"\r\n"
    L"SPREADSHEET \x00B7 ALT+CTRL\r\n"
    L"  Alt+Ctrl+Right                 Send selection to active cell\r\n"
    L"  Alt+Ctrl+Left / keypad Enter   Insert selected cells as linked text / a linked table\r\n"
    L"  Alt+Ctrl+Up / Down             Show / Hide spreadsheet\r\n"
    L"  F2 / Escape                    Edit cell / Cancel edit\r\n"
    L"  Ctrl+D / R                     Fill down / right\r\n"
    L"  Ctrl+PageUp / PageDown         Switch worksheet\r\n"
    L"  Ctrl / Shift + header click    Toggle individual / select consecutive rows or columns\r\n"
    L"  Double-click a header edge     Auto-fit that row/column or the selected headers\r\n"
    L"  Drag left of A / above 1       Set all column widths / all row heights\r\n"
    L"\r\n"
    L"INLINE CALCULATION\r\n"
    L"  Alt+Ctrl+Shift+Right           Append \" = result\" after selected equation\r\n"
    L"\r\n"
    L"Use the Alt modifier with every calculator or spreadsheet transfer. The Enter\r\n"
    L"shortcuts use the numeric keypad. Calculator state is temporary. Worksheets are\r\n"
    L"saved as readable Markdown tables, with hidden formula metadata. Percent is\r\n"
    L"arithmetic: 10% = 0.1. Currency symbols are ignored; amounts are not converted.\r\n";

typedef struct {
    HWND edit;
} HelpDlgCtx;

static LRESULT help_dlg_handler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, void *ctx_ptr) {
    ModalState *st = (ModalState *)ctx_ptr;
    HelpDlgCtx *hc = (HelpDlgCtx *)st->extra;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = mp_os_get_dpi(hwnd);
            HINSTANCE hi = GetModuleHandleW(NULL);
            int pad = mp_os_scale(16, dpi);
            int w   = mp_os_scale(620, dpi) - pad * 2;
            int y   = pad;
            int eh  = mp_os_scale(404, dpi);

            HWND edit = CreateWindowExW(
                0, L"EDIT", HELP_TEXT,
                WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                pad, y, w, eh, hwnd, NULL, hi, NULL);
            if (hc) hc->edit = edit;
            SendMessageW(edit, WM_SETFONT, (WPARAM)st->fonts.code, FALSE);
            SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                         MAKELPARAM(mp_os_scale(8, dpi), mp_os_scale(8, dpi)));
            mp_os_apply_dark_scrollbars(edit, st->pal.is_dark);
            y += eh + mp_os_scale(14, dpi);

            HWND bok = CreateWindowExW(
                0, L"BUTTON", L"Close",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                pad + w - mp_os_scale(84, dpi), y, mp_os_scale(84, dpi), mp_os_scale(28, dpi),
                hwnd, (HMENU)(intptr_t)IDOK, hi, NULL);
            SendMessageW(bok, WM_SETFONT, (WPARAM)st->fonts.ui_bar_bold, FALSE);
            SetFocus(bok);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            if (hc && (HWND)lParam == hc->edit) {
                HDC hdc = (HDC)wParam;
                SetTextColor(hdc, st->pal.text);
                SetBkColor(hdc, st->pal.bg);
                return (LRESULT)st->edit_brush;
            }
            return (LRESULT)-1;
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
    HelpDlgCtx hc;
    memset(&hc, 0, sizeof(hc));
    run_modal_dialog(owner, L"Keyboard Shortcuts \x2014 Markpad", 620, 476, pal, fonts, &hc, help_dlg_handler);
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
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                        pad + w - w_can, y, w_can, btn_h,
                                        hwnd, (HMENU)(intptr_t)IDCANCEL, hi, NULL);
            SendMessageW(bcan, WM_SETFONT, (WPARAM)st->fonts.ui_bar, FALSE);

            HWND bcpy = CreateWindowExW(0, L"BUTTON", L"Save as copy",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                        pad + w - w_can - gap - w_cpy, y, w_cpy, btn_h,
                                        hwnd, (HMENU)(intptr_t)ID_CONF_SAVECOPY, hi, NULL);
            SendMessageW(bcpy, WM_SETFONT, (WPARAM)st->fonts.ui_bar_bold, FALSE);

            HWND bovr = CreateWindowExW(0, L"BUTTON", L"Overwrite",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                        pad + w - w_can - gap - w_cpy - gap - w_ovr, y, w_ovr, btn_h,
                                        hwnd, (HMENU)(intptr_t)ID_CONF_OVERWRITE, hi, NULL);
            SendMessageW(bovr, WM_SETFONT, (WPARAM)st->fonts.ui_bar, FALSE);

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
