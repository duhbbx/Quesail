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
  // 1. TiDB native syntax
  checkSyntax("tidb create view with algorithm definer security", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE OR REPLACE ALGORITHM = MERGE DEFINER = 'root' SQL SECURITY DEFINER "
              "VIEW v AS (SELECT * FROM t);");
  checkSyntax("tidb create sequence", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE SEQUENCE IF NOT EXISTS seq INCREMENT 1 START WITH 0 "
              "MINVALUE -2 MAXVALUE 1000 CACHE = 10 NOCYCLE;");
  checkSyntax("tidb create index pre_split_regions between", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE INDEX idx ON t (a, b) PRE_SPLIT_REGIONS = (BETWEEN (1, 'a') AND (2, 'b') REGIONS 4);");
  checkSyntax("tidb create index pre_split_regions auto", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE INDEX idx2 ON t (a, b) PRE_SPLIT_REGIONS AUTO;");
  checkSyntax("tidb alter database tiflash replica", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER DATABASE t SET TIFLASH REPLICA 1 LOCATION LABELS 'a', 'b';");
  checkSyntax("tidb vector type", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE tv (a VECTOR<FLOAT>, b VECTOR<FLOAT>(128));");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");

  // 2. openGauss native syntax
  checkSyntax("opengauss collation for", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT COLLATION FOR ((SELECT b FROM collate_test1 LIMIT 1));");
  checkSyntax("opengauss unique constraint desc asc", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_unique (f1 INTEGER, f2 INTEGER, f3 INTEGER, "
              "UNIQUE(f1 DESC, f2 ASC, f3));");
  checkSyntax("opengauss primary key constraint desc asc", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_primary (f1 INTEGER, f2 INTEGER, "
              "CONSTRAINT con_t_pri PRIMARY KEY(f1 DESC, f2 ASC));");
  checkSyntax("opengauss alter table rename partition", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE t RENAME PARTITION FOR ('a') TO p1_1;");
  checkSyntax("opengauss set user var", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SET @v = 1;");

  // 3. SQLite native syntax
  checkSyntax("sqlite generate_series table function", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT * FROM GENERATE_SERIES(5, 1 + 1, -1);");
  checkSyntax("sqlite pragma_table_info table function", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT * FROM PRAGMA_TABLE_INFO('users') AS ti;");
  checkSyntax("sqlite update set double equals", sql::Dialect::SQLite, sql::SqlExtension::None,
              "UPDATE t SET a == 1, b == 2;");
  checkRejected("sqlite pragma parameter rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info(?);");

  // 4. IBM Db2 native syntax
  checkSyntax("db2 index collect detailed statistics", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX idx2 ON tab1 (col2) COLLECT DETAILED STATISTICS;");
  checkSyntax("db2 index collect sampled detailed statistics", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX idx3 ON tab1 (col3) COLLECT SAMPLED DETAILED STATISTICS;");
  checkSyntax("db2 index include allow reverse compress", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX idx4 ON tab1 (col1) INCLUDE (col2) ALLOW REVERSE SCANS COMPRESS YES;");
  checkSyntax("db2 index business_time without overlaps", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE UNIQUE INDEX time_idx ON mynumberdata (a, BUSINESS_TIME WITHOUT OVERLAPS);");
  checkSyntax("db2 index random key", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX job_idx ON employee (workdept, job DESC, name RANDOM);");
  checkSyntax("db2 insert unparenthesized values multi", sql::Dialect::Db2, sql::SqlExtension::None,
              "INSERT INTO my_tab_dflt VALUES DEFAULT, NULL, 1;");
  checkSyntax("db2 insert unparenthesized values single", sql::Dialect::Db2, sql::SqlExtension::None,
              "INSERT INTO my_tab_dflt VALUES DEFAULT;");

  // 5. CockroachDB native syntax
  checkSyntax("cockroach create drop user role", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE USER testuser2; CREATE ROLE testrole1; DROP USER testuser2;");
  checkSyntax("cockroach create drop type", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TYPE comp_enumop AS (a INT, b TEXT); DROP TYPE cs1.comp_t2;");
  checkSyntax("cockroach distinct on", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT DISTINCT ON (b) b FROM abc;");
  checkSyntax("cockroach alter table experimental_relocate", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE kw EXPERIMENTAL_RELOCATE VALUES (ARRAY[2], 1);");
  checkSyntax("cockroach alter view owner to", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER VIEW vx OWNER TO testuser2; ALTER MATERIALIZED VIEW mvx OWNER TO testuser2;");
  checkSyntax("cockroach computed column as stored", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE a (a INT AS (((1, 'hi')::t).a) STORED);");

  // 6. Dameng LOCK TABLE intent modes & GRANT/REVOKE CREATE FUNCTION/TYPE rejection
  checkSyntax("dameng lock table intent exclusive nowait", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "LOCK TABLE DM_BIZ.T_ORDER IN INTENT EXCLUSIVE MODE NOWAIT;");
  checkSyntax("dameng lock table intent share", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "LOCK TABLE DM_BIZ.T_ORDER IN INTENT SHARE MODE;");
  checkSyntax("dameng lock table share intent exclusive", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "LOCK TABLE DM_BIZ.T_ORDER IN SHARE INTENT EXCLUSIVE MODE WAIT 5;");
  checkRejected("oracle rejects dameng intent exclusive lock", sql::Dialect::Oracle, sql::SqlExtension::None,
                "LOCK TABLE DM_BIZ.T_ORDER IN INTENT EXCLUSIVE MODE NOWAIT;");
  checkRejected("dameng rejects grant create function", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "GRANT CREATE FUNCTION TO DM_DEMO;");
  checkRejected("dameng rejects grant create any function", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "GRANT CREATE ANY FUNCTION TO DM_DEMO;");
  checkRejected("dameng rejects grant create type", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "GRANT CREATE TYPE TO DM_DEMO;");
  checkRejected("dameng rejects grant create any type", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "GRANT CREATE ANY TYPE TO DM_DEMO;");
  checkRejected("dameng rejects revoke create function", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
                "REVOKE CREATE FUNCTION FROM DM_DEMO;");
  checkSyntax("dameng allows grant create procedure", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "GRANT CREATE PROCEDURE TO DM_DEMO;");
  checkSyntax("dameng allows grant create package", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "GRANT CREATE PACKAGE TO DM_DEMO;");
  checkSyntax("dameng allows grant execute on function", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "GRANT EXECUTE ON FUNCTION fn_demo TO DM_DEMO;");
  checkSyntax("oracle allows grant create type", sql::Dialect::Oracle, sql::SqlExtension::None,
              "GRANT CREATE TYPE TO u1;");
  {
    sql::LanguageOptions opts;
    opts.extension = sql::SqlExtension::Dameng;
    const auto res = sql::compile(
        sql::Dialect::Oracle, "LOCK TABLE DM_BIZ.T_ORDER IN INTENT EXCLUSIVE MODE NOWAIT;", opts);
    if (!res->ok()) fail("dameng lock table compile ok", formatDiags(res->diagnostics));
    const auto gen = sql::generateSql(res->model, res->model.sourceProfile());
    if (!gen.ok() || gen.sql.find("INTENT EXCLUSIVE MODE NOWAIT") == std::string::npos)
      fail("dameng lock table round-trip format", "got: " + gen.sql + formatDiags(gen.diagnostics));
  }

  if (gFailures > 0) {
    std::cerr << "Wave 53 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 53 tests PASSED\n";
  return 0;
}
