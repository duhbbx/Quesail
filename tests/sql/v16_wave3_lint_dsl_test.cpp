// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/sql_pattern_dsl.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

namespace {

std::shared_ptr<SqlType> intType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<SqlType> textType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"phone", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(users);

  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"user_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"amount", ValueType::Integer, intType(Nullability::Nullable), false},
      ColumnDefinition{"created_at", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(orders);
  return cat;
}

std::string applyFirstQuickFix(std::string_view sql, const Diagnostic &d) {
  CHECK(!d.quickFixes.empty() && !d.quickFixes[0].edits.empty());
  const auto &e = d.quickFixes[0].edits[0];
  std::string out(sql);
  out.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  return out;
}

void testDeepSemanticLint() {
  const MemoryCatalog cat = makeCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::MySQL;
  const DialectProfile my{Dialect::MySQL, SqlExtension::None};
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  // 1a. Implicit cast: string column compared with number -> quotes literal.
  const std::string sqlPhone = "SELECT id FROM users WHERE phone = 13800138000";
  const auto dPhone = runDeepSemanticLint(my, sqlPhone, &cat, ctx);
  CHECK(dPhone.size() == 1 && dPhone[0].ruleId == "V16_LINT_IMPLICIT_CAST_INDEX_KILL");
  CHECK(applyFirstQuickFix(sqlPhone, dPhone[0]) == "SELECT id FROM users WHERE phone = '13800138000'");

  // 1b. Implicit cast: int column compared with quoted digits -> strips quotes.
  const std::string sqlId = "SELECT id FROM users WHERE id = '42'";
  const auto dId = runDeepSemanticLint(my, sqlId, &cat, ctx);
  CHECK(dId.size() == 1 && dId[0].ruleId == "V16_LINT_IMPLICIT_CAST_INDEX_KILL");
  CHECK(applyFirstQuickFix(sqlId, dId[0]) == "SELECT id FROM users WHERE id = 42");

  // 2a. Non-SARGable YEAR(created_at) = 2025 -> half-open range.
  const std::string sqlYear = "SELECT id FROM orders WHERE YEAR(created_at) = 2025";
  const auto dYear = runDeepSemanticLint(my, sqlYear, &cat, ctx);
  CHECK(dYear.size() == 1 && dYear[0].ruleId == "V16_LINT_NONSARGABLE_RANGE");
  CHECK(applyFirstQuickFix(sqlYear, dYear[0]) ==
        "SELECT id FROM orders WHERE created_at >= '2025-01-01' AND created_at < '2026-01-01'");

  // 2b. Non-SARGable DATE(created_at) = '2025-05-01'
  const std::string sqlDate = "SELECT id FROM orders WHERE DATE(created_at) = '2025-05-01'";
  const auto dDate = runDeepSemanticLint(my, sqlDate, &cat, ctx);
  CHECK(dDate.size() == 1 && dDate[0].ruleId == "V16_LINT_NONSARGABLE_RANGE");
  CHECK(applyFirstQuickFix(sqlDate, dDate[0]).find("< '2025-05-02 00:00:00'") != std::string::npos);

  // 2c. Non-SARGable arithmetic amount + 10 > 100 -> amount > 90
  const std::string sqlArith = "SELECT id FROM orders WHERE amount + 10 > 100";
  const auto dArith = runDeepSemanticLint(my, sqlArith, &cat, ctx);
  CHECK(dArith.size() == 1 && dArith[0].ruleId == "V16_LINT_NONSARGABLE_RANGE");
  CHECK(applyFirstQuickFix(sqlArith, dArith[0]) == "SELECT id FROM orders WHERE amount > 90");

  // 3. JOIN fan-out with aggregate SUM(...)
  NameResolutionContext pgCtx;
  pgCtx.dialect = Dialect::PostgreSQL;
  const auto dFan = runDeepSemanticLint(
      pg,
      "SELECT u.id, SUM(o.amount) FROM users u JOIN orders o ON u.id = o.user_id GROUP BY u.id",
      &cat, pgCtx);
  bool sawFanout = false;
  for (const auto &d : dFan) {
    if (d.ruleId == "V16_LINT_JOIN_FANOUT") sawFanout = true;
  }
  CHECK(sawFanout);

  // 4a. PostgreSQL CREATE INDEX missing CONCURRENTLY
  const std::string pgIdx = "CREATE INDEX idx_orders_user ON orders (user_id);";
  const auto dPgIdx = runDeepSemanticLint(pg, pgIdx);
  CHECK(dPgIdx.size() == 1 && dPgIdx[0].ruleId == "V16_LINT_DDL_TABLE_LOCK");
  CHECK(applyFirstQuickFix(pgIdx, dPgIdx[0]) ==
        "CREATE INDEX CONCURRENTLY idx_orders_user ON orders (user_id);");

  // 4b. MySQL 5.7 ADD COLUMN lacks INSTANT -> warn; MySQL 8.0.36 ADD COLUMN -> clean!
  DeepLintOptions my57;
  my57.engineVersion = {5, 7, 44};
  const auto dMy57 = runDeepSemanticLint(my, "ALTER TABLE orders ADD COLUMN note VARCHAR(64);", nullptr, ctx, my57);
  CHECK(dMy57.size() == 1 && dMy57[0].ruleId == "V16_LINT_DDL_TABLE_LOCK");
  DeepLintOptions my80;
  my80.engineVersion = {8, 0, 36};
  const auto dMy80 = runDeepSemanticLint(my, "ALTER TABLE orders ADD COLUMN note VARCHAR(64);", nullptr, ctx, my80);
  CHECK(dMy80.empty());

  std::cout << "[PASS] DeepSemanticLint: implicitCast=2 nonSargable=3 fanout=1 ddlLocks=2\n";
}

void testSqlPatternDsl() {
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  const std::string dsl = R"DSL(
# Custom SQL Pattern Lint/Rewrite Pack
rule no-nvl
title: Prefer standard COALESCE over NVL
severity: warning
pattern: NVL($A, $B)
rewrite: COALESCE($A, $B)
where $A ~ ^[a-zA-Z_]

rule self-eq
title: Tautological comparison
severity: error
pattern: $X = $X
)DSL";

  std::string err;
  const auto rules = parseSqlPatternRulePack(dsl, &err);
  CHECK(err.empty());
  CHECK(rules.size() == 2);

  const std::string sql = "SELECT NVL(amount, 0) FROM orders WHERE status = status";
  const auto diags = lintWithPatternRules(pg, sql, rules);
  CHECK(diags.size() == 2);

  std::size_t applied = 0;
  const std::string rewritten = applyPatternRewrites(pg, sql, rules, &applied);
  CHECK(applied == 1);
  CHECK(rewritten == "SELECT COALESCE(amount, 0) FROM orders WHERE status = status");

  // Variadic $$$ARGS test
  SqlPatternRule varRule;
  varRule.id = "wrap-coalesce";
  varRule.pattern = "IFNULL($$$ARGS)";
  varRule.rewrite = "COALESCE($$$ARGS)";
  const auto varOut = applyPatternRewrites(pg, "SELECT IFNULL(a, b, 0) FROM t", {varRule});
  CHECK(varOut == "SELECT COALESCE(a, b, 0) FROM t");

  std::cout << "[PASS] SqlPatternDSL: rules=" << rules.size()
            << " diags=" << diags.size()
            << " rewrites=" << (applied + 1) << "\n";
}

void testDb2ClpCursorLoadLint() {
  const DialectProfile db2{Dialect::Db2, SqlExtension::None};
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  // Paired DECLARE CURSOR + LOAD FROM ... OF CURSOR with single-quote escaping
  const std::string paired =
      "DECLARE mycursor CURSOR FOR SELECT * FROM TEST.TAB1 WHERE STATUS = 'OPEN';\n"
      "LOAD FROM mycursor OF cursor INSERT INTO TEST.TAB2 NONRECOVERABLE;";
  const auto diags = runDeepSemanticLint(db2, paired);
  CHECK(diags.size() == 1);
  CHECK(diags[0].ruleId == "V16_LINT_DB2_CLP_LOAD_CURSOR");
  CHECK(!diags[0].quickFixes.empty());
  CHECK(diags[0].quickFixes[0].id == "db2-clp-load-to-admin-cmd");
  const std::string rewritten = applyFirstQuickFix(paired, diags[0]);
  CHECK(rewritten ==
        "CALL SYSPROC.ADMIN_CMD('LOAD FROM (SELECT * FROM TEST.TAB1 WHERE STATUS = ''OPEN'') OF CURSOR INSERT INTO TEST.TAB2 NONRECOVERABLE');");

  // Standalone DECLARE CURSOR without LOAD
  const auto dOnly = runDeepSemanticLint(db2, "DECLARE c1 CURSOR FOR SELECT * FROM TEST.TAB1;");
  CHECK(dOnly.size() == 1 && dOnly[0].ruleId == "V16_LINT_DB2_CLP_LOAD_CURSOR");
  CHECK(dOnly[0].quickFixes.empty());

  // Standalone LOAD FROM ... OF CURSOR without DECLARE
  const auto lOnly = runDeepSemanticLint(db2, "LOAD FROM c1 OF CURSOR INSERT INTO TEST.TAB2;");
  CHECK(lOnly.size() == 1 && lOnly[0].ruleId == "V16_LINT_DB2_CLP_LOAD_CURSOR");
  CHECK(lOnly[0].quickFixes.empty());

  // Compound SQL PL block must NOT be flagged
  const std::string plBlock =
      "BEGIN\n"
      "  DECLARE c1 CURSOR FOR SELECT 1 FROM SYSIBM.SYSDUMMY1;\n"
      "END;";
  CHECK(runDeepSemanticLint(db2, plBlock).empty());

  // Non-Db2 dialect unaffected
  CHECK(runDeepSemanticLint(pg, paired).empty());

  std::cout << "[PASS] Db2ClpCursorLoadLint: paired=1 standalone=2 compoundIgnored=1\n";
}

} // namespace

int main() {
  testDeepSemanticLint();
  testSqlPatternDsl();
  testDb2ClpCursorLoadLint();
  std::cout << "ALL Wave 3C Deep Semantic Lint & Pattern DSL tests passed.\n";
  return 0;
}
