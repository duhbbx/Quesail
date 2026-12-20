// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/model_ir.hpp"

namespace quesail::sql::compiler {
std::optional<std::int64_t> exactSignedIntegerLiteral(const ModelStatement &,
                                                      ExprId, bool allowString = false);

// Restrict the magnitude to INT_MAX: in some engines -2147483648 is
// parsed as unary minus on a positive decimal or bigint.
std::optional<std::int64_t> portableIntegerLiteral(const ModelStatement &, ExprId);

// A fixed-point literal inside MySQL DECIMAL limits. Do not use a double
// to decide truthiness or to compare the scale of two exact SQL literals.
struct MySqlDecimalLiteral {
  std::size_t scale;
  bool nonzero;
};
std::optional<MySqlDecimalLiteral> mySqlDecimalLiteral(const ModelStatement &, ExprId);

// CHOOSE uses one-based indices. Zero means a proven NULL or out-of-list
// index. An empty optional means that conversion to INT is not proven.
std::optional<std::size_t> sqlServerChoicePosition(const ModelStatement &, const ModelExpression &);
// Folding requires literal choices. Translation may additionally preserve
// already bound, signed integer columns when their type table is available.
bool sqlServerIntegerChoices(const ModelStatement &, const ModelExpression &, const ModelProgram * = nullptr);

// A proven first-match outcome. A missing default is an implicit NULL.
// Oracle converts the other results to VARCHAR2 when the first is NULL.
struct LiteralDecode {
  bool resultIsNull;
  bool numericResult;
};
std::optional<LiteralDecode> literalDecode(DialectProfile, const ModelStatement &,
                                           const ModelExpression &);

// Return the selected literal only if both the selected and the unselected
// arms can be evaluated without side effects or implicit string coercion.
std::optional<ExprId> literalNullChoice(DialectProfile, const ModelStatement &,
                                        const ModelExpression &);
} // namespace quesail::sql::compiler
