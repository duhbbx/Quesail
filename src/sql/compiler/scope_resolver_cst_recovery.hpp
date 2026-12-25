// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler::scope_detail {

void collectRelationsFromIncompleteCst(
    const cst::GreenNode &green,
    std::string_view source,
    std::size_t cursorOffset,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    CompletionCstContext &result,
    std::set<std::string> &seen,
    std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> *outDepth0Rels = nullptr);

} // namespace quesail::sql::compiler::scope_detail
