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

#ifndef CS_DROPSHADOW
#define CS_DROPSHADOW 0x00020000
#endif

#define MP_MAIN_CLASS     L"MarkpadMainWindow"
#define MP_MENUBAR_CLASS  L"MarkpadMenuBar"
#define MP_POPUP_CLASS    L"MarkpadPopupMenu"
#define MP_TOOLBAR_CLASS  L"MarkpadToolbar"
#define MP_STATUS_CLASS   L"MarkpadStatusBar"
#define MP_TAB_CLASS      L"MarkpadRibbonTab"
#define MP_SPLITTER_CLASS L"MarkpadSplitter"
#define MP_BANNER_CLASS   L"MarkpadAlertBanner"
#define MP_TOAST_CLASS    L"MarkpadToast"

#define MP_MENUBAR_COUNT  4
#define MP_MENU_MAX_ITEMS 24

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
    HWND          hwnd_menubar;
    HWND          hwnd_toolbar;
    HWND          hwnd_status;
    HWND          hwnd_calc_tab;
    HWND          hwnd_sheet_tab;
    HWND          hwnd_splitter;
    HWND          hwnd_banner;
    HWND          hwnd_toast;
    HWND          hwnd_tooltip;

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

    /* Sidebar & floating splitter state */
    bool              calc_open;
    bool              sheet_open;
    int               sidebar_w96;
    int               last_sb_inset;
    bool              dragging_splitter;
    bool              splitter_hover;
    bool              splitter_tracking;

    /* Custom client-area menu bar interactive state */
    RECT              mb_rects[MP_MENUBAR_COUNT];
    int               mb_hover;
    int               mb_open_idx;
    bool              mb_tracking;
    bool              menu_active;

    /* Toolbar interactive state */
    RECT              tb_rects[TB_ITEM_COUNT];
    RECT              tb_tt_rects[TB_ITEM_COUNT];
    bool              tb_visible[TB_ITEM_COUNT];
    int               tb_hover;
    int               tb_pressed;
    bool              tb_tracking;

    /* Statusbar interactive state */
    RECT              sb_rc_wrap;
    RECT              sb_rc_zoom;
    RECT              sb_rc_theme;
    RECT              sb_tt_wrap;
    RECT              sb_tt_zoom;
    RECT              sb_tt_theme;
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

static bool is_blank_utf8(const char *s, size_t len) {
    if (!s || len == 0) return true;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
    }
    return true;
}

static bool is_edit_hwnd(HWND hwnd) {
    if (!hwnd) return false;
    wchar_t cls[32];
    if (GetClassNameW(hwnd, cls, 32) <= 0) return false;
    return _wcsicmp(cls, L"Edit") == 0;
}

static COLORREF blend_color(COLORREF fg, COLORREF bg, int alpha_pct) {
    int r = (GetRValue(fg) * alpha_pct + GetRValue(bg) * (100 - alpha_pct)) / 100;
    int g = (GetGValue(fg) * alpha_pct + GetGValue(bg) * (100 - alpha_pct)) / 100;
    int b = (GetBValue(fg) * alpha_pct + GetBValue(bg) * (100 - alpha_pct)) / 100;
    return RGB(r, g, b);
}

static void mp_apply_round_rgn(HWND hwnd, int w, int h, int diam) {
    if (!hwnd || w <= 0 || h <= 0) return;
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, diam, diam);
    if (rgn && !SetWindowRgn(hwnd, rgn, TRUE)) {
        DeleteObject(rgn);
    }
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
static void mp_window_handle_command(MpWindow *w, WORD id);
static void mp_window_open_menubar_menu(MpWindow *w, int top_idx, bool from_keyboard);
static void mp_window_open_block_popup(MpWindow *w);
static void mp_window_open_theme_popup(MpWindow *w);
static void tt_sync_toolbar(MpWindow *w);
static void tt_sync_statusbar(MpWindow *w);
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
    if (w->hwnd_menubar)   InvalidateRect(w->hwnd_menubar, NULL, FALSE);
    if (w->hwnd_toolbar)   InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
    if (w->hwnd_status)    InvalidateRect(w->hwnd_status, NULL, FALSE);
    if (w->hwnd_calc_tab)  InvalidateRect(w->hwnd_calc_tab, NULL, FALSE);
    if (w->hwnd_sheet_tab) InvalidateRect(w->hwnd_sheet_tab, NULL, FALSE);
    if (w->hwnd_splitter)  InvalidateRect(w->hwnd_splitter, NULL, FALSE);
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
    if (pct > 300) pct = 300;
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
    if (w->editor && mp_editor_hwnd(w->editor)) {
        InvalidateRect(mp_editor_hwnd(w->editor), NULL, FALSE);
    }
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
    if (w->editor && mp_editor_hwnd(w->editor)) {
        InvalidateRect(mp_editor_hwnd(w->editor), NULL, FALSE);
    }
    if (focus_target) {
        if (open && w->sheet_pane) mp_sheet_pane_focus(w->sheet_pane);
        else if (!open && w->editor) SetFocus(mp_editor_hwnd(w->editor));
    }
}

static void mp_window_send_to_calc(MpWindow *w) {
    if (!w || !w->editor || !w->calc_pane) return;
    size_t slen = 0;
    char *sel = mp_editor_get_selection_text(w->editor, &slen);
    if (!sel || is_blank_utf8(sel, slen)) {
        free(sel);
        mp_window_show_toast(w, "Select a number or equation to send to the calculator");
        return;
    }
    bool ok = mp_calc_pane_receive(w->calc_pane, sel);
    free(sel);
    if (ok) {
        mp_window_set_calc_open(w, true, true);
    } else {
        mp_window_show_toast(w, "Selection is not a valid number or equation");
    }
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
    if (!sel || slen == 0) {
        free(sel);
        mp_window_show_toast(w, "Select text to send to the spreadsheet");
        return;
    }
    mp_window_set_sheet_open(w, true, false);
    mp_sheet_pane_receive_text(w->sheet_pane, sel);
    mp_sheet_pane_focus(w->sheet_pane);
    free(sel);
}

static void mp_window_insert_from_sheet(MpWindow *w) {
    if (!w || !w->editor || !w->sheet_pane) return;
    MpBuf md;
    mp_buf_init(&md);
    bool is_table = false;
    if (mp_sheet_pane_get_selection_spec(w->sheet_pane, &md, &is_table) && md.len > 0) {
        if (is_table) {
            MpBuf wrapped;
            mp_buf_init(&wrapped);
            if (mp_buf_push_bytes(&wrapped, "\n\n", 2) &&
                mp_buf_push_bytes(&wrapped, md.data, md.len) &&
                mp_buf_push_bytes(&wrapped, "\n\n", 2)) {
                mp_editor_insert_text(w->editor, wrapped.data, wrapped.len, false);
            }
            mp_buf_free(&wrapped);
        } else {
            mp_editor_insert_text(w->editor, md.data, md.len, false);
        }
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
        mp_find_bar_set_count(w->find_bar, (q && q[0]) ? "0 found" : "", false);
        free(q);
    } else {
        char buf[64];
        snprintf(buf, sizeof(buf), "%d / %lu%s",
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

    mp_editor_find_matches(w->editor, query, strlen(query), &opts, &w->find_res);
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
    w->saved_bytes = (has_fp && fp && fp->exists)
                         ? fp->size
                         : ((has_fp || (wpath && wpath[0] && !dirty)) ? (uint64_t)raw_len : 0);
    w->prospective_bytes = (uint64_t)raw_len;

    bool has_sheet_cells = false;
    if (w->workbook) {
        for (size_t i = 0; i < w->workbook->sheet_count; i++) {
            if (w->workbook->sheets[i] && w->workbook->sheets[i]->cell_count > 0) {
                has_sheet_cells = true;
                break;
            }
        }
    }
    if (has_sheet_cells) {
        mp_window_set_sheet_open(w, true, false);
    }

    mp_window_sync_live_links(w, NULL);
    w->dirty = dirty;
    if (!dirty && w->hwnd) {
        KillTimer(w->hwnd, TIMER_CHECKPOINT);
        w->checkpoint_needed = false;
    }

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
    if (!w || !w->editor) return;
    if (w->sheet_pane) mp_sheet_pane_commit_editing(w->sheet_pane);
    if (w->hwnd) {
        KillTimer(w->hwnd, TIMER_CHECKPOINT);
        KillTimer(w->hwnd, TIMER_STATS);
    }

    /* Flush checkpoint & close old recovery record cleanly so drafts are preserved */
    char cerr[256];
    cerr[0] = '\0';
    if (!mp_window_write_checkpoint(w, true, cerr, sizeof(cerr))) {
        wchar_t *we = utf8_to_wide(cerr[0] ? cerr : "Could not preserve the current document before starting a new one.");
        MessageBoxW(w->hwnd, we ? we : L"Could not preserve the current document.", L"Markpad", MB_OK | MB_ICONERROR);
        free(we);
        return;
    }

    /* Allocate a new blank deferred recovery record for this window */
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
    } else {
        w->doc_id[0] = '\0';
        w->is_deferred = false;
    }

    /* Replace THIS window in-place with a blank Untitled document */
    free(w->file_path);
    w->file_path = NULL;
    free(w->doc_name);
    w->doc_name = mp_strdup("Untitled");
    w->has_fingerprint = false;
    memset(&w->disk_fp, 0, sizeof(w->disk_fp));
    w->dirty = false;
    w->externally_modified = false;
    w->checkpoint_needed = false;
    w->saved_bytes = 0;
    w->prospective_bytes = 0;
    w->wb_bytes_cache = 0;
    w->wb_bytes_dirty = false;
    w->edit_gen++;

    mp_window_hide_banner(w);
    if (w->calc_pane) mp_calc_pane_reset(w->calc_pane);
    mp_window_set_calc_open(w, false, false);
    mp_window_set_sheet_open(w, false, false);
    mp_editor_set_word_wrap(w->editor, true);
    mp_window_replace_workbook(w, mp_workbook_create());
    mp_editor_set_body(w->editor, "", 0, MP_MODE_FORMATTED);

    if (w->find_bar && mp_find_bar_is_open(w->find_bar)) {
        mp_find_bar_close(w->find_bar);
        mp_window_refresh_find(w, false);
        mp_window_layout(w);
    }
    mp_window_update_title(w);
    mp_window_update_status(w, true);
    if (w->hwnd_toolbar) InvalidateRect(w->hwnd_toolbar, NULL, FALSE);
    SetFocus(mp_editor_hwnd(w->editor));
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

/* ============================================================================
 * Lightweight Native Tooltips (TOOLTIPS_CLASSW — ComCtl32, WinXP SP3 Safe)
 * ============================================================================ */

static const wchar_t *tt_toolbar_text(const MpWindow *w, int idx) {
    if (!w) return L"";
    switch (idx) {
        case TB_ITEM_BLOCK:     return L"Paragraph style";
        case TB_ITEM_BOLD:      return L"Bold (Ctrl+B)";
        case TB_ITEM_ITALIC:    return L"Italic (Ctrl+I)";
        case TB_ITEM_UNDERLINE: return L"Underline (Ctrl+U)";
        case TB_ITEM_STRIKE:    return L"Strikethrough";
        case TB_ITEM_BULLET:    return L"Bullet list";
        case TB_ITEM_ORDERED:   return L"Numbered list";
        case TB_ITEM_TASK:      return L"Checklist";
        case TB_ITEM_QUOTE:     return L"Quote";
        case TB_ITEM_UNLINK:    return L"Break link";
        case TB_ITEM_LINK:      return w->status.in_link ? L"Edit link (Ctrl+K)" : L"Insert link (Ctrl+K)";
        case TB_ITEM_CODE:      return L"Inline code";
        case TB_ITEM_CODEBLOCK: return L"Code block";
        case TB_ITEM_HTML:      return L"Insert HTML block";
        case TB_ITEM_TABLE:     return L"Insert Markdown table";
        case TB_ITEM_HR:        return L"Horizontal rule";
        case TB_ITEM_MODE:      return L"Switch formatted / raw (Ctrl+Tab)";
        default:                return L"";
    }
}

static const wchar_t *tt_status_text(StatusHit hit) {
    switch (hit) {
        case SB_HIT_WRAP: return L"Toggle word wrap (default on)";
        case SB_HIT_ZOOM: return L"Reset zoom to 100% (Ctrl+mouse wheel to zoom)";
        case SB_HIT_THEME:
            if (g_app.theme_pref == MP_THEME_LIGHT) return L"Theme: Light";
            if (g_app.theme_pref == MP_THEME_DARK)  return L"Theme: Dark";
            return L"Theme: System";
        default: return L"";
    }
}

static void tt_init_window(MpWindow *w) {
    if (!w || !w->hwnd) return;
    w->hwnd_tooltip = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        w->hwnd, NULL, g_app.hinst, NULL);
    if (!w->hwnd_tooltip) return;

    SendMessageW(w->hwnd_tooltip, TTM_SETMAXTIPWIDTH, 0, 320);
    SendMessageW(w->hwnd_tooltip, TTM_SETDELAYTIME, TTDT_INITIAL, 450);

    if (w->hwnd_calc_tab) {
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize   = sizeof(ti);
        ti.uFlags   = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd     = w->hwnd;
        ti.uId      = (UINT_PTR)w->hwnd_calc_tab;
        ti.lpszText = L"Toggle calculator (Alt+Shift+Up / Down)";
        SendMessageW(w->hwnd_tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
    if (w->hwnd_sheet_tab) {
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize   = sizeof(ti);
        ti.uFlags   = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd     = w->hwnd;
        ti.uId      = (UINT_PTR)w->hwnd_sheet_tab;
        ti.lpszText = L"Toggle spreadsheet (Alt+Ctrl+Up / Down)";
        SendMessageW(w->hwnd_tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
    if (w->hwnd_toolbar) {
        for (int i = 0; i < TB_ITEM_COUNT; i++) {
            SetRectEmpty(&w->tb_tt_rects[i]);
            TTTOOLINFOW ti;
            memset(&ti, 0, sizeof(ti));
            ti.cbSize   = sizeof(ti);
            ti.uFlags   = TTF_SUBCLASS;
            ti.hwnd     = w->hwnd_toolbar;
            ti.uId      = (UINT_PTR)(100 + i);
            ti.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(w->hwnd_tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
    if (w->hwnd_status) {
        SetRectEmpty(&w->sb_tt_wrap);
        SetRectEmpty(&w->sb_tt_zoom);
        SetRectEmpty(&w->sb_tt_theme);
        static const StatusHit HITS[3] = { SB_HIT_WRAP, SB_HIT_ZOOM, SB_HIT_THEME };
        for (int i = 0; i < 3; i++) {
            TTTOOLINFOW ti;
            memset(&ti, 0, sizeof(ti));
            ti.cbSize   = sizeof(ti);
            ti.uFlags   = TTF_SUBCLASS;
            ti.hwnd     = w->hwnd_status;
            ti.uId      = (UINT_PTR)(200 + (int)HITS[i]);
            ti.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(w->hwnd_tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
}

static void tt_sync_toolbar(MpWindow *w) {
    if (!w || !w->hwnd_tooltip || !w->hwnd_toolbar) return;
    RECT empty_rc = { 0, 0, 0, 0 };
    for (int i = 0; i < TB_ITEM_COUNT; i++) {
        RECT want = w->tb_visible[i] ? w->tb_rects[i] : empty_rc;
        if (!EqualRect(&want, &w->tb_tt_rects[i])) {
            w->tb_tt_rects[i] = want;
            TTTOOLINFOW ti;
            memset(&ti, 0, sizeof(ti));
            ti.cbSize = sizeof(ti);
            ti.hwnd   = w->hwnd_toolbar;
            ti.uId    = (UINT_PTR)(100 + i);
            ti.rect   = want;
            SendMessageW(w->hwnd_tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
    }
}

static void tt_sync_statusbar(MpWindow *w) {
    if (!w || !w->hwnd_tooltip || !w->hwnd_status) return;
    struct { StatusHit hit; const RECT *want; RECT *cached; } items[3] = {
        { SB_HIT_WRAP,  &w->sb_rc_wrap,  &w->sb_tt_wrap  },
        { SB_HIT_ZOOM,  &w->sb_rc_zoom,  &w->sb_tt_zoom  },
        { SB_HIT_THEME, &w->sb_rc_theme, &w->sb_tt_theme },
    };
    for (int i = 0; i < 3; i++) {
        if (!EqualRect(items[i].want, items[i].cached)) {
            *items[i].cached = *items[i].want;
            TTTOOLINFOW ti;
            memset(&ti, 0, sizeof(ti));
            ti.cbSize = sizeof(ti);
            ti.hwnd   = w->hwnd_status;
            ti.uId    = (UINT_PTR)(200 + (int)items[i].hit);
            ti.rect   = *items[i].want;
            SendMessageW(w->hwnd_tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
    }
}

/* ============================================================================
 * Recent Files Timestamp Formatting (1:1 Match to src/ui/recent-time.js)
 * ============================================================================ */

static WORD days_in_month_cal(WORD yr, WORD mo) {
    static const WORD MDAYS[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mo < 1 || mo > 12) return 31;
    WORD d = MDAYS[mo - 1];
    if (mo == 2 && ((yr % 4 == 0 && yr % 100 != 0) || (yr % 400 == 0))) d = 29;
    return d;
}

static uint64_t filetime_to_u64(const FILETIME *ft) {
    ULARGE_INTEGER uli;
    uli.LowPart  = ft->dwLowDateTime;
    uli.HighPart = ft->dwHighDateTime;
    return (uint64_t)uli.QuadPart;
}

static void format_recent_time_wide(const char *iso_utc, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = L'\0';
    if (!iso_utc || !iso_utc[0]) {
        wcsncpy(out, L"Unknown date", cap - 1);
        out[cap - 1] = L'\0';
        return;
    }

    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (sscanf(iso_utc, "%4d-%2d-%2dT%2d:%2d:%2d", &yr, &mo, &dy, &hr, &mn, &sc) < 5 ||
        yr < 1601 || mo < 1 || mo > 12 || dy < 1 || dy > 31 ||
        hr < 0 || hr > 23 || mn < 0 || mn > 59 || sc < 0 || sc > 60) {
        wcsncpy(out, L"Unknown date", cap - 1);
        out[cap - 1] = L'\0';
        return;
    }
    if (sc > 59) sc = 59;

    SYSTEMTIME utc_st;
    memset(&utc_st, 0, sizeof(utc_st));
    utc_st.wYear   = (WORD)yr;
    utc_st.wMonth  = (WORD)mo;
    utc_st.wDay    = (WORD)dy;
    utc_st.wHour   = (WORD)hr;
    utc_st.wMinute = (WORD)mn;
    utc_st.wSecond = (WORD)sc;

    SYSTEMTIME loc_st;
    memset(&loc_st, 0, sizeof(loc_st));
    if (!SystemTimeToTzSpecificLocalTime(NULL, &utc_st, &loc_st)) {
        loc_st = utc_st;
    }

    /* Compare against 6 months before local now */
    SYSTEMTIME now_st;
    GetLocalTime(&now_st);
    SYSTEMTIME thresh_st = now_st;
    if (thresh_st.wMonth > 6) {
        thresh_st.wMonth = (WORD)(thresh_st.wMonth - 6);
    } else {
        thresh_st.wYear  = (WORD)(thresh_st.wYear - 1);
        thresh_st.wMonth = (WORD)(thresh_st.wMonth + 6);
    }
    WORD max_day = days_in_month_cal(thresh_st.wYear, thresh_st.wMonth);
    if (thresh_st.wDay > max_day) thresh_st.wDay = max_day;

    FILETIME loc_ft, thresh_ft;
    bool older = false;
    if (SystemTimeToFileTime(&loc_st, &loc_ft) && SystemTimeToFileTime(&thresh_st, &thresh_ft)) {
        older = (filetime_to_u64(&loc_ft) < filetime_to_u64(&thresh_ft));
    }

    static const wchar_t *MONTHS[12] = {
        L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
        L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"
    };
    const wchar_t *mstr = (loc_st.wMonth >= 1 && loc_st.wMonth <= 12) ? MONTHS[loc_st.wMonth - 1] : L"Jan";
    unsigned h12 = (unsigned)(loc_st.wHour % 12);
    if (h12 == 0) h12 = 12;
    const wchar_t *ampm = (loc_st.wHour >= 12) ? L"PM" : L"AM";

    if (older) {
        swprintf(out, cap, L"'%02u %ls %u \x00B7 %u:%02u %ls",
                 (unsigned)(loc_st.wYear % 100), mstr, (unsigned)loc_st.wDay,
                 h12, (unsigned)loc_st.wMinute, ampm);
    } else {
        swprintf(out, cap, L"%ls %u \x00B7 %u:%02u %ls",
                 mstr, (unsigned)loc_st.wDay,
                 h12, (unsigned)loc_st.wMinute, ampm);
    }
}

/* ============================================================================
 * Custom Dark/Light Themed Popup Menu (MarkpadPopupMenu) & Client Menu Bar
 * ============================================================================ */

typedef enum {
    MP_MENU_NORMAL = 0,
    MP_MENU_SEPARATOR,
    MP_MENU_SUBMENU,
    MP_MENU_RECENT
} MpMenuItemKind;

typedef enum {
    MP_SUB_NONE = 0,
    MP_SUB_RECENTS,
    MP_SUB_APPEARANCE
} MpSubmenuId;

typedef struct {
    MpMenuItemKind kind;
    WORD           cmd_id;
    MpSubmenuId    submenu_id;
    wchar_t        label[192];
    wchar_t        shortcut[64];
    wchar_t        date_text[48];
    bool           disabled;
    bool           checked;
    bool           is_radio;
    bool           is_italic;
    bool           is_dirty_dot;
} MpMenuItem;

typedef struct {
    HWND        hwnd;
    MpWindow   *owner;
    MpMenuItem  items[MP_MENU_MAX_ITEMS];
    int         item_count;
    RECT        item_rects[MP_MENU_MAX_ITEMS];
    int         hover_idx;
    int         open_sub_idx;
    int         width;
    int         height;
    int         right_col_w;
    bool        has_submenu;
    bool        is_submenu;
    int         min_w96;
} MpPopupView;

static void copy_wstr_n(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = L'\0'; return; }
    size_t i = 0;
    while (i + 1 < cap && src[i] != L'\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = L'\0';
}

static void popup_reset(MpPopupView *pv, MpWindow *owner, bool is_submenu, int min_w96) {
    memset(pv, 0, sizeof(*pv));
    pv->owner = owner;
    pv->hover_idx = -1;
    pv->open_sub_idx = -1;
    pv->is_submenu = is_submenu;
    pv->min_w96 = min_w96;
}

static MpMenuItem *popup_add(MpPopupView *pv, MpMenuItemKind kind, WORD cmd_id,
                             const wchar_t *label, const wchar_t *shortcut) {
    if (!pv || pv->item_count >= MP_MENU_MAX_ITEMS) return NULL;
    MpMenuItem *it = &pv->items[pv->item_count++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    it->cmd_id = cmd_id;
    if (label) copy_wstr_n(it->label, sizeof(it->label) / sizeof(it->label[0]), label);
    if (shortcut) copy_wstr_n(it->shortcut, sizeof(it->shortcut) / sizeof(it->shortcut[0]), shortcut);
    return it;
}

static void popup_add_sep(MpPopupView *pv) {
    popup_add(pv, MP_MENU_SEPARATOR, 0, NULL, NULL);
}

static void popup_build_appearance(MpPopupView *pv) {
    MpMenuItem *it;
    it = popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_THEME_SYSTEM, L"System (default)", NULL);
    if (it) { it->is_radio = true; it->checked = (g_app.theme_pref == MP_THEME_SYSTEM); }
    it = popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_THEME_LIGHT, L"Light", NULL);
    if (it) { it->is_radio = true; it->checked = (g_app.theme_pref == MP_THEME_LIGHT); }
    it = popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_THEME_DARK, L"Dark", NULL);
    if (it) { it->is_radio = true; it->checked = (g_app.theme_pref == MP_THEME_DARK); }
}

static void popup_build_recents(MpWindow *w, MpPopupView *pv) {
    w->recent_menu_count = 0;
    MpRecoveryListItem *items = NULL;
    size_t count = 0;
    if (mp_recovery_list(&g_app.store, &items, &count)) {
        size_t show = count > 15 ? 15 : count;
        for (size_t i = 0; i < show; i++) {
            copy_cstr(w->recent_menu_ids[i], 40, items[i].id);
            w->recent_menu_count++;

            bool is_untitled = (!items[i].path || !items[i].path[0]);
            const char *title_u8 = "Untitled";
            if (is_untitled) {
                if (items[i].draft_title && items[i].draft_title[0]) title_u8 = items[i].draft_title;
                else if (items[i].excerpt && items[i].excerpt[0])    title_u8 = items[i].excerpt;
            } else {
                if (items[i].name && items[i].name[0]) title_u8 = items[i].name;
            }

            wchar_t *wt = utf8_to_wide(title_u8);
            MpMenuItem *it = popup_add(pv, MP_MENU_RECENT, (WORD)(IDM_RECENT_BASE + i),
                                       wt ? wt : L"Untitled", NULL);
            free(wt);
            if (it) {
                it->is_italic    = is_untitled;
                it->is_dirty_dot = items[i].dirty;
                format_recent_time_wide(items[i].updated_at, it->date_text,
                                        sizeof(it->date_text) / sizeof(it->date_text[0]));
            }
        }
        mp_recovery_list_free(items, count);
    }
    if (pv->item_count == 0) {
        MpMenuItem *empty = popup_add(pv, MP_MENU_NORMAL, 0, L"No recent files", NULL);
        if (empty) empty->disabled = true;
    }
}

static void popup_build_top_menu(MpWindow *w, int top_idx, MpPopupView *pv) {
    popup_reset(pv, w, false, 196);
    if (top_idx == 0) {
        /* File */
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_NEW,        L"New Markpad",        L"Ctrl+N");
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_NEW_WINDOW, L"New Markpad Window", L"Ctrl+Shift+N");
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_OPEN,       L"Open\x2026",         L"Ctrl+O");
        MpMenuItem *rec = popup_add(pv, MP_MENU_SUBMENU, 0, L"Recent Files & Drafts", NULL);
        if (rec) rec->submenu_id = MP_SUB_RECENTS;
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_SAVE,       L"Save",               L"Ctrl+S");
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_SAVE_AS,    L"Save As\x2026",      L"Ctrl+Shift+S");
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_CLOSE,      L"Close Window (keep draft)", L"Ctrl+W");
        popup_add(pv, MP_MENU_NORMAL, IDM_FILE_EXIT,       L"Exit",               NULL);
    } else if (top_idx == 1) {
        /* Edit */
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_UNDO,       L"Undo",               L"Ctrl+Z");
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_REDO,       L"Redo",               L"Ctrl+Y");
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_CUT,        L"Cut",                L"Ctrl+X");
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_COPY,       L"Copy",               L"Ctrl+C");
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_PASTE,      L"Paste",              L"Ctrl+V");
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_SELECT_ALL, L"Select All",         L"Ctrl+A");
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_FIND,       L"Find\x2026",         L"Ctrl+F");
        popup_add(pv, MP_MENU_NORMAL, IDM_EDIT_REPLACE,    L"Replace\x2026",      L"Ctrl+H");
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_CALC_SEND,    L"Send Selection to Calculator",  L"Alt+Shift+\x2192");
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_CALC_INSERT,  L"Insert Calculator Result",      L"Alt+Shift+\x2190");
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_EVAL_INLINE,  L"Evaluate Selection Inline",     L"Ctrl+Alt+Shift+\x2192");
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_SHEET_SEND,   L"Send Selection to Spreadsheet", L"Ctrl+Alt+\x2192");
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_SHEET_INSERT, L"Insert Spreadsheet Cell",       L"Ctrl+Alt+\x2190");
    } else if (top_idx == 2) {
        /* View */
        popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_TOGGLE_MODE, L"Formatted / Raw", L"Ctrl+Tab");
        MpMenuItem *wrap = popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_WORD_WRAP, L"Word Wrap", NULL);
        if (wrap) wrap->checked = w->editor ? mp_editor_word_wrap(w->editor) : true;
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_CALC_TOGGLE,
                  w->calc_open ? L"Hide Calculator" : L"Show Calculator",
                  w->calc_open ? L"Alt+Shift+\x2193" : L"Alt+Shift+\x2191");
        popup_add(pv, MP_MENU_NORMAL, IDM_TOOLS_SHEET_TOGGLE,
                  w->sheet_open ? L"Hide Spreadsheet" : L"Show Spreadsheet",
                  w->sheet_open ? L"Ctrl+Alt+\x2193" : L"Ctrl+Alt+\x2191");
        popup_add_sep(pv);
        MpMenuItem *app = popup_add(pv, MP_MENU_SUBMENU, 0, L"Appearance", NULL);
        if (app) app->submenu_id = MP_SUB_APPEARANCE;
        popup_add_sep(pv);
        popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_ZOOM_RESET, L"Reset Zoom (100%)", L"Ctrl+0");
        popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_ZOOM_IN,    L"Zoom In",           L"Ctrl+=");
        popup_add(pv, MP_MENU_NORMAL, IDM_VIEW_ZOOM_OUT,   L"Zoom Out",          L"Ctrl+-");
    } else {
        /* Help */
        popup_add(pv, MP_MENU_NORMAL, IDM_HELP_SHORTCUTS, L"Keyboard Shortcuts", L"F1");
        popup_add(pv, MP_MENU_NORMAL, IDM_HELP_ABOUT,     L"About Markpad",      NULL);
    }
}

static void popup_build_submenu(MpWindow *w, MpSubmenuId sub_id, MpPopupView *pv) {
    if (sub_id == MP_SUB_RECENTS) {
        popup_reset(pv, w, true, 260);
        popup_build_recents(w, pv);
    } else {
        popup_reset(pv, w, true, 160);
        popup_build_appearance(pv);
    }
}

static void popup_compute_geometry(MpPopupView *pv) {
    MpWindow *w = pv->owner;
    UINT dpi = w->dpi;
    int pad_y     = mp_os_scale(4, dpi);
    int row_h     = mp_os_scale(28, dpi);
    int sep_h     = mp_os_scale(9, dpi);
    int gutter_l  = mp_os_scale(26, dpi);
    int pad_r     = mp_os_scale(14, dpi);
    int col_gap   = mp_os_scale(24, dpi);
    int arrow_w   = mp_os_scale(14, dpi);

    int max_lbl   = 0;
    int max_right = 0;
    pv->has_submenu = false;

    HDC hdc = GetDC(w->hwnd);
    if (hdc) {
        HGDIOBJ orig_f = SelectObject(hdc, w->fonts.ui_bar);
        for (int i = 0; i < pv->item_count; i++) {
            const MpMenuItem *it = &pv->items[i];
            if (it->kind == MP_MENU_SEPARATOR) continue;
            if (it->kind == MP_MENU_SUBMENU) pv->has_submenu = true;

            SIZE sz_l = { 0, 0 };
            SelectObject(hdc, it->is_italic ? w->fonts.ui_bar_italic : w->fonts.ui_bar);
            GetTextExtentPoint32W(hdc, it->label, (int)wcslen(it->label), &sz_l);
            if (sz_l.cx > max_lbl) max_lbl = sz_l.cx;

            if (it->kind == MP_MENU_RECENT && it->date_text[0]) {
                SIZE sz_d = { 0, 0 };
                SelectObject(hdc, w->fonts.ui_tiny);
                GetTextExtentPoint32W(hdc, it->date_text, (int)wcslen(it->date_text), &sz_d);
                if (sz_d.cx > max_right) max_right = sz_d.cx;
            } else if (it->shortcut[0]) {
                SIZE sz_s = { 0, 0 };
                SelectObject(hdc, w->fonts.ui_small);
                GetTextExtentPoint32W(hdc, it->shortcut, (int)wcslen(it->shortcut), &sz_s);
                if (sz_s.cx > max_right) max_right = sz_s.cx;
            }
        }
        SelectObject(hdc, orig_f);
        ReleaseDC(w->hwnd, hdc);
    }

    int right_total = max_right;
    if (pv->has_submenu && arrow_w > right_total) right_total = arrow_w;
    pv->right_col_w = right_total;

    int total_w = gutter_l + max_lbl + (right_total > 0 ? (col_gap + right_total) : 0) + pad_r;
    int min_w = mp_os_scale(pv->min_w96 > 0 ? pv->min_w96 : 160, dpi);
    int max_w = mp_os_scale(440, dpi);
    if (total_w < min_w) total_w = min_w;
    if (total_w > max_w) total_w = max_w;

    int y = pad_y + 1;
    for (int i = 0; i < pv->item_count; i++) {
        int h = (pv->items[i].kind == MP_MENU_SEPARATOR) ? sep_h : row_h;
        SetRect(&pv->item_rects[i], 1, y, total_w - 1, y + h);
        y += h;
    }
    pv->width  = total_w;
    pv->height = y + pad_y + 1;
}

static int popup_hit_test(const MpPopupView *pv, POINT pt_client) {
    if (!pv) return -1;
    for (int i = 0; i < pv->item_count; i++) {
        if (PtInRect(&pv->item_rects[i], pt_client)) return i;
    }
    return -1;
}

static bool popup_item_selectable(const MpMenuItem *it) {
    return it && it->kind != MP_MENU_SEPARATOR && !it->disabled;
}

static int popup_next_selectable(const MpPopupView *pv, int start, int dir) {
    if (!pv || pv->item_count <= 0) return -1;
    int idx = start;
    for (int step = 0; step < pv->item_count; step++) {
        if (idx < 0) idx = (dir > 0) ? 0 : (pv->item_count - 1);
        else idx = (idx + dir + pv->item_count) % pv->item_count;
        if (popup_item_selectable(&pv->items[idx])) return idx;
    }
    return -1;
}

static void popup_paint(MpPopupView *pv) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(pv->hwnd, &ps);
    RECT rc;
    GetClientRect(pv->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(pv->hwnd, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    MpWindow *win = pv->owner;
    UINT dpi = win->dpi;
    int inset_x  = mp_os_scale(4, dpi);
    int gutter_l = mp_os_scale(26, dpi);
    int pad_r    = mp_os_scale(14, dpi);
    int min_gap  = mp_os_scale(20, dpi);
    int rad      = mp_os_scale(4, dpi);
    int stroke   = (dpi >= 136) ? 2 : 1;

    mp_fill_rect(mem, &rc, g_app.pal.panel);
    mp_draw_rect_border(mem, &rc, g_app.pal.line_strong);
    SetBkMode(mem, TRANSPARENT);

    COLORREF date_col = blend_color(g_app.pal.muted, g_app.pal.panel, 70);
    COLORREF dis_col  = blend_color(g_app.pal.muted, g_app.pal.panel, 55);

    for (int i = 0; i < pv->item_count; i++) {
        const MpMenuItem *it = &pv->items[i];
        const RECT *rr = &pv->item_rects[i];

        if (it->kind == MP_MENU_SEPARATOR) {
            int sy = (rr->top + rr->bottom) / 2;
            RECT sr = { mp_os_scale(10, dpi), sy, w - mp_os_scale(10, dpi), sy + 1 };
            mp_fill_rect(mem, &sr, g_app.pal.line);
            continue;
        }

        bool active = (!it->disabled) && (i == pv->hover_idx || i == pv->open_sub_idx);
        if (active) {
            RECT pill = { rr->left + inset_x, rr->top + 1, rr->right - inset_x, rr->bottom - 1 };
            mp_draw_round_rect(mem, &pill, rad, g_app.pal.hover, g_app.pal.hover);
        }

        /* Left gutter: checkmark, radio bullet, or subtle dirty draft dot */
        int gx = rr->left + mp_os_scale(14, dpi);
        int gy = (rr->top + rr->bottom) / 2;
        if (it->checked && !it->is_radio) {
            HPEN cpen = CreatePen(PS_SOLID, stroke, g_app.pal.accent);
            HGDIOBJ op = SelectObject(mem, cpen);
            int d = mp_os_scale(3, dpi);
            POINT chk[3] = {
                { gx - d,             gy },
                { gx - d / 3,         gy + d },
                { gx + d + d / 2,     gy - d }
            };
            Polyline(mem, chk, 3);
            SelectObject(mem, op);
            DeleteObject(cpen);
        } else if ((it->checked && it->is_radio) || it->is_dirty_dot) {
            int dr = mp_os_scale(3, dpi);
            if (dr < 2) dr = 2;
            HBRUSH dbr = CreateSolidBrush(g_app.pal.accent);
            HPEN dpen  = CreatePen(PS_SOLID, 1, g_app.pal.accent);
            HGDIOBJ ob = SelectObject(mem, dbr);
            HGDIOBJ op = SelectObject(mem, dpen);
            Ellipse(mem, gx - dr, gy - dr, gx + dr + 1, gy + dr + 1);
            SelectObject(mem, op);
            SelectObject(mem, ob);
            DeleteObject(dpen);
            DeleteObject(dbr);
        }

        /* Right column (submenu triangle, recent date, or keyboard shortcut) */
        int lbl_right = rr->right - pad_r;
        if (it->kind == MP_MENU_SUBMENU) {
            int ax = rr->right - mp_os_scale(13, dpi);
            int ay = (rr->top + rr->bottom) / 2;
            int ad = mp_os_scale(3, dpi);
            if (ad < 3) ad = 3;
            COLORREF acol = active ? g_app.pal.text : g_app.pal.muted;
            HBRUSH abr = CreateSolidBrush(acol);
            HPEN apen  = CreatePen(PS_SOLID, 1, acol);
            HGDIOBJ ob = SelectObject(mem, abr);
            HGDIOBJ op = SelectObject(mem, apen);
            POINT tri[3] = {
                { ax - ad / 2, ay - ad },
                { ax + ad,     ay      },
                { ax - ad / 2, ay + ad }
            };
            Polygon(mem, tri, 3);
            SelectObject(mem, op);
            SelectObject(mem, ob);
            DeleteObject(apen);
            DeleteObject(abr);
            lbl_right = ax - ad - min_gap;
        } else if (it->kind == MP_MENU_RECENT && it->date_text[0]) {
            HGDIOBJ of = SelectObject(mem, win->fonts.ui_tiny);
            SIZE szd = { 0, 0 };
            GetTextExtentPoint32W(mem, it->date_text, (int)wcslen(it->date_text), &szd);
            int dx_l = rr->right - pad_r - szd.cx - 2;
            SetTextColor(mem, date_col);
            RECT dr = { dx_l, rr->top, rr->right - pad_r, rr->bottom };
            DrawTextW(mem, it->date_text, -1, &dr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, of);
            lbl_right = dx_l - min_gap;
        } else if (it->shortcut[0]) {
            HGDIOBJ of = SelectObject(mem, win->fonts.ui_small);
            SIZE szs = { 0, 0 };
            GetTextExtentPoint32W(mem, it->shortcut, (int)wcslen(it->shortcut), &szs);
            int sx_l = rr->right - pad_r - szs.cx - 2;
            SetTextColor(mem, it->disabled ? dis_col : g_app.pal.muted);
            RECT sr = { sx_l, rr->top, rr->right - pad_r, rr->bottom };
            DrawTextW(mem, it->shortcut, -1, &sr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, of);
            lbl_right = sx_l - min_gap;
        }

        /* Label text */
        int lbl_left = rr->left + gutter_l;
        if (lbl_right < lbl_left + mp_os_scale(24, dpi)) lbl_right = lbl_left + mp_os_scale(24, dpi);
        HGDIOBJ of = SelectObject(mem, it->is_italic ? win->fonts.ui_bar_italic : win->fonts.ui_bar);
        SetTextColor(mem, it->disabled ? dis_col : g_app.pal.text);
        RECT lr = { lbl_left, rr->top, lbl_right, rr->bottom };
        DrawTextW(mem, it->label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(mem, of);
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(pv->hwnd, &ps);
}

static LRESULT CALLBACK popup_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpPopupView *pv = (MpPopupView *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_NCCREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return TRUE;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (pv) popup_paint(pv);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_NCDESTROY:
            if (pv) {
                pv->hwnd = NULL;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void popup_destroy_window(MpPopupView *pv) {
    if (pv && pv->hwnd) {
        HWND h = pv->hwnd;
        pv->hwnd = NULL;
        if (IsWindow(h)) DestroyWindow(h);
    }
}

static bool popup_create_window(MpPopupView *pv, int x, int y, int anchor_top, int anchor_bottom,
                                bool align_above, const RECT *parent_rc) {
    popup_compute_geometry(pv);
    POINT ref_pt = { x, y };
    HMONITOR mon = MonitorFromPoint(ref_pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (GetMonitorInfoW(mon, &mi)) work = mi.rcWork;

    int px = x;
    int py = y;
    if (parent_rc) {
        /* Child submenu: prefer right of parent, flip left if off-screen */
        int overlap = mp_os_scale(2, pv->owner->dpi);
        px = parent_rc->right - overlap;
        if (px + pv->width > work.right) {
            px = parent_rc->left - pv->width + overlap;
        }
    } else if (align_above) {
        py = anchor_top - pv->height;
        if (py < work.top) py = anchor_bottom;
    } else {
        if (py + pv->height > work.bottom && anchor_top - pv->height >= work.top) {
            py = anchor_top - pv->height;
        }
    }

    if (px + pv->width > work.right)  px = work.right - pv->width;
    if (px < work.left)               px = work.left;
    if (py + pv->height > work.bottom) py = work.bottom - pv->height;
    if (py < work.top)                py = work.top;

    pv->hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        MP_POPUP_CLASS, L"",
        WS_POPUP | WS_CLIPSIBLINGS,
        px, py, pv->width, pv->height,
        pv->owner->hwnd, NULL, g_app.hinst, pv);
    if (!pv->hwnd) return false;
    ShowWindow(pv->hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(pv->hwnd);
    return true;
}

static int mb_hit_test(const MpWindow *w, POINT pt);

static void popup_open_child_sub(MpWindow *w, MpPopupView *root, MpPopupView *sub, int row_idx, bool select_first) {
    if (!root || !sub || row_idx < 0 || row_idx >= root->item_count) return;
    const MpMenuItem *it = &root->items[row_idx];
    if (it->kind != MP_MENU_SUBMENU) return;
    if (root->open_sub_idx == row_idx && sub->hwnd) {
        if (select_first && sub->hover_idx < 0) {
            sub->hover_idx = popup_next_selectable(sub, -1, 1);
            InvalidateRect(sub->hwnd, NULL, FALSE);
        }
        return;
    }

    popup_destroy_window(sub);
    popup_build_submenu(w, it->submenu_id, sub);
    if (select_first) {
        sub->hover_idx = popup_next_selectable(sub, -1, 1);
    }

    RECT rrc;
    GetWindowRect(root->hwnd, &rrc);
    int pad_y = mp_os_scale(4, w->dpi);
    int sy = rrc.top + root->item_rects[row_idx].top - pad_y;
    if (popup_create_window(sub, rrc.right, sy, sy, sy, false, &rrc)) {
        root->open_sub_idx = row_idx;
        InvalidateRect(root->hwnd, NULL, FALSE);
    }
}

static void popup_close_child_sub(MpPopupView *root, MpPopupView *sub) {
    if (sub && sub->hwnd) {
        popup_destroy_window(sub);
    }
    if (root && root->open_sub_idx != -1) {
        root->open_sub_idx = -1;
        if (root->hwnd) InvalidateRect(root->hwnd, NULL, FALSE);
    }
}

static void mp_popup_track_internal(MpWindow *w, MpPopupView *root,
                                    int x, int y, int anchor_top, int anchor_bottom,
                                    bool align_above, bool from_menubar, int top_idx,
                                    bool select_first) {
    if (!w || !w->hwnd || w->menu_active) return;
    HWND self_hwnd = w->hwnd;
    w->menu_active = true;

    MpPopupView sub;
    memset(&sub, 0, sizeof(sub));

    if (from_menubar) {
        w->mb_open_idx = top_idx;
        if (w->hwnd_menubar) InvalidateRect(w->hwnd_menubar, NULL, FALSE);
    }
    if (select_first) {
        root->hover_idx = popup_next_selectable(root, -1, 1);
    }

    if (!popup_create_window(root, x, y, anchor_top, anchor_bottom, align_above, NULL)) {
        if (IsWindow(self_hwnd)) {
            w->mb_open_idx = -1;
            w->menu_active = false;
            if (w->hwnd_menubar) InvalidateRect(w->hwnd_menubar, NULL, FALSE);
        }
        return;
    }

    WORD chosen_cmd = 0;
    bool done = false;
    bool sub_kbd_focus = false;
    bool allow_release_select = (GetKeyState(VK_LBUTTON) < 0);

    MSG msg;
    while (!done && IsWindow(self_hwnd) && !g_app.quitting) {
        BOOL gm = GetMessageW(&msg, NULL, 0, 0);
        if (gm == 0) {
            PostQuitMessage((int)msg.wParam);
            break;
        }
        if (gm < 0) break;

        if (GetActiveWindow() != self_hwnd) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            break;
        }

        if (msg.message == WM_CANCELMODE ||
            (msg.message == WM_ACTIVATEAPP && msg.wParam == FALSE) ||
            (msg.message == WM_ACTIVATE && msg.hwnd == self_hwnd && LOWORD(msg.wParam) == WA_INACTIVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            break;
        }

        if (msg.message == WM_MOUSEMOVE) {
            POINT pt_scr;
            GetCursorPos(&pt_scr);
            RECT r_sub = { 0, 0, 0, 0 }, r_root = { 0, 0, 0, 0 }, r_mb = { 0, 0, 0, 0 };
            if (sub.hwnd) GetWindowRect(sub.hwnd, &r_sub);
            if (root->hwnd) GetWindowRect(root->hwnd, &r_root);
            if (from_menubar && w->hwnd_menubar) GetWindowRect(w->hwnd_menubar, &r_mb);

            if (sub.hwnd && PtInRect(&r_sub, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(sub.hwnd, &pt_c);
                int hit = popup_hit_test(&sub, pt_c);
                sub_kbd_focus = true;
                if (hit != sub.hover_idx) {
                    sub.hover_idx = hit;
                    InvalidateRect(sub.hwnd, NULL, FALSE);
                }
                continue;
            }
            if (root->hwnd && PtInRect(&r_root, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(root->hwnd, &pt_c);
                int hit = popup_hit_test(root, pt_c);
                sub_kbd_focus = false;
                if (hit != root->hover_idx) {
                    root->hover_idx = hit;
                    InvalidateRect(root->hwnd, NULL, FALSE);
                }
                if (hit >= 0 && root->items[hit].kind == MP_MENU_SUBMENU) {
                    popup_open_child_sub(w, root, &sub, hit, false);
                } else if (hit >= 0 && root->open_sub_idx != -1) {
                    popup_close_child_sub(root, &sub);
                }
                continue;
            }
            if (from_menubar && w->hwnd_menubar && PtInRect(&r_mb, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(w->hwnd_menubar, &pt_c);
                int mb_idx = mb_hit_test(w, pt_c);
                if (mb_idx >= 0 && mb_idx != w->mb_open_idx) {
                    popup_close_child_sub(root, &sub);
                    popup_destroy_window(root);
                    sub_kbd_focus = false;
                    w->mb_open_idx = mb_idx;
                    InvalidateRect(w->hwnd_menubar, NULL, FALSE);
                    popup_build_top_menu(w, mb_idx, root);
                    POINT anchor = { w->mb_rects[mb_idx].left, w->mb_rects[mb_idx].bottom };
                    ClientToScreen(w->hwnd_menubar, &anchor);
                    if (!popup_create_window(root, anchor.x, anchor.y, anchor.y, anchor.y, false, NULL)) {
                        done = true;
                    }
                }
                continue;
            }
            /* Outside popups: clear non-submenu hover cleanly */
            if (sub.hwnd && sub.hover_idx != -1) {
                sub.hover_idx = -1;
                InvalidateRect(sub.hwnd, NULL, FALSE);
            }
            if (root->hwnd && root->hover_idx != -1 && root->hover_idx != root->open_sub_idx) {
                root->hover_idx = -1;
                InvalidateRect(root->hwnd, NULL, FALSE);
            }
            continue;
        }

        if (msg.message == WM_LBUTTONDOWN) {
            POINT pt_scr;
            GetCursorPos(&pt_scr);
            RECT r_sub = { 0, 0, 0, 0 }, r_root = { 0, 0, 0, 0 }, r_mb = { 0, 0, 0, 0 };
            if (sub.hwnd) GetWindowRect(sub.hwnd, &r_sub);
            if (root->hwnd) GetWindowRect(root->hwnd, &r_root);
            if (from_menubar && w->hwnd_menubar) GetWindowRect(w->hwnd_menubar, &r_mb);

            if (sub.hwnd && PtInRect(&r_sub, pt_scr)) {
                allow_release_select = true;
                continue;
            }
            if (root->hwnd && PtInRect(&r_root, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(root->hwnd, &pt_c);
                int hit = popup_hit_test(root, pt_c);
                if (hit >= 0 && root->items[hit].kind == MP_MENU_SUBMENU) {
                    popup_open_child_sub(w, root, &sub, hit, false);
                    allow_release_select = false;
                } else {
                    allow_release_select = true;
                }
                continue;
            }
            if (from_menubar && w->hwnd_menubar && PtInRect(&r_mb, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(w->hwnd_menubar, &pt_c);
                int mb_idx = mb_hit_test(w, pt_c);
                if (mb_idx == w->mb_open_idx) {
                    done = true;
                } else if (mb_idx >= 0) {
                    popup_close_child_sub(root, &sub);
                    popup_destroy_window(root);
                    sub_kbd_focus = false;
                    w->mb_open_idx = mb_idx;
                    InvalidateRect(w->hwnd_menubar, NULL, FALSE);
                    popup_build_top_menu(w, mb_idx, root);
                    POINT anchor = { w->mb_rects[mb_idx].left, w->mb_rects[mb_idx].bottom };
                    ClientToScreen(w->hwnd_menubar, &anchor);
                    if (!popup_create_window(root, anchor.x, anchor.y, anchor.y, anchor.y, false, NULL)) {
                        done = true;
                    }
                    allow_release_select = true;
                } else {
                    done = true;
                }
                continue;
            }
            done = true;
            continue;
        }

        if (msg.message == WM_LBUTTONUP) {
            if (!allow_release_select) continue;
            allow_release_select = false;
            POINT pt_scr;
            GetCursorPos(&pt_scr);
            RECT r_sub = { 0, 0, 0, 0 }, r_root = { 0, 0, 0, 0 };
            if (sub.hwnd) GetWindowRect(sub.hwnd, &r_sub);
            if (root->hwnd) GetWindowRect(root->hwnd, &r_root);

            if (sub.hwnd && PtInRect(&r_sub, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(sub.hwnd, &pt_c);
                int hit = popup_hit_test(&sub, pt_c);
                if (hit >= 0 && popup_item_selectable(&sub.items[hit]) && sub.items[hit].cmd_id) {
                    chosen_cmd = sub.items[hit].cmd_id;
                    done = true;
                }
                continue;
            }
            if (root->hwnd && PtInRect(&r_root, pt_scr)) {
                POINT pt_c = pt_scr;
                ScreenToClient(root->hwnd, &pt_c);
                int hit = popup_hit_test(root, pt_c);
                if (hit >= 0 && popup_item_selectable(&root->items[hit])) {
                    if (root->items[hit].kind == MP_MENU_SUBMENU) {
                        popup_open_child_sub(w, root, &sub, hit, false);
                    } else if (root->items[hit].cmd_id) {
                        chosen_cmd = root->items[hit].cmd_id;
                        done = true;
                    }
                }
                continue;
            }
            continue;
        }

        if (msg.message == WM_RBUTTONDOWN || msg.message == WM_MBUTTONDOWN) {
            done = true;
            continue;
        }
        if (msg.message == WM_NCLBUTTONDOWN || msg.message == WM_NCRBUTTONDOWN) {
            done = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        if (msg.message == WM_MOUSEWHEEL) {
            continue;
        }

        if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
            WPARAM vk = msg.wParam;
            MpPopupView *active_pv = (sub.hwnd && sub_kbd_focus) ? &sub : root;
            if (vk == VK_ESCAPE) {
                if (sub.hwnd) {
                    popup_close_child_sub(root, &sub);
                    sub_kbd_focus = false;
                } else {
                    done = true;
                }
                continue;
            }
            if (vk == VK_MENU || vk == VK_F10) {
                done = true;
                continue;
            }
            if (vk == VK_DOWN || vk == VK_UP) {
                int dir = (vk == VK_DOWN) ? 1 : -1;
                int nxt = popup_next_selectable(active_pv, active_pv->hover_idx, dir);
                if (nxt >= 0) {
                    active_pv->hover_idx = nxt;
                    InvalidateRect(active_pv->hwnd, NULL, FALSE);
                }
                continue;
            }
            if (vk == VK_RIGHT) {
                if (active_pv == root && root->hover_idx >= 0 &&
                    root->items[root->hover_idx].kind == MP_MENU_SUBMENU) {
                    popup_open_child_sub(w, root, &sub, root->hover_idx, true);
                    sub_kbd_focus = true;
                } else if (from_menubar) {
                    int next_top = (w->mb_open_idx + 1) % MP_MENUBAR_COUNT;
                    popup_close_child_sub(root, &sub);
                    popup_destroy_window(root);
                    sub_kbd_focus = false;
                    w->mb_open_idx = next_top;
                    InvalidateRect(w->hwnd_menubar, NULL, FALSE);
                    popup_build_top_menu(w, next_top, root);
                    root->hover_idx = popup_next_selectable(root, -1, 1);
                    POINT anchor = { w->mb_rects[next_top].left, w->mb_rects[next_top].bottom };
                    ClientToScreen(w->hwnd_menubar, &anchor);
                    if (!popup_create_window(root, anchor.x, anchor.y, anchor.y, anchor.y, false, NULL)) {
                        done = true;
                    }
                }
                continue;
            }
            if (vk == VK_LEFT) {
                if (sub.hwnd) {
                    popup_close_child_sub(root, &sub);
                    sub_kbd_focus = false;
                } else if (from_menubar) {
                    int prev_top = (w->mb_open_idx + MP_MENUBAR_COUNT - 1) % MP_MENUBAR_COUNT;
                    popup_destroy_window(root);
                    w->mb_open_idx = prev_top;
                    InvalidateRect(w->hwnd_menubar, NULL, FALSE);
                    popup_build_top_menu(w, prev_top, root);
                    root->hover_idx = popup_next_selectable(root, -1, 1);
                    POINT anchor = { w->mb_rects[prev_top].left, w->mb_rects[prev_top].bottom };
                    ClientToScreen(w->hwnd_menubar, &anchor);
                    if (!popup_create_window(root, anchor.x, anchor.y, anchor.y, anchor.y, false, NULL)) {
                        done = true;
                    }
                }
                continue;
            }
            if (vk == VK_RETURN || vk == VK_SPACE) {
                if (active_pv->hover_idx >= 0 && popup_item_selectable(&active_pv->items[active_pv->hover_idx])) {
                    const MpMenuItem *it = &active_pv->items[active_pv->hover_idx];
                    if (it->kind == MP_MENU_SUBMENU) {
                        popup_open_child_sub(w, root, &sub, active_pv->hover_idx, true);
                        sub_kbd_focus = true;
                    } else if (it->cmd_id) {
                        chosen_cmd = it->cmd_id;
                        done = true;
                    }
                }
                continue;
            }
            continue;
        }
        if (msg.message == WM_CHAR || msg.message == WM_SYSCHAR || msg.message == WM_DEADCHAR) {
            continue;
        }

        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    popup_destroy_window(&sub);
    popup_destroy_window(root);
    if (IsWindow(self_hwnd)) {
        w->mb_open_idx = -1;
        w->mb_hover = -1;
        w->menu_active = false;
        if (w->hwnd_menubar) {
            InvalidateRect(w->hwnd_menubar, NULL, FALSE);
        }
        if (chosen_cmd != 0 && !g_app.quitting) {
            mp_window_handle_command(w, chosen_cmd);
        }
    }
}

static void mb_compute_layout(MpWindow *w, int height);

static void mp_window_open_menubar_menu(MpWindow *w, int top_idx, bool from_keyboard) {
    if (!w || !w->hwnd_menubar || top_idx < 0 || top_idx >= MP_MENUBAR_COUNT || w->menu_active) return;
    if (IsRectEmpty(&w->mb_rects[top_idx])) {
        RECT mrc;
        GetClientRect(w->hwnd_menubar, &mrc);
        mb_compute_layout(w, mrc.bottom - mrc.top > 0 ? (mrc.bottom - mrc.top) : mp_os_scale(24, w->dpi));
    }
    MpPopupView root;
    popup_build_top_menu(w, top_idx, &root);
    POINT pt = { w->mb_rects[top_idx].left, w->mb_rects[top_idx].bottom };
    ClientToScreen(w->hwnd_menubar, &pt);
    mp_popup_track_internal(w, &root, pt.x, pt.y, pt.y, pt.y, false, true, top_idx, from_keyboard);
}

static void mp_window_open_block_popup(MpWindow *w) {
    if (!w || !w->hwnd_toolbar || w->menu_active) return;
    MpPopupView root;
    popup_reset(&root, w, false, 146);
    MpMenuItem *it;
    it = popup_add(&root, MP_MENU_NORMAL, IDM_FMT_PARAGRAPH, L"Paragraph", NULL);
    if (it) it->checked = (w->status.active_heading == 0);
    it = popup_add(&root, MP_MENU_NORMAL, IDM_FMT_H1, L"Heading 1", NULL);
    if (it) it->checked = (w->status.active_heading == 1);
    it = popup_add(&root, MP_MENU_NORMAL, IDM_FMT_H2, L"Heading 2", NULL);
    if (it) it->checked = (w->status.active_heading == 2);
    it = popup_add(&root, MP_MENU_NORMAL, IDM_FMT_H3, L"Heading 3", NULL);
    if (it) it->checked = (w->status.active_heading == 3);

    POINT pt = { w->tb_rects[TB_ITEM_BLOCK].left, w->tb_rects[TB_ITEM_BLOCK].bottom };
    POINT pt_top = { w->tb_rects[TB_ITEM_BLOCK].left, w->tb_rects[TB_ITEM_BLOCK].top };
    ClientToScreen(w->hwnd_toolbar, &pt);
    ClientToScreen(w->hwnd_toolbar, &pt_top);
    mp_popup_track_internal(w, &root, pt.x, pt.y, pt_top.y, pt.y, false, false, -1, false);
}

static void mp_window_open_theme_popup(MpWindow *w) {
    if (!w || !w->hwnd_status || w->menu_active) return;
    MpPopupView root;
    popup_reset(&root, w, false, 162);
    popup_build_appearance(&root);

    POINT pt_top = { w->sb_rc_theme.left, w->sb_rc_theme.top };
    POINT pt_bot = { w->sb_rc_theme.left, w->sb_rc_theme.bottom };
    ClientToScreen(w->hwnd_status, &pt_top);
    ClientToScreen(w->hwnd_status, &pt_bot);
    mp_popup_track_internal(w, &root, pt_top.x, pt_top.y, pt_top.y, pt_bot.y, true, false, -1, false);
}

/* Custom Dark/Light Client-Area Menu Bar (MP_MENUBAR_CLASS) */
static const wchar_t *const MB_LABELS[MP_MENUBAR_COUNT] = {
    L"File", L"Edit", L"View", L"Help"
};

static void mb_compute_layout(MpWindow *w, int height) {
    UINT dpi = w->dpi;
    int x = mp_os_scale(4, dpi);
    int pad_x = mp_os_scale(9, dpi);
    int inset_y = mp_os_scale(2, dpi);
    int item_h = height - 1 - inset_y * 2;
    if (item_h < 10) item_h = height - 1;

    HDC hdc = w->hwnd_menubar ? GetDC(w->hwnd_menubar) : NULL;
    HGDIOBJ old_f = hdc ? SelectObject(hdc, w->fonts.ui_bar) : NULL;

    for (int i = 0; i < MP_MENUBAR_COUNT; i++) {
        SIZE sz = { mp_os_scale(28, dpi), 0 };
        if (hdc) {
            GetTextExtentPoint32W(hdc, MB_LABELS[i], (int)wcslen(MB_LABELS[i]), &sz);
        }
        int iw = sz.cx + pad_x * 2;
        SetRect(&w->mb_rects[i], x, inset_y, x + iw, inset_y + item_h);
        x += iw + mp_os_scale(2, dpi);
    }

    if (hdc) {
        SelectObject(hdc, old_f);
        ReleaseDC(w->hwnd_menubar, hdc);
    }
}

static int mb_hit_test(const MpWindow *w, POINT pt) {
    if (!w) return -1;
    for (int i = 0; i < MP_MENUBAR_COUNT; i++) {
        if (PtInRect(&w->mb_rects[i], pt)) return i;
    }
    return -1;
}

static void mb_paint(MpWindow *w) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(w->hwnd_menubar, &ps);
    RECT rc;
    GetClientRect(w->hwnd_menubar, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        EndPaint(w->hwnd_menubar, &ps);
        return;
    }

    mb_compute_layout(w, height);

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    COLORREF bg_col = g_app.pal.is_dark ? RGB(0x1F, 0x1F, 0x1F) : RGB(0xFF, 0xFF, 0xFF);
    mp_fill_rect(mem, &rc, bg_col);
    RECT bot = { 0, height - 1, width, height };
    mp_fill_rect(mem, &bot, g_app.pal.line);

    UINT dpi = w->dpi;
    int rad = mp_os_scale(4, dpi);
    SetBkMode(mem, TRANSPARENT);
    HGDIOBJ of = SelectObject(mem, w->fonts.ui_bar);

    for (int i = 0; i < MP_MENUBAR_COUNT; i++) {
        const RECT *ir = &w->mb_rects[i];
        bool open  = (w->mb_open_idx == i);
        bool hover = (w->mb_hover == i);
        if (open || hover) {
            mp_draw_round_rect(mem, ir, rad, g_app.pal.hover, g_app.pal.hover);
        }
        SetTextColor(mem, g_app.pal.text);
        RECT tr = *ir;
        DrawTextW(mem, MB_LABELS[i], -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    SelectObject(mem, of);
    BitBlt(hdc, 0, 0, width, height, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w->hwnd_menubar, &ps);
}

static LRESULT CALLBACK menubar_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MpWindow *w = (MpWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_CREATE: {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return 0;
        }
        case WM_SIZE:
            if (w) {
                RECT mrc;
                GetClientRect(hwnd, &mrc);
                if (mrc.bottom - mrc.top > 0) mb_compute_layout(w, mrc.bottom - mrc.top);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (w) mb_paint(w);
            return 0;
        case WM_MOUSEMOVE: {
            if (!w) break;
            if (!w->mb_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->mb_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = mb_hit_test(w, pt);
            if (hit != w->mb_hover) {
                w->mb_hover = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                w->mb_tracking = false;
                if (w->mb_hover != -1) {
                    w->mb_hover = -1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            if (!w) break;
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = mb_hit_test(w, pt);
            if (hit >= 0) {
                mp_window_open_menubar_menu(w, hit, false);
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (w && LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
                return TRUE;
            }
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ============================================================================
 * Custom-Drawn Top Formatting Toolbar (1:1 Vector Icons + Sticky Mode Toggle)
 * ============================================================================ */

typedef struct {
    int ox, oy, sz;
} MpIconBox;

static int mp_ib_x(const MpIconBox *b, double vx) {
    return b->ox + (int)((vx * b->sz) / 24.0 + 0.5);
}

static int mp_ib_y(const MpIconBox *b, double vy) {
    return b->oy + (int)((vy * b->sz) / 24.0 + 0.5);
}

static int mp_icon_stroke(UINT dpi) {
    int s = (dpi >= 136) ? (int)((16 * dpi + 480) / 960) : 1;
    return s < 1 ? 1 : s;
}

static int tb_measure_mode_width(const MpWindow *w, bool show_hint, bool compact) {
    UINT dpi = w->dpi;
    int base = mp_os_scale(show_hint ? 136 : (compact ? 86 : 94), dpi);
    if (!w->hwnd_toolbar) return base;
    HDC hdc = GetDC(w->hwnd_toolbar);
    if (!hdc) return base;

    bool is_raw = (w->editor && mp_editor_mode(w->editor) == MP_MODE_RAW);
    const wchar_t *icon = is_raw ? L"</>" : L"\x00B6";
    const wchar_t *lbl  = is_raw ? L"Raw" : L"Formatted";

    SIZE s_icon = { 0, 0 }, s_lbl = { 0, 0 }, s_key = { 0, 0 };
    HGDIOBJ of = SelectObject(hdc, is_raw ? w->fonts.ui_bar_bold : w->fonts.ui_bold);
    GetTextExtentPoint32W(hdc, icon, (int)wcslen(icon), &s_icon);
    SelectObject(hdc, w->fonts.ui_bar);
    GetTextExtentPoint32W(hdc, lbl, (int)wcslen(lbl), &s_lbl);
    if (show_hint) {
        SelectObject(hdc, w->fonts.ui_tiny);
        GetTextExtentPoint32W(hdc, L"Ctrl+Tab", 8, &s_key);
    }
    SelectObject(hdc, of);
    ReleaseDC(w->hwnd_toolbar, hdc);

    int pad_x = mp_os_scale(compact ? 7 : 9, dpi);
    int gap = mp_os_scale(7, dpi);
    int total = pad_x * 2 + s_icon.cx + gap + s_lbl.cx;
    if (show_hint) {
        total += mp_os_scale(8, dpi) + 1 + mp_os_scale(8, dpi) + s_key.cx;
    }
    return total > base ? total : base;
}

static void tb_compute_layout(MpWindow *w, int width, int height) {
    UINT dpi = w->dpi;
    bool compact   = (width <= mp_os_scale(680, dpi));
    bool medium    = !compact && (width <= mp_os_scale(800, dpi));
    bool show_hint = (width >= mp_os_scale(800, dpi));

    int pad_x      = mp_os_scale(compact ? 6 : (medium ? 5 : 10), dpi);
    int btn_h      = mp_os_scale(compact ? 28 : 30, dpi);
    int y          = (height - btn_h) / 2;
    int gap        = mp_os_scale(compact ? 0 : (medium ? 1 : 3), dpi);
    int div_margin = mp_os_scale(compact ? 1 : (medium ? 2 : 4), dpi);
    int sep_gap    = div_margin * 2 + 1 + gap;

    for (int i = 0; i < TB_ITEM_COUNT; i++) {
        SetRectEmpty(&w->tb_rects[i]);
        w->tb_visible[i] = false;
    }

    /* Sticky right-aligned Mode Toggle (#mode-toggle): ALWAYS visible, NEVER clips! */
    int pill_w = tb_measure_mode_width(w, show_hint, compact);
    if (pill_w > width - pad_x * 2) pill_w = width - pad_x * 2;
    if (pill_w < mp_os_scale(60, dpi)) pill_w = mp_os_scale(60, dpi);
    int pill_left = width - pad_x - pill_w;
    SetRect(&w->tb_rects[TB_ITEM_MODE], pill_left, y, width - pad_x, y + btn_h);
    w->tb_visible[TB_ITEM_MODE] = true;

    int limit_x = pill_left - mp_os_scale(compact ? 6 : 10, dpi);
    int x = pad_x;

    int block_w = mp_os_scale(compact ? 82 : (medium ? 99 : 120), dpi);
    int std_w   = mp_os_scale(compact ? 24 : (medium ? 27 : 30), dpi);
    int html_w  = mp_os_scale(compact ? 32 : (medium ? 34 : 36), dpi);

    static const struct { ToolbarItem id; bool sep_after; } ITEMS[] = {
        { TB_ITEM_BLOCK,     true  },
        { TB_ITEM_BOLD,      false },
        { TB_ITEM_ITALIC,    false },
        { TB_ITEM_UNDERLINE, false },
        { TB_ITEM_STRIKE,    true  },
        { TB_ITEM_BULLET,    false },
        { TB_ITEM_ORDERED,   false },
        { TB_ITEM_TASK,      false },
        { TB_ITEM_QUOTE,     true  },
        { TB_ITEM_UNLINK,    false },
        { TB_ITEM_LINK,      false },
        { TB_ITEM_CODE,      false },
        { TB_ITEM_CODEBLOCK, false },
        { TB_ITEM_HTML,      false },
        { TB_ITEM_TABLE,     false },
        { TB_ITEM_HR,        false },
    };

    for (size_t i = 0; i < sizeof(ITEMS) / sizeof(ITEMS[0]); i++) {
        int bw = std_w;
        if (ITEMS[i].id == TB_ITEM_BLOCK) bw = block_w;
        else if (ITEMS[i].id == TB_ITEM_HTML) bw = html_w;
        if (x + bw > limit_x) break;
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

static const wchar_t *tb_block_label(const MpWindow *w) {
    if (w->status.active_heading == 1) return L"Heading 1";
    if (w->status.active_heading == 2) return L"Heading 2";
    if (w->status.active_heading == 3) return L"Heading 3";
    return L"Paragraph";
}

static void tb_draw_vector_icon(HDC hdc, const RECT *r, int id, COLORREF color,
                                bool disabled, bool compact, UINT dpi) {
    int sz = mp_os_scale(compact ? 15 : 18, dpi);
    MpIconBox ib;
    ib.sz = sz;
    ib.ox = (r->left + r->right - sz) / 2;
    ib.oy = (r->top + r->bottom - sz) / 2;

    int stroke = mp_icon_stroke(dpi);
    HPEN pen = CreatePen(PS_SOLID, stroke, color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    HGDIOBJ old_br  = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    if (id == TB_ITEM_BULLET) {
        HBRUSH dot_br = CreateSolidBrush(color);
        HGDIOBJ prev_b = SelectObject(hdc, dot_br);
        int dr = (int)((1.5 * sz) / 24.0 + 0.5);
        if (dr < 1) dr = 1;
        int cx = mp_ib_x(&ib, 5.0);
        int y1 = mp_ib_y(&ib, 8.0);
        int y2 = mp_ib_y(&ib, 16.0);
        Ellipse(hdc, cx - dr, y1 - dr, cx + dr + 1, y1 + dr + 1);
        Ellipse(hdc, cx - dr, y2 - dr, cx + dr + 1, y2 + dr + 1);
        SelectObject(hdc, prev_b);
        DeleteObject(dot_br);

        MoveToEx(hdc, mp_ib_x(&ib, 10.0), y1, NULL);
        LineTo(hdc, mp_ib_x(&ib, 21.0) + 1, y1);
        MoveToEx(hdc, mp_ib_x(&ib, 10.0), y2, NULL);
        LineTo(hdc, mp_ib_x(&ib, 21.0) + 1, y2);
    } else if (id == TB_ITEM_ORDERED) {
        /* Mini "1" + top horizontal line */
        POINT p1[3] = {
            { mp_ib_x(&ib, 4.2), mp_ib_y(&ib, 6.2) },
            { mp_ib_x(&ib, 6.0), mp_ib_y(&ib, 4.8) },
            { mp_ib_x(&ib, 6.0), mp_ib_y(&ib, 11.2) }
        };
        Polyline(hdc, p1, 3);
        MoveToEx(hdc, mp_ib_x(&ib, 4.2), mp_ib_y(&ib, 11.0), NULL);
        LineTo(hdc, mp_ib_x(&ib, 7.8) + 1, mp_ib_y(&ib, 11.0));
        MoveToEx(hdc, mp_ib_x(&ib, 11.5), mp_ib_y(&ib, 8.0), NULL);
        LineTo(hdc, mp_ib_x(&ib, 21.0) + 1, mp_ib_y(&ib, 8.0));

        /* Mini "2" + bottom horizontal line */
        POINT p2[7] = {
            { mp_ib_x(&ib, 4.2), mp_ib_y(&ib, 15.5) },
            { mp_ib_x(&ib, 5.2), mp_ib_y(&ib, 14.3) },
            { mp_ib_x(&ib, 7.0), mp_ib_y(&ib, 14.3) },
            { mp_ib_x(&ib, 8.0), mp_ib_y(&ib, 15.3) },
            { mp_ib_x(&ib, 8.0), mp_ib_y(&ib, 16.5) },
            { mp_ib_x(&ib, 4.2), mp_ib_y(&ib, 19.8) },
            { mp_ib_x(&ib, 8.2), mp_ib_y(&ib, 19.8) }
        };
        Polyline(hdc, p2, 7);
        MoveToEx(hdc, mp_ib_x(&ib, 11.5), mp_ib_y(&ib, 17.0), NULL);
        LineTo(hdc, mp_ib_x(&ib, 21.0) + 1, mp_ib_y(&ib, 17.0));
    } else if (id == TB_ITEM_TASK) {
        /* Crisp sharp-cornered square checkbox + clean checkmark matching Electron 01 */
        int x0 = mp_ib_x(&ib, 4.0), y0 = mp_ib_y(&ib, 4.0);
        int x1 = mp_ib_x(&ib, 20.0) + 1, y1 = mp_ib_y(&ib, 20.0) + 1;
        Rectangle(hdc, x0, y0, x1, y1);
        POINT chk[3] = {
            { mp_ib_x(&ib, 7.6),  mp_ib_y(&ib, 12.2) },
            { mp_ib_x(&ib, 10.6), mp_ib_y(&ib, 15.4) },
            { mp_ib_x(&ib, 16.6), mp_ib_y(&ib, 8.6)  }
        };
        Polyline(hdc, chk, 3);
    } else if (id == TB_ITEM_QUOTE) {
        /* Crisp light closing double-quote glyphs matching Electron ❞ */
        HBRUSH qbr = CreateSolidBrush(color);
        HGDIOBJ prev_b = SelectObject(hdc, qbr);
        HPEN qpen = CreatePen(PS_SOLID, 1, color);
        HGDIOBJ prev_p = SelectObject(hdc, qpen);
        static const double QX[2] = { 6.2, 13.6 };
        for (int k = 0; k < 2; k++) {
            double qx = QX[k];
            Ellipse(hdc, mp_ib_x(&ib, qx), mp_ib_y(&ib, 7.2),
                    mp_ib_x(&ib, qx + 3.8), mp_ib_y(&ib, 11.2));
            POINT tail[4] = {
                { mp_ib_x(&ib, qx + 3.4), mp_ib_y(&ib, 10.0) },
                { mp_ib_x(&ib, qx + 3.2), mp_ib_y(&ib, 13.4) },
                { mp_ib_x(&ib, qx + 1.0), mp_ib_y(&ib, 16.6) },
                { mp_ib_x(&ib, qx + 0.4), mp_ib_y(&ib, 15.8) }
            };
            Polyline(hdc, tail, 4);
        }
        SelectObject(hdc, prev_p);
        SelectObject(hdc, prev_b);
        DeleteObject(qpen);
        DeleteObject(qbr);
    } else if (id == TB_ITEM_UNLINK) {
        /* Lower-left broken chain half */
        POINT lo[7] = {
            { mp_ib_x(&ib, 8.2),  mp_ib_y(&ib, 11.8) },
            { mp_ib_x(&ib, 5.5),  mp_ib_y(&ib, 14.5) },
            { mp_ib_x(&ib, 5.2),  mp_ib_y(&ib, 16.5) },
            { mp_ib_x(&ib, 6.4),  mp_ib_y(&ib, 18.2) },
            { mp_ib_x(&ib, 8.4),  mp_ib_y(&ib, 18.8) },
            { mp_ib_x(&ib, 10.2), mp_ib_y(&ib, 18.0) },
            { mp_ib_x(&ib, 12.2), mp_ib_y(&ib, 15.8) }
        };
        Polyline(hdc, lo, 7);
        /* Upper-right broken chain half */
        POINT hi[7] = {
            { mp_ib_x(&ib, 11.8), mp_ib_y(&ib, 8.2)  },
            { mp_ib_x(&ib, 14.5), mp_ib_y(&ib, 5.5)  },
            { mp_ib_x(&ib, 16.5), mp_ib_y(&ib, 5.2)  },
            { mp_ib_x(&ib, 18.2), mp_ib_y(&ib, 6.4)  },
            { mp_ib_x(&ib, 18.8), mp_ib_y(&ib, 8.4)  },
            { mp_ib_x(&ib, 18.0), mp_ib_y(&ib, 10.2) },
            { mp_ib_x(&ib, 15.8), mp_ib_y(&ib, 12.2) }
        };
        Polyline(hdc, hi, 7);
        /* Diagonal slash */
        MoveToEx(hdc, mp_ib_x(&ib, 4.0), mp_ib_y(&ib, 4.0), NULL);
        LineTo(hdc, mp_ib_x(&ib, 20.0) + 1, mp_ib_y(&ib, 20.0) + 1);
    } else if (id == TB_ITEM_LINK) {
        /* Upper-right interlocking link loop */
        POINT hi[7] = {
            { mp_ib_x(&ib, 10.0), mp_ib_y(&ib, 8.0)  },
            { mp_ib_x(&ib, 13.2), mp_ib_y(&ib, 4.8)  },
            { mp_ib_x(&ib, 15.8), mp_ib_y(&ib, 4.4)  },
            { mp_ib_x(&ib, 18.0), mp_ib_y(&ib, 5.6)  },
            { mp_ib_x(&ib, 19.4), mp_ib_y(&ib, 7.8)  },
            { mp_ib_x(&ib, 19.0), mp_ib_y(&ib, 10.4) },
            { mp_ib_x(&ib, 15.8), mp_ib_y(&ib, 13.6) }
        };
        Polyline(hdc, hi, 7);
        /* Lower-left interlocking link loop */
        POINT lo[7] = {
            { mp_ib_x(&ib, 14.0), mp_ib_y(&ib, 16.0) },
            { mp_ib_x(&ib, 10.8), mp_ib_y(&ib, 19.2) },
            { mp_ib_x(&ib, 8.2),  mp_ib_y(&ib, 19.6) },
            { mp_ib_x(&ib, 6.0),  mp_ib_y(&ib, 18.4) },
            { mp_ib_x(&ib, 4.6),  mp_ib_y(&ib, 16.2) },
            { mp_ib_x(&ib, 5.0),  mp_ib_y(&ib, 13.6) },
            { mp_ib_x(&ib, 8.2),  mp_ib_y(&ib, 10.4) }
        };
        Polyline(hdc, lo, 7);
        /* Connecting center link bar */
        MoveToEx(hdc, mp_ib_x(&ib, 9.0), mp_ib_y(&ib, 15.0), NULL);
        LineTo(hdc, mp_ib_x(&ib, 15.0) + 1, mp_ib_y(&ib, 9.0) - 1);
    } else if (id == TB_ITEM_TABLE) {
        int x0 = mp_ib_x(&ib, 3.5), x1 = mp_ib_x(&ib, 9.2), x2 = mp_ib_x(&ib, 14.8), x3 = mp_ib_x(&ib, 20.5);
        int y0 = mp_ib_y(&ib, 3.5), y1 = mp_ib_y(&ib, 9.2), y2 = mp_ib_y(&ib, 14.8), y3 = mp_ib_y(&ib, 20.5);

        /* Crisp light header row matching Electron 01 */
        COLORREF hdr_fill = g_app.pal.is_dark ? RGB(0xD8, 0xDF, 0xDE) : RGB(0xFF, 0xFF, 0xFF);
        if (disabled) hdr_fill = blend_color(hdr_fill, g_app.pal.chrome, 40);
        RECT hrc = { x0, y0, x3, y1 };
        mp_fill_rect(hdc, &hrc, hdr_fill);

        /* Crisp 1px header inner column dividers (#6b7575) */
        COLORREF hdr_div = RGB(0x6B, 0x75, 0x75);
        if (disabled) hdr_div = blend_color(hdr_div, g_app.pal.chrome, 40);
        HPEN hpen = CreatePen(PS_SOLID, 1, hdr_div);
        SelectObject(hdc, hpen);
        MoveToEx(hdc, x1, y0, NULL); LineTo(hdc, x1, y1);
        MoveToEx(hdc, x2, y0, NULL); LineTo(hdc, x2, y1);

        /* Crisp 1px body grid lines & outer 3x3 frame */
        HPEN tpen = CreatePen(PS_SOLID, 1, color);
        SelectObject(hdc, tpen);
        MoveToEx(hdc, x1, y1, NULL); LineTo(hdc, x1, y3);
        MoveToEx(hdc, x2, y1, NULL); LineTo(hdc, x2, y3);
        MoveToEx(hdc, x0, y1, NULL); LineTo(hdc, x3, y1);
        MoveToEx(hdc, x0, y2, NULL); LineTo(hdc, x3, y2);
        Rectangle(hdc, x0, y0, x3 + 1, y3 + 1);
        SelectObject(hdc, pen);
        DeleteObject(tpen);
        DeleteObject(hpen);
    } else if (id == TB_ITEM_HR) {
        int bar_w = mp_os_scale(12, dpi);
        int bar_h = (dpi >= 136) ? mp_os_scale(2, dpi) : 2;
        int cx = (r->left + r->right) / 2;
        int cy = (r->top + r->bottom) / 2;
        RECT hbar = { cx - bar_w / 2, cy - bar_h / 2, cx - bar_w / 2 + bar_w, cy - bar_h / 2 + bar_h };
        mp_fill_rect(hdc, &hbar, color);
    }

    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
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
    tt_sync_toolbar(w);

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    mp_fill_rect(mem, &rc, g_app.pal.chrome);
    RECT bot = { 0, height - 1, width, height };
    mp_fill_rect(mem, &bot, g_app.pal.line);

    UINT dpi = w->dpi;
    int rad = mp_os_scale(4, dpi);
    bool compact   = (width <= mp_os_scale(680, dpi));
    bool show_hint = (width >= mp_os_scale(800, dpi));
    bool is_raw    = (w->editor && mp_editor_mode(w->editor) == MP_MODE_RAW);
    SetBkMode(mem, TRANSPARENT);

    /* Vertical 1px x 20dp dividers after Block, Strike, and Quote */
    static const int DIV_AFTER[3] = { TB_ITEM_BLOCK, TB_ITEM_STRIKE, TB_ITEM_QUOTE };
    int div_h = mp_os_scale(20, dpi);
    int div_y = (height - div_h) / 2;
    for (int d = 0; d < 3; d++) {
        int before = DIV_AFTER[d];
        int after  = before + 1;
        if (w->tb_visible[before] && w->tb_visible[after]) {
            int dx = (w->tb_rects[before].right + w->tb_rects[after].left) / 2;
            RECT dr = { dx, div_y, dx + 1, div_y + div_h };
            mp_fill_rect(mem, &dr, g_app.pal.line);
        }
    }

    /* Formatting items */
    for (int i = 0; i < TB_ITEM_MODE; i++) {
        if (!w->tb_visible[i]) continue;
        const RECT *r = &w->tb_rects[i];
        bool disabled = is_raw || (i == TB_ITEM_UNLINK && !w->status.in_link);
        bool active = !disabled && tb_item_active(w, i);
        bool hover  = !disabled && (w->tb_hover == i);
        bool press  = !disabled && (w->tb_pressed == i);

        COLORREF txt = disabled ? blend_color(g_app.pal.text, g_app.pal.chrome, 40) : g_app.pal.text;
        COLORREF fill = g_app.pal.chrome;
        bool draw_bg = false;

        if (active) {
            fill = g_app.pal.accent_soft;
            txt  = g_app.pal.accent;
            draw_bg = true;
        } else if (press) {
            fill = g_app.pal.selected;
            draw_bg = true;
        } else if (hover) {
            fill = g_app.pal.hover;
            draw_bg = true;
        }

        if (draw_bg) {
            mp_draw_round_rect(mem, r, rad, fill, fill);
        }

        if (i == TB_ITEM_BLOCK) {
            /* Borderless selector: full text left-aligned + crisp vector chevron ⌄ on right */
            int pad_l = mp_os_scale(compact ? 4 : 9, dpi);
            int chev_space = mp_os_scale(compact ? 14 : 18, dpi);
            HFONT hf = w->fonts.ui_bar;
            HGDIOBJ of = SelectObject(mem, hf);
            SetTextColor(mem, txt);
            RECT tr = { r->left + pad_l, r->top, r->right - chev_space, r->bottom };
            DrawTextW(mem, tb_block_label(w), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(mem, of);

            /* Crisp downward chevron ⌄ (45-deg symmetric at every DPI) */
            int cx = r->right - mp_os_scale(compact ? 7 : 10, dpi);
            int cy = (r->top + r->bottom) / 2;
            int cd = mp_os_scale(3, dpi);
            int y_top = cy - cd / 2;
            int y_bot = y_top + cd;
            COLORREF ccol = disabled ? txt : g_app.pal.muted;
            HPEN cpen = CreatePen(PS_SOLID, mp_icon_stroke(dpi), ccol);
            HGDIOBJ op = SelectObject(mem, cpen);
            POINT chv[3] = {
                { cx - cd,     y_top },
                { cx,          y_bot },
                { cx + cd + 1, y_top - 1 }
            };
            Polyline(mem, chv, 3);
            SelectObject(mem, op);
            DeleteObject(cpen);
        } else if (i == TB_ITEM_BOLD || i == TB_ITEM_ITALIC || i == TB_ITEM_UNDERLINE || i == TB_ITEM_STRIKE) {
            HFONT hf = w->fonts.ui_bold;
            const wchar_t *ch = L"B";
            if (i == TB_ITEM_ITALIC)         { hf = w->fonts.ui_italic;    ch = L"I"; }
            else if (i == TB_ITEM_UNDERLINE) { hf = w->fonts.ui_underline; ch = L"U"; }
            else if (i == TB_ITEM_STRIKE)    { hf = w->fonts.ui_strike;    ch = L"S"; }
            HGDIOBJ of = SelectObject(mem, hf);
            SetTextColor(mem, txt);
            RECT tr = *r;
            DrawTextW(mem, ch, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, of);
        } else if (i == TB_ITEM_CODE || i == TB_ITEM_CODEBLOCK || i == TB_ITEM_HTML) {
            const wchar_t *lbl = (i == TB_ITEM_CODE) ? L"<>" : (i == TB_ITEM_CODEBLOCK ? L"{ }" : L"HTML");
            HFONT hf = (i == TB_ITEM_HTML || compact) ? w->fonts.ui_small : w->fonts.ui;
            HGDIOBJ of = SelectObject(mem, hf);
            SetTextColor(mem, txt);
            RECT tr = *r;
            DrawTextW(mem, lbl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(mem, of);
        } else {
            tb_draw_vector_icon(mem, r, i, txt, disabled, compact, dpi);
        }
    }

    /* Sticky Mode Toggle (#mode-toggle): ¶ Formatted | Ctrl+Tab (4dp radius) */
    if (w->tb_visible[TB_ITEM_MODE]) {
        const RECT *r = &w->tb_rects[TB_ITEM_MODE];
        COLORREF fill   = g_app.pal.bg;
        COLORREF border = g_app.pal.line;
        if (w->tb_pressed == TB_ITEM_MODE) {
            fill   = g_app.pal.selected;
            border = g_app.pal.line_strong;
        } else if (w->tb_hover == TB_ITEM_MODE) {
            fill   = g_app.pal.hover;
            border = g_app.pal.line_strong;
        }
        mp_draw_round_rect(mem, r, rad, fill, border);

        const wchar_t *icon = is_raw ? L"</>" : L"\x00B6";
        const wchar_t *lbl  = is_raw ? L"Raw" : L"Formatted";

        SIZE s_icon = { 0, 0 }, s_lbl = { 0, 0 }, s_key = { 0, 0 };
        HFONT icon_f = is_raw ? w->fonts.ui_bar_bold : w->fonts.ui_bold;
        HGDIOBJ of = SelectObject(mem, icon_f);
        GetTextExtentPoint32W(mem, icon, (int)wcslen(icon), &s_icon);
        SelectObject(mem, w->fonts.ui_bar);
        GetTextExtentPoint32W(mem, lbl, (int)wcslen(lbl), &s_lbl);
        if (show_hint) {
            SelectObject(mem, w->fonts.ui_tiny);
            GetTextExtentPoint32W(mem, L"Ctrl+Tab", 8, &s_key);
        }

        int gap = mp_os_scale(7, dpi);
        int div_pad_l = mp_os_scale(8, dpi);
        int div_pad_r = mp_os_scale(8, dpi);
        int content_w = s_icon.cx + gap + s_lbl.cx + (show_hint ? (div_pad_l + 1 + div_pad_r + s_key.cx) : 0);
        int cx = r->left + ((r->right - r->left) - content_w) / 2;
        if (cx < r->left + mp_os_scale(6, dpi)) cx = r->left + mp_os_scale(6, dpi);

        SelectObject(mem, icon_f);
        SetTextColor(mem, g_app.pal.accent);
        RECT ir = { cx, r->top, cx + s_icon.cx + 2, r->bottom };
        DrawTextW(mem, icon, -1, &ir, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        cx += s_icon.cx + gap;

        SelectObject(mem, w->fonts.ui_bar);
        SetTextColor(mem, g_app.pal.text);
        RECT lr = { cx, r->top, cx + s_lbl.cx + 2, r->bottom };
        DrawTextW(mem, lbl, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        cx += s_lbl.cx;

        if (show_hint && cx + div_pad_l + 1 + div_pad_r + s_key.cx <= r->right - mp_os_scale(4, dpi)) {
            cx += div_pad_l;
            int md_h = mp_os_scale(14, dpi);
            int md_y = (r->top + r->bottom - md_h) / 2;
            RECT mdiv = { cx, md_y, cx + 1, md_y + md_h };
            mp_fill_rect(mem, &mdiv, g_app.pal.line);
            cx += 1 + div_pad_r;

            SelectObject(mem, w->fonts.ui_tiny);
            SetTextColor(mem, g_app.pal.muted);
            RECT kr = { cx, r->top, r->right - mp_os_scale(4, dpi), r->bottom };
            DrawTextW(mem, L"Ctrl+Tab", -1, &kr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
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
        case TB_ITEM_BLOCK:
            mp_window_open_block_popup(w);
            break;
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
        case WM_NOTIFY: {
            if (w && lParam && ((const NMHDR *)lParam)->code == TTN_GETDISPINFOW) {
                NMTTDISPINFOW *di = (NMTTDISPINFOW *)lParam;
                int idx = (int)di->hdr.idFrom - 100;
                di->lpszText = (LPWSTR)tt_toolbar_text(w, idx);
                return 0;
            }
            break;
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

static void sb_draw_theme_icon(HDC hdc, int cx, int cy, COLORREF color, UINT dpi) {
    int r = mp_os_scale(4, dpi);
    if (r < 3) r = 3;
    int stroke = mp_icon_stroke(dpi);
    HPEN pen = CreatePen(PS_SOLID, stroke, color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    HGDIOBJ old_br  = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    /* Always draw sleek small half-circle ◐ matching Electron src/main.js */
    HBRUSH br = CreateSolidBrush(color);
    Ellipse(hdc, cx - r, cy - r, cx + r + 1, cy + r + 1);
    HGDIOBJ pb = SelectObject(hdc, br);
    Pie(hdc, cx - r, cy - r, cx + r + 1, cy + r + 1, cx, cy - r, cx, cy + r + 1);
    SelectObject(hdc, pb);
    DeleteObject(br);

    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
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
    bool narrow  = (width <= mp_os_scale(900, dpi));
    int pad_x    = mp_os_scale(narrow ? 5 : 10, dpi);
    int left_gap = mp_os_scale(narrow ? 6 : 10, dpi);
    int btn_gap  = mp_os_scale(narrow ? 3 : 6, dpi);
    int sec_pad  = mp_os_scale(narrow ? 4 : 7, dpi);
    int pill_h   = mp_os_scale(22, dpi);
    int pill_y   = 1 + (height - 1 - pill_h) / 2;
    int rad      = mp_os_scale(4, dpi);

    SetBkMode(mem, TRANSPARENT);
    /* Right interactive buttons ALL use ui_tiny (10dp = exact 10px Electron match) */
    HGDIOBJ of = SelectObject(mem, w->fonts.ui_tiny);

    /* Right-to-left interactive buttons: [Theme (borderless)] [Zoom (1px line)] [Wrap (pill)] */
    int rx = width - pad_x;

    const wchar_t *theme_lbl = L"System";
    if (g_app.theme_pref == MP_THEME_LIGHT) theme_lbl = L"Light";
    else if (g_app.theme_pref == MP_THEME_DARK) theme_lbl = L"Dark";
    SIZE sz_theme = { 0, 0 };
    GetTextExtentPoint32W(mem, theme_lbl, (int)wcslen(theme_lbl), &sz_theme);
    int icon_slot = mp_os_scale(13, dpi);
    int theme_w = sz_theme.cx + icon_slot + mp_os_scale(12, dpi);
    SetRect(&w->sb_rc_theme, rx - theme_w, pill_y, rx, pill_y + pill_h);
    rx -= theme_w + btn_gap;

    wchar_t zoom_lbl[24];
    swprintf(zoom_lbl, 24, L"%d%%", w->zoom_pct);
    SIZE sz_zoom = { 0, 0 };
    GetTextExtentPoint32W(mem, zoom_lbl, (int)wcslen(zoom_lbl), &sz_zoom);
    int zoom_w = sz_zoom.cx + mp_os_scale(12, dpi);
    if (zoom_w < mp_os_scale(40, dpi)) zoom_w = mp_os_scale(40, dpi);
    SetRect(&w->sb_rc_zoom, rx - zoom_w, pill_y, rx, pill_y + pill_h);
    rx -= zoom_w + btn_gap;

    bool wrap = w->editor ? mp_editor_word_wrap(w->editor) : true;
    const wchar_t *wrap_lbl = wrap ? L"Wrap on" : L"Wrap off";
    SIZE sz_wrap = { 0, 0 };
    GetTextExtentPoint32W(mem, wrap_lbl, (int)wcslen(wrap_lbl), &sz_wrap);
    int wrap_w = sz_wrap.cx + mp_os_scale(12, dpi);
    if (wrap_w < mp_os_scale(54, dpi)) wrap_w = mp_os_scale(54, dpi);
    SetRect(&w->sb_rc_wrap, rx - wrap_w, pill_y, rx, pill_y + pill_h);
    rx -= wrap_w + btn_gap;

    tt_sync_statusbar(w);

    /* Draw Wrap pill button */
    {
        bool hov = (w->sb_hover == SB_HIT_WRAP);
        COLORREF fill   = wrap ? g_app.pal.accent_soft : (hov ? g_app.pal.hover : g_app.pal.chrome);
        COLORREF border = hov ? (wrap ? g_app.pal.accent : g_app.pal.line_strong) : g_app.pal.line;
        COLORREF txt    = wrap ? g_app.pal.accent : (hov ? g_app.pal.text : g_app.pal.muted);
        mp_draw_round_rect(mem, &w->sb_rc_wrap, rad, fill, border);
        SetTextColor(mem, txt);
        RECT tr = w->sb_rc_wrap;
        DrawTextW(mem, wrap_lbl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Draw Zoom button (1px pal.line border) */
    {
        bool hov = (w->sb_hover == SB_HIT_ZOOM);
        COLORREF fill   = hov ? g_app.pal.hover : g_app.pal.chrome;
        COLORREF border = hov ? g_app.pal.line_strong : g_app.pal.line;
        COLORREF txt    = hov ? g_app.pal.text : g_app.pal.muted;
        mp_draw_round_rect(mem, &w->sb_rc_zoom, rad, fill, border);
        SetTextColor(mem, txt);
        RECT tr = w->sb_rc_zoom;
        DrawTextW(mem, zoom_lbl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Draw Theme button (borderless hover button with sleek half-circle ◐ icon) */
    {
        bool hov = (w->sb_hover == SB_HIT_THEME);
        COLORREF txt = hov ? g_app.pal.text : g_app.pal.muted;
        if (hov) {
            mp_draw_round_rect(mem, &w->sb_rc_theme, rad, g_app.pal.hover, g_app.pal.hover);
        }
        int icx = w->sb_rc_theme.left + mp_os_scale(6, dpi) + mp_os_scale(4, dpi);
        int icy = (w->sb_rc_theme.top + w->sb_rc_theme.bottom) / 2;
        sb_draw_theme_icon(mem, icx, icy, txt, dpi);
        SetTextColor(mem, txt);
        RECT tr = { w->sb_rc_theme.left + icon_slot + mp_os_scale(5, dpi), w->sb_rc_theme.top,
                    w->sb_rc_theme.right - mp_os_scale(5, dpi), w->sb_rc_theme.bottom };
        DrawTextW(mem, theme_lbl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Left side (NO | separators): normal-weight filename, gap 10dp, tiny muted state, gap 10dp, tiny muted Size */
    int lx = pad_x;
    int left_cap = rx - mp_os_scale(10, dpi);

    /* 1. Filename in ui_small (FW_NORMAL) + pal.text */
    wchar_t *wname = utf8_to_wide((w->doc_name && w->doc_name[0]) ? w->doc_name : "Untitled");
    if (wname && lx < left_cap) {
        SelectObject(mem, w->fonts.ui_small);
        SIZE szn = { 0, 0 };
        GetTextExtentPoint32W(mem, wname, (int)wcslen(wname), &szn);
        int max_nw = (width * (narrow ? 12 : 18)) / 100;
        if (max_nw < mp_os_scale(56, dpi)) max_nw = mp_os_scale(56, dpi);
        int nw = szn.cx + 2;
        if (nw > max_nw) nw = max_nw;
        if (lx + nw > left_cap) nw = left_cap - lx;
        if (nw > 4) {
            SetTextColor(mem, g_app.pal.text);
            RECT nr = { lx, 1, lx + nw, height };
            DrawTextW(mem, wname, -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            lx += nw + left_gap;
        }
        free(wname);
    }

    /* 2 & 3. State and File Size in ui_tiny (10dp) */
    SelectObject(mem, w->fonts.ui_tiny);

    /* 2. Muted state: New note / Saved / Draft preserved / Changed on disk */
    const char *state_str = "New note";
    if (w->externally_modified) state_str = "Changed on disk";
    else if (w->dirty)          state_str = "Draft preserved";
    else if (w->file_path)      state_str = "Saved";

    wchar_t *wstate = utf8_to_wide(state_str);
    if (wstate && lx < left_cap) {
        SIZE szs = { 0, 0 };
        GetTextExtentPoint32W(mem, wstate, (int)wcslen(wstate), &szs);
        int sw = szs.cx + 2;
        if (lx + sw <= left_cap) {
            SetTextColor(mem, w->externally_modified ? g_app.pal.danger : g_app.pal.muted);
            RECT sr = { lx, 1, lx + sw, height };
            DrawTextW(mem, wstate, -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            lx += sw + left_gap;
        }
        free(wstate);
    }

    /* 3. Muted UTF-8 file size: Size: <saved> -> <prospective> / Size: <prospective> (unsaved) */
    char size_now[32];
    mp_format_bytes(w->prospective_bytes, size_now, sizeof(size_now));
    char size_lbl[96];
    bool has_path = (w->file_path && w->file_path[0]);
    if (has_path && w->dirty && w->saved_bytes != w->prospective_bytes) {
        char size_saved[32];
        mp_format_bytes(w->saved_bytes, size_saved, sizeof(size_saved));
        snprintf(size_lbl, sizeof(size_lbl), "Size: %s \xE2\x86\x92 %s", size_saved, size_now);
    } else if (!has_path && w->dirty) {
        snprintf(size_lbl, sizeof(size_lbl), "Size: %s (unsaved)", size_now);
    } else {
        snprintf(size_lbl, sizeof(size_lbl), "Size: %s", size_now);
    }
    wchar_t *wsize = utf8_to_wide(size_lbl);
    if (wsize && lx < left_cap) {
        SIZE szf = { 0, 0 };
        GetTextExtentPoint32W(mem, wsize, (int)wcslen(wsize), &szf);
        int fw = szf.cx + 2;
        if (lx + fw <= left_cap) {
            SetTextColor(mem, g_app.pal.muted);
            RECT fr = { lx, 1, lx + fw, height };
            DrawTextW(mem, wsize, -1, &fr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            lx += fw + left_gap;
        }
        free(wsize);
    }

    /* Right metrics separated by crisp 1px pal.line vertical dividers:
     * | Ln X, Col Y | N chars · M words · K lines | [Sel A chars · B words · C lines] */
    SelectObject(mem, narrow ? w->fonts.ui_tiny : w->fonts.ui_small);
    char seg_caret[64];
    char seg_totals[128];
    char seg_sel[128];
    seg_sel[0] = '\0';

    unsigned long cl = (unsigned long)(w->status.caret_line ? w->status.caret_line : 1);
    unsigned long cc = (unsigned long)(w->status.caret_col ? w->status.caret_col : 1);
    unsigned long dc = (unsigned long)w->status.chars;
    unsigned long dw = (unsigned long)w->status.words;
    unsigned long dl = (unsigned long)(w->status.lines ? w->status.lines : 1);
    snprintf(seg_caret, sizeof(seg_caret), "Ln %lu, Col %lu", cl, cc);
    snprintf(seg_totals, sizeof(seg_totals), "%lu char%s \xC2\xB7 %lu word%s \xC2\xB7 %lu line%s",
             dc, dc == 1 ? "" : "s",
             dw, dw == 1 ? "" : "s",
             dl, dl == 1 ? "" : "s");
    if (w->status.has_selection) {
        unsigned long sc = (unsigned long)w->status.sel_chars;
        unsigned long sw = (unsigned long)w->status.sel_words;
        unsigned long sl = (unsigned long)(w->status.sel_lines ? w->status.sel_lines : 1);
        snprintf(seg_sel, sizeof(seg_sel), "Sel %lu char%s \xC2\xB7 %lu word%s \xC2\xB7 %lu line%s",
                 sc, sc == 1 ? "" : "s",
                 sw, sw == 1 ? "" : "s",
                 sl, sl == 1 ? "" : "s");
    }

    /* Lay out metric segments right-to-left (Sel -> Totals -> Ln/Col) so they sit in
     * exact Electron order left-to-right: [Ln/Col] | [Totals] | [Sel] [Wrap] [Zoom] [Theme] */
    const char *segs[3];
    int seg_count = 0;
    if (seg_sel[0]) segs[seg_count++] = seg_sel;
    segs[seg_count++] = seg_totals;
    segs[seg_count++] = seg_caret;

    int div_top = mp_os_scale(7, dpi);
    int div_bot = height - mp_os_scale(6, dpi);
    if (div_bot <= div_top) { div_top = 4; div_bot = height - 4; }

    SetTextColor(mem, g_app.pal.muted);
    int mx = rx;
    for (int i = 0; i < seg_count; i++) {
        wchar_t *ws = utf8_to_wide(segs[i]);
        if (!ws) continue;
        SIZE sz = { 0, 0 };
        GetTextExtentPoint32W(mem, ws, (int)wcslen(ws), &sz);
        int seg_w = sz.cx + sec_pad * 2 + 1;
        if (mx - seg_w >= lx) {
            int seg_l = mx - seg_w;
            RECT dline = { seg_l, div_top, seg_l + 1, div_bot };
            mp_fill_rect(mem, &dline, g_app.pal.line);
            RECT tr = { seg_l + 1 + sec_pad, 1, mx - sec_pad + 2, height };
            DrawTextW(mem, ws, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            mx = seg_l;
        }
        free(ws);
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
                mp_window_open_theme_popup(w);
            }
            return 0;
        }
        case WM_NOTIFY: {
            if (w && lParam && ((const NMHDR *)lParam)->code == TTN_GETDISPINFOW) {
                NMTTDISPINFOW *di = (NMTTDISPINFOW *)lParam;
                StatusHit hit = (StatusHit)((int)di->hdr.idFrom - 200);
                di->lpszText = (LPWSTR)tt_status_text(hit);
                return 0;
            }
            break;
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
 * Independent 31x34 Sidebar Icon Tabs (#calc-tab and #sheet-tab)
 * ============================================================================ */

static void draw_tab_icon(HDC hdc, const RECT *rc, bool is_calc, COLORREF color, UINT dpi) {
    int sz = mp_os_scale(20, dpi);
    MpIconBox ib;
    ib.sz = sz;
    ib.ox = (rc->left + rc->right - sz) / 2;
    ib.oy = (rc->top + rc->bottom - sz) / 2;

    int stroke = mp_icon_stroke(dpi);
    HPEN pen = CreatePen(PS_SOLID, stroke, color);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    HGDIOBJ old_br  = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    if (is_calc) {
        /* 1:1 vector calculator icon: rounded rect + display line + '+' left + '=' right */
        int rr = mp_os_scale(2, dpi) * 2;
        RoundRect(hdc, mp_ib_x(&ib, 5.0), mp_ib_y(&ib, 2.5),
                  mp_ib_x(&ib, 19.0) + 1, mp_ib_y(&ib, 21.5) + 1, rr, rr);
        /* Top display line */
        int dy = mp_ib_y(&ib, 7.0);
        MoveToEx(hdc, mp_ib_x(&ib, 8.0), dy, NULL);
        LineTo(hdc, mp_ib_x(&ib, 16.0) + 1, dy);
        /* '+' on left */
        int px = mp_ib_x(&ib, 9.5);
        int py = mp_ib_y(&ib, 14.5);
        MoveToEx(hdc, px, mp_ib_y(&ib, 12.0), NULL);
        LineTo(hdc, px, mp_ib_y(&ib, 17.0) + 1);
        MoveToEx(hdc, mp_ib_x(&ib, 7.0), py, NULL);
        LineTo(hdc, mp_ib_x(&ib, 12.0) + 1, py);
        /* Two '=' lines on right */
        int eq1 = mp_ib_y(&ib, 13.0);
        int eq2 = mp_ib_y(&ib, 16.0);
        MoveToEx(hdc, mp_ib_x(&ib, 14.0), eq1, NULL);
        LineTo(hdc, mp_ib_x(&ib, 16.8) + 1, eq1);
        MoveToEx(hdc, mp_ib_x(&ib, 14.0), eq2, NULL);
        LineTo(hdc, mp_ib_x(&ib, 16.8) + 1, eq2);
    } else {
        /* Crisp 3x3 filled/bordered spreadsheet grid icon (▦) */
        int x0 = mp_ib_x(&ib, 4.0), x1 = mp_ib_x(&ib, 9.5), x2 = mp_ib_x(&ib, 14.5), x3 = mp_ib_x(&ib, 20.0);
        int y0 = mp_ib_y(&ib, 4.0), y1 = mp_ib_y(&ib, 9.5), y2 = mp_ib_y(&ib, 14.5), y3 = mp_ib_y(&ib, 20.0);
        RECT hdr = { x0 + 1, y0 + 1, x3, y1 };
        mp_fill_rect(hdc, &hdr, blend_color(color, g_app.pal.chrome, 22));
        Rectangle(hdc, x0, y0, x3 + 1, y3 + 1);
        MoveToEx(hdc, x1, y0, NULL); LineTo(hdc, x1, y3);
        MoveToEx(hdc, x2, y0, NULL); LineTo(hdc, x2, y3);
        MoveToEx(hdc, x0, y1, NULL); LineTo(hdc, x3, y1);
        MoveToEx(hdc, x0, y2, NULL); LineTo(hdc, x3, y2);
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

                COLORREF fill   = active ? g_app.pal.accent_soft : (hover ? g_app.pal.hover : g_app.pal.chrome);
                COLORREF border = active ? g_app.pal.accent : (hover ? g_app.pal.line_strong : g_app.pal.line);
                COLORREF fg     = active ? g_app.pal.accent : (hover ? g_app.pal.text : g_app.pal.muted);

                /* Fill with border/fill matching SetWindowRgn so zero square corner artifacts ever appear */
                mp_fill_rect(mem, &rc, border);
                mp_draw_round_rect(mem, &rc, mp_os_scale(5, w->dpi), fill, border);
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
 * Floating Left-Edge Resize Strip (hwnd_splitter)
 * ============================================================================ */

static void splitter_invalidate_behind(MpWindow *w) {
    if (!w || !w->hwnd_splitter || !w->editor || !mp_editor_hwnd(w->editor)) return;
    RECT rc_ed;
    GetClientRect(w->hwnd_splitter, &rc_ed);
    MapWindowPoints(w->hwnd_splitter, mp_editor_hwnd(w->editor), (LPPOINT)&rc_ed, 2);
    InvalidateRect(mp_editor_hwnd(w->editor), &rc_ed, FALSE);
}

static LRESULT CALLBACK splitter_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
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
            if (w->dragging_splitter || w->splitter_hover) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                int bar_w = mp_os_scale(2, w->dpi);
                if (bar_w < 1) bar_w = 1;
                int cw = rc.right - rc.left;
                if (bar_w > cw) bar_w = cw;
                int bx = rc.left + (cw - bar_w) / 2;
                RECT bar = { bx, rc.top, bx + bar_w, rc.bottom };
                mp_fill_rect(hdc, &bar, g_app.pal.accent);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!w) break;
            if (!w->splitter_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->splitter_tracking = true;
            }
            if (!w->splitter_hover) {
                w->splitter_hover = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            if (w->dragging_splitter) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(w->hwnd, &pt);
                RECT cr;
                GetClientRect(w->hwnd, &cr);
                int cw = cr.right - cr.left;
                int sb_inset = w->editor ? mp_editor_scrollbar_width(w->editor) : 0;
                int px_w = cw - sb_inset - pt.x;
                int min_px = mp_os_scale(240, w->dpi);
                int max_px = cw - mp_os_scale(86, w->dpi);
                if (max_px < min_px) max_px = min_px;
                if (px_w < min_px) px_w = min_px;
                if (px_w > max_px) px_w = max_px;
                int w96 = MulDiv(px_w, 96, (int)(w->dpi ? w->dpi : 96));
                if (w96 < 240) w96 = 240;
                if (w96 != w->sidebar_w96) {
                    splitter_invalidate_behind(w);
                    w->sidebar_w96 = w96;
                    mp_window_layout(w);
                    if (w->sheet_pane) mp_sheet_pane_refresh(w->sheet_pane);
                }
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (w) {
                w->splitter_tracking = false;
                if (w->splitter_hover) {
                    w->splitter_hover = false;
                    if (!w->dragging_splitter) splitter_invalidate_behind(w);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (w) {
                w->dragging_splitter = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (w && w->dragging_splitter) {
                w->dragging_splitter = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (!w->splitter_hover) splitter_invalidate_behind(w);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (w && w->dragging_splitter) {
                w->dragging_splitter = false;
                if (!w->splitter_hover) splitter_invalidate_behind(w);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_SIZEWE));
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

    if (w->banner_kind == BANNER_FAST_RAW) {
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
            if (w->banner_kind == BANNER_FAST_RAW) {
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
                /* Electron inverted high-contrast toast: pal.text fill, pal.bg text */
                mp_fill_rect(mem, &rc, g_app.pal.text);
                HGDIOBJ of = SelectObject(mem, w->fonts.sheet_cell);
                SetBkMode(mem, TRANSPARENT);
                SetTextColor(mem, g_app.pal.bg);
                wchar_t *wm = utf8_to_wide(w->toast_msg);
                if (wm) {
                    int pad_x = mp_os_scale(14, w->dpi);
                    RECT tr = { rc.left + pad_x, rc.top, rc.right - pad_x, rc.bottom };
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
 * Main Window Layout (100% Full-Width Editor + Floating Cards & 31x34 Tabs)
 * ============================================================================ */

static void mp_window_layout(MpWindow *w) {
    if (!w || !w->hwnd) return;
    RECT cr;
    GetClientRect(w->hwnd, &cr);
    int cw = cr.right - cr.left;
    int ch = cr.bottom - cr.top;
    if (cw <= 0 || ch <= 0) return;

    UINT dpi = w->dpi;
    int mb_h = mp_os_scale(24, dpi);
    int tb_h = (cw <= mp_os_scale(680, dpi)) ? mp_os_scale(36, dpi) : mp_os_scale(43, dpi);
    int fb_h = w->find_bar ? mp_find_bar_height(w->find_bar, dpi) : 0;
    int sb_h = mp_os_scale(28, dpi);
    int ws_top = mb_h + tb_h + fb_h;
    int ws_bot = ch - sb_h;
    if (ws_bot < ws_top) ws_bot = ws_top;
    int ws_h = ws_bot - ws_top;

    if (w->hwnd_menubar) MoveWindow(w->hwnd_menubar, 0, 0, cw, mb_h, TRUE);
    if (w->hwnd_toolbar) MoveWindow(w->hwnd_toolbar, 0, mb_h, cw, tb_h, TRUE);
    if (w->find_bar && mp_find_bar_hwnd(w->find_bar)) {
        MoveWindow(mp_find_bar_hwnd(w->find_bar), 0, mb_h + tb_h, cw, fb_h, TRUE);
    }
    if (w->hwnd_status) MoveWindow(w->hwnd_status, 0, ws_bot, cw, sb_h, TRUE);

    /* Document editor ALWAYS takes 100% full window width (0 .. cw), lowest Z-order! */
    int banner_h = (w->banner_kind != BANNER_NONE) ? mp_os_scale(36, dpi) : 0;
    int editor_h = ws_h - banner_h;
    if (editor_h < 0) editor_h = 0;

    if (w->editor && mp_editor_hwnd(w->editor)) {
        SetWindowPos(mp_editor_hwnd(w->editor), HWND_BOTTOM, 0, ws_top, cw, editor_h, SWP_NOACTIVATE);
    }

    int sb_inset = w->editor ? mp_editor_scrollbar_width(w->editor) : 0;
    w->last_sb_inset = sb_inset;

    /* Floating card geometry (exact Electron 1:1 breakpoints & clamps) */
    int min_side = mp_os_scale(240, dpi);
    int max_side = cw - mp_os_scale(86, dpi);
    int side_w = mp_os_scale(w->sidebar_w96, dpi);
    if (side_w < min_side) side_w = min_side;
    if (max_side > 0 && side_w > max_side) side_w = max_side;
    if (side_w > cw - sb_inset) side_w = cw - sb_inset;
    if (side_w < 80) side_w = (cw > 80) ? 80 : cw;

    bool compact_h  = (ch <= mp_os_scale(520, dpi));
    int calc_base   = (compact_h && !(w->calc_open && !w->sheet_open && ws_h >= mp_os_scale(300, dpi)))
                        ? mp_os_scale(170, dpi) : mp_os_scale(286, dpi);
    int min_sheet_h = (w->sheet_open) ? mp_os_scale(compact_h ? 180 : 165, dpi) : 0;
    int calc_h = calc_base;
    if (calc_h > ws_h - min_sheet_h) calc_h = ws_h - min_sheet_h;
    if (calc_h < mp_os_scale(120, dpi)) calc_h = ws_h / 2;
    if (calc_h < 0) calc_h = 0;
    if (calc_h > ws_h) calc_h = ws_h;

    int card_x = cw - sb_inset - side_w;
    if (card_x < 0) card_x = 0;
    int card_r = mp_os_scale(6, dpi) * 2;

    /* Independent 31x34 dp tabs */
    int tab_w = mp_os_scale(31, dpi);
    int tab_h = mp_os_scale(34, dpi);
    int tab_r = mp_os_scale(5, dpi) * 2;

    /* Bottom #document-alert banner sits above editor, clear of #sheet-tab on right */
    if (w->hwnd_banner && banner_h > 0) {
        int banner_right_pad = tab_w + sb_inset + mp_os_scale(16, dpi);
        int bw = cw - banner_right_pad;
        if (bw < mp_os_scale(160, dpi)) bw = cw;
        SetWindowPos(w->hwnd_banner, HWND_TOP, 0, ws_bot - banner_h, bw, banner_h, SWP_NOACTIVATE);
    }

    /* Floating Calculator overlay card (upper-right) */
    if (w->calc_open && w->calc_pane) {
        HWND calc_hwnd = mp_calc_pane_hwnd(w->calc_pane);
        SetWindowPos(calc_hwnd, HWND_TOP, card_x, ws_top, side_w, calc_h, SWP_NOACTIVATE);
        mp_apply_round_rgn(calc_hwnd, side_w, calc_h, card_r);
    }

    /* Floating Spreadsheet overlay card (lower-right, space above stays OPEN DOCUMENT!) */
    int sh = ws_h - calc_h;
    if (sh < 0) sh = 0;
    if (w->sheet_open && w->sheet_pane) {
        HWND sheet_hwnd = mp_sheet_pane_hwnd(w->sheet_pane);
        SetWindowPos(sheet_hwnd, HWND_TOP, card_x, ws_top + calc_h, side_w, sh, SWP_NOACTIVATE);
        mp_apply_round_rgn(sheet_hwnd, side_w, sh, card_r);
    }

    /* Floating 5px left-edge resize strip covering ONLY open card(s) */
    if (w->hwnd_splitter) {
        if (w->calc_open || w->sheet_open) {
            int split_w = mp_os_scale(5, dpi);
            int split_x = card_x - split_w;
            if (split_x < 0) split_x = 0;
            int sy = w->calc_open ? ws_top : (ws_top + calc_h);
            int sh_split = (w->calc_open && w->sheet_open) ? ws_h : (w->calc_open ? calc_h : sh);
            SetWindowPos(w->hwnd_splitter, HWND_TOP, split_x, sy, split_w, sh_split,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            ShowWindow(w->hwnd_splitter, SW_HIDE);
        }
    }

    /* Independent #calc-tab (top: 0) and #sheet-tab (bottom: 0):
     * Closed tab sits flush beside editor scrollbar; open tab slides 4px left of its card! */
    int closed_tab_x = cw - sb_inset - tab_w;
    int open_tab_x   = card_x - tab_w - mp_os_scale(4, dpi);
    if (closed_tab_x < 0) closed_tab_x = 0;
    if (open_tab_x < 0)   open_tab_x = 0;

    int calc_tab_x  = w->calc_open  ? open_tab_x : closed_tab_x;
    int sheet_tab_x = w->sheet_open ? open_tab_x : closed_tab_x;
    int calc_tab_y  = ws_top;
    int sheet_tab_y = ws_bot - tab_h;
    if (sheet_tab_y < calc_tab_y + tab_h + mp_os_scale(2, dpi)) {
        sheet_tab_y = calc_tab_y + tab_h + mp_os_scale(2, dpi);
    }

    if (w->hwnd_calc_tab) {
        SetWindowPos(w->hwnd_calc_tab, HWND_TOP, calc_tab_x, calc_tab_y, tab_w, tab_h, SWP_NOACTIVATE);
        mp_apply_round_rgn(w->hwnd_calc_tab, tab_w, tab_h, tab_r);
    }
    if (w->hwnd_sheet_tab) {
        SetWindowPos(w->hwnd_sheet_tab, HWND_TOP, sheet_tab_x, sheet_tab_y, tab_w, tab_h, SWP_NOACTIVATE);
        mp_apply_round_rgn(w->hwnd_sheet_tab, tab_w, tab_h, tab_r);
    }

    /* Inverted high-contrast toast pill (6dp rounded region, bottom: 42dp) */
    if (w->hwnd_toast && w->toast_visible) {
        int safe_w = cw - mp_os_scale(32, dpi);
        if (safe_w < mp_os_scale(100, dpi)) safe_w = cw - 16;
        int tw = mp_os_scale(200, dpi);
        HDC thdc = GetDC(w->hwnd_toast);
        if (thdc) {
            HGDIOBJ of = SelectObject(thdc, w->fonts.sheet_cell);
            wchar_t *wm = utf8_to_wide(w->toast_msg);
            if (wm) {
                SIZE sz = { 0, 0 };
                GetTextExtentPoint32W(thdc, wm, (int)wcslen(wm), &sz);
                tw = sz.cx + mp_os_scale(32, dpi);
                free(wm);
            }
            SelectObject(thdc, of);
            ReleaseDC(w->hwnd_toast, thdc);
        }
        int min_tw = mp_os_scale(100, dpi);
        int max_tw = mp_os_scale(650, dpi);
        if (max_tw > safe_w) max_tw = safe_w;
        if (tw < min_tw) tw = min_tw;
        if (tw > max_tw) tw = max_tw;
        int th = mp_os_scale(34, dpi);
        int tx = (cw - tw) / 2;
        int ty = ws_bot - banner_h - th - mp_os_scale(14, dpi);
        if (tx < 8) tx = 8;
        if (ty < ws_top + 8) ty = ws_top + 8;
        SetWindowPos(w->hwnd_toast, HWND_TOP, tx, ty, tw, th, SWP_NOACTIVATE);
        mp_apply_round_rgn(w->hwnd_toast, tw, th, mp_os_scale(6, dpi) * 2);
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

    if (w->editor) {
        int now_sb = mp_editor_scrollbar_width(w->editor);
        if (now_sb != w->last_sb_inset) {
            mp_window_layout(w);
        }
    }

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
    MpWindow *w = (MpWindow *)ud;
    if (!w || !w->editor) return;
    int now_sb = mp_editor_scrollbar_width(w->editor);
    if (now_sb != w->last_sb_inset) {
        mp_window_layout(w);
    }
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

static void cb_editor_send_to_calc(void *ud) {
    mp_window_send_to_calc((MpWindow *)ud);
}

static void cb_editor_eval_inline(void *ud) {
    mp_window_eval_inline((MpWindow *)ud);
}

static void cb_editor_send_to_sheet(void *ud) {
    mp_window_send_to_sheet((MpWindow *)ud);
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

        case IDM_EDIT_UNDO: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, WM_UNDO, 0, 0);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_undo(w->sheet_pane);
            else if (w->editor) mp_editor_undo(w->editor);
            break;
        }
        case IDM_EDIT_REDO: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, WM_UNDO, 0, 0);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_redo(w->sheet_pane);
            else if (w->editor) mp_editor_redo(w->editor);
            break;
        }
        case IDM_EDIT_CUT: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, WM_CUT, 0, 0);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_cut(w->sheet_pane);
            else if (w->editor) mp_editor_cut(w->editor);
            break;
        }
        case IDM_EDIT_COPY: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, WM_COPY, 0, 0);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_copy(w->sheet_pane);
            else if (w->editor) mp_editor_copy(w->editor);
            break;
        }
        case IDM_EDIT_PASTE: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, WM_PASTE, 0, 0);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_paste(w->sheet_pane);
            else if (w->editor) mp_editor_paste(w->editor);
            break;
        }
        case IDM_EDIT_SELECT_ALL: {
            HWND foc = GetFocus();
            if (is_edit_hwnd(foc)) SendMessageW(foc, EM_SETSEL, 0, (LPARAM)-1);
            else if (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane)) mp_sheet_pane_select_all(w->sheet_pane);
            else if (w->editor) mp_editor_select_all(w->editor);
            break;
        }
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
            mp_dialog_show_about(w->hwnd, &g_app.pal, &w->fonts);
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
    HWND foc = GetFocus();
    bool in_edit = is_edit_hwnd(foc);
    bool editor_has_focus = (w->editor && foc == mp_editor_hwnd(w->editor));
    bool sheet_has_focus  = (w->sheet_pane && mp_sheet_pane_has_focus(w->sheet_pane));

    /* 0. Alt+F / Alt+E / Alt+V / Alt+H open our custom dark/light menu bar cleanly (no beep!) */
    if (msg->message == WM_SYSKEYDOWN && alt && !ctrl && !shift) {
        if (vk == 'F') { mp_window_open_menubar_menu(w, 0, true); return true; }
        if (vk == 'E') { mp_window_open_menubar_menu(w, 1, true); return true; }
        if (vk == 'V') { mp_window_open_menubar_menu(w, 2, true); return true; }
        if (vk == 'H') { mp_window_open_menubar_menu(w, 3, true); return true; }
    }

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

    /* 3. Spreadsheet shortcuts (Alt+Ctrl) + Heading shortcuts (Ctrl+Alt+0/1/2/3) */
    if (alt && ctrl && !shift) {
        if (vk == VK_UP)    { mp_window_set_sheet_open(w, true, true);  return true; }
        if (vk == VK_DOWN)  { mp_window_set_sheet_open(w, false, true); return true; }
        if (vk == VK_RIGHT) { mp_window_send_to_sheet(w);               return true; }
        if (vk == VK_LEFT || is_numpad_enter) {
            mp_window_insert_from_sheet(w);
            return true;
        }
        if (editor_has_focus) {
            if (vk == '0') { mp_editor_format(w->editor, MP_FMT_PARAGRAPH); return true; }
            if (vk == '1') { mp_editor_format(w->editor, MP_FMT_H1);        return true; }
            if (vk == '2') { mp_editor_format(w->editor, MP_FMT_H2);        return true; }
            if (vk == '3') { mp_editor_format(w->editor, MP_FMT_H3);        return true; }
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
        if (vk == 'Z') {
            if (in_edit || sheet_has_focus) return false;
            if (w->editor) { mp_editor_redo(w->editor); return true; }
            return false;
        }
        if (editor_has_focus) {
            if (vk == 'C') { mp_editor_format(w->editor, MP_FMT_CODE_BLOCK);   return true; }
            if (vk == 'X') { mp_editor_format(w->editor, MP_FMT_STRIKE);       return true; }
            if (vk == '7') { mp_editor_format(w->editor, MP_FMT_ORDERED_LIST); return true; }
            if (vk == '8') { mp_editor_format(w->editor, MP_FMT_BULLET_LIST);  return true; }
            if (vk == 'L') { mp_editor_format(w->editor, MP_FMT_BULLET_LIST);  return true; }
            if (vk == '9') { mp_editor_format(w->editor, MP_FMT_BLOCKQUOTE);   return true; }
        }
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
            case 'K': if (editor_has_focus) { mp_window_edit_link(w); return true; } break;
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
            case 'B': if (editor_has_focus) { mp_editor_format(w->editor, MP_FMT_BOLD);        return true; } break;
            case 'I': if (editor_has_focus) { mp_editor_format(w->editor, MP_FMT_ITALIC);      return true; } break;
            case 'U': if (editor_has_focus) { mp_editor_format(w->editor, MP_FMT_UNDERLINE);   return true; } break;
            case 'E': if (editor_has_focus) { mp_editor_format(w->editor, MP_FMT_INLINE_CODE); return true; } break;
            case 'Z':
                if (in_edit || sheet_has_focus) return false;
                if (w->editor) { mp_editor_undo(w->editor); return true; }
                break;
            case 'Y':
                if (in_edit || sheet_has_focus) return false;
                if (w->editor) { mp_editor_redo(w->editor); return true; }
                break;
            default: break;
        }
    }

    /* 7. Function keys & Escape */
    if (!ctrl && !alt && !shift && vk == VK_F1) {
        mp_dialog_show_help(w->hwnd, &g_app.pal, &w->fonts);
        return true;
    }
    if (!ctrl && !alt && vk == VK_F3 && mp_find_bar_is_open(w->find_bar)) {
        cb_find_step(w, shift ? -1 : 1);
        return true;
    }
    if (!ctrl && !alt && !shift && vk == VK_ESCAPE &&
        mp_find_bar_is_open(w->find_bar) && editor_has_focus) {
        mp_find_bar_close(w->find_bar);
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
            w->sidebar_w96 = 330;
            w->mb_hover = -1;
            w->mb_open_idx = -1;
            w->tb_hover = TB_ITEM_NONE;
            w->tb_pressed = TB_ITEM_NONE;
            w->banner_hover = -1;
            w->find_current = -1;
            mp_find_result_init(&w->find_res);
            mp_fonts_init(&w->fonts, w->dpi, w->zoom_pct);
            w->workbook = mp_workbook_create();
            w->doc_name = mp_strdup("Untitled");

            /* Custom dark/light client-area menu bar (zero system HMENU!) */
            w->hwnd_menubar = CreateWindowExW(
                0, MP_MENUBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 100, mp_os_scale(24, w->dpi), hwnd, NULL, g_app.hinst, w);

            w->hwnd_toolbar = CreateWindowExW(
                0, MP_TOOLBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 100, 43, hwnd, NULL, g_app.hinst, w);
            w->hwnd_status = CreateWindowExW(
                0, MP_STATUS_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 100, 28, hwnd, NULL, g_app.hinst, w);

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
            ecbs.on_send_to_calc = cb_editor_send_to_calc;
            ecbs.on_eval_inline = cb_editor_eval_inline;
            ecbs.on_send_to_sheet = cb_editor_send_to_sheet;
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

            /* Floating left-edge resize strip (hidden until Calc or Sheet opens) */
            w->hwnd_splitter = CreateWindowExW(
                WS_EX_TRANSPARENT, MP_SPLITTER_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS,
                0, 0, 5, 100, hwnd, NULL, g_app.hinst, w);

            /* Independent upper-right #calc-tab and lower-right #sheet-tab (31x34 dp) */
            w->hwnd_calc_tab = CreateWindowExW(
                0, MP_TAB_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 31, 34, hwnd, NULL, g_app.hinst, w);
            w->hwnd_sheet_tab = CreateWindowExW(
                0, MP_TAB_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                0, 0, 31, 34, hwnd, NULL, g_app.hinst, w);

            w->hwnd_banner = CreateWindowExW(
                0, MP_BANNER_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS,
                0, 0, 100, 36, hwnd, NULL, g_app.hinst, w);
            w->hwnd_toast = CreateWindowExW(
                0, MP_TOAST_CLASS, L"", WS_CHILD | WS_CLIPSIBLINGS,
                0, 0, 240, 28, hwnd, NULL, g_app.hinst, w);

            tt_init_window(w);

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
        case WM_GETMINMAXINFO: {
            MINMAXINFO *mmi = (MINMAXINFO *)lParam;
            if (mmi) {
                UINT dpi = mp_os_get_dpi(hwnd);
                int mb_h = mp_os_scale(24, dpi);
                RECT r = { 0, 0, mp_os_scale(600, dpi), mp_os_scale(420, dpi) + mb_h };
                DWORD style   = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
                DWORD exstyle = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if (style == 0) style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
                AdjustWindowRectEx(&r, style, FALSE, exstyle);
                mmi->ptMinTrackSize.x = r.right - r.left;
                mmi->ptMinTrackSize.y = r.bottom - r.top;
                return 0;
            }
            break;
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
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETFOCUS:
            if (w && w->editor) SetFocus(mp_editor_hwnd(w->editor));
            return 0;
        case WM_SYSCHAR:
            /* Suppress default Windows system-menu beep on Alt+key when no HMENU exists (keep Alt+Space) */
            if (wParam != VK_SPACE && (lParam & (1L << 29)) != 0) {
                return 0;
            }
            break;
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
                if (w->hwnd_tooltip) {
                    DestroyWindow(w->hwnd_tooltip);
                    w->hwnd_tooltip = NULL;
                }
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
    int ww = mp_os_scale(1120, dpi);
    int wh = mp_os_scale(790, dpi);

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

    static const struct { const wchar_t *name; WNDPROC proc; LPCWSTR cursor; UINT style; } SUBS[] = {
        { MP_MENUBAR_CLASS,  menubar_wndproc,    (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW },
        { MP_POPUP_CLASS,    popup_wndproc,      (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW },
        { MP_TOOLBAR_CLASS,  toolbar_wndproc,    (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW },
        { MP_STATUS_CLASS,   status_wndproc,     (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW },
        { MP_TAB_CLASS,      ribbon_tab_wndproc, (LPCWSTR)IDC_HAND,   CS_HREDRAW | CS_VREDRAW },
        { MP_SPLITTER_CLASS, splitter_wndproc,   (LPCWSTR)IDC_SIZEWE, CS_HREDRAW | CS_VREDRAW },
        { MP_BANNER_CLASS,   banner_wndproc,     (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW },
        { MP_TOAST_CLASS,    toast_wndproc,      (LPCWSTR)IDC_ARROW,  CS_HREDRAW | CS_VREDRAW },
    };
    for (size_t i = 0; i < sizeof(SUBS) / sizeof(SUBS[0]); i++) {
        WNDCLASSEXW sc;
        memset(&sc, 0, sizeof(sc));
        sc.cbSize        = sizeof(sc);
        sc.style         = SUBS[i].style;
        sc.lpfnWndProc   = SUBS[i].proc;
        sc.hInstance     = hinst;
        sc.hCursor       = LoadCursorW(NULL, SUBS[i].cursor);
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
        (void)mp_app_create_window();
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
