#include "mp_base.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_buf_and_utf8(void) {
    MpBuf b;
    mp_buf_init(&b);
    assert(mp_buf_push_cstr(&b, "Hello "));
    assert(mp_buf_push_u32_utf8(&b, 0x1F680)); /* rocket emoji */
    assert(mp_buf_push_fmt(&b, " %d", 2026));
    assert(strcmp(b.data, "Hello \xF0\x9F\x9A\x80 2026") == 0);
    assert(mp_utf8_validate((const uint8_t *)b.data, b.len));

    /* Reject invalid UTF-8: overlong, surrogate, >U+10FFFF, truncated */
    const uint8_t overlong[]  = { 0xC0, 0xAF };
    const uint8_t surrogate[] = { 0xED, 0xA0, 0x80 };
    const uint8_t high[]      = { 0xF4, 0x90, 0x80, 0x80 };
    const uint8_t trunc[]     = { 0xE2, 0x82 };
    assert(!mp_utf8_validate(overlong, sizeof(overlong)));
    assert(!mp_utf8_validate(surrogate, sizeof(surrogate)));
    assert(!mp_utf8_validate(high, sizeof(high)));
    assert(!mp_utf8_validate(trunc, sizeof(trunc)));

    /* Round-trip UTF-8 <-> UTF-16LE including supplementary emoji */
    size_t wlen = 0, ulen = 0;
    uint16_t *w = mp_utf8_to_utf16(b.data, b.len, &wlen);
    assert(w != NULL && wlen == 13);
    char *back = mp_utf16_to_utf8(w, wlen, &ulen);
    assert(back != NULL && ulen == b.len && memcmp(back, b.data, ulen) == 0);
    free(w);
    free(back);

    /* Lone surrogate maps to 3-byte U+FFFD */
    const uint16_t lone[2] = { 0xD800, 'A' };
    assert(mp_utf16_to_utf8_len(lone, 2) == 4);
    char *lone_u8 = mp_utf16_to_utf8(lone, 2, &ulen);
    assert(ulen == 4 && memcmp(lone_u8, "\xEF\xBF\xBD" "A", 4) == 0);
    free(lone_u8);
    mp_buf_free(&b);
}

static void test_hashes_and_uri(void) {
    char sha[65];
    mp_sha256_hex("abc", 3, sha);
    assert(strcmp(sha, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    char chk[9];
    mp_workbook_checksum("hello", 5, chk);
    assert(strlen(chk) == 8);

    MpBuf enc, dec;
    mp_buf_init(&enc);
    mp_buf_init(&dec);
    const char *sample = "{\"a\":\"--test \xE2\x9C\x93\"}";
    assert(mp_uri_encode_workbook(sample, strlen(sample), &enc));
    assert(strstr(enc.data, "-") == NULL);      /* '-' MUST be %2D */
    assert(strstr(enc.data, "%2D%2D") != NULL);
    assert(mp_uri_decode(enc.data, enc.len, &dec));
    assert(strcmp(dec.data, sample) == 0);
    mp_buf_free(&enc);
    mp_buf_free(&dec);
}

static void test_json_roundtrip(void) {
    const char *src = "{\"v\":2,\"ok\":true,\"n\":1234567890123456,\"arr\":[null,-3.5,\"a\\nb\\uD83D\\uDE80\"]}";
    MpJson *j = mp_json_parse(src, strlen(src));
    assert(j != NULL && j->type == MP_JSON_OBJECT);
    assert(mp_json_object_get(j, "ok")->u.b == true);
    assert(fabs(mp_json_object_get(j, "n")->u.num - 1234567890123456.0) == 0.0);
    const MpJson *arr = mp_json_object_get(j, "arr");
    assert(arr && arr->type == MP_JSON_ARRAY && arr->u.arr.count == 3);
    assert(strcmp(arr->u.arr.items[2]->u.str.ptr, "a\nb\xF0\x9F\x9A\x80") == 0);

    MpBuf out;
    mp_buf_init(&out);
    assert(mp_json_stringify(j, &out, 0));
    MpJson *j2 = mp_json_parse(out.data, out.len);
    assert(j2 != NULL);
    assert(strcmp(mp_json_object_get(j2, "arr")->u.arr.items[2]->u.str.ptr, "a\nb\xF0\x9F\x9A\x80") == 0);
    mp_json_free(j2);
    mp_json_free(j);
    mp_buf_free(&out);

    /* Reject malformed JSON */
    assert(mp_json_parse("{\"a\":01}", 8) == NULL);
    assert(mp_json_parse("{\"a\":1} trailing", 16) == NULL);
    assert(mp_json_parse("\"\n\"", 3) == NULL);
}

int main(void) {
    test_buf_and_utf8();
    test_hashes_and_uri();
    test_json_roundtrip();
    printf("test_base: ALL PASSED\n");
    return 0;
}
