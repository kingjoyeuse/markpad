'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { fileURLToPath } = require('node:url');

const CREATABLE_TEXT_EXTENSIONS = new Set([
  '.md', '.markdown', '.mdown', '.mkd', '.mkdn', '.txt',
]);

const TEXT_FILE_EXTENSIONS = new Set([
  ...CREATABLE_TEXT_EXTENSIONS,
  '.text', '.log', '.csv', '.tsv', '.rst', '.adoc', '.org', '.tex',
  '.json', '.jsonc', '.jsonl', '.yaml', '.yml', '.toml', '.ini', '.cfg', '.conf', '.env', '.xml', '.svg',
  '.html', '.htm', '.css', '.scss', '.less',
  '.js', '.mjs', '.cjs', '.ts', '.mts', '.cts', '.jsx', '.tsx',
  '.py', '.rb', '.rs', '.go', '.java', '.kt', '.cs', '.c', '.h', '.cc', '.cpp', '.hpp', '.swift', '.php', '.lua', '.sql',
  '.sh', '.bash', '.zsh', '.ps1', '.psm1', '.bat', '.cmd',
]);

const EXTENSIONLESS_TEXT_NAMES = new Set([
  'readme', 'license', 'copying', 'changelog', 'changes', 'authors', 'notice', 'contributing',
  'makefile', 'dockerfile', 'vagrantfile', 'gemfile', 'rakefile', 'procfile',
  '.gitignore', '.gitattributes', '.editorconfig', '.env', '.npmrc', '.nvmrc',
]);

const BLOCKED_BUNDLE_EXTENSIONS = new Set(['.exe', '.dll', '.asar', '.pak', '.bin']);

/**
 * A File > Open action may replace only an untouched, untitled document.
 * Even whitespace, a saved empty file, or an unsaved worksheet makes the
 * current document worth preserving in its own window.
 */
function isReusableBlankDocument(entry) {
  return Boolean(entry && entry.name === 'Untitled' && entry.path === null &&
    entry.markdown === '' && entry.dirty === false);
}

/**
 * Guard against blank-window reuse races while async file I/O is in flight.
 */
function canReuseBlankWindow(record, entry, { ignoreLoadingLock = false } = {}) {
  if (!record || !record.window || typeof record.window.isDestroyed !== 'function') return false;
  if (record.window.isDestroyed()) return false;
  if (record.closePending || record.switching) return false;
  if (!ignoreLoadingLock && record.loadingFile) return false;
  if ((record.checkpointRequested || 0) !== 0) return false;
  return isReusableBlankDocument(entry);
}

function normalizeForComparison(filePath, isWin = process.platform === 'win32') {
  const cleaned = path.resolve(filePath).replace(/[\\/]+$/, '');
  return isWin ? cleaned.toLowerCase() : cleaned;
}

/**
 * Resolve symlinks on the nearest existing ancestor so symlinked directories
 * pointing outside bundle roots are rejected even for nonexistent leaf names.
 */
function canonicalizePathSync(targetPath) {
  const resolved = path.resolve(targetPath);
  try {
    return fs.realpathSync(resolved);
  } catch (error) {
    if (error && error.code !== 'ENOENT' && error.code !== 'ENOTDIR') return null;
  }
  const trailing = [];
  let current = resolved;
  for (;;) {
    const parent = path.dirname(current);
    if (parent === current) return resolved;
    trailing.unshift(path.basename(current));
    current = parent;
    try {
      const realAncestor = fs.realpathSync(current);
      return path.join(realAncestor, ...trailing);
    } catch (error) {
      if (error && error.code !== 'ENOENT' && error.code !== 'ENOTDIR') return null;
    }
  }
}

function isPathInsideRoot(candidate, root, isWin = process.platform === 'win32', { strict = false } = {}) {
  const normRoot = normalizeForComparison(root, isWin);
  const normCandidate = normalizeForComparison(candidate, isWin);
  if (!normRoot || !normCandidate) return false;
  if (normCandidate === normRoot) return !strict;
  const sep = normRoot.endsWith(path.sep) ? '' : path.sep;
  return normCandidate.startsWith(normRoot + sep);
}

/**
 * Strict offline URL filter for Electron's session.webRequest.onBeforeRequest.
 * Blocks all network schemes, UNC/remote-host file:// SMB/WebDAV leaks, and
 * any local file:// reads outside Markpad's own app/ and assets/ bundle roots.
 */
function isAllowedRequestUrl(rawUrl, bundleRoots, { allowDevTools = false } = {}) {
  if (typeof rawUrl !== 'string' || !rawUrl || rawUrl.includes('\0') || /%00/i.test(rawUrl)) {
    return false;
  }
  let url;
  try {
    url = new URL(rawUrl);
  } catch {
    return false;
  }

  if (url.protocol === 'data:') {
    return true;
  }

  if (url.protocol === 'blob:') {
    return url.pathname.startsWith('null/') || url.pathname.startsWith('file://');
  }

  if (url.protocol === 'devtools:') {
    return Boolean(allowDevTools) && url.hostname === 'devtools';
  }

  if (url.protocol !== 'file:') {
    return false;
  }

  // Reject any host authority (file://127.0.0.1/..., file://attacker/..., file://localhost/...).
  if (url.hostname || url.host) {
    return false;
  }

  // Reject encoded/raw UNC and backslash tricks before path conversion.
  let decodedPathname;
  try {
    decodedPathname = decodeURIComponent(url.pathname);
  } catch {
    return false;
  }
  if (decodedPathname.includes('\0') || decodedPathname.includes('\\') || decodedPathname.startsWith('//')) {
    return false;
  }

  let filePath;
  try {
    filePath = fileURLToPath(url);
  } catch {
    return false;
  }

  if (!filePath || filePath.startsWith('\\\\') || filePath.startsWith('//')) {
    return false;
  }

  if (!Array.isArray(bundleRoots) || !bundleRoots.length) {
    return false;
  }

  const canonicalTarget = canonicalizePathSync(filePath);
  if (!canonicalTarget || canonicalTarget.startsWith('\\\\') || canonicalTarget.startsWith('//')) {
    return false;
  }

  for (const root of bundleRoots) {
    if (typeof root !== 'string' || !root) continue;
    const canonicalRoot = canonicalizePathSync(root);
    if (!canonicalRoot) continue;
    if (isPathInsideRoot(canonicalTarget, canonicalRoot, process.platform === 'win32', { strict: true })) {
      return true;
    }
  }
  return false;
}

function isCreatableTextPath(filePath) {
  if (typeof filePath !== 'string' || !filePath) return false;
  const ext = path.extname(filePath).toLowerCase();
  return CREATABLE_TEXT_EXTENSIONS.has(ext);
}

function isSupportedCliTextPath(filePath) {
  if (typeof filePath !== 'string' || !filePath) return false;
  const ext = path.extname(filePath).toLowerCase();
  if (ext) return TEXT_FILE_EXTENSIONS.has(ext);
  const base = path.basename(filePath).toLowerCase();
  return EXTENSIONLESS_TEXT_NAMES.has(base);
}

function isBundleOrExecutablePath(resolved, { appRoot = null, execPath = null } = {}) {
  const isWin = process.platform === 'win32';
  const ext = path.extname(resolved).toLowerCase();
  if (BLOCKED_BUNDLE_EXTENSIONS.has(ext)) return true;
  if (execPath && normalizeForComparison(resolved, isWin) === normalizeForComparison(execPath, isWin)) {
    return true;
  }
  if (appRoot) {
    const bundleSubdirs = [
      path.join(appRoot, 'app'),
      path.join(appRoot, 'desktop'),
      path.join(appRoot, 'assets'),
    ];
    for (const dir of bundleSubdirs) {
      if (isPathInsideRoot(resolved, dir, isWin)) return true;
    }
  }
  return false;
}

/**
 * Extract explicit file targets from process argv.
 * - Skips Electron/Chromium flags (`-...`), dev entrypoint arg, directories,
 *   executables, and internal app bundle files.
 * - Allows existing regular text/code files beyond .md/.markdown/.txt.
 * - Allows nonexistent Markdown/text paths whose parent directory exists
 *   (so `Markpad.exe newfile.md` opens a new document bound to that path).
 */
function fileArguments(argv, workingDirectory = process.cwd(), {
  isPackaged = true,
  appRoot = null,
  execPath = null,
} = {}) {
  if (!Array.isArray(argv) || argv.length <= 1) return [];
  const rawArgs = argv.slice(1);
  const candidates = [];
  let skippedEntrypoint = isPackaged;

  for (const value of rawArgs) {
    if (typeof value !== 'string' || !value.trim()) continue;
    if (value.startsWith('-')) continue;
    if (!skippedEntrypoint) {
      skippedEntrypoint = true;
      continue;
    }
    const resolved = path.resolve(workingDirectory, value);
    if (isBundleOrExecutablePath(resolved, { appRoot, execPath })) continue;

    let stat = null;
    try {
      stat = fs.statSync(resolved);
    } catch (error) {
      if (!error || error.code !== 'ENOENT') continue;
    }

    if (stat) {
      if (!stat.isFile()) continue;
      if (!isSupportedCliTextPath(resolved)) continue;
      candidates.push(resolved);
      continue;
    }

    // Nonexistent target: allow only Markdown/text extension inside an existing directory.
    if (!isCreatableTextPath(resolved)) continue;
    try {
      const parentStat = fs.statSync(path.dirname(resolved));
      if (parentStat.isDirectory()) candidates.push(resolved);
    } catch {
      // Parent directory does not exist; skip.
    }
  }
  return candidates;
}

module.exports = {
  isReusableBlankDocument,
  canReuseBlankWindow,
  isAllowedRequestUrl,
  isCreatableTextPath,
  isSupportedCliTextPath,
  fileArguments,
};
