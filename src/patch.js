/* Markpad UI enhancements. Plain browser script so the portable runtime can be
   updated without rebuilding third-party editor dependencies. Editor instances
   stay owned by src/main.js; this module only uses its narrow markpadApp bridge. */
(() => {
  'use strict';
  const $ = selector => document.querySelector(selector);
  let installed = false;
  let edit = null;
  let platform = null;
  let zoom = 100;
  let wordWrap = true;
  let wheelPixels = 0;
  let statusPending = false;
  let cachedKey = null;
  let cachedTotals = null;
  const blockStatsCache = new WeakMap();

  function isWhitespaceCode(code) {
    if (code <= 32) return code === 32 || (code >= 9 && code <= 13);
    if (code < 160) return false;
    return code === 160 || code === 0xFEFF || code === 0x1680 ||
      (code >= 0x2000 && code <= 0x200A) ||
      code === 0x2028 || code === 0x2029 || code === 0x202F ||
      code === 0x205F || code === 0x3000;
  }

  /** Zero-allocation single-pass char/word/line counter matching normalized
   * \r\n / \r / \n line breaks and Unicode \S+ word boundaries. */
  const count = text => {
    const s = String(text ?? '');
    const len = s.length;
    let chars = 0, words = 0, lines = 1, lastLineLen = 0, inWord = false;
    for (let i = 0; i < len; i++) {
      const code = s.charCodeAt(i);
      if (code === 13) {
        if (i + 1 < len && s.charCodeAt(i + 1) === 10) i++;
        chars++;
        lines++;
        lastLineLen = 0;
        inWord = false;
        continue;
      }
      chars++;
      if (code === 10) {
        lines++;
        lastLineLen = 0;
        inWord = false;
        continue;
      }
      lastLineLen++;
      if (isWhitespaceCode(code)) {
        inWord = false;
      } else if (!inWord) {
        inWord = true;
        words++;
      }
    }
    return { chars, words, lines, lastLineLen };
  };

  /** Zero-allocation line & column lookup up to `caret` in a string. */
  function lineColInText(text, caret) {
    const s = String(text ?? '');
    const limit = Math.max(0, Math.min(s.length, caret));
    let line = 1, col = 1;
    for (let i = 0; i < limit; i++) {
      const code = s.charCodeAt(i);
      if (code === 13) {
        if (i + 1 < limit && s.charCodeAt(i + 1) === 10) i++;
        line++;
        col = 1;
      } else if (code === 10) {
        line++;
        col = 1;
      } else {
        col++;
      }
    }
    return { line, column: col };
  }

  function blockSegmentText(node, limit, emitLeadingSep) {
    let out = '', first = !emitLeadingSep;
    const selfLeaf = node.isLeaf ? '\uFFFC' : '';
    if (node.isBlock && ((node.isLeaf && selfLeaf) || node.isTextblock)) {
      if (first) first = false;
      else out += '\n';
    }
    out += selfLeaf;
    if (!node.isLeaf && limit > 0) {
      const bound = Math.min(limit, node.content.size);
      node.nodesBetween(0, bound, (child, pos) => {
        const c = child.isText
          ? child.text.slice(0, Math.max(0, bound - pos))
          : child.isLeaf ? '\uFFFC' : '';
        if (child.isBlock && ((child.isLeaf && c) || child.isTextblock)) {
          if (first) first = false;
          else out += '\n';
        }
        out += c;
      });
    }
    return { text: out, emittedBlock: !first };
  }

  /** Cache stats per immutable ProseMirror top-level block node so typing in a
   * multi-MB document only recounts the single edited block (<0.5 ms total). */
  function topLevelBlockStats(node) {
    let stats = blockStatsCache.get(node);
    if (stats) return stats;
    const seg = blockSegmentText(node, node.content.size, true);
    const c = count(seg.text);
    const startsWithNewline = seg.text.charCodeAt(0) === 10;
    stats = {
      chars: c.chars,
      words: c.words,
      newlines: c.lines - 1,
      lastLineLen: c.lastLineLen,
      startsWithNewline,
      hasBlock: seg.emittedBlock && (startsWithNewline || seg.text.length > 0),
    };
    blockStatsCache.set(node, stats);
    return stats;
  }

  function proseMirrorDocTotals(doc) {
    let chars = 0, words = 0, newlines = 0, seenBlock = false;
    for (let i = 0; i < doc.childCount; i++) {
      const stats = topLevelBlockStats(doc.child(i));
      if (!seenBlock && stats.startsWithNewline) {
        chars += stats.chars - 1;
        words += stats.words;
        newlines += stats.newlines - 1;
        seenBlock = true;
      } else {
        chars += stats.chars;
        words += stats.words;
        newlines += stats.newlines;
        if (stats.hasBlock) seenBlock = true;
      }
    }
    return { chars, words, lines: newlines + 1 };
  }

  function proseMirrorCaret(doc, caret) {
    const clamped = Math.max(0, Math.min(doc.content.size, caret));
    let pos = 0, seenBlock = false, newlines = 0, lastLineLen = 0;
    for (let i = 0; i < doc.childCount; i++) {
      const child = doc.child(i);
      const nextPos = pos + child.nodeSize;
      if (clamped <= pos) break;
      if (clamped >= nextPos) {
        const stats = topLevelBlockStats(child);
        if (!seenBlock && stats.startsWithNewline) {
          newlines += stats.newlines - 1;
          lastLineLen = stats.lastLineLen;
          seenBlock = true;
        } else {
          newlines += stats.newlines;
          if (stats.newlines > 0) lastLineLen = stats.lastLineLen;
          else lastLineLen += stats.lastLineLen;
          if (stats.hasBlock) seenBlock = true;
        }
        pos = nextPos;
        continue;
      }
      // Caret is strictly inside this top-level block: only measure this single block.
      const seg = blockSegmentText(child, clamped - pos - 1, seenBlock);
      const lc = lineColInText(seg.text, seg.text.length);
      if (lc.line > 1) {
        return { line: newlines + lc.line, column: lc.column };
      }
      return {
        line: newlines + 1,
        column: lastLineLen + lc.column,
      };
    }
    return { line: newlines + 1, column: lastLineLen + 1 };
  }

  const number = value => value.toLocaleString();
  const totals = ({ chars, words, lines }) =>
    `${number(chars)} chars · ${number(words)} words · ${number(lines)} ${lines === 1 ? 'line' : 'lines'}`;

  function updateStatus() {
    statusPending = false;
    if (!edit) return;
    const selection = edit.selection();
    const raw = edit.mode === 'raw';
    const pm = !raw && edit.editor?.state;
    const key = raw ? edit.raw.value : pm.doc;
    if (key !== cachedKey) {
      cachedKey = key;
      cachedTotals = raw ? count(edit.raw.value) : proseMirrorDocTotals(pm.doc);
    }
    let lc;
    if (raw) {
      const caret = edit.raw.selectionDirection === 'backward' ? edit.raw.selectionStart : edit.raw.selectionEnd;
      lc = lineColInText(edit.raw.value, caret);
    } else {
      lc = proseMirrorCaret(pm.doc, pm.selection.head);
    }
    $('#caret-position').textContent = `Ln ${number(lc.line)}, Col ${number(lc.column)}`;
    $('#document-totals').textContent = totals(cachedTotals);
    const selected = selection.from !== selection.to;
    const selectionElement = $('#selected-totals');
    selectionElement.hidden = !selected;
    if (selected) selectionElement.textContent = `Sel: ${totals(count(selection.text))}`;
  }

  function scheduleStatus() {
    if (statusPending) return;
    statusPending = true;
    requestAnimationFrame(updateStatus);
  }

  function setWordWrap(enabled) {
    wordWrap = Boolean(enabled);
    document.documentElement.classList.toggle('no-word-wrap', !wordWrap);
    const button = $('#word-wrap-button');
    button.setAttribute('aria-pressed', String(wordWrap));
    button.textContent = wordWrap ? 'Wrap on' : 'Wrap off';
    button.title = `Word wrap: ${wordWrap ? 'On' : 'Off'}`;
    if (platform?.setWordWrap) Promise.resolve(platform.setWordWrap(wordWrap)).catch(console.error);
    window.markpadApp?.sheet?.()?.refresh?.();
  }

  function applyZoom(value) {
    const next = Math.max(50, Math.min(300, Math.round(value / 10) * 10));
    if (next === zoom) return;
    zoom = next;
    $('#zoom-button').textContent = `${zoom}%`;
    if (platform?.setZoom) {
      Promise.resolve(platform.setZoom(zoom)).then(() => window.markpadApp?.sheet?.()?.refresh?.()).catch(error => console.error('Zoom failed:', error));
    } else {
      // File preview / browser fallback: keep the status bar inside the viewport.
      document.body.style.zoom = `${zoom}%`;
      $('#app').style.height = `${(10000 / zoom).toFixed(4)}vh`;
      window.markpadApp?.sheet?.()?.refresh?.();
    }
  }

  function ctrlWheel(event) {
    if (!(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) return;
    event.preventDefault();
    event.stopPropagation();
    const delta = event.deltaY * (event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? 400 : 1);
    if (Math.abs(delta) >= 40) {
      wheelPixels = 0;
      applyZoom(zoom + (delta < 0 ? 10 : -10));
      return;
    }
    wheelPixels += delta;
    if (Math.abs(wheelPixels) >= 55) {
      applyZoom(zoom + (wheelPixels < 0 ? 10 : -10));
      wheelPixels = 0;
    }
  }

  function documentFocused(target) {
    return Boolean(target?.closest?.('#document-pane'));
  }

  // Use the same formatting commands as the toolbar rather than maintaining a
  // second Markdown transformation path. No shortcut operates in tool inputs.
  function formattingHotkeys(event) {
    if (!edit || event.isComposing || event.keyCode === 229 || event.defaultPrevented || $('#modal')?.open) return;
    if (!documentFocused(event.target)) return;
    const ctrl = event.ctrlKey || event.metaKey;
    if (!ctrl) return;
    const code = event.code;
    let format = null;
    if (!event.altKey && !event.shiftKey) {
      const keys = { KeyB: 'bold', KeyI: 'italic', KeyU: 'underline', KeyE: 'code' };
      format = keys[code] || null;
      // Ctrl+K is already the user-friendly link dialog in the main editor.
    } else if (!event.altKey && event.shiftKey) {
      const keys = {
        KeyX: 'strike', KeyL: 'bulletList', Digit7: 'orderedList',
        Digit8: 'bulletList', Digit9: 'blockquote', KeyC: 'codeBlock',
      };
      format = keys[code] || null;
    } else if (event.altKey && !event.shiftKey) {
      const keys = { Digit1: 'h1', Digit2: 'h2', Digit3: 'h3' };
      format = keys[code] || null;
    }
    if (!format) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    if (format === 'underline' && edit.mode === 'raw') {
      // Markdown encodes underline using inline HTML, which Tiptap's built-in
      // underline Markdown tokenizer understands and round-trips on reopen.
      const selection = edit.selection();
      const current = selection.text;
      if (current.startsWith('<u>') && current.endsWith('</u>')) {
        edit.insertText(current.slice(3, -4));
      } else {
        edit.insertText(`<u>${current || 'text'}</u>`);
        edit.raw.setSelectionRange(selection.from + 3, selection.from + 3 + (current || 'text').length);
        edit.onSelection?.();
      }
    } else if (format === 'underline') {
      edit.editor.chain().focus().toggleUnderline().run();
    } else {
      edit.format(format);
    }
    scheduleStatus();
  }

  function install() {
    if (installed || !window.markpadApp?.editor?.()) return;
    edit = window.markpadApp.editor();
    platform = window.markpadApp.platform?.();
    installed = true;

    const previousSelection = edit.onSelection;
    edit.onSelection = (...args) => { previousSelection?.(...args); scheduleStatus(); };
    const previousChange = edit.onChange;
    edit.onChange = (...args) => { previousChange?.(...args); scheduleStatus(); };

    $('#word-wrap-button').addEventListener('click', () => setWordWrap(!wordWrap));
    $('#zoom-button').addEventListener('click', () => applyZoom(100));
    document.addEventListener('wheel', ctrlWheel, { capture: true, passive: false });
    document.addEventListener('keydown', formattingHotkeys, true);
    platform?.onCommand?.(action => {
      if (action === 'word-wrap-toggle') setWordWrap(!wordWrap);
      if (action === 'zoom-in') applyZoom(zoom + 10);
      if (action === 'zoom-out') applyZoom(zoom - 10);
      if (action === 'zoom-reset') applyZoom(100);
    });
    setWordWrap(true);
    scheduleStatus();
    // Read-only view for test automation; not part of the persistence format.
    window.markpadUiInspect = Object.freeze({
      counts: () => ({ document: $('#document-totals').textContent, selection: $('#selected-totals').hidden ? '' : $('#selected-totals').textContent, caret: $('#caret-position').textContent }),
      zoom: () => zoom,
      wordWrap: () => wordWrap,
    });
  }

  // Expose pure counter helpers for deterministic unit verification.
  globalThis.markpadPatchHelpers = Object.freeze({
    count,
    lineColInText,
    proseMirrorDocTotals,
    proseMirrorCaret,
  });

  if (typeof document !== 'undefined') {
    document.addEventListener('markpad:ready', install, { once: true });
    if (typeof window !== 'undefined' && window.markpadApp) install();
  }
})();
