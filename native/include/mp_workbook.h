#ifndef MP_WORKBOOK_H
#define MP_WORKBOOK_H

#include "mp_base.h"
#include "mp_calc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Workbook Limits & Constants
 * ============================================================================ */

#define MP_WB_MAX_ROWS           1048576
#define MP_WB_MAX_COLS           16384
#define MP_WB_MAX_SHEETS         128
#define MP_WB_MAX_STORED_CELLS   100000
#define MP_WB_MAX_RANGE_CELLS    100000
#define MP_WB_MAX_REF_DEPTH      200
#define MP_WB_MAX_LINKED_CELLS   10000
#define MP_WB_MAX_EXPORTED_CELLS 100000
#define MP_WB_MAX_META_BYTES     30000000

/* ============================================================================
 * Sparse Workbook Data Structures
 * ============================================================================ */

typedef struct {
    int32_t row; /* 0-based: 0 .. MP_WB_MAX_ROWS - 1 */
    int32_t col; /* 0-based: 0 .. MP_WB_MAX_COLS - 1 */
} MpCellCoord;

typedef struct {
    uint64_t key;   /* ((uint64_t)row << 20) | (uint64_t)col; UINT64_MAX empty, UINT64_MAX-1 tombstone */
    int32_t  row;
    int32_t  col;
    char    *input; /* owned NUL-terminated raw cell string */
    size_t   len;
} MpCellSlot;

typedef struct {
    uint32_t index;
    double   size;
} MpDimEntry;

typedef struct {
    char       *id;
    char       *name;

    MpCellSlot *slots;
    size_t      slot_cap;
    size_t      cell_count;
    size_t      slot_used;

    MpDimEntry *col_widths;
    size_t      col_width_count;
    size_t      col_width_cap;
    MpDimEntry *row_heights;
    size_t      row_height_count;
    size_t      row_height_cap;

    bool        has_default_col_width;
    double      default_col_width;
    bool        has_default_row_height;
    double      default_row_height;
} MpSheet;

typedef struct {
    char *id;
    char *sheet_id;
    char *address;   /* NULL if deleted target (#REF!) */
    char *last_text;
} MpLinkedCell;

typedef struct {
    int           version; /* 1 */
    MpSheet     **sheets;
    size_t        sheet_count;
    size_t        sheet_cap;
    char         *active_sheet_id;
    MpLinkedCell *linked_cells;
    size_t        linked_count;
    size_t        linked_cap;
} MpWorkbook;

/* ============================================================================
 * Address & Formula Reference Helpers
 * ============================================================================ */

bool mp_column_name(int32_t col, char out[8]);
bool mp_parse_cell_address(const char *addr, size_t len, MpCellCoord *out);
bool mp_format_cell_address(int32_t row, int32_t col, char out[16]);

/* Excel F4 lock cycle: A1 -> $A$1 -> A$1 -> $A1 -> A1 */
bool mp_cycle_reference_locks(const char *ref, char out[20]);

/* Locate A1 cell reference token at caret position inside a formula (skipping strings & sheet names). */
bool mp_reference_at_caret(const char *formula, size_t len, size_t caret,
                           size_t *out_start, size_t *out_end);

/* Shift relative cell references by (row_delta, col_delta), preserving $ locks, strings & sheet qualifiers. */
bool mp_shift_formula(const char *formula, int32_t row_delta, int32_t col_delta, MpBuf *out);

/* Rewrite sheet-qualified references when renaming a worksheet (always quotes new name). */
bool mp_rename_sheet_references(const char *formula, const char *old_name,
                                const char *new_name, MpBuf *out);

/* ============================================================================
 * Workbook Lifecycle & Cell/Sheet Operations
 * ============================================================================ */

MpWorkbook *mp_workbook_create(void);
MpWorkbook *mp_workbook_clone(const MpWorkbook *wb);
void        mp_workbook_free(MpWorkbook *wb);

MpSheet    *mp_workbook_add_sheet(MpWorkbook *wb, const char *id, const char *name);
MpSheet    *mp_workbook_find_sheet(const MpWorkbook *wb, const char *id_or_name);
MpSheet    *mp_workbook_find_sheet_by_id(const MpWorkbook *wb, const char *id);

bool        mp_workbook_set_cell(MpWorkbook *wb, const char *sheet_id, const char *address,
                                 const char *input, MpErrCode *out_err);
const char *mp_sheet_get_input(const MpSheet *sheet, int32_t row, int32_t col);
const char *mp_workbook_get_input(const MpWorkbook *wb, const char *sheet_id, const char *address);
void        mp_sheet_bounds(const MpSheet *sheet, int32_t *out_rows, int32_t *out_cols);
bool        mp_workbook_has_content(const MpWorkbook *wb);

bool        mp_sheet_set_col_width(MpSheet *sheet, uint32_t col, double width);
bool        mp_sheet_set_row_height(MpSheet *sheet, uint32_t row, double height);
bool        mp_workbook_set_linked_cell(MpWorkbook *wb, const char *id, const char *sheet_id,
                                        const char *address, const char *last_text);

/* ============================================================================
 * Tarjan Cycle-Safe Evaluator
 * ============================================================================ */

typedef struct MpWbEval MpWbEval;

MpWbEval *mp_workbook_eval_create(const MpWorkbook *wb);
void      mp_workbook_eval_free(MpWbEval *ev);

/* Evaluates a cell in an existing evaluator context (memoizing values and non-cycle errors).
 * Untouched blank cells return MP_VAL_STRING("") at this external API. */
MpVal     mp_workbook_eval_context(MpWbEval *ev, const char *sheet_id, const char *address);

/* One-shot cell evaluation helper. */
MpVal     mp_workbook_eval_cell(const MpWorkbook *wb, const char *sheet_id, const char *address);

/* ============================================================================
 * Structural Worksheet Axis Operations
 * ============================================================================ */

typedef enum {
    MP_AXIS_ROW = 0,
    MP_AXIS_COL = 1
} MpAxis;

/* Transactional insert/delete of rows or columns. Returns a new workbook or NULL on error. */
MpWorkbook *mp_workbook_edit_axis(const MpWorkbook *wb, const char *sheet_id,
                                  MpAxis axis, int32_t index, int32_t count, bool remove);

/* ============================================================================
 * CommonMark Fence Helpers & Live Linked Cells
 * ============================================================================ */

bool mp_wb_is_fence_open(const char *line, size_t len, char *out_ch, size_t *out_count);
bool mp_wb_is_fence_close(const char *line, size_t len, char fence_ch, size_t fence_count);

typedef struct {
    char   id[84];
    size_t from; /* byte offset of label start in source */
    size_t to;   /* byte offset of label end in source */
    char  *text; /* decoded label text */
} MpRawCellLink;

bool mp_find_raw_cell_links(const char *source, size_t len,
                            MpRawCellLink **out_links, size_t *out_count);
void mp_raw_cell_links_free(MpRawCellLink *links, size_t count);
bool mp_prune_orphaned_linked_cells(MpWorkbook *wb, const char *body, size_t body_len);
bool mp_escape_linked_text(const char *text, size_t len, MpBuf *out);
bool mp_unescape_linked_text(const char *label, size_t len, MpBuf *out);

/* ============================================================================
 * Wire-Compatible v1/v2 Markdown Workbook Codec
 * ============================================================================ */

typedef struct {
    char       *body;
    size_t      body_len;
    MpWorkbook *workbook;
    char       *warning; /* NULL when no warning */
} MpDocParseResult;

void mp_doc_parse_result_free(MpDocParseResult *res);

/* Parses trailing Markpad v1/v2 workbook section with conflict & fence safety. */
bool mp_doc_parse_workbook(const char *input, size_t len, MpDocParseResult *out);

/* Serializes body + workbook into Markdown (use_crlf: -1 = auto, 0 = LF, 1 = CRLF). */
bool mp_doc_serialize_workbook(const char *body, size_t body_len,
                               const MpWorkbook *wb, int use_crlf, MpBuf *out);

/* Fast raw slice helper returning true + byte offset of trailing workbook start. */
bool mp_doc_extract_workbook_slice(const char *source, size_t len, size_t *out_start_offset);

/* ============================================================================
 * Smart RFC-4180 CSV & TSV Paste Parser
 * ============================================================================ */

typedef struct {
    char  **cells;
    size_t  count;
} MpDelimitedRow;

typedef struct {
    MpDelimitedRow *rows;
    size_t          row_count;
} MpDelimitedTable;

bool mp_parse_delimited_table(const char *text, size_t len, MpDelimitedTable *out);
void mp_delimited_table_free(MpDelimitedTable *tbl);

#ifdef __cplusplus
}
#endif

#endif /* MP_WORKBOOK_H */
