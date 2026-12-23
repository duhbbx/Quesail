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
  // 1. PostgreSQL
  checkValid("pg-exponent-between-arith", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT id FROM t_order WHERE id BETWEEN 1 + 2 * 3 ^ 4 AND 100");
  checkValid("pg-exponent-between-neg-chain", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT id FROM t_order WHERE id BETWEEN -2 ^ 3 ^ 2 AND 100");
  checkValid("pg-check-no-inherit", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE t (a INT, CONSTRAINT c CHECK (a > 0) NO INHERIT)");
  checkValid("pg-check-no-inherit-not-valid", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE t (a INT, CONSTRAINT c CHECK (a > 0) NO INHERIT NOT VALID)");
  checkValid("pg-alter-add-not-null-no-inherit", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "ALTER TABLE foo ADD NOT NULL id NO INHERIT");
  checkValid("pg-like-including-compression", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE foo (LIKE bar INCLUDING GENERATED INCLUDING COMPRESSION)");
  checkValid("pg-ctas-xmlserialize", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE foo_xml AS SELECT XMLSERIALIZE(CONTENT '<foo/>' AS pg_catalog.varchar(10)) AS foo_qualified");
  checkValid("pg-select-into-temp-table", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT film_id, title, length INTO TEMP TABLE short_film FROM film WHERE length < 60 ORDER BY title");
  checkValid("pg-select-into-table", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT film_id, title INTO TABLE film_r FROM film WHERE rating = 'R'");

  // 2. Oracle anonymous PL/SQL blocks
  checkValid("oracle-anon-begin-assign", sc::Dialect::Oracle, sc::SqlExtension::None,
             "BEGIN LOCAL_PARAM := 0; END;");
  checkValid("oracle-anon-begin-select-into-insert", sc::Dialect::Oracle, sc::SqlExtension::None,
             "BEGIN SELECT * INTO V_RECORD FROM EVENT WHERE ROWNUM = 1; INSERT INTO TMP_EVENT VALUES V_RECORD; END;");
  checkValid("oracle-anon-declare-cursor-begin-end", sc::Dialect::Oracle, sc::SqlExtension::None,
             "DECLARE CURSOR foo_cursor IS SELECT 1 foo_id FROM dual; BEGIN NULL; END;");
  checkInvalid("oracle-truncated-declare-still-rejected", sc::Dialect::Oracle, sc::SqlExtension::None,
               "DECLARE V_RECORD EVENT%ROWTYPE;");

  // 3. MySQL
  checkValid("mysql-create-function-charset", sc::Dialect::MySQL, sc::SqlExtension::None,
             "CREATE FUNCTION getText() RETURNS VARCHAR(20) CHARSET latin1 BEGIN RETURN 'Testtext'; END");
  checkValid("mysql-create-definer-function-collate", sc::Dialect::MySQL, sc::SqlExtension::None,
             "CREATE DEFINER='root'@'localhost' FUNCTION getText2() "
             "RETURNS VARCHAR(20) CHARACTER SET latin1 COLLATE latin1_german2_ci BEGIN RETURN 'Testtext'; END");
  checkValid("mysql-qualify-as-identifier", sc::Dialect::MySQL, sc::SqlExtension::None,
             "SELECT qualify.id FROM t qualify");

  // 4. DuckDB
  checkValid("duckdb-create-or-replace-trailing-comma", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE OR REPLACE TABLE db1.s1.t (c INT, c_squared AS (c * c),)");
  checkValid("duckdb-create-table-trailing-comma-generated", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE TABLE test (a INT NOT NULL, b INT GENERATED ALWAYS AS (a) VIRTUAL, c INT,)");
  checkValid("duckdb-exclude-3part-path", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * EXCLUDE (s1.t.c) FROM db1.s1.t, (SELECT 42) t");
  checkValid("duckdb-rename-3part-path", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * EXCLUDE (new_col) FROM (SELECT * RENAME (s1.t.c AS new_col) FROM db1.s1.t, (SELECT 42) t)");

  // 5. SQLite
  checkValid("sqlite-in-table-and-func-forms", sc::Dialect::SQLite, sc::SqlExtension::None,
             "SELECT a IN t, a NOT IN t, a IN main.t, a IN f(), a NOT IN f(1, 2), a IN main.f(1) FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 93 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave93_test: all checks passed\n";
  return 0;
}
