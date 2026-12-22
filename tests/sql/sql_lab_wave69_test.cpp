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

void checkUnsupported(std::string_view name, sql::Dialect dialect, sql::SqlExtension ext,
                      const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  bool found = false;
  for (const auto &d : res->diagnostics)
    if (d.code == sql::DiagnosticCode::UnsupportedSyntax) found = true;
  if (!found) fail(name, "expected UnsupportedSyntax:" + formatDiags(res->diagnostics));
}

} // namespace

int main() {
  // Foundation regression guards (fixed from Waves 54-67)
  {
    sql::LanguageOptions rs;
    rs.extension = sql::SqlExtension::Redshift;
    const auto res = sql::compile(
        sql::Dialect::PostgreSQL,
        "CREATE TABLE orders (id BIGINT) BACKUP NO DISTSTYLE KEY DISTKEY (id) INTERLEAVED SORTKEY (id) ENCODE AUTO;",
        rs);
    if (!res->ok() || !res->model.at(0).ddl || !res->model.at(0).ddl->redshiftLayout)
      fail("foundation redshift encode auto", "expected native redshiftLayout");
  }
  {
    sql::LanguageOptions h2Opts;
    h2Opts.describeQueryOutput = true;
    const auto res = sql::compile(sql::Dialect::H2, "CALL TABLE(V INTEGER=ROW(1,2))", h2Opts);
    if (!res->ok() || !res->queryOutput)
      fail("foundation h2 call table", "expected native queryOutput");
  }
  {
    const auto res = sql::compile(sql::Dialect::H2, "EXPLAIN PLAN FOR VALUES (17, 18)");
    if (!res->ok() || res->model.front().kind != sql::StatementKind::Explain)
      fail("foundation h2 explain plan for", "expected native Explain statement");
  }
  checkUnsupported(
      "foundation doris rejects starrocks refresh async mv",
      sql::Dialect::MySQL, sql::SqlExtension::Doris,
      "CREATE MATERIALIZED VIEW app.day_view PARTITION BY date_trunc('month', sold_at) "
      "DISTRIBUTED BY RANDOM BUCKETS 8 REFRESH ASYNC AS SELECT sold_at FROM app.orders WHERE total > 0;");

  // 1. BigQuery (Wave 69)
  checkSyntax("bigquery full outer union mismatched cols", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS foo FULL OUTER UNION ALL SELECT 3 AS foo, 4 AS bar");
  checkSyntax("bigquery pipe syntax", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT 1 AS x, 2 AS y |> AS t |> RENAME y AS ry |> SELECT *, t.y AS ty");
  checkSyntax("bigquery create table clone", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "CREATE TABLE mydataset.newtable_clone CLONE mydataset.sourcetable");
  checkSyntax("bigquery contextual input/output/zone", sql::Dialect::GoogleSql, sql::SqlExtension::BigQuery,
              "SELECT input, output, zone FROM t");

  // 2. H2 (Wave 69)
  checkSyntax("h2 standard trim", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT TRIM(' ' FROM ' abc ') FROM dual");
  checkSyntax("h2 empty select qualify", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT QUALIFY FALSE");
  checkSyntax("h2 nested right-left join", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT * FROM T1 RIGHT JOIN T2 LEFT JOIN T3 ON T2.C2 = T3.C3 ON T1.C1 = T2.C2");
  checkSyntax("h2 contextual do/dec", sql::Dialect::H2, sql::SqlExtension::None,
              "INSERT INTO T_1 (ch, dec, do) VALUES ('name', 10.23, 0)");
  checkSyntax("h2 @var user variable", sql::Dialect::H2, sql::SqlExtension::None,
              "SELECT @n := CASE WHEN x = 1 THEN 1 ELSE @n * x END AS f FROM SYSTEM_RANGE(1, 4)");

  // 3. Snowflake (Wave 69)
  checkSyntax("snowflake cross directed join", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT * FROM t CROSS DIRECTED JOIN u");
  checkSyntax("snowflake rlike operator", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT a FROM t WHERE NOT (a IN (1, 2) OR b RLIKE '^x')");
  checkSyntax("snowflake contextual operator", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "SELECT f.value::VARCHAR AS operator FROM t");
  checkSyntax("snowflake create table comment before cols", sql::Dialect::Snowflake, sql::SqlExtension::None,
              "CREATE TABLE tc1 COMMENT = '' (i INT)");

  // 4. Doris (Wave 69)
  checkSyntax("doris begin with label", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "BEGIN WITH LABEL load_1");
  checkSyntax("doris set password", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SET PASSWORD FOR 'jack'@'domain' = PASSWORD('123456')");
  checkSyntax("doris show builtin functions", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "SHOW BUILTIN FUNCTIONS IN testDb LIKE 'year%'");
  checkSyntax("doris create aggregate function", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE AGGREGATE FUNCTION simple_sum(INT) RETURNS INT PROPERTIES ('file'='a.jar')");
  checkSyntax("doris create table like with rollup", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "CREATE TABLE t_new LIKE t_old WITH ROLLUP (r1)");
  checkSyntax("doris alter table algorithm", sql::Dialect::MySQL, sql::SqlExtension::Doris,
              "ALTER TABLE t_order ADD COLUMN c INT, ALGORITHM=INPLACE");

  // 5. Databricks SQL (Wave 69)
  checkSyntax("databricks contextual schema", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "SELECT LAG(test) OVER (ORDER BY test) FROM schema.test_table");
  checkSyntax("databricks map collate", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE foo (m MAP<STRING, STRING COLLATE UTF8_BINARY>)");
  checkSyntax("databricks array collate", sql::Dialect::SparkSql, sql::SqlExtension::DatabricksSql,
              "CREATE TABLE foo (a ARRAY<STRING COLLATE UTF8_BINARY>)");

  // 6. Flink (Wave 69)
  checkSyntax("flink values cross join unnest", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT * FROM (VALUES ('order_1')) CROSS JOIN UNNEST(ARRAY['a', 'b']) WITH ORDINALITY AS t(p, i)");
  checkSyntax("flink json_arrayagg", sql::Dialect::Flink, sql::SqlExtension::None,
              "SELECT JSON_ARRAYAGG(x) FROM t");

  // 7. Trino (Wave 69)
  checkSyntax("trino table sequence match_recognize", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT * FROM TABLE(SEQUENCE(start => 1, stop => 3)) MATCH_RECOGNIZE (ORDER BY sequential_number MEASURES COUNT(*) AS n PATTERN (A+) DEFINE A AS sequential_number > 0) m");
  checkSyntax("trino cross join lateral subquery", sql::Dialect::Trino, sql::SqlExtension::None,
              "SELECT name, x FROM nation CROSS JOIN LATERAL (SELECT name || '!' AS x)");
  checkSyntax("trino contextual zone and default", sql::Dialect::Trino, sql::SqlExtension::None,
              "SHOW CREATE FUNCTION example.default.meaning_of_life");

  // 8. Redshift (Wave 69)
  checkSyntax("redshift super array path", sql::Dialect::PostgreSQL, sql::SqlExtension::Redshift,
              "SELECT * FROM src[0].a AS a");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 69 check(s) failed.\n";
    return 1;
  }
  std::cout << "Wave 69 regression checks passed.\n";
  return 0;
}
