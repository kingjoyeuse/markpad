#include "mp_markdown.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Helpers
 * ============================================================================ */

static bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool is_ident_start(char c) {
    unsigned char u = (unsigned char)c;
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == '_' || u == '$';
}

static bool is_ident_char(char c) {
    unsigned char u = (unsigned char)c;
    return is_ident_start(c) || (u >= '0' && u <= '9');
}

static bool is_tag_name_char(char c) {
    unsigned char u = (unsigned char)c;
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
           (u >= '0' && u <= '9') || u == '_' || u == ':' || u == '-';
}

static bool is_void_html_tag(const char *s, size_t n) {
    static const char *const VOIDS[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input",
        "link", "meta", "param", "source", "track", "wbr"
    };
    for (size_t i = 0; i < sizeof(VOIDS) / sizeof(VOIDS[0]); i++) {
        if (strlen(VOIDS[i]) == n && mp_ascii_ncasecmp(s, VOIDS[i], n) == 0) {
            return true;
        }
    }
    return false;
}

void mp_code_edit_plan_free(MpCodeEditPlan *plan) {
    if (!plan) return;
    free(plan->insert);
    memset(plan, 0, sizeof(*plan));
}

/* ============================================================================
 * CommonMark Fence Scanner
 * ============================================================================ */

bool mp_is_fence_open(const char *line, size_t len, MpFence *out_fence) {
    if (!line || len < 3) return false;
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i >= len) return false;
    char ch = line[i];
    if (ch != '`' && ch != '~') return false;
    size_t run = 0;
    while (i + run < len && line[i + run] == ch) run++;
    if (run < 3) return false;
    if (ch == '`') {
        /* CommonMark: backtick fence info strings cannot contain backticks. */
        for (size_t j = i + run; j < len; j++) {
            if (line[j] == '\r' || line[j] == '\n') break;
            if (line[j] == '`') return false;
        }
    }
    if (out_fence) {
        out_fence->ch  = ch;
        out_fence->len = run;
    }
    return true;
}

bool mp_is_fence_close(const char *line, size_t len, MpFence fence) {
    if (!line || fence.len < 3 || (fence.ch != '`' && fence.ch != '~')) return false;
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    size_t run = 0;
    while (i + run < len && line[i + run] == fence.ch) run++;
    if (run < fence.len) return false;
    i += run;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i < len && line[i] == '\r') i++;
    if (i < len && line[i] == '\n') i++;
    return i == len;
}

size_t mp_code_fence_len(const char *content, size_t len) {
    size_t max_run = 0, run = 0;
    for (size_t i = 0; i < len; i++) {
        if (content[i] == '`') {
            run++;
            if (run > max_run) max_run = run;
        } else {
            run = 0;
        }
    }
    return max_run + 1 >= 3 ? max_run + 1 : 3;
}

/* ============================================================================
 * Code Auto-Indent & Tab Handling (1:1 parity with src/core/code-indent.js)
 * ============================================================================ */

void mp_detect_code_indent_unit(const char *code, size_t len, char out_unit[5]) {
    size_t min_spaces = (size_t)-1;
    size_t i = 0;
    while (code && i < len) {
        size_t line_start = i;
        while (i < len && code[i] != '\n') i++;
        size_t line_end = i;
        if (i < len && code[i] == '\n') i++;

        /* Skip blank / whitespace-only lines */
        bool has_non_ws = false;
        for (size_t k = line_start; k < line_end; k++) {
            if (!is_ascii_ws(code[k])) { has_non_ws = true; break; }
        }
        if (!has_non_ws) continue;

        if (code[line_start] == '\t') {
            out_unit[0] = '\t';
            out_unit[1] = '\0';
            return;
        }
        size_t spaces = 0;
        while (line_start + spaces < line_end && code[line_start + spaces] == ' ') spaces++;
        if (spaces >= 2 && spaces < min_spaces) min_spaces = spaces;
    }

    if (min_spaces == (size_t)-1) {
        out_unit[0] = '\t';
        out_unit[1] = '\0';
    } else if (min_spaces <= 3) {
        out_unit[0] = ' ';
        out_unit[1] = ' ';
        out_unit[2] = '\0';
    } else {
        out_unit[0] = ' ';
        out_unit[1] = ' ';
        out_unit[2] = ' ';
        out_unit[3] = ' ';
        out_unit[4] = '\0';
    }
}

/* Strip trailing // line comment outside string literals (ignoring "://"). */
static size_t strip_trailing_line_comment_len(const char *line, size_t len) {
    char quote = '\0';
    for (size_t i = 0; i < len; i++) {
        char ch = line[i];
        if (quote) {
            if (ch == '\\') {
                if (i + 1 < len) i++;
                continue;
            }
            if (ch == quote) quote = '\0';
            continue;
        }
        if (ch == '\'' || ch == '"' || ch == '`') {
            quote = ch;
            continue;
        }
        if (ch == '/' && i + 1 < len && line[i + 1] == '/' && (i == 0 || line[i - 1] != ':')) {
            return i;
        }
    }
    return len;
}

/* Matches trailing <tag ...> (not /> and not </tag>). Writes tag name slice. */
static bool match_trailing_open_tag(const char *s, size_t len, const char **out_name, size_t *out_len) {
    if (len < 3 || s[len - 1] != '>') return false;
    if (len >= 2 && s[len - 2] == '/') return false;
    /* Scan backwards for '<' without seeing another '<' or '>' */
    size_t lt = len - 1;
    bool found = false;
    while (lt > 0) {
        lt--;
        if (s[lt] == '>') return false;
        if (s[lt] == '<') { found = true; break; }
    }
    if (!found) return false;
    size_t p = lt + 1;
    if (p >= len - 1 || !isalpha((unsigned char)s[p])) return false;
    size_t name_start = p;
    p++;
    while (p < len - 1 && is_tag_name_char(s[p])) p++;
    size_t name_len = p - name_start;
    /* Must be immediately followed by '>' or whitespace before attributes */
    if (p != len - 1 && !is_ascii_ws(s[p])) return false;
    if (out_name) *out_name = s + name_start;
    if (out_len)  *out_len  = name_len;
    return true;
}

/* Matches leading </tag> (optional spaces before '>'). */
static bool match_leading_close_tag(const char *s, size_t len, const char **out_name, size_t *out_len) {
    if (len < 4 || s[0] != '<' || s[1] != '/') return false;
    size_t p = 2;
    if (p >= len || !isalpha((unsigned char)s[p])) return false;
    size_t name_start = p;
    p++;
    while (p < len && is_tag_name_char(s[p])) p++;
    size_t name_len = p - name_start;
    while (p < len && is_ascii_ws(s[p])) p++;
    if (p >= len || s[p] != '>') return false;
    if (out_name) *out_name = s + name_start;
    if (out_len)  *out_len  = name_len;
    return true;
}

bool mp_should_increase_code_indent(const char *line, size_t len) {
    if (!line || len == 0) return false;
    size_t n = strip_trailing_line_comment_len(line, len);
    while (n > 0 && is_ascii_ws(line[n - 1])) n--;
    if (n == 0) return false;

    char last = line[n - 1];
    if (last == '{' || last == '(' || last == '[') return true;
    if (n >= 2 && line[n - 2] == '=' && last == '>') return true;
    if (last == ':' && !(n >= 2 && line[n - 2] == ':')) return true;

    const char *tag_name = NULL;
    size_t tag_len = 0;
    if (match_trailing_open_tag(line, n, &tag_name, &tag_len)) {
        if (!is_void_html_tag(tag_name, tag_len)) return true;
    }
    return false;
}

static size_t find_line_start(const char *s, size_t pos) {
    size_t i = pos;
    while (i > 0 && s[i - 1] != '\n') i--;
    return i;
}

static size_t find_line_end(const char *s, size_t len, size_t pos) {
    size_t i = pos;
    while (i < len && s[i] != '\n') i++;
    return i;
}

bool mp_compute_code_enter(const char *code, size_t len, size_t sel_from, size_t sel_to,
                           bool allow_exit, MpCodeEditPlan *plan) {
    if (!plan) return false;
    memset(plan, 0, sizeof(*plan));
    if (!code) { code = ""; len = 0; }
    if (sel_from > len) sel_from = len;
    if (sel_to > len) sel_to = len;
    if (sel_to < sel_from) sel_to = sel_from;

    /* Triple-Enter exit at end of code block: /\n[ \t]*\n[ \t]*$/ */
    if (allow_exit && sel_from == sel_to && sel_from == len) {
        size_t p = len;
        while (p > 0 && (code[p - 1] == ' ' || code[p - 1] == '\t')) p--;
        if (p > 0 && code[p - 1] == '\n') {
            p--;
            while (p > 0 && (code[p - 1] == ' ' || code[p - 1] == '\t')) p--;
            if (p > 0 && code[p - 1] == '\n') {
                p--;
                plan->exit_code_block = true;
                plan->delete_from = p;
                plan->delete_to   = len;
                return true;
            }
        }
    }

    size_t line_start = find_line_start(code, sel_from);
    size_t line_end   = find_line_end(code, len, sel_to);
    const char *line_before = code + line_start;
    size_t line_before_len  = sel_from - line_start;
    const char *line_after  = code + sel_to;
    size_t line_after_len   = line_end - sel_to;

    size_t base_indent_len = 0;
    while (base_indent_len < line_before_len &&
           (line_before[base_indent_len] == ' ' || line_before[base_indent_len] == '\t')) {
        base_indent_len++;
    }

    char unit[5];
    mp_detect_code_indent_unit(code, len, unit);
    size_t unit_len = strlen(unit);

    /* Indent-only blank line cleanup */
    if (sel_from == sel_to && line_before_len > 0 &&
        line_before_len == base_indent_len && line_after_len == 0) {
        MpBuf b;
        mp_buf_init(&b);
        if (!mp_buf_push_char(&b, '\n') ||
            !mp_buf_push_bytes(&b, line_before, base_indent_len)) {
            mp_buf_free(&b);
            return false;
        }
        plan->replace_from  = line_start;
        plan->replace_to    = sel_to;
        plan->insert        = mp_buf_detach(&b, &plan->insert_len);
        plan->cursor_offset = plan->insert_len;
        return plan->insert != NULL;
    }

    /* Check bracket or HTML tag pair splitting */
    size_t trimmed_before_len = line_before_len;
    while (trimmed_before_len > 0 && is_ascii_ws(line_before[trimmed_before_len - 1])) {
        trimmed_before_len--;
    }
    size_t leading_after_ws = 0;
    while (leading_after_ws < line_after_len && is_ascii_ws(line_after[leading_after_ws])) {
        leading_after_ws++;
    }
    const char *trimmed_after = line_after + leading_after_ws;
    size_t trimmed_after_len  = line_after_len - leading_after_ws;

    bool split_pair = false;
    if (trimmed_before_len > 0 && trimmed_after_len > 0) {
        char open_ch = line_before[trimmed_before_len - 1];
        char next_ch = trimmed_after[0];
        if ((open_ch == '{' && next_ch == '}') ||
            (open_ch == '[' && next_ch == ']') ||
            (open_ch == '(' && next_ch == ')')) {
            split_pair = true;
        } else {
            const char *open_tag = NULL, *close_tag = NULL;
            size_t open_len = 0, close_len = 0;
            if (match_trailing_open_tag(line_before, trimmed_before_len, &open_tag, &open_len) &&
                match_leading_close_tag(trimmed_after, trimmed_after_len, &close_tag, &close_len) &&
                open_len == close_len &&
                mp_ascii_ncasecmp(open_tag, close_tag, open_len) == 0) {
                split_pair = true;
            }
        }
    }

    MpBuf b;
    mp_buf_init(&b);
    if (split_pair) {
        if (!mp_buf_push_char(&b, '\n') ||
            !mp_buf_push_bytes(&b, line_before, base_indent_len) ||
            !mp_buf_push_bytes(&b, unit, unit_len) ||
            !mp_buf_push_char(&b, '\n') ||
            !mp_buf_push_bytes(&b, line_before, base_indent_len)) {
            mp_buf_free(&b);
            return false;
        }
        plan->replace_from  = sel_from;
        plan->replace_to    = sel_to + leading_after_ws;
        plan->insert        = mp_buf_detach(&b, &plan->insert_len);
        plan->cursor_offset = 1 + base_indent_len + unit_len;
        return plan->insert != NULL;
    }

    bool inc = mp_should_increase_code_indent(line_before, line_before_len);
    if (!mp_buf_push_char(&b, '\n') ||
        !mp_buf_push_bytes(&b, line_before, base_indent_len) ||
        (inc && !mp_buf_push_bytes(&b, unit, unit_len))) {
        mp_buf_free(&b);
        return false;
    }
    plan->replace_from  = sel_from;
    plan->replace_to    = sel_to;
    plan->insert        = mp_buf_detach(&b, &plan->insert_len);
    plan->cursor_offset = plan->insert_len;
    return plan->insert != NULL;
}

bool mp_compute_code_closing_outdent(const char *code, size_t len, size_t pos, char ch,
                                     MpCodeEditPlan *plan) {
    if (!plan) return false;
    memset(plan, 0, sizeof(*plan));
    if (!code || pos > len || (ch != '}' && ch != ']' && ch != ')')) return false;

    size_t line_start = find_line_start(code, pos);
    size_t before_len = pos - line_start;
    if (before_len == 0) return false;

    for (size_t i = 0; i < before_len; i++) {
        char c = code[line_start + i];
        if (c != ' ' && c != '\t') return false;
    }

    size_t remove = 0;
    if (code[pos - 1] == '\t') {
        remove = 1;
    } else {
        size_t trailing_spaces = 0;
        while (trailing_spaces < before_len && code[pos - 1 - trailing_spaces] == ' ') {
            trailing_spaces++;
        }
        char unit[5];
        mp_detect_code_indent_unit(code, len, unit);
        size_t step = (unit[0] == '\t') ? 4 : strlen(unit);
        size_t rem = trailing_spaces % step;
        if (rem == 0) rem = step;
        remove = trailing_spaces < rem ? trailing_spaces : rem;
    }
    if (remove == 0) return false;

    plan->replace_from  = pos - remove;
    plan->replace_to    = pos;
    plan->insert        = mp_strdup_n(&ch, 1);
    plan->insert_len    = 1;
    plan->cursor_offset = 1;
    return plan->insert != NULL;
}

bool mp_compute_code_tab(const char *code, size_t len, size_t sel_from, size_t sel_to,
                         bool outdent, MpCodeEditPlan *plan) {
    if (!plan) return false;
    memset(plan, 0, sizeof(*plan));
    if (!code) { code = ""; len = 0; }
    if (sel_from > len) sel_from = len;
    if (sel_to > len) sel_to = len;
    if (sel_to < sel_from) sel_to = sel_from;

    bool has_nl = (sel_to > sel_from) && (memchr(code + sel_from, '\n', sel_to - sel_from) != NULL);
    if (!outdent && (sel_from == sel_to || !has_nl)) {
        plan->replace_from   = sel_from;
        plan->replace_to     = sel_to;
        plan->insert         = mp_strdup_n("\t", 1);
        plan->insert_len     = 1;
        plan->selection_from = sel_from + 1;
        plan->selection_to   = sel_from + 1;
        plan->cursor_offset  = 1;
        return plan->insert != NULL;
    }

    size_t first = find_line_start(code, sel_from);
    size_t last  = (sel_to > sel_from && code[sel_to - 1] == '\n') ? sel_to - 1 : sel_to;
    size_t until = find_line_end(code, len, last);

    MpBuf b;
    mp_buf_init(&b);
    size_t p = first;
    while (p <= until) {
        size_t line_end = find_line_end(code, until, p);
        if (outdent) {
            size_t skip = 0;
            if (p < line_end) {
                if (code[p] == '\t') {
                    skip = 1;
                } else {
                    while (skip < 4 && p + skip < line_end && code[p + skip] == ' ') skip++;
                }
            }
            if (!mp_buf_push_bytes(&b, code + p + skip, line_end - (p + skip))) {
                mp_buf_free(&b);
                return false;
            }
        } else {
            if (!mp_buf_push_char(&b, '\t') ||
                !mp_buf_push_bytes(&b, code + p, line_end - p)) {
                mp_buf_free(&b);
                return false;
            }
        }
        if (line_end < until) {
            if (!mp_buf_push_char(&b, '\n')) {
                mp_buf_free(&b);
                return false;
            }
            p = line_end + 1;
        } else {
            break;
        }
    }

    size_t orig_len = until - first;
    if (outdent && b.len == orig_len &&
        (orig_len == 0 || memcmp(b.data, code + first, orig_len) == 0)) {
        mp_buf_free(&b);
        return false;
    }

    plan->replace_from = first;
    plan->replace_to   = until;
    plan->insert       = mp_buf_detach(&b, &plan->insert_len);
    if (!plan->insert) return false;

    if (outdent && sel_from == sel_to) {
        size_t removed = orig_len - plan->insert_len;
        size_t next = (sel_from > first + removed) ? (sel_from - removed) : first;
        plan->selection_from = next;
        plan->selection_to   = next;
        plan->cursor_offset  = next - first;
    } else {
        plan->selection_from = first;
        plan->selection_to   = first + plan->insert_len;
        plan->cursor_offset  = plan->insert_len;
    }
    return true;
}

bool mp_find_raw_code_fence(const char *text, size_t len, size_t caret,
                            size_t *out_start, size_t *out_end) {
    if (!text || caret > len) return false;
    bool in_fence = false;
    MpFence fence = { 0, 0 };
    size_t content_start = 0;

    size_t pos = 0;
    while (pos <= len) {
        size_t line_start = pos;
        size_t line_end = find_line_end(text, len, pos);
        size_t line_len = line_end - line_start;
        size_t next_pos = (line_end < len) ? (line_end + 1) : (len + 1);

        if (!in_fence) {
            MpFence opened;
            if (mp_is_fence_open(text + line_start, line_len, &opened)) {
                in_fence = true;
                fence = opened;
                content_start = next_pos;
            }
        } else if (mp_is_fence_close(text + line_start, line_len, fence)) {
            if (line_start > content_start && caret >= content_start && caret < line_start) {
                if (out_start) *out_start = content_start;
                if (out_end)   *out_end   = line_start - 1;
                return true;
            }
            in_fence = false;
            content_start = 0;
        }
        if (line_end == len) break;
        pos = next_pos;
    }

    if (in_fence && content_start <= len && caret >= content_start && caret <= len) {
        if (out_start) *out_start = content_start;
        if (out_end)   *out_end   = len;
        return true;
    }
    return false;
}

/* ============================================================================
 * Linear O(L) Incremental Syntax Code Lexer
 * ============================================================================ */

void mp_token_list_init(MpTokenList *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap   = 0;
}

void mp_token_list_free(MpTokenList *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap   = 0;
}

static bool tok_push(MpTokenList *list, size_t start, size_t end, size_t max_len, MpTokenKind kind) {
    if (end > max_len) end = max_len;
    if (start >= end) return true;
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 64;
        if (next > SIZE_MAX / sizeof(MpSyntaxToken)) return false;
        MpSyntaxToken *p = (MpSyntaxToken *)realloc(list->items, next * sizeof(MpSyntaxToken));
        if (!p) return false;
        list->items = p;
        list->cap   = next;
    }
    list->items[list->count].start = start;
    list->items[list->count].end   = end;
    list->items[list->count].kind  = kind;
    list->count++;
    return true;
}

typedef enum {
    LANG_UNKNOWN = 0,
    LANG_C,
    LANG_CPP,
    LANG_CSHARP,
    LANG_JS,
    LANG_TS,
    LANG_PYTHON,
    LANG_SQL,
    LANG_JSON,
    LANG_HTML,
    LANG_CSS,
    LANG_BASH,
    LANG_POWERSHELL,
    LANG_JAVA,
    LANG_GO,
    LANG_RUST,
    LANG_MARKDOWN
} CodeLang;

static CodeLang parse_lang(const char *lang) {
    if (!lang || !*lang) return LANG_UNKNOWN;
    while (*lang == ' ' || *lang == '\t') lang++;
    char buf[32];
    size_t n = 0;
    while (lang[n] && lang[n] != ' ' && lang[n] != '\t' && n < sizeof(buf) - 1) {
        buf[n] = (char)tolower((unsigned char)lang[n]);
        n++;
    }
    buf[n] = '\0';

    if (strcmp(buf, "c") == 0 || strcmp(buf, "h") == 0) return LANG_C;
    if (strcmp(buf, "cpp") == 0 || strcmp(buf, "c++") == 0 || strcmp(buf, "cxx") == 0 ||
        strcmp(buf, "hpp") == 0 || strcmp(buf, "cc") == 0) return LANG_CPP;
    if (strcmp(buf, "cs") == 0 || strcmp(buf, "csharp") == 0 || strcmp(buf, "c#") == 0) return LANG_CSHARP;
    if (strcmp(buf, "js") == 0 || strcmp(buf, "jsx") == 0 || strcmp(buf, "javascript") == 0 ||
        strcmp(buf, "mjs") == 0 || strcmp(buf, "cjs") == 0) return LANG_JS;
    if (strcmp(buf, "ts") == 0 || strcmp(buf, "tsx") == 0 || strcmp(buf, "typescript") == 0) return LANG_TS;
    if (strcmp(buf, "py") == 0 || strcmp(buf, "python") == 0) return LANG_PYTHON;
    if (strcmp(buf, "sql") == 0) return LANG_SQL;
    if (strcmp(buf, "json") == 0 || strcmp(buf, "jsonc") == 0) return LANG_JSON;
    if (strcmp(buf, "html") == 0 || strcmp(buf, "htm") == 0 || strcmp(buf, "xml") == 0 ||
        strcmp(buf, "svg") == 0) return LANG_HTML;
    if (strcmp(buf, "css") == 0 || strcmp(buf, "scss") == 0 || strcmp(buf, "less") == 0) return LANG_CSS;
    if (strcmp(buf, "sh") == 0 || strcmp(buf, "bash") == 0 || strcmp(buf, "shell") == 0 ||
        strcmp(buf, "zsh") == 0) return LANG_BASH;
    if (strcmp(buf, "ps1") == 0 || strcmp(buf, "powershell") == 0 || strcmp(buf, "pwsh") == 0) return LANG_POWERSHELL;
    if (strcmp(buf, "java") == 0) return LANG_JAVA;
    if (strcmp(buf, "go") == 0 || strcmp(buf, "golang") == 0) return LANG_GO;
    if (strcmp(buf, "rs") == 0 || strcmp(buf, "rust") == 0) return LANG_RUST;
    if (strcmp(buf, "md") == 0 || strcmp(buf, "markdown") == 0) return LANG_MARKDOWN;
    return LANG_UNKNOWN;
}

static bool word_in_list(const char *word, size_t wlen, const char *space_sep, bool case_insensitive) {
    const char *p = space_sep;
    while (*p) {
        while (*p == ' ') p++;
        const char *start = p;
        while (*p && *p != ' ') p++;
        size_t len = (size_t)(p - start);
        if (len == wlen) {
            if (case_insensitive) {
                if (mp_ascii_ncasecmp(word, start, wlen) == 0) return true;
            } else {
                if (memcmp(word, start, wlen) == 0) return true;
            }
        }
    }
    return false;
}

static bool is_keyword(CodeLang lang, const char *w, size_t n) {
    static const char KW_C[] =
        "auto break case char const continue default do double else enum extern float for goto if "
        "inline int long register restrict return short signed sizeof static struct switch typedef "
        "union unsigned void volatile while _Atomic _Bool _Complex _Generic _Imaginary _Noreturn "
        "_Static_assert _Thread_local";
    static const char KW_CPP_EXTRA[] =
        "alignas alignof and asm bool catch class constexpr consteval constinit decltype delete "
        "dynamic_cast explicit export false friend mutable namespace new noexcept nullptr operator "
        "or override private protected public reinterpret_cast requires static_assert static_cast "
        "template this thread_local throw true try typeid typename using virtual wchar_t";
    static const char KW_CS[] =
        "abstract as async await base bool break byte case catch char checked class const continue "
        "decimal default delegate do double else enum event explicit extern false finally fixed float "
        "for foreach goto if implicit in int interface internal is lock long namespace new null object "
        "operator out override params private protected public readonly ref return sbyte sealed short "
        "sizeof stackalloc static string struct switch this throw true try typeof uint ulong unchecked "
        "unsafe ushort using var virtual void volatile while yield";
    static const char KW_JS[] =
        "async await break case catch class const continue debugger default delete do else export "
        "extends false finally for from function if import in instanceof let new null of return static "
        "super switch this throw true try typeof undefined var void while yield";
    static const char KW_TS[] =
        "abstract any as async await boolean break case catch class const constructor continue declare "
        "default delete do else enum export extends false finally for from function get if implements "
        "import in infer instanceof interface keyof let module namespace never new null number object "
        "of private protected public readonly require return set static string super switch symbol this "
        "throw true try type unknown var void while yield";
    static const char KW_PY[] =
        "and as assert async await break class continue def del elif else except False finally for "
        "from global if import in is lambda nonlocal not None or pass raise return True try while with yield";
    static const char KW_SQL[] =
        "add all alter and as asc between by case cast coalesce create cross default delete desc "
        "distinct drop else end exists false from full group having in index inner insert into is join "
        "key left like limit not null on or order outer primary references right select set table then "
        "true union unique update values view when where";
    static const char KW_JAVA[] =
        "abstract assert boolean break byte case catch char class const continue default do double else "
        "enum extends final finally float for if implements import instanceof int interface long native "
        "new null package private protected public return short static strictfp super switch synchronized "
        "this throw throws transient true try void volatile while";
    static const char KW_GO[] =
        "break case chan const continue default defer else fallthrough for func go goto if import "
        "interface map package range return select struct switch type var true false nil";
    static const char KW_RUST[] =
        "as async await break const continue crate dyn else enum extern false fn for if impl in let "
        "loop match mod move mut pub ref return self Self static struct super trait true type unsafe "
        "use where while";
    static const char KW_BASH[] =
        "case do done elif else esac fi for function if in local readonly return select then until while export";
    static const char KW_PS[] =
        "begin break catch class continue data do dynamicparam else elseif end enum exit filter finally "
        "for foreach from function hidden if in param process return static switch throw trap try until "
        "using var while true false null";

    switch (lang) {
        case LANG_C:          return word_in_list(w, n, KW_C, false);
        case LANG_CPP:        return word_in_list(w, n, KW_C, false) || word_in_list(w, n, KW_CPP_EXTRA, false);
        case LANG_CSHARP:     return word_in_list(w, n, KW_CS, false);
        case LANG_JS:         return word_in_list(w, n, KW_JS, false);
        case LANG_TS:         return word_in_list(w, n, KW_TS, false);
        case LANG_PYTHON:     return word_in_list(w, n, KW_PY, false);
        case LANG_SQL:        return word_in_list(w, n, KW_SQL, true);
        case LANG_JAVA:       return word_in_list(w, n, KW_JAVA, false);
        case LANG_GO:         return word_in_list(w, n, KW_GO, false);
        case LANG_RUST:       return word_in_list(w, n, KW_RUST, false);
        case LANG_BASH:       return word_in_list(w, n, KW_BASH, false);
        case LANG_POWERSHELL: return word_in_list(w, n, KW_PS, true);
        default:              return false;
    }
}

static bool is_common_type(const char *w, size_t n) {
    static const char TYPES[] =
        "uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t int64_t size_t ssize_t "
        "uintptr_t intptr_t ptrdiff_t wchar_t bool FILE NULL std String Array Object Number "
        "Boolean List Dict Optional Vec Option Result i8 i16 i32 i64 u8 u16 u32 u64 usize isize f32 f64";
    if (word_in_list(w, n, TYPES, false)) return true;
    /* Match /^[A-Z][A-Za-z0-9_]*_t$/ */
    if (n >= 3 && w[0] >= 'A' && w[0] <= 'Z' && w[n - 2] == '_' && w[n - 1] == 't') return true;
    return false;
}

static size_t scan_number(const char *s, size_t len, size_t i) {
    size_t j = i;
    if (j + 1 < len && s[j] == '0' && (s[j + 1] == 'x' || s[j + 1] == 'X')) {
        j += 2;
        size_t digits = 0;
        while (j < len && isxdigit((unsigned char)s[j])) { j++; digits++; }
        if (digits == 0) return i + 1;
    } else if (j + 1 < len && s[j] == '0' && (s[j + 1] == 'b' || s[j + 1] == 'B')) {
        j += 2;
        size_t digits = 0;
        while (j < len && (s[j] == '0' || s[j] == '1')) { j++; digits++; }
        if (digits == 0) return i + 1;
    } else {
        while (j < len && isdigit((unsigned char)s[j])) j++;
        if (j < len && s[j] == '.' && j + 1 < len && isdigit((unsigned char)s[j + 1])) {
            j++;
            while (j < len && isdigit((unsigned char)s[j])) j++;
        }
        if (j < len && (s[j] == 'e' || s[j] == 'E')) {
            size_t e = j + 1;
            if (e < len && (s[e] == '+' || s[e] == '-')) e++;
            if (e < len && isdigit((unsigned char)s[e])) {
                j = e;
                while (j < len && isdigit((unsigned char)s[j])) j++;
            }
        }
    }
    while (j < len && (s[j] == 'u' || s[j] == 'U' || s[j] == 'l' || s[j] == 'L' || s[j] == 'f' || s[j] == 'F')) {
        j++;
    }
    return j;
}

static size_t scan_quoted(const char *s, size_t len, size_t i, char q) {
    size_t j = i + 1;
    while (j < len) {
        if (s[j] == '\\') {
            j += 2;
            if (j > len) j = len;
            continue;
        }
        if (s[j] == q) {
            j++;
            break;
        }
        j++;
    }
    return j > len ? len : j;
}

static bool lex_html(const char *s, size_t len, MpTokenList *out) {
    size_t i = 0;
    while (i < len) {
        if (s[i] != '<') { i++; continue; }
        /* Comment <!-- ... --> */
        if (i + 3 < len && memcmp(s + i, "<!--", 4) == 0) {
            size_t j = i + 4;
            while (j + 2 < len && !(s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>')) j++;
            size_t end = (j + 2 < len) ? (j + 3) : len;
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }
        /* Doctype <!doctype ...> */
        if (i + 2 < len && s[i + 1] == '!') {
            size_t j = i + 2;
            while (j < len && s[j] != '>') j++;
            size_t end = (j < len) ? j + 1 : len;
            if (!tok_push(out, i, end, len, MP_TOK_TAG)) return false;
            i = end;
            continue;
        }
        /* Tag </?name ... > */
        size_t p = i + 1;
        if (p < len && s[p] == '/') p++;
        if (p >= len || !isalpha((unsigned char)s[p])) { i++; continue; }
        while (p < len && is_tag_name_char(s[p])) p++;
        if (!tok_push(out, i, p, len, MP_TOK_TAG)) return false;
        i = p;
        /* Attributes until '>' */
        while (i < len && s[i] != '>') {
            if (is_ascii_ws(s[i])) { i++; continue; }
            if (s[i] == '/' && i + 1 < len && s[i + 1] == '>') {
                if (!tok_push(out, i, i + 2, len, MP_TOK_TAG)) return false;
                i += 2;
                break;
            }
            if (s[i] == '"' || s[i] == '\'') {
                size_t end = scan_quoted(s, len, i, s[i]);
                if (!tok_push(out, i, end, len, MP_TOK_STRING)) return false;
                i = end;
                continue;
            }
            if (is_tag_name_char(s[i])) {
                size_t astart = i;
                while (i < len && is_tag_name_char(s[i])) i++;
                if (!tok_push(out, astart, i, len, MP_TOK_ATTR)) return false;
                continue;
            }
            if (s[i] == '=') {
                if (!tok_push(out, i, i + 1, len, MP_TOK_PUNCT)) return false;
                i++;
                continue;
            }
            i++;
        }
        if (i < len && s[i] == '>') {
            if (!tok_push(out, i, i + 1, len, MP_TOK_TAG)) return false;
            i++;
        }
    }
    return true;
}

static bool lex_json(const char *s, size_t len, MpTokenList *out) {
    size_t i = 0;
    while (i < len) {
        char c = s[i];
        if (c == '/' && i + 1 < len && s[i + 1] == '/') {
            size_t end = find_line_end(s, len, i + 2);
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }
        if (c == '"') {
            size_t end = scan_quoted(s, len, i, '"');
            size_t look = end;
            while (look < len && (s[look] == ' ' || s[look] == '\t')) look++;
            MpTokenKind kind = (look < len && s[look] == ':') ? MP_TOK_PROP : MP_TOK_STRING;
            if (!tok_push(out, i, end, len, kind)) return false;
            i = end;
            continue;
        }
        if (isdigit((unsigned char)c) || (c == '-' && i + 1 < len && isdigit((unsigned char)s[i + 1]))) {
            size_t start = i;
            if (c == '-') i++;
            size_t end = scan_number(s, len, i);
            if (!tok_push(out, start, end, len, MP_TOK_NUMBER)) return false;
            i = end;
            continue;
        }
        if (isalpha((unsigned char)c)) {
            size_t start = i;
            while (i < len && isalpha((unsigned char)s[i])) i++;
            size_t wlen = i - start;
            if ((wlen == 4 && (memcmp(s + start, "true", 4) == 0 || memcmp(s + start, "null", 4) == 0)) ||
                (wlen == 5 && memcmp(s + start, "false", 5) == 0)) {
                if (!tok_push(out, start, i, len, MP_TOK_KEYWORD)) return false;
            }
            continue;
        }
        if (c == '{' || c == '}' || c == '[' || c == ']' || c == ':' || c == ',') {
            if (!tok_push(out, i, i + 1, len, MP_TOK_PUNCT)) return false;
        }
        i++;
    }
    return true;
}

static bool lex_css(const char *s, size_t len, MpTokenList *out) {
    size_t i = 0;
    int brace_depth = 0;
    while (i < len) {
        char c = s[i];
        if (c == '/' && i + 1 < len && s[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < len && !(s[j] == '*' && s[j + 1] == '/')) j++;
            size_t end = (j + 1 < len) ? j + 2 : len;
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }
        if (c == '"' || c == '\'') {
            size_t end = scan_quoted(s, len, i, c);
            if (!tok_push(out, i, end, len, MP_TOK_STRING)) return false;
            i = end;
            continue;
        }
        if (c == '{') { brace_depth++; if (!tok_push(out, i, i + 1, len, MP_TOK_PUNCT)) return false; i++; continue; }
        if (c == '}') { if (brace_depth > 0) brace_depth--; if (!tok_push(out, i, i + 1, len, MP_TOK_PUNCT)) return false; i++; continue; }
        if (c == '@' && i + 1 < len && isalpha((unsigned char)s[i + 1])) {
            size_t start = i++;
            while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '-')) i++;
            if (!tok_push(out, start, i, len, MP_TOK_KEYWORD)) return false;
            continue;
        }
        if (c == '#' && i + 1 < len && isxdigit((unsigned char)s[i + 1]) && brace_depth > 0) {
            size_t start = i++;
            while (i < len && isxdigit((unsigned char)s[i])) i++;
            if (!tok_push(out, start, i, len, MP_TOK_NUMBER)) return false;
            continue;
        }
        if (isdigit((unsigned char)c)) {
            size_t end = scan_number(s, len, i);
            while (end < len && (isalpha((unsigned char)s[end]) || s[end] == '%')) end++;
            if (!tok_push(out, i, end, len, MP_TOK_NUMBER)) return false;
            i = end;
            continue;
        }
        if (isalpha((unsigned char)c) || c == '-') {
            size_t start = i;
            while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '_')) i++;
            size_t look = i;
            while (look < len && (s[look] == ' ' || s[look] == '\t')) look++;
            if (brace_depth > 0 && look < len && s[look] == ':') {
                if (!tok_push(out, start, i, len, MP_TOK_PROP)) return false;
            } else if (look < len && s[look] == '(') {
                if (!tok_push(out, start, i, len, MP_TOK_FUNC)) return false;
            } else if (brace_depth == 0) {
                if (!tok_push(out, start, i, len, MP_TOK_TAG)) return false;
            }
            continue;
        }
        i++;
    }
    return true;
}

static bool lex_markdown(const char *s, size_t len, MpTokenList *out) {
    size_t i = 0;
    while (i < len) {
        size_t line_start = i;
        size_t line_end = find_line_end(s, len, i);
        /* Heading line */
        size_t p = line_start;
        while (p < line_end && p - line_start < 3 && s[p] == ' ') p++;
        if (p < line_end && s[p] == '#') {
            size_t h = p;
            while (h < line_end && s[h] == '#') h++;
            if (h - p <= 6 && (h == line_end || s[h] == ' ' || s[h] == '\t')) {
                if (!tok_push(out, p, line_end, len, MP_TOK_KEYWORD)) return false;
                i = (line_end < len) ? line_end + 1 : len;
                continue;
            }
        }
        /* Fence line */
        MpFence f;
        if (mp_is_fence_open(s + line_start, line_end - line_start, &f)) {
            if (!tok_push(out, line_start, line_end, len, MP_TOK_PUNCT)) return false;
            i = (line_end < len) ? line_end + 1 : len;
            continue;
        }
        /* Inline code spans and links on line */
        for (size_t k = line_start; k < line_end; ) {
            if (s[k] == '`') {
                size_t j = k + 1;
                while (j < line_end && s[j] != '`') j++;
                if (j < line_end) j++;
                if (!tok_push(out, k, j, len, MP_TOK_STRING)) return false;
                k = j;
                continue;
            }
            if (s[k] == '[') {
                size_t close_b = k + 1;
                while (close_b < line_end && s[close_b] != ']') close_b++;
                if (close_b + 1 < line_end && s[close_b + 1] == '(') {
                    size_t close_p = close_b + 2;
                    while (close_p < line_end && s[close_p] != ')') close_p++;
                    if (close_p < line_end) {
                        if (!tok_push(out, k, close_p + 1, len, MP_TOK_FUNC)) return false;
                        k = close_p + 1;
                        continue;
                    }
                }
            }
            k++;
        }
        i = (line_end < len) ? line_end + 1 : len;
    }
    return true;
}

bool mp_lex_code(const char *code, size_t len, const char *lang_str, MpTokenList *out) {
    if (!out) return false;
    mp_token_list_init(out);
    if (!code || len == 0) return true;

    CodeLang lang = parse_lang(lang_str);
    if (lang == LANG_UNKNOWN) return true;
    if (lang == LANG_HTML)     return lex_html(code, len, out);
    if (lang == LANG_JSON)     return lex_json(code, len, out);
    if (lang == LANG_CSS)      return lex_css(code, len, out);
    if (lang == LANG_MARKDOWN) return lex_markdown(code, len, out);

    bool c_like = (lang == LANG_C || lang == LANG_CPP || lang == LANG_CSHARP ||
                   lang == LANG_JS || lang == LANG_TS || lang == LANG_JAVA ||
                   lang == LANG_GO || lang == LANG_RUST);
    bool hash_comment = (lang == LANG_PYTHON || lang == LANG_BASH || lang == LANG_POWERSHELL);
    bool sql_comment  = (lang == LANG_SQL);
    bool has_preproc  = (lang == LANG_C || lang == LANG_CPP);

    size_t i = 0;
    while (i < len) {
        char c = code[i];

        /* C/C++ preprocessor directives at start of line */
        if (has_preproc && (i == 0 || code[i - 1] == '\n') && (c == '#' || c == ' ' || c == '\t')) {
            size_t p = i;
            while (p < len && (code[p] == ' ' || code[p] == '\t')) p++;
            if (p < len && code[p] == '#') {
                size_t d = p + 1;
                while (d < len && (code[d] == ' ' || code[d] == '\t')) d++;
                size_t ds = d;
                while (d < len && isalpha((unsigned char)code[d])) d++;
                static const char PREPROC[] = "include define ifdef ifndef if else elif endif pragma undef error warning line";
                if (d > ds && word_in_list(code + ds, d - ds, PREPROC, false)) {
                    size_t end = find_line_end(code, len, d);
                    if (!tok_push(out, i, end, len, MP_TOK_PREPROC)) return false;
                    i = end;
                    continue;
                }
            }
        }

        /* C-like line and block comments */
        if ((c_like || sql_comment) && c == '/' && i + 1 < len) {
            if (c_like && code[i + 1] == '/') {
                size_t end = find_line_end(code, len, i + 2);
                if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
                i = end;
                continue;
            }
            if (code[i + 1] == '*') {
                size_t j = i + 2;
                while (j + 1 < len && !(code[j] == '*' && code[j + 1] == '/')) j++;
                size_t end = (j + 1 < len) ? j + 2 : len;
                if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
                i = end;
                continue;
            }
        }

        /* SQL -- line comment */
        if (sql_comment && c == '-' && i + 1 < len && code[i + 1] == '-') {
            size_t end = find_line_end(code, len, i + 2);
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }

        /* PowerShell <# ... #> block comment */
        if (lang == LANG_POWERSHELL && c == '<' && i + 1 < len && code[i + 1] == '#') {
            size_t j = i + 2;
            while (j + 1 < len && !(code[j] == '#' && code[j + 1] == '>')) j++;
            size_t end = (j + 1 < len) ? j + 2 : len;
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }

        /* # line comment */
        if (hash_comment && c == '#') {
            size_t end = find_line_end(code, len, i + 1);
            if (!tok_push(out, i, end, len, MP_TOK_COMMENT)) return false;
            i = end;
            continue;
        }

        /* Python triple-quoted strings */
        if (lang == LANG_PYTHON && (c == '"' || c == '\'') &&
            i + 2 < len && code[i + 1] == c && code[i + 2] == c) {
            size_t j = i + 3;
            while (j < len) {
                if (code[j] == '\\') { j += 2; if (j > len) j = len; continue; }
                if (j + 2 < len && code[j] == c && code[j + 1] == c && code[j + 2] == c) {
                    j += 3;
                    break;
                }
                j++;
            }
            if (!tok_push(out, i, j, len, MP_TOK_STRING)) return false;
            i = j > len ? len : j;
            continue;
        }

        /* Quoted strings */
        if (c == '"' || c == '\'' || (c == '`' && lang != LANG_POWERSHELL)) {
            size_t end = scan_quoted(code, len, i, c);
            if (!tok_push(out, i, end, len, MP_TOK_STRING)) return false;
            i = end;
            continue;
        }

        /* Numbers */
        if (isdigit((unsigned char)c)) {
            size_t end = scan_number(code, len, i);
            if (!tok_push(out, i, end, len, MP_TOK_NUMBER)) return false;
            i = end;
            continue;
        }

        /* Identifiers / keywords / types / function calls */
        if (is_ident_start(c)) {
            size_t start = i++;
            while (i < len && is_ident_char(code[i])) i++;
            size_t wlen = i - start;
            if ((lang == LANG_BASH || lang == LANG_POWERSHELL) && code[start] == '$' && wlen > 1) {
                if (!tok_push(out, start, i, len, MP_TOK_PROP)) return false;
                continue;
            }
            if (is_keyword(lang, code + start, wlen)) {
                if (!tok_push(out, start, i, len, MP_TOK_KEYWORD)) return false;
            } else if (is_common_type(code + start, wlen)) {
                if (!tok_push(out, start, i, len, MP_TOK_TYPE)) return false;
            } else {
                size_t look = i;
                while (look < len && (code[look] == ' ' || code[look] == '\t')) look++;
                if (look < len && code[look] == '(') {
                    if (!tok_push(out, start, i, len, MP_TOK_FUNC)) return false;
                }
            }
            continue;
        }

        /* Punctuation */
        if (c == '{' || c == '}' || c == '(' || c == ')' || c == '[' || c == ']' || c == ';' || c == ',') {
            if (!tok_push(out, i, i + 1, len, MP_TOK_PUNCT)) return false;
        }
        i++;
    }
    return true;
}
