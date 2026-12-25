// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler::cst_model_detail {

// Stack-inline small vector of SyntaxRef avoiding heap allocations on common AST nodes.
template <std::size_t InlineCap = 16>
struct SmallRefVec {
  std::array<cst::SyntaxRef, InlineCap> inlineBuf{};
  std::size_t inlineSize = 0;
  std::vector<cst::SyntaxRef> heapBuf;

  bool empty() const noexcept { return heapBuf.empty() ? (inlineSize == 0) : heapBuf.empty(); }
  std::size_t size() const noexcept { return heapBuf.empty() ? inlineSize : heapBuf.size(); }

  void push_back(cst::SyntaxRef v) {
    if (!heapBuf.empty()) {
      heapBuf.push_back(v);
      return;
    }
    if (inlineSize < InlineCap) {
      inlineBuf[inlineSize++] = v;
      return;
    }
    heapBuf.reserve(InlineCap * 2);
    heapBuf.insert(heapBuf.end(), inlineBuf.begin(), inlineBuf.end());
    heapBuf.push_back(v);
  }

  const cst::SyntaxRef &operator[](std::size_t i) const noexcept {
    return heapBuf.empty() ? inlineBuf[i] : heapBuf[i];
  }
  const cst::SyntaxRef &front() const noexcept {
    return heapBuf.empty() ? inlineBuf[0] : heapBuf.front();
  }
  const cst::SyntaxRef &back() const noexcept {
    return heapBuf.empty() ? inlineBuf[inlineSize - 1] : heapBuf.back();
  }
  const cst::SyntaxRef *begin() const noexcept {
    return heapBuf.empty() ? inlineBuf.data() : heapBuf.data();
  }
  const cst::SyntaxRef *end() const noexcept {
    return heapBuf.empty() ? (inlineBuf.data() + inlineSize)
                           : (heapBuf.data() + heapBuf.size());
  }
};

bool isSkippableRef(cst::SyntaxRef c) noexcept;
SmallRefVec<16> directChildren(cst::SyntaxRef node);
bool isTableAliasCandidate(cst::SyntaxRef tok) noexcept;
bool extractSingleIdent(cst::SyntaxRef ref,
                        std::string &outName,
                        SourceRange *outRange = nullptr,
                        std::size_t baseOffset = 0);

struct TokenSlice {
  TokenKind kind = TokenKind::Word;
  std::string_view text;
  SourceRange range{};
};

std::string upperCopy(std::string_view s);
bool eqUpper(std::string_view a, std::string_view upperB) noexcept;
std::string stripIdentQuotes(std::string_view raw, bool *quoted = nullptr);
std::string canonicalCstIdent(Dialect dialect, std::string_view raw, bool *quoted = nullptr);
std::string unescapeStringLiteral(std::string_view raw);
bool isIdentToken(const TokenSlice &t) noexcept;
bool isIdentRef(cst::SyntaxRef ref) noexcept;
bool isWordRef(cst::SyntaxRef ref, std::string_view upperW) noexcept;
bool isSymRef(cst::SyntaxRef ref, std::string_view sym) noexcept;
bool isClauseBoundaryWord(std::string_view w) noexcept;
bool isJoinStarterWord(std::string_view w) noexcept;
bool isSetOpWord(std::string_view w) noexcept;
bool isTypeTerminatorWord(std::string_view w) noexcept;
void collectTokensFromRef(cst::SyntaxRef ref,
                          std::vector<TokenSlice> &out,
                          std::size_t baseOffset = 0,
                          std::size_t depth = 0);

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
void readQualifiedNameRef(cst::QualifiedNameRef qn,
                          std::vector<std::string> &parts,
                          std::vector<bool> &quoted,
                          bool &hasTrailingStar);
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

  SourceRange shiftedRange(cst::SyntaxRef ref) const noexcept;
  SourceRange shiftedSpan(std::size_t begin, std::size_t end) const noexcept;
  QueryId allocateQuery(StatementKind kind, SourceRange origin);
  ExprId lowerExprTokens(QueryId qid, const std::vector<TokenSlice> &toks);
  std::optional<QueryId> lowerStatementRef(cst::StatementRef stmt);
  QueryId lowerSelectOrWithRef(cst::StatementRef stmt,
                               const CteMap &parentCtes,
                               const std::vector<ScopeFrame> &outerFrames,
                               int depth);
  QueryId lowerSelectOrWithClauses(const std::vector<cst::SyntaxRef> &clauses,
                                   SourceRange origin,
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
  std::size_t baseOffset = 0;
  bool hadUnsupportedFeature = false;

  static ExprId addExpr(ModelStatement &q, ModelExpression e);
  ExprId addExpr(QueryId qid, ModelExpression e);
  void bindColumnName(ModelStatement &q,
                      ModelExpression &e,
                      const std::vector<ScopeFrame> &outerFrames) const;
  std::vector<ScopeFrame> snapshotFrames(const std::vector<ScopeFrame> &outerFrames,
                                         const ModelStatement &q) const;

  // Zero-copy Typed AST view expression lowering (zero TokenSlice Pratt parser).
  ExprId lowerExprRef(QueryId qid,
                      cst::SyntaxRef ref,
                      const CteMap &ctes,
                      const std::vector<ScopeFrame> &outerFrames,
                      int depth);

  std::vector<ModelProjection> lowerSelectItemListRef(
      QueryId qid,
      cst::SyntaxRef itemList,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);
  std::vector<OrderItem> lowerOrderByClauseRef(
      QueryId qid,
      cst::OrderByClauseRef orderClause,
      const CteMap &ctes,
      const std::vector<ScopeFrame> &outerFrames,
      int depth);

  // DDL token-header helpers (implemented in cst_model_lowering_ddl.cpp).
  QueryId lowerSelectOrWith(const std::vector<TokenSlice> &tokens,
                            const CteMap &parentCtes,
                            const std::vector<ScopeFrame> &outerFrames,
                            int depth);
  QueryId lowerSubqueryExprRef(cst::SubqueryExprRef sub,
                               const CteMap &ctes,
                               const std::vector<ScopeFrame> &outerFrames,
                               int depth);
  std::optional<QueryId> lowerCreateDdl(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerDrop(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerTruncate(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerAlterTable(const std::vector<TokenSlice> &tokens);

private:
  ExprId lowerBinaryExprRef(QueryId qid,
                            cst::BinaryExprRef bin,
                            const CteMap &ctes,
                            const std::vector<ScopeFrame> &outerFrames,
                            int depth);
  ExprId lowerUnaryExprRef(QueryId qid,
                           cst::UnaryExprRef un,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth);
  ExprId lowerFunctionCallRef(QueryId qid,
                              cst::FunctionCallRef fn,
                              const CteMap &ctes,
                              const std::vector<ScopeFrame> &outerFrames,
                              int depth);
  ExprId lowerCaseExprRef(QueryId qid,
                          cst::CaseExprRef cs,
                          const CteMap &ctes,
                          const std::vector<ScopeFrame> &outerFrames,
                          int depth);
  ExprId wrapWindowOverRef(ExprId callId,
                           cst::OverClauseRef over,
                           QueryId qid,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth);
  void parseWindowSpecFromKids(const SmallRefVec<16> &kids,
                               std::size_t startIdx,
                               WindowSpec &spec,
                               std::vector<ExprId> &outKeys,
                               QueryId qid,
                               const CteMap &ctes,
                               const std::vector<ScopeFrame> &outerFrames,
                               int depth);
  ExprId lowerIntervalRef(QueryId qid,
                          cst::UnaryExprRef un,
                          const CteMap &ctes,
                          const std::vector<ScopeFrame> &outerFrames,
                          int depth);
  ExprId lowerExtractRef(QueryId qid,
                         cst::FunctionCallRef fn,
                         const CteMap &ctes,
                         const std::vector<ScopeFrame> &outerFrames,
                         int depth);
  ExprId lowerSubstringRef(QueryId qid,
                           cst::FunctionCallRef fn,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth);
  ExprId lowerTrimRef(QueryId qid,
                      cst::FunctionCallRef fn,
                      const CteMap &ctes,
                      const std::vector<ScopeFrame> &outerFrames,
                      int depth);
  ExprId lowerPositionRef(QueryId qid,
                          cst::FunctionCallRef fn,
                          const CteMap &ctes,
                          const std::vector<ScopeFrame> &outerFrames,
                          int depth);
  ExprId lowerOverlayRef(QueryId qid,
                         cst::FunctionCallRef fn,
                         const CteMap &ctes,
                         const std::vector<ScopeFrame> &outerFrames,
                         int depth);

  QueryId lowerSingleSelectClauses(const std::vector<cst::SyntaxRef> &clauses,
                                   SourceRange origin,
                                   const CteMap &ctes,
                                   const std::vector<ScopeFrame> &outerFrames,
                                   int depth);
  std::size_t addTableRefFromCst(QueryId qid,
                                 cst::SyntaxRef tableNode,
                                 cst::SyntaxRef aliasTok,
                                 const CteMap &ctes,
                                 const std::vector<ScopeFrame> &outerFrames,
                                 int depth);
  void appendFromClauseRef(QueryId qid,
                           cst::FromClauseRef fromClause,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth);
  void appendJoinClauseRef(QueryId qid,
                           cst::JoinClauseRef joinClause,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth);
  std::optional<QueryId> lowerInsertRef(cst::InsertClauseRef ins, SourceRange origin);
  void lowerInsertConflictsRef(QueryId qid,
                               const SmallRefVec<16> &kids,
                               std::size_t &idx);
  std::optional<QueryId> lowerUpdateRef(cst::UpdateClauseRef upd, SourceRange origin);
  std::optional<QueryId> lowerDeleteRef(cst::DeleteClauseRef del, SourceRange origin);
  std::optional<QueryId> lowerMergeRef(cst::MergeClauseRef mrg, SourceRange origin);
  std::optional<QueryId> lowerValuesQueryRef(cst::StatementRef stmt, SourceRange origin);
  void parseTrailingLimitRef(cst::LimitClauseRef limitClause,
                             QueryId qid,
                             const CteMap &ctes,
                             const std::vector<ScopeFrame> &outerFrames,
                             int depth);
  void lowerRowLocksFromTrailing(QueryId qid,
                                 const std::vector<cst::SyntaxRef> &trailingToks);
  void lowerGroupByAndWindowRef(QueryId qid,
                                cst::GroupByClauseRef groupClause,
                                cst::WindowClauseRef windowClause,
                                const CteMap &ctes,
                                const std::vector<ScopeFrame> &outerFrames,
                                int depth);
  std::optional<QueryId> lowerCreateTable(const std::vector<TokenSlice> &tokens);
  std::optional<QueryId> lowerTransaction(const std::vector<TokenSlice> &tokens);
};

} // namespace quesail::sql::compiler::cst_model_detail
