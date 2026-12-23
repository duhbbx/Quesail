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

} // namespace

int main() {
  // 1. H2 unquoted date parts, CASE predicates, parenthesized row field & inline TABLE()
  checkValid("h2-datediff-century", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT DATEDIFF(CENTURY, DATE '2001-01-01', DATE '2101-01-01')");
  checkValid("h2-datediff-millennium", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT DATEDIFF(MILLENNIUM, DATE '2001-01-01', DATE '3001-01-01')");
  checkValid("h2-datediff-decade", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT DATEDIFF(DECADE, DATE '2010-01-01', DATE '2020-01-01')");
  checkValid("h2-date-trunc-iso-week", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT DATE_TRUNC(ISO_WEEK, TIMESTAMP WITH TIME ZONE '2015-05-29 15:14:13+10')");
  checkValid("h2-date-trunc-iso-week-year", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT DATE_TRUNC(ISO_WEEK_YEAR, DATE '2017-01-02')");
  checkValid("h2-case-when-is-null", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT CASE S WHEN IS NULL THEN 1 WHEN LIKE '%b' THEN 2 WHEN ILIKE 'C' THEN 3 WHEN REGEXP '[dQ]' THEN 4 ELSE 0 END FROM t");
  checkValid("h2-row-field-access", sc::Dialect::H2, sc::SqlExtension::None,
             "SELECT (R).A, (R).B FROM (VALUES CAST((1, 2) AS ROW(A INT, B INT))) T(R)");

  // 2. BigQuery date parts, WEEK(SUNDAY..SATURDAY) & WITH(a AS expr, a) local bindings
  checkValid("bq-date-diff-week-sunday", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT DATE_DIFF(DATE '2024-01-01', DATE '2024-01-15', WEEK(SUNDAY))");
  checkValid("bq-date-diff-week", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT DATE_DIFF(DATE '2024-01-07', DATE '2024-01-06', WEEK)");
  checkValid("bq-timestamp-trunc-week-sunday", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT TIMESTAMP_TRUNC(TIMESTAMP '2008-11-10 14:30:00+00', WEEK(SUNDAY), 'America/New_York')");
  checkValid("bq-datetime-trunc-week-monday", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT DATETIME_TRUNC(DATETIME '2024-06-15 10:00:00', WEEK(MONDAY))");
  checkValid("bq-with-expr-local-array", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT WITH(a AS [1, 2], a)[OFFSET(0)]");
  checkValid("bq-with-expr-local-scalar", sc::Dialect::GoogleSql, sc::SqlExtension::BigQuery,
             "SELECT WITH (a AS 1, a)");

  // 3. CockroachDB date/time calls, hash bucket DDL, UNIQUE WITHOUT INDEX & parenthesized INSERT source
  checkValid("crdb-current-date-call", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "SELECT now() - current_date()::timestamptz < interval '24h10s'");
  checkValid("crdb-localtimestamp-expr", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "SELECT localtimestamp(7::INT8)");
  checkValid("crdb-unique-without-index", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "CREATE TABLE unique_without_index (a INT UNIQUE WITHOUT INDEX)");
  checkValid("crdb-hash-bucket-count", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "CREATE TABLE t_hash (a INT PRIMARY KEY USING HASH WITH BUCKET_COUNT = 5, b INT)");
  checkValid("crdb-insert-paren-select", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb,
             "INSERT INTO t (SELECT t, t % 7 FROM generate_series(1, 10) g(t))");

  // 4. StarRocks TIME_SLICE(..., CEIL|FLOOR)
  checkValid("starrocks-time-slice-ceil", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT TIME_SLICE(TIMESTAMP '2024-01-01 00:00:00', INTERVAL 7 DAY, CEIL)");
  checkValid("starrocks-time-slice-floor", sc::Dialect::MySQL, sc::SqlExtension::StarRocks,
             "SELECT TIME_SLICE(TIMESTAMP '2024-01-01 00:00:00', INTERVAL 5 MINUTE, floor)");

  // 5. Exasol INVALID KEY, SELECT INTO TABLE & PREFERRING ... INVERSE
  checkValid("exasol-invalid-pk", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT INVALID PRIMARY KEY (first_name) FROM t1");
  checkValid("exasol-invalid-fk", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT INVALID FOREIGN KEY (nr, first_name) FROM t1 REFERENCING t2 (id, first_name)");
  checkValid("exasol-select-into-table", sc::Dialect::Exasol, sc::SqlExtension::None,
             "SELECT * INTO TABLE t2 FROM t1 ORDER BY 1");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 86 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave86_test: all checks passed\n";
  return 0;
}
