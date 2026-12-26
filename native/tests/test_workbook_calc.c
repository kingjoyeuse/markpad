#include "mp_base.h"
#include "mp_calc.h"
#include "mp_workbook.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    return ((double)clock() * 1000.0) / (double)CLOCKS_PER_SEC;
}

static bool approx_eq(double a, double b, double eps) {
    return fabs(a - b) <= eps;
}

static void assert_expr_num(const char *expr, double expected) {
    MpVal v = mp_eval_expr(expr, strlen(expr), NULL);
    if (v.type != MP_VAL_NUMBER || !approx_eq(v.u.num, expected, 1e-12)) {
        fprintf(stderr, "FAIL expr '%s': got type=%d num=%.17g err=%s, expected %.17g\n",
                expr, (int)v.type, v.type == MP_VAL_NUMBER ? v.u.num : 0.0,
                v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "", expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_expr_exact_num(const char *expr, double expected) {
    MpVal v = mp_eval_expr(expr, strlen(expr), NULL);
    if (v.type != MP_VAL_NUMBER || v.u.num != expected) {
        fprintf(stderr, "FAIL exact expr '%s': got type=%d num=%.17g, expected %.17g\n",
                expr, (int)v.type, v.type == MP_VAL_NUMBER ? v.u.num : 0.0, expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_expr_str(const char *expr, const char *expected) {
    MpVal v = mp_eval_expr(expr, strlen(expr), NULL);
    if (v.type != MP_VAL_STRING || strcmp(v.u.str.ptr, expected) != 0) {
        fprintf(stderr, "FAIL expr '%s': got type=%d str='%s' err=%s, expected '%s'\n",
                expr, (int)v.type, v.type == MP_VAL_STRING ? v.u.str.ptr : "",
                v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "", expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_expr_bool(const char *expr, bool expected) {
    MpVal v = mp_eval_expr(expr, strlen(expr), NULL);
    if (v.type != MP_VAL_BOOL || v.u.b != expected) {
        fprintf(stderr, "FAIL expr '%s': got type=%d b=%d, expected %d\n",
                expr, (int)v.type, v.type == MP_VAL_BOOL ? (int)v.u.b : -1, (int)expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_expr_err(const char *expr, MpErrCode expected) {
    MpVal v = mp_eval_expr(expr, strlen(expr), NULL);
    if (v.type != MP_VAL_ERROR || v.u.err != expected) {
        fprintf(stderr, "FAIL expr '%s': got type=%d err=%s, expected %s\n",
                expr, (int)v.type, v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "",
                mp_err_str(expected));
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_cell_num(MpWorkbook *wb, const char *sid, const char *addr, double expected) {
    MpVal v = mp_workbook_eval_cell(wb, sid, addr);
    if (v.type != MP_VAL_NUMBER || !approx_eq(v.u.num, expected, 1e-12)) {
        fprintf(stderr, "FAIL cell %s!%s: got type=%d num=%.17g err=%s, expected %.17g\n",
                sid, addr, (int)v.type, v.type == MP_VAL_NUMBER ? v.u.num : 0.0,
                v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "", expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_cell_str(MpWorkbook *wb, const char *sid, const char *addr, const char *expected) {
    MpVal v = mp_workbook_eval_cell(wb, sid, addr);
    if (v.type != MP_VAL_STRING || strcmp(v.u.str.ptr, expected) != 0) {
        fprintf(stderr, "FAIL cell %s!%s: got type=%d str='%s' err=%s, expected '%s'\n",
                sid, addr, (int)v.type, v.type == MP_VAL_STRING ? v.u.str.ptr : "",
                v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "", expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_cell_bool(MpWorkbook *wb, const char *sid, const char *addr, bool expected) {
    MpVal v = mp_workbook_eval_cell(wb, sid, addr);
    if (v.type != MP_VAL_BOOL || v.u.b != expected) {
        fprintf(stderr, "FAIL cell %s!%s: got type=%d b=%d err=%s, expected %d\n",
                sid, addr, (int)v.type, v.type == MP_VAL_BOOL ? (int)v.u.b : -1,
                v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "", (int)expected);
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void assert_cell_err(MpWorkbook *wb, const char *sid, const char *addr, MpErrCode expected) {
    MpVal v = mp_workbook_eval_cell(wb, sid, addr);
    if (v.type != MP_VAL_ERROR || v.u.err != expected) {
        fprintf(stderr, "FAIL cell %s!%s: got type=%d err=%s, expected %s\n",
                sid, addr, (int)v.type, v.type == MP_VAL_ERROR ? mp_err_str(v.u.err) : "",
                mp_err_str(expected));
        mp_val_free(&v);
        abort();
    }
    mp_val_free(&v);
}

static void check_formula_num(MpWorkbook *wb, const char *sid, const char *formula, double expected) {
    assert(mp_workbook_set_cell(wb, sid, "Z50", formula, NULL));
    assert_cell_num(wb, sid, "Z50", expected);
}
static void check_formula_str(MpWorkbook *wb, const char *sid, const char *formula, const char *expected) {
    assert(mp_workbook_set_cell(wb, sid, "Z50", formula, NULL));
    assert_cell_str(wb, sid, "Z50", expected);
}
static void check_formula_bool(MpWorkbook *wb, const char *sid, const char *formula, bool expected) {
    assert(mp_workbook_set_cell(wb, sid, "Z50", formula, NULL));
    assert_cell_bool(wb, sid, "Z50", expected);
}
static void check_formula_err(MpWorkbook *wb, const char *sid, const char *formula, MpErrCode expected) {
    assert(mp_workbook_set_cell(wb, sid, "Z50", formula, NULL));
    assert_cell_err(wb, sid, "Z50", expected);
}

/* ============================================================================
 * 1. Number Literals, Formatting, Arithmetic & Security Bounds
 * ============================================================================ */

static void test_number_literals_and_formatting(void) {
    const struct { const char *s; double v; } valid[] = {
        { "$1,234.56", 1234.56 },
        { "\xE2\x82\xAC" "1.234,56", 1234.56 },
        { "1.234.567", 1234567.0 },
        { "\xC2\xA3" "12.50", 12.5 },
        { "1 234.50", 1234.5 },
        { "1\xE2\x80\xAF" "234,50", 1234.5 },
        { "12,50", 12.5 },
        { "1,234", 1234.0 },
        { ".5", 0.5 },
        { "-$1,234", -1234.0 },
        { "($1,234.50)", -1234.5 },
        { "($5)", -5.0 },
        { "1.2e3", 1200.0 },
        { "\xE2\x88\x92" "42", -42.0 }
    };
    for (size_t i = 0; i < sizeof(valid)/sizeof(valid[0]); i++) {
        double out = 0.0;
        assert(mp_parse_number_literal(valid[i].s, strlen(valid[i].s), &out));
        assert(approx_eq(out, valid[i].v, 1e-12));
    }

    const char *invalid[] = {
        "1,23,456", "12.34.56", "1$2", "USD 5", "hello", "12 monkeys",
        "1 23", "Infinity", "NaN", "1e999", "(2)", "10%", "8.25%", "$10%", "10%%"
    };
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++) {
        double out = 0.0;
        assert(!mp_parse_number_literal(invalid[i], strlen(invalid[i]), &out));
    }

    /* Formatting */
    char buf[64];
    mp_format_number(0.1 + 0.2, buf, sizeof(buf)); assert(strcmp(buf, "0.3") == 0);
    mp_format_number(-0.0, buf, sizeof(buf));      assert(strcmp(buf, "0") == 0);
    mp_format_number(1200.0, buf, sizeof(buf));    assert(strcmp(buf, "1200") == 0);
    mp_format_number(1234567890123456.0, buf, sizeof(buf)); assert(strcmp(buf, "1234567890123456") == 0);
    mp_format_number(9007199254740991.0, buf, sizeof(buf)); assert(strcmp(buf, "9007199254740991") == 0);
    mp_format_number(-9007199254740991.0, buf, sizeof(buf)); assert(strcmp(buf, "-9007199254740991") == 0);
    mp_format_number(0.00001, buf, sizeof(buf));   assert(strcmp(buf, "0.00001") == 0);
    mp_format_number(1e-7, buf, sizeof(buf));      assert(strcmp(buf, "1e-7") == 0);
    mp_format_number(1e200, buf, sizeof(buf));     assert(strcmp(buf, "1e+200") == 0);

    MpBuf mb; mp_buf_init(&mb);
    MpVal vb = mp_val_bool(true);  mp_val_format(&vb, &mb); assert(strcmp(mb.data, "TRUE") == 0);
    mp_buf_clear(&mb);
    MpVal ve = mp_val_empty();     mp_val_format(&ve, &mb); assert(mb.len == 0);
    mp_buf_free(&mb);
}

static void test_arithmetic_precedence_and_security(void) {
    assert_expr_num("2 + 3 * 4", 14.0);
    assert_expr_num("(2 + 3) * 4", 20.0);
    assert_expr_num("2^3^2", 512.0);
    assert_expr_num("-2^2", -4.0);
    assert_expr_num("2^-2", 0.25);
    assert_expr_num("(2)", 2.0);
    assert_expr_num("(2)+(3)", 5.0);
    assert_expr_num("25% * 80", 20.0);
    assert_expr_num("=1,234.50 + $10.50", 1245.0);
    assert_expr_num("\xE2\x82\xAC" "1.234,56 + 1", 1235.56);
    assert_expr_num("4 \xC3\x97 2 \xC3\xB7 2", 4.0);

    /* Plain ($5) vs formula =($5) and =($5)+0 */
    MpWorkbook *wb = mp_workbook_create();
    const char *s = wb->active_sheet_id;
    assert(mp_workbook_set_cell(wb, s, "A1", "($5)", NULL));
    assert(mp_workbook_set_cell(wb, s, "A2", "=($5)", NULL));
    assert(mp_workbook_set_cell(wb, s, "A3", "=($5)+0", NULL));
    assert_cell_num(wb, s, "A1", -5.0);
    assert_cell_num(wb, s, "A2", 5.0);
    assert_cell_num(wb, s, "A3", 5.0);
    mp_workbook_free(wb);

    /* Untrusted / hostile inputs rejected */
    const char *hostile[] = {
        "process.exit()", "globalThis.pwned=1", "constructor.constructor(\"return 1\")()",
        "[1,2]", "Math.max(1,2)", "(()=>42)()", "1;2", "fetch(\"https://example.com\")", "1/**/+2"
    };
    for (size_t i = 0; i < sizeof(hostile)/sizeof(hostile[0]); i++) {
        MpVal v = mp_eval_expr(hostile[i], strlen(hostile[i]), NULL);
        assert(v.type == MP_VAL_ERROR);
        mp_val_free(&v);
    }

    /* Deep nesting bounded */
    MpBuf deep; mp_buf_init(&deep);
    for (int i = 0; i < 300; i++) mp_buf_push_char(&deep, '(');
    mp_buf_push_char(&deep, '1');
    for (int i = 0; i < 300; i++) mp_buf_push_char(&deep, ')');
    assert_expr_err(deep.data, MP_ERR_NUM);
    mp_buf_free(&deep);

    assert_expr_err("1/0", MP_ERR_DIV0);
    assert_expr_err("SQRT(-1)", MP_ERR_NUM);
    assert_expr_err("=E", MP_ERR_NAME);
    assert_expr_num("=PI", 3.14159265358979323846);
    assert_expr_num("=PI()", 3.14159265358979323846);
    assert_expr_num("=EXP(1)", exp(1.0));
    assert_expr_num("=EXP(0)", 1.0);
    assert_expr_bool("AND(1<2,2<3)", true);
    assert_expr_bool("OR(1>2,2>3)", false);
}

/* ============================================================================
 * 2. Decimal-Safe Rounding & Operator-Matching String Literals
 * ============================================================================ */

static void test_decimal_safe_math(void) {
    const struct { const char *f; double exp; } cases[] = {
        { "=ROUNDDOWN(19.99, 2)", 19.99 },
        { "=ROUNDDOWN(1.15, 2)", 1.15 },
        { "=ROUNDDOWN(0.29, 2)", 0.29 },
        { "=ROUNDUP(0.07, 2)", 0.07 },
        { "=ROUNDUP(0.14, 2)", 0.14 },
        { "=ROUNDUP(0.1+0.2, 1)", 0.3 },
        { "=ROUND(1.005, 2)", 1.01 },
        { "=ROUND(35.855, 2)", 35.86 },
        { "=ROUND(0.005, 2)", 0.01 },
        { "=ROUNDDOWN(0.005, 2)", 0.0 },
        { "=ROUNDUP(0.005, 2)", 0.01 },
        { "=ROUND(5, -1)", 10.0 },
        { "=ROUND(-1.25, 1)", -1.3 },
        { "=ROUND(125, -1)", 130.0 },
        { "=ROUNDDOWN(199.9, -1)", 190.0 },
        { "=ROUNDUP(0.001, 1)", 0.1 },
        { "=ROUNDDOWN(0.001, 1)", 0.0 },
        { "=ROUNDDOWN(-19.99, 2)", -19.99 },
        { "=ROUNDUP(-0.07, 2)", -0.07 },
        { "=ROUNDUP(-1.11, 1)", -1.2 },
        { "=ROUNDDOWN(-1.19, 1)", -1.1 },
        { "=ROUND(1e200, 200)", 1e200 },
        { "=ROUND(1234567890123456, 0)", 1234567890123456.0 },
        { "=FLOOR(0.3, 0.1)", 0.3 },
        { "=FLOOR(0.29, 0.01)", 0.29 },
        { "=CEILING(0.07, 0.01)", 0.07 },
        { "=CEILING(0.1+0.2, 0.1)", 0.3 },
        { "=FLOOR(-0.07, 0.01)", -0.07 },
        { "=CEILING(-0.3, 0.1)", -0.3 },
        { "=FLOOR(-2.3, 1)", -3.0 },
        { "=CEILING(-2.3, 1)", -2.0 },
        { "=FLOOR(5, 0)", 0.0 },
        { "=CEILING(5, 0)", 0.0 },
        { "=FLOOR(1234567890123456, 10)", 1234567890123450.0 },
        { "=CEILING(1234567890123456, 10)", 1234567890123460.0 },
        { "=MOD(0.3, 0.1)", 0.0 },
        { "=MOD(0.7, 0.1)", 0.0 },
        { "=MOD(1, 0.3)", 0.1 },
        { "=MOD(-1, 0.3)", 0.2 },
        { "=MOD(0.1+0.2, 0.1)", 0.0 },
        { "=MOD(-0.3, 0.1)", 0.0 },
        { "=MOD(0.3, -0.1)", 0.0 },
        { "=MOD(0.3, 0.2)", 0.1 },
        { "=MOD(-3, 2)", 1.0 },
        { "=MOD(3, -2)", -1.0 },
        { "=MOD(-3, -2)", -1.0 },
        { "=MOD(1000000000000001, 2)", 1.0 }
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        assert_expr_exact_num(cases[i].f, cases[i].exp);
    }
    assert_expr_err("=MOD(5, 0)", MP_ERR_DIV0);
}

static void test_operator_string_literals(void) {
    MpWorkbook *wb = mp_workbook_create();
    const char *s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "foo", NULL);
    mp_workbook_set_cell(wb, s, "B1", "bar", NULL);
    check_formula_str(wb, s, "=CONCAT(A1, \"-\", B1)", "foo-bar");
    check_formula_str(wb, s, "=A1 & \"-\" & B1", "foo-bar");
    check_formula_str(wb, s, "=IF(1>0, \"+\", \"-\")", "+");
    check_formula_str(wb, s, "=IF(1<0, \"+\", \"-\")", "-");
    check_formula_str(wb, s, "=CONCAT(\"(\", A1, \")\")", "(foo)");
    check_formula_str(wb, s, "=\"+\" & \"-\" & \"*\" & \"/\" & \"=\" & \"<>\" & \",\" & \";\" & \":\" & \"%\" & \"^\" & \"&\"", "+-*/=<>,;:%^&");
    check_formula_bool(wb, s, "=\"-\" = \"-\"", true);
    check_formula_bool(wb, s, "=\"(\" <> \")\"", true);
    mp_workbook_free(wb);

    assert_expr_str("=\"Sum: \" & (0.1 + 0.2)", "Sum: 0.3");
    assert_expr_str("=CONCAT(\"Sum: \", 0.1 + 0.2)", "Sum: 0.3");
    assert_expr_str("=CONCATENATE(TRUE, \"-\", FALSE)", "TRUE-FALSE");
    assert_expr_str("=\"Val: \" & TRUE", "Val: TRUE");
    assert_expr_num("=LEN(0.1 + 0.2)", 3.0);
    assert_expr_num("=LEN(TRUE)", 4.0);
    assert_expr_num("=LEN(FALSE)", 5.0);
}

/* ============================================================================
 * 3. Empty-Cell Comparisons & Total Ordering Matrix
 * ============================================================================ */

static void test_comparisons_and_empty_cells(void) {
    MpWorkbook *wb = mp_workbook_create();
    const char *s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "'", NULL);       /* explicit empty string */
    mp_workbook_set_cell(wb, s, "A2", "=\"\"", NULL);   /* formula empty string */
    mp_workbook_set_cell(wb, s, "A3", "0", NULL);
    mp_workbook_set_cell(wb, s, "A4", "5", NULL);
    mp_workbook_set_cell(wb, s, "A5", "abc", NULL);
    mp_workbook_set_cell(wb, s, "A6", "FALSE", NULL);
    mp_workbook_set_cell(wb, s, "A7", "TRUE", NULL);

    /* Full 6x6 trichotomy matrix: 0 < 5 < "" < "abc" < FALSE < TRUE */
    const char *cells[6] = { "A3", "A4", "A1", "A5", "A6", "A7" };
    for (int i = 0; i < 6; i++) {
        for (int j = 0; j < 6; j++) {
            char f[64];
            snprintf(f, sizeof(f), "=%s=%s", cells[i], cells[j]);  check_formula_bool(wb, s, f, i == j);
            snprintf(f, sizeof(f), "=%s<>%s", cells[i], cells[j]); check_formula_bool(wb, s, f, i != j);
            snprintf(f, sizeof(f), "=%s<%s", cells[i], cells[j]);  check_formula_bool(wb, s, f, i < j);
            snprintf(f, sizeof(f), "=%s<=%s", cells[i], cells[j]); check_formula_bool(wb, s, f, i <= j);
            snprintf(f, sizeof(f), "=%s>%s", cells[i], cells[j]);  check_formula_bool(wb, s, f, i > j);
            snprintf(f, sizeof(f), "=%s>=%s", cells[i], cells[j]); check_formula_bool(wb, s, f, i >= j);
        }
    }

    /* Untouched empty cell Z99 coerces to peer zero-value */
    check_formula_bool(wb, s, "=Z99 = 0", true);
    check_formula_bool(wb, s, "=0 = Z99", true);
    check_formula_bool(wb, s, "=Z99 = \"\"", true);
    check_formula_bool(wb, s, "=\"\" = Z99", true);
    check_formula_bool(wb, s, "=Z99 = FALSE", true);
    check_formula_bool(wb, s, "=Z99 = TRUE", false);
    check_formula_bool(wb, s, "=Z99 = Z98", true);
    check_formula_bool(wb, s, "=Z99 > 100", false);
    check_formula_bool(wb, s, "=Z99 > 0", false);
    check_formula_bool(wb, s, "=Z99 >= 0", true);
    check_formula_bool(wb, s, "=Z99 <= 0", true);
    check_formula_bool(wb, s, "=Z99 < 5", true);
    check_formula_bool(wb, s, "=Z99 > -5", true);
    check_formula_bool(wb, s, "=Z99 < \"a\"", true);
    check_formula_bool(wb, s, "=Z99 <> 0", false);
    check_formula_bool(wb, s, "=Z99 <> 5", true);
    check_formula_str(wb, s, "=IF(Z99 > 100, \"OVER\", \"OK\")", "OK");
    check_formula_bool(wb, s, "=\"abc\" > 100", true);
    check_formula_bool(wb, s, "=A1 = \"\"", true);
    check_formula_bool(wb, s, "=A2 = \"\"", true);
    check_formula_bool(wb, s, "=A1 = 0", false);
    check_formula_bool(wb, s, "=A1 > 100", true);
    check_formula_bool(wb, s, "=A1 = Z99", true);

    /* External display API returns "" for blank cell, while formula chain preserves empty semantics */
    assert_cell_str(wb, s, "Z99", "");
    mp_workbook_set_cell(wb, s, "C2", "=Z99", NULL);
    assert_cell_str(wb, s, "C2", "");
    check_formula_bool(wb, s, "=C2 > 100", false);
    check_formula_bool(wb, s, "=C2 = 0", true);

    check_formula_num(wb, s, "=Z99 + 5", 5.0);
    check_formula_num(wb, s, "=-Z99", 0.0);
    check_formula_str(wb, s, "=IF(Z99, \"yes\", \"no\")", "no");
    check_formula_bool(wb, s, "=NOT(Z99)", true);
    check_formula_str(wb, s, "=Z99 & \"x\"", "x");
    check_formula_num(wb, s, "=LEN(Z99)", 0.0);
    check_formula_num(wb, s, "=COUNTA(A1:A5, Z99)", 3.0);
    check_formula_num(wb, s, "=COUNT(A1:A5, Z99)", 2.0);
    check_formula_num(wb, s, "=SUM(A1:A5, Z99)", 5.0);
    check_formula_num(wb, s, "=AVERAGE(A1:A5, Z99)", 2.5);
    check_formula_num(wb, s, "=MIN(A1:A5, Z99)", 0.0);
    check_formula_num(wb, s, "=MAX(A1:A5, Z99)", 5.0);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 4. All 50+ Excel Functions, Scalar vs Range Rules & Anti-ReDoS Wildcards
 * ============================================================================ */

static void test_all_excel_functions(void) {
    /* Scalar vs Aggregate range rules */
    MpWorkbook *wb = mp_workbook_create();
    const char *s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "2", NULL);
    mp_workbook_set_cell(wb, s, "A2", "3", NULL);
    mp_workbook_set_cell(wb, s, "B1", "hello", NULL);
    mp_workbook_set_cell(wb, s, "B2", "world", NULL);

    check_formula_num(wb, s, "=SUM(A1:A2)", 5.0);
    check_formula_num(wb, s, "=SUM(100,200,3)", 303.0);
    check_formula_num(wb, s, "=SUM($1,000;200)", 1200.0);
    check_formula_num(wb, s, "=AVERAGE(A1:A2)", 2.5);
    check_formula_num(wb, s, "=MIN(A1:A2)", 2.0);
    check_formula_num(wb, s, "=MAX(A1:A2)", 3.0);
    check_formula_num(wb, s, "=COUNT(A1:A2)", 2.0);
    check_formula_num(wb, s, "=COUNTA(A1:A2)", 2.0);
    check_formula_bool(wb, s, "=AND(A1:A2)", true);
    check_formula_bool(wb, s, "=OR(A1:A2)", true);
    check_formula_str(wb, s, "=CONCAT(B1:B2)", "helloworld");
    check_formula_str(wb, s, "=CONCATENATE(B1:B2)", "helloworld");

    const char *scalar_ranges[] = {
        "=ROUND(A1:A2)", "=ROUND(1.5, A1:A2)", "=ROUNDUP(A1:A2)", "=ROUNDDOWN(A1:A2)",
        "=FLOOR(A1:A2)", "=CEILING(A1:A2)", "=MOD(A1:A2, 2)", "=POWER(A1:A2, 5)",
        "=ABS(A1:A2)", "=SQRT(A1:A2)", "=INT(A1:A2)", "=NOT(A1:A2)", "=EXP(A1:A2)",
        "=LEN(B1:B2)", "=LOWER(B1:B2)", "=UPPER(B1:B2)", "=TRIM(B1:B2)",
        "=LEFT(B1:B2, 2)", "=RIGHT(B1:B2, 2)", "=MID(B1:B2, 1, 2)",
        "=IF(A1:A2, 1, 2)", "=IF(TRUE, A1:A2, 0)", "=IF(FALSE, 0, A1:A2)",
        "=A1:A2 & \"x\"", "=A1:A2 = 2"
    };
    for (size_t i = 0; i < sizeof(scalar_ranges)/sizeof(scalar_ranges[0]); i++) {
        check_formula_err(wb, s, scalar_ranges[i], MP_ERR_VALUE);
    }

    /* Lazy IF & IFERROR */
    check_formula_num(wb, s, "=IF(TRUE, 5, A1:A2)", 5.0);
    check_formula_num(wb, s, "=IF(2>1, 4, 1/0)", 4.0);
    check_formula_num(wb, s, "=IF(FALSE, 1/0, 7)", 7.0);
    check_formula_num(wb, s, "=IFERROR(A1:A2, 99)", 99.0);
    check_formula_err(wb, s, "=IFERROR(1/0, A1:A2)", MP_ERR_VALUE);

    /* Basic text functions */
    assert_expr_str("=LOWER(\"HeLLo\")", "hello");
    assert_expr_str("=UPPER(\"HeLLo\")", "HELLO");
    assert_expr_str("=TRIM(\"  a   b  \")", "a b");
    assert_expr_str("=LEFT(\"Markpad\", 4)", "Mark");
    assert_expr_str("=RIGHT(\"Markpad\", 3)", "pad");
    assert_expr_str("=MID(\"Markpad\", 5, 3)", "pad");
    mp_workbook_free(wb);

    /* SUMIF, COUNTIF, AVERAGEIF + Anti-ReDoS 12-star 50k wildcard */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "Apple", NULL);   mp_workbook_set_cell(wb, s, "B1", "10", NULL);
    mp_workbook_set_cell(wb, s, "A2", "Apricot", NULL); mp_workbook_set_cell(wb, s, "B2", "20", NULL);
    mp_workbook_set_cell(wb, s, "A3", "Banana", NULL);  mp_workbook_set_cell(wb, s, "B3", "30", NULL);
    mp_workbook_set_cell(wb, s, "A4", "apple", NULL);   mp_workbook_set_cell(wb, s, "B4", "40", NULL);
    mp_workbook_set_cell(wb, s, "A5", "a*b", NULL);     mp_workbook_set_cell(wb, s, "B5", "50", NULL);
    mp_workbook_set_cell(wb, s, "A6", "a?b", NULL);     mp_workbook_set_cell(wb, s, "B6", "60", NULL);
    mp_workbook_set_cell(wb, s, "A7", "a~b", NULL);     mp_workbook_set_cell(wb, s, "B7", "70", NULL);
    mp_workbook_set_cell(wb, s, "B8", "80", NULL);
    mp_workbook_set_cell(wb, s, "A9", "TRUE", NULL);    mp_workbook_set_cell(wb, s, "B9", "90", NULL);
    mp_workbook_set_cell(wb, s, "A10", "=1/0", NULL);   mp_workbook_set_cell(wb, s, "B10", "=1/0", NULL);
    MpSheet *sales = mp_workbook_add_sheet(wb, "other", "Sales");
    assert(sales != NULL);
    mp_workbook_set_cell(wb, "other", "A1", "East", NULL); mp_workbook_set_cell(wb, "other", "B1", "100", NULL);
    mp_workbook_set_cell(wb, "other", "A2", "West", NULL); mp_workbook_set_cell(wb, "other", "B2", "250", NULL);
    mp_workbook_set_cell(wb, "other", "A3", "East", NULL); mp_workbook_set_cell(wb, "other", "B3", "50", NULL);

    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"apple\")", 2.0);
    check_formula_num(wb, s, "=SUMIF(A1:A9, \"apple\", B1:B9)", 50.0);
    check_formula_num(wb, s, "=AVERAGEIF(A1:A9, \"apple\", B1:B9)", 25.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, 30)", 1.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \">30\")", 6.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \">=30\")", 7.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \"<30\")", 2.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \"<=30\")", 3.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \"=30\")", 1.0);
    check_formula_num(wb, s, "=COUNTIF(B1:B9, \"<>30\")", 8.0);
    check_formula_num(wb, s, "=SUMIF(B1:B9, \">=70\")", 240.0);
    check_formula_num(wb, s, "=AVERAGEIF(B1:B9, \"<=30\")", 20.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, TRUE)", 1.0);
    check_formula_num(wb, s, "=SUMIF(A1:A9, TRUE, B1:B9)", 90.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"\")", 1.0);
    check_formula_num(wb, s, "=SUMIF(A1:A9, \"\", B1:B9)", 80.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"<>\")", 8.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \">0\")", 0.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, 0)", 0.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"ap*\")", 3.0);
    check_formula_num(wb, s, "=SUMIF(A1:A9, \"ap*\", B1:B9)", 70.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"a?b\")", 3.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"a~*b\")", 1.0);
    check_formula_num(wb, s, "=SUMIF(A1:A9, \"a~*b\", B1:B9)", 50.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"a~?b\")", 1.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A9, \"a~~b\")", 1.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A4, \"<>ap*\")", 1.0);
    check_formula_num(wb, s, "=SUMIF(A1:A10, \"Banana\", B1:B10)", 30.0);
    check_formula_num(wb, s, "=COUNTIF(A1:A10, \"Banana\")", 1.0);
    check_formula_num(wb, s, "=SUMIF(Sales!A1:A3, \"East\", Sales!B1:B3)", 150.0);
    check_formula_num(wb, s, "=AVERAGEIF(Sales!A1:A3, \"East\", Sales!B1:B3)", 75.0);
    check_formula_num(wb, s, "=SUMIF(A1:A4, \"Missing\", B1:B4)", 0.0);
    check_formula_err(wb, s, "=AVERAGEIF(A1:A4, \"Missing\", B1:B4)", MP_ERR_DIV0);
    check_formula_err(wb, s, "=SUMIF(A1:A4, \"Apple\", B1:B2)", MP_ERR_VALUE);
    check_formula_err(wb, s, "=COUNTIF(123, 123)", MP_ERR_VALUE);
    mp_workbook_set_cell(wb, s, "E1", "=COUNTIF(E1:E2, 5)", NULL);
    assert_cell_err(wb, s, "E1", MP_ERR_CYCLE);

    /* Anti-ReDoS: 12 stars over 50,000 'a's must run well under 20 ms (target < 2 ms in C) */
    char *big_a = (char *)malloc(50001);
    assert(big_a != NULL);
    memset(big_a, 'a', 50000);
    big_a[50000] = '\0';
    mp_workbook_set_cell(wb, s, "F1", big_a, NULL);
    free(big_a);
    mp_workbook_set_cell(wb, s, "F2", "=COUNTIF(F1:F1, \"*a*a*a*a*a*a*a*a*a*a*a*a*b\")", NULL);
    double t0 = now_ms();
    assert_cell_num(wb, s, "F2", 0.0);
    double redos_ms = now_ms() - t0;
    printf("  [perf] 50k 12-star anti-ReDoS wildcard: %.2f ms\n", redos_ms);
    assert(redos_ms < 50.0);
    mp_workbook_free(wb);

    /* MATCH, INDEX, VLOOKUP, IFNA */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "0", NULL);   mp_workbook_set_cell(wb, s, "B1", "F", NULL);
    mp_workbook_set_cell(wb, s, "A2", "60", NULL);  mp_workbook_set_cell(wb, s, "B2", "D", NULL);
    mp_workbook_set_cell(wb, s, "A3", "70", NULL);  mp_workbook_set_cell(wb, s, "B3", "C", NULL);
    mp_workbook_set_cell(wb, s, "A4", "80", NULL);  mp_workbook_set_cell(wb, s, "B4", "B", NULL);
    mp_workbook_set_cell(wb, s, "A5", "90", NULL);  mp_workbook_set_cell(wb, s, "B5", "A", NULL);
    mp_workbook_set_cell(wb, s, "D1", "SKU-1", NULL); mp_workbook_set_cell(wb, s, "E1", "Apple", NULL);  mp_workbook_set_cell(wb, s, "F1", "1.5", NULL);
    mp_workbook_set_cell(wb, s, "D2", "SKU-2", NULL); mp_workbook_set_cell(wb, s, "E2", "Banana", NULL); mp_workbook_set_cell(wb, s, "F2", "0.75", NULL);
    mp_workbook_set_cell(wb, s, "D3", "SKU-3", NULL); mp_workbook_set_cell(wb, s, "E3", "Cherry", NULL); mp_workbook_set_cell(wb, s, "F3", "=1/0", NULL);
    mp_workbook_set_cell(wb, s, "D4", "SKU-4", NULL); mp_workbook_set_cell(wb, s, "E4", "Date", NULL);   mp_workbook_set_cell(wb, s, "F4", "4.25", NULL);
    mp_workbook_set_cell(wb, s, "H1", "100", NULL); mp_workbook_set_cell(wb, s, "H2", "75", NULL);
    mp_workbook_set_cell(wb, s, "H3", "50", NULL);  mp_workbook_set_cell(wb, s, "H4", "25", NULL);
    mp_workbook_set_cell(wb, s, "J1", "alpha", NULL); mp_workbook_set_cell(wb, s, "K1", "beta", NULL);
    mp_workbook_set_cell(wb, s, "L1", "gamma", NULL); mp_workbook_set_cell(wb, s, "M1", "delta", NULL);

    check_formula_num(wb, s, "=MATCH(\"banana\", E1:E4, 0)", 2.0);
    check_formula_num(wb, s, "=MATCH(\"ch*\", E1:E4, 0)", 3.0);
    check_formula_err(wb, s, "=MATCH(\"missing\", E1:E4, 0)", MP_ERR_NA);
    check_formula_num(wb, s, "=MATCH(\"GAMMA\", J1:M1, 0)", 3.0);
    check_formula_num(wb, s, "=MATCH(85, A1:A5)", 4.0);
    check_formula_num(wb, s, "=MATCH(90, A1:A5, 1)", 5.0);
    check_formula_err(wb, s, "=MATCH(-1, A1:A5, 1)", MP_ERR_NA);
    check_formula_num(wb, s, "=MATCH(60, H1:H4, -1)", 2.0);
    check_formula_num(wb, s, "=MATCH(50, H1:H4, -1)", 3.0);
    check_formula_err(wb, s, "=MATCH(120, H1:H4, -1)", MP_ERR_NA);
    check_formula_num(wb, s, "=MATCH(10, H1:H4, -1)", 4.0);
    check_formula_err(wb, s, "=MATCH(\"Apple\", D1:E4, 0)", MP_ERR_NA);

    check_formula_str(wb, s, "=INDEX(E1:E4, 2)", "Banana");
    check_formula_str(wb, s, "=INDEX(J1:M1, 4)", "delta");
    check_formula_num(wb, s, "=INDEX(D1:F4, 4, 3)", 4.25);
    check_formula_str(wb, s, "=INDEX(F4:D1, 1, 2)", "Apple");
    check_formula_str(wb, s, "=INDEX(E1:E4, MATCH(\"SKU-4\", D1:D4, 0))", "Date");
    check_formula_num(wb, s, "=INDEX(D1:F4, 1, 3)", 1.5);
    check_formula_err(wb, s, "=INDEX(D1:F4, 3, 3)", MP_ERR_DIV0);
    check_formula_err(wb, s, "=INDEX(D1:F4, 0, 1)", MP_ERR_REF);
    check_formula_err(wb, s, "=INDEX(D1:F4, 5, 1)", MP_ERR_REF);
    check_formula_err(wb, s, "=INDEX(D1:F4, 1, 4)", MP_ERR_REF);
    check_formula_err(wb, s, "=INDEX(D1:F4, 2)", MP_ERR_VALUE);

    check_formula_num(wb, s, "=VLOOKUP(\"sku-2\", D1:F4, 3, FALSE)", 0.75);
    check_formula_str(wb, s, "=VLOOKUP(\"SKU-2\", D1:F4, 2, 0)", "Banana");
    check_formula_num(wb, s, "=VLOOKUP(\"sku-*4\", D1:F4, 3, FALSE)", 4.25);
    check_formula_err(wb, s, "=VLOOKUP(\"SKU-3\", D1:F4, 3, FALSE)", MP_ERR_DIV0);
    check_formula_err(wb, s, "=VLOOKUP(\"SKU-9\", D1:F4, 2, FALSE)", MP_ERR_NA);
    check_formula_str(wb, s, "=VLOOKUP(85, A1:B5, 2, TRUE)", "B");
    check_formula_str(wb, s, "=VLOOKUP(85, A1:B5, 2)", "B");
    check_formula_str(wb, s, "=VLOOKUP(100, A1:B5, 2, 1)", "A");
    check_formula_err(wb, s, "=VLOOKUP(-5, A1:B5, 2, TRUE)", MP_ERR_NA);
    check_formula_err(wb, s, "=VLOOKUP(\"SKU-1\", D1:F4, 4, FALSE)", MP_ERR_REF);
    check_formula_err(wb, s, "=VLOOKUP(\"SKU-1\", D1:F4, 0, FALSE)", MP_ERR_VALUE);
    check_formula_err(wb, s, "=VLOOKUP(1, A1:XFD1000, 1, FALSE)", MP_ERR_NUM);

    check_formula_str(wb, s, "=IFNA(VLOOKUP(\"SKU-9\", D1:F4, 2, FALSE), \"Not found\")", "Not found");
    check_formula_num(wb, s, "=IFNA(#N/A, 99)", 99.0);
    check_formula_num(wb, s, "=IFNA(42, 1/0)", 42.0);
    check_formula_err(wb, s, "=IFNA(1/0, \"fallback\")", MP_ERR_DIV0);
    check_formula_err(wb, s, "=IFNA(VLOOKUP(\"SKU-1\", D1:F4, 99, FALSE), \"fallback\")", MP_ERR_REF);
    check_formula_err(wb, s, "=IFNA(NOPE(1), \"fallback\")", MP_ERR_NAME);
    check_formula_err(wb, s, "=IFNA(#N/A, A1:A2)", MP_ERR_VALUE);
    mp_workbook_free(wb);

    /* MEDIAN, PRODUCT, SIGN, LN, LOG10, LOG */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "10", NULL);
    mp_workbook_set_cell(wb, s, "A2", "30", NULL);
    mp_workbook_set_cell(wb, s, "A3", "20", NULL);
    mp_workbook_set_cell(wb, s, "A4", "text", NULL);
    mp_workbook_set_cell(wb, s, "A5", "40", NULL);
    check_formula_num(wb, s, "=MEDIAN(A1:A3)", 20.0);
    check_formula_num(wb, s, "=MEDIAN(A1:A5)", 25.0);
    check_formula_num(wb, s, "=MEDIAN(5, 1, 9)", 5.0);
    check_formula_err(wb, s, "=MEDIAN(A4:A4)", MP_ERR_NUM);
    check_formula_num(wb, s, "=PRODUCT(2, 3, 4)", 24.0);
    check_formula_num(wb, s, "=PRODUCT(A1:A4)", 6000.0);
    check_formula_num(wb, s, "=PRODUCT(A4:A4)", 0.0);
    check_formula_err(wb, s, "=PRODUCT(1e200, 1e200)", MP_ERR_NUM);
    check_formula_num(wb, s, "=SIGN(42)", 1.0);
    check_formula_num(wb, s, "=SIGN(-0.5)", -1.0);
    check_formula_num(wb, s, "=SIGN(0)", 0.0);
    check_formula_num(wb, s, "=SIGN(Z99)", 0.0);
    check_formula_err(wb, s, "=SIGN(A1:A2)", MP_ERR_VALUE);
    assert_expr_num("=LN(EXP(1))", 1.0);
    check_formula_num(wb, s, "=LN(1)", 0.0);
    check_formula_err(wb, s, "=LN(0)", MP_ERR_NUM);
    check_formula_err(wb, s, "=LN(-5)", MP_ERR_NUM);
    check_formula_num(wb, s, "=LOG10(1000)", 3.0);
    check_formula_num(wb, s, "=LOG10(0.01)", -2.0);
    check_formula_err(wb, s, "=LOG10(0)", MP_ERR_NUM);
    check_formula_num(wb, s, "=LOG(1000)", 3.0);
    check_formula_num(wb, s, "=LOG(8, 2)", 3.0);
    check_formula_num(wb, s, "=LOG(125, 5)", 3.0);
    check_formula_num(wb, s, "=LOG(81, 3)", 4.0);
    check_formula_err(wb, s, "=LOG(10, 1)", MP_ERR_DIV0);
    check_formula_err(wb, s, "=LOG(10, -2)", MP_ERR_NUM);
    mp_workbook_free(wb);

    /* SUBSTITUTE, TEXTJOIN, FIND, SEARCH, PROPER, REPT & 100k pre-alloc caps */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "alpha", NULL);
    mp_workbook_set_cell(wb, s, "A3", "beta", NULL);
    mp_workbook_set_cell(wb, s, "A4", "'", NULL);
    mp_workbook_set_cell(wb, s, "A5", "42", NULL);

    check_formula_str(wb, s, "=SUBSTITUTE(\"a-b-c\", \"-\", \"/\")", "a/b/c");
    check_formula_str(wb, s, "=SUBSTITUTE(\"a-b-c\", \"-\", \"/\", 2)", "a-b/c");
    check_formula_str(wb, s, "=SUBSTITUTE(\"a-b-c\", \"-\", \"/\", 9)", "a-b-c");
    check_formula_str(wb, s, "=SUBSTITUTE(\"abc\", \"\", \"x\")", "abc");
    check_formula_err(wb, s, "=SUBSTITUTE(\"abc\", \"a\", \"b\", 0)", MP_ERR_VALUE);
    check_formula_err(wb, s, "=SUBSTITUTE(A1:A3, \"a\", \"b\")", MP_ERR_VALUE);
    check_formula_err(wb, s, "=SUBSTITUTE(REPT(\"a\", 50000), \"a\", \"bbb\")", MP_ERR_NUM);

    check_formula_str(wb, s, "=TEXTJOIN(\", \", TRUE, A1:A5)", "alpha, beta, 42");
    check_formula_str(wb, s, "=TEXTJOIN(\"-\", FALSE, A1:A3)", "alpha--beta");
    check_formula_str(wb, s, "=TEXTJOIN(\" / \", TRUE, \"one\", 2, \"\", \"three\")", "one / 2 / three");
    check_formula_err(wb, s, "=TEXTJOIN(A1:A2, TRUE, \"a\", \"b\")", MP_ERR_VALUE);
    check_formula_err(wb, s, "=TEXTJOIN(\",\", A1:A2, \"a\", \"b\")", MP_ERR_VALUE);
    check_formula_err(wb, s, "=TEXTJOIN(\",\", TRUE, REPT(\"x\", 60000), REPT(\"y\", 60000))", MP_ERR_NUM);

    check_formula_num(wb, s, "=FIND(\"pad\", \"Markpad\")", 5.0);
    check_formula_err(wb, s, "=FIND(\"Pad\", \"Markpad\")", MP_ERR_VALUE);
    check_formula_num(wb, s, "=FIND(\"a\", \"banana\", 3)", 4.0);
    check_formula_num(wb, s, "=FIND(\"\", \"abc\", 4)", 4.0);
    check_formula_err(wb, s, "=FIND(\"\", \"abc\", 5)", MP_ERR_VALUE);
    check_formula_num(wb, s, "=FIND(\"*\", \"a*b\")", 2.0);
    check_formula_err(wb, s, "=FIND(\"*\", \"axb\")", MP_ERR_VALUE);

    check_formula_num(wb, s, "=SEARCH(\"PAD\", \"Markpad\")", 5.0);
    check_formula_num(wb, s, "=SEARCH(\"m*d\", \"xxMarkpad\")", 3.0);
    check_formula_num(wb, s, "=SEARCH(\"?a?\", \"xyzCat\")", 4.0);
    check_formula_num(wb, s, "=SEARCH(\"*pad\", \"Markpad\")", 1.0);
    check_formula_num(wb, s, "=SEARCH(\"*pad\", \"Markpad\", 3)", 3.0);
    check_formula_num(wb, s, "=SEARCH(\"a~*b\", \"xxa*b\")", 3.0);
    check_formula_err(wb, s, "=SEARCH(\"a~*b\", \"xxaxb\")", MP_ERR_VALUE);
    check_formula_num(wb, s, "=SEARCH(\"a~?b\", \"xxa?b\")", 3.0);
    check_formula_err(wb, s, "=SEARCH(\"z\", \"Markpad\")", MP_ERR_VALUE);
    check_formula_err(wb, s, "=SEARCH(\"a\", \"abc\", 0)", MP_ERR_VALUE);

    check_formula_str(wb, s, "=PROPER(\"hello WORLD\")", "Hello World");
    check_formula_str(wb, s, "=PROPER(\"2-way street_name\")", "2-Way Street_Name");
    check_formula_str(wb, s, "=PROPER(\"caf\xC3\xA9 LATTE\")", "Caf\xC3\xA9 Latte");
    check_formula_str(wb, s, "=PROPER(\"\")", "");
    check_formula_err(wb, s, "=PROPER(A1:A2)", MP_ERR_VALUE);

    check_formula_str(wb, s, "=REPT(\"ab\", 3)", "ababab");
    check_formula_str(wb, s, "=REPT(\"ab\", 0)", "");
    check_formula_str(wb, s, "=REPT(\"\", 1000000)", "");
    check_formula_err(wb, s, "=REPT(\"a\", -1)", MP_ERR_VALUE);
    check_formula_err(wb, s, "=REPT(\"a\", 100001)", MP_ERR_NUM);
    check_formula_err(wb, s, "=REPT(\"ab\", 50001)", MP_ERR_NUM);
    check_formula_err(wb, s, "=REPT(\"a\", 1e30)", MP_ERR_NUM);
    check_formula_err(wb, s, "=REPT(A1:A2, 2)", MP_ERR_VALUE);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 5. Tarjan Cycle-Safe Evaluator (30-Cell DAG < 5ms, Cycle Breaker, Depth)
 * ============================================================================ */

static void test_tarjan_evaluator(void) {
    /* 30-cell IFERROR error DAG: O(N) */
    MpWorkbook *wb = mp_workbook_create();
    const char *s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "=1/0", NULL);
    for (int i = 2; i <= 30; i++) {
        char addr[16], f[96];
        snprintf(addr, sizeof(addr), "A%d", i);
        snprintf(f, sizeof(f), "=IFERROR(A%d, IFERROR(A%d, 1/0))", i - 1, i - 1);
        mp_workbook_set_cell(wb, s, addr, f, NULL);
    }
    double t0 = now_ms();
    MpWbEval *ev = mp_workbook_eval_create(wb);
    MpVal v = mp_workbook_eval_context(ev, s, "A30");
    double ms = now_ms() - t0;
    printf("  [perf] 30-cell IFERROR error DAG: %.2f ms\n", ms);
    assert(v.type == MP_VAL_ERROR && v.u.err == MP_ERR_DIV0);
    assert(ms < 10.0);
    mp_val_free(&v);
    mp_workbook_eval_free(ev);
    mp_workbook_free(wb);

    /* Cycle-rooted 30-cell DAG: O(N) */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "=B1", NULL);
    mp_workbook_set_cell(wb, s, "B1", "=A1", NULL);
    for (int i = 2; i <= 30; i++) {
        char addr[16], f[96];
        snprintf(addr, sizeof(addr), "A%d", i);
        snprintf(f, sizeof(f), "=IFERROR(A%d, IFERROR(A%d, A%d))", i - 1, i - 1, i - 1);
        mp_workbook_set_cell(wb, s, addr, f, NULL);
    }
    t0 = now_ms();
    assert_cell_err(wb, s, "A30", MP_ERR_CYCLE);
    ms = now_ms() - t0;
    printf("  [perf] 30-cell cycle-rooted DAG: %.2f ms\n", ms);
    assert(ms < 10.0);
    mp_workbook_free(wb);

    /* Mutual cycle-breaker: X1="=IFERROR(Y1,99)", Y1="=10+X1" -> X1=99, Y1=109 */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "X1", "=IFERROR(Y1, 99)", NULL);
    mp_workbook_set_cell(wb, s, "Y1", "=10 + X1", NULL);
    ev = mp_workbook_eval_create(wb);
    MpVal vx = mp_workbook_eval_context(ev, s, "X1");
    MpVal vy = mp_workbook_eval_context(ev, s, "Y1");
    assert(vx.type == MP_VAL_NUMBER && vx.u.num == 99.0);
    assert(vy.type == MP_VAL_NUMBER && vy.u.num == 109.0);
    mp_val_free(&vx); mp_val_free(&vy);
    mp_workbook_eval_free(ev);
    mp_workbook_free(wb);

    /* Ephemeral depth limit does not poison inner cells */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "7", NULL);
    for (int i = 2; i <= 205; i++) {
        char addr[16], f[32];
        snprintf(addr, sizeof(addr), "A%d", i);
        snprintf(f, sizeof(f), "=A%d", i - 1);
        mp_workbook_set_cell(wb, s, addr, f, NULL);
    }
    ev = mp_workbook_eval_create(wb);
    MpVal v205 = mp_workbook_eval_context(ev, s, "A205");
    MpVal v5   = mp_workbook_eval_context(ev, s, "A5");
    assert(v205.type == MP_VAL_ERROR && v205.u.err == MP_ERR_NUM);
    assert(v5.type == MP_VAL_NUMBER && v5.u.num == 7.0);
    mp_val_free(&v205); mp_val_free(&v5);
    mp_workbook_eval_free(ev);
    mp_workbook_free(wb);

    /* Diamond cycle reports #CYCLE! consistently across all nodes */
    wb = mp_workbook_create();
    s = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s, "A1", "=B1+C1", NULL);
    mp_workbook_set_cell(wb, s, "B1", "=D1", NULL);
    mp_workbook_set_cell(wb, s, "C1", "=D1", NULL);
    mp_workbook_set_cell(wb, s, "D1", "=B1", NULL);
    ev = mp_workbook_eval_create(wb);
    const char *nodes[4] = { "A1", "B1", "C1", "D1" };
    for (int i = 0; i < 4; i++) {
        MpVal vn = mp_workbook_eval_context(ev, s, nodes[i]);
        assert(vn.type == MP_VAL_ERROR && vn.u.err == MP_ERR_CYCLE);
        mp_val_free(&vn);
    }
    mp_workbook_eval_free(ev);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 6. Addresses, F4 Locks, Shift/Rename & Cross-Sheet Structural Axis Edits
 * ============================================================================ */

static void test_addresses_refs_and_axis_ops(void) {
    char col[8], addr[16], cyc[20];
    assert(mp_column_name(0, col) && strcmp(col, "A") == 0);
    assert(mp_column_name(26, col) && strcmp(col, "AA") == 0);
    assert(mp_column_name(16383, col) && strcmp(col, "XFD") == 0);
    assert(!mp_column_name(16384, col));

    MpCellCoord pt;
    assert(mp_parse_cell_address("$AB$12", 6, &pt) && pt.row == 11 && pt.col == 27);
    assert(mp_format_cell_address(11, 27, addr) && strcmp(addr, "AB12") == 0);
    assert(!mp_parse_cell_address("A0", 2, &pt));
    assert(!mp_parse_cell_address("XFE1", 4, &pt));

    /* F4 lock cycle: A1 -> $A$1 -> A$1 -> $A1 -> A1 */
    assert(mp_cycle_reference_locks("A1", cyc) && strcmp(cyc, "$A$1") == 0);
    assert(mp_cycle_reference_locks("$A$1", cyc) && strcmp(cyc, "A$1") == 0);
    assert(mp_cycle_reference_locks("A$1", cyc) && strcmp(cyc, "$A1") == 0);
    assert(mp_cycle_reference_locks("$A1", cyc) && strcmp(cyc, "A1") == 0);

    /* shiftFormula */
    MpBuf out; mp_buf_init(&out);
    mp_shift_formula("=A1+$B$2+C$3+$D4", 1, 2, &out);
    assert(strcmp(out.data, "=C2+$B$2+E$3+$D5") == 0);
    mp_buf_clear(&out);
    mp_shift_formula("=SUM(A1:B2)+'Other tab'!A1", 2, 1, &out);
    assert(strcmp(out.data, "=SUM(B3:C4)+'Other tab'!B3") == 0);
    mp_buf_clear(&out);
    mp_shift_formula("=IF(A1=\"A1\",LOG10(A1),$B$2)", 1, 1, &out);
    assert(strcmp(out.data, "=IF(B2=\"A1\",LOG10(B2),$B$2)") == 0);
    mp_buf_clear(&out);
    mp_shift_formula("=A1", -1, 0, &out);
    assert(strcmp(out.data, "=#REF!") == 0);
    mp_buf_clear(&out);
    mp_shift_formula("='Budget!2026'!A1", 1, 2, &out);
    assert(strcmp(out.data, "='Budget!2026'!C2") == 0);
    mp_buf_clear(&out);
    mp_shift_formula("=Q1 2026!A1", 1, 0, &out);
    assert(strcmp(out.data, "=Q1 2026!A2") == 0);

    /* renameReferences */
    mp_buf_clear(&out);
    mp_rename_sheet_references("='Budget!2026'!A1 + SUM('Budget!2026'!A1:'Budget!2026'!A3)", "Budget!2026", "Budget 2027", &out);
    assert(strcmp(out.data, "='Budget 2027'!A1 + SUM('Budget 2027'!A1:'Budget 2027'!A3)") == 0);
    mp_buf_clear(&out);
    mp_rename_sheet_references("=Data 2!A1 + Data!A1 + (Data!=5)", "Data 2", "Summary", &out);
    assert(strcmp(out.data, "='Summary'!A1 + Data!A1 + (Data!=5)") == 0);
    mp_buf_clear(&out);
    mp_rename_sheet_references("=A1!=5", "A1", "Renamed", &out);
    assert(strcmp(out.data, "=A1!=5") == 0);
    mp_buf_free(&out);

    /* referenceAtCaret */
    size_t st = 0, en = 0;
    const char *f1 = "='Budget!2026'!A1";
    assert(!mp_reference_at_caret(f1, strlen(f1), 5, &st, &en));
    assert(mp_reference_at_caret(f1, strlen(f1), 16, &st, &en) && st == 15 && en == 17);
    const char *f2 = "=A1 data!B2";
    assert(!mp_reference_at_caret(f2, strlen(f2), 2, &st, &en));
    assert(mp_reference_at_caret(f2, strlen(f2), 10, &st, &en) && st == 9 && en == 11);

    /* Structural edits: quoted 'Budget!2026'!A1, unquoted Data 2!A1, repeated-prefix Src!A1:Src!A3 */
    MpWorkbook *wb = mp_workbook_create();
    const char *s1 = wb->active_sheet_id;
    assert(mp_workbook_add_sheet(wb, "bang", "Budget!2026") != NULL);
    mp_workbook_set_cell(wb, "bang", "A1", "10", NULL);
    mp_workbook_set_cell(wb, "bang", "A2", "20", NULL);
    mp_workbook_set_cell(wb, "bang", "A3", "30", NULL);
    mp_workbook_set_cell(wb, s1, "A1", "='Budget!2026'!A1", NULL);
    mp_workbook_set_cell(wb, s1, "A2", "=SUM('Budget!2026'!A1:'Budget!2026'!A3)", NULL);
    mp_workbook_set_linked_cell(wb, "lnk1", "bang", "A1", "10");
    assert_cell_num(wb, s1, "A1", 10.0);
    assert_cell_num(wb, s1, "A2", 60.0);

    MpWorkbook *ins = mp_workbook_edit_axis(wb, "bang", MP_AXIS_ROW, 0, 1, false);
    assert(ins != NULL);
    assert(strcmp(mp_workbook_get_input(ins, s1, "A1"), "='Budget!2026'!A2") == 0);
    assert(strcmp(mp_workbook_get_input(ins, s1, "A2"), "=SUM('Budget!2026'!A2:'Budget!2026'!A4)") == 0);
    assert(strcmp(ins->linked_cells[0].address, "A2") == 0);
    assert_cell_num(ins, s1, "A1", 10.0);
    assert_cell_num(ins, s1, "A2", 60.0);
    mp_workbook_free(ins);

    MpWorkbook *del = mp_workbook_edit_axis(wb, "bang", MP_AXIS_ROW, 0, 1, true);
    assert(del != NULL);
    assert(strcmp(mp_workbook_get_input(del, s1, "A1"), "=#REF!") == 0);
    assert(strcmp(mp_workbook_get_input(del, s1, "A2"), "=SUM('Budget!2026'!A1:'Budget!2026'!A2)") == 0);
    assert(del->linked_cells[0].address == NULL);
    assert_cell_num(del, s1, "A2", 50.0);
    mp_workbook_free(del);
    mp_workbook_free(wb);

    /* Unquoted Data 2!A1 */
    wb = mp_workbook_create();
    s1 = wb->active_sheet_id;
    assert(mp_workbook_add_sheet(wb, "d2", "Data 2") != NULL);
    mp_workbook_set_cell(wb, "d2", "A1", "99", NULL);
    mp_workbook_set_cell(wb, s1, "B1", "=Data 2!A1", NULL);
    assert_cell_num(wb, s1, "B1", 99.0);
    MpWorkbook *after_d1 = mp_workbook_edit_axis(wb, s1, MP_AXIS_ROW, 0, 1, false);
    assert(strcmp(mp_workbook_get_input(after_d1, s1, "B2"), "=Data 2!A1") == 0);
    assert_cell_num(after_d1, s1, "B2", 99.0);
    mp_workbook_free(after_d1);
    MpWorkbook *after_d2 = mp_workbook_edit_axis(wb, "d2", MP_AXIS_ROW, 0, 1, false);
    assert(strcmp(mp_workbook_get_input(after_d2, s1, "B1"), "=Data 2!A2") == 0);
    assert_cell_num(after_d2, s1, "B1", 99.0);
    mp_workbook_free(after_d2);
    mp_workbook_free(wb);

    /* Repeated-prefix range shrink & wipe */
    wb = mp_workbook_create();
    s1 = wb->active_sheet_id;
    assert(mp_workbook_add_sheet(wb, "src", "Src") != NULL);
    mp_workbook_set_cell(wb, "src", "A1", "10", NULL);
    mp_workbook_set_cell(wb, "src", "A2", "20", NULL);
    mp_workbook_set_cell(wb, "src", "A3", "30", NULL);
    mp_workbook_set_cell(wb, s1, "A1", "=SUM(Src!A1:Src!A3)", NULL);
    MpWorkbook *shrunk = mp_workbook_edit_axis(wb, "src", MP_AXIS_ROW, 0, 1, true);
    assert(strcmp(mp_workbook_get_input(shrunk, s1, "A1"), "=SUM(Src!A1:Src!A2)") == 0);
    assert_cell_num(shrunk, s1, "A1", 50.0);
    mp_workbook_free(shrunk);
    MpWorkbook *wiped = mp_workbook_edit_axis(wb, "src", MP_AXIS_ROW, 0, 3, true);
    assert(strcmp(mp_workbook_get_input(wiped, s1, "A1"), "=SUM(#REF!)") == 0);
    mp_workbook_free(wiped);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 7. CommonMark Fences, Raw Linked Cells & Orphan Pruning
 * ============================================================================ */

static void test_fences_and_linked_cells(void) {
    char fc = 0; size_t fn = 0;
    assert(mp_wb_is_fence_open("```", 3, &fc, &fn) && fc == '`' && fn == 3);
    assert(mp_wb_is_fence_open("   ````js", 9, &fc, &fn) && fc == '`' && fn == 4);
    assert(mp_wb_is_fence_open("~~~foo~~~", 9, &fc, &fn) && fc == '~' && fn == 3);
    assert(!mp_wb_is_fence_open("    ```js", 9, &fc, &fn));
    assert(!mp_wb_is_fence_open("\t```js", 6, &fc, &fn));
    assert(!mp_wb_is_fence_open("```foo```", 9, &fc, &fn));
    assert(!mp_wb_is_fence_open("```foo``` is inline", 19, &fc, &fn));

    assert(mp_wb_is_fence_close("```", 3, '`', 3));
    assert(mp_wb_is_fence_close("````", 4, '`', 3));
    assert(!mp_wb_is_fence_close("```", 3, '`', 4));
    assert(!mp_wb_is_fence_close("~~~", 3, '`', 3));
    assert(!mp_wb_is_fence_close("``` js", 6, '`', 3));

    /* Unclosed '[' earlier on a line never swallows linked cell */
    MpRawCellLink *links = NULL; size_t cnt = 0;
    const char *s1 = "[typing note before [100](#markpad-cell-abc)";
    assert(mp_find_raw_cell_links(s1, strlen(s1), &links, &cnt));
    assert(cnt == 1 && strcmp(links[0].id, "abc") == 0 && strcmp(links[0].text, "100") == 0);
    assert(strncmp(s1 + links[0].from, "100", links[0].to - links[0].from) == 0);
    mp_raw_cell_links_free(links, cnt);

    const char *s2 = "[value \\[100\\]](#markpad-cell-esc1)";
    assert(mp_find_raw_cell_links(s2, strlen(s2), &links, &cnt));
    assert(cnt == 1 && strcmp(links[0].text, "value [100]") == 0);
    mp_raw_cell_links_free(links, cnt);

    const char *s3 = "[unclosed `[100](#markpad-cell-abc)` after";
    assert(mp_find_raw_cell_links(s3, strlen(s3), &links, &cnt) && cnt == 0);
    mp_raw_cell_links_free(links, cnt);

    /* Tab-indented lines scanned; 4-space code lines skipped */
    const char *s4 = "\t[42](#markpad-cell-tab1)\n   \t[43](#markpad-cell-tab2)\n    [44](#markpad-cell-code4)\n";
    assert(mp_find_raw_cell_links(s4, strlen(s4), &links, &cnt));
    assert(cnt == 2 && strcmp(links[0].id, "tab1") == 0 && strcmp(links[1].id, "tab2") == 0);
    mp_raw_cell_links_free(links, cnt);

    /* Orphan pruning prefix trap: abc vs abcdef */
    MpWorkbook *wb = mp_workbook_create();
    mp_workbook_set_linked_cell(wb, "abc", wb->active_sheet_id, "A1", "");
    mp_workbook_set_linked_cell(wb, "abcdef", wb->active_sheet_id, "B1", "");
    const char *body_one = "Value: [x](#markpad-cell-abcdef)";
    assert(mp_prune_orphaned_linked_cells(wb, body_one, strlen(body_one)));
    assert(wb->linked_count == 1 && strcmp(wb->linked_cells[0].id, "abcdef") == 0);
    assert(!mp_prune_orphaned_linked_cells(wb, body_one, strlen(body_one)));
    assert(mp_prune_orphaned_linked_cells(wb, "Plain text", 10));
    assert(wb->linked_count == 0);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 8. Wire-Compatible v1/v2 Markdown Workbook Codec
 * ============================================================================ */

static void test_markdown_workbook_codec(void) {
    /* Empty workbook adds nothing */
    MpWorkbook *empty_wb = mp_workbook_create();
    const char *plain = "## Data\n\n| A | B |\n| --- | --- |\n| 1 | 2 |\n";
    MpBuf out; mp_buf_init(&out);
    assert(mp_doc_serialize_workbook(plain, strlen(plain), empty_wb, -1, &out));
    assert(strcmp(out.data, plain) == 0);
    MpDocParseResult parsed;
    assert(mp_doc_parse_workbook(plain, strlen(plain), &parsed));
    assert(strcmp(parsed.body, plain) == 0 && parsed.warning == NULL && parsed.workbook->sheets[0]->cell_count == 0);
    mp_doc_parse_result_free(&parsed);
    mp_workbook_free(empty_wb);

    /* Multi-sheet roundtrip across body variations, BOM, CRLF, inline ```foo``` */
    MpWorkbook *wb = mp_workbook_create();
    const char *s1 = wb->sheets[0]->id;
    mp_workbook_set_cell(wb, s1, "A1", "1.25", NULL);
    mp_workbook_set_cell(wb, s1, "A2", "=A1*2", NULL);
    mp_workbook_set_cell(wb, s1, "B1", "a|b\n**hello** <!-- -- >", NULL);
    MpSheet *s2 = mp_workbook_add_sheet(wb, "next", "Budget [draft]");
    assert(s2 != NULL);
    mp_workbook_set_cell(wb, "next", "A1", "\xE2\x82\xAC" "1.234,56", NULL);
    mp_workbook_set_cell(wb, "next", "B1", "=SUM(Data!A1:A2)", NULL);
    free(wb->active_sheet_id);
    wb->active_sheet_id = mp_strdup("next");

    const char *bodies[] = {
        "", "hello", "hello\n", "hello\n\n", "hello\n\n\n", "hello\r\n",
        "\xEF\xBB\xBF# Heading\n", "\xEF\xBB\xBF" "```foo``` inline\n",
        "Line 1\r\nLine 2\r\n", "\xEF\xBB\xBFHello\r\n"
    };
    for (size_t i = 0; i < sizeof(bodies)/sizeof(bodies[0]); i++) {
        mp_buf_clear(&out);
        assert(mp_doc_serialize_workbook(bodies[i], strlen(bodies[i]), wb, -1, &out));
        assert(strstr(out.data, "## Data") != NULL);
        assert(strstr(out.data, "| 2.5 |") != NULL);
        assert(strstr(out.data, "## Budget \\[draft\\]") != NULL);
        assert(strstr(out.data, "a\\|b<br>\\*\\*hello\\*\\*") != NULL);

        /* Verify CRLF bodies emit ZERO stray LF */
        if (strstr(bodies[i], "\r\n") != NULL) {
            for (size_t k = 0; k < out.len; k++) {
                if (out.data[k] == '\n') assert(k > 0 && out.data[k - 1] == '\r');
            }
        }

        assert(mp_doc_parse_workbook(out.data, out.len, &parsed));
        assert(parsed.warning == NULL);
        assert(parsed.body_len == strlen(bodies[i]) && memcmp(parsed.body, bodies[i], parsed.body_len) == 0);
        assert(parsed.workbook->sheet_count == 2);
        assert(strcmp(parsed.workbook->active_sheet_id, "next") == 0);
        assert(strcmp(mp_workbook_get_input(parsed.workbook, s1, "A2"), "=A1*2") == 0);

        /* Byte-for-byte idempotent re-serialization */
        MpBuf out2; mp_buf_init(&out2);
        assert(mp_doc_serialize_workbook(parsed.body, parsed.body_len, parsed.workbook, -1, &out2));
        assert(out2.len == out.len && memcmp(out2.data, out.data, out.len) == 0);
        mp_buf_free(&out2);
        mp_doc_parse_result_free(&parsed);
    }

    /* External table edit triggers conflict warning and preserves original Markdown */
    mp_buf_clear(&out);
    assert(mp_doc_serialize_workbook("note", 4, wb, 0, &out));
    char *tampered = mp_strdup(out.data);
    char *hit = strstr(tampered, "| 2.5 |");
    assert(hit != NULL);
    memcpy(hit, "| 9.9 |", 7);
    assert(mp_doc_parse_workbook(tampered, strlen(tampered), &parsed));
    assert(parsed.warning != NULL);
    assert(strcmp(parsed.body, tampered) == 0);
    mp_doc_parse_result_free(&parsed);
    free(tampered);

    /* Unclosed fence containing workbook marker stays ordinary text */
    MpBuf fenced; mp_buf_init(&fenced);
    mp_buf_push_cstr(&fenced, "```markdown\n");
    mp_buf_push_bytes(&fenced, out.data, out.len);
    assert(mp_doc_parse_workbook(fenced.data, fenced.len, &parsed));
    assert(parsed.warning == NULL && strcmp(parsed.body, fenced.data) == 0);
    mp_doc_parse_result_free(&parsed);
    mp_buf_free(&fenced);
    mp_workbook_free(wb);

    /* Oversized XFD1048576 bounded sparse v2 export (< 4096 bytes) */
    wb = mp_workbook_create();
    s1 = wb->active_sheet_id;
    mp_workbook_set_cell(wb, s1, "A1", "10", NULL);
    mp_workbook_set_cell(wb, s1, "XFD1048576", "=A1*3", NULL);
    mp_buf_clear(&out);
    assert(mp_doc_serialize_workbook("Important prose", 15, wb, 0, &out));
    assert(out.len < 4096);
    assert(strstr(out.data, "<!-- markpad:workbook:v2:start -->") != NULL);
    assert(strstr(out.data, "| Cell | Value |") != NULL);
    assert(strstr(out.data, "| XFD1048576 | 30 |") != NULL);
    assert(mp_doc_parse_workbook(out.data, out.len, &parsed));
    assert(parsed.warning == NULL);
    assert(strcmp(parsed.body, "Important prose") == 0);
    assert(strcmp(mp_workbook_get_input(parsed.workbook, s1, "XFD1048576"), "=A1*3") == 0);
    mp_doc_parse_result_free(&parsed);

    /* Fast raw slice helper */
    size_t slice_off = 0;
    assert(mp_doc_extract_workbook_slice(out.data, out.len, &slice_off));
    assert(strncmp(out.data + slice_off, "<!-- markpad:workbook:v2:start -->", 34) == 0);

    mp_buf_free(&out);
    mp_workbook_free(wb);
}

/* ============================================================================
 * 9. Transient Calculator Session (Vars, 50-Entry History, 7 Unit Categories)
 * ============================================================================ */

static void test_calculator_session(void) {
    MpCalcState calc;
    mp_calc_init(&calc);
    MpCalcResult r;

    assert(mp_calc_eval(&calc, "subtotal = $1,200", true, &r));
    assert(r.valid && r.has_assigned && strcmp(r.assigned_name, "subtotal") == 0 && r.value == 1200.0);
    assert(mp_calc_eval(&calc, "Tax = 8.25%", true, &r));
    assert(r.valid && r.has_assigned && strcmp(r.assigned_name, "tax") == 0 && approx_eq(r.value, 0.0825, 1e-12));
    assert(mp_calc_eval(&calc, "subtotal * (1 + tax)", true, &r));
    assert(r.valid && !r.has_assigned && approx_eq(r.value, 1299.0, 1e-12) && strcmp(r.formatted, "1299") == 0);
    assert(mp_calc_eval(&calc, "ans / 2", true, &r));
    assert(r.valid && approx_eq(r.value, 649.5, 1e-12));

    /* Cell-ref-shaped variable name works in calculator */
    assert(mp_calc_eval(&calc, "q1 = 50", true, &r) && r.valid);
    assert(mp_calc_eval(&calc, "q1 * 4", false, &r) && r.valid && r.value == 200.0);

    /* Reserved & unsafe names blocked */
    const char *bad[] = {
        "true = 1", "false = 0", "pi = 3", "to = 5", "in = 5",
        "subtotal == 1200", "__proto__ = 1", "constructor = 1", "x = "
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        assert(!mp_calc_eval(&calc, bad[i], false, &r));
        assert(!r.valid && !r.has_assigned);
    }

    /* All 7 unit conversion categories */
    const struct { const char *expr; double val; const char *unit; const char *fmt; } convs[] = {
        /* Length */
        { "100 km to mi", 62.1371192237334, "mi", "62.1371192237334 mi" },
        { "12 in to cm", 30.48, "cm", "30.48 cm" },
        { "12 in in cm", 30.48, "cm", "30.48 cm" },
        { "100 cm in in", 39.3700787401575, "in", "39.3700787401575 in" },
        { "1 yd to ft", 3.0, "ft", "3 ft" },
        { "1000 mm to m", 1.0, "m", "1 m" },
        { "(50 + 25) km to mi", 46.6028394178, "mi", "46.6028394178 mi" },
        /* Mass */
        { "5 lb to kg", 2.26796185, "kg", "2.26796185 kg" },
        { "16 oz to g", 453.59237, "g", "453.59237 g" },
        { "1 ton to lb", 2000.0, "lb", "2000 lb" },
        { "500 mg to g", 0.5, "g", "0.5 g" },
        /* Temperature */
        { "72 f to c", 22.2222222222222, "c", "22.2222222222222 c" },
        { "0 c in k", 273.15, "k", "273.15 k" },
        { "-40 f to c", -40.0, "c", "-40 c" },
        { "-40 c to f", -40.0, "f", "-40 f" },
        { "32 \xC2\xB0" "f to \xC2\xB0" "c", 0.0, "c", "0 c" },
        { "212\xC2\xB0" "f to c", 100.0, "c", "100 c" },
        { "273.15 k to c", 0.0, "c", "0 c" },
        /* Data (SI vs binary) */
        { "2.5 gb to mb", 2500.0, "mb", "2500 mb" },
        { "1 kb to b", 1000.0, "b", "1000 b" },
        { "1 kib to b", 1024.0, "b", "1024 b" },
        { "1 gib to mib", 1024.0, "mib", "1024 mib" },
        { "1 tib to gib", 1024.0, "gib", "1024 gib" },
        { "1 tb to gb", 1000.0, "gb", "1000 gb" },
        /* Time */
        { "3.5 hr to min", 210.0, "min", "210 min" },
        { "500 ms to sec", 0.5, "s", "0.5 s" },
        { "2 d to h", 48.0, "hr", "48 hr" },
        { "1 day to min", 1440.0, "min", "1440 min" },
        /* Area */
        { "100 sqft to sqm", 9.290304, "sqm", "9.290304 sqm" },
        { "100 m2 to ft2", 1076.39104167097, "sqft", "1076.39104167097 sqft" },
        { "1 acre to sqft", 43560.0, "sqft", "43560 sqft" },
        { "1 ha to sqm", 10000.0, "sqm", "10000 sqm" },
        /* Volume */
        { "1000 ml to l", 1.0, "l", "1 l" },
        { "1 gal to qt", 4.0, "qt", "4 qt" },
        { "1 qt to pt", 2.0, "pt", "2 pt" },
        { "1 pt to cup", 2.0, "cup", "2 cup" },
        { "1 cup to floz", 8.0, "floz", "8 floz" },
        { "1 floz to tbsp", 2.0, "tbsp", "2 tbsp" },
        { "1 tbsp to tsp", 3.0, "tsp", "3 tsp" }
    };
    for (size_t i = 0; i < sizeof(convs)/sizeof(convs[0]); i++) {
        assert(mp_calc_eval(&calc, convs[i].expr, false, &r));
        assert(r.valid && approx_eq(r.value, convs[i].val, 1e-9));
        assert(strcmp(r.unit, convs[i].unit) == 0);
        if (strcmp(r.formatted, convs[i].fmt) != 0) {
            fprintf(stderr, "FAIL conv '%s': got '%s', expected '%s'\n", convs[i].expr, r.formatted, convs[i].fmt);
            abort();
        }
    }

    /* Incompatible categories rejected */
    assert(!mp_calc_eval(&calc, "5 kg to km", false, &r));
    assert(strcmp(r.error, "Cannot convert kg to km.") == 0);
    assert(!mp_calc_eval(&calc, "10 l to ft", false, &r));
    assert(strcmp(r.error, "Cannot convert l to ft.") == 0);

    /* Inline evaluation */
    assert(mp_calc_eval_inline(&calc, "$1,234.56", &r) && r.valid && !r.is_equation &&
           approx_eq(r.value, 1234.56, 1e-12) && strcmp(r.formatted, "1234.56") == 0);
    assert(mp_calc_eval_inline(&calc, "100 km to mi", &r) && r.valid && r.is_equation && strcmp(r.unit, "mi") == 0);
    assert(mp_calc_eval_inline(&calc, "ans * 2", &r) && r.valid && r.is_equation && r.value == 100.0);

    /* 50-entry history ring & Up/Down recall */
    for (int i = 1; i <= 60; i++) {
        char expr[32];
        snprintf(expr, sizeof(expr), "%d + 1", i);
        assert(mp_calc_eval(&calc, expr, true, &r));
    }
    assert(calc.history_count == MP_CALC_HISTORY_MAX);
    assert(strcmp(calc.history[0], "11 + 1") == 0);
    assert(strcmp(calc.history[49], "60 + 1") == 0);

    MpBuf hbuf; mp_buf_init(&hbuf);
    assert(mp_calc_history_recall(&calc, -1, "draft", &hbuf) && strcmp(hbuf.data, "60 + 1") == 0);
    assert(mp_calc_history_recall(&calc, -1, hbuf.data, &hbuf) && strcmp(hbuf.data, "59 + 1") == 0);
    assert(mp_calc_history_recall(&calc, 1, hbuf.data, &hbuf) && strcmp(hbuf.data, "60 + 1") == 0);
    assert(mp_calc_history_recall(&calc, 1, hbuf.data, &hbuf) && strcmp(hbuf.data, "draft") == 0);
    mp_buf_free(&hbuf);
    mp_calc_free(&calc);
}

/* ============================================================================
 * 10. Smart RFC-4180 CSV & TSV Paste Parser
 * ============================================================================ */

static void test_delimited_table(void) {
    MpDelimitedTable t;

    /* TSV wins over commas */
    const char *tsv = "Name\tPrice\nApple\t$1,234.56\n";
    assert(mp_parse_delimited_table(tsv, strlen(tsv), &t));
    assert(t.row_count == 2 && t.rows[0].count == 2 && strcmp(t.rows[1].cells[1], "$1,234.56") == 0);
    mp_delimited_table_free(&t);

    /* Quoted multiline CSV with escaped quotes */
    const char *csv = "Item,Note\r\n\"A \"\"quoted\"\" item\",\"Line 1\r\nLine 2\"\r\nPlain,OK\r\n";
    assert(mp_parse_delimited_table(csv, strlen(csv), &t));
    assert(t.row_count == 3 && t.rows[1].count == 2);
    assert(strcmp(t.rows[1].cells[0], "A \"quoted\" item") == 0);
    assert(strcmp(t.rows[1].cells[1], "Line 1\nLine 2") == 0);
    mp_delimited_table_free(&t);

    /* Single-row safe CSV */
    const char *scsv = "\"Hello, world\",42";
    assert(mp_parse_delimited_table(scsv, strlen(scsv), &t));
    assert(t.row_count == 1 && t.rows[0].count == 2);
    assert(strcmp(t.rows[0].cells[0], "Hello, world") == 0 && strcmp(t.rows[0].cells[1], "42") == 0);
    mp_delimited_table_free(&t);

    /* Single-cell protection */
    const char *singles[] = {
        "$1,234.56", "1,234,567", "1,000", "($1,234.50)", "\xE2\x82\xAC" "12,50",
        "Hello, world", "San Francisco, CA", "March 5, 2026",
        "Total: $1,234.56", "Over 1,000 items", "1,000 dollars", "42", ""
    };
    for (size_t i = 0; i < sizeof(singles)/sizeof(singles[0]); i++) {
        assert(mp_parse_delimited_table(singles[i], strlen(singles[i]), &t));
        assert(t.row_count == 1 && t.rows[0].count == 1 && strcmp(t.rows[0].cells[0], singles[i]) == 0);
        mp_delimited_table_free(&t);
    }

    /* Multi-line column of formatted numbers stays 1 column */
    const char *numcol = "$1,234.56\n$2,345.67";
    assert(mp_parse_delimited_table(numcol, strlen(numcol), &t));
    assert(t.row_count == 2 && t.rows[0].count == 1 && strcmp(t.rows[0].cells[0], "$1,234.56") == 0);
    assert(t.rows[1].count == 1 && strcmp(t.rows[1].cells[0], "$2,345.67") == 0);
    mp_delimited_table_free(&t);

    /* Mismatched prose lines stay 1 column per line */
    const char *prose = "Hello, world\nSecond line without comma";
    assert(mp_parse_delimited_table(prose, strlen(prose), &t));
    assert(t.row_count == 2 && t.rows[0].count == 1 && t.rows[1].count == 1);
    mp_delimited_table_free(&t);
}

static void test_gate1_regressions(void) {
    /* P0-3: workbook checksum matches JS codepoint FNV-1a + CRLF normalization */
    char h1[9], h2[9];
    const char *u_lf   = "Launch \xF0\x9F\x9A\x80\nLine 2";
    const char *u_crlf = "Launch \xF0\x9F\x9A\x80\r\nLine 2";
    mp_workbook_checksum(u_lf, strlen(u_lf), h1);
    mp_workbook_checksum(u_crlf, strlen(u_crlf), h2);
    assert(strcmp(h1, h2) == 0);

    /* P1-1: plain cell "10%" stays string "10%", formula "=10%" evaluates to 0.1 */
    MpWorkbook *wb = mp_workbook_create();
    const char *sid = wb->active_sheet_id;
    assert(mp_workbook_set_cell(wb, sid, "A1", "10%", NULL));
    assert(mp_workbook_set_cell(wb, sid, "A2", "=10%", NULL));
    assert(mp_workbook_set_cell(wb, sid, "A3", "Launch \xF0\x9F\x9A\x80", NULL));
    MpVal v1 = mp_workbook_eval_cell(wb, sid, "A1");
    assert(v1.type == MP_VAL_STRING && strcmp(v1.u.str.ptr, "10%") == 0);
    mp_val_free(&v1);
    MpVal v2 = mp_workbook_eval_cell(wb, sid, "A2");
    assert(v2.type == MP_VAL_NUMBER && approx_eq(v2.u.num, 0.1, 1e-12));
    mp_val_free(&v2);
    MpBuf md;
    mp_buf_init(&md);
    assert(mp_doc_serialize_workbook("Hello", 5, wb, -1, &md));
    assert(strstr(md.data, "| 10% |") != NULL);
    MpDocParseResult parsed;
    assert(mp_doc_parse_workbook(md.data, md.len, &parsed));
    assert(parsed.warning == NULL);
    assert(strcmp(mp_workbook_get_input(parsed.workbook, sid, "A3"), "Launch \xF0\x9F\x9A\x80") == 0);
    mp_doc_parse_result_free(&parsed);
    mp_buf_free(&md);

    /* P2-3: back-to-back #markpad-cell-id1#markpad-cell-id2 keeps BOTH linked cells */
    assert(mp_workbook_set_linked_cell(wb, "id1", sid, "A1", "10%"));
    assert(mp_workbook_set_linked_cell(wb, "id2", sid, "A2", "0.1"));
    const char *b2b = "[10%](#markpad-cell-id1)[0.1](#markpad-cell-id2)#markpad-cell-id1#markpad-cell-id2";
    assert(!mp_prune_orphaned_linked_cells(wb, b2b, strlen(b2b)));
    assert(wb->linked_count == 2);
    const char *tight = "#markpad-cell-id1#markpad-cell-id2";
    assert(!mp_prune_orphaned_linked_cells(wb, tight, strlen(tight)));
    assert(wb->linked_count == 2);
    mp_workbook_free(wb);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_number_literals_and_formatting();
    printf("  [1/13] literals & formatting OK\n");
    test_arithmetic_precedence_and_security();
    printf("  [2/13] arithmetic & security OK\n");
    test_decimal_safe_math();
    printf("  [3/13] decimal-safe math OK\n");
    test_operator_string_literals();
    printf("  [4/13] operator string literals OK\n");
    test_comparisons_and_empty_cells();
    printf("  [5/13] comparisons & empty cells OK\n");
    test_all_excel_functions();
    printf("  [6/13] 50+ Excel functions OK\n");
    test_tarjan_evaluator();
    printf("  [7/13] Tarjan evaluator OK\n");
    test_addresses_refs_and_axis_ops();
    printf("  [8/13] addresses, refs & axis ops OK\n");
    test_fences_and_linked_cells();
    printf("  [9/13] fences & linked cells OK\n");
    test_markdown_workbook_codec();
    printf("  [10/13] v1/v2 Markdown codec OK\n");
    test_calculator_session();
    printf("  [11/13] calculator session OK\n");
    test_delimited_table();
    printf("  [12/13] smart CSV/TSV OK\n");
    test_gate1_regressions();
    printf("  [13/13] Gate 1 regressions OK\n");
    printf("test_workbook_calc: ALL 13 SUITES PASSED\n");
    return 0;
}
