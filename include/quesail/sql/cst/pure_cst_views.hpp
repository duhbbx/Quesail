// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

// Taxonomy classification helpers for pure-CST lowering and tooling.
bool isExpressionSyntaxKind(SyntaxKind kind) noexcept;
bool isStatementSyntaxKind(SyntaxKind kind) noexcept;
bool isClauseSyntaxKind(SyntaxKind kind) noexcept;
bool isDialectClauseSyntaxKind(SyntaxKind kind) noexcept;

struct ParsedNamePart {
  std::string text;
  bool quoted = false;
  compiler::SourceRange range{};
};

/**
 * Lightweight stack-allocated cursor over the direct children of a SyntaxRef,
 * skipping Missing and EndOfFile placeholders so stateless CST lowerers can
 * walk fine-grained GreenNode children with zero intermediate AST structs.
 */
class SyntaxCursor {
public:
  explicit SyntaxCursor(SyntaxRef parent);

  bool eof() const noexcept { return index_ >= items_.size(); }
  std::size_t position() const noexcept { return index_; }
  std::size_t size() const noexcept { return items_.size(); }
  std::size_t remaining() const noexcept { return eof() ? 0 : items_.size() - index_; }

  SyntaxRef peek(std::size_t lookahead = 0) const noexcept;
  bool atKind(SyntaxKind kind, std::size_t lookahead = 0) const noexcept;
  bool atWord(std::string_view upperWord, std::size_t lookahead = 0) const noexcept;
  bool atSymbol(std::string_view sym, std::size_t lookahead = 0) const noexcept;

  SyntaxRef consume() noexcept;
  bool eatWord(std::string_view upperWord) noexcept;
  bool eatSymbol(std::string_view sym) noexcept;

private:
  std::vector<SyntaxRef> items_;
  std::size_t index_ = 0;
};

// Stateless zero-copy readers over GreenNode / SyntaxRef subtrees.
std::string extractUnquotedIdentifier(SyntaxRef ref, bool *outQuoted = nullptr);
std::vector<ParsedNamePart> extractQualifiedNameParts(SyntaxRef ref);
std::vector<SyntaxRef> collectSignificantTokens(SyntaxRef ref);
std::optional<SyntaxRef> findFirstDescendantOfKind(SyntaxRef ref, SyntaxKind kind);

#define QUESAIL_DEFINE_PURE_CST_VIEW(ViewName, ExpectedKind)                  \
  class ViewName : public SyntaxRef {                                         \
  public:                                                                     \
    using SyntaxRef::SyntaxRef;                                               \
    explicit ViewName(SyntaxRef ref) noexcept : SyntaxRef(ref) {}             \
    static bool canCast(SyntaxKind k) noexcept { return k == ExpectedKind; }  \
  }

// Typed zero-copy views for specialized Dialect*Statement nodes.
QUESAIL_DEFINE_PURE_CST_VIEW(DialectAdminDdlStmtRef, SyntaxKind::DialectAdminDdlStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectGrantStmtRef, SyntaxKind::DialectGrantStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectMaintenanceStmtRef, SyntaxKind::DialectMaintenanceStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectSessionStmtRef, SyntaxKind::DialectSessionStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectDataTransferStmtRef, SyntaxKind::DialectDataTransferStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectDmlStmtRef, SyntaxKind::DialectDmlStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectDynamicExecStmtRef, SyntaxKind::DialectDynamicExecStatement);
QUESAIL_DEFINE_PURE_CST_VIEW(DialectExplainStmtRef, SyntaxKind::DialectExplainStatement);

// Typed zero-copy views for fine-grained core expression & clause nodes.
QUESAIL_DEFINE_PURE_CST_VIEW(BetweenExprRef, SyntaxKind::BetweenExpr);
QUESAIL_DEFINE_PURE_CST_VIEW(InExprRef, SyntaxKind::InExpr);
QUESAIL_DEFINE_PURE_CST_VIEW(IsNullExprRef, SyntaxKind::IsNullExpr);
QUESAIL_DEFINE_PURE_CST_VIEW(ExistsExprRef, SyntaxKind::ExistsExpr);
QUESAIL_DEFINE_PURE_CST_VIEW(OrderItemRef, SyntaxKind::OrderItem);
QUESAIL_DEFINE_PURE_CST_VIEW(TableSourceRef, SyntaxKind::TableSourceNode);
QUESAIL_DEFINE_PURE_CST_VIEW(AliasClauseRef, SyntaxKind::AliasClause);
QUESAIL_DEFINE_PURE_CST_VIEW(OnClauseRef, SyntaxKind::OnClause);
QUESAIL_DEFINE_PURE_CST_VIEW(UsingClauseRef, SyntaxKind::UsingClause);
QUESAIL_DEFINE_PURE_CST_VIEW(WhenClauseRef, SyntaxKind::WhenClause);
QUESAIL_DEFINE_PURE_CST_VIEW(ElseClauseRef, SyntaxKind::ElseClause);
QUESAIL_DEFINE_PURE_CST_VIEW(NameExprRef, SyntaxKind::NameExpr);
QUESAIL_DEFINE_PURE_CST_VIEW(NumberLiteralRef, SyntaxKind::NumberLiteral);
QUESAIL_DEFINE_PURE_CST_VIEW(StringLiteralRef, SyntaxKind::StringLiteral);

#undef QUESAIL_DEFINE_PURE_CST_VIEW

} // namespace quesail::sql::cst
