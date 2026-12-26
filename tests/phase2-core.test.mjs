import test from 'node:test';
import assert from 'node:assert/strict';
import { isFenceOpen, isFenceClose, findRawCodeFence } from '../src/core/code-indent.js';
import { utf8Bytes } from '../src/core/file-size.js';
import { findRawCellLinks, rawLinkReplacements, createLinkedInsertion } from '../src/core/linked-cells.js';
import { serializeDocument, parseDocument, extractWorkbookRawSlice, pruneOrphanedLinkedCells, MAX_EXPORTED_TABLE_CELLS } from '../src/core/markdown-workbook.js';
import { evaluateExpression, parseNumberLiteral, formatNumber, FormulaError } from '../src/core/numbers.js';
import { editWorksheetAxis, referenceAtCaret } from '../src/core/sheet-operations.js';
import { createWorkbook, setCell, getCellValue, createEvaluator, validateWorkbook, shiftFormula, renameReferences } from '../src/core/workbook.js';

// --- P0-5: CommonMark fence helpers ---
test('P0-5: isFenceOpen and isFenceClose follow CommonMark fence rules', () => {
  assert.equal(isFenceOpen('```'), '```');
  assert.equal(isFenceOpen('   ````js'), '````');
  assert.equal(isFenceOpen('~~~python'), '~~~');
  assert.equal(isFenceOpen('~~~foo~~~'), '~~~');
  assert.equal(isFenceOpen('~~~`inline`'), '~~~');
  assert.equal(isFenceOpen('```js\r\n'), '```');

  // Non-openers: 4+ spaces, tab, <3 markers, backtick in backtick info string
  assert.equal(isFenceOpen('    ```js'), null);
  assert.equal(isFenceOpen('\t```js'), null);
  assert.equal(isFenceOpen('``js'), null);
  assert.equal(isFenceOpen('```foo```'), null);
  assert.equal(isFenceOpen('```foo``` is inline code'), null);
  assert.equal(isFenceOpen('   ```a`b'), null);

  // Closing fence checks
  assert.equal(isFenceClose('```', '```'), true);
  assert.equal(isFenceClose('````', '```'), true);
  assert.equal(isFenceClose('   ```  \t\r\n', '```'), true);
  assert.equal(isFenceClose('~~~', '~~~'), true);
  assert.equal(isFenceClose('```', '````'), false);
  assert.equal(isFenceClose('~~~', '```'), false);
  assert.equal(isFenceClose('    ```', '```'), false);
  assert.equal(isFenceClose('``` js', '```'), false);
  assert.equal(isFenceClose('```', null), false);
  assert.equal(isFenceClose('```', ''), false);
});

test('P0-5: line-start ```foo``` inline code does not break workbook parsing or raw cell links', () => {
  const wb = createWorkbook();
  const s1 = wb.sheets[0].id;
  setCell(wb, s1, 'A1', '=10+20');
  const spec = createLinkedInsertion(wb, s1, [0], [0]);
  wb.linkedCells = spec.links;
  const body = `Line 1\n\`\`\`foo\`\`\` is inline CommonMark!\n\nTotal: ${spec.markdown}`;
  const saved = serializeDocument(body, wb);
  const parsed = parseDocument(saved);
  assert.deepEqual(parsed.warnings, []);
  assert.equal(parsed.body, body);
  assert.deepEqual(parsed.workbook, wb);

  const links = findRawCellLinks(body);
  assert.equal(links.length, 1);
  assert.equal(links[0].text, '30');

  // 4-backtick fence containing 3-backtick inner lines stays closed properly
  const nested = '````markdown\n```js\nconst x = 1;\n```\n````\n' + spec.markdown;
  assert.equal(findRawCellLinks(nested).length, 1);
  assert.equal(findRawCodeFence('```foo```\nplain', 12), null);
});

// --- P0-6 & P1-7: findRawCellLinks unclosed '[' and tab-indented lines ---
test('P0-6: unclosed "[" earlier on a line never swallows or clobbers a linked cell', () => {
  const line = '[typing note before [100](#markpad-cell-abc)';
  const found = findRawCellLinks(line);
  assert.equal(found.length, 1);
  assert.equal(found[0].id, 'abc');
  assert.equal(found[0].text, '100');
  assert.equal(line.slice(found[0].from, found[0].to), '100');

  const multi = '[one [two [250](#markpad-cell-xyz) and [three';
  const foundMulti = findRawCellLinks(multi);
  assert.equal(foundMulti.length, 1);
  assert.equal(foundMulti[0].id, 'xyz');
  assert.equal(foundMulti[0].text, '250');

  // Escaped brackets inside label still decode cleanly
  const escaped = '[value \\[100\\]](#markpad-cell-esc1)';
  const foundEsc = findRawCellLinks(escaped);
  assert.equal(foundEsc.length, 1);
  assert.equal(foundEsc[0].text, 'value [100]');

  // Unclosed '[' before inline code containing a link still skips inline code
  const inlineCode = '[unclosed `[100](#markpad-cell-abc)` after';
  assert.equal(findRawCellLinks(inlineCode).length, 0);
});

test('P1-7: findRawCellLinks scans tab-indented lines while skipping 4-space code lines', () => {
  const tabLine = '\t[42](#markpad-cell-tab1)\n   \t[43](#markpad-cell-tab2)\n    [44](#markpad-cell-code4)\n';
  const found = findRawCellLinks(tabLine);
  assert.deepEqual(
    found.map(f => ({ id: f.id, text: f.text })),
    [
      { id: 'tab1', text: '42' },
      { id: 'tab2', text: '43' },
    ]
  );
});

// --- P0-8: O(N) error memoization in workbook evaluation ---
test('P0-8: 30-cell IFERROR error DAG evaluates in O(N) (<10 ms) while preserving cycle semantics', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  setCell(wb, s, 'A1', '=1/0');
  for (let i = 2; i <= 30; i++) {
    setCell(wb, s, `A${i}`, `=IFERROR(A${i - 1}, IFERROR(A${i - 1}, 1/0))`);
  }
  const t0 = performance.now();
  const val = createEvaluator(wb)(s, 'A30');
  const elapsed = performance.now() - t0;
  assert.equal(val, '#DIV/0!');
  assert.ok(elapsed < 10, `Expected 30-cell error DAG < 10 ms, took ${elapsed.toFixed(2)} ms`);

  // Cycle-rooted 30-cell DAG also stays O(N) and reports #CYCLE!
  const cycDag = createWorkbook();
  const cs = cycDag.sheets[0].id;
  setCell(cycDag, cs, 'A1', '=B1');
  setCell(cycDag, cs, 'B1', '=A1');
  for (let i = 2; i <= 30; i++) {
    setCell(cycDag, cs, `A${i}`, `=IFERROR(A${i - 1}, IFERROR(A${i - 1}, A${i - 1}))`);
  }
  const t1 = performance.now();
  assert.equal(createEvaluator(cycDag)(cs, 'A30'), '#CYCLE!');
  assert.ok(performance.now() - t1 < 10, 'Cycle-rooted 30-cell DAG must remain O(N)');

  // Direct circular refs still report #CYCLE! for all members
  const cyc = createWorkbook();
  const s2 = cyc.sheets[0].id;
  setCell(cyc, s2, 'A1', '=B1+1');
  setCell(cyc, s2, 'B1', '=A1+1');
  const evCyc = createEvaluator(cyc);
  assert.equal(evCyc(s2, 'A1'), '#CYCLE!');
  assert.equal(evCyc(s2, 'B1'), '#CYCLE!');

  // IFERROR breaking a cycle does not poison inner cycle cell with cached #CYCLE!
  const ifCyc = createWorkbook();
  const s3 = ifCyc.sheets[0].id;
  setCell(ifCyc, s3, 'A1', '=IFERROR(B1, 42)');
  setCell(ifCyc, s3, 'B1', '=A1');
  const evIfCyc = createEvaluator(ifCyc);
  assert.equal(evIfCyc(s3, 'A1'), 42);
  assert.equal(evIfCyc(s3, 'B1'), 42);

  // Ephemeral depth limit error does not poison deep cell when queried directly
  const deep = createWorkbook();
  const s4 = deep.sheets[0].id;
  setCell(deep, s4, 'A1', '7');
  for (let i = 2; i <= 205; i++) setCell(deep, s4, `A${i}`, `=A${i - 1}`);
  const evDeep = createEvaluator(deep);
  assert.equal(evDeep(s4, 'A205'), '#NUM!');
  assert.equal(evDeep(s4, 'A5'), 7);

  // Diamond cycle reports #CYCLE! consistently across all nodes
  const dia = createWorkbook();
  const s5 = dia.sheets[0].id;
  setCell(dia, s5, 'A1', '=B1+C1');
  setCell(dia, s5, 'B1', '=D1');
  setCell(dia, s5, 'C1', '=D1');
  setCell(dia, s5, 'D1', '=B1');
  const evDia = createEvaluator(dia);
  assert.equal(evDia(s5, 'A1'), '#CYCLE!');
  assert.equal(evDia(s5, 'B1'), '#CYCLE!');
  assert.equal(evDia(s5, 'C1'), '#CYCLE!');
  assert.equal(evDia(s5, 'D1'), '#CYCLE!');
});

// --- P0-9: Bounded sparse Markdown table export ---
test('P0-9: oversized sheets fall back to bounded sparse table with lossless v2 metadata', () => {
  for (const addr of ['A100001', 'Z5000', 'XFD1048576']) {
    const wb = createWorkbook();
    const s = wb.sheets[0].id;
    setCell(wb, s, 'A1', '10');
    setCell(wb, s, addr, '=A1*3');
    const md = serializeDocument('Important prose', wb);
    assert.ok(md.length < 4096, `Oversized export for ${addr} should stay compact`);
    assert.match(md, /<!-- markpad:workbook:v2:start -->/);
    assert.match(md, /\| Cell \| Value \|/);
    assert.match(md, new RegExp(`\\| ${addr} \\| 30 \\|`));
    const parsed = parseDocument(md);
    assert.deepEqual(parsed.warnings, []);
    assert.equal(parsed.body, 'Important prose');
    assert.deepEqual(parsed.workbook, wb);

    // Outside edit to sparse table is still detected as a conflict
    const tampered = md.replace(`| ${addr} | 30 |`, `| ${addr} | 999 |`);
    const conflict = parseDocument(tampered);
    assert.equal(conflict.warnings.length, 1);
    assert.equal(conflict.body, tampered);
  }

  // Mixed workbook: Sheet 1 normal dense, Sheet 2 oversized sparse
  const mixed = createWorkbook();
  setCell(mixed, mixed.sheets[0].id, 'A1', 'hello');
  mixed.sheets.push({ id: 'far', name: 'Far', cells: { XFD1048576: '99' } });
  const md = serializeDocument('Note', mixed);
  assert.match(md, /## Data\n\n\| A \|/);
  assert.match(md, /## Far\n\n\| Cell \| Value \|\n\| --- \| --- \|\n\| XFD1048576 \| 99 \|/);
  const reparsed = parseDocument(md);
  assert.deepEqual(reparsed.warnings, []);
  assert.deepEqual(reparsed.workbook, mixed);

  // Sparse cap when sheet 1 already uses the full 100,000-cell budget
  const capped = createWorkbook();
  setCell(capped, capped.sheets[0].id, 'CV1000', '1'); // 100 * 1000 = 100,000 dense cells
  capped.sheets.push({ id: 'extra', name: 'Extra', cells: { A1: '10', B2: '20' } });
  const mdCapped = serializeDocument('', capped);
  assert.match(mdCapped, /stored in Markpad metadata/);
  const parsedCapped = parseDocument(mdCapped);
  assert.deepEqual(parsedCapped.warnings, []);
  assert.deepEqual(parsedCapped.workbook, capped);
  assert.ok(MAX_EXPORTED_TABLE_CELLS === 100000);
});

// --- P1-1: Operator token type checks ---
test('P1-1: operator-matching string literals are never consumed as syntax operators', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  setCell(wb, s, 'A1', 'foo');
  setCell(wb, s, 'B1', 'bar');
  setCell(wb, s, 'C1', '=CONCAT(A1, "-", B1)');
  setCell(wb, s, 'C2', '=A1 & "-" & B1');
  setCell(wb, s, 'C3', '=IF(1>0, "+", "-")');
  setCell(wb, s, 'C4', '=IF(1<0, "+", "-")');
  setCell(wb, s, 'C5', '=CONCAT("(", A1, ")")');
  setCell(wb, s, 'C6', '="+" & "-" & "*" & "/" & "=" & "<>" & "," & ";" & ":" & "%" & "^" & "&"');
  setCell(wb, s, 'C7', '="-" = "-"');
  setCell(wb, s, 'C8', '="(" <> ")"');
  const ev = createEvaluator(wb);
  assert.equal(ev(s, 'C1'), 'foo-bar');
  assert.equal(ev(s, 'C2'), 'foo-bar');
  assert.equal(ev(s, 'C3'), '+');
  assert.equal(ev(s, 'C4'), '-');
  assert.equal(ev(s, 'C5'), '(foo)');
  assert.equal(ev(s, 'C6'), '+-*/=<>,;:%^&');
  assert.equal(ev(s, 'C7'), true);
  assert.equal(ev(s, 'C8'), true);
});

// --- P1-2: Unified sheet-qualified cell & range grammar ---
test('P1-2: quoted sheet names with "!", unquoted names with spaces, and repeated-prefix ranges work consistently', () => {
  // Quoted sheet name containing '!'
  const wb = createWorkbook();
  const s1 = wb.sheets[0].id;
  wb.sheets.push({ id: 'bang', name: 'Budget!2026', cells: { A1: '10', A2: '20', A3: '30' } });
  setCell(wb, s1, 'A1', "='Budget!2026'!A1");
  setCell(wb, s1, 'A2', "=SUM('Budget!2026'!A1:'Budget!2026'!A3)");
  assert.equal(getCellValue(wb, s1, 'A1'), 10);
  assert.equal(getCellValue(wb, s1, 'A2'), 60);

  const insertedBang = editWorksheetAxis(wb, 'bang', 'row', 0, { remove: false, count: 1 });
  assert.equal(insertedBang.sheets[0].cells.A1, "='Budget!2026'!A2");
  assert.equal(insertedBang.sheets[0].cells.A2, "=SUM('Budget!2026'!A2:'Budget!2026'!A4)");
  assert.equal(getCellValue(insertedBang, s1, 'A1'), 10);
  assert.equal(getCellValue(insertedBang, s1, 'A2'), 60);

  const deletedBang = editWorksheetAxis(wb, 'bang', 'row', 0, { remove: true, count: 1 });
  assert.equal(deletedBang.sheets[0].cells.A1, '=#REF!');
  assert.equal(deletedBang.sheets[0].cells.A2, "=SUM('Budget!2026'!A1:'Budget!2026'!A2)");
  assert.equal(getCellValue(deletedBang, s1, 'A2'), 50);

  assert.equal(shiftFormula("='Budget!2026'!A1", 1, 2), "='Budget!2026'!C2");
  assert.equal(renameReferences("='Budget!2026'!A1 + SUM('Budget!2026'!A1:'Budget!2026'!A3)", 'Budget!2026', 'Budget 2027'), "='Budget 2027'!A1 + SUM('Budget 2027'!A1:'Budget 2027'!A3)");
  assert.equal(referenceAtCaret("='Budget!2026'!A1", 5), null);
  assert.equal(referenceAtCaret("='Budget!2026'!A1", 16)?.text, 'A1');

  // Unquoted sheet name with space ("Data 2", Markpad default 2nd tab)
  const wb2 = createWorkbook();
  const d1 = wb2.sheets[0].id;
  wb2.sheets.push({ id: 'd2', name: 'Data 2', cells: { A1: '99', A2: '1' } });
  setCell(wb2, d1, 'B1', '=Data 2!A1');
  assert.equal(getCellValue(wb2, d1, 'B1'), 99);

  // Editing "Data" must NOT shift "Data 2!A1"
  const afterD1 = editWorksheetAxis(wb2, d1, 'row', 0);
  assert.equal(afterD1.sheets[0].cells.B2, '=Data 2!A1');
  assert.equal(getCellValue(afterD1, d1, 'B2'), 99);

  // Editing "Data 2" MUST shift "Data 2!A1" -> "Data 2!A2"
  const afterD2 = editWorksheetAxis(wb2, 'd2', 'row', 0);
  assert.equal(afterD2.sheets[0].cells.B1, '=Data 2!A2');
  assert.equal(getCellValue(afterD2, d1, 'B1'), 99);

  assert.equal(shiftFormula('=Q1 2026!A1', 1, 0), '=Q1 2026!A2');
  assert.equal(renameReferences('=Data 2!A1 + Data!A1 + (Data!=5)', 'Data 2', 'Summary'), "='Summary'!A1 + Data!A1 + (Data!=5)");
  assert.equal(renameReferences('=A1!=5', 'A1', 'Renamed'), '=A1!=5');
  assert.equal(referenceAtCaret('=A1 data!B2', 2), null);
  assert.equal(referenceAtCaret('=A1 data!B2', 10)?.text, 'B2');

  // Repeated-prefix ranges =SUM(Src!A1:Src!A3)
  const wb3 = createWorkbook();
  const m1 = wb3.sheets[0].id;
  wb3.sheets.push({ id: 'src', name: 'Src', cells: { A1: '10', A2: '20', A3: '30' } });
  setCell(wb3, m1, 'A1', '=SUM(Src!A1:Src!A3)');
  const shrunk = editWorksheetAxis(wb3, 'src', 'row', 0, { remove: true, count: 1 });
  assert.equal(shrunk.sheets[0].cells.A1, '=SUM(Src!A1:Src!A2)');
  assert.equal(getCellValue(shrunk, m1, 'A1'), 50);

  const wiped = editWorksheetAxis(wb3, 'src', 'row', 0, { remove: true, count: 3 });
  assert.equal(wiped.sheets[0].cells.A1, '=SUM(#REF!)');
});

// --- P1-3: Scalar functions reject range arguments ---
test('P1-3: only aggregate functions flatten ranges; scalar functions reject ranges with #VALUE!', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  setCell(wb, s, 'A1', '2');
  setCell(wb, s, 'A2', '3');
  setCell(wb, s, 'B1', 'hello');
  setCell(wb, s, 'B2', 'world');

  // Aggregates accept ranges
  const aggregates = [
    ['=SUM(A1:A2)', 5],
    ['=AVERAGE(A1:A2)', 2.5],
    ['=MIN(A1:A2)', 2],
    ['=MAX(A1:A2)', 3],
    ['=COUNT(A1:A2)', 2],
    ['=COUNTA(A1:A2)', 2],
    ['=AND(A1:A2)', true],
    ['=OR(A1:A2)', true],
    ['=CONCAT(B1:B2)', 'helloworld'],
    ['=CONCATENATE(B1:B2)', 'helloworld'],
  ];
  for (const [formula, expected] of aggregates) {
    setCell(wb, s, 'D1', formula);
    assert.equal(getCellValue(wb, s, 'D1'), expected, formula);
  }

  // Scalar functions reject ranges with #VALUE!
  const scalarWithRanges = [
    '=ROUND(A1:A2)',
    '=ROUND(1.5, A1:A2)',
    '=ROUNDUP(A1:A2)',
    '=ROUNDDOWN(A1:A2)',
    '=FLOOR(A1:A2)',
    '=CEILING(A1:A2)',
    '=MOD(A1:A2, 2)',
    '=POWER(A1:A2, 5)',
    '=ABS(A1:A2)',
    '=SQRT(A1:A2)',
    '=INT(A1:A2)',
    '=NOT(A1:A2)',
    '=EXP(A1:A2)',
    '=LEN(B1:B2)',
    '=LOWER(B1:B2)',
    '=UPPER(B1:B2)',
    '=TRIM(B1:B2)',
    '=LEFT(B1:B2, 2)',
    '=RIGHT(B1:B2, 2)',
    '=MID(B1:B2, 1, 2)',
    '=IF(A1:A2, 1, 2)',
    '=IF(TRUE, A1:A2, 0)',
    '=IF(FALSE, 0, A1:A2)',
    '=A1:A2 & "x"',
    '=A1:A2 = 2',
  ];
  for (const formula of scalarWithRanges) {
    setCell(wb, s, 'D1', formula);
    assert.equal(getCellValue(wb, s, 'D1'), '#VALUE!', formula);
  }

  // Lazy IF still skips untaken branch; IFERROR rejects range fallback
  setCell(wb, s, 'D1', '=IF(TRUE, 5, A1:A2)');
  assert.equal(getCellValue(wb, s, 'D1'), 5);
  setCell(wb, s, 'D1', '=IFERROR(A1:A2, 99)');
  assert.equal(getCellValue(wb, s, 'D1'), 99);
  setCell(wb, s, 'D1', '=IFERROR(1/0, A1:A2)');
  assert.equal(getCellValue(wb, s, 'D1'), '#VALUE!');

  // Scalar text functions work on scalar values
  assert.equal(evaluateExpression('=LOWER("HeLLo")'), 'hello');
  assert.equal(evaluateExpression('=UPPER("HeLLo")'), 'HELLO');
  assert.equal(evaluateExpression('=TRIM("  a   b  ")'), 'a b');
  assert.equal(evaluateExpression('=LEFT("Markpad", 4)'), 'Mark');
  assert.equal(evaluateExpression('=RIGHT("Markpad", 3)'), 'pad');
  assert.equal(evaluateExpression('=MID("Markpad", 5, 3)'), 'pad');
});

// --- P1-4: Decimal-safe ROUND / ROUNDUP / ROUNDDOWN / FLOOR / CEILING / MOD ---
test('P1-4: decimal-safe ROUND, ROUNDUP, ROUNDDOWN, FLOOR, CEILING, and MOD handle float and negative edge cases', () => {
  const cases = [
    ['=ROUNDDOWN(19.99, 2)', 19.99],
    ['=ROUNDDOWN(1.15, 2)', 1.15],
    ['=ROUNDDOWN(0.29, 2)', 0.29],
    ['=ROUNDUP(0.07, 2)', 0.07],
    ['=ROUNDUP(0.14, 2)', 0.14],
    ['=ROUNDUP(0.1+0.2, 1)', 0.3],
    ['=ROUND(1.005, 2)', 1.01],
    ['=ROUND(35.855, 2)', 35.86],
    ['=ROUND(0.005, 2)', 0.01],
    ['=ROUNDDOWN(0.005, 2)', 0],
    ['=ROUNDUP(0.005, 2)', 0.01],
    ['=ROUND(5, -1)', 10],
    ['=ROUND(-1.25, 1)', -1.3],
    ['=ROUND(125, -1)', 130],
    ['=ROUNDDOWN(199.9, -1)', 190],
    ['=ROUNDUP(0.001, 1)', 0.1],
    ['=ROUNDDOWN(0.001, 1)', 0],
    ['=ROUNDDOWN(-19.99, 2)', -19.99],
    ['=ROUNDUP(-0.07, 2)', -0.07],
    ['=ROUNDUP(-1.11, 1)', -1.2],
    ['=ROUNDDOWN(-1.19, 1)', -1.1],
    ['=ROUND(1e200, 200)', 1e200],
    ['=ROUND(1234567890123456, 0)', 1234567890123456],
    ['=FLOOR(0.3, 0.1)', 0.3],
    ['=FLOOR(0.29, 0.01)', 0.29],
    ['=CEILING(0.07, 0.01)', 0.07],
    ['=CEILING(0.1+0.2, 0.1)', 0.3],
    ['=FLOOR(-0.07, 0.01)', -0.07],
    ['=CEILING(-0.3, 0.1)', -0.3],
    ['=FLOOR(-2.3, 1)', -3],
    ['=CEILING(-2.3, 1)', -2],
    ['=FLOOR(5, 0)', 0],
    ['=CEILING(5, 0)', 0],
    ['=FLOOR(1234567890123456, 10)', 1234567890123450],
    ['=CEILING(1234567890123456, 10)', 1234567890123460],
    ['=MOD(0.3, 0.1)', 0],
    ['=MOD(0.7, 0.1)', 0],
    ['=MOD(1, 0.3)', 0.1],
    ['=MOD(-1, 0.3)', 0.2],
    ['=MOD(0.1+0.2, 0.1)', 0],
    ['=MOD(-0.3, 0.1)', 0],
    ['=MOD(0.3, -0.1)', 0],
    ['=MOD(0.3, 0.2)', 0.1],
    ['=MOD(-3, 2)', 1],
    ['=MOD(3, -2)', -1],
    ['=MOD(-3, -2)', -1],
    ['=MOD(1000000000000001, 2)', 1],
  ];
  for (const [formula, expected] of cases) {
    assert.equal(evaluateExpression(formula), expected, formula);
  }
  assert.throws(() => evaluateExpression('=MOD(5, 0)'), err => err instanceof FormulaError && err.code === '#DIV/0!');
});

// --- P1-5 & P2-5: formatNumber, =($5), text formatting, comparisons, E vs PI/EXP(1) ---
test('P1-5 & P2-5: safe integers, =($5) consistency, clean text formatting, total comparison order, and no bare E', () => {
  // 16-digit safe integer formatting
  assert.equal(formatNumber(1234567890123456), '1234567890123456');
  assert.equal(formatNumber(9007199254740991), '9007199254740991');
  assert.equal(formatNumber(-9007199254740991), '-9007199254740991');

  // Literal ($5) vs formula =($5) and =($5)+0
  assert.equal(parseNumberLiteral('($5)'), -5);
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  setCell(wb, s, 'A1', '($5)');
  setCell(wb, s, 'A2', '=($5)');
  setCell(wb, s, 'A3', '=($5)+0');
  const ev = createEvaluator(wb);
  assert.equal(ev(s, 'A1'), -5);
  assert.equal(ev(s, 'A2'), 5);
  assert.equal(ev(s, 'A3'), 5);

  // Clean formatting in &, CONCAT, CONCATENATE, LEN
  assert.equal(evaluateExpression('="Sum: " & (0.1 + 0.2)'), 'Sum: 0.3');
  assert.equal(evaluateExpression('=CONCAT("Sum: ", 0.1 + 0.2)'), 'Sum: 0.3');
  assert.equal(evaluateExpression('=CONCATENATE(TRUE, "-", FALSE)'), 'TRUE-FALSE');
  assert.equal(evaluateExpression('="Val: " & TRUE'), 'Val: TRUE');
  assert.equal(evaluateExpression('=LEN(0.1 + 0.2)'), 3);
  assert.equal(evaluateExpression('=LEN(TRUE)'), 4);
  assert.equal(evaluateExpression('=LEN(FALSE)'), 5);

  // Comparison consistency & total ordering for explicit typed values: number < string < boolean
  const cwb = createWorkbook();
  const cs = cwb.sheets[0].id;
  // A1 is explicit empty string (""), A2 is 0, A3 is "abc", A4 is FALSE, A5 is TRUE, A6 is 5; Z99 is untouched empty
  setCell(cwb, cs, 'A1', "'");
  setCell(cwb, cs, 'A2', '0');
  setCell(cwb, cs, 'A3', 'abc');
  setCell(cwb, cs, 'A4', 'FALSE');
  setCell(cwb, cs, 'A5', 'TRUE');
  setCell(cwb, cs, 'A6', '5');
  const cells = ['A2', 'A6', 'A1', 'A3', 'A4', 'A5']; // sorted ascending: 0 < 5 < "" < "abc" < FALSE < TRUE
  for (let i = 0; i < cells.length; i++) {
    for (let j = 0; j < cells.length; j++) {
      const a = cells[i], b = cells[j];
      setCell(cwb, cs, 'C1', `=${a}=${b}`);
      setCell(cwb, cs, 'C2', `=${a}<>${b}`);
      setCell(cwb, cs, 'C3', `=${a}<${b}`);
      setCell(cwb, cs, 'C4', `=${a}<=${b}`);
      setCell(cwb, cs, 'C5', `=${a}>${b}`);
      setCell(cwb, cs, 'C6', `=${a}>=${b}`);
      const cev = createEvaluator(cwb);
      const eq = cev(cs, 'C1'), ne = cev(cs, 'C2'), lt = cev(cs, 'C3'), le = cev(cs, 'C4'), gt = cev(cs, 'C5'), ge = cev(cs, 'C6');
      assert.equal(eq, i === j, `${a}=${b}`);
      assert.equal(ne, i !== j, `${a}<>${b}`);
      assert.equal(lt, i < j, `${a}<${b}`);
      assert.equal(le, i <= j, `${a}<=${b}`);
      assert.equal(gt, i > j, `${a}>${b}`);
      assert.equal(ge, i >= j, `${a}>=${b}`);
      assert.equal(Number(lt) + Number(eq) + Number(gt), 1, `trichotomy ${a} vs ${b}`);
    }
  }

  // P1-GATE2-1: untouched empty cells coerce to peer zero-value (0 / "" / FALSE), while explicit strings stay > numbers
  const blankChecks = [
    ['=Z99=0', true],
    ['=0=Z99', true],
    ['=Z99=""', true],
    ['=""=Z99', true],
    ['=Z99=FALSE', true],
    ['=Z99=TRUE', false],
    ['=Z99=Z98', true],
    ['=Z99>100', false],
    ['=Z99>0', false],
    ['=Z99<5', true],
    ['=Z99>-5', true],
    ['=IF(Z99>100,"OVER","OK")', 'OK'],
    ['="abc">100', true],
    ['=A1>100', true],
    ['=A1=0', false],
  ];
  for (const [formula, expected] of blankChecks) {
    setCell(cwb, cs, 'D1', formula);
    assert.equal(getCellValue(cwb, cs, 'D1'), expected, formula);
  }

  // No bare E; keep PI, PI(), and EXP(1)
  assert.throws(() => evaluateExpression('=E'), err => err instanceof FormulaError && err.code === '#NAME?');
  assert.equal(evaluateExpression('=PI'), Math.PI);
  assert.equal(evaluateExpression('=PI()'), Math.PI);
  assert.equal(evaluateExpression('=EXP(1)'), Math.E);
  assert.equal(evaluateExpression('=EXP(0)'), 1);
});

// --- P1-6: BOM preservation & CRLF workbook appendix ---
test('P1-6: UTF-8 BOM parity and CRLF-consistent workbook appendix', () => {
  const wb = createWorkbook();
  setCell(wb, wb.sheets[0].id, 'A1', '42');

  // BOM with empty body, heading, and line-0 fence
  for (const body of ['\uFEFF', '\uFEFF# Heading\n', '\uFEFF```js\ncode\n```\n', '\uFEFF```foo``` inline\n']) {
    const saved = serializeDocument(body, wb);
    assert.ok(saved.startsWith('\uFEFF'), 'BOM retained at offset 0');
    const parsed = parseDocument(saved);
    assert.deepEqual(parsed.warnings, []);
    assert.equal(parsed.body, body);
    assert.deepEqual(parsed.workbook, wb);
    assert.equal(serializeDocument(parsed.body, parsed.workbook), saved);
  }

  // Unclosed fence starting after BOM stays untouched
  const fencedWithBom = '\uFEFF```markdown\n' + serializeDocument('', wb);
  const fencedParsed = parseDocument(fencedWithBom);
  assert.equal(fencedParsed.body, fencedWithBom);
  assert.deepEqual(fencedParsed.workbook.sheets[0].cells, {});

  // CRLF bodies emit pure CRLF appendix (zero stray LF) and round-trip byte-for-byte
  for (const body of ['\r\n', '\r\n\r\n', 'Line 1\r\nLine 2', 'Line 1\r\nLine 2\r\n', 'Line 1\r\n\r\n', '\uFEFFHello\r\n']) {
    const saved = serializeDocument(body, wb);
    assert.equal(/(?<!\r)\n/.test(saved), false, `No stray LF in CRLF export for ${JSON.stringify(body)}`);
    const parsed = parseDocument(saved);
    assert.deepEqual(parsed.warnings, []);
    assert.equal(parsed.body, body);
    assert.deepEqual(parsed.workbook, wb);
    assert.equal(serializeDocument(parsed.body, parsed.workbook), saved);
  }

  // Explicit options.useCRLF overrides
  const forcedCRLF = serializeDocument('Plain LF\nbody', wb, { useCRLF: true });
  assert.ok(forcedCRLF.endsWith('<!-- markpad:workbook:v1:end -->\r\n'));
  assert.equal(parseDocument(forcedCRLF).body, 'Plain LF\nbody');

  const forcedLF = serializeDocument('CRLF\r\nbody', wb, { useCRLF: false });
  assert.ok(forcedLF.endsWith('<!-- markpad:workbook:v1:end -->\n'));
  assert.ok(!forcedLF.endsWith('\r\n'));
  assert.equal(parseDocument(forcedLF).body, 'CRLF\r\nbody');
});

// --- P1-8: Object.prototype safety on workbook.linkedCells ---
test('P1-8: workbook.linkedCells uses null prototype and ignores Object.prototype keys', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  setCell(wb, s, 'A1', '42');
  const spec = createLinkedInsertion(wb, s, [0], [0]);
  assert.equal(Object.getPrototypeOf(spec.links), null);

  wb.linkedCells = { real1: { sheetId: s, address: 'A1', lastText: '42' } };
  const validated = validateWorkbook(wb);
  assert.equal(Object.getPrototypeOf(validated.linkedCells), null);

  const src = 'Keep [a](#markpad-cell-toString) [b](#markpad-cell-constructor) [c](#markpad-cell-valueOf) [d](#markpad-cell-hasOwnProperty) [e](#markpad-cell-__proto__)';
  assert.deepEqual(rawLinkReplacements(src, wb), []);
  assert.deepEqual(rawLinkReplacements(src, validated), []);
});

// --- P1-12: Zero-allocation utf8Bytes parity with TextEncoder ---
test('P1-12: utf8Bytes matches TextEncoder across ASCII, BMP, surrogate pairs, and lone surrogates', () => {
  const encoder = new TextEncoder();
  const samples = [
    '',
    'hello world',
    '\x00\x7f',
    '\u0080é£\u07ff',
    '\u0800\ufeff\u202f中文\ud7ff\ue000\uffff',
    '📝🚀𠮷👨‍👩‍👧‍👦',
    '\ud800',
    '\udbff',
    '\ud800a',
    '\ud800\ud800\udc00',
    '\udc00',
    '\udfff',
    '\udc00\ud800',
    'mix £25\r\n📝 \ud83d end \udc00\ud83d\udcdd',
  ];
  for (const sample of samples) {
    assert.equal(utf8Bytes(sample), encoder.encode(sample).byteLength, JSON.stringify(sample));
  }
  assert.equal(utf8Bytes(null), 0);
  assert.equal(utf8Bytes(undefined), 0);
});

// --- P1-13: Appendix cache invalidation, extractWorkbookRawSlice, and AST cache ---
test('P1-13: serializeDocument cache handles direct workbook mutations and stays fast on prose edits', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  for (let r = 1; r <= 200; r++) {
    setCell(wb, s, `A${r}`, String(r));
    setCell(wb, s, `B${r}`, `=A${r}*2+1`);
    setCell(wb, s, `C${r}`, `=SUM(A1:A${r})`);
  }
  const first = serializeDocument('Draft paragraph 1', wb);
  assert.match(first, /\| 3 \|/);

  // Repeated prose edits hit appendix cache
  const t0 = performance.now();
  for (let i = 0; i < 20; i++) {
    const out = serializeDocument(`Draft paragraph ${i}`, wb);
    assert.ok(out.startsWith(`Draft paragraph ${i}\n\n<!-- markpad:workbook:`));
  }
  const cacheMs = performance.now() - t0;
  assert.ok(cacheMs < 80, `20 cached prose serializations should be fast, took ${cacheMs.toFixed(2)} ms`);

  // Direct in-place mutation MUST invalidate cache immediately
  wb.sheets[0].cells.A1 = '100';
  const mutated = serializeDocument('Draft paragraph 1', wb);
  assert.match(mutated, /\| 201 \|/);
  assert.notEqual(mutated, first);

  // extractWorkbookRawSlice fast path and exact slicing
  assert.deepEqual(extractWorkbookRawSlice('Plain markdown doc'), {
    hasWorkbook: false,
    startOffset: -1,
    bodySlice: 'Plain markdown doc',
    trailer: '',
  });
  const slice = extractWorkbookRawSlice(mutated);
  assert.equal(slice.hasWorkbook, true);
  assert.equal(slice.bodySlice + slice.trailer, mutated);
  assert.ok(slice.trailer.startsWith('<!-- markpad:workbook:'));

  const bomSaved = serializeDocument('\uFEFFHello', wb);
  const bomSlice = extractWorkbookRawSlice(bomSaved);
  assert.equal(bomSlice.hasWorkbook, true);
  assert.equal(bomSlice.bodySlice + bomSlice.trailer, bomSaved);

  // AST cache handles >4096 distinct formulas (bounded eviction) and context reuse
  for (let i = 0; i < 4200; i++) {
    assert.equal(evaluateExpression(`=${i}+1`), i + 1);
  }
  const ctxA = { resolveReference: () => 10 };
  const ctxB = { resolveReference: () => 25 };
  assert.equal(evaluateExpression('=A1*2', ctxA), 20);
  assert.equal(evaluateExpression('=A1*2', ctxB), 50);
});

// --- P2-7: pruneOrphanedLinkedCells ---
test('P2-7: pruneOrphanedLinkedCells prunes only absent IDs without auto-pruning inside serializeDocument', () => {
  const wb = createWorkbook();
  const s = wb.sheets[0].id;
  wb.linkedCells = Object.assign(Object.create(null), {
    abc: { sheetId: s, address: 'A1', lastText: '' },
    abcdef: { sheetId: s, address: 'B1', lastText: '' },
  });

  // serializeDocument MUST NOT auto-prune intentionally registered links on empty workbook
  const keptOnEmptyBody = serializeDocument('', wb);
  assert.match(keptOnEmptyBody, /<!-- markpad:workbook:v2:start -->/);

  // Prefix trap: body contains only #markpad-cell-abcdef, NOT #markpad-cell-abc
  const bodyOne = 'Value: [x](#markpad-cell-abcdef)';
  assert.equal(pruneOrphanedLinkedCells(wb, bodyOne), true);
  assert.equal(Object.getPrototypeOf(wb.linkedCells), null);
  assert.deepEqual(Object.keys(wb.linkedCells), ['abcdef']);
  assert.equal(pruneOrphanedLinkedCells(wb, bodyOne), false);

  // Removing all references removes linkedCells so serializeDocument emits plain body
  assert.equal(pruneOrphanedLinkedCells(wb, 'Plain text'), true);
  assert.equal(wb.linkedCells, undefined);
  assert.equal(serializeDocument('Plain text', wb), 'Plain text');
  assert.equal(pruneOrphanedLinkedCells(wb, 'Plain text'), false);
});
