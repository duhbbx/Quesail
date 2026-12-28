// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lint_internal.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using namespace lint_detail;
using namespace compiler;

bool wordIs(const Token &t, std::string_view upperWord) {
  return t.kind == TokenKind::Word && asciiSame(t.value, upperWord);
}

bool symIs(const Token &t, std::string_view sym) {
  return t.kind == TokenKind::Symbol && t.value == sym;
}

bool hasNonAscii(std::string_view s) {
  for (unsigned char ch : s) {
    if (ch >= 0x80u) return true;
  }
  return false;
}

bool isNationalType(const ModelProgram &program, TypeId tid) {
  if (tid == 0) return false;
  return program.types.get(tid).nationalCharacter.value_or(false);
}

std::optional<double> tryParseNumberExpr(const ModelStatement &stmt, ExprId id) {
  if (!id || id >= stmt.expressions.size()) return std::nullopt;
  const auto &e = stmt.expressions[id];
  if (e.kind == ModelExprKind::Number) {
    if (e.value.empty()) return std::nullopt;
    char *end = nullptr;
    const double v = std::strtod(e.value.c_str(), &end);
    if (end && *end == '\0' && std::isfinite(v)) return v;
    return std::nullopt;
  }
  if (e.kind == ModelExprKind::Unary && (e.value == "-" || e.value == "+") &&
      e.operands.size() == 1) {
    const auto inner = tryParseNumberExpr(stmt, e.operands[0]);
    if (!inner) return std::nullopt;
    return e.value == "-" ? -*inner : *inner;
  }
  return std::nullopt;
}

bool parseExactIsoDate(std::string_view s, int &y, int &m, int &d) {
  if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
  for (std::size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u}) {
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
  }
  y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
  m = (s[5] - '0') * 10 + (s[6] - '0');
  d = (s[8] - '0') * 10 + (s[9] - '0');
  if (y < 1 || y > 9998 || m < 1 || m > 12 || d < 1) return false;
  const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
  static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const int maxDay = (m == 2 && leap) ? 29 : kDays[m - 1];
  return d <= maxDay;
}

bool isIsoDatePrefix(std::string_view s) {
  if (s.size() < 10) return false;
  int y = 0, m = 0, d = 0;
  return parseExactIsoDate(s.substr(0, 10), y, m, d);
}

std::optional<std::string> nextIsoDay(std::string_view s) {
  int y = 0, m = 0, d = 0;
  if (!parseExactIsoDate(s, y, m, d)) return std::nullopt;
  const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
  static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const int maxDay = (m == 2 && leap) ? 29 : kDays[m - 1];
  ++d;
  if (d > maxDay) {
    d = 1;
    ++m;
    if (m > 12) {
      m = 1;
      ++y;
    }
  }
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
  return std::string(buf);
}

std::string normalizeWhenText(std::string_view raw) {
  auto isPunct = [](char c) {
    return c == '=' || c == '<' || c == '>' || c == '!' || c == '(' || c == ')' ||
           c == ',' || c == '+' || c == '-' || c == '*' || c == '/' || c == '.';
  };
  std::string out;
  out.reserve(raw.size());
  bool inStr = false;
  bool pendingSpace = false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char ch = raw[i];
    if (inStr) {
      out.push_back(ch);
      if (ch == '\'') {
        if (i + 1 < raw.size() && raw[i + 1] == '\'') {
          out.push_back('\'');
          ++i;
        } else {
          inStr = false;
        }
      }
      continue;
    }
    if (ch == '\'') {
      if (pendingSpace && !out.empty() && !isPunct(out.back())) out.push_back(' ');
      pendingSpace = false;
      inStr = true;
      out.push_back(ch);
      continue;
    }
    if (std::isspace(static_cast<unsigned char>(ch))) {
      pendingSpace = true;
      continue;
    }
    if (isPunct(ch)) {
      pendingSpace = false;
      out.push_back(ch);
      continue;
    }
    if (pendingSpace && !out.empty() && !isPunct(out.back())) out.push_back(' ');
    pendingSpace = false;
    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
  }
  return out;
}

bool isWrappedInParens(const std::string &source,
                       const std::vector<Token> &tokens,
                       SourceRange range) {
  if (range.begin < range.end && range.end <= source.size() &&
      source[range.begin] == '(' && source[range.end - 1] == ')') {
    int depth = 0;
    bool wrapsAll = true;
    for (const auto &tk : tokens) {
      if (tk.range.begin < range.begin || tk.range.end > range.end) continue;
      if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
      if (symIs(tk, "(")) {
        ++depth;
      } else if (symIs(tk, ")")) {
        --depth;
        if (depth == 0 && tk.range.end < range.end) {
          wrapsAll = false;
          break;
        }
      }
    }
    if (wrapsAll) return true;
  }
  // Check immediately surrounding '(' and ')' tokens outside range.
  std::size_t prevIdx = tokens.size();
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::Comment || tokens[i].kind == TokenKind::End) continue;
    if (tokens[i].range.begin >= range.begin) break;
    prevIdx = i;
  }
  if (prevIdx >= tokens.size() || !symIs(tokens[prevIdx], "(")) return false;
  for (std::size_t i = prevIdx + 1; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::Comment || tokens[i].kind == TokenKind::End) continue;
    if (tokens[i].range.begin >= range.end) {
      return symIs(tokens[i], ")");
    }
  }
  return false;
}

std::optional<SourceRange> findInListParens(const std::vector<Token> &tokens,
                                            SourceRange inOrigin,
                                            std::size_t lhsEnd) {
  std::size_t openPos = std::string::npos;
  int depth = 0;
  for (const auto &tk : tokens) {
    if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
    if (tk.range.begin < lhsEnd) continue;
    if (tk.range.end > inOrigin.end) break;
    if (symIs(tk, "(")) {
      if (depth == 0) openPos = tk.range.end;
      ++depth;
    } else if (symIs(tk, ")") && depth > 0) {
      --depth;
      if (depth == 0 && openPos != std::string::npos && tk.range.begin >= openPos) {
        return SourceRange{openPos, tk.range.begin};
      }
    }
  }
  return std::nullopt;
}

std::optional<SourceRange> findLikeOperatorRange(const std::vector<Token> &tokens,
                                                 std::size_t lhsEnd,
                                                 std::size_t rhsBegin) {
  std::optional<SourceRange> first;
  SourceRange last{};
  for (const auto &tk : tokens) {
    if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
    if (tk.range.begin < lhsEnd) continue;
    if (tk.range.end > rhsBegin) break;
    if (wordIs(tk, "NOT") || wordIs(tk, "LIKE") || wordIs(tk, "ILIKE")) {
      if (!first) first = tk.range;
      last = tk.range;
    }
  }
  if (!first) return std::nullopt;
  return SourceRange{first->begin, last.end};
}

bool isRuleExplicitlyEnabled(const LintOptions &options,
                             std::string_view ruleId,
                             std::string_view ruleCode) {
  const std::string idLow = lowerFold(std::string(ruleId));
  const std::string codeLow = lowerFold(std::string(ruleCode));
  for (const auto &kv : options.ruleSeverities) {
    const std::string kLow = lowerFold(kv.first);
    if (kLow == idLow || kLow == codeLow) {
      return kv.second != LintSeverity::Off;
    }
  }
  return false;
}

bool isScalarAggregateCall(const ModelStatement &stmt, ExprId eid) {
  if (!eid || eid >= stmt.expressions.size()) return false;
  const auto &e = stmt.expressions[eid];
  if (e.kind != ModelExprKind::Call || e.name.empty()) return false;
  return isKnownAggregateName(e.name.back());
}

void collectSqlServerTableHints(const ModelTable &tbl,
                                const std::function<void(compiler::Diagnostic)> &emit,
                                const std::string &source,
                                const ModelStatement &stmt) {
  for (const auto &hint : tbl.sqlServerHints) {
    if (hint.kind == SqlServerTableHintKind::NoLock ||
        hint.kind == SqlServerTableHintKind::ReadUncommitted) {
      const SourceRange r = validRange(source, hint.origin) ? hint.origin : stmt.origin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            "NOLOCK / READUNCOMMITTED may read dirty, duplicate, or missing rows",
            {}, {}, DiagnosticSeverity::Hint, "lint.sqlserver_nolock_hint"});
    }
  }
}

void checkMysqlUtf8Charset(const std::vector<Token> &code,
                           std::vector<Diagnostic> &out) {
  for (std::size_t i = 0; i + 1 < code.size(); ++i) {
    std::size_t valIdx = code.size();
    if (wordIs(code[i], "CHARSET")) {
      std::size_t next = i + 1;
      if (next < code.size() && symIs(code[next], "=")) ++next;
      valIdx = next;
    } else if (wordIs(code[i], "CHARACTER") && i + 2 < code.size() && wordIs(code[i + 1], "SET")) {
      std::size_t next = i + 2;
      if (next < code.size() && symIs(code[next], "=")) ++next;
      valIdx = next;
    }
    if (valIdx >= code.size()) continue;
    const auto &val = code[valIdx];
    if (val.kind == TokenKind::Word && (asciiSame(val.value, "UTF8") || asciiSame(val.value, "UTF8MB3"))) {
      Diagnostic d;
      d.code = DiagnosticCode::InvalidQueryShape;
      d.range = val.range;
      d.message = "MySQL 'utf8' is an alias for utf8mb3 and cannot store 4-byte characters (such as emoji); prefer utf8mb4";
      d.severity = DiagnosticSeverity::Info;
      d.ruleId = "lint.mysql_utf8_charset";
      d.quickFixes.push_back(QuickFix{
          "fix.charset_utf8_to_utf8mb4",
          "Replace utf8/utf8mb3 with utf8mb4",
          true,
          {TextEdit{val.range, "utf8mb4"}}});
      out.push_back(std::move(d));
    }
  }
}

void checkPgCreateIndexConcurrently(const std::vector<Token> &code,
                                    std::vector<Diagnostic> &out) {
  for (std::size_t i = 0; i + 1 < code.size(); ++i) {
    const bool atStmtStart = (i == 0 || symIs(code[i - 1], ";"));
    if (!atStmtStart || !wordIs(code[i], "CREATE")) continue;
    std::size_t idx = i + 1;
    if (idx < code.size() && wordIs(code[idx], "UNIQUE")) ++idx;
    if (idx >= code.size() || !wordIs(code[idx], "INDEX")) continue;
    if (idx + 1 < code.size() && wordIs(code[idx + 1], "CONCURRENTLY")) continue;
    const auto &indexTok = code[idx];
    Diagnostic d;
    d.code = DiagnosticCode::InvalidQueryShape;
    d.range = indexTok.range;
    d.message = "CREATE INDEX without CONCURRENTLY acquires a write-blocking lock in PostgreSQL";
    d.severity = DiagnosticSeverity::Hint;
    d.ruleId = "lint.pg_create_index_without_concurrently";
    d.quickFixes.push_back(QuickFix{
        "fix.add_index_concurrently",
        "Add CONCURRENTLY after INDEX",
        true,
        {TextEdit{SourceRange{indexTok.range.end, indexTok.range.end}, " CONCURRENTLY"}}});
    out.push_back(std::move(d));
  }
}

void checkAlterAddNotNullWithoutDefault(const std::vector<Token> &code,
                                        std::vector<Diagnostic> &out) {
  const std::size_t n = code.size();
  std::size_t stmtBegin = 0;
  while (stmtBegin < n) {
    std::size_t stmtEnd = stmtBegin;
    int pd = 0;
    while (stmtEnd < n) {
      if (symIs(code[stmtEnd], "(")) ++pd;
      else if (symIs(code[stmtEnd], ")") && pd > 0) --pd;
      else if (pd == 0 && symIs(code[stmtEnd], ";")) break;
      ++stmtEnd;
    }
    if (stmtBegin + 2 < stmtEnd && wordIs(code[stmtBegin], "ALTER") && wordIs(code[stmtBegin + 1], "TABLE")) {
      std::size_t pos = stmtBegin + 2;
      while (pos < stmtEnd) {
        if (!wordIs(code[pos], "ADD")) {
          ++pos;
          continue;
        }
        std::size_t clauseBegin = pos + 1;
        if (clauseBegin < stmtEnd && wordIs(code[clauseBegin], "COLUMN")) ++clauseBegin;
        if (clauseBegin < stmtEnd &&
            (wordIs(code[clauseBegin], "CONSTRAINT") || wordIs(code[clauseBegin], "PRIMARY") ||
             wordIs(code[clauseBegin], "FOREIGN") || wordIs(code[clauseBegin], "CHECK") ||
             wordIs(code[clauseBegin], "UNIQUE") || wordIs(code[clauseBegin], "INDEX") ||
             wordIs(code[clauseBegin], "KEY"))) {
          ++pos;
          continue;
        }
        std::size_t clauseEnd = clauseBegin;
        int depth = 0;
        while (clauseEnd < stmtEnd) {
          if (symIs(code[clauseEnd], "(")) ++depth;
          else if (symIs(code[clauseEnd], ")") && depth > 0) --depth;
          else if (depth == 0 && symIs(code[clauseEnd], ",")) break;
          ++clauseEnd;
        }
        bool hasDefaultOrGen = false;
        std::optional<SourceRange> notNullRange;
        depth = 0;
        for (std::size_t j = clauseBegin; j < clauseEnd; ++j) {
          if (symIs(code[j], "(")) { ++depth; continue; }
          if (symIs(code[j], ")") && depth > 0) { --depth; continue; }
          if (depth != 0) continue;
          if (wordIs(code[j], "DEFAULT") || wordIs(code[j], "GENERATED") ||
              wordIs(code[j], "IDENTITY") || wordIs(code[j], "AUTO_INCREMENT") ||
              wordIs(code[j], "SERIAL") || wordIs(code[j], "BIGSERIAL") ||
              wordIs(code[j], "SMALLSERIAL")) {
            hasDefaultOrGen = true;
          }
          if (!notNullRange && j + 1 < clauseEnd && wordIs(code[j], "NOT") && wordIs(code[j + 1], "NULL")) {
            notNullRange = SourceRange{code[j].range.begin, code[j + 1].range.end};
          }
        }
        if (notNullRange && !hasDefaultOrGen) {
          Diagnostic d;
          d.code = DiagnosticCode::InvalidQueryShape;
          d.range = *notNullRange;
          d.message = "ALTER TABLE ... ADD COLUMN ... NOT NULL without DEFAULT may fail on non-empty tables";
          d.severity = DiagnosticSeverity::Warning;
          d.ruleId = "lint.alter_add_not_null_without_default";
          out.push_back(std::move(d));
        }
        pos = clauseEnd + 1;
      }
    }
    stmtBegin = stmtEnd + 1;
  }
}

void checkRandomOrderByExpr(const ModelStatement &stmt,
                            const std::string &source,
                            ExprId eid,
                            const std::function<void(compiler::Diagnostic)> &emit,
                            std::size_t depth = 0) {
  if (!eid || eid >= stmt.expressions.size() || depth > 24) return;
  const auto &e = stmt.expressions[eid];
  bool isRand = false;
  if (e.kind == ModelExprKind::Call && !e.name.empty()) {
    const std::string last = upperFold(e.name.back());
    if (last == "RAND" || last == "RANDOM" || last == "NEWID") {
      isRand = true;
    } else if (e.name.size() >= 2 &&
               asciiSame(e.name[e.name.size() - 2], "DBMS_RANDOM") &&
               asciiSame(e.name.back(), "VALUE")) {
      isRand = true;
    }
  } else if (e.kind == ModelExprKind::Name && e.name.size() >= 2 &&
             asciiSame(e.name[e.name.size() - 2], "DBMS_RANDOM") &&
             asciiSame(e.name.back(), "VALUE")) {
    isRand = true;
  }
  if (isRand && validRange(source, e.origin)) {
    emit({DiagnosticCode::InvalidQueryShape, e.origin,
          "ORDER BY random function forces a full scan and sort",
          {}, {}, DiagnosticSeverity::Warning, "lint.order_by_random"});
    return;
  }
  for (const ExprId op : e.operands) {
    checkRandomOrderByExpr(stmt, source, op, emit, depth + 1);
  }
}

bool hasCommentBetween(const std::vector<Token> &tokens, std::size_t a, std::size_t b) {
  for (const auto &tk : tokens) {
    if (tk.range.begin >= b) break;
    if (tk.kind == TokenKind::Comment && tk.range.begin >= a) return true;
  }
  return false;
}

SourceRange projectionFullRange(const ModelStatement &q, std::size_t idx) {
  if (idx >= q.projections.size()) return {};
  const auto &p = q.projections[idx];
  if (p.expression >= q.expressions.size()) return {};
  SourceRange r = q.expressions[p.expression].origin;
  if (p.aliasOrigin.begin < p.aliasOrigin.end) {
    r.begin = std::min(r.begin, p.aliasOrigin.begin);
    r.end = std::max(r.end, p.aliasOrigin.end);
  }
  return r;
}

std::optional<TextEdit> computeCommaRemovalEdit(const std::vector<Token> &tokens,
                                                SourceRange prevRange,
                                                SourceRange curRange,
                                                SourceRange nextRange,
                                                bool hasPrev,
                                                bool hasNext) {
  if (hasNext && nextRange.begin >= curRange.end) {
    std::optional<SourceRange> comma;
    for (const auto &tk : tokens) {
      if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
      if (tk.range.begin < curRange.end) continue;
      if (tk.range.begin >= nextRange.begin) break;
      if (symIs(tk, ",")) {
        comma = tk.range;
        break;
      }
    }
    if (!comma) return std::nullopt;
    if (!hasCommentBetween(tokens, curRange.end, nextRange.begin)) {
      return TextEdit{SourceRange{curRange.begin, nextRange.begin}, ""};
    }
    return TextEdit{SourceRange{curRange.begin, comma->end}, ""};
  }
  if (hasPrev && curRange.begin >= prevRange.end) {
    std::optional<SourceRange> comma;
    for (const auto &tk : tokens) {
      if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
      if (tk.range.begin < prevRange.end) continue;
      if (tk.range.begin >= curRange.begin) break;
      if (symIs(tk, ",")) comma = tk.range;
    }
    if (!comma) return std::nullopt;
    if (!hasCommentBetween(tokens, prevRange.end, curRange.begin)) {
      return TextEdit{SourceRange{prevRange.end, curRange.end}, ""};
    }
    return TextEdit{SourceRange{comma->begin, curRange.end}, ""};
  }
  return std::nullopt;
}

std::optional<TextEdit> computeCteHeaderRemovalEdit(const std::vector<Token> &tokens,
                                                    SourceRange headerRange) {
  std::vector<Token> code;
  code.reserve(tokens.size());
  std::size_t hit = tokens.size();
  for (const auto &tk : tokens) {
    if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
    if (tk.range.begin == headerRange.begin && tk.range.end == headerRange.end) {
      hit = code.size();
    }
    code.push_back(tk);
  }
  if (hit >= code.size()) return std::nullopt;
  if (hit + 2 < code.size() && symIs(code[hit + 1], ",")) {
    const auto &nextTok = code[hit + 2];
    if (nextTok.kind == TokenKind::Word || nextTok.kind == TokenKind::Identifier) {
      if (!hasCommentBetween(tokens, headerRange.end, nextTok.range.begin)) {
        return TextEdit{SourceRange{headerRange.begin, nextTok.range.begin}, ""};
      }
      return TextEdit{SourceRange{headerRange.begin, code[hit + 1].range.end}, ""};
    }
  }
  if (hit >= 2 && symIs(code[hit - 1], ",")) {
    const auto &prevTok = code[hit - 2];
    if (prevTok.kind == TokenKind::Word || prevTok.kind == TokenKind::Identifier) {
      if (!hasCommentBetween(tokens, prevTok.range.end, headerRange.begin)) {
        return TextEdit{SourceRange{prevTok.range.end, headerRange.end}, ""};
      }
      return TextEdit{SourceRange{code[hit - 1].range.begin, headerRange.end}, ""};
    }
  }
  return std::nullopt;
}

void collectUnusedOutputLintDiagnostics(const std::string &source,
                                        const Compilation &compilation,
                                        const std::function<void(compiler::Diagnostic)> &emit,
                                        const std::function<bool(const std::string &)> &allow) {
  if (!allow("lint.unused_cte_or_subquery_column") || compilation.unreferencedOutputs.empty()) {
    return;
  }
  for (const auto &entry : compilation.unreferencedOutputs) {
    if (!validRange(source, entry.range)) continue;
    Diagnostic d{DiagnosticCode::InvalidQueryShape, entry.range,
                 "CTE or subquery output column is never referenced by the outer query",
                 {}, {}, DiagnosticSeverity::Hint, "lint.unused_cte_or_subquery_column"};
    if (entry.producer >= 1 && entry.producer <= compilation.model.queries.size()) {
      const auto &q = compilation.model.queries[entry.producer - 1];
      if (q.projections.size() >= 2 && entry.ordinal < q.projections.size()) {
        const bool hasPrev = entry.ordinal > 0;
        const bool hasNext = entry.ordinal + 1 < q.projections.size();
        const SourceRange prevR = hasPrev ? projectionFullRange(q, entry.ordinal - 1) : SourceRange{};
        const SourceRange nextR = hasNext ? projectionFullRange(q, entry.ordinal + 1) : SourceRange{};
        const auto bodyEdit = computeCommaRemovalEdit(
            compilation.tokens, prevR, entry.range, nextR, hasPrev, hasNext);
        if (bodyEdit) {
          std::vector<TextEdit> edits;
          bool headerOk = true;
          const bool hasHeader = validRange(source, entry.declaredName) &&
                                 (entry.declaredName.end <= entry.range.begin ||
                                  entry.range.end <= entry.declaredName.begin);
          if (hasHeader) {
            const auto hdrEdit = computeCteHeaderRemovalEdit(compilation.tokens, entry.declaredName);
            if (hdrEdit) edits.push_back(*hdrEdit);
            else headerOk = false;
          }
          if (headerOk) {
            edits.push_back(*bodyEdit);
            d.quickFixes.push_back(QuickFix{
                "fix.remove_unused_output_column",
                "Remove unused output column",
                true,
                std::move(edits)});
          }
        }
      }
    }
    emit(std::move(d));
  }
}

} // namespace

void collectExtendedDdlTokenDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    std::vector<compiler::Diagnostic> &out) {
  (void)source;
  std::vector<Token> code;
  code.reserve(compilation.tokens.size());
  for (const auto &t : compilation.tokens) {
    if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
    code.push_back(t);
  }
  if (code.empty()) return;

  const auto &spec = compiler::dialectSpecFor(
      compiler::DialectProfile{dialect, compilation.options.extension});
  if (spec.isFamily(compiler::DialectFamily::MySql)) {
    checkMysqlUtf8Charset(code, out);
  }
  if (spec.isFamily(compiler::DialectFamily::Postgres)) {
    checkPgCreateIndexConcurrently(code, out);
  }
  checkAlterAddNotNullWithoutDefault(code, out);
}

void collectExtendedLintDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    const LintOptions &options,
    const std::function<void(compiler::Diagnostic)> &emit,
    const std::function<bool(const std::string &)> &allow) {
  (void)catalog;
  (void)names;

  const auto &spec = compiler::dialectSpecFor(
      compiler::DialectProfile{dialect, compilation.options.extension});
  const bool isSqlServer = spec.isFamily(compiler::DialectFamily::SqlServer);
  const bool isOracleOrDameng = spec.isFamily(compiler::DialectFamily::Oracle);
  const bool checkQsql084 = allow("lint.select_without_where_or_limit") &&
                            isRuleExplicitlyEnabled(options, "lint.select_without_where_or_limit", "QSQL084");

  collectUnusedOutputLintDiagnostics(source, compilation, emit, allow);

  for (const auto &stmt : compilation.model.queries) {
    // QSQL057: lint.implicit_alias_missing_comma
    if (allow("lint.implicit_alias_missing_comma") && stmt.kind == StatementKind::Select) {
      std::unordered_set<std::string> tableCols;
      for (const auto &tbl : stmt.tables) {
        if (!tbl.definition) continue;
        for (const auto &col : tbl.definition->columns) {
          if (!col.name.empty()) tableCols.insert(lowerFold(col.name));
        }
      }
      if (!tableCols.empty()) {
        for (const auto &proj : stmt.projections) {
          if (proj.implicitAlias || proj.alias.empty() || !proj.expression ||
              proj.expression >= stmt.expressions.size()) {
            continue;
          }
          const auto &expr = stmt.expressions[proj.expression];
          if (expr.kind != ModelExprKind::Name || expr.name.empty() ||
              !validRange(source, expr.origin)) {
            continue;
          }
          const std::string aliasLow = lowerFold(proj.alias);
          if (aliasLow == lowerFold(expr.name.back()) || tableCols.count(aliasLow) == 0) {
            continue;
          }
          // Skip explicit `AS alias`; flag only `col alias` where `alias` is a real table column.
          bool hasAs = false;
          SourceRange aliasRange = validRange(source, proj.aliasOrigin) ? proj.aliasOrigin : SourceRange{};
          for (const auto &tk : compilation.tokens) {
            if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
            if (tk.range.begin < expr.origin.end) continue;
            if (tk.range.begin >= stmt.origin.end) break;
            if (symIs(tk, ",") || wordIs(tk, "FROM") || wordIs(tk, "INTO") ||
                wordIs(tk, "WHERE") || symIs(tk, ";")) {
              break;
            }
            if (wordIs(tk, "AS")) {
              hasAs = true;
              break;
            }
            if (aliasRange.begin >= aliasRange.end &&
                (tk.kind == TokenKind::Word || tk.kind == TokenKind::Identifier)) {
              aliasRange = tk.range;
              break;
            }
            break;
          }
          if (hasAs) continue;
          const SourceRange r = validRange(source, aliasRange) ? aliasRange : expr.origin;
          Diagnostic d{DiagnosticCode::InvalidQueryShape, r,
                       "Implicit alias '" + proj.alias + "' matches a table column; missing comma?",
                       {}, {}, DiagnosticSeverity::Warning, "lint.implicit_alias_missing_comma"};
          d.quickFixes.push_back(QuickFix{
              "fix.insert_missing_comma",
              "Insert ',' before '" + proj.alias + "'",
              true,
              {TextEdit{SourceRange{expr.origin.end, expr.origin.end}, ","}}});
          emit(std::move(d));
        }
      }
    }

    // QSQL064: lint.sqlserver_top_without_order_by
    if (allow("lint.sqlserver_top_without_order_by") && stmt.kind == StatementKind::Select &&
        stmt.limit != 0 && stmt.limitSyntax == LimitSyntax::Top &&
        stmt.orderBy.empty() && !stmt.tables.empty()) {
      const SourceRange r = (stmt.limit < stmt.expressions.size() &&
                             validRange(source, stmt.expressions[stmt.limit].origin))
                                ? stmt.expressions[stmt.limit].origin
                                : firstTokenRange(compilation.tokens, stmt.origin);
      emit({DiagnosticCode::InvalidQueryShape, r,
            "TOP without ORDER BY returns nondeterministic rows",
            {}, {}, DiagnosticSeverity::Info, "lint.sqlserver_top_without_order_by"});
    }

    // QSQL065: lint.sqlserver_nolock_hint
    if (allow("lint.sqlserver_nolock_hint") && isSqlServer) {
      for (const auto &tbl : stmt.tables) collectSqlServerTableHints(tbl, emit, source, stmt);
      if (stmt.target) collectSqlServerTableHints(*stmt.target, emit, source, stmt);
      if (stmt.targetReference) collectSqlServerTableHints(*stmt.targetReference, emit, source, stmt);
    }

    // QSQL066: lint.oracle_rownum_with_order_by
    if (allow("lint.oracle_rownum_with_order_by") && isOracleOrDameng &&
        stmt.kind == StatementKind::Select && !stmt.orderBy.empty()) {
      SourceRange hit{};
      bool found = false;
      if (stmt.rowNumberRange.has_value()) {
        found = true;
        hit = validRange(source, stmt.where < stmt.expressions.size() ? stmt.expressions[stmt.where].origin : SourceRange{})
                  ? stmt.expressions[stmt.where].origin
                  : firstTokenRange(compilation.tokens, stmt.origin);
      } else if (stmt.where && stmt.where < stmt.expressions.size()) {
        std::vector<ExprId> nodes;
        collectExprsInTree(stmt, stmt.where, nodes);
        for (const ExprId nid : nodes) {
          if (nid >= stmt.expressions.size()) continue;
          const auto &ne = stmt.expressions[nid];
          if (ne.kind == ModelExprKind::Name && !ne.name.empty() && asciiSame(ne.name.back(), "ROWNUM")) {
            found = true;
            hit = validRange(source, ne.origin) ? ne.origin : stmt.expressions[stmt.where].origin;
            break;
          }
        }
      }
      if (found && validRange(source, hit)) {
        emit({DiagnosticCode::InvalidQueryShape, hit,
              "ROWNUM combined with ORDER BY in the same query block slices rows before sorting",
              {}, {}, DiagnosticSeverity::Warning, "lint.oracle_rownum_with_order_by"});
      }
    }

    // QSQL069: lint.dml_limit_without_order_by
    if (allow("lint.dml_limit_without_order_by") &&
        (stmt.kind == StatementKind::Update || stmt.kind == StatementKind::Delete) &&
        stmt.limit != 0 && stmt.orderBy.empty()) {
      const SourceRange r = (stmt.limit < stmt.expressions.size() &&
                             validRange(source, stmt.expressions[stmt.limit].origin))
                                ? stmt.expressions[stmt.limit].origin
                                : firstTokenRange(compilation.tokens, stmt.origin);
      emit({DiagnosticCode::InvalidQueryShape, r,
            "UPDATE/DELETE with LIMIT lacks ORDER BY; affected rows are nondeterministic",
            {}, {}, DiagnosticSeverity::Warning, "lint.dml_limit_without_order_by"});
    }

    // QSQL079: lint.order_by_random
    if (allow("lint.order_by_random") && !stmt.orderBy.empty()) {
      for (const auto &item : stmt.orderBy) {
        checkRandomOrderByExpr(stmt, source, item.expression, emit);
      }
    }

    // QSQL080: lint.natural_join
    if (allow("lint.natural_join")) {
      for (const auto &rel : stmt.relations) {
        if (!rel.natural) continue;
        SourceRange r = validRange(source, rel.range) ? rel.range : SourceRange{};
        if (r.begin >= r.end) {
          for (const auto &tk : compilation.tokens) {
            if (tk.range.begin >= stmt.origin.begin && tk.range.end <= stmt.origin.end &&
                wordIs(tk, "NATURAL")) {
              r = tk.range;
              break;
            }
          }
        }
        if (!validRange(source, r)) r = firstTokenRange(compilation.tokens, stmt.origin);
        emit({DiagnosticCode::InvalidQueryShape, r,
              "NATURAL JOIN relies on implicit column-name matching and breaks silently on schema changes",
              {}, {}, DiagnosticSeverity::Warning, "lint.natural_join"});
      }
    }

    // QSQL084: lint.select_without_where_or_limit (opt-in)
    if (checkQsql084 && stmt.kind == StatementKind::Select &&
        std::find(compilation.model.roots.begin(), compilation.model.roots.end(), stmt.id) !=
            compilation.model.roots.end() &&
        stmt.where == 0 && stmt.having == 0 && stmt.limit == 0 && stmt.offset == 0 &&
        !stmt.rowNumberRange) {
      bool hasRealTable = false;
      for (const auto &tbl : stmt.tables) {
        if (!tbl.pseudo && !tbl.mysqlDual) {
          hasRealTable = true;
          break;
        }
      }
      if (hasRealTable) {
        bool onlyAggregates = stmt.groupBy.empty() && !stmt.projections.empty();
        if (onlyAggregates) {
          for (const auto &proj : stmt.projections) {
            if (!isScalarAggregateCall(stmt, proj.expression)) {
              onlyAggregates = false;
              break;
            }
          }
        }
        if (!onlyAggregates) {
          emit({DiagnosticCode::InvalidQueryShape,
                firstTokenRange(compilation.tokens, stmt.origin),
                "Top-level SELECT has no WHERE or row limit and may scan the entire table",
                {}, {}, DiagnosticSeverity::Hint, "lint.select_without_where_or_limit"});
        }
      }
    }

    // QSQL063 (UPDATE assignments & INSERT values)
    if (allow("lint.sqlserver_non_unicode_literal") && isSqlServer) {
      auto checkNonUnicodeStr = [&](const ModelExpression &strExpr) {
        if (strExpr.kind == ModelExprKind::String && !strExpr.extraOrEmpty().unicodeString &&
            hasNonAscii(strExpr.value) && validRange(source, strExpr.origin)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, strExpr.origin,
                       "Non-ASCII string literal assigned to or compared with NCHAR/NVARCHAR lacks N'...' prefix",
                       {}, {}, DiagnosticSeverity::Warning, "lint.sqlserver_non_unicode_literal"};
          d.quickFixes.push_back(QuickFix{
              "fix.prefix_unicode_n",
              "Prefix string literal with N",
              true,
              {TextEdit{SourceRange{strExpr.origin.begin, strExpr.origin.begin}, "N"}}});
          emit(std::move(d));
        }
      };

      if (stmt.kind == StatementKind::Update) {
        for (const auto &asgn : stmt.assignments) {
          if (!asgn.value || asgn.value >= stmt.expressions.size()) continue;
          const auto &val = stmt.expressions[asgn.value];
          if (val.kind != ModelExprKind::String) continue;
          bool targetIsNational = false;
          for (const ExprId tid : asgn.targets) {
            if (tid && tid < stmt.expressions.size() &&
                isNationalType(compilation.model, stmt.expressions[tid].sqlType)) {
              targetIsNational = true;
              break;
            }
          }
          if (targetIsNational) checkNonUnicodeStr(val);
        }
      }

      if (stmt.kind == StatementKind::Insert && stmt.target && stmt.target->definition) {
        const auto &cols = stmt.target->definition->columns;
        for (const auto &row : stmt.rows) {
          for (std::size_t ci = 0; ci < row.size(); ++ci) {
            const ExprId valId = row[ci];
            if (!valId || valId >= stmt.expressions.size()) continue;
            const auto &val = stmt.expressions[valId];
            if (val.kind != ModelExprKind::String) continue;
            bool isNat = false;
            if (!stmt.columns.empty()) {
              if (ci < stmt.columns.size()) {
                for (const auto &col : cols) {
                  if (asciiSame(col.name, stmt.columns[ci])) {
                    isNat = col.sqlType && col.sqlType->nationalCharacter.value_or(false);
                    break;
                  }
                }
              }
            } else if (ci < cols.size()) {
              isNat = cols[ci].sqlType && cols[ci].sqlType->nationalCharacter.value_or(false);
            }
            if (isNat) checkNonUnicodeStr(val);
          }
        }
      }
    }

    // Expression-level rules
    for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
      const auto &e = stmt.expressions[ei];

      // QSQL058: lint.ambiguous_and_or_precedence
      if (allow("lint.ambiguous_and_or_precedence") &&
          e.kind == ModelExprKind::Binary && upperFold(e.value) == "OR" &&
          e.operands.size() == 2) {
        for (const ExprId opId : e.operands) {
          if (!opId || opId >= stmt.expressions.size()) continue;
          const auto &child = stmt.expressions[opId];
          if (child.kind == ModelExprKind::Binary && upperFold(child.value) == "AND" &&
              validRange(source, child.origin) &&
              !isWrappedInParens(source, compilation.tokens, child.origin)) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, child.origin,
                         "AND and OR mixed without parentheses; wrap the AND group to clarify precedence",
                         {}, {}, DiagnosticSeverity::Warning, "lint.ambiguous_and_or_precedence"};
            d.quickFixes.push_back(QuickFix{
                "fix.parenthesize_and_in_or",
                "Wrap AND condition in parentheses",
                true,
                {TextEdit{child.origin, "(" + sliceSource(source, child.origin) + ")"}}});
            emit(std::move(d));
          }
        }
      }

      // QSQL059: lint.in_list_contains_null
      if (allow("lint.in_list_contains_null") &&
          e.kind == ModelExprKind::In && e.query == 0 && e.operands.size() >= 2 &&
          validRange(source, e.origin)) {
        if (e.operands[1] < stmt.expressions.size() &&
            stmt.expressions[e.operands[1]].kind == ModelExprKind::Subquery) {
          continue;
        }
        std::vector<std::size_t> nullIndices;
        for (std::size_t k = 1; k < e.operands.size(); ++k) {
          if (e.operands[k] < stmt.expressions.size() &&
              stmt.expressions[e.operands[k]].kind == ModelExprKind::Null) {
            nullIndices.push_back(k);
          }
        }
        if (!nullIndices.empty()) {
          const bool isNot = (upperFold(e.value).find("NOT") != std::string::npos);
          const auto &firstNull = stmt.expressions[e.operands[nullIndices.front()]];
          const SourceRange r = validRange(source, firstNull.origin) ? firstNull.origin : e.origin;
          Diagnostic d{DiagnosticCode::InvalidQueryShape, r,
                       isNot ? "NOT IN list contains NULL, causing the predicate to always yield UNKNOWN/no rows"
                             : "IN list contains NULL, which never matches any value (use IS NULL instead)",
                       {}, {}, DiagnosticSeverity::Warning, "lint.in_list_contains_null"};
          if (e.operands.size() - 1 > nullIndices.size() && e.operands[0] < stmt.expressions.size()) {
            const auto inner = findInListParens(compilation.tokens, e.origin,
                                                stmt.expressions[e.operands[0]].origin.end);
            if (inner && validRange(source, *inner)) {
              std::string rebuilt;
              bool firstItem = true;
              for (std::size_t k = 1; k < e.operands.size(); ++k) {
                if (e.operands[k] < stmt.expressions.size() &&
                    stmt.expressions[e.operands[k]].kind == ModelExprKind::Null) {
                  continue;
                }
                const auto &item = stmt.expressions[e.operands[k]];
                if (!validRange(source, item.origin)) {
                  rebuilt.clear();
                  break;
                }
                if (!firstItem) rebuilt += ", ";
                rebuilt += sliceSource(source, item.origin);
                firstItem = false;
              }
              if (!rebuilt.empty()) {
                d.quickFixes.push_back(QuickFix{
                    "fix.remove_null_from_in_list",
                    "Remove NULL from IN list",
                    true,
                    {TextEdit{*inner, rebuilt}}});
              }
            }
          }
          emit(std::move(d));
        }
      }

      // QSQL060: lint.between_trap
      if (allow("lint.between_trap") &&
          e.kind == ModelExprKind::Between && e.operands.size() == 3 &&
          e.value.find("SYMMETRIC") == std::string::npos &&
          validRange(source, e.origin)) {
        const auto &lhs = stmt.expressions[e.operands[0]];
        const auto &lo = stmt.expressions[e.operands[1]];
        const auto &hi = stmt.expressions[e.operands[2]];
        const auto loNum = tryParseNumberExpr(stmt, e.operands[1]);
        const auto hiNum = tryParseNumberExpr(stmt, e.operands[2]);
        const bool reversedNums = (loNum && hiNum && *loNum > *hiNum);
        const bool reversedIso = (lo.kind == ModelExprKind::String && hi.kind == ModelExprKind::String &&
                                  isIsoDatePrefix(lo.value) && isIsoDatePrefix(hi.value) &&
                                  lo.value > hi.value);
        if ((reversedNums || reversedIso) &&
            validRange(source, lo.origin) && validRange(source, hi.origin)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                       "BETWEEN lower bound is greater than upper bound",
                       {}, {}, DiagnosticSeverity::Warning, "lint.between_trap"};
          const std::string loText = sliceSource(source, lo.origin);
          const std::string hiText = sliceSource(source, hi.origin);
          d.quickFixes.push_back(QuickFix{
              "fix.swap_between_bounds",
              "Swap BETWEEN bounds",
              true,
              {TextEdit{lo.origin, hiText}, TextEdit{hi.origin, loText}}});
          emit(std::move(d));
        } else if (e.value == "BETWEEN" &&
                   resolveExprTypeFamily(stmt, compilation.model, e.operands[0]) == TypeFamily::Timestamp &&
                   lo.kind == ModelExprKind::String && hi.kind == ModelExprKind::String &&
                   lo.value.size() == 10 && hi.value.size() == 10 &&
                   isIsoDatePrefix(lo.value) && validRange(source, lhs.origin) &&
                   validRange(source, lo.origin)) {
          if (const auto nextDay = nextIsoDay(hi.value)) {
            const std::string lhsText = sliceSource(source, lhs.origin);
            const std::string loText = sliceSource(source, lo.origin);
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         "BETWEEN with date-only upper bound on a timestamp/datetime column misses times after 00:00:00",
                         {}, {}, DiagnosticSeverity::Warning, "lint.between_trap"};
            d.quickFixes.push_back(QuickFix{
                "fix.rewrite_between_half_open",
                "Rewrite to half-open range (>= AND <)",
                true,
                {TextEdit{e.origin, lhsText + " >= " + loText + " AND " + lhsText + " < '" + *nextDay + "'"}}});
            emit(std::move(d));
          }
        }
      }

      // QSQL061: lint.coalesce_constant_short_circuit
      if (allow("lint.coalesce_constant_short_circuit") &&
          e.kind == ModelExprKind::Call && !e.name.empty() && e.operands.size() >= 2 &&
          validRange(source, e.origin)) {
        const std::string fn = upperFold(e.name.back());
        if (fn == "COALESCE" || fn == "IFNULL" || fn == "NVL") {
          auto isNonNullConst = [&](ExprId id) {
            if (!id || id >= stmt.expressions.size()) return false;
            const auto k = stmt.expressions[id].kind;
            return k == ModelExprKind::Number || k == ModelExprKind::String || k == ModelExprKind::Boolean;
          };
          for (std::size_t k = 0; k + 1 < e.operands.size(); ++k) {
            if (isNonNullConst(e.operands[k])) {
              Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                           fn + " has a non-NULL literal before trailing expressions, short-circuiting them",
                           {}, {}, DiagnosticSeverity::Warning, "lint.coalesce_constant_short_circuit"};
              if (e.operands.size() == 2 && k == 0 && !isNonNullConst(e.operands[1]) &&
                  stmt.expressions[e.operands[1]].kind != ModelExprKind::Null &&
                  validRange(source, stmt.expressions[e.operands[0]].origin) &&
                  validRange(source, stmt.expressions[e.operands[1]].origin)) {
                const auto &a = stmt.expressions[e.operands[0]];
                const auto &b = stmt.expressions[e.operands[1]];
                d.quickFixes.push_back(QuickFix{
                    "fix.swap_coalesce_args",
                    "Swap argument order",
                    true,
                    {TextEdit{a.origin, sliceSource(source, b.origin)},
                     TextEdit{b.origin, sliceSource(source, a.origin)}}});
              }
              emit(std::move(d));
              break;
            }
          }
        }
      }

      // QSQL062: lint.like_without_wildcard
      if (allow("lint.like_without_wildcard") &&
          e.kind == ModelExprKind::Binary && e.operands.size() == 2 &&
          validRange(source, e.origin)) {
        const std::string opUp = upperFold(e.value);
        if (opUp == "LIKE" || opUp == "NOT LIKE" || opUp == "ILIKE" || opUp == "NOT ILIKE") {
          const auto &lhs = stmt.expressions[e.operands[0]];
          const auto &rhs = stmt.expressions[e.operands[1]];
          if (rhs.kind == ModelExprKind::String &&
              rhs.value.find('%') == std::string::npos &&
              rhs.value.find('_') == std::string::npos &&
              (!isSqlServer || rhs.value.find('[') == std::string::npos)) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         "LIKE pattern contains no wildcard characters; prefer '=' or '<>'",
                         {}, {}, DiagnosticSeverity::Hint, "lint.like_without_wildcard"};
            if ((opUp == "LIKE" || opUp == "NOT LIKE") &&
                validRange(source, lhs.origin) && validRange(source, rhs.origin)) {
              if (const auto opRange = findLikeOperatorRange(compilation.tokens, lhs.origin.end, rhs.origin.begin)) {
                d.quickFixes.push_back(QuickFix{
                    "fix.like_to_equals",
                    opUp == "LIKE" ? "Replace LIKE with '='" : "Replace NOT LIKE with '<>'",
                    true,
                    {TextEdit{*opRange, opUp == "LIKE" ? "=" : "<>"}}});
              }
            }
            emit(std::move(d));
          }
        }
      }

      // QSQL063 (binary comparisons)
      if (allow("lint.sqlserver_non_unicode_literal") && isSqlServer &&
          e.kind == ModelExprKind::Binary && e.operands.size() == 2 &&
          (isComparisonOp(e.value) || upperFold(e.value) == "LIKE" || upperFold(e.value) == "NOT LIKE")) {
        const auto &lhs = stmt.expressions[e.operands[0]];
        const auto &rhs = stmt.expressions[e.operands[1]];
        auto tryFlag = [&](const ModelExpression &strExpr, const ModelExpression &other) {
          if (strExpr.kind == ModelExprKind::String && !strExpr.extraOrEmpty().unicodeString &&
              hasNonAscii(strExpr.value) && isNationalType(compilation.model, other.sqlType) &&
              validRange(source, strExpr.origin)) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, strExpr.origin,
                         "Non-ASCII string literal compared with NCHAR/NVARCHAR lacks N'...' prefix",
                         {}, {}, DiagnosticSeverity::Warning, "lint.sqlserver_non_unicode_literal"};
            d.quickFixes.push_back(QuickFix{
                "fix.prefix_unicode_n",
                "Prefix string literal with N",
                true,
                {TextEdit{SourceRange{strExpr.origin.begin, strExpr.origin.begin}, "N"}}});
            emit(std::move(d));
          }
        };
        tryFlag(rhs, lhs);
        tryFlag(lhs, rhs);
      }

      // QSQL067: lint.oracle_to_date_without_format
      if (allow("lint.oracle_to_date_without_format") && isOracleOrDameng &&
          e.kind == ModelExprKind::Call && !e.name.empty() && e.operands.size() == 1 &&
          validRange(source, e.origin) &&
          (asciiSame(e.name.back(), "TO_DATE") || asciiSame(e.name.back(), "TO_TIMESTAMP"))) {
        emit({DiagnosticCode::InvalidQueryShape, e.origin,
              e.name.back() + " called without an explicit format mask depends on session NLS settings",
              {}, {}, DiagnosticSeverity::Warning, "lint.oracle_to_date_without_format"});
      }

      // QSQL081: lint.float_equality_comparison
      if (allow("lint.float_equality_comparison") &&
          e.kind == ModelExprKind::Binary &&
          (e.value == "=" || e.value == "<>" || e.value == "!=") &&
          e.operands.size() == 2 && validRange(source, e.origin)) {
        const auto &lhs = stmt.expressions[e.operands[0]];
        const auto &rhs = stmt.expressions[e.operands[1]];
        if (lhs.kind != ModelExprKind::Null && rhs.kind != ModelExprKind::Null) {
          const auto lf = resolveExprTypeFamily(stmt, compilation.model, e.operands[0]);
          const auto rf = resolveExprTypeFamily(stmt, compilation.model, e.operands[1]);
          if (lf == TypeFamily::Floating || rf == TypeFamily::Floating) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Direct equality/inequality comparison on floating-point values is vulnerable to precision errors",
                  {}, {}, DiagnosticSeverity::Warning, "lint.float_equality_comparison"});
          }
        }
      }

      // QSQL082: lint.duplicate_case_when
      if (allow("lint.duplicate_case_when") && e.kind == ModelExprKind::Case) {
        const bool simple = (e.value == "simple");
        const std::size_t first = simple ? 1 : 0;
        if ((simple || e.value == "searched") &&
            e.operands.size() >= first + 3 &&
            ((e.operands.size() - first) % 2 == 1)) {
          std::unordered_set<std::string> seen;
          for (std::size_t idx = first; idx + 1 < e.operands.size(); idx += 2) {
            const ExprId condId = e.operands[idx];
            if (!condId || condId >= stmt.expressions.size()) continue;
            const auto &cond = stmt.expressions[condId];
            if (!validRange(source, cond.origin)) continue;
            const std::string norm = normalizeWhenText(sliceSource(source, cond.origin));
            if (norm.empty()) continue;
            if (!seen.insert(norm).second) {
              emit({DiagnosticCode::InvalidQueryShape, cond.origin,
                    "Duplicate CASE WHEN condition; this branch is unreachable",
                    {}, {}, DiagnosticSeverity::Warning, "lint.duplicate_case_when"});
            }
          }
        }
      }
    }
  }
}

} // namespace quesail::sql::optimizer
