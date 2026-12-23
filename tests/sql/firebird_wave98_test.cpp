// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <cstdlib>
#include <iostream>
#include <string>

namespace {
using namespace quesail::sql::compiler;

void expectOk(const std::string &name, const std::string &sql, int major = 5, int minor = 0, int patch = 4) {
  LanguageOptions opts;
  opts.nativeProductVersion = EngineVersion{major, minor, patch};
  auto r = compile(Dialect::Firebird, sql, opts);
  if (!r->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (r->diagnostics.empty() ? "unknown" : r->diagnostics.front().message)
              << "\n  SQL: " << sql << "\n";
    std::exit(1);
  }
}

void expectRoutineOk(const std::string &name, const std::string &sql) {
  LanguageOptions opts;
  opts.nativeProductVersion = EngineVersion{5, 0, 4};
  auto r = compileRoutine(Dialect::Firebird, sql, opts);
  if (!r.ok()) {
    std::cerr << "ROUTINE FAIL [" << name << "]: "
              << (r.diagnostics.empty() ? "unknown" : r.diagnostics.front().message)
              << "\n  SQL: " << sql << "\n";
    std::exit(1);
  }
}

} // namespace

int main() {
  // PSQL TYPE OF COLUMN / TYPE OF DOMAIN
  expectRoutineOk("type_of_column_var",
                  "CREATE OR ALTER PROCEDURE P_TYPE_COL(ID INT) RETURNS (OUT_AMT INT) AS "
                  "DECLARE VARIABLE V_NAME TYPE OF COLUMN T_EMP.NAME; "
                  "BEGIN OUT_AMT = 1; SUSPEND; END");
  expectRoutineOk("type_of_domain_var",
                  "CREATE OR ALTER PROCEDURE P_TYPE_DOM AS "
                  "DECLARE VARIABLE V_AMT TYPE OF DM_AMOUNT; "
                  "BEGIN V_AMT = 0; END");
  expectRoutineOk("execute_block_params",
                  "EXECUTE BLOCK (X INT = ?, Y VARCHAR(32) = ?) RETURNS (Z INT) AS "
                  "BEGIN Z = X; SUSPEND; END");

  // Code-object privileges (GRANT ... TO PROCEDURE / TRIGGER / PACKAGE)
  expectOk("grant_to_procedure", "GRANT SELECT, INSERT ON T_ORDER TO PROCEDURE P_CREATE_ORDER;");
  expectOk("grant_to_trigger", "GRANT UPDATE ON T_STOCK TO TRIGGER TRG_ORDER_AI;");
  expectOk("grant_to_package", "GRANT SELECT ON T_EMP TO PACKAGE PKG_HR;");

  // Firebird 5 RDB$PROFILER invocation
  expectOk("rdb_profiler_start", "SELECT RDB$PROFILER.START_SESSION('Quesail') FROM RDB$DATABASE;");
  expectOk("rdb_profiler_finish", "EXECUTE PROCEDURE RDB$PROFILER.FINISH_SESSION(TRUE);");
  expectOk("rdb_profiler_stats",
           "SELECT CURSOR_ID, RECORD_SOURCE_ID, OPEN_COUNTER, FETCH_COUNTER "
           "FROM PLG$PROF_RECORD_SOURCE_STATS WHERE PROFILE_ID = 1;");

  // Firebird UPDATE OR INSERT ... MATCHING (...) upsert
  expectOk("update_or_insert_matching",
           "UPDATE OR INSERT INTO T_ORDER (ID, AMOUNT) VALUES (1, 99.50) MATCHING (ID);");

  std::cout << "PASS: firebird_wave98\n";
  return 0;
}
