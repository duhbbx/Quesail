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
  // 1. MariaDB
  checkSyntax("mariadb use db", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "USE show_table_lw_db;");
  checkSyntax("mariadb alter online table", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER ONLINE TABLE t1 CHECKSUM=1;");
  checkSyntax("mariadb vector index", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT, v VECTOR(1) NOT NULL, VECTOR INDEX (v)) ENGINE=InnoDB;");
  checkSyntax("mariadb create table values", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t VALUES (7), (3), (8);");
  checkSyntax("mariadb row_format page", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t3 (a INT) ROW_FORMAT=PAGE;");
  checkSyntax("mariadb range columns maxvalue unparenthesized", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (id INT) PARTITION BY RANGE COLUMNS (id) "
              "(PARTITION p10 VALUES LESS THAN (20), PARTITION p20 VALUES LESS THAN MAXVALUE);");

  // 2. MySQL 8.0
  checkSyntax("mysql engine_attribute table option", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (c1 INT) ENGINE_ATTRIBUTE='{\"key\":\"value\"}';");
  checkSyntax("mysql char set table option", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a VARCHAR(5) CHARSET utf8mb4) CHAR SET utf8mb4 ENGINE=InnoDB;");
  checkSyntax("mysql column secondary_engine_attribute", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t ADD COLUMN c INT SECONDARY_ENGINE_ATTRIBUTE='{}', ADD COLUMN z INT;");
  checkSyntax("mysql reset persist", sql::Dialect::MySQL, sql::SqlExtension::None,
              "RESET PERSIST system_var_name;");
  checkSyntax("mysql alter schema", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER SCHEMA mydb READ ONLY = 1 DEFAULT COLLATE utf8mb4_bin;");
  checkSyntax("mysql alter table tablespace storage", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t2 TABLESPACE ts_1 STORAGE DISK;");
  checkSyntax("mysql alter table comment with trailing opts", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE s.t COMMENT 'notes' AUTO_INCREMENT=5 COMPRESSION='zlib';");
  checkSyntax("mysql contextual start and view", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE VIEW v AS SELECT * FROM start WITH CHECK OPTION;");
  checkSyntax("mysql contextual drop view column", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t DROP b, DROP view RESTRICT;");
  checkSyntax("mysql sounds like bitwise or", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT a SOUNDS LIKE b | c FROM t1;");

  // 3. SQL Server (T-SQL)
  checkSyntax("sqlserver inner hash join", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 INNER HASH JOIN t2 ON t1.c1 = t2.c1;");
  checkSyntax("sqlserver left merge join", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 LEFT OUTER MERGE JOIN t2 ON t1.c1 = t2.c1;");
  checkSyntax("sqlserver rollback work", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ROLLBACK WORK;");
  checkSyntax("sqlserver rollback tran variable", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ROLLBACK TRANSACTION @tranVariable;");
  checkSyntax("sqlserver kill", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "KILL 12 WITH STATUSONLY;");
  checkSyntax("sqlserver legacy drop index", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "DROP INDEX authors.au_id_ind, authors.au_id_ind2;");
  checkSyntax("sqlserver filestream_on string", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t1 (c1 INT) FILESTREAM_ON 'aaa' TEXTIMAGE_ON 'bbb';");
  checkSyntax("sqlserver option extra hints", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 OPTION (CHECKCONSTRAINTS PLAN, KEEP UNION, BYPASS OPTIMIZER_QUEUE);");
  checkSyntax("sqlserver inline named default constraint", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t1 ([F] DATETIME2(5) HIDDEN NOT NULL CONSTRAINT [c1] DEFAULT '2010/01/01');");

  // 4. Dameng (DM8)
  checkSyntax("dameng top offset count", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT TOP 5, 10 * FROM emp ORDER BY id;");
  checkSyntax("dameng create schema", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE SCHEMA my_schema AUTHORIZATION sysdba;");
  checkSyntax("dameng drop schema", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP SCHEMA my_schema CASCADE;");
  checkSyntax("dameng create user", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE USER u1 IDENTIFIED BY \"Pwd123\" DEFAULT TABLESPACE MAIN;");
  checkSyntax("dameng alter user", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER USER u1 ACCOUNT UNLOCK;");
  checkSyntax("dameng drop user", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP USER u1 CASCADE;");
  checkSyntax("dameng create role", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE ROLE r_app;");
  checkSyntax("dameng create mview log", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE MATERIALIZED VIEW LOG ON t1 WITH PRIMARY KEY, ROWID;");
  checkSyntax("dameng create dblink", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE PUBLIC DATABASE LINK dblink1 CONNECT TO u1 IDENTIFIED BY \"p\" USING '127.0.0.1:5236';");
  checkSyntax("dameng drop dblink", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP PUBLIC DATABASE LINK dblink1;");
  checkSyntax("dameng flashback query", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT * FROM t1 WHEN TIMESTAMP '2025-01-01 00:00:00';");

  // 5. PostgreSQL (16/17/18)
  checkSyntax("pg copy on_error ignore", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 FROM STDIN WITH (FORMAT csv, HEADER MATCH, ON_ERROR ignore);");
  checkSyntax("pg copy log_verbosity and reject_limit", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 FROM STDIN WITH (FORMAT csv, ON_ERROR ignore, LOG_VERBOSITY verbose, REJECT_LIMIT 10);");
  checkSyntax("pg copy default", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 FROM STDIN WITH (FORMAT csv, DEFAULT 'n/a');");
  checkSyntax("pg geometric operators", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT a <<| b, a |>> b, a &<| b, a |&> b, a ?- b, a ?| b, a ?-| b, a ?|| b FROM geo;");
  checkSyntax("pg security label", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SECURITY LABEL FOR selinux ON TABLE t1 IS 'system_u:object_r:sepgsql_table_t:s0';");
  checkSyntax("pg xmltable", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT * FROM XMLTABLE('//row' PASSING xml_col COLUMNS id INT PATH '@id', val TEXT PATH 'val' DEFAULT 'n/a') AS xt;");
  checkSyntax("pg foreign key not enforced", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TABLE t2 (id INT PRIMARY KEY, p_id INT REFERENCES t1(id) NOT ENFORCED);");

  // 6. Intentional negative-contract preservation checks
  checkRejected("mysql desc remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE orders CHANGE description desc TEXT NOT NULL;");
  checkRejected("mysql any remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t RENAME INDEX any TO b;");
  checkRejected("mysql row_format page rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLE t3 (a INT) ROW_FORMAT=PAGE;");
  checkRejected("sqlserver ctas rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t1 AS SELECT 1;");
  checkRejected("postgres NOT comparison operand rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT c = NOT (a <> ANY (SELECT b FROM t)) FROM t;");

  if (gFailures > 0) {
    std::cerr << "Total failures: " << gFailures << '\n';
    return 1;
  }
  std::cout << "Wave 40 checks passed.\n";
  return 0;
}
