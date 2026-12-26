import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import {
  FIND_META,
  MAX_FIND_MATCHES,
  MAX_FIND_DECORATIONS,
  findTextMatches,
  findDocMatches,
  computeFindDecorations,
  createFindHighlight,
} from '../src/ui/find-highlight.js';
import { inspectNumericSelection, evaluateCalculatorExpression, formatNumber } from '../src/core/numbers.js';

function createVendorRealm() {
  const ctx = { console, performance };
  ctx.globalThis = ctx;
  ctx.self = ctx;
  ctx.window = ctx;
  vm.createContext(ctx);
  vm.runInContext(readFileSync('vendor/editor-runtime.js', 'utf8'), ctx);
  return ctx;
}

test('P1-GATE2-2: .tableWrapper content-visibility:auto selector and TableGhostView DisplayLock outer-DOM guard', () => {
  const css = readFileSync('src/styles.css', 'utf8');
  assert.match(
    css,
    /#rich-editor\.large-document \.tiptap>:is\(\.tableWrapper,table\):not\(\.markpad-responsive-table\):not\(:has\(>\.markpad-responsive-table\)\)\{content-visibility:auto;contain-intrinsic-size:auto 140px\}/,
  );

  // Extract TableGhostView directly from src/ui/table-editing.js and verify
  // visibleTableIndices ONLY measures nodeDOM outer boxes and NEVER calls
  // querySelector('table') or tableDomAndRect on offscreen tables.
  const tableEditingSrc = readFileSync('src/ui/table-editing.js', 'utf8');
  const classStart = tableEditingSrc.indexOf('class TableGhostView{');
  const classEnd = tableEditingSrc.indexOf('export const ExpandableTables=');
  assert.ok(classStart >= 0 && classEnd > classStart);

  const ctx = {};
  ctx.globalThis = ctx;
  vm.runInNewContext(`${tableEditingSrc.slice(classStart, classEnd)}\nglobalThis.TableGhostView = TableGhostView;`, ctx);
  const { TableGhostView } = ctx;

  let querySelectorCalls = 0;
  let tableDomAndRectCalls = 0;
  let outerRectCalls = 0;

  // 100 tables spaced every 200px (each 140px tall): tables 25..29 intersect [5000, 5800]
  const tables100 = Array.from({ length: 100 }, (_, i) => ({ pos: i * 100 }));
  const mock100 = {
    view: {
      nodeDOM(pos) {
        const idx = pos / 100;
        return {
          getBoundingClientRect() {
            outerRectCalls++;
            return { top: idx * 200, bottom: idx * 200 + 140 };
          },
          querySelector() {
            querySelectorCalls++;
            throw new Error('DisplayLock violation: querySelector called during visibleTableIndices');
          },
        };
      },
    },
    tableDomAndRect() {
      tableDomAndRectCalls++;
      throw new Error('DisplayLock violation: tableDomAndRect called during visibleTableIndices');
    },
  };

  const visible100 = [...TableGhostView.prototype.visibleTableIndices.call(mock100, tables100, 5000, 5800)];
  assert.deepEqual(visible100, [25, 26, 27, 28, 29]);
  assert.equal(querySelectorCalls, 0);
  assert.equal(tableDomAndRectCalls, 0);
  assert.ok(outerRectCalls < 25, `expected O(log N + K) outer rect reads, got ${outerRectCalls}`);

  // Also verify <= 16 tables path skips offscreen tables without calling querySelector
  const tables10 = Array.from({ length: 10 }, (_, i) => ({ pos: i * 100 }));
  const visible10 = [...TableGhostView.prototype.visibleTableIndices.call(mock100, tables10, 400, 750)];
  assert.deepEqual(visible10, [2, 3]);
  assert.equal(querySelectorCalls, 0);
  assert.equal(tableDomAndRectCalls, 0);
});

test('P2-GATE2-4: 600x420 @ 150% DPI media query rules, multi-MB debounce thresholds, and renameReferences dedup', () => {
  const css = readFileSync('src/styles.css', 'utf8');
  const mqStart = css.indexOf('@media(max-height:560px){');
  assert.ok(mqStart >= 0, 'expected @media(max-height:560px) block');
  const mqBlock = css.slice(mqStart, css.indexOf('\n}', mqStart) + 2);

  assert.match(mqBlock, /#sidebar #calculator\{overflow-y:auto\}/);
  assert.match(mqBlock, /#calc-result\{height:24px;font-size:19px;padding:1px 12px 0\}/);
  assert.match(mqBlock, /#calc-keys\{grid-template-rows:repeat\(5,17px\);gap:2px\}/);
  assert.match(mqBlock, /#calculator \.insert-button\{height:21px;[^}]*margin-top:2px\}/);
  assert.match(mqBlock, /#sidebar \.sheet-insert\{flex:0 0 24px;min-height:24px;margin:3px 6px 4px\}/);

  // Multi-MB Formatted debounce (>500_000 -> 1800ms sizeStatus, 900ms/6000ms checkpoints)
  const mainSrc = readFileSync('src/main.js', 'utf8');
  assert.match(mainSrc, /VERY_LARGE_FORMATTED_THRESHOLD\s*=\s*500_000/);
  assert.match(mainSrc, /isVeryLargeFormatted\(\)\?1800:750/);
  assert.match(mainSrc, /veryLarge\?900:350/);
  assert.match(mainSrc, /veryLarge\?6000:2000/);

  // SpreadsheetView imports renameReferences from ../core/workbook.js without duplicate local helper
  const sheetSrc = readFileSync('src/ui/spreadsheet.js', 'utf8');
  assert.match(sheetSrc, /import\s*\{[\s\S]*\brenameReferences\b[\s\S]*\}\s*from\s*'\.\.\/core\/workbook\.js'/);
  assert.doesNotMatch(sheetSrc, /function\s+renameReferences\s*\(/);
});

test('Find/Replace match engine supports Aa case-sensitive, W whole-word, .* regex, invalid regex, zero-width safety, and caps', () => {
  const html = readFileSync('src/index.html', 'utf8');
  assert.match(html, /id="find-case"[^>]*aria-pressed="false"[^>]*title="Match case"[^>]*>Aa</);
  assert.match(html, /id="find-word"[^>]*aria-pressed="false"[^>]*title="Whole word"[^>]*>W</);
  assert.match(html, /id="find-regex"[^>]*aria-pressed="false"[^>]*title="Regular expression"[^>]*>\.\*</);

  const sample = 'Alpha alpha ALPHA concatenate cat category (cat) cat_2 café cafés';

  // Default case-insensitive substring
  assert.equal(findTextMatches(sample, 'alpha').length, 3);
  assert.equal(findTextMatches(sample, 'cat').length, 5); // concatenate, cat, category, (cat), cat_2

  // Aa: case-sensitive
  const caseOnly = findTextMatches(sample, 'Alpha', { caseSensitive: true });
  assert.equal(caseOnly.length, 1);
  assert.equal(sample.slice(caseOnly[0].from, caseOnly[0].to), 'Alpha');

  // W: whole word (ASCII + Unicode + punctuation boundaries)
  const wordCat = findTextMatches(sample, 'cat', { wholeWord: true });
  assert.equal(wordCat.length, 2);
  assert.deepEqual(wordCat.map(m => sample.slice(m.from, m.to)), ['cat', 'cat']);

  const wordCafe = findTextMatches(sample, 'café', { wholeWord: true });
  assert.equal(wordCafe.length, 1);
  assert.equal(sample.slice(wordCafe[0].from, wordCafe[0].to), 'café');

  // .*: regex mode + caseSensitive + wholeWord composition
  const rxMatches = findTextMatches('v1 v22 v333 xv44', 'v\\d+', { regex: true, wholeWord: true });
  assert.deepEqual(rxMatches.map(m => 'v1 v22 v333 xv44'.slice(m.from, m.to)), ['v1', 'v22', 'v333']);

  // Invalid regex returns empty array with .error property (backwards-compatible Array)
  const bad = findTextMatches(sample, '[unclosed', { regex: true });
  assert.ok(Array.isArray(bad));
  assert.equal(bad.length, 0);
  assert.equal(bad.error, 'Invalid regex');

  // Zero-width regexes MUST NOT infinite-loop
  for (const zw of ['.*', '^', '$', '(?=a)', 'a*']) {
    const t0 = performance.now();
    const res = findTextMatches('hello\nbaa\nworld', zw, { regex: true });
    const elapsed = performance.now() - t0;
    assert.ok(elapsed < 250, `zero-width regex ${zw} took ${elapsed}ms`);
    assert.equal(res.error, undefined);
    for (const m of res) assert.ok(m.to > m.from, `match must be non-empty for ${zw}`);
  }
  assert.deepEqual(
    findTextMatches('baa', 'a*', { regex: true }).map(m => 'baa'.slice(m.from, m.to)),
    ['aa'],
  );

  // Match cap at MAX_FIND_MATCHES (10,000)
  const huge = 'a '.repeat(12000);
  const capped = findTextMatches(huge, 'a');
  assert.equal(capped.length, MAX_FIND_MATCHES);

  // Rare Unicode case-folding length change ('İ' -> 'i\u0307') never produces out-of-bounds offsets
  const turkish = 'İstanbul alpha';
  const trMatches = findTextMatches(turkish, 'alpha');
  assert.equal(trMatches.length, 1);
  assert.equal(turkish.slice(trMatches[0].from, trMatches[0].to), 'alpha');
});

function makeMockProseMirrorDoc(paragraphs) {
  const children = paragraphs.map(parts => {
    const textChildren = parts.map(text => ({
      isText: true,
      isLeaf: true,
      isTextblock: false,
      text,
      nodeSize: text.length,
    }));
    const contentSize = textChildren.reduce((sum, c) => sum + c.nodeSize, 0);
    return {
      isText: false,
      isLeaf: false,
      isTextblock: true,
      childCount: textChildren.length,
      firstChild: textChildren[0] || null,
      nodeSize: contentSize + 2,
      content: {
        size: contentSize,
        childCount: textChildren.length,
        child(i) { return textChildren[i]; },
        forEach(fn) {
          let offset = 0;
          for (let i = 0; i < textChildren.length; i++) {
            fn(textChildren[i], offset, i);
            offset += textChildren[i].nodeSize;
          }
        },
      },
      forEach(fn) { this.content.forEach(fn); },
    };
  });
  const docSize = children.reduce((sum, c) => sum + c.nodeSize, 0);
  return {
    isText: false,
    isLeaf: false,
    isTextblock: false,
    childCount: children.length,
    nodeSize: docSize + 2,
    content: {
      size: docSize,
      childCount: children.length,
      child(i) { return children[i]; },
      forEach(fn) {
        let offset = 0;
        for (let i = 0; i < children.length; i++) {
          fn(children[i], offset, i);
          offset += children[i].nodeSize;
        }
      },
    },
    forEach(fn) { this.content.forEach(fn); },
    descendants(fn) {
      let pos = 0;
      for (const p of children) {
        const cont = fn(p, pos);
        if (cont !== false) {
          p.forEach((child, off) => fn(child, pos + 1 + off));
        }
        pos += p.nodeSize;
      }
    },
  };
}

test('FindHighlight extension is strictly zero-cost DecorationSet.empty when inactive and caps active decorations at 1,000', () => {
  const ctx = createVendorRealm();
  const { Extension, Plugin, Decoration, DecorationSet } = ctx.MarkpadVendor;

  // Paragraph with split text nodes (simulating inline **bold** / *italic* marks)
  const pmDoc = makeMockProseMirrorDoc([['Hello ', 'world', ' and Hello ', 'world']]);
  const docMatches = findDocMatches(pmDoc, 'Hello world', { caseSensitive: true });
  assert.equal(docMatches.length, 2);
  assert.deepEqual(docMatches, [{ from: 1, to: 12 }, { from: 17, to: 28 }]);

  // Instantiate FindHighlight plugin directly against real MarkpadVendor
  const ext = createFindHighlight({ Extension, Plugin, Decoration, DecorationSet });
  const plugins = ext.config.addProseMirrorPlugins.call(ext);
  assert.equal(plugins.length, 1);
  const plugin = plugins[0];

  const initState = plugin.spec.state.init(null, { doc: pmDoc });
  assert.equal(initState.matches.length, 0);
  assert.equal(initState.decorations, DecorationSet.empty);

  // When inactive, regular doc/selection transactions return the exact same frozen state reference (0 allocations)
  const fakeTypingTr = { docChanged: true, getMeta: () => undefined, mapping: { map: p => p } };
  const afterTyping = plugin.spec.state.apply(fakeTypingTr, initState, null, { doc: pmDoc });
  assert.strictEqual(afterTyping, initState);
  assert.equal(afterTyping.decorations, DecorationSet.empty);

  // Active highlight decorates matches and currentIndex
  const setMetaTr = {
    docChanged: false,
    getMeta: key => (key === FIND_META ? { matches: docMatches, currentIndex: 1 } : undefined),
  };
  const activeState = plugin.spec.state.apply(setMetaTr, initState, null, { doc: pmDoc });
  const decs = activeState.decorations.find();
  assert.equal(decs.length, 2);
  assert.equal(decs[0].type.attrs.class, 'markpad-find-match');
  assert.equal(decs[1].type.attrs.class, 'markpad-find-match markpad-find-current');

  // Clearing returns exact DecorationSet.empty
  const clearTr = {
    docChanged: false,
    getMeta: key => (key === FIND_META ? { matches: [], currentIndex: -1 } : undefined),
  };
  const clearedState = plugin.spec.state.apply(clearTr, activeState, null, { doc: pmDoc });
  assert.strictEqual(clearedState, initState);
  assert.equal(clearedState.decorations, DecorationSet.empty);

  // Cap at MAX_FIND_DECORATIONS (1,000) while guaranteeing currentIndex (1800) stays highlighted
  const bigDoc = makeMockProseMirrorDoc([['a '.repeat(2600)]]);
  const manyMatches = findDocMatches(bigDoc, 'a');
  assert.equal(manyMatches.length, 2600);
  const cappedSet = computeFindDecorations(bigDoc, manyMatches, 1800, Decoration, DecorationSet);
  const cappedDecs = cappedSet.find();
  assert.equal(cappedDecs.length, MAX_FIND_DECORATIONS);
  const currentDec = cappedDecs.find(d => d.type.attrs.class.includes('markpad-find-current'));
  assert.ok(currentDec, 'active match 1800 must be decorated inside centered window');
  assert.equal(currentDec.from, manyMatches[1800].from);
  assert.equal(currentDec.to, manyMatches[1800].to);
});

test('Calculator history (max 50 + Up/Down recall + draft restore), ans adapter, and Help docs', () => {
  const mainSrc = readFileSync('src/main.js', 'utf8');
  const startIdx = mainSrc.indexOf('function evalCalcInput(');
  const endIdx = mainSrc.indexOf('function sendToCalculator(');
  assert.ok(startIdx >= 0 && endIdx > startIdx, 'expected calculator adapter/history helpers in src/main.js');

  const elements = {
    '#calc-expression': { value: '', selStart: 0, selEnd: 0, setSelectionRange(a, b) { this.selStart = a; this.selEnd = b; }, focus() {} },
    '#calc-result': { textContent: '0' },
    '#calc-error': { textContent: '' },
    '#calc-insert': { disabled: false },
    '#calc-vars': { hidden: true, children: [], replaceChildren(...kids) { this.children = kids; } },
  };
  const mockDoc = {
    createDocumentFragment() {
      const items = [];
      return { items, append(...x) { items.push(...x); } };
    },
    createElement(tag) {
      return { tag, type: '', className: '', textContent: '', title: '' };
    },
  };
  const ctx = {
    inspectNumericSelection,
    evaluateCalculatorExpression,
    formatNumber,
    document: mockDoc,
    $: sel => elements[sel],
    platform: {},
    notice() {},
  };
  ctx.globalThis = ctx;
  vm.runInNewContext(`
    const MAX_CALC_HISTORY = 50;
    let calcValue = 0, calcFormatted = '0', calcValid = true, calcAfterEquals = false;
    let calcHistory = [], calcHistoryIndex = -1, calcHistoryDraft = '';
    const calcVars = Object.create(null);
    ${mainSrc.slice(startIdx, endIdx)}
    globalThis.__calc = {
      evalCalcInput,
      updateCalculator,
      pushCalcHistory,
      recallCalcHistory,
      state: () => ({ calcValue, calcFormatted, calcHistory: [...calcHistory], calcVars: { ...calcVars } }),
    };
  `, ctx);

  const { evalCalcInput, updateCalculator, recallCalcHistory, state } = ctx.__calc;
  const adapted = evalCalcInput('12 * 3', {});
  assert.equal(adapted.valid, true);
  assert.equal(adapted.value, 36);
  assert.equal(adapted.formatted, '36');
  assert.equal(adapted.unit, null);
  assert.equal(adapted.assigned, null);

  // Pressing Enter/equal stores ans and pushes history
  updateCalculator('10 + 5', { equal: true });
  assert.equal(state().calcVars.ans, 15);
  assert.deepEqual([...state().calcHistory], ['10 + 5']);
  assert.equal(elements['#calc-vars'].hidden, false);

  // Consecutive duplicate is not duplicated in history
  updateCalculator('10 + 5', { equal: true });
  assert.deepEqual([...state().calcHistory], ['10 + 5']);

  updateCalculator('20 * 2', { equal: true });
  assert.equal(state().calcVars.ans, 40);
  assert.deepEqual([...state().calcHistory], ['10 + 5', '20 * 2']);

  // Up/Down arrow recall restores history and unsent draft
  const input = elements['#calc-expression'];
  input.value = '99 +';
  assert.equal(recallCalcHistory(-1, input), true);
  assert.equal(input.value, '20 * 2');
  assert.equal(recallCalcHistory(-1, input), true);
  assert.equal(input.value, '10 + 5');
  assert.equal(recallCalcHistory(1, input), true);
  assert.equal(input.value, '20 * 2');
  assert.equal(recallCalcHistory(1, input), true);
  assert.equal(input.value, '99 +');

  // Variable assignment, ans reuse, and unit conversion flow through updateCalculator
  updateCalculator('tax = 0.08', { equal: true });
  assert.equal(state().calcVars.tax, 0.08);
  updateCalculator('100 * (1 + tax)', { equal: true });
  assert.equal(state().calcValue, 108);
  assert.equal(state().calcVars.ans, 108);
  updateCalculator('ans * 2', { equal: true });
  assert.equal(state().calcValue, 216);
  updateCalculator('72 f to c', { equal: true });
  assert.ok(Math.abs(state().calcValue - 22.22222222222222) < 1e-9);
  assert.match(state().calcFormatted, /°?c$/i);

  // History caps cleanly at 50 entries
  for (let i = 1; i <= 60; i++) updateCalculator(`${i} + 1`, { equal: true });
  assert.equal(state().calcHistory.length, 50);
  assert.equal(state().calcHistory[0], '11 + 1');
  assert.equal(state().calcHistory.at(-1), '60 + 1');

  // Help modal documents new Find toggles, calc vars/units/history, and CSV/TSV paste
  assert.match(mainSrc, /Aa case, W whole word, \.\* regex/);
  assert.match(mainSrc, /Recall previous calculations from this session/);
  assert.match(mainSrc, /100 km to mi/);
  assert.match(mainSrc, /TSV \/ CSV/);
});
