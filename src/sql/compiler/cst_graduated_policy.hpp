// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <string_view>

namespace quesail::sql::compiler {

namespace cst_model_detail {
struct TokenSlice;
}

// Temporary Phase J/K double-track policy isolated from compile_driver.cpp and
// cst_model_lowering.cpp so Phase K5 can remove it in one step.
bool isStrictCstGraduated(Dialect dialect, const LanguageOptions &options) noexcept;

bool isGraduatedDialectEligible(Dialect dialect,
                                const cst::GreenNode &green,
                                const CatalogSnapshot *catalog,
                                const LanguageOptions &options = {});

bool hasUnsupportedDirectCstClauseTokens(const cst_model_detail::TokenSlice *tokensData,
                                         std::size_t tokenCount,
                                         bool isSqlite);

} // namespace quesail::sql::compiler
