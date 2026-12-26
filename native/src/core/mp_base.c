#include "mp_base.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Checked Dynamic Buffer (MpBuf)
 * ============================================================================ */

void mp_buf_init(MpBuf *b) {
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
    b->oom  = false;
}

void mp_buf_free(MpBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
    b->oom  = false;
}

void mp_buf_clear(MpBuf *b) {
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

bool mp_buf_reserve(MpBuf *b, size_t extra) {
    if (b->oom) return false;
    if (extra > SIZE_MAX - b->len - 1) { b->oom = true; return false; }
    size_t needed = b->len + extra + 1;
    if (needed <= b->cap) return true;
    size_t next = b->cap ? b->cap : 64;
    while (next < needed) {
        if (next > SIZE_MAX / 2) { next = needed; break; }
        next *= 2;
    }
    char *p = (char *)realloc(b->data, next);
    if (!p) { b->oom = true; return false; }
    b->data = p;
    b->cap  = next;
    b->data[b->len] = '\0';
    return true;
}

bool mp_buf_push_bytes(MpBuf *b, const void *src, size_t n) {
    if (n == 0) {
        if (!b->data) return mp_buf_reserve(b, 0);
        return !b->oom;
    }
    if (!mp_buf_reserve(b, n)) return false;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

bool mp_buf_push_cstr(MpBuf *b, const char *s) {
    if (!s) return true;
    return mp_buf_push_bytes(b, s, strlen(s));
}

bool mp_buf_push_char(MpBuf *b, char c) {
    if (!mp_buf_reserve(b, 1)) return false;
    b->data[b->len++] = c;
    b->data[b->len]   = '\0';
    return true;
}

bool mp_buf_push_u32_utf8(MpBuf *b, uint32_t cp) {
    char tmp[4];
    size_t n = 0;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return mp_buf_push_bytes(b, tmp, n);
}

bool mp_buf_push_fmt(MpBuf *b, const char *fmt, ...) {
    if (b->oom) return false;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return false; }
    if (!mp_buf_reserve(b, (size_t)n)) { va_end(ap2); return false; }
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
    return true;
}

char *mp_buf_detach(MpBuf *b, size_t *out_len) {
    if (b->oom) {
        mp_buf_free(b);
        if (out_len) *out_len = 0;
        return NULL;
    }
    if (!b->data) {
        if (!mp_buf_reserve(b, 0)) {
            if (out_len) *out_len = 0;
            return NULL;
        }
    }
    char *p = b->data;
    if (out_len) *out_len = b->len;
    b->data = NULL;
    b->len  = 0;
    b->cap  = 0;
    b->oom  = false;
    return p;
}

char *mp_strdup_n(const char *s, size_t n) {
    if (n == SIZE_MAX) return NULL;
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    if (n > 0 && s) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *mp_strdup(const char *s) {
    if (!s) return mp_strdup_n("", 0);
    return mp_strdup_n(s, strlen(s));
}

/* ============================================================================
 * Strict UTF-8 & UTF-16LE Codec
 * ============================================================================ */

bool mp_utf8_validate(const uint8_t *bytes, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t b0 = bytes[i];
        if (b0 < 0x80) {
            i += 1;
        } else if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (i + 1 >= len) return false;
            if ((bytes[i + 1] & 0xC0) != 0x80) return false;
            i += 2;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            if (i + 2 >= len) return false;
            uint8_t b1 = bytes[i + 1], b2 = bytes[i + 2];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            if (b0 == 0xE0 && b1 < 0xA0) return false;         /* overlong */
            if (b0 == 0xED && b1 >= 0xA0) return false;        /* UTF-16 surrogate */
            i += 3;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            if (i + 3 >= len) return false;
            uint8_t b1 = bytes[i + 1], b2 = bytes[i + 2], b3 = bytes[i + 3];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            if (b0 == 0xF0 && b1 < 0x90) return false;         /* overlong */
            if (b0 == 0xF4 && b1 > 0x8F) return false;         /* > U+10FFFF */
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

uint32_t mp_utf8_next(const char *s, size_t len, size_t *pos) {
    size_t i = *pos;
    if (i >= len) return 0;
    const uint8_t *b = (const uint8_t *)s;
    uint8_t b0 = b[i];
    if (b0 < 0x80) {
        *pos = i + 1;
        return b0;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF && i + 1 < len && (b[i + 1] & 0xC0) == 0x80) {
        *pos = i + 2;
        return ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b[i + 1] & 0x3F);
    }
    if (b0 >= 0xE0 && b0 <= 0xEF && i + 2 < len) {
        uint8_t b1 = b[i + 1], b2 = b[i + 2];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 &&
            !(b0 == 0xE0 && b1 < 0xA0) && !(b0 == 0xED && b1 >= 0xA0)) {
            *pos = i + 3;
            return ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(b1 & 0x3F) << 6) | (uint32_t)(b2 & 0x3F);
        }
    }
    if (b0 >= 0xF0 && b0 <= 0xF4 && i + 3 < len) {
        uint8_t b1 = b[i + 1], b2 = b[i + 2], b3 = b[i + 3];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80 &&
            !(b0 == 0xF0 && b1 < 0x90) && !(b0 == 0xF4 && b1 > 0x8F)) {
            *pos = i + 4;
            return ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(b1 & 0x3F) << 12) |
                   ((uint32_t)(b2 & 0x3F) << 6) | (uint32_t)(b3 & 0x3F);
        }
    }
    *pos = i + 1;
    return 0xFFFD;
}

size_t mp_utf16_to_utf8_len(const uint16_t *w, size_t wlen) {
    size_t bytes = 0;
    for (size_t i = 0; i < wlen; i++) {
        uint16_t u = w[i];
        if (u < 0x80) bytes += 1;
        else if (u < 0x800) bytes += 2;
        else if (u >= 0xD800 && u <= 0xDBFF && i + 1 < wlen && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
            bytes += 4;
            i++;
        } else {
            bytes += 3; /* BMP or lone surrogate -> U+FFFD */
        }
    }
    return bytes;
}

char *mp_utf16_to_utf8(const uint16_t *w, size_t wlen, size_t *out_len) {
    MpBuf b;
    mp_buf_init(&b);
    size_t need = mp_utf16_to_utf8_len(w, wlen);
    if (!mp_buf_reserve(&b, need)) {
        if (out_len) *out_len = 0;
        return NULL;
    }
    for (size_t i = 0; i < wlen; i++) {
        uint32_t cp = w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 < wlen && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (uint32_t)(w[i + 1] - 0xDC00));
                i++;
            } else {
                cp = 0xFFFD;
            }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        if (!mp_buf_push_u32_utf8(&b, cp)) {
            mp_buf_free(&b);
            if (out_len) *out_len = 0;
            return NULL;
        }
    }
    return mp_buf_detach(&b, out_len);
}

uint16_t *mp_utf8_to_utf16(const char *s, size_t len, size_t *out_wlen) {
    size_t cap = len + 1;
    if (cap == 0 || cap > SIZE_MAX / sizeof(uint16_t)) {
        if (out_wlen) *out_wlen = 0;
        return NULL;
    }
    uint16_t *w = (uint16_t *)malloc(cap * sizeof(uint16_t));
    if (!w) {
        if (out_wlen) *out_wlen = 0;
        return NULL;
    }
    size_t pos = 0, out = 0;
    while (pos < len) {
        uint32_t cp = mp_utf8_next(s, len, &pos);
        if (cp < 0x10000) {
            w[out++] = (uint16_t)cp;
        } else {
            cp -= 0x10000;
            w[out++] = (uint16_t)(0xD800 + (cp >> 10));
            w[out++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        }
    }
    w[out] = 0;
    if (out_wlen) *out_wlen = out;
    return w;
}

size_t mp_utf8_byte_count(const char *s, size_t len) {
    (void)s;
    return len;
}

int mp_ascii_casecmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int mp_ascii_ncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb || ca == 0) return ca - cb;
    }
    return 0;
}

/* ============================================================================
 * Hashing & Checksums (FNV-1a & SHA-256)
 * ============================================================================ */

uint64_t mp_fnv1a64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

/* Matches src/core/markdown-workbook.js checksum():
 * Normalize CRLF -> LF, then FNV-1a 32-bit over Unicode codepoints (1 round per codepoint),
 * formatted as 8 lowercase hex digits. */
void mp_workbook_checksum(const char *text, size_t len, char out_hex[9]) {
    uint32_t h = 2166136261u;
    size_t pos = 0;
    while (pos < len) {
        if (text[pos] == '\r' && pos + 1 < len && text[pos + 1] == '\n') {
            pos++;
            continue;
        }
        uint32_t cp = mp_utf8_next(text, len, &pos);
        h ^= cp;
        h = (uint32_t)(h * 16777619u);
    }
    static const char HEX[] = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) {
        out_hex[i] = HEX[h & 0xFu];
        h >>= 4;
    }
    out_hex[8] = '\0';
}

/* Standard FIPS 180-4 SHA-256 */
static const uint32_t SHA256_K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffa,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_transform(uint32_t st[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=st[0], b=st[1], c=st[2], d=st[3], e=st[4], f=st[5], g=st[6], h=st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0]+=a; st[1]+=b; st[2]+=c; st[3]+=d; st[4]+=e; st[5]+=f; st[6]+=g; st[7]+=h;
}

void mp_sha256(const void *data, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    const uint8_t *p = (const uint8_t *)data;
    size_t full = len / 64;
    for (size_t i = 0; i < full; i++) sha256_transform(st, p + i * 64);

    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len % 64;
    if (rem > 0) memcpy(tail, p + full * 64, rem);
    tail[rem] = 0x80;
    size_t pad_len = (rem < 56) ? 64 : 128;
    uint64_t bitlen = (uint64_t)len * 8u;
    for (int i = 0; i < 8; i++) tail[pad_len - 1 - i] = (uint8_t)(bitlen >> (i * 8));
    sha256_transform(st, tail);
    if (pad_len == 128) sha256_transform(st, tail + 64);

    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(st[i] >> 24);
        out[i*4+1] = (uint8_t)(st[i] >> 16);
        out[i*4+2] = (uint8_t)(st[i] >> 8);
        out[i*4+3] = (uint8_t)(st[i]);
    }
}

void mp_sha256_hex(const void *data, size_t len, char out_hex[65]) {
    uint8_t digest[32];
    mp_sha256(data, len, digest);
    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i*2]   = HEX[digest[i] >> 4];
        out_hex[i*2+1] = HEX[digest[i] & 0xFu];
    }
    out_hex[64] = '\0';
}

/* ============================================================================
 * URI Percent Encoding / Decoding (matching JS encodeURIComponent + '-' -> %2D)
 * ============================================================================ */

bool mp_uri_encode_workbook(const char *s, size_t len, MpBuf *out) {
    static const char HEX[] = "0123456789ABCDEF";
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        /* JS encodeURIComponent unescaped set EXCEPT '-' (escaped to %2D for HTML comments) */
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '.' || c == '!' || c == '~' || c == '*' || c == '\'' || c == '(' || c == ')';
        if (safe) {
            if (!mp_buf_push_char(out, (char)c)) return false;
        } else {
            char esc[3] = { '%', HEX[c >> 4], HEX[c & 0xFu] };
            if (!mp_buf_push_bytes(out, esc, 3)) return false;
        }
    }
    return true;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool mp_uri_decode(const char *s, size_t len, MpBuf *out) {
    size_t start = out->len;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '%') {
            if (i + 2 >= len) return false;
            int hi = hex_val(s[i + 1]);
            int lo = hex_val(s[i + 2]);
            if (hi < 0 || lo < 0) return false;
            if (!mp_buf_push_char(out, (char)((hi << 4) | lo))) return false;
            i += 2;
        } else {
            if (!mp_buf_push_char(out, s[i])) return false;
        }
    }
    return mp_utf8_validate((const uint8_t *)(out->data + start), out->len - start);
}

/* ============================================================================
 * Strict RFC-8259 JSON Parser & Writer
 * ============================================================================ */

MpJson *mp_json_new_null(void) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (v) v->type = MP_JSON_NULL;
    return v;
}

MpJson *mp_json_new_bool(bool b) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (v) { v->type = MP_JSON_BOOL; v->u.b = b; }
    return v;
}

MpJson *mp_json_new_number(double num) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (v) { v->type = MP_JSON_NUMBER; v->u.num = num; }
    return v;
}

MpJson *mp_json_new_string(const char *s, size_t len) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (!v) return NULL;
    v->type = MP_JSON_STRING;
    v->u.str.ptr = mp_strdup_n(s ? s : "", len);
    if (!v->u.str.ptr) { free(v); return NULL; }
    v->u.str.len = len;
    return v;
}

MpJson *mp_json_new_array(void) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (v) v->type = MP_JSON_ARRAY;
    return v;
}

MpJson *mp_json_new_object(void) {
    MpJson *v = (MpJson *)calloc(1, sizeof(MpJson));
    if (v) v->type = MP_JSON_OBJECT;
    return v;
}

void mp_json_free(MpJson *v) {
    if (!v) return;
    if (v->type == MP_JSON_STRING) {
        free(v->u.str.ptr);
    } else if (v->type == MP_JSON_ARRAY) {
        for (size_t i = 0; i < v->u.arr.count; i++) mp_json_free(v->u.arr.items[i]);
        free(v->u.arr.items);
    } else if (v->type == MP_JSON_OBJECT) {
        for (size_t i = 0; i < v->u.obj.count; i++) {
            free(v->u.obj.pairs[i].key);
            mp_json_free(v->u.obj.pairs[i].val);
        }
        free(v->u.obj.pairs);
    }
    free(v);
}

bool mp_json_array_push(MpJson *arr, MpJson *item) {
    if (!arr || arr->type != MP_JSON_ARRAY || !item) return false;
    if (arr->u.arr.count == arr->u.arr.cap) {
        size_t next = arr->u.arr.cap ? arr->u.arr.cap * 2 : 8;
        MpJson **p = (MpJson **)realloc(arr->u.arr.items, next * sizeof(MpJson *));
        if (!p) return false;
        arr->u.arr.items = p;
        arr->u.arr.cap   = next;
    }
    arr->u.arr.items[arr->u.arr.count++] = item;
    return true;
}

bool mp_json_object_set(MpJson *obj, const char *key, MpJson *val) {
    if (!obj || obj->type != MP_JSON_OBJECT || !key || !val) return false;
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        if (strcmp(obj->u.obj.pairs[i].key, key) == 0) {
            mp_json_free(obj->u.obj.pairs[i].val);
            obj->u.obj.pairs[i].val = val;
            return true;
        }
    }
    if (obj->u.obj.count == obj->u.obj.cap) {
        size_t next = obj->u.obj.cap ? obj->u.obj.cap * 2 : 8;
        MpJsonPair *p = (MpJsonPair *)realloc(obj->u.obj.pairs, next * sizeof(MpJsonPair));
        if (!p) return false;
        obj->u.obj.pairs = p;
        obj->u.obj.cap   = next;
    }
    char *k = mp_strdup(key);
    if (!k) return false;
    obj->u.obj.pairs[obj->u.obj.count].key = k;
    obj->u.obj.pairs[obj->u.obj.count].val = val;
    obj->u.obj.count++;
    return true;
}

const MpJson *mp_json_object_get(const MpJson *obj, const char *key) {
    if (!obj || obj->type != MP_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        if (strcmp(obj->u.obj.pairs[i].key, key) == 0) return obj->u.obj.pairs[i].val;
    }
    return NULL;
}

typedef struct {
    const char *s;
    size_t      len;
    size_t      pos;
    int         depth;
} JsonParser;

static void jp_ws(JsonParser *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static bool jp_hex4(JsonParser *p, uint32_t *out) {
    if (p->pos + 4 > p->len) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(p->s[p->pos + (size_t)i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    p->pos += 4;
    *out = v;
    return true;
}

static bool jp_parse_raw_string(JsonParser *p, MpBuf *out) {
    if (p->pos >= p->len || p->s[p->pos] != '"') return false;
    p->pos++;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') return true;
        if (c < 0x20) return false; /* unescaped control char forbidden by RFC 8259 */
        if (c == '\\') {
            if (p->pos >= p->len) return false;
            char esc = p->s[p->pos++];
            switch (esc) {
                case '"':  if (!mp_buf_push_char(out, '"'))  return false; break;
                case '\\': if (!mp_buf_push_char(out, '\\')) return false; break;
                case '/':  if (!mp_buf_push_char(out, '/'))  return false; break;
                case 'b':  if (!mp_buf_push_char(out, '\b')) return false; break;
                case 'f':  if (!mp_buf_push_char(out, '\f')) return false; break;
                case 'n':  if (!mp_buf_push_char(out, '\n')) return false; break;
                case 'r':  if (!mp_buf_push_char(out, '\r')) return false; break;
                case 't':  if (!mp_buf_push_char(out, '\t')) return false; break;
                case 'u': {
                    uint32_t u1 = 0;
                    if (!jp_hex4(p, &u1)) return false;
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (p->pos + 2 <= p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                            size_t save = p->pos;
                            p->pos += 2;
                            uint32_t u2 = 0;
                            if (jp_hex4(p, &u2) && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                uint32_t cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                                if (!mp_buf_push_u32_utf8(out, cp)) return false;
                                break;
                            }
                            p->pos = save;
                        }
                        if (!mp_buf_push_u32_utf8(out, 0xFFFD)) return false;
                    } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                        if (!mp_buf_push_u32_utf8(out, 0xFFFD)) return false;
                    } else {
                        if (!mp_buf_push_u32_utf8(out, u1)) return false;
                    }
                    break;
                }
                default: return false;
            }
        } else {
            if (!mp_buf_push_char(out, (char)c)) return false;
        }
    }
    return false;
}

static MpJson *jp_parse_value(JsonParser *p);

static MpJson *jp_parse_number(JsonParser *p) {
    size_t start = p->pos;
    if (p->pos < p->len && p->s[p->pos] == '-') p->pos++;
    if (p->pos >= p->len) return NULL;
    if (p->s[p->pos] == '0') {
        p->pos++;
        if (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) return NULL; /* leading zero */
    } else if (isdigit((unsigned char)p->s[p->pos])) {
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    } else {
        return NULL;
    }
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) return NULL;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->s[p->pos])) return NULL;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
    }
    size_t nlen = p->pos - start;
    if (nlen > 128) return NULL;
    char tmp[132];
    memcpy(tmp, p->s + start, nlen);
    tmp[nlen] = '\0';
    char *end = NULL;
    double val = strtod(tmp, &end);
    if (end != tmp + nlen || !isfinite(val)) return NULL;
    return mp_json_new_number(val);
}

static MpJson *jp_parse_value(JsonParser *p) {
    if (p->depth > 64) return NULL;
    jp_ws(p);
    if (p->pos >= p->len) return NULL;
    char c = p->s[p->pos];
    if (c == 'n') {
        if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return mp_json_new_null();
        }
        return NULL;
    }
    if (c == 't') {
        if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) {
            p->pos += 4;
            return mp_json_new_bool(true);
        }
        return NULL;
    }
    if (c == 'f') {
        if (p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) {
            p->pos += 5;
            return mp_json_new_bool(false);
        }
        return NULL;
    }
    if (c == '"') {
        MpBuf b;
        mp_buf_init(&b);
        if (!jp_parse_raw_string(p, &b)) { mp_buf_free(&b); return NULL; }
        MpJson *v = mp_json_new_string(b.data ? b.data : "", b.len);
        mp_buf_free(&b);
        return v;
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        return jp_parse_number(p);
    }
    if (c == '[') {
        p->pos++;
        p->depth++;
        MpJson *arr = mp_json_new_array();
        if (!arr) return NULL;
        jp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; p->depth--; return arr; }
        for (;;) {
            MpJson *item = jp_parse_value(p);
            if (!item || !mp_json_array_push(arr, item)) { mp_json_free(item); mp_json_free(arr); return NULL; }
            jp_ws(p);
            if (p->pos >= p->len) { mp_json_free(arr); return NULL; }
            if (p->s[p->pos] == ']') { p->pos++; p->depth--; return arr; }
            if (p->s[p->pos] != ',') { mp_json_free(arr); return NULL; }
            p->pos++;
        }
    }
    if (c == '{') {
        p->pos++;
        p->depth++;
        MpJson *obj = mp_json_new_object();
        if (!obj) return NULL;
        jp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; p->depth--; return obj; }
        for (;;) {
            jp_ws(p);
            MpBuf kb;
            mp_buf_init(&kb);
            if (!jp_parse_raw_string(p, &kb)) { mp_buf_free(&kb); mp_json_free(obj); return NULL; }
            if (kb.len > 0 && memchr(kb.data, '\0', kb.len) != NULL) {
                mp_buf_free(&kb); mp_json_free(obj); return NULL;
            }
            jp_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { mp_buf_free(&kb); mp_json_free(obj); return NULL; }
            p->pos++;
            MpJson *val = jp_parse_value(p);
            if (!val || !mp_json_object_set(obj, kb.data ? kb.data : "", val)) {
                mp_buf_free(&kb); mp_json_free(val); mp_json_free(obj); return NULL;
            }
            mp_buf_free(&kb);
            jp_ws(p);
            if (p->pos >= p->len) { mp_json_free(obj); return NULL; }
            if (p->s[p->pos] == '}') { p->pos++; p->depth--; return obj; }
            if (p->s[p->pos] != ',') { mp_json_free(obj); return NULL; }
            p->pos++;
        }
    }
    return NULL;
}

MpJson *mp_json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    if (!mp_utf8_validate((const uint8_t *)text, len)) return NULL;
    JsonParser p = { text, len, 0, 0 };
    MpJson *v = jp_parse_value(&p);
    if (!v) return NULL;
    jp_ws(&p);
    if (p.pos != p.len) { mp_json_free(v); return NULL; }
    return v;
}

bool mp_json_push_escaped_str(MpBuf *out, const char *s, size_t len) {
    if (!mp_buf_push_char(out, '"')) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  if (!mp_buf_push_bytes(out, "\\\"", 2)) return false; break;
            case '\\': if (!mp_buf_push_bytes(out, "\\\\", 2)) return false; break;
            case '\b': if (!mp_buf_push_bytes(out, "\\b", 2))  return false; break;
            case '\f': if (!mp_buf_push_bytes(out, "\\f", 2))  return false; break;
            case '\n': if (!mp_buf_push_bytes(out, "\\n", 2))  return false; break;
            case '\r': if (!mp_buf_push_bytes(out, "\\r", 2))  return false; break;
            case '\t': if (!mp_buf_push_bytes(out, "\\t", 2))  return false; break;
            default:
                if (c < 0x20) {
                    if (!mp_buf_push_fmt(out, "\\u%04x", (unsigned)c)) return false;
                } else {
                    if (!mp_buf_push_char(out, (char)c)) return false;
                }
        }
    }
    return mp_buf_push_char(out, '"');
}

static bool js_write_indent(MpBuf *out, int level) {
    for (int i = 0; i < level; i++) {
        if (!mp_buf_push_char(out, ' ')) return false;
    }
    return true;
}

static bool js_stringify_rec(const MpJson *v, MpBuf *out, int indent, int depth) {
    if (!v || v->type == MP_JSON_NULL) return mp_buf_push_bytes(out, "null", 4);
    switch (v->type) {
        case MP_JSON_BOOL:
            return v->u.b ? mp_buf_push_bytes(out, "true", 4) : mp_buf_push_bytes(out, "false", 5);
        case MP_JSON_NUMBER: {
            if (!isfinite(v->u.num)) return mp_buf_push_bytes(out, "null", 4);
            double d = v->u.num == 0.0 ? 0.0 : v->u.num;
            if (floor(d) == d && fabs(d) <= 9007199254740991.0) {
                return mp_buf_push_fmt(out, "%.0f", d);
            }
            return mp_buf_push_fmt(out, "%.15g", d);
        }
        case MP_JSON_STRING:
            return mp_json_push_escaped_str(out, v->u.str.ptr, v->u.str.len);
        case MP_JSON_ARRAY:
            if (!mp_buf_push_char(out, '[')) return false;
            for (size_t i = 0; i < v->u.arr.count; i++) {
                if (i > 0 && !mp_buf_push_char(out, ',')) return false;
                if (indent > 0) {
                    if (!mp_buf_push_char(out, '\n') || !js_write_indent(out, (depth + 1) * indent)) return false;
                }
                if (!js_stringify_rec(v->u.arr.items[i], out, indent, depth + 1)) return false;
            }
            if (indent > 0 && v->u.arr.count > 0) {
                if (!mp_buf_push_char(out, '\n') || !js_write_indent(out, depth * indent)) return false;
            }
            return mp_buf_push_char(out, ']');
        case MP_JSON_OBJECT:
            if (!mp_buf_push_char(out, '{')) return false;
            for (size_t i = 0; i < v->u.obj.count; i++) {
                if (i > 0 && !mp_buf_push_char(out, ',')) return false;
                if (indent > 0) {
                    if (!mp_buf_push_char(out, '\n') || !js_write_indent(out, (depth + 1) * indent)) return false;
                }
                if (!mp_json_push_escaped_str(out, v->u.obj.pairs[i].key, strlen(v->u.obj.pairs[i].key))) return false;
                if (!mp_buf_push_cstr(out, indent > 0 ? ": " : ":")) return false;
                if (!js_stringify_rec(v->u.obj.pairs[i].val, out, indent, depth + 1)) return false;
            }
            if (indent > 0 && v->u.obj.count > 0) {
                if (!mp_buf_push_char(out, '\n') || !js_write_indent(out, depth * indent)) return false;
            }
            return mp_buf_push_char(out, '}');
        default:
            return false;
    }
}

bool mp_json_stringify(const MpJson *v, MpBuf *out, int indent) {
    return js_stringify_rec(v, out, indent, 0);
}

/* ============================================================================
 * Human-Readable Byte Size Formatting (matching src/core/file-size.js)
 * ============================================================================ */

void mp_format_bytes(uint64_t bytes, char *out, size_t out_cap) {
    if (bytes < 1024u) {
        snprintf(out, out_cap, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024u * 1024u) {
        double kb = (double)bytes / 1024.0;
        snprintf(out, out_cap, kb >= 100.0 ? "%.0f KiB" : "%.1f KiB", kb);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        double mb = (double)bytes / (1024.0 * 1024.0);
        snprintf(out, out_cap, mb >= 100.0 ? "%.0f MiB" : "%.1f MiB", mb);
    } else {
        double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
        snprintf(out, out_cap, "%.2f GiB", gb);
    }
}
