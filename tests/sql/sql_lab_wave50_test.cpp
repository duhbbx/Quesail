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
  checkSyntax("tidb create table split regions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (id BIGINT, INDEX idx(id)) "
              "SPLIT BETWEEN (0) AND (1000000) REGIONS 4 "
              "SPLIT INDEX idx BETWEEN (0) AND (1000000) REGIONS 2;");
  checkSyntax("tidb alter table split between", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t SPLIT BETWEEN (0) AND (1000000) REGIONS 3;");
  checkSyntax("tidb alter table affinity policy", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ALGORITHM=DEFAULT AFFINITY_POLICY='fixed';");
  checkSyntax("tidb explain explore select", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN EXPLORE SELECT * FROM t WHERE id = 1;");
  checkSyntax("tidb explain explore replayer", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN EXPLORE REPLAYER '/tmp/replayer.zip';");
  checkSyntax("tidb show traffic jobs", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW TRAFFIC JOBS;");
  checkSyntax("tidb show placement", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW PLACEMENT;");
  checkSyntax("tidb show stats_meta", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW STATS_META;");
  checkSyntax("tidb show bindings", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW GLOBAL BINDINGS;");
  checkSyntax("tidb show table regions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW TABLE db1.t REGIONS;");
  checkSyntax("tidb create placement policy", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE PLACEMENT POLICY p PRIMARY_REGION='us-east-1' REGIONS='us-east-1,us-west-1';");
  checkSyntax("tidb window alias first", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT FIRST_VALUE(year) OVER (w ORDER BY year) AS first "
              "FROM sales WINDOW w AS (PARTITION BY country);");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");
  checkRejected("tidb rejects trigger", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CREATE TRIGGER tr BEFORE INSERT ON t FOR EACH ROW SET NEW.id = 1;");
  checkRejected("tidb rejects flashback cluster", sql::Dialect::TiDB, sql::SqlExtension::None,
                "FLASHBACK CLUSTER TO TSO 1;");

  // 2. openGauss native syntax
  checkSyntax("opengauss distribute by hash", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE t1 (id1 INT, id2 INT, data TEXT, PRIMARY KEY(id1, id2)) "
              "DISTRIBUTE BY HASH(id2);");
  checkSyntax("opengauss distribute by replication to group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE t2 (id INT) DISTRIBUTE BY REPLICATION TO GROUP g1;");
  checkSyntax("opengauss create table like", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_1 (LIKE test INCLUDING DEFAULTS);");
  checkSyntax("opengauss create publication", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE PUBLICATION pub1 FOR ALL TABLES;");
  checkSyntax("opengauss alter publication", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER PUBLICATION pub1 ADD TABLE t1;");
  checkSyntax("opengauss drop subscription", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "DROP SUBSCRIPTION IF EXISTS sub1;");
  checkSyntax("opengauss set session authorization password", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SET SESSION AUTHORIZATION normalrole_user_001 PASSWORD 'Gauss@123';");
  checkSyntax("opengauss text comparison operators", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT 'a' ~>~ 'b', 'a' ~>=~ 'b', 'a' ~<~ 'b', 'a' ~<=~ 'b';");

  // 3. SQLite native syntax
  checkSyntax("sqlite without rowid", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE t (a INTEGER PRIMARY KEY) WITHOUT ROWID;");
  checkSyntax("sqlite strict without rowid", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE t (a INTEGER PRIMARY KEY, b TEXT) STRICT, WITHOUT ROWID;");
  checkSyntax("sqlite glob function", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT GLOB('*y*', 'xyz');");
  checkSyntax("sqlite numeric underscore", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT 1_000_000 AS x;");
  checkSyntax("sqlite delete limit", sql::Dialect::SQLite, sql::SqlExtension::None,
              "DELETE FROM foo LIMIT 99;");
  checkSyntax("sqlite delete order by limit offset", sql::Dialect::SQLite, sql::SqlExtension::None,
              "DELETE FROM foo ORDER BY id LIMIT 10 OFFSET 5;");
  checkSyntax("sqlite update order by limit", sql::Dialect::SQLite, sql::SqlExtension::None,
              "UPDATE foo SET a = 1 ORDER BY id LIMIT 5;");
  checkRejected("sqlite pragma parameter rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "PRAGMA table_info(?);");
  checkRejected("sqlite prefix glob rejected", sql::Dialect::SQLite, sql::SqlExtension::None,
                "SELECT GLOB 'item_*';");

  // 4. IBM Db2 native syntax
  checkSyntax("db2 create sequence options", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE SEQUENCE s1 AS BIGINT START WITH 1 INCREMENT BY 1 "
              "NOMINVALUE NOMAXVALUE NOCYCLE NOCACHE NOORDER;");
  checkSyntax("db2 alter sequence restart", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER SEQUENCE s1 RESTART WITH 100 ORDER NO CACHE;");
  checkSyntax("db2 call without parens", sql::Dialect::Db2, sql::SqlExtension::None,
              "CALL DO_THE_THING;");
  checkSyntax("db2 create public synonym", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE PUBLIC SYNONYM syn1 FOR s.t1;");
  checkSyntax("db2 drop synonym", sql::Dialect::Db2, sql::SqlExtension::None,
              "DROP SYNONYM syn1;");
  checkSyntax("db2 declare global temp table", sql::Dialect::Db2, sql::SqlExtension::None,
              "DECLARE GLOBAL TEMPORARY TABLE session.tmp1 (id INT);");
  checkSyntax("db2 runstats", sql::Dialect::Db2, sql::SqlExtension::None,
              "RUNSTATS ON TABLE s.t1;");
  checkSyntax("db2 reorg table", sql::Dialect::Db2, sql::SqlExtension::None,
              "REORG TABLE s.t1;");

  // 5. CockroachDB native syntax
  checkSyntax("cockroach set search_path", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SET search_path = public;");
  checkSyntax("cockroach set testing_optimizer", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SET testing_optimizer_random_seed = 0;");
  checkSyntax("cockroach reset all", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "RESET ALL;");
  checkSyntax("cockroach show columns", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SHOW COLUMNS FROM geo_table;");
  checkSyntax("cockroach show tables", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SHOW TABLES;");
  checkSyntax("cockroach show ranges", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SHOW RANGES FROM TABLE t;");
  checkSyntax("cockroach show jobs", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SHOW JOBS;");
  checkSyntax("cockroach prepare execute deallocate", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "PREPARE p1 (INT) AS SELECT $1; EXECUTE p1(1); DEALLOCATE p1;");
  checkSyntax("cockroach create table inline index family locality", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE t (id INT PRIMARY KEY, v JSONB, "
              "INDEX idx_id (id), INVERTED INDEX idx_v (v), FAMILY f1 (id, v)) "
              "LOCALITY GLOBAL;");
  checkSyntax("cockroach alter table configure zone", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE t CONFIGURE ZONE USING num_replicas = 5;");
  checkSyntax("cockroach set transaction as of system time", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SET TRANSACTION AS OF SYSTEM TIME '-10s';");

  if (gFailures > 0) {
    std::cerr << "Wave 50 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 50 tests PASSED\n";
  return 0;
}
