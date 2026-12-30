// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/differential_test_synth.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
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

bool containsCI(std::string_view text, std::string_view needle) {
  return toUpperAscii(text).find(toUpperAscii(needle)) != std::string::npos;
}

std::vector<std::string> extractTableNames(compiler::DialectProfile profile,
                                           std::string_view sql) {
  std::vector<std::string> names;
  const auto lex = compiler::lexer_bridge::lexForClient(sql, profile);
  std::vector<std::string> words;
  for (const auto &t : lex.tokens) {
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Comment) continue;
    words.push_back(std::string(sql.substr(t.begin, t.end - t.begin)));
  }
  for (std::size_t i = 0; i + 1 < words.size(); ++i) {
    const std::string up = toUpperAscii(words[i]);
    if (up == "FROM" || up == "JOIN") {
      std::size_t k = i + 1;
      if (words[k] == "(") continue;
      std::string name = words[k];
      while (k + 2 < words.size() && words[k + 1] == ".") {
        name = words[k + 2];
        k += 2;
      }
      if (name.size() >= 2 && (name.front() == '"' || name.front() == '`' || name.front() == '[')) {
        name = name.substr(1, name.size() - 2);
      }
      if (std::find(names.begin(), names.end(), name) == names.end()) {
        names.push_back(std::move(name));
      }
    }
  }
  return names;
}

std::string sqlTypeForDialect(compiler::ValueType vt, compiler::DialectProfile target) {
  const auto &tgtSpec = compiler::dialectSpecFor(target.dialect);
  const bool isOracle = tgtSpec.isFamily(compiler::DialectFamily::Oracle);
  switch (vt) {
  case compiler::ValueType::Integer:
    return isOracle ? "NUMBER(19)" : "BIGINT";
  case compiler::ValueType::Decimal:
    return isOracle ? "NUMBER(18,4)" : "DECIMAL(18,4)";
  case compiler::ValueType::Boolean:
    return isOracle ? "NUMBER(1)" : (tgtSpec.isFamily(compiler::DialectFamily::SqlServer) ? "BIT" : "BOOLEAN");
  case compiler::ValueType::String:
  default:
    return isOracle ? "VARCHAR2(200)" : "VARCHAR(200)";
  }
}

std::string renderSeedDdl(const compiler::TableDefinition &tbl, compiler::DialectProfile target) {
  std::ostringstream os;
  os << "CREATE TABLE " << tbl.name << " (";
  for (std::size_t i = 0; i < tbl.columns.size(); ++i) {
    if (i > 0) os << ", ";
    const auto &c = tbl.columns[i];
    os << c.name << " " << sqlTypeForDialect(c.type, target);
    if (c.nonNullKnown) os << " NOT NULL";
  }
  os << ");";
  return os.str();
}

} // namespace

DifferentialTestSuite synthesizeDifferentialTestSuite(
    compiler::DialectProfile source,
    compiler::DialectProfile target,
    std::string_view sourceSql,
    std::string_view targetSql,
    const compiler::CatalogSnapshot *catalog) {
  DifferentialTestSuite suite;
  suite.source = source;
  suite.target = target;
  suite.sourceSql = std::string(sourceSql);
  suite.targetSql = std::string(targetSql);

  const std::string srcUp = toUpperAscii(sourceSql);
  const std::string tgtUp = toUpperAscii(targetSql);
  const auto &srcSpec = compiler::dialectSpecFor(source.dialect);
  const auto &tgtSpec = compiler::dialectSpecFor(target.dialect);
  const bool involvesOracle = (srcSpec.isFamily(compiler::DialectFamily::Oracle) ||
                               tgtSpec.isFamily(compiler::DialectFamily::Oracle));
  const bool srcNullsLast = (srcSpec.isFamily(compiler::DialectFamily::Oracle) ||
                             srcSpec.isFamily(compiler::DialectFamily::Postgres));
  const bool tgtNullsLast = (tgtSpec.isFamily(compiler::DialectFamily::Oracle) ||
                             tgtSpec.isFamily(compiler::DialectFamily::Postgres));

  // 1. Detect cross-dialect semantic hazards.
  if (involvesOracle) {
    suite.hazards.push_back(DifferentialHazard{
        "DIFF_HAZARD_EMPTY_STRING_NULL",
        "empty_string_null",
        "Oracle treats empty string '' as NULL, whereas PostgreSQL/MySQL/SQL Server distinguish '' from NULL.",
        "Insert both '' and NULL into string columns."});
  }
  if (containsCI(srcUp, "ORDER BY") &&
      !containsCI(tgtUp, "NULLS FIRST") && !containsCI(tgtUp, "NULLS LAST") &&
      srcNullsLast != tgtNullsLast) {
    suite.hazards.push_back(DifferentialHazard{
        "DIFF_HAZARD_NULL_SORT_ORDER",
        "null_sort_order",
        "ORDER BY ASC sorts NULLs LAST on Oracle/PostgreSQL vs FIRST on MySQL/SQL Server/SQLite.",
        "Insert a row with NULL sort key alongside non-null keys."});
  }
  if (sourceSql.find('/') != std::string_view::npos || targetSql.find('/') != std::string_view::npos) {
    const bool srcIntTrunc = (srcSpec.isFamily(compiler::DialectFamily::Postgres) ||
                              srcSpec.isFamily(compiler::DialectFamily::SqlServer) ||
                              srcSpec.isFamily(compiler::DialectFamily::Sqlite));
    const bool tgtIntTrunc = (tgtSpec.isFamily(compiler::DialectFamily::Postgres) ||
                              tgtSpec.isFamily(compiler::DialectFamily::SqlServer) ||
                              tgtSpec.isFamily(compiler::DialectFamily::Sqlite));
    if (srcIntTrunc != tgtIntTrunc) {
      suite.hazards.push_back(DifferentialHazard{
          "DIFF_HAZARD_INT_DIVISION",
          "division_semantics",
          "Integer division truncates in PostgreSQL/SQL Server/SQLite (5/2=2) vs decimal in MySQL/Oracle (5/2=2.5).",
          "Use numerator=5, denominator=2."});
    }
  }
  if ((containsCI(srcUp, "LIKE") || srcUp.find('=') != std::string::npos) &&
      (srcSpec.isFamily(compiler::DialectFamily::MySql) || tgtSpec.isFamily(compiler::DialectFamily::MySql) ||
       srcSpec.isFamily(compiler::DialectFamily::SqlServer) || tgtSpec.isFamily(compiler::DialectFamily::SqlServer))) {
    suite.hazards.push_back(DifferentialHazard{
        "DIFF_HAZARD_CASE_COLLATION",
        "case_collation",
        "Default string collation differs: MySQL/SQL Server are typically case-insensitive vs PostgreSQL/Oracle case-sensitive.",
        "Insert both 'Alpha' and 'alpha'."});
  }
  if (containsCI(srcUp, "LIMIT") || containsCI(srcUp, "FETCH ") || containsCI(srcUp, "TOP ") ||
      containsCI(srcUp, "ROWNUM")) {
    suite.hazards.push_back(DifferentialHazard{
        "DIFF_HAZARD_LIMIT_TIES",
        "pagination_ties",
        "Pagination without a unique tie-breaker can yield non-deterministic row order across engines.",
        "Insert two rows with identical sort key values."});
  }

  // 2. Synthesize minimal dual-dialect seed DDL & adversarial INSERTs.
  const auto tblNames = extractTableNames(source, sourceSql);
  compiler::NameResolutionContext ctx;
  ctx.dialect = source.dialect;
  for (const auto &tname : tblNames) {
    compiler::TableDefinition td;
    if (catalog) {
      if (auto found = catalog->findTable(ctx, {tname})) {
        td = *found;
      }
    }
    if (td.name.empty()) {
      td.name = tname;
      compiler::ColumnDefinition c1;
      c1.name = "id";
      c1.type = compiler::ValueType::Integer;
      c1.nonNullKnown = true;
      compiler::ColumnDefinition c2;
      c2.name = "val";
      c2.type = compiler::ValueType::Integer;
      compiler::ColumnDefinition c3;
      c3.name = "name";
      c3.type = compiler::ValueType::String;
      td.columns = {c1, c2, c3};
    }

    suite.seedDdlSource.push_back(renderSeedDdl(td, source));
    suite.seedDdlTarget.push_back(renderSeedDdl(td, target));

    // Emit 3 adversarial probe rows: normal/odd division, NULL/empty string, case-variant/tie.
    auto emitRow = [&](int rowId, bool useNull, bool useEmptyStr, const std::string &strSeed) {
      std::ostringstream ins;
      ins << "INSERT INTO " << td.name << " VALUES (";
      for (std::size_t cIdx = 0; cIdx < td.columns.size(); ++cIdx) {
        if (cIdx > 0) ins << ", ";
        const auto &col = td.columns[cIdx];
        if (useNull && !col.nonNullKnown && cIdx > 0) {
          ins << "NULL";
        } else {
          switch (col.type) {
          case compiler::ValueType::Integer:
          case compiler::ValueType::Decimal:
            ins << (cIdx == 0 ? rowId : (rowId == 1 ? 5 : 2));
            break;
          case compiler::ValueType::Boolean:
            ins << (rowId % 2 == 1 ? "TRUE" : "FALSE");
            break;
          case compiler::ValueType::String:
          default:
            ins << "'" << (useEmptyStr ? "" : strSeed) << "'";
            break;
          }
        }
      }
      ins << ");";
      return ins.str();
    };

    suite.seedInserts.push_back(emitRow(1, false, false, "Alpha"));
    suite.seedInserts.push_back(emitRow(2, true, false, "alpha"));
    suite.seedInserts.push_back(emitRow(3, false, involvesOracle, involvesOracle ? "" : "alpha"));
  }

  // 3. Build human-readable verification checklist.
  std::ostringstream chk;
  chk << "Differential Verification Checklist (" << suite.hazards.size() << " hazard(s)):\n";
  for (const auto &h : suite.hazards) {
    chk << "- [" << h.code << "] " << h.description << " Probe: " << h.probeValueHint << "\n";
  }
  suite.verificationChecklist = chk.str();
  return suite;
}

} // namespace quesail::sql::optimizer
