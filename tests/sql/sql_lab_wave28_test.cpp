// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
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

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
  }
}

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) {
    fail(name, "expected rejection, but query succeeded");
  }
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "expected " + std::string(sql::statementKindName(expected)) +
                   ", got " + std::string(sql::statementKindName(root.kind)));
  }
}

} // namespace

int main() {
  // 1. MySQL & MariaDB: key prefix lengths, index options, scalar (VALUES ...)
  checkSyntax("mysql pk using btree key_block_size comment", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a INT, PRIMARY KEY (a) USING BTREE KEY_BLOCK_SIZE = 8 COMMENT 'c')");
  checkSyntax("mysql alter add pk prefix", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t ADD PRIMARY KEY (c(20))");
  checkSyntax("mysql unique key options", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE foo (a BIGINT, UNIQUE KEY b (a) USING BTREE COMMENT 'c' VISIBLE, UNIQUE KEY d (a) KEY_BLOCK_SIZE=8)");
  checkSyntax("mysql index engine_attribute with parser", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE foo (a BIGINT, INDEX b USING HASH (c) COMMENT 'd' VISIBLE ENGINE_ATTRIBUTE = 'e' WITH PARSER foo)");
  checkSyntax("mariadb scalar values", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT (VALUES (200)) AS r FROM t2;");
  checkSyntax("mariadb values order limit", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT (VALUES (200), (300) ORDER BY 1 DESC LIMIT 1) AS r FROM t2;");

  // 2. ClickHouse: unparenthesized UNION branch clauses, OR REPLACE TABLE, SETTINGS, PROJECTION INDEX, MODIFY COLUMN IF EXISTS
  checkSyntax("clickhouse union branch order by", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT a FROM t ORDER BY a UNION ALL SELECT b FROM u");
  checkSyntax("clickhouse union branch settings", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT a FROM t SETTINGS max_threads = 1 UNION ALL SELECT b FROM u");
  checkSyntax("clickhouse create or replace table", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE OR REPLACE TABLE base.t1 (n UInt64, s String) ENGINE = MergeTree ORDER BY n");
  checkRootKind("clickhouse alter add col settings", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE example ADD COLUMN a UInt8, ADD COLUMN b UInt8 SETTINGS max_execution_time = 10",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse update settings", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "UPDATE t SET a = a + 1 WHERE c IS NOT NULL SETTINGS update_parallel_mode = 'auto'",
                sql::StatementKind::DialectDml);
  checkRootKind("clickhouse delete settings", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "DELETE FROM t WHERE a < 0 SETTINGS lightweight_deletes_sync = 0",
                sql::StatementKind::DialectDml);
  checkSyntax("clickhouse projection index type", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE TABLE example_10 ( id UInt64, PROJECTION region_proj INDEX region TYPE basic ) ENGINE = MergeTree ORDER BY id");
  checkRootKind("clickhouse alter modify column if exists", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE t MODIFY COLUMN IF EXISTS c Int64",
                sql::StatementKind::DialectAdminDdl);

  // 3. DuckDB: parenthesized PIVOT/UNPIVOT, JOIN BY, :name/? params, 3-part slices, USING ICEBERG, nested VALUES
  checkSyntax("duckdb from unpivot", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM (UNPIVOT monthly_sales ON COLUMNS(* EXCLUDE (empid, dept)) INTO NAME month VALUE sales) AS unpivot_alias");
  checkSyntax("duckdb from pivot", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM (PIVOT Cities ON Year USING SUM(Population) GROUP BY Country) AS pivot_alias");
  checkSyntax("duckdb join by type", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM a JOIN BY (TYPE inner) b ON a.id = b.id");
  checkSyntax("duckdb nested values intersect", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT 1 FROM (SELECT 1) AS t(c) WHERE ((VALUES (1), (c) LIMIT 1 OFFSET 1) INTERSECT (SELECT 1))");
  checkSyntax("duckdb named param and subscript", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT COALESCE(:n, 0), arr[:n] FROM t");
  checkSyntax("duckdb slice step negative", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT ([1,2,3,4,5])[2:-:1]");
  checkRootKind("duckdb create table using iceberg", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "CREATE TABLE IF NOT EXISTS t (cola INT COMMENT 'cola', colb STRING) USING ICEBERG PARTITIONED BY (colb)",
                sql::StatementKind::DialectAdminDdl);

  // 4. SQL Server: inline INDEX with INCLUDE, CHANGETABLE
  checkSyntax("sqlserver inline index include", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE mytable (id BIGINT IDENTITY (1, 1) PRIMARY KEY, col1 NVARCHAR (256) NOT NULL INDEX ix_c NONCLUSTERED (col1) INCLUDE (id))");
  checkSyntax("sqlserver changetable", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM CHANGETABLE(VERSION z..t1, (c1, c2), ('a', 'b')) AS a(z1, z2)");

  // 5. Snowflake: TOP as column/call, ASOF LIMIT/OFFSET alias, COMMENT, NOT NULL on ARRAY/MAP, OBJECT ADD FIELDS, UNNEST/LATERAL, IDENTIFIER DDL
  checkSyntax("snowflake top colon field", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT top:field FROM t");
  checkSyntax("snowflake top call", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT TOP(x) FROM t");
  checkSyntax("snowflake top column", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT top FROM t");
  checkSyntax("snowflake top integer preserved", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT TOP 3 event_id FROM warehouse.public.events ORDER BY event_id;");
  checkSyntax("snowflake asof limit match_condition", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM x ASOF JOIN y LIMIT MATCH_CONDITION (x.a > y.a)");
  checkSyntax("snowflake column comment dollar string", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE foo (ID INT COMMENT $$some comment$$)");
  checkSyntax("snowflake map not null", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT payload::MAP(VARCHAR, NUMBER NOT NULL) FROM t");
  checkSyntax("snowflake array not null", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT payload::ARRAY(NUMBER NOT NULL) FROM t");
  checkSyntax("snowflake object add fields", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT CAST(obj AS OBJECT(x CHAR, y VARCHAR) ADD FIELDS)");
  checkSyntax("snowflake unnest with ordinality", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t, UNNEST(x) WITH ORDINALITY");
  checkSyntax("snowflake lateral split_to_table", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT value FROM t, LATERAL SPLIT_TO_TABLE(t.a, '.')");
  checkRootKind("snowflake create database identifier", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "CREATE DATABASE IDENTIFIER('tbl')",
                sql::StatementKind::DialectAdminDdl);

  // 6. OpenGauss, Oracle, SparkSQL, Hive
  checkSyntax("opengauss array comma slice update", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "update arrtest1 set i[0,5] = array[0,1,2,null,4,5]");
  checkSyntax("opengauss insert subscript col", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "insert into arrays_t1 (f1[5].q1) values(42)");
  checkSyntax("opengauss enable row level security", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE test_at_change_depend ENABLE ROW LEVEL SECURITY");
  checkSyntax("oracle unpivot qualified cols", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM t UNPIVOT(revenue FOR month IN (t.jan, t.feb)) u");
  checkSyntax("oracle insert qualified target cols", sql::Dialect::Oracle, sql::SqlExtension::None,
              "INSERT INTO foo_t t (t.id, t.val) SELECT 1, 2 FROM dual");
  checkSyntax("oracle top as identifier", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT top, x FROM t");
  checkSyntax("sparksql insert optional column", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "INSERT INTO target (id, missing?) VALUES (1, NULL)");
  checkSyntax("sparksql dot identifier call", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT addr.IDENTIFIER('sta' || 'te')? FROM people");
  checkSyntax("sparksql cast collate", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT listagg(DISTINCT CAST(col AS STRING COLLATE UTF8_LCASE)) WITHIN GROUP (ORDER BY col) FROM VALUES ('ABC') AS t(col)");
  checkSyntax("hive transform using", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT TRANSFORM(user_id) USING 'cat' AS (transformed_user_id INT) FROM t_user");

  // Negative guards
  checkRejected("snowflake top with limit still rejected", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "SELECT TOP 3 9 AS n LIMIT 5;");
  checkRejected("snowflake top string literal still rejected", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "SELECT TOP 'bad' FROM t");
  checkRejected("mysql duplicate index comment still rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLE t (a INT, INDEX ix (a) COMMENT 'a' COMMENT 'b')");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 28 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 28 tests passed.\n";
  return EXIT_SUCCESS;
}
