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
  // 1. TiDB native syntax (Wave 54)
  checkSyntax("tidb alter table split primary key", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t SPLIT PRIMARY KEY BETWEEN (0) AND (1000000) REGIONS 4;");
  checkSyntax("tidb alter table affinity", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t AFFINITY = 'table';");
  checkSyntax("tidb alter table discard partition tablespace", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t1 DISCARD PARTITION ALL TABLESPACE;");
  checkSyntax("tidb create table secondary_engine_attribute", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (id INT) SECONDARY_ENGINE_ATTRIBUTE='{\"key\":\"value\"}';");
  checkSyntax("tidb create index secondary_engine_attribute", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE INDEX i ON t (a) SECONDARY_ENGINE_ATTRIBUTE = '{}';");
  checkSyntax("tidb create table partition system_time", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a INT) PARTITION BY SYSTEM_TIME LIMIT 50000 (PARTITION x HISTORY, PARTITION y CURRENT);");
  checkSyntax("tidb create table partition list default", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (a INT) PARTITION BY LIST (a) (PARTITION x VALUES IN (DEFAULT, 10));");
  checkSyntax("tidb create table uuid and long varchar", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t1 (id UUID NOT NULL, c1 LONG VARCHAR, c2 LONG VARBINARY);");
  checkSyntax("tidb tablesample bernoulli", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT * FROM tbl TABLESAMPLE BERNOULLI (50);");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL affinity_policy();");

  // 2. openGauss native syntax (Wave 54)
  checkSyntax("opengauss unique constraint named index", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_unique (f1 INTEGER, f2 INTEGER, CONSTRAINT con_t_unique UNIQUE u_t_unique(f1, f2));");
  checkSyntax("opengauss unique constraint using btree", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_unique (f1 INTEGER, f2 INTEGER, CONSTRAINT con_t_unique UNIQUE USING BTREE (f1, f2));");
  checkSyntax("opengauss unique constraint expression", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_unique (f1 INT, f2 INT, UNIQUE ((ABS(f1)) DESC, (f2 * 2 + 1) ASC));");
  checkSyntax("opengauss create table with oids", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE ctltesta (a1 INT, a2 INT) WITH OIDS;");
  checkSyntax("opengauss create table typed as select", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE ttt3 (col INT) AS SELECT * FROM t_base;");
  checkSyntax("opengauss geometric operators", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT count(*) FROM kd_point_tbl WHERE p >^ '(5000, 4000)' AND p <^ '(1000, 2000)';");

  // 3. SQLite native syntax (Wave 54)
  checkSyntax("sqlite model contextual identifier", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT t1.model FROM car_names AS t1 ORDER BY t1.model LIMIT 1;");
  checkSyntax("sqlite column pk asc on conflict autoincrement", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE a (x INTEGER CONSTRAINT pk PRIMARY KEY ASC ON CONFLICT REPLACE AUTOINCREMENT);");
  checkSyntax("sqlite column not null and unique on conflict", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE a (x INTEGER NOT NULL ON CONFLICT ABORT UNIQUE ON CONFLICT ROLLBACK);");
  checkSyntax("sqlite like function call", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT LIKE('%y%', 'xyz', '');");
  checkSyntax("sqlite regexp operator", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT * FROM t WHERE a REGEXP 'x';");

  // 4. IBM Db2 native syntax (Wave 54)
  checkSyntax("db2 alter table locksize and log index build", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t LOCKSIZE TABLE; ALTER TABLE t LOG INDEX BUILD NULL;");
  checkSyntax("db2 alter table value compression and data capture", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ACTIVATE VALUE COMPRESSION; ALTER TABLE t DATA CAPTURE NONE INCLUDE LONGVAR COLUMNS;");
  checkSyntax("db2 alter table alter column set data type", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ALTER COLUMN b SET DATA TYPE BIGINT;");
  checkSyntax("db2 alter table drop column restrict cascade", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t DROP COLUMN b RESTRICT; ALTER TABLE t DROP COLUMN c CASCADE;");
  checkSyntax("db2 create table with restrict on drop and ccsid", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) CCSID 1208 WITH RESTRICT ON DROP;");
  checkSyntax("db2 create table value compression and options", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) VALUE COMPRESSION SECURITY POLICY p OPTIONS (remote_table 's.t');");
  checkSyntax("db2 create table identity nominvalue", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t_id (id INT GENERATED ALWAYS AS IDENTITY (NOMINVALUE NOMAXVALUE NOCYCLE NOCACHE NOORDER));");
  checkSyntax("db2 create view with row movement", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE VIEW s.v1 AS SELECT col1 FROM s.t1 WITH ROW MOVEMENT;");
  checkSyntax("db2 call with named arguments", sql::Dialect::Db2, sql::SqlExtension::None,
              "CALL UPDATE_ORDER(5000, NEW_STATUS => 'Shipped');");

  // 5. CockroachDB native syntax (Wave 54)
  checkSyntax("cockroach explain analyze execute", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "EXPLAIN ANALYZE EXECUTE p (33, 44);");
  checkSyntax("cockroach create external connection", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE EXTERNAL CONNECTION foo AS 'nodelocal://1/foo';");
  checkSyntax("cockroach alter primary key using columns", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE db.kv ALTER PRIMARY KEY USING COLUMNS (k);");
  checkSyntax("cockroach add column create if not exists family", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE abcd ADD COLUMN j INT CREATE IF NOT EXISTS FAMILY f_j;");
  checkSyntax("cockroach add constraint foreign key not valid", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE pet ADD CONSTRAINT fk_c FOREIGN KEY (id) REFERENCES person (id) NOT VALID;");
  checkSyntax("cockroach unique without index", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE uwi (p INT, CONSTRAINT u_p UNIQUE WITHOUT INDEX (p) WHERE p > 0);");
  checkSyntax("cockroach primary key expression", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE expr_tab (a INT, b INT, PRIMARY KEY ((a + b)), FAMILY fam (a, b));");
  checkSyntax("cockroach is nan and is not nan", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT 'nan'::FLOAT IS NAN, 'nan'::DECIMAL IS NOT NAN;");
  checkSyntax("cockroach foreign key match full", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE child (a INT, FOREIGN KEY (a) REFERENCES parent (a) MATCH FULL);");
  checkSyntax("cockroach ctas inline constraint", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE e (e PRIMARY KEY) AS SELECT 1;");

  if (gFailures > 0) {
    std::cerr << "Wave 54 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 54 tests PASSED\n";
  return 0;
}
