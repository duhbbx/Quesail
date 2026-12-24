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

  // Batch 3: MariaDB & MariaDB-Oracle compiler deepening
  checkValid("mariadb-oracle-compressed-col", maria, mariaOra,
             "CREATE TABLE t1 (a BLOB COMPRESSED, b VARCHAR(100) COMPRESSED BINARY);");
  checkValid("mariadb-oracle-system-time", maria, mariaOra,
             "SELECT * FROM t1 FOR SYSTEM_TIME ALL;");
  checkValid("mariadb-gis-within", maria, mariaOra,
             "SELECT WITHIN(POINT(1,1), POINT(1,1));");
  checkValid("mariadb-oracle-outer-join-plus", maria, mariaOra,
             "SELECT t1.a, t2.b FROM t1, t2 WHERE t1.a = t2.b(+);");
  checkValid("mariadb-oracle-derived-no-alias", maria, mariaOra,
             "SELECT * FROM (SELECT 1 FROM DUAL), (SELECT 2 FROM DUAL);");
  checkValid("mariadb-oracle-sqlcode-sqlerrm", maria, mariaOra,
             "SELECT SQLCODE, SQLERRM FROM DUAL;");
  checkValid("mariadb-oracle-seq-pseudo", maria, mariaOra,
             "SELECT s1.NEXTVAL, s1.CURRVAL FROM DUAL;");
  checkValid("mariadb-offset-rows-no-order", maria, none,
             "SELECT * FROM t1 OFFSET 2 ROWS;");
  checkValid("mariadb-truncate-nowait", maria, none,
             "TRUNCATE TABLE t1 NOWAIT;");
  checkValid("mariadb-oracle-truncate-reuse-storage", maria, mariaOra,
             "TRUNCATE TABLE t1 REUSE STORAGE;");
  checkValid("mariadb-fulltext-mediumtext", maria, none,
             "CREATE TABLE t1 (a MEDIUMTEXT, FULLTEXT KEY key1(a)) ENGINE=InnoDB;");

  // Batch 4: MariaDB 11.4-11.8 built-in functions & aggregate FETCH GROUP NEXT ROW
  checkValid("mariadb-builtin-vector-funcs", maria, none,
             "SELECT VEC_TOTEXT(VEC_FROMTEXT('[1,2,3]')), "
             "VEC_DISTANCE_COSINE(VEC_FROMTEXT('[1,0]'), VEC_FROMTEXT('[0,1]')), "
             "VEC_DISTANCE_EUCLIDEAN(VEC_FROMTEXT('[1,0]'), VEC_FROMTEXT('[0,1]'));");
  checkValid("mariadb-builtin-uuid-net-funcs", maria, none,
             "SELECT UUID_V4(), UUID_V7(), IS_UUID('00000000-0000-0000-0000-000000000000'), "
             "INET6_NTOA(INET6_ATON('::1')), INET4_NTOA(INET4_ATON('127.0.0.1')), IS_IPV6('::1');");
  checkValid("mariadb-builtin-json-str-dyn", maria, none,
             R"SQL(SELECT JSON_DETAILED('{"a":1}'), JSON_EQUALS('{"a":1}','{"a":1}'), SFORMAT('hi {}', 'world'), COLUMN_JSON(COLUMN_CREATE('k', 1));)SQL");

  if (gFailures != 0) {
    std::cerr << gFailures << " MariaDB deep syntax test(s) failed\n";
    return 1;
  }
  return 0;
}
