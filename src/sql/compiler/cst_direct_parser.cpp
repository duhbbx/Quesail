// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/direct_parser.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SourceRange;
using compiler::TokenKind;

constexpr int kMaxParseDepth = 64;

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

SyntaxKind classifyComment(std::string_view raw) noexcept {
  if (raw.size() >= 2 && raw[0] == '/' && raw[1] == '*') {
    return SyntaxKind::BlockCommentTrivia;
  }
  return SyntaxKind::LineCommentTrivia;
}

void appendGapTrivia(std::string_view gap, std::vector<GreenTrivia> &out, bool &hadOpaque) {
  std::size_t i = 0;
  while (i < gap.size()) {
    const char ch = gap[i];
    if (ch == '\r' || ch == '\n') {
      const std::size_t start = i;
      while (i < gap.size() && (gap[i] == '\r' || gap[i] == '\n')) ++i;
      out.push_back({SyntaxKind::NewlineTrivia, std::string(gap.substr(start, i - start))});
    } else if (ch == ' ' || ch == '\t' || ch == '\f' || ch == '\v') {
      const std::size_t start = i;
      while (i < gap.size() &&
             (gap[i] == ' ' || gap[i] == '\t' || gap[i] == '\f' || gap[i] == '\v')) {
        ++i;
      }
      out.push_back({SyntaxKind::WhitespaceTrivia, std::string(gap.substr(start, i - start))});
    } else {
      const std::size_t start = i;
      while (i < gap.size() && gap[i] != ' ' && gap[i] != '\t' && gap[i] != '\r' &&
             gap[i] != '\n' && gap[i] != '\f' && gap[i] != '\v') {
        ++i;
      }
      out.push_back({SyntaxKind::OpaqueTrivia, std::string(gap.substr(start, i - start))});
      hadOpaque = true;
    }
  }
}

struct TokenMeta {
  std::size_t begin = 0;
  std::size_t end = 0;
};

void buildLosslessTokens(Dialect dialect,
                         std::string_view source,
                         const LanguageOptions &options,
                         GreenNodeCache *cache,
                         std::vector<std::shared_ptr<const GreenToken>> &outTokens,
                         std::vector<TokenMeta> &outMeta,
                         std::vector<Diagnostic> &outLexDiags) {
  Compilation lexComp(dialect, std::string(source), options, "<cst-direct>");
  try {
    compiler::lex(lexComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    lexComp.diagnostics.push_back({DiagnosticCode::LexicalError, {0, source.size()}, ex.what()});
  }
  outLexDiags = lexComp.diagnostics;

  std::size_t cursor = 0;
  std::vector<GreenTrivia> pendingTrivia;
  bool pendingOpaque = false;

  auto makeTok = [&](SyntaxKind sk, TokenKind tk, std::string_view text,
                     std::string value, std::vector<GreenTrivia> lead, bool err) {
    if (cache) {
      return cache->internToken(sk, tk, std::string(text), std::move(value),
                                std::move(lead), {}, err);
    }
    return GreenToken::make(sk, tk, std::string(text), std::move(value),
                            std::move(lead), {}, err);
  };

  for (const auto &tok : lexComp.tokens) {
    if (tok.kind == TokenKind::End) break;
    const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, source.size()));
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, source.size()));
    if (tokBegin > cursor) {
      appendGapTrivia(source.substr(cursor, tokBegin - cursor), pendingTrivia, pendingOpaque);
    }
    const std::string_view raw = source.substr(tokBegin, tokEnd - tokBegin);
    if (tok.kind == TokenKind::Comment) {
      pendingTrivia.push_back({classifyComment(raw), std::string(raw)});
      cursor = tokEnd;
      continue;
    }
    if (raw.empty()) {
      cursor = tokEnd;
      continue;
    }
    bool tokErr = pendingOpaque;
    for (const auto &d : outLexDiags) {
      if (d.severity == DiagnosticSeverity::Error &&
          d.range.begin >= tokBegin && d.range.begin < tokEnd) {
        tokErr = true;
        break;
      }
    }
    const SyntaxKind sk = (tok.kind == TokenKind::Symbol && raw == ";")
                              ? SyntaxKind::Semicolon
                              : SyntaxKind::Token;
    outTokens.push_back(makeTok(sk, tok.kind, raw, tok.value, std::move(pendingTrivia), tokErr));
    outMeta.push_back({tokBegin, tokEnd});
    pendingTrivia.clear();
    pendingOpaque = false;
    cursor = tokEnd;
  }

  if (cursor < source.size()) {
    appendGapTrivia(source.substr(cursor, source.size() - cursor), pendingTrivia, pendingOpaque);
  }
  outTokens.push_back(
      makeTok(SyntaxKind::EndOfFile, TokenKind::End, "", "", std::move(pendingTrivia), pendingOpaque));
  outMeta.push_back({source.size(), source.size()});
}

bool isClauseBoundary(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "WINDOW") ||
         eqUpper(w, "ORDER") || eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") ||
         eqUpper(w, "FETCH") || eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") ||
         eqUpper(w, "EXCEPT") || eqUpper(w, "RETURNING") || eqUpper(w, "INTO") ||
         eqUpper(w, "FOR") || eqUpper(w, "VALUES") || eqUpper(w, "SET");
}

bool isJoinStarter(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

bool isExprStopWord(std::string_view w) noexcept {
  return isClauseBoundary(w) || isJoinStarter(w) || eqUpper(w, "AS") ||
         eqUpper(w, "ON") || eqUpper(w, "USING") || eqUpper(w, "WHEN") ||
         eqUpper(w, "THEN") || eqUpper(w, "ELSE") || eqUpper(w, "END") ||
         eqUpper(w, "ASC") || eqUpper(w, "DESC") || eqUpper(w, "NULLS") ||
         eqUpper(w, "FIRST") || eqUpper(w, "LAST") || eqUpper(w, "ONLY") ||
         eqUpper(w, "ROWS") || eqUpper(w, "ROW") || eqUpper(w, "OVER") ||
         eqUpper(w, "PARTITION") || eqUpper(w, "RANGE") || eqUpper(w, "GROUPS") ||
         eqUpper(w, "CASCADE") || eqUpper(w, "RESTRICT");
}

class DirectCstParser {
public:
  DirectCstParser(const std::vector<std::shared_ptr<const GreenToken>> &tokens,
                  const std::vector<TokenMeta> &meta,
                  const std::vector<Diagnostic> &lexDiags)
      : tokens_(tokens), meta_(meta), lexDiags_(lexDiags) {
    stream_.reserve(tokens.size() * 2 + 16);
  }

  const CstEventStream &parseScript() {
    stream_.startNode(SyntaxKind::Script);
    for (const auto &d : lexDiags_) {
      if (d.severity == DiagnosticSeverity::Error) {
        // Attach statement-level error via each statement below; keep clean root if none.
      }
    }
    while (!eof()) {
      if (curKind() == SyntaxKind::EndOfFile) {
        emit();
        continue;
      }
      parseStatement(0);
    }
    stream_.finishNodeWithMeta(/*cleanBoundary=*/true, /*endsWithSemicolon=*/false);
    return stream_;
  }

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
    stream_.token(idx);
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

  void parseQualifiedName() {
    if (!atIdent()) return;
    stream_.startNode(SyntaxKind::QualifiedName);
    emit();
    while (atSym(".")) {
      emit();
      if (atIdent() || atSym("*")) {
        emit();
      } else {
        stream_.missingToken("identifier", curRange());
        break;
      }
    }
    stream_.finishNode();
  }

  // Consumes a balanced (...) group into ParenthesizedGroup or SubqueryExpression.
  void parseParenGroup(int depth) {
    if (!atSym("(") || depth > kMaxParseDepth) return;
    const bool isSubq = atWord("SELECT", 1) || atWord("WITH", 1);
    stream_.startNode(isSubq ? SyntaxKind::SubqueryExpression : SyntaxKind::ParenthesizedGroup);
    emit(); // '('
    if (isSubq) {
      parseStatement(depth + 1, /*stopAtCloseParen=*/true);
    } else {
      bool needComma = false;
      while (!atEofToken() && !atSym(")")) {
        if (atSemi()) break;
        if (needComma && eatSym(",")) {
          needComma = false;
          continue;
        }
        const std::size_t before = pos_;
        if (!parseExpression(0, depth + 1)) {
          if (pos_ == before) emit();
        }
        needComma = true;
      }
    }
    if (atSym(")")) emit();
    else {
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.missingToken(")", curRange());
      stream_.finishNode();
    }
    stream_.finishNode();
  }

  void parseCastTypeSpec(int depth) {
    if (depth > kMaxParseDepth) return;
    if (!atIdent()) {
      stream_.missingToken("type", curRange());
      return;
    }
    parseQualifiedName();
    // Multi-word SQL standard types
    if (atWord("PRECISION") || atWord("VARYING")) {
      emit();
    } else if ((atWord("WITH") || atWord("WITHOUT")) &&
               atWord("TIME", 1) && atWord("ZONE", 2)) {
      emit();
      emit();
      emit();
    }
    if (atSym("(")) parseParenGroup(depth + 1);
    while (atSym("[")) {
      emit();
      if (atSym("]")) emit();
    }
  }

  void parseTypeTokens(int depth) {
    if (depth > kMaxParseDepth) return;
    bool consumed = false;
    while (!atEofToken() && !atSemi() && !atSym(",") && !atSym(")")) {
      if (atSym("(")) {
        parseParenGroup(depth + 1);
        consumed = true;
        continue;
      }
      if (atWord("NOT") || atWord("NULL") || atWord("PRIMARY") || atWord("UNIQUE") ||
          atWord("DEFAULT") || atWord("CHECK") || atWord("CONSTRAINT") ||
          atWord("REFERENCES") || atWord("COLLATE") || atWord("GENERATED") ||
          atWord("AUTO_INCREMENT") || atWord("IDENTITY") || atWord("AS") ||
          isExprStopWord(tokText())) {
        if (consumed) break;
        // Allow "DOUBLE PRECISION", "CHARACTER VARYING", "TIMESTAMP WITH TIME ZONE"
        if (!atWord("TIME") && !atWord("ZONE") && !atWord("WITH") && !atWord("WITHOUT") &&
            !atWord("PRECISION") && !atWord("VARYING")) {
          break;
        }
      }
      emit();
      consumed = true;
    }
  }

  void parseFrameBound(int depth) {
    if (eatWord("UNBOUNDED")) {
      eatWord("PRECEDING") || eatWord("FOLLOWING");
    } else if (eatWord("CURRENT")) {
      eatWord("ROW");
    } else if (parseExpression(0, depth + 1)) {
      eatWord("PRECEDING") || eatWord("FOLLOWING");
    }
  }

  void parseOverClause(int depth) {
    if (!atWord("OVER") || depth > kMaxParseDepth) return;
    stream_.startNode(SyntaxKind::OverClause);
    emit(); // OVER
    if (atSym("(")) {
      emit(); // '('
      while (!atEofToken() && !atSym(")") && !atSemi()) {
        const std::size_t before = pos_;
        if (atWord("PARTITION") && atWord("BY", 1)) {
          emit();
          emit();
          while (!atEofToken() && !atSym(")") && !atWord("ORDER") && !atWord("ROWS") &&
                 !atWord("RANGE") && !atWord("GROUPS")) {
            if (!parseExpression(0, depth + 1)) break;
            if (!eatSym(",")) break;
          }
        } else if (atWord("ORDER") && atWord("BY", 1)) {
          emit();
          emit();
          while (!atEofToken() && !atSym(")") && !atWord("ROWS") && !atWord("RANGE") &&
                 !atWord("GROUPS")) {
            if (!parseExpression(0, depth + 1)) break;
            eatWord("ASC") || eatWord("DESC");
            if (eatWord("NULLS")) eatWord("FIRST") || eatWord("LAST");
            if (!eatSym(",")) break;
          }
        } else if (atWord("ROWS") || atWord("RANGE") || atWord("GROUPS")) {
          emit(); // frame unit
          if (eatWord("BETWEEN")) {
            parseFrameBound(depth + 1);
            if (eatWord("AND")) {
              parseFrameBound(depth + 1);
            }
          } else {
            parseFrameBound(depth + 1);
          }
          if (eatWord("EXCLUDE")) {
            if (eatWord("CURRENT")) eatWord("ROW");
            else if (eatWord("NO")) eatWord("OTHERS");
            else eatWord("GROUP") || eatWord("TIES");
          }
        } else if (pos_ == before) {
          emit();
        }
      }
      if (atSym(")")) emit();
      else stream_.missingToken(")", curRange());
    } else if (atIdent()) {
      parseQualifiedName();
    } else {
      stream_.missingToken("(", curRange());
    }
    stream_.finishNode();
  }

  void parseFunctionArgs(int depth) {
    if (!atSym("(") || depth > kMaxParseDepth) return;
    stream_.startNode(SyntaxKind::ArgumentList);
    emit(); // '('
    if (!atSym(")")) {
      eatWord("DISTINCT") || eatWord("ALL");
      while (!atEofToken() && !atSym(")") && !atSemi()) {
        const std::size_t before = pos_;
        if (atSym("*") && (atSym(")", 1) || atSym(",", 1))) {
          emit();
        } else {
          parseExpression(0, depth + 1);
          if (eatWord("AS")) {
            parseTypeTokens(depth + 1);
          }
        }
        if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
        if (pos_ == before) emit();
        else break;
      }
    }
    if (atSym(")")) emit();
    else {
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.missingToken(")", curRange());
      stream_.finishNode();
    }
    stream_.finishNode();
  }

  void parseCaseExpression(int depth) {
    stream_.startNode(SyntaxKind::CaseExpression);
    emit(); // CASE
    if (!atWord("WHEN") && !atWord("END") && !atEofToken() && !atSemi()) {
      parseExpression(0, depth + 1);
    }
    while (atWord("WHEN")) {
      emit(); // WHEN
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
      if (eatWord("THEN")) {
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
      } else {
        stream_.missingToken("THEN", curRange());
      }
    }
    if (eatWord("ELSE")) {
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
    }
    if (!eatWord("END")) {
      stream_.missingToken("END", curRange());
    }
    stream_.finishNode();
  }

  // Returns true if a primary expression was emitted.
  bool parsePrimary(int depth) {
    if (atEofToken() || atSemi() || atSym(")") || atSym(",") || depth > kMaxParseDepth) {
      return false;
    }
    if (atWord("CASE")) {
      parseCaseExpression(depth + 1);
      return true;
    }
    if (atWord("EXISTS") && atSym("(", 1)) {
      stream_.startNode(SyntaxKind::UnaryExpression);
      emit(); // EXISTS
      parseParenGroup(depth + 1);
      stream_.finishNode();
      return true;
    }
    if (atWord("NOT") || atWord("CONNECT_BY_ROOT") || atWord("PRIOR") ||
        atSym("-") || atSym("+") || atSym("~")) {
      if (atWord("NOT") && atWord("EXISTS", 1) && atSym("(", 2)) {
        stream_.startNode(SyntaxKind::UnaryExpression);
        emit(); // NOT
        parsePrimary(depth + 1);
        stream_.finishNode();
        return true;
      }
      const int rhsBp = atWord("NOT") ? 25 : 55;
      stream_.startNode(SyntaxKind::UnaryExpression);
      emit();
      if (!parseExpression(rhsBp, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
      stream_.finishNode();
      return true;
    }
    if (atSym("(")) {
      parseParenGroup(depth + 1);
      return true;
    }
    if (atWord("NULL") || atWord("TRUE") || atWord("FALSE") || atWord("DEFAULT") ||
        tokKind() == TokenKind::Number || tokKind() == TokenKind::String ||
        tokKind() == TokenKind::Parameter || atSym("*")) {
      emit();
      return true;
    }
    if (atSym("?") || atSym(":")) {
      emit();
      if (tokKind() == TokenKind::Word || tokKind() == TokenKind::Number) emit();
      return true;
    }
    if (atIdent()) {
      if (isExprStopWord(tokText())) return false;
      const CstCheckpoint cp = stream_.checkpoint(pos_);
      if (atWord("CAST") && atSym("(", 1)) {
        stream_.startNode(SyntaxKind::FunctionCall);
        emit(); // CAST
        parseFunctionArgs(depth + 1);
        stream_.finishNode();
        return true;
      }
      parseQualifiedName();
      if (atSym("(")) {
        stream_.startNodeAt(cp, SyntaxKind::FunctionCall);
        parseFunctionArgs(depth + 1);
        if (atWord("FILTER") && atSym("(", 1)) {
          emit(); // FILTER
          emit(); // '('
          eatWord("WHERE");
          if (!parseExpression(0, depth + 1)) {
            stream_.missingToken("expression", curRange());
          }
          if (atSym(")")) emit();
          else stream_.missingToken(")", curRange());
        }
        if (atWord("OVER")) parseOverClause(depth + 1);
        stream_.finishNode();
      }
      return true;
    }
    return false;
  }

  int infixBindingPower() const noexcept {
    if (atEofToken() || atSemi() || atSym(")") || atSym(",")) return -1;
    if (atSym("::")) return 70;
    if (atSym("*") || atSym("/") || atSym("%")) return 50;
    if (atSym("+") || atSym("-") || atSym("||")) return 40;
    if (atSym("=") || atSym("<>") || atSym("!=") || atSym("<") || atSym("<=") ||
        atSym(">") || atSym(">=")) {
      return 30;
    }
    if (atWord("IS") || atWord("LIKE") || atWord("ILIKE") || atWord("IN") ||
        atWord("BETWEEN")) {
      return 30;
    }
    if (atWord("NOT") &&
        (atWord("LIKE", 1) || atWord("ILIKE", 1) || atWord("IN", 1) || atWord("BETWEEN", 1))) {
      return 30;
    }
    if (atWord("AND")) return 20;
    if (atWord("OR")) return 10;
    return -1;
  }

  bool parseExpression(int minBp, int depth) {
    if (depth > kMaxParseDepth) return false;
    const CstCheckpoint cp = stream_.checkpoint(pos_);
    if (!parsePrimary(depth)) return false;

    while (!atEofToken()) {
      const int bp = infixBindingPower();
      if (bp < 0 || bp < minBp) break;

      if (atSym("::")) {
        emit(); // '::'
        parseCastTypeSpec(depth + 1);
        stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
        stream_.finishNode();
        continue;
      }

      if (atWord("IS")) {
        emit(); // IS
        eatWord("NOT");
        if (eatWord("DISTINCT")) {
          eatWord("FROM");
          if (!parseExpression(bp + 1, depth + 1)) {
            stream_.missingToken("expression", curRange());
          }
        } else if (eatWord("NULL") || eatWord("TRUE") || eatWord("FALSE") ||
                   eatWord("UNKNOWN")) {
          // unary-right predicate inside BinaryExpression
        } else {
          stream_.missingToken("NULL", curRange());
        }
        stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
        stream_.finishNode();
        continue;
      }

      if ((atWord("NOT") && atWord("IN", 1)) || atWord("IN")) {
        eatWord("NOT");
        emit(); // IN
        if (atSym("(")) parseParenGroup(depth + 1);
        else if (!parseExpression(bp + 1, depth + 1)) {
          stream_.missingToken("(", curRange());
        }
        stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
        stream_.finishNode();
        continue;
      }

      if ((atWord("NOT") && atWord("BETWEEN", 1)) || atWord("BETWEEN")) {
        eatWord("NOT");
        emit(); // BETWEEN
        if (!parseExpression(35, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
        if (eatWord("AND")) {
          if (!parseExpression(35, depth + 1)) {
            stream_.missingToken("expression", curRange());
          }
        } else {
          stream_.missingToken("AND", curRange());
        }
        stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
        stream_.finishNode();
        continue;
      }

      if (atWord("NOT") && (atWord("LIKE", 1) || atWord("ILIKE", 1))) {
        emit(); // NOT
      }
      emit(); // operator token
      if (!parseExpression(bp + 1, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
      stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
      stream_.finishNode();
    }
    return true;
  }

  void parseSelectItemList(int depth) {
    stream_.startNode(SyntaxKind::SelectItemList);
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (isClauseBoundary(tokText()) || isJoinStarter(tokText())) break;
      const std::size_t before = pos_;
      stream_.startNode(SyntaxKind::SelectItem);
      if (parseExpression(0, depth + 1)) {
        if (eatWord("AS")) {
          if (atIdent()) emit();
          else stream_.missingToken("alias", curRange());
        } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText())) {
          emit();
        }
      } else {
        stream_.missingToken("expression", curRange());
      }
      stream_.finishNode();
      if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
      if (pos_ == before) break;
    }
    stream_.finishNode();
  }

  void parseSelectClause(int depth) {
    stream_.startNode(SyntaxKind::SelectClause);
    emit(); // SELECT
    if (eatWord("DISTINCT")) {
      if (atWord("ON") && atSym("(", 1)) {
        emit(); // ON
        parseParenGroup(depth + 1);
      }
    } else {
      eatWord("ALL");
    }
    if (atWord("TOP")) {
      emit(); // TOP
      parsePrimary(depth + 1);
    }
    parseSelectItemList(depth);
    stream_.finishNode();
  }

  void parseTableFactor(int depth) {
    if (atSym("(")) {
      parseParenGroup(depth + 1);
    } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText())) {
      parseQualifiedName();
    } else {
      return;
    }
    if (eatWord("AS")) {
      if (atIdent()) emit();
    } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText()) &&
               !atWord("ON") && !atWord("USING")) {
      emit();
    }
  }

  void parseFromClause(int depth) {
    stream_.startNode(SyntaxKind::FromClause);
    emit(); // FROM
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (isClauseBoundary(tokText()) || isJoinStarter(tokText()) || atWord("USING") ||
          (atWord("START") && atWord("WITH", 1)) ||
          (atWord("CONNECT") && atWord("BY", 1))) break;
      const std::size_t before = pos_;
      parseTableFactor(depth + 1);
      if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
      if (pos_ == before) break;
    }
    stream_.finishNode();
  }

  void parseJoinClause(int depth) {
    stream_.startNode(SyntaxKind::JoinClause);
    while (atWord("NATURAL") || atWord("INNER") || atWord("LEFT") || atWord("RIGHT") ||
           atWord("FULL") || atWord("CROSS") || atWord("OUTER")) {
      emit();
    }
    if (eatWord("JOIN")) {
      parseTableFactor(depth + 1);
      if (eatWord("ON")) {
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("condition", curRange());
        }
      } else if (eatWord("USING") && atSym("(")) {
        parseParenGroup(depth + 1);
      }
    }
    stream_.finishNode();
  }

  void parseWhereLikeClause(SyntaxKind sk, int depth) {
    stream_.startNode(sk);
    emit(); // WHERE or HAVING
    if (!parseExpression(0, depth + 1)) {
      stream_.missingToken("expression", curRange());
    }
    stream_.finishNode();
  }

  void parseGroupByClause(int depth) {
    stream_.startNode(SyntaxKind::GroupByClause);
    emit(); // GROUP
    if (eatWord("BY")) {
      bool any = false;
      while (!atEofToken() && !atSemi() && !atSym(")")) {
        if (isClauseBoundary(tokText())) break;
        if (!parseExpression(0, depth + 1)) break;
        any = true;
        if (!eatSym(",")) break;
      }
      if (!any) stream_.missingToken("expression", curRange());
    } else {
      stream_.missingToken("BY", curRange());
    }
    stream_.finishNode();
  }

  void parseOrderByClause(int depth) {
    stream_.startNode(SyntaxKind::OrderByClause);
    emit(); // ORDER
    if (eatWord("BY")) {
      bool any = false;
      while (!atEofToken() && !atSemi() && !atSym(")")) {
        if (isClauseBoundary(tokText())) break;
        if (!parseExpression(0, depth + 1)) break;
        any = true;
        eatWord("ASC") || eatWord("DESC");
        if (eatWord("NULLS")) eatWord("FIRST") || eatWord("LAST");
        if (!eatSym(",")) break;
      }
      if (!any) stream_.missingToken("expression", curRange());
    } else {
      stream_.missingToken("BY", curRange());
    }
    stream_.finishNode();
  }

  void parseLimitClause(int depth) {
    stream_.startNode(SyntaxKind::LimitClause);
    emit(); // LIMIT / OFFSET / FETCH
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (isClauseBoundary(tokText()) && !atWord("OFFSET") && !atWord("FETCH")) break;
      const std::size_t before = pos_;
      if (atWord("OFFSET") || atWord("FETCH") || atWord("FIRST") || atWord("NEXT") ||
          atWord("ROWS") || atWord("ROW") || atWord("ONLY") || atSym(",")) {
        emit();
        continue;
      }
      if (!parseExpression(0, depth + 1)) {
        if (pos_ == before) break;
      }
    }
    stream_.finishNode();
  }

  void parseWithClause(int depth) {
    stream_.startNode(SyntaxKind::WithClause);
    emit(); // WITH
    eatWord("RECURSIVE");
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (!atIdent() || atWord("SELECT")) break;
      stream_.startNode(SyntaxKind::CteDefinition);
      emit(); // CTE name
      if (atSym("(")) parseParenGroup(depth + 1);
      eatWord("AS");
      eatWord("NOT");
      eatWord("MATERIALIZED");
      if (atSym("(")) parseParenGroup(depth + 1);
      else stream_.missingToken("(", curRange());
      stream_.finishNode();
      if (!eatSym(",")) break;
    }
    stream_.finishNode();
  }

  void parseReturningClause(int depth) {
    stream_.startNode(SyntaxKind::ReturningClause);
    emit(); // RETURNING
    parseSelectItemList(depth);
    stream_.finishNode();
  }

  void parseQueryClauses(int depth, bool stopAtCloseParen) {
    while (!atEofToken() && !atSemi()) {
      if (stopAtCloseParen && atSym(")")) break;
      const std::size_t before = pos_;
      if (atWord("WITH")) parseWithClause(depth);
      else if (atWord("SELECT")) parseSelectClause(depth);
      else if (atWord("FROM")) parseFromClause(depth);
      else if (isJoinStarter(tokText())) parseJoinClause(depth);
      else if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth);
      else if (atWord("GROUP")) parseGroupByClause(depth);
      else if (atWord("HAVING")) parseWhereLikeClause(SyntaxKind::HavingClause, depth);
      else if (atWord("ORDER")) parseOrderByClause(depth);
      else if (atWord("LIMIT") || atWord("OFFSET") || atWord("FETCH")) parseLimitClause(depth);
      else if (atWord("RETURNING")) parseReturningClause(depth);
      else if (atWord("UNION") || atWord("INTERSECT") || atWord("EXCEPT")) {
        stream_.startNode(SyntaxKind::SetOperationClause);
        emit();
        eatWord("ALL") || eatWord("DISTINCT");
        stream_.finishNode();
      } else {
        break;
      }
      if (pos_ == before) break;
    }
  }

  void parseInsertClause(int depth) {
    stream_.startNode(SyntaxKind::InsertClause);
    emit(); // INSERT
    eatWord("INTO");
    if (atIdent()) parseQualifiedName();
    if (atSym("(") && !atWord("SELECT", 1) && !atWord("WITH", 1)) {
      stream_.startNode(SyntaxKind::InsertColumnList);
      emit();
      while (!atEofToken() && !atSym(")") && !atSemi()) {
        if (atIdent()) emit();
        if (!eatSym(",")) break;
      }
      if (atSym(")")) emit();
      stream_.finishNode();
    }
    if (atWord("DEFAULT") && atWord("VALUES", 1)) {
      emit(); // DEFAULT
      emit(); // VALUES
    } else if (atWord("VALUES")) {
      stream_.startNode(SyntaxKind::ValuesClause);
      emit();
      while (atSym("(")) {
        parseParenGroup(depth + 1);
        if (!eatSym(",")) break;
      }
      stream_.finishNode();
    } else if (atWord("SELECT") || atWord("WITH")) {
      parseQueryClauses(depth + 1, false);
    }
    if (atWord("ON") && atWord("CONFLICT", 1)) {
      emit(); // ON
      emit(); // CONFLICT
      if (atSym("(")) parseParenGroup(depth + 1);
      if (atWord("ON") && atWord("CONSTRAINT", 1)) {
        emit();
        emit();
        if (atIdent()) parseQualifiedName();
      }
      if (eatWord("DO")) {
        if (eatWord("NOTHING")) {
          // done
        } else if (eatWord("UPDATE")) {
          if (atWord("SET")) {
            stream_.startNode(SyntaxKind::SetClause);
            emit(); // SET
            while (!atEofToken() && !atSemi()) {
              if (atWord("WHERE") || atWord("RETURNING")) break;
              const std::size_t before = pos_;
              stream_.startNode(SyntaxKind::Assignment);
              if (atIdent()) parseQualifiedName();
              if (eatSym("=")) {
                if (!parseExpression(0, depth + 1)) {
                  stream_.missingToken("expression", curRange());
                }
              }
              stream_.finishNode();
              if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
              if (pos_ == before) break;
            }
            stream_.finishNode();
          }
          if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
        }
      }
    } else if (atWord("ON") && atWord("DUPLICATE", 1) && atWord("KEY", 2) && atWord("UPDATE", 3)) {
      emit(); // ON
      emit(); // DUPLICATE
      emit(); // KEY
      emit(); // UPDATE
      stream_.startNode(SyntaxKind::SetClause);
      while (!atEofToken() && !atSemi()) {
        if (atWord("RETURNING")) break;
        const std::size_t before = pos_;
        stream_.startNode(SyntaxKind::Assignment);
        if (atIdent()) parseQualifiedName();
        if (eatSym("=")) {
          if (!parseExpression(0, depth + 1)) {
            stream_.missingToken("expression", curRange());
          }
        }
        stream_.finishNode();
        if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
        if (pos_ == before) break;
      }
      stream_.finishNode();
    }
    if (atWord("RETURNING")) parseReturningClause(depth + 1);
    stream_.finishNode();
  }

  void parseUpdateClause(int depth) {
    stream_.startNode(SyntaxKind::UpdateClause);
    emit(); // UPDATE
    if (atIdent()) parseQualifiedName();
    if (eatWord("AS") && atIdent()) emit();
    else if (atIdent() && !atWord("SET")) emit();
    if (atWord("SET")) {
      stream_.startNode(SyntaxKind::SetClause);
      emit(); // SET
      while (!atEofToken() && !atSemi()) {
        if (atWord("WHERE") || atWord("RETURNING") || atWord("FROM")) break;
        const std::size_t before = pos_;
        stream_.startNode(SyntaxKind::Assignment);
        if (atIdent()) parseQualifiedName();
        if (eatSym("=")) {
          if (!parseExpression(0, depth + 1)) {
            stream_.missingToken("expression", curRange());
          }
        }
        stream_.finishNode();
        if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
        if (pos_ == before) break;
      }
      stream_.finishNode();
    }
    if (atWord("FROM")) {
      parseFromClause(depth + 1);
      while (isJoinStarter(tokText())) parseJoinClause(depth + 1);
    }
    if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
    if (atWord("RETURNING")) parseReturningClause(depth + 1);
    stream_.finishNode();
  }

  void parseDeleteClause(int depth) {
    stream_.startNode(SyntaxKind::DeleteClause);
    emit(); // DELETE
    if (atWord("FROM")) {
      parseFromClause(depth + 1);
    }
    if (atWord("USING")) {
      emit(); // USING
      while (!atEofToken() && !atSemi()) {
        if (atWord("WHERE") || atWord("RETURNING") || isJoinStarter(tokText())) break;
        const std::size_t before = pos_;
        parseTableFactor(depth + 1);
        if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
        if (pos_ == before) break;
      }
      while (isJoinStarter(tokText())) parseJoinClause(depth + 1);
    }
    if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
    if (atWord("RETURNING")) parseReturningClause(depth + 1);
    stream_.finishNode();
  }

  void parseCreateClause(int depth) {
    stream_.startNode(SyntaxKind::CreateClause);
    emit(); // CREATE
    if (atWord("OR") && atWord("REPLACE", 1)) { emit(); emit(); }
    eatWord("TEMP") || eatWord("TEMPORARY");
    eatWord("UNIQUE");
    if (atWord("TABLE")) {
      stream_.startNode(SyntaxKind::CreateTableClause);
      emit(); // TABLE
      if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
        emit(); emit(); emit();
      }
      if (atIdent()) parseQualifiedName();
      if (atSym("(")) {
        stream_.startNode(SyntaxKind::ColumnDefList);
        emit(); // '('
        while (!atEofToken() && !atSym(")") && !atSemi()) {
          const std::size_t before = pos_;
          const bool isCon = atWord("PRIMARY") || atWord("UNIQUE") || atWord("FOREIGN") ||
                             atWord("CONSTRAINT") || atWord("CHECK");
          stream_.startNode(isCon ? SyntaxKind::ConstraintDef : SyntaxKind::ColumnDef);
          int pd = 0;
          while (!atEofToken() && !atSemi()) {
            if (pd == 0 && (atSym(",") || atSym(")"))) break;
            if (atSym("(")) ++pd;
            else if (atSym(")") && pd > 0) --pd;
            emit();
          }
          stream_.finishNode();
          if (eatSym(",")) {
            if (atSym(")")) {
              stream_.startNode(SyntaxKind::ErrorNode);
              stream_.error("Trailing comma in column definition list", curRange());
              stream_.finishNode();
              break;
            }
            continue;
          }
          if (pos_ == before) break;
        }
        if (atSym(")")) emit();
        else {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.missingToken(")", curRange());
          stream_.finishNode();
        }
        stream_.finishNode();
      }
      stream_.finishNode();
    } else if (atWord("VIEW")) {
      stream_.startNode(SyntaxKind::ViewClause);
      emit(); // VIEW
      if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
        emit(); emit(); emit();
      }
      if (atIdent()) parseQualifiedName();
      if (atSym("(")) parseParenGroup(depth + 1);
      if (eatWord("AS") && (atWord("SELECT") || atWord("WITH"))) {
        parseQueryClauses(depth + 1, false);
      }
      stream_.finishNode();
    } else if (atWord("INDEX")) {
      stream_.startNode(SyntaxKind::IndexDef);
      emit(); // INDEX
      if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
        emit(); emit(); emit();
      }
      if (atIdent()) parseQualifiedName();
      if (eatWord("ON") && atIdent()) parseQualifiedName();
      if (atSym("(")) parseParenGroup(depth + 1);
      stream_.finishNode();
    } else if (atWord("PROCEDURE") || atWord("FUNCTION")) {
      stream_.startNode(SyntaxKind::RoutineHeader);
      emit();
      if (atIdent()) parseQualifiedName();
      if (atSym("(")) {
        stream_.startNode(SyntaxKind::ParameterList);
        emit();
        int pd = 1;
        while (!atEofToken() && pd > 0) {
          if (atSym("(")) ++pd;
          else if (atSym(")")) --pd;
          emit();
        }
        stream_.finishNode();
      }
      stream_.finishNode();
      parseProceduralTail(depth + 1);
    }
    stream_.finishNode();
  }

  void parseAlterClause(int depth) {
    (void)depth;
    stream_.startNode(SyntaxKind::AlterClause);
    emit(); // ALTER
    if (eatWord("TABLE")) {
      if (atWord("IF") && atWord("EXISTS", 1)) { emit(); emit(); }
      if (atIdent()) parseQualifiedName();
      while (!atEofToken() && !atSemi()) {
        const std::size_t before = pos_;
        stream_.startNode(SyntaxKind::AlterAction);
        int pd = 0;
        while (!atEofToken() && !atSemi()) {
          if (pd == 0 && atSym(",")) break;
          if (atSym("(")) ++pd;
          else if (atSym(")") && pd > 0) --pd;
          emit();
        }
        stream_.finishNode();
        if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
        if (pos_ == before) break;
      }
    }
    stream_.finishNode();
  }

  void parseDropClause() {
    stream_.startNode(SyntaxKind::DropClause);
    emit(); // DROP
    while (!atEofToken() && !atSemi()) {
      if (atIdent() && !atWord("IF") && !atWord("EXISTS") && !atWord("CASCADE") &&
          !atWord("RESTRICT") && !atWord("TABLE") && !atWord("VIEW") &&
          !atWord("MATERIALIZED") && !atWord("INDEX") && !atWord("SCHEMA") &&
          !atWord("DATABASE")) {
        parseQualifiedName();
      } else {
        emit();
      }
    }
    stream_.finishNode();
  }

  void parseProceduralTail(int depth) {
    if (depth > kMaxParseDepth) return;
    while (!atEofToken() && !atSemi()) {
      if (atWord("DECLARE")) {
        stream_.startNode(SyntaxKind::DeclareSection);
        emit();
        while (!atEofToken() && !atWord("BEGIN") && !atWord("END")) {
          if (atWord("CURSOR")) {
            stream_.startNode(SyntaxKind::CursorDecl);
            while (!atEofToken() && !atSemi()) emit();
            if (atSemi()) emit();
            stream_.finishNode();
          } else {
            emit();
          }
        }
        stream_.finishNode();
        continue;
      }
      if (atWord("BEGIN") && !beginsTransactionOnly()) {
        parseBeginEndBlock(depth + 1);
        continue;
      }
      emit();
    }
  }

  void parseBeginEndBlock(int depth) {
    if (depth > kMaxParseDepth) return;
    stream_.startNode(SyntaxKind::BeginEndBlock);
    emit(); // BEGIN
    bool closedBegin = false;
    while (!atEofToken()) {
      if (atWord("END") && !isEndSubBlock()) {
        emit(); // END
        if (atIdent() && !atSemi()) emit();
        closedBegin = true;
        break;
      }
      if (atWord("IF")) {
        stream_.startNode(SyntaxKind::IfStatement);
        emit();
        bool closedIf = false;
        while (!atEofToken()) {
          if (atWord("END") && atWord("IF", 1)) {
            emit(); emit();
            if (atSemi()) emit();
            closedIf = true;
            break;
          }
          emit();
        }
        if (!closedIf) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.missingToken("END IF", curRange());
          stream_.finishNode();
        }
        stream_.finishNode();
        continue;
      }
      if (atWord("LOOP") || atWord("WHILE") || atWord("FOR")) {
        stream_.startNode(SyntaxKind::LoopStatement);
        emit();
        bool closedLoop = false;
        while (!atEofToken()) {
          if (atWord("END") && atWord("LOOP", 1)) {
            emit(); emit();
            if (atSemi()) emit();
            closedLoop = true;
            break;
          }
          emit();
        }
        if (!closedLoop) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.missingToken("END LOOP", curRange());
          stream_.finishNode();
        }
        stream_.finishNode();
        continue;
      }
      if (atWord("EXCEPTION")) {
        stream_.startNode(SyntaxKind::ExceptionBlock);
        emit();
        while (!atEofToken() && !(atWord("END") && !isEndSubBlock())) emit();
        stream_.finishNode();
        continue;
      }
      if (atWord("BEGIN") && !beginsTransactionOnly()) {
        parseBeginEndBlock(depth + 1);
        continue;
      }
      emit();
    }
    if (!closedBegin) {
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.missingToken("END", curRange());
      stream_.finishNode();
    }
    stream_.finishNode();
  }

  void parseStatement(int depth, bool stopAtCloseParen = false) {
    if (atEofToken()) return;
    stream_.startNode(SyntaxKind::Statement);
    const std::size_t stmtStart = pos_;
    if (depth <= kMaxParseDepth) {
      if (atWord("WITH") || atWord("SELECT")) {
        parseQueryClauses(depth + 1, stopAtCloseParen);
      } else if (atSym("(") && (atWord("SELECT", 1) || atWord("WITH", 1))) {
        parseParenGroup(depth + 1);
      } else if (atWord("INSERT")) {
        parseInsertClause(depth + 1);
      } else if (atWord("UPDATE")) {
        parseUpdateClause(depth + 1);
      } else if (atWord("DELETE")) {
        parseDeleteClause(depth + 1);
      } else if (atWord("CREATE")) {
        parseCreateClause(depth + 1);
      } else if (atWord("ALTER")) {
        parseAlterClause(depth + 1);
      } else if (atWord("DROP")) {
        parseDropClause();
      } else if (atWord("DECLARE") || (atWord("BEGIN") && !beginsTransactionOnly())) {
        parseProceduralTail(depth + 1);
      }
    }

    // Lossless tail drain: guarantee every token before ';' or EOF (or ')') is emitted.
    int beginEndDepth = 0;
    int caseDepth = 0;
    int parenDepth = 0;
    bool endedWithSemi = false;
    while (!atEofToken()) {
      if (stopAtCloseParen && atSym(")") && parenDepth == 0) break;
      if (atSemi() && beginEndDepth == 0) {
        emit();
        endedWithSemi = true;
        break;
      }
      if (atWord("CASE")) ++caseDepth;
      else if (atWord("BEGIN") && !beginsTransactionOnly()) ++beginEndDepth;
      else if (atWord("END") && !isEndSubBlock()) {
        if (caseDepth > 0) --caseDepth;
        else if (beginEndDepth > 0) --beginEndDepth;
      }
      if (atSym("(")) {
        ++parenDepth;
        emit();
        continue;
      }
      if (atSym(")")) {
        if (parenDepth > 0) {
          --parenDepth;
          emit();
          continue;
        }
        if (!stopAtCloseParen) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Unexpected ')'", curRange());
          emit();
          stream_.finishNode();
          continue;
        }
      }
      if (atSym("{") || atSym("}")) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Unexpected brace token", curRange());
        emit();
        stream_.finishNode();
        continue;
      }
      emit();
    }
    const bool cleanBoundary = (beginEndDepth == 0 && caseDepth == 0);
    if (pos_ > stmtStart) {
      stream_.finishNodeWithMeta(cleanBoundary, endedWithSemi);
    } else {
      stream_.finishNode();
    }
  }
};

} // namespace

CstParseResult parseSqlCstDirect(Dialect dialect,
                                 std::string_view source,
                                 const LanguageOptions &options,
                                 GreenNodeCache *cache) {
  std::vector<std::shared_ptr<const GreenToken>> tokens;
  std::vector<TokenMeta> meta;
  std::vector<Diagnostic> lexDiags;
  buildLosslessTokens(dialect, source, options, cache, tokens, meta, lexDiags);

  DirectCstParser parser(tokens, meta, lexDiags);
  const CstEventStream &stream = parser.parseScript();
  CstParseResult res = buildGreenTreeFromEvents(source, tokens, stream, cache);
  for (auto &d : lexDiags) {
    res.diagnostics.push_back(std::move(d));
  }
  return res;
}

} // namespace quesail::sql::cst
