// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  const auto none = sc::SqlExtension::None;
  const auto pg = sc::Dialect::PostgreSQL;
  const auto ora = sc::Dialect::Oracle;
  const auto my = sc::Dialect::MySQL;
  const auto ms = sc::Dialect::SQLServer;

  // 1. PostgreSQL
  checkValid("pg-unicode-string-escape", pg, none,
             R"SQL(SELECT U&'d\0061t\+000061', U&'d!0061t!0061' UESCAPE '!', U&'foo\\bar';)SQL");
  checkValid("pg-unicode-string-uescape-e", pg, none,
             R"SQL(SELECT U&'d!0061t!0061' UESCAPE E'!', U&'d!0061t!0061' UESCAPE E'\041';)SQL");
  checkValid("pg-unicode-ident-table", pg, none,
             R"SQL(CREATE TABLE U&"foo\005f\0061" (U&"foo!005f!0062" UESCAPE '!' int);)SQL");
  checkValid("pg-nondecimal-and-underscores", pg, none,
             "SELECT 1_000, 0x2a, 0X_FF, 0o_77, 0O17, 0b_1010, 0B11, -0x2A, +0o10;");
  checkValid("opengauss-nondecimal-and-underscores", pg, sc::SqlExtension::OpenGauss,
             "SELECT 1_000, 0x2a, 0o77, 0b1010;");
  checkValid("pg-normalize-nfc", pg, none,
             "SELECT NORMALIZE('foo', NFC), NORMALIZE('bar', NFD);");
  checkValid("pg-func-qualified-wildcard", pg, none,
             "SELECT f(j.*) FROM t AS j;");
  checkValid("pg-partition-column-constraints", pg, none,
             "CREATE TABLE foo PARTITION OF bar (id PRIMARY KEY, code UNIQUE) FOR VALUES IN (1, 2);");
  checkValid("pg-partition-column-with-options", pg, none,
             "CREATE TABLE foo PARTITION OF bar (id WITH OPTIONS GENERATED ALWAYS AS (base_id * 2) VIRTUAL) "
             "FOR VALUES FROM (0) TO (10);");
  checkValid("pg-compression-custom-method", pg, none,
             "CREATE TABLE t (f text COMPRESSION custom_method);");
  checkValid("pg-like-excluding-compression", pg, none,
             "CREATE TABLE t (LIKE src EXCLUDING COMPRESSION INCLUDING STORAGE);");
  checkValid("pg-table-not-null-col", pg, none,
             "CREATE TABLE t (a int, NOT NULL a);");

  // 2. Oracle
  checkValid("oracle-begin-forall-insert", ora, none,
             "BEGIN FORALL i IN 1..2 INSERT INTO foo_table VALUES (v(i)); END;");
  checkValid("oracle-begin-forall-update", ora, none,
             "BEGIN FORALL i IN 1..2 UPDATE foo_table SET id = v(i); END;");
  checkValid("oracle-begin-forall-delete", ora, none,
             "BEGIN FORALL i IN 1..2 DELETE FROM foo_table WHERE id = v(i); END;");
  checkValid("oracle-begin-forall-merge", ora, none,
             "BEGIN FORALL i IN 1..2 MERGE INTO foo_table t USING bar_table s ON (t.id=s.id) "
             "WHEN MATCHED THEN UPDATE SET t.val=v(i); END;");
  checkValid("oracle-begin-forall-exec-imm", ora, none,
             "BEGIN FORALL i IN 1..v.COUNT SAVE EXCEPTIONS "
             "EXECUTE IMMEDIATE 'DELETE FROM foo_table WHERE id=:1' USING v(i); END;");
  checkValid("oracle-ident-model", ora, none, "SELECT m.model FROM model m;");
  checkValid("oracle-ident-nulls", ora, none, "SELECT a, b FROM nulls;");
  checkValid("oracle-ident-link", ora, none, "WITH o(obj, link) AS (SELECT 'a', 'b' FROM dual) SELECT obj, link FROM o;");
  checkValid("oracle-drop-cascade-constraint-singular", ora, none,
             "DROP TABLE inbox CASCADE CONSTRAINT;");
  checkValid("oracle-drop-cascade-constraints-plural", ora, none,
             "DROP TABLE inbox CASCADE CONSTRAINTS PURGE;");
  // Negative guard: Oracle /*+ optimizer hint */ stays rejected
  checkInvalid("oracle-optimizer-hint-rejected", ora, none, "SELECT /*+ INDEX(t) */ 1 FROM t;");

  // 3. MySQL
  checkValid("mysql-dollar-identifiers", my, none,
             "CREATE TABLE t ($$a INT, b$$c INT, $$d$$ INT);");
  checkValid("mysql-ctas-ignore", my, none,
             "CREATE TABLE IF NOT EXISTS t1 (a INT UNIQUE, b INT) IGNORE SELECT 1 AS a, 1 AS b;");
  checkValid("mysql-ctas-replace", my, none,
             "CREATE TABLE IF NOT EXISTS t1 (a INT UNIQUE, b INT) REPLACE AS SELECT 1 AS a, 1 AS b;");
  // Negative guard: MySQL executable comment stays rejected
  checkInvalid("mysql-exec-comment-rejected", my, none, "SELECT 1 /*!80000 + 2 */;");

  // 4. SQL Server
  checkValid("sqlserver-top-question-param", ms, none,
             "SELECT TOP ? id FROM t_order ORDER BY id;");
  checkValid("sqlserver-top-question-percent-ties", ms, none,
             "SELECT TOP ? PERCENT WITH TIES id FROM t_order ORDER BY id;");
  checkValid("sqlserver-exec-bare-identifiers", ms, none,
             "EXEC sp_addrolemember TesterRole, User1;");
  // Negative guards: unparenthesized @var on TOP and function call EXEC arg stay rejected
  checkInvalid("sqlserver-top-bare-at-var-rejected", ms, none, "SELECT TOP @take 17;");
  checkInvalid("sqlserver-exec-func-call-rejected", ms, none, "EXEC dbo.recalculate GETDATE();");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 95 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave95_test: all checks passed\n";
  return 0;
}
