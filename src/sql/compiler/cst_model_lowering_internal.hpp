// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler::cst_model_detail {

struct TokenSlice {
  TokenKind kind = TokenKind::Word;
  std::string_view text;
  SourceRange range{};
};

std::string upperCopy(std::string_view s);
bool eqUpper(std::string_view a, std::string_view upperB) noexcept;
std::string stripIdentQuotes(std::string_view raw, bool *quoted = nullptr);
std::string unescapeStringLiteral(std::string_view raw);
bool isIdentToken(const TokenSlice &t) noexcept;
bool isClauseBoundaryWord(std::string_view w) noexcept;
bool isJoinStarterWord(std::string_view w) noexcept;
bool isSetOpWord(std::string_view w) noexcept;
bool isTypeTerminatorWord(std::string_view w) noexcept;

struct TokenCursor {
  const std::vector<TokenSlice> &tokens;
  std::size_t pos = 0;

  bool eof() const noexcept { return pos >= tokens.size(); }
  const TokenSlice &peek(std::size_t ahead = 0) const noexcept {
    static const TokenSlice kEmpty{TokenKind::End, {}, {}};
    const std::size_t idx = pos + ahead;
    return idx < tokens.size() ? tokens[idx] : kEmpty;
  }
  const TokenSlice &previous() const noexcept {
    static const TokenSlice kEmpty{TokenKind::End, {}, {}};
    return pos > 0 && pos - 1 < tokens.size() ? tokens[pos - 1] : kEmpty;
  }
  const TokenSlice &take() noexcept { return tokens[pos++]; }

  bool atWord(std::string_view upperW, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == TokenKind::Word && eqUpper(t.text, upperW);
  }
  bool atSym(std::string_view sym, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == TokenKind::Symbol && t.text == sym;
  }
  bool eatWord(std::string_view upperW) noexcept {
    if (atWord(upperW)) {
      ++pos;
      return true;
    }
    return false;
  }
  bool eatSym(std::string_view sym) noexcept {
    if (atSym(sym)) {
      ++pos;
      return true;
    }
    return false;
  }
};

std::vector<TokenSlice> extractBalancedParens(TokenCursor &cur);
std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx = 0);

std::vector<std::string> parseQualifiedName(TokenCursor &cur, SourceRange &range);
bool looksLikeSelectQuery(const std::vector<TokenSlice> &tokens);
std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> parseTypeSpec(TokenCursor &cur);

struct CteEntry {
  std::string name;
  QueryId query = 0;
  std::shared_ptr<const TableDefinition> definition;
};

using CteMap = std::unordered_map<std::string, CteEntry>;

struct ScopeFrame {
  QueryId queryId = 0;
  std::vector<ModelTable> tables;
};

class ModelLoweringCtx {
public:
  ModelLoweringCtx(ModelProgram &program,
                   std::vector<QueryId> &bindingOrder,
                   std::vector<Diagnostic> &diagnostics,
                   Dialect dialect,
                   const CatalogSnapshot *catalog,
                   const NameResolutionContext &names);

  QueryId allocateQuery(StatementKind kind, SourceRange origin);
  std::optional<QueryId> lowerStatementTokens(const std::vector<TokenSlice> &tokens);
  QueryId lowerSelectOrWith(const std::vector<TokenSlice> &tokens,
                            const CteMap &parentCtes,
                            const std::vector<ScopeFrame> &outerFrames,
                            int depth);
  std::shared_ptr<const TableDefinition> buildOutputDefinition(QueryId queryId) const;

  ModelProgram &program;
  std::vector<QueryId> &bindingOrder;
  std::vector<Diagnostic> &diagnostics;
  Dialect dialect;
  const CatalogSnapshot *catalog;
  const NameResolutionContext &names;

  static ExprId addExpr(ModelStatement &q, ModelExpression e);
  ExprId addExpr(QueryId qid, ModelExpression e);
  void bindColumnName(ModelStatement &q,
                      ModelExpression &e,
                      const std::vector<ScopeFrame> &outerFrames) const;
  std::vector<ModelProjection> lowerProjectionList(
      ModelStatement &q,
      const std::vector<TokenSlice> &itemsTokens,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);
  std::vector<OrderItem> lowerOrderByList(
      ModelStatement &q,
      const std::vector<TokenSlice> &orderTokens,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);
  ExprId lowerExpressionSlice(
      ModelStatement &q,
      const std::vector<TokenSlice> &tokens,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);
  ExprId lowerExpression(
      ModelStatement &q,
      TokenCursor &cur,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);

  std::vector<ScopeFrame> snapshotFrames(const std::vector<ScopeFrame> &outerFrames,
                                         const ModelStatement &q) const;

private:
  QueryId lowerSingleSelect(const std::vector<TokenSlice> &tokens,
                            const CteMap &ctes,
                            const std::vector<ScopeFrame> &outerFrames,
                            int depth);
  std::optional<QueryId> lowerInsert(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerUpdate(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerDelete(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerCreateTable(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerCreateDdl(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerDrop(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerTruncate(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerAlterTable(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerTransaction(const std::vector<TokenSlice> &tokens);

  std::size_t addTableRef(QueryId qid,
                          TokenCursor &cur,
                          const CteMap &ctes,
                          const std::vector<ScopeFrame> &outerFrames,
                          int depth,
                          bool allowAlias = true);
};

class ExprLowerer {
public:
  ExprLowerer(ModelLoweringCtx &ctx,
              QueryId qid,
              const CteMap &ctes,
              const std::vector<ScopeFrame> &outerFrames,
              int depth)
      : ctx_(ctx), qid_(qid), ctes_(ctes), outerFrames_(outerFrames), depth_(depth) {}

  ExprId parseExpression(TokenCursor &cur, int depth);

private:
  ModelStatement &q() { return ctx_.program.queries[qid_ - 1]; }
  const ModelStatement &q() const { return ctx_.program.queries[qid_ - 1]; }
  ModelLoweringCtx &ctx_;
  QueryId qid_ = 0;
  const CteMap &ctes_;
  const std::vector<ScopeFrame> &outerFrames_;
  int depth_ = 0;

  ExprId parseOr(TokenCursor &cur, int depth);
  ExprId parseAnd(TokenCursor &cur, int depth);
  ExprId parseNot(TokenCursor &cur, int depth);
  ExprId parseComparison(TokenCursor &cur, int depth);
  ExprId parseAdditive(TokenCursor &cur, int depth);
  ExprId parseMultiplicative(TokenCursor &cur, int depth);
  ExprId parseUnary(TokenCursor &cur, int depth);
  ExprId parsePostfixCast(TokenCursor &cur, int depth);
  ExprId parseCase(TokenCursor &cur, int depth);
  ExprId parseCast(TokenCursor &cur, int depth);
  ExprId parsePrimary(TokenCursor &cur, int depth);
  ExprId maybeWrapWindowOver(ExprId callId, TokenCursor &cur, int depth);
};

} // namespace quesail::sql::compiler::cst_model_detail
