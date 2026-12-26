#include "mp_calc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP_PI 3.14159265358979323846
#define MP_SAFE_INT_MAX 9007199254740991.0

/* ============================================================================
 * Error Codes & MpVal Lifecycle
 * ============================================================================ */

const char *mp_err_str(MpErrCode code) {
    switch (code) {
        case MP_ERR_NONE:  return "";
        case MP_ERR_DIV0:  return "#DIV/0!";
        case MP_ERR_VALUE: return "#VALUE!";
        case MP_ERR_REF:   return "#REF!";
        case MP_ERR_NAME:  return "#NAME?";
        case MP_ERR_NUM:   return "#NUM!";
        case MP_ERR_NA:    return "#N/A";
        case MP_ERR_CYCLE: return "#CYCLE!";
        case MP_ERR_ERROR: return "#ERROR!";
    }
    return "#ERROR!";
}

MpErrCode mp_err_from_str(const char *s, size_t len) {
    if (!s || len < 4 || s[0] != '#') return MP_ERR_NONE;
    if (len == 7 && mp_ascii_ncasecmp(s, "#DIV/0!", 7) == 0) return MP_ERR_DIV0;
    if (len == 7 && mp_ascii_ncasecmp(s, "#VALUE!", 7) == 0) return MP_ERR_VALUE;
    if (len == 5 && mp_ascii_ncasecmp(s, "#REF!",   5) == 0) return MP_ERR_REF;
    if (len == 6 && mp_ascii_ncasecmp(s, "#NAME?",  6) == 0) return MP_ERR_NAME;
    if (len == 5 && mp_ascii_ncasecmp(s, "#NUM!",   5) == 0) return MP_ERR_NUM;
    if (len == 4 && mp_ascii_ncasecmp(s, "#N/A",    4) == 0) return MP_ERR_NA;
    if (len == 7 && mp_ascii_ncasecmp(s, "#CYCLE!", 7) == 0) return MP_ERR_CYCLE;
    if (len == 7 && mp_ascii_ncasecmp(s, "#ERROR!", 7) == 0) return MP_ERR_ERROR;
    return MP_ERR_NONE;
}

MpVal mp_val_empty(void) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    v.type = MP_VAL_EMPTY;
    return v;
}

MpVal mp_val_number(double num) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    if (!isfinite(num)) {
        v.type = MP_VAL_ERROR;
        v.u.err = MP_ERR_NUM;
        return v;
    }
    v.type = MP_VAL_NUMBER;
    v.u.num = (num == 0.0) ? 0.0 : num;
    return v;
}

MpVal mp_val_bool(bool b) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    v.type = MP_VAL_BOOL;
    v.u.b = b;
    return v;
}

MpVal mp_val_error(MpErrCode err) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    v.type = MP_VAL_ERROR;
    v.u.err = (err == MP_ERR_NONE) ? MP_ERR_ERROR : err;
    return v;
}

MpVal mp_val_string(const char *s, size_t len) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    char *copy = mp_strdup_n(s ? s : "", len);
    if (!copy) return mp_val_error(MP_ERR_ERROR);
    v.type = MP_VAL_STRING;
    v.u.str.ptr = copy;
    v.u.str.len = len;
    return v;
}

MpVal mp_val_cstr(const char *s) {
    return mp_val_string(s ? s : "", s ? strlen(s) : 0);
}

MpVal mp_val_range_alloc(size_t rows, size_t cols) {
    MpVal v;
    memset(&v, 0, sizeof(v));
    if (rows == 0 || cols == 0) {
        v.type = MP_VAL_RANGE;
        v.u.range.rows = rows;
        v.u.range.cols = cols;
        v.u.range.items = NULL;
        return v;
    }
    if (rows > SIZE_MAX / cols) return mp_val_error(MP_ERR_NUM);
    size_t total = rows * cols;
    if (total > SIZE_MAX / sizeof(MpVal)) return mp_val_error(MP_ERR_NUM);
    MpVal *items = (MpVal *)calloc(total, sizeof(MpVal));
    if (!items) return mp_val_error(MP_ERR_ERROR);
    v.type = MP_VAL_RANGE;
    v.u.range.rows = rows;
    v.u.range.cols = cols;
    v.u.range.items = items;
    return v;
}

MpVal mp_val_clone(const MpVal *v) {
    if (!v) return mp_val_empty();
    switch (v->type) {
        case MP_VAL_EMPTY:  return mp_val_empty();
        case MP_VAL_NUMBER: return mp_val_number(v->u.num);
        case MP_VAL_BOOL:   return mp_val_bool(v->u.b);
        case MP_VAL_ERROR:  return mp_val_error(v->u.err);
        case MP_VAL_STRING: return mp_val_string(v->u.str.ptr, v->u.str.len);
        case MP_VAL_RANGE: {
            MpVal out = mp_val_range_alloc(v->u.range.rows, v->u.range.cols);
            if (out.type != MP_VAL_RANGE) return out;
            size_t n = v->u.range.rows * v->u.range.cols;
            for (size_t i = 0; i < n; i++) {
                out.u.range.items[i] = mp_val_clone(&v->u.range.items[i]);
            }
            return out;
        }
    }
    return mp_val_empty();
}

void mp_val_free(MpVal *v) {
    if (!v) return;
    if (v->type == MP_VAL_STRING) {
        free(v->u.str.ptr);
        v->u.str.ptr = NULL;
        v->u.str.len = 0;
    } else if (v->type == MP_VAL_RANGE) {
        size_t n = v->u.range.rows * v->u.range.cols;
        if (v->u.range.items) {
            for (size_t i = 0; i < n; i++) mp_val_free(&v->u.range.items[i]);
            free(v->u.range.items);
        }
        v->u.range.items = NULL;
        v->u.range.rows = 0;
        v->u.range.cols = 0;
    }
    v->type = MP_VAL_EMPTY;
}

bool mp_val_is_error(const MpVal *v) {
    if (!v) return false;
    if (v->type == MP_VAL_ERROR) return true;
    if (v->type == MP_VAL_STRING && mp_err_from_str(v->u.str.ptr, v->u.str.len) != MP_ERR_NONE) {
        return true;
    }
    return false;
}

static MpErrCode val_error_code(const MpVal *v) {
    if (!v) return MP_ERR_NONE;
    if (v->type == MP_VAL_ERROR) return v->u.err;
    if (v->type == MP_VAL_STRING) return mp_err_from_str(v->u.str.ptr, v->u.str.len);
    return MP_ERR_NONE;
}

/* ============================================================================
 * Unicode Helpers (Currency \p{Sc}, Letters \p{L}, Case Folding)
 * ============================================================================ */

bool mp_is_currency_cp(uint32_t cp) {
    if (cp == '$') return true;
    if (cp >= 0x00A2 && cp <= 0x00A5) return true; /* cent, pound, currency, yen */
    if (cp == 0x058F || cp == 0x060B || cp == 0x07FE || cp == 0x07FF) return true;
    if (cp == 0x09F2 || cp == 0x09F3 || cp == 0x09FB || cp == 0x0AF1) return true;
    if (cp == 0x0BF9 || cp == 0x0E3F || cp == 0x17DB) return true;
    if (cp >= 0x20A0 && cp <= 0x20CF) return true; /* euro, rupee, ruble, bitcoin, etc. */
    if (cp == 0xA838 || cp == 0xFDFC || cp == 0xFE69 || cp == 0xFF04) return true;
    if (cp == 0xFFE0 || cp == 0xFFE1 || cp == 0xFFE5 || cp == 0xFFE6) return true;
    return false;
}

bool mp_is_letter_cp(uint32_t cp) {
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
    if (cp >= 0x00C0 && cp <= 0x00FF && cp != 0x00D7 && cp != 0x00F7) return true;
    if (cp >= 0x0100 && cp <= 0x024F) return true; /* Latin Extended-A/B */
    if (cp >= 0x0370 && cp <= 0x03FF) return true; /* Greek */
    if (cp >= 0x0400 && cp <= 0x04FF) return true; /* Cyrillic */
    if (cp >= 0x0531 && cp <= 0x0587) return true; /* Armenian */
    if (cp >= 0x05D0 && cp <= 0x05EA) return true; /* Hebrew */
    if (cp >= 0x0620 && cp <= 0x064A) return true; /* Arabic */
    if (cp >= 0x3041 && cp <= 0x30FF) return true; /* Hiragana/Katakana */
    if (cp >= 0x4E00 && cp <= 0x9FFF) return true; /* CJK Unified */
    if (cp >= 0xAC00 && cp <= 0xD7A3) return true; /* Hangul */
    return false;
}

uint32_t mp_cp_tolower(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0x00C0 && cp <= 0x00D6) return cp + 32;
    if (cp >= 0x00D8 && cp <= 0x00DE) return cp + 32;
    if (cp >= 0x0100 && cp <= 0x012E && (cp & 1u) == 0) return cp + 1;
    if (cp >= 0x0132 && cp <= 0x0136 && (cp & 1u) == 0) return cp + 1;
    if (cp >= 0x0139 && cp <= 0x0147 && (cp & 1u) == 1) return cp + 1;
    if (cp >= 0x014A && cp <= 0x0176 && (cp & 1u) == 0) return cp + 1;
    if (cp == 0x0178) return 0x00FF;
    if (cp >= 0x0179 && cp <= 0x017D && (cp & 1u) == 1) return cp + 1;
    if (cp >= 0x0391 && cp <= 0x03A1) return cp + 32;
    if (cp >= 0x03A3 && cp <= 0x03AB) return cp + 32;
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 32;
    if (cp == 0x0401) return 0x0451;
    return cp;
}

uint32_t mp_cp_toupper(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0x00E0 && cp <= 0x00F6) return cp - 32;
    if (cp >= 0x00F8 && cp <= 0x00FE) return cp - 32;
    if (cp == 0x00FF) return 0x0178;
    if (cp >= 0x0101 && cp <= 0x012F && (cp & 1u) == 1) return cp - 1;
    if (cp >= 0x0133 && cp <= 0x0137 && (cp & 1u) == 1) return cp - 1;
    if (cp >= 0x013A && cp <= 0x0148 && (cp & 1u) == 0) return cp - 1;
    if (cp >= 0x014B && cp <= 0x0177 && (cp & 1u) == 1) return cp - 1;
    if (cp >= 0x017A && cp <= 0x017E && (cp & 1u) == 0) return cp - 1;
    if (cp >= 0x03B1 && cp <= 0x03C1) return cp - 32;
    if (cp >= 0x03C3 && cp <= 0x03CB) return cp - 32;
    if (cp >= 0x0430 && cp <= 0x044F) return cp - 32;
    if (cp == 0x0451) return 0x0401;
    return cp;
}

static bool is_ws_cp(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
           cp == '\f' || cp == '\v' || cp == 0x00A0 || cp == 0x202F || cp == 0xFEFF;
}

/* ============================================================================
 * Number Formatting & Snap15 (JS-Exact Across MSVCRT / UCRT)
 * ============================================================================ */

static double mp_snap15(double v) {
    if (!isfinite(v) || v == 0.0) return 0.0;
    if (fabs(v) <= MP_SAFE_INT_MAX && floor(v) == v) return (v == 0.0) ? 0.0 : v;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.14e", v);
    double r = strtod(buf, NULL);
    return (r == 0.0) ? 0.0 : r;
}

/* Extracts up to 15 significant decimal digits (trailing zeros stripped) and base-10 exp. */
static void extract_sci15(double abs_v, char digits[20], int *out_sig_len, int *out_exp) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.14e", abs_v);
    int dlen = 0;
    const char *p = buf;
    while (*p && *p != 'e' && *p != 'E') {
        if (*p >= '0' && *p <= '9' && dlen < 16) digits[dlen++] = *p;
        p++;
    }
    int exp = 0;
    if (*p == 'e' || *p == 'E') exp = (int)strtol(p + 1, NULL, 10);
    while (dlen > 1 && digits[dlen - 1] == '0') dlen--;
    digits[dlen] = '\0';
    *out_sig_len = dlen;
    *out_exp = exp;
}

bool mp_format_number(double v, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return false;
    if (!isfinite(v)) {
        snprintf(out, out_cap, "#NUM!");
        return true;
    }
    if (v == 0.0) {
        snprintf(out, out_cap, "0");
        return true;
    }
    if (fabs(v) <= MP_SAFE_INT_MAX && floor(v) == v) {
        snprintf(out, out_cap, "%.0f", v);
        return true;
    }

    bool neg = v < 0.0;
    char digits[20];
    int sig_len = 0, exp = 0;
    extract_sci15(fabs(v), digits, &sig_len, &exp);

    char tmp[64];
    size_t pos = 0;
    if (neg) tmp[pos++] = '-';

    if (exp >= -6 && exp < 21) {
        if (exp >= 0) {
            if (exp + 1 >= sig_len) {
                memcpy(tmp + pos, digits, (size_t)sig_len);
                pos += (size_t)sig_len;
                int zeros = (exp + 1) - sig_len;
                for (int i = 0; i < zeros && pos < sizeof(tmp) - 1; i++) tmp[pos++] = '0';
            } else {
                int int_part = exp + 1;
                memcpy(tmp + pos, digits, (size_t)int_part);
                pos += (size_t)int_part;
                tmp[pos++] = '.';
                int frac_part = sig_len - int_part;
                memcpy(tmp + pos, digits + int_part, (size_t)frac_part);
                pos += (size_t)frac_part;
            }
        } else {
            tmp[pos++] = '0';
            tmp[pos++] = '.';
            int zeros = -exp - 1;
            for (int i = 0; i < zeros && pos < sizeof(tmp) - 1; i++) tmp[pos++] = '0';
            memcpy(tmp + pos, digits, (size_t)sig_len);
            pos += (size_t)sig_len;
        }
        tmp[pos] = '\0';
    } else {
        tmp[pos++] = digits[0];
        if (sig_len > 1) {
            tmp[pos++] = '.';
            memcpy(tmp + pos, digits + 1, (size_t)(sig_len - 1));
            pos += (size_t)(sig_len - 1);
        }
        tmp[pos++] = 'e';
        tmp[pos++] = (exp >= 0) ? '+' : '-';
        int aexp = (exp >= 0) ? exp : -exp;
        snprintf(tmp + pos, sizeof(tmp) - pos, "%d", aexp);
    }
    snprintf(out, out_cap, "%s", tmp);
    return true;
}

bool mp_val_format(const MpVal *v, MpBuf *out) {
    if (!v || !out) return false;
    switch (v->type) {
        case MP_VAL_EMPTY:  return true;
        case MP_VAL_BOOL:   return mp_buf_push_cstr(out, v->u.b ? "TRUE" : "FALSE");
        case MP_VAL_STRING: return mp_buf_push_bytes(out, v->u.str.ptr, v->u.str.len);
        case MP_VAL_ERROR:  return mp_buf_push_cstr(out, mp_err_str(v->u.err));
        case MP_VAL_RANGE:  return mp_buf_push_cstr(out, "#VALUE!");
        case MP_VAL_NUMBER: {
            char buf[64];
            mp_format_number(v->u.num, buf, sizeof(buf));
            return mp_buf_push_cstr(out, buf);
        }
    }
    return false;
}

/* ============================================================================
 * Number Literal Parser (mp_parse_number_literal)
 * ============================================================================ */

static bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }

/* Matches ^\d{1,3}(?:<sep>\d{3})+$ */
static bool match_grouped_int(const char *s, size_t len, char sep, size_t min_groups) {
    size_t i = 0;
    size_t first = 0;
    while (i < len && is_ascii_digit(s[i])) { i++; first++; }
    if (first < 1 || first > 3) return false;
    size_t groups = 0;
    while (i < len) {
        if (s[i] != sep) return false;
        i++;
        size_t d = 0;
        while (i < len && is_ascii_digit(s[i])) { i++; d++; }
        if (d != 3) return false;
        groups++;
    }
    return groups >= min_groups;
}

/* Matches ^\d{1,3}(?:<sep>\d{3})+<dec>\d+$ */
static bool match_grouped_dec(const char *s, size_t len, char sep, char dec, bool allow_no_dec) {
    size_t dec_pos = len;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == dec) { dec_pos = i; break; }
    }
    if (dec_pos == len) {
        if (!allow_no_dec) return false;
        return match_grouped_int(s, len, sep, 1);
    }
    if (!match_grouped_int(s, dec_pos, sep, 1)) return false;
    size_t after = len - dec_pos - 1;
    if (after == 0) return false;
    for (size_t i = dec_pos + 1; i < len; i++) {
        if (!is_ascii_digit(s[i])) return false;
    }
    return true;
}

/* Matches ^\d+(?:\.\d*)?|\.\d+$ */
static bool match_plain_decimal(const char *s, size_t len) {
    if (len == 0) return false;
    size_t i = 0;
    size_t before = 0, after = 0;
    while (i < len && is_ascii_digit(s[i])) { i++; before++; }
    if (i < len && s[i] == '.') {
        i++;
        while (i < len && is_ascii_digit(s[i])) { i++; after++; }
        if (i != len) return false;
        return before > 0 || after > 0;
    }
    return i == len && before > 0;
}

bool mp_parse_number_literal(const char *input, size_t len, double *out_val) {
    if (!input || !out_val) return false;

    /* Decode to codepoints, normalizing U+2212 -> '-' and NBSP/NNBSP -> ' '. */
    uint32_t cps[540];
    size_t cp_count = 0;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = mp_utf8_next(input, len, &pos);
        if (cp == 0x2212) cp = '-';
        else if (cp == 0x00A0 || cp == 0x202F) cp = ' ';
        if (cp_count >= 520) return false;
        cps[cp_count++] = cp;
    }
    size_t lo = 0, hi = cp_count;
    while (lo < hi && is_ws_cp(cps[lo])) lo++;
    while (hi > lo && is_ws_cp(cps[hi - 1])) hi--;
    if (lo == hi || (hi - lo) > 512) return false;

    bool negative = false;
    bool had_currency = false;

    /* Accounting parentheses: ($5) -> -5 only when a currency symbol is present. */
    if (cps[lo] == '(' && cps[hi - 1] == ')') {
        bool has_curr = false;
        for (size_t i = lo + 1; i + 1 < hi; i++) {
            if (mp_is_currency_cp(cps[i])) { has_curr = true; break; }
        }
        if (!has_curr) return false;
        negative = true;
        lo++;
        hi--;
        while (lo < hi && is_ws_cp(cps[lo])) lo++;
        while (hi > lo && is_ws_cp(cps[hi - 1])) hi--;
    }

    bool sign_seen = false;
    if (lo < hi && (cps[lo] == '+' || cps[lo] == '-')) {
        if (cps[lo] == '-') negative = !negative;
        sign_seen = true;
        lo++;
        while (lo < hi && is_ws_cp(cps[lo])) lo++;
    }
    if (lo < hi && mp_is_currency_cp(cps[lo])) {
        had_currency = true;
        lo++;
        while (lo < hi && is_ws_cp(cps[lo])) lo++;
    }
    if (!sign_seen && lo < hi && (cps[lo] == '+' || cps[lo] == '-')) {
        if (cps[lo] == '-') negative = !negative;
        lo++;
        while (lo < hi && is_ws_cp(cps[lo])) lo++;
    }
    if (lo < hi && mp_is_currency_cp(cps[hi - 1])) {
        had_currency = true;
        hi--;
        while (hi > lo && is_ws_cp(cps[hi - 1])) hi--;
    }

    /* Optional trailing percent (only when no currency symbol was present, e.g. 10% -> 0.1). */
    bool is_percent = false;
    if (!had_currency && lo < hi && cps[hi - 1] == '%') {
        is_percent = true;
        hi--;
        while (hi > lo && is_ws_cp(cps[hi - 1])) hi--;
    }

    if (lo >= hi) return false;

    /* Remaining chars must be ASCII digits, '.', ',', ' ', 'e', 'E', '+', '-'. */
    char text[520];
    size_t tlen = 0;
    for (size_t i = lo; i < hi; i++) {
        uint32_t c = cps[i];
        if (mp_is_currency_cp(c)) return false;
        if (c > 0x7F) return false;
        char ch = (char)c;
        if (!(is_ascii_digit(ch) || ch == '.' || ch == ',' || ch == ' ' ||
              ch == 'e' || ch == 'E' || ch == '+' || ch == '-')) {
            return false;
        }
        text[tlen++] = ch;
    }
    text[tlen] = '\0';

    /* Strip trailing scientific exponent [eE][+-]?\d+$ */
    char exponent[64];
    size_t exp_len = 0;
    exponent[0] = '\0';
    for (size_t i = tlen; i > 0; i--) {
        if (text[i - 1] == 'e' || text[i - 1] == 'E') {
            size_t epos = i - 1;
            size_t p = epos + 1;
            if (p < tlen && (text[p] == '+' || text[p] == '-')) p++;
            size_t dstart = p;
            while (p < tlen && is_ascii_digit(text[p])) p++;
            if (p == tlen && p > dstart && (tlen - epos) < sizeof(exponent)) {
                exp_len = tlen - epos;
                memcpy(exponent, text + epos, exp_len);
                exponent[exp_len] = '\0';
                tlen = epos;
                text[tlen] = '\0';
            }
            break;
        }
    }

    /* No stray e/E/+/- allowed in mantissa */
    for (size_t i = 0; i < tlen; i++) {
        if (text[i] == 'e' || text[i] == 'E' || text[i] == '+' || text[i] == '-') return false;
    }
    if (tlen == 0) return false;

    /* Space grouping: ^\d{1,3}(?: \d{3})+(?:[.,]\d+)?$ */
    bool has_space = false;
    for (size_t i = 0; i < tlen; i++) {
        if (text[i] == ' ') { has_space = true; break; }
    }
    if (has_space) {
        size_t dec_pos = tlen;
        for (size_t i = 0; i < tlen; i++) {
            if (text[i] == '.' || text[i] == ',') { dec_pos = i; break; }
        }
        if (!match_grouped_int(text, dec_pos, ' ', 1)) return false;
        if (dec_pos < tlen) {
            if (dec_pos + 1 >= tlen) return false;
            for (size_t i = dec_pos + 1; i < tlen; i++) {
                if (!is_ascii_digit(text[i])) return false;
            }
        }
        size_t w = 0;
        for (size_t i = 0; i < tlen; i++) {
            if (text[i] != ' ') text[w++] = text[i];
        }
        tlen = w;
        text[tlen] = '\0';
    }

    /* Comma / dot grouping */
    int last_comma = -1, last_dot = -1;
    for (size_t i = 0; i < tlen; i++) {
        if (text[i] == ',') last_comma = (int)i;
        else if (text[i] == '.') last_dot = (int)i;
    }

    char clean[580];
    size_t clen = 0;
    if (last_comma >= 0 && last_dot >= 0) {
        if (last_dot > last_comma) {
            if (!match_grouped_dec(text, tlen, ',', '.', false)) return false;
            for (size_t i = 0; i < tlen; i++) {
                if (text[i] != ',') clean[clen++] = text[i];
            }
        } else {
            if (!match_grouped_dec(text, tlen, '.', ',', false)) return false;
            for (size_t i = 0; i < tlen; i++) {
                if (text[i] == '.') continue;
                clean[clen++] = (text[i] == ',') ? '.' : text[i];
            }
        }
    } else if (last_comma >= 0) {
        if (match_grouped_int(text, tlen, ',', 1)) {
            for (size_t i = 0; i < tlen; i++) {
                if (text[i] != ',') clean[clen++] = text[i];
            }
        } else {
            /* ^\d+,\d{1,2}$ */
            size_t cpos = (size_t)last_comma;
            size_t before = 0, after = 0;
            bool ok = true;
            for (size_t i = 0; i < cpos; i++) {
                if (!is_ascii_digit(text[i])) { ok = false; break; }
                before++;
            }
            for (size_t i = cpos + 1; i < tlen; i++) {
                if (!is_ascii_digit(text[i])) { ok = false; break; }
                after++;
            }
            if (!ok || before == 0 || after < 1 || after > 2) return false;
            for (size_t i = 0; i < tlen; i++) {
                clean[clen++] = (text[i] == ',') ? '.' : text[i];
            }
        }
    } else if (match_grouped_int(text, tlen, '.', 2)) {
        for (size_t i = 0; i < tlen; i++) {
            if (text[i] != '.') clean[clen++] = text[i];
        }
    } else if (match_plain_decimal(text, tlen)) {
        memcpy(clean, text, tlen);
        clen = tlen;
    } else {
        return false;
    }

    if (clen + exp_len >= sizeof(clean)) return false;
    if (exp_len > 0) {
        memcpy(clean + clen, exponent, exp_len);
        clen += exp_len;
    }
    clean[clen] = '\0';

    char *end = NULL;
    double val = strtod(clean, &end);
    if (!end || end != clean + clen || !isfinite(val)) return false;
    if (negative) val = -val;
    if (is_percent) val /= 100.0;
    if (!isfinite(val)) return false;
    *out_val = (val == 0.0) ? 0.0 : val;
    return true;
}

/* ============================================================================
 * Bounded Linear Excel Wildcard Engine (*, ?, ~*, ~?, ~~) — Zero Backtracking
 * ============================================================================ */

typedef struct {
    uint32_t *cps;      /* 0xFFFFFFFFu means '?' wildcard */
    size_t    len;
    bool      has_q;
} WildChunk;

typedef struct {
    WildChunk *chunks;
    size_t     count;
    size_t     cap;
    bool       has_star;
    bool       oom;
} WildPattern;

static void wild_free(WildPattern *wp) {
    for (size_t i = 0; i < wp->count; i++) free(wp->chunks[i].cps);
    free(wp->chunks);
    wp->chunks = NULL;
    wp->count = 0;
    wp->cap = 0;
}

static bool wild_push_chunk(WildPattern *wp, uint32_t *cps, size_t len, bool has_q) {
    if (wp->count == wp->cap) {
        size_t next = wp->cap ? wp->cap * 2 : 8;
        WildChunk *p = (WildChunk *)realloc(wp->chunks, next * sizeof(WildChunk));
        if (!p) { wp->oom = true; return false; }
        wp->chunks = p;
        wp->cap = next;
    }
    uint32_t *copy = NULL;
    if (len > 0) {
        copy = (uint32_t *)malloc(len * sizeof(uint32_t));
        if (!copy) { wp->oom = true; return false; }
        memcpy(copy, cps, len * sizeof(uint32_t));
    }
    wp->chunks[wp->count].cps = copy;
    wp->chunks[wp->count].len = len;
    wp->chunks[wp->count].has_q = has_q;
    wp->count++;
    return true;
}

static bool wild_parse(const char *pattern, size_t len, WildPattern *wp) {
    memset(wp, 0, sizeof(*wp));
    uint32_t *cur = NULL;
    size_t cur_len = 0, cur_cap = 0;
    bool has_q = false;
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = mp_utf8_next(pattern, len, &pos);
        if (cp == '~' && pos < len) {
            size_t save = pos;
            uint32_t nxt = mp_utf8_next(pattern, len, &pos);
            if (nxt == '*' || nxt == '?' || nxt == '~') {
                cp = nxt;
            } else {
                pos = save;
            }
            if (cur_len == cur_cap) {
                size_t nc = cur_cap ? cur_cap * 2 : 16;
                uint32_t *p = (uint32_t *)realloc(cur, nc * sizeof(uint32_t));
                if (!p) { free(cur); wild_free(wp); return false; }
                cur = p; cur_cap = nc;
            }
            cur[cur_len++] = mp_cp_tolower(cp);
        } else if (cp == '*') {
            if (!wp->has_star || cur_len > 0) {
                wp->has_star = true;
                if (!wild_push_chunk(wp, cur, cur_len, has_q)) {
                    free(cur); wild_free(wp); return false;
                }
                cur_len = 0;
                has_q = false;
            }
        } else if (cp == '?') {
            has_q = true;
            if (cur_len == cur_cap) {
                size_t nc = cur_cap ? cur_cap * 2 : 16;
                uint32_t *p = (uint32_t *)realloc(cur, nc * sizeof(uint32_t));
                if (!p) { free(cur); wild_free(wp); return false; }
                cur = p; cur_cap = nc;
            }
            cur[cur_len++] = 0xFFFFFFFFu;
        } else {
            if (cur_len == cur_cap) {
                size_t nc = cur_cap ? cur_cap * 2 : 16;
                uint32_t *p = (uint32_t *)realloc(cur, nc * sizeof(uint32_t));
                if (!p) { free(cur); wild_free(wp); return false; }
                cur = p; cur_cap = nc;
            }
            cur[cur_len++] = mp_cp_tolower(cp);
        }
    }
    bool ok = wild_push_chunk(wp, cur, cur_len, has_q);
    free(cur);
    if (!ok) { wild_free(wp); return false; }
    return true;
}

static bool wild_match_at(const WildChunk *c, const uint32_t *text, size_t tlen, size_t offset) {
    if (offset + c->len > tlen) return false;
    if (!c->has_q) {
        return c->len == 0 || memcmp(c->cps, text + offset, c->len * sizeof(uint32_t)) == 0;
    }
    for (size_t i = 0; i < c->len; i++) {
        if (c->cps[i] != 0xFFFFFFFFu && text[offset + i] != c->cps[i]) return false;
    }
    return true;
}

static int64_t wild_find_chunk(const WildChunk *c, const uint32_t *text, size_t from,
                               size_t limit, size_t *steps, bool *budget_exceeded) {
    if (c->len == 0) return (from <= limit) ? (int64_t)from : -1;
    if (limit < c->len || from > limit - c->len) return -1;
    size_t max_start = limit - c->len;
    if (!c->has_q) {
        uint32_t first = c->cps[0];
        for (size_t pos = from; pos <= max_start; pos++) {
            if (text[pos] == first &&
                (c->len == 1 || memcmp(c->cps + 1, text + pos + 1, (c->len - 1) * sizeof(uint32_t)) == 0)) {
                return (int64_t)pos;
            }
        }
        return -1;
    }
    for (size_t pos = from; pos <= max_start; pos++) {
        bool matched = true;
        for (size_t i = 0; i < c->len; i++) {
            if (++(*steps) > MP_MAX_WILDCARD_STEPS) { *budget_exceeded = true; return -1; }
            if (c->cps[i] != 0xFFFFFFFFu && text[pos + i] != c->cps[i]) { matched = false; break; }
        }
        if (matched) return (int64_t)pos;
    }
    return -1;
}

static uint32_t *decode_lower_cps(const char *s, size_t len, size_t *out_count) {
    uint32_t *arr = (uint32_t *)malloc((len + 1) * sizeof(uint32_t));
    if (!arr) { *out_count = 0; return NULL; }
    size_t pos = 0, n = 0;
    while (pos < len) {
        arr[n++] = mp_cp_tolower(mp_utf8_next(s, len, &pos));
    }
    *out_count = n;
    return arr;
}

static uint32_t *decode_cps(const char *s, size_t len, size_t *out_count) {
    uint32_t *arr = (uint32_t *)malloc((len + 1) * sizeof(uint32_t));
    if (!arr) { *out_count = 0; return NULL; }
    size_t pos = 0, n = 0;
    while (pos < len) {
        arr[n++] = mp_utf8_next(s, len, &pos);
    }
    *out_count = n;
    return arr;
}

static bool wild_match_full(const WildPattern *wp, const char *text, size_t tlen, bool *budget_exceeded) {
    *budget_exceeded = false;
    size_t n = 0;
    uint32_t *cps = decode_lower_cps(text, tlen, &n);
    if (!cps) return false;
    bool res = false;
    size_t steps = 0;
    if (!wp->has_star) {
        res = (n == wp->chunks[0].len) && wild_match_at(&wp->chunks[0], cps, n, 0);
    } else {
        const WildChunk *first = &wp->chunks[0];
        const WildChunk *last  = &wp->chunks[wp->count - 1];
        if (first->len + last->len <= n &&
            wild_match_at(first, cps, n, 0) &&
            wild_match_at(last, cps, n, n - last->len)) {
            size_t end_limit = n - last->len;
            size_t pos = first->len;
            res = true;
            for (size_t i = 1; i + 1 < wp->count; i++) {
                int64_t found = wild_find_chunk(&wp->chunks[i], cps, pos, end_limit, &steps, budget_exceeded);
                if (found < 0) { res = false; break; }
                pos = (size_t)found + wp->chunks[i].len;
            }
        }
    }
    free(cps);
    return res;
}

static int64_t wild_search(const WildPattern *wp, const char *text, size_t tlen,
                           size_t start_cp, bool *budget_exceeded) {
    *budget_exceeded = false;
    size_t n = 0;
    uint32_t *cps = decode_lower_cps(text, tlen, &n);
    if (!cps) return -1;
    size_t steps = 0;
    int64_t found_first = wild_find_chunk(&wp->chunks[0], cps, start_cp, n, &steps, budget_exceeded);
    if (found_first < 0 || !wp->has_star) {
        free(cps);
        return found_first;
    }
    size_t pos = (size_t)found_first + wp->chunks[0].len;
    for (size_t i = 1; i < wp->count; i++) {
        int64_t f = wild_find_chunk(&wp->chunks[i], cps, pos, n, &steps, budget_exceeded);
        if (f < 0) { free(cps); return -1; }
        pos = (size_t)f + wp->chunks[i].len;
    }
    free(cps);
    return found_first;
}

/* ============================================================================
 * Decimal-Safe Math Helpers (ROUND, ROUNDUP, ROUNDDOWN, FLOOR, CEILING, MOD)
 * ============================================================================ */

static MpVal decimal_round(int mode /* 0=ROUND, 1=ROUNDUP, 2=ROUNDDOWN */, double value, int digits) {
    if (digits < -308 || digits > 308) return mp_val_error(MP_ERR_NUM);
    if (!isfinite(value)) return mp_val_error(MP_ERR_NUM);
    if (value == 0.0) return mp_val_number(0.0);

    double sign = (value < 0.0) ? -1.0 : 1.0;
    double abs_v = fabs(value);

    char d[32];
    int sig_len = 0, exp = 0;
    if (abs_v <= MP_SAFE_INT_MAX && floor(abs_v) == abs_v) {
        if (digits >= 0) return mp_val_number(sign * abs_v);
        char ibuf[32];
        snprintf(ibuf, sizeof(ibuf), "%.0f", abs_v);
        int ilen = (int)strlen(ibuf);
        exp = ilen - 1;
        while (ilen > 1 && ibuf[ilen - 1] == '0') ilen--;
        memcpy(d, ibuf, (size_t)ilen);
        d[ilen] = '\0';
        sig_len = ilen;
    } else {
        double snapped = mp_snap15(abs_v);
        extract_sci15(snapped, d, &sig_len, &exp);
    }

    int frac_len = sig_len - 1;
    int shifted_exp = exp + digits;
    if (shifted_exp >= frac_len) {
        double out = sign * mp_snap15(abs_v);
        return mp_val_number(out);
    }
    if (shifted_exp < -1) {
        if (mode == 1) { /* ROUNDUP */
            char pbuf[32];
            snprintf(pbuf, sizeof(pbuf), "1e%d", -digits);
            double res = sign * strtod(pbuf, NULL);
            return mp_val_number(res);
        }
        return mp_val_number(0.0);
    }
    if (shifted_exp == -1) {
        bool up = (mode == 1) || (mode == 0 && d[0] >= '5');
        if (!up) return mp_val_number(0.0);
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "1e%d", -digits);
        double res = sign * strtod(pbuf, NULL);
        return mp_val_number(res);
    }

    int keep = shifted_exp + 1; /* 1 <= keep < sig_len */
    bool inc = false;
    if (mode == 1) inc = true; /* trailing zeros stripped, so dropped tail > 0 */
    else if (mode == 0 && d[keep] >= '5') inc = true;

    char rbuf[48];
    int rpos = 0;
    rbuf[0] = '0';
    memcpy(rbuf + 1, d, (size_t)keep);
    rpos = keep + 1;
    if (inc) {
        int carry = 1;
        for (int i = rpos - 1; i >= 0 && carry; i--) {
            int digit = (rbuf[i] - '0') + carry;
            if (digit >= 10) { rbuf[i] = '0'; carry = 1; }
            else { rbuf[i] = (char)('0' + digit); carry = 0; }
        }
    }
    const char *start = (rbuf[0] == '0') ? rbuf + 1 : rbuf;
    int start_len = (rbuf[0] == '0') ? (rpos - 1) : rpos;
    char final_buf[64];
    snprintf(final_buf, sizeof(final_buf), "%.*se%d", start_len, start, -digits);
    double res = sign * strtod(final_buf, NULL);
    return mp_val_number(res);
}

static MpVal decimal_floor_ceil(bool is_floor, double value, double step) {
    if (step == 0.0) return mp_val_number(0.0);
    if (fabs(value) <= MP_SAFE_INT_MAX && floor(value) == value &&
        fabs(step) <= MP_SAFE_INT_MAX && floor(step) == step) {
        double rem = fmod(value, step);
        if (rem == 0.0) return mp_val_number(value);
        if (is_floor) {
            double diff = (rem < 0.0) ? (rem + step) : rem;
            return mp_val_number(value - diff);
        }
        double diff = (rem > 0.0) ? (step - rem) : -rem;
        return mp_val_number(value + diff);
    }
    double q = mp_snap15(value / step);
    double k = is_floor ? floor(q) : ceil(q);
    return mp_val_number(mp_snap15(k * step));
}

static MpVal decimal_mod(double a, double b) {
    if (b == 0.0) return mp_val_error(MP_ERR_DIV0);
    if (fabs(a) <= MP_SAFE_INT_MAX && floor(a) == a &&
        fabs(b) <= MP_SAFE_INT_MAX && floor(b) == b) {
        double r = fmod(a, b);
        if (r == 0.0) return mp_val_number(0.0);
        return mp_val_number((r * b < 0.0) ? (r + b) : r);
    }
    double q = mp_snap15(a / b);
    if (floor(q) == q) return mp_val_number(0.0);
    double rem = mp_snap15(a - b * floor(q));
    if (rem == 0.0 || fabs(rem) == fabs(b)) return mp_val_number(0.0);
    return mp_val_number(rem);
}

/* ============================================================================
 * Lexer & Arena AST Parser
 * ============================================================================ */

typedef enum {
    TOK_END = 0,
    TOK_NUMBER,
    TOK_STRING,
    TOK_ERROR,
    TOK_REF,
    TOK_IDENT,
    TOK_OP
} TokType;

typedef struct {
    TokType   type;
    double    num;
    MpErrCode err;
    char     *text;   /* string value, ref ("$A$1"), ident (UPPER), or op */
    size_t    len;
    char     *sheet;  /* optional sheet name for TOK_REF */
} Token;

typedef struct {
    Token *items;
    size_t count;
    size_t cap;
} TokenList;

static void tok_list_free(TokenList *tl) {
    for (size_t i = 0; i < tl->count; i++) {
        free(tl->items[i].text);
        free(tl->items[i].sheet);
    }
    free(tl->items);
    tl->items = NULL;
    tl->count = 0;
    tl->cap = 0;
}

static bool tok_list_push(TokenList *tl, Token t, MpErrCode *err) {
    if (tl->count >= MP_MAX_NODES) {
        free(t.text);
        free(t.sheet);
        *err = MP_ERR_NUM;
        return false;
    }
    if (tl->count == tl->cap) {
        size_t next = tl->cap ? tl->cap * 2 : 32;
        Token *p = (Token *)realloc(tl->items, next * sizeof(Token));
        if (!p) {
            free(t.text);
            free(t.sheet);
            *err = MP_ERR_ERROR;
            return false;
        }
        tl->items = p;
        tl->cap = next;
    }
    tl->items[tl->count++] = t;
    return true;
}

/* Match ^\$?[A-Za-z]{1,3}\$?\d+ starting at s[0..rem-1]; returns match length or 0. */
static size_t match_cell_ref_prefix(const char *s, size_t rem, bool nonzero_first_digit) {
    size_t i = 0;
    if (i < rem && s[i] == '$') i++;
    size_t letters = 0;
    while (i < rem && ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z')) && letters < 3) {
        i++; letters++;
    }
    if (letters == 0) return 0;
    if (i < rem && s[i] == '$') i++;
    if (i >= rem || !is_ascii_digit(s[i])) return 0;
    if (nonzero_first_digit && s[i] == '0') return 0;
    while (i < rem && is_ascii_digit(s[i])) i++;
    return i;
}

static bool is_ident_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
}

/* Matches grouped or ungrouped numeric prefix inside formula lexer */
static size_t match_formula_number(const char *s, size_t rem, bool allow_grouped) {
    size_t best = 0;
    if (allow_grouped) {
        /* Try: \d{1,3}(?:\.\d{3})+,\d+ */
        {
            size_t i = 0, d = 0;
            while (i < rem && is_ascii_digit(s[i]) && d < 3) { i++; d++; }
            if (d >= 1) {
                size_t groups = 0;
                while (i + 3 < rem && s[i] == '.' &&
                       is_ascii_digit(s[i+1]) && is_ascii_digit(s[i+2]) && is_ascii_digit(s[i+3])) {
                    i += 4; groups++;
                }
                if (groups >= 1 && i + 1 < rem && s[i] == ',' && is_ascii_digit(s[i+1])) {
                    i++;
                    while (i < rem && is_ascii_digit(s[i])) i++;
                    if (i > best) best = i;
                }
            }
        }
        /* Try: \d{1,3}(?:,\d{3})+(?:\.\d+)? */
        {
            size_t i = 0, d = 0;
            while (i < rem && is_ascii_digit(s[i]) && d < 3) { i++; d++; }
            if (d >= 1) {
                size_t groups = 0;
                while (i + 3 < rem && s[i] == ',' &&
                       is_ascii_digit(s[i+1]) && is_ascii_digit(s[i+2]) && is_ascii_digit(s[i+3])) {
                    i += 4; groups++;
                }
                if (groups >= 1) {
                    if (i + 1 < rem && s[i] == '.' && is_ascii_digit(s[i+1])) {
                        i++;
                        while (i < rem && is_ascii_digit(s[i])) i++;
                    }
                    if (i > best) best = i;
                }
            }
        }
        /* Try: \d{1,3}(?:[ \u00a0\u202f]\d{3})+(?:[.,]\d+)? */
        {
            size_t i = 0, d = 0;
            while (i < rem && is_ascii_digit(s[i]) && d < 3) { i++; d++; }
            if (d >= 1) {
                size_t groups = 0;
                while (i < rem) {
                    size_t sp = 0;
                    if (s[i] == ' ') sp = 1;
                    else if (i + 1 < rem && (unsigned char)s[i] == 0xC2 && (unsigned char)s[i+1] == 0xA0) sp = 2;
                    else if (i + 2 < rem && (unsigned char)s[i] == 0xE2 && (unsigned char)s[i+1] == 0x80 && (unsigned char)s[i+2] == 0xAF) sp = 3;
                    if (sp > 0 && i + sp + 2 < rem &&
                        is_ascii_digit(s[i+sp]) && is_ascii_digit(s[i+sp+1]) && is_ascii_digit(s[i+sp+2])) {
                        i += sp + 3; groups++;
                    } else break;
                }
                if (groups >= 1) {
                    if (i + 1 < rem && (s[i] == '.' || s[i] == ',') && is_ascii_digit(s[i+1])) {
                        i++;
                        while (i < rem && is_ascii_digit(s[i])) i++;
                    }
                    if (i > best) best = i;
                }
            }
        }
    }
    /* Plain: \d+(?:\.\d*)?|\.\d+ */
    {
        size_t i = 0;
        if (i < rem && is_ascii_digit(s[i])) {
            while (i < rem && is_ascii_digit(s[i])) i++;
            if (i < rem && s[i] == '.') {
                i++;
                while (i < rem && is_ascii_digit(s[i])) i++;
            }
            if (i > best) best = i;
        } else if (i + 1 < rem && s[i] == '.' && is_ascii_digit(s[i+1])) {
            i++;
            while (i < rem && is_ascii_digit(s[i])) i++;
            if (i > best) best = i;
        }
    }
    if (best == 0) return 0;
    /* Optional exponent [eE][+-]?\d+ */
    if (best < rem && (s[best] == 'e' || s[best] == 'E')) {
        size_t p = best + 1;
        if (p < rem && (s[p] == '+' || s[p] == '-')) p++;
        size_t dstart = p;
        while (p < rem && is_ascii_digit(s[p])) p++;
        if (p > dstart) best = p;
    }
    return best;
}

static bool lex_formula(const char *src, size_t len, TokenList *out, MpErrCode *err) {
    memset(out, 0, sizeof(*out));
    *err = MP_ERR_NONE;
    bool paren_is_func[MP_MAX_DEPTH + 16];
    size_t paren_depth = 0;
    size_t pos = 0;

    while (pos < len) {
        /* Skip whitespace */
        size_t probe = pos;
        uint32_t cp = mp_utf8_next(src, len, &probe);
        if (is_ws_cp(cp)) { pos = probe; continue; }

        char c = src[pos];
        size_t rem = len - pos;

        /* Error literals: #REF!, #VALUE!, #DIV/0!, #NUM!, #NAME?, #N/A, #CYCLE!, #ERROR! */
        if (c == '#') {
            static const struct { const char *lit; size_t n; MpErrCode code; } ERRS[] = {
                { "#DIV/0!", 7, MP_ERR_DIV0 },
                { "#VALUE!", 7, MP_ERR_VALUE },
                { "#CYCLE!", 7, MP_ERR_CYCLE },
                { "#ERROR!", 7, MP_ERR_ERROR },
                { "#NAME?",  6, MP_ERR_NAME },
                { "#REF!",   5, MP_ERR_REF },
                { "#NUM!",   5, MP_ERR_NUM },
                { "#N/A",    4, MP_ERR_NA }
            };
            bool matched = false;
            for (size_t k = 0; k < sizeof(ERRS)/sizeof(ERRS[0]); k++) {
                if (rem >= ERRS[k].n && mp_ascii_ncasecmp(src + pos, ERRS[k].lit, ERRS[k].n) == 0) {
                    Token t;
                    memset(&t, 0, sizeof(t));
                    t.type = TOK_ERROR;
                    t.err = ERRS[k].code;
                    if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
                    pos += ERRS[k].n;
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
            *err = MP_ERR_VALUE;
            tok_list_free(out);
            return false;
        }

        /* String literal "..." with "" escape */
        if (c == '"') {
            MpBuf sb;
            mp_buf_init(&sb);
            size_t end = pos + 1;
            bool closed = false;
            while (end < len) {
                if (src[end] == '"') {
                    if (end + 1 < len && src[end + 1] == '"') {
                        if (!mp_buf_push_char(&sb, '"')) { mp_buf_free(&sb); *err = MP_ERR_ERROR; tok_list_free(out); return false; }
                        end += 2;
                        continue;
                    }
                    closed = true;
                    end++;
                    break;
                }
                if (!mp_buf_push_char(&sb, src[end++])) { mp_buf_free(&sb); *err = MP_ERR_ERROR; tok_list_free(out); return false; }
            }
            if (!closed) { mp_buf_free(&sb); *err = MP_ERR_VALUE; tok_list_free(out); return false; }
            Token t;
            memset(&t, 0, sizeof(t));
            t.type = TOK_STRING;
            t.text = mp_buf_detach(&sb, &t.len);
            if (!t.text) { *err = MP_ERR_ERROR; tok_list_free(out); return false; }
            if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
            pos = end;
            continue;
        }

        /* Quoted sheet reference: '((?:[^']|'')+)'!(\$?[A-Za-z]{1,3}\$?\d+) */
        if (c == '\'') {
            MpBuf sh;
            mp_buf_init(&sh);
            size_t p = pos + 1;
            bool closed = false;
            while (p < len) {
                if (src[p] == '\'') {
                    if (p + 1 < len && src[p + 1] == '\'') {
                        mp_buf_push_char(&sh, '\'');
                        p += 2;
                        continue;
                    }
                    closed = true;
                    p++;
                    break;
                }
                mp_buf_push_char(&sh, src[p++]);
            }
            if (closed && sh.len > 0 && p < len && src[p] == '!') {
                size_t rlen = match_cell_ref_prefix(src + p + 1, len - (p + 1), false);
                if (rlen > 0) {
                    Token t;
                    memset(&t, 0, sizeof(t));
                    t.type = TOK_REF;
                    t.text = mp_strdup_n(src + p + 1, rlen);
                    t.len = rlen;
                    t.sheet = mp_buf_detach(&sh, NULL);
                    if (!t.text || !t.sheet) { free(t.text); free(t.sheet); *err = MP_ERR_ERROR; tok_list_free(out); return false; }
                    for (size_t k = 0; k < t.len; k++) t.text[k] = (char)toupper((unsigned char)t.text[k]);
                    if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
                    pos = p + 1 + rlen;
                    continue;
                }
            }
            mp_buf_free(&sh);
            *err = MP_ERR_VALUE;
            tok_list_free(out);
            return false;
        }

        /* Unquoted sheet reference: [A-Za-z_](?:[A-Za-z0-9_. ]{0,98}[A-Za-z0-9_.])?!(\$?[A-Za-z]{1,3}\$?\d+) */
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_') {
            size_t bang = 0;
            size_t max_scan = rem < 102 ? rem : 102;
            for (size_t k = 1; k < max_scan; k++) {
                char ch = src[pos + k];
                if (ch == '!') {
                    if (src[pos + k - 1] != ' ') bang = k;
                    break;
                }
                if (!(is_ident_char(ch) || ch == ' ')) break;
            }
            if (bang > 0 && bang <= 100) {
                size_t rlen = match_cell_ref_prefix(src + pos + bang + 1, rem - bang - 1, false);
                if (rlen > 0) {
                    Token t;
                    memset(&t, 0, sizeof(t));
                    t.type = TOK_REF;
                    t.text = mp_strdup_n(src + pos + bang + 1, rlen);
                    t.len = rlen;
                    t.sheet = mp_strdup_n(src + pos, bang);
                    if (!t.text || !t.sheet) { free(t.text); free(t.sheet); *err = MP_ERR_ERROR; tok_list_free(out); return false; }
                    for (size_t k = 0; k < t.len; k++) t.text[k] = (char)toupper((unsigned char)t.text[k]);
                    if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
                    pos += bang + 1 + rlen;
                    continue;
                }
            }
        }

        /* Dollar-prefixed absolute cell reference BEFORE currency prefix */
        if (c == '$') {
            size_t rlen = match_cell_ref_prefix(src + pos, rem, true);
            if (rlen > 0 && (pos + rlen >= len || !is_ident_char(src[pos + rlen]))) {
                Token t;
                memset(&t, 0, sizeof(t));
                t.type = TOK_REF;
                t.text = mp_strdup_n(src + pos, rlen);
                t.len = rlen;
                if (!t.text) { *err = MP_ERR_ERROR; tok_list_free(out); return false; }
                for (size_t k = 0; k < t.len; k++) t.text[k] = (char)toupper((unsigned char)t.text[k]);
                if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
                pos += rlen;
                continue;
            }
        }

        /* Number or currency-prefixed number */
        bool curr_prefix = mp_is_currency_cp(cp);
        if (is_ascii_digit(c) || c == '.' || curr_prefix) {
            size_t start = curr_prefix ? (probe - pos) : 0;
            if (curr_prefix) {
                while (pos + start < len) {
                    size_t p2 = pos + start;
                    uint32_t wcp = mp_utf8_next(src, len, &p2);
                    if (is_ws_cp(wcp)) start = p2 - pos;
                    else break;
                }
            }
            bool in_func = false;
            for (size_t k = 0; k < paren_depth; k++) {
                if (paren_is_func[k]) { in_func = true; break; }
            }
            size_t nlen = match_formula_number(src + pos + start, rem - start, !in_func || curr_prefix);
            if (nlen == 0) { *err = MP_ERR_VALUE; tok_list_free(out); return false; }
            size_t consumed = start + nlen;
            /* Optional trailing whitespace + currency symbol */
            size_t after = pos + consumed;
            while (after < len) {
                size_t p2 = after;
                uint32_t wcp = mp_utf8_next(src, len, &p2);
                if (is_ws_cp(wcp)) after = p2;
                else break;
            }
            if (after < len) {
                size_t p2 = after;
                uint32_t scp = mp_utf8_next(src, len, &p2);
                if (mp_is_currency_cp(scp)) consumed = p2 - pos;
            }
            double val = 0.0;
            if (!mp_parse_number_literal(src + pos, consumed, &val)) {
                *err = MP_ERR_VALUE;
                tok_list_free(out);
                return false;
            }
            Token t;
            memset(&t, 0, sizeof(t));
            t.type = TOK_NUMBER;
            t.num = val;
            if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
            pos += consumed;
            continue;
        }

        /* Identifier or unqualified cell reference */
        if (c == '$' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_') {
            size_t p = pos + 1;
            while (p < len && (is_ident_char(src[p]) || src[p] == '$')) p++;
            size_t ilen = p - pos;
            /* Check if followed by '(' (function call) */
            size_t la = p;
            while (la < len && (src[la] == ' ' || src[la] == '\t' || src[la] == '\r' || src[la] == '\n')) la++;
            bool is_func = (la < len && src[la] == '(');
            size_t rlen = match_cell_ref_prefix(src + pos, ilen, false);
            Token t;
            memset(&t, 0, sizeof(t));
            t.type = (!is_func && rlen == ilen) ? TOK_REF : TOK_IDENT;
            t.text = mp_strdup_n(src + pos, ilen);
            t.len = ilen;
            if (!t.text) { *err = MP_ERR_ERROR; tok_list_free(out); return false; }
            for (size_t k = 0; k < t.len; k++) t.text[k] = (char)toupper((unsigned char)t.text[k]);
            if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
            pos = p;
            continue;
        }

        /* Operators: <= >= <> != == + - * / ^ % & = < > ( ) , ; : */
        size_t oplen = 0;
        if (rem >= 2 && (
            (c == '<' && (src[pos+1] == '=' || src[pos+1] == '>')) ||
            (c == '>' && src[pos+1] == '=') ||
            (c == '!' && src[pos+1] == '=') ||
            (c == '=' && src[pos+1] == '='))) {
            oplen = 2;
        } else if (strchr("+-*/^%&=<>(),;:", c) != NULL) {
            oplen = 1;
        }
        if (oplen == 0) {
            *err = MP_ERR_VALUE;
            tok_list_free(out);
            return false;
        }
        if (oplen == 1 && c == '(') {
            if (paren_depth < MP_MAX_DEPTH + 16) {
                bool prev_ident = (out->count > 0 && out->items[out->count - 1].type == TOK_IDENT);
                paren_is_func[paren_depth++] = prev_ident;
            }
        } else if (oplen == 1 && c == ')') {
            if (paren_depth > 0) paren_depth--;
        }
        Token t;
        memset(&t, 0, sizeof(t));
        t.type = TOK_OP;
        t.text = mp_strdup_n(src + pos, oplen);
        t.len = oplen;
        if (!t.text) { *err = MP_ERR_ERROR; tok_list_free(out); return false; }
        if (!tok_list_push(out, t, err)) { tok_list_free(out); return false; }
        pos += oplen;
    }

    Token eof;
    memset(&eof, 0, sizeof(eof));
    eof.type = TOK_END;
    if (!tok_list_push(out, eof, err)) { tok_list_free(out); return false; }
    return true;
}

/* ============================================================================
 * Arena-Allocated AST & Recursive-Descent Parser
 * ============================================================================ */

typedef enum {
    NODE_NUMBER = 0,
    NODE_STRING,
    NODE_BOOL,
    NODE_ERROR,
    NODE_VAR,
    NODE_REF,
    NODE_RANGE,
    NODE_PERCENT,
    NODE_UNARY,
    NODE_BINARY,
    NODE_CALL
} NodeType;

typedef struct {
    NodeType  type;
    double    num;
    bool      b;
    MpErrCode err;
    const char *str;     /* points into TokenList */
    size_t      str_len;
    const char *sheet;   /* points into TokenList */
    const char *end_ref; /* for NODE_RANGE */
    const char *end_sheet;
    char        op[4];
    int         left;    /* arena index or -1 */
    int         right;   /* arena index or -1 */
    int        *args;    /* arena indices for NODE_CALL */
    size_t      arg_count;
} AstNode;

typedef struct {
    AstNode *nodes;
    size_t   count;
    size_t   cap;
} AstArena;

static void arena_free(AstArena *a) {
    for (size_t i = 0; i < a->count; i++) free(a->nodes[i].args);
    free(a->nodes);
    a->nodes = NULL;
    a->count = 0;
    a->cap = 0;
}

static int arena_alloc(AstArena *a, NodeType type, MpErrCode *err) {
    if (a->count >= MP_MAX_NODES) { *err = MP_ERR_NUM; return -1; }
    if (a->count == a->cap) {
        size_t next = a->cap ? a->cap * 2 : 32;
        AstNode *p = (AstNode *)realloc(a->nodes, next * sizeof(AstNode));
        if (!p) { *err = MP_ERR_ERROR; return -1; }
        a->nodes = p;
        a->cap = next;
    }
    int idx = (int)a->count++;
    memset(&a->nodes[idx], 0, sizeof(AstNode));
    a->nodes[idx].type = type;
    a->nodes[idx].left = -1;
    a->nodes[idx].right = -1;
    return idx;
}

typedef struct {
    const TokenList *tl;
    size_t           pos;
    int              depth;
    AstArena        *arena;
    MpErrCode        err;
} Parser;

static const Token *p_peek(const Parser *p) { return &p->tl->items[p->pos]; }

static bool p_is_op(const Parser *p, const char *op) {
    const Token *t = p_peek(p);
    return t->type == TOK_OP && strcmp(t->text, op) == 0;
}

static bool p_take_op(Parser *p, const char *op) {
    if (p_is_op(p, op)) { p->pos++; return true; }
    return false;
}

static int parse_comparison(Parser *p);
static int parse_unary(Parser *p);

static int parse_primary(Parser *p) {
    if (++p->depth > MP_MAX_DEPTH) { p->err = MP_ERR_NUM; p->depth--; return -1; }
    int res = -1;
    const Token *t = p_peek(p);

    if (p_take_op(p, "(")) {
        res = parse_comparison(p);
        if (res >= 0 && !p_take_op(p, ")")) { p->err = MP_ERR_VALUE; res = -1; }
        p->depth--;
        return res;
    }
    if (t->type == TOK_NUMBER) {
        p->pos++;
        res = arena_alloc(p->arena, NODE_NUMBER, &p->err);
        if (res >= 0) p->arena->nodes[res].num = t->num;
        p->depth--;
        return res;
    }
    if (t->type == TOK_STRING) {
        p->pos++;
        res = arena_alloc(p->arena, NODE_STRING, &p->err);
        if (res >= 0) { p->arena->nodes[res].str = t->text; p->arena->nodes[res].str_len = t->len; }
        p->depth--;
        return res;
    }
    if (t->type == TOK_ERROR) {
        p->pos++;
        res = arena_alloc(p->arena, NODE_ERROR, &p->err);
        if (res >= 0) p->arena->nodes[res].err = t->err;
        p->depth--;
        return res;
    }
    if (t->type == TOK_REF) {
        p->pos++;
        if (p_take_op(p, ":")) {
            const Token *end = p_peek(p);
            if (end->type != TOK_REF) { p->err = MP_ERR_REF; p->depth--; return -1; }
            p->pos++;
            res = arena_alloc(p->arena, NODE_RANGE, &p->err);
            if (res >= 0) {
                p->arena->nodes[res].str = t->text;
                p->arena->nodes[res].sheet = t->sheet;
                p->arena->nodes[res].end_ref = end->text;
                p->arena->nodes[res].end_sheet = end->sheet;
            }
            p->depth--;
            return res;
        }
        res = arena_alloc(p->arena, NODE_REF, &p->err);
        if (res >= 0) {
            p->arena->nodes[res].str = t->text;
            p->arena->nodes[res].str_len = t->len;
            p->arena->nodes[res].sheet = t->sheet;
        }
        p->depth--;
        return res;
    }
    if (t->type == TOK_IDENT) {
        p->pos++;
        if (p_take_op(p, "(")) {
            int *args = NULL;
            size_t argc = 0, argcap = 0;
            if (!p_take_op(p, ")")) {
                for (;;) {
                    int a = parse_comparison(p);
                    if (a < 0) { free(args); p->depth--; return -1; }
                    if (argc == argcap) {
                        size_t nc = argcap ? argcap * 2 : 8;
                        int *np = (int *)realloc(args, nc * sizeof(int));
                        if (!np) { free(args); p->err = MP_ERR_ERROR; p->depth--; return -1; }
                        args = np; argcap = nc;
                    }
                    args[argc++] = a;
                    if (!p_take_op(p, ",") && !p_take_op(p, ";")) break;
                }
                if (!p_take_op(p, ")")) { free(args); p->err = MP_ERR_VALUE; p->depth--; return -1; }
            }
            res = arena_alloc(p->arena, NODE_CALL, &p->err);
            if (res < 0) { free(args); p->depth--; return -1; }
            p->arena->nodes[res].str = t->text;
            p->arena->nodes[res].str_len = t->len;
            p->arena->nodes[res].args = args;
            p->arena->nodes[res].arg_count = argc;
            p->depth--;
            return res;
        }
        if (strcmp(t->text, "TRUE") == 0 || strcmp(t->text, "FALSE") == 0) {
            res = arena_alloc(p->arena, NODE_BOOL, &p->err);
            if (res >= 0) p->arena->nodes[res].b = (t->text[0] == 'T');
            p->depth--;
            return res;
        }
        if (strcmp(t->text, "PI") == 0) {
            res = arena_alloc(p->arena, NODE_NUMBER, &p->err);
            if (res >= 0) p->arena->nodes[res].num = MP_PI;
            p->depth--;
            return res;
        }
        res = arena_alloc(p->arena, NODE_VAR, &p->err);
        if (res >= 0) { p->arena->nodes[res].str = t->text; p->arena->nodes[res].str_len = t->len; }
        p->depth--;
        return res;
    }

    p->err = MP_ERR_VALUE;
    p->depth--;
    return -1;
}

static int parse_postfix(Parser *p) {
    int node = parse_primary(p);
    while (node >= 0 && p_take_op(p, "%")) {
        int pct = arena_alloc(p->arena, NODE_PERCENT, &p->err);
        if (pct < 0) return -1;
        p->arena->nodes[pct].left = node;
        node = pct;
    }
    return node;
}

static int parse_power(Parser *p) {
    int node = parse_postfix(p);
    if (node >= 0 && p_take_op(p, "^")) {
        int rhs = parse_unary(p);
        if (rhs < 0) return -1;
        int bin = arena_alloc(p->arena, NODE_BINARY, &p->err);
        if (bin < 0) return -1;
        p->arena->nodes[bin].op[0] = '^';
        p->arena->nodes[bin].op[1] = '\0';
        p->arena->nodes[bin].left = node;
        p->arena->nodes[bin].right = rhs;
        node = bin;
    }
    return node;
}

static int parse_unary(Parser *p) {
    if (++p->depth > MP_MAX_DEPTH) { p->err = MP_ERR_NUM; p->depth--; return -1; }
    int res = -1;
    if (p_take_op(p, "+")) {
        int sub = parse_unary(p);
        if (sub >= 0) {
            res = arena_alloc(p->arena, NODE_UNARY, &p->err);
            if (res >= 0) { p->arena->nodes[res].op[0] = '+'; p->arena->nodes[res].left = sub; }
        }
    } else if (p_take_op(p, "-")) {
        int sub = parse_unary(p);
        if (sub >= 0) {
            res = arena_alloc(p->arena, NODE_UNARY, &p->err);
            if (res >= 0) { p->arena->nodes[res].op[0] = '-'; p->arena->nodes[res].left = sub; }
        }
    } else {
        res = parse_power(p);
    }
    p->depth--;
    return res;
}

static int parse_multiply(Parser *p) {
    int node = parse_unary(p);
    while (node >= 0 && (p_is_op(p, "*") || p_is_op(p, "/"))) {
        char op = p_peek(p)->text[0];
        p->pos++;
        int rhs = parse_unary(p);
        if (rhs < 0) return -1;
        int bin = arena_alloc(p->arena, NODE_BINARY, &p->err);
        if (bin < 0) return -1;
        p->arena->nodes[bin].op[0] = op;
        p->arena->nodes[bin].left = node;
        p->arena->nodes[bin].right = rhs;
        node = bin;
    }
    return node;
}

static int parse_add(Parser *p) {
    int node = parse_multiply(p);
    while (node >= 0 && (p_is_op(p, "+") || p_is_op(p, "-"))) {
        char op = p_peek(p)->text[0];
        p->pos++;
        int rhs = parse_multiply(p);
        if (rhs < 0) return -1;
        int bin = arena_alloc(p->arena, NODE_BINARY, &p->err);
        if (bin < 0) return -1;
        p->arena->nodes[bin].op[0] = op;
        p->arena->nodes[bin].left = node;
        p->arena->nodes[bin].right = rhs;
        node = bin;
    }
    return node;
}

static int parse_concat(Parser *p) {
    int node = parse_add(p);
    while (node >= 0 && p_take_op(p, "&")) {
        int rhs = parse_add(p);
        if (rhs < 0) return -1;
        int bin = arena_alloc(p->arena, NODE_BINARY, &p->err);
        if (bin < 0) return -1;
        p->arena->nodes[bin].op[0] = '&';
        p->arena->nodes[bin].left = node;
        p->arena->nodes[bin].right = rhs;
        node = bin;
    }
    return node;
}

static bool is_cmp_op(const char *s) {
    return strcmp(s, "=") == 0 || strcmp(s, "==") == 0 || strcmp(s, "!=") == 0 ||
           strcmp(s, "<>") == 0 || strcmp(s, "<") == 0 || strcmp(s, ">") == 0 ||
           strcmp(s, "<=") == 0 || strcmp(s, ">=") == 0;
}

static int parse_comparison(Parser *p) {
    int node = parse_concat(p);
    while (node >= 0 && p_peek(p)->type == TOK_OP && is_cmp_op(p_peek(p)->text)) {
        const char *op = p_peek(p)->text;
        p->pos++;
        int rhs = parse_concat(p);
        if (rhs < 0) return -1;
        int bin = arena_alloc(p->arena, NODE_BINARY, &p->err);
        if (bin < 0) return -1;
        snprintf(p->arena->nodes[bin].op, sizeof(p->arena->nodes[bin].op), "%s", op);
        p->arena->nodes[bin].left = node;
        p->arena->nodes[bin].right = rhs;
        node = bin;
    }
    return node;
}

/* ============================================================================
 * Value Coercion, Comparison & Criteria Matcher
 * ============================================================================ */

static MpErrCode require_scalar(const MpVal *v) {
    MpErrCode e = val_error_code(v);
    if (e != MP_ERR_NONE) return e;
    if (v->type == MP_VAL_RANGE) return MP_ERR_VALUE;
    return MP_ERR_NONE;
}

static MpErrCode to_numeric(const MpVal *v, double *out) {
    MpErrCode e = require_scalar(v);
    if (e != MP_ERR_NONE) return e;
    switch (v->type) {
        case MP_VAL_EMPTY:  *out = 0.0; return MP_ERR_NONE;
        case MP_VAL_NUMBER:
            if (!isfinite(v->u.num)) return MP_ERR_NUM;
            *out = (v->u.num == 0.0) ? 0.0 : v->u.num;
            return MP_ERR_NONE;
        case MP_VAL_BOOL:   *out = v->u.b ? 1.0 : 0.0; return MP_ERR_NONE;
        case MP_VAL_STRING: {
            if (v->u.str.len == 0) { *out = 0.0; return MP_ERR_NONE; }
            double parsed = 0.0;
            if (!mp_parse_number_literal(v->u.str.ptr, v->u.str.len, &parsed)) return MP_ERR_VALUE;
            *out = parsed;
            return MP_ERR_NONE;
        }
        default: return MP_ERR_VALUE;
    }
}

static MpErrCode to_truthy(const MpVal *v, bool *out) {
    MpErrCode e = require_scalar(v);
    if (e != MP_ERR_NONE) return e;
    if (v->type == MP_VAL_BOOL) { *out = v->u.b; return MP_ERR_NONE; }
    if (v->type == MP_VAL_EMPTY) { *out = false; return MP_ERR_NONE; }
    if (v->type == MP_VAL_STRING && v->u.str.len == 0) { *out = false; return MP_ERR_NONE; }
    double d = 0.0;
    e = to_numeric(v, &d);
    if (e != MP_ERR_NONE) return e;
    *out = (d != 0.0);
    return MP_ERR_NONE;
}

static MpErrCode to_text_buf(const MpVal *v, MpBuf *out) {
    MpErrCode e = require_scalar(v);
    if (e != MP_ERR_NONE) return e;
    if (!mp_val_format(v, out)) return MP_ERR_ERROR;
    return MP_ERR_NONE;
}

static int cmp_strings_ci(const char *a, size_t alen, const char *b, size_t blen) {
    size_t pa = 0, pb = 0;
    while (pa < alen && pb < blen) {
        uint32_t ca = mp_cp_tolower(mp_utf8_next(a, alen, &pa));
        uint32_t cb = mp_cp_tolower(mp_utf8_next(b, blen, &pb));
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (pa < alen) return 1;
    if (pb < blen) return -1;
    return 0;
}

static int val_rank(MpValType t) {
    if (t == MP_VAL_NUMBER) return 0;
    if (t == MP_VAL_STRING) return 1;
    return 2; /* MP_VAL_BOOL */
}

static MpErrCode compare_values(const MpVal *a, const MpVal *b, int *out_cmp) {
    MpErrCode ea = require_scalar(a);
    if (ea != MP_ERR_NONE) return ea;
    MpErrCode eb = require_scalar(b);
    if (eb != MP_ERR_NONE) return eb;

    if (a->type == MP_VAL_EMPTY && b->type == MP_VAL_EMPTY) {
        *out_cmp = 0;
        return MP_ERR_NONE;
    }

    MpVal zero_a = *a;
    MpVal zero_b = *b;
    static char EMPTY_STR[] = "";

    if (a->type == MP_VAL_EMPTY) {
        if (b->type == MP_VAL_NUMBER) { zero_a.type = MP_VAL_NUMBER; zero_a.u.num = 0.0; }
        else if (b->type == MP_VAL_BOOL) { zero_a.type = MP_VAL_BOOL; zero_a.u.b = false; }
        else { zero_a.type = MP_VAL_STRING; zero_a.u.str.ptr = EMPTY_STR; zero_a.u.str.len = 0; }
    } else if (b->type == MP_VAL_EMPTY) {
        if (a->type == MP_VAL_NUMBER) { zero_b.type = MP_VAL_NUMBER; zero_b.u.num = 0.0; }
        else if (a->type == MP_VAL_BOOL) { zero_b.type = MP_VAL_BOOL; zero_b.u.b = false; }
        else { zero_b.type = MP_VAL_STRING; zero_b.u.str.ptr = EMPTY_STR; zero_b.u.str.len = 0; }
    }

    int ra = val_rank(zero_a.type), rb = val_rank(zero_b.type);
    if (ra != rb) { *out_cmp = (ra < rb) ? -1 : 1; return MP_ERR_NONE; }
    if (ra == 0) {
        *out_cmp = (zero_a.u.num < zero_b.u.num) ? -1 : (zero_a.u.num > zero_b.u.num) ? 1 : 0;
        return MP_ERR_NONE;
    }
    if (ra == 1) {
        *out_cmp = cmp_strings_ci(zero_a.u.str.ptr, zero_a.u.str.len, zero_b.u.str.ptr, zero_b.u.str.len);
        return MP_ERR_NONE;
    }
    *out_cmp = (zero_a.u.b == zero_b.u.b) ? 0 : (zero_a.u.b ? 1 : -1);
    return MP_ERR_NONE;
}

static bool compare_same_type(const MpVal *a, const MpVal *b, int *out_cmp) {
    if (val_error_code(a) != MP_ERR_NONE || val_error_code(b) != MP_ERR_NONE) return false;
    if (a->type != b->type) return false;
    if (a->type == MP_VAL_NUMBER) {
        *out_cmp = (a->u.num < b->u.num) ? -1 : (a->u.num > b->u.num) ? 1 : 0;
        return true;
    }
    if (a->type == MP_VAL_BOOL) {
        *out_cmp = (a->u.b == b->u.b) ? 0 : (a->u.b ? 1 : -1);
        return true;
    }
    if (a->type == MP_VAL_STRING) {
        *out_cmp = cmp_strings_ci(a->u.str.ptr, a->u.str.len, b->u.str.ptr, b->u.str.len);
        return true;
    }
    return false;
}

typedef enum {
    CRIT_EMPTY_OR_ZERO = 0,
    CRIT_BLANK,
    CRIT_NON_BLANK,
    CRIT_NUM_OP,
    CRIT_BOOL_OP,
    CRIT_STR_EQ,
    CRIT_STR_NE,
    CRIT_STR_CMP,
    CRIT_NUM_OR_STR_EQ
} CritKind;

typedef struct {
    CritKind    kind;
    int         op; /* 0:=, 1:<>, 2:<, 3:<=, 4:>, 5:>= */
    double      num;
    bool        b;
    char       *str;
    size_t      str_len;
    WildPattern wild;
    bool        has_wild;
} Criteria;

static void criteria_free(Criteria *c) {
    free(c->str);
    if (c->has_wild) wild_free(&c->wild);
    memset(c, 0, sizeof(*c));
}

static bool criteria_build(const MpVal *v, Criteria *out) {
    memset(out, 0, sizeof(*out));
    if (v->type == MP_VAL_EMPTY) { out->kind = CRIT_EMPTY_OR_ZERO; return true; }
    if (v->type == MP_VAL_NUMBER) { out->kind = CRIT_NUM_OP; out->op = 0; out->num = v->u.num; return true; }
    if (v->type == MP_VAL_BOOL) { out->kind = CRIT_BOOL_OP; out->op = 0; out->b = v->u.b; return true; }
    if (v->type != MP_VAL_STRING) return false;

    const char *raw = v->u.str.ptr;
    size_t rlen = v->u.str.len;
    int op = -1;
    size_t oplen = 0;
    if (rlen >= 2 && memcmp(raw, ">=", 2) == 0) { op = 5; oplen = 2; }
    else if (rlen >= 2 && memcmp(raw, "<=", 2) == 0) { op = 3; oplen = 2; }
    else if (rlen >= 2 && memcmp(raw, "<>", 2) == 0) { op = 1; oplen = 2; }
    else if (rlen >= 1 && raw[0] == '>') { op = 4; oplen = 1; }
    else if (rlen >= 1 && raw[0] == '<') { op = 2; oplen = 1; }
    else if (rlen >= 1 && raw[0] == '=') { op = 0; oplen = 1; }

    if (op >= 0) {
        const char *rhs = raw + oplen;
        size_t rhslen = rlen - oplen;
        if (rhslen == 0) {
            if (op == 0) { out->kind = CRIT_BLANK; return true; }
            if (op == 1) { out->kind = CRIT_NON_BLANK; return true; }
        }
        /* Trim rhs for TRUE/FALSE check */
        size_t t0 = 0, t1 = rhslen;
        while (t0 < t1 && isspace((unsigned char)rhs[t0])) t0++;
        while (t1 > t0 && isspace((unsigned char)rhs[t1 - 1])) t1--;
        if ((t1 - t0 == 4 && mp_ascii_ncasecmp(rhs + t0, "TRUE", 4) == 0) ||
            (t1 - t0 == 5 && mp_ascii_ncasecmp(rhs + t0, "FALSE", 5) == 0)) {
            out->kind = CRIT_BOOL_OP;
            out->op = op;
            out->b = (t1 - t0 == 4);
            return true;
        }
        double num = 0.0;
        if (mp_parse_number_literal(rhs, rhslen, &num)) {
            out->kind = CRIT_NUM_OP;
            out->op = op;
            out->num = num;
            return true;
        }
        if (op == 0 || op == 1) {
            if (!wild_parse(rhs, rhslen, &out->wild)) return false;
            out->has_wild = true;
            out->kind = (op == 0) ? CRIT_STR_EQ : CRIT_STR_NE;
            return true;
        }
        out->kind = CRIT_STR_CMP;
        out->op = op;
        out->str = mp_strdup_n(rhs, rhslen);
        out->str_len = rhslen;
        return out->str != NULL;
    }

    if (rlen == 0) { out->kind = CRIT_BLANK; return true; }
    size_t t0 = 0, t1 = rlen;
    while (t0 < t1 && isspace((unsigned char)raw[t0])) t0++;
    while (t1 > t0 && isspace((unsigned char)raw[t1 - 1])) t1--;
    if ((t1 - t0 == 4 && mp_ascii_ncasecmp(raw + t0, "TRUE", 4) == 0) ||
        (t1 - t0 == 5 && mp_ascii_ncasecmp(raw + t0, "FALSE", 5) == 0)) {
        out->kind = CRIT_BOOL_OP;
        out->op = 0;
        out->b = (t1 - t0 == 4);
        return true;
    }
    double num = 0.0;
    if (mp_parse_number_literal(raw, rlen, &num)) {
        out->kind = CRIT_NUM_OR_STR_EQ;
        out->num = num;
        out->str = mp_strdup_n(raw, rlen);
        out->str_len = rlen;
        return out->str != NULL;
    }
    if (!wild_parse(raw, rlen, &out->wild)) return false;
    out->has_wild = true;
    out->kind = CRIT_STR_EQ;
    return true;
}

static bool test_cmp_op(int op, int cmp) {
    switch (op) {
        case 0: return cmp == 0;
        case 1: return cmp != 0;
        case 2: return cmp < 0;
        case 3: return cmp <= 0;
        case 4: return cmp > 0;
        case 5: return cmp >= 0;
    }
    return false;
}

static bool criteria_match(const Criteria *c, const MpVal *v, bool *budget_exceeded) {
    *budget_exceeded = false;
    switch (c->kind) {
        case CRIT_EMPTY_OR_ZERO:
            return v->type == MP_VAL_EMPTY ||
                   (v->type == MP_VAL_STRING && v->u.str.len == 0) ||
                   (v->type == MP_VAL_NUMBER && v->u.num == 0.0);
        case CRIT_BLANK:
            return v->type == MP_VAL_EMPTY || (v->type == MP_VAL_STRING && v->u.str.len == 0);
        case CRIT_NON_BLANK:
            return !(v->type == MP_VAL_EMPTY || (v->type == MP_VAL_STRING && v->u.str.len == 0));
        case CRIT_NUM_OP: {
            if (c->op == 1) { /* <> number matches anything not equal to that number */
                return !(v->type == MP_VAL_NUMBER && v->u.num == c->num);
            }
            if (v->type != MP_VAL_NUMBER) return false;
            int cmp = (v->u.num < c->num) ? -1 : (v->u.num > c->num) ? 1 : 0;
            return test_cmp_op(c->op, cmp);
        }
        case CRIT_BOOL_OP: {
            if (c->op == 1) {
                return !(v->type == MP_VAL_BOOL && v->u.b == c->b);
            }
            if (v->type != MP_VAL_BOOL) return false;
            int cmp = (v->u.b == c->b) ? 0 : (v->u.b ? 1 : -1);
            return test_cmp_op(c->op, cmp);
        }
        case CRIT_STR_EQ:
            if (v->type != MP_VAL_STRING || val_error_code(v) != MP_ERR_NONE) return false;
            return wild_match_full(&c->wild, v->u.str.ptr, v->u.str.len, budget_exceeded);
        case CRIT_STR_NE: {
            if (v->type != MP_VAL_STRING || val_error_code(v) != MP_ERR_NONE) return true;
            bool m = wild_match_full(&c->wild, v->u.str.ptr, v->u.str.len, budget_exceeded);
            return !m;
        }
        case CRIT_STR_CMP: {
            if (v->type != MP_VAL_STRING || val_error_code(v) != MP_ERR_NONE) return false;
            int cmp = cmp_strings_ci(v->u.str.ptr, v->u.str.len, c->str, c->str_len);
            return test_cmp_op(c->op, cmp);
        }
        case CRIT_NUM_OR_STR_EQ:
            if (v->type == MP_VAL_NUMBER && v->u.num == c->num) return true;
            if (v->type == MP_VAL_STRING && val_error_code(v) == MP_ERR_NONE &&
                cmp_strings_ci(v->u.str.ptr, v->u.str.len, c->str, c->str_len) == 0) return true;
            return false;
    }
    return false;
}

static int64_t find_lookup_index(const MpVal *items, size_t count, const MpVal *lookup,
                                 int mode, bool *budget_exceeded) {
    *budget_exceeded = false;
    if (mode == 0) {
        if (lookup->type == MP_VAL_STRING) {
            WildPattern wp;
            if (!wild_parse(lookup->u.str.ptr, lookup->u.str.len, &wp)) return -1;
            int64_t found = -1;
            for (size_t i = 0; i < count; i++) {
                if (items[i].type == MP_VAL_STRING && val_error_code(&items[i]) == MP_ERR_NONE) {
                    if (wild_match_full(&wp, items[i].u.str.ptr, items[i].u.str.len, budget_exceeded)) {
                        found = (int64_t)i;
                        break;
                    }
                    if (*budget_exceeded) break;
                }
            }
            wild_free(&wp);
            return found;
        }
        MpVal target = (lookup->type == MP_VAL_EMPTY) ? mp_val_number(0.0) : *lookup;
        for (size_t i = 0; i < count; i++) {
            if (items[i].type == target.type) {
                if (target.type == MP_VAL_NUMBER && items[i].u.num == target.u.num) return (int64_t)i;
                if (target.type == MP_VAL_BOOL && items[i].u.b == target.u.b) return (int64_t)i;
            }
        }
        return -1;
    }

    MpVal target = (lookup->type == MP_VAL_EMPTY) ? mp_val_number(0.0) : *lookup;
    int64_t best = -1;
    for (size_t i = 0; i < count; i++) {
        int cmp = 0;
        if (!compare_same_type(&items[i], &target, &cmp)) continue;
        if (mode > 0) {
            if (cmp <= 0) best = (int64_t)i;
            else break;
        } else {
            if (cmp >= 0) best = (int64_t)i;
            else break;
        }
    }
    return best;
}

/* ============================================================================
 * AST Evaluator (All 51 Excel Functions)
 * ============================================================================ */

typedef struct {
    const AstArena  *arena;
    const MpEvalCtx *ctx;
    size_t           steps;
} EvalState;

static int cmp_double_asc(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : (da > db) ? 1 : 0;
}

static bool is_aggregate_fn(const char *name) {
    static const char *const AGG[] = {
        "SUM", "COUNT", "COUNTA", "AVERAGE", "MIN", "MAX",
        "AND", "OR", "CONCAT", "CONCATENATE", "MEDIAN", "PRODUCT"
    };
    for (size_t i = 0; i < sizeof(AGG)/sizeof(AGG[0]); i++) {
        if (strcmp(name, AGG[i]) == 0) return true;
    }
    return false;
}

static MpVal eval_node(EvalState *st, int idx, int depth);

static MpVal resolve_matrix_arg(EvalState *st, int arg_idx) {
    const AstNode *n = &st->arena->nodes[arg_idx];
    if (n->type == NODE_RANGE) {
        if (n->sheet && n->end_sheet && mp_ascii_casecmp(n->sheet, n->end_sheet) != 0) {
            return mp_val_error(MP_ERR_REF);
        }
        const char *sheet = n->sheet ? n->sheet : n->end_sheet;
        if (st->ctx && st->ctx->resolve_range_matrix) {
            return st->ctx->resolve_range_matrix(st->ctx->user, n->str, n->end_ref, sheet);
        }
        if (st->ctx && st->ctx->resolve_range) {
            MpVal flat = st->ctx->resolve_range(st->ctx->user, n->str, n->end_ref, sheet);
            if (flat.type == MP_VAL_RANGE) {
                flat.u.range.rows = flat.u.range.rows * flat.u.range.cols;
                flat.u.range.cols = 1;
            }
            return flat;
        }
        return mp_val_error(MP_ERR_REF);
    }
    if (n->type == NODE_REF) {
        if (!st->ctx || !st->ctx->resolve_ref) return mp_val_error(MP_ERR_REF);
        MpVal v = st->ctx->resolve_ref(st->ctx->user, n->str, n->sheet);
        if (v.type == MP_VAL_ERROR && v.u.err == MP_ERR_CYCLE) return v;
        MpVal m = mp_val_range_alloc(1, 1);
        if (m.type != MP_VAL_RANGE) { mp_val_free(&v); return m; }
        m.u.range.items[0] = v;
        return m;
    }
    return mp_val_error(MP_ERR_VALUE);
}

/* Flatten evaluated argument values into a single owned array of MpVal (moves elements). */
typedef struct {
    MpVal *items;
    size_t count;
    size_t cap;
} ValList;

static void vallist_free(ValList *vl) {
    for (size_t i = 0; i < vl->count; i++) mp_val_free(&vl->items[i]);
    free(vl->items);
    vl->items = NULL;
    vl->count = 0;
    vl->cap = 0;
}

static bool vallist_push_move(ValList *vl, MpVal v) {
    if (v.type == MP_VAL_RANGE) {
        size_t n = v.u.range.rows * v.u.range.cols;
        for (size_t i = 0; i < n; i++) {
            MpVal elem = v.u.range.items[i];
            v.u.range.items[i] = mp_val_empty();
            if (!vallist_push_move(vl, elem)) { mp_val_free(&v); return false; }
        }
        mp_val_free(&v);
        return true;
    }
    if (vl->count == vl->cap) {
        size_t next = vl->cap ? vl->cap * 2 : 16;
        MpVal *p = (MpVal *)realloc(vl->items, next * sizeof(MpVal));
        if (!p) { mp_val_free(&v); return false; }
        vl->items = p;
        vl->cap = next;
    }
    vl->items[vl->count++] = v;
    return true;
}

static MpVal eval_binary(const char *op, const MpVal *a, const MpVal *b) {
    if (strcmp(op, "&") == 0) {
        MpBuf ba, bb;
        mp_buf_init(&ba); mp_buf_init(&bb);
        MpErrCode ea = to_text_buf(a, &ba);
        MpErrCode eb = (ea == MP_ERR_NONE) ? to_text_buf(b, &bb) : ea;
        if (eb != MP_ERR_NONE) { mp_buf_free(&ba); mp_buf_free(&bb); return mp_val_error(eb); }
        if (ba.len + bb.len > MP_MAX_TEXT_LEN) { mp_buf_free(&ba); mp_buf_free(&bb); return mp_val_error(MP_ERR_NUM); }
        if (!mp_buf_push_bytes(&ba, bb.data ? bb.data : "", bb.len)) {
            mp_buf_free(&ba); mp_buf_free(&bb); return mp_val_error(MP_ERR_ERROR);
        }
        mp_buf_free(&bb);
        MpVal out = mp_val_string(ba.data ? ba.data : "", ba.len);
        mp_buf_free(&ba);
        return out;
    }
    if (is_cmp_op(op)) {
        int cmp = 0;
        MpErrCode e = compare_values(a, b, &cmp);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        bool res = false;
        if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) res = (cmp == 0);
        else if (strcmp(op, "!=") == 0 || strcmp(op, "<>") == 0) res = (cmp != 0);
        else if (strcmp(op, "<") == 0) res = (cmp < 0);
        else if (strcmp(op, ">") == 0) res = (cmp > 0);
        else if (strcmp(op, "<=") == 0) res = (cmp <= 0);
        else if (strcmp(op, ">=") == 0) res = (cmp >= 0);
        return mp_val_bool(res);
    }
    double lhs = 0.0, rhs = 0.0;
    MpErrCode ea = to_numeric(a, &lhs);
    if (ea != MP_ERR_NONE) return mp_val_error(ea);
    MpErrCode eb = to_numeric(b, &rhs);
    if (eb != MP_ERR_NONE) return mp_val_error(eb);
    if (op[0] == '/' && rhs == 0.0) return mp_val_error(MP_ERR_DIV0);
    double r = 0.0;
    switch (op[0]) {
        case '+': r = lhs + rhs; break;
        case '-': r = lhs - rhs; break;
        case '*': r = lhs * rhs; break;
        case '/': r = lhs / rhs; break;
        case '^': r = pow(lhs, rhs); break;
        default: return mp_val_error(MP_ERR_ERROR);
    }
    return mp_val_number(r);
}

static bool double_to_int_trunc(double d, int *out) {
    double t = trunc(d);
    if (!isfinite(t) || t < -2147483647.0 || t > 2147483647.0) return false;
    *out = (int)t;
    return true;
}

static MpVal eval_scalar_fn(const char *name, const MpVal *args, size_t argc) {
    /* Logic */
    if (strcmp(name, "NOT") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        bool b = false;
        MpErrCode e = to_truthy(&args[0], &b);
        return e != MP_ERR_NONE ? mp_val_error(e) : mp_val_bool(!b);
    }
    /* Math */
    if (strcmp(name, "ABS") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        return e != MP_ERR_NONE ? mp_val_error(e) : mp_val_number(fabs(x));
    }
    if (strcmp(name, "SQRT") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        if (x < 0.0) return mp_val_error(MP_ERR_NUM);
        return mp_val_number(sqrt(x));
    }
    if (strcmp(name, "POWER") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        double a = 0.0, b = 0.0;
        MpErrCode ea = to_numeric(&args[0], &a); if (ea != MP_ERR_NONE) return mp_val_error(ea);
        MpErrCode eb = to_numeric(&args[1], &b); if (eb != MP_ERR_NONE) return mp_val_error(eb);
        return mp_val_number(pow(a, b));
    }
    if (strcmp(name, "MOD") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        double a = 0.0, b = 0.0;
        MpErrCode ea = to_numeric(&args[0], &a); if (ea != MP_ERR_NONE) return mp_val_error(ea);
        MpErrCode eb = to_numeric(&args[1], &b); if (eb != MP_ERR_NONE) return mp_val_error(eb);
        return decimal_mod(a, b);
    }
    if (strcmp(name, "ROUND") == 0 || strcmp(name, "ROUNDUP") == 0 || strcmp(name, "ROUNDDOWN") == 0) {
        if (argc < 1 || argc > 2) return mp_val_error(MP_ERR_VALUE);
        double val = 0.0, dig_d = 0.0;
        MpErrCode e = to_numeric(&args[0], &val); if (e != MP_ERR_NONE) return mp_val_error(e);
        if (argc == 2) { e = to_numeric(&args[1], &dig_d); if (e != MP_ERR_NONE) return mp_val_error(e); }
        int digits = 0;
        if (!double_to_int_trunc(dig_d, &digits)) return mp_val_error(MP_ERR_NUM);
        int mode = (name[5] == '\0') ? 0 : (name[5] == 'U' ? 1 : 2);
        return decimal_round(mode, val, digits);
    }
    if (strcmp(name, "FLOOR") == 0 || strcmp(name, "CEILING") == 0) {
        if (argc < 1 || argc > 2) return mp_val_error(MP_ERR_VALUE);
        double val = 0.0, step = 1.0;
        MpErrCode e = to_numeric(&args[0], &val); if (e != MP_ERR_NONE) return mp_val_error(e);
        if (argc == 2) { e = to_numeric(&args[1], &step); if (e != MP_ERR_NONE) return mp_val_error(e); step = fabs(step); }
        return decimal_floor_ceil(name[0] == 'F', val, step);
    }
    if (strcmp(name, "INT") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        return e != MP_ERR_NONE ? mp_val_error(e) : mp_val_number(floor(x));
    }
    if (strcmp(name, "EXP") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        return e != MP_ERR_NONE ? mp_val_error(e) : mp_val_number(exp(x));
    }
    if (strcmp(name, "SIGN") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        return e != MP_ERR_NONE ? mp_val_error(e) : mp_val_number(x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0);
    }
    if (strcmp(name, "LN") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        if (x <= 0.0) return mp_val_error(MP_ERR_NUM);
        return mp_val_number(log(x));
    }
    if (strcmp(name, "LOG10") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0; MpErrCode e = to_numeric(&args[0], &x);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        if (x <= 0.0) return mp_val_error(MP_ERR_NUM);
        return mp_val_number(log10(x));
    }
    if (strcmp(name, "LOG") == 0) {
        if (argc < 1 || argc > 2) return mp_val_error(MP_ERR_VALUE);
        double x = 0.0, base = 10.0;
        MpErrCode e = to_numeric(&args[0], &x); if (e != MP_ERR_NONE) return mp_val_error(e);
        if (argc == 2) { e = to_numeric(&args[1], &base); if (e != MP_ERR_NONE) return mp_val_error(e); }
        if (x <= 0.0 || base <= 0.0) return mp_val_error(MP_ERR_NUM);
        if (base == 1.0) return mp_val_error(MP_ERR_DIV0);
        if (base == 10.0) return mp_val_number(log10(x));
        if (base == 2.0) return mp_val_number(log2(x));
        return mp_val_number(mp_snap15(log(x) / log(base)));
    }

    /* Text functions */
    if (strcmp(name, "LEN") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        MpBuf b; mp_buf_init(&b);
        MpErrCode e = to_text_buf(&args[0], &b);
        if (e != MP_ERR_NONE) { mp_buf_free(&b); return mp_val_error(e); }
        size_t pos = 0, cp_len = 0;
        while (pos < b.len) { mp_utf8_next(b.data, b.len, &pos); cp_len++; }
        mp_buf_free(&b);
        return mp_val_number((double)cp_len);
    }
    if (strcmp(name, "LOWER") == 0 || strcmp(name, "UPPER") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        MpBuf in, out; mp_buf_init(&in); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &in);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        bool to_lo = (name[0] == 'L');
        size_t pos = 0;
        while (pos < in.len) {
            uint32_t cp = mp_utf8_next(in.data, in.len, &pos);
            mp_buf_push_u32_utf8(&out, to_lo ? mp_cp_tolower(cp) : mp_cp_toupper(cp));
        }
        mp_buf_free(&in);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "PROPER") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        MpBuf in, out; mp_buf_init(&in); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &in);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        size_t pos = 0;
        bool prev_letter = false;
        while (pos < in.len) {
            uint32_t cp = mp_utf8_next(in.data, in.len, &pos);
            bool is_let = mp_is_letter_cp(cp);
            if (is_let) cp = prev_letter ? mp_cp_tolower(cp) : mp_cp_toupper(cp);
            mp_buf_push_u32_utf8(&out, cp);
            prev_letter = is_let;
        }
        mp_buf_free(&in);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "TRIM") == 0) {
        if (argc != 1) return mp_val_error(MP_ERR_VALUE);
        MpBuf in, out; mp_buf_init(&in); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &in);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        size_t lo = 0, hi = in.len;
        while (lo < hi && isspace((unsigned char)in.data[lo])) lo++;
        while (hi > lo && isspace((unsigned char)in.data[hi - 1])) hi--;
        bool in_space = false;
        for (size_t i = lo; i < hi; i++) {
            if (in.data[i] == ' ') {
                if (!in_space) { mp_buf_push_char(&out, ' '); in_space = true; }
            } else {
                mp_buf_push_char(&out, in.data[i]);
                in_space = false;
            }
        }
        mp_buf_free(&in);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "LEFT") == 0 || strcmp(name, "RIGHT") == 0) {
        if (argc < 1 || argc > 2) return mp_val_error(MP_ERR_VALUE);
        MpBuf in, out; mp_buf_init(&in); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &in);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        double cnt_d = 1.0;
        if (argc == 2) {
            e = to_numeric(&args[1], &cnt_d);
            if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        }
        double tcnt = trunc(cnt_d);
        if (tcnt < 0.0) { mp_buf_free(&in); return mp_val_error(MP_ERR_VALUE); }
        size_t n = 0;
        uint32_t *cps = decode_cps(in.data ? in.data : "", in.len, &n);
        mp_buf_free(&in);
        if (!cps) return mp_val_error(MP_ERR_ERROR);
        size_t count = (tcnt >= (double)n) ? n : (size_t)tcnt;
        size_t start = (name[0] == 'L') ? 0 : (n - count);
        for (size_t i = start; i < start + count; i++) mp_buf_push_u32_utf8(&out, cps[i]);
        free(cps);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "MID") == 0) {
        if (argc != 3) return mp_val_error(MP_ERR_VALUE);
        MpBuf in, out; mp_buf_init(&in); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &in);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        double start_d = 0.0, cnt_d = 0.0;
        e = to_numeric(&args[1], &start_d);
        if (e == MP_ERR_NONE) e = to_numeric(&args[2], &cnt_d);
        if (e != MP_ERR_NONE) { mp_buf_free(&in); return mp_val_error(e); }
        double ts = trunc(start_d), tc = trunc(cnt_d);
        if (ts < 1.0 || tc < 0.0) { mp_buf_free(&in); return mp_val_error(MP_ERR_VALUE); }
        size_t n = 0;
        uint32_t *cps = decode_cps(in.data ? in.data : "", in.len, &n);
        mp_buf_free(&in);
        if (!cps) return mp_val_error(MP_ERR_ERROR);
        size_t s0 = (ts - 1.0 >= (double)n) ? n : (size_t)(ts - 1.0);
        size_t count = (tc >= (double)(n - s0)) ? (n - s0) : (size_t)tc;
        for (size_t i = s0; i < s0 + count; i++) mp_buf_push_u32_utf8(&out, cps[i]);
        free(cps);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "SUBSTITUTE") == 0) {
        if (argc < 3 || argc > 4) return mp_val_error(MP_ERR_VALUE);
        MpBuf text, oldb, newb, out;
        mp_buf_init(&text); mp_buf_init(&oldb); mp_buf_init(&newb); mp_buf_init(&out);
        MpErrCode e = to_text_buf(&args[0], &text);
        if (e == MP_ERR_NONE) e = to_text_buf(&args[1], &oldb);
        if (e == MP_ERR_NONE) e = to_text_buf(&args[2], &newb);
        int instance = 0;
        if (e == MP_ERR_NONE && argc == 4) {
            double inst_d = 0.0;
            e = to_numeric(&args[3], &inst_d);
            if (e == MP_ERR_NONE) {
                double ti = trunc(inst_d);
                if (ti < 1.0) e = MP_ERR_VALUE;
                else instance = (ti > 2147483647.0) ? 2147483647 : (int)ti;
            }
        }
        if (e != MP_ERR_NONE) { mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb); return mp_val_error(e); }
        if (oldb.len == 0) {
            MpVal res = mp_val_string(text.data ? text.data : "", text.len);
            mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb);
            return res;
        }
        const char *ts = text.data ? text.data : "";
        const char *os = oldb.data ? oldb.data : "";
        const char *ns = newb.data ? newb.data : "";
        if (argc == 4) {
            size_t from = 0, match_pos = SIZE_MAX;
            for (int seen = 0; seen < instance; seen++) {
                if (from + oldb.len > text.len) { match_pos = SIZE_MAX; break; }
                const char *hit = NULL;
                for (size_t p = from; p + oldb.len <= text.len; p++) {
                    if (memcmp(ts + p, os, oldb.len) == 0) { hit = ts + p; break; }
                }
                if (!hit) { match_pos = SIZE_MAX; break; }
                match_pos = (size_t)(hit - ts);
                from = match_pos + oldb.len;
            }
            if (match_pos == SIZE_MAX) {
                MpVal res = mp_val_string(ts, text.len);
                mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb);
                return res;
            }
            if (text.len - oldb.len + newb.len > MP_MAX_TEXT_LEN) {
                mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb);
                return mp_val_error(MP_ERR_NUM);
            }
            mp_buf_push_bytes(&out, ts, match_pos);
            mp_buf_push_bytes(&out, ns, newb.len);
            mp_buf_push_bytes(&out, ts + match_pos + oldb.len, text.len - match_pos - oldb.len);
        } else {
            size_t from = 0, total = 0;
            for (;;) {
                size_t match_pos = SIZE_MAX;
                for (size_t p = from; p + oldb.len <= text.len; p++) {
                    if (memcmp(ts + p, os, oldb.len) == 0) { match_pos = p; break; }
                }
                if (match_pos == SIZE_MAX) {
                    if (total + (text.len - from) > MP_MAX_TEXT_LEN) {
                        mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb); mp_buf_free(&out);
                        return mp_val_error(MP_ERR_NUM);
                    }
                    mp_buf_push_bytes(&out, ts + from, text.len - from);
                    break;
                }
                size_t add = (match_pos - from) + newb.len;
                if (total + add > MP_MAX_TEXT_LEN) {
                    mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb); mp_buf_free(&out);
                    return mp_val_error(MP_ERR_NUM);
                }
                total += add;
                mp_buf_push_bytes(&out, ts + from, match_pos - from);
                mp_buf_push_bytes(&out, ns, newb.len);
                from = match_pos + oldb.len;
            }
        }
        mp_buf_free(&text); mp_buf_free(&oldb); mp_buf_free(&newb);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    if (strcmp(name, "FIND") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpBuf needle, hay; mp_buf_init(&needle); mp_buf_init(&hay);
        MpErrCode e = to_text_buf(&args[0], &needle);
        if (e == MP_ERR_NONE) e = to_text_buf(&args[1], &hay);
        double start_d = 1.0;
        if (e == MP_ERR_NONE && argc == 3) e = to_numeric(&args[2], &start_d);
        if (e != MP_ERR_NONE) { mp_buf_free(&needle); mp_buf_free(&hay); return mp_val_error(e); }
        size_t nlen = 0, hlen = 0;
        uint32_t *ncps = decode_cps(needle.data ? needle.data : "", needle.len, &nlen);
        uint32_t *hcps = decode_cps(hay.data ? hay.data : "", hay.len, &hlen);
        mp_buf_free(&needle); mp_buf_free(&hay);
        if (!ncps || !hcps) { free(ncps); free(hcps); return mp_val_error(MP_ERR_ERROR); }
        double ts = trunc(start_d);
        if (ts < 1.0 || ts > (double)(hlen + 1)) { free(ncps); free(hcps); return mp_val_error(MP_ERR_VALUE); }
        size_t s0 = (size_t)(ts - 1.0);
        int64_t found = -1;
        if (nlen == 0) {
            found = (int64_t)s0;
        } else if (nlen <= hlen) {
            for (size_t i = s0; i + nlen <= hlen; i++) {
                if (memcmp(hcps + i, ncps, nlen * sizeof(uint32_t)) == 0) { found = (int64_t)i; break; }
            }
        }
        free(ncps); free(hcps);
        return (found < 0) ? mp_val_error(MP_ERR_VALUE) : mp_val_number((double)(found + 1));
    }
    if (strcmp(name, "SEARCH") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpBuf needle, hay; mp_buf_init(&needle); mp_buf_init(&hay);
        MpErrCode e = to_text_buf(&args[0], &needle);
        if (e == MP_ERR_NONE) e = to_text_buf(&args[1], &hay);
        double start_d = 1.0;
        if (e == MP_ERR_NONE && argc == 3) e = to_numeric(&args[2], &start_d);
        if (e != MP_ERR_NONE) { mp_buf_free(&needle); mp_buf_free(&hay); return mp_val_error(e); }
        /* Count haystack codepoints for start bounds check */
        size_t hpos = 0, hlen = 0;
        while (hpos < hay.len) { mp_utf8_next(hay.data, hay.len, &hpos); hlen++; }
        double ts = trunc(start_d);
        if (ts < 1.0 || ts > (double)(hlen + 1)) {
            mp_buf_free(&needle); mp_buf_free(&hay);
            return mp_val_error(MP_ERR_VALUE);
        }
        WildPattern wp;
        if (!wild_parse(needle.data ? needle.data : "", needle.len, &wp)) {
            mp_buf_free(&needle); mp_buf_free(&hay);
            return mp_val_error(MP_ERR_ERROR);
        }
        bool budget = false;
        int64_t found = wild_search(&wp, hay.data ? hay.data : "", hay.len, (size_t)(ts - 1.0), &budget);
        wild_free(&wp);
        mp_buf_free(&needle); mp_buf_free(&hay);
        if (budget) return mp_val_error(MP_ERR_NUM);
        return (found < 0) ? mp_val_error(MP_ERR_VALUE) : mp_val_number((double)(found + 1));
    }
    if (strcmp(name, "REPT") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        MpBuf text; mp_buf_init(&text);
        MpErrCode e = to_text_buf(&args[0], &text);
        double cnt_d = 0.0;
        if (e == MP_ERR_NONE) e = to_numeric(&args[1], &cnt_d);
        if (e != MP_ERR_NONE) { mp_buf_free(&text); return mp_val_error(e); }
        double tc = trunc(cnt_d);
        if (tc < 0.0) { mp_buf_free(&text); return mp_val_error(MP_ERR_VALUE); }
        if (tc == 0.0 || text.len == 0) { mp_buf_free(&text); return mp_val_cstr(""); }
        /* Pre-allocation cap check BEFORE any allocation or integer cast! */
        if (tc > (double)MP_MAX_TEXT_LEN || ((double)text.len * tc) > (double)MP_MAX_TEXT_LEN) {
            mp_buf_free(&text);
            return mp_val_error(MP_ERR_NUM);
        }
        size_t count = (size_t)tc;
        MpBuf out; mp_buf_init(&out);
        if (!mp_buf_reserve(&out, text.len * count)) {
            mp_buf_free(&text); mp_buf_free(&out);
            return mp_val_error(MP_ERR_ERROR);
        }
        for (size_t i = 0; i < count; i++) mp_buf_push_bytes(&out, text.data, text.len);
        mp_buf_free(&text);
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }
    return mp_val_error(MP_ERR_NAME);
}

static MpVal eval_node(EvalState *st, int idx, int depth);

static MpVal eval_call_node(EvalState *st, const AstNode *n, int depth) {
    const char *name = n->str;
    size_t argc = n->arg_count;

    /* Lazy / special functions */
    if (strcmp(name, "IF") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpVal cond = eval_node(st, n->args[0], depth + 1);
        bool truth = false;
        MpErrCode e = to_truthy(&cond, &truth);
        mp_val_free(&cond);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        MpVal chosen = truth ? eval_node(st, n->args[1], depth + 1)
                             : (argc == 3 ? eval_node(st, n->args[2], depth + 1) : mp_val_bool(false));
        MpErrCode ce = require_scalar(&chosen);
        if (ce != MP_ERR_NONE) { mp_val_free(&chosen); return mp_val_error(ce); }
        return chosen;
    }
    if (strcmp(name, "IFERROR") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        MpVal first = eval_node(st, n->args[0], depth + 1);
        MpErrCode e = require_scalar(&first);
        if (e == MP_ERR_NONE) return first;
        mp_val_free(&first);
        MpVal fb = eval_node(st, n->args[1], depth + 1);
        MpErrCode fe = require_scalar(&fb);
        if (fe != MP_ERR_NONE) { mp_val_free(&fb); return mp_val_error(fe); }
        return fb;
    }
    if (strcmp(name, "IFNA") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        MpVal first = eval_node(st, n->args[0], depth + 1);
        MpErrCode e = require_scalar(&first);
        if (e == MP_ERR_NONE) return first;
        mp_val_free(&first);
        if (e != MP_ERR_NA) return mp_val_error(e);
        MpVal fb = eval_node(st, n->args[1], depth + 1);
        MpErrCode fe = require_scalar(&fb);
        if (fe != MP_ERR_NONE) { mp_val_free(&fb); return mp_val_error(fe); }
        return fb;
    }
    if (strcmp(name, "PI") == 0) {
        if (argc != 0) return mp_val_error(MP_ERR_VALUE);
        return mp_val_number(MP_PI);
    }

    /* Conditional aggregates & lookups */
    if (strcmp(name, "COUNTIF") == 0) {
        if (argc != 2) return mp_val_error(MP_ERR_VALUE);
        MpVal range = resolve_matrix_arg(st, n->args[0]);
        if (range.type != MP_VAL_RANGE) return range;
        MpVal crit_v = eval_node(st, n->args[1], depth + 1);
        MpErrCode ce = require_scalar(&crit_v);
        if (ce != MP_ERR_NONE) { mp_val_free(&range); mp_val_free(&crit_v); return mp_val_error(ce); }
        Criteria crit;
        if (!criteria_build(&crit_v, &crit)) { mp_val_free(&range); mp_val_free(&crit_v); return mp_val_error(MP_ERR_ERROR); }
        mp_val_free(&crit_v);
        size_t total = range.u.range.rows * range.u.range.cols;
        size_t count = 0;
        bool budget = false;
        for (size_t i = 0; i < total; i++) {
            if (criteria_match(&crit, &range.u.range.items[i], &budget)) count++;
            if (budget) break;
        }
        criteria_free(&crit);
        mp_val_free(&range);
        return budget ? mp_val_error(MP_ERR_NUM) : mp_val_number((double)count);
    }
    if (strcmp(name, "SUMIF") == 0 || strcmp(name, "AVERAGEIF") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpVal cr = resolve_matrix_arg(st, n->args[0]);
        if (cr.type != MP_VAL_RANGE) return cr;
        MpVal crit_v = eval_node(st, n->args[1], depth + 1);
        MpErrCode ce = require_scalar(&crit_v);
        if (ce != MP_ERR_NONE) { mp_val_free(&cr); mp_val_free(&crit_v); return mp_val_error(ce); }
        MpVal vr = (argc == 3) ? resolve_matrix_arg(st, n->args[2]) : mp_val_empty();
        if (argc == 3 && vr.type != MP_VAL_RANGE) { mp_val_free(&cr); mp_val_free(&crit_v); return vr; }
        const MpVal *val_rng = (argc == 3) ? &vr : &cr;
        if (val_rng->u.range.rows != cr.u.range.rows || val_rng->u.range.cols != cr.u.range.cols) {
            mp_val_free(&cr); mp_val_free(&crit_v); mp_val_free(&vr);
            return mp_val_error(MP_ERR_VALUE);
        }
        Criteria crit;
        if (!criteria_build(&crit_v, &crit)) {
            mp_val_free(&cr); mp_val_free(&crit_v); mp_val_free(&vr);
            return mp_val_error(MP_ERR_ERROR);
        }
        mp_val_free(&crit_v);
        size_t total = cr.u.range.rows * cr.u.range.cols;
        double sum = 0.0;
        size_t count = 0;
        bool budget = false;
        MpErrCode err = MP_ERR_NONE;
        for (size_t i = 0; i < total; i++) {
            if (!criteria_match(&crit, &cr.u.range.items[i], &budget)) {
                if (budget) { err = MP_ERR_NUM; break; }
                continue;
            }
            const MpVal *vv = &val_rng->u.range.items[i];
            MpErrCode ve = val_error_code(vv);
            if (ve != MP_ERR_NONE) { err = ve; break; }
            if (vv->type == MP_VAL_NUMBER) { sum += vv->u.num; count++; }
        }
        criteria_free(&crit);
        mp_val_free(&cr);
        mp_val_free(&vr);
        if (err != MP_ERR_NONE) return mp_val_error(err);
        if (name[0] == 'A') {
            if (count == 0) return mp_val_error(MP_ERR_DIV0);
            return mp_val_number(sum / (double)count);
        }
        return mp_val_number(sum);
    }
    if (strcmp(name, "MATCH") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpVal lookup = eval_node(st, n->args[0], depth + 1);
        MpErrCode le = require_scalar(&lookup);
        if (le != MP_ERR_NONE) { mp_val_free(&lookup); return mp_val_error(le); }
        MpVal range = resolve_matrix_arg(st, n->args[1]);
        if (range.type != MP_VAL_RANGE) { mp_val_free(&lookup); return range; }
        if (range.u.range.rows > 1 && range.u.range.cols > 1) {
            mp_val_free(&lookup); mp_val_free(&range);
            return mp_val_error(MP_ERR_NA);
        }
        int mode = 1;
        if (argc == 3) {
            MpVal mt = eval_node(st, n->args[2], depth + 1);
            double md = 0.0;
            MpErrCode me = to_numeric(&mt, &md);
            mp_val_free(&mt);
            if (me != MP_ERR_NONE) { mp_val_free(&lookup); mp_val_free(&range); return mp_val_error(me); }
            double tm = trunc(md);
            mode = (tm == 0.0) ? 0 : (tm > 0.0 ? 1 : -1);
        }
        size_t count = range.u.range.rows * range.u.range.cols;
        bool budget = false;
        int64_t found = find_lookup_index(range.u.range.items, count, &lookup, mode, &budget);
        mp_val_free(&lookup);
        mp_val_free(&range);
        if (budget) return mp_val_error(MP_ERR_NUM);
        return (found < 0) ? mp_val_error(MP_ERR_NA) : mp_val_number((double)(found + 1));
    }
    if (strcmp(name, "INDEX") == 0) {
        if (argc < 2 || argc > 3) return mp_val_error(MP_ERR_VALUE);
        MpVal range = resolve_matrix_arg(st, n->args[0]);
        if (range.type != MP_VAL_RANGE) return range;
        MpVal rv = eval_node(st, n->args[1], depth + 1);
        double rd = 0.0;
        MpErrCode re = to_numeric(&rv, &rd);
        mp_val_free(&rv);
        if (re != MP_ERR_NONE) { mp_val_free(&range); return mp_val_error(re); }
        int rnum = 0;
        if (!double_to_int_trunc(rd, &rnum)) { mp_val_free(&range); return mp_val_error(MP_ERR_REF); }

        size_t rows = range.u.range.rows, cols = range.u.range.cols;
        MpVal picked = mp_val_empty();
        if (argc == 2) {
            if (cols == 1) {
                if (rnum < 1 || (size_t)rnum > rows) { mp_val_free(&range); return mp_val_error(MP_ERR_REF); }
                picked = mp_val_clone(&range.u.range.items[(size_t)(rnum - 1)]);
            } else if (rows == 1) {
                if (rnum < 1 || (size_t)rnum > cols) { mp_val_free(&range); return mp_val_error(MP_ERR_REF); }
                picked = mp_val_clone(&range.u.range.items[(size_t)(rnum - 1)]);
            } else {
                mp_val_free(&range);
                return mp_val_error(MP_ERR_VALUE);
            }
        } else {
            MpVal cv = eval_node(st, n->args[2], depth + 1);
            double cd = 0.0;
            MpErrCode ce = to_numeric(&cv, &cd);
            mp_val_free(&cv);
            if (ce != MP_ERR_NONE) { mp_val_free(&range); return mp_val_error(ce); }
            int cnum = 0;
            if (!double_to_int_trunc(cd, &cnum) || rnum < 1 || (size_t)rnum > rows ||
                cnum < 1 || (size_t)cnum > cols) {
                mp_val_free(&range);
                return mp_val_error(MP_ERR_REF);
            }
            picked = mp_val_clone(&range.u.range.items[(size_t)(rnum - 1) * cols + (size_t)(cnum - 1)]);
        }
        mp_val_free(&range);
        MpErrCode pe = val_error_code(&picked);
        if (pe != MP_ERR_NONE) { mp_val_free(&picked); return mp_val_error(pe); }
        return picked;
    }
    if (strcmp(name, "VLOOKUP") == 0) {
        if (argc < 3 || argc > 4) return mp_val_error(MP_ERR_VALUE);
        MpVal lookup = eval_node(st, n->args[0], depth + 1);
        MpErrCode le = require_scalar(&lookup);
        if (le != MP_ERR_NONE) { mp_val_free(&lookup); return mp_val_error(le); }
        MpVal table = resolve_matrix_arg(st, n->args[1]);
        if (table.type != MP_VAL_RANGE) { mp_val_free(&lookup); return table; }
        MpVal cv = eval_node(st, n->args[2], depth + 1);
        double cd = 0.0;
        MpErrCode ce = to_numeric(&cv, &cd);
        mp_val_free(&cv);
        if (ce != MP_ERR_NONE) { mp_val_free(&lookup); mp_val_free(&table); return mp_val_error(ce); }
        bool approx = true;
        if (argc == 4) {
            MpVal av = eval_node(st, n->args[3], depth + 1);
            MpErrCode ae = to_truthy(&av, &approx);
            mp_val_free(&av);
            if (ae != MP_ERR_NONE) { mp_val_free(&lookup); mp_val_free(&table); return mp_val_error(ae); }
        }
        int col_idx = 0;
        if (!double_to_int_trunc(cd, &col_idx) || col_idx < 1) {
            mp_val_free(&lookup); mp_val_free(&table);
            return mp_val_error(MP_ERR_VALUE);
        }
        size_t rows = table.u.range.rows, cols = table.u.range.cols;
        if ((size_t)col_idx > cols) {
            mp_val_free(&lookup); mp_val_free(&table);
            return mp_val_error(MP_ERR_REF);
        }
        MpVal *first_col = (MpVal *)malloc((rows ? rows : 1) * sizeof(MpVal));
        if (!first_col) { mp_val_free(&lookup); mp_val_free(&table); return mp_val_error(MP_ERR_ERROR); }
        for (size_t r = 0; r < rows; r++) first_col[r] = table.u.range.items[r * cols];
        bool budget = false;
        int64_t row_idx = find_lookup_index(first_col, rows, &lookup, approx ? 1 : 0, &budget);
        free(first_col);
        mp_val_free(&lookup);
        if (budget) { mp_val_free(&table); return mp_val_error(MP_ERR_NUM); }
        if (row_idx < 0) { mp_val_free(&table); return mp_val_error(MP_ERR_NA); }
        MpVal picked = mp_val_clone(&table.u.range.items[(size_t)row_idx * cols + (size_t)(col_idx - 1)]);
        mp_val_free(&table);
        MpErrCode pe = val_error_code(&picked);
        if (pe != MP_ERR_NONE) { mp_val_free(&picked); return mp_val_error(pe); }
        return picked;
    }
    if (strcmp(name, "TEXTJOIN") == 0) {
        if (argc < 3 || argc > 255) return mp_val_error(MP_ERR_VALUE);
        MpVal dv = eval_node(st, n->args[0], depth + 1);
        MpBuf delim; mp_buf_init(&delim);
        MpErrCode de = to_text_buf(&dv, &delim);
        mp_val_free(&dv);
        if (de != MP_ERR_NONE) { mp_buf_free(&delim); return mp_val_error(de); }

        MpVal iv = eval_node(st, n->args[1], depth + 1);
        bool ignore_empty = false;
        MpErrCode ie = to_truthy(&iv, &ignore_empty);
        mp_val_free(&iv);
        if (ie != MP_ERR_NONE) { mp_buf_free(&delim); return mp_val_error(ie); }

        ValList vl = {0};
        for (size_t i = 2; i < argc; i++) {
            MpVal v = eval_node(st, n->args[i], depth + 1);
            if (!vallist_push_move(&vl, v)) { mp_buf_free(&delim); vallist_free(&vl); return mp_val_error(MP_ERR_ERROR); }
        }
        MpBuf out, part;
        mp_buf_init(&out); mp_buf_init(&part);
        size_t parts_added = 0;
        MpErrCode err = MP_ERR_NONE;
        for (size_t i = 0; i < vl.count; i++) {
            MpErrCode ve = val_error_code(&vl.items[i]);
            if (ve != MP_ERR_NONE) { err = ve; break; }
            mp_buf_clear(&part);
            mp_val_format(&vl.items[i], &part);
            if (ignore_empty && part.len == 0) continue;
            size_t add = part.len + (parts_added > 0 ? delim.len : 0);
            if (out.len + add > MP_MAX_TEXT_LEN) { err = MP_ERR_NUM; break; }
            if (parts_added > 0) mp_buf_push_bytes(&out, delim.data ? delim.data : "", delim.len);
            mp_buf_push_bytes(&out, part.data ? part.data : "", part.len);
            parts_added++;
        }
        mp_buf_free(&delim);
        mp_buf_free(&part);
        vallist_free(&vl);
        if (err != MP_ERR_NONE) { mp_buf_free(&out); return mp_val_error(err); }
        MpVal res = mp_val_string(out.data ? out.data : "", out.len);
        mp_buf_free(&out);
        return res;
    }

    /* Aggregate functions (flatten ranges) */
    if (is_aggregate_fn(name)) {
        if ((strcmp(name, "MEDIAN") == 0 || strcmp(name, "PRODUCT") == 0 ||
             strcmp(name, "AND") == 0 || strcmp(name, "OR") == 0) &&
            (argc < 1 || argc > 255)) {
            return mp_val_error(MP_ERR_VALUE);
        }
        ValList vl = {0};
        for (size_t i = 0; i < argc; i++) {
            MpVal v = eval_node(st, n->args[i], depth + 1);
            if (!vallist_push_move(&vl, v)) { vallist_free(&vl); return mp_val_error(MP_ERR_ERROR); }
        }
        for (size_t i = 0; i < vl.count; i++) {
            MpErrCode e = val_error_code(&vl.items[i]);
            if (e != MP_ERR_NONE) { vallist_free(&vl); return mp_val_error(e); }
        }
        MpVal res = mp_val_empty();
        if (strcmp(name, "SUM") == 0) {
            double s = 0.0;
            for (size_t i = 0; i < vl.count; i++) if (vl.items[i].type == MP_VAL_NUMBER) s += vl.items[i].u.num;
            res = mp_val_number(s);
        } else if (strcmp(name, "COUNT") == 0) {
            size_t c = 0;
            for (size_t i = 0; i < vl.count; i++) if (vl.items[i].type == MP_VAL_NUMBER) c++;
            res = mp_val_number((double)c);
        } else if (strcmp(name, "COUNTA") == 0) {
            size_t c = 0;
            for (size_t i = 0; i < vl.count; i++) {
                if (vl.items[i].type != MP_VAL_EMPTY &&
                    !(vl.items[i].type == MP_VAL_STRING && vl.items[i].u.str.len == 0)) c++;
            }
            res = mp_val_number((double)c);
        } else if (strcmp(name, "AVERAGE") == 0) {
            double s = 0.0; size_t c = 0;
            for (size_t i = 0; i < vl.count; i++) if (vl.items[i].type == MP_VAL_NUMBER) { s += vl.items[i].u.num; c++; }
            res = (c == 0) ? mp_val_error(MP_ERR_DIV0) : mp_val_number(s / (double)c);
        } else if (strcmp(name, "MIN") == 0 || strcmp(name, "MAX") == 0) {
            bool any = false, is_min = (name[1] == 'I');
            double best = 0.0;
            for (size_t i = 0; i < vl.count; i++) {
                if (vl.items[i].type == MP_VAL_NUMBER) {
                    double v = vl.items[i].u.num;
                    if (!any) { best = v; any = true; }
                    else if (is_min ? (v < best) : (v > best)) best = v;
                }
            }
            res = mp_val_number(any ? best : 0.0);
        } else if (strcmp(name, "MEDIAN") == 0) {
            double *nums = (double *)malloc((vl.count ? vl.count : 1) * sizeof(double));
            if (!nums) { vallist_free(&vl); return mp_val_error(MP_ERR_ERROR); }
            size_t c = 0;
            for (size_t i = 0; i < vl.count; i++) if (vl.items[i].type == MP_VAL_NUMBER) nums[c++] = vl.items[i].u.num;
            if (c == 0) res = mp_val_error(MP_ERR_NUM);
            else {
                qsort(nums, c, sizeof(double), cmp_double_asc);
                size_t mid = c / 2;
                res = mp_val_number((c % 2 == 1) ? nums[mid] : ((nums[mid - 1] + nums[mid]) / 2.0));
            }
            free(nums);
        } else if (strcmp(name, "PRODUCT") == 0) {
            double prod = 1.0; size_t c = 0;
            bool overflow = false;
            for (size_t i = 0; i < vl.count; i++) {
                if (vl.items[i].type == MP_VAL_NUMBER) {
                    prod *= vl.items[i].u.num;
                    c++;
                    if (!isfinite(prod)) { overflow = true; break; }
                }
            }
            res = overflow ? mp_val_error(MP_ERR_NUM) : mp_val_number(c ? prod : 0.0);
        } else if (strcmp(name, "AND") == 0 || strcmp(name, "OR") == 0) {
            bool is_and = (name[0] == 'A');
            bool acc = is_and ? true : false;
            MpErrCode err = MP_ERR_NONE;
            for (size_t i = 0; i < vl.count; i++) {
                bool tv = false;
                err = to_truthy(&vl.items[i], &tv);
                if (err != MP_ERR_NONE) break;
                if (is_and && !tv) { acc = false; break; }
                if (!is_and && tv) { acc = true; break; }
            }
            res = (err != MP_ERR_NONE) ? mp_val_error(err) : mp_val_bool(acc);
        } else { /* CONCAT / CONCATENATE */
            MpBuf out, part;
            mp_buf_init(&out); mp_buf_init(&part);
            MpErrCode err = MP_ERR_NONE;
            for (size_t i = 0; i < vl.count; i++) {
                mp_buf_clear(&part);
                mp_val_format(&vl.items[i], &part);
                if (out.len + part.len > MP_MAX_TEXT_LEN) { err = MP_ERR_NUM; break; }
                mp_buf_push_bytes(&out, part.data ? part.data : "", part.len);
            }
            mp_buf_free(&part);
            if (err != MP_ERR_NONE) { mp_buf_free(&out); res = mp_val_error(err); }
            else { res = mp_val_string(out.data ? out.data : "", out.len); mp_buf_free(&out); }
        }
        vallist_free(&vl);
        return res;
    }

    /* Scalar functions: evaluate all args & reject any range arg with #VALUE! */
    MpVal *sargs = NULL;
    if (argc > 0) {
        sargs = (MpVal *)calloc(argc, sizeof(MpVal));
        if (!sargs) return mp_val_error(MP_ERR_ERROR);
        for (size_t i = 0; i < argc; i++) {
            sargs[i] = eval_node(st, n->args[i], depth + 1);
            MpErrCode e = require_scalar(&sargs[i]);
            if (e != MP_ERR_NONE) {
                for (size_t j = 0; j <= i; j++) mp_val_free(&sargs[j]);
                free(sargs);
                return mp_val_error(e);
            }
        }
    }
    MpVal res = eval_scalar_fn(name, sargs, argc);
    for (size_t i = 0; i < argc; i++) mp_val_free(&sargs[i]);
    free(sargs);
    return res;
}

static MpVal eval_node(EvalState *st, int idx, int depth) {
    if (++st->steps > MP_MAX_NODES || depth > MP_MAX_DEPTH) return mp_val_error(MP_ERR_NUM);
    const AstNode *n = &st->arena->nodes[idx];

    switch (n->type) {
        case NODE_NUMBER: return mp_val_number(n->num);
        case NODE_STRING: return mp_val_string(n->str, n->str_len);
        case NODE_BOOL:   return mp_val_bool(n->b);
        case NODE_ERROR:  return mp_val_error(n->err);
        case NODE_CALL:   return eval_call_node(st, n, depth);
        case NODE_RANGE:
            if (!st->ctx || !st->ctx->resolve_range) return mp_val_error(MP_ERR_REF);
            if (n->sheet && n->end_sheet && mp_ascii_casecmp(n->sheet, n->end_sheet) != 0) {
                return mp_val_error(MP_ERR_REF);
            }
            return st->ctx->resolve_range(st->ctx->user, n->str, n->end_ref, n->sheet ? n->sheet : n->end_sheet);
        default:
            break;
    }

    MpVal a = mp_val_empty();
    if (n->type == NODE_VAR) {
        if (!st->ctx || !st->ctx->resolve_var) return mp_val_error(MP_ERR_NAME);
        if (!st->ctx->resolve_var(st->ctx->user, n->str, &a)) return mp_val_error(MP_ERR_NAME);
        MpErrCode e = val_error_code(&a);
        if (e != MP_ERR_NONE) { mp_val_free(&a); return mp_val_error(e); }
        return a;
    }
    if (n->type == NODE_REF) {
        if (st->ctx && st->ctx->resolve_ref) {
            a = st->ctx->resolve_ref(st->ctx->user, n->str, n->sheet);
            MpErrCode e = val_error_code(&a);
            if (e != MP_ERR_NONE) { mp_val_free(&a); return mp_val_error(e); }
            return a;
        }
        if (!n->sheet && strchr(n->str, '$') == NULL && st->ctx && st->ctx->resolve_var) {
            if (st->ctx->resolve_var(st->ctx->user, n->str, &a)) {
                MpErrCode e = val_error_code(&a);
                if (e != MP_ERR_NONE) { mp_val_free(&a); return mp_val_error(e); }
                return a;
            }
            return mp_val_error(MP_ERR_NAME);
        }
        return mp_val_error(MP_ERR_REF);
    }
    if (n->type == NODE_PERCENT || n->type == NODE_UNARY) {
        a = eval_node(st, n->left, depth + 1);
        double d = 0.0;
        MpErrCode e = to_numeric(&a, &d);
        mp_val_free(&a);
        if (e != MP_ERR_NONE) return mp_val_error(e);
        if (n->type == NODE_PERCENT) return mp_val_number(d / 100.0);
        return mp_val_number((n->op[0] == '-') ? -d : d);
    }
    if (n->type == NODE_BINARY) {
        a = eval_node(st, n->left, depth + 1);
        MpErrCode ea = val_error_code(&a);
        if (ea != MP_ERR_NONE) { mp_val_free(&a); return mp_val_error(ea); }
        MpVal b = eval_node(st, n->right, depth + 1);
        MpErrCode eb = val_error_code(&b);
        if (eb != MP_ERR_NONE) { mp_val_free(&a); mp_val_free(&b); return mp_val_error(eb); }
        MpVal r = eval_binary(n->op, &a, &b);
        mp_val_free(&a);
        mp_val_free(&b);
        return r;
    }
    return mp_val_error(MP_ERR_ERROR);
}

/* ============================================================================
 * Public Expression Entrypoint (mp_eval_expr)
 * ============================================================================ */

static bool prepare_ast(const char *input, size_t len, TokenList *tl, AstArena *arena,
                        int *out_root, MpVal *out_fast_val) {
    /* Normalize math symbols (×, ⋅ -> *, ÷ -> /, − -> -) and trim whitespace */
    MpBuf norm;
    mp_buf_init(&norm);
    size_t pos = 0;
    while (pos < len) {
        uint32_t cp = mp_utf8_next(input, len, &pos);
        if (cp == 0x00D7 || cp == 0x22C5) mp_buf_push_char(&norm, '*');
        else if (cp == 0x00F7) mp_buf_push_char(&norm, '/');
        else if (cp == 0x2212) mp_buf_push_char(&norm, '-');
        else mp_buf_push_u32_utf8(&norm, cp);
    }
    if (norm.oom) { mp_buf_free(&norm); *out_fast_val = mp_val_error(MP_ERR_ERROR); return false; }

    const char *s = norm.data ? norm.data : "";
    size_t slen = norm.len;
    size_t lo = 0, hi = slen;
    while (lo < hi && isspace((unsigned char)s[lo])) lo++;
    while (hi > lo && isspace((unsigned char)s[hi - 1])) hi--;

    bool is_formula = (lo < hi && s[lo] == '=');
    if (is_formula) {
        lo++;
        while (lo < hi && isspace((unsigned char)s[lo])) lo++;
    }
    if (lo >= hi) { mp_buf_free(&norm); *out_fast_val = mp_val_error(MP_ERR_VALUE); return false; }
    size_t expr_len = hi - lo;
    if (expr_len > MP_MAX_EXPR_LEN) { mp_buf_free(&norm); *out_fast_val = mp_val_error(MP_ERR_NUM); return false; }

    /* Non-formula plain numeric literal fast path (handles accounting ($5) -> -5) */
    if (!is_formula) {
        double lit = 0.0;
        if (mp_parse_number_literal(s + lo, expr_len, &lit)) {
            mp_buf_free(&norm);
            *out_fast_val = mp_val_number(lit);
            return false;
        }
    }

    MpErrCode err = MP_ERR_NONE;
    if (!lex_formula(s + lo, expr_len, tl, &err)) {
        mp_buf_free(&norm);
        *out_fast_val = mp_val_error(err);
        return false;
    }
    mp_buf_free(&norm);

    Parser parser = { tl, 0, 0, arena, MP_ERR_NONE };
    int root = parse_comparison(&parser);
    if (root < 0) {
        MpErrCode pe = parser.err ? parser.err : MP_ERR_VALUE;
        arena_free(arena);
        tok_list_free(tl);
        *out_fast_val = mp_val_error(pe);
        return false;
    }
    if (p_peek(&parser)->type != TOK_END) {
        arena_free(arena);
        tok_list_free(tl);
        *out_fast_val = mp_val_error(MP_ERR_VALUE);
        return false;
    }
    *out_root = root;
    return true;
}

MpVal mp_eval_expr(const char *input, size_t len, const MpEvalCtx *ctx) {
    if (!input) return mp_val_error(MP_ERR_VALUE);
    TokenList tl;
    memset(&tl, 0, sizeof(tl));
    AstArena arena;
    memset(&arena, 0, sizeof(arena));
    int root = -1;
    MpVal res = mp_val_empty();
    if (!prepare_ast(input, len, &tl, &arena, &root, &res)) return res;

    EvalState st = { &arena, ctx, 0 };
    res = eval_node(&st, root, 0);
    arena_free(&arena);
    tok_list_free(&tl);
    return res;
}

/* ============================================================================
 * Transient Calculator Session: Variables, History Ring, 7-Category Units
 * ============================================================================ */

typedef enum {
    UNIT_LENGTH = 0,
    UNIT_MASS,
    UNIT_TEMP,
    UNIT_DATA,
    UNIT_TIME,
    UNIT_AREA,
    UNIT_VOLUME
} UnitCategory;

typedef struct {
    const char  *alias;
    const char  *canonical;
    UnitCategory category;
    double       factor;
} UnitEntry;

static const UnitEntry UNIT_TABLE[] = {
    /* Length (base: m) */
    { "mm",          "mm",   UNIT_LENGTH, 0.001 },
    { "millimeter",  "mm",   UNIT_LENGTH, 0.001 },
    { "millimeters", "mm",   UNIT_LENGTH, 0.001 },
    { "millimetre",  "mm",   UNIT_LENGTH, 0.001 },
    { "millimetres", "mm",   UNIT_LENGTH, 0.001 },
    { "cm",          "cm",   UNIT_LENGTH, 0.01 },
    { "centimeter",  "cm",   UNIT_LENGTH, 0.01 },
    { "centimeters", "cm",   UNIT_LENGTH, 0.01 },
    { "centimetre",  "cm",   UNIT_LENGTH, 0.01 },
    { "centimetres", "cm",   UNIT_LENGTH, 0.01 },
    { "m",           "m",    UNIT_LENGTH, 1.0 },
    { "meter",       "m",    UNIT_LENGTH, 1.0 },
    { "meters",      "m",    UNIT_LENGTH, 1.0 },
    { "metre",       "m",    UNIT_LENGTH, 1.0 },
    { "metres",      "m",    UNIT_LENGTH, 1.0 },
    { "km",          "km",   UNIT_LENGTH, 1000.0 },
    { "kilometer",   "km",   UNIT_LENGTH, 1000.0 },
    { "kilometers",  "km",   UNIT_LENGTH, 1000.0 },
    { "kilometre",   "km",   UNIT_LENGTH, 1000.0 },
    { "kilometres",  "km",   UNIT_LENGTH, 1000.0 },
    { "in",          "in",   UNIT_LENGTH, 0.0254 },
    { "inch",        "in",   UNIT_LENGTH, 0.0254 },
    { "inches",      "in",   UNIT_LENGTH, 0.0254 },
    { "ft",          "ft",   UNIT_LENGTH, 0.3048 },
    { "foot",        "ft",   UNIT_LENGTH, 0.3048 },
    { "feet",        "ft",   UNIT_LENGTH, 0.3048 },
    { "yd",          "yd",   UNIT_LENGTH, 0.9144 },
    { "yard",        "yd",   UNIT_LENGTH, 0.9144 },
    { "yards",       "yd",   UNIT_LENGTH, 0.9144 },
    { "mi",          "mi",   UNIT_LENGTH, 1609.344 },
    { "mile",        "mi",   UNIT_LENGTH, 1609.344 },
    { "miles",       "mi",   UNIT_LENGTH, 1609.344 },
    /* Mass (base: g) */
    { "mg",          "mg",   UNIT_MASS, 0.001 },
    { "milligram",   "mg",   UNIT_MASS, 0.001 },
    { "milligrams",  "mg",   UNIT_MASS, 0.001 },
    { "g",           "g",    UNIT_MASS, 1.0 },
    { "gram",        "g",    UNIT_MASS, 1.0 },
    { "grams",       "g",    UNIT_MASS, 1.0 },
    { "kg",          "kg",   UNIT_MASS, 1000.0 },
    { "kilogram",    "kg",   UNIT_MASS, 1000.0 },
    { "kilograms",   "kg",   UNIT_MASS, 1000.0 },
    { "oz",          "oz",   UNIT_MASS, 28.349523125 },
    { "ounce",       "oz",   UNIT_MASS, 28.349523125 },
    { "ounces",      "oz",   UNIT_MASS, 28.349523125 },
    { "lb",          "lb",   UNIT_MASS, 453.59237 },
    { "lbs",         "lb",   UNIT_MASS, 453.59237 },
    { "pound",       "lb",   UNIT_MASS, 453.59237 },
    { "pounds",      "lb",   UNIT_MASS, 453.59237 },
    { "ton",         "ton",  UNIT_MASS, 907184.74 },
    { "tons",        "ton",  UNIT_MASS, 907184.74 },
    /* Temperature (affine via Celsius) */
    { "c",           "c",    UNIT_TEMP, 1.0 },
    { "\xC2\xB0" "c","c",    UNIT_TEMP, 1.0 },
    { "celsius",     "c",    UNIT_TEMP, 1.0 },
    { "degc",        "c",    UNIT_TEMP, 1.0 },
    { "f",           "f",    UNIT_TEMP, 1.0 },
    { "\xC2\xB0" "f","f",    UNIT_TEMP, 1.0 },
    { "fahrenheit",  "f",    UNIT_TEMP, 1.0 },
    { "degf",        "f",    UNIT_TEMP, 1.0 },
    { "k",           "k",    UNIT_TEMP, 1.0 },
    { "kelvin",      "k",    UNIT_TEMP, 1.0 },
    /* Data (SI 1000 vs binary 1024) */
    { "b",           "b",    UNIT_DATA, 1.0 },
    { "byte",        "b",    UNIT_DATA, 1.0 },
    { "bytes",       "b",    UNIT_DATA, 1.0 },
    { "kb",          "kb",   UNIT_DATA, 1e3 },
    { "mb",          "mb",   UNIT_DATA, 1e6 },
    { "gb",          "gb",   UNIT_DATA, 1e9 },
    { "tb",          "tb",   UNIT_DATA, 1e12 },
    { "kib",         "kib",  UNIT_DATA, 1024.0 },
    { "mib",         "mib",  UNIT_DATA, 1048576.0 },
    { "gib",         "gib",  UNIT_DATA, 1073741824.0 },
    { "tib",         "tib",  UNIT_DATA, 1099511627776.0 },
    /* Time (base: s) */
    { "ms",          "ms",   UNIT_TIME, 0.001 },
    { "millisecond", "ms",   UNIT_TIME, 0.001 },
    { "milliseconds","ms",   UNIT_TIME, 0.001 },
    { "s",           "s",    UNIT_TIME, 1.0 },
    { "sec",         "s",    UNIT_TIME, 1.0 },
    { "secs",        "s",    UNIT_TIME, 1.0 },
    { "second",      "s",    UNIT_TIME, 1.0 },
    { "seconds",     "s",    UNIT_TIME, 1.0 },
    { "min",         "min",  UNIT_TIME, 60.0 },
    { "mins",        "min",  UNIT_TIME, 60.0 },
    { "minute",      "min",  UNIT_TIME, 60.0 },
    { "minutes",     "min",  UNIT_TIME, 60.0 },
    { "hr",          "hr",   UNIT_TIME, 3600.0 },
    { "hrs",         "hr",   UNIT_TIME, 3600.0 },
    { "h",           "hr",   UNIT_TIME, 3600.0 },
    { "hour",        "hr",   UNIT_TIME, 3600.0 },
    { "hours",       "hr",   UNIT_TIME, 3600.0 },
    { "day",         "day",  UNIT_TIME, 86400.0 },
    { "days",        "day",  UNIT_TIME, 86400.0 },
    { "d",           "day",  UNIT_TIME, 86400.0 },
    /* Area (base: sqm) */
    { "sqm",         "sqm",  UNIT_AREA, 1.0 },
    { "m2",          "sqm",  UNIT_AREA, 1.0 },
    { "m\xC2\xB2",   "sqm",  UNIT_AREA, 1.0 },
    { "sqft",        "sqft", UNIT_AREA, 0.09290304 },
    { "ft2",         "sqft", UNIT_AREA, 0.09290304 },
    { "ft\xC2\xB2",  "sqft", UNIT_AREA, 0.09290304 },
    { "acre",        "acre", UNIT_AREA, 4046.8564224 },
    { "acres",       "acre", UNIT_AREA, 4046.8564224 },
    { "ha",          "ha",   UNIT_AREA, 10000.0 },
    { "hectare",     "ha",   UNIT_AREA, 10000.0 },
    { "hectares",    "ha",   UNIT_AREA, 10000.0 },
    /* Volume (base: ml, US liquid customary) */
    { "ml",          "ml",   UNIT_VOLUME, 1.0 },
    { "milliliter",  "ml",   UNIT_VOLUME, 1.0 },
    { "milliliters", "ml",   UNIT_VOLUME, 1.0 },
    { "millilitre",  "ml",   UNIT_VOLUME, 1.0 },
    { "millilitres", "ml",   UNIT_VOLUME, 1.0 },
    { "l",           "l",    UNIT_VOLUME, 1000.0 },
    { "liter",       "l",    UNIT_VOLUME, 1000.0 },
    { "liters",      "l",    UNIT_VOLUME, 1000.0 },
    { "litre",       "l",    UNIT_VOLUME, 1000.0 },
    { "litres",      "l",    UNIT_VOLUME, 1000.0 },
    { "tsp",         "tsp",  UNIT_VOLUME, 4.92892159375 },
    { "teaspoon",    "tsp",  UNIT_VOLUME, 4.92892159375 },
    { "teaspoons",   "tsp",  UNIT_VOLUME, 4.92892159375 },
    { "tbsp",        "tbsp", UNIT_VOLUME, 14.78676478125 },
    { "tablespoon",  "tbsp", UNIT_VOLUME, 14.78676478125 },
    { "tablespoons", "tbsp", UNIT_VOLUME, 14.78676478125 },
    { "floz",        "floz", UNIT_VOLUME, 29.5735295625 },
    { "cup",         "cup",  UNIT_VOLUME, 236.5882365 },
    { "cups",        "cup",  UNIT_VOLUME, 236.5882365 },
    { "pt",          "pt",   UNIT_VOLUME, 473.176473 },
    { "pint",        "pt",   UNIT_VOLUME, 473.176473 },
    { "pints",       "pt",   UNIT_VOLUME, 473.176473 },
    { "qt",          "qt",   UNIT_VOLUME, 946.352946 },
    { "quart",       "qt",   UNIT_VOLUME, 946.352946 },
    { "quarts",      "qt",   UNIT_VOLUME, 946.352946 },
    { "gal",         "gal",  UNIT_VOLUME, 3785.411784 },
    { "gallon",      "gal",  UNIT_VOLUME, 3785.411784 },
    { "gallons",     "gal",  UNIT_VOLUME, 3785.411784 }
};

static const UnitEntry *find_unit(const char *s, size_t len) {
    char low[32];
    if (len == 0 || len >= sizeof(low)) return NULL;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        low[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
    }
    low[len] = '\0';
    for (size_t i = 0; i < sizeof(UNIT_TABLE)/sizeof(UNIT_TABLE[0]); i++) {
        if (strcmp(UNIT_TABLE[i].alias, low) == 0) return &UNIT_TABLE[i];
    }
    return NULL;
}

static bool convert_unit(double value, const UnitEntry *from, const UnitEntry *to, double *out) {
    double r = 0.0;
    if (strcmp(from->canonical, to->canonical) == 0) {
        r = mp_snap15(value);
    } else if (from->category == UNIT_TEMP) {
        double c = (from->canonical[0] == 'c') ? value
                 : (from->canonical[0] == 'f') ? ((value - 32.0) * 5.0 / 9.0)
                 : (value - 273.15);
        if (from->canonical[0] == 'k' && fabs(c) < 1e-12 && fabs(value) > 1.0) c = 0.0;
        r = (to->canonical[0] == 'c') ? c
          : (to->canonical[0] == 'f') ? (c * 9.0 / 5.0 + 32.0)
          : (c + 273.15);
        if (to->canonical[0] == 'k' && fabs(r) < 1e-12 && fabs(c) > 1.0) r = 0.0;
        r = mp_snap15(r);
    } else {
        r = mp_snap15((value * from->factor) / to->factor);
    }
    if (!isfinite(r)) return false;
    *out = (r == 0.0) ? 0.0 : r;
    return true;
}

static bool is_unit_tail_char(const char *s, size_t len, size_t *pos_out) {
    size_t i = *pos_out;
    if (i >= len) return false;
    char c = s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
        *pos_out = i + 1;
        return true;
    }
    /* UTF-8 '²' = C2 B2 */
    if (i + 1 < len && (unsigned char)s[i] == 0xC2 && (unsigned char)s[i + 1] == 0xB2) {
        *pos_out = i + 2;
        return true;
    }
    return false;
}

static bool is_valid_unit_token(const char *s, size_t len) {
    size_t i = 0;
    if (i + 1 < len && (unsigned char)s[i] == 0xC2 && (unsigned char)s[i + 1] == 0xB0) i += 2; /* optional '°' */
    if (i >= len || !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) return false;
    i++;
    while (i < len) {
        if (!is_unit_tail_char(s, len, &i)) return false;
    }
    return true;
}

/* Matches ^([\s\S]+?)(?:\s+|(?<=[\d)])(?=[°A-Za-z]))(°?[A-Za-z][A-Za-z0-9²]*)\s+(?:to|in)\s+(°?[A-Za-z][A-Za-z0-9²]*)$ */
static bool parse_unit_conversion(const char *body, size_t len,
                                  MpSlice *out_lhs, const UnitEntry **out_from, const UnitEntry **out_to) {
    /* Extract trailing to_unit token */
    size_t p = len;
    while (p > 0 && !isspace((unsigned char)body[p - 1])) p--;
    if (p == 0 || p == len) return false;
    const char *to_tok = body + p;
    size_t to_len = len - p;
    if (!is_valid_unit_token(to_tok, to_len)) return false;
    const UnitEntry *to_def = find_unit(to_tok, to_len);
    if (!to_def) return false;

    /* Skip whitespace before to_unit */
    size_t ws2_end = p;
    while (p > 0 && isspace((unsigned char)body[p - 1])) p--;
    if (p == ws2_end || p < 2) return false;

    /* Match keyword "to" or "in" */
    size_t kw_end = p;
    while (p > 0 && !isspace((unsigned char)body[p - 1])) p--;
    size_t kw_len = kw_end - p;
    if (kw_len != 2 || (mp_ascii_ncasecmp(body + p, "to", 2) != 0 && mp_ascii_ncasecmp(body + p, "in", 2) != 0)) {
        return false;
    }

    /* Skip whitespace before keyword */
    size_t ws1_end = p;
    while (p > 0 && isspace((unsigned char)body[p - 1])) p--;
    if (p == ws1_end || p == 0) return false;

    /* Now scan backwards from p to find from_unit (may be attached directly after digit or ')') */
    size_t from_end = p;
    size_t from_start = from_end;
    while (from_start > 0 && !isspace((unsigned char)body[from_start - 1])) from_start--;

    /* Try full whitespace-delimited token first */
    const UnitEntry *from_def = NULL;
    size_t split = from_start;
    if (from_start > 0 && is_valid_unit_token(body + from_start, from_end - from_start)) {
        from_def = find_unit(body + from_start, from_end - from_start);
        if (from_def) split = from_start;
    }
    /* If not matched (e.g. "212°f" or "(50+25)km"), scan inside the token after a digit or ')' */
    if (!from_def) {
        for (size_t k = from_start + 1; k < from_end; k++) {
            char prev = body[k - 1];
            if (!(is_ascii_digit(prev) || prev == ')')) continue;
            bool starts_unit = ((body[k] >= 'A' && body[k] <= 'Z') || (body[k] >= 'a' && body[k] <= 'z') ||
                                (k + 1 < from_end && (unsigned char)body[k] == 0xC2 && (unsigned char)body[k + 1] == 0xB0));
            if (!starts_unit) continue;
            if (is_valid_unit_token(body + k, from_end - k)) {
                from_def = find_unit(body + k, from_end - k);
                if (from_def) { split = k; break; }
            }
        }
    }
    if (!from_def) return false;

    /* Trim lhs */
    size_t lhs_end = split;
    while (lhs_end > 0 && isspace((unsigned char)body[lhs_end - 1])) lhs_end--;
    if (lhs_end == 0) return false;

    out_lhs->ptr = body;
    out_lhs->len = lhs_end;
    *out_from = from_def;
    *out_to = to_def;
    return true;
}

void mp_calc_init(MpCalcState *calc) {
    if (!calc) return;
    memset(calc, 0, sizeof(*calc));
    calc->history_index = -1;
}

void mp_calc_free(MpCalcState *calc) {
    if (!calc) return;
    for (size_t i = 0; i < calc->var_count; i++) free(calc->vars[i].name);
    free(calc->vars);
    for (size_t i = 0; i < calc->history_count; i++) free(calc->history[i]);
    free(calc->history_draft);
    memset(calc, 0, sizeof(*calc));
    calc->history_index = -1;
}

void mp_calc_clear_vars(MpCalcState *calc) {
    if (!calc) return;
    for (size_t i = 0; i < calc->var_count; i++) free(calc->vars[i].name);
    calc->var_count = 0;
}

bool mp_calc_set_var(MpCalcState *calc, const char *name, double value) {
    if (!calc || !name || !*name || !isfinite(value)) return false;
    char low[40];
    size_t n = strlen(name);
    if (n >= sizeof(low)) return false;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)name[i]);
    low[n] = '\0';

    for (size_t i = 0; i < calc->var_count; i++) {
        if (strcmp(calc->vars[i].name, low) == 0) {
            calc->vars[i].value = (value == 0.0) ? 0.0 : value;
            return true;
        }
    }
    if (calc->var_count == calc->var_cap) {
        size_t next = calc->var_cap ? calc->var_cap * 2 : 8;
        MpCalcVar *p = (MpCalcVar *)realloc(calc->vars, next * sizeof(MpCalcVar));
        if (!p) return false;
        calc->vars = p;
        calc->var_cap = next;
    }
    calc->vars[calc->var_count].name = mp_strdup(low);
    if (!calc->vars[calc->var_count].name) return false;
    calc->vars[calc->var_count].value = (value == 0.0) ? 0.0 : value;
    calc->var_count++;
    return true;
}

bool mp_calc_get_var(const MpCalcState *calc, const char *name, double *out_val) {
    if (!calc || !name || !*name) return false;
    for (size_t i = 0; i < calc->var_count; i++) {
        if (mp_ascii_casecmp(calc->vars[i].name, name) == 0) {
            if (out_val) *out_val = calc->vars[i].value;
            return true;
        }
    }
    return false;
}

static bool calc_resolve_var(void *user, const char *name_upper, MpVal *out) {
    const MpCalcState *calc = (const MpCalcState *)user;
    double v = 0.0;
    if (!calc || !mp_calc_get_var(calc, name_upper, &v)) return false;
    *out = mp_val_number(v);
    return true;
}

static void calc_push_history(MpCalcState *calc, const char *trimmed, size_t len) {
    if (!calc || !trimmed || len == 0) return;
    if (calc->history_count > 0 &&
        strlen(calc->history[calc->history_count - 1]) == len &&
        memcmp(calc->history[calc->history_count - 1], trimmed, len) == 0) {
        calc->history_index = -1;
        free(calc->history_draft);
        calc->history_draft = NULL;
        return;
    }
    char *copy = mp_strdup_n(trimmed, len);
    if (!copy) return;
    if (calc->history_count == MP_CALC_HISTORY_MAX) {
        free(calc->history[0]);
        memmove(&calc->history[0], &calc->history[1], (MP_CALC_HISTORY_MAX - 1) * sizeof(char *));
        calc->history[MP_CALC_HISTORY_MAX - 1] = copy;
    } else {
        calc->history[calc->history_count++] = copy;
    }
    calc->history_index = -1;
    free(calc->history_draft);
    calc->history_draft = NULL;
}

static bool is_reserved_calc_var(const char *low) {
    return strcmp(low, "true") == 0 || strcmp(low, "false") == 0 ||
           strcmp(low, "pi") == 0 || strcmp(low, "to") == 0 || strcmp(low, "in") == 0;
}

static bool is_unsafe_calc_name(const char *low) {
    return strcmp(low, "__proto__") == 0 || strcmp(low, "prototype") == 0 || strcmp(low, "constructor") == 0;
}

static bool body_looks_like_equation(const MpCalcState *calc, const char *body, size_t len, bool had_equals) {
    if (had_equals) return true;
    for (size_t i = 0; i < len; i++) {
        char c = body[i];
        if (c == '+' || c == '*' || c == '/' || c == '^' || c == '%' || c == '=') return true;
        if (c == '-' && i > 0) {
            size_t j = i;
            while (j > 0 && isspace((unsigned char)body[j - 1])) j--;
            if (j > 0 && is_ascii_digit(body[j - 1])) return true;
        }
        if (c == '(' && i > 0) {
            size_t j = i;
            while (j > 0 && isspace((unsigned char)body[j - 1])) j--;
            if (j > 0 && (isalnum((unsigned char)body[j - 1]) || body[j - 1] == '_')) return true;
        }
        /* × (C3 97) or ÷ (C3 B7) */
        if (i + 1 < len && (unsigned char)c == 0xC3 &&
            ((unsigned char)body[i + 1] == 0x97 || (unsigned char)body[i + 1] == 0xB7)) {
            return true;
        }
    }
    if (calc) {
        char tmp[40];
        if (len < sizeof(tmp)) {
            memcpy(tmp, body, len);
            tmp[len] = '\0';
            if (mp_calc_get_var(calc, tmp, NULL)) return true;
        }
    }
    return false;
}

static bool calc_eval_core(const MpCalcState *calc, const char *expr, size_t len, MpCalcResult *out) {
    memset(out, 0, sizeof(*out));
    size_t lo = 0, hi = len;
    while (lo < hi && isspace((unsigned char)expr[lo])) lo++;
    while (hi > lo && isspace((unsigned char)expr[hi - 1])) hi--;
    if (lo >= hi) {
        snprintf(out->error, sizeof(out->error), "Enter a number or expression.");
        return false;
    }
    bool had_equals = (expr[lo] == '=');
    size_t blo = lo + (had_equals ? 1 : 0);
    while (blo < hi && isspace((unsigned char)expr[blo])) blo++;
    if (blo >= hi) {
        out->is_equation = had_equals;
        snprintf(out->error, sizeof(out->error), "Enter a number or expression.");
        return false;
    }
    const char *body = expr + blo;
    size_t blen = hi - blo;

    MpEvalCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.user = (void *)calc;
    ctx.resolve_var = calc ? calc_resolve_var : NULL;

    /* 1. Try unit conversion */
    MpSlice lhs = {0};
    const UnitEntry *from_u = NULL, *to_u = NULL;
    if (parse_unit_conversion(body, blen, &lhs, &from_u, &to_u)) {
        out->is_equation = true;
        if (from_u->category != to_u->category) {
            snprintf(out->error, sizeof(out->error), "Cannot convert %s to %s.", from_u->canonical, to_u->canonical);
            return false;
        }
        MpVal v = mp_eval_expr(lhs.ptr, lhs.len, &ctx);
        if (v.type != MP_VAL_NUMBER || !isfinite(v.u.num)) {
            mp_val_free(&v);
            snprintf(out->error, sizeof(out->error), "Invalid expression.");
            return false;
        }
        double converted = 0.0;
        if (!convert_unit(v.u.num, from_u, to_u, &converted)) {
            snprintf(out->error, sizeof(out->error), "The result is outside the supported number range.");
            return false;
        }
        char nbuf[64];
        mp_format_number(converted, nbuf, sizeof(nbuf));
        out->valid = true;
        out->value = converted;
        snprintf(out->unit, sizeof(out->unit), "%s", to_u->canonical);
        snprintf(out->formatted, sizeof(out->formatted), "%s %s", nbuf, to_u->canonical);
        return true;
    }

    /* 2. Plain numeric literal (not starting with '=' and not containing '%') */
    if (!had_equals && memchr(body, '%', blen) == NULL) {
        double lit = 0.0;
        if (mp_parse_number_literal(body, blen, &lit)) {
            out->valid = true;
            out->is_equation = false;
            out->value = lit;
            mp_format_number(lit, out->formatted, sizeof(out->formatted));
            return true;
        }
    }

    /* 3. General expression */
    out->is_equation = body_looks_like_equation(calc, body, blen, had_equals);
    MpVal v = mp_eval_expr(expr + lo, hi - lo, &ctx);
    if (v.type != MP_VAL_NUMBER || !isfinite(v.u.num)) {
        MpErrCode err = (v.type == MP_VAL_ERROR) ? v.u.err : MP_ERR_VALUE;
        mp_val_free(&v);
        snprintf(out->error, sizeof(out->error), "%s", mp_err_str(err));
        return false;
    }
    out->valid = true;
    out->is_equation = true;
    out->value = v.u.num;
    mp_format_number(v.u.num, out->formatted, sizeof(out->formatted));
    return true;
}

static bool calc_eval_impl(const MpCalcState *calc, const char *input, MpCalcResult *out) {
    memset(out, 0, sizeof(*out));
    if (!input) {
        snprintf(out->error, sizeof(out->error), "Enter a number or expression.");
        return false;
    }
    size_t len = strlen(input);
    size_t lo = 0, hi = len;
    while (lo < hi && isspace((unsigned char)input[lo])) lo++;
    while (hi > lo && isspace((unsigned char)input[hi - 1])) hi--;
    if (lo >= hi) {
        snprintf(out->error, sizeof(out->error), "Enter a number or expression.");
        return false;
    }
    size_t rlen = hi - lo;
    if (rlen > MP_MAX_EXPR_LEN) {
        out->is_equation = true;
        snprintf(out->error, sizeof(out->error), "This expression is too large.");
        return false;
    }
    const char *raw = input + lo;

    /* Check assignment: ^([A-Za-z_][A-Za-z0-9_]{0,31})\s*=(?!=)\s*([\s\S]*)$ */
    if ((raw[0] >= 'A' && raw[0] <= 'Z') || (raw[0] >= 'a' && raw[0] <= 'z') || raw[0] == '_') {
        size_t nlen = 1;
        while (nlen < rlen && nlen < 32 &&
               (isalnum((unsigned char)raw[nlen]) || raw[nlen] == '_')) {
            nlen++;
        }
        size_t p = nlen;
        while (p < rlen && isspace((unsigned char)raw[p])) p++;
        if (p < rlen && raw[p] == '=' && !(p + 1 < rlen && raw[p + 1] == '=')) {
            char low[40];
            for (size_t i = 0; i < nlen; i++) low[i] = (char)tolower((unsigned char)raw[i]);
            low[nlen] = '\0';
            if (!is_reserved_calc_var(low)) {
                if (is_unsafe_calc_name(low)) {
                    out->is_equation = true;
                    snprintf(out->error, sizeof(out->error), "Cannot use reserved name: %.*s.", (int)nlen, raw);
                    return false;
                }
                size_t rhs_lo = p + 1;
                while (rhs_lo < rlen && isspace((unsigned char)raw[rhs_lo])) rhs_lo++;
                if (rhs_lo >= rlen) {
                    out->is_equation = true;
                    snprintf(out->error, sizeof(out->error), "Enter a value or expression after =.");
                    return false;
                }
                if (!calc_eval_core(calc, raw + rhs_lo, rlen - rhs_lo, out)) {
                    out->is_equation = true;
                    return false;
                }
                out->is_equation = true;
                out->has_assigned = true;
                snprintf(out->assigned_name, sizeof(out->assigned_name), "%s", low);
                out->assigned_value = out->value;
                return true;
            }
        }
    }

    return calc_eval_core(calc, raw, rlen, out);
}

bool mp_calc_eval(MpCalcState *calc, const char *input, bool commit_history, MpCalcResult *out) {
    if (!out) return false;
    bool ok = calc_eval_impl(calc, input, out);
    if (ok && commit_history && calc && input) {
        size_t lo = 0, hi = strlen(input);
        while (lo < hi && isspace((unsigned char)input[lo])) lo++;
        while (hi > lo && isspace((unsigned char)input[hi - 1])) hi--;
        if (hi > lo) {
            calc_push_history(calc, input + lo, hi - lo);
            mp_calc_set_var(calc, "ans", out->value);
            if (out->has_assigned) mp_calc_set_var(calc, out->assigned_name, out->assigned_value);
        }
    }
    return ok;
}

bool mp_calc_eval_inline(const MpCalcState *calc, const char *input, MpCalcResult *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!input) {
        snprintf(out->error, sizeof(out->error), "Select a number or equation.");
        return false;
    }
    size_t len = strlen(input);
    size_t lo = 0, hi = len;
    while (lo < hi && isspace((unsigned char)input[lo])) lo++;
    while (hi > lo && isspace((unsigned char)input[hi - 1])) hi--;
    if (lo >= hi) {
        snprintf(out->error, sizeof(out->error), "Select a number or equation.");
        return false;
    }
    /* Plain literal (no '%') is valid with is_equation = false */
    if (memchr(input + lo, '%', hi - lo) == NULL) {
        double lit = 0.0;
        if (mp_parse_number_literal(input + lo, hi - lo, &lit)) {
            out->valid = true;
            out->is_equation = false;
            out->value = lit;
            mp_format_number(lit, out->formatted, sizeof(out->formatted));
            return true;
        }
    }
    return calc_eval_impl(calc, input, out);
}

bool mp_calc_history_recall(MpCalcState *calc, int direction, const char *current_input, MpBuf *out_buf) {
    if (!calc || !out_buf || calc->history_count == 0) return false;
    if (direction < 0) {
        if (calc->history_index == -1) {
            free(calc->history_draft);
            calc->history_draft = mp_strdup(current_input ? current_input : "");
            calc->history_index = (int)calc->history_count - 1;
        } else if (calc->history_index > 0) {
            calc->history_index--;
        }
    } else {
        if (calc->history_index == -1) return false;
        if (calc->history_index < (int)calc->history_count - 1) {
            calc->history_index++;
        } else {
            calc->history_index = -1;
            mp_buf_clear(out_buf);
            mp_buf_push_cstr(out_buf, calc->history_draft ? calc->history_draft : "");
            return true;
        }
    }
    mp_buf_clear(out_buf);
    mp_buf_push_cstr(out_buf, calc->history[calc->history_index]);
    return true;
}

void mp_calc_history_reset_nav(MpCalcState *calc) {
    if (!calc) return;
    calc->history_index = -1;
    free(calc->history_draft);
    calc->history_draft = NULL;
}
