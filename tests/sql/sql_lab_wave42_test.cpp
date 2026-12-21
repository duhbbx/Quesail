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
  // 1. MariaDB temporal queries
  checkSyntax("mariadb for system_time as of", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM t1 FOR SYSTEM_TIME AS OF TIMESTAMP '2025-01-01 00:00:00';");
  checkSyntax("mariadb for system_time between", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM t1 FOR SYSTEM_TIME BETWEEN '2025-01-01' AND '2026-01-01';");
  checkSyntax("mariadb for system_time from to", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM t1 FOR SYSTEM_TIME FROM '2025-01-01' TO '2026-01-01';");
  checkSyntax("mariadb for system_time all", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM t1 FOR SYSTEM_TIME ALL;");

  // 2. MySQL 8.0 operations & storage DDL
  checkSyntax("mysql create table encryption", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (id INT PRIMARY KEY) ENGINE = InnoDB ENCRYPTION = 'Y';");
  checkSyntax("mysql alter instance", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER INSTANCE ROTATE INNODB MASTER KEY;");
  checkSyntax("mysql import table", sql::Dialect::MySQL, sql::SqlExtension::None,
              "IMPORT TABLE FROM '/tmp/t1_*.sdi';");
  checkSyntax("mysql restart", sql::Dialect::MySQL, sql::SqlExtension::None,
              "RESTART;");
  checkSyntax("mysql change replication filter", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CHANGE REPLICATION FILTER REPLICATE_DO_DB = (db1);");

  // 3. SQL Server DBA & diagnostics
  checkSyntax("sqlserver dbcc checkdb", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "DBCC CHECKDB ('mydb') WITH NO_INFOMSGS;");
  checkSyntax("sqlserver waitfor delay", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "WAITFOR DELAY '00:00:05';");
  checkSyntax("sqlserver raiserror", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "RAISERROR (N'Error %d', 16, 1, 42) WITH NOWAIT;");

  // 4. Dameng (DM8)
  checkSyntax("dameng audit", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "AUDIT SELECT TABLE BY u1;");
  checkSyntax("dameng noaudit", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "NOAUDIT SELECT TABLE BY u1;");
  checkSyntax("dameng alter view compile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER VIEW v1 COMPILE;");
  checkSyntax("dameng alter mview refresh", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER MATERIALIZED VIEW mv1 REFRESH COMPLETE;");
  checkSyntax("dameng create domain", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE DOMAIN dom_email AS VARCHAR(100) CHECK (VALUE LIKE '%@%');");
  checkSyntax("dameng drop domain", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP DOMAIN dom_email CASCADE;");
  checkSyntax("dameng alter proc compile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER PROCEDURE sp_test COMPILE;");
  checkSyntax("dameng alter func compile", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER FUNCTION fn_test COMPILE;");
  checkSyntax("dameng alter package compile body", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER PACKAGE pkg_hr COMPILE BODY;");

  // 5. PostgreSQL production DDL
  checkSyntax("pg alter table set reloptions", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 SET (fillfactor = 80);");
  checkSyntax("pg alter table reset reloptions", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 RESET (autovacuum_enabled, fillfactor);");
  checkSyntax("pg alter table inherit", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t_child INHERIT t_parent;");
  checkSyntax("pg alter table no inherit", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t_child NO INHERIT t_parent;");
  checkSyntax("pg alter index set", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER INDEX idx_t1 SET (fillfactor = 90);");
  checkSyntax("pg alter index attach partition", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER INDEX idx_parent ATTACH PARTITION idx_p1;");
  checkSyntax("pg comment on extension", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COMMENT ON EXTENSION pg_trgm IS 'trigram matching';");
  checkSyntax("pg comment on policy", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COMMENT ON POLICY p_tenant ON t1 IS 'tenant isolation';");
  checkSyntax("pg comment on constraint", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COMMENT ON CONSTRAINT chk_pos ON t1 IS 'positive check';");

  // 6. Negative-contract preservation checks
  checkRejected("mariadb invalid for system_time rejected", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SELECT * FROM t1 FOR SYSTEM_TIME INVALID;");
  checkRejected("mysql desc remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE orders CHANGE description desc TEXT NOT NULL;");
  checkRejected("mysql any remains reserved", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t RENAME INDEX any TO b;");
  checkRejected("sqlserver ctas remains rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t1 AS SELECT 1;");
  checkRejected("postgres NOT comparison operand remains rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT c = NOT (a <> ANY (SELECT b FROM t)) FROM t;");

  if (gFailures > 0) {
    std::cerr << "Total failures: " << gFailures << '\n';
    return 1;
  }
  std::cout << "Wave 42 checks passed.\n";
  return 0;
}
