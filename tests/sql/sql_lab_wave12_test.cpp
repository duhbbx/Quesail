// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace sql = quesail::sql::compiler;

namespace {

int failures = 0;

void fail(std::string_view name, std::string_view detail) {
  ++failures;
  std::cerr << "FAIL: " << name << " — " << detail << "\n";
}

std::string formatDiagnostics(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) {
    out += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
  }
  return out;
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root statement, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "unexpected StatementKind");
  }
}

} // namespace

int main() {
  // 1. DuckDB: WITH RECURSIVE ... USING KEY (...), prefix @ absolute value
  checkRootKind("duckdb recursive cte using key", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "WITH RECURSIVE tbl(a, b) USING KEY (a, b) AS (SELECT a, b FROM (VALUES (1, 3), (2, 4)) AS t(a, b) UNION SELECT a + 1, b FROM tbl WHERE a < 3) SELECT * FROM tbl",
                sql::StatementKind::Select);
  checkRootKind("duckdb prefix @ paren", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SELECT @(-1) + 1", sql::StatementKind::Select);
  checkRootKind("duckdb prefix @ literal", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SELECT (@-1) + 1", sql::StatementKind::Select);

  // 2. ClickHouse: arrow lambdas, 3-arg dateDiff, [LEFT] ARRAY JOIN
  checkRootKind("clickhouse arrayMax multi-param lambda", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "SELECT arrayMax((x, y) -> x - y, [1, 3, 2], [3, 1, 2])",
                sql::StatementKind::Select);
  checkRootKind("clickhouse arrayMin single-param lambda", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "SELECT arrayMin(x -> x * 2, [1, 3, 2])",
                sql::StatementKind::Select);
  checkRootKind("clickhouse 3-arg dateDiff", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "SELECT dateDiff('yy', CAST('2021-12-29' AS DATE), CAST('2022-01-01' AS DATE))",
                sql::StatementKind::Select);
  checkRootKind("clickhouse left array join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "SELECT x, y FROM t LEFT ARRAY JOIN tup.2 AS x, arr[1] AS y",
                sql::StatementKind::Select);
  checkRootKind("clickhouse chained array join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "SELECT x FROM t ARRAY JOIN arr ARRAY JOIN arr AS x",
                sql::StatementKind::Select);

  // 3. SparkSQL & Hive: MERGE INTO, FIRST(... IGNORE NULLS), INSERT INTO ... TABLE, INTERVAL N UNIT, GROUPING SETS / WITH ROLLUP / WITH CUBE
  checkRootKind("sparksql merge into star", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "MERGE INTO prod.db.target t USING prod.db.source s ON t.id = s.id WHEN MATCHED THEN UPDATE SET * WHEN NOT MATCHED THEN INSERT *",
                sql::StatementKind::Merge);
  checkRootKind("sparksql first ignore nulls", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "SELECT FIRST(age IGNORE NULLS), LAST(id), SUM(id) FROM person",
                sql::StatementKind::Select);
  checkRootKind("sparksql insert into table", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "INSERT INTO students TABLE visiting_students",
                sql::StatementKind::Insert);
  checkRootKind("hive interval unquoted hour", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "SELECT * FROM t1 WHERE dt > CURRENT_DATE - INTERVAL 1 HOUR",
                sql::StatementKind::Select);
  checkRootKind("hive grouping sets trailing", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "SELECT a, b, SUM(c) FROM tab1 GROUP BY a, b GROUPING SETS ((a, b), a, b, ())",
                sql::StatementKind::Select);
  checkRootKind("hive with rollup", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "SELECT key, value, COUNT(*) FROM T1 GROUP BY key, value WITH ROLLUP",
                sql::StatementKind::Select);
  checkRootKind("hive with cube", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "SELECT key, value, COUNT(*) FROM T1 GROUP BY key, value WITH CUBE",
                sql::StatementKind::Select);

  // 4. Snowflake: TRY_CAST, MATCH_RECOGNIZE on derived query
  checkRootKind("snowflake try_cast number", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "SELECT TRY_CAST('1.2345' AS NUMBER(10, 3))",
                sql::StatementKind::Select);
  checkRootKind("snowflake try_cast call", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "SELECT TRY_CAST(FOO() AS TEXT)",
                sql::StatementKind::Select);
  checkRootKind("snowflake match_recognize derived", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "SELECT * FROM (SELECT x, y FROM a) AS s MATCH_RECOGNIZE (PARTITION BY x ORDER BY y PATTERN (A+) DEFINE A AS y > 0) m",
                sql::StatementKind::Select);

  if (failures > 0) {
    std::cerr << failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "sql_lab_wave12_test: all checks passed\n";
  return EXIT_SUCCESS;
}
