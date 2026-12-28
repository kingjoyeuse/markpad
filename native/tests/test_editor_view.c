#include "mp_win32.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int  change_count;
    int  selection_count;
    int  scroll_count;
    int  zoom_delta_sum;
    int  live_edit_count;
    char last_live_edit_id[64];
    char last_live_edit_text[128];
    int  live_click_count;
    char last_live_click_id[64];
    int  link_click_count;
    char last_link_href[128];
    int  toast_count;
    char last_toast[128];
} TestCbState;

static void cb_on_change(void *ud) { ((TestCbState *)ud)->change_count++; }
static void cb_on_selection(void *ud) { ((TestCbState *)ud)->selection_count++; }
static void cb_on_scroll(void *ud) { ((TestCbState *)ud)->scroll_count++; }
static void cb_on_zoom(void *ud, int delta) { ((TestCbState *)ud)->zoom_delta_sum += delta; }
static void cb_on_live_edited(void *ud, const char *id, const char *text) {
    TestCbState *st = (TestCbState *)ud;
    st->live_edit_count++;
    strncpy(st->last_live_edit_id, id ? id : "", sizeof(st->last_live_edit_id) - 1);
    strncpy(st->last_live_edit_text, text ? text : "", sizeof(st->last_live_edit_text) - 1);
}
static void cb_on_live_clicked(void *ud, const char *id) {
    TestCbState *st = (TestCbState *)ud;
    st->live_click_count++;
    strncpy(st->last_live_click_id, id ? id : "", sizeof(st->last_live_click_id) - 1);
}
static void cb_on_link_clicked(void *ud, const char *href) {
    TestCbState *st = (TestCbState *)ud;
    st->link_click_count++;
    strncpy(st->last_link_href, href ? href : "", sizeof(st->last_link_href) - 1);
}
static void cb_on_toast(void *ud, const char *msg) {
    TestCbState *st = (TestCbState *)ud;
    st->toast_count++;
    strncpy(st->last_toast, msg ? msg : "", sizeof(st->last_toast) - 1);
}

static HWND create_test_host(HINSTANCE hinst) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = hinst;
        wc.lpszClassName = L"MpEditorTestHost";
        RegisterClassExW(&wc);
        reg = true;
    }
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"MpEditorTestHost", L"Host",
                                WS_POPUP, -3200, -3200, 900, 700,
                                NULL, NULL, hinst, NULL);
    if (host) ShowWindow(host, SW_SHOWNOACTIVATE);
    return host;
}

static void force_paint(HWND hwnd) {
    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
}

static int measure_test_body_lh(HWND hwnd, HFONT body_font, UINT dpi) {
    HDC hdc = GetDC(hwnd);
    HGDIOBJ old = SelectObject(hdc, body_font);
    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, old);
    ReleaseDC(hwnd, hdc);
    int h = tm.tmHeight + tm.tmExternalLeading + mp_os_scale(6, dpi);
    return h < 16 ? 16 : h;
}

static void test_load_undo_guard_and_crlf_bom(MpEditorView *ed) {
    const char *src = "\xEF\xBB\xBF# Title\r\n\r\nLine 1\r\nLine 2\r\n";
    size_t slen = strlen(src);
    assert(mp_editor_set_body(ed, src, slen, MP_MODE_FORMATTED));
    assert(mp_editor_has_bom(ed) == true);
    assert(mp_editor_use_crlf(ed) == true);
    assert(mp_editor_mode(ed) == MP_MODE_FORMATTED);

    MpEditorStatus st;
    mp_editor_get_status(ed, &st);
    assert(st.can_undo == false);
    assert(st.can_redo == false);
    assert(st.active_heading == 1);

    /* First Ctrl+Z after load MUST NOT wipe the loaded document! */
    mp_editor_undo(ed);
    size_t out_len = 0;
    char *body = mp_editor_get_body(ed, &out_len);
    assert(body != NULL && out_len == slen && memcmp(body, src, slen) == 0);
    free(body);

    /* Select "Line 1" and switch Formatted -> Raw -> Formatted preserving selection & CRLF/BOM */
    const char *needle = "Line 1";
    const char *pos = strstr(src, needle);
    assert(pos != NULL);
    size_t from = (size_t)(pos - src);
    size_t to   = from + strlen(needle);
    mp_editor_select_range(ed, from, to, false);

    size_t rfrom = 0, rto = 0;
    assert(mp_editor_get_selection_range(ed, &rfrom, &rto));
    assert(rfrom == from && rto == to);
    char *sel = mp_editor_get_selection_text(ed, NULL);
    assert(sel != NULL && strcmp(sel, "Line 1") == 0);
    free(sel);

    assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
    assert(mp_editor_mode(ed) == MP_MODE_RAW);
    assert(mp_editor_get_selection_range(ed, &rfrom, &rto));
    assert(rfrom == from && rto == to);

    assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
    assert(mp_editor_mode(ed) == MP_MODE_FORMATTED);
    assert(mp_editor_get_selection_range(ed, &rfrom, &rto));
    assert(rfrom == from && rto == to);

    body = mp_editor_get_body(ed, &out_len);
    assert(body != NULL && out_len == slen && memcmp(body, src, slen) == 0);
    free(body);

    /* Unfocused sidebar insert: append_after_sel = true (e.g. inline " = 42") */
    assert(mp_editor_insert_text(ed, " = 42", 5, true));
    body = mp_editor_get_body(ed, &out_len);
    assert(strstr(body, "Line 1 = 42\r\n") != NULL);
    assert((unsigned char)body[0] == 0xEF && (unsigned char)body[1] == 0xBB && (unsigned char)body[2] == 0xBF);
    free(body);

    /* Undo restores loaded state cleanly; second Undo stays at loaded state */
    mp_editor_undo(ed);
    body = mp_editor_get_body(ed, &out_len);
    assert(out_len == slen && memcmp(body, src, slen) == 0);
    free(body);
    mp_editor_undo(ed);
    body = mp_editor_get_body(ed, &out_len);
    assert(out_len == slen && memcmp(body, src, slen) == 0);
    free(body);
}

static void test_tabs_and_code_auto_indent(MpEditorView *ed) {
    const char *doc = "```c\nint main() {\n```\n";
    assert(mp_editor_set_body(ed, doc, strlen(doc), MP_MODE_RAW));
    HWND hwnd = mp_editor_hwnd(ed);

    /* Place caret right after '{' on line 2 */
    const char *brace = strchr(doc, '{');
    assert(brace != NULL);
    size_t pos = (size_t)(brace - doc) + 1;
    mp_editor_select_range(ed, pos, pos, false);

    /* Press Enter inside code block -> auto-indent with real '\t' */
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    char *body = mp_editor_get_body(ed, NULL);
    assert(body != NULL && strstr(body, "int main() {\n\t\n```") != NULL);
    free(body);

    /* Type '}' on indent-only line -> auto-outdents '\t' before '}' */
    SendMessageW(hwnd, WM_CHAR, (WPARAM)'}', 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body != NULL && strstr(body, "int main() {\n}\n```") != NULL);
    free(body);

    /* Test literal Tab insertion on normal line */
    assert(mp_editor_set_body(ed, "alpha", 5, MP_MODE_RAW));
    mp_editor_select_range(ed, 0, 0, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_TAB, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body != NULL && strcmp(body, "\talpha") == 0);
    free(body);
}

static void test_format_commands(MpEditorView *ed) {
    assert(mp_editor_set_body(ed, "hello world", 11, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 0, 5, false);

    mp_editor_format(ed, MP_FMT_BOLD);
    char *body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "**hello** world") == 0);
    free(body);

    /* Toggle bold off */
    mp_editor_format(ed, MP_FMT_BOLD);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "hello world") == 0);
    free(body);

    mp_editor_format(ed, MP_FMT_ITALIC);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "*hello* world") == 0);
    free(body);
    mp_editor_undo(ed);

    mp_editor_format(ed, MP_FMT_UNDERLINE);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "<u>hello</u> world") == 0);
    free(body);
    mp_editor_undo(ed);

    mp_editor_format(ed, MP_FMT_STRIKE);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "~~hello~~ world") == 0);
    free(body);
    mp_editor_undo(ed);

    mp_editor_format(ed, MP_FMT_INLINE_CODE);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "`hello` world") == 0);
    free(body);
    mp_editor_undo(ed);

    mp_editor_format(ed, MP_FMT_H2);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "## hello world") == 0);
    free(body);

    MpEditorStatus st;
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 2);

    mp_editor_format(ed, MP_FMT_TASK_LIST);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "- [ ] hello world") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.in_task_list == true);

    mp_editor_format(ed, MP_FMT_BLOCKQUOTE);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "> hello world") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.in_blockquote == true);

    mp_editor_format(ed, MP_FMT_PARAGRAPH);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "hello world") == 0);
    free(body);

    /* Apply link, read back link at caret, then break link */
    mp_editor_select_range(ed, 0, 5, false);
    assert(mp_editor_apply_link(ed, "hello", "https://example.com"));
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "[hello](https://example.com) world") == 0);
    free(body);

    mp_editor_select_range(ed, 2, 2, false);
    char *lbl = NULL, *href = NULL;
    assert(mp_editor_get_link_at_caret(ed, &lbl, &href));
    assert(lbl && strcmp(lbl, "hello") == 0);
    assert(href && strcmp(href, "https://example.com") == 0);
    free(lbl);
    free(href);

    mp_editor_format(ed, MP_FMT_BREAK_LINK);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "hello world") == 0);
    free(body);

    /* Table, HR, Code Block, HTML block commands */
    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    mp_editor_format(ed, MP_FMT_TABLE);
    body = mp_editor_get_body(ed, NULL);
    assert(strstr(body, "| Column 1 | Column 2 |") != NULL);
    free(body);

    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    mp_editor_format(ed, MP_FMT_HR);
    body = mp_editor_get_body(ed, NULL);
    assert(strstr(body, "---") != NULL);
    free(body);

    assert(mp_editor_set_body(ed, "x = 1", 5, MP_MODE_FORMATTED));
    mp_editor_select_all(ed);
    mp_editor_format(ed, MP_FMT_CODE_BLOCK);
    body = mp_editor_get_body(ed, NULL);
    assert(strstr(body, "```\nx = 1\n```") != NULL);
    free(body);

    assert(mp_editor_set_body(ed, "hi", 2, MP_MODE_FORMATTED));
    mp_editor_select_all(ed);
    mp_editor_format(ed, MP_FMT_HTML_BLOCK);
    body = mp_editor_get_body(ed, NULL);
    assert(strstr(body, "<div>\nhi\n</div>") != NULL);
    free(body);
}

static void test_live_links_and_callbacks(MpEditorView *ed, TestCbState *cbs) {
    const char *src = "Total: [$100](#markpad-cell-rev1) and tail";
    assert(mp_editor_set_body(ed, src, strlen(src), MP_MODE_FORMATTED));
    memset(cbs, 0, sizeof(*cbs));

    /* Select "tail" at end, then update live link text from spreadsheet */
    const char *tail = strstr(src, "tail");
    size_t tfrom = (size_t)(tail - src);
    mp_editor_select_range(ed, tfrom, tfrom + 4, false);

    assert(mp_editor_update_live_link_text(ed, "rev1", "$250.50"));
    /* Programmatic update from spreadsheet MUST NOT fire on_live_cell_edited! */
    assert(cbs->live_edit_count == 0);

    char *body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "Total: [$250.50](#markpad-cell-rev1) and tail") == 0);
    free(body);

    /* Selection on "tail" must remain preserved despite length delta! */
    char *sel = mp_editor_get_selection_text(ed, NULL);
    assert(sel && strcmp(sel, "tail") == 0);
    free(sel);

    /* Now edit inside the live cell label as a user -> MUST fire on_live_cell_edited! */
    mp_editor_select_range(ed, 8, 15, false); /* "$250.50" inside [$250.50](...) */
    assert(mp_editor_insert_text(ed, "$999", 4, false));
    assert(cbs->live_edit_count == 1);
    assert(strcmp(cbs->last_live_edit_id, "rev1") == 0);
    assert(strcmp(cbs->last_live_edit_text, "$999") == 0);
}

static void test_find_highlights_and_replace(MpEditorView *ed) {
    const char *src = "\xEF\xBB\xBF" "foo one\r\nfoo two\r\nfoo three";
    assert(mp_editor_set_body(ed, src, strlen(src), MP_MODE_RAW));

    size_t blen = 0;
    char *body = mp_editor_get_body(ed, &blen);
    MpFindOptions opts;
    memset(&opts, 0, sizeof(opts));
    MpFindResult res;
    mp_find_result_init(&res);
    assert(mp_find_matches(body, blen, "foo", 3, &opts, &res));
    assert(res.count == 3);

    mp_editor_set_find_highlights(ed, res.items, res.count, 1);
    force_paint(mp_editor_hwnd(ed));

    /* Replace single middle match */
    assert(mp_editor_replace_range(ed, res.items[1].start, res.items[1].end, "BAR", 3));
    char *after1 = mp_editor_get_body(ed, NULL);
    assert(strcmp(after1, "\xEF\xBB\xBF" "foo one\r\nBAR two\r\nfoo three") == 0);
    free(after1);
    free(body);
    mp_find_result_free(&res);

    /* Replace all remaining "foo" -> "QUX" */
    body = mp_editor_get_body(ed, &blen);
    mp_find_result_init(&res);
    assert(mp_find_matches(body, blen, "foo", 3, &opts, &res));
    assert(res.count == 2);
    size_t rep_n = mp_editor_replace_all(ed, res.items, res.count, "QUX", 3);
    assert(rep_n == 2);
    char *after2 = mp_editor_get_body(ed, NULL);
    assert(strcmp(after2, "\xEF\xBB\xBF" "QUX one\r\nBAR two\r\nQUX three") == 0);
    free(after2);
    free(body);
    mp_find_result_free(&res);

    /* Clear highlights -> zero overhead state */
    mp_editor_set_find_highlights(ed, NULL, 0, -1);
    force_paint(mp_editor_hwnd(ed));
}

static void type_ascii(HWND hwnd, const char *s) {
    for (size_t i = 0; s[i]; i++) {
        SendMessageW(hwnd, WM_CHAR, (WPARAM)(unsigned char)s[i], 0);
    }
}

static void test_markdown_input_rules_and_wysiwyg(MpEditorView *ed, TestCbState *cbs) {
    HWND hwnd = mp_editor_hwnd(ed);
    MpEditorStatus st;
    char *body = NULL;
    size_t rfrom = 0, rto = 0;

    /* 1. Typing '#' stays Paragraph; '# ' switches to H1; 'Hello' -> "# Hello" & STAYS H1! */
    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    force_paint(hwnd); /* exercises empty-document "Start writing..." placeholder */

    type_ascii(hwnd, "#");
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "#") == 0);
    free(body);

    type_ascii(hwnd, " ");
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);
    mp_editor_get_selection_range(ed, &rfrom, &rto);
    assert(rfrom == 2 && rto == 2);

    type_ascii(hwnd, "Hello");
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# Hello") == 0);
    free(body);

    /* 2. Smart VK_BACK at start of "# Hello" removes "# " cleanly -> "Hello" (Paragraph)! */
    mp_editor_select_range(ed, 2, 2, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "Hello") == 0);
    free(body);

    /* Smart VK_BACK on bullet, ordered, task, blockquote prefixes */
    assert(mp_editor_set_body(ed, "- item", 6, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 2, 2, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "item") == 0);
    free(body);

    assert(mp_editor_set_body(ed, "- [ ] task", 10, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "task") == 0);
    free(body);

    assert(mp_editor_set_body(ed, "> quote", 7, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 2, 2, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "quote") == 0);
    free(body);

    /* 3. Smart VK_RETURN on "- item" auto-continues "- "; VK_RETURN on empty "- " exits list! */
    assert(mp_editor_set_body(ed, "- item", 6, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "- item\n- ") == 0);
    free(body);

    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "- item\n") == 0);
    free(body);

    /* Ordered list & task list auto-continue + empty blockquote exit */
    assert(mp_editor_set_body(ed, "1. first", 8, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 8, 8, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "1. first\n2. ") == 0);
    free(body);

    assert(mp_editor_set_body(ed, "> ", 2, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 2, 2, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "") == 0);
    free(body);

    /* Opening code fence ```c + Enter auto-inserts closing fence & places caret inside */
    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    type_ascii(hwnd, "```c");
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "```c\n\n```") == 0);
    free(body);
    mp_editor_get_selection_range(ed, &rfrom, &rto);
    assert(rfrom == 5 && rto == 5);
    mp_editor_get_status(ed, &st);
    assert(st.in_code_block == true);

    /* List Tab indents by 2 spaces */
    assert(mp_editor_set_body(ed, "- item", 6, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_TAB, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "  - item") == 0);
    free(body);

    /* 4. Clicking MP_FMT_H1 on an empty doc sets "# " with caret at 2 -> typing "Title" stays H1! */
    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    mp_editor_format(ed, MP_FMT_H1);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# ") == 0);
    free(body);
    mp_editor_get_selection_range(ed, &rfrom, &rto);
    assert(rfrom == 2 && rto == 2);
    type_ascii(hwnd, "Title");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# Title") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);

    /* Toggling MP_FMT_PARAGRAPH on empty "# " cleanly clears back to "" */
    assert(mp_editor_set_body(ed, "# ", 2, MP_MODE_FORMATTED));
    mp_editor_format(ed, MP_FMT_PARAGRAPH);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "") == 0);
    free(body);

    /* 5. Code block hover/caret copy button fires on_toast("Copied code") */
    memset(cbs, 0, sizeof(*cbs));
    const char *code_doc = "```c\nint x = 42;\n```";
    assert(mp_editor_set_body(ed, code_doc, strlen(code_doc), MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false); /* caret inside code block -> shows overlay copy button */
    force_paint(hwnd);
    RECT crc;
    GetClientRect(hwnd, &crc);
    UINT dpi = mp_os_get_dpi(hwnd);
    int pad_x = (crc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(22, dpi) : mp_os_scale(40, dpi);
    int pad_y = (crc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(20, dpi) : mp_os_scale(24, dpi);
    int box_right = crc.right - pad_x;
    int box_top = pad_y + mp_os_scale(4, dpi);
    int copy_x = box_right - mp_os_scale(8, dpi) - mp_os_scale(12, dpi);
    int copy_y = box_top + mp_os_scale(8, dpi) + mp_os_scale(12, dpi);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(copy_x, copy_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(copy_x, copy_y));
    assert(cbs->toast_count == 1);
    assert(strcmp(cbs->last_toast, "Copied code") == 0);
}

static void test_flush_left_margins_wide_window(MpEditorView *ed, const MpFonts *fonts) {
    HWND hwnd = mp_editor_hwnd(ed);
    UINT dpi = mp_os_get_dpi(hwnd);
    int body_lh = measure_test_body_lh(hwnd, fonts->body, dpi);

    /* Resize to >= 1920px wide (and > 800dp at any DPI) to prove NO huge centered left margin! */
    int wide_w = mp_os_scale(1920, dpi);
    if (wide_w < 1920) wide_w = 1920;
    MoveWindow(hwnd, 0, 0, wide_w, 700, FALSE);

    assert(mp_editor_set_body(ed, "- [ ] Wide flush-left check", 27, MP_MODE_FORMATTED));
    force_paint(hwnd);

    /* pad_x MUST be 40dp (<= 48dp), NEVER centered at ~550dp! */
    int pad_x_wide = mp_os_scale(40, dpi);
    int pad_y_wide = mp_os_scale(24, dpi);
    assert(pad_x_wide <= mp_os_scale(48, dpi));

    /* Clicking old centered X (~550dp) MUST NOT toggle the checkbox */
    int old_centered_x = mp_os_scale(550, dpi) + mp_os_scale(7, dpi);
    int cb_y = pad_y_wide + body_lh / 2;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(old_centered_x, cb_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(old_centered_x, cb_y));
    char *body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "- [ ] Wide flush-left check") == 0);
    free(body);

    /* Clicking flush-left at 40dp + checkbox offset MUST toggle the checkbox! */
    int flush_cb_x = pad_x_wide + 2 + mp_os_scale(7, dpi);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(flush_cb_x, cb_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(flush_cb_x, cb_y));
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "- [x] Wide flush-left check") == 0);
    free(body);

    /* Also verify narrow (<= 800dp) uses compact 22dp / 20dp margins */
    int narrow_w = mp_os_scale(720, dpi);
    MoveWindow(hwnd, 0, 0, narrow_w, 600, FALSE);
    assert(mp_editor_set_body(ed, "- [ ] Narrow check", 18, MP_MODE_FORMATTED));
    force_paint(hwnd);
    int narrow_cb_x = mp_os_scale(22, dpi) + 2 + mp_os_scale(7, dpi);
    int narrow_cb_y = mp_os_scale(20, dpi) + body_lh / 2;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(narrow_cb_x, narrow_cb_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(narrow_cb_x, narrow_cb_y));
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "- [x] Narrow check") == 0);
    free(body);

    /* Restore default test window size */
    MoveWindow(hwnd, 0, 0, 820, 620, FALSE);
}

static void test_interactive_checkbox_zoom_wrap_and_unicode(MpEditorView *ed, const MpFonts *fonts,
                                                          TestCbState *cbs) {
    HWND hwnd = mp_editor_hwnd(ed);
    UINT dpi = mp_os_get_dpi(hwnd);
    int body_lh = measure_test_body_lh(hwnd, fonts->body, dpi);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int pad_x = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(22, dpi) : mp_os_scale(40, dpi);
    int pad_y = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(20, dpi) : mp_os_scale(24, dpi);
    memset(cbs, 0, sizeof(*cbs));

    /* Word wrap toggle & Ctrl+Wheel zoom callback */
    assert(mp_editor_word_wrap(ed) == true);
    mp_editor_set_word_wrap(ed, false);
    assert(mp_editor_word_wrap(ed) == false);
    mp_editor_set_word_wrap(ed, true);
    assert(mp_editor_word_wrap(ed) == true);

    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, WHEEL_DELTA), 0);
    assert(cbs->zoom_delta_sum == 10);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, (WORD)(-WHEEL_DELTA)), 0);
    assert(cbs->zoom_delta_sum == 0);

    /* UTF-16 surrogate pair input via WM_CHAR -> 4-byte UTF-8 rocket emoji */
    assert(mp_editor_set_body(ed, "Go ", 3, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 3, 3, false);
    SendMessageW(hwnd, WM_CHAR, 0xD83D, 0);
    SendMessageW(hwnd, WM_CHAR, 0xDE80, 0);
    char *body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "Go \xF0\x9F\x9A\x80") == 0);
    free(body);

    /* Task checkbox click toggles [ ] <-> [x] as an undoable edit */
    assert(mp_editor_set_body(ed, "- [ ] Ship native canvas", 24, MP_MODE_FORMATTED));
    force_paint(hwnd);
    int cb_x = pad_x + 2 + mp_os_scale(7, dpi);
    int cb_y = pad_y + body_lh / 2;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cb_x, cb_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(cb_x, cb_y));
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "- [x] Ship native canvas") == 0);
    free(body);
    mp_editor_undo(ed);
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, "- [ ] Ship native canvas") == 0);
    free(body);

    /* Ghost table row NEVER serializes on click alone, materializes ONLY when typed into! */
    const char *tbl = "| A | B |\n| --- | --- |\n| 1 | 2 |";
    assert(mp_editor_set_body(ed, tbl, strlen(tbl), MP_MODE_FORMATTED));
    force_paint(hwnd);
    int row_h = body_lh + mp_os_scale(10, dpi);
    int ghost_x = pad_x + mp_os_scale(20, dpi);
    int ghost_y = pad_y + mp_os_scale(4, dpi) + 2 * row_h + 2 + row_h / 2;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ghost_x, ghost_y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ghost_x, ghost_y));
    body = mp_editor_get_body(ed, NULL);
    assert(strcmp(body, tbl) == 0); /* Still unchanged — never serialized on navigation/click! */
    free(body);

    /* Now type 'X' into active ghost row -> materializes a real Markdown row! */
    SendMessageW(hwnd, WM_CHAR, (WPARAM)'X', 0);
    body = mp_editor_get_body(ed, NULL);
    assert(strstr(body, "| X |  |") != NULL);
    free(body);
}

static void test_large_file_virtualization(MpEditorView *ed) {
    /* Build a ~2.2 MB Markdown file and verify fast load + paint + mode switch! */
    MpBuf big;
    mp_buf_init(&big);
    const char *chunk = "## Section Heading\n\nParagraph with **bold**, *italic*, `code`, and [link](https://example.com) plus unicode \xF0\x9F\x9A\x80.\n\n";
    size_t clen = strlen(chunk);
    for (int i = 0; i < 18000; i++) {
        assert(mp_buf_push_bytes(&big, chunk, clen));
    }
    assert(big.len > 2000000u);

    DWORD t0 = GetTickCount();
    assert(mp_editor_set_body(ed, big.data, big.len, MP_MODE_FORMATTED));
    force_paint(mp_editor_hwnd(ed));
    assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
    force_paint(mp_editor_hwnd(ed));
    assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
    force_paint(mp_editor_hwnd(ed));
    DWORD elapsed = GetTickCount() - t0;
    printf("  [PERF] 2.2 MB load + 3 virtualized paints + 2 mode switches: %lu ms\n",
           (unsigned long)elapsed);
    assert(elapsed < 5000u);
    mp_buf_free(&big);
}

static void test_500_iter_gdi_leak_gate(HWND host, HINSTANCE hinst,
                                        const MpPalette *pal, const MpFonts *fonts) {
    const char *rich =
        "# Heading 1\n"
        "## Heading 2\n"
        "Paragraph with **bold**, *italic*, <u>under</u>, ~~strike~~, `code`, "
        "[web](https://example.com), [$42](#markpad-cell-k1), ![pic](https://x/a.png), "
        "Unicode \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x9A\x80.\n\n"
        "> Quoted text\n"
        "- [ ] Unchecked task\n"
        "- [x] Checked task\n"
        "1. Ordered item\n"
        "- Bullet item\n\n"
        "---\n\n"
        "```c\nint main(void) {\n\treturn 42; // ok\n}\n```\n\n"
        "| Name | Val |\n"
        "| --- | --- |\n"
        "| Alpha | [$10](#markpad-cell-a1) |\n\n"
        "<div>\nhtml block\n</div>\n";

    MpEditorView *ed = mp_editor_create(host, hinst, pal, fonts, NULL);
    assert(ed != NULL);
    HWND hwnd = mp_editor_hwnd(ed);
    MoveWindow(hwnd, 0, 0, 800, 600, FALSE);
    assert(mp_editor_set_body(ed, rich, strlen(rich), MP_MODE_FORMATTED));
    force_paint(hwnd);

    /* Warm up both modes + resizes so OS/Uniscribe caches settle, then measure baseline */
    for (int w = 0; w < 6; w++) {
        MoveWindow(hwnd, 0, 0, 600 + w * 20, 460 + w * 15, FALSE);
        mp_editor_switch_mode(ed, (w % 2 == 0) ? MP_MODE_RAW : MP_MODE_FORMATTED);
        force_paint(hwnd);
    }
    MoveWindow(hwnd, 0, 0, 640, 480, FALSE);
    mp_editor_switch_mode(ed, MP_MODE_FORMATTED);
    force_paint(hwnd);
    DWORD gdi_before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);

    for (int i = 0; i < 500; i++) {
        int w = 520 + (i % 7) * 40;
        int h = 380 + (i % 5) * 35;
        MoveWindow(hwnd, 0, 0, w, h, FALSE);
        if (i % 3 == 0) {
            mp_editor_switch_mode(ed, (i % 6 == 0) ? MP_MODE_RAW : MP_MODE_FORMATTED);
        }
        force_paint(hwnd);
    }

    /* Return to identical window size/mode as baseline so OS scrollbar state matches 1:1 */
    MoveWindow(hwnd, 0, 0, 640, 480, FALSE);
    mp_editor_switch_mode(ed, MP_MODE_FORMATTED);
    force_paint(hwnd);
    DWORD gdi_after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    printf("  [GDI] 500-iter paint/resize/mode-switch: before=%lu after=%lu delta=%ld\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after,
           (long)((int)gdi_after - (int)gdi_before));
    assert(gdi_after == gdi_before);

    mp_editor_destroy(ed);
    DWORD gdi_post_destroy = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    printf("  [GDI] after mp_editor_destroy: %lu (freed backbuffer DC+bitmap)\n",
           (unsigned long)gdi_post_destroy);
    assert(gdi_post_destroy <= gdi_after);
}

int main(void) {
    mp_os_init();
    HINSTANCE hinst = GetModuleHandleW(NULL);
    HWND host = create_test_host(hinst);
    assert(host != NULL);

    MpPalette pal;
    mp_theme_get_palette(MP_THEME_DARK, &pal);
    MpFonts fonts;
    mp_fonts_init(&fonts, mp_os_get_dpi(host), 100);

    TestCbState cbs_state;
    memset(&cbs_state, 0, sizeof(cbs_state));
    MpEditorCallbacks cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.user_data           = &cbs_state;
    cbs.on_change           = cb_on_change;
    cbs.on_selection        = cb_on_selection;
    cbs.on_scroll           = cb_on_scroll;
    cbs.on_zoom             = cb_on_zoom;
    cbs.on_live_cell_edited = cb_on_live_edited;
    cbs.on_live_cell_clicked = cb_on_live_clicked;
    cbs.on_link_clicked     = cb_on_link_clicked;
    cbs.on_toast            = cb_on_toast;

    MpEditorView *ed = mp_editor_create(host, hinst, &pal, &fonts, &cbs);
    assert(ed != NULL);
    MoveWindow(mp_editor_hwnd(ed), 0, 0, 820, 620, FALSE);

    test_load_undo_guard_and_crlf_bom(ed);
    test_tabs_and_code_auto_indent(ed);
    test_format_commands(ed);
    test_markdown_input_rules_and_wysiwyg(ed, &cbs_state);
    test_flush_left_margins_wide_window(ed, &fonts);
    test_live_links_and_callbacks(ed, &cbs_state);
    test_find_highlights_and_replace(ed);
    test_interactive_checkbox_zoom_wrap_and_unicode(ed, &fonts, &cbs_state);
    test_large_file_virtualization(ed);

    mp_editor_destroy(ed);

    test_500_iter_gdi_leak_gate(host, hinst, &pal, &fonts);

    mp_fonts_free(&fonts);
    DestroyWindow(host);

    printf("test_editor_view: ALL PASSED\n");
    return 0;
}
