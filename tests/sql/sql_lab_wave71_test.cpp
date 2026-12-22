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

void checkOk(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) fail(name, "expected ok:" + formatDiags(res->diagnostics));
}

} // namespace

int main() {
  // 1. H2 (Wave 71)
  checkSyntax("h2 nth_value from last over", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT ID, NTH_VALUE(V, 1) FROM LAST OVER (ORDER BY ID) FROM T");
  checkSyntax("h2 is not distinct from any values", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT (1, NULL) IS NOT DISTINCT FROM ANY(VALUES (2, NULL), (3, NULL))");
  checkSyntax("h2 is not distinct from all values", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT NULL IS NOT DISTINCT FROM ALL(VALUES NULL, NULL)");
  checkSyntax("h2 unique nulls not distinct", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT UNIQUE NULLS NOT DISTINCT (SELECT A, B FROM TEST)");
  checkSyntax("h2 left and insert functions", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT LEFT('boat', 2), INSERT('World', 2, 4, 'e'), DATABASE()");
  checkSyntax("h2 top percent with ties", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT TOP 51 PERCENT WITH TIES * FROM TEST ORDER BY A, B");
  checkSyntax("h2 alter table rename constraint", sql::Dialect::H2, sql::SqlExtension::None,
              "ALTER TABLE IF EXISTS x RENAME CONSTRAINT x_check TO x_check1");
  checkSyntax("h2 create view if not exists", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE VIEW IF NOT EXISTS v AS SELECT 1");
  checkSyntax("h2 empty create table", sql::Dialect::H2, sql::SqlExtension::None,
              "CREATE TABLE c()");

  // 2. Doris (Wave 71)
  checkSyntax("doris right semi join", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM a RIGHT SEMI JOIN b ON a.id = b.id");
  checkSyntax("doris right anti join", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT * FROM a RIGHT ANTI JOIN b ON a.id = b.id");
  checkSyntax("doris select regexp call", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SELECT REGEXP('billie eilish', '^billie')");
  checkOk("doris aes_encrypt key no unknown column", sql::Dialect::MySQL, sql::SqlExtension::Doris,
          "SELECT HEX(AES_ENCRYPT('Doris is Great', KEY my_key))");
  checkSyntax("doris alter table replace with table", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE tbl1 REPLACE WITH TABLE tbl2");
  checkSyntax("doris alter table convert charset", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE t_order CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_bin");
  checkSyntax("doris create view if not exists", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE VIEW IF NOT EXISTS v AS SELECT 1");

  // 3. Databricks SQL (Wave 71)
  checkSyntax("databricks struct optional colon", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE t (col1 STRUCT<field1 STRING, field2 INT>)");
  checkSyntax("databricks alter add column after", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "ALTER TABLE StudentInfo ADD COLUMN col_name5 STRING COMMENT 'c' AFTER existing_col");
  checkSyntax("databricks contextual values ident", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "WITH values AS (SELECT 42) SELECT * FROM values");
  checkSyntax("databricks unpivot qualified column", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT * FROM sales UNPIVOT INCLUDE NULLS (sales FOR quarter IN (q1 AS `Jan-Mar`, sales.q4 AS `Oct-Dec`))");
  checkSyntax("databricks parenthesized ctas", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE x (SELECT 1)");

  // 4. Snowflake (Wave 71)
  checkSyntax("snowflake with recursive", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "WITH RECURSIVE tree (id, p) AS (SELECT 1, 0 UNION ALL SELECT id + 1, id FROM tree WHERE id < 3) SELECT * FROM tree");
  checkSyntax("snowflake create table change_tracking", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE my_table (a NUMBER) CHANGE_TRACKING = TRUE");

  // 5. BigQuery (Wave 71)
  checkSyntax("bigquery bare outer union by name", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS foo OUTER UNION ALL BY NAME ON (foo, bar) SELECT 3 AS foo, 4 AS bar");
  checkSyntax("bigquery begin transaction isolation level", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "BEGIN TRANSACTION ISOLATION LEVEL READ COMMITTED");

  // 6. Trino (Wave 71)
  checkSyntax("trino unaliased tablesample", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM users TABLESAMPLE SYSTEM (75)");

  // 7. Flink (Wave 71)
  checkSyntax("flink json_object call", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT JSON_OBJECT('k' VALUE 1) FROM t");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 71 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 71 regression checks passed.\n";
  return 0;
}
