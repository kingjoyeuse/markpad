#include "mp_workbook.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_KEY_EMPTY UINT64_MAX
#define MP_KEY_TOMB  (UINT64_MAX - 1u)

static uint64_t pack_cell_key(int32_t row, int32_t col) {
    return (((uint64_t)(uint32_t)row) << 20) | (uint64_t)(uint32_t)col;
}

static uint64_t hash_u64(uint64_t x) {
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    x *= UINT64_C(0x94d049bb133111eb);
    x ^= x >> 31;
    return x;
}

static bool is_word_or_dot(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.';
}

static bool is_ascii_letter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool wb_is_ws_cp(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
           cp == '\f' || cp == '\v' || cp == 0x00A0 || cp == 0x202F || cp == 0xFEFF;
}

static uint32_t *wb_decode_cps(const char *s, size_t len, size_t *out_count) {
    uint32_t *arr = (uint32_t *)malloc((len + 1) * sizeof(uint32_t));
    if (!arr) { *out_count = 0; return NULL; }
    size_t pos = 0, n = 0;
    while (pos < len) arr[n++] = mp_utf8_next(s, len, &pos);
    *out_count = n;
    return arr;
}

static bool is_ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

/* ============================================================================
 * Address & Formula Reference Helpers
 * ============================================================================ */

bool mp_column_name(int32_t col, char out[8]) {
    if (!out || col < 0 || col >= MP_WB_MAX_COLS) return false;
    char rev[8];
    int n = 0;
    int32_t v = col + 1;
    while (v > 0 && n < 7) {
        v--;
        rev[n++] = (char)('A' + (v % 26));
        v /= 26;
    }
    for (int i = 0; i < n; i++) out[i] = rev[n - 1 - i];
    out[n] = '\0';
    return true;
}

bool mp_parse_cell_address(const char *addr, size_t len, MpCellCoord *out) {
    if (!addr || len == 0 || !out) return false;
    size_t i = 0;
    if (i < len && addr[i] == '$') i++;
    size_t col_start = i;
    int32_t col = 0;
    while (i < len && is_ascii_letter(addr[i])) {
        if (i - col_start >= 3) return false;
        int ch = toupper((unsigned char)addr[i]) - 'A' + 1;
        col = col * 26 + ch;
        i++;
    }
    if (i == col_start) return false;
    col--;
    if (col < 0 || col >= MP_WB_MAX_COLS) return false;

    if (i < len && addr[i] == '$') i++;
    if (i >= len || !is_ascii_digit(addr[i]) || addr[i] == '0') return false;
    int64_t row = 0;
    while (i < len && is_ascii_digit(addr[i])) {
        row = row * 10 + (addr[i] - '0');
        if (row > MP_WB_MAX_ROWS) return false;
        i++;
    }
    if (i != len || row < 1 || row > MP_WB_MAX_ROWS) return false;
    out->row = (int32_t)(row - 1);
    out->col = col;
    return true;
}

bool mp_format_cell_address(int32_t row, int32_t col, char out[16]) {
    if (!out || row < 0 || row >= MP_WB_MAX_ROWS || col < 0 || col >= MP_WB_MAX_COLS) return false;
    char cname[8];
    if (!mp_column_name(col, cname)) return false;
    snprintf(out, 16, "%.3s%u", cname, (unsigned)(row + 1) % 10000000u);
    return true;
}

typedef struct {
    bool    col_lock;
    bool    row_lock;
    int32_t row;
    int32_t col;
} RefParts;

static bool parse_ref_parts(const char *s, size_t len, RefParts *out) {
    if (!s || len == 0 || !out) return false;
    size_t i = 0;
    out->col_lock = false;
    out->row_lock = false;
    if (i < len && s[i] == '$') { out->col_lock = true; i++; }
    size_t lstart = i;
    while (i < len && is_ascii_letter(s[i])) i++;
    if (i == lstart || i - lstart > 3) return false;
    if (i < len && s[i] == '$') { out->row_lock = true; i++; }
    if (i >= len || !is_ascii_digit(s[i]) || s[i] == '0') return false;
    MpCellCoord c;
    if (!mp_parse_cell_address(s, len, &c)) return false;
    out->row = c.row;
    out->col = c.col;
    return true;
}

static void format_ref_parts(const RefParts *p, char out[20]) {
    char cname[8];
    mp_column_name(p->col, cname);
    snprintf(out, 20, "%s%.3s%s%u",
             p->col_lock ? "$" : "", cname,
             p->row_lock ? "$" : "", (unsigned)(p->row + 1) % 10000000u);
}

bool mp_cycle_reference_locks(const char *ref, char out[20]) {
    if (!ref || !out) return false;
    RefParts p;
    if (!parse_ref_parts(ref, strlen(ref), &p)) return false;
    if (!p.col_lock && !p.row_lock) { p.col_lock = true; p.row_lock = true; }
    else if (p.col_lock && p.row_lock) { p.col_lock = false; }
    else if (p.row_lock) { p.col_lock = true; p.row_lock = false; }
    else { p.col_lock = false; }
    format_ref_parts(&p, out);
    return true;
}

/* Matches optional sheet qualifier starting at s[pos..len-1].
 * Returns total qualifier length (including trailing '!'), or 0 if not matched.
 * Writes unescaped sheet name into sheet_buf (if non-NULL). */
static size_t match_sheet_qualifier(const char *s, size_t len, size_t pos, MpBuf *sheet_buf, bool *was_quoted) {
    if (pos >= len) return 0;
    if (was_quoted) *was_quoted = false;
    if (s[pos] == '\'') {
        MpBuf tmp;
        mp_buf_init(&tmp);
        size_t p = pos + 1;
        bool closed = false;
        while (p < len) {
            if (s[p] == '\'') {
                if (p + 1 < len && s[p + 1] == '\'') {
                    mp_buf_push_char(&tmp, '\'');
                    p += 2;
                    continue;
                }
                closed = true;
                p++;
                break;
            }
            mp_buf_push_char(&tmp, s[p++]);
        }
        if (closed && tmp.len > 0 && p < len && s[p] == '!') {
            if (sheet_buf) {
                mp_buf_clear(sheet_buf);
                mp_buf_push_bytes(sheet_buf, tmp.data, tmp.len);
            }
            mp_buf_free(&tmp);
            if (was_quoted) *was_quoted = true;
            return (p + 1) - pos;
        }
        mp_buf_free(&tmp);
        return 0;
    }
    /* Unquoted: [A-Za-z_](?:[A-Za-z0-9_. ]{0,98}[A-Za-z0-9_.])?! */
    char c0 = s[pos];
    if (!(is_ascii_letter(c0) || c0 == '_')) return 0;
    size_t max_k = (len - pos < 102) ? (len - pos) : 102;
    for (size_t k = 1; k < max_k; k++) {
        char ch = s[pos + k];
        if (ch == '!') {
            if (s[pos + k - 1] == ' ') return 0;
            if (sheet_buf) {
                mp_buf_clear(sheet_buf);
                mp_buf_push_bytes(sheet_buf, s + pos, k);
            }
            return k + 1;
        }
        if (!(is_word_or_dot(ch) || ch == ' ')) return 0;
    }
    return 0;
}

/* Matches \$?[A-Za-z]{1,3}\$?[1-9]\d* at s[pos..len-1], returning length or 0. */
static size_t match_a1_ref(const char *s, size_t len, size_t pos) {
    size_t i = pos;
    if (i < len && s[i] == '$') i++;
    size_t lstart = i;
    while (i < len && is_ascii_letter(s[i]) && (i - lstart) < 3) i++;
    if (i == lstart) return 0;
    if (i < len && s[i] == '$') i++;
    if (i >= len || !is_ascii_digit(s[i]) || s[i] == '0') return 0;
    while (i < len && is_ascii_digit(s[i])) i++;
    return i - pos;
}

static bool followed_by_open_paren(const char *s, size_t len, size_t pos) {
    while (pos < len && isspace((unsigned char)s[pos])) pos++;
    return pos < len && s[pos] == '(';
}

bool mp_reference_at_caret(const char *formula, size_t len, size_t caret,
                           size_t *out_start, size_t *out_end) {
    if (!formula) return false;
    bool found = false;
    size_t best_start = 0, best_end = 0;
    size_t i = 0;
    while (i < len) {
        if (formula[i] == '"') {
            i++;
            while (i < len) {
                if (formula[i] == '"') {
                    if (i + 1 < len && formula[i + 1] == '"') { i += 2; continue; }
                    i++; break;
                }
                i++;
            }
            continue;
        }
        size_t qlen = match_sheet_qualifier(formula, len, i, NULL, NULL);
        if (qlen > 0) {
            i += qlen;
            continue;
        }
        size_t rlen = match_a1_ref(formula, len, i);
        if (rlen > 0) {
            bool left_bad = (i > 0 && is_word_or_dot(formula[i - 1]));
            bool right_bad = (i + rlen < len && is_word_or_dot(formula[i + rlen])) ||
                             followed_by_open_paren(formula, len, i + rlen);
            if (!left_bad && !right_bad) {
                if (caret >= i && caret <= i + rlen) {
                    found = true;
                    best_start = i;
                    best_end = i + rlen;
                }
            }
            i += rlen;
            continue;
        }
        i++;
    }
    if (found) {
        if (out_start) *out_start = best_start;
        if (out_end) *out_end = best_end;
    }
    return found;
}

bool mp_shift_formula(const char *formula, int32_t row_delta, int32_t col_delta, MpBuf *out) {
    if (!formula || !out) return false;
    size_t len = strlen(formula);
    if (len == 0 || formula[0] != '=') return mp_buf_push_bytes(out, formula, len);

    size_t i = 0;
    while (i < len) {
        if (formula[i] == '"') {
            size_t start = i++;
            while (i < len) {
                if (formula[i] == '"') {
                    if (i + 1 < len && formula[i + 1] == '"') { i += 2; continue; }
                    i++; break;
                }
                i++;
            }
            if (!mp_buf_push_bytes(out, formula + start, i - start)) return false;
            continue;
        }

        size_t qlen = 0;
        if (i == 0 || !is_word_or_dot(formula[i - 1])) {
            qlen = match_sheet_qualifier(formula, len, i, NULL, NULL);
        }
        size_t ref_pos = i + qlen;
        size_t rlen = (qlen > 0 || i == 0 || !is_word_or_dot(formula[i - 1]))
                      ? match_a1_ref(formula, len, ref_pos) : 0;
        if (rlen > 0) {
            size_t end = ref_pos + rlen;
            bool right_bad = (end < len && (is_ascii_letter(formula[end]) || formula[end] == '_')) ||
                             followed_by_open_paren(formula, len, end);
            RefParts p;
            if (!right_bad && parse_ref_parts(formula + ref_pos, rlen, &p)) {
                int64_t nr = (int64_t)p.row + (p.row_lock ? 0 : row_delta);
                int64_t nc = (int64_t)p.col + (p.col_lock ? 0 : col_delta);
                if (nr < 0 || nc < 0 || nr >= MP_WB_MAX_ROWS || nc >= MP_WB_MAX_COLS) {
                    if (!mp_buf_push_cstr(out, "#REF!")) return false;
                } else {
                    if (qlen > 0 && !mp_buf_push_bytes(out, formula + i, qlen)) return false;
                    p.row = (int32_t)nr;
                    p.col = (int32_t)nc;
                    char fbuf[20];
                    format_ref_parts(&p, fbuf);
                    if (!mp_buf_push_cstr(out, fbuf)) return false;
                }
                i = end;
                continue;
            }
        }
        if (!mp_buf_push_char(out, formula[i++])) return false;
    }
    return true;
}

bool mp_rename_sheet_references(const char *formula, const char *old_name,
                                const char *new_name, MpBuf *out) {
    if (!formula || !old_name || !new_name || !out) return false;
    size_t len = strlen(formula);
    if (len == 0 || formula[0] != '=') return mp_buf_push_bytes(out, formula, len);

    /* Pre-build quoted new sheet qualifier: '<escaped>'! */
    MpBuf quoted_new;
    mp_buf_init(&quoted_new);
    mp_buf_push_char(&quoted_new, '\'');
    for (const char *p = new_name; *p; p++) {
        if (*p == '\'') mp_buf_push_bytes(&quoted_new, "''", 2);
        else mp_buf_push_char(&quoted_new, *p);
    }
    mp_buf_push_bytes(&quoted_new, "'!", 2);
    if (quoted_new.oom) { mp_buf_free(&quoted_new); return false; }

    MpBuf sname;
    mp_buf_init(&sname);
    size_t i = 0;
    while (i < len) {
        if (formula[i] == '"') {
            size_t start = i++;
            while (i < len) {
                if (formula[i] == '"') {
                    if (i + 1 < len && formula[i + 1] == '"') { i += 2; continue; }
                    i++; break;
                }
                i++;
            }
            if (!mp_buf_push_bytes(out, formula + start, i - start)) { mp_buf_free(&quoted_new); mp_buf_free(&sname); return false; }
            continue;
        }

        bool was_quoted = false;
        size_t qlen = match_sheet_qualifier(formula, len, i, &sname, &was_quoted);
        if (qlen > 0) {
            bool left_ok = was_quoted || i == 0 || !is_word_or_dot(formula[i - 1]);
            size_t after = i + qlen;
            bool target_ok = match_a1_ref(formula, len, after) > 0 ||
                             (after + 5 <= len && mp_ascii_ncasecmp(formula + after, "#REF!", 5) == 0);
            if (left_ok && target_ok && mp_ascii_casecmp(sname.data ? sname.data : "", old_name) == 0) {
                if (!mp_buf_push_bytes(out, quoted_new.data, quoted_new.len)) {
                    mp_buf_free(&quoted_new); mp_buf_free(&sname); return false;
                }
                i += qlen;
                continue;
            }
        }
        if (!mp_buf_push_char(out, formula[i++])) { mp_buf_free(&quoted_new); mp_buf_free(&sname); return false; }
    }
    mp_buf_free(&quoted_new);
    mp_buf_free(&sname);
    return true;
}

/* ============================================================================
 * Sparse Workbook Lifecycle & Cell/Sheet Operations
 * ============================================================================ */

static void sheet_free(MpSheet *s) {
    if (!s) return;
    free(s->id);
    free(s->name);
    if (s->slots) {
        for (size_t i = 0; i < s->slot_cap; i++) {
            if (s->slots[i].key != MP_KEY_EMPTY && s->slots[i].key != MP_KEY_TOMB) {
                free(s->slots[i].input);
            }
        }
        free(s->slots);
    }
    free(s->col_widths);
    free(s->row_heights);
    free(s);
}

static bool sheet_rehash(MpSheet *s, size_t new_cap) {
    MpCellSlot *ns = (MpCellSlot *)malloc(new_cap * sizeof(MpCellSlot));
    if (!ns) return false;
    for (size_t i = 0; i < new_cap; i++) {
        ns[i].key = MP_KEY_EMPTY;
        ns[i].row = 0;
        ns[i].col = 0;
        ns[i].input = NULL;
        ns[i].len = 0;
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < s->slot_cap; i++) {
        if (s->slots[i].key == MP_KEY_EMPTY || s->slots[i].key == MP_KEY_TOMB) continue;
        size_t idx = (size_t)(hash_u64(s->slots[i].key) & mask);
        while (ns[idx].key != MP_KEY_EMPTY) idx = (idx + 1) & mask;
        ns[idx] = s->slots[i];
    }
    free(s->slots);
    s->slots = ns;
    s->slot_cap = new_cap;
    s->slot_used = s->cell_count;
    return true;
}

static MpCellSlot *sheet_find_slot(const MpSheet *s, uint64_t key) {
    if (!s || s->slot_cap == 0) return NULL;
    size_t mask = s->slot_cap - 1;
    size_t idx = (size_t)(hash_u64(key) & mask);
    for (size_t probes = 0; probes < s->slot_cap; probes++) {
        uint64_t k = s->slots[idx].key;
        if (k == MP_KEY_EMPTY) return NULL;
        if (k == key) return &s->slots[idx];
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static bool sheet_put_cell(MpSheet *s, int32_t row, int32_t col, const char *input, size_t len, MpErrCode *out_err) {
    uint64_t key = pack_cell_key(row, col);
    if (len == 0) {
        MpCellSlot *slot = sheet_find_slot(s, key);
        if (slot) {
            free(slot->input);
            slot->input = NULL;
            slot->len = 0;
            slot->key = MP_KEY_TOMB;
            s->cell_count--;
        }
        return true;
    }
    if (len > MP_MAX_TEXT_LEN) {
        if (out_err) *out_err = MP_ERR_VALUE;
        return false;
    }
    MpCellSlot *existing = sheet_find_slot(s, key);
    if (existing) {
        char *copy = mp_strdup_n(input, len);
        if (!copy) { if (out_err) *out_err = MP_ERR_ERROR; return false; }
        free(existing->input);
        existing->input = copy;
        existing->len = len;
        return true;
    }
    if (s->cell_count >= MP_WB_MAX_STORED_CELLS) {
        if (out_err) *out_err = MP_ERR_NUM;
        return false;
    }
    if (s->slot_cap == 0 || (s->slot_used + 1) * 10 >= s->slot_cap * 7) {
        size_t next_cap = s->slot_cap ? s->slot_cap * 2 : 16;
        if (s->slot_cap > 0 && s->cell_count * 4 < s->slot_cap) next_cap = s->slot_cap;
        if (!sheet_rehash(s, next_cap)) {
            if (out_err) *out_err = MP_ERR_ERROR;
            return false;
        }
    }
    char *copy = mp_strdup_n(input, len);
    if (!copy) { if (out_err) *out_err = MP_ERR_ERROR; return false; }
    size_t mask = s->slot_cap - 1;
    size_t idx = (size_t)(hash_u64(key) & mask);
    size_t tomb = SIZE_MAX;
    for (;;) {
        uint64_t k = s->slots[idx].key;
        if (k == MP_KEY_EMPTY) break;
        if (k == MP_KEY_TOMB && tomb == SIZE_MAX) tomb = idx;
        idx = (idx + 1) & mask;
    }
    if (tomb != SIZE_MAX) {
        idx = tomb;
    } else {
        s->slot_used++;
    }
    s->slots[idx].key = key;
    s->slots[idx].row = row;
    s->slots[idx].col = col;
    s->slots[idx].input = copy;
    s->slots[idx].len = len;
    s->cell_count++;
    return true;
}

static bool dim_set(MpDimEntry **arr, size_t *count, size_t *cap, uint32_t index, double size) {
    for (size_t i = 0; i < *count; i++) {
        if ((*arr)[i].index == index) { (*arr)[i].size = size; return true; }
    }
    if (*count >= MP_WB_MAX_STORED_CELLS) return false;
    if (*count == *cap) {
        size_t next = *cap ? *cap * 2 : 8;
        MpDimEntry *p = (MpDimEntry *)realloc(*arr, next * sizeof(MpDimEntry));
        if (!p) return false;
        *arr = p;
        *cap = next;
    }
    (*arr)[*count].index = index;
    (*arr)[*count].size = size;
    (*count)++;
    return true;
}

bool mp_sheet_set_col_width(MpSheet *sheet, uint32_t col, double width) {
    if (!sheet || col >= MP_WB_MAX_COLS || !isfinite(width) || width < 36.0 || width > 10000.0) return false;
    return dim_set(&sheet->col_widths, &sheet->col_width_count, &sheet->col_width_cap, col, width);
}

bool mp_sheet_set_row_height(MpSheet *sheet, uint32_t row, double height) {
    if (!sheet || row >= MP_WB_MAX_ROWS || !isfinite(height) || height < 18.0 || height > 10000.0) return false;
    return dim_set(&sheet->row_heights, &sheet->row_height_count, &sheet->row_height_cap, row, height);
}

MpWorkbook *mp_workbook_create(void) {
    MpWorkbook *wb = (MpWorkbook *)calloc(1, sizeof(MpWorkbook));
    if (!wb) return NULL;
    wb->version = 1;
    MpSheet *s = mp_workbook_add_sheet(wb, "sheet-1", "Data");
    if (!s) { mp_workbook_free(wb); return NULL; }
    wb->active_sheet_id = mp_strdup(s->id);
    if (!wb->active_sheet_id) { mp_workbook_free(wb); return NULL; }
    return wb;
}

void mp_workbook_free(MpWorkbook *wb) {
    if (!wb) return;
    for (size_t i = 0; i < wb->sheet_count; i++) sheet_free(wb->sheets[i]);
    free(wb->sheets);
    free(wb->active_sheet_id);
    for (size_t i = 0; i < wb->linked_count; i++) {
        free(wb->linked_cells[i].id);
        free(wb->linked_cells[i].sheet_id);
        free(wb->linked_cells[i].address);
        free(wb->linked_cells[i].last_text);
    }
    free(wb->linked_cells);
    free(wb);
}

MpSheet *mp_workbook_add_sheet(MpWorkbook *wb, const char *id, const char *name) {
    if (!wb || !id || !*id || !name || !*name) return NULL;
    if (wb->sheet_count >= MP_WB_MAX_SHEETS) return NULL;
    if (strlen(id) > 128 || strlen(name) > 100) return NULL;
    for (const char *p = name; *p; p++) {
        if (*p == '\r' || *p == '\n') return NULL;
    }
    for (size_t i = 0; i < wb->sheet_count; i++) {
        if (strcmp(wb->sheets[i]->id, id) == 0) return NULL;
        if (mp_ascii_casecmp(wb->sheets[i]->name, name) == 0) return NULL;
    }
    if (wb->sheet_count == wb->sheet_cap) {
        size_t next = wb->sheet_cap ? wb->sheet_cap * 2 : 4;
        MpSheet **p = (MpSheet **)realloc(wb->sheets, next * sizeof(MpSheet *));
        if (!p) return NULL;
        wb->sheets = p;
        wb->sheet_cap = next;
    }
    MpSheet *s = (MpSheet *)calloc(1, sizeof(MpSheet));
    if (!s) return NULL;
    s->id = mp_strdup(id);
    s->name = mp_strdup(name);
    if (!s->id || !s->name) { sheet_free(s); return NULL; }
    wb->sheets[wb->sheet_count++] = s;
    return s;
}

MpWorkbook *mp_workbook_clone(const MpWorkbook *wb) {
    if (!wb) return NULL;
    MpWorkbook *copy = (MpWorkbook *)calloc(1, sizeof(MpWorkbook));
    if (!copy) return NULL;
    copy->version = wb->version;
    for (size_t i = 0; i < wb->sheet_count; i++) {
        const MpSheet *src = wb->sheets[i];
        MpSheet *dst = mp_workbook_add_sheet(copy, src->id, src->name);
        if (!dst) { mp_workbook_free(copy); return NULL; }
        dst->has_default_col_width = src->has_default_col_width;
        dst->default_col_width = src->default_col_width;
        dst->has_default_row_height = src->has_default_row_height;
        dst->default_row_height = src->default_row_height;
        for (size_t j = 0; j < src->slot_cap; j++) {
            if (src->slots[j].key != MP_KEY_EMPTY && src->slots[j].key != MP_KEY_TOMB) {
                if (!sheet_put_cell(dst, src->slots[j].row, src->slots[j].col,
                                    src->slots[j].input, src->slots[j].len, NULL)) {
                    mp_workbook_free(copy); return NULL;
                }
            }
        }
        for (size_t j = 0; j < src->col_width_count; j++) {
            if (!mp_sheet_set_col_width(dst, src->col_widths[j].index, src->col_widths[j].size)) {
                mp_workbook_free(copy); return NULL;
            }
        }
        for (size_t j = 0; j < src->row_height_count; j++) {
            if (!mp_sheet_set_row_height(dst, src->row_heights[j].index, src->row_heights[j].size)) {
                mp_workbook_free(copy); return NULL;
            }
        }
    }
    copy->active_sheet_id = mp_strdup(wb->active_sheet_id ? wb->active_sheet_id :
                                      (copy->sheet_count ? copy->sheets[0]->id : ""));
    if (!copy->active_sheet_id) { mp_workbook_free(copy); return NULL; }
    for (size_t i = 0; i < wb->linked_count; i++) {
        const MpLinkedCell *lc = &wb->linked_cells[i];
        if (!mp_workbook_set_linked_cell(copy, lc->id, lc->sheet_id, lc->address, lc->last_text)) {
            mp_workbook_free(copy); return NULL;
        }
    }
    return copy;
}

MpSheet *mp_workbook_find_sheet_by_id(const MpWorkbook *wb, const char *id) {
    if (!wb || !id) return NULL;
    for (size_t i = 0; i < wb->sheet_count; i++) {
        if (strcmp(wb->sheets[i]->id, id) == 0) return wb->sheets[i];
    }
    return NULL;
}

MpSheet *mp_workbook_find_sheet(const MpWorkbook *wb, const char *id_or_name) {
    if (!wb || !id_or_name) return NULL;
    for (size_t i = 0; i < wb->sheet_count; i++) {
        if (strcmp(wb->sheets[i]->id, id_or_name) == 0 ||
            mp_ascii_casecmp(wb->sheets[i]->name, id_or_name) == 0) {
            return wb->sheets[i];
        }
    }
    return NULL;
}

bool mp_workbook_set_cell(MpWorkbook *wb, const char *sheet_id, const char *address,
                          const char *input, MpErrCode *out_err) {
    if (out_err) *out_err = MP_ERR_NONE;
    MpSheet *s = mp_workbook_find_sheet_by_id(wb, sheet_id);
    if (!s) { if (out_err) *out_err = MP_ERR_REF; return false; }
    MpCellCoord c;
    if (!address || !mp_parse_cell_address(address, strlen(address), &c)) {
        if (out_err) *out_err = MP_ERR_REF;
        return false;
    }
    const char *val = input ? input : "";
    return sheet_put_cell(s, c.row, c.col, val, strlen(val), out_err);
}

const char *mp_sheet_get_input(const MpSheet *sheet, int32_t row, int32_t col) {
    if (!sheet || row < 0 || col < 0) return "";
    MpCellSlot *slot = sheet_find_slot(sheet, pack_cell_key(row, col));
    return slot ? slot->input : "";
}

const char *mp_workbook_get_input(const MpWorkbook *wb, const char *sheet_id, const char *address) {
    MpSheet *s = mp_workbook_find_sheet_by_id(wb, sheet_id);
    MpCellCoord c;
    if (!s || !address || !mp_parse_cell_address(address, strlen(address), &c)) return "";
    return mp_sheet_get_input(s, c.row, c.col);
}

void mp_sheet_bounds(const MpSheet *sheet, int32_t *out_rows, int32_t *out_cols) {
    int32_t rows = 0, cols = 0;
    if (sheet && sheet->slots) {
        for (size_t i = 0; i < sheet->slot_cap; i++) {
            if (sheet->slots[i].key == MP_KEY_EMPTY || sheet->slots[i].key == MP_KEY_TOMB) continue;
            if (sheet->slots[i].len == 0) continue;
            if (sheet->slots[i].row + 1 > rows) rows = sheet->slots[i].row + 1;
            if (sheet->slots[i].col + 1 > cols) cols = sheet->slots[i].col + 1;
        }
    }
    if (out_rows) *out_rows = rows;
    if (out_cols) *out_cols = cols;
}

bool mp_workbook_has_content(const MpWorkbook *wb) {
    if (!wb) return false;
    if (wb->linked_count > 0) return true;
    for (size_t i = 0; i < wb->sheet_count; i++) {
        const MpSheet *s = wb->sheets[i];
        if (s->cell_count > 0 || s->col_width_count > 0 || s->row_height_count > 0 ||
            s->has_default_col_width || s->has_default_row_height) {
            return true;
        }
    }
    return false;
}

static bool is_valid_link_id(const char *id) {
    if (!id) return false;
    size_t n = strlen(id);
    if (n < 1 || n > 80) return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
    }
    return true;
}

bool mp_workbook_set_linked_cell(MpWorkbook *wb, const char *id, const char *sheet_id,
                                 const char *address, const char *last_text) {
    if (!wb || !is_valid_link_id(id) || !sheet_id || strlen(sheet_id) > 128) return false;
    const char *lt = last_text ? last_text : "";
    if (strlen(lt) > MP_MAX_TEXT_LEN) return false;
    char canon[16];
    const char *addr_clean = NULL;
    if (address != NULL) {
        MpCellCoord c;
        if (!mp_parse_cell_address(address, strlen(address), &c)) return false;
        mp_format_cell_address(c.row, c.col, canon);
        addr_clean = canon;
    }

    for (size_t i = 0; i < wb->linked_count; i++) {
        if (strcmp(wb->linked_cells[i].id, id) == 0) {
            char *ns = mp_strdup(sheet_id);
            char *na = addr_clean ? mp_strdup(addr_clean) : NULL;
            char *nl = mp_strdup(lt);
            if (!ns || (addr_clean && !na) || !nl) { free(ns); free(na); free(nl); return false; }
            free(wb->linked_cells[i].sheet_id);
            free(wb->linked_cells[i].address);
            free(wb->linked_cells[i].last_text);
            wb->linked_cells[i].sheet_id = ns;
            wb->linked_cells[i].address = na;
            wb->linked_cells[i].last_text = nl;
            return true;
        }
    }
    if (wb->linked_count >= MP_WB_MAX_LINKED_CELLS) return false;
    if (wb->linked_count == wb->linked_cap) {
        size_t next = wb->linked_cap ? wb->linked_cap * 2 : 8;
        MpLinkedCell *p = (MpLinkedCell *)realloc(wb->linked_cells, next * sizeof(MpLinkedCell));
        if (!p) return false;
        wb->linked_cells = p;
        wb->linked_cap = next;
    }
    MpLinkedCell *dst = &wb->linked_cells[wb->linked_count];
    dst->id = mp_strdup(id);
    dst->sheet_id = mp_strdup(sheet_id);
    dst->address = addr_clean ? mp_strdup(addr_clean) : NULL;
    dst->last_text = mp_strdup(lt);
    if (!dst->id || !dst->sheet_id || (addr_clean && !dst->address) || !dst->last_text) {
        free(dst->id); free(dst->sheet_id); free(dst->address); free(dst->last_text);
        return false;
    }
    wb->linked_count++;
    return true;
}

/* ============================================================================
 * Tarjan Cycle-Safe Evaluator (MpWbEval)
 * ============================================================================ */

typedef struct {
    uint64_t key; /* MP_KEY_EMPTY if unoccupied */
    MpVal    val;
} EvalCacheSlot;

typedef struct {
    uint64_t key;
    size_t   index;
    size_t   min_ancestor_cycle;
    bool     ephemeral;
} EvalFrame;

struct MpWbEval {
    const MpWorkbook *wb;
    EvalCacheSlot    *cache;
    size_t            cache_cap;
    size_t            cache_count;
    EvalFrame         frames[MP_WB_MAX_REF_DEPTH + 8];
    size_t            frame_count;
    int64_t           remaining_range_cells;
};

static uint64_t pack_eval_key(size_t sheet_idx, int32_t row, int32_t col) {
    return ((uint64_t)sheet_idx << 34) | ((uint64_t)(uint32_t)row << 14) | (uint64_t)(uint32_t)col;
}

static bool eval_cache_rehash(MpWbEval *ev, size_t new_cap) {
    EvalCacheSlot *ns = (EvalCacheSlot *)malloc(new_cap * sizeof(EvalCacheSlot));
    if (!ns) return false;
    for (size_t i = 0; i < new_cap; i++) {
        ns[i].key = MP_KEY_EMPTY;
        ns[i].val = mp_val_empty();
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < ev->cache_cap; i++) {
        if (ev->cache[i].key == MP_KEY_EMPTY) continue;
        size_t idx = (size_t)(hash_u64(ev->cache[i].key) & mask);
        while (ns[idx].key != MP_KEY_EMPTY) idx = (idx + 1) & mask;
        ns[idx] = ev->cache[i];
    }
    free(ev->cache);
    ev->cache = ns;
    ev->cache_cap = new_cap;
    return true;
}

static const MpVal *eval_cache_get(const MpWbEval *ev, uint64_t key) {
    if (!ev->cache_cap) return NULL;
    size_t mask = ev->cache_cap - 1;
    size_t idx = (size_t)(hash_u64(key) & mask);
    for (size_t p = 0; p < ev->cache_cap; p++) {
        if (ev->cache[idx].key == MP_KEY_EMPTY) return NULL;
        if (ev->cache[idx].key == key) return &ev->cache[idx].val;
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static void eval_cache_put(MpWbEval *ev, uint64_t key, const MpVal *val) {
    if (ev->cache_cap == 0 || (ev->cache_count + 1) * 10 >= ev->cache_cap * 7) {
        size_t next = ev->cache_cap ? ev->cache_cap * 2 : 64;
        if (!eval_cache_rehash(ev, next)) return;
    }
    size_t mask = ev->cache_cap - 1;
    size_t idx = (size_t)(hash_u64(key) & mask);
    while (ev->cache[idx].key != MP_KEY_EMPTY && ev->cache[idx].key != key) {
        idx = (idx + 1) & mask;
    }
    if (ev->cache[idx].key == key) {
        mp_val_free(&ev->cache[idx].val);
        ev->cache[idx].val = mp_val_clone(val);
    } else {
        ev->cache[idx].key = key;
        ev->cache[idx].val = mp_val_clone(val);
        ev->cache_count++;
    }
}

MpWbEval *mp_workbook_eval_create(const MpWorkbook *wb) {
    if (!wb) return NULL;
    MpWbEval *ev = (MpWbEval *)calloc(1, sizeof(MpWbEval));
    if (!ev) return NULL;
    ev->wb = wb;
    ev->remaining_range_cells = MP_WB_MAX_RANGE_CELLS;
    return ev;
}

void mp_workbook_eval_free(MpWbEval *ev) {
    if (!ev) return;
    if (ev->cache) {
        for (size_t i = 0; i < ev->cache_cap; i++) {
            if (ev->cache[i].key != MP_KEY_EMPTY) mp_val_free(&ev->cache[i].val);
        }
        free(ev->cache);
    }
    free(ev);
}

static int find_sheet_index(const MpWorkbook *wb, const char *id_or_name, int origin_idx) {
    if (!id_or_name) return origin_idx;
    for (size_t i = 0; i < wb->sheet_count; i++) {
        if (strcmp(wb->sheets[i]->id, id_or_name) == 0 ||
            mp_ascii_casecmp(wb->sheets[i]->name, id_or_name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void mark_all_ephemeral(MpWbEval *ev) {
    for (size_t i = 0; i < ev->frame_count; i++) ev->frames[i].ephemeral = true;
}

typedef struct {
    MpWbEval *ev;
    int       sheet_idx;
    int       depth;
} CellEvalBridge;

static MpVal wb_eval_get(MpWbEval *ev, int sheet_idx, int32_t row, int32_t col, int depth);

static MpVal bridge_resolve_ref(void *user, const char *ref, const char *sheet_name) {
    CellEvalBridge *br = (CellEvalBridge *)user;
    int target = find_sheet_index(br->ev->wb, sheet_name, br->sheet_idx);
    if (target < 0) return mp_val_error(MP_ERR_REF);
    MpCellCoord c;
    if (!ref || !mp_parse_cell_address(ref, strlen(ref), &c)) return mp_val_error(MP_ERR_REF);
    return wb_eval_get(br->ev, target, c.row, c.col, br->depth + 1);
}

static MpErrCode bridge_range_bounds(CellEvalBridge *br, const char *start_ref, const char *end_ref,
                                     const char *sheet_name, int *out_target,
                                     int32_t *r0, int32_t *r1, int32_t *c0, int32_t *c1) {
    int target = find_sheet_index(br->ev->wb, sheet_name, br->sheet_idx);
    if (target < 0) return MP_ERR_REF;
    MpCellCoord a, b;
    if (!start_ref || !end_ref ||
        !mp_parse_cell_address(start_ref, strlen(start_ref), &a) ||
        !mp_parse_cell_address(end_ref, strlen(end_ref), &b)) {
        return MP_ERR_REF;
    }
    *r0 = a.row < b.row ? a.row : b.row;
    *r1 = a.row > b.row ? a.row : b.row;
    *c0 = a.col < b.col ? a.col : b.col;
    *c1 = a.col > b.col ? a.col : b.col;
    int64_t rows = (int64_t)(*r1 - *r0 + 1);
    int64_t cols = (int64_t)(*c1 - *c0 + 1);
    int64_t area = rows * cols;
    if (area > MP_WB_MAX_RANGE_CELLS) return MP_ERR_NUM;
    br->ev->remaining_range_cells -= area;
    if (br->ev->remaining_range_cells < 0) {
        mark_all_ephemeral(br->ev);
        return MP_ERR_NUM;
    }
    *out_target = target;
    return MP_ERR_NONE;
}

static MpVal bridge_resolve_range(void *user, const char *start_ref, const char *end_ref, const char *sheet_name) {
    CellEvalBridge *br = (CellEvalBridge *)user;
    int target = -1;
    int32_t r0 = 0, r1 = 0, c0 = 0, c1 = 0;
    MpErrCode e = bridge_range_bounds(br, start_ref, end_ref, sheet_name, &target, &r0, &r1, &c0, &c1);
    if (e != MP_ERR_NONE) return mp_val_error(e);
    size_t rows = (size_t)(r1 - r0 + 1), cols = (size_t)(c1 - c0 + 1);
    MpVal rng = mp_val_range_alloc(rows, cols);
    if (rng.type != MP_VAL_RANGE) return rng;
    size_t idx = 0;
    for (int32_t r = r0; r <= r1; r++) {
        for (int32_t c = c0; c <= c1; c++) {
            MpVal cell = wb_eval_get(br->ev, target, r, c, br->depth + 1);
            if (cell.type == MP_VAL_ERROR) {
                MpErrCode ce = cell.u.err;
                mp_val_free(&cell);
                mp_val_free(&rng);
                return mp_val_error(ce);
            }
            rng.u.range.items[idx++] = cell;
        }
    }
    return rng;
}

static MpVal bridge_resolve_range_matrix(void *user, const char *start_ref, const char *end_ref, const char *sheet_name) {
    CellEvalBridge *br = (CellEvalBridge *)user;
    int target = -1;
    int32_t r0 = 0, r1 = 0, c0 = 0, c1 = 0;
    MpErrCode e = bridge_range_bounds(br, start_ref, end_ref, sheet_name, &target, &r0, &r1, &c0, &c1);
    if (e != MP_ERR_NONE) return mp_val_error(e);
    size_t rows = (size_t)(r1 - r0 + 1), cols = (size_t)(c1 - c0 + 1);
    MpVal rng = mp_val_range_alloc(rows, cols);
    if (rng.type != MP_VAL_RANGE) return rng;
    size_t idx = 0;
    for (int32_t r = r0; r <= r1; r++) {
        for (int32_t c = c0; c <= c1; c++) {
            MpVal cell = wb_eval_get(br->ev, target, r, c, br->depth + 1);
            if (cell.type == MP_VAL_ERROR && cell.u.err == MP_ERR_CYCLE) {
                mp_val_free(&cell);
                mp_val_free(&rng);
                return mp_val_error(MP_ERR_CYCLE);
            }
            rng.u.range.items[idx++] = cell;
        }
    }
    return rng;
}

static MpVal wb_eval_literal(const char *input, size_t ilen) {
    if (input[0] == '\'') return mp_val_string(input + 1, ilen - 1);
    if (ilen == 4 && mp_ascii_ncasecmp(input, "TRUE", 4) == 0) return mp_val_bool(true);
    if (ilen == 5 && mp_ascii_ncasecmp(input, "FALSE", 5) == 0) return mp_val_bool(false);
    double num = 0.0;
    if (mp_parse_number_literal(input, ilen, &num)) return mp_val_number(num);
    return mp_val_string(input, ilen);
}

static MpVal wb_eval_get(MpWbEval *ev, int sheet_idx, int32_t row, int32_t col, int depth) {
    if (sheet_idx < 0 || (size_t)sheet_idx >= ev->wb->sheet_count) return mp_val_error(MP_ERR_REF);
    if (depth > MP_WB_MAX_REF_DEPTH) {
        mark_all_ephemeral(ev);
        return mp_val_error(MP_ERR_NUM);
    }

    uint64_t key = pack_eval_key((size_t)sheet_idx, row, col);

    /* Check visiting stack for circular reference */
    for (size_t i = 0; i < ev->frame_count; i++) {
        if (ev->frames[i].key == key) {
            size_t target_idx = ev->frames[i].index;
            for (size_t j = 0; j < ev->frame_count; j++) {
                if (ev->frames[j].index > target_idx && target_idx < ev->frames[j].min_ancestor_cycle) {
                    ev->frames[j].min_ancestor_cycle = target_idx;
                }
            }
            return mp_val_error(MP_ERR_CYCLE);
        }
    }

    /* Check memoization cache */
    const MpVal *cached = eval_cache_get(ev, key);
    if (cached) return mp_val_clone(cached);

    const MpSheet *sheet = ev->wb->sheets[sheet_idx];
    MpCellSlot *slot = sheet_find_slot(sheet, pack_cell_key(row, col));
    if (!slot || slot->len == 0) {
        MpVal res = mp_val_empty();
        eval_cache_put(ev, key, &res);
        return res;
    }

    if (slot->input[0] != '=') {
        MpVal res = wb_eval_literal(slot->input, slot->len);
        eval_cache_put(ev, key, &res);
        return res;
    }

    /* Formula evaluation with Tarjan cycle frame */
    size_t fidx = ev->frame_count++;
    ev->frames[fidx].key = key;
    ev->frames[fidx].index = fidx;
    ev->frames[fidx].min_ancestor_cycle = SIZE_MAX;
    ev->frames[fidx].ephemeral = false;

    CellEvalBridge br = { ev, sheet_idx, depth };
    MpEvalCtx ctx = { &br, bridge_resolve_ref, bridge_resolve_range, bridge_resolve_range_matrix, NULL };

    MpVal res = mp_eval_expr(slot->input, slot->len, &ctx);
    if (res.type == MP_VAL_RANGE) {
        mp_val_free(&res);
        res = mp_val_error(MP_ERR_VALUE);
    }

    size_t fin_idx = ev->frames[fidx].index;
    size_t fin_min = ev->frames[fidx].min_ancestor_cycle;
    bool   fin_eph = ev->frames[fidx].ephemeral;
    ev->frame_count--;

    if (!fin_eph && fin_min >= fin_idx) {
        eval_cache_put(ev, key, &res);
    }
    if (ev->frame_count > 0) {
        EvalFrame *parent = &ev->frames[ev->frame_count - 1];
        if (fin_eph) parent->ephemeral = true;
        if (fin_min < fin_idx && fin_min < parent->min_ancestor_cycle) {
            parent->min_ancestor_cycle = fin_min;
        }
    }
    return res;
}

MpVal mp_workbook_eval_context(MpWbEval *ev, const char *sheet_id, const char *address) {
    if (!ev || !ev->wb || !sheet_id || !address) return mp_val_error(MP_ERR_REF);
    int sidx = find_sheet_index(ev->wb, sheet_id, -1);
    if (sidx < 0) return mp_val_error(MP_ERR_REF);
    MpCellCoord c;
    if (!mp_parse_cell_address(address, strlen(address), &c)) return mp_val_error(MP_ERR_REF);
    ev->remaining_range_cells = MP_WB_MAX_RANGE_CELLS;
    MpVal v = wb_eval_get(ev, sidx, c.row, c.col, 0);
    if (v.type == MP_VAL_EMPTY) return mp_val_cstr("");
    return v;
}

MpVal mp_workbook_eval_cell(const MpWorkbook *wb, const char *sheet_id, const char *address) {
    MpWbEval *ev = mp_workbook_eval_create(wb);
    if (!ev) return mp_val_error(MP_ERR_ERROR);
    MpVal v = mp_workbook_eval_context(ev, sheet_id, address);
    mp_workbook_eval_free(ev);
    return v;
}

/* ============================================================================
 * Structural Worksheet Axis Operations (mp_workbook_edit_axis)
 * ============================================================================ */

static int32_t edited_index(int32_t value, int32_t index, int32_t count, bool remove) {
    if (remove) {
        if (value < index) return value;
        if (value >= index + count) return value - count;
        return -1; /* deleted */
    }
    return (value >= index) ? (value + count) : value;
}

static bool rewrite_formula_axis(const char *formula, const MpSheet *origin, const MpSheet *target,
                                 MpAxis axis, int32_t index, int32_t count, bool remove, MpBuf *out) {
    size_t len = strlen(formula);
    if (len == 0 || formula[0] != '=') return mp_buf_push_bytes(out, formula, len);

    int32_t limit = (axis == MP_AXIS_ROW) ? MP_WB_MAX_ROWS : MP_WB_MAX_COLS;
    MpBuf s1, s2;
    mp_buf_init(&s1); mp_buf_init(&s2);
    size_t i = 0;

    while (i < len) {
        if (formula[i] == '"') {
            size_t start = i++;
            while (i < len) {
                if (formula[i] == '"') {
                    if (i + 1 < len && formula[i + 1] == '"') { i += 2; continue; }
                    i++; break;
                }
                i++;
            }
            if (!mp_buf_push_bytes(out, formula + start, i - start)) goto oom;
            continue;
        }

        if (i == 0 || !is_word_or_dot(formula[i - 1])) {
            mp_buf_clear(&s1);
            size_t q1_len = match_sheet_qualifier(formula, len, i, &s1, NULL);
            size_t ref1_pos = i + q1_len;
            size_t ref1_len = match_a1_ref(formula, len, ref1_pos);
            if (ref1_len > 0) {
                size_t match_end = ref1_pos + ref1_len;
                bool has_range = false;
                size_t q2_pos = 0, q2_len = 0, ref2_pos = 0, ref2_len = 0;
                mp_buf_clear(&s2);

                /* Check optional : [sheet2!]ref2 */
                size_t p = match_end;
                while (p < len && isspace((unsigned char)formula[p])) p++;
                if (p < len && formula[p] == ':') {
                    p++;
                    while (p < len && isspace((unsigned char)formula[p])) p++;
                    q2_pos = p;
                    q2_len = match_sheet_qualifier(formula, len, p, &s2, NULL);
                    ref2_pos = p + q2_len;
                    ref2_len = match_a1_ref(formula, len, ref2_pos);
                    if (ref2_len > 0) {
                        has_range = true;
                        match_end = ref2_pos + ref2_len;
                    }
                }

                bool right_bad = (match_end < len && is_word_or_dot(formula[match_end])) ||
                                 followed_by_open_paren(formula, len, match_end);
                if (!right_bad) {
                    const char *sh1 = (q1_len > 0) ? (s1.data ? s1.data : "") : NULL;
                    const char *sh2 = (has_range && q2_len > 0) ? (s2.data ? s2.data : "") : NULL;
                    bool conflict_sheets = (sh1 && sh2 && mp_ascii_casecmp(sh1, sh2) != 0);
                    const char *sh_eff = sh1 ? sh1 : sh2;
                    bool applies = !conflict_sheets &&
                                   (sh_eff ? (mp_ascii_casecmp(sh_eff, target->name) == 0)
                                           : (strcmp(origin->id, target->id) == 0));

                    RefParts a, b;
                    bool parsed = applies && parse_ref_parts(formula + ref1_pos, ref1_len, &a) &&
                                  (!has_range || parse_ref_parts(formula + ref2_pos, ref2_len, &b));
                    if (parsed) {
                        int32_t *af = (axis == MP_AXIS_ROW) ? &a.row : &a.col;
                        int32_t *bf = (axis == MP_AXIS_ROW) ? &b.row : &b.col;
                        bool bad = false;
                        if (has_range && remove) {
                            bool rev = (*af > *bf);
                            int32_t low = rev ? *bf : *af;
                            int32_t high = rev ? *af : *bf;
                            int32_t left = (low < index) ? low
                                         : (low >= index + count) ? (low - count)
                                         : (high >= index + count) ? index : -1;
                            int32_t right = (high >= index + count) ? (high - count)
                                          : (high < index) ? high
                                          : (low < index) ? (index - 1) : -1;
                            if (left < 0 || right < 0 || left > right) bad = true;
                            else { *af = rev ? right : left; *bf = rev ? left : right; }
                        } else {
                            int32_t na = edited_index(*af, index, count, remove);
                            if (na < 0 || na >= limit) bad = true;
                            else *af = na;
                            if (!bad && has_range) {
                                int32_t nb = edited_index(*bf, index, count, remove);
                                if (nb < 0 || nb >= limit) bad = true;
                                else *bf = nb;
                            }
                        }
                        if (bad) {
                            if (!mp_buf_push_cstr(out, "#REF!")) goto oom;
                        } else {
                            char fa[20], fb[20];
                            format_ref_parts(&a, fa);
                            if (q1_len > 0 && !mp_buf_push_bytes(out, formula + i, q1_len)) goto oom;
                            if (!mp_buf_push_cstr(out, fa)) goto oom;
                            if (has_range) {
                                format_ref_parts(&b, fb);
                                if (!mp_buf_push_char(out, ':')) goto oom;
                                if (q2_len > 0 && !mp_buf_push_bytes(out, formula + q2_pos, q2_len)) goto oom;
                                if (!mp_buf_push_cstr(out, fb)) goto oom;
                            }
                        }
                        i = match_end;
                        continue;
                    }
                    /* Not applicable to target sheet: copy entire match verbatim so inner parts aren't re-scanned */
                    if (!mp_buf_push_bytes(out, formula + i, match_end - i)) goto oom;
                    i = match_end;
                    continue;
                }
            }
        }
        if (!mp_buf_push_char(out, formula[i++])) goto oom;
    }

    mp_buf_free(&s1);
    mp_buf_free(&s2);
    return true;
oom:
    mp_buf_free(&s1);
    mp_buf_free(&s2);
    return false;
}

MpWorkbook *mp_workbook_edit_axis(const MpWorkbook *wb, const char *sheet_id,
                                  MpAxis axis, int32_t index, int32_t count, bool remove) {
    if (!wb || !sheet_id) return NULL;
    int32_t limit = (axis == MP_AXIS_ROW) ? MP_WB_MAX_ROWS : MP_WB_MAX_COLS;
    if (index < 0 || index >= limit || count < 1 || index + count > limit) return NULL;
    if (!mp_workbook_find_sheet_by_id(wb, sheet_id)) return NULL;

    MpWorkbook *next = mp_workbook_clone(wb);
    if (!next) return NULL;
    MpSheet *target = mp_workbook_find_sheet_by_id(next, sheet_id);

    /* Move sparse cells in target sheet */
    MpCellSlot *old_slots = target->slots;
    size_t old_cap = target->slot_cap;
    target->slots = NULL;
    target->slot_cap = 0;
    target->cell_count = 0;
    target->slot_used = 0;

    for (size_t i = 0; i < old_cap; i++) {
        if (old_slots[i].key == MP_KEY_EMPTY || old_slots[i].key == MP_KEY_TOMB) continue;
        int32_t r = old_slots[i].row, c = old_slots[i].col;
        int32_t *field = (axis == MP_AXIS_ROW) ? &r : &c;
        int32_t nv = edited_index(*field, index, count, remove);
        if (nv >= limit) {
            /* Free remaining old slots and abort transaction */
            for (size_t j = i; j < old_cap; j++) {
                if (old_slots[j].key != MP_KEY_EMPTY && old_slots[j].key != MP_KEY_TOMB) free(old_slots[j].input);
            }
            free(old_slots);
            mp_workbook_free(next);
            return NULL;
        }
        if (nv >= 0) {
            *field = nv;
            if (!sheet_put_cell(target, r, c, old_slots[i].input, old_slots[i].len, NULL)) {
                for (size_t j = i; j < old_cap; j++) {
                    if (old_slots[j].key != MP_KEY_EMPTY && old_slots[j].key != MP_KEY_TOMB) free(old_slots[j].input);
                }
                free(old_slots);
                mp_workbook_free(next);
                return NULL;
            }
        }
        free(old_slots[i].input);
    }
    free(old_slots);

    /* Shift linked cells on target sheet */
    for (size_t i = 0; i < next->linked_count; i++) {
        MpLinkedCell *lc = &next->linked_cells[i];
        if (strcmp(lc->sheet_id, sheet_id) != 0 || !lc->address) continue;
        MpCellCoord p;
        if (!mp_parse_cell_address(lc->address, strlen(lc->address), &p)) continue;
        int32_t *field = (axis == MP_AXIS_ROW) ? &p.row : &p.col;
        int32_t nv = edited_index(*field, index, count, remove);
        if (nv < 0 || nv >= limit) {
            free(lc->address);
            lc->address = NULL;
        } else {
            *field = nv;
            char abuf[16];
            mp_format_cell_address(p.row, p.col, abuf);
            char *na = mp_strdup(abuf);
            if (!na) { mp_workbook_free(next); return NULL; }
            free(lc->address);
            lc->address = na;
        }
    }

    /* Shift row heights / column widths */
    MpDimEntry **dims = (axis == MP_AXIS_ROW) ? &target->row_heights : &target->col_widths;
    size_t *dcount = (axis == MP_AXIS_ROW) ? &target->row_height_count : &target->col_width_count;
    size_t w = 0;
    for (size_t i = 0; i < *dcount; i++) {
        int32_t after = edited_index((int32_t)(*dims)[i].index, index, count, remove);
        if (after >= 0 && after < limit) {
            (*dims)[w].index = (uint32_t)after;
            (*dims)[w].size = (*dims)[i].size;
            w++;
        }
    }
    *dcount = w;

    /* Rewrite formulas across ALL sheets */
    MpBuf fb;
    mp_buf_init(&fb);
    for (size_t si = 0; si < next->sheet_count; si++) {
        MpSheet *sh = next->sheets[si];
        for (size_t j = 0; j < sh->slot_cap; j++) {
            if (sh->slots[j].key == MP_KEY_EMPTY || sh->slots[j].key == MP_KEY_TOMB) continue;
            if (sh->slots[j].len == 0 || sh->slots[j].input[0] != '=') continue;
            mp_buf_clear(&fb);
            if (!rewrite_formula_axis(sh->slots[j].input, sh, target, axis, index, count, remove, &fb)) {
                mp_buf_free(&fb);
                mp_workbook_free(next);
                return NULL;
            }
            char *ns = mp_strdup_n(fb.data ? fb.data : "", fb.len);
            if (!ns) { mp_buf_free(&fb); mp_workbook_free(next); return NULL; }
            free(sh->slots[j].input);
            sh->slots[j].input = ns;
            sh->slots[j].len = fb.len;
        }
    }
    mp_buf_free(&fb);
    return next;
}

/* ============================================================================
 * CommonMark Fence Helpers & Live Linked Cells
 * ============================================================================ */

bool mp_wb_is_fence_open(const char *line, size_t len, char *out_ch, size_t *out_count) {
    if (!line) return false;
    size_t i = 0;
    size_t spaces = 0;
    while (i < len && line[i] == ' ' && spaces < 3) { i++; spaces++; }
    if (i >= len || (line[i] != '`' && line[i] != '~')) return false;
    char ch = line[i];
    size_t count = 0;
    while (i < len && line[i] == ch) { i++; count++; }
    if (count < 3) return false;
    /* CommonMark: backtick fence info string cannot contain any backtick! */
    if (ch == '`') {
        for (size_t k = i; k < len; k++) {
            if (line[k] == '`') return false;
        }
    }
    if (out_ch) *out_ch = ch;
    if (out_count) *out_count = count;
    return true;
}

bool mp_wb_is_fence_close(const char *line, size_t len, char fence_ch, size_t fence_count) {
    if (!line || (fence_ch != '`' && fence_ch != '~') || fence_count < 3) return false;
    size_t i = 0;
    size_t spaces = 0;
    while (i < len && line[i] == ' ' && spaces < 3) { i++; spaces++; }
    size_t count = 0;
    while (i < len && line[i] == fence_ch) { i++; count++; }
    if (count < fence_count) return false;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i < len && line[i] == '\r') i++;
    if (i < len && line[i] == '\n') i++;
    return i == len;
}

bool mp_escape_linked_text(const char *text, size_t len, MpBuf *out) {
    if (!out) return false;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (c == '&') { if (!mp_buf_push_cstr(out, "&amp;")) return false; }
        else if (c == '<') { if (!mp_buf_push_cstr(out, "&lt;")) return false; }
        else if (c == '>') { if (!mp_buf_push_cstr(out, "&gt;")) return false; }
        else if (c == '\r') {
            if (i + 1 < len && text[i + 1] == '\n') i++;
            if (!mp_buf_push_cstr(out, "&#10;")) return false;
        } else if (c == '\n') {
            if (!mp_buf_push_cstr(out, "&#10;")) return false;
        } else if (c == '\t') {
            if (!mp_buf_push_cstr(out, "&#9;")) return false;
        } else if (strchr("\\`*_{}[]()|~!", c) != NULL) {
            if (!mp_buf_push_char(out, '\\') || !mp_buf_push_char(out, c)) return false;
        } else {
            if (!mp_buf_push_char(out, c)) return false;
        }
    }
    return true;
}

static bool is_md_escapable_punct(char c) {
    return strchr("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~", c) != NULL;
}

static char *decode_link_label(const char *s, size_t len) {
    MpBuf b;
    mp_buf_init(&b);
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\\' && i + 1 < len && is_md_escapable_punct(s[i + 1])) {
            mp_buf_push_char(&b, s[++i]);
        } else if (s[i] == '&') {
            size_t semi = i + 1;
            while (semi < len && semi - i <= 16 && s[semi] != ';' && s[semi] != '&') semi++;
            if (semi < len && s[semi] == ';') {
                const char *ent = s + i + 1;
                size_t elen = semi - (i + 1);
                bool handled = true;
                if (elen == 3 && mp_ascii_ncasecmp(ent, "amp", 3) == 0) mp_buf_push_char(&b, '&');
                else if (elen == 2 && mp_ascii_ncasecmp(ent, "lt", 2) == 0) mp_buf_push_char(&b, '<');
                else if (elen == 2 && mp_ascii_ncasecmp(ent, "gt", 2) == 0) mp_buf_push_char(&b, '>');
                else if (elen == 4 && mp_ascii_ncasecmp(ent, "quot", 4) == 0) mp_buf_push_char(&b, '"');
                else if (elen == 4 && mp_ascii_ncasecmp(ent, "apos", 4) == 0) mp_buf_push_char(&b, '\'');
                else if (elen == 4 && mp_ascii_ncasecmp(ent, "nbsp", 4) == 0) mp_buf_push_u32_utf8(&b, 0x00A0);
                else if (elen >= 2 && ent[0] == '#') {
                    uint32_t cp = 0;
                    bool ok = true;
                    if (ent[1] == 'x' || ent[1] == 'X') {
                        if (elen < 3) ok = false;
                        for (size_t k = 2; k < elen && ok; k++) {
                            char ch = ent[k];
                            uint32_t d = 0;
                            if (ch >= '0' && ch <= '9') d = (uint32_t)(ch - '0');
                            else if (ch >= 'a' && ch <= 'f') d = (uint32_t)(ch - 'a' + 10);
                            else if (ch >= 'A' && ch <= 'F') d = (uint32_t)(ch - 'A' + 10);
                            else { ok = false; break; }
                            if (cp > 0x10FFFF) cp = 0x110000;
                            else cp = (cp << 4) | d;
                        }
                    } else {
                        for (size_t k = 1; k < elen && ok; k++) {
                            if (!is_ascii_digit(ent[k])) { ok = false; break; }
                            if (cp > 0x10FFFF) cp = 0x110000;
                            else cp = cp * 10 + (uint32_t)(ent[k] - '0');
                        }
                    }
                    if (ok) {
                        mp_buf_push_u32_utf8(&b, (cp > 0 && cp <= 0x10FFFF) ? cp : 0xFFFD);
                    } else {
                        handled = false;
                    }
                } else {
                    handled = false;
                }
                if (handled) { i = semi; continue; }
            }
            mp_buf_push_char(&b, '&');
        } else {
            mp_buf_push_char(&b, s[i]);
        }
    }
    /* Strip sole zero-width space U+200B (E2 80 8B) */
    if (b.len == 3 && (unsigned char)b.data[0] == 0xE2 &&
        (unsigned char)b.data[1] == 0x80 && (unsigned char)b.data[2] == 0x8B) {
        mp_buf_clear(&b);
    }
    return mp_buf_detach(&b, NULL);
}

bool mp_unescape_linked_text(const char *label, size_t len, MpBuf *out) {
    if (!out) return false;
    if (!label || len == 0) return true;
    char *dec = decode_link_label(label, len);
    if (!dec) return false;
    size_t dlen = strlen(dec);
    bool ok = true;
    for (size_t i = 0; i < dlen; i++) {
        /* Strip all U+200B zero-width space placeholders (E2 80 8B) */
        if (i + 2 < dlen &&
            (unsigned char)dec[i] == 0xE2 &&
            (unsigned char)dec[i + 1] == 0x80 &&
            (unsigned char)dec[i + 2] == 0x8B) {
            i += 2;
            continue;
        }
        if (!mp_buf_push_char(out, dec[i])) { ok = false; break; }
    }
    free(dec);
    return ok;
}

void mp_raw_cell_links_free(MpRawCellLink *links, size_t count) {
    if (!links) return;
    for (size_t i = 0; i < count; i++) free(links[i].text);
    free(links);
}

bool mp_find_raw_cell_links(const char *source, size_t len,
                            MpRawCellLink **out_links, size_t *out_count) {
    if (!out_links || !out_count) return false;
    *out_links = NULL;
    *out_count = 0;
    if (!source || len == 0) return true;

    MpRawCellLink *arr = NULL;
    size_t count = 0, cap = 0;
    char fence_ch = 0;
    size_t fence_cnt = 0;
    bool in_comment = false;
    bool first_line = true;
    size_t offset = 0;

    static const char PREFIX[] = "](#markpad-cell-";
    const size_t PREFIX_LEN = sizeof(PREFIX) - 1;

    while (offset < len) {
        size_t nl = offset;
        while (nl < len && source[nl] != '\n') nl++;
        size_t line_end = (nl < len) ? nl + 1 : len;
        const char *line = source + offset;
        size_t llen = line_end - offset;

        const char *check = line;
        size_t clen = llen;
        if (first_line && clen >= 3 && (unsigned char)check[0] == 0xEF &&
            (unsigned char)check[1] == 0xBB && (unsigned char)check[2] == 0xBF) {
            check += 3;
            clen -= 3;
        }
        first_line = false;

        if (fence_ch) {
            if (mp_wb_is_fence_close(check, clen, fence_ch, fence_cnt)) {
                fence_ch = 0;
                fence_cnt = 0;
            }
            offset = line_end;
            continue;
        }
        char oc = 0;
        size_t ocnt = 0;
        if (mp_wb_is_fence_open(check, clen, &oc, &ocnt)) {
            fence_ch = oc;
            fence_cnt = ocnt;
            offset = line_end;
            continue;
        }
        /* Skip ONLY 4-space indented code lines (/^ {4}/), allowing tab-indented lines! */
        if (clen >= 4 && memcmp(check, "    ", 4) == 0) {
            offset = line_end;
            continue;
        }

        size_t code_ticks = 0;
        for (size_t i = 0; i < llen; i++) {
            if (in_comment) {
                const char *end = NULL;
                for (size_t k = i; k + 3 <= llen; k++) {
                    if (memcmp(line + k, "-->", 3) == 0) { end = line + k; break; }
                }
                if (!end) break;
                in_comment = false;
                i = (size_t)(end - line) + 2;
                continue;
            }
            if (i + 4 <= llen && memcmp(line + i, "<!--", 4) == 0) {
                in_comment = true;
                i += 3;
                continue;
            }
            if (line[i] == '\\') { i++; continue; }
            if (line[i] == '`') {
                size_t n = 1;
                while (i + n < llen && line[i + n] == '`') n++;
                if (code_ticks == 0) code_ticks = n;
                else if (code_ticks == n) code_ticks = 0;
                i += n - 1;
                continue;
            }
            if (code_ticks > 0 || line[i] != '[' || (i > 0 && line[i - 1] == '!')) continue;

            size_t end = i + 1;
            bool aborted = false;
            for (; end < llen; end++) {
                if (line[end] == '\\') { end++; continue; }
                if (line[end] == '[') { aborted = true; break; }
                if (line[end] == ']') break;
            }
            if (aborted || end >= llen) continue;
            if (end + PREFIX_LEN >= llen || memcmp(line + end, PREFIX, PREFIX_LEN) != 0) continue;

            size_t id_start = end + PREFIX_LEN;
            size_t id_end = id_start;
            while (id_end < llen && (isalnum((unsigned char)line[id_end]) ||
                   line[id_end] == '_' || line[id_end] == '-')) {
                id_end++;
            }
            size_t id_len = id_end - id_start;
            if (id_len < 1 || id_len > 80 || id_end >= llen || line[id_end] != ')') continue;

            if (count == cap) {
                size_t next = cap ? cap * 2 : 8;
                MpRawCellLink *np = (MpRawCellLink *)realloc(arr, next * sizeof(MpRawCellLink));
                if (!np) { mp_raw_cell_links_free(arr, count); return false; }
                arr = np;
                cap = next;
            }
            memcpy(arr[count].id, line + id_start, id_len);
            arr[count].id[id_len] = '\0';
            arr[count].from = offset + i + 1;
            arr[count].to = offset + end;
            arr[count].text = decode_link_label(line + i + 1, end - (i + 1));
            if (!arr[count].text) { mp_raw_cell_links_free(arr, count); return false; }
            count++;
            i = id_end;
        }
        offset = line_end;
    }

    *out_links = arr;
    *out_count = count;
    return true;
}

bool mp_prune_orphaned_linked_cells(MpWorkbook *wb, const char *body, size_t body_len) {
    if (!wb || wb->linked_count == 0) return false;
    static const char PFX[] = "#markpad-cell-";
    const size_t PFX_LEN = sizeof(PFX) - 1;

    bool *keep = (bool *)calloc(wb->linked_count, sizeof(bool));
    if (!keep) return false;

    if (body && body_len >= PFX_LEN) {
        for (size_t i = 0; i + PFX_LEN < body_len; i++) {
            if (body[i] != '#' || memcmp(body + i, PFX, PFX_LEN) != 0) continue;
            size_t id_start = i + PFX_LEN;
            size_t id_end = id_start;
            while (id_end < body_len && (isalnum((unsigned char)body[id_end]) ||
                   body[id_end] == '_' || body[id_end] == '-')) {
                id_end++;
            }
            size_t id_len = id_end - id_start;
            if (id_len >= 1 && id_len <= 80) {
                for (size_t k = 0; k < wb->linked_count; k++) {
                    if (strlen(wb->linked_cells[k].id) == id_len &&
                        memcmp(wb->linked_cells[k].id, body + id_start, id_len) == 0) {
                        keep[k] = true;
                    }
                }
            }
            if (id_end > i) i = id_end - 1;
        }
    }

    bool pruned = false;
    size_t w = 0;
    for (size_t i = 0; i < wb->linked_count; i++) {
        if (keep[i]) {
            if (w != i) wb->linked_cells[w] = wb->linked_cells[i];
            w++;
        } else {
            free(wb->linked_cells[i].id);
            free(wb->linked_cells[i].sheet_id);
            free(wb->linked_cells[i].address);
            free(wb->linked_cells[i].last_text);
            pruned = true;
        }
    }
    wb->linked_count = w;
    free(keep);
    return pruned;
}

/* ============================================================================
 * Wire-Compatible v1/v2 Markdown Workbook Codec
 * ============================================================================ */

static bool md_escape_text(const char *s, size_t len, bool is_heading, MpBuf *out) {
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '&') { if (!mp_buf_push_cstr(out, "&amp;")) return false; }
        else if (c == '<') { if (!mp_buf_push_cstr(out, "&lt;")) return false; }
        else if (c == '>') { if (!mp_buf_push_cstr(out, "&gt;")) return false; }
        else if (c == '\r') {
            if (i + 1 < len && s[i + 1] == '\n') i++;
            if (!mp_buf_push_cstr(out, "<br>")) return false;
        } else if (c == '\n') {
            if (!mp_buf_push_cstr(out, "<br>")) return false;
        } else if (strchr("\\`*_{}[]()|~", c) != NULL || (is_heading && c == '#')) {
            if (!mp_buf_push_char(out, '\\') || !mp_buf_push_char(out, c)) return false;
        } else {
            if (!mp_buf_push_char(out, c)) return false;
        }
    }
    return true;
}

typedef struct {
    int32_t row;
    int32_t col;
    char    addr[16];
} PopCell;

static int cmp_pop_cell(const void *a, const void *b) {
    const PopCell *pa = (const PopCell *)a;
    const PopCell *pb = (const PopCell *)b;
    if (pa->row != pb->row) return (pa->row < pb->row) ? -1 : 1;
    if (pa->col != pb->col) return (pa->col < pb->col) ? -1 : 1;
    return 0;
}

static bool build_visible_tables(const MpWorkbook *wb, MpBuf *out_md, bool *out_used_sparse) {
    *out_used_sparse = false;
    if (!mp_workbook_has_content(wb)) return true;

    MpWbEval *ev = mp_workbook_eval_create(wb);
    if (!ev) return false;

    size_t exported_cells = 0;
    MpBuf cell_fmt;
    mp_buf_init(&cell_fmt);

    for (size_t si = 0; si < wb->sheet_count; si++) {
        const MpSheet *s = wb->sheets[si];
        if (si > 0 && !mp_buf_push_bytes(out_md, "\n\n", 2)) goto fail;

        int32_t brows = 0, bcols = 0;
        mp_sheet_bounds(s, &brows, &bcols);
        int32_t rows = brows > 0 ? brows : 1;
        int32_t cols = bcols > 0 ? bcols : 1;
        uint64_t rect = (uint64_t)rows * (uint64_t)cols;

        if (!mp_buf_push_cstr(out_md, "## ") ||
            !md_escape_text(s->name, strlen(s->name), true, out_md) ||
            !mp_buf_push_bytes(out_md, "\n\n", 2)) goto fail;

        if ((uint64_t)exported_cells + rect <= MP_WB_MAX_EXPORTED_CELLS) {
            exported_cells += (size_t)rect;
            /* Header row */
            if (!mp_buf_push_cstr(out_md, "| ")) goto fail;
            for (int32_t c = 0; c < cols; c++) {
                char cname[8];
                mp_column_name(c, cname);
                if (c > 0 && !mp_buf_push_cstr(out_md, " | ")) goto fail;
                if (!mp_buf_push_cstr(out_md, cname)) goto fail;
            }
            if (!mp_buf_push_cstr(out_md, " |\n| ")) goto fail;
            for (int32_t c = 0; c < cols; c++) {
                if (c > 0 && !mp_buf_push_cstr(out_md, " | ")) goto fail;
                if (!mp_buf_push_cstr(out_md, "---")) goto fail;
            }
            if (!mp_buf_push_cstr(out_md, " |")) goto fail;

            for (int32_t r = 0; r < rows; r++) {
                if (!mp_buf_push_cstr(out_md, "\n| ")) goto fail;
                for (int32_t c = 0; c < cols; c++) {
                    char addr[16];
                    mp_format_cell_address(r, c, addr);
                    MpVal v = mp_workbook_eval_context(ev, s->id, addr);
                    mp_buf_clear(&cell_fmt);
                    mp_val_format(&v, &cell_fmt);
                    mp_val_free(&v);
                    if (c > 0 && !mp_buf_push_cstr(out_md, " | ")) goto fail;
                    if (!md_escape_text(cell_fmt.data ? cell_fmt.data : "", cell_fmt.len, false, out_md)) goto fail;
                }
                if (!mp_buf_push_cstr(out_md, " |")) goto fail;
            }
        } else {
            *out_used_sparse = true;
            PopCell *pop = NULL;
            size_t pcount = 0;
            if (s->cell_count > 0) {
                pop = (PopCell *)malloc(s->cell_count * sizeof(PopCell));
                if (!pop) goto fail;
                for (size_t j = 0; j < s->slot_cap; j++) {
                    if (s->slots[j].key == MP_KEY_EMPTY || s->slots[j].key == MP_KEY_TOMB) continue;
                    if (s->slots[j].len == 0) continue;
                    pop[pcount].row = s->slots[j].row;
                    pop[pcount].col = s->slots[j].col;
                    mp_format_cell_address(s->slots[j].row, s->slots[j].col, pop[pcount].addr);
                    pcount++;
                }
                if (pcount > 1) qsort(pop, pcount, sizeof(PopCell), cmp_pop_cell);
            }
            size_t rem_budget = (exported_cells < MP_WB_MAX_EXPORTED_CELLS)
                                ? (MP_WB_MAX_EXPORTED_CELLS - exported_cells) : 0;
            size_t max_rows = rem_budget / 2;
            size_t limit = (pcount <= max_rows) ? pcount : (max_rows > 0 ? max_rows - 1 : 0);

            if (!mp_buf_push_cstr(out_md, "| Cell | Value |\n| --- | --- |")) { free(pop); goto fail; }
            for (size_t k = 0; k < limit; k++) {
                MpVal v = mp_workbook_eval_context(ev, s->id, pop[k].addr);
                mp_buf_clear(&cell_fmt);
                mp_val_format(&v, &cell_fmt);
                mp_val_free(&v);
                if (!mp_buf_push_cstr(out_md, "\n| ") ||
                    !mp_buf_push_cstr(out_md, pop[k].addr) ||
                    !mp_buf_push_cstr(out_md, " | ") ||
                    !md_escape_text(cell_fmt.data ? cell_fmt.data : "", cell_fmt.len, false, out_md) ||
                    !mp_buf_push_cstr(out_md, " |")) {
                    free(pop); goto fail;
                }
            }
            if (pcount == 0) {
                if (!mp_buf_push_cstr(out_md, "\n|  |  |")) { free(pop); goto fail; }
            } else if (limit < pcount) {
                size_t omitted = pcount - limit;
                if (!mp_buf_push_fmt(out_md, "\n| \xE2\x80\xA6 | %lu more cell%s stored in Markpad metadata |",
                                     (unsigned long)omitted, omitted == 1 ? "" : "s")) {
                    free(pop); goto fail;
                }
            }
            free(pop);
            size_t added = (limit > 0 ? limit : 1) * 2;
            exported_cells = (exported_cells + added > MP_WB_MAX_EXPORTED_CELLS)
                             ? MP_WB_MAX_EXPORTED_CELLS : (exported_cells + added);
        }
    }

    mp_buf_free(&cell_fmt);
    mp_workbook_eval_free(ev);
    return true;
fail:
    mp_buf_free(&cell_fmt);
    mp_workbook_eval_free(ev);
    return false;
}

static bool wb_json_set_own(MpJson *obj, const char *key, MpJson *val) {
    if (!val) return false;
    if (!mp_json_object_set(obj, key, val)) {
        mp_json_free(val);
        return false;
    }
    return true;
}

static MpJson *workbook_to_json(const MpWorkbook *wb) {
    MpJson *root = mp_json_new_object();
    if (!root) return NULL;
    if (!wb_json_set_own(root, "version", mp_json_new_number(1.0))) { mp_json_free(root); return NULL; }
    MpJson *sheets = mp_json_new_array();
    if (!wb_json_set_own(root, "sheets", sheets)) { mp_json_free(root); return NULL; }

    for (size_t i = 0; i < wb->sheet_count; i++) {
        const MpSheet *s = wb->sheets[i];
        MpJson *sj = mp_json_new_object();
        if (!sj) { mp_json_free(root); return NULL; }
        if (!wb_json_set_own(sj, "id", mp_json_new_string(s->id, strlen(s->id))) ||
            !wb_json_set_own(sj, "name", mp_json_new_string(s->name, strlen(s->name)))) {
            mp_json_free(sj); mp_json_free(root); return NULL;
        }
        MpJson *cells = mp_json_new_object();
        if (!wb_json_set_own(sj, "cells", cells)) { mp_json_free(sj); mp_json_free(root); return NULL; }

        /* Sort cells by (row, col) for deterministic JSON output */
        if (s->cell_count > 0) {
            PopCell *pop = (PopCell *)malloc(s->cell_count * sizeof(PopCell));
            if (!pop) { mp_json_free(sj); mp_json_free(root); return NULL; }
            size_t pc = 0;
            for (size_t j = 0; j < s->slot_cap; j++) {
                if (s->slots[j].key == MP_KEY_EMPTY || s->slots[j].key == MP_KEY_TOMB) continue;
                if (s->slots[j].len == 0) continue;
                pop[pc].row = s->slots[j].row;
                pop[pc].col = s->slots[j].col;
                mp_format_cell_address(s->slots[j].row, s->slots[j].col, pop[pc].addr);
                pc++;
            }
            if (pc > 1) qsort(pop, pc, sizeof(PopCell), cmp_pop_cell);
            for (size_t k = 0; k < pc; k++) {
                MpCellSlot *sl = sheet_find_slot(s, pack_cell_key(pop[k].row, pop[k].col));
                if (sl && !wb_json_set_own(cells, pop[k].addr, mp_json_new_string(sl->input, sl->len))) {
                    free(pop); mp_json_free(sj); mp_json_free(root); return NULL;
                }
            }
            free(pop);
        }
        if (s->col_width_count > 0) {
            MpJson *cw = mp_json_new_object();
            if (!wb_json_set_own(sj, "columnWidths", cw)) { mp_json_free(sj); mp_json_free(root); return NULL; }
            for (size_t j = 0; j < s->col_width_count; j++) {
                char kbuf[16];
                snprintf(kbuf, sizeof(kbuf), "%u", (unsigned)s->col_widths[j].index);
                if (!wb_json_set_own(cw, kbuf, mp_json_new_number(s->col_widths[j].size))) {
                    mp_json_free(sj); mp_json_free(root); return NULL;
                }
            }
        }
        if (s->row_height_count > 0) {
            MpJson *rh = mp_json_new_object();
            if (!wb_json_set_own(sj, "rowHeights", rh)) { mp_json_free(sj); mp_json_free(root); return NULL; }
            for (size_t j = 0; j < s->row_height_count; j++) {
                char kbuf[16];
                snprintf(kbuf, sizeof(kbuf), "%u", (unsigned)s->row_heights[j].index);
                if (!wb_json_set_own(rh, kbuf, mp_json_new_number(s->row_heights[j].size))) {
                    mp_json_free(sj); mp_json_free(root); return NULL;
                }
            }
        }
        if (s->has_default_col_width && !wb_json_set_own(sj, "defaultColumnWidth", mp_json_new_number(s->default_col_width))) {
            mp_json_free(sj); mp_json_free(root); return NULL;
        }
        if (s->has_default_row_height && !wb_json_set_own(sj, "defaultRowHeight", mp_json_new_number(s->default_row_height))) {
            mp_json_free(sj); mp_json_free(root); return NULL;
        }
        if (!mp_json_array_push(sheets, sj)) { mp_json_free(sj); mp_json_free(root); return NULL; }
    }

    const char *active = wb->active_sheet_id ? wb->active_sheet_id : (wb->sheet_count ? wb->sheets[0]->id : "");
    if (!wb_json_set_own(root, "activeSheetId", mp_json_new_string(active, strlen(active)))) {
        mp_json_free(root); return NULL;
    }

    if (wb->linked_count > 0) {
        MpJson *lc = mp_json_new_object();
        if (!wb_json_set_own(root, "linkedCells", lc)) { mp_json_free(root); return NULL; }
        for (size_t i = 0; i < wb->linked_count; i++) {
            const MpLinkedCell *item = &wb->linked_cells[i];
            MpJson *lj = mp_json_new_object();
            if (!lj) { mp_json_free(root); return NULL; }
            if (!wb_json_set_own(lj, "sheetId", mp_json_new_string(item->sheet_id, strlen(item->sheet_id))) ||
                !wb_json_set_own(lj, "address", item->address ? mp_json_new_string(item->address, strlen(item->address))
                                                              : mp_json_new_null()) ||
                !wb_json_set_own(lj, "lastText", mp_json_new_string(item->last_text, strlen(item->last_text))) ||
                !wb_json_set_own(lc, item->id, lj)) {
                mp_json_free(lj); mp_json_free(root); return NULL;
            }
        }
    }
    return root;
}

static bool parse_uint_key(const char *k, uint32_t limit, uint32_t *out) {
    if (!k || !*k) return false;
    uint64_t v = 0;
    for (const char *p = k; *p; p++) {
        if (!is_ascii_digit(*p)) return false;
        v = v * 10 + (uint64_t)(*p - '0');
        if (v >= limit) return false;
    }
    *out = (uint32_t)v;
    return true;
}

static MpWorkbook *workbook_from_json(const MpJson *val) {
    if (!val || val->type != MP_JSON_OBJECT) return NULL;
    const MpJson *ver = mp_json_object_get(val, "version");
    const MpJson *sheets = mp_json_object_get(val, "sheets");
    if (!ver || ver->type != MP_JSON_NUMBER || ver->u.num != 1.0) return NULL;
    if (!sheets || sheets->type != MP_JSON_ARRAY || sheets->u.arr.count == 0 ||
        sheets->u.arr.count > MP_WB_MAX_SHEETS) return NULL;

    MpWorkbook *wb = (MpWorkbook *)calloc(1, sizeof(MpWorkbook));
    if (!wb) return NULL;
    wb->version = 1;
    size_t total_cells = 0;

    for (size_t i = 0; i < sheets->u.arr.count; i++) {
        const MpJson *sj = sheets->u.arr.items[i];
        if (!sj || sj->type != MP_JSON_OBJECT) { mp_workbook_free(wb); return NULL; }
        const MpJson *jid = mp_json_object_get(sj, "id");
        const MpJson *jname = mp_json_object_get(sj, "name");
        const MpJson *jcells = mp_json_object_get(sj, "cells");
        if (!jid || jid->type != MP_JSON_STRING || jid->u.str.len == 0 || jid->u.str.len > 128 ||
            strlen(jid->u.str.ptr) != jid->u.str.len) {
            mp_workbook_free(wb); return NULL;
        }
        if (!jname || jname->type != MP_JSON_STRING || jname->u.str.len == 0 || jname->u.str.len > 100) {
            mp_workbook_free(wb); return NULL;
        }
        /* Reject whitespace-only name or CR/LF/NUL */
        bool non_ws = false;
        for (size_t k = 0; k < jname->u.str.len; k++) {
            char ch = jname->u.str.ptr[k];
            if (ch == '\r' || ch == '\n' || ch == '\0') { mp_workbook_free(wb); return NULL; }
            if (!isspace((unsigned char)ch)) non_ws = true;
        }
        if (!non_ws || !jcells || jcells->type != MP_JSON_OBJECT) { mp_workbook_free(wb); return NULL; }

        MpSheet *s = mp_workbook_add_sheet(wb, jid->u.str.ptr, jname->u.str.ptr);
        if (!s) { mp_workbook_free(wb); return NULL; }

        for (size_t j = 0; j < jcells->u.obj.count; j++) {
            if (++total_cells > MP_WB_MAX_STORED_CELLS) { mp_workbook_free(wb); return NULL; }
            const char *addr = jcells->u.obj.pairs[j].key;
            const MpJson *cv = jcells->u.obj.pairs[j].val;
            if (!cv || cv->type != MP_JSON_STRING || cv->u.str.len > MP_MAX_TEXT_LEN) {
                mp_workbook_free(wb); return NULL;
            }
            MpCellCoord coord;
            if (!mp_parse_cell_address(addr, strlen(addr), &coord)) { mp_workbook_free(wb); return NULL; }
            if (sheet_find_slot(s, pack_cell_key(coord.row, coord.col)) != NULL) {
                mp_workbook_free(wb); return NULL; /* duplicate canonical address */
            }
            if (cv->u.str.len > 0) {
                if (!sheet_put_cell(s, coord.row, coord.col, cv->u.str.ptr, cv->u.str.len, NULL)) {
                    mp_workbook_free(wb); return NULL;
                }
            }
        }

        const MpJson *cw = mp_json_object_get(sj, "columnWidths");
        if (cw) {
            if (cw->type != MP_JSON_OBJECT || cw->u.obj.count > MP_WB_MAX_STORED_CELLS) { mp_workbook_free(wb); return NULL; }
            for (size_t j = 0; j < cw->u.obj.count; j++) {
                uint32_t idx = 0;
                const MpJson *sv = cw->u.obj.pairs[j].val;
                if (!parse_uint_key(cw->u.obj.pairs[j].key, MP_WB_MAX_COLS, &idx) ||
                    !sv || sv->type != MP_JSON_NUMBER || !mp_sheet_set_col_width(s, idx, sv->u.num)) {
                    mp_workbook_free(wb); return NULL;
                }
            }
        }
        const MpJson *rh = mp_json_object_get(sj, "rowHeights");
        if (rh) {
            if (rh->type != MP_JSON_OBJECT || rh->u.obj.count > MP_WB_MAX_STORED_CELLS) { mp_workbook_free(wb); return NULL; }
            for (size_t j = 0; j < rh->u.obj.count; j++) {
                uint32_t idx = 0;
                const MpJson *sv = rh->u.obj.pairs[j].val;
                if (!parse_uint_key(rh->u.obj.pairs[j].key, MP_WB_MAX_ROWS, &idx) ||
                    !sv || sv->type != MP_JSON_NUMBER || !mp_sheet_set_row_height(s, idx, sv->u.num)) {
                    mp_workbook_free(wb); return NULL;
                }
            }
        }
        const MpJson *dcw = mp_json_object_get(sj, "defaultColumnWidth");
        if (dcw) {
            if (dcw->type != MP_JSON_NUMBER || !isfinite(dcw->u.num) || dcw->u.num < 36.0 || dcw->u.num > 10000.0) {
                mp_workbook_free(wb); return NULL;
            }
            s->has_default_col_width = true;
            s->default_col_width = dcw->u.num;
        }
        const MpJson *drh = mp_json_object_get(sj, "defaultRowHeight");
        if (drh) {
            if (drh->type != MP_JSON_NUMBER || !isfinite(drh->u.num) || drh->u.num < 18.0 || drh->u.num > 10000.0) {
                mp_workbook_free(wb); return NULL;
            }
            s->has_default_row_height = true;
            s->default_row_height = drh->u.num;
        }
    }

    const MpJson *active = mp_json_object_get(val, "activeSheetId");
    const char *chosen_active = wb->sheets[0]->id;
    if (active && active->type == MP_JSON_STRING && mp_workbook_find_sheet_by_id(wb, active->u.str.ptr)) {
        chosen_active = active->u.str.ptr;
    }
    wb->active_sheet_id = mp_strdup(chosen_active);
    if (!wb->active_sheet_id) { mp_workbook_free(wb); return NULL; }

    const MpJson *lc = mp_json_object_get(val, "linkedCells");
    if (lc) {
        if (lc->type != MP_JSON_OBJECT || lc->u.obj.count > MP_WB_MAX_LINKED_CELLS) {
            mp_workbook_free(wb); return NULL;
        }
        for (size_t i = 0; i < lc->u.obj.count; i++) {
            const char *lid = lc->u.obj.pairs[i].key;
            const MpJson *lv = lc->u.obj.pairs[i].val;
            if (!lv || lv->type != MP_JSON_OBJECT) { mp_workbook_free(wb); return NULL; }
            const MpJson *lsid = mp_json_object_get(lv, "sheetId");
            const MpJson *laddr = mp_json_object_get(lv, "address");
            const MpJson *ltxt = mp_json_object_get(lv, "lastText");
            if (!lsid || lsid->type != MP_JSON_STRING ||
                !ltxt || ltxt->type != MP_JSON_STRING ||
                !laddr || (laddr->type != MP_JSON_NULL && laddr->type != MP_JSON_STRING)) {
                mp_workbook_free(wb); return NULL;
            }
            const char *addr_s = (laddr->type == MP_JSON_STRING) ? laddr->u.str.ptr : NULL;
            if (!mp_workbook_set_linked_cell(wb, lid, lsid->u.str.ptr, addr_s, ltxt->u.str.ptr)) {
                mp_workbook_free(wb); return NULL;
            }
        }
    }
    return wb;
}

static bool has_crlf(const char *s, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (s[i] == '\r' && s[i + 1] == '\n') return true;
    }
    return false;
}

static bool push_with_eol(MpBuf *out, const char *s, size_t len, bool crlf) {
    if (!crlf) return mp_buf_push_bytes(out, s, len);
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n') {
            if (!mp_buf_push_bytes(out, "\r\n", 2)) return false;
        } else {
            if (!mp_buf_push_char(out, s[i])) return false;
        }
    }
    return true;
}

bool mp_doc_serialize_workbook(const char *body, size_t body_len,
                               const MpWorkbook *wb, int use_crlf, MpBuf *out) {
    if (!out) return false;
    const char *b = body ? body : "";
    if (!wb || !mp_workbook_has_content(wb)) {
        return mp_buf_push_bytes(out, b, body_len);
    }

    MpBuf visible;
    mp_buf_init(&visible);
    bool used_sparse = false;
    if (!build_visible_tables(wb, &visible, &used_sparse)) {
        mp_buf_free(&visible);
        return false;
    }
    if (visible.len == 0) {
        mp_buf_free(&visible);
        return mp_buf_push_bytes(out, b, body_len);
    }

    /* Check BOM on body */
    const char *body_nobom = b;
    size_t nobom_len = body_len;
    if (nobom_len >= 3 && (unsigned char)b[0] == 0xEF &&
        (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) {
        body_nobom += 3;
        nobom_len -= 3;
    }

    bool crlf = (use_crlf >= 0) ? (use_crlf != 0) : has_crlf(b, body_len);
    const char *eol = crlf ? "\r\n" : "\n";

    const char *logical_sep = "\n\n";
    if (nobom_len == 0 ||
        (nobom_len >= 2 && body_nobom[nobom_len - 2] == '\n' && body_nobom[nobom_len - 1] == '\n') ||
        (nobom_len >= 4 && memcmp(body_nobom + nobom_len - 4, "\r\n\r\n", 4) == 0)) {
        logical_sep = "";
    } else if (nobom_len >= 1 && body_nobom[nobom_len - 1] == '\n') {
        logical_sep = "\n";
    }

    bool needs_v2 = (wb->linked_count > 0) || used_sparse;
    for (size_t i = 0; !needs_v2 && i < wb->sheet_count; i++) {
        if (wb->sheets[i]->has_default_col_width || wb->sheets[i]->has_default_row_height) needs_v2 = true;
    }
    int version = needs_v2 ? 2 : 1;

    char vhash[9];
    mp_workbook_checksum(visible.data, visible.len, vhash);

    MpJson *meta = mp_json_new_object();
    MpJson *wbj = workbook_to_json(wb);
    if (!meta || !wbj) { mp_json_free(meta); mp_json_free(wbj); mp_buf_free(&visible); return false; }
    mp_json_object_set(meta, "version", mp_json_new_number((double)version));
    mp_json_object_set(meta, "separator", mp_json_new_string(logical_sep, strlen(logical_sep)));
    mp_json_object_set(meta, "visibleHash", mp_json_new_string(vhash, 8));
    mp_json_object_set(meta, "workbook", wbj);

    MpBuf json_buf, payload;
    mp_buf_init(&json_buf);
    mp_buf_init(&payload);
    bool ok = mp_json_stringify(meta, &json_buf, 0) &&
              mp_uri_encode_workbook(json_buf.data ? json_buf.data : "", json_buf.len, &payload);
    mp_json_free(meta);
    mp_buf_free(&json_buf);

    if (ok) {
        ok = mp_buf_push_bytes(out, b, body_len) &&
             push_with_eol(out, logical_sep, strlen(logical_sep), crlf) &&
             mp_buf_push_fmt(out, "<!-- markpad:workbook:v%d:start -->%s", version, eol) &&
             mp_buf_push_fmt(out, "<!-- markpad:workbook:v%d:data ", version) &&
             mp_buf_push_bytes(out, payload.data ? payload.data : "", payload.len) &&
             mp_buf_push_fmt(out, " -->%s", eol) &&
             push_with_eol(out, visible.data, visible.len, crlf) &&
             mp_buf_push_fmt(out, "%s<!-- markpad:workbook:v%d:end -->%s", eol, version, eol);
    }

    mp_buf_free(&payload);
    mp_buf_free(&visible);
    return ok;
}

static bool is_inside_fence(const char *prefix, size_t len) {
    char fence_ch = 0;
    size_t fence_cnt = 0;
    bool first = true;
    size_t i = 0;
    while (i <= len) {
        size_t nl = i;
        while (nl < len && prefix[nl] != '\n') nl++;
        size_t line_len = nl - i;
        if (line_len > 0 && prefix[i + line_len - 1] == '\r') line_len--;
        const char *line = prefix + i;
        if (first) {
            first = false;
            if (line_len >= 3 && (unsigned char)line[0] == 0xEF &&
                (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) {
                line += 3;
                line_len -= 3;
            }
        }
        if (fence_ch) {
            if (mp_wb_is_fence_close(line, line_len, fence_ch, fence_cnt)) {
                fence_ch = 0;
                fence_cnt = 0;
            }
        } else {
            char oc = 0;
            size_t ocnt = 0;
            if (mp_wb_is_fence_open(line, line_len, &oc, &ocnt)) {
                fence_ch = oc;
                fence_cnt = ocnt;
            }
        }
        if (nl >= len) break;
        i = nl + 1;
    }
    return fence_ch != 0;
}

static bool find_last_workbook_marker(const char *scan, size_t slen, size_t *out_offset, int *out_ver) {
    static const char M1[] = "<!-- markpad:workbook:v1:start -->";
    static const char M2[] = "<!-- markpad:workbook:v2:start -->";
    const size_t MLEN = sizeof(M1) - 1;
    bool found = false;
    size_t best_off = 0;
    int best_ver = 0;

    size_t i = 0;
    while (i < slen) {
        size_t nl = i;
        while (nl < slen && scan[nl] != '\n') nl++;
        size_t llen = nl - i;
        if (llen > 0 && scan[i + llen - 1] == '\r') llen--;
        if (llen == MLEN) {
            if (memcmp(scan + i, M1, MLEN) == 0) { found = true; best_off = i; best_ver = 1; }
            else if (memcmp(scan + i, M2, MLEN) == 0) { found = true; best_off = i; best_ver = 2; }
        }
        i = (nl < slen) ? (nl + 1) : slen;
    }
    if (found) {
        *out_offset = best_off;
        if (out_ver) *out_ver = best_ver;
    }
    return found;
}

bool mp_doc_extract_workbook_slice(const char *source, size_t len, size_t *out_start_offset) {
    if (!source || len < 34 || !out_start_offset) return false;
    bool has_bom = (len >= 3 && (unsigned char)source[0] == 0xEF &&
                    (unsigned char)source[1] == 0xBB && (unsigned char)source[2] == 0xBF);
    const char *scan = has_bom ? source + 3 : source;
    size_t slen = has_bom ? len - 3 : len;
    size_t off = 0;
    if (!find_last_workbook_marker(scan, slen, &off, NULL)) return false;
    if (is_inside_fence(scan, off)) return false;
    *out_start_offset = (has_bom ? 3 : 0) + off;
    return true;
}

void mp_doc_parse_result_free(MpDocParseResult *res) {
    if (!res) return;
    free(res->body);
    mp_workbook_free(res->workbook);
    free(res->warning);
    memset(res, 0, sizeof(*res));
}

static bool doc_unchanged(const char *input, size_t len, const char *warning, MpDocParseResult *out) {
    memset(out, 0, sizeof(*out));
    out->body = mp_strdup_n(input ? input : "", len);
    out->body_len = len;
    out->workbook = mp_workbook_create();
    out->warning = warning ? mp_strdup(warning) : NULL;
    if (!out->body || !out->workbook || (warning && !out->warning)) {
        mp_doc_parse_result_free(out);
        return false;
    }
    return true;
}

bool mp_doc_parse_workbook(const char *input, size_t len, MpDocParseResult *out) {
    if (!out) return false;
    const char *text = input ? input : "";

    bool has_bom = (len >= 3 && (unsigned char)text[0] == 0xEF &&
                    (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF);
    const char *scan = has_bom ? text + 3 : text;
    size_t slen = has_bom ? len - 3 : len;

    size_t off = 0;
    int ver = 0;
    if (!find_last_workbook_marker(scan, slen, &off, &ver)) {
        return doc_unchanged(text, len, NULL, out);
    }
    if (is_inside_fence(scan, off)) {
        return doc_unchanged(text, len, NULL, out);
    }

    /* Normalize \r\n -> \n in tail */
    MpBuf tail;
    mp_buf_init(&tail);
    for (size_t i = off; i < slen; i++) {
        if (scan[i] == '\r' && i + 1 < slen && scan[i + 1] == '\n') continue;
        if (!mp_buf_push_char(&tail, scan[i])) { mp_buf_free(&tail); return false; }
    }

    char start_line[64], data_pfx[64], end_line[64];
    snprintf(start_line, sizeof(start_line), "<!-- markpad:workbook:v%d:start -->\n", ver);
    snprintf(data_pfx,   sizeof(data_pfx),   "<!-- markpad:workbook:v%d:data ", ver);
    snprintf(end_line,   sizeof(end_line),   "\n<!-- markpad:workbook:v%d:end -->", ver);

    size_t start_len = strlen(start_line);
    size_t dpfx_len = strlen(data_pfx);
    size_t end_len = strlen(end_line);

    const char *ts = tail.data ? tail.data : "";
    size_t tlen = tail.len;

    /* Optional single trailing \n */
    size_t effective_tlen = tlen;
    if (effective_tlen > 0 && ts[effective_tlen - 1] == '\n') effective_tlen--;

    if (effective_tlen < start_len + dpfx_len + end_len ||
        memcmp(ts, start_line, start_len) != 0 ||
        memcmp(ts + start_len, data_pfx, dpfx_len) != 0 ||
        memcmp(ts + effective_tlen - end_len, end_line, end_len) != 0) {
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The Markpad spreadsheet section is incomplete or has text after it. Its original Markdown has been kept in the document.", out);
    }

    /* Find end of data line */
    size_t dstart = start_len + dpfx_len;
    size_t dnl = dstart;
    while (dnl < effective_tlen && ts[dnl] != '\n') dnl++;
    if (dnl < dstart + 4 || dnl >= effective_tlen - end_len || memcmp(ts + dnl - 4, " -->", 4) != 0) {
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The Markpad spreadsheet section is incomplete or has text after it. Its original Markdown has been kept in the document.", out);
    }

    const char *payload_ptr = ts + dstart;
    size_t payload_len = (dnl - 4) - dstart;
    if (payload_len == 0 || payload_len > MP_WB_MAX_META_BYTES) {
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet metadata is too large to import safely. Its original Markdown has been kept.", out);
    }

    const char *vis_ptr = ts + dnl + 1;
    size_t vis_len = (effective_tlen - end_len) - (dnl + 1);

    MpBuf decoded;
    mp_buf_init(&decoded);
    if (!mp_uri_decode(payload_ptr, payload_len, &decoded)) {
        mp_buf_free(&decoded);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet section could not be imported (corrupt URI metadata). Its original Markdown has been kept in the document.", out);
    }

    MpJson *meta = mp_json_parse(decoded.data ? decoded.data : "", decoded.len);
    mp_buf_free(&decoded);
    if (!meta || meta->type != MP_JSON_OBJECT) {
        mp_json_free(meta);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet section could not be imported (corrupt JSON metadata). Its original Markdown has been kept in the document.", out);
    }

    const MpJson *mver = mp_json_object_get(meta, "version");
    const MpJson *msep = mp_json_object_get(meta, "separator");
    const MpJson *mhash = mp_json_object_get(meta, "visibleHash");
    const MpJson *mwb = mp_json_object_get(meta, "workbook");

    bool meta_ok = mver && mver->type == MP_JSON_NUMBER && mver->u.num == (double)ver &&
                   msep && msep->type == MP_JSON_STRING &&
                   (strcmp(msep->u.str.ptr, "") == 0 || strcmp(msep->u.str.ptr, "\n") == 0 || strcmp(msep->u.str.ptr, "\n\n") == 0) &&
                   mhash && mhash->type == MP_JSON_STRING && mwb;
    if (!meta_ok) {
        mp_json_free(meta);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet section could not be imported (unsupported metadata). Its original Markdown has been kept in the document.", out);
    }

    MpWorkbook *wb = workbook_from_json(mwb);
    if (!wb) {
        mp_json_free(meta);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet section could not be imported (invalid workbook). Its original Markdown has been kept in the document.", out);
    }

    /* Check visible table checksum against external edits */
    char actual_hash[9];
    mp_workbook_checksum(vis_ptr, vis_len, actual_hash);
    if (strcmp(actual_hash, mhash->u.str.ptr) != 0) {
        mp_workbook_free(wb);
        mp_json_free(meta);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The saved spreadsheet tables were edited outside the spreadsheet. Their Markdown has been kept in the document so those edits are not overwritten; the sidebar starts with an empty Data tab.", out);
    }

    /* Verify decoded workbook produces the same visible table hash */
    MpBuf rebuilt;
    mp_buf_init(&rebuilt);
    bool dummy_sparse = false;
    bool built_ok = build_visible_tables(wb, &rebuilt, &dummy_sparse);
    char rebuilt_hash[9];
    rebuilt_hash[0] = '\0';
    if (built_ok && rebuilt.len > 0) mp_workbook_checksum(rebuilt.data, rebuilt.len, rebuilt_hash);
    mp_buf_free(&rebuilt);

    if (!built_ok || strcmp(rebuilt_hash, mhash->u.str.ptr) != 0) {
        mp_workbook_free(wb);
        mp_json_free(meta);
        mp_buf_free(&tail);
        return doc_unchanged(text, len,
            "The spreadsheet metadata and displayed tables disagree. Their original Markdown has been kept in the document.", out);
    }

    /* Strip separator (trying CRLF variant first, then LF) */
    size_t strip_len = 0;
    const char *sep_s = msep->u.str.ptr;
    size_t sep_l = msep->u.str.len;
    if (sep_l > 0) {
        const char *win_sep = (sep_l == 1) ? "\r\n" : "\r\n\r\n";
        size_t win_len = sep_l * 2;
        if (off >= win_len && memcmp(scan + off - win_len, win_sep, win_len) == 0) {
            strip_len = win_len;
        } else if (off >= sep_l && memcmp(scan + off - sep_l, sep_s, sep_l) == 0) {
            strip_len = sep_l;
        } else {
            mp_workbook_free(wb);
            mp_json_free(meta);
            mp_buf_free(&tail);
            return doc_unchanged(text, len,
                "The spreadsheet section could not be imported (separator changed). Its original Markdown has been kept in the document.", out);
        }
    }

    MpBuf body_buf;
    mp_buf_init(&body_buf);
    if (has_bom) mp_buf_push_bytes(&body_buf, "\xEF\xBB\xBF", 3);
    mp_buf_push_bytes(&body_buf, scan, off - strip_len);

    mp_json_free(meta);
    mp_buf_free(&tail);

    if (body_buf.oom) {
        mp_buf_free(&body_buf);
        mp_workbook_free(wb);
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->body = mp_buf_detach(&body_buf, &out->body_len);
    out->workbook = wb;
    out->warning = NULL;
    return true;
}

/* ============================================================================
 * Smart RFC-4180 CSV & TSV Paste Parser (mp_parse_delimited_table)
 * ============================================================================ */

void mp_delimited_table_free(MpDelimitedTable *tbl) {
    if (!tbl) return;
    for (size_t r = 0; r < tbl->row_count; r++) {
        for (size_t c = 0; c < tbl->rows[r].count; c++) free(tbl->rows[r].cells[c]);
        free(tbl->rows[r].cells);
    }
    free(tbl->rows);
    tbl->rows = NULL;
    tbl->row_count = 0;
}

typedef struct {
    MpDelimitedTable tbl;
    bool           **quoted;
    size_t          *qcap;
    size_t           rcap;
    bool             unclosed_quote;
} RfcParseOut;

static void rfc_free(RfcParseOut *r) {
    for (size_t i = 0; i < r->tbl.row_count; i++) free(r->quoted[i]);
    free(r->quoted);
    free(r->qcap);
    mp_delimited_table_free(&r->tbl);
    memset(r, 0, sizeof(*r));
}

static bool rfc_new_row(RfcParseOut *r) {
    if (r->tbl.row_count == r->rcap) {
        size_t next = r->rcap ? r->rcap * 2 : 8;
        MpDelimitedRow *nr = (MpDelimitedRow *)realloc(r->tbl.rows, next * sizeof(MpDelimitedRow));
        bool **nq = (bool **)realloc(r->quoted, next * sizeof(bool *));
        size_t *nc = (size_t *)realloc(r->qcap, next * sizeof(size_t));
        if (!nr || !nq || !nc) return false;
        r->tbl.rows = nr;
        r->quoted = nq;
        r->qcap = nc;
        r->rcap = next;
    }
    size_t idx = r->tbl.row_count++;
    r->tbl.rows[idx].cells = NULL;
    r->tbl.rows[idx].count = 0;
    r->quoted[idx] = NULL;
    r->qcap[idx] = 0;
    return true;
}

static bool rfc_push_field(RfcParseOut *r, const char *s, size_t len, bool was_quoted) {
    size_t ridx = r->tbl.row_count - 1;
    MpDelimitedRow *row = &r->tbl.rows[ridx];
    if (row->count == r->qcap[ridx]) {
        size_t next = r->qcap[ridx] ? r->qcap[ridx] * 2 : 4;
        char **nc = (char **)realloc(row->cells, next * sizeof(char *));
        bool *nq = (bool *)realloc(r->quoted[ridx], next * sizeof(bool));
        if (!nc || !nq) return false;
        row->cells = nc;
        r->quoted[ridx] = nq;
        r->qcap[ridx] = next;
    }
    char *copy = mp_strdup_n(s ? s : "", len);
    if (!copy) return false;
    row->cells[row->count] = copy;
    r->quoted[ridx][row->count] = was_quoted;
    row->count++;
    return true;
}

static bool has_unquoted_tab(const char *s, size_t len) {
    bool in_q = false, at_start = true;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (in_q) {
            if (c == '"') {
                if (i + 1 < len && s[i + 1] == '"') i++;
                else in_q = false;
            }
        } else if (at_start && c == '"') {
            in_q = true;
            at_start = false;
        } else if (c == '\t') {
            return true;
        } else if (c == '\n') {
            at_start = true;
        } else {
            at_start = false;
        }
    }
    return false;
}

static bool parse_rfc4180(const char *s, size_t len, char delim, RfcParseOut *out) {
    memset(out, 0, sizeof(*out));
    if (!rfc_new_row(out)) return false;

    MpBuf field;
    mp_buf_init(&field);
    bool in_q = false, was_q = false, at_start = true;

    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (in_q) {
            if (c == '"') {
                if (i + 1 < len && s[i + 1] == '"') {
                    if (!mp_buf_push_char(&field, '"')) goto fail;
                    i++;
                } else {
                    in_q = false;
                }
            } else {
                if (!mp_buf_push_char(&field, c)) goto fail;
            }
        } else if (at_start && c == '"') {
            in_q = true;
            was_q = true;
            at_start = false;
        } else if (c == delim) {
            if (!rfc_push_field(out, field.data ? field.data : "", field.len, was_q)) goto fail;
            mp_buf_clear(&field);
            was_q = false;
            at_start = true;
        } else if (c == '\n') {
            if (!rfc_push_field(out, field.data ? field.data : "", field.len, was_q)) goto fail;
            if (!rfc_new_row(out)) goto fail;
            mp_buf_clear(&field);
            was_q = false;
            at_start = true;
        } else {
            if (!mp_buf_push_char(&field, c)) goto fail;
            at_start = false;
        }
    }
    if (!rfc_push_field(out, field.data ? field.data : "", field.len, was_q)) goto fail;
    mp_buf_free(&field);

    /* Drop trailing empty unquoted row after final '\n' */
    if (len > 0 && s[len - 1] == '\n' && out->tbl.row_count > 1) {
        size_t last = out->tbl.row_count - 1;
        if (out->tbl.rows[last].count == 1 &&
            out->tbl.rows[last].cells[0][0] == '\0' &&
            !out->quoted[last][0]) {
            free(out->tbl.rows[last].cells[0]);
            free(out->tbl.rows[last].cells);
            free(out->quoted[last]);
            out->tbl.row_count--;
        }
    }
    out->unclosed_quote = in_q;
    return true;
fail:
    mp_buf_free(&field);
    rfc_free(out);
    return false;
}

static bool has_any_currency(const char *s, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        if (mp_is_currency_cp(mp_utf8_next(s, len, &pos))) return true;
    }
    return false;
}

static bool has_any_letter(const char *s, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        if (mp_is_letter_cp(mp_utf8_next(s, len, &pos))) return true;
    }
    return false;
}

/* Matches ^[+-]?\s*(?:\p{Sc}\s*)?[+-]?\s*\d{1,3}(?:,\d{3})+(?:\.\d+)?(?:\s*\p{Sc})?$ */
static bool is_thousands_number(const char *s, size_t len) {
    size_t pos = 0;
    uint32_t cps[256];
    size_t n = 0;
    while (pos < len && n < 256) {
        uint32_t cp = mp_utf8_next(s, len, &pos);
        if (cp == 0x2212) cp = '-';
        cps[n++] = cp;
    }
    if (pos < len) return false;
    size_t i = 0;
    if (i < n && (cps[i] == '+' || cps[i] == '-')) { i++; while (i < n && wb_is_ws_cp(cps[i])) i++; }
    if (i < n && mp_is_currency_cp(cps[i])) { i++; while (i < n && wb_is_ws_cp(cps[i])) i++; }
    if (i < n && (cps[i] == '+' || cps[i] == '-')) { i++; while (i < n && wb_is_ws_cp(cps[i])) i++; }
    size_t d = 0;
    while (i < n && cps[i] >= '0' && cps[i] <= '9' && d < 3) { i++; d++; }
    if (d < 1) return false;
    size_t groups = 0;
    while (i + 3 < n && cps[i] == ',' &&
           cps[i+1] >= '0' && cps[i+1] <= '9' &&
           cps[i+2] >= '0' && cps[i+2] <= '9' &&
           cps[i+3] >= '0' && cps[i+3] <= '9') {
        i += 4; groups++;
    }
    if (groups < 1) return false;
    if (i < n && cps[i] == '.') {
        i++;
        size_t f = 0;
        while (i < n && cps[i] >= '0' && cps[i] <= '9') { i++; f++; }
        if (f == 0) return false;
    }
    size_t ws = i;
    while (ws < n && wb_is_ws_cp(cps[ws])) ws++;
    if (ws < n && mp_is_currency_cp(cps[ws])) i = ws + 1;
    return i == n;
}

static bool is_single_formatted_number(const char *s, size_t len) {
    size_t lo = 0, hi = len;
    while (lo < hi && isspace((unsigned char)s[lo])) lo++;
    while (hi > lo && isspace((unsigned char)s[hi - 1])) hi--;
    if (lo >= hi || memchr(s + lo, ',', hi - lo) == NULL) return false;
    const char *t = s + lo;
    size_t tlen = hi - lo;
    if (t[0] == '(' && t[tlen - 1] == ')') {
        if (!has_any_currency(t, tlen)) return false;
        t++; tlen -= 2;
        while (tlen > 0 && isspace((unsigned char)t[0])) { t++; tlen--; }
        while (tlen > 0 && isspace((unsigned char)t[tlen - 1])) tlen--;
    }
    if (is_thousands_number(t, tlen)) return true;
    double v = 0.0;
    if (has_any_currency(t, tlen) && mp_parse_number_literal(t, tlen, &v)) return true;
    return false;
}

/* Matches /[^\d\s+-]\s*[+-]?\s*\d{1,3}$/u */
static bool match_prefix_thousands_left(const char *s, size_t len) {
    size_t n = 0;
    uint32_t *cps = wb_decode_cps(s, len, &n);
    if (!cps) return false;
    bool ok = false;
    if (n >= 2) {
        size_t i = n;
        size_t d = 0;
        while (i > 0 && cps[i - 1] >= '0' && cps[i - 1] <= '9' && d < 3) { i--; d++; }
        if (d >= 1 && i > 0) {
            while (i > 0 && wb_is_ws_cp(cps[i - 1])) i--;
            if (i > 0 && (cps[i - 1] == '+' || cps[i - 1] == '-')) i--;
            while (i > 0 && wb_is_ws_cp(cps[i - 1])) i--;
            if (i > 0) {
                uint32_t c = cps[i - 1];
                if (!(c >= '0' && c <= '9') && !wb_is_ws_cp(c) && c != '+' && c != '-') ok = true;
            }
        }
    }
    free(cps);
    return ok;
}

/* Matches /^\d{3}(?:\.\d+)?(?:\s*\))?(?:[^\d]|$)/ */
static bool match_thousands_right(const char *s, size_t len) {
    if (len < 3 || !is_ascii_digit(s[0]) || !is_ascii_digit(s[1]) || !is_ascii_digit(s[2])) return false;
    size_t i = 3;
    if (i + 1 < len && s[i] == '.' && is_ascii_digit(s[i + 1])) {
        i++;
        while (i < len && is_ascii_digit(s[i])) i++;
    }
    size_t j = i;
    while (j < len && isspace((unsigned char)s[j])) j++;
    if (j < len && s[j] == ')') i = j + 1;
    return (i == len || !is_ascii_digit(s[i]));
}

/* Matches /^[+-]?\d{1,3}$/ after trim */
static bool match_bare_thousands_left(const char *s, size_t len) {
    size_t lo = 0, hi = len;
    while (lo < hi && isspace((unsigned char)s[lo])) lo++;
    while (hi > lo && isspace((unsigned char)s[hi - 1])) hi--;
    if (lo < hi && (s[lo] == '+' || s[lo] == '-')) lo++;
    size_t d = hi - lo;
    if (d < 1 || d > 3) return false;
    for (size_t i = lo; i < hi; i++) if (!is_ascii_digit(s[i])) return false;
    return true;
}

/* Matches /^\d{3}(?:\.\d+)?\s+\p{L}/u */
static bool match_thousands_prose_right(const char *s, size_t len) {
    if (len < 5 || !is_ascii_digit(s[0]) || !is_ascii_digit(s[1]) || !is_ascii_digit(s[2])) return false;
    size_t i = 3;
    if (i + 1 < len && s[i] == '.' && is_ascii_digit(s[i + 1])) {
        i++;
        while (i < len && is_ascii_digit(s[i])) i++;
    }
    size_t ws = i;
    while (i < len && isspace((unsigned char)s[i])) i++;
    if (i == ws || i >= len) return false;
    uint32_t cp = mp_utf8_next(s, len, &i);
    return mp_is_letter_cp(cp);
}

bool mp_parse_delimited_table(const char *text, size_t len, MpDelimitedTable *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    /* Normalize \r\n and \r -> \n */
    MpBuf norm;
    mp_buf_init(&norm);
    for (size_t i = 0; i < len; i++) {
        if (text && text[i] == '\r') {
            if (i + 1 < len && text[i + 1] == '\n') i++;
            if (!mp_buf_push_char(&norm, '\n')) { mp_buf_free(&norm); return false; }
        } else if (text) {
            if (!mp_buf_push_char(&norm, text[i])) { mp_buf_free(&norm); return false; }
        }
    }

    const char *s = norm.data ? norm.data : "";
    size_t slen = norm.len;

    if (slen == 0) {
        mp_buf_free(&norm);
        RfcParseOut r;
        if (!parse_rfc4180("", 0, '\t', &r)) return false;
        *out = r.tbl;
        r.tbl.rows = NULL; r.tbl.row_count = 0;
        rfc_free(&r);
        return true;
    }

    if (has_unquoted_tab(s, slen)) {
        RfcParseOut r;
        bool ok = parse_rfc4180(s, slen, '\t', &r);
        mp_buf_free(&norm);
        if (!ok) return false;
        *out = r.tbl;
        r.tbl.rows = NULL; r.tbl.row_count = 0;
        rfc_free(&r);
        return true;
    }

    if (memchr(s, ',', slen) != NULL) {
        RfcParseOut csv;
        if (!parse_rfc4180(s, slen, ',', &csv)) { mp_buf_free(&norm); return false; }
        bool use_csv = false;
        if (!csv.unclosed_quote && csv.tbl.row_count > 0) {
            size_t col_count = csv.tbl.rows[0].count;
            if (csv.tbl.row_count >= 2 && col_count >= 2) {
                bool rect = true;
                bool any_quoted = false;
                for (size_t r = 0; r < csv.tbl.row_count; r++) {
                    if (csv.tbl.rows[r].count != col_count) { rect = false; break; }
                    for (size_t c = 0; c < col_count; c++) {
                        if (csv.quoted[r][c]) any_quoted = true;
                    }
                }
                if (rect) {
                    if (any_quoted) {
                        use_csv = true;
                    } else {
                        size_t eff_len = (slen > 0 && s[slen - 1] == '\n') ? (slen - 1) : slen;
                        bool all_fmt_nums = true;
                        size_t p = 0;
                        while (p <= eff_len) {
                            size_t nl = p;
                            while (nl < eff_len && s[nl] != '\n') nl++;
                            if (!is_single_formatted_number(s + p, nl - p)) { all_fmt_nums = false; break; }
                            if (nl >= eff_len) break;
                            p = nl + 1;
                        }
                        if (!all_fmt_nums) use_csv = true;
                    }
                }
            } else if (csv.tbl.row_count == 1 && col_count >= 2) {
                size_t single_len = (slen > 0 && s[slen - 1] == '\n') ? (slen - 1) : slen;
                bool safe_csv = !is_single_formatted_number(s, single_len);
                if (safe_csv) {
                    const MpDelimitedRow *row = &csv.tbl.rows[0];
                    const bool *q = csv.quoted[0];
                    for (size_t i = 0; i + 1 < row->count; i++) {
                        if (!q[i] && !q[i + 1]) {
                            size_t li = strlen(row->cells[i]);
                            size_t lj = strlen(row->cells[i + 1]);
                            if (match_prefix_thousands_left(row->cells[i], li) &&
                                match_thousands_right(row->cells[i + 1], lj)) {
                                safe_csv = false; break;
                            }
                            if (match_bare_thousands_left(row->cells[i], li) &&
                                match_thousands_prose_right(row->cells[i + 1], lj)) {
                                safe_csv = false; break;
                            }
                            if (has_any_letter(row->cells[i], li) && lj > 0 && isspace((unsigned char)row->cells[i + 1][0])) {
                                safe_csv = false; break;
                            }
                        }
                    }
                }
                if (safe_csv) use_csv = true;
            }
        }
        if (use_csv) {
            mp_buf_free(&norm);
            *out = csv.tbl;
            csv.tbl.rows = NULL; csv.tbl.row_count = 0;
            rfc_free(&csv);
            return true;
        }
        rfc_free(&csv);
    }

    RfcParseOut fallback;
    bool ok = parse_rfc4180(s, slen, '\t', &fallback);
    mp_buf_free(&norm);
    if (!ok) return false;
    *out = fallback.tbl;
    fallback.tbl.rows = NULL; fallback.tbl.row_count = 0;
    rfc_free(&fallback);
    return true;
}
