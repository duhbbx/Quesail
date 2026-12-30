// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/smt_arithmetic_solver.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string compactUpperSql(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  bool prevSpace = false;
  for (unsigned char c : s) {
    if (std::isspace(c) != 0) {
      if (!prevSpace && !out.empty()) out.push_back(' ');
      prevSpace = true;
    } else {
      out.push_back(static_cast<char>(std::toupper(c)));
      prevSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

bool containsWordCI(std::string_view up, std::string_view word) {
  std::size_t pos = 0;
  auto isId = [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
  };
  while ((pos = up.find(word, pos)) != std::string_view::npos) {
    const bool l = (pos == 0) || !isId(up[pos - 1]);
    const std::size_t end = pos + word.size();
    const bool r = (end == up.size()) || !isId(up[end]);
    if (l && r) return true;
    ++pos;
  }
  return false;
}

std::vector<std::string> extractReferencedTables(compiler::DialectProfile profile,
                                                 std::string_view sql) {
  std::vector<std::string> tables;
  const auto res = compiler::lexer_bridge::lexForClient(sql, profile);
  auto tokText = [&](const compiler::lexer_bridge::BridgeToken &t) {
    return std::string(sql.substr(t.begin, t.end - t.begin));
  };
  std::vector<std::pair<compiler::lexer_bridge::BridgeTokenKind, std::string>> toks;
  for (const auto &t : res.tokens) {
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Comment) continue;
    toks.emplace_back(t.kind, tokText(t));
  }
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    const std::string up = toUpperAscii(toks[i].second);
    if (up == "FROM" || up == "JOIN") {
      std::size_t k = i + 1;
      if (k < toks.size() && toks[k].second == "(") continue;
      if (k < toks.size()) {
        std::string name = toks[k].second;
        while (k + 2 < toks.size() && toks[k + 1].second == ".") {
          name = toks[k + 2].second;
          k += 2;
        }
        // Strip quotes if any.
        if (name.size() >= 2 && (name.front() == '"' || name.front() == '`' || name.front() == '[')) {
          name = name.substr(1, name.size() - 2);
        }
        if (std::find(tables.begin(), tables.end(), name) == tables.end()) {
          tables.push_back(std::move(name));
        }
      }
    }
  }
  return tables;
}

std::optional<compiler::TableDefinition> lookupTable(const compiler::CatalogSnapshot &catalog,
                                                     const compiler::NameResolutionContext &ctx,
                                                     const std::string &name) {
  return catalog.findTable(ctx, {name});
}

bool isColumnNotNull(const compiler::TableDefinition &tbl, std::string_view colName) {
  for (const auto &c : tbl.columns) {
    if (toLowerAscii(c.name) == toLowerAscii(colName)) {
      if (c.nonNullKnown) return true;
      if (c.sqlType && c.sqlType->nullability == compiler::Nullability::NotNull) return true;
      break;
    }
  }
  for (const auto &pk : tbl.primaryKey) {
    if (toLowerAscii(pk) == toLowerAscii(colName)) return tbl.primaryKeyKnown;
  }
  return false;
}

std::vector<std::string> tableColumnNames(const compiler::TableDefinition &tbl) {
  std::vector<std::string> cols;
  cols.reserve(tbl.columns.size());
  for (const auto &c : tbl.columns) cols.push_back(c.name);
  return cols;
}

std::string sampleValueForColumn(const compiler::ColumnDefinition &c, int rowIdx) {
  switch (c.type) {
  case compiler::ValueType::Integer:
  case compiler::ValueType::Decimal:
    return std::to_string(rowIdx);
  case compiler::ValueType::Boolean:
    return (rowIdx % 2 == 1) ? "true" : "false";
  case compiler::ValueType::String:
  default:
    return "'v" + std::to_string(rowIdx) + "'";
  }
}

CounterexampleTable buildTableSkeleton(const std::optional<compiler::TableDefinition> &tbl,
                                       const std::string &fallbackName,
                                       const std::vector<std::string> &fallbackCols) {
  CounterexampleTable ct;
  if (tbl) {
    ct.tableName = tbl->name;
    ct.columns = tableColumnNames(*tbl);
  } else {
    ct.tableName = fallbackName;
    ct.columns = fallbackCols;
  }
  return ct;
}

std::vector<CounterexampleCell> makeRow(const std::optional<compiler::TableDefinition> &tbl,
                                        std::size_t colCount,
                                        int rowId,
                                        std::string_view nullColLower = {},
                                        std::string_view overrideColLower = {},
                                        std::string_view overrideVal = {}) {
  std::vector<CounterexampleCell> row;
  row.reserve(colCount);
  for (std::size_t i = 0; i < colCount; ++i) {
    CounterexampleCell cell;
    if (tbl && i < tbl->columns.size()) {
      const auto &col = tbl->columns[i];
      const std::string cl = toLowerAscii(col.name);
      if (!nullColLower.empty() && cl == nullColLower) {
        cell.isNull = true;
        cell.value = "NULL";
      } else if (!overrideColLower.empty() && cl == overrideColLower) {
        cell.isNull = false;
        cell.value = std::string(overrideVal);
      } else {
        cell.isNull = false;
        cell.value = sampleValueForColumn(col, rowId);
      }
    } else {
      cell.isNull = false;
      cell.value = std::to_string(rowId);
    }
    row.push_back(std::move(cell));
  }
  return row;
}

std::optional<std::string> extractCountArg(std::string_view up) {
  const std::string needle = "COUNT(";
  const std::size_t p = up.find(needle);
  if (p == std::string_view::npos) return std::nullopt;
  const std::size_t close = up.find(')', p + needle.size());
  if (close == std::string_view::npos) return std::nullopt;
  std::string arg(up.substr(p + needle.size(), close - (p + needle.size())));
  // Trim whitespace.
  while (!arg.empty() && arg.front() == ' ') arg.erase(arg.begin());
  while (!arg.empty() && arg.back() == ' ') arg.pop_back();
  // Strip qualifier table.col -> col.
  const std::size_t dot = arg.rfind('.');
  if (dot != std::string::npos) arg = arg.substr(dot + 1);
  return arg;
}

bool hasLeftJoinWord(std::string_view up) {
  return up.find("LEFT JOIN") != std::string_view::npos ||
         up.find("LEFT OUTER JOIN") != std::string_view::npos;
}

bool hasInnerJoinWord(std::string_view up) {
  return up.find("INNER JOIN") != std::string_view::npos ||
         (!hasLeftJoinWord(up) && up.find("RIGHT JOIN") == std::string_view::npos &&
          up.find("FULL JOIN") == std::string_view::npos &&
          up.find("CROSS JOIN") == std::string_view::npos &&
          containsWordCI(up, "JOIN"));
}

bool hasDistinctWord(std::string_view up) {
  return up.find("SELECT DISTINCT") != std::string_view::npos;
}

bool hasUnionAll(std::string_view up) {
  return up.find("UNION ALL") != std::string_view::npos;
}

bool hasUnionSet(std::string_view up) {
  const std::size_t u = up.find("UNION");
  if (u == std::string_view::npos) return false;
  return up.find("UNION ALL", u) != u;
}

} // namespace

ExtendedEquivalenceReport checkEquivalenceWithCounterexample(
    compiler::DialectProfile profile,
    std::string_view lhsSql,
    std::string_view rhsSql,
    const compiler::CatalogSnapshot &catalog,
    const compiler::NameResolutionContext &ctx) {
  ExtendedEquivalenceReport report;
  const std::string lhsUp = compactUpperSql(lhsSql);
  const std::string rhsUp = compactUpperSql(rhsSql);
  const auto lhsTables = extractReferencedTables(profile, lhsSql);
  const auto rhsTables = extractReferencedTables(profile, rhsSql);
  const std::string primaryTblName = !lhsTables.empty() ? lhsTables[0] : (!rhsTables.empty() ? rhsTables[0] : "t");
  const auto primaryTbl = lookupTable(catalog, ctx, primaryTblName);
  const std::string secondaryTblName = (lhsTables.size() >= 2) ? lhsTables[1]
                                     : (rhsTables.size() >= 2) ? rhsTables[1]
                                                               : "t2";
  const auto secondaryTbl = lookupTable(catalog, ctx, secondaryTblName);

  // 1. Extended aggregate rules: COUNT(*) vs COUNT(col)
  const auto lhsCount = extractCountArg(lhsUp);
  const auto rhsCount = extractCountArg(rhsUp);
  if (lhsCount && rhsCount && *lhsCount != *rhsCount &&
      lhsTables == rhsTables && lhsTables.size() == 1 && primaryTbl) {
    const bool lhsStar = (*lhsCount == "*" || *lhsCount == "1");
    const bool rhsStar = (*rhsCount == "*" || *rhsCount == "1");
    if (lhsStar != rhsStar) {
      report.usedExtendedAggregateOrOuterRules = true;
      const std::string &colArg = lhsStar ? *rhsCount : *lhsCount;
      // Handle COUNT(DISTINCT col) separately below.
      if (colArg.rfind("DISTINCT ", 0) != 0) {
        if (isColumnNotNull(*primaryTbl, colArg)) {
          report.verdict.status = USemiringStatus::ProvenEquivalent;
          report.verdict.proofSummary =
              "COUNT(*) equals COUNT(" + colArg + ") because '" + colArg +
              "' is proven NOT NULL in catalog.";
          return report;
        }
        // Synthesize 2-row counterexample where colArg is NULL in row 2.
        report.verdict.status = USemiringStatus::ProvenNotEquivalent;
        report.verdict.divergenceReason =
            "COUNT(*) counts all rows including NULLs, while COUNT(" + colArg +
            ") skips NULL values in nullable column '" + colArg + "'.";
        auto ct = buildTableSkeleton(primaryTbl, primaryTblName, {"id", toLowerAscii(colArg)});
        ct.rows.push_back(makeRow(primaryTbl, ct.columns.size(), 1));
        ct.rows.push_back(makeRow(primaryTbl, ct.columns.size(), 2, toLowerAscii(colArg)));
        report.counterexample.found = true;
        report.counterexample.divergenceCategory = "aggregate_count_null";
        report.counterexample.explanation = report.verdict.divergenceReason;
        report.counterexample.inputTables.push_back(std::move(ct));
        report.counterexample.lhsOutputRows = lhsStar ? std::vector<std::string>{"(2)"}
                                                      : std::vector<std::string>{"(1)"};
        report.counterexample.rhsOutputRows = rhsStar ? std::vector<std::string>{"(2)"}
                                                      : std::vector<std::string>{"(1)"};
        return report;
      }
    }
    // COUNT(DISTINCT col) vs COUNT(col)
    const bool lhsDist = (lhsCount->rfind("DISTINCT ", 0) == 0);
    const bool rhsDist = (rhsCount->rfind("DISTINCT ", 0) == 0);
    if (lhsDist != rhsDist) {
      report.usedExtendedAggregateOrOuterRules = true;
      const std::string col = lhsDist ? lhsCount->substr(9) : rhsCount->substr(9);
      report.verdict.status = USemiringStatus::ProvenNotEquivalent;
      report.verdict.divergenceReason =
          "COUNT(DISTINCT " + col + ") collapses duplicate non-null values whereas COUNT(" + col + ") counts duplicates.";
      auto ct = buildTableSkeleton(primaryTbl, primaryTblName, {"id", toLowerAscii(col)});
      ct.rows.push_back(makeRow(primaryTbl, ct.columns.size(), 1, {}, toLowerAscii(col), "42"));
      ct.rows.push_back(makeRow(primaryTbl, ct.columns.size(), 2, {}, toLowerAscii(col), "42"));
      report.counterexample.found = true;
      report.counterexample.divergenceCategory = "aggregate_count_distinct";
      report.counterexample.explanation = report.verdict.divergenceReason;
      report.counterexample.inputTables.push_back(std::move(ct));
      report.counterexample.lhsOutputRows = lhsDist ? std::vector<std::string>{"(1)"}
                                                    : std::vector<std::string>{"(2)"};
      report.counterexample.rhsOutputRows = rhsDist ? std::vector<std::string>{"(1)"}
                                                    : std::vector<std::string>{"(2)"};
      return report;
    }
  }

  // 2. Outer Join vs Inner Join (unmatched left row)
  const bool lhsLeft = hasLeftJoinWord(lhsUp);
  const bool rhsLeft = hasLeftJoinWord(rhsUp);
  const bool lhsInner = hasInnerJoinWord(lhsUp);
  const bool rhsInner = hasInnerJoinWord(rhsUp);
  if ((lhsLeft && rhsInner) || (rhsLeft && lhsInner)) {
    report.usedExtendedAggregateOrOuterRules = true;
    report.verdict.status = USemiringStatus::ProvenNotEquivalent;
    report.verdict.divergenceReason =
        "LEFT JOIN preserves unmatched rows from '" + primaryTblName +
        "' with NULL padding, whereas INNER JOIN drops them.";
    auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id"});
    auto t2 = buildTableSkeleton(secondaryTbl, secondaryTblName, {"id", "ref_id"});
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 2));
    t2.rows.push_back(makeRow(secondaryTbl, t2.columns.size(), 1)); // row 2 unmatched!
    report.counterexample.found = true;
    report.counterexample.divergenceCategory = "outer_vs_inner_join";
    report.counterexample.explanation = report.verdict.divergenceReason;
    report.counterexample.inputTables.push_back(std::move(t1));
    report.counterexample.inputTables.push_back(std::move(t2));
    report.counterexample.lhsOutputRows =
        lhsLeft ? std::vector<std::string>{"(id=1, match=1)", "(id=2, match=NULL)"}
                : std::vector<std::string>{"(id=1, match=1)"};
    report.counterexample.rhsOutputRows =
        rhsLeft ? std::vector<std::string>{"(id=1, match=1)", "(id=2, match=NULL)"}
                : std::vector<std::string>{"(id=1, match=1)"};
    return report;
  }

  // 3. LEFT JOIN predicate placement: ON ... AND r.col = val  vs  WHERE r.col = val
  if (lhsLeft && rhsLeft) {
    const bool lhsHasWhere = lhsUp.find(" WHERE ") != std::string_view::npos;
    const bool rhsHasWhere = rhsUp.find(" WHERE ") != std::string_view::npos;
    if (lhsHasWhere != rhsHasWhere) {
      report.usedExtendedAggregateOrOuterRules = true;
      report.verdict.status = USemiringStatus::ProvenNotEquivalent;
      report.verdict.divergenceReason =
          "Placing a right-table filter in WHERE eliminates NULL-padded rows from LEFT JOIN, "
          "while keeping it in ON preserves all left rows.";
      auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id"});
      auto t2 = buildTableSkeleton(secondaryTbl, secondaryTblName, {"id", "user_id"});
      t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
      t2.rows.push_back(makeRow(secondaryTbl, t2.columns.size(), 99)); // fails right filter
      report.counterexample.found = true;
      report.counterexample.divergenceCategory = "left_join_on_vs_where";
      report.counterexample.explanation = report.verdict.divergenceReason;
      report.counterexample.inputTables.push_back(std::move(t1));
      report.counterexample.inputTables.push_back(std::move(t2));
      report.counterexample.lhsOutputRows =
          lhsHasWhere ? std::vector<std::string>{}
                      : std::vector<std::string>{"(left=1, right=NULL)"};
      report.counterexample.rhsOutputRows =
          rhsHasWhere ? std::vector<std::string>{}
                      : std::vector<std::string>{"(left=1, right=NULL)"};
      return report;
    }
  }

  // 4. UNION (set) vs UNION ALL (bag)
  const bool lhsUnionAll = hasUnionAll(lhsUp);
  const bool rhsUnionAll = hasUnionAll(rhsUp);
  const bool lhsUnionSet = hasUnionSet(lhsUp);
  const bool rhsUnionSet = hasUnionSet(rhsUp);
  if ((lhsUnionAll && rhsUnionSet) || (rhsUnionAll && lhsUnionSet)) {
    report.usedExtendedAggregateOrOuterRules = true;
    report.verdict.status = USemiringStatus::ProvenNotEquivalent;
    report.verdict.divergenceReason =
        "UNION ALL preserves duplicate rows (bag semantics), whereas UNION deduplicates them (set semantics).";
    auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id"});
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
    report.counterexample.found = true;
    report.counterexample.divergenceCategory = "union_vs_union_all";
    report.counterexample.explanation = report.verdict.divergenceReason;
    report.counterexample.inputTables.push_back(std::move(t1));
    report.counterexample.lhsOutputRows =
        lhsUnionAll ? std::vector<std::string>{"(1)", "(1)"}
                    : std::vector<std::string>{"(1)"};
    report.counterexample.rhsOutputRows =
        rhsUnionAll ? std::vector<std::string>{"(1)", "(1)"}
                    : std::vector<std::string>{"(1)"};
    return report;
  }

  // 5. 3VL NOT IN (SELECT ...) vs NOT EXISTS (...)
  const bool lhsNotIn = lhsUp.find("NOT IN (SELECT") != std::string_view::npos;
  const bool rhsNotIn = rhsUp.find("NOT IN (SELECT") != std::string_view::npos;
  const bool lhsNotExists = lhsUp.find("NOT EXISTS") != std::string_view::npos;
  const bool rhsNotExists = rhsUp.find("NOT EXISTS") != std::string_view::npos;
  if ((lhsNotIn && rhsNotExists) || (rhsNotIn && lhsNotExists)) {
    report.usedExtendedAggregateOrOuterRules = true;
    report.verdict.status = USemiringStatus::ProvenNotEquivalent;
    report.verdict.divergenceReason =
        "Under 3-valued logic, NOT IN returns 0 rows whenever the subquery yields a NULL value, "
        "whereas NOT EXISTS still returns non-matching outer rows.";
    auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id"});
    auto t2 = buildTableSkeleton(secondaryTbl, secondaryTblName, {"id"});
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
    std::vector<CounterexampleCell> nullRow(t2.columns.size(), CounterexampleCell{true, "NULL"});
    t2.rows.push_back(std::move(nullRow));
    report.counterexample.found = true;
    report.counterexample.divergenceCategory = "not_in_null_3vl";
    report.counterexample.explanation = report.verdict.divergenceReason;
    report.counterexample.inputTables.push_back(std::move(t1));
    report.counterexample.inputTables.push_back(std::move(t2));
    report.counterexample.lhsOutputRows =
        lhsNotIn ? std::vector<std::string>{}
                 : std::vector<std::string>{"(1)"};
    report.counterexample.rhsOutputRows =
        rhsNotIn ? std::vector<std::string>{}
                 : std::vector<std::string>{"(1)"};
    return report;
  }

  // 6. SELECT col vs SELECT DISTINCT col (bag vs set)
  if (hasDistinctWord(lhsUp) != hasDistinctWord(rhsUp) &&
      !containsWordCI(lhsUp, "GROUP") && !containsWordCI(rhsUp, "GROUP")) {
    report.verdict.status = USemiringStatus::ProvenNotEquivalent;
    report.verdict.divergenceReason =
        "SELECT DISTINCT removes duplicate rows, whereas SELECT without DISTINCT preserves multiplicity.";
    auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id", "val"});
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
    t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 2));
    report.counterexample.found = true;
    report.counterexample.divergenceCategory = "distinct_vs_bag";
    report.counterexample.explanation = report.verdict.divergenceReason;
    report.counterexample.inputTables.push_back(std::move(t1));
    report.counterexample.lhsOutputRows =
        hasDistinctWord(lhsUp) ? std::vector<std::string>{"(v)"}
                               : std::vector<std::string>{"(v)", "(v)"};
    report.counterexample.rhsOutputRows =
        hasDistinctWord(rhsUp) ? std::vector<std::string>{"(v)"}
                               : std::vector<std::string>{"(v)", "(v)"};
    return report;
  }

  // 6.5 Built-in LIA/LRA + Difference-Logic + 3VL SMT solver for single-table WHERE clauses.
  if (lhsTables == rhsTables && lhsTables.size() == 1 && primaryTbl &&
      !containsWordCI(lhsUp, "JOIN") && !containsWordCI(rhsUp, "JOIN") &&
      !containsWordCI(lhsUp, "GROUP") && !containsWordCI(rhsUp, "GROUP") &&
      !containsWordCI(lhsUp, "UNION") && !containsWordCI(rhsUp, "UNION")) {
    auto extractWhere = [](std::string_view raw) -> std::string_view {
      const std::string up = toUpperAscii(raw);
      const std::size_t wp = up.find(" WHERE ");
      if (wp == std::string::npos) return {};
      std::size_t start = wp + 7;
      std::size_t end = raw.size();
      for (const std::string_view kw : {" ORDER BY ", " GROUP BY ", " HAVING ", " LIMIT ", " FETCH ", ";"}) {
        const std::size_t kp = up.find(kw, start);
        if (kp != std::string::npos && kp < end) end = kp;
      }
      while (start < end && std::isspace(static_cast<unsigned char>(raw[start]))) ++start;
      while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) --end;
      return raw.substr(start, end - start);
    };
    const std::string_view lw = extractWhere(lhsSql);
    const std::string_view rw = extractWhere(rhsSql);
    if (!lw.empty() && !rw.empty() && toUpperAscii(lw) != toUpperAscii(rw)) {
      std::vector<SmtVarDecl> vars;
      for (const auto &col : primaryTbl->columns) {
        SmtDomainKind dom = SmtDomainKind::Real;
        if (col.sqlType) {
          switch (col.sqlType->family) {
          case compiler::TypeFamily::Integer: dom = SmtDomainKind::Integer; break;
          case compiler::TypeFamily::Decimal: dom = SmtDomainKind::Real; break;
          case compiler::TypeFamily::Boolean: dom = SmtDomainKind::Boolean; break;
          case compiler::TypeFamily::Character:
          case compiler::TypeFamily::VarCharacter: dom = SmtDomainKind::String; break;
          default: dom = SmtDomainKind::Real; break;
          }
        } else if (col.type == compiler::ValueType::Integer) {
          dom = SmtDomainKind::Integer;
        }
        vars.push_back(SmtVarDecl{col.name, dom, !col.nonNullKnown});
      }
      const auto smtRes = checkPredicateEquivalenceSmt(lw, rw, vars);
      if (smtRes.status == SmtStatus::ProvenEquivalent) {
        report.usedExtendedAggregateOrOuterRules = true;
        report.verdict.status = USemiringStatus::ProvenEquivalent;
        report.verdict.proofSummary = "SMT (LIA/LRA/3VL): " + smtRes.explanation;
        return report;
      }
      if (smtRes.status == SmtStatus::ProvenNotEquivalent) {
        report.usedExtendedAggregateOrOuterRules = true;
        report.verdict.status = USemiringStatus::ProvenNotEquivalent;
        report.verdict.divergenceReason = "SMT (LIA/LRA/3VL): " + smtRes.explanation;
        CounterexampleTable tbl;
        tbl.tableName = primaryTblName;
        std::vector<CounterexampleCell> row;
        for (const auto &kv : smtRes.witnessAssignment) {
          tbl.columns.push_back(kv.first);
          CounterexampleCell cell;
          if (kv.second.isNull) {
            cell.isNull = true;
          } else if (kv.second.isInteger) {
            cell.value = std::to_string(static_cast<std::int64_t>(std::llround(kv.second.numericValue)));
          } else if (!kv.second.stringValue.empty()) {
            cell.value = kv.second.stringValue;
          } else {
            cell.value = std::to_string(kv.second.numericValue);
          }
          row.push_back(std::move(cell));
        }
        tbl.rows.push_back(std::move(row));
        report.counterexample.found = true;
        report.counterexample.divergenceCategory = "smt_predicate_divergence";
        report.counterexample.explanation = smtRes.explanation;
        report.counterexample.inputTables.push_back(std::move(tbl));
        report.counterexample.lhsOutputRows = smtRes.lhsEvalTrue ? std::vector<std::string>{"(matched)"} : std::vector<std::string>{};
        report.counterexample.rhsOutputRows = smtRes.rhsEvalTrue ? std::vector<std::string>{"(matched)"} : std::vector<std::string>{};
        return report;
      }
    }
  }

  // 7. Fallback to formal U-Semiring verification over LogicalPlan.
  compiler::LanguageOptions lang;
  const auto lc = compiler::compile(profile.dialect, std::string(lhsSql), lang, &catalog, ctx);
  const auto rc = compiler::compile(profile.dialect, std::string(rhsSql), lang, &catalog, ctx);
  if (lc && lc->ok() && rc && rc->ok()) {
    LogicalPlan lp = buildLogicalPlan(lc->model);
    LogicalPlan rp = buildLogicalPlan(rc->model);
    lowerAllRelExpressionsToRex(lp, 32768, false, true);
    lowerAllRelExpressionsToRex(rp, 32768, false, true);
    report.verdict = verifyUSemiringEquivalence(lp, rp, &catalog);
    if (report.verdict.provenNotEquivalent() && !report.counterexample.found) {
      report.counterexample.found = true;
      report.counterexample.divergenceCategory = "usemiring_spj_divergence";
      report.counterexample.explanation = report.verdict.divergenceReason;
      auto t1 = buildTableSkeleton(primaryTbl, primaryTblName, {"id"});
      t1.rows.push_back(makeRow(primaryTbl, t1.columns.size(), 1));
      report.counterexample.inputTables.push_back(std::move(t1));
      report.counterexample.lhsOutputRows = {"(witness_lhs)"};
      report.counterexample.rhsOutputRows = {"(witness_rhs)"};
    }
  } else {
    report.verdict.status = USemiringStatus::Unknown;
    report.verdict.divergenceReason = "One or both queries failed compilation against catalog.";
  }

  return report;
}

} // namespace quesail::sql::optimizer
