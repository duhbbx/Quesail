// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

namespace sql = quesail::sql::compiler;

int gFailures = 0;

void fail(std::string_view name, std::string_view reason) {
  std::cerr << "FAIL [" << name << "]: " << reason << '\n';
  ++gFailures;
}

std::string formatDiags(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) out += " | " + d.message;
  return out;
}

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. MySQL digit-prefixed unquoted identifiers (1e5foo stays rejected)
  checkOk("mysql digit prefixed table and col", sql::Dialect::MySQL, sql::SqlExtension::None,
          "CREATE TABLE 00f (1d BIGINT)");
  checkOk("mysql digit prefixed qualified ident", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT 1db.1table.1column FROM 1db.1table");
  checkOk("mysql digit prefixed qualified column", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT t.15to29 FROM my_table AS t");
  checkRejected("mysql invalid scientific suffix stays rejected", sql::Dialect::MySQL,
                sql::SqlExtension::None, "SELECT 1e5foo");
  checkRejected("mysql invalid float suffix stays rejected", sql::Dialect::MySQL,
                sql::SqlExtension::None, "SELECT 1.5foo");

  // 2. Hive octal escapes, COUNT(DISTINCT) OVER, and 2-arg FIRST_VALUE/LAST_VALUE
  checkOk("hive octal string escapes", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
          "CREATE EXTERNAL TABLE page_view (id INT, name STRING) "
          "ROW FORMAT DELIMITED FIELDS TERMINATED BY '\\001' "
          "COLLECTION ITEMS TERMINATED BY '\\002'");
  checkOk("hive count distinct over partition", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
          "SELECT a, COUNT(DISTINCT a) OVER (PARTITION BY b) FROM t");
  checkOk("hive last_value 2-arg", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
          "SELECT LAST_VALUE(p_size, FALSE) OVER (PARTITION BY p_mfgr ORDER BY p_name) FROM part");

  // 3. SparkSQL optional ON/USING on LEFT/RIGHT outer joins
  checkOk("sparksql left outer join without on", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "SELECT * FROM empty_table LEFT OUTER JOIN t1");
  checkOk("sparksql right outer join without on", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "SELECT * FROM empty_table RIGHT OUTER JOIN t1");

  // 4. DuckDB subquery predicate in WHERE
  checkOk("duckdb subquery predicate in where", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT 1 FROM (SELECT 1) AS t(c) "
          "WHERE ((VALUES (1), (c) LIMIT 1 OFFSET 1) INTERSECT (SELECT 1))");

  // 5. SQL Server 2025 VECTOR_SEARCH TABLE = tbl AS src alias visibility
  checkOk("sqlserver vector_search cross apply alias", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT qt.qid, src.id, ann.distance FROM QueryTable qt "
          "CROSS APPLY VECTOR_SEARCH(TABLE = graphnode AS src, COLUMN = embedding, "
          "SIMILAR_TO = qt.qembedding, METRIC = 'cosine', TOP_N = 10) AS ann");
  checkOk("sqlserver vector_search from alias", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT t.id, s.distance, t.title FROM VECTOR_SEARCH(TABLE = [dbo].[wiki] AS t, "
          "COLUMN = [vec], SIMILAR_TO = @qv, METRIC = 'cosine', TOP_N = @k) AS s");
  checkRejected("sqlserver vector_search unknown alias still rejected", sql::Dialect::SQLServer,
                sql::SqlExtension::None,
                "SELECT missing_alias.id FROM VECTOR_SEARCH(TABLE = graphnode AS src, "
                "COLUMN = embedding, SIMILAR_TO = @qv, METRIC = 'cosine', TOP_N = 10) AS ann");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 35 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 35 tests passed.\n";
  return EXIT_SUCCESS;
}
