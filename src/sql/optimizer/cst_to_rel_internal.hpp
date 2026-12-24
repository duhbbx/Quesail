// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer::cst_rel_detail {

struct TokenSlice {
  compiler::TokenKind kind = compiler::TokenKind::Word;
  std::string_view text;
  compiler::SourceRange range{};
};

std::string upperCopy(std::string_view s);
bool eqUpper(std::string_view a, std::string_view upperB) noexcept;
std::string stripIdentQuotes(std::string_view raw);
std::string unescapeStringLiteral(std::string_view raw);
bool isIdentToken(const TokenSlice &t) noexcept;
bool isAggregateFunctionName(std::string_view upperName) noexcept;
bool isClauseBoundaryWord(std::string_view w) noexcept;
bool isJoinStarterWord(std::string_view w) noexcept;
bool isSetOpWord(std::string_view w) noexcept;

struct TokenCursor {
  const std::vector<TokenSlice> &tokens;
  std::size_t pos = 0;

  bool eof() const noexcept { return pos >= tokens.size(); }
  const TokenSlice &peek(std::size_t ahead = 0) const noexcept {
    static const TokenSlice kEmpty{compiler::TokenKind::End, {}, {}};
    const std::size_t idx = pos + ahead;
    return idx < tokens.size() ? tokens[idx] : kEmpty;
  }
  const TokenSlice &take() noexcept { return tokens[pos++]; }

  bool atWord(std::string_view upperW, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == compiler::TokenKind::Word && eqUpper(t.text, upperW);
  }
  bool atSym(std::string_view sym, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == compiler::TokenKind::Symbol && t.text == sym;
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

struct TableInfo {
  std::size_t index = 0;
  std::string tableName;
  std::string alias;
  bool hasCatalogSchema = false;
  std::size_t outputBase = 0;
};

struct ScopeBindings {
  std::vector<TableInfo> tables;
  std::vector<ColumnRef> columns;
  std::unordered_map<std::string, std::size_t> qualifiedLookup;
  std::unordered_map<std::string, std::size_t> unqualifiedLookup;

  void indexColumn(std::size_t ordinal, const ColumnRef &col);
  std::size_t addColumn(std::size_t tableIdx, std::string name);
  std::size_t resolveOrRegister(std::string_view qualifier, std::string_view colName);
};

class CstExprLowerer {
public:
  CstExprLowerer(RexArena &arena, ScopeBindings &scope)
      : arena_(arena), scope_(scope) {}

  bool sawAggregate = false;
  bool sawWindow = false;
  std::vector<WindowGroup> windowGroups;

  RexId parseExpression(TokenCursor &cur, int depth = 0);
  std::vector<RexId> parseConjuncts(const std::vector<TokenSlice> &tokens);

private:
  RexArena &arena_;
  ScopeBindings &scope_;

  RexId makeBool(bool v, compiler::SourceRange r);
  RexId parseOr(TokenCursor &cur, int depth);
  RexId parseAnd(TokenCursor &cur, int depth);
  RexId parseNot(TokenCursor &cur, int depth);
  RexId parseComparison(TokenCursor &cur, int depth);
  RexId parseAdditive(TokenCursor &cur, int depth);
  RexId parseMultiplicative(TokenCursor &cur, int depth);
  RexId parseUnary(TokenCursor &cur, int depth);
  RexId parsePostfixCast(TokenCursor &cur, int depth);
  RexId parseCaseExpr(TokenCursor &cur, int depth);
  RexId parseCastExpr(TokenCursor &cur, int depth);
  RexId parsePrimary(TokenCursor &cur, int depth);
  void parseWindowOverClause(TokenCursor &cur, RexNode &fn, RexId fnId, int depth);
};

std::vector<TokenSlice> extractBalancedParens(TokenCursor &cur);
std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx = 0);

} // namespace quesail::sql::optimizer::cst_rel_detail
