// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_syntax_bridge.hpp"

namespace quesail::sql::compiler::model_detail {

const std::string &syntaxIdent(const Compilation &c, IdentifierId id) {
  return c.ast.identifier(id);
}

const Expr &syntaxExpr(const Compilation &c, ExprId id) {
  return c.ast.expression(id);
}

const SelectStatement &syntaxQuery(const Compilation &c, QueryId id) {
  return c.ast.query(id);
}

} // namespace quesail::sql::compiler::model_detail
