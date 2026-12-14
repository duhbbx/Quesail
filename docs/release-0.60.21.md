# Quesail 0.60.21

## Fixes

- **SQL Analysis Localization (`src/core/query_analysis.cpp`)**:
  - Normalized the multi-line parsed statement/expression summary format literal onto a single string so `quesail::trText(...)` matches all 8 language packs accurately (`%1 statement / subquery node(s) · %2 expression(s); ...`).
  - Replaced the hardcoded Chinese enumeration comma (`"、"`) in the SQL object list with `", "`.
- **Live Language Switch Refresh (`apps/desktop/query_pane.cpp`, `apps/desktop/sql_ast_view.cpp`)**:
  - Wrapped remaining SQL analysis/status/definition tab labels (`"正在本地解析 · SQL 未执行"`, `"正在解析和执行…"`, `"已取消"`, `"成功"`, `"失败"`, `"对象 SQL"`) in `quesail::trText(...)`.
  - Refreshed already-materialized SQL Analysis, Unified AST (`SqlAstView` headers & tree), and Canonical SQL tabs on `QEvent::LanguageChange` so switching interface languages updates open analysis tabs immediately.
- **Systemic Multi-Line C++ Literal Extraction (`scripts/extract-i18n.py`)**:
  - Enabled `scan_cpp_string_literals_merged()` across all scanned source directories (`apps/desktop/`, `src/core/`, `include/quesail/`, `src/drivers/`, `src/sql/`, `apps/tools/`), rather than only `src/sql/`, so multi-line adjacent C++ string literals are extracted as complete concatenated keys matching runtime `trText(...)` calls.
  - Extracted and translated all 93 newly merged multi-line strings across all 7 non-`zh_CN` locales (`zh_TW`, `en_US`, `fr_FR`, `de_DE`, `ja_JP`, `ko_KR`, `es_ES`), achieving 100.0% coverage (21,990 / 21,990 keys) with zero CJK leaks or placeholder mismatches.

## Verification

- `scripts/check-ui-standards.sh`: 6/6 checks passed.
- Regression tests added in `tests/i18n_fk_test.cpp` (`queryAnalysisTextEnglishAndObjectList`).
