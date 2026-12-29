#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "mp_recovery.h"

#include <windows.h>
#include <shlobj.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#endif

/* ============================================================================
 * Internal Helpers (WinXP SP3 safe)
 * ============================================================================ */

static void set_err(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0) snprintf(buf, cap, "%s", msg ? msg : "Unknown error");
}

static void set_win32_err(char *buf, size_t cap, const char *prefix, DWORD code) {
    if (buf && cap > 0) {
        snprintf(buf, cap, "%s (Win32 error %lu)", prefix, (unsigned long)code);
    }
}

static bool wpath_copy(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0 || !src) return false;
    size_t n = wcslen(src);
    if (n >= cap) return false;
    memcpy(dst, src, (n + 1) * sizeof(wchar_t));
    return true;
}

static bool wpath_join(wchar_t *dst, size_t cap, const wchar_t *dir, const wchar_t *leaf) {
    if (!dst || cap == 0 || !dir || !leaf) return false;
    size_t dlen = wcslen(dir);
    size_t llen = wcslen(leaf);
    bool need_sep = (dlen > 0 && dir[dlen - 1] != L'\\' && dir[dlen - 1] != L'/');
    size_t total = dlen + (need_sep ? 1 : 0) + llen;
    if (total >= cap) return false;
    memcpy(dst, dir, dlen * sizeof(wchar_t));
    size_t pos = dlen;
    if (need_sep) dst[pos++] = L'\\';
    memcpy(dst + pos, leaf, (llen + 1) * sizeof(wchar_t));
    return true;
}

static void wpath_dirname(const wchar_t *path, wchar_t *out, size_t cap) {
    size_t n = wcslen(path);
    while (n > 0 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) n--;
    while (n > 0 && path[n - 1] != L'\\' && path[n - 1] != L'/') n--;
    if (n == 0) {
        if (cap > 0) out[0] = L'\0';
        return;
    }
    /* Keep root backslash for "C:\" */
    if (n == 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        /* keep 3 chars */
    } else {
        while (n > 1 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) n--;
    }
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n * sizeof(wchar_t));
    out[n] = L'\0';
}

static const wchar_t *wpath_basename(const wchar_t *path) {
    const wchar_t *last = path;
    for (const wchar_t *p = path; *p; p++) {
        if (*p == L'\\' || *p == L'/' || *p == L':') last = p + 1;
    }
    return last;
}

static bool ensure_dir_recursive(const wchar_t *wdir) {
    DWORD attr = GetFileAttributesW(wdir);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    wchar_t tmp[MP_RECOVERY_MAX_PATH];
    if (!wpath_copy(tmp, MP_RECOVERY_MAX_PATH, wdir)) return false;
    size_t len = wcslen(tmp);
    while (len > 0 && (tmp[len - 1] == L'\\' || tmp[len - 1] == L'/')) tmp[--len] = L'\0';
    if (len == 0) return false;

    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/') {
            if (i == 2 && tmp[1] == L':') continue; /* Skip "C:\" */
            wchar_t saved = tmp[i];
            tmp[i] = L'\0';
            DWORD a = GetFileAttributesW(tmp);
            if (a == INVALID_FILE_ATTRIBUTES) {
                if (!CreateDirectoryW(tmp, NULL)) {
                    DWORD e = GetLastError();
                    if (e != ERROR_ALREADY_EXISTS) return false;
                }
            }
            tmp[i] = saved;
        }
    }
    if (!CreateDirectoryW(tmp, NULL)) {
        DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS) return false;
    }
    attr = GetFileAttributesW(tmp);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static double filetime_to_unix_ms(FILETIME ft) {
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    const uint64_t EPOCH_DIFF = UINT64_C(116444736000000000);
    if (ticks < EPOCH_DIFF) return 0.0;
    return (double)(ticks - EPOCH_DIFF) / 10000.0;
}

static void format_iso8601_utc(char out[40]) {
    FILETIME ft;
    SYSTEMTIME st;
    GetSystemTimeAsFileTime(&ft);
    FileTimeToSystemTime(&ft, &st);
    snprintf(out, 40, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
             (unsigned)st.wYear % 10000u, (unsigned)st.wMonth % 100u, (unsigned)st.wDay % 100u,
             (unsigned)st.wHour % 100u, (unsigned)st.wMinute % 100u, (unsigned)st.wSecond % 100u,
             (unsigned)st.wMilliseconds % 1000u);
}

static void generate_uuid_v4(char out[40]) {
    static uint64_t counter = 0;
    counter++;
    struct {
        FILETIME ft;
        LARGE_INTEGER qpc;
        DWORD pid;
        DWORD tid;
        DWORD tick;
        uint64_t ctr;
        uintptr_t stack_hint;
    } seed;
    memset(&seed, 0, sizeof(seed));
    GetSystemTimeAsFileTime(&seed.ft);
    QueryPerformanceCounter(&seed.qpc);
    seed.pid  = GetCurrentProcessId();
    seed.tid  = GetCurrentThreadId();
    seed.tick = GetTickCount();
    seed.ctr  = counter;
    seed.stack_hint = (uintptr_t)&seed;

    uint8_t digest[32];
    mp_sha256(&seed, sizeof(seed), digest);
    /* Set RFC 4122 version 4 and variant bits */
    digest[6] = (uint8_t)((digest[6] & 0x0Fu) | 0x40u);
    digest[8] = (uint8_t)((digest[8] & 0x3Fu) | 0x80u);

    snprintf(out, 40,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             digest[0], digest[1], digest[2], digest[3],
             digest[4], digest[5],
             digest[6], digest[7],
             digest[8], digest[9],
             digest[10], digest[11], digest[12], digest[13], digest[14], digest[15]);
}

static bool is_valid_uuid_str(const char *s) {
    if (!s || strlen(s) != 36) return false;
    for (size_t i = 0; i < 36; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F') || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool read_raw_file_bytes(const wchar_t *wpath, MpBuf *out,
                                FILETIME *out_mtime, bool *out_not_found,
                                char *err_buf, size_t err_cap) {
    if (out_not_found) *out_not_found = false;
    mp_buf_clear(out);

    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            if (out_not_found) *out_not_found = true;
        }
        set_win32_err(err_buf, err_cap, "Failed to open file for reading", e);
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileInformationByHandle(h, &info)) {
        if (out_mtime) *out_mtime = info.ftLastWriteTime;
        uint64_t fsize = ((uint64_t)info.nFileSizeHigh << 32) | (uint64_t)info.nFileSizeLow;
        if (fsize > 256u * 1024u * 1024u) {
            CloseHandle(h);
            set_err(err_buf, err_cap, "File exceeds 256 MiB safety limit");
            return false;
        }
        if (fsize > 0 && !mp_buf_reserve(out, (size_t)fsize)) {
            CloseHandle(h);
            set_err(err_buf, err_cap, "Out of memory reading file");
            return false;
        }
    }

    uint8_t chunk[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, chunk, (DWORD)sizeof(chunk), &got, NULL)) {
            DWORD e = GetLastError();
            CloseHandle(h);
            mp_buf_clear(out);
            set_win32_err(err_buf, err_cap, "Failed reading file", e);
            return false;
        }
        if (got == 0) break;
        if (!mp_buf_push_bytes(out, chunk, (size_t)got)) {
            CloseHandle(h);
            mp_buf_clear(out);
            set_err(err_buf, err_cap, "Out of memory reading file");
            return false;
        }
    }
    CloseHandle(h);
    return !out->oom;
}

/* ============================================================================
 * Portable Runtime Profile
 * ============================================================================ */

bool mp_resolve_runtime_profile(const wchar_t *exe_path, MpRuntimeProfile *out,
                                char *err_buf, size_t err_cap) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    wchar_t exe_buf[MP_RECOVERY_MAX_PATH];
    if (exe_path && exe_path[0]) {
        if (!wpath_copy(exe_buf, MP_RECOVERY_MAX_PATH, exe_path)) {
            set_err(err_buf, err_cap, "Executable path too long");
            return false;
        }
    } else {
        DWORD n = GetModuleFileNameW(NULL, exe_buf, MP_RECOVERY_MAX_PATH);
        if (n == 0 || n >= MP_RECOVERY_MAX_PATH) {
            set_err(err_buf, err_cap, "Failed to query executable path");
            return false;
        }
    }

    wchar_t exe_dir[MP_RECOVERY_MAX_PATH];
    wpath_dirname(exe_buf, exe_dir, MP_RECOVERY_MAX_PATH);

    wchar_t marker_path[MP_RECOVERY_MAX_PATH];
    if (!wpath_join(marker_path, MP_RECOVERY_MAX_PATH, exe_dir, L"markpad-portable.json")) {
        set_err(err_buf, err_cap, "Portable marker path too long");
        return false;
    }

    DWORD marker_attr = GetFileAttributesW(marker_path);
    if (marker_attr != INVALID_FILE_ATTRIBUTES && !(marker_attr & FILE_ATTRIBUTE_DIRECTORY)) {
        MpBuf raw;
        mp_buf_init(&raw);
        if (!read_raw_file_bytes(marker_path, &raw, NULL, NULL, err_buf, err_cap)) {
            mp_buf_free(&raw);
            return false;
        }
        const char *p = raw.data ? raw.data : "";
        size_t n = raw.len;
        /* Strip leading UTF-8 BOM (e.g., PowerShell 5.1 Set-Content -Encoding UTF8) */
        if (n >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) {
            p += 3;
            n -= 3;
        }
        MpJson *cfg = mp_json_parse(p, n);
        mp_buf_free(&raw);
        if (!cfg || cfg->type != MP_JSON_OBJECT) {
            mp_json_free(cfg);
            set_err(err_buf, err_cap,
                    "The portable configuration is invalid. Restore markpad-portable.json from the portable ZIP.");
            return false;
        }
        const MpJson *fmt = mp_json_object_get(cfg, "format");
        const MpJson *pid = mp_json_object_get(cfg, "productId");
        bool valid = fmt && fmt->type == MP_JSON_NUMBER && fmt->u.num == 1.0 &&
                     pid && pid->type == MP_JSON_STRING &&
                     pid->u.str.len == strlen("com.markpad.editor") &&
                     memcmp(pid->u.str.ptr, "com.markpad.editor", pid->u.str.len) == 0;
        mp_json_free(cfg);
        if (!valid) {
            set_err(err_buf, err_cap,
                    "The portable configuration is invalid. Restore markpad-portable.json from the portable ZIP.");
            return false;
        }

        if (!wpath_join(out->data_dir, MP_RECOVERY_MAX_PATH, exe_dir, L"data") ||
            !wpath_join(out->recovery_dir, MP_RECOVERY_MAX_PATH, out->data_dir, L"recovery-v1")) {
            set_err(err_buf, err_cap, "Portable data path too long");
            return false;
        }
        if (!ensure_dir_recursive(out->data_dir)) {
            set_err(err_buf, err_cap, "Portable data directory could not be created");
            return false;
        }
        /* Verify writable via probe temp file */
        wchar_t probe[MP_RECOVERY_MAX_PATH];
        char uuid[40];
        generate_uuid_v4(uuid);
        uint16_t *wuuid = mp_utf8_to_utf16(uuid, strlen(uuid), NULL);
        if (wuuid) {
            wchar_t leaf[64];
            swprintf(leaf, 64, L".markpad-probe-%ls.tmp", (const wchar_t *)wuuid);
            free(wuuid);
            if (wpath_join(probe, MP_RECOVERY_MAX_PATH, out->data_dir, leaf)) {
                HANDLE hp = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
                if (hp == INVALID_HANDLE_VALUE) {
                    set_win32_err(err_buf, err_cap, "Portable data directory is not writable", GetLastError());
                    return false;
                }
                CloseHandle(hp);
            }
        }
        out->is_portable = true;
        return true;
    }

    /* Non-portable: WinXP-safe SHGetFolderPathW(CSIDL_APPDATA) */
    wchar_t appdata[MAX_PATH];
    HRESULT hr = SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, SHGFP_TYPE_CURRENT, appdata);
    if (FAILED(hr) || !appdata[0]) {
        set_err(err_buf, err_cap, "Failed to resolve APPDATA directory");
        return false;
    }
    if (!wpath_join(out->data_dir, MP_RECOVERY_MAX_PATH, appdata, L"Markpad") ||
        !wpath_join(out->recovery_dir, MP_RECOVERY_MAX_PATH, out->data_dir, L"recovery-v1")) {
        set_err(err_buf, err_cap, "Profile path too long");
        return false;
    }
    out->is_portable = false;
    return true;
}

/* ============================================================================
 * Strict UTF-8 Atomic File I/O & Fingerprinting
 * ============================================================================ */

bool mp_file_fingerprint(const wchar_t *wpath, MpFileFingerprint *out,
                         char *err_buf, size_t err_cap) {
    if (!wpath || !out) return false;
    memset(out, 0, sizeof(*out));
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    MpBuf raw;
    mp_buf_init(&raw);
    FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    bool not_found = false;
    if (!read_raw_file_bytes(wpath, &raw, &ft, &not_found, err_buf, err_cap)) {
        mp_buf_free(&raw);
        if (not_found) {
            if (err_buf && err_cap > 0) err_buf[0] = '\0';
            out->exists = false;
            return true;
        }
        return false;
    }
    mp_sha256_hex(raw.data ? raw.data : "", raw.len, out->hash);
    out->size     = (uint64_t)raw.len;
    out->mtime_ms = filetime_to_unix_ms(ft);
    out->exists   = true;
    mp_buf_free(&raw);
    return true;
}

bool mp_read_utf8_file(const wchar_t *wpath, MpBuf *out_text,
                       MpFileFingerprint *out_fp, char *err_buf, size_t err_cap) {
    if (!wpath || !out_text) return false;
    mp_buf_clear(out_text);
    if (out_fp) memset(out_fp, 0, sizeof(*out_fp));
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    FILETIME ft;
    memset(&ft, 0, sizeof(ft));
    if (!read_raw_file_bytes(wpath, out_text, &ft, NULL, err_buf, err_cap)) {
        return false;
    }

    const uint8_t *bytes = (const uint8_t *)(out_text->data ? out_text->data : "");
    size_t len = out_text->len;

    /* Reject UTF-16 BOMs or NUL bytes explicitly */
    if (len >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) ||
                     (bytes[0] == 0xFE && bytes[1] == 0xFF))) {
        mp_buf_clear(out_text);
        set_err(err_buf, err_cap,
                "This file uses UTF-16 encoding. Convert it to UTF-8 before opening it in Markpad.");
        return false;
    }
    if (len > 0 && memchr(bytes, 0, len) != NULL) {
        mp_buf_clear(out_text);
        set_err(err_buf, err_cap,
                "This file contains NUL bytes and may use UTF-16 or a binary format. Convert it to UTF-8 before opening it in Markpad.");
        return false;
    }
    if (!mp_utf8_validate(bytes, len)) {
        mp_buf_clear(out_text);
        set_err(err_buf, err_cap,
                "This file is not valid UTF-8 text. Convert it to UTF-8 before opening it in Markpad; the original file has not been changed.");
        return false;
    }

    if (out_fp) {
        mp_sha256_hex(bytes, len, out_fp->hash);
        out_fp->size     = (uint64_t)len;
        out_fp->mtime_ms = filetime_to_unix_ms(ft);
        out_fp->exists   = true;
    }
    return true;
}

bool mp_write_utf8_file_atomic(const wchar_t *wpath, const char *text, size_t len,
                               MpFileFingerprint *out_fp, char *err_buf, size_t err_cap) {
    if (!wpath) return false;
    if (!text) { text = ""; len = 0; }
    if (out_fp) memset(out_fp, 0, sizeof(*out_fp));
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    wchar_t dir[MP_RECOVERY_MAX_PATH];
    wpath_dirname(wpath, dir, MP_RECOVERY_MAX_PATH);
    const wchar_t *base = wpath_basename(wpath);

    char uuid[40];
    generate_uuid_v4(uuid);
    uint16_t *wuuid = mp_utf8_to_utf16(uuid, strlen(uuid), NULL);
    if (!wuuid) {
        set_err(err_buf, err_cap, "Out of memory building temp filename");
        return false;
    }

    wchar_t tmp_leaf[MP_RECOVERY_MAX_PATH];
    int sw = swprintf(tmp_leaf, MP_RECOVERY_MAX_PATH, L".%ls.markpad-%ls.tmp",
                      base, (const wchar_t *)wuuid);
    free(wuuid);
    if (sw < 0 || (size_t)sw >= MP_RECOVERY_MAX_PATH) {
        set_err(err_buf, err_cap, "Temporary file name too long");
        return false;
    }

    wchar_t tmp_path[MP_RECOVERY_MAX_PATH];
    if (dir[0]) {
        if (!wpath_join(tmp_path, MP_RECOVERY_MAX_PATH, dir, tmp_leaf)) {
            set_err(err_buf, err_cap, "Temporary file path too long");
            return false;
        }
    } else {
        if (!wpath_copy(tmp_path, MP_RECOVERY_MAX_PATH, tmp_leaf)) {
            set_err(err_buf, err_cap, "Temporary file path too long");
            return false;
        }
    }

    HANDLE h = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        set_win32_err(err_buf, err_cap, "Failed to create temporary file", GetLastError());
        return false;
    }

    size_t written_total = 0;
    while (written_total < len) {
        size_t rem = len - written_total;
        DWORD chunk = rem > 0x40000000u ? 0x40000000u : (DWORD)rem;
        DWORD wrote = 0;
        if (!WriteFile(h, text + written_total, chunk, &wrote, NULL) || wrote == 0) {
            DWORD e = GetLastError();
            CloseHandle(h);
            DeleteFileW(tmp_path);
            set_win32_err(err_buf, err_cap, "Failed writing temporary file", e);
            return false;
        }
        written_total += (size_t)wrote;
    }

    if (!FlushFileBuffers(h)) {
        DWORD e = GetLastError();
        CloseHandle(h);
        DeleteFileW(tmp_path);
        set_win32_err(err_buf, err_cap, "Failed flushing temporary file to disk", e);
        return false;
    }
    CloseHandle(h);

    /* Atomic replace with bounded retry for brief Windows AV/indexer locks. */
    BOOL moved = FALSE;
    DWORD last_err = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        moved = MoveFileExW(tmp_path, wpath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (moved) break;
        last_err = GetLastError();
        if (last_err != ERROR_ACCESS_DENIED &&
            last_err != ERROR_SHARING_VIOLATION &&
            last_err != ERROR_LOCK_VIOLATION) {
            break;
        }
        Sleep((DWORD)(25 * (attempt + 1)));
    }
    if (!moved) {
        DeleteFileW(tmp_path);
        set_win32_err(err_buf, err_cap, "Failed to atomically replace target file", last_err);
        return false;
    }

    if (out_fp) {
        mp_sha256_hex(text, len, out_fp->hash);
        out_fp->size   = (uint64_t)len;
        out_fp->exists = true;
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) {
            out_fp->mtime_ms = filetime_to_unix_ms(fad.ftLastWriteTime);
        }
    }
    return true;
}

/* ============================================================================
 * Excerpt Computation (1:1 parity with desktop/recovery.cjs computeExcerpt)
 * ============================================================================ */

static bool is_excerpt_escapable(char c) {
    return c == '\\' || c == '_' || c == '*' || c == '[' || c == ']' ||
           c == '`' || c == '#' || c == '>' || c == '-';
}

static bool is_under_delim_before(char c) {
    return isspace((unsigned char)c) || c == '(';
}

static bool is_under_delim_after(char c) {
    return isspace((unsigned char)c) || c == ')' || c == '.' || c == ',' ||
           c == '!' || c == '?' || c == ':' || c == ';';
}

static bool clean_excerpt_text(const char *raw, size_t raw_len, MpBuf *out) {
    mp_buf_clear(out);
    if (!raw || raw_len == 0) return true;

    /* Parallel char + escaped-flag arrays (bounded <= 4096 bytes) */
    size_t cap = raw_len + 1;
    char *buf1 = (char *)malloc(cap);
    uint8_t *esc1 = (uint8_t *)calloc(cap, 1);
    char *buf2 = (char *)malloc(cap);
    uint8_t *esc2 = (uint8_t *)calloc(cap, 1);
    if (!buf1 || !esc1 || !buf2 || !esc2) {
        free(buf1); free(esc1); free(buf2); free(esc2);
        return false;
    }

    /* Step 1: Strip NULs and unescape \([\\_*[\]`#>-]), marking escaped positions. */
    size_t n1 = 0;
    for (size_t i = 0; i < raw_len; ) {
        if (raw[i] == '\0') { i++; continue; }
        if (raw[i] == '\\' && i + 1 < raw_len && is_excerpt_escapable(raw[i + 1])) {
            buf1[n1] = raw[i + 1];
            esc1[n1] = 1;
            n1++;
            i += 2;
            continue;
        }
        buf1[n1] = raw[i++];
        esc1[n1] = 0;
        n1++;
    }

    /* Step 2: Replace unescaped [label](url) with label */
    size_t n2 = 0;
    for (size_t i = 0; i < n1; ) {
        if (buf1[i] == '[' && !esc1[i]) {
            size_t j = i + 1;
            while (j < n1 && !(buf1[j] == ']' && !esc1[j])) j++;
            if (j > i + 1 && j + 1 < n1 && buf1[j] == ']' && !esc1[j] &&
                buf1[j + 1] == '(' && !esc1[j + 1]) {
                size_t k = j + 2;
                while (k < n1 && !(buf1[k] == ')' && !esc1[k])) k++;
                if (k < n1 && buf1[k] == ')') {
                    for (size_t m = i + 1; m < j; m++) {
                        buf2[n2] = buf1[m];
                        esc2[n2] = esc1[m];
                        n2++;
                    }
                    i = k + 1;
                    continue;
                }
            }
        }
        buf2[n2] = buf1[i];
        esc2[n2] = esc1[i];
        n2++;
        i++;
    }

    /* Step 3: Strip boundary unescaped '_' runs and unescaped [#*>`] -> ' ' */
    for (size_t i = 0; i < n2; ) {
        if (buf2[i] == '_' && !esc2[i]) {
            size_t j = i;
            while (j < n2 && buf2[j] == '_' && !esc2[j]) j++;
            bool start_bound = (i == 0) || is_under_delim_before(buf2[i - 1]);
            bool end_bound   = (j == n2) || is_under_delim_after(buf2[j]);
            if (start_bound || end_bound) {
                for (size_t k = i; k < j; k++) buf2[k] = ' ';
            }
            i = j;
            continue;
        }
        if (!esc2[i] && (buf2[i] == '#' || buf2[i] == '*' || buf2[i] == '>' || buf2[i] == '`')) {
            buf2[i] = ' ';
        }
        i++;
    }

    /* Step 4: Collapse whitespace, trim, truncate to <= 140 UTF-8 codepoints */
    bool prev_space = true;
    size_t cp_count = 0;
    size_t pos = 0;
    while (pos < n2 && cp_count < MP_EXCERPT_MAX_CHARS) {
        size_t next_pos = pos;
        uint32_t cp = mp_utf8_next(buf2, n2, &next_pos);
        bool is_ws = (cp <= 32 && (cp == 32 || (cp >= 9 && cp <= 13))) || cp == 0x00A0 || cp == 0xFEFF;
        if (is_ws) {
            if (!prev_space) {
                mp_buf_push_char(out, ' ');
                cp_count++;
                prev_space = true;
            }
        } else {
            mp_buf_push_bytes(out, buf2 + pos, next_pos - pos);
            cp_count++;
            prev_space = false;
        }
        pos = next_pos;
    }
    while (out->len > 0 && out->data[out->len - 1] == ' ') {
        out->len--;
        out->data[out->len] = '\0';
    }

    free(buf1); free(esc1); free(buf2); free(esc2);
    return !out->oom;
}

static bool match_wb_marker(const char *s, size_t len, size_t pos, const char *which, size_t *out_end) {
    /* Matches <!-- \s* markpad:workbook:v[12]:(start|end) \s* --> case-insensitively */
    if (pos + 4 > len || memcmp(s + pos, "<!--", 4) != 0) return false;
    size_t p = pos + 4;
    while (p < len && isspace((unsigned char)s[p])) p++;
    static const char PFX[] = "markpad:workbook:v";
    const size_t pfx_len = sizeof(PFX) - 1;
    if (p + pfx_len + 2 > len || mp_ascii_ncasecmp(s + p, PFX, pfx_len) != 0) return false;
    p += pfx_len;
    if (s[p] != '1' && s[p] != '2') return false;
    p++;
    if (s[p] != ':') return false;
    p++;
    size_t wlen = strlen(which);
    if (p + wlen > len || mp_ascii_ncasecmp(s + p, which, wlen) != 0) return false;
    p += wlen;
    while (p < len && isspace((unsigned char)s[p])) p++;
    if (p + 3 > len || memcmp(s + p, "-->", 3) != 0) return false;
    if (out_end) *out_end = p + 3;
    return true;
}

static bool strip_comments_buf(const char *s, size_t len, bool strip_workbook_section, MpBuf *out) {
    mp_buf_clear(out);
    size_t i = 0;
    while (i < len) {
        if (strip_workbook_section && s[i] == '<') {
            size_t m_end = 0;
            if (match_wb_marker(s, len, i, "start", &m_end)) {
                mp_buf_push_char(out, ' ');
                size_t j = m_end;
                bool found_end = false;
                while (j < len) {
                    size_t e_end = 0;
                    if (s[j] == '<' && match_wb_marker(s, len, j, "end", &e_end)) {
                        i = e_end;
                        found_end = true;
                        break;
                    }
                    j++;
                }
                if (!found_end) break;
                continue;
            }
        }
        if (s[i] == '<' && i + 3 < len && memcmp(s + i, "<!--", 4) == 0) {
            mp_buf_push_char(out, ' ');
            size_t j = i + 4;
            while (j + 2 < len && !(s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>')) j++;
            i = (j + 2 < len) ? j + 3 : len;
            continue;
        }
        mp_buf_push_char(out, s[i++]);
    }
    return !out->oom;
}

bool mp_recovery_compute_excerpt(const char *markdown, size_t len, MpBuf *out) {
    if (!out) return false;
    mp_buf_clear(out);
    if (!markdown || len == 0) return true;

    /* Clamp strictly to first 4096 bytes without splitting a multi-byte UTF-8 char */
    size_t head_len = len > MP_EXCERPT_SCAN_LIMIT ? MP_EXCERPT_SCAN_LIMIT : len;
    if (head_len < len) {
        while (head_len > 0 && ((uint8_t)markdown[head_len] & 0xC0) == 0x80) head_len--;
    }
    const char *head = markdown;
    if (head_len >= 3 && (uint8_t)head[0] == 0xEF && (uint8_t)head[1] == 0xBB && (uint8_t)head[2] == 0xBF) {
        head += 3;
        head_len -= 3;
    }

    MpBuf stripped;
    mp_buf_init(&stripped);
    if (!strip_comments_buf(head, head_len, true, &stripped) ||
        !clean_excerpt_text(stripped.data ? stripped.data : "", stripped.len, out)) {
        mp_buf_free(&stripped);
        return false;
    }
    if (out->len > 0) {
        mp_buf_free(&stripped);
        return true;
    }
    /* Fallback: comments-only strip */
    if (!strip_comments_buf(head, head_len, false, &stripped) ||
        !clean_excerpt_text(stripped.data ? stripped.data : "", stripped.len, out)) {
        mp_buf_free(&stripped);
        return false;
    }
    mp_buf_free(&stripped);
    return true;
}

static void truncate_utf8_with_ellipsis(MpBuf *buf, size_t max_cps) {
    if (!buf || !buf->data || buf->len == 0) return;
    size_t pos = 0, cp_count = 0, cut_pos = buf->len;
    bool truncated = false;
    while (pos < buf->len) {
        size_t next = pos;
        (void)mp_utf8_next(buf->data, buf->len, &next);
        if (cp_count == max_cps) {
            cut_pos = pos;
            truncated = true;
            break;
        }
        cp_count++;
        pos = next;
    }
    if (truncated) {
        while (cut_pos > 0 && buf->data[cut_pos - 1] == ' ') cut_pos--;
        buf->len = cut_pos;
        buf->data[cut_pos] = '\0';
        mp_buf_push_cstr(buf, "\xE2\x80\xA6");
    }
}

bool mp_recovery_compute_draft_title(const char *markdown, size_t len, MpBuf *out) {
    if (!out) return false;
    mp_buf_clear(out);
    if (!markdown || len == 0) return true;

    size_t head_len = len > MP_EXCERPT_SCAN_LIMIT ? MP_EXCERPT_SCAN_LIMIT : len;
    if (head_len < len) {
        while (head_len > 0 && ((uint8_t)markdown[head_len] & 0xC0) == 0x80) head_len--;
    }
    const char *head = markdown;
    if (head_len >= 3 && (uint8_t)head[0] == 0xEF && (uint8_t)head[1] == 0xBB && (uint8_t)head[2] == 0xBF) {
        head += 3;
        head_len -= 3;
    }

    MpBuf stripped;
    mp_buf_init(&stripped);
    if (!strip_comments_buf(head, head_len, true, &stripped)) {
        mp_buf_free(&stripped);
        return false;
    }

    const char *s = stripped.data ? stripped.data : "";
    size_t n = stripped.len;
    size_t i = 0;
    while (i < n) {
        size_t ls = i;
        while (i < n && s[i] != '\n' && s[i] != '\r') i++;
        size_t le = i;
        if (i < n && s[i] == '\r' && i + 1 < n && s[i + 1] == '\n') i += 2;
        else if (i < n) i++;

        /* Skip leading whitespace */
        while (ls < le && (s[ls] == ' ' || s[ls] == '\t')) ls++;
        while (le > ls && (s[le - 1] == ' ' || s[le - 1] == '\t')) le--;
        if (ls >= le) continue;

        /* Skip pure code fences (``` or ~~~) and horizontal rules (--- / *** / ___) */
        if ((le - ls >= 3) && (s[ls] == '`' || s[ls] == '~')) {
            size_t k = ls;
            while (k < le && s[k] == s[ls]) k++;
            if (k - ls >= 3) continue;
        }
        {
            bool only_hr = true;
            char hc = s[ls];
            if (hc == '-' || hc == '*' || hc == '_') {
                size_t cnt = 0;
                for (size_t k = ls; k < le; k++) {
                    if (s[k] == hc) cnt++;
                    else if (s[k] != ' ' && s[k] != '\t') { only_hr = false; break; }
                }
                if (only_hr && cnt >= 3) continue;
            }
        }

        /* Strip common leading list/task/quote/heading prefixes before cleaning */
        size_t p = ls;
        while (p < le && (s[p] == '#' || s[p] == '>' || s[p] == ' ' || s[p] == '\t')) p++;
        if (p < le && (s[p] == '-' || s[p] == '*' || s[p] == '+') &&
            (p + 1 == le || s[p + 1] == ' ' || s[p + 1] == '\t')) {
            p = (p + 1 < le) ? (p + 2) : le;
            while (p < le && (s[p] == ' ' || s[p] == '\t')) p++;
            if (p + 3 <= le && s[p] == '[' && (s[p + 1] == ' ' || s[p + 1] == 'x' || s[p + 1] == 'X') && s[p + 2] == ']') {
                p += 3;
                while (p < le && (s[p] == ' ' || s[p] == '\t')) p++;
            }
        } else {
            size_t d = p;
            while (d < le && s[d] >= '0' && s[d] <= '9') d++;
            if (d > p && d < le && (s[d] == '.' || s[d] == ')') &&
                (d + 1 == le || s[d + 1] == ' ' || s[d + 1] == '\t')) {
                p = (d + 1 < le) ? (d + 2) : le;
                while (p < le && (s[p] == ' ' || s[p] == '\t')) p++;
            }
        }

        if (p < le) {
            if (!clean_excerpt_text(s + p, le - p, out)) {
                mp_buf_free(&stripped);
                return false;
            }
            if (out->len > 0) {
                truncate_utf8_with_ellipsis(out, 42);
                mp_buf_free(&stripped);
                return !out->oom;
            }
        }
    }

    mp_buf_free(&stripped);
    /* Fallback to cleaned excerpt capped at 42 codepoints */
    if (!mp_recovery_compute_excerpt(markdown, len, out)) return false;
    truncate_utf8_with_ellipsis(out, 42);
    return !out->oom;
}

/* ============================================================================
 * Recovery Store Memory Management & Canonical Path Normalization
 * ============================================================================ */

void mp_recovery_meta_free(MpRecoveryMeta *meta) {
    if (!meta) return;
    free(meta->name);
    free(meta->path);
    free(meta->excerpt);
    free(meta->draft_title);
    memset(meta, 0, sizeof(*meta));
}

void mp_recovery_entry_free(MpRecoveryEntry *entry) {
    if (!entry) return;
    mp_recovery_meta_free(&entry->meta);
    free(entry->markdown);
    memset(entry, 0, sizeof(*entry));
}

void mp_recovery_list_free(MpRecoveryListItem *items, size_t count) {
    if (!items) return;
    for (size_t i = 0; i < count; i++) {
        free(items[i].name);
        free(items[i].path);
        free(items[i].excerpt);
        free(items[i].draft_title);
    }
    free(items);
}

void mp_crashed_drafts_free(MpCrashedDraft *items, size_t count) {
    if (!items) return;
    for (size_t i = 0; i < count; i++) {
        free(items[i].title);
        free(items[i].excerpt);
    }
    free(items);
}

void mp_recovery_store_init_empty(MpRecoveryStore *store) {
    if (!store) return;
    memset(store, 0, sizeof(*store));
    snprintf(store->theme, sizeof(store->theme), "system");
}

void mp_recovery_store_free(MpRecoveryStore *store) {
    if (!store) return;
    for (size_t i = 0; i < store->slot_count; i++) {
        mp_recovery_meta_free(&store->slots[i].meta);
        free(store->slots[i].markdown);
    }
    free(store->slots);
    for (size_t i = 0; i < store->warning_count; i++) {
        free(store->warnings[i]);
    }
    free(store->warnings);
    memset(store, 0, sizeof(*store));
}

static bool clone_meta(const MpRecoveryMeta *src, MpRecoveryMeta *dst) {
    memset(dst, 0, sizeof(*dst));
    memcpy(dst->id, src->id, sizeof(dst->id));
    dst->name = mp_strdup(src->name ? src->name : "Untitled");
    if (!dst->name) return false;
    if (src->path) {
        dst->path = mp_strdup(src->path);
        if (!dst->path) { mp_recovery_meta_free(dst); return false; }
    }
    dst->dirty = src->dirty;
    memcpy(dst->mode, src->mode, sizeof(dst->mode));
    memcpy(dst->created_at, src->created_at, sizeof(dst->created_at));
    memcpy(dst->updated_at, src->updated_at, sizeof(dst->updated_at));
    dst->closed = src->closed;
    dst->has_fingerprint = src->has_fingerprint;
    dst->disk_fingerprint = src->disk_fingerprint;
    dst->excerpt = mp_strdup(src->excerpt ? src->excerpt : "");
    if (!dst->excerpt) { mp_recovery_meta_free(dst); return false; }
    dst->draft_title = mp_strdup(src->draft_title ? src->draft_title : "");
    if (!dst->draft_title) { mp_recovery_meta_free(dst); return false; }
    dst->size = src->size;
    return true;
}

static bool is_untouched_empty_meta(const MpRecoveryMeta *meta) {
    return meta && meta->path == NULL && !meta->dirty && meta->size == 0;
}

bool mp_is_reusable_blank_doc(const MpRecoveryMeta *meta) {
    return meta && meta->name && strcmp(meta->name, "Untitled") == 0 &&
           meta->path == NULL && !meta->dirty && meta->size == 0;
}

static char *canonical_path_key(const char *utf8_path) {
    if (!utf8_path || !utf8_path[0]) return NULL;
    size_t wlen = 0;
    uint16_t *wp = mp_utf8_to_utf16(utf8_path, strlen(utf8_path), &wlen);
    if (!wp) return NULL;

    wchar_t full[MP_RECOVERY_MAX_PATH];
    DWORD n = GetFullPathNameW((const wchar_t *)wp, MP_RECOVERY_MAX_PATH, full, NULL);
    free(wp);

    const wchar_t *src = (n > 0 && n < MP_RECOVERY_MAX_PATH) ? full : NULL;
    if (!src) {
        /* Fallback: ASCII lowercase + normalize slashes */
        size_t len = strlen(utf8_path);
        char *out = mp_strdup_n(utf8_path, len);
        if (!out) return NULL;
        for (size_t i = 0; i < len; i++) {
            if (out[i] == '/') out[i] = '\\';
            else out[i] = (char)tolower((unsigned char)out[i]);
        }
        return out;
    }

    size_t flen = wcslen(src);
    wchar_t *lower = (wchar_t *)malloc((flen + 1) * sizeof(wchar_t));
    if (!lower) return NULL;
    for (size_t i = 0; i < flen; i++) {
        wchar_t c = src[i];
        if (c == L'/') c = L'\\';
        lower[i] = (wchar_t)towlower(c);
    }
    /* Strip trailing backslash unless drive root "c:\" */
    while (flen > 3 && lower[flen - 1] == L'\\') flen--;
    lower[flen] = L'\0';

    char *u8 = mp_utf16_to_utf8((const uint16_t *)lower, flen, NULL);
    free(lower);
    return u8;
}

static bool store_push_warning(MpRecoveryStore *store, const char *msg) {
    if (store->warning_count == store->warning_cap) {
        size_t next = store->warning_cap ? store->warning_cap * 2 : 8;
        char **p = (char **)realloc(store->warnings, next * sizeof(char *));
        if (!p) return false;
        store->warnings    = p;
        store->warning_cap = next;
    }
    char *copy = mp_strdup(msg);
    if (!copy) return false;
    store->warnings[store->warning_count++] = copy;
    return true;
}

static bool record_file_wpath(const MpRecoveryStore *store, const char *id, bool bak,
                              wchar_t out[MP_RECOVERY_MAX_PATH]) {
    wchar_t leaf[64];
    uint16_t *wid = mp_utf8_to_utf16(id, strlen(id), NULL);
    if (!wid) return false;
    swprintf(leaf, 64, bak ? L"%ls.json.bak" : L"%ls.json", (const wchar_t *)wid);
    free(wid);
    return wpath_join(out, MP_RECOVERY_MAX_PATH, store->directory, leaf);
}

static void unlink_record_files(const MpRecoveryStore *store, const char *id) {
    wchar_t p[MP_RECOVERY_MAX_PATH];
    if (record_file_wpath(store, id, true, p))  DeleteFileW(p);
    if (record_file_wpath(store, id, false, p)) DeleteFileW(p);
}

static bool rec_json_set_own(MpJson *obj, const char *key, MpJson *val) {
    if (!val) return false;
    if (!mp_json_object_set(obj, key, val)) {
        mp_json_free(val);
        return false;
    }
    return true;
}

static MpJson *serialize_record_json(const MpRecoveryMeta *meta, const char *markdown, size_t md_len) {
    MpJson *obj = mp_json_new_object();
    if (!obj) return NULL;
    const char *nm = meta->name ? meta->name : "Untitled";
    const char *ex = meta->excerpt ? meta->excerpt : "";
    if (!rec_json_set_own(obj, "version",   mp_json_new_number(1.0)) ||
        !rec_json_set_own(obj, "id",        mp_json_new_string(meta->id, strlen(meta->id))) ||
        !rec_json_set_own(obj, "name",      mp_json_new_string(nm, strlen(nm))) ||
        !rec_json_set_own(obj, "path",      meta->path ? mp_json_new_string(meta->path, strlen(meta->path)) : mp_json_new_null()) ||
        !rec_json_set_own(obj, "dirty",     mp_json_new_bool(meta->dirty)) ||
        !rec_json_set_own(obj, "mode",      mp_json_new_string(meta->mode, strlen(meta->mode))) ||
        !rec_json_set_own(obj, "createdAt", mp_json_new_string(meta->created_at, strlen(meta->created_at))) ||
        !rec_json_set_own(obj, "updatedAt", mp_json_new_string(meta->updated_at, strlen(meta->updated_at))) ||
        !rec_json_set_own(obj, "closed",    mp_json_new_bool(meta->closed))) {
        mp_json_free(obj);
        return NULL;
    }
    if (meta->has_fingerprint) {
        MpJson *fp = mp_json_new_object();
        if (!fp ||
            !rec_json_set_own(fp, "hash",    mp_json_new_string(meta->disk_fingerprint.hash, strlen(meta->disk_fingerprint.hash))) ||
            !rec_json_set_own(fp, "size",    mp_json_new_number((double)meta->disk_fingerprint.size)) ||
            !rec_json_set_own(fp, "mtimeMs", mp_json_new_number(meta->disk_fingerprint.mtime_ms)) ||
            !rec_json_set_own(obj, "diskFingerprint", fp)) {
            mp_json_free(fp);
            mp_json_free(obj);
            return NULL;
        }
    } else if (!rec_json_set_own(obj, "diskFingerprint", mp_json_new_null())) {
        mp_json_free(obj);
        return NULL;
    }
    if (!rec_json_set_own(obj, "excerpt",  mp_json_new_string(ex, strlen(ex))) ||
        !rec_json_set_own(obj, "size",     mp_json_new_number((double)md_len)) ||
        !rec_json_set_own(obj, "markdown", mp_json_new_string(markdown ? markdown : "", md_len))) {
        mp_json_free(obj);
        return NULL;
    }
    return obj;
}

static bool write_record_file(const MpRecoveryStore *store, const MpRecoveryMeta *meta,
                              const char *markdown, size_t md_len, bool bak,
                              char *err_buf, size_t err_cap) {
    wchar_t wpath[MP_RECOVERY_MAX_PATH];
    if (!record_file_wpath(store, meta->id, bak, wpath)) {
        set_err(err_buf, err_cap, "Recovery record path too long");
        return false;
    }
    MpJson *j = serialize_record_json(meta, markdown, md_len);
    if (!j) {
        set_err(err_buf, err_cap, "Out of memory serializing recovery record");
        return false;
    }
    MpBuf json_buf;
    mp_buf_init(&json_buf);
    bool ok = mp_json_stringify(j, &json_buf, 0);
    mp_json_free(j);
    if (!ok) {
        mp_buf_free(&json_buf);
        set_err(err_buf, err_cap, "Out of memory writing JSON");
        return false;
    }
    ok = mp_write_utf8_file_atomic(wpath, json_buf.data ? json_buf.data : "", json_buf.len,
                                   NULL, err_buf, err_cap);
    mp_buf_free(&json_buf);
    return ok;
}

static bool parse_and_validate_record(const char *json_text, size_t json_len, const char *expected_id,
                                      MpRecoveryMeta *out_meta, char **out_md, size_t *out_md_len) {
    if (json_len >= 3 && (uint8_t)json_text[0] == 0xEF &&
        (uint8_t)json_text[1] == 0xBB && (uint8_t)json_text[2] == 0xBF) {
        json_text += 3;
        json_len  -= 3;
    }
    MpJson *j = mp_json_parse(json_text, json_len);
    if (!j || j->type != MP_JSON_OBJECT) { mp_json_free(j); return false; }

    const MpJson *ver  = mp_json_object_get(j, "version");
    const MpJson *id   = mp_json_object_get(j, "id");
    const MpJson *name = mp_json_object_get(j, "name");
    const MpJson *path = mp_json_object_get(j, "path");
    const MpJson *md   = mp_json_object_get(j, "markdown");
    const MpJson *drt  = mp_json_object_get(j, "dirty");
    const MpJson *upd  = mp_json_object_get(j, "updatedAt");

    bool valid = ver && ver->type == MP_JSON_NUMBER && ver->u.num == 1.0 &&
                 id && id->type == MP_JSON_STRING && id->u.str.len == 36 &&
                 strlen(id->u.str.ptr) == id->u.str.len &&
                 strcmp(id->u.str.ptr, expected_id) == 0 &&
                 is_valid_uuid_str(id->u.str.ptr) &&
                 md && md->type == MP_JSON_STRING &&
                 name && name->type == MP_JSON_STRING && strlen(name->u.str.ptr) == name->u.str.len &&
                 drt && drt->type == MP_JSON_BOOL &&
                 path && (path->type == MP_JSON_NULL || (path->type == MP_JSON_STRING && strlen(path->u.str.ptr) == path->u.str.len)) &&
                 upd && upd->type == MP_JSON_STRING && strlen(upd->u.str.ptr) == upd->u.str.len;

    if (!valid) { mp_json_free(j); return false; }

    if (out_meta) {
        memset(out_meta, 0, sizeof(*out_meta));
        snprintf(out_meta->id, sizeof(out_meta->id), "%s", expected_id);
        out_meta->name  = mp_strdup_n(name->u.str.ptr, name->u.str.len);
        out_meta->path  = (path->type == MP_JSON_STRING) ? mp_strdup_n(path->u.str.ptr, path->u.str.len) : NULL;
        out_meta->dirty = drt->u.b;

        const MpJson *mode = mp_json_object_get(j, "mode");
        if (mode && mode->type == MP_JSON_STRING && strcmp(mode->u.str.ptr, "raw") == 0) {
            snprintf(out_meta->mode, sizeof(out_meta->mode), "raw");
        } else {
            snprintf(out_meta->mode, sizeof(out_meta->mode), "formatted");
        }

        const MpJson *crt = mp_json_object_get(j, "createdAt");
        snprintf(out_meta->updated_at, sizeof(out_meta->updated_at), "%s", upd->u.str.ptr);
        snprintf(out_meta->created_at, sizeof(out_meta->created_at), "%s",
                 (crt && crt->type == MP_JSON_STRING) ? crt->u.str.ptr : upd->u.str.ptr);

        const MpJson *cls = mp_json_object_get(j, "closed");
        out_meta->closed = (cls && cls->type == MP_JSON_BOOL) ? cls->u.b : false;

        const MpJson *fp = mp_json_object_get(j, "diskFingerprint");
        if (fp && fp->type == MP_JSON_OBJECT) {
            const MpJson *fh = mp_json_object_get(fp, "hash");
            const MpJson *fs = mp_json_object_get(fp, "size");
            const MpJson *fm = mp_json_object_get(fp, "mtimeMs");
            if (fh && fh->type == MP_JSON_STRING) {
                out_meta->has_fingerprint = true;
                out_meta->disk_fingerprint.exists = true;
                snprintf(out_meta->disk_fingerprint.hash, sizeof(out_meta->disk_fingerprint.hash), "%s", fh->u.str.ptr);
                out_meta->disk_fingerprint.size     = (fs && fs->type == MP_JSON_NUMBER && fs->u.num >= 0) ? (uint64_t)fs->u.num : 0;
                out_meta->disk_fingerprint.mtime_ms = (fm && fm->type == MP_JSON_NUMBER) ? fm->u.num : 0.0;
            }
        }

        MpBuf ex;
        mp_buf_init(&ex);
        mp_recovery_compute_excerpt(md->u.str.ptr, md->u.str.len, &ex);
        out_meta->excerpt = mp_buf_detach(&ex, NULL);
        MpBuf dt;
        mp_buf_init(&dt);
        mp_recovery_compute_draft_title(md->u.str.ptr, md->u.str.len, &dt);
        out_meta->draft_title = mp_buf_detach(&dt, NULL);
        out_meta->size    = md->u.str.len;
    }

    if (out_md) {
        *out_md = mp_strdup_n(md->u.str.ptr, md->u.str.len);
        if (out_md_len) *out_md_len = md->u.str.len;
    }
    mp_json_free(j);
    return true;
}

static bool read_evicted_markdown(const MpRecoveryStore *store, const MpRecoverySlot *slot,
                                  char **out_md, size_t *out_len, char *err_buf, size_t err_cap) {
    bool order[2] = { slot->from_bak, !slot->from_bak };
    for (int k = 0; k < 2; k++) {
        wchar_t wpath[MP_RECOVERY_MAX_PATH];
        if (!record_file_wpath(store, slot->meta.id, order[k], wpath)) continue;
        MpBuf raw;
        mp_buf_init(&raw);
        if (read_raw_file_bytes(wpath, &raw, NULL, NULL, NULL, 0)) {
            if (parse_and_validate_record(raw.data ? raw.data : "", raw.len, slot->meta.id,
                                          NULL, out_md, out_len)) {
                mp_buf_free(&raw);
                return true;
            }
        }
        mp_buf_free(&raw);
    }
    set_err(err_buf, err_cap, "Could not lazy-load recovery record markdown from disk");
    return false;
}

static MpRecoverySlot *find_slot(const MpRecoveryStore *store, const char *id) {
    if (!store || !id) return NULL;
    for (size_t i = 0; i < store->slot_count; i++) {
        if (strcmp(store->slots[i].meta.id, id) == 0) return &store->slots[i];
    }
    return NULL;
}

static void remove_slot_at(MpRecoveryStore *store, size_t idx) {
    mp_recovery_meta_free(&store->slots[idx].meta);
    free(store->slots[idx].markdown);
    if (idx + 1 < store->slot_count) {
        memmove(&store->slots[idx], &store->slots[idx + 1],
                (store->slot_count - idx - 1) * sizeof(MpRecoverySlot));
    }
    store->slot_count--;
}

static MpRecoverySlot *push_slot(MpRecoveryStore *store) {
    if (store->slot_count == store->slot_cap) {
        size_t next = store->slot_cap ? store->slot_cap * 2 : 16;
        MpRecoverySlot *p = (MpRecoverySlot *)realloc(store->slots, next * sizeof(MpRecoverySlot));
        if (!p) return NULL;
        store->slots    = p;
        store->slot_cap = next;
    }
    MpRecoverySlot *s = &store->slots[store->slot_count++];
    memset(s, 0, sizeof(*s));
    return s;
}

static void prune_duplicate_clean_paths(MpRecoveryStore *store, const char *file_path, const char *keep_id) {
    char *key = canonical_path_key(file_path);
    if (!key) return;
    for (size_t i = store->slot_count; i > 0; i--) {
        size_t idx = i - 1;
        MpRecoverySlot *s = &store->slots[idx];
        if (strcmp(s->meta.id, keep_id) == 0) continue;
        if (!s->meta.closed || s->meta.dirty || !s->meta.path) continue;
        char *other = canonical_path_key(s->meta.path);
        if (other && strcmp(other, key) == 0) {
            if (s->persisted) unlink_record_files(store, s->meta.id);
            remove_slot_at(store, idx);
        }
        free(other);
    }
    free(key);
}

static void load_settings(MpRecoveryStore *store) {
    snprintf(store->theme, sizeof(store->theme), "system");
    const wchar_t *names[2] = { L"settings.json", L"settings.json.bak" };
    for (int k = 0; k < 2; k++) {
        wchar_t wpath[MP_RECOVERY_MAX_PATH];
        if (!wpath_join(wpath, MP_RECOVERY_MAX_PATH, store->directory, names[k])) continue;
        MpBuf raw;
        mp_buf_init(&raw);
        if (read_raw_file_bytes(wpath, &raw, NULL, NULL, NULL, 0)) {
            const char *p = raw.data ? raw.data : "";
            size_t n = raw.len;
            if (n >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) {
                p += 3; n -= 3;
            }
            MpJson *j = mp_json_parse(p, n);
            if (j && j->type == MP_JSON_OBJECT) {
                const MpJson *th = mp_json_object_get(j, "theme");
                if (th && th->type == MP_JSON_STRING &&
                    (strcmp(th->u.str.ptr, "system") == 0 ||
                     strcmp(th->u.str.ptr, "light") == 0 ||
                     strcmp(th->u.str.ptr, "dark") == 0)) {
                    snprintf(store->theme, sizeof(store->theme), "%s", th->u.str.ptr);
                }
                mp_json_free(j);
                mp_buf_free(&raw);
                return;
            }
            mp_json_free(j);
        }
        mp_buf_free(&raw);
    }
}

bool mp_recovery_init(MpRecoveryStore *store, const wchar_t *dir_wpath,
                      char *err_buf, size_t err_cap) {
    if (!store || !dir_wpath) return false;
    mp_recovery_store_init_empty(store);
    if (!wpath_copy(store->directory, MP_RECOVERY_MAX_PATH, dir_wpath)) {
        set_err(err_buf, err_cap, "Recovery directory path too long");
        return false;
    }
    if (!ensure_dir_recursive(store->directory)) {
        set_err(err_buf, err_cap, "Failed to create recovery directory");
        return false;
    }

    load_settings(store);

    /* Collect unique 36-char UUIDs from *.json and *.json.bak */
    wchar_t pattern[MP_RECOVERY_MAX_PATH];
    if (!wpath_join(pattern, MP_RECOVERY_MAX_PATH, store->directory, L"*")) return false;

    char **ids = NULL;
    size_t id_count = 0, id_cap = 0;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            char *u8 = mp_utf16_to_utf8((const uint16_t *)fd.cFileName, wcslen(fd.cFileName), NULL);
            if (!u8) continue;
            size_t ulen = strlen(u8);
            bool match = false;
            if (ulen == 41 && mp_ascii_casecmp(u8 + 36, ".json") == 0) match = true;
            else if (ulen == 45 && mp_ascii_casecmp(u8 + 36, ".json.bak") == 0) match = true;
            if (match) {
                char id_buf[40];
                memcpy(id_buf, u8, 36);
                id_buf[36] = '\0';
                if (is_valid_uuid_str(id_buf)) {
                    bool seen = false;
                    for (size_t i = 0; i < id_count; i++) {
                        if (mp_ascii_casecmp(ids[i], id_buf) == 0) { seen = true; break; }
                    }
                    if (!seen) {
                        if (id_count == id_cap) {
                            size_t next = id_cap ? id_cap * 2 : 32;
                            char **p = (char **)realloc(ids, next * sizeof(char *));
                            if (p) { ids = p; id_cap = next; }
                        }
                        if (id_count < id_cap) {
                            char *dup = mp_strdup(id_buf);
                            if (dup) ids[id_count++] = dup;
                        }
                    }
                }
            }
            free(u8);
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    /* Load each unique ID once (primary .json -> fallback .bak -> single warning on total failure) */
    for (size_t i = 0; i < id_count; i++) {
        const char *id = ids[i];
        bool loaded = false;
        for (int k = 0; k < 2; k++) {
            bool is_bak = (k == 1);
            wchar_t wpath[MP_RECOVERY_MAX_PATH];
            if (!record_file_wpath(store, id, is_bak, wpath)) continue;
            MpBuf raw;
            mp_buf_init(&raw);
            bool not_found = false;
            if (read_raw_file_bytes(wpath, &raw, NULL, &not_found, NULL, 0)) {
                MpRecoveryMeta meta;
                char *md = NULL;
                size_t md_len = 0;
                if (parse_and_validate_record(raw.data ? raw.data : "", raw.len, id, &meta, &md, &md_len)) {
                    if (is_bak) {
                        char wmsg[256];
                        snprintf(wmsg, sizeof(wmsg),
                                 "Recovered a backup for \"%s\". Its most recent checkpoint was damaged.",
                                 meta.name ? meta.name : "Untitled");
                        store_push_warning(store, wmsg);
                    }
                    /* Prune orphaned untouched empty closed records (never backup-recovered) */
                    if (!is_bak && meta.closed && is_untouched_empty_meta(&meta)) {
                        unlink_record_files(store, id);
                        mp_recovery_meta_free(&meta);
                        free(md);
                    } else {
                        MpRecoverySlot *slot = push_slot(store);
                        if (slot) {
                            slot->meta      = meta;
                            slot->persisted = true;
                            slot->from_bak  = is_bak;
                            if (meta.closed) {
                                /* Evict closed body immediately so multi-MB records stay off RAM */
                                free(md);
                                slot->markdown     = NULL;
                                slot->markdown_len = 0;
                            } else {
                                slot->markdown     = md;
                                slot->markdown_len = md_len;
                            }
                        } else {
                            mp_recovery_meta_free(&meta);
                            free(md);
                        }
                    }
                    loaded = true;
                    mp_buf_free(&raw);
                    break;
                }
            }
            mp_buf_free(&raw);
        }
        if (!loaded) {
            char wmsg[256];
            snprintf(wmsg, sizeof(wmsg),
                     "Could not read a recovery record (%s). Its damaged files have been preserved on disk for manual recovery.",
                     id);
            store_push_warning(store, wmsg);
        }
    }

    for (size_t i = 0; i < id_count; i++) free(ids[i]);
    free(ids);

    /* Deduplicate clean closed saved-file records sharing canonical path (keep newest updatedAt) */
    for (size_t i = 0; i < store->slot_count; i++) {
        MpRecoverySlot *a = &store->slots[i];
        if (a->from_bak || !a->meta.closed || a->meta.dirty || !a->meta.path) continue;
        char *key_a = canonical_path_key(a->meta.path);
        if (!key_a) continue;

        for (size_t j = i + 1; j < store->slot_count; ) {
            MpRecoverySlot *b = &store->slots[j];
            if (b->from_bak || !b->meta.closed || b->meta.dirty || !b->meta.path) { j++; continue; }
            char *key_b = canonical_path_key(b->meta.path);
            bool same = (key_b && strcmp(key_a, key_b) == 0);
            free(key_b);
            if (!same) { j++; continue; }

            int cmp = strcmp(a->meta.updated_at, b->meta.updated_at);
            if (cmp == 0) cmp = strcmp(b->meta.id, a->meta.id);
            if (cmp >= 0) {
                /* a is newer or equal -> prune b */
                unlink_record_files(store, b->meta.id);
                remove_slot_at(store, j);
            } else {
                /* b is newer -> prune a, restart at i */
                unlink_record_files(store, a->meta.id);
                remove_slot_at(store, i);
                free(key_a);
                i--; /* outer loop increments back to i */
                key_a = NULL;
                break;
            }
        }
        free(key_a);
    }

    return true;
}

static bool init_new_slot(MpRecoveryStore *store, const MpRecoveryPatch *initial, bool persist_now,
                          MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    MpRecoveryMeta meta;
    memset(&meta, 0, sizeof(meta));
    generate_uuid_v4(meta.id);
    format_iso8601_utc(meta.created_at);
    memcpy(meta.updated_at, meta.created_at, sizeof(meta.updated_at));
    meta.name = mp_strdup((initial && initial->name) ? initial->name : "Untitled");
    if (initial && initial->set_path && initial->path) {
        meta.path = mp_strdup(initial->path);
    }
    meta.dirty = (initial && initial->set_dirty) ? initial->dirty : false;
    if (initial && initial->mode && strcmp(initial->mode, "raw") == 0) {
        snprintf(meta.mode, sizeof(meta.mode), "raw");
    } else {
        snprintf(meta.mode, sizeof(meta.mode), "formatted");
    }
    meta.closed = (initial && initial->set_closed) ? initial->closed : false;
    if (initial && initial->set_fingerprint && initial->has_fingerprint) {
        meta.has_fingerprint  = true;
        meta.disk_fingerprint = initial->disk_fingerprint;
    }

    const char *md = (initial && initial->set_markdown && initial->markdown) ? initial->markdown : "";
    size_t md_len  = (initial && initial->set_markdown && initial->markdown) ? initial->markdown_len : 0;

    MpBuf ex;
    mp_buf_init(&ex);
    mp_recovery_compute_excerpt(md, md_len, &ex);
    meta.excerpt = mp_buf_detach(&ex, NULL);
    MpBuf dt;
    mp_buf_init(&dt);
    mp_recovery_compute_draft_title(md, md_len, &dt);
    meta.draft_title = mp_buf_detach(&dt, NULL);
    meta.size    = md_len;

    if (persist_now) {
        if (!write_record_file(store, &meta, md, md_len, false, err_buf, err_cap)) {
            mp_recovery_meta_free(&meta);
            return false;
        }
    }

    MpRecoverySlot *slot = push_slot(store);
    if (!slot) {
        mp_recovery_meta_free(&meta);
        set_err(err_buf, err_cap, "Out of memory adding recovery slot");
        return false;
    }
    slot->meta      = meta;
    slot->persisted = persist_now;
    slot->from_bak  = false;
    if (persist_now && meta.closed) {
        slot->markdown     = NULL;
        slot->markdown_len = 0;
    } else {
        slot->markdown     = mp_strdup_n(md, md_len);
        slot->markdown_len = md_len;
    }

    if (persist_now && slot->meta.path && !slot->meta.dirty) {
        char id_copy[40];
        memcpy(id_copy, slot->meta.id, sizeof(id_copy));
        char *path_copy = mp_strdup(slot->meta.path);
        prune_duplicate_clean_paths(store, path_copy, id_copy);
        free(path_copy);
        slot = find_slot(store, id_copy);
    }

    if (out_entry && slot) {
        memset(out_entry, 0, sizeof(*out_entry));
        clone_meta(&slot->meta, &out_entry->meta);
        out_entry->markdown     = mp_strdup_n(md, md_len);
        out_entry->markdown_len = md_len;
    }
    return true;
}

bool mp_recovery_create(MpRecoveryStore *store, const MpRecoveryPatch *initial,
                        MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    if (!store) return false;
    return init_new_slot(store, initial, true, out_entry, err_buf, err_cap);
}

bool mp_recovery_create_deferred(MpRecoveryStore *store, const MpRecoveryPatch *initial,
                                 MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    if (!store) return false;
    return init_new_slot(store, initial, false, out_entry, err_buf, err_cap);
}

bool mp_recovery_persist(MpRecoveryStore *store, const char *id,
                         MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    MpRecoverySlot *slot = find_slot(store, id);
    if (!slot) {
        set_err(err_buf, err_cap, "Document recovery record no longer exists");
        return false;
    }
    char id_copy[40];
    snprintf(id_copy, sizeof(id_copy), "%s", slot->meta.id);
    if (!slot->persisted) {
        const char *md = slot->markdown ? slot->markdown : "";
        size_t md_len  = slot->markdown ? slot->markdown_len : 0;
        if (!write_record_file(store, &slot->meta, md, md_len, false, err_buf, err_cap)) {
            return false;
        }
        slot->persisted = true;
        slot->from_bak  = false;
        if (slot->meta.path && !slot->meta.dirty) {
            char *pc = mp_strdup(slot->meta.path);
            prune_duplicate_clean_paths(store, pc, id_copy);
            free(pc);
            slot = find_slot(store, id_copy);
        }
        if (slot && slot->meta.closed) {
            free(slot->markdown);
            slot->markdown     = NULL;
            slot->markdown_len = 0;
        }
    }
    if (out_entry) return mp_recovery_get(store, id_copy, out_entry, err_buf, err_cap);
    return true;
}

bool mp_recovery_get_meta(const MpRecoveryStore *store, const char *id, MpRecoveryMeta *out_meta) {
    MpRecoverySlot *slot = find_slot(store, id);
    if (!slot || !out_meta) return false;
    return clone_meta(&slot->meta, out_meta);
}

bool mp_recovery_get(const MpRecoveryStore *store, const char *id,
                     MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    MpRecoverySlot *slot = find_slot(store, id);
    if (!slot || !out_entry) {
        set_err(err_buf, err_cap, "Recovery record not found");
        return false;
    }
    memset(out_entry, 0, sizeof(*out_entry));
    if (!clone_meta(&slot->meta, &out_entry->meta)) return false;
    if (slot->markdown != NULL) {
        out_entry->markdown     = mp_strdup_n(slot->markdown, slot->markdown_len);
        out_entry->markdown_len = slot->markdown_len;
        return out_entry->markdown != NULL;
    }
    /* Lazy-load evicted closed markdown WITHOUT re-pinning in store memory */
    if (!read_evicted_markdown(store, slot, &out_entry->markdown, &out_entry->markdown_len, err_buf, err_cap)) {
        mp_recovery_meta_free(&out_entry->meta);
        return false;
    }
    return true;
}

bool mp_recovery_update(MpRecoveryStore *store, const char *id,
                        const MpRecoveryPatch *patch, MpRecoveryEntry *out_entry,
                        char *err_buf, size_t err_cap) {
    MpRecoverySlot *slot = find_slot(store, id);
    if (!slot) {
        set_err(err_buf, err_cap, "Document recovery record no longer exists");
        return false;
    }
    if (patch && patch->set_markdown && patch->markdown == NULL) {
        set_err(err_buf, err_cap, "Invalid document state");
        return false;
    }

    char *prev_md = NULL;
    size_t prev_md_len = 0;
    if (slot->markdown != NULL) {
        prev_md     = mp_strdup_n(slot->markdown, slot->markdown_len);
        prev_md_len = slot->markdown_len;
    } else {
        if (!read_evicted_markdown(store, slot, &prev_md, &prev_md_len, err_buf, err_cap)) {
            return false;
        }
    }

    /* Build next state */
    MpRecoveryMeta next_meta;
    if (!clone_meta(&slot->meta, &next_meta)) { free(prev_md); return false; }
    format_iso8601_utc(next_meta.updated_at);

    const char *next_md = prev_md;
    size_t next_md_len  = prev_md_len;
    if (patch) {
        if (patch->name) {
            free(next_meta.name);
            next_meta.name = mp_strdup(patch->name);
        }
        if (patch->set_path) {
            free(next_meta.path);
            next_meta.path = patch->path ? mp_strdup(patch->path) : NULL;
        }
        if (patch->set_markdown) {
            next_md     = patch->markdown;
            next_md_len = patch->markdown_len;
        }
        if (patch->set_dirty) next_meta.dirty = patch->dirty;
        if (patch->mode) {
            snprintf(next_meta.mode, sizeof(next_meta.mode), "%s",
                     strcmp(patch->mode, "raw") == 0 ? "raw" : "formatted");
        }
        if (patch->set_closed) next_meta.closed = patch->closed;
        if (patch->set_fingerprint) {
            next_meta.has_fingerprint  = patch->has_fingerprint;
            next_meta.disk_fingerprint = patch->disk_fingerprint;
        }
    }

    MpBuf ex;
    mp_buf_init(&ex);
    mp_recovery_compute_excerpt(next_md, next_md_len, &ex);
    free(next_meta.excerpt);
    next_meta.excerpt = mp_buf_detach(&ex, NULL);
    MpBuf dt;
    mp_buf_init(&dt);
    mp_recovery_compute_draft_title(next_md, next_md_len, &dt);
    free(next_meta.draft_title);
    next_meta.draft_title = mp_buf_detach(&dt, NULL);
    next_meta.size    = next_md_len;

    /* Backup previous validated in-memory state before atomic replacement */
    if (slot->persisted) {
        if (!write_record_file(store, &slot->meta, prev_md, prev_md_len, true, err_buf, err_cap)) {
            mp_recovery_meta_free(&next_meta);
            free(prev_md);
            return false;
        }
    }
    if (!write_record_file(store, &next_meta, next_md, next_md_len, false, err_buf, err_cap)) {
        mp_recovery_meta_free(&next_meta);
        free(prev_md);
        return false;
    }

    /* Commit to slot */
    mp_recovery_meta_free(&slot->meta);
    slot->meta      = next_meta;
    slot->persisted = true;
    slot->from_bak  = false;
    free(slot->markdown);
    if (next_meta.closed) {
        slot->markdown     = NULL;
        slot->markdown_len = 0;
    } else {
        slot->markdown     = mp_strdup_n(next_md, next_md_len);
        slot->markdown_len = next_md_len;
    }

    char *out_md_copy = out_entry ? mp_strdup_n(next_md, next_md_len) : NULL;
    free(prev_md);

    char id_copy[40];
    snprintf(id_copy, sizeof(id_copy), "%s", slot->meta.id);
    if (slot->meta.path && !slot->meta.dirty) {
        char *pc = mp_strdup(slot->meta.path);
        prune_duplicate_clean_paths(store, pc, id_copy);
        free(pc);
        slot = find_slot(store, id_copy);
    }

    if (out_entry && slot) {
        memset(out_entry, 0, sizeof(*out_entry));
        clone_meta(&slot->meta, &out_entry->meta);
        out_entry->markdown     = out_md_copy;
        out_entry->markdown_len = next_md_len;
    } else {
        free(out_md_copy);
    }
    return true;
}

bool mp_recovery_close(MpRecoveryStore *store, const char *id,
                       MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap) {
    size_t idx = (size_t)-1;
    for (size_t i = 0; i < store->slot_count; i++) {
        if (strcmp(store->slots[i].meta.id, id) == 0) { idx = i; break; }
    }
    if (idx == (size_t)-1) {
        set_err(err_buf, err_cap, "Document recovery record no longer exists");
        return false;
    }
    MpRecoverySlot *slot = &store->slots[idx];

    /* Auto-forget untouched empty records (markdown == "" && !path && !dirty) on clean close */
    if (is_untouched_empty_meta(&slot->meta)) {
        if (out_entry) {
            memset(out_entry, 0, sizeof(*out_entry));
            clone_meta(&slot->meta, &out_entry->meta);
            out_entry->meta.closed = true;
            out_entry->markdown    = mp_strdup("");
            out_entry->markdown_len = 0;
            out_entry->forgotten   = true;
        }
        if (slot->persisted) unlink_record_files(store, id);
        remove_slot_at(store, idx);
        return true;
    }

    MpRecoveryPatch patch;
    memset(&patch, 0, sizeof(patch));
    patch.set_closed = true;
    patch.closed     = true;
    return mp_recovery_update(store, id, &patch, out_entry, err_buf, err_cap);
}

bool mp_recovery_forget(MpRecoveryStore *store, const char *id,
                        char *err_buf, size_t err_cap) {
    (void)err_buf; (void)err_cap;
    if (!store || !id) return false;
    for (size_t i = 0; i < store->slot_count; i++) {
        if (strcmp(store->slots[i].meta.id, id) == 0) {
            if (store->slots[i].persisted) unlink_record_files(store, id);
            remove_slot_at(store, i);
            return true;
        }
    }
    return true;
}

static int cmp_slot_ptr_desc(const void *pa, const void *pb) {
    const MpRecoverySlot *a = *(const MpRecoverySlot *const *)pa;
    const MpRecoverySlot *b = *(const MpRecoverySlot *const *)pb;
    int c = strcmp(b->meta.updated_at, a->meta.updated_at);
    if (c != 0) return c;
    return strcmp(a->meta.id, b->meta.id);
}

bool mp_recovery_list(const MpRecoveryStore *store,
                      MpRecoveryListItem **out_items, size_t *out_count) {
    if (!store || !out_items || !out_count) return false;
    *out_items = NULL;
    *out_count = 0;
    if (store->slot_count == 0) return true;

    const MpRecoverySlot **sorted = (const MpRecoverySlot **)malloc(store->slot_count * sizeof(MpRecoverySlot *));
    if (!sorted) return false;
    for (size_t i = 0; i < store->slot_count; i++) sorted[i] = &store->slots[i];
    qsort(sorted, store->slot_count, sizeof(MpRecoverySlot *), cmp_slot_ptr_desc);

    MpRecoveryListItem *list = (MpRecoveryListItem *)calloc(store->slot_count, sizeof(MpRecoveryListItem));
    char **seen_keys = (char **)calloc(store->slot_count, sizeof(char *));
    if (!list || !seen_keys) { free(sorted); free(list); free(seen_keys); return false; }

    size_t count = 0, seen_count = 0;
    for (size_t i = 0; i < store->slot_count; i++) {
        const MpRecoveryMeta *m = &sorted[i]->meta;
        if (is_untouched_empty_meta(m)) continue;
        if (m->path && !m->dirty) {
            char *key = canonical_path_key(m->path);
            bool dup = false;
            if (key) {
                for (size_t k = 0; k < seen_count; k++) {
                    if (strcmp(seen_keys[k], key) == 0) { dup = true; break; }
                }
                if (dup) { free(key); continue; }
                seen_keys[seen_count++] = key;
            }
        }
        MpRecoveryListItem *it = &list[count++];
        memcpy(it->id, m->id, sizeof(it->id));
        it->name     = mp_strdup(m->name ? m->name : "Untitled");
        it->path     = m->path ? mp_strdup(m->path) : NULL;
        memcpy(it->updated_at, m->updated_at, sizeof(it->updated_at));
        it->dirty    = m->dirty;
        it->closed   = m->closed;
        it->is_draft = m->dirty || (m->path == NULL);
        it->excerpt     = mp_strdup(m->excerpt ? m->excerpt : "");
        it->draft_title = mp_strdup(m->draft_title ? m->draft_title : "");
        it->size        = m->size;
    }

    for (size_t k = 0; k < seen_count; k++) free(seen_keys[k]);
    free(seen_keys);
    free(sorted);
    *out_items = list;
    *out_count = count;
    return true;
}

bool mp_recovery_crashed_drafts(const MpRecoveryStore *store,
                                const char *const *open_ids, size_t open_count,
                                MpCrashedDraft **out_items, size_t *out_count) {
    if (!store || !out_items || !out_count) return false;
    *out_items = NULL;
    *out_count = 0;
    if (store->slot_count == 0) return true;

    const MpRecoverySlot **sorted = (const MpRecoverySlot **)malloc(store->slot_count * sizeof(MpRecoverySlot *));
    if (!sorted) return false;
    size_t match_n = 0;
    for (size_t i = 0; i < store->slot_count; i++) {
        const MpRecoveryMeta *m = &store->slots[i].meta;
        if (m->closed || !m->dirty) continue;
        bool is_open = false;
        for (size_t k = 0; k < open_count; k++) {
            if (open_ids && open_ids[k] && strcmp(open_ids[k], m->id) == 0) {
                is_open = true;
                break;
            }
        }
        if (!is_open) sorted[match_n++] = &store->slots[i];
    }
    if (match_n == 0) { free(sorted); return true; }

    qsort(sorted, match_n, sizeof(MpRecoverySlot *), cmp_slot_ptr_desc);
    MpCrashedDraft *res = (MpCrashedDraft *)calloc(match_n, sizeof(MpCrashedDraft));
    if (!res) { free(sorted); return false; }
    for (size_t i = 0; i < match_n; i++) {
        const MpRecoveryMeta *m = &sorted[i]->meta;
        memcpy(res[i].id, m->id, sizeof(res[i].id));
        res[i].title   = mp_strdup((m->name && m->name[0]) ? m->name : "Untitled");
        memcpy(res[i].updated_at, m->updated_at, sizeof(res[i].updated_at));
        res[i].excerpt = mp_strdup(m->excerpt ? m->excerpt : "");
    }
    free(sorted);
    *out_items = res;
    *out_count = match_n;
    return true;
}

bool mp_recovery_set_theme(MpRecoveryStore *store, const char *theme,
                           char *err_buf, size_t err_cap) {
    if (!store || !theme) return false;
    if (strcmp(theme, "system") != 0 && strcmp(theme, "light") != 0 && strcmp(theme, "dark") != 0) {
        set_err(err_buf, err_cap, "Unknown theme");
        return false;
    }

    wchar_t cur_path[MP_RECOVERY_MAX_PATH], bak_path[MP_RECOVERY_MAX_PATH];
    if (!wpath_join(cur_path, MP_RECOVERY_MAX_PATH, store->directory, L"settings.json") ||
        !wpath_join(bak_path, MP_RECOVERY_MAX_PATH, store->directory, L"settings.json.bak")) {
        set_err(err_buf, err_cap, "Settings path too long");
        return false;
    }

    char prev_json[64], next_json[64];
    int pn = snprintf(prev_json, sizeof(prev_json), "{\"theme\":\"%s\"}", store->theme);
    int nn = snprintf(next_json, sizeof(next_json), "{\"theme\":\"%s\"}", theme);
    if (pn < 0 || nn < 0) return false;

    if (!mp_write_utf8_file_atomic(bak_path, prev_json, (size_t)pn, NULL, err_buf, err_cap)) return false;
    if (!mp_write_utf8_file_atomic(cur_path, next_json, (size_t)nn, NULL, err_buf, err_cap)) return false;

    snprintf(store->theme, sizeof(store->theme), "%s", theme);
    return true;
}

/* ============================================================================
 * CLI Open-Target Validator (1:1 parity with desktop/open-target.cjs)
 * ============================================================================ */

static const wchar_t *wpath_ext(const wchar_t *path) {
    const wchar_t *base = wpath_basename(path);
    const wchar_t *dot = wcsrchr(base, L'.');
    if (!dot || dot == base) return L"";
    return dot;
}

static bool wext_in_list(const wchar_t *ext, const wchar_t *const *list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (_wcsicmp(ext, list[i]) == 0) return true;
    }
    return false;
}

static bool is_creatable_text_ext(const wchar_t *ext) {
    static const wchar_t *const EXTS[] = {
        L".md", L".markdown", L".mdown", L".mkd", L".mkdn", L".txt"
    };
    return wext_in_list(ext, EXTS, sizeof(EXTS) / sizeof(EXTS[0]));
}

static bool is_supported_text_path(const wchar_t *wpath) {
    static const wchar_t *const EXTS[] = {
        L".md", L".markdown", L".mdown", L".mkd", L".mkdn", L".txt",
        L".text", L".log", L".csv", L".tsv", L".rst", L".adoc", L".org", L".tex",
        L".json", L".jsonc", L".jsonl", L".yaml", L".yml", L".toml", L".ini", L".cfg",
        L".conf", L".env", L".xml", L".svg", L".html", L".htm", L".css", L".scss", L".less",
        L".js", L".mjs", L".cjs", L".ts", L".mts", L".cts", L".jsx", L".tsx",
        L".py", L".rb", L".rs", L".go", L".java", L".kt", L".cs", L".c", L".h",
        L".cc", L".cpp", L".hpp", L".swift", L".php", L".lua", L".sql",
        L".sh", L".bash", L".zsh", L".ps1", L".psm1", L".bat", L".cmd"
    };
    static const wchar_t *const NAMES[] = {
        L"readme", L"license", L"copying", L"changelog", L"changes", L"authors",
        L"notice", L"contributing", L"makefile", L"dockerfile", L"vagrantfile",
        L"gemfile", L"rakefile", L"procfile", L".gitignore", L".gitattributes",
        L".editorconfig", L".env", L".npmrc", L".nvmrc"
    };
    const wchar_t *ext = wpath_ext(wpath);
    if (ext[0]) return wext_in_list(ext, EXTS, sizeof(EXTS) / sizeof(EXTS[0]));
    const wchar_t *base = wpath_basename(wpath);
    return wext_in_list(base, NAMES, sizeof(NAMES) / sizeof(NAMES[0]));
}

static bool is_blocked_binary_ext(const wchar_t *ext) {
    static const wchar_t *const BLOCKED[] = {
        L".exe", L".dll", L".asar", L".pak", L".bin"
    };
    return wext_in_list(ext, BLOCKED, sizeof(BLOCKED) / sizeof(BLOCKED[0]));
}

static bool is_absolute_wpath(const wchar_t *p) {
    if (!p || !p[0]) return false;
    if ((p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/')) return true;
    if (iswalpha(p[0]) && p[1] == L':') return true;
    return false;
}

MpCliTargetKind mp_classify_cli_target(const wchar_t *arg, const wchar_t *cwd,
                                       const wchar_t *exe_path,
                                       wchar_t *out_resolved, size_t out_cap) {
    if (out_resolved && out_cap > 0) out_resolved[0] = L'\0';
    if (!arg) return MP_CLI_IGNORE;

    /* Trim leading spaces */
    while (*arg == L' ' || *arg == L'\t') arg++;
    if (!*arg || arg[0] == L'-') return MP_CLI_IGNORE;

    wchar_t combined[MP_RECOVERY_MAX_PATH];
    if (is_absolute_wpath(arg) || !cwd || !cwd[0]) {
        if (!wpath_copy(combined, MP_RECOVERY_MAX_PATH, arg)) return MP_CLI_IGNORE;
    } else {
        if (!wpath_join(combined, MP_RECOVERY_MAX_PATH, cwd, arg)) return MP_CLI_IGNORE;
    }

    wchar_t resolved[MP_RECOVERY_MAX_PATH];
    DWORD n = GetFullPathNameW(combined, MP_RECOVERY_MAX_PATH, resolved, NULL);
    if (n == 0 || n >= MP_RECOVERY_MAX_PATH) return MP_CLI_IGNORE;

    if (is_blocked_binary_ext(wpath_ext(resolved))) return MP_CLI_IGNORE;
    if (exe_path && exe_path[0]) {
        wchar_t exe_full[MP_RECOVERY_MAX_PATH];
        DWORD en = GetFullPathNameW(exe_path, MP_RECOVERY_MAX_PATH, exe_full, NULL);
        if (en > 0 && en < MP_RECOVERY_MAX_PATH && _wcsicmp(resolved, exe_full) == 0) {
            return MP_CLI_IGNORE;
        }
    }

    DWORD attr = GetFileAttributesW(resolved);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        if (attr & FILE_ATTRIBUTE_DIRECTORY) return MP_CLI_IGNORE;
        if (!is_supported_text_path(resolved)) return MP_CLI_IGNORE;
        if (out_resolved && out_cap > 0 && !wpath_copy(out_resolved, out_cap, resolved)) {
            return MP_CLI_IGNORE;
        }
        return MP_CLI_EXISTING_FILE;
    }

    DWORD err = GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return MP_CLI_IGNORE;

    /* Nonexistent target: allow only creatable Markdown/text extension inside an existing parent dir */
    if (!is_creatable_text_ext(wpath_ext(resolved))) return MP_CLI_IGNORE;

    wchar_t parent[MP_RECOVERY_MAX_PATH];
    wpath_dirname(resolved, parent, MP_RECOVERY_MAX_PATH);
    if (!parent[0]) return MP_CLI_IGNORE;
    DWORD pattr = GetFileAttributesW(parent);
    if (pattr == INVALID_FILE_ATTRIBUTES || !(pattr & FILE_ATTRIBUTE_DIRECTORY)) {
        return MP_CLI_IGNORE;
    }

    if (out_resolved && out_cap > 0 && !wpath_copy(out_resolved, out_cap, resolved)) {
        return MP_CLI_IGNORE;
    }
    return MP_CLI_NEW_FILE;
}
