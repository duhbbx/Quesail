// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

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

void expectValid(std::string_view name,
                 sql::Dialect dialect,
                 sql::SqlExtension ext,
                 std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty()) {
    fail(name, "expected valid SQL, got" + formatDiags(res->diagnostics));
  }
}

void expectNativeSelect(std::string_view name,
                        sql::Dialect dialect,
                        sql::SqlExtension ext,
                        std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty()) {
    fail(name, "expected valid native SELECT, got" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.empty() ||
      res->model.at(res->model.roots.front() - 1).kind != sql::StatementKind::Select) {
    fail(name, "expected StatementKind::Select");
  }
}

void expectNativeCreateTable(std::string_view name,
                             sql::Dialect dialect,
                             sql::SqlExtension ext,
                             std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->diagnostics.empty()) {
    fail(name, "expected valid native CREATE TABLE, got" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.empty() ||
      res->model.at(res->model.roots.front() - 1).kind != sql::StatementKind::Create) {
    fail(name, "expected StatementKind::Create");
  }
}

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. DuckDB Wave 79 additions
  expectNativeSelect("duck-exponent-pow", D::PostgreSQL, E::DuckDb,
                     "SELECT 2 ** 3");
  expectNativeSelect("duck-exponent-neg", D::PostgreSQL, E::DuckDb,
                     "SELECT 10 ** -2");
  expectValid("duck-alter-table-immediate", D::PostgreSQL, E::DuckDb,
              "ALTER TABLE db.t ADD PRIMARY KEY(j) IMMEDIATE");
  expectValid("duck-create-or-replace-schema", D::PostgreSQL, E::DuckDb,
              "CREATE OR REPLACE SCHEMA test");
  expectValid("duck-create-or-replace-sequence", D::PostgreSQL, E::DuckDb,
              "CREATE OR REPLACE SEQUENCE seq");
  expectValid("duck-create-view-pivot", D::PostgreSQL, E::DuckDb,
              "CREATE VIEW v AS PIVOT cities ON year USING sum(population)");
  expectValid("duck-create-or-replace-view-unpivot", D::PostgreSQL, E::DuckDb,
              "CREATE OR REPLACE VIEW v AS UNPIVOT t ON jan, feb");
  expectValid("duck-select-from-pivot", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM (PIVOT cities ON year USING sum(population))");
  expectValid("duck-select-from-unpivot", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM (UNPIVOT db1.t ON x, y)");
  expectValid("duck-create-table-check-int", D::PostgreSQL, E::DuckDb,
              "CREATE TABLE t (i INT, CHECK(0))");
  expectValid("duck-create-table-check-null", D::PostgreSQL, E::DuckDb,
              "CREATE TABLE t (i INT, CHECK(NULL))");
  expectValid("duck-create-table-check-col", D::PostgreSQL, E::DuckDb,
              "CREATE TABLE t (s INT, CHECK(s))");
  expectNativeCreateTable("duck-create-table-check-native", D::PostgreSQL, E::DuckDb,
                          "CREATE TABLE t (a INT CHECK(a > 0))");
  expectValid("duck-from-first-subquery", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM (FROM s1.t1)");
  expectValid("duck-trailing-comma-select", D::PostgreSQL, E::DuckDb,
              "SELECT a, b, FROM t");
  expectValid("duck-trailing-comma-group", D::PostgreSQL, E::DuckDb,
              "SELECT a, b FROM t GROUP BY a, b,");
  expectValid("duck-order-by-ordinal-collate", D::PostgreSQL, E::DuckDb,
              "SELECT s FROM (VALUES ('B'), ('a')) t(s) ORDER BY 1 COLLATE NOCASE");
  expectValid("duck-string-in-expr", D::PostgreSQL, E::DuckDb,
              "SELECT 'Hello' IN 'Hello World'");
  expectValid("duck-not-in-expr", D::PostgreSQL, E::DuckDb,
              "SELECT x NOT IN y FROM t");
  expectNativeSelect("duck-position-native", D::PostgreSQL, E::DuckDb,
                     "SELECT POSITION('a' IN 'abc')");

  // 2. TimescaleDB Wave 79 additions
  expectValid("ts-copy-from-program", D::PostgreSQL, E::TimescaleDb,
              "COPY hyper FROM PROGRAM 'cat /dev/null'");
  expectValid("ts-copy-to-program", D::PostgreSQL, E::TimescaleDb,
              "COPY hyper TO PROGRAM 'cat'");
  expectValid("ts-create-using-index-tablespace", D::PostgreSQL, E::TimescaleDb,
              "CREATE TABLE metrics (time TIMESTAMPTZ, id INT, PRIMARY KEY (time, id) USING INDEX TABLESPACE ts1)");
  expectValid("ts-alter-add-check-not-valid", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE metrics ADD CONSTRAINT chk_pos CHECK (id > 0) NOT VALID");
  expectValid("ts-alter-add-exclude-using", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE metrics ADD CONSTRAINT excl_id EXCLUDE USING btree (id WITH =)");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 79 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave79_test: all checks passed\n";
  return 0;
}
