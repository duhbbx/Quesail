// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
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

void checkRejected(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                   const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (res->ok()) fail(name, "expected rejection, but query succeeded");
}

} // namespace

int main() {
  // 1. TiDB (Wave 61)
  checkSyntax("tidb row tuple comparison", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT ROW(1, 1) > ROW(1, 1), ROW(ROW(1, 2), 3);");
  checkSyntax("tidb values row set operand", sql::Dialect::TiDB, sql::SqlExtension::None,
              "TABLE t INTERSECT VALUES ROW(1, 2), ROW(3, 4);");
  checkSyntax("tidb insert values row alias", sql::Dialect::TiDB, sql::SqlExtension::None,
              "INSERT INTO t VALUES (1, 2) AS new(a, b);");
  checkSyntax("tidb high_priority dml modifiers", sql::Dialect::TiDB, sql::SqlExtension::None,
              "REPLACE HIGH_PRIORITY INTO t VALUES (1); "
              "DELETE HIGH_PRIORITY FROM t WHERE a = 2; "
              "UPDATE HIGH_PRIORITY t SET a = 2;");
  checkSyntax("tidb fetch first/next rows only", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM t FETCH FIRST ROW ONLY; "
              "SELECT * FROM t FETCH NEXT 5 ROWS ONLY;");
  checkSyntax("tidb alter table secondary load/unload", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ALGORITHM = DEFAULT, SECONDARY_LOAD; "
              "ALTER TABLE t SECONDARY_UNLOAD;");
  checkSyntax("tidb alter table partition attributes", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t PARTITION p ATTRIBUTES = 'str1,str2';");
  checkSyntax("tidb alter table check enforced", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ALTER CHECK c NOT ENFORCED;");
  checkSyntax("tidb alter table add partition no_write_to_binlog", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ADD PARTITION NO_WRITE_TO_BINLOG (PARTITION p0 VALUES IN (DEFAULT));");
  checkSyntax("tidb create table pk using btree nonclustered", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT, PRIMARY KEY (a) USING BTREE NONCLUSTERED);");
  checkSyntax("tidb create table index type using btree", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT, INDEX type USING BTREE (a));");
  checkSyntax("tidb create table national varchar", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a NATIONAL VARCHAR(20));");
  checkSyntax("tidb create table year unsigned zerofill", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (y YEAR(4) UNSIGNED ZEROFILL);");
  checkSyntax("tidb create table stats_auto_recalc and encryption", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) STATS_AUTO_RECALC = 1, STATS_SAMPLE_PAGES = 25, ENCRYPTION = 'N';");
  checkSyntax("tidb create table replace as select", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE a REPLACE AS SELECT 1;");
  checkSyntax("tidb create/drop index algorithm lock", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE INDEX idx ON t (a) ALGORITHM = INPLACE LOCK = EXCLUSIVE; "
              "DROP INDEX idx ON t ALGORITHM = INPLACE LOCK = EXCLUSIVE;");
  checkSyntax("tidb alter sequence", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER SEQUENCE seq START WITH 3 RESTART WITH 5;");
  checkSyntax("tidb alter database read only", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER DATABASE test READ ONLY = 1;");
  checkSyntax("tidb show create placement policy and session_states", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW CREATE PLACEMENT POLICY p; SHOW SESSION_STATES;");
  checkSyntax("tidb set config", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SET CONFIG '127.0.0.1:3306' key = 'val';");

  // 2. SQLite (Wave 61)
  checkSyntax("sqlite bare type column identifier", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT MAX(share) FROM performance WHERE type != \"live final\";");
  checkSyntax("sqlite parenthesized values scalar subquery", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT (VALUES(1),(2),(3));");
  checkSyntax("sqlite join keyword as alias after as", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1 FROM table_name AS NATURAL;");
  checkSyntax("sqlite percentile_cont within group", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT percentile_cont(0.5) WITHIN GROUP (ORDER BY x) FROM t;");
  checkSyntax("sqlite update from returning order by limit", sql::Dialect::SQLite, sql::SqlExtension::None,
              "UPDATE t1 SET b = b + y FROM t2 WHERE t2.x = t1.a RETURNING t1.b ORDER BY c LIMIT 10;");

  // 3. Negative regressions
  checkRejected("tidb call still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL sp_demo(1);");
  checkRejected("tidb point column still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CREATE TABLE t (g POINT NOT NULL);");
  checkRejected("tidb fulltext index still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CREATE FULLTEXT INDEX fi ON t (c);");
  checkRejected("tidb spatial index still rejected", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CREATE SPATIAL INDEX si ON t (g);");
  checkRejected("sqlite pragma bind param still rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info = ?;");
  checkRejected("sqlite empty in element still rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "SELECT * FROM t1 WHERE a IN (,);");
  checkRejected("postgres bare rank still rejected", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");

  if (gFailures == 0) {
    std::cout << "ALL WAVE 61 CHECKS PASSED\n";
    return 0;
  }
  return 1;
}
