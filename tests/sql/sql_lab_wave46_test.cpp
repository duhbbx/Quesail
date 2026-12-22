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
  // 1. MySQL native syntax
  checkSyntax("mysql set explain_format bare word", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SET explain_format = TREE;");
  checkSyntax("mysql set internal_tmp_mem_storage_engine bare word", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SET internal_tmp_mem_storage_engine = MEMORY;");
  checkSyntax("mysql set sql_mode bare word", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SET sql_mode = pipes_as_concat;");
  checkSyntax("mysql set character_set_connection bare word", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SET character_set_connection = utf16;");
  checkSyntax("mysql create table merge union", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE tm (i INT) ENGINE=MERGE UNION=(t1, t2);");
  checkRejected("mysql drop table wait rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DROP TABLE t1 WAIT 100;");
  checkRejected("mysql drop index nowait rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "DROP INDEX idx1 ON t1 NOWAIT;");

  // 2. MariaDB native syntax
  checkSyntax("mariadb create table merge union", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE tm (i INT) ENGINE=MERGE UNION=(t1, t2);");
  checkSyntax("mariadb drop table wait", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP TABLE t1 WAIT 100;");
  checkSyntax("mariadb drop table if exists nowait", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP TABLE IF EXISTS t1 NOWAIT;");
  checkSyntax("mariadb drop index nowait", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "DROP INDEX idx1 ON t1 NOWAIT;");
  checkSyntax("mariadb alter table wait add column", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t1 WAIT 5 ADD COLUMN c INT;");
  checkSyntax("mariadb create aggregate function", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE AGGREGATE FUNCTION f1(x INT) RETURNS INT "
              "BEGIN DECLARE z INT DEFAULT 0; FETCH GROUP NEXT ROW; RETURN z; END;");

  // 3. SQL Server native syntax
  checkSyntax("sqlserver alter column masked with", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 VARCHAR(20) MASKED WITH (FUNCTION = 'partial(3, \"XXXX\", 4)');");
  checkSyntax("sqlserver alter column collate sparse hidden null", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 VARCHAR(100) COLLATE Traditional_Spanish_ci_ai SPARSE HIDDEN NULL;");
  checkSyntax("sqlserver alter column drop hidden", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 DROP HIDDEN;");
  checkSyntax("sqlserver alter column drop rowguidcol with online off", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 DROP ROWGUIDCOL WITH (ONLINE = OFF);");
  checkSyntax("sqlserver alter column add masked with", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 ADD MASKED WITH (FUNCTION = 'default()');");
  checkSyntax("sqlserver alter column int with online on", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER TABLE t1 ALTER COLUMN c1 INT WITH (ONLINE = ON);");
  checkSyntax("sqlserver alter server configuration", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER SERVER CONFIGURATION SET DIAGNOSTICS LOG OFF;");

  // 4. PostgreSQL native syntax
  checkSyntax("pg alter foreign table owner to", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER FOREIGN TABLE public.ft1 OWNER TO postgres;");
  checkSyntax("pg alter foreign table set schema", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER FOREIGN TABLE public.ft1 SET SCHEMA archive;");
  checkSyntax("pg alter procedure set schema", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER PROCEDURE proc_test(text) SET SCHEMA app;");
  checkSyntax("pg alter function set param from current", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER FUNCTION eq(macaddr, macaddr) RETURNS NULL ON NULL INPUT SET client_min_messages FROM CURRENT;");
  checkSyntax("pg alter routine depends on extension", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER ROUTINE fn(int) DEPENDS ON EXTENSION pg_trgm;");
  checkSyntax("pg alter foreign table rename still parses", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
              "ALTER FOREIGN TABLE ft1 RENAME TO ft2;");

  // 5. Oracle native syntax
  checkSyntax("oracle update translate using char_cs", sql::Dialect::Oracle, sql::SqlExtension::None,
              "UPDATE translate_tab SET char_col = TRANSLATE(nchar_col USING CHAR_CS);");
  checkSyntax("oracle select translate using nchar_cs", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT TRANSLATE(name USING NCHAR_CS) FROM dual;");
  checkSyntax("oracle select translate 3-arg still parses", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT TRANSLATE(name, 'a', 'b') FROM dual;");
  checkSyntax("oracle create table result_cache", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE foo (a NUMBER, b VARCHAR2(20)) RESULT_CACHE (MODE FORCE);");
  checkSyntax("oracle create table organization external", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE emp_load (first_name CHAR(15), last_name CHAR(20)) "
              "ORGANIZATION EXTERNAL (TYPE ORACLE_LOADER DEFAULT DIRECTORY ext_dir LOCATION ('emp.dat'));");
  checkSyntax("oracle create or replace type body", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE OR REPLACE TYPE BODY rational AS MAP MEMBER FUNCTION convert RETURN REAL IS "
              "BEGIN RETURN num / den; END convert; END;");
  checkSyntax("oracle create materialized zonemap", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE MATERIALIZED ZONEMAP sales_zmap AS SELECT MIN(id), MAX(id) FROM sales;");
  checkSyntax("oracle create controlfile", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE CONTROLFILE REUSE DATABASE demo NORESETLOGS NOARCHIVELOG;");

  // 6. Dameng (DM8) native syntax
  checkSyntax("dameng select translate using char_cs", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT TRANSLATE(name USING CHAR_CS) FROM dual;");
  checkSyntax("dameng create or replace type body", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE OR REPLACE TYPE BODY dm_obj AS MEMBER FUNCTION get_v RETURN INT IS "
              "BEGIN RETURN 1; END; END;");
  checkSyntax("dameng backup database", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "BACKUP DATABASE FULL BACKUPSET '/dm/bak/full_01';");
  checkSyntax("dameng backup tablespace", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "BACKUP TABLESPACE main BACKUPSET '/dm/bak/ts_main';");
  checkSyntax("dameng restore database", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "RESTORE DATABASE '/dm/data/dm.ini' FROM BACKUPSET '/dm/bak/full_01';");
  checkSyntax("dameng flashback table", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "FLASHBACK TABLE emp TO BEFORE DROP;");

  // 7. SHOW regressions & ALTER TABLESPACE negative contract
  checkSyntax("mariadb show binlog status", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW BINLOG STATUS;");
  checkSyntax("mariadb show plugins soname like", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW PLUGINS SONAME LIKE 'ha_%';");
  checkSyntax("mariadb show plugins soname where", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW PLUGINS SONAME WHERE Name LIKE 'InnoDB';");
  checkSyntax("mariadb show relaylog connection events", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW RELAYLOG 'connection_name' EVENTS;");
  checkSyntax("mariadb show relaylog connection events range", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW RELAYLOG 'connection_name' EVENTS IN 'relay.000001' FROM 4 LIMIT 10;");
  checkSyntax("mysql show create user unquoted ipv4", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SHOW CREATE USER user1@47.9.9.9;");
  checkSyntax("mysql show grants unquoted ipv4", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SHOW GRANTS FOR user1@47.9.9.9;");
  checkRejected("mysql alter tablespace engine only rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLESPACE ts1 ENGINE = InnoDB;");
  checkRejected("mysql show binlog status rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SHOW BINLOG STATUS;");
  checkRejected("mysql show plugins soname like rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SHOW PLUGINS SONAME LIKE 'ha_%';");
  checkRejected("mysql show grants empty host rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SHOW GRANTS FOR mysqltest_7@;");
  checkRejected("mysql show profile offset before limit rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SHOW PROFILE BLOCK IO FOR QUERY 1 OFFSET 2 LIMIT 3;");
  checkRejected("mariadb show relaylog hybrid for channel rejected", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW RELAYLOG 'connection_name' EVENTS IN 'log_name' FROM 123 LIMIT 10, 50 FOR CHANNEL 'channel_name';");
  checkRejected("mariadb show open tables qualified rejected", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "SHOW OPEN TABLES FROM mydb.mytable;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 46 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 46 syntax checks passed.\n";
  return 0;
}
