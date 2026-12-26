/** Small, bounded expression interpreter. Never executes JavaScript. */
export class FormulaError extends Error {
  constructor(code = '#VALUE!', message = code) { super(message); this.name = 'FormulaError'; this.code = code; }
}

const CURRENCY = /\p{Sc}/u;
const MAX_EXPRESSION_LENGTH = 20000;
const MAX_NODES = 10000;
const MAX_DEPTH = 128;
const MAX_TEXT_LENGTH = 100000;
const MAX_WILDCARD_STEPS = 2000000;

function finite(value) {
  if (typeof value !== 'number' || !Number.isFinite(value)) throw new FormulaError('#NUM!', 'The result is outside the supported number range.');
  return Object.is(value, -0) ? 0 : value;
}

/**
 * Parse a complete numeric value, including currency symbols. US grouping is
 * the default. A comma with one/two trailing digits is treated as a decimal;
 * with three it is a thousands separator. Both separators identify locale by
 * their order, provided grouping is well formed.
 */
export function parseNumberLiteral(input) {
  let text = String(input).trim().replace(/\u2212/g, '-').replace(/[\u00a0\u202f]/g, ' ');
  if (!text || text.length > 512) return null;
  let negative = false;
  if (text.startsWith('(') && text.endsWith(')')) {
    // Parentheses are mathematical grouping unless a currency symbol makes
    // accounting notation explicit: (2) is 2; ($2) is -2.
    if (!CURRENCY.test(text)) return null;
    negative = true; text = text.slice(1, -1).trim();
  }
  let signSeen = false;
  if (/^[+-]/.test(text)) { negative = text[0] === '-' ? !negative : negative; signSeen = true; text = text.slice(1).trim(); }
  if (text && CURRENCY.test(text[0])) text = text.slice(1).trim();
  if (!signSeen && /^[+-]/.test(text)) { negative = text[0] === '-' ? !negative : negative; text = text.slice(1).trim(); }
  if (text && CURRENCY.test(text.at(-1))) text = text.slice(0, -1).trim();
  if (!text || CURRENCY.test(text) || /[^\d., eE+-]/.test(text)) return null;

  let exponent = '';
  const exponentMatch = text.match(/[eE][+-]?\d+$/);
  if (exponentMatch) { exponent = exponentMatch[0]; text = text.slice(0, -exponent.length); }
  if (/[eE+-]/.test(text)) return null;
  // Spaces are grouping separators only, never arbitrary whitespace in digits.
  if (text.includes(' ')) {
    if (!/^\d{1,3}(?: \d{3})+(?:[.,]\d+)?$/.test(text)) return null;
    text = text.replaceAll(' ', '');
  }
  const comma = text.lastIndexOf(',');
  const dot = text.lastIndexOf('.');
  if (comma >= 0 && dot >= 0) {
    if (dot > comma) {
      if (!/^\d{1,3}(?:,\d{3})+\.\d+$/.test(text)) return null;
      text = text.replaceAll(',', '');
    } else {
      if (!/^\d{1,3}(?:\.\d{3})+,\d+$/.test(text)) return null;
      text = text.replaceAll('.', '').replace(',', '.');
    }
  } else if (comma >= 0) {
    if (/^\d{1,3}(?:,\d{3})+$/.test(text)) text = text.replaceAll(',', '');
    else if (/^\d+,\d{1,2}$/.test(text)) text = text.replace(',', '.');
    else return null;
  } else if (/^\d{1,3}(?:\.\d{3}){2,}$/.test(text)) text=text.replaceAll('.','');
  else if (!/^(?:\d+(?:\.\d*)?|\.\d+)$/.test(text)) return null;
  const value = Number(text + exponent) * (negative ? -1 : 1);
  return Number.isFinite(value) ? (Object.is(value, -0) ? 0 : value) : null;
}

function lex(source) {
  const tokens = [];
  let pos = 0;
  const parentheses = [];
  const add = (type, value, extra = {}) => {
    tokens.push({type, value, ...extra});
    if (tokens.length > MAX_NODES) throw new FormulaError('#NUM!', 'This expression is too large.');
  };
  while (pos < source.length) {
    const rest = source.slice(pos);
    if (/^\s/.test(rest)) { pos++; continue; }
    const character = rest[0];
    const errorLiteral=rest.match(/^#(?:REF!|VALUE!|DIV\/0!|NUM!|NAME\?|N\/A|CYCLE!|ERROR!)/i);
    if (errorLiteral) { add('literal',errorLiteral[0].toUpperCase()); pos += errorLiteral[0].length; continue; }
    if (character === '"') {
      let value = ''; let end = pos + 1; let closed = false;
      while (end < source.length) {
        if (source[end] === '"') {
          if (source[end + 1] === '"') { value += '"'; end += 2; continue; }
          closed = true; end++; break;
        }
        value += source[end++];
      }
      if (!closed) throw new FormulaError('#VALUE!', 'Unclosed text literal.');
      add('literal', value); pos = end; continue;
    }
    // Quoted sheet names use Excel's doubled-apostrophe escaping.
    const quotedReference = rest.match(/^'((?:[^']|'')+)'!(\$?[A-Za-z]{1,3}\$?\d+)/);
    if (quotedReference) {
      add('reference', quotedReference[2].toUpperCase(), {sheet: quotedReference[1].replaceAll("''", "'")});
      pos += quotedReference[0].length; continue;
    }
    const sheetReference = rest.match(/^([A-Za-z_](?:[A-Za-z0-9_. ]{0,98}[A-Za-z0-9_.])?)!(\$?[A-Za-z]{1,3}\$?\d+)/);
    if (sheetReference) {
      add('reference', sheetReference[2].toUpperCase(), {sheet: sheetReference[1]}); pos += sheetReference[0].length; continue;
    }
    // A dollar-prefixed cell reference is not a currency amount.
    const absoluteReference=rest.match(/^\$[A-Za-z]{1,3}\$?[1-9]\d*(?![A-Za-z0-9_.])/);
    if(absoluteReference){add('reference',absoluteReference[0].toUpperCase());pos+=absoluteReference[0].length;continue;}
    const currencyPrefix = CURRENCY.test(character);
    if (/\d|\./.test(character) || currencyPrefix) {
      let start = currencyPrefix ? 1 : 0;
      while (currencyPrefix && /\s/.test(rest[start] || 'x')) start++;
      const numberRest = rest.slice(start);
      const functionContext = parentheses.some(Boolean);
      // In functions commas separate arguments. Currency prefixes make grouped
      // values explicit; otherwise use A1 references or ungrouped numeric args.
      const numericPattern = !functionContext || currencyPrefix
        ? /^(?:\d{1,3}(?:\.\d{3})+,\d+|\d{1,3}(?:,\d{3})+(?:\.\d+)?|\d{1,3}(?:[ \u00a0\u202f]\d{3})+(?:[.,]\d+)?|\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?/
        : /^(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?/;
      const numeric = numberRest.match(numericPattern);
      if (!numeric) throw new FormulaError('#VALUE!', 'Invalid number.');
      let consumed = start + numeric[0].length;
      const suffix = rest.slice(consumed).match(/^\s*(\p{Sc})/u);
      if (suffix) consumed += suffix[0].length;
      const raw = rest.slice(0, consumed);
      const value = parseNumberLiteral(raw);
      if (value === null) throw new FormulaError('#VALUE!', `Invalid number: ${raw}`);
      add('literal', value); pos += consumed; continue;
    }
    const identifier = rest.match(/^\$?[A-Za-z_][A-Za-z0-9_.$]*/);
    if (identifier) {
      const value = identifier[0].toUpperCase();
      const isFunction = /^\s*\(/.test(rest.slice(identifier[0].length));
      if (!isFunction && /^\$?[A-Z]{1,3}\$?\d+$/.test(value)) add('reference', value);
      else add('identifier', value);
      pos += identifier[0].length; continue;
    }
    const operator = rest.match(/^(?:<=|>=|<>|!=|==|[+\-*/^%&=<>(),;:])/);
    if (!operator) throw new FormulaError('#VALUE!', `Unsupported character: ${character}`);
    const value = operator[0];
    if (value === '(') parentheses.push(tokens.at(-1)?.type === 'identifier');
    if (value === ')') parentheses.pop();
    add('operator', value); pos += value.length;
  }
  add('end', ''); return tokens;
}

const AST_CACHE_LIMIT = 4096;
const astCache = new Map();

function parse(source) {
  const tokens = lex(source); let index = 0; let depth = 0;
  const peek = () => tokens[index];
  const take = value => { if (peek()?.type === 'operator' && peek().value === value) { index++; return true; } return false; };
  const require = value => { if (!take(value)) throw new FormulaError('#VALUE!', `Expected ${value}.`); };
  const guard = fn => {
    if (++depth > MAX_DEPTH) throw new FormulaError('#NUM!', 'This expression is nested too deeply.');
    try { return fn(); } finally { depth--; }
  };
  function primary() { return guard(() => {
    const token = peek();
    if (take('(')) { const expression = comparison(); require(')'); return expression; }
    if (token.type === 'literal') { index++; return {type:'literal', value:token.value}; }
    if (token.type === 'reference') {
      index++;
      if (take(':')) {
        const end = peek();
        if (end.type !== 'reference') throw new FormulaError('#REF!', 'A range needs two cell addresses.');
        index++; return {type:'range', start:token, end};
      }
      return {type:'reference', ...token};
    }
    if (token.type === 'identifier') {
      index++;
      if (take('(')) {
        const args = [];
        if (!take(')')) { do { args.push(comparison()); } while (take(',') || take(';')); require(')'); }
        return {type:'function', name:token.value, args};
      }
      if (token.value === 'TRUE' || token.value === 'FALSE') return {type:'literal', value:token.value === 'TRUE'};
      if (token.value === 'PI') return {type:'literal', value:Math.PI};
      return {type:'variable', name:token.value};
    }
    throw new FormulaError('#VALUE!', 'An operand is missing.');
  }); }
  function postfix() { let node = primary(); while (take('%')) node = {type:'percent', node}; return node; }
  // Mathematical precedence: -2^2 = -(2^2), and exponentiation associates right.
  function power() { let node = postfix(); if (take('^')) node = {type:'binary', op:'^', left:node, right:unary()}; return node; }
  function unary() { return guard(() => take('+') ? {type:'unary', op:'+', node:unary()} : take('-') ? {type:'unary', op:'-', node:unary()} : power()); }
  function multiply() { let node = unary(); while (peek()?.type === 'operator' && (peek().value === '*' || peek().value === '/')) { const op = tokens[index++].value; node = {type:'binary', op, left:node, right:unary()}; } return node; }
  function add() { let node = multiply(); while (peek()?.type === 'operator' && (peek().value === '+' || peek().value === '-')) { const op = tokens[index++].value; node = {type:'binary', op, left:node, right:multiply()}; } return node; }
  function concatenate() { let node = add(); while (take('&')) node = {type:'binary', op:'&', left:node, right:add()}; return node; }
  function comparison() { let node = concatenate(); while (peek()?.type === 'operator' && ['=','==','!=','<>','<','>','<=','>='].includes(peek().value)) { const op = tokens[index++].value; node = {type:'binary', op, left:node, right:concatenate()}; } return node; }
  const tree = comparison();
  if (peek().type !== 'end') throw new FormulaError('#VALUE!', `Unexpected token: ${peek().value}`);
  return tree;
}

function parseCached(source) {
  const cached = astCache.get(source);
  if (cached !== undefined) {
    astCache.delete(source);
    astCache.set(source, cached);
    return cached;
  }
  const tree = parse(source);
  if (source.length <= 4096) {
    if (astCache.size >= AST_CACHE_LIMIT) astCache.delete(astCache.keys().next().value);
    astCache.set(source, tree);
  }
  return tree;
}

function isError(value) { return typeof value === 'string' && /^#(?:REF!|VALUE!|DIV\/0!|NUM!|NAME\?|N\/A|CYCLE!|ERROR!)/.test(value); }
function checkError(value) { if (isError(value)) throw new FormulaError(value); return value; }
function requireScalar(value) {
  checkError(value);
  if (Array.isArray(value)) throw new FormulaError('#VALUE!', 'A range cannot be used as a single value.');
  return value;
}
function numeric(value) {
  requireScalar(value);
  if (typeof value === 'number') return finite(value);
  if (typeof value === 'boolean') return Number(value);
  if (value === '' || value == null) return 0;
  const parsed = parseNumberLiteral(value);
  if (parsed === null) throw new FormulaError('#VALUE!', 'This value is not numeric.');
  return parsed;
}
function truthy(value) {
  requireScalar(value);
  if (typeof value === 'boolean') return value;
  if (value === '' || value == null) return false;
  return numeric(value) !== 0;
}
function toText(value) {
  return formatNumber(requireScalar(value));
}
function flatten(values) { return values.flat(Infinity); }

function snap15(value) {
  if (!Number.isFinite(value) || value === 0 || Number.isSafeInteger(value)) return Object.is(value, -0) ? 0 : value;
  return Number(value.toPrecision(15));
}

function decimalRound(name, value, digits) {
  if (Math.abs(digits) > 308) throw new FormulaError('#NUM!');
  if (value === 0) return 0;
  const sign = Math.sign(value);
  const abs = Math.abs(value);
  const snapped = snap15(abs);
  const [mantissa, expStr] = snapped.toExponential().split('e');
  const exp = Number(expStr);
  const dot = mantissa.indexOf('.');
  const fracLen = dot === -1 ? 0 : mantissa.length - dot - 1;
  const shiftedExp = exp + digits;
  if (shiftedExp >= fracLen) return finite(sign * snapped);
  if (shiftedExp < -1) {
    if (name === 'ROUNDUP') return finite(sign * Number(`1e${-digits}`));
    return 0;
  }
  const scaled = Number(`${mantissa}e${shiftedExp}`);
  const rounded = name === 'ROUNDUP' ? Math.ceil(scaled) : name === 'ROUNDDOWN' ? Math.floor(scaled) : Math.floor(scaled + 0.5);
  return finite(sign * Number(`${rounded}e${-digits}`));
}

function decimalFloorCeil(name, value, step) {
  if (!step) return 0;
  if (Number.isSafeInteger(value) && Number.isSafeInteger(step)) {
    const rem = value % step;
    if (rem === 0) return finite(value);
    if (name === 'FLOOR') {
      const diff = rem < 0 ? rem + step : rem;
      return finite(value - diff);
    }
    const diff = rem > 0 ? step - rem : -rem;
    return finite(value + diff);
  }
  const q = snap15(value / step);
  const k = name === 'FLOOR' ? Math.floor(q) : Math.ceil(q);
  return finite(snap15(k * step));
}

function decimalMod(a, b) {
  if (b === 0) throw new FormulaError('#DIV/0!');
  if (Number.isSafeInteger(a) && Number.isSafeInteger(b)) {
    const r = a % b;
    if (r === 0) return 0;
    return finite(r * b < 0 ? r + b : r);
  }
  const qExact = snap15(a / b);
  if (Number.isInteger(qExact)) return 0;
  const rem = snap15(a - b * Math.floor(qExact));
  if (rem === 0 || Math.abs(rem) === Math.abs(b)) return 0;
  return finite(rem);
}

function compareValues(a, b) {
  requireScalar(a);
  requireScalar(b);
  if (a == null && b == null) return 0;
  const va = a == null ? (typeof b === 'number' ? 0 : typeof b === 'boolean' ? false : '') : a;
  const vb = b == null ? (typeof a === 'number' ? 0 : typeof a === 'boolean' ? false : '') : b;
  const rank = v => typeof v === 'number' ? 0 : typeof v === 'string' ? 1 : 2;
  const ra = rank(va), rb = rank(vb);
  if (ra !== rb) return ra < rb ? -1 : 1;
  if (ra === 0) return va < vb ? -1 : va > vb ? 1 : 0;
  if (ra === 1) {
    const la = va.toLowerCase(), lb = vb.toLowerCase();
    return la < lb ? -1 : la > lb ? 1 : 0;
  }
  return va === vb ? 0 : va ? 1 : -1;
}

/** Bounded linear-chunk Excel wildcard engine (*, ?, ~*, ~?, ~~). Zero regex backtracking. */
function parseWildcard(pattern) {
  const text = String(pattern);
  const chunks = [];
  let current = [];
  let hasStar = false;
  let hasQuestion = false;
  let hasWildcard = false;
  const flush = () => {
    const chunk = current;
    chunk.str = hasQuestion ? null : chunk.join('');
    chunks.push(chunk);
    current = [];
    hasQuestion = false;
  };
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (ch === '~' && i + 1 < text.length && '*?~'.includes(text[i + 1])) {
      current.push(text[++i].toLowerCase());
    } else if (ch === '*') {
      hasWildcard = true;
      if (!hasStar || current.length > 0) {
        hasStar = true;
        flush();
      }
    } else if (ch === '?') {
      hasWildcard = true;
      hasQuestion = true;
      current.push(null);
    } else {
      current.push(ch.toLowerCase());
    }
  }
  flush();
  return { hasWildcard, hasStar, chunks };
}

function matchChunkAt(chunk, text, offset) {
  if (offset < 0 || offset + chunk.length > text.length) return false;
  if (chunk.str !== null) return text.startsWith(chunk.str, offset);
  for (let i = 0; i < chunk.length; i++) {
    if (chunk[i] !== null && text[offset + i] !== chunk[i]) return false;
  }
  return true;
}

function findChunk(chunk, text, from, limit, budget) {
  const maxStart = limit - chunk.length;
  if (from > maxStart) return -1;
  if (chunk.length === 0) return from;
  if (chunk.str !== null) {
    const idx = text.indexOf(chunk.str, from);
    return idx >= 0 && idx <= maxStart ? idx : -1;
  }
  for (let pos = from; pos <= maxStart; pos++) {
    let matched = true;
    for (let i = 0; i < chunk.length; i++) {
      if (++budget.steps > MAX_WILDCARD_STEPS) throw new FormulaError('#NUM!', 'Wildcard search limit reached.');
      if (chunk[i] !== null && text[pos + i] !== chunk[i]) { matched = false; break; }
    }
    if (matched) return pos;
  }
  return -1;
}

function matchWildcardFull(parsed, textLower) {
  const budget = { steps: 0 };
  if (!parsed.hasStar) {
    const chunk = parsed.chunks[0];
    return textLower.length === chunk.length && matchChunkAt(chunk, textLower, 0);
  }
  const first = parsed.chunks[0];
  const last = parsed.chunks[parsed.chunks.length - 1];
  if (first.length + last.length > textLower.length) return false;
  if (!matchChunkAt(first, textLower, 0)) return false;
  const endLimit = textLower.length - last.length;
  if (!matchChunkAt(last, textLower, endLimit)) return false;
  let pos = first.length;
  for (let i = 1; i < parsed.chunks.length - 1; i++) {
    const chunk = parsed.chunks[i];
    const found = findChunk(chunk, textLower, pos, endLimit, budget);
    if (found < 0) return false;
    pos = found + chunk.length;
  }
  return true;
}

function searchWildcard(parsed, textLower, startIdx) {
  const budget = { steps: 0 };
  const first = parsed.chunks[0];
  const foundFirst = findChunk(first, textLower, startIdx, textLower.length, budget);
  if (foundFirst < 0) return -1;
  if (!parsed.hasStar) return foundFirst;
  let pos = foundFirst + first.length;
  for (let i = 1; i < parsed.chunks.length; i++) {
    const chunk = parsed.chunks[i];
    const found = findChunk(chunk, textLower, pos, textLower.length, budget);
    if (found < 0) return -1;
    pos = found + chunk.length;
  }
  return foundFirst;
}

function buildCriteriaMatcher(criteria) {
  if (criteria == null) return v => v == null || v === '' || v === 0;
  if (typeof criteria === 'number') return v => typeof v === 'number' && v === criteria;
  if (typeof criteria === 'boolean') return v => typeof v === 'boolean' && v === criteria;
  const raw = String(criteria);
  const opMatch = raw.match(/^(>=|<=|<>|>|<|=)([\s\S]*)$/);
  if (opMatch) {
    const op = opMatch[1], rhsRaw = opMatch[2];
    if (rhsRaw === '') {
      if (op === '=') return v => v == null || v === '';
      if (op === '<>') return v => v != null && v !== '';
    }
    const trimmed = rhsRaw.trim();
    let rhs;
    if (/^(?:TRUE|FALSE)$/i.test(trimmed)) rhs = trimmed.toUpperCase() === 'TRUE';
    else {
      const num = parseNumberLiteral(rhsRaw);
      rhs = num !== null ? num : rhsRaw;
    }
    if (op === '=' || op === '<>') {
      let equalFn;
      if (typeof rhs === 'number') equalFn = v => typeof v === 'number' && v === rhs;
      else if (typeof rhs === 'boolean') equalFn = v => typeof v === 'boolean' && v === rhs;
      else {
        const parsed = parseWildcard(rhs);
        equalFn = v => typeof v === 'string' && !isError(v) && matchWildcardFull(parsed, v.toLowerCase());
      }
      return op === '=' ? equalFn : v => !equalFn(v);
    }
    const testCmp = cmp => op === '<' ? cmp < 0 : op === '<=' ? cmp <= 0 : op === '>' ? cmp > 0 : cmp >= 0;
    if (typeof rhs === 'number') return v => typeof v === 'number' && testCmp(v < rhs ? -1 : v > rhs ? 1 : 0);
    if (typeof rhs === 'boolean') return v => typeof v === 'boolean' && testCmp(v === rhs ? 0 : v ? 1 : -1);
    const rhsLower = rhs.toLowerCase();
    return v => {
      if (typeof v !== 'string' || isError(v)) return false;
      const vl = v.toLowerCase();
      return testCmp(vl < rhsLower ? -1 : vl > rhsLower ? 1 : 0);
    };
  }
  if (raw === '') return v => v == null || v === '';
  const trimmed = raw.trim();
  if (/^(?:TRUE|FALSE)$/i.test(trimmed)) {
    const target = trimmed.toUpperCase() === 'TRUE';
    return v => typeof v === 'boolean' && v === target;
  }
  const num = parseNumberLiteral(raw);
  if (num !== null) {
    const lower = raw.toLowerCase();
    return v => (typeof v === 'number' && v === num) || (typeof v === 'string' && !isError(v) && v.toLowerCase() === lower);
  }
  const parsed = parseWildcard(raw);
  return v => typeof v === 'string' && !isError(v) && matchWildcardFull(parsed, v.toLowerCase());
}

function compareSameType(a, b) {
  if (typeof a !== typeof b) return null;
  if (typeof a === 'number') return a < b ? -1 : a > b ? 1 : 0;
  if (typeof a === 'boolean') return a === b ? 0 : a ? 1 : -1;
  if (typeof a === 'string') {
    if (isError(a) || isError(b)) return null;
    const la = a.toLowerCase(), lb = b.toLowerCase();
    return la < lb ? -1 : la > lb ? 1 : 0;
  }
  return null;
}

function findLookupIndex(items, lookup, mode) {
  // mode: 0 = exact (wildcards for strings), 1 = sorted ascending (<=), -1 = sorted descending (>=)
  if (mode === 0) {
    if (typeof lookup === 'string') {
      const parsed = parseWildcard(lookup);
      for (let i = 0; i < items.length; i++) {
        const v = items[i];
        if (typeof v === 'string' && !isError(v) && matchWildcardFull(parsed, v.toLowerCase())) return i;
      }
      return -1;
    }
    const target = lookup == null ? 0 : lookup;
    for (let i = 0; i < items.length; i++) {
      const v = items[i];
      if (typeof v === typeof target && v === target) return i;
    }
    return -1;
  }
  const target = lookup == null ? 0 : lookup;
  let best = -1;
  if (mode > 0) {
    for (let i = 0; i < items.length; i++) {
      const cmp = compareSameType(items[i], target);
      if (cmp === null) continue;
      if (cmp <= 0) best = i;
      else break;
    }
    return best;
  }
  for (let i = 0; i < items.length; i++) {
    const cmp = compareSameType(items[i], target);
    if (cmp === null) continue;
    if (cmp >= 0) best = i;
    else break;
  }
  return best;
}

function arithmetic(op, a, b) {
  if (op === '&') {
    const lhs = toText(a), rhs = toText(b);
    if (lhs.length + rhs.length > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
    return lhs + rhs;
  }
  if (['=','==','!=','<>','<','>','<=','>='].includes(op)) {
    const cmp = compareValues(a, b);
    return ({'=':()=>cmp === 0, '==':()=>cmp === 0, '!=':()=>cmp !== 0, '<>':()=>cmp !== 0,
      '<':()=>cmp < 0, '>':()=>cmp > 0, '<=':()=>cmp <= 0, '>=':()=>cmp >= 0})[op]();
  }
  const lhs = numeric(a); const rhs = numeric(b);
  if (op === '/' && rhs === 0) throw new FormulaError('#DIV/0!', 'Cannot divide by zero.');
  return finite(({'+':()=>lhs+rhs, '-':()=>lhs-rhs, '*':()=>lhs*rhs, '/':()=>lhs/rhs, '^':()=>lhs**rhs})[op]());
}

const AGGREGATE_FUNCTIONS = new Set(['SUM', 'COUNT', 'COUNTA', 'AVERAGE', 'MIN', 'MAX', 'AND', 'OR', 'CONCAT', 'CONCATENATE', 'MEDIAN', 'PRODUCT']);
const SCALAR_FUNCTIONS = new Set(['NOT', 'ABS', 'SQRT', 'POWER', 'MOD', 'ROUND', 'ROUNDUP', 'ROUNDDOWN', 'FLOOR', 'CEILING', 'INT', 'EXP', 'SIGN', 'LN', 'LOG10', 'LOG', 'LEN', 'LOWER', 'UPPER', 'TRIM', 'LEFT', 'RIGHT', 'MID', 'SUBSTITUTE', 'FIND', 'SEARCH', 'PROPER', 'REPT']);

function execute(tree, context) {
  let steps = 0;
  function resolveMatrixArg(argNode) {
    if (argNode.type === 'range') {
      if (argNode.end.sheet && argNode.start.sheet && argNode.end.sheet.toLowerCase() !== argNode.start.sheet.toLowerCase()) {
        throw new FormulaError('#REF!', 'A range must be within one sheet.');
      }
      const sheetName = argNode.start.sheet || argNode.end.sheet;
      if (context.resolveRangeMatrix) return context.resolveRangeMatrix(argNode.start.value, argNode.end.value, sheetName);
      if (context.resolveRange) {
        const flat = context.resolveRange(argNode.start.value, argNode.end.value, sheetName);
        return { rows: flat.length, cols: 1, matrix: flat.map(v => [v]) };
      }
      throw new FormulaError('#REF!', 'Cell ranges require a spreadsheet.');
    }
    if (argNode.type === 'reference') {
      if (!context.resolveReference) throw new FormulaError('#REF!', 'Cell references require a spreadsheet.');
      let val;
      try { val = context.resolveReference(argNode.value, argNode.sheet); }
      catch (error) {
        if (error instanceof FormulaError && error.code !== '#CYCLE!') val = error.code;
        else throw error;
      }
      return { rows: 1, cols: 1, matrix: [[val]] };
    }
    throw new FormulaError('#VALUE!', 'Expected a cell range.');
  }
  function run(node, depth = 0) {
    if (++steps > MAX_NODES || depth > MAX_DEPTH) throw new FormulaError('#NUM!', 'Expression evaluation limit reached.');
    const child = value => run(value, depth + 1);
    if (node.type === 'literal') return node.value;
    if (node.type === 'variable') {
      if (!context.resolveVariable) throw new FormulaError('#NAME?', `Unknown name: ${node.name}`);
      const resolved = context.resolveVariable(node.name);
      if (resolved === undefined) throw new FormulaError('#NAME?', `Unknown name: ${node.name}`);
      return checkError(resolved);
    }
    if (node.type === 'reference') {
      if (context.resolveReference) return checkError(context.resolveReference(node.value, node.sheet));
      if (!node.sheet && !node.value.includes('$') && context.resolveVariable) {
        const resolved = context.resolveVariable(node.value);
        if (resolved !== undefined) return checkError(resolved);
        throw new FormulaError('#NAME?', `Unknown name: ${node.value}`);
      }
      throw new FormulaError('#REF!', 'Cell references require a spreadsheet.');
    }
    if (node.type === 'range') {
      if (!context.resolveRange) throw new FormulaError('#REF!', 'Cell ranges require a spreadsheet.');
      if (node.end.sheet && node.start.sheet && node.end.sheet.toLowerCase() !== node.start.sheet.toLowerCase()) throw new FormulaError('#REF!', 'A range must be within one sheet.');
      return context.resolveRange(node.start.value, node.end.value, node.start.sheet || node.end.sheet);
    }
    if (node.type === 'percent') return finite(numeric(child(node.node)) / 100);
    if (node.type === 'unary') return finite(numeric(child(node.node)) * (node.op === '-' ? -1 : 1));
    if (node.type === 'binary') return arithmetic(node.op, child(node.left), child(node.right));
    if (node.type !== 'function') throw new FormulaError('#ERROR!');
    const name = node.name;
    const arity = (min, max = min) => { if (node.args.length < min || node.args.length > max) throw new FormulaError('#VALUE!', `${name} expects ${min === max ? min : `${min}–${max}`} arguments.`); };
    if (name === 'IF') {
      arity(2, 3);
      const cond = requireScalar(child(node.args[0]));
      const chosen = truthy(cond) ? child(node.args[1]) : (node.args[2] ? child(node.args[2]) : false);
      return requireScalar(chosen);
    }
    if (name === 'IFERROR') {
      arity(2);
      try { return requireScalar(child(node.args[0])); }
      catch (error) {
        if (!(error instanceof FormulaError)) throw error;
        return requireScalar(child(node.args[1]));
      }
    }
    if (name === 'IFNA') {
      arity(2);
      try { return requireScalar(child(node.args[0])); }
      catch (error) {
        if (!(error instanceof FormulaError) || error.code !== '#N/A') throw error;
        return requireScalar(child(node.args[1]));
      }
    }
    if (name === 'PI') { arity(0); return Math.PI; }

    if (name === 'COUNTIF') {
      arity(2);
      const range = resolveMatrixArg(node.args[0]);
      const criteria = requireScalar(child(node.args[1]));
      const matcher = buildCriteriaMatcher(criteria);
      let count = 0;
      for (let r = 0; r < range.rows; r++) {
        for (let c = 0; c < range.cols; c++) {
          if (matcher(range.matrix[r][c])) count++;
        }
      }
      return count;
    }

    if (name === 'SUMIF' || name === 'AVERAGEIF') {
      arity(2, 3);
      const critRange = resolveMatrixArg(node.args[0]);
      const criteria = requireScalar(child(node.args[1]));
      const valRange = node.args.length === 3 ? resolveMatrixArg(node.args[2]) : critRange;
      if (valRange.rows !== critRange.rows || valRange.cols !== critRange.cols) {
        throw new FormulaError('#VALUE!', `${name} ranges must have matching dimensions.`);
      }
      const matcher = buildCriteriaMatcher(criteria);
      let sum = 0, count = 0;
      for (let r = 0; r < critRange.rows; r++) {
        for (let c = 0; c < critRange.cols; c++) {
          if (!matcher(critRange.matrix[r][c])) continue;
          const v = checkError(valRange.matrix[r][c]);
          if (typeof v === 'number') { sum += v; count++; }
        }
      }
      if (name === 'AVERAGEIF') {
        if (count === 0) throw new FormulaError('#DIV/0!');
        return finite(sum / count);
      }
      return finite(sum);
    }

    if (name === 'MATCH') {
      arity(2, 3);
      const lookup = requireScalar(child(node.args[0]));
      const range = resolveMatrixArg(node.args[1]);
      if (range.rows > 1 && range.cols > 1) throw new FormulaError('#N/A', 'MATCH requires a one-dimensional range.');
      const matchType = node.args.length === 3 ? Math.trunc(numeric(requireScalar(child(node.args[2])))) : 1;
      const items = range.rows === 1 ? range.matrix[0] : range.matrix.map(r => r[0]);
      const mode = matchType === 0 ? 0 : matchType > 0 ? 1 : -1;
      const found = findLookupIndex(items, lookup, mode);
      if (found < 0) throw new FormulaError('#N/A');
      return found + 1;
    }

    if (name === 'INDEX') {
      arity(2, 3);
      const range = resolveMatrixArg(node.args[0]);
      const rowNum = Math.trunc(numeric(requireScalar(child(node.args[1]))));
      if (node.args.length === 2) {
        if (range.cols === 1) {
          if (rowNum < 1 || rowNum > range.rows) throw new FormulaError('#REF!');
          return checkError(range.matrix[rowNum - 1][0]);
        }
        if (range.rows === 1) {
          if (rowNum < 1 || rowNum > range.cols) throw new FormulaError('#REF!');
          return checkError(range.matrix[0][rowNum - 1]);
        }
        throw new FormulaError('#VALUE!', 'INDEX requires row and column numbers for a 2D range.');
      }
      const colNum = Math.trunc(numeric(requireScalar(child(node.args[2]))));
      if (rowNum < 1 || rowNum > range.rows || colNum < 1 || colNum > range.cols) throw new FormulaError('#REF!');
      return checkError(range.matrix[rowNum - 1][colNum - 1]);
    }

    if (name === 'VLOOKUP') {
      arity(3, 4);
      const lookup = requireScalar(child(node.args[0]));
      const table = resolveMatrixArg(node.args[1]);
      const colIndex = Math.trunc(numeric(requireScalar(child(node.args[2]))));
      const rangeLookup = node.args.length === 4 ? truthy(requireScalar(child(node.args[3]))) : true;
      if (colIndex < 1) throw new FormulaError('#VALUE!', 'VLOOKUP column index must be at least 1.');
      if (colIndex > table.cols) throw new FormulaError('#REF!', 'VLOOKUP column index exceeds table width.');
      const firstCol = table.matrix.map(r => r[0]);
      const rowIdx = findLookupIndex(firstCol, lookup, rangeLookup ? 1 : 0);
      if (rowIdx < 0) throw new FormulaError('#N/A');
      return checkError(table.matrix[rowIdx][colIndex - 1]);
    }

    if (name === 'TEXTJOIN') {
      arity(3, 255);
      const delimiter = toText(requireScalar(child(node.args[0])));
      const ignoreEmpty = truthy(requireScalar(child(node.args[1])));
      const rawItems = flatten(node.args.slice(2).map(child));
      rawItems.forEach(checkError);
      const parts = [];
      let total = 0;
      for (const item of rawItems) {
        const text = formatNumber(item);
        if (ignoreEmpty && text === '') continue;
        total += text.length + (parts.length ? delimiter.length : 0);
        if (total > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
        parts.push(text);
      }
      return parts.join(delimiter);
    }

    if (AGGREGATE_FUNCTIONS.has(name)) {
      const values = flatten(node.args.map(child));
      values.forEach(checkError);
      const numericValues = () => values.filter(value => typeof value === 'number');
      if (name === 'SUM') return finite(numericValues().reduce((sum, value) => sum + value, 0));
      if (name === 'COUNT') return numericValues().length;
      if (name === 'COUNTA') return values.filter(value => value !== '' && value != null).length;
      if (name === 'AVERAGE') { const nums = numericValues(); if (!nums.length) throw new FormulaError('#DIV/0!'); return finite(nums.reduce((sum, value) => sum + value, 0) / nums.length); }
      if (name === 'MIN' || name === 'MAX') { const nums = numericValues(); return nums.length ? finite(nums.reduce((best, value) => (name === 'MIN' ? Math.min : Math.max)(best, value))) : 0; }
      if (name === 'MEDIAN') {
        arity(1, 255);
        const nums = numericValues().sort((a, b) => a - b);
        if (!nums.length) throw new FormulaError('#NUM!');
        const mid = nums.length >> 1;
        return nums.length % 2 === 1 ? finite(nums[mid]) : finite((nums[mid - 1] + nums[mid]) / 2);
      }
      if (name === 'PRODUCT') {
        arity(1, 255);
        const nums = numericValues();
        if (!nums.length) return 0;
        let prod = 1;
        for (const value of nums) prod = finite(prod * value);
        return prod;
      }
      if (name === 'AND') { arity(1, 255); return values.every(truthy); }
      if (name === 'OR') { arity(1, 255); return values.some(truthy); }
      if (name === 'CONCAT' || name === 'CONCATENATE') {
        let total = 0;
        const parts = values.map(value => {
          const text = formatNumber(value);
          total += text.length;
          if (total > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
          return text;
        });
        return parts.join('');
      }
    }

    if (!SCALAR_FUNCTIONS.has(name)) throw new FormulaError('#NAME?', `Unsupported function: ${name}`);

    const args = node.args.map(arg => requireScalar(child(arg)));
    if (name === 'NOT') { arity(1); return !truthy(args[0]); }
    if (name === 'ABS') { arity(1); return Math.abs(numeric(args[0])); }
    if (name === 'SQRT') { arity(1); return finite(Math.sqrt(numeric(args[0]))); }
    if (name === 'POWER') { arity(2); return finite(numeric(args[0]) ** numeric(args[1])); }
    if (name === 'MOD') { arity(2); return decimalMod(numeric(args[0]), numeric(args[1])); }
    if (name === 'ROUND' || name === 'ROUNDUP' || name === 'ROUNDDOWN') {
      arity(1, 2);
      const value = numeric(args[0]);
      const digits = args.length > 1 ? Math.trunc(numeric(args[1])) : 0;
      return decimalRound(name, value, digits);
    }
    if (name === 'FLOOR' || name === 'CEILING') {
      arity(1, 2);
      const value = numeric(args[0]);
      const step = args.length > 1 ? Math.abs(numeric(args[1])) : 1;
      return decimalFloorCeil(name, value, step);
    }
    if (name === 'INT') { arity(1); return Math.floor(numeric(args[0])); }
    if (name === 'EXP') { arity(1); return finite(Math.exp(numeric(args[0]))); }
    if (name === 'SIGN') { arity(1); const x = numeric(args[0]); return x > 0 ? 1 : x < 0 ? -1 : 0; }
    if (name === 'LN') { arity(1); const x = numeric(args[0]); if (x <= 0) throw new FormulaError('#NUM!'); return finite(Math.log(x)); }
    if (name === 'LOG10') { arity(1); const x = numeric(args[0]); if (x <= 0) throw new FormulaError('#NUM!'); return finite(Math.log10(x)); }
    if (name === 'LOG') {
      arity(1, 2);
      const x = numeric(args[0]);
      const base = args.length > 1 ? numeric(args[1]) : 10;
      if (x <= 0 || base <= 0) throw new FormulaError('#NUM!');
      if (base === 1) throw new FormulaError('#DIV/0!');
      if (base === 10) return finite(Math.log10(x));
      if (base === 2) return finite(Math.log2(x));
      return finite(snap15(Math.log(x) / Math.log(base)));
    }
    if (name === 'LEN') { arity(1); return toText(args[0]).length; }
    if (name === 'LOWER') { arity(1); return toText(args[0]).toLowerCase(); }
    if (name === 'UPPER') { arity(1); return toText(args[0]).toUpperCase(); }
    if (name === 'TRIM') { arity(1); return toText(args[0]).trim().replace(/ +/g, ' '); }
    if (name === 'LEFT') {
      arity(1, 2);
      const text = toText(args[0]);
      const count = args.length > 1 ? Math.trunc(numeric(args[1])) : 1;
      if (count < 0) throw new FormulaError('#VALUE!');
      return text.slice(0, count);
    }
    if (name === 'RIGHT') {
      arity(1, 2);
      const text = toText(args[0]);
      const count = args.length > 1 ? Math.trunc(numeric(args[1])) : 1;
      if (count < 0) throw new FormulaError('#VALUE!');
      return count === 0 ? '' : text.slice(-count);
    }
    if (name === 'MID') {
      arity(3);
      const text = toText(args[0]);
      const start = Math.trunc(numeric(args[1]));
      const count = Math.trunc(numeric(args[2]));
      if (start < 1 || count < 0) throw new FormulaError('#VALUE!');
      return text.slice(start - 1, start - 1 + count);
    }
    if (name === 'SUBSTITUTE') {
      arity(3, 4);
      const text = toText(args[0]);
      const oldText = toText(args[1]);
      const newText = toText(args[2]);
      if (args.length === 4) {
        const instance = Math.trunc(numeric(args[3]));
        if (instance < 1) throw new FormulaError('#VALUE!');
        if (oldText === '') return text;
        let pos = -1, from = 0;
        for (let seen = 0; seen < instance; seen++) {
          pos = text.indexOf(oldText, from);
          if (pos < 0) return text;
          from = pos + oldText.length;
        }
        if (text.length - oldText.length + newText.length > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
        return text.slice(0, pos) + newText + text.slice(pos + oldText.length);
      }
      if (oldText === '') return text;
      let out = '', from = 0, totalLen = 0;
      while (true) {
        const pos = text.indexOf(oldText, from);
        if (pos < 0) {
          if (totalLen + text.length - from > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
          return out + text.slice(from);
        }
        totalLen += (pos - from) + newText.length;
        if (totalLen > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
        out += text.slice(from, pos) + newText;
        from = pos + oldText.length;
      }
    }
    if (name === 'FIND') {
      arity(2, 3);
      const needle = toText(args[0]);
      const haystack = toText(args[1]);
      const start = args.length === 3 ? Math.trunc(numeric(args[2])) : 1;
      if (start < 1 || start > haystack.length + 1) throw new FormulaError('#VALUE!');
      const idx = haystack.indexOf(needle, start - 1);
      if (idx < 0) throw new FormulaError('#VALUE!');
      return idx + 1;
    }
    if (name === 'SEARCH') {
      arity(2, 3);
      const needle = toText(args[0]);
      const haystack = toText(args[1]);
      const start = args.length === 3 ? Math.trunc(numeric(args[2])) : 1;
      if (start < 1 || start > haystack.length + 1) throw new FormulaError('#VALUE!');
      const idx = searchWildcard(parseWildcard(needle), haystack.toLowerCase(), start - 1);
      if (idx < 0) throw new FormulaError('#VALUE!');
      return idx + 1;
    }
    if (name === 'PROPER') {
      arity(1);
      return toText(args[0]).toLowerCase().replace(/(^|[^\p{L}])(\p{L})/gu, (_, sep, ch) => sep + ch.toUpperCase());
    }
    if (name === 'REPT') {
      arity(2);
      const text = toText(args[0]);
      const count = Math.trunc(numeric(args[1]));
      if (count < 0) throw new FormulaError('#VALUE!');
      if (count === 0 || text === '') return '';
      if (count > MAX_TEXT_LENGTH || text.length * count > MAX_TEXT_LENGTH) throw new FormulaError('#NUM!', 'The text result is too large.');
      return text.repeat(count);
    }
    throw new FormulaError('#NAME?', `Unsupported function: ${name}`);
  }
  return run(tree);
}

export function evaluateExpression(input, context = {}) {
  let source = String(input).trim().replace(/[×⋅]/g, '*').replace(/÷/g, '/').replace(/\u2212/g, '-');
  const isFormula = source.startsWith('=');
  if (isFormula) source = source.slice(1).trim();
  if (!source) throw new FormulaError('#VALUE!', 'Enter a number or expression.');
  if (source.length > MAX_EXPRESSION_LENGTH) throw new FormulaError('#NUM!', 'This expression is too large.');
  if (!isFormula) {
    const number = parseNumberLiteral(source);
    if (number !== null) return number;
  }
  return execute(parseCached(source), context);
}

export function formatNumber(value) {
  if (typeof value === 'boolean') return value ? 'TRUE' : 'FALSE';
  if (typeof value !== 'number') return String(value ?? '');
  if (!Number.isFinite(value)) return '#NUM!';
  if (Object.is(value, -0) || value === 0) return '0';
  if (Number.isSafeInteger(value)) return String(value);
  // Hide binary floating point noise, without pretending to provide decimal
  // accounting arithmetic. Storage always retains the formula/input string.
  return String(Number(value.toPrecision(15)));
}

const RESERVED_CALC_VARS = new Set(['true', 'false', 'pi', 'to', 'in']);
const UNSAFE_CALC_NAMES = new Set(['__proto__', 'prototype', 'constructor']);

const UNIT_TABLE = (() => {
  const map = new Map();
  const add = (category, canonical, factor, aliases = []) => {
    const entry = { category, canonical, factor };
    map.set(canonical, entry);
    for (const alias of aliases) map.set(alias, entry);
  };
  // Length (base: m)
  add('length', 'mm', 0.001, ['millimeter', 'millimeters', 'millimetre', 'millimetres']);
  add('length', 'cm', 0.01, ['centimeter', 'centimeters', 'centimetre', 'centimetres']);
  add('length', 'm', 1, ['meter', 'meters', 'metre', 'metres']);
  add('length', 'km', 1000, ['kilometer', 'kilometers', 'kilometre', 'kilometres']);
  add('length', 'in', 0.0254, ['inch', 'inches']);
  add('length', 'ft', 0.3048, ['foot', 'feet']);
  add('length', 'yd', 0.9144, ['yard', 'yards']);
  add('length', 'mi', 1609.344, ['mile', 'miles']);
  // Mass (base: g)
  add('mass', 'mg', 0.001, ['milligram', 'milligrams']);
  add('mass', 'g', 1, ['gram', 'grams']);
  add('mass', 'kg', 1000, ['kilogram', 'kilograms']);
  add('mass', 'oz', 28.349523125, ['ounce', 'ounces']);
  add('mass', 'lb', 453.59237, ['lbs', 'pound', 'pounds']);
  add('mass', 'ton', 907184.74, ['tons']);
  // Temperature (affine via Celsius)
  add('temperature', 'c', 1, ['°c', 'celsius', 'degc']);
  add('temperature', 'f', 1, ['°f', 'fahrenheit', 'degf']);
  add('temperature', 'k', 1, ['kelvin']);
  // Data (base: b; decimal SI 1000 for kb..tb, binary 1024 for kib..tib)
  add('data', 'b', 1, ['byte', 'bytes']);
  add('data', 'kb', 1e3);
  add('data', 'mb', 1e6);
  add('data', 'gb', 1e9);
  add('data', 'tb', 1e12);
  add('data', 'kib', 1024);
  add('data', 'mib', 1024 ** 2);
  add('data', 'gib', 1024 ** 3);
  add('data', 'tib', 1024 ** 4);
  // Time (base: s)
  add('time', 'ms', 0.001, ['millisecond', 'milliseconds']);
  add('time', 's', 1, ['sec', 'secs', 'second', 'seconds']);
  add('time', 'min', 60, ['mins', 'minute', 'minutes']);
  add('time', 'hr', 3600, ['hrs', 'h', 'hour', 'hours']);
  add('time', 'day', 86400, ['days', 'd']);
  // Area (base: sqm)
  add('area', 'sqm', 1, ['m2', 'm²']);
  add('area', 'sqft', 0.09290304, ['ft2', 'ft²']);
  add('area', 'acre', 4046.8564224, ['acres']);
  add('area', 'ha', 10000, ['hectare', 'hectares']);
  // Volume (base: ml, US liquid customary)
  add('volume', 'ml', 1, ['milliliter', 'milliliters', 'millilitre', 'millilitres']);
  add('volume', 'l', 1000, ['liter', 'liters', 'litre', 'litres']);
  add('volume', 'tsp', 4.92892159375, ['teaspoon', 'teaspoons']);
  add('volume', 'tbsp', 14.78676478125, ['tablespoon', 'tablespoons']);
  add('volume', 'floz', 29.5735295625);
  add('volume', 'cup', 236.5882365, ['cups']);
  add('volume', 'pt', 473.176473, ['pint', 'pints']);
  add('volume', 'qt', 946.352946, ['quart', 'quarts']);
  add('volume', 'gal', 3785.411784, ['gallon', 'gallons']);
  return map;
})();

const UNIT_CONVERSION_RE = /^([\s\S]+?)(?:\s+|(?<=[\d)])(?=[°A-Za-z]))(°?[A-Za-z][A-Za-z0-9²]*)\s+(?:to|in)\s+(°?[A-Za-z][A-Za-z0-9²]*)$/i;
const CALC_ASSIGN_RE = /^([A-Za-z_][A-Za-z0-9_]{0,31})\s*=(?!=)\s*([\s\S]*)$/;

function normalizeCalcVars(vars) {
  const map = new Map();
  if (!vars) return map;
  const entries = vars instanceof Map ? vars.entries() : Object.entries(vars);
  for (const [key, val] of entries) {
    if (typeof val === 'number' && Number.isFinite(val)) map.set(String(key).toLowerCase(), val);
  }
  return map;
}

function convertUnitValue(value, fromUnit, toUnit) {
  if (fromUnit.canonical === toUnit.canonical) return finite(snap15(value));
  if (fromUnit.category === 'temperature') {
    const celsius = fromUnit.canonical === 'c' ? value : fromUnit.canonical === 'f' ? (value - 32) * 5 / 9 : value - 273.15;
    const result = toUnit.canonical === 'c' ? celsius : toUnit.canonical === 'f' ? celsius * 9 / 5 + 32 : celsius + 273.15;
    return finite(snap15(result));
  }
  return finite(snap15((value * fromUnit.factor) / toUnit.factor));
}

export function evaluateCalculatorExpression(input, vars = null) {
  const raw = String(input ?? '').trim();
  const fail = (error, isEquation = false) => ({ valid: false, value: null, formatted: '', unit: null, assigned: null, isEquation, error });
  if (!raw) return fail('Enter a number or expression.', false);
  if (raw.length > MAX_EXPRESSION_LENGTH) return fail('This expression is too large.', true);
  const varMap = normalizeCalcVars(vars);
  const context = { resolveVariable: name => varMap.get(name.toLowerCase()) };

  const evalNumeric = expr => {
    const value = evaluateExpression(expr, context);
    if (typeof value !== 'number' || !Number.isFinite(value)) {
      throw new FormulaError('#VALUE!', 'The expression does not resolve to a number.');
    }
    return value;
  };

  const evalCore = expr => {
    const trimmed = String(expr ?? '').trim();
    const hadEquals = trimmed.startsWith('=');
    const body = hadEquals ? trimmed.slice(1).trim() : trimmed;
    if (!body) return fail('Enter a number or expression.', hadEquals);

    const conv = body.match(UNIT_CONVERSION_RE);
    if (conv) {
      const fromDef = UNIT_TABLE.get(conv[2].toLowerCase());
      const toDef = UNIT_TABLE.get(conv[3].toLowerCase());
      if (fromDef && toDef) {
        if (fromDef.category !== toDef.category) {
          return fail(`Cannot convert ${fromDef.canonical} to ${toDef.canonical}.`, true);
        }
        try {
          const baseVal = evalNumeric(conv[1].trim());
          const converted = convertUnitValue(baseVal, fromDef, toDef);
          return {
            valid: true,
            value: converted,
            formatted: `${formatNumber(converted)} ${toDef.canonical}`,
            unit: toDef.canonical,
            assigned: null,
            isEquation: true,
            error: null,
          };
        } catch (error) {
          return fail(error.message || 'Invalid expression.', true);
        }
      }
    }

    if (!hadEquals) {
      const literal = parseNumberLiteral(body);
      if (literal !== null) {
        return { valid: true, value: literal, formatted: formatNumber(literal), unit: null, assigned: null, isEquation: false, error: null };
      }
    }

    const isEquation = hadEquals || /[+*/^%=×÷]/.test(body) || /\d\s*-/.test(body) || /[A-Za-z_]+\s*\(/.test(body) || varMap.has(body.toLowerCase());
    try {
      const value = evalNumeric(trimmed);
      return { valid: true, value, formatted: formatNumber(value), unit: null, assigned: null, isEquation: true, error: null };
    } catch (error) {
      return fail(error.message || 'Invalid expression.', isEquation);
    }
  };

  const assignMatch = raw.match(CALC_ASSIGN_RE);
  if (assignMatch) {
    const rawName = assignMatch[1];
    const lowerName = rawName.toLowerCase();
    if (!RESERVED_CALC_VARS.has(lowerName)) {
      if (UNSAFE_CALC_NAMES.has(lowerName)) return fail(`Cannot use reserved name: ${rawName}.`, true);
      const rhs = assignMatch[2].trim();
      if (!rhs) return fail('Enter a value or expression after =.', true);
      const result = evalCore(rhs);
      if (!result.valid) return { ...result, isEquation: true };
      return { ...result, assigned: { name: lowerName, value: result.value }, isEquation: true };
    }
  }

  return evalCore(raw);
}

export function inspectNumericSelection(input, vars = null) {
  const text = String(input ?? '').trim();
  if (!text) return { valid: false, value: null, formatted: '', unit: null, isEquation: false, text, error: 'Select a number or equation.' };
  const literal = parseNumberLiteral(text);
  if (literal !== null) return { valid: true, value: literal, formatted: formatNumber(literal), unit: null, isEquation: false, text };
  const result = evaluateCalculatorExpression(text, vars);
  if (!result.valid) {
    return { valid: false, value: null, formatted: '', unit: null, isEquation: result.isEquation, text, error: result.error || 'Invalid expression.' };
  }
  return {
    valid: true,
    value: result.value,
    formatted: result.formatted,
    unit: result.unit,
    assigned: result.assigned,
    isEquation: result.isEquation,
    text,
  };
}
