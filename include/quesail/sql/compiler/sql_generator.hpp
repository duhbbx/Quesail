// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "model_ir.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

struct GenerationOptions {
  std::size_t maxBytes = 2 * 1024 * 1024, maxNesting = 128, maxVisits = 250000;
  std::function<bool()> shouldStop;
  struct LocalName {
    std::string scope, name;
    std::size_t positional = 0; // PostgreSQL parameter declared without a name.
  };
  std::vector<LocalName> localNames;
  bool compactExpressions = false;
};
struct GeneratedSql {
  std::string sql;
  std::vector<Diagnostic> diagnostics;
  bool ok() const { return diagnostics.empty(); }
};
// Generates canonical SQL solely from the owning IR. Unsupported constructs or
// unsafe cross-dialect semantics fail atomically with no partial SQL output.
GeneratedSql generateSql(const ModelProgram &, Dialect target,
                         GenerationOptions options = {});
GeneratedSql generateSql(const ModelProgram &, DialectProfile target,
                         GenerationOptions options = {});
// The resolver gets every column name or positional output reference in
// this expression. Returned components are always quoted as identifiers.
using ExpressionColumnResolver = std::function<std::optional<std::vector<std::string>>(QueryId, ExprId)>;
// An optional backend can supply an already rendered nested SELECT, without a semicolon.
using ExpressionQueryResolver = std::function<std::optional<std::string>(QueryId)>;
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, Dialect,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, DialectProfile,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateTypeSql(const BasicTypeSpec<std::vector<std::string>> &, Dialect);

} // namespace quesail::sql::compiler
