// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lint_internal.hpp"

#include "quesail/sql/compiler/dialect_ext.hpp"
#include "quesail/sql/optimizer/lint.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

std::string upperAscii(std::string_view text) {
  std::string out(text);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool validRange(std::string_view source, compiler::SourceRange r) {
  return r.end > r.begin && r.end <= source.size();
}

bool ruleEnabled(const LintOptions &options, const char *id) {
  return options.disabledRules.find(id) == options.disabledRules.end();
}

void collectColumnRefs(const compiler::ModelStatement &stmt,
                       compiler::ExprId exprId,
                       std::unordered_set<std::string> &cols) {
  if (!exprId || exprId >= stmt.expressions.size()) return;
  const auto &e = stmt.expressions[exprId];
  if (e.kind == compiler::ModelExprKind::Name) {
    if (!e.name.empty())
      cols.insert(upperAscii(e.name.back()));
    else if (!e.value.empty())
      cols.insert(upperAscii(e.value));
    return;
  }
  for (const auto op : e.operands)
    collectColumnRefs(stmt, op, cols);
}

bool hasColumnWildcard(const compiler::ModelStatement &stmt) {
  for (const auto &proj : stmt.projections) {
    if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
    if (stmt.expressions[proj.expression].kind == compiler::ModelExprKind::Star)
      return true;
  }
  return false;
}

} // namespace

void collectDorisOptimizerDiagnostics(compiler::Dialect,
                                      std::string_view source,
                                      const compiler::Compilation &compilation,
                                      const compiler::CatalogSnapshot *catalog,
                                      const compiler::NameResolutionContext &,
                                      const LintOptions &options,
                                      std::vector<compiler::Diagnostic> &out) {
  if (!compiler::isDorisGrammar(compilation.options.extension)) return;

  using compiler::Diagnostic;
  using compiler::DiagnosticCode;
  using compiler::DiagnosticSeverity;
  using compiler::ModelExprKind;
  using compiler::StatementKind;

  const bool checkStar = ruleEnabled(options, "lint.doris_select_star_columnar");
  const bool checkLike = ruleEnabled(options, "lint.doris_leading_wildcard_inverted_index");
  const bool checkPrefix = ruleEnabled(options, "lint.doris_prefix_index_miss");
  const bool checkOrder = ruleEnabled(options, "lint.doris_unbounded_order_by");
  const bool checkDdl = ruleEnabled(options, "lint.doris_ddl_layout_warning");

  for (const auto &stmt : compilation.model.queries) {
    // 1. QSQL074: SELECT * without LIMIT on columnar OLAP storage
    if (checkStar && stmt.kind == StatementKind::Select && !stmt.limit && hasColumnWildcard(stmt)) {
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[proj.expression];
        if (e.kind == ModelExprKind::Star && validRange(source, e.origin)) {
          out.push_back(Diagnostic{
              DiagnosticCode::InvalidQueryShape, e.origin,
              "Doris columnar storage: avoid SELECT * without LIMIT; select only required columns",
              {}, {}, DiagnosticSeverity::Warning, "lint.doris_select_star_columnar"});
          break;
        }
      }
    }

    // 2. QSQL075: Leading wildcard LIKE -> recommend INVERTED INDEX + MATCH_*
    if (checkLike && stmt.kind == StatementKind::Select) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        const bool isLike = (e.kind == ModelExprKind::Binary &&
                             (upperAscii(e.value) == "LIKE" || upperAscii(e.value) == "ILIKE") &&
                             e.operands.size() == 2) ||
                            (e.kind == ModelExprKind::LikeEscape && e.operands.size() >= 2);
        if (!isLike || e.operands[1] >= stmt.expressions.size()) continue;
        const auto &pat = stmt.expressions[e.operands[1]];
        if (pat.kind == ModelExprKind::String && !pat.value.empty() && pat.value.front() == '%' &&
            validRange(source, e.origin)) {
          out.push_back(Diagnostic{
              DiagnosticCode::InvalidQueryShape, e.origin,
              "Doris: leading-wildcard LIKE bypasses prefix index; consider an INVERTED INDEX with MATCH_ANY/MATCH_ALL",
              {}, {}, DiagnosticSeverity::Info, "lint.doris_leading_wildcard_inverted_index"});
        }
      }
    }

    // 3. QSQL076: Prefix index leading key column missing in WHERE
    if (checkPrefix && catalog && stmt.kind == StatementKind::Select && stmt.where && !stmt.tables.empty()) {
      std::unordered_set<std::string> whereCols;
      collectColumnRefs(stmt, stmt.where, whereCols);
      if (!whereCols.empty()) {
        for (const auto &tbl : stmt.tables) {
          std::shared_ptr<const compiler::TableDefinition> def = tbl.definition;
          if (!def && !tbl.name.empty()) {
            if (auto found = catalog->findTable(stmt.context, tbl.name))
              def = std::make_shared<const compiler::TableDefinition>(std::move(*found));
          }
          if (!def || def->primaryKey.empty()) continue;
          const std::string leadKey = upperAscii(def->primaryKey.front());
          if (!leadKey.empty() && whereCols.count(leadKey) == 0 && validRange(source, stmt.origin)) {
            out.push_back(Diagnostic{
                DiagnosticCode::InvalidQueryShape,
                stmt.expressions.at(stmt.where).origin,
                "Doris short-key prefix index: WHERE omits leading key column '" + def->primaryKey.front() + "'",
                {}, {}, DiagnosticSeverity::Info, "lint.doris_prefix_index_miss"});
          }
        }
      }
    }

    // 4. QSQL077: Top-level ORDER BY without LIMIT causes full distributed sort
    const bool isRoot = std::find(compilation.model.roots.begin(), compilation.model.roots.end(), stmt.id) !=
                        compilation.model.roots.end();
    if (checkOrder && stmt.kind == StatementKind::Select && isRoot &&
        !stmt.orderBy.empty() && !stmt.limit) {
      const auto ordExpr = stmt.orderBy.front().expression;
      const auto ordRange = (ordExpr && ordExpr < stmt.expressions.size())
                                ? stmt.expressions.at(ordExpr).origin
                                : stmt.origin;
      const auto r = validRange(source, ordRange) ? ordRange : stmt.origin;
      if (validRange(source, r)) {
        out.push_back(Diagnostic{
            DiagnosticCode::InvalidQueryShape, r,
            "Doris: top-level ORDER BY without LIMIT triggers a full distributed sort; add LIMIT if only top rows are needed",
            {}, {}, DiagnosticSeverity::Warning, "lint.doris_unbounded_order_by"});
      }
    }

    // 5. QSQL078: DDL layout warnings (wide key > 8 cols or BUCKETS 1 on HASH)
    if (checkDdl && stmt.kind == StatementKind::Create && stmt.ddl &&
        stmt.ddl->object == compiler::ObjectKind::Table && stmt.ddl->olap) {
      const auto &layout = *stmt.ddl->olap;
      if (layout.keyColumns.size() > 8) {
        const auto r = validRange(source, layout.keyOrigin) ? layout.keyOrigin : stmt.origin;
        if (validRange(source, r)) {
          out.push_back(Diagnostic{
              DiagnosticCode::InvalidQueryShape, r,
              "Doris DDL: KEY defines more than 8 columns, which inflates short-key prefix index overhead",
              {}, {}, DiagnosticSeverity::Info, "lint.doris_ddl_layout_warning"});
        }
      }
      if (layout.distribution == compiler::OlapDistribution::Hash &&
          !layout.automaticBuckets && layout.buckets && *layout.buckets == 1) {
        const auto r = validRange(source, layout.distributionOrigin) ? layout.distributionOrigin : stmt.origin;
        if (validRange(source, r)) {
          out.push_back(Diagnostic{
              DiagnosticCode::InvalidQueryShape, r,
              "Doris DDL: DISTRIBUTED BY HASH with BUCKETS 1 prevents parallel scan; consider BUCKETS AUTO or multiple buckets",
              {}, {}, DiagnosticSeverity::Info, "lint.doris_ddl_layout_warning"});
        }
      }
    }
  }
}

} // namespace quesail::sql::optimizer
