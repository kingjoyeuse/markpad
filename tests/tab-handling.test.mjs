import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
import {htmlSourceExtensions} from '../src/ui/html-source.js';
import {
  configureMarkdownTabs,
  detectCodeIndentUnit,
  shouldIncreaseCodeIndent,
  computeCodeEnter,
  computeCodeClosingOutdent,
  computeCodeTab,
  findRawCodeFence,
} from '../src/core/code-indent.js';

function createMarkdownManager() {
  const vendorCode = readFileSync('vendor/editor-runtime.js', 'utf8');
  const ctx = { globalThis: {}, self: {}, window: {}, console };
  ctx.globalThis = ctx;
  ctx.self = ctx;
  ctx.window = ctx;
  vm.runInNewContext(vendorCode, ctx);
  const { Node, StarterKit, MarkdownManager, TableKit, TaskList, TaskItem, Image, Placeholder } = ctx.MarkpadVendor;
  configureMarkdownTabs(MarkdownManager);
  return new MarkdownManager({
    extensions: [
      StarterKit.configure({ underline: true }),
      TableKit,
      TaskList,
      TaskItem.configure({ nested: true }),
      Image,
      Placeholder,
      ...htmlSourceExtensions(Node, MarkdownManager),
    ],
    markedOptions: { gfm: true },
    indentation: { style: 'space', size: 2 },
  });
}

test('portable runtime captures Tab in both document modes before focus navigation',()=>{
  const script=readFileSync('src/runtime-enhancements.js','utf8');
  assert.match(script,/document\.addEventListener\('keydown',[\s\S]*?\},true\);/);
  assert.match(script,/event\.key!=='Tab'/);
  assert.match(script,/event\.preventDefault\(\);event\.stopImmediatePropagation\(\);/);
  assert.match(script,/edit\.handleDocumentKeyDown\(view,event\)/);
  assert.match(script,/edit\.rawTab\(event\.shiftKey\)/);
  assert.match(script,/state\.tr\.insertText\('\\t'\)/);
});

test('editor code block Tab inserts indentation instead of moving focus',()=>{
  const script=readFileSync('src/ui/editor.js','utf8');
  assert.match(script,/handleKeyDown:\(view,event\)=>this\.handleDocumentKeyDown\(view,event\)/);
  assert.match(script,/if\(block\)[\s\S]*?state\.tr\.insertText\('\\t'\)/);
  assert.match(script,/else if\(event\.key==='Tab'/);
});

test('Markdown preserves literal leading and inline tabs as paragraph text',()=>{
  const mm = createMarkdownManager();
  for (const sample of [
    '\thello',
    '\t\thello',
    '\tFirst\n\n\tSecond',
    '   \thello',
    'hello\tworld',
    '\t**bold** and `code`',
    '> \thello',
  ]) {
    const parsed = mm.parse(sample);
    const serialized = mm.serialize(parsed);
    assert.equal(serialized, sample);
    assert.deepEqual(mm.parse(serialized), parsed);
  }
});

test('Markdown keeps 4-space indented code blocks, fenced code blocks, and tab-nested lists intact',()=>{
  const mm = createMarkdownManager();
  const indentedCode = mm.parse('    indented code');
  assert.equal(indentedCode.content[0].type, 'codeBlock');
  assert.equal(indentedCode.content[0].content[0].text, 'indented code');

  const fenced = '```js\n\treturn 1;\n```';
  assert.equal(mm.serialize(mm.parse(fenced)), fenced);

  assert.equal(mm.parse('- a\n\t- b').content[0].content[0].content[1].type, 'bulletList');
  assert.equal(mm.parse('1. a\n\t1. b').content[0].content[0].content[1].type, 'orderedList');
  assert.equal(mm.parse('- [ ] a\n\t- [x] b').content[0].content[0].content[1].type, 'taskList');
});

test('detectCodeIndentUnit defaults to tab and respects existing space-indented blocks',()=>{
  assert.equal(detectCodeIndentUnit(''), '\t');
  assert.equal(detectCodeIndentUnit('const x = 1;'), '\t');
  assert.equal(detectCodeIndentUnit('function f() {\n\treturn 1;\n}'), '\t');
  assert.equal(detectCodeIndentUnit('function f() {\n  return 1;\n}'), '  ');
  assert.equal(detectCodeIndentUnit('def f():\n    return 1'), '    ');
});

test('shouldIncreaseCodeIndent detects openers and skips non-openers',()=>{
  for (const line of ['if (x) {', 'const arr = [', 'call(', 'def f():', 'fn =>', '<div>', 'if (x) { // comment']) {
    assert.equal(shouldIncreaseCodeIndent(line), true, line);
  }
  for (const line of ['', 'const url = "https://example.com"; // note', '<br>', '<img src="a">', '<input />', '</div>', 'std::cout']) {
    assert.equal(shouldIncreaseCodeIndent(line), false, line);
  }
});

test('computeCodeEnter preserves, increases, splits pairs, cleans blank lines, and exits on triple Enter',()=>{
  const plain = computeCodeEnter('\tconst x = 1;', 13, 13);
  assert.equal(plain.insert, '\n\t');

  const col0 = computeCodeEnter('\tconst x = 1;', 0, 0);
  assert.equal(col0.insert, '\n');

  const opener = computeCodeEnter('function f() {', 14, 14);
  assert.equal(opener.insert, '\n\t');

  const spaceOpener = computeCodeEnter('def f():\n    if True:', 21, 21);
  assert.equal(spaceOpener.insert, '\n        ');

  for (const [src, pos, expected] of [
    ['{}', 1, '\n\t\n'],
    ['[]', 1, '\n\t\n'],
    ['()', 1, '\n\t\n'],
    ['<div></div>', 5, '\n\t\n'],
  ]) {
    const split = computeCodeEnter(src, pos, pos);
    assert.equal(split.insert, expected, src);
    assert.equal(split.cursorOffset, 2, src);
  }

  const blankCleanup = computeCodeEnter('if (a) {\n\t', 10, 10);
  assert.equal(blankCleanup.replaceFrom, 9);
  assert.equal(blankCleanup.replaceTo, 10);
  assert.equal(blankCleanup.insert, '\n\t');

  const exitPlain = computeCodeEnter('code\n\n', 6, 6, { allowExit: true });
  assert.equal(exitPlain.exitCodeBlock, true);
  assert.equal(exitPlain.deleteFrom, 4);

  const exitIndented = computeCodeEnter('code\n\t\n\t', 8, 8, { allowExit: true });
  assert.equal(exitIndented.exitCodeBlock, true);
  assert.equal(exitIndented.deleteFrom, 4);

  const noExitRaw = computeCodeEnter('code\n\n', 6, 6, { allowExit: false });
  assert.equal(noExitRaw.exitCodeBlock, false);
});

test('computeCodeClosingOutdent outdents indent-only lines and ignores non-blank lines',()=>{
  const tabOut = computeCodeClosingOutdent('if (x) {\n\t\t', 11, 11, '}');
  assert.deepEqual(tabOut, { replaceFrom: 10, replaceTo: 11, insert: '}', cursorOffset: 1 });

  const spaceOut = computeCodeClosingOutdent('if (x) {\n  if (y) {\n    ', 24, 24, '}');
  assert.deepEqual(spaceOut, { replaceFrom: 22, replaceTo: 24, insert: '}', cursorOffset: 1 });

  assert.equal(computeCodeClosingOutdent('\tfoo', 4, 4, '}'), null);
});

test('computeCodeTab handles single-caret Tab, multiline Tab, and Shift+Tab outdent',()=>{
  const single = computeCodeTab('abc', 1, 1);
  assert.deepEqual(single, { replaceFrom: 1, replaceTo: 1, insert: '\t', selectionFrom: 2, selectionTo: 2 });

  const multi = computeCodeTab('a\nb\nc', 0, 3);
  assert.deepEqual(multi, { replaceFrom: 0, replaceTo: 3, insert: '\ta\n\tb', selectionFrom: 0, selectionTo: 5 });

  const outTab = computeCodeTab('\tabc', 2, 2, { outdent: true });
  assert.deepEqual(outTab, { replaceFrom: 0, replaceTo: 4, insert: 'abc', selectionFrom: 1, selectionTo: 1 });

  const outSpaces = computeCodeTab('    abc', 5, 5, { outdent: true });
  assert.deepEqual(outSpaces, { replaceFrom: 0, replaceTo: 7, insert: 'abc', selectionFrom: 1, selectionTo: 1 });

  const outMulti = computeCodeTab('\ta\n    b', 0, 8, { outdent: true });
  assert.deepEqual(outMulti, { replaceFrom: 0, replaceTo: 8, insert: 'a\nb', selectionFrom: 0, selectionTo: 3 });
});

test('findRawCodeFence detects closed, unclosed, and tilde fences and ignores non-fence positions',()=>{
  const closed = 'text\n```js\nlet a = 1;\n```\nafter';
  assert.equal(findRawCodeFence(closed, 2), null);
  assert.equal(findRawCodeFence(closed, 7), null);
  assert.deepEqual(findRawCodeFence(closed, 15), { contentStart: 11, contentEnd: 21 });
  assert.equal(findRawCodeFence(closed, 28), null);

  const emptyPair = '```js\n```';
  assert.equal(findRawCodeFence(emptyPair, 6), null);

  const unclosed = '~~~\nlet b = 2;';
  assert.deepEqual(findRawCodeFence(unclosed, unclosed.length), { contentStart: 4, contentEnd: unclosed.length });
});

test('editor, worker, and styles wire tab configuration and display tab stops consistently',()=>{
  const editor = readFileSync('src/ui/editor.js', 'utf8');
  const worker = readFileSync('src/format-worker.js', 'utf8');
  const css = readFileSync('src/styles.css', 'utf8');
  assert.match(editor, /configureMarkdownTabs\(MarkdownManager\)/);
  assert.match(worker, /configureMarkdownTabs\(MarkdownManager\)/);
  assert.doesNotMatch(editor, /state\.tr\.insertText\('  '\)/);
  assert.match(css, /\.tiptap\{[^}]*tab-size:8/);
  assert.match(css, /\.tiptap pre\{[^}]*tab-size:4/);
  assert.match(css, /\.no-word-wrap \.tiptap p,\s*\.no-word-wrap \.tiptap li,\s*\.no-word-wrap \.tiptap blockquote\s*\{\s*white-space:\s*pre;\s*\}/);
});
