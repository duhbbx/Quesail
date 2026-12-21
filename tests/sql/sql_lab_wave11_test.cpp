// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace sql = quesail::sql::compiler;

namespace {

int failures = 0;

void fail(std::string_view name, std::string_view detail) {
  ++failures;
  std::cerr << "FAIL: " << name << " — " << detail << "\n";
}

std::string formatDiagnostics(const std::vector<sql::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) {
    out += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
  }
  return out;
}

void checkSyntax(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query, sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
  }
}

void checkRootKind(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query, sql::StatementKind expected,
                   sql::LanguageOptions options = {}) {
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    fail(name, "syntax invalid:" + formatDiagnostics(res->diagnostics));
    return;
  }
  if (res->model.roots.size() != 1) {
    fail(name, "expected 1 root statement, got " + std::to_string(res->model.roots.size()));
    return;
  }
  const auto &root = res->model.at(res->model.roots.front() - 1);
  if (root.kind != expected) {
    fail(name, "unexpected StatementKind");
  }
}

} // namespace

int main() {
  // 1. Dameng: MV REFRESH, script-embedded PL/SQL units, slash terminator
  checkSyntax("dameng mv refresh complete on demand", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE MATERIALIZED VIEW mv_demo REFRESH COMPLETE ON DEMAND AS SELECT 1 AS c FROM dual;");
  checkRootKind("dameng refresh mv", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "REFRESH MATERIALIZED VIEW mv_demo;", sql::StatementKind::RefreshMaterializedView);
  checkRootKind("dameng create function script", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE FUNCTION f_dm(p INT) RETURN INT AS BEGIN RETURN p; END;\n/",
                sql::StatementKind::OpaqueDialectCommand);
  checkRootKind("dameng create package spec", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE PACKAGE pkg_dm AS PROCEDURE p1; END pkg_dm;\n/",
                sql::StatementKind::OpaqueDialectCommand);
  checkRootKind("dameng create package body", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "CREATE OR REPLACE PACKAGE BODY pkg_dm AS PROCEDURE p1 AS BEGIN NULL; END; END pkg_dm;\n/",
                sql::StatementKind::OpaqueDialectCommand);
  checkRootKind("dameng anonymous declare block", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "DECLARE v INT := 1; BEGIN NULL; END;\n/",
                sql::StatementKind::OpaqueDialectCommand);

  // 2. OpenGauss: ||?|| concat param, MINUS, LIMIT offset, count, CMK/CEK privileges
  checkRootKind("opengauss concat placeholder", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT ST_GeographyFromText('SRID=4326;POINT('||?||' '||?||')')",
                sql::StatementKind::Select);
  checkRootKind("opengauss minus set op", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT 1 AS id MINUS SELECT 2 AS id ORDER BY id",
                sql::StatementKind::Select);
  checkRootKind("opengauss limit offset comma", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "SELECT 1 LIMIT 6, 2",
                sql::StatementKind::Select);
  checkRootKind("opengauss revoke client_master_key", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                "REVOKE USAGE ON CLIENT_MASTER_KEY my_cmk FROM user1;",
                sql::StatementKind::OpaqueDialectCommand);

  // 3. SQL Server: db..t + ON fg, GROUP BY ALL c1, c2, IS DISTINCT FROM SOME, PREDICT
  checkSyntax("sqlserver select into db..t on fg", sql::Dialect::SQLServer, sql::SqlExtension::None,
              "SELECT ALL c1 INTO myDb..t2 ON fg FROM t1;");
  checkRootKind("sqlserver group by all cols", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT c1 FROM t1 GROUP BY ALL c1, c2;",
                sql::StatementKind::Select);
  {
    sql::LanguageOptions ss2022;
    ss2022.sqlServerMajor = 16;
    ss2022.sqlServerCompatibilityLevel = 160;
    checkRootKind("sqlserver is distinct from some subquery", sql::Dialect::SQLServer,
                  sql::SqlExtension::None,
                  "SELECT t1.name FROM t1 WHERE t1.name IS DISTINCT FROM SOME (SELECT t2.name FROM t2);",
                  sql::StatementKind::Select, ss2022);
  }
  checkRootKind("sqlserver predict row source", sql::Dialect::SQLServer, sql::SqlExtension::None,
                "SELECT d.*, p.Score FROM PREDICT(MODEL = @m, DATA = t AS d, RUNTIME = ONNX) WITH (Score float) AS p;",
                sql::StatementKind::Select);

  // 4. Oracle: CHR(... USING NCHAR_CS), XMLTABLE, multi-agg tuple PIVOT, REVOKE ON PROCEDURE
  checkRootKind("oracle chr using nchar_cs", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT CHR(187 USING NCHAR_CS) FROM dual;",
                sql::StatementKind::Select);
  checkRootKind("oracle xmltable row source", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT w.id, x.val FROM warehouses w, XMLTABLE('/w' PASSING w.spec COLUMNS val VARCHAR2(10) PATH 'v') x;",
                sql::StatementKind::Select);
  checkRootKind("oracle pivot multi agg tuple", sql::Dialect::Oracle, sql::SqlExtension::None,
                "SELECT * FROM s PIVOT (MAX(c1) AS mc1, COUNT(1) cnt FOR (i, p) IN ((1, 1) AS one_one, (1, 2) AS one_two));",
                sql::StatementKind::Select);
  checkRootKind("oracle revoke execute on procedure", sql::Dialect::Oracle, sql::SqlExtension::None,
                "REVOKE EXECUTE ON PROCEDURE p FROM george;",
                sql::StatementKind::Revoke);

  // 5. MySQL: /*+ optimizer hint */ (Oracle/PG still rejected!)
  checkRootKind("mysql optimizer hint", sql::Dialect::MySQL, sql::SqlExtension::None,
                "SELECT /*+ MAX_EXECUTION_TIME(1000) */ 1;",
                sql::StatementKind::Select);
  {
    const auto oraHint = sql::compile(sql::Dialect::Oracle, "SELECT /*+ INDEX(t) */ 1 FROM t");
    if (oraHint->ok()) {
      fail("oracle optimizer hint must stay rejected", "expected Oracle /*+ hint rejection");
    }
  }

  if (failures > 0) {
    std::cerr << failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "sql_lab_wave11_test: all checks passed\n";
  return EXIT_SUCCESS;
}
