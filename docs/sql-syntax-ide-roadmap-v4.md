# Quesail SQL Syntax, Compiler & IDE Platform Roadmap v4 (Phases 23–30)

Starting baseline: `feat/sql-platform-v4` branched from `main` (`7e9c23358`, after completion of Phases 19–22 in [sql-syntax-ide-roadmap-v3.md](sql-syntax-ide-roadmap-v3.md)).

While keeping Quesail's strengths—a C++ native zero-GC compiler pipeline, multi-dialect AST/Model binder, cross-dialect SQL conversion, and `RexArena`/HEP/Cascades Memo optimizer—this roadmap evolves the frontend and IDE architecture in three waves toward Roslyn/rust-analyzer-grade extensibility and PSI-level lossless syntax intelligence.

---

## Wave 1 — Declarative Decoupling & Extensible Foundation (Phases 23–25)

### Phase 23 — Single-Source `DialectSyntaxTraits`, Family Header Split & `DialectExtSlot` Registry
- **23A — Dialect Syntax & Clause SSOT**:
  - Centralize string literal quotes, predicate/hierarchy/PREWHERE/SQL-JSON capabilities, universal clause boundary tokens, and predicate clause heads inside `dialect_registry.hpp` / `dialect_registry.cpp`.
  - Eliminate duplicated clause/feature tables across `completion_clauses.cpp`, `completion_dialects.cpp`, and `parser.cpp`.
  - Add `ExtPrinter` alongside `ExtDumper` in `DialectRegistry` so `DialectExtSlot` payloads can register both debug dumping and SQL printing cleanly.
- **23B — Frontend Family Header Split**:
  - Split `src/sql/compiler/frontends/frontends.hpp` (116 parser classes across 2,200+ lines) into family-scoped headers (`frontends_mysql.hpp`, `frontends_postgres.hpp`, `frontends_oracle.hpp`, `frontends_sqlserver.hpp`, `frontends_other.hpp`) while preserving `frontends.hpp` as an umbrella include.
  - Migrate representative single-family `.cpp` units to include only their own family header, reducing incremental rebuild blast radius.
- **Gate**: `quesail-sql-*` 100% pass + `DialectSyntaxTraits` / `DialectExtSlot` tests.

### Phase 24 — Composable `CompletionProvider` Pipeline & Additive Tail Probe Separation
- **24A — Exclusive vs Additive Probe Signals**:
  - Split `NameCompletionProbe::additiveTailKeywords` from exclusive `keywords` in `parser.hpp` so trailing clause hints (e.g. Dameng `FOR READ ONLY` / `FOR UPDATE`) never hijack expression or predicate operator completion.
- **24B — Provider Pipeline & Execution Trace**:
  - Introduce `CompletionPipeline` (`completion_pipeline.hpp` / `completion_pipeline.cpp`) dispatching clause, predicate, additive tail, and continuation providers in explicit priority stages, with opt-in `CompletionOptions::enableTrace` telemetry in `CompletionResult::providerTrace`.
- **Gate**: `quesail-sql-completion` + full `quesail-sql-*` 100% pass.

### Phase 25 — Unified `LintRuleRegistry`, Inline Suppression & Configurable Profiles
- **25A — Rule Registry & JSON Config**:
  - Upgrade `include/quesail/sql/optimizer/lint.hpp` and `src/sql/optimizer/lint.cpp` with `LintRuleRegistry`, structured metadata (`LintCategory`, `LintSeverity`, `QSQL` codes, `hasQuickFix`), per-rule severity overrides (`ruleSeverities`), and pure C++17 `LintOptions::parseJsonConfig()` for `.quesail-sql.json` profiles.
  - Add inline suppression directives (`-- quesail-disable-next-line`, `-- quesail-disable-line`, `/* quesail-disable ... */` / `/* quesail-enable ... */`).
- **25B — Suppression Quick Fix & Desktop Config Integration**:
  - Add `fix.suppress_lint_line` Quick Fix in `quick_fix.cpp`.
  - Wire persisted `sqlLintRuleConfigJson` and workspace `.quesail-sql.json` loading into desktop diagnostics.
- **Gate**: Full `quesail-sql-*`, `quesail-workbench-regression`, and `bash scripts/check-ui-standards.sh` 8/8.

---

## Wave 2 — PSI-Grade `SymbolGraph`, Scope-Safe Refactoring & Navigation (Phases 26–27)

### Phase 26 — Scope-Aware `SqlSymbolGraph` & Cross-Statement Index
- Build an arena-backed `SqlSymbolGraph` modeling nested lexical scopes (`Script` → `Statement` → `CTE` → `Subquery` → `RoutineBlock`), symbol definitions, and categorized symbol references (`Read`, `Write`, `Declaration`, `Qualifier`, `TypeAnchor`).
- Unify `inspectSqlSymbol()` and `collectSymbolOccurrences()` (`symbol_info.hpp`) over `SqlSymbolGraph`, including multi-statement DDL/temporary table navigation via `ScriptContext`.

### Phase 27 — Scope-Safe Rename, Find Usages & Unused Symbol Diagnostics
- Implement `computeSqlRenameEdits()` (`F2`) with dialect-aware quoting/case-folding and collision checks for CTEs, aliases, derived columns, cursors, and procedural variables.
- Add semantic same-symbol occurrence highlighting, Go-to-Definition / Find References integration, and `Unnecessary` dimming + deletion Quick Fixes for unused CTEs, aliases, and local variables.

---

## Wave 3 — Immutable Lossless Green/Red CST, Incremental Engine & Certification (Phases 28–30)

### Phase 28 — Immutable Lossless Green/Red CST & Local `ErrorNode` Recovery
- Introduce Roslyn/rust-analyzer-style `GreenNode` / `GreenToken` + explicit `SyntaxTrivia` + lightweight `RedNode` cursor views (`include/quesail/sql/cst/`), upholding the byte-exact invariant `cst.toText() == source`.
- Emit `SyntaxKind::Error` nodes in-place without losing sibling clauses or CTE structures.

### Phase 29 — CST-Unified Formatting Range, Folding, Breadcrumbs & Multi-Step Refactorings
- Upgrade `formatter.cpp` to support lossless `formatSqlRange()` (Format Selection) without touching whitespace/comments outside the selection.
- Power code folding, live syntax breadcrumbs, and `computeAstSelectionChain()` directly from CST `RedNode` chains, and add multi-step refactorings (`Qualify All Columns`, `Expand SELECT *`, `Implicit Comma Join ↔ Explicit INNER JOIN`).

### Phase 30 — Sub-Statement Incremental Engine, Latency Budgets & Stress Fuzzing
- Combine `IncrementalCompileCache` with `GreenNode` subtree structural sharing for sub-millisecond single-edit incremental updates inside large scripts and nested CTEs.
- Establish automated `quesail-sql-bench` latency budgets, expand deterministic editing-sequence fuzzing to 1,000+ cases checking full vs incremental CST parity, and expose LSP-ready diagnostics/edits cleanly via `quesail-cli`.
