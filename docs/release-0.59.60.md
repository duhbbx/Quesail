# Quesail 0.59.60

## Source Local Export, Multi-Column ALTER Copy, Connection Tab Prefix, Execution Plan Colors & F12 Definition Jump

### Object Source & Table Designer (`SourcePane`, `TablePane`)
- **Save Source Definition to Local File**: Added `"保存到本地"` (`SourcePane::saveSourceToLocalFile()` and `SourcePane::suggestedLocalSqlFilename()`) for procedures, functions, views, triggers, packages, and package bodies (automatically suffixing package bodies with `_body.sql`).
- **Multi-Column Copy as `ALTER TABLE` SQL**: Added `TablePane::buildColumnsAlterSql()`, `TablePane::copySelectedColumnsAsAlterSql()`, and the right-click `"复制为 SQL ALTER"` action generating multi-column DDL across MySQL / OceanBase, Oracle / Dameng, PostgreSQL, and SQL Server.

### Workspace Tabs, Execution Plans & SQL Editor (`WorkspaceTabs`, `EstimatedPlanView`, `SqlEditor`)
- **Connection Name Prefix for Workspace Tabs**: Added `WorkspaceTabSettings::showConnectionPrefix` (`"页签显示连接名称前缀"` in settings), live prefixing (`connectionName · tabTitle`) without double-prefixing, and persistent settings serialization.
- **Execution Plan Risk & Cost Highlighting**: Added `EstimatedPlanView::classifyPlanNode()`, `severityForeground()`, and `severityBackground()` to color-code full table/sequence scans and high-cost bottlenecks (`Danger`), sorts/hash/nested-loop joins (`Warning`), and index/rowid lookups (`Good`) in both tree and flat plan views.
- **`F12` Object Definition Jump**: Added `SqlEditor::triggerDefinitionJump()` bound to `F12` (working on cursor position or selection across editable and read-only SQL views) and displayed `F12` on the `"查看表结构"` context menu item.

### Regression Verification
- Expanded [workbench_regression_test.cpp](../tests/workbench_regression_test.cpp) with Sprint L feature coverage and regression tests verifying Oracle sequence drop actions, Oracle case-insensitive column matching in cached query filtering and `ResultModel`, and TDengine `INTERVAL(1m)` script splitting & SQL formatting (`57/57` CTest suites passing).
