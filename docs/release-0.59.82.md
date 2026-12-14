# Quesail 0.59.82 Release Notes

## Highlights

- **Parallel Migration + Background AI Conversion**:
  - Instead of blocking S4 start until every high-risk routine/trigger finishes AI conversion, `DataTransferPane::startMigration` now spawns background AI pre-conversion concurrently with Stages 1–5 (sequences/types, tables/primary keys, table data, foreign keys/indexes).
  - Added `MigrationExecutionOptions::prepareObjectBeforeExecute` and `alignSingleObjectIdentifierCaseAndSchema(...)` so each `ManualRequired` object joins just-in-time right before its own execution slot in Stage 5/6/7, with stage-ordered scheduling (`preConvertManualObjectsWithAi`) and thread-safe memory/plan merging.

- **Restored Live SQL Editor & Dameng Diagnostics**:
  - Removed the Dameng live-diagnostic bypass in `editor_diagnostics.cpp` so Dameng SQL queries and scripts receive real-time syntax/semantic error underlines and hover diagnostic cards using `DamengParser` (deadline increased to 250 ms).
  - Prevented consecutive keystrokes in `SqlDiagnosticController::invalidate()` from repeatedly wiping status with `"等待检查…"` notifications, tinted `sqlCheckStatus` red/amber on errors/warnings, and enabled live target-dialect diagnostics in `DataTransferPane`'s target DDL and pending-fix SQL editors.

- **SQL Editor Typing & Rendering Performance**:
  - Added fast-path short-circuiting and statement-window slicing (`16 KiB` local statement window) to `findInsertColumnValuePair`, plus per-document cached `INSERT` presence scanning (`insertKeywordScanDirty_`) in `SqlEditor::updateEditorSelections()` to avoid full-document `toPlainText()` scans on every cursor move.
  - Eliminated redundant full-document `rehighlight()` on unchanged dialect updates, replaced per-token `QString` allocations inside `highlightSqlBlock()` with byte/UTF-16 counting, preserved existing fold markers across debounce in `SqlTextView::invalidateFolds()`, reduced redundant tab-bar relayouts and status label updates, and hoisted `fullWidthExtras` filtering out of the `SqlTextView::paintEvent()` block loop.
