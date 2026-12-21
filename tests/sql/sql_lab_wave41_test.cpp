// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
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
  if (!res->syntaxValid) fail(name, "expected syntaxValid:" + formatDiags(res->diagnostics));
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
  // 1. MariaDB
  checkSyntax("mariadb insert paren order limit", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "INSERT INTO t(c) ((SELECT a FROM t2 WHERE a <= 3) ORDER BY 1 DESC) LIMIT 2;");
  checkSyntax("mariadb ctas paren order limit", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t ((SELECT * FROM t1 WHERE a <= 3) ORDER BY 1 DESC) LIMIT 2;");
  checkSyntax("mariadb delete using limit", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "WITH cte AS (SELECT * FROM t1 WHERE c < 5) "
              "DELETE FROM t3 USING t3, cte WHERE t3.a = cte.a LIMIT 1;");

  // 2. MySQL 8.0
  checkSyntax("mysql create table data directory", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (x INT) DEFAULT CHARSET = utf8mb4 ENGINE = InnoDB DATA DIRECTORY '/var/lib/mysql/data';");
  checkSyntax("mysql create table tablespace storage", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (x INT) TABLESPACE ts1 STORAGE DISK ENGINE = InnoDB;");
  checkSyntax("mysql create user mfa", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE USER IF NOT EXISTS 'u'@'%' IDENTIFIED WITH 'caching_sha2_password' BY 'pw' "
              "AND IDENTIFIED WITH 'mysql_native_password' BY RANDOM PASSWORD;");
  checkSyntax("mysql straight_join right nested", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT * FROM t1 STRAIGHT_JOIN t2 STRAIGHT_JOIN t3 ON t3.id = t2.id ON t1.id = t2.id;");

  // 3. SQL Server (T-SQL)
  checkSyntax("sqlserver create sequence as int", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE SEQUENCE s NO MAXVALUE INCREMENT BY -1 START WITH 1 AS INT NO CACHE NO CYCLE MINVALUE 1;");
  checkSyntax("sqlserver scalar udf inline option", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE FUNCTION dbo.f(@x INT) RETURNS INT WITH INLINE = ON AS BEGIN RETURN @x; END;");
  checkSyntax("sqlserver create or alter function returns null on null input",
              sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE OR ALTER FUNCTION dbo.f(@x INT) RETURNS INT WITH SCHEMABINDING, RETURNS NULL ON NULL INPUT AS "
              "BEGIN RETURN @x; END;");
  checkSyntax("sqlserver shrinkdb and useplan hints", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 OPTION (USEPLAN 2, SHRINKDB PLAN);");

  // 4. Dameng (DM8)
  checkSyntax("dameng grant role", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "GRANT DBA TO u1;");
  checkSyntax("dameng revoke role", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "REVOKE DBA FROM u1;");
  checkSyntax("dameng set schema", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SET SCHEMA my_schema;");
  checkSyntax("dameng alter schema", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SCHEMA my_schema RENAME TO my_schema2;");
  checkSyntax("dameng alter role", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER ROLE r_app IDENTIFIED BY \"pwd\";");
  checkSyntax("dameng alter index rebuild", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER INDEX idx1 REBUILD ONLINE;");
  checkSyntax("dameng create context", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE CONTEXT ctx_app USING pkg_ctx;");
  checkSyntax("dameng create directory", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE DIRECTORY dir_dump AS '/data/dump';");
  checkSyntax("dameng drop directory", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP DIRECTORY dir_dump;");
  checkSyntax("dameng create profile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE PROFILE prof_app LIMIT FAILED_LOGIN_ATTEMPTS 5 PASSWORD_LIFE_TIME 90;");
  checkSyntax("dameng drop profile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP PROFILE prof_app CASCADE;");
  checkSyntax("dameng create type object", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE TYPE addr_t AS OBJECT (city VARCHAR2(50), zip VARCHAR2(10));");

  // 5. PostgreSQL
  checkSyntax("pg right nested join", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT * FROM a LEFT JOIN b INNER JOIN c ON c.id = b.id ON b.id = a.id;");
  checkSyntax("pg discard all", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "DISCARD ALL;");
  checkSyntax("pg load", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "LOAD 'auto_explain';");
  checkSyntax("pg reassign owned", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "REASSIGN OWNED BY old_role TO new_role;");
  checkSyntax("pg drop owned", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "DROP OWNED BY old_role CASCADE;");

  // 6. Negative-contract preservation checks
  checkRejected("mysql multi-table delete limit still rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DELETE FROM t3 USING t3, t1 WHERE t3.a = t1.a LIMIT 1;");
  checkRejected("mysql desc remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE orders CHANGE description desc TEXT NOT NULL;");
  checkRejected("mysql any remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t RENAME INDEX any TO b;");
  checkSyntax("sqlserver table type remains valid", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TYPE dbo.T AS TABLE (id INT PRIMARY KEY);");
  checkRejected("sqlserver ctas remains rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t1 AS SELECT 1;");
  checkRejected("postgres NOT comparison operand remains rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT c = NOT (a <> ANY (SELECT b FROM t)) FROM t;");

  if (gFailures > 0) {
    std::cerr << "Total failures: " << gFailures << '\n';
    return 1;
  }
  std::cout << "Wave 41 checks passed.\n";
  return 0;
}
