// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string unquoteIdent(std::string_view raw) {
  if (raw.size() >= 2 &&
      ((raw.front() == '"' && raw.back() == '"') ||
       (raw.front() == '`' && raw.back() == '`') ||
       (raw.front() == '[' && raw.back() == ']'))) {
    return std::string(raw.substr(1, raw.size() - 2));
  }
  return std::string(raw);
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

struct LexTok {
  lexer_bridge::BridgeTokenKind kind = lexer_bridge::BridgeTokenKind::Symbol;
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string unquoted;
  std::string upper;
  std::string lower;
};

std::vector<LexTok> lexNoComments(std::string_view sql, DialectProfile profile) {
  const auto res = lexer_bridge::lexForClient(sql, profile);
  std::vector<LexTok> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == lexer_bridge::BridgeTokenKind::Comment) continue;
    LexTok lt;
    lt.kind = t.kind;
    lt.begin = t.begin;
    lt.end = t.end;
    const std::string_view raw = sql.substr(t.begin, t.end - t.begin);
    lt.unquoted = (t.kind == lexer_bridge::BridgeTokenKind::Identifier)
                      ? unquoteIdent(raw)
                      : std::string(raw);
    lt.upper = lexer_bridge::toAsciiUpper(lt.unquoted);
    lt.lower = toLowerAscii(lt.unquoted);
    out.push_back(std::move(lt));
  }
  return out;
}

bool isIdentTok(const LexTok &t) {
  return t.kind == lexer_bridge::BridgeTokenKind::Word ||
         t.kind == lexer_bridge::BridgeTokenKind::Identifier;
}

std::vector<std::string> extractTablesFromSql(const std::vector<LexTok> &toks) {
  std::vector<std::string> tables;
  std::set<std::string> seen;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].upper == "FROM" || toks[i].upper == "JOIN" || toks[i].upper == "INTO") {
      std::size_t k = i + 1;
      if (k < toks.size() && toks[k].unquoted == "(") continue;
      if (k < toks.size() && isIdentTok(toks[k])) {
        std::string name = toks[k].unquoted;
        while (k + 2 < toks.size() && toks[k + 1].unquoted == "." && isIdentTok(toks[k + 2])) {
          name = toks[k + 2].unquoted;
          k += 2;
        }
        const std::string low = toLowerAscii(name);
        if (seen.insert(low).second) tables.push_back(std::move(name));
      }
    }
  }
  return tables;
}

const char *valueTypeLabel(ValueType vt) {
  switch (vt) {
  case ValueType::Integer: return "INT";
  case ValueType::Decimal: return "DECIMAL";
  case ValueType::Boolean: return "BOOL";
  case ValueType::String: return "STRING";
  case ValueType::Binary: return "BINARY";
  case ValueType::Null: return "NULL";
  case ValueType::Unknown: return "UNKNOWN";
  }
  return "UNKNOWN";
}

} // namespace

std::vector<FkJoinSuggestion> suggestFkGraphJoins(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx,
    std::size_t maxHops) {
  std::vector<FkJoinSuggestion> suggestions;
  if (maxHops == 0) return suggestions;

  const auto toks = lexNoComments(sql, profile);
  const auto existingTables = extractTablesFromSql(toks);
  if (existingTables.empty()) return suggestions;

  const auto relations = catalog.listRelations(ctx, 256);
  std::map<std::string, std::string> canonicalName;
  std::map<std::string, std::vector<FkJoinHop>> adj;

  for (const auto &tbl : relations) {
    const std::string fromLow = toLowerAscii(tbl.name);
    canonicalName[fromLow] = tbl.name;
    for (const auto &fk : tbl.foreignKeys) {
      if (fk.columns.empty() || fk.refTable.empty() || fk.refColumns.empty()) continue;
      const std::string toLow = toLowerAscii(fk.refTable);
      if (canonicalName.count(toLow) == 0) canonicalName[toLow] = fk.refTable;
      adj[fromLow].push_back(FkJoinHop{tbl.name, fk.columns.front(), fk.refTable, fk.refColumns.front()});
      adj[toLow].push_back(FkJoinHop{fk.refTable, fk.refColumns.front(), tbl.name, fk.columns.front()});
    }
  }

  std::set<std::string> visited;
  struct BfsNode {
    std::string tableLow;
    std::vector<FkJoinHop> path;
  };
  std::queue<BfsNode> q;

  for (const auto &et : existingTables) {
    const std::string low = toLowerAscii(et);
    if (visited.insert(low).second) {
      q.push(BfsNode{low, {}});
    }
  }

  while (!q.empty()) {
    BfsNode cur = std::move(q.front());
    q.pop();
    if (cur.path.size() >= maxHops) continue;

    auto it = adj.find(cur.tableLow);
    if (it == adj.end()) continue;
    for (const auto &hop : it->second) {
      const std::string nextLow = toLowerAscii(hop.toTable);
      if (visited.count(nextLow) > 0) continue;
      visited.insert(nextLow);

      std::vector<FkJoinHop> nextPath = cur.path;
      nextPath.push_back(hop);

      std::ostringstream os;
      for (std::size_t h = 0; h < nextPath.size(); ++h) {
        if (h > 0) os << "\n";
        os << "JOIN " << nextPath[h].toTable << " ON "
           << nextPath[h].fromTable << "." << nextPath[h].fromColumn
           << " = " << nextPath[h].toTable << "." << nextPath[h].toColumn;
      }

      FkJoinSuggestion sug;
      sug.targetTable = canonicalName.count(nextLow) ? canonicalName[nextLow] : hop.toTable;
      sug.hopCount = nextPath.size();
      sug.path = nextPath;
      sug.joinClauseSql = os.str();
      sug.score = 100.0 / static_cast<double>(sug.hopCount);
      suggestions.push_back(std::move(sug));

      q.push(BfsNode{nextLow, std::move(nextPath)});
    }
  }

  std::sort(suggestions.begin(), suggestions.end(),
            [](const FkJoinSuggestion &a, const FkJoinSuggestion &b) {
              if (a.hopCount != b.hopCount) return a.hopCount < b.hopCount;
              return a.targetTable < b.targetTable;
            });
  return suggestions;
}

PostfixExpansion expandPostfixTemplate(
    DialectProfile profile,
    std::string_view sql,
    std::size_t cursorOffset) {
  PostfixExpansion exp;
  const std::size_t end = std::min(cursorOffset, sql.size());
  if (end < 3) return exp;

  // Scan trigger word after last '.' before cursorOffset.
  std::size_t trigEnd = end;
  std::size_t trigStart = trigEnd;
  while (trigStart > 0 && std::isalpha(static_cast<unsigned char>(sql[trigStart - 1])) != 0) {
    --trigStart;
  }
  if (trigStart == 0 || trigStart == trigEnd || sql[trigStart - 1] != '.') return exp;
  const std::string trigger = toLowerAscii(sql.substr(trigStart, trigEnd - trigStart));
  const std::size_t dotPos = trigStart - 1;

  // Scan receiver identifier/qualified name before dot.
  std::size_t recvStart = dotPos;
  while (recvStart > 0) {
    const unsigned char c = static_cast<unsigned char>(sql[recvStart - 1]);
    if (std::isalnum(c) != 0 || c == '_' || c == '.') {
      --recvStart;
    } else {
      break;
    }
  }
  if (recvStart == dotPos) return exp;
  const std::string receiver(sql.substr(recvStart, dotPos - recvStart));

  std::string replacement;
  if (trigger == "sel") {
    replacement = "SELECT * FROM " + receiver;
  } else if (trigger == "cnt") {
    replacement = "SELECT COUNT(*) FROM " + receiver;
  } else if (trigger == "grp") {
    replacement = "GROUP BY " + receiver;
  } else if (trigger == "ord") {
    replacement = "ORDER BY " + receiver + " DESC";
  } else if (trigger == "lim") {
    const auto &spec = dialectSpecFor(profile.dialect);
    if (spec.isFamily(DialectFamily::SqlServer)) {
      replacement = "SELECT TOP 100 * FROM " + receiver;
    } else if (spec.isFamily(DialectFamily::Oracle)) {
      replacement = "SELECT * FROM " + receiver + " FETCH FIRST 100 ROWS ONLY";
    } else {
      replacement = "SELECT * FROM " + receiver + " LIMIT 100";
    }
  } else if (trigger == "nn") {
    replacement = receiver + " IS NOT NULL";
  } else if (trigger == "null") {
    replacement = receiver + " IS NULL";
  } else if (trigger == "coalesce") {
    replacement = "COALESCE(" + receiver + ", 0)";
  } else if (trigger == "cast") {
    replacement = "CAST(" + receiver + " AS BIGINT)";
  } else if (trigger == "in") {
    replacement = receiver + " IN ()";
  } else {
    return exp;
  }

  exp.matched = true;
  exp.templateName = trigger;
  exp.edit = TextEdit{SourceRange{recvStart, trigEnd}, replacement};
  exp.previewSql = std::string(sql.substr(0, recvStart)) + replacement + std::string(sql.substr(trigEnd));
  return exp;
}

std::vector<SemanticInlayHint> computeSemanticInlayHints(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx) {
  std::vector<SemanticInlayHint> hints;
  const auto toks = lexNoComments(sql, profile);

  // 1. INSERT INTO tbl [(c1, c2, ...)] VALUES (v1, v2, ...), (...)
  for (std::size_t i = 0; i + 3 < toks.size(); ++i) {
    if (toks[i].upper != "INSERT") continue;
    std::size_t k = i + 1;
    if (k < toks.size() && toks[k].upper == "INTO") ++k;
    if (k >= toks.size() || !isIdentTok(toks[k])) continue;
    std::vector<std::string> qname;
    qname.push_back(toks[k].unquoted);
    ++k;
    while (k + 1 < toks.size() && toks[k].unquoted == "." && isIdentTok(toks[k + 1])) {
      qname.push_back(toks[k + 1].unquoted);
      k += 2;
    }

    std::vector<std::string> colNames;
    if (k < toks.size() && toks[k].unquoted == "(") {
      ++k;
      while (k < toks.size() && toks[k].unquoted != ")") {
        if (isIdentTok(toks[k])) colNames.push_back(toks[k].unquoted);
        ++k;
      }
      if (k < toks.size() && toks[k].unquoted == ")") ++k;
    } else if (auto tbl = catalog.findTable(ctx, qname)) {
      for (const auto &c : tbl->columns) colNames.push_back(c.name);
    }

    if (k >= toks.size() || toks[k].upper != "VALUES" || colNames.empty()) continue;
    ++k;

    while (k < toks.size() && toks[k].unquoted == "(") {
      ++k;
      std::size_t slot = 0;
      int depth = 0;
      bool atSlotStart = true;
      while (k < toks.size()) {
        if (toks[k].unquoted == ")" && depth == 0) {
          ++k;
          break;
        }
        if (atSlotStart && slot < colNames.size()) {
          hints.push_back(SemanticInlayHint{
              SemanticInlayHintKind::InsertColumnName,
              toks[k].begin,
              colNames[slot] + ":",
              "INSERT target column '" + colNames[slot] + "'"});
          atSlotStart = false;
        }
        if (toks[k].unquoted == "(") ++depth;
        else if (toks[k].unquoted == ")" && depth > 0) --depth;
        else if (toks[k].unquoted == "," && depth == 0) {
          ++slot;
          atSlotStart = true;
        }
        ++k;
      }
      if (k < toks.size() && toks[k].unquoted == ",") ++k;
    }
  }

  // 2. Implicit type cast hints on simple comparisons `col <op> literal`.
  std::map<std::string, ValueType> colTypes;
  for (const auto &tname : extractTablesFromSql(toks)) {
    if (auto tbl = catalog.findTable(ctx, {tname})) {
      for (const auto &c : tbl->columns) {
        colTypes[c.name] = c.type;
        colTypes[toLowerAscii(c.name)] = c.type;
      }
    }
  }
  for (std::size_t i = 0; i + 2 < toks.size(); ++i) {
    if (!isIdentTok(toks[i])) continue;
    const std::string &op = toks[i + 1].unquoted;
    if (op != "=" && op != "!=" && op != "<>" && op != "<" && op != ">" && op != "<=" && op != ">=") {
      continue;
    }
    auto it = colTypes.find(toks[i].lower);
    if (it == colTypes.end()) continue;
    const ValueType colVt = it->second;
    const auto &rhs = toks[i + 2];
    const bool colIsNum = (colVt == ValueType::Integer || colVt == ValueType::Decimal);
    const bool colIsStr = (colVt == ValueType::String);
    if (colIsNum && rhs.kind == lexer_bridge::BridgeTokenKind::String) {
      hints.push_back(SemanticInlayHint{
          SemanticInlayHintKind::ImplicitTypeCast,
          rhs.begin,
          std::string("CAST(STRING->") + valueTypeLabel(colVt) + ")",
          "Implicit conversion from string literal to numeric column '" + toks[i].unquoted + "'"});
    } else if (colIsStr && rhs.kind == lexer_bridge::BridgeTokenKind::Number) {
      hints.push_back(SemanticInlayHint{
          SemanticInlayHintKind::ImplicitTypeCast,
          rhs.begin,
          "CAST(NUM->STRING)",
          "Implicit conversion from numeric literal to string column '" + toks[i].unquoted + "'"});
    }
  }

  return hints;
}

AiValidationReport validateAiSqlCandidate(
    DialectProfile profile,
    std::string_view aiSql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx) {
  AiValidationReport report;
  report.originalSql = std::string(aiSql);
  report.repairedSql = std::string(aiSql);

  LanguageOptions lang;
  const auto comp = compile(profile.dialect, report.originalSql, lang, &catalog, ctx);
  if (comp && comp->ok() && comp->diagnostics.empty()) {
    report.valid = true;
    return report;
  }

  const auto relations = catalog.listRelations(ctx, 256);
  std::vector<std::string> allTableNames;
  std::vector<std::string> allColNames;
  for (const auto &tbl : relations) {
    allTableNames.push_back(tbl.name);
    for (const auto &c : tbl.columns) {
      if (std::find(allColNames.begin(), allColNames.end(), c.name) == allColNames.end()) {
        allColNames.push_back(c.name);
      }
    }
  }

  auto findClosest = [](const std::string &ident, const std::vector<std::string> &candidates) {
    std::string best;
    std::size_t bestDist = 4; // max distance 3
    for (const auto &cand : candidates) {
      const std::size_t d = levenshtein(ident, cand);
      if (d > 0 && d < bestDist) {
        bestDist = d;
        best = cand;
      }
    }
    return best;
  };

  std::vector<TextEdit> edits;
  if (comp) {
    for (const auto &diag : comp->diagnostics) {
      AiValidationIssue issue;
      issue.range = diag.range;
      issue.message = diag.message;
      if (diag.range.begin < aiSql.size() && diag.range.end <= aiSql.size() &&
          diag.range.end > diag.range.begin) {
        issue.identifier = std::string(aiSql.substr(diag.range.begin, diag.range.end - diag.range.begin));
      }

      if (diag.code == DiagnosticCode::UnknownTable) {
        issue.kind = AiHallucinationKind::UnknownTable;
        issue.suggestedReplacement = findClosest(issue.identifier, allTableNames);
      } else if (diag.code == DiagnosticCode::UnknownColumn) {
        issue.kind = AiHallucinationKind::UnknownColumn;
        issue.suggestedReplacement = findClosest(issue.identifier, allColNames);
      } else if (diag.code == DiagnosticCode::UnsupportedSyntax) {
        issue.kind = AiHallucinationKind::DialectMismatch;
      } else {
        issue.kind = AiHallucinationKind::SyntaxError;
      }

      if (!issue.suggestedReplacement.empty() && issue.range.end > issue.range.begin) {
        edits.push_back(TextEdit{issue.range, issue.suggestedReplacement});
      }
      report.issues.push_back(std::move(issue));
    }
  }

  // Apply edits right-to-left and re-compile to verify auto-repair.
  if (!edits.empty()) {
    std::sort(edits.begin(), edits.end(),
              [](const TextEdit &a, const TextEdit &b) {
                return a.range.begin > b.range.begin;
              });
    std::string repaired = report.originalSql;
    std::size_t lastBegin = repaired.size() + 1;
    for (const auto &e : edits) {
      if (e.range.end <= lastBegin && e.range.end <= repaired.size()) {
        repaired.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
        lastBegin = e.range.begin;
      }
    }
    report.repairedSql = repaired;
    const auto recomp = compile(profile.dialect, report.repairedSql, lang, &catalog, ctx);
    if (recomp && recomp->ok() && recomp->diagnostics.empty()) {
      report.autoRepaired = true;
    }
  }

  return report;
}

} // namespace quesail::sql::compiler
