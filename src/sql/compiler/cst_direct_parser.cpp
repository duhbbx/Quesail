// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_direct_parser_internal.hpp"
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::cst {
namespace {
using namespace direct_detail;
using compiler::Compilation;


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
  pendingTrivia.reserve(4);
  outTokens.reserve(lexComp.tokens.size() + 1);
  outMeta.reserve(lexComp.tokens.size() + 1);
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


} // namespace

namespace direct_detail {

bool isClauseBoundary(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "WINDOW") ||
         eqUpper(w, "QUALIFY") ||
         eqUpper(w, "ORDER") || eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") ||
         eqUpper(w, "FETCH") || eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") ||
         eqUpper(w, "EXCEPT") || eqUpper(w, "RETURNING") || eqUpper(w, "INTO") ||
         eqUpper(w, "FOR") || eqUpper(w, "VALUES") || eqUpper(w, "SET");
}

bool isJoinStarter(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "OUTER") || eqUpper(w, "NATURAL") || eqUpper(w, "APPLY");
}

bool isExprStopWord(std::string_view w) noexcept {
  return isClauseBoundary(w) || isJoinStarter(w) || eqUpper(w, "AS") ||
         eqUpper(w, "ON") || eqUpper(w, "USING") || eqUpper(w, "WHEN") ||
         eqUpper(w, "THEN") || eqUpper(w, "ELSE") || eqUpper(w, "END") ||
         eqUpper(w, "ASC") || eqUpper(w, "DESC") || eqUpper(w, "NULLS") ||
         eqUpper(w, "FIRST") || eqUpper(w, "LAST") || eqUpper(w, "ONLY") ||
         eqUpper(w, "ROWS") || eqUpper(w, "ROW") || eqUpper(w, "OVER") ||
         eqUpper(w, "PARTITION") || eqUpper(w, "RANGE") || eqUpper(w, "GROUPS") ||
         eqUpper(w, "CASCADE") || eqUpper(w, "RESTRICT") ||
         eqUpper(w, "AND") || eqUpper(w, "OR") || eqUpper(w, "IS") ||
         eqUpper(w, "LIKE") || eqUpper(w, "ILIKE") || eqUpper(w, "GLOB") ||
         eqUpper(w, "SIMILAR") || eqUpper(w, "ESCAPE") ||
         eqUpper(w, "IN") || eqUpper(w, "BETWEEN");
}


void DirectCstParser::parseQualifiedName() {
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
void DirectCstParser::parseParenGroup(int depth) {
  if (!atSym("(") || depth > kMaxParseDepth) return;
  const bool isSubq = atWord("SELECT", 1) || atWord("WITH", 1);
  stream_.startNode(isSubq ? SyntaxKind::SubqueryExpression : SyntaxKind::ParenthesizedGroup);
  emit(); // '('
  if (isSubq) {
    parseStatement(depth + 1, /*stopAtCloseParen=*/true);
  } else {
    bool needComma = false;
    bool afterComma = false;
    while (!atEofToken() && !atSym(")")) {
      if (atSemi()) break;
      if (atSym(",")) {
        if (!needComma) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Expected expression before ','", curRange());
          emit();
          stream_.finishNode();
        } else {
          emit();
        }
        needComma = false;
        afterComma = true;
        continue;
      }
      const std::size_t before = pos_;
      if (!parseExpression(0, depth + 1)) {
        if (pos_ == before) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Unexpected token in parenthesized expression", curRange());
          emit();
          stream_.finishNode();
        }
      } else {
        // Allow optional index/conflict-target sort modifiers: (col DESC NULLS LAST)
        eatWord("ASC") || eatWord("DESC");
        if (eatWord("NULLS")) eatWord("FIRST") || eatWord("LAST");
      }
      needComma = true;
      afterComma = false;
    }
    if (afterComma) {
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.error("Trailing comma", curRange());
      stream_.finishNode();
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

void DirectCstParser::parseCastTypeSpec(int depth) {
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

void DirectCstParser::parseTypeTokens(int depth) {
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

void DirectCstParser::parseFrameBound(int depth) {
  if (eatWord("UNBOUNDED")) {
    eatWord("PRECEDING") || eatWord("FOLLOWING");
  } else if (eatWord("CURRENT")) {
    eatWord("ROW");
  } else if (parseExpression(0, depth + 1)) {
    eatWord("PRECEDING") || eatWord("FOLLOWING");
  }
}

void DirectCstParser::parseWindowSpecBody(int depth) {
  if (!atSym("(") || depth > kMaxParseDepth) return;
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
    } else if (atIdent() && !isExprStopWord(tokText())) {
      parseQualifiedName();
    } else if (pos_ == before) {
      emit();
    }
  }
  if (atSym(")")) emit();
  else stream_.missingToken(")", curRange());
}

void DirectCstParser::parseOverClause(int depth) {
  if (!atWord("OVER") || depth > kMaxParseDepth) return;
  stream_.startNode(SyntaxKind::OverClause);
  emit(); // OVER
  if (atSym("(")) {
    parseWindowSpecBody(depth);
  } else if (atIdent()) {
    parseQualifiedName();
  } else {
    stream_.missingToken("(", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseFunctionArgs(int depth) {
  if (!atSym("(") || depth > kMaxParseDepth) return;
  stream_.startNode(SyntaxKind::ArgumentList);
  emit(); // '('
  if (!atSym(")")) {
    const bool hadAll = atWord("ALL");
    const bool hadDistinct = atWord("DISTINCT");
    const bool hasQuantifier = (hadAll || hadDistinct) &&
        !atSym(",", 1) && !atSym("=", 1) && !atSym("*", 1) && !atSym("/", 1);
    if (hadAll && atSym("*", 1)) {
      emit(); // ALL
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.error("ALL cannot quantify '*'", curRange());
      emit();
      stream_.finishNode();
    } else if ((hadAll || hadDistinct) && atSym(",", 1)) {
      emit(); // ALL / DISTINCT
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.error("Expected argument expression before ','", curRange());
      emit();
      stream_.finishNode();
    } else if ((hadAll && atWord("DISTINCT", 1)) || (hadDistinct && atWord("ALL", 1))) {
      emit();
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.error("Conflicting ALL and DISTINCT quantifiers", curRange());
      emit();
      stream_.finishNode();
    } else if (hasQuantifier) {
      emit();
    }
    while (!atEofToken() && !atSym(")") && !atSemi()) {
      if (atSym(",")) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Expected argument expression before ','", curRange());
        emit();
        stream_.finishNode();
        continue;
      }
      const std::size_t before = pos_;
      if (atSym("*") && (atSym(")", 1) || atSym(",", 1))) {
        emit();
      } else {
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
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
      if (pos_ == before) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Unexpected token in argument list", curRange());
        emit();
        stream_.finishNode();
      } else {
        break;
      }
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

void DirectCstParser::parseCaseExpression(int depth) {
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
bool DirectCstParser::parsePrimary(int depth) {
  if (atEofToken() || atSemi() || atSym(")") || atSym(",") || depth > kMaxParseDepth) {
    return false;
  }
  if (atWord("CASE")) {
    parseCaseExpression(depth + 1);
    return true;
  }
  if (atWord("INTERVAL")) {
    stream_.startNode(SyntaxKind::UnaryExpression);
    emit(); // INTERVAL
    if (atSym("-") || atSym("+")) emit();
    if (tokKind() == TokenKind::String || tokKind() == TokenKind::Number) {
      emit();
    } else {
      parsePrimary(depth + 1);
    }
    if (tokKind() == TokenKind::Word) {
      const std::string_view u = tokText();
      if (eqUpper(u, "YEAR") || eqUpper(u, "YEARS") || eqUpper(u, "MONTH") ||
          eqUpper(u, "MONTHS") || eqUpper(u, "DAY") || eqUpper(u, "DAYS") ||
          eqUpper(u, "HOUR") || eqUpper(u, "HOURS") || eqUpper(u, "MINUTE") ||
          eqUpper(u, "MINUTES") || eqUpper(u, "SECOND") || eqUpper(u, "SECONDS") ||
          eqUpper(u, "QUARTER") || eqUpper(u, "WEEK") || eqUpper(u, "MICROSECOND") ||
          eqUpper(u, "YEAR_MONTH") || eqUpper(u, "DAY_HOUR") || eqUpper(u, "DAY_MINUTE") ||
          eqUpper(u, "DAY_SECOND") || eqUpper(u, "HOUR_MINUTE") || eqUpper(u, "HOUR_SECOND") ||
          eqUpper(u, "MINUTE_SECOND") || eqUpper(u, "DAY_MICROSECOND") ||
          eqUpper(u, "HOUR_MICROSECOND") || eqUpper(u, "MINUTE_MICROSECOND") ||
          eqUpper(u, "SECOND_MICROSECOND")) {
        emit();
        if (eatWord("TO") && tokKind() == TokenKind::Word) {
          emit();
        }
      }
    }
    stream_.finishNode();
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
    const std::size_t before = pos_;
    parseParenGroup(depth + 1);
    return pos_ > before;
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
    if (atWord("EXTRACT") && atSym("(", 1)) {
      stream_.startNode(SyntaxKind::FunctionCall);
      emit(); // EXTRACT
      stream_.startNode(SyntaxKind::ArgumentList);
      emit(); // '('
      if (tokKind() == TokenKind::Word || tokKind() == TokenKind::String) emit();
      if (eatWord("FROM")) {
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
      }
      if (atSym(")")) emit();
      else {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken(")", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      stream_.finishNode();
      return true;
    }
    if (atWord("POSITION") && atSym("(", 1)) {
      stream_.startNode(SyntaxKind::FunctionCall);
      emit(); // POSITION
      stream_.startNode(SyntaxKind::ArgumentList);
      emit(); // '('
      parseExpression(31, depth + 1); // higher than IN (30) so IN stays separator
      if (eatWord("IN")) {
        if (!parseExpression(0, depth + 1)) stream_.missingToken("expression", curRange());
      }
      if (atSym(")")) emit();
      else {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken(")", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      stream_.finishNode();
      return true;
    }
    if (atWord("OVERLAY") && atSym("(", 1)) {
      stream_.startNode(SyntaxKind::FunctionCall);
      emit(); // OVERLAY
      stream_.startNode(SyntaxKind::ArgumentList);
      emit(); // '('
      parseExpression(0, depth + 1);
      if (eatWord("PLACING")) parseExpression(0, depth + 1);
      if (eatWord("FROM")) parseExpression(0, depth + 1);
      if (eatWord("FOR")) parseExpression(0, depth + 1);
      if (atSym(")")) emit();
      else {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken(")", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      stream_.finishNode();
      return true;
    }
    if ((atWord("SUBSTRING") || atWord("TRIM")) && atSym("(", 1)) {
      const bool isTrim = atWord("TRIM");
      stream_.startNode(SyntaxKind::FunctionCall);
      emit(); // SUBSTRING / TRIM
      stream_.startNode(SyntaxKind::ArgumentList);
      emit(); // '('
      if (isTrim) {
        eatWord("LEADING") || eatWord("TRAILING") || eatWord("BOTH");
      }
      if (!atWord("FROM") && !atSym(")")) {
        parseExpression(0, depth + 1);
      }
      if (eatWord("FROM")) {
        parseExpression(0, depth + 1);
        if (!isTrim && eatWord("FOR")) {
          parseExpression(0, depth + 1);
        }
      } else if (!isTrim && eatWord("FOR")) {
        parseExpression(0, depth + 1);
        if (eatWord("FROM")) parseExpression(0, depth + 1);
      } else {
        while (eatSym(",")) {
          if (atSym(")")) break;
          parseExpression(0, depth + 1);
        }
      }
      if (atSym(")")) emit();
      else {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken(")", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      stream_.finishNode();
      return true;
    }
    parseQualifiedName();
    if (atSym("(")) {
      stream_.startNodeAt(cp, SyntaxKind::FunctionCall);
      parseFunctionArgs(depth + 1);
      if (atWord("WITHIN") && atWord("GROUP", 1) && atSym("(", 2)) {
        emit(); // WITHIN
        emit(); // GROUP
        emit(); // '('
        if (atWord("ORDER") && atWord("BY", 1)) {
          emit(); // ORDER
          emit(); // BY
          while (!atEofToken() && !atSym(")") && !atSemi()) {
            if (!parseExpression(0, depth + 1)) break;
            eatWord("ASC") || eatWord("DESC");
            if (eatWord("NULLS")) eatWord("FIRST") || eatWord("LAST");
            if (!eatSym(",")) break;
          }
        }
        if (atSym(")")) emit();
        else stream_.missingToken(")", curRange());
      }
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

int DirectCstParser::infixBindingPower() const noexcept {
  if (atEofToken() || atSemi() || atSym(")") || atSym(",")) return -1;
  if (atSym("::")) return 70;
  if (atWord("COLLATE")) return 68;
  if (atWord("AT") && ((atWord("TIME", 1) && atWord("ZONE", 2)) || atWord("LOCAL", 1))) return 65;
  if (atSym("*") || atSym("/") || atSym("%")) return 50;
  if (atSym("+") || atSym("-") || atSym("||")) return 40;
  if (atSym("=") || atSym("<>") || atSym("!=") || atSym("<") || atSym("<=") ||
      atSym(">") || atSym(">=")) {
    return 30;
  }
  if (atWord("IS") || atWord("LIKE") || atWord("ILIKE") || atWord("GLOB") ||
      (atWord("SIMILAR") && atWord("TO", 1)) || atWord("IN") ||
      atWord("BETWEEN")) {
    return 30;
  }
  if (atWord("NOT") &&
      (atWord("LIKE", 1) || atWord("ILIKE", 1) || atWord("GLOB", 1) ||
       (atWord("SIMILAR", 1) && atWord("TO", 2)) ||
       atWord("IN", 1) || atWord("BETWEEN", 1))) {
    return 30;
  }
  if (atWord("AND")) return 20;
  if (atWord("OR")) return 10;
  return -1;
}

bool DirectCstParser::parseExpression(int minBp, int depth) {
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

    if (atWord("COLLATE")) {
      emit(); // COLLATE
      if (atIdent()) parseQualifiedName();
      else if (tokKind() == TokenKind::String) emit();
      else stream_.missingToken("collation", curRange());
      stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
      stream_.finishNode();
      continue;
    }

    if (atWord("AT") && atWord("LOCAL", 1)) {
      emit(); // AT
      emit(); // LOCAL
      stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
      stream_.finishNode();
      continue;
    }

    if (atWord("AT") && atWord("TIME", 1) && atWord("ZONE", 2)) {
      emit(); // AT
      emit(); // TIME
      emit(); // ZONE
      if (!parseExpression(66, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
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

    const bool isLikeNot = atWord("NOT") &&
        (atWord("LIKE", 1) || atWord("ILIKE", 1) || atWord("GLOB", 1) ||
         (atWord("SIMILAR", 1) && atWord("TO", 2)));
    const bool isLikeOp = isLikeNot || atWord("LIKE") || atWord("ILIKE") || atWord("GLOB") ||
        (atWord("SIMILAR") && atWord("TO", 1));
    if (isLikeNot) {
      emit(); // NOT
    }
    const bool isSimilar = atWord("SIMILAR") && atWord("TO", 1);
    emit(); // operator token
    if (isSimilar) emit(); // TO
    if (!parseExpression(bp + 1, depth + 1)) {
      stream_.missingToken("expression", curRange());
    }
    if (isLikeOp && eatWord("ESCAPE")) {
      if (!parseExpression(bp + 1, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
    }
    stream_.startNodeAt(cp, SyntaxKind::BinaryExpression);
    stream_.finishNode();
  }
  return true;
}


} // namespace direct_detail

CstParseResult parseSqlCstDirect(Dialect dialect,
                                 std::string_view source,
                                 const LanguageOptions &options,
                                 GreenNodeCache *cache) {
  std::vector<std::shared_ptr<const GreenToken>> tokens;
  std::vector<direct_detail::TokenMeta> meta;
  std::vector<Diagnostic> lexDiags;
  buildLosslessTokens(dialect, source, options, cache, tokens, meta, lexDiags);

  direct_detail::DirectCstParser parser(tokens, meta, lexDiags);
  const CstEventStream &stream = parser.parseScript();
  CstParseResult res = buildGreenTreeFromEvents(source, tokens, stream, cache);
  for (auto &d : lexDiags) {
    res.diagnostics.push_back(std::move(d));
  }
  return res;
}

} // namespace quesail::sql::cst
