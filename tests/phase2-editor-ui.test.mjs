import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import {
  isSafeImageUri,
  isAllowedLinkUri,
  createSafeImage,
  codeFenceForContent,
  createMarkpadStarterKit,
  configureMarkdownEscapes,
  matchFenceOpen,
  countTableCells,
  checkRawPreservation,
  normalizeVscodePastedHTML,
  splitMarkdownChunks,
  parseMarkdownChunked,
} from '../src/ui/markdown-extensions.js';
import { tokenizeCode } from '../src/ui/code-lexer.js';
import { mapDocumentPositions } from '../src/ui/source-position.js';
import { htmlSourceExtensions } from '../src/ui/html-source.js';
import { configureMarkdownTabs } from '../src/core/code-indent.js';
import { createWorkbook, setCell } from '../src/core/workbook.js';
import { serializeDocument } from '../src/core/markdown-workbook.js';

function createVendorRealm() {
  const ctx = { console, performance };
  ctx.globalThis = ctx;
  ctx.self = ctx;
  ctx.window = ctx;
  vm.createContext(ctx);
  vm.runInContext(readFileSync('vendor/editor-runtime.js', 'utf8'), ctx);
  return ctx;
}

function createConfiguredManager() {
  const ctx = createVendorRealm();
  const { MarkdownManager, Node, StarterKit, TableKit, TaskList, TaskItem, Image } = ctx.MarkpadVendor;
  configureMarkdownTabs(MarkdownManager);
  configureMarkdownEscapes(MarkdownManager);
  ctx.__helpers = {
    MarkpadStarterKit: createMarkpadStarterKit(StarterKit),
    SafeImage: createSafeImage(Image),
    isAllowedLinkUri,
    htmlExts: htmlSourceExtensions(Node, MarkdownManager),
  };
  return vm.runInContext(`
    new MarkpadVendor.MarkdownManager({
      extensions: [
        __helpers.MarkpadStarterKit.configure({
          underline: true,
          link: { openOnClick: false, autolink: false, markdownLinks: true, defaultProtocol: 'https', isAllowedUri: __helpers.isAllowedLinkUri },
        }),
        MarkpadVendor.TableKit.configure({ table: { resizable: false } }),
        MarkpadVendor.TaskList,
        MarkpadVendor.TaskItem.configure({ nested: true }),
        __helpers.SafeImage,
        ...__helpers.htmlExts,
      ],
      markedOptions: { gfm: true },
      indentation: { style: 'space', size: 2 },
    })
  `, ctx);
}

test('P0-1: Image URI lockdown blocks external, UNC, file:, script, and SVG URIs while allowing raster base64', () => {
  for (const unsafe of [
    '',
    'https://example.com/pixel.png',
    'http://example.com/pixel.png',
    'file://127.0.0.1/share/pixel.png',
    'file://attacker.example/share/x.png',
    'file:///C:/Windows/win.ini',
    '//attacker.example/share/pixel.png',
    'javascript:alert(1)',
    'data:image/svg+xml;base64,PHN2Zz4=',
    'data:image/svg+xml,<svg onload=alert(1)>',
    'data:text/html;base64,PHNjcmlwdD4=',
    'relative/image.png',
  ]) {
    assert.equal(isSafeImageUri(unsafe), false, `should block ${unsafe}`);
  }
  for (const safe of [
    'data:image/png;base64,iVBORw0KGgo=',
    'data:image/jpeg;base64,/9j/4AAQSkZJRg==',
    'data:image/jpg;base64,/9j/4AAQSkZJRg==',
    'data:image/gif;base64,R0lGODlhAQABAAAAACw=',
    'data:image/webp;base64,UklGRh4AAABXRUJQ',
    'data:image/bmp;base64,Qk0=',
    'data:image/avif;base64,AAAAIGZ0eXBhdmlm',
  ]) {
    assert.equal(isSafeImageUri(safe), true, `should allow ${safe}`);
  }

  const ctx = createVendorRealm();
  const SafeImage = createSafeImage(ctx.MarkpadVendor.Image);
  const blockedRender = SafeImage.config.renderHTML.call(
    { options: { HTMLAttributes: {} } },
    { HTMLAttributes: { src: 'file://127.0.0.1/share/pixel.png', alt: 'leak' } },
  );
  assert.equal(blockedRender[0], 'span');
  assert.equal(blockedRender[1].class, 'markpad-blocked-image');
  assert.equal(blockedRender[1]['data-markpad-blocked-src'], 'file://127.0.0.1/share/pixel.png');
  assert.equal('src' in blockedRender[1], false);

  const safeRender = SafeImage.config.renderHTML.call(
    { options: { HTMLAttributes: {} } },
    { HTMLAttributes: { src: 'data:image/png;base64,iVBORw0KGgo=', alt: 'ok' } },
  );
  assert.equal(safeRender[0], 'img');
  assert.equal(safeRender[1].src, 'data:image/png;base64,iVBORw0KGgo=');

  // Markdown source is preserved losslessly even when live <img> rendering is blocked.
  const mm = createConfiguredManager();
  const md = '![leak](file://127.0.0.1/share/pixel.png)';
  assert.equal(mm.serialize(mm.parse(md)), md);
});

test('P0-2: UTF-8 BOM front matter is preserved in Raw and BOM # Heading parses as H1', () => {
  assert.equal(checkRawPreservation('\uFEFF---\ntitle: Test\n---\n\n# Hello'), true);
  assert.equal(checkRawPreservation('\uFEFF# Heading\n\nBody text'), false);

  const mm = createConfiguredManager();
  const parsed = parseMarkdownChunked(mm, '\uFEFF# Heading\n\nBody');
  assert.equal(parsed.content[0].type, 'heading');
  assert.equal(parsed.content[0].attrs.level, 1);
  assert.equal(parsed.content[0].content[0].text, 'Heading');
});

test('P0-3: Nested backtick code fences emit longer fences and round-trip losslessly', () => {
  assert.equal(codeFenceForContent('const x = 1;'), '```');
  assert.equal(codeFenceForContent('```js\nconst x = 1;\n```'), '````');
  assert.equal(codeFenceForContent('````\ninner\n````'), '`````');

  const mm = createConfiguredManager();
  const sample = '````markdown\n```js\nconst x = 1;\n```\n````';
  const parsed = mm.parse(sample);
  assert.equal(parsed.content.length, 1);
  assert.equal(parsed.content[0].type, 'codeBlock');
  const serialized = mm.serialize(parsed);
  assert.equal(serialized, sample);
  assert.deepEqual(mm.parse(serialized), parsed);
});

test('P0-4: Malformed GFM tables with excess body columns trigger Raw preservation while valid tables stay Formatted', () => {
  assert.equal(countTableCells('| A | B |'), 2);
  assert.equal(countTableCells('| a\\|b | c |'), 2);
  assert.equal(countTableCells('| `a|b` | c |'), 2);
  assert.equal(countTableCells('| 1 | 2 | three-extra |'), 3);
  assert.equal(countTableCells('1 | 2 | 3'), 3);

  assert.equal(checkRawPreservation('| A | B |\n| --- | --- |\n| 1 | 2 | three-extra |'), true);
  assert.equal(checkRawPreservation('A | B\n--- | ---\n1 | 2 | 3'), true);

  // Valid tables (including escaped pipes, inline code pipes, and shorter rows) stay Formatted.
  assert.equal(checkRawPreservation('| A | B |\n| --- | --- |\n| a\\|b | `c|d` |\n| only-one |'), false);
  // Excess-column table inside a fenced code block does not trigger Raw preservation.
  assert.equal(checkRawPreservation('```md\n| A | B |\n| --- | --- |\n| 1 | 2 | 3 |\n```'), false);
});

test('P0-5: Line-start triple-backtick inline code never opens a fence in editor.js or source-position.js', () => {
  assert.equal(matchFenceOpen('```foo```'), null);
  assert.equal(matchFenceOpen('```foo``` is inline code'), null);
  assert.equal(matchFenceOpen('```js'), '```');
  assert.equal(matchFenceOpen('~~~foo~~~'), '~~~');

  // If line-start ```foo``` wrongly opened a fence, the trailing ref link def would be ignored.
  assert.equal(checkRawPreservation('```foo``` inline\n\n[ref]: https://example.com'), true);

  // Verify source-position.js does not stay stuck in fence mode after line-start ```foo```.
  const src = '```foo``` inline\n\n**bold** text';
  const mockDoc = {
    content: { size: 30 },
    descendants(fn) {
      fn({
        isTextblock: true,
        forEach(cb) { cb({ isText: true, text: 'foo inline' }, 0); },
      }, 0);
      fn({
        isTextblock: true,
        forEach(cb) { cb({ isText: true, text: 'bold text' }, 0); },
      }, 15);
    },
  };
  const map = mapDocumentPositions(src, mockDoc);
  // In src, "bold" starts at index 20 (after "**"); if stuck in fence mode, "**" would not be stripped.
  assert.equal(map.toRaw(16), src.indexOf('bold'));
});

test('P0-10 & P2-8: Sticky code-lexer tokenizes accurately, clamps trailing backslash, and runs in linear time', () => {
  const js = 'const x = 42; // comment\nfunction foo(a) { return "hi\\n" + a; }';
  const tokens = tokenizeCode(js, 'js');
  assert.ok(tokens.some(t => t.type === 'keyword' && js.slice(t.start, t.end) === 'const'));
  assert.ok(tokens.some(t => t.type === 'number' && js.slice(t.start, t.end) === '42'));
  assert.ok(tokens.some(t => t.type === 'comment' && js.slice(t.start, t.end) === '// comment'));
  assert.ok(tokens.some(t => t.type === 'function' && js.slice(t.start, t.end) === 'foo'));
  assert.ok(tokens.some(t => t.type === 'string' && js.slice(t.start, t.end) === '"hi\\n"'));

  const cpp = '#include <stdio.h>\nsize_t n = 0xFF; /* block */';
  const cppTokens = tokenizeCode(cpp, 'cpp');
  assert.equal(cppTokens[0].type, 'preprocessor');
  assert.ok(cppTokens.some(t => t.type === 'type' && cpp.slice(t.start, t.end) === 'size_t'));
  assert.ok(cppTokens.some(t => t.type === 'number' && cpp.slice(t.start, t.end) === '0xFF'));
  assert.ok(cppTokens.some(t => t.type === 'comment' && cpp.slice(t.start, t.end) === '/* block */'));

  // Trailing backslash at end of string must never exceed text.length.
  for (const broken of ['"abc\\', "'xyz\\", '`tpl\\', 'const s = "\\']) {
    const out = tokenizeCode(broken, 'javascript');
    assert.ok(out.length > 0);
    for (let i = 0; i < out.length; i++) {
      assert.ok(out[i].start >= 0 && out[i].start < out[i].end && out[i].end <= broken.length, broken);
      if (i > 0) assert.ok(out[i].start >= out[i - 1].end, broken);
    }
  }

  // Linear-time scaling check on 100 KB JS source.
  const largeJs = 'const count = 123; function compute(val) { return val + "abc"; } // ok\n'.repeat(1500);
  const t0 = performance.now();
  const largeTokens = tokenizeCode(largeJs, 'javascript');
  const elapsed = performance.now() - t0;
  assert.ok(largeTokens.length > 5000);
  assert.ok(elapsed < 500, `Expected linear lexer < 500ms on 100KB, got ${elapsed.toFixed(1)}ms`);
});

test('P2-2: Relative link validation allows safe local paths and blocks dangerous schemes and UNC/protocol-relative URIs', () => {
  for (const allowed of [
    'https://example.com',
    'http://example.com/a:b',
    'mailto:user@example.com',
    '#heading',
    '#markpad-cell-abc123',
    'docs/RELEASING.md',
    './notes.md',
    '../guide/readme.md#top',
    'README.md',
    'folder/sub:file.md',
  ]) {
    assert.equal(isAllowedLinkUri(allowed), true, `should allow ${allowed}`);
  }
  for (const blocked of [
    '',
    '   ',
    'javascript:alert(1)',
    'JavaScript:void(0)',
    'data:text/html,<script>alert(1)</script>',
    'vbscript:msgbox(1)',
    'file:///C:/Windows/win.ini',
    'file://attacker/share/a.md',
    '//attacker.example/path',
    '\\\\attacker\\share\\a.md',
    'C:\\Windows\\win.ini',
    'java\tscript:alert(1)',
    'blob:https://example.com/1',
  ]) {
    assert.equal(isAllowedLinkUri(blocked), false, `should block ${blocked}`);
  }
});

test('P2-3: Escaped Markdown headings and escaped link brackets round-trip without mutating syntax', () => {
  const mm = createConfiguredManager();

  const escHeading = '\\# not heading';
  const parsedH = mm.parse(escHeading);
  assert.equal(parsedH.content[0].type, 'paragraph');
  assert.equal(parsedH.content[0].content[0].text, '# not heading');
  const serH = mm.serialize(parsedH);
  assert.equal(serH, '\\# not heading');
  assert.deepEqual(mm.parse(serH), parsedH);

  const realHeading = '# Real heading';
  assert.equal(mm.serialize(mm.parse(realHeading)), realHeading);

  for (const escLink of ['\\[not link\\](https://example.com)', '\\[not link](https://example.com)']) {
    const parsedL = mm.parse(escLink);
    assert.equal(parsedL.content[0].type, 'paragraph');
    assert.equal(parsedL.content[0].content.length, 1);
    assert.equal(parsedL.content[0].content[0].marks, undefined);
    assert.equal(mm.serialize(parsedL), '\\[not link\\](https://example.com)');
  }

  // Real links and normal GFM autolinks remain intact.
  const realLink = '[Docs](docs/RELEASING.md)';
  const parsedReal = mm.parse(realLink);
  assert.equal(parsedReal.content[0].content[0].marks[0].type, 'link');
  assert.equal(parsedReal.content[0].content[0].marks[0].attrs.href, 'docs/RELEASING.md');
});

test('P2-8: VS Code HTML clipboard paste converts cleanly to code without double blank lines', () => {
  const vscodeMulti = `<meta charset='utf-8'><div style="color: #d4d4d4;background-color: #1e1e1e;font-family: Consolas, 'Courier New', monospace;font-size: 14px;white-space: pre;"><div><span style="color: #569cd6;">const</span><span> a = 1 &lt; 2;</span></div><br><div><span>return a;</span></div></div>`;
  assert.equal(
    normalizeVscodePastedHTML(vscodeMulti),
    '<pre><code>const a = 1 &lt; 2;\n\nreturn a;</code></pre>',
  );

  const vscodeSingle = `<div style="font-family: 'Cascadia Code', monospace; white-space: pre;"><div><span>foo &amp; bar</span></div></div>`;
  assert.equal(normalizeVscodePastedHTML(vscodeSingle), '<code>foo &amp; bar</code>');

  const normalHtml = '<div><p>Hello <b>world</b></p></div>';
  assert.equal(normalizeVscodePastedHTML(normalHtml), normalHtml);
});

test('P1-12: patch.js zero-allocation count and line/col match regex reference exactly', () => {
  const ctx = { console };
  ctx.globalThis = ctx;
  vm.runInNewContext(readFileSync('src/patch.js', 'utf8'), ctx);
  const { count, lineColInText } = ctx.markpadPatchHelpers;

  const referenceCount = text => {
    const normalized = String(text ?? '').replace(/\r\n?/g, '\n');
    return {
      chars: normalized.length,
      words: normalized.trim() ? (normalized.trim().match(/\S+/gu) || []).length : 0,
      lines: normalized.split('\n').length,
    };
  };

  for (const sample of [
    '',
    'hello',
    '  leading  and\ttrailing  ',
    'alpha\r\nbeta\rgamma\ndelta\n',
    '\n\n\n',
    'emoji 😀 word\u00A0next\u2003tab',
    'first\r\n\r\nthird',
  ]) {
    const got = count(sample);
    const exp = referenceCount(sample);
    assert.deepEqual({ chars: got.chars, words: got.words, lines: got.lines }, exp, JSON.stringify(sample));

    for (let pos = 0; pos <= sample.length; pos++) {
      const before = sample.slice(0, pos).replace(/\r\n?/g, '\n');
      const expLine = before.split('\n').length;
      const expCol = before.length - before.lastIndexOf('\n');
      const gotLC = lineColInText(sample, pos);
      assert.deepEqual({ line: gotLC.line, column: gotLC.column }, { line: expLine, column: expCol }, `pos ${pos}`);
    }
  }
});

test('P0-10: Chunked Markdown parser achieves exact JSON parity with unchunked parsing across blocks, fences, lists, and reference links', () => {
  const mm = createConfiguredManager();
  const unit = [
    '## Section Heading',
    '',
    'Read the [Guide][guide-ref] and see ```inline``` at line start.',
    '',
    '```js',
    'function sum(a, b) {',
    '',
    '  return a + b;',
    '}',
    '```',
    '',
    '- First loose item',
    '',
    '- Second loose item',
    '',
    '> Quote line 1',
    '',
    '> Quote line 2',
    '',
    '| Col A | Col B |',
    '| --- | --- |',
    '| 10 | 20 |',
    '',
  ].join('\n');
  const big = unit.repeat(320) + '\n[guide-ref]: https://example.com/guide "Guide"\n';
  assert.ok(big.length > 75000);

  const { chunks, refDefs } = splitMarkdownChunks(big, 20000);
  assert.ok(chunks.length >= 3, `expected >= 3 chunks, got ${chunks.length}`);
  assert.match(refDefs, /\[guide-ref\]: https:\/\/example\.com\/guide/);

  const unchunked = mm.parse(big);
  const chunked = parseMarkdownChunked(mm, big);
  assert.equal(JSON.stringify(chunked), JSON.stringify(unchunked));
});

test('Bundled offline worker executes cleanly and anti-gaming / standalone-module contracts hold', () => {
  // 1. Carbon Gate 1 anti-gaming rule: 250 KB and 2 MB docs must NOT be forced into Raw by needsRawPreservation.
  const para = 'Standard Markdown paragraph with **bold**, *italic*, and `code`.\n\n';
  const doc250k = para.repeat(Math.ceil(256000 / para.length));
  const doc2m = para.repeat(Math.ceil((2 * 1024 * 1024) / para.length));
  assert.equal(checkRawPreservation(doc250k), false);
  assert.equal(checkRawPreservation(doc2m), false);

  // 2. Standalone runtime-enhancement helpers must keep zero imports.
  for (const standalone of ['src/ui/source-position.js', 'src/ui/code-lexer.js', 'src/ui/recent-time.js']) {
    const src = readFileSync(standalone, 'utf8');
    assert.doesNotMatch(src, /^\s*import\s/m, `${standalone} must remain self-contained`);
  }

  // 3. Built offline app/main.js and app/format-worker.js parse cleanly and worker handles BOM + chunked input.
  new vm.Script(readFileSync('app/main.js', 'utf8'), { filename: 'app/main.js' });
  const workerSource = readFileSync('app/format-worker.js', 'utf8');
  const replies = [];
  const workerCtx = {
    console,
    performance,
    importScripts(file) {
      vm.runInContext(readFileSync(`app/${file}`, 'utf8'), workerCtx, { filename: `app/${file}` });
    },
    postMessage(msg) { replies.push(msg); },
  };
  workerCtx.self = workerCtx;
  workerCtx.globalThis = workerCtx;
  vm.createContext(workerCtx);
  vm.runInContext(workerSource, workerCtx, { filename: 'app/format-worker.js' });

  workerCtx.onmessage({ data: { id: 42, source: '\uFEFF# Worker Title\n\n' + para.repeat(1200) } });
  assert.equal(replies.length, 1);
  assert.equal(replies[0].id, 42);
  assert.equal(replies[0].error, undefined);
  assert.equal(replies[0].doc.content[0].type, 'heading');
  assert.equal(replies[0].doc.content[0].content[0].text, 'Worker Title');
});

test('P1-GATE2-3: findLastWorkbookStart and fastSplitRawBody hit cache on complete v2:start..v2:end and v1:start..v1:end blocks', () => {
  const mainSrc = readFileSync('src/main.js', 'utf8');
  assert.doesNotMatch(mainSrc, /lastIndexOf\(['"]<!-- markpad:workbook:v['"]\)/, 'must not match :end --> via prefix lastIndexOf');

  const startIdx = mainSrc.indexOf('function findLastWorkbookStart(');
  const endIdx = mainSrc.indexOf('function pruneOrphanedLinkedCellsLocal(');
  assert.ok(startIdx >= 0 && endIdx > startIdx, 'expected workbook tail helpers in src/main.js');
  const snippet = `
    let lastRawWorkbookTail = '', lastRawSeparator = '';
    ${mainSrc.slice(startIdx, endIdx)}
    globalThis.__wbTail = {
      findLastWorkbookStart,
      rememberRawWorkbookTail,
      fastSplitRawBody,
      state: () => ({ lastRawWorkbookTail, lastRawSeparator }),
    };
  `;
  const ctx = {};
  ctx.globalThis = ctx;
  vm.runInNewContext(snippet, ctx);
  const { findLastWorkbookStart, rememberRawWorkbookTail, fastSplitRawBody, state } = ctx.__wbTail;

  // v2 workbook (triggered by defaultColumnWidth + linkedCells)
  const wbV2 = createWorkbook();
  setCell(wbV2, wbV2.activeSheetId, 'A1', '100');
  setCell(wbV2, wbV2.activeSheetId, 'B1', '=A1*2');
  wbV2.sheets[0].defaultColumnWidth = 140;
  const fullV2 = serializeDocument('# Intro\n\nOriginal prose.', wbV2);
  assert.match(fullV2, /<!-- markpad:workbook:v2:start -->/);
  assert.match(fullV2, /<!-- markpad:workbook:v2:end -->/);
  assert.equal(findLastWorkbookStart(fullV2), fullV2.indexOf('<!-- markpad:workbook:v2:start -->'));

  rememberRawWorkbookTail(fullV2);
  assert.ok(state().lastRawWorkbookTail.startsWith('<!-- markpad:workbook:v2:start -->'));
  assert.ok(state().lastRawWorkbookTail.includes('<!-- markpad:workbook:v2:end -->'));

  const editedV2 = fullV2.replace('Original prose.', 'Edited prose during Raw typing.');
  const splitV2 = fastSplitRawBody(editedV2);
  assert.equal(splitV2.unchanged, true);
  assert.equal(splitV2.body, '# Intro\n\nEdited prose during Raw typing.');

  // Modifying the workbook tail invalidates the cache safely.
  const tamperedV2 = fullV2.replace('| 200 |', '| 999 |');
  assert.equal(fastSplitRawBody(tamperedV2).unchanged, false);

  // v1 workbook with CRLF line endings
  const wbV1 = createWorkbook();
  setCell(wbV1, wbV1.activeSheetId, 'A1', '42');
  const fullV1 = serializeDocument('Line one\r\nLine two', wbV1, { useCRLF: true });
  assert.match(fullV1, /<!-- markpad:workbook:v1:start -->/);
  assert.match(fullV1, /<!-- markpad:workbook:v1:end -->/);
  rememberRawWorkbookTail(fullV1);
  const splitV1 = fastSplitRawBody(fullV1.replace('Line two', 'Line two edited'));
  assert.equal(splitV1.unchanged, true);
  assert.equal(splitV1.body, 'Line one\r\nLine two edited');
});
