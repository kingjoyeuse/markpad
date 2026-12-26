'use strict';

// All mutation queues live in the single desktop main process. Each document has
// its own durable record: closing one window can never replace another draft.
const fs = require('node:fs/promises');
const fsSync = require('node:fs');
const path = require('node:path');
const { randomUUID, createHash } = require('node:crypto');

const EXCERPT_SCAN_LIMIT = 4096;
const EXCERPT_MAX_CHARS = 140;
const INIT_CONCURRENCY = 16;

function hashText(text) {
  return createHash('sha256').update(text, 'utf8').digest('hex');
}

function decodeMarkdown(bytes) {
  if (bytes.includes(0)) {
    throw new Error('This file contains NUL bytes and may use UTF-16 or a binary format. Convert it to UTF-8 before opening it in Markpad.');
  }
  try {
    // ignoreBOM:true preserves a UTF-8 BOM as U+FEFF for exact source roundtrip.
    return new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bytes);
  } catch {
    throw new Error('This file is not valid UTF-8 text. Convert it to UTF-8 before opening it in Markpad; the original file has not been changed.');
  }
}

async function fingerprint(file) {
  try {
    const bytes = await fs.readFile(file);
    const stat = await fs.stat(file);
    return { hash: createHash('sha256').update(bytes).digest('hex'), size: bytes.length, mtimeMs: stat.mtimeMs };
  } catch (error) {
    if (error.code === 'ENOENT') return null;
    throw error;
  }
}

// A failed replacement never deletes/truncates the original. The temporary file
// is in the destination directory, so the rename stays on one filesystem.
async function atomicWrite(file, data) {
  const directory = path.dirname(file);
  const temporary = path.join(directory, `.${path.basename(file)}.markpad-${randomUUID()}.tmp`);
  let handle;
  try {
    let mode = 0o600;
    try { mode = (await fs.stat(file)).mode & 0o777; } catch (error) { if (error.code !== 'ENOENT') throw error; }
    handle = await fs.open(temporary, 'wx', mode);
    await handle.writeFile(data, 'utf8');
    await handle.sync();
    await handle.close();
    handle = null;
    // Windows antivirus/indexers may briefly hold a file. Retry only the atomic
    // rename; do not use the dangerous unlink-original/rename fallback.
    for (let attempt = 0; ; attempt++) {
      try { await fs.rename(temporary, file); break; }
      catch (error) {
        if (!['EPERM', 'EACCES', 'EBUSY'].includes(error.code) || attempt >= 3) throw error;
        await new Promise(resolve => setTimeout(resolve, 25 * (attempt + 1)));
      }
    }
    if (process.platform !== 'win32') {
      let directoryHandle;
      try {
        directoryHandle = await fs.open(directory, 'r');
        await directoryHandle.sync();
      } catch (error) {
        // Not every filesystem supports directory fsync. File data has already
        // been synced, and the atomic rename has already succeeded.
        if (!['EINVAL', 'ENOTSUP', 'EISDIR', 'EBADF'].includes(error.code)) throw error;
      } finally { await directoryHandle?.close(); }
    }
  } finally {
    await handle?.close().catch(() => {});
    await fs.unlink(temporary).catch(error => { if (error.code !== 'ENOENT') throw error; });
  }
}

function cleanExcerptText(raw) {
  const escaped = [];
  let text = raw.replace(/\0/g, '').replace(/\\([\\_*[\]`#>-])/g, (_, ch) => {
    const index = escaped.length;
    escaped.push(ch);
    return `\0${index}\0`;
  });
  text = text
    .replace(/\[([^\]]+)\]\([^)]*\)/g, '$1')
    .replace(/(^|[\s(])_+|_+(?=[\s).,!?:;]|$)/g, '$1 ')
    .replace(/[#*>`]+/g, ' ');
  if (escaped.length) {
    text = text.replace(/\0(\d+)\0/g, (_, index) => escaped[Number(index)]);
  }
  return text.replace(/\s+/g, ' ').trim().slice(0, EXCERPT_MAX_CHARS);
}

/**
 * Compute a clean <=140-char excerpt from ONLY the first 4 KB of markdown.
 * Strips Markpad workbook comments/sections and cleanly unescapes Markdown
 * escapes (\_, \*, \[, \], \`) so \_ never turns into "\ ".
 */
function computeExcerpt(markdown) {
  if (typeof markdown !== 'string' || !markdown) return '';
  const head = markdown.slice(0, EXCERPT_SCAN_LIMIT).replace(/^\uFEFF/, '');
  const withoutWorkbook = head
    .replace(/<!--\s*markpad:workbook:v[12]:start\s*-->[\s\S]*?(?:<!--\s*markpad:workbook:v[12]:end\s*-->|$)/gi, ' ')
    .replace(/<!--[\s\S]*?(?:-->|$)/g, ' ');
  const primary = cleanExcerptText(withoutWorkbook);
  if (primary) return primary;
  const commentsOnly = head.replace(/<!--[\s\S]*?(?:-->|$)/g, ' ');
  return cleanExcerptText(commentsOnly);
}

function canonicalPathKey(filePath) {
  if (typeof filePath !== 'string' || !filePath) return null;
  const normalized = path.normalize(filePath);
  return process.platform === 'win32' ? normalized.toLowerCase() : normalized;
}

function validEntry(value, expectedId) {
  return !!value && value.version === 1 && value.id === expectedId &&
    /^[a-f\d-]{36}$/i.test(value.id) && typeof value.markdown === 'string' &&
    typeof value.name === 'string' && typeof value.dirty === 'boolean' &&
    (value.path === null || typeof value.path === 'string') &&
    typeof value.updatedAt === 'string';
}

function metaFromEntry(entry) {
  const size = Buffer.byteLength(entry.markdown, 'utf8');
  return {
    version: 1,
    id: entry.id,
    name: entry.name,
    path: entry.path,
    dirty: entry.dirty,
    mode: entry.mode || 'formatted',
    createdAt: entry.createdAt || entry.updatedAt,
    updatedAt: entry.updatedAt,
    closed: Boolean(entry.closed),
    diskFingerprint: entry.diskFingerprint ? clone(entry.diskFingerprint) : null,
    excerpt: computeExcerpt(entry.markdown),
    size,
  };
}

function isUntouchedEmptyMeta(meta) {
  return Boolean(meta && meta.path === null && meta.dirty === false && meta.size === 0);
}

async function runBounded(items, concurrency, worker) {
  const results = new Array(items.length);
  if (!items.length) return results;
  let nextIndex = 0;
  const limit = Math.min(concurrency, items.length);
  const runners = Array.from({ length: limit }, async () => {
    while (nextIndex < items.length) {
      const current = nextIndex++;
      results[current] = await worker(items[current], current);
    }
  });
  await Promise.all(runners);
  return results;
}

const clone = value => structuredClone(value);

class RecoveryStore {
  constructor(directory) {
    this.directory = directory;
    this.entries = new Map();
    this.settings = { theme: 'system' };
    this.warnings = [];
    this.queue = Promise.resolve();
  }

  serial(operation) {
    const task = this.queue.then(operation);
    this.queue = task.catch(() => {});
    return task;
  }

  loadSettingsSync() {
    for (const suffix of ['', '.bak']) {
      try {
        const raw = fsSync.readFileSync(path.join(this.directory, 'settings.json' + suffix), 'utf8').replace(/^\uFEFF/, '');
        const settings = JSON.parse(raw);
        if (settings && ['system', 'light', 'dark'].includes(settings.theme)) {
          this.settings.theme = settings.theme;
        }
        return this.settings;
      } catch { /* First run, or try backup/default. */ }
    }
    return this.settings;
  }

  async _unlinkRecordFiles(id) {
    const file = path.join(this.directory, `${id}.json`);
    await fs.unlink(file + '.bak').catch(error => { if (error.code !== 'ENOENT') throw error; });
    await fs.unlink(file).catch(error => { if (error.code !== 'ENOENT') throw error; });
  }

  async _pruneDuplicateCleanPathsLocked(filePath, keepId) {
    const key = canonicalPathKey(filePath);
    if (!key) return;
    const staleIds = [];
    for (const [otherId, slot] of this.entries.entries()) {
      if (otherId === keepId) continue;
      if (!slot.meta.closed || slot.meta.dirty || !slot.meta.path) continue;
      if (canonicalPathKey(slot.meta.path) === key) staleIds.push(otherId);
    }
    for (const staleId of staleIds) {
      const slot = this.entries.get(staleId);
      if (slot?.persisted) {
        await this._unlinkRecordFiles(staleId).catch(() => {});
      }
      this.entries.delete(staleId);
    }
  }

  _readEvictedMarkdownSync(id, slot) {
    const file = path.join(this.directory, `${id}.json`);
    const suffixes = slot.sourceSuffix === '.bak' ? ['.bak', ''] : ['', '.bak'];
    let lastError;
    for (const suffix of suffixes) {
      try {
        const parsed = JSON.parse(fsSync.readFileSync(file + suffix, 'utf8'));
        if (validEntry(parsed, id)) return parsed.markdown;
      } catch (error) {
        lastError = error;
      }
    }
    throw lastError || new Error(`Could not load recovery record (${id})`);
  }

  async _readEvictedMarkdown(id, slot) {
    const file = path.join(this.directory, `${id}.json`);
    const suffixes = slot.sourceSuffix === '.bak' ? ['.bak', ''] : ['', '.bak'];
    let lastError;
    for (const suffix of suffixes) {
      try {
        const parsed = JSON.parse(await fs.readFile(file + suffix, 'utf8'));
        if (validEntry(parsed, id)) return parsed.markdown;
      } catch (error) {
        lastError = error;
      }
    }
    throw lastError || new Error(`Could not load recovery record (${id})`);
  }

  async init() {
    await fs.mkdir(this.directory, { recursive: true, mode: 0o700 });
    const names = await fs.readdir(this.directory);
    const ids = [...new Set(names.map(name => /^([a-f\d-]{36})\.json(?:\.bak)?$/i.exec(name)?.[1]).filter(Boolean))];

    const [loadedRecords] = await Promise.all([
      runBounded(ids, INIT_CONCURRENCY, async id => {
        const file = path.join(this.directory, `${id}.json`);
        for (const suffix of ['', '.bak']) {
          try {
            const value = JSON.parse(await fs.readFile(file + suffix, 'utf8'));
            if (!validEntry(value, id)) throw new Error('Invalid document record');
            const recoveredFromBackup = suffix === '.bak';
            const meta = metaFromEntry(value);
            // Evict closed record bodies immediately so historical multi-MB files stay off heap.
            const markdown = meta.closed ? null : value.markdown;
            return {
              id,
              ok: true,
              recoveredFromBackup,
              slot: { meta, markdown, persisted: true, sourceSuffix: suffix },
              warning: recoveredFromBackup
                ? `Recovered a backup for “${value.name}”. Its most recent checkpoint was damaged.`
                : null,
            };
          } catch (error) {
            if (error.code === 'ENOENT') continue;
          }
        }
        return {
          id,
          ok: false,
          warning: `Could not read a recovery record (${id}). Its damaged files have been preserved on disk for manual recovery.`,
        };
      }),
      (async () => {
        for (const suffix of ['', '.bak']) {
          try {
            const raw = (await fs.readFile(path.join(this.directory, 'settings.json' + suffix), 'utf8')).replace(/^\uFEFF/, '');
            const settings = JSON.parse(raw);
            if (settings && ['system', 'light', 'dark'].includes(settings.theme)) {
              this.settings.theme = settings.theme;
            }
            break;
          } catch { /* First run, or use the backup/default. */ }
        }
      })(),
    ]);

    const emptyOrphanIds = [];
    const cleanClosedByPath = new Map();

    for (const item of loadedRecords) {
      if (!item) continue;
      if (item.warning) this.warnings.push(item.warning);
      if (!item.ok) continue;

      const { id, slot, recoveredFromBackup } = item;
      // Prune orphaned untouched empty closed records on init (never touching
      // non-empty, dirty, path-bound, unclosed, or backup-recovered records).
      if (!recoveredFromBackup && slot.meta.closed && isUntouchedEmptyMeta(slot.meta)) {
        emptyOrphanIds.push(id);
        continue;
      }

      if (!this.entries.has(id)) {
        this.entries.set(id, slot);
      }

      if (!recoveredFromBackup && slot.meta.closed && !slot.meta.dirty && slot.meta.path) {
        const key = canonicalPathKey(slot.meta.path);
        if (key) {
          let group = cleanClosedByPath.get(key);
          if (!group) {
            group = [];
            cleanClosedByPath.set(key, group);
          }
          group.push(item);
        }
      }
    }

    // Deduplicate superseded closed clean records sharing the same canonical path.
    const duplicateCleanIds = [];
    for (const group of cleanClosedByPath.values()) {
      if (group.length <= 1) continue;
      group.sort((a, b) => b.slot.meta.updatedAt.localeCompare(a.slot.meta.updatedAt) || a.id.localeCompare(b.id));
      for (let i = 1; i < group.length; i++) {
        duplicateCleanIds.push(group[i].id);
        this.entries.delete(group[i].id);
      }
    }

    const toPrune = [...emptyOrphanIds, ...duplicateCleanIds];
    if (toPrune.length) {
      await runBounded(toPrune, INIT_CONCURRENCY, id => this._unlinkRecordFiles(id).catch(() => {}));
    }

    return this;
  }

  getMetadata(id) {
    const slot = this.entries.get(id);
    return slot ? clone(slot.meta) : null;
  }

  get(id) {
    const slot = this.entries.get(id);
    if (!slot) return null;
    const markdown = slot.markdown !== null ? slot.markdown : this._readEvictedMarkdownSync(id, slot);
    return clone({ ...slot.meta, markdown });
  }

  /**
   * Synchronously allocate an in-memory record without blocking on disk fsync.
   * Used on startup for untouched blank windows (persisted on first real edit)
   * or clean CLI opens (persisted in background once init completes).
   */
  createDeferred(initial = {}) {
    const now = new Date().toISOString();
    const entry = {
      version: 1, id: randomUUID(), name: 'Untitled', path: null,
      markdown: '', dirty: false, mode: 'formatted', createdAt: now,
      updatedAt: now, closed: false, diskFingerprint: null,
      ...initial,
    };
    entry.version = 1;
    entry.id = randomUUID();
    if (!validEntry(entry, entry.id)) throw new Error('Invalid document state');
    const meta = metaFromEntry(entry);
    this.entries.set(entry.id, {
      meta,
      markdown: entry.markdown,
      persisted: false,
      sourceSuffix: '',
    });
    return clone({ ...meta, markdown: entry.markdown });
  }

  async persist(id) {
    return this.serial(async () => {
      const slot = this.entries.get(id);
      if (!slot || slot.persisted) return slot ? this.get(id) : null;
      const entry = { ...slot.meta, markdown: slot.markdown ?? '' };
      await atomicWrite(path.join(this.directory, `${id}.json`), JSON.stringify(entry));
      slot.persisted = true;
      slot.sourceSuffix = '';
      if (slot.meta.path && !slot.meta.dirty) {
        await this._pruneDuplicateCleanPathsLocked(slot.meta.path, id);
      }
      if (slot.meta.closed) slot.markdown = null;
      return clone(entry);
    });
  }

  async create(initial = {}) {
    return this.serial(async () => {
      const now = new Date().toISOString();
      const entry = {
        version: 1, id: randomUUID(), name: 'Untitled', path: null,
        markdown: '', dirty: false, mode: 'formatted', createdAt: now,
        updatedAt: now, closed: false, diskFingerprint: null,
        ...initial,
      };
      // IDs are generated here; incoming filenames or content cannot choose paths.
      entry.version = 1;
      entry.id = randomUUID();
      if (!validEntry(entry, entry.id)) throw new Error('Invalid document state');
      const meta = metaFromEntry(entry);
      const stored = { ...meta, markdown: entry.markdown };
      await atomicWrite(path.join(this.directory, `${entry.id}.json`), JSON.stringify(stored));
      this.entries.set(entry.id, {
        meta,
        markdown: meta.closed ? null : entry.markdown,
        persisted: true,
        sourceSuffix: '',
      });
      if (meta.path && !meta.dirty) {
        await this._pruneDuplicateCleanPathsLocked(meta.path, entry.id);
      }
      return clone(stored);
    });
  }

  async update(id, patch) {
    return this.serial(async () => {
      const slot = this.entries.get(id);
      if (!slot) throw new Error('Document recovery record no longer exists');
      const previousMarkdown = slot.markdown !== null ? slot.markdown : await this._readEvictedMarkdown(id, slot);
      const previous = { ...slot.meta, markdown: previousMarkdown };
      const changes = typeof patch === 'function' ? patch(clone(previous)) : patch;
      const entry = { ...previous, ...changes, version: 1, id, updatedAt: new Date().toISOString() };
      if (!validEntry(entry, id)) throw new Error('Invalid document state');
      const meta = metaFromEntry(entry);
      const stored = { ...meta, markdown: entry.markdown };
      const file = path.join(this.directory, `${id}.json`);
      // Backup the last validated in-memory record, not potentially damaged bytes.
      if (slot.persisted) {
        await atomicWrite(file + '.bak', JSON.stringify(previous));
      }
      await atomicWrite(file, JSON.stringify(stored));
      slot.meta = meta;
      slot.persisted = true;
      slot.sourceSuffix = '';
      slot.markdown = meta.closed ? null : entry.markdown;
      if (meta.path && !meta.dirty) {
        await this._pruneDuplicateCleanPathsLocked(meta.path, id);
      }
      return clone(stored);
    });
  }

  async close(id) {
    return this.serial(async () => {
      const slot = this.entries.get(id);
      if (!slot) throw new Error('Document recovery record no longer exists');
      // Auto-forget untouched empty records (markdown === '' && !path && !dirty) on clean close.
      if (isUntouchedEmptyMeta(slot.meta)) {
        const snapshot = { ...clone(slot.meta), markdown: '', closed: true, forgotten: true };
        if (slot.persisted) {
          await this._unlinkRecordFiles(id);
        }
        this.entries.delete(id);
        return snapshot;
      }
      const previousMarkdown = slot.markdown !== null ? slot.markdown : await this._readEvictedMarkdown(id, slot);
      const previous = { ...slot.meta, markdown: previousMarkdown };
      const entry = { ...previous, version: 1, id, closed: true, updatedAt: new Date().toISOString() };
      if (!validEntry(entry, id)) throw new Error('Invalid document state');
      const meta = metaFromEntry(entry);
      const stored = { ...meta, markdown: entry.markdown };
      const file = path.join(this.directory, `${id}.json`);
      if (slot.persisted) {
        await atomicWrite(file + '.bak', JSON.stringify(previous));
      }
      await atomicWrite(file, JSON.stringify(stored));
      slot.meta = meta;
      slot.persisted = true;
      slot.sourceSuffix = '';
      // Evict closed body from RAM; get(id) lazy-loads from disk if reopened.
      slot.markdown = null;
      if (meta.path && !meta.dirty) {
        await this._pruneDuplicateCleanPathsLocked(meta.path, id);
      }
      return clone(stored);
    });
  }

  list() {
    const slots = [...this.entries.values()].sort((a, b) => b.meta.updatedAt.localeCompare(a.meta.updatedAt));
    const seenFiles = new Set();
    const recents = [];
    for (const { meta } of slots) {
      if (isUntouchedEmptyMeta(meta)) continue;
      const key = canonicalPathKey(meta.path);
      if (meta.path && !meta.dirty) {
        if (seenFiles.has(key)) continue;
        seenFiles.add(key);
      }
      recents.push({
        id: meta.id,
        name: meta.name,
        path: meta.path,
        updatedAt: meta.updatedAt,
        dirty: meta.dirty,
        closed: meta.closed,
        kind: meta.dirty || !meta.path ? 'draft' : 'file',
        excerpt: meta.excerpt,
        size: meta.size,
      });
    }
    return recents;
  }

  crashedDrafts(openIds = new Set()) {
    const active = openIds instanceof Set ? openIds : new Set(openIds || []);
    return [...this.entries.values()]
      .filter(({ meta }) => meta.closed === false && meta.dirty === true && !active.has(meta.id))
      .sort((a, b) => b.meta.updatedAt.localeCompare(a.meta.updatedAt))
      .map(({ meta }) => ({
        id: meta.id,
        title: meta.name || 'Untitled',
        updatedAt: meta.updatedAt,
        excerpt: meta.excerpt,
      }));
  }

  async forget(id) {
    return this.serial(async () => {
      const slot = this.entries.get(id);
      if (!slot) return;
      if (slot.persisted) {
        await this._unlinkRecordFiles(id);
      }
      this.entries.delete(id);
    });
  }

  async setTheme(theme) {
    if (!['system', 'light', 'dark'].includes(theme)) throw new Error('Unknown theme');
    return this.serial(async () => {
      const settings = { ...this.settings, theme };
      const file = path.join(this.directory, 'settings.json');
      await atomicWrite(file + '.bak', JSON.stringify(this.settings));
      await atomicWrite(file, JSON.stringify(settings));
      this.settings = settings;
      return clone(settings);
    });
  }

  async flush() { await this.queue; }
}

module.exports = {
  RecoveryStore,
  atomicWrite,
  fingerprint,
  hashText,
  decodeMarkdown,
  computeExcerpt,
  canonicalPathKey,
};
