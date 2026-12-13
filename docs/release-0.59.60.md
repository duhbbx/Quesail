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

### Cross-Database Migration Fixes & Sampled Verification Diagnostics
- **Preserve Source Identifier Case Across Task Execution & Re-scan**:
  - Fixed `runMigrationTaskInternal()` in [migration_engine.cpp](../src/core/migration_engine.cpp) where `options.identifierCasePolicy == IdentifierCasePolicy::Preserve` fell back to stale `plan.identifierCasePolicy` (which uppercased target object names such as `customers` -> `CUSTOMERS` on Dameng/Oracle/DB2) and fixed the `AllLive` re-scan check.
  - Updated `identifierCasePolicyFromKey()` default fallback to `IdentifierCasePolicy::Preserve`, restored `TableObject::originalName` when reverting to `Preserve`, clarified the `TargetDefault` dropdown text, and showed the active `标识命名策略` in the migration start confirmation dialog in [data_transfer_pane.cpp](../apps/desktop/data_transfer_pane.cpp).
- **Timestamp Fractional-Zero Normalization & Sampled Diff Inspector/Export**:
  - Updated `compareNormalizedVariants()` in [migration_engine.cpp](../src/core/migration_engine.cpp) with `normalizeTimestampLikeString()` so timestamps differing only by trailing fractional zeros (e.g. `2026-12-11 14:35:58` vs `2026-12-11 14:35:58.000000`) compare equal while real sub-second differences still trigger mismatches.
  - Extended `SampledDataDiff` ([migration_engine.hpp](../include/quesail/migration_engine.hpp) & [migration_task.cpp](../src/core/migration_task.cpp)) with `sourceTableName`, `targetSchema`, `sourceSampleSql`, `columnTypes` (source/target column names and data types), and `details` (`SampledDiffDetail` with per-column diff values and both `sourceLookupSql` and `targetLookupSql`), plus `exportSampledDataDiffReport()`.
  - Upgraded the `抽样数据比对` tab in [data_transfer_pane.cpp](../apps/desktop/data_transfer_pane.cpp) with a vertical splitter containing a read-only selectable detail panel (`transferVerifySampleDetail`) and action buttons to copy details (`复制差异详情`), export the selected table (`导出当前表差异`), or export all tables with diffs (`导出全部差异`).
- **Additional Migration Regression Tests**: Added `identifierCasePreserveOverridesStalePlanTargetDefault` and `sampledDiffDetailsTypesQueryAndExport` to [migration_v2_test.cpp](../tests/migration_v2_test.cpp).
