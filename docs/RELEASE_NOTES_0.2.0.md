# Markpad 0.2.0

Markpad has been rewritten from Electron (~250 MB) into a standalone pure C11 Win32 application (~680 KB for 64-bit, ~615 KB for 32-bit) with zero external runtime dependencies and compatibility from Windows XP SP3 through Windows 11.

> The previous Electron release (`0.1.5`) remains available on the [`electron` branch](https://github.com/kingjoyeuse/markpad/tree/electron) and [v0.1.5 release](https://github.com/kingjoyeuse/markpad/releases/tag/v0.1.5).

## Downloads

- **`markpad64.exe`** (`680.5 KiB`) — Single-file 64-bit Windows executable (Windows XP x64 through Windows 11).
- **`markpad.exe`** (`615.5 KiB`) — Single-file 32-bit Windows executable (Windows XP SP3 through Windows 11).
- **`Markpad-0.2.0-Portable.zip`** — Both executables plus `markpad-portable.json` to store drafts and settings in a local `data/` folder beside the executable.
- **`SHA256SUMS.txt`** — SHA-256 checksums for all release files.

## Highlights

- **Single-file native C11/Win32 runtime:** Built directly on Win32 GDI + Uniscribe (`usp10.dll`), dropping size from ~250 MB to ~680 KB with instant launch and virtualized rendering for multi-megabyte Markdown files.
- **1:1 editor, calculator, and spreadsheet parity:** Formatted/Raw editing (`Ctrl+Tab`), real `\t` tab stops, code-block auto-indenting and syntax highlighting, floating calculator and multi-tab formula spreadsheet panes, live cell links in Markdown, and atomic crash recovery.
- **Blockquote, table, and typography polish:** Bold H1–H5 matching the original scale, neutral bullet dots and tight ordered lists, light-grey vertical quote bars with Enter continuation, double-Enter clean exit, nested quoted tables, crisp 1px collapsed table borders, and active-only translucent dashed `+` ghost table controls.
- **Themed menu bar & smarter recents:** Custom Light/Dark client-area menu bar (`File`, `Edit`, `View`, `Help`), themed submenus and tooltips, and `Recent Files & Drafts` showing italic temporary first-line titles for untitled drafts alongside right-aligned timestamps.
