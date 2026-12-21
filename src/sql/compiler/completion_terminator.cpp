// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "completion_internal.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace quesail::sql::compiler::completion_detail {
namespace {

namespace lb = quesail::sql::compiler::lexer_bridge;

bool isIdentChar(char ch) {
  return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '$';
}

bool startsWithCaseInsensitive(std::string_view text, std::string_view pref) {
  if (pref.size() > text.size()) return false;
  for (std::size_t i = 0; i < pref.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(text[i])) !=
        std::tolower(static_cast<unsigned char>(pref[i])))
      return false;
  }
  return true;
}

bool equalsCaseInsensitive(std::string_view a, std::string_view b) {
  return a.size() == b.size() && startsWithCaseInsensitive(a, b);
}

bool startsWithTerminatorPrefix(std::string_view terminator, std::string_view pref) {
  bool hasAlpha = false;
  for (unsigned char ch : terminator) {
    if (std::isalpha(ch)) { hasAlpha = true; break; }
  }
  if (hasAlpha) return startsWithCaseInsensitive(terminator, pref);
  return terminator.size() >= pref.size() && terminator.compare(0, pref.size(), pref) == 0;
}

bool isAsciiSpace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

std::string_view trimAscii(std::string_view sv) {
  while (!sv.empty() && isAsciiSpace(sv.front())) sv.remove_prefix(1);
  while (!sv.empty() && isAsciiSpace(sv.back())) sv.remove_suffix(1);
  return sv;
}

std::size_t skipWhitespaceAndComments(std::string_view text, std::size_t pos) {
  const std::size_t n = text.size();
  while (pos < n) {
    if (isAsciiSpace(text[pos])) { ++pos; continue; }
    if (pos + 1 < n && text[pos] == '-' && text[pos + 1] == '-') {
      pos += 2;
      while (pos < n && text[pos] != '\n') ++pos;
      continue;
    }
    if (pos + 1 < n && text[pos] == '/' && text[pos + 1] == '*') {
      pos += 2;
      int depth = 1;
      while (pos < n && depth > 0) {
        if (pos + 1 < n && text[pos] == '/' && text[pos + 1] == '*') { ++depth; pos += 2; }
        else if (pos + 1 < n && text[pos] == '*' && text[pos + 1] == '/') { --depth; pos += 2; }
        else ++pos;
      }
      continue;
    }
    break;
  }
  return pos;
}

bool isSym(const Token &t, std::string_view s) {
  return t.kind == TokenKind::Symbol && t.value == s;
}

bool isWordUpper(const Token &t, std::string_view word) {
  return t.kind == TokenKind::Word && fold(t.value) == word;
}

bool isMySqlDelimiterStart(std::string_view text, std::size_t pos) {
  return pos == 0 || text[pos - 1] == '\n' || text[pos - 1] == '\r';
}

std::string resolveTopLevelDelimiter(Dialect dialect, std::string_view text,
                                     std::size_t limit) {
  std::string delimiter = ";";
  if (limit == 0) return delimiter;
  const std::size_t end = std::min(limit, text.size());
  if (mysql(dialect)) {
    std::size_t pos = 0;
    while (pos < end) {
      std::size_t lineEnd = text.find('\n', pos);
      if (lineEnd == std::string_view::npos || lineEnd > end) lineEnd = end;
      std::string_view line = text.substr(pos, lineEnd - pos);
      if (isMySqlDelimiterStart(text, pos)) {
        const auto dir = lb::scanMySqlDelimiterDirective(line, delimiter);
        if (dir.matched && dir.valid && !dir.value.empty())
          delimiter.assign(dir.value);
      }
      pos = lineEnd < end ? lineEnd + 1 : end;
    }
  } else if (dialectMatches(dialect, DialectCompletionTag::Firebird)) {
    std::size_t pos = 0;
    while (pos < end) {
      if (text[pos] == '\'' || text[pos] == '"') {
        const char q = text[pos++];
        while (pos < end) {
          if (text[pos] == q) {
            ++pos;
            if (pos < end && text[pos] == q) { ++pos; continue; }
            break;
          }
          ++pos;
        }
        continue;
      }
      if (pos + 1 < end && text[pos] == '-' && text[pos + 1] == '-') {
        while (pos < end && text[pos] != '\n') ++pos;
        continue;
      }
      if (pos + 1 < end && text[pos] == '/' && text[pos + 1] == '*') {
        pos += 2;
        while (pos + 1 < end && !(text[pos] == '*' && text[pos + 1] == '/')) ++pos;
        if (pos + 1 < end) pos += 2;
        continue;
      }
      if (pos + 3 <= end && startsWithCaseInsensitive(text.substr(pos, 3), "SET") &&
          (pos == 0 || !std::isalnum(static_cast<unsigned char>(text[pos - 1])))) {
        std::size_t afterSet = pos + 3;
        if (afterSet < end && isAsciiSpace(text[afterSet])) {
          while (afterSet < end && isAsciiSpace(text[afterSet])) ++afterSet;
          if (afterSet + 4 <= end &&
              startsWithCaseInsensitive(text.substr(afterSet, 4), "TERM") &&
              (afterSet + 4 == end ||
               !std::isalnum(static_cast<unsigned char>(text[afterSet + 4])))) {
            const auto dir = lb::scanFirebirdSetTerm(text.substr(0, end), afterSet + 4, delimiter);
            if (dir.status == lb::FirebirdTermStatus::Ok && !dir.next.empty()) {
              delimiter.assign(dir.next);
              pos = dir.end;
              continue;
            }
          }
        }
      }
      ++pos;
    }
  }
  return delimiter;
}

std::size_t findLastRoutineSlice(Dialect dialect, std::string_view orig,
                                 std::size_t endPos, std::string_view topLevelDelimiter) {
  const std::size_t end = std::min(endPos, orig.size());
  std::size_t start = 0;
  if (mysql(dialect)) {
    std::string delim = ";";
    std::size_t pos = 0;
    while (pos < end) {
      if (isMySqlDelimiterStart(orig, pos)) {
        std::size_t lineEnd = orig.find('\n', pos);
        if (lineEnd == std::string_view::npos || lineEnd > end) lineEnd = end;
        std::string_view line = orig.substr(pos, lineEnd - pos);
        const auto dir = lb::scanMySqlDelimiterDirective(line, delim);
        if (dir.matched && dir.valid && !dir.value.empty()) {
          delim.assign(dir.value);
          start = lineEnd < end ? lineEnd + 1 : end;
          pos = start;
          continue;
        }
      }
      if (orig[pos] == '\'' || orig[pos] == '"' || orig[pos] == '`') {
        const char q = orig[pos++];
        while (pos < end) {
          if (orig[pos] == '\\' && q != '`' && pos + 1 < end) { pos += 2; continue; }
          if (orig[pos] == q) {
            ++pos;
            if (pos < end && orig[pos] == q) { ++pos; continue; }
            break;
          }
          ++pos;
        }
        continue;
      }
      if (pos + 1 < end && orig[pos] == '-' && orig[pos + 1] == '-') {
        while (pos < end && orig[pos] != '\n') ++pos;
        continue;
      }
      if (pos + 1 < end && orig[pos] == '/' && orig[pos + 1] == '*') {
        pos += 2;
        while (pos + 1 < end && !(orig[pos] == '*' && orig[pos + 1] == '/')) ++pos;
        if (pos + 1 < end) pos += 2;
        continue;
      }
      if (topLevelDelimiter != ";" && !delim.empty() && delim != ";" &&
          pos + delim.size() <= end && orig.compare(pos, delim.size(), delim) == 0) {
        pos += delim.size();
        start = pos;
        continue;
      }
      ++pos;
    }
  } else if (dialectMatches(dialect, DialectCompletionTag::Firebird)) {
    std::string delim = ";";
    std::size_t pos = 0;
    while (pos < end) {
      if (orig[pos] == '\'' || orig[pos] == '"') {
        const char q = orig[pos++];
        while (pos < end) {
          if (orig[pos] == q) {
            ++pos;
            if (pos < end && orig[pos] == q) { ++pos; continue; }
            break;
          }
          ++pos;
        }
        continue;
      }
      if (pos + 1 < end && orig[pos] == '-' && orig[pos + 1] == '-') {
        while (pos < end && orig[pos] != '\n') ++pos;
        continue;
      }
      if (pos + 1 < end && orig[pos] == '/' && orig[pos + 1] == '*') {
        pos += 2;
        while (pos + 1 < end && !(orig[pos] == '*' && orig[pos + 1] == '/')) ++pos;
        if (pos + 1 < end) pos += 2;
        continue;
      }
      if (pos + 3 <= end && startsWithCaseInsensitive(orig.substr(pos, 3), "SET") &&
          (pos == 0 || !std::isalnum(static_cast<unsigned char>(orig[pos - 1])))) {
        std::size_t afterSet = pos + 3;
        if (afterSet < end && isAsciiSpace(orig[afterSet])) {
          while (afterSet < end && isAsciiSpace(orig[afterSet])) ++afterSet;
          if (afterSet + 4 <= end &&
              startsWithCaseInsensitive(orig.substr(afterSet, 4), "TERM") &&
              (afterSet + 4 == end ||
               !std::isalnum(static_cast<unsigned char>(orig[afterSet + 4])))) {
            const auto dir = lb::scanFirebirdSetTerm(orig.substr(0, end), afterSet + 4, delim);
            if (dir.status == lb::FirebirdTermStatus::Ok && !dir.next.empty()) {
              delim.assign(dir.next);
              start = dir.end;
              pos = dir.end;
              continue;
            }
          }
        }
      }
      if (delim != ";" && !delim.empty() &&
          pos + delim.size() <= end && orig.compare(pos, delim.size(), delim) == 0) {
        pos += delim.size();
        start = pos;
        continue;
      }
      ++pos;
    }
  } else if (dialectMatches(dialect, DialectCompletionTag::Oracle)) {
    std::size_t pos = 0;
    while (pos < end) {
      std::size_t lineEnd = orig.find('\n', pos);
      if (lineEnd == std::string_view::npos || lineEnd > end) lineEnd = end;
      std::string_view line = trimAscii(orig.substr(pos, lineEnd - pos));
      if (line == "/") start = lineEnd < end ? lineEnd + 1 : end;
      pos = lineEnd < end ? lineEnd + 1 : end;
    }
  }
  return skipWhitespaceAndComments(orig.substr(0, end), start);
}

bool isTrailingNonTerminableToken(const Token &t) {
  if (t.kind != TokenKind::Symbol) return false;
  const std::string_view s = t.value;
  return s == "," || s == "(" || s == "[" || s == "." || s == "=" || s == "<>" ||
         s == "!=" || s == "<" || s == ">" || s == "<=" || s == ">=" || s == "+" ||
         s == "-" || s == "*" || s == "/" || s == "%" || s == "||" || s == "::" ||
         s == ":=" || s == "->" || s == "->>" || s == "@" || s == ":" || s == "?";
}

bool hasBalancedDelimiters(const std::vector<Token> &toks, std::size_t count) {
  int parens = 0, brackets = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const auto &t = toks[i];
    if (t.kind != TokenKind::Symbol) continue;
    if (t.value == "(") ++parens;
    else if (t.value == ")") { if (--parens < 0) return false; }
    else if (t.value == "[") ++brackets;
    else if (t.value == "]") { if (--brackets < 0) return false; }
  }
  return parens == 0 && brackets == 0;
}

std::vector<std::string_view> leadingWords(std::string_view text, std::size_t limit) {
  std::vector<std::string_view> words;
  std::size_t pos = 0;
  while (words.size() < limit) {
    pos = skipWhitespaceAndComments(text, pos);
    if (pos >= text.size() || !std::isalpha(static_cast<unsigned char>(text[pos]))) break;
    const std::size_t begin = pos;
    while (pos < text.size() && isIdentChar(text[pos])) ++pos;
    words.push_back(text.substr(begin, pos - begin));
  }
  return words;
}

bool isRawOraclePlSqlBlockPrefix(std::string_view text) {
  const auto words = leadingWords(text, 6);
  if (words.empty()) return false;
  if (equalsCaseInsensitive(words[0], "DECLARE") || equalsCaseInsensitive(words[0], "BEGIN"))
    return true;
  if (!equalsCaseInsensitive(words[0], "CREATE")) return false;
  std::size_t i = 1;
  if (i + 1 < words.size() && equalsCaseInsensitive(words[i], "OR") &&
      equalsCaseInsensitive(words[i + 1], "REPLACE"))
    i += 2;
  while (i < words.size() && (equalsCaseInsensitive(words[i], "EDITIONABLE") ||
                              equalsCaseInsensitive(words[i], "NONEDITIONABLE") ||
                              equalsCaseInsensitive(words[i], "FORCE")))
    ++i;
  if (i >= words.size()) return false;
  return equalsCaseInsensitive(words[i], "PROCEDURE") ||
         equalsCaseInsensitive(words[i], "FUNCTION") ||
         equalsCaseInsensitive(words[i], "TRIGGER") ||
         equalsCaseInsensitive(words[i], "PACKAGE") ||
         equalsCaseInsensitive(words[i], "TYPE");
}

bool endsWithRawWordEnd(std::string_view text) {
  text = trimAscii(text);
  if (text.size() < 3) return false;
  const std::size_t pos = text.size() - 3;
  if (!equalsCaseInsensitive(text.substr(pos, 3), "END")) return false;
  return pos == 0 || !isIdentChar(text[pos - 1]);
}

bool endsWithRawPlSqlEndSemicolon(std::string_view text) {
  text = trimAscii(text);
  if (text.empty() || text.back() != ';') return false;
  text.remove_suffix(1);
  text = trimAscii(text);
  if (text.empty()) return false;
  if (endsWithRawWordEnd(text)) return true;
  // Support `END <ident>;`
  std::size_t endIdent = text.size();
  std::size_t startIdent = endIdent;
  if (text[endIdent - 1] == '"') {
    if (endIdent < 2) return false;
    startIdent = text.rfind('"', endIdent - 2);
    if (startIdent == std::string_view::npos) return false;
  } else {
    while (startIdent > 0 && isIdentChar(text[startIdent - 1])) --startIdent;
    if (startIdent == endIdent) return false;
  }
  return endsWithRawWordEnd(text.substr(0, startIdent));
}

bool hasErrorDiagnostics(const Compilation &c) {
  for (const auto &d : c.diagnostics) {
    if (d.severity == DiagnosticSeverity::Error) return true;
  }
  return false;
}

bool isCompleteRoutine(Dialect dialect, const std::string &sql, const LanguageOptions &lang) {
  if (compileRoutine(dialect, sql, lang).ok()) return true;
  return compileRoutine(dialect, sql + ";", lang).ok();
}

bool isBlockClosingTailWord(const Token &t) {
  return isWordUpper(t, "IF") || isWordUpper(t, "LOOP") || isWordUpper(t, "WHILE") ||
         isWordUpper(t, "REPEAT") || isWordUpper(t, "FOR") || isWordUpper(t, "CASE") ||
         isWordUpper(t, "TRY") || isWordUpper(t, "CATCH");
}

bool isNonBlockBeginFollower(const Token &t) {
  return isWordUpper(t, "TRANSACTION") || isWordUpper(t, "WORK") ||
         isWordUpper(t, "TRAN") || isWordUpper(t, "DISTRIBUTED") ||
         isSym(t, ";");
}

bool isInnerStatementBoundary(const Token &t) {
  return isSym(t, ";") || isWordUpper(t, "BEGIN") || isWordUpper(t, "THEN") ||
         isWordUpper(t, "ELSE") || isWordUpper(t, "LOOP") || isWordUpper(t, "DO");
}

bool isTerminatedAhead(std::string_view orig, std::size_t afterPos,
                       std::string_view activeTerminator) {
  const std::size_t lookaheadPos = skipWhitespaceAndComments(orig, afterPos);
  if (lookaheadPos >= orig.size()) return false;
  std::string_view tail = orig.substr(lookaheadPos);
  if (tail.size() >= activeTerminator.size() &&
      tail.compare(0, activeTerminator.size(), activeTerminator) == 0)
    return true;
  return activeTerminator == ";" && tail[0] == ';';
}

bool matchesPrefixOrEmpty(std::string_view activeTerminator,
                          std::string_view effectivePrefix,
                          const SourceRange &effectiveReplacement) {
  if (!effectivePrefix.empty())
    return startsWithTerminatorPrefix(activeTerminator, effectivePrefix);
  return effectiveReplacement.begin == effectiveReplacement.end;
}

} // namespace

void Completer::suggestStatementTerminator() {
  if (result.suppressed || !result.diagnostics.empty()) return;
  if (options.columnListOnly || quotedPrefix || parameterPrefix || followingDot ||
      !qualifier.empty())
    return;
  if (!caseFrames.empty()) return;
  if (options.language.shouldStop && options.language.shouldStop()) return;
  if (result.replacement.end > originalSource.size()) return;

  const std::string_view orig(originalSource);
  SourceRange effectiveReplacement = result.replacement;
  std::string effectivePrefix = prefix;
  const std::size_t scanLimit = std::min(cursor, orig.size());
  const std::string topLevelDelimiter = resolveTopLevelDelimiter(dialect, orig, scanLimit);

  // Recover partial non-';' symbol delimiter prefixes (e.g. `END $|` under `DELIMITER $$`).
  // Check before bailing on `before.empty()` because stripScriptPrefix may mask completed routines.
  if (!topLevelDelimiter.empty() && topLevelDelimiter != ";" &&
      effectivePrefix.empty() && effectiveReplacement.begin == effectiveReplacement.end &&
      cursor > 0 && cursor <= orig.size()) {
    const std::size_t maxLen = std::min(topLevelDelimiter.size() - 1, cursor);
    std::size_t matchLen = 0;
    for (std::size_t len = maxLen; len >= 1; --len) {
      const std::size_t pos = cursor - len;
      if (orig.compare(pos, len, topLevelDelimiter, 0, len) == 0 &&
          (pos == 0 || isAsciiSpace(orig[pos - 1]) || orig[pos - 1] != topLevelDelimiter[0])) {
        matchLen = len;
        break;
      }
    }
    if (matchLen > 0) {
      effectiveReplacement = {cursor - matchLen, cursor};
      effectivePrefix = std::string(orig.substr(cursor - matchLen, matchLen));
    }
  }

  const std::size_t stmtEndGlobal = effectiveReplacement.begin;
  const std::size_t rawSliceStart = findLastRoutineSlice(dialect, orig, stmtEndGlobal, topLevelDelimiter);
  LanguageOptions probeLang = options.language;

  if (rawSliceStart < stmtEndGlobal && !routineSite.closingKeyword) {
    const std::string_view rawSlice = trimAscii(orig.substr(rawSliceStart, stmtEndGlobal - rawSliceStart));
    // (a) Oracle / Dameng PL/SQL block ending with `END;` / `END <ident>;` needing `/`
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) &&
        isRawOraclePlSqlBlockPrefix(rawSlice) &&
        endsWithRawPlSqlEndSemicolon(rawSlice)) {
      const std::string activeTerminator = "/";
      if (!matchesPrefixOrEmpty(activeTerminator, effectivePrefix, effectiveReplacement)) return;
      if (isTerminatedAhead(orig, effectiveReplacement.end, activeTerminator)) return;
      if (isCompleteRoutine(dialect, std::string(rawSlice), probeLang)) {
        std::size_t lineStart = stmtEndGlobal;
        while (lineStart > 0 && orig[lineStart - 1] != '\n') --lineStart;
        bool hasLineContent = false;
        for (std::size_t p = lineStart; p < stmtEndGlobal; ++p) {
          if (orig[p] != ' ' && orig[p] != '\t' && orig[p] != '\r') {
            hasLineContent = true;
            break;
          }
        }
        const std::string insertText = hasLineContent ? "\n/" : "/";
        result.items.clear();
        result.items.push_back({activeTerminator, insertText, "block terminator",
                                CompletionKind::Keyword, effectiveReplacement,
                                insertText.size(), 0, 20, {}});
        return;
      }
    }

    // (b) Completed top-level routine ending at `END` (unterminated by topLevelDelimiter)
    if (!rawSlice.empty() && endsWithRawWordEnd(rawSlice) &&
        !topLevelDelimiter.empty() &&
        !(rawSlice.size() >= topLevelDelimiter.size() &&
          rawSlice.substr(rawSlice.size() - topLevelDelimiter.size()) == topLevelDelimiter) &&
        !(topLevelDelimiter == ";" && rawSlice.back() == ';')) {
      if (matchesPrefixOrEmpty(topLevelDelimiter, effectivePrefix, effectiveReplacement) &&
          !isTerminatedAhead(orig, effectiveReplacement.end, topLevelDelimiter) &&
          isCompleteRoutine(dialect, std::string(rawSlice), probeLang)) {
        result.items.clear();
        result.items.push_back({topLevelDelimiter, topLevelDelimiter,
                                topLevelDelimiter == ";" ? "statement terminator" : "delimiter",
                                CompletionKind::Keyword, effectiveReplacement,
                                topLevelDelimiter.size(), 0, 20, {}});
        return;
      }
    }
  }

  // Remaining paths inspect `before` tokens relative to active `code`.
  if (before.empty() || effectiveReplacement.begin < base) return;
  std::size_t count = before.size();
  while (count > 0 && base + before[count - 1].range.begin >= stmtEndGlobal) --count;
  if (count == 0) return;

  const std::size_t stmtStartGlobal = base + before.front().range.begin;
  if (stmtStartGlobal >= stmtEndGlobal || stmtEndGlobal > orig.size()) return;

  int openBeginDepth = 0;
  int caseDepth = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const auto &t = before[i];
    if (isWordUpper(t, "CASE")) {
      if (i == 0 || !isWordUpper(before[i - 1], "END")) ++caseDepth;
    } else if (isWordUpper(t, "BEGIN")) {
      if (i + 1 < count && isNonBlockBeginFollower(before[i + 1])) continue;
      ++openBeginDepth;
    } else if (isWordUpper(t, "END")) {
      if (i + 1 < count && isBlockClosingTailWord(before[i + 1])) continue;
      if (caseDepth > 0) --caseDepth;
      else if (openBeginDepth > 0) --openBeginDepth;
    }
  }

  const bool nestedRoutineEnd = routineHeader && openBeginDepth > 0 &&
                                !routineSite.closingKeyword &&
                                isWordUpper(before[count - 1], "END");

  if (!result.items.empty() && !nestedRoutineEnd) return;
  if (isSym(before[count - 1], ";")) return;

  if (!topLevelDelimiter.empty() && topLevelDelimiter != ";") {
    std::string_view left = trimAscii(orig.substr(stmtStartGlobal, stmtEndGlobal - stmtStartGlobal));
    if (left.size() >= topLevelDelimiter.size() &&
        left.substr(left.size() - topLevelDelimiter.size()) == topLevelDelimiter)
      return;
  }

  const std::string activeTerminator = openBeginDepth > 0 ? std::string(";") : topLevelDelimiter;
  if (activeTerminator.empty()) return;
  if (!matchesPrefixOrEmpty(activeTerminator, effectivePrefix, effectiveReplacement)) return;
  if (isTerminatedAhead(orig, effectiveReplacement.end, activeTerminator)) return;
  if (isTrailingNonTerminableToken(before[count - 1])) return;

  if (nestedRoutineEnd) {
    int nest = 0;
    int localCase = 0;
    std::size_t blockStart = count;
    for (std::size_t i = count; i-- > 0;) {
      const auto &t = before[i];
      if (isWordUpper(t, "END")) {
        if (i + 1 < count && isBlockClosingTailWord(before[i + 1])) continue;
        ++nest;
      } else if (isWordUpper(t, "CASE")) {
        if (i == 0 || !isWordUpper(before[i - 1], "END")) {
          if (nest > 0) --nest;
          else ++localCase;
        }
      } else if (isWordUpper(t, "BEGIN")) {
        if (i + 1 < count && isNonBlockBeginFollower(before[i + 1])) continue;
        if (nest > 0) {
          --nest;
          if (nest == 0 && localCase == 0) { blockStart = i; break; }
        }
      }
    }
    if (blockStart >= count) return;
    const std::size_t blockStartGlobal = base + before[blockStart].range.begin;
    if (blockStartGlobal >= stmtEndGlobal) return;
    std::string wrapped = std::string(orig.substr(stmtStartGlobal, stmtEndGlobal - stmtStartGlobal)) + "; END";
    if (!isCompleteRoutine(dialect, wrapped, probeLang)) {
      std::string probeSql = std::string(orig.substr(blockStartGlobal, stmtEndGlobal - blockStartGlobal));
      probeSql.push_back(';');
      auto compiled = compile(dialect, std::move(probeSql), probeLang, nullptr, {}, "<completion terminator>");
      if (!compiled || !compiled->syntaxValid || hasErrorDiagnostics(*compiled)) return;
    }
    if (!result.items.empty()) result.items.clear();
  } else if (openBeginDepth > 0) {
    int localParen = 0;
    std::size_t innerStart = stmtStartGlobal;
    bool foundBoundary = false;
    for (std::size_t i = 0; i < count; ++i) {
      const auto &t = before[i];
      if (isSym(t, "(")) { ++localParen; continue; }
      if (isSym(t, ")")) { if (localParen > 0) --localParen; continue; }
      if (localParen == 0 && isInnerStatementBoundary(t)) {
        innerStart = base + t.range.end;
        foundBoundary = true;
      }
    }
    if (!foundBoundary || innerStart >= stmtEndGlobal) return;
    std::string_view inner = trimAscii(orig.substr(innerStart, stmtEndGlobal - innerStart));
    if (inner.empty()) return;
    std::string probeSql(inner);
    probeSql.push_back(';');
    auto compiled = compile(dialect, std::move(probeSql), probeLang, nullptr, {}, "<completion terminator>");
    if (!compiled || !compiled->syntaxValid || hasErrorDiagnostics(*compiled)) return;
  } else {
    if (!hasBalancedDelimiters(before, count)) return;
    std::string stmtSlice = std::string(orig.substr(stmtStartGlobal, stmtEndGlobal - stmtStartGlobal));
    stmtSlice.push_back(';');
    auto compiled = compile(dialect, std::move(stmtSlice), probeLang, nullptr, {}, "<completion terminator>");
    if (!compiled || !compiled->syntaxValid || hasErrorDiagnostics(*compiled)) return;
  }

  result.items.push_back({activeTerminator,
                          activeTerminator,
                          activeTerminator == ";" ? "statement terminator" : "delimiter",
                          CompletionKind::Keyword,
                          effectiveReplacement,
                          activeTerminator.size(),
                          0,
                          20,
                          {}});
}

} // namespace quesail::sql::compiler::completion_detail
