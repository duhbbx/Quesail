// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace quesail::sql::cst {

/**
 * Stable location-independent handle tying a semantic AST/IR element or
 * diagnostic to its lossless RedNode in a CST snapshot.
 */
struct SyntaxPtr {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range{};

  bool valid() const noexcept { return range.end > range.begin; }
  bool operator==(const SyntaxPtr &other) const noexcept {
    return kind == other.kind && range.begin == other.range.begin && range.end == other.range.end;
  }
  bool operator!=(const SyntaxPtr &other) const noexcept { return !(*this == other); }

  std::shared_ptr<const RedNode> resolve(const RedNode &root) const;
};

struct SemanticAnchor {
  enum class Kind { Statement, Projection, Expression, TableRef, Cte, Diagnostic };

  Kind kind = Kind::Expression;
  compiler::QueryId queryId = 0;
  std::size_t index = 0;
  compiler::SourceRange range{};
  SyntaxPtr syntax;
  std::optional<compiler::SqlType> inferredType;
  std::string symbolName;
};

/**
 * Bidirectional mapping between Model/AST semantics (statements, expressions,
 * table references, CTEs, diagnostics) and lossless CST RedNodes.
 */
class SyntaxMap {
public:
  static SyntaxMap build(const std::shared_ptr<const RedNode> &cstRoot,
                         const compiler::Compilation &compilation);

  // AST / Model -> CST
  std::optional<SyntaxPtr> syntaxForStatement(compiler::QueryId queryId) const;
  std::optional<SyntaxPtr> syntaxForExpression(compiler::QueryId queryId,
                                               compiler::ExprId exprId) const;
  std::optional<SyntaxPtr> syntaxForTable(compiler::QueryId queryId,
                                          std::size_t tableIndex) const;
  std::optional<SyntaxPtr> syntaxForDiagnostic(std::size_t diagIndex) const;

  std::shared_ptr<const RedNode> resolveStatement(const RedNode &root,
                                                  compiler::QueryId queryId) const;
  std::shared_ptr<const RedNode> resolveExpression(const RedNode &root,
                                                   compiler::QueryId queryId,
                                                   compiler::ExprId exprId) const;

  // CST -> AST / Model
  std::vector<SemanticAnchor> semanticsForNode(const RedNode &node) const;
  std::optional<SemanticAnchor> deepestSemanticAt(std::size_t byteOffset) const;
  std::size_t anchorCount() const noexcept { return anchors_.size(); }

private:
  std::vector<SemanticAnchor> anchors_;
  std::unordered_map<compiler::QueryId, std::size_t> stmtAnchor_;
  std::unordered_map<std::uint64_t, std::size_t> exprAnchor_;
  std::unordered_map<std::uint64_t, std::size_t> tableAnchor_;
  std::unordered_map<std::size_t, std::size_t> diagAnchor_;
};

} // namespace quesail::sql::cst
