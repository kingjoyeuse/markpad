/** Shared Markdown safety, fidelity, and linear-time chunking helpers for the
 * renderer editor and background formatting worker. */

const configuredEscapes = new WeakSet();

/** Only permit raster data:image/*;base64 payloads in rendered <img> tags.
 * All external, network, UNC, file:, script, and SVG URIs are never rendered
 * as live <img src> elements. */
export function isSafeImageUri(uri) {
  const value = String(uri ?? '').trim();
  if (!value) return false;
  return /^data:image\/(?:png|jpeg|jpg|gif|webp|bmp|avif);base64,[A-Za-z0-9+/=\s]+$/i.test(value);
}

/** Allow web, mailto, document anchors, and safe relative paths; strictly block
 * executable/local schemes (javascript:, data:, vbscript:, file:, etc.) and
 * protocol-relative or UNC network paths (// or \\). */
export function isAllowedLinkUri(uri) {
  const value = String(uri ?? '').trim();
  if (!value || /[\u0000-\u001F\u007F]/.test(value)) return false;
  if (/^(?:https?:\/\/|mailto:|#)/i.test(value)) return true;
  if (value.startsWith('//') || value.startsWith('\\\\')) return false;
  const firstDelim = value.search(/[/?#]/);
  const head = firstDelim === -1 ? value : value.slice(0, firstDelim);
  if (head.includes(':')) return false;
  return true;
}

/** Extend Tiptap's Image node so unsafe URIs render as an inert placeholder
 * span instead of a live <img src>, while preserving Markdown round-trip. */
export function createSafeImage(Image) {
  return Image.extend({
    addAttributes() {
      const parent = this.parent?.() || {};
      return {
        ...parent,
        src: {
          default: null,
          parseHTML: el => el.getAttribute('data-markpad-blocked-src') ?? el.getAttribute('src'),
        },
        alt: {
          default: null,
          parseHTML: el => el.getAttribute('data-markpad-alt') ?? el.getAttribute('alt'),
        },
        title: {
          default: null,
          parseHTML: el => el.getAttribute('data-markpad-title') ?? el.getAttribute('title'),
        },
      };
    },
    parseHTML() {
      return [
        { tag: 'img[src]', getAttrs: el => (isSafeImageUri(el.getAttribute('src')) ? {} : false) },
        { tag: 'span.markpad-blocked-image[data-markpad-blocked-src]' },
      ];
    },
    renderHTML({ HTMLAttributes }) {
      const attrs = { ...(this.options.HTMLAttributes || {}), ...HTMLAttributes };
      if (!isSafeImageUri(attrs.src)) {
        const blocked = attrs.src ? String(attrs.src) : '';
        const alt = attrs.alt ? String(attrs.alt) : '';
        const title = attrs.title ? String(attrs.title) : '';
        const spanAttrs = { class: 'markpad-blocked-image', 'data-markpad-blocked-src': blocked };
        if (alt) spanAttrs['data-markpad-alt'] = alt;
        if (title) spanAttrs['data-markpad-title'] = title;
        return ['span', spanAttrs, alt ? `[Image: ${alt}]` : '[Image blocked]'];
      }
      return ['img', attrs];
    },
  }).configure({ allowBase64: true });
}

/** Compute the minimum safe backtick fence length for code block content. */
export function codeFenceForContent(content) {
  let maxRun = 0, run = 0;
  for (let i = 0; i < content.length; i++) {
    if (content.charCodeAt(i) === 96) {
      run++;
      if (run > maxRun) maxRun = run;
    } else {
      run = 0;
    }
  }
  return '`'.repeat(Math.max(3, maxRun + 1));
}

/** Extend StarterKit so fenced code blocks emit long enough backtick fences
 * when content contains backtick runs, and paragraphs starting with literal
 * `# ` stay escaped as `\# ` instead of becoming headings on reload. */
export function createMarkpadStarterKit(StarterKit) {
  return StarterKit.extend({
    addExtensions() {
      return (this.parent?.() || []).map(ext => {
        if (ext.name === 'codeBlock') {
          return ext.extend({
            renderMarkdown(node, helpers) {
              const lang = node.attrs?.language || '';
              const content = node.content ? helpers.renderChildren(node.content) : '';
              const fence = codeFenceForContent(content);
              return content ? `${fence}${lang}\n${content}\n${fence}` : `${fence}${lang}\n\n${fence}`;
            },
          });
        }
        if (ext.name === 'paragraph') {
          const origRender = ext.config.renderMarkdown;
          return ext.extend({
            renderMarkdown(node, helpers, ctx) {
              const out = origRender.call(this, node, helpers, ctx);
              if (out && ctx?.parentType !== 'tableCell' && ctx?.parentType !== 'tableHeader' && /^ {0,3}#{1,6}(?:[ \t]|$)/.test(out)) {
                return out.replace(/^( {0,3})(#)/, '$1\\$2');
              }
              return out;
            },
          });
        }
        return ext;
      });
    },
  });
}

/** Prevent Marked's GFM URL autolinker from turning the parenthesized URL
 * inside escaped `\[not link\](https://...)` into a real link. Zero overhead
 * on ordinary text that does not contain escaped `\[`. */
export function configureMarkdownEscapes(MarkdownManager) {
  const marked = new MarkdownManager().instance;
  if (configuredEscapes.has(marked)) return;
  configuredEscapes.add(marked);
  const origEscape = marked.Tokenizer.prototype.escape;
  const origUrl = marked.Tokenizer.prototype.url;
  marked.use({
    tokenizer: {
      escape(src) {
        const token = origEscape.call(this, src);
        if (token && token.text === '[') {
          const nl = src.indexOf('\n');
          const limit = nl === -1 ? Math.min(src.length, 2048) : Math.min(nl, 2048);
          const head = src.slice(0, limit);
          const m = head.match(/^\\\[(?:\\.|[^\\\[\]])*?\\?\]\(((?:https?:\/\/|www\.)[^\s)]+)/i);
          if (m) {
            const rest = src.slice(m[0].length - m[1].length);
            (this.lexer._mpSuppressedUrls ||= new Set()).add(rest);
          }
        }
        return token;
      },
      url(src) {
        if (this.lexer._mpSuppressedUrls?.delete(src)) return undefined;
        return origUrl.call(this, src);
      },
    },
  });
}

/** CommonMark fence opener check: backtick fences cannot contain backticks in
 * their info string (so line-start `` ```foo``` `` is inline code, not a fence). */
export function matchFenceOpen(line) {
  const mark = line.match(/^ {0,3}(`{3,}|~{3,})([^\n]*)$/);
  if (!mark) return null;
  if (mark[1][0] === '`' && mark[2].includes('`')) return null;
  return mark[1];
}

export function isFenceClose(line, fence) {
  const mark = line.match(/^ {0,3}(`{3,}|~{3,})[ \t]*$/);
  return Boolean(mark && mark[1][0] === fence[0] && mark[1].length >= fence.length);
}

/** Count GFM table cells on a single line, respecting escaped `\|` and inline
 * backtick code spans `` `a|b` ``. */
export function countTableCells(line) {
  const trimmed = line.trim();
  if (!trimmed) return 0;
  let start = 0, end = trimmed.length;
  if (trimmed[start] === '|') start++;
  if (end > start && trimmed[end - 1] === '|') {
    let slashes = 0;
    for (let k = end - 2; k >= start && trimmed[k] === '\\'; k--) slashes++;
    if (slashes % 2 === 0) end--;
  }
  if (start >= end) return 0;
  let count = 1;
  let i = start;
  while (i < end) {
    const ch = trimmed[i];
    if (ch === '\\') { i += 2; continue; }
    if (ch === '`') {
      let ticks = 1;
      while (i + ticks < end && trimmed[i + ticks] === '`') ticks++;
      let close = -1;
      for (let j = i + ticks; j < end; j++) {
        if (trimmed[j] === '`') {
          let run = 1;
          while (j + run < end && trimmed[j + run] === '`') run++;
          if (run === ticks) { close = j + run; break; }
          j += run - 1;
        }
      }
      if (close !== -1) { i = close; continue; }
      i += ticks;
      continue;
    }
    if (ch === '|') count++;
    i++;
  }
  return count;
}

const TABLE_DELIM_RE = /^ {0,3}(?:\| *)?:?-+:? *(?:\| *:?-+:? *)*(?:\| *)?$/;
const TABLE_END_RE = /^(?: {0,3}(?:(?:-[\t ]*){3,}|(?:_[ \t]*){3,}|(?:\*[ \t]*){3,})[ \t]*$| {0,3}#{1,6}(?:\s|$)| {0,3}>|(?: {4}| {0,3}\t)| {0,3}(?:[*+-]|\d+[.)])[ \t]|<\/?(?:address|article|aside|base|basefont|blockquote|body|caption|center|col|colgroup|dd|details|dialog|dir|div|dl|dt|fieldset|figcaption|figure|footer|form|frame|frameset|h[1-6]|head|header|hr|html|iframe|legend|li|link|main|menu|menuitem|meta|nav|noframes|ol|optgroup|option|p|param|search|section|summary|table|tbody|td|tfoot|th|thead|title|tr|track|ul)(?: +|$|\/?>)|<(?:script|pre|style|textarea|!--))/i;

/** Detect source constructs that Formatted mode cannot losslessly represent
 * (YAML front matter including with UTF-8 BOM, reference-link definitions,
 * display math, and malformed GFM tables whose body rows exceed header width). */
export function checkRawPreservation(source) {
  const text = String(source ?? '');
  const clean = text.startsWith('\uFEFF') ? text.slice(1) : text;
  if (clean.length > 8 * 1024 * 1024) return true;
  const lines = clean.split(/\r?\n/);
  let fence = null;
  for (let i = 0; i < lines.length; i++) {
    const rawLine = lines[i];
    if (i === 0 && rawLine === '---') return true;
    if (fence) {
      if (isFenceClose(rawLine, fence)) fence = null;
      continue;
    }
    const opened = matchFenceOpen(rawLine);
    if (opened) { fence = opened; continue; }

    // Detect malformed GFM tables where any body row has more cells than the header.
    if (i + 1 < lines.length && rawLine.trim() !== '') {
      const next = lines[i + 1];
      if (next.includes('-') && (rawLine.includes('|') || next.includes('|')) && TABLE_DELIM_RE.test(next)) {
        const headerCols = countTableCells(rawLine);
        const delimCols = countTableCells(next);
        if (headerCols > 0 && headerCols === delimCols) {
          let j = i + 2;
          while (j < lines.length) {
            const bodyLine = lines[j];
            if (!bodyLine.trim()) break;
            if (matchFenceOpen(bodyLine) || TABLE_END_RE.test(bodyLine)) break;
            if (countTableCells(bodyLine) > headerCols) return true;
            j++;
          }
          i = j - 1;
          continue;
        }
      }
    }

    const line = rawLine.replace(/<\/?u>/gi, '').replace(/`[^`]*`/g, '').replace(/\\</g, '');
    if (/^ {0,3}\[[^\]]+\]:|^\$\$/i.test(line)) return true;
  }
  return false;
}

/** Extract VS Code / monospace code-block HTML clipboard payloads into clean
 * <pre><code> (multi-line) or <code> (single-line) without double blank lines. */
function decodeBasicEntities(text) {
  return text.replace(/&(#x[0-9a-f]+|#\d+|amp|lt|gt|quot|apos|nbsp);/gi, (full, entity) => {
    const low = entity.toLowerCase();
    if (low === 'amp') return '&';
    if (low === 'lt') return '<';
    if (low === 'gt') return '>';
    if (low === 'quot') return '"';
    if (low === 'apos') return "'";
    if (low === 'nbsp') return ' ';
    if (entity[0] === '#') {
      const n = entity[1].toLowerCase() === 'x' ? parseInt(entity.slice(2), 16) : parseInt(entity.slice(1), 10);
      if (Number.isFinite(n) && n > 0 && n <= 0x10ffff) return String.fromCodePoint(n);
    }
    return full;
  });
}

function escapeHtmlText(text) {
  return text.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;');
}

export function normalizeVscodePastedHTML(html) {
  if (typeof html !== 'string' || !html.includes('<div')) return html;
  const cleaned = html
    .replace(/^\s*(?:<meta\b[^>]*>\s*)*(?:<!--StartFragment-->\s*)?/i, '')
    .replace(/(?:\s*<!--EndFragment-->)?\s*$/i, '');
  const rootMatch = cleaned.match(/^<div\b[^>]*\bstyle\s*=\s*(?:"([^"]*)"|'([^']*)')[^>]*>([\s\S]*)<\/div>$/i);
  if (!rootMatch) return html;
  const style = rootMatch[1] ?? rootMatch[2] ?? '';
  const inner = rootMatch[3];
  if (!/white-space\s*:\s*pre/i.test(style)) return html;
  if (!/font-family\s*:[^;]*(?:monospace|consolas|cascadia|courier|menlo|monaco|fira|jetbrains|sf\s*mono)/i.test(style)) return html;
  if (/<(?:table|thead|tbody|tr|td|th|ul|ol|li|h[1-6]|blockquote|img|p)\b/i.test(inner)) return html;
  if (!/<div\b/i.test(inner)) return html;

  const lines = [];
  const tokenRe = /<div\b[^>]*>([\s\S]*?)<\/div>|<br\s*\/?>/gi;
  let match, matchedLength = 0;
  while ((match = tokenRe.exec(inner)) !== null) {
    matchedLength += match[0].length;
    if (match[1] === undefined) {
      lines.push('');
    } else {
      const stripped = match[1].replace(/<br\s*\/?>/gi, '').replace(/<[^>]+>/g, '');
      lines.push(decodeBasicEntities(stripped));
    }
  }
  const leftover = inner.replace(tokenRe, '').trim();
  if (!lines.length || leftover.length > 0) return html;
  if (lines.length === 1) return `<code>${escapeHtmlText(lines[0])}</code>`;
  return `<pre><code>${escapeHtmlText(lines.join('\n'))}</code></pre>`;
}

const HTML_RAW_OPEN_RE = /^ {0,3}<(pre|script|style|textarea)(?:[\s/>]|$)/i;
const REF_DEF_RE = /^ {0,3}\[([^\]\n]+)\]:[ \t]*(?:<[^>\n]+>|\S+)(?:[ \t]+(?:"[^"\n]*"|'[^'\n]*'|\([^)\n]*\)))?[ \t]*$/;
const LIST_OR_INDENT_RE = /^(?: {0,3}(?:[-+*]|\d+[.)])[ \t]| {2,}|\t)/;

/** Split a large Markdown document at safe top-level blank-line boundaries
 * (strictly outside code fences, HTML blocks, loose lists, and blockquotes)
 * while extracting reference-link definitions so every chunk resolves them. */
export function splitMarkdownChunks(source, targetChunkChars = 49152) {
  const normalized = String(source ?? '').replace(/^\uFEFF/, '').replace(/\r\n?/g, '\n');
  if (normalized.length <= 65536) return { chunks: [normalized], refDefs: '' };

  const lines = normalized.split('\n');
  const refDefLines = [];
  const chunks = [];
  let current = [];
  let currentLen = 0;
  let fence = null;
  let htmlEndRe = null;
  let prevNonBlankQuote = false;

  const updateHtmlState = line => {
    if (htmlEndRe) {
      if (htmlEndRe.test(line)) htmlEndRe = null;
      return;
    }
    const rawTag = line.match(HTML_RAW_OPEN_RE);
    if (rawTag) {
      const closeRe = new RegExp(`</${rawTag[1]}\\s*>`, 'i');
      if (!closeRe.test(line)) htmlEndRe = closeRe;
      return;
    }
    if (/^ {0,3}<!--/.test(line) && !line.includes('-->')) { htmlEndRe = /-->/; return; }
    if (/^ {0,3}<\?/.test(line) && !line.includes('?>')) { htmlEndRe = /\?>/; return; }
    if (/^ {0,3}<!\[CDATA\[/.test(line) && !line.includes(']]>')) { htmlEndRe = /\]\]>/; return; }
    if (/^ {0,3}<![A-Z]/.test(line) && !line.includes('>')) { htmlEndRe = />/; }
  };

  // Pass 1: collect any reference-link definitions outside fences / HTML blocks.
  {
    let f = null, h = null;
    for (let i = 0; i < lines.length; i++) {
      const line = lines[i];
      if (f) { if (isFenceClose(line, f)) f = null; continue; }
      if (h) { if (h.test(line)) h = null; continue; }
      const opened = matchFenceOpen(line);
      if (opened) { f = opened; continue; }
      const rawTag = line.match(HTML_RAW_OPEN_RE);
      if (rawTag) { const closeRe = new RegExp(`</${rawTag[1]}\\s*>`, 'i'); if (!closeRe.test(line)) h = closeRe; continue; }
      if (/^ {0,3}<!--/.test(line) && !line.includes('-->')) { h = /-->/; continue; }
      if (REF_DEF_RE.test(line)) {
        refDefLines.push(line);
        if (i + 1 < lines.length && /^ {0,3}(?:"[^"\n]*"|'[^'\n]*'|\([^)\n]*\))[ \t]*$/.test(lines[i + 1])) {
          refDefLines.push(lines[++i]);
        }
      }
    }
  }
  const refDefs = refDefLines.join('\n');

  // Pass 2: split at safe top-level single blank lines.
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const inRawBefore = Boolean(fence || htmlEndRe);
    if (fence) {
      if (isFenceClose(line, fence)) fence = null;
    } else if (htmlEndRe) {
      updateHtmlState(line);
    } else {
      const opened = matchFenceOpen(line);
      if (opened) fence = opened;
      else updateHtmlState(line);
    }

    const isBlank = line.trim() === '';
    if (!inRawBefore && !fence && !htmlEndRe && isBlank && currentLen >= targetChunkChars) {
      // Only split on a single blank line (multiple consecutive blank lines can
      // represent intentional empty paragraphs in Tiptap Markdown).
      const prevLine = current.length ? current[current.length - 1] : '';
      const nextLine = i + 1 < lines.length ? lines[i + 1] : null;
      const safe =
        prevLine.trim() !== '' &&
        nextLine !== null &&
        nextLine.trim() !== '' &&
        !LIST_OR_INDENT_RE.test(nextLine) &&
        !(prevNonBlankQuote && /^ {0,3}>/.test(nextLine));
      if (safe) {
        chunks.push(current.join('\n'));
        current = [];
        currentLen = 0;
        prevNonBlankQuote = false;
        continue;
      }
    }

    current.push(line);
    currentLen += line.length + 1;
    if (!isBlank && !fence && !htmlEndRe) prevNonBlankQuote = /^ {0,3}>/.test(line);
  }
  if (current.length) chunks.push(current.join('\n'));
  return { chunks, refDefs };
}

/** Parse Markdown in linear O(N) time by splitting large inputs at safe
 * top-level boundaries while maintaining exact ProseMirror JSON parity. */
export function parseMarkdownChunked(manager, source) {
  const clean = String(source ?? '').replace(/^\uFEFF/, '');
  if (clean.length <= 65536) return manager.parse(clean);
  const { chunks, refDefs } = splitMarkdownChunks(clean);
  if (chunks.length <= 1) return manager.parse(clean);
  let sharedLinks = null;
  if (refDefs && typeof manager.createLexer === 'function' && typeof manager.parseTokens === 'function') {
    const refLexer = manager.createLexer();
    refLexer.lex(refDefs);
    if (refLexer.tokens?.links && Object.keys(refLexer.tokens.links).length > 0) {
      sharedLinks = refLexer.tokens.links;
    }
  }
  const content = [];
  for (let i = 0; i < chunks.length; i++) {
    let parsedContent;
    if (sharedLinks) {
      const prevLexer = manager.activeParseLexer;
      const lexer = manager.createLexer();
      manager.activeParseLexer = lexer;
      try {
        // Run blockTokens first so `def` tokens are emitted identically to unchunked
        // lex(), then merge document-wide links before inlineTokens resolves references.
        lexer.blockTokens(chunks[i], lexer.tokens);
        for (const [key, val] of Object.entries(sharedLinks)) {
          if (!Object.hasOwn(lexer.tokens.links, key)) lexer.tokens.links[key] = val;
        }
        for (let k = 0; k < lexer.inlineQueue.length; k++) {
          const item = lexer.inlineQueue[k];
          lexer.inlineTokens(item.src, item.tokens);
        }
        lexer.inlineQueue = [];
        parsedContent = manager.parseTokens(lexer.tokens, true);
      } finally {
        manager.activeParseLexer = prevLexer;
      }
    } else {
      parsedContent = manager.parse(chunks[i])?.content;
    }
    if (Array.isArray(parsedContent) && parsedContent.length) {
      for (let j = 0; j < parsedContent.length; j++) content.push(parsedContent[j]);
    }
  }
  return { type: 'doc', content };
}
