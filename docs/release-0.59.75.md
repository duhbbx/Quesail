# Quesail 0.59.75 Release Notes

## New Features

1. **Cell-Level & Multi-Cell Undo for Uncommitted Data Edits**
   - Added `DataGridModel::isCellModified`, `restoreCell`, `restoreCells`, and `appendDataEditActions` so users can revert individual cells or multi-cell selections back to their pre-edit values before committing.

2. **Persistent Table Data Filter History**
   - Added `DataPane::FilterHistoryEntry`, `loadFilterHistory`, `recordFilterHistory`, `clearFilterHistory`, and the `filterHistory_` toolbar menu to recall, re-apply, and clear recent table filter expressions per connection and table.

3. **Safer Schema Compare Default Selection for Target-Only Objects**
   - Added `SchemaComparePane::defaultCheckedForDiff` so destructive `OnlyInTarget` drops are unchecked by default with an explanatory warning tooltip.

4. **MySQL / TDSQL / TiDB / OceanBase Partition Metadata**
   - Added `mysqlPartitionMetadataSql` and `readMySqlPartitionDetails` to surface partition method, subpartition strategy, boundaries, tablespace, and estimated row counts in `readTableDetails`.

5. **Nacos Configuration Rename**
   - Added `NacosRequest::targetGroup` and `targetDataId`, `buildNacosRenamePlan`, `HttpServicesDatabase::renameConfig` (with target conflict detection), plus editor and navigation actions for renaming Nacos configurations safely.

6. **Multi-Table Batch Excel (`.xlsx`) Workbook Export**
   - Added `NamedQueryResult`, `sanitizeXlsxSheetName`, and `exportMultiTableXlsxFile` to export multiple query results or tables into distinct, valid worksheets within a single `.xlsx` workbook.

## Bug Fixes & Compatibility

7. **Oracle 10g `ALL_ARGUMENTS.DEFAULTED` Compatibility**
   - Added `oracleRoutineMetadataSql`, `oracleParameterMetadataSql`, and `oracleCatalogParametersSql` with Oracle `< 11` version detection and `ORA-00904`/`DEFAULTED` query fallback so routine metadata inspection succeeds on older Oracle servers.

8. **MariaDB `DEFAULT NULL` Quoting Normalization**
   - Added `normalizeMariaDbColumnDefault` across table design and schema compare so unquoted `DEFAULT NULL` clauses are preserved without turning into literal `DEFAULT 'NULL'`.

9. **MySQL Expired Password Diagnostics & Change SQL**
   - Added `isMySqlExpiredPasswordError` (`ERROR 1820 / 1862`) and `mysqlChangeExpiredPasswordSql` to surface actionable diagnostics and password-update statements when connecting with an expired MySQL password.

10. **Oracle Routine `INVALID` Compile Status Detail**
    - Added `formatOracleObjectStatusDetail` and `ALL_OBJECTS.STATUS` inspection for Oracle `functions` and `procedures` so invalid routines display compile status details in the catalog.

11. **SQL Server Routine & View Line-Ending Normalization**
    - Added `normalizeSqlServerSourceLineEndings` and `sqlSourceEquivalentIgnoringLineEndings` in `applySourceChanges` to avoid spurious diffs or save failures caused solely by CRLF/LF differences on SQL Server.

12. **PostgreSQL Logical SQL Export for Sequences, Views, and Functions**
    - Added `PostgresLogicalExportOptions`, `buildPostgresSequenceDdl`, and `exportPostgresSchemaObjectsSql` for exporting sequences, views, and functions cleanly as logical SQL.
