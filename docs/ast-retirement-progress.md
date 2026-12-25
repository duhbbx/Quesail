# SQL Legacy AST Retirement Progress

This document tracks the multi-phase retirement of the legacy `ASTContext` / `ExprKind` / `StmtKind` / `RoutineAst` structures in favor of lossless `CstEventStream` CSTs, zero-copy `SyntaxRef` views, `query_inspection` / IDE bridge metadata helpers, and direct `CST -> RelIR / RexIR` lowering.

## Delivered Milestones (Pushed to `origin/main`)

| Phase | Scope | Commit (`origin/main`) | Key Deliverable |
| --- | --- | --- | --- |
| Phase 0 | Unified CST event stream | `05b359369` | Unified `cst_parser_events.cpp` onto `CstEventStream -> buildGreenTreeFromEvents(...)` (0 `GreenNode::make` left) + live `SyntaxKind::Missing` emission |
| Phase 1A | `apps/desktop/` & `src/core/` | `e36fa53bd` | Added `query_inspection.{hpp,cpp}` (`quesail_sql_sema`), decoupled `editor_diagnostics.cpp` and 6 `src/core/` files, introduced `[16/16]` `scripts/check-legacy-ast-boundary.py` |
| Phase 1B | `RoutineCompilation::ast` readers | `dd6567cba` | Migrated `agent_review.cpp`, `query_analysis.cpp`, `worker_protocol.cpp`, `query_parameters.cpp`, `source_design.cpp` |
| Phase 1C | `quesail_sql_ide` decoupling | `79ce9e2cf`, `2bbf39580`, `4ccf0b20a` | Cleared 40/45 IDE files to 0 legacy AST refs; ratcheted remaining 5 files (`523 -> 315` refs) |
| Phase 2A | `mysql_routine_debugger.cpp` | `992548baa` | Added `MysqlDebugRoutinePlan` + `extractMysqlDebugRoutinePlan`; promoted `RoutineAst` & `RoutineCompilation::ast` outside `src/sql/` to **hard zero** |
| Phase 2B | Direct `CST -> RelIR / RexIR` | `15f822063` | Added `cst_to_rel.{hpp,cpp}` lowering `SELECT / FROM / JOIN / WHERE / GROUP BY / HAVING / DISTINCT / ORDER BY / LIMIT` directly from Green CST into `LogicalPlan` + `RexArena` with zero `ModelRef` fallback |
| Phase 3 | Zero-copy CST lint & optimizer gate | `df6add766` | Added `lint_cst_rules.{hpp,cpp}` (`select-star`, `dml-missing-where`, `cst-missing-syntax`, `order-by-without-limit`), cleared 5 optimizer files, sealed `src/sql/optimizer/` in `[16/16]` |
| Phase 4 | `ParserCheckpoint` RAII discipline | `abe61e282` | Added `ParserCstEventRecorder::checkpoint/rollback` + RAII `ParserCheckpoint`, migrated all 6 speculative/jump `cursor_ =` sites, locked naked `cursor_ =` at **hard zero** |
| Phase 5A | `model_expr_kind.hpp` & formatter bridge | `2d1d7d585` | Extracted standalone `model_expr_kind.hpp`, added `formatter_ast_hints.{hpp,cpp}`, cleared `cst_formatter_driver.cpp` (`44 -> 0`) |
| Phase 5B | Full `quesail_sql_ide` hard zero | `8c925ea3d` | Added `ide_outline_bridge.{hpp,cpp}` and `ide_routine_bridge.{hpp,cpp}`; cleared `outline.cpp`, `completion_provider_scope_symbols.cpp`, `symbol_info_routine.cpp`, `symbol_info_rename.cpp`; locked **45/45 `quesail_sql_ide` files at hard zero** |
| Phase 6 | Optimizer `RoutineAst` hard zero, sema `.ast` cleanup, CST query-graph & RelIR expansion | `dad286b84` | Moved CFG builder into `quesail_sql_sema` (`procedural_cfg_builder.cpp`), added `procedural_flow_view.{hpp,cpp}`, locked **`src/sql/optimizer/` `RoutineAst` at hard zero**, cleared `.ast` in `conversion.cpp` / `conversion_script.cpp` / `schema_migration_pipeline.cpp`, wired `lintSqlCst` into `SqlQueryGraph`, and expanded `CST -> RelIR` with `CASE`, `CAST`/`::`, `OVER(...)` (`RelKind::Window`), `WITH` CTEs, derived tables (`RelKind::Subquery`), and `UNION/INTERSECT/EXCEPT` (`RelKind::SetOperation`) |
| Phase 7 | Zero-copy typed CST views, direct `CST -> ModelProgram`, `model*.cpp` `.ast` hard zero | this commit | Expanded `include/quesail/sql/cst/zero_copy_ast.hpp` with DML/DDL/SetOp/Over/Subquery views and zero-copy `unquotedText()`, added `cst_model_lowering.{hpp,cpp}` + `cst_model_lowering_expr.cpp` (`quesail_sql_sema`, 0 `Dialect::`, 0 `ASTContext`) powering end-to-end `compileCstDirectToAnalyzedModel`, cleared all 53 direct `.ast`/`ASTContext` calls in `model*.cpp` via `model_syntax_bridge.{hpp,cpp}`, and locked `model*.cpp` + `model_internal.hpp` at **hard zero** in `[16/16]` |

## Current Verified Gate Metrics (`scripts/check-legacy-ast-boundary.py`, `[16/16]`)

| Layer / Metric | Before | Current | Gate Mode |
| --- | ---: | ---: | --- |
| `apps/`, `src/core/`, `src/drivers/`, non-SQL `include/quesail/` raw AST & `RoutineAst` | > 50 refs | **0** | Hard zero |
| `quesail_sql_ide` legacy AST refs (45 files) | 23 files / 523 refs | **0** (45/45 at 0) | Hard zero |
| `src/sql/optimizer/` & `include/quesail/sql/optimizer/` raw `ast_*.hpp`, `ASTContext`, `StmtKind`, `Compilation::ast` | unguarded | **0** | Hard zero |
| `src/sql/optimizer/` `RoutineAst` / `rc.ast` refs | 4 files / 68 refs | **0** | Hard zero |
| `src/sql/compiler/` naked `Parser::cursor_ =` assignments outside core primitives | 6 speculative/jump sites | **0** | Hard zero |
| `src/sql/compiler/model*.cpp` & `model_internal.hpp` direct `ASTContext` / `.ast` refs (excl. `model_syntax_bridge`) | 8 files / 53 refs | **0** | Hard zero |
| `src/sql/optimizer/` `ModelExpression::kind` (`ExprKind` enum in `model_expr_kind.hpp`) | 34 files / 769 refs | **29 files / 762 refs** (30 / 769 incl. `origin/main` `lint_doris.cpp`) | Ratchet baseline |

## New CST-Native & Bridge Subsystems

- `include/quesail/sql/compiler/model_expr_kind.hpp`: standalone `ExprKind` enum decoupled from legacy `ast_expr.hpp`.
- `include/quesail/sql/compiler/query_inspection.hpp` + `src/sql/compiler/query_inspection.cpp`: dialect-neutral (`0` `Dialect::` refs) read-only inspection API for desktop/core/sema/optimizer callers.
- `include/quesail/sql/compiler/formatter_ast_hints.hpp` + `src/sql/compiler/formatter_ast_hints.cpp`: read-only formatter hint adapter (`quesail_sql_sema`, `0` `Dialect::` refs).
- `include/quesail/sql/compiler/ide_outline_bridge.hpp` + `src/sql/compiler/ide_outline_bridge.cpp`: read-only outline adapter (`quesail_sql_sema`, `0` `Dialect::` refs).
- `include/quesail/sql/compiler/ide_routine_bridge.hpp` + `src/sql/compiler/ide_routine_bridge.cpp`: read-only routine/scope/symbol adapter for completion & rename (`quesail_sql_sema`, `0` `Dialect::` refs).
- `src/sql/compiler/procedural_cfg_builder.cpp` + `include/quesail/sql/compiler/procedural_flow_view.hpp` + `src/sql/compiler/procedural_flow_view.cpp`: procedural CFG builder and flow DTO decoupled from `src/sql/optimizer/` (`quesail_sql_sema`, `0` `Dialect::` refs).
- `include/quesail/sql/optimizer/cst_to_rel.hpp` + `src/sql/optimizer/cst_to_rel_internal.hpp` + `src/sql/optimizer/cst_to_rel_expr.cpp` + `src/sql/optimizer/cst_to_rel.cpp`: direct zero-copy `CST -> RelNode + RexArena` lowering engine (`quesail_sql_ir`, `0` `Dialect::` refs) supporting `SELECT/FROM/JOIN/WHERE/GROUP BY/HAVING/DISTINCT/ORDER BY/LIMIT`, `CASE`, `CAST`/`::`, `OVER(...)` windows, `WITH` CTEs, derived tables, and `UNION/INTERSECT/EXCEPT`.
- `include/quesail/sql/optimizer/lint_cst_rules.hpp` + `src/sql/optimizer/lint_cst_rules.cpp`: zero-copy CST syntax lint rules (`quesail_sql_lint`, `0` `Dialect::` refs) wired into `SqlQueryGraph::cstDiagnostics(...)` and incomplete-SQL `analyzeScriptContext(...)`.
- `include/quesail/sql/compiler/cst_model_lowering.hpp` + `src/sql/compiler/cst_model_lowering_internal.hpp` + `src/sql/compiler/cst_model_lowering_expr.cpp` + `src/sql/compiler/cst_model_lowering.cpp`: direct zero-copy `CST -> ModelProgram` lowering engine (`quesail_sql_sema`, `0` `Dialect::` refs, `0` `ASTContext`) supporting `SELECT` (`WITH` CTEs, `FROM`/`JOIN`, `WHERE`, `GROUP BY`, `HAVING`, `ORDER BY`, `LIMIT`/`OFFSET`/`FETCH`, `DISTINCT`, `UNION`/`INTERSECT`/`EXCEPT`), rich expressions (`CASE`, `CAST`/`::`, `OVER(...)`, `IN`, `BETWEEN`, `IS NULL`, `EXISTS`, scalar subqueries), DML (`INSERT`, `UPDATE`, `DELETE` with `RETURNING`), `CREATE TABLE`, and `Transaction` scripts.
- `src/sql/compiler/model_syntax_bridge.hpp` + `src/sql/compiler/model_syntax_bridge.cpp`: narrow read-only bridge isolating all 8 `model*.cpp` files from direct `Compilation::ast` / `ASTContext` access (`quesail_sql_sema`, `0` `Dialect::` refs).
- `ParserCheckpoint` (`src/sql/compiler/parser_hooks.hpp`, `src/sql/compiler/parser.cpp`) + `ParserCstEventRecorder::checkpoint/rollback` (`include/quesail/sql/cst/parser_events.hpp`): transactional parser backtracking synchronized with CST event emission.

## Remaining Long-Term Scope (Phase 8)

1. **Phase 8 (Retire `ASTContext` & `SelectStatement` in parser core & 75 dialect frontends)**: switch the main parser core (59 files) and `src/sql/compiler/frontends/*.cpp` (75 files) by dialect family to pure `CstEventStream` emission, retire the remaining `SelectStatement` inputs behind `model_syntax_bridge`, then delete `Compilation::ast` and the 10 legacy `ast*.hpp` headers (~6,687 lines).
