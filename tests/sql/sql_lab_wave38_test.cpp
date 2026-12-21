// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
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

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. MariaDB extensions
  checkOk("mariadb optimizer hint", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SELECT /*+ MAX_EXECUTION_TIME(1000) */ 1;");
  checkSyntax("mariadb load data infile", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "LOAD DATA INFILE '../../std_data/loaddata/mdev9823.ujis.txt' IGNORE INTO TABLE t1 CHARACTER SET ujis IGNORE 4 LINES;");
  checkSyntax("mariadb alter table drop constraint if exists", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "ALTER TABLE t2 DROP CONSTRAINT IF EXISTS c;");
  checkOk("mariadb set role", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SET ROLE r2;");
  checkOk("mariadb reset slave all", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "RESET SLAVE 'defaulted' ALL;");
  checkOk("mariadb contextual column row", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "CREATE TABLE t1 (row INT NOT NULL, col INT NOT NULL, val VARCHAR(255) NOT NULL);");
  checkSyntax("mariadb system versioning period for", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (id INT, row_start BIGINT UNSIGNED GENERATED ALWAYS AS ROW START, "
              "row_end BIGINT UNSIGNED GENERATED ALWAYS AS ROW END, PERIOD FOR SYSTEM_TIME (row_start, row_end)) ENGINE=InnoDB;");
  checkSyntax("mariadb nested parenthesized subquery with outer order/limit", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SELECT a FROM t2 WHERE a = ((SELECT c1 FROM t1 ORDER BY c1 LIMIT 2) ORDER BY c1 = t2.a DESC, c1 DESC LIMIT 1) ORDER BY a;");
  checkOk("mariadb values constructor intact", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "VALUES (1, 'a'), (2, 'b');");
  checkOk("mariadb row constructor comparison intact", sql::Dialect::MariaDB, sql::SqlExtension::None,
          "SELECT ROW(1, 'a') = ROW(1, 'a');");
  checkOk("mysql values row constructor intact", sql::Dialect::MySQL, sql::SqlExtension::None,
          "VALUES ROW(1, 'a'), ROW(2, 'b');");

  // 2. MySQL 8.0 extensions
  checkOk("mysql select auto_increment column", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT table_schema, table_name, column_name, auto_increment "
          "FROM information_schema.columns WHERE extra = 'auto_increment';");
  checkOk("mysql select engine tablespace charset", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT engine, auto_increment, tablespace, charset FROM information_schema.tables;");
  checkOk("mysql create table auto_increment engine intact", sql::Dialect::MySQL, sql::SqlExtension::None,
          "CREATE TABLE t_ai (id INT AUTO_INCREMENT PRIMARY KEY) ENGINE = InnoDB;");
  checkOk("mysql info_schema size query", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT table_schema, ROUND(SUM(data_length + index_length) / 1024 / 1024 / 1024, 2) AS size_gb "
          "FROM information_schema.tables GROUP BY table_schema ORDER BY size_gb DESC;");
  checkOk("mysql info_schema top 20 query", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT table_schema, table_name, ROUND(data_length / 1024 / 1024 / 1024, 2) AS data_gb, "
          "ROUND(index_length / 1024 / 1024 / 1024, 2) AS idx_gb, "
          "ROUND(data_free / 1024 / 1024 / 1024, 2) AS free_gb, "
          "ROUND(data_free / GREATEST(data_length + index_length, 1), 3) AS frag_ratio, table_rows "
          "FROM information_schema.tables "
          "WHERE table_schema NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys') "
          "ORDER BY data_length + index_length DESC LIMIT 20;");
  checkOk("mysql info_schema no pk query", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT t.table_schema, t.table_name FROM information_schema.tables t "
          "LEFT JOIN information_schema.table_constraints c "
          "ON c.table_schema = t.table_schema AND c.table_name = t.table_name AND c.constraint_type = 'PRIMARY KEY' "
          "WHERE t.table_schema NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys') "
          "AND t.table_type = 'BASE TABLE' AND c.constraint_name IS NULL;");
  checkSyntax("mysql load data local infile", sql::Dialect::MySQL, sql::SqlExtension::None,
              "LOAD DATA LOCAL INFILE 'data.csv' REPLACE INTO TABLE t1 CHARACTER SET utf8mb4 IGNORE 1 LINES;");
  checkSyntax("mysql alter table order by", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t1 ORDER BY id, status DESC;");
  checkSyntax("mysql alter table default character set quoted", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE tbl_name DEFAULT CHARACTER SET 'utf8mb4';");
  checkSyntax("mysql alter table default char set", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE tbl_name DEFAULT CHAR SET = utf8mb4;");
  checkSyntax("mysql drop tablespace engine", sql::Dialect::MySQL, sql::SqlExtension::None,
              "DROP TABLESPACE ts_name ENGINE = NDB;");
  checkSyntax("mysql primary key multi-valued array cast", sql::Dialect::MySQL, sql::SqlExtension::None,
              "CREATE TABLE t (jsoncol JSON, PRIMARY KEY ((CAST(col ->> '$.fields' AS UNSIGNED ARRAY)) ASC));");
  checkSyntax("mysql right-nested unparenthesized join", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SELECT * FROM t1 LEFT JOIN t2 JOIN t3 ON t3.id = t2.id ON t1.id = t2.id;");

  // 3. SQL Server (T-SQL) extensions
  checkOk("sqlserver create type from scalar alias", sql::Dialect::SQLServer, sql::SqlExtension::None,
          "CREATE TYPE dbo.SSN FROM INT NOT NULL;");
  checkSyntax("sqlserver column constraint with fillfactor and sorted_data", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t1 ("
              "a2 INT CONSTRAINT C2 UNIQUE NONCLUSTERED, "
              "a3 INT CONSTRAINT C3 UNIQUE CLUSTERED WITH FILLFACTOR = 34 ON [DEFAULT], "
              "a11 INT CONSTRAINT C8 PRIMARY KEY WITH sorted_data_reorg ON MyGroup, "
              "a12 INT CONSTRAINT C9 PRIMARY KEY WITH sorted_data FILLFACTOR = 1 ON MyGroup, "
              "CONSTRAINT C13 UNIQUE CLUSTERED (a2 ASC, a3 DESC) WITH FILLFACTOR = 34 ON [DEFAULT]);");
  checkSyntax("sqlserver openrowset with alias rows", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT TOP 10 * FROM OPENROWSET('CosmosDB', 'Accnt', myTable) "
              "WITH (date_rep VARCHAR(20), cases BIGINT, geo_id VARCHAR(6)) AS rows;");
  checkSyntax("sqlserver fetch approximate without offset", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT a FROM t ORDER BY a FETCH APPROXIMATE NEXT 5 ROWS ONLY;");
  checkSyntax("sqlserver fetch approx with offset", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT a FROM t ORDER BY a OFFSET 10 ROWS FETCH APPROX NEXT 5 ROWS ONLY;");
  checkSyntax("sqlserver create function native compilation atomic", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE FUNCTION [dbo].[Hkmyinc_nullable] (@a INT NULL) RETURNS INT "
              "WITH EXECUTE AS SELF, NATIVE_COMPILATION, SCHEMABINDING AS "
              "BEGIN ATOMIC WITH (TRANSACTION ISOLATION LEVEL = SNAPSHOT, LANGUAGE = N'us_english') "
              "RETURN @a + 42; END;");
  checkSyntax("sqlserver create function as external function", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE FUNCTION dbo.MyExternalFn AS EXTERNAL FUNCTION mySet.myFn;");
  checkSyntax("sqlserver graph derived table for path", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM NODE AS N, "
              "(SELECT * FROM EDGE) FOR PATH AS E ([$edge_id], [$from_id], [$to_id]), "
              "(SELECT * FROM N) FOR PATH AS N1 "
              "WHERE MATCH(SHORTEST_PATH(N(-(E)->N1)+));");
  checkSyntax("sqlserver create selective xml index", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE SELECTIVE XML INDEX sxi1 ON t1(c1) FOR (path1 = '/a/b/c');");

  // 4. Negative-contract sanity checks (must stay rejected)
  checkRejected("oracle optimizer hint still rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ INDEX(t idx) */ 1 FROM dual;");
  checkRejected("sqlserver fetch next without offset still rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT a FROM t ORDER BY a FETCH NEXT 5 ROWS ONLY;");
  checkRejected("mysql default charset default still rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t DEFAULT CHARSET = DEFAULT;");
  {
    sql::LanguageOptions opts;
    opts.sqlServerMajor = 9;
    const auto res = sql::compile(sql::Dialect::SQLServer, "CREATE TYPE dbo.T AS TABLE (id INT);", opts);
    if (res->ok()) fail("sqlserver table type version check", "expected SQL Server 2005 rejection");
  }

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 38 checks failed\n";
    return 1;
  }
  std::cout << "Wave 38 checks passed\n";
  return 0;
}
