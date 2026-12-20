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

} // namespace

int main() {
  // 1. ClickHouse: TRUNCATE TABLES/DATABASE/ON CLUSTER, DICTIONARY, VIEW SQL SECURITY, ALTER TABLE PARTITION, WITH MATERIALIZED
  expectSyntaxValid("clickhouse truncate tables from", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "TRUNCATE TABLES FROM IF EXISTS test NOT LIKE 'users_%' ON CLUSTER clstr;");
  expectSyntaxValid("clickhouse drop dictionary", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "DROP DICTIONARY test ON CLUSTER '{cluster}';");
  expectSyntaxValid("clickhouse view sql security", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE VIEW v SQL SECURITY INVOKER AS SELECT 1;");
  expectSyntaxValid("clickhouse alter drop partition", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "ALTER TABLE visits DROP PARTITION ALL;");
  expectSyntaxValid("clickhouse alter on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "ALTER TABLE visits ON CLUSTER test_cluster DROP COLUMN col1;");
  expectSyntaxValid("clickhouse with materialized", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "WITH a AS MATERIALIZED (SELECT 1 AS uid) SELECT uid FROM a;");

  // 2. Hive & SparkSQL: INSERT INTO TABLE, INTERVAL plural, UDF, CONNECTOR, SCHEDULED QUERY, ROLE, ALTER, WITH SCHEMA EVOLUTION
  expectSyntaxValid("hive insert into table", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "INSERT INTO TABLE pageviews VALUES ('a', 'b');");
  expectSyntaxValid("hive interval days to seconds", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT INTERVAL '3 12:30:0' DAYS TO SECONDS;");
  expectSyntaxValid("hive create function", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE FUNCTION test_udf AS 'com.TestUdf' USING JAR 'hdfs:///a.jar';");
  expectSyntaxValid("hive drop connector", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP CONNECTOR IF EXISTS connector1;");
  expectSyntaxValid("hive drop scheduled query", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP SCHEDULED QUERY sq_1;");
  expectSyntaxValid("hive drop role", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "DROP ROLE role_name;");
  expectSyntaxValid("hive alter schema managedlocation", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ALTER SCHEMA db1 SET MANAGEDLOCATION '/hive/db1';");
  expectSyntaxValid("hive alter index rebuild", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ALTER INDEX idx1 ON t1 REBUILD;");
  expectSyntaxValid("hive alter table enable offline", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ALTER TABLE t1 ENABLE OFFLINE;");
  expectSyntaxValid("spark view schema evolution", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "CREATE VIEW v1 WITH SCHEMA EVOLUTION AS SELECT id FROM t1;");

  // 3. SQL Server: OPENROWSET, VECTOR_SEARCH, REGEXP_LIKE, VECTOR/JSON INDEX, ALTER DATABASE, graph AS EDGE, REVOKE EXTERNAL MODEL
  expectSyntaxValid("sqlserver openrowset bulk", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT * FROM OPENROWSET(BULK 'df1', SINGLE_BLOB) AS a (c1);");
  expectSyntaxValid("sqlserver openrowset with schema", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT * FROM OPENROWSET('CosmosDB', 'x', t) WITH (a VARCHAR(20), b BIGINT);");
  expectSyntaxValid("sqlserver vector_search", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT * FROM VECTOR_SEARCH(TABLE = g, COLUMN = e, SIMILAR_TO = @v, METRIC = 'cosine', TOP_N = 10) AS s;");
  expectSyntaxValid("sqlserver regexp_like predicate", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT 1 WHERE REGEXP_LIKE('a', '^a');");
  expectSyntaxValid("sqlserver create vector index", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE VECTOR INDEX IX_V ON dbo.Docs (Vec) WITH (METRIC = 'dot');");
  expectSyntaxValid("sqlserver create json index", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE JSON INDEX IX_J ON dbo.Users (JsonData);");
  expectSyntaxValid("sqlserver alter database set", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "ALTER DATABASE db SET OPTIMIZED_LOCKING = OFF;");
  expectSyntaxValid("sqlserver create edge table", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "CREATE TABLE edge1 (howmuch INT, CONSTRAINT c1 CONNECTION (n1 TO n2)) AS EDGE;");
  expectSyntaxValid("sqlserver revoke external model", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "REVOKE CONTROL ON EXTERNAL MODEL::QuotedModel FROM QuotedUser;");

  // 4. MySQL & MariaDB: RESOURCE GROUP, SPATIAL REFERENCE SYSTEM, ALTER PROC/FUNC/DB, EXPLAIN EXTENDED, CHARACTER SET DEFAULT, CREATE USER
  expectSyntaxValid("mysql drop resource group", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "DROP RESOURCE GROUP g1;");
  expectSyntaxValid("mysql drop srs", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "DROP SPATIAL REFERENCE SYSTEM 4120;");
  expectSyntaxValid("mysql alter procedure", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "ALTER PROCEDURE p1 SQL SECURITY INVOKER;");
  expectSyntaxValid("mysql alter database", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "ALTER DATABASE mydb READ ONLY = 1;");
  expectSyntaxValid("mysql describe extended", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "DESCRIBE EXTENDED SELECT * FROM t1;");
  expectSyntaxValid("mariadb explain extended", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "EXPLAIN EXTENDED SELECT * FROM t1;");
  expectSyntaxValid("mariadb create user", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "CREATE USER safe@'%' IDENTIFIED VIA ed25519;");
  expectSyntaxValid("mariadb charset default", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "CREATE TABLE t1 (a CHAR) CHARACTER SET DEFAULT COLLATE latin1_bin;");
  expectSyntaxValid("mariadb alter convert charset default", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "ALTER TABLE t1 CONVERT TO CHARACTER SET DEFAULT, CHARACTER SET latin1;");

  // 5. openGauss: PROCEDURE/FUNCTION/PACKAGE, DEFINER VIEW, ALTER INDEX/VIEW/TABLE COMMENT
  expectSyntaxValid("opengauss create procedure", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE OR REPLACE PROCEDURE p1(x INT) AS DECLARE i INT := 0; BEGIN NULL; END;");
  expectSyntaxValid("opengauss create definer view", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE DEFINER = u1 SQL SECURITY DEFINER VIEW v1 AS SELECT * FROM t1;");
  expectSyntaxValid("opengauss alter index set", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "ALTER INDEX idx1 SET (col1 = 3);");
  expectSyntaxValid("opengauss alter table comment", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "ALTER TABLE t1 COMMENT 'test';");

  // 6. Snowflake & DuckDB
  expectSyntaxValid("snowflake create function python", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "CREATE OR REPLACE FUNCTION f1() RETURNS INT LANGUAGE PYTHON HANDLER = 'fn' AS 'def fn(): return 1';");
  expectSyntaxValid("snowflake create interactive warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "CREATE INTERACTIVE WAREHOUSE wh TABLES (t1, t2) WAREHOUSE_SIZE = 'SMALL';");
  expectSyntaxValid("snowflake mv comment", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "CREATE MATERIALIZED VIEW mv1 COMMENT = 'x' AS SELECT 1 FROM t1;");
  expectSyntaxValid("snowflake alter unset retention", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "ALTER TABLE foo UNSET DATA_RETENTION_TIME_IN_DAYS, CHANGE_TRACKING;");
  expectSyntaxValid("snowflake interval literal", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT CURRENT_DATE + INTERVAL '1 day';");
  expectSyntaxValid("duckdb alter schema set", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER SCHEMA IF EXISTS s1 SET (foo = 'baz');");
  expectSyntaxValid("duckdb alter table set", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER TABLE IF EXISTS t1 SET (opt = 1);");

  std::cout << "sql_lab_wave9_test: all checks passed\n";
  return 0;
}
