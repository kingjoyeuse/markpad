import {createWorkbook, validateWorkbook, sheetBounds, columnName, createEvaluator, parseCellAddress} from './workbook.js';
import {formatNumber} from './numbers.js';
import {isFenceOpen, isFenceClose} from './code-indent.js';

export const MAX_EXPORTED_TABLE_CELLS=100000;
const CACHE_LIMIT=8;
const visibleCache=new Map();
const appendixCache=new Map();

function checksum(text) {
  let hash=2166136261;
  for (const character of text.replace(/\r\n/g,'\n')) {
    const code=character.codePointAt(0);
    hash=Math.imul(hash^code,16777619)>>>0;
  }
  return hash.toString(16).padStart(8,'0');
}

function escapeText(text) {
  return String(text).replaceAll('&','&amp;').replaceAll('<','&lt;').replaceAll('>','&gt;')
    .replace(/[\\`*_{}[\]()|~]/g,'\\$&').replace(/\r\n|\r|\n/g,'<br>');
}
function escapeHeading(text) { return escapeText(text).replaceAll('#','\\#'); }

function hasWorkbookContent(workbook) {
  return Boolean(
    Object.keys(workbook.linkedCells || {}).length ||
    workbook.sheets.some(
      sheet =>
        Object.values(sheet.cells).some(value => value !== '') ||
        sheet.defaultColumnWidth !== undefined ||
        sheet.defaultRowHeight !== undefined ||
        Object.keys(sheet.columnWidths || {}).length ||
        Object.keys(sheet.rowHeights || {}).length
    )
  );
}

function cacheGet(map, key) {
  if (!map.has(key)) return undefined;
  const value = map.get(key);
  map.delete(key);
  map.set(key, value);
  return value;
}

function cacheSet(map, key, value) {
  if (map.has(key)) map.delete(key);
  else if (map.size >= CACHE_LIMIT) map.delete(map.keys().next().value);
  map.set(key, value);
}

function buildVisibleTables(workbook) {
  if (!hasWorkbookContent(workbook)) return { markdown: '', usedSparse: false };
  const getValue = createEvaluator(workbook), sections = [];
  let exportedCells = 0;
  let usedSparse = false;
  for (const sheet of workbook.sheets) {
    const bounds = sheetBounds(sheet);
    const rows = Math.max(1, bounds.rows), cols = Math.max(1, bounds.cols);
    const rectCells = rows * cols;
    if (exportedCells + rectCells <= MAX_EXPORTED_TABLE_CELLS) {
      exportedCells += rectCells;
      const columns = Array.from({ length: cols }, (_, col) => columnName(col));
      const lines = [`## ${escapeHeading(sheet.name)}`, '', `| ${columns.join(' | ')} |`, `| ${columns.map(() => '---').join(' | ')} |`];
      for (let row = 0; row < rows; row++) {
        lines.push(`| ${columns.map(column => escapeText(formatNumber(getValue(sheet.id, `${column}${row + 1}`)))).join(' | ')} |`);
      }
      sections.push(lines.join('\n'));
    } else {
      usedSparse = true;
      const populated = [];
      for (const [address, raw] of Object.entries(sheet.cells || {})) {
        if (raw === '') continue;
        try {
          const point = parseCellAddress(address);
          populated.push({ address, row: point.row, col: point.col });
        } catch { /* ignore invalid cell addresses */ }
      }
      populated.sort((a, b) => a.row - b.row || a.col - b.col);
      const remainingBudget = Math.max(0, MAX_EXPORTED_TABLE_CELLS - exportedCells);
      const maxRows = Math.floor(remainingBudget / 2);
      const limit = populated.length <= maxRows ? populated.length : Math.max(0, maxRows - 1);
      const lines = [`## ${escapeHeading(sheet.name)}`, '', '| Cell | Value |', '| --- | --- |'];
      for (let i = 0; i < limit; i++) {
        const entry = populated[i];
        lines.push(`| ${entry.address} | ${escapeText(formatNumber(getValue(sheet.id, entry.address)))} |`);
      }
      if (populated.length === 0) {
        lines.push('|  |  |');
      } else if (limit < populated.length) {
        const omitted = populated.length - limit;
        lines.push(`| … | ${omitted} more cell${omitted === 1 ? '' : 's'} stored in Markpad metadata |`);
      }
      exportedCells = Math.min(MAX_EXPORTED_TABLE_CELLS, exportedCells + Math.max(1, limit) * 2);
      sections.push(lines.join('\n'));
    }
  }
  return { markdown: sections.join('\n\n'), usedSparse };
}

function cachedVisibleTables(normalized, workbookJson) {
  let entry = cacheGet(visibleCache, workbookJson);
  if (!entry) {
    const built = buildVisibleTables(normalized);
    entry = {
      markdown: built.markdown,
      usedSparse: built.usedSparse,
      visibleHash: built.markdown ? checksum(built.markdown) : '',
    };
    cacheSet(visibleCache, workbookJson, entry);
  }
  return entry;
}

/** A plain Markdown body plus optional readable tables and lossless metadata. */
export function serializeDocument(body, workbook, options = {}) {
  body = String(body ?? '');
  const normalized = validateWorkbook(workbook || createWorkbook());
  if (!hasWorkbookContent(normalized)) return body;
  const workbookJson = JSON.stringify(normalized);
  const bodyWithoutBOM = body.startsWith('\uFEFF') ? body.slice(1) : body;
  const useCRLF = options?.useCRLF !== undefined ? Boolean(options.useCRLF) : body.includes('\r\n');
  const eol = useCRLF ? '\r\n' : '\n';
  const logicalSeparator =
    bodyWithoutBOM === '' || bodyWithoutBOM.endsWith('\n\n') || bodyWithoutBOM.endsWith('\r\n\r\n')
      ? ''
      : bodyWithoutBOM.endsWith('\n')
        ? '\n'
        : '\n\n';
  const emittedSeparator = logicalSeparator ? (useCRLF ? logicalSeparator.replaceAll('\n', '\r\n') : logicalSeparator) : '';

  const appendixKey = `${eol}|${logicalSeparator}|${workbookJson}`;
  let appendix = cacheGet(appendixCache, appendixKey);
  if (appendix === undefined) {
    const visibleEntry = cachedVisibleTables(normalized, workbookJson);
    if (!visibleEntry.markdown) return body;
    // v2 makes older builds preserve unfamiliar managed data rather than silently
    // saving it back without cell links, sheet-wide default dimensions, or sparse tables.
    const version =
      normalized.linkedCells ||
      visibleEntry.usedSparse ||
      normalized.sheets.some(s => s.defaultColumnWidth !== undefined || s.defaultRowHeight !== undefined)
        ? 2
        : 1;
    const metadata = { version, separator: logicalSeparator, visibleHash: visibleEntry.visibleHash, workbook: normalized };
    const START = `<!-- markpad:workbook:v${version}:start -->`;
    const END = `<!-- markpad:workbook:v${version}:end -->`;
    const DATA = `<!-- markpad:workbook:v${version}:data `;
    // URI encoding keeps the comment single-line and ASCII; encoding hyphens too
    // guarantees cell text can never terminate or invalidate the HTML comment.
    const payload = encodeURIComponent(JSON.stringify(metadata)).replaceAll('-', '%2D');
    const visibleOut = useCRLF ? visibleEntry.markdown.replaceAll('\n', '\r\n') : visibleEntry.markdown;
    appendix = `${START}${eol}${DATA}${payload} -->${eol}${visibleOut}${eol}${END}${eol}`;
    cacheSet(appendixCache, appendixKey, appendix);
  }
  return `${body}${emittedSeparator}${appendix}`;
}

function isInsideFence(prefix) {
  let fence = null;
  let first = true;
  for (let line of prefix.split(/\r?\n/)) {
    if (first) {
      first = false;
      if (line.startsWith('\uFEFF')) line = line.slice(1);
    }
    if (fence) {
      if (isFenceClose(line, fence)) fence = null;
    } else {
      const open = isFenceOpen(line);
      if (open) fence = open;
    }
  }
  return Boolean(fence);
}

/** Fast check/slice of the trailing Markpad workbook section without JSON decoding or formula eval. */
export function extractWorkbookRawSlice(source) {
  const text = String(source ?? '');
  if (!text.includes('<!-- markpad:workbook:v')) {
    return { hasWorkbook: false, startOffset: -1, bodySlice: text, trailer: '' };
  }
  const hasBOM = text.startsWith('\uFEFF');
  const scanText = hasBOM ? text.slice(1) : text;
  const starts = [...scanText.matchAll(/^<!-- markpad:workbook:v([12]):start -->\r?$/gm)];
  if (!starts.length) {
    return { hasWorkbook: false, startOffset: -1, bodySlice: text, trailer: '' };
  }
  const offset = starts.at(-1).index;
  const prefix = scanText.slice(0, offset);
  if (isInsideFence(prefix)) {
    return { hasWorkbook: false, startOffset: -1, bodySlice: text, trailer: '' };
  }
  const startOffset = (hasBOM ? 1 : 0) + offset;
  return {
    hasWorkbook: true,
    startOffset,
    bodySlice: text.slice(0, startOffset),
    trailer: text.slice(startOffset),
  };
}

/** Remove any workbook.linkedCells IDs that no longer appear as #markpad-cell-<id> in body. */
export function pruneOrphanedLinkedCells(workbook, body) {
  const links = workbook?.linkedCells;
  if (!links || typeof links !== 'object') return false;
  const keys = Object.keys(links);
  if (!keys.length) return false;
  const present = new Set();
  const text = String(body ?? '');
  for (const match of text.matchAll(/#markpad-cell-([a-zA-Z0-9_-]{1,80})(?![a-zA-Z0-9_-])/g)) {
    present.add(match[1]);
  }
  const remaining = Object.create(null);
  let pruned = false;
  let kept = 0;
  for (const id of keys) {
    if (present.has(id)) {
      remaining[id] = links[id];
      kept++;
    } else {
      pruned = true;
    }
  }
  if (!pruned) return false;
  if (kept === 0) delete workbook.linkedCells;
  else workbook.linkedCells = remaining;
  return true;
}

/**
 * Only the exact, marked trailing workbook is owned by Markpad. If a table was
 * changed by an outside editor, preserve the entire original text and report
 * that conflict instead of silently restoring stale formulas over those edits.
 */
export function parseDocument(input) {
  const text = String(input ?? '');
  const unchanged = (warning) => ({ body: text, workbook: createWorkbook(), warnings: warning ? [warning] : [] });
  if (!text.includes('<!-- markpad:workbook:v')) return unchanged();
  const hasBOM = text.startsWith('\uFEFF');
  const scanText = hasBOM ? text.slice(1) : text;
  const starts = [...scanText.matchAll(/^<!-- markpad:workbook:v([12]):start -->\r?$/gm)];
  if (!starts.length) return unchanged();
  const offset = starts.at(-1).index;
  const prefix = scanText.slice(0, offset);
  if (isInsideFence(prefix)) return unchanged();
  const tail = scanText.slice(offset).replace(/\r\n/g, '\n');
  const match = tail.match(/^<!-- markpad:workbook:v([12]):start -->\n<!-- markpad:workbook:v\1:data ([^\n]+) -->\n([\s\S]*)\n<!-- markpad:workbook:v\1:end -->(?:\n)?$/);
  if (!match) return unchanged('The Markpad spreadsheet section is incomplete or has text after it. Its original Markdown has been kept in the document.');
  if (match[2].length > 30000000) return unchanged('The spreadsheet metadata is too large to import safely. Its original Markdown has been kept.');
  try {
    const metadata = JSON.parse(decodeURIComponent(match[2]));
    if (metadata.version !== Number(match[1]) || !['', '\n', '\n\n'].includes(metadata.separator) || typeof metadata.visibleHash !== 'string') throw new Error('Unsupported spreadsheet metadata.');
    const workbook = validateWorkbook(metadata.workbook);
    if (checksum(match[3]) !== metadata.visibleHash) return unchanged('The saved spreadsheet tables were edited outside the spreadsheet. Their Markdown has been kept in the document so those edits are not overwritten; the sidebar starts with an empty Data tab.');
    // Validate consistency of metadata and visible values too. Otherwise a
    // hand-edited formula could appear to have an unrelated displayed result.
    const workbookJson = JSON.stringify(workbook);
    const visibleEntry = cachedVisibleTables(workbook, workbookJson);
    if (visibleEntry.visibleHash !== metadata.visibleHash) return unchanged('The spreadsheet metadata and displayed tables disagree. Their original Markdown has been kept in the document.');
    let separator = metadata.separator;
    if (separator) {
      const windowsSeparator = separator.replaceAll('\n', '\r\n');
      if (prefix.endsWith(windowsSeparator)) separator = windowsSeparator;
      else if (!prefix.endsWith(separator)) throw new Error('The spreadsheet separator changed.');
    }
    const bodyWithoutBOM = separator ? prefix.slice(0, -separator.length) : prefix;
    return { body: (hasBOM ? '\uFEFF' : '') + bodyWithoutBOM, workbook, warnings: [] };
  } catch (error) {
    return unchanged(`The spreadsheet section could not be imported (${error.message}). Its original Markdown has been kept in the document.`);
  }
}
