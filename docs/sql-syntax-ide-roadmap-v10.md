# SQL Platform v10 Roadmap (Phases 52–54)

Building on v9 (Phases 48–51), v10 converges the single-source CST architecture, expands automated cascade DDL and structural refactorings, and completes desktop UI wiring.

## Phase 52 — Single-Source Main Parser Error-State CST & Zero-Duplicate-Lex
- Add `buildGreenCstFromParserEvents(Dialect, std::string_view, const Compilation &, const ParserCstEventRecorder &, GreenNodeCache *)` reusing `Compilation::tokens` / `Compilation::diagnostics` so `parseSqlCstWithMainParser` runs `lex(...)` only once.
- Emit `SyntaxKind::ErrorNode` spans directly from `Parser::makeErrorExpr` and statement-level catch/recovery blocks in `src/sql/compiler/parser.cpp`.
- Enable `cst_syntax_tree.cpp` (`preferMainParserEvents`) to adopt recovered main-parser `Statement` nodes (preserving `hasErrors` so lossless formatters still keep broken statements verbatim).

## Phase 53 — Executable Cascading Migration DDL, Structural Refactorings & Configurable CST Layout
- Extend `planSchemaMigration` (`refactoring_migration.hpp/.cpp`) to emit executable pre-migration FK drop DDL (`DROP FOREIGN KEY` / `DROP CONSTRAINT`) and post-migration FK recreate DDL when catalog `ForeignKeyDefinition` entries exist.
- Add three structural quick fixes (`src/sql/compiler/quick_fix.cpp`) via `CstEditor` (comment-preserving):
  - `fix.or_chain_to_in_list` (`col = v1 OR col = v2 OR col = v3` -> `col IN (v1, v2, v3)`)
  - `fix.case_is_null_to_coalesce` (`CASE WHEN expr IS NULL THEN fallback ELSE expr END` -> `COALESCE(expr, fallback)`)
  - `fix.distinct_to_group_by` (`SELECT DISTINCT ...` -> `SELECT ... GROUP BY ...`)
- Wire `CommaPosition::Leading`, `indentCaseBranches`, and `ddlColumns == ListLayout::Vertical` in `src/sql/compiler/cst_formatter.cpp`.

## Phase 54 — Desktop Last-Mile Wiring (`SqlWorkspaceUsagesDialog` & `SqlEditor`)
- Wire live `MetadataCatalog` into `SqlWorkspaceUsagesDialog::generateMigrationDdl`, add column-drop migration mode (`生成删列 DDL`), and add one-click open-in-tab (`在新查询页打开`) into `MainWindow::openWorkspaceUsagesDialog`.
- Distinguish Read vs. Declaration/Write symbol occurrence highlights in `SqlEditor` using theme tokens (`pairBg` vs. `diffHighlightBg`) and add live multi-cursor local symbol linked editing (`联动编辑本地符号`) for local `Alias`, `Cte`, and `Parameter` scopes.
