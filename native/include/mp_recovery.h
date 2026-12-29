#ifndef MP_RECOVERY_H
#define MP_RECOVERY_H

#include "mp_base.h"
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MP_RECOVERY_MAX_PATH    1024
#define MP_RECOVERY_UUID_LEN    36
#define MP_EXCERPT_SCAN_LIMIT   4096
#define MP_EXCERPT_MAX_CHARS    140

/* ============================================================================
 * Portable Runtime Profile (WinXP SP3 safe: SHGetFolderPathW)
 * ============================================================================ */

typedef struct {
    bool    is_portable;
    wchar_t data_dir[MP_RECOVERY_MAX_PATH];
    wchar_t recovery_dir[MP_RECOVERY_MAX_PATH];
} MpRuntimeProfile;

/* Checks adjacent markpad-portable.json (stripping UTF-8 BOM, validating
 * format == 1 && productId == "com.markpad.editor"). Selects <exe_dir>\data\
 * if valid; returns false without relocating if marker exists and is invalid;
 * falls back to <APPDATA>\Markpad\ if no marker is present. */
bool mp_resolve_runtime_profile(const wchar_t *exe_path, MpRuntimeProfile *out,
                                char *err_buf, size_t err_cap);

/* ============================================================================
 * Strict UTF-8 Atomic File I/O & Fingerprinting
 * ============================================================================ */

typedef struct {
    char     hash[65];   /* lowercase 64-hex SHA-256 + NUL */
    uint64_t size;
    double   mtime_ms;
    bool     exists;
} MpFileFingerprint;

/* Computes SHA-256, byte size, and mtimeMs. Sets out->exists=false and returns
 * true when file does not exist. */
bool mp_file_fingerprint(const wchar_t *wpath, MpFileFingerprint *out,
                         char *err_buf, size_t err_cap);

/* Reads file as strict UTF-8 (preserves UTF-8 BOM, rejects NUL/UTF-16/invalid UTF-8). */
bool mp_read_utf8_file(const wchar_t *wpath, MpBuf *out_text,
                       MpFileFingerprint *out_fp, char *err_buf, size_t err_cap);

/* Writes UTF-8 bytes to temp file in same directory -> FlushFileBuffers ->
 * atomic MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH). */
bool mp_write_utf8_file_atomic(const wchar_t *wpath, const char *text, size_t len,
                               MpFileFingerprint *out_fp, char *err_buf, size_t err_cap);

/* ============================================================================
 * Excerpt Computation & Compatible recovery-v1/ Store
 * ============================================================================ */

/* Computes clean <=140-char excerpt from ONLY the first 4 KB of markdown,
 * stripping workbook comments and cleanly unescaping \_, \*, \[, \], \`. */
bool mp_recovery_compute_excerpt(const char *markdown, size_t len, MpBuf *out);

/* Computes concise <=42-char first-line temporary title for untitled drafts
 * from ONLY the first 4 KB of markdown (zero disk-schema overhead). */
bool mp_recovery_compute_draft_title(const char *markdown, size_t len, MpBuf *out);

typedef struct {
    char              id[40];         /* 36-char UUID + NUL */
    char             *name;
    char             *path;           /* NULL for untitled drafts */
    bool              dirty;
    char              mode[16];       /* "formatted" or "raw" */
    char              created_at[40]; /* ISO-8601 UTC timestamp */
    char              updated_at[40]; /* ISO-8601 UTC timestamp */
    bool              closed;
    bool              has_fingerprint;
    MpFileFingerprint disk_fingerprint;
    char             *excerpt;
    char             *draft_title;
    size_t            size;           /* UTF-8 byte length of markdown */
} MpRecoveryMeta;

typedef struct {
    MpRecoveryMeta meta;
    char          *markdown;
    size_t         markdown_len;
    bool           forgotten;
} MpRecoveryEntry;

typedef struct {
    char  *name;           /* NULL = keep */
    bool   set_path;
    char  *path;           /* used when set_path == true (may be NULL to clear) */
    bool   set_markdown;
    const char *markdown;
    size_t markdown_len;
    bool   set_dirty;
    bool   dirty;
    const char *mode;      /* NULL = keep */
    bool   set_closed;
    bool   closed;
    bool   set_fingerprint;
    bool   has_fingerprint;
    MpFileFingerprint disk_fingerprint;
} MpRecoveryPatch;

typedef struct {
    char   id[40];
    char  *name;
    char  *path;
    char   updated_at[40];
    bool   dirty;
    bool   closed;
    bool   is_draft;       /* dirty || !path */
    char  *excerpt;
    char  *draft_title;
    size_t size;
} MpRecoveryListItem;

typedef struct {
    char  id[40];
    char *title;
    char  updated_at[40];
    char *excerpt;
} MpCrashedDraft;

typedef struct {
    MpRecoveryMeta meta;
    char          *markdown;       /* NULL when evicted (closed record) */
    size_t         markdown_len;
    bool           persisted;
    bool           from_bak;
} MpRecoverySlot;

typedef struct {
    wchar_t         directory[MP_RECOVERY_MAX_PATH];
    char            theme[16];     /* "system", "light", "dark" */
    MpRecoverySlot *slots;
    size_t          slot_count;
    size_t          slot_cap;
    char          **warnings;
    size_t          warning_count;
    size_t          warning_cap;
} MpRecoveryStore;

void mp_recovery_meta_free(MpRecoveryMeta *meta);
void mp_recovery_entry_free(MpRecoveryEntry *entry);
void mp_recovery_list_free(MpRecoveryListItem *items, size_t count);
void mp_crashed_drafts_free(MpCrashedDraft *items, size_t count);

void mp_recovery_store_init_empty(MpRecoveryStore *store);
void mp_recovery_store_free(MpRecoveryStore *store);

/* Scans directory, loads settings.json + valid <id>.json / <id>.json.bak,
 * evicts closed bodies, prunes empty orphans & duplicate clean saved paths,
 * and emits at most 1 warning per corrupt record ID. */
bool mp_recovery_init(MpRecoveryStore *store, const wchar_t *dir_wpath,
                      char *err_buf, size_t err_cap);

/* Creates and atomically persists a new recovery record with a generated UUID. */
bool mp_recovery_create(MpRecoveryStore *store, const MpRecoveryPatch *initial,
                        MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap);

/* Allocates an in-memory record without writing to disk yet. */
bool mp_recovery_create_deferred(MpRecoveryStore *store, const MpRecoveryPatch *initial,
                                 MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap);

/* Persists a deferred record to disk. */
bool mp_recovery_persist(MpRecoveryStore *store, const char *id,
                         MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap);

/* Returns metadata copy without hitting disk. */
bool mp_recovery_get_meta(const MpRecoveryStore *store, const char *id,
                          MpRecoveryMeta *out_meta);

/* Returns full record, lazily loading evicted closed markdown from disk without
 * re-pinning it in store memory. */
bool mp_recovery_get(const MpRecoveryStore *store, const char *id,
                     MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap);

/* Updates record, backing up previous validated state to .bak before atomic write. */
bool mp_recovery_update(MpRecoveryStore *store, const char *id,
                        const MpRecoveryPatch *patch, MpRecoveryEntry *out_entry,
                        char *err_buf, size_t err_cap);

/* Closes record; auto-forgets untouched empty drafts (markdown=="" && !path && !dirty)
 * and evicts closed bodies from RAM. */
bool mp_recovery_close(MpRecoveryStore *store, const char *id,
                       MpRecoveryEntry *out_entry, char *err_buf, size_t err_cap);

/* Deletes recovery record files (.json & .json.bak) only; never touches original file. */
bool mp_recovery_forget(MpRecoveryStore *store, const char *id,
                        char *err_buf, size_t err_cap);

/* Returns sorted recent/draft list without disk I/O or regexes. */
bool mp_recovery_list(const MpRecoveryStore *store,
                      MpRecoveryListItem **out_items, size_t *out_count);

/* Lists unclosed dirty drafts (!closed && dirty) excluding open_ids. */
bool mp_recovery_crashed_drafts(const MpRecoveryStore *store,
                                const char *const *open_ids, size_t open_count,
                                MpCrashedDraft **out_items, size_t *out_count);

/* Persists theme ("system", "light", or "dark") to settings.json (+ .bak). */
bool mp_recovery_set_theme(MpRecoveryStore *store, const char *theme,
                           char *err_buf, size_t err_cap);

/* True only for untouched untitled blank documents (File > Open reuse check). */
bool mp_is_reusable_blank_doc(const MpRecoveryMeta *meta);

/* ============================================================================
 * CLI Open-Target Validator
 * ============================================================================ */

typedef enum {
    MP_CLI_IGNORE = 0,
    MP_CLI_EXISTING_FILE,
    MP_CLI_NEW_FILE
} MpCliTargetKind;

/* Classifies a CLI argument: allows existing text/code files and nonexistent
 * Markdown/text files inside an existing parent directory; skips flags,
 * directories, executables, and bundle files. */
MpCliTargetKind mp_classify_cli_target(const wchar_t *arg, const wchar_t *cwd,
                                       const wchar_t *exe_path,
                                       wchar_t *out_resolved, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* MP_RECOVERY_H */
