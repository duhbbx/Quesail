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
  checkSyntax("mariadb select into var", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT COUNT(*) FROM t1 INTO @cnt;");
  checkSyntax("mariadb alter table nowait", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 NOWAIT ADD b INT NULL, ALGORITHM = COPY, LOCK = NONE;");
  checkSyntax("mariadb alter table wait n", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 WAIT 5 ADD b INT NULL;");
  checkSyntax("mariadb parenthesized ctas", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t (a DECIMAL(10,2), b INT) ((SELECT a, a AS b FROM t1 WHERE a <= 3));");
  checkOk("mariadb convert using filename", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SELECT CONVERT('abc' USING filename);");
  checkSyntax("mariadb sounds like", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT a SOUNDS LIKE b IS NULL FROM t1;");

  // 2. MySQL 8.0
  checkSyntax("mysql sounds like", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT a SOUNDS LIKE b IS NULL FROM t1;");
  checkOk("mysql odbc fn escape", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT {fn NOW()};");
  checkSyntax("mysql parenthesized ctas", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) ((SELECT a FROM t1));");
  checkOk("mysql convert using filename", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT CONVERT('abc' USING filename);");

  // 3. Dameng (DM8)
  checkSyntax("dameng create tablespace", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLESPACE ts1 DATAFILE '/dm/ts1.dbf' SIZE 128 AUTOEXTEND ON NEXT 64 MAXSIZE 1024;");
  checkSyntax("dameng create public synonym", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE PUBLIC SYNONYM syn1 FOR hr.emp;");
  checkSyntax("dameng truncate table partition", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "TRUNCATE TABLE t1 PARTITION p1;");
  checkSyntax("dameng partition storage clause", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t1 (id INT, dt DATE) PARTITION BY RANGE (dt) "
              "(PARTITION p1 VALUES LESS THAN (DATE '2026-01-01') STORAGE (ON ts1));");

  // 4. SQL Server (T-SQL)
  checkSyntax("sqlserver create procedure", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE PROCEDURE [dbo].[ExampleProc] AS BEGIN "
              "SELECT ROW_NUMBER() OVER [win] AS [RowNum] FROM [dbo].[Transactions] "
              "WINDOW [win] AS (PARTITION BY [AccountID]); END;");
  checkSyntax("sqlserver column_set sparse hidden", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE tab_sparse ([A] INT, [B] CHAR(32) SPARSE HIDDEN NULL, "
              "[SpColset] XML COLUMN_SET FOR ALL_SPARSE_COLUMNS HIDDEN);");
  checkSyntax("sqlserver encrypted with column option", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE tab_enc (CustName NVARCHAR(60) COLLATE Latin1_General_BIN2 "
              "ENCRYPTED WITH (COLUMN_ENCRYPTION_KEY = key1, ENCRYPTION_TYPE = RANDOMIZED, "
              "ALGORITHM = 'AEAD_AES_256_CBC_HMAC_SHA_256') HIDDEN);");
  checkSyntax("sqlserver textimage_on", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t3 (id INT, c2 TEXT) ON [default] TEXTIMAGE_ON [Secondary];");
  checkSyntax("sqlserver cross apply tvf with hint", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t1 WITH (NOLOCK) CROSS APPLY dbo.tvf WITH (NOLOCK);");

  // 5. PostgreSQL
  checkSyntax("postgres inet <<= operator", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT inet '192.168.1.5' <<= inet '192.168.1.5';");
  checkSyntax("postgres inet >>= operator", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT inet '192.168.1.5' >>= inet '192.168.1.5';");
  checkSyntax("postgres inet << operator", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT inet '192.168.1.5' << inet '192.168.1.0/24';");
  checkSyntax("postgres joined table group alias", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "SELECT * FROM ((SELECT 1 AS a) CROSS JOIN (SELECT 2 AS b) t2) AS t;");

  // 6. Negative-contract sanity checks
  checkRejected("oracle optimizer hint still rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ INDEX(t idx) */ 1 FROM dual;");
  checkRejected("postgres NOT comparison operand still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT c = NOT (a <> ANY (SELECT b FROM t)) FROM t;");
  checkRejected("sqlserver fetch next without offset still rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT a FROM t ORDER BY a FETCH NEXT 5 ROWS ONLY;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 39 checks failed\n";
    return 1;
  }
  std::cout << "Wave 39 checks passed\n";
  return 0;
}
