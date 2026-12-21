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
  // 1. MySQL & MariaDB
  checkSyntax("mysql anonymous constraint check", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (c2 INT, CONSTRAINT CHECK (c2 > 0))");
  checkSyntax("mysql anonymous constraint check enforced", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (c2 INT, CONSTRAINT CHECK (c2 > 0) ENFORCED)");
  checkSyntax("mariadb alter table add constraint check", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 ADD CONSTRAINT CHECK (b < 8)");
  checkSyntax("mysql named foreign key", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a INT, FOREIGN KEY fk (a) REFERENCES p (a))");
  checkSyntax("mysql quoted primary key name", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (id INT, PRIMARY KEY \"pk_name\" (id))");
  checkSyntax("mysql column on update current_timestamp", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (c DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP)");
  checkRootKind("mariadb create table transactional", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE TABLE t1 (a INT) ENGINE=Aria TRANSACTIONAL=1",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("mariadb layered parenthesized query tail", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE VIEW v1 AS (SELECT c1 FROM t1 ORDER BY c1 LIMIT 2) ORDER BY c1");

  // 2. ClickHouse
  checkRootKind("clickhouse truncate if exists", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "TRUNCATE IF EXISTS users", sql::StatementKind::DialectMaintenance);
  checkRootKind("clickhouse create table clone as", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "CREATE OR REPLACE TABLE t3 CLONE AS t2 ENGINE = MergeTree",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse alter table add column codec after", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE x ADD COLUMN z Int32 DEFAULT 0 CODEC(ZSTD) AFTER y",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse union settings into outfile", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT 1 UNION ALL SELECT 2 SETTINGS max_threads = 1 INTO OUTFILE 'output.csv'");

  // 3. SparkSQL & Hive
  checkSyntax("sparksql aggregate filter where", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT id, sum(quantity) FILTER (WHERE qty > 0) FROM t GROUP BY id");
  checkSyntax("sparksql order by all desc nulls last", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM data ORDER BY ALL DESC NULLS LAST");
  checkRootKind("sparksql alter table partition rename", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "ALTER TABLE default.StudentInfo PARTITION (age=10) RENAME TO PARTITION (age=12)",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("sparksql map subscript", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT s.summary['spark.app.id'] FROM t s");
  checkSyntax("sparksql question array subscript field", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT id FROM orders ORDER BY items?[0].price, id DESC");
  checkSyntax("hive map subscript double quotes", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT a.b[\"asdf\"] FROM db.t");
  checkRootKind("hive use catalog db", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "USE testcat.testdb_1", sql::StatementKind::DialectSession);
  checkRootKind("hive drop user mapping", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "DROP USER MAPPING 'joe' IN rp", sql::StatementKind::DialectAdminDdl);

  // 4. Snowflake
  checkSyntax("snowflake array_agg distinct within group", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT ARRAY_AGG(DISTINCT col) WITHIN GROUP (ORDER BY col DESC) FROM t");
  checkSyntax("snowflake listagg distinct within group", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT LISTAGG(DISTINCT name, ',') WITHIN GROUP (ORDER BY name) FROM t");
  checkSyntax("snowflake derived query sample seed", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM (SELECT * FROM mytable) SAMPLE (10) SEED (42)");

  // Negative guards
  checkRejected("postgres within group distinct rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT percentile_cont(DISTINCT 0.5) WITHIN GROUP (ORDER BY x) FROM t");
  checkRejected("postgres layered limited query rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "(SELECT 1 LIMIT 1) ORDER BY 1");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave24_test: all checks passed\n";
  return 0;
}
