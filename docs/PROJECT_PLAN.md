# Markpad — Current status and plan

Current release: **0.1.5** (`kingjoyeuse/markpad`, Electron 45.2.3, Windows x64 installer + portable ZIP).

## Implemented baseline

- **Editor and Markdown:** Tiptap/ProseMirror formatted surface with live input rules, compact toolbar (`3x3` table picker, link edit/break, inline code slot, code-block language filter/copy, HTML insert), `Ctrl+Tab` Raw toggle, real `\t` tabs preserved across saves/mode switches, code-block auto-indenting (preserving/increasing indent, splitting pairs, auto-outdenting closing brackets), embedded HTML preview with highlighted source editing, non-historic load/promotion, and cancellable worker-based formatting for large files.
- **Appearance and layout:** Light, Dark, and System themes (System default); independent upper-right Calculator and lower-right Spreadsheet ribbon tabs; ghost tables that expand on input and narrow only when overlapped by an open tool pane.
- **Calculator and transfers:** Safe bounded arithmetic parser (`$`, separators, `%`, Unicode operators), `Alt+Shift` calculator shortcuts, `Alt+Ctrl` spreadsheet shortcuts, `Alt+Ctrl+Shift+Right` inline ` = result`, and remembered document caret/selection across focus changes.
- **Spreadsheet and Markdown storage:** Virtualized multi-tab grid (`Data` default), `=` formula pointing with `F4` lock cycling, row/column insert/delete/resize/auto-fit with formula adjustment, compact Ctrl/Shift header selection, registered anchor-linked cells with two-way sync, and versioned v2 Markdown appendix/metadata with conflict-preserving Raw fallback.
- **Desktop, recovery, and packaging:** Independent multi-window host, strict UTF-8, atomic file saves, outside-change detection, per-document debounced + final-close recovery drafts, portable `data/` profile support, black-and-white multi-size branding, and per-user Windows installer/uninstaller.

## Current verification and commands

- `npm test`: **70 Node tests** covering numeric/formula core, workbook serialization, recovery/UTF-8, portable/installed profiles, sidebar layout invariants, tab handling and code auto-indenting, icon DIB masks, and source-to-`bin/resources/app/` byte parity.
- `python -B scripts/verify-releases.py`: validates `dist/releases/` portable ZIP, embedded installer ZIP/script/payload hashes, PE icon/version resources, `SHA256SUMS.txt`, and `release-manifest.json` source hashes.
- Playwright browser/native suites (`tests/complete-ui-smoke.py`, `tests/complete-edge-smoke.py`, `tests/sidebar-layout-smoke.py`, `tests/linked-ui-smoke.py`, `tests/table-editing-smoke.py`, `tests/sheet-smoke.py`, `tests/native-smoke.py`) require Python Playwright + Chromium.
- **Remaining target-platform checks:** native Windows launch/interaction of the `0.1.5` installer and portable executable, physical Windows keypad `NumpadEnter`/`Ctrl+Tab` routing, Windows DPI scaling, and live Explorer/Default Apps integration.

## Known follow-up work

- Unify undo history across Formatted and Raw mode switches with finer cross-mode caret mapping.
- Reconcile arbitrary external edits in generated Markdown tables back into spreadsheet formulas (currently preserved safely in Raw mode).
- Expand supported Markdown extensions while keeping lossless source round-trips.
- Evaluate code signing or a lighter host shell if six-window Electron memory proves too high on target hardware.

## References

- Acceptance scenarios: [ACCEPTANCE.md](ACCEPTANCE.md)
- Specification: [PROJECT_DESIGN.md](PROJECT_DESIGN.md)
- Releasing: [RELEASING.md](RELEASING.md)
- Historical 0.1.0–0.1.4 log: [archive/PROJECT_PLAN.0.1.0-0.1.4.md](archive/PROJECT_PLAN.0.1.0-0.1.4.md)
- Historical verification reports and logs: `docs/archive/verification/`
- README screenshots: [screenshots/README.md](screenshots/README.md)
