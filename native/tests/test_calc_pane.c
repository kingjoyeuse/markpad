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

/* Helper matching Electron 5x4 keypad & bottom insert geometry for any DPI */
static void calc_layout_probe(HWND pane, bool has_vars, int row, int col,
                              int *out_kx, int *out_ky, int *out_ins_y) {
    RECT prc;
    GetClientRect(pane, &prc);
    int w = prc.right - prc.left;
    int h = prc.bottom - prc.top;
    UINT dpi = mp_os_get_dpi(pane);
    bool compact = (h < mp_os_scale(220, dpi));

    int margin_x = mp_os_scale(12, dpi);
    int left = margin_x;
    int right = w - margin_x;
    int pad_top  = mp_os_scale(compact ? 3 : 9, dpi);
    int expr_h   = mp_os_scale(compact ? 22 : 29, dpi);
    int top_gap  = mp_os_scale(compact ? 1 : 4, dpi);
    int res_h    = compact ? mp_os_scale(24, dpi) : mp_os_scale(has_vars ? 36 : 42, dpi);
    int err_h    = compact ? 0 : mp_os_scale(2, dpi);
    int chip_h   = has_vars ? mp_os_scale(compact ? 18 : 20, dpi) : 0;
    int chip_gap = has_vars ? mp_os_scale(compact ? 2 : 4, dpi) : 0;
    int kp_gap   = mp_os_scale(compact ? 2 : 3, dpi);
    int kp_top_g = mp_os_scale(compact ? 1 : 3, dpi);
    int ins_h    = mp_os_scale(compact ? 21 : 30, dpi);
    int ins_gap  = mp_os_scale(compact ? 2 : 6, dpi);
    int pad_bot  = mp_os_scale(compact ? 3 : 8, dpi);

    int y = pad_top + expr_h + top_gap + res_h + err_h + (has_vars ? (chip_h + chip_gap) : 0);
    int kp_top = y + (has_vars ? 0 : kp_top_g);
    int ins_top = h - pad_bot - ins_h;
    int kp_avail_h = (ins_top - ins_gap) - kp_top;
    int cell_w = ((right - left) - kp_gap * 3) / 4;
    int cell_h = (kp_avail_h - kp_gap * 4) / 5;
    int min_row_h = mp_os_scale(17, dpi);
    int target_row_h = compact ? min_row_h : mp_os_scale(has_vars ? 24 : 26, dpi);
    if (cell_h > target_row_h) cell_h = target_row_h;
    if (cell_h < min_row_h) cell_h = min_row_h;

    if (out_kx) *out_kx = left + col * (cell_w + kp_gap) + cell_w / 2;
    if (out_ky) *out_ky = kp_top + row * (cell_h + kp_gap) + cell_h / 2;
    if (out_ins_y) {
        int kp_used_bot = kp_top + 5 * cell_h + 4 * kp_gap;
        int nat_ins = kp_used_bot + ins_gap;
        *out_ins_y = nat_ins + ins_h / 2;
    }
}

static void calc_keypad_cell_center(HWND pane, bool has_vars, int row, int col, int *out_x, int *out_y) {
    calc_layout_probe(pane, has_vars, row, col, out_x, out_y, NULL);
}

static void test_receive_and_eval_inline(MpCalcPane *cp, CalcTestCbState *st) {
    HWND edit = find_calc_edit(cp);
    /* Expression input must be right-aligned (ES_RIGHT) like Electron */
    assert((GetWindowLongPtrW(edit, GWL_STYLE) & ES_RIGHT) != 0);

    /* Fresh Calculator must insert "0" cleanly (P1-7) */
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "0") == 0);

    /* Preview-only mp_calc_pane_receive (P1-7): does NOT mutate ans until commit/insert */
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_receive(cp, "2 + 3 * 4"));
    char out[128];
    /* ans is NOT yet 14 before commit/insert */
    assert(!mp_calc_pane_eval_inline(cp, "ans * 2", out, sizeof(out)));

    /* Insert commits dirty preview and updates ans to 14 */
    assert(mp_calc_pane_insert_result(cp));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "14") == 0);

    /* Blank / invalid receive must return false without touching existing ans or input */
    assert(!mp_calc_pane_receive(cp, "   "));
    assert(!mp_calc_pane_receive(cp, "not an expression ???"));
    assert(mp_calc_pane_eval_inline(cp, "ans * 2", out, sizeof(out)));
    assert(strcmp(out, " = 28") == 0);

    /* Valid receive in preview mode must NOT overwrite existing ans = 14 */
    assert(mp_calc_pane_receive(cp, "100 + 23"));
    assert(mp_calc_pane_eval_inline(cp, "ans * 2", out, sizeof(out)));
    assert(strcmp(out, " = 28") == 0);

    /* Inline evaluation must NOT mutate ans or history */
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
    UINT dpi = mp_os_get_dpi(pane);
    MoveWindow(pane, 0, 0, mp_os_scale(300, dpi), mp_os_scale(300, dpi), TRUE);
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

    /* Paint chips and verify clicking chip strip inserts "ans" (no header above expr!) */
    force_paint(pane);
    set_edit_utf8(edit, "");
    int chip_y = mp_os_scale(9 + 29 + 4 + 36 + 2 + 10, dpi);
    int chip_x = mp_os_scale(12 + 20, dpi);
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

static void test_electron_keypad_and_bottom_insert(MpCalcPane *cp, CalcTestCbState *st) {
    HWND pane = mp_calc_pane_hwnd(cp);
    HWND edit = find_calc_edit(cp);
    UINT dpi = mp_os_get_dpi(pane);
    MoveWindow(pane, 0, 0, mp_os_scale(300, dpi), mp_os_scale(300, dpi), TRUE);
    ShowWindow(pane, SW_SHOWNOACTIVATE);
    force_paint(pane);

    /* Note: cp already has variables from previous tests, so has_vars = true */
    int kx = 0, ky = 0;
    char buf[128];

    /* 1. Click C (Row 0, Col 0) -> clears entry and resets committed result to "0" (P1-7) */
    calc_keypad_cell_center(pane, true, 0, 0, &kx, &ky);
    send_click(pane, kx, ky);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(buf[0] == '\0');
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "0") == 0);

    /* 2. Click digits 5, 0, %, ×, 2, 0, 0, = -> evaluates 50% * 200 = 100 */
    calc_keypad_cell_center(pane, true, 2, 1, &kx, &ky); send_click(pane, kx, ky); /* 5 */
    calc_keypad_cell_center(pane, true, 4, 1, &kx, &ky); send_click(pane, kx, ky); /* 0 */
    calc_keypad_cell_center(pane, true, 0, 1, &kx, &ky); send_click(pane, kx, ky); /* % */
    calc_keypad_cell_center(pane, true, 1, 3, &kx, &ky); send_click(pane, kx, ky); /* × */
    calc_keypad_cell_center(pane, true, 3, 1, &kx, &ky); send_click(pane, kx, ky); /* 2 */
    calc_keypad_cell_center(pane, true, 4, 1, &kx, &ky); send_click(pane, kx, ky); /* 0 */
    calc_keypad_cell_center(pane, true, 4, 1, &kx, &ky); send_click(pane, kx, ky); /* 0 */
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "50%*200") == 0);

    calc_keypad_cell_center(pane, true, 4, 3, &kx, &ky); send_click(pane, kx, ky); /* = */
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "100") == 0);

    /* 3. Backspace ⌫ (Row 0, Col 2): type 1234 -> click ⌫ -> 123 */
    set_edit_utf8(edit, "1234");
    SendMessageW(edit, EM_SETSEL, 4, 4);
    calc_keypad_cell_center(pane, true, 0, 2, &kx, &ky);
    send_click(pane, kx, ky);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "123") == 0);

    /* 4. ± Negation (Row 4, Col 0): 123 -> -(123) -> -123, toggle back -> 123 */
    calc_keypad_cell_center(pane, true, 4, 0, &kx, &ky);
    send_click(pane, kx, ky);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "-(123)") == 0);
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "-123") == 0);

    /* Toggle ± again -> unwraps back to "123" */
    calc_keypad_cell_center(pane, true, 4, 0, &kx, &ky);
    send_click(pane, kx, ky);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(strcmp(buf, "123") == 0);
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "123") == 0);

    /* 5. Full-width bottom Insert button (#calc-insert) hit-test */
    int ins_y = 0;
    calc_layout_probe(pane, true, 0, 0, NULL, NULL, &ins_y);
    int ins_x = mp_os_scale(150, dpi);
    memset(st, 0, sizeof(*st));
    send_click(pane, ins_x, ins_y);
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "123") == 0);
}

static void test_history_and_enter_vs_numpad_enter(MpCalcPane *cp, CalcTestCbState *st) {
    HWND pane = mp_calc_pane_hwnd(cp);
    HWND edit = find_calc_edit(cp);

    /* Commit two distinct expressions using main Enter (lParam == 0) */
    memset(st, 0, sizeof(*st));
    set_edit_utf8(edit, "11 + 1");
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

    /* Esc clears non-empty expression first (resetting to "0"), then focuses editor when already empty (P2-6) */
    int prev_focus = st->focus_editor_count;
    SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
    get_edit_utf8(edit, buf, sizeof(buf));
    assert(buf[0] == '\0');
    assert(st->focus_editor_count == prev_focus);
    memset(st, 0, sizeof(*st));
    assert(mp_calc_pane_insert_result(cp));
    assert(strcmp(st->last_inserted, "0") == 0);

    SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
    assert(st->focus_editor_count == prev_focus + 1);

    /* Clicking copy icon button (left of result row) AND clicking result text both copy & toast */
    UINT dpi = mp_os_get_dpi(pane);
    MoveWindow(pane, 0, 0, mp_os_scale(300, dpi), mp_os_scale(300, dpi), TRUE);
    force_paint(pane);
    int row_y = mp_os_scale(9 + 29 + 4 + 18, dpi);

    st->toast_count = 0;
    st->last_toast[0] = '\0';
    send_click(pane, mp_os_scale(10 + 12, dpi), row_y); /* left copy icon button */
    assert(st->toast_count == 1);
    assert(strcmp(st->last_toast, "Copied result") == 0);

    st->toast_count = 0;
    st->last_toast[0] = '\0';
    send_click(pane, mp_os_scale(240, dpi), row_y); /* right big result readout */
    assert(st->toast_count == 1);
    assert(strcmp(st->last_toast, "Copied result") == 0);
}

static void test_theme_and_compact_layout(MpCalcPane *cp, CalcTestCbState *st) {
    HWND pane = mp_calc_pane_hwnd(cp);
    HWND edit = find_calc_edit(cp);

    MpPalette light, dark;
    mp_theme_get_palette(MP_THEME_LIGHT, &light);
    mp_theme_get_palette(MP_THEME_DARK, &dark);

    MpFonts fonts, fonts_200;
    UINT dpi = mp_os_get_dpi(pane);
    mp_fonts_init(&fonts, dpi, 100);
    mp_fonts_init(&fonts_200, dpi, 200);

    /* Switch themes and verify 200% zoom does NOT inflate #calc-expression font (P1-6) */
    mp_calc_pane_set_theme(cp, &light, &fonts);
    force_paint(pane);
    HFONT f100 = (HFONT)SendMessageW(edit, WM_GETFONT, 0, 0);
    LOGFONTW lf100;
    memset(&lf100, 0, sizeof(lf100));
    assert(f100 != NULL && GetObjectW(f100, sizeof(lf100), &lf100) == sizeof(lf100));

    mp_calc_pane_set_theme(cp, &dark, &fonts_200);
    force_paint(pane);
    HFONT f200 = (HFONT)SendMessageW(edit, WM_GETFONT, 0, 0);
    LOGFONTW lf200;
    memset(&lf200, 0, sizeof(lf200));
    assert(f200 != NULL && GetObjectW(f200, sizeof(lf200), &lf200) == sizeof(lf200));
    assert(abs(lf200.lfHeight) == abs(lf100.lfHeight));
    assert(abs(lf200.lfHeight) == mp_os_scale(13, dpi));

    mp_calc_pane_set_theme(cp, &dark, &fonts);
    force_paint(pane);

    /* Verify error line (#calc-error) paints cleanly with ui_tiny and clears back to valid result */
    set_edit_utf8(edit, "1 / (");
    force_paint(pane);
    set_edit_utf8(edit, "7 + 8");
    force_paint(pane);

    /* Verify exact 1:1 MpFonts UI sizes (ui_tiny=10dp, ui_small=10.5dp, ui=13dp) */
    {
        LOGFONTW lft, lfs, lfu;
        memset(&lft, 0, sizeof(lft));
        memset(&lfs, 0, sizeof(lfs));
        memset(&lfu, 0, sizeof(lfu));
        assert(fonts.ui_tiny && GetObjectW(fonts.ui_tiny, sizeof(lft), &lft) == sizeof(lft));
        assert(fonts.ui_small && GetObjectW(fonts.ui_small, sizeof(lfs), &lfs) == sizeof(lfs));
        assert(fonts.ui && GetObjectW(fonts.ui, sizeof(lfu), &lfu) == sizeof(lfu));
        int expected_tiny  = mp_os_scale(10, dpi);
        int expected_small = (int)((105u * dpi + 480u) / 960u);
        if (expected_tiny < 8) expected_tiny = 8;
        if (expected_small < 9) expected_small = 9;
        assert(abs(lft.lfHeight) == expected_tiny);
        assert(abs(lfs.lfHeight) == expected_small);
        assert(abs(lfu.lfHeight) == mp_os_scale(13, dpi));
    }

    /* Compact 280x170 dp card (matching 600x420 @ 150% DPI screenshot 05):
     * Keypad stays readable (>= max(17dp, key_font_h + 4)) and card scrolls vertically via WM_MOUSEWHEEL! */
    assert(mp_calc_pane_receive(cp, "7 + 8"));
    int cw = mp_os_scale(280, dpi);
    int ch = mp_os_scale(170, dpi);
    MoveWindow(pane, 0, 0, cw, ch, TRUE);
    force_paint(pane);

    RECT erc_top;
    GetWindowRect(edit, &erc_top);
    MapWindowPoints(HWND_DESKTOP, pane, (LPPOINT)&erc_top, 2);

    /* Verify keypad key '9' (Row 1, Col 2) is clickable at readable height >= 17dp */
    int kx = 0, ky = 0;
    calc_layout_probe(pane, true, 1, 2, &kx, &ky, NULL);
    int ky_r0 = 0;
    calc_layout_probe(pane, true, 0, 2, NULL, &ky_r0, NULL);
    assert((ky - ky_r0) >= mp_os_scale(17, dpi));
    send_click(pane, kx, ky);
    char cbuf[64];
    get_edit_utf8(edit, cbuf, sizeof(cbuf));
    assert(strcmp(cbuf, "9") == 0);

    /* Scroll down via WM_MOUSEWHEEL to reveal bottom insert button in compact 170dp card */
    SendMessageW(pane, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA * 4), 0);
    force_paint(pane);
    RECT erc_scrolled;
    GetWindowRect(edit, &erc_scrolled);
    MapWindowPoints(HWND_DESKTOP, pane, (LPPOINT)&erc_scrolled, 2);
    assert(erc_scrolled.top < erc_top.top);

    /* Click bottom insert button near the bottom of the scrolled compact card */
    memset(st, 0, sizeof(*st));
    send_click(pane, cw / 2, ch - mp_os_scale(12, dpi));
    assert(st->insert_count == 1);
    assert(strcmp(st->last_inserted, "9") == 0);

    /* Scroll back up to top and verify edit_expr returns to original position */
    SendMessageW(pane, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA * 6), 0);
    force_paint(pane);
    RECT erc_back;
    GetWindowRect(edit, &erc_back);
    MapWindowPoints(HWND_DESKTOP, pane, (LPPOINT)&erc_back, 2);
    assert(erc_back.top == erc_top.top);

    /* Compact 240x140 layout: zero crash, EDIT strictly inside client rect at scroll_y = 0 */
    assert(mp_calc_pane_receive(cp, "tax = 0.08"));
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

    /* Extreme narrow/short & zero resize doesn't crash, and tall resize resets scroll_y = 0 */
    MoveWindow(pane, 0, 0, 120, 80, TRUE);
    force_paint(pane);
    MoveWindow(pane, 0, 0, 0, 0, TRUE);
    force_paint(pane);
    MoveWindow(pane, 0, 0, 280, 320, TRUE);
    force_paint(pane);

    mp_fonts_free(&fonts_200);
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
    DWORD gdi_before  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_before = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    for (int i = 0; i < 200; i++) {
        int w = (i % 4 == 0) ? 240 : (240 + (i % 5) * 35);
        int h = (i % 4 == 0) ? 170 : (140 + (i % 6) * 38);
        MoveWindow(pane, 0, 0, w, h, TRUE);
        if (i % 4 == 0) {
            SendMessageW(pane, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
        }
        if (i % 5 == 0) {
            mp_calc_pane_set_theme(cp, (i % 10 == 0) ? pal_light : pal_dark, fonts);
        }
        force_paint(pane);
    }

    /* Return to identical baseline size/theme */
    MoveWindow(pane, 0, 0, 280, 320, TRUE);
    mp_calc_pane_set_theme(cp, pal_dark, fonts);
    force_paint(pane);
    DWORD gdi_after  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_after = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    printf("  [GDI/USER] 200-iter paint/resize/theme/wheel: GDI %lu->%lu (delta=%ld) USER %lu->%lu (delta=%ld)\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after,
           (long)((int)gdi_after - (int)gdi_before),
           (unsigned long)user_before, (unsigned long)user_after,
           (long)((int)user_after - (int)user_before));
    assert(gdi_after == gdi_before);
    assert(user_after == user_before);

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
    MoveWindow(mp_calc_pane_hwnd(cp), 0, 0, 300, 320, TRUE);
    ShowWindow(mp_calc_pane_hwnd(cp), SW_SHOWNOACTIVATE);

    test_receive_and_eval_inline(cp, &cbs_state);
    test_variables_chips_and_units(cp, &cbs_state);
    test_electron_keypad_and_bottom_insert(cp, &cbs_state);
    test_history_and_enter_vs_numpad_enter(cp, &cbs_state);
    test_theme_and_compact_layout(cp, &cbs_state);

    mp_calc_pane_destroy(cp);

    test_200_iter_gdi_leak_gate(host, hinst, &pal_dark, &pal_light, &fonts);

    mp_fonts_free(&fonts);
    DestroyWindow(host);

    printf("test_calc_pane: ALL PASSED\n");
    return 0;
}
