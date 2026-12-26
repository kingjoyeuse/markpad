/** Tab-preservation Markdown hook and code-block indentation helpers. */

const configuredMarked = new WeakSet();
const VOID_HTML_TAGS = new Set([
  'area', 'base', 'br', 'col', 'embed', 'hr', 'img', 'input',
  'link', 'meta', 'param', 'source', 'track', 'wbr',
]);
const BRACKET_PAIRS = { '{': '}', '[': ']', '(': ')' };

/**
 * Keep literal leading tabs as paragraph text instead of CommonMark indented
 * code blocks, while preserving 4-space indented code blocks and tab-nested lists.
 */
export function configureMarkdownTabs(MarkdownManager) {
  const marked = new MarkdownManager().instance;
  if (configuredMarked.has(marked)) return;
  configuredMarked.add(marked);
  const baseCode = marked.Tokenizer.prototype.code;
  marked.use({
    tokenizer: {
      code(source) {
        if (/^[ ]{0,3}\t/.test(source)) return undefined;
        return baseCode ? baseCode.call(this, source) : false;
      },
    },
  });
}

function stripTrailingLineComment(line) {
  let quote = '';
  for (let i = 0; i < line.length; i++) {
    const ch = line[i];
    if (quote) {
      if (ch === '\\') { i++; continue; }
      if (ch === quote) quote = '';
      continue;
    }
    if (ch === '\'' || ch === '"' || ch === '`') {
      quote = ch;
      continue;
    }
    if (ch === '/' && line[i + 1] === '/' && (i === 0 || line[i - 1] !== ':')) {
      return line.slice(0, i);
    }
  }
  return line;
}

/** Detect the indentation unit used by a code block (defaulting to '\t'). */
export function detectCodeIndentUnit(text) {
  let minSpaces = Infinity;
  for (const line of String(text || '').split('\n')) {
    if (!line.trim()) continue;
    if (line.startsWith('\t')) return '\t';
    const spaces = line.match(/^ +/)?.[0].length || 0;
    if (spaces >= 2 && spaces < minSpaces) minSpaces = spaces;
  }
  if (minSpaces === Infinity) return '\t';
  return minSpaces <= 3 ? '  ' : '    ';
}

/** Return true when the text before the caret opens a new indented block. */
export function shouldIncreaseCodeIndent(lineBefore) {
  const trimmed = stripTrailingLineComment(String(lineBefore || '')).trimEnd();
  if (!trimmed) return false;
  if (/[{(\[]$/.test(trimmed)) return true;
  if (trimmed.endsWith('=>')) return true;
  if (trimmed.endsWith(':') && !trimmed.endsWith('::')) return true;
  const tag = trimmed.match(/<([A-Za-z][\w:-]*)(?:\s[^<>]*?)?>$/);
  if (tag && !trimmed.endsWith('/>') && !VOID_HTML_TAGS.has(tag[1].toLowerCase())) return true;
  return false;
}

/** Compute the edit plan for pressing Enter inside a code block. */
export function computeCodeEnter(text, from, to, { allowExit = false } = {}) {
  text = String(text || '');
  from = Math.max(0, Math.min(text.length, from));
  to = Math.max(from, Math.min(text.length, to));

  if (allowExit && from === to && from === text.length) {
    const trailing = text.match(/\n[ \t]*\n[ \t]*$/);
    if (trailing) {
      return {
        exitCodeBlock: true,
        deleteFrom: text.length - trailing[0].length,
        deleteTo: text.length,
      };
    }
  }

  const lineStart = text.lastIndexOf('\n', from - 1) + 1;
  const lineEndIdx = text.indexOf('\n', to);
  const lineEnd = lineEndIdx === -1 ? text.length : lineEndIdx;
  const lineBefore = text.slice(lineStart, from);
  const lineAfter = text.slice(to, lineEnd);
  const baseIndent = (lineBefore.match(/^[ \t]*/) || [''])[0];
  const indentUnit = detectCodeIndentUnit(text);

  if (from === to && lineBefore.length > 0 && lineBefore === baseIndent && lineAfter === '') {
    const insert = '\n' + baseIndent;
    return {
      exitCodeBlock: false,
      replaceFrom: lineStart,
      replaceTo: to,
      insert,
      cursorOffset: insert.length,
    };
  }

  const trimmedBefore = lineBefore.trimEnd();
  const trimmedAfter = lineAfter.trimStart();
  const openChar = trimmedBefore.slice(-1);
  let splitPair = Boolean(BRACKET_PAIRS[openChar] && trimmedAfter.startsWith(BRACKET_PAIRS[openChar]));
  if (!splitPair) {
    const openTag = trimmedBefore.match(/<([A-Za-z][\w:-]*)(?:\s[^<>]*?)?>$/);
    const closeTag = trimmedAfter.match(/^<\/([A-Za-z][\w:-]*)\s*>/);
    if (openTag && closeTag && !trimmedBefore.endsWith('/>') && openTag[1].toLowerCase() === closeTag[1].toLowerCase()) {
      splitPair = true;
    }
  }

  if (splitPair) {
    const leadingAfterSpaces = lineAfter.length - trimmedAfter.length;
    const innerIndent = baseIndent + indentUnit;
    const insert = '\n' + innerIndent + '\n' + baseIndent;
    return {
      exitCodeBlock: false,
      replaceFrom: from,
      replaceTo: to + leadingAfterSpaces,
      insert,
      cursorOffset: 1 + innerIndent.length,
    };
  }

  const nextIndent = shouldIncreaseCodeIndent(lineBefore) ? baseIndent + indentUnit : baseIndent;
  const insert = '\n' + nextIndent;
  return {
    exitCodeBlock: false,
    replaceFrom: from,
    replaceTo: to,
    insert,
    cursorOffset: insert.length,
  };
}

/** Outdent an indent-only line when typing a closing bracket ('}', ']', ')'). */
export function computeCodeClosingOutdent(text, from, to, char) {
  text = String(text || '');
  if (from !== to || !['}', ']', ')'].includes(char)) return null;
  const lineStart = text.lastIndexOf('\n', from - 1) + 1;
  const lineBefore = text.slice(lineStart, from);
  if (!lineBefore.length || !/^[ \t]+$/.test(lineBefore)) return null;

  let remove = 0;
  if (lineBefore.endsWith('\t')) {
    remove = 1;
  } else {
    const trailingSpaces = (lineBefore.match(/ +$/) || [''])[0].length;
    const unit = detectCodeIndentUnit(text);
    const step = unit === '\t' ? 4 : unit.length;
    const rem = trailingSpaces % step || step;
    remove = Math.min(trailingSpaces, rem);
  }
  if (!remove) return null;
  return {
    replaceFrom: from - remove,
    replaceTo: from,
    insert: char,
    cursorOffset: 1,
  };
}

/** Compute Tab / Shift+Tab replacement for raw text or multiline code blocks. */
export function computeCodeTab(text, from, to, { outdent = false } = {}) {
  text = String(text || '');
  from = Math.max(0, Math.min(text.length, from));
  to = Math.max(from, Math.min(text.length, to));

  if (!outdent && (from === to || !text.slice(from, to).includes('\n'))) {
    return {
      replaceFrom: from,
      replaceTo: to,
      insert: '\t',
      selectionFrom: from + 1,
      selectionTo: from + 1,
    };
  }

  const first = text.lastIndexOf('\n', from - 1) + 1;
  const last = to > from && text[to - 1] === '\n' ? to - 1 : to;
  const lineEnd = text.indexOf('\n', last);
  const until = lineEnd === -1 ? text.length : lineEnd;
  const original = text.slice(first, until);
  const updated = original
    .split('\n')
    .map(line => (outdent ? line.replace(/^(?:\t| {1,4})/, '') : '\t' + line))
    .join('\n');

  if (outdent && updated === original) return null;
  if (outdent && from === to) {
    const removed = original.length - updated.length;
    const next = Math.max(first, from - removed);
    return {
      replaceFrom: first,
      replaceTo: until,
      insert: updated,
      selectionFrom: next,
      selectionTo: next,
    };
  }
  return {
    replaceFrom: first,
    replaceTo: until,
    insert: updated,
    selectionFrom: first,
    selectionTo: first + updated.length,
  };
}

/** Return the CommonMark opening fence marker ('```', '~~~~', ...) or null. */
export function isFenceOpen(line) {
  const text = String(line ?? '');
  const match = text.match(/^ {0,3}(`{3,}|~{3,})/);
  if (!match) return null;
  const fence = match[1];
  if (fence[0] === '`' && text.indexOf('`', match[0].length) !== -1) return null;
  return fence;
}

/** Return true when line closes the given CommonMark code fence. */
export function isFenceClose(line, fence) {
  if (typeof fence !== 'string' || fence.length < 3) return false;
  const ch = fence[0];
  if (ch !== '`' && ch !== '~') return false;
  const text = String(line ?? '');
  const match = text.match(/^ {0,3}(`{3,}|~{3,})[ \t]*\r?\n?$/);
  return Boolean(match && match[1][0] === ch && match[1].length >= fence.length);
}

/** Locate the enclosing fenced code block body range in Raw Markdown source. */
export function findRawCodeFence(source, pos) {
  source = String(source || '');
  const lines = source.split('\n');
  let offset = 0;
  let fence = null;
  let contentStart = -1;

  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const lineStart = offset;
    const nextOffset = offset + line.length + 1;

    if (!fence) {
      const open = isFenceOpen(line);
      if (open) {
        fence = open;
        contentStart = nextOffset;
      }
    } else if (isFenceClose(line, fence)) {
      if (lineStart > contentStart && pos >= contentStart && pos < lineStart) {
        return { contentStart, contentEnd: lineStart - 1 };
      }
      fence = null;
      contentStart = -1;
    }
    offset = nextOffset;
  }

  if (fence !== null && contentStart <= source.length && pos >= contentStart && pos <= source.length) {
    return { contentStart, contentEnd: source.length };
  }
  return null;
}
