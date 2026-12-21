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
  // 1. ClickHouse
  checkRootKind("clickhouse drop role", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP ROLE IF EXISTS role_name", sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse drop table sync", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DROP TABLE t SYNC", sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse alter table update where", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE events UPDATE event_count = event_count + 1 WHERE event_date = today() SETTINGS mutations_sync = 2",
                sql::StatementKind::DialectAdminDdl);

  // 2. MariaDB
  checkRootKind("mariadb alter database charset", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER DATABASE db CHARACTER SET 'latin1'", sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb alter database comment", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER DATABASE COMMENT 'comment'", sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb alter table add partition", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER TABLE t1 ADD PARTITION (PARTITION pm)", sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb alter table drop partition", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER TABLE t1 DROP PARTITION p1", sql::StatementKind::DialectAdminDdl);

  // 3. MySQL
  checkSyntax("mysql column auto_increment key", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (id INT AUTO_INCREMENT KEY)");
  checkSyntax("mysql column key auto_increment", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (id INT KEY AUTO_INCREMENT)");
  checkRootKind("mysql quoted undo tablespace", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE UNDO TABLESPACE 'undo_003' ADD DATAFILE 'undo_003.ibu'",
                sql::StatementKind::DialectAdminDdl);

  // 4. Hive & SparkSQL
  checkRootKind("sparksql alter table add nested column", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "ALTER TABLE prod.db.sample ADD COLUMN point.z DOUBLE",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("sparksql alter table add comment column", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "ALTER TABLE prod.db.iceberg_table ADD COLUMN comment STRING",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("hive create table skewed by", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "CREATE TABLE list_bucket_single (key STRING, value STRING) SKEWED BY (key) ON (1, 5, 6) STORED AS AVRO",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("hive create table null defined as", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "CREATE TABLE test_row_delim_null (id INT, name STRING) ROW FORMAT DELIMITED NULL DEFINED AS '\\N'",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("hive exists array lambda", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT EXISTS(arr, x -> x > 2)");
  checkSyntax("sparksql percentile_cont within group", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT department, percentile_cont(0.25) WITHIN GROUP (ORDER BY salary) AS pc1 FROM employees GROUP BY department");
  checkSyntax("sparksql listagg distinct within group", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT listagg(DISTINCT name, ',') WITHIN GROUP (ORDER BY name) FROM employees");

  // 5. Snowflake
  checkSyntax("snowflake autoincrement increment before start", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE x (y INT AUTOINCREMENT INCREMENT 2 START 10)");
  checkSyntax("snowflake oracle outer join plus", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT t1.c1, t2.c2 FROM t1, t2 WHERE t1.c1 = t2.c2(+)");
  checkSyntax("snowflake oracle outer join plus lhs", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT t1.c1, t2.c2 FROM t1, t2 WHERE t1.c1 (+) = t2.c2");
  checkSyntax("snowflake identifier call", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT IDENTIFIER('my_func')(1, 2)");
  checkSyntax("snowflake limit null", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM tbl LIMIT NULL");

  // 6. DuckDB
  checkSyntax("duckdb limit percent symbol", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM t LIMIT 10%");
  checkSyntax("duckdb limit percent keyword", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM t LIMIT 10 PERCENT");
  checkRootKind("duckdb alter table column type using", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "ALTER TABLE tbl ALTER col TYPE USING struct_insert(col, a := 42, b := NULL::VARCHAR)",
                sql::StatementKind::DialectAdminDdl);

  // 7. OpenGauss
  checkRootKind("opengauss create table comment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE TABLE partition_test (c1 INT, c2 INT) COMMENT 'partition comment'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss alter table constraint comment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t1 ADD CONSTRAINT fk_1 FOREIGN KEY (sid) REFERENCES t1 (pid) COMMENT 'fk'",
                sql::StatementKind::DialectAdminDdl);

  // Negative guards
  checkRootKind("mysql unquoted tablespace stays native", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLESPACE billing_space ENGINE=InnoDB", sql::StatementKind::Create);
  checkRejected("postgres within group distinct rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT percentile_cont(DISTINCT 0.5) WITHIN GROUP (ORDER BY x) FROM t");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave23_test: all checks passed\n";
  return 0;
}
