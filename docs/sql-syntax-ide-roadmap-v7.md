# Quesail SQL Platform Long-Term Roadmap v7–v8 (Phases 39–43)

> Baseline: v6 (`feat/sql-platform-v6` at `a84db0492`), delivering Phases 35–38 (`GreenNodeCache`, `TypedNodes + CstEditor`, `SyntaxMap` + Main Parser CST Event Pilot, and `StatementCompilationCache` Early Cutoff).  
> Target: Advance Quesail along its four long-term architectural pillars:
> **Single-Source Main Parser → Dual Views (Lossless CST + Strongly-Typed AST/IR) → Full-Pipeline Early Cutoff → Persistent Disk Stub Index + Procedural Dataflow**.

---

## Architecture Pillars & Hard Constraints

1. **Zero-Qt, Strict C++17 in `include/quesail/sql/` & `src/sql/`**: All components remain strictly portable across `quesail-sql --lsp`, headless tests, macOS/Linux Clang, and the legacy Qt 5.15 / MinGW toolchain (`std::mutex` only; no `std::shared_mutex` or C++20-only library features).
2. **Preserve Mature Compiler Moat**: Retain the existing AST (`ast_stmt.hpp` / `ast_expr.hpp`), multi-dialect type checker, `Model IR`, `RexArena / Memo` optimizer, SQL conversion engine, and 40+ static lint rules.
3. **Byte-Lossless Invariant**: Every Green CST produced either by `parseSqlCst` or `parseSqlCstWithMainParser` must strictly satisfy `green->toText() == source`.

---

## Phase 39 (v7): Single-Parser CST Event Stream Expansion
- **Expand Main Parser Event Hooks**:
  - `src/sql/compiler/dml.cpp`: record `WithClause`, `CteDefinition`, `InsertClause`, `InsertColumnList`, `ValuesClause`, `UpdateClause`, `SetClause`, `Assignment`, `DeleteClause`, `FromClause`, `WhereClause`, and `OrderByClause`.
  - `src/sql/compiler/parser.cpp`: record `CaseExpression`, `SubqueryExpression`, `ParenthesizedGroup`, `FunctionCall`, `ArgumentList`, `OverClause`, and `QualifiedName` safely after construct completion (immune to speculative backtracking).
  - `src/sql/compiler/ddl.cpp`: record `AlterClause` and `DropClause`.
- **Nested Span Normalization (`cst_parser_events.cpp`)**:
  - Sort spans outermost-first at equal start tokens (`hiTok` descending, then `order` ascending) and deduplicate identical `(kind, loTok, hiTok)` spans so `buildSpanRange` guarantees well-nested lossless Green trees.
- **Session Integration (`IncrementalCstSession`)**:
  - Add opt-in `setPreferMainParserEvents(bool)` so clean statements can adopt the main parser's unified AST+CST pass directly while broken/partial inputs fall back seamlessly to the fast boundary/clause CST builder.

## Phase 40 (v7.5a): Desktop Diagnostics Early Cutoff & `ScriptStateDelta` Prefix Incrementality
- **Prefix-State Hashing (`StatementCompilationCache`)**:
  - Add `prefixStateHash` to cache keys so read/DML statements following unchanged session directives (`SET`, `USE`, `ALTER SESSION`) hit statement-level Early Cutoff instead of forcing whole-script invalidation, while changes to an earlier `SET`/`USE` automatically invalidate only downstream statements.
  - Provide `analyzeSingleStatement(...)` for callers executing per-statement loops with custom auxiliary passes.
- **Desktop Background Diagnostics (`apps/desktop/editor_diagnostics.cpp`)**:
  - Wire `StatementCompilationCache::analyzeSingleStatement(...)` into the per-statement `if (safe)` loop in `checkEditorSql(...)` so typing in large desktop SQL scripts avoids rerunning compilation + lint + quick-fix synthesis for unchanged statements while keeping navigation links, alias highlights, and recovered punctuation intact.

## Phase 41 (v7.5b): 100% QuickFix `CstEditor` Migration & Lossless Trivia-Preserving Helpers
- **Complete `CstEditor` Adoption (`src/sql/compiler/quick_fix.cpp`)**:
  - Route remaining QuickFix rules (`fix.replace_fullwidth_punctuation`, `fix.did_you_mean`, `fix.qualify_column`, `fix.rename_duplicate_alias`, `fix.extract_subquery_to_cte`, `fix.in_list_to_or_chain`, `fix.qualify_columns`, `fix.comma_join_to_inner_join`) through `cst::CstEditor` so all edits are range-validated, non-overlapping, and trivia-preserving.
- **Lossless Statement Formatting (`include/quesail/sql/cst/editor.hpp`, `src/sql/compiler/cst_editor.cpp`)**:
  - Add `replaceInnerContentPreservingEdgeTrivia(...)` and `formatStatementRangePreservingTrivia(...)` so formatting or rewriting individual SQL statements preserves leading/trailing comments and leaves sibling statements byte-identical.

## Phase 42 (v8a): Persistent Disk-Backed `SqlWorkspaceStubIndex` & Incremental Repo Scanner
- **Incremental Metadata & Checksummed Binary Snapshot (`workspace_index.hpp/.cpp`)**:
  - Track `(mtimeNs, byteSize, contentHash)` per document.
  - Add `saveToFile` / `loadFromFile` using a self-contained checksummed binary snapshot (`"QSTB"` magic, version header, bounds checks, FNV-1a payload integrity verification, atomic temp-file + rename write).
  - Add `scanDirectory(rootDir, defaultDialect, scanOpts, langOpts)` skipping `.git`/`node_modules`/`build` and hidden directories, skipping unchanged files via `(mtimeNs, byteSize)` + hash, and pruning deleted files.
- **LSP Workspace Lifecycle (`include/quesail/sql/lsp/server.hpp`, `src/sql/lsp/server.cpp`)**:
  - Add `setWorkspaceRoot(rootDir, cacheFilePath)` and `workspaceScanStats()`, loading persisted stubs on `initialize` and flushing updates on `shutdown`.

## Phase 43 (v8b): Procedural Body CFG & Dataflow Lint Analyzer
- **Structured Procedural Flow Analysis (`include/quesail/sql/optimizer/procedural_flow.hpp`, `src/sql/optimizer/procedural_flow.cpp`)**:
  - Walk compiled procedural AST blocks across PL/SQL, T-SQL, PL/pgSQL, MySQL, and DMPL to detect:
    1. `lint.proc_unused_variable` — declared procedural variables never read in body
    2. `lint.proc_uninitialized_variable` — variables read before any definite assignment
    3. `lint.proc_unreachable_code` — statements following unconditional `RETURN` / `RAISE` / `LEAVE`
    4. `lint.proc_unclosed_cursor` — cursors opened without a matching `CLOSE`
- **Unified Lint Pipeline (`src/sql/optimizer/lint.cpp`)**:
  - Integrate into `lintSql(...)` honoring `LintOptions` (`enabled`, `disabledRules`, `ruleSeverities`, `respectInlineSuppressions`, `maxDiagnostics`).
