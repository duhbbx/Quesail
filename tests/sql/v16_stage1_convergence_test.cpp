// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/parser_hotpath.hpp"
#include "quesail/sql/cst/green_arena.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/optimizer/differential_test_synth.hpp"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;
namespace opt = quesail::sql::optimizer;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

std::string jsonEscape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default: out.push_back(c); break;
    }
  }
  return out;
}

void writeJsonStringArray(const std::vector<std::string> &items) {
  std::cout << "[";
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i > 0) std::cout << ", ";
    std::cout << "\"" << jsonEscape(items[i]) << "\"";
  }
  std::cout << "]";
}

struct OraclePairCase {
  std::string name;
  sc::Dialect source;
  sc::SqlExtension sourceExt;
  sc::Dialect target;
  sc::SqlExtension targetExt;
  std::string sourceSql;
  std::string targetSql;
};

std::vector<OraclePairCase> buildOracleCases() {
  return {
      {"oracle_to_postgres", sc::Dialect::Oracle, sc::SqlExtension::None,
       sc::Dialect::PostgreSQL, sc::SqlExtension::None,
       "SELECT id, amount / 2 FROM orders WHERE note = '' ORDER BY created_at FETCH FIRST 5 ROWS ONLY",
       "SELECT id, amount / 2 FROM orders WHERE note = '' ORDER BY created_at LIMIT 5"},
      {"mysql_to_postgres", sc::Dialect::MySQL, sc::SqlExtension::None,
       sc::Dialect::PostgreSQL, sc::SqlExtension::None,
       "SELECT id, name FROM users WHERE name LIKE 'a%' ORDER BY id LIMIT 10",
       "SELECT id, name FROM users WHERE name LIKE 'a%' ORDER BY id LIMIT 10"},
      {"postgres_to_sqlserver", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
       sc::Dialect::SQLServer, sc::SqlExtension::None,
       "SELECT id, amount / 3 FROM orders ORDER BY id LIMIT 5",
       "SELECT TOP 5 id, amount / 3 FROM orders ORDER BY id"},
      {"mysql_to_doris", sc::Dialect::MySQL, sc::SqlExtension::None,
       sc::Dialect::MySQL, sc::SqlExtension::Doris,
       "SELECT id, SUM(amount) FROM orders GROUP BY id ORDER BY id LIMIT 10",
       "SELECT id, SUM(amount) FROM orders GROUP BY id ORDER BY id LIMIT 10"},
      {"postgres_to_clickhouse", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
       sc::Dialect::MySQL, sc::SqlExtension::ClickHouse,
       "SELECT id, amount FROM orders ORDER BY amount LIMIT 5",
       "SELECT id, amount FROM orders ORDER BY amount LIMIT 5"},
      {"oracle_to_mysql", sc::Dialect::Oracle, sc::SqlExtension::None,
       sc::Dialect::MySQL, sc::SqlExtension::None,
       "SELECT id, name FROM users WHERE name <> '' ORDER BY name FETCH FIRST 10 ROWS ONLY",
       "SELECT id, name FROM users WHERE name <> '' ORDER BY name LIMIT 10"},
  };
}

void emitOracleJson() {
  const auto cases = buildOracleCases();
  std::cout << "[\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto &c = cases[i];
    const auto suite = opt::synthesizeDifferentialTestSuite(
        sc::DialectProfile{c.source, c.sourceExt},
        sc::DialectProfile{c.target, c.targetExt},
        c.sourceSql, c.targetSql, nullptr);
    if (i > 0) std::cout << ",\n";
    std::cout << "  {\n";
    std::cout << "    \"pair\": \"" << jsonEscape(c.name) << "\",\n";
    std::cout << "    \"sourceSql\": \"" << jsonEscape(suite.sourceSql) << "\",\n";
    std::cout << "    \"targetSql\": \"" << jsonEscape(suite.targetSql) << "\",\n";
    std::cout << "    \"sourceDdl\": ";
    writeJsonStringArray(suite.seedDdlSource);
    std::cout << ",\n    \"targetDdl\": ";
    writeJsonStringArray(suite.seedDdlTarget);
    std::cout << ",\n    \"seedInserts\": ";
    writeJsonStringArray(suite.seedInserts);
    std::cout << ",\n    \"hazards\": [";
    for (std::size_t j = 0; j < suite.hazards.size(); ++j) {
      if (j > 0) std::cout << ", ";
      std::cout << "\"" << jsonEscape(suite.hazards[j].code) << "\"";
    }
    std::cout << "]\n  }";
  }
  std::cout << "\n]\n";
}

void testGreenArenaCompaction() {
  std::ostringstream sql;
  for (int i = 0; i < 60; ++i) {
    sql << "CREATE TABLE items_" << i
        << " (id BIGINT NOT NULL, tenant_id BIGINT NOT NULL, status VARCHAR(32), amount DECIMAL(18,4));\n";
  }
  cst::IncrementalCstSession session(sc::Dialect::PostgreSQL, sql.str());
  const std::size_t packed = session.compactColdSubtrees();
  const cst::CompactBlockStats st = session.compactStats();
  const cst::GreenCacheStats cacheSt = session.cacheStats();
  require(packed == 60, "expected 60 compacted statement blocks");
  require(st.dedupNodeHits > 0 || st.dedupTokenHits > 0 || cacheSt.nodeHits > 0,
          "expected deduplication hits via GreenArena hash-consing or GreenNodeCache");
  require(st.compressionRatio() < 1.0, "expected arena compressionRatio < 1.0");
  require(session.reconstructFromCompactStore() == session.text(),
          "expected byte-lossless reconstruction from compacted GreenArena");
  std::cout << "[PASS] GreenArena compaction: packed=" << packed
            << " dedupNodeHits=" << st.dedupNodeHits
            << " dedupTokenHits=" << st.dedupTokenHits
            << " cacheNodeHits=" << cacheSt.nodeHits
            << " savedBytes=" << st.dedupSavedBytes
            << " ratio=" << st.compressionRatio() << "\n";
}

void testHotpathSoaAndSpeculativeFork() {
  const auto pg = sc::analyzeWithHotpath(
      sc::Dialect::PostgreSQL,
      "SELECT (SELECT 1), (1, 2), amount::numeric(10,2), tags::text[] FROM orders;");
  require(pg.tokenCount > 0, "expected tokens in PG hotpath");
  require(pg.soaBytes < pg.estimatedAosBytes, "expected SoA footprint < AoS estimate");
  require(pg.postgresCastHits >= 2, "expected PG ::type casts detected via speculative fork");
  require(pg.speculativeMemoHits >= 2, "expected speculative memo hits on repeated :: cast probes");
  require(pg.rowVsSubqueryHits >= 1, "expected (SELECT 1) recognized by RowVsSubqueryParen fork");
  require(pg.compiledOk, "expected PG hotpath SQL to compile cleanly");

  const auto tsql = sc::analyzeWithHotpath(
      sc::Dialect::SQLServer,
      "UPDATE orders SET status = 'done' WHERE id = 1\nSELECT id, status FROM orders");
  require(tsql.tsqlBoundaries.size() == 2, "expected 2 implicit T-SQL statement boundaries");

  const auto sf = sc::analyzeWithHotpath(
      sc::Dialect::Snowflake,
      "SELECT payload:user.items[0]:price::NUMBER FROM events;");
  require(sf.semiStructuredPathHits >= 1, "expected Snowflake semi-structured path chain detected");

  std::cout << "[PASS] Hotpath SoA+Fork: pgSoa=" << pg.soaBytes
            << "B vs aoS=" << pg.estimatedAosBytes
            << "B pgCasts=" << pg.postgresCastHits
            << " memoHits=" << pg.speculativeMemoHits
            << " tsqlBoundaries=" << tsql.tsqlBoundaries.size()
            << " sfPaths=" << sf.semiStructuredPathHits << "\n";
}

std::shared_ptr<sc::SqlType> makeType(sc::TypeFamily fam, sc::Nullability nullability) {
  auto st = std::make_shared<sc::SqlType>();
  st->family = fam;
  st->nullability = nullability;
  return st;
}

void testOfflineDifferentialOracleSuite() {
  const auto cases = buildOracleCases();
  std::size_t totalHazards = 0;
  for (const auto &c : cases) {
    const auto suite = opt::synthesizeDifferentialTestSuite(
        sc::DialectProfile{c.source, c.sourceExt},
        sc::DialectProfile{c.target, c.targetExt},
        c.sourceSql, c.targetSql, nullptr);
    require(!suite.seedDdlSource.empty() && !suite.seedDdlTarget.empty(),
            "expected dual-dialect seed DDL for " + c.name);
    require(!suite.seedInserts.empty(), "expected adversarial seed INSERTs for " + c.name);
    totalHazards += suite.hazards.size();
  }
  require(totalHazards >= 6, "expected >= 6 cross-dialect hazards across 6 pairs");

  // Multi-dialect cost extraction smoke check.
  const std::vector<sc::DialectProfile> targets = {
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None},
      {sc::Dialect::Oracle, sc::SqlExtension::None},
      {sc::Dialect::SQLServer, sc::SqlExtension::None},
  };
  sc::NameResolutionContext ctx;
  ctx.dialect = sc::Dialect::PostgreSQL;
  const auto extracted = opt::extractBestSqlAcrossDialects(
      sc::DialectProfile{sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      "SELECT id, COUNT(*) FROM orders GROUP BY id",
      targets, nullptr, ctx);
  require(extracted.ok && extracted.targets.size() == 4,
          "expected 4 dialect cost-extracted plans");

  // Witness counterexample deterministic verification.
  sc::MemoryCatalog cat;
  sc::TableDefinition td;
  td.name = "orders";
  td.primaryKeyKnown = true;
  td.primaryKey = {"id"};
  td.columns = {
      sc::ColumnDefinition{"id", sc::ValueType::Integer,
                           makeType(sc::TypeFamily::Integer, sc::Nullability::NotNull), true},
      sc::ColumnDefinition{"note", sc::ValueType::String,
                           makeType(sc::TypeFamily::VarCharacter, sc::Nullability::Nullable), false},
  };
  cat.tables.push_back(td);
  const auto eq = opt::checkEquivalenceWithCounterexample(
      sc::DialectProfile{sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      "SELECT COUNT(*) FROM orders",
      "SELECT COUNT(note) FROM orders",
      cat, ctx);
  require(eq.counterexample.found,
          "expected counterexample proving COUNT(*) != COUNT(nullable)");
  std::cout << "[PASS] Offline Differential Oracle: pairs=" << cases.size()
            << " totalHazards=" << totalHazards
            << " extractedTargets=" << extracted.targets.size()
            << " witnessFound=" << eq.counterexample.found << "\n";
}

} // namespace

int main(int argc, char **argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--emit-oracle-json") {
    emitOracleJson();
    return 0;
  }
  testGreenArenaCompaction();
  testHotpathSoaAndSpeculativeFork();
  testOfflineDifferentialOracleSuite();
  std::cout << "All Stage 1 convergence checks passed.\n";
  return 0;
}
