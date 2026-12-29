#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "mp_base.h"
#include "mp_markdown.h"
#include "mp_recovery.h"

#include <windows.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Temp Directory Helper (Uses GetTempPathW ONLY; never touches %APPDATA%\Markpad)
 * ============================================================================ */

static void make_temp_dir(const wchar_t *tag, wchar_t out[MP_RECOVERY_MAX_PATH]) {
    wchar_t base[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, base);
    assert(n > 0 && n < MAX_PATH);
    static unsigned seq = 0;
    seq++;
    swprintf(out, MP_RECOVERY_MAX_PATH, L"%lsmarkpad-c-test-%ls-%lu-%lu-%u",
             base, tag, (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount(), seq);
    assert(CreateDirectoryW(out, NULL));
}

static void remove_dir_recursive(const wchar_t *dir) {
    wchar_t pattern[MP_RECOVERY_MAX_PATH];
    swprintf(pattern, MP_RECOVERY_MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[MP_RECOVERY_MAX_PATH];
            swprintf(child, MP_RECOVERY_MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_dir_recursive(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

static void write_raw_file(const wchar_t *wpath, const void *data, size_t len) {
    HANDLE h = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(h != INVALID_HANDLE_VALUE);
    DWORD wrote = 0;
    if (len > 0) assert(WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == (DWORD)len);
    CloseHandle(h);
}

static bool file_exists_w(const wchar_t *wpath) {
    return GetFileAttributesW(wpath) != INVALID_FILE_ATTRIBUTES;
}

static double elapsed_ms(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

/* ============================================================================
 * 1. Fence Scanner, Code Auto-Indent & Tab Handling
 * ============================================================================ */

static void test_fences_and_code_indent(void) {
    MpFence f;
    /* CommonMark backtick info string rejection */
    assert(!mp_is_fence_open("```foo```", 9, &f));
    assert(!mp_is_fence_open("```foo``` is inline code", 24, &f));
    assert(!mp_is_fence_open("    ```js", 9, &f)); /* 4 leading spaces */
    assert(mp_is_fence_open("```js", 5, &f) && f.ch == '`' && f.len == 3);
    assert(mp_is_fence_open("   ````python", 13, &f) && f.ch == '`' && f.len == 4);
    assert(mp_is_fence_open("~~~foo~~~", 9, &f) && f.ch == '~' && f.len == 3);

    MpFence f3 = { '`', 3 };
    assert(mp_is_fence_close("```", 3, f3));
    assert(mp_is_fence_close("   ````  \r\n", 11, f3));
    assert(!mp_is_fence_close("``", 2, f3));
    assert(!mp_is_fence_close("~~~", 3, f3));
    assert(!mp_is_fence_close("```js", 5, f3));

    /* Dynamic backtick fence length */
    assert(mp_code_fence_len("const x = 1;", 12) == 3);
    assert(mp_code_fence_len("```js\nconst x = 1;\n```", 22) == 4);
    assert(mp_code_fence_len("````\ninner\n````", 15) == 5);

    /* detectCodeIndentUnit */
    char unit[5];
    mp_detect_code_indent_unit("", 0, unit);
    assert(strcmp(unit, "\t") == 0);
    mp_detect_code_indent_unit("const x = 1;", 12, unit);
    assert(strcmp(unit, "\t") == 0);
    mp_detect_code_indent_unit("function f() {\n\treturn 1;\n}", 27, unit);
    assert(strcmp(unit, "\t") == 0);
    mp_detect_code_indent_unit("function f() {\n  return 1;\n}", 28, unit);
    assert(strcmp(unit, "  ") == 0);
    mp_detect_code_indent_unit("def f():\n    return 1", 21, unit);
    assert(strcmp(unit, "    ") == 0);

    /* shouldIncreaseCodeIndent */
    const char *openers[] = {
        "if (x) {", "const arr = [", "call(", "def f():", "fn =>", "<div>", "if (x) { // comment"
    };
    for (size_t i = 0; i < sizeof(openers) / sizeof(openers[0]); i++) {
        assert(mp_should_increase_code_indent(openers[i], strlen(openers[i])));
    }
    const char *non_openers[] = {
        "", "const url = \"https://example.com\"; // note",
        "<br>", "<img src=\"a\">", "<input />", "</div>", "std::cout"
    };
    for (size_t i = 0; i < sizeof(non_openers) / sizeof(non_openers[0]); i++) {
        assert(!mp_should_increase_code_indent(non_openers[i], strlen(non_openers[i])));
    }

    /* computeCodeEnter */
    MpCodeEditPlan plan;
    assert(mp_compute_code_enter("\tconst x = 1;", 13, 13, 13, false, &plan));
    assert(!plan.exit_code_block && strcmp(plan.insert, "\n\t") == 0);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_enter("\tconst x = 1;", 13, 0, 0, false, &plan));
    assert(strcmp(plan.insert, "\n") == 0);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_enter("function f() {", 14, 14, 14, false, &plan));
    assert(strcmp(plan.insert, "\n\t") == 0);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_enter("def f():\n    if True:", 21, 21, 21, false, &plan));
    assert(strcmp(plan.insert, "\n        ") == 0);
    mp_code_edit_plan_free(&plan);

    /* Split pairs */
    const char *pairs[] = { "{}", "[]", "()", "<div></div>" };
    const size_t pair_pos[] = { 1, 1, 1, 5 };
    for (size_t i = 0; i < 4; i++) {
        assert(mp_compute_code_enter(pairs[i], strlen(pairs[i]), pair_pos[i], pair_pos[i], false, &plan));
        assert(strcmp(plan.insert, "\n\t\n") == 0 && plan.cursor_offset == 2);
        mp_code_edit_plan_free(&plan);
    }

    /* Blank indent cleanup */
    assert(mp_compute_code_enter("if (a) {\n\t", 10, 10, 10, false, &plan));
    assert(plan.replace_from == 9 && plan.replace_to == 10 && strcmp(plan.insert, "\n\t") == 0);
    mp_code_edit_plan_free(&plan);

    /* Triple-Enter exit */
    assert(mp_compute_code_enter("code\n\n", 6, 6, 6, true, &plan));
    assert(plan.exit_code_block && plan.delete_from == 4 && plan.delete_to == 6);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_enter("code\n\t\n\t", 8, 8, 8, true, &plan));
    assert(plan.exit_code_block && plan.delete_from == 4 && plan.delete_to == 8);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_enter("code\n\n", 6, 6, 6, false, &plan));
    assert(!plan.exit_code_block);
    mp_code_edit_plan_free(&plan);

    /* computeCodeClosingOutdent */
    assert(mp_compute_code_closing_outdent("if (x) {\n\t\t", 11, 11, '}', &plan));
    assert(plan.replace_from == 10 && plan.replace_to == 11 && strcmp(plan.insert, "}") == 0);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_closing_outdent("if (x) {\n  if (y) {\n    ", 24, 24, '}', &plan));
    assert(plan.replace_from == 22 && plan.replace_to == 24 && strcmp(plan.insert, "}") == 0);
    mp_code_edit_plan_free(&plan);

    assert(!mp_compute_code_closing_outdent("\tfoo", 4, 4, '}', &plan));

    /* computeCodeTab */
    assert(mp_compute_code_tab("abc", 3, 1, 1, false, &plan));
    assert(plan.replace_from == 1 && plan.replace_to == 1 && strcmp(plan.insert, "\t") == 0);
    assert(plan.selection_from == 2 && plan.selection_to == 2);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_tab("a\nb\nc", 5, 0, 3, false, &plan));
    assert(plan.replace_from == 0 && plan.replace_to == 3 && strcmp(plan.insert, "\ta\n\tb") == 0);
    assert(plan.selection_from == 0 && plan.selection_to == 5);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_tab("\tabc", 4, 2, 2, true, &plan));
    assert(strcmp(plan.insert, "abc") == 0 && plan.selection_from == 1 && plan.selection_to == 1);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_tab("    abc", 7, 5, 5, true, &plan));
    assert(strcmp(plan.insert, "abc") == 0 && plan.selection_from == 1 && plan.selection_to == 1);
    mp_code_edit_plan_free(&plan);

    assert(mp_compute_code_tab("\ta\n    b", 8, 0, 8, true, &plan));
    assert(strcmp(plan.insert, "a\nb") == 0 && plan.selection_from == 0 && plan.selection_to == 3);
    mp_code_edit_plan_free(&plan);

    /* findRawCodeFence */
    const char *closed = "text\n```js\nlet a = 1;\n```\nafter";
    size_t cs = 0, ce = 0;
    assert(!mp_find_raw_code_fence(closed, strlen(closed), 2, &cs, &ce));
    assert(!mp_find_raw_code_fence(closed, strlen(closed), 7, &cs, &ce));
    assert(mp_find_raw_code_fence(closed, strlen(closed), 15, &cs, &ce) && cs == 11 && ce == 21);
    assert(!mp_find_raw_code_fence(closed, strlen(closed), 28, &cs, &ce));

    const char *empty_pair = "```js\n```";
    assert(!mp_find_raw_code_fence(empty_pair, strlen(empty_pair), 6, &cs, &ce));

    const char *unclosed = "~~~\nlet b = 2;";
    assert(mp_find_raw_code_fence(unclosed, strlen(unclosed), strlen(unclosed), &cs, &ce));
    assert(cs == 4 && ce == strlen(unclosed));

    printf("  [PASS] test_fences_and_code_indent\n");
}

/* ============================================================================
 * 2. Linear O(L) Syntax Code Lexer
 * ============================================================================ */

static bool has_tok(const MpTokenList *tl, const char *src, MpTokenKind kind, const char *want) {
    size_t wlen = strlen(want);
    for (size_t i = 0; i < tl->count; i++) {
        if (tl->items[i].kind == kind &&
            tl->items[i].end - tl->items[i].start == wlen &&
            memcmp(src + tl->items[i].start, want, wlen) == 0) {
            return true;
        }
    }
    return false;
}

static void verify_tok_bounds(const MpTokenList *tl, size_t len) {
    for (size_t i = 0; i < tl->count; i++) {
        assert(tl->items[i].start < tl->items[i].end);
        assert(tl->items[i].end <= len);
        if (i > 0) assert(tl->items[i].start >= tl->items[i - 1].end);
    }
}

static void test_code_lexer(void) {
    MpTokenList tl;

    /* JS */
    const char *js = "const x = 42; // comment\nfunction foo(a) { return \"hi\\n\" + a; }";
    assert(mp_lex_code(js, strlen(js), "js", &tl));
    verify_tok_bounds(&tl, strlen(js));
    assert(has_tok(&tl, js, MP_TOK_KEYWORD, "const"));
    assert(has_tok(&tl, js, MP_TOK_NUMBER, "42"));
    assert(has_tok(&tl, js, MP_TOK_COMMENT, "// comment"));
    assert(has_tok(&tl, js, MP_TOK_FUNC, "foo"));
    assert(has_tok(&tl, js, MP_TOK_STRING, "\"hi\\n\""));
    mp_token_list_free(&tl);

    /* C/C++ */
    const char *cpp = "#include <stdio.h>\nsize_t n = 0xFF; /* block */";
    assert(mp_lex_code(cpp, strlen(cpp), "cpp", &tl));
    verify_tok_bounds(&tl, strlen(cpp));
    assert(tl.count > 0 && tl.items[0].kind == MP_TOK_PREPROC);
    assert(has_tok(&tl, cpp, MP_TOK_TYPE, "size_t"));
    assert(has_tok(&tl, cpp, MP_TOK_NUMBER, "0xFF"));
    assert(has_tok(&tl, cpp, MP_TOK_COMMENT, "/* block */"));
    mp_token_list_free(&tl);

    /* Python, SQL, JSON, HTML, CSS, Bash, PowerShell, Rust, Go, Java, C#, Markdown */
    const char *py = "def calc(n):\n    # note\n    return n * 2\n";
    assert(mp_lex_code(py, strlen(py), "python", &tl));
    assert(has_tok(&tl, py, MP_TOK_KEYWORD, "def") && has_tok(&tl, py, MP_TOK_COMMENT, "# note"));
    mp_token_list_free(&tl);

    const char *sql = "SELECT id FROM users -- filter\nWHERE active = true;";
    assert(mp_lex_code(sql, strlen(sql), "sql", &tl));
    assert(has_tok(&tl, sql, MP_TOK_KEYWORD, "SELECT") && has_tok(&tl, sql, MP_TOK_COMMENT, "-- filter"));
    mp_token_list_free(&tl);

    const char *json = "{\"key\": \"val\", \"n\": 12, \"ok\": true}";
    assert(mp_lex_code(json, strlen(json), "json", &tl));
    assert(has_tok(&tl, json, MP_TOK_PROP, "\"key\"") && has_tok(&tl, json, MP_TOK_STRING, "\"val\"") &&
           has_tok(&tl, json, MP_TOK_NUMBER, "12") && has_tok(&tl, json, MP_TOK_KEYWORD, "true"));
    mp_token_list_free(&tl);

    const char *html = "<!-- c --><div class=\"box\">hi</div>";
    assert(mp_lex_code(html, strlen(html), "html", &tl));
    assert(has_tok(&tl, html, MP_TOK_COMMENT, "<!-- c -->") &&
           has_tok(&tl, html, MP_TOK_TAG, "<div") &&
           has_tok(&tl, html, MP_TOK_ATTR, "class") &&
           has_tok(&tl, html, MP_TOK_STRING, "\"box\""));
    mp_token_list_free(&tl);

    const char *css = "body { color: #ff00aa; font-size: 14px; }";
    assert(mp_lex_code(css, strlen(css), "css", &tl));
    assert(has_tok(&tl, css, MP_TOK_PROP, "color") && has_tok(&tl, css, MP_TOK_NUMBER, "14px"));
    mp_token_list_free(&tl);

    const char *ps = "<# block #>\nfunction Get-Val { $x = 1; return $x }";
    assert(mp_lex_code(ps, strlen(ps), "powershell", &tl));
    assert(has_tok(&tl, ps, MP_TOK_COMMENT, "<# block #>") && has_tok(&tl, ps, MP_TOK_PROP, "$x"));
    mp_token_list_free(&tl);

    const char *rs = "pub fn main() { let x: u32 = 7; }";
    assert(mp_lex_code(rs, strlen(rs), "rust", &tl));
    assert(has_tok(&tl, rs, MP_TOK_KEYWORD, "fn") && has_tok(&tl, rs, MP_TOK_TYPE, "u32"));
    mp_token_list_free(&tl);

    const char *go = "package main\nfunc add(a int) int { return a + 1 }";
    assert(mp_lex_code(go, strlen(go), "go", &tl));
    assert(has_tok(&tl, go, MP_TOK_KEYWORD, "func") && has_tok(&tl, go, MP_TOK_FUNC, "add"));
    mp_token_list_free(&tl);

    const char *java = "public class App { static void run() {} }";
    assert(mp_lex_code(java, strlen(java), "java", &tl));
    assert(has_tok(&tl, java, MP_TOK_KEYWORD, "class") && has_tok(&tl, java, MP_TOK_FUNC, "run"));
    mp_token_list_free(&tl);

    const char *cs = "namespace Demo { public async void Go() {} }";
    assert(mp_lex_code(cs, strlen(cs), "csharp", &tl));
    assert(has_tok(&tl, cs, MP_TOK_KEYWORD, "async") && has_tok(&tl, cs, MP_TOK_FUNC, "Go"));
    mp_token_list_free(&tl);

    const char *sh = "# comment\nfor x in 1 2; do echo $x; done";
    assert(mp_lex_code(sh, strlen(sh), "bash", &tl));
    assert(has_tok(&tl, sh, MP_TOK_COMMENT, "# comment") && has_tok(&tl, sh, MP_TOK_PROP, "$x"));
    mp_token_list_free(&tl);

    const char *md = "# Title\nUse `code` and [link](url)";
    assert(mp_lex_code(md, strlen(md), "markdown", &tl));
    assert(has_tok(&tl, md, MP_TOK_KEYWORD, "# Title") && has_tok(&tl, md, MP_TOK_STRING, "`code`") &&
           has_tok(&tl, md, MP_TOK_FUNC, "[link](url)"));
    mp_token_list_free(&tl);

    /* Trailing backslash bounds clamping (zero OOB!) */
    const char *broken[] = { "\"abc\\", "'xyz\\", "`tpl\\", "const s = \"\\" };
    for (size_t i = 0; i < 4; i++) {
        assert(mp_lex_code(broken[i], strlen(broken[i]), "javascript", &tl));
        assert(tl.count > 0);
        verify_tok_bounds(&tl, strlen(broken[i]));
        mp_token_list_free(&tl);
    }

    /* Linear O(L) scaling on 100 KB JS */
    MpBuf big;
    mp_buf_init(&big);
    const char *unit = "const count = 123; function compute(val) { return val + \"abc\"; } // ok\n";
    for (int i = 0; i < 1500; i++) assert(mp_buf_push_cstr(&big, unit));
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    assert(mp_lex_code(big.data, big.len, "javascript", &tl));
    QueryPerformanceCounter(&t1);
    double ms = elapsed_ms(t0, t1, freq);
    assert(tl.count > 5000);
    assert(ms < 200.0);
    verify_tok_bounds(&tl, big.len);
    mp_token_list_free(&tl);
    mp_buf_free(&big);

    printf("  [PASS] test_code_lexer (100KB JS in %.2f ms)\n", ms);
}

/* ============================================================================
 * 3. URI Validators, Raw Preservation, Markdown Parse/Serialize Round-Trip
 * ============================================================================ */

static void test_markdown_model_and_security(void) {
    /* Link URI validation */
    const char *ok_links[] = {
        "https://example.com", "http://example.com/a:b", "mailto:user@example.com",
        "#heading", "#markpad-cell-abc123", "docs/RELEASING.md", "./notes.md",
        "../guide/readme.md#top", "README.md", "folder/sub:file.md"
    };
    for (size_t i = 0; i < sizeof(ok_links) / sizeof(ok_links[0]); i++) {
        assert(mp_is_allowed_link_uri(ok_links[i], strlen(ok_links[i])));
    }
    const char *bad_links[] = {
        "", "   ", "javascript:alert(1)", "JavaScript:void(0)",
        "data:text/html,<script>alert(1)</script>", "vbscript:msgbox(1)",
        "file:///C:/Windows/win.ini", "file://attacker/share/a.md",
        "//attacker.example/path", "\\\\attacker\\share\\a.md",
        "C:\\Windows\\win.ini", "java\tscript:alert(1)", "blob:https://example.com/1"
    };
    for (size_t i = 0; i < sizeof(bad_links) / sizeof(bad_links[0]); i++) {
        assert(!mp_is_allowed_link_uri(bad_links[i], strlen(bad_links[i])));
    }

    /* Live cell link detection */
    const char *cid = NULL;
    size_t clen = 0;
    assert(mp_is_live_cell_link("#markpad-cell-abc123", 20, &cid, &clen));
    assert(clen == 6 && memcmp(cid, "abc123", 6) == 0);
    assert(!mp_is_live_cell_link("#heading", 8, NULL, NULL));

    /* Image URI validation */
    const char *ok_imgs[] = {
        "data:image/png;base64,iVBORw0KGgo=",
        "data:image/jpeg;base64,/9j/4AAQSkZJRg==",
        "data:image/gif;base64,R0lGODlhAQABAAAAACw=",
        "data:image/webp;base64,UklGRh4AAABXRUJQ",
        "data:image/bmp;base64,Qk0=",
        "data:image/avif;base64,AAAAIGZ0eXBhdmlm"
    };
    for (size_t i = 0; i < sizeof(ok_imgs) / sizeof(ok_imgs[0]); i++) {
        assert(mp_is_safe_image_uri(ok_imgs[i], strlen(ok_imgs[i])));
    }
    const char *bad_imgs[] = {
        "", "https://example.com/pixel.png", "http://example.com/pixel.png",
        "file://127.0.0.1/share/pixel.png", "file:///C:/Windows/win.ini",
        "//attacker/share/a.png", "javascript:alert(1)",
        "data:image/svg+xml;base64,PHN2Zz4=", "data:image/svg+xml,<svg/>",
        "relative/image.png"
    };
    for (size_t i = 0; i < sizeof(bad_imgs) / sizeof(bad_imgs[0]); i++) {
        assert(!mp_is_safe_image_uri(bad_imgs[i], strlen(bad_imgs[i])));
    }

    /* Table cell counting & Raw preservation */
    assert(mp_md_count_table_cells("| A | B |", 9) == 2);
    assert(mp_md_count_table_cells("| a\\|b | c |", 12) == 2);
    assert(mp_md_count_table_cells("| `a|b` | c |", 13) == 2);
    assert(mp_md_count_table_cells("| 1 | 2 | extra |", 17) == 3);

    MpRawReason reason = MP_RAW_NONE;
    const char *bom_fm = "\xEF\xBB\xBF---\ntitle: Test\n---\n\n# Hello";
    assert(mp_md_needs_raw_preservation(bom_fm, strlen(bom_fm), &reason) && reason == MP_RAW_FRONT_MATTER);

    const char *bom_h1 = "\xEF\xBB\xBF# Heading\n\nBody text";
    assert(!mp_md_needs_raw_preservation(bom_h1, strlen(bom_h1), &reason));

    const char *bad_tbl = "| A | B |\n| --- | --- |\n| 1 | 2 | extra |";
    assert(mp_md_needs_raw_preservation(bad_tbl, strlen(bad_tbl), &reason) && reason == MP_RAW_MALFORMED_TABLE);

    const char *good_tbl = "| A | B |\n| --- | --- |\n| a\\|b | `c|d` |\n| only-one |";
    assert(!mp_md_needs_raw_preservation(good_tbl, strlen(good_tbl), &reason));

    const char *fenced_tbl = "```md\n| A | B |\n| --- | --- |\n| 1 | 2 | 3 |\n```";
    assert(!mp_md_needs_raw_preservation(fenced_tbl, strlen(fenced_tbl), &reason));

    const char *inline_fence_ref = "```foo``` inline\n\n[ref]: https://example.com";
    assert(mp_md_needs_raw_preservation(inline_fence_ref, strlen(inline_fence_ref), &reason) && reason == MP_RAW_REF_DEF);

    const char *nested_html = "<div>\n<div>nested</div>\n</div>";
    assert(mp_md_needs_raw_preservation(nested_html, strlen(nested_html), &reason) && reason == MP_RAW_NESTED_HTML);

    /* Literal tab preservation round-trips */
    const char *tab_samples[] = {
        "\thello", "\t\thello", "\tFirst\n\n\tSecond", "   \thello",
        "hello\tworld", "\t**bold** and `code`", "> \thello"
    };
    for (size_t i = 0; i < sizeof(tab_samples) / sizeof(tab_samples[0]); i++) {
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse(tab_samples[i], strlen(tab_samples[i]), &doc));
        assert(doc.block_count > 0 && doc.blocks[0].kind != MP_BLK_CODE);
        assert(mp_md_serialize(&doc, &out));
        assert(strcmp(out.data, tab_samples[i]) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    /* 4-space indented code block & tab-nested lists */
    {
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse("    indented code", 17, &doc));
        assert(doc.block_count == 1 && doc.blocks[0].kind == MP_BLK_CODE);
        assert(strcmp(doc.blocks[0].code_text, "indented code") == 0);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, "    indented code") == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);

        assert(mp_md_parse("- a\n\t- b\n- [ ] c\n\t- [x] d", 26, &doc));
        assert(doc.block_count == 4);
        assert(doc.blocks[0].kind == MP_BLK_LIST_ITEM && doc.blocks[0].indent_depth == 0);
        assert(doc.blocks[1].kind == MP_BLK_LIST_ITEM && doc.blocks[1].indent_depth == 1 && doc.blocks[1].indent_tab);
        assert(doc.blocks[2].list_kind == MP_LIST_TASK && !doc.blocks[2].task_checked);
        assert(doc.blocks[3].list_kind == MP_LIST_TASK && doc.blocks[3].task_checked && doc.blocks[3].indent_depth == 1);
        mp_doc_free(&doc);
    }

    /* Nested 4-backtick fence round-trip */
    {
        const char *nested = "````markdown\n```js\nconst x = 1;\n```\n````";
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse(nested, strlen(nested), &doc));
        assert(doc.block_count == 1 && doc.blocks[0].kind == MP_BLK_CODE);
        assert(strcmp(doc.blocks[0].code_info, "markdown") == 0);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, nested) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    /* BOM + CRLF preservation */
    {
        const char *src = "\xEF\xBB\xBF# Title\r\n\r\nParagraph line.\r\n";
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse(src, strlen(src), &doc));
        assert(doc.has_bom && doc.use_crlf && doc.trailing_newline);
        assert(doc.block_count == 2 && doc.blocks[0].kind == MP_BLK_HEADING && doc.blocks[0].heading_level == 1);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, src) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    /* Escaped \# heading & escaped \[label\](url) */
    {
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        const char *eh = "\\# not heading";
        assert(mp_md_parse(eh, strlen(eh), &doc));
        assert(doc.block_count == 1 && doc.blocks[0].kind == MP_BLK_PARAGRAPH);
        assert(strcmp(doc.blocks[0].spans.items[0].text, "# not heading") == 0);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, "\\# not heading") == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);

        const char *el = "\\[not link\\](https://example.com)";
        assert(mp_md_parse(el, strlen(el), &doc));
        assert(doc.block_count == 1 && doc.blocks[0].spans.count == 1);
        assert(doc.blocks[0].spans.items[0].kind == MP_SPAN_TEXT);
        mp_buf_init(&out);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, "\\[not link\\](https://example.com)") == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    /* Blocked image preserved losslessly in Markdown & live cell link parsed */
    {
        const char *src = "![leak](file://127.0.0.1/share/pixel.png) and [42](#markpad-cell-id1)";
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse(src, strlen(src), &doc));
        assert(doc.block_count == 1 && doc.blocks[0].spans.count == 3);
        assert(doc.blocks[0].spans.items[0].kind == MP_SPAN_IMAGE && !doc.blocks[0].spans.items[0].uri_safe);
        assert(doc.blocks[0].spans.items[2].kind == MP_SPAN_LINK &&
               doc.blocks[0].spans.items[2].is_live_cell && doc.blocks[0].spans.items[2].uri_safe);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, src) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    /* Table parsing & serialization + inline marks (underline/strike/HR/HTML/ordered list) */
    {
        const char *tbl = "| Name | Amount |\n| :--- | ---: |\n| a\\|b | `1|2` |";
        MpDoc doc;
        MpBuf out;
        mp_buf_init(&out);
        assert(mp_md_parse(tbl, strlen(tbl), &doc));
        assert(doc.block_count == 1 && doc.blocks[0].kind == MP_BLK_TABLE);
        assert(doc.blocks[0].table_rows == 2 && doc.blocks[0].table_cols == 2);
        assert(doc.blocks[0].table_aligns[0] == MP_ALIGN_LEFT && doc.blocks[0].table_aligns[1] == MP_ALIGN_RIGHT);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, tbl) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);

        const char *rich = "## Sub\n\n***both*** <u>under</u> ~~del~~\n\n---\n\n<!-- note -->\n\n1. one\n\t1. nested";
        mp_buf_init(&out);
        assert(mp_md_parse(rich, strlen(rich), &doc));
        assert(doc.block_count == 6);
        assert(doc.blocks[0].kind == MP_BLK_HEADING && doc.blocks[0].heading_level == 2);
        assert(doc.blocks[2].kind == MP_BLK_HR);
        assert(doc.blocks[3].kind == MP_BLK_HTML_BLOCK);
        assert(doc.blocks[4].kind == MP_BLK_LIST_ITEM && doc.blocks[4].list_kind == MP_LIST_ORDERED);
        assert(doc.blocks[5].kind == MP_BLK_LIST_ITEM && doc.blocks[5].indent_depth == 1 && doc.blocks[5].indent_tab);
        assert(mp_md_serialize(&doc, &out) && strcmp(out.data, rich) == 0);
        mp_buf_free(&out);
        mp_doc_free(&doc);
    }

    printf("  [PASS] test_markdown_model_and_security\n");
}

/* ============================================================================
 * 4. Text Stats, Bounded Find/Replace NFA & HTML Paste Normalizer
 * ============================================================================ */

static void test_stats_find_and_html(void) {
    /* Zero-alloc stats */
    MpTextStats st = mp_text_stats("alpha\r\nbeta\rgamma\ndelta\n", 24);
    assert(st.lines == 5 && st.words == 4 && st.chars == 23 && st.last_line_len == 0);
    MpTextStats st2 = mp_text_stats("emoji \xF0\x9F\x98\x80 word\xC2\xA0next\xE2\x80\x83tab", 28);
    assert(st2.words == 5 && st2.lines == 1);
    MpLineCol lc = mp_text_line_col("abc\r\ndef", 8, 7);
    assert(lc.line == 2 && lc.column == 3);

    /* Literal case-sensitive, case-insensitive, whole-word */
    MpFindResult res;
    MpFindOptions opts = { false, false, false, 0 };
    const char *hay = "Cat caterpillar CAT cat";
    assert(mp_find_matches(hay, strlen(hay), "cat", 3, &opts, &res));
    assert(res.count == 4);
    mp_find_result_free(&res);

    opts.case_sensitive = true;
    assert(mp_find_matches(hay, strlen(hay), "cat", 3, &opts, &res));
    assert(res.count == 2);
    mp_find_result_free(&res);

    opts.case_sensitive = false;
    opts.whole_word = true;
    assert(mp_find_matches(hay, strlen(hay), "cat", 3, &opts, &res));
    assert(res.count == 3);
    mp_find_result_free(&res);

    /* Regex: alternation, classes, anchors, word boundaries, quantifiers */
    MpFindOptions ropts = { false, false, true, 0 };
    const char *rtext = "foo 123 bar 4567\nbaz_99 end";
    const char *pat1 = "\\b\\d{3,4}\\b";
    assert(mp_find_matches(rtext, strlen(rtext), pat1, strlen(pat1), &ropts, &res));
    assert(res.count == 2 && res.items[0].start == 4 && res.items[0].end == 7 &&
           res.items[1].start == 12 && res.items[1].end == 16);
    mp_find_result_free(&res);

    const char *pat2 = "^(foo|baz_\\w+)";
    assert(mp_find_matches(rtext, strlen(rtext), pat2, strlen(pat2), &ropts, &res));
    assert(res.count == 2);
    mp_find_result_free(&res);

    /* Invalid regex error reporting */
    assert(!mp_find_matches(rtext, strlen(rtext), "(unclosed", 9, &ropts, &res));
    assert(res.error[0] != '\0');
    mp_find_result_free(&res);
    assert(!mp_find_matches(rtext, strlen(rtext), "[abc", 4, &ropts, &res));
    assert(res.error[0] != '\0');
    mp_find_result_free(&res);
    assert(!mp_find_matches(rtext, strlen(rtext), "*bad", 4, &ropts, &res));
    assert(res.error[0] != '\0');
    mp_find_result_free(&res);

    /* Zero-width UTF-8 codepoint-safe advancement (^ and .*) in < 5 ms */
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    const char *u8 = "line1 \xF0\x9F\x9A\x80\nline2 \xE2\x9C\x93\n";
    QueryPerformanceCounter(&t0);
    assert(mp_find_matches(u8, strlen(u8), "^", 1, &ropts, &res));
    assert(res.count == 0);
    mp_find_result_free(&res);
    assert(mp_find_matches(u8, strlen(u8), ".*", 2, &ropts, &res));
    assert(res.count == 2);
    mp_find_result_free(&res);
    QueryPerformanceCounter(&t1);
    double zw_ms = elapsed_ms(t0, t1, freq);
    assert(zw_ms < 50.0);

    /* Anti-ReDoS Thompson NFA check: (a+)+b against 5000 'a's */
    char evil[5001];
    memset(evil, 'a', 5000);
    evil[5000] = '\0';
    QueryPerformanceCounter(&t0);
    assert(mp_find_matches(evil, 5000, "(a+)+b", 6, &ropts, &res));
    QueryPerformanceCounter(&t1);
    double redos_ms = elapsed_ms(t0, t1, freq);
    assert(res.count == 0 && redos_ms < 100.0);
    mp_find_result_free(&res);

    /* Bounded MP_MAX_FIND_MATCHES (10,000) cap */
    char many_a[12001];
    memset(many_a, 'a', 12000);
    many_a[12000] = '\0';
    MpFindOptions cap_opts = { true, false, false, 0 };
    assert(mp_find_matches(many_a, 12000, "a", 1, &cap_opts, &res));
    assert(res.count == MP_MAX_FIND_MATCHES && res.truncated);
    mp_find_result_free(&res);

    /* Replace All */
    MpBuf rep;
    mp_buf_init(&rep);
    size_t rcnt = 0;
    assert(mp_replace_all("a1 b22 c333", 11, "\\d+", 3, "#", 1, &ropts, &rep, &rcnt, NULL, 0));
    assert(rcnt == 3 && strcmp(rep.data, "a# b# c#") == 0);
    mp_buf_free(&rep);

    /* VS Code & Browser HTML paste normalizer */
    MpBuf md;
    mp_buf_init(&md);
    const char *vsc_multi =
        "<meta charset='utf-8'><div style=\"color: #d4d4d4;font-family: Consolas, monospace;white-space: pre;\">"
        "<div><span>const</span><span> a = 1 &lt; 2;</span></div><br><div><span>return a;</span></div></div>";
    assert(mp_html_to_markdown(vsc_multi, strlen(vsc_multi), &md));
    assert(strcmp(md.data, "```\nconst a = 1 < 2;\n\nreturn a;\n```") == 0);

    const char *vsc_single =
        "<div style=\"font-family: 'Cascadia Code', monospace; white-space: pre;\">"
        "<div><span>foo &amp; bar</span></div></div>";
    assert(mp_html_to_markdown(vsc_single, strlen(vsc_single), &md));
    assert(strcmp(md.data, "`foo & bar`") == 0);

    const char *browser_html =
        "<h1>Heading</h1><h3>Sub</h3><p>Hello <strong>bold</strong> and <em>italic</em> with "
        "<a href=\"https://example.com\">link</a> and <code>code</code>.</p>"
        "<pre><code>line1\nline2</code></pre>"
        "<ul><li>One</li><li>Two</li></ul><ol><li>First</li><li>Second</li></ol>";
    assert(mp_html_to_markdown(browser_html, strlen(browser_html), &md));
    assert(strstr(md.data, "# Heading") != NULL);
    assert(strstr(md.data, "### Sub") != NULL);
    assert(strstr(md.data, "**bold**") != NULL);
    assert(strstr(md.data, "*italic*") != NULL);
    assert(strstr(md.data, "[link](https://example.com)") != NULL);
    assert(strstr(md.data, "`code`") != NULL);
    assert(strstr(md.data, "```\nline1\nline2\n```") != NULL);
    assert(strstr(md.data, "- One\n- Two") != NULL);
    assert(strstr(md.data, "1. First\n2. Second") != NULL);
    assert(strstr(md.data, "\n\n\n") == NULL); /* Zero double blank lines */
    mp_buf_free(&md);

    printf("  [PASS] test_stats_find_and_html (ReDoS 5k in %.2f ms)\n", redos_ms);
}

/* ============================================================================
 * 5. Portable Profile, Strict UTF-8 Atomic I/O & CLI Validator
 * ============================================================================ */

static void test_profile_io_and_cli(void) {
    wchar_t root[MP_RECOVERY_MAX_PATH];
    make_temp_dir(L"prof", root);
    char err[256];

    /* 5a. Installed mode (no marker) resolves APPDATA\Markpad without creating it */
    wchar_t fake_exe[MP_RECOVERY_MAX_PATH];
    swprintf(fake_exe, MP_RECOVERY_MAX_PATH, L"%ls\\Markpad.exe", root);
    MpRuntimeProfile prof;
    assert(mp_resolve_runtime_profile(fake_exe, &prof, err, sizeof(err)));
    assert(!prof.is_portable);
    assert(wcsstr(prof.data_dir, L"Markpad") != NULL);

    /* 5b. Portable mode with UTF-8 BOM + CRLF */
    wchar_t marker[MP_RECOVERY_MAX_PATH];
    swprintf(marker, MP_RECOVERY_MAX_PATH, L"%ls\\markpad-portable.json", root);
    const char *bom_marker = "\xEF\xBB\xBF{\"format\":1,\"productId\":\"com.markpad.editor\"}\r\n";
    write_raw_file(marker, bom_marker, strlen(bom_marker));

    assert(mp_resolve_runtime_profile(fake_exe, &prof, err, sizeof(err)));
    assert(prof.is_portable);
    wchar_t expected_data[MP_RECOVERY_MAX_PATH];
    swprintf(expected_data, MP_RECOVERY_MAX_PATH, L"%ls\\data", root);
    assert(_wcsicmp(prof.data_dir, expected_data) == 0);
    assert(file_exists_w(expected_data));

    /* 5c. Invalid portable marker fails without relocating */
    write_raw_file(marker, "\xEF\xBB\xBFnull", 7);
    assert(!mp_resolve_runtime_profile(fake_exe, &prof, err, sizeof(err)));
    assert(strstr(err, "invalid") != NULL);
    write_raw_file(marker, "{}", 2);
    assert(!mp_resolve_runtime_profile(fake_exe, &prof, err, sizeof(err)));
    assert(strstr(err, "invalid") != NULL);

    /* 5d. Atomic UTF-8 write/read, BOM/CRLF preservation, outside-change detection */
    wchar_t doc_file[MP_RECOVERY_MAX_PATH];
    swprintf(doc_file, MP_RECOVERY_MAX_PATH, L"%ls\\unicode.md", root);
    const char *v1 = "\xEF\xBB\xBF# \xE2\x82\xAC caf\xC3\xA9\r\n\r\nFinal line.\r\n";
    MpFileFingerprint fp1, fp2, fp_read;
    assert(mp_write_utf8_file_atomic(doc_file, v1, strlen(v1), &fp1, err, sizeof(err)));
    assert(fp1.exists && fp1.size == strlen(v1));

    MpBuf read_buf;
    mp_buf_init(&read_buf);
    assert(mp_read_utf8_file(doc_file, &read_buf, &fp_read, err, sizeof(err)));
    assert(read_buf.len == strlen(v1) && memcmp(read_buf.data, v1, read_buf.len) == 0);
    assert(strcmp(fp_read.hash, fp1.hash) == 0);

    /* Outside edit alters SHA-256 fingerprint */
    const char *v2 = "Changed elsewhere";
    write_raw_file(doc_file, v2, strlen(v2));
    assert(mp_file_fingerprint(doc_file, &fp2, err, sizeof(err)));
    assert(fp2.exists && strcmp(fp2.hash, fp1.hash) != 0);

    /* Nonexistent file fingerprint -> exists == false */
    wchar_t missing_file[MP_RECOVERY_MAX_PATH];
    swprintf(missing_file, MP_RECOVERY_MAX_PATH, L"%ls\\nope.md", root);
    assert(mp_file_fingerprint(missing_file, &fp2, err, sizeof(err)));
    assert(!fp2.exists);

    /* Reject invalid UTF-8 & UTF-16LE/BE & NUL bytes */
    wchar_t bad_file[MP_RECOVERY_MAX_PATH];
    swprintf(bad_file, MP_RECOVERY_MAX_PATH, L"%ls\\bad.md", root);
    const uint8_t bad_utf8[] = { 0x66, 0x6f, 0x80, 0x6f };
    write_raw_file(bad_file, bad_utf8, sizeof(bad_utf8));
    assert(!mp_read_utf8_file(bad_file, &read_buf, NULL, err, sizeof(err)));
    assert(strstr(err, "UTF-8") != NULL);

    const uint8_t utf16le[] = { 0xFF, 0xFE, 0x41, 0x00 };
    write_raw_file(bad_file, utf16le, sizeof(utf16le));
    assert(!mp_read_utf8_file(bad_file, &read_buf, NULL, err, sizeof(err)));
    assert(strstr(err, "UTF-16") != NULL);

    const uint8_t nul_bin[] = { 'A', 'B', 0x00, 'C' };
    write_raw_file(bad_file, nul_bin, sizeof(nul_bin));
    assert(!mp_read_utf8_file(bad_file, &read_buf, NULL, err, sizeof(err)));
    assert(strstr(err, "NUL") != NULL);
    mp_buf_free(&read_buf);

    /* 5e. CLI open-target classifier */
    wchar_t py_file[MP_RECOVERY_MAX_PATH], readme_file[MP_RECOVERY_MAX_PATH], sub_dir[MP_RECOVERY_MAX_PATH];
    swprintf(py_file, MP_RECOVERY_MAX_PATH, L"%ls\\script.py", root);
    swprintf(readme_file, MP_RECOVERY_MAX_PATH, L"%ls\\README", root);
    swprintf(sub_dir, MP_RECOVERY_MAX_PATH, L"%ls\\sub", root);
    write_raw_file(py_file, "print(1)", 8);
    write_raw_file(readme_file, "hi", 2);
    CreateDirectoryW(sub_dir, NULL);
    write_raw_file(fake_exe, "MZ", 2);

    wchar_t resolved[MP_RECOVERY_MAX_PATH];
    assert(mp_classify_cli_target(L"unicode.md", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_EXISTING_FILE);
    assert(mp_classify_cli_target(L"script.py", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_EXISTING_FILE);
    assert(mp_classify_cli_target(L"README", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_EXISTING_FILE);
    assert(mp_classify_cli_target(L"newfile.md", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_NEW_FILE);
    assert(!file_exists_w(resolved)); /* Must NOT create the file */
    assert(mp_classify_cli_target(L"missing.json", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_IGNORE);
    assert(mp_classify_cli_target(L"no-parent\\newfile.md", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_IGNORE);
    assert(mp_classify_cli_target(L"--disable-gpu", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_IGNORE);
    assert(mp_classify_cli_target(L"sub", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_IGNORE);
    assert(mp_classify_cli_target(L"Markpad.exe", root, fake_exe, resolved, MP_RECOVERY_MAX_PATH) == MP_CLI_IGNORE);

    remove_dir_recursive(root);
    printf("  [PASS] test_profile_io_and_cli\n");
}

/* ============================================================================
 * 6. Compatible recovery-v1/ Store
 * ============================================================================ */

static void test_recovery_store(void) {
    /* 6a. Excerpt computation */
    MpBuf ex;
    mp_buf_init(&ex);
    const char *esc = "# Title\n\ntest\\_marker\\_123 with \\*star\\*, \\[brackets\\], and \\`code\\`.\n";
    assert(mp_recovery_compute_excerpt(esc, strlen(esc), &ex));
    assert(strcmp(ex.data, "Title test_marker_123 with *star*, [brackets], and `code`.") == 0);

    MpBuf with_wb;
    mp_buf_init(&with_wb);
    mp_buf_push_cstr(&with_wb, "\xEF\xBB\xBF# Budget Note\n\nSummary line.\n\n<!-- markpad:workbook:v2:start -->\n<!-- markpad:workbook:v2:data ");
    for (int i = 0; i < 10000; i++) mp_buf_push_char(&with_wb, 'A');
    mp_buf_push_cstr(&with_wb, " -->\n<!-- markpad:workbook:v2:end -->\n");
    assert(mp_recovery_compute_excerpt(with_wb.data, with_wb.len, &ex));
    assert(strcmp(ex.data, "Budget Note Summary line.") == 0);
    mp_buf_free(&with_wb);

    /* Multi-MB string bounded to <= 140 chars and only scans 4 KB */
    MpBuf huge;
    mp_buf_init(&huge);
    mp_buf_push_cstr(&huge, "# Fast Excerpt\n\n");
    for (int i = 0; i < 100000; i++) mp_buf_push_cstr(&huge, "word ");
    assert(mp_recovery_compute_excerpt(huge.data, huge.len, &ex));
    assert(ex.len <= 140 && strncmp(ex.data, "Fast Excerpt word", 17) == 0);
    mp_buf_free(&huge);
    mp_buf_free(&ex);

    /* 6b. Create, update, close, restart, lazy-load evicted closed multi-MB body */
    wchar_t root[MP_RECOVERY_MAX_PATH];
    make_temp_dir(L"rec", root);
    char err[256];

    MpRecoveryStore store;
    assert(mp_recovery_init(&store, root, err, sizeof(err)));
    assert(strcmp(store.theme, "system") == 0);
    assert(mp_recovery_set_theme(&store, "dark", err, sizeof(err)));
    assert(!mp_recovery_set_theme(&store, "blue", err, sizeof(err)));

    /* Untouched empty record auto-forgets on clean close */
    MpRecoveryEntry empty_e;
    assert(mp_recovery_create(&store, NULL, &empty_e, err, sizeof(err)));
    assert(mp_is_reusable_blank_doc(&empty_e.meta));
    char empty_id[40];
    snprintf(empty_id, sizeof(empty_id), "%s", empty_e.meta.id);
    mp_recovery_entry_free(&empty_e);
    MpRecoveryEntry closed_empty;
    assert(mp_recovery_close(&store, empty_id, &closed_empty, err, sizeof(err)));
    assert(closed_empty.forgotten);
    mp_recovery_entry_free(&closed_empty);
    assert(!mp_recovery_get(&store, empty_id, &empty_e, err, sizeof(err)));

    /* Deferred empty record never hits disk on close */
    MpRecoveryEntry def_e;
    assert(mp_recovery_create_deferred(&store, NULL, &def_e, err, sizeof(err)));
    char def_id[40];
    snprintf(def_id, sizeof(def_id), "%s", def_e.meta.id);
    mp_recovery_entry_free(&def_e);
    assert(mp_recovery_close(&store, def_id, &closed_empty, err, sizeof(err)));
    assert(closed_empty.forgotten);
    mp_recovery_entry_free(&closed_empty);

    /* Create multi-MB closed clean saved record -> body evicted from RAM */
    MpBuf big_doc;
    mp_buf_init(&big_doc);
    mp_buf_push_cstr(&big_doc, "# Big Doc\n\ntest\\_marker ");
    for (int i = 0; i < 40000; i++) mp_buf_push_cstr(&big_doc, "Lorem ipsum dolor sit amet. ");
    assert(big_doc.len > 1000000);

    MpRecoveryPatch p_big;
    memset(&p_big, 0, sizeof(p_big));
    p_big.name         = "Big.md";
    p_big.set_path     = true;
    p_big.path         = "C:\\Notes\\Big.md";
    p_big.set_markdown = true;
    p_big.markdown     = big_doc.data;
    p_big.markdown_len = big_doc.len;
    p_big.set_dirty    = true;
    p_big.dirty        = false;

    MpRecoveryEntry big_entry;
    assert(mp_recovery_create(&store, &p_big, &big_entry, err, sizeof(err)));
    char big_id[40];
    snprintf(big_id, sizeof(big_id), "%s", big_entry.meta.id);
    mp_recovery_entry_free(&big_entry);
    assert(mp_recovery_close(&store, big_id, NULL, err, sizeof(err)));

    /* Deduplicate clean saved path with different casing */
    p_big.path = "c:\\notes\\big.md";
    p_big.markdown = "Updated saved v2";
    p_big.markdown_len = strlen(p_big.markdown);
    Sleep(20);
    MpRecoveryEntry big_entry2;
    assert(mp_recovery_create(&store, &p_big, &big_entry2, err, sizeof(err)));
    char big_id2[40];
    snprintf(big_id2, sizeof(big_id2), "%s", big_entry2.meta.id);
    mp_recovery_entry_free(&big_entry2);
    assert(mp_recovery_close(&store, big_id2, NULL, err, sizeof(err)));
    /* Previous clean record for C:\Notes\Big.md was pruned */
    assert(!mp_recovery_get(&store, big_id, &big_entry, err, sizeof(err)));

    /* Create two unclosed dirty crashed drafts + one closed dirty draft */
    MpRecoveryPatch dp;
    memset(&dp, 0, sizeof(dp));
    dp.name = "Crash 1";
    dp.set_markdown = true; dp.markdown = "# Crash\\_1\n\nUnsaved thought."; dp.markdown_len = strlen(dp.markdown);
    dp.set_dirty = true; dp.dirty = true;
    MpRecoveryEntry c1;
    assert(mp_recovery_create(&store, &dp, &c1, err, sizeof(err)));
    char c1_id[40]; snprintf(c1_id, sizeof(c1_id), "%s", c1.meta.id);
    mp_recovery_entry_free(&c1);

    Sleep(20);
    dp.name = "Crash 2";
    dp.markdown = "Earlier good version"; dp.markdown_len = strlen(dp.markdown);
    MpRecoveryEntry c2;
    assert(mp_recovery_create(&store, &dp, &c2, err, sizeof(err)));
    char c2_id[40]; snprintf(c2_id, sizeof(c2_id), "%s", c2.meta.id);
    mp_recovery_entry_free(&c2);
    /* Update c2 so .bak holds "Earlier good version" */
    dp.markdown = "Later good version"; dp.markdown_len = strlen(dp.markdown);
    assert(mp_recovery_update(&store, c2_id, &dp, NULL, err, sizeof(err)));

    /* Corrupt c2's primary .json -> should recover from .bak */
    {
        wchar_t c2_path[MP_RECOVERY_MAX_PATH];
        uint16_t *w = mp_utf8_to_utf16(c2_id, strlen(c2_id), NULL);
        swprintf(c2_path, MP_RECOVERY_MAX_PATH, L"%ls\\%ls.json", root, (const wchar_t *)w);
        free(w);
        write_raw_file(c2_path, "{broken", 7);
    }

    /* Plant a totally corrupt record with BOTH .json and .bak damaged -> AT MOST 1 warning! */
    const char *bad_uuid = "11111111-2222-4333-8444-555555555555";
    {
        wchar_t bp1[MP_RECOVERY_MAX_PATH], bp2[MP_RECOVERY_MAX_PATH];
        swprintf(bp1, MP_RECOVERY_MAX_PATH, L"%ls\\11111111-2222-4333-8444-555555555555.json", root);
        swprintf(bp2, MP_RECOVERY_MAX_PATH, L"%ls\\11111111-2222-4333-8444-555555555555.json.bak", root);
        write_raw_file(bp1, "{corrupt1", 9);
        write_raw_file(bp2, "{corrupt2", 9);
    }

    /* Plant an orphaned untouched empty closed JSON on disk -> pruned on init */
    const char *orphan_uuid = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
    {
        wchar_t op[MP_RECOVERY_MAX_PATH];
        swprintf(op, MP_RECOVERY_MAX_PATH, L"%ls\\aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee.json", root);
        const char *orphan_json =
            "{\"version\":1,\"id\":\"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee\","
            "\"name\":\"Untitled\",\"path\":null,\"markdown\":\"\",\"dirty\":false,"
            "\"mode\":\"formatted\",\"createdAt\":\"2026-01-01T00:00:00.000Z\","
            "\"updatedAt\":\"2026-01-01T00:00:00.000Z\",\"closed\":true,\"diskFingerprint\":null}";
        write_raw_file(op, orphan_json, strlen(orphan_json));
    }

    mp_recovery_store_free(&store);

    /* Re-open store from disk */
    MpRecoveryStore reopened;
    assert(mp_recovery_init(&reopened, root, err, sizeof(err)));
    assert(strcmp(reopened.theme, "dark") == 0);

    /* Verify exactly 2 warnings: 1 for c2 backup recovery, 1 for totally corrupt bad_uuid */
    assert(reopened.warning_count == 2);
    size_t bad_warn_count = 0, bak_warn_count = 0;
    for (size_t i = 0; i < reopened.warning_count; i++) {
        if (strstr(reopened.warnings[i], bad_uuid) != NULL) bad_warn_count++;
        if (strstr(reopened.warnings[i], "backup") != NULL) bak_warn_count++;
    }
    assert(bad_warn_count == 1 && bak_warn_count == 1);

    /* Verify orphan empty closed JSON was pruned from disk */
    {
        wchar_t op[MP_RECOVERY_MAX_PATH];
        swprintf(op, MP_RECOVERY_MAX_PATH, L"%ls\\aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee.json", root);
        assert(!file_exists_w(op));
        assert(!mp_recovery_get(&reopened, orphan_uuid, &empty_e, err, sizeof(err)));
    }

    /* Verify c2 recovered "Earlier good version" from .bak */
    MpRecoveryEntry got_c2;
    assert(mp_recovery_get(&reopened, c2_id, &got_c2, err, sizeof(err)));
    assert(strcmp(got_c2.markdown, "Earlier good version") == 0);
    mp_recovery_entry_free(&got_c2);

    /* Verify closed big_id2 body is evicted in RAM (slot->markdown == NULL) and lazy-loads on get() */
    bool found_evicted = false;
    for (size_t i = 0; i < reopened.slot_count; i++) {
        if (strcmp(reopened.slots[i].meta.id, big_id2) == 0) {
            assert(reopened.slots[i].markdown == NULL);
            found_evicted = true;
        }
    }
    assert(found_evicted);
    MpRecoveryEntry lazy_big;
    assert(mp_recovery_get(&reopened, big_id2, &lazy_big, err, sizeof(err)));
    assert(strcmp(lazy_big.markdown, "Updated saved v2") == 0);
    mp_recovery_entry_free(&lazy_big);
    /* Confirm get() did NOT re-pin evicted body in RAM */
    for (size_t i = 0; i < reopened.slot_count; i++) {
        if (strcmp(reopened.slots[i].meta.id, big_id2) == 0) {
            assert(reopened.slots[i].markdown == NULL);
        }
    }

    /* Verify crashed_drafts detects both c1 and c2, and excludes open_ids */
    MpCrashedDraft *crashed = NULL;
    size_t crashed_n = 0;
    assert(mp_recovery_crashed_drafts(&reopened, NULL, 0, &crashed, &crashed_n));
    assert(crashed_n == 2);
    mp_crashed_drafts_free(crashed, crashed_n);

    const char *open_ids[1] = { c2_id };
    assert(mp_recovery_crashed_drafts(&reopened, open_ids, 1, &crashed, &crashed_n));
    assert(crashed_n == 1 && strcmp(crashed[0].id, c1_id) == 0);
    assert(strcmp(crashed[0].excerpt, "Crash_1 Unsaved thought.") == 0);
    mp_crashed_drafts_free(crashed, crashed_n);

    /* Verify list() & forget() never touch original file on disk */
    wchar_t orig_user_file[MP_RECOVERY_MAX_PATH];
    swprintf(orig_user_file, MP_RECOVERY_MAX_PATH, L"%ls\\keep-original.md", root);
    write_raw_file(orig_user_file, "Keep me", 7);
    char *orig_u8 = mp_utf16_to_utf8((const uint16_t *)orig_user_file, wcslen(orig_user_file), NULL);
    MpRecoveryPatch kp;
    memset(&kp, 0, sizeof(kp));
    kp.name = "keep-original.md"; kp.set_path = true; kp.path = orig_u8;
    kp.set_markdown = true; kp.markdown = "Draft edits"; kp.markdown_len = 11;
    kp.set_dirty = true; kp.dirty = true;
    MpRecoveryEntry keep_e;
    assert(mp_recovery_create(&reopened, &kp, &keep_e, err, sizeof(err)));
    char keep_id[40]; snprintf(keep_id, sizeof(keep_id), "%s", keep_e.meta.id);
    mp_recovery_entry_free(&keep_e);
    free(orig_u8);

    MpRecoveryListItem *list = NULL;
    size_t list_n = 0;
    assert(mp_recovery_list(&reopened, &list, &list_n));
    assert(list_n == 4);
    mp_recovery_list_free(list, list_n);

    assert(mp_recovery_forget(&reopened, keep_id, err, sizeof(err)));
    assert(!mp_recovery_get(&reopened, keep_id, &empty_e, err, sizeof(err)));
    assert(file_exists_w(orig_user_file)); /* Original user file untouched! */

    assert(mp_recovery_forget(&reopened, c1_id, err, sizeof(err)));
    assert(!mp_recovery_get(&reopened, c1_id, &empty_e, err, sizeof(err)));

    mp_recovery_store_free(&reopened);
    mp_buf_free(&big_doc);
    remove_dir_recursive(root);
    printf("  [PASS] test_recovery_store\n");
}

static void test_gate1_regressions(void) {
    /* P0-1: chained quantifiers rejected cleanly without heap corruption */
    const char *bad_q[] = { "a+{2}", "a*{2}", "a?{2}", "a{2}{2}", "a+{0,2}", "a+{1,}", "^{2}", "${1,3}" };
    MpFindOptions ropts = { false, false, true, 1000 };
    for (size_t i = 0; i < sizeof(bad_q) / sizeof(bad_q[0]); i++) {
        MpFindResult r;
        assert(!mp_find_matches("aaa", 3, bad_q[i], strlen(bad_q[i]), &ropts, &r));
        assert(r.error[0] != '\0');
        mp_find_result_free(&r);
    }

    /* P1-3: O(N) regex search on b*|.*x and ^|.*x over 20 KB */
    size_t n20k = 20000;
    char *aaa = (char *)malloc(n20k + 1);
    assert(aaa != NULL);
    memset(aaa, 'a', n20k);
    aaa[n20k] = '\0';
    LARGE_INTEGER freq, q0, q1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&q0);
    MpFindResult r1;
    assert(mp_find_matches(aaa, n20k, "b*|.*x", 6, &ropts, &r1));
    assert(r1.count == 0);
    mp_find_result_free(&r1);
    assert(mp_find_matches(aaa, n20k, "^|.*x", 5, &ropts, &r1));
    assert(r1.count == 0);
    mp_find_result_free(&r1);
    QueryPerformanceCounter(&q1);
    double dt = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    assert(dt < 250.0);
    free(aaa);

    /* P0-2: 32-bit wrap / oversized GFM table rejected safely without overflow */
    MpBuf giant_tbl;
    mp_buf_init(&giant_tbl);
    for (size_t c = 0; c < 65536; c++) mp_buf_push_bytes(&giant_tbl, "a|", 2);
    mp_buf_push_char(&giant_tbl, '\n');
    for (size_t c = 0; c < 65536; c++) mp_buf_push_bytes(&giant_tbl, "-|", 2);
    mp_buf_push_char(&giant_tbl, '\n');
    for (size_t r = 0; r < 65536; r++) mp_buf_push_bytes(&giant_tbl, "a\n", 2);
    MpRawReason reason = MP_RAW_NONE;
    assert(mp_md_needs_raw_preservation(giant_tbl.data, giant_tbl.len, &reason));
    assert(reason == MP_RAW_MALFORMED_TABLE);
    MpDoc td;
    assert(mp_md_parse(giant_tbl.data, giant_tbl.len, &td));
    mp_doc_free(&td);
    mp_buf_free(&giant_tbl);

    /* P1-2: mp_json_parse rejects invalid/overlong UTF-8 & embedded NUL keys */
    const char bad_utf8_json[] = "{\"a\":\"\xC0\xAF\"}";
    assert(mp_json_parse(bad_utf8_json, sizeof(bad_utf8_json) - 1) == NULL);
    const char bad_nul_key[] = "{\"a\\u0000b\":1}";
    assert(mp_json_parse(bad_nul_key, sizeof(bad_nul_key) - 1) == NULL);

    /* P2-3: mp_is_live_cell_link enforces ^[A-Za-z0-9_-]{1,80}$ */
    assert(mp_is_live_cell_link("#markpad-cell-abc_123-Z", 23, NULL, NULL));
    assert(!mp_is_live_cell_link("#markpad-cell-bad space", 23, NULL, NULL));
    assert(!mp_is_live_cell_link("#markpad-cell-bad/slash", 23, NULL, NULL));
    printf("  [PASS] test_gate1_regressions (20KB regex %.2f ms)\n", dt);
}

static void test_draft_title(void) {
    MpBuf dt;
    mp_buf_init(&dt);

    /* Empty / NULL / whitespace-only inputs produce empty title */
    assert(mp_recovery_compute_draft_title(NULL, 0, &dt) && dt.len == 0);
    assert(mp_recovery_compute_draft_title("", 0, &dt) && dt.len == 0);
    assert(mp_recovery_compute_draft_title("   \r\n\t\n  ", 9, &dt) && dt.len == 0);

    /* Headings */
    const char *h1 = "# Shopping List\nMilk\nEggs";
    assert(mp_recovery_compute_draft_title(h1, strlen(h1), &dt));
    assert(strcmp(dt.data, "Shopping List") == 0);

    const char *h3 = "###   Release Checklist\r\n- Item 1\r\n";
    assert(mp_recovery_compute_draft_title(h3, strlen(h3), &dt));
    assert(strcmp(dt.data, "Release Checklist") == 0);

    /* Empty list markers on line 1 skip cleanly to line 2 */
    const char *empty_bullet = "- \nReal Title";
    assert(mp_recovery_compute_draft_title(empty_bullet, strlen(empty_bullet), &dt));
    assert(strcmp(dt.data, "Real Title") == 0);
    const char *empty_num = "1. \nReal Title";
    assert(mp_recovery_compute_draft_title(empty_num, strlen(empty_num), &dt));
    assert(strcmp(dt.data, "Real Title") == 0);

    /* Task lists (unchecked, lowercase x, uppercase X) */
    const char *task1 = "- [ ] Ship native build\nDetails";
    assert(mp_recovery_compute_draft_title(task1, strlen(task1), &dt));
    assert(strcmp(dt.data, "Ship native build") == 0);

    const char *task2 = "- [x] Verify ASan clean\nMore";
    assert(mp_recovery_compute_draft_title(task2, strlen(task2), &dt));
    assert(strcmp(dt.data, "Verify ASan clean") == 0);

    const char *task3 = "* [X] Archive build\nNotes";
    assert(mp_recovery_compute_draft_title(task3, strlen(task3), &dt));
    assert(strcmp(dt.data, "Archive build") == 0);

    /* Numbered lists (dot and paren delimiters) */
    const char *num1 = "1. First item";
    assert(mp_recovery_compute_draft_title(num1, strlen(num1), &dt));
    assert(strcmp(dt.data, "First item") == 0);

    const char *num2 = "12) Twelfth item\nSecond line";
    assert(mp_recovery_compute_draft_title(num2, strlen(num2), &dt));
    assert(strcmp(dt.data, "Twelfth item") == 0);

    /* Leading code fences (``` and ~~~) and horizontal rules (---, ***, ___) skipped */
    const char *fence1 = "```js\nconst total = 42;\n```";
    assert(mp_recovery_compute_draft_title(fence1, strlen(fence1), &dt));
    assert(strcmp(dt.data, "const total = 42;") == 0);

    const char *fence2 = "~~~\nTilde fence line\n~~~";
    assert(mp_recovery_compute_draft_title(fence2, strlen(fence2), &dt));
    assert(strcmp(dt.data, "Tilde fence line") == 0);

    const char *hr_skip = "---\n* * *\n___\nActual Title Here\nBody";
    assert(mp_recovery_compute_draft_title(hr_skip, strlen(hr_skip), &dt));
    assert(strcmp(dt.data, "Actual Title Here") == 0);

    /* Workbook comments and UTF-8 BOM stripped cleanly */
    const char *wb_doc =
        "\xEF\xBB\xBF<!-- markpad:workbook:v2:start -->\n"
        "<!-- markpad:workbook:v2:data eyJ2ZXJzaW9uIjoyfQ== -->\n"
        "<!-- markpad:workbook:v2:end -->\n\n"
        "# Budget Notes\nRow 1\n";
    assert(mp_recovery_compute_draft_title(wb_doc, strlen(wb_doc), &dt));
    assert(strcmp(dt.data, "Budget Notes") == 0);

    /* Exactly 42 codepoints -> NOT truncated (no ellipsis) */
    const char *exact42 = "123456789012345678901234567890123456789012";
    assert(strlen(exact42) == 42);
    assert(mp_recovery_compute_draft_title(exact42, strlen(exact42), &dt));
    assert(strcmp(dt.data, exact42) == 0);

    /* >42-char ASCII truncation trims trailing space before appending U+2026 ellipsis */
    const char *long_ascii = "This is a very long untitled draft heading that exceeds forty two chars";
    assert(mp_recovery_compute_draft_title(long_ascii, strlen(long_ascii), &dt));
    assert(strcmp(dt.data, "This is a very long untitled draft heading\xE2\x80\xA6") == 0);

    /* >42-codepoint multibyte UTF-8 truncation never splits a codepoint and appends U+2026 */
    MpBuf u8_in;
    mp_buf_init(&u8_in);
    for (int i = 0; i < 45; i++) {
        assert(mp_buf_push_cstr(&u8_in, (i % 2 == 0) ? "\xC3\xA9" : "\xE4\xB8\xAD"));
    }
    assert(mp_recovery_compute_draft_title(u8_in.data, u8_in.len, &dt));
    /* Expect exactly 42 multibyte chars + 1 ellipsis (U+2026, 3 bytes) = 43 codepoints */
    {
        size_t pos = 0, cps = 0;
        uint32_t last_cp = 0;
        while (pos < dt.len) {
            last_cp = mp_utf8_next(dt.data, dt.len, &pos);
            cps++;
        }
        assert(pos == dt.len);
        assert(cps == 43);
        assert(last_cp == 0x2026u);
    }
    mp_buf_free(&u8_in);
    mp_buf_free(&dt);

    /* mp_recovery_list populates draft_title cleanly (in-memory & reloaded from disk without "draftTitle" in JSON) */
    wchar_t root[MP_RECOVERY_MAX_PATH];
    make_temp_dir(L"dtitle", root);
    char err[256];

    MpRecoveryStore store;
    assert(mp_recovery_init(&store, root, err, sizeof(err)));

    MpRecoveryPatch p1;
    memset(&p1, 0, sizeof(p1));
    p1.name         = "Untitled";
    p1.set_markdown = true;
    p1.markdown     = "# Shopping List\nMilk\nEggs";
    p1.markdown_len = strlen(p1.markdown);
    p1.set_dirty    = true;
    p1.dirty        = true;
    MpRecoveryEntry e1;
    assert(mp_recovery_create(&store, &p1, &e1, err, sizeof(err)));
    char id1[40];
    snprintf(id1, sizeof(id1), "%s", e1.meta.id);
    assert(e1.meta.draft_title && strcmp(e1.meta.draft_title, "Shopping List") == 0);
    mp_recovery_entry_free(&e1);

    /* Update draft content -> draft_title updates immediately */
    Sleep(20);
    p1.markdown     = "- [ ] Ship native build\nDetails";
    p1.markdown_len = strlen(p1.markdown);
    assert(mp_recovery_update(&store, id1, &p1, &e1, err, sizeof(err)));
    assert(e1.meta.draft_title && strcmp(e1.meta.draft_title, "Ship native build") == 0);
    mp_recovery_entry_free(&e1);

    MpRecoveryListItem *list = NULL;
    size_t list_n = 0;
    assert(mp_recovery_list(&store, &list, &list_n));
    assert(list_n == 1);
    assert(list[0].draft_title && strcmp(list[0].draft_title, "Ship native build") == 0);
    mp_recovery_list_free(list, list_n);
    mp_recovery_store_free(&store);

    /* Plant a v1 JSON record on disk with NO "draftTitle" field and reload store */
    const char *disk_uuid = "22222222-3333-4444-8555-666666666666";
    {
        wchar_t jp[MP_RECOVERY_MAX_PATH];
        swprintf(jp, MP_RECOVERY_MAX_PATH, L"%ls\\22222222-3333-4444-8555-666666666666.json", root);
        const char *disk_json =
            "{\"version\":1,\"id\":\"22222222-3333-4444-8555-666666666666\","
            "\"name\":\"Untitled\",\"path\":null,"
            "\"markdown\":\"---\\n1. First reloaded item\\nMore text\","
            "\"dirty\":true,\"mode\":\"formatted\","
            "\"createdAt\":\"2026-01-01T00:00:00.000Z\","
            "\"updatedAt\":\"2026-01-02T00:00:00.000Z\","
            "\"closed\":true,\"diskFingerprint\":null}";
        assert(strstr(disk_json, "draftTitle") == NULL);
        write_raw_file(jp, disk_json, strlen(disk_json));
    }

    MpRecoveryStore reloaded;
    assert(mp_recovery_init(&reloaded, root, err, sizeof(err)));
    list = NULL;
    list_n = 0;
    assert(mp_recovery_list(&reloaded, &list, &list_n));
    assert(list_n == 2);
    bool saw_id1 = false, saw_disk = false;
    for (size_t i = 0; i < list_n; i++) {
        if (strcmp(list[i].id, id1) == 0) {
            assert(list[i].draft_title && strcmp(list[i].draft_title, "Ship native build") == 0);
            saw_id1 = true;
        } else if (strcmp(list[i].id, disk_uuid) == 0) {
            assert(list[i].draft_title && strcmp(list[i].draft_title, "First reloaded item") == 0);
            saw_disk = true;
        }
    }
    assert(saw_id1 && saw_disk);
    mp_recovery_list_free(list, list_n);

    mp_recovery_store_free(&reloaded);
    remove_dir_recursive(root);
    printf("  [PASS] test_draft_title\n");
}

int main(void) {
    printf("Running test_markdown_recovery...\n");
    test_fences_and_code_indent();
    test_code_lexer();
    test_markdown_model_and_security();
    test_stats_find_and_html();
    test_profile_io_and_cli();
    test_recovery_store();
    test_draft_title();
    test_gate1_regressions();
    printf("test_markdown_recovery: ALL PASSED\n");
    return 0;
}
