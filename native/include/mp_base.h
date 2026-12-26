#ifndef MP_BASE_H
#define MP_BASE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Checked dynamic byte / UTF-8 string buffer (always NUL-terminated when data != NULL). */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} MpBuf;

/* Non-owning UTF-8 slice. */
typedef struct {
    const char *ptr;
    size_t      len;
} MpSlice;

/* --- Checked memory & MpBuf operations --- */
void  mp_buf_init(MpBuf *b);
void  mp_buf_free(MpBuf *b);
void  mp_buf_clear(MpBuf *b);
bool  mp_buf_reserve(MpBuf *b, size_t extra);
bool  mp_buf_push_bytes(MpBuf *b, const void *src, size_t n);
bool  mp_buf_push_cstr(MpBuf *b, const char *s);
bool  mp_buf_push_char(MpBuf *b, char c);
bool  mp_buf_push_u32_utf8(MpBuf *b, uint32_t cp);
bool  mp_buf_push_fmt(MpBuf *b, const char *fmt, ...);
char *mp_buf_detach(MpBuf *b, size_t *out_len);
char *mp_strdup_n(const char *s, size_t n);
char *mp_strdup(const char *s);

/* --- Strict UTF-8 validation & UTF-8 <-> UTF-16LE conversion --- */
/* Validates strict UTF-8 (rejects overlongs, surrogates U+D800..U+DFFF, >U+10FFFF, truncated seqs). */
bool   mp_utf8_validate(const uint8_t *bytes, size_t len);
/* Decodes next UTF-8 codepoint at *pos; returns 0xFFFD and advances by 1 on invalid byte. */
uint32_t mp_utf8_next(const char *s, size_t len, size_t *pos);
/* Returns exact UTF-8 byte count for a UTF-16LE string (lone surrogates count as 3 bytes U+FFFD). */
size_t mp_utf16_to_utf8_len(const uint16_t *w, size_t wlen);
/* Converts UTF-16LE to newly allocated NUL-terminated UTF-8 string (caller frees). */
char  *mp_utf16_to_utf8(const uint16_t *w, size_t wlen, size_t *out_len);
/* Converts UTF-8 to newly allocated NUL-terminated UTF-16LE string (caller frees). */
uint16_t *mp_utf8_to_utf16(const char *s, size_t len, size_t *out_wlen);
/* Computes UTF-8 byte length matching JS TextEncoder (same as len for valid UTF-8). */
size_t mp_utf8_byte_count(const char *s, size_t len);
/* Case-insensitive ASCII comparison helpers. */
int    mp_ascii_casecmp(const char *a, const char *b);
int    mp_ascii_ncasecmp(const char *a, const char *b, size_t n);

/* --- Hashing & Checksums --- */
/* FNV-1a 64-bit hash (matches Markpad's workbook visibleHash / fast fingerprinting). */
uint64_t mp_fnv1a64(const void *data, size_t len);
/* Lowercase 8-hex-char FNV-1a 32-bit checksum matching src/core/markdown-workbook.js checksum(). */
void     mp_workbook_checksum(const char *text, size_t len, char out_hex[9]);
/* SHA-256 (32 raw bytes or 64 lowercase hex chars + NUL) matching desktop/file-io.cjs hashText(). */
void     mp_sha256(const void *data, size_t len, uint8_t out[32]);
void     mp_sha256_hex(const void *data, size_t len, char out_hex[65]);

/* --- URI percent encoding/decoding (matching JS encodeURIComponent + '-' -> %2D) --- */
bool mp_uri_encode_workbook(const char *s, size_t len, MpBuf *out);
bool mp_uri_decode(const char *s, size_t len, MpBuf *out);

/* --- Lightweight strict RFC-8259 JSON parser & writer --- */
typedef enum {
    MP_JSON_NULL = 0,
    MP_JSON_BOOL,
    MP_JSON_NUMBER,
    MP_JSON_STRING,
    MP_JSON_ARRAY,
    MP_JSON_OBJECT
} MpJsonType;

typedef struct MpJson MpJson;

typedef struct {
    char   *key;
    MpJson *val;
} MpJsonPair;

struct MpJson {
    MpJsonType type;
    union {
        bool   b;
        double num;
        struct { char *ptr; size_t len; } str;
        struct { MpJson **items; size_t count; size_t cap; } arr;
        struct { MpJsonPair *pairs; size_t count; size_t cap; } obj;
    } u;
};

/* Parse JSON text (max depth 64). Returns NULL on syntax error / OOM. Caller frees via mp_json_free. */
MpJson       *mp_json_parse(const char *text, size_t len);
void          mp_json_free(MpJson *v);
MpJson       *mp_json_new_null(void);
MpJson       *mp_json_new_bool(bool b);
MpJson       *mp_json_new_number(double num);
MpJson       *mp_json_new_string(const char *s, size_t len);
MpJson       *mp_json_new_array(void);
MpJson       *mp_json_new_object(void);
bool          mp_json_array_push(MpJson *arr, MpJson *item);
bool          mp_json_object_set(MpJson *obj, const char *key, MpJson *val);
const MpJson *mp_json_object_get(const MpJson *obj, const char *key);
/* Serialize JSON into MpBuf (compact if indent == 0, pretty if indent > 0). */
bool          mp_json_stringify(const MpJson *v, MpBuf *out, int indent);
/* Append a JSON-escaped quoted string directly to MpBuf. */
bool          mp_json_push_escaped_str(MpBuf *out, const char *s, size_t len);

/* --- Human-readable byte size formatting (matching src/core/file-size.js) --- */
void mp_format_bytes(uint64_t bytes, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* MP_BASE_H */
