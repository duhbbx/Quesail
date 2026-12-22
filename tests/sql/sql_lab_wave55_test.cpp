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
  // 1. TiDB native syntax (Wave 55)
  checkSyntax("tidb alter table repair partition", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t1 REPAIR PARTITION LOCAL ALL;");
  checkSyntax("tidb purge backup logs", sql::Dialect::TiDB, sql::SqlExtension::None,
              "PURGE BACKUP LOGS FROM 'noop://' UNTIL_TS='2012122304';");
  checkSyntax("tidb show backup logs status", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW BACKUP LOGS STATUS;");
  checkSyntax("tidb explain alter table", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN ALTER TABLE t1 ADD a VARCHAR(255);");
  checkSyntax("tidb explain sqldigest", sql::Dialect::TiDB, sql::SqlExtension::None,
              "EXPLAIN 'sqldigest';");
  checkSyntax("tidb feature comment affinity", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t /*T![affinity] AFFINITY = 'table'*/;");
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL affinity_policy();");

  // 2. openGauss native syntax (Wave 55)
  checkSyntax("opengauss primary key using btree expression", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_primary (f1 INT, f2 INT, CONSTRAINT con_t_pri PRIMARY KEY USING BTREE ((ABS(f1)) DESC, (f2 * 2 + 1) ASC));");
  checkSyntax("opengauss unnamed constraint unique", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_p_unique (f1 INT, f2 INT, CONSTRAINT UNIQUE (f1, f2));");
  checkSyntax("opengauss foreign key named index", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE TABLE test_fk (f21 INT, CONSTRAINT con_fk FOREIGN KEY f_idx (f21) REFERENCES test_pk (f11));");
  checkSyntax("opengauss create schema nested create", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE SCHEMA s1 CREATE TABLE t1 (a INT) CREATE VIEW v1 AS SELECT a FROM t1;");
  checkSyntax("opengauss polygon tilde operator", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT * FROM polygon_tbl WHERE f1 ~ '((1,1),(2,2),(2,1))'::POLYGON;");

  // 3. SQLite native syntax (Wave 55)
  checkSyntax("sqlite table unique on conflict", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE a (b, c, UNIQUE (b, c) ON CONFLICT ROLLBACK);");
  checkSyntax("sqlite table primary key on conflict", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TABLE a (b, c, CONSTRAINT pk PRIMARY KEY (b, c) ON CONFLICT REPLACE);");
  checkSyntax("sqlite match and some contextual identifiers", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT match, some FROM t;");

  // 4. IBM Db2 native syntax (Wave 55)
  checkSyntax("db2 alter table alter check enforced", sql::Dialect::Db2, sql::SqlExtension::None,
              "ALTER TABLE t ALTER CHECK ck NOT ENFORCED; ALTER TABLE t ALTER FOREIGN KEY fk ENFORCED;");
  checkSyntax("db2 create table distribute by replication", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE TABLE t (a INT) DISTRIBUTE BY REPLICATION;");
  checkSyntax("db2 create index not partitioned in tbsp", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE INDEX b_idx ON mydata (b) NOT PARTITIONED IN idx_tbsp;");
  checkSyntax("db2 create view with local check option", sql::Dialect::Db2, sql::SqlExtension::None,
              "CREATE VIEW s1.v6 AS SELECT c1 FROM s1.t1 WITH LOCAL CHECK OPTION;");
  checkSyntax("db2 listagg within group", sql::Dialect::Db2, sql::SqlExtension::None,
              "SELECT LISTAGG(a_col, ',') WITHIN GROUP (ORDER BY a_col) AS cols FROM t;");
  checkSyntax("db2 labeled duration", sql::Dialect::Db2, sql::SqlExtension::None,
              "SELECT * FROM tabx WHERE dt BETWEEN CURRENT_DATE - (DAYS(CURRENT_DATE) - 1) DAYS - 180 DAYS AND CURRENT_DATE;");

  // 5. CockroachDB native syntax (Wave 55)
  checkSyntax("cockroach with export into parquet", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "WITH cte AS (EXPORT INTO PARQUET 'nodelocal://1/export1/' FROM SELECT * FROM t) SELECT filename FROM cte;");
  checkSyntax("cockroach primary key mixed expressions", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE expr_tab (a INT, b INT, c STRING, PRIMARY KEY (a, (b + 100), LOWER(c)), FAMILY fam (a, b, c));");
  checkSyntax("cockroach primary key using hash", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE p_hash (c1 INT NOT NULL, c2 INT NOT NULL, PRIMARY KEY (c1, c2) USING HASH);");
  checkSyntax("cockroach column family and nameless create family", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE assign_at_create (a INT PRIMARY KEY FAMILY pri, b INT FAMILY foo, c INT CREATE FAMILY);");
  checkSyntax("cockroach create table partition by range", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE q (q INT PRIMARY KEY, r INT) PARTITION BY RANGE (q) (PARTITION q1 VALUES FROM (MINVALUE) TO (10));");
  checkSyntax("cockroach bracket explain with regex negated", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT * FROM [EXPLAIN INSERT INTO t (k) VALUES (1)] WHERE info !~ '(distribution|vectorized):.*';");

  if (gFailures > 0) {
    std::cerr << "Wave 55 tests failed: " << gFailures << " failure(s)\n";
    return 1;
  }
  std::cout << "Wave 55 tests PASSED\n";
  return 0;
}
