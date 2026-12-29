// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/dialect_progressive_ir.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_builtin_manifest.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

TargetSugarCapabilities targetSugarCapabilities(compiler::DialectProfile profile) {
  const auto &m = compiler::builtinDialectManifest(profile);
  const auto &spec = compiler::dialectSpecFor(profile);
  const auto &p = compiler::dialectParserTraits(profile);
  const auto &c = compiler::dialectConversionTraits(profile);
  const auto &s = compiler::dialectSemanticTraits(profile);
  TargetSugarCapabilities caps;
  caps.supportsQualify = m.capabilities.conversion.supportsQualify ||
      m.capabilities.parser.supportsQualifyClause || c.supportsQualify ||
      p.supportsQualifyClause || spec.supportsQualify;
  caps.supportsConnectBy = m.capabilities.parser.supportsConnectBy ||
      p.supportsConnectBy || spec.supportsHierarchyClauses || s.validatesHierarchy;
  caps.supportsRecursiveCte = m.capabilities.conversion.supportsRecursiveWith ||
      m.capabilities.parser.supportsRecursiveKeyword ||
      spec.supportsRecursiveKeyword || s.isOracle || s.isSqlServerFamily;
  caps.supportsPivotUnpivot = s.isOracle || s.isSqlServerFamily || s.isSnowflake ||
      s.isSparkSql || s.isGoogleSql || c.isDuckDbAnalytics;
  caps.supportsLateral = m.capabilities.parser.supportsLateral ||
      p.supportsLateral || spec.supportsLateral;
  caps.supportsApply = m.capabilities.parser.supportsApplyOperator || p.supportsApplyOperator;
  caps.supportsDistinctOn = m.capabilities.parser.supportsDistinctOn ||
      p.supportsDistinctOn || spec.supportsDistinctOn;
  caps.supportsArrayJoin = c.isClickHouseAnalytics;
  caps.supportsUnnest = !c.isClickHouseAnalytics &&
      (s.isPostgresFamily || c.isDuckDbAnalytics || s.isTrino || s.isGoogleSql ||
       s.isSnowflake || s.isFlink || s.isH2 || s.isCouchbaseSql ||
       (spec.supportsComplexCollectionTypes && !s.isCassandra && !s.isKsqlDb && !s.isImpala));
  return caps;
}

const char *sugarTransformKindName(SugarTransformKind kind) noexcept {
  switch (kind) {
  case SugarTransformKind::LowerQualifyToWindowFilter: return "LowerQualifyToWindowFilter";
  case SugarTransformKind::LiftWindowFilterToQualify: return "LiftWindowFilterToQualify";
  case SugarTransformKind::LowerConnectByToRecursiveCte: return "LowerConnectByToRecursiveCte";
  case SugarTransformKind::LowerPivotToConditionalAgg: return "LowerPivotToConditionalAgg";
  case SugarTransformKind::LowerUnpivotToUnionAll: return "LowerUnpivotToUnionAll";
  case SugarTransformKind::LowerLateralToApply: return "LowerLateralToApply";
  case SugarTransformKind::LowerApplyToLateral: return "LowerApplyToLateral";
  case SugarTransformKind::LowerDistinctOnToRowNumber: return "LowerDistinctOnToRowNumber";
  case SugarTransformKind::LiftRowNumberToDistinctOn: return "LiftRowNumberToDistinctOn";
  case SugarTransformKind::LowerArrayJoinToUnnest: return "LowerArrayJoinToUnnest";
  case SugarTransformKind::LiftUnnestToArrayJoin: return "LiftUnnestToArrayJoin";
  }
  return "Unknown";
}

namespace {

using compiler::lexer_bridge::BridgeTokenKind;
using compiler::lexer_bridge::iequalsAscii;
using compiler::lexer_bridge::lexForClient;
using compiler::lexer_bridge::toAsciiUpper;
using compiler::lexer_bridge::trimAsciiSpace;
using Span = std::pair<std::size_t, std::size_t>;
constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

struct Tok {
  BridgeTokenKind kind = BridgeTokenKind::Symbol;
  std::size_t begin = 0, end = 0;
  std::string text, upper;
};
struct TextEdit { std::size_t begin = 0, end = 0; std::string replacement; };

std::vector<Tok> tokenize(std::string_view sql, compiler::DialectProfile profile) {
  const auto res = lexForClient(sql, profile);
  std::vector<Tok> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == BridgeTokenKind::Comment) continue;
    Tok tk{t.kind, t.begin, t.end, std::string(sql.substr(t.begin, t.end - t.begin)), {}};
    if (t.kind == BridgeTokenKind::Word) tk.upper = toAsciiUpper(tk.text);
    out.push_back(std::move(tk));
  }
  return out;
}

inline bool isKw(const Tok &t, std::string_view kw) noexcept { return t.kind == BridgeTokenKind::Word && t.upper == kw; }
inline bool isSym(const Tok &t, std::string_view s) noexcept { return t.kind == BridgeTokenKind::Symbol && t.text == s; }
inline bool isIdent(const Tok &t) noexcept { return t.kind == BridgeTokenKind::Word || t.kind == BridgeTokenKind::Identifier; }
inline bool sameIdent(const Tok &t, std::string_view n) noexcept {
  return t.kind == BridgeTokenKind::Word ? iequalsAscii(t.text, n) : (t.kind == BridgeTokenKind::Identifier && t.text == n);
}
inline bool isJoinKw(const Tok &t) noexcept {
  return isKw(t, "JOIN") || isKw(t, "CROSS") || isKw(t, "LEFT") || isKw(t, "RIGHT") ||
         isKw(t, "INNER") || isKw(t, "FULL") || isKw(t, "OUTER") || isKw(t, "NATURAL");
}
inline std::string asKw(const compiler::DialectSpec &spec) { return spec.supportsAsOnDerivedTable ? " AS " : " "; }
inline std::string trueExpr(const compiler::DialectSpec &spec) { return spec.supportsBooleanLiterals ? "TRUE" : "1 = 1"; }

std::string stripQuotes(std::string_view s) {
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '`' && s.back() == '`') ||
      (s.front() == '[' && s.back() == ']') || (s.front() == '\'' && s.back() == '\''))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}
std::string quoteStr(std::string_view raw) {
  std::string out = "'";
  for (char c : raw) { out += (c == '\'') ? "''" : std::string(1, c); }
  return out + "'";
}
std::string join(const std::vector<std::string> &v, std::string_view sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) { if (i) out += sep; out += v[i]; }
  return out;
}
std::size_t matchParen(const std::vector<Tok> &toks, std::size_t open) noexcept {
  if (open >= toks.size() || !isSym(toks[open], "(")) return kNpos;
  int d = 0;
  for (std::size_t i = open; i < toks.size(); ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && --d == 0) return i;
  }
  return kNpos;
}
std::string slice(std::string_view sql, const std::vector<Tok> &toks, std::size_t s, std::size_t e) {
  if (s >= e || e > toks.size()) return "";
  return std::string(trimAsciiSpace(sql.substr(toks[s].begin, toks[e - 1].end - toks[s].begin)));
}
std::string applyEdits(std::string_view sql, std::vector<TextEdit> edits) {
  if (edits.empty()) return std::string(sql);
  std::sort(edits.begin(), edits.end(), [](const TextEdit &a, const TextEdit &b) {
    return a.begin != b.begin ? a.begin > b.begin : a.end > b.end;
  });
  std::string out(sql);
  std::size_t last = out.size();
  for (const auto &e : edits) {
    if (e.begin <= e.end && e.end <= last) { out.replace(e.begin, e.end - e.begin, e.replacement); last = e.begin; }
  }
  return out;
}
std::string sliceAfterEdits(std::string_view sql, const std::vector<Tok> &toks, std::size_t s, std::size_t e, std::vector<TextEdit> edits) {
  if (edits.empty()) return slice(sql, toks, s, e);
  const std::string sub = applyEdits(sql, std::move(edits));
  const std::ptrdiff_t delta = static_cast<std::ptrdiff_t>(sub.size()) - static_cast<std::ptrdiff_t>(sql.size());
  const std::size_t b = toks[s].begin;
  const std::size_t adj = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(toks[e - 1].end) + delta);
  return (b <= adj && adj <= sub.size()) ? std::string(trimAsciiSpace(std::string_view(sub).substr(b, adj - b))) : sub;
}
std::vector<Span> splitComma(const std::vector<Tok> &toks, std::size_t s, std::size_t e) {
  std::vector<Span> out;
  std::size_t cur = s; int d = 0;
  for (std::size_t i = s; i < e; ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && isSym(toks[i], ",")) { if (i > cur) out.push_back({cur, i}); cur = i + 1; }
  }
  if (e > cur) out.push_back({cur, e});
  return out;
}
std::size_t findKw(const std::vector<Tok> &toks, std::size_t s, std::size_t e, std::string_view kw) noexcept {
  int d = 0;
  for (std::size_t i = s; i < e; ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && isKw(toks[i], kw)) return i;
  }
  return kNpos;
}
bool hasSetOp(const std::vector<Tok> &toks, std::size_t s, std::size_t e) noexcept {
  return findKw(toks, s, e, "UNION") != kNpos || findKw(toks, s, e, "INTERSECT") != kNpos ||
         findKw(toks, s, e, "EXCEPT") != kNpos || findKw(toks, s, e, "MINUS") != kNpos;
}
std::pair<std::string, std::string> splitSemi(std::string_view sql) {
  std::size_t e = sql.size();
  while (e > 0 && compiler::lexer_bridge::isAsciiSpace(static_cast<unsigned char>(sql[e - 1]))) --e;
  return (e > 0 && sql[e - 1] == ';') ? std::make_pair(std::string(sql.substr(0, e - 1)), std::string(sql.substr(e - 1)))
                                      : std::make_pair(std::string(sql), std::string{});
}
bool isClauseStart(const std::vector<Tok> &toks, std::size_t i, std::size_t e) noexcept {
  if (i >= e) return false;
  if (isKw(toks[i], "FROM") || isKw(toks[i], "WHERE") || isKw(toks[i], "HAVING") || isKw(toks[i], "QUALIFY") ||
      isKw(toks[i], "WINDOW") || isKw(toks[i], "LIMIT") || isKw(toks[i], "OFFSET") || isKw(toks[i], "FETCH") ||
      isKw(toks[i], "SETTINGS") || isKw(toks[i], "PREWHERE") || isKw(toks[i], "UNION") ||
      isKw(toks[i], "INTERSECT") || isKw(toks[i], "EXCEPT") || isKw(toks[i], "MINUS") || isKw(toks[i], "INTO"))
    return true;
  if (i + 1 < e && ((isKw(toks[i], "GROUP") && isKw(toks[i + 1], "BY")) ||
      (isKw(toks[i], "ORDER") && isKw(toks[i + 1], "BY")) ||
      (isKw(toks[i], "START") && isKw(toks[i + 1], "WITH")) ||
      (isKw(toks[i], "CONNECT") && isKw(toks[i + 1], "BY"))))
    return true;
  return i + 2 < e && isKw(toks[i], "ORDER") && isKw(toks[i + 1], "SIBLINGS") && isKw(toks[i + 2], "BY");
}
std::size_t nextClause(const std::vector<Tok> &toks, std::size_t s, std::size_t e) noexcept {
  int d = 0;
  for (std::size_t i = s; i < e; ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && isClauseStart(toks, i, e)) return i;
  }
  return e;
}
std::size_t findOrderOrLimit(const std::vector<Tok> &toks, std::size_t s, std::size_t e) noexcept {
  int d = 0;
  for (std::size_t i = s; i < e; ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && ((isKw(toks[i], "ORDER") && i + 1 < e && isKw(toks[i + 1], "BY")) ||
        isKw(toks[i], "LIMIT") || isKw(toks[i], "OFFSET") || isKw(toks[i], "FETCH") || isKw(toks[i], "SETTINGS")))
      return i;
  }
  return e;
}
std::size_t skipOptionalAlias(const std::vector<Tok> &toks, std::size_t i, std::string *aliasOut = nullptr) {
  if (i + 1 < toks.size() && isKw(toks[i], "AS") && isIdent(toks[i + 1])) {
    if (aliasOut) *aliasOut = toks[i + 1].text;
    return i + 2;
  }
  if (i < toks.size() && isIdent(toks[i]) && !isClauseStart(toks, i, toks.size()) &&
      !isKw(toks[i], "ON") && !isKw(toks[i], "USING") && !isKw(toks[i], "LATERAL") && !isJoinKw(toks[i])) {
    if (aliasOut) *aliasOut = toks[i].text;
    return i + 1;
  }
  return i;
}
std::size_t findOnEnd(const std::vector<Tok> &toks, std::size_t afterOn) noexcept {
  std::size_t i = afterOn; int d = 0;
  while (i < toks.size()) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")")) { if (d == 0) break; --d; }
    else if (d == 0 && (isClauseStart(toks, i, toks.size()) || isSym(toks[i], ",") || isSym(toks[i], ";") || isJoinKw(toks[i]))) break;
    ++i;
  }
  return i;
}
bool isTrivialTrue(const std::vector<Tok> &toks, std::size_t s, std::size_t e) noexcept {
  return (e - s == 1 && isKw(toks[s], "TRUE")) ||
         (e - s == 3 && toks[s].kind == BridgeTokenKind::Number && isSym(toks[s + 1], "=") &&
          toks[s + 2].kind == BridgeTokenKind::Number && toks[s].text == toks[s + 2].text);
}
std::optional<Span> findWindowCall(const std::vector<Tok> &toks, std::size_t s, std::size_t e) noexcept {
  int d = 0;
  for (std::size_t i = s; i < e; ++i) {
    if (isSym(toks[i], "(")) { ++d; continue; }
    if (isSym(toks[i], ")")) { if (d > 0) --d; continue; }
    if (d == 0 && toks[i].kind == BridgeTokenKind::Word && i + 1 < e && isSym(toks[i + 1], "(")) {
      const std::size_t argClose = matchParen(toks, i + 1);
      if (argClose != kNpos && argClose + 2 < e && isKw(toks[argClose + 1], "OVER") && isSym(toks[argClose + 2], "(")) {
        const std::size_t ovClose = matchParen(toks, argClose + 2);
        if (ovClose != kNpos && ovClose < e) return Span{i, ovClose + 1};
      }
    }
  }
  return std::nullopt;
}
bool hasWildcard(const std::vector<Tok> &toks, const std::vector<Span> &items) noexcept {
  for (const auto &it : items) {
    if (it.second > it.first && isSym(toks[it.second - 1], "*") &&
        (it.second - it.first == 1 || isSym(toks[it.second - 2], ".")))
      return true;
  }
  return false;
}
std::optional<std::string> outputName(const std::vector<Tok> &toks, std::size_t s, std::size_t e) {
  if (s >= e) return std::nullopt;
  if (e - s == 1 && isIdent(toks[s])) return toks[s].text;
  if (e - s >= 3 && isKw(toks[e - 2], "AS") && isIdent(toks[e - 1])) return toks[e - 1].text;
  if (e - s >= 3 && isSym(toks[e - 2], ".") && isIdent(toks[e - 1])) return toks[e - 1].text;
  if (e - s >= 2 && isIdent(toks[e - 1])) {
    const auto &p = toks[e - 2];
    if ((p.kind == BridgeTokenKind::Number || p.kind == BridgeTokenKind::String || isSym(p, ")") || isIdent(p)) &&
        !isKw(p, "AND") && !isKw(p, "OR") && !isKw(p, "NOT") && !isKw(p, "THEN") &&
        !isKw(p, "ELSE") && !isKw(p, "END") && !isKw(p, "ASC") && !isKw(p, "DESC"))
      return toks[e - 1].text;
  }
  return std::nullopt;
}
bool extractOutputNames(const std::vector<Tok> &toks, const std::vector<Span> &items, std::vector<std::string> &out) {
  if (hasWildcard(toks, items)) return false;
  for (const auto &it : items) {
    auto nm = outputName(toks, it.first, it.second);
    if (!nm) return false;
    out.push_back(*nm);
  }
  return !out.empty();
}
bool hasAliasRef(const std::vector<Tok> &toks, std::size_t s, std::size_t e, std::string_view alias) noexcept {
  for (std::size_t i = s; i < e; ++i) {
    if (!isIdent(toks[i])) continue;
    if (i > s && isSym(toks[i - 1], ".")) { if (sameIdent(toks[i], alias)) return true; continue; }
    if (i + 1 < e && isSym(toks[i + 1], ".")) continue;
    if (sameIdent(toks[i], alias)) return true;
  }
  return false;
}
struct SubqueryWrapper {
  std::size_t outerFrom = 0, inStart = 0, inEnd = 0, inFrom = 0, whereIdx = 0, tailIdx = 0;
  std::string alias;
  bool outerWildcard = false;
  std::vector<std::string> outerNames;
};
std::optional<SubqueryWrapper> parseWrapper(const std::vector<Tok> &toks) {
  if (toks.empty() || !isKw(toks[0], "SELECT") || hasSetOp(toks, 0, toks.size())) return std::nullopt;
  SubqueryWrapper w;
  w.outerFrom = findKw(toks, 0, toks.size(), "FROM");
  if (w.outerFrom == kNpos || w.outerFrom + 1 >= toks.size() || !isSym(toks[w.outerFrom + 1], "(")) return std::nullopt;
  const std::size_t close = matchParen(toks, w.outerFrom + 1);
  if (close == kNpos) return std::nullopt;
  const std::size_t idx = skipOptionalAlias(toks, close + 1, &w.alias);
  if (idx >= toks.size() || !isKw(toks[idx], "WHERE")) return std::nullopt;
  w.whereIdx = idx; w.tailIdx = nextClause(toks, idx + 1, toks.size());
  w.inStart = w.outerFrom + 2; w.inEnd = close;
  if (w.whereIdx + 1 >= w.tailIdx || w.inStart >= w.inEnd || !isKw(toks[w.inStart], "SELECT") ||
      hasSetOp(toks, w.inStart, w.inEnd) || findKw(toks, w.inStart, w.inEnd, "QUALIFY") != kNpos ||
      findKw(toks, w.inStart, w.inEnd, "LIMIT") != kNpos || findKw(toks, w.inStart, w.inEnd, "OFFSET") != kNpos ||
      findKw(toks, w.inStart, w.inEnd, "FETCH") != kNpos)
    return std::nullopt;
  w.inFrom = findKw(toks, w.inStart, w.inEnd, "FROM");
  if (w.inFrom == kNpos || w.inFrom <= w.inStart + 1) return std::nullopt;
  const auto outerItems = splitComma(toks, 1, w.outerFrom);
  w.outerWildcard = hasWildcard(toks, outerItems);
  if (!w.outerWildcard && !extractOutputNames(toks, outerItems, w.outerNames)) return std::nullopt;
  return w;
}
std::string qualifyRefs(std::string_view sql, const std::vector<Tok> &toks,
                        std::size_t s, std::size_t e, std::string_view prefix) {
  std::vector<TextEdit> edits;
  for (std::size_t i = s; i < e; ++i) {
    if (!isIdent(toks[i]) || (i > s && isSym(toks[i - 1], ".")) ||
        (i + 1 < e && (isSym(toks[i + 1], ".") || isSym(toks[i + 1], "(")))) continue;
    if (toks[i].kind == BridgeTokenKind::Word) {
      const std::string &u = toks[i].upper;
      if (u == "AND" || u == "OR" || u == "NOT" || u == "NULL" || u == "IS" || u == "TRUE" ||
          u == "FALSE" || u == "AS" || u == "CASE" || u == "WHEN" || u == "THEN" || u == "ELSE" ||
          u == "END" || u == "PRIOR" || u == "LEVEL" || u == "IN" || u == "LIKE" || u == "BETWEEN") continue;
    }
    edits.push_back({toks[i].begin, toks[i].end, std::string(prefix) + "." + toks[i].text});
  }
  return sliceAfterEdits(sql, toks, s, e, std::move(edits));
}

// 1A. QUALIFY -> window-filter subquery
bool lowerQualify(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                  std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  if (toks.empty() || !isKw(toks[0], "SELECT") || hasSetOp(toks, 0, toks.size())) return false;
  const std::size_t qIdx = findKw(toks, 0, toks.size(), "QUALIFY");
  const std::size_t fromIdx = qIdx == kNpos ? kNpos : findKw(toks, 0, qIdx, "FROM");
  if (qIdx == kNpos || fromIdx == kNpos || fromIdx <= 1) return false;
  const std::size_t tailIdx = nextClause(toks, qIdx + 1, toks.size());
  if (qIdx + 1 >= tailIdx) return false;

  std::size_t selStart = (1 < fromIdx && isKw(toks[1], "DISTINCT")) ? 2 : 1;
  std::vector<std::string> outerCols;
  const bool allNamed = extractOutputNames(toks, splitComma(toks, selStart, fromIdx), outerCols);

  std::vector<std::string> extraWins;
  std::vector<TextEdit> edits;
  std::size_t scan = qIdx + 1; int seq = 0;
  while (auto wc = findWindowCall(toks, scan, tailIdx)) {
    const std::string alias = (++seq == 1) ? "__rn" : "__rn" + std::to_string(seq);
    extraWins.push_back(slice(body, toks, wc->first, wc->second) + " AS " + alias);
    edits.push_back({toks[wc->first].begin, toks[wc->second - 1].end, alias});
    scan = wc->second;
  }
  const std::string cond = sliceAfterEdits(body, toks, qIdx + 1, tailIdx, std::move(edits));
  std::string innerSel = slice(body, toks, 0, fromIdx);
  if (!extraWins.empty()) innerSel += ", " + join(extraWins, ", ");
  const std::string outerProj = allNamed ? join(outerCols, ", ") : "*";
  if (!extraWins.empty() && outerProj == "*")
    notes.push_back("QUALIFY lowered with synthetic window column exposed under SELECT *");
  const std::string tail = tailIdx < toks.size() ? " " + slice(body, toks, tailIdx, toks.size()) : "";
  sql = "SELECT " + outerProj + " FROM (" + innerSel + " " + slice(body, toks, fromIdx, qIdx) + ")" +
        asKw(tgtSpec) + "__q WHERE " + cond + tail + semi;
  applied.push_back(SugarTransformKind::LowerQualifyToWindowFilter);
  return true;
}

// 1B. Window-filter subquery -> QUALIFY
bool liftWindowFilterToQualify(std::string &sql, compiler::DialectProfile src,
                               std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  auto w = parseWrapper(toks);
  if (!w || findKw(toks, w->whereIdx + 1, w->tailIdx, "SELECT") != kNpos) return false;

  struct WinInfo { std::string alias, expr; bool keep = true; };
  std::vector<WinInfo> wins;
  std::vector<std::string> kept;
  for (const auto &it : splitComma(toks, w->inStart + 1, w->inFrom)) {
    const auto wc = findWindowCall(toks, it.first, it.second);
    const auto nm = outputName(toks, it.first, it.second);
    const bool inOut = w->outerWildcard || (nm && std::any_of(w->outerNames.begin(), w->outerNames.end(),
        [&](const std::string &o) { return iequalsAscii(o, *nm); }));
    if (wc && nm) wins.push_back({*nm, slice(body, toks, wc->first, wc->second), inOut});
    if (inOut) kept.push_back(slice(body, toks, it.first, it.second));
  }
  if (wins.empty() || kept.empty()) return false;

  bool refsWin = false;
  std::vector<std::pair<std::string, std::string>> inlineMap;
  for (const auto &wi : wins) {
    if (hasAliasRef(toks, w->whereIdx + 1, w->tailIdx, wi.alias)) {
      refsWin = true;
      if (!wi.keep) inlineMap.push_back({wi.alias, wi.expr});
    }
  }
  if (!refsWin) return false;

  std::vector<TextEdit> edits;
  for (std::size_t i = w->whereIdx + 1; i < w->tailIdx; ++i) {
    if (!w->alias.empty() && i + 2 < w->tailIdx && sameIdent(toks[i], w->alias) &&
        isSym(toks[i + 1], ".") && isIdent(toks[i + 2])) {
      std::string col = toks[i + 2].text;
      for (const auto &kv : inlineMap) if (iequalsAscii(kv.first, col)) { col = kv.second; break; }
      edits.push_back({toks[i].begin, toks[i + 2].end, col});
      i += 2;
    } else if (isIdent(toks[i]) && !(i > w->whereIdx + 1 && isSym(toks[i - 1], ".")) &&
               !(i + 1 < w->tailIdx && isSym(toks[i + 1], "."))) {
      for (const auto &kv : inlineMap) {
        if (iequalsAscii(kv.first, toks[i].text)) { edits.push_back({toks[i].begin, toks[i].end, kv.second}); break; }
      }
    }
  }
  const std::string qCond = sliceAfterEdits(body, toks, w->whereIdx + 1, w->tailIdx, std::move(edits));
  const std::string tail = w->tailIdx < toks.size() ? " " + slice(body, toks, w->tailIdx, toks.size()) : "";
  sql = "SELECT " + join(kept, ", ") + " " + slice(body, toks, w->inFrom, w->inEnd) +
        " QUALIFY " + qCond + tail + semi;
  applied.push_back(SugarTransformKind::LiftWindowFilterToQualify);
  if (!inlineMap.empty()) notes.push_back("Lifted synthetic window filter alias inline into QUALIFY predicate");
  return true;
}

// 2. CONNECT BY [START WITH] PRIOR ... -> WITH [RECURSIVE] CTE
bool lowerConnectBy(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                    std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  if (toks.empty() || !isKw(toks[0], "SELECT")) return false;
  const std::size_t fromIdx = findKw(toks, 0, toks.size(), "FROM");
  if (fromIdx == kNpos || fromIdx <= 1) return false;

  std::size_t cbIdx = kNpos, swIdx = kNpos; int d = 0;
  for (std::size_t i = fromIdx; i < toks.size(); ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && i + 1 < toks.size()) {
      if (isKw(toks[i], "CONNECT") && isKw(toks[i + 1], "BY")) cbIdx = i;
      else if (isKw(toks[i], "START") && isKw(toks[i + 1], "WITH")) swIdx = i;
    }
  }
  if (cbIdx == kNpos) return false;
  const std::size_t whereIdx = findKw(toks, fromIdx, std::min(cbIdx, swIdx), "WHERE");
  const std::size_t fromEnd = std::min({whereIdx, swIdx, cbIdx});
  const std::string startCond = swIdx == kNpos ? "" : slice(body, toks, swIdx + 2, nextClause(toks, swIdx + 2, toks.size()));
  const std::string baseWhere = whereIdx == kNpos ? "" : slice(body, toks, whereIdx + 1, nextClause(toks, whereIdx + 1, toks.size()));

  std::size_t cbStart = cbIdx + 2;
  const bool noCycle = cbStart < toks.size() && isKw(toks[cbStart], "NOCYCLE");
  if (noCycle) ++cbStart;
  const std::size_t cbEnd = nextClause(toks, cbStart, toks.size());
  if (cbStart >= cbEnd) return false;

  std::vector<Span> conjuncts;
  std::size_t cs = cbStart; d = 0;
  for (std::size_t i = cbStart; i < cbEnd; ++i) {
    if (isSym(toks[i], "(")) ++d;
    else if (isSym(toks[i], ")") && d > 0) --d;
    else if (d == 0 && isKw(toks[i], "AND")) { conjuncts.push_back({cs, i}); cs = i + 1; }
  }
  conjuncts.push_back({cs, cbEnd});

  std::string jParent, jChild;
  std::vector<std::string> extra;
  for (const auto &c : conjuncts) {
    std::size_t eq = kNpos; int ed = 0;
    for (std::size_t i = c.first; i < c.second; ++i) {
      if (isSym(toks[i], "(")) ++ed;
      else if (isSym(toks[i], ")") && ed > 0) --ed;
      else if (ed == 0 && isSym(toks[i], "=")) { eq = i; break; }
    }
    if (eq != kNpos && jParent.empty()) {
      const std::size_t lp = findKw(toks, c.first, eq, "PRIOR");
      const std::size_t rp = findKw(toks, eq + 1, c.second, "PRIOR");
      if (lp != kNpos && lp + 1 < eq) {
        jParent = qualifyRefs(body, toks, lp + 1, eq, "__p");
        jChild = qualifyRefs(body, toks, eq + 1, c.second, "__c");
        continue;
      }
      if (rp != kNpos && rp + 1 < c.second) {
        jParent = qualifyRefs(body, toks, rp + 1, c.second, "__p");
        jChild = qualifyRefs(body, toks, c.first, eq, "__c");
        continue;
      }
    }
    extra.push_back(qualifyRefs(body, toks, c.first, c.second, "__c"));
  }
  if (jParent.empty() || jChild.empty()) {
    notes.push_back("CONNECT BY lacks simple PRIOR parent = child predicate; skipped");
    return false;
  }

  std::vector<std::string> anchor, rec;
  for (const auto &it : splitComma(toks, 1, fromIdx)) {
    if (isKw(toks[it.first], "LEVEL") && (it.second - it.first == 1 ||
        isKw(toks[it.first + 1], "AS") || isIdent(toks[it.first + 1]))) {
      const std::string al = (it.second - it.first == 1) ? "level" : toks[it.second - 1].text;
      anchor.push_back("1 AS " + al);
      rec.push_back("__p." + al + " + 1 AS " + al);
    } else {
      anchor.push_back(slice(body, toks, it.first, it.second));
      rec.push_back((it.second - it.first == 1 && isSym(toks[it.first], "*"))
          ? "__c.*" : qualifyRefs(body, toks, it.first, it.second, "__c"));
    }
  }
  const std::string srcTxt = slice(body, toks, fromIdx + 1, fromEnd);
  std::string aWhere = (!startCond.empty() && !baseWhere.empty()) ? " WHERE (" + startCond + ") AND (" + baseWhere + ")"
      : !startCond.empty() ? " WHERE " + startCond : !baseWhere.empty() ? " WHERE " + baseWhere : "";
  std::string rWhere = extra.empty() ? "" : " WHERE " + join(extra, " AND ");
  std::string ord;
  if (cbEnd + 2 < toks.size() && isKw(toks[cbEnd], "ORDER") && isKw(toks[cbEnd + 1], "SIBLINGS") && isKw(toks[cbEnd + 2], "BY")) {
    const std::size_t oEnd = nextClause(toks, cbEnd + 3, toks.size());
    ord = " ORDER BY " + slice(body, toks, cbEnd + 3, oEnd) + (oEnd < toks.size() ? " " + slice(body, toks, oEnd, toks.size()) : "");
    notes.push_back("ORDER SIBLINGS BY lowered to flat ORDER BY");
  } else if (cbEnd < toks.size()) ord = " " + slice(body, toks, cbEnd, toks.size());
  if (noCycle) notes.push_back("CONNECT BY NOCYCLE cycle guard omitted in lowered recursive CTE");

  const std::string ak = asKw(tgtSpec);
  sql = std::string(tgtSpec.supportsRecursiveKeyword ? "WITH RECURSIVE " : "WITH ") + "__hier AS (SELECT " +
        join(anchor, ", ") + " FROM " + srcTxt + aWhere + " UNION ALL SELECT " + join(rec, ", ") +
        " FROM " + srcTxt + ak + "__c JOIN __hier" + ak + "__p ON " + jChild + " = " + jParent +
        rWhere + ") SELECT * FROM __hier" + ord + semi;
  applied.push_back(SugarTransformKind::LowerConnectByToRecursiveCte);
  return true;
}

// 3A. PIVOT -> conditional aggregation
std::string sanitizeAlias(std::string_view lit) {
  std::string out;
  for (char c : stripQuotes(lit)) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') out += c;
    else if (!out.empty() && out.back() != '_') out += '_';
  }
  if (out.empty()) return "pivot_col";
  return (out[0] >= '0' && out[0] <= '9') ? "p_" + out : out;
}

bool lowerPivot(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  if (toks.empty() || !isKw(toks[0], "SELECT")) return false;
  const std::size_t fromIdx = findKw(toks, 0, toks.size(), "FROM");
  const std::size_t pvIdx = fromIdx == kNpos ? kNpos : findKw(toks, fromIdx, toks.size(), "PIVOT");
  if (fromIdx == kNpos || pvIdx == kNpos || pvIdx + 1 >= toks.size() || !isSym(toks[pvIdx + 1], "(")) return false;
  const std::size_t pClose = matchParen(toks, pvIdx + 1);
  if (pClose == kNpos) return false;
  const std::size_t pStart = pvIdx + 2;
  const std::size_t forIdx = findKw(toks, pStart, pClose, "FOR");
  const std::size_t inIdx = forIdx == kNpos ? kNpos : findKw(toks, forIdx + 1, pClose, "IN");
  if (forIdx == kNpos || inIdx == kNpos || inIdx + 1 >= pClose || !isSym(toks[inIdx + 1], "(")) return false;
  const std::size_t inClose = matchParen(toks, inIdx + 1);
  const std::size_t aggClose = (pStart + 2 < forIdx && isSym(toks[pStart + 1], "(")) ? matchParen(toks, pStart + 1) : kNpos;
  if (inClose == kNpos || inClose >= pClose || aggClose == kNpos || aggClose >= forIdx) return false;

  const std::string aggFn = toks[pStart].upper;
  std::string aggArg = slice(body, toks, pStart + 2, aggClose);
  if (aggArg == "*") aggArg = "1";
  const std::string pvCol = slice(body, toks, forIdx + 1, inIdx);
  const auto inItems = splitComma(toks, inIdx + 2, inClose);
  if (inItems.empty()) return false;

  std::vector<std::string> condAggs, pvAliases;
  for (const auto &it : inItems) {
    const std::size_t asIdx = findKw(toks, it.first, it.second, "AS");
    std::string val, al;
    if (asIdx != kNpos && asIdx + 1 < it.second) { val = slice(body, toks, it.first, asIdx); al = toks[asIdx + 1].text; }
    else if (it.second - it.first >= 2 && isIdent(toks[it.second - 1])) { val = slice(body, toks, it.first, it.second - 1); al = toks[it.second - 1].text; }
    else { val = slice(body, toks, it.first, it.second); al = sanitizeAlias(val); }
    pvAliases.push_back(al);
    condAggs.push_back(aggFn + "(CASE WHEN " + pvCol + " = " + val + " THEN " + aggArg + " END) AS " + al);
  }
  const std::size_t tailStart = skipOptionalAlias(toks, pClose + 1);
  const std::string srcTxt = slice(body, toks, fromIdx + 1, pvIdx);
  std::vector<std::string> grpCols;
  const auto outItems = splitComma(toks, 1, fromIdx);
  if (!hasWildcard(toks, outItems)) {
    for (const auto &it : outItems) {
      if (auto nm = outputName(toks, it.first, it.second))
        if (std::none_of(pvAliases.begin(), pvAliases.end(), [&](const std::string &a) { return iequalsAscii(a, *nm); }))
          grpCols.push_back(*nm);
    }
  } else if (isSym(toks[fromIdx + 1], "(")) {
    const std::size_t sClose = matchParen(toks, fromIdx + 1);
    const std::size_t sFrom = sClose == kNpos ? kNpos : findKw(toks, fromIdx + 2, sClose, "FROM");
    if (sFrom != kNpos) {
      for (const auto &it : splitComma(toks, fromIdx + 2, sFrom))
        if (auto nm = outputName(toks, it.first, it.second))
          if (!iequalsAscii(*nm, pvCol) && !iequalsAscii(*nm, aggArg)) grpCols.push_back(*nm);
    }
  } else notes.push_back("PIVOT with SELECT * on base table aggregated without inferred GROUP BY columns");

  const std::string proj = (grpCols.empty() ? "" : join(grpCols, ", ") + ", ") + join(condAggs, ", ");
  const std::string grp = grpCols.empty() ? "" : " GROUP BY " + join(grpCols, ", ");
  const std::string tail = tailStart < toks.size() ? " " + slice(body, toks, tailStart, toks.size()) : "";
  const bool wrap = tailStart < toks.size() && findKw(toks, tailStart, toks.size(), "WHERE") != kNpos;
  sql = wrap ? "SELECT * FROM (SELECT " + proj + " FROM " + srcTxt + grp + ")" + asKw(tgtSpec) + "__pv" + tail + semi
             : "SELECT " + proj + " FROM " + srcTxt + grp + tail + semi;
  applied.push_back(SugarTransformKind::LowerPivotToConditionalAgg);
  return true;
}

// 3B. UNPIVOT -> UNION ALL
bool lowerUnpivot(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                  std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  if (toks.empty() || !isKw(toks[0], "SELECT")) return false;
  const std::size_t fromIdx = findKw(toks, 0, toks.size(), "FROM");
  const std::size_t uIdx = fromIdx == kNpos ? kNpos : findKw(toks, fromIdx, toks.size(), "UNPIVOT");
  if (fromIdx == kNpos || uIdx == kNpos) return false;
  bool incNulls = false; std::size_t open = uIdx + 1;
  if (open + 1 < toks.size() && isKw(toks[open + 1], "NULLS")) {
    if (isKw(toks[open], "INCLUDE")) { incNulls = true; open += 2; }
    else if (isKw(toks[open], "EXCLUDE")) { open += 2; }
  }
  const std::size_t uClose = (open < toks.size() && isSym(toks[open], "(")) ? matchParen(toks, open) : kNpos;
  if (uClose == kNpos) return false;
  const std::size_t forIdx = findKw(toks, open + 1, uClose, "FOR");
  const std::size_t inIdx = forIdx == kNpos ? kNpos : findKw(toks, forIdx + 1, uClose, "IN");
  const std::size_t inClose = (inIdx != kNpos && inIdx + 1 < uClose) ? matchParen(toks, inIdx + 1) : kNpos;
  if (inClose == kNpos || inClose >= uClose) return false;

  const std::string valCol = slice(body, toks, open + 1, forIdx), keyCol = slice(body, toks, forIdx + 1, inIdx);
  const auto inItems = splitComma(toks, inIdx + 2, inClose);
  if (inItems.empty()) return false;
  std::vector<std::pair<std::string, std::string>> items;
  for (const auto &it : inItems) {
    const std::size_t asIdx = findKw(toks, it.first, it.second, "AS");
    if (asIdx != kNpos && asIdx + 1 < it.second) {
      const std::string raw = slice(body, toks, asIdx + 1, it.second);
      items.push_back({slice(body, toks, it.first, asIdx),
                       toks[asIdx + 1].kind == BridgeTokenKind::String ? raw : quoteStr(stripQuotes(raw))});
    } else {
      const std::string sc = slice(body, toks, it.first, it.second);
      items.push_back({sc, quoteStr(stripQuotes(sc))});
    }
  }
  const std::size_t tailStart = skipOptionalAlias(toks, uClose + 1);
  const std::string srcTxt = slice(body, toks, fromIdx + 1, uIdx);
  std::vector<std::string> idCols;
  const auto outItems = splitComma(toks, 1, fromIdx);
  if (!hasWildcard(toks, outItems)) {
    for (const auto &it : outItems)
      if (auto nm = outputName(toks, it.first, it.second))
        if (!iequalsAscii(*nm, valCol) && !iequalsAscii(*nm, keyCol)) idCols.push_back(*nm);
  } else if (isSym(toks[fromIdx + 1], "(")) {
    const std::size_t sClose = matchParen(toks, fromIdx + 1);
    const std::size_t sFrom = sClose == kNpos ? kNpos : findKw(toks, fromIdx + 2, sClose, "FROM");
    if (sFrom != kNpos) {
      for (const auto &it : splitComma(toks, fromIdx + 2, sFrom))
        if (auto nm = outputName(toks, it.first, it.second))
          if (std::none_of(items.begin(), items.end(), [&](const auto &u) { return iequalsAscii(stripQuotes(u.first), stripQuotes(*nm)); }))
            idCols.push_back(*nm);
    }
  } else notes.push_back("UNPIVOT with SELECT * on base table emitted only key/value columns");

  std::vector<std::string> branches;
  for (const auto &ui : items) {
    branches.push_back("SELECT " + (idCols.empty() ? "" : join(idCols, ", ") + ", ") +
                       ui.second + " AS " + keyCol + ", " + ui.first + " AS " + valCol +
                       " FROM " + srcTxt + (incNulls ? "" : " WHERE " + ui.first + " IS NOT NULL"));
  }
  const std::string unionSql = join(branches, " UNION ALL ");
  sql = (tailStart < toks.size())
      ? "SELECT " + slice(body, toks, 1, fromIdx) + " FROM (" + unionSql + ")" + asKw(tgtSpec) + "__u " +
        slice(body, toks, tailStart, toks.size()) + semi
      : unionSql + semi;
  applied.push_back(SugarTransformKind::LowerUnpivotToUnionAll);
  return true;
}

// 4A/4B. LATERAL <-> CROSS APPLY / OUTER APPLY
std::size_t skipTableSrc(const std::vector<Tok> &toks, std::size_t i) noexcept {
  if (i >= toks.size()) return kNpos;
  if (isSym(toks[i], "(")) { const std::size_t c = matchParen(toks, i); if (c == kNpos) return kNpos; i = c + 1; }
  else if (isIdent(toks[i])) {
    while (i + 2 < toks.size() && isSym(toks[i + 1], ".") && isIdent(toks[i + 2])) i += 2;
    if (i + 1 >= toks.size() || !isSym(toks[i + 1], "(")) return kNpos;
    const std::size_t c = matchParen(toks, i + 1);
    if (c == kNpos) return kNpos;
    i = c + 1;
  } else return kNpos;
  i = skipOptionalAlias(toks, i);
  if (i < toks.size() && isSym(toks[i], "(")) { const std::size_t c = matchParen(toks, i); if (c != kNpos) i = c + 1; }
  return i;
}
bool lowerLateralToApply(std::string &sql, compiler::DialectProfile src,
                         std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  const auto toks = tokenize(sql, src);
  std::vector<TextEdit> edits;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (!isKw(toks[i], "LATERAL")) continue;
    std::size_t repStart = kNpos; std::string kw; bool stripOn = false;
    if (i >= 2 && isKw(toks[i - 2], "CROSS") && isKw(toks[i - 1], "JOIN")) { repStart = toks[i - 2].begin; kw = "CROSS APPLY"; }
    else if (i >= 3 && isKw(toks[i - 3], "LEFT") && isKw(toks[i - 2], "OUTER") && isKw(toks[i - 1], "JOIN")) { repStart = toks[i - 3].begin; kw = "OUTER APPLY"; stripOn = true; }
    else if (i >= 2 && isKw(toks[i - 2], "LEFT") && isKw(toks[i - 1], "JOIN")) { repStart = toks[i - 2].begin; kw = "OUTER APPLY"; stripOn = true; }
    else if (i >= 2 && isKw(toks[i - 2], "INNER") && isKw(toks[i - 1], "JOIN")) { repStart = toks[i - 2].begin; kw = "CROSS APPLY"; stripOn = true; }
    else if (i >= 1 && isSym(toks[i - 1], ",")) { repStart = toks[i - 1].begin; kw = " CROSS APPLY"; }
    else if (i >= 1 && isKw(toks[i - 1], "JOIN")) { repStart = toks[i - 1].begin; kw = "CROSS APPLY"; stripOn = true; }
    if (repStart == kNpos) continue;
    const std::size_t after = skipTableSrc(toks, i + 1);
    if (stripOn && after != kNpos && after < toks.size() && isKw(toks[after], "ON")) {
      const std::size_t onEnd = findOnEnd(toks, after + 1);
      if (!isTrivialTrue(toks, after + 1, onEnd)) { notes.push_back("LATERAL JOIN with non-trivial ON predicate left unchanged"); continue; }
      edits.push_back({toks[after - 1].end, toks[onEnd - 1].end, ""});
    }
    edits.push_back({repStart, toks[i].end, kw});
  }
  if (edits.empty()) return false;
  sql = applyEdits(sql, std::move(edits));
  applied.push_back(SugarTransformKind::LowerLateralToApply);
  return true;
}
bool lowerApplyToLateral(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                         std::vector<SugarTransformKind> &applied) {
  const auto toks = tokenize(sql, src);
  std::vector<TextEdit> edits;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (!isKw(toks[i + 1], "APPLY") || (!isKw(toks[i], "CROSS") && !isKw(toks[i], "OUTER"))) continue;
    const bool isOuter = isKw(toks[i], "OUTER");
    edits.push_back({toks[i].begin, toks[i + 1].end, isOuter ? "LEFT JOIN LATERAL" : "CROSS JOIN LATERAL"});
    if (isOuter) {
      const std::size_t after = skipTableSrc(toks, i + 2);
      if (after != kNpos && after > 0) edits.push_back({toks[after - 1].end, toks[after - 1].end, " ON " + trueExpr(tgtSpec)});
    }
    ++i;
  }
  if (edits.empty()) return false;
  sql = applyEdits(sql, std::move(edits));
  applied.push_back(SugarTransformKind::LowerApplyToLateral);
  return true;
}

// 5A/5B. DISTINCT ON <-> ROW_NUMBER() OVER (...) = 1
bool lowerDistinctOn(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                     std::vector<SugarTransformKind> &applied, std::vector<std::string> &notes) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  if (toks.size() < 6 || !isKw(toks[0], "SELECT") || !isKw(toks[1], "DISTINCT") || !isKw(toks[2], "ON") || !isSym(toks[3], "("))
    return false;
  const std::size_t kClose = matchParen(toks, 3);
  const std::size_t fromIdx = kClose == kNpos ? kNpos : findKw(toks, kClose + 1, toks.size(), "FROM");
  if (fromIdx == kNpos || fromIdx <= kClose + 1) return false;
  const std::string keys = slice(body, toks, 4, kClose);
  const std::size_t tailIdx = findOrderOrLimit(toks, fromIdx, toks.size());
  std::string winOrd = keys, outerTail;
  if (tailIdx + 1 < toks.size() && isKw(toks[tailIdx], "ORDER") && isKw(toks[tailIdx + 1], "BY")) {
    const std::size_t oEnd = nextClause(toks, tailIdx + 2, toks.size());
    winOrd = slice(body, toks, tailIdx + 2, oEnd);
    outerTail = " ORDER BY " + winOrd + (oEnd < toks.size() ? " " + slice(body, toks, oEnd, toks.size()) : "");
  } else {
    if (tailIdx < toks.size()) outerTail = " " + slice(body, toks, tailIdx, toks.size());
    notes.push_back("DISTINCT ON without ORDER BY used partition keys for ROW_NUMBER order");
  }
  std::vector<std::string> outerCols;
  const bool allNamed = extractOutputNames(toks, splitComma(toks, kClose + 1, fromIdx), outerCols);
  const std::string outerProj = allNamed ? join(outerCols, ", ") : "*";
  if (outerProj == "*") notes.push_back("DISTINCT ON lowered with synthetic __rn column under SELECT *");
  sql = "SELECT " + outerProj + " FROM (SELECT " + slice(body, toks, kClose + 1, fromIdx) +
        ", ROW_NUMBER() OVER (PARTITION BY " + keys + " ORDER BY " + winOrd + ") AS __rn " +
        slice(body, toks, fromIdx, tailIdx) + ")" + asKw(tgtSpec) + "__q WHERE __rn = 1" + outerTail + semi;
  applied.push_back(SugarTransformKind::LowerDistinctOnToRowNumber);
  return true;
}

bool liftRowNumberToDistinctOn(std::string &sql, compiler::DialectProfile src, std::vector<SugarTransformKind> &applied) {
  auto [body, semi] = splitSemi(sql);
  const auto toks = tokenize(body, src);
  auto w = parseWrapper(toks);
  if (!w || isKw(toks[w->inStart + 1], "DISTINCT")) return false;
  const std::size_t ws = w->whereIdx + 1, wLen = w->tailIdx - ws;
  auto matchRn = [&](std::size_t a, std::size_t b) -> std::optional<std::string> {
    if (b - a == 1 && isIdent(toks[a])) return toks[a].text;
    if (b - a == 3 && isIdent(toks[a]) && isSym(toks[a + 1], ".") && isIdent(toks[a + 2]) &&
        (w->alias.empty() || sameIdent(toks[a], w->alias))) return toks[a + 2].text;
    return std::nullopt;
  };
  std::optional<std::string> rnCol;
  if (wLen >= 3 && toks[w->tailIdx - 1].text == "1" && isSym(toks[w->tailIdx - 2], "=")) rnCol = matchRn(ws, w->tailIdx - 2);
  else if (wLen >= 3 && toks[ws].text == "1" && isSym(toks[ws + 1], "=")) rnCol = matchRn(ws + 2, w->tailIdx);
  if (!rnCol) return false;
  if (!w->outerWildcard && std::any_of(w->outerNames.begin(), w->outerNames.end(),
      [&](const std::string &o) { return iequalsAscii(o, *rnCol); })) return false;

  std::string partBy, winOrd; std::vector<std::string> proj; bool found = false;
  for (const auto &it : splitComma(toks, w->inStart + 1, w->inFrom)) {
    const auto nm = outputName(toks, it.first, it.second);
    if (nm && iequalsAscii(*nm, *rnCol)) {
      if (!isKw(toks[it.first], "ROW_NUMBER") || it.first + 4 >= it.second || !isSym(toks[it.first + 1], "(") ||
          !isSym(toks[it.first + 2], ")") || !isKw(toks[it.first + 3], "OVER") || !isSym(toks[it.first + 4], "(")) return false;
      const std::size_t ov = matchParen(toks, it.first + 4);
      if (ov == kNpos || ov >= it.second) return false;
      const std::size_t pIdx = findKw(toks, it.first + 5, ov, "PARTITION");
      const std::size_t oIdx = findKw(toks, it.first + 5, ov, "ORDER");
      if (pIdx == kNpos || pIdx + 1 >= ov || !isKw(toks[pIdx + 1], "BY")) return false;
      partBy = slice(body, toks, pIdx + 2, (oIdx != kNpos && oIdx > pIdx) ? oIdx : ov);
      if (oIdx != kNpos && oIdx + 1 < ov && isKw(toks[oIdx + 1], "BY")) winOrd = slice(body, toks, oIdx + 2, ov);
      found = true;
    } else proj.push_back(slice(body, toks, it.first, it.second));
  }
  if (!found || partBy.empty() || proj.empty()) return false;
  const std::string ord = winOrd.empty() ? partBy
      : (toAsciiUpper(winOrd).find(toAsciiUpper(partBy)) == 0 ? winOrd : partBy + ", " + winOrd);
  std::string tail;
  if (w->tailIdx + 1 < toks.size() && isKw(toks[w->tailIdx], "ORDER") && isKw(toks[w->tailIdx + 1], "BY")) {
    const std::size_t oEnd = nextClause(toks, w->tailIdx + 2, toks.size());
    if (oEnd < toks.size()) tail = " " + slice(body, toks, oEnd, toks.size());
  } else if (w->tailIdx < toks.size()) tail = " " + slice(body, toks, w->tailIdx, toks.size());
  sql = "SELECT DISTINCT ON (" + partBy + ") " + join(proj, ", ") + " " +
        slice(body, toks, w->inFrom, w->inEnd) + " ORDER BY " + ord + tail + semi;
  applied.push_back(SugarTransformKind::LiftRowNumberToDistinctOn);
  return true;
}

// 6A/6B. ARRAY JOIN <-> CROSS/LEFT JOIN UNNEST(...)
bool lowerArrayJoinToUnnest(std::string &sql, compiler::DialectProfile src, const compiler::DialectSpec &tgtSpec,
                            std::vector<SugarTransformKind> &applied) {
  const auto toks = tokenize(sql, src);
  std::vector<TextEdit> edits; int seq = 0;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (!isKw(toks[i], "ARRAY") || !isKw(toks[i + 1], "JOIN")) continue;
    const bool isLeft = (i > 0 && isKw(toks[i - 1], "LEFT"));
    const std::size_t repStart = (isLeft || (i > 0 && isKw(toks[i - 1], "INNER"))) ? toks[i - 1].begin : toks[i].begin;
    std::size_t end = i + 2; int d = 0;
    while (end < toks.size()) {
      if (isSym(toks[end], "(") || isSym(toks[end], "[")) ++d;
      else if (isSym(toks[end], ")") || isSym(toks[end], "]")) { if (d == 0) break; --d; }
      else if (d == 0 && (isClauseStart(toks, end, toks.size()) || isSym(toks[end], ";") || isKw(toks[end], "ARRAY") || isJoinKw(toks[end]))) break;
      ++end;
    }
    if (end <= i + 2) continue;
    std::vector<std::string> clauses;
    for (const auto &it : splitComma(toks, i + 2, end)) {
      const std::size_t asIdx = findKw(toks, it.first, it.second, "AS");
      const std::string expr = (asIdx != kNpos && asIdx + 1 < it.second) ? slice(sql, toks, it.first, asIdx) : slice(sql, toks, it.first, it.second);
      const std::string elem = (asIdx != kNpos && asIdx + 1 < it.second) ? toks[asIdx + 1].text
          : ((it.second - it.first == 1 && isIdent(toks[it.first])) ? toks[it.first].text : "__elem_" + std::to_string(seq + 1));
      const std::string tbl = "__unnest_" + std::to_string(++seq);
      clauses.push_back((isLeft ? "LEFT JOIN UNNEST(" : "CROSS JOIN UNNEST(") + expr + ") AS " + tbl + "(" + elem + ")" +
                        (isLeft ? " ON " + trueExpr(tgtSpec) : ""));
    }
    edits.push_back({repStart, toks[end - 1].end, join(clauses, " ")});
    i = end - 1;
  }
  if (edits.empty()) return false;
  sql = applyEdits(sql, std::move(edits));
  applied.push_back(SugarTransformKind::LowerArrayJoinToUnnest);
  return true;
}

bool liftUnnestToArrayJoin(std::string &sql, compiler::DialectProfile src, std::vector<SugarTransformKind> &applied) {
  const auto toks = tokenize(sql, src);
  std::vector<TextEdit> edits;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (!isKw(toks[i], "UNNEST") || !isSym(toks[i + 1], "(")) continue;
    const std::size_t close = matchParen(toks, i + 1);
    if (close == kNpos) continue;
    const std::size_t j = (i > 0 && isKw(toks[i - 1], "LATERAL")) ? i - 1 : i;
    std::size_t repStart = kNpos; bool isLeft = false;
    if (j >= 2 && isKw(toks[j - 2], "CROSS") && isKw(toks[j - 1], "JOIN")) repStart = toks[j - 2].begin;
    else if (j >= 3 && isKw(toks[j - 3], "LEFT") && isKw(toks[j - 2], "OUTER") && isKw(toks[j - 1], "JOIN")) { repStart = toks[j - 3].begin; isLeft = true; }
    else if (j >= 2 && isKw(toks[j - 2], "LEFT") && isKw(toks[j - 1], "JOIN")) { repStart = toks[j - 2].begin; isLeft = true; }
    else if (j >= 1 && (isKw(toks[j - 1], "JOIN") || isSym(toks[j - 1], ","))) repStart = toks[j - 1].begin;
    if (repStart == kNpos) continue;
    std::size_t after = close + 1;
    if (after < toks.size() && isKw(toks[after], "AS")) ++after;
    std::string elem;
    if (after < toks.size() && isIdent(toks[after])) {
      elem = toks[after++].text;
      if (after < toks.size() && isSym(toks[after], "(")) {
        const std::size_t c = matchParen(toks, after);
        if (c != kNpos && c > after + 1) { elem = slice(sql, toks, after + 1, c); after = c + 1; }
      }
    }
    if (after < toks.size() && isKw(toks[after], "ON")) {
      const std::size_t onEnd = findOnEnd(toks, after + 1);
      if (!isTrivialTrue(toks, after + 1, onEnd)) continue;
      after = onEnd;
    }
    std::string rep = (sql[repStart] == ',' ? " " : "") + std::string(isLeft ? "LEFT ARRAY JOIN " : "ARRAY JOIN ") +
                      slice(sql, toks, i + 2, close) + (elem.empty() ? "" : " AS " + elem);
    edits.push_back({repStart, toks[after - 1].end, rep});
    i = after - 1;
  }
  if (edits.empty()) return false;
  sql = applyEdits(sql, std::move(edits));
  applied.push_back(SugarTransformKind::LiftUnnestToArrayJoin);
  return true;
}

bool hasCompileErrors(const compiler::Compilation &comp) noexcept {
  for (const auto &d : comp.diagnostics) if (d.severity == compiler::DiagnosticSeverity::Error) return true;
  return false;
}

} // namespace

ProgressiveConversionResult applyProgressiveLoweringAndLifting(
    compiler::DialectProfile source, compiler::DialectProfile target, std::string_view sql) {
  ProgressiveConversionResult result;
  result.sql = std::string(sql);
  if (sql.empty()) return result;

  const TargetSugarCapabilities tgt = targetSugarCapabilities(target);
  const auto &spec = compiler::dialectSpecFor(target);
  std::string cur(sql);
  bool changed = false;

  if (!tgt.supportsConnectBy && tgt.supportsRecursiveCte)
    changed = lowerConnectBy(cur, source, spec, result.appliedTransforms, result.notes) || changed;
  if (!tgt.supportsPivotUnpivot) {
    changed = lowerPivot(cur, source, spec, result.appliedTransforms, result.notes) || changed;
    changed = lowerUnpivot(cur, source, spec, result.appliedTransforms, result.notes) || changed;
  }
  if (!tgt.supportsDistinctOn)
    changed = lowerDistinctOn(cur, source, spec, result.appliedTransforms, result.notes) || changed;
  else
    changed = liftRowNumberToDistinctOn(cur, source, result.appliedTransforms) || changed;
  if (!tgt.supportsQualify)
    changed = lowerQualify(cur, source, spec, result.appliedTransforms, result.notes) || changed;
  else
    changed = liftWindowFilterToQualify(cur, source, result.appliedTransforms, result.notes) || changed;
  if (!tgt.supportsLateral && tgt.supportsApply)
    changed = lowerLateralToApply(cur, source, result.appliedTransforms, result.notes) || changed;
  else if (!tgt.supportsApply && tgt.supportsLateral)
    changed = lowerApplyToLateral(cur, source, spec, result.appliedTransforms) || changed;
  if (!tgt.supportsArrayJoin && tgt.supportsUnnest)
    changed = lowerArrayJoinToUnnest(cur, source, spec, result.appliedTransforms) || changed;
  else if (!tgt.supportsUnnest && tgt.supportsArrayJoin)
    changed = liftUnnestToArrayJoin(cur, source, result.appliedTransforms) || changed;

  result.changed = changed;
  result.sql = std::move(cur);
  if (!changed) return result;

  if (!lexForClient(result.sql, target).diagnostics.empty()) {
    result.notes.push_back("Target lexer reported diagnostics on progressively transformed SQL");
    return result;
  }
  compiler::LanguageOptions lang;
  lang.extension = target.extension;
  compiler::NameResolutionContext names;
  names.dialect = target.dialect;
  const auto compiled = compiler::compile(target.dialect, result.sql, lang, nullptr, names);
  if (compiled && compiled->ok() && !hasCompileErrors(*compiled)) {
    result.validated = true;
  } else if (compiled && !compiled->diagnostics.empty()) {
    result.notes.push_back("Target validation failed: " + compiled->diagnostics.front().message);
  } else {
    result.notes.push_back("Target validation failed on progressively transformed SQL");
  }
  return result;
}

} // namespace quesail::sql::optimizer
