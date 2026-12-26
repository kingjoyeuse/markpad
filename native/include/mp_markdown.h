#ifndef MP_MARKDOWN_H
#define MP_MARKDOWN_H

#include "mp_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * CommonMark Fence Scanner & Code Auto-Indent (1:1 parity with code-indent.js)
 * ============================================================================ */

typedef struct {
    char   ch;   /* '`' or '~' */
    size_t len;  /* >= 3 */
} MpFence;

typedef struct {
    bool   exit_code_block;
    size_t delete_from;
    size_t delete_to;
    size_t replace_from;
    size_t replace_to;
    char  *insert;
    size_t insert_len;
    size_t cursor_offset;
    size_t selection_from;
    size_t selection_to;
} MpCodeEditPlan;

void mp_code_edit_plan_free(MpCodeEditPlan *plan);

/* CommonMark opening fence check; rejects backticks inside backtick info strings. */
bool mp_is_fence_open(const char *line, size_t len, MpFence *out_fence);
bool mp_is_fence_close(const char *line, size_t len, MpFence fence);

/* Minimum safe backtick fence length for code content (max backtick run + 1, min 3). */
size_t mp_code_fence_len(const char *content, size_t len);

/* Detects "\t" (default), "  ", or "    " matching existing block indentation. */
void mp_detect_code_indent_unit(const char *code, size_t len, char out_unit[5]);

/* Returns true when text before caret opens a new indented block. */
bool mp_should_increase_code_indent(const char *line, size_t len);

/* Computes edit plan for Enter inside a code block. */
bool mp_compute_code_enter(const char *code, size_t len, size_t sel_from, size_t sel_to,
                           bool allow_exit, MpCodeEditPlan *plan);

/* Outdents an indent-only line when typing '}', ']', or ')'. Returns false if no-op. */
bool mp_compute_code_closing_outdent(const char *code, size_t len, size_t pos, char ch,
                                     MpCodeEditPlan *plan);

/* Computes Tab / Shift+Tab replacement for single-caret or multiline code selections. */
bool mp_compute_code_tab(const char *code, size_t len, size_t sel_from, size_t sel_to,
                         bool outdent, MpCodeEditPlan *plan);

/* Locates enclosing fenced code block body range [out_start, out_end] in raw Markdown. */
bool mp_find_raw_code_fence(const char *text, size_t len, size_t caret,
                            size_t *out_start, size_t *out_end);

/* ============================================================================
 * Linear O(L) Incremental Syntax Code Lexer
 * ============================================================================ */

typedef enum {
    MP_TOK_NONE = 0,
    MP_TOK_COMMENT,
    MP_TOK_STRING,
    MP_TOK_KEYWORD,
    MP_TOK_NUMBER,
    MP_TOK_TYPE,
    MP_TOK_FUNC,
    MP_TOK_PUNCT,
    MP_TOK_TAG,
    MP_TOK_ATTR,
    MP_TOK_PROP,
    MP_TOK_PREPROC
} MpTokenKind;

typedef struct {
    size_t      start;
    size_t      end;
    MpTokenKind kind;
} MpSyntaxToken;

typedef struct {
    MpSyntaxToken *items;
    size_t         count;
    size_t         cap;
} MpTokenList;

void mp_token_list_init(MpTokenList *list);
void mp_token_list_free(MpTokenList *list);

/* Lexes code in O(L) with strictly disjoint, bounds-clamped tokens (end <= len). */
bool mp_lex_code(const char *code, size_t len, const char *lang, MpTokenList *out);

/* ============================================================================
 * URI Security Validators & Raw Preservation Detector
 * ============================================================================ */

/* Allows https:, http:, mailto:, #anchor, safe relative paths; blocks javascript:, data:, file:, //, \\. */
bool mp_is_allowed_link_uri(const char *uri, size_t len);

/* Allows ONLY raster data:image/(png|jpeg|jpg|gif|webp|bmp|avif);base64,... payloads. */
bool mp_is_safe_image_uri(const char *uri, size_t len);

/* Recognizes #markpad-cell-<id> live spreadsheet cell links. */
bool mp_is_live_cell_link(const char *uri, size_t len, const char **out_id, size_t *out_id_len);

typedef enum {
    MP_RAW_NONE = 0,
    MP_RAW_TOO_LARGE,
    MP_RAW_FRONT_MATTER,
    MP_RAW_REF_DEF,
    MP_RAW_DISPLAY_MATH,
    MP_RAW_MALFORMED_TABLE,
    MP_RAW_NESTED_HTML
} MpRawReason;

/* Counts GFM table cells on a single line, respecting \| and inline `...` code spans. */
size_t mp_md_count_table_cells(const char *line, size_t len);

/* Detects constructs requiring conservative Raw preservation (BOM-stripped front matter,
 * malformed excess-column GFM tables, ref-defs, display math, nested HTML blocks, >8 MiB). */
bool mp_md_needs_raw_preservation(const char *text, size_t len, MpRawReason *out_reason);

/* ============================================================================
 * Lossless Block / Inline Markdown Document Model
 * ============================================================================ */

typedef enum {
    MP_SPAN_TEXT = 0,
    MP_SPAN_BOLD,
    MP_SPAN_ITALIC,
    MP_SPAN_UNDERLINE,
    MP_SPAN_STRIKE,
    MP_SPAN_CODE,
    MP_SPAN_LINK,
    MP_SPAN_IMAGE
} MpInlineKind;

enum {
    MP_MARK_BOLD      = 1u << 0,
    MP_MARK_ITALIC    = 1u << 1,
    MP_MARK_UNDERLINE = 1u << 2,
    MP_MARK_STRIKE    = 1u << 3,
    MP_MARK_CODE      = 1u << 4
};

typedef struct {
    MpInlineKind kind;
    uint32_t     marks;
    char        *text;
    size_t       text_len;
    char        *href;
    size_t       href_len;
    char        *title;
    size_t       title_len;
    bool         is_live_cell;
    bool         uri_safe;
    bool         escaped_link_bracket;
} MpInlineSpan;

typedef struct {
    MpInlineSpan *items;
    size_t        count;
    size_t        cap;
} MpSpanList;

typedef enum {
    MP_BLK_PARAGRAPH = 0,
    MP_BLK_HEADING,
    MP_BLK_CODE,
    MP_BLK_BLOCKQUOTE,
    MP_BLK_LIST_ITEM,
    MP_BLK_TABLE,
    MP_BLK_HR,
    MP_BLK_HTML_BLOCK
} MpBlockKind;

typedef enum {
    MP_LIST_BULLET = 0,
    MP_LIST_ORDERED,
    MP_LIST_TASK
} MpListKind;

typedef enum {
    MP_ALIGN_NONE = 0,
    MP_ALIGN_LEFT,
    MP_ALIGN_CENTER,
    MP_ALIGN_RIGHT
} MpTableAlign;

typedef struct {
    MpSpanList spans;
} MpTableCell;

typedef struct {
    MpBlockKind kind;

    /* Paragraph / Heading / Blockquote / List Item inline content */
    MpSpanList  spans;

    /* Heading: 1..6 */
    int         heading_level;

    /* Code block */
    char       *code_info;
    char       *code_text;
    size_t      code_text_len;
    char        fence_char;   /* '`', '~', or '\0' for 4-space indented */
    size_t      fence_len;

    /* Blockquote */
    int         quote_depth;  /* >= 1 */

    /* List item */
    MpListKind  list_kind;
    char        list_marker;  /* '-', '*', '+', or '.'/')' */
    int         order_num;
    bool        task_checked;
    int         indent_depth;
    bool        indent_tab;

    /* Table */
    size_t        table_cols;
    size_t        table_rows;   /* includes header row at index 0 */
    MpTableAlign *table_aligns;
    MpTableCell  *table_cells;  /* table_rows * table_cols */

    /* HR */
    char        hr_char;

    /* HTML block */
    char       *html_text;
    size_t      html_text_len;
} MpBlock;

typedef struct {
    bool        has_bom;
    bool        use_crlf;
    bool        needs_raw_preservation;
    MpRawReason raw_reason;
    MpBlock    *blocks;
    size_t      block_count;
    size_t      block_cap;
    bool        trailing_newline;
} MpDoc;

void mp_doc_init(MpDoc *doc);
void mp_doc_free(MpDoc *doc);

/* Parses Markdown into top-level blocks + inline spans, preserving BOM, CRLF,
 * literal leading/inline tabs, 4-space code blocks, tab-nested lists, escaped \# and \[...\](...). */
bool mp_md_parse(const char *text, size_t len, MpDoc *doc);

/* Serializes MpDoc back to Markdown with dynamic backtick fence length, BOM & CRLF preservation. */
bool mp_md_serialize(const MpDoc *doc, MpBuf *out);

/* ============================================================================
 * Zero-Allocation Document Metrics
 * ============================================================================ */

typedef struct {
    size_t chars;
    size_t words;
    size_t lines;
    size_t last_line_len;
    size_t utf8_bytes;
} MpTextStats;

typedef struct {
    size_t line;
    size_t column;
} MpLineCol;

MpTextStats mp_text_stats(const char *text, size_t len);
MpLineCol   mp_text_line_col(const char *text, size_t len, size_t byte_offset);

/* ============================================================================
 * Bounded Non-Backtracking Find & Replace Engine
 * ============================================================================ */

#define MP_MAX_FIND_MATCHES 10000u

typedef struct {
    bool   case_sensitive;
    bool   whole_word;
    bool   regex;
    size_t max_matches; /* 0 defaults to MP_MAX_FIND_MATCHES */
} MpFindOptions;

typedef struct {
    size_t start;
    size_t end;
} MpFindMatch;

typedef struct {
    MpFindMatch *items;
    size_t       count;
    size_t       cap;
    bool         truncated;
    char         error[128];
} MpFindResult;

void mp_find_result_init(MpFindResult *res);
void mp_find_result_free(MpFindResult *res);

/* Returns false on invalid regex (populating out->error) or OOM; true otherwise. */
bool mp_find_matches(const char *text, size_t text_len,
                     const char *query, size_t query_len,
                     const MpFindOptions *opts, MpFindResult *out);

/* Replaces all matches of query with replacement into out. */
bool mp_replace_all(const char *text, size_t text_len,
                    const char *query, size_t query_len,
                    const char *replacement, size_t repl_len,
                    const MpFindOptions *opts, MpBuf *out,
                    size_t *out_count, char *err_buf, size_t err_cap);

/* ============================================================================
 * VS Code & Browser HTML Paste -> Markdown Normalizer
 * ============================================================================ */

bool mp_html_to_markdown(const char *html, size_t len, MpBuf *out);

#ifdef __cplusplus
}
#endif

#endif /* MP_MARKDOWN_H */
