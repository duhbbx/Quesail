# Quesail 0.59.67 Release Notes

## Migration Preview & SQL Diagnostics Fixes
- **Per-object AI suggestion isolation**: Switching objects in the migration SQL preview panel now clears or restores each object's own AI dialect conversion suggestion (`aiSuggestionsByKey_`), resets the confidence badge, risk summary, and semantic change list when selecting an unanalyzed object, and ignores stale asynchronous AI responses if the user has already switched to another object or task.
- **Clustered / Nonclustered Columnstore index classification**: Updated `unsupportedIndexMigration()` to check `COLUMNSTORE` before `INCLUDE` / `referenceColumns`, preventing SQL Server Clustered Columnstore Indexes (whose columns are reported with `is_included_column = 1` in `sys.index_columns`) from being mislabeled as regular `INCLUDE` covering indexes.
- **Source DDL fallback for protected indexes**: Added `renderSourceIndexFallbackSql()` when rebuilding split table sub-objects so SQL Server `COLUMNSTORE`, `INCLUDE`, and filtered indexes render their source `CREATE ... INDEX` DDL in the preview editor and pass complete DDL context to AI suggestions instead of appearing blank.
