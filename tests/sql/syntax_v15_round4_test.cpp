// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace quesail::sql::compiler;
using namespace quesail::sql::cst;

std::vector<const GreenNode *> collectClausePointers(const std::shared_ptr<const GreenNode> &root) {
  std::vector<const GreenNode *> out;
  if (!root) return out;
  for (const auto &ch : root->children) {
    if (!std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) continue;
    const auto &stmt = std::get<std::shared_ptr<const GreenNode>>(ch);
    if (!stmt || stmt->kind != SyntaxKind::Statement) continue;
    for (const auto &sc : stmt->children) {
      if (!std::holds_alternative<std::shared_ptr<const GreenNode>>(sc)) continue;
      const auto &clause = std::get<std::shared_ptr<const GreenNode>>(sc);
      if (clause) out.push_back(clause.get());
    }
  }
  return out;
}

void testSingleSelectClauseSplitSplice() {
  // Build a ~500-line multi-clause SELECT with WITH, SELECT, FROM, WHERE, GROUP BY, HAVING, ORDER BY, LIMIT.
  std::string sql;
  sql += "WITH base_data AS (\n  SELECT id, grp, amount\n  FROM raw_orders\n)\n";
  sql += "SELECT\n";
  for (int i = 0; i < 160; ++i) {
    sql += (i == 0 ? "  " : "  , ");
    sql += "COALESCE(amount, 0) + " + std::to_string(i) + " AS c_" + std::to_string(i) + "\n";
  }
  sql += "FROM base_data\n";
  sql += "WHERE\n";
  for (int i = 0; i < 160; ++i) {
    sql += (i == 0 ? "  " : "  AND ");
    sql += "amount >= " + std::to_string(i) + "\n";
  }
  sql += "  AND id = 424242\n";
  sql += "GROUP BY\n";
  for (int i = 0; i < 80; ++i) {
    sql += (i == 0 ? "  " : "  , ");
    sql += "grp\n";
  }
  sql += "HAVING COUNT(*) > 1\n";
  sql += "ORDER BY id DESC\n";
  sql += "LIMIT 50;";

  IncrementalCstSession session(Dialect::PostgreSQL, sql);
  const auto beforeRoot = session.greenRoot();
  assert(beforeRoot && beforeRoot->toText() == sql);
  const auto beforeClauses = collectClausePointers(beforeRoot);
  assert(beforeClauses.size() >= 6);

  const std::string needle = "424242";
  const std::size_t pos = sql.find(needle);
  assert(pos != std::string::npos);

  const auto stats = session.applyEdit({{pos, pos + needle.size()}, "987654321"});
  const auto afterRoot = session.greenRoot();
  assert(afterRoot != nullptr);
  assert(afterRoot->toText() == session.text());

  const auto afterClauses = collectClausePointers(afterRoot);
  assert(afterClauses.size() == beforeClauses.size());

  std::size_t identicalPtrs = 0;
  for (std::size_t i = 0; i < beforeClauses.size(); ++i) {
    if (beforeClauses[i] == afterClauses[i]) ++identicalPtrs;
  }
  const double reuseRatio =
      beforeClauses.empty() ? 0.0 : (100.0 * static_cast<double>(identicalPtrs) /
                                     static_cast<double>(beforeClauses.size()));
  std::cout << "  E2 Clause Split & Splice OK (clauses=" << beforeClauses.size()
            << ", ptrReused=" << identicalPtrs << ", reuse=" << reuseRatio
            << "%, innerReused=" << stats.reusedInnerBlocks
            << ", innerReparsed=" << stats.reparsedInnerBlocks << ")\n";
  assert(identicalPtrs * 10 > beforeClauses.size() * 7); // > 70% exact GreenNode pointer reuse!
  assert(stats.reusedInnerBlocks > 0 && stats.reparsedInnerBlocks == 1);
}

} // namespace

int main() {
  testSingleSelectClauseSplitSplice();
  std::cout << "quesail-sql-syntax-v15-round4 passed\n";
  return 0;
}
