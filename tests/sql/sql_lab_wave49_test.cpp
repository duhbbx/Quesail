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
  // 1. MySQL native syntax
  checkSyntax("mysql rename tables", sql::Dialect::MySQL, sql::SqlExtension::None,
              "RENAME TABLES child TO child1;");
  checkSyntax("mysql rename multiple tables", sql::Dialect::MySQL, sql::SqlExtension::None,
              "RENAME TABLES t1 TO t2, t3 TO t4;");
  checkSyntax("mysql substring from for", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT SUBSTRING(str FROM 1 FOR 6) FROM t1;");
  checkSyntax("mysql substr from", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT SUBSTR(str FROM 2) FROM t1;");
  checkSyntax("mysql substring comma form still parses", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT SUBSTRING(str, 1, 6) FROM t1;");
  checkRejected("mysql filter aggregate rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT COUNT(*) FILTER (WHERE a > 0) FROM t1;");

  // 2. MariaDB native syntax
  checkSyntax("mariadb rename tables", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "RENAME TABLES t1 TO t2;");
  checkSyntax("mariadb substring from for", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT SUBSTRING(str FROM 1 FOR 6) FROM t1;");
  checkSyntax("mariadb count filter where", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT COUNT(*) FILTER (WHERE seq > 0) FROM t1;");
  checkSyntax("mariadb avg filter where", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT AVG(seq) FILTER (WHERE seq <= 5) AS filtered_avg FROM t1;");
  checkSyntax("mariadb filter contextual alias", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT SUM(value) AS filter FROM t1;");

  // 3. SQL Server native syntax
  checkSyntax("sqlserver create database on primary log on", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE DATABASE [TestDb] ON PRIMARY (NAME = N'TestDb', "
              "FILENAME = N'C:\\data\\TestDb.mdf', SIZE = 8192KB) "
              "LOG ON (NAME = N'TestDb_log', FILENAME = N'C:\\data\\TestDb_log.ldf');");
  checkSyntax("sqlserver copy into", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "COPY INTO test_1 FROM 'https://acct.dfs.core.windows.net/data.csv' "
              "WITH (FILE_TYPE = 'CSV');");

  // 4. PostgreSQL native syntax
  checkSyntax("pg alter sequence owner to", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 OWNER TO app_role;");
  checkSyntax("pg alter sequence if exists set schema", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE IF EXISTS seq1 SET SCHEMA archive;");
  checkSyntax("pg alter sequence rename to", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 RENAME TO seq2;");
  checkSyntax("pg alter sequence set unlogged", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 SET UNLOGGED;");
  checkSyntax("pg alter sequence set logged", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 SET LOGGED;");
  checkSyntax("pg alter sequence owned by column", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 OWNED BY orders.id;");
  checkSyntax("pg alter sequence owned by none", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER SEQUENCE seq1 OWNED BY NONE;");
  checkSyntax("pg create sequence owned by column", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE SEQUENCE seq2 OWNED BY orders.id;");

  // 5. Oracle native syntax
  checkSyntax("oracle create sequence shard extend", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE SEQUENCE shard_extend_seq SHARD EXTEND;");
  checkSyntax("oracle create sequence noscale", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE SEQUENCE noscale_seq NOSCALE;");
  checkSyntax("oracle create sequence scale noextend", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE SEQUENCE scale_noextend_seq SCALE NOEXTEND;");
  checkSyntax("oracle create sequence nokeep order", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE SEQUENCE nokeep_seq NOKEEP ORDER;");
  checkSyntax("oracle create sequence session noorder", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE SEQUENCE sess_seq SESSION NOORDER;");
  checkSyntax("oracle create pluggable database", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE PLUGGABLE DATABASE pdb3 ADMIN USER admin IDENTIFIED BY pass DEFAULT TABLESPACE users;");
  checkSyntax("oracle alter pluggable database", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER PLUGGABLE DATABASE pdb3 OPEN READ WRITE;");
  checkSyntax("oracle drop pluggable database", sql::Dialect::Oracle, sql::SqlExtension::None,
              "DROP PLUGGABLE DATABASE pdb3 INCLUDING DATAFILES;");
  checkSyntax("oracle alter session set container", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER SESSION SET CONTAINER = pdb1;");
  checkSyntax("oracle cursor subquery expression", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT CURSOR(SELECT salary FROM employees e WHERE e.dept_id = d.dept_id) FROM departments d;");

  // 6. Dameng (DM8) native syntax
  checkSyntax("dameng create sequence order global", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE SEQUENCE dm_seq START WITH 1 INCREMENT BY 1 ORDER GLOBAL;");
  checkSyntax("dameng alter sequence noorder", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SEQUENCE dm_seq NOORDER;");
  checkSyntax("dameng cursor subquery expression", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT CURSOR(SELECT id FROM t1) FROM dual;");
  checkSyntax("dameng create audit policy", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE AUDIT POLICY p_login ACTIONS LOGON;");
  checkSyntax("dameng drop audit policy", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP AUDIT POLICY p_login;");
  checkSyntax("dameng comment on view", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "COMMENT ON VIEW v_emp IS 'employee view';");
  checkSyntax("dameng comment on materialized view", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "COMMENT ON MATERIALIZED VIEW mv_emp IS 'mv comment';");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 49 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 49 syntax checks passed.\n";
  return 0;
}
