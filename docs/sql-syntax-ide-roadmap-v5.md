# Quesail SQL Syntax & IDE Platform Roadmap v5 (Phases 31–34)

Building on the Wave 1–3 foundations (`feat/sql-platform-v4`: `DialectSyntaxTraits`, `CompletionPipeline`, `LintRuleRegistry`, `SqlSymbolGraph`, scope-safe Rename, lossless Green/Red CST, `formatSqlRange`, and sub-statement `IncrementalCstSession`), v5 completes the remaining DataGrip / PSI-class capabilities across four high-ROI phases:

## Phase 31: Desktop Editor Integration of Wave 3 Capabilities
- **CST Range Formatting**: Partial selection in `SqlEditor` routes through `quesail::sql::compiler::formatSqlRange(...)` so surrounding statements, comments, and manual alignment remain byte-for-byte untouched.
- **CST Breadcrumbs Navigation Bar**: `SqlEditorArea` renders an interactive theme-aware breadcrumb trail driven by `IncrementalCstSession` + `computeCstBreadcrumbs` (`Statement > WITH > CTE ... > Subquery > WHERE`), allowing instant click navigation.
- **Semantic Selection & Folding**: Merge `computeCstSelectionChain` with `computeAstSelectionChain` in `SqlEditor::expandAstSelection()` so progressive selection expansion works even on incomplete SQL.
- **Visual Lint Rule Config UI**: Expose `settingsSqlLintRuleConfigJson` in Editor Settings alongside `settingsSqlLintDisabledRules`.
- **Gate**: Headless `quesail-workbench-regression` end-to-end tests + `scripts/check-ui-standards.sh` (8/8).

## Phase 32: Lint Rule Expansion (`QSQL020`–`QSQL040`), Optimizer QuickFixes & Inlay Hints API
- Expand `LintRuleRegistry` from 19 to 40 rules (`QSQL020`–`QSQL040`) covering `NOT IN (SELECT ...)` nullability traps, leading wildcard `LIKE`, non-SARGable predicates, ordinal `ORDER/GROUP BY`, duplicate SELECT aliases, comma joins, `= NULL`, constant predicates, self-comparison, `HAVING` without `GROUP BY`, `INSERT` without column list, and `DISTINCT` with `GROUP BY`.
- Add optimizer-linked multi-step refactorings in `quick_fix.cpp`: `fix.inline_cte`, `fix.not_in_to_not_exists`, `fix.sargable_year_predicate`, and `fix.expand_star_from_catalog`.
- Add pure C++17 `computeSqlInlayHints(...)` API for positional `INSERT ... VALUES` and `ORDER BY <ordinal>` hints.

## Phase 33: Workspace-Level `SqlWorkspaceStubIndex` & Multi-Document Refactoring
- Add pure C++17 `SqlWorkspaceStubIndex` (`include/quesail/sql/compiler/workspace_index.hpp`) with FNV-1a incremental document hashing across query tabs, local `.sql` files, and view/routine definitions.
- Provide workspace `findUsages` (`Read` / `Write` / `DdlDefinition` / `ViewDependency`), `analyzeImpact`, and multi-document `computeWorkspaceRename`.

## Phase 34: Standard SQL LSP Server, CI SARIF & Expression-Level CST
- Add expression-level CST refinement (`SelectItemList`, `SelectItem`, `FunctionCall`, `ArgumentList`, `CaseExpression`, `BinaryExpression`) while preserving `toText() == source` and expanding the editing fuzz suite to 2,000 cases.
- Add zero-Qt JSON-RPC 2.0 SQL LSP server (`include/quesail/sql/lsp/server.hpp`, `src/sql/lsp/server.cpp`) exposed via `quesail-sql --lsp` and CI `lint --format sarif`.
