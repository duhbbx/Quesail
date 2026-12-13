# Quesail 0.59.56

## Workbench Performance, Security, Dialect & Productivity Enhancements

### Performance Optimizations
- Optimized `ResultModel` hot paths, selection debounce on large SQL scripts, XLSX workbook pre-sizing and XML generation, SQL batch execution progress reporting, and bounded catalog row-count fan-out.

### Connections, Authentication & Team Sync
- Wired cloud authentication providers (including Kerberos GSSAPI & external secret references), Snowflake external browser SSO / key-pair authentication, and application-level network proxy configuration (`supportsConnectionProxy`, `validateConnectionProxy`).
- Added MySQL `clientTextEncoding` override for character-set decoding, WSL SQLite path normalization (`wsl://` / `\\wsl$\`), and remote WebDAV (Basic/TLS) and S3-compatible (SigV4) Team Sync storage backends without persisting credentials in shared bundles.

### SQL Editor, Navigation & Global Quick Jump
- Added `quesail::sql::lex`-based `sql_editor_helpers` for exact UTF-8/UTF-16 offsets, `INSERT` column-value pair highlights, `Ctrl/Cmd+Click` table/view navigation, hover DDL preview, and space-triggered `SELECT` / `UPDATE SET` column completion.
- Added SQL editor right-click `"浏览表数据"` and `"查看表结构"` navigation actions, external `.sql` script metadata context synchronization via `QueryPane::scriptLoaded`, and acronym/subsequence fuzzy object matching (`quesail::fuzzyMatchObjectName`) in navigation search.
- Added `QuickJumpDialog` (`Ctrl+K` / `Cmd+K`, `"快速跳转"`) with scope chips (`全部` / `标签页` / `连接` / `表` / `视图` / `程序`), fuzzy ranking, and keyboard navigation.
- Added navigation favorites, hidden table prefix filters, compact row-count badges, default primary-key descending sort, quick clone defaults, and configurable catalog object limits (`100..50000`).

### Grid, Data Transfer, Schema & Dialect Tooling
- Added AI sampling temperature configuration, one-click cell quick-filter (`NotEquals`), matching-cell highlight synced with cursor selection, local/UTC Unix timestamp formatting, and column comments in grid headers & 4-column `CellInspectorDrawer`.
- Added DDL safety guard (`Allow` / `Confirm` / `Block` + per-connection `restrictDdl`), minimal SQL identifier quoting, session `DataPane` filter/sort persistence, column rename mapping & wide-table search in data transfer, async trigger enable/disable toggles, and package/routine subprogram outline jump.
- Added `"SQL 预览"` tab (`buildInsertPreviewSql`, `"复制 SQL"`, `"在新建查询中打开"`) in `ImportWizardDialog`.
- Preserved Dameng `VARCHAR(N CHAR)`/`BYTE` metadata & Oracle `ROWID`/PK checks, added Dameng `SYS.ALL_COL_COMMENTS` column comments, and added Oracle / Dameng / OceanBase Oracle compile diagnostics (`ALL_ERRORS` / `USER_ERRORS`, `SourcePane::showCompileErrors`).

### Verification
- Added `WorkbenchRegressionTest` (`quesail-workbench-regression`) covering all Sprint A–H features and verified `ctest --output-on-failure` across all 57 test suites.
