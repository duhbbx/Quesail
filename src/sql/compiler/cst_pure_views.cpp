// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/pure_cst_views.hpp"
#include <cctype>

namespace quesail::sql::cst {
namespace {

using compiler::TokenKind;

bool eqAsciiUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

std::string unquoteWithDoubledEscape(std::string_view inner, char quoteChar) {
  std::string out;
  out.reserve(inner.size());
  for (std::size_t i = 0; i < inner.size(); ++i) {
    if (inner[i] == quoteChar && i + 1 < inner.size() && inner[i + 1] == quoteChar) {
      out.push_back(quoteChar);
      ++i;
    } else {
      out.push_back(inner[i]);
    }
  }
  return out;
}

void collectTokensRec(SyntaxRef ref, std::vector<SyntaxRef> &out) {
  if (!ref || ref.isMissing()) return;
  if (ref.isToken()) {
    if (ref.kind() != SyntaxKind::EndOfFile) out.push_back(ref);
    return;
  }
  for (const auto ch : ref.children()) {
    collectTokensRec(ch, out);
  }
}

std::optional<SyntaxRef> findFirstRec(SyntaxRef ref, SyntaxKind kind) {
  if (!ref || !ref.isNode()) return std::nullopt;
  for (const auto ch : ref.children()) {
    if (ch.kind() == kind) return ch;
    if (ch.isNode()) {
      if (auto nested = findFirstRec(ch, kind)) return nested;
    }
  }
  return std::nullopt;
}

} // namespace

bool isExpressionSyntaxKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::FunctionCall:
  case SyntaxKind::CaseExpression:
  case SyntaxKind::BinaryExpression:
  case SyntaxKind::UnaryExpression:
  case SyntaxKind::SubqueryExpression:
  case SyntaxKind::ParenthesizedGroup:
  case SyntaxKind::CastExpression:
  case SyntaxKind::LiteralExpression:
  case SyntaxKind::OverClause:
  case SyntaxKind::QualifiedName:
    return true;
  default:
    return (kind >= SyntaxKind::BetweenExpr && kind <= SyntaxKind::AggregateInputOrderClause);
  }
}

bool isStatementSyntaxKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::Statement:
  case SyntaxKind::IfStatement:
  case SyntaxKind::LoopStatement:
  case SyntaxKind::ReturnStatement:
  case SyntaxKind::AssignStatement:
  case SyntaxKind::CallStatement:
  case SyntaxKind::EmbeddedSqlStatement:
  case SyntaxKind::VarDecl:
  case SyntaxKind::CursorDecl:
    return true;
  default:
    return isDialectStatementKind(kind);
  }
}

bool isClauseSyntaxKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::WithClause:
  case SyntaxKind::CteDefinition:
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
  case SyntaxKind::SetOperationClause:
  case SyntaxKind::InsertClause:
  case SyntaxKind::UpdateClause:
  case SyntaxKind::DeleteClause:
  case SyntaxKind::MergeClause:
  case SyntaxKind::CreateClause:
  case SyntaxKind::AlterClause:
  case SyntaxKind::DropClause:
  case SyntaxKind::ValuesClause:
  case SyntaxKind::SetClause:
  case SyntaxKind::CreateTableClause:
  case SyntaxKind::PartitionClause:
  case SyntaxKind::StorageClause:
  case SyntaxKind::ViewClause:
  case SyntaxKind::TriggerClause:
  case SyntaxKind::TruncateClause:
  case SyntaxKind::TransactionClause:
  case SyntaxKind::ConflictClause:
  case SyntaxKind::MergeActionClause:
  case SyntaxKind::OptionClause:
  case SyntaxKind::DialectClause:
  case SyntaxKind::TableSourceNode:
  case SyntaxKind::TableAliasClause:
  case SyntaxKind::OnClause:
  case SyntaxKind::UsingClause:
  case SyntaxKind::OrderItem:
  case SyntaxKind::AliasClause:
  case SyntaxKind::WhenClause:
  case SyntaxKind::ElseClause:
  case SyntaxKind::WindowFrameClause:
  case SyntaxKind::WindowBoundClause:
  case SyntaxKind::GroupingSetsClause:
  case SyntaxKind::WildcardModifierClause:
    return true;
  default:
    return isDialectClauseSyntaxKind(kind);
  }
}

bool isDialectClauseSyntaxKind(SyntaxKind kind) noexcept {
  return kind == SyntaxKind::DialectClause ||
         (kind >= SyntaxKind::TableSamplingClause && kind <= SyntaxKind::OracleErrorLoggingClause);
}

SyntaxCursor::SyntaxCursor(SyntaxRef parent) {
  if (!parent || !parent.isNode()) return;
  for (const auto ch : parent.children()) {
    if (!ch || ch.isMissing() || ch.kind() == SyntaxKind::EndOfFile) continue;
    items_.push_back(ch);
  }
}

SyntaxRef SyntaxCursor::peek(std::size_t lookahead) const noexcept {
  const std::size_t pos = index_ + lookahead;
  if (pos >= items_.size()) return {};
  return items_[pos];
}

bool SyntaxCursor::atKind(SyntaxKind kind, std::size_t lookahead) const noexcept {
  const SyntaxRef ref = peek(lookahead);
  return ref && ref.kind() == kind;
}

bool SyntaxCursor::atWord(std::string_view upperWord, std::size_t lookahead) const noexcept {
  const SyntaxRef ref = peek(lookahead);
  if (!ref || !ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  if (!gt || gt->tokenKind != TokenKind::Word) return false;
  const std::string_view cand =
      gt->value.empty() ? std::string_view(gt->text) : std::string_view(gt->value);
  return eqAsciiUpper(cand, upperWord);
}

bool SyntaxCursor::atSymbol(std::string_view sym, std::size_t lookahead) const noexcept {
  const SyntaxRef ref = peek(lookahead);
  if (!ref || !ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && gt->tokenKind == TokenKind::Symbol && ref.text() == sym;
}

SyntaxRef SyntaxCursor::consume() noexcept {
  if (eof()) return {};
  return items_[index_++];
}

bool SyntaxCursor::eatWord(std::string_view upperWord) noexcept {
  if (!atWord(upperWord)) return false;
  ++index_;
  return true;
}

bool SyntaxCursor::eatSymbol(std::string_view sym) noexcept {
  if (!atSymbol(sym)) return false;
  ++index_;
  return true;
}

std::string extractUnquotedIdentifier(SyntaxRef ref, bool *outQuoted) {
  if (outQuoted) *outQuoted = false;
  if (!ref) return {};
  if (!ref.isToken()) {
    const auto tok = ref.firstToken();
    if (!tok) return {};
    ref = tok;
  }
  const std::string_view raw = ref.text();
  if (raw.size() >= 2) {
    const char first = raw.front();
    const char last = raw.back();
    if (first == '"' && last == '"') {
      if (outQuoted) *outQuoted = true;
      return unquoteWithDoubledEscape(raw.substr(1, raw.size() - 2), '"');
    }
    if (first == '`' && last == '`') {
      if (outQuoted) *outQuoted = true;
      return unquoteWithDoubledEscape(raw.substr(1, raw.size() - 2), '`');
    }
    if (first == '[' && last == ']') {
      if (outQuoted) *outQuoted = true;
      return unquoteWithDoubledEscape(raw.substr(1, raw.size() - 2), ']');
    }
  }
  if (const auto *gt = ref.greenToken(); gt && !gt->value.empty()) {
    return gt->value;
  }
  return std::string(raw);
}

std::vector<ParsedNamePart> extractQualifiedNameParts(SyntaxRef ref) {
  std::vector<ParsedNamePart> parts;
  if (!ref) return parts;
  const auto toks = collectSignificantTokens(ref);
  for (const auto &tk : toks) {
    const auto *gt = tk.greenToken();
    if (!gt) continue;
    if (gt->tokenKind == TokenKind::Symbol && tk.text() == ".") continue;
    if (gt->tokenKind != TokenKind::Word && gt->tokenKind != TokenKind::Identifier &&
        gt->tokenKind != TokenKind::String) {
      continue;
    }
    bool quoted = false;
    std::string name = extractUnquotedIdentifier(tk, &quoted);
    parts.push_back(ParsedNamePart{std::move(name), quoted, tk.textRange()});
  }
  return parts;
}

std::vector<SyntaxRef> collectSignificantTokens(SyntaxRef ref) {
  std::vector<SyntaxRef> out;
  collectTokensRec(ref, out);
  return out;
}

std::optional<SyntaxRef> findFirstDescendantOfKind(SyntaxRef ref, SyntaxKind kind) {
  return findFirstRec(ref, kind);
}

} // namespace quesail::sql::cst
