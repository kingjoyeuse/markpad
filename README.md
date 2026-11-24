# Markpad

A Markdown notepad for Windows with a built-in calculator and spreadsheet. Write directly in a formatted document, switch to Markdown source when you need it, and keep calculations alongside your notes.

Markpad works offline, keeps your files on your computer, and needs no account.

**[Download for Windows](https://github.com/kingjoyeuse/markpad/releases/latest)** · [Report a bug or suggest a feature](https://github.com/kingjoyeuse/markpad/issues)

![Markpad in dark mode, editing a formatted note with headings, a checklist, a table, and highlighted code.](docs/screenshots/formatted-editor.png)

## Get started

Choose a download from the [latest release](https://github.com/kingjoyeuse/markpad/releases/latest):

| Download | How to use it |
| --- | --- |
| **Installer** — the file ending in `Setup-x64.exe` | Run setup, then open Markpad from the Start menu. Setup also offers options to add Markpad to PATH and choose it for `.md` files. |
| **Portable** — the file ending in `Portable-x64.zip` | Extract the entire ZIP to a writable folder and run `Markpad.exe`. Keep the accompanying files together. |

Both downloads are for **Windows x64** and include everything needed to run the app.

## Write and edit Markdown

- **Edit the formatted document directly.** Use headings, lists, checkboxes, links, tables, quotes, and code blocks through Markdown syntax or the toolbar.
- **Switch to the source.** Press `Ctrl+Tab` to move between Formatted and Raw mode.
- **Make it comfortable.** Choose a light, dark, or system theme, adjust the text zoom, and toggle word wrap.
- **Keep separate notes open.** Each document can have its own window, calculator, and spreadsheet.

## Calculate beside your notes

Select an equation and send it to the calculator, or type one into the calculator directly. Insert the result wherever you were writing. For a quick calculation in place, select an equation and press `Ctrl+Alt+Shift+Right` to append its result.

![Markpad with a calculation in the sidebar and its result inserted into a planning note.](docs/screenshots/calculator.png)

## Keep spreadsheet values in your writing

Use the spreadsheet for small budgets, estimates, or other calculations. It supports multiple sheets, cell references, ranges, and familiar functions such as `SUM`, `AVERAGE`, and `IF`.

Insert a cell into your note as a **linked value**, or insert a selection as a table. When a spreadsheet value changes, its linked text updates too.

![Markpad with a populated spreadsheet, a formula, and linked values in the document.](docs/screenshots/linked-spreadsheet.png)

## Your files and drafts

Documents are ordinary `.md` files. Worksheets stay in the same file as readable Markdown tables, along with the information Markpad needs to restore formulas and links when you reopen it.

Unsaved notes and edits are kept locally in **Recent Files & Drafts**, including after you close a window. Use **Save** to update the Markdown file itself.

## Useful shortcuts

| Action | Shortcut |
| --- | --- |
| Switch Formatted / Raw | `Ctrl+Tab` |
| New note / new window | `Ctrl+N` / `Ctrl+Shift+N` |
| Send selection to calculator | `Alt+Shift+Right` |
| Insert calculator result | `Alt+Shift+Left` |
| Send selection to spreadsheet | `Ctrl+Alt+Right` |
| Insert linked cell(s) | `Ctrl+Alt+Left` |
| Find / replace | `Ctrl+F` / `Ctrl+H` |
| Show all shortcuts | `F1` |

<details>
<summary>Build from source</summary>

With Node.js 24 LTS and npm installed:

```sh
npm ci
npm start
```

See [Windows release packaging](docs/RELEASING.md) for distribution builds.

</details>
