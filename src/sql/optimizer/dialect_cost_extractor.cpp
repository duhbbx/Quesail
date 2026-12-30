// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <cctype>
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

} // namespace

DialectIdiomaticProfile dialectIdiomaticProfile(compiler::DialectProfile target) {
  DialectIdiomaticProfile prof;
  prof.target = target;
  prof.costModel = RelDialectCostModel::forDialect(target);

  switch (target.dialect) {
  case compiler::Dialect::PostgreSQL:
    prof.supportsDistinctOn = true;
    prof.supportsNullsFirstLast = true;
    prof.supportsFullOuterJoin = true;
    prof.costModel.innerJoinCost = 10.0;
    prof.costModel.distinctCost = 12.0;
    prof.costModel.aggregateCost = 14.0;
    prof.profileNotes = "PostgreSQL: native DISTINCT ON, NULLS FIRST/LAST, FULL OUTER JOIN, hash/merge joins.";
    break;
  case compiler::Dialect::MySQL:
    prof.supportsDistinctOn = false;
    prof.supportsNullsFirstLast = false;
    prof.supportsFullOuterJoin = false;
    prof.costModel.innerJoinCost = 11.0;
    prof.costModel.fullJoinCost = 45.0; // Emulated via LEFT UNION RIGHT.
    prof.costModel.aggregateCost = 16.0;
    prof.profileNotes = "MySQL: no native FULL OUTER JOIN (emulate via LEFT UNION RIGHT); NULLs sort lowest on ASC.";
    break;
  case compiler::Dialect::Oracle:
    prof.supportsDistinctOn = false;
    prof.supportsNullsFirstLast = true;
    prof.supportsFullOuterJoin = true;
    prof.costModel.innerJoinCost = 11.0;
    prof.costModel.leftJoinCost = 13.0;
    prof.costModel.aggregateCost = 15.0;
    prof.profileNotes = "Oracle: empty string equals NULL; NULLs sort LAST on ASC by default.";
    break;
  case compiler::Dialect::SQLServer:
    prof.supportsDistinctOn = false;
    prof.supportsNullsFirstLast = false;
    prof.supportsFullOuterJoin = true;
    prof.costModel.innerJoinCost = 10.5;
    prof.costModel.aggregateCost = 15.0;
    prof.profileNotes = "SQL Server: use OFFSET/FETCH or TOP; no native NULLS FIRST/LAST syntax.";
    break;
  case compiler::Dialect::SQLite:
    prof.supportsDistinctOn = false;
    prof.supportsNullsFirstLast = true;
    prof.supportsFullOuterJoin = true;
    prof.costModel.innerJoinCost = 12.0;
    prof.costModel.aggregateCost = 18.0;
    prof.profileNotes = "SQLite: lightweight embedded engine; integer division truncates.";
    break;
  default:
    // ClickHouse / Doris / StarRocks / DuckDB / Snowflake etc.
    if (target.extension == compiler::SqlExtension::ClickHouse) {
      prof.supportsDistinctOn = false;
      prof.supportsNullsFirstLast = true;
      prof.supportsFullOuterJoin = true;
      prof.preferQualifyForTopN = true;
      prof.costModel.scanCost = 5.0;
      prof.costModel.aggregateCost = 8.0; // Columnar vectorized aggregation is cheap.
      prof.costModel.innerJoinCost = 22.0; // Distributed joins carry shuffle cost.
      prof.profileNotes = "ClickHouse OLAP: favor vectorized scans/aggregations; minimize wide multi-table joins.";
    } else if (target.extension == compiler::SqlExtension::Doris ||
               target.extension == compiler::SqlExtension::StarRocks) {
      prof.costModel.scanCost = 6.0;
      prof.costModel.aggregateCost = 9.0;
      prof.costModel.innerJoinCost = 18.0;
      prof.profileNotes = "Doris/StarRocks MPP: favor pre-aggregation pushdown and bucketed joins.";
    } else if (target.extension == compiler::SqlExtension::DuckDb ||
               target.dialect == compiler::Dialect::Snowflake) {
      prof.preferQualifyForTopN = true;
      prof.supportsNullsFirstLast = true;
      prof.supportsFullOuterJoin = true;
      prof.costModel.scanCost = 6.0;
      prof.costModel.aggregateCost = 10.0;
      prof.profileNotes = "Columnar analytical dialect: supports QUALIFY and fast vectorized aggregation.";
    } else {
      prof.profileNotes = "Standard relational cost profile.";
    }
    break;
  }
  return prof;
}

MultiDialectExtractionReport extractBestSqlAcrossDialects(
    compiler::DialectProfile source,
    std::string_view sql,
    const std::vector<compiler::DialectProfile> &targets,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &ctx) {
  MultiDialectExtractionReport report;
  if (targets.empty()) {
    report.error = "No target dialects provided.";
    return report;
  }

  compiler::LanguageOptions lang;
  const auto comp = compiler::compile(source.dialect, std::string(sql), lang, catalog, ctx);
  if (!comp || !comp->ok()) {
    report.error = "Source SQL failed to compile for ColoredRelEGraph extraction.";
    return report;
  }

  LogicalPlan basePlan = buildLogicalPlan(comp->model);
  if (basePlan.root == 0) {
    report.error = "Failed to construct LogicalPlan from source SQL.";
    return report;
  }
  lowerAllRelExpressionsToRex(basePlan, 32768, false, true);

  ColoredRelEGraph egraph;
  const EClassId rootClass = egraph.addPlan(basePlan, basePlan.root, catalog);
  if (rootClass == kInvalidEClass) {
    report.error = "Failed to populate ColoredRelEGraph.";
    return report;
  }

  std::vector<ColorId> colors;
  colors.reserve(targets.size());
  for (std::size_t i = 0; i < targets.size(); ++i) {
    colors.push_back(egraph.registerColor(
        "target_" + std::to_string(i),
        ColorKind::TargetDialect,
        dialectIdiomaticProfile(targets[i]).profileNotes,
        targets[i]));
  }

  const ColoredEGraphStats stats = egraph.saturateBaseAndColors();
  report.sharedBaseClasses = stats.baseClasses;
  report.totalColoredNodes = stats.totalColoredNodes;

  const std::string srcUp = toUpperAscii(sql);
  for (std::size_t i = 0; i < targets.size(); ++i) {
    const auto idiom = dialectIdiomaticProfile(targets[i]);
    const DialectExtractionOutcome outcome =
        egraph.extractBestForColor(rootClass, basePlan, colors[i], targets[i], &idiom.costModel);

    MultiDialectExtractionEntry entry;
    entry.target = targets[i];
    entry.bestCost = outcome.bestCost;
    entry.eClassesExplored = stats.baseClasses;
    entry.selectedNodes = outcome.selectedNodes;
    entry.usedColoredEGraph = true;
    entry.idiomNotes.push_back(idiom.profileNotes);

    if (outcome.plan.root != 0) {
      const auto rendered = renderUnifiedRelSql(outcome.plan, outcome.plan.root, targets[i]);
      entry.sql = rendered.sql.empty() ? std::string(sql) : rendered.sql;
    } else {
      entry.sql = std::string(sql);
    }

    if (!idiom.supportsFullOuterJoin && srcUp.find("FULL") != std::string::npos) {
      entry.idiomNotes.push_back("Rewrite note: target lacks FULL OUTER JOIN; emulate with LEFT JOIN UNION RIGHT JOIN.");
    }
    if (!idiom.supportsNullsFirstLast && srcUp.find("NULLS ") != std::string::npos) {
      entry.idiomNotes.push_back("Rewrite note: target lacks NULLS FIRST/LAST; emulate via ORDER BY (col IS NULL), col.");
    }
    report.targets.push_back(std::move(entry));
  }

  report.ok = true;
  return report;
}

} // namespace quesail::sql::optimizer
