# Markpad 0.1.5

- Pressing `Tab` now inserts real `\t` tab stops in Formatted mode, Raw mode, and saved `.md` files instead of 2 spaces (while keeping list nesting in lists and `Shift+Tab` outdenting).
- Paragraphs starting with `\t` stay indented text on save/reopen and `Ctrl+Tab` mode toggles, while 4-space indented code blocks and tab-nested lists still parse normally.
- Word Wrap Off now preserves visible tab stops instead of collapsing tabs.
- Added auto-indenting inside code blocks (both Formatted and Raw fenced blocks): `Enter` preserves or increases indentation after `{`, `[`, `(`, `:`, `=>`, and non-void HTML opening tags, splits matching bracket/tag pairs across three lines, and typing `}`, `]`, or `)` on an indent-only line auto-outdents.
- Cleaned up legacy patch clutter and expanded the automated Node test suite to 70 checks.
