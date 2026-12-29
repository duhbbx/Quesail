// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lint_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/refinement_type_analysis.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool wordIs(const Token &t, std::string_view upperWord) {
  return t.kind == TokenKind::Word && upperAscii(t.value) == upperWord;
}

bool symIs(const Token &t, std::string_view sym) {
  return t.kind == TokenKind::Symbol && t.value == sym;
}

bool isClauseTerminatorWord(const std::string &up) {
  return up == "GROUP" || up == "HAVING" || up == "ORDER" || up == "LIMIT" ||
         up == "OFFSET" || up == "FETCH" || up == "UNION" || up == "INTERSECT" ||
         up == "EXCEPT" || up == "QUALIFY" || up == "WINDOW" || up == "RETURNING";
}

bool isAggregateFnUpper(const std::string &up) {
  return up == "COUNT" || up == "SUM" || up == "AVG" || up == "MIN" || up == "MAX";
}

bool isNullRejectingOp(const Token &t) {
  if (t.kind == TokenKind::Symbol) {
    return t.value == "=" || t.value == "<>" || t.value == "!=" ||
           t.value == "<" || t.value == "<=" || t.value == ">" ||
           t.value == ">=";
  }
  if (t.kind == TokenKind::Word) {
    const std::string up = upperAscii(t.value);
    return up == "LIKE" || up == "ILIKE" || up == "IN" || up == "BETWEEN";
  }
  return false;
}

bool isNullCoalesceWrapper(const std::vector<Token> &toks, std::size_t idx) {
  // Check if `toks[idx]` is inside `COALESCE(...)`, `NVL(...)`, or `IFNULL(...)`
  int depth = 0;
  for (std::size_t j = idx; j > 0;) {
    --j;
    const auto &t = toks[j];
    if (symIs(t, ")")) {
      ++depth;
    } else if (symIs(t, "(")) {
      if (depth == 0) {
        if (j > 0 && toks[j - 1].kind == TokenKind::Word) {
          const std::string fn = upperAscii(toks[j - 1].value);
          if (fn == "COALESCE" || fn == "NVL" || fn == "IFNULL")
            return true;
        }
        return false;
      }
      --depth;
    } else if (symIs(t, ";")) {
      return false;
    }
  }
  return false;
}

bool isTableAliasStopWord(const std::string &up) {
  return up == "ON" || up == "USING" || up == "WHERE" || up == "JOIN" ||
         up == "LEFT" || up == "RIGHT" || up == "INNER" || up == "FULL" ||
         up == "CROSS" || up == "NATURAL" || up == "OUTER" || up == "SET" ||
         up == "GROUP" || up == "ORDER" || up == "HAVING" || up == "UNION" ||
         up == "INTERSECT" || up == "EXCEPT" || up == "LIMIT" || up == "OFFSET" ||
         up == "FETCH" || up == "VALUES";
}

// QSQL050: LEFT [OUTER] JOIN right-table non-NULL-preserving filter in WHERE.
void checkLeftJoinRightFilter(const std::vector<Token> &code,
                              std::vector<Diagnostic> &out) {
  const std::size_t n = code.size();
  // Analyze each top-level statement slice separated by ';'.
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

    // Collect LEFT [OUTER] JOIN target names/aliases -> LEFT [OUTER] range at paren depth 0.
    std::map<std::string, SourceRange> leftJoinAliases;
    pd = 0;
    std::size_t whereIdx = stmtEnd;
    for (std::size_t i = stmtBegin; i < stmtEnd; ++i) {
      if (symIs(code[i], "(")) { ++pd; continue; }
      if (symIs(code[i], ")") && pd > 0) { --pd; continue; }
      if (pd != 0) continue;

      if (wordIs(code[i], "WHERE") && whereIdx == stmtEnd) {
        whereIdx = i;
        break;
      }
      if (wordIs(code[i], "LEFT")) {
        std::size_t k = i + 1;
        std::size_t leftKwEnd = code[i].range.end;
        if (k < stmtEnd && wordIs(code[k], "OUTER")) {
          leftKwEnd = code[k].range.end;
          ++k;
        }
        if (k < stmtEnd && wordIs(code[k], "JOIN")) {
          const SourceRange leftRange{code[i].range.begin, leftKwEnd};
          ++k;
          std::string targetName;
          if (k < stmtEnd && symIs(code[k], "(")) {
            int subDepth = 1;
            ++k;
            while (k < stmtEnd && subDepth > 0) {
              if (symIs(code[k], "(")) ++subDepth;
              else if (symIs(code[k], ")")) --subDepth;
              ++k;
            }
          } else {
            // [schema.]table
            while (k < stmtEnd &&
                   (code[k].kind == TokenKind::Word || code[k].kind == TokenKind::Identifier)) {
              targetName = upperAscii(code[k].value);
              ++k;
              if (k < stmtEnd && symIs(code[k], ".")) ++k;
              else break;
            }
          }
          if (k < stmtEnd && wordIs(code[k], "AS")) ++k;
          if (k < stmtEnd &&
              (code[k].kind == TokenKind::Word || code[k].kind == TokenKind::Identifier) &&
              !isTableAliasStopWord(upperAscii(code[k].value))) {
            leftJoinAliases[upperAscii(code[k].value)] = leftRange;
          } else if (!targetName.empty()) {
            leftJoinAliases[targetName] = leftRange;
          }
        }
      }
    }

    if (!leftJoinAliases.empty() && whereIdx < stmtEnd) {
      // Find end of top-level WHERE clause.
      std::size_t whereEnd = whereIdx + 1;
      pd = 0;
      bool hasTopLevelOr = false;
      for (; whereEnd < stmtEnd; ++whereEnd) {
        if (symIs(code[whereEnd], "(")) { ++pd; continue; }
        if (symIs(code[whereEnd], ")") && pd > 0) { --pd; continue; }
        if (pd != 0) continue;
        if (code[whereEnd].kind == TokenKind::Word) {
          const std::string up = upperAscii(code[whereEnd].value);
          if (isClauseTerminatorWord(up)) break;
          if (up == "OR") hasTopLevelOr = true;
        }
      }
      if (!hasTopLevelOr) {
        pd = 0;
        for (std::size_t i = whereIdx + 1; i + 2 < whereEnd; ++i) {
          if (symIs(code[i], "(")) { ++pd; continue; }
          if (symIs(code[i], ")") && pd > 0) { --pd; continue; }
          if (pd != 0) continue;
          if ((code[i].kind == TokenKind::Word || code[i].kind == TokenKind::Identifier) &&
              symIs(code[i + 1], ".") &&
              (code[i + 2].kind == TokenKind::Word || code[i + 2].kind == TokenKind::Identifier)) {
            const std::string qualifier = upperAscii(code[i].value);
            const auto ljIt = leftJoinAliases.find(qualifier);
            if (ljIt == leftJoinAliases.end()) continue;
            if (isNullCoalesceWrapper(code, i)) continue;
            const std::size_t opIdx = i + 3;
            if (opIdx >= whereEnd) continue;
            auto makeLeftJoinDiag = [&](std::size_t endOffset) {
              Diagnostic d;
              d.code = DiagnosticCode::InvalidQueryShape;
              d.range = SourceRange{code[i].range.begin, endOffset};
              d.message = "WHERE filter rejects NULL on LEFT JOIN table '" + qualifier +
                          "', converting LEFT JOIN into an INNER JOIN";
              d.severity = DiagnosticSeverity::Warning;
              d.ruleId = "lint.left_join_right_filter";
              d.quickFixes.push_back(QuickFix{
                  "fix.left_join_to_inner_join",
                  "Change LEFT JOIN to INNER JOIN",
                  false,
                  {TextEdit{ljIt->second, "INNER"}}});
              return d;
            };
            // Allow anti-join `col IS NULL`.
            if (wordIs(code[opIdx], "IS")) {
              if (opIdx + 1 < whereEnd && wordIs(code[opIdx + 1], "NULL")) {
                continue;
              }
              if (opIdx + 2 < whereEnd && wordIs(code[opIdx + 1], "NOT") &&
                  wordIs(code[opIdx + 2], "NULL")) {
                out.push_back(makeLeftJoinDiag(code[opIdx + 2].range.end));
              }
              continue;
            }
            const bool isNotOp = wordIs(code[opIdx], "NOT") && opIdx + 1 < whereEnd &&
                                 isNullRejectingOp(code[opIdx + 1]);
            if (isNullRejectingOp(code[opIdx]) || isNotOp) {
              const std::size_t endTok = isNotOp ? opIdx + 1 : opIdx;
              out.push_back(makeLeftJoinDiag(code[endTok].range.end));
            }
          }
        }
      }
    }

    stmtBegin = stmtEnd < n ? stmtEnd + 1 : n;
  }
}

// QSQL051: Aggregate function directly inside WHERE clause (outside subqueries).
void checkWhereAggregateFunction(const std::vector<Token> &code,
                                 std::vector<Diagnostic> &out) {
  const std::size_t n = code.size();
  for (std::size_t i = 0; i < n; ++i) {
    if (!wordIs(code[i], "WHERE")) continue;
    int pd = 0;
    int subQueryDepth = 0;
    for (std::size_t j = i + 1; j < n; ++j) {
      const auto &t = code[j];
      if (symIs(t, ";")) break;
      if (symIs(t, "(")) {
        ++pd;
        if (j + 1 < n && (wordIs(code[j + 1], "SELECT") || wordIs(code[j + 1], "WITH"))) {
          if (subQueryDepth == 0) subQueryDepth = pd;
        }
        continue;
      }
      if (symIs(t, ")")) {
        if (subQueryDepth > 0 && pd == subQueryDepth) subQueryDepth = 0;
        if (pd == 0) break;
        --pd;
        continue;
      }
      if (subQueryDepth > 0) continue;
      if (pd == 0 && t.kind == TokenKind::Word && isClauseTerminatorWord(upperAscii(t.value))) {
        break;
      }
      if (t.kind == TokenKind::Word && isAggregateFnUpper(upperAscii(t.value)) &&
          j + 1 < n && symIs(code[j + 1], "(")) {
        // Ignore method/qualified names like `pkg.count(...)`.
        if (j > 0 && symIs(code[j - 1], ".")) continue;
        // Skip matching close paren for reporting range.
        int callDepth = 1;
        std::size_t closeIdx = j + 2;
        while (closeIdx < n && callDepth > 0) {
          if (symIs(code[closeIdx], "(")) ++callDepth;
          else if (symIs(code[closeIdx], ")")) --callDepth;
          if (callDepth > 0) ++closeIdx;
        }
        const std::size_t endOff = (closeIdx < n) ? code[closeIdx].range.end : t.range.end;
        out.push_back({DiagnosticCode::InvalidQueryShape,
                       SourceRange{t.range.begin, endOff},
                       "Aggregate function '" + upperAscii(t.value) +
                           "(...)' is not allowed directly in WHERE; move it to HAVING",
                       {}, {}, DiagnosticSeverity::Warning, "lint.where_aggregate_function"});
      }
    }
  }
}

// QSQL052: CROSS JOIN ... ON (invalid in standard SQL and most dialects).
void checkCrossJoinWithOn(const std::vector<Token> &code,
                          std::vector<Diagnostic> &out) {
  const std::size_t n = code.size();
  for (std::size_t i = 0; i + 1 < n; ++i) {
    if (!wordIs(code[i], "CROSS") || !wordIs(code[i + 1], "JOIN")) continue;
    int pd = 0;
    for (std::size_t j = i + 2; j < n; ++j) {
      const auto &t = code[j];
      if (symIs(t, "(")) { ++pd; continue; }
      if (symIs(t, ")")) {
        if (pd == 0) break;
        --pd;
        continue;
      }
      if (pd != 0) continue;
      if (symIs(t, ";") || symIs(t, ",")) break;
      if (t.kind == TokenKind::Word) {
        const std::string up = upperAscii(t.value);
        if (up == "ON") {
          Diagnostic d;
          d.code = DiagnosticCode::InvalidQueryShape;
          d.range = SourceRange{code[i].range.begin, t.range.end};
          d.message = "CROSS JOIN cannot have an ON clause; use INNER JOIN instead";
          d.severity = DiagnosticSeverity::Warning;
          d.ruleId = "lint.cross_join_with_on";
          d.quickFixes.push_back(QuickFix{
              "fix.cross_join_to_inner_join",
              "Change CROSS JOIN to INNER JOIN",
              true,
              {TextEdit{code[i].range, "INNER"}}});
          out.push_back(std::move(d));
          break;
        }
        if (isTableAliasStopWord(up)) break;
      }
    }
  }
}

// QSQL053: Full-width punctuation outside literals/identifiers/comments + preferred Quick Fix.
void checkFullwidthPunctuation(const std::string &source,
                               std::vector<Diagnostic> &out) {
  struct Mapping {
    std::string_view fw;
    std::string_view ascii;
  };
  static const Mapping kMappings[] = {
      {"\xEF\xBC\x8C", ","},  // ，
      {"\xEF\xBC\x9B", ";"},  // ；
      {"\xEF\xBC\x88", "("},  // （
      {"\xEF\xBC\x89", ")"},  // ）
      {"\xEF\xBC\x9D", "="},  // ＝
      {"\xEF\xBC\x9E", ">"},  // ＞
      {"\xEF\xBC\x9C", "<"},  // ＜
      {"\xEF\xBC\x87", "'"},  // ＇
      {"\xEF\xBC\x82", "\""}, // ＂
  };

  std::vector<TextEdit> edits;
  SourceRange firstRange{};
  const std::size_t n = source.size();
  for (std::size_t i = 0; i < n;) {
    const unsigned char c = static_cast<unsigned char>(source[i]);
    // Skip line comments `-- ...`
    if (c == '-' && i + 1 < n && source[i + 1] == '-') {
      i += 2;
      while (i < n && source[i] != '\n' && source[i] != '\r') ++i;
      continue;
    }
    // Skip block comments `/* ... */` (supports nesting)
    if (c == '/' && i + 1 < n && source[i + 1] == '*') {
      int depth = 1;
      i += 2;
      while (i < n && depth > 0) {
        if (source[i] == '/' && i + 1 < n && source[i + 1] == '*') { ++depth; i += 2; }
        else if (source[i] == '*' && i + 1 < n && source[i + 1] == '/') { --depth; i += 2; }
        else ++i;
      }
      continue;
    }
    // Skip single / double / backtick quoted literals & identifiers
    if (c == '\'' || c == '"' || c == '`') {
      const char q = source[i++];
      while (i < n) {
        if (source[i] == '\n' || source[i] == '\r') {
          // Stop line-bounded runaway quotes only for single-line check safety on broken scripts.
          if (q != '\'') break;
        }
        if (source[i] == q) {
          ++i;
          if (i < n && source[i] == q) { ++i; continue; }
          break;
        }
        ++i;
      }
      continue;
    }
    // Skip dollar-quoted literals `$tag$...$tag$`
    if (c == '$') {
      std::size_t endTag = i + 1;
      while (endTag < n && (std::isalnum(static_cast<unsigned char>(source[endTag])) || source[endTag] == '_'))
        ++endTag;
      if (endTag < n && source[endTag] == '$') {
        const std::string_view tag(source.data() + i, endTag - i + 1);
        const std::size_t closePos = source.find(tag, endTag + 1);
        if (closePos != std::string::npos) {
          i = closePos + tag.size();
          continue;
        }
      }
    }
    // Check UTF-8 3-byte full-width punctuation
    if (c == 0xEF && i + 2 < n) {
      const std::string_view tri(source.data() + i, 3);
      bool matched = false;
      for (const auto &m : kMappings) {
        if (tri == m.fw) {
          if (edits.empty()) firstRange = {i, i + 3};
          edits.push_back({SourceRange{i, i + 3}, std::string(m.ascii)});
          i += 3;
          matched = true;
          break;
        }
      }
      if (matched) continue;
    }
    ++i;
  }

  if (!edits.empty()) {
    std::vector<QuickFix> fixes;
    fixes.push_back(QuickFix{
        "fix.replace_fullwidth_punctuation",
        "Replace fullwidth punctuation with ASCII equivalents",
        true,
        std::move(edits)});
    Diagnostic d;
    d.code = DiagnosticCode::InvalidQueryShape;
    d.range = firstRange;
    d.message = "Full-width punctuation detected outside string literals or comments";
    d.severity = DiagnosticSeverity::Warning;
    d.ruleId = "lint.fullwidth_punctuation";
    d.quickFixes = std::move(fixes);
    out.push_back(std::move(d));
  }
}

// QSQL071-QSQL073: MariaDB & Galera best-practice lint checks.
void checkMariaDbBestPractices(const std::vector<Token> &code,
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
    if (stmtBegin < stmtEnd) {
      // QSQL073: Bare ANALYZE TABLE without PERSISTENT
      if (wordIs(code[stmtBegin], "ANALYZE") && stmtBegin + 1 < stmtEnd &&
          wordIs(code[stmtBegin + 1], "TABLE")) {
        bool hasPersistent = false;
        for (std::size_t i = stmtBegin + 2; i < stmtEnd; ++i) {
          if (wordIs(code[i], "PERSISTENT")) { hasPersistent = true; break; }
        }
        if (!hasPersistent) {
          Diagnostic d;
          d.code = DiagnosticCode::InvalidQueryShape;
          d.range = code[stmtBegin].range;
          d.message = "MariaDB ANALYZE TABLE can use PERSISTENT FOR ALL to populate Engine-Independent Table Statistics (EITS)";
          d.severity = DiagnosticSeverity::Info;
          d.ruleId = "lint.mariadb_analyze_eits";
          out.push_back(std::move(d));
        }
      }
      // QSQL071 / QSQL072: CREATE [TEMPORARY] TABLE checks
      std::size_t off = stmtBegin;
      if (wordIs(code[off], "CREATE")) {
        ++off;
        if (off + 1 < stmtEnd && wordIs(code[off], "OR") && wordIs(code[off + 1], "REPLACE")) off += 2;
        if (off < stmtEnd && wordIs(code[off], "TEMPORARY")) ++off;
        if (off < stmtEnd && wordIs(code[off], "TABLE")) {
          bool hasColumnList = false;
          bool hasPrimaryKey = false;
          bool hasAsSelect = false;
          bool hasLike = false;
          int depth = 0;
          std::size_t firstClose = stmtEnd;
          for (std::size_t i = off + 1; i < stmtEnd; ++i) {
            if (symIs(code[i], "(")) {
              if (depth == 0 && !hasColumnList) hasColumnList = true;
              ++depth;
            } else if (symIs(code[i], ")") && depth > 0) {
              --depth;
              if (depth == 0 && firstClose == stmtEnd) firstClose = i;
            } else if (depth == 0) {
              if (wordIs(code[i], "AS") || wordIs(code[i], "SELECT")) hasAsSelect = true;
              if (wordIs(code[i], "LIKE")) hasLike = true;
              // QSQL072: ENGINE = MyISAM
              if (wordIs(code[i], "ENGINE")) {
                std::size_t eIdx = i + 1;
                if (eIdx < stmtEnd && symIs(code[eIdx], "=")) ++eIdx;
                if (eIdx < stmtEnd && wordIs(code[eIdx], "MYISAM")) {
                  Diagnostic d;
                  d.code = DiagnosticCode::InvalidQueryShape;
                  d.range = code[eIdx].range;
                  d.message = "ENGINE=MyISAM is not crash-safe or Galera-compatible in MariaDB; consider InnoDB or Aria";
                  d.severity = DiagnosticSeverity::Warning;
                  d.ruleId = "lint.mariadb_myisam_engine";
                  out.push_back(std::move(d));
                }
              }
            } else if (depth >= 1) {
              if (wordIs(code[i], "PRIMARY") && i + 1 < stmtEnd && wordIs(code[i + 1], "KEY")) {
                hasPrimaryKey = true;
              }
            }
          }
          if (hasColumnList && !hasPrimaryKey && !hasAsSelect && !hasLike) {
            Diagnostic d;
            d.code = DiagnosticCode::InvalidQueryShape;
            d.range = code[off].range;
            d.message = "MariaDB CREATE TABLE has no PRIMARY KEY; Galera Cluster and row-based replication strongly require a primary key";
            d.severity = DiagnosticSeverity::Warning;
            d.ruleId = "lint.mariadb_table_without_pk";
            out.push_back(std::move(d));
          }
        }
      }
    }
    stmtBegin = stmtEnd + 1;
  }
}

void checkCqlAdvisories(const Compilation &compilation,
                        const std::vector<Token> &code,
                        std::vector<Diagnostic> &out) {
  for (std::size_t i = 0; i + 1 < code.size(); ++i) {
    if (wordIs(code[i], "ALLOW") && wordIs(code[i + 1], "FILTERING")) {
      Diagnostic d;
      d.code = DiagnosticCode::InvalidQueryShape;
      d.range = {code[i].range.begin, code[i + 1].range.end};
      d.message = "ALLOW FILTERING may scan partitions across the cluster; consider a partition key filter or SAI index";
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.cql_allow_filtering";
      out.push_back(std::move(d));
    }
  }

  for (const auto &stmt : compilation.model.queries) {
    if (stmt.kind == StatementKind::Select && stmt.where == 0 && !stmt.tables.empty()) {
      const auto &table = stmt.tables.front();
      bool isSystem = false;
      if (!table.name.empty()) {
        const std::string ks = upperAscii(table.name.front());
        isSystem = ks.rfind("SYSTEM", 0) == 0;
      }
      if (!isSystem) {
        Diagnostic d;
        d.code = DiagnosticCode::InvalidQueryShape;
        d.range = stmt.origin;
        for (const auto &tok : code) {
          if (tok.range.begin >= stmt.origin.begin && tok.range.end <= stmt.origin.end &&
              tok.range.begin < tok.range.end) {
            d.range = tok.range;
            break;
          }
        }
        d.message = "CQL SELECT without WHERE performs a full-table scan across the cluster";
        d.severity = DiagnosticSeverity::Warning;
        d.ruleId = "lint.cql_select_without_where";
        out.push_back(std::move(d));
      }
    }
  }

  for (std::size_t i = 0; i + 2 < code.size(); ++i) {
    if (!wordIs(code[i], "IN") || code[i + 1].kind != TokenKind::Symbol || code[i + 1].value != "(")
      continue;
    int depth = 1;
    int items = 0;
    bool hasToken = false;
    std::size_t j = i + 2;
    for (; j < code.size() && depth > 0; ++j) {
      if (code[j].kind == TokenKind::Symbol && code[j].value == "(") {
        ++depth;
        hasToken = true;
      } else if (code[j].kind == TokenKind::Symbol && code[j].value == ")") {
        --depth;
        if (depth == 0 && hasToken) ++items;
      } else if (depth == 1 && code[j].kind == TokenKind::Symbol && code[j].value == ",") {
        ++items;
        hasToken = false;
      } else {
        hasToken = true;
      }
    }
    if (items > 20) {
      Diagnostic d;
      d.code = DiagnosticCode::InvalidQueryShape;
      d.range = {code[i].range.begin, code[j - 1].range.end};
      d.message = "CQL IN list contains more than 20 items, which increases coordinator fan-out overhead";
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.cql_large_in_list";
      out.push_back(std::move(d));
    }
    i = j - 1;
  }

  for (std::size_t i = 0; i + 1 < code.size(); ++i) {
    if (!wordIs(code[i], "BEGIN") || !wordIs(code[i + 1], "BATCH"))
      continue;
    if (i > 0 && wordIs(code[i - 1], "UNLOGGED"))
      continue;
    std::unordered_set<std::string> tables;
    std::size_t endIdx = i + 1;
    for (std::size_t j = i + 2; j < code.size(); ++j) {
      if (wordIs(code[j], "APPLY") && j + 1 < code.size() && wordIs(code[j + 1], "BATCH")) {
        endIdx = j + 1;
        break;
      }
      if ((wordIs(code[j], "INTO") || wordIs(code[j], "FROM") || wordIs(code[j], "UPDATE")) && j + 1 < code.size()) {
        std::string target = upperAscii(code[j + 1].value);
        if (j + 3 < code.size() && code[j + 2].kind == TokenKind::Symbol && code[j + 2].value == ".")
          target += "." + upperAscii(code[j + 3].value);
        tables.insert(target);
      }
    }
    if (tables.size() > 1) {
      Diagnostic d;
      d.code = DiagnosticCode::InvalidQueryShape;
      d.range = {code[i].range.begin, code[i + 1].range.end};
      d.message = "Logged CQL BATCH spanning multiple tables adds coordinator batchlog overhead; consider UNLOGGED BATCH or single-partition writes";
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.cql_logged_batch";
      out.push_back(std::move(d));
    }
  }
}

} // namespace

void collectSemanticTrapDiagnostics(
    Dialect dialect,
    const std::string &source,
    const Compilation &compilation,
    std::vector<Diagnostic> &out) {
  checkFullwidthPunctuation(source, out);

  std::vector<Token> code;
  code.reserve(compilation.tokens.size());
  for (const auto &t : compilation.tokens) {
    if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
    code.push_back(t);
  }
  if (code.empty()) return;

  checkLeftJoinRightFilter(code, out);
  checkWhereAggregateFunction(code, out);
  checkCrossJoinWithOn(code, out);
  if (compiler::syntaxDialectTraits(compiler::DialectProfile{dialect, compilation.options.extension}).isMariaDb)
    checkMariaDbBestPractices(code, out);
  if (compiler::syntaxDialectTraits(compiler::DialectProfile{dialect, compilation.options.extension}).isCassandra)
    checkCqlAdvisories(compilation, code, out);

  if (compilation.ok()) {
    const auto refined = compiler::analyzeRefinementTypes(compilation.model, nullptr, source);
    for (const auto &issue : refined.issues) {
      Diagnostic d;
      d.code = DiagnosticCode::InvalidQueryShape;
      d.range = issue.range;
      d.severity = issue.severity;
      d.ruleId = issue.ruleId;
      d.message = issue.message;
      if (issue.suggestedFix) {
        QuickFix qf;
        qf.id = issue.ruleId;
        qf.title = issue.fixTitle.empty() ? issue.ruleId : issue.fixTitle;
        qf.isPreferred = (issue.severity == DiagnosticSeverity::Warning);
        qf.edits.push_back(*issue.suggestedFix);
        d.quickFixes.push_back(std::move(qf));
      }
      out.push_back(std::move(d));
    }
  }
}

} // namespace quesail::sql::optimizer
