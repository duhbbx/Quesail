# Quesail SQL Syntax, Editing & IDE Roadmap v3 (Phases 19–22)

Starting baseline: `feat/sql-syntax-ide-v3` (branched from `main` after `fa849a999` plus predicate operator completion, `LIKE '%%'` snippets, smart fullwidth SQL punctuation conversion, and fullwidth punctuation Quick Fix).

This roadmap builds the next four layers of SQL authoring ergonomics, production safety checks, AST-preserving formatting, and dialect/fuzz resilience. Each phase lives as a clean Conventional Commit on `feat/sql-syntax-ide-v3` and must pass all SQL and workbench verification gates before moving to the next phase.

---

## Phase 19 — Smart Editing & Context-Aware IDE Interactions

- **19A — Auto-Close / Skip / Surround Brackets & Quotes + Real-Time Curved Quotes**
  - Add pure compiler helper `isInsideSqlOpaqueToken()` in `include/quesail/sql/compiler/compiler.hpp` / `src/sql/compiler/context.cpp` so editor typing helpers respect all 40+ dialects' string, comment, and quoted-identifier rules.
  - Extend `convertFullwidthSqlPunctuation()` to convert Chinese curved quotes (`‘`, `’`, `“`, `”`) in SQL code and when closing open quotes while leaving quotes inside SQL strings/comments untouched.
  - Add `autoCloseBracketsAndQuotes` preference (`default = true`) in `ApplicationSettings`, `sql_formatting.cpp`, and `SqlEditor` (`()`, `[]`, `''`, `""`, `` `` `` auto-close, closing-char skip, empty-pair Backspace deletion, selection surround), plus 8-locale i18n.
- **19B — Positional `INSERT VALUES` Signature Help, Enhanced `GROUP BY` & `UPDATE SET` Hints**
  - Extend `sqlSignatureHelp()` (`src/sql/compiler/signature_help.cpp`) to provide positional column/type/comment parameter hints inside `INSERT INTO tbl [(cols)] VALUES (...), (|)` using catalog metadata.
  - Improve `Completer::groupingSnippet()` (`src/sql/compiler/completion_ddl.cpp`) so `SELECT col, COUNT(*) FROM t GROUP BY |` offers the full non-aggregate grouping list cleanly even for single non-aggregate columns or uncataloged tables.
  - Verify `UPDATE t SET col = |` type-aware value suggestions (Boolean / Temporal).
- **19C — AST Structural Selection (`Expand / Shrink Selection`)**
  - Add `computeAstSelectionChain()` in `include/quesail/sql/compiler/compiler.hpp` / `src/sql/compiler/context.cpp` returning sorted enclosing token, expression, statement, and document spans.
  - Wire `expandAstSelection()` / `shrinkAstSelection()` to `Alt+Up` / `Alt+Down` in `SqlEditor` with UTF-8 ↔ UTF-16 offset mapping and selection history stack.
- **Gate**: `quesail-sql-completion`, `quesail-workbench-regression`, `quesail-sql-*`, `bash scripts/check-ui-standards.sh`.

---

## Phase 20 — Production-Oriented SQL Lint Rules & AST Refactorings

- **20A — New High-Value `QSQL` Lint Rules (`src/sql/optimizer/lint.cpp`)**
  - Index-unfriendly predicates on columns (e.g., `YEAR(ts) = 2026`, `DATE(ts) = ...`).
  - Implicit type coercion between string columns and unquoted numeric literals.
  - Leading-wildcard `LIKE '%...'` table scan warnings.
  - Structural correctness checks: `INSERT` column-count vs `VALUES` arity mismatch, `UNION` / `UNION ALL` branch arity mismatch, missing `JOIN` `ON`/`USING` condition (accidental Cartesian join), `SELECT DISTINCT` with `ORDER BY` expression outside projection.
- **20B — AST Rewrite Quick Fixes & Refactorings (`src/sql/compiler/quick_fix.cpp`)**
  - Rewrite `= NULL` / `!= NULL` / `<> NULL` → `IS NULL` / `IS NOT NULL`.
  - Rewrite SARGable `YEAR(col) = YYYY` / `DATE(col) = 'YYYY-MM-DD'` → half-open range predicates.
  - Quote unquoted numeric comparisons against string columns.
  - Fill missing `INSERT INTO tbl VALUES (...)` column list from catalog metadata.
  - Extract parenthesized subquery into `WITH cte AS (...)`, inline simple CTE back to subquery, and toggle `IN (a, b, ...)` ↔ `col = a OR col = b`.
- **Gate**: `quesail-sql-lint`, `quesail-sql-completion`, `quesail-workbench-regression`, `quesail-sql-*`.

---

## Phase 21 — AST + Trivia SQL Formatter Upgrade

- **21A — Style Options & Structural Layout (`src/sql/compiler/formatter.cpp`, `ApplicationSettings`)**
  - Configurable leading vs trailing comma placement (`leadingCommas`), target line wrap width (`wrapWidth`), `JOIN ... ON` indentation, `CASE WHEN ... THEN ... ELSE ... END` alignment, and compact vs wrapped `SELECT` / `IN (...)` lists.
  - Use lexer trivia / comments cleanly so inline comments and block comments remain attached without token loss.
- **21B — Cross-Dialect Lossless Equivalence Verification (`tests/sql/`)**
  - Verify formatted SQL across PostgreSQL, MySQL, Oracle, SQL Server, SQLite, Dameng, ClickHouse, and DuckDB produces identical token/AST structures across all formatter style combinations.
- **Gate**: `quesail-sql-grammar-tools`, `quesail-sql-syntax`, `quesail-ui-tests`, `bash scripts/check-ui-standards.sh`.

---

## Phase 22 — Procedural Semantics, Modern Dialects & Fuzz Suite

- **22A — Procedural Block Semantics**
  - Local `DECLARE` variables, cursor `FOR rec IN (SELECT ...)` record-field inference, `OUT` parameter handling, and block-scoped symbol navigation/renaming across PL/pgSQL, Oracle PL/SQL, T-SQL, and MySQL routines.
- **22B — Domestic & Modern Data-Warehouse Dialect Depth**
  - Dameng / Kingbase / OceanBase Oracle-mode constructs, Doris / StarRocks materialized views & partitioning, ClickHouse `ARRAY JOIN` / `SETTINGS` / `WITH FILL`, DuckDB `FROM`-first queries, and SQL:2023 `JSON_TABLE` / `JSON_VALUE` / `JSON_QUERY` completion.
- **22C — Deterministic Parser & Completer Fuzz Suite**
  - Deterministic seeded fuzz test target under `tests/sql/` performing truncation, token permutation, deep bracket nesting, and mixed fullwidth/UTF-8 stress tests against compiler frontends and `completeSql()`.
- **Gate**: Full `ctest --test-dir build --output-on-failure` and `bash scripts/check-ui-standards.sh`.
