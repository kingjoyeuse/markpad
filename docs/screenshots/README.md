# README screenshots

Captured on November 24, 2026 from Markpad 0.1.4, commit
`3d113a72a2e54d6261003376924dbd1aec028a7d`.

These are screenshots of the real browser preview, built with
`npm run build:offline` and rendered in Chromium on Linux at 1280 × 850.
They use the app's existing layout and controls; native Windows menus and
window decorations are outside the captures. All content is sample data.

- `formatted-editor.png`: headings, a checklist, a table, and highlighted code
  in Dark appearance.
- `calculator.png`: an expression sent from the document, evaluated to 204,
  and inserted back into the note in Light appearance.
- `linked-spreadsheet.png`: a worksheet and its linked document table.
  `SUM(B2:B4)` totals 204; changing the snacks cost from 54 to 60 updated the
  linked total to 210. The values were restored before capture.

All three views loaded without renderer errors.
