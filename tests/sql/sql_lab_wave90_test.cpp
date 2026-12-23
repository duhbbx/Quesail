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
  // 1. StarRocks CAST(... AS VARCHAR) + JSON arrow
  checkValid("sr-cast-json-arrow-varchar", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT CAST(PARSE_JSON(fieldvalue) -> '00000000-0000-0000-0000-00000000' AS VARCHAR) AS code "
             "FROM (SELECT '{\"00000000-0000-0000-0000-00000000\":\"code01\"}') AS t(fieldvalue)");
  checkValid("sr-cast-int-varchar", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT CAST(123 AS VARCHAR), CAST('45' AS BIGINT)");

  // 2. TiDB partitions & table DDL (keeping spatial negative checks enforced!)
  checkValid("tidb-alter-drop-partitions", sc::Dialect::TiDB, sc::SqlExtension::None,
             "ALTER TABLE t DROP PARTITION p1, p2");
  checkValid("tidb-alter-add-partition-range", sc::Dialect::TiDB, sc::SqlExtension::None,
             "ALTER TABLE employees ADD PARTITION (PARTITION p1 VALUES LESS THAN (2010), "
             "PARTITION p2 VALUES LESS THAN MAXVALUE)");
  checkValid("tidb-create-table-nchar-varchar", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE t (a NCHAR VARCHAR(50))");
  checkValid("tidb-create-table-key-global-local", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE t (a INT PRIMARY KEY GLOBAL, b INT UNIQUE KEY LOCAL)");
  checkValid("tidb-create-table-like-paren", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE IF NOT EXISTS a (LIKE b)");
  checkValid("tidb-create-table-default-convert-using", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE t (a VARCHAR(32) DEFAULT (REPLACE(CONVERT(UPPER(UUID()) USING utf8mb4), '-', '')))");
  checkInvalid("tidb-spatial-index-rejected", sc::Dialect::TiDB, sc::SqlExtension::None,
               "CREATE SPATIAL INDEX si ON t (g)");
  checkInvalid("tidb-point-column-rejected", sc::Dialect::TiDB, sc::SqlExtension::None,
               "CREATE TABLE t (g POINT NOT NULL)");

  // 3. openGauss
  checkValid("og-integer-array-keyword", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "CREATE TEMP TABLE arrtest2 (i INTEGER ARRAY[4], f FLOAT8[])");
  checkValid("og-alter-set-without-oids", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "ALTER TABLE altwithoid SET WITHOUT OIDS");
  checkValid("og-alter-set-with-oids", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "ALTER TABLE altwithoid SET WITH OIDS");
  checkValid("og-create-table-unique-expr-include", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss,
             "CREATE TABLE t1 (f1 INT, f2 INT, f3 VARCHAR(20), UNIQUE((LOWER(f3))), UNIQUE(f1) INCLUDE(f2))");

  // 4. BigQuery
  checkValid("bq-nested-array-subscript", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT [[][SAFE_ORDINAL(0)]]");
  checkValid("bq-ai-generate-named-args", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT AI.GENERATE('Write a haiku', endpoint => 'gemini-2.5-flash', "
             "model_params => JSON '{\"generationConfig\": {\"temperature\": 0}}')");
  checkValid("bq-with-from-pipe-syntax", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "WITH bar AS (FROM foo) FROM bar |> WHERE sales >= 3 |> SELECT item, sales");
  checkValid("bq-interval-millisecond", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT DATETIME_SUB('2023-01-01T00:00:00', INTERVAL 1 MILLISECOND)");

  // 5. Exasol
  checkValid("exa-concat-operator", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT 'a' || 'b' FROM dual");
  checkValid("exa-flush-statistics", sc::Dialect::Exasol, sc::SqlExtension::None,
             "FLUSH STATISTICS");
  checkValid("exa-delete-star-from", sc::Dialect::Exasol, sc::SqlExtension::None,
             "DELETE * FROM staff");
  checkValid("exa-create-table-clob-len", sc::Dialect::Exasol, sc::SqlExtension::None,
             "CREATE TABLE t (c1 CLOB(2000))");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 90 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave90_test: all checks passed\n";
  return 0;
}
