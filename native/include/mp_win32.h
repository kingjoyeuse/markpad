#ifndef MP_WIN32_H
#define MP_WIN32_H

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <usp10.h>

#include "mp_base.h"
#include "mp_markdown.h"
#include "mp_workbook.h"
#include "mp_calc.h"
#include "mp_recovery.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * WinXP SP3 (5.01) -> Windows 11 Dynamic OS Compatibility Layer
 * ============================================================================ */

typedef struct {
    bool is_vista_plus;
    bool is_win7_plus;
    bool is_win10_plus;
    bool is_win11_plus;
    bool has_per_monitor_dpi;
    bool has_dark_titlebar;
} MpOsCaps;

/* Call once at process startup BEFORE creating any windows. Dynamically loads
 * Per-Monitor-V2 DPI (Win10+) or System DPI (Vista+) without static imports. */
void mp_os_init(void);
const MpOsCaps *mp_os_caps(void);

/* Returns window DPI (96 on XP/100%, 144 on 150%, 192 on 200%). */
UINT mp_os_get_dpi(HWND hwnd);
int  mp_os_scale(int px96, UINT dpi);

/* Queries Windows AppsUseLightTheme registry key (false => dark, true => light).
 * Always returns light (true) on WinXP/Win7 where the key does not exist. */
bool mp_os_system_prefers_dark(void);

/* Dynamically applies DWMWA_USE_IMMERSIVE_DARK_MODE on Win10 1809+ / Win11.
 * Safe no-op on WinXP/Win7/Win8. */
void mp_os_apply_dark_titlebar(HWND hwnd, bool dark);

/* Dynamically applies uxtheme!SetWindowTheme(DarkMode_Explorer/Explorer) on Win10+.
 * Zero static uxtheme imports; safe no-op on WinXP/Win7/Win8. */
void mp_os_apply_dark_scrollbars(HWND hwnd, bool dark);

/* Returns current executable directory as UTF-16 (no trailing slash). */
bool mp_os_get_exe_dir(wchar_t *out, size_t cap);

/* ============================================================================
 * Theme Palette & DPI-Scaled Font Cache (Light / Dark / System)
 * ============================================================================ */

typedef enum {
    MP_THEME_SYSTEM = 0,
    MP_THEME_LIGHT  = 1,
    MP_THEME_DARK   = 2
} MpThemePref;

typedef struct {
    bool     is_dark;
    COLORREF bg;
    COLORREF chrome;
    COLORREF panel;
    COLORREF surface_subtle;
    COLORREF text;
    COLORREF muted;
    COLORREF line;
    COLORREF line_strong;
    COLORREF accent;
    COLORREF accent_soft;
    COLORREF hover;
    COLORREF selected;
    COLORREF find_match;
    COLORREF find_current;
    COLORREF find_current_ring;
    COLORREF danger;
    COLORREF alert_bg;
    /* Syntax highlighting palette */
    COLORREF syn_comment;
    COLORREF syn_string;
    COLORREF syn_keyword;
    COLORREF syn_number;
    COLORREF syn_type;
    COLORREF syn_func;
    COLORREF syn_tag;
    COLORREF syn_attr;
} MpPalette;

typedef struct {
    UINT  dpi;
    int   zoom_pct; /* 50..300, default 100 */
    HFONT ui;
    HFONT ui_bold;
    HFONT ui_italic;
    HFONT ui_underline;
    HFONT ui_strike;
    HFONT ui_bar;          /* 11.5dp: exact 12px Electron toolbar & menu bar */
    HFONT ui_bar_bold;
    HFONT ui_bar_italic;   /* 11.5dp italic: untitled draft temporary names */
    HFONT ui_small;        /* 10.5dp: exact 11px Electron statusbar & tabs */
    HFONT ui_small_bold;
    HFONT ui_tiny;         /* 10dp: exact 10px Electron statusbar pills/state/size/dates/Ctrl+Tab */
    HFONT body;
    HFONT body_semibold;   /* 600 weight: table headers (th) */
    HFONT body_bold;
    HFONT body_italic;
    HFONT body_bold_italic;
    HFONT body_underline;
    HFONT body_strike;
    HFONT h1;
    HFONT h2;
    HFONT h3;
    HFONT h4;
    HFONT code;
    HFONT code_bold;
    HFONT calc_result;
    HFONT calc_result_compact;
    HFONT sheet_cell;
    HFONT sheet_bold;
    HFONT sheet_italic;
} MpFonts;

void mp_theme_get_palette(MpThemePref pref, MpPalette *out);
void mp_fonts_init(MpFonts *f, UINT dpi, int zoom_pct);
void mp_fonts_free(MpFonts *f);

/* Drawing helpers */
void mp_fill_rect(HDC hdc, const RECT *rc, COLORREF color);
void mp_draw_rect_border(HDC hdc, const RECT *rc, COLORREF color);
void mp_draw_round_rect(HDC hdc, const RECT *rc, int radius, COLORREF fill, COLORREF border);

/* ============================================================================
 * Editor Mode, View Interface & Callbacks (mp_editor_view.c)
 * ============================================================================ */

typedef enum {
    MP_MODE_FORMATTED = 0,
    MP_MODE_RAW       = 1
} MpEditorMode;

typedef enum {
    MP_FMT_BOLD = 1,
    MP_FMT_ITALIC,
    MP_FMT_UNDERLINE,
    MP_FMT_STRIKE,
    MP_FMT_INLINE_CODE,
    MP_FMT_CODE_BLOCK,
    MP_FMT_BULLET_LIST,
    MP_FMT_ORDERED_LIST,
    MP_FMT_TASK_LIST,
    MP_FMT_BLOCKQUOTE,
    MP_FMT_TABLE,
    MP_FMT_HR,
    MP_FMT_HTML_BLOCK,
    MP_FMT_PARAGRAPH,
    MP_FMT_H1,
    MP_FMT_H2,
    MP_FMT_H3,
    MP_FMT_BREAK_LINK
} MpFormatCmd;

typedef struct MpEditorView MpEditorView;

typedef struct {
    void *user_data;
    void (*on_change)(void *user_data);
    void (*on_selection)(void *user_data);
    void (*on_scroll)(void *user_data);
    void (*on_zoom)(void *user_data, int delta_pct);
    void (*on_live_cell_edited)(void *user_data, const char *link_id, const char *new_text);
    void (*on_live_cell_clicked)(void *user_data, const char *link_id);
    void (*on_link_clicked)(void *user_data, const char *href);
    void (*on_toast)(void *user_data, const char *message);
    void (*on_send_to_calc)(void *user_data);
    void (*on_eval_inline)(void *user_data);
    void (*on_send_to_sheet)(void *user_data);
} MpEditorCallbacks;

typedef struct {
    size_t chars;
    size_t words;
    size_t lines;
    size_t caret_line;
    size_t caret_col;
    bool   has_selection;
    size_t sel_chars;
    size_t sel_words;
    size_t sel_lines;
    int    active_heading; /* 0 = paragraph, 1..6 = H1..H6 */
    bool   in_code_block;
    bool   in_link;
    bool   is_bold;
    bool   is_italic;
    bool   is_underline;
    bool   is_strike;
    bool   is_inline_code;
    bool   in_blockquote;
    bool   in_bullet_list;
    bool   in_ordered_list;
    bool   in_task_list;
    bool   in_table;
    bool   can_undo;
    bool   can_redo;
} MpEditorStatus;

/* Register Win32 window class for the editor canvas. */
bool          mp_editor_register_class(HINSTANCE hinst);
MpEditorView *mp_editor_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                               const MpFonts *fonts, const MpEditorCallbacks *cbs);
void          mp_editor_destroy(MpEditorView *ed);
HWND          mp_editor_hwnd(const MpEditorView *ed);
void          mp_editor_set_theme(MpEditorView *ed, const MpPalette *pal, const MpFonts *fonts);

/* Document loading & mode control (loading closes undo group so first Undo never wipes load). */
bool          mp_editor_set_body(MpEditorView *ed, const char *utf8, size_t len, MpEditorMode mode);
MpEditorMode  mp_editor_mode(const MpEditorView *ed);
bool          mp_editor_switch_mode(MpEditorView *ed, MpEditorMode mode);
bool          mp_editor_word_wrap(const MpEditorView *ed);
void          mp_editor_set_word_wrap(MpEditorView *ed, bool wrap);
bool          mp_editor_has_bom(const MpEditorView *ed);
bool          mp_editor_use_crlf(const MpEditorView *ed);
int           mp_editor_scrollbar_width(const MpEditorView *ed);

/* Returns current Markdown body (preserving BOM & CRLF). Caller frees via free(). */
char         *mp_editor_get_body(MpEditorView *ed, size_t *out_len);
size_t        mp_editor_get_body_byte_len(const MpEditorView *ed);
void          mp_editor_get_status(const MpEditorView *ed, MpEditorStatus *out);

/* Selection & insertion (remembered caret/selection preserved even when sidebars are focused!). */
char         *mp_editor_get_selection_text(const MpEditorView *ed, size_t *out_len);
bool          mp_editor_get_selection_range(const MpEditorView *ed, size_t *out_from, size_t *out_to);
void          mp_editor_select_range(MpEditorView *ed, size_t from, size_t to, bool scroll_to_center);
bool          mp_editor_insert_text(MpEditorView *ed, const char *utf8, size_t len, bool append_after_sel);
bool          mp_editor_apply_link(MpEditorView *ed, const char *label, const char *href);
bool          mp_editor_get_link_at_caret(const MpEditorView *ed, char **out_label, char **out_href);
bool          mp_editor_update_live_link_text(MpEditorView *ed, const char *link_id, const char *display_text);

/* Editing, Formatting & Clipboard */
void          mp_editor_undo(MpEditorView *ed);
void          mp_editor_redo(MpEditorView *ed);
void          mp_editor_select_all(MpEditorView *ed);
void          mp_editor_copy(MpEditorView *ed);
void          mp_editor_cut(MpEditorView *ed);
void          mp_editor_paste(MpEditorView *ed);
void          mp_editor_format(MpEditorView *ed, MpFormatCmd cmd);

/* Find & Replace Highlighting (strictly 0 overhead when match_count == 0). */
bool          mp_editor_find_matches(const MpEditorView *ed, const char *query, size_t query_len,
                                     const MpFindOptions *opts, MpFindResult *out);
void          mp_editor_set_find_highlights(MpEditorView *ed, const MpFindMatch *matches,
                                            size_t match_count, int current_index);
bool          mp_editor_replace_range(MpEditorView *ed, size_t from, size_t to,
                                      const char *replacement, size_t rep_len);
size_t        mp_editor_replace_all(MpEditorView *ed, const MpFindMatch *matches,
                                    size_t match_count, const char *replacement, size_t rep_len);

/* ============================================================================
 * Find & Replace Bar (mp_find_bar.c)
 * ============================================================================ */

typedef struct MpFindBar MpFindBar;

typedef struct {
    void *user_data;
    void (*on_query_changed)(void *user_data, const char *query, const MpFindOptions *opts);
    void (*on_step)(void *user_data, int direction);
    void (*on_replace_one)(void *user_data, const char *replacement);
    void (*on_replace_all)(void *user_data, const char *replacement);
    void (*on_close)(void *user_data);
} MpFindBarCallbacks;

bool       mp_find_bar_register_class(HINSTANCE hinst);
MpFindBar *mp_find_bar_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                              const MpFonts *fonts, const MpFindBarCallbacks *cbs);
void       mp_find_bar_destroy(MpFindBar *fb);
HWND       mp_find_bar_hwnd(const MpFindBar *fb);
void       mp_find_bar_set_theme(MpFindBar *fb, const MpPalette *pal, const MpFonts *fonts);
void       mp_find_bar_open(MpFindBar *fb, bool show_replace, const char *prefill_utf8);
void       mp_find_bar_close(MpFindBar *fb);
bool       mp_find_bar_is_open(const MpFindBar *fb);
int        mp_find_bar_height(const MpFindBar *fb, UINT dpi);
void       mp_find_bar_set_count(MpFindBar *fb, const char *text, bool is_error);
void       mp_find_bar_get_state(const MpFindBar *fb, char **out_query, char **out_replace, MpFindOptions *out_opts);

/* ============================================================================
 * Sidebars (Calculator & Spreadsheet — stubbed in Phase 2, full in Phase 3)
 * ============================================================================ */

typedef struct MpCalcPane  MpCalcPane;
typedef struct MpSheetPane MpSheetPane;

typedef struct {
    void *user_data;
    void (*on_insert_result)(void *user_data, const char *formatted_utf8);
    void (*on_toast)(void *user_data, const char *message);
    void (*on_focus_editor)(void *user_data);
} MpCalcPaneCallbacks;

typedef struct {
    void *user_data;
    void (*on_workbook_changed)(void *user_data);
    void (*on_insert_linked)(void *user_data);
    void (*on_toast)(void *user_data, const char *message);
    void (*on_focus_editor)(void *user_data);
} MpSheetPaneCallbacks;

bool         mp_calc_pane_register_class(HINSTANCE hinst);
MpCalcPane  *mp_calc_pane_create(HWND parent, HINSTANCE hinst, const MpPalette *pal,
                                 const MpFonts *fonts, const MpCalcPaneCallbacks *cbs);
void         mp_calc_pane_destroy(MpCalcPane *cp);
HWND         mp_calc_pane_hwnd(const MpCalcPane *cp);
void         mp_calc_pane_set_theme(MpCalcPane *cp, const MpPalette *pal, const MpFonts *fonts);
bool         mp_calc_pane_receive(MpCalcPane *cp, const char *expr_utf8);
bool         mp_calc_pane_insert_result(MpCalcPane *cp);
bool         mp_calc_pane_eval_inline(MpCalcPane *cp, const char *expr_utf8, char *out_append, size_t cap);
void         mp_calc_pane_reset(MpCalcPane *cp);
void         mp_calc_pane_focus(MpCalcPane *cp);

bool         mp_sheet_pane_register_class(HINSTANCE hinst);
MpSheetPane *mp_sheet_pane_create(HWND parent, HINSTANCE hinst, MpWorkbook *wb,
                                  const MpPalette *pal, const MpFonts *fonts,
                                  const MpSheetPaneCallbacks *cbs);
void         mp_sheet_pane_destroy(MpSheetPane *sp);
HWND         mp_sheet_pane_hwnd(const MpSheetPane *sp);
void         mp_sheet_pane_set_theme(MpSheetPane *sp, const MpPalette *pal, const MpFonts *fonts);
void         mp_sheet_pane_set_workbook(MpSheetPane *sp, MpWorkbook *wb);
MpWorkbook  *mp_sheet_pane_workbook(MpSheetPane *sp);
bool         mp_sheet_pane_commit_editing(MpSheetPane *sp);
void         mp_sheet_pane_receive_text(MpSheetPane *sp, const char *text_utf8);
void         mp_sheet_pane_refresh(MpSheetPane *sp);
void         mp_sheet_pane_focus(MpSheetPane *sp);
bool         mp_sheet_pane_has_focus(const MpSheetPane *sp);
void         mp_sheet_pane_undo(MpSheetPane *sp);
void         mp_sheet_pane_redo(MpSheetPane *sp);
void         mp_sheet_pane_copy(MpSheetPane *sp);
void         mp_sheet_pane_cut(MpSheetPane *sp);
void         mp_sheet_pane_paste(MpSheetPane *sp);
void         mp_sheet_pane_select_all(MpSheetPane *sp);
bool         mp_sheet_pane_select_linked_cell(MpSheetPane *sp, const char *link_id);
bool         mp_sheet_pane_get_selection_spec(MpSheetPane *sp, MpBuf *out_markdown, bool *out_is_table);

/* ============================================================================
 * Native Dialogs (mp_dialogs.c)
 * ============================================================================ */

bool mp_dialog_open_file(HWND owner, wchar_t out_path[MP_RECOVERY_MAX_PATH]);
bool mp_dialog_save_file(HWND owner, const wchar_t *suggested_name, wchar_t out_path[MP_RECOVERY_MAX_PATH]);
bool mp_dialog_edit_link(HWND owner, const MpPalette *pal, const MpFonts *fonts,
                         const char *init_label, const char *init_href,
                         bool label_readonly, char **out_label, char **out_href);
void mp_dialog_show_help(HWND owner, const MpPalette *pal, const MpFonts *fonts);
void mp_dialog_show_about(HWND owner, const MpPalette *pal, const MpFonts *fonts);

typedef enum {
    MP_CONFLICT_CANCEL    = 0,
    MP_CONFLICT_OVERWRITE = 1,
    MP_CONFLICT_SAVE_COPY = 2
} MpConflictChoice;

MpConflictChoice mp_dialog_external_conflict(HWND owner, const MpPalette *pal, const MpFonts *fonts,
                                             const char *file_name);

/* Resource IDs */
#define IDI_MARKPAD_APP 101

/* Custom window messages */
#define WM_MP_APP_OPEN_ARGS (WM_APP + 10)

#ifdef __cplusplus
}
#endif

#endif /* MP_WIN32_H */
