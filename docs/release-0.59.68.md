# Quesail 0.59.68 Release Notes

## Unified IndexIR Storage Semantics & 5-Level Conversion Grading
- **SQL Server `is_included_column` distinction**: Updated `readTableDetails` to treat `sys.index_columns.is_included_column = 1` on `COLUMNSTORE` indexes as columnstore table columns rather than B-Tree `INCLUDE` covering columns.
- **Unified physical storage `IndexIR`**: Added `IndexStorageType` (`BTree`, `Hash`, `Bitmap`, `ColumnStore`, `Spatial`, `FullText`) and `evaluateIndexMigration()` with target database capability matching across all 5 conversion levels (`Equivalent`, `Compatible`, `Degradable`, `Skippable`, `ManualRequired`).
- **Skippable & degradable index execution**:
  - Unsupported physical-storage indexes (such as SQL Server `CLUSTERED COLUMNSTORE` on Dameng DM8) are graded as `Skippable` (`🟡 已跳过 · 物理存储能力不兼容`), skipped with structured reason/impact/recommendation instead of counted as failures, and never pushed to AI to force SQL generation.
  - Degradable indexes (`INCLUDE` covering indexes, `HASH`, or `BITMAP` on targets without native support) remain skipped until the user clicks `采用降级方案` in the preview toolbar.
  - Hardened `splitExecutableStatements()` and `executeSingleObjectDdl()` with lexical checks (`hasExecutableSqlTokens`) so comment-only SQL can never be executed against a target database.
- **Structured report card & detail view**: `DataTransferPane` and `buildMigrationReportAnalysis()` display the structured `🟡 已跳过 · <类别>` diagnostic card and add a low-severity physical storage compatibility summary to migration reports.
