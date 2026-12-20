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
  // 1. MySQL & MariaDB: LATERAL, CAST UNSIGNED INT, MOD(), ZONE, BINARY, CHARSET, ENUM(0x...), KILL, LOGFILE GROUP
  expectSyntaxValid("mysql lateral derived", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT s.name, m.amt FROM salesperson s, LATERAL (SELECT MAX(amount) AS amt FROM sales WHERE sid = s.id) m;");
  expectSyntaxValid("mysql cast unsigned int", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT CAST('1' AS UNSIGNED INT), CAST('1' AS SIGNED INT);");
  expectSyntaxValid("mysql mod function", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT mod(3, 2);");
  expectSyntaxValid("mysql zone identifier", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "SELECT order_id, zone FROM t_order;");
  expectSyntaxValid("mysql binary charset column", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "CREATE TABLE t2 (col VARCHAR(10) BINARY CHARACTER SET binary);");
  expectSyntaxValid("mariadb charset column", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "CREATE TABLE t1 (a VARCHAR(10) CHARSET ucs2);");
  expectSyntaxValid("mariadb unary binary", sql::Dialect::MariaDB, sql::SqlExtension::None,
                    "SELECT phone FROM t1 ORDER BY BINARY phone;");
  expectSyntaxValid("mysql kill query", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "KILL QUERY @@global_variable;");
  expectSyntaxValid("mysql drop logfile group", sql::Dialect::MySQL, sql::SqlExtension::None,
                    "DROP LOGFILE GROUP lg1;");

  // 2. Oracle: FLASHBACK, SPFILE, SQL/XML, VALIDATE_CONVERSION, TO_* DEFAULT, WITHIN GROUP, PIVOT (col)
  expectSyntaxValid("oracle flashback table", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "FLASHBACK TABLE print_media TO BEFORE DROP RENAME TO print_media_old;");
  expectSyntaxValid("oracle create spfile", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE SPFILE = 's_params.ora' FROM MEMORY;");
  expectSyntaxValid("oracle xmlroot method chain", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT XMLROOT(XMLType('<a/>'), VERSION '1.0', STANDALONE YES).extract('//text()').getClobVal() FROM dual;");
  expectSyntaxValid("oracle xmlpi", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT XMLPI(NAME \"Order\", 'val').getClobVal() FROM dual;");
  expectSyntaxValid("oracle validate_conversion", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT VALIDATE_CONVERSION(raw_value AS NUMBER) FROM t;");
  expectSyntaxValid("oracle to_dsinterval default on error", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT TO_DSINTERVAL('1x-02' DEFAULT '00-00' ON CONVERSION ERROR) FROM dual;");
  expectSyntaxValid("oracle within group rank", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT RANK(15500, .05) WITHIN GROUP (ORDER BY salary, comm) FROM employees;");
  expectSyntaxValid("oracle pivot paren for", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "SELECT * FROM (SELECT product_code, quantity FROM pivot_test) PIVOT (SUM(quantity) AS sum_q FOR (product_code) IN ('a' AS a, 'b' AS b));");

  // 3. ClickHouse: FORMAT XML & inline arg alias
  expectSyntaxValid("clickhouse format xml", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT 1 AS a FORMAT XML;");
  expectSyntaxValid("clickhouse inline arg alias", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "SELECT arrayReduce('quantiles(0.5, 0.9)', range(number) AS r), r FROM system.numbers LIMIT 12;");

  // 4. openGauss: EXPLAIN & CREATE INDEX ... LOCAL
  expectSyntaxValid("opengauss explain", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "EXPLAIN (verbose, costs off) SELECT * FROM t WHERE city = 'beijing';");
  expectSyntaxValid("opengauss create index local", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE INDEX idx_local ON pt USING bm25(content) LOCAL;");

  // 5. Snowflake: $ident, PIVOT, TRUNCATE()/COLLATE()
  expectSyntaxValid("snowflake dollar ident", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "DROP WAREHOUSE IDENTIFIER($wh_name);");
  expectSyntaxValid("snowflake pivot", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT * FROM t PIVOT(SUM(amount) FOR quarter IN (ANY) DEFAULT ON NULL (0)) ORDER BY empid;");
  expectSyntaxValid("snowflake truncate and collate", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT TRUNCATE(3.14116, 2), COLLATE(c1, 'en_US-ci-as') FROM t;");

  // 6. Hive: ==, ALTER VIEW, CREATE VIEW TBLPROPERTIES
  expectSyntaxValid("hive double equals", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT * FROM t_pred WHERE status == 'INIT';");
  expectSyntaxValid("hive alter view", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "ALTER VIEW db1.sales_summary SET TBLPROPERTIES ('is_archived' = 'false');");
  expectSyntaxValid("hive create view tblproperties", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "CREATE VIEW sales_summary TBLPROPERTIES ('creator' = 'data_team') AS SELECT order_id FROM sales;");

  // 7. SQL Server: WITH (DISTRIBUTED_AGG) & UPDATE OPENQUERY
  expectSyntaxValid("sqlserver distributed_agg", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "SELECT CustomerKey FROM FactInternetSales GROUP BY CustomerKey WITH (DISTRIBUTED_AGG);");
  expectSyntaxValid("sqlserver update openquery", sql::Dialect::SQLServer, sql::SqlExtension::None,
                    "UPDATE OPENQUERY (MyLinkedServer, 'SELECT name FROM t') SET name = 'x';");

  std::cout << "sql_lab_wave6_test: all checks passed\n";
  return 0;
}
