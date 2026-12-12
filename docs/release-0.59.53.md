# Quesail 0.59.53 Release Notes

## Highlights

- **Pro SDK SQL Compiler & Dialect IR Relocation**
  - Consolidated the full SQL grammar compiler (`pro/sql/compiler`), IR & Calcite-style optimizer (`pro/sql/optimizer`), cross-dialect DDL translation engine (`pro/sql/migration_ir.cpp`), independent `quesail-sql` CLI (`pro/tools/sql_cli`), and compiler/optimizer test suites (`pro/tests/sql`) into `pro/`.
  - Kept lightweight lexical highlighting and statement splitting (`src/sql/lexer.cpp`, `src/sql/script.cpp`, `include/quesail/sql.hpp`) in the open-source layer and updated `QuesailProSdk.cmake`, `release-pro-sdk.yml`, and `sync-public-mirror.sh` to match.

- **7-Stage Dependency-Ordered Cross-Database Migration**
  - Split migration planning, UI navigation, preview, live execution tracking, and final reports into 7 dependency-ordered stages:
    1. **Sequences & Custom Types** (`序列与自定义类型`)
    2. **Tables & Primary Keys** (`基础表结构与主键`)
    3. **Table Data** (`表数据批量迁移`)
    4. **Foreign Keys & Secondary Indexes / Constraints** (`外键约束与二级索引`)
    5. **Views & Materialized Views** (`视图与物化视图`)
    6. **Functions, Procedures & Packages** (`函数、存储过程与程序包`)
    7. **Triggers & DBLinks** (`触发器与 DBLink`)
  - Object selection tree, SQL preview list, live execution monitor, and Page 5 report overview display every table's sub-items (data transfer row, secondary indexes, CHECK/UNIQUE constraints, foreign keys) individually with explicit stage labels.

- **SQL Preview, Diff Rendering, Case Policy & Diagnostic Fixes**
  - **Page 3 Target DDL & False Manual-Edit Fix**: Blocked `targetDdlEditor_` signals and set the programmatic-update guard before dialect rehighlighting in `refreshSqlAndDiffPreview()`, and added a content-equality guard in `onTargetDdlEdited()`, fixing frozen target DDL views and spurious `已人工编辑` flags when switching objects.
  - **Diff Highlight Gap Fix**: Filled CJK extra-descent gaps beneath `FullWidthSelection` diff highlights in `SqlTextView::paintEvent()` and ordered current-line highlights before diff highlights in `SqlEditor::updateEditorSelections()`.
  - **Page 5 Full Object Visibility & State Normalization**: Isolated `targetObjectExists()` / `dropObject()` failures inside per-object handlers and ensured every Stage 1–7 item appears in `report.objects` with normalized final status (never missing or stuck in `迁移中`).
  - **Default Preserve Case Policy**: Changed default `IdentifierCasePolicy` to `Preserve` (`保持源库原样`) across plan, execution options, task persistence, and UI selector so mixed-case object names are not unexpectedly uppercased.
  - **One-Click Diagnostic Copy**: Added `复制完整诊断` / `复制 DDL 与原因` buttons on Page 3 preview, Page 5 object overview, and Page 5 pending error queue to copy Source DDL, Target DDL, stage/status metadata, and failure/warning reasons together.
