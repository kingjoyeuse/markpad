#include "mp_win32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_FINDBAR_CLASS L"MarkpadFindBar"

#define ID_FIND_EDIT     1001
#define ID_REPLACE_EDIT  1002

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER  0x1501
#endif

typedef enum {
    FB_BTN_NONE = -1,
    FB_BTN_CASE = 0,
    FB_BTN_WORD,
    FB_BTN_REGEX,
    FB_BTN_PREV,
    FB_BTN_NEXT,
    FB_BTN_REPLACE_ONE,
    FB_BTN_REPLACE_ALL,
    FB_BTN_CLOSE,
    FB_BTN_COUNT
} FindBarBtn;

struct MpFindBar {
    HWND               hwnd;
    HWND               parent;
    HINSTANCE          hinst;
    MpPalette          pal;
    MpFonts            fonts;
    MpFindBarCallbacks cbs;

    HWND               edit_find;
    HWND               edit_replace;
    WNDPROC            orig_find_proc;
    WNDPROC            orig_replace_proc;
    HBRUSH             edit_brush;

    bool               open;
    bool               show_replace;
    bool               suppress_change;
    MpFindOptions      opts;

    char               count_text[96];
    bool               count_is_error;

    RECT               rc_find_box;
    RECT               rc_replace_box;
    RECT               rc_count;
    RECT               rc_btn[FB_BTN_COUNT];

    int                hover_btn;
    int                pressed_btn;
    bool               tracking_mouse;
};

static wchar_t *fb_utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

static char *fb_get_edit_utf8(HWND edit) {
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

static void fb_notify_query(MpFindBar *fb) {
    if (!fb || !fb->cbs.on_query_changed) return;
    char *q = fb_get_edit_utf8(fb->edit_find);
    fb->cbs.on_query_changed(fb->cbs.user_data, q ? q : "", &fb->opts);
    free(q);
}

static void fb_notify_replace(MpFindBar *fb, bool all) {
    if (!fb) return;
    char *rep = fb_get_edit_utf8(fb->edit_replace);
    if (all) {
        if (fb->cbs.on_replace_all) fb->cbs.on_replace_all(fb->cbs.user_data, rep ? rep : "");
    } else {
        if (fb->cbs.on_replace_one) fb->cbs.on_replace_one(fb->cbs.user_data, rep ? rep : "");
    }
    free(rep);
}

static void fb_rebuild_brush(MpFindBar *fb) {
    if (!fb) return;
    if (fb->edit_brush) {
        DeleteObject(fb->edit_brush);
        fb->edit_brush = NULL;
    }
    fb->edit_brush = CreateSolidBrush(fb->pal.bg);
}

static void fb_layout(MpFindBar *fb) {
    if (!fb || !fb->hwnd) return;
    RECT rc;
    GetClientRect(fb->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    UINT dpi = mp_os_get_dpi(fb->hwnd);

    int pad_x = mp_os_scale(12, dpi);
    int pad_y = mp_os_scale(6, dpi);
    int row_h = mp_os_scale(26, dpi);
    int gap   = mp_os_scale(5, dpi);

    for (int i = 0; i < FB_BTN_COUNT; i++) SetRectEmpty(&fb->rc_btn[i]);
    SetRectEmpty(&fb->rc_find_box);
    SetRectEmpty(&fb->rc_replace_box);
    SetRectEmpty(&fb->rc_count);

    if (w <= 0 || h <= 0) return;

    int y1 = pad_y;
    int btn_sq = row_h; /* crisp 26x26 dp square buttons */

    /* Flush-right borderless close button */
    int close_left = w - pad_x - btn_sq;
    if (close_left < pad_x) close_left = pad_x;
    SetRect(&fb->rc_btn[FB_BTN_CLOSE], close_left, y1, close_left + btn_sq, y1 + row_h);

    /* Left-to-right row 1: [Find input 176dp] [Aa] [W] [.*] [count] [↑] [↓] ... [×] */
    int right_limit = close_left - gap;
    int togs_w = 3 * btn_sq + 2 * gap;
    int nav_w  = 2 * btn_sq + gap;
    int min_count_w = mp_os_scale(56, dpi);

    int find_w = mp_os_scale(176, dpi);
    int max_find_w = right_limit - pad_x - togs_w - nav_w - 3 * gap;
    if (max_find_w < mp_os_scale(72, dpi)) max_find_w = mp_os_scale(72, dpi);
    if (find_w > max_find_w) find_w = max_find_w;

    int x = pad_x;
    SetRect(&fb->rc_find_box, x, y1, x + find_w, y1 + row_h);
    x += find_w + gap;

    SetRect(&fb->rc_btn[FB_BTN_CASE], x, y1, x + btn_sq, y1 + row_h);
    x += btn_sq + gap;
    SetRect(&fb->rc_btn[FB_BTN_WORD], x, y1, x + btn_sq, y1 + row_h);
    x += btn_sq + gap;
    SetRect(&fb->rc_btn[FB_BTN_REGEX], x, y1, x + btn_sq, y1 + row_h);
    x += btn_sq + gap;

    /* Match count sits between toggles and ↑/↓ arrows */
    int avail_count = right_limit - x - nav_w - gap;
    if (avail_count >= mp_os_scale(32, dpi)) {
        int count_w = min_count_w;
        if (fb->count_text[0]) {
            HDC hdc = GetDC(fb->hwnd);
            if (hdc) {
                HGDIOBJ of = SelectObject(hdc, fb->fonts.ui_tiny);
                wchar_t *wc = fb_utf8_to_wide(fb->count_text);
                if (wc) {
                    SIZE sz = { 0, 0 };
                    GetTextExtentPoint32W(hdc, wc, (int)wcslen(wc), &sz);
                    int need = sz.cx + mp_os_scale(8, dpi);
                    if (need > count_w) count_w = need;
                    free(wc);
                }
                SelectObject(hdc, of);
                ReleaseDC(fb->hwnd, hdc);
            }
        }
        int max_cw = mp_os_scale(160, dpi);
        if (count_w > max_cw) count_w = max_cw;
        if (count_w > avail_count) count_w = avail_count;
        SetRect(&fb->rc_count, x, y1, x + count_w, y1 + row_h);
        x += count_w + gap;
    }

    if (x + btn_sq <= right_limit) {
        SetRect(&fb->rc_btn[FB_BTN_PREV], x, y1, x + btn_sq, y1 + row_h);
        x += btn_sq + gap;
    }
    if (x + btn_sq <= right_limit) {
        SetRect(&fb->rc_btn[FB_BTN_NEXT], x, y1, x + btn_sq, y1 + row_h);
    }

    int inset_x = mp_os_scale(7, dpi);
    int inset_y = mp_os_scale(4, dpi);
    if (fb->edit_find) {
        int ew = (fb->rc_find_box.right - fb->rc_find_box.left) - inset_x * 2;
        int eh = (fb->rc_find_box.bottom - fb->rc_find_box.top) - inset_y * 2;
        if (ew < 10) ew = 10;
        if (eh < 10) eh = 10;
        MoveWindow(fb->edit_find, fb->rc_find_box.left + inset_x, fb->rc_find_box.top + inset_y, ew, eh, TRUE);
        ShowWindow(fb->edit_find, SW_SHOW);
    }

    if (fb->show_replace) {
        int y2 = y1 + row_h + mp_os_scale(6, dpi);
        int rep_one_w = mp_os_scale(62, dpi);
        int rep_all_w = mp_os_scale(38, dpi);
        SetRect(&fb->rc_replace_box, pad_x, y2, pad_x + find_w, y2 + row_h);
        int bx = pad_x + find_w + gap;
        SetRect(&fb->rc_btn[FB_BTN_REPLACE_ONE], bx, y2, bx + rep_one_w, y2 + row_h);
        bx += rep_one_w + gap;
        SetRect(&fb->rc_btn[FB_BTN_REPLACE_ALL], bx, y2, bx + rep_all_w, y2 + row_h);

        if (fb->edit_replace) {
            int ew = (fb->rc_replace_box.right - fb->rc_replace_box.left) - inset_x * 2;
            int eh = (fb->rc_replace_box.bottom - fb->rc_replace_box.top) - inset_y * 2;
            if (ew < 10) ew = 10;
            if (eh < 10) eh = 10;
            MoveWindow(fb->edit_replace, fb->rc_replace_box.left + inset_x, fb->rc_replace_box.top + inset_y, ew, eh, TRUE);
            ShowWindow(fb->edit_replace, SW_SHOW);
        }
    } else if (fb->edit_replace) {
        ShowWindow(fb->edit_replace, SW_HIDE);
    }
}

static int fb_hit_test(const MpFindBar *fb, POINT pt) {
    for (int i = 0; i < FB_BTN_COUNT; i++) {
        if (!IsRectEmpty(&fb->rc_btn[i]) && PtInRect(&fb->rc_btn[i], pt)) {
            return i;
        }
    }
    return FB_BTN_NONE;
}

static void fb_draw_vector_glyph(HDC hdc, const RECT *rc, int id, COLORREF color, UINT dpi) {
    int cx = (rc->left + rc->right) / 2;
    int cy = (rc->top + rc->bottom) / 2;
    int stroke = (dpi >= 136) ? 2 : 1;
    HPEN pen = CreatePen(PS_SOLID, stroke, color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);

    if (id == FB_BTN_PREV) {
        /* Crisp upward arrow ↑ */
        int dy = mp_os_scale(5, dpi);
        int dx = mp_os_scale(4, dpi);
        MoveToEx(hdc, cx, cy + dy, NULL);
        LineTo(hdc, cx, cy - dy);
        MoveToEx(hdc, cx - dx, cy - dy + dx, NULL);
        LineTo(hdc, cx, cy - dy);
        LineTo(hdc, cx + dx + 1, cy - dy + dx + 1);
    } else if (id == FB_BTN_NEXT) {
        /* Crisp downward arrow ↓ */
        int dy = mp_os_scale(5, dpi);
        int dx = mp_os_scale(4, dpi);
        MoveToEx(hdc, cx, cy - dy, NULL);
        LineTo(hdc, cx, cy + dy);
        MoveToEx(hdc, cx - dx, cy + dy - dx, NULL);
        LineTo(hdc, cx, cy + dy);
        LineTo(hdc, cx + dx + 1, cy + dy - dx - 1);
    } else if (id == FB_BTN_CLOSE) {
        /* Crisp × close glyph */
        int d = mp_os_scale(4, dpi);
        MoveToEx(hdc, cx - d, cy - d, NULL);
        LineTo(hdc, cx + d + 1, cy + d + 1);
        MoveToEx(hdc, cx + d, cy - d, NULL);
        LineTo(hdc, cx - d - 1, cy + d + 1);
    }

    SelectObject(hdc, old_pen);
    DeleteObject(pen);
}

static void fb_draw_toggle(HDC hdc, const MpFindBar *fb, int id, const wchar_t *label, bool active) {
    const RECT *rc = &fb->rc_btn[id];
    if (IsRectEmpty(rc)) return;
    UINT dpi = mp_os_get_dpi(fb->hwnd);
    int rad = mp_os_scale(4, dpi);

    COLORREF fill   = fb->pal.bg;
    COLORREF border = fb->pal.line;
    COLORREF txt    = fb->pal.muted;

    if (active) {
        fill   = fb->pal.accent_soft;
        border = fb->pal.accent;
        txt    = fb->pal.accent;
    } else if (fb->pressed_btn == id) {
        fill   = fb->pal.selected;
        border = fb->pal.line_strong;
        txt    = fb->pal.text;
    } else if (fb->hover_btn == id) {
        fill   = fb->pal.hover;
        border = fb->pal.line_strong;
        txt    = fb->pal.text;
    }

    mp_draw_round_rect(hdc, rc, rad, fill, border);
    HGDIOBJ old_font = SelectObject(hdc, fb->fonts.ui_bar_bold);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, txt);
    RECT tr = *rc;
    DrawTextW(hdc, label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);
}

static void fb_draw_flat_button(HDC hdc, const MpFindBar *fb, int id, const wchar_t *label) {
    const RECT *rc = &fb->rc_btn[id];
    if (IsRectEmpty(rc)) return;
    UINT dpi = mp_os_get_dpi(fb->hwnd);
    int rad = mp_os_scale(4, dpi);

    COLORREF txt = fb->pal.text;
    if (fb->pressed_btn == id) {
        mp_draw_round_rect(hdc, rc, rad, fb->pal.selected, fb->pal.selected);
    } else if (fb->hover_btn == id) {
        mp_draw_round_rect(hdc, rc, rad, fb->pal.hover, fb->pal.hover);
    } else if (id == FB_BTN_CLOSE) {
        txt = fb->pal.muted;
    }

    if (id == FB_BTN_PREV || id == FB_BTN_NEXT || id == FB_BTN_CLOSE) {
        fb_draw_vector_glyph(hdc, rc, id, txt, dpi);
    } else if (label) {
        HGDIOBJ old_font = SelectObject(hdc, fb->fonts.ui_bar);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, txt);
        RECT tr = *rc;
        DrawTextW(hdc, label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, old_font);
    }
}

static void fb_paint(MpFindBar *fb) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(fb->hwnd, &ps);
    RECT rc;
    GetClientRect(fb->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(fb->hwnd, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, fb->pal.chrome);

    /* Bottom hairline border */
    RECT bot = { 0, h - 1, w, h };
    mp_fill_rect(mem, &bot, fb->pal.line);

    UINT dpi = mp_os_get_dpi(fb->hwnd);
    int rad = mp_os_scale(4, dpi);
    HWND focused = GetFocus();

    if (!IsRectEmpty(&fb->rc_find_box)) {
        COLORREF border = (focused == fb->edit_find) ? fb->pal.accent : fb->pal.line;
        mp_draw_round_rect(mem, &fb->rc_find_box, rad, fb->pal.bg, border);
    }
    if (fb->show_replace && !IsRectEmpty(&fb->rc_replace_box)) {
        COLORREF border = (focused == fb->edit_replace) ? fb->pal.accent : fb->pal.line;
        mp_draw_round_rect(mem, &fb->rc_replace_box, rad, fb->pal.bg, border);
    }

    fb_draw_toggle(mem, fb, FB_BTN_CASE, L"Aa", fb->opts.case_sensitive);
    fb_draw_toggle(mem, fb, FB_BTN_WORD, L"W", fb->opts.whole_word);
    fb_draw_toggle(mem, fb, FB_BTN_REGEX, L".*", fb->opts.regex);
    fb_draw_flat_button(mem, fb, FB_BTN_PREV, NULL);
    fb_draw_flat_button(mem, fb, FB_BTN_NEXT, NULL);
    if (fb->show_replace) {
        fb_draw_flat_button(mem, fb, FB_BTN_REPLACE_ONE, L"Replace");
        fb_draw_flat_button(mem, fb, FB_BTN_REPLACE_ALL, L"All");
    }
    fb_draw_flat_button(mem, fb, FB_BTN_CLOSE, NULL);

    /* Match count / regex error label */
    if (!IsRectEmpty(&fb->rc_count) && fb->count_text[0]) {
        wchar_t *wc = fb_utf8_to_wide(fb->count_text);
        if (wc) {
            HGDIOBJ old_font = SelectObject(mem, fb->fonts.ui_tiny);
            SetBkMode(mem, TRANSPARENT);
            SetTextColor(mem, fb->count_is_error ? fb->pal.danger : fb->pal.muted);
            RECT tr = fb->rc_count;
            tr.left += mp_os_scale(3, dpi);
            tr.right -= mp_os_scale(3, dpi);
            DrawTextW(mem, wc, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(mem, old_font);
            free(wc);
        }
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(fb->hwnd, &ps);
}

static void fb_activate_btn(MpFindBar *fb, int id) {
    if (!fb) return;
    switch (id) {
        case FB_BTN_CASE:
            fb->opts.case_sensitive = !fb->opts.case_sensitive;
            InvalidateRect(fb->hwnd, NULL, FALSE);
            fb_notify_query(fb);
            break;
        case FB_BTN_WORD:
            fb->opts.whole_word = !fb->opts.whole_word;
            InvalidateRect(fb->hwnd, NULL, FALSE);
            fb_notify_query(fb);
            break;
        case FB_BTN_REGEX:
            fb->opts.regex = !fb->opts.regex;
            InvalidateRect(fb->hwnd, NULL, FALSE);
            fb_notify_query(fb);
            break;
        case FB_BTN_PREV:
            if (fb->cbs.on_step) fb->cbs.on_step(fb->cbs.user_data, -1);
            break;
        case FB_BTN_NEXT:
            if (fb->cbs.on_step) fb->cbs.on_step(fb->cbs.user_data, 1);
            break;
        case FB_BTN_REPLACE_ONE:
            fb_notify_replace(fb, false);
            break;
        case FB_BTN_REPLACE_ALL:
            fb_notify_replace(fb, true);
            break;
        case FB_BTN_CLOSE:
            mp_find_bar_close(fb);
            break;
        default:
            break;
    }
}

static LRESULT CALLBACK fb_edit_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpFindBar *fb = (MpFindBar *)GetPropW(hwnd, L"MpFindBarPtr");
    bool is_find = (fb && hwnd == fb->edit_find);
    WNDPROC orig = fb ? (is_find ? fb->orig_find_proc : fb->orig_replace_proc) : DefWindowProcW;

    if (fb) {
        if (msg == WM_KEYDOWN) {
            if (wParam == VK_ESCAPE) {
                mp_find_bar_close(fb);
                return 0;
            }
            if (wParam == VK_RETURN) {
                if (is_find) {
                    int dir = (GetKeyState(VK_SHIFT) < 0) ? -1 : 1;
                    if (fb->cbs.on_step) fb->cbs.on_step(fb->cbs.user_data, dir);
                } else {
                    bool all = (GetKeyState(VK_CONTROL) < 0);
                    fb_notify_replace(fb, all);
                }
                return 0;
            }
            if (wParam == VK_TAB) {
                if (fb->show_replace) {
                    HWND target = is_find ? fb->edit_replace : fb->edit_find;
                    if (target) {
                        SetFocus(target);
                        SendMessageW(target, EM_SETSEL, 0, -1);
                    }
                }
                return 0;
            }
            if (wParam == VK_F3) {
                int dir = (GetKeyState(VK_SHIFT) < 0) ? -1 : 1;
                if (fb->cbs.on_step) fb->cbs.on_step(fb->cbs.user_data, dir);
                return 0;
            }
        } else if (msg == WM_CHAR) {
            if (wParam == L'\r' || wParam == L'\n' || wParam == 0x1B || wParam == L'\t') {
                return 0;
            }
        } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
            InvalidateRect(fb->hwnd, NULL, FALSE);
        } else if (msg == WM_NCDESTROY) {
            RemovePropW(hwnd, L"MpFindBarPtr");
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
        }
    }
    return CallWindowProcW(orig, hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK fb_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpFindBar *fb = (MpFindBar *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            fb = (MpFindBar *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)fb);
            fb->hwnd = hwnd;

            fb->edit_find = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
                0, 0, 100, 20, hwnd, (HMENU)(intptr_t)ID_FIND_EDIT, fb->hinst, NULL);
            fb->edit_replace = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
                0, 0, 100, 20, hwnd, (HMENU)(intptr_t)ID_REPLACE_EDIT, fb->hinst, NULL);

            if (fb->edit_find) {
                SendMessageW(fb->edit_find, WM_SETFONT, (WPARAM)fb->fonts.ui_bar, FALSE);
                SendMessageW(fb->edit_find, EM_SETCUEBANNER,
                             mp_os_caps()->is_vista_plus ? TRUE : FALSE, (LPARAM)L"Find in document");
                SetPropW(fb->edit_find, L"MpFindBarPtr", (HANDLE)fb);
                fb->orig_find_proc = (WNDPROC)SetWindowLongPtrW(
                    fb->edit_find, GWLP_WNDPROC, (LONG_PTR)fb_edit_subclass_proc);
            }
            if (fb->edit_replace) {
                SendMessageW(fb->edit_replace, WM_SETFONT, (WPARAM)fb->fonts.ui_bar, FALSE);
                SendMessageW(fb->edit_replace, EM_SETCUEBANNER,
                             mp_os_caps()->is_vista_plus ? TRUE : FALSE, (LPARAM)L"Replace with");
                SetPropW(fb->edit_replace, L"MpFindBarPtr", (HANDLE)fb);
                fb->orig_replace_proc = (WNDPROC)SetWindowLongPtrW(
                    fb->edit_replace, GWLP_WNDPROC, (LONG_PTR)fb_edit_subclass_proc);
            }
            fb_rebuild_brush(fb);
            fb_layout(fb);
            return 0;
        }
        case WM_SIZE:
            if (fb) {
                fb_layout(fb);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (fb) fb_paint(fb);
            return 0;
        case WM_CTLCOLOREDIT: {
            if (!fb) break;
            HDC hdc = (HDC)wParam;
            SetTextColor(hdc, fb->pal.text);
            SetBkColor(hdc, fb->pal.bg);
            return (LRESULT)fb->edit_brush;
        }
        case WM_COMMAND: {
            if (!fb) break;
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == ID_FIND_EDIT && code == EN_CHANGE && !fb->suppress_change) {
                fb_notify_query(fb);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!fb) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            if (!fb->tracking_mouse) {
                TRACKMOUSEEVENT tme;
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                tme.dwHoverTime = 0;
                TrackMouseEvent(&tme);
                fb->tracking_mouse = true;
            }
            int hit = fb_hit_test(fb, pt);
            if (hit != fb->hover_btn) {
                fb->hover_btn = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (fb) {
                fb->tracking_mouse = false;
                if (fb->hover_btn != FB_BTN_NONE) {
                    fb->hover_btn = FB_BTN_NONE;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!fb) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = fb_hit_test(fb, pt);
            if (hit != FB_BTN_NONE) {
                fb->pressed_btn = hit;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (PtInRect(&fb->rc_find_box, pt) && fb->edit_find) {
                SetFocus(fb->edit_find);
            } else if (fb->show_replace && PtInRect(&fb->rc_replace_box, pt) && fb->edit_replace) {
                SetFocus(fb->edit_replace);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!fb) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int was = fb->pressed_btn;
            fb->pressed_btn = FB_BTN_NONE;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (was != FB_BTN_NONE && fb_hit_test(fb, pt) == was) {
                fb_activate_btn(fb, was);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (fb && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (fb_hit_test(fb, pt) != FB_BTN_NONE) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
        case WM_NCDESTROY:
            if (fb) {
                if (fb->edit_brush) {
                    DeleteObject(fb->edit_brush);
                    fb->edit_brush = NULL;
                }
                fb->hwnd = NULL;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool mp_find_bar_register_class(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = fb_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_FINDBAR_CLASS;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

MpFindBar *mp_find_bar_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                              const MpFonts *fonts, const MpFindBarCallbacks *cbs) {
    MpFindBar *fb = (MpFindBar *)calloc(1, sizeof(*fb));
    if (!fb) return NULL;
    fb->parent = parent;
    fb->hinst = hinst;
    if (pal) fb->pal = *pal;
    if (fonts) fb->fonts = *fonts;
    if (cbs) fb->cbs = *cbs;
    fb->hover_btn = FB_BTN_NONE;
    fb->pressed_btn = FB_BTN_NONE;

    fb->hwnd = CreateWindowExW(
        0, MP_FINDBAR_CLASS, L"",
        WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 100, 38, parent, NULL, hinst, fb);
    if (!fb->hwnd) {
        free(fb);
        return NULL;
    }
    return fb;
}

void mp_find_bar_destroy(MpFindBar *fb) {
    if (!fb) return;
    if (fb->hwnd) DestroyWindow(fb->hwnd);
    if (fb->edit_brush) {
        DeleteObject(fb->edit_brush);
        fb->edit_brush = NULL;
    }
    free(fb);
}

HWND mp_find_bar_hwnd(const MpFindBar *fb) {
    return fb ? fb->hwnd : NULL;
}

void mp_find_bar_set_theme(MpFindBar *fb, const MpPalette *pal, const MpFonts *fonts) {
    if (!fb) return;
    if (pal) fb->pal = *pal;
    if (fonts) fb->fonts = *fonts;
    fb_rebuild_brush(fb);
    if (fb->edit_find) SendMessageW(fb->edit_find, WM_SETFONT, (WPARAM)fb->fonts.ui_bar, TRUE);
    if (fb->edit_replace) SendMessageW(fb->edit_replace, WM_SETFONT, (WPARAM)fb->fonts.ui_bar, TRUE);
    if (fb->hwnd) {
        fb_layout(fb);
        InvalidateRect(fb->hwnd, NULL, TRUE);
    }
}

void mp_find_bar_open(MpFindBar *fb, bool show_replace, const char *prefill_utf8) {
    if (!fb || !fb->hwnd) return;
    fb->open = true;
    fb->show_replace = show_replace;
    if (prefill_utf8 && prefill_utf8[0] && fb->edit_find) {
        wchar_t *wp = fb_utf8_to_wide(prefill_utf8);
        if (wp) {
            fb->suppress_change = true;
            SetWindowTextW(fb->edit_find, wp);
            fb->suppress_change = false;
            free(wp);
        }
    }
    ShowWindow(fb->hwnd, SW_SHOW);
    fb_layout(fb);
    InvalidateRect(fb->hwnd, NULL, FALSE);
    if (fb->edit_find) {
        SetFocus(fb->edit_find);
        SendMessageW(fb->edit_find, EM_SETSEL, 0, -1);
    }
    fb_notify_query(fb);
}

void mp_find_bar_close(MpFindBar *fb) {
    if (!fb || !fb->open) return;
    fb->open = false;
    if (fb->hwnd) ShowWindow(fb->hwnd, SW_HIDE);
    if (fb->cbs.on_close) fb->cbs.on_close(fb->cbs.user_data);
}

bool mp_find_bar_is_open(const MpFindBar *fb) {
    return fb ? fb->open : false;
}

int mp_find_bar_height(const MpFindBar *fb, UINT dpi) {
    if (!fb || !fb->open) return 0;
    return mp_os_scale(fb->show_replace ? 70 : 38, dpi);
}

void mp_find_bar_set_count(MpFindBar *fb, const char *text, bool is_error) {
    if (!fb) return;
    fb->count_is_error = is_error;
    if (text) {
        snprintf(fb->count_text, sizeof(fb->count_text), "%s", text);
    } else {
        fb->count_text[0] = '\0';
    }
    if (fb->hwnd && fb->open) {
        fb_layout(fb);
        InvalidateRect(fb->hwnd, NULL, FALSE);
    }
}

void mp_find_bar_get_state(const MpFindBar *fb, char **out_query, char **out_replace, MpFindOptions *out_opts) {
    if (!fb) {
        if (out_query) *out_query = mp_strdup("");
        if (out_replace) *out_replace = mp_strdup("");
        if (out_opts) memset(out_opts, 0, sizeof(*out_opts));
        return;
    }
    if (out_query) *out_query = fb_get_edit_utf8(fb->edit_find);
    if (out_replace) *out_replace = fb_get_edit_utf8(fb->edit_replace);
    if (out_opts) *out_opts = fb->opts;
}
