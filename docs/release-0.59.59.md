# Quesail 0.59.59

## Cross-Database Migration Failed-Object Diagnostic Export

- **Rich Failed-Object SQL Export (Single & Batch)**: Upgraded `quesail::exportFailedObjectsSql()` (`FailedObjectExportContext`) and `DataTransferPane` Result/Pending Queue actions so users can export either a single selected failed/warning object (**导出当前失败**) or all failed objects (**导出全部失败**).
- **Complete Context Per Exported Object**: Every exported entry now includes:
  - Source database kind & server version and target database kind & server version (collected live in `collectTargetPortrait()` / `runMigrationTask()` and persisted on `TargetDatabasePortrait` and `MigrationTaskReport`).
  - Object kind & dependency stage.
  - Full source DDL, with automatic parent object identification (`所属父对象`) and parent DDL listing (`[父对象源库 DDL]`) whenever the failed object (e.g., foreign key, index, constraint, or table data row) lacks an independent source DDL.
  - Explicit target DDL conversion classification (`不能转换` / `转换失败` / `转换告警`) with conversion notes and raw target execution error details.
  - The target DDL / SQL statement to be executed (alongside the actually attempted statement if different).
- **Synchronized UI Diagnostic Views**: Aligned `Pending Error Queue` inspection headers, parent-DDL fallback display, and one-click diagnostic clipboard bundles with the exported format.
