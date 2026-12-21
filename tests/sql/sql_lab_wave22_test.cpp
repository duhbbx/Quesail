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

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) {
    fail(name, "expected rejection, but query succeeded");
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
  // 1. Snowflake
  checkRootKind("snowflake create interactive table", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE INTERACTIVE TABLE it1 (id INT) TARGET_LAG = '1 minute' WAREHOUSE = wh",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake create table identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE TABLE IDENTIFIER('t') (a INT)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake create table tag", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE TABLE t TAG (k = 'v')",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake create view comment", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE OR REPLACE VIEW v (a COMMENT 'c1', b) COMMENT = 'vc' AS SELECT a, b FROM t",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake alter table stage_file_format", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE t SET STAGE_FILE_FORMAT = (TYPE = CSV)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("snowflake alter table default_ddl_collation", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "ALTER TABLE t SET DEFAULT_DDL_COLLATION = 'en-ci'",
                sql::StatementKind::DialectAdminDdl);

  // 2. SparkSQL & Hive
  checkRootKind("sparksql repair table", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "REPAIR TABLE t", sql::StatementKind::DialectMaintenance);
  checkRootKind("sparksql reset", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "RESET", sql::StatementKind::DialectSession);
  checkRootKind("sparksql declare or replace variable", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "DECLARE OR REPLACE VARIABLE v INT DEFAULT 1",
                sql::StatementKind::DialectSession);
  checkRootKind("hive alter table enable no_drop", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "ALTER TABLE t ENABLE NO_DROP",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("sparksql exists array higher-order function", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT EXISTS(arr, x -> x > 1) FROM t");
  checkSyntax("sparksql for system_version as of", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t FOR SYSTEM_VERSION AS OF 123");
  checkSyntax("sparksql for system_time as of", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t FOR SYSTEM_TIME AS OF '2024-01-01'");
  checkSyntax("sparksql limit expression", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t LIMIT CAST(NULL AS INT)");
  checkSyntax("sparksql limit all", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM t LIMIT ALL");

  // 3. ClickHouse
  checkRootKind("clickhouse create table on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE TABLE t ON CLUSTER c (id UInt64) ENGINE = MergeTree ORDER BY id",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse bare in array", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * FROM t WHERE int_col IN int_arr");
  checkSyntax("clickhouse distinct on", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT DISTINCT ON (\"id\") * FROM t");

  // 4. MariaDB & MySQL
  checkSyntax("mariadb partition by range", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t (id INT) PARTITION BY RANGE (id) (PARTITION p0 VALUES LESS THAN (10))");
  checkSyntax("mariadb partition by list columns", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) PARTITION BY LIST COLUMNS (a) (PARTITION p0 VALUES IN (1, 2))");
  checkSyntax("mysql limit user variable", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT * FROM t LIMIT @varcount");
  checkRootKind("mysql set global transaction isolation", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SET GLOBAL TRANSACTION ISOLATION LEVEL READ UNCOMMITTED",
                sql::StatementKind::DialectSession);
  checkRootKind("mysql set session transaction isolation", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SET SESSION TRANSACTION ISOLATION LEVEL SERIALIZABLE",
                sql::StatementKind::DialectSession);

  // 5. OpenGauss
  checkRootKind("opengauss create type enum", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE TYPE t_mood AS ENUM ('sad', 'ok', 'happy')",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss create index using ubtree", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE INDEX idx_t ON t (id) USING ubtree",
                sql::StatementKind::DialectAdminDdl);

  // 6. SQL Server
  checkRootKind("sqlserver update statistics stays native", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "UPDATE STATISTICS dbo.SalesOrderDetail",
                sql::StatementKind::SqlServerUpdateStatistics);
  checkRootKind("sqlserver create semantic index", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE SEMANTIC INDEX si_1 ON dbo.books (summary) WITH (EXTERNAL_MODEL = m)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("sqlserver create workload classifier", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE WORKLOAD CLASSIFIER wc1 WITH (WORKLOAD_GROUP = 'wg1', MEMBERNAME = 'u1')",
                sql::StatementKind::DialectAdminDdl);

  // Negative guards
  checkRejected("postgres distinct on order mismatch", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT DISTINCT ON (a) a, b FROM t ORDER BY b");
  checkRootKind("tidb set session transaction stays native", sql::Dialect::TiDB, sql::SqlExtension::None,
                "SET SESSION TRANSACTION READ ONLY AS OF TIMESTAMP '2026-10-18 14:15:16'",
                sql::StatementKind::Transaction);
  checkRejected("sqlserver random option hint rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT 1 OPTION (SOME_RANDOM_HINT)");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave22_test: all checks passed\n";
  return 0;
}
