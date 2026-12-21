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
  // 1. MySQL 8.0 core extensions
  checkOk("mysql isnull 1-arg", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT ISNULL(NOT TRUE);");
  checkOk("mysql isnull literal", sql::Dialect::MySQL, sql::SqlExtension::None,
          "SELECT ISNULL(NULL);");
  checkSyntax("mysql alter table column charset", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t ADD COLUMN a VARCHAR(5) CHARSET utf8mb4, DEFAULT CHARSET = utf8mb4 ENGINE = InnoDB;");
  checkSyntax("mysql alter table engine then partition by", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t ENGINE = InnoDB PARTITION BY LIST (a) (PARTITION p0 VALUES IN (1));");
  checkSyntax("mysql alter table drop column restrict", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t DROP b RESTRICT;");
  checkSyntax("mysql alter table multi partition maintenance", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER TABLE t1 ANALYZE PARTITION p1, CHECK PARTITION p2;");
  checkRejected("mysql alter table cannot mix actions and repair partition", sql::Dialect::MySQL, sql::SqlExtension::None,
                "ALTER TABLE t1 ALTER COLUMN c1 DROP DEFAULT, REPAIR PARTITION p0;");
  checkSyntax("mysql alter user plugin replace", sql::Dialect::MySQL, sql::SqlExtension::None,
              "ALTER USER 'user' IDENTIFIED WITH 'caching_sha2_password' AS 'auth_string' REPLACE 'old_auth_string';");
  checkSyntax("mysql set resource group", sql::Dialect::MySQL, sql::SqlExtension::None,
              "SET RESOURCE GROUP rg2 FOR 14, 78, 4;");

  // 2. Dameng DM8 & Oracle base extensions
  checkRejected("oracle optimizer hint stays rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(departments, employees) */ 1 FROM dual");
  checkOk("dameng optimizer hint select", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
          "SELECT /*+ INDEX(t idx_t) */ 1 FROM dual");
  checkSyntax("oracle json_table format json", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM JSON_TABLE(my_doc, '$.data[*]' COLUMNS (name VARCHAR2(200) PATH '$.name', data CLOB FORMAT JSON PATH '$.data')) j");
  checkSyntax("oracle json_table omitted type", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM JSON_TABLE(res, '$.info[*]' COLUMNS (tempid NUMBER PATH '$.tempid', NESTED PATH '$.calid[*]' COLUMNS (last_dt PATH '$.dt'))) j");
  checkSyntax("dameng json_table", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "SELECT * FROM JSON_TABLE(doc, '$.items[*]' COLUMNS (id INT PATH '$.id', payload CLOB FORMAT JSON PATH '$.payload')) jt");
  checkRejected("oracle pivot qualified axis stays rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT * FROM t PIVOT (SUM(t.val) FOR t.cat IN ('a' AS a)) p");
  checkSyntax("oracle pivot unqualified axis", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM t PIVOT (SUM(t.val) FOR cat IN ('a' AS a)) p");
  checkSyntax("oracle pivot on joined subquery", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM (SELECT 1 AS c, 1 AS i FROM dual) PIVOT (COUNT(*) AS cnt FOR i IN (1 AS one)) p");
  checkRejected("oracle pivot xml stays rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT * FROM (SELECT product_code, quantity FROM pivot_test) PIVOT XML (SUM(quantity) FOR product_code IN (ANY))");
  checkSyntax("oracle ctas storage nologging", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t_ctas STORAGE (INITIAL 64K) NOLOGGING AS SELECT 1 AS id FROM dual");
  checkSyntax("oracle package spec", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE OR REPLACE PACKAGE emp_bonus AS local_param NUMBER; END emp_bonus;");
  {
    sql::LanguageOptions opts;
    const auto r = sql::checkSqlScript(sql::Dialect::Oracle,
        "DECLARE v_cnt NUMBER := 0; BEGIN SELECT COUNT(*) INTO v_cnt FROM dual; END;", opts);
    if (!r.ok()) fail("oracle anonymous block", "expected ok:" + formatDiags(r.diagnostics));
  }
  checkSyntax("oracle constraint enable validate", sql::Dialect::Oracle, sql::SqlExtension::None,
              "CREATE TABLE t_cons (id NUMBER(10), CONSTRAINT pk_t_cons PRIMARY KEY (id) ENABLE VALIDATE)");
  checkSyntax("dameng create huge table", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE HUGE TABLE IF NOT EXISTS ht_events (id BIGINT, payload VARCHAR(100))");
  checkSyntax("dameng create context index", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE CONTEXT INDEX idx_ctx_doc ON docs (content) LEXER DEFAULT_LEXER");
  checkSyntax("dameng create cluster index", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE CLUSTER INDEX idx_cls_t ON t_events (id)");
  checkSyntax("dameng column inline comment", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t_dm_cmt (id INT COMMENT 'primary key', name VARCHAR(50) COMMENT 'label')");
  checkSyntax("dameng distributed by hash", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE t_dm_mpp (id INT, tenant_id INT) DISTRIBUTED BY HASH (tenant_id)");

  // 3. SQL Server T-SQL core extensions
  checkSyntax("sqlserver for system_time as of", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM T FOR SYSTEM_TIME AS OF '2024-01-01'");
  checkSyntax("sqlserver for system_time from to", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM T FOR SYSTEM_TIME FROM '2024-01-01' TO '2024-02-01' AS t");
  checkSyntax("sqlserver for system_time between", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM T FOR SYSTEM_TIME BETWEEN '2024-01-01' AND '2024-02-01'");
  checkSyntax("sqlserver for system_time contained in", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM T FOR SYSTEM_TIME CONTAINED IN ('2024-01-01', '2024-02-01')");
  checkSyntax("sqlserver for system_time all", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM T AS h FOR SYSTEM_TIME ALL");
  checkSyntax("sqlserver inline index in create table", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE T1 (C1 INT NOT NULL, C2 INT NOT NULL, C3 INT NULL, INDEX idx NONCLUSTERED (C1) INCLUDE (C2, C3));");
  checkSyntax("sqlserver contextual column names", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TABLE t_ctx ([external] INT, pivot INT, revert INT, tablesample INT, unpivot INT);");
  checkSyntax("sqlserver create nonclustered index is distinct from", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE NONCLUSTERED INDEX ind1 ON t1 (c1) WHERE c1 IS DISTINCT FROM 10;");
  checkSyntax("sqlserver create unique nonclustered index fillfactor", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE UNIQUE NONCLUSTERED INDEX ind1 ON tempdb.dbo.t1 (c1) WITH FILLFACTOR = 23, PAD_INDEX ON [default];");
  checkSyntax("sqlserver create type external name", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE TYPE Utf8String EXTERNAL NAME utf8string.[Microsoft.Samples.SqlServer.utf8string];");
  checkSyntax("sqlserver alter authorization external model", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "ALTER AUTHORIZATION ON EXTERNAL MODEL::ModelName TO SCHEMA OWNER;");
  checkSyntax("sqlserver top with approx", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT TOP (10) WITH APPROX * FROM Orders ORDER BY OrderDate;");
  checkSyntax("sqlserver graph pseudo column index", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "CREATE INDEX nc_node_4 ON node_4 (c1) INCLUDE ($node_id);");

  if (gFailures > 0) {
    std::cerr << gFailures << " wave37 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave37_test: all checks passed\n";
  return 0;
}
