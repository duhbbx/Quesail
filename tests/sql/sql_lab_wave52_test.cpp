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
  // 1. TiDB native syntax
  checkSyntax("tidb window from last ignore nulls", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT NTH_VALUE(val, 233) FROM LAST IGNORE NULLS OVER w FROM t "
              "WINDOW w AS (ORDER BY id);");
  checkSyntax("tidb partition by range", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (c1 INT, c2 DATE) PARTITION BY RANGE (c1) "
              "(PARTITION p1 VALUES LESS THAN (22));");
  checkSyntax("tidb partition by range columns interval", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (c1 INT, c2 DATETIME) PARTITION BY RANGE COLUMNS (c2) "
              "INTERVAL (1 DAY) FIRST PARTITION LESS THAN ('2022-01-02') "
              "LAST PARTITION LESS THAN ('2022-02-01');");
  checkSyntax("tidb tablesample percent", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM tbl1 TABLESAMPLE (10), tbl2 TABLESAMPLE (20);");
  checkSyntax("tidb tablesample regions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM tbl TABLESAMPLE REGIONS();");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");

  // 2. openGauss native syntax
  checkSyntax("opengauss cursor subquery expression", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT department_name, CURSOR(SELECT e.name FROM employees e) FROM departments d;");
  checkSyntax("opengauss inline unique index constraint", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_unique (f1 INTEGER, f2 INTEGER, "
              "CONSTRAINT con_t_unique UNIQUE INDEX USING BTREE(f1));");
  checkSyntax("opengauss create table replace as select", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE tb2 (col1 INT, id INT UNIQUE) REPLACE AS SELECT * FROM test1;");
  checkSyntax("opengauss create function single-quoted internal body", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE FUNCTION text_w_default_out(text_w_default) RETURNS cstring "
              "AS 'textout' LANGUAGE internal STRICT;");

  // 3. SQLite native syntax
  checkSyntax("sqlite contextual table name over", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE over (x, y);");
  checkSyntax("sqlite expr in quoted table", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1 IN \"from\";");
  checkSyntax("sqlite expr in contextual table", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1 IN abort;");
  checkSyntax("sqlite expr not in qualified table", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1 NOT IN main.t1;");
  checkRejected("sqlite pragma parameter rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info(?);");
  checkRejected("sqlite prefix glob rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "SELECT GLOB 'item_*';");

  // 4. IBM Db2 native syntax
  checkSyntax("db2 offset fetch expressions", sql::Dialect::Db2, sql::SqlExtension::None,
              "SELECT column_name FROM table_name OFFSET 1 + 2 ROW FETCH FIRST 1 + 2 ROWS ONLY;");
  checkSyntax("db2 lateral values", sql::Dialect::Db2, sql::SqlExtension::None,
              "SELECT x.num FROM LATERAL (VALUES (0), (1)) AS x (num);");
  checkSyntax("db2 cross join lateral select", sql::Dialect::Db2, sql::SqlExtension::None,
              "SELECT x.num, d.my_col FROM my_schema.my_table AS d "
              "CROSS JOIN LATERAL (SELECT 1 AS num FROM sysibm.sysdummy1) AS x;");
  checkSyntax("db2 xmlpattern index", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX idx_xml ON t(col) GENERATE KEY USING XMLPATTERN '/a/b' "
              "AS SQL VARCHAR(50) IGNORE INVALID VALUES;");

  // 5. CockroachDB native syntax
  checkSyntax("cockroach geography geometry array", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE geo_array_table (id INT, geog GEOGRAPHY ARRAY, geom GEOMETRY ARRAY);");
  checkSyntax("cockroach qualified wildcard function arg", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT ST_AsMVT(mvt_types_test.*) IS NOT NULL FROM mvt_types_test WHERE id = 2;");
  checkSyntax("cockroach bracketed show source", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT create_statement FROM [SHOW CREATE TABLE geog_table];");
  checkSyntax("cockroach bracketed select source", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT dsc FROM [SELECT dsc FROM geom_operators_test a] ORDER BY dsc ASC;");

  if (gFailures > 0) {
    std::cerr << "Wave 52 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 52 tests PASSED\n";
  return 0;
}
