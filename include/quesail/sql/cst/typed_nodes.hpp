// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace quesail::sql::cst {

/**
 * Lightweight non-owning typed wrapper base over an immutable RedNode.
 * Provides safe slot-like accessors for SQL clauses, statements, and expressions
 * while preserving underlying lossless source ranges and trivia.
 */
class SyntaxNodeView {
public:
  explicit SyntaxNodeView(std::shared_ptr<const RedNode> node = nullptr) noexcept
      : node_(std::move(node)) {}

  explicit operator bool() const noexcept { return node_ != nullptr; }
  const std::shared_ptr<const RedNode> &syntax() const noexcept { return node_; }

  SyntaxKind kind() const;
  compiler::SourceRange fullRange() const;
  compiler::SourceRange textRange() const;
  std::string toText() const;

  std::shared_ptr<const RedNode> firstChildOfKind(SyntaxKind kind) const;
  std::vector<std::shared_ptr<const RedNode>> childrenOfKind(SyntaxKind kind) const;
  std::shared_ptr<const RedNode> firstToken() const;
  std::shared_ptr<const RedNode> lastToken() const;
  std::shared_ptr<const RedNode> firstWordToken(const char *upperWord) const;
  std::shared_ptr<const RedNode> firstSymbolToken(const char *sym) const;

  template <typename ViewT>
  static std::optional<ViewT> cast(const std::shared_ptr<const RedNode> &node) {
    if (!node || !ViewT::canCast(node->kind())) return std::nullopt;
    return ViewT(node);
  }

protected:
  std::shared_ptr<const RedNode> node_;
};

class BinaryExpressionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::BinaryExpression; }

  std::shared_ptr<const RedNode> lhs() const;
  std::shared_ptr<const RedNode> operatorToken() const;
  std::shared_ptr<const RedNode> rhs() const;
};

class UnaryExpressionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::UnaryExpression; }

  std::shared_ptr<const RedNode> operatorToken() const;
  std::shared_ptr<const RedNode> operand() const;
};

class QualifiedNameView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::QualifiedName; }

  std::vector<std::shared_ptr<const RedNode>> parts() const;
};

class OverClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::OverClause; }

  std::shared_ptr<const RedNode> overToken() const;
  std::shared_ptr<const RedNode> windowSpec() const;
};

class ColumnDefView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ColumnDef; }

  std::shared_ptr<const RedNode> nameToken() const;
  std::vector<std::shared_ptr<const RedNode>> typeTokens() const;
};

class ConstraintDefView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ConstraintDef; }

  std::shared_ptr<const RedNode> constraintKeyword() const;
  std::shared_ptr<const RedNode> nameToken() const;
};

class ColumnDefListView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ColumnDefList; }

  std::vector<ColumnDefView> columns() const;
  std::vector<ConstraintDefView> constraints() const;
};

class DeleteClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::DeleteClause; }

  std::shared_ptr<const RedNode> deleteToken() const;
  std::shared_ptr<const RedNode> fromToken() const;
};

class PartitionClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::PartitionClause; }

  std::shared_ptr<const RedNode> partitionToken() const;
  std::shared_ptr<const RedNode> byToken() const;
};

class StorageClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::StorageClause; }

  std::shared_ptr<const RedNode> leadToken() const;
};

class IndexDefView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::IndexDef; }

  std::shared_ptr<const RedNode> indexKeyword() const;
  std::shared_ptr<const RedNode> nameToken() const;
  std::shared_ptr<const RedNode> onToken() const;
  std::optional<StorageClauseView> storageClause() const;
};

class AlterActionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::AlterAction; }

  std::shared_ptr<const RedNode> actionToken() const;
};

class CreateTableClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::CreateTableClause; }

  std::shared_ptr<const RedNode> createToken() const;
  std::shared_ptr<const RedNode> tableKeyword() const;
  std::shared_ptr<const RedNode> tableNameNode() const;
  std::optional<ColumnDefListView> columnDefList() const;
  std::optional<PartitionClauseView> partitionClause() const;
  std::optional<StorageClauseView> storageClause() const;
};

class ViewClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ViewClause; }

  std::shared_ptr<const RedNode> viewKeyword() const;
  std::shared_ptr<const RedNode> asToken() const;
};

class TriggerClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::TriggerClause; }

  std::shared_ptr<const RedNode> triggerKeyword() const;
};

class PackageSpecView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::PackageSpec; }

  std::shared_ptr<const RedNode> packageKeyword() const;
  std::shared_ptr<const RedNode> nameNode() const;
};

class ParameterListView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ParameterList; }

  std::shared_ptr<const RedNode> openParen() const;
  std::shared_ptr<const RedNode> closeParen() const;
  std::vector<compiler::SourceRange> parameterRanges() const;
};

class RoutineHeaderView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::RoutineHeader; }

  std::shared_ptr<const RedNode> kindToken() const;
  std::optional<ParameterListView> parameterList() const;
};

class DeclareSectionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::DeclareSection; }

  std::shared_ptr<const RedNode> declareToken() const;
  std::vector<std::shared_ptr<const RedNode>> cursorDeclarations() const;
};

class ExceptionBlockView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ExceptionBlock; }

  std::shared_ptr<const RedNode> exceptionToken() const;
  std::vector<std::shared_ptr<const RedNode>> whenTokens() const;
};

class BeginEndBlockView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::BeginEndBlock; }

  std::shared_ptr<const RedNode> beginToken() const;
  std::shared_ptr<const RedNode> endToken() const;
  std::optional<DeclareSectionView> declareSection() const;
  std::optional<ExceptionBlockView> exceptionBlock() const;
};

class IfStatementView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::IfStatement; }

  std::shared_ptr<const RedNode> ifToken() const;
  std::shared_ptr<const RedNode> thenToken() const;
  std::shared_ptr<const RedNode> elseToken() const;
  std::shared_ptr<const RedNode> endToken() const;
};

class LoopStatementView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::LoopStatement; }

  std::shared_ptr<const RedNode> leadToken() const;
  std::shared_ptr<const RedNode> endToken() const;
};

class CursorDeclView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::CursorDecl; }

  std::shared_ptr<const RedNode> cursorKeyword() const;
  std::shared_ptr<const RedNode> forToken() const;
};

class PackageBodyView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::PackageBody; }

  std::shared_ptr<const RedNode> packageKeyword() const;
  std::shared_ptr<const RedNode> bodyKeyword() const;
  std::vector<RoutineHeaderView> memberHeaders() const;
  std::vector<BeginEndBlockView> blocks() const;
};

class CreateClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::CreateClause; }

  std::shared_ptr<const RedNode> createToken() const;
  std::shared_ptr<const RedNode> tableKeyword() const;
  std::shared_ptr<const RedNode> tableNameNode() const;
  std::optional<ColumnDefListView> columnDefList() const;
  std::optional<CreateTableClauseView> createTableClause() const;
  std::optional<IndexDefView> indexDef() const;
  std::optional<ViewClauseView> viewClause() const;
  std::optional<TriggerClauseView> triggerClause() const;
  std::optional<PackageSpecView> packageSpec() const;
  std::optional<PackageBodyView> packageBody() const;
};

class InsertColumnListView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::InsertColumnList; }

  std::vector<std::shared_ptr<const RedNode>> columnTokens() const;
};

class ValuesClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ValuesClause; }

  std::shared_ptr<const RedNode> valuesToken() const;
  std::vector<std::shared_ptr<const RedNode>> rowGroups() const;
};

class InsertClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::InsertClause; }

  std::shared_ptr<const RedNode> insertToken() const;
  std::optional<InsertColumnListView> columnList() const;
  std::optional<ValuesClauseView> valuesClause() const;
};

class AssignmentView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::Assignment; }

  std::shared_ptr<const RedNode> lhs() const;
  std::shared_ptr<const RedNode> equalsToken() const;
  std::shared_ptr<const RedNode> rhs() const;
};

class SetClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::SetClause; }

  std::shared_ptr<const RedNode> setToken() const;
  std::vector<AssignmentView> assignments() const;
};

class UpdateClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::UpdateClause; }

  std::shared_ptr<const RedNode> updateToken() const;
  std::optional<SetClauseView> setClause() const;
};

class ArgumentListView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ArgumentList; }

  std::shared_ptr<const RedNode> openParen() const;
  std::shared_ptr<const RedNode> closeParen() const;
  std::vector<compiler::SourceRange> argumentRanges() const;
};

class FunctionCallView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::FunctionCall; }

  std::shared_ptr<const RedNode> calleeToken() const;
  std::optional<ArgumentListView> argumentList() const;
};

class CaseExpressionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::CaseExpression; }

  std::shared_ptr<const RedNode> caseToken() const;
  std::shared_ptr<const RedNode> endToken() const;
  std::vector<std::shared_ptr<const RedNode>> whenTokens() const;
};

class SelectItemView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::SelectItem; }

  bool isStar() const;
  std::shared_ptr<const RedNode> aliasToken() const;
};

class SelectItemListView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::SelectItemList; }

  std::vector<SelectItemView> items() const;
  std::vector<std::shared_ptr<const RedNode>> commaTokens() const;
};

class SelectClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::SelectClause; }

  std::shared_ptr<const RedNode> selectToken() const;
  std::shared_ptr<const RedNode> quantifierToken() const;
  std::optional<SelectItemListView> itemList() const;
};

class JoinClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::JoinClause; }

  std::shared_ptr<const RedNode> joinKeywordToken() const;
  std::shared_ptr<const RedNode> onToken() const;
  std::shared_ptr<const RedNode> usingToken() const;
  std::vector<std::shared_ptr<const RedNode>> conditionNodes() const;
};

class FromClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::FromClause; }

  std::shared_ptr<const RedNode> fromToken() const;
  std::vector<JoinClauseView> joins() const;
  std::vector<std::shared_ptr<const RedNode>> commaTokens() const;
};

class WhereClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::WhereClause; }

  std::shared_ptr<const RedNode> whereToken() const;
  std::vector<BinaryExpressionView> binaryExpressions() const;
};

class GroupByClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::GroupByClause; }

  std::shared_ptr<const RedNode> groupToken() const;
  std::shared_ptr<const RedNode> byToken() const;
  std::shared_ptr<const RedNode> lastItemToken() const;
};

class HavingClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::HavingClause; }

  std::shared_ptr<const RedNode> havingToken() const;
  std::vector<BinaryExpressionView> binaryExpressions() const;
};

class OrderByClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::OrderByClause; }

  std::shared_ptr<const RedNode> orderToken() const;
  std::shared_ptr<const RedNode> byToken() const;
};

class WindowClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::WindowClause; }

  std::shared_ptr<const RedNode> windowToken() const;
};

class LimitClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::LimitClause; }

  std::shared_ptr<const RedNode> leadToken() const;
};

class ReturningClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::ReturningClause; }

  std::shared_ptr<const RedNode> returningToken() const;
};

class CteDefinitionView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::CteDefinition; }

  std::shared_ptr<const RedNode> nameToken() const;
  std::shared_ptr<const RedNode> asToken() const;
  std::shared_ptr<const RedNode> subquery() const;
};

class WithClauseView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::WithClause; }

  std::shared_ptr<const RedNode> withToken() const;
  std::shared_ptr<const RedNode> recursiveToken() const;
  std::vector<CteDefinitionView> cteDefinitions() const;
};

class StatementView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::Statement; }

  std::optional<WithClauseView> withClause() const;
  std::optional<SelectClauseView> selectClause() const;
  std::optional<FromClauseView> fromClause() const;
  std::optional<WhereClauseView> whereClause() const;
  std::optional<GroupByClauseView> groupByClause() const;
  std::optional<HavingClauseView> havingClause() const;
  std::optional<WindowClauseView> windowClause() const;
  std::optional<OrderByClauseView> orderByClause() const;
  std::optional<LimitClauseView> limitClause() const;
  std::optional<ReturningClauseView> returningClause() const;
  std::optional<CreateClauseView> createClause() const;
  std::optional<CreateTableClauseView> createTableClause() const;
  std::optional<IndexDefView> indexDef() const;
  std::optional<ViewClauseView> viewClause() const;
  std::optional<TriggerClauseView> triggerClause() const;
  std::optional<PackageSpecView> packageSpec() const;
  std::optional<PackageBodyView> packageBody() const;
  std::optional<BeginEndBlockView> beginEndBlock() const;
  std::optional<InsertClauseView> insertClause() const;
  std::optional<UpdateClauseView> updateClause() const;
  std::optional<DeleteClauseView> deleteClause() const;
  std::shared_ptr<const RedNode> semicolonToken() const;
  bool isSelectStatement() const;
};

class ScriptView : public SyntaxNodeView {
public:
  using SyntaxNodeView::SyntaxNodeView;
  static bool canCast(SyntaxKind k) noexcept { return k == SyntaxKind::Script; }

  std::vector<StatementView> statements() const;
};

} // namespace quesail::sql::cst
