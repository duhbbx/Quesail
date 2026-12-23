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
  // 1. Trino START TRANSACTION (while keeping CREATE OR REPLACE ... IF NOT EXISTS rejected!)
  checkValid("trino-start-tx-rw-serializable", sc::Dialect::Trino, sc::SqlExtension::None,
             "START TRANSACTION READ WRITE, ISOLATION LEVEL SERIALIZABLE");
  checkValid("trino-start-tx-ro-rc", sc::Dialect::Trino, sc::SqlExtension::None,
             "START TRANSACTION ISOLATION LEVEL READ COMMITTED, READ ONLY");
  checkInvalid("trino-or-replace-if-not-exists-rejected", sc::Dialect::Trino, sc::SqlExtension::None,
               "CREATE OR REPLACE TABLE IF NOT EXISTS t (id BIGINT)");

  // 2. Impala TABLESAMPLE BERNOULLI, ILIKE, IREGEXP, modulo %
  checkValid("impala-tablesample-bernoulli", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT * FROM t1 TABLESAMPLE BERNOULLI(50)");
  checkValid("impala-ilike", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT 'fooBar' ILIKE 'FOOBAR'");
  checkValid("impala-not-ilike", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT 'ABCXYZ' NOT ILIKE 'ab_xyz'");
  checkValid("impala-iregexp", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT 'abcABC' IREGEXP '^[a-c]+$'");
  checkValid("impala-modulo-percent", sc::Dialect::Impala, sc::SqlExtension::None,
             "SELECT z FROM t3 WHERE z % 2 = 0");

  // 3. RisingWave cross-schema same-name joins, LATERAL, ON CONFLICT DO NOTHING
  checkValid("rw-cross-schema-same-table", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "SELECT s1.users.name, s2.users.email FROM s1.users, s2.users WHERE s1.users.id = s2.users.id");
  checkValid("rw-lateral-join-on", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "SELECT s.id, a.total FROM outer_t s LEFT JOIN LATERAL (SELECT SUM(f.amount) AS total FROM facts f WHERE f.id = s.id) a ON TRUE");
  checkValid("rw-create-table-on-conflict-nothing", sc::Dialect::PostgreSQL, sc::SqlExtension::RisingWave,
             "CREATE TABLE t1 (v1 INT, v2 INT, PRIMARY KEY (v1)) APPEND ONLY ON CONFLICT DO NOTHING");

  // 4. Snowflake START WITH ... CONNECT BY, positional $1, VALUES alias, MINHASH/COUNT(t.*)
  checkValid("sf-start-with-connect-by", sc::Dialect::Snowflake, sc::SqlExtension::None,
             "SELECT * FROM x START WITH a = b CONNECT BY c = PRIOR d");
  checkValid("sf-values-alias-no-as", sc::Dialect::Snowflake, sc::SqlExtension::None,
             "SELECT * FROM (VALUES (0) foo(bar))");
  checkValid("sf-minhash-star", sc::Dialect::Snowflake, sc::SqlExtension::None,
             "SELECT MINHASH(5, *) FROM t");
  checkValid("sf-count-qual-star", sc::Dialect::Snowflake, sc::SqlExtension::None,
             "SELECT COUNT(t.*) AS ca FROM t9 AS t");

  // 5. Redshift (+), EXCLUDE, PartiQL UNPIVOT, AT idx
  checkValid("rs-outer-join-plus", sc::Dialect::PostgreSQL, sc::SqlExtension::Redshift,
             "SELECT a.foo, b.bar FROM a, b WHERE a.baz = b.baz (+)");
  checkValid("rs-star-exclude", sc::Dialect::PostgreSQL, sc::SqlExtension::Redshift,
             "SELECT col1, *, col2 EXCLUDE (col3) FROM t");
  checkValid("rs-at-index", sc::Dialect::PostgreSQL, sc::SqlExtension::Redshift,
             "SELECT * FROM lineitem AS l (a, b, c) AT idx");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 87 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave87_test: all checks passed\n";
  return 0;
}
