import test from 'node:test';
import assert from 'node:assert/strict';
import {
  evaluateExpression,
  evaluateCalculatorExpression,
  inspectNumericSelection,
  formatNumber,
  FormulaError,
} from '../src/core/numbers.js';
import { parseDelimitedTable } from '../src/core/sheet-operations.js';
import { createWorkbook, setCell, getCellValue, createEvaluator } from '../src/core/workbook.js';

function makeSheet(cells, extraSheets = []) {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  for (const [addr, val] of Object.entries(cells)) setCell(wb, s, addr, val);
  for (const sheet of extraSheets) wb.sheets.push(sheet);
  return { wb, s, evalAt: (addr, sheetId = s) => getCellValue(wb, sheetId, addr) };
}

// --- 1. P1-GATE2-1: Empty-cell comparison regression & null blank coercion ---
test('P1-GATE2-1: untouched blank cells coerce to peer zero-value while keeping external "" and aggregate semantics', () => {
  const { wb, s } = makeSheet({
    A1: "'",        // explicit empty string
    A2: '=""',      // formula empty string
    A3: '0',
    A4: '5',
    A5: 'abc',
    // Z99, Z98 are untouched blank cells
  });
  const check = (formula, expected) => {
    setCell(wb, s, 'C1', formula);
    assert.equal(getCellValue(wb, s, 'C1'), expected, formula);
  };

  // Core Gate 2 regression assertions
  check('=Z99 = 0', true);
  check('=0 = Z99', true);
  check('=Z99 = ""', true);
  check('="" = Z99', true);
  check('=Z99 = FALSE', true);
  check('=Z99 = TRUE', false);
  check('=Z99 = Z98', true);
  check('=Z99 > 100', false);
  check('=Z99 > 0', false);
  check('=Z99 >= 0', true);
  check('=Z99 <= 0', true);
  check('=Z99 < 5', true);
  check('=Z99 > -5', true);
  check('=Z99 < "a"', true);
  check('=Z99 <> 0', false);
  check('=Z99 <> 5', true);
  check('=IF(Z99 > 100, "OVER", "OK")', 'OK');
  check('="abc" > 100', true);

  // Explicit empty string still behaves as text string (distinct from untouched blank)
  check('=A1 = ""', true);
  check('=A2 = ""', true);
  check('=A1 = 0', false);
  check('=A2 = 0', false);
  check('=A1 > 100', true);
  check('=A2 > 100', true);
  check('=A1 = Z99', true);

  // External evaluator always maps blank to ''
  const ev = createEvaluator(wb);
  assert.equal(ev(s, 'Z99'), '');
  setCell(wb, s, 'C2', '=Z99');
  assert.equal(getCellValue(wb, s, 'C2'), '');
  setCell(wb, s, 'C3', '=C2 > 100');
  assert.equal(getCellValue(wb, s, 'C3'), false);
  setCell(wb, s, 'C4', '=C2 = 0');
  assert.equal(getCellValue(wb, s, 'C4'), true);

  // Numeric, boolean, text, formatNumber, and aggregates with null blank cells
  assert.equal(formatNumber(null), '');
  assert.equal(formatNumber(undefined), '');
  check('=Z99 + 5', 5);
  check('=-Z99', 0);
  check('=IF(Z99, "yes", "no")', 'no');
  check('=NOT(Z99)', true);
  check('=Z99 & "x"', 'x');
  check('=CONCAT(Z99, A1, "x")', 'x');
  check('=LEN(Z99)', 0);
  check('=COUNTA(A1:A5, Z99)', 3); // A3(0), A4(5), A5("abc"); ignores A1(''), A2(''), Z99(null)
  check('=COUNT(A1:A5, Z99)', 2);
  check('=SUM(A1:A5, Z99)', 5);
  check('=AVERAGE(A1:A5, Z99)', 2.5);
  check('=MIN(A1:A5, Z99)', 0);
  check('=MAX(A1:A5, Z99)', 5);
});

// --- 2A. Conditional aggregates: SUMIF, COUNTIF, AVERAGEIF ---
test('SUMIF, COUNTIF, and AVERAGEIF support exact match, operators, wildcards, blanks, and bounds', () => {
  const { wb, s } = makeSheet(
    {
      A1: 'Apple',  B1: '10',
      A2: 'Apricot',B2: '20',
      A3: 'Banana', B3: '30',
      A4: 'apple',  B4: '40',
      A5: 'a*b',    B5: '50',
      A6: 'a?b',    B6: '60',
      A7: 'a~b',    B7: '70',
      // A8 untouched blank, B8 = 80
      B8: '80',
      A9: 'TRUE',   B9: '90',
      A10: '=1/0',  B10: '=1/0',
    },
    [{ id: 'other', name: 'Sales', cells: { A1: 'East', B1: '100', A2: 'West', B2: '250', A3: 'East', B3: '50' } }]
  );
  const check = (formula, expected) => {
    setCell(wb, s, 'D1', formula);
    assert.equal(getCellValue(wb, s, 'D1'), expected, formula);
  };

  // Exact & case-insensitive text, numeric, boolean, blank/non-blank
  check('=COUNTIF(A1:A9, "apple")', 2);
  check('=SUMIF(A1:A9, "apple", B1:B9)', 50);
  check('=AVERAGEIF(A1:A9, "apple", B1:B9)', 25);
  check('=COUNTIF(B1:B9, 30)', 1);
  check('=COUNTIF(B1:B9, ">30")', 6);
  check('=COUNTIF(B1:B9, ">=30")', 7);
  check('=COUNTIF(B1:B9, "<30")', 2);
  check('=COUNTIF(B1:B9, "<=30")', 3);
  check('=COUNTIF(B1:B9, "=30")', 1);
  check('=COUNTIF(B1:B9, "<>30")', 8);
  check('=SUMIF(B1:B9, ">=70")', 240);
  check('=AVERAGEIF(B1:B9, "<=30")', 20);
  check('=COUNTIF(A1:A9, TRUE)', 1);
  check('=SUMIF(A1:A9, TRUE, B1:B9)', 90);
  check('=COUNTIF(A1:A9, "")', 1);
  check('=SUMIF(A1:A9, "", B1:B9)', 80);
  check('=COUNTIF(A1:A9, "<>")', 8);

  // Blank cells and text cells are NOT counted by numeric comparisons
  check('=COUNTIF(A1:A9, ">0")', 0);
  check('=COUNTIF(A1:A9, 0)', 0);

  // Wildcards: *, ?, escaped ~*, ~?, ~~, and negated wildcards
  check('=COUNTIF(A1:A9, "ap*")', 3);
  check('=SUMIF(A1:A9, "ap*", B1:B9)', 70);
  check('=COUNTIF(A1:A9, "a?b")', 3);      // matches a*b, a?b, a~b
  check('=COUNTIF(A1:A9, "a~*b")', 1);     // literal a*b only
  check('=SUMIF(A1:A9, "a~*b", B1:B9)', 50);
  check('=COUNTIF(A1:A9, "a~?b")', 1);     // literal a?b only
  check('=COUNTIF(A1:A9, "a~~b")', 1);     // literal a~b only
  check('=COUNTIF(A1:A4, "<>ap*")', 1);    // only Banana

  // Unmatched error cell in row 10 does NOT fail lookup; matched error cell DOES fail
  check('=SUMIF(A1:A10, "Banana", B1:B10)', 30);
  check('=COUNTIF(A1:A10, "Banana")', 1);

  // Cross-sheet conditional aggregate
  check('=SUMIF(Sales!A1:A3, "East", Sales!B1:B3)', 150);
  check('=AVERAGEIF(Sales!A1:A3, "East", Sales!B1:B3)', 75);

  // No-match behavior & errors
  check('=SUMIF(A1:A4, "Missing", B1:B4)', 0);
  check('=AVERAGEIF(A1:A4, "Missing", B1:B4)', '#DIV/0!');
  check('=SUMIF(A1:A4, "Apple", B1:B2)', '#VALUE!'); // mismatched range dimensions
  check('=COUNTIF(123, 123)', '#VALUE!');            // scalar instead of range

  // Direct self-cycle inside COUNTIF still reports #CYCLE!
  setCell(wb, s, 'E1', '=COUNTIF(E1:E2, 5)');
  assert.equal(getCellValue(wb, s, 'E1'), '#CYCLE!');

  // Adversarial ReDoS wildcard pattern stays bounded and fast
  setCell(wb, s, 'F1', 'a'.repeat(20000));
  const t0 = performance.now();
  setCell(wb, s, 'F2', '=COUNTIF(F1:F1, "*a*a*a*a*a*a*a*a*a*a*a*a*b")');
  assert.equal(getCellValue(wb, s, 'F2'), 0);
  assert.ok(performance.now() - t0 < 50, 'Wildcard matching must be free of backtracking DoS');
});

// --- 2B. Lookups: MATCH, INDEX, VLOOKUP, IFNA ---
test('MATCH, INDEX, VLOOKUP, and IFNA handle exact, approximate, wildcards, 2D ranges, and error contracts', () => {
  const { wb, s } = makeSheet({
    // Sorted ascending grades table (A1:B5)
    A1: '0',   B1: 'F',
    A2: '60',  B2: 'D',
    A3: '70',  B3: 'C',
    A4: '80',  B4: 'B',
    A5: '90',  B5: 'A',
    // Product table (D1:F4)
    D1: 'SKU-1', E1: 'Apple',  F1: '1.5',
    D2: 'SKU-2', E2: 'Banana', F2: '0.75',
    D3: 'SKU-3', E3: 'Cherry', F3: '=1/0',
    D4: 'SKU-4', E4: 'Date',   F4: '4.25',
    // Descending values (H1:H4)
    H1: '100', H2: '75', H3: '50', H4: '25',
    // Horizontal row (J1:M1)
    J1: 'alpha', K1: 'beta', L1: 'gamma', M1: 'delta',
  });
  const check = (formula, expected) => {
    setCell(wb, s, 'C10', formula);
    assert.equal(getCellValue(wb, s, 'C10'), expected, formula);
  };

  // MATCH exact (0), ascending (1 / default), descending (-1)
  check('=MATCH("banana", E1:E4, 0)', 2);
  check('=MATCH("ch*", E1:E4, 0)', 3);
  check('=MATCH("missing", E1:E4, 0)', '#N/A');
  check('=MATCH("GAMMA", J1:M1, 0)', 3);
  check('=MATCH(85, A1:A5)', 4);
  check('=MATCH(85, A1:A5, 1)', 4);
  check('=MATCH(90, A1:A5, 1)', 5);
  check('=MATCH(-1, A1:A5, 1)', '#N/A');
  check('=MATCH(60, H1:H4, -1)', 2);
  check('=MATCH(50, H1:H4, -1)', 3);
  check('=MATCH(120, H1:H4, -1)', '#N/A');
  check('=MATCH(10, H1:H4, -1)', 4);
  check('=MATCH("Apple", D1:E4, 0)', '#N/A'); // 2D range rejected by MATCH

  // INDEX 1D col, 1D row, 2D matrix, reversed range, bounds, INDEX+MATCH
  check('=INDEX(E1:E4, 2)', 'Banana');
  check('=INDEX(J1:M1, 4)', 'delta');
  check('=INDEX(D1:F4, 4, 3)', 4.25);
  check('=INDEX(F4:D1, 1, 2)', 'Apple'); // reversed corners normalize
  check('=INDEX(E1:E4, MATCH("SKU-4", D1:D4, 0))', 'Date');
  check('=INDEX(D1:F4, 1, 3)', 1.5);     // error in F3 does not break indexing F1
  check('=INDEX(D1:F4, 3, 3)', '#DIV/0!');
  check('=INDEX(D1:F4, 0, 1)', '#REF!');
  check('=INDEX(D1:F4, 5, 1)', '#REF!');
  check('=INDEX(D1:F4, 1, 4)', '#REF!');
  check('=INDEX(D1:F4, 2)', '#VALUE!');  // 2D without col_num

  // VLOOKUP exact & approximate & error rules
  check('=VLOOKUP("sku-2", D1:F4, 3, FALSE)', 0.75);
  check('=VLOOKUP("SKU-2", D1:F4, 2, 0)', 'Banana');
  check('=VLOOKUP("sku-*4", D1:F4, 3, FALSE)', 4.25);
  check('=VLOOKUP("SKU-3", D1:F4, 3, FALSE)', '#DIV/0!');
  check('=VLOOKUP("SKU-9", D1:F4, 2, FALSE)', '#N/A');
  check('=VLOOKUP(85, A1:B5, 2, TRUE)', 'B');
  check('=VLOOKUP(85, A1:B5, 2)', 'B');
  check('=VLOOKUP(100, A1:B5, 2, 1)', 'A');
  check('=VLOOKUP(-5, A1:B5, 2, TRUE)', '#N/A');
  check('=VLOOKUP("SKU-1", D1:F4, 4, FALSE)', '#REF!');
  check('=VLOOKUP("SKU-1", D1:F4, 0, FALSE)', '#VALUE!');
  check('=VLOOKUP("SKU-1", D1:F4, -2, FALSE)', '#VALUE!');
  check('=VLOOKUP(1, A1:XFD1000, 1, FALSE)', '#NUM!'); // MAX_RANGE_CELLS guard

  // IFNA catches #N/A specifically, rethrows all other FormulaErrors
  check('=IFNA(VLOOKUP("SKU-9", D1:F4, 2, FALSE), "Not found")', 'Not found');
  check('=IFNA(#N/A, 99)', 99);
  check('=IFNA(42, 1/0)', 42); // lazy
  check('=IFNA(1/0, "fallback")', '#DIV/0!');
  check('=IFNA(VLOOKUP("SKU-1", D1:F4, 99, FALSE), "fallback")', '#REF!');
  check('=IFNA(VLOOKUP("SKU-1", D1:F4, 0, FALSE), "fallback")', '#VALUE!');
  check('=IFNA(NOPE(1), "fallback")', '#NAME?');
  check('=IFNA(#N/A, A1:A2)', '#VALUE!'); // range fallback rejected
});

// --- 2C. Math & Stats: MEDIAN, PRODUCT, SIGN, LN, LOG10, LOG ---
test('MEDIAN, PRODUCT, SIGN, LN, LOG10, and LOG evaluate accurately and enforce scalar/domain rules', () => {
  const { wb, s } = makeSheet({ A1: '10', A2: '30', A3: '20', A4: 'text', A5: '40' });
  const check = (formula, expected) => {
    setCell(wb, s, 'C1', formula);
    assert.equal(getCellValue(wb, s, 'C1'), expected, formula);
  };

  check('=MEDIAN(A1:A3)', 20);
  check('=MEDIAN(A1:A5)', 25);
  check('=MEDIAN(5, 1, 9)', 5);
  check('=MEDIAN(A4:A4)', '#NUM!');

  check('=PRODUCT(2, 3, 4)', 24);
  check('=PRODUCT(A1:A4)', 6000);
  check('=PRODUCT(A4:A4)', 0);
  check('=PRODUCT(1e200, 1e200)', '#NUM!');

  check('=SIGN(42)', 1);
  check('=SIGN(-0.5)', -1);
  check('=SIGN(0)', 0);
  check('=SIGN(Z99)', 0);
  check('=SIGN(A1:A2)', '#VALUE!');

  assert.ok(Math.abs(evaluateExpression('=LN(EXP(1))') - 1) < 1e-12);
  check('=LN(1)', 0);
  check('=LN(0)', '#NUM!');
  check('=LN(-5)', '#NUM!');
  check('=LN(A1:A2)', '#VALUE!');

  check('=LOG10(1000)', 3);
  check('=LOG10(0.01)', -2);
  check('=LOG10(0)', '#NUM!');
  check('=LOG10(A1:A2)', '#VALUE!');

  check('=LOG(1000)', 3);
  check('=LOG(8, 2)', 3);
  check('=LOG(125, 5)', 3);
  check('=LOG(81, 3)', 4);
  check('=LOG(10, 1)', '#DIV/0!');
  check('=LOG(10, -2)', '#NUM!');
  check('=LOG(-10, 2)', '#NUM!');
  check('=LOG(A1:A2, 2)', '#VALUE!');
});

// --- 2D. Text functions: SUBSTITUTE, TEXTJOIN, FIND, SEARCH, PROPER, REPT ---
test('SUBSTITUTE, TEXTJOIN, FIND, SEARCH, PROPER, and REPT obey Excel semantics and 100k output caps', () => {
  const { wb, s } = makeSheet({ A1: 'alpha', A2: '', A3: 'beta', A4: "'", A5: '42' });
  const check = (formula, expected) => {
    setCell(wb, s, 'C1', formula);
    assert.equal(getCellValue(wb, s, 'C1'), expected, formula);
  };

  // SUBSTITUTE
  check('=SUBSTITUTE("a-b-c", "-", "/")', 'a/b/c');
  check('=SUBSTITUTE("a-b-c", "-", "/", 2)', 'a-b/c');
  check('=SUBSTITUTE("a-b-c", "-", "/", 9)', 'a-b-c');
  check('=SUBSTITUTE("abc", "", "x")', 'abc');
  check('=SUBSTITUTE("abc", "a", "b", 0)', '#VALUE!');
  check('=SUBSTITUTE(A1:A3, "a", "b")', '#VALUE!');
  check('=SUBSTITUTE(REPT("a", 50000), "a", "bbb")', '#NUM!');

  // TEXTJOIN
  check('=TEXTJOIN(", ", TRUE, A1:A5)', 'alpha, beta, 42');
  check('=TEXTJOIN("-", FALSE, A1:A3)', 'alpha--beta');
  check('=TEXTJOIN(" / ", TRUE, "one", 2, "", "three")', 'one / 2 / three');
  check('=TEXTJOIN(A1:A2, TRUE, "a", "b")', '#VALUE!');
  check('=TEXTJOIN(",", A1:A2, "a", "b")', '#VALUE!');
  check('=TEXTJOIN(",", TRUE, REPT("x", 60000), REPT("y", 60000))', '#NUM!');

  // FIND (case-sensitive, no wildcards)
  check('=FIND("pad", "Markpad")', 5);
  check('=FIND("Pad", "Markpad")', '#VALUE!');
  check('=FIND("a", "banana", 3)', 4);
  check('=FIND("", "abc", 4)', 4);
  check('=FIND("", "abc", 5)', '#VALUE!');
  check('=FIND("*", "a*b")', 2);
  check('=FIND("*", "axb")', '#VALUE!');
  check('=FIND(A1:A2, "alpha")', '#VALUE!');

  // SEARCH (case-insensitive + safe wildcards)
  check('=SEARCH("PAD", "Markpad")', 5);
  check('=SEARCH("m*d", "xxMarkpad")', 3);
  check('=SEARCH("?a?", "xyzCat")', 4);
  check('=SEARCH("*pad", "Markpad")', 1);
  check('=SEARCH("*pad", "Markpad", 3)', 3);
  check('=SEARCH("a~*b", "xxa*b")', 3);
  check('=SEARCH("a~*b", "xxaxb")', '#VALUE!');
  check('=SEARCH("a~?b", "xxa?b")', 3);
  check('=SEARCH("z", "Markpad")', '#VALUE!');
  check('=SEARCH("a", "abc", 0)', '#VALUE!');
  check('=SEARCH(A1:A2, "alpha")', '#VALUE!');

  // PROPER
  check('=PROPER("hello WORLD")', 'Hello World');
  check('=PROPER("2-way street_name")', '2-Way Street_Name');
  check('=PROPER("café LATTE")', 'Café Latte');
  check('=PROPER("")', '');
  check('=PROPER(A1:A2)', '#VALUE!');

  // REPT
  check('=REPT("ab", 3)', 'ababab');
  check('=REPT("ab", 0)', '');
  check('=REPT("", 1000000)', '');
  check('=REPT("a", -1)', '#VALUE!');
  check('=REPT("a", 100001)', '#NUM!');
  check('=REPT("ab", 50001)', '#NUM!');
  check('=REPT("a", 1e30)', '#NUM!');
  check('=REPT(A1:A2, 2)', '#VALUE!');
});

// --- 3. Smarter Bounded Calculator Ergonomics (vars, ans, unit conversions, spreadsheet isolation) ---
test('evaluateCalculatorExpression handles variables, ans, all 7 unit categories, and incompatible units', () => {
  // Named transient variable assignments & lookup
  const vars = Object.create(null);
  const r1 = evaluateCalculatorExpression('subtotal = $1,200', vars);
  assert.equal(r1.valid, true);
  assert.equal(r1.value, 1200);
  assert.equal(r1.formatted, '1200');
  assert.equal(r1.unit, null);
  assert.deepEqual(r1.assigned, { name: 'subtotal', value: 1200 });
  assert.equal(r1.isEquation, true);
  assert.equal(r1.error, null);
  vars[r1.assigned.name] = r1.assigned.value;

  const r2 = evaluateCalculatorExpression('Tax = 8.25%', vars);
  assert.equal(r2.valid, true);
  assert.deepEqual(r2.assigned, { name: 'tax', value: 0.0825 });
  vars[r2.assigned.name] = r2.assigned.value;

  const r3 = evaluateCalculatorExpression('subtotal * (1 + tax)', vars);
  assert.equal(r3.valid, true);
  assert.equal(r3.value, 1299);
  assert.equal(r3.formatted, '1299');
  assert.equal(r3.assigned, null);
  vars.ans = r3.value;

  const r4 = evaluateCalculatorExpression('ans / 2', vars);
  assert.equal(r4.valid, true);
  assert.equal(r4.value, 649.5);

  // Cell-reference-shaped calculator variable names (e.g. q1) work in calculator
  const rq = evaluateCalculatorExpression('q1 = 50', vars);
  assert.equal(rq.valid, true);
  vars[rq.assigned.name] = rq.assigned.value;
  assert.equal(evaluateCalculatorExpression('q1 * 4', vars).value, 200);

  // Reserved names & == comparison are never treated as assignments
  for (const bad of ['true = 1', 'false = 0', 'pi = 3', 'to = 5', 'in = 5', 'subtotal == 1200', '__proto__ = 1', 'constructor = 1', 'x = ']) {
    const res = evaluateCalculatorExpression(bad, vars);
    assert.equal(res.valid, false, bad);
    assert.equal(res.assigned, null, bad);
  }

  // Unit conversions across all 7 categories
  const conversions = [
    // Length
    ['100 km to mi', 62.1371192237334, 'mi', '62.1371192237334 mi'],
    ['12 in to cm', 30.48, 'cm', '30.48 cm'],
    ['12 in in cm', 30.48, 'cm', '30.48 cm'],
    ['100 cm in in', 39.3700787401575, 'in', '39.3700787401575 in'],
    ['1 yd to ft', 3, 'ft', '3 ft'],
    ['1000 mm to m', 1, 'm', '1 m'],
    ['(50 + 25) km to mi', 46.6028394178, 'mi', '46.6028394178 mi'],
    // Mass
    ['5 lb to kg', 2.26796185, 'kg', '2.26796185 kg'],
    ['16 oz to g', 453.59237, 'g', '453.59237 g'],
    ['1 ton to lb', 2000, 'lb', '2000 lb'],
    ['500 mg to g', 0.5, 'g', '0.5 g'],
    // Temperature (positive, zero, negative, degree symbols)
    ['72 f to c', 22.2222222222222, 'c', '22.2222222222222 c'],
    ['0 c in k', 273.15, 'k', '273.15 k'],
    ['-40 f to c', -40, 'c', '-40 c'],
    ['-40 c to f', -40, 'f', '-40 f'],
    ['32 °f to °c', 0, 'c', '0 c'],
    ['212°f to c', 100, 'c', '100 c'],
    ['273.15 k to c', 0, 'c', '0 c'],
    // Data (SI 1000 vs binary 1024)
    ['2.5 gb to mb', 2500, 'mb', '2500 mb'],
    ['1 kb to b', 1000, 'b', '1000 b'],
    ['1 kib to b', 1024, 'b', '1024 b'],
    ['1 gib to mib', 1024, 'mib', '1024 mib'],
    ['1 tib to gib', 1024, 'gib', '1024 gib'],
    ['1 tb to gb', 1000, 'gb', '1000 gb'],
    // Time
    ['3.5 hr to min', 210, 'min', '210 min'],
    ['500 ms to sec', 0.5, 's', '0.5 s'],
    ['2 d to h', 48, 'hr', '48 hr'],
    ['1 day to min', 1440, 'min', '1440 min'],
    // Area
    ['100 sqft to sqm', 9.290304, 'sqm', '9.290304 sqm'],
    ['100 m2 to ft2', 1076.39104167097, 'sqft', '1076.39104167097 sqft'],
    ['1 acre to sqft', 43560, 'sqft', '43560 sqft'],
    ['1 ha to sqm', 10000, 'sqm', '10000 sqm'],
    // Volume
    ['1000 ml to l', 1, 'l', '1 l'],
    ['1 gal to qt', 4, 'qt', '4 qt'],
    ['1 qt to pt', 2, 'pt', '2 pt'],
    ['1 pt to cup', 2, 'cup', '2 cup'],
    ['1 cup to floz', 8, 'floz', '8 floz'],
    ['1 floz to tbsp', 2, 'tbsp', '2 tbsp'],
    ['1 tbsp to tsp', 3, 'tsp', '3 tsp'],
  ];
  for (const [expr, expectedVal, expectedUnit, expectedFmt] of conversions) {
    const res = evaluateCalculatorExpression(expr);
    assert.equal(res.valid, true, expr);
    assert.ok(Math.abs(res.value - expectedVal) < 1e-9, `${expr}: got ${res.value}, expected ${expectedVal}`);
    assert.equal(res.unit, expectedUnit, expr);
    assert.equal(res.formatted, expectedFmt, expr);
    assert.equal(res.isEquation, true, expr);
    assert.equal(res.error, null, expr);
  }

  // ans + unit conversion & assignment from unit conversion
  const ansConv = evaluateCalculatorExpression('ans km to mi', { ans: 100 });
  assert.equal(ansConv.valid, true);
  assert.equal(ansConv.formatted, '62.1371192237334 mi');
  const assignConv = evaluateCalculatorExpression('dist = 100 km to mi');
  assert.equal(assignConv.valid, true);
  assert.equal(assignConv.unit, 'mi');
  assert.equal(assignConv.assigned?.name, 'dist');

  // Incompatible categories rejected cleanly
  const bad1 = evaluateCalculatorExpression('5 kg to km');
  assert.equal(bad1.valid, false);
  assert.equal(bad1.error, 'Cannot convert kg to km.');
  const bad2 = evaluateCalculatorExpression('10 l to ft');
  assert.equal(bad2.valid, false);
  assert.equal(bad2.error, 'Cannot convert l to ft.');

  // Currency & percents in standard calc expressions
  assert.equal(evaluateCalculatorExpression('$1,200 * 1.08').value, 1296);
  assert.equal(evaluateCalculatorExpression('250 * 15%').value, 37.5);

  // inspectNumericSelection supports unit conversions & vars while staying backwards-compatible
  const sel = inspectNumericSelection('100 km to mi');
  assert.equal(sel.valid, true);
  assert.equal(sel.isEquation, true);
  assert.equal(sel.formatted, '62.1371192237334 mi');
  assert.equal(sel.unit, 'mi');
  assert.equal(sel.text, '100 km to mi');

  const lit = inspectNumericSelection('$1,234.56');
  assert.equal(lit.valid, true);
  assert.equal(lit.value, 1234.56);
  assert.equal(lit.formatted, '1234.56');
  assert.equal(lit.isEquation, false);

  const selVar = inspectNumericSelection('ans * 3', { ans: 14 });
  assert.equal(selVar.valid, true);
  assert.equal(selVar.value, 42);

  // Spreadsheet isolation: =E and unknown variables still return #NAME? in spreadsheets
  assert.throws(() => evaluateExpression('=E'), err => err instanceof FormulaError && err.code === '#NAME?');
  const { wb, s } = makeSheet({ A1: '=E', A2: '=tax', A3: '=ans' });
  assert.equal(getCellValue(wb, s, 'A1'), '#NAME?');
  assert.equal(getCellValue(wb, s, 'A2'), '#NAME?');
  assert.equal(getCellValue(wb, s, 'A3'), '#NAME?');
});

// --- 4. Smart RFC-4180 CSV + TSV paste parser ---
test('parseDelimitedTable parses RFC-4180 TSV & safe CSV while protecting numbers and prose', () => {
  // RFC-4180 TSV (tabs win over commas, preserves multiline & escaped quotes)
  assert.deepEqual(parseDelimitedTable('Name\tPrice\nApple\t$1,234.56\n'), [
    ['Name', 'Price'],
    ['Apple', '$1,234.56'],
  ]);
  assert.deepEqual(parseDelimitedTable('A\t"Line 1\nLine 2"\n"He said ""hi"""\tB'), [
    ['A', 'Line 1\nLine 2'],
    ['He said "hi"', 'B'],
  ]);

  // Multi-row RFC-4180 CSV (with quoted comma, escaped quotes, CRLF, multiline)
  assert.deepEqual(
    parseDelimitedTable('Name,Qty,Price\nApple,3,1.50\n"Pear, Bart",2,2.00'),
    [
      ['Name', 'Qty', 'Price'],
      ['Apple', '3', '1.50'],
      ['Pear, Bart', '2', '2.00'],
    ]
  );
  assert.deepEqual(
    parseDelimitedTable('Item,Note\r\n"A ""quoted"" item","Line 1\r\nLine 2"\r\nPlain,OK\r\n'),
    [
      ['Item', 'Note'],
      ['A "quoted" item', 'Line 1\nLine 2'],
      ['Plain', 'OK'],
    ]
  );
  assert.deepEqual(parseDelimitedTable('1,2\n3,4'), [
    ['1', '2'],
    ['3', '4'],
  ]);

  // Single-row safe CSV
  assert.deepEqual(parseDelimitedTable('Name,Qty,Price'), [['Name', 'Qty', 'Price']]);
  assert.deepEqual(parseDelimitedTable('Apple,3,1.50'), [['Apple', '3', '1.50']]);
  assert.deepEqual(parseDelimitedTable('"Hello, world",42'), [['Hello, world', '42']]);
  assert.deepEqual(parseDelimitedTable('1,2,3'), [['1', '2', '3']]);

  // Single-cell protection: currency, thousands-grouped numbers, English prose
  for (const single of [
    '$1,234.56',
    '1,234,567',
    '1,000',
    '($1,234.50)',
    '€12,50',
    'Hello, world',
    'San Francisco, CA',
    'March 5, 2026',
    'Total: $1,234.56',
    'Over 1,000 items',
    '1,000 dollars',
    '42',
    '',
  ]) {
    assert.deepEqual(parseDelimitedTable(single), [[single]], `single-cell protection: ${single}`);
  }

  // Multi-line column of formatted numbers stays 1 column (never split on thousands comma)
  assert.deepEqual(parseDelimitedTable('$1,234.56\n$2,345.67'), [['$1,234.56'], ['$2,345.67']]);
  assert.deepEqual(parseDelimitedTable('1,000\n2,000\n3,000'), [['1,000'], ['2,000'], ['3,000']]);

  // Mismatched comma counts across prose lines stay 1 column per line
  assert.deepEqual(parseDelimitedTable('Hello, world\nSecond line without comma'), [
    ['Hello, world'],
    ['Second line without comma'],
  ]);
});
