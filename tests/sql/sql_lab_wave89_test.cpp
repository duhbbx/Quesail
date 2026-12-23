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
  checkValid("pg-json-scalar-param", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT JSON_SCALAR(?)");
  checkValid("pg-json-format-encoding", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT JSON(? FORMAT JSON ENCODING UTF8 WITH UNIQUE KEYS)");
  checkValid("pg-json-query-default-param", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT JSON_QUERY(?, '$' WITH UNCONDITIONAL WRAPPER DEFAULT ? ON EMPTY DEFAULT ? ON ERROR)");
  checkValid("pg-alter-constraint-inherit", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "ALTER TABLE foo ALTER CONSTRAINT foo_check INHERIT, ALTER CONSTRAINT bar_check NO INHERIT");
  checkValid("pg-check-not-valid-no-inherit", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE t (a INT, CONSTRAINT c CHECK (a > 0) NOT VALID NO INHERIT)");
  checkValid("pg-create-default-conversion", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE DEFAULT CONVERSION myconv FOR 'UTF8' TO 'LATIN1' FROM myfunc");
  checkValid("pg-alter-trigger-depends-extension", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "ALTER TRIGGER emp_stamp ON emp DEPENDS ON EXTENSION emplib");

  // 2. SQL Server
  checkValid("ss-begin-tran-variable", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "BEGIN TRAN @TransactionName");
  checkValid("ss-create-proc-as-create-global-temp", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "CREATE PROCEDURE createMyGlobalTables AS CREATE TABLE ##globalTemporary1 (id INT DEFAULT 0)");
  checkValid("ss-select-into-output", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT machine.temperature INTO Output FROM Input");

  // 3. Hive & SparkSQL
  checkValid("hive-with-insert-partition", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "WITH a AS (SELECT * FROM b) INSERT INTO TABLE db.t PARTITION (a) SELECT * FROM b");
  checkValid("hive-window-pure-alias", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT p_mfgr, SUM(p_size) OVER w1 AS s1, SUM(p_size) OVER w2 AS s2 "
             "FROM part WINDOW w1 AS (PARTITION BY p_mfgr ORDER BY p_name RANGE BETWEEN 2 PRECEDING AND 2 FOLLOWING), "
             "w2 AS w1");
  checkValid("spark-window-forward-ref", sc::Dialect::SparkSql, sc::SqlExtension::None,
             "SELECT SUM(n_nationkey) OVER w1 FROM nation WINDOW w1 AS w2, w2 AS (ORDER BY n_nationkey)");
  checkInvalid("spark-window-cycle-rejected", sc::Dialect::SparkSql, sc::SqlExtension::None,
               "SELECT SUM(n_nationkey) OVER w1 FROM nation WINDOW w1 AS w2, w2 AS w1");
  checkValid("hive-limit-offset-comma", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT * FROM customers ORDER BY create_date LIMIT 2, 5");
  checkValid("hive-col-add-index", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "CREATE EXTERNAL TABLE mydb.ext_table (id INT, index INT, add MAP<STRING, STRING>)");
  checkValid("hive-sounds-like-xor", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT * FROM t WHERE col SOUNDS LIKE 'abc' AND (a XOR b)");
  checkValid("hive-lifecycle", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "CREATE TABLE IF NOT EXISTS t1 (id INT, name STRING) LIFECYCLE 29");
  checkValid("hive-interval-paren-expr", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT INTERVAL (1 + dt) DAY FROM t");
  checkValid("hive-table-props-source", sc::Dialect::SparkSql, sc::SqlExtension::Hive,
             "SELECT oo.si FROM over10k_orc('acid.fetch.deleted.rows'='true') oo ORDER BY si");

  // 4. StarRocks
  checkValid("sr-files-tvf", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT * FROM FILES(\"path\" = \"file:///tmp/hits.parquet\", \"format\" = \"parquet\")");
  checkValid("sr-json-arrow", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT PARSE_JSON(fieldvalue) -> 'k' AS code FROM t");

  // 5. MySQL
  checkValid("mysql-create-procedure", sc::Dialect::MySQL, sc::SqlExtension::None,
             "CREATE PROCEDURE f(a1 INT) BEGIN KILL QUERY a1; END");
  checkValid("mysql-create-procedure-definer", sc::Dialect::MySQL, sc::SqlExtension::None,
             "CREATE DEFINER = root@localhost PROCEDURE p1(IN val INT) BEGIN SET @x = val; END");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 89 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave89_test: all checks passed\n";
  return 0;
}
