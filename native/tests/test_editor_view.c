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
    int  send_calc_count;
    int  eval_inline_count;
    int  send_sheet_count;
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
static void cb_on_send_calc(void *ud) { ((TestCbState *)ud)->send_calc_count++; }
static void cb_on_eval_inline(void *ud) { ((TestCbState *)ud)->eval_inline_count++; }
static void cb_on_send_sheet(void *ud) { ((TestCbState *)ud)->send_sheet_count++; }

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
    int h = tm.tmHeight + tm.tmExternalLeading + mp_os_scale(4, dpi);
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
    int pad_x = (crc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(22, dpi) : mp_os_scale(38, dpi);
    int pad_y = (crc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(20, dpi) : mp_os_scale(22, dpi);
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

    /* pad_x MUST be 38dp (<= 48dp), NEVER centered at ~550dp! */
    int pad_x_wide = mp_os_scale(38, dpi);
    int pad_y_wide = mp_os_scale(22, dpi);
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
    int pad_x = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(22, dpi) : mp_os_scale(38, dpi);
    int pad_y = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(20, dpi) : mp_os_scale(22, dpi);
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

    /* Ghost table row ONLY appears when focused + caret inside table; NEVER serializes on click alone! */
    const char *tbl = "| A | B |\n| --- | --- |\n| 1 | 2 |";
    assert(mp_editor_set_body(ed, tbl, strlen(tbl), MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 2, 2, false); /* caret inside cell A */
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
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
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

/* Captures hwnd via PrintWindow into a 32-bit DIB and returns the leftmost X
 * pixel matching `target_color` within [y0..y1), or -1 if not found. */
static int find_color_x_in_window(HWND hwnd, COLORREF target_color, int y0, int y1) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return -1;
    if (y0 < 0) y0 = 0;
    if (y1 > h) y1 = h;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h; /* top-down */
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC scr = GetDC(NULL);
    HDC mem = CreateCompatibleDC(scr);
    HBITMAP dib = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(mem, dib);

    PrintWindow(hwnd, mem, PW_CLIENTONLY);

    int found_x = -1;
    if (bits) {
        const uint32_t *px = (const uint32_t *)bits;
        BYTE tr = GetRValue(target_color);
        BYTE tg = GetGValue(target_color);
        BYTE tb = GetBValue(target_color);
        for (int x = 0; x < w && found_x < 0; x++) {
            int col_hits = 0;
            for (int y = y0; y < y1; y++) {
                uint32_t p = px[(size_t)y * (size_t)w + (size_t)x];
                BYTE pb = (BYTE)(p & 0xFFu);
                BYTE pg = (BYTE)((p >> 8) & 0xFFu);
                BYTE pr = (BYTE)((p >> 16) & 0xFFu);
                if (pr == tr && pg == tg && pb == tb) col_hits++;
            }
            if (col_hits >= 4) found_x = x;
        }
    }

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);
    return found_x;
}

static void test_p0_1_heading_navigation_and_caret(MpEditorView *ed, const MpPalette *pal) {
    HWND hwnd = mp_editor_hwnd(ed);
    MpEditorStatus st;
    char *body = NULL;
    size_t rf = 0, rt = 0;

    /* 1. Type "# Hello", Enter, Up, 'X' -> MUST produce "# XHello" (stays H1!) */
    assert(mp_editor_set_body(ed, "", 0, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    type_ascii(hwnd, "# Hello");
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);

    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    SendMessageW(hwnd, WM_KEYDOWN, VK_UP, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2); /* At 'H' (c_off), NEVER 0! */

    int cx_after_up = find_color_x_in_window(hwnd, pal->accent, 0, 120);
    assert(cx_after_up >= 0); /* Caret MUST be visible! */

    type_ascii(hwnd, "X");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# XHello\n") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);

    /* 2. VK_HOME on "# Hello": NEVER toggles back to 0 when already at c_off! */
    assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 7, 7, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_HOME, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2);
    /* Press Home AGAIN at c_off: MUST stay at 2! */
    SendMessageW(hwnd, WM_KEYDOWN, VK_HOME, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2);
    assert(find_color_x_in_window(hwnd, pal->accent, 0, 120) >= 0);

    /* 3. VK_LEFT / VK_DOWN / Ctrl+Left never step into hidden "# " prefix */
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2);

    assert(mp_editor_set_body(ed, "# First\n# Second", 16, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 10, 10, false); /* 'S' on line 1 (c_off = 10) */
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 7 && rt == 7); /* End of "# First", NEVER inside "# " */

    /* VK_DOWN from start of line 0 ("# First") to line 1 ("# Second") lands at c_off (10) */
    mp_editor_select_range(ed, 2, 2, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_DOWN, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 10 && rt == 10);

    /* Ctrl+Left on "# Hello World" and "- [ ]   Task" never lands inside hidden prefix */
    {
        BYTE orig_kb[256], ctrl_kb[256];
        GetKeyboardState(orig_kb);
        memcpy(ctrl_kb, orig_kb, sizeof(ctrl_kb));
        ctrl_kb[VK_CONTROL] = 0x80;
        SetKeyboardState(ctrl_kb);

        assert(mp_editor_set_body(ed, "# Hello World", 13, MP_MODE_FORMATTED));
        mp_editor_select_range(ed, 2, 2, false);
        SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 2 && rt == 2); /* stays at c_off, NEVER 0 */

        assert(mp_editor_set_body(ed, "- [ ]   Task", 12, MP_MODE_FORMATTED));
        mp_editor_select_range(ed, 8, 8, false);
        SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 6 && rt == 6); /* clamped to c_off = 6, NEVER inside "- [ ] " */

        SetKeyboardState(orig_kb);
    }

    /* 4. Triple-click on "# Hello" selects [2..7] ("Hello"), NOT [0..7] */
    assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    force_paint(hwnd);
    UINT dpi = mp_os_get_dpi(hwnd);
    int tx = mp_os_scale(38, dpi) + mp_os_scale(10, dpi);
    int ty = mp_os_scale(22, dpi) + mp_os_scale(14, dpi);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(tx, ty));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(tx, ty));
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(tx, ty));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(tx, ty));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(tx, ty));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(tx, ty));
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 7);
    type_ascii(hwnd, "World");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# World") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);

    /* 5. Delete-join from blank line above "# Hello" clamps caret >= c_off */
    assert(mp_editor_set_body(ed, "\n# Hello", 8, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 0, 0, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_DELETE, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2);
    type_ascii(hwnd, "Y");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# YHello") == 0);
    free(body);

    /* 6. Defensive paint clamp: even if caret is forced to 0 on "# Hello", caret STILL renders! */
    assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 0, 0, false);
    assert(find_color_x_in_window(hwnd, pal->accent, 0, 120) >= 0);

    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
}

static void test_p1_2_inline_delimiters_and_combined_marks(MpEditorView *ed, const MpPalette *pal) {
    HWND hwnd = mp_editor_hwnd(ed);
    char *body = NULL;
    size_t rf = 0, rt = 0;

    /* 1. Caret inside opening/closing "**" on "Hello **world**!" NEVER teleports to EOL */
    const char *doc = "Hello **world**!";
    assert(mp_editor_set_body(ed, doc, strlen(doc), MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);

    mp_editor_select_range(ed, 6, 6, false);
    int cx6 = find_color_x_in_window(hwnd, pal->accent, 0, 100);
    mp_editor_select_range(ed, 7, 7, false);
    int cx7 = find_color_x_in_window(hwnd, pal->accent, 0, 100);
    mp_editor_select_range(ed, 8, 8, false);
    int cx8 = find_color_x_in_window(hwnd, pal->accent, 0, 100);
    mp_editor_select_range(ed, 16, 16, false);
    int cx_eol = find_color_x_in_window(hwnd, pal->accent, 0, 100);
    assert(cx6 >= 0 && cx7 >= 0 && cx8 >= 0 && cx_eol > cx6 + 20);
    assert(abs(cx7 - cx6) <= 2);
    assert(abs(cx8 - cx6) <= 2);

    /* 2. VK_RIGHT / VK_LEFT skip hidden "**" cleanly (1 visual char per keypress) */
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RIGHT, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 9 && rt == 9); /* skipped "**" + stepped over 'w' */

    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 8 && rt == 8); /* before 'w' */

    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, 0);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 5 && rt == 5); /* skipped "**" + stepped before ' ' */

    /* 3. Single-char VK_BACK after closing "**" deletes 'd' -> "Hello **worl**!", NEVER "**world*!" */
    mp_editor_select_range(ed, 15, 15, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "Hello **worl**!") == 0);
    free(body);

    /* 4. Empty wrapper cleanup when last visible char is deleted */
    assert(mp_editor_set_body(ed, "Hello **a**!", 12, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 11, 11, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "Hello !") == 0);
    free(body);

    assert(mp_editor_set_body(ed, "Hello <u>a</u>!", 15, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 14, 14, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "Hello !") == 0);
    free(body);

    assert(mp_editor_set_body(ed, "Hello ~~a~~!", 12, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_DELETE, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "Hello !") == 0);
    free(body);

    /* Guard: deleting space between adjacent "**a** **b**" MUST NOT corrupt adjacent "**" */
    assert(mp_editor_set_body(ed, "**a** **b**", 11, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 6, 6, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "**a****b**") == 0);
    free(body);

    /* 5. Bold link & heading underline/strike paint cleanly without dropping marks */
    const char *combo = "# <u>Head</u> ~~Del~~\n[**bold**](https://example.com)";
    assert(mp_editor_set_body(ed, combo, strlen(combo), MP_MODE_FORMATTED));
    force_paint(hwnd);
    /* Bold link renders in accent color (verify accent pixels exist on line 2) */
    assert(find_color_x_in_window(hwnd, pal->accent, 20, 200) >= 0);

    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
}

static void test_p1_3_heading_enter_at_start(MpEditorView *ed) {
    HWND hwnd = mp_editor_hwnd(ed);
    MpEditorStatus st;
    char *body = NULL;
    size_t rf = 0, rt = 0;

    assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_FORMATTED));
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 2 && rt == 2); /* visual start 'H' */

    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "\n# Hello") == 0);
    free(body);
    mp_editor_get_selection_range(ed, &rf, &rt);
    assert(rf == 3 && rt == 3); /* caret stays before 'H' on "# Hello" */
    mp_editor_get_status(ed, &st);
    assert(st.active_heading == 1);

    /* Undo restores cleanly */
    mp_editor_undo(ed);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "# Hello") == 0);
    free(body);
}

static void test_p1_4_and_p1_5_formatted_find_and_status(MpEditorView *ed) {
    MpFindOptions opts;
    memset(&opts, 0, sizeof(opts));
    MpFindResult res;
    MpEditorStatus st;

    /* P1-4: Formatted Find searches visible text only */
    const char *doc = "# **Launch** Notes\nTotal: [$100](#markpad-cell-rev1)";
    assert(mp_editor_set_body(ed, doc, strlen(doc), MP_MODE_FORMATTED));

    mp_find_result_init(&res);
    assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
    assert(res.count == 1);
    assert(res.items[0].start == 4 && res.items[0].end == 18); /* "Launch** Notes" */
    mp_find_result_free(&res);

    /* Hidden live-cell link URL MUST NOT match in Formatted mode! */
    mp_find_result_init(&res);
    assert(mp_editor_find_matches(ed, "markpad-cell", 12, &opts, &res));
    assert(res.count == 0);
    mp_find_result_free(&res);

    /* Live-cell visible label DOES match and maps ONLY to the label bytes! */
    mp_find_result_init(&res);
    assert(mp_editor_find_matches(ed, "$100", 4, &opts, &res));
    assert(res.count == 1);
    assert(memcmp(doc + res.items[0].start, "$100", 4) == 0);
    mp_find_result_free(&res);

    /* In Raw mode, "markpad-cell" DOES match raw text */
    assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
    mp_find_result_init(&res);
    assert(mp_editor_find_matches(ed, "markpad-cell", 12, &opts, &res));
    assert(res.count == 1);
    mp_find_result_free(&res);

    /* P1-5: "# Hello World" -> 11 chars / 2 words / Col 1 in Formatted; 13 / 3 / Col 3 in Raw */
    assert(mp_editor_set_body(ed, "# Hello World", 13, MP_MODE_FORMATTED));
    mp_editor_get_status(ed, &st);
    assert(st.chars == 11);
    assert(st.words == 2);
    assert(st.lines == 1);
    assert(st.caret_line == 1);
    assert(st.caret_col == 1);

    assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
    mp_editor_get_status(ed, &st);
    assert(st.chars == 13);
    assert(st.words == 3);
    assert(st.caret_col == 3);

    assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
    mp_editor_get_status(ed, &st);
    assert(st.chars == 11);
    assert(st.words == 2);
    assert(st.caret_col == 1);

    /* Inline delimiters excluded from visible status & column */
    assert(mp_editor_set_body(ed, "Hello **world**!", 16, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 9, 9, false); /* after 'w' */
    mp_editor_get_status(ed, &st);
    assert(st.chars == 12);
    assert(st.words == 2);
    assert(st.caret_col == 8);
}

static void test_p2_editor_polish(MpEditorView *ed) {
    HWND hwnd = mp_editor_hwnd(ed);
    MpFindOptions opts;
    memset(&opts, 0, sizeof(opts));
    MpFindResult res;
    MpEditorStatus st;
    char *sel = NULL;
    char *body = NULL;
    size_t slen = 0, rf = 0, rt = 0;

    /* P2-A: mp_editor_get_selection_text projects through visible text in Formatted mode,
     * and preserves raw Markdown verbatim in Raw mode. */
    {
        const char *live_expr = "[1815](#markpad-cell-c1) * 2";
        assert(mp_editor_set_body(ed, live_expr, strlen(live_expr), MP_MODE_FORMATTED));
        mp_editor_select_range(ed, 0, strlen(live_expr), false);
        sel = mp_editor_get_selection_text(ed, &slen);
        assert(sel && slen == 8 && strcmp(sel, "1815 * 2") == 0);
        free(sel);

        /* Starting inside live label byte 1 also returns clean visible text */
        mp_editor_select_range(ed, 1, strlen(live_expr), false);
        sel = mp_editor_get_selection_text(ed, &slen);
        assert(sel && slen == 8 && strcmp(sel, "1815 * 2") == 0);
        free(sel);

        assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
        mp_editor_select_range(ed, 0, strlen(live_expr), false);
        sel = mp_editor_get_selection_text(ed, &slen);
        assert(sel && slen == strlen(live_expr) && strcmp(sel, live_expr) == 0);
        free(sel);

        const char *bold_expr = "**1250** * 2";
        assert(mp_editor_set_body(ed, bold_expr, strlen(bold_expr), MP_MODE_FORMATTED));
        mp_editor_select_range(ed, 0, strlen(bold_expr), false);
        sel = mp_editor_get_selection_text(ed, &slen);
        assert(sel && slen == 8 && strcmp(sel, "1250 * 2") == 0);
        free(sel);

        assert(mp_editor_switch_mode(ed, MP_MODE_RAW));
        mp_editor_select_range(ed, 0, strlen(bold_expr), false);
        sel = mp_editor_get_selection_text(ed, &slen);
        assert(sel && slen == strlen(bold_expr) && strcmp(sel, bold_expr) == 0);
        free(sel);
    }

    /* P2-B: Cross-delimiter Formatted Replace strips orphaned delimiters cleanly,
     * while single-run replacements preserve their surrounding marks. */
    {
        /* Starts inside ** and ends outside: "**Launch** Notes" -> "Release Plan" */
        assert(mp_editor_set_body(ed, "**Launch** Notes", 16, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        /* Single Undo cleanly restores original "**Launch** Notes" */
        mp_editor_undo(ed);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "**Launch** Notes") == 0);
        free(body);

        /* Heading prefix preserved when stripping orphaned **: "# **Launch** Notes" -> "# Release Plan" */
        assert(mp_editor_set_body(ed, "# **Launch** Notes", 18, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "# Release Plan") == 0);
        free(body);

        /* Starts outside and ends inside **: "Notes **Launch**" -> "Release Plan" */
        assert(mp_editor_set_body(ed, "Notes **Launch**", 16, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Notes Launch", 12, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        /* Crosses <u>, ~~, `, and two wrappers (**Launch** *Notes*) cleanly */
        assert(mp_editor_set_body(ed, "<u>Hello</u> world", 18, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Hello world", 11, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        assert(mp_editor_set_body(ed, "Notes ~~old~~", 13, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Notes old", 9, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        assert(mp_editor_set_body(ed, "`code` text", 11, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "code text", 9, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        assert(mp_editor_set_body(ed, "**Launch** *Notes*", 18, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan") == 0);
        free(body);

        /* Non-adjacent mid-run cross: "**Pre Launch** Notes" -> "Pre Release Plan" */
        assert(mp_editor_set_body(ed, "**Pre Launch** Notes", 20, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Release Plan", 12));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Pre Release Plan") == 0);
        free(body);

        /* Single-run replacement preserves surrounding marks: "**Title**" -> "**Header**" */
        assert(mp_editor_set_body(ed, "**Title**", 9, MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Title", 5, &opts, &res));
        assert(res.count == 1);
        assert(mp_editor_replace_range(ed, res.items[0].start, res.items[0].end, "Header", 6));
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "**Header**") == 0);
        free(body);

        /* Replace All across multiple cross-delimiter matches */
        const char *all_doc = "**Launch** Notes and **Launch** Notes";
        assert(mp_editor_set_body(ed, all_doc, strlen(all_doc), MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Launch Notes", 12, &opts, &res));
        assert(res.count == 2);
        assert(mp_editor_replace_all(ed, res.items, res.count, "Release Plan", 12) == 2);
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "Release Plan and Release Plan") == 0);
        free(body);

        /* Replace All single-run preserves marks */
        const char *all_single = "**Title** and **Title**";
        assert(mp_editor_set_body(ed, all_single, strlen(all_single), MP_MODE_FORMATTED));
        mp_find_result_init(&res);
        assert(mp_editor_find_matches(ed, "Title", 5, &opts, &res));
        assert(res.count == 2);
        assert(mp_editor_replace_all(ed, res.items, res.count, "Header", 6) == 2);
        mp_find_result_free(&res);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "**Header** and **Header**") == 0);
        free(body);
    }

    /* P2-C: Raw -> Formatted mode switch immediately clamps caret & anchor >= c_off */
    {
        assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_RAW));
        mp_editor_select_range(ed, 0, 0, false);
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 0 && rt == 0);

        assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 2 && rt == 2);

        /* Typing immediately keeps H1 intact! */
        type_ascii(hwnd, "X");
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "# XHello") == 0);
        free(body);
        mp_editor_get_status(ed, &st);
        assert(st.active_heading == 1);

        /* Raw selection [0..7] on "# Hello" clamps anchor to 2 while keeping caret at 7 */
        assert(mp_editor_set_body(ed, "# Hello", 7, MP_MODE_RAW));
        mp_editor_select_range(ed, 0, 7, false);
        assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 2 && rt == 7);
        type_ascii(hwnd, "World");
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "# World") == 0);
        free(body);
        mp_editor_get_status(ed, &st);
        assert(st.active_heading == 1);

        /* Task list raw col 0 -> Formatted clamps to c_off = 6 */
        assert(mp_editor_set_body(ed, "- [ ] Task", 10, MP_MODE_RAW));
        mp_editor_select_range(ed, 0, 0, false);
        assert(mp_editor_switch_mode(ed, MP_MODE_FORMATTED));
        mp_editor_get_selection_range(ed, &rf, &rt);
        assert(rf == 6 && rt == 6);
    }
}

static void test_parity_pass3_quotes_headings_lists_tables(MpEditorView *ed, const MpPalette *pal) {
    HWND hwnd = mp_editor_hwnd(ed);
    MpEditorStatus st;
    char *body = NULL;

    /* 1. Blockquote Enter continuation + double-Enter exit (1:1 Tiptap behavior) */
    assert(mp_editor_set_body(ed, "> First quote line", 18, MP_MODE_FORMATTED));
    SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
    mp_editor_select_range(ed, 18, 18, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> First quote line\n> ") == 0);
    free(body);
    type_ascii(hwnd, "Second");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> First quote line\n> Second") == 0);
    free(body);
    /* Enter once -> new quote line; Enter again on empty quote line -> inserts blank separator & exits cleanly! */
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> First quote line\n> Second\n\n") == 0);
    free(body);
    /* Typing immediately after double-Enter MUST stay outside blockquote (no lazy re-capture!) */
    type_ascii(hwnd, "Outside paragraph");
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> First quote line\n> Second\n\nOutside paragraph") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.in_blockquote == false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> First quote line\n> Second\n\nOutside paragraph\n") == 0);
    free(body);

    /* Nested blockquote Enter continues depth 2, empty Enter unwraps one level at a time, then exits */
    assert(mp_editor_set_body(ed, "> > Deep", 8, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 8, 8, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> > Deep\n> > ") == 0);
    free(body);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> > Deep\n> ") == 0);
    free(body);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> > Deep\n\n") == 0);
    free(body);
    type_ascii(hwnd, "Out");
    mp_editor_get_status(ed, &st);
    assert(st.in_blockquote == false);

    /* P2-1: Toolbar Table after single-Enter inside quote replaces empty "> " cleanly (no dangling "> ") */
    assert(mp_editor_set_body(ed, "> Quote heading", 15, MP_MODE_FORMATTED));
    mp_editor_select_range(ed, 15, 15, false);
    SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
    mp_editor_format(ed, MP_FMT_TABLE);
    body = mp_editor_get_body(ed, NULL);
    assert(body && strcmp(body, "> Quote heading\n| Column 1 | Column 2 |\n| --- | --- |\n|  |  |") == 0);
    free(body);
    mp_editor_get_status(ed, &st);
    assert(st.in_table == true && st.in_blockquote == true);

    /* 2. Lazy blockquote continuation: table immediately following > quote stays inside blockquote! */
    const char *q_tbl =
        "> That's a quote\n"
        "| column1 | Column 2 | column3 |\n"
        "| --- | --- | --- |\n"
        "| con | tents | of |\n"
        "| this | table | amirite |";
    assert(mp_editor_set_body(ed, q_tbl, strlen(q_tbl), MP_MODE_FORMATTED));
    const char *cell_p = strstr(q_tbl, "tents");
    assert(cell_p != NULL);
    size_t cell_off = (size_t)(cell_p - q_tbl);
    mp_editor_select_range(ed, cell_off, cell_off, false);
    mp_editor_get_status(ed, &st);
    assert(st.in_table == true);
    assert(st.in_blockquote == true);

    /* Blank line before table breaks blockquote cleanly */
    const char *sep_tbl =
        "> That's a quote\n\n"
        "| column1 | Column 2 |\n"
        "| --- | --- |\n"
        "| a | b |";
    assert(mp_editor_set_body(ed, sep_tbl, strlen(sep_tbl), MP_MODE_FORMATTED));
    const char *sep_p = strstr(sep_tbl, "column1");
    mp_editor_select_range(ed, (size_t)(sep_p - sep_tbl), (size_t)(sep_p - sep_tbl), false);
    mp_editor_get_status(ed, &st);
    assert(st.in_table == true);
    assert(st.in_blockquote == false);

    /* 3. Unfocused bullet list and blockquote bar MUST NOT paint bright green (pal.accent) pixels! */
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    assert(mp_editor_set_body(ed, "- bullet one\n- bullet two", 25, MP_MODE_FORMATTED));
    force_paint(hwnd);
    assert(find_color_x_in_window(hwnd, pal->accent, 0, 140) < 0);

    {
        const char *gq = "> grey quote line\n| c1 | c2 |\n| --- | --- |\n| a | b |";
        assert(mp_editor_set_body(ed, gq, strlen(gq), MP_MODE_FORMATTED));
        force_paint(hwnd);
        assert(find_color_x_in_window(hwnd, pal->accent, 0, 220) < 0);
    }

    /* 4. H2 MUST NOT paint a horizontal <hr> hairline (pal.line) below heading! */
    assert(mp_editor_set_body(ed, "## heading 2", 12, MP_MODE_FORMATTED));
    force_paint(hwnd);
    assert(find_color_x_in_window(hwnd, pal->line, 0, 140) < 0);

    /* 5. P1-2: Ghost table focus-loss clears ghost_active, and Enter/Back/Del/Tab/Esc NEVER corrupt real cells! */
    {
        const char *tbl = "| column1 | Column 2 |\n| --- | --- |\n| con | tents |";
        UINT dpi = mp_os_get_dpi(hwnd);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int pad_x = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(22, dpi) : mp_os_scale(38, dpi);
        int pad_y = (rc.right <= mp_os_scale(800, dpi)) ? mp_os_scale(20, dpi) : mp_os_scale(22, dpi);
        MpFonts tmp_f;
        mp_fonts_init(&tmp_f, dpi, 100);
        int body_lh = measure_test_body_lh(hwnd, tmp_f.body, dpi);
        mp_fonts_free(&tmp_f);
        int row_h = body_lh + mp_os_scale(10, dpi);
        int ghost_x = pad_x + mp_os_scale(20, dpi);
        int ghost_y = pad_y + mp_os_scale(4, dpi) + 2 * row_h + 2 + row_h / 2;

        /* P1-2a: click ghost cell -> WM_KILLFOCUS clears ghost_active so WM_CHAR does NOT materialize */
        assert(mp_editor_set_body(ed, tbl, strlen(tbl), MP_MODE_FORMATTED));
        SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
        mp_editor_select_range(ed, 42, 42, false); /* after "con" */
        force_paint(hwnd);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ghost_x, ghost_y));
        SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ghost_x, ghost_y));
        SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
        force_paint(hwnd);
        SendMessageW(hwnd, WM_CHAR, (WPARAM)'Z', 0);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strstr(body, "| Z |  |") == NULL);
        free(body);

        /* P1-2b: Backspace, Delete, Escape inside empty ghost cell leave real table untouched; Enter leaves table cleanly! */
        assert(mp_editor_set_body(ed, tbl, strlen(tbl), MP_MODE_FORMATTED));
        SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
        mp_editor_select_range(ed, 42, 42, false);
        force_paint(hwnd);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ghost_x, ghost_y));
        SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(ghost_x, ghost_y));
        SendMessageW(hwnd, WM_KEYDOWN, VK_BACK, 0);
        SendMessageW(hwnd, WM_KEYDOWN, VK_DELETE, 0);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, tbl) == 0);
        free(body);
        SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0);
        body = mp_editor_get_body(ed, NULL);
        assert(body && strcmp(body, "| column1 | Column 2 |\n| --- | --- |\n| con | tents |\n") == 0);
        free(body);
        SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    }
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
    DWORD gdi_before  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_before = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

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
    DWORD gdi_after  = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user_after = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    printf("  [GDI/USER] 500-iter paint/resize/mode-switch: GDI %lu->%lu (delta=%ld), USER %lu->%lu (delta=%ld)\n",
           (unsigned long)gdi_before, (unsigned long)gdi_after,
           (long)((int)gdi_after - (int)gdi_before),
           (unsigned long)user_before, (unsigned long)user_after,
           (long)((int)user_after - (int)user_before));
    assert(gdi_after == gdi_before);
    assert(user_after == user_before);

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
    cbs.on_send_to_calc     = cb_on_send_calc;
    cbs.on_eval_inline      = cb_on_eval_inline;
    cbs.on_send_to_sheet    = cb_on_send_sheet;

    MpEditorView *ed = mp_editor_create(host, hinst, &pal, &fonts, &cbs);
    assert(ed != NULL);
    MoveWindow(mp_editor_hwnd(ed), 0, 0, 820, 620, FALSE);

    test_load_undo_guard_and_crlf_bom(ed);
    test_tabs_and_code_auto_indent(ed);
    test_format_commands(ed);
    test_markdown_input_rules_and_wysiwyg(ed, &cbs_state);
    test_p0_1_heading_navigation_and_caret(ed, &pal);
    test_p1_2_inline_delimiters_and_combined_marks(ed, &pal);
    test_p1_3_heading_enter_at_start(ed);
    test_p1_4_and_p1_5_formatted_find_and_status(ed);
    test_p2_editor_polish(ed);
    test_parity_pass3_quotes_headings_lists_tables(ed, &pal);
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
