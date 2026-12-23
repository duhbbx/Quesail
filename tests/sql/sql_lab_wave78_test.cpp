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

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. DuckDB
  expectValid("duck-asof-left-join", D::PostgreSQL, E::DuckDb,
              "SELECT t.symbol, p.price FROM trades AS t ASOF LEFT JOIN prices AS p ON t.symbol = p.symbol AND t.ts >= p.ts");
  expectValid("duck-in-list-bracket", D::PostgreSQL, E::DuckDb,
              "SELECT 17 IN [x, y, z,] FROM t");
  expectValid("duck-temp-seq", D::PostgreSQL, E::DuckDb,
              "CREATE TEMPORARY SEQUENCE seq START 1");
  expectValid("duck-hash-param", D::PostgreSQL, E::DuckDb,
              "SELECT join_args(#1, #2) FROM (VALUES ('left', 'right')) AS t(y, x)");

  // 2. Exasol
  expectValid("exa-rename", D::Exasol, E::None, "RENAME s2.t3 TO s2.t4");
  expectValid("exa-truncate-audit", D::Exasol, E::None,
              "TRUNCATE AUDIT LOGS KEEP FROM '2019-01-01'");
  expectValid("exa-insert-paren-select", D::Exasol, E::None,
              "INSERT INTO t (SELECT * FROM u)");
  expectValid("exa-varchar-byte", D::Exasol, E::None,
              "CREATE TABLE t (c1 VARCHAR(2000 BYTE))");
  expectValid("exa-unnamed-pk", D::Exasol, E::None,
              "CREATE TABLE s.t (id DECIMAL(18, 0), CONSTRAINT PRIMARY KEY (id))");
  expectValid("exa-ctas-no-data", D::Exasol, E::None,
              "CREATE TABLE s.t2 AS SELECT * FROM t1 WITH NO DATA");

  // 3. Impala
  expectValid("impala-regexp-op", D::Impala, E::None,
              "SELECT c_first_name FROM customer WHERE c_first_name REGEXP '^J.*'");
  expectValid("impala-set-option", D::Impala, E::None, "SET mt_dop = 0");
  expectValid("impala-limit-fn", D::Impala, E::None,
              "SELECT x FROM t1 LIMIT LENGTH('HELLO')");
  expectValid("impala-create-like", D::Impala, E::None,
              "CREATE TABLE new_t LIKE old_t");
  expectValid("impala-alter-change", D::Impala, E::None,
              "ALTER TABLE my_table CHANGE age age INT COMMENT 'Updated'");
  expectValid("impala-alter-add-ine", D::Impala, E::None,
              "ALTER TABLE my_table ADD COLUMN IF NOT EXISTS age INT COMMENT 'Age'");

  // 4. SparkSQL & Hive
  expectValid("spark-create-namespace", D::SparkSql, E::None,
              "CREATE NAMESPACE my_catalog.my_namespace");
  expectValid("spark-isnull-fn", D::SparkSql, E::None,
              "SELECT ISNULL(multi_field_variant:missing_field) FROM t");
  expectValid("spark-inner-cross-alias", D::SparkSql, E::None,
              "SELECT 1 AS offset, 2 AS inner, 3 AS cross");
  expectValid("hive-over-distribute", D::SparkSql, E::Hive,
              "SELECT p_mfgr, RANK() OVER (DISTRIBUTE BY p_mfgr SORT BY p_name) AS r FROM part");
  expectValid("hive-unnest-array", D::SparkSql, E::Hive,
              "SELECT t.a FROM UNNEST(ARRAY[1, 3, 6]) AS t(f)");
  expectValid("hive-match-against", D::SparkSql, E::Hive,
              "SELECT * FROM t_doc WHERE MATCH(title) AGAINST('hive')");

  // 5. ClickHouse
  expectValid("ch-engine-as-select", D::MySQL, E::ClickHouse,
              "CREATE TABLE myRMT (key Int64, ver DateTime) ENGINE = ReplacingMergeTree(ver) ORDER BY key AS SELECT 1, now()");
  expectValid("ch-order-by-as", D::MySQL, E::ClickHouse,
              "SELECT n FROM t ORDER BY number AS n LIMIT 1");
  expectValid("ch-in-bare-set", D::MySQL, E::ClickHouse,
              "SELECT s FROM t WHERE s NOT IN my_set");

  // 6. TimescaleDB
  expectValid("ts-select-into", D::PostgreSQL, E::TimescaleDb,
              "SELECT * INTO detached_all FROM detach_tablespaces('tspace_2dim')");
  expectValid("ts-alter-index", D::PostgreSQL, E::TimescaleDb,
              "ALTER INDEX time_color_idx RENAME TO time_color_idx2");

  // 7. Cloudberry
  expectValid("cb-comment-on", D::PostgreSQL, E::Cloudberry,
              "COMMENT ON OPERATOR ###### (NONE, int4) IS 'bad prefix'");
  expectValid("cb-set-tx", D::PostgreSQL, E::Cloudberry,
              "BEGIN; SET TRANSACTION ISOLATION LEVEL SERIALIZABLE; COMMIT;");
  expectValid("cb-select-into", D::PostgreSQL, E::Cloudberry,
              "SELECT DISTINCT age c1 INTO ctas_tbl FROM distpol_person");
  expectValid("cb-geom-same", D::PostgreSQL, E::Cloudberry,
              "SELECT * FROM point_tbl WHERE NOT f1 ~= '(1, 1)'");

  // 8. RisingWave
  expectValid("rw-at-time-zone", D::PostgreSQL, E::RisingWave,
              "SELECT * FROM t WHERE ts AT TIME ZONE 'utc' >= NOW()");
  expectValid("rw-index-distributed", D::PostgreSQL, E::RisingWave,
              "CREATE INDEX t2_v1_v2 ON t2 (v1, v2) DISTRIBUTED BY (v1)");
  expectValid("rw-array-transform", D::PostgreSQL, E::RisingWave,
              "SELECT array_transform(ARRAY[uid], |id| pg_get_userbyid(id)) FROM t");

  // 9. Teradata
  expectValid("td-merge-into", D::Teradata, E::None,
              "MERGE INTO dw.fact AS f USING vt_day AS s ON f.id = s.id WHEN MATCHED THEN UPDATE SET amt = s.amt");
  expectValid("td-begin-loading", D::Teradata, E::None,
              "BEGIN LOADING stg.orders_load ERRORFILES err1, err2");
  expectValid("td-select-all-tail", D::Teradata, E::None,
              "SELECT * FROM t ALL");
  expectValid("td-from-table-udf", D::Teradata, E::None,
              "SELECT * FROM TABLE(db.my_udf(DATE)) AS t");
  expectValid("td-hex-literal", D::Teradata, E::None, "SELECT X'1D'");

  if (gFailures > 0) {
    std::cerr << "sql_lab_wave78_test: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave78_test: all checks passed\n";
  return 0;
}
