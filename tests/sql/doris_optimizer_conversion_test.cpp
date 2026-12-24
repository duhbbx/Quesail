// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/optimizer/lint.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {
namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

int failures = 0;

void check(bool cond, const char *label, const std::string &detail = {}) {
  if (!cond) {
    ++failures;
    std::cerr << "FAIL: " << label;
    if (!detail.empty()) std::cerr << " -> " << detail;
    std::cerr << "\n";
  }
}

bool hasRule(const std::vector<sc::Diagnostic> &diags, const char *ruleId) {
  for (const auto &d : diags) {
    if (d.ruleId == ruleId) return true;
  }
  return false;
}

sc::LanguageOptions dorisLang() {
  sc::LanguageOptions opts;
  opts.extension = sc::SqlExtension::Doris;
  return opts;
}

std::vector<sc::Diagnostic> runLint(const std::string &sql,
                                    const sc::LanguageOptions &lang,
                                    const sc::CatalogSnapshot *cat = nullptr,
                                    const sc::NameResolutionContext &names = {}) {
  auto compiled = sc::compile(sc::Dialect::MySQL, sql, lang, cat, names);
  if (!compiled) return {};
  return opt::lintSql(sc::Dialect::MySQL, sql, *compiled, cat, names);
}

void testDorisLintRules() {
  // Verify registry contains QSQL074-QSQL078
  auto &reg = opt::LintRuleRegistry::instance();
  check(reg.findRule("QSQL074").has_value(), "registry has QSQL074");
  check(reg.findRule("QSQL075").has_value(), "registry has QSQL075");
  check(reg.findRule("QSQL076").has_value(), "registry has QSQL076");
  check(reg.findRule("QSQL077").has_value(), "registry has QSQL077");
  check(reg.findRule("QSQL078").has_value(), "registry has QSQL078");

  // QSQL074 + QSQL075 + QSQL077 fire on Doris SQL
  {
    const std::string sql = "SELECT * FROM events WHERE msg LIKE '%timeout%' ORDER BY ts";
    const auto diags = runLint(sql, dorisLang());
    check(hasRule(diags, "lint.doris_select_star_columnar"), "QSQL074 fires on Doris SELECT * without LIMIT");
    check(hasRule(diags, "lint.doris_leading_wildcard_inverted_index"), "QSQL075 fires on Doris LIKE '%...'");
    check(hasRule(diags, "lint.doris_unbounded_order_by"), "QSQL077 fires on Doris ORDER BY without LIMIT");
  }

  // Must NOT fire on plain MySQL
  {
    const std::string sql = "SELECT * FROM events WHERE msg LIKE '%timeout%' ORDER BY ts";
    const auto diags = runLint(sql, sc::LanguageOptions{});
    check(!hasRule(diags, "lint.doris_select_star_columnar"), "QSQL074 silent on plain MySQL");
    check(!hasRule(diags, "lint.doris_leading_wildcard_inverted_index"), "QSQL075 silent on plain MySQL");
    check(!hasRule(diags, "lint.doris_unbounded_order_by"), "QSQL077 silent on plain MySQL");
  }

  // QSQL076: Prefix index leading key column missing in WHERE
  {
    sc::MemoryCatalog cat;
    sc::TableDefinition tbl{
        "dw", {}, "orders",
        {{"tenant_id", sc::ValueType::Integer, std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Integer, sc::Nullability::NotNull}), true},
         {"amount", sc::ValueType::Decimal, std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Decimal, sc::Nullability::Nullable}), false}}};
    tbl.primaryKeyKnown = true;
    tbl.primaryKey = {"tenant_id"};
    cat.tables.push_back(tbl);
    sc::NameResolutionContext names;
    names.database = "dw";
    const std::string sql = "SELECT amount FROM orders WHERE amount > 100 LIMIT 10";
    const auto diags = runLint(sql, dorisLang(), &cat, names);
    check(hasRule(diags, "lint.doris_prefix_index_miss"), "QSQL076 fires when leading key omitted in WHERE");
  }

  // QSQL078: BUCKETS 1 on HASH-distributed Doris table
  {
    const std::string sql =
        "CREATE TABLE t1 (id INT, name VARCHAR(32)) DUPLICATE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 1";
    const auto diags = runLint(sql, dorisLang());
    check(hasRule(diags, "lint.doris_ddl_layout_warning"), "QSQL078 fires on BUCKETS 1");
  }
}

void testDorisCrossDialectConversion() {
  // Strict mode remains strict (rejects Doris TRY_CAST to PostgreSQL)
  {
    sc::ConversionOptions opts;
    opts.mode = sc::ConversionMode::Strict;
    opts.language = dorisLang();
    const auto res = sc::convertSql(sc::Dialect::MySQL, sc::Dialect::PostgreSQL,
                                    "SELECT TRY_CAST(x AS INT) FROM t", opts);
    check(!res.diagnostics.empty(), "Strict mode still rejects Doris TRY_CAST -> PostgreSQL");
  }

  // Portable / explicit mapping: TRY_CAST -> BigQuery SAFE_CAST
  {
    sc::ConversionOptions opts;
    opts.mode = sc::ConversionMode::Portable;
    opts.language = dorisLang();
    sc::LanguageOptions tgt;
    tgt.extension = sc::SqlExtension::BigQuery;
    opts.targetLanguage = tgt;
    const auto res = sc::convertSql(sc::Dialect::MySQL, sc::Dialect::GoogleSql,
                                    "SELECT TRY_CAST(x AS INT) FROM t", opts);
    check(res.sql.find("SAFE_CAST(x AS INT64)") != std::string::npos,
          "Portable TRY_CAST -> BigQuery SAFE_CAST", res.sql);
    check(!res.fidelity.entries.empty(), "TRY_CAST records fidelity entry");
  }

  // TRY_CAST -> ClickHouse accurateCastOrNull
  {
    sc::ConversionOptions opts;
    opts.enableDorisCrossDialectMapping = true;
    opts.language = dorisLang();
    sc::LanguageOptions tgt;
    tgt.extension = sc::SqlExtension::ClickHouse;
    opts.targetLanguage = tgt;
    const auto res = sc::convertSql(sc::Dialect::MySQL, sc::Dialect::MySQL,
                                    "SELECT TRY_CAST(x AS INT) FROM t", opts);
    check(res.sql.find("accurateCastOrNull(x, 'Int32')") != std::string::npos,
          "TRY_CAST -> ClickHouse accurateCastOrNull", res.sql);
  }

  // Collection functions -> PostgreSQL
  {
    sc::ConversionOptions opts;
    opts.enableDorisCrossDialectMapping = true;
    opts.language = dorisLang();
    const auto res = sc::convertSql(sc::Dialect::MySQL, sc::Dialect::PostgreSQL,
                                    "SELECT ARRAY_CONTAINS(tags, 'vip'), ARRAY_SIZE(tags) FROM t", opts);
    check(res.sql.find("('vip' = ANY(tags))") != std::string::npos,
          "ARRAY_CONTAINS -> PostgreSQL ANY", res.sql);
    check(res.sql.find("COALESCE(CARDINALITY(tags), 0)") != std::string::npos,
          "ARRAY_SIZE -> PostgreSQL CARDINALITY", res.sql);
  }

  // CREATE TABLE UNIQUE KEY -> ClickHouse ReplacingMergeTree
  {
    sc::ConversionOptions opts;
    opts.enableDorisCrossDialectMapping = true;
    opts.language = dorisLang();
    sc::LanguageOptions tgt;
    tgt.extension = sc::SqlExtension::ClickHouse;
    opts.targetLanguage = tgt;
    const auto res = sc::convertSql(
        sc::Dialect::MySQL, sc::Dialect::MySQL,
        "CREATE TABLE users (id BIGINT NOT NULL, name STRING) UNIQUE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 4",
        opts);
    check(res.sql.find("ReplacingMergeTree()") != std::string::npos,
          "Doris UNIQUE KEY -> ClickHouse ReplacingMergeTree", res.sql);
    check(res.sql.find("Int64") != std::string::npos && res.sql.find("String") != std::string::npos,
          "Doris types mapped for ClickHouse", res.sql);
  }

  // CREATE TABLE UNIQUE KEY -> PostgreSQL PRIMARY KEY
  {
    sc::ConversionOptions opts;
    opts.mode = sc::ConversionMode::Portable;
    opts.language = dorisLang();
    const auto res = sc::convertSql(
        sc::Dialect::MySQL, sc::Dialect::PostgreSQL,
        "CREATE TABLE users (id LARGEINT NOT NULL, name STRING) UNIQUE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 4",
        opts);
    check(res.sql.find("NUMERIC(39, 0)") != std::string::npos, "Doris LARGEINT -> PG NUMERIC(39, 0)", res.sql);
    check(res.sql.find("PRIMARY KEY (\"id\")") != std::string::npos, "Doris UNIQUE KEY -> PG PRIMARY KEY", res.sql);
  }
}

} // namespace

int main() {
  testDorisLintRules();
  testDorisCrossDialectConversion();
  if (failures == 0) {
    std::cout << "All Doris optimizer lint and cross-dialect conversion tests passed.\n";
    return EXIT_SUCCESS;
  }
  std::cerr << failures << " test assertion(s) failed.\n";
  return EXIT_FAILURE;
}
