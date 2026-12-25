// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <string>

namespace quesail::sql::cst::detail {

struct ClauseSpliceRes {
  bool matched = false;
  std::shared_ptr<const GreenNode> newNode;
  std::size_t reusedClauses = 0;
  std::size_t reparsedClauses = 0;
};

/**
 * Single-SELECT clause-level Split & Splice incremental reuse.
 *
 * When a Statement contains >= 3 top-level query clause GreenNodes and an edit
 * stays strictly inside one clause (without modifying its leading keyword,
 * breaking quote/paren balance, or introducing a top-level clause boundary),
 * only that clause slice is re-tokenized and spliced back between the exact
 * untouched sibling GreenNode pointers.
 */
ClauseSpliceRes trySpliceQueryClauses(
    const std::shared_ptr<const GreenNode> &stmtNode,
    std::size_t stmtAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    compiler::Dialect dialect,
    const std::string &newText,
    const compiler::LanguageOptions &options,
    GreenNodeCache *nodeCache,
    bool preferMainParserEvents = false);

} // namespace quesail::sql::cst::detail
