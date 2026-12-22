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
  // 1. openGauss (Wave 59)
  checkSyntax("opengauss cume_dist within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CUME_DIST(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS LAST, commission_pct) FROM employees;");
  checkSyntax("opengauss rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT RANK(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS LAST, commission_pct) FROM employees;");
  checkSyntax("opengauss percent_rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT PERCENT_RANK(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS FIRST, commission_pct) FROM employees;");
  checkSyntax("opengauss dense_rank within group", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT DENSE_RANK(15500, .05) WITHIN GROUP (ORDER BY salary ASC NULLS FIRST, commission_pct) FROM employees;");
  checkSyntax("opengauss collate on blob", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CAST('DEADBEEF' AS blob) COLLATE utf8mb4_general_ci AS result;");
  checkSyntax("opengauss alter table column list with storage_type", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "ALTER TABLE t1(f1 int null, f2 varchar(20) not null, f3 timestamp) WITH (storage_type = ustore);");
  checkSyntax("opengauss xmlelement", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT XMLELEMENT(NAME emp, XMLATTRIBUTES(e.id AS id), e.name) FROM emp e;");
  checkSyntax("opengauss cast format without comma", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
              "SELECT CAST('Jan 15, 1989, 11:00 A.M.' AS DATE 'Mon dd, YYYY, HH:MI A.M.');");

  // 2. TiDB (Wave 59)
  checkSyntax("tidb sql_tsi interval units", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT DATE_ADD('2021-11-11 10:10:10', INTERVAL 1 SQL_TSI_YEAR), "
              "DATE_ADD('2021-11-11 10:10:10', INTERVAL 1 SQL_TSI_QUARTER);");
  checkSyntax("tidb alter table auto_random_base and pre_split_regions", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER TABLE t AUTO_INCREMENT 30, FORCE AUTO_RANDOM_BASE = 40; "
              "ALTER TABLE t ADD INDEX (a) PRE_SPLIT_REGIONS = 4;");
  checkSyntax("tidb create table as row start/end", sql::Dialect::TiDB, sql::SqlExtension::None,
              "CREATE TABLE t (a TIMESTAMP(6) AS ROW START, b TIMESTAMP(6) AS ROW END);");
  checkSyntax("tidb materialized view ddl and show", sql::Dialect::TiDB, sql::SqlExtension::None,
              "ALTER MATERIALIZED VIEW mv REFRESH; SHOW HISTOGRAMS_IN_FLIGHT; SHOW MATERIALIZED VIEW LOG ON test.t;");
  checkSyntax("tidb select low_priority", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT LOW_PRIORITY * FROM t;");
  checkSyntax("tidb next value for sequence", sql::Dialect::TiDB, sql::SqlExtension::None,
              "SELECT NEXT VALUE FOR seq1;");

  // 3. CockroachDB (Wave 59)
  checkSyntax("cockroach alter tenant", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TENANT [10] GRANT CAPABILITY can_admin_relocate_range=true;");
  checkSyntax("cockroach fetch cursor", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "FETCH 1 FROM a;");
  checkSyntax("cockroach alter table partition by and unique without index", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER TABLE t3 PARTITION BY LIST (x) (PARTITION p1 VALUES IN (1), PARTITION p2 VALUES IN (2)); "
              "ALTER TABLE t2 ADD CONSTRAINT unique_i UNIQUE WITHOUT INDEX (i);");
  checkSyntax("cockroach alter index partition by", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "ALTER INDEX sec PARTITION BY LIST (y) (PARTITION p3 VALUES IN (3));");
  checkSyntax("cockroach column not visible", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "CREATE TABLE t (pk INT PRIMARY KEY, hidden INT NOT VISIBLE);");
  checkSyntax("cockroach is of type predicate", sql::Dialect::PostgreSQL, sql::SqlExtension::CockroachDb,
              "SELECT ('hello'::TEXT IS OF (TEXT, VARCHAR));");

  // 4. SQLite (Wave 59)
  checkSyntax("sqlite over partition contextual ident", sql::Dialect::SQLite, sql::SqlExtension::None,
              "SELECT f() OVER partition FROM t WINDOW partition AS ();");
  checkSyntax("sqlite trigger raise abort", sql::Dialect::SQLite, sql::SqlExtension::None,
              "CREATE TRIGGER trg_before_update BEFORE UPDATE ON products FOR EACH ROW "
              "WHEN NEW.price < 0 BEGIN SELECT RAISE(ABORT, 'Price cannot be negative'); END;");

  // 5. Negative regressions
  checkRejected("tidb rejects call", sql::Dialect::TiDB, sql::SqlExtension::None,
                "CALL p();");
  checkRejected("postgresql bare rank requires over", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                "SELECT RANK() FROM t;");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 59 check(s) failed.\n";
    return 1;
  }
  std::cout << "All Wave 59 checks passed.\n";
  return 0;
}
