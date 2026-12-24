# SQL Legacy AST Retirement Progress

This document tracks the multi-phase retirement of the legacy `ASTContext` / `ExprKind` / `StmtKind` / `RoutineAst` structures in favor of lossless `CstEventStream` CSTs, zero-copy `SyntaxRef` views, `query_inspection` metadata helpers, and direct `CST -> RelIR / RexIR` lowering.

## Delivered Milestones (Pushed to `origin/main`)

| Phase | Scope | Commit (`origin/main`) | Key Deliverable |
| --- | --- | --- | --- |
| Phase 0 | Unified CST event stream | `05b359369` | Unified `cst_parser_events.cpp` onto `CstEventStream -> buildGreenTreeFromEvents(...)` (0 `GreenNode::make` left) + live `SyntaxKind::Missing` emission |
| Phase 1A | `apps/desktop/` & `src/core/` | `e36fa53bd` | Added `query_inspection.{hpp,cpp}` (`quesail_sql_sema`), decoupled `editor_diagnostics.cpp` and 6 `src/core/` files, introduced `[16/16]` `scripts/check-legacy-ast-boundary.py` |
| Phase 1B | `RoutineCompilation::ast` readers | `dd6567cba` | Migrated `agent_review.cpp`, `query_analysis.cpp`, `worker_protocol.cpp`, `query_parameters.cpp`, `source_design.cpp` |
| Phase 1C | `quesail_sql_ide` decoupling | `79ce9e2cf`, `2bbf39580`, `4ccf0b20a` | Cleared 40/45 IDE files to 0 legacy AST refs; ratcheted remaining 5 files (`523 -> 315` refs) |
| Phase 2A | `mysql_routine_debugger.cpp` | `992548baa` | Added `MysqlDebugRoutinePlan` + `extractMysqlDebugRoutinePlan`; promoted `RoutineAst` & `RoutineCompilation::ast` outside `src/sql/` to **hard zero** |
| Phase 2B | Direct `CST -> RelIR / RexIR` | `15f822063` | Added `cst_to_rel.{hpp,cpp}` lowering `SELECT / FROM / JOIN / WHERE / GROUP BY / HAVING / DISTINCT / ORDER BY / LIMIT` directly from Green CST into `LogicalPlan` + `RexArena` with zero `ModelRef` fallback |
| Phase 3 | Zero-copy CST lint & optimizer gate | `df6add766` | Added `lint_cst_rules.{hpp,cpp}` (`select-star`, `dml-missing-where`, `cst-missing-syntax`, `order-by-without-limit`), cleared 5 optimizer files (`compilation_cache.cpp`, `lint_custom_rules.cpp`, `rewrite_rule_dsl.cpp`, `equivalence_verifier.cpp`, `virtual_index_advisor.cpp`), sealed `src/sql/optimizer/` in `[16/16]` |
| Phase 4 | `ParserCheckpoint` RAII discipline | this commit | Added `ParserCstEventRecorder::checkpoint/rollback` + RAII `ParserCheckpoint`, migrated all 6 speculative/jump `cursor_ =` sites (`ddl.cpp`, `clickhouse.cpp`, `oracle.cpp`, `dameng.cpp`, `drill.cpp`, `mysql.cpp`), locked naked `cursor_ =` at **hard zero** |

## Current Verified Gate Metrics (`scripts/check-legacy-ast-boundary.py`, `[16/16]`)

| Layer / Metric | Before | Current | Gate Mode |
| --- | ---: | ---: | --- |
| `apps/`, `src/core/`, `src/drivers/`, non-SQL `include/quesail/` raw AST & `RoutineAst` | > 50 refs | **0** | Hard zero |
| `src/sql/optimizer/` & `include/quesail/sql/optimizer/` raw `ast_*.hpp`, `ASTContext`, `StmtKind`, `Compilation::ast` | unguarded | **0** | Hard zero |
| `src/sql/compiler/` naked `Parser::cursor_ =` assignments outside core primitives | 6 speculative/jump sites | **0** | Hard zero |
| `quesail_sql_ide` legacy AST refs (45 files) | 23 files / 523 refs | **5 files / 315 refs** (40/45 at 0) | Ratchet baseline |
| `src/sql/optimizer/` `RoutineAst` / `rc.ast` refs | 4 files / 68 refs | **3 files / 65 refs** | Ratchet baseline |
| `src/sql/optimizer/` `ExprKind` refs | 34 files / 769 refs | **30 files / 763 refs** (31 / 770 incl. `origin/main` `lint_doris.cpp`) | Ratchet baseline |

## New CST-Native Subsystems

- `include/quesail/sql/compiler/query_inspection.hpp` + `src/sql/compiler/query_inspection.cpp`: dialect-neutral (`0` `Dialect::` refs) read-only inspection API for desktop/core/optimizer callers.
- `include/quesail/sql/optimizer/cst_to_rel.hpp` + `src/sql/optimizer/cst_to_rel.cpp`: direct zero-copy `CST -> RelNode + RexArena` lowering engine (`quesail_sql_ir`, `0` `Dialect::` refs).
- `include/quesail/sql/optimizer/lint_cst_rules.hpp` + `src/sql/optimizer/lint_cst_rules.cpp`: zero-copy CST syntax lint rules (`quesail_sql_lint`, `0` `Dialect::` refs) with inline suppression support.
- `ParserCheckpoint` (`src/sql/compiler/parser_hooks.hpp`, `src/sql/compiler/parser.cpp`) + `ParserCstEventRecorder::checkpoint/rollback` (`include/quesail/sql/cst/parser_events.hpp`): transactional parser backtracking synchronized with CST event emission.

## Honest Remaining Long-Term Scope

The following items are intentionally NOT claimed as complete and remain multi-month incremental migrations:

1. **5 deep `quesail_sql_ide` files (315 refs)**: `symbol_info_rename.cpp` (108), `symbol_info_routine.cpp` (63), `outline.cpp` (57), `cst_formatter_driver.cpp` (44), `completion_provider_scope_symbols.cpp` (43).
2. **3 procedural `src/sql/optimizer/` files (65 `RoutineAst` refs)**: `procedural_flow.cpp`, `procedural_ir.cpp`, `procedural_advanced_analysis.cpp`.
3. **30 `src/sql/optimizer/` files (763 `ExprKind` refs)**: deep `ModelExpression` consumers inside `hep*.cpp`, `memo*.cpp`, `interpreter*.cpp`, `lint.cpp`, and `ir_rel_to_sql*.cpp`.
4. **Full deletion of the 10 legacy `ast_*.hpp` headers** across 232 `src/sql/compiler/` files and 82 dialect frontends: requires migrating semantic binding, type inference, and conversion directly onto CST/typed-HIR or `ModelProgram`.
