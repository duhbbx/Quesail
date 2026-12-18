#include "quesail/sql/cst/typed_nodes.hpp"
#include <cctype>
#include <cstring>

namespace quesail::sql::cst {
namespace {

using compiler::SourceRange;
using compiler::TokenKind;

bool asciiEqualUpper(std::string_view a, const char *upperB) {
  const std::size_t len = std::strlen(upperB);
  if (a.size() != len) return false;
  for (std::size_t i = 0; i < len; ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

bool isWordRed(const RedNode &node, const char *upperWord) {
  if (!node.token || node.token->tokenKind != TokenKind::Word) return false;
  const std::string_view candidate = node.token->value.empty()
                                          ? std::string_view(node.token->text)
                                          : std::string_view(node.token->value);
  return asciiEqualUpper(candidate, upperWord);
}

bool isSymbolRed(const RedNode &node, const char *sym) {
  return node.token && node.token->tokenKind == TokenKind::Symbol && node.token->text == sym;
}

bool isWordOrIdentToken(const RedNode &node) {
  return node.token &&
         (node.token->tokenKind == TokenKind::Word || node.token->tokenKind == TokenKind::Identifier);
}

bool isExprStartNode(const RedNode &node) {
  if (!node.isToken()) {
    const SyntaxKind k = node.kind();
    return k == SyntaxKind::FunctionCall || k == SyntaxKind::CaseExpression ||
           k == SyntaxKind::ParenthesizedGroup || k == SyntaxKind::SubqueryExpression ||
           k == SyntaxKind::BinaryExpression;
  }
  const TokenKind tk = node.token->tokenKind;
  return tk == TokenKind::Word || tk == TokenKind::Identifier || tk == TokenKind::String ||
         tk == TokenKind::Number || tk == TokenKind::Parameter;
}

} // namespace

SyntaxKind SyntaxNodeView::kind() const {
  return node_ ? node_->kind() : SyntaxKind::EndOfFile;
}

SourceRange SyntaxNodeView::fullRange() const {
  return node_ ? node_->fullRange() : SourceRange{};
}

SourceRange SyntaxNodeView::textRange() const {
  return node_ ? node_->textRange() : SourceRange{};
}

std::string SyntaxNodeView::toText() const {
  return node_ ? node_->toText() : std::string{};
}

std::shared_ptr<const RedNode> SyntaxNodeView::firstChildOfKind(SyntaxKind kind) const {
  if (!node_) return nullptr;
  for (const auto &c : node_->children()) {
    if (c && c->kind() == kind) return c;
  }
  return nullptr;
}

std::vector<std::shared_ptr<const RedNode>> SyntaxNodeView::childrenOfKind(SyntaxKind kind) const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && c->kind() == kind) out.push_back(c);
  }
  return out;
}

std::shared_ptr<const RedNode> SyntaxNodeView::firstToken() const {
  if (!node_) return nullptr;
  if (node_->isToken()) {
    return node_->kind() == SyntaxKind::EndOfFile ? nullptr : node_;
  }
  for (const auto &c : node_->children()) {
    if (!c) continue;
    if (auto tok = SyntaxNodeView(c).firstToken()) return tok;
  }
  return nullptr;
}

std::shared_ptr<const RedNode> SyntaxNodeView::lastToken() const {
  if (!node_) return nullptr;
  if (node_->isToken()) {
    return node_->kind() == SyntaxKind::EndOfFile ? nullptr : node_;
  }
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (!*it) continue;
    if (auto tok = SyntaxNodeView(*it).lastToken()) return tok;
  }
  return nullptr;
}

std::shared_ptr<const RedNode> SyntaxNodeView::firstWordToken(const char *upperWord) const {
  if (!node_) return nullptr;
  for (const auto &c : node_->children()) {
    if (c && isWordRed(*c, upperWord)) return c;
  }
  return nullptr;
}

std::shared_ptr<const RedNode> SyntaxNodeView::firstSymbolToken(const char *sym) const {
  if (!node_) return nullptr;
  for (const auto &c : node_->children()) {
    if (c && isSymbolRed(*c, sym)) return c;
  }
  return nullptr;
}

// BinaryExpressionView
std::shared_ptr<const RedNode> BinaryExpressionView::lhs() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 1 ? kids[0] : nullptr;
}

std::shared_ptr<const RedNode> BinaryExpressionView::operatorToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 2 ? kids[1] : nullptr;
}

std::shared_ptr<const RedNode> BinaryExpressionView::rhs() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 3 ? kids[2] : nullptr;
}

// ArgumentListView
std::shared_ptr<const RedNode> ArgumentListView::openParen() const {
  return firstSymbolToken("(");
}

std::shared_ptr<const RedNode> ArgumentListView::closeParen() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isSymbolRed(**it, ")")) return *it;
  }
  return nullptr;
}

std::vector<SourceRange> ArgumentListView::argumentRanges() const {
  std::vector<SourceRange> out;
  if (!node_) return out;
  const auto kids = node_->children();
  std::size_t startIdx = 0;
  std::size_t endIdx = kids.size();
  if (startIdx < endIdx && isSymbolRed(*kids[startIdx], "(")) ++startIdx;
  if (endIdx > startIdx && isSymbolRed(*kids[endIdx - 1], ")")) --endIdx;

  bool hasActive = false;
  SourceRange activeRange{};
  for (std::size_t i = startIdx; i < endIdx; ++i) {
    const auto &c = kids[i];
    if (!c) continue;
    if (isSymbolRed(*c, ",")) {
      if (hasActive) out.push_back(activeRange);
      hasActive = false;
      continue;
    }
    const SourceRange tr = c->textRange();
    if (tr.end <= tr.begin) continue;
    if (!hasActive) {
      activeRange = tr;
      hasActive = true;
    } else {
      activeRange.end = tr.end;
    }
  }
  if (hasActive) out.push_back(activeRange);
  return out;
}

// FunctionCallView
std::shared_ptr<const RedNode> FunctionCallView::calleeToken() const {
  if (!node_) return nullptr;
  for (const auto &c : node_->children()) {
    if (c && c->isToken() && c->kind() != SyntaxKind::EndOfFile) return c;
  }
  return nullptr;
}

std::optional<ArgumentListView> FunctionCallView::argumentList() const {
  return SyntaxNodeView::cast<ArgumentListView>(firstChildOfKind(SyntaxKind::ArgumentList));
}

// CaseExpressionView
std::shared_ptr<const RedNode> CaseExpressionView::caseToken() const {
  return firstWordToken("CASE");
}

std::shared_ptr<const RedNode> CaseExpressionView::endToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isWordRed(**it, "END")) return *it;
  }
  return nullptr;
}

std::vector<std::shared_ptr<const RedNode>> CaseExpressionView::whenTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isWordRed(*c, "WHEN")) out.push_back(c);
  }
  return out;
}

// SelectItemView
bool SelectItemView::isStar() const {
  return firstSymbolToken("*") != nullptr;
}

std::shared_ptr<const RedNode> SelectItemView::aliasToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (std::size_t i = 0; i + 1 < kids.size(); ++i) {
    if (kids[i] && isWordRed(*kids[i], "AS") && kids[i + 1] && isWordOrIdentToken(*kids[i + 1])) {
      return kids[i + 1];
    }
  }
  if (kids.size() >= 2 && kids.back() && isWordOrIdentToken(*kids.back()) &&
      kids[kids.size() - 2] && isExprStartNode(*kids[kids.size() - 2])) {
    if (!isWordRed(*kids.back(), "ASC") && !isWordRed(*kids.back(), "DESC") &&
        !isWordRed(*kids.back(), "NULL") && !isWordRed(*kids.back(), "END")) {
      return kids.back();
    }
  }
  return nullptr;
}

// SelectItemListView
std::vector<SelectItemView> SelectItemListView::items() const {
  std::vector<SelectItemView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::SelectItem)) {
    out.emplace_back(c);
  }
  return out;
}

std::vector<std::shared_ptr<const RedNode>> SelectItemListView::commaTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isSymbolRed(*c, ",")) out.push_back(c);
  }
  return out;
}

// SelectClauseView
std::shared_ptr<const RedNode> SelectClauseView::selectToken() const {
  return firstWordToken("SELECT");
}

std::shared_ptr<const RedNode> SelectClauseView::quantifierToken() const {
  if (auto d = firstWordToken("DISTINCT")) return d;
  return firstWordToken("ALL");
}

std::optional<SelectItemListView> SelectClauseView::itemList() const {
  return SyntaxNodeView::cast<SelectItemListView>(firstChildOfKind(SyntaxKind::SelectItemList));
}

// JoinClauseView
std::shared_ptr<const RedNode> JoinClauseView::joinKeywordToken() const {
  return firstWordToken("JOIN");
}

std::shared_ptr<const RedNode> JoinClauseView::onToken() const {
  return firstWordToken("ON");
}

std::shared_ptr<const RedNode> JoinClauseView::usingToken() const {
  return firstWordToken("USING");
}

std::vector<std::shared_ptr<const RedNode>> JoinClauseView::conditionNodes() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  bool afterOn = false;
  for (const auto &c : node_->children()) {
    if (!c) continue;
    if (!afterOn) {
      if (isWordRed(*c, "ON")) afterOn = true;
      continue;
    }
    out.push_back(c);
  }
  return out;
}

// FromClauseView
std::shared_ptr<const RedNode> FromClauseView::fromToken() const {
  return firstWordToken("FROM");
}

std::vector<JoinClauseView> FromClauseView::joins() const {
  std::vector<JoinClauseView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::JoinClause)) {
    out.emplace_back(c);
  }
  return out;
}

std::vector<std::shared_ptr<const RedNode>> FromClauseView::commaTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isSymbolRed(*c, ",")) out.push_back(c);
  }
  return out;
}

// WhereClauseView
std::shared_ptr<const RedNode> WhereClauseView::whereToken() const {
  return firstWordToken("WHERE");
}

std::vector<BinaryExpressionView> WhereClauseView::binaryExpressions() const {
  std::vector<BinaryExpressionView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::BinaryExpression)) {
    out.emplace_back(c);
  }
  return out;
}

// GroupByClauseView
std::shared_ptr<const RedNode> GroupByClauseView::groupToken() const {
  return firstWordToken("GROUP");
}

std::shared_ptr<const RedNode> GroupByClauseView::byToken() const {
  return firstWordToken("BY");
}

std::shared_ptr<const RedNode> GroupByClauseView::lastItemToken() const {
  return lastToken();
}

// HavingClauseView
std::shared_ptr<const RedNode> HavingClauseView::havingToken() const {
  return firstWordToken("HAVING");
}

std::vector<BinaryExpressionView> HavingClauseView::binaryExpressions() const {
  std::vector<BinaryExpressionView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::BinaryExpression)) {
    out.emplace_back(c);
  }
  return out;
}

// OrderByClauseView
std::shared_ptr<const RedNode> OrderByClauseView::orderToken() const {
  return firstWordToken("ORDER");
}

std::shared_ptr<const RedNode> OrderByClauseView::byToken() const {
  return firstWordToken("BY");
}

// WindowClauseView
std::shared_ptr<const RedNode> WindowClauseView::windowToken() const {
  return firstWordToken("WINDOW");
}

// LimitClauseView
std::shared_ptr<const RedNode> LimitClauseView::leadToken() const {
  if (auto lim = firstWordToken("LIMIT")) return lim;
  if (auto fet = firstWordToken("FETCH")) return fet;
  return firstWordToken("OFFSET");
}

// ReturningClauseView
std::shared_ptr<const RedNode> ReturningClauseView::returningToken() const {
  return firstWordToken("RETURNING");
}

// CteDefinitionView
std::shared_ptr<const RedNode> CteDefinitionView::nameToken() const {
  if (!node_) return nullptr;
  for (const auto &c : node_->children()) {
    if (c && isWordOrIdentToken(*c)) return c;
  }
  return nullptr;
}

std::shared_ptr<const RedNode> CteDefinitionView::asToken() const {
  return firstWordToken("AS");
}

std::shared_ptr<const RedNode> CteDefinitionView::subquery() const {
  if (auto sub = firstChildOfKind(SyntaxKind::SubqueryExpression)) return sub;
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && (*it)->kind() == SyntaxKind::ParenthesizedGroup) return *it;
  }
  return nullptr;
}

// WithClauseView
std::shared_ptr<const RedNode> WithClauseView::withToken() const {
  return firstWordToken("WITH");
}

std::shared_ptr<const RedNode> WithClauseView::recursiveToken() const {
  return firstWordToken("RECURSIVE");
}

std::vector<CteDefinitionView> WithClauseView::cteDefinitions() const {
  std::vector<CteDefinitionView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::CteDefinition)) {
    out.emplace_back(c);
  }
  return out;
}

// StatementView
std::optional<WithClauseView> StatementView::withClause() const {
  return SyntaxNodeView::cast<WithClauseView>(firstChildOfKind(SyntaxKind::WithClause));
}

std::optional<SelectClauseView> StatementView::selectClause() const {
  return SyntaxNodeView::cast<SelectClauseView>(firstChildOfKind(SyntaxKind::SelectClause));
}

std::optional<FromClauseView> StatementView::fromClause() const {
  return SyntaxNodeView::cast<FromClauseView>(firstChildOfKind(SyntaxKind::FromClause));
}

std::optional<WhereClauseView> StatementView::whereClause() const {
  return SyntaxNodeView::cast<WhereClauseView>(firstChildOfKind(SyntaxKind::WhereClause));
}

std::optional<GroupByClauseView> StatementView::groupByClause() const {
  return SyntaxNodeView::cast<GroupByClauseView>(firstChildOfKind(SyntaxKind::GroupByClause));
}

std::optional<HavingClauseView> StatementView::havingClause() const {
  return SyntaxNodeView::cast<HavingClauseView>(firstChildOfKind(SyntaxKind::HavingClause));
}

std::optional<WindowClauseView> StatementView::windowClause() const {
  return SyntaxNodeView::cast<WindowClauseView>(firstChildOfKind(SyntaxKind::WindowClause));
}

std::optional<OrderByClauseView> StatementView::orderByClause() const {
  return SyntaxNodeView::cast<OrderByClauseView>(firstChildOfKind(SyntaxKind::OrderByClause));
}

std::optional<LimitClauseView> StatementView::limitClause() const {
  return SyntaxNodeView::cast<LimitClauseView>(firstChildOfKind(SyntaxKind::LimitClause));
}

std::optional<ReturningClauseView> StatementView::returningClause() const {
  return SyntaxNodeView::cast<ReturningClauseView>(firstChildOfKind(SyntaxKind::ReturningClause));
}

std::optional<CreateClauseView> StatementView::createClause() const {
  return SyntaxNodeView::cast<CreateClauseView>(firstChildOfKind(SyntaxKind::CreateClause));
}

std::optional<InsertClauseView> StatementView::insertClause() const {
  return SyntaxNodeView::cast<InsertClauseView>(firstChildOfKind(SyntaxKind::InsertClause));
}

std::optional<UpdateClauseView> StatementView::updateClause() const {
  return SyntaxNodeView::cast<UpdateClauseView>(firstChildOfKind(SyntaxKind::UpdateClause));
}

std::shared_ptr<const RedNode> StatementView::semicolonToken() const {
  return firstChildOfKind(SyntaxKind::Semicolon);
}

bool StatementView::isSelectStatement() const {
  return selectClause().has_value();
}

// UnaryExpressionView
std::shared_ptr<const RedNode> UnaryExpressionView::operatorToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 1 ? kids[0] : nullptr;
}

std::shared_ptr<const RedNode> UnaryExpressionView::operand() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 2 ? kids[1] : nullptr;
}

// QualifiedNameView
std::vector<std::shared_ptr<const RedNode>> QualifiedNameView::parts() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isWordOrIdentToken(*c)) out.push_back(c);
  }
  return out;
}

// OverClauseView
std::shared_ptr<const RedNode> OverClauseView::overToken() const {
  return firstWordToken("OVER");
}

std::shared_ptr<const RedNode> OverClauseView::windowSpec() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.size() >= 2 ? kids[1] : nullptr;
}

// ColumnDefView
std::shared_ptr<const RedNode> ColumnDefView::nameToken() const {
  return firstToken();
}

std::vector<std::shared_ptr<const RedNode>> ColumnDefView::typeTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  bool pastName = false;
  for (const auto &c : node_->children()) {
    if (!c) continue;
    if (!pastName) {
      pastName = true;
      continue;
    }
    out.push_back(c);
  }
  return out;
}

// ConstraintDefView
std::shared_ptr<const RedNode> ConstraintDefView::constraintKeyword() const {
  return firstWordToken("CONSTRAINT");
}

std::shared_ptr<const RedNode> ConstraintDefView::nameToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (std::size_t i = 0; i + 1 < kids.size(); ++i) {
    if (kids[i] && isWordRed(*kids[i], "CONSTRAINT") && kids[i + 1] && isWordOrIdentToken(*kids[i + 1])) {
      return kids[i + 1];
    }
  }
  return nullptr;
}

// ColumnDefListView
std::vector<ColumnDefView> ColumnDefListView::columns() const {
  std::vector<ColumnDefView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::ColumnDef)) out.emplace_back(c);
  return out;
}

std::vector<ConstraintDefView> ColumnDefListView::constraints() const {
  std::vector<ConstraintDefView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::ConstraintDef)) out.emplace_back(c);
  return out;
}

// CreateClauseView
std::shared_ptr<const RedNode> CreateClauseView::createToken() const {
  return firstWordToken("CREATE");
}

std::shared_ptr<const RedNode> CreateClauseView::tableKeyword() const {
  return firstWordToken("TABLE");
}

std::shared_ptr<const RedNode> CreateClauseView::tableNameNode() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  bool pastTable = false;
  for (const auto &c : kids) {
    if (!c) continue;
    if (!pastTable) {
      if (isWordRed(*c, "TABLE")) pastTable = true;
      continue;
    }
    if (isWordRed(*c, "IF") || isWordRed(*c, "NOT") || isWordRed(*c, "EXISTS")) continue;
    if (c->kind() == SyntaxKind::QualifiedName || isWordOrIdentToken(*c)) return c;
    break;
  }
  return nullptr;
}

std::optional<ColumnDefListView> CreateClauseView::columnDefList() const {
  return SyntaxNodeView::cast<ColumnDefListView>(firstChildOfKind(SyntaxKind::ColumnDefList));
}

// InsertColumnListView
std::vector<std::shared_ptr<const RedNode>> InsertColumnListView::columnTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isWordOrIdentToken(*c)) out.push_back(c);
  }
  return out;
}

// ValuesClauseView
std::shared_ptr<const RedNode> ValuesClauseView::valuesToken() const {
  return firstWordToken("VALUES");
}

std::vector<std::shared_ptr<const RedNode>> ValuesClauseView::rowGroups() const {
  return childrenOfKind(SyntaxKind::ParenthesizedGroup);
}

// InsertClauseView
std::shared_ptr<const RedNode> InsertClauseView::insertToken() const {
  return firstWordToken("INSERT");
}

std::optional<InsertColumnListView> InsertClauseView::columnList() const {
  return SyntaxNodeView::cast<InsertColumnListView>(firstChildOfKind(SyntaxKind::InsertColumnList));
}

std::optional<ValuesClauseView> InsertClauseView::valuesClause() const {
  return SyntaxNodeView::cast<ValuesClauseView>(firstChildOfKind(SyntaxKind::ValuesClause));
}

// AssignmentView
std::shared_ptr<const RedNode> AssignmentView::lhs() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  return kids.empty() ? nullptr : kids.front();
}

std::shared_ptr<const RedNode> AssignmentView::equalsToken() const {
  return firstSymbolToken("=");
}

std::shared_ptr<const RedNode> AssignmentView::rhs() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (std::size_t i = 0; i + 1 < kids.size(); ++i) {
    if (kids[i] && isSymbolRed(*kids[i], "=")) return kids[i + 1];
  }
  return nullptr;
}

// SetClauseView
std::shared_ptr<const RedNode> SetClauseView::setToken() const {
  return firstWordToken("SET");
}

std::vector<AssignmentView> SetClauseView::assignments() const {
  std::vector<AssignmentView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::Assignment)) out.emplace_back(c);
  return out;
}

// UpdateClauseView
std::shared_ptr<const RedNode> UpdateClauseView::updateToken() const {
  return firstWordToken("UPDATE");
}

std::optional<SetClauseView> UpdateClauseView::setClause() const {
  return SyntaxNodeView::cast<SetClauseView>(firstChildOfKind(SyntaxKind::SetClause));
}

// ScriptView
std::vector<StatementView> ScriptView::statements() const {
  std::vector<StatementView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::Statement)) {
    out.emplace_back(c);
  }
  return out;
}

} // namespace quesail::sql::cst
