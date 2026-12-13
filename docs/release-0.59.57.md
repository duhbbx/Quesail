# Quesail 0.59.57

## MCP Masking, Foreign-Key Navigation, Grid & Designer UX, JSON Tree Inspector, and Emacs Keymap

### Security & MCP Tool Protocol
- Added server-side MCP query result PII masking (`AgentPreferences::maskSensitiveResults`, `"MCP 查询结果自动脱敏敏感字段"` in MCP Settings, `quesail::agentResultData` masking with `"maskedColumns"`, applied across `quesail_query`, `quesail_sample`, and `quesail_select`).
- Completed MCP `ToolAnnotations` audit so read-only tools explicitly declare `"readOnlyHint"` / `"destructiveHint"` / `"openWorldHint"`.

### Workbench Productivity & UX Enhancements
- **Foreign-Key Jump Navigation (`DataPane` + `MainWindow`)**: Added context menu `"跳转到关联表 ..."` actions powered by `quesail::findOutgoingFkJumps`, emitting `foreignKeyJumpRequested` and opening/filtering the referenced table via `DataPane::applyInitialFilter`.
- **Interactive Row Height (`DataPane` & `ResultGrid`)**: Enabled draggable vertical header sizing (`QHeaderView::Interactive`, min `20px`) alongside `"自动调整行高"` and `"重置行高"` context actions.
- **Data Cell Commit Safety**: Hardened `CellDelegate` focus/mouse-press/double-click transitions so active cell edits commit reliably before switching cells instead of dropping drafts.
- **Table Designer Column Copy & Paste**: Added clipboard serialization/deserialization (`TablePane::serializeTableColumnsForClipboard`, `deserializeTableColumnsFromClipboard`) with case-insensitive name deduplication (`_copy`, `_copy_2`, ...) and `"复制字段"` / `"粘贴字段"` toolbar & menu actions.
- **Nested JSON Document Tree (`CellInspectorDrawer`)**: Added a bounded `"JSON 结构树"` tab (4096-node / 32-depth cap) with `"展开全部"`, `"折叠全部"`, `"复制节点值"`, and double-click copy for JSON objects and arrays.
- **Emacs Keymap Preset & Editor Navigation**: Added `KeymapPreset::Emacs` (conflict-free action bindings + `"Emacs"` option in `KeymapDialog`) and `SqlEditor::setEmacsKeybindingsEnabled` supporting `Ctrl+A/E/B/F/P/N/D/K`.

### Verification
- Expanded `WorkbenchRegressionTest` (`quesail-workbench-regression`) with automated tests covering all Sprint I features plus regression checks for interactive grid row height, `readTimeout = 0`, `EXISTS (SELECT ... FROM ...)` DB2 completion, MySQL index & charset-only `ALTER TABLE` DDL, and `DataPane` cell-switch commit.
