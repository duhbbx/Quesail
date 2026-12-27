// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/green_cache.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace quesail::sql::cst::detail {

/**
 * Enhanced subtree-level incremental splicing invoked from trySpliceSubBlock:
 *
 * 1. Single BeginEndBlock inner-statement splicing:
 *    - Node-bearing inner statements (e.g. Oracle / SQL Server CREATE PROCEDURE
 *      whose BeginEndBlock holds UpdateClause/InsertClause/DeleteClause nodes):
 *      reparses only the edited inner statement node and reuses all sibling
 *      GreenNode pointers verbatim.
 *    - Flat-token inner statements (e.g. MySQL CREATE PROCEDURE, Oracle
 *      anonymous BEGIN...END): re-lexes only the edited semicolon-delimited
 *      segment when no compound control keywords are touched and splices it
 *      between exact untouched sibling GreenToken pointers.
 *
 * 2. WITH statement main-query & single-CTE splicing:
 *    - Main query edit strictly after WithClause: preserves WithClause and
 *      every CteDefinition GreenNode pointer verbatim (delegating to
 *      trySpliceQueryClauses when possible, otherwise reparsing only the
 *      trailing main query slice).
 *    - Single-CTE (cteCount == 1) and inner-CTE clause splicing: preserves the
 *      outer query and sibling CTE GreenNode pointers verbatim.
 *
 * Returns {matched: false} whenever exact structural equivalence with a full
 * parseSqlCst cannot be guaranteed.
 */
SubBlockSpliceResult trySpliceSubtreeEnhanced(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    bool insidePackageBody,
    compiler::Dialect dialect,
    std::string_view newText,
    const compiler::LanguageOptions &options,
    std::uint64_t contextDigest,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache);

} // namespace quesail::sql::cst::detail
