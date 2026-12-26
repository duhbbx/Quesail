// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <optional>
#include <string_view>

namespace quesail::sql::cst {

/**
 * Zero-copy, stack-allocated, non-owning cursor over an immutable Green CST
 * backed directly by the original source string_view.
 *
 * Guarantees zero heap allocation, zero shared_ptr refcount traffic, and zero
 * string copies across traversal and slice accessors.
 */
class SyntaxRef {
public:
  SyntaxRef() noexcept = default;
  SyntaxRef(const GreenNode *node, const GreenToken *token,
            std::size_t offset, std::string_view source) noexcept
      : node_(node), token_(token), offset_(offset), source_(source) {}

  static SyntaxRef root(const GreenNode *green, std::string_view source) noexcept {
    return SyntaxRef(green, nullptr, 0, source);
  }

  explicit operator bool() const noexcept { return node_ != nullptr || token_ != nullptr; }
  bool isNode() const noexcept { return node_ != nullptr; }
  bool isToken() const noexcept { return token_ != nullptr; }
  bool isMissing() const noexcept { return node_ != nullptr && node_->kind == SyntaxKind::Missing; }
  bool hasErrors() const noexcept {
    return node_ ? node_->hasErrors : (token_ ? token_->hasError : false);
  }

  SyntaxKind kind() const noexcept {
    return node_ ? node_->kind : (token_ ? token_->kind : SyntaxKind::EndOfFile);
  }

  std::size_t offset() const noexcept { return offset_; }
  std::size_t widthBytes() const noexcept {
    return node_ ? node_->widthBytes : (token_ ? token_->widthBytes() : 0);
  }

  compiler::SourceRange fullRange() const noexcept {
    return compiler::SourceRange{offset_, offset_ + widthBytes()};
  }

  compiler::SourceRange textRange() const noexcept {
    if (token_) {
      const std::size_t start = offset_ + token_->leadingWidthBytes();
      return compiler::SourceRange{start, start + token_->text.size()};
    }
    return fullRange();
  }

  // Zero-copy slice directly into the backing source buffer.
  std::string_view fullText() const noexcept {
    const std::size_t len = widthBytes();
    if (offset_ >= source_.size() || len == 0) return {};
    return source_.substr(offset_, std::min(len, source_.size() - offset_));
  }

  std::string_view text() const noexcept {
    if (token_) {
      const auto tr = textRange();
      if (tr.begin >= source_.size() || tr.end <= tr.begin) return {};
      return source_.substr(tr.begin, std::min(tr.end, source_.size()) - tr.begin);
    }
    return fullText();
  }

  std::string_view source() const noexcept { return source_; }
  const GreenNode *greenNode() const noexcept { return node_; }
  const GreenToken *greenToken() const noexcept { return token_; }
  std::size_t childCount() const noexcept { return node_ ? node_->children.size() : 0; }

  class ChildIterator {
  public:
    ChildIterator() noexcept = default;
    ChildIterator(const GreenNode *parent, std::size_t index,
                  std::size_t offset, std::string_view source) noexcept
        : parent_(parent), index_(index), offset_(offset), source_(source) {}

    SyntaxRef operator*() const noexcept;
    ChildIterator &operator++() noexcept;
    bool operator==(const ChildIterator &o) const noexcept {
      return parent_ == o.parent_ && index_ == o.index_;
    }
    bool operator!=(const ChildIterator &o) const noexcept { return !(*this == o); }

  private:
    const GreenNode *parent_ = nullptr;
    std::size_t index_ = 0;
    std::size_t offset_ = 0;
    std::string_view source_{};
  };

  class ChildRange {
  public:
    ChildRange(const GreenNode *parent, std::size_t offset, std::string_view source) noexcept
        : parent_(parent), offset_(offset), source_(source) {}
    ChildIterator begin() const noexcept {
      return ChildIterator(parent_, 0, offset_, source_);
    }
    ChildIterator end() const noexcept {
      return ChildIterator(parent_, parent_ ? parent_->children.size() : 0, 0, source_);
    }

  private:
    const GreenNode *parent_ = nullptr;
    std::size_t offset_ = 0;
    std::string_view source_{};
  };

  template <typename ViewT>
  class TypedChildIterator {
  public:
    TypedChildIterator(ChildIterator cur, ChildIterator end) noexcept
        : cur_(cur), end_(end) {
      advanceToMatch();
    }
    ViewT operator*() const noexcept { return ViewT(*cur_); }
    TypedChildIterator &operator++() noexcept {
      if (cur_ != end_) {
        ++cur_;
        advanceToMatch();
      }
      return *this;
    }
    bool operator==(const TypedChildIterator &o) const noexcept { return cur_ == o.cur_; }
    bool operator!=(const TypedChildIterator &o) const noexcept { return cur_ != o.cur_; }

  private:
    void advanceToMatch() noexcept {
      while (cur_ != end_) {
        const SyntaxRef ref = *cur_;
        if (ref && ViewT::canCast(ref.kind())) break;
        ++cur_;
      }
    }
    ChildIterator cur_;
    ChildIterator end_;
  };

  template <typename ViewT>
  class TypedChildRange {
  public:
    explicit TypedChildRange(ChildRange base) noexcept : base_(base) {}
    TypedChildIterator<ViewT> begin() const noexcept {
      return TypedChildIterator<ViewT>(base_.begin(), base_.end());
    }
    TypedChildIterator<ViewT> end() const noexcept {
      return TypedChildIterator<ViewT>(base_.end(), base_.end());
    }

  private:
    ChildRange base_;
  };

  ChildRange children() const noexcept { return ChildRange(node_, offset_, source_); }

  template <typename ViewT>
  TypedChildRange<ViewT> childrenAs() const noexcept {
    return TypedChildRange<ViewT>(children());
  }

  SyntaxRef firstChildOfKind(SyntaxKind target) const noexcept;
  SyntaxRef firstChildOfKindRecursive(SyntaxKind target, std::size_t maxDepth = 16) const noexcept;
  std::string_view unquotedText() const noexcept;
  SyntaxRef firstToken() const noexcept;
  SyntaxRef lastToken() const noexcept;
  SyntaxRef firstWordToken(std::string_view upperWord) const noexcept;
  SyntaxRef firstSymbolToken(std::string_view sym) const noexcept;
  SyntaxRef deepestAt(std::size_t byteOffset) const noexcept;

  template <typename ViewT>
  std::optional<ViewT> as() const noexcept {
    if (!(*this) || !ViewT::canCast(kind())) return std::nullopt;
    return ViewT(*this);
  }

protected:
  const GreenNode *node_ = nullptr;
  const GreenToken *token_ = nullptr;
  std::size_t offset_ = 0;
  std::string_view source_{};
};

// --- Zero-copy strongly-typed SQL AST views over SyntaxRef ---

#define QUESAIL_DEFINE_ZERO_COPY_VIEW(ViewName, ExpectedKind)               \
  class ViewName : public SyntaxRef {                                       \
  public:                                                                   \
    using SyntaxRef::SyntaxRef;                                             \
    explicit ViewName(SyntaxRef ref) noexcept : SyntaxRef(ref) {}           \
    static bool canCast(SyntaxKind k) noexcept { return k == ExpectedKind; }

class ColumnDefListRef;

QUESAIL_DEFINE_ZERO_COPY_VIEW(MissingNodeRef, SyntaxKind::Missing)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(QualifiedNameRef, SyntaxKind::QualifiedName)
  std::size_t partCount() const noexcept;
  SyntaxRef firstPart() const noexcept;
  SyntaxRef lastPart() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(BinaryExprRef, SyntaxKind::BinaryExpression)
  SyntaxRef lhs() const noexcept;
  SyntaxRef operatorToken() const noexcept;
  SyntaxRef rhs() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(UnaryExprRef, SyntaxKind::UnaryExpression)
  SyntaxRef operatorToken() const noexcept;
  SyntaxRef operand() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(FunctionCallRef, SyntaxKind::FunctionCall)
  SyntaxRef nameNode() const noexcept;
  SyntaxRef argumentList() const noexcept;
  SyntaxRef overClause() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CaseExprRef, SyntaxKind::CaseExpression)
  SyntaxRef caseToken() const noexcept { return firstWordToken("CASE"); }
  SyntaxRef elseToken() const noexcept {
    if (auto direct = firstWordToken("ELSE")) return direct;
    if (auto ec = firstChildOfKind(SyntaxKind::ElseClause)) return ec.firstWordToken("ELSE");
    return SyntaxRef{};
  }
  SyntaxRef endToken() const noexcept { return firstWordToken("END"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(SelectItemRef, SyntaxKind::SelectItem)
  SyntaxRef asToken() const noexcept {
    if (auto direct = firstWordToken("AS")) return direct;
    if (auto ac = firstChildOfKind(SyntaxKind::AliasClause)) return ac.firstWordToken("AS");
    return SyntaxRef{};
  }
  SyntaxRef aliasToken() const noexcept;
  bool isStar() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(SelectClauseRef, SyntaxKind::SelectClause)
  SyntaxRef selectToken() const noexcept { return firstWordToken("SELECT"); }
  SyntaxRef itemList() const noexcept { return firstChildOfKind(SyntaxKind::SelectItemList); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(JoinClauseRef, SyntaxKind::JoinClause)
  SyntaxRef joinToken() const noexcept { return firstWordToken("JOIN"); }
  SyntaxRef onToken() const noexcept {
    if (auto direct = firstWordToken("ON")) return direct;
    if (auto oc = firstChildOfKind(SyntaxKind::OnClause)) return oc.firstWordToken("ON");
    return SyntaxRef{};
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(FromClauseRef, SyntaxKind::FromClause)
  SyntaxRef fromToken() const noexcept {
    if (auto direct = firstWordToken("FROM")) return direct;
    if (auto fc = firstChildOfKind(SyntaxKind::FromClause)) return fc.firstWordToken("FROM");
    return SyntaxRef{};
  }
  TypedChildRange<JoinClauseRef> joins() const noexcept { return childrenAs<JoinClauseRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(WhereClauseRef, SyntaxKind::WhereClause)
  SyntaxRef whereToken() const noexcept { return firstWordToken("WHERE"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(GroupByClauseRef, SyntaxKind::GroupByClause)
  SyntaxRef groupToken() const noexcept { return firstWordToken("GROUP"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(HavingClauseRef, SyntaxKind::HavingClause)
  SyntaxRef havingToken() const noexcept { return firstWordToken("HAVING"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(OrderByClauseRef, SyntaxKind::OrderByClause)
  SyntaxRef orderToken() const noexcept { return firstWordToken("ORDER"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(LimitClauseRef, SyntaxKind::LimitClause)
  SyntaxRef leadToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CteRef, SyntaxKind::CteDefinition)
  SyntaxRef nameToken() const noexcept { return firstToken(); }
  SyntaxRef asToken() const noexcept { return firstWordToken("AS"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(WithClauseRef, SyntaxKind::WithClause)
  SyntaxRef withToken() const noexcept { return firstWordToken("WITH"); }
  TypedChildRange<CteRef> ctes() const noexcept { return childrenAs<CteRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ColumnDefRef, SyntaxKind::ColumnDef)
  SyntaxRef nameToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CreateTableRef, SyntaxKind::CreateTableClause)
  SyntaxRef tableKeyword() const noexcept { return firstWordToken("TABLE"); }
  SyntaxRef columnList() const noexcept { return firstChildOfKind(SyntaxKind::ColumnDefList); }
  std::optional<ColumnDefListRef> columnDefList() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ParenthesizedGroupRef, SyntaxKind::ParenthesizedGroup)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(SetOperationClauseRef, SyntaxKind::SetOperationClause)
  SyntaxRef operatorToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(WindowClauseRef, SyntaxKind::WindowClause)
  SyntaxRef windowToken() const noexcept { return firstWordToken("WINDOW"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(OverClauseRef, SyntaxKind::OverClause)
  SyntaxRef overToken() const noexcept { return firstWordToken("OVER"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ReturningClauseRef, SyntaxKind::ReturningClause)
  SyntaxRef returningToken() const noexcept { return firstWordToken("RETURNING"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(InsertColumnListRef, SyntaxKind::InsertColumnList)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ValuesClauseRef, SyntaxKind::ValuesClause)
  SyntaxRef valuesToken() const noexcept { return firstWordToken("VALUES"); }
  TypedChildRange<ParenthesizedGroupRef> rowGroups() const noexcept {
    return childrenAs<ParenthesizedGroupRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(AssignmentRef, SyntaxKind::Assignment)
  SyntaxRef targetToken() const noexcept { return firstToken(); }
  SyntaxRef equalsToken() const noexcept { return firstSymbolToken("="); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(SetClauseRef, SyntaxKind::SetClause)
  SyntaxRef setToken() const noexcept { return firstWordToken("SET"); }
  TypedChildRange<AssignmentRef> assignments() const noexcept {
    return childrenAs<AssignmentRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(InsertClauseRef, SyntaxKind::InsertClause)
  SyntaxRef insertToken() const noexcept { return firstWordToken("INSERT"); }
  SyntaxRef intoToken() const noexcept { return firstWordToken("INTO"); }
  SyntaxRef columnList() const noexcept { return firstChildOfKind(SyntaxKind::InsertColumnList); }
  std::optional<ValuesClauseRef> valuesClause() const noexcept {
    return firstChildOfKind(SyntaxKind::ValuesClause).as<ValuesClauseRef>();
  }
  std::optional<SetClauseRef> setClause() const noexcept {
    return firstChildOfKind(SyntaxKind::SetClause).as<SetClauseRef>();
  }
  std::optional<ReturningClauseRef> returningClause() const noexcept {
    return firstChildOfKind(SyntaxKind::ReturningClause).as<ReturningClauseRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(UpdateClauseRef, SyntaxKind::UpdateClause)
  SyntaxRef updateToken() const noexcept { return firstWordToken("UPDATE"); }
  std::optional<SetClauseRef> setClause() const noexcept {
    return firstChildOfKind(SyntaxKind::SetClause).as<SetClauseRef>();
  }
  std::optional<WhereClauseRef> whereClause() const noexcept {
    return firstChildOfKind(SyntaxKind::WhereClause).as<WhereClauseRef>();
  }
  std::optional<ReturningClauseRef> returningClause() const noexcept {
    return firstChildOfKind(SyntaxKind::ReturningClause).as<ReturningClauseRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(DeleteClauseRef, SyntaxKind::DeleteClause)
  SyntaxRef deleteToken() const noexcept { return firstWordToken("DELETE"); }
  SyntaxRef fromToken() const noexcept {
    if (auto direct = firstWordToken("FROM")) return direct;
    if (auto fc = firstChildOfKind(SyntaxKind::FromClause)) return fc.firstWordToken("FROM");
    return SyntaxRef{};
  }
  std::optional<WhereClauseRef> whereClause() const noexcept {
    return firstChildOfKind(SyntaxKind::WhereClause).as<WhereClauseRef>();
  }
  std::optional<ReturningClauseRef> returningClause() const noexcept {
    return firstChildOfKind(SyntaxKind::ReturningClause).as<ReturningClauseRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(MergeClauseRef, SyntaxKind::MergeClause)
  SyntaxRef mergeToken() const noexcept { return firstWordToken("MERGE"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ConstraintDefRef, SyntaxKind::ConstraintDef)
  SyntaxRef constraintToken() const noexcept { return firstWordToken("CONSTRAINT"); }
  SyntaxRef nameToken() const noexcept;
  SyntaxRef kindToken() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ColumnDefListRef, SyntaxKind::ColumnDefList)
  TypedChildRange<ColumnDefRef> columns() const noexcept { return childrenAs<ColumnDefRef>(); }
  TypedChildRange<ConstraintDefRef> constraints() const noexcept { return childrenAs<ConstraintDefRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ViewClauseRef, SyntaxKind::ViewClause)
  SyntaxRef viewToken() const noexcept { return firstWordToken("VIEW"); }
  SyntaxRef asToken() const noexcept { return firstWordToken("AS"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(IndexDefRef, SyntaxKind::IndexDef)
  SyntaxRef indexToken() const noexcept { return firstWordToken("INDEX"); }
  SyntaxRef onToken() const noexcept { return firstWordToken("ON"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(TriggerClauseRef, SyntaxKind::TriggerClause)
  SyntaxRef triggerToken() const noexcept { return firstWordToken("TRIGGER"); }
  SyntaxRef onToken() const noexcept { return firstWordToken("ON"); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CreateClauseRef, SyntaxKind::CreateClause)
  SyntaxRef createToken() const noexcept { return firstWordToken("CREATE"); }
  std::optional<CreateTableRef> createTableClause() const noexcept {
    return firstChildOfKind(SyntaxKind::CreateTableClause).as<CreateTableRef>();
  }
  std::optional<ViewClauseRef> viewClause() const noexcept {
    return firstChildOfKind(SyntaxKind::ViewClause).as<ViewClauseRef>();
  }
  std::optional<IndexDefRef> indexDef() const noexcept {
    return firstChildOfKind(SyntaxKind::IndexDef).as<IndexDefRef>();
  }
  std::optional<TriggerClauseRef> triggerClause() const noexcept {
    return firstChildOfKind(SyntaxKind::TriggerClause).as<TriggerClauseRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(AlterActionRef, SyntaxKind::AlterAction)
  SyntaxRef actionToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(AlterClauseRef, SyntaxKind::AlterClause)
  SyntaxRef alterToken() const noexcept { return firstWordToken("ALTER"); }
  TypedChildRange<AlterActionRef> actions() const noexcept {
    return childrenAs<AlterActionRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(RoutineHeaderRef, SyntaxKind::RoutineHeader)
  SyntaxRef nameNode() const noexcept { return firstChildOfKind(SyntaxKind::QualifiedName); }
  SyntaxRef parameterList() const noexcept { return firstChildOfKind(SyntaxKind::ParameterList); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(DeclareSectionRef, SyntaxKind::DeclareSection)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(IfStatementRef, SyntaxKind::IfStatement)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(LoopStatementRef, SyntaxKind::LoopStatement)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ExceptionBlockRef, SyntaxKind::ExceptionBlock)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CursorDeclRef, SyntaxKind::CursorDecl)
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(DropClauseRef, SyntaxKind::DropClause)
  SyntaxRef dropToken() const noexcept { return firstWordToken("DROP"); }
};

// Wave 1 frozen universal dialect, command, expression/type, and routine views.
QUESAIL_DEFINE_ZERO_COPY_VIEW(OptionClauseRef, SyntaxKind::OptionClause)
  SyntaxRef headToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(DialectClauseRef, SyntaxKind::DialectClause)
  SyntaxRef headKeyword() const noexcept { return firstToken(); }
  SyntaxRef nameNode() const noexcept { return firstChildOfKind(SyntaxKind::QualifiedName); }
  TypedChildRange<OptionClauseRef> optionClauses() const noexcept { return childrenAs<OptionClauseRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(DialectStatementRef, SyntaxKind::DialectStatement)
  SyntaxRef headKeyword() const noexcept { return firstToken(); }
  TypedChildRange<DialectClauseRef> dialectClauses() const noexcept { return childrenAs<DialectClauseRef>(); }
  TypedChildRange<OptionClauseRef> optionClauses() const noexcept { return childrenAs<OptionClauseRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(TruncateClauseRef, SyntaxKind::TruncateClause)
  SyntaxRef truncateToken() const noexcept { return firstWordToken("TRUNCATE"); }
  SyntaxRef targetName() const noexcept { return firstChildOfKind(SyntaxKind::QualifiedName); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(TransactionClauseRef, SyntaxKind::TransactionClause)
  SyntaxRef actionToken() const noexcept { return firstToken(); }
  SyntaxRef savepointName() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ConflictClauseRef, SyntaxKind::ConflictClause)
  SyntaxRef onToken() const noexcept { return firstWordToken("ON"); }
  TypedChildRange<AssignmentRef> assignments() const noexcept { return childrenAs<AssignmentRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(MergeActionClauseRef, SyntaxKind::MergeActionClause)
  SyntaxRef whenToken() const noexcept { return firstWordToken("WHEN"); }
  SyntaxRef actionToken() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(TypeSpecRef, SyntaxKind::TypeSpec)
  SyntaxRef nameNode() const noexcept { return firstChildOfKind(SyntaxKind::QualifiedName); }
  SyntaxRef arguments() const noexcept { return firstChildOfKind(SyntaxKind::ParenthesizedGroup); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CastExprRef, SyntaxKind::CastExpression)
  SyntaxRef inputExpr() const noexcept;
  std::optional<TypeSpecRef> typeSpec() const noexcept {
    return firstChildOfKind(SyntaxKind::TypeSpec).as<TypeSpecRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(LiteralExprRef, SyntaxKind::LiteralExpression)
  SyntaxRef headToken() const noexcept { return firstToken(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(VarDeclRef, SyntaxKind::VarDecl)
  SyntaxRef nameToken() const noexcept { return firstToken(); }
  std::optional<TypeSpecRef> typeSpec() const noexcept {
    return firstChildOfKind(SyntaxKind::TypeSpec).as<TypeSpecRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ReturnStmtRef, SyntaxKind::ReturnStatement)
  SyntaxRef returnToken() const noexcept { return firstWordToken("RETURN"); }
  SyntaxRef valueExpr() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(AssignStmtRef, SyntaxKind::AssignStatement)
  SyntaxRef targetExpr() const noexcept;
  SyntaxRef valueExpr() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(CallStmtRef, SyntaxKind::CallStatement)
  SyntaxRef callToken() const noexcept { return firstWordToken("CALL"); }
  SyntaxRef calleeName() const noexcept { return firstChildOfKind(SyntaxKind::QualifiedName); }
};

class StatementRef;
QUESAIL_DEFINE_ZERO_COPY_VIEW(EmbeddedSqlStmtRef, SyntaxKind::EmbeddedSqlStatement)
  std::optional<StatementRef> innerStatement() const noexcept;
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(StatementRef, SyntaxKind::Statement)
  std::optional<WithClauseRef> withClause() const noexcept;
  std::optional<SelectClauseRef> selectClause() const noexcept;
  std::optional<FromClauseRef> fromClause() const noexcept;
  std::optional<WhereClauseRef> whereClause() const noexcept;
  std::optional<GroupByClauseRef> groupByClause() const noexcept;
  std::optional<HavingClauseRef> havingClause() const noexcept;
  std::optional<WindowClauseRef> windowClause() const noexcept;
  std::optional<OrderByClauseRef> orderByClause() const noexcept;
  std::optional<LimitClauseRef> limitClause() const noexcept;
  std::optional<ReturningClauseRef> returningClause() const noexcept;
  std::optional<SetOperationClauseRef> setOperationClause() const noexcept;
  std::optional<InsertClauseRef> insertClause() const noexcept;
  std::optional<UpdateClauseRef> updateClause() const noexcept;
  std::optional<DeleteClauseRef> deleteClause() const noexcept;
  std::optional<MergeClauseRef> mergeClause() const noexcept;
  std::optional<CreateClauseRef> createClause() const noexcept;
  std::optional<CreateTableRef> createTableClause() const noexcept;
  std::optional<AlterClauseRef> alterClause() const noexcept;
  std::optional<DropClauseRef> dropClause() const noexcept;
  std::optional<DialectStatementRef> dialectStatement() const noexcept;
  std::optional<TruncateClauseRef> truncateClause() const noexcept;
  std::optional<TransactionClauseRef> transactionClause() const noexcept;
  TypedChildRange<DialectClauseRef> dialectClauses() const noexcept { return childrenAs<DialectClauseRef>(); }
  TypedChildRange<JoinClauseRef> joinClauses() const noexcept { return childrenAs<JoinClauseRef>(); }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(SubqueryExprRef, SyntaxKind::SubqueryExpression)
  std::optional<StatementRef> innerStatement() const noexcept {
    return firstChildOfKind(SyntaxKind::Statement).as<StatementRef>();
  }
};

QUESAIL_DEFINE_ZERO_COPY_VIEW(ScriptRef, SyntaxKind::Script)
  static ScriptRef root(const GreenNode *green, std::string_view source) noexcept {
    return ScriptRef(green, nullptr, 0, source);
  }
  TypedChildRange<StatementRef> statements() const noexcept { return childrenAs<StatementRef>(); }
};

#undef QUESAIL_DEFINE_ZERO_COPY_VIEW

} // namespace quesail::sql::cst
