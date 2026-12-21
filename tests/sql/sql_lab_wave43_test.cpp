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
  // 1. MySQL & MariaDB native DDL/DML
  checkSyntax("mysql fk match full", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE referencing (f1 INT, f2 INT, "
              "FOREIGN KEY(f1) REFERENCES referenced MATCH FULL ON UPDATE SET NULL);");
  checkSyntax("mysql fk inline match full", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE referencing (f1 INT PRIMARY KEY, "
              "f2 INT REFERENCES referenced(f1) MATCH FULL ON UPDATE SET NULL);");
  checkSyntax("mysql alter fk match partial", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE referencing ADD COLUMN f3 INT "
              "REFERENCES referencing(f1) MATCH PARTIAL ON UPDATE RESTRICT ON DELETE SET NULL;");
  checkSyntax("mysql alter table rename qualified", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE referencing1 ADD COLUMN f5 INT REFERENCES db1.referenced(f1), RENAME TO db1.referencing;");
  checkSyntax("mysql alter table rename as qualified", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t1 RENAME AS db2.t2;");
  checkSyntax("mariadb drop index lock exclusive", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP INDEX `test` ON `table1` LOCK EXCLUSIVE;");
  checkSyntax("mariadb drop index algorithm copy", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP INDEX `test` ON `table1`.`foo` ALGORITHM COPY;");
  checkSyntax("mariadb drop index if exists lock none", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP INDEX IF EXISTS `idx` ON `t` LOCK = NONE;");
  checkSyntax("mariadb drop index if exists algorithm inplace", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP INDEX IF EXISTS `idx` ON `t` ALGORITHM = INPLACE;");
  checkSyntax("mariadb update for portion of", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "UPDATE t1 FOR PORTION OF date_period FROM '2000-01-01' TO '2018-01-01' "
              "SET name = CONCAT(name, '_original');");
  checkSyntax("mariadb delete for portion of", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DELETE FROM t1 FOR PORTION OF date_period FROM '2000-01-01' TO '2018-01-01' WHERE id = 1;");

  // 2. SQL Server native DDL/DQL/DML
  checkSyntax("sqlserver alter column collate", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE a ALTER COLUMN b CHAR(10) COLLATE abc;");
  checkSyntax("sqlserver alter column collate not null", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE a ALTER COLUMN b VARCHAR(10) COLLATE Latin1_General_CI_AS NOT NULL;");
  checkSyntax("sqlserver alter table set system_versioning", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE tbl SET (SYSTEM_VERSIONING = ON (HISTORY_TABLE = db.tbl, HISTORY_RETENTION_PERIOD = INFINITE));");
  checkSyntax("sqlserver alter table set data_deletion on", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE tbl SET (DATA_DELETION = ON (FILTER_COLUMN = col, RETENTION_PERIOD = 5 MONTHS));");
  checkSyntax("sqlserver alter table set data_deletion off", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE tbl SET (DATA_DELETION = OFF);");
  checkSyntax("sqlserver alter table set lock_escalation", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE tbl SET (LOCK_ESCALATION = AUTO);");
  checkSyntax("sqlserver start alias with nolock", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM t AS start WITH (NOLOCK);");
  checkSyntax("sqlserver start table with nolock", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT x FROM start WITH (NOLOCK);");
  checkSyntax("sqlserver update start with rowlock", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "UPDATE start WITH (ROWLOCK) SET a = 1;");
  checkSyntax("sqlserver delete start with rowlock", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "DELETE FROM start WITH (ROWLOCK);");
  checkSyntax("sqlserver update legacy rowlock hint", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "UPDATE dbo.t (ROWLOCK) SET x = 1;");
  checkSyntax("sqlserver delete legacy rowlock hint", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "DELETE FROM dbo.t (ROWLOCK);");

  // 3. PostgreSQL native DDL/DML
  checkSyntax("pg insert parenthesized select", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "INSERT INTO copy_t (SELECT x, md5(x::text) FROM generate_series(0, 10) x);");
  checkSyntax("pg ctas untyped list on commit drop", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TEMP TABLE temptest(col) ON COMMIT DROP AS SELECT 1;");
  checkSyntax("pg ctas untyped list on commit delete rows", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TABLE temptest(col) ON COMMIT DELETE ROWS AS SELECT 1;");
  checkSyntax("pg ctas untyped multi column list", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TABLE selinto_schema.tmp3 (a, b, c) AS SELECT 1, 2, 3;");
  checkSyntax("pg typed table of type", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "CREATE TABLE personsx OF person_type (myname WITH OPTIONS NOT NULL);");

  // 4. Oracle native DDL/DQL
  checkSyntax("oracle create table pctfree nologging", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t (id NUMBER) PCTFREE 10 NOLOGGING;");
  checkSyntax("oracle create table logging tablespace pctfree", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t (id NUMBER) LOGGING TABLESPACE users PCTFREE 10;");
  checkSyntax("oracle create table pctfree nologging as select", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t PCTFREE 10 NOLOGGING AS SELECT 1 AS id FROM dual;");
  checkSyntax("oracle create table compress storage segment creation", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t (id NUMBER) SEGMENT CREATION DEFERRED COMPRESS FOR OLTP STORAGE (INITIAL 64K NEXT 64K);");
  checkSyntax("oracle bitmap join index", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE BITMAP INDEX sales_cust_region_bjix ON sales(c.cust_region) "
              "FROM sales s, customers c WHERE s.cust_id = c.cust_id LOCAL;");
  checkSyntax("oracle bitmap join index no alias", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE BITMAP INDEX sales_cust_gender_bjix ON sales(customers.cust_gender) "
              "FROM sales, customers WHERE sales.cust_id = customers.cust_id;");
  checkSyntax("oracle over as contextual identifier", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT a AS over FROM over;");
  checkSyntax("oracle window over still parses", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT SUM(x) OVER (PARTITION BY y) FROM t;");
  checkSyntax("oracle alter diskgroup add quotagroup", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER DISKGROUP dgroup_01 ADD QUOTAGROUP quotagroup_01;");
  checkSyntax("oracle alter diskgroup drop quotagroup", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER DISKGROUP dgroup_01 DROP QUOTAGROUP quotagroup_01;");
  checkSyntax("oracle alter diskgroup move filegroup", sql::Dialect::Oracle, sql::SqlExtension::None,
              "ALTER DISKGROUP dgroup_01 MOVE FILEGROUP filegroup_01 TO quotagroup_01;");

  // 5. Dameng (DM8) native DDL
  checkSyntax("dameng create table pctfree nologging", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t_dm (id INT) PCTFREE 10 NOLOGGING TABLESPACE main;");
  checkSyntax("dameng alter table disable all triggers", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_dm DISABLE ALL TRIGGERS;");
  checkSyntax("dameng alter table enable all triggers", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_dm ENABLE ALL TRIGGERS;");
  checkSyntax("dameng alter table move tablespace", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "ALTER TABLE t_dm MOVE TABLESPACE main_new;");
  checkSyntax("dameng create public synonym", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE PUBLIC SYNONYM syn_emp FOR hr.employees;");
  checkSyntax("dameng drop public synonym", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP PUBLIC SYNONYM syn_emp;");
  checkSyntax("dameng create link shorthand", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE PUBLIC LINK lnk_remote CONNECT 'DM' WITH \"user\" IDENTIFIED BY \"pwd\" USING '127.0.0.1:5236';");

  // 6. Negative-contract preservation checks
  checkRejected("pg match partial rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "CREATE TABLE r (f1 INT REFERENCES p(f1) MATCH PARTIAL);");
  checkRejected("pg for portion of rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "UPDATE t1 FOR PORTION OF date_period FROM '2020-01-01' TO '2021-01-01' SET x = 1;");
  checkRejected("pg typed ctas rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "CREATE TABLE t (a INT) AS SELECT 1;");
  checkRejected("mysql drop index if exists rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DROP INDEX IF EXISTS idx_t ON t;");
  checkRejected("mysql for portion of rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "UPDATE t1 FOR PORTION OF date_period FROM '2020-01-01' TO '2021-01-01' SET x = 1;");
  checkRejected("sqlserver ctas rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t1 AS SELECT 1;");
  checkRejected("sqlserver legacy hint list after alias rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT * FROM dbo.events AS e (UPDLOCK, READPAST);");

  if (gFailures > 0) {
    std::cerr << "Total failures: " << gFailures << '\n';
    return 1;
  }
  std::cout << "Wave 43 checks passed.\n";
  return 0;
}
