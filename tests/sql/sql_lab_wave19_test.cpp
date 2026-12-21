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
  if (res->syntaxValid && res->diagnostics.empty()) {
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
  // 1. ClickHouse: TRUNCATE ALL TABLES FROM, ALTER TABLE CLEAR/MATERIALIZE PROJECTION, database/default identifiers
  checkRootKind("clickhouse truncate all tables from", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "TRUNCATE ALL TABLES FROM IF EXISTS test LIKE 'users\\_%'",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("clickhouse alter clear projection", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE default.example2 CLEAR PROJECTION IF EXISTS user_proj IN PARTITION ('JP', 1)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("clickhouse alter materialize projection", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                "ALTER TABLE example MATERIALIZE PROJECTION user_proj IN PARTITION tuple(toYYYYMM(toDate('2019-01-25')))",
                sql::StatementKind::DialectAdminDdl);
  checkSyntax("clickhouse database identifier", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT name FROM system.columns WHERE database ILIKE 'sY%' ESCAPE '|'");

  // 2. Snowflake: object literals, {fn ...}, LIKE/ILIKE calls, @stage references
  checkSyntax("snowflake object literal", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT { 'Manitoba': 'Winnipeg', 'foo': 'bar' } AS province_capital");
  checkSyntax("snowflake odbc escape fn", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT {fn CEILING(5.3)}");
  checkSyntax("snowflake like ilike calls", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT LIKE(col, 'pattern', '!'), ILIKE(col, 'pattern')");
  checkSyntax("snowflake stage ref options", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM @test.public.thing/location/somefile.csv( FILE_FORMAT => 'fmt' )");
  checkSyntax("snowflake stage ref alias cols", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM @mystage t (c1)");
  checkSyntax("snowflake quoted stage ref", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT $1 FROM '@s/a--b'");

  // 3. DuckDB: numeric underscores, PREPARE/DEALLOCATE, SET/RESET
  checkSyntax("duckdb numeric underscores", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
              "SELECT 1_000_000, 1_2E+1_0::FLOAT, 1.2e3_4");
  checkRootKind("duckdb prepare", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "PREPARE v1 AS SELECT i, j FROM test", sql::StatementKind::DialectSession);
  checkRootKind("duckdb set variable", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SET VARIABLE a = 1", sql::StatementKind::DialectSession);
  checkRootKind("duckdb set variable subquery", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SET VARIABLE location_map = (SELECT foo FROM bar)", sql::StatementKind::DialectSession);
  checkRootKind("duckdb set global to", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                "SET GLOBAL sort_order TO 'desc'", sql::StatementKind::DialectSession);

  // 4. MariaDB: BACKUP LOCK/UNLOCK, EXECUTE USING expr, SHOW REPLICA/INNODB/QUERY_RESPONSE_TIME
  checkRootKind("mariadb backup lock", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "BACKUP LOCK db1.t1", sql::StatementKind::DialectMaintenance);
  checkRootKind("mariadb backup unlock", sql::Dialect::MariaDB, sql::SqlExtension::None,
                "BACKUP UNLOCK", sql::StatementKind::DialectMaintenance);
  checkSyntax("mariadb execute using literal", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "EXECUTE stmt USING 'test'");
  checkSyntax("mariadb show replica status", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW REPLICA STATUS FOR CHANNEL 'connection_name'");
  checkSyntax("mariadb show innodb status", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW INNODB STATUS");
  checkSyntax("mariadb show query_response_time", sql::Dialect::MariaDB, sql::SqlExtension::None,
              "SHOW QUERY_RESPONSE_TIME");

  // 5. SQL Server: MATCH graph predicate, BACKUP/RESTORE, CREATE/ALTER/DROP TRIGGER
  checkSyntax("sqlserver graph match predicate", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT * FROM NODE AS N, EDGE AS E, NODE AS N2 WHERE MATCH(N-(E)->N2)");
  checkRootKind("sqlserver backup database", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "BACKUP DATABASE d1 TO DISK = 'd:' WITH FORMAT, COMPRESSION",
                sql::StatementKind::DialectMaintenance);
  checkRootKind("sqlserver create trigger", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TRIGGER trig1 ON employees FOR INSERT AS CREATE TABLE t1 (c1 int)",
                sql::StatementKind::RoutineBlock);

  // 6. Oracle: PRIVATE TEMPORARY TABLE, ROLE/USER/HIERARCHY/PMEM FILESTORE, JSON_EXISTS FORMAT JSON
  checkRootKind("oracle private temporary table", sql::Dialect::Oracle, sql::SqlExtension::None,
                "CREATE PRIVATE TEMPORARY TABLE ora$ptt_test (id NUMBER)",
                sql::StatementKind::DialectAdminDdl);
  checkRootKind("oracle drop user cascade", sql::Dialect::Oracle, sql::SqlExtension::None,
                "DROP USER sidney CASCADE", sql::StatementKind::DialectAdminDdl);
  checkRootKind("oracle create role", sql::Dialect::Oracle, sql::SqlExtension::None,
                "CREATE ROLE TEST_ROLE_AAA", sql::StatementKind::DialectAdminDdl);
  checkRootKind("oracle drop hierarchy", sql::Dialect::Oracle, sql::SqlExtension::None,
                "DROP HIERARCHY product_hier", sql::StatementKind::DialectAdminDdl);
  checkRootKind("oracle drop pmem filestore", sql::Dialect::Oracle, sql::SqlExtension::None,
                "DROP PMEM FILESTORE cloud_db_1 EXCLUDING CONTENTS", sql::StatementKind::DialectAdminDdl);
  checkSyntax("oracle json_exists format json", sql::Dialect::Oracle, sql::SqlExtension::None,
              "SELECT * FROM t WHERE JSON_EXISTS(name FORMAT JSON, '$[1].middle' PASSING 'name1' AS \"var1\" NULL ON EMPTY)");

  // 7. Hive: CREATE INDEX ... ON TABLE
  checkRootKind("hive create index", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                "CREATE INDEX table05_index ON TABLE table05 (column6) AS 'COMPACT' STORED AS RCFILE",
                sql::StatementKind::DialectAdminDdl);

  // 8. OpenGauss: ALTER TABLE ADD CONSTRAINT PRIMARY KEY USING ubtree/btree
  checkRootKind("opengauss add constraint pk using ubtree", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "ALTER TABLE range_range ADD CONSTRAINT range_range_pkey PRIMARY KEY USING ubtree (id)",
                sql::StatementKind::DialectAdminDdl);

  // Negative guards: preserve existing strict rejections
  checkRejected("mysql native execute using system var rejected", sql::Dialect::MySQL, sql::SqlExtension::None,
                "EXECUTE p USING @@max_prepared_stmt_count");
  checkRejected("oracle optimizer hint rejected", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT /*+ LEADING(a, b) */ * FROM a JOIN b ON a.id = b.id");
  checkRejected("sqlserver synapse distribution rejected", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "CREATE TABLE t (id INT) WITH (DISTRIBUTION = HASH(id))");

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "sql_lab_wave19_test: all checks passed\n";
  return 0;
}
