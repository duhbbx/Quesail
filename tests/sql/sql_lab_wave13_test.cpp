// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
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

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
  }
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "expected " + std::string(sql::statementKindName(expected)) +
                   ", got " + std::string(sql::statementKindName(root.kind)));
  }
}

} // namespace

int main() {
  // 1. OpenGauss: SUBSTRING ... FROM ... FOR, TIMESTAMPDIFF, anonymous block, CREATE INDEX ... COMMENT
  checkSyntax("opengauss substring from for", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT SUBSTRING('string'::bytea FROM -10 FOR 5) AS s");
  checkSyntax("opengauss timestampdiff", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT TIMESTAMPDIFF(day, '2018-01-01', now())");
  checkRootKind("opengauss anonymous begin block", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "BEGIN RAISE INFO 'hi'; END;", sql::StatementKind::RoutineBlock);
  checkRootKind("opengauss create index comment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE INDEX test_id_index ON test_new(id) COMMENT 'test_new_id_index'",
                sql::StatementKind::DialectAdminDdl);

  // 2. Snowflake: Named arguments =>, TABLESAMPLE / SAMPLE, LATERAL contextual identifier
  checkSyntax("snowflake named args", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT SEARCH(line, 'king', SEARCH_MODE => 'AND', ANALYZER => 'PATTERN_ANALYZER') FROM t");
  checkSyntax("snowflake tablesample rows", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t TABLESAMPLE (10 ROWS)");
  checkSyntax("snowflake sample bernoulli", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t SAMPLE BERNOULLI (10)");
  checkSyntax("snowflake lateral identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT lateral FROM t");

  // 3. SparkSQL & Hive: complex types + column COMMENT, arrow lambdas, prefix !, REFRESH, LOCK
  checkSyntax("spark complex types and comment", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "CREATE TABLE t (id INT COMMENT 'id', m MAP<STRING, ARRAY<INT>> COMMENT 'm', s STRUCT<a: INT, b: STRING>)");
  checkSyntax("hive complex types and comment", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE t (id INT COMMENT 'id', m MAP<STRING, ARRAY<INT>> COMMENT 'm', s STRUCT<a: INT, b: STRING>)");
  checkSyntax("spark arrow lambdas", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT transform(tags, t -> upper(t)), aggregate(items, 0, (acc, x) -> acc + x) FROM t");
  checkSyntax("spark prefix bang", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t WHERE !(age > 30)");
  checkRootKind("spark refresh materialized view", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "REFRESH MATERIALIZED VIEW db.mv", sql::StatementKind::RefreshMaterializedView);
  checkRootKind("hive lock database", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "LOCK DATABASE db EXCLUSIVE", sql::StatementKind::DialectMaintenance);

  // 4. ClickHouse: and/or/not/identity functional calls, INNER ARRAY JOIN identity, DROP ... ON CLUSTER
  checkSyntax("clickhouse logical functions", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT and(1, 2, 3), or(and(3, 0), 5), not(0)");
  checkSyntax("clickhouse array join identity", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT x, y FROM t INNER ARRAY JOIN (identity(arr))[1] AS x, identity(tup).a AS y");
  checkRootKind("clickhouse drop view on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP VIEW test ON CLUSTER '{cluster}'", sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse drop function on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP FUNCTION fn ON CLUSTER c1", sql::StatementKind::DialectAdminDdl);

  // 5. MariaDB & MySQL: ENUM(0x0061), quoted CHARACTER SET / COLLATE, MariaDB CREATE PROCEDURE
  checkSyntax("mysql enum binary literal and quoted charset", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (c ENUM(0x0061) CHARACTER SET 'Binary', name VARCHAR(20) CHARACTER SET 'utf8' COLLATE 'utf8_general_ci') ENGINE=MyISAM CHARACTER SET 'ujis'");
  checkSyntax("mariadb enum binary literal and quoted charset", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (c ENUM(0x0061) CHARACTER SET 'Binary', name VARCHAR(20) CHARACTER SET 'utf8' COLLATE 'utf8_general_ci') ENGINE=MyISAM CHARACTER SET 'ujis'");
  checkRootKind("mariadb create procedure", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE PROCEDURE sp1() BEGIN SELECT 1; END;", sql::StatementKind::RoutineBlock);

  // 6. DuckDB: ANTI / SEMI JOIN, FROM 'file.parquet'
  checkSyntax("duckdb anti join", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM t1 ANTI JOIN t2 ON t1.x = t2.x");
  checkSyntax("duckdb semi join", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM t1 SEMI JOIN t2 ON t1.x = t2.x");
  checkSyntax("duckdb string file source", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM 'data/events.parquet' AS e");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave13_test: all checks passed\n";
  return 0;
}
