// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace sql = quesail::sql::compiler;

namespace {

void expectSyntaxValid(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                       const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    std::string diags;
    for (const auto &d : res->diagnostics) {
      diags += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
    }
    throw std::runtime_error(label + " syntax invalid:" + diags + "\nSQL: " + query);
  }
}

void expectSyntaxInvalid(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                         const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->syntaxValid) {
    throw std::runtime_error(label + " unexpectedly passed syntax validation\nSQL: " + query);
  }
}

} // namespace

int main() {
  // 1. P0 SIGSEGV regression: Oracle multi-table INSERT WHEN with qualified s.nextval (oracle#187662)
  expectSyntaxValid("oracle multi-insert when nextval", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "INSERT\n"
                    "  WHEN MOD(object_id, 2) = 1 THEN\n"
                    "    INTO t1 (x, y) VALUES (s.nextval, object_id)\n"
                    "  WHEN MOD(object_id, 2) = 0 THEN\n"
                    "    INTO t2 (x, y) VALUES (s.nextval, created)\n"
                    "SELECT object_id, created FROM all_objects");

  // 2. Window IGNORE NULLS / RESPECT NULLS (Snowflake, DuckDB, SparkSQL)
  expectSyntaxValid("snowflake first_value ignore nulls", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT FIRST_VALUE(a) IGNORE NULLS OVER (ORDER BY b) FROM t");
  expectSyntaxValid("snowflake first_value inner ignore nulls", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT FIRST_VALUE(a IGNORE NULLS) OVER (ORDER BY b) FROM t");
  expectSyntaxValid("duckdb last_value respect nulls", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT LAST_VALUE(x ORDER BY x RESPECT NULLS) OVER (ORDER BY x) FROM t");
  expectSyntaxValid("duckdb nth_value ignore nulls", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT NTH_VALUE(x, 2 IGNORE NULLS) OVER (PARTITION BY id) FROM t");
  expectSyntaxValid("spark lead ignore nulls", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT LEAD(v, 0) IGNORE NULLS OVER (ORDER BY id) FROM t");

  // 3. Snowflake & SparkSQL/Hive EXTRACT
  expectSyntaxValid("snowflake extract string comma", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT EXTRACT('month', a) FROM t");
  expectSyntaxValid("snowflake extract yearofweek", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT EXTRACT(YEAROFWEEK FROM d) FROM t");
  expectSyntaxValid("hive extract year from string", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT EXTRACT(YEAR FROM '2023-01-01')");

  // 4. CREATE OR REPLACE TABLE / VIEW / MATERIALIZED VIEW
  expectSyntaxValid("mariadb create or replace table", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "CREATE OR REPLACE TABLE t1 (a INT) ENGINE=MyISAM;");
  expectSyntaxValid("snowflake create or replace table", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "CREATE OR REPLACE TABLE t1 (id NUMBER(38, 0) NOT NULL PRIMARY KEY);");
  expectSyntaxValid("spark create or replace table", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "CREATE OR REPLACE TABLE prod.db.t1 (id BIGINT) USING iceberg;");

  // 5. MATERIALIZED VIEW (ClickHouse, SparkSQL, Hive, SQL Server; Fabric Warehouse still rejects)
  expectSyntaxValid("clickhouse create mv", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE MATERIALIZED VIEW v TO db.t AS SELECT 1");
  expectSyntaxValid("spark create mv", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "CREATE MATERIALIZED VIEW mv COMMENT 'test' AS SELECT id FROM students");
  expectSyntaxValid("hive drop mv", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP MATERIALIZED VIEW mv1;");
  expectSyntaxValid("sqlserver create mv", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE MATERIALIZED VIEW v1 WITH (DISTRIBUTION = HASH(c1)) AS SELECT c1 FROM t");
  expectSyntaxInvalid("fabric warehouse rejects mv", sql::Dialect::SQLServer, sql::SqlExtension::FabricWarehouse,
                      "CREATE MATERIALIZED VIEW v1 AS SELECT c1 FROM t");

  // 6. MySQL & MariaDB extended SHOW forms
  expectSyntaxValid("mysql show triggers where", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SHOW TRIGGERS WHERE age = 18;");
  expectSyntaxValid("mysql show events", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SHOW EVENTS;");
  expectSyntaxValid("mysql show engine innodb status", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SHOW ENGINE INNODB STATUS;");
  expectSyntaxInvalid("mysql show unknown widget remains unsupported", sql::Dialect::MySQL, sql::SqlExtension::None,
                      "SHOW UNKNOWN_WIDGET;");
  expectSyntaxValid("mariadb show wsrep_status", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SHOW WSREP_STATUS;");

  // 7. ANALYZE (MySQL, MariaDB, Oracle, SparkSQL, Hive)
  expectSyntaxValid("mysql analyze histogram", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "ANALYZE TABLE t1 DROP HISTOGRAM ON c1, c2;");
  expectSyntaxValid("mariadb analyze table", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "ANALYZE TABLE t1;");
  expectSyntaxValid("oracle analyze table", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "ANALYZE TABLE tbl VALIDATE STRUCTURE CASCADE;");
  expectSyntaxValid("spark analyze tables", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "ANALYZE TABLES IN school_db COMPUTE STATISTICS NOSCAN;");
  expectSyntaxValid("hive analyze table partition", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ANALYZE TABLE db.t PARTITION (a = '1', b) COMPUTE STATISTICS FOR COLUMNS;");

  // 8. SparkSQL/Hive INSERT OVERWRITE, INSERT PARTITION, DESCRIBE, EXPLAIN, hints, GRANT
  expectSyntaxValid("spark insert overwrite", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "INSERT OVERWRITE TABLE t1 SELECT id FROM t2;");
  expectSyntaxValid("spark insert partition", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "INSERT INTO students PARTITION (student_id = 1) (name) VALUES ('Amy');");
  expectSyntaxValid("spark describe extended", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "DESCRIBE TABLE EXTENDED customer;");
  expectSyntaxValid("hive explain", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "EXPLAIN AUTHORIZATION SELECT * FROM src JOIN srcpart;");
  expectSyntaxValid("spark optimizer hint", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT /*+ REPARTITION(4) */ id FROM t;");
  expectSyntaxValid("hive optimizer hint", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT /*+ MAPJOIN(b) */ a.key FROM a JOIN b ON a.key = b.key;");
  expectSyntaxValid("hive grant", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "GRANT SELECT ON t1 TO USER u1;");

  // 9. DuckDB EXPLAIN / INSERT BY NAME, Snowflake/ClickHouse GRANT, Oracle INSERT PARTITION
  expectSyntaxValid("duckdb explain analyze", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "EXPLAIN ANALYZE SELECT val FROM t1 WHERE id = 5");
  expectSyntaxValid("duckdb insert by name", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "INSERT INTO x BY NAME SELECT 1 AS y");
  expectSyntaxValid("snowflake grant", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "GRANT SELECT ON TABLE stg.orders TO ROLE reporting;");
  expectSyntaxValid("clickhouse grant", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "GRANT SELECT(x, y) ON db.table TO john WITH GRANT OPTION");
  expectSyntaxValid("oracle insert partition", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "INSERT INTO sales PARTITION(p1) (col1) VALUES (1)");

  std::cout << "sql_lab_wave8_test: all checks passed\n";
  return 0;
}
