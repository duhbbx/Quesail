// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <cstdlib>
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

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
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
  // 1. Oracle recursive CTE SEARCH/CYCLE, SAMPLE BLOCK two-arg, MODEL clause
  checkOk("oracle cte search depth first", sql::Dialect::Oracle, sql::SqlExtension::None,
          "WITH emp_count (eid, emp_last, mgr_id) AS ("
          "SELECT employee_id, last_name, manager_id FROM employees) "
          "SEARCH DEPTH FIRST BY emp_last ASC NULLS LAST SET order1 "
          "SELECT eid, order1 FROM emp_count");
  checkOk("oracle cte cycle without using", sql::Dialect::Oracle, sql::SqlExtension::None,
          "WITH o (obj, link) AS ("
          "SELECT 'a', 'b' FROM dual UNION ALL SELECT 'b', 'a' FROM dual) "
          "CYCLE obj SET is_cycle TO 'Y' DEFAULT 'N' "
          "SELECT obj, link, is_cycle FROM o");
  checkOk("oracle sample block two args", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT 1 AS c1 FROM sys.obj$ SAMPLE BLOCK (14.285714, 1) SEED (1) o");
  checkOk("oracle model clause", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT country, prod, year, s FROM sales_view_ref "
          "MODEL PARTITION BY (country) DIMENSION BY (prod, year) "
          "MEASURES (sale s) IGNORE NAV UNIQUE DIMENSION "
          "RULES UPSERT SEQUENTIAL ORDER (s[prod = 'mouse pad'] = 1, s['standard mouse'] = 2) "
          "ORDER BY country");
  checkOk("oracle alias m still works", sql::Dialect::Oracle, sql::SqlExtension::None,
          "SELECT m.a FROM t m WHERE m.a = 1");

  // 2. ClickHouse NATURAL FULL [OUTER] JOIN, PASTE JOIN, JSON typed subcolumns
  checkOk("clickhouse natural full join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT * FROM a NATURAL FULL JOIN b");
  checkOk("clickhouse natural full outer join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT * FROM a NATURAL FULL OUTER JOIN b");
  checkOk("clickhouse paste join", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT * FROM foo AS a PASTE JOIN bla AS b PASTE JOIN baz AS c");
  checkOk("clickhouse json typed subcolumn", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT json.a.:Int64 FROM t");
  checkOk("clickhouse json array typed subcolumn", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT json.a.b.:\"Array(Array(JSON))\".c FROM t");
  checkOk("clickhouse json chained typed subcolumn", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT json.a.:JSON.b.:Int64 FROM t");
  checkOk("clickhouse json subobject path", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
          "SELECT col.^nested FROM t");

  // 3. Snowflake @~ user stage
  checkOk("snowflake user stage root", sql::Dialect::Snowflake, sql::SqlExtension::None,
          "SELECT * FROM @~");
  checkOk("snowflake user stage path", sql::Dialect::Snowflake, sql::SqlExtension::None,
          "SELECT * FROM @~/some/path/to/file.csv");

  // 4. DuckDB UNION [ALL|DISTINCT] BY NAME and positional ? parameter
  checkOk("duckdb union all by name", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT 1 AS x UNION ALL BY NAME SELECT 2 AS x");
  checkOk("duckdb union by name", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT * FROM capitals UNION BY NAME SELECT * FROM weather");
  checkOk("duckdb union distinct by name", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT * FROM capitals UNION DISTINCT BY NAME SELECT * FROM weather");
  checkOk("duckdb positional params", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT $1, ?");
  checkOk("duckdb subscript params", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
          "SELECT arr[?], arr[:?] FROM t");

  // 5. MySQL ALTER TABLESPACE ADD/DROP DATAFILE & ODBC { OJ ... }
  checkOk("mysql alter tablespace drop datafile", sql::Dialect::MySQL, sql::SqlExtension::None,
          "ALTER TABLESPACE ts DROP DATAFILE 'f.ibd' INITIAL_SIZE 1G WAIT ENGINE = 'InnoDB'");
  checkOk("mysql alter tablespace add datafile", sql::Dialect::MySQL, sql::SqlExtension::None,
          "ALTER TABLESPACE ts ADD DATAFILE 'f.ibd'");
  checkRejected("mysql empty alter tablespace rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLESPACE ts");
  checkOk("mysql odbc oj join", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT left_tbl.* FROM { OJ left_tbl LEFT OUTER JOIN right_tbl ON left_tbl.id = right_tbl.id } "
          "WHERE right_tbl.id IS NULL");

  // 6. MariaDB ALTER ONLINE/OFFLINE IGNORE TABLE & Dynamic Columns functions
  checkOk("mariadb alter online table", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "ALTER ONLINE TABLE t1 ADD CONSTRAINT CHECK (b > 0)");
  checkOk("mariadb alter offline ignore table", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "ALTER OFFLINE IGNORE TABLE t1 ADD COLUMN c INT");
  checkOk("mariadb dynamic columns", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE TABLE t1 (dynamic_cols BLOB, i INT, "
          "color CHAR(32) AS (COLUMN_GET(dynamic_cols, 1 AS CHAR)) PERSISTENT, "
          "cl CHAR(32) AS (COLUMN_GET(COLUMN_ADD(COLUMN_CREATE(1, 'blue' AS CHAR), 2, 'ttt'), i AS CHAR)) PERSISTENT)");

  // 7. SQL Server statistics options & distributed/time-travel query hints
  checkOk("sqlserver update statistics options", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "UPDATE STATISTICS t1 (c1, c2) WITH PAGECOUNT = 2, ROWCOUNT = 100, STATS_STREAM = 0x100");
  checkOk("sqlserver create statistics options", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "CREATE STATISTICS [stat] ON t1 (c1) WITH STATS_STREAM = 0x100, INCREMENTAL = ON, AUTO_DROP = OFF");
  checkOk("sqlserver distributed and timestamp hints", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT * FROM t1 OPTION (FORCE DISTRIBUTED PLAN, FOR TIMESTAMP AS OF '2024-03-13T19:39:35.28')");
  checkOk("sqlserver single node hint", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT * FROM t1 OPTION (FORCE SINGLE NODE PLAN)");
  checkOk("sqlserver group union join hints", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "SELECT * FROM t1 OPTION (HASH GROUP, CONCAT UNION, LOOP JOIN, FAST 10, FORCE ORDER, MAXDOP 2)");

  // 8. SparkSQL ALTER TABLE DROP COLUMNS
  checkOk("sparksql drop columns paren", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "ALTER TABLE prod.db.sample DROP COLUMNS (data, category)");
  checkOk("sparksql drop columns if exists nested", sql::Dialect::SparkSql, sql::SqlExtension::None,
          "ALTER TABLE prod.db.sample DROP COLUMNS IF EXISTS (a.b, c)");

  // 9. MySQL unquoted OPERATOR column name
  checkOk("mysql unquoted operator column", sql::Dialect::MySQL, sql::SqlExtension::None,
          "CREATE TABLE IF NOT EXISTS log_track ("
          "track_id BIGINT AUTO_INCREMENT PRIMARY KEY, "
          "waybill_id BIGINT NOT NULL, "
          "wh_id INT, "
          "track_time DATETIME DEFAULT CURRENT_TIMESTAMP, "
          "location VARCHAR(500), "
          "status VARCHAR(50), "
          "operator VARCHAR(100), "
          "remark VARCHAR(500), "
          "KEY idx_log_track_waybill (waybill_id, track_time)) ENGINE=InnoDB");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 36 check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "Wave 36 checks passed\n";
  return EXIT_SUCCESS;
}
