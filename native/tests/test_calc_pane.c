#include "mp_win32.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int  insert_count;
    char last_inserted[128];
    int  toast_count;
    char last_toast[128];
    int  focus_editor_count;
} CalcTestCbState;

static void cb_on_insert(void *ud, const char *formatted) {
    CalcTestCbState *st = (CalcTestCbState *)ud;
    st->insert_count++;
    snprintf(st->last_inserted, sizeof(st->last_inserted), "%s", formatted ? formatted : "");
}

static void cb_on_toast(void *ud, const char *msg) {
    CalcTestCbState *st = (CalcTestCbState *)ud;
    st->toast_count++;
    snprintf(st->last_toast, sizeof(st->last_toast), "%s", msg ? msg : "");
}

static void cb_on_focus_editor(void *ud) {
    ((CalcTestCbState *)ud)->focus_editor_count++;
}

static HWND create_test_host(HINSTANCE hinst) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = hinst;
        wc.lpszClassName = L"MpCalcTestHost";
        RegisterClassExW(&wc);
        reg = true;
    }
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"MpCalcTestHost", L"CalcHost",
                                WS_POPUP, -3200, -3200, 600, 500,
                                NULL, NULL, hinst, NULL);
    if (host) ShowWindow(host, SW_SHOWNOACTIVATE);
    return host;
}

static void force_paint(HWND hwnd) {
    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
}

static HWND find_calc_edit(MpCalcPane *cp) {
    HWND pane = mp_calc_pane_hwnd(cp);
    assert(pane != NULL);
    HWND edit = FindWindowExW(pane, NULL, L"EDIT", NULL);
    assert(edit != NULL);
    return edit;
}

static void get_edit_utf8(HWND edit, char *out, size_t cap) {
    wchar_t wbuf[512];
    int n = GetWindowTextW(edit, wbuf, 512);
    if (n < 0) n = 0;
    wbuf[n] = L'\0';
    char *u8 = mp_utf16_to_utf8((const uint16_t *)wbuf, (size_t)n, NULL);
    snprintf(out, cap, "%s", u8 ? u8 : "");
    free(u8);
}

static void set_edit_utf8(HWND edit, const char *s) {
    wchar_t *w = (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
    assert(w != NULL);
    SetWindowTextW(edit, w);
    free(w);
}

static void send_click(HWND hwnd, int x, int y) {
    LPARAM lp = MAKELPARAM(x, y);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, lp);
}

static void test_receive_and_eval_inline(MpCalcPane *cp, CalcTestCbState *st) {
    memset(st, 0, sizeof(*st));
    mp_calc_pane_receive(cp, "2 + 3 * 4");
    assert(mp_calc_pane_insert_result(cp));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "14") == 0);

    /* Inline evaluation must NOT mutate ans or history */
    char out[128];
    assert(mp_calc_pane_eval_inline(cp, "10 + 5", out, sizeof(out)));
    assert(strcmp(out, " = 15") == 0);

    /* Verify ans is still 14 via inline eval referencing ans */
    assert(mp_calc_pane_eval_inline(cp, "ans * 2", out, sizeof(out)));
    assert(strcmp(out, " = 28") == 0);

    /* Null pane inline eval still works */
    assert(mp_calc_pane_eval_inline(NULL, "6 * 7", out, sizeof(out)));
    assert(strcmp(out, " = 42") == 0);

    /* Percent expressions */
    assert(mp_calc_pane_eval_inline(cp, "25% * 80", out, sizeof(out)));
    assert(strcmp(out, " = 20") == 0);
    assert(mp_calc_pane_eval_inline(cp, "200 * (1 + 15%)", out, sizeof(out)));
    assert(strcmp(out, " = 230") == 0);
}

static void test_variables_chips_and_units(MpCalcPane *cp, CalcTestCbState *st) {
    HWND pane = mp_calc_pane_hwnd(cp);
    HWND edit = find_calc_edit(cp);
    MoveWindow(pane, 0, 0, 300, 340, TRUE);
    ShowWindow(pane, SW_SHOWNOACTIVATE);

    memset(st, 0, sizeof(*st));
    mp_calc_pane_receive(cp, "tax = 0.08");
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "0.08") == 0);

    mp_calc_pane_receive(cp, "price = 49.95");
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "49.95") == 0);

    mp_calc_pane_receive(cp, "price * (1 + tax)");
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "53.946") == 0);

    /* Inline eval can also read calculator variables */
    char out[128];
    assert(mp_calc_pane_eval_inline(cp, "price * tax", out, sizeof(out)));
    assert(strcmp(out, " = 3.996") == 0);

    /* Paint chips and verify clicking chip strip inserts a variable name */
    force_paint(pane);
    set_edit_utf8(edit, "");
    UINT dpi = mp_os_get_dpi(pane);
    /* Chips strip sits below header + expr + result: click near left of chip strip */
    int chip_y = mp_os_scale(7 + 22 + 6 + 28 + 6 + 36 + 6 + 11, dpi);
    int chip_x = mp_os_scale(10 + 18, dpi);
    send_click(pane, chip_x, chip_y);
    char buf[128];
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "ans") == 0);

    /* Unit conversions */
    memset(st, 0, sizeof(*st));
    mp_calc_pane_receive(cp, "100 km to mi");
    assert(mp_calc_pane_insert_result(cp));
    assert(strncmp(st->last_inserted, "62.137", 6) == 0);
    assert(strstr(st->last_inserted, "mi") != NULL);

    mp_calc_pane_receive(cp, "72 F to C");
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "22.2222222222222 c") == 0);
}

static void test_history_and_enter_vs_numpad_enter(MpCalcPane *cp, CalcTestCbState *st) {
    HWND edit = find_calc_edit(cp);

    /* Commit two distinct expressions using main Enter (lParam == 0) */
    memset(st, 0, sizeof(*st));
    set_edit_utf8(edit, "11 + 1");
    /* Live preview should NOT have polluted ans or fired insert */
    assert(st->insert_count == 0);
    SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
    assert(st->insert_count == 0); /* Main Enter commits only, does NOT insert! */

    set_edit_utf8(edit, "22 + 2");
    SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
    assert(st->insert_count == 0);

    /* Type a draft, press Up twice -> recalls "22 + 2", then "11 + 1" */
    set_edit_utf8(edit, "draft_expr");
    SendMessageW(edit, WM_KEYDOWN, VK_UP, 0);
    char buf[128];
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "22 + 2") == 0);

    SendMessageW(edit, WM_KEYDOWN, VK_UP, 0);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "11 + 1") == 0);

    /* Down twice -> "22 + 2", then restores "draft_expr" */
    SendMessageW(edit, WM_KEYDOWN, VK_DOWN, 0);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "22 + 2") == 0);

    SendMessageW(edit, WM_KEYDOWN, VK_DOWN, 0);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "draft_expr") == 0);

    /* NumpadEnter (bit 24 set in lParam) commits uncommitted expr AND calls on_insert_result! */
    memset(st, 0, sizeof(*st));
    set_edit_utf8(edit, "9 * 9");
    SendMessageW(edit, WM_KEYDOWN, VK_RETURN, (LPARAM)(1L << 24));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "81") == 0);

    /* Pressing NumpadEnter again without edits inserts 81 again cleanly */
    SendMessageW(edit, WM_KEYDOWN, VK_RETURN, (LPARAM)(1L << 24));
    assert(st->insert_count == 2);
    assert(strcmp(st->last_inserted, "81") == 0);

    /* Esc returns focus to editor */
    int prev_focus = st->focus_editor_count;
    SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
    assert(st->focus_editor_count == prev_focus + 1);

    /* Clicking result readout bar copies result and fires "Copied result" toast */
    HWND pane = mp_calc_pane_hwnd(cp);
    MoveWindow(pane, 0, 0, 300, 340, TRUE);
    force_paint(pane);
    UINT dpi = mp_os_get_dpi(pane);
    int res_x = mp_os_scale(10 + 40, dpi);
    int res_y = mp_os_scale(7 + 22 + 6 + 28 + 6 + 18, dpi);
    st->toast_count = 0;
    st->last_toast[0] = '\0';
    send_click(pane, res_x, res_y);
    assert(st->toast_count == 1);
    assert(strcmp(st->last_toast, "Copied result") == 0);

    /* Clicking header Clear resets committed state and clears variables */
    int clr_x = 300 - mp_os_scale(10 + 18, dpi);
    int clr_y = mp_os_scale(7 + 11, dpi);
    send_click(pane, clr_x, clr_y);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(buf[0] == '\0');
    assert(!mp_calc_pane_insert_result(cp));
}

static void test_theme_and_compact_layout(MpCalcPane *cp) {
    HWND pane = mp_calc_pane_hwnd(cp);
    HWND edit = find_calc_edit(cp);

    MpPalette light, dark;
    mp_theme_get_palette(MP_THEME_LIGHT, &light);
    mp_theme_get_palette(MP_THEME_DARK, &dark);

    MpFonts fonts;
    mp_fonts_init(&fonts, mp_os_get_dpi(pane), 100);

    /* Switch themes and paint */
    mp_calc_pane_set_theme(cp, &light, &fonts);
    force_paint(pane);
    mp_calc_pane_set_theme(cp, &dark, &fonts);
    force_paint(pane);

    /* Compact 240x140 layout: zero crash, EDIT strictly inside client rect (zero clipping) */
    mp_calc_pane_receive(cp, "tax = 0.08");
    MoveWindow(pane, 0, 0, 240, 140, TRUE);
    force_paint(pane);

    RECT prc, erc;
    GetClientRect(pane, &prc);
    GetWindowRect(edit, &erc);
    MapWindowPoints(HWND_DESKTOP, pane, (LPPOINT)&erc, 2);
    assert(erc.left >= prc.left);
    assert(erc.top >= prc.top);
    assert(erc.right <= prc.right);
    assert(erc.bottom <= prc.bottom);
    assert((erc.right - erc.left) >= 40);
    assert((erc.bottom - erc.top) >= 10);

    /* Also verify very narrow/short resize doesn't crash */
    MoveWindow(pane, 0, 0, 120, 80, TRUE);
    force_paint(pane);
    MoveWindow(pane, 0, 0, 0, 0, TRUE);
    force_paint(pane);
    MoveWindow(pane, 0, 0, 280, 320, TRUE);
    force_paint(pane);

    mp_fonts_free(&fonts);
}

static void test_200_iter_gdi_leak_gate(HWND host, HINSTANCE hinst,
                                        const MpPalette *pal_dark, const MpPalette *pal_light,
                                        const MpFonts *fonts) {
    MpCalcPane *cp = mp_calc_pane_create(host, hinst, pal_dark, fonts, NULL);
    assert(cp != NULL);
    HWND pane = mp_calc_pane_hwnd(cp);
    ShowWindow(pane, SW_SHOWNOACTIVATE);
    mp_calc_pane_receive(cp, "tax = 0.08");
    mp_calc_pane_receive(cp, "price = 49.95");
    mp_calc_pane_receive(cp, "price * (1 + tax)");

    /* Warm up OS caches & backbuffer */
    for (int w = 0; w < 6; w++) {
        MoveWindow(pane, 0, 0, 240 + w * 20, 140 + w * 30, TRUE);
        mp_calc_pane_set_theme(cp, (w % 2 == 0) ? pal_light : pal_dark, fonts);
        force_paint(pane);
    }
    MoveWindow(pane, 0, 0, 280, 320, TRUE);
    mp_calc_pane_set_theme(cp, pal_dark, fonts);
    force_paint(pane);
    DWORD gdi_before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);

    for (int i = 0; i < 200; i++) {
        int w = (i % 4 == 0) ? 240 : (240 + (i % 5) * 35);
        int h = (i % 4 == 0) ? 140 : (160 + (i % 6) * 38);
        MoveWindow(pane, 0, 0, w, h, TRUE);
        if (i % 5 == 0) {
            mp_calc_pane_set_theme(cp, (i % 10 == 0) ? pal_light : pal_dark, fonts);
        }
        force_paint(pane);
    }

    /* Return to identical baseline size/theme */
    MoveWindow(pane, 0, 0, 280, 320, TRUE);
    mp_calc_pane_set_theme(cp, pal_dark, fonts);
    force_paint(pane);
    DWORD gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    printf("  [GDI] 200-iter paint/resize/theme: before=%lu after=%lu delta=%ld\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after,
           (long)((int)gdi_after - (int)gdi_before));
    assert(gdi_after == gdi_before);

    mp_calc_pane_destroy(cp);
    DWORD gdi_post_destroy = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    printf("  [GDI] after mp_calc_pane_destroy: %lu\n", (unsigned long)gdi_post_destroy);
    assert(gdi_post_destroy <= gdi_after);
}

int main(void) {
    mp_os_init();
    HINSTANCE hinst = GetModuleHandleW(NULL);
    HWND host = create_test_host(hinst);
    assert(host != NULL);

    MpPalette pal_dark, pal_light;
    mp_theme_get_palette(MP_THEME_DARK, &pal_dark);
    mp_theme_get_palette(MP_THEME_LIGHT, &pal_light);
    MpFonts fonts;
    mp_fonts_init(&fonts, mp_os_get_dpi(host), 100);

    CalcTestCbState cbs_state;
    memset(&cbs_state, 0, sizeof(cbs_state));
    MpCalcPaneCallbacks cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.user_data        = &cbs_state;
    cbs.on_insert_result = cb_on_insert;
    cbs.on_toast         = cb_on_toast;
    cbs.on_focus_editor  = cb_on_focus_editor;

    assert(mp_calc_pane_register_class(hinst));
    MpCalcPane *cp = mp_calc_pane_create(host, hinst, &pal_dark, &fonts, &cbs);
    assert(cp != NULL);
    MoveWindow(mp_calc_pane_hwnd(cp), 0, 0, 280, 320, TRUE);
    ShowWindow(mp_calc_pane_hwnd(cp), SW_SHOWNOACTIVATE);

    test_receive_and_eval_inline(cp, &cbs_state);
    test_variables_chips_and_units(cp, &cbs_state);
    test_history_and_enter_vs_numpad_enter(cp, &cbs_state);
    test_theme_and_compact_layout(cp);

    mp_calc_pane_destroy(cp);

    test_200_iter_gdi_leak_gate(host, hinst, &pal_dark, &pal_light, &fonts);

    mp_fonts_free(&fonts);
    DestroyWindow(host);

    printf("test_calc_pane: ALL PASSED\n");
    return 0;
}
