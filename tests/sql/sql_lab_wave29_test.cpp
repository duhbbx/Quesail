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
  // 1. DuckDB: == operator, CREATE TRIGGER, AT (VERSION => ...), overloaded macros
  checkSyntax("duckdb double equals", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT sum(j) FILTER (WHERE j == 5) FROM tbl");
  checkRootKind("duckdb create trigger", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "CREATE TRIGGER tr AFTER INSERT ON t FOR EACH STATEMENT INSERT INTO audit SELECT 1",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("duckdb table at version", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT * FROM my_ducklake.demo AT (VERSION => 2)");
  checkSyntax("duckdb overloaded macro", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "CREATE MACRO tbl (a) AS TABLE (SELECT a AS x), (a, b) AS TABLE (SELECT a AS x, b AS y)");

  // 2. MySQL & MariaDB: AUTO_INCREMENT/INSERT_METHOD, SIGNED, SRID, CREATE OR REPLACE, CYCLE, empty ALTER TABLE
  checkSyntax("mysql create table auto_increment insert_method", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE foo (bar INT NOT NULL AUTO_INCREMENT, PRIMARY KEY (bar)) ENGINE = InnoDB AUTO_INCREMENT = 123 INSERT_METHOD = FIRST");
  checkSyntax("mysql signed modifier", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a BIGINT SIGNED, b DECIMAL(5, 2) SIGNED)");
  checkSyntax("mysql geometry srid", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (a geometry SRID 4326)");
  checkSyntax("mysql insert qualified col", sql::Dialect::MySQL, sql::SqlExtension::None,
              "INSERT INTO tbl (tbl.a) SELECT 1 FROM another_table");
  checkRootKind("mariadb create or replace database", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE OR REPLACE DATABASE db1",
                sql::StatementKind::Create);
  checkRootKind("mariadb create or replace index", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE OR REPLACE INDEX i1 ON t1(a, b)",
                sql::StatementKind::Create);
  checkSyntax("mariadb cte cycle restrict", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "WITH RECURSIVE cte AS (SELECT a, b FROM t1 UNION ALL SELECT a, b FROM cte WHERE a IS NOT NULL) CYCLE b RESTRICT SELECT * FROM cte");
  checkRootKind("mariadb empty alter table", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "ALTER TABLE t1;",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("mariadb create table system versioning", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE TABLE t1 (f1 INT, f5 INT WITHOUT SYSTEM VERSIONING) WITH SYSTEM VERSIONING",
                sql::StatementKind::DialectAdminDdl);

  // 3. ClickHouse: TRUNCATE TABLE IF EXISTS, ALTER COMMENT COLUMN, typeless DEFAULT, tuple AS, multi-param lambda
  checkRootKind("clickhouse truncate table if exists", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "TRUNCATE TABLE IF EXISTS default.users",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("clickhouse alter comment column", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE visits COMMENT COLUMN browser 'Browser used'",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse typeless default column", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "CREATE TABLE defaults (a UInt8, b DEFAULT 0, c DEFAULT identity(b)) ENGINE = Memory");
  checkSyntax("clickhouse tuple alias cast", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT CAST(tuple(1 AS \"a\", 2 AS \"b\", 3.0 AS \"c\").2 AS Nullable(String))");
  checkSyntax("clickhouse unparenthesized multi param lambda", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT arrayFirst(x, y -> x != y, [1, 1, 2, 2], [1, 2, 2, 3])");

  // 4. SparkSQL & Hive: JSON_ARRAY/OBJECT, dotted DROP/RENAME, CREATE VIEW IF NOT EXISTS, CAST FORMAT, default., ->>
  checkSyntax("sparksql json_array format json", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT json_array(NULL FORMAT JSON NULL ON NULL)");
  checkSyntax("sparksql default qualifier", sql::Dialect::SparkSql, sql::SqlExtension::None,
              "SELECT default.missing? FROM qualified_t");
  checkRootKind("sparksql alter drop dotted col", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "ALTER TABLE prod.db.sample DROP COLUMN point.z",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("sparksql alter rename qualified", sql::Dialect::SparkSql, sql::SqlExtension::None,
                "ALTER TABLE prod.db.sample RENAME TO prod.db.new_name",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("hive create view if not exists", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "CREATE VIEW IF NOT EXISTS sales_summary AS SELECT order_id, total FROM sales");
  checkSyntax("hive cast format", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT CAST('2015-05-15' AS DATE FORMAT 'yyyy-mm-dd')");
  checkSyntax("hive json arrow operator", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
              "SELECT data ->> '$.name' FROM t_json");

  // 5. SQL Server: OPENJSON WITH COLLATE, COMMIT TRAN WITH DELAYED_DURABILITY
  checkSyntax("sqlserver openjson with collate", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM OPENJSON(col1 + col2, N'$') WITH (a int, c nvarchar(max) collate Latin1_General_Bin2 N'$.b.c')");
  checkSyntax("sqlserver commit tran delayed_durability", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "COMMIT TRAN myTransaction WITH (DELAYED_DURABILITY = ON)");

  // 6. Snowflake: MERGE, ALTER IF EXISTS, derived col aliases, LIKE ALL ESCAPE, $1.elem, IDENTIFIER().*
  checkRootKind("snowflake merge", sql::Dialect::Snowflake, sql::SqlExtension::None,
                "MERGE INTO dw.dim_customer t USING (SELECT id FROM stg) s ON t.id = s.id WHEN MATCHED THEN UPDATE SET t.id = s.id",
                sql::StatementKind::Merge);
  checkSyntax("snowflake alter table if exists", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "ALTER TABLE IF EXISTS foo SET TAG a = 'a'");
  checkSyntax("snowflake derived col aliases", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT \"c0\", \"c1\" FROM (VALUES (1, 2), (3, 4)) AS \"t0\"(\"c0\", \"c1\")");
  checkSyntax("snowflake like all escape", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT 'he%lo' LIKE ALL ('he#%lo', 'he#%lo2') ESCAPE '#'");
  checkSyntax("snowflake param dot field", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT $1.elem");
  checkSyntax("snowflake identifier dot star", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT identifier('alias1').* FROM tbl AS alias1");

  // 7. OpenGauss & Oracle
  checkSyntax("opengauss insert multi slice col", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "INSERT INTO arrtest (a, b[1,2][1,2]) VALUES ('{}', '{{1,2},{3,4}}')");
  checkSyntax("opengauss unary @@ and ~=", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT @@(b1.f1) FROM BOX_TBL b1 WHERE b1.f1 ~= b1.f1");
  checkRootKind("opengauss prepare transaction", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "PREPARE TRANSACTION 'test_id'",
                sql::StatementKind::DialectSession);
  checkRootKind("opengauss create view with options", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "CREATE VIEW v WITH (security_barrier=TRUE) AS SELECT f1 FROM t",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("oracle json_object key is", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_OBJECT(KEY 'key1' IS emp.column1, KEY 'key2' IS emp.column1) \"emp_key\" FROM emp");
  checkSyntax("oracle json_array returning strict", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT JSON_ARRAY(FOO() FORMAT JSON, BAR() NULL ON NULL RETURNING CLOB STRICT) FROM dual");

  // Negative guards
  checkRejected("sqlserver invalid delayed_durability rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "COMMIT TRAN t WITH (DELAYED_DURABILITY = MAYBE)");
  checkRejected("mysql invalid insert_method rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "CREATE TABLE t (a INT) INSERT_METHOD = BAD");
  checkRejected("mariadb duplicate auto_increment option rejected", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "CREATE TABLE t (a INT) AUTO_INCREMENT = 1 AUTO_INCREMENT = 2");

  if (gFailures != 0) {
    std::cerr << gFailures << " Wave 29 test(s) FAILED\n";
    return EXIT_FAILURE;
  }
  std::cout << "All Wave 29 tests passed.\n";
  return EXIT_SUCCESS;
}
