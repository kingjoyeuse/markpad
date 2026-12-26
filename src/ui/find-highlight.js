/** Bounded Find match engine and strictly zero-cost-when-inactive ProseMirror
 * highlight extension. Keeps zero @tiptap/* imports so both the offline
 * bundler and Node unit tests can import it directly. */

export const FIND_META = 'markpadFind';
export const MAX_FIND_MATCHES = 10000;
export const MAX_FIND_DECORATIONS = 1000;

const WORD_CHAR_RE = /[\p{L}\p{N}_]/u;
const EMPTY_MATCHES = Object.freeze([]);

function escapeRegExp(text) {
  return String(text).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

function isWordCharAt(text, index) {
  if (index < 0 || index >= text.length) return false;
  const code = text.charCodeAt(index);
  if (code < 0x80) {
    return (code >= 48 && code <= 57) || (code >= 65 && code <= 90) || (code >= 97 && code <= 122) || code === 95;
  }
  const cp = text.codePointAt(index);
  return cp !== undefined && WORD_CHAR_RE.test(String.fromCodePoint(cp));
}

function isWordCharBefore(text, index) {
  if (index <= 0 || index > text.length) return false;
  let start = index - 1;
  const code = text.charCodeAt(start);
  if (code < 0x80) {
    return (code >= 48 && code <= 57) || (code >= 65 && code <= 90) || (code >= 97 && code <= 122) || code === 95;
  }
  if (code >= 0xDC00 && code <= 0xDFFF && start > 0) {
    const prev = text.charCodeAt(start - 1);
    if (prev >= 0xD800 && prev <= 0xDBFF) start--;
  }
  const cp = text.codePointAt(start);
  return cp !== undefined && WORD_CHAR_RE.test(String.fromCodePoint(cp));
}

function matchesWholeWord(text, start, end) {
  if (end <= start) return false;
  const firstWord = isWordCharAt(text, start);
  const lastWord = isWordCharBefore(text, end);
  if (firstWord && isWordCharBefore(text, start)) return false;
  if (lastWord && isWordCharAt(text, end)) return false;
  return true;
}

function nextCodePointIndex(text, index) {
  if (index >= text.length) return text.length + 1;
  const code = text.charCodeAt(index);
  if (code >= 0xD800 && code <= 0xDBFF && index + 1 < text.length) {
    const next = text.charCodeAt(index + 1);
    if (next >= 0xDC00 && next <= 0xDFFF) return index + 2;
  }
  return index + 1;
}

export function compileFindMatcher(query, options = {}) {
  const source = String(query ?? '');
  const caseSensitive = Boolean(options?.caseSensitive);
  const wholeWord = Boolean(options?.wholeWord);
  const regex = Boolean(options?.regex);
  if (!source) return { empty: true, error: null, caseSensitive, wholeWord, regex };
  if (regex) {
    try {
      const pattern = new RegExp(source, caseSensitive ? 'g' : 'gi');
      return { empty: false, error: null, pattern, caseSensitive, wholeWord, regex: true };
    } catch {
      return { empty: false, error: 'Invalid regex', caseSensitive, wholeWord, regex: true };
    }
  }
  return {
    empty: false,
    error: null,
    query: source,
    needleLower: caseSensitive ? source : source.toLowerCase(),
    caseSensitive,
    wholeWord,
    regex: false,
  };
}

function scanWithRegex(text, pattern, wholeWord, emit, out, limit) {
  pattern.lastIndex = 0;
  let match;
  let guard = 0;
  const maxSteps = text.length + 16;
  while (out.length < limit && guard++ <= maxSteps && (match = pattern.exec(text)) !== null) {
    const start = match.index;
    const len = match[0].length;
    if (len === 0) {
      const next = nextCodePointIndex(text, start);
      if (next > text.length) break;
      pattern.lastIndex = next;
      continue;
    }
    const end = start + len;
    if (!wholeWord || matchesWholeWord(text, start, end)) {
      emit(start, end);
    }
  }
}

export function scanTextWithMatcher(text, matcher, emit, out, limit = MAX_FIND_MATCHES) {
  if (!text || !matcher || matcher.empty || matcher.error || out.length >= limit) return out;
  if (matcher.pattern) {
    scanWithRegex(text, matcher.pattern, matcher.wholeWord, emit, out, limit);
    return out;
  }
  if (matcher.caseSensitive) {
    const needle = matcher.query;
    const nLen = needle.length;
    let pos = 0;
    while (out.length < limit && (pos = text.indexOf(needle, pos)) !== -1) {
      const end = pos + nLen;
      if (!matcher.wholeWord || matchesWholeWord(text, pos, end)) {
        emit(pos, end);
        pos = end;
      } else {
        pos += 1;
      }
    }
    return out;
  }
  const lower = text.toLowerCase();
  if (lower.length === text.length && matcher.needleLower.length === matcher.query.length) {
    const needle = matcher.needleLower;
    const nLen = needle.length;
    let pos = 0;
    while (out.length < limit && (pos = lower.indexOf(needle, pos)) !== -1) {
      const end = pos + nLen;
      if (!matcher.wholeWord || matchesWholeWord(text, pos, end)) {
        emit(pos, end);
        pos = end;
      } else {
        pos += 1;
      }
    }
    return out;
  }
  // Safe fallback for rare Unicode case-folding length changes (e.g. U+0130).
  const fallback = new RegExp(escapeRegExp(matcher.query), 'gi');
  scanWithRegex(text, fallback, matcher.wholeWord, emit, out, limit);
  return out;
}

export function findTextMatches(text, query, options = {}, limit = MAX_FIND_MATCHES) {
  const matches = [];
  const matcher = compileFindMatcher(query, options);
  if (matcher.error) {
    matches.error = matcher.error;
    return matches;
  }
  if (matcher.empty) return matches;
  scanTextWithMatcher(String(text ?? ''), matcher, (from, to) => matches.push({ from, to }), matches, limit);
  return matches;
}

function mapTextOffsetToDocPos(segments, textOffset, isEnd) {
  let lo = 0, hi = segments.length - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    const seg = segments[mid];
    if (isEnd ? textOffset > seg.textEnd : textOffset >= seg.textEnd) lo = mid + 1;
    else if (isEnd ? textOffset <= seg.textStart : textOffset < seg.textStart) hi = mid - 1;
    else return seg.docPos + (textOffset - seg.textStart);
  }
  return -1;
}

export function findDocMatches(doc, query, options = {}, limit = MAX_FIND_MATCHES) {
  const matches = [];
  const matcher = compileFindMatcher(query, options);
  if (matcher.error) {
    matches.error = matcher.error;
    return matches;
  }
  if (matcher.empty || !doc) return matches;
  doc.descendants((node, pos) => {
    if (matches.length >= limit) return false;
    if (!node.isTextblock) return !node.isLeaf;
    if (node.childCount === 1 && node.firstChild.isText) {
      const base = pos + 1;
      scanTextWithMatcher(node.firstChild.text, matcher, (s, e) => matches.push({ from: base + s, to: base + e }), matches, limit);
      return false;
    }
    if (!node.childCount) return false;
    const segments = [];
    let flat = '';
    const base = pos + 1;
    node.forEach((child, offset) => {
      if (child.isText) {
        const start = flat.length;
        flat += child.text;
        segments.push({ textStart: start, textEnd: flat.length, docPos: base + offset });
      } else {
        flat += '\n';
      }
    });
    if (!segments.length) return false;
    scanTextWithMatcher(flat, matcher, (s, e) => {
      const from = mapTextOffsetToDocPos(segments, s, false);
      const to = mapTextOffsetToDocPos(segments, e, true);
      if (from >= 0 && to > from) matches.push({ from, to });
    }, matches, limit);
    return false;
  });
  return matches;
}

export function computeFindDecorations(doc, matches, currentIndex, Decoration, DecorationSet, maxDecorations = MAX_FIND_DECORATIONS) {
  if (!doc || !matches || !matches.length) return DecorationSet.empty;
  const total = matches.length;
  const cap = Math.min(total, maxDecorations);
  let winStart = 0;
  if (total > cap && currentIndex >= 0) {
    winStart = Math.max(0, Math.min(total - cap, currentIndex - Math.floor(cap / 2)));
  }
  const winEnd = winStart + cap;
  const docSize = doc.content.size;
  const decorations = [];
  for (let i = winStart; i < winEnd; i++) {
    const item = matches[i];
    if (!item || item.from < 0 || item.to > docSize || item.from >= item.to) continue;
    const cls = i === currentIndex ? 'markpad-find-match markpad-find-current' : 'markpad-find-match';
    decorations.push(Decoration.inline(item.from, item.to, { class: cls }));
  }
  return decorations.length ? DecorationSet.create(doc, decorations) : DecorationSet.empty;
}

export function createFindHighlight({ Extension, Plugin, Decoration, DecorationSet }) {
  const EMPTY_STATE = Object.freeze({
    matches: EMPTY_MATCHES,
    currentIndex: -1,
    decorations: DecorationSet.empty,
  });
  return Extension.create({
    name: 'markpadFindHighlight',
    addProseMirrorPlugins() {
      const plugin = new Plugin({
        state: {
          init: () => EMPTY_STATE,
          apply(tr, prev, _oldState, newState) {
            const meta = tr.getMeta(FIND_META);
            if (meta !== undefined) {
              if (!meta || !meta.matches || !meta.matches.length) return EMPTY_STATE;
              const currentIndex = Number.isInteger(meta.currentIndex) ? meta.currentIndex : -1;
              const decorations = computeFindDecorations(newState.doc, meta.matches, currentIndex, Decoration, DecorationSet);
              return { matches: meta.matches, currentIndex, decorations };
            }
            // Zero-cost fast path when Find is inactive or query is empty.
            if (prev === EMPTY_STATE || !prev.matches.length) return EMPTY_STATE;
            if (!tr.docChanged) return prev;
            return {
              matches: prev.matches,
              currentIndex: prev.currentIndex,
              decorations: prev.decorations.map(tr.mapping, newState.doc),
            };
          },
        },
        props: {
          decorations(state) {
            const data = plugin.getState(state);
            return data ? data.decorations : DecorationSet.empty;
          },
        },
      });
      return [plugin];
    },
  });
}
