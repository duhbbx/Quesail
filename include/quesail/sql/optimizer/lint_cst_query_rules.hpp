// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

/**
 * Declarative CST-Query-powered lint rules built on Wave 1B S-Expression
 * queries (`quesail/sql/cst/cst_query.hpp`) over zero-copy `SyntaxRef` trees.
 */
std::vector<compiler::Diagnostic> runCstQueryLintRules(
    const cst::GreenNode &root,
    std::string_view source);

} // namespace quesail::sql::optimizer
