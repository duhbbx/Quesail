// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

struct CstEditResult {
  bool ok = true;
  std::string error;
  std::vector<compiler::TextEdit> edits;
  std::string newText;
  std::shared_ptr<const GreenNode> newGreen;
};

/**
 * Lossless CST-backed batch mutation engine.
 * Queues edits against RedNodes (defaulting to textRange() so surrounding trivia
 * and comments are preserved) and validates/sorts/merges edits on commit().
 */
class CstEditor {
public:
  CstEditor(compiler::Dialect dialect,
            std::string_view source,
            std::shared_ptr<const RedNode> root,
            compiler::LanguageOptions options = {},
            GreenNodeCache *cache = nullptr);

  const std::shared_ptr<const RedNode> &root() const noexcept { return root_; }

  std::shared_ptr<const RedNode> findNodeCovering(
      compiler::SourceRange range,
      std::optional<SyntaxKind> requiredKind = std::nullopt) const;
  std::shared_ptr<const RedNode> findExactToken(compiler::SourceRange range) const;

  bool replaceNode(const RedNode &target, std::string replacementSql);
  bool replaceInnerContentPreservingEdgeTrivia(const RedNode &target, std::string newInnerSql);
  bool replaceTokenText(const RedNode &tokenNode, std::string newTokenText);
  bool replaceRange(compiler::SourceRange range, std::string replacementSql);
  bool insertBefore(const RedNode &anchor,
                    std::string sqlText,
                    bool preserveLeadingTrivia = true);
  bool insertAfter(const RedNode &anchor, std::string sqlText);
  bool removeNode(const RedNode &target, bool trimTrailingWhitespace = false);
  bool removeListItem(const RedNode &itemNode);

  std::size_t pendingEditCount() const noexcept { return edits_.size(); }
  bool empty() const noexcept { return edits_.empty(); }

  CstEditResult commit(bool rebuildCst = false) const;

private:
  struct PendingEdit {
    compiler::SourceRange range;
    std::string replacement;
    std::size_t sequence = 0;
  };

  compiler::Dialect dialect_;
  std::string source_;
  std::shared_ptr<const RedNode> root_;
  compiler::LanguageOptions options_;
  GreenNodeCache *cache_ = nullptr;
  std::vector<PendingEdit> edits_;
};

/**
 * Formats the statement covering targetRange while keeping leading/trailing
 * trivia (including comments) and all sibling statements byte-identical.
 */
CstEditResult formatStatementRangePreservingTrivia(
    compiler::Dialect dialect,
    std::string_view source,
    compiler::SourceRange targetRange,
    const compiler::FormatStyle &style = {},
    const compiler::FormatOptions &formatOptions = {},
    GreenNodeCache *cache = nullptr);

/**
 * Formats ONLY the top-level statements overlapping any range in dirtyRanges,
 * leaving untouched sibling statements and edge trivia byte-identical.
 */
CstEditResult formatDirtyRangesPreservingTrivia(
    compiler::Dialect dialect,
    std::string_view source,
    const std::vector<compiler::SourceRange> &dirtyRanges,
    const compiler::FormatStyle &style = {},
    const compiler::FormatOptions &formatOptions = {},
    GreenNodeCache *cache = nullptr);

} // namespace quesail::sql::cst
