# Quesail SQL Syntax & CST Platform Roadmap v6 (Phases 35–38)

> Baseline: v5.1 (`main` at `620a84b49`) and Stage B of [sql-cst-lsp-architecture-comparison.md](file:///Users/a9/Projects/Quesail/docs/sql-cst-lsp-architecture-comparison.md).  
> Target: Upgrade Quesail's CST core to `cstree` / `biome_rowan` / lightweight `salsa` engineering standards, resolve CST vs. AST coexistence cleanly via bidirectional anchoring + single-pass parser event recording, and deliver statement-level Early Cutoff across both `SqlLspServer` and the desktop `SqlEditor`.

---

## Architecture Principles

1. **Zero-Qt, Strict C++17 in `include/quesail/sql/` & `src/sql/`**: All CST, cache, editor rewrite, syntax mapping, and compilation cache primitives remain reusable in `quesail-sql --lsp`, CLI tools, and the Qt desktop app.
2. **Legacy Toolchain Safety**: Avoid `std::shared_mutex` and C++20-only library/language constructs so MinGW/Qt 5.15 builds remain green.
3. **Resolving CST & AST Coexistence Without Rewriting 15K+ LOC of Multi-Dialect Compilers**:
   - Do **not** discard `ast_expr.hpp` / `ast_stmt.hpp` (6,200+ lines) or downstream `Model IR`, `RexArena/Memo`, conversion, or 40 lint rules.
   - Instead, separate orthogonal responsibilities (**CST = lossless physical source**, **AST/IR = semantics & optimizer**), connect them with **`SyntaxPtr` / `SyntaxMap` bidirectional anchoring**, and pilot **Event-Driven Single-Pass CST Recording** directly in the main recursive-descent parser so core SQL constructs share one grammar truth.

---

## Phase 35: Bounded `StringInterner` + `GreenNodeCache` (cf. `cstree`)
- **`include/quesail/sql/cst/green_cache.hpp`** & **`src/sql/compiler/cst_green_cache.cpp`**:
  - Add thread-safe (`std::mutex`), bounded `StringInterner` assigning 32-bit `SymbolId` to keywords, identifiers, and small literals/trivia, bypassing overly large strings and capping total entries/bytes.
  - Add structural `GreenNodeCache` deduplicating repeated `GreenToken`s (exact field + trivia equality, never hash-only) and repeated `GreenNode` subtrees (`SelectItem`, `FunctionCall`, clauses, identical `Statement`s).
- **CST Pipeline Integration (`syntax_tree.hpp` / `cst_syntax_tree.cpp`)**:
  - Store `contentHash`, `textSymbol`, and `valueSymbol` on `GreenToken`; hash `tok->contentHash`, boundary flags, and child variant tags in `GreenNode::make`.
  - Provide `parseSqlCst(..., GreenNodeCache *cache)` and hold a persistent `GreenNodeCache` inside `IncrementalCstSession`.
- **Verification**:
  - Unit tests verifying interner hit/miss/bypass bounds, trivia-sensitive token pointer equality, identical subtree pointer sharing, `IncrementalCstSession` cache stats, and 500-statement deduplication ratio (>80% token hits).

## Phase 36: Typed CST Wrappers + `CstEditor` Lossless Batch Mutation (cf. `biome_rowan`)
- **Fixed-Slot Typed CST Accessors**:
  - Lightweight, non-owning typed views over `RedNode` for high-frequency nodes (`SelectClause`, `FromClause`, `JoinClause`, `WhereClause`, `GroupByClause`, `FunctionCall`, `SelectItem`, `BinaryExpression`, `CaseExpression`, `CreateClause`, etc.).
- **`CstEditor` Batch Mutation Engine**:
  - Queue lossless edits (`replaceNode`, `insertBefore`, `insertAfter`, `removeNode`, `replaceTokenText`) against a `RedNode` tree, automatically preserving surrounding whitespace/comments and emitting minimal, non-overlapping `TextEdit` batches.
- **QuickFix & Refactoring Migration**:
  - Route key `quick_fix.cpp` and rename edits through `CstEditor` so comment-safe formatting and quoting work structurally.

## Phase 37: Deep CST Grammar Refinement, `SyntaxMap` Anchoring & Single-Pass Parser CST Pilot
- **Deepen CST Subtrees**:
  - Refine operator-precedence expression nesting (`BinaryExpression`, `UnaryExpression`, `ParenthesizedGroup`), `JoinClause` (`ON`/`USING`), `WindowClause` / `OverClause`, `ColumnDef` / `ConstraintDef` in `CREATE TABLE`, and DML `InsertColumnList` / `ValuesClause` / `SetClause`.
- **Bidirectional `SyntaxPtr` / `SyntaxMap`**:
  - Anchor AST/IR/Lint diagnostics and `RedNode`s to each other so cursor inspection retrieves semantic types/symbols and optimizer/Lint rewrites locate target `RedNode`s cleanly.
- **Main Parser CST Event-Stream Pilot**:
  - Add lightweight RAII scope markers in `parser.cpp` to record `StartNode`/`Token`/`FinishNode` in a single pass alongside AST construction for core `SELECT`, expressions, `JOIN`, and `CREATE TABLE`, ensuring one grammar truth without destabilizing existing dialect compilers.

## Phase 38: Statement-Level `CompilationCache` (Lightweight `salsa` Early Cutoff) & Desktop/LSP Integration
- **Statement-Level `CompilationCache`**:
  - Cache compiled `Model IR`, diagnostics, `lintSql`, and `InlayHints` keyed by `(Statement GreenNode::contentHash, DialectProfile, CatalogVersion)` so editing 1 statement in a multi-statement script skips semantic recomputation for unchanged statements.
- **Desktop & LSP Integration**:
  - Connect `CompilationCache` to `SqlLspServer` incremental documents and desktop `SqlEditor` background analysis, plus multi-statement incremental latency benchmarks.
