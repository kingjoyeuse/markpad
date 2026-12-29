# Markpad project instructions

## Project & layout

Markpad (`kingjoyeuse/markpad`, version `0.2.0`) is Joy's Windows-first local Markdown notepad, implemented as a pure C11 Win32 GDI/Uniscribe single-file native application targeting Windows XP SP3 (`x86`, Subsystem `5.01`) through Windows 11 (`x64`, Subsystem `5.02`). The earlier Electron `0.1.5` codebase is archived on the `electron` branch.

The primary checkout is `C:\Repos\markpad`, and all scripts must work from any directory, including paths with spaces.

## Commands

Build with MinGW-w64 GCC (`C:\dev\TDM-GCC-64\bin\gcc.exe`, or `MP_GCC_X64`/`MP_GCC_X86` overrides) and Python 3 (for PE import checks). Built executables require zero external runtimes.

- `powershell -ExecutionPolicy Bypass -File .\native\build.ps1 -Arch all`: build both `native/build/markpad64.exe` (`x64`, Subsystem `5.02`) and `native/build/markpad.exe` (`x86`, Subsystem `5.01`) and run `native/scripts/check_pe_imports.py`.
- `.\native\tests\test_*.c`: 6 native C11 test suites (`test_base`, `test_markdown_recovery`, `test_workbook_calc`, `test_editor_view`, `test_calc_pane`, `test_sheet_pane`), compiled under MinGW GCC (`-std=c11 -Wall -Wextra -Werror`) and MSVC 2022 (`/std:c11 /W4 /WX /fsanitize=address` on both `x64` and `x86`).
- `python -B native/scripts/check_pe_imports.py native/build/markpad64.exe --target xp64` / `--target xp` for `markpad.exe`: enforce the 10-DLL WinXP import allowlist, Subsystem `5.02`/`5.01`, `usp10.dll` shaping before `gdi32.dll`, and zero static Vista+ (`uxtheme.dll`/`dwmapi.dll`) imports.
- `.\scripts\backup-push.ps1 -Label <slug>`: push an encrypted `restic` snapshot to `rclone:gdrive:Backups/Markpad/restic-repo` (inspect with `scripts/backup-log.ps1`, restore to a fresh folder with `scripts/backup-restore.ps1`).

## Editor, Markdown & UI invariants

- Open directly into one editable document in Formatted mode (`MarkpadEditorCanvas`, double-buffered Win32 GDI + Uniscribe `usp10.dll`). `Ctrl+Tab` toggles Formatted/Raw. Theme choices are `Light`, `Dark`, `System` (`System` default). Multi-window launches remain independent.
- Preserve plain Markdown, embedded HTML, unchanged source bytes (including UTF-8 BOM and CRLF), real `\t` tabs, and code-block auto-indenting. Load clears and closes the undo stack so the first `Ctrl+Z` never wipes a reopened file.
- Custom themed client-area menu bar (`MarkpadMenuBar`) and popup menus (`MarkpadPopupMenu`) support Light/Dark modes cleanly across Windows XP–11 with styled `Recent Files & Drafts` (italic first-line temporary names for untitled drafts, right-aligned quiet timestamps, zero recovery JSON bloat).
- Exact visual parity with original Markpad: `#1b1e21`/`#22262a` Dark and `#fdfdfb`/`#f3f4f1` Light palettes, bold H1–H5 (no H2 bottom `<hr>`, full-contrast H5), neutral `pal.text` bullets and tight regular ordered numbers, light-grey blockquote bar with Enter continuation, double-Enter clean exit, and lazy table-in-blockquote rendering, collapsed 1px table borders, and active-only subtle dashed `+` ghost table cells that never serialize on navigation/focus loss.
- Floating overlay Calculator (upper-right) and Spreadsheet (lower-right, reserving calculator space) with independent `31x34` icon tabs and shortcuts: Calculator **Alt+Shift**, Spreadsheet **Alt+Ctrl**, inline ` = result` **Alt+Ctrl+Shift+Right** (checked first), plus distinct **NumpadEnter**.

## Safety, portability & compatibility invariants

- Zero remote content, zero network calls, zero telemetry, zero `eval`/shell execution in expressions.
- Strictly validate UTF-8, use atomic file replacement, outside-change detection, debounced per-document recovery checkpoints, and durable final-close checkpoints (failed writes keep the window open). Never touch `%APPDATA%\Markpad` during automated tests; use isolated portable scratch folders with `markpad-portable.json`.
- Keep all OS-specific APIs (`SetProcessDpiAwarenessContext`, `GetDpiForWindow`, `DwmSetWindowAttribute`, `SetWindowTheme`) dynamically loaded via `GetProcAddress` in `native/src/ui/mp_os_compat.c` so `markpad.exe` (`5.01`) and `markpad64.exe` (`5.02`) load cleanly on Windows XP through Windows 11 with zero GDI/USER handle leaks (`delta = 0`).

## File ownership

- `native/include/`: shared headers (`mp_base.h`, `mp_markdown.h`, `mp_workbook.h`, `mp_calc.h`, `mp_recovery.h`, `mp_win32.h`).
- `native/src/core/`: core Markdown, code-indent, workbook/formula DAG, calculator, numbers, and atomic recovery engines.
- `native/src/ui/`: Win32 GDI/Uniscribe editor canvas, theme/fonts, OS compat layer, custom menu bar/popups, toolbar, status bar, find bar, dialogs, calculator pane, spreadsheet pane, and `mp_main.c`.
- `native/res/`: `markpad.rc` and `PerMonitorV2` x64/x86 manifests.
- `native/scripts/`: `check_pe_imports.py` WinXP PE/manifest verifier.
- `native/tests/`: 6 native C11 unit & UI regression test suites.
- `native/build/`: generated `markpad.exe`, `markpad64.exe`, `obj-x64/`, `obj-x86/` (gitignored).
- `assets/`: `markpad-source.png`, `markpad.ico`, `markpad.png`.
- `scripts/`: Google Drive restic backup helpers and `make-icons.py`.
- `docs/`: design notes, screenshots, examples, release notes, and archive.
