#include "mp_win32.h"

#include <string.h>

void mp_theme_get_palette(MpThemePref pref, MpPalette *out) {
    if (!out) return;
    bool dark = (pref == MP_THEME_DARK) ||
                (pref == MP_THEME_SYSTEM && mp_os_system_prefers_dark());
    out->is_dark = dark;
    if (dark) {
        /* Exact 1:1 match to Markpad src/styles.css Dark theme */
        out->bg                = RGB(0x18, 0x1c, 0x1f);
        out->chrome            = RGB(0x1f, 0x24, 0x28);
        out->panel             = RGB(0x1d, 0x22, 0x26);
        out->surface_subtle    = RGB(0x25, 0x2b, 0x30);
        out->text              = RGB(0xe4, 0xea, 0xe9);
        out->muted             = RGB(0x94, 0xa1, 0xa1);
        out->line              = RGB(0x31, 0x38, 0x3d);
        out->line_strong       = RGB(0x43, 0x4d, 0x54);
        out->accent            = RGB(0x68, 0xca, 0xb2);
        out->accent_soft       = RGB(0x22, 0x3b, 0x35);
        out->hover             = RGB(0x2c, 0x33, 0x38);
        out->selected          = RGB(0x2a, 0x4d, 0x42);
        out->find_match        = RGB(0x58, 0x48, 0x1d);
        out->find_current      = RGB(0x9b, 0x6c, 0x19);
        out->find_current_ring = RGB(0xe9, 0xc4, 0x6a);
        out->danger            = RGB(0xf2, 0x94, 0x94);
        out->alert_bg          = RGB(0x22, 0x3b, 0x35);
        out->syn_comment       = RGB(0x71, 0x8b, 0x83);
        out->syn_string        = RGB(0xe9, 0xc4, 0x6a);
        out->syn_keyword       = RGB(0xc7, 0x92, 0xea);
        out->syn_number        = RGB(0xf5, 0xa9, 0x7f);
        out->syn_type          = RGB(0x78, 0xdc, 0xe8);
        out->syn_func          = RGB(0x82, 0xaa, 0xff);
        out->syn_tag           = RGB(0xd0, 0x9d, 0xe5);
        out->syn_attr          = RGB(0xf5, 0xa9, 0x7f);
    } else {
        /* Exact 1:1 match to Markpad src/styles.css Light theme */
        out->bg                = RGB(0xfc, 0xfc, 0xfa);
        out->chrome            = RGB(0xf3, 0xf5, 0xf2);
        out->panel             = RGB(0xf9, 0xfa, 0xf8);
        out->surface_subtle    = RGB(0xee, 0xf2, 0xee);
        out->text              = RGB(0x1f, 0x27, 0x26);
        out->muted             = RGB(0x5d, 0x69, 0x68);
        out->line              = RGB(0xdc, 0xe2, 0xdc);
        out->line_strong       = RGB(0xc5, 0xcf, 0xc8);
        out->accent            = RGB(0x14, 0x76, 0x64);
        out->accent_soft       = RGB(0xe0, 0xf0, 0xea);
        out->hover             = RGB(0xe7, 0xec, 0xe8);
        out->selected          = RGB(0xcf, 0xe8, 0xde);
        out->find_match        = RGB(0xf7, 0xe3, 0x9c);
        out->find_current      = RGB(0xee, 0xb3, 0x4b);
        out->find_current_ring = RGB(0xb8, 0x73, 0x14);
        out->danger            = RGB(0xb8, 0x3a, 0x3a);
        out->alert_bg          = RGB(0xe0, 0xf0, 0xea);
        out->syn_comment       = RGB(0x7a, 0x8d, 0x84);
        out->syn_string        = RGB(0x99, 0x70, 0x11);
        out->syn_keyword       = RGB(0x8b, 0x4d, 0xae);
        out->syn_number        = RGB(0xa3, 0x53, 0x24);
        out->syn_type          = RGB(0x28, 0x7d, 0x83);
        out->syn_func          = RGB(0x27, 0x67, 0xa2);
        out->syn_tag           = RGB(0x8a, 0x4e, 0x9f);
        out->syn_attr          = RGB(0xa3, 0x53, 0x24);
    }
}

static bool font_face_exists(const wchar_t *face) {
    HDC hdc = GetDC(NULL);
    if (!hdc) return false;
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    HFONT hf = CreateFontIndirectW(&lf);
    bool ok = false;
    if (hf) {
        HGDIOBJ old = SelectObject(hdc, hf);
        wchar_t actual[LF_FACESIZE];
        actual[0] = L'\0';
        if (GetTextFaceW(hdc, LF_FACESIZE, actual) > 0) {
            ok = (_wcsicmp(actual, face) == 0);
        }
        SelectObject(hdc, old);
        DeleteObject(hf);
    }
    ReleaseDC(NULL, hdc);
    return ok;
}

static HFONT make_font(const wchar_t *face, int px_height, int weight,
                       bool italic, bool underline, bool strike, bool mono) {
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight         = -px_height;
    lf.lfWeight         = weight;
    lf.lfItalic         = italic ? TRUE : FALSE;
    lf.lfUnderline      = underline ? TRUE : FALSE;
    lf.lfStrikeOut      = strike ? TRUE : FALSE;
    lf.lfCharSet        = DEFAULT_CHARSET;
    lf.lfOutPrecision   = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision  = CLIP_DEFAULT_PRECIS;
    lf.lfQuality        = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = (BYTE)((mono ? FIXED_PITCH : VARIABLE_PITCH) | (mono ? FF_MODERN : FF_SWISS));
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    return CreateFontIndirectW(&lf);
}

void mp_fonts_init(MpFonts *f, UINT dpi, int zoom_pct) {
    if (!f) return;
    memset(f, 0, sizeof(*f));
    if (dpi < 48) dpi = 96;
    if (zoom_pct < 50) zoom_pct = 50;
    if (zoom_pct > 300) zoom_pct = 300;
    f->dpi = dpi;
    f->zoom_pct = zoom_pct;

    /* Segoe UI / Consolas on Vista..Win11; Tahoma / Courier New cleanly on WinXP! */
    const wchar_t *ui_face   = font_face_exists(L"Segoe UI") ? L"Segoe UI" : L"Tahoma";
    const wchar_t *mono_face = font_face_exists(L"Consolas") ? L"Consolas" : L"Courier New";

    int ui_px    = mp_os_scale(13, dpi);
    int bar_px   = (int)((115u * dpi) / 960u);          /* 11px @ 96 DPI, 17px @ 144 DPI (exact 12px DirectWrite) */
    int small_px = (int)((105u * dpi + 480u) / 960u);   /* 11px @ 96 DPI, 16px @ 144 DPI (exact 11px DirectWrite) */
    int tiny_px  = mp_os_scale(10, dpi);                /* 10px @ 96 DPI, 15px @ 144 DPI (exact 10px DirectWrite) */
    int body_px  = MulDiv(mp_os_scale(15, dpi), zoom_pct, 100);
    int code_px  = MulDiv(mp_os_scale(13, dpi), zoom_pct, 100);
    if (bar_px < 9) bar_px = 9;
    if (small_px < 9) small_px = 9;
    if (tiny_px < 8) tiny_px = 8;
    if (body_px < 9) body_px = 9;
    if (code_px < 8) code_px = 8;

    f->ui                  = make_font(ui_face,   ui_px,    FW_NORMAL,   false, false, false, false);
    f->ui_bold             = make_font(ui_face,   ui_px,    FW_BOLD,     false, false, false, false);
    f->ui_italic           = make_font(ui_face,   ui_px,    FW_NORMAL,   true,  false, false, false);
    f->ui_underline        = make_font(ui_face,   ui_px,    FW_NORMAL,   false, true,  false, false);
    f->ui_strike           = make_font(ui_face,   ui_px,    FW_NORMAL,   false, false, true,  false);
    f->ui_bar              = make_font(ui_face,   bar_px,   FW_NORMAL,   false, false, false, false);
    f->ui_bar_bold         = make_font(ui_face,   bar_px,   FW_SEMIBOLD, false, false, false, false);
    f->ui_bar_italic       = make_font(ui_face,   bar_px,   FW_NORMAL,   true,  false, false, false);
    f->ui_small            = make_font(ui_face,   small_px, FW_NORMAL,   false, false, false, false);
    f->ui_small_bold       = make_font(ui_face,   small_px, FW_SEMIBOLD, false, false, false, false);
    f->ui_tiny             = make_font(ui_face,   tiny_px,  FW_NORMAL,   false, false, false, false);
    f->ui_tiny_italic      = make_font(ui_face,   tiny_px,  FW_NORMAL,   true,  false, false, false);
    f->body                = make_font(ui_face,   body_px,  FW_NORMAL,   false, false, false, false);
    f->body_bold           = make_font(ui_face,   body_px,  FW_BOLD,     false, false, false, false);
    f->body_italic         = make_font(ui_face,   body_px,  FW_NORMAL,   true,  false, false, false);
    f->body_bold_italic    = make_font(ui_face,   body_px,  FW_BOLD,     true,  false, false, false);
    f->body_underline      = make_font(ui_face,   body_px,  FW_NORMAL,   false, true,  false, false);
    f->body_strike         = make_font(ui_face,   body_px,  FW_NORMAL,   false, false, true,  false);
    f->h1                  = make_font(ui_face,   MulDiv(body_px, 195, 100), FW_BOLD,     false, false, false, false);
    f->h2                  = make_font(ui_face,   MulDiv(body_px, 145, 100), FW_SEMIBOLD, false, false, false, false);
    f->h3                  = make_font(ui_face,   MulDiv(body_px, 116, 100), FW_SEMIBOLD, false, false, false, false);
    f->h4                  = make_font(ui_face,   body_px,                   FW_SEMIBOLD, false, false, false, false);
    f->code                = make_font(mono_face, code_px,  FW_NORMAL,   false, false, false, true);
    f->code_bold           = make_font(mono_face, code_px,  FW_BOLD,     false, false, false, true);
    f->calc_result         = make_font(ui_face,   mp_os_scale(29, dpi), FW_NORMAL,   false, false, false, false);
    f->calc_result_compact = make_font(ui_face,   mp_os_scale(20, dpi), FW_NORMAL,   false, false, false, false);
    f->sheet_cell          = make_font(ui_face,   bar_px,               FW_NORMAL,   false, false, false, false);
    f->sheet_bold          = make_font(ui_face,   bar_px,               FW_SEMIBOLD, false, false, false, false);
    f->sheet_italic        = make_font(ui_face,   bar_px,               FW_NORMAL,   true,  false, false, false);
}

void mp_fonts_free(MpFonts *f) {
    if (!f) return;
    HFONT *all[] = {
        &f->ui, &f->ui_bold, &f->ui_italic, &f->ui_underline, &f->ui_strike,
        &f->ui_bar, &f->ui_bar_bold, &f->ui_bar_italic,
        &f->ui_small, &f->ui_small_bold, &f->ui_tiny, &f->ui_tiny_italic,
        &f->body, &f->body_bold, &f->body_italic,
        &f->body_bold_italic, &f->body_underline, &f->body_strike,
        &f->h1, &f->h2, &f->h3, &f->h4, &f->code, &f->code_bold,
        &f->calc_result, &f->calc_result_compact,
        &f->sheet_cell, &f->sheet_bold, &f->sheet_italic
    };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) { DeleteObject(*all[i]); *all[i] = NULL; }
    }
}

void mp_fill_rect(HDC hdc, const RECT *rc, COLORREF color) {
    if (!hdc || !rc || rc->right <= rc->left || rc->bottom <= rc->top) return;
    COLORREF prev = SetBkColor(hdc, color);
    ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, rc, NULL, 0, NULL);
    SetBkColor(hdc, prev);
}

void mp_draw_rect_border(HDC hdc, const RECT *rc, COLORREF color) {
    if (!hdc || !rc || rc->right <= rc->left || rc->bottom <= rc->top) return;
    RECT top = { rc->left, rc->top, rc->right, rc->top + 1 };
    RECT bot = { rc->left, rc->bottom - 1, rc->right, rc->bottom };
    RECT lft = { rc->left, rc->top, rc->left + 1, rc->bottom };
    RECT rgt = { rc->right - 1, rc->top, rc->right, rc->bottom };
    mp_fill_rect(hdc, &top, color);
    mp_fill_rect(hdc, &bot, color);
    mp_fill_rect(hdc, &lft, color);
    mp_fill_rect(hdc, &rgt, color);
}

void mp_draw_round_rect(HDC hdc, const RECT *rc, int radius, COLORREF fill, COLORREF border) {
    if (!hdc || !rc || rc->right <= rc->left || rc->bottom <= rc->top) return;
    HBRUSH br = CreateSolidBrush(fill);
    HPEN   pn = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pn = SelectObject(hdc, pn);
    RoundRect(hdc, rc->left, rc->top, rc->right, rc->bottom, radius * 2, radius * 2);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pn);
    DeleteObject(br);
    DeleteObject(pn);
}
