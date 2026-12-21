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
  checkSyntax("mysql char set column option", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a VARCHAR(5) CHAR SET utf8mb4 COLLATE utf8mb4_bin) CHARSET=utf8mb4 ENGINE=InnoDB");
  checkRootKind("mysql grant identified by password", sql::Dialect::MySQL, sql::SqlExtension::None,
                "GRANT ALL ON db1.t1 TO 'jeffrey'@'localhost' IDENTIFIED BY PASSWORD 'auth_string'",
                sql::StatementKind::DialectGrant);
  checkRootKind("mysql repair no_write_to_binlog", sql::Dialect::MySQL, sql::SqlExtension::None,
                "REPAIR NO_WRITE_TO_BINLOG TABLE t1 QUICK EXTENDED",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("mysql create schema default encryption", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE SCHEMA db_name DEFAULT ENCRYPTION = 'Y'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb flush client_statistics", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "FLUSH CLIENT_STATISTICS", sql::StatementKind::DialectMaintenance);
  checkRootKind("mariadb alter ignore table", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER IGNORE TABLE t1 ADD CONSTRAINT CHECK (f > 0)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb alter table engine", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER TABLE t1 ENGINE=CSV", sql::StatementKind::DialectAdminDdl);
  checkSyntax("mariadb create table partition", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t4 (a INT) ENGINE=InnoDB PARTITION BY HASH(a) PARTITIONS 2");
  checkSyntax("mariadb select partition", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM t1 PARTITION (p0) ORDER BY c1");
  checkSyntax("mariadb show create user", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW CREATE USER user_name");

  // 2. ClickHouse: * APPLY(...), match() regex function
  checkSyntax("clickhouse star apply", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT * APPLY(sum) FROM columns_transformers");
  checkSyntax("clickhouse match call", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT match('ThOmAs', CONCAT('(?i)', x)) FROM t");

  // 3. Snowflake: IDENTIFIER(...), * EXCLUDE/RENAME/ILIKE
  checkSyntax("snowflake from identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM IDENTIFIER('mytable')");
  checkSyntax("snowflake star exclude rename", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * EXCLUDE foo RENAME bar AS baz FROM tbl");
  checkSyntax("snowflake star ilike exclude", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * ILIKE '%id%' EXCLUDE col FROM tbl");

  // 4. SQL Server: AS CLONE OF, EVENT NOTIFICATION, ALTER TABLE ... CONNECTION (...)
  checkRootKind("sqlserver create table clone", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE dbo.Employee AS CLONE OF dbo.EmployeeUSA AT '2023-05-23T14:24:10.325'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("sqlserver create event notification", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE EVENT NOTIFICATION en1 ON DATABASE FOR DDL_DATABASE_LEVEL_EVENTS TO SERVICE 'svc'",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("sqlserver alter table connection constraint", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "ALTER TABLE e52 ADD CONSTRAINT cnst CONNECTION (N1 TO N2, N3 TO N4) ON DELETE CASCADE",
                sql::StatementKind::DialectAdminDdl);

  // 5. Oracle: GRANT ... ON TABLE, GRANT USAGE ON SEQUENCE, MV BUILD/REFRESH/ENCRYPT, TABLE STORAGE
  checkRootKind("oracle grant select on table", sql::Dialect::Oracle, sql::SqlExtension::None,
                "GRANT SELECT ON TABLE t TO maria, harry", sql::StatementKind::DialectGrant);
  checkRootKind("oracle grant usage on sequence", sql::Dialect::Oracle, sql::SqlExtension::None,
                "GRANT USAGE ON SEQUENCE order_id TO sales_role", sql::StatementKind::DialectGrant);
  checkRootKind("oracle create mv refresh", sql::Dialect::Oracle, sql::SqlExtension::None,
                "CREATE MATERIALIZED VIEW sales_mv (year ENCRYPT, prod) BUILD IMMEDIATE REFRESH FAST ON COMMIT AS SELECT 1 FROM dual",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("oracle create table storage", sql::Dialect::Oracle, sql::SqlExtension::None,
                "CREATE TABLE t (id NUMBER) STORAGE (MAXEXTENTS 100 MAXSIZE UNLIMITED BUFFER_POOL KEEP)",
                sql::StatementKind::DialectAdminDdl);

  // 6. OpenGauss: ANALYZE, CREATE TABLE SUBPARTITION, ALTER TABLE ... AUTO_INCREMENT / AFTER
  checkRootKind("opengauss analyze", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ANALYZE test_index_table1", sql::StatementKind::DialectMaintenance);
  checkRootKind("opengauss create table subpartition", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE TABLE rp (id INT, g INT) PARTITION BY RANGE (id) SUBPARTITION BY LIST (g) (PARTITION p1 VALUES LESS THAN (10) (SUBPARTITION s1 VALUES (1)))",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("opengauss alter table after", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE t ADD COLUMN d INT AFTER a", sql::StatementKind::DialectAdminDdl);

  // 7. Hive & SparkSQL: ALTER MATERIALIZED VIEW, FULL OUTER JOIN without ON
  checkRootKind("hive alter materialized view", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "ALTER MATERIALIZED VIEW mv1 DISABLE REWRITE", sql::StatementKind::DialectAdminDdl);
  checkSyntax("sparksql full outer join no on", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT * FROM empty_table FULL OUTER JOIN t1");

  // Negative guards: preserve existing strict rejections
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("mysql executable comment rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT 1 /*!80000 + 2 */");
  checkRootKind("dameng create table storage stays native", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE TABLE dm_t (id INT) STORAGE (ON MAIN)", sql::StatementKind::Create);

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave21_test: all checks passed\n";
  return 0;
}
