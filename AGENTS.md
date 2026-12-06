# Markpad project instructions

## Project & layout

Markpad (`kingjoyeuse/markpad`, version `0.1.5`) is Joy's Windows-first local Markdown notepad. The primary checkout is `C:\Repos\markpad`, and all scripts must work from any directory, including paths with spaces.

Read `README.md`, `docs/PROJECT_DESIGN.md`, `docs/PROJECT_PLAN.md`, and `docs/RELEASING.md` before changing behavior. The user's latest instructions take precedence over design docs; `docs/archive/` is historical material only, and old checkboxes are never proof of verification.

The portable Windows runtime lives under `bin/` (`bin/Markpad.exe`, DLLs, `locales/`, and `resources/app/`). Root `Markpad.lnk` targets `bin/Markpad.exe`. Editing `src/` or `desktop/` does not update `bin/resources/app/` until `npm run build:portable` runs (with Markpad closed).

## Commands

Use Node.js 24 LTS (or compatible) and npm for source work; `bin/Markpad.exe` needs neither Node nor Python.

- `npm ci`: install dev dependencies (`electron`, `esbuild`, Tiptap packages).
- `npm test`: run the 70-test Node suite (`scripts/test.mjs`).
- `npm run build`: rebuild `app/` (uses `esbuild` if installed, else `scripts/build-offline.mjs` with pinned `vendor/editor-runtime.js`; never copy old `app/` code).
- `npm run build:portable`: rebuild `app/` and atomically sync `bin/resources/app/`.
- `npm start` / `npm run package:win`: launch dev Electron or assemble a runtime under `dist/Markpad-win32-x64/`.
- `npm run release:win`: run `python -B scripts/build-releases.py --runtime bin` (requires LLVM `clang` + `lld-link`) to build `dist/releases/` installer & portable ZIP.
- `python -B scripts/verify-releases.py`: verify `dist/releases/` ZIP CRCs, embedded payload/file hashes, PE icon/version resources, and `release-manifest.json` source hashes.
- `Apply-Markpad-Icon.cmd`: run `scripts/Apply-Markpad-Icon.ps1` on Windows to re-embed `assets/markpad.ico` and update root `.lnk` shortcuts.
- `Publish-Markpad.cmd`: push committed `main` source via `gh` CLI; `-Release` uploads release assets only after explicit user approval. Default new repo visibility is private; never silently change an existing repo's visibility or choose a license.
- `.\scripts\backup-push.ps1 -Label <slug>`: push an encrypted `restic` snapshot to `rclone:gdrive:Backups/Markpad/restic-repo` (inspect with `scripts/backup-log.ps1`, restore to a fresh folder with `scripts/backup-restore.ps1`).

Regenerate `vendor/editor-runtime.js` only when upgrading Tiptap/ProseMirror dependencies, and verify worker/editor schema compatibility afterward.

## Editor, Markdown & performance invariants

- Open directly into one editable document in Formatted mode via Tiptap/ProseMirror (no whole-document `innerHTML` replacement). `Ctrl+Tab` toggles Formatted/Raw. Theme choices are `Light`, `Dark`, `System` (`System` default). Multi-window launches share one main process; never enforce a single-window lock.
- Preserve plain Markdown, embedded HTML, front matter, unchanged source bytes (including CRLF), and conflicted workbook tables (prefer conservative Raw fallback over lossy conversion). Load and formatted promotion must set `addToHistory=false` and close the history group so the first Undo never clears a reopened file.
- `src/main.js` owns the cancellable staged formatting worker (`src/format-worker.js` + local `app/editor-runtime.js`): guard results by source generation, terminate workers on completion/cancellation, keep raw text editable while parsing, and preserve concurrent edits, selection, and tool focus on promotion.
- `getBody()` caches serialization by immutable ProseMirror document identity (do not redo whole-document work on caret-only transactions). Status file size is UTF-8 byte length of the prospective saved document (including workbook metadata) vs last saved bytes.
- Ghost table widgets live outside the document, never serialize, start as 1-column empty header/body, never create real rows from navigation alone, and contract only formerly nonempty rows/columns after clearing.

## Sidebar, calculator & spreadsheet invariants

- Calculator and Spreadsheet ribbon tabs are independent direct children of `#workspace` (never reintroduce a shared `#ribbon`). Calculator is upper-right; Spreadsheet is lower-right and reserves the calculator's vertical space even when hidden.
- Shortcuts: Calculator uses **Alt+Shift**; Spreadsheet uses **Alt+Ctrl**; inline ` = result` without opening a pane uses **Alt+Ctrl+Shift+Right** (check the 3-modifier combo first). Right sends & focuses the destination tool while keeping the remembered document caret/selection; Left and **NumpadEnter** (distinct from main Enter) insert into the remembered document caret/selection; Up/Down show/hide. All transfers remain undoable.
- Calculator state is transient and never saved to `.md`. Workbook data saves as readable Markdown tables under named headings plus versioned v2 hidden HTML comment metadata (still import v1). An untouched all-empty workbook adds nothing; custom dimensions or registered live cell links persist even without populated cells.
- Virtualized grid (`src/ui/spreadsheet.js`): never allocate per-cell DOM for unused rows or all Excel rows. Use sparse `rowHeights`, `columnWidths`, and sheet-wide defaults; compact Ctrl/Shift header spans; shared auto-fit measuring stored/offscreen content and computed results.
- `=` reference pointing keeps the formula origin distinct from the highlighted reference; `F4` cycles `$A$1` / `A$1` / `$A1` / `A1`; dollar references must lex before currency amounts. Structural edits adjust all affected formulas (including locked and cross-sheet references) and yield `#REF!` on deleted targets; all operations remain undoable.
- Live cells are registered Markdown anchor links with stable IDs (row/column edits shift coordinates; deletion yields `#REF!`). Direct edits to formula-result labels replace the cell formula (never backsolve). Peer sync must preserve typing marks and isolate insertion's undo group.

## Safety, files, branding & installer invariants

- Keep `contextIsolation: true`, `nodeIntegration: false`, renderer sandboxing, strict local CSP, and zero remote content or telemetry. Keep the bounded expression interpreter (never `eval`, `Function`, shell commands, or arbitrary property access).
- Decode UTF-8 strictly (reject invalid bytes rather than silently corrupting). Use atomic file replacement, outside-change detection, debounced per-document recovery checkpoints, and a durable final-close checkpoint (failed writes keep the window open; save completion cannot overwrite typing that occurred while pending; never silently overwrite original files). Protect the user's real recovery profile during tests.
- Portable profile detection (`markpad-portable.json`) runs before the singleton lock and `ready` event to select adjacent `data/`. Installed/dev launches keep the normal recovery profile; never silently migrate or delete notes.
- Current logo is black-and-white `assets/markpad-source.png`, regenerated via `scripts/make-icons.py` into `assets/markpad.png` and `assets/markpad.ico` (keep tiny 32-bit DIB transparency masks valid). `scripts/windows-resources.py` and `scripts/Apply-Markpad-Icon.ps1` patch PE icon/version resources; these builds are unsigned.
- `installer/bootstrap.c` + `installer/setup.ps1` provide per-user manifest-scoped install/uninstall preserving user extras, drafts, and unrelated/pre-existing PATH entries. Default Apps uses supported Windows UI only (never patch `UserChoice`).
- `dist/releases/release-manifest.json` records source hashes checked before release upload. Always cite actual tests/measurements run, distinguish Node/Chromium checks from native Windows execution, and never describe Electron as Notepad-size.

## File ownership

- `src/`: editor UI, calculator, virtualized grid, expression & Markdown/workbook models.
- `desktop/`: native windows/menus, preload bridge, file I/O, portable profile, recovery.
- `scripts/`: build (`build.mjs`, `build-offline.mjs`), portable sync (`sync-portable.mjs`), icon/PE tools, release builder/verifier, GitHub publisher.
- `installer/`: native x64 launcher (`bootstrap.c`), manifest, Windows Forms setup script (`setup.ps1`).
- `vendor/`: pinned Tiptap/ProseMirror dependency snapshot (`editor-runtime.js`).
- `assets/`: `markpad-source.png`, `markpad.ico`, `markpad.png`.
- `tests/`: Node unit/regression tests (`*.test.mjs`) and Playwright/native smoke suites (`*.py`).
- `docs/`: current design, plan, acceptance matrix, release notes, and `archive/`.
- `app/` & `bin/`: generated build output and portable Windows runtime (ignored in Git; regenerate via scripts, do not hand-edit).
