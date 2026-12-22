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

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. MySQL & MariaDB native syntax
  checkSyntax("mysql truncate function", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT TRUNCATE(3.14159, 2);");
  checkSyntax("mariadb concat truncate", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT CONCAT(TRUNCATE(-0.9, 0));");
  checkSyntax("mariadb sign truncate", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT SIGN(TRUNCATE(-0.1, 0));");
  checkSyntax("mysql truncate table ddl still parses", sql::Dialect::MySQL, sql::SqlExtension::None,
              "TRUNCATE TABLE t1;");
  checkSyntax("mysql engine_attribute", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t1 (c1 INT) ENGINE_ATTRIBUTE='{\"key\":\"value\"}';");
  checkSyntax("mysql insert with recursive sequence cte", sql::Dialect::MySQL, sql::SqlExtension::None,
              "INSERT INTO t1 (a, b) WITH RECURSIVE sequence (n) AS "
              "(SELECT 1 UNION ALL SELECT n + 1 FROM sequence WHERE n < 10) "
              "SELECT n, n FROM sequence;");
  checkSyntax("mariadb add index key_block_size", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE `foo`.`bar` ADD INDEX `index_name`(`col_1`, `col_2`) "
              "KEY_BLOCK_SIZE 8 COMMENT 'index for col_1, col_2';");
  checkSyntax("mariadb add spatial key if not exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE `t` ADD SPATIAL KEY IF NOT EXISTS `sp` (`a`);");
  checkSyntax("mariadb add constraint fk if not exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE `t` ADD CONSTRAINT `fk` FOREIGN KEY IF NOT EXISTS (`a`) REFERENCES `y` (`b`);");
  checkSyntax("mariadb add constraint pk if not exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE `t` ADD CONSTRAINT `pk` PRIMARY KEY IF NOT EXISTS (`a`);");
  checkSyntax("mariadb drop system versioning", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE foo DROP SYSTEM VERSIONING;");
  checkSyntax("mariadb add period for", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE rooms ADD PERIOD FOR date_period (s, e);");

  // 2. SQL Server native syntax
  checkSyntax("sqlserver tablesample rows", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t TABLESAMPLE (20 ROWS);");
  checkSyntax("sqlserver tablesample percent repeatable", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t TABLESAMPLE (10 PERCENT) REPEATABLE (123);");
  checkSyntax("sqlserver tablesample system with alias", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t AS a TABLESAMPLE SYSTEM (10 PERCENT);");
  checkSyntax("sqlserver insert exec", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "INSERT INTO prediction_results (a, b) EXECUTE [predict_proc] @p1 = 1;");
  checkSyntax("sqlserver insert temp exec", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "INSERT INTO #tmp EXEC dbo.sp_report 10, @flag = 1;");

  // 3. PostgreSQL native DDL
  checkSyntax("pg alter table owner to", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE null_dist_key_table_3 OWNER TO postgres;");
  checkSyntax("pg alter table set tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 SET TABLESPACE fast_ts;");
  checkSyntax("pg alter table set schema", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE public.t1 SET SCHEMA archive;");
  checkSyntax("pg alter table set logged", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 SET LOGGED;");
  checkSyntax("pg alter table cluster on", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 CLUSTER ON idx_t1;");
  checkSyntax("pg alter table replica identity", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER TABLE t1 REPLICA IDENTITY FULL;");
  checkSyntax("pg partition of using access method", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TABLE test_columnar_2 PARTITION OF test_columnar FOR VALUES FROM (51) TO (101) USING columnar;");

  // 4. Oracle native DDL & expressions
  checkSyntax("oracle generated by default on null identity", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE DEMO (ID NUMBER GENERATED BY DEFAULT ON NULL AS IDENTITY, TEST VARCHAR2(100) NOT NULL);");
  checkSyntax("oracle generated on null identity options", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE products (id NUMBER(4) GENERATED BY DEFAULT ON NULL AS IDENTITY (START WITH 101) "
              "NOT NULL PRIMARY KEY, name VARCHAR2(255) NOT NULL);");
  checkSyntax("oracle not null enable and check is json", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE \"C##RCUSER\".\"JSON_TRANS\" (\"ID\" NUMBER(8,0) NOT NULL ENABLE, "
              "\"TRANS_MSG\" CLOB, CONSTRAINT \"CHECK_JSON\" CHECK (trans_msg IS JSON) ENABLE);");
  checkSyntax("oracle where is json", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT id FROM docs WHERE payload IS JSON;");
  checkSyntax("oracle where is not json allow scalars", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT id FROM docs WHERE payload IS NOT JSON ALLOW SCALARS;");
  checkSyntax("oracle create table of xmltype", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE purchaseorder_as_table OF XMLType "
              "XMLSCHEMA \"http://xmlns.oracle.com/xdb/documentation/purchaseOrder.xsd\" "
              "ELEMENT \"PurchaseOrder\";");
  checkSyntax("oracle truncate table ddl still parses", sql::Dialect::Oracle, sql::SqlExtension::None,
              "TRUNCATE TABLE t1;");

  // 5. Dameng (DM8) native DDL & expressions
  checkSyntax("dameng identity seed increment", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t_dm_id (id INT IDENTITY(1, 1) NOT NULL PRIMARY KEY);");
  checkRejected("dameng generated on null identity rejected", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE TABLE t_dm_id (id INT GENERATED BY DEFAULT ON NULL AS IDENTITY (START WITH 10) NOT NULL PRIMARY KEY);");
  checkSyntax("dameng not null enable", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t_dm_chk (id INT NOT NULL ENABLE, payload CLOB);");
  checkSyntax("dameng where is json", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT id FROM docs WHERE payload IS JSON;");
  checkSyntax("dameng alter table add partition", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_part ADD PARTITION p_2027 VALUES LESS THAN (2028);");
  checkSyntax("dameng alter table drop partition", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_part DROP PARTITION p_2020;");
  checkSyntax("dameng alter table split partition", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_part SPLIT PARTITION p_max AT (100) INTO (PARTITION p_low, PARTITION p_high);");

  // 6. Negative-contract preservation checks
  checkRejected("pg generated on null identity rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "CREATE TABLE t (id INT GENERATED BY DEFAULT ON NULL AS IDENTITY);");
  checkRejected("mysql drop system versioning rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE foo DROP SYSTEM VERSIONING;");
  checkRejected("sqlserver ctas rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t1 AS SELECT 1;");
  checkRejected("sqlserver empty with hint rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT * FROM t WITH ();");

  if (gFailures > 0) {
    std::cerr << "Total failures: " << gFailures << '\n';
    return 1;
  }
  std::cout << "Wave 44 checks passed.\n";
  return 0;
}
