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
  checkSyntax("mysql only contextual identifier", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT only FROM t1 WHERE only = 1;");
  checkSyntax("mysql json_table column charset collate", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT * FROM JSON_TABLE('[]', '$[*]' COLUMNS "
              "(p CHAR(1) CHARACTER SET hp8 COLLATE hp8_english_ci PATH '$.a')) AS t;");
  checkRejected("mysql memoptimize rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLE t (a INT) MEMOPTIMIZE FOR READ;");

  // 2. MariaDB native syntax
  checkSyntax("mariadb only contextual identifier", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT only FROM t1 WHERE only = 1;");
  checkSyntax("mariadb json_table row source", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM JSON_TABLE(@JSON, '$.SZ[1].OFFERS[1]' "
              "COLUMNS(NAME VARCHAR(30) PATH '$.NAME')) AS t_sz;");
  checkSyntax("mariadb json_table collate default", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT * FROM JSON_TABLE('[]', '$[*]' COLUMNS "
              "(p VARCHAR(10) CHARACTER SET latin1 COLLATE DEFAULT PATH '$.name')) AS t;");
  checkSyntax("mariadb convert to charset collate default", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 CONVERT TO CHARACTER SET utf8mb4 COLLATE DEFAULT;");

  // 3. SQL Server native syntax
  checkSyntax("sqlserver create index on partition scheme", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE INDEX ind1 ON t1 (c1) ON partitionScheme(c1);");
  checkSyntax("sqlserver create index on multi-col partition scheme", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE INDEX ind2 ON t1 (c1) ON partitionScheme(c1, c2, c3);");
  checkSyntax("sqlserver create unique index on filegroup", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE UNIQUE INDEX ix1 ON t1 (c1) ON [PRIMARY];");
  checkSyntax("sqlserver create table inline unique clustered on scheme", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t1 (a9 INT CONSTRAINT C3 UNIQUE CLUSTERED ON partScheme(col));");

  // 4. PostgreSQL native syntax
  checkSyntax("pg legacy copy from stdin with csv", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY on_update_fkey_table FROM STDIN WITH CSV;");
  checkSyntax("pg legacy copy to stdout with delimiter null csv header", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 TO STDOUT WITH DELIMITER ',' NULL '' CSV HEADER;");
  checkSyntax("pg legacy copy from stdin binary", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 FROM STDIN BINARY;");
  checkSyntax("pg legacy copy from stdin with csv quote escape", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 (a, b) FROM STDIN WITH CSV QUOTE '\"' ESCAPE '\\\\';");
  checkSyntax("pg parenthesized copy still parses", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "COPY t1 FROM STDIN WITH (FORMAT CSV, HEADER TRUE);");
  checkRejected("pg copy from file path rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "COPY t1 FROM '/tmp/x.csv';");

  // 5. Oracle native syntax
  checkSyntax("oracle keep column and alias", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT bs.keep keep, bs.keep_until keep_until FROM v$backup_set bs "
              "UNION ALL SELECT NULL keep, NULL keep_until FROM v$backup_piece bp;");
  checkSyntax("oracle aggregate keep dense_rank still parses", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT MAX(sal) KEEP (DENSE_RANK FIRST ORDER BY empno) FROM emp;");
  checkSyntax("oracle alter system set dispatchers", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER SYSTEM SET DISPATCHERS = '(INDEX=0)(PROTOCOL=TCP)';");
  checkSyntax("oracle alter system flush shared_pool", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER SYSTEM FLUSH SHARED_POOL;");
  checkSyntax("oracle alter session advise rollback", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER SESSION ADVISE ROLLBACK;");
  checkSyntax("oracle alter session enable parallel dml", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER SESSION ENABLE PARALLEL DML;");
  checkSyntax("oracle alter lockdown profile", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER LOCKDOWN PROFILE hr_prof ENABLE STATEMENT ALL EXCEPT = ('ALTER DATABASE');");
  checkSyntax("oracle create table memoptimize for write", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t_log(id INT PRIMARY KEY, status VARCHAR(10)) MEMOPTIMIZE FOR WRITE;");
  checkSyntax("oracle create table no memoptimize for read", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t_log2(id INT PRIMARY KEY) NO MEMOPTIMIZE FOR READ;");
  checkSyntax("oracle alter table enable validate constraint exceptions into", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER TABLE employees ENABLE VALIDATE CONSTRAINT emp_manager_fk EXCEPTIONS INTO exceptions;");

  // 6. Dameng (DM8) native syntax
  checkSyntax("dameng keep column and alias", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT t.keep keep FROM t;");
  checkSyntax("dameng alter session enable parallel dml", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SESSION ENABLE PARALLEL DML;");
  checkSyntax("dameng alter session advise commit", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER SESSION ADVISE COMMIT;");
  checkSyntax("dameng alter context", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER CONTEXT app_ctx USING app_pkg;");
  checkSyntax("dameng alter table exceptions into", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE employees ENABLE VALIDATE CONSTRAINT emp_fk EXCEPTIONS INTO exceptions;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 48 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 48 syntax checks passed.\n";
  return 0;
}
