// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

struct IncrementalListStats {
  std::size_t totalItems = 0;
  std::size_t reusedItems = 0;
  std::size_t reparsedItems = 0;
  bool byteLossless = false;

  double reuseRatio() const noexcept {
    return totalItems == 0 ? 0.0 : static_cast<double>(reusedItems) / static_cast<double>(totalItems);
  }
};

struct IncrementalListResult {
  std::shared_ptr<const GreenNode> root;
  IncrementalListStats stats;
};

/**
 * Splits a comma-separated list green node (e.g., wide SELECT projection list
 * or multi-CTE WITH clause) at top-level commas, reparses ONLY the item(s)
 * overlapping [editBegin, editEnd) in the new source string, and splices all
 * untouched sibling GreenNodes by pointer in O(1).
 */
IncrementalListResult reparseCommaSeparatedListIncremental(
    const std::shared_ptr<const GreenNode> &oldListNode,
    std::string_view oldText,
    std::string_view newText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd,
    SyntaxKind listKind,
    const std::function<std::shared_ptr<const GreenNode>(std::string_view itemText)> &reparseItem);

IncrementalListResult reparseSelectProjectionIncremental(
    const std::shared_ptr<const GreenNode> &oldSelectList,
    std::string_view oldListText,
    std::string_view newListText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd);

IncrementalListResult reparseWithCteListIncremental(
    const std::shared_ptr<const GreenNode> &oldWithList,
    std::string_view oldListText,
    std::string_view newListText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd);

} // namespace quesail::sql::cst
