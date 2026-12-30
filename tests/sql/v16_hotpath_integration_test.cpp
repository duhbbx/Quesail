// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/lint_cst_query_rules.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql;

namespace {

void testIncrementalSessionWideProjectionAndCte() {
  std::string sql = "SELECT ";
  for (int i = 0; i < 200; ++i) {
    if (i > 0) sql += ", ";
    sql += "col_" + std::to_string(i);
  }
  sql += " FROM wide_table WHERE col_0 = 1;";

  cst::IncrementalCstSession session(compiler::Dialect::PostgreSQL, sql);
  const std::size_t editPos = sql.find("col_100");
  CHECK(editPos != std::string::npos);

  const auto stats = session.applyEdit(cst::TextChange{
      compiler::SourceRange{editPos, editPos + 7},
      "col_100_v2"});
  CHECK(session.greenRoot() != nullptr);
  CHECK(session.greenRoot()->toText() == session.text());
  CHECK(stats.reusedNodeCount > 0 || stats.reusedInnerBlocks > 0);
  std::cout << "[PASS] IncrementalCstSession 200-col edit: reusedNodes=" << stats.reusedNodeCount
            << " reusedBlocks=" << stats.reusedInnerBlocks
            << " totalNodes=" << stats.totalNodeCount << "\n";
}

void testCstQueryLintRules() {
  {
    const std::string sql = "SELECT * FROM orders;";
    cst::IncrementalCstSession s(compiler::Dialect::PostgreSQL, sql);
    CHECK(s.greenRoot() != nullptr);
    const auto diags = optimizer::runCstQueryLintRules(*s.greenRoot(), sql);
    bool sawStar = false;
    for (const auto &d : diags) {
      if (d.ruleId == "V16_CSTQ_SELECT_STAR") sawStar = true;
    }
    CHECK(sawStar);
  }
  {
    const std::string sql = "SELECT COUNT(*) FROM orders;";
    cst::IncrementalCstSession s(compiler::Dialect::PostgreSQL, sql);
    CHECK(s.greenRoot() != nullptr);
    const auto diags = optimizer::runCstQueryLintRules(*s.greenRoot(), sql);
    for (const auto &d : diags) {
      CHECK(d.ruleId != "V16_CSTQ_SELECT_STAR");
    }
  }
  {
    const std::string sql = "DELETE FROM orders;";
    cst::IncrementalCstSession s(compiler::Dialect::PostgreSQL, sql);
    CHECK(s.greenRoot() != nullptr);
    const auto diags = optimizer::runCstQueryLintRules(*s.greenRoot(), sql);
    bool sawDel = false;
    for (const auto &d : diags) {
      if (d.ruleId == "V16_CSTQ_DELETE_NO_WHERE") sawDel = true;
    }
    CHECK(sawDel);
  }
  std::cout << "[PASS] CstQueryLintRules: SELECT_STAR, COUNT(*)-safe, DELETE_NO_WHERE verified\n";
}

} // namespace

int main() {
  testIncrementalSessionWideProjectionAndCte();
  testCstQueryLintRules();
  std::cout << "ALL v16 hot-path integration tests passed.\n";
  return 0;
}
