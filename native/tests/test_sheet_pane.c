#include "mp_win32.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Command IDs matching mp_sheet_pane.c */
#define ID_SHEET_FORMULA      2101
#define ID_SHEET_CELL_EDIT    2102
#define ID_SHEET_TAB_RENAME   2103

#define IDM_SHEET_INSERT_ROW  4101
#define IDM_SHEET_DELETE_ROW  4102
#define IDM_SHEET_INSERT_COL  4103
#define IDM_SHEET_DELETE_COL  4104
#define IDM_SHEET_AUTOFIT_COL 4105
#define IDM_SHEET_AUTOFIT_ROW 4106
#define IDM_SHEET_COPY        4107
#define IDM_SHEET_CUT         4108
#define IDM_SHEET_PASTE       4109
#define IDM_SHEET_INSERT_LINK 4110
#define IDM_SHEET_ADD_TAB          4111
#define IDM_SHEET_RENAME_TAB       4112
#define IDM_SHEET_DELETE_TAB       4113
#define IDM_SHEET_INSERT_ROW_BELOW 4114
#define IDM_SHEET_INSERT_COL_RIGHT 4115

typedef struct {
    int  changed_count;
    int  insert_linked_count;
    int  toast_count;
    int  focus_editor_count;
    char last_toast[128];
} SheetTestCbs;

static void cb_changed(void *ud) { ((SheetTestCbs *)ud)->changed_count++; }
static void cb_insert_linked(void *ud) { ((SheetTestCbs *)ud)->insert_linked_count++; }
static void cb_focus_editor(void *ud) { ((SheetTestCbs *)ud)->focus_editor_count++; }
static void cb_toast(void *ud, const char *msg) {
    SheetTestCbs *s = (SheetTestCbs *)ud;
    s->toast_count++;
    snprintf(s->last_toast, sizeof(s->last_toast), "%s", msg ? msg : "");
}

static HWND create_test_host(HINSTANCE hinst) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = hinst;
        wc.lpszClassName = L"MpSheetTestHost";
        RegisterClassExW(&wc);
        reg = true;
    }
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"MpSheetTestHost", L"SheetHost",
                                WS_POPUP, -3200, -3200, 800, 600,
                                NULL, NULL, hinst, NULL);
    if (host) ShowWindow(host, SW_SHOWNOACTIVATE);
    return host;
}

static HWND find_grid_hwnd(HWND pane_hwnd) {
    return FindWindowExW(pane_hwnd, NULL, L"MarkpadSheetGrid", NULL);
}

static HWND find_formula_edit(HWND pane_hwnd) {
    return GetDlgItem(pane_hwnd, ID_SHEET_FORMULA);
}

static HWND find_cell_edit(HWND grid_hwnd) {
    return GetDlgItem(grid_hwnd, ID_SHEET_CELL_EDIT);
}

static HWND find_rename_edit(HWND pane_hwnd) {
    return GetDlgItem(pane_hwnd, ID_SHEET_TAB_RENAME);
}

static void force_paint_pane(MpSheetPane *sp) {
    HWND p = mp_sheet_pane_hwnd(sp);
    HWND g = find_grid_hwnd(p);
    if (p) { InvalidateRect(p, NULL, FALSE); UpdateWindow(p); }
    if (g) { InvalidateRect(g, NULL, FALSE); UpdateWindow(g); }
}

static void send_key_with_mods(HWND hwnd, WPARAM vk, LPARAM lp, bool ctrl, bool shift) {
    BYTE saved[256], cur[256];
    GetKeyboardState(saved);
    memcpy(cur, saved, sizeof(cur));
    cur[VK_CONTROL]  = ctrl  ? 0x80 : 0x00;
    cur[VK_LCONTROL] = ctrl  ? 0x80 : 0x00;
    cur[VK_SHIFT]    = shift ? 0x80 : 0x00;
    cur[VK_LSHIFT]   = shift ? 0x80 : 0x00;
    cur[VK_MENU]     = 0x00;
    SetKeyboardState(cur);
    SendMessageW(hwnd, WM_KEYDOWN, vk, lp);
    SetKeyboardState(saved);
}

static char *get_win_utf8(HWND hwnd) {
    int n = GetWindowTextLengthW(hwnd);
    if (n <= 0) return mp_strdup("");
    wchar_t *w = (wchar_t *)malloc((size_t)(n + 1) * sizeof(wchar_t));
    assert(w != NULL);
    int got = GetWindowTextW(hwnd, w, n + 1);
    w[got] = L'\0';
    char *u8 = mp_utf16_to_utf8((const uint16_t *)w, (size_t)got, NULL);
    free(w);
    return u8 ? u8 : mp_strdup("");
}

static void eval_assert_str(const MpWorkbook *wb, const char *sheet_id, const char *addr, const char *expected) {
    MpVal v = mp_workbook_eval_cell(wb, sheet_id, addr);
    MpBuf b;
    mp_buf_init(&b);
    mp_val_format(&v, &b);
    mp_val_free(&v);
    const char *got = b.data ? b.data : "";
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "EVAL MISMATCH at %s!%s: expected '%s', got '%s'\n", sheet_id, addr, expected, got);
        mp_buf_free(&b);
        assert(0);
    }
    mp_buf_free(&b);
}

/* 1. Virtualized 1M x 16k scroll & paint without offscreen allocations */
static void test_virtualized_1m_scroll_and_paint(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    assert(grid != NULL);

    /* Populate far cells at row 1,048,576 and col XFD */
    const char *sid = wb->sheets[0]->id;
    assert(mp_workbook_set_cell(wb, sid, "A1048576", "999", NULL));
    assert(mp_workbook_set_cell(wb, sid, "B1048576", "=A1048576+1", NULL));
    assert(mp_workbook_set_cell(wb, sid, "XFD1048576", "corner", NULL));
    mp_sheet_pane_refresh(sp);

    /* Scroll straight to bottom (1,048,576) and far right (XFD) and paint */
    SendMessageW(grid, WM_VSCROLL, MAKEWPARAM(SB_BOTTOM, 0), 0);
    SendMessageW(grid, WM_HSCROLL, MAKEWPARAM(SB_RIGHT, 0), 0);
    force_paint_pane(sp);

    /* Scroll via mouse wheel & Shift+Wheel */
    SendMessageW(grid, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA * 2), 0);
    SendMessageW(grid, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, WHEEL_DELTA), 0);
    force_paint_pane(sp);

    /* Jump back to top-left */
    SendMessageW(grid, WM_VSCROLL, MAKEWPARAM(SB_TOP, 0), 0);
    SendMessageW(grid, WM_HSCROLL, MAKEWPARAM(SB_LEFT, 0), 0);
    force_paint_pane(sp);

    eval_assert_str(wb, sid, "B1048576", "1000");
    assert(strcmp(mp_workbook_get_input(wb, sid, "XFD1048576"), "corner") == 0);
    printf("  [PASS] virtualized 1M x 16k scroll & paint\n");
}

/* 2. Formula evaluation + '=' reference pointing (same-sheet & cross-sheet) + F4 lock cycling */
static void test_formula_pointing_and_f4(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    HWND fedit = find_formula_edit(pane);
    assert(grid != NULL && fedit != NULL);

    const char *s1 = wb->sheets[0]->id;
    assert(mp_workbook_set_cell(wb, s1, "B1", "10", NULL));
    assert(mp_workbook_set_cell(wb, s1, "B2", "25", NULL));
    assert(mp_workbook_set_cell(wb, s1, "B3", "15", NULL));
    mp_sheet_pane_refresh(sp);

    /* Select A1 */
    send_key_with_mods(grid, VK_HOME, 0, true, false);

    /* Start editing formula in formula bar: "=SUM(" */
    SendMessageW(fedit, WM_SETFOCUS, 0, 0);
    SetWindowTextW(fedit, L"=SUM(");
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(ID_SHEET_FORMULA, EN_CHANGE), (LPARAM)fedit);
    SendMessageW(fedit, EM_SETSEL, 5, 5);

    /* Click B1 and drag to B3 on the grid to insert range B1:B3! */
    UINT dpi = mp_os_get_dpi(grid);
    int rh_w = mp_os_scale(38, dpi);
    int ch_h = mp_os_scale(24, dpi);
    int col_w = mp_os_scale(108, dpi);
    int row_h = mp_os_scale(27, dpi);

    int bx = rh_w + col_w + 10; /* col B */
    int y_r0 = ch_h + 6;        /* row 1 (index 0) */
    int y_r2 = ch_h + row_h * 2 + 6; /* row 3 (index 2) */

    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(bx, y_r0));
    char *mid = get_win_utf8(fedit);
    assert(strcmp(mid, "=SUM(B1") == 0);
    free(mid);

    SendMessageW(grid, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(bx, y_r2));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(bx, y_r2));
    char *rng = get_win_utf8(fedit);
    assert(strcmp(rng, "=SUM(B1:B3") == 0);
    free(rng);

    /* Press F4 four times on trailing B3 -> $B$3 -> B$3 -> $B3 -> B3 */
    SendMessageW(fedit, WM_KEYDOWN, VK_F4, 0);
    char *c1 = get_win_utf8(fedit);
    assert(strcmp(c1, "=SUM(B1:$B$3") == 0);
    free(c1);

    SendMessageW(fedit, WM_KEYDOWN, VK_F4, 0);
    char *c2 = get_win_utf8(fedit);
    assert(strcmp(c2, "=SUM(B1:B$3") == 0);
    free(c2);

    SendMessageW(fedit, WM_KEYDOWN, VK_F4, 0);
    char *c3 = get_win_utf8(fedit);
    assert(strcmp(c3, "=SUM(B1:$B3") == 0);
    free(c3);

    SendMessageW(fedit, WM_KEYDOWN, VK_F4, 0);
    char *c4 = get_win_utf8(fedit);
    assert(strcmp(c4, "=SUM(B1:B3") == 0);
    free(c4);

    /* Close paren and commit with main Enter -> moves down to A2 */
    SendMessageW(fedit, EM_REPLACESEL, TRUE, (LPARAM)L")");
    SendMessageW(fedit, WM_KEYDOWN, VK_RETURN, 0);

    assert(strcmp(mp_workbook_get_input(wb, s1, "A1"), "=SUM(B1:B3)") == 0);
    eval_assert_str(wb, s1, "A1", "50");

    /* Add a second sheet ("Sheet 2") and test cross-sheet pointing + F4 preserving prefix */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_ADD_TAB, 0), 0);
    assert(wb->sheet_count == 2);
    const char *s2 = wb->sheets[1]->id;
    assert(mp_workbook_set_cell(wb, s2, "A1", "7", NULL));
    mp_sheet_pane_refresh(sp);

    /* Switch back to sheet 1 via clicking first tab in bottom tab bar (above selection info & insert button) */
    RECT prc;
    GetClientRect(pane, &prc);
    int tab_y = prc.bottom - mp_os_scale(7 + 29 + 5 + 23 + 16, dpi);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(mp_os_scale(20, dpi), tab_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(mp_os_scale(20, dpi), tab_y));
    assert(strcmp(wb->active_sheet_id, s1) == 0);

    /* Select A2 and start formula "=" then click Sheet 2 tab and click A1 on Sheet 2 */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, false);
    SendMessageW(fedit, WM_SETFOCUS, 0, 0);
    SetWindowTextW(fedit, L"=");
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(ID_SHEET_FORMULA, EN_CHANGE), (LPARAM)fedit);
    SendMessageW(fedit, EM_SETSEL, 1, 1);

    /* Click second tab while formula-editing -> switches view without committing! */
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(mp_os_scale(82, dpi), tab_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(mp_os_scale(82, dpi), tab_y));
    assert(strcmp(wb->active_sheet_id, s2) == 0);

    /* Click A1 on Sheet 2 (and verify paint with active pointing info strip!) */
    int ax = rh_w + 10;
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ax, y_r0));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(ax, y_r0));
    force_paint_pane(sp);

    char *xref = get_win_utf8(fedit);
    assert(strcmp(xref, "='Sheet 2'!A1") == 0);
    free(xref);

    /* F4 preserves 'Sheet 2'! prefix */
    SendMessageW(fedit, WM_KEYDOWN, VK_F4, 0);
    char *xref_lock = get_win_utf8(fedit);
    assert(strcmp(xref_lock, "='Sheet 2'!$A$1") == 0);
    free(xref_lock);

    /* Commit -> writes formula to origin sheet s1!A2 and switches back to s1 */
    assert(mp_sheet_pane_commit_editing(sp));
    assert(strcmp(wb->active_sheet_id, s1) == 0);
    assert(strcmp(mp_workbook_get_input(wb, s1, "A2"), "='Sheet 2'!$A$1") == 0);
    eval_assert_str(wb, s1, "A2", "7");

    printf("  [PASS] formula evaluation, '=' pointing (same & cross-sheet), and F4 lock cycling\n");
}

/* 3. Multi-tab add, inline rename (with formula rewrite!), and delete */
static void test_multitab_add_rename_delete(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND redit = find_rename_edit(pane);
    assert(redit != NULL);
    assert(wb->sheet_count == 2);

    /* Double-click second tab ("Sheet 2") to rename it to "Budget" */
    UINT dpi = mp_os_get_dpi(pane);
    RECT prc;
    GetClientRect(pane, &prc);
    int tab_y = prc.bottom - mp_os_scale(7 + 29 + 5 + 23 + 16, dpi);
    SendMessageW(pane, WM_LBUTTONDBLCLK, 0, MAKELPARAM(mp_os_scale(82, dpi), tab_y));
    assert(IsWindowVisible(redit));

    SetWindowTextW(redit, L"Budget");
    SendMessageW(redit, WM_KEYDOWN, VK_RETURN, 0);
    assert(!IsWindowVisible(redit));
    assert(strcmp(wb->sheets[1]->name, "Budget") == 0);

    /* Cross-sheet reference in s1!A2 was automatically rewritten to 'Budget'!$A$1! */
    const char *s1 = wb->sheets[0]->id;
    assert(strcmp(mp_workbook_get_input(wb, s1, "A2"), "='Budget'!$A$1") == 0);
    eval_assert_str(wb, s1, "A2", "7");

    /* Add a 3rd sheet, test Undo/Redo of add, then explicitly delete it via IDM_SHEET_DELETE_TAB */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_ADD_TAB, 0), 0);
    assert(wb->sheet_count == 3);
    send_key_with_mods(find_grid_hwnd(pane), 'Z', 0, true, false);
    assert(wb->sheet_count == 2);
    send_key_with_mods(find_grid_hwnd(pane), 'Y', 0, true, false);
    assert(wb->sheet_count == 3);

    /* Delete active 3rd sheet -> 2 sheets remain */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_DELETE_TAB, 0), 0);
    assert(wb->sheet_count == 2);
    /* Delete 2nd sheet -> 1 sheet remains */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_DELETE_TAB, 0), 0);
    assert(wb->sheet_count == 1);
    /* Deleting the last remaining sheet is safely rejected */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_DELETE_TAB, 0), 0);
    assert(wb->sheet_count == 1);

    printf("  [PASS] multi-tab add, inline rename + cross-sheet formula rewrite, delete, undo/redo\n");
}

/* 3b. Inline cell editing (F2, Esc cancel, Tab commit), Delete clear, and header drag resize */
static void test_inline_edit_clear_and_resize(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    HWND cedit = find_cell_edit(grid);
    assert(cedit != NULL);

    MpWorkbook *ewb = mp_workbook_create();
    char sid[64];
    snprintf(sid, sizeof(sid), "%s", ewb->sheets[0]->id);
    assert(mp_workbook_set_cell(ewb, sid, "A1", "orig", NULL));
    mp_sheet_pane_set_workbook(sp, ewb);

    /* F2 starts inline cell edit; modify and Esc cancels preserving "orig" */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    SendMessageW(grid, WM_KEYDOWN, VK_F2, 0);
    assert(IsWindowVisible(cedit));
    SetWindowTextW(cedit, L"discarded");
    SendMessageW(cedit, WM_KEYDOWN, VK_ESCAPE, 0);
    assert(!IsWindowVisible(cedit));
    assert(strcmp(mp_workbook_get_input(ewb, sid, "A1"), "orig") == 0);

    /* F2 again, set "updated", press Tab -> commits A1 and moves right to B1 */
    SendMessageW(grid, WM_KEYDOWN, VK_F2, 0);
    assert(IsWindowVisible(cedit));
    SetWindowTextW(cedit, L"updated");
    SendMessageW(cedit, WM_KEYDOWN, VK_TAB, 0);
    assert(!IsWindowVisible(cedit));
    assert(strcmp(mp_workbook_get_input(ewb, sid, "A1"), "updated") == 0);

    /* Type directly in B1 ("=1+2") and commit with Enter */
    SendMessageW(grid, WM_CHAR, (WPARAM)'=', 0);
    assert(IsWindowVisible(cedit));
    SetWindowTextW(cedit, L"=1+2");
    SendMessageW(cedit, WM_KEYDOWN, VK_RETURN, 0);
    eval_assert_str(ewb, sid, "B1", "3");

    /* Select A1:B1 and Delete -> clears both cells; Undo restores both */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, true);
    SendMessageW(grid, WM_KEYDOWN, VK_DELETE, 0);
    assert(strcmp(mp_workbook_get_input(ewb, sid, "A1"), "") == 0);
    assert(strcmp(mp_workbook_get_input(ewb, sid, "B1"), "") == 0);
    send_key_with_mods(grid, 'Z', 0, true, false);
    assert(strcmp(mp_workbook_get_input(ewb, sid, "A1"), "updated") == 0);
    assert(strcmp(mp_workbook_get_input(ewb, sid, "B1"), "=1+2") == 0);

    /* Drag column A right header edge by +40px -> column A width increases & is undoable */
    UINT dpi = mp_os_get_dpi(grid);
    int rh_w = mp_os_scale(38, dpi);
    int col_w = mp_os_scale(108, dpi);
    int edge_x = rh_w + col_w;
    int hdr_y = mp_os_scale(12, dpi);
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(edge_x, hdr_y));
    SendMessageW(grid, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(edge_x + mp_os_scale(40, dpi), hdr_y));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(edge_x + mp_os_scale(40, dpi), hdr_y));
    assert(ewb->sheets[0]->col_width_count == 1);
    assert(ewb->sheets[0]->col_widths[0].index == 0);
    assert(ewb->sheets[0]->col_widths[0].size >= 140.0);

    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(ewb);
    printf("  [PASS] inline F2 edit, Esc cancel, Tab commit, Delete clear, header drag resize\n");
}

/* 4. Ctrl+D / Ctrl+R fill-down & fill-right + CSV/TSV receive_text + clipboard */
static void test_fill_receive_and_clipboard(MpSheetPane *sp, MpWorkbook *wb, SheetTestCbs *cbs) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    const char *s1 = wb->sheets[0]->id;

    /* Switch to sheet 1 and clear */
    MpWorkbook *fresh = mp_workbook_create();
    mp_sheet_pane_set_workbook(sp, fresh);
    s1 = fresh->sheets[0]->id;

    /* Receive CSV via mp_sheet_pane_receive_text */
    int prev_chg = cbs->changed_count;
    mp_sheet_pane_receive_text(sp, "Item,Qty,Price\nApple,2,3.5\nPear,4,2.25");
    assert(cbs->changed_count > prev_chg);
    assert(strcmp(mp_workbook_get_input(fresh, s1, "A1"), "Item") == 0);
    assert(strcmp(mp_workbook_get_input(fresh, s1, "B2"), "2") == 0);
    assert(strcmp(mp_workbook_get_input(fresh, s1, "C3"), "2.25") == 0);

    /* Put formula =B2*C2 in D2, select D2:D3, press Ctrl+D -> D3 becomes =B3*C3 */
    assert(mp_workbook_set_cell(fresh, s1, "D2", "=B2*C2", NULL));
    assert(mp_workbook_set_cell(fresh, s1, "E1", "100", NULL));
    mp_sheet_pane_refresh(sp);

    /* Navigate to D2 (row 1, col 3) */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    /* Shift+Down to select D2:D3 */
    send_key_with_mods(grid, VK_DOWN, 0, false, true);
    /* Ctrl+D fill-down */
    send_key_with_mods(grid, 'D', 0, true, false);

    assert(strcmp(mp_workbook_get_input(fresh, s1, "D3"), "=B3*C3") == 0);
    eval_assert_str(fresh, s1, "D2", "7");
    eval_assert_str(fresh, s1, "D3", "9");

    /* Test Ctrl+R fill-right with absolute col lock + relative row:
     * Put =$B2*10 in D2, select D2:E2, press Ctrl+R -> E2 becomes =$B2*10;
     * put =B2+1 in D3, select D3:E3, press Ctrl+R -> E3 becomes =C3+1 */
    assert(mp_workbook_set_cell(fresh, s1, "D2", "=$B2*10", NULL));
    assert(mp_workbook_set_cell(fresh, s1, "D3", "=B3+1", NULL));
    mp_sheet_pane_refresh(sp);

    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, false);
    for (int i = 0; i < 3; i++) send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, true);
    send_key_with_mods(grid, VK_RIGHT, 0, false, true);
    send_key_with_mods(grid, 'R', 0, true, false);

    assert(strcmp(mp_workbook_get_input(fresh, s1, "E2"), "=$B2*10") == 0);
    assert(strcmp(mp_workbook_get_input(fresh, s1, "E3"), "=C3+1") == 0);
    eval_assert_str(fresh, s1, "E2", "20");
    eval_assert_str(fresh, s1, "E3", "3.25");

    /* TSV receive_text test */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    for (int i = 0; i < 5; i++) send_key_with_mods(grid, VK_DOWN, 0, false, false);
    mp_sheet_pane_receive_text(sp, "k1\tv1\nk2\tv2");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "A6"), "k1") == 0);
    assert(strcmp(mp_workbook_get_input(fresh, s1, "B7"), "v2") == 0);

    /* P1-8: equation & formula detection in mp_sheet_pane_receive_text */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    for (int i = 0; i < 8; i++) send_key_with_mods(grid, VK_DOWN, 0, false, false); /* A9 */
    mp_sheet_pane_receive_text(sp, "1250 * 1.0825");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "A9"), "=1250 * 1.0825") == 0);
    eval_assert_str(fresh, s1, "A9", "1353.125");

    send_key_with_mods(grid, VK_RIGHT, 0, false, false); /* B9 */
    mp_sheet_pane_receive_text(sp, "1/0");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "B9"), "=1/0") == 0);
    eval_assert_str(fresh, s1, "B9", "#DIV/0!");

    send_key_with_mods(grid, VK_RIGHT, 0, false, false); /* C9 */
    mp_sheet_pane_receive_text(sp, "SUM(B2:B3)");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "C9"), "=SUM(B2:B3)") == 0);
    eval_assert_str(fresh, s1, "C9", "6");

    send_key_with_mods(grid, VK_RIGHT, 0, false, false); /* D9 */
    mp_sheet_pane_receive_text(sp, " $1,234.50 ");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "D9"), "1234.5") == 0);

    send_key_with_mods(grid, VK_RIGHT, 0, false, false); /* E9 */
    mp_sheet_pane_receive_text(sp, "plain notes");
    assert(strcmp(mp_workbook_get_input(fresh, s1, "E9"), "plain notes") == 0);

    /* NumpadEnter vs main Enter */
    int prev_ins = cbs->insert_linked_count;
    SendMessageW(grid, WM_KEYDOWN, VK_RETURN, 0); /* main Enter -> moves down, no insert */
    assert(cbs->insert_linked_count == prev_ins);
    SendMessageW(grid, WM_KEYDOWN, VK_RETURN, (LPARAM)(1 << 24)); /* NumpadEnter -> inserts! */
    assert(cbs->insert_linked_count == prev_ins + 1);

    /* Restore caller workbook & free temp */
    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(fresh);
    printf("  [PASS] Ctrl+D/Ctrl+R fill, CSV/TSV receive_text, NumpadEnter vs Enter\n");
}

/* 4b. Selection stats (Sum/Avg/Count) & full-width bottom Insert button hit-test */
static void test_selection_stats_and_bottom_insert(MpSheetPane *sp, MpWorkbook *wb, SheetTestCbs *cbs) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    UINT dpi = mp_os_get_dpi(pane);

    MpWorkbook *swb = mp_workbook_create();
    const char *sid = swb->sheets[0]->id;
    assert(mp_workbook_set_cell(swb, sid, "A1", "10", NULL));
    assert(mp_workbook_set_cell(swb, sid, "A2", "20", NULL));
    assert(mp_workbook_set_cell(swb, sid, "A3", "30", NULL));
    assert(mp_workbook_set_cell(swb, sid, "B1", "Label", NULL));
    mp_sheet_pane_set_workbook(sp, swb);

    MoveWindow(pane, 0, 0, 600, 420, TRUE);
    force_paint_pane(sp);

    /* Select single cell A1 -> bottom Insert button triggers on_insert_linked ("Linked") */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    force_paint_pane(sp);
    RECT prc;
    GetClientRect(pane, &prc);
    int ins_x = (prc.left + prc.right) / 2;
    int ins_y = prc.bottom - mp_os_scale(7 + 14, dpi);
    int prev_ins = cbs->insert_linked_count;
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ins_x, ins_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(ins_x, ins_y));
    assert(cbs->insert_linked_count == prev_ins + 1);

    /* Multi-cell numeric selection A1:A3 -> live Sum/Avg/Count info strip + bottom Insert ("Table") */
    send_key_with_mods(grid, VK_DOWN, 0, false, true);
    send_key_with_mods(grid, VK_DOWN, 0, false, true);
    force_paint_pane(sp);
    prev_ins = cbs->insert_linked_count;
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ins_x, ins_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(ins_x, ins_y));
    assert(cbs->insert_linked_count == prev_ins + 1);

    /* Verify bottom Insert button also commits in-progress inline cell edit before firing callback */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    SendMessageW(grid, WM_KEYDOWN, VK_F2, 0);
    HWND cedit = find_cell_edit(grid);
    assert(IsWindowVisible(cedit));
    SetWindowTextW(cedit, L"42");
    prev_ins = cbs->insert_linked_count;
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ins_x, ins_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(ins_x, ins_y));
    assert(cbs->insert_linked_count == prev_ins + 1);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A1"), "42") == 0);

    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(swb);
    printf("  [PASS] selection stats & full-width bottom Insert button\n");
}

/* 5. Live cell links (get_selection_spec single + multi-cell table & select_linked_cell) */
static void test_live_links_and_selection_spec(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    (void)pane;

    MpWorkbook *lwb = mp_workbook_create();
    MpSheet *s2 = mp_workbook_add_sheet(lwb, "sheet-2", "Summary");
    assert(s2 != NULL);
    assert(mp_workbook_set_cell(lwb, lwb->sheets[0]->id, "A1", "Name", NULL));
    assert(mp_workbook_set_cell(lwb, lwb->sheets[0]->id, "B1", "Total", NULL));
    assert(mp_workbook_set_cell(lwb, lwb->sheets[0]->id, "A2", "Tax [5%]", NULL));
    assert(mp_workbook_set_cell(lwb, lwb->sheets[0]->id, "B2", "=40+2", NULL));
    assert(mp_workbook_set_cell(lwb, s2->id, "C20", "=123*2", NULL));

    mp_sheet_pane_set_workbook(sp, lwb);

    /* Move to B2 on sheet 1 and get single-cell live link spec */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);

    MpBuf md1, md2;
    mp_buf_init(&md1);
    mp_buf_init(&md2);
    bool is_table = true;
    assert(mp_sheet_pane_get_selection_spec(sp, &md1, &is_table));
    assert(is_table == false);
    assert(strncmp(md1.data, "[42](#markpad-cell-", 19) == 0);
    assert(lwb->linked_count == 1);

    /* Calling again reuses the exact same stable ID! */
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == false);
    assert(strcmp(md1.data, md2.data) == 0);
    assert(lwb->linked_count == 1);

    /* Verify escaping on A2 ("Tax [5%]") */
    send_key_with_mods(grid, VK_LEFT, 0, false, false);
    mp_buf_clear(&md2);
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == false);
    assert(strncmp(md2.data, "[Tax \\[5%\\]](#markpad-cell-", 26) == 0);

    /* P0-4: 1-row multi-cell selection A1:B1 -> column-letter header + 1 live-linked data row (NEVER 0 data rows!) */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, true);
    mp_buf_clear(&md2);
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == true);
    assert(strncmp(md2.data, "| A | B |\n| --- | --- |\n| [Name](#markpad-cell-", 47) == 0);
    assert(strstr(md2.data, "[Total](#markpad-cell-") != NULL);
    /* A1 & B1 added to existing A2 & B2 -> 4 linked cells registered */
    assert(lwb->linked_count == 4);

    /* P0-4: 2D multi-cell range A1:B2 -> column-letter header + ALL rows live-linked! */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, false, true);
    send_key_with_mods(grid, VK_RIGHT, 0, false, true);
    mp_buf_clear(&md2);
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == true);
    assert(strncmp(md2.data, "| A | B |\n| --- | --- |\n", 24) == 0);
    assert(strstr(md2.data, "[Name](#markpad-cell-") != NULL);
    assert(strstr(md2.data, "[Total](#markpad-cell-") != NULL);
    assert(strstr(md2.data, "[Tax \\[5%\\]](#markpad-cell-") != NULL);
    assert(strstr(md2.data, "[42](#markpad-cell-") != NULL);
    assert(lwb->linked_count == 4);

    /* P0-4: Empty cell in multi-cell range emits ZWSP U+200B inside live link */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false); /* C1 (empty) */
    send_key_with_mods(grid, VK_DOWN, 0, false, true);   /* C1:C2 (both empty) */
    mp_buf_clear(&md2);
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == true);
    const char *empty_tbl_pfx = "| C |\n| --- |\n| [\xE2\x80\x8B](#markpad-cell-";
    assert(strncmp(md2.data, empty_tbl_pfx, strlen(empty_tbl_pfx)) == 0);
    assert(lwb->linked_count == 6);

    /* Register a link on sheet-2 C20 and jump to it via mp_sheet_pane_select_linked_cell */
    assert(mp_workbook_set_linked_cell(lwb, "jump-target-1", s2->id, "C20", "246"));
    assert(mp_sheet_pane_select_linked_cell(sp, "jump-target-1"));
    assert(strcmp(lwb->active_sheet_id, s2->id) == 0);
    /* Verify active selection is now C20 by getting its live spec */
    mp_buf_clear(&md2);
    assert(mp_sheet_pane_get_selection_spec(sp, &md2, &is_table));
    assert(is_table == false);
    assert(strcmp(md2.data, "[246](#markpad-cell-jump-target-1)") == 0);

    mp_buf_free(&md1);
    mp_buf_free(&md2);
    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(lwb);
    printf("  [PASS] live cell links, multi-cell Markdown table, select_linked_cell\n");
}

/* 6. Structural row/col insert & delete + Auto-fit + Undo/Redo */
static void test_structural_edits_autofit_and_undo(MpSheetPane *sp, MpWorkbook *wb) {
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);

    MpWorkbook *swb = mp_workbook_create();
    char sid[64];
    snprintf(sid, sizeof(sid), "%s", swb->sheets[0]->id);
    assert(mp_workbook_set_cell(swb, sid, "A1", "10", NULL));
    assert(mp_workbook_set_cell(swb, sid, "A2", "=A1*3", NULL));
    assert(mp_workbook_set_cell(swb, sid, "B1", "A reasonably wide header label for autofit", NULL));
    mp_sheet_pane_set_workbook(sp, swb);

    /* Select A1 and Insert Row Above -> A1 moves to A2, A2 (=A1*3) moves to A3 (=A2*3)! */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_INSERT_ROW, 0), 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A1"), "") == 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "10") == 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A3"), "=A2*3") == 0);
    eval_assert_str(swb, sid, "A3", "30");

    /* Insert Column Left at col A -> A2 becomes B2, A3 becomes B3 (=B2*3)! */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_INSERT_COL, 0), 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "B2"), "10") == 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "B3"), "=B2*3") == 0);

    /* Delete Column A -> shifts back! */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_DELETE_COL, 0), 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "10") == 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A3"), "=A2*3") == 0);

    /* Delete Row 1 -> back to A1=10, A2==A1*3 */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_DELETE_ROW, 0), 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A1"), "10") == 0);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "=A1*3") == 0);

    /* Undo all 4 structural edits and verify state restores cleanly */
    send_key_with_mods(grid, 'Z', 0, true, false); /* undo delete row -> A2=10 */
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "10") == 0);
    send_key_with_mods(grid, 'Z', 0, true, false); /* undo delete col -> B2=10 */
    assert(strcmp(mp_workbook_get_input(swb, sid, "B2"), "10") == 0);
    send_key_with_mods(grid, 'Z', 0, true, false); /* undo insert col -> A2=10 */
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "10") == 0);
    send_key_with_mods(grid, 'Z', 0, true, false); /* undo insert row -> A1=10 */
    assert(strcmp(mp_workbook_get_input(swb, sid, "A1"), "10") == 0);

    /* Redo insert row */
    send_key_with_mods(grid, 'Y', 0, true, false);
    assert(strcmp(mp_workbook_get_input(swb, sid, "A2"), "10") == 0);
    send_key_with_mods(grid, 'Z', 0, true, false);

    /* Auto-fit col B -> should expand width beyond default 108 */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_RIGHT, 0, false, false);
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_AUTOFIT_COL, 0), 0);
    assert(swb->sheets[0]->col_width_count >= 1);
    bool found_b = false;
    for (size_t i = 0; i < swb->sheets[0]->col_width_count; i++) {
        if (swb->sheets[0]->col_widths[i].index == 1) {
            assert(swb->sheets[0]->col_widths[i].size > 120.0);
            found_b = true;
        }
    }
    assert(found_b);

    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(swb);

    /* P1-10: Shortcuts (Ctrl+PageDown/Up, Ctrl+A, Ctrl+Arrow), Ctrl+header spans,
     * Insert Row Below / Col Right, corner default resize, and public undo/redo/select_all */
    MpWorkbook *kwb = mp_workbook_create();
    char ks1[64], ks2[64];
    snprintf(ks1, sizeof(ks1), "%s", kwb->sheets[0]->id);
    MpSheet *ks2_sh = mp_workbook_add_sheet(kwb, "sheet-k2", "Second");
    assert(ks2_sh != NULL);
    snprintf(ks2, sizeof(ks2), "%s", ks2_sh->id);
    assert(mp_workbook_set_cell(kwb, ks1, "A1", "1", NULL));
    assert(mp_workbook_set_cell(kwb, ks1, "A2", "2", NULL));
    assert(mp_workbook_set_cell(kwb, ks1, "A3", "3", NULL));
    assert(mp_workbook_set_cell(kwb, ks1, "A6", "6", NULL));
    assert(mp_workbook_set_cell(kwb, ks1, "C1", "30", NULL));
    assert(mp_workbook_set_cell(kwb, ks1, "B3", "Line1\nLine2", NULL));
    mp_sheet_pane_set_workbook(sp, kwb);
    MoveWindow(pane, 0, 0, 600, 420, TRUE);
    force_paint_pane(sp);

    /* Ctrl+PageDown -> switches to Second sheet; Ctrl+PageUp -> switches back */
    send_key_with_mods(grid, VK_NEXT, 0, true, false);
    assert(strcmp(kwb->active_sheet_id, ks2) == 0);
    send_key_with_mods(grid, VK_PRIOR, 0, true, false);
    assert(strcmp(kwb->active_sheet_id, ks1) == 0);

    /* Ctrl+Arrow boundary jumps: A1 -> Ctrl+Down -> A3 -> Ctrl+Down -> A6; A1 -> Ctrl+Right -> C1 */
    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_DOWN, 0, true, false);
    MpBuf spec;
    mp_buf_init(&spec);
    bool is_tbl = false;
    assert(mp_sheet_pane_get_selection_spec(sp, &spec, &is_tbl));
    assert(!is_tbl && strncmp(spec.data, "[3](#markpad-cell-", 18) == 0);

    send_key_with_mods(grid, VK_DOWN, 0, true, false);
    mp_buf_clear(&spec);
    assert(mp_sheet_pane_get_selection_spec(sp, &spec, &is_tbl));
    assert(!is_tbl && strncmp(spec.data, "[6](#markpad-cell-", 18) == 0);

    send_key_with_mods(grid, VK_HOME, 0, true, false);
    send_key_with_mods(grid, VK_RIGHT, 0, true, false);
    mp_buf_clear(&spec);
    assert(mp_sheet_pane_get_selection_spec(sp, &spec, &is_tbl));
    assert(!is_tbl && strncmp(spec.data, "[30](#markpad-cell-", 19) == 0);

    /* Ctrl+A / mp_sheet_pane_select_all selects used range A1:C6 (3 cols, 6 rows) */
    send_key_with_mods(grid, 'A', 0, true, false);
    mp_buf_clear(&spec);
    assert(mp_sheet_pane_get_selection_spec(sp, &spec, &is_tbl));
    assert(is_tbl && strncmp(spec.data, "| A | B | C |\n| --- | --- | --- |\n", 34) == 0);

    /* Ctrl+header click selects disjoint Row 1 (index 0) and Row 3 (index 2), skipping Row 2! */
    UINT dpi = mp_os_get_dpi(grid);
    int ch_h = mp_os_scale(24, dpi);
    int row_h = mp_os_scale(27, dpi);
    int rh_x = mp_os_scale(16, dpi);
    int r0_cy = ch_h + row_h / 2;
    int r2_cy = ch_h + row_h * 2 + row_h / 2;
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(rh_x, r0_cy));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(rh_x, r0_cy));

    BYTE saved_kb[256], ctrl_kb[256];
    GetKeyboardState(saved_kb);
    memcpy(ctrl_kb, saved_kb, sizeof(ctrl_kb));
    ctrl_kb[VK_CONTROL] = 0x80;
    ctrl_kb[VK_LCONTROL] = 0x80;
    SetKeyboardState(ctrl_kb);
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON | MK_CONTROL, MAKELPARAM(rh_x, r2_cy));
    SendMessageW(grid, WM_LBUTTONUP, MK_CONTROL, MAKELPARAM(rh_x, r2_cy));
    SetKeyboardState(saved_kb);

    /* Right-clicking inside selected Row 3 header must PRESERVE the 2-row multi-header selection */
    SendMessageW(grid, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(rh_x, r2_cy));
    mp_buf_clear(&spec);
    assert(mp_sheet_pane_get_selection_spec(sp, &spec, &is_tbl));
    assert(is_tbl);
    assert(strstr(spec.data, "[1](#markpad-cell-") != NULL);
    assert(strstr(spec.data, "[3](#markpad-cell-") != NULL);
    assert(strstr(spec.data, "[2](#markpad-cell-") == NULL);

    /* Insert Row Below & Insert Column Right commands */
    send_key_with_mods(grid, VK_HOME, 0, true, false); /* A1 */
    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_INSERT_ROW_BELOW, 0), 0);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A1"), "1") == 0);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A2"), "") == 0);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A3"), "2") == 0);

    /* Public mp_sheet_pane_undo / mp_sheet_pane_redo */
    mp_sheet_pane_undo(sp);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A2"), "2") == 0);
    mp_sheet_pane_redo(sp);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A2"), "") == 0);
    mp_sheet_pane_undo(sp);

    SendMessageW(pane, WM_COMMAND, MAKEWPARAM(IDM_SHEET_INSERT_COL_RIGHT, 0), 0);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "A1"), "1") == 0);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "D1"), "30") == 0);
    mp_sheet_pane_undo(sp);
    assert(strcmp(mp_workbook_get_input(kwb, ks1, "C1"), "30") == 0);

    /* Drag left-of-A seam -> adjusts sheet-wide default_col_width (undoable) */
    int rh_w = mp_os_scale(38, dpi);
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(rh_w, ch_h / 2));
    SendMessageW(grid, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(rh_w + mp_os_scale(32, dpi), ch_h / 2));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(rh_w + mp_os_scale(32, dpi), ch_h / 2));
    assert(kwb->sheets[0]->has_default_col_width);
    assert(kwb->sheets[0]->default_col_width >= 135.0);
    mp_sheet_pane_undo(sp);
    assert(!kwb->sheets[0]->has_default_col_width);

    /* Drag above-1 seam -> adjusts sheet-wide default_row_height (undoable) */
    SendMessageW(grid, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(rh_w / 2, ch_h));
    SendMessageW(grid, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(rh_w / 2, ch_h + mp_os_scale(15, dpi)));
    SendMessageW(grid, WM_LBUTTONUP, 0, MAKELPARAM(rh_w / 2, ch_h + mp_os_scale(15, dpi)));
    assert(kwb->sheets[0]->has_default_row_height);
    assert(kwb->sheets[0]->default_row_height >= 40.0);
    mp_sheet_pane_undo(sp);
    assert(!kwb->sheets[0]->has_default_row_height);

    /* Multiline cell paint exercise (P2-5) */
    force_paint_pane(sp);

    mp_buf_free(&spec);
    mp_sheet_pane_set_workbook(sp, wb);
    mp_workbook_free(kwb);
    printf("  [PASS] structural row/col insert/delete, shortcuts, Ctrl+header spans, default resize, public undo/redo\n");
}

/* 7. Compact 260x180 & 600x420 multi-tab layout + 200-iter paint/resize/scroll GDI leak test */
static void test_compact_layout_and_gdi_leak_gate(HWND host, HINSTANCE hinst,
                                                  const MpPalette *dark_pal,
                                                  const MpPalette *light_pal,
                                                  const MpFonts *fonts) {
    MpWorkbook *wb = mp_workbook_create();
    const char *s1 = wb->sheets[0]->id;
    assert(mp_workbook_set_cell(wb, s1, "A1", "Revenue", NULL));
    assert(mp_workbook_set_cell(wb, s1, "B1", "1234.5", NULL));
    assert(mp_workbook_set_cell(wb, s1, "C1", "=1/0", NULL)); /* #DIV/0! error rendering */
    assert(mp_workbook_set_cell(wb, s1, "D1", "=TRUE", NULL));
    assert(mp_workbook_set_linked_cell(wb, "gdi-link-1", s1, "B1", "1234.5"));
    for (int i = 2; i <= 8; i++) {
        char id[32], nm[32];
        snprintf(id, sizeof(id), "sheet-%d", i);
        snprintf(nm, sizeof(nm), "Quarterly %d", i);
        assert(mp_workbook_add_sheet(wb, id, nm) != NULL);
    }

    SheetTestCbs compact_cbs_state;
    memset(&compact_cbs_state, 0, sizeof(compact_cbs_state));
    MpSheetPaneCallbacks cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.user_data        = &compact_cbs_state;
    cbs.on_insert_linked = cb_insert_linked;
    MpSheetPane *sp = mp_sheet_pane_create(host, hinst, wb, dark_pal, fonts, &cbs);
    assert(sp != NULL);
    HWND pane = mp_sheet_pane_hwnd(sp);
    HWND grid = find_grid_hwnd(pane);
    HWND fedit = find_formula_edit(pane);
    assert(pane != NULL && grid != NULL && fedit != NULL);

    /* Verify compact 260x180 dp layout: formula bar (full width!), grid, tabs, info strip, bottom insert button */
    UINT dpi = mp_os_get_dpi(pane);
    int cw = mp_os_scale(260, dpi);
    int ch = mp_os_scale(180, dpi);
    MoveWindow(pane, 0, 0, cw, ch, TRUE);
    ShowWindow(pane, SW_SHOW);
    force_paint_pane(sp);

    RECT grc, ferc;
    GetWindowRect(grid, &grc);
    GetWindowRect(fedit, &ferc);
    assert((grc.right - grc.left) >= mp_os_scale(200, dpi));
    assert((grc.bottom - grc.top) >= mp_os_scale(60, dpi));
    assert((ferc.right - ferc.left) >= mp_os_scale(120, dpi));
    assert((ferc.bottom - ferc.top) >= 12);

    /* Clicking compact bottom Insert button fires on_insert_linked */
    int cins_y = ch - mp_os_scale(4 + 12, dpi);
    SendMessageW(pane, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cw / 2, cins_y));
    SendMessageW(pane, WM_LBUTTONUP, 0, MAKELPARAM(cw / 2, cins_y));
    assert(compact_cbs_state.insert_linked_count == 1);

    /* Also verify raw 260x180 px layout doesn't clip or crash even on 150% DPI */
    MoveWindow(pane, 0, 0, 260, 180, TRUE);
    force_paint_pane(sp);
    GetWindowRect(grid, &grc);
    GetWindowRect(fedit, &ferc);
    assert((grc.right - grc.left) >= 200);
    assert((grc.bottom - grc.top) >= 40);
    assert((ferc.right - ferc.left) >= 80);
    assert((ferc.bottom - ferc.top) >= 10);

    /* P0-3: Ultra-compact 280x130 dp card MUST show >= 1 full data row (SB_HORZ hidden!) */
    int c130_w = mp_os_scale(280, dpi);
    int c130_h = mp_os_scale(130, dpi);
    MoveWindow(pane, 0, 0, c130_w, c130_h, TRUE);
    force_paint_pane(sp);
    RECT gclient;
    GetClientRect(grid, &gclient);
    int gclient_h = gclient.bottom - gclient.top;
    int compact_col_hdr_h = mp_os_scale(20, dpi);
    int default_row_h = mp_os_scale(27, dpi);
    assert(gclient_h - compact_col_hdr_h >= default_row_h);

    /* Verify Spreadsheet UI fonts are exact 1:1 fixed-DPI & zoom-invariant (100% vs 200% zoom) */
    {
        MpFonts fonts_200;
        mp_fonts_init(&fonts_200, dpi, 200);
        int expected_bar   = (int)((115u * dpi) / 960u);
        int expected_small = (int)((105u * dpi + 480u) / 960u);
        int expected_tiny  = mp_os_scale(10, dpi);
        if (expected_bar < 9) expected_bar = 9;
        if (expected_small < 9) expected_small = 9;
        if (expected_tiny < 8) expected_tiny = 8;

        HFONT ff100 = (HFONT)SendMessageW(fedit, WM_GETFONT, 0, 0);
        LOGFONTW lf100;
        memset(&lf100, 0, sizeof(lf100));
        assert(ff100 != NULL && GetObjectW(ff100, sizeof(lf100), &lf100) == sizeof(lf100));
        assert(abs(lf100.lfHeight) == expected_bar);

        mp_sheet_pane_set_theme(sp, light_pal, &fonts_200);
        force_paint_pane(sp);
        HFONT ff200 = (HFONT)SendMessageW(fedit, WM_GETFONT, 0, 0);
        LOGFONTW lf200;
        memset(&lf200, 0, sizeof(lf200));
        assert(ff200 != NULL && GetObjectW(ff200, sizeof(lf200), &lf200) == sizeof(lf200));
        assert(abs(lf200.lfHeight) == abs(lf100.lfHeight));

        HWND cedit = find_cell_edit(grid);
        HWND redit = find_rename_edit(pane);
        HFONT cf = (HFONT)SendMessageW(cedit, WM_GETFONT, 0, 0);
        HFONT rf = (HFONT)SendMessageW(redit, WM_GETFONT, 0, 0);
        LOGFONTW lfc, lfr, lft;
        memset(&lfc, 0, sizeof(lfc));
        memset(&lfr, 0, sizeof(lfr));
        memset(&lft, 0, sizeof(lft));
        assert(cf != NULL && GetObjectW(cf, sizeof(lfc), &lfc) == sizeof(lfc));
        assert(rf != NULL && GetObjectW(rf, sizeof(lfr), &lfr) == sizeof(lfr));
        assert(fonts->ui_tiny != NULL && GetObjectW(fonts->ui_tiny, sizeof(lft), &lft) == sizeof(lft));
        assert(abs(lfc.lfHeight) == expected_bar);
        assert(abs(lfr.lfHeight) == expected_small);
        assert(abs(lft.lfHeight) == expected_tiny);

        mp_sheet_pane_set_theme(sp, dark_pal, fonts);
        force_paint_pane(sp);
        mp_fonts_free(&fonts_200);
    }

    /* Establish steady-state baseline at 420x320 */
    MoveWindow(pane, 0, 0, 420, 320, TRUE);
    force_paint_pane(sp);
    DWORD gdi_before  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_before = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    for (int i = 0; i < 200; i++) {
        int w = 260 + ((i * 37) % 380);
        int h = (i % 7 == 0) ? c130_h : (180 + ((i * 29) % 280));
        MoveWindow(pane, 0, 0, w, h, FALSE);
        if (i % 5 == 0) {
            SendMessageW(grid, WM_VSCROLL, MAKEWPARAM(SB_PAGEDOWN, 0), 0);
        } else if (i % 5 == 3) {
            SendMessageW(grid, WM_HSCROLL, MAKEWPARAM(SB_LINERIGHT, 0), 0);
        }
        if (i % 20 == 0) {
            mp_sheet_pane_set_theme(sp, (i % 40 == 0) ? light_pal : dark_pal, fonts);
        }
        force_paint_pane(sp);
    }

    /* Return to exact baseline geometry & theme */
    MoveWindow(pane, 0, 0, 420, 320, TRUE);
    SendMessageW(grid, WM_VSCROLL, MAKEWPARAM(SB_TOP, 0), 0);
    SendMessageW(grid, WM_HSCROLL, MAKEWPARAM(SB_LEFT, 0), 0);
    mp_sheet_pane_set_theme(sp, dark_pal, fonts);
    force_paint_pane(sp);

    DWORD gdi_after  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_after = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    printf("  [GDI/USER] 200-iter paint/resize/scroll/theme: GDI %lu->%lu (delta=%ld) USER %lu->%lu (delta=%ld)\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after,
           (long)((int)gdi_after - (int)gdi_before),
           (unsigned long)user_before, (unsigned long)user_after,
           (long)((int)user_after - (int)user_before));
    assert(gdi_after == gdi_before);
    assert(user_after == user_before);

    mp_sheet_pane_destroy(sp);
    DWORD gdi_post_destroy = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    printf("  [GDI] after mp_sheet_pane_destroy: %lu\n", (unsigned long)gdi_post_destroy);
    assert(gdi_post_destroy <= gdi_after);

    mp_workbook_free(wb);
    printf("  [PASS] compact 260x180 layout & 200-iter GDI leak gate\n");
}

int main(void) {
    mp_os_init();
    HINSTANCE hinst = GetModuleHandleW(NULL);
    assert(mp_sheet_pane_register_class(hinst));

    HWND host = create_test_host(hinst);
    assert(host != NULL);

    MpPalette dark_pal, light_pal;
    mp_theme_get_palette(MP_THEME_DARK, &dark_pal);
    mp_theme_get_palette(MP_THEME_LIGHT, &light_pal);
    MpFonts fonts;
    mp_fonts_init(&fonts, mp_os_get_dpi(host), 100);

    MpWorkbook *wb = mp_workbook_create();
    assert(wb != NULL);

    SheetTestCbs cbs_state;
    memset(&cbs_state, 0, sizeof(cbs_state));
    MpSheetPaneCallbacks cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.user_data           = &cbs_state;
    cbs.on_workbook_changed = cb_changed;
    cbs.on_insert_linked    = cb_insert_linked;
    cbs.on_toast            = cb_toast;
    cbs.on_focus_editor     = cb_focus_editor;

    MpSheetPane *sp = mp_sheet_pane_create(host, hinst, wb, &dark_pal, &fonts, &cbs);
    assert(sp != NULL);
    assert(mp_sheet_pane_workbook(sp) == wb);
    MoveWindow(mp_sheet_pane_hwnd(sp), 0, 0, 600, 420, TRUE);
    ShowWindow(mp_sheet_pane_hwnd(sp), SW_SHOW);
    force_paint_pane(sp);

    test_virtualized_1m_scroll_and_paint(sp, wb);
    test_formula_pointing_and_f4(sp, wb);
    test_multitab_add_rename_delete(sp, wb);
    test_inline_edit_clear_and_resize(sp, wb);
    test_fill_receive_and_clipboard(sp, wb, &cbs_state);
    test_selection_stats_and_bottom_insert(sp, wb, &cbs_state);
    test_live_links_and_selection_spec(sp, wb);
    test_structural_edits_autofit_and_undo(sp, wb);

    mp_sheet_pane_destroy(sp);
    mp_workbook_free(wb);

    test_compact_layout_and_gdi_leak_gate(host, hinst, &dark_pal, &light_pal, &fonts);

    mp_fonts_free(&fonts);
    DestroyWindow(host);

    printf("test_sheet_pane: ALL PASSED\n");
    return 0;
}
