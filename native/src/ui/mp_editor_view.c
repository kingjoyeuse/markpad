#include "mp_win32.h"

#include <ctype.h>
#include <imm.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif
#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

static const wchar_t MP_EDITOR_CLASS[] = L"MarkpadEditorCanvas";
static bool g_editor_class_registered = false;
static UINT g_cf_html = 0;

#define MP_CARET_TIMER_ID 1001
#define MP_UNDO_MAX_OPS   512
#define MP_UNDO_COALESCE_MS 750

/* ============================================================================
 * Internal Data Structures
 * ============================================================================ */

typedef struct {
    size_t pos;
    char  *removed;
    size_t removed_len;
    char  *inserted;
    size_t inserted_len;
    size_t before_anchor;
    size_t before_caret;
    size_t after_anchor;
    size_t after_caret;
    bool   coalesce_typing;
    DWORD  tick_ms;
} MpUndoOp;

typedef enum {
    MP_VBLK_BLANK = 0,
    MP_VBLK_PARAGRAPH,
    MP_VBLK_HEADING,
    MP_VBLK_CODE,
    MP_VBLK_BLOCKQUOTE,
    MP_VBLK_LIST_ITEM,
    MP_VBLK_TABLE,
    MP_VBLK_HR,
    MP_VBLK_HTML
} MpVisBlockKind;

typedef struct {
    MpVisBlockKind kind;
    size_t         line_start;      /* inclusive line index in ed->line_starts */
    size_t         line_end;        /* inclusive line index */
    size_t         src_start;       /* LF byte offset start */
    size_t         src_end;         /* LF byte offset end (excluding trailing \n) */
    int            y_top;           /* pixel Y in document coordinates */
    int            height;          /* pixel height */
    bool           height_exact;
    /* Block-specific metadata (zero per-block heap allocations!) */
    int            heading_level;   /* 1..6 */
    int            quote_depth;
    MpListKind     list_kind;
    char           list_marker;
    int            order_num;
    bool           task_checked;
    int            indent_depth;
    size_t         checkbox_offset; /* byte offset of ' ' or 'x' inside [ ] */
    size_t         content_offset;  /* byte offset where inline content starts on line_start */
    char           fence_char;      /* '`', '~', or '\0' for 4-space indented */
    size_t         fence_len;
    size_t         code_body_start; /* LF byte offset of code content */
    size_t         code_body_end;
    char           code_lang[32];
    size_t         table_cols;
    size_t         table_rows;      /* includes header row; excludes delimiter row */
} MpVisBlock;

typedef struct {
    size_t       src_start;       /* visible text byte start in ed->text */
    size_t       src_end;         /* visible text byte end in ed->text */
    size_t       raw_start;       /* full markdown byte start (including delimiters) */
    size_t       raw_end;         /* full markdown byte end */
    MpInlineKind kind;
    uint32_t     marks;
    bool         is_live_cell;
    bool         uri_safe;
    size_t       href_start;
    size_t       href_end;
    size_t       live_id_start;
    size_t       live_id_end;
} MpVisRun;

typedef enum {
    MP_HIT_CHECKBOX = 1,
    MP_HIT_LIVE_CELL,
    MP_HIT_LINK,
    MP_HIT_GHOST_ROW,
    MP_HIT_GHOST_COL,
    MP_HIT_TABLE_CELL,
    MP_HIT_CODE_COPY,
    MP_HIT_CODE_LANG,
    MP_HIT_CODE_BOX
} MpHitKind;

typedef struct {
    MpHitKind kind;
    RECT      rc;             /* client coordinates */
    size_t    block_idx;
    size_t    byte_offset;    /* checkbox char offset or cell start */
    size_t    byte_end;       /* cell end or link end */
    size_t    href_start;
    size_t    href_end;
    size_t    id_start;
    size_t    id_end;
    size_t    row;
    size_t    col;
    bool      uri_safe;
} MpHitbox;

typedef struct {
    size_t line_idx;
    size_t src_start;
    size_t src_end;
    int    y_top;
    int    height;
    int    x_left;
    int    tab_px;
    HFONT  font;
    bool   is_code;
    int    x_right; /* <= 0: full-width line (Raw/Code/HTML); > 0: exact visual run span */
} MpPaintedLine;

struct MpEditorView {
    HWND              hwnd;
    HINSTANCE         hinst;
    MpPalette         pal;
    const MpFonts    *fonts;
    MpEditorCallbacks cbs;

    /* Canonical LF-normalized UTF-8 text (no BOM, no \r) */
    char             *text;
    size_t            len;
    size_t            cap;
    bool              has_bom;
    bool              use_crlf;
    uint64_t          edit_gen;

    /* Fast line-start index (O(1) line lookup, rebuilt in O(N)) */
    size_t           *line_starts;
    size_t            line_count;
    size_t            line_cap;

    /* Cached text stats keyed by (edit_gen, mode) */
    uint64_t          stats_gen;
    MpEditorMode      stats_mode;
    MpTextStats       cached_stats;

    /* Mode & view options */
    MpEditorMode      mode;
    bool              word_wrap;
    UINT              dpi;
    int               client_w;
    int               client_h;
    int               scroll_x;
    int               scroll_y;
    int               total_h;
    int               max_line_w;
    int               raw_line_h;
    int               raw_char_w;
    int               body_line_h;
    int               body_space_w;
    int               h_line_h[4];
    bool              has_active_ghost_table;
    size_t            active_ghost_table_idx;

    /* Selection & remembered caret (LF byte offsets, preserved while unfocused!) */
    size_t            anchor;
    size_t            caret;
    int               preferred_x;    /* -1 if unset */
    bool              focused;
    bool              caret_visible;
    uint16_t          pending_high_surrogate;

    /* Mouse interaction */
    bool              mouse_dragging;
    bool              tracking_mouse;
    bool              has_hover_code_block;
    size_t            hover_code_block_idx;
    bool              hover_code_copy;
    bool              hover_code_lang;
    DWORD             last_click_tick;
    int               click_count;
    POINT             last_click_pt;
    bool              pending_live_click;
    char              pending_live_id[96];

    /* Ghost table cell state (NEVER serialized until user types into it!) */
    bool              ghost_active;
    size_t            ghost_block_idx;
    bool              ghost_is_col;   /* false = bottom ghost row, true = right ghost col */
    size_t            ghost_row;
    size_t            ghost_col;

    /* Undo / Redo stacks */
    MpUndoOp         *undo_stack;
    size_t            undo_count;
    size_t            undo_cap;
    MpUndoOp         *redo_stack;
    size_t            redo_count;
    size_t            redo_cap;
    bool              undo_group_closed;

    /* Find highlights (converted to LF offsets; 0 overhead when find_count == 0) */
    MpFindMatch      *find_matches;
    size_t            find_count;
    size_t            find_cap;
    int               find_current;

    /* Formatted WYSIWYG virtualized block index */
    MpVisBlock       *blocks;
    size_t            block_count;
    size_t            block_cap;
    bool              blocks_dirty;
    bool              layout_dirty;

    /* Interactive hitboxes & visible lines populated during paint */
    MpHitbox         *hitboxes;
    size_t            hitbox_count;
    size_t            hitbox_cap;

    MpPaintedLine    *painted_lines;
    size_t            painted_count;
    size_t            painted_cap;

    /* Raw-mode word-wrap Y-offset cache (line_count + 1 entries when word_wrap == true) */
    int              *raw_wrap_y;
    size_t            raw_wrap_cap;
    int               raw_wrap_cols;

    /* Reusable double-buffer GDI backbuffer (freed in WM_NCDESTROY) */
    HDC               bb_dc;
    HBITMAP           bb_bmp;
    HGDIOBJ           bb_old_bmp;
    int               bb_w;
    int               bb_h;
};

/* ============================================================================
 * Forward Declarations
 * ============================================================================ */

static void editor_rebuild_lines(MpEditorView *ed);
static void editor_rebuild_blocks(MpEditorView *ed);
static void editor_ensure_layout(MpEditorView *ed);
static void editor_update_scrollbars(MpEditorView *ed);
static void editor_ensure_caret_visible(MpEditorView *ed, bool center);
static void editor_invalidate(MpEditorView *ed);
static void editor_free_backbuffer(MpEditorView *ed);
static void editor_copy_utf8_to_clipboard(MpEditorView *ed, const char *utf8, size_t len);
static size_t editor_line_content_offset(const MpEditorView *ed, size_t line);
static bool find_enclosing_code_body(const MpEditorView *ed, size_t pos,
                                     size_t *out_body_start, size_t *out_body_end,
                                     size_t *out_after_close);
static bool editor_apply_edit(MpEditorView *ed, size_t from, size_t to,
                              const char *ins, size_t ins_len,
                              size_t new_anchor, size_t new_caret,
                              bool record_undo, bool coalesce_typing,
                              bool check_live_cell_cb);

/* ============================================================================
 * UTF-8 & Small Helpers
 * ============================================================================ */

static size_t clamp_size(size_t v, size_t hi) {
    return v > hi ? hi : v;
}

static bool is_utf8_cont(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

static size_t utf8_prev_cp(const char *s, size_t pos) {
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && is_utf8_cont((unsigned char)s[pos])) pos--;
    return pos;
}

static size_t utf8_next_cp(const char *s, size_t len, size_t pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && is_utf8_cont((unsigned char)s[pos])) pos++;
    return pos;
}

static bool is_word_byte(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}

static size_t find_word_left(const char *s, size_t pos) {
    while (pos > 0) {
        size_t p = utf8_prev_cp(s, pos);
        if (s[p] == '\n') return (p == pos - 1 && pos > 0) ? p : pos;
        if (is_word_byte((unsigned char)s[p])) break;
        pos = p;
    }
    while (pos > 0) {
        size_t p = utf8_prev_cp(s, pos);
        if (!is_word_byte((unsigned char)s[p])) break;
        pos = p;
    }
    return pos;
}

static size_t find_word_right(const char *s, size_t len, size_t pos) {
    while (pos < len) {
        if (s[pos] == '\n') return utf8_next_cp(s, len, pos);
        if (is_word_byte((unsigned char)s[pos])) break;
        pos = utf8_next_cp(s, len, pos);
    }
    while (pos < len && is_word_byte((unsigned char)s[pos])) {
        pos = utf8_next_cp(s, len, pos);
    }
    return pos;
}

/* Map UTF-16 code unit index -> UTF-8 byte offset within s[0..len]. */
static size_t utf16_idx_to_utf8(const char *s, size_t len, size_t target_u16) {
    size_t pos = 0;
    size_t u16 = 0;
    while (pos < len && u16 < target_u16) {
        size_t before = pos;
        uint32_t cp = mp_utf8_next(s, len, &pos);
        size_t units = (cp > 0xFFFFu) ? 2u : 1u;
        if (u16 + units > target_u16) return before;
        u16 += units;
    }
    return pos;
}

/* Map UTF-8 byte offset within s[0..len] -> UTF-16 code unit index. */
static size_t utf8_to_utf16_idx(const char *s, size_t len, size_t target_byte) {
    if (target_byte > len) target_byte = len;
    size_t pos = 0;
    size_t u16 = 0;
    while (pos < target_byte) {
        uint32_t cp = mp_utf8_next(s, target_byte, &pos);
        u16 += (cp > 0xFFFFu) ? 2u : 1u;
    }
    return u16;
}

static bool text_reserve(MpEditorView *ed, size_t needed) {
    if (needed + 1 <= ed->cap) return true;
    size_t next = ed->cap ? ed->cap : 256;
    while (next < needed + 1) {
        if (next > ((size_t)-1) / 2) { next = needed + 1; break; }
        next *= 2;
    }
    char *p = (char *)realloc(ed->text, next);
    if (!p) return false;
    ed->text = p;
    ed->cap  = next;
    return true;
}

/* Normalize input UTF-8 by stripping \r before \n (and lone \r -> \n). */
static char *normalize_to_lf(const char *src, size_t len, size_t *out_len) {
    MpBuf b;
    mp_buf_init(&b);
    if (!mp_buf_reserve(&b, len + 1)) {
        if (out_len) *out_len = 0;
        return NULL;
    }
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '\r') {
            if (i + 1 < len && src[i + 1] == '\n') continue;
            mp_buf_push_char(&b, '\n');
        } else {
            mp_buf_push_char(&b, src[i]);
        }
    }
    if (b.oom) {
        mp_buf_free(&b);
        if (out_len) *out_len = 0;
        return NULL;
    }
    if (!b.data) {
        char *empty = mp_strdup("");
        if (out_len) *out_len = 0;
        return empty;
    }
    return mp_buf_detach(&b, out_len);
}

/* ============================================================================
 * Line Index & O(log N) Body <-> LF Offset Mapping
 * ============================================================================ */

static void editor_rebuild_lines(MpEditorView *ed) {
    ed->line_count = 0;
    if (ed->line_cap < 16) {
        size_t *p = (size_t *)realloc(ed->line_starts, 64 * sizeof(size_t));
        if (!p) return;
        ed->line_starts = p;
        ed->line_cap = 64;
    }
    ed->line_starts[ed->line_count++] = 0;
    const char *s = ed->text ? ed->text : "";
    const char *p = s;
    const char *end = s + ed->len;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (!nl) break;
        size_t next_start = (size_t)(nl - s) + 1;
        if (ed->line_count == ed->line_cap) {
            size_t ncap = ed->line_cap * 2;
            size_t *arr = (size_t *)realloc(ed->line_starts, ncap * sizeof(size_t));
            if (!arr) return;
            ed->line_starts = arr;
            ed->line_cap = ncap;
        }
        ed->line_starts[ed->line_count++] = next_start;
        p = nl + 1;
    }
}

static size_t editor_line_of_offset(const MpEditorView *ed, size_t lf_pos) {
    if (ed->line_count == 0) return 0;
    if (lf_pos >= ed->len) return ed->line_count - 1;
    size_t lo = 0, hi = ed->line_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ed->line_starts[mid] <= lf_pos) lo = mid;
        else hi = mid;
    }
    return lo;
}

static size_t editor_line_end_lf(const MpEditorView *ed, size_t line_idx) {
    if (line_idx + 1 < ed->line_count) {
        size_t next = ed->line_starts[line_idx + 1];
        return (next > 0) ? (next - 1) : 0; /* exclude '\n' */
    }
    return ed->len;
}

static size_t editor_lf_to_body_offset(const MpEditorView *ed, size_t lf_pos) {
    if (lf_pos > ed->len) lf_pos = ed->len;
    size_t bom = ed->has_bom ? 3u : 0u;
    if (!ed->use_crlf) return bom + lf_pos;
    size_t line = editor_line_of_offset(ed, lf_pos);
    return bom + lf_pos + line;
}

static size_t editor_body_to_lf_offset(const MpEditorView *ed, size_t body_pos) {
    size_t bom = ed->has_bom ? 3u : 0u;
    if (body_pos <= bom) return 0;
    size_t p = body_pos - bom;
    if (!ed->use_crlf) return clamp_size(p, ed->len);
    if (ed->line_count == 0) return 0;
    /* Line i starts in body (sans BOM) at line_starts[i] + i */
    size_t lo = 0, hi = ed->line_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ed->line_starts[mid] + mid <= p) lo = mid;
        else hi = mid;
    }
    size_t lf_end = editor_line_end_lf(ed, lo);
    size_t lf_pos = (p > lo) ? (p - lo) : 0;
    if (lf_pos > lf_end) lf_pos = lf_end;
    return clamp_size(lf_pos, ed->len);
}

/* ============================================================================
 * Undo / Redo Stack
 * ============================================================================ */

static void undo_op_free(MpUndoOp *op) {
    free(op->removed);
    free(op->inserted);
    op->removed = NULL;
    op->inserted = NULL;
}

static void undo_stack_clear(MpUndoOp **arr, size_t *count) {
    for (size_t i = 0; i < *count; i++) undo_op_free(&(*arr)[i]);
    *count = 0;
}

static void editor_clear_history(MpEditorView *ed) {
    undo_stack_clear(&ed->undo_stack, &ed->undo_count);
    undo_stack_clear(&ed->redo_stack, &ed->redo_count);
    ed->undo_group_closed = true;
}

static bool undo_stack_push(MpUndoOp **arr, size_t *count, size_t *cap, const MpUndoOp *op) {
    if (*count >= MP_UNDO_MAX_OPS) {
        undo_op_free(&(*arr)[0]);
        memmove(*arr, *arr + 1, (*count - 1) * sizeof(MpUndoOp));
        (*count)--;
    }
    if (*count == *cap) {
        size_t next = *cap ? (*cap * 2) : 32;
        if (next > MP_UNDO_MAX_OPS) next = MP_UNDO_MAX_OPS;
        MpUndoOp *p = (MpUndoOp *)realloc(*arr, next * sizeof(MpUndoOp));
        if (!p) return false;
        *arr = p;
        *cap = next;
    }
    (*arr)[(*count)++] = *op;
    return true;
}

/* ============================================================================
 * Live Cell Link & Markdown Link Helpers
 * ============================================================================ */

typedef struct {
    size_t full_start;
    size_t full_end;
    size_t label_start;
    size_t label_end;
    size_t href_start;
    size_t href_end;
    bool   is_live_cell;
    size_t live_id_start;
    size_t live_id_end;
} MpLinkMatch;

/* Finds a Markdown link [label](href) on the line enclosing byte offset `pos`. */
static bool find_link_at_offset(const MpEditorView *ed, size_t pos, MpLinkMatch *out) {
    if (!ed->text || ed->len == 0) return false;
    size_t line = editor_line_of_offset(ed, clamp_size(pos, ed->len));
    size_t ls = ed->line_starts[line];
    size_t le = editor_line_end_lf(ed, line);
    const char *s = ed->text;

    for (size_t i = ls; i < le; i++) {
        if (s[i] == '\\' && i + 1 < le) { i++; continue; }
        if (s[i] == '!' && i + 1 < le && s[i + 1] == '[') { i++; continue; }
        if (s[i] != '[') continue;
        size_t rb = i + 1;
        int nest = 0;
        bool found_rb = false;
        while (rb < le) {
            if (s[rb] == '\\' && rb + 1 < le) { rb += 2; continue; }
            if (s[rb] == '[') nest++;
            else if (s[rb] == ']') {
                if (nest == 0) { found_rb = true; break; }
                nest--;
            }
            rb++;
        }
        if (!found_rb || rb + 1 >= le || s[rb + 1] != '(') continue;
        size_t rp = rb + 2;
        int pnest = 0;
        bool found_rp = false;
        while (rp < le) {
            if (s[rp] == '\\' && rp + 1 < le) { rp += 2; continue; }
            if (s[rp] == '(') pnest++;
            else if (s[rp] == ')') {
                if (pnest == 0) { found_rp = true; break; }
                pnest--;
            }
            rp++;
        }
        if (!found_rp) continue;

        size_t full_start = i;
        size_t full_end   = rp + 1;
        if (pos >= full_start && pos <= full_end) {
            if (out) {
                memset(out, 0, sizeof(*out));
                out->full_start  = full_start;
                out->full_end    = full_end;
                out->label_start = i + 1;
                out->label_end   = rb;
                out->href_start  = rb + 2;
                out->href_end    = rp;
                /* Trim optional angle brackets around href */
                while (out->href_start < out->href_end &&
                       (s[out->href_start] == ' ' || s[out->href_start] == '\t')) out->href_start++;
                while (out->href_end > out->href_start &&
                       (s[out->href_end - 1] == ' ' || s[out->href_end - 1] == '\t')) out->href_end--;
                const char *id_p = NULL;
                size_t id_n = 0;
                if (mp_is_live_cell_link(s + out->href_start, out->href_end - out->href_start,
                                         &id_p, &id_n)) {
                    out->is_live_cell  = true;
                    out->live_id_start = (size_t)(id_p - s);
                    out->live_id_end   = out->live_id_start + id_n;
                }
            }
            return true;
        }
        i = rp;
    }
    return false;
}

/* ============================================================================
 * Core Text Mutation Engine
 * ============================================================================ */

static void adjust_offset_for_edit(size_t *off, size_t from, size_t to, size_t ins_len) {
    if (*off <= from) return;
    if (*off <= to) {
        *off = from + ins_len;
    } else {
        *off = *off - (to - from) + ins_len;
    }
}

static bool editor_apply_edit(MpEditorView *ed, size_t from, size_t to,
                              const char *ins, size_t ins_len,
                              size_t new_anchor, size_t new_caret,
                              bool record_undo, bool coalesce_typing,
                              bool check_live_cell_cb) {
    if (!ed) return false;
    if (from > ed->len) from = ed->len;
    if (to > ed->len) to = ed->len;
    if (to < from) { size_t tmp = from; from = to; to = tmp; }
    if (!ins) ins_len = 0;

    /* Check if this edit falls inside a live cell label so we can notify cbs.on_live_cell_edited */
    bool edited_live = false;
    char live_id[96];
    live_id[0] = '\0';
    if (check_live_cell_cb && ed->cbs.on_live_cell_edited) {
        MpLinkMatch lm;
        if (find_link_at_offset(ed, from, &lm) && lm.is_live_cell &&
            from >= lm.label_start && to <= lm.label_end) {
            size_t idn = lm.live_id_end - lm.live_id_start;
            if (idn < sizeof(live_id)) {
                memcpy(live_id, ed->text + lm.live_id_start, idn);
                live_id[idn] = '\0';
                edited_live = true;
            }
        }
    }

    size_t del_len = to - from;
    size_t new_len = ed->len - del_len + ins_len;
    if (!text_reserve(ed, new_len)) return false;

    if (record_undo) {
        DWORD now = GetTickCount();
        bool merged = false;
        if (coalesce_typing && !ed->undo_group_closed && ed->undo_count > 0) {
            MpUndoOp *top = &ed->undo_stack[ed->undo_count - 1];
            DWORD dt = now - top->tick_ms;
            if (top->coalesce_typing && dt <= MP_UNDO_COALESCE_MS) {
                /* Coalesce forward single-char insertion */
                if (del_len == 0 && ins_len > 0 && top->removed_len == 0 &&
                    from == top->pos + top->inserted_len) {
                    char *ni = (char *)realloc(top->inserted, top->inserted_len + ins_len + 1);
                    if (ni) {
                        memcpy(ni + top->inserted_len, ins, ins_len);
                        top->inserted_len += ins_len;
                        ni[top->inserted_len] = '\0';
                        top->inserted = ni;
                        top->after_anchor = new_anchor;
                        top->after_caret  = new_caret;
                        top->tick_ms      = now;
                        merged = true;
                    }
                }
            }
        }
        if (!merged) {
            MpUndoOp op;
            memset(&op, 0, sizeof(op));
            op.pos             = from;
            op.removed_len     = del_len;
            op.inserted_len    = ins_len;
            op.before_anchor   = ed->anchor;
            op.before_caret    = ed->caret;
            op.after_anchor    = new_anchor;
            op.after_caret     = new_caret;
            op.coalesce_typing = coalesce_typing;
            op.tick_ms         = now;
            if (del_len > 0) {
                op.removed = mp_strdup_n(ed->text + from, del_len);
                if (!op.removed) return false;
            }
            if (ins_len > 0) {
                op.inserted = mp_strdup_n(ins, ins_len);
                if (!op.inserted) { free(op.removed); return false; }
            }
            if (!undo_stack_push(&ed->undo_stack, &ed->undo_count, &ed->undo_cap, &op)) {
                undo_op_free(&op);
                return false;
            }
        }
        undo_stack_clear(&ed->redo_stack, &ed->redo_count);
        ed->undo_group_closed = !coalesce_typing;
    } else {
        ed->undo_group_closed = true;
    }

    /* Mutate buffer */
    if (del_len != ins_len) {
        memmove(ed->text + from + ins_len, ed->text + to, ed->len - to);
    }
    if (ins_len > 0) {
        memcpy(ed->text + from, ins, ins_len);
    }
    ed->len = new_len;
    ed->text[ed->len] = '\0';
    ed->edit_gen++;

    ed->anchor = clamp_size(new_anchor, ed->len);
    ed->caret  = clamp_size(new_caret, ed->len);
    ed->preferred_x = -1;
    ed->ghost_active = false;

    /* Adjust active find match ranges so highlights stay valid until shell refreshes */
    if (ed->find_count > 0) {
        for (size_t i = 0; i < ed->find_count; i++) {
            adjust_offset_for_edit(&ed->find_matches[i].start, from, to, ins_len);
            adjust_offset_for_edit(&ed->find_matches[i].end, from, to, ins_len);
        }
    }

    editor_rebuild_lines(ed);
    ed->blocks_dirty = true;
    ed->layout_dirty = true;

    if (edited_live && ed->cbs.on_live_cell_edited) {
        MpLinkMatch lm_after;
        if (find_link_at_offset(ed, from, &lm_after) && lm_after.is_live_cell) {
            char *new_label = mp_strdup_n(ed->text + lm_after.label_start,
                                          lm_after.label_end - lm_after.label_start);
            if (new_label) {
                ed->cbs.on_live_cell_edited(ed->cbs.user_data, live_id, new_label);
                free(new_label);
            }
        }
    }

    if (ed->cbs.on_change)    ed->cbs.on_change(ed->cbs.user_data);
    if (ed->cbs.on_selection) ed->cbs.on_selection(ed->cbs.user_data);

    editor_ensure_layout(ed);
    editor_ensure_caret_visible(ed, false);
    editor_invalidate(ed);
    return true;
}

/* ============================================================================
 * Fast Block Scanner for Formatted WYSIWYG Virtualization (O(N), 0 heap/block)
 * ============================================================================ */

static bool line_is_blank_s(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r') return false;
    }
    return true;
}

static bool scan_atx_heading(const char *s, size_t n, int *out_level, size_t *out_content_off) {
    size_t i = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    size_t h = 0;
    while (i + h < n && s[i + h] == '#') h++;
    if (h < 1 || h > 6) return false;
    size_t p = i + h;
    if (p >= n || (s[p] != ' ' && s[p] != '\t')) return false;
    while (p < n && (s[p] == ' ' || s[p] == '\t')) p++;
    if (out_level) *out_level = (int)h;
    if (out_content_off) *out_content_off = p;
    return true;
}

static bool scan_hr_line(const char *s, size_t n) {
    size_t i = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    if (i >= n) return false;
    char ch = s[i];
    if (ch != '-' && ch != '_' && ch != '*') return false;
    size_t cnt = 0;
    for (; i < n; i++) {
        if (s[i] == ch) cnt++;
        else if (s[i] != ' ' && s[i] != '\t') return false;
    }
    return cnt >= 3;
}

static COLORREF editor_blend_color(COLORREF fg, COLORREF bg, int alpha_pct) {
    int r = (GetRValue(fg) * alpha_pct + GetRValue(bg) * (100 - alpha_pct)) / 100;
    int g = (GetGValue(fg) * alpha_pct + GetGValue(bg) * (100 - alpha_pct)) / 100;
    int b = (GetBValue(fg) * alpha_pct + GetBValue(bg) * (100 - alpha_pct)) / 100;
    return RGB(r, g, b);
}

static COLORREF editor_quote_bar_color(const MpEditorView *ed) {
    return ed->pal.is_dark ? ed->pal.muted : ed->pal.line_strong;
}

static bool table_shows_ghosts(const MpEditorView *ed, size_t bi, const MpVisBlock *b) {
    if (!ed || !b || b->kind != MP_VBLK_TABLE) return false;
    if (!ed->focused) return false;
    if (ed->ghost_active && ed->ghost_block_idx == bi) return true;
    return (ed->caret >= b->src_start && ed->caret <= b->src_end);
}

static void editor_sync_table_ghost_layout(MpEditorView *ed) {
    if (!ed || ed->mode != MP_MODE_FORMATTED) return;
    if (ed->blocks_dirty) editor_rebuild_blocks(ed);
    bool has = false;
    size_t idx = 0;
    for (size_t i = 0; i < ed->block_count; i++) {
        if (table_shows_ghosts(ed, i, &ed->blocks[i])) {
            has = true;
            idx = i;
            break;
        }
    }
    if (has != ed->has_active_ghost_table || (has && idx != ed->active_ghost_table_idx)) {
        ed->has_active_ghost_table = has;
        ed->active_ghost_table_idx = idx;
        ed->layout_dirty = true;
        editor_ensure_layout(ed);
    }
}

static bool scan_quote_prefix(const char *s, size_t n, int *out_depth, size_t *out_after) {
    size_t p = 0;
    int qd = 0;
    while (p < n) {
        size_t sp = 0;
        while (p + sp < n && sp < 3 && s[p + sp] == ' ') sp++;
        if (p + sp < n && s[p + sp] == '>') {
            p += sp + 1;
            qd++;
            if (p < n && s[p] == ' ') p++;
        } else {
            break;
        }
    }
    if (out_depth) *out_depth = qd;
    if (out_after) *out_after = p;
    return qd > 0;
}

static bool scan_table_delim(const char *s, size_t n) {
    if (n == 0) return false;
    size_t i = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    if (i < n && s[i] == '|') { i++; while (i < n && s[i] == ' ') i++; }
    size_t cells = 0;
    while (i < n) {
        if (s[i] == ':') i++;
        size_t dashes = 0;
        while (i < n && s[i] == '-') { dashes++; i++; }
        if (dashes == 0) return false;
        if (i < n && s[i] == ':') i++;
        cells++;
        while (i < n && s[i] == ' ') i++;
        if (i == n) break;
        if (s[i] != '|') return false;
        i++;
        while (i < n && s[i] == ' ') i++;
        if (i == n) break;
    }
    return cells > 0;
}

static bool scan_list_item(const char *s, size_t n, MpListKind *kind, char *marker,
                           int *order_num, bool *checked, int *depth,
                           size_t *checkbox_rel, size_t *content_rel) {
    size_t i = 0;
    int d = 0;
    size_t sp = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) {
        if (s[i] == '\t') { d++; sp = 0; }
        else { sp++; if (sp == 2) { d++; sp = 0; } }
        i++;
    }
    if (i >= n) return false;
    if (s[i] == '-' || s[i] == '*' || s[i] == '+') {
        if (i + 1 >= n || (s[i + 1] != ' ' && s[i + 1] != '\t')) return false;
        size_t p = i + 2;
        if (p + 3 <= n && s[p] == '[' &&
            (s[p + 1] == ' ' || s[p + 1] == 'x' || s[p + 1] == 'X') &&
            s[p + 2] == ']' && (p + 3 == n || s[p + 3] == ' ' || s[p + 3] == '\t')) {
            *kind         = MP_LIST_TASK;
            *marker       = s[i];
            *order_num    = 0;
            *checked      = (s[p + 1] == 'x' || s[p + 1] == 'X');
            *depth        = d;
            *checkbox_rel = p + 1;
            *content_rel  = (p + 3 < n) ? (p + 4) : (p + 3);
            return true;
        }
        *kind         = MP_LIST_BULLET;
        *marker       = s[i];
        *order_num    = 0;
        *checked      = false;
        *depth        = d;
        *checkbox_rel = 0;
        *content_rel  = p;
        return true;
    }
    if (isdigit((unsigned char)s[i])) {
        size_t j = i;
        int num = 0;
        while (j < n && j - i < 9 && isdigit((unsigned char)s[j])) {
            num = num * 10 + (s[j] - '0');
            j++;
        }
        if (j < n && (s[j] == '.' || s[j] == ')') &&
            j + 1 < n && (s[j + 1] == ' ' || s[j + 1] == '\t')) {
            *kind         = MP_LIST_ORDERED;
            *marker       = s[j];
            *order_num    = num;
            *checked      = false;
            *depth        = d;
            *checkbox_rel = 0;
            *content_rel  = j + 2;
            return true;
        }
    }
    return false;
}

static bool scan_html_block_line(const char *s, size_t n) {
    size_t i = 0;
    while (i < n && i < 3 && s[i] == ' ') i++;
    if (i + 2 >= n || s[i] != '<') return false;
    if (i + 4 <= n && memcmp(s + i, "<!--", 4) == 0) return true;
    size_t p = i + 1;
    if (s[p] == '/') p++;
    size_t ts = p;
    while (p < n && isalnum((unsigned char)s[p])) p++;
    size_t tn = p - ts;
    if (tn == 0 || tn > 16) return false;
    static const char *const BTAGS[] = {
        "div", "table", "details", "summary", "section", "article", "header",
        "footer", "nav", "aside", "main", "figure", "blockquote", "pre",
        "ul", "ol", "li", "p", "hr", "h1", "h2", "h3", "h4", "h5", "h6",
        "form", "iframe", "script", "style", "thead", "tbody", "tr", "td", "th"
    };
    for (size_t k = 0; k < sizeof(BTAGS) / sizeof(BTAGS[0]); k++) {
        if (strlen(BTAGS[k]) == tn && mp_ascii_ncasecmp(s + ts, BTAGS[k], tn) == 0) {
            if (p == n || s[p] == '>' || s[p] == ' ' || s[p] == '\t' || s[p] == '/') return true;
        }
    }
    return false;
}

static MpVisBlock *push_vis_block(MpEditorView *ed, MpVisBlockKind kind) {
    if (ed->block_count == ed->block_cap) {
        size_t next = ed->block_cap ? (ed->block_cap * 2) : 64;
        MpVisBlock *p = (MpVisBlock *)realloc(ed->blocks, next * sizeof(MpVisBlock));
        if (!p) return NULL;
        ed->blocks = p;
        ed->block_cap = next;
    }
    MpVisBlock *b = &ed->blocks[ed->block_count++];
    memset(b, 0, sizeof(*b));
    b->kind = kind;
    return b;
}

static void editor_rebuild_blocks(MpEditorView *ed) {
    ed->block_count = 0;
    ed->blocks_dirty = false;
    if (ed->line_count == 0) return;

    const char *s = ed->text ? ed->text : "";
    int active_quote_depth = 0;
    size_t i = 0;
    while (i < ed->line_count) {
        size_t ls = ed->line_starts[i];
        size_t le = editor_line_end_lf(ed, i);
        const char *line = s + ls;
        size_t llen = le - ls;

        if (line_is_blank_s(line, llen)) {
            active_quote_depth = 0;
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_BLANK);
            if (!b) return;
            b->line_start = i;
            b->line_end   = i;
            b->src_start  = ls;
            b->src_end    = le;
            b->content_offset = ls;
            i++;
            continue;
        }

        /* 1. Fenced code block */
        MpFence fence;
        if (mp_is_fence_open(line, llen, &fence)) {
            size_t start_line = i;
            size_t p = 0;
            while (p < llen && line[p] == ' ') p++;
            p += fence.len;
            while (p < llen && (line[p] == ' ' || line[p] == '\t')) p++;
            size_t lang_end = llen;
            while (lang_end > p && (line[lang_end - 1] == ' ' || line[lang_end - 1] == '\t')) lang_end--;

            size_t body_start = (i + 1 < ed->line_count) ? ed->line_starts[i + 1] : ed->len;
            size_t body_end = body_start;
            i++;
            bool closed = false;
            while (i < ed->line_count) {
                size_t cls = ed->line_starts[i];
                size_t cle = editor_line_end_lf(ed, i);
                if (mp_is_fence_close(s + cls, cle - cls, fence)) {
                    body_end = (cls > body_start) ? (cls - 1) : body_start;
                    closed = true;
                    break;
                }
                body_end = cle;
                i++;
            }
            size_t end_line = closed ? i : (ed->line_count - 1);
            if (!closed && start_line == end_line) {
                /* Lone unclosed fence line (e.g. typing ``` or ```lang before pressing Enter):
                 * keep visible as a paragraph until Enter inserts the closing fence. */
                i = start_line;
            } else {
                active_quote_depth = 0;
                MpVisBlock *b = push_vis_block(ed, MP_VBLK_CODE);
                if (!b) return;
                b->line_start      = start_line;
                b->line_end        = end_line;
                b->src_start       = ls;
                b->src_end         = editor_line_end_lf(ed, end_line);
                b->fence_char      = fence.ch;
                b->fence_len       = fence.len;
                b->code_body_start = body_start;
                b->code_body_end   = (body_end >= body_start) ? body_end : body_start;
                size_t ln = lang_end - p;
                if (ln >= sizeof(b->code_lang)) ln = sizeof(b->code_lang) - 1;
                memcpy(b->code_lang, line + p, ln);
                b->code_lang[ln] = '\0';
                i = end_line + 1;
                continue;
            }
        }

        /* 2. ATX Heading */
        int hlevel = 0;
        size_t hrel = 0;
        if (scan_atx_heading(line, llen, &hlevel, &hrel)) {
            active_quote_depth = 0;
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_HEADING);
            if (!b) return;
            b->line_start     = i;
            b->line_end       = i;
            b->src_start      = ls;
            b->src_end        = le;
            b->heading_level  = hlevel;
            b->content_offset = ls + hrel;
            i++;
            continue;
        }

        /* 3. Horizontal rule */
        if (scan_hr_line(line, llen)) {
            active_quote_depth = 0;
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_HR);
            if (!b) return;
            b->line_start     = i;
            b->line_end       = i;
            b->src_start      = ls;
            b->src_end        = le;
            b->content_offset = ls;
            i++;
            continue;
        }

        /* 4. Markdown Table (standalone, explicitly quoted "> | ...", or lazy blockquote continuation) */
        if (i + 1 < ed->line_count) {
            int qd0 = 0, qd1 = 0;
            size_t qp0 = 0, qp1 = 0;
            scan_quote_prefix(line, llen, &qd0, &qp0);
            const char *tline = line + qp0;
            size_t tlen = llen - qp0;

            size_t nls = ed->line_starts[i + 1];
            size_t nle = editor_line_end_lf(ed, i + 1);
            const char *nraw = s + nls;
            size_t nraw_len = nle - nls;
            scan_quote_prefix(nraw, nraw_len, &qd1, &qp1);
            const char *nline = nraw + qp1;
            size_t nlen = nraw_len - qp1;

            bool quote_ok = (qd0 == qd1) || (qd0 > 0 && qd1 == 0);
            if (quote_ok &&
                memchr(nline, '-', nlen) != NULL &&
                (memchr(tline, '|', tlen) != NULL || memchr(nline, '|', nlen) != NULL) &&
                scan_table_delim(nline, nlen)) {
                size_t hcols = mp_md_count_table_cells(tline, tlen);
                size_t dcols = mp_md_count_table_cells(nline, nlen);
                if (hcols > 0 && hcols == dcols) {
                    int eff_qd = (qd0 > 0) ? qd0 : active_quote_depth;
                    size_t start_line = i;
                    size_t j = i + 2;
                    while (j < ed->line_count) {
                        size_t rls = ed->line_starts[j];
                        size_t rle = editor_line_end_lf(ed, j);
                        const char *rr = s + rls;
                        size_t rrn = rle - rls;
                        if (qd0 > 0) {
                            int rqd = 0;
                            size_t rqp = 0;
                            scan_quote_prefix(rr, rrn, &rqd, &rqp);
                            rr += rqp;
                            rrn -= rqp;
                        }
                        if (line_is_blank_s(rr, rrn)) break;
                        if (mp_is_fence_open(rr, rrn, NULL)) break;
                        if (scan_hr_line(rr, rrn)) break;
                        if (scan_atx_heading(rr, rrn, NULL, NULL)) break;
                        if (memchr(rr, '|', rrn) == NULL) break;
                        j++;
                    }
                    MpVisBlock *b = push_vis_block(ed, MP_VBLK_TABLE);
                    if (!b) return;
                    b->line_start  = start_line;
                    b->line_end    = j - 1;
                    b->src_start   = ls;
                    b->src_end     = editor_line_end_lf(ed, j - 1);
                    b->quote_depth = eff_qd;
                    b->table_cols  = hcols;
                    b->table_rows  = 1 + (j - (start_line + 2));
                    active_quote_depth = eff_qd;
                    i = j;
                    continue;
                }
            }
        }

        /* 5. Blockquote line */
        {
            int qd = 0;
            size_t qp = 0;
            if (scan_quote_prefix(line, llen, &qd, &qp)) {
                MpVisBlock *b = push_vis_block(ed, MP_VBLK_BLOCKQUOTE);
                if (!b) return;
                b->line_start     = i;
                b->line_end       = i;
                b->src_start      = ls;
                b->src_end        = le;
                b->quote_depth    = qd;
                b->content_offset = ls + qp;
                active_quote_depth = qd;
                i++;
                continue;
            }
        }

        /* 6. List item (bullet / ordered / task) */
        {
            MpListKind lk;
            char mk = '-';
            int onum = 0, depth = 0;
            bool checked = false;
            size_t cb_rel = 0, ct_rel = 0;
            if (scan_list_item(line, llen, &lk, &mk, &onum, &checked, &depth, &cb_rel, &ct_rel)) {
                active_quote_depth = 0;
                MpVisBlock *b = push_vis_block(ed, MP_VBLK_LIST_ITEM);
                if (!b) return;
                b->line_start      = i;
                b->line_end        = i;
                b->src_start       = ls;
                b->src_end         = le;
                b->list_kind       = lk;
                b->list_marker     = mk;
                b->order_num       = onum;
                b->task_checked    = checked;
                b->indent_depth    = depth;
                b->checkbox_offset = ls + cb_rel;
                b->content_offset  = ls + ct_rel;
                i++;
                continue;
            }
        }

        /* 7. 4-space indented code block (NOT tab-indented paragraphs!) */
        if (llen >= 4 && memcmp(line, "    ", 4) == 0) {
            active_quote_depth = 0;
            size_t start_line = i;
            size_t j = i + 1;
            while (j < ed->line_count) {
                size_t rls = ed->line_starts[j];
                size_t rle = editor_line_end_lf(ed, j);
                if (rle - rls >= 4 && memcmp(s + rls, "    ", 4) == 0) {
                    j++;
                } else {
                    break;
                }
            }
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_CODE);
            if (!b) return;
            b->line_start      = start_line;
            b->line_end        = j - 1;
            b->src_start       = ls;
            b->src_end         = editor_line_end_lf(ed, j - 1);
            b->fence_char      = '\0';
            b->fence_len       = 0;
            b->code_body_start = ls;
            b->code_body_end   = b->src_end;
            b->code_lang[0]    = '\0';
            i = j;
            continue;
        }

        /* 8. HTML block */
        if (scan_html_block_line(line, llen)) {
            active_quote_depth = 0;
            size_t start_line = i;
            size_t j = i + 1;
            if (llen >= 4 && memcmp(line, "<!--", 4) == 0 && strstr(line, "-->") == NULL) {
                while (j < ed->line_count) {
                    size_t rls = ed->line_starts[j];
                    size_t rle = editor_line_end_lf(ed, j);
                    const char *rl = s + rls;
                    bool has_end = false;
                    for (size_t k = 0; k + 3 <= rle - rls; k++) {
                        if (memcmp(rl + k, "-->", 3) == 0) { has_end = true; break; }
                    }
                    j++;
                    if (has_end) break;
                }
            } else {
                while (j < ed->line_count) {
                    size_t rls = ed->line_starts[j];
                    size_t rle = editor_line_end_lf(ed, j);
                    if (line_is_blank_s(s + rls, rle - rls)) break;
                    j++;
                }
            }
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_HTML);
            if (!b) return;
            b->line_start     = start_line;
            b->line_end       = j - 1;
            b->src_start      = ls;
            b->src_end        = editor_line_end_lf(ed, j - 1);
            b->content_offset = ls;
            i = j;
            continue;
        }

        /* 9. Paragraph line (or lazy blockquote continuation if immediately following a blockquote) */
        if (active_quote_depth > 0) {
            MpVisBlock *b = push_vis_block(ed, MP_VBLK_BLOCKQUOTE);
            if (!b) return;
            b->line_start     = i;
            b->line_end       = i;
            b->src_start      = ls;
            b->src_end        = le;
            b->quote_depth    = active_quote_depth;
            b->content_offset = ls;
            i++;
            continue;
        }

        MpVisBlock *b = push_vis_block(ed, MP_VBLK_PARAGRAPH);
        if (!b) return;
        b->line_start     = i;
        b->line_end       = i;
        b->src_start      = ls;
        b->src_end        = le;
        b->content_offset = ls;
        i++;
    }
}

/* ============================================================================
 * Zero-Alloc Source-Mapped Inline Span Parser (for Visible Lines ONLY!)
 * ============================================================================ */

static size_t parse_vis_inlines(const char *full_text, size_t base, size_t len,
                                uint32_t marks, MpVisRun *out, size_t cap, int depth) {
    size_t count = 0;
    if (len == 0 || cap == 0) return 0;
    if (depth > 8) {
        out[0].src_start = base;
        out[0].src_end   = base + len;
        out[0].raw_start = base;
        out[0].raw_end   = base + len;
        out[0].kind      = MP_SPAN_TEXT;
        out[0].marks     = marks;
        out[0].is_live_cell = false;
        out[0].uri_safe  = false;
        return 1;
    }

    const char *s = full_text + base;
    size_t plain_start = 0;
    size_t i = 0;

    #define FLUSH_PLAIN(end_idx) do { \
        if ((end_idx) > plain_start && count < cap) { \
            MpVisRun *r = &out[count++]; \
            memset(r, 0, sizeof(*r)); \
            r->src_start = base + plain_start; \
            r->src_end   = base + (end_idx); \
            r->raw_start = r->src_start; \
            r->raw_end   = r->src_end; \
            r->kind      = MP_SPAN_TEXT; \
            r->marks     = marks; \
        } \
    } while (0)

    while (i < len && count + 1 < cap) {
        char c = s[i];

        /* Escaped char */
        if (c == '\\' && i + 1 < len && strchr("\\`*_{}[]()#+-.!|<>~", s[i + 1]) != NULL) {
            FLUSH_PLAIN(i);
            if (count < cap) {
                MpVisRun *r = &out[count++];
                memset(r, 0, sizeof(*r));
                r->src_start = base + i + 1;
                r->src_end   = base + i + 2;
                r->raw_start = base + i;
                r->raw_end   = base + i + 2;
                r->kind      = MP_SPAN_TEXT;
                r->marks     = marks;
            }
            i += 2;
            plain_start = i;
            continue;
        }

        /* Inline code `...` */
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
                FLUSH_PLAIN(i);
                if (count < cap) {
                    MpVisRun *r = &out[count++];
                    memset(r, 0, sizeof(*r));
                    r->src_start = base + i + ticks;
                    r->src_end   = base + close;
                    r->raw_start = base + i;
                    r->raw_end   = base + close + ticks;
                    r->kind      = MP_SPAN_CODE;
                    r->marks     = marks | MP_MARK_CODE;
                }
                i = close + ticks;
                plain_start = i;
                continue;
            }
            i += ticks;
            continue;
        }

        /* Image ![alt](src) or Link [label](href) */
        if (c == '[' || (c == '!' && i + 1 < len && s[i + 1] == '[')) {
            bool is_img = (c == '!');
            size_t lb = is_img ? (i + 2) : (i + 1);
            size_t rb = lb;
            int nest = 0;
            bool ok_rb = false;
            while (rb < len) {
                if (s[rb] == '\\' && rb + 1 < len) { rb += 2; continue; }
                if (s[rb] == '[') nest++;
                else if (s[rb] == ']') {
                    if (nest == 0) { ok_rb = true; break; }
                    nest--;
                }
                rb++;
            }
            if (ok_rb && rb + 1 < len && s[rb + 1] == '(') {
                size_t rp = rb + 2;
                int pn = 0;
                bool ok_rp = false;
                while (rp < len) {
                    if (s[rp] == '\\' && rp + 1 < len) { rp += 2; continue; }
                    if (s[rp] == '(') pn++;
                    else if (s[rp] == ')') {
                        if (pn == 0) { ok_rp = true; break; }
                        pn--;
                    }
                    rp++;
                }
                if (ok_rp) {
                    FLUSH_PLAIN(i);
                    size_t href_s = base + rb + 2;
                    size_t href_e = base + rp;
                    while (href_s < href_e && full_text[href_s] == ' ') href_s++;
                    while (href_e > href_s && full_text[href_e - 1] == ' ') href_e--;
                    if (is_img) {
                        if (count < cap) {
                            MpVisRun *r = &out[count++];
                            memset(r, 0, sizeof(*r));
                            r->src_start  = base + lb;
                            r->src_end    = base + rb;
                            r->raw_start  = base + i;
                            r->raw_end    = base + rp + 1;
                            r->kind       = MP_SPAN_IMAGE;
                            r->marks      = marks;
                            r->href_start = href_s;
                            r->href_end   = href_e;
                            r->uri_safe   = mp_is_safe_image_uri(full_text + href_s, href_e - href_s);
                        }
                    } else {
                        bool uri_ok = mp_is_allowed_link_uri(full_text + href_s, href_e - href_s);
                        const char *idp = NULL;
                        size_t idn = 0;
                        bool is_live = mp_is_live_cell_link(full_text + href_s, href_e - href_s,
                                                            &idp, &idn);
                        if (is_live || rb == lb) {
                            if (count < cap) {
                                MpVisRun *r = &out[count++];
                                memset(r, 0, sizeof(*r));
                                r->src_start  = base + lb;
                                r->src_end    = base + rb;
                                r->raw_start  = base + i;
                                r->raw_end    = base + rp + 1;
                                r->kind       = MP_SPAN_LINK;
                                r->marks      = marks;
                                r->href_start = href_s;
                                r->href_end   = href_e;
                                r->uri_safe   = uri_ok;
                                if (is_live) {
                                    r->is_live_cell  = true;
                                    r->live_id_start = (size_t)(idp - full_text);
                                    r->live_id_end   = r->live_id_start + idn;
                                }
                            }
                        } else {
                            size_t before = count;
                            size_t added = parse_vis_inlines(full_text, base + lb, rb - lb,
                                                             marks, out + count, cap - count, depth + 1);
                            if (added == 0) {
                                if (count < cap) {
                                    MpVisRun *r = &out[count++];
                                    memset(r, 0, sizeof(*r));
                                    r->src_start  = base + lb;
                                    r->src_end    = base + rb;
                                    r->raw_start  = base + i;
                                    r->raw_end    = base + rp + 1;
                                    r->kind       = MP_SPAN_LINK;
                                    r->marks      = marks;
                                    r->href_start = href_s;
                                    r->href_end   = href_e;
                                    r->uri_safe   = uri_ok;
                                }
                            } else {
                                for (size_t k = 0; k < added; k++) {
                                    MpVisRun *r = &out[before + k];
                                    if (r->kind == MP_SPAN_TEXT) r->kind = MP_SPAN_LINK;
                                    r->href_start = href_s;
                                    r->href_end   = href_e;
                                    r->uri_safe   = uri_ok;
                                }
                                out[before].raw_start = base + i;
                                out[before + added - 1].raw_end = base + rp + 1;
                                count += added;
                            }
                        }
                    }
                    i = rp + 1;
                    plain_start = i;
                    continue;
                }
            }
        }

        /* <u>...</u> */
        if (c == '<' && i + 3 < len && mp_ascii_ncasecmp(s + i, "<u>", 3) == 0) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 4 <= len; j++) {
                if (mp_ascii_ncasecmp(s + j, "</u>", 4) == 0) { close = j; break; }
            }
            if (close != (size_t)-1) {
                FLUSH_PLAIN(i);
                size_t before = count;
                size_t added = parse_vis_inlines(full_text, base + i + 3, close - (i + 3),
                                                 marks | MP_MARK_UNDERLINE, out + count, cap - count, depth + 1);
                if (added > 0) {
                    out[before].raw_start = base + i;
                    out[before + added - 1].raw_end = base + close + 4;
                    count += added;
                } else if (count < cap) {
                    MpVisRun *r = &out[count++];
                    memset(r, 0, sizeof(*r));
                    r->src_start = base + i + 3;
                    r->src_end   = base + i + 3;
                    r->raw_start = base + i;
                    r->raw_end   = base + close + 4;
                    r->kind      = MP_SPAN_TEXT;
                    r->marks     = marks | MP_MARK_UNDERLINE;
                }
                i = close + 4;
                plain_start = i;
                continue;
            }
        }

        /* ~~strike~~ */
        if (c == '~' && i + 1 < len && s[i + 1] == '~') {
            size_t close = (size_t)-1;
            for (size_t j = i + 2; j + 1 < len; j++) {
                if (s[j] == '~' && s[j + 1] == '~') { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 2) {
                FLUSH_PLAIN(i);
                size_t before = count;
                size_t added = parse_vis_inlines(full_text, base + i + 2, close - (i + 2),
                                                 marks | MP_MARK_STRIKE, out + count, cap - count, depth + 1);
                if (added > 0) {
                    out[before].raw_start = base + i;
                    out[before + added - 1].raw_end = base + close + 2;
                    count += added;
                }
                i = close + 2;
                plain_start = i;
                continue;
            }
        }

        /* ***bold+italic*** */
        if ((c == '*' || c == '_') && i + 2 < len && s[i + 1] == c && s[i + 2] == c) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 2 < len; j++) {
                if (s[j] == c && s[j + 1] == c && s[j + 2] == c) { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 3) {
                FLUSH_PLAIN(i);
                size_t before = count;
                size_t added = parse_vis_inlines(full_text, base + i + 3, close - (i + 3),
                                                 marks | MP_MARK_BOLD | MP_MARK_ITALIC,
                                                 out + count, cap - count, depth + 1);
                if (added > 0) {
                    out[before].raw_start = base + i;
                    out[before + added - 1].raw_end = base + close + 3;
                    count += added;
                }
                i = close + 3;
                plain_start = i;
                continue;
            }
        }

        /* **bold** or __bold__ */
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
                    FLUSH_PLAIN(i);
                    size_t before = count;
                    size_t added = parse_vis_inlines(full_text, base + i + 2, close - (i + 2),
                                                     marks | MP_MARK_BOLD,
                                                     out + count, cap - count, depth + 1);
                    if (added > 0) {
                        out[before].raw_start = base + i;
                        out[before + added - 1].raw_end = base + close + 2;
                        count += added;
                    }
                    i = close + 2;
                    plain_start = i;
                    continue;
                }
            }
        }

        /* *italic* or _italic_ */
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
                    FLUSH_PLAIN(i);
                    size_t before = count;
                    size_t added = parse_vis_inlines(full_text, base + i + 1, close - (i + 1),
                                                     marks | MP_MARK_ITALIC,
                                                     out + count, cap - count, depth + 1);
                    if (added > 0) {
                        out[before].raw_start = base + i;
                        out[before + added - 1].raw_end = base + close + 1;
                        count += added;
                    }
                    i = close + 1;
                    plain_start = i;
                    continue;
                }
            }
        }

        i++;
    }

    FLUSH_PLAIN(len);
    #undef FLUSH_PLAIN
    return count;
}

/* ============================================================================
 * Uniscribe (usp10.dll) Shaping, Measuring, Painting & Hit-Testing
 * (100% deterministic ScriptStringFree — ZERO GDI or Uniscribe leaks!)
 * ============================================================================ */

static int measure_font_height(HDC hdc, HFONT font, int *out_ave_w) {
    HGDIOBJ old = SelectObject(hdc, font);
    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, old);
    if (out_ave_w) *out_ave_w = (tm.tmAveCharWidth > 0) ? tm.tmAveCharWidth : 8;
    int h = tm.tmHeight + tm.tmExternalLeading;
    return (h > 4) ? h : 16;
}

/* Shapes UTF-8 text with Uniscribe (SSA_GLYPHS | SSA_FALLBACK | SSA_TAB) and
 * paints it at (x, y) clipped to clip_rc. Returns pixel advance width. */
static int usp_draw_utf8(HDC hdc, HFONT font, int x, int y, const RECT *clip_rc,
                         COLORREF color, const char *utf8, size_t len, int tab_px,
                         int *out_width) {
    if (out_width) *out_width = 0;
    if (!utf8 || len == 0) return 0;

    size_t wlen = 0;
    uint16_t *wbuf = mp_utf8_to_utf16(utf8, len, &wlen);
    if (!wbuf || wlen == 0) { free(wbuf); return 0; }
    /* Cap single Uniscribe call to prevent pathological 1 MB single-line slowdowns,
     * never splitting a UTF-16 surrogate pair at the clamp boundary. */
    if (wlen > 4096) {
        wlen = 4096;
        if (wbuf[wlen - 1] >= 0xD800 && wbuf[wlen - 1] <= 0xDBFF) wlen--;
    }

    HGDIOBJ old_font = SelectObject(hdc, font);
    int old_bk = SetBkMode(hdc, TRANSPARENT);
    COLORREF old_col = SetTextColor(hdc, color);

    int width = 0;
    SCRIPT_STRING_ANALYSIS ssa = NULL;
    SCRIPT_TABDEF tabdef;
    int tab_stop = (tab_px > 0) ? tab_px : 32;
    tabdef.cTabStops  = 1;
    tabdef.iScale     = 4;
    tabdef.pTabStops  = &tab_stop;
    tabdef.iTabOrigin = 0;

    int glyph_cap = (int)((wlen * 3) / 2 + 16);
    HRESULT hr = ScriptStringAnalyse(
        hdc, wbuf, (int)wlen, glyph_cap, -1,
        SSA_GLYPHS | SSA_FALLBACK | SSA_TAB,
        0, NULL, NULL, NULL, &tabdef, NULL, &ssa);

    if (SUCCEEDED(hr) && ssa) {
        const SIZE *sz = ScriptString_pSize(ssa);
        if (sz) width = sz->cx;
        ScriptStringOut(ssa, x, y, ETO_CLIPPED, clip_rc, 0, 0, FALSE);
        ScriptStringFree(&ssa);
    } else {
        /* Clean GDI fallback if Uniscribe declines */
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(hdc, (const wchar_t *)wbuf, (int)wlen, &sz);
        width = sz.cx;
        ExtTextOutW(hdc, x, y, ETO_CLIPPED, clip_rc, (const wchar_t *)wbuf, (UINT)wlen, NULL);
    }

    SetTextColor(hdc, old_col);
    SetBkMode(hdc, old_bk);
    SelectObject(hdc, old_font);
    free(wbuf);
    if (out_width) *out_width = width;
    return width;
}

static int usp_measure_utf8_width(HDC hdc, HFONT font, const char *utf8, size_t len, int tab_px) {
    if (!utf8 || len == 0) return 0;
    size_t wlen = 0;
    uint16_t *wbuf = mp_utf8_to_utf16(utf8, len, &wlen);
    if (!wbuf || wlen == 0) { free(wbuf); return 0; }
    if (wlen > 4096) {
        wlen = 4096;
        if (wbuf[wlen - 1] >= 0xD800 && wbuf[wlen - 1] <= 0xDBFF) wlen--;
    }

    HGDIOBJ old_font = SelectObject(hdc, font);
    int width = 0;
    SCRIPT_STRING_ANALYSIS ssa = NULL;
    SCRIPT_TABDEF tabdef;
    int tab_stop = (tab_px > 0) ? tab_px : 32;
    tabdef.cTabStops  = 1;
    tabdef.iScale     = 4;
    tabdef.pTabStops  = &tab_stop;
    tabdef.iTabOrigin = 0;

    HRESULT hr = ScriptStringAnalyse(
        hdc, wbuf, (int)wlen, (int)((wlen * 3) / 2 + 16), -1,
        SSA_GLYPHS | SSA_FALLBACK | SSA_TAB,
        0, NULL, NULL, NULL, &tabdef, NULL, &ssa);
    if (SUCCEEDED(hr) && ssa) {
        const SIZE *sz = ScriptString_pSize(ssa);
        if (sz) width = sz->cx;
        ScriptStringFree(&ssa);
    } else {
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(hdc, (const wchar_t *)wbuf, (int)wlen, &sz);
        width = sz.cx;
    }
    SelectObject(hdc, old_font);
    free(wbuf);
    return width;
}

/* Maps a UTF-8 byte offset inside utf8[0..len] -> pixel X relative to run origin. */
static int usp_byte_to_x(HDC hdc, HFONT font, const char *utf8, size_t len,
                         size_t byte_off, int tab_px) {
    if (!utf8 || len == 0 || byte_off == 0) return 0;
    if (byte_off > len) byte_off = len;
    size_t wlen = 0;
    uint16_t *wbuf = mp_utf8_to_utf16(utf8, len, &wlen);
    if (!wbuf || wlen == 0) { free(wbuf); return 0; }
    if (wlen > 4096) {
        wlen = 4096;
        if (wbuf[wlen - 1] >= 0xD800 && wbuf[wlen - 1] <= 0xDBFF) wlen--;
    }
    size_t u16_pos = utf8_to_utf16_idx(utf8, len, byte_off);
    if (u16_pos > wlen) u16_pos = wlen;

    HGDIOBJ old_font = SelectObject(hdc, font);
    int x = 0;
    SCRIPT_STRING_ANALYSIS ssa = NULL;
    SCRIPT_TABDEF tabdef;
    int tab_stop = (tab_px > 0) ? tab_px : 32;
    tabdef.cTabStops  = 1;
    tabdef.iScale     = 4;
    tabdef.pTabStops  = &tab_stop;
    tabdef.iTabOrigin = 0;

    HRESULT hr = ScriptStringAnalyse(
        hdc, wbuf, (int)wlen, (int)((wlen * 3) / 2 + 16), -1,
        SSA_GLYPHS | SSA_FALLBACK | SSA_TAB,
        0, NULL, NULL, NULL, &tabdef, NULL, &ssa);
    if (SUCCEEDED(hr) && ssa) {
        if (u16_pos == wlen) {
            const SIZE *sz = ScriptString_pSize(ssa);
            if (sz) x = sz->cx;
        } else {
            ScriptStringCPtoX(ssa, (int)u16_pos, FALSE, &x);
        }
        ScriptStringFree(&ssa);
    } else {
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(hdc, (const wchar_t *)wbuf, (int)u16_pos, &sz);
        x = sz.cx;
    }
    SelectObject(hdc, old_font);
    free(wbuf);
    return x;
}

/* Maps a pixel X relative to run origin -> UTF-8 byte offset inside utf8[0..len]. */
static size_t usp_x_to_byte(HDC hdc, HFONT font, const char *utf8, size_t len,
                            int rel_x, int tab_px) {
    if (!utf8 || len == 0 || rel_x <= 0) return 0;
    size_t wlen = 0;
    uint16_t *wbuf = mp_utf8_to_utf16(utf8, len, &wlen);
    if (!wbuf || wlen == 0) { free(wbuf); return 0; }
    if (wlen > 4096) {
        wlen = 4096;
        if (wbuf[wlen - 1] >= 0xD800 && wbuf[wlen - 1] <= 0xDBFF) wlen--;
    }

    HGDIOBJ old_font = SelectObject(hdc, font);
    size_t u16_idx = 0;
    SCRIPT_STRING_ANALYSIS ssa = NULL;
    SCRIPT_TABDEF tabdef;
    int tab_stop = (tab_px > 0) ? tab_px : 32;
    tabdef.cTabStops  = 1;
    tabdef.iScale     = 4;
    tabdef.pTabStops  = &tab_stop;
    tabdef.iTabOrigin = 0;

    HRESULT hr = ScriptStringAnalyse(
        hdc, wbuf, (int)wlen, (int)((wlen * 3) / 2 + 16), -1,
        SSA_GLYPHS | SSA_FALLBACK | SSA_TAB,
        0, NULL, NULL, NULL, &tabdef, NULL, &ssa);
    if (SUCCEEDED(hr) && ssa) {
        int cp = 0, trailing = 0;
        if (SUCCEEDED(ScriptStringXtoCP(ssa, rel_x, &cp, &trailing))) {
            int idx = cp + trailing;
            if (idx < 0) idx = 0;
            if ((size_t)idx > wlen) idx = (int)wlen;
            u16_idx = (size_t)idx;
        }
        ScriptStringFree(&ssa);
    } else {
        /* Binary search fallback */
        size_t lo = 0, hi = wlen;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            SIZE sz = { 0, 0 };
            GetTextExtentPoint32W(hdc, (const wchar_t *)wbuf, (int)mid, &sz);
            if (sz.cx < rel_x) lo = mid + 1;
            else hi = mid;
        }
        u16_idx = lo;
    }
    SelectObject(hdc, old_font);
    free(wbuf);
    return utf16_idx_to_utf8(utf8, len, u16_idx);
}

/* ============================================================================
 * Metrics & Virtualized Document Layout
 * ============================================================================ */

static void editor_refresh_metrics(MpEditorView *ed) {
    if (!ed->fonts) return;
    HDC hdc = GetDC(ed->hwnd);
    if (!hdc) return;
    ed->raw_line_h  = measure_font_height(hdc, ed->fonts->code, &ed->raw_char_w) + mp_os_scale(4, ed->dpi);
    ed->body_line_h = measure_font_height(hdc, ed->fonts->body, NULL) + mp_os_scale(4, ed->dpi);
    ed->h_line_h[0] = measure_font_height(hdc, ed->fonts->h1, NULL);
    ed->h_line_h[1] = measure_font_height(hdc, ed->fonts->h2, NULL);
    ed->h_line_h[2] = measure_font_height(hdc, ed->fonts->h3, NULL);
    ed->h_line_h[3] = measure_font_height(hdc, ed->fonts->h4, NULL);
    if (ed->raw_line_h < 14) ed->raw_line_h = 14;
    if (ed->body_line_h < 16) ed->body_line_h = 16;
    if (ed->raw_char_w < 5) ed->raw_char_w = 8;

    HGDIOBJ old_f = SelectObject(hdc, ed->fonts->body);
    SIZE sp_sz = { 0, 0 };
    GetTextExtentPoint32W(hdc, L" ", 1, &sp_sz);
    SelectObject(hdc, old_f);
    ed->body_space_w = (sp_sz.cx > 0) ? sp_sz.cx : 4;
    ReleaseDC(ed->hwnd, hdc);
}

static int editor_pad_x(const MpEditorView *ed) {
    if (ed->mode == MP_MODE_RAW) {
        return mp_os_scale(30, ed->dpi);
    }
    if (ed->client_w > 0 && ed->client_w <= mp_os_scale(800, ed->dpi)) {
        return mp_os_scale(22, ed->dpi);
    }
    return mp_os_scale(38, ed->dpi);
}

static int editor_pad_y(const MpEditorView *ed) {
    if (ed->mode == MP_MODE_RAW) {
        return mp_os_scale(24, ed->dpi);
    }
    if (ed->client_w > 0 && ed->client_w <= mp_os_scale(800, ed->dpi)) {
        return mp_os_scale(20, ed->dpi);
    }
    return mp_os_scale(22, ed->dpi);
}

static int heading_single_line_h(const MpEditorView *ed, int level) {
    int idx = (level >= 1 && level <= 3) ? (level - 1) : 3;
    int hh = ed->h_line_h[idx];
    if (hh > 4) return hh + mp_os_scale(2, ed->dpi);
    int bh = ed->body_line_h;
    if (level == 1) return (bh * 18) / 10;
    if (level == 2) return (bh * 14) / 10;
    if (level == 3) return (bh * 12) / 10;
    return bh;
}

static void block_vertical_margins(const MpEditorView *ed, size_t bi, int *out_top, int *out_bot) {
    int top_m = 0;
    int bot_m = 0;
    const MpVisBlock *b    = (bi < ed->block_count) ? &ed->blocks[bi] : NULL;
    const MpVisBlock *prev = (bi > 0 && bi < ed->block_count) ? &ed->blocks[bi - 1] : NULL;
    const MpVisBlock *next = (bi + 1 < ed->block_count) ? &ed->blocks[bi + 1] : NULL;
    if (!b) {
        if (out_top) *out_top = 0;
        if (out_bot) *out_bot = 0;
        return;
    }

    switch (b->kind) {
        case MP_VBLK_HEADING:
            if (bi > 0) {
                if (b->heading_level == 1)      top_m = mp_os_scale(14, ed->dpi);
                else if (b->heading_level == 2) top_m = mp_os_scale(14, ed->dpi);
                else if (b->heading_level == 3) top_m = mp_os_scale(10, ed->dpi);
                else                            top_m = mp_os_scale(11, ed->dpi);
            }
            if (b->heading_level == 1)      bot_m = mp_os_scale(10, ed->dpi);
            else if (b->heading_level == 2) bot_m = mp_os_scale(8, ed->dpi);
            else if (b->heading_level == 3) bot_m = mp_os_scale(6, ed->dpi);
            else                            bot_m = mp_os_scale(9, ed->dpi);
            break;

        case MP_VBLK_PARAGRAPH:
            if (prev) {
                if (prev->kind == MP_VBLK_HEADING) top_m = mp_os_scale(8, ed->dpi);
                else if (prev->kind == MP_VBLK_LIST_ITEM || prev->kind == MP_VBLK_BLOCKQUOTE ||
                         prev->kind == MP_VBLK_TABLE) {
                    top_m = mp_os_scale(8, ed->dpi);
                }
            }
            bot_m = mp_os_scale(6, ed->dpi);
            break;

        case MP_VBLK_LIST_ITEM:
            if (prev) {
                if (prev->kind != MP_VBLK_LIST_ITEM) {
                    top_m = mp_os_scale(4, ed->dpi);
                } else if (prev->list_kind != b->list_kind) {
                    top_m = mp_os_scale(10, ed->dpi);
                } else if (prev->indent_depth != b->indent_depth) {
                    top_m = mp_os_scale(4, ed->dpi);
                }
            }
            bot_m = mp_os_scale(2, ed->dpi);
            break;

        case MP_VBLK_BLOCKQUOTE:
            if (prev && prev->quote_depth == 0) {
                top_m = mp_os_scale(10, ed->dpi);
            }
            if (next && next->quote_depth > 0) {
                bot_m = (next->kind == MP_VBLK_TABLE) ? mp_os_scale(8, ed->dpi) : mp_os_scale(2, ed->dpi);
            } else {
                bot_m = mp_os_scale(8, ed->dpi);
            }
            break;

        case MP_VBLK_TABLE:
            top_m = (bi == 0) ? mp_os_scale(4, ed->dpi) : mp_os_scale(8, ed->dpi);
            bot_m = mp_os_scale(10, ed->dpi);
            break;

        default:
            break;
    }

    if (out_top) *out_top = top_m;
    if (out_bot) *out_bot = bot_m;
}

static int estimate_block_height(const MpEditorView *ed, size_t bi, const MpVisBlock *b) {
    int bh = ed->body_line_h;
    int ch = ed->raw_line_h;
    int top_m = 0, bot_m = 0;
    block_vertical_margins(ed, bi, &top_m, &bot_m);

    switch (b->kind) {
        case MP_VBLK_BLANK:
            return bh / 2;
        case MP_VBLK_HEADING: {
            int hh = heading_single_line_h(ed, b->heading_level);
            int base_cw = (ed->raw_char_w > 0 ? ed->raw_char_w : 8);
            int cw = (b->heading_level == 1) ? ((base_cw * 19) / 10)
                   : (b->heading_level == 2) ? ((base_cw * 14) / 10)
                   : (b->heading_level == 3) ? ((base_cw * 12) / 10) : base_cw;
            if (cw < 6) cw = 6;
            int avail = ed->client_w - editor_pad_x(ed) * 2;
            if (avail < 80) avail = 80;
            int cpl = avail / cw;
            if (cpl < 6) cpl = 6;
            size_t clen = (b->src_end > b->content_offset) ? (b->src_end - b->content_offset) : 0;
            size_t wlines = (clen == 0) ? 1 : ((clen + (size_t)cpl - 1) / (size_t)cpl);
            if (wlines > 16) wlines = 16;
            return top_m + (int)wlines * hh + bot_m;
        }
        case MP_VBLK_HR:
            return mp_os_scale(22, ed->dpi);
        case MP_VBLK_CODE: {
            size_t body_lines = 1;
            if (b->fence_char != '\0') {
                if (b->line_end > b->line_start + 1) body_lines = b->line_end - b->line_start - 1;
            } else {
                body_lines = b->line_end - b->line_start + 1;
            }
            int pad_y = mp_os_scale(15, ed->dpi);
            return pad_y * 2 + (int)body_lines * ch + mp_os_scale(8, ed->dpi);
        }
        case MP_VBLK_TABLE: {
            int row_h = bh + mp_os_scale(10, ed->dpi);
            size_t extra_rows = table_shows_ghosts(ed, bi, b) ? 1u : 0u;
            return top_m + (int)(b->table_rows + extra_rows) * row_h + 1 + bot_m;
        }
        case MP_VBLK_HTML: {
            size_t lines = b->line_end - b->line_start + 1;
            return mp_os_scale(22, ed->dpi) + (int)lines * ch + mp_os_scale(12, ed->dpi);
        }
        case MP_VBLK_BLOCKQUOTE:
        case MP_VBLK_LIST_ITEM:
        case MP_VBLK_PARAGRAPH:
        default: {
            /* Approximate wrapped lines for long paragraphs using fast byte heuristic */
            int avail = ed->client_w - editor_pad_x(ed) * 2;
            if (avail < 120) avail = 120;
            int chars_per_line = avail / (ed->raw_char_w > 0 ? ed->raw_char_w : 8);
            if (chars_per_line < 16) chars_per_line = 16;
            size_t clen = (b->src_end > b->content_offset) ? (b->src_end - b->content_offset) : 0;
            size_t wrap_lines = (clen == 0) ? 1 : ((clen + (size_t)chars_per_line - 1) / (size_t)chars_per_line);
            if (wrap_lines > 64) wrap_lines = 64;
            return top_m + (int)wrap_lines * bh + bot_m;
        }
    }
}

/* Advances one wrapped visual segment of a monospace Raw line (respecting 4-col \t). */
static size_t raw_wrap_next_chunk(const char *s, size_t start, size_t end, int max_cols) {
    if (max_cols < 8) max_cols = 8;
    size_t p = start;
    int col = 0;
    size_t last_break = start;
    while (p < end) {
        size_t before = p;
        uint32_t cp = mp_utf8_next(s, end, &p);
        int adv = (cp == '\t') ? (4 - (col % 4)) : 1;
        if (col + adv > max_cols && before > start) {
            return (last_break > start) ? last_break : before;
        }
        col += adv;
        if (cp == ' ' || cp == '\t') last_break = p;
    }
    return end;
}

static int raw_count_wrap_rows(const char *s, size_t ls, size_t le, int max_cols) {
    if (le <= ls) return 1;
    size_t n = le - ls;
    if (max_cols < 8) max_cols = 8;
    /* Fast path: bytes <= max_cols with no tab always fits on 1 visual row (UTF-8 chars <= bytes) */
    if (n <= (size_t)max_cols && memchr(s + ls, '\t', n) == NULL) return 1;
    int rows = 0;
    size_t p = ls;
    while (p < le) {
        size_t next = raw_wrap_next_chunk(s, p, le, max_cols);
        if (next <= p) break;
        p = next;
        rows++;
    }
    return rows > 0 ? rows : 1;
}

static void editor_ensure_layout(MpEditorView *ed) {
    if (!ed->layout_dirty && !ed->blocks_dirty) return;
    if (ed->raw_line_h <= 0) editor_refresh_metrics(ed);

    int py = editor_pad_y(ed);
    int bottom_pad = (ed->client_h > 0) ? ((ed->client_h * 48) / 100) : py;
    if (bottom_pad < py) bottom_pad = py;
    if (ed->mode == MP_MODE_RAW) {
        size_t lines = ed->line_count ? ed->line_count : 1;
        if (ed->word_wrap) {
            int avail = ed->client_w - editor_pad_x(ed) * 2;
            if (avail < ed->raw_char_w * 16) avail = ed->raw_char_w * 16;
            ed->raw_wrap_cols = avail / (ed->raw_char_w > 0 ? ed->raw_char_w : 8);
            if (ed->raw_wrap_cols < 16) ed->raw_wrap_cols = 16;

            if (lines + 1 > ed->raw_wrap_cap) {
                size_t ncap = lines + 64;
                int *arr = (int *)realloc(ed->raw_wrap_y, ncap * sizeof(int));
                if (arr) { ed->raw_wrap_y = arr; ed->raw_wrap_cap = ncap; }
            }
            if (ed->raw_wrap_y && ed->raw_wrap_cap >= lines + 1) {
                int y = py;
                for (size_t i = 0; i < ed->line_count; i++) {
                    ed->raw_wrap_y[i] = y;
                    int r = raw_count_wrap_rows(ed->text, ed->line_starts[i],
                                                editor_line_end_lf(ed, i), ed->raw_wrap_cols);
                    int dh = r * ed->raw_line_h;
                    if (y > INT_MAX / 2 - dh) { y = INT_MAX / 2; }
                    else y += dh;
                }
                ed->raw_wrap_y[ed->line_count] = y;
                ed->total_h = (y > INT_MAX / 2 - bottom_pad) ? (INT_MAX / 2) : (y + bottom_pad);
            } else {
                uint64_t h64 = (uint64_t)py + (uint64_t)bottom_pad + (uint64_t)lines * (uint64_t)ed->raw_line_h;
                ed->total_h = (h64 > (uint64_t)(INT_MAX / 2)) ? (INT_MAX / 2) : (int)h64;
            }
            ed->max_line_w = ed->client_w;
        } else {
            uint64_t h64 = (uint64_t)py + (uint64_t)bottom_pad + (uint64_t)lines * (uint64_t)ed->raw_line_h;
            ed->total_h = (h64 > (uint64_t)(INT_MAX / 2)) ? (INT_MAX / 2) : (int)h64;
            size_t max_chars = 0;
            size_t sample = ed->line_count < 2000 ? ed->line_count : 2000;
            for (size_t i = 0; i < sample; i++) {
                size_t l = editor_line_end_lf(ed, i) - ed->line_starts[i];
                if (l > max_chars) max_chars = l;
            }
            ed->max_line_w = (int)max_chars * ed->raw_char_w + editor_pad_x(ed) * 2 + mp_os_scale(64, ed->dpi);
        }
    } else {
        if (ed->blocks_dirty) editor_rebuild_blocks(ed);
        ed->has_active_ghost_table = false;
        int y = py;
        for (size_t i = 0; i < ed->block_count; i++) {
            if (table_shows_ghosts(ed, i, &ed->blocks[i])) {
                ed->has_active_ghost_table = true;
                ed->active_ghost_table_idx = i;
            }
            ed->blocks[i].y_top = y;
            int bh = estimate_block_height(ed, i, &ed->blocks[i]);
            ed->blocks[i].height = bh;
            if (y > INT_MAX / 2 - bh) { y = INT_MAX / 2; break; }
            y += bh;
        }
        ed->total_h = (y > INT_MAX / 2 - bottom_pad) ? (INT_MAX / 2) : (y + bottom_pad);
        ed->max_line_w = ed->client_w;
    }

    ed->layout_dirty = false;
    int max_sy = (ed->total_h > ed->client_h) ? (ed->total_h - ed->client_h) : 0;
    if (ed->scroll_y > max_sy) ed->scroll_y = max_sy;
    if (ed->scroll_y < 0) ed->scroll_y = 0;
    int max_sx = (!ed->word_wrap && ed->mode == MP_MODE_RAW && ed->max_line_w > ed->client_w)
                 ? (ed->max_line_w - ed->client_w) : 0;
    if (ed->scroll_x > max_sx) ed->scroll_x = max_sx;
    if (ed->scroll_x < 0) ed->scroll_x = 0;
    editor_update_scrollbars(ed);
}

static void editor_update_scrollbars(MpEditorView *ed) {
    if (!ed->hwnd || !IsWindow(ed->hwnd)) return;

    SCROLLINFO si;
    memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin   = 0;
    si.nMax   = (ed->total_h > 0) ? (ed->total_h - 1) : 0;
    si.nPage  = (ed->client_h > 0) ? (UINT)ed->client_h : 1u;
    si.nPos   = ed->scroll_y;
    SetScrollInfo(ed->hwnd, SB_VERT, &si, TRUE);

    bool show_h = (ed->mode == MP_MODE_RAW && !ed->word_wrap && ed->max_line_w > ed->client_w);
    memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin   = 0;
    si.nMax   = show_h ? (ed->max_line_w - 1) : 0;
    si.nPage  = (ed->client_w > 0) ? (UINT)ed->client_w : 1u;
    si.nPos   = show_h ? ed->scroll_x : 0;
    SetScrollInfo(ed->hwnd, SB_HORZ, &si, TRUE);
}

static size_t editor_block_of_line(const MpEditorView *ed, size_t line_idx) {
    if (ed->block_count == 0) return 0;
    size_t lo = 0, hi = ed->block_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ed->blocks[mid].line_start <= line_idx) lo = mid;
        else hi = mid;
    }
    return lo;
}

static int editor_y_of_line(const MpEditorView *ed, size_t line_idx) {
    if (ed->mode == MP_MODE_RAW) {
        if (ed->word_wrap && ed->raw_wrap_y && line_idx < ed->line_count) {
            return ed->raw_wrap_y[line_idx];
        }
        return editor_pad_y(ed) + (int)line_idx * ed->raw_line_h;
    }
    if (ed->block_count == 0) return editor_pad_y(ed);
    size_t bi = editor_block_of_line(ed, line_idx);
    const MpVisBlock *b = &ed->blocks[bi];
    if (b->kind == MP_VBLK_CODE) {
        size_t rel = (b->fence_char != '\0' && line_idx > b->line_start)
                     ? (line_idx - b->line_start - 1)
                     : (line_idx - b->line_start);
        return b->y_top + mp_os_scale(4, ed->dpi) + mp_os_scale(15, ed->dpi) + (int)rel * ed->raw_line_h;
    }
    return b->y_top;
}

static size_t editor_top_visible_line(const MpEditorView *ed) {
    int py = editor_pad_y(ed);
    if (ed->mode == MP_MODE_RAW) {
        if (ed->word_wrap && ed->raw_wrap_y && ed->line_count > 0) {
            size_t lo = 0, hi = ed->line_count;
            while (lo + 1 < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (ed->raw_wrap_y[mid] <= ed->scroll_y) lo = mid;
                else hi = mid;
            }
            return lo;
        }
        int dy = ed->scroll_y - py;
        if (dy <= 0 || ed->raw_line_h <= 0) return 0;
        size_t l = (size_t)(dy / ed->raw_line_h);
        return (l < ed->line_count) ? l : (ed->line_count ? ed->line_count - 1 : 0);
    }
    if (ed->block_count == 0) return 0;
    size_t lo = 0, hi = ed->block_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ed->blocks[mid].y_top <= ed->scroll_y) lo = mid;
        else hi = mid;
    }
    return ed->blocks[lo].line_start;
}

static void editor_ensure_caret_visible(MpEditorView *ed, bool center) {
    if (ed->client_h <= 0) return;
    editor_ensure_layout(ed);
    size_t line = editor_line_of_offset(ed, ed->caret);
    int y = editor_y_of_line(ed, line);
    int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
    int old_sy = ed->scroll_y;

    if (center) {
        ed->scroll_y = y - ed->client_h / 2 + lh / 2;
    } else {
        if (y < ed->scroll_y + mp_os_scale(8, ed->dpi)) {
            ed->scroll_y = y - mp_os_scale(8, ed->dpi);
        } else if (y + lh > ed->scroll_y + ed->client_h - mp_os_scale(8, ed->dpi)) {
            ed->scroll_y = y + lh - ed->client_h + mp_os_scale(8, ed->dpi);
        }
    }
    int max_sy = (ed->total_h > ed->client_h) ? (ed->total_h - ed->client_h) : 0;
    if (ed->scroll_y < 0) ed->scroll_y = 0;
    if (ed->scroll_y > max_sy) ed->scroll_y = max_sy;
    if (ed->scroll_y != old_sy) {
        editor_update_scrollbars(ed);
        if (ed->cbs.on_scroll) ed->cbs.on_scroll(ed->cbs.user_data);
    }
}

/* ============================================================================
 * Hitbox & Painted-Line Recording (for Pixel-Exact Mouse Hit-Testing)
 * ============================================================================ */

static void push_hitbox(MpEditorView *ed, const MpHitbox *hb) {
    if (ed->hitbox_count == ed->hitbox_cap) {
        size_t next = ed->hitbox_cap ? (ed->hitbox_cap * 2) : 64;
        MpHitbox *p = (MpHitbox *)realloc(ed->hitboxes, next * sizeof(MpHitbox));
        if (!p) return;
        ed->hitboxes = p;
        ed->hitbox_cap = next;
    }
    ed->hitboxes[ed->hitbox_count++] = *hb;
}

static void push_painted_line(MpEditorView *ed, const MpPaintedLine *pl) {
    if (ed->painted_count == ed->painted_cap) {
        size_t next = ed->painted_cap ? (ed->painted_cap * 2) : 64;
        MpPaintedLine *p = (MpPaintedLine *)realloc(ed->painted_lines, next * sizeof(MpPaintedLine));
        if (!p) return;
        ed->painted_lines = p;
        ed->painted_cap = next;
    }
    ed->painted_lines[ed->painted_count++] = *pl;
}

/* ============================================================================
 * Find Highlight & Selection Painting Helper (ZERO overhead when find_count == 0)
 * ============================================================================ */

static void paint_range_highlights(MpEditorView *ed, HDC hdc, HFONT font,
                                   int x_origin, int y, int line_h, int tab_px,
                                   size_t seg_start, size_t seg_end) {
    if (seg_end <= seg_start) return;
    const char *seg = ed->text + seg_start;
    size_t seg_len = seg_end - seg_start;

    /* 1. Selection highlight (drawn first so Find current-match highlight stays crisp on top) */
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smin < smax && smax > seg_start && smin < seg_end) {
        size_t a = (smin > seg_start) ? (smin - seg_start) : 0;
        size_t b = (smax < seg_end) ? (smax - seg_start) : seg_len;
        if (b > a) {
            int xa = x_origin + usp_byte_to_x(hdc, font, seg, seg_len, a, tab_px);
            int xb = x_origin + usp_byte_to_x(hdc, font, seg, seg_len, b, tab_px);
            if (xb <= xa) xb = xa + 2;
            RECT r = { xa, y, xb, y + line_h };
            mp_fill_rect(hdc, &r, ed->pal.selected);
        }
    }

    /* 2. Find match highlights — strictly ZERO overhead when find_count == 0! */
    if (ed->find_count > 0 && ed->find_matches) {
        /* Binary search first match with end > seg_start */
        size_t lo = 0, hi = ed->find_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (ed->find_matches[mid].end <= seg_start) lo = mid + 1;
            else hi = mid;
        }
        for (size_t i = lo; i < ed->find_count; i++) {
            const MpFindMatch *m = &ed->find_matches[i];
            if (m->start >= seg_end) break;
            size_t a = (m->start > seg_start) ? (m->start - seg_start) : 0;
            size_t b = (m->end < seg_end) ? (m->end - seg_start) : seg_len;
            if (b <= a) continue;
            int xa = x_origin + usp_byte_to_x(hdc, font, seg, seg_len, a, tab_px);
            int xb = x_origin + usp_byte_to_x(hdc, font, seg, seg_len, b, tab_px);
            if (xb <= xa) xb = xa + 2;
            RECT r = { xa, y + 1, xb, y + line_h - 1 };
            bool is_cur = ((int)i == ed->find_current);
            mp_fill_rect(hdc, &r, is_cur ? ed->pal.find_current : ed->pal.find_match);
            if (is_cur) mp_draw_rect_border(hdc, &r, ed->pal.find_current_ring);
        }
    }
}

static void paint_caret_if_in(MpEditorView *ed, HDC hdc, HFONT font,
                              int x_origin, int y, int line_h, int tab_px,
                              size_t seg_start, size_t seg_end, bool inclusive_end) {
    if (!ed->focused || !ed->caret_visible || ed->ghost_active) return;
    bool hit = inclusive_end ? (ed->caret >= seg_start && ed->caret <= seg_end)
                             : (ed->caret >= seg_start && ed->caret < seg_end);
    if (!hit) return;
    int cx = x_origin;
    if (ed->caret > seg_start && seg_end > seg_start) {
        cx += usp_byte_to_x(hdc, font, ed->text + seg_start, seg_end - seg_start,
                            ed->caret - seg_start, tab_px);
    }
    int cw = mp_os_scale(2, ed->dpi);
    if (cw < 1) cw = 1;
    RECT rc = { cx, y + 1, cx + cw, y + line_h - 1 };
    mp_fill_rect(hdc, &rc, ed->pal.accent);
}

/* ============================================================================
 * Syntax Color Mapping & Double-Buffered Painting (Raw + Formatted WYSIWYG)
 * ============================================================================ */

static COLORREF syntax_token_color(const MpPalette *pal, MpTokenKind k) {
    switch (k) {
        case MP_TOK_COMMENT: return pal->syn_comment;
        case MP_TOK_STRING:  return pal->syn_string;
        case MP_TOK_KEYWORD:
        case MP_TOK_PREPROC: return pal->syn_keyword;
        case MP_TOK_NUMBER:  return pal->syn_number;
        case MP_TOK_TYPE:    return pal->syn_type;
        case MP_TOK_FUNC:    return pal->syn_func;
        case MP_TOK_TAG:     return pal->syn_tag;
        case MP_TOK_ATTR:
        case MP_TOK_PROP:    return pal->syn_attr;
        default:             return pal->text;
    }
}

static HFONT font_for_run(const MpFonts *f, int heading_level, const MpVisRun *r) {
    if (r->kind == MP_SPAN_CODE || (r->marks & MP_MARK_CODE)) return f->code;
    if (heading_level == 1) return f->h1;
    if (heading_level == 2) return f->h2;
    if (heading_level == 3) return f->h3;
    if (heading_level >= 4) return f->h4;
    bool b = (r->marks & MP_MARK_BOLD) != 0;
    bool it = (r->marks & MP_MARK_ITALIC) != 0;
    if (heading_level == -1) {
        /* Table header cell (th): font-weight 600 semibold unless explicitly bold/italic */
        if (b && it) return f->body_bold_italic;
        if (b)       return f->body_bold;
        if (it)      return f->body_italic;
        return f->body_semibold ? f->body_semibold : f->body_bold;
    }
    if (b && it) return f->body_bold_italic;
    if (b)       return f->body_bold;
    if (it)      return f->body_italic;
    if (r->kind == MP_SPAN_LINK && !r->is_live_cell) return f->body_underline;
    if (r->marks & MP_MARK_UNDERLINE) return f->body_underline;
    if (r->marks & MP_MARK_STRIKE)    return f->body_strike;
    return f->body;
}

static int measure_font_ascent(HDC hdc, HFONT font) {
    HGDIOBJ old = SelectObject(hdc, font);
    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, old);
    return (tm.tmAscent > 0) ? tm.tmAscent : 12;
}

static void draw_dotted_underline(HDC hdc, int x1, int x2, int y, UINT dpi, COLORREF color) {
    int dot = mp_os_scale(1, dpi);
    if (dot < 1) dot = 1;
    int step = mp_os_scale(3, dpi);
    if (step < 3) step = 3;
    if (step <= dot) step = dot + 1;
    for (int x = x1; x < x2; x += step) {
        int xr = x + dot;
        if (xr > x2) xr = x2;
        RECT r = { x, y, xr, y + dot };
        mp_fill_rect(hdc, &r, color);
    }
}

static void draw_text_decorations(MpEditorView *ed, HDC hdc, HFONT rf, int x, int y,
                                  int adv, int line_h, int heading_level,
                                  const MpVisRun *r, COLORREF col) {
    if (adv <= 0) return;
    bool font_has_underline = (rf == ed->fonts->body_underline);
    bool font_has_strike    = (rf == ed->fonts->body_strike);
    bool want_underline = ((r->marks & MP_MARK_UNDERLINE) != 0) ||
                          (r->kind == MP_SPAN_LINK && !r->is_live_cell);
    bool want_strike    = ((r->marks & MP_MARK_STRIKE) != 0);
    if ((!want_underline || font_has_underline) && (!want_strike || font_has_strike)) return;

    int ascent = measure_font_ascent(hdc, rf);
    int thick = (heading_level == 1 || heading_level == 2)
                ? mp_os_scale(2, ed->dpi)
                : mp_os_scale(1, ed->dpi);
    if (thick < 1) thick = 1;

    if (want_strike && !font_has_strike) {
        int sy = y + 2 + (ascent * 62) / 100;
        if (sy > y + line_h - thick) sy = y + line_h - thick;
        RECT sr = { x, sy, x + adv, sy + thick };
        mp_fill_rect(hdc, &sr, col);
    }
    if (want_underline && !font_has_underline) {
        int uy = y + 2 + ascent + mp_os_scale(1, ed->dpi);
        if (uy > y + line_h - thick) uy = y + line_h - thick;
        RECT ur = { x, uy, x + adv, uy + thick };
        mp_fill_rect(hdc, &ur, col);
    }
}

static void draw_dashed_rect(HDC hdc, const RECT *rc, COLORREF fill, COLORREF border) {
    mp_fill_rect(hdc, rc, fill);
    HPEN pen = CreatePen(PS_DASH, 1, border);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    HGDIOBJ old_br  = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    int old_bk = SetBkMode(hdc, TRANSPARENT);
    Rectangle(hdc, rc->left, rc->top, rc->right, rc->bottom);
    SetBkMode(hdc, old_bk);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
}

static void push_painted_run(MpEditorView *ed, size_t line_idx, size_t src_start, size_t src_end,
                             int y_top, int height, int x_left, int x_right, int tab_px, HFONT font) {
    MpPaintedLine pl;
    pl.line_idx  = line_idx;
    pl.src_start = src_start;
    pl.src_end   = src_end;
    pl.y_top     = y_top;
    pl.height    = height;
    pl.x_left    = x_left;
    pl.tab_px    = tab_px;
    pl.font      = font;
    pl.is_code   = false;
    pl.x_right   = (x_right > x_left) ? x_right : (x_left + 1);
    push_painted_line(ed, &pl);
}

static size_t find_wrap_split_utf8(HDC hdc, HFONT font, const char *s, size_t len,
                                   int avail_w, int tab_px) {
    if (len == 0 || avail_w <= 0) return len;
    int full_w = usp_measure_utf8_width(hdc, font, s, len, tab_px);
    if (full_w <= avail_w) return len;

    size_t fit = usp_x_to_byte(hdc, font, s, len, avail_w, tab_px);
    if (fit == 0) {
        size_t p = 0;
        mp_utf8_next(s, len, &p);
        return p;
    }
    if (fit >= len) return len;

    /* Prefer breaking at last whitespace within [1..fit] */
    size_t back = fit;
    while (back > 0) {
        if (s[back - 1] == ' ' || s[back - 1] == '\t') {
            return back;
        }
        back--;
    }
    return fit;
}

static int paint_inline_runs(MpEditorView *ed, HDC hdc, size_t block_idx,
                             size_t src_start, size_t src_end,
                             int x_left, int y_top, int line_h, int max_x,
                             int heading_level, COLORREF default_color,
                             const RECT *clip_rc, bool allow_wrap) {
    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, src_start,
                                     (src_end > src_start) ? (src_end - src_start) : 0,
                                     0, runs, 128, 0);
    size_t line_idx = (block_idx < ed->block_count) ? ed->blocks[block_idx].line_start : 0;
    int x = x_left;
    int y = y_top;
    int tab_px = (ed->body_space_w > 0 ? ed->body_space_w : 4) * 8;
    bool caret_drawn = false;

    /* Defensively clamp any caret stuck inside a hidden block prefix [b->src_start .. src_start)
     * so the Formatted caret can NEVER vanish! */
    size_t eff_caret = ed->caret;
    if (ed->mode == MP_MODE_FORMATTED && block_idx < ed->block_count) {
        const MpVisBlock *pb = &ed->blocks[block_idx];
        if ((pb->kind == MP_VBLK_HEADING || pb->kind == MP_VBLK_BLOCKQUOTE ||
             pb->kind == MP_VBLK_LIST_ITEM) &&
            eff_caret >= pb->src_start && eff_caret < src_start) {
            eff_caret = src_start;
        }
    }

    if (nruns == 0) {
        HFONT f = (heading_level == 1) ? ed->fonts->h1
                : (heading_level == 2) ? ed->fonts->h2
                : (heading_level == 3) ? ed->fonts->h3
                : (heading_level >= 4) ? ed->fonts->h4
                : (heading_level == -1 && ed->fonts->body_semibold) ? ed->fonts->body_semibold
                : ed->fonts->body;
        push_painted_run(ed, line_idx, src_start, src_end, y, line_h, x, x + 1, tab_px, f);
        if (ed->focused && ed->caret_visible && !ed->ghost_active &&
            eff_caret >= src_start && eff_caret <= src_end) {
            int cw = mp_os_scale(2, ed->dpi);
            if (cw < 1) cw = 1;
            RECT crc = { x, y + 1, x + cw, y + line_h - 1 };
            mp_fill_rect(hdc, &crc, ed->pal.accent);
        }
        return y + line_h;
    }

    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        HFONT rf = font_for_run(ed->fonts, heading_level, r);
        int rlen = (int)(r->src_end - r->src_start);

        if (r->kind == MP_SPAN_IMAGE) {
            /* Inert dashed blocked-image placeholder: [Image blocked: alt] */
            char label[160];
            size_t alt_n = r->src_end - r->src_start;
            if (alt_n > 0) {
                if (alt_n > 100) alt_n = 100;
                memcpy(label, "[Image blocked: ", 16);
                memcpy(label + 16, ed->text + r->src_start, alt_n);
                label[16 + alt_n] = ']';
                label[17 + alt_n] = '\0';
            } else {
                strcpy(label, "[Image blocked]");
            }
            size_t lab_len = strlen(label);
            int pad = mp_os_scale(6, ed->dpi);
            int tw = usp_measure_utf8_width(hdc, ed->fonts->ui_small, label, lab_len, tab_px);
            int chip_w = tw + pad * 2;
            if (allow_wrap && x > x_left && x + chip_w > max_x) {
                x = x_left;
                y += line_h;
            }
            RECT box = { x, y + 2, x + chip_w, y + line_h - 2 };
            draw_dashed_rect(hdc, &box, ed->pal.surface_subtle, ed->pal.line_strong);
            usp_draw_utf8(hdc, ed->fonts->ui_small, x + pad, y + 3, clip_rc,
                          ed->pal.muted, label, lab_len, tab_px, NULL);
            push_painted_run(ed, line_idx, r->src_start, r->src_end, y, line_h,
                             box.left, box.right, tab_px, ed->fonts->ui_small);
            if (!caret_drawn && eff_caret >= r->raw_start && eff_caret <= r->raw_end) {
                int cx = (eff_caret <= r->src_start) ? box.left : box.right;
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { cx, y + 1, cx + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            }
            x = box.right + mp_os_scale(4, ed->dpi);
            continue;
        }

        if (r->kind == MP_SPAN_CODE) {
            int pad = mp_os_scale(4, ed->dpi);
            int tw = usp_measure_utf8_width(hdc, rf, ed->text + r->src_start, (size_t)rlen, tab_px);
            int chip_w = tw + pad * 2;
            if (allow_wrap && x > x_left && x + chip_w > max_x) {
                x = x_left;
                y += line_h;
            }
            int ch_off = (line_h - ed->raw_line_h) / 2;
            if (ch_off < 0) ch_off = 0;
            RECT chip = { x, y + 1, x + chip_w, y + line_h - 3 };
            mp_draw_round_rect(hdc, &chip, mp_os_scale(4, ed->dpi),
                               ed->pal.chrome, ed->pal.line);
            paint_range_highlights(ed, hdc, rf, x + pad, y + 1, line_h - 4, tab_px,
                                   r->src_start, r->src_end);
            COLORREF code_col = (r->href_end > r->href_start) ? ed->pal.accent : ed->pal.text;
            usp_draw_utf8(hdc, rf, x + pad, y + ch_off + mp_os_scale(2, ed->dpi), clip_rc, code_col,
                          ed->text + r->src_start, (size_t)rlen, tab_px, NULL);
            draw_text_decorations(ed, hdc, rf, x + pad, y + ch_off, tw, line_h, heading_level, r, code_col);
            push_painted_run(ed, line_idx, r->src_start, r->src_end, y, line_h,
                             x + pad, x + pad + tw, tab_px, rf);
            if (r->href_end > r->href_start) {
                MpHitbox hb;
                memset(&hb, 0, sizeof(hb));
                hb.kind        = MP_HIT_LINK;
                hb.rc          = chip;
                hb.block_idx   = block_idx;
                hb.byte_offset = r->src_start;
                hb.byte_end    = r->src_end;
                hb.href_start  = r->href_start;
                hb.href_end    = r->href_end;
                hb.uri_safe    = r->uri_safe;
                push_hitbox(ed, &hb);
            }
            if (!caret_drawn && eff_caret >= r->raw_start && eff_caret <= r->raw_end) {
                size_t clamped = (eff_caret < r->src_start) ? r->src_start
                               : (eff_caret > r->src_end)   ? r->src_end : eff_caret;
                int cx = x + pad + usp_byte_to_x(hdc, rf, ed->text + r->src_start,
                                                 (size_t)rlen, clamped - r->src_start, tab_px);
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { cx, y + 2, cx + cw, y + line_h - 2 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            }
            x = chip.right + mp_os_scale(2, ed->dpi);
            continue;
        }

        if (r->kind == MP_SPAN_LINK && r->is_live_cell) {
            int tw = usp_measure_utf8_width(hdc, rf, ed->text + r->src_start, (size_t)rlen, tab_px);
            int hit_w = (tw < mp_os_scale(8, ed->dpi)) ? mp_os_scale(8, ed->dpi) : tw;
            if (allow_wrap && x > x_left && x + hit_w > max_x) {
                x = x_left;
                y += line_h;
            }
            RECT hit_rc = { x, y, x + hit_w, y + line_h };
            paint_range_highlights(ed, hdc, rf, x, y, line_h, tab_px,
                                   r->src_start, r->src_end);
            usp_draw_utf8(hdc, rf, x, y + 2, clip_rc, ed->pal.accent,
                          ed->text + r->src_start, (size_t)rlen, tab_px, NULL);
            int dot = mp_os_scale(1, ed->dpi);
            if (dot < 1) dot = 1;
            int ascent = measure_font_ascent(hdc, rf);
            int uy = y + 2 + ascent + mp_os_scale(2, ed->dpi);
            if (uy > y + line_h - dot) uy = y + line_h - dot;
            draw_dotted_underline(hdc, x, x + hit_w, uy, ed->dpi, ed->pal.accent);
            if (r->marks & MP_MARK_STRIKE) {
                int sy = y + 2 + (ascent * 62) / 100;
                RECT sr = { x, sy, x + hit_w, sy + dot };
                mp_fill_rect(hdc, &sr, ed->pal.accent);
            }
            push_painted_run(ed, line_idx, r->src_start, r->src_end, y, line_h,
                             x, x + hit_w, tab_px, rf);

            MpHitbox hb;
            memset(&hb, 0, sizeof(hb));
            hb.kind        = MP_HIT_LIVE_CELL;
            hb.rc          = hit_rc;
            hb.block_idx   = block_idx;
            hb.byte_offset = r->src_start;
            hb.byte_end    = r->src_end;
            hb.id_start    = r->live_id_start;
            hb.id_end      = r->live_id_end;
            hb.uri_safe    = true;
            push_hitbox(ed, &hb);

            if (!caret_drawn && eff_caret >= r->raw_start && eff_caret <= r->raw_end) {
                size_t cl = (eff_caret < r->src_start) ? r->src_start
                          : (eff_caret > r->src_end)   ? r->src_end : eff_caret;
                int cx = x + usp_byte_to_x(hdc, rf, ed->text + r->src_start,
                                           (size_t)rlen, cl - r->src_start, tab_px);
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { cx, y + 1, cx + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            }
            x += hit_w;
            continue;
        }

        /* Empty visible run (e.g. <u></u> or [](url)): still map caret cleanly */
        if (r->src_start == r->src_end) {
            if (!caret_drawn && eff_caret >= r->raw_start && eff_caret <= r->raw_end) {
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { x, y + 1, x + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            }
            continue;
        }

        /* Text or regular Link run: wrap cleanly across visual lines when allow_wrap is true */
        COLORREF col = (r->kind == MP_SPAN_LINK) ? ed->pal.accent : default_color;
        size_t seg_pos = r->src_start;
        while (seg_pos < r->src_end) {
            size_t rem = r->src_end - seg_pos;
            size_t seg_n = rem;
            if (allow_wrap && max_x > x_left + 24) {
                int avail = max_x - x;
                if (avail < 24 && x > x_left) {
                    x = x_left;
                    y += line_h;
                    avail = max_x - x;
                }
                int seg_w = usp_measure_utf8_width(hdc, rf, ed->text + seg_pos, rem, tab_px);
                if (seg_w > avail) {
                    size_t cut = find_wrap_split_utf8(hdc, rf, ed->text + seg_pos, rem, avail, tab_px);
                    if (cut == rem && x > x_left) {
                        x = x_left;
                        y += line_h;
                        continue;
                    }
                    if (x > x_left && cut < rem && ed->text[seg_pos + cut - 1] != ' ' &&
                        ed->text[seg_pos + cut - 1] != '\t') {
                        int full_avail = max_x - x_left;
                        size_t first_word = 0;
                        while (first_word < rem && ed->text[seg_pos + first_word] != ' ' &&
                               ed->text[seg_pos + first_word] != '\t') first_word++;
                        if (first_word > 0 &&
                            usp_measure_utf8_width(hdc, rf, ed->text + seg_pos, first_word, tab_px) <= full_avail) {
                            x = x_left;
                            y += line_h;
                            continue;
                        }
                    }
                    seg_n = cut;
                }
            }
            size_t seg_end = seg_pos + seg_n;
            paint_range_highlights(ed, hdc, rf, x, y, line_h, tab_px, seg_pos, seg_end);
            int adv = 0;
            usp_draw_utf8(hdc, rf, x, y + 2, clip_rc, col,
                          ed->text + seg_pos, seg_n, tab_px, &adv);
            push_painted_run(ed, line_idx, seg_pos, seg_end, y, line_h, x, x + adv, tab_px, rf);
            draw_text_decorations(ed, hdc, rf, x, y, adv, line_h, heading_level, r, col);

            if (r->kind == MP_SPAN_LINK) {
                MpHitbox hb;
                memset(&hb, 0, sizeof(hb));
                hb.kind        = MP_HIT_LINK;
                hb.rc.left     = x;
                hb.rc.top      = y;
                hb.rc.right    = x + adv;
                hb.rc.bottom   = y + line_h;
                hb.block_idx   = block_idx;
                hb.byte_offset = r->src_start;
                hb.byte_end    = r->src_end;
                hb.href_start  = r->href_start;
                hb.href_end    = r->href_end;
                hb.uri_safe    = r->uri_safe;
                push_hitbox(ed, &hb);
            }

            if (!caret_drawn && eff_caret >= seg_pos && eff_caret <= seg_end) {
                int cx = x + usp_byte_to_x(hdc, rf, ed->text + seg_pos, seg_n,
                                           eff_caret - seg_pos, tab_px);
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { cx, y + 1, cx + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            } else if (!caret_drawn && seg_pos == r->src_start &&
                       eff_caret >= r->raw_start && eff_caret < r->src_start) {
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { x, y + 1, x + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            } else if (!caret_drawn && seg_end == r->src_end &&
                       eff_caret > r->src_end && eff_caret <= r->raw_end) {
                int cx = x + adv;
                if (ed->focused && ed->caret_visible && !ed->ghost_active) {
                    int cw = mp_os_scale(2, ed->dpi);
                    if (cw < 1) cw = 1;
                    RECT crc = { cx, y + 1, cx + cw, y + line_h - 1 };
                    mp_fill_rect(hdc, &crc, ed->pal.accent);
                }
                caret_drawn = true;
            }

            x += adv;
            seg_pos = seg_end;
            if (seg_pos < r->src_end) {
                x = x_left;
                y += line_h;
            } else if (!allow_wrap && x > max_x + 512) {
                break;
            }
        }
    }

    if (!caret_drawn && eff_caret >= src_start && eff_caret <= src_end &&
        ed->focused && ed->caret_visible && !ed->ghost_active) {
        int cx = (eff_caret == src_start) ? x_left : x;
        int cy = (eff_caret == src_start) ? y_top  : y;
        int cw = mp_os_scale(2, ed->dpi);
        if (cw < 1) cw = 1;
        RECT crc = { cx, cy + 1, cx + cw, cy + line_h - 1 };
        mp_fill_rect(hdc, &crc, ed->pal.accent);
    }
    return y + line_h;
}

static void paint_code_block(MpEditorView *ed, HDC hdc, size_t bi, const MpVisBlock *b,
                             int x_left, int content_w, const RECT *client_rc) {
    int y = b->y_top - ed->scroll_y;
    int v_margin = mp_os_scale(4, ed->dpi);
    int pad_x = mp_os_scale(18, ed->dpi);
    int pad_y = mp_os_scale(15, ed->dpi);
    int tab_px = ed->raw_char_w * 4;

    RECT box = { x_left, y + v_margin, x_left + content_w, y + b->height - v_margin };
    mp_draw_round_rect(hdc, &box, mp_os_scale(5, ed->dpi),
                       ed->pal.chrome, ed->pal.line);

    /* Lex ONLY visible code block body via mp_lex_code */
    size_t body_len = (b->code_body_end > b->code_body_start)
                      ? (b->code_body_end - b->code_body_start) : 0;
    MpTokenList toks;
    mp_token_list_init(&toks);
    if (body_len > 0 && body_len <= 262144) {
        mp_lex_code(ed->text + b->code_body_start, body_len, b->code_lang, &toks);
    }

    size_t first_code_line = (b->fence_char != '\0') ? (b->line_start + 1) : b->line_start;
    size_t last_code_line  = (b->line_end > b->line_start) ? b->line_end : b->line_start;
    bool empty_fenced = false;
    if (b->fence_char != '\0' && b->line_end >= first_code_line) {
        size_t cls = ed->line_starts[b->line_end];
        size_t cle = editor_line_end_lf(ed, b->line_end);
        MpFence f = { b->fence_char, b->fence_len };
        if (mp_is_fence_close(ed->text + cls, cle - cls, f)) {
            if (b->line_end == first_code_line) {
                empty_fenced = true;
            } else {
                last_code_line = b->line_end - 1;
            }
        }
    }

    int cy = box.top + pad_y;
    if (empty_fenced) {
        int tx = box.left + pad_x;
        MpPaintedLine pl = { b->line_start, b->code_body_start, b->code_body_start,
                             cy, ed->raw_line_h, tx, tab_px, ed->fonts->code, true, 0 };
        push_painted_line(ed, &pl);
        paint_caret_if_in(ed, hdc, ed->fonts->code, tx, cy, ed->raw_line_h, tab_px,
                          b->code_body_start, b->code_body_start, true);
    } else {
        size_t tok_idx = 0;
        for (size_t li = first_code_line; li <= last_code_line && li < ed->line_count; li++) {
            if (cy + ed->raw_line_h >= 0 && cy <= client_rc->bottom) {
                size_t ls = ed->line_starts[li];
                size_t le = editor_line_end_lf(ed, li);
                int tx = box.left + pad_x;

                MpPaintedLine pl = { li, ls, le, cy, ed->raw_line_h, tx, tab_px, ed->fonts->code, true, 0 };
                push_painted_line(ed, &pl);

                paint_range_highlights(ed, hdc, ed->fonts->code, tx, cy, ed->raw_line_h, tab_px, ls, le);

                /* Advance token cursor to current line */
                size_t rel_ls = (ls >= b->code_body_start) ? (ls - b->code_body_start) : 0;
                size_t rel_le = (le >= b->code_body_start) ? (le - b->code_body_start) : 0;
                while (tok_idx < toks.count && toks.items[tok_idx].end <= rel_ls) tok_idx++;

                /* Draw syntax-colored segments across this line */
                size_t cur = rel_ls;
                size_t ti = tok_idx;
                while (cur < rel_le) {
                    size_t seg_end = rel_le;
                    COLORREF col = ed->pal.text;
                    if (ti < toks.count && toks.items[ti].start < rel_le) {
                        if (toks.items[ti].start > cur) {
                            seg_end = toks.items[ti].start;
                        } else {
                            seg_end = (toks.items[ti].end < rel_le) ? toks.items[ti].end : rel_le;
                            col = syntax_token_color(&ed->pal, toks.items[ti].kind);
                            if (toks.items[ti].end <= seg_end) ti++;
                        }
                    }
                    int seg_x = tx + usp_byte_to_x(hdc, ed->fonts->code, ed->text + ls,
                                                   le - ls, cur - rel_ls, tab_px);
                    usp_draw_utf8(hdc, ed->fonts->code, seg_x, cy + 2, &box, col,
                                  ed->text + b->code_body_start + cur, seg_end - cur, tab_px, NULL);
                    cur = seg_end;
                }
                paint_caret_if_in(ed, hdc, ed->fonts->code, tx, cy, ed->raw_line_h, tab_px, ls, le, true);
            }
            cy += ed->raw_line_h;
            if (cy > client_rc->bottom) break;
        }
    }

    /* Show unobtrusive language label + copy button in top-right on hover or caret-inside */
    bool show_overlay = (ed->has_hover_code_block && ed->hover_code_block_idx == bi) ||
                        (ed->caret >= b->src_start && ed->caret <= b->src_end);
    if (show_overlay && (box.right - box.left) >= mp_os_scale(64, ed->dpi)) {
        int btn_sz = mp_os_scale(24, ed->dpi);
        int inset  = mp_os_scale(8, ed->dpi);
        RECT copy_rc = {
            box.right - inset - btn_sz,
            box.top + inset,
            box.right - inset,
            box.top + inset + btn_sz
        };
        if (copy_rc.bottom > box.bottom - 2) {
            int shift_up = copy_rc.bottom - (box.bottom - 2);
            copy_rc.top -= shift_up;
            copy_rc.bottom -= shift_up;
            if (copy_rc.top < box.top + 2) copy_rc.top = box.top + 2;
        }
        bool hover_btn = ed->has_hover_code_block && ed->hover_code_block_idx == bi && ed->hover_code_copy;
        mp_draw_round_rect(hdc, &copy_rc, mp_os_scale(4, ed->dpi),
                           hover_btn ? ed->pal.hover : ed->pal.chrome,
                           hover_btn ? ed->pal.line_strong : ed->pal.line);
        static const char COPY_GLYPH[] = "\xE2\xA7\x89"; /* U+29C9 */
        int gw = usp_measure_utf8_width(hdc, ed->fonts->ui_small, COPY_GLYPH, 3, tab_px);
        int gh = measure_font_height(hdc, ed->fonts->ui_small, NULL);
        int gx = copy_rc.left + ((copy_rc.right - copy_rc.left) - gw) / 2;
        int gy = copy_rc.top  + ((copy_rc.bottom - copy_rc.top) - gh) / 2;
        usp_draw_utf8(hdc, ed->fonts->ui_small, gx, gy, &copy_rc,
                      hover_btn ? ed->pal.text : ed->pal.muted, COPY_GLYPH, 3, tab_px, NULL);

        if (b->fence_char != '\0') {
            const char *lang_label = b->code_lang[0] ? b->code_lang : "Plain text";
            size_t l_len = strlen(lang_label);
            int lw = usp_measure_utf8_width(hdc, ed->fonts->ui_small, lang_label, l_len, tab_px);
            int lpad = mp_os_scale(6, ed->dpi);
            RECT lang_rc = {
                copy_rc.left - mp_os_scale(6, ed->dpi) - lw - lpad * 2,
                copy_rc.top,
                copy_rc.left - mp_os_scale(6, ed->dpi),
                copy_rc.bottom
            };
            if (lang_rc.left > box.left + pad_x) {
                bool hover_lang = ed->has_hover_code_block && ed->hover_code_block_idx == bi && ed->hover_code_lang;
                mp_draw_round_rect(hdc, &lang_rc, mp_os_scale(4, ed->dpi),
                                   hover_lang ? ed->pal.hover : ed->pal.chrome,
                                   hover_lang ? ed->pal.line_strong : ed->pal.line);
                int ly = lang_rc.top + ((lang_rc.bottom - lang_rc.top) - gh) / 2;
                usp_draw_utf8(hdc, ed->fonts->ui_small, lang_rc.left + lpad, ly, &lang_rc,
                              hover_lang ? ed->pal.text : ed->pal.muted, lang_label, l_len, tab_px, NULL);

                MpHitbox lhb;
                memset(&lhb, 0, sizeof(lhb));
                lhb.kind        = MP_HIT_CODE_LANG;
                lhb.rc          = lang_rc;
                lhb.block_idx   = bi;
                lhb.byte_offset = b->line_start;
                push_hitbox(ed, &lhb);
            }
        }

        MpHitbox chb;
        memset(&chb, 0, sizeof(chb));
        chb.kind        = MP_HIT_CODE_COPY;
        chb.rc          = copy_rc;
        chb.block_idx   = bi;
        chb.byte_offset = b->code_body_start;
        chb.byte_end    = b->code_body_end;
        push_hitbox(ed, &chb);
    }

    /* Push code box hitbox AFTER copy button so copy button wins hit-test priority */
    MpHitbox bhb;
    memset(&bhb, 0, sizeof(bhb));
    bhb.kind      = MP_HIT_CODE_BOX;
    bhb.rc        = box;
    bhb.block_idx = bi;
    push_hitbox(ed, &bhb);

    mp_token_list_free(&toks);
}

/* Splits a single Markdown table row line into cell byte ranges [cell_s[c], cell_e[c]). */
static size_t locate_table_row_cells(const char *s, size_t ls, size_t le,
                                     size_t max_cols, size_t *cell_s, size_t *cell_e) {
    size_t a = ls, b = le;
    int qd = 0;
    size_t qp = 0;
    if (scan_quote_prefix(s + a, b - a, &qd, &qp)) a += qp;
    while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
    if (a < b && s[a] == '|') a++;
    if (b > a && s[b - 1] == '|') {
        size_t sl = 0, k = b - 1;
        while (k > a && s[k - 1] == '\\') { sl++; k--; }
        if (sl % 2 == 0) b--;
    }

    size_t col = 0;
    size_t i = a;
    while (col < max_cols) {
        size_t cs = i;
        while (i < b) {
            if (s[i] == '\\' && i + 1 < b) { i += 2; continue; }
            if (s[i] == '|') break;
            i++;
        }
        size_t ce = i;
        size_t ts = cs, te = ce;
        while (ts < te && (s[ts] == ' ' || s[ts] == '\t')) ts++;
        while (te > ts && (s[te - 1] == ' ' || s[te - 1] == '\t')) te--;
        cell_s[col] = ts;
        cell_e[col] = te;
        col++;
        if (i < b && s[i] == '|') i++;
    }
    return col;
}

static void paint_table_block(MpEditorView *ed, HDC hdc, size_t bi, const MpVisBlock *b,
                              int x_left, int content_w, const RECT *client_rc) {
    int top_m = 0, bot_m = 0;
    block_vertical_margins(ed, bi, &top_m, &bot_m);
    (void)bot_m;
    int block_y = b->y_top - ed->scroll_y;
    int y = block_y + top_m;
    int row_h = ed->body_line_h + mp_os_scale(10, ed->dpi);
    size_t cols = b->table_cols;
    if (cols == 0) return;
    if (cols > 32) cols = 32;

    bool show_ghosts = table_shows_ghosts(ed, bi, b);
    int table_bot_est = y + (int)b->table_rows * row_h;

    int tx_left = x_left;
    int avail_w = content_w;
    if (b->quote_depth > 0) {
        int bar_w = mp_os_scale(3, ed->dpi);
        if (bar_w < 1) bar_w = 1;
        int pad_l = mp_os_scale(18, ed->dpi);
        int step  = bar_w + pad_l;
        int depth = b->quote_depth > 4 ? 4 : b->quote_depth;
        for (int d = 0; d < depth; d++) {
            int bx = x_left + d * step;
            bool conn_up = (bi > 0 && ed->blocks[bi - 1].quote_depth >= d + 1);
            bool conn_dn = (bi + 1 < ed->block_count && ed->blocks[bi + 1].quote_depth >= d + 1);
            int bar_top = conn_up ? block_y : y;
            int bar_bot = conn_dn ? (block_y + b->height)
                                  : (show_ghosts ? (table_bot_est + row_h + 2) : (table_bot_est + 2));
            if (bar_bot > bar_top) {
                RECT bar = { bx, bar_top, bx + bar_w, bar_bot };
                mp_fill_rect(hdc, &bar, editor_quote_bar_color(ed));
            }
        }
        tx_left = x_left + depth * step;
        avail_w = content_w - depth * step;
        if (avail_w < 80) avail_w = 80;
    }
    int ghost_col_w = show_ghosts ? mp_os_scale(32, ed->dpi) : 0;
    int grid_w = show_ghosts ? (avail_w - ghost_col_w) : avail_w;
    if (grid_w < (int)cols * 48) grid_w = (int)cols * 48;
    int col_w = grid_w / (int)cols;
    int actual_w = col_w * (int)cols;

    COLORREF cell_text_col = (b->quote_depth > 0) ? ed->pal.muted : ed->pal.text;
    COLORREF ghost_idle_bg = editor_blend_color(ed->pal.accent_soft, ed->pal.bg, 24);
    COLORREF ghost_act_bg  = editor_blend_color(ed->pal.accent_soft, ed->pal.bg, 80);
    COLORREF ghost_border  = editor_blend_color(ed->pal.muted, ed->pal.bg, 55);
    COLORREF ghost_plus    = editor_blend_color(ed->pal.muted, ed->pal.bg, 65);

    size_t cell_s[32], cell_e[32];
    size_t visual_row = 0;
    int text_y_off = (row_h - ed->body_line_h) / 2;
    if (text_y_off < 2) text_y_off = 2;

    for (size_t li = b->line_start; li <= b->line_end && li < ed->line_count; li++) {
        if (li == b->line_start + 1) continue; /* skip delimiter row */
        int ry = y + (int)visual_row * row_h;
        if (ry + row_h >= 0 && ry <= client_rc->bottom) {
            bool is_header = (visual_row == 0);
            size_t ls = ed->line_starts[li];
            size_t le = editor_line_end_lf(ed, li);
            locate_table_row_cells(ed->text, ls, le, cols, cell_s, cell_e);

            /* Fill row background cleanly (1:1 origin/main: th uses pal.chrome, td uses pal.bg) */
            RECT row_rc = { tx_left, ry, tx_left + actual_w, ry + row_h };
            mp_fill_rect(hdc, &row_rc, is_header ? ed->pal.chrome : ed->pal.bg);

            for (size_t c = 0; c < cols; c++) {
                RECT crc = { tx_left + (int)c * col_w, ry,
                             tx_left + (int)(c + 1) * col_w, ry + row_h };
                int pad = mp_os_scale(9, ed->dpi);
                RECT text_clip = { crc.left + pad, crc.top + 2, crc.right - pad, crc.bottom - 2 };
                paint_inline_runs(ed, hdc, bi, cell_s[c], cell_e[c],
                                  text_clip.left, ry + text_y_off,
                                  ed->body_line_h, text_clip.right,
                                  is_header ? -1 : 0, cell_text_col, &text_clip, false);

                MpHitbox hb;
                memset(&hb, 0, sizeof(hb));
                hb.kind        = MP_HIT_TABLE_CELL;
                hb.rc          = crc;
                hb.block_idx   = bi;
                hb.byte_offset = cell_s[c];
                hb.byte_end    = cell_e[c];
                hb.row         = visual_row;
                hb.col         = c;
                push_hitbox(ed, &hb);
            }

            /* Subtle translucent dashed ghost add-col cell ONLY when this table is active */
            if (show_ghosts) {
                RECT gc = { tx_left + actual_w + 1, ry, tx_left + actual_w + 1 + ghost_col_w, ry + row_h + 1 };
                bool active_gc = (ed->ghost_active && ed->ghost_block_idx == bi &&
                                  ed->ghost_is_col && ed->ghost_row == visual_row);
                draw_dashed_rect(hdc, &gc, active_gc ? ghost_act_bg : ghost_idle_bg,
                                 active_gc ? ed->pal.accent : ghost_border);
                if (!active_gc) {
                    int pw = usp_measure_utf8_width(hdc, ed->fonts->body, "+", 1, 16);
                    usp_draw_utf8(hdc, ed->fonts->body, gc.left + (ghost_col_w - pw) / 2,
                                  ry + text_y_off, &gc, ghost_plus, "+", 1, 16, NULL);
                } else if (ed->focused && ed->caret_visible) {
                    RECT cur = { gc.left + mp_os_scale(8, ed->dpi), ry + 4,
                                 gc.left + mp_os_scale(10, ed->dpi), ry + row_h - 4 };
                    mp_fill_rect(hdc, &cur, ed->pal.accent);
                }
                MpHitbox ghb;
                memset(&ghb, 0, sizeof(ghb));
                ghb.kind      = MP_HIT_GHOST_COL;
                ghb.rc        = gc;
                ghb.block_idx = bi;
                ghb.row       = visual_row;
                ghb.col       = cols;
                push_hitbox(ed, &ghb);
            }
        }
        visual_row++;
    }

    /* Crisp 1px collapsed grid borders (border-collapse: collapse) */
    if (visual_row > 0) {
        int table_bot = y + (int)visual_row * row_h;
        for (size_t r = 0; r <= visual_row; r++) {
            int ly = y + (int)r * row_h;
            if (ly >= 0 && ly <= client_rc->bottom) {
                RECT hl = { tx_left, ly, tx_left + actual_w + 1, ly + 1 };
                mp_fill_rect(hdc, &hl, ed->pal.line);
            }
        }
        int vt = (y < 0) ? 0 : y;
        int vb = (table_bot + 1 > client_rc->bottom) ? client_rc->bottom : (table_bot + 1);
        if (vb > vt) {
            for (size_t c = 0; c <= cols; c++) {
                int lx = tx_left + (int)c * col_w;
                RECT vl = { lx, vt, lx + 1, vb };
                mp_fill_rect(hdc, &vl, ed->pal.line);
            }
        }
    }

    /* Subtle translucent dashed ghost add-row ONLY when this table is active */
    if (show_ghosts) {
        int gy = y + (int)visual_row * row_h + 1;
        if (gy + row_h >= 0 && gy <= client_rc->bottom) {
            for (size_t c = 0; c < cols; c++) {
                RECT grc = { tx_left + (int)c * col_w, gy,
                             tx_left + (int)(c + 1) * col_w + 1, gy + row_h };
                bool active_gr = (ed->ghost_active && ed->ghost_block_idx == bi &&
                                  !ed->ghost_is_col && ed->ghost_col == c);
                draw_dashed_rect(hdc, &grc, active_gr ? ghost_act_bg : ghost_idle_bg,
                                 active_gr ? ed->pal.accent : ghost_border);
                if (!active_gr) {
                    int pw = usp_measure_utf8_width(hdc, ed->fonts->body, "+", 1, 16);
                    usp_draw_utf8(hdc, ed->fonts->body, grc.left + (col_w - pw) / 2,
                                  gy + text_y_off, &grc, ghost_plus, "+", 1, 16, NULL);
                } else if (ed->focused && ed->caret_visible) {
                    RECT cur = { grc.left + mp_os_scale(9, ed->dpi), gy + 4,
                                 grc.left + mp_os_scale(11, ed->dpi), gy + row_h - 4 };
                    mp_fill_rect(hdc, &cur, ed->pal.accent);
                }
                MpHitbox ghb;
                memset(&ghb, 0, sizeof(ghb));
                ghb.kind      = MP_HIT_GHOST_ROW;
                ghb.rc        = grc;
                ghb.block_idx = bi;
                ghb.row       = visual_row;
                ghb.col       = c;
                push_hitbox(ed, &ghb);
            }
        }
    }
}

static void paint_checkbox(HDC hdc, const RECT *rc, bool checked, const MpPalette *pal) {
    mp_draw_round_rect(hdc, rc, 2,
                       checked ? pal->accent : pal->bg,
                       checked ? pal->accent : pal->line_strong);
    if (checked) {
        HPEN pen = CreatePen(PS_SOLID, 2, pal->bg);
        HGDIOBJ old = SelectObject(hdc, pen);
        int w = rc->right - rc->left;
        int h = rc->bottom - rc->top;
        POINT pts[3];
        pts[0].x = rc->left + w * 22 / 100;
        pts[0].y = rc->top  + h * 52 / 100;
        pts[1].x = rc->left + w * 44 / 100;
        pts[1].y = rc->top  + h * 74 / 100;
        pts[2].x = rc->left + w * 78 / 100;
        pts[2].y = rc->top  + h * 28 / 100;
        Polyline(hdc, pts, 3);
        SelectObject(hdc, old);
        DeleteObject(pen);
    }
}

static void editor_paint_raw(MpEditorView *ed, HDC hdc, const RECT *client_rc) {
    int px = editor_pad_x(ed) - (ed->word_wrap ? 0 : ed->scroll_x);
    int py = editor_pad_y(ed);
    int lh = ed->raw_line_h;
    int tab_px = ed->raw_char_w * 4;

    if (ed->word_wrap && ed->raw_wrap_y && ed->line_count > 0) {
        /* Binary search first wrapped line intersecting scroll_y */
        size_t lo = 0, hi = ed->line_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (ed->raw_wrap_y[mid + 1] < ed->scroll_y) lo = mid + 1;
            else hi = mid;
        }
        for (size_t li = lo; li < ed->line_count; li++) {
            int y = ed->raw_wrap_y[li] - ed->scroll_y;
            if (y > client_rc->bottom) break;
            size_t ls = ed->line_starts[li];
            size_t le = editor_line_end_lf(ed, li);
            if (le == ls) {
                MpPaintedLine pl = { li, ls, le, y, lh, px, tab_px, ed->fonts->code, true, 0 };
                push_painted_line(ed, &pl);
                paint_caret_if_in(ed, hdc, ed->fonts->code, px, y, lh, tab_px, ls, le, true);
                continue;
            }
            size_t p = ls;
            int ry = y;
            while (p < le) {
                size_t next = raw_wrap_next_chunk(ed->text, p, le, ed->raw_wrap_cols);
                if (next <= p) break;
                bool is_last_chunk = (next >= le);
                if (ry + lh >= 0 && ry <= client_rc->bottom) {
                    MpPaintedLine pl = { li, p, next, ry, lh, px, tab_px, ed->fonts->code, true, 0 };
                    push_painted_line(ed, &pl);
                    paint_range_highlights(ed, hdc, ed->fonts->code, px, ry, lh, tab_px, p, next);
                    usp_draw_utf8(hdc, ed->fonts->code, px, ry + 2, client_rc, ed->pal.text,
                                  ed->text + p, next - p, tab_px, NULL);
                    paint_caret_if_in(ed, hdc, ed->fonts->code, px, ry, lh, tab_px, p, next, is_last_chunk);
                }
                p = next;
                ry += lh;
                if (ry > client_rc->bottom) break;
            }
        }
        return;
    }

    /* Strict viewport virtualization: compute ONLY visible line range! */
    int first_i = (ed->scroll_y - py) / lh;
    if (first_i < 0) first_i = 0;
    int last_i  = (ed->scroll_y + client_rc->bottom - py) / lh + 1;
    if (last_i < 0) last_i = 0;

    size_t start_line = (size_t)first_i;
    size_t end_line   = (size_t)last_i;
    if (end_line >= ed->line_count) end_line = ed->line_count ? (ed->line_count - 1) : 0;

    for (size_t li = start_line; li <= end_line && li < ed->line_count; li++) {
        int y = py + (int)li * lh - ed->scroll_y;
        if (y + lh < 0 || y > client_rc->bottom) continue;

        size_t ls = ed->line_starts[li];
        size_t le = editor_line_end_lf(ed, li);
        MpPaintedLine pl = { li, ls, le, y, lh, px, tab_px, ed->fonts->code, true, 0 };
        push_painted_line(ed, &pl);

        paint_range_highlights(ed, hdc, ed->fonts->code, px, y, lh, tab_px, ls, le);
        if (le > ls) {
            usp_draw_utf8(hdc, ed->fonts->code, px, y + 2, client_rc, ed->pal.text,
                          ed->text + ls, le - ls, tab_px, NULL);
        }
        paint_caret_if_in(ed, hdc, ed->fonts->code, px, y, lh, tab_px, ls, le, true);
    }
}

static void editor_paint_formatted(MpEditorView *ed, HDC hdc, const RECT *client_rc) {
    int x_left = editor_pad_x(ed);
    int content_w = ed->client_w - x_left * 2;
    if (content_w < 120) content_w = 120;
    int max_x = x_left + content_w;
    int tab_px = (ed->body_space_w > 0 ? ed->body_space_w : 4) * 8;
    int code_tab_px = ed->raw_char_w * 4;

    /* Empty document placeholder ("Start writing…") */
    if (ed->len == 0) {
        int py = editor_pad_y(ed) - ed->scroll_y;
        static const char PLACEHOLDER[] = "Start writing\xE2\x80\xA6";
        usp_draw_utf8(hdc, ed->fonts->body, x_left, py + 2, client_rc,
                      ed->pal.muted, PLACEHOLDER, sizeof(PLACEHOLDER) - 1, tab_px, NULL);
    }

    if (ed->block_count == 0) return;

    /* Strict viewport virtualization: binary search first block intersecting scroll_y! */
    size_t lo = 0, hi = ed->block_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ed->blocks[mid].y_top + ed->blocks[mid].height < ed->scroll_y) lo = mid + 1;
        else hi = mid;
    }

    for (size_t bi = lo; bi < ed->block_count; bi++) {
        const MpVisBlock *b = &ed->blocks[bi];
        int y = b->y_top - ed->scroll_y;
        if (y > client_rc->bottom) break;
        if (y + b->height < 0) continue;

        switch (b->kind) {
            case MP_VBLK_BLANK: {
                MpPaintedLine pl = { b->line_start, b->src_start, b->src_end, y, b->height,
                                     x_left, tab_px, ed->fonts->body, false, 0 };
                push_painted_line(ed, &pl);
                paint_caret_if_in(ed, hdc, ed->fonts->body, x_left, y, ed->body_line_h,
                                  tab_px, b->src_start, b->src_end, true);
                break;
            }
            case MP_VBLK_HR: {
                int mid_y = y + b->height / 2;
                RECT hr = { x_left, mid_y, max_x, mid_y + mp_os_scale(2, ed->dpi) };
                mp_fill_rect(hdc, &hr, ed->pal.line_strong);
                MpPaintedLine pl = { b->line_start, b->src_start, b->src_end, y, b->height,
                                     x_left, tab_px, ed->fonts->body, false, 0 };
                push_painted_line(ed, &pl);
                paint_caret_if_in(ed, hdc, ed->fonts->body, x_left, y, b->height,
                                  tab_px, b->src_start, b->src_end, true);
                break;
            }
            case MP_VBLK_HEADING: {
                int top_m = 0, bot_m = 0;
                block_vertical_margins(ed, bi, &top_m, &bot_m);
                (void)bot_m;
                int lh = heading_single_line_h(ed, b->heading_level);
                paint_inline_runs(ed, hdc, bi, b->content_offset, b->src_end,
                                  x_left, y + top_m, lh, max_x, b->heading_level,
                                  ed->pal.text, client_rc, true);
                break;
            }
            case MP_VBLK_BLOCKQUOTE: {
                int top_m = 0, bot_m = 0;
                block_vertical_margins(ed, bi, &top_m, &bot_m);
                int bar_w = mp_os_scale(3, ed->dpi);
                if (bar_w < 1) bar_w = 1;
                int pad_l = mp_os_scale(18, ed->dpi);
                int step  = bar_w + pad_l;
                int depth = b->quote_depth > 4 ? 4 : b->quote_depth;
                for (int d = 0; d < depth; d++) {
                    int bx = x_left + d * step;
                    bool conn_up = (bi > 0 && ed->blocks[bi - 1].quote_depth >= d + 1);
                    bool conn_dn = (bi + 1 < ed->block_count && ed->blocks[bi + 1].quote_depth >= d + 1);
                    int bar_top = conn_up ? y : (y + top_m + 2);
                    int bar_bot = conn_dn ? (y + b->height) : (y + b->height - bot_m);
                    if (bar_bot > bar_top) {
                        RECT bar = { bx, bar_top, bx + bar_w, bar_bot };
                        mp_fill_rect(hdc, &bar, editor_quote_bar_color(ed));
                    }
                }
                int tx = x_left + depth * step;
                paint_inline_runs(ed, hdc, bi, b->content_offset, b->src_end,
                                  tx, y + top_m, ed->body_line_h, max_x, 0, ed->pal.muted, client_rc, true);
                break;
            }
            case MP_VBLK_LIST_ITEM: {
                int top_m = 0, bot_m = 0;
                block_vertical_margins(ed, bi, &top_m, &bot_m);
                (void)bot_m;
                int iy = y + top_m;
                int indent_px = b->indent_depth * mp_os_scale(22, ed->dpi);
                int mx = x_left + indent_px;
                int tx = mx + mp_os_scale(22, ed->dpi);

                if (b->list_kind == MP_LIST_TASK) {
                    int sz = mp_os_scale(12, ed->dpi);
                    int cy = iy + (ed->body_line_h - sz) / 2 + 1;
                    RECT cb = { mx + 2, cy, mx + 2 + sz, cy + sz };
                    paint_checkbox(hdc, &cb, b->task_checked, &ed->pal);
                    MpHitbox hb;
                    memset(&hb, 0, sizeof(hb));
                    hb.kind        = MP_HIT_CHECKBOX;
                    hb.rc          = cb;
                    hb.block_idx   = bi;
                    hb.byte_offset = b->checkbox_offset;
                    push_hitbox(ed, &hb);
                } else if (b->list_kind == MP_LIST_ORDERED) {
                    char num_buf[24];
                    int n = 0;
                    int v = b->order_num;
                    char tmp[16];
                    int tlen = 0;
                    if (v == 0) tmp[tlen++] = '0';
                    else { while (v > 0 && tlen < 12) { tmp[tlen++] = (char)('0' + (v % 10)); v /= 10; } }
                    while (tlen > 0) num_buf[n++] = tmp[--tlen];
                    num_buf[n++] = b->list_marker;
                    num_buf[n] = '\0';
                    int nw = usp_measure_utf8_width(hdc, ed->fonts->body, num_buf, (size_t)n, tab_px);
                    int num_gap = mp_os_scale(5, ed->dpi);
                    tx = mx + mp_os_scale(22, ed->dpi);
                    int num_x = tx - num_gap - nw;
                    if (num_x < mx) {
                        num_x = mx;
                        tx = num_x + nw + num_gap;
                    }
                    usp_draw_utf8(hdc, ed->fonts->body, num_x, iy + 2, client_rc,
                                  ed->pal.text, num_buf, (size_t)n, tab_px, NULL);
                } else {
                    /* Crisp neutral bullet dot matching original Markpad (pal.text, never green) */
                    int r = mp_os_scale(2, ed->dpi);
                    if (r < 2) r = 2;
                    int cy = iy + ed->body_line_h / 2 + 1;
                    int cx = mx + mp_os_scale(8, ed->dpi);
                    HBRUSH br = CreateSolidBrush(ed->pal.text);
                    HPEN pn   = CreatePen(PS_SOLID, 1, ed->pal.text);
                    HGDIOBJ ob = SelectObject(hdc, br);
                    HGDIOBJ op = SelectObject(hdc, pn);
                    Ellipse(hdc, cx - r, cy - r, cx + r + 1, cy + r + 1);
                    SelectObject(hdc, op);
                    SelectObject(hdc, ob);
                    DeleteObject(pn);
                    DeleteObject(br);
                }

                paint_inline_runs(ed, hdc, bi, b->content_offset, b->src_end,
                                  tx, iy, ed->body_line_h, max_x, 0,
                                  ed->pal.text, client_rc, true);
                break;
            }
            case MP_VBLK_CODE:
                paint_code_block(ed, hdc, bi, b, x_left, content_w, client_rc);
                break;
            case MP_VBLK_TABLE:
                paint_table_block(ed, hdc, bi, b, x_left, content_w, client_rc);
                break;
            case MP_VBLK_HTML: {
                RECT box = { x_left, y + 2, max_x, y + b->height - 4 };
                mp_draw_round_rect(hdc, &box, mp_os_scale(4, ed->dpi),
                                   ed->pal.surface_subtle, ed->pal.line);
                usp_draw_utf8(hdc, ed->fonts->ui_small, box.left + mp_os_scale(10, ed->dpi),
                              box.top + mp_os_scale(4, ed->dpi), &box, ed->pal.muted, "HTML", 4, code_tab_px, NULL);
                int cy = box.top + mp_os_scale(20, ed->dpi);
                for (size_t li = b->line_start; li <= b->line_end && li < ed->line_count; li++) {
                    size_t ls = ed->line_starts[li];
                    size_t le = editor_line_end_lf(ed, li);
                    int tx = box.left + mp_os_scale(10, ed->dpi);
                    MpPaintedLine pl = { li, ls, le, cy, ed->raw_line_h, tx, code_tab_px, ed->fonts->code, true, 0 };
                    push_painted_line(ed, &pl);
                    paint_range_highlights(ed, hdc, ed->fonts->code, tx, cy, ed->raw_line_h, code_tab_px, ls, le);
                    usp_draw_utf8(hdc, ed->fonts->code, tx, cy + 2, &box, ed->pal.syn_tag,
                                  ed->text + ls, le - ls, code_tab_px, NULL);
                    paint_caret_if_in(ed, hdc, ed->fonts->code, tx, cy, ed->raw_line_h, code_tab_px, ls, le, true);
                    cy += ed->raw_line_h;
                }
                break;
            }
            case MP_VBLK_PARAGRAPH:
            default: {
                int top_m = 0, bot_m = 0;
                block_vertical_margins(ed, bi, &top_m, &bot_m);
                (void)bot_m;
                paint_inline_runs(ed, hdc, bi, b->src_start, b->src_end,
                                  x_left, y + top_m, ed->body_line_h, max_x, 0, ed->pal.text, client_rc, true);
                break;
            }
        }
    }
}

static void editor_free_backbuffer(MpEditorView *ed) {
    if (ed->bb_dc) {
        if (ed->bb_old_bmp) {
            SelectObject(ed->bb_dc, ed->bb_old_bmp);
            ed->bb_old_bmp = NULL;
        }
        if (ed->bb_bmp) {
            DeleteObject(ed->bb_bmp);
            ed->bb_bmp = NULL;
        }
        DeleteDC(ed->bb_dc);
        ed->bb_dc = NULL;
    }
    ed->bb_w = 0;
    ed->bb_h = 0;
}

static bool editor_ensure_backbuffer(MpEditorView *ed, HDC ref_dc, int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (ed->bb_dc && ed->bb_bmp && ed->bb_w == w && ed->bb_h == h) return true;
    editor_free_backbuffer(ed);
    ed->bb_dc = CreateCompatibleDC(ref_dc);
    if (!ed->bb_dc) return false;
    ed->bb_bmp = CreateCompatibleBitmap(ref_dc, w, h);
    if (!ed->bb_bmp) {
        DeleteDC(ed->bb_dc);
        ed->bb_dc = NULL;
        return false;
    }
    ed->bb_old_bmp = SelectObject(ed->bb_dc, ed->bb_bmp);
    ed->bb_w = w;
    ed->bb_h = h;
    return true;
}

static void editor_on_paint(MpEditorView *ed) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(ed->hwnd, &ps);
    if (!hdc) return;

    RECT rc;
    GetClientRect(ed->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0 || !ed->fonts) {
        EndPaint(ed->hwnd, &ps);
        return;
    }

    ed->client_w = w;
    ed->client_h = h;
    editor_ensure_layout(ed);

    ed->hitbox_count  = 0;
    ed->painted_count = 0;

    HDC draw_dc = hdc;
    bool using_bb = editor_ensure_backbuffer(ed, hdc, w, h);
    if (using_bb) draw_dc = ed->bb_dc;

    mp_fill_rect(draw_dc, &rc, ed->pal.bg);

    if (ed->mode == MP_MODE_RAW) {
        editor_paint_raw(ed, draw_dc, &rc);
    } else {
        editor_paint_formatted(ed, draw_dc, &rc);
    }

    if (using_bb) {
        BitBlt(hdc, 0, 0, w, h, ed->bb_dc, 0, 0, SRCCOPY);
    }
    EndPaint(ed->hwnd, &ps);
}

static void editor_invalidate(MpEditorView *ed) {
    if (ed && ed->hwnd && IsWindow(ed->hwnd)) {
        InvalidateRect(ed->hwnd, NULL, FALSE);
    }
}

/* ============================================================================
 * Hit-Testing & Ghost Table Materialization
 * ============================================================================ */

static size_t editor_hit_test_offset(MpEditorView *ed, int client_x, int client_y) {
    if (ed->painted_count == 0) {
        /* Fallback when called before first paint */
        int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
        if (lh <= 0) lh = 18;
        int li = (client_y + ed->scroll_y - editor_pad_y(ed)) / lh;
        if (li < 0) li = 0;
        if ((size_t)li >= ed->line_count) return ed->len;
        size_t base = ed->line_starts[li];
        if (ed->mode == MP_MODE_FORMATTED) {
            size_t c_off = editor_line_content_offset(ed, (size_t)li);
            if (base < c_off) base = c_off;
        }
        return base;
    }

    /* Step 1: find closest vertical distance to client_y across painted runs/lines */
    int best_y_dist = INT_MAX;
    for (size_t i = 0; i < ed->painted_count; i++) {
        const MpPaintedLine *pl = &ed->painted_lines[i];
        int dy = 0;
        if (client_y < pl->y_top) dy = pl->y_top - client_y;
        else if (client_y >= pl->y_top + pl->height) dy = client_y - (pl->y_top + pl->height) + 1;
        if (dy < best_y_dist) best_y_dist = dy;
    }

    /* Step 2: among all runs at best_y_dist, match horizontally against [x_left, x_right] */
    const MpPaintedLine *best = &ed->painted_lines[0];
    int best_x_dist = INT_MAX;
    for (size_t i = 0; i < ed->painted_count; i++) {
        const MpPaintedLine *pl = &ed->painted_lines[i];
        int dy = 0;
        if (client_y < pl->y_top) dy = pl->y_top - client_y;
        else if (client_y >= pl->y_top + pl->height) dy = client_y - (pl->y_top + pl->height) + 1;
        if (dy != best_y_dist) continue;

        int dx = 0;
        if (pl->x_right > 0) {
            if (client_x < pl->x_left) dx = pl->x_left - client_x;
            else if (client_x > pl->x_right) dx = client_x - pl->x_right;
        }
        if (dx < best_x_dist) {
            best_x_dist = dx;
            best = pl;
            if (dx == 0) break;
        }
    }

    if (best->src_end <= best->src_start) {
        size_t res = best->src_start;
        if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
            size_t ln = editor_line_of_offset(ed, res);
            size_t c_off = editor_line_content_offset(ed, ln);
            if (res < c_off) res = c_off;
        }
        return res;
    }
    if (best->x_right > 0) {
        if (client_x <= best->x_left) {
            size_t res = best->src_start;
            if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
                size_t ln = editor_line_of_offset(ed, res);
                size_t c_off = editor_line_content_offset(ed, ln);
                if (res < c_off) res = c_off;
            }
            return res;
        }
        if (client_x >= best->x_right) return best->src_end;
    }
    HDC hdc = GetDC(ed->hwnd);
    if (!hdc) return best->src_start;
    size_t rel = usp_x_to_byte(hdc, best->font, ed->text + best->src_start,
                               best->src_end - best->src_start,
                               client_x - best->x_left, best->tab_px);
    ReleaseDC(ed->hwnd, hdc);
    size_t res = best->src_start + rel;
    if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
        size_t ln = editor_line_of_offset(ed, res);
        size_t c_off = editor_line_content_offset(ed, ln);
        if (res < c_off) res = c_off;
    }
    return res;
}

static size_t editor_line_content_offset(const MpEditorView *ed, size_t line) {
    if (!ed || line >= ed->line_count) return 0;
    size_t ls = ed->line_starts[line];
    if (ed->mode != MP_MODE_FORMATTED) return ls;
    if (!ed->blocks_dirty && ed->block_count > 0) {
        size_t bi = editor_block_of_line(ed, line);
        const MpVisBlock *b = &ed->blocks[bi];
        if (b->kind == MP_VBLK_HEADING || b->kind == MP_VBLK_BLOCKQUOTE ||
            b->kind == MP_VBLK_LIST_ITEM) {
            if (b->line_start == line && b->content_offset >= ls) {
                return b->content_offset;
            }
        }
        return ls;
    }
    if (find_enclosing_code_body(ed, ls, NULL, NULL, NULL)) return ls;
    size_t le = editor_line_end_lf(ed, line);
    const char *s = ed->text + ls;
    size_t n = le - ls;
    int hl = 0;
    size_t rel = 0;
    if (scan_atx_heading(s, n, &hl, &rel)) return ls + rel;
    size_t bp = 0;
    while (bp < n && bp < 3 && s[bp] == ' ') bp++;
    if (bp < n && s[bp] == '>') {
        size_t p = bp;
        while (p < n && s[p] == '>') {
            p++;
            if (p < n && s[p] == ' ') p++;
        }
        return ls + p;
    }
    MpListKind lk;
    char mk = '-';
    int onum = 0, dp = 0;
    bool chkd = false;
    size_t cbr = 0, ctr = 0;
    if (scan_list_item(s, n, &lk, &mk, &onum, &chkd, &dp, &cbr, &ctr)) {
        return ls + ctr;
    }
    return ls;
}

/* Forward declaration: defined right before editor_line_content_offset uses it? No, declare here. */
static bool editor_line_uses_inline_md(const MpEditorView *ed, size_t line) {
    if (!ed || ed->mode != MP_MODE_FORMATTED || line >= ed->line_count) return false;
    MpEditorView *mut = (MpEditorView *)ed;
    if (mut->blocks_dirty) editor_rebuild_blocks(mut);
    if (ed->block_count == 0) return false;
    size_t bi = editor_block_of_line(ed, line);
    MpVisBlockKind k = ed->blocks[bi].kind;
    return (k == MP_VBLK_PARAGRAPH || k == MP_VBLK_HEADING ||
            k == MP_VBLK_BLOCKQUOTE || k == MP_VBLK_LIST_ITEM);
}

/* 0-based visible codepoint column on `line` from c_off up to `pos`. */
static size_t editor_formatted_vis_col(const MpEditorView *ed, size_t line, size_t pos) {
    if (!ed || line >= ed->line_count) return 0;
    size_t ls = ed->line_starts[line];
    size_t le = editor_line_end_lf(ed, line);
    size_t c_off = editor_line_content_offset(ed, line);
    if (pos <= c_off) return 0;
    if (pos > le) pos = le;

    if (!editor_line_uses_inline_md(ed, line)) {
        size_t col = 0;
        size_t p = ls;
        while (p < pos && p < ed->len) {
            mp_utf8_next(ed->text, pos, &p);
            col++;
        }
        return col;
    }

    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    size_t col = 0;
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (r->raw_end <= pos) col++;
            else break;
            continue;
        }
        if (r->src_start >= pos) break;
        size_t limit = (pos < r->src_end) ? pos : r->src_end;
        size_t p = r->src_start;
        while (p < limit) {
            mp_utf8_next(ed->text, limit, &p);
            col++;
        }
        if (pos <= r->src_end) break;
    }
    return col;
}

/* LF byte offset on `line` at 0-based visible codepoint column `vis_col` (always >= c_off). */
static size_t editor_formatted_offset_at_vis_col(const MpEditorView *ed, size_t line, size_t vis_col) {
    if (!ed || line >= ed->line_count) return 0;
    size_t ls = ed->line_starts[line];
    size_t le = editor_line_end_lf(ed, line);
    size_t c_off = editor_line_content_offset(ed, line);
    if (vis_col == 0) return c_off;

    if (!editor_line_uses_inline_md(ed, line)) {
        size_t p = ls;
        size_t cur = 0;
        while (p < le && cur < vis_col) {
            mp_utf8_next(ed->text, le, &p);
            cur++;
        }
        return (p < c_off) ? c_off : p;
    }

    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    size_t cur = 0;
    size_t last_vis_end = c_off;
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (cur == vis_col) return r->raw_start;
            cur++;
            last_vis_end = r->raw_end;
            if (cur == vis_col) return r->raw_end;
            continue;
        }
        size_t p = r->src_start;
        while (p < r->src_end) {
            if (cur == vis_col) return p;
            mp_utf8_next(ed->text, r->src_end, &p);
            cur++;
        }
        last_vis_end = r->src_end;
        if (cur == vis_col) return r->src_end;
    }
    return (last_vis_end < c_off) ? c_off : last_vis_end;
}

static size_t editor_formatted_step_left(const MpEditorView *ed, size_t pos) {
    if (!ed || ed->line_count == 0) return 0;
    pos = clamp_size(pos, ed->len);
    size_t ln = editor_line_of_offset(ed, pos);
    size_t c_off = editor_line_content_offset(ed, ln);
    if (pos <= c_off) {
        if (ln > 0) {
            size_t prev_le = editor_line_end_lf(ed, ln - 1);
            size_t prev_c  = editor_line_content_offset(ed, ln - 1);
            return (prev_le < prev_c) ? prev_c : prev_le;
        }
        return c_off;
    }

    if (!editor_line_uses_inline_md(ed, ln)) {
        size_t prev = utf8_prev_cp(ed->text, pos);
        return (prev < c_off) ? c_off : prev;
    }

    size_t le = editor_line_end_lf(ed, ln);
    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    bool found = false;
    size_t prev_cp_start = c_off;
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (r->raw_end <= pos) {
                found = true;
                prev_cp_start = r->raw_start;
            }
            continue;
        }
        size_t p = r->src_start;
        while (p < r->src_end) {
            size_t cp_s = p;
            mp_utf8_next(ed->text, r->src_end, &p);
            if (p <= pos) {
                found = true;
                prev_cp_start = cp_s;
            } else {
                break;
            }
        }
    }
    if (found) return (prev_cp_start < c_off) ? c_off : prev_cp_start;
    if (ln > 0) {
        size_t prev_le = editor_line_end_lf(ed, ln - 1);
        size_t prev_c  = editor_line_content_offset(ed, ln - 1);
        return (prev_le < prev_c) ? prev_c : prev_le;
    }
    return c_off;
}

static size_t editor_formatted_step_right(const MpEditorView *ed, size_t pos) {
    if (!ed || ed->line_count == 0) return 0;
    pos = clamp_size(pos, ed->len);
    size_t ln = editor_line_of_offset(ed, pos);
    size_t c_off = editor_line_content_offset(ed, ln);
    size_t le = editor_line_end_lf(ed, ln);
    if (pos < c_off) pos = c_off;

    if (!editor_line_uses_inline_md(ed, ln)) {
        if (pos >= le) {
            if (ln + 1 < ed->line_count) return editor_line_content_offset(ed, ln + 1);
            return ed->len;
        }
        return utf8_next_cp(ed->text, ed->len, pos);
    }

    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (r->raw_start >= pos) return r->raw_end;
            continue;
        }
        size_t p = r->src_start;
        while (p < r->src_end) {
            size_t cp_s = p;
            mp_utf8_next(ed->text, r->src_end, &p);
            if (cp_s >= pos) return p;
        }
    }
    if (ln + 1 < ed->line_count) {
        return editor_line_content_offset(ed, ln + 1);
    }
    return ed->len;
}

static void editor_expand_empty_wrappers(const MpEditorView *ed, size_t c_off, size_t le,
                                         const MpVisRun *r, size_t *io_from, size_t *io_to) {
    if (!ed || !r || !io_from || !io_to) return;
    if (*io_from != r->src_start || *io_to != r->src_end) return;

    size_t min_from = (r->raw_start > c_off) ? r->raw_start : c_off;
    size_t max_to   = (r->raw_end < le) ? r->raw_end : le;

    /* Escaped single character \* -> delete backslash too */
    if (*io_from == min_from + 1 && *io_to == max_to && ed->text[min_from] == '\\') {
        *io_from = min_from;
        return;
    }

    bool changed = true;
    while (changed) {
        changed = false;
        if (*io_from >= min_from + 3 && *io_to + 4 <= max_to &&
            mp_ascii_ncasecmp(ed->text + *io_from - 3, "<u>", 3) == 0 &&
            mp_ascii_ncasecmp(ed->text + *io_to, "</u>", 4) == 0) {
            *io_from -= 3;
            *io_to   += 4;
            changed = true;
            continue;
        }
        if (*io_from >= min_from + 2 && *io_to + 2 <= max_to) {
            const char *l  = ed->text + *io_from - 2;
            const char *rt = ed->text + *io_to;
            if ((l[0] == '*' && l[1] == '*' && rt[0] == '*' && rt[1] == '*') ||
                (l[0] == '_' && l[1] == '_' && rt[0] == '_' && rt[1] == '_') ||
                (l[0] == '~' && l[1] == '~' && rt[0] == '~' && rt[1] == '~')) {
                *io_from -= 2;
                *io_to   += 2;
                changed = true;
                continue;
            }
        }
        if (*io_from >= min_from + 1 && *io_to + 1 <= max_to) {
            char lc = ed->text[*io_from - 1];
            char rc = ed->text[*io_to];
            if ((lc == '*' && rc == '*') || (lc == '_' && rc == '_') || (lc == '`' && rc == '`')) {
                (*io_from)--;
                (*io_to)++;
                changed = true;
                continue;
            }
        }
        /* Non-live regular link whose entire label was just deleted: remove empty [ ](url) */
        if (r->kind == MP_SPAN_LINK && !r->is_live_cell &&
            *io_from == min_from + 1 && ed->text[min_from] == '[' &&
            *io_to < max_to && ed->text[*io_to] == ']' && ed->text[max_to - 1] == ')') {
            *io_from = min_from;
            *io_to   = max_to;
            changed = true;
            continue;
        }
    }
}

/* Finds the visible char immediately before `pos` on the current Formatted line.
 * Returns true if a visible char on this line was found (setting deletion range + wrapper cleanup). */
static bool editor_formatted_prev_vis_del_range(const MpEditorView *ed, size_t pos,
                                                size_t *out_from, size_t *out_to) {
    size_t ln = editor_line_of_offset(ed, pos);
    if (!editor_line_uses_inline_md(ed, ln)) return false;
    size_t c_off = editor_line_content_offset(ed, ln);
    size_t le    = editor_line_end_lf(ed, ln);
    if (pos <= c_off) return false;

    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    bool found = false;
    size_t df = 0, dt = 0;
    MpVisRun hit_run;
    memset(&hit_run, 0, sizeof(hit_run));

    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (r->raw_end <= pos) {
                found = true;
                df = r->raw_start;
                dt = r->raw_end;
                hit_run = *r;
            }
            continue;
        }
        size_t p = r->src_start;
        while (p < r->src_end) {
            size_t cp_s = p;
            mp_utf8_next(ed->text, r->src_end, &p);
            if (p <= pos) {
                found = true;
                df = cp_s;
                dt = p;
                hit_run = *r;
            } else {
                break;
            }
        }
    }
    if (!found) return false;
    if (hit_run.kind != MP_SPAN_IMAGE) {
        editor_expand_empty_wrappers(ed, c_off, le, &hit_run, &df, &dt);
    }
    *out_from = df;
    *out_to   = dt;
    return true;
}

/* Finds the visible char immediately at/after `pos` on the current Formatted line. */
static bool editor_formatted_next_vis_del_range(const MpEditorView *ed, size_t pos,
                                                size_t *out_from, size_t *out_to) {
    size_t ln = editor_line_of_offset(ed, pos);
    if (!editor_line_uses_inline_md(ed, ln)) return false;
    size_t c_off = editor_line_content_offset(ed, ln);
    size_t le    = editor_line_end_lf(ed, ln);
    if (pos < c_off) pos = c_off;

    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(ed->text, c_off, (le > c_off) ? (le - c_off) : 0,
                                     0, runs, 128, 0);
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) {
            if (r->raw_start >= pos) {
                *out_from = r->raw_start;
                *out_to   = r->raw_end;
                return true;
            }
            continue;
        }
        size_t p = r->src_start;
        while (p < r->src_end) {
            size_t cp_s = p;
            mp_utf8_next(ed->text, r->src_end, &p);
            if (cp_s >= pos) {
                size_t df = cp_s, dt = p;
                editor_expand_empty_wrappers(ed, c_off, le, r, &df, &dt);
                *out_from = df;
                *out_to   = dt;
                return true;
            }
        }
    }
    return false;
}

static const MpHitbox *editor_hit_test_box(const MpEditorView *ed, int x, int y) {
    for (size_t i = 0; i < ed->hitbox_count; i++) {
        const MpHitbox *hb = &ed->hitboxes[i];
        if (x >= hb->rc.left && x < hb->rc.right && y >= hb->rc.top && y < hb->rc.bottom) {
            return hb;
        }
    }
    return NULL;
}

/* Materializes an active ghost table row or column ONLY when the user types text into it. */
static bool editor_materialize_ghost_and_insert(MpEditorView *ed, const char *utf8, size_t len) {
    if (!ed->ghost_active || ed->ghost_block_idx >= ed->block_count) return false;
    const MpVisBlock *b = &ed->blocks[ed->ghost_block_idx];
    if (b->kind != MP_VBLK_TABLE) { ed->ghost_active = false; return false; }

    size_t cols = b->table_cols;
    if (!ed->ghost_is_col) {
        /* Append a new Markdown table row after b->src_end (preserving explicit "> " prefix if used) */
        MpBuf row;
        mp_buf_init(&row);
        mp_buf_push_char(&row, '\n');
        {
            size_t fls = ed->line_starts[b->line_start];
            size_t fle = editor_line_end_lf(ed, b->line_start);
            int fqd = 0;
            size_t fqp = 0;
            if (scan_quote_prefix(ed->text + fls, fle - fls, &fqd, &fqp) && fqd > 0) {
                for (int k = 0; k < fqd; k++) mp_buf_push_cstr(&row, "> ");
            }
        }
        mp_buf_push_char(&row, '|');
        size_t caret_rel = 0;
        for (size_t c = 0; c < cols; c++) {
            mp_buf_push_char(&row, ' ');
            if (c == ed->ghost_col) {
                mp_buf_push_bytes(&row, utf8, len);
                caret_rel = row.len;
            }
            mp_buf_push_cstr(&row, " |");
        }
        size_t ins_pos = b->src_end;
        bool ok = editor_apply_edit(ed, ins_pos, ins_pos, row.data, row.len,
                                    ins_pos + caret_rel, ins_pos + caret_rel,
                                    true, false, false);
        mp_buf_free(&row);
        return ok;
    } else {
        /* Append a new column to every row of the table */
        MpBuf tbl;
        mp_buf_init(&tbl);
        size_t target_caret = b->src_start;
        size_t vrow = 0;
        for (size_t li = b->line_start; li <= b->line_end && li < ed->line_count; li++) {
            if (li > b->line_start) mp_buf_push_char(&tbl, '\n');
            size_t ls = ed->line_starts[li];
            size_t le = editor_line_end_lf(ed, li);
            size_t trimmed_end = le;
            while (trimmed_end > ls && (ed->text[trimmed_end - 1] == ' ' || ed->text[trimmed_end - 1] == '\t')) {
                trimmed_end--;
            }
            mp_buf_push_bytes(&tbl, ed->text + ls, trimmed_end - ls);
            if (trimmed_end == ls || ed->text[trimmed_end - 1] != '|') {
                mp_buf_push_cstr(&tbl, " |");
            }
            if (li == b->line_start + 1) {
                mp_buf_push_cstr(&tbl, " --- |");
            } else {
                mp_buf_push_char(&tbl, ' ');
                if (vrow == ed->ghost_row) {
                    mp_buf_push_bytes(&tbl, utf8, len);
                    target_caret = b->src_start + tbl.len;
                }
                mp_buf_push_cstr(&tbl, " |");
                vrow++;
            }
        }
        bool ok = editor_apply_edit(ed, b->src_start, b->src_end, tbl.data, tbl.len,
                                    target_caret, target_caret, true, false, false);
        mp_buf_free(&tbl);
        return ok;
    }
}

/* ============================================================================
 * Code-Block Context Detection & Code Auto-Indent Integration
 * ============================================================================ */

static bool find_enclosing_code_body(const MpEditorView *ed, size_t pos,
                                     size_t *out_body_start, size_t *out_body_end,
                                     size_t *out_after_close) {
    size_t cs = 0, ce = 0;
    if (!mp_find_raw_code_fence(ed->text ? ed->text : "", ed->len, pos, &cs, &ce)) {
        return false;
    }
    if (out_body_start) *out_body_start = cs;
    if (out_body_end)   *out_body_end   = ce;
    if (out_after_close) {
        size_t close_line = editor_line_of_offset(ed, ce);
        if (close_line + 1 < ed->line_count) close_line++;
        size_t after = editor_line_end_lf(ed, close_line);
        *out_after_close = after;
    }
    return true;
}

/* ============================================================================
 * Keyboard & IME Input Handlers
 * ============================================================================ */

static void editor_set_selection_internal(MpEditorView *ed, size_t anchor, size_t caret,
                                          bool keep_pref_x, bool scroll) {
    ed->anchor = clamp_size(anchor, ed->len);
    ed->caret  = clamp_size(caret, ed->len);
    if (!keep_pref_x) ed->preferred_x = -1;
    ed->ghost_active = false;
    ed->caret_visible = true;
    editor_sync_table_ghost_layout(ed);
    if (ed->cbs.on_selection) ed->cbs.on_selection(ed->cbs.user_data);
    if (scroll) editor_ensure_caret_visible(ed, false);
    editor_invalidate(ed);
}

static void editor_move_vertical(MpEditorView *ed, int delta_lines, bool extend_sel) {
    size_t cur_line = editor_line_of_offset(ed, ed->caret);
    size_t next_line = cur_line;
    if (delta_lines < 0) {
        size_t d = (size_t)(-delta_lines);
        next_line = (cur_line > d) ? (cur_line - d) : 0;
    } else {
        size_t d = (size_t)delta_lines;
        next_line = (cur_line + d < ed->line_count) ? (cur_line + d) : (ed->line_count - 1);
    }

    if (ed->mode == MP_MODE_FORMATTED) {
        size_t vis_col = editor_formatted_vis_col(ed, cur_line, ed->caret);
        if (ed->preferred_x < 0) ed->preferred_x = (int)vis_col;
        size_t target = editor_formatted_offset_at_vis_col(ed, next_line,
                                                           (size_t)(ed->preferred_x > 0 ? ed->preferred_x : 0));
        size_t target_c_off = editor_line_content_offset(ed, next_line);
        if (target < target_c_off) target = target_c_off;
        editor_set_selection_internal(ed, extend_sel ? ed->anchor : target, target, true, true);
        return;
    }

    size_t ls = ed->line_starts[cur_line];
    size_t col_bytes = ed->caret - ls;
    if (ed->preferred_x < 0) ed->preferred_x = (int)col_bytes;

    size_t nls = ed->line_starts[next_line];
    size_t nle = editor_line_end_lf(ed, next_line);
    size_t target = nls + (size_t)ed->preferred_x;
    if (target > nle) target = nle;
    while (target > nls && is_utf8_cont((unsigned char)ed->text[target])) target--;
    editor_set_selection_internal(ed, extend_sel ? ed->anchor : target, target, true, true);
}

static void editor_handle_enter(MpEditorView *ed) {
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;

    /* 1. Inside fenced code block -> mp_compute_code_enter */
    size_t cstart = 0, cend = 0, after_close = 0;
    if (find_enclosing_code_body(ed, smin, &cstart, &cend, &after_close) && smax <= cend) {
        MpCodeEditPlan plan;
        bool allow_exit = (ed->mode == MP_MODE_FORMATTED);
        if (mp_compute_code_enter(ed->text + cstart, cend - cstart,
                                  smin - cstart, smax - cstart, allow_exit, &plan)) {
            if (plan.exit_code_block) {
                size_t dfrom = cstart + plan.delete_from;
                size_t dto   = cstart + plan.delete_to;
                size_t delta = dto - dfrom;
                editor_apply_edit(ed, dfrom, dto, "", 0, dfrom, dfrom, true, false, false);
                size_t exit_pos = (after_close >= delta) ? (after_close - delta) : ed->len;
                exit_pos = clamp_size(exit_pos, ed->len);
                editor_apply_edit(ed, exit_pos, exit_pos, "\n\n", 2,
                                  exit_pos + 2, exit_pos + 2, true, false, false);
            } else {
                size_t rfrom = cstart + plan.replace_from;
                size_t rto   = cstart + plan.replace_to;
                size_t nc    = rfrom + plan.cursor_offset;
                editor_apply_edit(ed, rfrom, rto, plan.insert, plan.insert_len,
                                  nc, nc, true, false, false);
            }
            mp_code_edit_plan_free(&plan);
            return;
        }
    }

    /* 2. Formatted mode smart Enter: fenced code block open, empty blockquote, list/task items */
    if (ed->mode == MP_MODE_FORMATTED && smin == smax) {
        size_t line = editor_line_of_offset(ed, smin);
        size_t ls = ed->line_starts[line];
        size_t le = editor_line_end_lf(ed, line);
        const char *line_s = ed->text + ls;
        size_t llen = le - ls;

        /* 2a. Opening code fence line (``` or ```lang) -> auto-insert closing fence and enter block */
        MpFence fence;
        if (smin == le && mp_is_fence_open(line_s, llen, &fence)) {
            MpBuf cb;
            mp_buf_init(&cb);
            mp_buf_push_bytes(&cb, "\n\n", 2);
            for (size_t k = 0; k < fence.len; k++) mp_buf_push_char(&cb, fence.ch);
            if (!cb.oom && cb.data) {
                editor_apply_edit(ed, smin, smax, cb.data, cb.len,
                                  smin + 1, smin + 1, true, false, false);
            }
            mp_buf_free(&cb);
            return;
        }

        /* 2a2. Heading at visual start (content_offset): insert blank line BEFORE heading
         * so heading stays intact instead of leaving empty "# " above demoted paragraph! */
        {
            int hl = 0;
            size_t hrel = 0;
            if (scan_atx_heading(line_s, llen, &hl, &hrel) && smin == ls + hrel) {
                editor_apply_edit(ed, ls, ls, "\n", 1, smin + 1, smin + 1, true, false, false);
                return;
            }
        }

        /* 2b. Blockquote (> text): empty exits one level (or exits to Paragraph);
         * non-empty continues blockquote with matching > prefix depth (1:1 Tiptap parity)! */
        {
            int qd = 0;
            size_t qp = 0;
            if (scan_quote_prefix(line_s, llen, &qd, &qp)) {
                if (line_is_blank_s(line_s + qp, llen - qp)) {
                    if (qd > 1) {
                        MpBuf reduced;
                        mp_buf_init(&reduced);
                        for (int k = 0; k < qd - 1; k++) mp_buf_push_cstr(&reduced, "> ");
                        editor_apply_edit(ed, ls, le, reduced.data ? reduced.data : "", reduced.len,
                                          ls + reduced.len, ls + reduced.len, true, false, false);
                        mp_buf_free(&reduced);
                    } else {
                        bool prev_quoted = false;
                        if (line > 0) {
                            if (ed->blocks_dirty) editor_rebuild_blocks(ed);
                            size_t pbi = editor_block_of_line(ed, line - 1);
                            if (pbi < ed->block_count && ed->blocks[pbi].quote_depth > 0) {
                                prev_quoted = true;
                            }
                        }
                        if (prev_quoted) {
                            /* Insert a blank separator line so CommonMark lazy continuation
                             * cannot re-capture the next typed paragraph or table! */
                            editor_apply_edit(ed, ls, le, "\n", 1, ls + 1, ls + 1, true, false, false);
                        } else {
                            editor_apply_edit(ed, ls, le, "", 0, ls, ls, true, false, false);
                        }
                    }
                    return;
                }
                if (smin >= ls + qp) {
                    MpBuf cont;
                    mp_buf_init(&cont);
                    mp_buf_push_char(&cont, '\n');
                    for (int k = 0; k < qd; k++) mp_buf_push_cstr(&cont, "> ");
                    editor_apply_edit(ed, smin, smax, cont.data, cont.len,
                                      smin + cont.len, smin + cont.len, true, false, false);
                    mp_buf_free(&cont);
                    return;
                }
            } else {
                if (ed->blocks_dirty) editor_rebuild_blocks(ed);
                if (ed->block_count > 0) {
                    size_t bi = editor_block_of_line(ed, line);
                    if (ed->blocks[bi].kind == MP_VBLK_BLOCKQUOTE && ed->blocks[bi].quote_depth > 0) {
                        MpBuf cont;
                        mp_buf_init(&cont);
                        mp_buf_push_char(&cont, '\n');
                        for (int k = 0; k < ed->blocks[bi].quote_depth; k++) mp_buf_push_cstr(&cont, "> ");
                        editor_apply_edit(ed, smin, smax, cont.data, cont.len,
                                          smin + cont.len, smin + cont.len, true, false, false);
                        mp_buf_free(&cont);
                        return;
                    }
                }
            }
        }

        /* 2c. List / task item: empty exits list, non-empty auto-continues */
        MpListKind lk;
        char mk = '-';
        int onum = 0, depth = 0;
        bool checked = false;
        size_t cb_rel = 0, ct_rel = 0;
        if (scan_list_item(line_s, llen, &lk, &mk, &onum, &checked, &depth, &cb_rel, &ct_rel)) {
            if (line_is_blank_s(line_s + ct_rel, llen - ct_rel)) {
                /* Empty list item -> exit list by clearing prefix */
                editor_apply_edit(ed, ls, le, "", 0, ls, ls, true, false, false);
                return;
            }
            if (smin >= ls + ct_rel) {
                MpBuf cont;
                mp_buf_init(&cont);
                mp_buf_push_char(&cont, '\n');
                /* Preserve leading whitespace */
                size_t ws = 0;
                while (ls + ws < le && (ed->text[ls + ws] == ' ' || ed->text[ls + ws] == '\t')) {
                    mp_buf_push_char(&cont, ed->text[ls + ws]);
                    ws++;
                }
                if (lk == MP_LIST_TASK) {
                    mp_buf_push_char(&cont, mk);
                    mp_buf_push_cstr(&cont, " [ ] ");
                } else if (lk == MP_LIST_ORDERED) {
                    mp_buf_push_fmt(&cont, "%d%c ", onum + 1, mk);
                } else {
                    mp_buf_push_char(&cont, mk);
                    mp_buf_push_char(&cont, ' ');
                }
                editor_apply_edit(ed, smin, smax, cont.data, cont.len,
                                  smin + cont.len, smin + cont.len, true, false, false);
                mp_buf_free(&cont);
                return;
            }
        }
    }

    /* 3. Plain newline */
    editor_apply_edit(ed, smin, smax, "\n", 1, smin + 1, smin + 1, true, false, true);
}

static void editor_handle_tab(MpEditorView *ed, bool shift_down) {
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;

    /* 1. Inside fenced code block -> mp_compute_code_tab */
    size_t cstart = 0, cend = 0;
    if (find_enclosing_code_body(ed, smin, &cstart, &cend, NULL) && smax <= cend) {
        MpCodeEditPlan plan;
        if (mp_compute_code_tab(ed->text + cstart, cend - cstart,
                                smin - cstart, smax - cstart, shift_down, &plan)) {
            editor_apply_edit(ed, cstart + plan.replace_from, cstart + plan.replace_to,
                              plan.insert, plan.insert_len,
                              cstart + plan.selection_from, cstart + plan.selection_to,
                              true, false, false);
            mp_code_edit_plan_free(&plan);
        }
        return;
    }

    /* 2. Formatted mode list/task item -> indent by 2 spaces / outdent up to 2 spaces */
    if (ed->mode == MP_MODE_FORMATTED) {
        size_t first_l = editor_line_of_offset(ed, smin);
        size_t last_l  = editor_line_of_offset(ed, smax);
        if (first_l == last_l) {
            size_t ls = ed->line_starts[first_l];
            size_t le = editor_line_end_lf(ed, first_l);
            MpListKind lk;
            char mk = '-';
            int onum = 0, depth = 0;
            bool checked = false;
            size_t cb_rel = 0, ct_rel = 0;
            if (scan_list_item(ed->text + ls, le - ls, &lk, &mk, &onum, &checked, &depth, &cb_rel, &ct_rel)) {
                if (!shift_down) {
                    editor_apply_edit(ed, ls, ls, "  ", 2,
                                      ed->anchor + 2, ed->caret + 2, true, false, false);
                } else {
                    size_t rem = 0;
                    if (ls < le) {
                        if (ed->text[ls] == '\t') rem = 1;
                        else {
                            while (rem < 2 && ls + rem < le && ed->text[ls + rem] == ' ') rem++;
                        }
                    }
                    if (rem > 0) {
                        size_t na = (ed->anchor > ls + rem) ? (ed->anchor - rem) : ls;
                        size_t nc = (ed->caret  > ls + rem) ? (ed->caret  - rem) : ls;
                        editor_apply_edit(ed, ls, ls + rem, "", 0, na, nc, true, false, false);
                    }
                }
                return;
            }
        }
    }

    /* 3. Multiline or Shift+Tab -> use mp_compute_code_tab on whole document */
    bool has_nl = (smax > smin) && (memchr(ed->text + smin, '\n', smax - smin) != NULL);
    if (shift_down || has_nl) {
        MpCodeEditPlan plan;
        if (mp_compute_code_tab(ed->text ? ed->text : "", ed->len, smin, smax, shift_down, &plan)) {
            editor_apply_edit(ed, plan.replace_from, plan.replace_to,
                              plan.insert, plan.insert_len,
                              plan.selection_from, plan.selection_to,
                              true, false, false);
            mp_code_edit_plan_free(&plan);
        }
        return;
    }

    /* 4. Insert real literal '\t' tab character */
    editor_apply_edit(ed, smin, smax, "\t", 1, smin + 1, smin + 1, true, false, true);
}

static void editor_leave_table_from_ghost(MpEditorView *ed) {
    size_t bi = ed->ghost_block_idx;
    ed->ghost_active = false;
    if (ed->blocks_dirty) editor_rebuild_blocks(ed);
    if (bi >= ed->block_count || ed->blocks[bi].kind != MP_VBLK_TABLE) {
        editor_sync_table_ghost_layout(ed);
        editor_invalidate(ed);
        return;
    }
    const MpVisBlock *b = &ed->blocks[bi];
    size_t after = b->src_end;
    if (after < ed->len && ed->text[after] == '\n') {
        size_t next_line = b->line_end + 1;
        size_t target = (next_line < ed->line_count)
                        ? editor_line_content_offset(ed, next_line) : (after + 1);
        editor_set_selection_internal(ed, target, target, false, true);
    } else {
        const char *sep = (b->quote_depth > 0) ? "\n\n" : "\n";
        size_t sep_len  = (b->quote_depth > 0) ? 2u : 1u;
        editor_apply_edit(ed, after, after, sep, sep_len,
                          after + sep_len, after + sep_len, true, false, false);
    }
}

static void editor_on_keydown(MpEditorView *ed, WPARAM vk) {
    bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    bool alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;

    if (alt) return; /* Reserve Alt+* for shell/sidebar shortcuts */

    /* While focused in a transient empty ghost table cell, NEVER mutate the stale real cell! */
    if (ed->ghost_active) {
        if (ctrl) {
            if (vk == 'Z') { ed->ghost_active = false; if (shift) mp_editor_redo(ed); else mp_editor_undo(ed); return; }
            if (vk == 'Y') { ed->ghost_active = false; mp_editor_redo(ed); return; }
            if (vk == 'V') { mp_editor_paste(ed); return; }
            if (vk == 'A') { mp_editor_select_all(ed); return; }
            return;
        }
        switch (vk) {
            case VK_ESCAPE:
                ed->ghost_active = false;
                editor_sync_table_ghost_layout(ed);
                editor_invalidate(ed);
                return;
            case VK_BACK:
            case VK_DELETE:
                return; /* Empty ghost cell: no-op (never delete chars/pipes in real table) */
            case VK_RETURN:
                editor_leave_table_from_ghost(ed);
                return;
            case VK_TAB:
                if (shift) {
                    ed->ghost_active = false;
                    editor_sync_table_ghost_layout(ed);
                    editor_invalidate(ed);
                } else {
                    editor_leave_table_from_ghost(ed);
                }
                return;
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
                if (ed->ghost_block_idx < ed->block_count &&
                    ed->blocks[ed->ghost_block_idx].kind == MP_VBLK_TABLE) {
                    const MpVisBlock *tb = &ed->blocks[ed->ghost_block_idx];
                    if (vk == VK_DOWN && !ed->ghost_is_col) {
                        editor_leave_table_from_ghost(ed);
                        return;
                    }
                    if (vk == VK_RIGHT && !ed->ghost_is_col) {
                        if (ed->ghost_col + 1 < tb->table_cols) {
                            ed->ghost_col++;
                            ed->caret_visible = true;
                            editor_invalidate(ed);
                        } else {
                            editor_leave_table_from_ghost(ed);
                        }
                        return;
                    }
                    if (vk == VK_LEFT && !ed->ghost_is_col && ed->ghost_col > 0) {
                        ed->ghost_col--;
                        ed->caret_visible = true;
                        editor_invalidate(ed);
                        return;
                    }
                    if (vk == VK_DOWN && ed->ghost_is_col && ed->ghost_row + 1 < tb->table_rows) {
                        ed->ghost_row++;
                        ed->caret_visible = true;
                        editor_invalidate(ed);
                        return;
                    }
                    if (vk == VK_UP && ed->ghost_is_col && ed->ghost_row > 0) {
                        ed->ghost_row--;
                        ed->caret_visible = true;
                        editor_invalidate(ed);
                        return;
                    }
                }
                ed->ghost_active = false;
                editor_sync_table_ghost_layout(ed);
                editor_invalidate(ed);
                return;
            default:
                return;
        }
    }

    if (ctrl) {
        switch (vk) {
            case 'Z': if (shift) mp_editor_redo(ed); else mp_editor_undo(ed); return;
            case 'Y': mp_editor_redo(ed); return;
            case 'A': mp_editor_select_all(ed); return;
            case 'C': mp_editor_copy(ed); return;
            case 'X': mp_editor_cut(ed); return;
            case 'V': mp_editor_paste(ed); return;
            case 'B': mp_editor_format(ed, MP_FMT_BOLD); return;
            case 'I': mp_editor_format(ed, MP_FMT_ITALIC); return;
            case 'U': mp_editor_format(ed, MP_FMT_UNDERLINE); return;
            case VK_HOME: {
                size_t top = (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0)
                             ? editor_line_content_offset(ed, 0) : 0;
                editor_set_selection_internal(ed, shift ? ed->anchor : top, top, false, true);
                return;
            }
            case VK_END:
                editor_set_selection_internal(ed, shift ? ed->anchor : ed->len, ed->len, false, true);
                return;
            case VK_LEFT: {
                size_t p = ed->caret;
                if (ed->mode == MP_MODE_FORMATTED) {
                    size_t ln = editor_line_of_offset(ed, ed->caret);
                    size_t c_off = editor_line_content_offset(ed, ln);
                    if (ed->caret <= c_off) {
                        if (ln > 0) {
                            size_t prev_le = editor_line_end_lf(ed, ln - 1);
                            size_t prev_c  = editor_line_content_offset(ed, ln - 1);
                            p = (prev_le < prev_c) ? prev_c : prev_le;
                        } else {
                            p = c_off;
                        }
                    } else {
                        p = find_word_left(ed->text ? ed->text : "", ed->caret);
                        size_t pln = editor_line_of_offset(ed, p);
                        if (pln == ln && p < c_off) {
                            p = c_off;
                        } else if (pln < ln) {
                            size_t pc = editor_line_content_offset(ed, pln);
                            if (p < pc) p = pc;
                        }
                    }
                } else {
                    p = find_word_left(ed->text ? ed->text : "", ed->caret);
                }
                editor_set_selection_internal(ed, shift ? ed->anchor : p, p, false, true);
                return;
            }
            case VK_RIGHT: {
                size_t p = find_word_right(ed->text ? ed->text : "", ed->len, ed->caret);
                if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
                    size_t pln = editor_line_of_offset(ed, p);
                    size_t pc  = editor_line_content_offset(ed, pln);
                    if (p < pc) p = pc;
                }
                editor_set_selection_internal(ed, shift ? ed->anchor : p, p, false, true);
                return;
            }
            case VK_BACK: {
                size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
                size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
                if (smin == smax && smin > 0) {
                    if (ed->mode == MP_MODE_FORMATTED) {
                        size_t ln = editor_line_of_offset(ed, smin);
                        size_t ls = ed->line_starts[ln];
                        size_t c_off = editor_line_content_offset(ed, ln);
                        if (smin == c_off && c_off > ls) {
                            smin = ls;
                        } else {
                            smin = find_word_left(ed->text, smin);
                            if (editor_line_of_offset(ed, smin) == ln && smin < c_off) smin = c_off;
                        }
                    } else {
                        smin = find_word_left(ed->text, smin);
                    }
                }
                if (smax > smin) editor_apply_edit(ed, smin, smax, "", 0, smin, smin, true, false, true);
                return;
            }
            case VK_DELETE: {
                size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
                size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
                if (smin == smax && smax < ed->len) smax = find_word_right(ed->text, ed->len, smax);
                if (smax > smin) editor_apply_edit(ed, smin, smax, "", 0, smin, smin, true, false, true);
                return;
            }
            default:
                return;
        }
    }

    switch (vk) {
        case VK_LEFT: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t next;
            if (!shift && ed->anchor != ed->caret) {
                next = smin;
                if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
                    size_t ln = editor_line_of_offset(ed, next);
                    size_t c_off = editor_line_content_offset(ed, ln);
                    if (next < c_off) next = c_off;
                }
            } else if (ed->mode == MP_MODE_FORMATTED) {
                next = editor_formatted_step_left(ed, ed->caret);
            } else {
                next = utf8_prev_cp(ed->text, ed->caret);
            }
            editor_set_selection_internal(ed, shift ? ed->anchor : next, next, false, true);
            break;
        }
        case VK_RIGHT: {
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            size_t next;
            if (!shift && ed->anchor != ed->caret) {
                next = smax;
                if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
                    size_t ln = editor_line_of_offset(ed, next);
                    size_t c_off = editor_line_content_offset(ed, ln);
                    if (next < c_off) next = c_off;
                }
            } else if (ed->mode == MP_MODE_FORMATTED) {
                next = editor_formatted_step_right(ed, ed->caret);
            } else {
                next = utf8_next_cp(ed->text, ed->len, ed->caret);
            }
            editor_set_selection_internal(ed, shift ? ed->anchor : next, next, false, true);
            break;
        }
        case VK_UP:
            editor_move_vertical(ed, -1, shift);
            break;
        case VK_DOWN:
            editor_move_vertical(ed, +1, shift);
            break;
        case VK_PRIOR: {
            int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
            int step = (lh > 0 && ed->client_h > lh) ? (ed->client_h / lh) : 10;
            editor_move_vertical(ed, -step, shift);
            break;
        }
        case VK_NEXT: {
            int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
            int step = (lh > 0 && ed->client_h > lh) ? (ed->client_h / lh) : 10;
            editor_move_vertical(ed, +step, shift);
            break;
        }
        case VK_HOME: {
            size_t line = editor_line_of_offset(ed, ed->caret);
            size_t ls = ed->line_starts[line];
            size_t target = (ed->mode == MP_MODE_FORMATTED)
                            ? editor_line_content_offset(ed, line) : ls;
            editor_set_selection_internal(ed, shift ? ed->anchor : target, target, false, true);
            break;
        }
        case VK_END: {
            size_t line = editor_line_of_offset(ed, ed->caret);
            size_t le = editor_line_end_lf(ed, line);
            editor_set_selection_internal(ed, shift ? ed->anchor : le, le, false, true);
            break;
        }
        case VK_BACK: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            if (smin == smax) {
                if (smin == 0) return;
                if (ed->mode == MP_MODE_FORMATTED) {
                    size_t line = editor_line_of_offset(ed, smin);
                    if (editor_line_uses_inline_md(ed, line)) {
                        size_t ls = ed->line_starts[line];
                        size_t c_off = editor_line_content_offset(ed, line);
                        size_t df = 0, dt = 0;
                        if (editor_formatted_prev_vis_del_range(ed, smin, &df, &dt)) {
                            editor_apply_edit(ed, df, dt, "", 0, df, df, true, false, true);
                            break;
                        }
                        /* At visual start of line: unwrap hidden block prefix if present */
                        if (c_off > ls && smin >= ls) {
                            size_t new_pos = (smin > c_off) ? (ls + (smin - c_off)) : ls;
                            editor_apply_edit(ed, ls, c_off, "", 0, new_pos, new_pos, true, false, true);
                            break;
                        }
                        /* At visual start of plain line (possibly after opening inline delimiter):
                         * delete preceding newline to join with previous line */
                        if (line > 0 && ls > 0) {
                            editor_apply_edit(ed, ls - 1, ls, "", 0, ls - 1, ls - 1, true, false, true);
                            break;
                        }
                        return;
                    }
                }
                smin = utf8_prev_cp(ed->text, smin);
            }
            editor_apply_edit(ed, smin, smax, "", 0, smin, smin, true, false, true);
            break;
        }
        case VK_DELETE: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            if (smin == smax) {
                if (smax >= ed->len) return;
                if (ed->mode == MP_MODE_FORMATTED) {
                    size_t line = editor_line_of_offset(ed, smin);
                    if (editor_line_uses_inline_md(ed, line)) {
                        size_t le = editor_line_end_lf(ed, line);
                        size_t df = 0, dt = 0;
                        if (editor_formatted_next_vis_del_range(ed, smin, &df, &dt)) {
                            editor_apply_edit(ed, df, dt, "", 0, df, df, true, false, true);
                            break;
                        }
                        /* At visual end of line: join with next line by deleting trailing '\n' */
                        if (le < ed->len && ed->text[le] == '\n') {
                            editor_apply_edit(ed, le, le + 1, "", 0, smin, smin, true, false, true);
                            if (ed->line_count > 0) {
                                size_t nl = editor_line_of_offset(ed, ed->caret);
                                size_t nc = editor_line_content_offset(ed, nl);
                                if (ed->caret < nc) {
                                    editor_set_selection_internal(ed, nc, nc, false, true);
                                }
                            }
                            break;
                        }
                        return;
                    }
                }
                smax = utf8_next_cp(ed->text, ed->len, smax);
            }
            editor_apply_edit(ed, smin, smax, "", 0, smin, smin, true, false, true);
            if (ed->mode == MP_MODE_FORMATTED && ed->line_count > 0) {
                size_t nl = editor_line_of_offset(ed, ed->caret);
                size_t nc = editor_line_content_offset(ed, nl);
                if (ed->caret < nc) {
                    editor_set_selection_internal(ed, nc, nc, false, true);
                }
            }
            break;
        }
        case VK_RETURN:
            editor_handle_enter(ed);
            break;
        case VK_TAB:
            editor_handle_tab(ed, shift);
            break;
        default:
            break;
    }
}

static void editor_on_char(MpEditorView *ed, WPARAM wParam) {
    uint16_t ch = (uint16_t)wParam;
    if (ch < 0x20 || ch == 0x7F) return; /* handled in WM_KEYDOWN */
    if ((GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) return;

    uint32_t cp = ch;
    if (ch >= 0xD800 && ch <= 0xDBFF) {
        ed->pending_high_surrogate = ch;
        return;
    }
    if (ch >= 0xDC00 && ch <= 0xDFFF) {
        if (ed->pending_high_surrogate) {
            cp = 0x10000u + (((uint32_t)(ed->pending_high_surrogate - 0xD800u) << 10) |
                             (uint32_t)(ch - 0xDC00u));
            ed->pending_high_surrogate = 0;
        } else {
            return;
        }
    } else {
        ed->pending_high_surrogate = 0;
    }

    MpBuf u8;
    mp_buf_init(&u8);
    mp_buf_push_u32_utf8(&u8, cp);
    if (!u8.data || u8.len == 0) { mp_buf_free(&u8); return; }

    /* If caret is in a focused ghost table cell, materialize it now! */
    if (ed->ghost_active) {
        if (ed->focused) {
            editor_materialize_ghost_and_insert(ed, u8.data, u8.len);
        } else {
            ed->ghost_active = false;
        }
        mp_buf_free(&u8);
        return;
    }

    /* Auto-outdent closing bracket inside code blocks */
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smin == smax && u8.len == 1 && (u8.data[0] == '}' || u8.data[0] == ']' || u8.data[0] == ')')) {
        size_t cstart = 0, cend = 0;
        if (find_enclosing_code_body(ed, smin, &cstart, &cend, NULL)) {
            MpCodeEditPlan plan;
            if (mp_compute_code_closing_outdent(ed->text + cstart, cend - cstart,
                                                smin - cstart, u8.data[0], &plan)) {
                size_t nc = cstart + plan.replace_from + plan.cursor_offset;
                editor_apply_edit(ed, cstart + plan.replace_from, cstart + plan.replace_to,
                                  plan.insert, plan.insert_len, nc, nc, true, false, false);
                mp_code_edit_plan_free(&plan);
                mp_buf_free(&u8);
                return;
            }
        }
    }

    editor_apply_edit(ed, smin, smax, u8.data, u8.len,
                      smin + u8.len, smin + u8.len, true, true, true);
    mp_buf_free(&u8);
}

static bool editor_on_ime_composition(MpEditorView *ed, LPARAM lParam) {
    if (!(lParam & GCS_RESULTSTR)) return false;
    HIMC himc = ImmGetContext(ed->hwnd);
    if (!himc) return false;
    LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, NULL, 0);
    if (bytes > 0) {
        size_t wlen = (size_t)bytes / sizeof(uint16_t);
        uint16_t *wbuf = (uint16_t *)malloc((wlen + 1) * sizeof(uint16_t));
        if (wbuf) {
            if (ImmGetCompositionStringW(himc, GCS_RESULTSTR, wbuf, (DWORD)bytes) > 0) {
                size_t u8len = 0;
                char *u8 = mp_utf16_to_utf8(wbuf, wlen, &u8len);
                if (u8 && u8len > 0) {
                    if (ed->ghost_active) {
                        editor_materialize_ghost_and_insert(ed, u8, u8len);
                    } else {
                        size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
                        size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
                        editor_apply_edit(ed, smin, smax, u8, u8len,
                                          smin + u8len, smin + u8len, true, false, true);
                    }
                }
                free(u8);
            }
            free(wbuf);
        }
    }
    ImmReleaseContext(ed->hwnd, himc);
    return true;
}

/* ============================================================================
 * Win32 Window Procedure
 * ============================================================================ */

static LRESULT CALLBACK editor_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpEditorView *ed = (MpEditorView *)(intptr_t)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
        ed = (MpEditorView *)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)(intptr_t)ed);
        if (ed) ed->hwnd = hwnd;
        return TRUE;
    }

    if (!ed) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE:
            mp_os_apply_dark_scrollbars(hwnd, ed->pal.is_dark);
            return 0;

        case WM_ERASEBKGND:
            return 1; /* Double-buffered WM_PAINT paints entire background */

        case WM_PAINT:
            editor_on_paint(ed);
            return 0;

        case WM_SIZE:
            ed->client_w = LOWORD(lParam);
            ed->client_h = HIWORD(lParam);
            ed->layout_dirty = true;
            editor_ensure_layout(ed);
            editor_invalidate(ed);
            return 0;

        case WM_SETFOCUS:
            ed->focused = true;
            ed->caret_visible = true;
            SetTimer(hwnd, MP_CARET_TIMER_ID, 530, NULL);
            editor_sync_table_ghost_layout(ed);
            editor_invalidate(ed);
            return 0;

        case WM_KILLFOCUS:
            ed->focused = false;
            ed->caret_visible = false;
            ed->ghost_active = false;
            KillTimer(hwnd, MP_CARET_TIMER_ID);
            /* CRITICAL: NEVER clear ed->anchor / ed->caret on focus loss so sidebar inserts land accurately! */
            editor_sync_table_ghost_layout(ed);
            editor_invalidate(ed);
            return 0;

        case WM_TIMER:
            if (wParam == MP_CARET_TIMER_ID) {
                ed->caret_visible = !ed->caret_visible;
                editor_invalidate(ed);
            }
            return 0;

        case WM_KEYDOWN:
            editor_on_keydown(ed, wParam);
            return 0;

        case WM_CHAR:
            editor_on_char(ed, wParam);
            return 0;

        case WM_IME_STARTCOMPOSITION: {
            HIMC himc = ImmGetContext(hwnd);
            if (himc) {
                COMPOSITIONFORM cf;
                memset(&cf, 0, sizeof(cf));
                cf.dwStyle = CFS_POINT;
                size_t line = editor_line_of_offset(ed, ed->caret);
                cf.ptCurrentPos.x = editor_pad_x(ed);
                cf.ptCurrentPos.y = editor_y_of_line(ed, line) - ed->scroll_y;
                ImmSetCompositionWindow(himc, &cf);
                ImmReleaseContext(hwnd, himc);
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        case WM_IME_COMPOSITION:
            if (editor_on_ime_composition(ed, lParam)) return 0;
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        case WM_CONTEXTMENU: {
            SetFocus(hwnd);
            int sx = GET_X_LPARAM(lParam);
            int sy = GET_Y_LPARAM(lParam);
            if (sx == -1 && sy == -1) {
                size_t cl = editor_line_of_offset(ed, ed->caret);
                int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
                POINT pt;
                pt.x = editor_pad_x(ed);
                pt.y = editor_y_of_line(ed, cl) - ed->scroll_y + lh;
                ClientToScreen(hwnd, &pt);
                sx = pt.x;
                sy = pt.y;
            }

            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            bool has_sel = (smax > smin);
            bool numeric_valid = false;
            bool numeric_is_eq = false;
            if (has_sel) {
                char *sel = mp_strdup_n(ed->text + smin, smax - smin);
                if (sel) {
                    MpCalcState tmp_calc;
                    MpCalcResult cr;
                    mp_calc_init(&tmp_calc);
                    memset(&cr, 0, sizeof(cr));
                    if (mp_calc_eval_inline(&tmp_calc, sel, &cr) && cr.valid) {
                        numeric_valid = true;
                        numeric_is_eq = cr.is_equation;
                    }
                    mp_calc_free(&tmp_calc);
                    free(sel);
                }
            }

            enum {
                MP_CTX_SEND_CALC   = 1,
                MP_CTX_EVAL_INLINE = 2,
                MP_CTX_SEND_SHEET  = 3,
                MP_CTX_COPY        = 4,
                MP_CTX_CUT         = 5,
                MP_CTX_PASTE       = 6,
                MP_CTX_SELECT_ALL  = 7
            };

            HMENU hmenu = CreatePopupMenu();
            if (!hmenu) return 0;
            AppendMenuW(hmenu, MF_STRING | (numeric_valid ? MF_ENABLED : MF_GRAYED),
                        MP_CTX_SEND_CALC, L"Send to calc\tAlt+Shift+Right");
            AppendMenuW(hmenu, MF_STRING | ((numeric_valid && numeric_is_eq) ? MF_ENABLED : MF_GRAYED),
                        MP_CTX_EVAL_INLINE, L"Append equation result\tAlt+Ctrl+Shift+Right");
            AppendMenuW(hmenu, MF_STRING | (has_sel ? MF_ENABLED : MF_GRAYED),
                        MP_CTX_SEND_SHEET, L"Send to spreadsheet\tAlt+Ctrl+Right");
            AppendMenuW(hmenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hmenu, MF_STRING | (has_sel ? MF_ENABLED : MF_GRAYED),
                        MP_CTX_COPY, L"Copy\tCtrl+C");
            AppendMenuW(hmenu, MF_STRING | (has_sel ? MF_ENABLED : MF_GRAYED),
                        MP_CTX_CUT, L"Cut\tCtrl+X");
            AppendMenuW(hmenu, MF_STRING | MF_ENABLED,
                        MP_CTX_PASTE, L"Paste\tCtrl+V");
            AppendMenuW(hmenu, MF_STRING | MF_ENABLED,
                        MP_CTX_SELECT_ALL, L"Select all\tCtrl+A");

            UINT cmd = (UINT)TrackPopupMenuEx(
                hmenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON,
                sx, sy, hwnd, NULL);
            DestroyMenu(hmenu);

            switch (cmd) {
                case MP_CTX_SEND_CALC:
                    if (ed->cbs.on_send_to_calc) ed->cbs.on_send_to_calc(ed->cbs.user_data);
                    break;
                case MP_CTX_EVAL_INLINE:
                    if (ed->cbs.on_eval_inline) ed->cbs.on_eval_inline(ed->cbs.user_data);
                    break;
                case MP_CTX_SEND_SHEET:
                    if (ed->cbs.on_send_to_sheet) ed->cbs.on_send_to_sheet(ed->cbs.user_data);
                    break;
                case MP_CTX_COPY:       mp_editor_copy(ed); break;
                case MP_CTX_CUT:        mp_editor_cut(ed); break;
                case MP_CTX_PASTE:      mp_editor_paste(ed); break;
                case MP_CTX_SELECT_ALL: mp_editor_select_all(ed); break;
                default: break;
            }
            return 0;
        }

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            SetFocus(hwnd);
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

            ed->pending_live_click = false;
            ed->pending_live_id[0] = '\0';

            /* Check interactive Formatted hitboxes first */
            if (ed->mode == MP_MODE_FORMATTED) {
                const MpHitbox *hb = editor_hit_test_box(ed, x, y);
                if (hb) {
                    if (hb->kind == MP_HIT_CODE_COPY) {
                        size_t cs = clamp_size(hb->byte_offset, ed->len);
                        size_t ce = clamp_size(hb->byte_end, ed->len);
                        if (ce < cs) ce = cs;
                        editor_copy_utf8_to_clipboard(ed, ed->text + cs, ce - cs);
                        if (ed->cbs.on_toast) ed->cbs.on_toast(ed->cbs.user_data, "Copied code");
                        return 0;
                    }
                    if (hb->kind == MP_HIT_CODE_LANG && hb->block_idx < ed->block_count) {
                        static const char *const CODE_LANGS[] = {
                            "", "javascript", "typescript", "python", "c", "cpp",
                            "html", "css", "json", "bash", "sql", "markdown", "yaml", "powershell"
                        };
                        static const wchar_t *const CODE_LANG_LABELS[] = {
                            L"Plain text", L"javascript", L"typescript", L"python", L"c", L"cpp",
                            L"html", L"css", L"json", L"bash", L"sql", L"markdown", L"yaml", L"powershell"
                        };
                        const size_t nlangs = sizeof(CODE_LANGS) / sizeof(CODE_LANGS[0]);
                        size_t fence_line = hb->byte_offset;
                        char cur_lang[32];
                        strncpy(cur_lang, ed->blocks[hb->block_idx].code_lang, sizeof(cur_lang) - 1);
                        cur_lang[sizeof(cur_lang) - 1] = '\0';
                        size_t cur_lang_len = strlen(cur_lang);

                        POINT pt = { hb->rc.left, hb->rc.bottom };
                        ClientToScreen(hwnd, &pt);

                        HMENU hmenu = CreatePopupMenu();
                        if (!hmenu) return 0;
                        for (size_t k = 0; k < nlangs; k++) {
                            size_t kl = strlen(CODE_LANGS[k]);
                            bool is_cur = (kl == cur_lang_len) &&
                                          (kl == 0 || mp_ascii_ncasecmp(cur_lang, CODE_LANGS[k], kl) == 0);
                            AppendMenuW(hmenu, MF_STRING | (is_cur ? MF_CHECKED : MF_UNCHECKED),
                                        (UINT_PTR)(k + 1), CODE_LANG_LABELS[k]);
                        }
                        UINT cmd = (UINT)TrackPopupMenuEx(
                            hmenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON,
                            pt.x, pt.y, hwnd, NULL);
                        DestroyMenu(hmenu);

                        if (cmd >= 1 && (size_t)(cmd - 1) < nlangs && fence_line < ed->line_count) {
                            const char *new_lang = CODE_LANGS[cmd - 1];
                            size_t new_lang_len = strlen(new_lang);
                            size_t ls = ed->line_starts[fence_line];
                            size_t le = editor_line_end_lf(ed, fence_line);
                            MpFence fence;
                            if (mp_is_fence_open(ed->text + ls, le - ls, &fence)) {
                                size_t p = 0;
                                while (ls + p < le && ed->text[ls + p] == ' ') p++;
                                p += fence.len;
                                size_t info_start = ls + p;
                                size_t new_a = ed->anchor;
                                size_t new_c = ed->caret;
                                adjust_offset_for_edit(&new_a, info_start, le, new_lang_len);
                                adjust_offset_for_edit(&new_c, info_start, le, new_lang_len);
                                editor_apply_edit(ed, info_start, le, new_lang, new_lang_len,
                                                  new_a, new_c, true, false, false);
                            }
                        }
                        return 0;
                    }
                    if (hb->kind == MP_HIT_CHECKBOX && hb->byte_offset < ed->len) {
                        char next_ch = (ed->text[hb->byte_offset] == ' ') ? 'x' : ' ';
                        editor_apply_edit(ed, hb->byte_offset, hb->byte_offset + 1,
                                          &next_ch, 1, ed->anchor, ed->caret, true, false, false);
                        return 0;
                    }
                    if (hb->kind == MP_HIT_LINK && ctrl && hb->uri_safe && ed->cbs.on_link_clicked) {
                        char *href = mp_strdup_n(ed->text + hb->href_start, hb->href_end - hb->href_start);
                        if (href) {
                            ed->cbs.on_link_clicked(ed->cbs.user_data, href);
                            free(href);
                        }
                        return 0;
                    }
                    if (hb->kind == MP_HIT_GHOST_ROW || hb->kind == MP_HIT_GHOST_COL) {
                        ed->ghost_active    = true;
                        ed->ghost_block_idx = hb->block_idx;
                        ed->ghost_is_col    = (hb->kind == MP_HIT_GHOST_COL);
                        ed->ghost_row       = hb->row;
                        ed->ghost_col       = hb->col;
                        ed->caret_visible   = true;
                        editor_invalidate(ed);
                        return 0;
                    }
                    if (hb->kind == MP_HIT_LIVE_CELL) {
                        size_t idn = hb->id_end - hb->id_start;
                        if (idn < sizeof(ed->pending_live_id)) {
                            memcpy(ed->pending_live_id, ed->text + hb->id_start, idn);
                            ed->pending_live_id[idn] = '\0';
                            ed->pending_live_click = true;
                        }
                        editor_set_selection_internal(ed, hb->byte_offset, hb->byte_end, false, false);
                        ed->mouse_dragging = true;
                        SetCapture(hwnd);
                        return 0;
                    }
                    if (hb->kind == MP_HIT_TABLE_CELL) {
                        size_t off = editor_hit_test_offset(ed, x, y);
                        if (off < hb->byte_offset) off = hb->byte_offset;
                        if (off > hb->byte_end)    off = hb->byte_end;
                        editor_set_selection_internal(ed, shift ? ed->anchor : off, off, false, false);
                        ed->mouse_dragging = true;
                        SetCapture(hwnd);
                        return 0;
                    }
                }
            }

            DWORD now = GetTickCount();
            int dx = x - ed->last_click_pt.x;
            int dy = y - ed->last_click_pt.y;
            if ((now - ed->last_click_tick) <= GetDoubleClickTime() &&
                dx * dx + dy * dy <= 25) {
                ed->click_count++;
            } else {
                ed->click_count = 1;
            }
            ed->last_click_tick = now;
            ed->last_click_pt.x = x;
            ed->last_click_pt.y = y;

            size_t off = editor_hit_test_offset(ed, x, y);
            if (ed->click_count == 2) {
                size_t ws = find_word_left(ed->text ? ed->text : "", off);
                size_t we = find_word_right(ed->text ? ed->text : "", ed->len, off);
                editor_set_selection_internal(ed, ws, we, false, false);
            } else if (ed->click_count >= 3) {
                size_t li = editor_line_of_offset(ed, off);
                size_t ls = (ed->mode == MP_MODE_FORMATTED)
                            ? editor_line_content_offset(ed, li) : ed->line_starts[li];
                size_t le = editor_line_end_lf(ed, li);
                editor_set_selection_internal(ed, ls, le, false, false);
                ed->click_count = 0;
            } else {
                editor_set_selection_internal(ed, shift ? ed->anchor : off, off, false, false);
                ed->mouse_dragging = true;
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);
            if (!ed->tracking_mouse) {
                TRACKMOUSEEVENT tme;
                memset(&tme, 0, sizeof(tme));
                tme.cbSize    = sizeof(tme);
                tme.dwFlags   = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (TrackMouseEvent(&tme)) ed->tracking_mouse = true;
            }
            if (ed->mouse_dragging) {
                ed->pending_live_click = false;
                size_t off = editor_hit_test_offset(ed, x, y);
                if (off != ed->caret) {
                    editor_set_selection_internal(ed, ed->anchor, off, false, true);
                }
                return 0;
            }
            bool hand = false;
            bool new_hover_code = false;
            size_t new_hover_idx = 0;
            bool new_hover_copy = false;
            bool new_hover_lang = false;
            if (ed->mode == MP_MODE_FORMATTED) {
                for (size_t i = 0; i < ed->hitbox_count; i++) {
                    const MpHitbox *hb = &ed->hitboxes[i];
                    if (x >= hb->rc.left && x < hb->rc.right && y >= hb->rc.top && y < hb->rc.bottom) {
                        if (hb->kind == MP_HIT_CODE_COPY) {
                            new_hover_code = true;
                            new_hover_idx  = hb->block_idx;
                            new_hover_copy = true;
                            hand = true;
                        } else if (hb->kind == MP_HIT_CODE_LANG) {
                            new_hover_code = true;
                            new_hover_idx  = hb->block_idx;
                            new_hover_lang = true;
                            hand = true;
                        } else if (hb->kind == MP_HIT_CODE_BOX) {
                            new_hover_code = true;
                            new_hover_idx  = hb->block_idx;
                        } else if (hb->kind == MP_HIT_CHECKBOX || hb->kind == MP_HIT_LIVE_CELL ||
                                   hb->kind == MP_HIT_GHOST_ROW || hb->kind == MP_HIT_GHOST_COL ||
                                   (hb->kind == MP_HIT_LINK && (GetKeyState(VK_CONTROL) & 0x8000))) {
                            hand = true;
                        }
                    }
                }
            }
            if (new_hover_code != ed->has_hover_code_block ||
                (new_hover_code && new_hover_idx != ed->hover_code_block_idx) ||
                new_hover_copy != ed->hover_code_copy ||
                new_hover_lang != ed->hover_code_lang) {
                ed->has_hover_code_block = new_hover_code;
                ed->hover_code_block_idx = new_hover_idx;
                ed->hover_code_copy      = new_hover_copy;
                ed->hover_code_lang      = new_hover_lang;
                editor_invalidate(ed);
            }
            SetCursor(LoadCursorW(NULL, hand ? (LPCWSTR)(ULONG_PTR)IDC_HAND : (LPCWSTR)(ULONG_PTR)IDC_IBEAM));
            return 0;
        }

        case WM_MOUSELEAVE:
            ed->tracking_mouse = false;
            if (ed->has_hover_code_block || ed->hover_code_copy || ed->hover_code_lang) {
                ed->has_hover_code_block = false;
                ed->hover_code_copy      = false;
                ed->hover_code_lang      = false;
                editor_invalidate(ed);
            }
            return 0;

        case WM_LBUTTONUP:
            if (ed->mouse_dragging) {
                ed->mouse_dragging = false;
                ReleaseCapture();
            }
            if (ed->pending_live_click && ed->pending_live_id[0] && ed->cbs.on_live_cell_clicked) {
                char id_copy[96];
                strcpy(id_copy, ed->pending_live_id);
                ed->pending_live_click = false;
                ed->pending_live_id[0] = '\0';
                ed->cbs.on_live_cell_clicked(ed->cbs.user_data, id_copy);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) return TRUE;
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) {
                if (ed->cbs.on_zoom) ed->cbs.on_zoom(ed->cbs.user_data, (delta > 0) ? 10 : -10);
                return 0;
            }
            int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
            int step = lh * 3;
            int ny = ed->scroll_y - (delta * step) / WHEEL_DELTA;
            int max_sy = (ed->total_h > ed->client_h) ? (ed->total_h - ed->client_h) : 0;
            if (ny < 0) ny = 0;
            if (ny > max_sy) ny = max_sy;
            if (ny != ed->scroll_y) {
                ed->scroll_y = ny;
                editor_update_scrollbars(ed);
                if (ed->cbs.on_scroll) ed->cbs.on_scroll(ed->cbs.user_data);
                editor_invalidate(ed);
            }
            return 0;
        }

        case WM_MOUSEHWHEEL: {
            if (ed->mode == MP_MODE_RAW && !ed->word_wrap) {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                int nx = ed->scroll_x + (delta * ed->raw_char_w * 4) / WHEEL_DELTA;
                int max_sx = (ed->max_line_w > ed->client_w) ? (ed->max_line_w - ed->client_w) : 0;
                if (nx < 0) nx = 0;
                if (nx > max_sx) nx = max_sx;
                if (nx != ed->scroll_x) {
                    ed->scroll_x = nx;
                    editor_update_scrollbars(ed);
                    editor_invalidate(ed);
                }
            }
            return 0;
        }

        case WM_VSCROLL: {
            SCROLLINFO si;
            memset(&si, 0, sizeof(si));
            si.cbSize = sizeof(si);
            si.fMask  = SIF_ALL;
            GetScrollInfo(hwnd, SB_VERT, &si);
            int ny = si.nPos;
            int lh = (ed->mode == MP_MODE_RAW) ? ed->raw_line_h : ed->body_line_h;
            switch (LOWORD(wParam)) {
                case SB_LINEUP:        ny -= lh; break;
                case SB_LINEDOWN:      ny += lh; break;
                case SB_PAGEUP:        ny -= (int)si.nPage; break;
                case SB_PAGEDOWN:      ny += (int)si.nPage; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: ny = si.nTrackPos; break;
                case SB_TOP:           ny = 0; break;
                case SB_BOTTOM:        ny = ed->total_h; break;
                default: break;
            }
            int max_sy = (ed->total_h > ed->client_h) ? (ed->total_h - ed->client_h) : 0;
            if (ny < 0) ny = 0;
            if (ny > max_sy) ny = max_sy;
            if (ny != ed->scroll_y) {
                ed->scroll_y = ny;
                editor_update_scrollbars(ed);
                if (ed->cbs.on_scroll) ed->cbs.on_scroll(ed->cbs.user_data);
                editor_invalidate(ed);
            }
            return 0;
        }

        case WM_HSCROLL: {
            SCROLLINFO si;
            memset(&si, 0, sizeof(si));
            si.cbSize = sizeof(si);
            si.fMask  = SIF_ALL;
            GetScrollInfo(hwnd, SB_HORZ, &si);
            int nx = si.nPos;
            switch (LOWORD(wParam)) {
                case SB_LINELEFT:      nx -= ed->raw_char_w * 4; break;
                case SB_LINERIGHT:     nx += ed->raw_char_w * 4; break;
                case SB_PAGELEFT:      nx -= (int)si.nPage; break;
                case SB_PAGERIGHT:     nx += (int)si.nPage; break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: nx = si.nTrackPos; break;
                default: break;
            }
            int max_sx = (ed->max_line_w > ed->client_w) ? (ed->max_line_w - ed->client_w) : 0;
            if (nx < 0) nx = 0;
            if (nx > max_sx) nx = max_sx;
            if (nx != ed->scroll_x) {
                ed->scroll_x = nx;
                editor_update_scrollbars(ed);
                editor_invalidate(ed);
            }
            return 0;
        }

        case WM_NCDESTROY:
            KillTimer(hwnd, MP_CARET_TIMER_ID);
            editor_free_backbuffer(ed);
            ed->hwnd = NULL;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

/* ============================================================================
 * Public Lifecycle & Configuration API
 * ============================================================================ */

bool mp_editor_register_class(HINSTANCE hinst) {
    if (g_editor_class_registered) return true;
    if (!g_cf_html) g_cf_html = RegisterClipboardFormatW(L"HTML Format");

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = editor_wndproc;
    wc.hInstance     = hinst;
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)(ULONG_PTR)IDC_IBEAM);
    wc.lpszClassName = MP_EDITOR_CLASS;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    g_editor_class_registered = true;
    return true;
}

MpEditorView *mp_editor_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                               const MpFonts *fonts, const MpEditorCallbacks *cbs) {
    if (!mp_editor_register_class(hinst)) return NULL;
    MpEditorView *ed = (MpEditorView *)calloc(1, sizeof(MpEditorView));
    if (!ed) return NULL;

    ed->hinst = hinst;
    if (pal) ed->pal = *pal;
    else mp_theme_get_palette(MP_THEME_LIGHT, &ed->pal);
    ed->fonts = fonts;
    if (cbs) ed->cbs = *cbs;

    ed->mode = MP_MODE_FORMATTED;
    ed->word_wrap = true;
    ed->preferred_x = -1;
    ed->undo_group_closed = true;
    ed->text = mp_strdup("");
    ed->cap  = 1;
    ed->len  = 0;
    ed->edit_gen = 1;
    editor_rebuild_lines(ed);
    ed->blocks_dirty = true;
    ed->layout_dirty = true;

    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    ed->hwnd = CreateWindowExW(0, MP_EDITOR_CLASS, L"", style,
                               0, 0, 100, 100, parent, NULL, hinst, ed);
    if (!ed->hwnd) {
        mp_editor_destroy(ed);
        return NULL;
    }

    ed->dpi = mp_os_get_dpi(ed->hwnd);
    editor_refresh_metrics(ed);
    editor_ensure_layout(ed);
    return ed;
}

void mp_editor_destroy(MpEditorView *ed) {
    if (!ed) return;
    if (ed->hwnd && IsWindow(ed->hwnd)) {
        DestroyWindow(ed->hwnd); /* triggers WM_NCDESTROY -> frees GDI backbuffer */
    }
    editor_free_backbuffer(ed);
    editor_clear_history(ed);
    free(ed->undo_stack);
    free(ed->redo_stack);
    free(ed->text);
    free(ed->line_starts);
    free(ed->blocks);
    free(ed->find_matches);
    free(ed->hitboxes);
    free(ed->painted_lines);
    free(ed->raw_wrap_y);
    free(ed);
}

HWND mp_editor_hwnd(const MpEditorView *ed) {
    return ed ? ed->hwnd : NULL;
}

void mp_editor_set_theme(MpEditorView *ed, const MpPalette *pal, const MpFonts *fonts) {
    if (!ed) return;
    if (pal) ed->pal = *pal;
    if (fonts) ed->fonts = fonts;
    ed->dpi = ed->hwnd ? mp_os_get_dpi(ed->hwnd) : 96;
    if (ed->hwnd) mp_os_apply_dark_scrollbars(ed->hwnd, ed->pal.is_dark);
    editor_refresh_metrics(ed);
    ed->layout_dirty = true;
    editor_ensure_layout(ed);
    editor_invalidate(ed);
}

/* ============================================================================
 * Document Load, Save, Mode & Metrics API
 * ============================================================================ */

bool mp_editor_set_body(MpEditorView *ed, const char *utf8, size_t len, MpEditorMode mode) {
    if (!ed) return false;
    if (!utf8) { utf8 = ""; len = 0; }
    if (len > 0 && !mp_utf8_validate((const uint8_t *)utf8, len)) return false;

    /* Detect & strip UTF-8 BOM */
    bool bom = false;
    if (len >= 3 && (uint8_t)utf8[0] == 0xEF && (uint8_t)utf8[1] == 0xBB && (uint8_t)utf8[2] == 0xBF) {
        bom = true;
        utf8 += 3;
        len  -= 3;
    }

    /* Detect CRLF */
    bool crlf = false;
    for (size_t i = 0; i + 1 < len; i++) {
        if (utf8[i] == '\r' && utf8[i + 1] == '\n') { crlf = true; break; }
    }

    size_t lf_len = 0;
    char *lf = normalize_to_lf(utf8, len, &lf_len);
    if (!lf) return false;

    free(ed->text);
    ed->text         = lf;
    ed->len          = lf_len;
    ed->cap          = lf_len + 1;
    ed->has_bom      = bom;
    ed->use_crlf     = crlf;
    ed->mode         = mode;
    ed->anchor       = 0;
    ed->caret        = 0;
    ed->preferred_x  = -1;
    ed->scroll_x     = 0;
    ed->scroll_y     = 0;
    ed->ghost_active = false;
    ed->has_hover_code_block = false;
    ed->hover_code_copy = false;
    ed->hover_code_lang = false;
    ed->find_count   = 0;
    ed->find_current = -1;
    ed->edit_gen++;

    /* CRITICAL INVARIANT: clear & close undo group so first Ctrl+Z NEVER wipes a loaded file! */
    editor_clear_history(ed);

    editor_rebuild_lines(ed);
    ed->blocks_dirty = true;
    ed->layout_dirty = true;
    editor_ensure_layout(ed);
    if (mode == MP_MODE_FORMATTED && ed->line_count > 0) {
        size_t init_pos = editor_line_content_offset(ed, 0);
        ed->anchor = init_pos;
        ed->caret  = init_pos;
    }
    editor_invalidate(ed);
    return true;
}

MpEditorMode mp_editor_mode(const MpEditorView *ed) {
    return ed ? ed->mode : MP_MODE_FORMATTED;
}

bool mp_editor_switch_mode(MpEditorView *ed, MpEditorMode mode) {
    if (!ed) return false;
    if (ed->mode == mode) return true;

    size_t top_line = editor_top_visible_line(ed);
    ed->mode = mode;
    ed->undo_group_closed = true;
    ed->ghost_active = false;
    ed->has_hover_code_block = false;
    ed->hover_code_copy = false;
    ed->hover_code_lang = false;
    ed->scroll_x = 0;
    ed->blocks_dirty = true;
    ed->layout_dirty = true;
    editor_ensure_layout(ed);

    if (mode == MP_MODE_FORMATTED && ed->line_count > 0) {
        size_t old_anchor = ed->anchor;
        size_t old_caret  = ed->caret;
        size_t c_line = editor_line_of_offset(ed, ed->caret);
        size_t c_off  = editor_line_content_offset(ed, c_line);
        if (ed->caret < c_off) ed->caret = c_off;
        size_t a_line = editor_line_of_offset(ed, ed->anchor);
        size_t a_off  = editor_line_content_offset(ed, a_line);
        if (ed->anchor < a_off) ed->anchor = a_off;
        if ((ed->anchor != old_anchor || ed->caret != old_caret) && ed->cbs.on_selection) {
            ed->cbs.on_selection(ed->cbs.user_data);
        }
    }

    /* Restore scroll position smoothly to the same source line */
    int target_y = editor_y_of_line(ed, top_line) - editor_pad_y(ed);
    int max_sy = (ed->total_h > ed->client_h) ? (ed->total_h - ed->client_h) : 0;
    if (target_y < 0) target_y = 0;
    if (target_y > max_sy) target_y = max_sy;
    ed->scroll_y = target_y;
    editor_update_scrollbars(ed);
    editor_invalidate(ed);
    return true;
}

bool mp_editor_word_wrap(const MpEditorView *ed) {
    return ed ? ed->word_wrap : true;
}

void mp_editor_set_word_wrap(MpEditorView *ed, bool wrap) {
    if (!ed || ed->word_wrap == wrap) return;
    ed->word_wrap = wrap;
    ed->scroll_x = 0;
    ed->layout_dirty = true;
    editor_ensure_layout(ed);
    editor_invalidate(ed);
}

bool mp_editor_has_bom(const MpEditorView *ed) {
    return ed ? ed->has_bom : false;
}

bool mp_editor_use_crlf(const MpEditorView *ed) {
    return ed ? ed->use_crlf : false;
}

int mp_editor_scrollbar_width(const MpEditorView *ed) {
    if (!ed || !ed->hwnd) return 0;
    if (ed->total_h > ed->client_h) return GetSystemMetrics(SM_CXVSCROLL);
    return 0;
}

char *mp_editor_get_body(MpEditorView *ed, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!ed) return NULL;
    MpBuf b;
    mp_buf_init(&b);
    size_t extra = (ed->has_bom ? 3u : 0u) + ed->len + (ed->use_crlf ? ed->line_count : 0u);
    if (!mp_buf_reserve(&b, extra + 1)) return NULL;
    if (ed->has_bom) mp_buf_push_bytes(&b, "\xEF\xBB\xBF", 3);
    if (!ed->use_crlf) {
        if (ed->len > 0) mp_buf_push_bytes(&b, ed->text, ed->len);
    } else {
        const char *s = ed->text ? ed->text : "";
        size_t pos = 0;
        while (pos < ed->len) {
            const char *nl = (const char *)memchr(s + pos, '\n', ed->len - pos);
            if (!nl) {
                mp_buf_push_bytes(&b, s + pos, ed->len - pos);
                break;
            }
            size_t chunk = (size_t)(nl - (s + pos));
            if (chunk > 0) mp_buf_push_bytes(&b, s + pos, chunk);
            mp_buf_push_bytes(&b, "\r\n", 2);
            pos += chunk + 1;
        }
    }
    if (b.oom) { mp_buf_free(&b); return NULL; }
    if (!b.data) {
        char *empty = mp_strdup("");
        if (out_len) *out_len = 0;
        return empty;
    }
    return mp_buf_detach(&b, out_len);
}

size_t mp_editor_get_body_byte_len(const MpEditorView *ed) {
    if (!ed) return 0;
    size_t n = ed->len + (ed->has_bom ? 3u : 0u);
    if (ed->use_crlf && ed->line_count > 1) {
        n += (ed->line_count - 1u);
    }
    return n;
}

/* ============================================================================
 * Formatted Visible-Text Projection (Shared by Status Metrics & Formatted Find)
 * ============================================================================ */

typedef struct {
    MpBuf   text;
    size_t *lf_start;
    size_t *lf_end;
    size_t  map_cap;
    bool    track_map;
    bool    oom;
} MpVisTextMap;

static void vis_map_init(MpVisTextMap *m, bool track_map) {
    memset(m, 0, sizeof(*m));
    mp_buf_init(&m->text);
    m->track_map = track_map;
}

static void vis_map_free(MpVisTextMap *m) {
    mp_buf_free(&m->text);
    free(m->lf_start);
    free(m->lf_end);
    memset(m, 0, sizeof(*m));
}

static bool vis_map_push(MpVisTextMap *m, char ch, size_t lf_s, size_t lf_e) {
    if (m->oom) return false;
    if (!mp_buf_push_char(&m->text, ch)) {
        m->oom = true;
        return false;
    }
    if (m->track_map) {
        size_t idx = m->text.len - 1;
        if (idx >= m->map_cap) {
            size_t ncap = m->map_cap ? (m->map_cap * 2) : 256;
            while (ncap <= idx) ncap *= 2;
            size_t *ns = (size_t *)realloc(m->lf_start, ncap * sizeof(size_t));
            if (!ns) { m->oom = true; return false; }
            m->lf_start = ns;
            size_t *ne = (size_t *)realloc(m->lf_end, ncap * sizeof(size_t));
            if (!ne) { m->oom = true; return false; }
            m->lf_end = ne;
            m->map_cap = ncap;
        }
        m->lf_start[idx] = lf_s;
        m->lf_end[idx]   = lf_e;
    }
    return true;
}

static void vis_map_push_range(MpVisTextMap *m, const char *buf,
                               size_t s, size_t e, size_t clip_from, size_t clip_to) {
    if (s < clip_from) s = clip_from;
    if (e > clip_to)   e = clip_to;
    for (size_t p = s; p < e; p++) {
        if (!vis_map_push(m, buf[p], p, p + 1)) return;
    }
}

static void vis_map_push_inlines(MpVisTextMap *m, const char *text,
                                 size_t seg_s, size_t seg_e,
                                 size_t clip_from, size_t clip_to) {
    if (seg_e <= seg_s || seg_e <= clip_from || seg_s >= clip_to) return;
    MpVisRun runs[128];
    size_t nruns = parse_vis_inlines(text, seg_s, seg_e - seg_s, 0, runs, 128, 0);
    for (size_t i = 0; i < nruns; i++) {
        const MpVisRun *r = &runs[i];
        if (r->kind == MP_SPAN_IMAGE) continue;
        vis_map_push_range(m, text, r->src_start, r->src_end, clip_from, clip_to);
    }
}

static bool editor_build_visible_text(const MpEditorView *ed, size_t clip_from, size_t clip_to,
                                      bool track_map, MpVisTextMap *out) {
    vis_map_init(out, track_map);
    if (!ed || !ed->text || ed->len == 0) return true;
    if (clip_from > ed->len) clip_from = ed->len;
    if (clip_to   > ed->len) clip_to   = ed->len;
    if (clip_to <= clip_from) return true;

    MpEditorView *mut = (MpEditorView *)ed;
    if (mut->blocks_dirty) editor_rebuild_blocks(mut);

    for (size_t bi = 0; bi < ed->block_count && !out->oom; bi++) {
        const MpVisBlock *b = &ed->blocks[bi];
        if (b->src_end < clip_from) continue;
        if (b->src_start > clip_to) break;

        switch (b->kind) {
            case MP_VBLK_BLANK:
            case MP_VBLK_HR:
                break;

            case MP_VBLK_HEADING:
            case MP_VBLK_BLOCKQUOTE:
            case MP_VBLK_LIST_ITEM:
            case MP_VBLK_PARAGRAPH:
                vis_map_push_inlines(out, ed->text, b->content_offset, b->src_end, clip_from, clip_to);
                break;

            case MP_VBLK_CODE: {
                size_t first_cl = (b->fence_char != '\0') ? (b->line_start + 1) : b->line_start;
                size_t last_cl  = (b->line_end > b->line_start) ? b->line_end : b->line_start;
                bool empty_fenced = false;
                if (b->fence_char != '\0' && b->line_end >= first_cl) {
                    size_t cls = ed->line_starts[b->line_end];
                    size_t cle = editor_line_end_lf(ed, b->line_end);
                    MpFence f = { b->fence_char, b->fence_len };
                    if (mp_is_fence_close(ed->text + cls, cle - cls, f)) {
                        if (b->line_end == first_cl) empty_fenced = true;
                        else last_cl = b->line_end - 1;
                    }
                }
                if (!empty_fenced) {
                    for (size_t li = first_cl; li <= last_cl && li < ed->line_count && !out->oom; li++) {
                        size_t ls = ed->line_starts[li];
                        size_t le = editor_line_end_lf(ed, li);
                        size_t code_ls = ls;
                        if (b->fence_char == '\0' && le - ls >= 4 && memcmp(ed->text + ls, "    ", 4) == 0) {
                            code_ls = ls + 4;
                        }
                        vis_map_push_range(out, ed->text, code_ls, le, clip_from, clip_to);
                        if (li < last_cl && le >= clip_from && le < clip_to) {
                            vis_map_push(out, '\n', le, le + 1);
                        }
                    }
                }
                break;
            }

            case MP_VBLK_TABLE: {
                size_t cell_s[32], cell_e[32];
                for (size_t li = b->line_start; li <= b->line_end && li < ed->line_count && !out->oom; li++) {
                    if (li == b->line_start + 1) continue; /* skip delimiter row */
                    size_t ls = ed->line_starts[li];
                    size_t le = editor_line_end_lf(ed, li);
                    if (b->table_cols > 0 && b->table_cols <= 32) {
                        size_t ncols = locate_table_row_cells(ed->text, ls, le, b->table_cols, cell_s, cell_e);
                        for (size_t c = 0; c < ncols && !out->oom; c++) {
                            if (c > 0 && cell_s[c] > clip_from && cell_e[c - 1] < clip_to) {
                                vis_map_push(out, '\t', cell_e[c - 1], cell_s[c]);
                            }
                            vis_map_push_inlines(out, ed->text, cell_s[c], cell_e[c], clip_from, clip_to);
                        }
                    } else {
                        vis_map_push_inlines(out, ed->text, ls, le, clip_from, clip_to);
                    }
                    bool has_next_row = (li + 1 <= b->line_end && li + 1 != b->line_start + 1) ||
                                        (li + 2 <= b->line_end && li + 1 == b->line_start + 1);
                    if (has_next_row && le >= clip_from && le < clip_to) {
                        vis_map_push(out, '\n', le, le + 1);
                    }
                }
                break;
            }

            case MP_VBLK_HTML: {
                for (size_t li = b->line_start; li <= b->line_end && li < ed->line_count && !out->oom; li++) {
                    size_t ls = ed->line_starts[li];
                    size_t le = editor_line_end_lf(ed, li);
                    vis_map_push_range(out, ed->text, ls, le, clip_from, clip_to);
                    if (li < b->line_end && le >= clip_from && le < clip_to) {
                        vis_map_push(out, '\n', le, le + 1);
                    }
                }
                break;
            }
        }

        if (bi + 1 < ed->block_count && b->src_end >= clip_from && b->src_end < clip_to) {
            vis_map_push(out, '\n', b->src_end, b->src_end + 1);
        }
    }

    return !out->oom;
}

void mp_editor_get_status(const MpEditorView *ed, MpEditorStatus *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!ed) return;

    MpEditorView *mut = (MpEditorView *)ed;
    if (mut->stats_gen != ed->edit_gen || mut->stats_mode != ed->mode) {
        if (ed->mode == MP_MODE_FORMATTED) {
            MpVisTextMap vm;
            if (editor_build_visible_text(ed, 0, ed->len, false, &vm)) {
                mut->cached_stats = mp_text_stats(vm.text.data ? vm.text.data : "", vm.text.len);
            } else {
                mut->cached_stats = mp_text_stats(ed->text ? ed->text : "", ed->len);
            }
            vis_map_free(&vm);
        } else {
            mut->cached_stats = mp_text_stats(ed->text ? ed->text : "", ed->len);
        }
        mut->stats_gen  = ed->edit_gen;
        mut->stats_mode = ed->mode;
    }
    out->chars = ed->cached_stats.chars;
    out->words = ed->cached_stats.words;
    out->lines = ed->cached_stats.lines;

    /* 1-based caret line/column: visible codepoints from c_off in Formatted, raw in Raw */
    size_t line = editor_line_of_offset(ed, ed->caret);
    out->caret_line = line + 1;
    size_t ls = ed->line_starts[line];
    if (ed->mode == MP_MODE_FORMATTED) {
        out->caret_col = editor_formatted_vis_col(ed, line, ed->caret) + 1;
    } else {
        size_t col = 1;
        size_t p = ls;
        while (p < ed->caret && p < ed->len) {
            mp_utf8_next(ed->text, ed->caret, &p);
            col++;
        }
        out->caret_col = col;
    }

    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smax > smin) {
        MpTextStats ss;
        if (ed->mode == MP_MODE_FORMATTED) {
            MpVisTextMap svm;
            if (editor_build_visible_text(ed, smin, smax, false, &svm)) {
                ss = mp_text_stats(svm.text.data ? svm.text.data : "", svm.text.len);
            } else {
                ss = mp_text_stats(ed->text + smin, smax - smin);
            }
            vis_map_free(&svm);
        } else {
            ss = mp_text_stats(ed->text + smin, smax - smin);
        }
        out->has_selection = true;
        out->sel_chars     = ss.chars;
        out->sel_words     = ss.words;
        out->sel_lines     = ss.lines;
    }

    /* Inspect active block & inline marks at caret */
    size_t le = editor_line_end_lf(ed, line);
    const char *line_s = (ed->text ? ed->text : "") + ls;
    size_t line_n = le - ls;

    int hl = 0;
    if (scan_atx_heading(line_s, line_n, &hl, NULL)) out->active_heading = hl;
    if (find_enclosing_code_body(ed, ed->caret, NULL, NULL, NULL)) out->in_code_block = true;
    if (find_link_at_offset(ed, ed->caret, NULL)) out->in_link = true;

    size_t bp = 0;
    while (bp < line_n && bp < 3 && line_s[bp] == ' ') bp++;
    if (bp < line_n && line_s[bp] == '>') out->in_blockquote = true;

    MpListKind lk;
    char mk = '-';
    int onum = 0, dp = 0;
    bool chkd = false;
    size_t cbr = 0, ctr = 0;
    if (scan_list_item(line_s, line_n, &lk, &mk, &onum, &chkd, &dp, &cbr, &ctr)) {
        if (lk == MP_LIST_BULLET)  out->in_bullet_list  = true;
        if (lk == MP_LIST_ORDERED) out->in_ordered_list = true;
        if (lk == MP_LIST_TASK)    out->in_task_list    = true;
    }

    if (ed->mode == MP_MODE_FORMATTED) {
        if (ed->blocks_dirty) editor_rebuild_blocks(mut);
        if (ed->block_count > 0) {
            size_t bi = editor_block_of_line(ed, line);
            if (ed->blocks[bi].kind == MP_VBLK_TABLE) out->in_table = true;
            if (ed->blocks[bi].quote_depth > 0) out->in_blockquote = true;
        }
    }

    /* Active inline marks from parsed runs on current line */
    if (!out->in_code_block && line_n > 0) {
        MpVisRun runs[128];
        size_t nr = parse_vis_inlines(ed->text, ls, line_n, 0, runs, 128, 0);
        for (size_t i = 0; i < nr; i++) {
            if (ed->caret >= runs[i].raw_start && ed->caret <= runs[i].raw_end) {
                if (runs[i].marks & MP_MARK_BOLD)      out->is_bold        = true;
                if (runs[i].marks & MP_MARK_ITALIC)    out->is_italic      = true;
                if (runs[i].marks & MP_MARK_UNDERLINE) out->is_underline   = true;
                if (runs[i].marks & MP_MARK_STRIKE)    out->is_strike      = true;
                if (runs[i].marks & MP_MARK_CODE)      out->is_inline_code = true;
                if (runs[i].kind == MP_SPAN_LINK)      out->in_link        = true;
                break;
            }
        }
    }

    out->can_undo = (ed->undo_count > 0);
    out->can_redo = (ed->redo_count > 0);
}

/* ============================================================================
 * Selection, Insertion & Live Links API
 * ============================================================================ */

char *mp_editor_get_selection_text(const MpEditorView *ed, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!ed || !ed->text) return NULL;
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smax <= smin) {
        char *empty = mp_strdup("");
        return empty;
    }
    if (ed->mode == MP_MODE_FORMATTED) {
        MpVisTextMap vm;
        if (editor_build_visible_text(ed, smin, smax, false, &vm)) {
            char *res = vm.text.data ? mp_buf_detach(&vm.text, out_len) : mp_strdup("");
            vis_map_free(&vm);
            return res;
        }
        vis_map_free(&vm);
    }
    char *s = mp_strdup_n(ed->text + smin, smax - smin);
    if (s && out_len) *out_len = smax - smin;
    return s;
}

bool mp_editor_get_selection_range(const MpEditorView *ed, size_t *out_from, size_t *out_to) {
    if (!ed) return false;
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (out_from) *out_from = editor_lf_to_body_offset(ed, smin);
    if (out_to)   *out_to   = editor_lf_to_body_offset(ed, smax);
    return smax > smin;
}

void mp_editor_select_range(MpEditorView *ed, size_t from, size_t to, bool scroll_to_center) {
    if (!ed) return;
    size_t lf_from = editor_body_to_lf_offset(ed, from);
    size_t lf_to   = editor_body_to_lf_offset(ed, to);
    ed->anchor = lf_from;
    ed->caret  = lf_to;
    ed->preferred_x = -1;
    ed->ghost_active = false;
    editor_sync_table_ghost_layout(ed);
    if (ed->cbs.on_selection) ed->cbs.on_selection(ed->cbs.user_data);
    editor_ensure_caret_visible(ed, scroll_to_center);
    editor_invalidate(ed);
}

bool mp_editor_insert_text(MpEditorView *ed, const char *utf8, size_t len, bool append_after_sel) {
    if (!ed) return false;
    if (!utf8) { utf8 = ""; len = 0; }
    if (len > 0 && !mp_utf8_validate((const uint8_t *)utf8, len)) return false;
    size_t lf_len = 0;
    char *lf = normalize_to_lf(utf8, len, &lf_len);
    if (!lf) return false;

    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    bool ok;
    if (append_after_sel) {
        ok = editor_apply_edit(ed, smax, smax, lf, lf_len,
                               smax + lf_len, smax + lf_len, true, false, true);
    } else {
        ok = editor_apply_edit(ed, smin, smax, lf, lf_len,
                               smin + lf_len, smin + lf_len, true, false, true);
    }
    free(lf);
    return ok;
}

bool mp_editor_apply_link(MpEditorView *ed, const char *label, const char *href) {
    if (!ed) return false;
    MpLinkMatch lm;
    bool in_link = find_link_at_offset(ed, ed->caret, &lm);

    size_t rep_from = 0, rep_to = 0;
    char *fallback_label = NULL;
    if (in_link) {
        rep_from = lm.full_start;
        rep_to   = lm.full_end;
        fallback_label = mp_strdup_n(ed->text + lm.label_start, lm.label_end - lm.label_start);
    } else {
        rep_from = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
        rep_to   = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
        fallback_label = mp_strdup_n(ed->text + rep_from, rep_to - rep_from);
    }

    const char *use_label = (label && label[0]) ? label : (fallback_label && fallback_label[0] ? fallback_label : (href ? href : ""));
    MpBuf b;
    mp_buf_init(&b);
    if (!href || !href[0]) {
        mp_buf_push_cstr(&b, use_label);
    } else {
        mp_buf_push_char(&b, '[');
        mp_buf_push_cstr(&b, use_label);
        mp_buf_push_cstr(&b, "](");
        mp_buf_push_cstr(&b, href);
        mp_buf_push_char(&b, ')');
    }

    bool ok = editor_apply_edit(ed, rep_from, rep_to, b.data ? b.data : "", b.len,
                                rep_from + b.len, rep_from + b.len, true, false, false);
    mp_buf_free(&b);
    free(fallback_label);
    return ok;
}

bool mp_editor_get_link_at_caret(const MpEditorView *ed, char **out_label, char **out_href) {
    if (out_label) *out_label = NULL;
    if (out_href)  *out_href  = NULL;
    if (!ed) return false;
    MpLinkMatch lm;
    if (!find_link_at_offset(ed, ed->caret, &lm)) return false;
    if (out_label) *out_label = mp_strdup_n(ed->text + lm.label_start, lm.label_end - lm.label_start);
    if (out_href)  *out_href  = mp_strdup_n(ed->text + lm.href_start,  lm.href_end  - lm.href_start);
    return true;
}

bool mp_editor_update_live_link_text(MpEditorView *ed, const char *link_id, const char *display_text) {
    if (!ed || !link_id || !link_id[0]) return false;
    if (!display_text) display_text = "";

    /* Build exact needle: "](#markpad-cell-<id>)" */
    MpBuf needle;
    mp_buf_init(&needle);
    mp_buf_push_cstr(&needle, "](#markpad-cell-");
    mp_buf_push_cstr(&needle, link_id);
    mp_buf_push_char(&needle, ')');
    if (needle.oom || !needle.data) { mp_buf_free(&needle); return false; }

    size_t disp_len = strlen(display_text);
    bool found_any = false;
    bool changed_any = false;
    size_t search_pos = 0;

    while (search_pos + needle.len <= ed->len) {
        const char *hit = NULL;
        for (size_t i = search_pos; i + needle.len <= ed->len; i++) {
            if (ed->text[i] == ']' && memcmp(ed->text + i, needle.data, needle.len) == 0) {
                hit = ed->text + i;
                break;
            }
        }
        if (!hit) break;
        size_t rb = (size_t)(hit - ed->text);

        /* Scan backward on same line for matching opening '[' */
        size_t line = editor_line_of_offset(ed, rb);
        size_t ls = ed->line_starts[line];
        size_t lb = rb;
        bool found_lb = false;
        while (lb > ls) {
            lb--;
            if (ed->text[lb] == '[') {
                /* Skip escaped \[ (keep scanning left); abort on image ![ */
                if (lb > ls && ed->text[lb - 1] == '\\') continue;
                if (lb > ls && ed->text[lb - 1] == '!') break;
                found_lb = true;
                break;
            }
        }
        if (!found_lb) {
            search_pos = rb + needle.len;
            continue;
        }

        found_any = true;
        size_t label_start = lb + 1;
        size_t old_label_len = rb - label_start;

        if (old_label_len != disp_len ||
            (disp_len > 0 && memcmp(ed->text + label_start, display_text, disp_len) != 0)) {
            size_t new_len = ed->len - old_label_len + disp_len;
            if (!text_reserve(ed, new_len)) { mp_buf_free(&needle); return false; }
            if (old_label_len != disp_len) {
                memmove(ed->text + label_start + disp_len, ed->text + rb, ed->len - rb);
            }
            if (disp_len > 0) {
                memcpy(ed->text + label_start, display_text, disp_len);
            }
            ed->len = new_len;
            ed->text[ed->len] = '\0';

            /* Preserve user's caret, selection, find matches, AND undo/redo byte offsets! */
            adjust_offset_for_edit(&ed->anchor, label_start, rb, disp_len);
            adjust_offset_for_edit(&ed->caret,  label_start, rb, disp_len);
            for (size_t k = 0; k < ed->undo_count; k++) {
                MpUndoOp *u = &ed->undo_stack[k];
                adjust_offset_for_edit(&u->pos,           label_start, rb, disp_len);
                adjust_offset_for_edit(&u->before_anchor, label_start, rb, disp_len);
                adjust_offset_for_edit(&u->before_caret,  label_start, rb, disp_len);
                adjust_offset_for_edit(&u->after_anchor,  label_start, rb, disp_len);
                adjust_offset_for_edit(&u->after_caret,   label_start, rb, disp_len);
            }
            for (size_t k = 0; k < ed->redo_count; k++) {
                MpUndoOp *r = &ed->redo_stack[k];
                adjust_offset_for_edit(&r->pos,           label_start, rb, disp_len);
                adjust_offset_for_edit(&r->before_anchor, label_start, rb, disp_len);
                adjust_offset_for_edit(&r->before_caret,  label_start, rb, disp_len);
                adjust_offset_for_edit(&r->after_anchor,  label_start, rb, disp_len);
                adjust_offset_for_edit(&r->after_caret,   label_start, rb, disp_len);
            }
            if (ed->find_count > 0) {
                for (size_t k = 0; k < ed->find_count; k++) {
                    adjust_offset_for_edit(&ed->find_matches[k].start, label_start, rb, disp_len);
                    adjust_offset_for_edit(&ed->find_matches[k].end,   label_start, rb, disp_len);
                }
            }
            changed_any = true;
            search_pos = label_start + disp_len + needle.len;
        } else {
            search_pos = rb + needle.len;
        }
    }

    mp_buf_free(&needle);
    if (changed_any) {
        ed->edit_gen++;
        ed->undo_group_closed = true;
        editor_rebuild_lines(ed);
        ed->blocks_dirty = true;
        ed->layout_dirty = true;
        editor_ensure_layout(ed);
        if (ed->cbs.on_change) ed->cbs.on_change(ed->cbs.user_data);
        editor_invalidate(ed);
    }
    return found_any;
}

/* ============================================================================
 * Undo / Redo / Select All / Clipboard API
 * ============================================================================ */

void mp_editor_undo(MpEditorView *ed) {
    if (!ed || ed->undo_count == 0) return;
    MpUndoOp op = ed->undo_stack[--ed->undo_count];

    size_t from = op.pos;
    size_t to   = op.pos + op.inserted_len;
    if (from > ed->len) from = ed->len;
    if (to > ed->len) to = ed->len;

    if (editor_apply_edit(ed, from, to, op.removed ? op.removed : "", op.removed_len,
                          op.before_anchor, op.before_caret, false, false, true)) {
        if (!undo_stack_push(&ed->redo_stack, &ed->redo_count, &ed->redo_cap, &op)) {
            undo_op_free(&op);
        }
    } else {
        undo_op_free(&op);
    }
}

void mp_editor_redo(MpEditorView *ed) {
    if (!ed || ed->redo_count == 0) return;
    MpUndoOp op = ed->redo_stack[--ed->redo_count];

    size_t from = op.pos;
    size_t to   = op.pos + op.removed_len;
    if (from > ed->len) from = ed->len;
    if (to > ed->len) to = ed->len;

    if (editor_apply_edit(ed, from, to, op.inserted ? op.inserted : "", op.inserted_len,
                          op.after_anchor, op.after_caret, false, false, true)) {
        if (!undo_stack_push(&ed->undo_stack, &ed->undo_count, &ed->undo_cap, &op)) {
            undo_op_free(&op);
        }
    } else {
        undo_op_free(&op);
    }
}

void mp_editor_select_all(MpEditorView *ed) {
    if (!ed) return;
    editor_set_selection_internal(ed, 0, ed->len, false, false);
}

static void editor_copy_utf8_to_clipboard(MpEditorView *ed, const char *utf8, size_t len) {
    if (!ed || !ed->hwnd) return;
    if (!utf8) len = 0;

    /* Convert LF -> CRLF for Windows clipboard apps */
    MpBuf crlf;
    mp_buf_init(&crlf);
    for (size_t i = 0; i < len; i++) {
        if (utf8[i] == '\n') mp_buf_push_bytes(&crlf, "\r\n", 2);
        else mp_buf_push_char(&crlf, utf8[i]);
    }
    if (crlf.oom) { mp_buf_free(&crlf); return; }

    size_t wlen = 0;
    uint16_t *wbuf = mp_utf8_to_utf16(crlf.data ? crlf.data : "", crlf.len, &wlen);
    mp_buf_free(&crlf);
    if (!wbuf) return;

    if (OpenClipboard(ed->hwnd)) {
        EmptyClipboard();
        HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, (wlen + 1) * sizeof(uint16_t));
        if (hmem) {
            void *dst = GlobalLock(hmem);
            if (dst) {
                memcpy(dst, wbuf, (wlen + 1) * sizeof(uint16_t));
                GlobalUnlock(hmem);
                if (!SetClipboardData(CF_UNICODETEXT, hmem)) GlobalFree(hmem);
            } else {
                GlobalFree(hmem);
            }
        }
        CloseClipboard();
    }
    free(wbuf);
}

void mp_editor_copy(MpEditorView *ed) {
    if (!ed || !ed->hwnd) return;
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smax <= smin) return;
    editor_copy_utf8_to_clipboard(ed, ed->text + smin, smax - smin);
}

void mp_editor_cut(MpEditorView *ed) {
    if (!ed) return;
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    if (smax <= smin) return;
    mp_editor_copy(ed);
    editor_apply_edit(ed, smin, smax, "", 0, smin, smin, true, false, true);
}

static const char *mem_find_sub(const char *hay, size_t hay_len, const char *ndl, size_t ndl_len) {
    if (!hay || !ndl || ndl_len == 0 || ndl_len > hay_len) return NULL;
    for (size_t i = 0; i + ndl_len <= hay_len; i++) {
        if (hay[i] == ndl[0] && memcmp(hay + i, ndl, ndl_len) == 0) return hay + i;
    }
    return NULL;
}

static bool extract_cf_html_fragment(const char *raw, size_t len, const char **out_p, size_t *out_n) {
    /* Strictly len-bounded search (never strlen/strstr on untrusted GlobalLock!) */
    const char *sf = mem_find_sub(raw, len, "<!--StartFragment-->", 20);
    if (sf) {
        size_t after_sf = (size_t)(sf - raw) + 20;
        const char *ef = mem_find_sub(raw + after_sf, len - after_sf, "<!--EndFragment-->", 18);
        if (ef && ef > sf + 20) {
            *out_p = sf + 20;
            *out_n = (size_t)(ef - (sf + 20));
            return true;
        }
    }
    const char *lt = (const char *)memchr(raw, '<', len);
    if (lt) {
        *out_p = lt;
        *out_n = len - (size_t)(lt - raw);
        return true;
    }
    return false;
}

void mp_editor_paste(MpEditorView *ed) {
    if (!ed || !ed->hwnd) return;
    if (!g_cf_html) g_cf_html = RegisterClipboardFormatW(L"HTML Format");
    if (!OpenClipboard(ed->hwnd)) return;

    char *paste_u8 = NULL;
    size_t paste_len = 0;

    /* Prefer CF_HTML normalized via mp_html_to_markdown (VS Code & browsers) in Formatted mode */
    if (ed->mode == MP_MODE_FORMATTED && g_cf_html && IsClipboardFormatAvailable(g_cf_html)) {
        HANDLE h = GetClipboardData(g_cf_html);
        if (h) {
            SIZE_T cap_b = GlobalSize(h);
            const char *raw = (cap_b > 0) ? (const char *)GlobalLock(h) : NULL;
            if (raw) {
                const char *nul = (const char *)memchr(raw, '\0', (size_t)cap_b);
                size_t rlen = nul ? (size_t)(nul - raw) : (size_t)cap_b;
                const char *frag = NULL;
                size_t flen = 0;
                if (extract_cf_html_fragment(raw, rlen, &frag, &flen) && flen > 0 &&
                    mp_utf8_validate((const uint8_t *)frag, flen)) {
                    MpBuf md;
                    mp_buf_init(&md);
                    if (mp_html_to_markdown(frag, flen, &md) && md.len > 0 &&
                        mp_utf8_validate((const uint8_t *)md.data, md.len)) {
                        paste_u8 = mp_buf_detach(&md, &paste_len);
                    } else {
                        mp_buf_free(&md);
                    }
                }
                GlobalUnlock(h);
            }
        }
    }

    if (!paste_u8 && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            SIZE_T cap_w = GlobalSize(h) / sizeof(uint16_t);
            const uint16_t *w = (cap_w > 0) ? (const uint16_t *)GlobalLock(h) : NULL;
            if (w) {
                size_t wlen = 0;
                while (wlen < (size_t)cap_w && w[wlen]) wlen++;
                paste_u8 = mp_utf16_to_utf8(w, wlen, &paste_len);
                GlobalUnlock(h);
            }
        }
    }

    CloseClipboard();

    if (paste_u8) {
        if (ed->ghost_active) {
            size_t lf_len = 0;
            char *lf = normalize_to_lf(paste_u8, paste_len, &lf_len);
            if (lf) {
                editor_materialize_ghost_and_insert(ed, lf, lf_len);
                free(lf);
            }
        } else {
            mp_editor_insert_text(ed, paste_u8, paste_len, false);
        }
        free(paste_u8);
    }
}

/* ============================================================================
 * Formatting Commands (All 18 MP_FMT_* Commands)
 * ============================================================================ */

static void toggle_inline_wrap(MpEditorView *ed, const char *open_tok, const char *close_tok) {
    size_t olen = strlen(open_tok);
    size_t clen = strlen(close_tok);
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;

    /* Check if selection is already wrapped immediately outside [smin, smax) */
    if (smin >= olen && smax + clen <= ed->len &&
        memcmp(ed->text + smin - olen, open_tok, olen) == 0 &&
        memcmp(ed->text + smax, close_tok, clen) == 0) {
        char *inner = mp_strdup_n(ed->text + smin, smax - smin);
        if (!inner) return;
        editor_apply_edit(ed, smin - olen, smax + clen, inner, smax - smin,
                          smin - olen, smax - olen, true, false, false);
        free(inner);
        return;
    }

    /* Check if selection itself starts with open_tok and ends with close_tok */
    if (smax - smin >= olen + clen &&
        memcmp(ed->text + smin, open_tok, olen) == 0 &&
        memcmp(ed->text + smax - clen, close_tok, clen) == 0) {
        size_t ilen = (smax - smin) - olen - clen;
        char *inner = mp_strdup_n(ed->text + smin + olen, ilen);
        if (!inner) return;
        editor_apply_edit(ed, smin, smax, inner, ilen, smin, smin + ilen, true, false, false);
        free(inner);
        return;
    }

    MpBuf b;
    mp_buf_init(&b);
    mp_buf_push_bytes(&b, open_tok, olen);
    if (smax > smin) mp_buf_push_bytes(&b, ed->text + smin, smax - smin);
    mp_buf_push_bytes(&b, close_tok, clen);
    if (!b.oom && b.data) {
        editor_apply_edit(ed, smin, smax, b.data, b.len,
                          smin + olen, smin + olen + (smax - smin), true, false, false);
    }
    mp_buf_free(&b);
}

static void toggle_line_prefix(MpEditorView *ed, MpFormatCmd cmd) {
    size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
    size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
    size_t first_l = editor_line_of_offset(ed, smin);
    size_t last_l  = editor_line_of_offset(ed, smax);
    size_t range_start = ed->line_starts[first_l];
    size_t range_end   = editor_line_end_lf(ed, last_l);

    /* Check if all selected lines already have the target prefix */
    bool all_have = true;
    for (size_t li = first_l; li <= last_l; li++) {
        const char *ls = ed->text + ed->line_starts[li];
        size_t ln = editor_line_end_lf(ed, li) - ed->line_starts[li];
        int hl = 0;
        MpListKind lk;
        char mk = 0;
        int on = 0, dp = 0;
        bool ck = false;
        size_t cbr = 0, ctr = 0;
        if (cmd == MP_FMT_H1 || cmd == MP_FMT_H2 || cmd == MP_FMT_H3) {
            int want = (cmd == MP_FMT_H1) ? 1 : (cmd == MP_FMT_H2) ? 2 : 3;
            if (!scan_atx_heading(ls, ln, &hl, NULL) || hl != want) all_have = false;
        } else if (cmd == MP_FMT_BLOCKQUOTE) {
            size_t bp = 0;
            while (bp < ln && bp < 3 && ls[bp] == ' ') bp++;
            if (bp >= ln || ls[bp] != '>') all_have = false;
        } else if (cmd == MP_FMT_BULLET_LIST) {
            if (!scan_list_item(ls, ln, &lk, &mk, &on, &ck, &dp, &cbr, &ctr) || lk != MP_LIST_BULLET) all_have = false;
        } else if (cmd == MP_FMT_ORDERED_LIST) {
            if (!scan_list_item(ls, ln, &lk, &mk, &on, &ck, &dp, &cbr, &ctr) || lk != MP_LIST_ORDERED) all_have = false;
        } else if (cmd == MP_FMT_TASK_LIST) {
            if (!scan_list_item(ls, ln, &lk, &mk, &on, &ck, &dp, &cbr, &ctr) || lk != MP_LIST_TASK) all_have = false;
        } else {
            all_have = false;
        }
    }

    MpBuf out;
    mp_buf_init(&out);
    int ord = 1;
    size_t first_old_prefix = 0;
    size_t first_new_prefix = 0;
    for (size_t li = first_l; li <= last_l; li++) {
        if (li > first_l) mp_buf_push_char(&out, '\n');
        const char *ls = ed->text + ed->line_starts[li];
        size_t ln = editor_line_end_lf(ed, li) - ed->line_starts[li];

        /* Strip existing block prefix (heading / quote / list) */
        size_t body_off = 0;
        int hl = 0;
        MpListKind lk;
        char mk = 0;
        int on = 0, dp = 0;
        bool ck = false;
        size_t cbr = 0, ctr = 0;
        if (scan_atx_heading(ls, ln, &hl, &body_off)) {
            /* stripped heading */
        } else if (scan_list_item(ls, ln, &lk, &mk, &on, &ck, &dp, &cbr, &ctr)) {
            body_off = ctr;
        } else {
            size_t bp = 0;
            while (bp < ln && bp < 3 && ls[bp] == ' ') bp++;
            if (bp < ln && ls[bp] == '>') {
                size_t p = bp;
                while (p < ln && ls[p] == '>') {
                    p++;
                    if (p < ln && ls[p] == ' ') p++;
                }
                body_off = p;
            }
        }

        size_t before_prefix = out.len;
        if (!all_have && cmd != MP_FMT_PARAGRAPH) {
            if (cmd == MP_FMT_H1)           mp_buf_push_cstr(&out, "# ");
            else if (cmd == MP_FMT_H2)      mp_buf_push_cstr(&out, "## ");
            else if (cmd == MP_FMT_H3)      mp_buf_push_cstr(&out, "### ");
            else if (cmd == MP_FMT_BLOCKQUOTE) mp_buf_push_cstr(&out, "> ");
            else if (cmd == MP_FMT_BULLET_LIST) mp_buf_push_cstr(&out, "- ");
            else if (cmd == MP_FMT_ORDERED_LIST) mp_buf_push_fmt(&out, "%d. ", ord++);
            else if (cmd == MP_FMT_TASK_LIST) mp_buf_push_cstr(&out, "- [ ] ");
        }
        size_t added_prefix = out.len - before_prefix;
        if (li == first_l) {
            first_old_prefix = body_off;
            first_new_prefix = added_prefix;
        }
        mp_buf_push_bytes(&out, ls + body_off, ln - body_off);
    }

    if (!out.oom) {
        size_t end_pos = range_start + out.len;
        size_t new_anchor = range_start + first_new_prefix;
        size_t new_caret  = end_pos;
        if (first_l == last_l) {
            size_t content_start = range_start + first_new_prefix;
            if (ed->anchor == ed->caret) {
                size_t rel = (ed->caret > range_start + first_old_prefix)
                             ? (ed->caret - (range_start + first_old_prefix)) : 0;
                new_caret = content_start + rel;
                if (new_caret > end_pos) new_caret = end_pos;
                if (new_caret < content_start) new_caret = content_start;
                new_anchor = new_caret;
            } else {
                size_t rel_a = (ed->anchor > range_start + first_old_prefix)
                               ? (ed->anchor - (range_start + first_old_prefix)) : 0;
                size_t rel_c = (ed->caret > range_start + first_old_prefix)
                               ? (ed->caret - (range_start + first_old_prefix)) : 0;
                new_anchor = content_start + rel_a;
                new_caret  = content_start + rel_c;
                if (new_anchor > end_pos) new_anchor = end_pos;
                if (new_caret  > end_pos) new_caret  = end_pos;
                if (new_anchor < content_start) new_anchor = content_start;
                if (new_caret  < content_start) new_caret  = content_start;
            }
        }
        editor_apply_edit(ed, range_start, range_end, out.data ? out.data : "", out.len,
                          new_anchor, new_caret, true, false, false);
    }
    mp_buf_free(&out);
}

static bool editor_empty_quote_line_at(const MpEditorView *ed, size_t pos,
                                       size_t *out_ls, size_t *out_le, bool *out_prev_quoted) {
    if (!ed || ed->line_count == 0) return false;
    size_t line = editor_line_of_offset(ed, pos);
    size_t ls = ed->line_starts[line];
    size_t le = editor_line_end_lf(ed, line);
    int qd = 0;
    size_t qp = 0;
    if (!scan_quote_prefix(ed->text + ls, le - ls, &qd, &qp)) return false;
    if (!line_is_blank_s(ed->text + ls + qp, (le - ls) - qp)) return false;
    if (out_ls) *out_ls = ls;
    if (out_le) *out_le = le;
    if (out_prev_quoted) {
        bool pq = false;
        if (line > 0) {
            MpEditorView *mut = (MpEditorView *)ed;
            if (mut->blocks_dirty) editor_rebuild_blocks(mut);
            size_t pbi = editor_block_of_line(ed, line - 1);
            if (pbi < ed->block_count && ed->blocks[pbi].quote_depth > 0) pq = true;
        }
        *out_prev_quoted = pq;
    }
    return true;
}

void mp_editor_format(MpEditorView *ed, MpFormatCmd cmd) {
    if (!ed) return;
    switch (cmd) {
        case MP_FMT_BOLD:        toggle_inline_wrap(ed, "**", "**"); break;
        case MP_FMT_ITALIC:      toggle_inline_wrap(ed, "*", "*"); break;
        case MP_FMT_UNDERLINE:   toggle_inline_wrap(ed, "<u>", "</u>"); break;
        case MP_FMT_STRIKE:      toggle_inline_wrap(ed, "~~", "~~"); break;
        case MP_FMT_INLINE_CODE: toggle_inline_wrap(ed, "`", "`"); break;

        case MP_FMT_CODE_BLOCK: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            size_t flen = mp_code_fence_len(ed->text + smin, smax - smin);
            size_t qls = 0, qle = 0;
            bool qprev = false;
            bool replace_eq = (smin == smax) && editor_empty_quote_line_at(ed, smin, &qls, &qle, &qprev);
            size_t rep_from = replace_eq ? qls : smin;
            size_t rep_to   = replace_eq ? qle : smax;
            MpBuf b;
            mp_buf_init(&b);
            if (replace_eq) {
                if (qprev) mp_buf_push_char(&b, '\n');
            } else if (smin > 0 && ed->text[smin - 1] != '\n') {
                mp_buf_push_char(&b, '\n');
            }
            for (size_t i = 0; i < flen; i++) mp_buf_push_char(&b, '`');
            mp_buf_push_char(&b, '\n');
            size_t caret_off = b.len;
            if (smax > smin) {
                mp_buf_push_bytes(&b, ed->text + smin, smax - smin);
                caret_off = b.len;
            }
            mp_buf_push_char(&b, '\n');
            for (size_t i = 0; i < flen; i++) mp_buf_push_char(&b, '`');
            if (rep_to < ed->len && ed->text[rep_to] != '\n') mp_buf_push_char(&b, '\n');
            if (!b.oom && b.data) {
                editor_apply_edit(ed, rep_from, rep_to, b.data, b.len,
                                  rep_from + caret_off, rep_from + caret_off, true, false, false);
            }
            mp_buf_free(&b);
            break;
        }

        case MP_FMT_TABLE: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            size_t qls = 0, qle = 0;
            bool replace_eq = (smin == smax) && editor_empty_quote_line_at(ed, smin, &qls, &qle, NULL);
            size_t rep_from = replace_eq ? qls : smin;
            size_t rep_to   = replace_eq ? qle : smax;
            bool lead_nl = !replace_eq && (smin > 0 && ed->text[smin - 1] != '\n');
            MpBuf b;
            mp_buf_init(&b);
            if (lead_nl) mp_buf_push_char(&b, '\n');
            const char *tpl = "| Column 1 | Column 2 |\n| --- | --- |\n|  |  |";
            mp_buf_push_cstr(&b, tpl);
            if (rep_to < ed->len && ed->text[rep_to] != '\n') mp_buf_push_char(&b, '\n');
            if (!b.oom && b.data) {
                size_t caret_pos = rep_from + (lead_nl ? 3u : 2u);
                editor_apply_edit(ed, rep_from, rep_to, b.data, b.len,
                                  caret_pos, caret_pos + 8, true, false, false);
            }
            mp_buf_free(&b);
            break;
        }

        case MP_FMT_HR: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            size_t qls = 0, qle = 0;
            bool qprev = false;
            bool replace_eq = (smin == smax) && editor_empty_quote_line_at(ed, smin, &qls, &qle, &qprev);
            size_t rep_from = replace_eq ? qls : smin;
            size_t rep_to   = replace_eq ? qle : smax;
            MpBuf b;
            mp_buf_init(&b);
            if (replace_eq) {
                if (qprev) mp_buf_push_char(&b, '\n');
            } else if (smin > 0 && ed->text[smin - 1] != '\n') {
                mp_buf_push_char(&b, '\n');
            }
            mp_buf_push_cstr(&b, "---\n");
            if (!b.oom && b.data) {
                editor_apply_edit(ed, rep_from, rep_to, b.data, b.len,
                                  rep_from + b.len, rep_from + b.len, true, false, false);
            }
            mp_buf_free(&b);
            break;
        }

        case MP_FMT_HTML_BLOCK: {
            size_t smin = (ed->anchor < ed->caret) ? ed->anchor : ed->caret;
            size_t smax = (ed->anchor > ed->caret) ? ed->anchor : ed->caret;
            size_t qls = 0, qle = 0;
            bool qprev = false;
            bool replace_eq = (smin == smax) && editor_empty_quote_line_at(ed, smin, &qls, &qle, &qprev);
            size_t rep_from = replace_eq ? qls : smin;
            size_t rep_to   = replace_eq ? qle : smax;
            MpBuf b;
            mp_buf_init(&b);
            if (replace_eq) {
                if (qprev) mp_buf_push_char(&b, '\n');
            } else if (smin > 0 && ed->text[smin - 1] != '\n') {
                mp_buf_push_char(&b, '\n');
            }
            mp_buf_push_cstr(&b, "<div>\n");
            size_t cpos = b.len;
            if (smax > smin) {
                mp_buf_push_bytes(&b, ed->text + smin, smax - smin);
                cpos = b.len;
            }
            mp_buf_push_cstr(&b, "\n</div>");
            if (!b.oom && b.data) {
                editor_apply_edit(ed, rep_from, rep_to, b.data, b.len,
                                  rep_from + cpos, rep_from + cpos, true, false, false);
            }
            mp_buf_free(&b);
            break;
        }

        case MP_FMT_BREAK_LINK: {
            MpLinkMatch lm;
            if (find_link_at_offset(ed, ed->caret, &lm)) {
                size_t llen = lm.label_end - lm.label_start;
                char *lbl = mp_strdup_n(ed->text + lm.label_start, llen);
                if (lbl) {
                    editor_apply_edit(ed, lm.full_start, lm.full_end, lbl, llen,
                                      lm.full_start, lm.full_start + llen, true, false, false);
                    free(lbl);
                }
            }
            break;
        }

        case MP_FMT_BULLET_LIST:
        case MP_FMT_ORDERED_LIST:
        case MP_FMT_TASK_LIST:
        case MP_FMT_BLOCKQUOTE:
        case MP_FMT_PARAGRAPH:
        case MP_FMT_H1:
        case MP_FMT_H2:
        case MP_FMT_H3:
            toggle_line_prefix(ed, cmd);
            break;

        default:
            break;
    }
}

/* ============================================================================
 * Find Highlights & Replace API (Strictly 0 overhead when match_count == 0)
 * ============================================================================ */

void mp_editor_set_find_highlights(MpEditorView *ed, const MpFindMatch *matches,
                                   size_t match_count, int current_index) {
    if (!ed) return;
    if (!matches || match_count == 0) {
        ed->find_count   = 0;
        ed->find_current = -1;
        editor_invalidate(ed);
        return;
    }
    if (match_count > ed->find_cap) {
        MpFindMatch *p = (MpFindMatch *)realloc(ed->find_matches, match_count * sizeof(MpFindMatch));
        if (!p) return;
        ed->find_matches = p;
        ed->find_cap     = match_count;
    }
    for (size_t i = 0; i < match_count; i++) {
        ed->find_matches[i].start = editor_body_to_lf_offset(ed, matches[i].start);
        ed->find_matches[i].end   = editor_body_to_lf_offset(ed, matches[i].end);
    }
    ed->find_count   = match_count;
    ed->find_current = current_index;
    editor_invalidate(ed);
}

typedef struct {
    size_t open_s;
    size_t open_e;
    size_t close_s;
    size_t close_e;
    bool   is_live_cell;
} MpInlineWrapper;

typedef struct {
    size_t start;
    size_t end;
} MpByteRange;

static int cmp_byte_range(const void *a, const void *b) {
    const MpByteRange *ra = (const MpByteRange *)a;
    const MpByteRange *rb = (const MpByteRange *)b;
    if (ra->start < rb->start) return -1;
    if (ra->start > rb->start) return 1;
    if (ra->end < rb->end) return -1;
    if (ra->end > rb->end) return 1;
    return 0;
}

static size_t collect_vis_inline_wrappers(const char *full_text, size_t base, size_t len,
                                          MpInlineWrapper *out, size_t cap, int depth) {
    size_t count = 0;
    if (len == 0 || cap == 0 || depth > 8) return 0;

    const char *s = full_text + base;
    size_t i = 0;
    while (i < len && count < cap) {
        char c = s[i];

        if (c == '\\' && i + 1 < len && strchr("\\`*_{}[]()#+-.!|<>~", s[i + 1]) != NULL) {
            i += 2;
            continue;
        }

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
                MpInlineWrapper *w = &out[count++];
                w->open_s       = base + i;
                w->open_e       = base + i + ticks;
                w->close_s      = base + close;
                w->close_e      = base + close + ticks;
                w->is_live_cell = false;
                i = close + ticks;
                continue;
            }
            i += ticks;
            continue;
        }

        if (c == '[' || (c == '!' && i + 1 < len && s[i + 1] == '[')) {
            bool is_img = (c == '!');
            size_t lb = is_img ? (i + 2) : (i + 1);
            size_t rb = lb;
            int nest = 0;
            bool ok_rb = false;
            while (rb < len) {
                if (s[rb] == '\\' && rb + 1 < len) { rb += 2; continue; }
                if (s[rb] == '[') nest++;
                else if (s[rb] == ']') {
                    if (nest == 0) { ok_rb = true; break; }
                    nest--;
                }
                rb++;
            }
            if (ok_rb && rb + 1 < len && s[rb + 1] == '(') {
                size_t rp = rb + 2;
                int pn = 0;
                bool ok_rp = false;
                while (rp < len) {
                    if (s[rp] == '\\' && rp + 1 < len) { rp += 2; continue; }
                    if (s[rp] == '(') pn++;
                    else if (s[rp] == ')') {
                        if (pn == 0) { ok_rp = true; break; }
                        pn--;
                    }
                    rp++;
                }
                if (ok_rp) {
                    if (!is_img) {
                        size_t href_s = base + rb + 2;
                        size_t href_e = base + rp;
                        while (href_s < href_e && full_text[href_s] == ' ') href_s++;
                        while (href_e > href_s && full_text[href_e - 1] == ' ') href_e--;
                        bool is_live = mp_is_live_cell_link(full_text + href_s,
                                                            href_e - href_s, NULL, NULL);
                        MpInlineWrapper *w = &out[count++];
                        w->open_s       = base + i;
                        w->open_e       = base + lb;
                        w->close_s      = base + rb;
                        w->close_e      = base + rp + 1;
                        w->is_live_cell = is_live;
                        if (!is_live && rb > lb && count < cap) {
                            count += collect_vis_inline_wrappers(full_text, base + lb, rb - lb,
                                                                 out + count, cap - count, depth + 1);
                        }
                    }
                    i = rp + 1;
                    continue;
                }
            }
        }

        if (c == '<' && i + 3 < len && mp_ascii_ncasecmp(s + i, "<u>", 3) == 0) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 4 <= len; j++) {
                if (mp_ascii_ncasecmp(s + j, "</u>", 4) == 0) { close = j; break; }
            }
            if (close != (size_t)-1) {
                MpInlineWrapper *w = &out[count++];
                w->open_s       = base + i;
                w->open_e       = base + i + 3;
                w->close_s      = base + close;
                w->close_e      = base + close + 4;
                w->is_live_cell = false;
                if (close > i + 3 && count < cap) {
                    count += collect_vis_inline_wrappers(full_text, base + i + 3, close - (i + 3),
                                                         out + count, cap - count, depth + 1);
                }
                i = close + 4;
                continue;
            }
        }

        if (c == '~' && i + 1 < len && s[i + 1] == '~') {
            size_t close = (size_t)-1;
            for (size_t j = i + 2; j + 1 < len; j++) {
                if (s[j] == '~' && s[j + 1] == '~') { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 2) {
                MpInlineWrapper *w = &out[count++];
                w->open_s       = base + i;
                w->open_e       = base + i + 2;
                w->close_s      = base + close;
                w->close_e      = base + close + 2;
                w->is_live_cell = false;
                if (count < cap) {
                    count += collect_vis_inline_wrappers(full_text, base + i + 2, close - (i + 2),
                                                         out + count, cap - count, depth + 1);
                }
                i = close + 2;
                continue;
            }
        }

        if ((c == '*' || c == '_') && i + 2 < len && s[i + 1] == c && s[i + 2] == c) {
            size_t close = (size_t)-1;
            for (size_t j = i + 3; j + 2 < len; j++) {
                if (s[j] == c && s[j + 1] == c && s[j + 2] == c) { close = j; break; }
            }
            if (close != (size_t)-1 && close > i + 3) {
                MpInlineWrapper *w = &out[count++];
                w->open_s       = base + i;
                w->open_e       = base + i + 3;
                w->close_s      = base + close;
                w->close_e      = base + close + 3;
                w->is_live_cell = false;
                if (count < cap) {
                    count += collect_vis_inline_wrappers(full_text, base + i + 3, close - (i + 3),
                                                         out + count, cap - count, depth + 1);
                }
                i = close + 3;
                continue;
            }
        }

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
                    MpInlineWrapper *w = &out[count++];
                    w->open_s       = base + i;
                    w->open_e       = base + i + 2;
                    w->close_s      = base + close;
                    w->close_e      = base + close + 2;
                    w->is_live_cell = false;
                    if (count < cap) {
                        count += collect_vis_inline_wrappers(full_text, base + i + 2, close - (i + 2),
                                                             out + count, cap - count, depth + 1);
                    }
                    i = close + 2;
                    continue;
                }
            }
        }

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
                    MpInlineWrapper *w = &out[count++];
                    w->open_s       = base + i;
                    w->open_e       = base + i + 1;
                    w->close_s      = base + close;
                    w->close_e      = base + close + 1;
                    w->is_live_cell = false;
                    if (count < cap) {
                        count += collect_vis_inline_wrappers(full_text, base + i + 1, close - (i + 1),
                                                             out + count, cap - count, depth + 1);
                    }
                    i = close + 1;
                    continue;
                }
            }
        }

        i++;
    }
    return count;
}

static size_t collect_line_wrappers(const MpEditorView *ed, size_t line,
                                    MpInlineWrapper *out, size_t cap) {
    if (!ed || !ed->text || line >= ed->line_count) return 0;
    if (editor_line_uses_inline_md(ed, line)) {
        size_t c_off = editor_line_content_offset(ed, line);
        size_t le    = editor_line_end_lf(ed, line);
        if (le <= c_off) return 0;
        return collect_vis_inline_wrappers(ed->text, c_off, le - c_off, out, cap, 0);
    }
    MpEditorView *mut = (MpEditorView *)ed;
    if (mut->blocks_dirty) editor_rebuild_blocks(mut);
    if (ed->block_count == 0) return 0;
    size_t bi = editor_block_of_line(ed, line);
    const MpVisBlock *b = &ed->blocks[bi];
    if (b->kind == MP_VBLK_TABLE && line != b->line_start + 1 &&
        b->table_cols > 0 && b->table_cols <= 32) {
        size_t cell_s[32], cell_e[32];
        size_t ls = ed->line_starts[line];
        size_t le = editor_line_end_lf(ed, line);
        size_t ncols = locate_table_row_cells(ed->text, ls, le, b->table_cols, cell_s, cell_e);
        size_t total = 0;
        for (size_t c = 0; c < ncols && total < cap; c++) {
            if (cell_e[c] > cell_s[c]) {
                total += collect_vis_inline_wrappers(ed->text, cell_s[c], cell_e[c] - cell_s[c],
                                                     out + total, cap - total, 0);
            }
        }
        return total;
    }
    return 0;
}

static bool push_strip_range(MpByteRange **arr, size_t *count, size_t *cap, size_t s, size_t e) {
    if (e <= s) return true;
    if (*count == *cap) {
        size_t ncap = *cap ? (*cap * 2) : 16;
        MpByteRange *p = (MpByteRange *)realloc(*arr, ncap * sizeof(MpByteRange));
        if (!p) return false;
        *arr = p;
        *cap = ncap;
    }
    (*arr)[*count].start = s;
    (*arr)[*count].end   = e;
    (*count)++;
    return true;
}

static void collect_line_orphan_strips(const MpEditorView *ed, size_t line,
                                       const MpByteRange *matches, size_t match_count,
                                       size_t *io_m_lo, size_t rep_len,
                                       MpByteRange **strips, size_t *strip_count, size_t *strip_cap) {
    size_t ls = ed->line_starts[line];
    size_t le = editor_line_end_lf(ed, line);
    while (*io_m_lo < match_count && matches[*io_m_lo].end <= ls) (*io_m_lo)++;
    if (*io_m_lo >= match_count || matches[*io_m_lo].start >= le) return;

    MpInlineWrapper wraps[128];
    size_t nw = collect_line_wrappers(ed, line, wraps, 128);
    for (size_t wi = 0; wi < nw; wi++) {
        const MpInlineWrapper *w = &wraps[wi];
        bool open_touched  = false;
        bool close_touched = false;
        bool empty_wrap    = false;

        for (size_t mi = *io_m_lo; mi < match_count; mi++) {
            size_t ms = matches[mi].start;
            size_t me = matches[mi].end;
            if (ms >= w->close_e) break;
            if (me <= w->open_s) continue;
            if (ms < w->open_e && me > w->open_s) open_touched = true;
            if (ms < w->close_e && me > w->close_s) close_touched = true;
            if (rep_len == 0 && !w->is_live_cell && ms == w->open_e && me == w->close_s) {
                empty_wrap = true;
            }
        }

        if (empty_wrap) {
            push_strip_range(strips, strip_count, strip_cap, w->open_s, w->open_e);
            push_strip_range(strips, strip_count, strip_cap, w->close_s, w->close_e);
        } else {
            if (close_touched && !open_touched) {
                push_strip_range(strips, strip_count, strip_cap, w->open_s, w->open_e);
            }
            if (open_touched && !close_touched) {
                push_strip_range(strips, strip_count, strip_cap, w->close_s, w->close_e);
            }
            if (open_touched) {
                push_strip_range(strips, strip_count, strip_cap, w->open_s, w->open_e);
            }
            if (close_touched) {
                push_strip_range(strips, strip_count, strip_cap, w->close_s, w->close_e);
            }
        }
    }
}

static void collect_orphan_delim_strips(const MpEditorView *ed,
                                        const MpByteRange *matches, size_t match_count,
                                        size_t rep_len,
                                        MpByteRange **out_strips, size_t *out_count) {
    *out_strips = NULL;
    *out_count  = 0;
    if (!ed || ed->mode != MP_MODE_FORMATTED || !ed->text || match_count == 0) return;

    MpByteRange *strips = NULL;
    size_t count = 0, cap = 0;
    size_t m_lo = 0;
    bool has_last = false;
    size_t last_line = 0;

    for (size_t i = 0; i < match_count; i++) {
        size_t l0 = editor_line_of_offset(ed, matches[i].start);
        size_t l1 = editor_line_of_offset(ed, matches[i].end);
        if (!has_last || l0 > last_line) {
            collect_line_orphan_strips(ed, l0, matches, match_count, &m_lo, rep_len,
                                       &strips, &count, &cap);
            last_line = l0;
            has_last = true;
        }
        if (l1 > last_line) {
            collect_line_orphan_strips(ed, l1, matches, match_count, &m_lo, rep_len,
                                       &strips, &count, &cap);
            last_line = l1;
        }
    }

    if (count > 1) {
        qsort(strips, count, sizeof(MpByteRange), cmp_byte_range);
        size_t w = 0;
        for (size_t r = 0; r < count; r++) {
            if (w > 0 && strips[r].start <= strips[w - 1].end) {
                if (strips[r].end > strips[w - 1].end) strips[w - 1].end = strips[r].end;
            } else {
                strips[w++] = strips[r];
            }
        }
        count = w;
    }

    *out_strips = strips;
    *out_count  = count;
}

static void emit_merged_replacements(const char *src, size_t range_start, size_t range_end,
                                     const MpByteRange *matches, size_t match_count,
                                     const MpByteRange *strips, size_t strip_count,
                                     const char *rep, size_t rep_len,
                                     MpBuf *out, size_t *out_last_rep_end) {
    size_t cursor = range_start;
    size_t mi = 0, di = 0;
    size_t last_rep_end = range_start;

    while (mi < match_count || di < strip_count) {
        while (di < strip_count && strips[di].end <= cursor) di++;
        while (mi < match_count && matches[mi].end <= cursor) mi++;
        if (mi >= match_count && di >= strip_count) break;

        bool has_m = (mi < match_count);
        bool has_d = (di < strip_count);
        size_t m_s = has_m ? matches[mi].start : (size_t)-1;
        size_t d_s = has_d ? ((strips[di].start > cursor) ? strips[di].start : cursor) : (size_t)-1;

        if (has_m && (!has_d || m_s <= d_s)) {
            if (m_s > cursor) mp_buf_push_bytes(out, src + cursor, m_s - cursor);
            if (rep_len > 0) mp_buf_push_bytes(out, rep, rep_len);
            last_rep_end = range_start + out->len;
            cursor = matches[mi].end;
            mi++;
        } else {
            if (d_s > cursor) mp_buf_push_bytes(out, src + cursor, d_s - cursor);
            size_t skip_to = strips[di].end;
            if (has_m && m_s < skip_to) skip_to = m_s;
            if (skip_to > cursor) cursor = skip_to;
            if (cursor >= strips[di].end) di++;
        }
    }

    if (cursor < range_end) {
        mp_buf_push_bytes(out, src + cursor, range_end - cursor);
    }
    if (out_last_rep_end) *out_last_rep_end = last_rep_end;
}

bool mp_editor_replace_range(MpEditorView *ed, size_t from, size_t to,
                             const char *replacement, size_t rep_len) {
    if (!ed) return false;
    if (!replacement) { replacement = ""; rep_len = 0; }
    size_t lf_from = editor_body_to_lf_offset(ed, from);
    size_t lf_to   = editor_body_to_lf_offset(ed, to);
    if (lf_to < lf_from) { size_t tmp = lf_from; lf_from = lf_to; lf_to = tmp; }
    size_t lf_rep_len = 0;
    char *lf_rep = normalize_to_lf(replacement, rep_len, &lf_rep_len);
    if (!lf_rep) return false;

    bool ok = false;
    if (ed->mode == MP_MODE_FORMATTED && lf_to > lf_from) {
        MpByteRange single = { lf_from, lf_to };
        MpByteRange *strips = NULL;
        size_t strip_count = 0;
        collect_orphan_delim_strips(ed, &single, 1, lf_rep_len, &strips, &strip_count);
        if (strip_count > 0) {
            size_t min_pos = (strips[0].start < lf_from) ? strips[0].start : lf_from;
            size_t max_pos = (strips[strip_count - 1].end > lf_to) ? strips[strip_count - 1].end : lf_to;
            MpBuf merged;
            mp_buf_init(&merged);
            size_t caret_after = min_pos;
            emit_merged_replacements(ed->text, min_pos, max_pos, &single, 1,
                                     strips, strip_count, lf_rep, lf_rep_len,
                                     &merged, &caret_after);
            if (!merged.oom) {
                ok = editor_apply_edit(ed, min_pos, max_pos,
                                       merged.data ? merged.data : "", merged.len,
                                       caret_after, caret_after, true, false, true);
            }
            mp_buf_free(&merged);
            free(strips);
            free(lf_rep);
            return ok;
        }
        free(strips);
    }

    ok = editor_apply_edit(ed, lf_from, lf_to, lf_rep, lf_rep_len,
                           lf_from + lf_rep_len, lf_from + lf_rep_len, true, false, true);
    free(lf_rep);
    return ok;
}

size_t mp_editor_replace_all(MpEditorView *ed, const MpFindMatch *matches,
                             size_t match_count, const char *replacement, size_t rep_len) {
    if (!ed || !matches || match_count == 0) return 0;
    if (!replacement) { replacement = ""; rep_len = 0; }

    size_t lf_rep_len = 0;
    char *lf_rep = normalize_to_lf(replacement, rep_len, &lf_rep_len);
    if (!lf_rep) return 0;

    MpByteRange *m_ranges = (MpByteRange *)malloc(match_count * sizeof(MpByteRange));
    if (!m_ranges) { free(lf_rep); return 0; }

    size_t cursor = 0;
    size_t replaced = 0;
    for (size_t i = 0; i < match_count; i++) {
        size_t s = editor_body_to_lf_offset(ed, matches[i].start);
        size_t e = editor_body_to_lf_offset(ed, matches[i].end);
        if (s < cursor || e < s || e > ed->len) continue;
        m_ranges[replaced].start = s;
        m_ranges[replaced].end   = e;
        cursor = e;
        replaced++;
    }

    if (replaced == 0) {
        free(m_ranges);
        free(lf_rep);
        return 0;
    }

    MpByteRange *strips = NULL;
    size_t strip_count = 0;
    if (ed->mode == MP_MODE_FORMATTED) {
        collect_orphan_delim_strips(ed, m_ranges, replaced, lf_rep_len, &strips, &strip_count);
    }

    MpBuf out;
    mp_buf_init(&out);
    emit_merged_replacements(ed->text, 0, ed->len, m_ranges, replaced,
                             strips, strip_count, lf_rep, lf_rep_len, &out, NULL);

    if (!out.oom) {
        size_t final_pos = clamp_size(ed->caret, out.len);
        if (!editor_apply_edit(ed, 0, ed->len, out.data ? out.data : "", out.len,
                               final_pos, final_pos, true, false, false)) {
            replaced = 0;
        }
    } else {
        replaced = 0;
    }

    mp_buf_free(&out);
    free(strips);
    free(m_ranges);
    free(lf_rep);
    return replaced;
}

bool mp_editor_find_matches(const MpEditorView *ed, const char *query, size_t query_len,
                            const MpFindOptions *opts, MpFindResult *out) {
    if (!ed || !out) return false;
    if (ed->mode == MP_MODE_RAW) {
        bool ok = mp_find_matches(ed->text ? ed->text : "", ed->len, query, query_len, opts, out);
        if (ok && (ed->use_crlf || ed->has_bom)) {
            for (size_t i = 0; i < out->count; i++) {
                out->items[i].start = editor_lf_to_body_offset(ed, out->items[i].start);
                out->items[i].end   = editor_lf_to_body_offset(ed, out->items[i].end);
            }
        }
        return ok;
    }

    /* MP_MODE_FORMATTED: search visible text only and map matches back to body offsets */
    MpVisTextMap vm;
    if (!editor_build_visible_text(ed, 0, ed->len, true, &vm)) {
        vis_map_free(&vm);
        return false;
    }
    const char *vtext = vm.text.data ? vm.text.data : "";
    size_t vlen = vm.text.len;
    bool ok = mp_find_matches(vtext, vlen, query, query_len, opts, out);
    if (ok) {
        for (size_t i = 0; i < out->count; i++) {
            size_t vs = out->items[i].start;
            size_t ve = out->items[i].end;
            size_t lf_s = 0, lf_e = 0;
            if (ve > vs && vs < vlen && ve <= vlen) {
                lf_s = vm.lf_start[vs];
                lf_e = vm.lf_end[ve - 1];
            } else if (vs < vlen) {
                lf_s = vm.lf_start[vs];
                lf_e = lf_s;
            } else {
                lf_s = ed->len;
                lf_e = ed->len;
            }
            out->items[i].start = editor_lf_to_body_offset(ed, lf_s);
            out->items[i].end   = editor_lf_to_body_offset(ed, lf_e);
        }
    }
    vis_map_free(&vm);
    return ok;
}
