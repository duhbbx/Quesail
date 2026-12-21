// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ast_dialect_statements.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include <cctype>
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

std::string upper(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

const sql::ModelStatement *compileOne(std::string_view name,
                                      sql::Dialect dialect,
                                      sql::SqlExtension ext,
                                      const std::string &query,
                                      sql::StatementKind expectedKind,
                                      std::shared_ptr<sql::Compilation> &holder,
                                      const char *expectedJsonKey = nullptr) {
  sql::LanguageOptions options;
  options.extension = ext;
  holder = sql::compile(dialect, query, options);
  if (!holder->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiags(holder->diagnostics));
    return nullptr;
  }
  if (holder->model.roots.size() != 1) {
    fail(name, "expected 1 root, got " + std::to_string(holder->model.roots.size()));
    return nullptr;
  }
  const auto &root = holder->model.at(holder->model.roots.front() - 1);
  if (root.kind != expectedKind) {
    fail(name, "expected kind " + std::string(sql::statementKindName(expectedKind)) +
                   ", got " + std::string(sql::statementKindName(root.kind)));
    return nullptr;
  }
  const std::string astJson = sql::dumpAST(*holder);
  const std::string modelJson = sql::dumpModel(*holder);
  if (astJson.find("OPAQUE_DIALECT_COMMAND") != std::string::npos ||
      modelJson.find("OPAQUE_DIALECT_COMMAND") != std::string::npos) {
    fail(name, "dump must not emit OPAQUE_DIALECT_COMMAND");
  }
  if (expectedJsonKey &&
      (astJson.find(expectedJsonKey) == std::string::npos ||
       modelJson.find(expectedJsonKey) == std::string::npos)) {
    fail(name, std::string("dump missing key: ") + expectedJsonKey);
  }
  const auto target = dialect == sql::Dialect::PostgreSQL
      ? sql::Dialect::MySQL
      : sql::Dialect::PostgreSQL;
  sql::ConversionOptions convOpts;
  convOpts.language.extension = ext;
  const auto conv = sql::convertSql(dialect, target, query, convOpts);
  if (conv.ok() || conv.diagnostics.empty()) {
    fail(name, "cross-dialect conversion must explicitly fail");
  }
  return &root;
}

} // namespace

int main() {
  std::shared_ptr<sql::Compilation> c;

  // 1. DialectAdminDdl: Snowflake Warehouse, ClickHouse Dictionary, SQL Server Edge, Oracle Directory,
  //    PostgreSQL Tablespace, MySQL Event, MariaDB User, DuckDB Secret, Hive Role, OpenGauss View
  if (const auto *r = compileOne("snowflake create warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                                 "CREATE OR REPLACE WAREHOUSE analytics_wh WITH WAREHOUSE_SIZE = 'SMALL'",
                                 sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"")) {
    const auto *ast = r->ext<sql::ModelDialectAdminDdl>();
    if (!ast || ast->verb != sql::DialectDdlVerb::Create || !ast->orReplace ||
        ast->objectKind != sql::DialectObjectKind::Warehouse ||
        ast->name.empty() || upper(ast->name.back()) != "ANALYTICS_WH") {
      fail("snowflake create warehouse", "typed ModelDialectAdminDdl fields mismatch");
    }
  }
  if (const auto *r = compileOne("clickhouse create dictionary", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                                 "CREATE DICTIONARY IF NOT EXISTS db1.dict1 ON CLUSTER c1 (id UInt64)",
                                 sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"")) {
    const auto *ast = r->ext<sql::ModelDialectAdminDdl>();
    if (!ast || ast->objectKind != sql::DialectObjectKind::Dictionary || !ast->ifNotExists ||
        ast->onCluster.empty() || ast->onCluster.back() != "c1" || ast->name.size() != 2) {
      fail("clickhouse create dictionary", "typed ClickHouse dictionary AST mismatch");
    }
  }
  if (const auto *r = compileOne("sqlserver create node table", sql::Dialect::SQLServer, sql::SqlExtension::None,
                                 "CREATE TABLE Person (ID INT) AS NODE",
                                 sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"")) {
    const auto *ast = r->ext<sql::ModelDialectAdminDdl>();
    if (!ast || ast->objectKind != sql::DialectObjectKind::GraphNodeTable ||
        ast->name.empty() || ast->name.back() != "Person") {
      fail("sqlserver create node table", "expected GraphNodeTable");
    }
  }
  if (const auto *r = compileOne("oracle create directory", sql::Dialect::Oracle, sql::SqlExtension::None,
                                 "CREATE OR REPLACE DIRECTORY export_dir AS '/tmp/export'",
                                 sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"")) {
    const auto *ast = r->ext<sql::ModelDialectAdminDdl>();
    if (!ast || ast->objectKind != sql::DialectObjectKind::Directory || !ast->orReplace ||
        ast->name.empty() || upper(ast->name.back()) != "EXPORT_DIR") {
      fail("oracle create directory", "typed Oracle directory AST mismatch");
    }
  }
  if (const auto *r = compileOne("postgres create tablespace", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                                 "CREATE TABLESPACE fastspace LOCATION '/data/fast'",
                                 sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"")) {
    const auto *ast = r->ext<sql::ModelDialectAdminDdl>();
    if (!ast || ast->objectKind != sql::DialectObjectKind::Tablespace) {
      fail("postgres create tablespace", "expected Tablespace");
    }
  }
  compileOne("mysql create event", sql::Dialect::MySQL, sql::SqlExtension::None,
             "CREATE EVENT ev1 ON SCHEDULE EVERY 1 DAY DO SELECT 1",
             sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"");
  compileOne("mariadb create role", sql::Dialect::MariaDB, sql::SqlExtension::None,
             "CREATE ROLE reader",
             sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"");
  compileOne("duckdb create secret", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
             "CREATE SECRET s3_secret (TYPE S3)",
             sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"");
  compileOne("hive create role", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
             "CREATE ROLE analyst_role",
             sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"");
  compileOne("opengauss alter index set", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
             "ALTER INDEX idx1 SET (fillfactor = 80)",
             sql::StatementKind::DialectAdminDdl, c, "\"dialectAdminDdl\"");

  // 2. DialectGrant
  if (const auto *r = compileOne("opengauss revoke cmk", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                                 "REVOKE USAGE ON CLIENT_MASTER_KEY my_cmk FROM user1",
                                 sql::StatementKind::DialectGrant, c, "\"dialectPrivilege\"")) {
    const auto *ast = r->ext<sql::ModelDialectPrivilege>();
    if (!ast || ast->action != sql::DialectPrivilegeAction::Revoke ||
        ast->objectKind != sql::DialectObjectKind::ClientMasterKey ||
        ast->privileges.empty() || ast->principals.empty()) {
      fail("opengauss revoke cmk", "typed ModelDialectPrivilege mismatch");
    }
  }
  if (const auto *r = compileOne("snowflake grant", sql::Dialect::Snowflake, sql::SqlExtension::None,
                                 "GRANT USAGE ON WAREHOUSE wh1 TO ROLE analyst",
                                 sql::StatementKind::DialectGrant, c, "\"dialectPrivilege\"")) {
    const auto *ast = r->ext<sql::ModelDialectPrivilege>();
    if (!ast || ast->action != sql::DialectPrivilegeAction::Grant ||
        ast->objectKind != sql::DialectObjectKind::Warehouse) {
      fail("snowflake grant", "expected Grant on Warehouse");
    }
  }
  compileOne("clickhouse grant", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
             "GRANT SELECT ON db1.t1 TO alice",
             sql::StatementKind::DialectGrant, c, "\"dialectPrivilege\"");

  // 3. DialectMaintenance
  if (const auto *r = compileOne("clickhouse truncate on cluster", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                                 "TRUNCATE TABLE db1.t1 ON CLUSTER prod_cluster SYNC",
                                 sql::StatementKind::DialectMaintenance, c, "\"dialectMaintenance\"")) {
    const auto *ast = r->ext<sql::ModelDialectMaintenance>();
    if (!ast || ast->command != sql::DialectMaintenanceCommand::TruncateTable ||
        !ast->sync || ast->onCluster.empty() || ast->onCluster.back() != "prod_cluster" ||
        ast->targets.size() != 1) {
      fail("clickhouse truncate on cluster", "typed ModelDialectMaintenance mismatch");
    }
  }
  compileOne("mysql flush tables", sql::Dialect::MySQL, sql::SqlExtension::None,
             "FLUSH TABLES",
             sql::StatementKind::DialectMaintenance, c, "\"dialectMaintenance\"");
  compileOne("oracle flashback table", sql::Dialect::Oracle, sql::SqlExtension::None,
             "FLASHBACK TABLE emp TO BEFORE DROP",
             sql::StatementKind::DialectMaintenance, c, "\"dialectMaintenance\"");

  // 4. DialectSession
  if (const auto *r = compileOne("duckdb attach", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                                 "ATTACH 'test.db' AS ext_db",
                                 sql::StatementKind::DialectSession, c, "\"dialectSession\"")) {
    const auto *ast = r->ext<sql::ModelDialectSession>();
    if (!ast || ast->command != sql::DialectSessionCommand::Attach ||
        ast->sourcePath != "test.db" || ast->alias != "ext_db") {
      fail("duckdb attach", "typed ModelDialectSession mismatch");
    }
  }
  if (const auto *r = compileOne("snowflake use warehouse", sql::Dialect::Snowflake, sql::SqlExtension::None,
                                 "USE WAREHOUSE analytics_wh",
                                 sql::StatementKind::DialectSession, c, "\"dialectSession\"")) {
    const auto *ast = r->ext<sql::ModelDialectSession>();
    if (!ast || ast->command != sql::DialectSessionCommand::Use ||
        ast->scopeKind != "WAREHOUSE" || ast->target.empty() || upper(ast->target.back()) != "ANALYTICS_WH") {
      fail("snowflake use warehouse", "typed Snowflake USE WAREHOUSE mismatch");
    }
  }

  // 5. DialectDataTransfer
  if (const auto *r = compileOne("duckdb copy to", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                                 "COPY events TO 'out.parquet'",
                                 sql::StatementKind::DialectDataTransfer, c, "\"dialectDataTransfer\"")) {
    const auto *ast = r->ext<sql::ModelDialectDataTransfer>();
    if (!ast || ast->kind != sql::DialectDataTransferKind::DuckDbCopy ||
        !ast->isExport || ast->targetUri != "out.parquet") {
      fail("duckdb copy to", "typed ModelDialectDataTransfer mismatch");
    }
  }
  if (const auto *r = compileOne("snowflake copy into", sql::Dialect::Snowflake, sql::SqlExtension::None,
                                 "COPY INTO target_tbl FROM 's3://bucket/data'",
                                 sql::StatementKind::DialectDataTransfer, c, "\"dialectDataTransfer\"")) {
    const auto *ast = r->ext<sql::ModelDialectDataTransfer>();
    if (!ast || ast->kind != sql::DialectDataTransferKind::SnowflakeCopyInto ||
        ast->sourceUri != "s3://bucket/data") {
      fail("snowflake copy into", "typed Snowflake COPY INTO mismatch");
    }
  }

  // 6. DialectDml
  if (const auto *r = compileOne("duckdb insert by name", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                                 "INSERT INTO dst BY NAME SELECT * FROM src",
                                 sql::StatementKind::DialectDml, c, "\"dialectDml\"")) {
    const auto *ast = r->ext<sql::ModelDialectDml>();
    if (!ast || ast->kind != sql::DialectDmlKind::InsertByName || !ast->byName ||
        ast->target.empty() || ast->target.back() != "dst") {
      fail("duckdb insert by name", "typed DuckDB INSERT BY NAME mismatch");
    }
  }
  if (const auto *r = compileOne("spark insert overwrite", sql::Dialect::SparkSql, sql::SqlExtension::None,
                                 "INSERT OVERWRITE TABLE sales PARTITION (dt='2026-01-01') SELECT * FROM stage_sales",
                                 sql::StatementKind::DialectDml, c, "\"dialectDml\"")) {
    const auto *ast = r->ext<sql::ModelDialectDml>();
    if (!ast || !ast->overwrite || ast->partitionSpecs.size() != 1) {
      fail("spark insert overwrite", "typed Spark INSERT OVERWRITE mismatch");
    }
  }
  compileOne("sqlserver update openquery", sql::Dialect::SQLServer, sql::SqlExtension::None,
             "UPDATE OPENQUERY(OracleSvr, 'SELECT name FROM emp') SET name = 'x'",
             sql::StatementKind::DialectDml, c, "\"dialectDml\"");

  // 7. DialectDynamicExec
  if (const auto *r = compileOne("mariadb execute immediate", sql::Dialect::MariaDB, sql::SqlExtension::None,
                                 "EXECUTE IMMEDIATE 'SELECT ?' USING 1",
                                 sql::StatementKind::DialectDynamicExec, c, "\"dialectDynamicExec\"")) {
    const auto *ast = r->ext<sql::ModelDialectDynamicExec>();
    if (!ast || ast->commandText.empty() || ast->usingBindings.empty()) {
      fail("mariadb execute immediate", "typed ModelDialectDynamicExec mismatch");
    }
  }

  // 8. DialectExplain
  if (const auto *r = compileOne("mysql explain extended", sql::Dialect::MySQL, sql::SqlExtension::None,
                                 "EXPLAIN EXTENDED SELECT 1",
                                 sql::StatementKind::DialectExplain, c, "\"dialectExplain\"")) {
    const auto *ast = r->ext<sql::ModelDialectExplain>();
    if (!ast || !ast->extended || ast->isDescribe) {
      fail("mysql explain extended", "typed ModelDialectExplain mismatch");
    }
  }

  // 9. RoutineBlock
  if (const auto *r = compileOne("dameng create function", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                                 "CREATE OR REPLACE FUNCTION f_calc(p_x IN INT DEFAULT 1) RETURN INT AS BEGIN RETURN p_x; END;\n/",
                                 sql::StatementKind::RoutineBlock, c, "\"routineBlock\"")) {
    const auto *ast = r->ext<sql::ModelDialectRoutine>();
    if (!ast || ast->action != sql::DialectRoutineAction::Create ||
        ast->kind != sql::DialectRoutineKind::Function || !ast->orReplace ||
        ast->name.empty() || upper(ast->name.back()) != "F_CALC" ||
        ast->parameters.size() != 1 || ast->parameters.front().mode != "IN" ||
        ast->returnType != "INT" || ast->bodyStatements.empty()) {
      fail("dameng create function", "typed ModelDialectRoutine mismatch");
    }
  }
  if (const auto *r = compileOne("dameng package spec", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                                 "CREATE OR REPLACE PACKAGE pkg_dm AS PROCEDURE p1; END pkg_dm;\n/",
                                 sql::StatementKind::RoutineBlock, c, "\"routineBlock\"")) {
    const auto *ast = r->ext<sql::ModelDialectRoutine>();
    if (!ast || ast->kind != sql::DialectRoutineKind::PackageSpec) {
      fail("dameng package spec", "expected PackageSpec");
    }
  }
  if (const auto *r = compileOne("dameng package body", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                                 "CREATE OR REPLACE PACKAGE BODY pkg_dm AS PROCEDURE p1 AS BEGIN NULL; END; END pkg_dm;\n/",
                                 sql::StatementKind::RoutineBlock, c, "\"routineBlock\"")) {
    const auto *ast = r->ext<sql::ModelDialectRoutine>();
    if (!ast || ast->kind != sql::DialectRoutineKind::PackageBody) {
      fail("dameng package body", "expected PackageBody");
    }
  }
  if (const auto *r = compileOne("dameng anonymous block", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                                 "DECLARE v INT := 1; BEGIN NULL; END;\n/",
                                 sql::StatementKind::RoutineBlock, c, "\"routineBlock\"")) {
    const auto *ast = r->ext<sql::ModelDialectRoutine>();
    if (!ast || ast->kind != sql::DialectRoutineKind::AnonymousBlock || !ast->hasDeclare) {
      fail("dameng anonymous block", "expected AnonymousBlock with hasDeclare");
    }
  }

  if (gFailures > 0) {
    std::cerr << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "dialect_ast_completeness_test: all checks passed\n";
  return 0;
}
