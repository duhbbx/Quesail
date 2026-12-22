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
  checkSyntax("mysql drop tables", sql::Dialect::MySQL, sql::SqlExtension::None,
              "DROP TABLES t1, t2;");
  checkSyntax("mysql drop temporary tables if exists", sql::Dialect::MySQL, sql::SqlExtension::None,
              "DROP TEMPORARY TABLES IF EXISTS tt1, tt2;");
  checkSyntax("mysql definer unquoted ipv4 host", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE DEFINER = u1@192.129.12.11 VIEW v3 AS SELECT * FROM t1;");
  checkSyntax("mysql definer unquoted dotted host", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE DEFINER = app@db1.internal VIEW v4 AS SELECT 1;");
  checkRejected("mysql create tables rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLES t1 (id INT);");
  checkRejected("mysql drop constraint if exists rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t1 DROP CONSTRAINT IF EXISTS c1;");

  // 2. MariaDB native syntax
  checkSyntax("mariadb drop tables if exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP TABLES IF EXISTS t1, t2;");
  checkSyntax("mariadb insert delayed", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "INSERT DELAYED INTO t1 VALUES (1);");
  checkSyntax("mariadb replace delayed", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "REPLACE DELAYED INTO t1 VALUES (1);");
  checkSyntax("mariadb drop constraint if exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 DROP CONSTRAINT IF EXISTS c1;");
  checkSyntax("mariadb drop foreign key if exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 DROP FOREIGN KEY IF EXISTS fk_1;");

  // 3. SQL Server native syntax
  checkSyntax("sqlserver create table empty schema three part name", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE d1..t1 (c1 INT);");
  checkSyntax("sqlserver create statistics graph node_id", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE STATISTICS stat2 ON n1(c1, $node_id, c2);");
  checkRejected("sqlserver drop tables rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "DROP TABLES t1;");

  // 4. PostgreSQL native syntax
  checkSyntax("pg prepare transaction", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "PREPARE TRANSACTION 'twophase_tab';");
  checkSyntax("pg commit prepared", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COMMIT PREPARED 'twophase_tab';");
  checkSyntax("pg rollback prepared", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ROLLBACK PREPARED 'twophase_tab';");
  checkSyntax("pg set session characteristics read write", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SET SESSION CHARACTERISTICS AS TRANSACTION READ WRITE;");
  checkSyntax("pg set session characteristics isolation serializable", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SET SESSION CHARACTERISTICS AS TRANSACTION ISOLATION LEVEL SERIALIZABLE, READ ONLY;");
  checkSyntax("pg normal prepare statement still parses", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "PREPARE q(int) AS SELECT $1;");
  checkRejected("pg drop tables rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "DROP TABLES t1;");

  // 5. Oracle native syntax
  checkSyntax("oracle purge table", sql::Dialect::Oracle, sql::SqlExtension::None,
              "PURGE TABLE t1;");
  checkSyntax("oracle purge index", sql::Dialect::Oracle, sql::SqlExtension::None,
              "PURGE INDEX idx1;");
  checkSyntax("oracle purge recyclebin", sql::Dialect::Oracle, sql::SqlExtension::None,
              "PURGE RECYCLEBIN;");
  checkSyntax("oracle purge dba_recyclebin", sql::Dialect::Oracle, sql::SqlExtension::None,
              "PURGE DBA_RECYCLEBIN;");
  checkSyntax("oracle purge tablespace user", sql::Dialect::Oracle, sql::SqlExtension::None,
              "PURGE TABLESPACE ts1 USER u1;");
  checkSyntax("oracle drop database", sql::Dialect::Oracle, sql::SqlExtension::None,
              "DROP DATABASE;");
  checkSyntax("oracle drop database including backups noprompt", sql::Dialect::Oracle, sql::SqlExtension::None,
              "DROP DATABASE INCLUDING BACKUPS NOPROMPT;");
  checkSyntax("oracle object view xmltype", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE OR REPLACE VIEW hr_po_tab OF XMLType ELEMENT \"PurchaseOrder\" "
              "WITH OBJECT ID DEFAULT AS SELECT 1 FROM dual;");
  checkSyntax("oracle object view with object identifier", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE VIEW dept_view OF dept_t WITH OBJECT IDENTIFIER (deptno) "
              "AS SELECT d.deptno FROM dept d;");
  checkSyntax("oracle drop database link still parses", sql::Dialect::Oracle, sql::SqlExtension::None,
              "DROP DATABASE LINK reports.example;");
  checkRejected("oracle drop tables rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "DROP TABLES t1;");

  // 6. Dameng (DM8) native syntax
  checkSyntax("dameng purge table", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "PURGE TABLE t1;");
  checkSyntax("dameng purge recyclebin", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "PURGE RECYCLEBIN;");
  checkSyntax("dameng purge tablespace user", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "PURGE TABLESPACE ts1 USER u1;");
  checkSyntax("dameng checkpoint", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CHECKPOINT(100);");
  checkSyntax("dameng alter system set compatible_mode", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SYSTEM SET 'COMPATIBLE_MODE' = 2 SPFILE;");
  checkSyntax("dameng alter system switch logfile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SYSTEM SWITCH LOGFILE;");
  checkSyntax("dameng alter database mount", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER DATABASE MOUNT;");
  checkSyntax("dameng alter database archivelog", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER DATABASE ARCHIVELOG;");
  checkSyntax("dameng alter session inherited", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SESSION SET CURRENT_SCHEMA = app;");
  checkRejected("dameng drop tables rejected", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "DROP TABLES t1;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 45 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 45 syntax checks passed.\n";
  return 0;
}
