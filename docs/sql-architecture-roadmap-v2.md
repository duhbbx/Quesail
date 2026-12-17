# Quesail SQL Compiler & Optimizer Architecture Roadmap v2 (Phases 13–18)

Starting baseline: `main` (`a09d8e6b1`), branch `refactor/sql-compiler-v2`.

This roadmap closes end-to-end integration gaps between existing compiler/optimizer capabilities and desktop/core workflows (P0), deepens IDE parsing/completion fidelity and cross-dialect conversion coverage (P1), and finishes structural extensibility & optimizer IR unification (P2).

## P0 — Immediate Integration & Fidelity

### Phase 13: Productization & Planner Data Fidelity
- **13A — Canonical Conversion Matrix & Fidelity Report Wiring**:
  - Wire `ConversionOptions::enableCanonicalFunctionMatrix` and `ConversionResult::fidelity` (`ConversionFidelityReport`) into `apps/desktop/sql_conversion.cpp` (`ConversionDialog`) and `src/core/migration_engine_sql.cpp` (`convertDdlWithCompiler`).
  - Complete missing `ConversionChangeKind` cases (`ArrayUnnest`, `WideCount`, `ConditionalExpression`) in `apps/desktop/sql_conversion.cpp`.
- **13B — Live EXPLAIN Compare & Rich Planner Statistics**:
  - Wire `parseLiveExplain` and `compareEstimatedAndLivePlan` (`plan_compare.hpp`) into `apps/desktop/sql_optimization.cpp` with a dedicated live EXPLAIN comparison tab.
  - Extend `src/core/planner_statistics.cpp` to collect and persist histograms, MCVs, covering index `INCLUDE` columns, and partitioning metadata (PostgreSQL, MySQL 8+, Oracle) with strict bounds and silent best-effort fallbacks.

### Phase 14: Incremental Compiler & Single Document Snapshot
- Statement-level dependency invalidation in `incremental.hpp/.cpp` (tracking referenced schema/table/CTE dependencies so unrelated statements reuse cached semantics).
- Shared immutable `SqlDocumentSnapshot` consumed uniformly by `editor.cpp`, `editor_diagnostics.cpp`, `editor_completion.cpp`, and `sql_outline.cpp` to eliminate duplicate parses per keystroke.

## P1 — IDE Experience & Conversion Completeness

### Phase 15: Exception-Free Parser Recovery & Trivia Anchors
- Replace coarse exception/skip recovery with fine-grained `ExprKind::Error` nodes and list-level sync points (`SELECT`, `FROM`, `JOIN`, `WHERE`, argument lists).
- Expose `expectedTokensAtCursor` directly from parser state and attach lightweight trivia anchors for formatting and refactor preservation.

### Phase 16: Expected-Token Completion & Canonical Conversion Matrix v2
- Drive editor autocompletion and signature hints from parser expected-token sets and resolved scope bindings.
- Expand the Canonical Conversion Matrix (date/time arithmetic, pagination `LIMIT`/`OFFSET`/`FETCH`, string & regex functions, `UPSERT`/`ON CONFLICT`/`MERGE`, JSON path extraction) backed by differential test suites.

## P2 — Extensibility & Optimizer Unification

### Phase 17: Dialect Extension Registry & Mixins
- Introduce type-erased `DialectExtSlot` and a Dialect Extension Registry for AST/IR nodes alongside PostgreSQL and MySQL family mixins to remove ad-hoc dialect switching across compiler passes.

### Phase 18: Memo/Interpreter RexArena Unification & Subquery Unnesting
- Unify `Memo` and `interpreter.cpp` onto `RexArena` representations.
- Add `DistributionTrait` physical properties and `DependentJoin`-based general subquery unnesting rules.

## Verification Gates per Phase
- `cmake --build build --target quesail-tests quesail-ui-tests quesail-sql-conversion-tests quesail-sql-conversion-diff quesail-sql-optimizer-tests`
- `ctest --test-dir build --output-on-failure`
- `bash scripts/check-ui-standards.sh` (including 8-locale i18n completeness via `python3 scripts/extract-i18n.py`)
- Clean Conventional Commit per phase on `refactor/sql-compiler-v2`.
