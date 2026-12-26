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
    if (!c) continue;
    if (c->isToken() && c->kind() != SyntaxKind::EndOfFile) return c;
    if (c->kind() == SyntaxKind::QualifiedName) {
      std::shared_ptr<const RedNode> lastIdent;
      for (const auto &part : c->children()) {
        if (part && part->isToken() && part->kind() != SyntaxKind::EndOfFile &&
            part->token && part->token->text != ".") {
          lastIdent = part;
        }
      }
      if (lastIdent) return lastIdent;
    }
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
    if (!c) continue;
    if (isWordRed(*c, "WHEN")) {
      out.push_back(c);
    } else if (c->kind() == SyntaxKind::WhenClause) {
      for (const auto &wc : c->children()) {
        if (wc && isWordRed(*wc, "WHEN")) {
          out.push_back(wc);
          break;
        }
      }
    }
  }
  return out;
}

// SelectItemView
bool SelectItemView::isStar() const {
  return firstSymbolToken("*") != nullptr || firstChildOfKind(SyntaxKind::StarExpr) != nullptr;
}

std::shared_ptr<const RedNode> SelectItemView::aliasToken() const {
  if (!node_) return nullptr;
  if (auto aliasNode = firstChildOfKind(SyntaxKind::AliasClause)) {
    const auto akids = aliasNode->children();
    for (std::size_t i = 0; i < akids.size(); ++i) {
      if (!akids[i]) continue;
      if (isWordRed(*akids[i], "AS")) {
        for (std::size_t j = i + 1; j < akids.size(); ++j) {
          if (akids[j] && isWordOrIdentToken(*akids[j])) return akids[j];
        }
        return nullptr;
      }
      if (isWordOrIdentToken(*akids[i])) return akids[i];
    }
    return nullptr;
  }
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
  if (auto direct = firstWordToken("ON")) return direct;
  if (auto oc = firstChildOfKind(SyntaxKind::OnClause)) {
    for (const auto &c : oc->children()) {
      if (c && isWordRed(*c, "ON")) return c;
    }
  }
  return nullptr;
}

std::shared_ptr<const RedNode> JoinClauseView::usingToken() const {
  if (auto direct = firstWordToken("USING")) return direct;
  if (auto uc = firstChildOfKind(SyntaxKind::UsingClause)) {
    for (const auto &c : uc->children()) {
      if (c && isWordRed(*c, "USING")) return c;
    }
  }
  return nullptr;
}

std::vector<std::shared_ptr<const RedNode>> JoinClauseView::conditionNodes() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  if (auto oc = firstChildOfKind(SyntaxKind::OnClause)) {
    bool afterOn = false;
    for (const auto &c : oc->children()) {
      if (!c) continue;
      if (!afterOn) {
        if (isWordRed(*c, "ON")) afterOn = true;
        continue;
      }
      out.push_back(c);
    }
    return out;
  }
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
  if (out.empty() && node_) {
    if (const auto parent = node_->parentNode()) {
      bool afterSelf = false;
      for (const auto &sib : parent->children()) {
        if (!sib) continue;
        if (sib->offset == node_->offset && sib->kind() == node_->kind()) {
          afterSelf = true;
          continue;
        }
        if (!afterSelf) continue;
        if (sib->kind() == SyntaxKind::JoinClause) {
          out.emplace_back(sib);
        } else if (sib->kind() != SyntaxKind::Semicolon && !sib->isToken()) {
          break;
        }
      }
    }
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

std::optional<CreateTableClauseView> StatementView::createTableClause() const {
  if (auto direct = SyntaxNodeView::cast<CreateTableClauseView>(
          firstChildOfKind(SyntaxKind::CreateTableClause))) {
    return direct;
  }
  if (auto create = createClause()) return create->createTableClause();
  return std::nullopt;
}

std::optional<IndexDefView> StatementView::indexDef() const {
  if (auto direct = SyntaxNodeView::cast<IndexDefView>(firstChildOfKind(SyntaxKind::IndexDef))) {
    return direct;
  }
  if (auto create = createClause()) return create->indexDef();
  return std::nullopt;
}

std::optional<ViewClauseView> StatementView::viewClause() const {
  if (auto direct = SyntaxNodeView::cast<ViewClauseView>(firstChildOfKind(SyntaxKind::ViewClause))) {
    return direct;
  }
  if (auto create = createClause()) return create->viewClause();
  return std::nullopt;
}

std::optional<TriggerClauseView> StatementView::triggerClause() const {
  if (auto direct = SyntaxNodeView::cast<TriggerClauseView>(
          firstChildOfKind(SyntaxKind::TriggerClause))) {
    return direct;
  }
  if (auto create = createClause()) return create->triggerClause();
  return std::nullopt;
}

std::optional<PackageSpecView> StatementView::packageSpec() const {
  if (auto direct = SyntaxNodeView::cast<PackageSpecView>(firstChildOfKind(SyntaxKind::PackageSpec))) {
    return direct;
  }
  if (auto create = createClause()) return create->packageSpec();
  return std::nullopt;
}

std::optional<PackageBodyView> StatementView::packageBody() const {
  if (auto direct = SyntaxNodeView::cast<PackageBodyView>(firstChildOfKind(SyntaxKind::PackageBody))) {
    return direct;
  }
  if (auto create = createClause()) return create->packageBody();
  return std::nullopt;
}

std::optional<BeginEndBlockView> StatementView::beginEndBlock() const {
  return SyntaxNodeView::cast<BeginEndBlockView>(firstChildOfKind(SyntaxKind::BeginEndBlock));
}

std::optional<InsertClauseView> StatementView::insertClause() const {
  return SyntaxNodeView::cast<InsertClauseView>(firstChildOfKind(SyntaxKind::InsertClause));
}

std::optional<UpdateClauseView> StatementView::updateClause() const {
  return SyntaxNodeView::cast<UpdateClauseView>(firstChildOfKind(SyntaxKind::UpdateClause));
}

std::optional<DeleteClauseView> StatementView::deleteClause() const {
  return SyntaxNodeView::cast<DeleteClauseView>(firstChildOfKind(SyntaxKind::DeleteClause));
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
  if (auto direct = firstWordToken("CREATE")) return direct;
  if (auto tbl = createTableClause()) return tbl->firstWordToken("CREATE");
  if (auto idx = indexDef()) return idx->firstWordToken("CREATE");
  if (auto vw = viewClause()) return vw->firstWordToken("CREATE");
  if (auto tr = triggerClause()) return tr->firstWordToken("CREATE");
  return nullptr;
}

std::shared_ptr<const RedNode> CreateClauseView::tableKeyword() const {
  if (auto direct = firstWordToken("TABLE")) return direct;
  if (auto tbl = createTableClause()) return tbl->firstWordToken("TABLE");
  return nullptr;
}

std::shared_ptr<const RedNode> CreateClauseView::tableNameNode() const {
  auto scan = [](const std::shared_ptr<const RedNode> &root) -> std::shared_ptr<const RedNode> {
    if (!root) return nullptr;
    bool pastTable = false;
    for (const auto &c : root->children()) {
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
  };
  if (auto direct = scan(node_)) return direct;
  if (auto tbl = firstChildOfKind(SyntaxKind::CreateTableClause)) return scan(tbl);
  return nullptr;
}

std::optional<ColumnDefListView> CreateClauseView::columnDefList() const {
  if (auto direct = SyntaxNodeView::cast<ColumnDefListView>(firstChildOfKind(SyntaxKind::ColumnDefList)))
    return direct;
  if (auto tbl = createTableClause()) return tbl->columnDefList();
  return std::nullopt;
}

std::optional<CreateTableClauseView> CreateClauseView::createTableClause() const {
  return SyntaxNodeView::cast<CreateTableClauseView>(
      firstChildOfKind(SyntaxKind::CreateTableClause));
}

std::optional<IndexDefView> CreateClauseView::indexDef() const {
  return SyntaxNodeView::cast<IndexDefView>(firstChildOfKind(SyntaxKind::IndexDef));
}

std::optional<ViewClauseView> CreateClauseView::viewClause() const {
  return SyntaxNodeView::cast<ViewClauseView>(firstChildOfKind(SyntaxKind::ViewClause));
}

std::optional<TriggerClauseView> CreateClauseView::triggerClause() const {
  return SyntaxNodeView::cast<TriggerClauseView>(firstChildOfKind(SyntaxKind::TriggerClause));
}

std::optional<PackageSpecView> CreateClauseView::packageSpec() const {
  return SyntaxNodeView::cast<PackageSpecView>(firstChildOfKind(SyntaxKind::PackageSpec));
}

std::optional<PackageBodyView> CreateClauseView::packageBody() const {
  return SyntaxNodeView::cast<PackageBodyView>(firstChildOfKind(SyntaxKind::PackageBody));
}

// DeleteClauseView
std::shared_ptr<const RedNode> DeleteClauseView::deleteToken() const {
  return firstWordToken("DELETE");
}

std::shared_ptr<const RedNode> DeleteClauseView::fromToken() const {
  if (auto direct = firstWordToken("FROM")) return direct;
  if (auto fromNode = firstChildOfKind(SyntaxKind::FromClause)) {
    for (const auto &c : fromNode->children()) {
      if (c && isWordRed(*c, "FROM")) {
        return c;
      }
    }
  }
  return nullptr;
}

// PartitionClauseView
std::shared_ptr<const RedNode> PartitionClauseView::partitionToken() const {
  return firstWordToken("PARTITION");
}

std::shared_ptr<const RedNode> PartitionClauseView::byToken() const {
  return firstWordToken("BY");
}

// StorageClauseView
std::shared_ptr<const RedNode> StorageClauseView::leadToken() const {
  return firstToken();
}

// IndexDefView
std::shared_ptr<const RedNode> IndexDefView::indexKeyword() const {
  if (auto idx = firstWordToken("INDEX")) return idx;
  return firstWordToken("KEY");
}

std::shared_ptr<const RedNode> IndexDefView::nameToken() const {
  if (!node_) return nullptr;
  bool pastKw = false;
  for (const auto &c : node_->children()) {
    if (!c) continue;
    if (!pastKw) {
      if (isWordRed(*c, "INDEX") || isWordRed(*c, "KEY")) pastKw = true;
      continue;
    }
    if (isWordRed(*c, "IF") || isWordRed(*c, "NOT") || isWordRed(*c, "EXISTS") ||
        isWordRed(*c, "CONCURRENTLY") || isWordRed(*c, "NONCONCURRENTLY")) {
      continue;
    }
    if (isWordRed(*c, "ON") || isWordRed(*c, "USING")) return nullptr;
    if (c->kind() == SyntaxKind::QualifiedName || isWordOrIdentToken(*c)) return c;
    break;
  }
  return nullptr;
}

std::shared_ptr<const RedNode> IndexDefView::onToken() const {
  return firstWordToken("ON");
}

std::optional<StorageClauseView> IndexDefView::storageClause() const {
  return SyntaxNodeView::cast<StorageClauseView>(firstChildOfKind(SyntaxKind::StorageClause));
}

// AlterActionView
std::shared_ptr<const RedNode> AlterActionView::actionToken() const {
  return firstToken();
}

// CreateTableClauseView
std::shared_ptr<const RedNode> CreateTableClauseView::createToken() const {
  return firstWordToken("CREATE");
}

std::shared_ptr<const RedNode> CreateTableClauseView::tableKeyword() const {
  return firstWordToken("TABLE");
}

std::shared_ptr<const RedNode> CreateTableClauseView::tableNameNode() const {
  if (!node_) return nullptr;
  bool pastTable = false;
  for (const auto &c : node_->children()) {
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

std::optional<ColumnDefListView> CreateTableClauseView::columnDefList() const {
  return SyntaxNodeView::cast<ColumnDefListView>(firstChildOfKind(SyntaxKind::ColumnDefList));
}

std::optional<PartitionClauseView> CreateTableClauseView::partitionClause() const {
  return SyntaxNodeView::cast<PartitionClauseView>(firstChildOfKind(SyntaxKind::PartitionClause));
}

std::optional<StorageClauseView> CreateTableClauseView::storageClause() const {
  return SyntaxNodeView::cast<StorageClauseView>(firstChildOfKind(SyntaxKind::StorageClause));
}

// ViewClauseView
std::shared_ptr<const RedNode> ViewClauseView::viewKeyword() const {
  return firstWordToken("VIEW");
}

std::shared_ptr<const RedNode> ViewClauseView::asToken() const {
  return firstWordToken("AS");
}

// TriggerClauseView
std::shared_ptr<const RedNode> TriggerClauseView::triggerKeyword() const {
  return firstWordToken("TRIGGER");
}

// PackageSpecView
std::shared_ptr<const RedNode> PackageSpecView::packageKeyword() const {
  return firstWordToken("PACKAGE");
}

std::shared_ptr<const RedNode> PackageSpecView::nameNode() const {
  if (!node_) return nullptr;
  bool pastPkg = false;
  for (const auto &c : node_->children()) {
    if (!c) continue;
    if (!pastPkg) {
      if (isWordRed(*c, "PACKAGE")) pastPkg = true;
      continue;
    }
    if (c->kind() == SyntaxKind::QualifiedName || isWordOrIdentToken(*c)) return c;
    break;
  }
  return nullptr;
}

// ParameterListView
std::shared_ptr<const RedNode> ParameterListView::openParen() const {
  return firstSymbolToken("(");
}

std::shared_ptr<const RedNode> ParameterListView::closeParen() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isSymbolRed(**it, ")")) return *it;
  }
  return nullptr;
}

std::vector<SourceRange> ParameterListView::parameterRanges() const {
  std::vector<SourceRange> out;
  if (!node_) return out;
  const auto kids = node_->children();
  std::size_t startIdx = 0;
  std::size_t endIdx = kids.size();
  if (startIdx < endIdx && isSymbolRed(*kids[startIdx], "(")) ++startIdx;
  if (endIdx > startIdx && isSymbolRed(*kids[endIdx - 1], ")")) --endIdx;
  bool hasActive = false;
  SourceRange active{};
  for (std::size_t i = startIdx; i < endIdx; ++i) {
    const auto &c = kids[i];
    if (!c) continue;
    if (isSymbolRed(*c, ",")) {
      if (hasActive) out.push_back(active);
      hasActive = false;
      continue;
    }
    const SourceRange tr = c->textRange();
    if (tr.end <= tr.begin) continue;
    if (!hasActive) {
      active = tr;
      hasActive = true;
    } else {
      active.end = tr.end;
    }
  }
  if (hasActive) out.push_back(active);
  return out;
}

// RoutineHeaderView
std::shared_ptr<const RedNode> RoutineHeaderView::kindToken() const {
  if (auto fn = firstWordToken("FUNCTION")) return fn;
  if (auto pr = firstWordToken("PROCEDURE")) return pr;
  if (auto pc = firstWordToken("PROC")) return pc;
  return firstWordToken("TRIGGER");
}

std::optional<ParameterListView> RoutineHeaderView::parameterList() const {
  return SyntaxNodeView::cast<ParameterListView>(firstChildOfKind(SyntaxKind::ParameterList));
}

// DeclareSectionView
std::shared_ptr<const RedNode> DeclareSectionView::declareToken() const {
  return firstWordToken("DECLARE");
}

std::vector<std::shared_ptr<const RedNode>> DeclareSectionView::cursorDeclarations() const {
  return childrenOfKind(SyntaxKind::CursorDecl);
}

// ExceptionBlockView
std::shared_ptr<const RedNode> ExceptionBlockView::exceptionToken() const {
  return firstWordToken("EXCEPTION");
}

std::vector<std::shared_ptr<const RedNode>> ExceptionBlockView::whenTokens() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!node_) return out;
  for (const auto &c : node_->children()) {
    if (c && isWordRed(*c, "WHEN")) out.push_back(c);
  }
  return out;
}

// BeginEndBlockView
std::shared_ptr<const RedNode> BeginEndBlockView::beginToken() const {
  if (auto direct = firstWordToken("BEGIN")) return direct;
  if (auto inner = SyntaxNodeView::cast<BeginEndBlockView>(firstChildOfKind(SyntaxKind::BeginEndBlock)))
    return inner->beginToken();
  return nullptr;
}

std::shared_ptr<const RedNode> BeginEndBlockView::endToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isWordRed(**it, "END")) return *it;
  }
  if (auto inner = SyntaxNodeView::cast<BeginEndBlockView>(firstChildOfKind(SyntaxKind::BeginEndBlock)))
    return inner->endToken();
  return nullptr;
}

std::optional<DeclareSectionView> BeginEndBlockView::declareSection() const {
  return SyntaxNodeView::cast<DeclareSectionView>(firstChildOfKind(SyntaxKind::DeclareSection));
}

std::optional<ExceptionBlockView> BeginEndBlockView::exceptionBlock() const {
  return SyntaxNodeView::cast<ExceptionBlockView>(firstChildOfKind(SyntaxKind::ExceptionBlock));
}

// IfStatementView
std::shared_ptr<const RedNode> IfStatementView::ifToken() const {
  return firstWordToken("IF");
}

std::shared_ptr<const RedNode> IfStatementView::thenToken() const {
  return firstWordToken("THEN");
}

std::shared_ptr<const RedNode> IfStatementView::elseToken() const {
  return firstWordToken("ELSE");
}

std::shared_ptr<const RedNode> IfStatementView::endToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isWordRed(**it, "END")) return *it;
  }
  return nullptr;
}

// LoopStatementView
std::shared_ptr<const RedNode> LoopStatementView::leadToken() const {
  if (auto f = firstWordToken("FOR")) return f;
  if (auto w = firstWordToken("WHILE")) return w;
  if (auto r = firstWordToken("REPEAT")) return r;
  return firstWordToken("LOOP");
}

std::shared_ptr<const RedNode> LoopStatementView::endToken() const {
  if (!node_) return nullptr;
  const auto kids = node_->children();
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (*it && isWordRed(**it, "END")) return *it;
  }
  return nullptr;
}

// CursorDeclView
std::shared_ptr<const RedNode> CursorDeclView::cursorKeyword() const {
  return firstWordToken("CURSOR");
}

std::shared_ptr<const RedNode> CursorDeclView::forToken() const {
  if (auto f = firstWordToken("FOR")) return f;
  return firstWordToken("IS");
}

// PackageBodyView
std::shared_ptr<const RedNode> PackageBodyView::packageKeyword() const {
  return firstWordToken("PACKAGE");
}

std::shared_ptr<const RedNode> PackageBodyView::bodyKeyword() const {
  return firstWordToken("BODY");
}

std::vector<RoutineHeaderView> PackageBodyView::memberHeaders() const {
  std::vector<RoutineHeaderView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::RoutineHeader)) out.emplace_back(c);
  return out;
}

std::vector<BeginEndBlockView> PackageBodyView::blocks() const {
  std::vector<BeginEndBlockView> out;
  for (const auto &c : childrenOfKind(SyntaxKind::BeginEndBlock)) out.emplace_back(c);
  return out;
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
