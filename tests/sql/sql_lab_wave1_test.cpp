// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace sql = quesail::sql::compiler;

namespace {

void expectValid(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                 const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->ok()) {
    std::string diags;
    for (const auto &d : res->diagnostics) {
      diags += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
    }
    throw std::runtime_error(label + " failed:" + diags + "\nSQL: " + query);
  }
}

void expectSyntaxValid(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                       const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    std::string diags;
    for (const auto &d : res->diagnostics) {
      diags += " [" + std::to_string(static_cast<int>(d.code)) + "] " + d.message;
    }
    throw std::runtime_error(label + " syntax invalid:" + diags + "\nSQL: " + query);
  }
}

void expectNoRoutineArgError(const std::string &label, sql::Dialect dialect, sql::SqlExtension ext,
                             const std::string &query) {
  sql::LanguageOptions options;
  options.extension = ext;
  const auto res = sql::compile(dialect, query, options);
  if (!res->syntaxValid) {
    throw std::runtime_error(label + " syntax invalid\nSQL: " + query);
  }
  for (const auto &d : res->diagnostics) {
    if (d.code == sql::DiagnosticCode::RoutineArgumentCount) {
      throw std::runtime_error(label + " unexpected RoutineArgumentCount: " + d.message + "\nSQL: " + query);
    }
  }
}

} // namespace

int main() {
  // 1. Dameng IF EXISTS / IF NOT EXISTS on DDL objects
  expectValid("dameng drop table if exists", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP TABLE IF EXISTS qrtz_fired_triggers;");
  expectValid("dameng drop view if exists", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "DROP VIEW IF EXISTS v_old;");
  expectValid("dameng create table if not exists", sql::Dialect::Oracle, sql::SqlExtension::Dameng,
              "CREATE TABLE IF NOT EXISTS t_dm (id NUMBER);");

  // 2. ClickHouse alias-less derived tables & 0-arg COUNT()
  expectValid("clickhouse alias-less derived table", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
              "SELECT x FROM (SELECT 1 AS x);");
  expectNoRoutineArgError("clickhouse zero-arg count", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                          "SELECT count() FROM pk_set;");

  // 3. ClickHouse nested parametric types & MergeTree table options
  expectSyntaxValid("clickhouse nested DateTime64", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE ch_dt (value Array(Nullable(DateTime64(6, 'UTC'))));");
  expectSyntaxValid("clickhouse nullable decimal", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE ch_dec (value Nullable(Decimal(38, 8)));");
  expectSyntaxValid("clickhouse mergetree engine order by", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE ch_mt (id UInt64, name String) ENGINE = MergeTree() ORDER BY id;");
  expectSyntaxValid("clickhouse enum16 and map", sql::Dialect::MySQL, sql::SqlExtension::ClickHouse,
                    "CREATE TABLE ch_em (e Enum8('a' = 1, 'b' = 2), m Map(String, Nullable(Int32)));");

  // 4. PostgreSQL & openGauss NORMALIZE, OVERLAY, CREATE TABLE ... WITH (...)
  expectSyntaxValid("pg normalize", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT NORMALIZE('foo', NFC), NORMALIZE('bar');");
  expectSyntaxValid("pg overlay", sql::Dialect::PostgreSQL, sql::SqlExtension::None,
                    "SELECT OVERLAY('Txxxxas' PLACING 'hom' FROM 2 FOR 4);");
  expectSyntaxValid("opengauss normalize", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SELECT NORMALIZE('foo', NFD);");
  expectSyntaxValid("opengauss create table with storage", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "CREATE TABLE og_t (id INT) WITH (orientation = column);");

  // 5. openGauss & DuckDB SET / RESET / SHOW, openGauss GRANT
  expectSyntaxValid("opengauss set", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "SET client_min_messages = warning;");
  expectSyntaxValid("opengauss reset", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "RESET enable_bm25_taat;");
  expectSyntaxValid("opengauss grant", sql::Dialect::PostgreSQL, sql::SqlExtension::OpenGauss,
                    "GRANT INSERT ON public.employees TO public;");
  expectSyntaxValid("duckdb set", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SET enable_external_access = false;");
  expectSyntaxValid("duckdb use", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "USE scratch;");
  expectSyntaxValid("duckdb current_catalog and schema", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "SELECT current_catalog(), current_schema();");
  expectSyntaxValid("duckdb map and row types", sql::Dialect::PostgreSQL, sql::SqlExtension::DuckDb,
                    "CREATE TABLE d_t (m MAP(VARCHAR, VARCHAR), r ROW(field INTEGER));");

  // 6. Oracle NO FORCE VIEW
  expectSyntaxValid("oracle no force view", sql::Dialect::Oracle, sql::SqlExtension::None,
                    "CREATE OR REPLACE NO FORCE VIEW v_noforce AS SELECT id FROM t_base;");

  // 7. Snowflake IS [NOT] DISTINCT FROM & CREATE MATERIALIZED VIEW
  expectSyntaxValid("snowflake is not distinct from", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "SELECT * FROM t WHERE c1 IS NOT DISTINCT FROM c2;");
  expectSyntaxValid("snowflake materialized view", sql::Dialect::Snowflake, sql::SqlExtension::None,
                    "CREATE MATERIALIZED VIEW V1 (C1) AS SELECT 1 AS C1;");

  // 8. Hive & SparkSQL LEFT SEMI / ANTI JOIN
  expectSyntaxValid("hive left semi join", sql::Dialect::SparkSql, sql::SqlExtension::Hive,
                    "SELECT o.id FROM t_order o LEFT SEMI JOIN t_user u ON o.user_id = u.user_id;");
  expectSyntaxValid("spark left anti join", sql::Dialect::SparkSql, sql::SqlExtension::None,
                    "SELECT o.id FROM t_order o LEFT ANTI JOIN t_user u ON o.user_id = u.user_id;");

  std::cout << "sql_lab_wave1_test: all checks passed\n";
  return 0;
}
