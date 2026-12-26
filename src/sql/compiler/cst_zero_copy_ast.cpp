// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <cctype>

namespace quesail::sql::cst {
namespace {

bool asciiEqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

std::size_t childWidth(const GreenNode::Child &c) noexcept {
  if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
    const auto &tk = std::get<std::shared_ptr<const GreenToken>>(c);
    return tk ? tk->widthBytes() : 0;
  }
  const auto &nd = std::get<std::shared_ptr<const GreenNode>>(c);
  return nd ? nd->widthBytes : 0;
}

SyntaxRef makeChildRef(const GreenNode::Child &c, std::size_t offset, std::string_view source) noexcept {
  if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
    return SyntaxRef(nullptr, std::get<std::shared_ptr<const GreenToken>>(c).get(), offset, source);
  }
  return SyntaxRef(std::get<std::shared_ptr<const GreenNode>>(c).get(), nullptr, offset, source);
}

} // namespace

SyntaxRef SyntaxRef::ChildIterator::operator*() const noexcept {
  if (!parent_ || index_ >= parent_->children.size()) return SyntaxRef{};
  return makeChildRef(parent_->children[index_], offset_, source_);
}

SyntaxRef::ChildIterator &SyntaxRef::ChildIterator::operator++() noexcept {
  if (parent_ && index_ < parent_->children.size()) {
    offset_ += childWidth(parent_->children[index_]);
    ++index_;
  }
  return *this;
}

SyntaxRef SyntaxRef::firstChildOfKind(SyntaxKind target) const noexcept {
  if (!node_) return SyntaxRef{};
  for (const auto child : children()) {
    if (child && child.kind() == target) return child;
  }
  return SyntaxRef{};
}

SyntaxRef SyntaxRef::firstChildOfKindRecursive(SyntaxKind target, std::size_t maxDepth) const noexcept {
  if (!node_ || maxDepth == 0) return SyntaxRef{};
  for (const auto child : children()) {
    if (!child) continue;
    if (child.kind() == target) return child;
    if (child.isNode()) {
      if (const auto nested = child.firstChildOfKindRecursive(target, maxDepth - 1)) return nested;
    }
  }
  return SyntaxRef{};
}

std::string_view SyntaxRef::unquotedText() const noexcept {
  std::string_view raw = text();
  if (node_) {
    const auto first = firstToken();
    const auto last = lastToken();
    if (first && last) {
      const auto fr = first.textRange();
      const auto lr = last.textRange();
      if (fr.begin < lr.end && lr.end <= source_.size()) {
        raw = source_.substr(fr.begin, lr.end - fr.begin);
      }
    }
  }
  if (raw.size() >= 2) {
    const char head = raw.front();
    const char tail = raw.back();
    if ((head == '"' && tail == '"') ||
        (head == '`' && tail == '`') ||
        (head == '[' && tail == ']')) {
      return raw.substr(1, raw.size() - 2);
    }
  }
  return raw;
}

SyntaxRef SyntaxRef::firstToken() const noexcept {
  if (token_) return *this;
  if (!node_) return SyntaxRef{};
  for (const auto child : children()) {
    if (!child) continue;
    if (child.isToken()) return child;
    if (const auto nested = child.firstToken()) return nested;
  }
  return SyntaxRef{};
}

SyntaxRef SyntaxRef::lastToken() const noexcept {
  if (token_) return *this;
  if (!node_) return SyntaxRef{};
  SyntaxRef last;
  for (const auto child : children()) {
    if (!child) continue;
    if (child.isToken()) last = child;
    else if (const auto nested = child.lastToken()) last = nested;
  }
  return last;
}

SyntaxRef SyntaxRef::firstWordToken(std::string_view upperWord) const noexcept {
  if (!node_) return SyntaxRef{};
  for (const auto child : children()) {
    if (!child) continue;
    if (child.isToken() && child.greenToken()->tokenKind == compiler::TokenKind::Word &&
        asciiEqUpper(child.text(), upperWord)) {
      return child;
    }
  }
  return SyntaxRef{};
}

SyntaxRef SyntaxRef::firstSymbolToken(std::string_view sym) const noexcept {
  if (!node_) return SyntaxRef{};
  for (const auto child : children()) {
    if (!child) continue;
    if (child.isToken() && child.greenToken()->tokenKind == compiler::TokenKind::Symbol &&
        child.text() == sym) {
      return child;
    }
  }
  return SyntaxRef{};
}

SyntaxRef SyntaxRef::deepestAt(std::size_t byteOffset) const noexcept {
  if (!(*this)) return SyntaxRef{};
  const auto r = fullRange();
  if (byteOffset < r.begin || byteOffset >= r.end) return SyntaxRef{};
  if (token_) return *this;
  for (const auto child : children()) {
    if (!child) continue;
    const auto cr = child.fullRange();
    if (byteOffset >= cr.begin && byteOffset < cr.end) {
      if (const auto deep = child.deepestAt(byteOffset)) return deep;
      return child;
    }
  }
  return *this;
}

SyntaxRef BinaryExprRef::lhs() const noexcept {
  for (const auto c : children()) {
    if (c && c.kind() != SyntaxKind::Token) return c;
    if (c && c.isToken()) return c;
  }
  return SyntaxRef{};
}

SyntaxRef BinaryExprRef::operatorToken() const noexcept {
  int seen = 0;
  for (const auto c : children()) {
    if (!c) continue;
    if (++seen == 2) return c;
  }
  return SyntaxRef{};
}

SyntaxRef BinaryExprRef::rhs() const noexcept {
  SyntaxRef last;
  for (const auto c : children()) {
    if (c) last = c;
  }
  return last;
}

SyntaxRef UnaryExprRef::operatorToken() const noexcept {
  return firstToken();
}

SyntaxRef UnaryExprRef::operand() const noexcept {
  SyntaxRef last;
  for (const auto c : children()) {
    if (c) last = c;
  }
  return last;
}

SyntaxRef FunctionCallRef::nameNode() const noexcept {
  return firstToken();
}

SyntaxRef FunctionCallRef::argumentList() const noexcept {
  return firstChildOfKind(SyntaxKind::ArgumentList);
}

namespace {

bool isIdentTokenRef(SyntaxRef ref) noexcept {
  if (!ref || !ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && (gt->tokenKind == compiler::TokenKind::Word ||
                gt->tokenKind == compiler::TokenKind::Identifier);
}

bool isSkippableTriviaTok(SyntaxRef ref) noexcept {
  if (!ref || ref.isMissing()) return true;
  if (ref.isToken()) {
    const auto *gt = ref.greenToken();
    return !gt || gt->tokenKind == compiler::TokenKind::Comment ||
           gt->tokenKind == compiler::TokenKind::End;
  }
  return false;
}

} // namespace

std::size_t QualifiedNameRef::partCount() const noexcept {
  if (!node_) return isIdentTokenRef(*this) ? 1 : 0;
  std::size_t count = 0;
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    if (isIdentTokenRef(ch)) ++count;
    else if (ch.isNode() && ch.kind() == SyntaxKind::QualifiedName) {
      count += QualifiedNameRef(ch).partCount();
    }
  }
  return count;
}

SyntaxRef QualifiedNameRef::firstPart() const noexcept {
  if (!node_) return isIdentTokenRef(*this) ? static_cast<SyntaxRef>(*this) : SyntaxRef{};
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    if (isIdentTokenRef(ch)) return ch;
    if (ch.isNode() && ch.kind() == SyntaxKind::QualifiedName) {
      if (auto nested = QualifiedNameRef(ch).firstPart()) return nested;
    }
  }
  return SyntaxRef{};
}

SyntaxRef QualifiedNameRef::lastPart() const noexcept {
  if (!node_) return isIdentTokenRef(*this) ? static_cast<SyntaxRef>(*this) : SyntaxRef{};
  SyntaxRef last;
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    if (isIdentTokenRef(ch)) last = ch;
    else if (ch.isNode() && ch.kind() == SyntaxKind::QualifiedName) {
      if (auto nested = QualifiedNameRef(ch).lastPart()) last = nested;
    }
  }
  return last;
}

bool SelectItemRef::isStar() const noexcept {
  if (!node_) return false;
  SyntaxRef prev;
  SyntaxRef last;
  std::size_t count = 0;
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    prev = last;
    last = ch;
    ++count;
  }
  if (count == 1 && last.isToken() && last.text() == "*") return true;
  if (count == 1 && last.isNode() && last.kind() == SyntaxKind::StarExpr) return true;
  if (count >= 2 && last.isToken() && last.text() == "*" &&
      prev.isToken() && prev.text() == ".") {
    return true;
  }
  if (count == 1 && last.isNode() && last.kind() == SyntaxKind::QualifiedName) {
    SyntaxRef qLast;
    for (const auto qc : last.children()) {
      if (!isSkippableTriviaTok(qc)) qLast = qc;
    }
    if (qLast.isToken() && qLast.text() == "*") return true;
  }
  return false;
}

SyntaxRef SelectItemRef::aliasToken() const noexcept {
  if (!node_) return SyntaxRef{};
  if (auto aliasNode = firstChildOfKind(SyntaxKind::AliasClause)) {
    bool sawAs = false;
    for (const auto ch : aliasNode.children()) {
      if (isSkippableTriviaTok(ch)) continue;
      if (sawAs) return isIdentTokenRef(ch) ? ch : SyntaxRef{};
      if (ch.isToken() && ch.greenToken()->tokenKind == compiler::TokenKind::Word &&
          asciiEqUpper(ch.text(), "AS")) {
        sawAs = true;
        continue;
      }
      if (isIdentTokenRef(ch)) return ch;
    }
    return SyntaxRef{};
  }
  bool sawAs = false;
  std::size_t sigCount = 0;
  SyntaxRef prev;
  SyntaxRef last;
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    if (sawAs) {
      return isIdentTokenRef(ch) ? ch : SyntaxRef{};
    }
    if (ch.isToken() && ch.greenToken()->tokenKind == compiler::TokenKind::Word &&
        asciiEqUpper(ch.text(), "AS")) {
      sawAs = true;
      continue;
    }
    prev = last;
    last = ch;
    ++sigCount;
  }
  if (sigCount >= 2 && isIdentTokenRef(last)) {
    if (prev.isToken() && prev.greenToken()->tokenKind == compiler::TokenKind::Symbol) {
      const std::string_view sym = prev.text();
      if (sym == "." || sym == "+" || sym == "-" || sym == "*" || sym == "/" ||
          sym == "=" || sym == "||" || sym == "::") {
        return SyntaxRef{};
      }
    }
    return last;
  }
  return SyntaxRef{};
}

SyntaxRef ConstraintDefRef::nameToken() const noexcept {
  if (!node_) return SyntaxRef{};
  bool sawConstraint = false;
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch)) continue;
    if (sawConstraint) {
      return isIdentTokenRef(ch) ? ch : SyntaxRef{};
    }
    if (ch.isToken() && ch.greenToken()->tokenKind == compiler::TokenKind::Word &&
        asciiEqUpper(ch.text(), "CONSTRAINT")) {
      sawConstraint = true;
    }
  }
  return SyntaxRef{};
}

SyntaxRef ConstraintDefRef::kindToken() const noexcept {
  if (!node_) return SyntaxRef{};
  for (const auto ch : children()) {
    if (isSkippableTriviaTok(ch) || !ch.isToken()) continue;
    if (ch.greenToken()->tokenKind != compiler::TokenKind::Word) continue;
    const std::string_view w = ch.text();
    if (asciiEqUpper(w, "PRIMARY") || asciiEqUpper(w, "UNIQUE") ||
        asciiEqUpper(w, "FOREIGN") || asciiEqUpper(w, "CHECK") ||
        asciiEqUpper(w, "EXCLUDE")) {
      return ch;
    }
  }
  return SyntaxRef{};
}

std::optional<ColumnDefListRef> CreateTableRef::columnDefList() const noexcept {
  return firstChildOfKind(SyntaxKind::ColumnDefList).as<ColumnDefListRef>();
}

SyntaxRef FunctionCallRef::overClause() const noexcept {
  return firstChildOfKind(SyntaxKind::OverClause);
}

std::optional<WithClauseRef> StatementRef::withClause() const noexcept {
  return firstChildOfKind(SyntaxKind::WithClause).as<WithClauseRef>();
}
std::optional<SelectClauseRef> StatementRef::selectClause() const noexcept {
  return firstChildOfKind(SyntaxKind::SelectClause).as<SelectClauseRef>();
}
std::optional<FromClauseRef> StatementRef::fromClause() const noexcept {
  return firstChildOfKind(SyntaxKind::FromClause).as<FromClauseRef>();
}
std::optional<WhereClauseRef> StatementRef::whereClause() const noexcept {
  return firstChildOfKind(SyntaxKind::WhereClause).as<WhereClauseRef>();
}
std::optional<GroupByClauseRef> StatementRef::groupByClause() const noexcept {
  return firstChildOfKind(SyntaxKind::GroupByClause).as<GroupByClauseRef>();
}
std::optional<HavingClauseRef> StatementRef::havingClause() const noexcept {
  return firstChildOfKind(SyntaxKind::HavingClause).as<HavingClauseRef>();
}
std::optional<WindowClauseRef> StatementRef::windowClause() const noexcept {
  return firstChildOfKind(SyntaxKind::WindowClause).as<WindowClauseRef>();
}
std::optional<OrderByClauseRef> StatementRef::orderByClause() const noexcept {
  return firstChildOfKind(SyntaxKind::OrderByClause).as<OrderByClauseRef>();
}
std::optional<LimitClauseRef> StatementRef::limitClause() const noexcept {
  return firstChildOfKind(SyntaxKind::LimitClause).as<LimitClauseRef>();
}
std::optional<ReturningClauseRef> StatementRef::returningClause() const noexcept {
  return firstChildOfKind(SyntaxKind::ReturningClause).as<ReturningClauseRef>();
}
std::optional<SetOperationClauseRef> StatementRef::setOperationClause() const noexcept {
  return firstChildOfKind(SyntaxKind::SetOperationClause).as<SetOperationClauseRef>();
}
std::optional<InsertClauseRef> StatementRef::insertClause() const noexcept {
  return firstChildOfKind(SyntaxKind::InsertClause).as<InsertClauseRef>();
}
std::optional<UpdateClauseRef> StatementRef::updateClause() const noexcept {
  return firstChildOfKind(SyntaxKind::UpdateClause).as<UpdateClauseRef>();
}
std::optional<DeleteClauseRef> StatementRef::deleteClause() const noexcept {
  return firstChildOfKind(SyntaxKind::DeleteClause).as<DeleteClauseRef>();
}
std::optional<MergeClauseRef> StatementRef::mergeClause() const noexcept {
  return firstChildOfKind(SyntaxKind::MergeClause).as<MergeClauseRef>();
}
std::optional<CreateClauseRef> StatementRef::createClause() const noexcept {
  return firstChildOfKind(SyntaxKind::CreateClause).as<CreateClauseRef>();
}
std::optional<CreateTableRef> StatementRef::createTableClause() const noexcept {
  if (auto direct = firstChildOfKind(SyntaxKind::CreateTableClause).as<CreateTableRef>()) {
    return direct;
  }
  if (auto cc = createClause()) {
    return cc->createTableClause();
  }
  return std::nullopt;
}
std::optional<AlterClauseRef> StatementRef::alterClause() const noexcept {
  return firstChildOfKind(SyntaxKind::AlterClause).as<AlterClauseRef>();
}
std::optional<DropClauseRef> StatementRef::dropClause() const noexcept {
  return firstChildOfKind(SyntaxKind::DropClause).as<DropClauseRef>();
}
std::optional<DialectStatementRef> StatementRef::dialectStatement() const noexcept {
  return firstChildOfKind(SyntaxKind::DialectStatement).as<DialectStatementRef>();
}
std::optional<TruncateClauseRef> StatementRef::truncateClause() const noexcept {
  return firstChildOfKind(SyntaxKind::TruncateClause).as<TruncateClauseRef>();
}
std::optional<TransactionClauseRef> StatementRef::transactionClause() const noexcept {
  return firstChildOfKind(SyntaxKind::TransactionClause).as<TransactionClauseRef>();
}

SyntaxRef TransactionClauseRef::savepointName() const noexcept {
  bool sawSavepoint = false;
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child)) continue;
    if (child.isToken() && asciiEqUpper(child.text(), "SAVEPOINT")) {
      sawSavepoint = true;
      continue;
    }
    if (sawSavepoint && isIdentTokenRef(child)) return child;
  }
  return SyntaxRef{};
}

SyntaxRef MergeActionClauseRef::actionToken() const noexcept {
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child) || !child.isToken()) continue;
    const std::string_view t = child.text();
    if (asciiEqUpper(t, "UPDATE") || asciiEqUpper(t, "INSERT") || asciiEqUpper(t, "DELETE")) {
      return child;
    }
  }
  return SyntaxRef{};
}

SyntaxRef CastExprRef::inputExpr() const noexcept {
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child)) continue;
    if (child.isToken()) {
      const std::string_view t = child.text();
      if (t == "(" || t == ")" || asciiEqUpper(t, "CAST") || asciiEqUpper(t, "TRY_CAST") ||
          asciiEqUpper(t, "AS")) {
        continue;
      }
      return child;
    }
    if (child.kind() != SyntaxKind::TypeSpec) return child;
  }
  return SyntaxRef{};
}

SyntaxRef ReturnStmtRef::valueExpr() const noexcept {
  bool sawReturn = false;
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child)) continue;
    if (!sawReturn && child.isToken() && asciiEqUpper(child.text(), "RETURN")) {
      sawReturn = true;
      continue;
    }
    if (sawReturn) return child;
  }
  return SyntaxRef{};
}

SyntaxRef AssignStmtRef::targetExpr() const noexcept {
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child)) continue;
    if (child.isToken() && asciiEqUpper(child.text(), "SET")) continue;
    return child;
  }
  return SyntaxRef{};
}

SyntaxRef AssignStmtRef::valueExpr() const noexcept {
  bool sawOp = false;
  for (const auto child : children()) {
    if (isSkippableTriviaTok(child)) continue;
    if (child.isToken() && (child.text() == ":=" || child.text() == "=")) {
      sawOp = true;
      continue;
    }
    if (sawOp) return child;
  }
  return SyntaxRef{};
}

std::optional<StatementRef> EmbeddedSqlStmtRef::innerStatement() const noexcept {
  return firstChildOfKind(SyntaxKind::Statement).as<StatementRef>();
}

} // namespace quesail::sql::cst
