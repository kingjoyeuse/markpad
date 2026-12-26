#include "mp_win32.h"

#include <commctrl.h>
#include <shellapi.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#define MP_MAIN_CLASS    L"MarkpadMainWindow"
#define MP_TOOLBAR_CLASS L"MarkpadToolbar"
#define MP_STATUS_CLASS  L"MarkpadStatusBar"
#define MP_TAB_CLASS     L"MarkpadRibbonTab"
#define MP_BANNER_CLASS  L"MarkpadAlertBanner"
#define MP_TOAST_CLASS   L"MarkpadToast"

#define FAST_RAW_THRESHOLD_BYTES (3u * 1024u * 1024u)

#define TIMER_CHECKPOINT 101
#define TIMER_TOAST      102
#define TIMER_STATS      103
#define LARGE_DOC_DEBOUNCE_BYTES (512u * 1024u)

/* Menu Command IDs */
enum {
    IDM_FILE_NEW = 1001,
    IDM_FILE_NEW_WINDOW,
    IDM_FILE_OPEN,
    IDM_FILE_RECENTS_DLG,
    IDM_FILE_SAVE,
    IDM_FILE_SAVE_AS,
    IDM_FILE_CLOSE,
    IDM_FILE_EXIT,

    IDM_EDIT_UNDO = 1101,
    IDM_EDIT_REDO,
    IDM_EDIT_CUT,
    IDM_EDIT_COPY,
    IDM_EDIT_PASTE,
    IDM_EDIT_SELECT_ALL,
    IDM_EDIT_FIND,
    IDM_EDIT_REPLACE,
    IDM_EDIT_LINK,
    IDM_EDIT_BREAK_LINK,

    IDM_FMT_PARAGRAPH = 1201,
    IDM_FMT_H1,
    IDM_FMT_H2,
    IDM_FMT_H3,
    IDM_FMT_BOLD,
    IDM_FMT_ITALIC,
    IDM_FMT_UNDERLINE,
    IDM_FMT_STRIKE,
    IDM_FMT_INLINE_CODE,
    IDM_FMT_CODE_BLOCK,
    IDM_FMT_BULLET_LIST,
    IDM_FMT_ORDERED_LIST,
    IDM_FMT_TASK_LIST,
    IDM_FMT_BLOCKQUOTE,
    IDM_FMT_TABLE,
    IDM_FMT_HR,
    IDM_FMT_HTML_BLOCK,

    IDM_TOOLS_CALC_TOGGLE = 1301,
    IDM_TOOLS_CALC_SEND,
    IDM_TOOLS_CALC_INSERT,
    IDM_TOOLS_EVAL_INLINE,
    IDM_TOOLS_SHEET_TOGGLE,
    IDM_TOOLS_SHEET_SEND,
    IDM_TOOLS_SHEET_INSERT,

    IDM_VIEW_TOGGLE_MODE = 1401,
    IDM_VIEW_WORD_WRAP,
    IDM_VIEW_THEME_SYSTEM,
    IDM_VIEW_THEME_LIGHT,
    IDM_VIEW_THEME_DARK,
    IDM_VIEW_ZOOM_IN,
    IDM_VIEW_ZOOM_OUT,
    IDM_VIEW_ZOOM_RESET,

    IDM_HELP_SHORTCUTS = 1501,
    IDM_HELP_ABOUT,

    IDM_RECENT_BASE = 2000,
    IDM_RECENT_MAX  = 2015
};

typedef enum {
    BANNER_NONE = 0,
    BANNER_CRASHED_DRAFTS,
    BANNER_FAST_RAW,
    BANNER_WORKBOOK_WARN
} BannerKind;

typedef enum {
    TB_ITEM_NONE = -1,
    TB_ITEM_BLOCK = 0,
    TB_ITEM_BOLD,
    TB_ITEM_ITALIC,
    TB_ITEM_UNDERLINE,
    TB_ITEM_STRIKE,
    TB_ITEM_BULLET,
    TB_ITEM_ORDERED,
    TB_ITEM_TASK,
    TB_ITEM_QUOTE,
    TB_ITEM_UNLINK,
    TB_ITEM_LINK,
    TB_ITEM_CODE,
    TB_ITEM_CODEBLOCK,
    TB_ITEM_HTML,
    TB_ITEM_TABLE,
    TB_ITEM_HR,
    TB_ITEM_MODE,
    TB_ITEM_COUNT
} ToolbarItem;

typedef enum {
    SB_HIT_NONE = 0,
    SB_HIT_WRAP,
    SB_HIT_ZOOM,
    SB_HIT_THEME
} StatusHit;

typedef struct MpWindow MpWindow;

typedef struct {
    HINSTANCE        hinst;
    wchar_t          exe_path[MP_RECOVERY_MAX_PATH];
    MpRuntimeProfile profile;
    MpRecoveryStore  store;
    MpThemePref      theme_pref;
    MpPalette        pal;

    MpWindow       **windows;
    size_t           window_count;
    size_t           window_cap;
    bool             quitting;
} MpApp;

static MpApp g_app;

struct MpWindow {
    HWND          hwnd;
    HWND          hwnd_toolbar;
    HWND          hwnd_status;
    HWND          hwnd_calc_tab;
    HWND          hwnd_sheet_tab;
    HWND          hwnd_banner;
    HWND          hwnd_toast;
    HMENU         menu_bar;
    HMENU         menu_recents;
    HMENU         menu_view;
    HMENU         menu_tools;

    MpEditorView *editor;
    MpFindBar    *find_bar;
    MpCalcPane   *calc_pane;
    MpSheetPane  *sheet_pane;

    UINT          dpi;
    int           zoom_pct;
    MpFonts       fonts;

    /* Document identity & recovery state */
    char              doc_id[40];
    char             *doc_name;
    wchar_t          *file_path;       /* NULL if untitled */
    bool              has_fingerprint;
    MpFileFingerprint disk_fp;
    bool              dirty;
    bool              externally_modified;
    bool              checkpoint_needed;
    bool              is_deferred;
    uint64_t          edit_gen;
    uint64_t          saved_bytes;
    uint64_t          prospective_bytes;
    uint64_t          wb_bytes_cache;
    bool              wb_bytes_dirty;
    bool              suppress_find_refresh;
    bool              syncing_live_links;
    MpWorkbook       *workbook;

    /* Cached editor status & find state */
    MpEditorStatus    status;
    MpFindResult      find_res;
    int               find_current;

    /* Sidebar & splitter state */
    bool              calc_open;
    bool              sheet_open;
    int               sidebar_w96;
    bool              dragging_splitter;
    RECT              rc_splitter;
    RECT              rc_calc_reserve;

    /* Toolbar interactive state */
    RECT              tb_rects[TB_ITEM_COUNT];
    bool              tb_visible[TB_ITEM_COUNT];
    int               tb_hover;
    int               tb_pressed;
    bool              tb_tracking;

    /* Statusbar interactive state */
    RECT              sb_rc_wrap;
    RECT              sb_rc_zoom;
    RECT              sb_rc_theme;
    StatusHit         sb_hover;
    bool              sb_tracking;

    /* Ribbon tab hover states */
    bool              calc_tab_hover;
    bool              sheet_tab_hover;
    bool              calc_tab_tracking;
    bool              sheet_tab_tracking;

    /* Document alert banner */
    BannerKind        banner_kind;
    char              banner_msg[320];
    char              banner_draft_id[40];
    RECT              banner_rc_btn[3];
    int               banner_btn_count;
    int               banner_hover;
    bool              banner_tracking;

    /* Toast */
    char              toast_msg[256];
    bool              toast_visible;

    /* Dynamic recent menu IDs */
    char              recent_menu_ids[15][40];
    size_t            recent_menu_count;
};

/* ============================================================================
 * String & Utility Helpers
 * ============================================================================ */

static void copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static wchar_t *utf8_to_wide(const char *s) {
    if (!s) s = "";
    return (wchar_t *)mp_utf8_to_utf16(s, strlen(s), NULL);
}

static char *wide_to_utf8(const wchar_t *w) {
    if (!w) w = L"";
    return mp_utf16_to_utf8((const uint16_t *)w, wcslen(w), NULL);
}

static wchar_t *wstrdup(const wchar_t *w) {
    if (!w) return NULL;
    size_t n = wcslen(w);
    wchar_t *out = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (out) memcpy(out, w, (n + 1) * sizeof(wchar_t));
    return out;
}

static char *basename_utf8_from_wide(const wchar_t *wpath) {
    if (!wpath || !wpath[0]) return mp_strdup("Untitled");
    const wchar_t *p = wpath;
    const wchar_t *last = wpath;
    while (*p) {
        if (*p == L'\\' || *p == L'/') last = p + 1;
        p++;
    }
    if (!*last) return mp_strdup("Untitled");
    char *u8 = wide_to_utf8(last);
    return u8 ? u8 : mp_strdup("Untitled");
}

static const char *theme_pref_to_str(MpThemePref p) {
    if (p == MP_THEME_LIGHT) return "light";
    if (p == MP_THEME_DARK)  return "dark";
    return "system";
}

static MpThemePref theme_pref_from_str(const char *s) {
    if (!s) return MP_THEME_SYSTEM;
    if (mp_ascii_casecmp(s, "light") == 0) return MP_THEME_LIGHT;
    if (mp_ascii_casecmp(s, "dark") == 0)  return MP_THEME_DARK;
    return MP_THEME_SYSTEM;
}

static bool is_edit_hwnd(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[32];
    if (GetClassNameW(hwnd, cls, 32) <= 0) return false;
    return _wcsicmp(cls, L"Edit") == 0;
}

/* Forward declarations */
static void mp_window_layout(MpWindow *w);
static void mp_window_update_title(MpWindow *w);
static void mp_window_update_status(MpWindow *w, bool recompute_bytes);
static void mp_window_show_toast(MpWindow *w, const char *msg);
static void mp_window_apply_theme_all(void);
static void mp_window_refresh_find(MpWindow *w, bool jump_to_nearest);
static bool mp_window_save(MpWindow *w, bool save_as);
static bool mp_window_open_path(MpWindow *w, const wchar_t *wpath, bool allow_create);
static bool mp_window_open_recovery_id(MpWindow *w, const char *id);
static MpWindow *mp_app_create_window(void);

/* ============================================================================
 * App Registry & Serialization Helpers
 * ============================================================================ */

static void app_register_window(MpWindow *w) {
    if (g_app.window_count >= g_app.window_cap) {
        size_t ncap = g_app.window_cap ? g_app.window_cap * 2 : 8;
        MpWindow **nv = (MpWindow **)realloc(g_app.windows, ncap * sizeof(*nv));
        if (!nv) return;
        g_app.windows = nv;
        g_app.window_cap = ncap;
    }
    g_app.windows[g_app.window_count++] = w;
}

static void app_unregister_window(MpWindow *w) {
    for (size_t i = 0; i < g_app.window_count; i++) {
        if (g_app.windows[i] == w) {
            memmove(&g_app.windows[i], &g_app.windows[i + 1],
                    (g_app.window_count - i - 1) * sizeof(*g_app.windows));
            g_app.window_count--;
            break;
        }
    }
}

static MpWindow *window_from_any_hwnd(HWND hwnd) {
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) root = hwnd;
    for (size_t i = 0; i < g_app.window_count; i++) {
        if (g_app.windows[i]->hwnd == root) return g_app.windows[i];
    }
    return NULL;
}

static bool mp_window_serialize_full(MpWindow *w, MpBuf *out) {
    mp_buf_init(out);
    if (!w || !w->editor) return true;
    size_t body_len = 0;
    char *body = mp_editor_get_body(w->editor, &body_len);
    if (!body) return false;
    bool ok = true;
    if (w->workbook && mp_workbook_has_content(w->workbook)) {
        int crlf = mp_editor_use_crlf(w->editor) ? 1 : 0;
        ok = mp_doc_serialize_workbook(body, body_len, w->workbook, crlf, out);
    } else {
        ok = mp_buf_push_bytes(out, body, body_len);
    }
    free(body);
    return ok;
}

static void mp_window_recompute_prospective_bytes(MpWindow *w) {
    if (!w || !w->editor) return;
    size_t body_bytes = mp_editor_get_body_byte_len(w->editor);
    if (!w->workbook || !mp_workbook_has_content(w->workbook)) {
        w->prospective_bytes = (uint64_t)body_bytes;
        w->wb_bytes_cache = 0;
        w->wb_bytes_dirty = false;
        return;
    }
    if (body_bytes <= 262144u) {
        MpBuf full;
        if (mp_window_serialize_full(w, &full)) {
            w->prospective_bytes = (uint64_t)full.len;
            w->wb_bytes_cache = (full.len >= body_bytes) ? (uint64_t)(full.len - body_bytes) : 0;
            w->wb_bytes_dirty = false;
        }
        mp_buf_free(&full);
        return;
    }
    /* Large document (>256 KB) with active workbook: O(1) body length + cached workbook suffix delta */
    if (w->wb_bytes_dirty) {
        MpBuf probe;
        mp_buf_init(&probe);
        int use_crlf = mp_editor_use_crlf(w->editor) ? 1 : 0;
        if (mp_doc_serialize_workbook("x", 1, w->workbook, use_crlf, &probe)) {
            w->wb_bytes_cache = (probe.len > 1) ? (uint64_t)(probe.len - 1) : 0;
            w->wb_bytes_dirty = false;
        }
        mp_buf_free(&probe);
    }
    w->prospective_bytes = (uint64_t)body_bytes + w->wb_bytes_cache;
}

static bool mp_window_write_checkpoint(MpWindow *w, bool mark_closed, char *err_buf, size_t err_cap) {
    if (!w || !w->doc_id[0]) return true;

    MpBuf full;
    if (!mp_window_serialize_full(w, &full)) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Out of memory serializing document.");
        return false;
    }
    w->prospective_bytes = (uint64_t)full.len;

    char *path_u8 = w->file_path ? wide_to_utf8(w->file_path) : NULL;
    MpRecoveryPatch patch;
    memset(&patch, 0, sizeof(patch));
    patch.name = w->doc_name ? w->doc_name : "Untitled";
    patch.set_path = true;
    patch.path = path_u8;
    patch.set_markdown = true;
    patch.markdown = full.data ? full.data : "";
    patch.markdown_len = full.len;
    patch.set_dirty = true;
    patch.dirty = w->dirty;
    patch.mode = (w->editor && mp_editor_mode(w->editor) == MP_MODE_RAW) ? "raw" : "formatted";
    patch.set_closed = true;
    patch.closed = mark_closed;
    patch.set_fingerprint = true;
    patch.has_fingerprint = w->has_fingerprint;
    patch.disk_fingerprint = w->disk_fp;

    bool ok = true;
    if (mark_closed && w->is_deferred && !w->dirty && !w->file_path && full.len == 0) {
        /* Untouched blank window: close without creating a disk file */
        ok = mp_recovery_close(&g_app.store, w->doc_id, NULL, err_buf, err_cap);
    } else {
        if (w->is_deferred) {
            ok = mp_recovery_persist(&g_app.store, w->doc_id, NULL, err_buf, err_cap);
            if (ok) w->is_deferred = false;
        }
        if (ok) {
            ok = mp_recovery_update(&g_app.store, w->doc_id, &patch, NULL, err_buf, err_cap);
        }
        if (ok && mark_closed) {
            ok = mp_recovery_close(&g_app.store, w->doc_id, NULL, err_buf, err_cap);
        }
    }
    if (ok) w->checkpoint_needed = false;

    free(path_u8);
    mp_buf_free(&full);
    return ok;
}

static void mp_window_schedule_checkpoint(MpWindow *w) {
    if (!w || !w->hwnd) return;
    w->checkpoint_needed = true;
    SetTimer(w->hwnd, TIMER_CHECKPOINT, 1200, NULL);
}

/* ============================================================================
 * Toast & Alert Banner
 * ============================================================================ */

static void mp_window_show_toast(MpWindow *w, const char *msg) {
    if (!w || !w->hwnd_toast || !msg || !msg[0]) return;
    copy_cstr(w->toast_msg, sizeof(w->toast_msg), msg);
    w->toast_visible = true;
    mp_window_layout(w);
    ShowWindow(w->hwnd_toast, SW_SHOWNOACTIVATE);
    InvalidateRect(w->hwnd_toast, NULL, FALSE);
    SetTimer(w->hwnd, TIMER_TOAST, 2600, NULL);
}

static void mp_window_hide_banner(MpWindow *w) {
    if (!w) return;
    w->banner_kind = BANNER_NONE;
    w->banner_msg[0] = '\0';
    w->banner_draft_id[0] = '\0';
    w->banner_btn_count = 0;
    if (w->hwnd_banner) ShowWindow(w->hwnd_banner, SW_HIDE);
    mp_window_layout(w);
}

static void mp_window_show_banner(MpWindow *w, BannerKind kind, const char *msg, const char *draft_id) {
    if (!w) return;
    w->banner_kind = kind;
    copy_cstr(w->banner_msg, sizeof(w->banner_msg), msg ? msg : "");
    copy_cstr(w->banner_draft_id, sizeof(w->banner_draft_id), draft_id ? draft_id : "");
    w->banner_hover = -1;
    if (w->hwnd_banner) {
        ShowWindow(w->hwnd_banner, SW_SHOWNOACTIVATE);
        mp_window_layout(w);
        InvalidateRect(w->hwnd_banner, NULL, FALSE);
    }
}

static void mp_window_check_crashed_drafts(MpWindow *w) {
    if (!w) return;
    const char **open_ids = NULL;
    if (g_app.window_count > 0) {
        open_ids = (const char **)calloc(g_app.window_count, sizeof(*open_ids));
        if (open_ids) {
            for (size_t i = 0; i < g_app.window_count; i++) {
                open_ids[i] = g_app.windows[i]->doc_id;
            }
        }
    }
    MpCrashedDraft *drafts = NULL;
    size_t count = 0;
    if (mp_recovery_crashed_drafts(&g_app.store, open_ids, g_app.window_count, &drafts, &count) && count > 0) {
        char msg[256];
        if (count == 1) {
            snprintf(msg, sizeof(msg), "1 unsaved draft from an earlier session was found (%s).",
                     (drafts[0].title && drafts[0].title[0]) ? drafts[0].title : "Untitled");
        } else {
            snprintf(msg, sizeof(msg), "%lu unsaved drafts from an earlier session were found.",
                     (unsigned long)count);
        }
        mp_window_show_banner(w, BANNER_CRASHED_DRAFTS, msg, drafts[0].id);
        mp_crashed_drafts_free(drafts, count);
    }
    free(open_ids);
}

/* ============================================================================
 * Theme, Zoom & Mode Actions
 * ============================================================================ */

static void mp_window_apply_visuals(MpWindow *w) {
    if (!w || !w->hwnd) return;
    mp_os_apply_dark_titlebar(w->hwnd, g_app.pal.is_dark);
    if (w->editor)     mp_editor_set_theme(w->editor, &g_app.pal, &w->fonts);
    if (w->find_bar)   mp_find_bar_set_theme(w->find_bar, &g_app.pal, &w->fonts);
    if (w->calc_pane)  mp_calc_pane_set_theme(w->calc_pane, &g_app.pal, &w->fonts);
    if (w->sheet_pane) mp_sheet_pane_set_theme(w->sheet_pane, &g_app.pal, &w->fonts);
    mp_window_layout(w);
    InvalidateRect(w->hwnd, NULL, TRUE);
    if (w->hwnd_toolbar)   InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
    if (w->hwnd_status)    InvalidateRect(w->hwnd_status, NULL, FALSE);
    if (w->hwnd_calc_tab)  InvalidateRect(w->hwnd_calc_tab, NULL, FALSE);
    if (w->hwnd_sheet_tab) InvalidateRect(w->hwnd_sheet_tab, NULL, FALSE);
    if (w->hwnd_banner)    InvalidateRect(w->hwnd_banner, NULL, FALSE);
    if (w->hwnd_toast)     InvalidateRect(w->hwnd_toast, NULL, FALSE);
}

static void mp_window_apply_theme_all(void) {
    mp_theme_get_palette(g_app.theme_pref, &g_app.pal);
    for (size_t i = 0; i < g_app.window_count; i++) {
        mp_window_apply_visuals(g_app.windows[i]);
    }
}

static void mp_app_set_theme(MpThemePref pref) {
    g_app.theme_pref = pref;
    char err[128];
    mp_recovery_set_theme(&g_app.store, theme_pref_to_str(pref), err, sizeof(err));
    mp_window_apply_theme_all();
}

static void mp_window_set_zoom(MpWindow *w, int pct) {
    if (!w) return;
    if (pct < 50) pct = 50;
    if (pct > 250) pct = 250;
    if (pct == w->zoom_pct) return;
    w->zoom_pct = pct;
    mp_fonts_free(&w->fonts);
    mp_fonts_init(&w->fonts, w->dpi, w->zoom_pct);
    mp_window_apply_visuals(w);
    char msg[64];
    snprintf(msg, sizeof(msg), "Zoom %d%%", w->zoom_pct);
    mp_window_show_toast(w, msg);
}

static void mp_window_adjust_zoom(MpWindow *w, int delta) {
    if (!w) return;
    mp_window_set_zoom(w, w->zoom_pct + delta);
}

static void mp_window_toggle_mode(MpWindow *w) {
    if (!w || !w->editor) return;
    MpEditorMode cur = mp_editor_mode(w->editor);
    MpEditorMode next = (cur == MP_MODE_FORMATTED) ? MP_MODE_RAW : MP_MODE_FORMATTED;
    if (mp_editor_switch_mode(w->editor, next)) {
        if (next == MP_MODE_FORMATTED && w->banner_kind == BANNER_FAST_RAW) {
            mp_window_hide_banner(w);
        }
        mp_window_update_status(w, false);
        if (w->hwnd_toolbar) InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
        if (mp_find_bar_is_open(w->find_bar)) mp_window_refresh_find(w, false);
        mp_window_schedule_checkpoint(w);
    } else {
        mp_window_show_toast(w, "Document stays in Raw mode to preserve structure");
    }
}

/* ============================================================================
 * Sidebar & Transfer Actions
 * ============================================================================ */

static void mp_window_set_calc_open(MpWindow *w, bool open, bool focus_target) {
    if (!w) return;
    w->calc_open = open;
    if (w->calc_pane) {
        ShowWindow(mp_calc_pane_hwnd(w->calc_pane), open ? SW_SHOW : SW_HIDE);
    }
    mp_window_layout(w);
    if (w->hwnd_calc_tab) InvalidateRect(w->hwnd_calc_tab, NULL, FALSE);
    if (focus_target) {
        if (open && w->calc_pane) mp_calc_pane_focus(w->calc_pane);
        else if (!open && w->editor) SetFocus(mp_editor_hwnd(w->editor));
    }
}

static void mp_window_set_sheet_open(MpWindow *w, bool open, bool focus_target) {
    if (!w) return;
    if (!open && w->sheet_pane) {
        mp_sheet_pane_commit_editing(w->sheet_pane);
    }
    w->sheet_open = open;
    if (w->sheet_pane) {
        ShowWindow(mp_sheet_pane_hwnd(w->sheet_pane), open ? SW_SHOW : SW_HIDE);
    }
    mp_window_layout(w);
    if (w->hwnd_sheet_tab) InvalidateRect(w->hwnd_sheet_tab, NULL, FALSE);
    if (focus_target) {
        if (open && w->sheet_pane) mp_sheet_pane_focus(w->sheet_pane);
        else if (!open && w->editor) SetFocus(mp_editor_hwnd(w->editor));
    }
}

static void mp_window_send_to_calc(MpWindow *w) {
    if (!w || !w->editor || !w->calc_pane) return;
    size_t slen = 0;
    char *sel = mp_editor_get_selection_text(w->editor, &slen);
    mp_window_set_calc_open(w, true, true);
    if (sel && slen > 0) {
        mp_calc_pane_receive(w->calc_pane, sel);
    }
    free(sel);
}

static void mp_window_eval_inline(MpWindow *w) {
    if (!w || !w->editor || !w->calc_pane) return;
    size_t slen = 0;
    char *sel = mp_editor_get_selection_text(w->editor, &slen);
    if (!sel || slen == 0) {
        free(sel);
        mp_window_show_toast(w, "Select a number or expression first");
        return;
    }
    char append_buf[192];
    if (mp_calc_pane_eval_inline(w->calc_pane, sel, append_buf, sizeof(append_buf))) {
        mp_editor_insert_text(w->editor, append_buf, strlen(append_buf), true);
    } else {
        mp_window_show_toast(w, "Could not evaluate selection inline");
    }
    free(sel);
}

static void mp_window_send_to_sheet(MpWindow *w) {
    if (!w || !w->editor || !w->sheet_pane) return;
    size_t slen = 0;
    char *sel = mp_editor_get_selection_text(w->editor, &slen);
    mp_window_set_sheet_open(w, true, true);
    if (sel && slen > 0) {
        mp_sheet_pane_receive_text(w->sheet_pane, sel);
    }
    free(sel);
}

static void mp_window_insert_from_sheet(MpWindow *w) {
    if (!w || !w->editor || !w->sheet_pane) return;
    MpBuf md;
    mp_buf_init(&md);
    bool is_table = false;
    if (mp_sheet_pane_get_selection_spec(w->sheet_pane, &md, &is_table) && md.len > 0) {
        (void)is_table;
        mp_editor_insert_text(w->editor, md.data, md.len, false);
        SetFocus(mp_editor_hwnd(w->editor));
    } else {
        mp_window_show_toast(w, "No spreadsheet selection to insert");
    }
    mp_buf_free(&md);
}

/* ============================================================================
 * Find & Replace Engine Wiring
 * ============================================================================ */

static void mp_window_update_find_highlights(MpWindow *w, bool scroll_to_current) {
    if (!w || !w->editor) return;
    mp_editor_set_find_highlights(w->editor, w->find_res.items, w->find_res.count, w->find_current);
    if (scroll_to_current && w->find_current >= 0 && (size_t)w->find_current < w->find_res.count) {
        const MpFindMatch *m = &w->find_res.items[w->find_current];
        mp_editor_select_range(w->editor, m->start, m->end, true);
    }
    if (w->find_res.error[0]) {
        mp_find_bar_set_count(w->find_bar, w->find_res.error, true);
    } else if (w->find_res.count == 0) {
        char *q = NULL;
        mp_find_bar_get_state(w->find_bar, &q, NULL, NULL);
        mp_find_bar_set_count(w->find_bar, (q && q[0]) ? "No matches" : "", false);
        free(q);
    } else {
        char buf[64];
        snprintf(buf, sizeof(buf), "%d of %lu%s",
                 w->find_current + 1,
                 (unsigned long)w->find_res.count,
                 w->find_res.truncated ? "+" : "");
        mp_find_bar_set_count(w->find_bar, buf, false);
    }
}

static void mp_window_refresh_find_from(MpWindow *w, bool jump_to_nearest,
                                        bool use_min_offset, size_t min_offset) {
    if (!w || !w->editor || !w->find_bar) return;
    mp_find_result_free(&w->find_res);
    mp_find_result_init(&w->find_res);
    w->find_current = -1;

    if (!mp_find_bar_is_open(w->find_bar)) {
        mp_editor_set_find_highlights(w->editor, NULL, 0, -1);
        return;
    }

    char *query = NULL;
    MpFindOptions opts;
    memset(&opts, 0, sizeof(opts));
    mp_find_bar_get_state(w->find_bar, &query, NULL, &opts);
    if (!query || !query[0]) {
        free(query);
        mp_window_update_find_highlights(w, false);
        return;
    }

    size_t body_len = 0;
    char *body = mp_editor_get_body(w->editor, &body_len);
    if (body) {
        mp_find_matches(body, body_len, query, strlen(query), &opts, &w->find_res);
        free(body);
    }
    free(query);

    if (w->find_res.count > 0) {
        size_t search_from = min_offset;
        if (!use_min_offset) {
            size_t sel_from = 0, sel_to = 0;
            mp_editor_get_selection_range(w->editor, &sel_from, &sel_to);
            search_from = sel_from;
        }
        w->find_current = 0;
        for (size_t i = 0; i < w->find_res.count; i++) {
            if (w->find_res.items[i].start >= search_from) {
                w->find_current = (int)i;
                break;
            }
        }
    }
    mp_window_update_find_highlights(w, jump_to_nearest && w->find_res.count > 0);
}

static void mp_window_refresh_find(MpWindow *w, bool jump_to_nearest) {
    mp_window_refresh_find_from(w, jump_to_nearest, false, 0);
}

static void mp_window_open_find(MpWindow *w, bool show_replace) {
    if (!w || !w->find_bar) return;
    char *prefill = NULL;
    if (w->editor) {
        size_t slen = 0;
        char *sel = mp_editor_get_selection_text(w->editor, &slen);
        if (sel && slen > 0 && slen < 128 && !strchr(sel, '\n') && !strchr(sel, '\r')) {
            prefill = sel;
        } else {
            free(sel);
        }
    }
    mp_find_bar_open(w->find_bar, show_replace, prefill);
    free(prefill);
    mp_window_layout(w);
}

static void mp_window_edit_link(MpWindow *w) {
    if (!w || !w->editor) return;
    char *init_label = NULL;
    char *init_href  = NULL;
    bool has_existing = mp_editor_get_link_at_caret(w->editor, &init_label, &init_href);
    if (!has_existing) {
        size_t slen = 0;
        init_label = mp_editor_get_selection_text(w->editor, &slen);
    }
    bool live_link = false;
    if (init_href) {
        live_link = mp_is_live_cell_link(init_href, strlen(init_href), NULL, NULL);
    }
    if (live_link) {
        mp_window_show_toast(w, "Live spreadsheet cell links are managed by the Spreadsheet pane");
        free(init_label);
        free(init_href);
        return;
    }
    char *out_label = NULL;
    char *out_href  = NULL;
    HWND self_hwnd = w->hwnd;
    if (mp_dialog_edit_link(self_hwnd, &g_app.pal, &w->fonts,
                            init_label ? init_label : "",
                            init_href ? init_href : "",
                            false, &out_label, &out_href)) {
        if (IsWindow(self_hwnd) && !g_app.quitting && w->editor) {
            mp_editor_apply_link(w->editor, out_label ? out_label : "", out_href ? out_href : "");
        }
        free(out_label);
        free(out_href);
    }
    free(init_label);
    free(init_href);
}

/* ============================================================================
 * File Open / Save / New / Recovery Flows
 * ============================================================================ */

static void mp_window_replace_workbook(MpWindow *w, MpWorkbook *wb) {
    MpWorkbook *old = w->workbook;
    w->workbook = wb ? wb : mp_workbook_create();
    w->wb_bytes_dirty = true;
    if (w->sheet_pane) mp_sheet_pane_set_workbook(w->sheet_pane, w->workbook);
    if (old) mp_workbook_free(old);
}

static void mp_window_sync_live_links(MpWindow *w, const char *skip_id) {
    if (!w || !w->workbook || !w->editor || w->syncing_live_links) return;
    if (w->workbook->linked_count == 0) return;

    w->syncing_live_links = true;
    MpWbEval *ev = mp_workbook_eval_create(w->workbook);
    if (ev) {
        for (size_t i = 0; i < w->workbook->linked_count; i++) {
            MpLinkedCell *lc = &w->workbook->linked_cells[i];
            if (!lc->id) continue;
            if (skip_id && strcmp(lc->id, skip_id) == 0) continue;

            MpBuf disp;
            mp_buf_init(&disp);
            bool broken = (!lc->sheet_id || !lc->address ||
                           !mp_workbook_find_sheet_by_id(w->workbook, lc->sheet_id));
            if (broken) {
                mp_buf_push_cstr(&disp, "#REF!");
            } else {
                MpVal val = mp_workbook_eval_context(ev, lc->sheet_id, lc->address);
                mp_val_format(&val, &disp);
                mp_val_free(&val);
            }
            const char *raw_txt = (disp.data && disp.len > 0) ? disp.data : "";
            mp_workbook_set_linked_cell(w->workbook, lc->id, lc->sheet_id,
                                        broken ? NULL : lc->address, raw_txt);

            /* Escape Markdown link syntax (or emit U+200B for empty cells) for the editor label */
            MpBuf esc;
            mp_buf_init(&esc);
            if (raw_txt[0] == '\0') {
                mp_buf_push_bytes(&esc, "\xE2\x80\x8B", 3);
            } else {
                mp_escape_linked_text(raw_txt, strlen(raw_txt), &esc);
            }
            if (!esc.oom && esc.data) {
                mp_editor_update_live_link_text(w->editor, lc->id, esc.data);
            }
            mp_buf_free(&esc);
            mp_buf_free(&disp);
        }
        mp_workbook_eval_free(ev);
    }
    w->wb_bytes_dirty = true;
    w->syncing_live_links = false;
}

static bool mp_window_load_document_bytes(MpWindow *w, const char *raw_utf8, size_t raw_len,
                                          const wchar_t *wpath, const char *display_name,
                                          bool has_fp, const MpFileFingerprint *fp,
                                          bool dirty, MpEditorMode preferred_mode,
                                          bool force_preferred_mode) {
    MpDocParseResult parsed;
    memset(&parsed, 0, sizeof(parsed));
    if (!mp_doc_parse_workbook(raw_utf8 ? raw_utf8 : "", raw_len, &parsed)) {
        return false;
    }

    MpEditorMode mode = preferred_mode;
    bool fast_raw = false;
    if (!force_preferred_mode) {
        if (parsed.body_len > FAST_RAW_THRESHOLD_BYTES) {
            mode = MP_MODE_RAW;
            fast_raw = true;
        } else {
            MpRawReason reason = MP_RAW_NONE;
            if (mp_md_needs_raw_preservation(parsed.body, parsed.body_len, &reason)) {
                mode = MP_MODE_RAW;
            }
        }
    }

    mp_window_replace_workbook(w, parsed.workbook);
    parsed.workbook = NULL; /* ownership transferred */

    mp_editor_set_body(w->editor, parsed.body ? parsed.body : "", parsed.body_len, mode);

    free(w->file_path);
    w->file_path = wpath ? wstrdup(wpath) : NULL;
    free(w->doc_name);
    w->doc_name = display_name ? mp_strdup(display_name) : basename_utf8_from_wide(wpath);
    w->has_fingerprint = has_fp;
    if (has_fp && fp) w->disk_fp = *fp;
    else memset(&w->disk_fp, 0, sizeof(w->disk_fp));
    w->dirty = dirty;
    w->externally_modified = false;
    w->saved_bytes = has_fp ? (uint64_t)raw_len : 0;
    w->prospective_bytes = (uint64_t)raw_len;

    if (fast_raw) {
        char sz[32], msg[192];
        mp_format_bytes((uint64_t)raw_len, sz, sizeof(sz));
        snprintf(msg, sizeof(msg), "Opened large document (%s) in Raw mode for speed.", sz);
        mp_window_show_banner(w, BANNER_FAST_RAW, msg, NULL);
    } else if (parsed.warning && parsed.warning[0]) {
        mp_window_show_banner(w, BANNER_WORKBOOK_WARN, parsed.warning, NULL);
    } else {
        mp_window_hide_banner(w);
    }

    mp_doc_parse_result_free(&parsed);
    mp_window_update_title(w);
    mp_window_update_status(w, true);
    if (w->hwnd_toolbar) InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
    return true;
}

static MpWindow *mp_app_find_window_by_path(const wchar_t *wpath) {
    if (!wpath || !wpath[0]) return NULL;
    for (size_t i = 0; i < g_app.window_count; i++) {
        MpWindow *ew = g_app.windows[i];
        if (ew && ew->file_path && _wcsicmp(ew->file_path, wpath) == 0) {
            return ew;
        }
    }
    return NULL;
}

static bool mp_window_open_path(MpWindow *w, const wchar_t *wpath, bool allow_create) {
    if (!w || !wpath || !wpath[0]) return false;

    /* Activate existing window if this file path is already open elsewhere */
    MpWindow *existing = mp_app_find_window_by_path(wpath);
    if (existing && existing != w) {
        if (IsIconic(existing->hwnd)) ShowWindow(existing->hwnd, SW_RESTORE);
        SetForegroundWindow(existing->hwnd);
        return true;
    }

    MpBuf content;
    mp_buf_init(&content);
    MpFileFingerprint fp;
    memset(&fp, 0, sizeof(fp));
    char err[256];
    err[0] = '\0';

    bool exists = false;
    if (mp_file_fingerprint(wpath, &fp, err, sizeof(err))) {
        exists = fp.exists;
    }

    if (!exists) {
        if (!allow_create) {
            MessageBoxW(w->hwnd, L"The selected file could not be found.", L"Markpad", MB_OK | MB_ICONERROR);
            return false;
        }
        char *name = basename_utf8_from_wide(wpath);
        mp_window_load_document_bytes(w, "", 0, wpath, name, false, NULL, false, MP_MODE_FORMATTED, true);
        free(name);
        mp_window_schedule_checkpoint(w);
        return true;
    }

    if (!mp_read_utf8_file(wpath, &content, &fp, err, sizeof(err))) {
        wchar_t *werr = utf8_to_wide(err[0] ? err : "Could not read file as valid UTF-8.");
        MessageBoxW(w->hwnd, werr ? werr : L"Could not read file as valid UTF-8.", L"Open Failed — Markpad", MB_OK | MB_ICONERROR);
        free(werr);
        mp_buf_free(&content);
        return false;
    }

    char *name = basename_utf8_from_wide(wpath);
    mp_window_load_document_bytes(w, content.data ? content.data : "", content.len,
                                  wpath, name, true, &fp, false, MP_MODE_FORMATTED, false);
    free(name);
    mp_buf_free(&content);

    /* Ensure recovery record tracks opened file */
    char cerr[128];
    mp_window_write_checkpoint(w, false, cerr, sizeof(cerr));
    return true;
}

static bool mp_window_open_recovery_id(MpWindow *w, const char *id) {
    if (!w || !id || !id[0]) return false;

    /* If already open in another window, activate that window */
    for (size_t i = 0; i < g_app.window_count; i++) {
        if (strcmp(g_app.windows[i]->doc_id, id) == 0) {
            SetForegroundWindow(g_app.windows[i]->hwnd);
            if (IsIconic(g_app.windows[i]->hwnd)) ShowWindow(g_app.windows[i]->hwnd, SW_RESTORE);
            return true;
        }
    }

    MpRecoveryEntry entry;
    memset(&entry, 0, sizeof(entry));
    char err[256];
    if (!mp_recovery_get(&g_app.store, id, &entry, err, sizeof(err))) {
        wchar_t *we = utf8_to_wide(err[0] ? err : "Could not open draft.");
        MessageBoxW(w->hwnd, we ? we : L"Could not open draft.", L"Markpad", MB_OK | MB_ICONERROR);
        free(we);
        return false;
    }

    /* Check if we should reuse current window or spawn a new one */
    MpRecoveryMeta cur_meta;
    memset(&cur_meta, 0, sizeof(cur_meta));
    bool reuse = false;
    if (mp_recovery_get_meta(&g_app.store, w->doc_id, &cur_meta)) {
        reuse = mp_is_reusable_blank_doc(&cur_meta) && !w->dirty && !w->file_path;
        mp_recovery_meta_free(&cur_meta);
    }

    MpWindow *target = w;
    if (!reuse) {
        target = mp_app_create_window();
        if (!target) {
            mp_recovery_entry_free(&entry);
            return false;
        }
        /* Clean up the unused temporary deferred slot created by WM_CREATE */
        char cerr[128];
        mp_recovery_close(&g_app.store, target->doc_id, NULL, cerr, sizeof(cerr));
        mp_recovery_forget(&g_app.store, target->doc_id, cerr, sizeof(cerr));
    } else {
        /* Forget/close the temporary blank record we're replacing */
        char cerr[128];
        mp_recovery_close(&g_app.store, target->doc_id, NULL, cerr, sizeof(cerr));
    }

    copy_cstr(target->doc_id, sizeof(target->doc_id), entry.meta.id);
    target->is_deferred = false;

    wchar_t *wpath = entry.meta.path ? utf8_to_wide(entry.meta.path) : NULL;
    MpEditorMode pref_mode = (mp_ascii_casecmp(entry.meta.mode, "raw") == 0) ? MP_MODE_RAW : MP_MODE_FORMATTED;

    /* If clean saved file on disk, reload latest disk bytes if available */
    if (!entry.meta.dirty && wpath && wpath[0]) {
        MpBuf disk;
        mp_buf_init(&disk);
        MpFileFingerprint fp;
        memset(&fp, 0, sizeof(fp));
        char rerr[128];
        if (mp_read_utf8_file(wpath, &disk, &fp, rerr, sizeof(rerr))) {
            mp_window_load_document_bytes(target, disk.data ? disk.data : "", disk.len,
                                          wpath, entry.meta.name, true, &fp, false, pref_mode, false);
            mp_buf_free(&disk);
            free(wpath);
            mp_recovery_entry_free(&entry);
            char cerr[128];
            mp_window_write_checkpoint(target, false, cerr, sizeof(cerr));
            return true;
        }
        mp_buf_free(&disk);
    }

    mp_window_load_document_bytes(target, entry.markdown ? entry.markdown : "", entry.markdown_len,
                                  wpath, entry.meta.name,
                                  entry.meta.has_fingerprint, &entry.meta.disk_fingerprint,
                                  entry.meta.dirty, pref_mode, true);
    free(wpath);
    mp_recovery_entry_free(&entry);

    char cerr[128];
    mp_window_write_checkpoint(target, false, cerr, sizeof(cerr));
    return true;
}

static bool mp_window_save(MpWindow *w, bool save_as) {
    if (!w || !w->editor) return false;
    if (w->sheet_pane) mp_sheet_pane_commit_editing(w->sheet_pane);

    wchar_t target_path[MP_RECOVERY_MAX_PATH];
    target_path[0] = L'\0';

    if (!save_as && w->file_path && w->file_path[0]) {
        wcsncpy(target_path, w->file_path, MP_RECOVERY_MAX_PATH - 1);
        target_path[MP_RECOVERY_MAX_PATH - 1] = L'\0';

        /* External change detection before overwriting */
        if (w->has_fingerprint) {
            MpFileFingerprint now_fp;
            memset(&now_fp, 0, sizeof(now_fp));
            char fperr[128];
            if (mp_file_fingerprint(target_path, &now_fp, fperr, sizeof(fperr)) &&
                now_fp.exists && strcmp(now_fp.hash, w->disk_fp.hash) != 0) {
                w->externally_modified = true;
                mp_window_update_status(w, false);
                HWND self_hwnd = w->hwnd;
                MpConflictChoice ch = mp_dialog_external_conflict(self_hwnd, &g_app.pal, &w->fonts, w->doc_name);
                if (!IsWindow(self_hwnd) || g_app.quitting) return false;
                if (ch == MP_CONFLICT_CANCEL) return false;
                if (ch == MP_CONFLICT_SAVE_COPY) {
                    save_as = true;
                }
            }
        }
    } else {
        save_as = true;
    }

    if (save_as) {
        HWND self_hwnd = w->hwnd;
        wchar_t *suggested = w->file_path ? wstrdup(w->file_path) : utf8_to_wide(w->doc_name ? w->doc_name : "Untitled.md");
        bool picked = mp_dialog_save_file(self_hwnd, suggested, target_path);
        free(suggested);
        if (!picked || !IsWindow(self_hwnd) || g_app.quitting) return false;
    }

    uint64_t snap_gen = w->edit_gen;
    MpBuf full;
    if (!mp_window_serialize_full(w, &full)) {
        MessageBoxW(w->hwnd, L"Out of memory while preparing document for save.", L"Save Failed — Markpad", MB_OK | MB_ICONERROR);
        return false;
    }

    MpFileFingerprint new_fp;
    memset(&new_fp, 0, sizeof(new_fp));
    char err[256];
    err[0] = '\0';
    if (!mp_write_utf8_file_atomic(target_path, full.data ? full.data : "", full.len, &new_fp, err, sizeof(err))) {
        wchar_t *we = utf8_to_wide(err[0] ? err : "Could not write file.");
        MessageBoxW(w->hwnd, we ? we : L"Could not write file.", L"Save Failed — Markpad", MB_OK | MB_ICONERROR);
        free(we);
        mp_buf_free(&full);
        return false;
    }

    free(w->file_path);
    w->file_path = wstrdup(target_path);
    free(w->doc_name);
    w->doc_name = basename_utf8_from_wide(target_path);
    w->has_fingerprint = true;
    w->disk_fp = new_fp;
    w->externally_modified = false;
    w->saved_bytes = (uint64_t)full.len;
    w->prospective_bytes = (uint64_t)full.len;
    if (w->edit_gen == snap_gen) {
        w->dirty = false;
    }
    mp_buf_free(&full);

    char cerr[128];
    mp_window_write_checkpoint(w, false, cerr, sizeof(cerr));
    mp_window_update_title(w);
    mp_window_update_status(w, false);
    mp_window_show_toast(w, "Saved");
    return true;
}

static void mp_window_open_dialog(MpWindow *w) {
    HWND self_hwnd = w->hwnd;
    wchar_t path[MP_RECOVERY_MAX_PATH];
    if (!mp_dialog_open_file(self_hwnd, path)) return;
    if (!IsWindow(self_hwnd) || g_app.quitting) return;

    MpWindow *existing = mp_app_find_window_by_path(path);
    if (existing) {
        if (IsIconic(existing->hwnd)) ShowWindow(existing->hwnd, SW_RESTORE);
        SetForegroundWindow(existing->hwnd);
        return;
    }

    MpRecoveryMeta cur_meta;
    memset(&cur_meta, 0, sizeof(cur_meta));
    bool reuse = false;
    if (mp_recovery_get_meta(&g_app.store, w->doc_id, &cur_meta)) {
        reuse = mp_is_reusable_blank_doc(&cur_meta) && !w->dirty && !w->file_path;
        mp_recovery_meta_free(&cur_meta);
    }
    MpWindow *target = reuse ? w : mp_app_create_window();
    if (target) mp_window_open_path(target, path, false);
}

static void mp_window_new_document(MpWindow *w) {
    if (!w) return;
    /* Preserve current draft checkpoint before resetting or opening fresh doc */
    if (w->dirty || w->file_path) {
        MpWindow *nw = mp_app_create_window();
        if (nw) SetForegroundWindow(nw->hwnd);
        return;
    }
    mp_window_replace_workbook(w, mp_workbook_create());
    mp_editor_set_body(w->editor, "", 0, MP_MODE_FORMATTED);
    mp_window_update_title(w);
    mp_window_update_status(w, true);
}

static void mp_window_show_recents(MpWindow *w) {
    HWND self_hwnd = w->hwnd;
    for (;;) {
        if (!IsWindow(self_hwnd) || g_app.quitting) return;
        MpRecoveryListItem *items = NULL;
        size_t count = 0;
        if (!mp_recovery_list(&g_app.store, &items, &count)) return;
        char sel_id[40];
        MpRecentDialogAction act = mp_dialog_show_recents(self_hwnd, &g_app.pal, &w->fonts,
                                                          items, count, w->doc_id, sel_id);
        mp_recovery_list_free(items, count);
        if (!IsWindow(self_hwnd) || g_app.quitting) return;

        if (act == MP_RECENT_OPEN && sel_id[0]) {
            mp_window_open_recovery_id(w, sel_id);
            return;
        }
        if (act == MP_RECENT_FORGET && sel_id[0]) {
            if (strcmp(sel_id, w->doc_id) == 0) {
                mp_window_show_toast(w, "Close this document before forgetting its draft");
                continue;
            }
            char err[128];
            if (mp_recovery_forget(&g_app.store, sel_id, err, sizeof(err))) {
                mp_window_show_toast(w, "Draft removed from recents");
                if (w->banner_kind == BANNER_CRASHED_DRAFTS && strcmp(w->banner_draft_id, sel_id) == 0) {
                    mp_window_hide_banner(w);
                }
            }
            continue;
        }
        return;
    }
}

/* ============================================================================
 * Title, Status & Menu Sync
 * ============================================================================ */

static void mp_window_update_title(MpWindow *w) {
    if (!w || !w->hwnd) return;
    char title_u8[256];
    snprintf(title_u8, sizeof(title_u8), "%s%s \xE2\x80\x94 Markpad",
             w->dirty ? "* " : "",
             (w->doc_name && w->doc_name[0]) ? w->doc_name : "Untitled");
    wchar_t *wt = utf8_to_wide(title_u8);
    if (wt) {
        SetWindowTextW(w->hwnd, wt);
        free(wt);
    }
}

static void mp_window_update_status(MpWindow *w, bool recompute_bytes) {
    if (!w) return;
    if (w->editor) mp_editor_get_status(w->editor, &w->status);
    if (recompute_bytes) mp_window_recompute_prospective_bytes(w);
    if (w->hwnd_status) InvalidateRect(w->hwnd_status, NULL, FALSE);
    if (w->hwnd_toolbar) InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
}

static void mp_window_sync_menus(MpWindow *w) {
    if (!w || !w->menu_bar) return;

    /* Word wrap & theme radios */
    if (w->menu_view) {
        bool wrap = w->editor ? mp_editor_word_wrap(w->editor) : true;
        CheckMenuItem(w->menu_view, IDM_VIEW_WORD_WRAP, MF_BYCOMMAND | (wrap ? MF_CHECKED : MF_UNCHECKED));
        UINT checked_theme = IDM_VIEW_THEME_SYSTEM;
        if (g_app.theme_pref == MP_THEME_LIGHT) checked_theme = IDM_VIEW_THEME_LIGHT;
        else if (g_app.theme_pref == MP_THEME_DARK) checked_theme = IDM_VIEW_THEME_DARK;
        CheckMenuRadioItem(w->menu_view, IDM_VIEW_THEME_SYSTEM, IDM_VIEW_THEME_DARK, checked_theme, MF_BYCOMMAND);
    }

    if (w->menu_tools) {
        ModifyMenuW(w->menu_tools, IDM_TOOLS_CALC_TOGGLE, MF_BYCOMMAND | MF_STRING,
                    IDM_TOOLS_CALC_TOGGLE,
                    w->calc_open ? L"Hide Calculator\tAlt+Shift+Down" : L"Show Calculator\tAlt+Shift+Up");
        ModifyMenuW(w->menu_tools, IDM_TOOLS_SHEET_TOGGLE, MF_BYCOMMAND | MF_STRING,
                    IDM_TOOLS_SHEET_TOGGLE,
                    w->sheet_open ? L"Hide Spreadsheet\tCtrl+Alt+Down" : L"Show Spreadsheet\tCtrl+Alt+Up");
    }

    /* Rebuild Recent Files & Drafts submenu */
    if (w->menu_recents) {
        while (GetMenuItemCount(w->menu_recents) > 0) {
            DeleteMenu(w->menu_recents, 0, MF_BYPOSITION);
        }
        w->recent_menu_count = 0;

        MpRecoveryListItem *items = NULL;
        size_t count = 0;
        if (mp_recovery_list(&g_app.store, &items, &count)) {
            size_t show = count > 15 ? 15 : count;
            for (size_t i = 0; i < show; i++) {
                copy_cstr(w->recent_menu_ids[i], 40, items[i].id);
                w->recent_menu_count++;
                char label[256];
                snprintf(label, sizeof(label), "%s%s%s",
                         items[i].is_draft ? "* " : "",
                         (items[i].name && items[i].name[0]) ? items[i].name : "Untitled",
                         items[i].path ? "" : "  (draft)");
                wchar_t *wl = utf8_to_wide(label);
                AppendMenuW(w->menu_recents, MF_STRING, IDM_RECENT_BASE + (UINT_PTR)i, wl ? wl : L"Untitled");
                free(wl);
            }
            if (show > 0) AppendMenuW(w->menu_recents, MF_SEPARATOR, 0, NULL);
            mp_recovery_list_free(items, count);
        }
        AppendMenuW(w->menu_recents, MF_STRING, IDM_FILE_RECENTS_DLG, L"All Recent Files && Drafts...");
    }
}

static HMENU build_window_menu(MpWindow *w) {
    HMENU bar = CreateMenu();

    HMENU m_file = CreatePopupMenu();
    w->menu_recents = CreatePopupMenu();
    AppendMenuW(m_file, MF_STRING, IDM_FILE_NEW,        L"&New\tCtrl+N");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_NEW_WINDOW, L"New &Window\tCtrl+Shift+N");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_OPEN,       L"&Open...\tCtrl+O");
    AppendMenuW(m_file, MF_POPUP,  (UINT_PTR)w->menu_recents, L"&Recent Files && Drafts");
    AppendMenuW(m_file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_file, MF_STRING, IDM_FILE_SAVE,       L"&Save\tCtrl+S");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_SAVE_AS,    L"Save &As...\tCtrl+Shift+S");
    AppendMenuW(m_file, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_file, MF_STRING, IDM_FILE_CLOSE,      L"&Close Window (keep draft)\tCtrl+W");
    AppendMenuW(m_file, MF_STRING, IDM_FILE_EXIT,       L"E&xit");

    HMENU m_edit = CreatePopupMenu();
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_UNDO,       L"&Undo\tCtrl+Z");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_REDO,       L"&Redo\tCtrl+Y");
    AppendMenuW(m_edit, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_CUT,        L"Cu&t\tCtrl+X");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_COPY,       L"&Copy\tCtrl+C");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_PASTE,      L"&Paste\tCtrl+V");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_SELECT_ALL, L"Select &All\tCtrl+A");
    AppendMenuW(m_edit, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_FIND,       L"&Find...\tCtrl+F");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_REPLACE,    L"&Replace...\tCtrl+H");
    AppendMenuW(m_edit, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_LINK,       L"Insert / Edit &Link...\tCtrl+K");
    AppendMenuW(m_edit, MF_STRING, IDM_EDIT_BREAK_LINK, L"&Break Link");

    HMENU m_fmt = CreatePopupMenu();
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_PARAGRAPH,    L"&Paragraph");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_H1,           L"Heading &1");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_H2,           L"Heading &2");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_H3,           L"Heading &3");
    AppendMenuW(m_fmt, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_BOLD,         L"&Bold\tCtrl+B");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_ITALIC,       L"&Italic\tCtrl+I");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_UNDERLINE,    L"&Underline\tCtrl+U");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_STRIKE,       L"&Strikethrough");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_INLINE_CODE,  L"Inline &Code");
    AppendMenuW(m_fmt, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_BULLET_LIST,  L"Bullet List");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_ORDERED_LIST, L"Numbered List");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_TASK_LIST,    L"Checklist");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_BLOCKQUOTE,   L"Blockquote");
    AppendMenuW(m_fmt, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_CODE_BLOCK,   L"Code Block");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_TABLE,        L"Table");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_HR,           L"Horizontal Rule");
    AppendMenuW(m_fmt, MF_STRING, IDM_FMT_HTML_BLOCK,   L"HTML Block");

    HMENU m_tools = CreatePopupMenu();
    w->menu_tools = m_tools;
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_CALC_TOGGLE,  L"Show Calculator\tAlt+Shift+Up");
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_CALC_SEND,    L"Send Selection to Calculator\tAlt+Shift+Right");
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_CALC_INSERT,  L"Insert Calculator Result\tAlt+Shift+Left");
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_EVAL_INLINE,  L"Evaluate Selection Inline\tCtrl+Alt+Shift+Right");
    AppendMenuW(m_tools, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_SHEET_TOGGLE, L"Show Spreadsheet\tCtrl+Alt+Up");
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_SHEET_SEND,   L"Send Selection to Spreadsheet\tCtrl+Alt+Right");
    AppendMenuW(m_tools, MF_STRING, IDM_TOOLS_SHEET_INSERT, L"Insert Spreadsheet Selection\tCtrl+Alt+Left");

    HMENU m_view = CreatePopupMenu();
    w->menu_view = m_view;
    HMENU m_theme = CreatePopupMenu();
    AppendMenuW(m_theme, MF_STRING, IDM_VIEW_THEME_SYSTEM, L"&System (default)");
    AppendMenuW(m_theme, MF_STRING, IDM_VIEW_THEME_LIGHT,  L"&Light");
    AppendMenuW(m_theme, MF_STRING, IDM_VIEW_THEME_DARK,   L"&Dark");

    AppendMenuW(m_view, MF_STRING, IDM_VIEW_TOGGLE_MODE, L"Formatted / &Raw\tCtrl+Tab");
    AppendMenuW(m_view, MF_STRING, IDM_VIEW_WORD_WRAP,   L"&Word Wrap");
    AppendMenuW(m_view, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_view, MF_POPUP,  (UINT_PTR)m_theme,    L"&Theme");
    AppendMenuW(m_view, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m_view, MF_STRING, IDM_VIEW_ZOOM_IN,     L"Zoom &In\tCtrl+=");
    AppendMenuW(m_view, MF_STRING, IDM_VIEW_ZOOM_OUT,    L"Zoom &Out\tCtrl+-");
    AppendMenuW(m_view, MF_STRING, IDM_VIEW_ZOOM_RESET,  L"&Reset Zoom (100%)\tCtrl+0");

    HMENU m_help = CreatePopupMenu();
    AppendMenuW(m_help, MF_STRING, IDM_HELP_SHORTCUTS, L"&Keyboard Shortcuts\tF1");
    AppendMenuW(m_help, MF_STRING, IDM_HELP_ABOUT,     L"&About Markpad");

    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_file,  L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_edit,  L"&Edit");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_fmt,   L"F&ormat");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_tools, L"&Tools");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_view,  L"&View");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)m_help,  L"&Help");
    return bar;
}

/* ============================================================================
 * Custom-Drawn Top Formatting Toolbar (sticky right-aligned Mode Pill!)
 * ============================================================================ */

static void tb_compute_layout(MpWindow *w, int width, int height) {
    UINT dpi = w->dpi;
    int pad_x = mp_os_scale(8, dpi);
    int btn_h = mp_os_scale(26, dpi);
    int y = (height - btn_h) / 2;
    int gap = mp_os_scale(3, dpi);
    int sep_gap = mp_os_scale(10, dpi);

    for (int i = 0; i < TB_ITEM_COUNT; i++) {
        SetRectEmpty(&w->tb_rects[i]);
        w->tb_visible[i] = false;
    }

    /* Sticky right-aligned Mode Toggle Pill: ALWAYS visible, NEVER clipped! */
    bool show_hint = width >= mp_os_scale(660, dpi);
    int pill_w = mp_os_scale(show_hint ? 152 : 96, dpi);
    if (pill_w > width - pad_x * 2) pill_w = width - pad_x * 2;
    if (pill_w < mp_os_scale(64, dpi)) pill_w = mp_os_scale(64, dpi);
    int pill_left = width - pad_x - pill_w;
    SetRect(&w->tb_rects[TB_ITEM_MODE], pill_left, y, width - pad_x, y + btn_h);
    w->tb_visible[TB_ITEM_MODE] = true;

    int limit_x = pill_left - mp_os_scale(10, dpi);
    int x = pad_x;

    static const struct { ToolbarItem id; int w96; bool sep_after; } ITEMS[] = {
        { TB_ITEM_BLOCK,     88, true  },
        { TB_ITEM_BOLD,      26, false },
        { TB_ITEM_ITALIC,    26, false },
        { TB_ITEM_UNDERLINE, 26, false },
        { TB_ITEM_STRIKE,    26, true  },
        { TB_ITEM_BULLET,    26, false },
        { TB_ITEM_ORDERED,   28, false },
        { TB_ITEM_TASK,      26, false },
        { TB_ITEM_QUOTE,     26, true  },
        { TB_ITEM_UNLINK,    28, false },
        { TB_ITEM_LINK,      36, false },
        { TB_ITEM_CODE,      30, false },
        { TB_ITEM_CODEBLOCK, 30, false },
        { TB_ITEM_HTML,      42, false },
        { TB_ITEM_TABLE,     42, false },
        { TB_ITEM_HR,        26, false },
    };

    for (size_t i = 0; i < sizeof(ITEMS) / sizeof(ITEMS[0]); i++) {
        int bw = mp_os_scale(ITEMS[i].w96, dpi);
        if (x + bw > limit_x) break; /* cleanly hide overflow before clipping mode pill */
        SetRect(&w->tb_rects[ITEMS[i].id], x, y, x + bw, y + btn_h);
        w->tb_visible[ITEMS[i].id] = true;
        x += bw + (ITEMS[i].sep_after ? sep_gap : gap);
    }
}

static bool tb_item_active(const MpWindow *w, int id) {
    if (!w) return false;
    switch (id) {
        case TB_ITEM_BOLD:      return w->status.is_bold;
        case TB_ITEM_ITALIC:    return w->status.is_italic;
        case TB_ITEM_UNDERLINE: return w->status.is_underline;
        case TB_ITEM_STRIKE:    return w->status.is_strike;
        case TB_ITEM_BULLET:    return w->status.in_bullet_list;
        case TB_ITEM_ORDERED:   return w->status.in_ordered_list;
        case TB_ITEM_TASK:      return w->status.in_task_list;
        case TB_ITEM_QUOTE:     return w->status.in_blockquote;
        case TB_ITEM_LINK:      return w->status.in_link;
        case TB_ITEM_CODE:      return w->status.is_inline_code;
        case TB_ITEM_CODEBLOCK: return w->status.in_code_block;
        case TB_ITEM_TABLE:     return w->status.in_table;
        default: return false;
    }
}

static const wchar_t *tb_item_label(const MpWindow *w, int id) {
    switch (id) {
        case TB_ITEM_BLOCK:
            if (w->status.active_heading == 1) return L"H1 \x25BE";
            if (w->status.active_heading == 2) return L"H2 \x25BE";
            if (w->status.active_heading == 3) return L"H3 \x25BE";
            return L"Paragraph \x25BE";
        case TB_ITEM_BOLD:      return L"B";
        case TB_ITEM_ITALIC:    return L"I";
        case TB_ITEM_UNDERLINE: return L"U";
        case TB_ITEM_STRIKE:    return L"S";
        case TB_ITEM_BULLET:    return L"\x2022";
        case TB_ITEM_ORDERED:   return L"1.";
        case TB_ITEM_TASK:      return L"\x2611";
        case TB_ITEM_QUOTE:     return L"\x201D";
        case TB_ITEM_UNLINK:    return L"\x2298";
        case TB_ITEM_LINK:      return L"Link";
        case TB_ITEM_CODE:      return L"<>";
        case TB_ITEM_CODEBLOCK: return L"{ }";
        case TB_ITEM_HTML:      return L"HTML";
        case TB_ITEM_TABLE:     return L"Table";
        case TB_ITEM_HR:        return L"\x2014";
        default:                return L"";
    }
}

static int tb_hit_test(const MpWindow *w, POINT pt) {
    for (int i = 0; i < TB_ITEM_COUNT; i++) {
        if (w->tb_visible[i] && PtInRect(&w->tb_rects[i], pt)) return i;
    }
    return TB_ITEM_NONE;
}

static void tb_paint(MpWindow *w) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(w->hwnd_toolbar, &ps);
    RECT rc;
    GetClientRect(w->hwnd_toolbar, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        EndPaint(w->hwnd_toolbar, &ps);
        return;
    }

    tb_compute_layout(w, width, height);

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, g_app.pal.chrome);
    RECT bot = { 0, height - 1, width, height };
    mp_fill_rect(mem, &bot, g_app.pal.line);

    UINT dpi = w->dpi;
    int rad = mp_os_scale(4, dpi);
    bool is_raw = (w->editor && mp_editor_mode(w->editor) == MP_MODE_RAW);
    SetBkMode(mem, TRANSPARENT);

    /* Formatting items */
    for (int i = 0; i < TB_ITEM_MODE; i++) {
        if (!w->tb_visible[i]) continue;
        const RECT *r = &w->tb_rects[i];
        bool disabled = is_raw || (i == TB_ITEM_UNLINK && !w->status.in_link);
        bool active = !disabled && tb_item_active(w, i);
        bool hover  = !disabled && (w->tb_hover == i);
        bool press  = !disabled && (w->tb_pressed == i);

        COLORREF fill = g_app.pal.chrome;
        COLORREF border = g_app.pal.chrome;
        COLORREF txt = disabled ? g_app.pal.muted : g_app.pal.text;

        if (i == TB_ITEM_BLOCK) {
            fill = g_app.pal.panel;
            border = g_app.pal.line_strong;
        }
        if (active) {
            fill = g_app.pal.accent_soft;
            border = g_app.pal.accent;
            txt = g_app.pal.accent;
        } else if (press) {
            fill = g_app.pal.selected;
            border = g_app.pal.accent;
        } else if (hover) {
            fill = g_app.pal.hover;
            border = g_app.pal.line;
        }

        if (fill != g_app.pal.chrome || border != g_app.pal.chrome) {
            mp_draw_round_rect(mem, r, rad, fill, border);
        }

        HFONT hf = w->fonts.ui_small;
        if (i == TB_ITEM_BOLD) hf = w->fonts.ui_bold;
        HGDIOBJ of = SelectObject(mem, hf);
        SetTextColor(mem, txt);
        RECT tr = *r;
        DrawTextW(mem, tb_item_label(w, i), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(mem, of);
    }

    /* Sticky Mode Toggle Pill */
    if (w->tb_visible[TB_ITEM_MODE]) {
        const RECT *r = &w->tb_rects[TB_ITEM_MODE];
        COLORREF fill = is_raw ? g_app.pal.accent_soft : g_app.pal.panel;
        COLORREF border = is_raw ? g_app.pal.accent : g_app.pal.line_strong;
        if (w->tb_hover == TB_ITEM_MODE) fill = g_app.pal.hover;
        mp_draw_round_rect(mem, r, mp_os_scale(12, dpi), fill, border);

        bool show_hint = (r->right - r->left) >= mp_os_scale(140, dpi);
        const wchar_t *mlbl = is_raw ? L"</> Raw" : L"\x00B6 Formatted";
        HGDIOBJ of = SelectObject(mem, w->fonts.ui_bold);
        SetTextColor(mem, is_raw ? g_app.pal.accent : g_app.pal.text);
        if (show_hint) {
            RECT lr = { r->left + mp_os_scale(10, dpi), r->top, r->right - mp_os_scale(58, dpi), r->bottom };
            DrawTextW(mem, mlbl, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, w->fonts.ui_small);
            SetTextColor(mem, g_app.pal.muted);
            RECT kr = { r->right - mp_os_scale(56, dpi), r->top, r->right - mp_os_scale(8, dpi), r->bottom };
            DrawTextW(mem, L"Ctrl+Tab", -1, &kr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            RECT lr = *r;
            DrawTextW(mem, mlbl, -1, &lr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        SelectObject(mem, of);
    }

    BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w->hwnd_toolbar, &ps);
}

static void tb_activate(MpWindow *w, int id) {
    if (!w || !w->editor) return;
    if (id == TB_ITEM_MODE) {
        mp_window_toggle_mode(w);
        return;
    }
    if (mp_editor_mode(w->editor) == MP_MODE_RAW) return;

    switch (id) {
        case TB_ITEM_BLOCK: {
            HMENU pop = CreatePopupMenu();
            AppendMenuW(pop, MF_STRING | (w->status.active_heading == 0 ? MF_CHECKED : 0), IDM_FMT_PARAGRAPH, L"Paragraph");
            AppendMenuW(pop, MF_STRING | (w->status.active_heading == 1 ? MF_CHECKED : 0), IDM_FMT_H1, L"Heading 1");
            AppendMenuW(pop, MF_STRING | (w->status.active_heading == 2 ? MF_CHECKED : 0), IDM_FMT_H2, L"Heading 2");
            AppendMenuW(pop, MF_STRING | (w->status.active_heading == 3 ? MF_CHECKED : 0), IDM_FMT_H3, L"Heading 3");
            POINT pt = { w->tb_rects[TB_ITEM_BLOCK].left, w->tb_rects[TB_ITEM_BLOCK].bottom };
            ClientToScreen(w->hwnd_toolbar, &pt);
            TrackPopupMenu(pop, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, w->hwnd, NULL);
            DestroyMenu(pop);
            break;
        }
        case TB_ITEM_BOLD:      mp_editor_format(w->editor, MP_FMT_BOLD); break;
        case TB_ITEM_ITALIC:    mp_editor_format(w->editor, MP_FMT_ITALIC); break;
        case TB_ITEM_UNDERLINE: mp_editor_format(w->editor, MP_FMT_UNDERLINE); break;
        case TB_ITEM_STRIKE:    mp_editor_format(w->editor, MP_FMT_STRIKE); break;
        case TB_ITEM_BULLET:    mp_editor_format(w->editor, MP_FMT_BULLET_LIST); break;
        case TB_ITEM_ORDERED:   mp_editor_format(w->editor, MP_FMT_ORDERED_LIST); break;
        case TB_ITEM_TASK:      mp_editor_format(w->editor, MP_FMT_TASK_LIST); break;
        case TB_ITEM_QUOTE:     mp_editor_format(w->editor, MP_FMT_BLOCKQUOTE); break;
        case TB_ITEM_UNLINK:
            if (w->status.in_link) mp_editor_format(w->editor, MP_FMT_BREAK_LINK);
            break;
        case TB_ITEM_LINK:      mp_window_edit_link(w); break;
        case TB_ITEM_CODE:      mp_editor_format(w->editor, MP_FMT_INLINE_CODE); break;
        case TB_ITEM_CODEBLOCK: mp_editor_format(w->editor, MP_FMT_CODE_BLOCK); break;
        case TB_ITEM_HTML:      mp_editor_format(w->editor, MP_FMT_HTML_BLOCK); break;
        case TB_ITEM_TABLE:     mp_editor_format(w->editor, MP_FMT_TABLE); break;
        case TB_ITEM_HR:        mp_editor_format(w->editor, MP_FMT_HR); break;
        default: break;
    }
    SetFocus(mp_editor_hwnd(w->editor));
}

static LRESULT CALLBACK toolbar_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (w) tb_paint(w);
            return 0;
        case WM_MOUSEMOVE: {
            if (!w) break;
            if (!w->tb_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->tb_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = tb_hit_test(w, pt);
            if (hit != w->tb_hover) {
                w->tb_hover = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                w->tb_tracking = false;
                if (w->tb_hover != TB_ITEM_NONE) {
                    w->tb_hover = TB_ITEM_NONE;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!w) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = tb_hit_test(w, pt);
            if (hit != TB_ITEM_NONE) {
                w->tb_pressed = hit;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!w) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int was = w->tb_pressed;
            w->tb_pressed = TB_ITEM_NONE;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (was != TB_ITEM_NONE && tb_hit_test(w, pt) == was) {
                tb_activate(w, was);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (w && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (tb_hit_test(w, pt) != TB_ITEM_NONE) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Custom-Drawn Status Bar
 * ============================================================================ */

static StatusHit sb_hit_test(const MpWindow *w, POINT pt) {
    if (PtInRect(&w->sb_rc_theme, pt)) return SB_HIT_THEME;
    if (PtInRect(&w->sb_rc_zoom, pt))  return SB_HIT_ZOOM;
    if (PtInRect(&w->sb_rc_wrap, pt))  return SB_HIT_WRAP;
    return SB_HIT_NONE;
}

static void sb_paint(MpWindow *w) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(w->hwnd_status, &ps);
    RECT rc;
    GetClientRect(w->hwnd_status, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        EndPaint(w->hwnd_status, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, g_app.pal.chrome);
    RECT top = { 0, 0, width, 1 };
    mp_fill_rect(mem, &top, g_app.pal.line);

    UINT dpi = w->dpi;
    int pad = mp_os_scale(10, dpi);
    int gap = mp_os_scale(8, dpi);
    int pill_y = mp_os_scale(3, dpi);
    int pill_h = height - mp_os_scale(5, dpi);
    int rad = mp_os_scale(4, dpi);

    HGDIOBJ of = SelectObject(mem, w->fonts.ui_small);
    SetBkMode(mem, TRANSPARENT);

    /* Right-to-left interactive pills: [Theme] [Zoom%] [Wrap] */
    int rx = width - pad;

    const wchar_t *theme_lbl = L"System";
    if (g_app.theme_pref == MP_THEME_LIGHT) theme_lbl = L"Light";
    else if (g_app.theme_pref == MP_THEME_DARK) theme_lbl = L"Dark";
    int theme_w = mp_os_scale(58, dpi);
    SetRect(&w->sb_rc_theme, rx - theme_w, pill_y, rx, pill_y + pill_h);
    rx -= theme_w + mp_os_scale(4, dpi);

    wchar_t zoom_lbl[24];
    swprintf(zoom_lbl, 24, L"%d%%", w->zoom_pct);
    int zoom_w = mp_os_scale(44, dpi);
    SetRect(&w->sb_rc_zoom, rx - zoom_w, pill_y, rx, pill_y + pill_h);
    rx -= zoom_w + mp_os_scale(4, dpi);

    bool wrap = w->editor ? mp_editor_word_wrap(w->editor) : true;
    const wchar_t *wrap_lbl = wrap ? L"Wrap on" : L"Wrap off";
    int wrap_w = mp_os_scale(58, dpi);
    SetRect(&w->sb_rc_wrap, rx - wrap_w, pill_y, rx, pill_y + pill_h);
    rx -= wrap_w + gap;

    /* Draw interactive pills */
    struct { const RECT *r; const wchar_t *t; StatusHit h; } pills[3] = {
        { &w->sb_rc_wrap,  wrap_lbl,  SB_HIT_WRAP },
        { &w->sb_rc_zoom,  zoom_lbl,  SB_HIT_ZOOM },
        { &w->sb_rc_theme, theme_lbl, SB_HIT_THEME },
    };
    for (int i = 0; i < 3; i++) {
        if (w->sb_hover == pills[i].h) {
            mp_draw_round_rect(mem, pills[i].r, rad, g_app.pal.hover, g_app.pal.line);
        }
        SetTextColor(mem, g_app.pal.text);
        RECT tr = *pills[i].r;
        DrawTextW(mem, pills[i].t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Right metrics: Ln/Col, doc totals, selection totals */
    char metrics[256];
    if (w->status.has_selection) {
        snprintf(metrics, sizeof(metrics),
                 "Sel %lu chars, %lu words  |  Ln %lu, Col %lu  |  %lu words, %lu chars",
                 (unsigned long)w->status.sel_chars,
                 (unsigned long)w->status.sel_words,
                 (unsigned long)(w->status.caret_line ? w->status.caret_line : 1),
                 (unsigned long)(w->status.caret_col ? w->status.caret_col : 1),
                 (unsigned long)w->status.words,
                 (unsigned long)w->status.chars);
    } else {
        snprintf(metrics, sizeof(metrics),
                 "Ln %lu, Col %lu  |  %lu words, %lu chars",
                 (unsigned long)(w->status.caret_line ? w->status.caret_line : 1),
                 (unsigned long)(w->status.caret_col ? w->status.caret_col : 1),
                 (unsigned long)w->status.words,
                 (unsigned long)w->status.chars);
    }

    /* Left side: filename, save state, prospective UTF-8 file size */
    const char *state_str = "New note";
    if (w->externally_modified) state_str = "Changed on disk";
    else if (w->dirty)          state_str = "Unsaved";
    else if (w->file_path)      state_str = "Saved";

    char size_now[32];
    mp_format_bytes(w->prospective_bytes, size_now, sizeof(size_now));
    char left_text[320];
    if (w->file_path && w->dirty && w->saved_bytes != w->prospective_bytes) {
        char size_saved[32];
        mp_format_bytes(w->saved_bytes, size_saved, sizeof(size_saved));
        snprintf(left_text, sizeof(left_text), "%s  |  %s  |  Size: %s (saved %s)",
                 w->doc_name ? w->doc_name : "Untitled", state_str, size_now, size_saved);
    } else {
        snprintf(left_text, sizeof(left_text), "%s  |  %s  |  Size: %s",
                 w->doc_name ? w->doc_name : "Untitled", state_str, size_now);
    }

    int left_avail = (rx - pad) / 2;
    if (left_avail < mp_os_scale(160, dpi)) left_avail = mp_os_scale(160, dpi);
    if (pad + left_avail > rx) left_avail = rx - pad;

    wchar_t *wl = utf8_to_wide(left_text);
    if (wl && left_avail > 10) {
        SetTextColor(mem, w->externally_modified ? g_app.pal.danger : g_app.pal.muted);
        RECT lr = { pad, 1, pad + left_avail, height };
        DrawTextW(mem, wl, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        free(wl);
    }

    int right_left = pad + left_avail + gap;
    if (right_left < rx - mp_os_scale(40, dpi)) {
        wchar_t *wm = utf8_to_wide(metrics);
        if (wm) {
            SetTextColor(mem, g_app.pal.muted);
            RECT mr = { right_left, 1, rx, height };
            DrawTextW(mem, wm, -1, &mr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            free(wm);
        }
    }

    SelectObject(mem, of);
    BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w->hwnd_status, &ps);
}

static LRESULT CALLBACK status_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (w) sb_paint(w);
            return 0;
        case WM_MOUSEMOVE: {
            if (!w) break;
            if (!w->sb_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->sb_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            StatusHit hit = sb_hit_test(w, pt);
            if (hit != w->sb_hover) {
                w->sb_hover = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                w->sb_tracking = false;
                if (w->sb_hover != SB_HIT_NONE) {
                    w->sb_hover = SB_HIT_NONE;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONUP: {
            if (!w) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            StatusHit hit = sb_hit_test(w, pt);
            if (hit == SB_HIT_WRAP && w->editor) {
                mp_editor_set_word_wrap(w->editor, !mp_editor_word_wrap(w->editor));
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (hit == SB_HIT_ZOOM) {
                mp_window_set_zoom(w, 100);
            } else if (hit == SB_HIT_THEME) {
                MpThemePref next = MP_THEME_SYSTEM;
                if (g_app.theme_pref == MP_THEME_SYSTEM) next = MP_THEME_LIGHT;
                else if (g_app.theme_pref == MP_THEME_LIGHT) next = MP_THEME_DARK;
                mp_app_set_theme(next);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (w && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (sb_hit_test(w, pt) != SB_HIT_NONE) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Independent Sidebar Ribbon Tabs (#calc-tab and #sheet-tab)
 * ============================================================================ */

static void draw_tab_icon(HDC hdc, const RECT *rc, bool is_calc, COLORREF color, UINT dpi) {
    int cx = (rc->left + rc->right) / 2;
    int cy = (rc->top + rc->bottom) / 2;
    HPEN pen = CreatePen(PS_SOLID, mp_os_scale(1, dpi) > 1 ? 2 : 1, color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    HGDIOBJ old_br = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    if (is_calc) {
        int bw = mp_os_scale(12, dpi);
        int bh = mp_os_scale(16, dpi);
        int l = cx - bw / 2, t = cy - bh / 2;
        Rectangle(hdc, l, t, l + bw, t + bh);
        /* Screen line + mini keypad marks */
        MoveToEx(hdc, l + 2, t + mp_os_scale(5, dpi), NULL);
        LineTo(hdc, l + bw - 2, t + mp_os_scale(5, dpi));
        MoveToEx(hdc, l + mp_os_scale(4, dpi), t + mp_os_scale(9, dpi), NULL);
        LineTo(hdc, l + mp_os_scale(4, dpi), t + mp_os_scale(13, dpi));
        MoveToEx(hdc, l + mp_os_scale(2, dpi), t + mp_os_scale(11, dpi), NULL);
        LineTo(hdc, l + mp_os_scale(7, dpi), t + mp_os_scale(11, dpi));
        MoveToEx(hdc, l + mp_os_scale(8, dpi), t + mp_os_scale(10, dpi), NULL);
        LineTo(hdc, l + bw - 2, t + mp_os_scale(10, dpi));
        MoveToEx(hdc, l + mp_os_scale(8, dpi), t + mp_os_scale(13, dpi), NULL);
        LineTo(hdc, l + bw - 2, t + mp_os_scale(13, dpi));
    } else {
        int bw = mp_os_scale(14, dpi);
        int bh = mp_os_scale(14, dpi);
        int l = cx - bw / 2, t = cy - bh / 2;
        Rectangle(hdc, l, t, l + bw, t + bh);
        MoveToEx(hdc, l + bw / 2, t, NULL);
        LineTo(hdc, l + bw / 2, t + bh);
        MoveToEx(hdc, l, t + bh / 3, NULL);
        LineTo(hdc, l + bw, t + bh / 3);
        MoveToEx(hdc, l, t + (bh * 2) / 3, NULL);
        LineTo(hdc, l + bw, t + (bh * 2) / 3);
    }

    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
}

static LRESULT CALLBACK ribbon_tab_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!w) break;
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            int width = rc.right - rc.left;
            int height = rc.bottom - rc.top;
            if (width > 0 && height > 0) {
                bool is_calc = (hwnd == w->hwnd_calc_tab);
                bool active  = is_calc ? w->calc_open : w->sheet_open;
                bool hover   = is_calc ? w->calc_tab_hover : w->sheet_tab_hover;

                HDC mem = CreateCompatibleDC(hdc);
                HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
                HGDIOBJ old_bmp = SelectObject(mem, bmp);

                COLORREF fill = active ? g_app.pal.accent_soft : (hover ? g_app.pal.hover : g_app.pal.panel);
                COLORREF border = active ? g_app.pal.accent : g_app.pal.line_strong;
                COLORREF fg = active ? g_app.pal.accent : g_app.pal.text;

                mp_fill_rect(mem, &rc, g_app.pal.bg);
                mp_draw_round_rect(mem, &rc, mp_os_scale(6, w->dpi), fill, border);
                draw_tab_icon(mem, &rc, is_calc, fg, w->dpi);

                BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old_bmp);
                DeleteObject(bmp);
                DeleteDC(mem);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!w) break;
            bool is_calc = (hwnd == w->hwnd_calc_tab);
            bool *trk = is_calc ? &w->calc_tab_tracking : &w->sheet_tab_tracking;
            bool *hov = is_calc ? &w->calc_tab_hover : &w->sheet_tab_hover;
            if (!*trk) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                *trk = true;
            }
            if (!*hov) {
                *hov = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                bool is_calc = (hwnd == w->hwnd_calc_tab);
                if (is_calc) { w->calc_tab_tracking = false; w->calc_tab_hover = false; }
                else         { w->sheet_tab_tracking = false; w->sheet_tab_hover = false; }
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (w) {
                if (hwnd == w->hwnd_calc_tab) mp_window_set_calc_open(w, !w->calc_open, true);
                else                          mp_window_set_sheet_open(w, !w->sheet_open, true);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                return TRUE;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Bottom #document-alert Banner & Toast Overlay
 * ============================================================================ */

static void banner_paint(MpWindow *w) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(w->hwnd_banner, &ps);
    RECT rc;
    GetClientRect(w->hwnd_banner, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        EndPaint(w->hwnd_banner, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, g_app.pal.alert_bg);
    RECT top = { 0, 0, width, 1 };
    mp_fill_rect(mem, &top, g_app.pal.accent);

    UINT dpi = w->dpi;
    int pad = mp_os_scale(10, dpi);
    int gap = mp_os_scale(6, dpi);
    int btn_h = mp_os_scale(24, dpi);
    int by = (height - btn_h) / 2;
    int rad = mp_os_scale(4, dpi);

    const wchar_t *labels[3] = { NULL, NULL, NULL };
    int widths[3] = { 0, 0, 0 };
    w->banner_btn_count = 0;

    if (w->banner_kind == BANNER_CRASHED_DRAFTS) {
        w->banner_btn_count = 3;
        labels[0] = L"Restore draft";       widths[0] = mp_os_scale(96, dpi);
        labels[1] = L"Recent files & drafts"; widths[1] = mp_os_scale(136, dpi);
        labels[2] = L"Dismiss";             widths[2] = mp_os_scale(64, dpi);
    } else if (w->banner_kind == BANNER_FAST_RAW) {
        w->banner_btn_count = 2;
        labels[0] = L"Format document (Ctrl+Tab)"; widths[0] = mp_os_scale(174, dpi);
        labels[1] = L"Dismiss";                    widths[1] = mp_os_scale(64, dpi);
    } else if (w->banner_kind == BANNER_WORKBOOK_WARN) {
        w->banner_btn_count = 1;
        labels[0] = L"Dismiss";                    widths[0] = mp_os_scale(64, dpi);
    }

    int rx = width - pad;
    for (int i = w->banner_btn_count - 1; i >= 0; i--) {
        SetRect(&w->banner_rc_btn[i], rx - widths[i], by, rx, by + btn_h);
        rx -= widths[i] + gap;
    }

    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ of = SelectObject(mem, w->fonts.ui_small);

    for (int i = 0; i < w->banner_btn_count; i++) {
        bool primary = (i == 0 && w->banner_btn_count > 1);
        COLORREF fill = primary ? g_app.pal.accent : (w->banner_hover == i ? g_app.pal.hover : g_app.pal.panel);
        COLORREF border = primary ? g_app.pal.accent : g_app.pal.line_strong;
        COLORREF txt = primary ? g_app.pal.bg : g_app.pal.text;
        mp_draw_round_rect(mem, &w->banner_rc_btn[i], rad, fill, border);
        SetTextColor(mem, txt);
        RECT tr = w->banner_rc_btn[i];
        DrawTextW(mem, labels[i], -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    wchar_t *wmsg = utf8_to_wide(w->banner_msg);
    if (wmsg && rx > pad + 10) {
        SetTextColor(mem, g_app.pal.text);
        RECT mr = { pad, 0, rx - gap, height };
        DrawTextW(mem, wmsg, -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        free(wmsg);
    }

    SelectObject(mem, of);
    BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w->hwnd_banner, &ps);
}

static LRESULT CALLBACK banner_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (w) banner_paint(w);
            return 0;
        case WM_MOUSEMOVE: {
            if (!w) break;
            if (!w->banner_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->banner_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = -1;
            for (int i = 0; i < w->banner_btn_count; i++) {
                if (PtInRect(&w->banner_rc_btn[i], pt)) { hit = i; break; }
            }
            if (hit != w->banner_hover) {
                w->banner_hover = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                w->banner_tracking = false;
                w->banner_hover = -1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONUP: {
            if (!w) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = -1;
            for (int i = 0; i < w->banner_btn_count; i++) {
                if (PtInRect(&w->banner_rc_btn[i], pt)) { hit = i; break; }
            }
            if (hit < 0) return 0;
            if (w->banner_kind == BANNER_CRASHED_DRAFTS) {
                char id_copy[40];
                copy_cstr(id_copy, sizeof(id_copy), w->banner_draft_id);
                if (hit == 0) {
                    mp_window_hide_banner(w);
                    mp_window_open_recovery_id(w, id_copy);
                } else if (hit == 1) {
                    mp_window_show_recents(w);
                } else {
                    mp_window_hide_banner(w);
                }
            } else if (w->banner_kind == BANNER_FAST_RAW) {
                if (hit == 0) mp_window_toggle_mode(w);
                else          mp_window_hide_banner(w);
            } else {
                mp_window_hide_banner(w);
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (w && LOWORD(lParam) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                for (int i = 0; i < w->banner_btn_count; i++) {
                    if (PtInRect(&w->banner_rc_btn[i], pt)) {
                        SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                        return TRUE;
                    }
                }
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK toast_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!w) break;
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            int width = rc.right - rc.left;
            int height = rc.bottom - rc.top;
            if (width > 0 && height > 0) {
                HDC mem = CreateCompatibleDC(hdc);
                HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
                HGDIOBJ old_bmp = SelectObject(mem, bmp);
                mp_fill_rect(mem, &rc, g_app.pal.bg);
                mp_draw_round_rect(mem, &rc, mp_os_scale(12, w->dpi), g_app.pal.chrome, g_app.pal.accent);
                HGDIOBJ of = SelectObject(mem, w->fonts.ui_small);
                SetBkMode(mem, TRANSPARENT);
                SetTextColor(mem, g_app.pal.text);
                wchar_t *wm = utf8_to_wide(w->toast_msg);
                if (wm) {
                    RECT tr = rc;
                    DrawTextW(mem, wm, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                    free(wm);
                }
                SelectObject(mem, of);
                BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old_bmp);
                DeleteObject(bmp);
                DeleteDC(mem);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Main Window Layout (Independent #calc-tab & #sheet-tab + Calc Reserve Space)
 * ============================================================================ */

static void mp_window_layout(MpWindow *w) {
    if (!w || !w->hwnd) return;
    RECT cr;
    GetClientRect(w->hwnd, &cr);
    int cw = cr.right - cr.left;
    int ch = cr.bottom - cr.top;
    if (cw <= 0 || ch <= 0) return;

    UINT dpi = w->dpi;
    int tb_h = mp_os_scale(38, dpi);
    int fb_h = w->find_bar ? mp_find_bar_height(w->find_bar, dpi) : 0;
    int sb_h = mp_os_scale(26, dpi);
    int ws_top = tb_h + fb_h;
    int ws_bot = ch - sb_h;
    if (ws_bot < ws_top) ws_bot = ws_top;
    int ws_h = ws_bot - ws_top;

    if (w->hwnd_toolbar) MoveWindow(w->hwnd_toolbar, 0, 0, cw, tb_h, TRUE);
    if (w->find_bar && mp_find_bar_hwnd(w->find_bar)) {
        MoveWindow(mp_find_bar_hwnd(w->find_bar), 0, tb_h, cw, fb_h, TRUE);
    }
    if (w->hwnd_status) MoveWindow(w->hwnd_status, 0, ws_bot, cw, sb_h, TRUE);

    bool any_side = w->calc_open || w->sheet_open;
    int split_w = any_side ? mp_os_scale(5, dpi) : 0;
    int side_w = 0;
    if (any_side) {
        side_w = mp_os_scale(w->sidebar_w96, dpi);
        int min_side = mp_os_scale(240, dpi);
        int max_side = cw / 2;
        if (max_side < min_side) max_side = cw > min_side ? min_side : cw / 2;
        if (side_w < min_side) side_w = min_side;
        if (side_w > max_side) side_w = max_side;
    }

    int doc_w = cw - side_w - split_w;
    if (doc_w < 80) doc_w = 80;

    if (any_side) {
        SetRect(&w->rc_splitter, doc_w, ws_top, doc_w + split_w, ws_bot);
    } else {
        SetRectEmpty(&w->rc_splitter);
    }

    /* Calculator vertical reserve: Spreadsheet ALWAYS docks lower-right reserving calc's space! */
    int calc_h = (ws_h * 45) / 100;
    int min_ch = mp_os_scale(180, dpi);
    int max_ch = mp_os_scale(360, dpi);
    if (calc_h < min_ch) calc_h = min_ch;
    if (calc_h > max_ch) calc_h = max_ch;
    if (calc_h > ws_h)   calc_h = ws_h;

    int side_x = doc_w + split_w;
    if (w->calc_open && w->calc_pane) {
        MoveWindow(mp_calc_pane_hwnd(w->calc_pane), side_x, ws_top, side_w, calc_h, TRUE);
        SetRectEmpty(&w->rc_calc_reserve);
    } else if (w->sheet_open) {
        /* Reserve calculator vertical space cleanly above spreadsheet */
        SetRect(&w->rc_calc_reserve, side_x, ws_top, side_x + side_w, ws_top + calc_h);
    } else {
        SetRectEmpty(&w->rc_calc_reserve);
    }

    if (w->sheet_open && w->sheet_pane) {
        int sh = ws_h - calc_h;
        if (sh < 0) sh = 0;
        MoveWindow(mp_sheet_pane_hwnd(w->sheet_pane), side_x, ws_top + calc_h, side_w, sh, TRUE);
    }

    /* Independent vertical #calc-tab (upper-right) and #sheet-tab (lower-right) */
    int tab_w = mp_os_scale(28, dpi);
    int tab_h = mp_os_scale(54, dpi);
    int sb_inset = w->editor ? mp_editor_scrollbar_width(w->editor) : mp_os_scale(16, dpi);
    int tab_x = doc_w - tab_w - sb_inset - mp_os_scale(6, dpi);
    if (tab_x < 4) tab_x = 4;

    /* Bottom #document-alert banner: right-padded to NEVER collide with #sheet-tab */
    int banner_h = (w->banner_kind != BANNER_NONE) ? mp_os_scale(36, dpi) : 0;
    int editor_h = ws_h - banner_h;
    if (editor_h < 0) editor_h = 0;

    if (w->editor && mp_editor_hwnd(w->editor)) {
        MoveWindow(mp_editor_hwnd(w->editor), 0, ws_top, doc_w, editor_h, TRUE);
    }
    if (w->hwnd_banner && banner_h > 0) {
        int banner_right_pad = tab_w + sb_inset + mp_os_scale(16, dpi);
        int bw = doc_w - banner_right_pad;
        if (bw < mp_os_scale(160, dpi)) bw = doc_w;
        MoveWindow(w->hwnd_banner, 0, ws_bot - banner_h, bw, banner_h, TRUE);
    }

    int calc_tab_y  = ws_top + mp_os_scale(14, dpi);
    int sheet_tab_y = ws_bot - tab_h - mp_os_scale(14, dpi);
    if (sheet_tab_y < calc_tab_y + tab_h + mp_os_scale(8, dpi)) {
        sheet_tab_y = calc_tab_y + tab_h + mp_os_scale(8, dpi);
    }

    if (w->hwnd_calc_tab) {
        SetWindowPos(w->hwnd_calc_tab, HWND_TOP, tab_x, calc_tab_y, tab_w, tab_h, SWP_NOACTIVATE);
    }
    if (w->hwnd_sheet_tab) {
        SetWindowPos(w->hwnd_sheet_tab, HWND_TOP, tab_x, sheet_tab_y, tab_w, tab_h, SWP_NOACTIVATE);
    }

    /* Toast pill centered cleanly above statusbar / banner, never overlapping #sheet-tab */
    if (w->hwnd_toast && w->toast_visible) {
        int safe_w = doc_w - tab_w - sb_inset - mp_os_scale(16, dpi);
        if (safe_w < mp_os_scale(100, dpi)) safe_w = doc_w - mp_os_scale(16, dpi);
        int tw = mp_os_scale(200, dpi);
        if (tw > safe_w) tw = safe_w;
        int th = mp_os_scale(28, dpi);
        int tx = (safe_w - tw) / 2 + mp_os_scale(6, dpi);
        int ty = ws_bot - banner_h - th - mp_os_scale(12, dpi);
        if (tx < 8) tx = 8;
        if (ty < ws_top + 8) ty = ws_top + 8;
        SetWindowPos(w->hwnd_toast, HWND_TOP, tx, ty, tw, th, SWP_NOACTIVATE);
        int tr = mp_os_scale(12, dpi) * 2;
        HRGN rgn = CreateRoundRectRgn(0, 0, tw + 1, th + 1, tr, tr);
        if (rgn && !SetWindowRgn(w->hwnd_toast, rgn, TRUE)) {
            DeleteObject(rgn);
        }
    }
}

/* ============================================================================
 * Child Callbacks (Editor, Find Bar, Calculator, Spreadsheet)
 * ============================================================================ */

static void cb_editor_change(void *ud) {
    MpWindow *w = (MpWindow *)ud;
    if (!w) return;
    w->edit_gen++;
    bool was_dirty = w->dirty;
    w->dirty = true;
    if (!was_dirty) mp_window_update_title(w);
    mp_window_schedule_checkpoint(w);

    size_t body_bytes = w->editor ? mp_editor_get_body_byte_len(w->editor) : 0;
    if (body_bytes > LARGE_DOC_DEBOUNCE_BYTES) {
        /* Keep Fast-Raw / large-doc typing <1 ms/keystroke: O(1) byte update + debounced stats/find */
        mp_window_recompute_prospective_bytes(w);
        if (w->hwnd_status) InvalidateRect(w->hwnd_status, NULL, FALSE);
        SetTimer(w->hwnd, TIMER_STATS, 180, NULL);
    } else {
        mp_window_update_status(w, true);
        if (!w->suppress_find_refresh && mp_find_bar_is_open(w->find_bar)) {
            mp_window_refresh_find(w, false);
        }
    }
}

static void cb_editor_selection(void *ud) {
    MpWindow *w = (MpWindow *)ud;
    if (!w) return;
    size_t body_bytes = w->editor ? mp_editor_get_body_byte_len(w->editor) : 0;
    if (body_bytes > LARGE_DOC_DEBOUNCE_BYTES) {
        SetTimer(w->hwnd, TIMER_STATS, 100, NULL);
    } else {
        mp_window_update_status(w, false);
    }
}

static void cb_editor_scroll(void *ud) {
    (void)ud;
}

static void cb_editor_zoom(void *ud, int delta_pct) {
    MpWindow *w = (MpWindow *)ud;
    mp_window_adjust_zoom(w, delta_pct);
}

static void cb_editor_live_cell_edited(void *ud, const char *link_id, const char *new_text) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !w->workbook || !link_id || w->syncing_live_links) return;
    for (size_t i = 0; i < w->workbook->linked_count; i++) {
        MpLinkedCell *lc = &w->workbook->linked_cells[i];
        if (lc->id && strcmp(lc->id, link_id) == 0 && lc->sheet_id && lc->address) {
            MpBuf unesc;
            mp_buf_init(&unesc);
            const char *raw_in = new_text ? new_text : "";
            mp_unescape_linked_text(raw_in, strlen(raw_in), &unesc);
            const char *clean = (unesc.data && unesc.len > 0) ? unesc.data : "";

            MpErrCode err = MP_ERR_NONE;
            mp_workbook_set_cell(w->workbook, lc->sheet_id, lc->address, clean, &err);
            mp_workbook_set_linked_cell(w->workbook, lc->id, lc->sheet_id, lc->address, clean);
            mp_buf_free(&unesc);
            w->wb_bytes_dirty = true;
            /* Sync peer links pointing to the same cell and dependent formula cells */
            mp_window_sync_live_links(w, link_id);
            if (w->sheet_pane) mp_sheet_pane_refresh(w->sheet_pane);
            w->edit_gen++;
            w->dirty = true;
            mp_window_update_title(w);
            mp_window_update_status(w, true);
            mp_window_schedule_checkpoint(w);
            break;
        }
    }
}

static void cb_editor_live_cell_clicked(void *ud, const char *link_id) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !link_id) return;
    mp_window_set_sheet_open(w, true, true);
    if (w->sheet_pane) mp_sheet_pane_select_linked_cell(w->sheet_pane, link_id);
}

static void cb_editor_link_clicked(void *ud, const char *href) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !href || !href[0]) return;
    if (!mp_is_allowed_link_uri(href, strlen(href))) {
        mp_window_show_toast(w, "Blocked unsafe link scheme");
        return;
    }
    if (mp_ascii_ncasecmp(href, "http://", 7) == 0 ||
        mp_ascii_ncasecmp(href, "https://", 8) == 0 ||
        mp_ascii_ncasecmp(href, "mailto:", 7) == 0) {
        wchar_t *wh = utf8_to_wide(href);
        if (wh) {
            ShellExecuteW(w->hwnd, L"open", wh, NULL, NULL, SW_SHOWNORMAL);
            free(wh);
        }
    }
}

static void cb_toast(void *ud, const char *msg) {
    mp_window_show_toast((MpWindow *)ud, msg);
}

static void cb_focus_editor(void *ud) {
    MpWindow *w = (MpWindow *)ud;
    if (w && w->editor) SetFocus(mp_editor_hwnd(w->editor));
}

static void cb_find_query(void *ud, const char *query, const MpFindOptions *opts) {
    (void)query;
    (void)opts;
    mp_window_refresh_find((MpWindow *)ud, true);
}

static void cb_find_step(void *ud, int dir) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || w->find_res.count == 0) return;
    int n = (int)w->find_res.count;
    w->find_current = (w->find_current + dir + n) % n;
    mp_window_update_find_highlights(w, true);
}

static void cb_find_replace_one(void *ud, const char *replacement) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !w->editor || w->find_res.count == 0) return;
    if (w->find_current < 0 || (size_t)w->find_current >= w->find_res.count) w->find_current = 0;
    const MpFindMatch *m = &w->find_res.items[w->find_current];
    const char *rep = replacement ? replacement : "";
    size_t rep_len = strlen(rep);
    size_t after_pos = m->start + rep_len;
    w->suppress_find_refresh = true;
    bool ok = mp_editor_replace_range(w->editor, m->start, m->end, rep, rep_len);
    w->suppress_find_refresh = false;
    if (ok) {
        mp_window_refresh_find_from(w, true, true, after_pos);
    }
}

static void cb_find_replace_all(void *ud, const char *replacement) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !w->editor || w->find_res.count == 0) return;
    const char *rep = replacement ? replacement : "";
    w->suppress_find_refresh = true;
    size_t replaced = mp_editor_replace_all(w->editor, w->find_res.items, w->find_res.count, rep, strlen(rep));
    w->suppress_find_refresh = false;
    char msg[64];
    snprintf(msg, sizeof(msg), "Replaced %lu match%s", (unsigned long)replaced, replaced == 1 ? "" : "es");
    mp_window_show_toast(w, msg);
    mp_window_refresh_find(w, false);
}

static void cb_find_close(void *ud) {
    MpWindow *w = (MpWindow *)ud;
    if (!w) return;
    mp_find_result_free(&w->find_res);
    mp_find_result_init(&w->find_res);
    w->find_current = -1;
    if (w->editor) {
        mp_editor_set_find_highlights(w->editor, NULL, 0, -1);
        SetFocus(mp_editor_hwnd(w->editor));
    }
    mp_window_layout(w);
}

static void cb_calc_insert(void *ud, const char *formatted_utf8) {
    MpWindow *w = (MpWindow *)ud;
    if (!w || !w->editor || !formatted_utf8) return;
    mp_editor_insert_text(w->editor, formatted_utf8, strlen(formatted_utf8), false);
    SetFocus(mp_editor_hwnd(w->editor));
}

static void cb_sheet_changed(void *ud) {
    MpWindow *w = (MpWindow *)ud;
    if (!w) return;
    w->wb_bytes_dirty = true;
    mp_window_sync_live_links(w, NULL);
    w->edit_gen++;
    w->dirty = true;
    mp_window_update_title(w);
    mp_window_update_status(w, true);
    mp_window_schedule_checkpoint(w);
}

static void cb_sheet_insert_linked(void *ud) {
    mp_window_insert_from_sheet((MpWindow *)ud);
}

/* ============================================================================
 * Command Routing & Keyboard Shortcut Pre-Translation
 * ============================================================================ */

static void mp_window_handle_command(MpWindow *w, WORD id) {
    if (!w) return;
    if (id >= IDM_RECENT_BASE && id < IDM_RECENT_MAX) {
        size_t idx = (size_t)(id - IDM_RECENT_BASE);
        if (idx < w->recent_menu_count) {
            mp_window_open_recovery_id(w, w->recent_menu_ids[idx]);
        }
        return;
    }

    switch (id) {
        case IDM_FILE_NEW:         mp_window_new_document(w); break;
        case IDM_FILE_NEW_WINDOW:  mp_app_create_window(); break;
        case IDM_FILE_OPEN:        mp_window_open_dialog(w); break;
        case IDM_FILE_RECENTS_DLG: mp_window_show_recents(w); break;
        case IDM_FILE_SAVE:        mp_window_save(w, false); break;
        case IDM_FILE_SAVE_AS:     mp_window_save(w, true); break;
        case IDM_FILE_CLOSE:       PostMessageW(w->hwnd, WM_CLOSE, 0, 0); break;
        case IDM_FILE_EXIT: {
            g_app.quitting = true;
            for (size_t i = g_app.window_count; i > 0; i--) {
                SendMessageW(g_app.windows[i - 1]->hwnd, WM_CLOSE, 0, 0);
            }
            break;
        }

        case IDM_EDIT_UNDO:        if (w->editor) mp_editor_undo(w->editor); break;
        case IDM_EDIT_REDO:        if (w->editor) mp_editor_redo(w->editor); break;
        case IDM_EDIT_CUT:         if (w->editor) mp_editor_cut(w->editor); break;
        case IDM_EDIT_COPY:        if (w->editor) mp_editor_copy(w->editor); break;
        case IDM_EDIT_PASTE:       if (w->editor) mp_editor_paste(w->editor); break;
        case IDM_EDIT_SELECT_ALL:  if (w->editor) mp_editor_select_all(w->editor); break;
        case IDM_EDIT_FIND:        mp_window_open_find(w, false); break;
        case IDM_EDIT_REPLACE:     mp_window_open_find(w, true); break;
        case IDM_EDIT_LINK:        mp_window_edit_link(w); break;
        case IDM_EDIT_BREAK_LINK:  if (w->editor) mp_editor_format(w->editor, MP_FMT_BREAK_LINK); break;

        case IDM_FMT_PARAGRAPH:    if (w->editor) mp_editor_format(w->editor, MP_FMT_PARAGRAPH); break;
        case IDM_FMT_H1:           if (w->editor) mp_editor_format(w->editor, MP_FMT_H1); break;
        case IDM_FMT_H2:           if (w->editor) mp_editor_format(w->editor, MP_FMT_H2); break;
        case IDM_FMT_H3:           if (w->editor) mp_editor_format(w->editor, MP_FMT_H3); break;
        case IDM_FMT_BOLD:         if (w->editor) mp_editor_format(w->editor, MP_FMT_BOLD); break;
        case IDM_FMT_ITALIC:       if (w->editor) mp_editor_format(w->editor, MP_FMT_ITALIC); break;
        case IDM_FMT_UNDERLINE:    if (w->editor) mp_editor_format(w->editor, MP_FMT_UNDERLINE); break;
        case IDM_FMT_STRIKE:       if (w->editor) mp_editor_format(w->editor, MP_FMT_STRIKE); break;
        case IDM_FMT_INLINE_CODE:  if (w->editor) mp_editor_format(w->editor, MP_FMT_INLINE_CODE); break;
        case IDM_FMT_CODE_BLOCK:   if (w->editor) mp_editor_format(w->editor, MP_FMT_CODE_BLOCK); break;
        case IDM_FMT_BULLET_LIST:  if (w->editor) mp_editor_format(w->editor, MP_FMT_BULLET_LIST); break;
        case IDM_FMT_ORDERED_LIST: if (w->editor) mp_editor_format(w->editor, MP_FMT_ORDERED_LIST); break;
        case IDM_FMT_TASK_LIST:    if (w->editor) mp_editor_format(w->editor, MP_FMT_TASK_LIST); break;
        case IDM_FMT_BLOCKQUOTE:   if (w->editor) mp_editor_format(w->editor, MP_FMT_BLOCKQUOTE); break;
        case IDM_FMT_TABLE:        if (w->editor) mp_editor_format(w->editor, MP_FMT_TABLE); break;
        case IDM_FMT_HR:           if (w->editor) mp_editor_format(w->editor, MP_FMT_HR); break;
        case IDM_FMT_HTML_BLOCK:   if (w->editor) mp_editor_format(w->editor, MP_FMT_HTML_BLOCK); break;

        case IDM_TOOLS_CALC_TOGGLE:  mp_window_set_calc_open(w, !w->calc_open, true); break;
        case IDM_TOOLS_CALC_SEND:    mp_window_send_to_calc(w); break;
        case IDM_TOOLS_CALC_INSERT:  if (w->calc_pane) mp_calc_pane_insert_result(w->calc_pane); break;
        case IDM_TOOLS_EVAL_INLINE:  mp_window_eval_inline(w); break;
        case IDM_TOOLS_SHEET_TOGGLE: mp_window_set_sheet_open(w, !w->sheet_open, true); break;
        case IDM_TOOLS_SHEET_SEND:   mp_window_send_to_sheet(w); break;
        case IDM_TOOLS_SHEET_INSERT: mp_window_insert_from_sheet(w); break;

        case IDM_VIEW_TOGGLE_MODE:  mp_window_toggle_mode(w); break;
        case IDM_VIEW_WORD_WRAP:
            if (w->editor) {
                mp_editor_set_word_wrap(w->editor, !mp_editor_word_wrap(w->editor));
                if (w->hwnd_status) InvalidateRect(w->hwnd_status, NULL, FALSE);
            }
            break;
        case IDM_VIEW_THEME_SYSTEM: mp_app_set_theme(MP_THEME_SYSTEM); break;
        case IDM_VIEW_THEME_LIGHT:  mp_app_set_theme(MP_THEME_LIGHT); break;
        case IDM_VIEW_THEME_DARK:   mp_app_set_theme(MP_THEME_DARK); break;
        case IDM_VIEW_ZOOM_IN:      mp_window_adjust_zoom(w, 10); break;
        case IDM_VIEW_ZOOM_OUT:     mp_window_adjust_zoom(w, -10); break;
        case IDM_VIEW_ZOOM_RESET:   mp_window_set_zoom(w, 100); break;

        case IDM_HELP_SHORTCUTS:
            mp_dialog_show_help(w->hwnd, &g_app.pal, &w->fonts);
            break;
        case IDM_HELP_ABOUT:
            MessageBoxW(w->hwnd,
                        L"Markpad Native (0.2.0)\n\n"
                        L"A fast, offline-first Windows Markdown notepad with calculator, "
                        L"spreadsheet workbook support, and recoverable drafts.\n\n"
                        L"Closing a window preserves its draft in Recent Files & Drafts.",
                        L"About Markpad", MB_OK | MB_ICONINFORMATION);
            break;
        default:
            break;
    }
}

static bool mp_window_pretranslate_msg(MpWindow *w, const MSG *msg) {
    if (!w || !msg) return false;
    if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN) return false;

    WPARAM vk = msg->wParam;
    bool ctrl  = (GetKeyState(VK_CONTROL) < 0);
    bool shift = (GetKeyState(VK_SHIFT) < 0);
    bool alt   = (GetKeyState(VK_MENU) < 0);
    bool is_numpad_enter = (vk == VK_RETURN) && ((msg->lParam & (1L << 24)) != 0);
    bool in_edit = is_edit_hwnd(GetFocus());

    /* 1. ALWAYS check 3-modifier Alt+Ctrl+Shift+Right FIRST */
    if (ctrl && alt && shift && vk == VK_RIGHT) {
        mp_window_eval_inline(w);
        return true;
    }

    /* 2. Calculator shortcuts: Alt+Shift */
    if (alt && shift && !ctrl) {
        if (vk == VK_UP)    { mp_window_set_calc_open(w, true, true);  return true; }
        if (vk == VK_DOWN)  { mp_window_set_calc_open(w, false, true); return true; }
        if (vk == VK_RIGHT) { mp_window_send_to_calc(w);               return true; }
        if (vk == VK_LEFT || is_numpad_enter) {
            if (w->calc_pane) mp_calc_pane_insert_result(w->calc_pane);
            return true;
        }
    }

    /* 3. Spreadsheet shortcuts: Alt+Ctrl */
    if (alt && ctrl && !shift) {
        if (vk == VK_UP)    { mp_window_set_sheet_open(w, true, true);  return true; }
        if (vk == VK_DOWN)  { mp_window_set_sheet_open(w, false, true); return true; }
        if (vk == VK_RIGHT) { mp_window_send_to_sheet(w);               return true; }
        if (vk == VK_LEFT || is_numpad_enter) {
            mp_window_insert_from_sheet(w);
            return true;
        }
    }

    /* 4. Ctrl+Tab toggles Formatted / Raw */
    if (ctrl && !alt && vk == VK_TAB) {
        mp_window_toggle_mode(w);
        return true;
    }

    /* 5. Ctrl+Shift shortcuts */
    if (ctrl && shift && !alt) {
        if (vk == 'N') { mp_app_create_window(); return true; }
        if (vk == 'S') { mp_window_save(w, true); return true; }
        if (vk == 'Z' && !in_edit && w->editor) { mp_editor_redo(w->editor); return true; }
    }

    /* 6. Ctrl shortcuts */
    if (ctrl && !shift && !alt) {
        switch (vk) {
            case 'N': mp_window_new_document(w); return true;
            case 'O': mp_window_open_dialog(w); return true;
            case 'S': mp_window_save(w, false); return true;
            case 'W': PostMessageW(w->hwnd, WM_CLOSE, 0, 0); return true;
            case 'F': mp_window_open_find(w, false); return true;
            case 'H': mp_window_open_find(w, true); return true;
            case 'K': mp_window_edit_link(w); return true;
            case VK_OEM_PLUS:
            case VK_ADD:
                mp_window_adjust_zoom(w, 10);
                return true;
            case VK_OEM_MINUS:
            case VK_SUBTRACT:
                mp_window_adjust_zoom(w, -10);
                return true;
            case '0':
            case VK_NUMPAD0:
                mp_window_set_zoom(w, 100);
                return true;
            case 'B': if (!in_edit && w->editor) { mp_editor_format(w->editor, MP_FMT_BOLD); return true; } break;
            case 'I': if (!in_edit && w->editor) { mp_editor_format(w->editor, MP_FMT_ITALIC); return true; } break;
            case 'U': if (!in_edit && w->editor) { mp_editor_format(w->editor, MP_FMT_UNDERLINE); return true; } break;
            case 'Z': if (!in_edit && w->editor) { mp_editor_undo(w->editor); return true; } break;
            case 'Y': if (!in_edit && w->editor) { mp_editor_redo(w->editor); return true; } break;
            default: break;
        }
    }

    /* 7. Function keys */
    if (!ctrl && !alt && !shift && vk == VK_F1) {
        mp_dialog_show_help(w->hwnd, &g_app.pal, &w->fonts);
        return true;
    }
    if (!ctrl && !alt && vk == VK_F3 && mp_find_bar_is_open(w->find_bar)) {
        cb_find_step(w, shift ? -1 : 1);
        return true;
    }

    return false;
}

/* ============================================================================
 * Main Window Procedure
 * ============================================================================ */

static LRESULT CALLBACK main_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            w = (MpWindow *)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)w);
            w->hwnd = hwnd;

            w->dpi = mp_os_get_dpi(hwnd);
            w->zoom_pct = 100;
            w->sidebar_w96 = 340;
            w->tb_hover = TB_ITEM_NONE;
            w->tb_pressed = TB_ITEM_NONE;
            w->banner_hover = -1;
            w->find_current = -1;
            mp_find_result_init(&w->find_res);
            mp_fonts_init(&w->fonts, w->dpi, w->zoom_pct);
            w->workbook = mp_workbook_create();
            w->doc_name = mp_strdup("Untitled");

            w->menu_bar = build_window_menu(w);
            SetMenu(hwnd, w->menu_bar);

            w->hwnd_toolbar = CreateWindowExW(
                0, MP_TOOLBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 100, 38, hwnd, NULL, g_app.hinst, w);
            w->hwnd_status = CreateWindowExW(
                0, MP_STATUS_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 100, 26, hwnd, NULL, g_app.hinst, w);

            MpEditorCallbacks ecbs;
            memset(&ecbs, 0, sizeof(ecbs));
            ecbs.user_data = w;
            ecbs.on_change = cb_editor_change;
            ecbs.on_selection = cb_editor_selection;
            ecbs.on_scroll = cb_editor_scroll;
            ecbs.on_zoom = cb_editor_zoom;
            ecbs.on_live_cell_edited = cb_editor_live_cell_edited;
            ecbs.on_live_cell_clicked = cb_editor_live_cell_clicked;
            ecbs.on_link_clicked = cb_editor_link_clicked;
            ecbs.on_toast = cb_toast;
            w->editor = mp_editor_create(hwnd, g_app.hinst, &g_app.pal, &w->fonts, &ecbs);

            MpFindBarCallbacks fcbs;
            memset(&fcbs, 0, sizeof(fcbs));
            fcbs.user_data = w;
            fcbs.on_query_changed = cb_find_query;
            fcbs.on_step = cb_find_step;
            fcbs.on_replace_one = cb_find_replace_one;
            fcbs.on_replace_all = cb_find_replace_all;
            fcbs.on_close = cb_find_close;
            w->find_bar = mp_find_bar_create(hwnd, g_app.hinst, &g_app.pal, &w->fonts, &fcbs);

            MpCalcPaneCallbacks ccbs;
            memset(&ccbs, 0, sizeof(ccbs));
            ccbs.user_data = w;
            ccbs.on_insert_result = cb_calc_insert;
            ccbs.on_toast = cb_toast;
            ccbs.on_focus_editor = cb_focus_editor;
            w->calc_pane = mp_calc_pane_create(hwnd, g_app.hinst, &g_app.pal, &w->fonts, &ccbs);

            MpSheetPaneCallbacks scbs;
            memset(&scbs, 0, sizeof(scbs));
            scbs.user_data = w;
            scbs.on_workbook_changed = cb_sheet_changed;
            scbs.on_insert_linked = cb_sheet_insert_linked;
            scbs.on_toast = cb_toast;
            scbs.on_focus_editor = cb_focus_editor;
            w->sheet_pane = mp_sheet_pane_create(hwnd, g_app.hinst, w->workbook, &g_app.pal, &w->fonts, &scbs);

            /* Independent upper-right #calc-tab and lower-right #sheet-tab direct children */
            w->hwnd_calc_tab = CreateWindowExW(
                0, MP_TAB_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 28, 54, hwnd, NULL, g_app.hinst, w);
            w->hwnd_sheet_tab = CreateWindowExW(
                0, MP_TAB_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 28, 54, hwnd, NULL, g_app.hinst, w);

            w->hwnd_banner = CreateWindowExW(
                0, MP_BANNER_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS,
                0, 0, 100, 36, hwnd, NULL, g_app.hinst, w);
            w->hwnd_toast = CreateWindowExW(
                0, MP_TOAST_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS,
                0, 0, 240, 28, hwnd, NULL, g_app.hinst, w);

            DragAcceptFiles(hwnd, TRUE);
            mp_os_apply_dark_titlebar(hwnd, g_app.pal.is_dark);

            /* Create deferred recovery record for this window */
            MpRecoveryPatch init_patch;
            memset(&init_patch, 0, sizeof(init_patch));
            init_patch.name = "Untitled";
            init_patch.set_markdown = true;
            init_patch.markdown = "";
            init_patch.markdown_len = 0;
            init_patch.set_dirty = true;
            init_patch.dirty = false;
            init_patch.mode = "formatted";

            MpRecoveryEntry ent;
            memset(&ent, 0, sizeof(ent));
            char rerr[128];
            if (mp_recovery_create_deferred(&g_app.store, &init_patch, &ent, rerr, sizeof(rerr))) {
                copy_cstr(w->doc_id, sizeof(w->doc_id), ent.meta.id);
                w->is_deferred = true;
                mp_recovery_entry_free(&ent);
            }

            if (w->editor) mp_editor_set_body(w->editor, "", 0, MP_MODE_FORMATTED);
            mp_window_update_title(w);
            mp_window_update_status(w, true);
            mp_window_layout(w);
            return 0;
        }
        case WM_SIZE:
            if (w && wParam != SIZE_MINIMIZED) {
                mp_window_layout(w);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            if (!w) break;
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            mp_fill_rect(hdc, &rc, g_app.pal.bg);
            if (!IsRectEmpty(&w->rc_splitter)) {
                mp_fill_rect(hdc, &w->rc_splitter, g_app.pal.chrome);
                RECT sline = { w->rc_splitter.left, w->rc_splitter.top, w->rc_splitter.left + 1, w->rc_splitter.bottom };
                mp_fill_rect(hdc, &sline, g_app.pal.line);
            }
            if (!IsRectEmpty(&w->rc_calc_reserve)) {
                mp_fill_rect(hdc, &w->rc_calc_reserve, g_app.pal.surface_subtle);
                RECT lline = { w->rc_calc_reserve.left, w->rc_calc_reserve.top,
                               w->rc_calc_reserve.left + 1, w->rc_calc_reserve.bottom };
                mp_fill_rect(hdc, &lline, g_app.pal.line);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETFOCUS:
            if (w && w->editor) SetFocus(mp_editor_hwnd(w->editor));
            return 0;
        case WM_INITMENUPOPUP:
            if (w) mp_window_sync_menus(w);
            return 0;
        case WM_COMMAND:
            if (w) mp_window_handle_command(w, LOWORD(wParam));
            return 0;
        case WM_TIMER:
            if (!w) break;
            if (wParam == TIMER_CHECKPOINT) {
                KillTimer(hwnd, TIMER_CHECKPOINT);
                char cerr[128];
                mp_window_write_checkpoint(w, false, cerr, sizeof(cerr));
                return 0;
            }
            if (wParam == TIMER_TOAST) {
                KillTimer(hwnd, TIMER_TOAST);
                w->toast_visible = false;
                if (w->hwnd_toast) ShowWindow(w->hwnd_toast, SW_HIDE);
                return 0;
            }
            if (wParam == TIMER_STATS) {
                KillTimer(hwnd, TIMER_STATS);
                mp_window_update_status(w, true);
                if (!w->suppress_find_refresh && mp_find_bar_is_open(w->find_bar)) {
                    mp_window_refresh_find(w, false);
                }
                return 0;
            }
            break;
        case WM_DROPFILES: {
            if (!w) break;
            HDROP hdrop = (HDROP)wParam;
            UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
            wchar_t cwd[MP_RECOVERY_MAX_PATH];
            GetCurrentDirectoryW(MP_RECOVERY_MAX_PATH, cwd);
            for (UINT i = 0; i < count; i++) {
                wchar_t fpath[MP_RECOVERY_MAX_PATH];
                if (DragQueryFileW(hdrop, i, fpath, MP_RECOVERY_MAX_PATH) == 0) continue;
                wchar_t resolved[MP_RECOVERY_MAX_PATH];
                MpCliTargetKind kind = mp_classify_cli_target(fpath, cwd, g_app.exe_path, resolved, MP_RECOVERY_MAX_PATH);
                if (kind == MP_CLI_IGNORE) continue;

                bool reuse = false;
                if (i == 0 && !w->dirty && !w->file_path) {
                    MpRecoveryMeta meta;
                    memset(&meta, 0, sizeof(meta));
                    if (mp_recovery_get_meta(&g_app.store, w->doc_id, &meta)) {
                        reuse = mp_is_reusable_blank_doc(&meta);
                        mp_recovery_meta_free(&meta);
                    }
                }
                MpWindow *target = reuse ? w : mp_app_create_window();
                if (target) mp_window_open_path(target, resolved, kind == MP_CLI_NEW_FILE);
            }
            DragFinish(hdrop);
            return 0;
        }
        case WM_DPICHANGED: {
            if (!w) break;
            UINT new_dpi = HIWORD(wParam);
            if (new_dpi >= 48 && new_dpi <= 480) {
                w->dpi = new_dpi;
                mp_fonts_free(&w->fonts);
                mp_fonts_init(&w->fonts, w->dpi, w->zoom_pct);
                const RECT *sug = (const RECT *)lParam;
                if (sug) {
                    SetWindowPos(hwnd, NULL, sug->left, sug->top,
                                 sug->right - sug->left, sug->bottom - sug->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
                mp_window_apply_visuals(w);
            }
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (g_app.theme_pref == MP_THEME_SYSTEM) {
                bool sys_dark = mp_os_system_prefers_dark();
                if (sys_dark != g_app.pal.is_dark) {
                    mp_window_apply_theme_all();
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (w && !IsRectEmpty(&w->rc_splitter)) {
                POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
                if (PtInRect(&w->rc_splitter, pt)) {
                    w->dragging_splitter = true;
                    SetCapture(hwnd);
                    return 0;
                }
            }
            break;
        }
        case WM_MOUSEMOVE: {
            if (w && w->dragging_splitter) {
                RECT cr;
                GetClientRect(hwnd, &cr);
                int mx = (short)LOWORD(lParam);
                int px_w = cr.right - mx;
                int w96 = MulDiv(px_w, 96, (int)(w->dpi ? w->dpi : 96));
                if (w96 < 240) w96 = 240;
                if (w96 > 640) w96 = 640;
                w->sidebar_w96 = w96;
                mp_window_layout(w);
                return 0;
            }
            break;
        }
        case WM_LBUTTONUP:
            if (w && w->dragging_splitter) {
                w->dragging_splitter = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            break;
        case WM_SETCURSOR:
            if (w && LOWORD(lParam) == HTCLIENT && !IsRectEmpty(&w->rc_splitter)) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (PtInRect(&w->rc_splitter, pt)) {
                    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        case WM_CLOSE: {
            if (!w) break;
            /* Never destroy a window while a modal dialog owns it (unless full app exit) */
            if (!IsWindowEnabled(hwnd) && !g_app.quitting) {
                MessageBeep(MB_OK);
                return 0;
            }
            KillTimer(hwnd, TIMER_CHECKPOINT);
            KillTimer(hwnd, TIMER_STATS);
            if (w->sheet_pane) mp_sheet_pane_commit_editing(w->sheet_pane);

            /* Durable final-close checkpoint: if write FAILS, keep window open! */
            char cerr[256];
            cerr[0] = '\0';
            if (!mp_window_write_checkpoint(w, true, cerr, sizeof(cerr))) {
                wchar_t *we = utf8_to_wide(cerr[0] ? cerr : "Could not save recovery draft before closing.");
                wchar_t full_msg[512];
                swprintf(full_msg, 512,
                         L"Markpad could not write your recovery checkpoint:\n\n%ls\n\n"
                         L"This window has been kept open so your work is not lost. Please save your document manually.",
                         we ? we : L"Disk error");
                free(we);
                MessageBoxW(hwnd, full_msg, L"Could Not Close Safely — Markpad", MB_OK | MB_ICONERROR);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_NCDESTROY:
            if (w) {
                KillTimer(hwnd, TIMER_CHECKPOINT);
                KillTimer(hwnd, TIMER_TOAST);
                KillTimer(hwnd, TIMER_STATS);
                app_unregister_window(w);
                if (w->editor)     mp_editor_destroy(w->editor);
                if (w->find_bar)   mp_find_bar_destroy(w->find_bar);
                if (w->calc_pane)  mp_calc_pane_destroy(w->calc_pane);
                if (w->sheet_pane) mp_sheet_pane_destroy(w->sheet_pane);
                if (w->workbook)   mp_workbook_free(w->workbook);
                mp_find_result_free(&w->find_res);
                mp_fonts_free(&w->fonts);
                free(w->doc_name);
                free(w->file_path);
                free(w);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                if (g_app.window_count == 0) {
                    PostQuitMessage(0);
                }
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Window Creation & Class Registration
 * ============================================================================ */

static MpWindow *mp_app_create_window(void) {
    MpWindow *w = (MpWindow *)calloc(1, sizeof(*w));
    if (!w) return NULL;

    UINT dpi = mp_os_get_dpi(NULL);
    int ww = mp_os_scale(1060, dpi);
    int wh = mp_os_scale(720, dpi);

    HWND hwnd = CreateWindowExW(
        0, MP_MAIN_CLASS, L"Untitled \x2014 Markpad",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, ww, wh,
        NULL, NULL, g_app.hinst, w);
    if (!hwnd) {
        free(w);
        return NULL;
    }
    app_register_window(w);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    if (w->editor) SetFocus(mp_editor_hwnd(w->editor));
    return w;
}

static bool register_all_classes(HINSTANCE hinst) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = main_wndproc;
    wc.hInstance     = hinst;
    wc.hIcon         = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_MARKPAD_APP));
    wc.hIconSm       = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(IDI_MARKPAD_APP), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = MP_MAIN_CLASS;
    if (!RegisterClassExW(&wc)) return false;

    static const struct { const wchar_t *name; WNDPROC proc; } SUBS[] = {
        { MP_TOOLBAR_CLASS, toolbar_wndproc },
        { MP_STATUS_CLASS,  status_wndproc },
        { MP_TAB_CLASS,     ribbon_tab_wndproc },
        { MP_BANNER_CLASS,  banner_wndproc },
        { MP_TOAST_CLASS,   toast_wndproc },
    };
    for (size_t i = 0; i < sizeof(SUBS) / sizeof(SUBS[0]); i++) {
        WNDCLASSEXW sc;
        memset(&sc, 0, sizeof(sc));
        sc.cbSize        = sizeof(sc);
        sc.style         = CS_HREDRAW | CS_VREDRAW;
        sc.lpfnWndProc   = SUBS[i].proc;
        sc.hInstance     = hinst;
        sc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        sc.lpszClassName = SUBS[i].name;
        if (!RegisterClassExW(&sc)) return false;
    }

    if (!mp_editor_register_class(hinst))     return false;
    if (!mp_find_bar_register_class(hinst))   return false;
    if (!mp_calc_pane_register_class(hinst))  return false;
    if (!mp_sheet_pane_register_class(hinst)) return false;
    return true;
}

/* ============================================================================
 * Entry Point (wWinMain — Multi-Window, Zero Single-Instance Lock!)
 * ============================================================================ */

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    mp_os_init();
    InitCommonControls();

    memset(&g_app, 0, sizeof(g_app));
    g_app.hinst = hInstance;
    mp_recovery_store_init_empty(&g_app.store);

    GetModuleFileNameW(NULL, g_app.exe_path, MP_RECOVERY_MAX_PATH);

    char err[256];
    err[0] = '\0';
    if (!mp_resolve_runtime_profile(g_app.exe_path, &g_app.profile, err, sizeof(err))) {
        wchar_t *we = utf8_to_wide(err[0] ? err : "Could not initialize Markpad profile.");
        MessageBoxW(NULL, we ? we : L"Could not initialize Markpad profile.",
                    L"Markpad Could Not Start", MB_OK | MB_ICONERROR);
        free(we);
        return 1;
    }

    if (!mp_recovery_init(&g_app.store, g_app.profile.recovery_dir, err, sizeof(err))) {
        /* Non-fatal: continue with empty in-memory store if recovery init reports error */
        mp_recovery_store_init_empty(&g_app.store);
    }

    g_app.theme_pref = theme_pref_from_str(g_app.store.theme);
    mp_theme_get_palette(g_app.theme_pref, &g_app.pal);

    if (!register_all_classes(hInstance)) {
        MessageBoxW(NULL, L"Failed to register Markpad window classes.", L"Markpad", MB_OK | MB_ICONERROR);
        mp_recovery_store_free(&g_app.store);
        return 1;
    }

    /* Parse CLI file targets (never enforce single-window lock!) */
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t cwd[MP_RECOVERY_MAX_PATH];
    GetCurrentDirectoryW(MP_RECOVERY_MAX_PATH, cwd);

    size_t opened_cli = 0;
    if (argv && argc > 1) {
        for (int i = 1; i < argc; i++) {
            wchar_t resolved[MP_RECOVERY_MAX_PATH];
            MpCliTargetKind kind = mp_classify_cli_target(argv[i], cwd, g_app.exe_path, resolved, MP_RECOVERY_MAX_PATH);
            if (kind == MP_CLI_IGNORE) continue;
            MpWindow *w = mp_app_create_window();
            if (w) {
                mp_window_open_path(w, resolved, kind == MP_CLI_NEW_FILE);
                opened_cli++;
            }
        }
    }
    if (argv) LocalFree(argv);

    if (opened_cli == 0) {
        MpWindow *w = mp_app_create_window();
        if (w) mp_window_check_crashed_drafts(w);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        MpWindow *w = window_from_any_hwnd(msg.hwnd);
        if (w && mp_window_pretranslate_msg(w, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    free(g_app.windows);
    mp_recovery_store_free(&g_app.store);
    return (int)msg.wParam;
}
