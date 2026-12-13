# Quesail 0.59.58

## UUID Formatting, Invisible Character Inspection, Hover Tooltips, Editor Import & Import Conflict Handling

### Result Grid & Table Data Browser (`ResultModel`, `ResultGrid`, `DataGridModel`, `DataPane`)
- **UUID Display Formatting (`RAW(16)` / `BINARY(16)`)**: Added `ResultModel::ColumnDisplayFormat::Uuid` and `ResultModel::formatUuidValue()` supporting 16-byte `QByteArray`, `QUuid`, `0x` / `\x` hex strings, and canonical lowercase hyphenated `8-4-4-4-12` formatting across both read-only query results and editable table data grids (`"UUID (RAW(16) / BINARY(16))"`), keeping raw underlying values untouched for edits and exports.
- **Zero-Width & Invisible Character Visualization**: Added `ResultModel::visualizeInvisibleChars()` and per-grid checkable `"显示零宽与不可见字符"` context actions revealing `U+200B`, `U+200C`, `U+200D`, `U+FEFF`, `U+2060`, `U+00AD`, `U+00A0`, `U+200E`, and `U+200F`.
- **Rich Hover Tooltips**: Added `ResultModel::formatHoverTooltip()` raising hover preview caps cleanly up to 4096 characters / 40 lines with full-length summary notes on truncation.

### Data Import Wizard, SQL Editor & Workspace Scripts
- **Duplicate-Conflict Ignore Mode**: Added `"冲突时忽略重复行"` in `ImportWizardDialog` supporting `INSERT IGNORE INTO` (MySQL / TiDB / Doris / StarRocks / OceanBase MySQL), `INSERT OR IGNORE INTO` (SQLite), and `ON CONFLICT DO NOTHING` (PostgreSQL / CockroachDB / YugabyteDB / OpenGauss / DuckDB) in both SQL preview and execution.
- **Empty-String Preservation Fix**: Fixed CSV/XLSX empty-cell handling (`streamCsvRows` & `normalizeImportValue`) so blank cells stay `""` (`''`) instead of becoming SQL `NULL` when empty-as-NULL is disabled.
- **Editor Right-Click Table Import & Multi-File SQL Open**: Added `"导入数据"` (`SqlEditor::objectImportRequested` -> `MainWindow::openImportWizardFor`) on table identifiers in SQL editors, and updated `MainWindow::openSqlFile()` to support opening multiple `.sql` files in one batch (up to 20 per selection).

### Regression Verification
- Expanded [workbench_regression_test.cpp](tests/workbench_regression_test.cpp) with Sprint J feature tests and regression checks covering PostgreSQL empty schema guards, MySQL/PostgreSQL parenthesized column quoting, missing SQLite file rejection, and searchable column header metadata (`57/57` CTest suites passing).
