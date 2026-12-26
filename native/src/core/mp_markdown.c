#include "mp_markdown.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * URI Security Validators (1:1 parity with src/ui/markdown-extensions.js)
 * ============================================================================ */

static void trim_ws_slice(const char *s, size_t len, const char **out_p, size_t *out_n) {
    size_t a = 0, b = len;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    *out_p = s + a;
    *out_n = b - a;
}

bool mp_is_allowed_link_uri(const char *uri, size_t len) {
    if (!uri) return false;
    const char *p = NULL;
    size_t n = 0;
    trim_ws_slice(uri, len, &p, &n);
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c <= 0x1F || c == 0x7F) return false;
    }
    if (p[0] == '#') return true;
    if (n >= 8 && mp_ascii_ncasecmp(p, "https://", 8) == 0) return true;
    if (n >= 7 && mp_ascii_ncasecmp(p, "http://", 7) == 0) return true;
    if (n >= 7 && mp_ascii_ncasecmp(p, "mailto:", 7) == 0) return true;
    if (n >= 2 && ((p[0] == '/' && p[1] == '/') || (p[0] == '\\' && p[1] == '\\'))) return false;

    /* Reject any other scheme (colon before first '/', '?', or '#') */
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c == '/' || c == '?' || c == '#') break;
        if (c == ':') return false;
    }
    return true;
}

bool mp_is_safe_image_uri(const char *uri, size_t len) {
    if (!uri) return false;
    const char *p = NULL;
    size_t n = 0;
    trim_ws_slice(uri, len, &p, &n);
    if (n < 22) return false;
    static const char *const PREFIXES[] = {
        "data:image/png;base64,",
        "data:image/jpeg;base64,",
        "data:image/jpg;base64,",
        "data:image/gif;base64,",
        "data:image/webp;base64,",
        "data:image/bmp;base64,",
        "data:image/avif;base64,"
    };
    size_t pref_len = 0;
    for (size_t i = 0; i < sizeof(PREFIXES) / sizeof(PREFIXES[0]); i++) {
        size_t pl = strlen(PREFIXES[i]);
        if (n > pl && mp_ascii_ncasecmp(p, PREFIXES[i], pl) == 0) {
            pref_len = pl;
            break;
        }
    }
    if (pref_len == 0) return false;
    bool has_b64 = false;
    for (size_t i = pref_len; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=') {
            has_b64 = true;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        } else {
            return false;
        }
    }
    return has_b64;
}

bool mp_is_live_cell_link(const char *uri, size_t len, const char **out_id, size_t *out_id_len) {
    static const char PREFIX[] = "#markpad-cell-";
    const size_t plen = sizeof(PREFIX) - 1;
    if (!uri || len <= plen) return false;
    if (memcmp(uri, PREFIX, plen) != 0) return false;
    size_t id_len = len - plen;
    if (id_len < 1 || id_len > 80) return false;
    for (size_t i = plen; i < len; i++) {
        unsigned char c = (unsigned char)uri[i];
        if (!isalnum(c) && c != '_' && c != '-') return false;
    }
    if (out_id) *out_id = uri + plen;
    if (out_id_len) *out_id_len = id_len;
    return true;
}

/* ============================================================================
 * Table Cell Counter & Raw Preservation Detector
 * ============================================================================ */

size_t mp_md_count_table_cells(const char *line, size_t len) {
    if (!line || len == 0) return 0;
    const char *p = NULL;
    size_t n = 0;
    trim_ws_slice(line, len, &p, &n);
    if (n == 0) return 0;

    size_t start = 0, end = n;
    if (p[start] == '|') start++;
    if (end > start && p[end - 1] == '|') {
        size_t slashes = 0;
        size_t k = end - 1;
        while (k > start && p[k - 1] == '\\') { slashes++; k--; }
        if (slashes % 2 == 0) end--;
    }
    if (start >= end) return 0;

    size_t count = 1;
    size_t i = start;
    while (i < end) {
        char ch = p[i];
        if (ch == '\\') { i += 2; continue; }
        if (ch == '`') {
            size_t ticks = 1;
            while (i + ticks < end && p[i + ticks] == '`') ticks++;
            size_t close = (size_t)-1;
            for (size_t j = i + ticks; j < end; j++) {
                if (p[j] == '`') {
                    size_t run = 1;
                    while (j + run < end && p[j + run] == '`') run++;
                    if (run == ticks) { close = j + run; break; }
                    j += run - 1;
                }
            }
            if (close != (size_t)-1) { i = close; continue; }
            i += ticks;
            continue;
        }
        if (ch == '|') count++;
        i++;
    }
    return count;
}

static bool is_table_delim_row(const char *line, size_t len) {
    if (!line || len == 0) return false;
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i < len && line[i] == '|') {
        i++;
        while (i < len && line[i] == ' ') i++;
    }
    size_t cells = 0;
    while (i < len) {
        if (line[i] == ':') i++;
        size_t dashes = 0;
        while (i < len && line[i] == '-') { dashes++; i++; }
        if (dashes == 0) return false;
        if (i < len && line[i] == ':') i++;
        cells++;
        while (i < len && line[i] == ' ') i++;
        if (i == len) break;
        if (line[i] != '|') return false;
        i++;
        while (i < len && line[i] == ' ') i++;
        if (i == len) break;
    }
    return cells > 0;
}

static bool is_hr_line(const char *line, size_t len, char *out_ch) {
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i >= len) return false;
    char ch = line[i];
    if (ch != '-' && ch != '_' && ch != '*') return false;
    size_t count = 0;
    for (; i < len; i++) {
        if (line[i] == ch) count++;
        else if (line[i] != ' ' && line[i] != '\t') return false;
    }
    if (count >= 3) {
        if (out_ch) *out_ch = ch;
        return true;
    }
    return false;
}

static bool is_atx_heading_line(const char *line, size_t len, int *out_level,
                                size_t *out_text_start, size_t *out_text_end) {
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    size_t hashes = 0;
    while (i + hashes < len && line[i + hashes] == '#') hashes++;
    if (hashes < 1 || hashes > 6) return false;
    size_t p = i + hashes;
    if (p < len && line[p] != ' ' && line[p] != '\t') return false;
    while (p < len && (line[p] == ' ' || line[p] == '\t')) p++;
    size_t end = len;
    while (end > p && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
    /* Strip optional closing hashes preceded by whitespace */
    size_t h_end = end;
    while (h_end > p && line[h_end - 1] == '#') h_end--;
    if (h_end < end && (h_end == p || line[h_end - 1] == ' ' || line[h_end - 1] == '\t')) {
        end = h_end;
        while (end > p && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
    }
    if (out_level) *out_level = (int)hashes;
    if (out_text_start) *out_text_start = p;
    if (out_text_end) *out_text_end = end;
    return true;
}

static bool is_html_block_tag_name(const char *s, size_t n) {
    static const char *const TAGS[] = {
        "address", "article", "aside", "base", "basefont", "blockquote", "body",
        "caption", "center", "col", "colgroup", "dd", "details", "dialog", "dir",
        "div", "dl", "dt", "fieldset", "figcaption", "figure", "footer", "form",
        "frame", "frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header",
        "hr", "html", "iframe", "legend", "li", "link", "main", "menu", "menuitem",
        "meta", "nav", "noframes", "ol", "optgroup", "option", "p", "param", "pre",
        "script", "search", "section", "style", "summary", "table", "tbody", "td",
        "textarea", "tfoot", "th", "thead", "title", "tr", "track", "ul"
    };
    for (size_t i = 0; i < sizeof(TAGS) / sizeof(TAGS[0]); i++) {
        if (strlen(TAGS[i]) == n && mp_ascii_ncasecmp(s, TAGS[i], n) == 0) return true;
    }
    return false;
}

static bool is_html_block_start(const char *line, size_t len, char *out_tag, size_t out_cap) {
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i >= len || line[i] != '<') return false;
    if (i + 3 < len && memcmp(line + i, "<!--", 4) == 0) {
        if (out_tag && out_cap > 4) { memcpy(out_tag, "!--", 4); }
        return true;
    }
    size_t p = i + 1;
    if (p < len && line[p] == '/') p++;
    size_t ts = p;
    while (p < len && (isalnum((unsigned char)line[p]))) p++;
    size_t tn = p - ts;
    if (tn == 0 || !is_html_block_tag_name(line + ts, tn)) return false;
    if (p < len && line[p] != ' ' && line[p] != '\t' && line[p] != '>' && line[p] != '/') return false;
    if (out_tag && out_cap > 0) {
        size_t copy = tn < out_cap - 1 ? tn : out_cap - 1;
        for (size_t k = 0; k < copy; k++) out_tag[k] = (char)tolower((unsigned char)line[ts + k]);
        out_tag[copy] = '\0';
    }
    return true;
}

static bool is_list_marker_start(const char *line, size_t len) {
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i >= len) return false;
    if (line[i] == '-' || line[i] == '*' || line[i] == '+') {
        return i + 1 < len && (line[i + 1] == ' ' || line[i + 1] == '\t');
    }
    if (isdigit((unsigned char)line[i])) {
        size_t d = i;
        while (d < len && d - i < 9 && isdigit((unsigned char)line[d])) d++;
        if (d < len && (line[d] == '.' || line[d] == ')') &&
            d + 1 < len && (line[d + 1] == ' ' || line[d + 1] == '\t')) {
            return true;
        }
    }
    return false;
}

static bool is_table_end_line(const char *line, size_t len) {
    if (is_hr_line(line, len, NULL)) return true;
    if (is_atx_heading_line(line, len, NULL, NULL, NULL)) return true;
    size_t i = 0;
    while (i < len && i < 3 && line[i] == ' ') i++;
    if (i < len && line[i] == '>') return true;
    if ((len >= 4 && memcmp(line, "    ", 4) == 0) || (i < len && line[i] == '\t')) return true;
    if (is_list_marker_start(line, len)) return true;
    if (is_html_block_start(line, len, NULL, 0)) return true;
    return false;
}

typedef struct {
    const char *ptr;
    size_t      len;
} LineSpan;

static bool split_lines_view(const char *s, size_t len, LineSpan **out_lines, size_t *out_count) {
    size_t cap = 64, count = 0;
    LineSpan *arr = (LineSpan *)malloc(cap * sizeof(LineSpan));
    if (!arr) return false;
    size_t i = 0;
    for (;;) {
        size_t start = i;
        while (i < len && s[i] != '\n') i++;
        size_t end = i;
        if (end > start && s[end - 1] == '\r') end--;
        if (count == cap) {
            cap *= 2;
            LineSpan *p = (LineSpan *)realloc(arr, cap * sizeof(LineSpan));
            if (!p) { free(arr); return false; }
            arr = p;
        }
        arr[count].ptr = s + start;
        arr[count].len = end - start;
        count++;
        if (i >= len) break;
        i++; /* skip '\n' */
    }
    *out_lines = arr;
    *out_count = count;
    return true;
}

static bool line_is_blank(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r') return false;
    }
    return true;
}

static bool has_ref_def_or_math(const char *line, size_t len, MpRawReason *reason) {
    /* Strip <u>/</u>, inline `...`, and \< before checking */
    MpBuf b;
    mp_buf_init(&b);
    for (size_t i = 0; i < len; ) {
        if (line[i] == '\\' && i + 1 < len && line[i + 1] == '<') { i += 2; continue; }
        if (line[i] == '`') {
            size_t j = i + 1;
            while (j < len && line[j] != '`') j++;
            if (j < len) { i = j + 1; continue; }
        }
        if (line[i] == '<') {
            if (i + 3 <= len && mp_ascii_ncasecmp(line + i, "<u>", 3) == 0) { i += 3; continue; }
            if (i + 4 <= len && mp_ascii_ncasecmp(line + i, "</u>", 4) == 0) { i += 4; continue; }
        }
        mp_buf_push_char(&b, line[i++]);
    }
    const char *s = b.data ? b.data : "";
    size_t n = b.len;
    bool hit = false;
    if (n >= 2 && s[0] == '$' && s[1] == '$') {
        hit = true;
        if (reason) *reason = MP_RAW_DISPLAY_MATH;
    } else {
        size_t p = 0;
        while (p < n && p < 3 && s[p] == ' ') p++;
        if (p < n && s[p] == '[') {
            size_t q = p + 1;
            while (q < n && s[q] != ']') q++;
            if (q > p + 1 && q + 1 < n && s[q] == ']' && s[q + 1] == ':') {
                hit = true;
                if (reason) *reason = MP_RAW_REF_DEF;
            }
        }
    }
    mp_buf_free(&b);
    return hit;
}

static bool is_nested_html_trigger_tag(const char *tag) {
    static const char *const TRIGGERS[] = {
        "div", "table", "details", "script", "style", "iframe", "form", "section", "article"
    };
    for (size_t i = 0; i < sizeof(TRIGGERS) / sizeof(TRIGGERS[0]); i++) {
        if (strcmp(tag, TRIGGERS[i]) == 0) return true;
    }
    return false;
}

bool mp_md_needs_raw_preservation(const char *text, size_t len, MpRawReason *out_reason) {
    if (out_reason) *out_reason = MP_RAW_NONE;
    if (!text || len == 0) return false;

    /* Strip UTF-8 BOM */
    if (len >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) {
        text += 3;
        len  -= 3;
    }
    if (len > 8u * 1024u * 1024u) {
        if (out_reason) *out_reason = MP_RAW_TOO_LARGE;
        return true;
    }

    LineSpan *lines = NULL;
    size_t nlines = 0;
    if (!split_lines_view(text, len, &lines, &nlines)) return false;

    bool in_fence = false;
    MpFence fence = { 0, 0 };
    int html_nesting = 0;
    bool result = false;

    for (size_t i = 0; i < nlines; i++) {
        const char *raw = lines[i].ptr;
        size_t rlen = lines[i].len;

        if (i == 0 && rlen == 3 && memcmp(raw, "---", 3) == 0) {
            if (out_reason) *out_reason = MP_RAW_FRONT_MATTER;
            result = true;
            break;
        }
        if (in_fence) {
            if (mp_is_fence_close(raw, rlen, fence)) in_fence = false;
            continue;
        }
        MpFence opened;
        if (mp_is_fence_open(raw, rlen, &opened)) {
            in_fence = true;
            fence = opened;
            continue;
        }

        /* Malformed GFM table check */
        if (i + 1 < nlines && !line_is_blank(raw, rlen)) {
            const char *next = lines[i + 1].ptr;
            size_t next_len = lines[i + 1].len;
            if (memchr(next, '-', next_len) != NULL &&
                (memchr(raw, '|', rlen) != NULL || memchr(next, '|', next_len) != NULL) &&
                is_table_delim_row(next, next_len)) {
                size_t header_cols = mp_md_count_table_cells(raw, rlen);
                size_t delim_cols  = mp_md_count_table_cells(next, next_len);
                if (header_cols > 0 && header_cols == delim_cols) {
                    size_t j = i + 2;
                    while (j < nlines) {
                        const char *bl = lines[j].ptr;
                        size_t blen = lines[j].len;
                        if (line_is_blank(bl, blen)) break;
                        if (mp_is_fence_open(bl, blen, NULL) || is_table_end_line(bl, blen)) break;
                        if (mp_md_count_table_cells(bl, blen) > header_cols) {
                            if (out_reason) *out_reason = MP_RAW_MALFORMED_TABLE;
                            result = true;
                            break;
                        }
                        j++;
                    }
                    size_t total_rows = 1 + (j - (i + 2));
                    if (!result && (header_cols > 100000u / total_rows)) {
                        if (out_reason) *out_reason = MP_RAW_MALFORMED_TABLE;
                        result = true;
                    }
                    if (result) break;
                    i = j - 1;
                    continue;
                }
            }
        }

        /* Nested HTML block detection (e.g. <div><div>...</div></div> or <details>/<script>/<table>) */
        char tag[32];
        if (is_html_block_start(raw, rlen, tag, sizeof(tag)) && strcmp(tag, "!--") != 0) {
            if (is_nested_html_trigger_tag(tag)) {
                /* Check if closing tag is missing on same line or another block tag nests inside */
                bool is_close = false;
                size_t p = 0;
                while (p < rlen && raw[p] == ' ') p++;
                if (p + 1 < rlen && raw[p] == '<' && raw[p + 1] == '/') is_close = true;

                if (strcmp(tag, "details") == 0 || strcmp(tag, "script") == 0 ||
                    strcmp(tag, "style") == 0 || strcmp(tag, "table") == 0 ||
                    strcmp(tag, "iframe") == 0 || strcmp(tag, "form") == 0) {
                    if (out_reason) *out_reason = MP_RAW_NESTED_HTML;
                    result = true;
                    break;
                }
                if (!is_close) {
                    /* Check for nested open tag on the same line (e.g. <div><div>) */
                    const char *second_lt = (const char *)memchr(raw + p + 1, '<', rlen - (p + 1));
                    if (second_lt && second_lt + 1 < raw + rlen && second_lt[1] != '/') {
                        if (out_reason) *out_reason = MP_RAW_NESTED_HTML;
                        result = true;
                        break;
                    }
                    html_nesting++;
                    if (html_nesting > 1) {
                        if (out_reason) *out_reason = MP_RAW_NESTED_HTML;
                        result = true;
                        break;
                    }
                    /* If same line also closes it, decrement */
                    char close_pat[40];
                    snprintf(close_pat, sizeof(close_pat), "</%s>", tag);
                    size_t clen = strlen(close_pat);
                    for (size_t k = p + 1; k + clen <= rlen; k++) {
                        if (mp_ascii_ncasecmp(raw + k, close_pat, clen) == 0) {
                            if (html_nesting > 0) html_nesting--;
                            break;
                        }
                    }
                } else {
                    if (html_nesting > 0) html_nesting--;
                }
            }
        } else if (line_is_blank(raw, rlen)) {
            html_nesting = 0;
        }

        MpRawReason r = MP_RAW_NONE;
        if (has_ref_def_or_math(raw, rlen, &r)) {
            if (out_reason) *out_reason = r;
            result = true;
            break;
        }
    }

    free(lines);
    return result;
}

/* ============================================================================
 * Lossless Block / Inline Document Model (Parse & Serialize)
 * ============================================================================ */

static void span_list_free(MpSpanList *sl) {
    if (!sl) return;
    for (size_t i = 0; i < sl->count; i++) {
        free(sl->items[i].text);
        free(sl->items[i].href);
        free(sl->items[i].title);
    }
    free(sl->items);
    memset(sl, 0, sizeof(*sl));
}

static MpInlineSpan *span_list_push(MpSpanList *sl, MpInlineKind kind, uint32_t marks,
                                    const char *text, size_t text_len) {
    if (sl->count == sl->cap) {
        size_t next = sl->cap ? sl->cap * 2 : 8;
        MpInlineSpan *p = (MpInlineSpan *)realloc(sl->items, next * sizeof(MpInlineSpan));
        if (!p) return NULL;
        sl->items = p;
        sl->cap   = next;
    }
    MpInlineSpan *sp = &sl->items[sl->count];
    memset(sp, 0, sizeof(*sp));
    sp->kind     = kind;
    sp->marks    = marks;
    sp->text     = mp_strdup_n(text ? text : "", text_len);
    if (!sp->text) return NULL;
    sp->text_len = text_len;
    sl->count++;
    return sp;
}

static bool span_push_plain_char(MpSpanList *sl, MpBuf *acc, char c) {
    (void)sl;
    return mp_buf_push_char(acc, c);
}

static bool flush_plain(MpSpanList *sl, MpBuf *acc, uint32_t marks) {
    if (acc->len == 0) return true;
    MpInlineKind kind = MP_SPAN_TEXT;
    if (marks & MP_MARK_BOLD) kind = MP_SPAN_BOLD;
    else if (marks & MP_MARK_ITALIC) kind = MP_SPAN_ITALIC;
    else if (marks & MP_MARK_UNDERLINE) kind = MP_SPAN_UNDERLINE;
    else if (marks & MP_MARK_STRIKE) kind = MP_SPAN_STRIKE;
    MpInlineSpan *sp = span_list_push(sl, kind, marks, acc->data, acc->len);
    mp_buf_clear(acc);
    return sp != NULL;
}

static bool is_ascii_punct_escapable(char c) {
    return strchr("\\`*_{}[]()#+-.!|<>~", c) != NULL;
}

static bool parse_inlines_rec(const char *s, size_t len, MpSpanList *out, uint32_t marks, int depth) {
    if (depth > 16) {
        return span_list_push(out, MP_SPAN_TEXT, marks, s, len) != NULL;
    }
    MpBuf acc;
    mp_buf_init(&acc);
    size_t i = 0;

    while (i < len) {
        char c = s[i];

        /* Escaped \[label\](url) or \[label](url) -> plain text span without autolink! */
        if (c == '\\' && i + 1 < len && s[i + 1] == '[') {
            size_t j = i + 2;
            bool closed = false;
            while (j < len && s[j] != '\n') {
                if (s[j] == '\\' && j + 1 < len) {
                    if (s[j + 1] == ']') { closed = true; j += 2; break; }
                    j += 2;
                    continue;
                }
                if (s[j] == '[') break;
                if (s[j] == ']') { closed = true; j++; break; }
                j++;
            }
            if (closed && j < len && s[j] == '(') {
                size_t close_p = j + 1;
                while (close_p < len && s[close_p] != ')' && s[close_p] != '\n') close_p++;
                if (close_p < len && s[close_p] == ')') {
                    if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                    MpBuf lit;
                    mp_buf_init(&lit);
                    mp_buf_push_char(&lit, '[');
                    for (size_t k = i + 2; k < j; k++) {
                        if (s[k] == '\\' && k + 1 < j && (s[k + 1] == ']' || s[k + 1] == '[' || s[k + 1] == '\\')) {
                            k++;
                        }
                        mp_buf_push_char(&lit, s[k]);
                    }
                    mp_buf_push_bytes(&lit, s + j, (close_p + 1) - j);
                    MpInlineSpan *sp = span_list_push(out, MP_SPAN_TEXT, marks, lit.data, lit.len);
                    mp_buf_free(&lit);
                    if (!sp) { mp_buf_free(&acc); return false; }
                    sp->escaped_link_bracket = true;
                    i = close_p + 1;
                    continue;
                }
            }
        }

        /* Backslash escape */
        if (c == '\\' && i + 1 < len && is_ascii_punct_escapable(s[i + 1])) {
            if (!span_push_plain_char(out, &acc, s[i + 1])) { mp_buf_free(&acc); return false; }
            i += 2;
            continue;
        }

        /* Inline code span `...` */
        if (c == '`') {
            size_t ticks = 1;
            while (i + ticks < len && s[i + ticks] == '`') ticks++;
            size_t close = (size_t)-1;
            for (size_t j = i + ticks; j < len; j++) {
                if (s[j] == '`') {
                    size_t run = 1;
                    while (j + run < len && s[j + run] == '`') run++;
                    if (run == ticks) { close = j; break; }
                    j += run - 1;
                }
            }
            if (close != (size_t)-1) {
                if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                const char *cs = s + i + ticks;
                size_t clen = close - (i + ticks);
                if (clen >= 2 && cs[0] == ' ' && cs[clen - 1] == ' ') {
                    bool all_sp = true;
                    for (size_t k = 0; k < clen; k++) if (cs[k] != ' ') { all_sp = false; break; }
                    if (!all_sp) { cs++; clen -= 2; }
                }
                if (!span_list_push(out, MP_SPAN_CODE, marks | MP_MARK_CODE, cs, clen)) {
                    mp_buf_free(&acc);
                    return false;
                }
                i = close + ticks;
                continue;
            }
            if (!mp_buf_push_bytes(&acc, s + i, ticks)) { mp_buf_free(&acc); return false; }
            i += ticks;
            continue;
        }

        /* Image ![alt](src "title") or Link [text](href "title") */
        if (c == '[' || (c == '!' && i + 1 < len && s[i + 1] == '[')) {
            bool is_img = (c == '!');
            size_t lb_start = is_img ? i + 2 : i + 1;
            size_t lb_end = lb_start;
            int nested = 0;
            bool found_rb = false;
            while (lb_end < len) {
                if (s[lb_end] == '\\' && lb_end + 1 < len) { lb_end += 2; continue; }
                if (s[lb_end] == '[') nested++;
                else if (s[lb_end] == ']') {
                    if (nested == 0) { found_rb = true; break; }
                    nested--;
                }
                lb_end++;
            }
            if (found_rb && lb_end + 1 < len && s[lb_end + 1] == '(') {
                size_t u_start = lb_end + 2;
                size_t u_end = u_start;
                int pdepth = 0;
                bool found_rp = false;
                while (u_end < len) {
                    if (s[u_end] == '\\' && u_end + 1 < len) { u_end += 2; continue; }
                    if (s[u_end] == '(') pdepth++;
                    else if (s[u_end] == ')') {
                        if (pdepth == 0) { found_rp = true; break; }
                        pdepth--;
                    }
                    u_end++;
                }
                if (found_rp) {
                    if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                    const char *raw_u = s + u_start;
                    size_t raw_ulen = u_end - u_start;
                    const char *tu = NULL;
                    size_t tun = 0;
                    trim_ws_slice(raw_u, raw_ulen, &tu, &tun);

                    /* Optional title in "..." or '...' at end */
                    const char *href_p = tu;
                    size_t href_n = tun;
                    const char *title_p = NULL;
                    size_t title_n = 0;
                    if (tun >= 3 && (tu[tun - 1] == '"' || tu[tun - 1] == '\'')) {
                        char q = tu[tun - 1];
                        size_t qopen = tun - 1;
                        while (qopen > 0 && tu[qopen - 1] != q) qopen--;
                        if (qopen >= 2 && (tu[qopen - 2] == ' ' || tu[qopen - 2] == '\t')) {
                            title_p = tu + qopen;
                            title_n = (tun - 1) - qopen;
                            href_n  = qopen - 1;
                            while (href_n > 0 && (href_p[href_n - 1] == ' ' || href_p[href_n - 1] == '\t')) href_n--;
                        }
                    }
                    if (href_n >= 2 && href_p[0] == '<' && href_p[href_n - 1] == '>') {
                        href_p++;
                        href_n -= 2;
                    }

                    MpInlineSpan *sp = span_list_push(out, is_img ? MP_SPAN_IMAGE : MP_SPAN_LINK,
                                                      marks, s + lb_start, lb_end - lb_start);
                    if (!sp) { mp_buf_free(&acc); return false; }
                    sp->href = mp_strdup_n(href_p, href_n);
                    sp->href_len = href_n;
                    if (title_p) {
                        sp->title = mp_strdup_n(title_p, title_n);
                        sp->title_len = title_n;
                    }
                    if (is_img) {
                        sp->uri_safe = mp_is_safe_image_uri(href_p, href_n);
                    } else {
                        sp->uri_safe = mp_is_allowed_link_uri(href_p, href_n);
                        sp->is_live_cell = mp_is_live_cell_link(href_p, href_n, NULL, NULL);
                    }
                    i = u_end + 1;
                    continue;
                }
            }
        }

        /* Inline <u>...</u> */
        if (c == '<' && i + 3 < len && mp_ascii_ncasecmp(s + i, "<u>", 3) == 0) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 4 <= len; j++) {
                if (mp_ascii_ncasecmp(s + j, "</u>", 4) == 0) { close = j; break; }
            }
            if (close != (size_t)-1) {
                if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                if (!parse_inlines_rec(s + i + 3, close - (i + 3), out, marks | MP_MARK_UNDERLINE, depth + 1)) {
                    mp_buf_free(&acc);
                    return false;
                }
                i = close + 4;
                continue;
            }
        }

        /* Strikethrough ~~...~~ */
        if (c == '~' && i + 1 < len && s[i + 1] == '~') {
            size_t close = (size_t)-1;
            for (size_t j = i + 2; j + 1 < len; j++) {
                if (s[j] == '~' && s[j + 1] == '~') { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 2) {
                if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                if (!parse_inlines_rec(s + i + 2, close - (i + 2), out, marks | MP_MARK_STRIKE, depth + 1)) {
                    mp_buf_free(&acc);
                    return false;
                }
                i = close + 2;
                continue;
            }
        }

        /* Bold+Italic ***...*** */
        if ((c == '*' || c == '_') && i + 2 < len && s[i + 1] == c && s[i + 2] == c) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 2 < len; j++) {
                if (s[j] == c && s[j + 1] == c && s[j + 2] == c) { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 3) {
                if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                if (!parse_inlines_rec(s + i + 3, close - (i + 3), out,
                                       marks | MP_MARK_BOLD | MP_MARK_ITALIC, depth + 1)) {
                    mp_buf_free(&acc);
                    return false;
                }
                i = close + 3;
                continue;
            }
        }

        /* Bold **...** or __...__ */
        if ((c == '*' || c == '_') && i + 1 < len && s[i + 1] == c) {
            bool ok_open = (c == '*') || (i == 0 || !isalnum((unsigned char)s[i - 1]));
            if (ok_open && i + 2 < len && s[i + 2] != ' ' && s[i + 2] != '\t') {
                size_t close = (size_t)-1;
                for (size_t j = i + 2; j + 1 < len; j++) {
                    if (s[j] == '\\' && j + 1 < len) { j++; continue; }
                    if (s[j] == c && s[j + 1] == c && s[j - 1] != ' ' && s[j - 1] != '\t') {
                        if (c == '*' || j + 2 >= len || !isalnum((unsigned char)s[j + 2])) {
                            close = j;
                            break;
                        }
                    }
                }
                if (close != (size_t)-1) {
                    if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                    if (!parse_inlines_rec(s + i + 2, close - (i + 2), out, marks | MP_MARK_BOLD, depth + 1)) {
                        mp_buf_free(&acc);
                        return false;
                    }
                    i = close + 2;
                    continue;
                }
            }
        }

        /* Italic *...* or _..._ */
        if (c == '*' || c == '_') {
            bool ok_open = (c == '*') || (i == 0 || !isalnum((unsigned char)s[i - 1]));
            if (ok_open && i + 1 < len && s[i + 1] != ' ' && s[i + 1] != '\t' && s[i + 1] != c) {
                size_t close = (size_t)-1;
                for (size_t j = i + 1; j < len; j++) {
                    if (s[j] == '\\' && j + 1 < len) { j++; continue; }
                    if (s[j] == c && s[j - 1] != ' ' && s[j - 1] != '\t' &&
                        (j + 1 >= len || s[j + 1] != c)) {
                        if (c == '*' || j + 1 >= len || !isalnum((unsigned char)s[j + 1])) {
                            close = j;
                            break;
                        }
                    }
                }
                if (close != (size_t)-1) {
                    if (!flush_plain(out, &acc, marks)) { mp_buf_free(&acc); return false; }
                    if (!parse_inlines_rec(s + i + 1, close - (i + 1), out, marks | MP_MARK_ITALIC, depth + 1)) {
                        mp_buf_free(&acc);
                        return false;
                    }
                    i = close + 1;
                    continue;
                }
            }
        }

        if (!span_push_plain_char(out, &acc, c)) { mp_buf_free(&acc); return false; }
        i++;
    }

    bool ok = flush_plain(out, &acc, marks);
    mp_buf_free(&acc);
    return ok;
}

void mp_doc_init(MpDoc *doc) {
    if (!doc) return;
    memset(doc, 0, sizeof(*doc));
}

static void block_free(MpBlock *blk) {
    if (!blk) return;
    span_list_free(&blk->spans);
    free(blk->code_info);
    free(blk->code_text);
    free(blk->table_aligns);
    if (blk->table_cells) {
        size_t total = blk->table_rows * blk->table_cols;
        for (size_t i = 0; i < total; i++) span_list_free(&blk->table_cells[i].spans);
        free(blk->table_cells);
    }
    free(blk->html_text);
    memset(blk, 0, sizeof(*blk));
}

void mp_doc_free(MpDoc *doc) {
    if (!doc) return;
    for (size_t i = 0; i < doc->block_count; i++) block_free(&doc->blocks[i]);
    free(doc->blocks);
    memset(doc, 0, sizeof(*doc));
}

static MpBlock *doc_push_block(MpDoc *doc, MpBlockKind kind) {
    if (doc->block_count == doc->block_cap) {
        size_t next = doc->block_cap ? doc->block_cap * 2 : 16;
        MpBlock *p = (MpBlock *)realloc(doc->blocks, next * sizeof(MpBlock));
        if (!p) return NULL;
        doc->blocks    = p;
        doc->block_cap = next;
    }
    MpBlock *blk = &doc->blocks[doc->block_count];
    memset(blk, 0, sizeof(*blk));
    blk->kind = kind;
    doc->block_count++;
    return blk;
}

/* Parse a list item line, supporting leading spaces and tab-nested lists! */
static bool try_parse_list_item(const char *line, size_t len, MpListKind *out_kind,
                                char *out_marker, int *out_num, bool *out_checked,
                                int *out_depth, bool *out_indent_tab,
                                const char **out_body, size_t *out_body_len) {
    size_t i = 0;
    int depth = 0;
    bool used_tab = false;
    size_t spaces = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) {
        if (line[i] == '\t') {
            depth++;
            used_tab = true;
            spaces = 0;
        } else {
            spaces++;
            if (spaces == 2) { depth++; spaces = 0; }
        }
        i++;
    }
    /* Note: 4+ leading spaces WITHOUT a list marker is a code block; here we only succeed if a list marker follows. */
    if (i >= len) return false;

    if (line[i] == '-' || line[i] == '*' || line[i] == '+') {
        if (i + 1 >= len || (line[i + 1] != ' ' && line[i + 1] != '\t')) return false;
        char marker = line[i];
        size_t p = i + 2;
        if (p + 3 <= len && line[p] == '[' &&
            (line[p + 1] == ' ' || line[p + 1] == 'x' || line[p + 1] == 'X') &&
            line[p + 2] == ']' && (p + 3 == len || line[p + 3] == ' ' || line[p + 3] == '\t')) {
            *out_kind = MP_LIST_TASK;
            *out_marker = marker;
            *out_num = 0;
            *out_checked = (line[p + 1] == 'x' || line[p + 1] == 'X');
            *out_depth = depth;
            *out_indent_tab = used_tab;
            size_t b = (p + 3 < len) ? p + 4 : p + 3;
            *out_body = line + b;
            *out_body_len = len - b;
            return true;
        }
        *out_kind = MP_LIST_BULLET;
        *out_marker = marker;
        *out_num = 0;
        *out_checked = false;
        *out_depth = depth;
        *out_indent_tab = used_tab;
        *out_body = line + p;
        *out_body_len = len - p;
        return true;
    }

    if (isdigit((unsigned char)line[i])) {
        size_t d = i;
        int num = 0;
        while (d < len && d - i < 9 && isdigit((unsigned char)line[d])) {
            num = num * 10 + (line[d] - '0');
            d++;
        }
        if (d < len && (line[d] == '.' || line[d] == ')') &&
            d + 1 < len && (line[d + 1] == ' ' || line[d + 1] == '\t')) {
            *out_kind = MP_LIST_ORDERED;
            *out_marker = line[d];
            *out_num = num;
            *out_checked = false;
            *out_depth = depth;
            *out_indent_tab = used_tab;
            *out_body = line + d + 2;
            *out_body_len = len - (d + 2);
            return true;
        }
    }
    return false;
}

static bool split_table_row_cells(const char *line, size_t len, size_t expected_cols, MpTableCell *cells) {
    const char *p = NULL;
    size_t n = 0;
    trim_ws_slice(line, len, &p, &n);
    size_t start = 0, end = n;
    if (start < end && p[start] == '|') start++;
    if (end > start && p[end - 1] == '|') {
        size_t slashes = 0, k = end - 1;
        while (k > start && p[k - 1] == '\\') { slashes++; k--; }
        if (slashes % 2 == 0) end--;
    }

    size_t col = 0;
    size_t i = start;
    MpBuf cell_buf;
    mp_buf_init(&cell_buf);

    while (col < expected_cols) {
        mp_buf_clear(&cell_buf);
        while (i < end) {
            char ch = p[i];
            if (ch == '\\' && i + 1 < end && p[i + 1] == '|') {
                mp_buf_push_char(&cell_buf, '|');
                i += 2;
                continue;
            }
            if (ch == '`') {
                size_t ticks = 1;
                while (i + ticks < end && p[i + ticks] == '`') ticks++;
                size_t close = (size_t)-1;
                for (size_t j = i + ticks; j < end; j++) {
                    if (p[j] == '`') {
                        size_t run = 1;
                        while (j + run < end && p[j + run] == '`') run++;
                        if (run == ticks) { close = j + run; break; }
                        j += run - 1;
                    }
                }
                if (close != (size_t)-1) {
                    mp_buf_push_bytes(&cell_buf, p + i, close - i);
                    i = close;
                    continue;
                }
                mp_buf_push_bytes(&cell_buf, p + i, ticks);
                i += ticks;
                continue;
            }
            if (ch == '|') { i++; break; }
            mp_buf_push_char(&cell_buf, ch);
            i++;
        }
        const char *tp = NULL;
        size_t tn = 0;
        trim_ws_slice(cell_buf.data ? cell_buf.data : "", cell_buf.len, &tp, &tn);
        if (tn > 0 && !parse_inlines_rec(tp, tn, &cells[col].spans, 0, 0)) {
            mp_buf_free(&cell_buf);
            return false;
        }
        col++;
    }
    mp_buf_free(&cell_buf);
    return true;
}

static void parse_table_aligns(const char *line, size_t len, size_t cols, MpTableAlign *aligns) {
    for (size_t c = 0; c < cols; c++) aligns[c] = MP_ALIGN_NONE;
    const char *p = NULL;
    size_t n = 0;
    trim_ws_slice(line, len, &p, &n);
    size_t i = 0;
    if (i < n && p[i] == '|') i++;
    size_t col = 0;
    while (i < n && col < cols) {
        size_t cs = i;
        while (i < n && p[i] != '|') i++;
        const char *tp = NULL;
        size_t tn = 0;
        trim_ws_slice(p + cs, i - cs, &tp, &tn);
        if (tn > 0) {
            bool left  = tp[0] == ':';
            bool right = tp[tn - 1] == ':';
            if (left && right) aligns[col] = MP_ALIGN_CENTER;
            else if (left)     aligns[col] = MP_ALIGN_LEFT;
            else if (right)    aligns[col] = MP_ALIGN_RIGHT;
            else               aligns[col] = MP_ALIGN_NONE;
        }
        col++;
        if (i < n && p[i] == '|') i++;
    }
}

bool mp_md_parse(const char *text, size_t len, MpDoc *doc) {
    if (!doc) return false;
    mp_doc_init(doc);
    if (!text) { text = ""; len = 0; }

    doc->needs_raw_preservation = mp_md_needs_raw_preservation(text, len, &doc->raw_reason);

    /* Detect & strip UTF-8 BOM */
    if (len >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) {
        doc->has_bom = true;
        text += 3;
        len  -= 3;
    }

    /* Detect CRLF */
    for (size_t i = 0; i + 1 < len; i++) {
        if (text[i] == '\r' && text[i + 1] == '\n') { doc->use_crlf = true; break; }
    }
    if (len > 0 && text[len - 1] == '\n') {
        doc->trailing_newline = true;
        len--;
        if (len > 0 && text[len - 1] == '\r') len--;
    }

    if (len == 0) return true;

    LineSpan *lines = NULL;
    size_t nlines = 0;
    if (!split_lines_view(text, len, &lines, &nlines)) return false;

    size_t i = 0;
    while (i < nlines) {
        const char *line = lines[i].ptr;
        size_t l = lines[i].len;

        if (line_is_blank(line, l)) {
            i++;
            continue;
        }

        /* 1. Fenced code block */
        MpFence fence;
        if (mp_is_fence_open(line, l, &fence)) {
            size_t p = 0;
            while (p < l && line[p] == ' ') p++;
            p += fence.len;
            const char *info_p = NULL;
            size_t info_n = 0;
            trim_ws_slice(line + p, l - p, &info_p, &info_n);

            MpBuf code_buf;
            mp_buf_init(&code_buf);
            i++;
            bool first_code = true;
            while (i < nlines) {
                if (mp_is_fence_close(lines[i].ptr, lines[i].len, fence)) {
                    i++;
                    break;
                }
                if (!first_code) mp_buf_push_char(&code_buf, '\n');
                first_code = false;
                mp_buf_push_bytes(&code_buf, lines[i].ptr, lines[i].len);
                i++;
            }
            MpBlock *blk = doc_push_block(doc, MP_BLK_CODE);
            if (!blk) { mp_buf_free(&code_buf); free(lines); mp_doc_free(doc); return false; }
            blk->fence_char = fence.ch;
            blk->fence_len  = fence.len;
            blk->code_info  = mp_strdup_n(info_p, info_n);
            blk->code_text  = mp_buf_detach(&code_buf, &blk->code_text_len);
            continue;
        }

        /* 2. ATX Heading */
        int hlevel = 0;
        size_t hstart = 0, hend = 0;
        if (is_atx_heading_line(line, l, &hlevel, &hstart, &hend)) {
            MpBlock *blk = doc_push_block(doc, MP_BLK_HEADING);
            if (!blk) { free(lines); mp_doc_free(doc); return false; }
            blk->heading_level = hlevel;
            if (hend > hstart) {
                parse_inlines_rec(line + hstart, hend - hstart, &blk->spans, 0, 0);
            }
            i++;
            continue;
        }

        /* 3. Thematic break (HR) */
        char hr_ch = '-';
        if (is_hr_line(line, l, &hr_ch)) {
            MpBlock *blk = doc_push_block(doc, MP_BLK_HR);
            if (!blk) { free(lines); mp_doc_free(doc); return false; }
            blk->hr_char = hr_ch;
            i++;
            continue;
        }

        /* 4. Blockquote */
        {
            size_t p = 0;
            while (p < l && p < 3 && line[p] == ' ') p++;
            if (p < l && line[p] == '>') {
                int qdepth = 0;
                while (p < l && line[p] == '>') {
                    qdepth++;
                    p++;
                    if (p < l && line[p] == ' ') p++;
                }
                MpBuf qb;
                mp_buf_init(&qb);
                mp_buf_push_bytes(&qb, line + p, l - p);
                i++;
                /* Collect consecutive quote lines of same depth */
                while (i < nlines) {
                    const char *nl = lines[i].ptr;
                    size_t nlen = lines[i].len;
                    size_t q = 0;
                    while (q < nlen && q < 3 && nl[q] == ' ') q++;
                    int d = 0;
                    while (q < nlen && nl[q] == '>') {
                        d++;
                        q++;
                        if (q < nlen && nl[q] == ' ') q++;
                    }
                    if (d != qdepth) break;
                    mp_buf_push_char(&qb, '\n');
                    mp_buf_push_bytes(&qb, nl + q, nlen - q);
                    i++;
                }
                MpBlock *blk = doc_push_block(doc, MP_BLK_BLOCKQUOTE);
                if (!blk) { mp_buf_free(&qb); free(lines); mp_doc_free(doc); return false; }
                blk->quote_depth = qdepth;
                if (qb.len > 0) parse_inlines_rec(qb.data, qb.len, &blk->spans, 0, 0);
                mp_buf_free(&qb);
                continue;
            }
        }

        /* 5. List item (including tab-nested lists!) */
        {
            MpListKind lk;
            char marker = '-';
            int num = 0, depth = 0;
            bool checked = false, used_tab = false;
            const char *body = NULL;
            size_t body_len = 0;
            if (try_parse_list_item(line, l, &lk, &marker, &num, &checked, &depth, &used_tab, &body, &body_len)) {
                MpBlock *blk = doc_push_block(doc, MP_BLK_LIST_ITEM);
                if (!blk) { free(lines); mp_doc_free(doc); return false; }
                blk->list_kind    = lk;
                blk->list_marker  = marker;
                blk->order_num    = num;
                blk->task_checked = checked;
                blk->indent_depth = depth;
                blk->indent_tab   = used_tab;
                if (body_len > 0) parse_inlines_rec(body, body_len, &blk->spans, 0, 0);
                i++;
                continue;
            }
        }

        /* 6. 4-space indented code block (NOT tab-indented paragraphs!) */
        if (l >= 4 && memcmp(line, "    ", 4) == 0) {
            MpBuf cb;
            mp_buf_init(&cb);
            bool first = true;
            while (i < nlines) {
                const char *cl = lines[i].ptr;
                size_t clen = lines[i].len;
                if (clen >= 4 && memcmp(cl, "    ", 4) == 0) {
                    if (!first) mp_buf_push_char(&cb, '\n');
                    first = false;
                    mp_buf_push_bytes(&cb, cl + 4, clen - 4);
                    i++;
                } else if (line_is_blank(cl, clen) && i + 1 < nlines &&
                           lines[i + 1].len >= 4 && memcmp(lines[i + 1].ptr, "    ", 4) == 0) {
                    mp_buf_push_char(&cb, '\n');
                    i++;
                } else {
                    break;
                }
            }
            MpBlock *blk = doc_push_block(doc, MP_BLK_CODE);
            if (!blk) { mp_buf_free(&cb); free(lines); mp_doc_free(doc); return false; }
            blk->fence_char = '\0';
            blk->fence_len  = 0;
            blk->code_info  = mp_strdup("");
            blk->code_text  = mp_buf_detach(&cb, &blk->code_text_len);
            continue;
        }

        /* 7. GFM Table */
        if (i + 1 < nlines &&
            memchr(lines[i + 1].ptr, '-', lines[i + 1].len) != NULL &&
            (memchr(line, '|', l) != NULL || memchr(lines[i + 1].ptr, '|', lines[i + 1].len) != NULL) &&
            is_table_delim_row(lines[i + 1].ptr, lines[i + 1].len)) {
            size_t cols = mp_md_count_table_cells(line, l);
            size_t dcols = mp_md_count_table_cells(lines[i + 1].ptr, lines[i + 1].len);
            if (cols > 0 && cols == dcols) {
                size_t body_start = i + 2;
                size_t body_end = body_start;
                while (body_end < nlines) {
                    const char *bl = lines[body_end].ptr;
                    size_t blen = lines[body_end].len;
                    if (line_is_blank(bl, blen) || mp_is_fence_open(bl, blen, NULL) || is_table_end_line(bl, blen)) {
                        break;
                    }
                    body_end++;
                }
                size_t total_rows = 1 + (body_end - body_start);
                if (cols <= SIZE_MAX / total_rows && total_rows * cols <= 100000u) {
                    MpBlock *blk = doc_push_block(doc, MP_BLK_TABLE);
                    if (!blk) { free(lines); mp_doc_free(doc); return false; }
                    blk->table_cols   = cols;
                    blk->table_rows   = total_rows;
                    blk->table_aligns = (MpTableAlign *)calloc(cols, sizeof(MpTableAlign));
                    blk->table_cells  = (MpTableCell *)calloc(total_rows * cols, sizeof(MpTableCell));
                    if (!blk->table_aligns || !blk->table_cells) { free(lines); mp_doc_free(doc); return false; }
                    parse_table_aligns(lines[i + 1].ptr, lines[i + 1].len, cols, blk->table_aligns);
                    split_table_row_cells(line, l, cols, blk->table_cells);
                    for (size_t r = 0; r < body_end - body_start; r++) {
                        split_table_row_cells(lines[body_start + r].ptr, lines[body_start + r].len,
                                              cols, blk->table_cells + (r + 1) * cols);
                    }
                    i = body_end;
                    continue;
                }
            }
        }

        /* 8. HTML block (comments or block-level HTML tags) */
        char htag[32];
        if (is_html_block_start(line, l, htag, sizeof(htag))) {
            MpBuf hb;
            mp_buf_init(&hb);
            mp_buf_push_bytes(&hb, line, l);
            bool is_comment = (strcmp(htag, "!--") == 0);
            i++;
            if (is_comment) {
                bool closed = (strstr(hb.data ? hb.data : "", "-->") != NULL);
                while (!closed && i < nlines) {
                    mp_buf_push_char(&hb, '\n');
                    mp_buf_push_bytes(&hb, lines[i].ptr, lines[i].len);
                    if (strstr(hb.data, "-->") != NULL) closed = true;
                    i++;
                }
            } else {
                while (i < nlines && !line_is_blank(lines[i].ptr, lines[i].len)) {
                    mp_buf_push_char(&hb, '\n');
                    mp_buf_push_bytes(&hb, lines[i].ptr, lines[i].len);
                    i++;
                }
            }
            MpBlock *blk = doc_push_block(doc, MP_BLK_HTML_BLOCK);
            if (!blk) { mp_buf_free(&hb); free(lines); mp_doc_free(doc); return false; }
            blk->html_text = mp_buf_detach(&hb, &blk->html_text_len);
            continue;
        }

        /* 9. Paragraph (preserves literal leading/inline tabs!) */
        {
            MpBuf pb;
            mp_buf_init(&pb);
            mp_buf_push_bytes(&pb, line, l);
            i++;
            while (i < nlines) {
                const char *nl = lines[i].ptr;
                size_t nlen = lines[i].len;
                if (line_is_blank(nl, nlen)) break;
                if (mp_is_fence_open(nl, nlen, NULL)) break;
                if (is_atx_heading_line(nl, nlen, NULL, NULL, NULL)) break;
                if (is_hr_line(nl, nlen, NULL)) break;
                size_t sp = 0;
                while (sp < nlen && sp < 3 && nl[sp] == ' ') sp++;
                if (sp < nlen && nl[sp] == '>') break;
                if (is_list_marker_start(nl, nlen)) break;
                if (is_html_block_start(nl, nlen, NULL, 0)) break;
                if (i + 1 < nlines &&
                    memchr(lines[i + 1].ptr, '-', lines[i + 1].len) != NULL &&
                    (memchr(nl, '|', nlen) != NULL || memchr(lines[i + 1].ptr, '|', lines[i + 1].len) != NULL) &&
                    is_table_delim_row(lines[i + 1].ptr, lines[i + 1].len)) {
                    break;
                }
                mp_buf_push_char(&pb, '\n');
                mp_buf_push_bytes(&pb, nl, nlen);
                i++;
            }
            MpBlock *blk = doc_push_block(doc, MP_BLK_PARAGRAPH);
            if (!blk) { mp_buf_free(&pb); free(lines); mp_doc_free(doc); return false; }
            parse_inlines_rec(pb.data ? pb.data : "", pb.len, &blk->spans, 0, 0);
            mp_buf_free(&pb);
        }
    }

    free(lines);
    return true;
}

static bool serialize_inline_code(const char *s, size_t n, MpBuf *out) {
    size_t max_run = 0, run = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '`') { run++; if (run > max_run) max_run = run; }
        else run = 0;
    }
    size_t ticks = max_run + 1;
    for (size_t t = 0; t < ticks; t++) if (!mp_buf_push_char(out, '`')) return false;
    bool pad = (n > 0 && (s[0] == '`' || s[n - 1] == '`' || (s[0] == ' ' && s[n - 1] == ' ')));
    if (pad && !mp_buf_push_char(out, ' ')) return false;
    if (!mp_buf_push_bytes(out, s, n)) return false;
    if (pad && !mp_buf_push_char(out, ' ')) return false;
    for (size_t t = 0; t < ticks; t++) if (!mp_buf_push_char(out, '`')) return false;
    return true;
}

static bool serialize_spans(const MpSpanList *sl, MpBuf *out, bool in_table_cell) {
    for (size_t i = 0; i < sl->count; i++) {
        const MpInlineSpan *sp = &sl->items[i];
        if (sp->kind == MP_SPAN_CODE) {
            if (!serialize_inline_code(sp->text, sp->text_len, out)) return false;
            continue;
        }
        if (sp->kind == MP_SPAN_IMAGE) {
            if (!mp_buf_push_cstr(out, "![") ||
                !mp_buf_push_bytes(out, sp->text ? sp->text : "", sp->text ? sp->text_len : 0) ||
                !mp_buf_push_cstr(out, "](") ||
                !mp_buf_push_bytes(out, sp->href ? sp->href : "", sp->href ? sp->href_len : 0)) {
                return false;
            }
            if (sp->title && sp->title_len > 0) {
                if (!mp_buf_push_cstr(out, " \"") ||
                    !mp_buf_push_bytes(out, sp->title, sp->title_len) ||
                    !mp_buf_push_char(out, '"')) return false;
            }
            if (!mp_buf_push_char(out, ')')) return false;
            continue;
        }
        if (sp->kind == MP_SPAN_LINK) {
            if (!mp_buf_push_char(out, '[') ||
                !mp_buf_push_bytes(out, sp->text ? sp->text : "", sp->text ? sp->text_len : 0) ||
                !mp_buf_push_cstr(out, "](") ||
                !mp_buf_push_bytes(out, sp->href ? sp->href : "", sp->href ? sp->href_len : 0)) {
                return false;
            }
            if (sp->title && sp->title_len > 0) {
                if (!mp_buf_push_cstr(out, " \"") ||
                    !mp_buf_push_bytes(out, sp->title, sp->title_len) ||
                    !mp_buf_push_char(out, '"')) return false;
            }
            if (!mp_buf_push_char(out, ')')) return false;
            continue;
        }

        /* Text with optional marks */
        bool has_u = (sp->marks & MP_MARK_UNDERLINE) != 0;
        bool has_s = (sp->marks & MP_MARK_STRIKE) != 0;
        bool has_b = (sp->marks & MP_MARK_BOLD) != 0;
        bool has_i = (sp->marks & MP_MARK_ITALIC) != 0;

        if (has_u && !mp_buf_push_cstr(out, "<u>")) return false;
        if (has_s && !mp_buf_push_cstr(out, "~~"))  return false;
        if (has_b && has_i) { if (!mp_buf_push_cstr(out, "***")) return false; }
        else if (has_b)     { if (!mp_buf_push_cstr(out, "**"))  return false; }
        else if (has_i)     { if (!mp_buf_push_char(out, '*'))   return false; }

        if (sp->escaped_link_bracket) {
            for (size_t k = 0; k < sp->text_len; k++) {
                char ch = sp->text[k];
                if (ch == '[' || ch == ']') {
                    if (!mp_buf_push_char(out, '\\')) return false;
                }
                if (!mp_buf_push_char(out, ch)) return false;
            }
        } else if (in_table_cell) {
            for (size_t k = 0; k < sp->text_len; k++) {
                if (sp->text[k] == '|') {
                    if (!mp_buf_push_bytes(out, "\\|", 2)) return false;
                } else {
                    if (!mp_buf_push_char(out, sp->text[k])) return false;
                }
            }
        } else {
            if (!mp_buf_push_bytes(out, sp->text, sp->text_len)) return false;
        }

        if (has_b && has_i) { if (!mp_buf_push_cstr(out, "***")) return false; }
        else if (has_b)     { if (!mp_buf_push_cstr(out, "**"))  return false; }
        else if (has_i)     { if (!mp_buf_push_char(out, '*'))   return false; }
        if (has_s && !mp_buf_push_cstr(out, "~~"))  return false;
        if (has_u && !mp_buf_push_cstr(out, "</u>")) return false;
    }
    return true;
}

static bool push_with_eol(MpBuf *out, const char *s, size_t n, bool use_crlf) {
    if (!use_crlf) return mp_buf_push_bytes(out, s, n);
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n') {
            if (!mp_buf_push_bytes(out, "\r\n", 2)) return false;
        } else if (s[i] != '\r') {
            if (!mp_buf_push_char(out, s[i])) return false;
        }
    }
    return true;
}

bool mp_md_serialize(const MpDoc *doc, MpBuf *out) {
    if (!doc || !out) return false;
    mp_buf_clear(out);

    if (doc->has_bom) {
        if (!mp_buf_push_bytes(out, "\xEF\xBB\xBF", 3)) return false;
    }
    const char *nl = doc->use_crlf ? "\r\n" : "\n";
    size_t nlen = doc->use_crlf ? 2 : 1;

    for (size_t i = 0; i < doc->block_count; i++) {
        const MpBlock *blk = &doc->blocks[i];
        if (i > 0) {
            bool tight_list = (blk->kind == MP_BLK_LIST_ITEM && doc->blocks[i - 1].kind == MP_BLK_LIST_ITEM);
            if (!mp_buf_push_bytes(out, nl, nlen)) return false;
            if (!tight_list && !mp_buf_push_bytes(out, nl, nlen)) return false;
        }

        switch (blk->kind) {
            case MP_BLK_PARAGRAPH: {
                MpBuf tmp;
                mp_buf_init(&tmp);
                if (!serialize_spans(&blk->spans, &tmp, false)) { mp_buf_free(&tmp); return false; }
                const char *s = tmp.data ? tmp.data : "";
                size_t slen = tmp.len;
                /* Escape leading '#' so paragraph '# not heading' stays '\# not heading' */
                size_t sp = 0;
                while (sp < slen && sp < 3 && s[sp] == ' ') sp++;
                size_t hs = 0;
                while (sp + hs < slen && s[sp + hs] == '#') hs++;
                bool need_escape_hash = (hs >= 1 && hs <= 6 &&
                                         (sp + hs == slen || s[sp + hs] == ' ' || s[sp + hs] == '\t'));
                if (need_escape_hash) {
                    if (!mp_buf_push_bytes(out, s, sp) ||
                        !mp_buf_push_char(out, '\\') ||
                        !push_with_eol(out, s + sp, slen - sp, doc->use_crlf)) {
                        mp_buf_free(&tmp);
                        return false;
                    }
                } else {
                    if (!push_with_eol(out, s, slen, doc->use_crlf)) {
                        mp_buf_free(&tmp);
                        return false;
                    }
                }
                mp_buf_free(&tmp);
                break;
            }
            case MP_BLK_HEADING: {
                int lv = blk->heading_level < 1 ? 1 : (blk->heading_level > 6 ? 6 : blk->heading_level);
                for (int k = 0; k < lv; k++) if (!mp_buf_push_char(out, '#')) return false;
                if (!mp_buf_push_char(out, ' ')) return false;
                MpBuf tmp;
                mp_buf_init(&tmp);
                if (!serialize_spans(&blk->spans, &tmp, false)) { mp_buf_free(&tmp); return false; }
                bool ok = push_with_eol(out, tmp.data ? tmp.data : "", tmp.len, doc->use_crlf);
                mp_buf_free(&tmp);
                if (!ok) return false;
                break;
            }
            case MP_BLK_CODE: {
                const char *ct = blk->code_text ? blk->code_text : "";
                size_t cl = blk->code_text ? blk->code_text_len : 0;
                if (blk->fence_char == '\0') {
                    /* 4-space indented code block */
                    size_t p = 0;
                    for (;;) {
                        size_t e = p;
                        while (e < cl && ct[e] != '\n') e++;
                        if (!mp_buf_push_bytes(out, "    ", 4) ||
                            !mp_buf_push_bytes(out, ct + p, e - p)) return false;
                        if (e >= cl) break;
                        if (!mp_buf_push_bytes(out, nl, nlen)) return false;
                        p = e + 1;
                    }
                } else {
                    char fc = blk->fence_char == '~' ? '~' : '`';
                    size_t flen = 3;
                    if (fc == '`') {
                        flen = mp_code_fence_len(ct, cl);
                    } else {
                        size_t max_r = 0, r = 0;
                        for (size_t k = 0; k < cl; k++) {
                            if (ct[k] == '~') { r++; if (r > max_r) max_r = r; }
                            else r = 0;
                        }
                        flen = max_r + 1 >= 3 ? max_r + 1 : 3;
                    }
                    if (blk->fence_len > flen) flen = blk->fence_len;
                    for (size_t k = 0; k < flen; k++) if (!mp_buf_push_char(out, fc)) return false;
                    if (blk->code_info && blk->code_info[0]) {
                        if (!mp_buf_push_cstr(out, blk->code_info)) return false;
                    }
                    if (!mp_buf_push_bytes(out, nl, nlen)) return false;
                    if (cl > 0) {
                        if (!push_with_eol(out, ct, cl, doc->use_crlf)) return false;
                    }
                    if (!mp_buf_push_bytes(out, nl, nlen)) return false;
                    for (size_t k = 0; k < flen; k++) if (!mp_buf_push_char(out, fc)) return false;
                }
                break;
            }
            case MP_BLK_BLOCKQUOTE: {
                MpBuf tmp;
                mp_buf_init(&tmp);
                if (!serialize_spans(&blk->spans, &tmp, false)) { mp_buf_free(&tmp); return false; }
                const char *s = tmp.data ? tmp.data : "";
                size_t slen = tmp.len;
                int depth = blk->quote_depth > 0 ? blk->quote_depth : 1;
                size_t p = 0;
                for (;;) {
                    size_t e = p;
                    while (e < slen && s[e] != '\n') e++;
                    for (int d = 0; d < depth; d++) if (!mp_buf_push_cstr(out, "> ")) { mp_buf_free(&tmp); return false; }
                    if (!mp_buf_push_bytes(out, s + p, e - p)) { mp_buf_free(&tmp); return false; }
                    if (e >= slen) break;
                    if (!mp_buf_push_bytes(out, nl, nlen)) { mp_buf_free(&tmp); return false; }
                    p = e + 1;
                }
                mp_buf_free(&tmp);
                break;
            }
            case MP_BLK_LIST_ITEM: {
                for (int d = 0; d < blk->indent_depth; d++) {
                    if (blk->indent_tab) {
                        if (!mp_buf_push_char(out, '\t')) return false;
                    } else {
                        if (!mp_buf_push_bytes(out, "  ", 2)) return false;
                    }
                }
                if (blk->list_kind == MP_LIST_ORDERED) {
                    char m = (blk->list_marker == ')') ? ')' : '.';
                    if (!mp_buf_push_fmt(out, "%d%c ", blk->order_num > 0 ? blk->order_num : 1, m)) return false;
                } else if (blk->list_kind == MP_LIST_TASK) {
                    char m = (blk->list_marker == '*' || blk->list_marker == '+') ? blk->list_marker : '-';
                    if (!mp_buf_push_fmt(out, "%c [%c] ", m, blk->task_checked ? 'x' : ' ')) return false;
                } else {
                    char m = (blk->list_marker == '*' || blk->list_marker == '+') ? blk->list_marker : '-';
                    if (!mp_buf_push_fmt(out, "%c ", m)) return false;
                }
                MpBuf tmp;
                mp_buf_init(&tmp);
                if (!serialize_spans(&blk->spans, &tmp, false)) { mp_buf_free(&tmp); return false; }
                bool ok = push_with_eol(out, tmp.data ? tmp.data : "", tmp.len, doc->use_crlf);
                mp_buf_free(&tmp);
                if (!ok) return false;
                break;
            }
            case MP_BLK_TABLE: {
                for (size_t r = 0; r < blk->table_rows; r++) {
                    if (r > 0 && !mp_buf_push_bytes(out, nl, nlen)) return false;
                    if (!mp_buf_push_char(out, '|')) return false;
                    for (size_t c = 0; c < blk->table_cols; c++) {
                        if (!mp_buf_push_char(out, ' ')) return false;
                        if (!serialize_spans(&blk->table_cells[r * blk->table_cols + c].spans, out, true)) return false;
                        if (!mp_buf_push_cstr(out, " |")) return false;
                    }
                    if (r == 0) {
                        if (!mp_buf_push_bytes(out, nl, nlen)) return false;
                        if (!mp_buf_push_char(out, '|')) return false;
                        for (size_t c = 0; c < blk->table_cols; c++) {
                            const char *d = " --- |";
                            if (blk->table_aligns[c] == MP_ALIGN_LEFT)        d = " :--- |";
                            else if (blk->table_aligns[c] == MP_ALIGN_CENTER) d = " :---: |";
                            else if (blk->table_aligns[c] == MP_ALIGN_RIGHT)  d = " ---: |";
                            if (!mp_buf_push_cstr(out, d)) return false;
                        }
                    }
                }
                break;
            }
            case MP_BLK_HR: {
                char c = (blk->hr_char == '*' || blk->hr_char == '_') ? blk->hr_char : '-';
                char buf[3] = { c, c, c };
                if (!mp_buf_push_bytes(out, buf, 3)) return false;
                break;
            }
            case MP_BLK_HTML_BLOCK: {
                if (!push_with_eol(out, blk->html_text ? blk->html_text : "",
                                   blk->html_text ? blk->html_text_len : 0, doc->use_crlf)) {
                    return false;
                }
                break;
            }
        }
    }

    if (doc->trailing_newline) {
        if (!mp_buf_push_bytes(out, nl, nlen)) return false;
    }
    return !out->oom;
}

/* ============================================================================
 * Zero-Allocation Document Metrics (matching src/patch.js)
 * ============================================================================ */

static bool is_unicode_ws(uint32_t cp) {
    if (cp <= 32) return cp == 32 || (cp >= 9 && cp <= 13);
    if (cp < 160) return false;
    return cp == 0x00A0 || cp == 0xFEFF || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) ||
           cp == 0x2028 || cp == 0x2029 || cp == 0x202F ||
           cp == 0x205F || cp == 0x3000;
}

MpTextStats mp_text_stats(const char *text, size_t len) {
    MpTextStats st;
    st.chars = 0;
    st.words = 0;
    st.lines = 1;
    st.last_line_len = 0;
    st.utf8_bytes = len;
    if (!text || len == 0) return st;

    bool in_word = false;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = mp_utf8_next(text, len, &pos);
        if (cp == '\r') {
            if (pos < len && text[pos] == '\n') pos++;
            st.chars++;
            st.lines++;
            st.last_line_len = 0;
            in_word = false;
            continue;
        }
        st.chars++;
        if (cp == '\n') {
            st.lines++;
            st.last_line_len = 0;
            in_word = false;
            continue;
        }
        st.last_line_len++;
        if (is_unicode_ws(cp)) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            st.words++;
        }
    }
    return st;
}

MpLineCol mp_text_line_col(const char *text, size_t len, size_t byte_offset) {
    MpLineCol lc = { 1, 1 };
    if (!text || len == 0) return lc;
    if (byte_offset > len) byte_offset = len;

    size_t pos = 0;
    while (pos < byte_offset) {
        uint32_t cp = mp_utf8_next(text, byte_offset, &pos);
        if (cp == '\r') {
            if (pos < byte_offset && text[pos] == '\n') pos++;
            lc.line++;
            lc.column = 1;
        } else if (cp == '\n') {
            lc.line++;
            lc.column = 1;
        } else {
            lc.column++;
        }
    }
    return lc;
}

/* ============================================================================
 * Bounded Non-Backtracking Find & Replace Engine (Thompson NFA / PikeVM)
 * ============================================================================ */

void mp_find_result_init(MpFindResult *res) {
    if (!res) return;
    memset(res, 0, sizeof(*res));
}

void mp_find_result_free(MpFindResult *res) {
    if (!res) return;
    free(res->items);
    memset(res, 0, sizeof(*res));
}

static bool find_push_match(MpFindResult *res, size_t start, size_t end, size_t limit) {
    if (res->count >= limit) {
        res->truncated = true;
        return false;
    }
    if (res->count == res->cap) {
        size_t next = res->cap ? res->cap * 2 : 32;
        MpFindMatch *p = (MpFindMatch *)realloc(res->items, next * sizeof(MpFindMatch));
        if (!p) return false;
        res->items = p;
        res->cap   = next;
    }
    res->items[res->count].start = start;
    res->items[res->count].end   = end;
    res->count++;
    return true;
}

static uint32_t fold_cp(uint32_t cp, bool case_sensitive) {
    if (case_sensitive) return cp;
    if (cp >= 'A' && cp <= 'Z') return cp + ('a' - 'A');
    /* Basic Latin-1 uppercase fold */
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 0x20;
    return cp;
}

static bool is_word_cp(uint32_t cp) {
    if (cp < 0x80) {
        return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
               (cp >= 'a' && cp <= 'z') || cp == '_';
    }
    /* Non-ASCII non-whitespace non-punctuation heuristic (letters/digits) */
    if (is_unicode_ws(cp)) return false;
    if ((cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x3000 && cp <= 0x303F)) return false;
    return true;
}

static bool prev_cp_at(const char *s, size_t len, size_t pos, uint32_t *out_cp) {
    if (pos == 0 || pos > len) return false;
    size_t i = pos - 1;
    while (i > 0 && ((uint8_t)s[i] & 0xC0) == 0x80) i--;
    size_t tmp = i;
    *out_cp = mp_utf8_next(s, len, &tmp);
    return true;
}

static bool next_cp_at(const char *s, size_t len, size_t pos, uint32_t *out_cp) {
    if (pos >= len) return false;
    size_t tmp = pos;
    *out_cp = mp_utf8_next(s, len, &tmp);
    return true;
}

static bool matches_whole_word(const char *text, size_t text_len, size_t start, size_t end) {
    if (end <= start) return false;
    uint32_t first_cp = 0, last_cp = 0, before_cp = 0, after_cp = 0;
    bool has_first = next_cp_at(text, text_len, start, &first_cp);
    bool has_last  = prev_cp_at(text, text_len, end, &last_cp);
    if (has_first && is_word_cp(first_cp) && prev_cp_at(text, text_len, start, &before_cp) && is_word_cp(before_cp)) {
        return false;
    }
    if (has_last && is_word_cp(last_cp) && next_cp_at(text, text_len, end, &after_cp) && is_word_cp(after_cp)) {
        return false;
    }
    return true;
}

static size_t advance_one_cp(const char *s, size_t len, size_t pos) {
    if (pos >= len) return len + 1;
    size_t p = pos;
    (void)mp_utf8_next(s, len, &p);
    return p > pos ? p : pos + 1;
}

/* --- Thompson NFA Regex Compiler & Executor --- */

#define NFA_MAX_STATES  4096
#define NFA_MAX_CLASSES 128
#define NFA_MAX_RANGES  64
#define NFA_MAX_DEPTH   48

typedef enum {
    OP_CHAR = 0,
    OP_ANY,
    OP_CLASS,
    OP_SPLIT,
    OP_JMP,
    OP_BOL,
    OP_EOL,
    OP_WB,
    OP_NWB,
    OP_MATCH
} NfaOp;

typedef struct {
    uint32_t lo;
    uint32_t hi;
} CharRange;

typedef struct {
    bool      negated;
    bool      has_digit;
    bool      has_word;
    bool      has_space;
    bool      has_ndigit;
    bool      has_nword;
    bool      has_nspace;
    CharRange ranges[NFA_MAX_RANGES];
    size_t    range_count;
} NfaClass;

typedef struct {
    NfaOp    op;
    uint32_t cp;
    int      class_idx;
    int      out1;
    int      out2;
} NfaState;

typedef struct {
    NfaState states[NFA_MAX_STATES];
    int      state_count;
    NfaClass classes[NFA_MAX_CLASSES];
    int      class_count;
    bool     case_sensitive;
    char     error[128];
    bool     failed;
} NfaProg;

typedef struct {
    const char *pat;
    size_t      len;
    size_t      pos;
    int         depth;
    NfaProg    *prog;
} ReParser;

typedef struct {
    int start;
    int end; /* single exit state whose out1 is left dangling (-1) */
} NfaFrag;

static void re_error(ReParser *p, const char *msg) {
    if (!p->prog->failed) {
        p->prog->failed = true;
        snprintf(p->prog->error, sizeof(p->prog->error), "%s", msg);
    }
}

static int nfa_emit(ReParser *p, NfaOp op, uint32_t cp, int cidx, int o1, int o2) {
    if (p->prog->failed) return -1;
    if (p->prog->state_count >= NFA_MAX_STATES) {
        re_error(p, "Invalid regex: pattern too complex");
        return -1;
    }
    int idx = p->prog->state_count++;
    NfaState *st = &p->prog->states[idx];
    st->op        = op;
    st->cp        = cp;
    st->class_idx = cidx;
    st->out1      = o1;
    st->out2      = o2;
    return idx;
}

static int nfa_new_class(ReParser *p) {
    if (p->prog->failed) return -1;
    if (p->prog->class_count >= NFA_MAX_CLASSES) {
        re_error(p, "Invalid regex: too many character classes");
        return -1;
    }
    int idx = p->prog->class_count++;
    memset(&p->prog->classes[idx], 0, sizeof(NfaClass));
    return idx;
}

static bool nfa_class_add_range(ReParser *p, int cidx, uint32_t lo, uint32_t hi) {
    NfaClass *cl = &p->prog->classes[cidx];
    if (cl->range_count >= NFA_MAX_RANGES) {
        re_error(p, "Invalid regex: character class too large");
        return false;
    }
    cl->ranges[cl->range_count].lo = lo;
    cl->ranges[cl->range_count].hi = hi;
    cl->range_count++;
    return true;
}

static bool nfa_class_match(const NfaClass *cl, uint32_t cp, bool case_sensitive) {
    bool hit = false;
    if (cl->has_digit  && cp >= '0' && cp <= '9') hit = true;
    if (cl->has_ndigit && !(cp >= '0' && cp <= '9')) hit = true;
    if (cl->has_word   && is_word_cp(cp)) hit = true;
    if (cl->has_nword  && !is_word_cp(cp)) hit = true;
    if (cl->has_space  && is_unicode_ws(cp)) hit = true;
    if (cl->has_nspace && !is_unicode_ws(cp)) hit = true;
    if (!hit) {
        uint32_t fcp = fold_cp(cp, case_sensitive);
        for (size_t i = 0; i < cl->range_count; i++) {
            uint32_t lo = cl->ranges[i].lo;
            uint32_t hi = cl->ranges[i].hi;
            if (case_sensitive) {
                if (cp >= lo && cp <= hi) { hit = true; break; }
            } else {
                if ((cp >= lo && cp <= hi) ||
                    (fcp >= fold_cp(lo, false) && fcp <= fold_cp(hi, false))) {
                    hit = true;
                    break;
                }
            }
        }
    }
    return cl->negated ? !hit : hit;
}

static NfaFrag re_parse_alt(ReParser *p);

static bool re_parse_escape_char(ReParser *p, uint32_t *out_cp, int *out_shorthand) {
    /* *out_shorthand: 0=literal, 1=\d, 2=\D, 3=\w, 4=\W, 5=\s, 6=\S, 7=\b, 8=\B */
    *out_shorthand = 0;
    if (p->pos >= p->len) {
        re_error(p, "Invalid regex: trailing backslash");
        return false;
    }
    char c = p->pat[p->pos++];
    switch (c) {
        case 'd': *out_shorthand = 1; return true;
        case 'D': *out_shorthand = 2; return true;
        case 'w': *out_shorthand = 3; return true;
        case 'W': *out_shorthand = 4; return true;
        case 's': *out_shorthand = 5; return true;
        case 'S': *out_shorthand = 6; return true;
        case 'b': *out_shorthand = 7; return true;
        case 'B': *out_shorthand = 8; return true;
        case 'n': *out_cp = '\n'; return true;
        case 'r': *out_cp = '\r'; return true;
        case 't': *out_cp = '\t'; return true;
        case 'f': *out_cp = '\f'; return true;
        case 'v': *out_cp = '\v'; return true;
        default: {
            p->pos--;
            *out_cp = mp_utf8_next(p->pat, p->len, &p->pos);
            return true;
        }
    }
}

static NfaFrag re_parse_char_class(ReParser *p) {
    NfaFrag empty = { -1, -1 };
    p->pos++; /* skip '[' */
    int cidx = nfa_new_class(p);
    if (cidx < 0) return empty;
    NfaClass *cl = &p->prog->classes[cidx];

    if (p->pos < p->len && p->pat[p->pos] == '^') {
        cl->negated = true;
        p->pos++;
    }
    bool first = true;
    while (p->pos < p->len) {
        if (!first && p->pat[p->pos] == ']') {
            p->pos++;
            int st = nfa_emit(p, OP_CLASS, 0, cidx, -1, -1);
            NfaFrag f = { st, st };
            return f;
        }
        first = false;
        uint32_t lo = 0;
        int sh = 0;
        if (p->pat[p->pos] == '\\') {
            p->pos++;
            if (!re_parse_escape_char(p, &lo, &sh)) return empty;
            if (sh >= 1 && sh <= 6) {
                if (sh == 1) cl->has_digit  = true;
                if (sh == 2) cl->has_ndigit = true;
                if (sh == 3) cl->has_word   = true;
                if (sh == 4) cl->has_nword  = true;
                if (sh == 5) cl->has_space  = true;
                if (sh == 6) cl->has_nspace = true;
                continue;
            }
            if (sh == 7 || sh == 8) { lo = (sh == 7) ? '\b' : 'B'; }
        } else {
            lo = mp_utf8_next(p->pat, p->len, &p->pos);
        }

        if (p->pos + 1 < p->len && p->pat[p->pos] == '-' && p->pat[p->pos + 1] != ']') {
            p->pos++; /* skip '-' */
            uint32_t hi = 0;
            int sh2 = 0;
            if (p->pat[p->pos] == '\\') {
                p->pos++;
                if (!re_parse_escape_char(p, &hi, &sh2)) return empty;
            } else {
                hi = mp_utf8_next(p->pat, p->len, &p->pos);
            }
            if (hi < lo) {
                re_error(p, "Invalid regex: range out of order in character class");
                return empty;
            }
            if (!nfa_class_add_range(p, cidx, lo, hi)) return empty;
        } else {
            if (!nfa_class_add_range(p, cidx, lo, lo)) return empty;
        }
    }
    re_error(p, "Invalid regex: unclosed character class");
    return empty;
}

/* Clone an existing NFA fragment [count_before..orig_end_count) (used for bounded {m,n} repetition). */
static NfaFrag nfa_clone_frag(ReParser *p, int orig_start, int orig_end, int count_before, int orig_end_count) {
    NfaFrag empty = { -1, -1 };
    int count = orig_end_count - count_before;
    if (count <= 0 || orig_start < count_before || orig_end < count_before ||
        orig_start >= orig_end_count || orig_end >= orig_end_count) {
        re_error(p, "Invalid regex: nothing to repeat");
        return empty;
    }
    if (p->prog->state_count + count > NFA_MAX_STATES) {
        re_error(p, "Invalid regex: repetition too large");
        return empty;
    }
    int base = p->prog->state_count;
    int delta = base - count_before;
    for (int i = 0; i < count; i++) {
        NfaState s = p->prog->states[count_before + i];
        if (s.out1 >= count_before && s.out1 < orig_end_count) s.out1 += delta;
        else s.out1 = -1;
        if (s.out2 >= count_before && s.out2 < orig_end_count) s.out2 += delta;
        else s.out2 = -1;
        p->prog->states[base + i] = s;
    }
    p->prog->state_count += count;
    NfaFrag f = { orig_start + delta, orig_end + delta };
    p->prog->states[f.end].out1 = -1;
    return f;
}

static NfaFrag re_parse_atom(ReParser *p, bool *is_anchor) {
    NfaFrag empty = { -1, -1 };
    *is_anchor = false;
    if (p->pos >= p->len || p->prog->failed) return empty;
    char c = p->pat[p->pos];

    if (c == '(') {
        if (p->depth >= NFA_MAX_DEPTH) {
            re_error(p, "Invalid regex: nesting too deep");
            return empty;
        }
        p->pos++;
        /* Support non-capturing (?:...) */
        if (p->pos + 1 < p->len && p->pat[p->pos] == '?' && p->pat[p->pos + 1] == ':') {
            p->pos += 2;
        } else if (p->pos < p->len && p->pat[p->pos] == '?') {
            re_error(p, "Invalid regex: unsupported group syntax");
            return empty;
        }
        p->depth++;
        NfaFrag inner = re_parse_alt(p);
        p->depth--;
        if (p->prog->failed) return empty;
        if (p->pos >= p->len || p->pat[p->pos] != ')') {
            re_error(p, "Invalid regex: unmatched parenthesis");
            return empty;
        }
        p->pos++;
        return inner;
    }
    if (c == '[') {
        return re_parse_char_class(p);
    }
    if (c == '.') {
        p->pos++;
        int st = nfa_emit(p, OP_ANY, 0, -1, -1, -1);
        NfaFrag f = { st, st };
        return f;
    }
    if (c == '^') {
        p->pos++;
        *is_anchor = true;
        int st = nfa_emit(p, OP_BOL, 0, -1, -1, -1);
        NfaFrag f = { st, st };
        return f;
    }
    if (c == '$') {
        p->pos++;
        *is_anchor = true;
        int st = nfa_emit(p, OP_EOL, 0, -1, -1, -1);
        NfaFrag f = { st, st };
        return f;
    }
    if (c == '\\') {
        p->pos++;
        uint32_t cp = 0;
        int sh = 0;
        if (!re_parse_escape_char(p, &cp, &sh)) return empty;
        if (sh == 7 || sh == 8) {
            *is_anchor = true;
            int st = nfa_emit(p, sh == 7 ? OP_WB : OP_NWB, 0, -1, -1, -1);
            NfaFrag f = { st, st };
            return f;
        }
        if (sh >= 1 && sh <= 6) {
            int cidx = nfa_new_class(p);
            if (cidx < 0) return empty;
            NfaClass *cl = &p->prog->classes[cidx];
            if (sh == 1) cl->has_digit  = true;
            if (sh == 2) cl->has_ndigit = true;
            if (sh == 3) cl->has_word   = true;
            if (sh == 4) cl->has_nword  = true;
            if (sh == 5) cl->has_space  = true;
            if (sh == 6) cl->has_nspace = true;
            int st = nfa_emit(p, OP_CLASS, 0, cidx, -1, -1);
            NfaFrag f = { st, st };
            return f;
        }
        int st = nfa_emit(p, OP_CHAR, fold_cp(cp, p->prog->case_sensitive), -1, -1, -1);
        NfaFrag f = { st, st };
        return f;
    }
    if (c == '*' || c == '+' || c == '?') {
        re_error(p, "Invalid regex: nothing to repeat");
        return empty;
    }

    uint32_t cp = mp_utf8_next(p->pat, p->len, &p->pos);
    int st = nfa_emit(p, OP_CHAR, fold_cp(cp, p->prog->case_sensitive), -1, -1, -1);
    NfaFrag f = { st, st };
    return f;
}

static NfaFrag re_wrap_optional(ReParser *p, NfaFrag f) {
    int sp = nfa_emit(p, OP_SPLIT, 0, -1, f.start, -1);
    int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
    if (p->prog->failed) { NfaFrag e = { -1, -1 }; return e; }
    p->prog->states[sp].out2    = j;
    p->prog->states[f.end].out1 = j;
    NfaFrag out = { sp, j };
    return out;
}

static NfaFrag re_parse_piece(ReParser *p) {
    NfaFrag empty = { -1, -1 };
    int snap = p->prog->state_count;
    bool is_anchor = false;
    bool quantified = false;
    NfaFrag atom = re_parse_atom(p, &is_anchor);
    if (p->prog->failed || atom.start < 0 || atom.end < 0) return empty;

    while (p->pos < p->len) {
        char q = p->pat[p->pos];
        if (q == '*' || q == '+' || q == '?') {
            if (is_anchor) { re_error(p, "Invalid regex: cannot quantify anchor"); return empty; }
            if (quantified) { re_error(p, "Invalid regex: nothing to repeat"); return empty; }
            quantified = true;
            p->pos++;
            /* Optional lazy modifier '?' (recognized syntactically) */
            bool lazy = false;
            if (p->pos < p->len && p->pat[p->pos] == '?') { lazy = true; p->pos++; }

            if (q == '?') {
                int sp = nfa_emit(p, OP_SPLIT, 0, -1, lazy ? -1 : atom.start, lazy ? atom.start : -1);
                int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
                if (p->prog->failed) return empty;
                if (lazy) p->prog->states[sp].out1 = j;
                else      p->prog->states[sp].out2 = j;
                p->prog->states[atom.end].out1 = j;
                atom.start = sp;
                atom.end   = j;
            } else if (q == '*') {
                int sp = nfa_emit(p, OP_SPLIT, 0, -1, lazy ? -1 : atom.start, lazy ? atom.start : -1);
                int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
                if (p->prog->failed) return empty;
                if (lazy) p->prog->states[sp].out1 = j;
                else      p->prog->states[sp].out2 = j;
                p->prog->states[atom.end].out1 = sp;
                atom.start = sp;
                atom.end   = j;
            } else { /* '+' */
                int sp = nfa_emit(p, OP_SPLIT, 0, -1, lazy ? -1 : atom.start, lazy ? atom.start : -1);
                int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
                if (p->prog->failed) return empty;
                if (lazy) p->prog->states[sp].out1 = j;
                else      p->prog->states[sp].out2 = j;
                p->prog->states[atom.end].out1 = sp;
                atom.end = j;
            }
            continue;
        }
        /* Bounded {m}, {m,}, {m,n} quantifier */
        if (q == '{') {
            size_t save = p->pos;
            p->pos++;
            int min_r = 0, max_r = -1;
            bool has_min = false, has_comma = false, has_max = false;
            while (p->pos < p->len && isdigit((unsigned char)p->pat[p->pos])) {
                has_min = true;
                min_r = min_r * 10 + (p->pat[p->pos++] - '0');
                if (min_r > 256) break;
            }
            if (p->pos < p->len && p->pat[p->pos] == ',') {
                has_comma = true;
                p->pos++;
                max_r = 0;
                while (p->pos < p->len && isdigit((unsigned char)p->pat[p->pos])) {
                    has_max = true;
                    max_r = max_r * 10 + (p->pat[p->pos++] - '0');
                    if (max_r > 256) break;
                }
            }
            if (has_min && p->pos < p->len && p->pat[p->pos] == '}') {
                if (is_anchor) { re_error(p, "Invalid regex: cannot quantify anchor"); return empty; }
                if (quantified) { re_error(p, "Invalid regex: nothing to repeat"); return empty; }
                quantified = true;
                p->pos++;
                if (p->pos < p->len && p->pat[p->pos] == '?') p->pos++;
                if (min_r > 256 || (has_max && max_r > 256) || (has_max && max_r < min_r)) {
                    re_error(p, "Invalid regex: quantifier bounds invalid");
                    return empty;
                }
                if (!has_comma) { max_r = min_r; has_max = true; }
                int orig_end_count = p->prog->state_count;
                NfaFrag cur = { -1, -1 };
                /* Emit min_r copies */
                for (int k = 0; k < min_r; k++) {
                    NfaFrag copy = (k == 0) ? atom : nfa_clone_frag(p, atom.start, atom.end, snap, orig_end_count);
                    if (p->prog->failed || copy.start < 0 || copy.end < 0) return empty;
                    if (cur.start < 0) cur = copy;
                    else { p->prog->states[cur.end].out1 = copy.start; cur.end = copy.end; }
                }
                if (!has_max) {
                    /* {m,} -> followed by atom* */
                    NfaFrag tail = (min_r == 0) ? atom : nfa_clone_frag(p, atom.start, atom.end, snap, orig_end_count);
                    if (p->prog->failed || tail.start < 0 || tail.end < 0) return empty;
                    int sp = nfa_emit(p, OP_SPLIT, 0, -1, tail.start, -1);
                    int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
                    if (p->prog->failed) return empty;
                    p->prog->states[sp].out2 = j;
                    p->prog->states[tail.end].out1 = sp;
                    if (cur.start < 0) { cur.start = sp; cur.end = j; }
                    else { p->prog->states[cur.end].out1 = sp; cur.end = j; }
                } else {
                    for (int k = min_r; k < max_r; k++) {
                        NfaFrag copy = (k == 0) ? atom : nfa_clone_frag(p, atom.start, atom.end, snap, orig_end_count);
                        if (p->prog->failed || copy.start < 0 || copy.end < 0) return empty;
                        NfaFrag opt = re_wrap_optional(p, copy);
                        if (p->prog->failed || opt.start < 0 || opt.end < 0) return empty;
                        if (cur.start < 0) cur = opt;
                        else { p->prog->states[cur.end].out1 = opt.start; cur.end = opt.end; }
                    }
                }
                if (cur.start < 0) {
                    int nop = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
                    cur.start = cur.end = nop;
                }
                atom = cur;
                continue;
            }
            p->pos = save;
        }
        break;
    }
    return atom;
}

static NfaFrag re_parse_concat(ReParser *p) {
    NfaFrag res = { -1, -1 };
    while (p->pos < p->len && !p->prog->failed) {
        char c = p->pat[p->pos];
        if (c == '|' || c == ')') break;
        NfaFrag piece = re_parse_piece(p);
        if (p->prog->failed || piece.start < 0) break;
        if (res.start < 0) {
            res = piece;
        } else {
            p->prog->states[res.end].out1 = piece.start;
            res.end = piece.end;
        }
    }
    if (res.start < 0 && !p->prog->failed) {
        int nop = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
        res.start = res.end = nop;
    }
    return res;
}

static NfaFrag re_parse_alt(ReParser *p) {
    NfaFrag left = re_parse_concat(p);
    if (p->prog->failed) return left;
    while (p->pos < p->len && p->pat[p->pos] == '|') {
        p->pos++;
        NfaFrag right = re_parse_concat(p);
        if (p->prog->failed) return left;
        int sp = nfa_emit(p, OP_SPLIT, 0, -1, left.start, right.start);
        int j  = nfa_emit(p, OP_JMP, 0, -1, -1, -1);
        if (p->prog->failed) return left;
        p->prog->states[left.end].out1  = j;
        p->prog->states[right.end].out1 = j;
        left.start = sp;
        left.end   = j;
    }
    return left;
}

static bool nfa_compile(const char *pat, size_t len, bool case_sensitive, NfaProg *prog, int *out_start) {
    memset(prog, 0, sizeof(*prog));
    prog->case_sensitive = case_sensitive;
    ReParser p = { pat, len, 0, 0, prog };
    NfaFrag f = re_parse_alt(&p);
    if (!prog->failed && p.pos != len) {
        re_error(&p, "Invalid regex: unexpected ')'");
    }
    if (prog->failed) return false;
    int m = nfa_emit(&p, OP_MATCH, 0, -1, -1, -1);
    if (prog->failed) return false;
    prog->states[f.end].out1 = m;
    *out_start = f.start;
    return true;
}

static bool is_word_boundary(const char *text, size_t len, size_t pos) {
    uint32_t b = 0, a = 0;
    bool bw = prev_cp_at(text, len, pos, &b) && is_word_cp(b);
    bool aw = next_cp_at(text, len, pos, &a) && is_word_cp(a);
    return bw != aw;
}

typedef struct {
    int    list[NFA_MAX_STATES];
    size_t starts[NFA_MAX_STATES];
    int    count;
    int    gen[NFA_MAX_STATES];
    int    cur_gen;
    int    stack[NFA_MAX_STATES];
} NfaStateSet;

static void nfa_add_closure(const NfaProg *prog, NfaStateSet *set, int start_st,
                            size_t thread_start, const char *text, size_t text_len, size_t pos) {
    int top = 0;
    set->stack[top++] = start_st;
    while (top > 0) {
        int id = set->stack[--top];
        if (id < 0 || id >= prog->state_count) continue;
        if (set->gen[id] == set->cur_gen) continue;
        set->gen[id] = set->cur_gen;

        const NfaState *st = &prog->states[id];
        switch (st->op) {
            case OP_JMP:
                if (st->out1 >= 0) set->stack[top++] = st->out1;
                break;
            case OP_SPLIT:
                if (st->out2 >= 0) set->stack[top++] = st->out2;
                if (st->out1 >= 0) set->stack[top++] = st->out1;
                break;
            case OP_BOL:
                if (pos == 0 || text[pos - 1] == '\n') {
                    if (st->out1 >= 0) set->stack[top++] = st->out1;
                }
                break;
            case OP_EOL:
                if (pos == text_len || text[pos] == '\n' ||
                    (text[pos] == '\r' && pos + 1 < text_len && text[pos + 1] == '\n')) {
                    if (st->out1 >= 0) set->stack[top++] = st->out1;
                }
                break;
            case OP_WB:
                if (is_word_boundary(text, text_len, pos)) {
                    if (st->out1 >= 0) set->stack[top++] = st->out1;
                }
                break;
            case OP_NWB:
                if (!is_word_boundary(text, text_len, pos)) {
                    if (st->out1 >= 0) set->stack[top++] = st->out1;
                }
                break;
            default:
                set->list[set->count]   = id;
                set->starts[set->count] = thread_start;
                set->count++;
                break;
        }
    }
}

/* Single-pass O(N * S) PikeVM unanchored leftmost-longest non-empty search starting at search_from.
 * Ignores zero-width matches and (when whole_word) non-word-boundary hits in-stream so patterns
 * like "b*|.*x" or "^|.*x" run in O(N) instead of rescanning quadratically. */
static bool nfa_search_next(const NfaProg *prog, int start_state,
                            const char *text, size_t text_len, size_t search_from,
                            bool whole_word, size_t *step_budget,
                            NfaStateSet *cur, NfaStateSet *nxt,
                            size_t *out_start, size_t *out_end) {
    cur->count = 0;
    cur->cur_gen++;
    if (cur->cur_gen <= 0) { memset(cur->gen, 0, sizeof(cur->gen)); cur->cur_gen = 1; }
    nfa_add_closure(prog, cur, start_state, search_from, text, text_len, search_from);

    bool matched = false;
    size_t best_start = 0;
    size_t best_end = 0;
    size_t pos = search_from;

    for (;;) {
        if (step_budget) {
            if (*step_budget == 0) break;
            (*step_budget)--;
        }
        for (int i = 0; i < cur->count; i++) {
            if (prog->states[cur->list[i]].op == OP_MATCH) {
                size_t st_pos = cur->starts[i];
                if (pos > st_pos && (!whole_word || matches_whole_word(text, text_len, st_pos, pos))) {
                    if (!matched || st_pos < best_start || (st_pos == best_start && pos >= best_end)) {
                        matched    = true;
                        best_start = st_pos;
                        best_end   = pos;
                    }
                    break;
                }
            }
        }
        if (pos >= text_len) break;

        size_t next_pos = pos;
        uint32_t cp = mp_utf8_next(text, text_len, &next_pos);
        uint32_t fcp = fold_cp(cp, prog->case_sensitive);

        nxt->count = 0;
        nxt->cur_gen++;
        if (nxt->cur_gen <= 0) { memset(nxt->gen, 0, sizeof(nxt->gen)); nxt->cur_gen = 1; }

        for (int i = 0; i < cur->count; i++) {
            if (matched && cur->starts[i] > best_start) break;
            const NfaState *st = &prog->states[cur->list[i]];
            bool step = false;
            if (st->op == OP_CHAR && st->cp == fcp) step = true;
            else if (st->op == OP_ANY && cp != '\n' && cp != '\r') step = true;
            else if (st->op == OP_CLASS && nfa_class_match(&prog->classes[st->class_idx], cp, prog->case_sensitive)) step = true;
            if (step && st->out1 >= 0) {
                nfa_add_closure(prog, nxt, st->out1, cur->starts[i], text, text_len, next_pos);
            }
        }

        if (!matched) {
            nfa_add_closure(prog, nxt, start_state, next_pos, text, text_len, next_pos);
        } else if (nxt->count == 0) {
            break;
        }

        NfaStateSet *tmp = cur;
        cur = nxt;
        nxt = tmp;
        pos = next_pos;
    }

    if (matched) {
        *out_start = best_start;
        *out_end   = best_end;
    }
    return matched;
}

bool mp_find_matches(const char *text, size_t text_len,
                     const char *query, size_t query_len,
                     const MpFindOptions *opts, MpFindResult *out) {
    if (!out) return false;
    mp_find_result_init(out);
    if (!query || query_len == 0) return true;
    if (!text) { text = ""; text_len = 0; }

    bool case_sens  = opts ? opts->case_sensitive : false;
    bool whole_word = opts ? opts->whole_word     : false;
    bool use_regex  = opts ? opts->regex          : false;
    size_t limit    = (opts && opts->max_matches > 0) ? opts->max_matches : MP_MAX_FIND_MATCHES;

    if (use_regex) {
        NfaProg *prog = (NfaProg *)malloc(sizeof(NfaProg));
        NfaStateSet *s1 = (NfaStateSet *)calloc(1, sizeof(NfaStateSet));
        NfaStateSet *s2 = (NfaStateSet *)calloc(1, sizeof(NfaStateSet));
        if (!prog || !s1 || !s2) {
            free(prog); free(s1); free(s2);
            snprintf(out->error, sizeof(out->error), "Out of memory");
            return false;
        }
        int start_state = -1;
        if (!nfa_compile(query, query_len, case_sens, prog, &start_state)) {
            snprintf(out->error, sizeof(out->error), "%s", prog->error);
            free(prog); free(s1); free(s2);
            return false;
        }

        size_t pos = 0;
        size_t step_budget = (text_len <= 2000000u) ? (text_len * 8u + 100000u) : 16100000u;
        while (pos < text_len && step_budget > 0) {
            size_t m_start = 0, m_end = 0;
            if (!nfa_search_next(prog, start_state, text, text_len, pos, whole_word,
                                 &step_budget, s1, s2, &m_start, &m_end)) {
                break;
            }
            if (m_end <= m_start) {
                size_t next = advance_one_cp(text, text_len, m_start);
                if (next <= pos || next > text_len) break;
                pos = next;
                continue;
            }
            if (!find_push_match(out, m_start, m_end, limit)) break;
            pos = m_end;
        }
        free(prog); free(s1); free(s2);
        return true;
    }

    /* Literal search */
    if (query_len > text_len) return true;
    if (case_sens) {
        size_t pos = 0;
        while (pos + query_len <= text_len) {
            const char *hit = (const char *)memchr(text + pos, query[0], text_len - query_len - pos + 1);
            if (!hit) break;
            size_t idx = (size_t)(hit - text);
            if (memcmp(hit, query, query_len) == 0) {
                size_t end = idx + query_len;
                if (!whole_word || matches_whole_word(text, text_len, idx, end)) {
                    if (!find_push_match(out, idx, end, limit)) break;
                    pos = end;
                } else {
                    pos = idx + 1;
                }
            } else {
                pos = idx + 1;
            }
        }
        return true;
    }

    /* Case-insensitive literal search (UTF-8 codepoint aware) */
    size_t pos = 0;
    while (pos < text_len) {
        size_t ti = pos, qi = 0;
        bool eq = true;
        while (qi < query_len) {
            if (ti >= text_len) { eq = false; break; }
            uint32_t tcp = mp_utf8_next(text, text_len, &ti);
            uint32_t qcp = mp_utf8_next(query, query_len, &qi);
            if (fold_cp(tcp, false) != fold_cp(qcp, false)) { eq = false; break; }
        }
        if (eq) {
            if (!whole_word || matches_whole_word(text, text_len, pos, ti)) {
                if (!find_push_match(out, pos, ti, limit)) break;
                pos = ti;
                continue;
            }
        }
        pos = advance_one_cp(text, text_len, pos);
    }
    return true;
}

bool mp_replace_all(const char *text, size_t text_len,
                    const char *query, size_t query_len,
                    const char *replacement, size_t repl_len,
                    const MpFindOptions *opts, MpBuf *out,
                    size_t *out_count, char *err_buf, size_t err_cap) {
    if (!out) return false;
    mp_buf_clear(out);
    if (out_count) *out_count = 0;
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    MpFindResult res;
    if (!mp_find_matches(text, text_len, query, query_len, opts, &res)) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "%s", res.error);
        mp_find_result_free(&res);
        return false;
    }

    size_t prev = 0;
    for (size_t i = 0; i < res.count; i++) {
        size_t s = res.items[i].start;
        size_t e = res.items[i].end;
        if (s > prev && !mp_buf_push_bytes(out, text + prev, s - prev)) {
            mp_find_result_free(&res);
            return false;
        }
        if (repl_len > 0 && !mp_buf_push_bytes(out, replacement, repl_len)) {
            mp_find_result_free(&res);
            return false;
        }
        prev = e;
    }
    if (prev < text_len && !mp_buf_push_bytes(out, text + prev, text_len - prev)) {
        mp_find_result_free(&res);
        return false;
    }
    if (out_count) *out_count = res.count;
    mp_find_result_free(&res);
    return !out->oom;
}

/* ============================================================================
 * VS Code & Browser HTML Paste -> Markdown Normalizer
 * ============================================================================ */

static size_t decode_html_entity(const char *s, size_t len, size_t i, MpBuf *out) {
    if (i >= len || s[i] != '&') return 0;
    size_t semi = i + 1;
    while (semi < len && semi - i <= 12 && s[semi] != ';' && s[semi] != '&' && s[semi] != '<') semi++;
    if (semi >= len || s[semi] != ';') return 0;
    const char *e = s + i + 1;
    size_t elen = semi - (i + 1);
    if (elen == 3 && mp_ascii_ncasecmp(e, "amp", 3) == 0)  { mp_buf_push_char(out, '&'); return semi - i + 1; }
    if (elen == 2 && mp_ascii_ncasecmp(e, "lt", 2) == 0)   { mp_buf_push_char(out, '<'); return semi - i + 1; }
    if (elen == 2 && mp_ascii_ncasecmp(e, "gt", 2) == 0)   { mp_buf_push_char(out, '>'); return semi - i + 1; }
    if (elen == 4 && mp_ascii_ncasecmp(e, "quot", 4) == 0) { mp_buf_push_char(out, '"'); return semi - i + 1; }
    if (elen == 4 && mp_ascii_ncasecmp(e, "apos", 4) == 0) { mp_buf_push_char(out, '\''); return semi - i + 1; }
    if (elen == 4 && mp_ascii_ncasecmp(e, "nbsp", 4) == 0) { mp_buf_push_char(out, ' '); return semi - i + 1; }
    if (elen >= 2 && e[0] == '#') {
        uint32_t cp = 0;
        bool ok = false;
        if (e[1] == 'x' || e[1] == 'X') {
            for (size_t k = 2; k < elen; k++) {
                char c = e[k];
                int d = -1;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                if (d < 0) { ok = false; break; }
                cp = (cp << 4) | (uint32_t)d;
                ok = true;
            }
        } else {
            for (size_t k = 1; k < elen; k++) {
                if (!isdigit((unsigned char)e[k])) { ok = false; break; }
                cp = cp * 10 + (uint32_t)(e[k] - '0');
                ok = true;
            }
        }
        if (ok && cp > 0 && cp <= 0x10FFFF) {
            mp_buf_push_u32_utf8(out, cp);
            return semi - i + 1;
        }
    }
    return 0;
}

static bool str_contains_ci(const char *hay, size_t hlen, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (mp_ascii_ncasecmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static bool extract_attr_value(const char *tag, size_t tlen, const char *attr,
                               const char **out_val, size_t *out_vlen) {
    size_t alen = strlen(attr);
    for (size_t i = 0; i + alen < tlen; i++) {
        if ((i == 0 || isspace((unsigned char)tag[i - 1])) &&
            mp_ascii_ncasecmp(tag + i, attr, alen) == 0) {
            size_t p = i + alen;
            while (p < tlen && isspace((unsigned char)tag[p])) p++;
            if (p >= tlen || tag[p] != '=') continue;
            p++;
            while (p < tlen && isspace((unsigned char)tag[p])) p++;
            if (p >= tlen) return false;
            if (tag[p] == '"' || tag[p] == '\'') {
                char q = tag[p++];
                size_t vs = p;
                while (p < tlen && tag[p] != q) p++;
                *out_val  = tag + vs;
                *out_vlen = p - vs;
                return true;
            } else {
                size_t vs = p;
                while (p < tlen && !isspace((unsigned char)tag[p]) && tag[p] != '>') p++;
                *out_val  = tag + vs;
                *out_vlen = p - vs;
                return true;
            }
        }
    }
    return false;
}

/* Detects VS Code monospace multi-<div> clipboard HTML and converts cleanly to Markdown code. */
static bool try_convert_vscode_html(const char *html, size_t len, MpBuf *out) {
    const char *p = html;
    size_t n = len;
    /* Strip leading whitespace, <meta ...>, and <!--StartFragment--> */
    for (;;) {
        while (n > 0 && isspace((unsigned char)*p)) { p++; n--; }
        if (n >= 5 && mp_ascii_ncasecmp(p, "<meta", 5) == 0) {
            const char *gt = (const char *)memchr(p, '>', n);
            if (!gt) break;
            size_t skip = (size_t)(gt - p) + 1;
            p += skip; n -= skip;
            continue;
        }
        if (n >= 20 && mp_ascii_ncasecmp(p, "<!--StartFragment-->", 20) == 0) {
            p += 20; n -= 20;
            continue;
        }
        break;
    }
    /* Strip trailing whitespace and <!--EndFragment--> */
    for (;;) {
        while (n > 0 && isspace((unsigned char)p[n - 1])) n--;
        if (n >= 18 && mp_ascii_ncasecmp(p + n - 18, "<!--EndFragment-->", 18) == 0) {
            n -= 18;
            continue;
        }
        break;
    }

    if (n < 12 || mp_ascii_ncasecmp(p, "<div", 4) != 0) return false;
    if (mp_ascii_ncasecmp(p + n - 6, "</div>", 6) != 0) return false;
    const char *gt = (const char *)memchr(p, '>', n);
    if (!gt) return false;

    const char *style = NULL;
    size_t slen = 0;
    if (!extract_attr_value(p, (size_t)(gt - p) + 1, "style", &style, &slen)) return false;
    if (!str_contains_ci(style, slen, "white-space") || !str_contains_ci(style, slen, "pre")) return false;
    static const char *const MONOS[] = {
        "monospace", "consolas", "cascadia", "courier", "menlo", "monaco", "fira", "jetbrains", "sf mono"
    };
    bool is_mono = false;
    for (size_t i = 0; i < sizeof(MONOS) / sizeof(MONOS[0]); i++) {
        if (str_contains_ci(style, slen, MONOS[i])) { is_mono = true; break; }
    }
    if (!is_mono) return false;

    const char *inner = gt + 1;
    size_t ilen = (size_t)((p + n - 6) - inner);
    if (!str_contains_ci(inner, ilen, "<div")) return false;
    /* Reject if semantic block tags exist inside */
    static const char *const FORBIDDEN[] = {
        "<table", "<thead", "<tbody", "<tr", "<td", "<th", "<ul", "<ol", "<li",
        "<h1", "<h2", "<h3", "<h4", "<h5", "<h6", "<blockquote", "<img", "<p"
    };
    for (size_t i = 0; i < sizeof(FORBIDDEN) / sizeof(FORBIDDEN[0]); i++) {
        if (str_contains_ci(inner, ilen, FORBIDDEN[i])) return false;
    }

    /* Extract <div>...</div> and <br> lines */
    MpBuf code;
    mp_buf_init(&code);
    size_t line_count = 0;
    size_t i = 0;
    while (i < ilen) {
        while (i < ilen && isspace((unsigned char)inner[i])) i++;
        if (i >= ilen) break;
        if (i + 3 <= ilen && mp_ascii_ncasecmp(inner + i, "<br", 3) == 0) {
            const char *end_br = (const char *)memchr(inner + i, '>', ilen - i);
            if (!end_br) { mp_buf_free(&code); return false; }
            if (line_count > 0) mp_buf_push_char(&code, '\n');
            line_count++;
            i = (size_t)(end_br - inner) + 1;
            continue;
        }
        if (i + 4 <= ilen && mp_ascii_ncasecmp(inner + i, "<div", 4) == 0) {
            const char *open_end = (const char *)memchr(inner + i, '>', ilen - i);
            if (!open_end) { mp_buf_free(&code); return false; }
            size_t body_s = (size_t)(open_end - inner) + 1;
            /* Find closing </div> */
            size_t close_pos = (size_t)-1;
            for (size_t j = body_s; j + 6 <= ilen; j++) {
                if (mp_ascii_ncasecmp(inner + j, "</div>", 6) == 0) { close_pos = j; break; }
            }
            if (close_pos == (size_t)-1) { mp_buf_free(&code); return false; }
            if (line_count > 0) mp_buf_push_char(&code, '\n');
            line_count++;
            /* Strip inner tags and decode entities */
            for (size_t k = body_s; k < close_pos; ) {
                if (inner[k] == '<') {
                    const char *tg = (const char *)memchr(inner + k, '>', close_pos - k);
                    if (!tg) break;
                    k = (size_t)(tg - inner) + 1;
                    continue;
                }
                if (inner[k] == '&') {
                    size_t adv = decode_html_entity(inner, close_pos, k, &code);
                    if (adv > 0) { k += adv; continue; }
                }
                mp_buf_push_char(&code, inner[k++]);
            }
            i = close_pos + 6;
            continue;
        }
        /* Unexpected leftover content */
        mp_buf_free(&code);
        return false;
    }

    if (line_count == 0) { mp_buf_free(&code); return false; }
    if (line_count == 1) {
        bool ok = serialize_inline_code(code.data ? code.data : "", code.len, out);
        mp_buf_free(&code);
        return ok;
    }
    size_t flen = mp_code_fence_len(code.data ? code.data : "", code.len);
    for (size_t k = 0; k < flen; k++) mp_buf_push_char(out, '`');
    mp_buf_push_char(out, '\n');
    mp_buf_push_bytes(out, code.data ? code.data : "", code.len);
    mp_buf_push_char(out, '\n');
    for (size_t k = 0; k < flen; k++) mp_buf_push_char(out, '`');
    mp_buf_free(&code);
    return !out->oom;
}

static void ensure_blank_line_sep(MpBuf *out) {
    /* Trim trailing spaces on current line */
    while (out->len > 0 && (out->data[out->len - 1] == ' ' || out->data[out->len - 1] == '\t')) {
        out->len--;
        out->data[out->len] = '\0';
    }
    if (out->len == 0) return;
    size_t nls = 0;
    while (nls < out->len && out->data[out->len - 1 - nls] == '\n') nls++;
    if (nls == 0) mp_buf_push_bytes(out, "\n\n", 2);
    else if (nls == 1) mp_buf_push_char(out, '\n');
}

static void ensure_single_nl(MpBuf *out) {
    if (out->len == 0) return;
    if (out->data[out->len - 1] != '\n') mp_buf_push_char(out, '\n');
}

bool mp_html_to_markdown(const char *html, size_t len, MpBuf *out) {
    if (!out) return false;
    mp_buf_clear(out);
    if (!html || len == 0) return true;

    /* Fast path: VS Code monospace multi-<div> snippet */
    if (try_convert_vscode_html(html, len, out)) return true;

    bool in_pre = false;
    bool in_code = false;
    bool skip_content = false;
    int list_depth = 0;
    bool list_ordered[16];
    int list_counter[16];
    char link_href[512];
    bool in_link = false;
    bool in_quote = false;
    bool last_was_ws = true;
    MpBuf pre_buf;
    mp_buf_init(&pre_buf);

    size_t i = 0;
    while (i < len) {
        /* HTML comment <!-- ... --> */
        if (i + 3 < len && memcmp(html + i, "<!--", 4) == 0) {
            size_t j = i + 4;
            while (j + 2 < len && !(html[j] == '-' && html[j + 1] == '-' && html[j + 2] == '>')) j++;
            i = (j + 2 < len) ? j + 3 : len;
            continue;
        }

        if (html[i] == '<') {
            const char *gt = (const char *)memchr(html + i, '>', len - i);
            if (!gt) {
                if (!skip_content) mp_buf_push_char(in_pre ? &pre_buf : out, '<');
                i++;
                continue;
            }
            const char *tag_raw = html + i;
            size_t tag_raw_len = (size_t)(gt - tag_raw) + 1;
            size_t p = 1;
            bool is_close = false;
            if (p < tag_raw_len && tag_raw[p] == '/') { is_close = true; p++; }
            size_t ns = p;
            while (p < tag_raw_len && (isalnum((unsigned char)tag_raw[p]))) p++;
            char tname[24];
            size_t tn = p - ns;
            if (tn >= sizeof(tname)) tn = sizeof(tname) - 1;
            for (size_t k = 0; k < tn; k++) tname[k] = (char)tolower((unsigned char)tag_raw[ns + k]);
            tname[tn] = '\0';
            i = (size_t)(gt - html) + 1;

            /* Skip <head>, <script>, <style> contents */
            if (strcmp(tname, "script") == 0 || strcmp(tname, "style") == 0 || strcmp(tname, "head") == 0) {
                skip_content = !is_close;
                continue;
            }
            if (skip_content) continue;
            if (strcmp(tname, "meta") == 0 || strcmp(tname, "link") == 0 || strcmp(tname, "title") == 0) continue;

            if (strcmp(tname, "pre") == 0) {
                if (!is_close) {
                    in_pre = true;
                    mp_buf_clear(&pre_buf);
                } else if (in_pre) {
                    in_pre = false;
                    ensure_blank_line_sep(out);
                    /* Strip single trailing newline inside <pre> */
                    size_t pl = pre_buf.len;
                    if (pl > 0 && pre_buf.data[pl - 1] == '\n') pl--;
                    size_t flen = mp_code_fence_len(pre_buf.data ? pre_buf.data : "", pl);
                    for (size_t k = 0; k < flen; k++) mp_buf_push_char(out, '`');
                    mp_buf_push_char(out, '\n');
                    mp_buf_push_bytes(out, pre_buf.data ? pre_buf.data : "", pl);
                    mp_buf_push_char(out, '\n');
                    for (size_t k = 0; k < flen; k++) mp_buf_push_char(out, '`');
                    ensure_blank_line_sep(out);
                    last_was_ws = true;
                }
                continue;
            }

            if (in_pre) {
                if (strcmp(tname, "br") == 0) mp_buf_push_char(&pre_buf, '\n');
                continue;
            }

            if (tname[0] == 'h' && tname[1] >= '1' && tname[1] <= '6' && tname[2] == '\0') {
                int lv = tname[1] - '0';
                if (!is_close) {
                    ensure_blank_line_sep(out);
                    for (int k = 0; k < lv; k++) mp_buf_push_char(out, '#');
                    mp_buf_push_char(out, ' ');
                    last_was_ws = true;
                } else {
                    ensure_blank_line_sep(out);
                    last_was_ws = true;
                }
            } else if (strcmp(tname, "p") == 0 || strcmp(tname, "div") == 0) {
                if (!is_close) {
                    if (list_depth == 0) ensure_blank_line_sep(out);
                } else {
                    if (list_depth == 0) ensure_blank_line_sep(out);
                    else ensure_single_nl(out);
                }
                last_was_ws = true;
            } else if (strcmp(tname, "br") == 0) {
                mp_buf_push_char(out, '\n');
                last_was_ws = true;
            } else if (strcmp(tname, "hr") == 0) {
                ensure_blank_line_sep(out);
                mp_buf_push_cstr(out, "---");
                ensure_blank_line_sep(out);
                last_was_ws = true;
            } else if (strcmp(tname, "blockquote") == 0) {
                if (!is_close) {
                    ensure_blank_line_sep(out);
                    mp_buf_push_cstr(out, "> ");
                    in_quote = true;
                    last_was_ws = true;
                } else {
                    in_quote = false;
                    ensure_blank_line_sep(out);
                    last_was_ws = true;
                }
            } else if (strcmp(tname, "strong") == 0 || strcmp(tname, "b") == 0) {
                mp_buf_push_cstr(out, "**");
            } else if (strcmp(tname, "em") == 0 || strcmp(tname, "i") == 0) {
                mp_buf_push_char(out, '*');
            } else if (strcmp(tname, "u") == 0) {
                mp_buf_push_cstr(out, is_close ? "</u>" : "<u>");
            } else if (strcmp(tname, "del") == 0 || strcmp(tname, "s") == 0) {
                mp_buf_push_cstr(out, "~~");
            } else if (strcmp(tname, "code") == 0) {
                if (!is_close) {
                    in_code = true;
                    mp_buf_push_char(out, '`');
                } else if (in_code) {
                    in_code = false;
                    mp_buf_push_char(out, '`');
                }
            } else if (strcmp(tname, "a") == 0) {
                if (!is_close) {
                    const char *hv = NULL;
                    size_t hlen = 0;
                    if (extract_attr_value(tag_raw, tag_raw_len, "href", &hv, &hlen) && hlen > 0) {
                        size_t cpy = hlen < sizeof(link_href) - 1 ? hlen : sizeof(link_href) - 1;
                        memcpy(link_href, hv, cpy);
                        link_href[cpy] = '\0';
                        in_link = true;
                        mp_buf_push_char(out, '[');
                    }
                } else if (in_link) {
                    in_link = false;
                    mp_buf_push_cstr(out, "](");
                    mp_buf_push_cstr(out, link_href);
                    mp_buf_push_char(out, ')');
                }
            } else if (strcmp(tname, "ul") == 0 || strcmp(tname, "ol") == 0) {
                if (!is_close) {
                    if (list_depth == 0) ensure_blank_line_sep(out);
                    else ensure_single_nl(out);
                    if (list_depth < 16) {
                        list_ordered[list_depth] = (strcmp(tname, "ol") == 0);
                        list_counter[list_depth] = 0;
                        list_depth++;
                    }
                } else {
                    if (list_depth > 0) list_depth--;
                    if (list_depth == 0) ensure_blank_line_sep(out);
                }
                last_was_ws = true;
            } else if (strcmp(tname, "li") == 0) {
                if (!is_close) {
                    ensure_single_nl(out);
                    int d = list_depth > 0 ? list_depth - 1 : 0;
                    for (int k = 0; k < d; k++) mp_buf_push_cstr(out, "  ");
                    if (list_depth > 0 && list_ordered[d]) {
                        list_counter[d]++;
                        mp_buf_push_fmt(out, "%d. ", list_counter[d]);
                    } else {
                        mp_buf_push_cstr(out, "- ");
                    }
                    last_was_ws = true;
                } else {
                    ensure_single_nl(out);
                    last_was_ws = true;
                }
            }
            continue;
        }

        if (skip_content) { i++; continue; }

        MpBuf *dst = in_pre ? &pre_buf : out;
        if (html[i] == '&') {
            MpBuf ent;
            mp_buf_init(&ent);
            size_t adv = decode_html_entity(html, len, i, &ent);
            if (adv > 0) {
                if (in_pre || in_code) {
                    mp_buf_push_bytes(dst, ent.data, ent.len);
                    last_was_ws = false;
                } else {
                    for (size_t k = 0; k < ent.len; k++) {
                        if (isspace((unsigned char)ent.data[k])) {
                            if (!last_was_ws) { mp_buf_push_char(dst, ' '); last_was_ws = true; }
                        } else {
                            mp_buf_push_char(dst, ent.data[k]);
                            last_was_ws = false;
                        }
                    }
                }
                mp_buf_free(&ent);
                i += adv;
                continue;
            }
            mp_buf_free(&ent);
        }

        char ch = html[i++];
        if (in_pre || in_code) {
            if (ch != '\r') mp_buf_push_char(dst, ch);
            last_was_ws = false;
        } else if (isspace((unsigned char)ch)) {
            if (!last_was_ws) {
                mp_buf_push_char(dst, ' ');
                last_was_ws = true;
            }
        } else {
            if (in_quote && out->len > 0 && out->data[out->len - 1] == '\n') {
                mp_buf_push_cstr(out, "> ");
            }
            mp_buf_push_char(dst, ch);
            last_was_ws = false;
        }
    }

    mp_buf_free(&pre_buf);
    /* Trim trailing whitespace/newlines */
    while (out->len > 0 && (out->data[out->len - 1] == '\n' ||
                            out->data[out->len - 1] == ' ' ||
                            out->data[out->len - 1] == '\t')) {
        out->len--;
        out->data[out->len] = '\0';
    }
    return !out->oom;
}
