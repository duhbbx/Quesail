# SQL Platform v11 Roadmap (Phases 55–58)

Building on v10 (Phases 52–54), v11 unifies completion, structural refactoring, and cross-dialect procedural/schema migration onto shared compiler foundations (`ScopeResolver`, single-source error-recovering CST, `CstEditor`, and `CanonicalRoutine`).

## Phase 55 — Fake-Identifier CST `CompletionContext`, Unified `ScopeResolver` & `ExpectedType` Ranking
- Add `include/quesail/sql/compiler/scope_resolver.hpp` and `src/sql/compiler/scope_resolver.cpp`:
  - `resolveLexicalScopeAt(...)`: collects visible symbols innermost-to-outermost across query projections/aliases, `FROM`/`JOIN`/derived tables, `WITH` CTEs, outer correlated queries, and procedural routine scopes (parameters, local `DECLARE` variables, cursors, loop records, `:NEW`/`:OLD`).
  - `analyzeCompletionContext(...)`: injects a fake identifier (`__qs_cursor__`) at cursor and walks single-source CST `SyntaxKind` ancestors to classify clause context, infer comparison/assignment/argument `ExpectedType`, and compute `ForeignKeyJoinHint` suggestions (explicit catalog FKs + inferred name/type matches).
- Wire `ScopeResolver` procedural symbols, `ExpectedType` priority affinity boost, and FK-aware multi-table `JOIN ... ON` suggestions into `src/sql/compiler/completion.cpp` and `src/sql/compiler/completion_ddl.cpp`.
- Add dedicated test binary `quesail-sql-scope-resolver` (`tests/sql/scope_resolver_test.cpp`) plus completion regressions in `tests/sql/completion_test.cpp`.

## Phase 56 — Unified `RefactoringEngine` (Query Refactorings + Safe Cross-Object Rename + Conflict Checker)
- Add `include/quesail/sql/compiler/refactoring_engine.hpp` and `src/sql/compiler/refactoring_engine.cpp`:
  - `discoverRefactorings(...)` & `planRefactoring(...)` via `CstEditor`, `ScopeResolver`, and `planSchemaMigration`:
    - `ExtractCte` / `InlineCte`
    - `QualifyColumns` (with ambiguity conflict blocking)
    - `ImplicitJoinToExplicitJoin` (comma join + Oracle/Dameng `(+)` outer join to `INNER`/`LEFT JOIN`)
    - `InToExists` (with `NOT IN` three-valued `NULL` warning)
    - `SafeRenameSymbol` (local aliasing/shadowing collision detection + multi-file workspace edits + DDL migration statements)
- Surface query refactorings in `src/sql/compiler/quick_fix.cpp` (`refactor.*`) and LSP `textDocument/codeAction`.
- Add dedicated test binary `quesail-sql-refactoring` (`tests/sql/refactoring_engine_test.cpp`).

## Phase 57 — Procedural Routine Cross-Dialect Conversion + `Portable` Mode + Topological Schema Migration Pipeline
- Extend `ConversionMode` in `include/quesail/sql/compiler/conversion.hpp` with `ConversionMode::Portable` (stripping non-portable physical storage options with `FidelityLevel::Approximate` entries).
- Add `src/sql/compiler/conversion_procedural.cpp` wiring `CanonicalRoutine` lowering, emission, fidelity classification, and target revalidation across **Oracle / Dameng DMSQL ↔ PostgreSQL (PL/pgSQL) ↔ MySQL ↔ SQL Server (T-SQL)**.
- Add `include/quesail/sql/compiler/schema_migration_pipeline.hpp` and `src/sql/compiler/schema_migration_pipeline.cpp` (`planTopologicalSchemaConversion`): 5-stage dependency-sorted migration (sequences/types → tables → views → indexes/deferred cyclic FKs → routines/triggers).
- Add dedicated test binary `quesail-sql-procedural-conversion` (`tests/sql/procedural_conversion_test.cpp`).

## Phase 58 — Desktop Refactoring Preview Dialog & Real-World Dialect Corpus Regression Suite
- Add `apps/desktop/sql_refactoring_preview_dialog.hpp/.cpp` (theme-token compliant, Qt 5.15/C++17 compatible) and wire `重构` submenu actions + `refactor.*` i18n keys into `SqlEditor` and `sql_i18n_adapter.cpp` across all 8 locales.
- Add `quesail-sql-corpus` (`tests/sql/corpus_regression_test.cpp`) verifying authentic DM8, Oracle 19c, PostgreSQL 16, MySQL 8, and SQL Server exports through the full compile → CST → completion → lint → refactoring → portable conversion pipeline.
