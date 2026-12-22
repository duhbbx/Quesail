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
  // 1. openGauss (Wave 58)
  checkSyntax("opengauss cume_dist within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CUME_DIST(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS LAST, commission_pct) FROM employees;");
  checkSyntax("opengauss rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT RANK(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS LAST, commission_pct) FROM employees;");
  checkSyntax("opengauss percent_rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT PERCENT_RANK(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS FIRST, commission_pct) FROM employees;");
  checkSyntax("opengauss dense_rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT DENSE_RANK(15500) WITHIN GROUP (ORDER BY salary DESC) FROM employees;");
  checkSyntax("opengauss listagg within group over", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT job, LISTAGG(bonus, ',') WITHIN GROUP (ORDER BY bonus) OVER (PARTITION BY job) AS bonus FROM emp;");
  checkSyntax("opengauss order by using operator", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT count(d) AS result FROM t_agg1 GROUP BY c ORDER BY count(d) USING < NULLS FIRST;");
  checkSyntax("opengauss alter table set without cluster", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE alter_type_cluster ALTER COLUMN c1 TYPE text, SET WITHOUT CLUSTER;");
  checkSyntax("opengauss alter table qualified rename", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE test1.name1 RENAME TO test2.name2;");
  checkSyntax("opengauss create and drop domain", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "CREATE DOMAIN d_pos AS INT CHECK (VALUE > 0); DROP DOMAIN d_pos;");

  // 2. TiDB (Wave 58)
  checkSyntax("tidb enable masking policy", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ENABLE MASKING POLICY p;");
  checkSyntax("tidb disable masking policy", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t DISABLE MASKING POLICY p;");
  checkSyntax("tidb add partition partitions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE employees ADD PARTITION PARTITIONS 2;");
  checkSyntax("tidb drop check", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE d_n.t_n DROP CHECK ident;");
  checkSyntax("tidb alter table add vector index", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t ADD VECTOR INDEX IF NOT EXISTS ((VEC_COSINE_DISTANCE(a))) "
              "ADD_COLUMNAR_REPLICA_ON_DEMAND USING HNSW COMMENT 'a';");
  checkSyntax("tidb create table vector index", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t(a INT, b VECTOR(3), VECTOR INDEX((VEC_COSINE_DISTANCE(b))) USING HNSW);");
  checkSyntax("tidb show binding_cache status", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW BINDING_CACHE STATUS;");
  checkSyntax("tidb show column_stats_usage", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW COLUMN_STATS_USAGE WHERE table_name = 't';");
  checkSyntax("tidb show table partition distributions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SHOW TABLE t1 PARTITION (p0, p1) DISTRIBUTIONS WHERE a = 1;");
  checkSyntax("tidb set resource group", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SET RESOURCE GROUP default;");

  // 3. CockroachDB (Wave 58)
  checkSyntax("cockroach create and drop domain", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE DOMAIN d_c AS INT NOT NULL CHECK (VALUE > 0); DROP DOMAIN d_c;");
  checkSyntax("cockroach create type if not exists", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TYPE IF NOT EXISTS table_ifne AS ENUM ('hi');");
  checkSyntax("cockroach explain drop provisioned roles", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "EXPLAIN (DISTSQL) DROP PROVISIONED ROLES WITH SOURCE = 'ldap:ldap.example.com' LIMIT 10;");
  checkSyntax("cockroach alter table inject statistics", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE greeting_stats INJECT STATISTICS '{}';");
  checkSyntax("cockroach column on update", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE t (a INT DEFAULT (1) ON UPDATE (2));");
  checkSyntax("cockroach delete order by limit returning", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "DELETE FROM u_a AS foo USING u_b AS bar WHERE bar.a > foo.c ORDER BY foo.a DESC LIMIT 3 RETURNING foo.*;");

  // 4. Negative regressions
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");
  checkRejected("postgresql bare rank requires over", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 58 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 58 checks passed.\n";
  return 0;
}
