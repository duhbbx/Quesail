// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <string_view>

namespace quesail::sql::cst {

/**
 * Pure event-driven fine-grained CST parser (zero ASTContext, zero legacy Parser).
 * Emits a CstEventStream with full expression-, clause-, DML-, DDL-, and
 * procedural-level SyntaxKind nodes and replays it into an immutable,
 * byte-lossless Green CST.
 */
CstParseResult parseSqlCstDirect(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &options = {},
    GreenNodeCache *cache = nullptr);

} // namespace quesail::sql::cst
