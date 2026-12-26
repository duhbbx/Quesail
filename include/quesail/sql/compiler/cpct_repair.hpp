// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include <vector>

namespace quesail::sql::compiler {

/**
 * Bounded local CPCT+ minimum-cost syntax repair around a diagnostic token
 * window (+/- 8 tokens). Generates high-confidence QuickFixes verified by a
 * lightweight re-parse budget (<= 16 candidates per diagnostic).
 */
std::vector<QuickFix> suggestLocalSyntaxRepairs(
    Dialect dialect,
    std::string_view source,
    const std::vector<Token> &tokens,
    const Diagnostic &diag,
    std::size_t baselineErrorCount,
    const LanguageOptions &options = {},
    const CatalogSnapshot *catalog = nullptr,
    const NameResolutionContext &names = {});

} // namespace quesail::sql::compiler
