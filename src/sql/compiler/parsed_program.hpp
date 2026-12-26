// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

// Transient parser-owned syntax arena moved into lowerAndAnalyze() and dropped
// immediately after semantic lowering completes (never retained on Compilation).
struct ParsedProgram {
  std::vector<ModelExpression> expressions;
  std::vector<ModelStatement> queries;
  std::vector<ModelStatement> items;
  ParsedProgram() : expressions(1) {}
  ExprId addExpr(ModelExpression n) {
    expressions.push_back(std::move(n));
    return static_cast<ExprId>(expressions.size() - 1);
  }
  QueryId addQuery(ModelStatement q) {
    queries.push_back(std::move(q));
    return static_cast<QueryId>(queries.size());
  }
  const ModelExpression &expression(ExprId id) const { return expressions.at(id); }
  ModelExpression &mutableExpression(ExprId id) { return expressions.at(id); }
  const ModelStatement &query(QueryId id) const { return queries.at(id - 1); }
  ModelStatement &mutableQuery(QueryId id) { return queries.at(id - 1); }
  std::size_t exprCount() const { return expressions.size() - 1; }
  std::size_t queryCount() const { return queries.size(); }
};

} // namespace quesail::sql::compiler
