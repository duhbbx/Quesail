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
  checkSyntax("tidb create statistics", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE STATISTICS stats1(cardinality) ON t(a,b,c);");
  checkSyntax("tidb drop statistics", sql::Dialect::TiDB, sql::SqlExtension::None,
              "DROP STATISTICS stats1;");
  checkSyntax("tidb analyze table", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ANALYZE TABLE t1;");
  checkSyntax("tidb analyze local table", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ANALYZE LOCAL TABLE t, t1;");
  checkSyntax("tidb analyze no_write_to_binlog", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ANALYZE NO_WRITE_TO_BINLOG TABLE t1;");
  checkSyntax("tidb backup database", sql::Dialect::TiDB, sql::SqlExtension::None,
              "BACKUP DATABASE * TO 'noop://' LAST_BACKUP = 1234567890;");
  checkSyntax("tidb restore point", sql::Dialect::TiDB, sql::SqlExtension::None,
              "RESTORE POINT FROM 'noop://log_backup' START_TS='20230101';");
  checkSyntax("tidb kill tidb query", sql::Dialect::TiDB, sql::SqlExtension::None,
              "KILL TIDB QUERY 23123;");
  checkSyntax("tidb set binding disabled", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SET BINDING DISABLED FOR SQL DIGEST '1';");
  checkSyntax("tidb show br job query", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW BR JOB QUERY 1234;");
  checkSyntax("tidb create table affinity", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) AFFINITY 'abcd';");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");

  // 2. openGauss native syntax
  checkSyntax("opengauss decode 4 args", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT DECODE(1, 1, 'a', 'b');");
  checkSyntax("opengauss decode multi args", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT DECODE(1, 1, c_int8, 2, c_int4, c_float4) FROM tb_test;");
  checkSyntax("opengauss decode 2 args pg compat", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT DECODE('6162', 'hex');");
  checkSyntax("opengauss explain num_nodes", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "EXPLAIN (NUM_NODES OFF, NODES OFF, COSTS OFF) SELECT 1;");
  checkSyntax("opengauss distance operator", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT * FROM circle_tbl2 ORDER BY f1 <-> '(5,5)'::point ASC;");

  // 3. SQLite native syntax
  checkSyntax("sqlite autoincrement", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE z (a INTEGER PRIMARY KEY AUTOINCREMENT);");
  checkSyntax("sqlite autoincrement references", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE store (store_id INTEGER PRIMARY KEY AUTOINCREMENT, "
              "mgr_id INTEGER NOT NULL UNIQUE REFERENCES staff ON UPDATE CASCADE);");
  checkSyntax("sqlite json arrow operator", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT a COLLATE NOCASE -> b + c FROM t;");
  checkSyntax("sqlite json double arrow operator", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT a ->> '$.k' FROM t;");
  checkSyntax("sqlite hex blob and integer", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT X'0a', 0x0a;");
  checkRejected("sqlite pragma parameter rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info(?);");

  // 4. IBM Db2 native syntax
  checkSyntax("db2 comment on table", sql::Dialect::Db2, sql::SqlExtension::None,
              "COMMENT ON TABLE s.t IS 'desc';");
  checkSyntax("db2 comment on xsrobject", sql::Dialect::Db2, sql::SqlExtension::None,
              "COMMENT ON XSROBJECT s.x IS 'comment';");
  checkSyntax("db2 grant select with grant option", sql::Dialect::Db2, sql::SqlExtension::None,
              "GRANT SELECT ON s.t TO USER u1 WITH GRANT OPTION;");
  checkSyntax("db2 generated identity and expr", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t_id (id INT GENERATED ALWAYS AS IDENTITY, "
              "doubled INT GENERATED ALWAYS AS (id * 2) NOT NULL);");
  checkSyntax("db2 blob clob lengths", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t_blob (id INT, payload BLOB(2000) NOT NULL, body CLOB(4000));");
  checkSyntax("db2 table options", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t_opts (id INT) IN ts INDEX IN ts2 LONG IN ts3 "
              "COMPRESS YES STATIC ORGANIZE BY ROW;");
  checkSyntax("db2 table partition by range", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t_part (id INT) PARTITION BY RANGE (id) "
              "(STARTING 1 ENDING 100, STARTING 101 ENDING MAXVALUE);");
  checkSyntax("db2 alter table activate not logged", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ACTIVATE NOT LOGGED INITIALLY WITH EMPTY TABLE;");
  checkSyntax("db2 alter column drop not null", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ALTER COLUMN b DROP NOT NULL;");
  checkSyntax("db2 alter column set not null", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ALTER COLUMN b SET NOT NULL;");
  checkSyntax("db2 alter column set increment by", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ALTER COLUMN id SET INCREMENT BY 2;");

  // 5. CockroachDB native syntax
  checkSyntax("cockroach json arrow operators", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT j->'a'->>'b' FROM t;");
  checkSyntax("cockroach json delete path operator", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT j #- ARRAY['a'] FROM t;");
  checkSyntax("cockroach grant all on table", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "GRANT ALL ON TABLE t TO testuser;");
  checkSyntax("cockroach alter table validate constraint", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE notvalid_child VALIDATE CONSTRAINT notvalid_fk;");
  checkSyntax("cockroach alter table set schema_locked", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE t SET (schema_locked = false);");
  checkSyntax("cockroach spatial geography geometry modifiers", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE geo_st_srid (id INT PRIMARY KEY, "
              "geog GEOGRAPHY(GEOMETRY), geom GEOMETRY(POINT, 4326));");

  if (gFailures > 0) {
    std::cerr << "Wave 51 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 51 tests PASSED\n";
  return 0;
}
