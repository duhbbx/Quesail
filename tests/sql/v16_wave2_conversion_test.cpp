// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_deep_lowering.hpp"
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/optimizer/differential_test_synth.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

namespace {

std::shared_ptr<SqlType> intType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<SqlType> textType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;
  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"user_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"amount", ValueType::Integer, intType(Nullability::Nullable), false},
      ColumnDefinition{"label", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(orders);

  TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"name", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(users);
  return cat;
}

void testColoredEGraphMultiDialectExtraction() {
  const MemoryCatalog cat = makeCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;

  const std::vector<DialectProfile> targets = {
      DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
      DialectProfile{Dialect::MySQL, SqlExtension::None},
      DialectProfile{Dialect::Oracle, SqlExtension::None},
      DialectProfile{Dialect::SQLServer, SqlExtension::None},
      DialectProfile{Dialect::MySQL, SqlExtension::ClickHouse},
      DialectProfile{Dialect::MySQL, SqlExtension::Doris},
  };

  const auto report = extractBestSqlAcrossDialects(
      DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
      "SELECT o.id, u.name FROM orders o INNER JOIN users u ON o.user_id = u.id WHERE o.amount > 10",
      targets, &cat, ctx);
  CHECK(report.ok);
  CHECK(report.sharedBaseClasses > 0);
  CHECK(report.targets.size() == 6);
  for (const auto &entry : report.targets) {
    CHECK(entry.usedColoredEGraph);
    CHECK(!entry.sql.empty());
    CHECK(entry.bestCost > 0.0);
    CHECK(!entry.idiomNotes.empty());
  }

  std::cout << "[PASS] DialectCostExtractor: sharedBaseClasses=" << report.sharedBaseClasses
            << " totalColoredNodes=" << report.totalColoredNodes
            << " targets=" << report.targets.size() << "\n";
}

void testProceduralDeepLowering() {
  const std::string oraProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_sync_audit(p_id IN NUMBER) IS
  PRAGMA AUTONOMOUS_TRANSACTION;
  v_row orders%ROWTYPE;
  v_ids t_id_list;
BEGIN
  pkg_ctx.g_last_user := p_id;
  SELECT id BULK COLLECT INTO v_ids FROM orders;
  COMMIT;
EXCEPTION
  WHEN DUP_VAL_ON_INDEX THEN
    RAISE_APPLICATION_ERROR(-20001, 'Duplicate order');
END;
/
)SQL";

  const auto pg = lowerProceduralDeepSemantics(
      DialectProfile{Dialect::Oracle, SqlExtension::None},
      DialectProfile{Dialect::PostgreSQL, SqlExtension::None},
      oraProc);
  CHECK(pg.ok);
  CHECK(pg.handledAutonomousTx);
  CHECK(pg.handledRowtypeOrBulk);
  CHECK(pg.handledPackageState);
  CHECK(pg.mappedErrorCodes);
  CHECK(pg.loweredSql.find("dblink_exec") != std::string::npos);
  CHECK(pg.loweredSql.find("unique_violation") != std::string::npos);
  CHECK(pg.loweredSql.find("ERRCODE = 'P0001'") != std::string::npos);

  const auto my = lowerProceduralDeepSemantics(
      DialectProfile{Dialect::Oracle, SqlExtension::None},
      DialectProfile{Dialect::MySQL, SqlExtension::None},
      oraProc);
  CHECK(my.ok);
  CHECK(my.mappedErrorCodes);
  CHECK(my.loweredSql.find("SIGNAL SQLSTATE '45000'") != std::string::npos);

  const auto ms = lowerProceduralDeepSemantics(
      DialectProfile{Dialect::Oracle, SqlExtension::None},
      DialectProfile{Dialect::SQLServer, SqlExtension::None},
      oraProc);
  CHECK(ms.ok);
  CHECK(ms.mappedErrorCodes);
  CHECK(ms.loweredSql.find("THROW 50001") != std::string::npos);

  std::cout << "[PASS] ProceduralDeepLowering: pgNotes=" << pg.notes.size()
            << " myNotes=" << my.notes.size() << " msNotes=" << ms.notes.size() << "\n";
}

void testDifferentialTestSynth() {
  const MemoryCatalog cat = makeCatalog();
  const auto suite = synthesizeDifferentialTestSuite(
      DialectProfile{Dialect::Oracle, SqlExtension::None},
      DialectProfile{Dialect::MySQL, SqlExtension::None},
      "SELECT id, amount / 2, label FROM orders WHERE label = 'Alpha' ORDER BY amount FETCH FIRST 10 ROWS ONLY",
      "SELECT id, amount / 2, label FROM orders WHERE label = 'Alpha' ORDER BY amount LIMIT 10",
      &cat);
  CHECK(!suite.seedDdlSource.empty());
  CHECK(!suite.seedDdlTarget.empty());
  CHECK(suite.seedDdlSource.front().find("NUMBER") != std::string::npos);
  CHECK(suite.seedDdlTarget.front().find("BIGINT") != std::string::npos);
  CHECK(suite.seedInserts.size() == 3);
  bool sawEmpty = false, sawNullSort = false, sawCollation = false, sawLimit = false;
  for (const auto &h : suite.hazards) {
    if (h.code == "DIFF_HAZARD_EMPTY_STRING_NULL") sawEmpty = true;
    if (h.code == "DIFF_HAZARD_NULL_SORT_ORDER") sawNullSort = true;
    if (h.code == "DIFF_HAZARD_CASE_COLLATION") sawCollation = true;
    if (h.code == "DIFF_HAZARD_LIMIT_TIES") sawLimit = true;
  }
  CHECK(sawEmpty);
  CHECK(sawNullSort);
  CHECK(sawCollation);
  CHECK(sawLimit);

  std::cout << "[PASS] DifferentialTestSynth: hazards=" << suite.hazards.size()
            << " seedInserts=" << suite.seedInserts.size() << "\n";
}

} // namespace

int main() {
  testColoredEGraphMultiDialectExtraction();
  testProceduralDeepLowering();
  testDifferentialTestSynth();
  std::cout << "ALL Wave 2C Conversion tests passed.\n";
  return 0;
}
