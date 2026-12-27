// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using compiler::CatalogSnapshot;
using compiler::Dialect;
using compiler::NameResolutionContext;
using compiler::TableDefinition;
using compiler::TokenKind;

struct Tok {
  TokenKind kind = TokenKind::Word;
  std::string_view text;
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

std::string unquoteIdent(std::string_view s) {
  if (s.size() >= 2) {
    if ((s.front() == '"' && s.back() == '"') ||
        (s.front() == '`' && s.back() == '`') ||
        (s.front() == '[' && s.back() == ']')) {
      return std::string(s.substr(1, s.size() - 2));
    }
  }
  return std::string(s);
}

std::string unquoteString(std::string_view s) {
  if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::string_view trimSlice(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

bool isIdentToken(const Tok &t) noexcept {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isComparisonOp(std::string_view s) noexcept {
  return s == "=" || s == "<>" || s == "!=" || s == "<" || s == "<=" ||
         s == ">" || s == ">=";
}

bool isClauseBoundaryWord(std::string_view w) noexcept {
  return eqUpper(w, "FROM") || eqUpper(w, "WHERE") || eqUpper(w, "GROUP") ||
         eqUpper(w, "HAVING") || eqUpper(w, "ORDER") || eqUpper(w, "LIMIT") ||
         eqUpper(w, "OFFSET") || eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") ||
         eqUpper(w, "EXCEPT") || eqUpper(w, "FETCH") || eqUpper(w, "INTO") ||
         eqUpper(w, "WINDOW") || eqUpper(w, "RETURNING");
}

bool isJoinKeyword(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

bool isKeywordStopForAlias(std::string_view w) noexcept {
  return isClauseBoundaryWord(w) || isJoinKeyword(w) || eqUpper(w, "ON") ||
         eqUpper(w, "USING") || eqUpper(w, "SET") || eqUpper(w, "VALUES") ||
         eqUpper(w, "AND") || eqUpper(w, "OR");
}

void collectTokens(cst::SyntaxRef ref, std::vector<Tok> &out, std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) {
      return;
    }
    const auto r = ref.textRange();
    if (r.end > r.begin) {
      out.push_back({gt->tokenKind, ref.text(), r.begin, r.end});
    }
    return;
  }
  for (const auto ch : ref.children()) {
    collectTokens(ch, out, depth + 1);
  }
}

std::size_t findMatchingParen(const std::vector<Tok> &toks, std::size_t openIdx) {
  int depth = 0;
  for (std::size_t i = openIdx; i < toks.size(); ++i) {
    if (toks[i].text == "(") ++depth;
    else if (toks[i].text == ")") {
      --depth;
      if (depth == 0) return i;
    }
  }
  return toks.size();
}

std::string nextDateIso(std::string_view ymd) {
  int y = 0;
  int m = 0;
  int d = 0;
  if (std::sscanf(std::string(ymd).c_str(), "%d-%d-%d", &y, &m, &d) != 3) {
    return {};
  }
  if (y < 1 || y > 9998 || m < 1 || m > 12 || d < 1 || d > 31) return {};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
  const int dim[12] = {31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  ++d;
  if (d > dim[m - 1]) {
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

std::string bareLowerCol(std::string_view expr) {
  const std::string_view trimmed = trimSlice(expr);
  const std::size_t dot = trimmed.rfind('.');
  const std::string_view bare = (dot == std::string_view::npos) ? trimmed : trimmed.substr(dot + 1);
  return lowerAscii(unquoteIdent(bare));
}

bool isSimpleColumnExpr(const std::vector<Tok> &toks,
                        std::size_t begin,
                        std::size_t end) {
  if (begin >= end) return false;
  if (!isIdentToken(toks[begin])) return false;
  if (eqUpper(toks[begin].text, "TRUE") || eqUpper(toks[begin].text, "FALSE") ||
      eqUpper(toks[begin].text, "NULL") || eqUpper(toks[begin].text, "AND") ||
      eqUpper(toks[begin].text, "OR") || eqUpper(toks[begin].text, "NOT") ||
      eqUpper(toks[begin].text, "CASE") || eqUpper(toks[begin].text, "CAST")) {
    return false;
  }
  if (end - begin == 1) return true;
  if (end - begin == 3 && toks[begin + 1].text == "." && isIdentToken(toks[begin + 2])) {
    return true;
  }
  return false;
}

struct SimpleTableRef {
  std::vector<std::string> qualifiedName;
  std::string alias;
};

struct SelectSpanInfo {
  std::size_t selectIdx = 0;
  std::size_t fromIdx = 0;
  std::size_t whereIdx = 0;
  std::size_t endIdx = 0;
  bool hasDistinct = false;
  std::size_t distinctIdx = 0;
  bool hasJoinOrComma = false;
  bool hasGroupBy = false;
  bool hasSetOp = false;
  std::vector<SimpleTableRef> tables;
  std::string orderByFirstCol;
};

std::optional<TableDefinition> lookupTable(const CatalogSnapshot *catalog,
                                           Dialect dialect,
                                           const SimpleTableRef &ref) {
  if (!catalog || ref.qualifiedName.empty()) return std::nullopt;
  NameResolutionContext ctx;
  ctx.dialect = dialect;
  return catalog->findTable(ctx, ref.qualifiedName);
}

void pushPatch(std::vector<RewritePatchSuggestion> &out,
               std::string_view sql,
               AntiPatternKind kind,
               std::string ruleCode,
               std::string title,
               std::string rationale,
               std::size_t begin,
               std::size_t end,
               std::string replacement,
               bool safeAutoFix) {
  if (begin > end || end > sql.size()) return;
  for (const auto &existing : out) {
    if (existing.kind == kind && existing.byteBegin == begin && existing.byteEnd == end) {
      return;
    }
  }
  RewritePatchSuggestion p;
  p.kind = kind;
  p.ruleCode = std::move(ruleCode);
  p.title = std::move(title);
  p.rationale = std::move(rationale);
  p.byteBegin = begin;
  p.byteEnd = end;
  p.originalText = std::string(sql.substr(begin, end - begin));
  p.replacementSql = std::move(replacement);
  p.safeAutoFix = safeAutoFix;
  out.push_back(std::move(p));
}

SelectSpanInfo parseTopLevelSelect(const std::vector<Tok> &toks,
                                   std::size_t startIdx,
                                   std::size_t stopIdx) {
  SelectSpanInfo info;
  info.selectIdx = startIdx;
  info.fromIdx = stopIdx;
  info.whereIdx = stopIdx;
  info.endIdx = stopIdx;
  if (startIdx + 1 < stopIdx && eqUpper(toks[startIdx + 1].text, "DISTINCT")) {
    info.hasDistinct = true;
    info.distinctIdx = startIdx + 1;
  }

  int depth = 0;
  for (std::size_t i = startIdx + 1; i < stopIdx; ++i) {
    if (toks[i].text == "(") {
      ++depth;
      continue;
    }
    if (toks[i].text == ")") {
      if (depth > 0) --depth;
      continue;
    }
    if (depth != 0) continue;
    if (toks[i].text == ";") {
      info.endIdx = i;
      break;
    }
    if (toks[i].kind != TokenKind::Word) continue;
    if (info.fromIdx == stopIdx && eqUpper(toks[i].text, "FROM")) {
      info.fromIdx = i;
    } else if (info.fromIdx != stopIdx && info.whereIdx == stopIdx && eqUpper(toks[i].text, "WHERE")) {
      info.whereIdx = i;
    } else if (eqUpper(toks[i].text, "GROUP")) {
      info.hasGroupBy = true;
    } else if (eqUpper(toks[i].text, "UNION") || eqUpper(toks[i].text, "INTERSECT") ||
               eqUpper(toks[i].text, "EXCEPT")) {
      info.hasSetOp = true;
    } else if (isJoinKeyword(toks[i].text)) {
      info.hasJoinOrComma = true;
    } else if (eqUpper(toks[i].text, "ORDER") && i + 2 < stopIdx &&
               eqUpper(toks[i + 1].text, "BY") && info.orderByFirstCol.empty()) {
      std::size_t colEnd = i + 2;
      if (colEnd + 2 < stopIdx && toks[colEnd + 1].text == "." && isIdentToken(toks[colEnd + 2])) {
        colEnd += 2;
      }
      info.orderByFirstCol = std::string(toks[i + 2].text);
      if (colEnd > i + 2) {
        info.orderByFirstCol = std::string(toks[i + 2].text) + "." + std::string(toks[colEnd].text);
      }
    }
  }

  // Extract FROM table list (simple single/multi table refs at depth 0).
  if (info.fromIdx < info.endIdx) {
    std::size_t i = info.fromIdx + 1;
    while (i < info.endIdx) {
      if (toks[i].text == "(") {
        info.hasJoinOrComma = true;
        i = findMatchingParen(toks, i);
        if (i < info.endIdx) ++i;
        continue;
      }
      if (toks[i].text == ",") {
        info.hasJoinOrComma = true;
        ++i;
        continue;
      }
      if (toks[i].kind == TokenKind::Word && isClauseBoundaryWord(toks[i].text)) break;
      if (toks[i].kind == TokenKind::Word && isJoinKeyword(toks[i].text)) {
        info.hasJoinOrComma = true;
        ++i;
        continue;
      }
      if (toks[i].kind == TokenKind::Word &&
          (eqUpper(toks[i].text, "ON") || eqUpper(toks[i].text, "USING"))) {
        // Skip ON condition until next JOIN or clause boundary.
        ++i;
        int d = 0;
        while (i < info.endIdx) {
          if (toks[i].text == "(") ++d;
          else if (toks[i].text == ")" && d > 0) --d;
          else if (d == 0 && toks[i].text == ",") break;
          else if (d == 0 && toks[i].kind == TokenKind::Word &&
                   (isClauseBoundaryWord(toks[i].text) || isJoinKeyword(toks[i].text))) {
            break;
          }
          ++i;
        }
        continue;
      }
      if (isIdentToken(toks[i])) {
        SimpleTableRef ref;
        ref.qualifiedName.push_back(unquoteIdent(toks[i].text));
        ++i;
        while (i + 1 < info.endIdx && toks[i].text == "." && isIdentToken(toks[i + 1])) {
          ref.qualifiedName.push_back(unquoteIdent(toks[i + 1].text));
          i += 2;
        }
        if (i < info.endIdx && toks[i].kind == TokenKind::Word && eqUpper(toks[i].text, "AS")) {
          ++i;
          if (i < info.endIdx && isIdentToken(toks[i])) {
            ref.alias = unquoteIdent(toks[i].text);
            ++i;
          }
        } else if (i < info.endIdx && isIdentToken(toks[i]) &&
                   !isKeywordStopForAlias(toks[i].text)) {
          ref.alias = unquoteIdent(toks[i].text);
          ++i;
        }
        info.tables.push_back(std::move(ref));
        continue;
      }
      ++i;
    }
  }
  return info;
}

void detectSelectStarAndDistinct(const std::vector<Tok> &toks,
                                 std::string_view sql,
                                 Dialect dialect,
                                 const CatalogSnapshot *catalog,
                                 std::vector<RewritePatchSuggestion> &out) {
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word || !eqUpper(toks[i].text, "SELECT")) continue;
    const SelectSpanInfo sel = parseTopLevelSelect(toks, i, toks.size());
    const std::size_t projStart = sel.hasDistinct ? sel.distinctIdx + 1 : sel.selectIdx + 1;
    const std::size_t projEnd = sel.fromIdx < sel.endIdx ? sel.fromIdx : sel.endIdx;

    // Collect top-level projection items for DISTINCT-on-key check.
    std::vector<std::string> projColNames;
    int depth = 0;
    for (std::size_t j = projStart; j < projEnd; ++j) {
      if (toks[j].text == "(") {
        ++depth;
        continue;
      }
      if (toks[j].text == ")") {
        if (depth > 0) --depth;
        continue;
      }
      if (depth != 0) continue;

      // Collect top-level projection item bounds.
      std::size_t itemEnd = j;
      int itemDepth = 0;
      while (itemEnd < projEnd) {
        if (toks[itemEnd].text == "(") ++itemDepth;
        else if (toks[itemEnd].text == ")" && itemDepth > 0) --itemDepth;
        else if (itemDepth == 0 && toks[itemEnd].text == ",") break;
        ++itemEnd;
      }

      // AP002: SELECT * or SELECT alias.*
      const bool isBareStar = (itemEnd == j + 1 && toks[j].text == "*");
      const bool isQualifiedStar =
          (itemEnd == j + 3 && isIdentToken(toks[j]) && toks[j + 1].text == "." &&
           toks[j + 2].text == "*");
      if (isBareStar || isQualifiedStar) {
        const std::size_t b = toks[j].begin;
        const std::size_t e = toks[itemEnd - 1].end;
        const std::string qualifier = isQualifiedStar ? unquoteIdent(toks[j].text) : "";
        std::string replacement;
        bool safe = false;
        if (catalog) {
          const SimpleTableRef *target = nullptr;
          if (!qualifier.empty()) {
            for (const auto &t : sel.tables) {
              if (lowerAscii(t.alias) == lowerAscii(qualifier) ||
                  (!t.qualifiedName.empty() &&
                   lowerAscii(t.qualifiedName.back()) == lowerAscii(qualifier))) {
                target = &t;
                break;
              }
            }
          } else if (sel.tables.size() == 1) {
            target = &sel.tables.front();
          }
          if (target) {
            if (const auto def = lookupTable(catalog, dialect, *target);
                def && !def->columns.empty()) {
              for (std::size_t ci = 0; ci < def->columns.size(); ++ci) {
                if (ci > 0) replacement += ", ";
                if (!qualifier.empty()) replacement += qualifier + ".";
                replacement += def->columns[ci].name;
              }
              safe = true;
            }
          }
        }
        if (replacement.empty()) {
          replacement = qualifier.empty()
                            ? "col1, col2"
                            : (qualifier + ".col1, " + qualifier + ".col2");
        }
        pushPatch(
            out, sql, AntiPatternKind::SelectStar, "AP002",
            "Avoid SELECT * in production queries",
            "Selecting all columns increases I/O, network transfer, and memory pressure.",
            b, e, std::move(replacement), safe);
      }

      // Handle `col`, `t.col`, `col AS a`, `t.col AS a`
      std::size_t exprEnd = itemEnd;
      for (std::size_t k = j; k < itemEnd; ++k) {
        if (toks[k].kind == TokenKind::Word && eqUpper(toks[k].text, "AS")) {
          exprEnd = k;
          break;
        }
      }
      if (isSimpleColumnExpr(toks, j, exprEnd)) {
        projColNames.push_back(lowerAscii(unquoteIdent(toks[exprEnd - 1].text)));
      }
      j = itemEnd;
    }

    // AP007: Redundant DISTINCT on PK or strict unique key (single-table, no join/group/set-op).
    if (sel.hasDistinct && !sel.hasJoinOrComma && !sel.hasGroupBy && !sel.hasSetOp &&
        sel.tables.size() == 1 && catalog && !projColNames.empty()) {
      if (const auto def = lookupTable(catalog, dialect, sel.tables.front())) {
        auto coversKey = [&](const std::vector<std::string> &keyCols) {
          if (keyCols.empty()) return false;
          for (const auto &kc : keyCols) {
            const std::string low = lowerAscii(kc);
            if (std::find(projColNames.begin(), projColNames.end(), low) ==
                projColNames.end()) {
              return false;
            }
          }
          return true;
        };
        bool redundant = def->primaryKeyKnown && coversKey(def->primaryKey);
        std::string keyDesc = "primary key";
        if (!redundant) {
          for (const auto &uk : def->strictUniqueKeys) {
            if (coversKey(uk)) {
              redundant = true;
              keyDesc = "unique key";
              break;
            }
          }
        }
        if (redundant) {
          const std::size_t b = toks[sel.distinctIdx].begin;
          std::size_t e = toks[sel.distinctIdx].end;
          if (e < sql.size() && sql[e] == ' ') ++e;
          pushPatch(
              out, sql, AntiPatternKind::RedundantDistinctOnKey, "AP007",
              "Redundant DISTINCT on " + keyDesc,
              "Projected columns already include a " + keyDesc +
                  " of " + def->name + ", so rows are already unique.",
              b, e, "", true);
        }
      }
    }
  }
}

void detectNonSargablePredicates(const std::vector<Tok> &toks,
                                 std::string_view sql,
                                 std::vector<RewritePatchSuggestion> &out) {
  bool inPredicate = false;
  int parenDepth = 0;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].text == "(") {
      ++parenDepth;
      continue;
    }
    if (toks[i].text == ")") {
      if (parenDepth > 0) --parenDepth;
      continue;
    }
    if (toks[i].kind == TokenKind::Word) {
      if (eqUpper(toks[i].text, "WHERE") || eqUpper(toks[i].text, "HAVING") ||
          eqUpper(toks[i].text, "ON")) {
        inPredicate = true;
        continue;
      }
      if (parenDepth == 0 && (eqUpper(toks[i].text, "GROUP") || eqUpper(toks[i].text, "ORDER") ||
                              eqUpper(toks[i].text, "LIMIT") || eqUpper(toks[i].text, "UNION") ||
                              eqUpper(toks[i].text, "INTERSECT") || eqUpper(toks[i].text, "EXCEPT"))) {
        inPredicate = false;
        continue;
      }
    }
    if (toks[i].text == ";") {
      inPredicate = false;
      continue;
    }
    if (!inPredicate) continue;

    // Match FUNC(<arg...>) <cmp> <rhs>
    if (toks[i].kind == TokenKind::Word && i + 3 < toks.size() && toks[i + 1].text == "(") {
      const std::string fn = upperAscii(toks[i].text);
      if (fn == "AND" || fn == "OR" || fn == "NOT" || fn == "IN" || fn == "EXISTS" ||
          fn == "SELECT" || fn == "CASE") {
        continue;
      }
      const std::size_t closeIdx = findMatchingParen(toks, i + 1);
      if (closeIdx + 2 >= toks.size()) continue;
      if (!isComparisonOp(toks[closeIdx + 1].text)) continue;

      // Determine column inside FUNC(...)
      std::string colText;
      std::string secondArg;
      if (fn == "CAST") {
        // CAST(col AS TYPE)
        std::size_t asPos = closeIdx;
        for (std::size_t k = i + 2; k < closeIdx; ++k) {
          if (toks[k].kind == TokenKind::Word && eqUpper(toks[k].text, "AS")) {
            asPos = k;
            break;
          }
        }
        if (isSimpleColumnExpr(toks, i + 2, asPos)) {
          colText = std::string(sql.substr(toks[i + 2].begin, toks[asPos - 1].end - toks[i + 2].begin));
        }
      } else {
        // First argument before ',' or ')'
        std::size_t comma = closeIdx;
        int d = 0;
        for (std::size_t k = i + 2; k < closeIdx; ++k) {
          if (toks[k].text == "(") ++d;
          else if (toks[k].text == ")" && d > 0) --d;
          else if (d == 0 && toks[k].text == ",") {
            comma = k;
            break;
          }
        }
        if (isSimpleColumnExpr(toks, i + 2, comma)) {
          colText = std::string(sql.substr(toks[i + 2].begin, toks[comma - 1].end - toks[i + 2].begin));
          if (comma + 1 < closeIdx) {
            secondArg = std::string(
                trimSlice(sql.substr(toks[comma + 1].begin, toks[closeIdx - 1].end - toks[comma + 1].begin)));
          }
        }
      }
      if (colText.empty()) continue;

      const std::string_view op = toks[closeIdx + 1].text;
      const Tok &rhsTok = toks[closeIdx + 2];
      const std::size_t b = toks[i].begin;
      const std::size_t e = rhsTok.end;
      const std::string rhsText(sql.substr(rhsTok.begin, rhsTok.end - rhsTok.begin));

      std::string replacement;
      bool safe = false;
      if (fn == "YEAR" && op == "=" && rhsTok.kind == TokenKind::Number) {
        const long y = std::strtol(rhsText.c_str(), nullptr, 10);
        if (y >= 1000 && y <= 9998) {
          replacement = colText + " >= '" + std::to_string(y) + "-01-01' AND " +
                        colText + " < '" + std::to_string(y + 1) + "-01-01'";
          safe = true;
        }
      } else if (fn == "DATE" && op == "=" && rhsTok.kind == TokenKind::String) {
        const std::string d = unquoteString(rhsText);
        const std::string nextD = nextDateIso(d);
        if (!nextD.empty()) {
          replacement = colText + " >= '" + d + "' AND " + colText + " < '" + nextD + "'";
          safe = true;
        }
      } else if (fn == "LOWER" && op == "=" && rhsTok.kind == TokenKind::String) {
        replacement = colText + " = '" + lowerAscii(unquoteString(rhsText)) + "'";
      } else if (fn == "UPPER" && op == "=" && rhsTok.kind == TokenKind::String) {
        replacement = colText + " = '" + upperAscii(unquoteString(rhsText)) + "'";
      } else if (fn == "COALESCE" && op == "=" && !secondArg.empty()) {
        replacement = "(" + colText + " = " + rhsText + " OR (" + colText +
                      " IS NULL AND " + secondArg + " = " + rhsText + "))";
        safe = true;
      }
      if (replacement.empty()) {
        replacement = colText + " " + std::string(op) + " " + rhsText +
                      " /* or add expression index on " + fn + "(" + colText + ") */";
      }
      pushPatch(
          out, sql, AntiPatternKind::NonSargablePredicate, "AP001",
          "Non-sargable predicate wraps column " + colText + " in " + fn + "()",
          "Wrapping an indexed column in a function or CAST prevents direct B-tree range seeks.",
          b, e, std::move(replacement), safe);
      i = closeIdx + 2;
    }
  }
}

void detectNullableNotIn(const std::vector<Tok> &toks,
                         std::string_view sql,
                         std::vector<RewritePatchSuggestion> &out) {
  for (std::size_t i = 0; i + 4 < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word || !eqUpper(toks[i].text, "NOT")) continue;
    if (toks[i + 1].kind != TokenKind::Word || !eqUpper(toks[i + 1].text, "IN")) continue;
    if (toks[i + 2].text != "(") continue;
    const std::size_t closeIdx = findMatchingParen(toks, i + 2);
    if (closeIdx >= toks.size() || i + 3 >= closeIdx) continue;
    if (toks[i + 3].kind != TokenKind::Word || !eqUpper(toks[i + 3].text, "SELECT")) continue;

    // Determine LHS column expression immediately before NOT IN.
    std::size_t lhsStart = i;
    if (i >= 3 && isIdentToken(toks[i - 1]) && toks[i - 2].text == "." && isIdentToken(toks[i - 3])) {
      lhsStart = i - 3;
    } else if (i >= 1 && isIdentToken(toks[i - 1])) {
      lhsStart = i - 1;
    } else {
      continue;
    }
    const std::string lhsText(sql.substr(toks[lhsStart].begin, toks[i - 1].end - toks[lhsStart].begin));
    const SelectSpanInfo sub = parseTopLevelSelect(toks, i + 3, closeIdx);
    const std::size_t projStart = sub.hasDistinct ? sub.distinctIdx + 1 : sub.selectIdx + 1;
    const std::size_t projEnd = sub.fromIdx < closeIdx ? sub.fromIdx : closeIdx;
    std::string subCol;
    if (projStart < projEnd) {
      subCol = std::string(trimSlice(sql.substr(toks[projStart].begin, toks[projEnd - 1].end - toks[projStart].begin)));
    }
    std::string fromText;
    std::string qualifier;
    if (sub.fromIdx < closeIdx) {
      const std::size_t fEnd = sub.whereIdx < closeIdx ? sub.whereIdx : closeIdx;
      if (sub.fromIdx + 1 < fEnd) {
        fromText = std::string(
            trimSlice(sql.substr(toks[sub.fromIdx + 1].begin, toks[fEnd - 1].end - toks[sub.fromIdx + 1].begin)));
      }
      if (!sub.tables.empty()) {
        qualifier = !sub.tables.front().alias.empty()
                        ? sub.tables.front().alias
                        : (sub.tables.front().qualifiedName.empty()
                               ? ""
                               : sub.tables.front().qualifiedName.back());
      }
    }
    std::string innerWhere;
    if (sub.whereIdx < closeIdx && sub.whereIdx + 1 < closeIdx) {
      innerWhere = std::string(
          trimSlice(sql.substr(toks[sub.whereIdx + 1].begin, toks[closeIdx - 1].end - toks[sub.whereIdx + 1].begin)));
    }

    std::string qualifiedSubCol = subCol;
    if (!qualifier.empty() && !subCol.empty() && subCol.find('.') == std::string::npos) {
      qualifiedSubCol = qualifier + "." + subCol;
    }
    std::string replacement = "NOT EXISTS (SELECT 1 FROM " + fromText + " WHERE ";
    if (!innerWhere.empty()) {
      replacement += "(" + innerWhere + ") AND ";
    }
    replacement += qualifiedSubCol + " = " + lhsText + ")";

    pushPatch(
        out, sql, AntiPatternKind::NullableNotInSubquery, "AP003",
        "Nullable NOT IN (SELECT ...) can return empty results and block anti-join",
        "If the subquery returns any NULL, NOT IN evaluates to UNKNOWN and yields zero rows; prefer NOT EXISTS.",
        toks[lhsStart].begin, toks[closeIdx].end, std::move(replacement), true);
    i = closeIdx;
  }
}

void detectLeadingWildcardLike(const std::vector<Tok> &toks,
                               std::string_view sql,
                               Dialect dialect,
                               std::vector<RewritePatchSuggestion> &out) {
  for (std::size_t i = 0; i + 2 < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word) continue;
    const bool isLike = eqUpper(toks[i].text, "LIKE") || eqUpper(toks[i].text, "ILIKE");
    if (!isLike) continue;
    const Tok &patTok = toks[i + 1];
    if (patTok.kind != TokenKind::String) continue;
    const std::string pat = unquoteString(patTok.text);
    if (pat.empty() || (pat.front() != '%' && pat.front() != '_')) continue;

    bool negated = (i >= 1 && toks[i - 1].kind == TokenKind::Word && eqUpper(toks[i - 1].text, "NOT"));
    std::size_t colEndIdx = negated ? (i - 1) : i;
    if (colEndIdx == 0) continue;
    std::size_t colStartIdx = colEndIdx - 1;
    if (colEndIdx >= 3 && isIdentToken(toks[colEndIdx - 1]) && toks[colEndIdx - 2].text == "." &&
        isIdentToken(toks[colEndIdx - 3])) {
      colStartIdx = colEndIdx - 3;
    }
    const std::string colText(sql.substr(toks[colStartIdx].begin, toks[colEndIdx - 1].end - toks[colStartIdx].begin));

    // Extract inner literal term without leading/trailing wildcards.
    std::string inner = pat;
    while (!inner.empty() && (inner.front() == '%' || inner.front() == '_')) inner.erase(inner.begin());
    const bool hasTrailingWildcard = (!pat.empty() && (pat.back() == '%' || pat.back() == '_'));
    while (!inner.empty() && (inner.back() == '%' || inner.back() == '_')) inner.pop_back();

    std::string replacement;
    const auto fam = compiler::dialectSpecFor({dialect, compiler::SqlExtension::None}).family;
    if (!hasTrailingWildcard && !inner.empty() && pat.front() == '%') {
      std::string rev(inner.rbegin(), inner.rend());
      replacement = "REVERSE(" + colText + ") " + (negated ? "NOT " : "") +
                    "LIKE '" + rev + "%'";
    } else if (fam == compiler::DialectFamily::MySql) {
      replacement = std::string(negated ? "NOT " : "") + "MATCH(" + colText +
                    ") AGAINST('" + inner + "' IN BOOLEAN MODE)";
    } else if (fam == compiler::DialectFamily::Postgres) {
      replacement = std::string(negated ? "NOT " : "") + "to_tsvector(" + colText +
                    ") @@ plainto_tsquery('" + inner + "')";
    } else {
      replacement = colText + (negated ? " NOT" : "") + " LIKE " + std::string(patTok.text) +
                    " /* consider trigram or full-text index */";
    }
    pushPatch(
        out, sql, AntiPatternKind::LeadingWildcardLike, "AP004",
        "Leading wildcard in LIKE pattern prevents B-tree prefix seek",
        "Patterns starting with '%' or '_' require scanning all candidate index/table rows.",
        toks[colStartIdx].begin, patTok.end, std::move(replacement), false);
  }
}

void detectCrossColumnOr(const std::vector<Tok> &toks,
                         std::string_view sql,
                         std::vector<RewritePatchSuggestion> &out) {
  for (std::size_t s = 0; s < toks.size(); ++s) {
    if (toks[s].kind != TokenKind::Word || !eqUpper(toks[s].text, "SELECT")) continue;
    const SelectSpanInfo sel = parseTopLevelSelect(toks, s, toks.size());
    if (sel.whereIdx >= sel.endIdx || sel.hasSetOp) continue;

    // Locate end of WHERE predicate (before GROUP/ORDER/LIMIT/HAVING/;/end).
    std::size_t whereEnd = sel.endIdx;
    int d = 0;
    for (std::size_t k = sel.whereIdx + 1; k < sel.endIdx; ++k) {
      if (toks[k].text == "(") ++d;
      else if (toks[k].text == ")" && d > 0) --d;
      else if (d == 0 && toks[k].kind == TokenKind::Word &&
               (eqUpper(toks[k].text, "GROUP") || eqUpper(toks[k].text, "HAVING") ||
                eqUpper(toks[k].text, "ORDER") || eqUpper(toks[k].text, "LIMIT") ||
                eqUpper(toks[k].text, "OFFSET") || eqUpper(toks[k].text, "FETCH"))) {
        whereEnd = k;
        break;
      }
    }

    // Collect top-level OR split positions in WHERE clause.
    std::vector<std::size_t> orPositions;
    d = 0;
    for (std::size_t k = sel.whereIdx + 1; k < whereEnd; ++k) {
      if (toks[k].text == "(") ++d;
      else if (toks[k].text == ")" && d > 0) --d;
      else if (d == 0 && toks[k].kind == TokenKind::Word && eqUpper(toks[k].text, "OR")) {
        orPositions.push_back(k);
      }
    }
    if (orPositions.empty()) continue;

    // Split branches and check distinct leading column references.
    std::vector<std::string> branches;
    std::vector<std::string> branchCols;
    std::size_t segStart = sel.whereIdx + 1;
    for (std::size_t idx = 0; idx <= orPositions.size(); ++idx) {
      const std::size_t segEnd = (idx < orPositions.size()) ? orPositions[idx] : whereEnd;
      if (segStart < segEnd) {
        const std::string br(trimSlice(sql.substr(toks[segStart].begin, toks[segEnd - 1].end - toks[segStart].begin)));
        branches.push_back(br);
        std::size_t colEnd = segStart;
        if (colEnd + 2 < segEnd && toks[colEnd + 1].text == "." && isIdentToken(toks[colEnd + 2])) {
          colEnd += 2;
        }
        if (isIdentToken(toks[segStart])) {
          branchCols.push_back(bareLowerCol(
              sql.substr(toks[segStart].begin, toks[colEnd].end - toks[segStart].begin)));
        }
      }
      if (idx < orPositions.size()) segStart = orPositions[idx] + 1;
    }

    bool distinctCols = false;
    for (std::size_t a = 0; a < branchCols.size() && !distinctCols; ++a) {
      for (std::size_t b = a + 1; b < branchCols.size(); ++b) {
        if (!branchCols[a].empty() && !branchCols[b].empty() && branchCols[a] != branchCols[b]) {
          distinctCols = true;
          break;
        }
      }
    }
    if (!distinctCols || branches.size() < 2) continue;

    const std::string selectPrefix(
        trimSlice(sql.substr(toks[sel.selectIdx].begin, toks[sel.whereIdx].begin - toks[sel.selectIdx].begin)));
    std::string replacement;
    for (std::size_t bi = 0; bi < branches.size(); ++bi) {
      if (bi > 0) replacement += " UNION ";
      replacement += selectPrefix + " WHERE " + branches[bi];
    }
    pushPatch(
        out, sql, AntiPatternKind::CrossColumnOr, "AP005",
        "Cross-column OR predicate may prevent single-index seeks",
        "Splitting OR conditions across distinct columns into UNION lets the engine seek each index independently.",
        toks[sel.selectIdx].begin, toks[whereEnd - 1].end, std::move(replacement), false);
  }
}

void detectDeepOffset(const std::vector<Tok> &toks,
                      std::string_view sql,
                      std::size_t deepOffsetThreshold,
                      std::vector<RewritePatchSuggestion> &out) {
  std::string currentOrderCol;
  std::string currentLimit;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].text == ";") {
      currentOrderCol.clear();
      currentLimit.clear();
      continue;
    }
    if (toks[i].kind == TokenKind::Word && eqUpper(toks[i].text, "ORDER") &&
        i + 2 < toks.size() && eqUpper(toks[i + 1].text, "BY")) {
      std::size_t colEnd = i + 2;
      if (colEnd + 2 < toks.size() && toks[colEnd + 1].text == "." && isIdentToken(toks[colEnd + 2])) {
        colEnd += 2;
      }
      currentOrderCol = std::string(sql.substr(toks[i + 2].begin, toks[colEnd].end - toks[i + 2].begin));
      continue;
    }
    if (toks[i].kind == TokenKind::Word && eqUpper(toks[i].text, "LIMIT") &&
        i + 1 < toks.size() && toks[i + 1].kind == TokenKind::Number) {
      currentLimit = std::string(toks[i + 1].text);
      continue;
    }
    if (toks[i].kind == TokenKind::Word && eqUpper(toks[i].text, "OFFSET") &&
        i + 1 < toks.size() && toks[i + 1].kind == TokenKind::Number) {
      const long long offVal = std::strtoll(std::string(toks[i + 1].text).c_str(), nullptr, 10);
      if (offVal >= static_cast<long long>(deepOffsetThreshold)) {
        const std::string keyCol = currentOrderCol.empty() ? "id" : currentOrderCol;
        const std::string bareKey = bareLowerCol(keyCol);
        const std::string lim = currentLimit.empty() ? "50" : currentLimit;
        std::string replacement = "/* keyset pagination */ WHERE " + keyCol +
                                  " > :last_" + (bareKey.empty() ? "id" : bareKey) +
                                  " ORDER BY " + keyCol + " LIMIT " + lim;
        pushPatch(
            out, sql, AntiPatternKind::DeepOffset, "AP006",
            "Deep OFFSET (" + std::to_string(offVal) + ") degrades linearly",
            "Large OFFSET scans and discards preceding rows; use keyset/cursor pagination on an indexed column.",
            toks[i].begin, toks[i + 1].end, std::move(replacement), false);
      }
    }
  }
}

} // namespace

std::vector<RewritePatchSuggestion> detectSqlAntiPatterns(
    const cst::GreenNode &root,
    std::string_view sql,
    Dialect dialect,
    const CatalogSnapshot *catalog,
    std::size_t deepOffsetThreshold) {
  std::vector<RewritePatchSuggestion> patches;
  std::vector<Tok> toks;
  collectTokens(cst::SyntaxRef::root(&root, sql), toks);
  if (toks.empty()) return patches;

  detectSelectStarAndDistinct(toks, sql, dialect, catalog, patches);
  detectNonSargablePredicates(toks, sql, patches);
  detectNullableNotIn(toks, sql, patches);
  detectLeadingWildcardLike(toks, sql, dialect, patches);
  detectCrossColumnOr(toks, sql, patches);
  detectDeepOffset(toks, sql, deepOffsetThreshold, patches);

  std::sort(patches.begin(), patches.end(), [](const auto &a, const auto &b) {
    if (a.byteBegin != b.byteBegin) return a.byteBegin < b.byteBegin;
    return a.byteEnd < b.byteEnd;
  });
  return patches;
}

std::vector<RewritePatchSuggestion> detectSqlAntiPatterns(
    Dialect dialect,
    std::string_view sql,
    const CatalogSnapshot *catalog,
    std::size_t deepOffsetThreshold) {
  const auto parsed = cst::parseSqlCst(dialect, sql);
  if (!parsed.green) return {};
  return detectSqlAntiPatterns(*parsed.green, sql, dialect, catalog, deepOffsetThreshold);
}

std::string applyRewritePatches(
    std::string_view sql,
    const std::vector<RewritePatchSuggestion> &patches) {
  std::vector<const RewritePatchSuggestion *> sorted;
  sorted.reserve(patches.size());
  for (const auto &p : patches) {
    if (p.byteBegin <= p.byteEnd && p.byteEnd <= sql.size()) {
      sorted.push_back(&p);
    }
  }
  std::sort(sorted.begin(), sorted.end(), [](const auto *a, const auto *b) {
    if (a->byteBegin != b->byteBegin) return a->byteBegin > b->byteBegin;
    return a->byteEnd > b->byteEnd;
  });

  std::string out(sql);
  std::size_t lastAppliedBegin = out.size() + 1;
  for (const auto *p : sorted) {
    if (p->byteEnd > lastAppliedBegin) continue; // skip overlapping patch
    out.replace(p->byteBegin, p->byteEnd - p->byteBegin, p->replacementSql);
    lastAppliedBegin = p->byteBegin;
  }
  return out;
}

} // namespace quesail::sql::optimizer
