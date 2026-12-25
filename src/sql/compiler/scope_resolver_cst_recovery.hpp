// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <set>
#include <string>
#include <string_view>

namespace quesail::sql::compiler::scope_detail {

void collectRelationsFromIncompleteCst(
    const cst::GreenNode &green,
    std::string_view source,
    std::size_t cursorOffset,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    CompletionCstContext &result,
    std::set<std::string> &seen);

} // namespace quesail::sql::compiler::scope_detail
