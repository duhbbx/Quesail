// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_render_spec.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace quesail::sql::compiler;

int failures = 0;

void expectEq(const std::string &actual, const std::string &expected, const char *label) {
  if (actual != expected) {
    std::cerr << "FAIL [" << label << "]: got \"" << actual
              << "\", expected \"" << expected << "\"\n";
    ++failures;
  }
}

void expectTrue(bool cond, const char *label) {
  if (!cond) {
    std::cerr << "FAIL [" << label << "]\n";
    ++failures;
  }
}

void testQuoting() {
  expectEq(dialectRenderSpec(Dialect::MySQL).quoteIdent("users"), "`users`", "mysql quote");
  expectEq(dialectRenderSpec(Dialect::MySQL).quoteIdent("a`b"), "`a``b`", "mysql escape");
  expectEq(dialectRenderSpec(Dialect::SQLServer).quoteIdent("users"), "[users]", "mssql quote");
  expectEq(dialectRenderSpec(Dialect::SQLServer).quoteIdent("a]b"), "[a]]b]", "mssql escape");
  expectEq(dialectRenderSpec(Dialect::PostgreSQL).quoteIdent("users"), "\"users\"", "pg quote");
  expectEq(dialectRenderSpec(Dialect::PostgreSQL).quoteIdent("a\"b"), "\"a\"\"b\"", "pg escape");
  expectEq(dialectRenderSpec(Dialect::Oracle).quoteIdent("EMP"), "\"EMP\"", "oracle quote");
  expectEq(dialectRenderSpec(Dialect::SQLite).quoteIdent("items"), "\"items\"", "sqlite quote");
  expectEq(dialectRenderSpec(Dialect::Snowflake).quoteIdent("ORDERS"), "\"ORDERS\"", "snowflake quote");
  expectEq(dialectRenderSpec(Dialect::Trino).quoteIdent("events"), "\"events\"", "trino quote");

  expectEq(dialectRenderSpec(Dialect::MySQL).quoteQualified({"app", "users"}),
           "`app`.`users`", "mysql qualified");
  expectEq(dialectRenderSpec(Dialect::SQLServer).quoteQualified({"db", "dbo", "t]1"}),
           "[db].[dbo].[t]]1]", "mssql qualified");
  expectEq(dialectRenderSpec(Dialect::PostgreSQL).quoteQualified({"public", "orders"}),
           "\"public\".\"orders\"", "pg qualified");
  expectEq(dialectRenderSpec(Dialect::PostgreSQL).quoteQualified({}), "", "empty qualified");
}

void testPagination() {
  const auto &pg = dialectRenderSpec(Dialect::PostgreSQL);
  expectEq(pg.renderPagination(std::nullopt, std::nullopt), "", "pg empty page");
  expectEq(pg.renderPagination(10, std::nullopt), "LIMIT 10", "pg limit");
  expectEq(pg.renderPagination(10, 20), "LIMIT 10 OFFSET 20", "pg limit offset");
  expectEq(pg.renderPagination(std::nullopt, 5), "OFFSET 5", "pg offset only");

  const auto &mysql = dialectRenderSpec(Dialect::MySQL);
  expectEq(mysql.renderPagination(10, 20), "LIMIT 10 OFFSET 20", "mysql limit offset");
  expectEq(mysql.renderPagination(std::nullopt, 5),
           "LIMIT 18446744073709551615 OFFSET 5", "mysql offset only");

  const auto &sqlite = dialectRenderSpec(Dialect::SQLite);
  expectEq(sqlite.renderPagination(std::nullopt, 5), "LIMIT -1 OFFSET 5", "sqlite offset only");

  const auto &oracle = dialectRenderSpec(Dialect::Oracle);
  expectEq(oracle.renderPagination(10, std::nullopt), "FETCH NEXT 10 ROWS ONLY", "oracle limit");
  expectEq(oracle.renderPagination(10, 20), "OFFSET 20 ROWS FETCH NEXT 10 ROWS ONLY", "oracle limit offset");
  expectEq(oracle.renderPagination(std::nullopt, 5), "OFFSET 5 ROWS", "oracle offset only");

  const auto &dameng = dialectRenderSpec(DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  expectEq(dameng.renderPagination(15, 30), "OFFSET 30 ROWS FETCH NEXT 15 ROWS ONLY", "dameng limit offset");

  const auto &mssql = dialectRenderSpec(Dialect::SQLServer);
  expectEq(mssql.renderPagination(10, std::nullopt), "TOP (10)", "mssql top");
  expectEq(mssql.renderPagination(10, 0), "TOP (10)", "mssql top zero offset");
  expectEq(mssql.renderPagination(10, 20), "OFFSET 20 ROWS FETCH NEXT 10 ROWS ONLY", "mssql offset fetch");

  const auto &db2 = dialectRenderSpec(Dialect::Db2);
  expectEq(db2.renderPagination(5, std::nullopt), "FETCH FIRST 5 ROWS ONLY", "db2 fetch first");
  expectEq(db2.renderPagination(5, 10), "OFFSET 10 ROWS FETCH FIRST 5 ROWS ONLY", "db2 offset fetch first");

  const auto &trino = dialectRenderSpec(Dialect::Trino);
  expectEq(trino.renderPagination(25, 50), "OFFSET 50 ROWS FETCH NEXT 25 ROWS ONLY", "trino offset fetch");

  const auto &snowflake = dialectRenderSpec(Dialect::Snowflake);
  expectEq(snowflake.renderPagination(100, 10), "LIMIT 100 OFFSET 10", "snowflake limit offset");

  const auto &ch = dialectRenderSpec(DialectProfile{Dialect::MySQL, SqlExtension::ClickHouse});
  expectEq(ch.renderPagination(std::nullopt, 5), "OFFSET 5", "clickhouse offset only");
}

void testLiteralsConcatCastHelpers() {
  const auto &mysql = dialectRenderSpec(Dialect::MySQL);
  const auto &pg = dialectRenderSpec(Dialect::PostgreSQL);
  const auto &oracle = dialectRenderSpec(Dialect::Oracle);
  const auto &mssql = dialectRenderSpec(Dialect::SQLServer);
  const auto &sqlite = dialectRenderSpec(Dialect::SQLite);
  const auto &dameng = dialectRenderSpec(DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  const auto &duckdb = dialectRenderSpec(DialectProfile{Dialect::PostgreSQL, SqlExtension::DuckDb});
  const auto &ch = dialectRenderSpec(DialectProfile{Dialect::MySQL, SqlExtension::ClickHouse});
  const auto &sf = dialectRenderSpec(Dialect::Snowflake);
  const auto &trino = dialectRenderSpec(Dialect::Trino);

  expectEq(mysql.renderBooleanLiteral(true), "TRUE", "mysql true");
  expectEq(mysql.renderBooleanLiteral(false), "FALSE", "mysql false");
  expectEq(oracle.renderBooleanLiteral(true), "1", "oracle true");
  expectEq(oracle.renderBooleanLiteral(false), "0", "oracle false");
  expectEq(mssql.renderBooleanLiteral(true), "1", "mssql true");
  expectEq(mssql.renderBooleanLiteral(false), "0", "mssql false");
  expectEq(sqlite.renderBooleanLiteral(true), "1", "sqlite true");
  expectEq(dameng.renderBooleanLiteral(false), "0", "dameng false");
  expectEq(pg.renderBooleanLiteral(true), "TRUE", "pg true");

  expectEq(mysql.renderStringConcat({}), "''", "concat empty");
  expectEq(mysql.renderStringConcat({"a"}), "a", "concat single");
  expectEq(mysql.renderStringConcat({"a", "b", "c"}), "CONCAT(a, b, c)", "mysql concat");
  expectEq(mssql.renderStringConcat({"a", "b"}), "CONCAT(a, b)", "mssql concat");
  expectEq(pg.renderStringConcat({"a", "b"}), "a || b", "pg concat");
  expectEq(oracle.renderStringConcat({"a", "b"}), "a || b", "oracle concat");
  expectEq(sqlite.renderStringConcat({"a", "b"}), "a || b", "sqlite concat");
  expectEq(duckdb.renderStringConcat({"a", "b"}), "a || b", "duckdb concat");

  expectEq(mysql.renderCast("x", CanonicalRenderType::Int64), "CAST(x AS SIGNED)", "mysql cast int64");
  expectEq(mysql.renderCast("x", CanonicalRenderType::String), "CAST(x AS CHAR)", "mysql cast string");
  expectEq(pg.renderCast("x", CanonicalRenderType::Json), "CAST(x AS JSONB)", "pg cast json");
  expectEq(pg.renderCast("x", CanonicalRenderType::Binary), "CAST(x AS BYTEA)", "pg cast binary");
  expectEq(oracle.renderCast("x", CanonicalRenderType::Int64), "CAST(x AS NUMBER(19))", "oracle cast int64");
  expectEq(oracle.renderCast("x", CanonicalRenderType::String), "CAST(x AS VARCHAR2(4000))", "oracle cast str");
  expectEq(dameng.renderCast("x", CanonicalRenderType::String), "CAST(x AS VARCHAR)", "dameng cast str");
  expectEq(mssql.renderCast("x", CanonicalRenderType::String), "CAST(x AS NVARCHAR(MAX))", "mssql cast str");
  expectEq(mssql.renderCast("x", CanonicalRenderType::Boolean), "CAST(x AS BIT)", "mssql cast bool");
  expectEq(sqlite.renderCast("x", CanonicalRenderType::Float64), "CAST(x AS REAL)", "sqlite cast float");
  expectEq(ch.renderCast("x", CanonicalRenderType::Int64), "CAST(x AS Int64)", "clickhouse cast int64");
  expectEq(duckdb.renderCast("x", CanonicalRenderType::Binary), "CAST(x AS BLOB)", "duckdb cast binary");
  expectEq(sf.renderCast("x", CanonicalRenderType::Json), "CAST(x AS VARIANT)", "snowflake cast json");
  expectEq(trino.renderCast("x", CanonicalRenderType::Float64), "CAST(x AS DOUBLE)", "trino cast float");

  expectEq(pg.renderNullsOrder(true), "NULLS FIRST", "pg nulls first");
  expectEq(pg.renderNullsOrder(false), "NULLS LAST", "pg nulls last");
  expectEq(mysql.renderNullsOrder(true), "", "mysql no nulls order");
  expectEq(ch.renderNullsOrder(false), "NULLS LAST", "clickhouse nulls last");

  expectEq(pg.renderCoalesce("a", "0"), "COALESCE(a, 0)", "pg coalesce");
  expectEq(dialectRenderSpec(Dialect::Access).renderCoalesce("a", "0"), "IIF(a, 0)", "access iif");
}

void testAllDialectsValid() {
  const CanonicalRenderType allTypes[] = {
      CanonicalRenderType::Int64,     CanonicalRenderType::Float64,
      CanonicalRenderType::Decimal,   CanonicalRenderType::String,
      CanonicalRenderType::Boolean,   CanonicalRenderType::Date,
      CanonicalRenderType::Timestamp, CanonicalRenderType::Binary,
      CanonicalRenderType::Json,
  };
  for (int i = 0; i <= static_cast<int>(Dialect::Count); ++i) {
    const auto d = static_cast<Dialect>(i);
    const auto &spec = dialectRenderSpec(d);
    expectTrue(!spec.boolLiteralTrue.empty(), "boolLiteralTrue non-empty");
    expectTrue(!spec.boolLiteralFalse.empty(), "boolLiteralFalse non-empty");
    expectTrue(!spec.currentTimestampExpr.empty(), "currentTimestampExpr non-empty");
    expectTrue(!spec.coalesceFunction.empty(), "coalesceFunction non-empty");
    expectTrue(spec.concatUsesFunction || !spec.concatOperator.empty(), "concat mode valid");
    expectTrue(spec.quoteIdent("tbl").size() >= 5, "quoteIdent valid");
    for (const auto t : allTypes) {
      expectTrue(!spec.canonicalTypeName(t).empty(), "canonicalTypeName non-empty");
    }
  }
}

} // namespace

int main() {
  testQuoting();
  testPagination();
  testLiteralsConcatCastHelpers();
  testAllDialectsValid();
  if (failures > 0) {
    std::cerr << failures << " test(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "dialect_render_spec_test: all checks passed.\n";
  return EXIT_SUCCESS;
}
