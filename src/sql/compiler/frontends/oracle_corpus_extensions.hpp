// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../parser/parser.hpp"

namespace quesail::sql::compiler {

struct OracleCorpusExtensions {
  static bool constraintTail(Parser &p, BasicConstraint<std::string, std::vector<std::string>> &constraint);
  static bool createMaterializedViewLog(Parser &p, ModelStatement &s, ModelDdl &d);
  static void viewHeader(Parser &p, ModelDdl &d);
  static void trailingViewEditioning(Parser &p, ModelDdl &d);
  static bool columnOption(Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &col);
  static ExprId isJsonPredicate(Parser &p, ExprId left, int minimum);
  static ExprId parseCheckExpression(Parser &p);
  static bool alterDatabase(Parser &p, ModelStatement &s, ModelDdl &d);
private:
  static void skipBalancedStorage(Parser &p);
  static bool consumeConstraintStorage(Parser &p);
};

} // namespace quesail::sql::compiler
