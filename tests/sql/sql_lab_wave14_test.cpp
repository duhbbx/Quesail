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
  // 1. Hive & SparkSQL: LOAD DATA, IS [NOT] DISTINCT FROM, constraint tail, column-less STORED AS,
  //    named args =>, ASOF JOIN, CREATE TABLE/VIEW AS VALUES
  checkRootKind("hive load data local", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "LOAD DATA LOCAL INPATH '/user/hive/data1' OVERWRITE INTO TABLE tbl PARTITION (ds='2024-01-01')",
                sql::StatementKind::DialectDataTransfer);
  checkSyntax("hive is distinct from", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT * FROM t WHERE a IS DISTINCT FROM b AND c IS NOT DISTINCT FROM d");
  checkSyntax("hive constraint enable novalidate", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE t (id INT, CONSTRAINT pk_t PRIMARY KEY (id) DISABLE NOVALIDATE RELY)");
  checkSyntax("hive columnless stored as", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE TABLE t STORED AS INPUTFORMAT 'foo1' OUTPUTFORMAT 'foo2'");
  checkSyntax("spark named args", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT fn(a => 1, b => 'x') FROM t");
  checkSyntax("spark asof join", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t1 LEFT ASOF JOIN t2 MATCH_CONDITION (t1.ts > t2.ts) USING (sym)");
  checkSyntax("spark bare asof join", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t1 ASOF JOIN t2 ON t1.sym = t2.sym");
  checkSyntax("spark create table as values", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "CREATE TABLE t AS VALUES (1, 'a'), (2, 'b')");

  // 2. OpenGauss: ALTER FUNCTION, ALTER TABLE MODIFY PARTITION, CHANGE [COLUMN]
  checkRootKind("opengauss alter function", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER FUNCTION f1(a INT) COMMENT 'hello'", sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss alter table modify partition", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 MODIFY PARTITION p1 REBUILD UNUSABLE LOCAL INDEXES",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss alter table change column", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 CHANGE COLUMN b1 b VARCHAR(32)",
                sql::StatementKind::DialectAdminDdl);

  // 3. DuckDB: DISTINCT ON, MODE(x) without WITHIN GROUP
  checkSyntax("duckdb distinct on", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT DISTINCT ON (g) g, v FROM t ORDER BY g, v");
  checkSyntax("duckdb mode without within group", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT g, mode(v) AS m FROM t GROUP BY g");

  // 4. SQL Server: constraint WITH (...) and optional ON <filegroup>
  checkSyntax("sqlserver constraint optimize sequential key", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ADD CONSTRAINT uq1 UNIQUE (a) WITH (OPTIMIZE_FOR_SEQUENTIAL_KEY = ON)");
  checkSyntax("sqlserver constraint with options and filegroup", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ADD CONSTRAINT pk1 PRIMARY KEY (a) WITH (PAD_INDEX = OFF) ON [PRIMARY]");

  // 5. ClickHouse: DELETE ... ON CLUSTER, CREATE FUNCTION ... AS (n) -> ..., ASOF joins, GLOBAL FULL ALL OUTER JOIN
  checkRootKind("clickhouse delete on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DELETE FROM tbl ON CLUSTER '{cluster}' WHERE date = '2024-01-01'",
                sql::StatementKind::DialectDml);
  checkRootKind("clickhouse create function", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE FUNCTION parity_str AS (n) -> IF(n % 2, 'odd', 'even')",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse left asof join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM foo LEFT ASOF JOIN bar ON foo.id = bar.id");
  checkSyntax("clickhouse global asof join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM foo GLOBAL ASOF JOIN bar ON foo.id = bar.id");
  checkSyntax("clickhouse global full all outer join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM foo GLOBAL FULL ALL OUTER JOIN bar ON foo.id = bar.id");

  // 6. MySQL & MariaDB: ROW(...) constructor, COLLATE DEFAULT, CREATE SERVER, ALTER TABLE REBUILD PARTITION
  checkSyntax("mysql row constructor", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT ROW(1, 2) = ROW(1, 2)");
  checkSyntax("mysql collate default", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a VARCHAR(10) COLLATE DEFAULT)");
  checkSyntax("mariadb collate default", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t (a VARCHAR(10) COLLATE DEFAULT)");
  checkRootKind("mariadb create server", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE SERVER s1 FOREIGN DATA WRAPPER mysql OPTIONS (HOST 'localhost')",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb alter table rebuild partition", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER TABLE t1 REBUILD PARTITION p22", sql::StatementKind::DialectAdminDdl);

  // 7. Snowflake: column [WITH] TAG / MASKING POLICY, ARRAY(T) / MAP(K,V) / OBJECT(...)
  checkSyntax("snowflake column tag and masking policy", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (id INT WITH TAG (k='v'), s VARCHAR MASKING POLICY p USING (id, s))");
  checkSyntax("snowflake structured types", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE t (a ARRAY(INT), b ARRAY(ARRAY(INT)), c OBJECT(x INT, y VARCHAR), d MAP(VARCHAR, INT))");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave14_test: all checks passed\n";
  return 0;
}
