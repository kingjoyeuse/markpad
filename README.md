# Markpad

A native Windows Markdown notepad with a built-in calculator and spreadsheet. Write directly in a formatted document, switch to Markdown source when you need it, and keep calculations alongside your notes.

Markpad is written in pure C11 and Win32 GDI/Uniscribe as a single ~680 KB executable with no runtime dependencies. It works offline, keeps your files on your computer, needs no account, and runs from Windows XP SP3 through Windows 11.

**[Download for Windows](https://github.com/kingjoyeuse/markpad/releases/latest)** · [Report a bug or suggest a feature](https://github.com/kingjoyeuse/markpad/issues)

> Looking for the earlier Electron version (`0.1.5`)? It is preserved on the [`electron` branch](https://github.com/kingjoyeuse/markpad/tree/electron) along with its [v0.1.5 release](https://github.com/kingjoyeuse/markpad/releases/tag/v0.1.5).

![Markpad in dark mode, editing a formatted note with headings, a checklist, a table, and highlighted code.](docs/screenshots/formatted-editor.png)

## Get started

Choose a download from the [latest release](https://github.com/kingjoyeuse/markpad/releases/latest):

| Download | How to use it |
| --- | --- |
| **`markpad64.exe`** (64-bit) | Single-file executable for 64-bit Windows (Windows XP x64 through Windows 11). Download and run directly. |
| **`markpad.exe`** (32-bit) | Single-file executable for 32-bit or 64-bit Windows (Windows XP SP3 through Windows 11). Download and run directly. |
| **`Markpad-0.2.0-Portable.zip`** | Includes both `markpad64.exe` and `markpad.exe` alongside `markpad-portable.json` so drafts and settings stay in a local `data/` folder next to the executable. |

## Write and edit Markdown

- **Edit the formatted document directly.** Use headings, lists, checklists, links, tables, quotes, and syntax-highlighted code blocks through Markdown syntax or the toolbar.
- **Switch to the source.** Press `Ctrl+Tab` to move between Formatted and Raw mode.
- **Real tabs and code auto-indenting.** Pressing `Tab` inserts real `\t` tab stops; code blocks auto-indent on `Enter` and outdent closing brackets.
- **Make it comfortable.** Choose Light, Dark, or System appearance, adjust zoom (`Ctrl+wheel`), and toggle word wrap.
- **Keep separate notes open.** Each document opens in its own window with independent calculator and spreadsheet panes.

## Calculate beside your notes

Select an equation and send it to the calculator, or type one directly. Insert the result back where you were writing, or select an equation and press `Ctrl+Alt+Shift+Right` to append ` = result` inline without opening the calculator pane.

![Markpad with a calculation in the sidebar and its result inserted into a planning note.](docs/screenshots/calculator.png)

## Keep spreadsheet values in your writing

Use the spreadsheet for small budgets, estimates, or multi-sheet calculations. It supports multiple tabs, cell references, ranges, `F4` lock cycling, fill-down/fill-right, and Excel-style formulas such as `SUM`, `AVERAGE`, and `IF`.

Insert a cell into your note as a **linked value**, or insert a range as a Markdown table. When a spreadsheet value changes, its linked text updates too.

![Markpad with a populated spreadsheet, a formula, and linked values in the document.](docs/screenshots/linked-spreadsheet.png)

## Your files and drafts

Documents are ordinary `.md` files. Worksheets save in the same file as readable Markdown tables plus hidden HTML comment metadata so formulas and links restore cleanly when reopened.

Unsaved notes and edits are preserved locally in **Recent Files & Drafts**, including after you close a window. Untitled drafts automatically display a temporary title from their first line in italics. Use **Save** to write the Markdown file itself.

## Useful shortcuts

| Action | Shortcut |
| --- | --- |
| Switch Formatted / Raw | `Ctrl+Tab` |
| New note / new window | `Ctrl+N` / `Ctrl+Shift+N` |
| Send selection to calculator | `Alt+Shift+Right` |
| Insert calculator result | `Alt+Shift+Left` |
| Evaluate equation inline | `Ctrl+Alt+Shift+Right` |
| Send selection to spreadsheet | `Ctrl+Alt+Right` |
| Insert linked cell(s) | `Ctrl+Alt+Left` |
| Find / replace | `Ctrl+F` / `Ctrl+H` |
| Show all shortcuts | `F1` |

<details>
<summary>Build from source</summary>

With MinGW-w64 GCC (`gcc` and `windres`) and Python 3 installed on Windows:

```powershell
powershell -ExecutionPolicy Bypass -File .\native\build.ps1 -Arch all
```

Outputs are written to `native/build/markpad64.exe` (x64, Subsystem `5.02`) and `native/build/markpad.exe` (x86, Subsystem `5.01`), followed by the automated WinXP PE import-table gate (`native/scripts/check_pe_imports.py`).

</details>
