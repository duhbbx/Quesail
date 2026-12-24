// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace quesail::sql::compiler;

bool hasCompletionItem(const CompletionResult &res, std::string_view label) {
  for (const auto &it : res.items) {
    if (it.label == label) return true;
  }
  return false;
}

void testPackratMemoization() {
  // 1. Deeply nested parentheses (60 levels) must finish quickly without exponential backtracking.
  std::string sql = "SELECT ";
  sql.append(60, '(');
  sql += "1";
  sql.append(60, ')');
  LanguageOptions opts;
  opts.limits.nesting = 256;
  const auto t0 = std::chrono::steady_clock::now();
  const auto res = compile(Dialect::PostgreSQL, sql, opts);
  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0)
          .count();
  assert(res && res->ok());
  assert(elapsedMs < 200);

  // 2. Parenthesized nested query triggers queryAhead/derivedTableAhead memo hits.
  std::string nested = "SELECT * FROM (((SELECT 1 AS a) UNION (SELECT 2 AS a))) AS t";
  const auto res2 = compile(Dialect::PostgreSQL, nested, opts);
  assert(res2 && res2->ok());
  assert(res2->lookaheadMemoHits > 0);
  std::cout << "  B1 Packrat OK (60-level parens: " << elapsedMs
            << " ms, memoHits=" << res2->lookaheadMemoHits << ")\n";
}

void testKeywordTable() {
  // 4-tier classification checks.
  assert(classifyDialectKeyword(Dialect::PostgreSQL, "SELECT") == KeywordTier::Reserved);
  assert(classifyDialectKeyword(Dialect::PostgreSQL, "LIKE") == KeywordTier::TypeFuncNameKeyword);
  assert(classifyDialectKeyword(Dialect::PostgreSQL, "BETWEEN") == KeywordTier::ColNameKeyword);
  assert(classifyDialectKeyword(Dialect::PostgreSQL, "CUSTOM_COL_XYZ") == KeywordTier::Unreserved);

  // Family-specific overrides.
  assert(classifyDialectKeyword(Dialect::MySQL, "VALUE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::MySQL, "XOR") == KeywordTier::Reserved);
  assert(classifyDialectKeyword(Dialect::MySQL, "UTC_TIMESTAMP") == KeywordTier::Reserved);

  assert(classifyDialectKeyword(Dialect::SQLServer, "TRUE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::SQLServer, "TYPE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::SQLServer, "ROWGUIDCOL") == KeywordTier::Reserved);

  assert(classifyDialectKeyword(Dialect::Oracle, "VALUE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::Oracle, "ROWNUM") == KeywordTier::Reserved);
  assert(classifyDialectKeyword(Dialect::Oracle, "LEVEL") == KeywordTier::Reserved);

  assert(classifyDialectKeyword(Dialect::SQLite, "VALUE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::SQLite, "TRUE") == KeywordTier::Unreserved);
  assert(classifyDialectKeyword(Dialect::SQLite, "SELECT") == KeywordTier::Reserved);

  // Verify delimiter requirements match the 4-tier classification across dialects.
  assert(isCoreReservedKeyword("SELECT"));
  assert(isCoreReservedKeyword("QUALIFY"));
  assert(!isCoreReservedKeyword("CUSTOM_IDENT"));
  assert(keywordNeedsDelimiterInDialect(Dialect::PostgreSQL, "SELECT"));
  assert(keywordNeedsDelimiterInDialect(Dialect::PostgreSQL, "LIKE"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::PostgreSQL, "BETWEEN"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::MySQL, "VALUE"));
  assert(keywordNeedsDelimiterInDialect(Dialect::MySQL, "XOR"));
  assert(keywordNeedsDelimiterInDialect(Dialect::MySQL, "UTC_DATE"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::SQLServer, "TRUE"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::SQLServer, "TYPE"));
  assert(keywordNeedsDelimiterInDialect(Dialect::SQLServer, "IDENTITYCOL"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::Oracle, "VALUE"));
  assert(keywordNeedsDelimiterInDialect(Dialect::Oracle, "ROWNUM"));
  assert(keywordNeedsDelimiterInDialect(Dialect::Oracle, "LEVEL"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::SQLite, "FALSE"));
  assert(keywordNeedsDelimiterInDialect(Dialect::SQLite, "INTERVAL"));
  assert(!keywordNeedsDelimiterInDialect(Dialect::PostgreSQL, "CUSTOM_IDENT"));
  std::cout << "  B2 4-tier keyword table OK\n";
}

void testFourInOneDdlDsl() {
  const std::vector<std::pair<std::string, std::string>> samples = {
      {"AlterDatabaseSetOption", "ALTER DATABASE app_db SET work_mem = '64MB'"},
      {"CreateTablespace", "CREATE TABLESPACE ts_fast LOCATION '/mnt/nvme' WITH (seq_page_cost = 1)"},
      {"DropTablespace", "DROP TABLESPACE IF EXISTS ts_old"},
      {"AlterTablespace", "ALTER TABLESPACE ts_fast RENAME TO ts_archive"},
      {"CreateExtension", "CREATE EXTENSION IF NOT EXISTS pg_trgm SCHEMA ext VERSION '1.6'"},
      {"CreatePublication", "CREATE PUBLICATION pub_orders FOR TABLE public.orders, public.items WITH (publish = 'insert')"},
      {"CreateSubscription", "CREATE SUBSCRIPTION sub_orders CONNECTION 'host=db' PUBLICATION pub_orders WITH (copy_data = true)"},
      {"RefreshMaterializedView", "REFRESH MATERIALIZED VIEW CONCURRENTLY mv_sales WITH DATA"},
  };

  for (const auto &[expectedName, sql] : samples) {
    const auto comp = compile(Dialect::PostgreSQL, sql);
    assert(comp != nullptr);
    const auto parsed = parseDialectAstBySchema(comp->tokens, 0);
    assert(parsed.ok);
    assert(parsed.statementName == expectedName);

    const auto dumped = dumpDialectAstBySchema(parsed.statementName, parsed.slots);
    assert(dumped.ok);
    assert(!dumped.dump.empty());

    const auto printed = printDialectAstBySchema(parsed.statementName, parsed.slots, Dialect::PostgreSQL);
    assert(printed.ok);
    const auto comp2 = compile(Dialect::PostgreSQL, printed.sql);
    assert(comp2 != nullptr);
    const auto reparsed = parseDialectAstBySchema(comp2->tokens, 0);
    assert(reparsed.ok);
    assert(reparsed.statementName == expectedName);
    const auto redumped = dumpDialectAstBySchema(reparsed.statementName, reparsed.slots);
    assert(redumped.ok && redumped.dump == dumped.dump);
  }

  // Expected keywords API checks.
  {
    const auto kws = expectedKeywordsForSchemaPrefix({"REFRESH", "MATERIALIZED"});
    assert(std::find(kws.begin(), kws.end(), "VIEW") != kws.end());
  }
  {
    const auto kws = expectedKeywordsForSchemaPrefix({"CREATE", "TABLESPACE", "TS_FAST"});
    assert(std::find(kws.begin(), kws.end(), "LOCATION") != kws.end());
    assert(std::find(kws.begin(), kws.end(), "WITH") != kws.end());
  }

  // Live completion integration checks.
  {
    const std::string q1 = "REFRESH MATERIALIZED ";
    const auto c1 = completeSql(Dialect::PostgreSQL, q1, q1.size());
    assert(hasCompletionItem(c1, "VIEW"));
  }
  {
    const std::string q2 = "CREATE TABLESPACE ts_fast ";
    const auto c2 = completeSql(Dialect::PostgreSQL, q2, q2.size());
    assert(hasCompletionItem(c2, "LOCATION"));
    assert(hasCompletionItem(c2, "WITH"));
  }
  std::cout << "  B3 4-in-1 DDL micro-grammar DSL OK (" << samples.size() << " stmts)\n";
}

} // namespace

int main() {
  testPackratMemoization();
  testKeywordTable();
  testFourInOneDdlDsl();
  std::cout << "quesail-sql-syntax-v15-round1 passed\n";
  return 0;
}
