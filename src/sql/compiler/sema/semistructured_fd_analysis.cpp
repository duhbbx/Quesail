// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/semistructured_fd_analysis.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

struct Tok {
  lexer_bridge::BridgeTokenKind kind = lexer_bridge::BridgeTokenKind::Symbol;
  std::string_view raw;
  std::string unquoted;
  std::string upper;
  std::string lower;
};

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string unquoteSingle(std::string_view s) {
  if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::string unquoteIdent(std::string_view s) {
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                        (s.front() == '`' && s.back() == '`') ||
                        (s.front() == '[' && s.back() == ']'))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::vector<Tok> lexTokens(std::string_view sql, DialectProfile profile) {
  const auto res = lexer_bridge::lexForClient(sql, profile);
  std::vector<Tok> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == lexer_bridge::BridgeTokenKind::Comment) continue;
    Tok v;
    v.kind = t.kind;
    v.raw = sql.substr(t.begin, t.end - t.begin);
    if (t.kind == lexer_bridge::BridgeTokenKind::Identifier) {
      v.unquoted = unquoteIdent(v.raw);
    } else if (t.kind == lexer_bridge::BridgeTokenKind::String) {
      v.unquoted = unquoteSingle(v.raw);
    } else {
      v.unquoted = std::string(v.raw);
    }
    v.upper = lexer_bridge::toAsciiUpper(v.unquoted);
    v.lower = toLowerAscii(v.unquoted);
    out.push_back(std::move(v));
  }
  return out;
}

bool isWord(const Tok &t, std::string_view u) {
  return (t.kind == lexer_bridge::BridgeTokenKind::Word ||
          t.kind == lexer_bridge::BridgeTokenKind::Identifier) &&
         t.upper == u;
}

bool isSym(const Tok &t, std::string_view s) {
  return t.kind == lexer_bridge::BridgeTokenKind::Symbol && t.raw == s;
}

bool isIdent(const Tok &t) {
  return t.kind == lexer_bridge::BridgeTokenKind::Word ||
         t.kind == lexer_bridge::BridgeTokenKind::Identifier;
}

std::string joinPath(const std::vector<std::string> &segs) {
  std::string out;
  for (std::size_t i = 0; i < segs.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += segs[i];
  }
  return out;
}

std::size_t levenshtein(std::string_view a, std::string_view b) {
  const std::size_t n = a.size();
  const std::size_t m = b.size();
  std::vector<std::size_t> prev(m + 1), cur(m + 1);
  for (std::size_t j = 0; j <= m; ++j) prev[j] = j;
  for (std::size_t i = 1; i <= n; ++i) {
    cur[0] = i;
    for (std::size_t j = 1; j <= m; ++j) {
      const std::size_t cost = (std::tolower(static_cast<unsigned char>(a[i - 1])) ==
                                std::tolower(static_cast<unsigned char>(b[j - 1])))
                                   ? 0
                                   : 1;
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
    }
    prev.swap(cur);
  }
  return prev[m];
}

std::vector<std::string> splitJsonDollarPath(std::string_view rawPath) {
  std::vector<std::string> segs;
  std::string_view p = rawPath;
  if (!p.empty() && p.front() == '$') p.remove_prefix(1);
  if (!p.empty() && p.front() == '.') p.remove_prefix(1);
  if (!p.empty() && p.front() == '{' && p.back() == '}') {
    p = p.substr(1, p.size() - 2);
  }
  std::size_t start = 0;
  for (std::size_t i = 0; i <= p.size(); ++i) {
    if (i == p.size() || p[i] == '.' || p[i] == ',') {
      if (i > start) {
        std::string seg(p.substr(start, i - start));
        // Trim whitespace/quotes around segment.
        while (!seg.empty() && (seg.front() == ' ' || seg.front() == '"')) seg.erase(seg.begin());
        while (!seg.empty() && (seg.back() == ' ' || seg.back() == '"')) seg.pop_back();
        if (!seg.empty()) segs.push_back(std::move(seg));
      }
      start = i + 1;
    }
  }
  return segs;
}

ValueType inferCastType(std::string_view upperType) {
  if (upperType.find("INT") != std::string_view::npos) return ValueType::Integer;
  if (upperType.find("NUM") != std::string_view::npos ||
      upperType.find("DEC") != std::string_view::npos ||
      upperType.find("FLOAT") != std::string_view::npos ||
      upperType.find("DOUBLE") != std::string_view::npos) return ValueType::Decimal;
  if (upperType.find("BOOL") != std::string_view::npos) return ValueType::Boolean;
  if (upperType.find("CHAR") != std::string_view::npos ||
      upperType.find("TEXT") != std::string_view::npos) return ValueType::String;
  return ValueType::Unknown;
}

ValueType inferLiteralType(const Tok &t) {
  if (t.kind == lexer_bridge::BridgeTokenKind::Number) {
    return (t.raw.find('.') != std::string_view::npos) ? ValueType::Decimal : ValueType::Integer;
  }
  if (t.kind == lexer_bridge::BridgeTokenKind::String) {
    return ValueType::String;
  }
  if (t.upper == "TRUE" || t.upper == "FALSE") return ValueType::Boolean;
  if (t.upper == "NULL") return ValueType::Null;
  return ValueType::Unknown;
}

bool typesConflict(ValueType a, ValueType b) {
  if (a == ValueType::Unknown || b == ValueType::Unknown ||
      a == ValueType::Null || b == ValueType::Null) {
    return false;
  }
  const bool aNum = (a == ValueType::Integer || a == ValueType::Decimal);
  const bool bNum = (b == ValueType::Integer || b == ValueType::Decimal);
  if (aNum && bNum) return false;
  return a != b;
}

const char *valueTypeName(ValueType t) {
  switch (t) {
  case ValueType::Integer: return "Integer";
  case ValueType::Decimal: return "Decimal";
  case ValueType::String: return "String";
  case ValueType::Boolean: return "Boolean";
  case ValueType::Binary: return "Binary";
  case ValueType::Null: return "Null";
  case ValueType::Unknown: return "Unknown";
  }
  return "Unknown";
}

bool isColumnSetSuperset(const std::vector<std::string> &keyCols,
                         const std::set<std::string> &presentLower) {
  if (keyCols.empty()) return false;
  for (const auto &k : keyCols) {
    if (presentLower.count(toLowerAscii(k)) == 0) return false;
  }
  return true;
}

bool isTableUniqueByCols(const TableDefinition &tbl,
                         const std::set<std::string> &colsLower) {
  if (tbl.primaryKeyKnown && isColumnSetSuperset(tbl.primaryKey, colsLower)) {
    return true;
  }
  for (const auto &uq : tbl.strictUniqueKeys) {
    if (isColumnSetSuperset(uq, colsLower)) return true;
  }
  return false;
}

} // namespace

SemiStructuredAnalysisResult analyzeSemiStructuredPaths(DialectProfile profile,
                                                        std::string_view sql,
                                                        const CatalogSnapshot *catalog) {
  (void)catalog;
  SemiStructuredAnalysisResult result;
  const auto toks = lexTokens(sql, profile);

  // Track inferred schema keyed by "rootCol::a.b".
  std::map<std::string, std::size_t> indexByKey;
  std::set<std::string> declaredObjectKeys; // Keys explicitly created by JSON_OBJECT.
  std::map<std::string, std::vector<std::string>> rootToKnownLeaves;
  std::set<std::string> reportedConflicts;

  auto recordField = [&](const std::string &root,
                         const std::vector<std::string> &segs,
                         ValueType vt,
                         const std::string &hint,
                         bool fromObjectCtor) {
    if (segs.empty()) return;
    const std::string pathStr = joinPath(segs);
    const std::string key = toLowerAscii(root) + "::" + toLowerAscii(pathStr);
    if (fromObjectCtor) {
      declaredObjectKeys.insert(key);
    }
    auto &leaves = rootToKnownLeaves[toLowerAscii(root)];
    if (std::find(leaves.begin(), leaves.end(), pathStr) == leaves.end()) {
      leaves.push_back(pathStr);
    }
    auto it = indexByKey.find(key);
    if (it == indexByKey.end()) {
      SemiStructuredPathField f;
      f.rootColumn = root;
      f.pathSegments = segs;
      f.inferredType = vt;
      f.sourceHint = hint;
      indexByKey[key] = result.inferredSchema.size();
      result.inferredSchema.push_back(std::move(f));
    } else {
      auto &existing = result.inferredSchema[it->second];
      if (existing.inferredType == ValueType::Unknown) {
        existing.inferredType = vt;
      } else if (typesConflict(existing.inferredType, vt)) {
        if (reportedConflicts.insert(key).second) {
          SemiStructuredIssue issue;
          issue.code = "V16_JSON_TYPE_CONFLICT";
          issue.message = "Semi-structured path '" + root + "." + pathStr +
                          "' has conflicting inferred types: " +
                          valueTypeName(existing.inferredType) + " vs " + valueTypeName(vt) + ".";
          issue.rootColumn = root;
          issue.path = pathStr;
          issue.isError = false;
          result.issues.push_back(std::move(issue));
        }
      }
    }
  };

  auto inferTrailingType = [&](std::size_t afterIdx, ValueType &vtOut, std::string &hintOut) {
    // Look ahead for ::TYPE cast or comparison literal (=, >, <, >=, <=, !=, <>).
    if (afterIdx + 1 < toks.size() && isSym(toks[afterIdx], "::") && isIdent(toks[afterIdx + 1])) {
      vtOut = inferCastType(toks[afterIdx + 1].upper);
      hintOut = "cast::" + toks[afterIdx + 1].unquoted;
      return;
    }
    if (afterIdx + 1 < toks.size() &&
        (isSym(toks[afterIdx], "=") || isSym(toks[afterIdx], ">") || isSym(toks[afterIdx], "<") ||
         isSym(toks[afterIdx], ">=") || isSym(toks[afterIdx], "<=") ||
         isSym(toks[afterIdx], "!=") || isSym(toks[afterIdx], "<>"))) {
      const ValueType lit = inferLiteralType(toks[afterIdx + 1]);
      if (lit != ValueType::Unknown) {
        vtOut = lit;
        hintOut = "predicate_literal";
      }
    }
  };

  for (std::size_t i = 0; i < toks.size(); ++i) {
    // 1. JSON_OBJECT('k1', v1, 'k2', v2, ...)
    if (isWord(toks[i], "JSON_OBJECT") && i + 1 < toks.size() && isSym(toks[i + 1], "(")) {
      std::size_t j = i + 2;
      while (j + 2 < toks.size() && !isSym(toks[j], ")")) {
        if (toks[j].kind == lexer_bridge::BridgeTokenKind::String && isSym(toks[j + 1], ",")) {
          const std::string keyName = toks[j].unquoted;
          const ValueType vt = inferLiteralType(toks[j + 2]);
          recordField("json_object", {keyName}, vt, "JSON_OBJECT", true);
          j += 3;
          while (j < toks.size() && !isSym(toks[j], ",") && !isSym(toks[j], ")")) ++j;
          if (j < toks.size() && isSym(toks[j], ",")) ++j;
        } else {
          ++j;
        }
      }
      continue;
    }

    // 2. JSON_EXTRACT(col, '$.a.b') / JSON_UNQUOTE(JSON_EXTRACT(...))
    if ((isWord(toks[i], "JSON_EXTRACT") || isWord(toks[i], "JSON_VALUE")) &&
        i + 4 < toks.size() && isSym(toks[i + 1], "(") && isIdent(toks[i + 2]) &&
        isSym(toks[i + 3], ",") && toks[i + 4].kind == lexer_bridge::BridgeTokenKind::String) {
      std::string root = toks[i + 2].unquoted;
      std::size_t closePos = i + 5;
      while (closePos < toks.size() && !isSym(toks[closePos], ")")) ++closePos;
      if (closePos < toks.size()) ++closePos;
      ValueType vt = ValueType::Unknown;
      std::string hint = "JSON_EXTRACT";
      inferTrailingType(closePos, vt, hint);
      const auto segs = splitJsonDollarPath(toks[i + 4].unquoted);
      recordField(root, segs, vt, hint, false);
      continue;
    }

    // 3. PostgreSQL / MySQL arrow chains: col->'a'->>'b' or col->>'$.a.b' or col#>'{a,b}'
    if (isIdent(toks[i]) && i + 2 < toks.size() &&
        (isSym(toks[i + 1], "->") || isSym(toks[i + 1], "->>") ||
         isSym(toks[i + 1], "#>") || isSym(toks[i + 1], "#>>"))) {
      const std::string root = toks[i].unquoted;
      std::vector<std::string> segs;
      std::size_t k = i + 1;
      while (k + 1 < toks.size() &&
             (isSym(toks[k], "->") || isSym(toks[k], "->>") ||
              isSym(toks[k], "#>") || isSym(toks[k], "#>>"))) {
        if (toks[k + 1].kind == lexer_bridge::BridgeTokenKind::String) {
          const auto part = splitJsonDollarPath(toks[k + 1].unquoted);
          segs.insert(segs.end(), part.begin(), part.end());
        } else if (toks[k + 1].kind == lexer_bridge::BridgeTokenKind::Number) {
          segs.push_back(toks[k + 1].unquoted);
        } else {
          break;
        }
        k += 2;
      }
      if (!segs.empty()) {
        ValueType vt = ValueType::Unknown;
        std::string hint = "arrow_path";
        inferTrailingType(k, vt, hint);
        recordField(root, segs, vt, hint, false);
        i = k - 1;
      }
      continue;
    }

    // 4. Snowflake/DuckDB colon path: col:a.b[::TYPE]
    if (isIdent(toks[i]) && i + 2 < toks.size() && isSym(toks[i + 1], ":") && isIdent(toks[i + 2])) {
      const std::string root = toks[i].unquoted;
      std::vector<std::string> segs;
      std::size_t k = i + 2;
      while (k < toks.size() && isIdent(toks[k])) {
        segs.push_back(toks[k].unquoted);
        ++k;
        if (k < toks.size() && isSym(toks[k], ".")) {
          ++k;
          continue;
        }
        break;
      }
      ValueType vt = ValueType::Unknown;
      std::string hint = "variant_path";
      inferTrailingType(k, vt, hint);
      recordField(root, segs, vt, hint, false);
      i = k - 1;
    }
  }

  // Detect near-miss typos against declared JSON_OBJECT keys or sibling paths on same root.
  for (const auto &field : result.inferredSchema) {
    if (field.sourceHint == "JSON_OBJECT") continue;
    const std::string pathStr = joinPath(field.pathSegments);
    const std::string lowerPath = toLowerAscii(pathStr);
    // First check against JSON_OBJECT declared keys if any.
    bool matchedDeclared = false;
    std::string bestSuggestion;
    std::size_t bestDist = 3;
    for (const auto &dk : declaredObjectKeys) {
      const std::size_t sep = dk.find("::");
      if (sep == std::string::npos) continue;
      const std::string knownPath = dk.substr(sep + 2);
      if (knownPath == lowerPath) {
        matchedDeclared = true;
        break;
      }
      const std::size_t d = levenshtein(lowerPath, knownPath);
      if (d > 0 && d <= 2 && d < bestDist && knownPath.size() >= 3) {
        bestDist = d;
        bestSuggestion = knownPath;
      }
    }
    if (!matchedDeclared && !bestSuggestion.empty()) {
      SemiStructuredIssue issue;
      issue.code = "V16_JSON_PATH_TYPO";
      issue.message = "Semi-structured path '" + pathStr +
                      "' does not match known JSON_OBJECT schema. Did you mean '" +
                      bestSuggestion + "'?";
      issue.rootColumn = field.rootColumn;
      issue.path = pathStr;
      result.issues.push_back(std::move(issue));
    }
  }

  return result;
}

FunctionalDepReport analyzeFunctionalDependencies(DialectProfile profile,
                                                  std::string_view sql,
                                                  const CatalogSnapshot &catalog,
                                                  const NameResolutionContext &ctx) {
  FunctionalDepReport report;
  const auto toks = lexTokens(sql, profile);

  struct BoundTable {
    std::string aliasLower;
    TableDefinition def;
    bool isRightOfLeftJoin = false;
  };
  std::vector<BoundTable> tables;
  std::map<std::string, std::size_t> aliasToIdx;

  // Locate top-level clause positions.
  std::size_t selectPos = toks.size();
  std::size_t fromPos = toks.size();
  std::size_t wherePos = toks.size();
  std::size_t groupPos = toks.size();
  std::size_t havingPos = toks.size();
  std::size_t orderPos = toks.size();
  int depth = 0;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (isSym(toks[i], "(")) ++depth;
    else if (isSym(toks[i], ")")) { if (depth > 0) --depth; }
    if (depth != 0) continue;
    if (selectPos == toks.size() && isWord(toks[i], "SELECT")) selectPos = i;
    else if (fromPos == toks.size() && isWord(toks[i], "FROM")) fromPos = i;
    else if (wherePos == toks.size() && isWord(toks[i], "WHERE")) wherePos = i;
    else if (groupPos == toks.size() && isWord(toks[i], "GROUP")) groupPos = i;
    else if (havingPos == toks.size() && isWord(toks[i], "HAVING")) havingPos = i;
    else if (orderPos == toks.size() && isWord(toks[i], "ORDER")) orderPos = i;
  }

  const std::size_t fromEnd = std::min({wherePos, groupPos, havingPos, orderPos, toks.size()});
  bool hasLeftJoin = false;
  std::vector<std::pair<std::string, std::string>> onEquiPairs; // (lhsQualifier.col, rhsQualifier.col)

  if (fromPos < fromEnd) {
    std::size_t i = fromPos + 1;
    bool nextIsRightOfLeft = false;
    while (i < fromEnd) {
      if (isWord(toks[i], "LEFT")) {
        hasLeftJoin = true;
        nextIsRightOfLeft = true;
        ++i;
        continue;
      }
      if (isWord(toks[i], "INNER") || isWord(toks[i], "OUTER") || isWord(toks[i], "JOIN") ||
          isWord(toks[i], "CROSS") || isSym(toks[i], ",")) {
        ++i;
        continue;
      }
      if (isWord(toks[i], "ON")) {
        ++i;
        // Parse equijoin column pairs inside ON clause.
        while (i < fromEnd && !isWord(toks[i], "LEFT") && !isWord(toks[i], "RIGHT") &&
               !isWord(toks[i], "INNER") && !isWord(toks[i], "JOIN") &&
               !isWord(toks[i], "FULL") && !isWord(toks[i], "CROSS")) {
          if (i + 6 < fromEnd && isIdent(toks[i]) && isSym(toks[i + 1], ".") &&
              isIdent(toks[i + 2]) && isSym(toks[i + 3], "=") &&
              isIdent(toks[i + 4]) && isSym(toks[i + 5], ".") && isIdent(toks[i + 6])) {
            onEquiPairs.emplace_back(toks[i].lower + "." + toks[i + 2].lower,
                                     toks[i + 4].lower + "." + toks[i + 6].lower);
            i += 7;
            continue;
          }
          ++i;
        }
        continue;
      }
      if (isIdent(toks[i])) {
        std::vector<std::string> qname;
        qname.push_back(toks[i].unquoted);
        ++i;
        while (i + 1 < fromEnd && isSym(toks[i], ".") && isIdent(toks[i + 1])) {
          qname.push_back(toks[i + 1].unquoted);
          i += 2;
        }
        std::string alias = toLowerAscii(qname.back());
        if (i < fromEnd && isWord(toks[i], "AS") && i + 1 < fromEnd && isIdent(toks[i + 1])) {
          alias = toks[i + 1].lower;
          i += 2;
        } else if (i < fromEnd && isIdent(toks[i]) && !isWord(toks[i], "ON") &&
                   !isWord(toks[i], "LEFT") && !isWord(toks[i], "RIGHT") &&
                   !isWord(toks[i], "INNER") && !isWord(toks[i], "JOIN") &&
                   !isWord(toks[i], "WHERE") && !isWord(toks[i], "GROUP") &&
                   !isWord(toks[i], "ORDER") && !isWord(toks[i], "CROSS") &&
                   !isWord(toks[i], "FULL")) {
          alias = toks[i].lower;
          ++i;
        }
        if (auto found = catalog.findTable(ctx, qname)) {
          aliasToIdx[alias] = tables.size();
          aliasToIdx[toLowerAscii(found->name)] = tables.size();
          BoundTable bt;
          bt.aliasLower = alias;
          bt.def = *found;
          bt.isRightOfLeftJoin = nextIsRightOfLeft;
          tables.push_back(std::move(bt));
        }
        nextIsRightOfLeft = false;
        continue;
      }
      ++i;
    }
  }

  // 1. Join Fan-out classification from equijoin keys vs PK / strictUniqueKeys.
  if (tables.size() >= 2 && !onEquiPairs.empty()) {
    std::map<std::size_t, std::set<std::string>> joinColsByTable;
    for (const auto &p : onEquiPairs) {
      auto record = [&](const std::string &qualCol) {
        const std::size_t dot = qualCol.find('.');
        if (dot == std::string::npos) return;
        const std::string q = qualCol.substr(0, dot);
        const std::string c = qualCol.substr(dot + 1);
        auto it = aliasToIdx.find(q);
        if (it != aliasToIdx.end()) {
          joinColsByTable[it->second].insert(c);
        }
      };
      record(p.first);
      record(p.second);
    }
    if (joinColsByTable.count(0) > 0 && joinColsByTable.count(1) > 0) {
      const bool leftUnique = isTableUniqueByCols(tables[0].def, joinColsByTable[0]);
      const bool rightUnique = isTableUniqueByCols(tables[1].def, joinColsByTable[1]);
      if (leftUnique && rightUnique) {
        report.joinFanout = JoinFanoutKind::OneToOne;
        report.fdExplanations.push_back("Both join sides match PK/UNIQUE keys (1:1).");
      } else if (!leftUnique && rightUnique) {
        report.joinFanout = JoinFanoutKind::ManyToOne;
        report.fdExplanations.push_back("Right join side is unique (N:1, no row fan-out).");
      } else if (leftUnique && !rightUnique) {
        report.joinFanout = JoinFanoutKind::OneToMany;
        report.fdExplanations.push_back("Left join side is unique while right is not (1:N fan-out).");
      } else {
        report.joinFanout = JoinFanoutKind::ManyToMany;
        report.fdExplanations.push_back("Neither join side covers a PK/UNIQUE key (N:M fan-out hazard).");
      }
    }
  }

  // 2. 3VL LEFT JOIN null-rejection detection in WHERE clause.
  const std::size_t whereEnd = std::min({groupPos, havingPos, orderPos, toks.size()});
  if (hasLeftJoin && wherePos < whereEnd) {
    std::set<std::string> rightAliases;
    for (const auto &bt : tables) {
      if (bt.isRightOfLeftJoin) {
        rightAliases.insert(bt.aliasLower);
        rightAliases.insert(toLowerAscii(bt.def.name));
      }
    }
    for (std::size_t i = wherePos + 1; i + 2 < whereEnd; ++i) {
      // Skip COALESCE/IFNULL wrappers: COALESCE(r.col, 0) = 0 is NOT null-rejecting.
      if (i > wherePos + 1 && isSym(toks[i - 1], "(")) {
        if (i >= wherePos + 2 &&
            (isWord(toks[i - 2], "COALESCE") || isWord(toks[i - 2], "IFNULL") ||
             isWord(toks[i - 2], "NVL") || isWord(toks[i - 2], "ISNULL"))) {
          continue;
        }
      }
      if (isIdent(toks[i]) && isSym(toks[i + 1], ".") && isIdent(toks[i + 2]) &&
          rightAliases.count(toks[i].lower) > 0) {
        const std::string ref = toks[i].unquoted + "." + toks[i + 2].unquoted;
        const std::size_t opIdx = i + 3;
        if (opIdx >= whereEnd) continue;
        // IS NULL is NULL-preserving, NOT null-rejecting!
        if (isWord(toks[opIdx], "IS") && opIdx + 1 < whereEnd && isWord(toks[opIdx + 1], "NULL")) {
          continue;
        }
        const bool isNullRejectOp =
            isSym(toks[opIdx], "=") || isSym(toks[opIdx], ">") || isSym(toks[opIdx], "<") ||
            isSym(toks[opIdx], ">=") || isSym(toks[opIdx], "<=") || isSym(toks[opIdx], "!=") ||
            isSym(toks[opIdx], "<>") || isWord(toks[opIdx], "LIKE") || isWord(toks[opIdx], "IN") ||
            (isWord(toks[opIdx], "IS") && opIdx + 2 < whereEnd &&
             isWord(toks[opIdx + 1], "NOT") && isWord(toks[opIdx + 2], "NULL"));
        if (isNullRejectOp) {
          std::string pred = ref + " " + toks[opIdx].unquoted;
          if (opIdx + 1 < whereEnd) pred += " " + std::string(toks[opIdx + 1].raw);
          report.outerJoinDowngradableToInner = true;
          report.nullRejectingPredicates.push_back(std::move(pred));
          report.fdExplanations.push_back(
              "WHERE predicate on right table '" + ref +
              "' rejects NULL-padded rows; LEFT JOIN behaves as INNER JOIN.");
        }
      }
    }
  }

  // 3. FD-aware ONLY_FULL_GROUP_BY validation.
  if (groupPos < orderPos && !tables.empty()) {
    const std::size_t groupEnd = std::min({havingPos, orderPos, toks.size()});
    std::set<std::string> groupedCols;
    std::map<std::size_t, std::set<std::string>> groupedByTable;
    for (std::size_t i = groupPos + 1; i < groupEnd; ++i) {
      if (isWord(toks[i], "BY") || isSym(toks[i], ",")) continue;
      if (i + 2 < groupEnd && isIdent(toks[i]) && isSym(toks[i + 1], ".") && isIdent(toks[i + 2])) {
        const std::string c = toks[i + 2].lower;
        groupedCols.insert(c);
        auto it = aliasToIdx.find(toks[i].lower);
        if (it != aliasToIdx.end()) groupedByTable[it->second].insert(c);
        i += 2;
      } else if (isIdent(toks[i])) {
        groupedCols.insert(toks[i].lower);
        groupedByTable[0].insert(toks[i].lower);
      }
    }
    // Check which tables are functionally determined by grouped PK / unique key.
    std::set<std::size_t> functionallyDeterminedTables;
    for (std::size_t tIdx = 0; tIdx < tables.size(); ++tIdx) {
      auto it = groupedByTable.find(tIdx);
      if (it != groupedByTable.end() && isTableUniqueByCols(tables[tIdx].def, it->second)) {
        functionallyDeterminedTables.insert(tIdx);
        report.fdExplanations.push_back(
            "Table '" + tables[tIdx].def.name + "' is functionally determined by GROUP BY key.");
      }
    }
    // Inspect non-aggregated SELECT list columns.
    const std::size_t selEnd = std::min(fromPos, toks.size());
    int aggDepth = 0;
    int pDepth = 0;
    for (std::size_t i = selectPos + 1; i < selEnd; ++i) {
      if (isWord(toks[i], "DISTINCT") || isWord(toks[i], "ALL")) continue;
      if (isWord(toks[i], "AS") && i + 1 < selEnd && isIdent(toks[i + 1])) {
        ++i;
        continue;
      }
      if ((isWord(toks[i], "COUNT") || isWord(toks[i], "SUM") || isWord(toks[i], "AVG") ||
           isWord(toks[i], "MIN") || isWord(toks[i], "MAX")) &&
          i + 1 < selEnd && isSym(toks[i + 1], "(")) {
        aggDepth = pDepth + 1;
        continue;
      }
      if (isSym(toks[i], "(")) { ++pDepth; continue; }
      if (isSym(toks[i], ")")) {
        if (pDepth == aggDepth) aggDepth = 0;
        if (pDepth > 0) --pDepth;
        continue;
      }
      if (aggDepth > 0 || isSym(toks[i], ",") || isSym(toks[i], "*")) continue;

      std::size_t targetTable = 0;
      std::string colLower;
      std::string display;
      if (i + 2 < selEnd && isIdent(toks[i]) && isSym(toks[i + 1], ".") && isIdent(toks[i + 2])) {
        auto it = aliasToIdx.find(toks[i].lower);
        if (it != aliasToIdx.end()) targetTable = it->second;
        colLower = toks[i + 2].lower;
        display = toks[i].unquoted + "." + toks[i + 2].unquoted;
        i += 2;
      } else if (isIdent(toks[i])) {
        colLower = toks[i].lower;
        display = toks[i].unquoted;
      } else {
        continue;
      }
      if (groupedCols.count(colLower) > 0) continue;
      if (functionallyDeterminedTables.count(targetTable) > 0) continue;
      report.onlyFullGroupByValid = false;
      report.groupByViolations.push_back(display);
    }
  }

  // Proven unique output columns from primary key / strict unique keys of driving table.
  if (!tables.empty()) {
    for (const auto &pk : tables[0].def.primaryKey) {
      report.provenUniqueOutputColumns.push_back(tables[0].def.name + "." + pk);
    }
  }

  return report;
}

const char *joinFanoutKindName(JoinFanoutKind kind) noexcept {
  switch (kind) {
  case JoinFanoutKind::OneToOne: return "OneToOne";
  case JoinFanoutKind::ManyToOne: return "ManyToOne";
  case JoinFanoutKind::OneToMany: return "OneToMany";
  case JoinFanoutKind::ManyToMany: return "ManyToMany";
  case JoinFanoutKind::Unknown: return "Unknown";
  }
  return "Unknown";
}

} // namespace quesail::sql::compiler
