// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

bool hasRule(const std::vector<sc::Diagnostic> &diags, const std::string &ruleId) {
  for (const auto &d : diags) {
    if (d.ruleId == ruleId) return true;
  }
  return false;
}

void testSelectStarRule() {
  const auto d1 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT * FROM users;");
  check(hasRule(d1, "select-star"), "SELECT * should trigger select-star");

  const auto d2 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT u.* FROM users u;");
  check(hasRule(d2, "select-star"), "SELECT u.* should trigger select-star");

  const auto d3 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT COUNT(*) FROM users;");
  check(!hasRule(d3, "select-star"), "COUNT(*) must not trigger select-star");

  const auto d4 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT a * b FROM items;");
  check(!hasRule(d4, "select-star"), "a * b must not trigger select-star");
}

void testDmlMissingWhereRule() {
  const auto d1 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "DELETE FROM users;");
  check(hasRule(d1, "dml-missing-where"), "DELETE without WHERE should warn");

  const auto d2 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "UPDATE users SET active = 0;");
  check(hasRule(d2, "dml-missing-where"), "UPDATE without WHERE should warn");

  const auto d3 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "DELETE FROM users WHERE id = 1;");
  check(!hasRule(d3, "dml-missing-where"), "DELETE with WHERE must not warn");

  const auto d4 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "UPDATE users SET active = 0 WHERE id = 1;");
  check(!hasRule(d4, "dml-missing-where"), "UPDATE with WHERE must not warn");
}

void testOrderByWithoutLimitRule() {
  const auto d1 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY id;");
  check(hasRule(d1, "order-by-without-limit"), "ORDER BY without LIMIT should report info");

  const auto d2 = opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY id LIMIT 10;");
  check(!hasRule(d2, "order-by-without-limit"), "ORDER BY with LIMIT must not report");
}

void testOptionsAndSuppression() {
  opt::LintOptions disabledAll;
  disabledAll.enabled = false;
  check(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT * FROM users;", disabledAll).empty(),
        "enabled=false must suppress all rules");

  opt::LintOptions disableStar;
  disableStar.disabledRules.insert("select-star");
  check(!hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT * FROM users;", disableStar),
                 "select-star"),
        "disabledRules must suppress select-star");

  const auto suppressed = opt::lintSqlCst(
      sc::Dialect::PostgreSQL,
      "-- quesail-disable-next-line select-star\nSELECT * FROM users;");
  check(!hasRule(suppressed, "select-star"), "inline suppression must silence select-star");
}

void testMissingSyntaxRecovery() {
  const std::string sql = "SELECT a, FROM users WHERE id = ORDER BY id";
  const auto parsed = quesail::sql::cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
  check(parsed.cst.green != nullptr, "main parser CST should be non-null");
  const auto diags1 = opt::lintSqlCst(*parsed.cst.green, sql);
  check(hasRule(diags1, "cst-missing-syntax"),
        "main-parser malformed SQL CST should trigger cst-missing-syntax");

  const auto diags2 = opt::lintSqlCst(sc::Dialect::PostgreSQL, sql);
  check(hasRule(diags2, "cst-missing-syntax"),
        "convenience lintSqlCst malformed SQL should trigger cst-missing-syntax");
}

void testExtendedRulesAndQuickFixes() {
  // QSL-CST-005: leading wildcard LIKE/ILIKE
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name LIKE '%foo';"),
                "leading-wildcard-like"),
        "leading % in LIKE should warn");
  check(!hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name LIKE 'foo%';"),
                 "leading-wildcard-like"),
        "trailing % in LIKE must not warn");

  // QSL-CST-006: NOT IN (SELECT ...)
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL,
                                "SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM bans);"),
                "not-in-subquery"),
        "NOT IN (SELECT ...) should warn");

  // QSL-CST-007: = NULL / != NULL / <> NULL (must skip UPDATE SET col = NULL!)
  const std::string eqNull = "SELECT id FROM users WHERE deleted_at = NULL;";
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, eqNull), "null-equality-comparison"),
        "= NULL should warn");
  check(!hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "UPDATE users SET deleted_at = NULL WHERE id = 1;"),
                 "null-equality-comparison"),
        "UPDATE SET col = NULL must not warn");

  // Apply quick-fix for = NULL -> IS NULL
  {
    const auto parsed = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, eqNull);
    const auto fixes = opt::computeCstLintQuickFixes(*parsed.green, eqNull);
    check(fixes.size() == 1 && fixes[0].edits.size() == 1, "expected 1 quick-fix for = NULL");
    std::string patched = eqNull;
    const auto &ed = fixes[0].edits[0];
    patched.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
    check(patched == "SELECT id FROM users WHERE deleted_at IS NULL;", "quick-fix = NULL mismatch: " + patched);
  }
  {
    const std::string neqNull = "SELECT id FROM users WHERE deleted_at <> NULL;";
    const auto parsed = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, neqNull);
    const auto fixes = opt::computeCstLintQuickFixes(*parsed.green, neqNull);
    check(fixes.size() == 1 && fixes[0].edits.size() == 1, "expected 1 quick-fix for <> NULL");
    std::string patched = neqNull;
    const auto &ed = fixes[0].edits[0];
    patched.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
    check(patched == "SELECT id FROM users WHERE deleted_at IS NOT NULL;", "quick-fix <> NULL mismatch: " + patched);
  }

  // QSL-CST-008: SELECT DISTINCT *
  const std::string distStar = "SELECT DISTINCT * FROM users;";
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, distStar), "select-distinct-star"),
        "SELECT DISTINCT * should warn");
  {
    const auto parsed = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, distStar);
    const auto fixes = opt::computeCstLintQuickFixes(*parsed.green, distStar);
    check(fixes.size() == 1 && fixes[0].edits.size() == 1, "expected quick-fix for DISTINCT *");
    std::string patched = distStar;
    const auto &ed = fixes[0].edits[0];
    patched.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
    check(patched == "SELECT * FROM users;", "quick-fix DISTINCT * mismatch: " + patched);
  }

  // QSL-CST-009: redundant WHERE tautology
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE 1 = 1;"),
                "redundant-where-tautology"),
        "WHERE 1 = 1 should warn");
  check(!hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE 1 = 1 AND id > 0;"),
                 "redundant-where-tautology"),
        "WHERE 1 = 1 AND ... must not warn");

  // QSL-CST-010: implicit cross join
  check(hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL, "SELECT a.id FROM users a, orders b;"),
                "implicit-cross-join"),
        "FROM a, b should warn");

  // Inline suppression works on new rules too
  check(!hasRule(opt::lintSqlCst(sc::Dialect::PostgreSQL,
                                 "-- quesail-disable-next-line QSL-CST-005\nSELECT id FROM users WHERE name LIKE '%foo';"),
                 "leading-wildcard-like"),
        "inline suppression must silence QSL-CST-005");
}

} // namespace

int main() {
  testSelectStarRule();
  testDmlMissingWhereRule();
  testOrderByWithoutLimitRule();
  testOptionsAndSuppression();
  testMissingSyntaxRecovery();
  testExtendedRulesAndQuickFixes();
  std::cout << "quesail-sql-cst-lint: all tests passed\n";
  return 0;
}
