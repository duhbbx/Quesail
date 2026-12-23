// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql,
                const char *version = nullptr) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  if (version) opts.nativeProductVersion = sc::parseEngineVersion(version);
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql,
                  const char *version = nullptr) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  if (version) opts.nativeProductVersion = sc::parseEngineVersion(version);
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  // 1. openGauss
  checkValid("og-projection-alias-reuse-collation-for", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT CONCAT(CONVERT(fbytea, 'UTF8', 'GBK'), futf8_uni) COLLATE \"binary\" result, "
             "collation for(result) FROM t_diff_charset_columns");
  checkValid("og-set-names-utf8mb4", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SET NAMES utf8mb4");
  checkValid("og-set-names-gbk-collate", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SET NAMES gbk COLLATE gbk_bin");
  checkValid("og-charset-introducer-gbk-bit", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT _gbk B'11101001'");
  checkValid("og-charset-introducer-utf8mb4-bit", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT _utf8mb4 B'11101001'");

  // 2. DuckDB
  checkValid("duckdb-struct-field-request-type", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT count(*) > 1 FROM duckdb_logs_parsed('HTTP') WHERE request.type = 'GET'");
  checkValid("duckdb-struct-field-incomplete-table", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT a[1] = 'A', u.s = 'A' FROM nested");
  checkValid("duckdb-having-qualify-alias-reuse", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT g, sum(v) AS n, row_number() OVER (ORDER BY sum(v)) AS rn "
             "FROM (VALUES (1, 1), (2, 2)) t(g, v) GROUP BY g HAVING n >= 2 QUALIFY rn = 1");
  checkValid("duckdb-insert-or-replace", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "INSERT OR REPLACE INTO tbl (i) VALUES (1)");
  checkValid("duckdb-insert-or-ignore", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "INSERT OR IGNORE INTO tbl (i) VALUES (1)");
  checkValid("duckdb-insert-by-position", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "INSERT INTO tbl BY POSITION VALUES (5, 42)");
  checkValid("duckdb-insert-describe", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "INSERT INTO tbl_description DESCRIBE tbl");
  checkValid("duckdb-lambda-single-param", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT list_filter([4, 5, 6], x -> x > 4)");
  checkValid("duckdb-lambda-tuple-param", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT list_filter([1, 3, 1, 5], (x, i) -> x > i)");

  // 3. Snowflake
  checkValid("snowflake-flatten-column-aliases", sc::Dialect::Snowflake, sc::SqlExtension::None,
             "SELECT _u['foo'][0].bar FROM TABLE(FLATTEN(INPUT => [OBJECT_CONSTRUCT('foo', "
             "[OBJECT_CONSTRUCT('bar', 1)])])) AS _t0(seq, key, path, index, _u, this)");

  // 4. Exasol
  checkValid("exasol-drop-distribution-keys", sc::Dialect::Exasol, sc::SqlExtension::None,
             "ALTER TABLE my_table DROP DISTRIBUTION KEYS");
  checkValid("exasol-drop-distribution-and-partition-keys", sc::Dialect::Exasol, sc::SqlExtension::None,
             "ALTER TABLE my_table DROP DISTRIBUTION AND PARTITION KEYS");
  checkValid("exasol-create-table-like", sc::Dialect::Exasol, sc::SqlExtension::None,
             "CREATE TABLE t4 LIKE t1");
  checkValid("exasol-create-table-timestamp-local-tz", sc::Dialect::Exasol, sc::SqlExtension::None,
             "CREATE TABLE t (c1 TIMESTAMP WITH LOCAL TIME ZONE)");
  checkValid("exasol-create-table-identity-like-distribute", sc::Dialect::Exasol, sc::SqlExtension::None,
             "CREATE TABLE t5 (id INT IDENTITY PRIMARY KEY DISABLE, LIKE t1 INCLUDING DEFAULTS, "
             "g DOUBLE, DISTRIBUTE BY a, b)");
  checkValid("exasol-drop-table-cascade-constraints", sc::Dialect::Exasol, sc::SqlExtension::None,
             "DROP TABLE IF EXISTS \"MY_SCHEMA\".\"MY_TABLE\" CASCADE CONSTRAINTS");
  checkValid("exasol-rowid-window", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT rowid, ROW_NUMBER() OVER (PARTITION BY col1 ORDER BY col1 DESC) FROM t");

  // 5. SQL Server
  checkValid("sqlserver-update-udt-property", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "UPDATE dbo.Cities SET Location.X = 23.5 WHERE Name = 'Anchorage'");
  checkValid("sqlserver-drop-signature", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "DROP SIGNATURE FROM HumanResources.uspUpdateEmployeeLogin BY CERTIFICATE HumanResourcesDP");
  checkValid("sqlserver-create-function-returns-table-var", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "CREATE FUNCTION dbo.DataSet (@m TINYINT) RETURNS @xxx TABLE (a INT) "
             "AS BEGIN INSERT INTO @xxx VALUES (1); RETURN; END");

  // Negative checks (no loosening of unrelated errors)
  checkInvalid("pg-unknown-qualifier-still-rejected", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
               "SELECT missing.col FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 92 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave92_test: all checks passed\n";
  return 0;
}
