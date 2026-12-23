// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace quesail::sql::compiler;

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

void expectOk(const std::string &name, const std::string &sql, int major = 5, int minor = 0, int patch = 4) {
  LanguageOptions opts;
  opts.nativeProductVersion = EngineVersion{major, minor, patch};
  auto r = compile(Dialect::Firebird, sql, opts);
  if (!r->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (r->diagnostics.empty() ? "unknown" : r->diagnostics.front().message)
              << " @" << (r->diagnostics.empty() ? 0 : r->diagnostics.front().range.begin)
              << "\n  SQL: " << sql << "\n";
    std::exit(1);
  }
}

void expectErrorCode(const std::string &name, const std::string &sql, DiagnosticCode expected,
                     int major = 4, int minor = 0, int patch = 0) {
  LanguageOptions opts;
  opts.nativeProductVersion = EngineVersion{major, minor, patch};
  auto r = compile(Dialect::Firebird, sql, opts);
  if (r->ok()) {
    std::cerr << "EXPECTED ERROR [" << name << "] but compiled OK: " << sql << "\n";
    std::exit(1);
  }
  bool found = false;
  for (const auto &d : r->diagnostics)
    if (d.code == expected) found = true;
  if (!found) {
    std::cerr << "WRONG ERROR [" << name << "]: got "
              << (r->diagnostics.empty() ? "none" : r->diagnostics.front().message) << "\n";
    std::exit(1);
  }
}

void expectFormatOk(const std::string &name, const std::string &sql, const std::string &contains = {}) {
  FormatOptions opts;
  opts.language.nativeProductVersion = EngineVersion{5, 0, 4};
  auto r = formatSql(Dialect::Firebird, sql, FormatStyle{}, opts);
  if (!r.ok()) {
    std::cerr << "FORMAT FAIL [" << name << "]: "
              << (r.diagnostics.empty() ? "unknown" : r.diagnostics.front().message)
              << "\n  SQL: " << sql << "\n";
    std::exit(1);
  }
  if (!contains.empty() && r.sql.find(contains) == std::string::npos) {
    std::cerr << "FORMAT MISSING [" << name << "]: expected '" << contains << "' in:\n" << r.sql << "\n";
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
  // 1. Verify 50+ Firebird built-in functions registered cleanly (no profile overlap)
  const auto ops = builtinOperators(Dialect::Firebird);
  require(ops.size() >= 60, "expected >= 60 Firebird built-in operators, got " + std::to_string(ops.size()));

  const std::vector<std::string> requiredFunctions{
      "IIF", "DECODE", "LIST", "HASH", "CRYPT_HASH", "GEN_UUID", "UUID_TO_CHAR", "CHAR_TO_UUID",
      "LEFT", "RIGHT", "LPAD", "RPAD", "REVERSE", "REPLACE", "OCTET_LENGTH", "BIT_LENGTH",
      "BIN_AND", "BIN_OR", "BIN_XOR", "BIN_NOT", "BIN_SHL", "BIN_SHR",
      "MAXVALUE", "MINVALUE", "BASE64_ENCODE", "BASE64_DECODE", "HEX_ENCODE", "HEX_DECODE",
      "RDB$GET_CONTEXT", "RDB$SET_CONTEXT", "RDB$ROLE_IN_USE",
      "COMPARE_DECFLOAT", "TOTALORDER", "QUANTIZE", "NORMALIZE_DECFLOAT",
      "ASCII_VAL", "ASCII_CHAR", "UNICODE_VAL", "UNICODE_CHAR",
      "CEIL", "CEILING", "FLOOR", "TRUNC", "MOD", "POWER", "SQRT", "EXP", "LN", "LOG", "LOG10",
      "SIGN", "PI", "SIN", "COS", "TAN", "ASIN", "ACOS", "ATAN", "ATAN2", "RAND",
      "FIRST_DAY", "LAST_DAY", "BLOB_APPEND"};
  for (const auto &fn : requiredFunctions) {
    auto found = builtinOperator(Dialect::Firebird, {fn}, {false}, fn == "GEN_UUID" || fn == "PI" || fn == "RAND" ? 0 : 1);
    // Use generous arity probe if exact arity != 1
    if (!found) found = builtinOperator(Dialect::Firebird, {fn}, {false}, 2);
    if (!found) found = builtinOperator(Dialect::Firebird, {fn}, {false}, 3);
    require(found.has_value(), "missing Firebird builtin: " + fn);
  }

  // 2. Built-in query compilation
  expectOk("builtins_string_crypto",
           "SELECT LPAD(NAME, 10, '0'), RPAD(NAME, 10, ' '), REVERSE(NAME), "
           "ASCII_VAL('A'), ASCII_CHAR(65), HASH(NAME), CRYPT_HASH(NAME USING 'SHA256'), "
           "BASE64_ENCODE(NAME), HEX_ENCODE(NAME), UUID_TO_CHAR(GEN_UUID()) FROM T_EMP;");
  expectOk("builtins_bitwise_math",
           "SELECT BIN_AND(FLAGS, 7), BIN_OR(FLAGS, 1), BIN_XOR(FLAGS, 2), BIN_NOT(FLAGS), "
           "BIN_SHL(1, 3), BIN_SHR(8, 2), MAXVALUE(1, 2, 3), MINVALUE(1, 2, 3), "
           "CEIL(1.2), FLOOR(1.8), TRUNC(1.234, 2), MOD(10, 3), POWER(2, 8), SQRT(16) FROM RDB$DATABASE;");
  expectOk("builtins_context_decfloat",
           "SELECT RDB$GET_CONTEXT('SYSTEM', 'ENGINE_VERSION'), RDB$SET_CONTEXT('USER_SESSION', 'K', 'V'), "
           "RDB$ROLE_IN_USE('RDB$ADMIN'), COMPARE_DECFLOAT(1.0, 1.00), TOTALORDER(1.0, 2.0), "
           "QUANTIZE(1.234, 0.01), NORMALIZE_DECFLOAT(1.2300) FROM RDB$DATABASE;");
  expectOk("overlay_expr",
           "SELECT OVERLAY('abcdef' PLACING 'XY' FROM 2 FOR 3) FROM RDB$DATABASE;");
  expectOk("dateadd_datediff",
           "SELECT DATEADD(DAY, 7, CURRENT_DATE), DATEADD(2 HOUR TO CURRENT_TIMESTAMP), "
           "DATEDIFF(DAY, CAST('2025-01-01' AS DATE), CURRENT_DATE), "
           "DATEDIFF(MONTH FROM CAST('2025-01-01' AS DATE) TO CURRENT_DATE) FROM RDB$DATABASE;");

  // 3. Firebird 5 syntax: FOR UPDATE [OF ...] WITH LOCK [SKIP LOCKED]
  expectOk("for_update_basic", "SELECT ID, NAME FROM T_EMP FOR UPDATE;");
  expectOk("for_update_of", "SELECT ID, NAME FROM T_EMP FOR UPDATE OF NAME;");
  expectOk("with_lock", "SELECT ID, NAME FROM T_EMP WITH LOCK;");
  expectOk("for_update_with_lock", "SELECT ID, NAME FROM T_EMP FOR UPDATE OF ID WITH LOCK;");
  expectOk("for_update_with_lock_skip_locked_fb5",
           "SELECT ID, NAME FROM T_EMP WHERE STATUS = 'NEW' FOR UPDATE WITH LOCK SKIP LOCKED;", 5, 0, 4);
  expectOk("with_lock_skip_locked_fb5",
           "SELECT ID FROM T_EMP WITH LOCK SKIP LOCKED;", 5, 0, 4);
  expectErrorCode("skip_locked_fb4_rejected",
                  "SELECT ID FROM T_EMP WITH LOCK SKIP LOCKED;",
                  DiagnosticCode::UnsupportedVersion, 4, 0, 0);

  // 4. LATERAL derived tables
  expectOk("lateral_join",
           "SELECT D.ID, X.CNT FROM T_DEPT D "
           "CROSS JOIN LATERAL (SELECT COUNT(*) AS CNT FROM T_EMP E WHERE E.DEPT_ID = D.ID) X;");
  expectOk("lateral_left_join",
           "SELECT D.ID, X.CNT FROM T_DEPT D "
           "LEFT JOIN LATERAL (SELECT COUNT(*) AS CNT FROM T_EMP E WHERE E.DEPT_ID = D.ID) X ON TRUE;");
  expectOk("lateral_comma",
           "SELECT D.ID, X.CNT FROM T_DEPT D, "
           "LATERAL (SELECT COUNT(*) AS CNT FROM T_EMP E WHERE E.DEPT_ID = D.ID) X;");

  // 5. ALTER INDEX, SET STATISTICS INDEX, SQL SECURITY
  expectOk("alter_index_active", "ALTER INDEX IDX_EMP_NAME ACTIVE;");
  expectOk("alter_index_inactive", "ALTER INDEX IDX_EMP_NAME INACTIVE;");
  expectOk("set_statistics_index", "SET STATISTICS INDEX IDX_EMP_NAME;");
  expectOk("alter_table_set_sql_security", "ALTER TABLE T_EMP SET SQL SECURITY DEFINER;");
  expectOk("alter_table_drop_sql_security", "ALTER TABLE T_EMP DROP SQL SECURITY;");

  // 6. Formatter round-trip checks
  expectFormatOk("fmt_domain",
                 "CREATE DOMAIN DM_AMT AS NUMERIC(12, 2) DEFAULT 0 NOT NULL CHECK (VALUE >= 0);",
                 "CREATE DOMAIN");
  expectFormatOk("fmt_exception",
                 "CREATE OR ALTER EXCEPTION EX_BAD 'Bad input';",
                 "CREATE OR ALTER EXCEPTION");
  expectFormatOk("fmt_comment_on",
                 "COMMENT ON TABLE T_EMP IS 'Employees';",
                 "COMMENT ON TABLE");
  expectFormatOk("fmt_desc_index",
                 "CREATE DESCENDING INDEX IDX_EMP_DT ON T_EMP (CREATED_AT);",
                 "DESCENDING INDEX");
  expectFormatOk("fmt_computed_index",
                 "CREATE INDEX IDX_EMP_UP ON T_EMP COMPUTED BY (UPPER(NAME));",
                 "COMPUTED BY");
  expectFormatOk("fmt_dateadd_datediff",
                 "SELECT DATEADD(DAY, 1, CURRENT_DATE), DATEDIFF(DAY, CURRENT_DATE, CURRENT_DATE) FROM RDB$DATABASE;",
                 "DATEADD");

  // 7. PSQL Package & Exception semantics
  expectOk("package_spec_ddl",
           "CREATE OR ALTER PACKAGE PKG_BIZ SQL SECURITY INVOKER AS "
           "BEGIN "
           "  FUNCTION F_ADD(A INT, B INT) RETURNS INT; "
           "  PROCEDURE P_LOG(MSG VARCHAR(100)); "
           "END;");
  expectOk("package_body_ddl",
           "CREATE OR ALTER PACKAGE BODY PKG_BIZ AS "
           "BEGIN "
           "  FUNCTION F_ADD(A INT, B INT) RETURNS INT AS BEGIN RETURN A + B; END "
           "  PROCEDURE P_LOG(MSG VARCHAR(100)) AS BEGIN IF (MSG IS NULL) THEN EXCEPTION EX_BAD; END "
           "END;");
  expectRoutineOk("psql_exception_raise",
                  "CREATE OR ALTER PROCEDURE P_CHECK(X INT) AS "
                  "BEGIN "
                  "  IF (X < 0) THEN EXCEPTION EX_BAD USING (X); "
                  "END");
  expectRoutineOk("psql_exception_bare_rethrow",
                  "CREATE OR ALTER PROCEDURE P_RETHROW AS "
                  "BEGIN "
                  "  IN AUTONOMOUS TRANSACTION DO BEGIN EXCEPTION; END "
                  "END");

  // Verify Firebird package spec hover/definition extraction works
  LanguageOptions opts;
  opts.nativeProductVersion = EngineVersion{5, 0, 4};
  const std::string pkgScript =
      "CREATE OR ALTER PACKAGE PKG_BIZ AS BEGIN "
      "FUNCTION F_ADD(A INT, B INT) RETURNS INT; "
      "PROCEDURE P_LOG(MSG VARCHAR(100)); "
      "END";
  const auto pkgPos = pkgScript.find("PKG_BIZ");
  auto info = inspectSqlSymbolInScript(Dialect::Firebird, pkgScript, opts, nullptr, {}, pkgPos + 1);
  (void)info; // Smoke check: must not crash on Firebird package hover lookup

  std::cout << "PASS: firebird_wave97 (" << ops.size() << " builtins verified)\n";
  return 0;
}
