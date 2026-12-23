// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  // 1. MySQL long-tail system vars, account IP, dynamic privileges, ORDER BY & NDB tablespaces
  checkValid("mysql-component-sysvar", sc::Dialect::MySQL, sc::SqlExtension::None,
             "SELECT @@global.validate_password.number_count");
  checkValid("mysql-default-sysvar", sc::Dialect::MySQL, sc::SqlExtension::None,
             "SELECT @@global.default.`key_buffer_size`");
  checkValid("mysql-grant-quoted-dyn-priv", sc::Dialect::MySQL, sc::SqlExtension::None,
             "GRANT 'SESSION_VARIABLES_ADMIN' ON *.* TO 'u2'");
  checkValid("mysql-grant-ipv4-host", sc::Dialect::MySQL, sc::SqlExtension::None,
             "GRANT ALL ON *.* TO test@127.0.0.1");
  checkValid("mysql-drop-user-ipv4-host", sc::Dialect::MySQL, sc::SqlExtension::None,
             "DROP USER test@127.0.0.1");
  checkValid("mysql-alter-order-by-qualified", sc::Dialect::MySQL, sc::SqlExtension::None,
             "ALTER TABLE t_order ORDER BY t_order.id, t_order.status DESC");
  checkValid("mysql-ndb-tablespace-dat", sc::Dialect::MySQL, sc::SqlExtension::None,
             "CREATE TABLESPACE ts1 ADD DATAFILE 'data1.dat' EXTENT_SIZE 8M INITIAL_SIZE 2G ENGINE NDBCLUSTER");
  checkInvalid("mysql-innodb-tablespace-dat-still-rejected", sc::Dialect::MySQL, sc::SqlExtension::None,
               "CREATE TABLESPACE ts_bad ADD DATAFILE 'data1.dat' ENGINE = InnoDB");

  // 2. openGauss regex operators, index rebuild, tablespace MAXSIZE & 3-arg CAST
  checkValid("opengauss-regex-not-match", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT * FROM test_byte_regex WHERE city !~ 'a'");
  checkValid("opengauss-regex-match-ci", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT * FROM test_byte_regex WHERE city ~* 'abc'");
  checkValid("opengauss-alter-index-rebuild", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "ALTER INDEX idx_test REBUILD");
  checkValid("opengauss-alter-index-unusable", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "ALTER INDEX idx_test UNUSABLE");
  checkValid("opengauss-create-tablespace-maxsize", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "CREATE TABLESPACE ts1 LOCATION '/openGauss/tbspc_test' MAXSIZE = '19M'");
  checkValid("opengauss-cast-format", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "SELECT CAST('2026-01-01' AS TIMESTAMP, 'YYYY-MM-DD') FROM dual");

  // 3. DuckDB wildcard selectors, reservoir/percent sampling, DO UPDATE w/o target & struct CHECK
  checkValid("duckdb-star-glob", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * GLOB 'col*' FROM tbl");
  checkValid("duckdb-star-similar-to", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * SIMILAR TO 'col.' FROM tbl");
  checkValid("duckdb-tablesample-reservoir", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * FROM tbl TABLESAMPLE reservoir(20%)");
  checkValid("duckdb-tablesample-shorthand", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "SELECT * FROM addresses TABLESAMPLE 10%");
  checkValid("duckdb-insert-on-conflict-no-target", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "INSERT INTO tbl VALUES (1, 52) ON CONFLICT DO UPDATE SET j = EXCLUDED.j");
  checkValid("duckdb-create-table-struct-check", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb,
             "CREATE TABLE s2 (s STRUCT(a STRUCT(x INT)), CHECK (s2.s.a.x > 0))");

  // 4. PostgreSQL CURRENT_TIME(p) and BEGIN ATOMIC ; ...
  checkValid("pg-current-time-precision", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT CURRENT_TIME(3)");
  checkValid("pg-localtime-precision", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT LOCALTIME(6)");
  checkValid("pg-localtimestamp-precision", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT LOCALTIMESTAMP(3)");
  checkValid("pg-begin-atomic-empty-stmt", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE FUNCTION foo() RETURNS int BEGIN ATOMIC ; RETURN 1;; END");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 85 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave85_test: all checks passed\n";
  return 0;
}
