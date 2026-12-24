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
  const auto maria = sc::Dialect::MariaDB;
  const auto mariaOra = sc::SqlExtension::MariaDbOracle;

  // SQL:2008 OFFSET / FETCH clauses
  checkValid("mariadb-fetch-first-row-only", maria, none,
             "SELECT * FROM t1 FETCH FIRST ROW ONLY;");
  checkValid("mariadb-fetch-next-with-ties", maria, none,
             "SELECT a FROM t1 ORDER BY a FETCH NEXT 2 ROWS WITH TIES;");
  checkValid("mariadb-offset-rows-fetch", maria, none,
             "SELECT a FROM t1 ORDER BY a OFFSET 2 ROWS FETCH FIRST 5 ROWS ONLY;");
  checkValid("mariadb-offset-rows-only", maria, none,
             "SELECT a FROM t1 ORDER BY a OFFSET 2 ROWS;");

  // Unparenthesized MATCH col AGAINST
  checkValid("mariadb-match-unparen-boolean", maria, none,
             "SELECT * FROM t1 WHERE MATCH a AGAINST ('te*' IN BOOLEAN MODE) + 0;");
  checkValid("mariadb-match-unparen-multi", maria, none,
             "SELECT COUNT(*) FROM t1 WHERE MATCH a, b AGAINST ('hello world');");
  // Column literally named match must still parse
  checkValid("mariadb-match-column-ident", maria, none,
             "SELECT match FROM t1 WHERE match = 1;");

  // Derived table column aliases
  checkValid("mariadb-derived-values-aliases", maria, none,
             "SELECT *, c1 FROM (VALUES (3, 4), (5, 6)) AS tvc(c1, c2);");

  // CAST AS JSON
  checkValid("mariadb-cast-as-json", maria, none,
             R"SQL(SELECT CAST('{"a":1}' AS JSON), CAST(NULL AS JSON);)SQL");

  // DROP TEMPORARY SEQUENCE
  checkValid("mariadb-drop-temporary-sequence", maria, none,
             "DROP TEMPORARY SEQUENCE IF EXISTS ss1, ss2;");
  checkInvalid("mariadb-drop-temporary-view-rejected", maria, none,
               "DROP TEMPORARY VIEW v1;");

  // PROCEDURE ANALYSE()
  checkValid("mariadb-procedure-analyse", maria, none,
             "SELECT COUNT(*) FROM t1 PROCEDURE ANALYSE(10, 2000);");

  // MariaDB Oracle mode delegation
  checkValid("mariadb-oracle-explain-extended", maria, mariaOra,
             "EXPLAIN EXTENDED SELECT 1 FROM DUAL;");
  checkValid("mariadb-oracle-drop-event", maria, mariaOra,
             "DROP EVENT ev;");
  checkValid("mariadb-oracle-create-user", maria, mariaOra,
             "CREATE USER u1@localhost IDENTIFIED BY 'secret';");

  if (gFailures != 0) {
    std::cerr << gFailures << " MariaDB deep syntax test(s) failed\n";
    return 1;
  }
  return 0;
}
