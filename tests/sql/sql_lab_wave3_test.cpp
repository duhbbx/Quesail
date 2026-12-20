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

void expectNoUnknownColumn(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                           const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  for (const auto &d : res->diagnostics) {
    if (d.code == sql::DiagnosticCode::UnknownColumn) {
      throw std::runtime_error(label + " unexpected UnknownColumn: " + d.message + "\nSQL: " + query);
    }
  }
}

} // namespace

int main() {
  // 1. MariaDB := user variable assignment & comma-chained SET NAMES
  expectSyntaxValid("mariadb colon assign", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SELECT HEX(@utf84 := CONVERT(@ujis4 USING utf8));");
  expectSyntaxValid("mariadb set names chained", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SET NAMES utf8, collation_connection = ucs2_general_ci;");
  expectSyntaxValid("mariadb set names @@var", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SET NAMES utf8mb3, @@collation_connection = ucs2_general_ci;");

  // 2. ClickHouse SELECT alias cross-ref, column options, & ORDER BY ALL
  expectNoUnknownColumn("clickhouse alias cross-ref", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                        "SELECT multiIf(1 == 1, 'a', 'b') AS a, isConstant(a) FROM multi_if_check;");
  expectSyntaxValid("clickhouse materialized column", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE array_pk (key Array(UInt8), s String, n UInt64, d Date MATERIALIZED '2000-01-01') ENGINE = MergeTree(d, (key, s, n), 1);");
  expectSyntaxValid("clickhouse alias codec ttl", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE ch_opts (a Int32, b Int32 ALIAS a + 1, c String CODEC(ZSTD(1)) COMMENT 'desc');");
  expectSyntaxValid("clickhouse order by all", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT a, b FROM t ORDER BY ALL DESC;");

  // 3. SQL Server extended DDL objects
  expectSyntaxValid("sqlserver xml schema collection", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE XML SCHEMA COLLECTION MyCollection AS @MySchemaCollection;");
  expectSyntaxValid("sqlserver synonym", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE SYNONYM dbo.MySyn FOR dbo.TargetTable;");
  expectSyntaxValid("sqlserver login", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE LOGIN app_login WITH PASSWORD = 'x';");

  // 4. PG & openGauss extended DDL, <&> operator, & openGauss EXECUTE
  expectSyntaxValid("pg alter tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "ALTER TABLESPACE fast_ts RENAME TO faster_ts;");
  expectSyntaxValid("pg create aggregate", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "CREATE AGGREGATE my_agg (int) (SFUNC = int4pl, STYPE = int);");
  expectSyntaxValid("opengauss drop synonym", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "DROP SYNONYM IF EXISTS s1;");
  expectSyntaxValid("opengauss bm25 operator", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SELECT id FROM docs ORDER BY content <&> 'durian' DESC LIMIT 3;");
  expectSyntaxValid("opengauss execute", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "EXECUTE bm25_partition_topk_limit(3, 5);");

  // 5. Snowflake DESCRIBE & bare FROM VALUES
  expectSyntaxValid("snowflake describe git repo", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "DESCRIBE GIT REPOSITORY my_repo;");
  expectSyntaxValid("snowflake desc table", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "DESC TABLE my_tbl;");
  expectSyntaxValid("snowflake bare from values", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT $1, $2 FROM VALUES ('a', 'b') AS a;");
  expectSyntaxValid("snowflake bare from values no alias", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT $1, $2 FROM VALUES ('a', 'b');");

  // 6. Hive & SparkSQL ALTER TABLE, CREATE REMOTE SCHEMA, & EXECUTE IMMEDIATE
  expectSyntaxValid("hive alter table execute rollback", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ALTER TABLE ice_t EXECUTE ROLLBACK(1111);");
  expectSyntaxValid("hive create remote schema", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE REMOTE SCHEMA lusiadas COMMENT 'Remote test schema' LOCATION '/lusiadas.db/external' WITH DBPROPERTIES ('creator'='Claire');");
  expectSyntaxValid("spark execute immediate", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "EXECUTE IMMEDIATE 'SELECT :x?' USING 1 AS x;");

  // 7. DuckDB MAP {...}, {...}, ATTACH, ALTER DATABASE, CREATE EXTERNAL RESOURCE
  expectSyntaxValid("duckdb map literal", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT MAP {'uri': ':memory:', 'type': 'duckdb'} AS result;");
  expectSyntaxValid("duckdb struct literal", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT {'a': 1, 'b': 2} AS s;");
  expectSyntaxValid("duckdb alter database", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER DATABASE db1 SET ALIAS TO db2;");
  expectSyntaxValid("duckdb create external resource", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CREATE EXTERNAL RESOURCE r1 TYPE 'duckdb';");
  expectSyntaxValid("duckdb attach", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ATTACH 'file.db' AS mydb;");

  std::cout << "sql_lab_wave3_test: all checks passed\n";
  return 0;
}
