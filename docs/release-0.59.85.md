# Quesail 0.59.85 Release Notes

## Highlights

- **Live Script & Trigger Editor Diagnostics + Metadata Wiring (P0)**:
  - Added live diagnostic status bars (`sourceSqlCheckStatus` and `tableTriggerCheckStatus`) to `SourcePane` and `TablePane::triggerSql`, matching `QueryPane` diagnostics tinting and first-error hover tooltips.
  - Debounced `SourcePane::refreshModifiedLineHighlights()` (`200ms`) so diff gutter updates no longer run per keystroke on large routines/views, and refreshed `setDatabaseContext()` when `SourcePane::acceptDefinition()` changes database or schema.
  - Wired `MetadataController` to push metadata snapshots to both `PackageSplitPane` (`spec->editor` and `body->editor`) and `TablePane` base trigger metadata (`setBaseMetadataSnapshot()`), preserving sibling schema tables/views when editing draft table triggers.
  - Relaxed `editor_diagnostics.cpp`, `editor_completion.cpp`, and `metadata_catalog.cpp` snapshot driver checks for Generic JDBC connections (`quesail::isGenericJdbc`) and included `AmbiguousColumn`, `RoutineArgumentCount`, and `RoutineArgumentName` diagnostics in script-branch metadata marks.
- **Expanded Trigger & Package Compiler Support Across Dialects (P1)**:
  - Enabled `CREATE [OR REPLACE] [EDITIONABLE | NONEDITIONABLE] TRIGGER` parsing, missing table/column diagnostics, `WHEN`/`REFERENCING` handling, and `:NEW.`/`:OLD.` column completion across Oracle, OceanBase Oracle, YashanDB, Oscar, SunDB, and XuguDB.
  - Added T-SQL `CREATE [OR ALTER] TRIGGER` and `ALTER TRIGGER` routine parsing (both `BEGIN ... END` and bare multi-statement batches terminated by `GO`), missing-table/column diagnostics, and `inserted`/`deleted` rowset table & column completion.
  - Enabled `SqlFeature::RoutineSqlBody` for YashanDB, Oscar, SunDB, and XuguDB; relaxed MySQL extension trigger body checks (`GreatSQL`, `PolarDB MySQL`, `MariaDB Oracle`, etc.); and added `CREATE [OR REPLACE] PACKAGE` / `PACKAGE BODY` support for MariaDB Oracle mode, OpenGauss, MogDB, and Kingbase (`postgresPackages`).
  - Added automated test suite `tests/script_editor_p0_p1_test.cpp`.
- **AI Architectural Degraded Rewrite & Failure Root-Cause Propagation**:
  - Updated Migration AI prompts (`[架构降级参考改写协议]`) and response parsing (`degraded_rewrite`, `semantic_tradeoffs`) so non-1:1 routines/triggers produce compilable engineering reference rewrites marked with semantic tradeoff warnings instead of empty comment stubs.
  - Added offline deterministic architectural degraded-rewrite generation for SQL Server → DM8/Oracle patterns (including TVP `READONLY` / `SCOPE_IDENTITY()` / `TRY...CATCH` procedures and statement-level `INSERTED`/`DELETED` + `FOR JSON PATH` audit triggers), passing DM8 local compiler validation while remaining `autoExecuteEligible = false`.
  - Classified and surfaced explicit AI failure root causes (`unconfigured`, `budget_exhausted`, `llm_error`, `parse_error`, `empty_or_comment_only`, `guard_blocked`) across `proposeMigrationObjectFix`, `runAdversarialPackageOrRoutineMigration`, `runMultiAgentParallelRepair`, `preConvertManualObjectsWithAi`, and `exportFailedObjectsSql` (`-- [AI 转换 / 精修诊断]`).
