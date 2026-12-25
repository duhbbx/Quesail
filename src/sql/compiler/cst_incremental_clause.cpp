// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_incremental_clause.hpp"
#include "quesail/sql/compiler/recovery_set.hpp"
#include <cctype>
#include <vector>

namespace quesail::sql::cst::detail {
namespace {

bool isQueryClauseKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::WithClause:
  case SyntaxKind::SelectClause:
  case SyntaxKind::FromClause:
  case SyntaxKind::JoinClause:
  case SyntaxKind::WhereClause:
  case SyntaxKind::GroupByClause:
  case SyntaxKind::HavingClause:
  case SyntaxKind::WindowClause:
  case SyntaxKind::OrderByClause:
  case SyntaxKind::LimitClause:
  case SyntaxKind::ReturningClause:
    return true;
  default:
    return false;
  }
}

std::size_t childWidth(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

void flattenClauseTokens(const std::shared_ptr<const GreenNode> &node,
                         std::vector<std::shared_ptr<const GreenToken>> &out) {
  if (!node) return;
  for (const auto &ch : node->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (tk && tk->kind != SyntaxKind::EndOfFile) out.push_back(tk);
    } else {
      flattenClauseTokens(std::get<std::shared_ptr<const GreenNode>>(ch), out);
    }
  }
}

std::size_t leadingKeywordEnd(const std::shared_ptr<const GreenNode> &clause,
                              std::size_t clauseAbsBegin) {
  std::size_t off = clauseAbsBegin;
  for (const auto &ch : clause->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (!tk) continue;
      if (tk->tokenKind == compiler::TokenKind::Word) {
        return off + tk->leadingWidthBytes() + tk->text.size();
      }
      off += tk->widthBytes();
    } else {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      const std::size_t nested = leadingKeywordEnd(sub, off);
      if (nested > off) return nested;
      off += sub->widthBytes;
    }
  }
  return clauseAbsBegin;
}

bool clauseSliceIsSafe(std::string_view slice,
                       const std::vector<std::shared_ptr<const GreenToken>> &tokens) {
  if (tokens.empty()) return false;
  int parenDepth = 0;
  std::size_t sigCount = 0;
  const auto boundary = compiler::RecoverySet::queryClauseBoundary()
                            .with(compiler::RecoveryAnchor::Select);
  for (const auto &tk : tokens) {
    if (!tk) continue;
    if (tk->hasError || tk->kind == SyntaxKind::Semicolon) return false;
    if (tk->tokenKind == compiler::TokenKind::Symbol) {
      if (tk->text == "(") ++parenDepth;
      else if (tk->text == ")") {
        if (parenDepth == 0) return false;
        --parenDepth;
      }
    }
    if (sigCount > 0 && parenDepth == 0 && tk->tokenKind == compiler::TokenKind::Word) {
      const std::string u =
          toUpperAscii(tk->value.empty() ? std::string_view(tk->text) : std::string_view(tk->value));
      if (boundary.matches(u)) return false;
    }
    if (tk->tokenKind != compiler::TokenKind::Comment) ++sigCount;
  }
  // Reject unclosed single-quoted strings or unbalanced parens.
  if (parenDepth != 0) return false;
  std::size_t total = 0;
  for (const auto &tk : tokens) total += tk->widthBytes();
  return total == slice.size();
}

} // namespace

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
    bool preferMainParserEvents) {
  if (!stmtNode || stmtNode->kind != SyntaxKind::Statement || stmtNode->hasErrors) return {};

  std::size_t clauseCount = 0;
  std::size_t editedIdx = std::size_t(-1);
  std::size_t editedBegin = 0;
  std::size_t editedEnd = 0;
  std::size_t off = stmtAbsBegin;

  for (std::size_t i = 0; i < stmtNode->children.size(); ++i) {
    const std::size_t w = childWidth(stmtNode->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(stmtNode->children[i])) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(stmtNode->children[i]);
      if (sub && isQueryClauseKind(sub->kind)) {
        ++clauseCount;
        if (editedIdx == std::size_t(-1) && off <= editBegin && editEnd <= off + w) {
          editedIdx = i;
          editedBegin = off;
          editedEnd = off + w;
        }
      }
    }
    off += w;
  }

  if (clauseCount < 2 || editedIdx == std::size_t(-1)) return {};

  const auto &oldClause =
      std::get<std::shared_ptr<const GreenNode>>(stmtNode->children[editedIdx]);
  if (!oldClause || oldClause->hasErrors || !oldClause->diagnostics.empty()) return {};

  // Ensure the edit does not touch the clause's leading keyword.
  const std::size_t kwEnd = leadingKeywordEnd(oldClause, editedBegin);
  if (editBegin < kwEnd || editEnd > editedEnd) return {};

  const std::ptrdiff_t newClauseLenS =
      static_cast<std::ptrdiff_t>(oldClause->widthBytes) + delta;
  if (newClauseLenS <= 0) return {};
  const std::size_t newClauseLen = static_cast<std::size_t>(newClauseLenS);
  if (editedBegin + newClauseLen > newText.size()) return {};

  const std::string_view newClauseSlice(newText.data() + editedBegin, newClauseLen);

  // Verify token safety (balanced parens, no stray semicolons or boundary keywords).
  const auto lexCheck = parseSqlCst(dialect, newClauseSlice, options, nodeCache,
                                    /*preferMainParserEvents=*/false);
  if (!lexCheck.green) return {};
  std::vector<std::shared_ptr<const GreenToken>> flatTokens;
  flattenClauseTokens(lexCheck.green, flatTokens);
  if (!clauseSliceIsSafe(newClauseSlice, flatTokens)) return {};

  // Reparse inside a minimal zero-separator synthetic host query so nested
  // expression/subquery GreenNodes match a full parse structurally.
  std::string wrapped;
  switch (oldClause->kind) {
  case SyntaxKind::WhereClause:
  case SyntaxKind::GroupByClause:
  case SyntaxKind::HavingClause:
  case SyntaxKind::WindowClause:
  case SyntaxKind::OrderByClause:
  case SyntaxKind::LimitClause:
    wrapped = "SELECT 1 FROM (t)" + std::string(newClauseSlice) + ";";
    break;
  case SyntaxKind::FromClause:
    wrapped = "SELECT (1)" + std::string(newClauseSlice) + ";";
    break;
  case SyntaxKind::SelectClause:
    wrapped = std::string(newClauseSlice) + " FROM (t);";
    break;
  default:
    break;
  }

  std::shared_ptr<const GreenNode> newClause;
  if (!wrapped.empty()) {
    const auto reparsed = parseSqlCst(dialect, wrapped, options, nodeCache,
                                      preferMainParserEvents);
    if (reparsed.green) {
      const auto findClause = [&](auto &&self, const GreenNode &g) -> void {
        if (newClause) return;
        if (g.kind == oldClause->kind && g.widthBytes == newClauseLen &&
            g.toText() == newClauseSlice) {
          newClause = g.shared_from_this();
          return;
        }
        for (const auto &ch : g.children) {
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
            if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
              self(self, *sub);
            }
          }
        }
      };
      findClause(findClause, *reparsed.green);
    }
  }
  if (!newClause) {
    // Only fall back to flat token rebuild if the original clause itself was flat.
    for (const auto &ch : oldClause->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) return {};
    }
    std::vector<GreenNode::Child> clauseChildren;
    clauseChildren.reserve(flatTokens.size());
    for (auto &tk : flatTokens) clauseChildren.push_back(std::move(tk));
    newClause = nodeCache
                    ? nodeCache->internNode(oldClause->kind, std::move(clauseChildren), {},
                                            false, false, true)
                    : GreenNode::make(oldClause->kind, std::move(clauseChildren), {},
                                      false, false, true);
  }
  if (!newClause || newClause->widthBytes != newClauseLen ||
      newClause->toText() != newClauseSlice) {
    return {};
  }

  std::vector<GreenNode::Child> updated = stmtNode->children;
  updated[editedIdx] = std::move(newClause);
  auto rebuiltStmt = nodeCache
                         ? nodeCache->internNode(stmtNode->kind, std::move(updated), {},
                                                 false, stmtNode->endsWithSemicolon,
                                                 stmtNode->cleanBoundary)
                         : GreenNode::make(stmtNode->kind, std::move(updated), {},
                                           false, stmtNode->endsWithSemicolon,
                                           stmtNode->cleanBoundary);
  if (!rebuiltStmt) return {};

  return ClauseSpliceRes{true, std::move(rebuiltStmt), clauseCount - 1, 1};
}

} // namespace quesail::sql::cst::detail
