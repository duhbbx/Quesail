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
#include <unordered_map>
#include <utility>
#include <vector>

namespace quesail::sql::compiler::scope_detail {

void inferCteColumnsFromBody(
    Dialect dialect,
    std::string_view body,
    LanguageOptions options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    const std::unordered_map<std::string, std::shared_ptr<TableDefinition>> &priorCtes,
    TableDefinition &outDef);

void collectCteDefsFromTokens(
    Dialect dialect,
    const std::vector<Token> &tokens,
    std::string_view source,
    std::size_t sentinelBegin,
    LanguageOptions options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::vector<std::string> &outCtes,
    std::unordered_map<std::string, std::shared_ptr<TableDefinition>> &cteDefs,
    std::vector<ScopeEntry> &outSymbols,
    std::set<std::string> &seenSymbols);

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
