import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import fsSync from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { randomUUID } from 'node:crypto';
import { performance } from 'node:perf_hooks';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const {
  isReusableBlankDocument,
  canReuseBlankWindow,
  isAllowedRequestUrl,
  isCreatableTextPath,
  fileArguments,
} = require('../desktop/open-target.cjs');
const { configurePortableProfile } = require('../desktop/runtime-profile.cjs');
const { RecoveryStore, computeExcerpt } = require('../desktop/recovery.cjs');

async function temporaryDir(t, prefix = 'markpad-p2-desktop-') {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), prefix));
  t.after(() => fs.rm(dir, { recursive: true, force: true }));
  return dir;
}

// ---------------------------------------------------------------------------
// P0-1: Security — block UNC file:// SMB/NTLMv2 leaks & out-of-bundle file: reads
// ---------------------------------------------------------------------------

test('P0-1: isAllowedRequestUrl blocks remote, UNC, out-of-bundle, and traversal URLs and allows only local bundle files', async t => {
  const root = await temporaryDir(t, 'markpad-url-guard-');
  const appDir = path.join(root, 'app');
  const assetsDir = path.join(root, 'assets');
  const outsideDir = path.join(root, 'outside');
  const evilPrefixDir = path.join(root, 'app-evil');
  await fs.mkdir(appDir, { recursive: true });
  await fs.mkdir(assetsDir, { recursive: true });
  await fs.mkdir(outsideDir, { recursive: true });
  await fs.mkdir(evilPrefixDir, { recursive: true });

  const indexHtml = path.join(appDir, 'index.html');
  const iconPng = path.join(assetsDir, 'markpad.png');
  const outsideFile = path.join(outsideDir, 'secret.txt');
  const prefixFile = path.join(evilPrefixDir, 'index.html');
  await fs.writeFile(indexHtml, '<!doctype html>');
  await fs.writeFile(iconPng, 'png');
  await fs.writeFile(outsideFile, 'secret');
  await fs.writeFile(prefixFile, 'evil');

  const bundleRoots = [appDir, assetsDir];

  // Allowed: files strictly inside app/ and assets/
  assert.equal(isAllowedRequestUrl(pathToFileURL(indexHtml).href, bundleRoots), true);
  assert.equal(isAllowedRequestUrl(pathToFileURL(indexHtml).href + '?v=1#top', bundleRoots), true);
  assert.equal(isAllowedRequestUrl(pathToFileURL(iconPng).href, bundleRoots), true);
  assert.equal(isAllowedRequestUrl('data:image/png;base64,iVBORw0KGgo=', bundleRoots), true);
  assert.equal(isAllowedRequestUrl('blob:file:///1234-5678', bundleRoots), true);
  assert.equal(isAllowedRequestUrl('blob:null/1234-5678', bundleRoots), true);

  // Blocked: UNC / remote-host file:// URLs (SMB/NTLMv2 leak vectors)
  for (const blocked of [
    'file://127.0.0.1/share/pixel.png',
    'file://[::1]/share/pixel.png',
    'file://attacker/x.png',
    'file://attacker.example/share/pixel.png',
    'file://localhost/C:/Windows/win.ini',
    'file:////127.0.0.1/share/pixel.png',
    'file:///%5c%5c127.0.0.1/share/pixel.png',
    'file:///C:/Windows/win.ini',
    pathToFileURL(outsideFile).href,
    pathToFileURL(prefixFile).href,
    pathToFileURL(appDir).href,
    pathToFileURL(appDir).href + '/../outside/secret.txt',
    pathToFileURL(appDir).href + '/..%2foutside/secret.txt',
    'https://example.com',
    'http://127.0.0.1:8080/pixel.png',
    'ws://127.0.0.1:9222/devtools',
    'wss://attacker.example/ws',
    'ftp://ftp.example.com/file.txt',
    'blob:https://attacker.example/1234',
    'javascript:alert(1)',
    'devtools://devtools/bundled/inspector.html',
    'not-a-url',
    '',
  ]) {
    assert.equal(isAllowedRequestUrl(blocked, bundleRoots), false, `Expected blocked: ${blocked}`);
  }

  // DevTools only permitted when explicitly enabled (unpackaged dev mode), and strictly devtools://devtools
  assert.equal(isAllowedRequestUrl('devtools://devtools/bundled/inspector.html', bundleRoots, { allowDevTools: true }), true);
  assert.equal(isAllowedRequestUrl('devtools://attacker.example/inspector.html', bundleRoots, { allowDevTools: true }), false);

  // Symlink / directory junction escape out of app/ must be rejected
  const escapeLink = path.join(appDir, 'escape-dir');
  let linked = false;
  try {
    await fs.symlink(outsideDir, escapeLink, process.platform === 'win32' ? 'junction' : 'dir');
    linked = true;
  } catch {
    // Some restricted environments disallow symlinks; skip only the link check if creation fails.
  }
  if (linked) {
    assert.equal(isAllowedRequestUrl(pathToFileURL(path.join(escapeLink, 'secret.txt')).href, bundleRoots), false);
    assert.equal(isAllowedRequestUrl(pathToFileURL(path.join(escapeLink, 'nonexistent.txt')).href, bundleRoots), false);
  }

  // Verify main.cjs wires isAllowedRequestUrl into onBeforeRequest
  const mainSource = await fs.readFile(new URL('../desktop/main.cjs', import.meta.url), 'utf8');
  assert.match(mainSource, /webRequest\.onBeforeRequest\([\s\S]*?isAllowedRequestUrl\(details\.url,\s*BUNDLE_ROOTS/);
});

// ---------------------------------------------------------------------------
// P1-9: UTF-8 BOM in markpad-portable.json
// ---------------------------------------------------------------------------

test('P1-9: configurePortableProfile handles UTF-8 BOM in markpad-portable.json', async t => {
  const dir = await temporaryDir(t, 'markpad-bom-portable-');
  const bomJson = '\uFEFF' + JSON.stringify({ format: 1, productId: 'com.markpad.editor' }) + '\r\n';
  await fs.writeFile(path.join(dir, 'markpad-portable.json'), Buffer.from(bomJson, 'utf8'));
  const paths = {};
  const fakeApp = { isPackaged: true, setPath(name, value) { paths[name] = value; } };
  const profile = configurePortableProfile(fakeApp, path.join(dir, 'Markpad.exe'));
  assert.equal(profile, path.join(dir, 'data'));
  assert.equal(paths.userData, path.join(dir, 'data'));
  assert.equal(paths.sessionData, path.join(dir, 'data'));
  assert.ok(fsSync.statSync(paths.crashDumps).isDirectory());

  // Invalid JSON payload with BOM still rejects cleanly
  await fs.writeFile(path.join(dir, 'markpad-portable.json'), Buffer.from('\uFEFFnull', 'utf8'));
  assert.throws(() => configurePortableProfile(fakeApp, path.join(dir, 'Markpad.exe')), /invalid/);
});

// ---------------------------------------------------------------------------
// P1-10: openPath blank-window reuse guard
// ---------------------------------------------------------------------------

test('P1-10: canReuseBlankWindow refuses reuse when checkpointRequested > 0, dirty, loadingFile, or destroyed', async () => {
  const blankEntry = { name: 'Untitled', path: null, markdown: '', dirty: false };
  const makeRecord = (overrides = {}) => ({
    window: { isDestroyed: () => false },
    closePending: false,
    switching: false,
    loadingFile: false,
    checkpointRequested: 0,
    ...overrides,
  });

  assert.equal(canReuseBlankWindow(makeRecord(), blankEntry), true);
  assert.equal(canReuseBlankWindow(makeRecord({ checkpointRequested: 1 }), blankEntry), false);
  assert.equal(canReuseBlankWindow(makeRecord({ loadingFile: true }), blankEntry), false);
  assert.equal(canReuseBlankWindow(makeRecord({ loadingFile: true }), blankEntry, { ignoreLoadingLock: true }), true);
  assert.equal(canReuseBlankWindow(makeRecord({ closePending: true }), blankEntry), false);
  assert.equal(canReuseBlankWindow(makeRecord({ switching: true }), blankEntry), false);
  assert.equal(canReuseBlankWindow(makeRecord({ window: { isDestroyed: () => true } }), blankEntry), false);
  assert.equal(canReuseBlankWindow(makeRecord(), { ...blankEntry, dirty: true }), false);
  assert.equal(canReuseBlankWindow(makeRecord(), { ...blankEntry, path: 'C:\\notes\\a.md' }), false);
  assert.equal(canReuseBlankWindow(makeRecord(), { ...blankEntry, markdown: 'a' }), false);

  // Simulate in-flight read race: record starts reusable, lock is taken, then user triggers checkpoint before read completes
  const liveRecord = makeRecord();
  assert.equal(canReuseBlankWindow(liveRecord, blankEntry), true);
  liveRecord.loadingFile = true;
  // Concurrent second openPath sees lock and refuses reuse
  assert.equal(canReuseBlankWindow(liveRecord, blankEntry), false);
  // User starts typing while file I/O is in flight
  liveRecord.checkpointRequested = 1;
  // Post-read re-verification with ignoreLoadingLock must now refuse reuse
  assert.equal(canReuseBlankWindow(liveRecord, blankEntry, { ignoreLoadingLock: true }), false);

  // Verify desktop/main.cjs re-verifies reusableBlank after readMarkdownFile
  const mainSource = await fs.readFile(new URL('../desktop/main.cjs', import.meta.url), 'utf8');
  assert.match(mainSource, /readMarkdownFile\(file[\s\S]*?reusableBlank\(reusableRecord,\s*\{\s*ignoreLoadingLock:\s*true\s*\}\)/);
});

// ---------------------------------------------------------------------------
// P1-14 & P2-4: RecoveryStore excerpt, perf, lazy load, dedup, hygiene, warnings, crashedDrafts
// ---------------------------------------------------------------------------

test('P1-14: computeExcerpt unescapes Markdown cleanly, strips workbook comments, and scans only first 4 KB', () => {
  const escaped = '# Title\n\ntest\\_marker\\_123 with \\*star\\*, \\[brackets\\], and \\`code\\`.\n';
  const ex = computeExcerpt(escaped);
  assert.equal(ex, 'Title test_marker_123 with *star*, [brackets], and `code`.');
  assert.doesNotMatch(ex, /\\ /);

  // Workbook comment & huge payload stripped cleanly
  const withWorkbook = '\uFEFF# Budget Note\n\nSummary line.\n\n<!-- markpad:workbook:v2:start -->\n<!-- markpad:workbook:v2:data ' +
    'A'.repeat(10000) + ' -->\n## Data\n| A |\n| --- |\n| 1 |\n<!-- markpad:workbook:v2:end -->\n';
  assert.equal(computeExcerpt(withWorkbook), 'Budget Note Summary line.');

  // Multi-MB string bounded cleanly to 140 chars and fast
  const huge = '# Fast Excerpt\n\n' + 'word '.repeat(500_000);
  const t0 = performance.now();
  const hugeExcerpt = computeExcerpt(huge);
  const elapsed = performance.now() - t0;
  assert.ok(hugeExcerpt.length <= 140);
  assert.ok(hugeExcerpt.startsWith('Fast Excerpt word'));
  assert.ok(elapsed < 25, `Expected < 25 ms, got ${elapsed.toFixed(2)} ms`);
});

test('P1-14: 50-entry multi-MB parallel init, <50ms list(), and lazy-loaded evicted bodies in get(id)', async t => {
  const dir = await temporaryDir(t, 'markpad-recovery-50-');
  const bodyChunk = '# Multi-MB Document\n\ntest\\_marker\\_perf ' + 'Lorem ipsum dolor sit amet. '.repeat(20_000);
  assert.ok(bodyChunk.length > 500_000, 'Each fixture record should exceed 500 KB');

  const ids = [];
  await Promise.all(Array.from({ length: 50 }, async (_, idx) => {
    const id = randomUUID();
    ids.push(id);
    const ts = new Date(Date.UTC(2026, 0, 1, 0, 0, idx)).toISOString();
    const record = {
      version: 1,
      id,
      name: `doc-${idx}.md`,
      path: path.join(dir, `source-${idx}.md`),
      markdown: `Doc ${idx} ` + bodyChunk,
      dirty: false,
      mode: 'formatted',
      createdAt: ts,
      updatedAt: ts,
      closed: true,
      diskFingerprint: null,
    };
    await fs.writeFile(path.join(dir, `${id}.json`), JSON.stringify(record), 'utf8');
  }));

  const store = await new RecoveryStore(dir).init();
  assert.equal(store.entries.size, 50);

  // Evicted closed bodies must NOT remain resident in memory
  for (const id of ids) {
    assert.equal(store.entries.get(id).markdown, null, 'Closed clean body should be evicted from memory');
    assert.ok(store.entries.get(id).meta.size > 500_000);
    assert.ok(store.entries.get(id).meta.excerpt.includes('test_marker_perf'));
    assert.doesNotMatch(store.entries.get(id).meta.excerpt, /\\ /);
  }

  // list() must execute with zero regexes / disk I/O in well under 50 ms
  const listStart = performance.now();
  const recents = store.list();
  const listMs = performance.now() - listStart;
  assert.equal(recents.length, 50);
  assert.ok(listMs < 50, `Expected list() < 50 ms, took ${listMs.toFixed(2)} ms`);
  assert.ok(recents[0].excerpt.includes('test_marker_perf'));
  assert.equal(typeof recents[0].size, 'number');

  // get(id) lazily loads the full multi-MB markdown synchronously without re-pinning it in RAM
  const sampleId = ids[17];
  const full = store.get(sampleId);
  assert.ok(full.markdown.startsWith('Doc 17 # Multi-MB Document'));
  assert.equal(full.markdown.length, (`Doc 17 ` + bodyChunk).length);
  assert.equal(store.entries.get(sampleId).markdown, null, 'get(id) should not re-pin evicted body in memory');

  // update(id) on an evicted entry loads full markdown, backs up previous, and updates cleanly
  await store.update(sampleId, prev => ({ markdown: prev.markdown + '\nAppended!', dirty: true, closed: false }));
  assert.ok(store.get(sampleId).markdown.endsWith('\nAppended!'));
  assert.equal(store.entries.get(sampleId).markdown !== null, true, 'Reopened active entry stays in memory');

  // Evicted closed record recovered from .bak still lazy-loads from .bak and heals on update
  const backupId = ids[3];
  await fs.copyFile(path.join(dir, `${backupId}.json`), path.join(dir, `${backupId}.json.bak`));
  await fs.writeFile(path.join(dir, `${backupId}.json`), '{corrupt-primary');
  const recoveredStore = await new RecoveryStore(dir).init();
  assert.equal(recoveredStore.entries.get(backupId).markdown, null);
  assert.ok(recoveredStore.get(backupId).markdown.startsWith('Doc 3 # Multi-MB Document'));
  await recoveredStore.update(backupId, { markdown: 'Healed body', closed: false, dirty: true });
  assert.equal(recoveredStore.get(backupId).markdown, 'Healed body');
});

test('P2-4: untouched empty drafts auto-forget on close and prune on init without touching non-empty/dirty/path records', async t => {
  const dir = await temporaryDir(t, 'markpad-empty-hygiene-');
  const store = await new RecoveryStore(dir).init();

  // 1. Persisted untouched empty record auto-forgets on clean close
  const emptyPersisted = await store.create();
  assert.equal(fsSync.existsSync(path.join(dir, `${emptyPersisted.id}.json`)), true);
  await store.close(emptyPersisted.id);
  assert.equal(store.get(emptyPersisted.id), null);
  assert.equal(fsSync.existsSync(path.join(dir, `${emptyPersisted.id}.json`)), false);

  // 2. Deferred untouched blank record never even hits disk when closed untouched
  const emptyDeferred = store.createDeferred();
  assert.equal(fsSync.existsSync(path.join(dir, `${emptyDeferred.id}.json`)), false);
  await store.close(emptyDeferred.id);
  assert.equal(store.get(emptyDeferred.id), null);
  assert.equal(fsSync.existsSync(path.join(dir, `${emptyDeferred.id}.json`)), false);

  // 3. Protected records: empty with path, whitespace-only, dirty empty, and unclosed empty
  const emptySaved = await store.create({ name: 'empty.md', path: path.join(dir, 'empty.md'), markdown: '', dirty: false });
  const whitespaceDraft = await store.create({ markdown: ' ', dirty: false });
  const dirtyEmpty = await store.create({ markdown: '', dirty: true });
  await store.close(emptySaved.id);
  await store.close(whitespaceDraft.id);
  await store.close(dirtyEmpty.id);

  // 4. Plant an orphaned untouched empty closed JSON on disk, plus an unclosed untouched empty JSON
  const orphanClosedId = randomUUID();
  const orphanUnclosedId = randomUUID();
  const now = new Date().toISOString();
  await fs.writeFile(path.join(dir, `${orphanClosedId}.json`), JSON.stringify({
    version: 1, id: orphanClosedId, name: 'Untitled', path: null, markdown: '',
    dirty: false, mode: 'formatted', createdAt: now, updatedAt: now, closed: true, diskFingerprint: null,
  }));
  await fs.writeFile(path.join(dir, `${orphanUnclosedId}.json`), JSON.stringify({
    version: 1, id: orphanUnclosedId, name: 'Untitled', path: null, markdown: '',
    dirty: false, mode: 'formatted', createdAt: now, updatedAt: now, closed: false, diskFingerprint: null,
  }));

  const restarted = await new RecoveryStore(dir).init();
  assert.equal(restarted.get(orphanClosedId), null);
  assert.equal(fsSync.existsSync(path.join(dir, `${orphanClosedId}.json`)), false, 'Orphaned empty closed file pruned on init');
  assert.notEqual(restarted.get(orphanUnclosedId), null, 'Unclosed empty record not deleted on init');
  assert.notEqual(restarted.get(emptySaved.id), null, 'Path-bound empty file preserved');
  assert.equal(restarted.get(whitespaceDraft.id).markdown, ' ', 'Non-empty whitespace draft preserved');
  assert.equal(restarted.get(dirtyEmpty.id).dirty, true, 'Dirty record preserved');
});

test('P2-4: RecoveryStore.init emits at most ONE warning when both .json and .bak are corrupt', async t => {
  const dir = await temporaryDir(t, 'markpad-corrupt-once-');
  const badId = randomUUID();
  await fs.writeFile(path.join(dir, `${badId}.json`), '{broken-main');
  await fs.writeFile(path.join(dir, `${badId}.json.bak`), '{broken-backup');

  const store = await new RecoveryStore(dir).init();
  assert.equal(store.warnings.length, 1, `Expected exactly 1 warning, got ${store.warnings.length}: ${store.warnings.join(' | ')}`);
  assert.ok(store.warnings[0].includes(badId));
  // Both corrupt files remain preserved on disk for manual recovery
  assert.equal(fsSync.existsSync(path.join(dir, `${badId}.json`)), true);
  assert.equal(fsSync.existsSync(path.join(dir, `${badId}.json.bak`)), true);
});

test('P1-14: clean saved-file records deduplicate by canonical path without touching dirty drafts', async t => {
  const dir = await temporaryDir(t, 'markpad-dedup-');
  const store = await new RecoveryStore(dir).init();
  const filePath = path.join(dir, 'Notes.md');
  const altCasePath = process.platform === 'win32' ? path.join(dir, 'notes.md') : filePath;

  const dirtyDraft = await store.create({ name: 'Notes.md', path: filePath, markdown: 'Unsaved edits', dirty: true });
  await store.close(dirtyDraft.id);

  // Repeated clean open/close cycles should never accumulate duplicate JSON files
  let lastCleanId;
  for (let i = 0; i < 4; i++) {
    const p = i % 2 === 0 ? filePath : altCasePath;
    const opened = await store.create({ name: 'Notes.md', path: p, markdown: `Saved v${i}`, dirty: false });
    await store.close(opened.id);
    lastCleanId = opened.id;
  }

  const jsonFiles = (await fs.readdir(dir)).filter(name => name.endsWith('.json'));
  assert.equal(jsonFiles.length, 2, `Expected 1 dirty draft + 1 clean record, got: ${jsonFiles.join(', ')}`);
  assert.notEqual(store.get(dirtyDraft.id), null, 'Dirty draft must never be pruned by clean deduplication');
  assert.equal(store.get(lastCleanId).markdown, 'Saved v3');

  // Pre-existing duplicate closed clean files on disk are also deduplicated on init()
  const olderDupId = randomUUID();
  await fs.writeFile(path.join(dir, `${olderDupId}.json`), JSON.stringify({
    version: 1, id: olderDupId, name: 'Notes.md', path: altCasePath, markdown: 'Stale duplicate',
    dirty: false, mode: 'formatted', createdAt: '2025-01-01T00:00:00.000Z', updatedAt: '2025-01-01T00:00:00.000Z',
    closed: true, diskFingerprint: null,
  }));
  const restarted = await new RecoveryStore(dir).init();
  assert.equal(restarted.get(olderDupId), null, 'Older closed clean duplicate pruned on init');
  assert.equal(restarted.get(lastCleanId).markdown, 'Saved v3');
  assert.equal(restarted.get(dirtyDraft.id).markdown, 'Unsaved edits');
});

test('P2-4: crashedDrafts detects unclosed dirty drafts and excludes active open windows', async t => {
  const dir = await temporaryDir(t, 'markpad-crashed-');
  const store = await new RecoveryStore(dir).init();

  const crashed1 = await store.create({ name: 'Crash Note 1', markdown: '# Crash\\_1\n\nImportant unsaved thought.', dirty: true, closed: false });
  await new Promise(resolve => setTimeout(resolve, 15));
  const crashed2 = await store.create({ name: 'Crash Note 2', markdown: 'Second crashed draft', dirty: true, closed: false });
  const closedDirty = await store.create({ name: 'Closed Draft', markdown: 'Cleanly closed', dirty: true, closed: false });
  await store.close(closedDirty.id);
  const unclosedClean = await store.create({ name: 'Clean.md', path: path.join(dir, 'Clean.md'), markdown: 'Clean', dirty: false, closed: false });

  const restarted = await new RecoveryStore(dir).init();
  const detectedAll = restarted.crashedDrafts();
  assert.equal(detectedAll.length, 2);
  assert.deepEqual(detectedAll.map(d => d.id), [crashed2.id, crashed1.id]);
  assert.equal(detectedAll[0].title, 'Crash Note 2');
  assert.equal(detectedAll[1].title, 'Crash Note 1');
  assert.equal(detectedAll[1].excerpt, 'Crash_1 Important unsaved thought.');
  assert.equal(typeof detectedAll[0].updatedAt, 'string');

  // Exclude IDs currently open in live windows
  const excludingOne = restarted.crashedDrafts(new Set([crashed2.id]));
  assert.deepEqual(excludingOne.map(d => d.id), [crashed1.id]);
  assert.equal(detectedAll.some(d => d.id === closedDirty.id || d.id === unclosedClean.id), false);

  // Verify desktop/main.cjs sends crashedDrafts in bootstrap payload
  const mainSource = await fs.readFile(new URL('../desktop/main.cjs', import.meta.url), 'utf8');
  assert.match(mainSource, /crashedDrafts:\s*record\.includeCrashedDrafts|const crashedDrafts = record\.includeCrashedDrafts \? store\.crashedDrafts/);
});

// ---------------------------------------------------------------------------
// P2-6: File drag-and-drop IPC & CLI open polish
// ---------------------------------------------------------------------------

test('P2-6: fileArguments supports extra text/code extensions, nonexistent .md in existing dir, and skips flags & app bundle paths', async t => {
  const dir = await temporaryDir(t, 'markpad-cli-args-');
  const appRoot = path.join(dir, 'bundle');
  await fs.mkdir(path.join(appRoot, 'app'), { recursive: true });
  await fs.mkdir(path.join(appRoot, 'desktop'), { recursive: true });
  await fs.mkdir(path.join(appRoot, 'assets'), { recursive: true });
  await fs.mkdir(path.join(dir, 'subdir'), { recursive: true });

  const existingMd = path.join(dir, 'notes.md');
  const existingJson = path.join(dir, 'config.json');
  const existingPy = path.join(dir, 'script.py');
  const existingJs = path.join(dir, 'tool.mjs');
  const existingReadme = path.join(dir, 'README');
  const existingBin = path.join(dir, 'program.exe');
  const bundleHtml = path.join(appRoot, 'app', 'index.html');
  const bundleMain = path.join(appRoot, 'desktop', 'main.cjs');
  await fs.writeFile(existingMd, '# Hi');
  await fs.writeFile(existingJson, '{}');
  await fs.writeFile(existingPy, 'print(1)');
  await fs.writeFile(existingJs, 'export const x = 1;');
  await fs.writeFile(existingReadme, 'Readme');
  await fs.writeFile(existingBin, 'MZ');
  await fs.writeFile(bundleHtml, '<html>');
  await fs.writeFile(bundleMain, '');

  const nonexistentMd = path.join(dir, 'newfile.md');
  const nonexistentTxt = path.join(dir, 'draft.txt');
  const nonexistentBadParent = path.join(dir, 'does-not-exist', 'newfile.md');
  const nonexistentJson = path.join(dir, 'missing.json');

  assert.equal(isCreatableTextPath(nonexistentMd), true);
  assert.equal(isCreatableTextPath(nonexistentTxt), true);
  assert.equal(isCreatableTextPath(nonexistentJson), false);

  const packagedArgs = fileArguments([
    'Markpad.exe',
    '--remote-debugging-port=9231',
    '--disable-gpu',
    'notes.md',
    'config.json',
    'script.py',
    'tool.mjs',
    'README',
    'program.exe',
    'subdir',
    bundleHtml,
    bundleMain,
    'newfile.md',
    'draft.txt',
    nonexistentBadParent,
    'missing.json',
  ], dir, { isPackaged: true, appRoot, execPath: existingBin });

  assert.deepEqual(packagedArgs, [
    existingMd,
    existingJson,
    existingPy,
    existingJs,
    existingReadme,
    nonexistentMd,
    nonexistentTxt,
  ]);
  // Verify nonexistent newfile.md was NOT created on disk
  assert.equal(fsSync.existsSync(nonexistentMd), false);

  // Unpackaged dev launch skips flags and the first non-flag entrypoint script
  const devArgs = fileArguments([
    'electron.exe',
    '--no-sandbox',
    '--remote-debugging-port=9231',
    'tests/native-smoke-launch.cjs',
    existingMd,
    existingPy,
    nonexistentMd,
  ], dir, { isPackaged: false, appRoot });

  assert.deepEqual(devArgs, [existingMd, existingPy, nonexistentMd]);
});

test('P2-6: preload exposes guarded openDroppedFile and main handles markpad:open-dropped-path', async () => {
  const vm = await import('node:vm');
  const preloadSource = await fs.readFile(new URL('../desktop/preload.cjs', import.meta.url), 'utf8');
  const mainSource = await fs.readFile(new URL('../desktop/main.cjs', import.meta.url), 'utf8');
  assert.match(mainSource, /handle\('open-dropped-path'/);
  assert.match(mainSource, /stat\.isFile\(\)/);
  assert.match(mainSource, /openPath\(resolved,\s*record\)/);

  // Execute preload.cjs directly with a stubbed electron module to verify runtime guards
  function loadPreloadWith(electronStub) {
    let exposedApi = null;
    const loader = vm.runInThisContext(`(function(require) {\n${preloadSource}\n})`);
    loader(name => {
      if (name !== 'electron') throw new Error(`Unexpected require: ${name}`);
      return {
        contextBridge: {
          exposeInMainWorld(key, api) {
            if (key === 'markpad') exposedApi = api;
          },
        },
        ...electronStub,
      };
    });
    return exposedApi;
  }

  // Case 1: valid webUtils.getPathForFile invokes markpad:open-dropped-path
  const invoked = [];
  const api = loadPreloadWith({
    ipcRenderer: {
      invoke(channel, value) {
        invoked.push([channel, value]);
        return Promise.resolve({ ok: true, id: 'doc-1' });
      },
      on() {},
      removeListener() {},
    },
    webUtils: {
      getPathForFile(file) {
        if (file?.throwError) throw new TypeError('bad file');
        return file?.mockPath ?? '';
      },
    },
  });

  assert.deepEqual(await api.openDroppedFile({ mockPath: 'C:\\notes\\drop.md' }), { ok: true, id: 'doc-1' });
  assert.deepEqual(invoked, [['markpad:open-dropped-path', 'C:\\notes\\drop.md']]);

  // Invalid / empty / throwing inputs return { ok: false } without invoking IPC
  assert.deepEqual(await api.openDroppedFile(null), { ok: false });
  assert.deepEqual(await api.openDroppedFile({ mockPath: '   ' }), { ok: false });
  assert.deepEqual(await api.openDroppedFile({ throwError: true }), { ok: false });
  assert.equal(invoked.length, 1);

  // Case 2: missing webUtils gracefully returns { ok: false }
  const apiNoWebUtils = loadPreloadWith({
    ipcRenderer: {
      invoke() { throw new Error('should not invoke'); },
      on() {},
      removeListener() {},
    },
    webUtils: undefined,
  });
  assert.deepEqual(await apiNoWebUtils.openDroppedFile({ mockPath: 'C:\\notes\\drop.md' }), { ok: false });
});
