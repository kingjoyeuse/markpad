#ifndef MP_CALC_H
#define MP_CALC_H

#include "mp_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Bounded Expression & Calculator Limits
 * ============================================================================ */

#define MP_MAX_EXPR_LEN       20000
#define MP_MAX_NODES          10000
#define MP_MAX_DEPTH          128
#define MP_MAX_TEXT_LEN       100000
#define MP_MAX_WILDCARD_STEPS 2000000
#define MP_CALC_HISTORY_MAX   50

/* ============================================================================
 * Formula Error Codes & Typed Values (MpVal)
 * ============================================================================ */

typedef enum {
    MP_ERR_NONE = 0,
    MP_ERR_DIV0,   /* #DIV/0! */
    MP_ERR_VALUE,  /* #VALUE! */
    MP_ERR_REF,    /* #REF!   */
    MP_ERR_NAME,   /* #NAME?  */
    MP_ERR_NUM,    /* #NUM!   */
    MP_ERR_NA,     /* #N/A    */
    MP_ERR_CYCLE,  /* #CYCLE! */
    MP_ERR_ERROR   /* #ERROR! */
} MpErrCode;

typedef enum {
    MP_VAL_EMPTY = 0, /* Untouched blank cell (internal JS null semantics) */
    MP_VAL_NUMBER,
    MP_VAL_STRING,
    MP_VAL_BOOL,
    MP_VAL_ERROR,
    MP_VAL_RANGE      /* 1D flat or 2D rows x cols matrix */
} MpValType;

typedef struct MpVal MpVal;

typedef struct {
    size_t rows;
    size_t cols;
    MpVal *items; /* row-major, count = rows * cols */
} MpValRange;

struct MpVal {
    MpValType type;
    union {
        double     num;
        bool       b;
        MpErrCode  err;
        struct { char *ptr; size_t len; } str;
        MpValRange range;
    } u;
};

/* Error code string helpers */
const char *mp_err_str(MpErrCode code);
MpErrCode   mp_err_from_str(const char *s, size_t len);

/* MpVal constructors / lifecycle */
MpVal mp_val_empty(void);
MpVal mp_val_number(double v);
MpVal mp_val_bool(bool b);
MpVal mp_val_error(MpErrCode err);
MpVal mp_val_string(const char *s, size_t len);
MpVal mp_val_cstr(const char *s);
MpVal mp_val_range_alloc(size_t rows, size_t cols);
MpVal mp_val_clone(const MpVal *v);
void  mp_val_free(MpVal *v);
bool  mp_val_is_error(const MpVal *v);

/* ============================================================================
 * Number Formatting, Parsing & Unicode Helpers
 * ============================================================================ */

/* Formats double matching JS formatNumber:
 * 0/-0 -> "0", safe integer -> exact integer digits, float -> 15 sig figs, non-finite -> "#NUM!". */
bool mp_format_number(double v, char *out, size_t out_cap);

/* Formats any MpVal into MpBuf (EMPTY -> "", BOOL -> "TRUE"/"FALSE", ERROR -> "#..."). */
bool mp_val_format(const MpVal *v, MpBuf *out);

/* Parses a complete numeric literal: currency symbols (\p{Sc}), valid thousands grouping,
 * accounting negatives ($5) -> -5, percents 10% -> 0.1, scientific notation. */
bool mp_parse_number_literal(const char *input, size_t len, double *out_val);

/* Unicode classification helpers shared with workbook/CSV modules */
bool     mp_is_currency_cp(uint32_t cp);
bool     mp_is_letter_cp(uint32_t cp);
uint32_t mp_cp_tolower(uint32_t cp);
uint32_t mp_cp_toupper(uint32_t cp);

/* ============================================================================
 * Bounded Expression Evaluator (50+ Excel Functions)
 * ============================================================================ */

typedef struct MpEvalCtx {
    void *user;
    /* Resolve single cell ref (e.g. "A1", optional sheet_name). Return MP_VAL_EMPTY for blank. */
    MpVal (*resolve_ref)(void *user, const char *ref, const char *sheet_name);
    /* Resolve range as flat 1D MP_VAL_RANGE (or MP_VAL_ERROR). */
    MpVal (*resolve_range)(void *user, const char *start_ref, const char *end_ref, const char *sheet_name);
    /* Resolve range as 2D rows x cols MP_VAL_RANGE (non-#CYCLE! errors stored as cell items). */
    MpVal (*resolve_range_matrix)(void *user, const char *start_ref, const char *end_ref, const char *sheet_name);
    /* Resolve named variable (uppercase). Return true if found, false -> #NAME?. */
    bool  (*resolve_var)(void *user, const char *name_upper, MpVal *out);
} MpEvalCtx;

/* Evaluates an expression or "=formula". Never executes code; strictly bounded. */
MpVal mp_eval_expr(const char *input, size_t len, const MpEvalCtx *ctx);

/* ============================================================================
 * Transient Calculator Session (Variables, History Ring, 7-Category Units)
 * ============================================================================ */

typedef struct {
    char  *name;   /* lowercase variable name */
    double value;
} MpCalcVar;

typedef struct {
    MpCalcVar *vars;
    size_t     var_count;
    size_t     var_cap;
    char      *history[MP_CALC_HISTORY_MAX];
    size_t     history_count;
    int        history_index; /* -1 when not browsing history */
    char      *history_draft;
} MpCalcState;

typedef struct {
    bool   valid;
    bool   is_equation;
    bool   has_assigned;
    double value;
    char   formatted[128];
    char   unit[16];
    char   assigned_name[40];
    double assigned_value;
    char   error[128];
} MpCalcResult;

void mp_calc_init(MpCalcState *calc);
void mp_calc_free(MpCalcState *calc);
bool mp_calc_set_var(MpCalcState *calc, const char *name, double value);
bool mp_calc_get_var(const MpCalcState *calc, const char *name, double *out_val);
void mp_calc_clear_vars(MpCalcState *calc);

/* Evaluates calculator input. If commit_history is true and result is valid,
 * appends input to the 50-entry history ring, updates `ans`, and commits any `var = expr`. */
bool mp_calc_eval(MpCalcState *calc, const char *input, bool commit_history, MpCalcResult *out);

/* Evaluates an inline selection (Alt+Ctrl+Shift+Right) without mutating calc state. */
bool mp_calc_eval_inline(const MpCalcState *calc, const char *input, MpCalcResult *out);

/* History recall: direction < 0 recalls older (Up), direction > 0 recalls newer (Down). */
bool mp_calc_history_recall(MpCalcState *calc, int direction, const char *current_input, MpBuf *out_buf);
void mp_calc_history_reset_nav(MpCalcState *calc);

#ifdef __cplusplus
}
#endif

#endif /* MP_CALC_H */
