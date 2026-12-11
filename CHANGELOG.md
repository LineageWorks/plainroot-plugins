# Changelog

## Unreleased

- Undo and redo committed widget moves and resizes with Ctrl+Z and
  Ctrl+Shift+Z while desktop widget editing is active.
- Keep widget move and resize previews tied to the selected widget ID. Start
  the preview after six logical pixels and cancel it on Escape, focus loss,
  pointer departure, or output changes.
