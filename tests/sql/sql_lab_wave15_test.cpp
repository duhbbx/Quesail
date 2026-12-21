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
  // 1. OpenGauss: ALTER TRIGGER, SET CURRENT_SCHEMA, ALTER TABLE ... MODIFY [COLUMN]
  checkRootKind("opengauss alter trigger enable", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TRIGGER trig_a ENABLE", sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss set current_schema", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SET current_schema = my_schema", sql::StatementKind::DialectSession);
  checkRootKind("opengauss alter table modify column", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 MODIFY COLUMN c1 VARCHAR(32)", sql::StatementKind::DialectAdminDdl);

  // 2. Hive & SparkSQL: IS TRUE/FALSE/UNKNOWN, MANAGED/TRANSACTIONAL TABLE, CALL,
  //    derived table column aliases, bare INNER JOIN
  checkSyntax("hive is false", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT id FROM t1 WHERE month NOT IN (3, 4) IS FALSE");
  checkSyntax("hive managed table", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE MANAGED TABLE t1 (id INT, name STRING)");
  checkSyntax("hive transactional table", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TRANSACTIONAL TABLE t1 (id INT, val STRING) PARTITIONED BY (ds STRING)");
  checkRootKind("spark call named args", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "CALL prod.system.create_changelog_view(table => 'db.sample', changelog_view => 'sc')",
                sql::StatementKind::DialectSession);
  checkSyntax("spark derived column aliases", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM (VALUES (1, 'a'), (2, 'b')) AS t1(id, name)");
  checkSyntax("spark bare inner join", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT a.id FROM t1 a JOIN t2 b");

  // 3. ClickHouse: contextual table/column identifiers, DROP HYPOTHETICAL PROJECTION,
  //    RENAME TABLE, CREATE DATABASE ON CLUSTER/ENGINE, Dynamic/JSON types
  checkSyntax("clickhouse table and column identifiers", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT approx_top_sum(5)(column, weight) FROM table");
  checkRootKind("clickhouse drop hypothetical projection", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP HYPOTHETICAL PROJECTION IF EXISTS p1 ON default.example",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse rename table", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "RENAME TABLE db.a TO db.b ON CLUSTER c1", sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse create database on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE DATABASE db1 ON CLUSTER c1 ENGINE = Atomic",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse dynamic and json types", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE TABLE t1 (x UInt32, y Dynamic(max_types = 10), z JSON(a String)) ENGINE = MergeTree ORDER BY x");

  // 4. Snowflake: PROJECTION POLICY, TRANSIENT / SCOPED TEMP TABLE, FLATTEN column aliases,
  //    ALTER SESSION SET, INSERT OVERWRITE / INSERT ALL
  checkSyntax("snowflake projection policy", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (id INT WITH PROJECTION POLICY p.q.r)");
  checkSyntax("snowflake transient table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE OR REPLACE TRANSIENT TABLE t (id INT)");
  checkSyntax("snowflake scoped temp table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE SCOPED TEMP TABLE t (id INT)");
  checkSyntax("snowflake flatten column aliases", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT value FROM TABLE(FLATTEN(INPUT => vals)) AS _u(seq, key, path, index, value, this)");
  checkRootKind("snowflake alter session set", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER SESSION SET autocommit = FALSE, QUERY_TAG = 'qtag'",
                sql::StatementKind::DialectSession);
  checkRootKind("snowflake insert overwrite", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "INSERT OVERWRITE TABLE t SELECT 1", sql::StatementKind::DialectDml);
  checkRootKind("snowflake insert all", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "INSERT ALL INTO t1 VALUES (1) INTO t2 VALUES (2) SELECT 1",
                sql::StatementKind::DialectDml);

  // 5. SQL Server: TRUNCATE TABLE ... WITH (PARTITIONS (...)), SET ROWCOUNT / SHOWPLAN_XML,
  //    constraint WITH FILLFACTOR = N
  checkRootKind("sqlserver truncate partitions", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "TRUNCATE TABLE t WITH (PARTITIONS (1, 2 TO 3))",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("sqlserver set rowcount", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SET ROWCOUNT 10", sql::StatementKind::DialectSession);
  checkRootKind("sqlserver set showplan_xml", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SET SHOWPLAN_XML ON", sql::StatementKind::DialectSession);
  checkSyntax("sqlserver constraint fillfactor", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t1 (a INT CONSTRAINT c1 UNIQUE CLUSTERED WITH FILLFACTOR = 34 ON [DEFAULT])");

  // 6. DuckDB: dynamic INTERVAL (expr) unit, qualified wildcard COUNT(t.*)
  checkSyntax("duckdb dynamic interval", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT CAST('2020-01-01' AS DATE) + INTERVAL (day_offset) DAY FROM t");
  checkSyntax("duckdb count qualified star", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT COUNT(t.*) FILTER (WHERE b > 0) FROM t");

  // 7. MariaDB & MySQL: VALUES query in MariaDB, SET STATEMENT ... FOR, STORAGE/COLUMN_FORMAT,
  //    SELECT modifiers, CAST(... AS CHAR ... CHARACTER SET / BINARY / UNICODE)
  checkSyntax("mariadb values in union", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT a FROM t1 UNION VALUES (3), (4)");
  checkRootKind("mariadb set statement for", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SET STATEMENT sql_mode = 'NO_ENGINE_SUBSTITUTION' FOR SELECT 1",
                sql::StatementKind::DialectSession);
  checkSyntax("mysql storage and column format", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (c1 INT STORAGE DISK COLUMN_FORMAT FIXED)");
  checkSyntax("mysql select modifiers", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT DISTINCT HIGH_PRIORITY STRAIGHT_JOIN SQL_CALC_FOUND_ROWS * FROM t");
  checkSyntax("mariadb select modifiers", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT DISTINCT HIGH_PRIORITY STRAIGHT_JOIN SQL_CALC_FOUND_ROWS * FROM t");
  checkSyntax("mariadb cast char charset", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT CAST('0' AS CHAR CHARACTER SET ucs2)");
  checkSyntax("mariadb cast char binary unicode", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT CAST('a' AS CHAR(10) BINARY UNICODE)");

  // 8. DuckDB bare numeric interval, Oracle SQL/JSON, Snowflake DATE_PART/DIRECTORY/TABLE/GLOB
  checkSyntax("duckdb bare numeric interval", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT DATE_ADD(TIMESTAMP '2024-01-01', INTERVAL 1 DAY)");
  checkSyntax("oracle json_value returning default on error", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_VALUE(doc, '$.a' RETURNING NUMBER DEFAULT 0 ON ERROR NULL ON EMPTY) FROM t");
  checkSyntax("oracle json_query wrapper empty array", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_QUERY(doc, '$.items' RETURNING VARCHAR2(4000) WITH WRAPPER EMPTY ARRAY ON ERROR) FROM t");
  checkSyntax("snowflake date_part from", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT DATE_PART(day FROM a) FROM t");
  checkSyntax("snowflake directory source", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM DIRECTORY(@s)");
  checkSyntax("snowflake table string literal", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM TABLE('MYDB.\"MYSCHEMA\".\"MYTABLE\"')");
  checkSyntax("snowflake glob identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT glob FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave15_test: all checks passed\n";
  return 0;
}
