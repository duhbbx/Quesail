// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../parser.hpp"

namespace quesail::sql::compiler {

struct OracleCorpusExtensions {
  static bool constraintTail(Parser &p, BasicConstraint<NamePart, QualifiedName> &constraint);
  static bool createMaterializedViewLog(Parser &p, Statement &s, DdlSyntax &d);
  static void viewHeader(Parser &p, DdlSyntax &d);
  static void trailingViewEditioning(Parser &p, DdlSyntax &d);
  static bool columnOption(Parser &p, BasicColumnSpec<NamePart, QualifiedName> &col);
  static ExprId isJsonPredicate(Parser &p, ExprId left, int minimum);
  static ExprId parseCheckExpression(Parser &p);
  static bool alterDatabase(Parser &p, Statement &s, DdlSyntax &d);
};

} // namespace quesail::sql::compiler
