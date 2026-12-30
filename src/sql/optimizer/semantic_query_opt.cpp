// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/semantic_query_opt.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

bool containsWordCI(std::string_view sql, std::string_view upperWord) {
  const std::string up = toUpperAscii(sql);
  auto isId = [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
  };
  std::size_t pos = 0;
  while ((pos = up.find(upperWord, pos)) != std::string::npos) {
    const bool l = (pos == 0) || !isId(up[pos - 1]);
    const std::size_t e = pos + upperWord.size();
    const bool r = (e == up.size()) || !isId(up[e]);
    if (l && r) return true;
    ++pos;
  }
  return false;
}

const compiler::ModelStatement *findQuery(const compiler::ModelProgram &prog, compiler::QueryId qid) {
  for (const auto &q : prog.queries) {
    if (q.id == qid) return &q;
  }
  return nullptr;
}

std::shared_ptr<const compiler::TableDefinition> tableDefForScan(const LogicalPlan &plan,
                                                                 const RelNode &node) {
  if (node.kind != RelKind::Scan || !node.table.has_value()) return nullptr;
  const auto *q = findQuery(plan.program, node.query);
  if (!q || *node.table >= q->tables.size()) return nullptr;
  return q->tables[*node.table].definition;
}

bool isColumnSuperset(const std::vector<std::string> &keyCols,
                      const std::set<std::string> &colsLower) {
  if (keyCols.empty()) return false;
  for (const auto &k : keyCols) {
    if (colsLower.count(toLowerAscii(k)) == 0) return false;
  }
  return true;
}

bool tableKeyCovers(const compiler::TableDefinition &tbl,
                    const std::set<std::string> &colsLower) {
  if (tbl.primaryKeyKnown && isColumnSuperset(tbl.primaryKey, colsLower)) {
    return true;
  }
  for (const auto &uq : tbl.strictUniqueKeys) {
    if (isColumnSuperset(uq, colsLower)) return true;
  }
  return false;
}

bool isColNotNull(const compiler::TableDefinition &tbl, std::string_view colName) {
  for (const auto &c : tbl.columns) {
    if (toLowerAscii(c.name) == toLowerAscii(colName)) {
      if (c.nonNullKnown) return true;
      if (c.sqlType && c.sqlType->nullability == compiler::Nullability::NotNull) return true;
      break;
    }
  }
  return false;
}

void collectReferencedTablesAndCols(const LogicalPlan &plan,
                                    RexId id,
                                    std::set<std::size_t> &tablesOut,
                                    std::vector<std::pair<std::string, std::string>> &colBoundsOut,
                                    std::size_t depth = 0) {
  if (id == 0 || depth > 48 || id >= plan.rex.nodes.size()) return;
  const auto &rn = plan.rex.nodes[id];
  if (rn.column.has_value()) {
    tablesOut.insert(rn.column->table);
  }
  for (RexId arg : rn.args) {
    collectReferencedTablesAndCols(plan, arg, tablesOut, colBoundsOut, depth + 1);
  }
}

void collectOutputReferencedTables(const LogicalPlan &plan,
                                   RelId relId,
                                   std::set<std::size_t> &tablesOut,
                                   std::size_t depth = 0) {
  if (relId == 0 || depth > 48 || relId >= plan.nodes.size()) return;
  const auto &n = plan.nodes[relId];
  if (n.kind == RelKind::Join) return; // Don't recurse into join's own inputs.
  for (const auto &out : n.outputs) {
    tablesOut.insert(out.table);
  }
  std::vector<std::pair<std::string, std::string>> dummy;
  for (RexId p : n.rexPredicates) {
    collectReferencedTablesAndCols(plan, p, tablesOut, dummy);
  }
  for (RexId k : n.rexKeys) {
    collectReferencedTablesAndCols(plan, k, tablesOut, dummy);
  }
}

// Checks whether predicate conjunction contradicts a TableCheckConstraint.
bool checkPredicateContradictsConstraints(const RexArena &rex,
                                          RexId rootPred,
                                          const std::vector<TableCheckConstraint> &constraints,
                                          std::string &reasonOut) {
  std::vector<RexId> conjuncts;
  rex.collectConjuncts(rootPred, conjuncts);

  for (const auto &chk : constraints) {
    const std::string targetColLower = toLowerAscii(chk.columnName);
    std::int64_t lo = chk.minInclusive.value_or(std::numeric_limits<std::int64_t>::min());
    std::int64_t hi = chk.maxInclusive.value_or(std::numeric_limits<std::int64_t>::max());
    bool loStrict = false;
    bool hiStrict = false;
    bool hasIntBound = chk.minInclusive.has_value() || chk.maxInclusive.has_value();

    for (RexId cid : conjuncts) {
      if (cid == 0 || cid >= rex.nodes.size()) continue;
      const auto &n = rex.nodes[cid];
      if (n.kind != RexKind::Binary || n.args.size() != 2) continue;
      const auto &lhs = rex.get(n.args[0]);
      const auto &rhs = rex.get(n.args[1]);
      if (!lhs.column.has_value()) continue;
      if (toLowerAscii(lhs.column->name) != targetColLower) continue;

      if (rhs.kind == RexKind::Int64 && hasIntBound) {
        const std::int64_t v = rhs.intValue;
        if (n.text == "<") {
          if (v < hi || (v == hi && !hiStrict)) { hi = v; hiStrict = true; }
        } else if (n.text == "<=") {
          if (v < hi) { hi = v; hiStrict = false; }
        } else if (n.text == ">") {
          if (v > lo || (v == lo && !loStrict)) { lo = v; loStrict = true; }
        } else if (n.text == ">=") {
          if (v > lo) { lo = v; loStrict = false; }
        } else if (n.text == "=") {
          if (v > lo || (v == lo && !loStrict)) { lo = v; loStrict = false; }
          if (v < hi || (v == hi && !hiStrict)) { hi = v; hiStrict = false; }
        }
        if (lo > hi || (lo == hi && (loStrict || hiStrict))) {
          reasonOut = "CHECK constraint on '" + chk.tableName + "." + chk.columnName +
                      "' contradicts predicate (empty integer domain).";
          return true;
        }
      } else if (rhs.kind == RexKind::String && n.text == "=" && !chk.allowedStrings.empty()) {
        bool allowed = false;
        for (const auto &s : chk.allowedStrings) {
          if (s == rhs.text) {
            allowed = true;
            break;
          }
        }
        if (!allowed) {
          reasonOut = "Value '" + rhs.text + "' violates CHECK allowed-set on '" +
                      chk.tableName + "." + chk.columnName + "'.";
          return true;
        }
      }
    }
  }
  return false;
}

bool joinReferencesSatisfyFkElimination(const LogicalPlan &plan,
                                         const RelNode &joinNode,
                                         const std::set<std::size_t> &ancestorTables,
                                         std::string &explanationOut) {
  if (joinNode.inputs.size() != 2) return false;
  if (joinNode.join != compiler::JoinKind::Inner && joinNode.join != compiler::JoinKind::Left) {
    return false;
  }
  const RelNode &left = plan.nodes[joinNode.inputs[0]];
  const RelNode &right = plan.nodes[joinNode.inputs[1]];
  if (left.kind != RelKind::Scan || right.kind != RelKind::Scan) return false;
  if (!right.table.has_value()) return false;
  // Ensure no ancestor node references any column from the right table.
  if (ancestorTables.count(*right.table) > 0) return false;

  const auto leftDef = tableDefForScan(plan, left);
  const auto rightDef = tableDefForScan(plan, right);
  if (!leftDef || !rightDef) return false;

  // Match FK on left table referencing right table's PK / unique key.
  for (const auto &fk : leftDef->foreignKeys) {
    if (toLowerAscii(fk.refTable) != toLowerAscii(rightDef->name)) continue;
    std::set<std::string> refColsLower;
    for (const auto &rc : fk.refColumns) refColsLower.insert(toLowerAscii(rc));
    if (!tableKeyCovers(*rightDef, refColsLower)) continue;

    // For INNER JOIN, FK column must be NOT NULL; for LEFT JOIN, even nullable FK preserves rows!
    bool allNotNull = true;
    for (const auto &fc : fk.columns) {
      if (!isColNotNull(*leftDef, fc)) {
        allNotNull = false;
        break;
      }
    }
    if (joinNode.join == compiler::JoinKind::Inner && !allNotNull) continue;

    // Confirm join predicates equate left FK column with right ref column.
    bool matchedOn = false;
    for (RexId pid : joinNode.rexPredicates) {
      if (pid == 0 || pid >= plan.rex.nodes.size()) continue;
      const auto &pn = plan.rex.nodes[pid];
      if (pn.kind == RexKind::Binary && pn.text == "=" && pn.args.size() == 2) {
        const auto &a = plan.rex.get(pn.args[0]);
        const auto &b = plan.rex.get(pn.args[1]);
        if (a.column && b.column) {
          const std::string al = toLowerAscii(a.column->name);
          const std::string bl = toLowerAscii(b.column->name);
          const std::string fl = toLowerAscii(fk.columns.front());
          const std::string rl = toLowerAscii(fk.refColumns.front());
          if ((al == fl && bl == rl) || (al == rl && bl == fl)) {
            matchedOn = true;
            break;
          }
        }
      }
    }
    if (matchedOn) {
      explanationOut = "Eliminated redundant " +
                       std::string(joinNode.join == compiler::JoinKind::Inner ? "INNER" : "LEFT") +
                       " JOIN to '" + rightDef->name + "': FK '" + leftDef->name + "." +
                       fk.columns.front() + "' -> '" + rightDef->name + "." +
                       fk.refColumns.front() + "' guarantees uniqueness and no right columns are used.";
      return true;
    }
  }
  return false;
}

} // namespace

SemanticOptReport runSemanticQueryOptimization(
    compiler::DialectProfile profile,
    std::string_view sql,
    const compiler::CatalogSnapshot &catalog,
    const compiler::NameResolutionContext &ctx,
    const SemanticOptConfig &config) {
  SemanticOptReport report;
  compiler::LanguageOptions lang;
  const auto comp = compiler::compile(profile.dialect, std::string(sql), lang, &catalog, ctx);
  if (!comp || !comp->ok()) {
    report.optimizedSql = std::string(sql);
    return report;
  }

  report.optimizedPlan = buildLogicalPlan(comp->model);
  lowerAllRelExpressionsToRex(report.optimizedPlan, 32768, false, true);
  if (report.optimizedPlan.root == 0) {
    report.optimizedSql = std::string(sql);
    return report;
  }

  // 1. CHECK constraint domain contradiction pruning.
  if (config.pruneContradictions && !config.checkConstraints.empty()) {
    std::string reason;
    for (const auto &node : report.optimizedPlan.nodes) {
      if (node.kind != RelKind::Filter) continue;
      for (RexId pid : node.rexPredicates) {
        if (checkPredicateContradictsConstraints(report.optimizedPlan.rex, pid,
                                                config.checkConstraints, reason)) {
          RelNode empty;
          empty.kind = RelKind::Values;
          empty.valueCount = 0;
          empty.outputs = report.optimizedPlan.nodes[report.optimizedPlan.root].outputs;
          const RelId emptyId = static_cast<RelId>(report.optimizedPlan.nodes.size());
          report.optimizedPlan.nodes.push_back(std::move(empty));
          report.optimizedPlan.root = emptyId;
          report.planChanged = true;
          report.transformations.push_back(SemanticOptTransformation{
              SemanticOptRuleKind::CheckContradictionPruned,
              "CHECK_CONTRADICTION_PRUNE",
              reason,
              "SELECT /* empty result: CHECK contradiction */ WHERE 1 = 0"});
          break;
        }
      }
      if (report.planChanged) break;
    }
  }

  // 2. Redundant FK JOIN elimination.
  if (config.eliminateRedundantFkJoins &&
      report.optimizedPlan.nodes[report.optimizedPlan.root].kind != RelKind::Values) {
    std::set<std::size_t> ancestorTables;
    RelId cur = report.optimizedPlan.root;
    RelId parent = 0;
    std::size_t parentInputIdx = 0;
    for (int step = 0; step < 32 && cur != 0 && cur < report.optimizedPlan.nodes.size(); ++step) {
      auto &node = report.optimizedPlan.nodes[cur];
      if (node.kind == RelKind::Join) {
        std::string expl;
        if (joinReferencesSatisfyFkElimination(report.optimizedPlan, node, ancestorTables, expl)) {
          const RelId leftChild = node.inputs[0];
          if (parent == 0) {
            report.optimizedPlan.root = leftChild;
          } else {
            report.optimizedPlan.nodes[parent].inputs[parentInputIdx] = leftChild;
          }
          report.planChanged = true;
          report.transformations.push_back(SemanticOptTransformation{
              SemanticOptRuleKind::RedundantFkJoinEliminated,
              "FK_JOIN_ELIMINATION",
              expl,
              ""});
        }
        break;
      }
      collectOutputReferencedTables(report.optimizedPlan, cur, ancestorTables);
      if (node.inputs.empty()) break;
      parent = cur;
      parentInputIdx = 0;
      cur = node.inputs[0];
    }
  }

  // 3. Unique-key redundant DISTINCT elimination.
  if (config.eliminateRedundantDistinct &&
      report.optimizedPlan.nodes[report.optimizedPlan.root].kind != RelKind::Values) {
    bool hasJoin = false;
    std::shared_ptr<const compiler::TableDefinition> singleScanDef;
    for (const auto &n : report.optimizedPlan.nodes) {
      if (n.kind == RelKind::Join) hasJoin = true;
      if (n.kind == RelKind::Scan && !singleScanDef) {
        singleScanDef = tableDefForScan(report.optimizedPlan, n);
      }
    }
    if (!hasJoin && singleScanDef) {
      for (auto &node : report.optimizedPlan.nodes) {
        if ((node.kind == RelKind::Project || node.kind == RelKind::Aggregate) && node.distinct) {
          std::set<std::string> projCols;
          for (const auto &out : node.outputs) projCols.insert(toLowerAscii(out.name));
          if (tableKeyCovers(*singleScanDef, projCols)) {
            node.distinct = false;
            report.planChanged = true;
            report.transformations.push_back(SemanticOptTransformation{
                SemanticOptRuleKind::RedundantDistinctEliminated,
                "UNIQUE_KEY_DISTINCT_ELIMINATION",
                "Removed redundant DISTINCT: projected columns cover PK/UNIQUE key of '" +
                    singleScanDef->name + "'.",
                ""});
          }
        }
      }
    }
  }

  // 4. General correlated subquery unnesting detection & rewrite hint.
  if (config.suggestSubqueryUnnesting) {
    const std::string up = toUpperAscii(sql);
    const bool hasExists = containsWordCI(up, "EXISTS");
    const bool hasSubqueryIn = up.find("IN (SELECT") != std::string::npos ||
                               up.find("IN(SELECT") != std::string::npos;
    if (hasExists) {
      report.transformations.push_back(SemanticOptTransformation{
          SemanticOptRuleKind::CorrelatedSubqueryUnnestable,
          "SUBQUERY_UNNEST_SEMI_JOIN",
          "EXISTS subquery can be unnested into a SEMI JOIN / hash semi-join to avoid per-row execution.",
          "Rewrite EXISTS (SELECT 1 FROM inner_t WHERE inner_t.k = outer_t.k) as INNER JOIN (SELECT DISTINCT k FROM inner_t) s ON s.k = outer_t.k"});
    } else if (hasSubqueryIn) {
      report.transformations.push_back(SemanticOptTransformation{
          SemanticOptRuleKind::CorrelatedSubqueryUnnestable,
          "SUBQUERY_UNNEST_IN_TO_JOIN",
          "IN (SELECT ...) subquery can be unnested to a deduplicated INNER JOIN / SEMI JOIN.",
          "Rewrite WHERE k IN (SELECT k FROM inner_t) as INNER JOIN (SELECT DISTINCT k FROM inner_t) s ON s.k = outer_t.k"});
    }
  }

  // Render optimized SQL if plan changed.
  if (report.planChanged) {
    if (report.optimizedPlan.nodes[report.optimizedPlan.root].kind == RelKind::Values &&
        report.optimizedPlan.nodes[report.optimizedPlan.root].valueCount == 0) {
      report.optimizedSql = "SELECT * FROM (SELECT 1 AS _empty) _v WHERE 1 = 0";
    } else {
      const auto rendered = renderUnifiedRelSql(report.optimizedPlan, report.optimizedPlan.root, profile);
      report.optimizedSql = rendered.sql.empty() ? std::string(sql) : rendered.sql;
    }
  } else {
    report.optimizedSql = std::string(sql);
  }

  return report;
}

const char *semanticOptRuleKindName(SemanticOptRuleKind kind) noexcept {
  switch (kind) {
  case SemanticOptRuleKind::RedundantFkJoinEliminated: return "RedundantFkJoinEliminated";
  case SemanticOptRuleKind::CheckContradictionPruned: return "CheckContradictionPruned";
  case SemanticOptRuleKind::RedundantDistinctEliminated: return "RedundantDistinctEliminated";
  case SemanticOptRuleKind::RedundantGroupByEliminated: return "RedundantGroupByEliminated";
  case SemanticOptRuleKind::CorrelatedSubqueryUnnestable: return "CorrelatedSubqueryUnnestable";
  }
  return "Unknown";
}

} // namespace quesail::sql::optimizer
