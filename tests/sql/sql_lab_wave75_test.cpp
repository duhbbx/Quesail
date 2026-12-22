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

void expectSyntaxValid(std::string_view name,
                       sql::Dialect dialect,
                       sql::SqlExtension ext,
                       std::string_view text) {
  sql::LanguageOptions opts;
  opts.extension = ext;
  const auto res = sql::compile(dialect, std::string(text), opts);
  if (!res->syntaxValid) {
    fail(name, "expected syntax valid SQL, got" + formatDiags(res->diagnostics));
  }
}

} // namespace

int main() {
  using D = sql::Dialect;
  using E = sql::SqlExtension;

  // 1. Cloudberry & Greenplum
  expectValid("cb-create-domain", D::PostgreSQL, E::Cloudberry,
              "create domain domainbpchar as bpchar");
  expectValid("cb-alter-type-enc", D::PostgreSQL, E::Cloudberry,
              "alter type text set default encoding (compresstype=zlib, compresslevel=5)");
  expectValid("cb-alter-part-default", D::PostgreSQL, E::Cloudberry,
              "ALTER TABLE subt_alter_part_tab_ao1 DROP DEFAULT PARTITION");
  expectValid("cb-complex-literal", D::PostgreSQL, E::Cloudberry,
              "SELECT COMPLEX '5+3i' ^ 4.5::FLOAT8 AS tr");
  expectValid("cb-drop-operator", D::PostgreSQL, E::Cloudberry,
              "DROP OPERATOR CLASS my_opclass USING btree");
  expectValid("gp-ext-web-temp", D::PostgreSQL, E::Greenplum,
              "CREATE WRITABLE EXTERNAL WEB TEMP TABLE ext_w (id int) EXECUTE '/bin/cat' ON ALL FORMAT 'TEXT' (DELIMITER '|')");

  // 2. DuckDB
  expectValid("duck-show-from", D::PostgreSQL, E::DuckDb, "SHOW FROM tbl");
  expectValid("duck-show-tbl", D::PostgreSQL, E::DuckDb, "SHOW my_table");
  expectValid("duck-drop-fn-table", D::PostgreSQL, E::DuckDb, "DROP FUNCTION TABLE mt");
  expectValid("duck-varchar-collation", D::PostgreSQL, E::DuckDb,
              "SELECT 'a'::VARCHAR('nocase')");
  expectValid("duck-five-part-table", D::PostgreSQL, E::DuckDb,
              "CREATE TABLE lake.\"a.b\".\"c,d\".\"e\"\"f\".quoted_table(i INTEGER)");
  expectValid("duck-tablesample-pct", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM addresses TABLESAMPLE bernoulli(10%)");
  expectValid("duck-values-trailing-comma", D::PostgreSQL, E::DuckDb,
              "SELECT * FROM (VALUES ('Amsterdam', 1), ('London', 2), ) cities(name, id)");

  // 3. TimescaleDB
  expectValid("ts-drop-operator", D::PostgreSQL, E::TimescaleDb,
              "DROP OPERATOR #+# (timestamptz, interval)");
  expectValid("ts-create-tablespace", D::PostgreSQL, E::TimescaleDb,
              "CREATE TABLESPACE ts1 LOCATION '/tmp/ts1'");
  expectValid("ts-alter-reloptions", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE reloptions_test2 SET (fillfactor=80, parallel_workers=8)");
  expectValid("ts-attach-partition", D::PostgreSQL, E::TimescaleDb,
              "ALTER TABLE parent ATTACH PARTITION child FOR VALUES FROM (1) TO (10)");

  // 4. RisingWave
  expectValid("rw-explain", D::PostgreSQL, E::RisingWave,
              "EXPLAIN SELECT * FROM t1 EXCEPT SELECT * FROM t3");
  expectValid("rw-desc-fragments", D::PostgreSQL, E::RisingWave,
              "DESCRIBE FRAGMENTS pg_catalog.rw_system_tables");
  expectValid("rw-create-map", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE t (map_col MAP<VARCHAR, INT>)");
  expectValid("rw-proctime", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE ttl_pt (v int, proc_time timestamptz as proctime()) APPEND ONLY");
  expectValid("rw-on-conflict-update", D::PostgreSQL, E::RisingWave,
              "CREATE TABLE t6 (id int, v1 int, primary key(id)) ON CONFLICT DO UPDATE IF NOT NULL WITH VERSION COLUMN v1");
  expectValid("rw-temporal-join-mv", D::PostgreSQL, E::RisingWave,
              "CREATE MATERIALIZED VIEW v AS SELECT id1 FROM stream LEFT JOIN version FOR SYSTEM_TIME AS OF PROCTIME() ON b1 = b2");

  // 5. ClickHouse
  expectValid("ch-ignore-fn", D::MySQL, E::ClickHouse,
              "SELECT ignore(finalizeAggregation(Users)) FROM t");
  expectSyntaxValid("ch-tofloat-like", D::MySQL, E::ClickHouse,
                    "SELECT toFloat(like)");
  expectValid("ch-create-as-tf", D::MySQL, E::ClickHouse,
              "CREATE TABLE IF NOT EXISTS db.table_name AS table_function()");
  expectValid("ch-insert-adj-values", D::MySQL, E::ClickHouse,
              "INSERT INTO storage(UserID) VALUES (1)(2)(3)");
  expectValid("ch-from-param", D::MySQL, E::ClickHouse,
              "SELECT * FROM {table: Identifier}");
  expectValid("ch-from-explain", D::MySQL, E::ClickHouse,
              "SELECT trimBoth(explain) FROM (EXPLAIN actions=1 SELECT 1)");
  expectValid("ch-with-totals-order", D::MySQL, E::ClickHouse,
              "SELECT number AS k FROM numbers(2) GROUP BY number WITH TOTALS ORDER BY number");

  // 6. Impala
  expectValid("impala-drop-role", D::Impala, E::None, "DROP ROLE 'impala'");
  expectValid("impala-drop-agg-fn", D::Impala, E::None,
              "DROP AGGREGATE FUNCTION my_database.my_function(integer)");
  expectValid("impala-comment-on", D::Impala, E::None,
              "COMMENT ON COLUMN my_table.age IS 'This is my table.'");
  expectValid("impala-alter-tblprops", D::Impala, E::None,
              "ALTER TABLE p SET TBLPROPERTIES ('numRows'='100')");
  expectValid("impala-alter-col-set", D::Impala, E::None,
              "ALTER TABLE kt ALTER COLUMN t SET COMPRESSION zlib");
  expectValid("impala-create-kudu", D::Impala, E::None,
              "CREATE TABLE t (id BIGINT PRIMARY KEY, name STRING) PARTITION BY HASH PARTITIONS 16 STORED AS KUDU");
  expectValid("impala-insert-values-as", D::Impala, E::None,
              "INSERT INTO people VALUES ('John Doe' AS name, 31)");
  expectValid("impala-insert-into-table", D::Impala, E::None,
              "INSERT INTO TABLE db.foo SELECT col1 FROM db.foo2");

  // 7. SparkSQL & Hive
  expectValid("spark-declare-bare", D::SparkSql, E::None, "DECLARE some_var STRING");
  expectValid("spark-declare-or-replace", D::SparkSql, E::None, "DECLARE OR REPLACE five = 55");
  expectValid("spark-posexplode-bare-as", D::SparkSql, E::None,
              "SELECT * FROM POSEXPLODE(ARRAY('a')) AS (a, b)");
  expectValid("spark-unnest-ord", D::SparkSql, E::None,
              "SELECT * FROM UNNEST(ARRAY(1, 2)) WITH ORDINALITY AS t(x, ord)");
  expectValid("spark-rlike-fn", D::SparkSql, E::None,
              "SELECT RLIKE('John Doe', 'John.*')");
  expectValid("spark-ilike-fn", D::SparkSql, E::None,
              "SELECT TRUE = ILIKE('a', 'A', '!')");
  expectValid("spark-timestampdiff", D::SparkSql, E::None,
              "SELECT timestampdiff(MICROSECOND, TIMESTAMP_NTZ '2020-01-01 00:00:00', TIMESTAMP_NTZ '2020-01-01 00:00:01')");
  expectValid("spark-timestampadd", D::SparkSql, E::None,
              "SELECT timestampadd(NANOSECOND, -300, TIMESTAMP_NTZ '2020-01-01 00:00:00')");
  expectSyntaxValid("hive-with-from", D::SparkSql, E::Hive,
                    "WITH q1 AS (SELECT key FROM src) FROM q1 INSERT OVERWRITE TABLE s1 SELECT *");
  expectSyntaxValid("hive-count-distinct-multi", D::SparkSql, E::Hive,
                    "SELECT col1, COUNT(DISTINCT col2, col3) AS c1 FROM t GROUP BY col1");
  expectValid("hive-empty-array", D::SparkSql, E::Hive,
              "SELECT ARRAY[] AS arr FROM t");
  expectValid("hive-row-constructor", D::SparkSql, E::Hive,
              "SELECT ROW(col1, col2) FROM t");
  expectValid("hive-type-col", D::SparkSql, E::Hive,
              "CREATE TABLE scd_types (type INT, invalid_key INT)");

  // 8. Exasol
  expectValid("exa-drop-force-schema", D::Exasol, E::None, "DROP FORCE SCHEMA my_schema");
  expectValid("exa-drop-consumer-group", D::Exasol, E::None, "DROP CONSUMER GROUP \"ADMIN\"");
  expectValid("exa-comment-on", D::Exasol, E::None,
              "COMMENT ON CONSUMER GROUP admin_group IS 'VERY important!!!'");

  // 9. Teradata
  expectValid("td-replace-view", D::Teradata, E::None,
              "REPLACE VIEW a AS (SELECT b FROM c)");
  expectValid("td-range-n", D::Teradata, E::None,
              "CREATE TABLE a (b INT) PARTITION BY RANGE_N(b BETWEEN 0, 1 AND 2 EACH 1)");
  expectValid("td-insert-into-values-list", D::Teradata, E::None,
              "INSERT INTO db.t (2, NULL, 'null')");
  expectValid("td-delete-all", D::Teradata, E::None,
              "DELETE t AS d ALL");
  expectValid("td-delete-from-all", D::Teradata, E::None,
              "DELETE FROM t AS \"ALL\" ALL");
  expectValid("td-begin-end-period", D::Teradata, E::None,
              "SELECT COALESCE(BEGIN(p), END(p)) FROM t");

  if (gFailures > 0) {
    std::cerr << "sql_lab_wave75_test: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave75_test: all checks passed\n";
  return 0;
}
