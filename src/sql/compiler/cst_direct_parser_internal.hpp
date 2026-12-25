// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cctype>
#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {
CstParseResult parseSqlCstDirect(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &options = {},
    GreenNodeCache *cache = nullptr);
} // namespace quesail::sql::cst

namespace quesail::sql::cst::direct_detail {

using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SourceRange;
using compiler::TokenKind;

constexpr int kMaxParseDepth = 256;

inline bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

struct TokenMeta {
  std::size_t begin = 0;
  std::size_t end = 0;
};

bool isClauseBoundary(std::string_view w) noexcept;
bool isJoinStarter(std::string_view w) noexcept;
bool isExprStopWord(std::string_view w) noexcept;

class DirectCstParser {
public:
  DirectCstParser(const std::vector<std::shared_ptr<const GreenToken>> &tokens,
                  const std::vector<TokenMeta> &meta,
                  const std::vector<Diagnostic> &lexDiags)
      : tokens_(tokens), meta_(meta), lexDiags_(lexDiags) {
    stream_.reserve(tokens.size() * 2 + 16);
  }

  const CstEventStream &parseScript();

private:
  const std::vector<std::shared_ptr<const GreenToken>> &tokens_;
  const std::vector<TokenMeta> &meta_;
  const std::vector<Diagnostic> &lexDiags_;
  CstEventStream stream_;
  std::size_t pos_ = 0;

  bool eof(std::size_t ahead = 0) const noexcept { return pos_ + ahead >= tokens_.size(); }
  SyntaxKind curKind(std::size_t ahead = 0) const noexcept {
    return eof(ahead) ? SyntaxKind::EndOfFile : tokens_[pos_ + ahead]->kind;
  }
  const GreenToken *peek(std::size_t ahead = 0) const noexcept {
    return eof(ahead) ? nullptr : tokens_[pos_ + ahead].get();
  }
  TokenKind tokKind(std::size_t ahead = 0) const noexcept {
    const auto *t = peek(ahead);
    return t ? t->tokenKind : TokenKind::End;
  }
  std::string_view tokText(std::size_t ahead = 0) const noexcept {
    const auto *t = peek(ahead);
    return t ? std::string_view(t->text) : std::string_view{};
  }
  bool atEofToken(std::size_t ahead = 0) const noexcept {
    return eof(ahead) || curKind(ahead) == SyntaxKind::EndOfFile;
  }
  bool atSemi(std::size_t ahead = 0) const noexcept {
    return curKind(ahead) == SyntaxKind::Semicolon;
  }
  bool atWord(std::string_view upper, std::size_t ahead = 0) const noexcept {
    const auto *t = peek(ahead);
    return t && t->tokenKind == TokenKind::Word && eqUpper(t->text, upper);
  }
  bool atSym(std::string_view sym, std::size_t ahead = 0) const noexcept {
    const auto *t = peek(ahead);
    return t && t->tokenKind == TokenKind::Symbol && t->text == sym;
  }
  bool atIdent(std::size_t ahead = 0) const noexcept {
    const auto k = tokKind(ahead);
    return k == TokenKind::Word || k == TokenKind::Identifier;
  }
  SourceRange curRange() const noexcept {
    if (pos_ < meta_.size()) return {meta_[pos_].begin, meta_[pos_].end};
    return {};
  }
  std::size_t emit() {
    const std::size_t idx = pos_++;
    if (idx < tokens_.size()) stream_.token(idx);
    return idx;
  }
  bool eatWord(std::string_view upper) {
    if (atWord(upper)) { emit(); return true; }
    return false;
  }
  bool eatSym(std::string_view sym) {
    if (atSym(sym)) { emit(); return true; }
    return false;
  }
  bool beginsTransactionOnly() const noexcept {
    if (!atWord("BEGIN")) return false;
    if (atEofToken(1) || atSemi(1)) return true;
    return atWord("TRANSACTION", 1) || atWord("WORK", 1) || atWord("DEFERRED", 1) ||
           atWord("IMMEDIATE", 1) || atWord("EXCLUSIVE", 1) || atWord("TRY", 1) ||
           atWord("CATCH", 1);
  }
  bool isEndSubBlock() const noexcept {
    return atWord("END") &&
           (atWord("IF", 1) || atWord("LOOP", 1) || atWord("WHILE", 1) ||
            atWord("REPEAT", 1) || atWord("FOR", 1));
  }

  void parseQualifiedName();
  void parseParenGroup(int depth);
  void parseCastTypeSpec(int depth);
  void parseTypeTokens(int depth);
  void parseFrameBound(int depth);
  void parseWindowSpecBody(int depth);
  void parseOverClause(int depth);
  void parseFunctionArgs(int depth);
  void parseCaseExpression(int depth);
  bool parsePrimary(int depth);
  int infixBindingPower() const noexcept;
  bool parseExpression(int minBp, int depth);

  void parseSelectItemList(int depth);
  void parseSelectClause(int depth);
  void parseTableFactor(int depth);
  void parseFromClause(int depth);
  void parseJoinClause(int depth);
  void parseWhereLikeClause(SyntaxKind sk, int depth);
  void parseGroupByClause(int depth);
  void parseWindowClause(int depth);
  void parseOrderByClause(int depth);
  void parseLimitClause(int depth);
  void parseWithClause(int depth);
  void parseReturningClause(int depth);
  void parseQueryClauses(int depth, bool stopAtCloseParen);
  void parseInsertClause(int depth);
  void parseUpdateClause(int depth);
  void parseDeleteClause(int depth);
  void parseMergeClause(int depth);
  void parseCreateClause(int depth);
  void parseAlterClause(int depth);
  void parseDropClause();
  void parseProceduralTail(int depth);
  void parseBeginEndBlock(int depth);
  void parseStatement(int depth, bool stopAtCloseParen = false);
};

} // namespace quesail::sql::cst::direct_detail
