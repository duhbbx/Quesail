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
  // 1. PostgreSQL ? param, JSON_ARRAYAGG / JSON_OBJECTAGG, openGauss /*+ hint */
  expectSyntaxValid("pg update question param", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "UPDATE foo SET items[?] = ?, span[?:?] = ?;");
  expectSyntaxValid("pg json_arrayagg returning", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT JSON_ARRAYAGG($1 RETURNING jsonb) FILTER (WHERE $2) OVER (ORDER BY $3);");
  expectSyntaxValid("pg json_objectagg", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT JSON_OBJECTAGG('foo' VALUE ?) FILTER (WHERE ?);");
  expectSyntaxValid("opengauss optimizer hint", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SELECT /*+ indexscan(t idx) */ id FROM t;");

  // 2. SparkSQL ? postfix, bare FROM VALUES, ORDER BY ALL, DROP TEMPORARY FUNCTION, POSITION
  expectSyntaxValid("spark optional question postfix", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT addr.city? FROM people;");
  expectSyntaxValid("spark bare from values", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT * FROM VALUES (1, 2), (3, 4) AS data(a, b);");
  expectSyntaxValid("spark order by all", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT * FROM data ORDER BY ALL LIMIT 2;");
  expectSyntaxValid("spark drop temporary function", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "DROP TEMPORARY FUNCTION my_fn;");
  expectSyntaxValid("spark position in", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT POSITION('b' IN 'abc');");

  // 3. Hive ? param, CREATE TABLE LIKE
  expectSyntaxValid("hive question param", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "UPDATE t_user SET user_name = ? WHERE user_id IN (?, ?);");
  expectSyntaxValid("hive create table like iceberg", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE TABLE target LIKE source STORED BY ICEBERG;");

  // 4. SQL Server TRY_PARSE / PARSE, $PARTITION.fn, WITH XMLNAMESPACES
  expectSyntaxValid("sqlserver try_parse", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT TRY_PARSE('01/01/2011' AS datetime2) AS Result;");
  expectSyntaxValid("sqlserver parse using", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT PARSE('100.5' AS decimal USING 'en-US') AS Result;");
  expectSyntaxValid("sqlserver dollar partition", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT $PARTITION.pf_day(d) AS part FROM t;");
  expectSyntaxValid("sqlserver with xmlnamespaces", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "WITH XMLNAMESPACES ('uri' AS ns1) SELECT order_id FROM t_order;");

  // 5. MySQL \N NULL literal & unary !, MariaDB EXECUTE IMMEDIATE
  expectSyntaxValid("mysql backslash N", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT \\N AS c1, NULL AS c2;");
  expectSyntaxValid("mysql chained unary bang", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT +-!1 AS c;");
  expectSyntaxValid("mariadb execute immediate", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "EXECUTE IMMEDIATE CONCAT('SELECT 1 FROM ', @tbl);");

  // 6. ClickHouse GLOBAL IN, WITH TOTALS, CREATE TABLE a AS b ENGINE = ...
  expectSyntaxValid("clickhouse global in", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT x FROM t1 WHERE x GLOBAL IN (SELECT y FROM t2);");
  expectSyntaxValid("clickhouse with totals", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT count() FROM t WITH TOTALS;");
  expectSyntaxValid("clickhouse create table as table", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE sample_merge AS sample_base ENGINE = Merge(currentDatabase(), '^sample_');");

  // 7. DuckDB FILTER without WHERE, ALTER VIEW, ALTER TABLE ADD COLUMN dotted
  expectSyntaxValid("duckdb filter no where", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT count(*) FILTER (x > 0) FROM t;");
  expectSyntaxValid("duckdb alter view rename", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER VIEW vw3 RENAME TO vw4;");
  expectSyntaxValid("duckdb alter table add dotted column", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "ALTER TABLE tbl ADD COLUMN s.e.x INT DEFAULT 3;");

  // 8. Oracle .method() chaining & extended DDL
  expectSyntaxValid("oracle method chaining", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT XMLELEMENT(TEST, first_name).extract('//text()').getClobVal() FROM students;");
  expectSyntaxValid("oracle create type object", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE TYPE person AS OBJECT (name VARCHAR2(40), dob DATE);");
  expectSyntaxValid("oracle create directory", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE DIRECTORY doc_dir AS '/tmp/docs';");

  std::cout << "sql_lab_wave4_test: all checks passed\n";
  return 0;
}
