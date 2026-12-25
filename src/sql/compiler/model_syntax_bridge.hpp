// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <string>

namespace quesail::sql::compiler::model_detail {

// Narrow read-only bridge isolating model*.cpp from direct Compilation::ast /
// ASTContext access so model lowering can be switched to CST-backed storage
// without editing semantic-lowering call sites.
const std::string &syntaxIdent(const Compilation &c, IdentifierId id);
const Expr &syntaxExpr(const Compilation &c, ExprId id);
const SelectStatement &syntaxQuery(const Compilation &c, QueryId id);

} // namespace quesail::sql::compiler::model_detail
