// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace quesail::sql;
namespace c = compiler;
namespace o = optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) throw std::runtime_error(msg);
}

std::string applyEdits(std::string sql, const std::vector<c::TextEdit> &edits) {
  auto sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const c::TextEdit &a, const c::TextEdit &b) {
    return a.range.begin != b.range.begin ? a.range.begin > b.range.begin : a.range.end > b.range.end;
  });
  for (const auto &e : sorted)
    sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  return sql;
}

const c::Diagnostic *findRule(const std::vector<c::Diagnostic> &diags, const std::string &ruleId) {
  for (const auto &d : diags)
    if (d.ruleId == ruleId) return &d;
  return nullptr;
}

const c::QuickFix *findFix(const c::Diagnostic &diag, const std::string &fixId) {
  for (const auto &qf : diag.quickFixes)
    if (qf.id == fixId) return &qf;
  return nullptr;
}

} // namespace

void runExtendedLintRuleTests() {
  c::MemoryCatalog cat;
  auto makeType = [](c::TypeFamily fam, bool nat = false) {
    c::SqlType st;
    st.family = fam;
    st.nullability = c::Nullability::Nullable;
    if (nat) st.nationalCharacter = true;
    return std::make_shared<c::SqlType>(std::move(st));
  };

  c::TableDefinition users{
      "app", "public", "users",
      {{"id", c::ValueType::Integer, makeType(c::TypeFamily::Integer), true},
       {"name", c::ValueType::String, makeType(c::TypeFamily::VarCharacter), false},
       {"status", c::ValueType::Integer, makeType(c::TypeFamily::Integer), false},
       {"score", c::ValueType::Decimal, makeType(c::TypeFamily::Floating), false},
       {"created_at", c::ValueType::String, makeType(c::TypeFamily::Timestamp), false}}};
  users.primaryKey = {"id"};
  users.primaryKeyKnown = true;
  cat.tables.push_back(users);

  c::TableDefinition orders{
      "app", "public", "orders",
      {{"id", c::ValueType::Integer, makeType(c::TypeFamily::Integer), true},
       {"user_id", c::ValueType::Integer, makeType(c::TypeFamily::Integer), false},
       {"amount", c::ValueType::Decimal, makeType(c::TypeFamily::Decimal), false}}};
  orders.primaryKey = {"id"};
  orders.primaryKeyKnown = true;
  cat.tables.push_back(orders);

  c::TableDefinition demo{
      "app", "dbo", "demo",
      {{"id", c::ValueType::Integer, makeType(c::TypeFamily::Integer), true},
       {"name", c::ValueType::String, makeType(c::TypeFamily::VarCharacter, true), false}}};
  demo.primaryKey = {"id"};
  demo.primaryKeyKnown = true;
  cat.tables.push_back(demo);

  auto runLint = [&](c::Dialect d, const std::string &sql,
                     const std::string &schema = "public",
                     o::LintOptions opts = {},
                     bool requireValid = true) {
    c::NameResolutionContext dCtx{"app", schema, d};
    const auto comp = c::compile(d, sql, {}, &cat, dCtx);
    check(comp != nullptr, "Compile returned null for: " + sql);
    if (requireValid) {
      check(comp->syntaxValid, "Extended lint query failed to parse: " + sql);
    }
    return o::lintSql(d, sql, *comp, &cat, dCtx, opts);
  };

  // QSQL057: lint.implicit_alias_missing_comma
  {
    const std::string sql = "SELECT id name FROM users";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql);
    const auto *d = findRule(diags, "lint.implicit_alias_missing_comma");
    check(d != nullptr, "QSQL057 must flag missing comma when implicit alias matches real column");
    const auto *qf = findFix(*d, "fix.insert_missing_comma");
    check(qf != nullptr, "QSQL057 must offer fix.insert_missing_comma");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "SELECT id, name FROM users", "QSQL057 fix result mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed), "lint.implicit_alias_missing_comma") == nullptr,
          "QSQL057 must clear after inserting comma");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id user_alias FROM users"),
                   "lint.implicit_alias_missing_comma") == nullptr,
          "QSQL057 must not flag non-column alias");
  }

  // QSQL058: lint.ambiguous_and_or_precedence
  {
    const std::string sql = "SELECT id FROM users WHERE id = 1 OR status = 2 AND name = 'a'";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql);
    const auto *d = findRule(diags, "lint.ambiguous_and_or_precedence");
    check(d != nullptr, "QSQL058 must flag unparenthesized AND inside OR");
    const auto *qf = findFix(*d, "fix.parenthesize_and_in_or");
    check(qf != nullptr, "QSQL058 must offer fix.parenthesize_and_in_or");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed.find("(status = 2 AND name = 'a')") != std::string::npos,
          "QSQL058 fix result mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed), "lint.ambiguous_and_or_precedence") == nullptr,
          "QSQL058 must clear after parenthesizing AND");
  }

  // QSQL059: lint.in_list_contains_null
  {
    const std::string sql = "SELECT id FROM users WHERE status NOT IN (1, NULL, 2)";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql);
    const auto *d = findRule(diags, "lint.in_list_contains_null");
    check(d != nullptr, "QSQL059 must flag NOT IN literal list containing NULL");
    const auto *qf = findFix(*d, "fix.remove_null_from_in_list");
    check(qf != nullptr, "QSQL059 must offer fix.remove_null_from_in_list");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "SELECT id FROM users WHERE status NOT IN (1, 2)",
          "QSQL059 fix result mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed), "lint.in_list_contains_null") == nullptr,
          "QSQL059 must clear after removing NULL");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE status IN (1, 2)"),
                   "lint.in_list_contains_null") == nullptr,
          "QSQL059 must not flag IN list without NULL");
  }

  // QSQL060: lint.between_trap (reversed bounds + datetime date-only upper bound incl. leap year)
  {
    const std::string revSql = "SELECT id FROM users WHERE status BETWEEN 10 AND 1";
    const auto revDiags = runLint(c::Dialect::PostgreSQL, revSql);
    const auto *rd = findRule(revDiags, "lint.between_trap");
    check(rd != nullptr, "QSQL060 must flag reversed numeric BETWEEN bounds");
    const auto *rqf = findFix(*rd, "fix.swap_between_bounds");
    check(rqf != nullptr, "QSQL060 reversed bounds must offer fix.swap_between_bounds");
    const std::string revFixed = applyEdits(revSql, rqf->edits);
    check(revFixed == "SELECT id FROM users WHERE status BETWEEN 1 AND 10",
          "QSQL060 swap fix mismatch: " + revFixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, revFixed), "lint.between_trap") == nullptr,
          "QSQL060 must clear after swapping bounds");

    const std::string tsSql = "SELECT id FROM users WHERE created_at BETWEEN '2024-02-01' AND '2024-02-29'";
    const auto tsDiags = runLint(c::Dialect::PostgreSQL, tsSql);
    const auto *td = findRule(tsDiags, "lint.between_trap");
    check(td != nullptr, "QSQL060 must flag date-only upper bound on TIMESTAMP column");
    const auto *tqf = findFix(*td, "fix.rewrite_between_half_open");
    check(tqf != nullptr, "QSQL060 timestamp trap must offer fix.rewrite_between_half_open");
    const std::string tsFixed = applyEdits(tsSql, tqf->edits);
    check(tsFixed == "SELECT id FROM users WHERE created_at >= '2024-02-01' AND created_at < '2024-03-01'",
          "QSQL060 half-open leap-year fix mismatch: " + tsFixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, tsFixed), "lint.between_trap") == nullptr,
          "QSQL060 must clear after rewriting to half-open range");
  }

  // QSQL061: lint.coalesce_constant_short_circuit
  {
    const std::string sql = "SELECT COALESCE('default', name) FROM users";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql);
    const auto *d = findRule(diags, "lint.coalesce_constant_short_circuit");
    check(d != nullptr, "QSQL061 must flag COALESCE with leading non-NULL constant");
    const auto *qf = findFix(*d, "fix.swap_coalesce_args");
    check(qf != nullptr, "QSQL061 must offer fix.swap_coalesce_args");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "SELECT COALESCE(name, 'default') FROM users",
          "QSQL061 fix mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed), "lint.coalesce_constant_short_circuit") == nullptr,
          "QSQL061 must clear after swapping args");
  }

  // QSQL062: lint.like_without_wildcard
  {
    const std::string sql = "SELECT id FROM users WHERE name LIKE 'ABC'";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql);
    const auto *d = findRule(diags, "lint.like_without_wildcard");
    check(d != nullptr, "QSQL062 must flag LIKE without wildcards");
    const auto *qf = findFix(*d, "fix.like_to_equals");
    check(qf != nullptr, "QSQL062 must offer fix.like_to_equals");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "SELECT id FROM users WHERE name = 'ABC'",
          "QSQL062 fix mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed), "lint.like_without_wildcard") == nullptr,
          "QSQL062 must clear after replacing LIKE with '='");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE name LIKE 'AB%'"),
                   "lint.like_without_wildcard") == nullptr,
          "QSQL062 must not flag LIKE with '%' wildcard");
  }

  // QSQL063: lint.sqlserver_non_unicode_literal
  {
    const std::string sql = "SELECT id FROM dbo.demo WHERE name = '张三'";
    const auto diags = runLint(c::Dialect::SQLServer, sql, "dbo");
    const auto *d = findRule(diags, "lint.sqlserver_non_unicode_literal");
    check(d != nullptr, "QSQL063 must flag non-ASCII literal compared with NVARCHAR");
    const auto *qf = findFix(*d, "fix.prefix_unicode_n");
    check(qf != nullptr, "QSQL063 must offer fix.prefix_unicode_n");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "SELECT id FROM dbo.demo WHERE name = N'张三'",
          "QSQL063 fix mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::SQLServer, fixed, "dbo"), "lint.sqlserver_non_unicode_literal") == nullptr,
          "QSQL063 must clear after adding N prefix");

    const std::string updSql = "UPDATE dbo.demo SET name = '李四' WHERE id = 1";
    check(findRule(runLint(c::Dialect::SQLServer, updSql, "dbo"),
                   "lint.sqlserver_non_unicode_literal") != nullptr,
          "QSQL063 must flag UPDATE assignment to NVARCHAR without N prefix");
    const std::string insSql = "INSERT INTO dbo.demo (id, name) VALUES (1, '王五')";
    check(findRule(runLint(c::Dialect::SQLServer, insSql, "dbo"),
                   "lint.sqlserver_non_unicode_literal") != nullptr,
          "QSQL063 must flag INSERT value into NVARCHAR without N prefix");
  }

  // QSQL064: lint.sqlserver_top_without_order_by
  {
    check(findRule(runLint(c::Dialect::SQLServer, "SELECT TOP 10 id FROM dbo.demo", "dbo"),
                   "lint.sqlserver_top_without_order_by") != nullptr,
          "QSQL064 must flag TOP without ORDER BY");
    check(findRule(runLint(c::Dialect::SQLServer, "SELECT TOP 10 id FROM dbo.demo ORDER BY id", "dbo"),
                   "lint.sqlserver_top_without_order_by") == nullptr,
          "QSQL064 must not flag TOP with ORDER BY");
  }

  // QSQL065: lint.sqlserver_nolock_hint
  {
    check(findRule(runLint(c::Dialect::SQLServer, "SELECT id FROM dbo.demo WITH (NOLOCK)", "dbo"),
                   "lint.sqlserver_nolock_hint") != nullptr,
          "QSQL065 must flag WITH (NOLOCK)");
    check(findRule(runLint(c::Dialect::SQLServer, "SELECT id FROM dbo.demo", "dbo"),
                   "lint.sqlserver_nolock_hint") == nullptr,
          "QSQL065 must not flag normal SELECT");
  }

  // QSQL066: lint.oracle_rownum_with_order_by
  {
    check(findRule(runLint(c::Dialect::Oracle, "SELECT id FROM users WHERE ROWNUM <= 10 ORDER BY id"),
                   "lint.oracle_rownum_with_order_by") != nullptr,
          "QSQL066 must flag ROWNUM combined with ORDER BY in Oracle");
    check(findRule(runLint(c::Dialect::Oracle, "SELECT id FROM users WHERE ROWNUM <= 10"),
                   "lint.oracle_rownum_with_order_by") == nullptr,
          "QSQL066 must not flag ROWNUM without ORDER BY");
  }

  // QSQL067: lint.oracle_to_date_without_format
  {
    check(findRule(runLint(c::Dialect::Oracle, "SELECT TO_DATE('2026-01-01') FROM users"),
                   "lint.oracle_to_date_without_format") != nullptr,
          "QSQL067 must flag TO_DATE without format mask");
    check(findRule(runLint(c::Dialect::Oracle, "SELECT TO_DATE('2026-01-01', 'YYYY-MM-DD') FROM users"),
                   "lint.oracle_to_date_without_format") == nullptr,
          "QSQL067 must not flag TO_DATE with explicit format mask");
  }

  // QSQL068: lint.mysql_utf8_charset
  {
    const std::string sql = "CREATE TABLE t_utf (id INT PRIMARY KEY) DEFAULT CHARSET=utf8";
    const auto diags = runLint(c::Dialect::MySQL, sql, "public", {}, false);
    const auto *d = findRule(diags, "lint.mysql_utf8_charset");
    check(d != nullptr, "QSQL068 must flag CHARSET=utf8 in MySQL");
    const auto *qf = findFix(*d, "fix.charset_utf8_to_utf8mb4");
    check(qf != nullptr, "QSQL068 must offer fix.charset_utf8_to_utf8mb4");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "CREATE TABLE t_utf (id INT PRIMARY KEY) DEFAULT CHARSET=utf8mb4",
          "QSQL068 fix mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::MySQL, fixed, "public", {}, false), "lint.mysql_utf8_charset") == nullptr,
          "QSQL068 must clear after replacing utf8 with utf8mb4");
  }

  // QSQL069: lint.dml_limit_without_order_by
  {
    check(findRule(runLint(c::Dialect::MySQL, "DELETE FROM users WHERE status = 0 LIMIT 100"),
                   "lint.dml_limit_without_order_by") != nullptr,
          "QSQL069 must flag DELETE LIMIT without ORDER BY");
    check(findRule(runLint(c::Dialect::MySQL, "DELETE FROM users WHERE status = 0 ORDER BY id LIMIT 100"),
                   "lint.dml_limit_without_order_by") == nullptr,
          "QSQL069 must not flag DELETE LIMIT with ORDER BY");
  }

  // QSQL070: lint.pg_create_index_without_concurrently
  {
    const std::string sql = "CREATE INDEX idx_users_name ON users (name)";
    const auto diags = runLint(c::Dialect::PostgreSQL, sql, "public", {}, false);
    const auto *d = findRule(diags, "lint.pg_create_index_without_concurrently");
    check(d != nullptr, "QSQL070 must flag PostgreSQL CREATE INDEX without CONCURRENTLY");
    const auto *qf = findFix(*d, "fix.add_index_concurrently");
    check(qf != nullptr, "QSQL070 must offer fix.add_index_concurrently");
    const std::string fixed = applyEdits(sql, qf->edits);
    check(fixed == "CREATE INDEX CONCURRENTLY idx_users_name ON users (name)",
          "QSQL070 fix mismatch: " + fixed);
    check(findRule(runLint(c::Dialect::PostgreSQL, fixed, "public", {}, false),
                   "lint.pg_create_index_without_concurrently") == nullptr,
          "QSQL070 must clear after adding CONCURRENTLY");
  }

  // QSQL079: lint.order_by_random
  {
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY RANDOM()"),
                   "lint.order_by_random") != nullptr,
          "QSQL079 must flag ORDER BY RANDOM()");
    check(findRule(runLint(c::Dialect::MySQL, "SELECT id FROM users ORDER BY RAND()"),
                   "lint.order_by_random") != nullptr,
          "QSQL079 must flag ORDER BY RAND()");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY id"),
                   "lint.order_by_random") == nullptr,
          "QSQL079 must not flag normal ORDER BY");
  }

  // QSQL080: lint.natural_join
  {
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT * FROM users NATURAL JOIN orders"),
                   "lint.natural_join") != nullptr,
          "QSQL080 must flag NATURAL JOIN");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT u.id FROM users u JOIN orders o ON u.id = o.user_id"),
                   "lint.natural_join") == nullptr,
          "QSQL080 must not flag explicit JOIN");
  }

  // QSQL081: lint.float_equality_comparison
  {
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE score = 1.5"),
                   "lint.float_equality_comparison") != nullptr,
          "QSQL081 must flag FLOAT equality comparison");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE score > 1.5"),
                   "lint.float_equality_comparison") == nullptr,
          "QSQL081 must not flag FLOAT range comparison");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM orders WHERE amount = 1.5"),
                   "lint.float_equality_comparison") == nullptr,
          "QSQL081 must not flag DECIMAL equality comparison");
  }

  // QSQL082: lint.duplicate_case_when
  {
    check(findRule(runLint(c::Dialect::PostgreSQL,
                           "SELECT CASE WHEN status = 1 THEN 'a' WHEN STATUS=1 THEN 'b' ELSE 'c' END FROM users"),
                   "lint.duplicate_case_when") != nullptr,
          "QSQL082 must flag duplicate searched CASE WHEN conditions");
    check(findRule(runLint(c::Dialect::PostgreSQL,
                           "SELECT CASE status WHEN 1 THEN 'a' WHEN 1 THEN 'b' ELSE 'c' END FROM users"),
                   "lint.duplicate_case_when") != nullptr,
          "QSQL082 must flag duplicate simple CASE WHEN conditions");
    check(findRule(runLint(c::Dialect::PostgreSQL,
                           "SELECT CASE WHEN status = 1 THEN 'a' WHEN status = 2 THEN 'b' ELSE 'c' END FROM users"),
                   "lint.duplicate_case_when") == nullptr,
          "QSQL082 must not flag distinct CASE WHEN conditions");
  }

  // QSQL083: lint.alter_add_not_null_without_default
  {
    check(findRule(runLint(c::Dialect::PostgreSQL,
                           "ALTER TABLE users ADD COLUMN phone VARCHAR(20) NOT NULL",
                           "public", {}, false),
                   "lint.alter_add_not_null_without_default") != nullptr,
          "QSQL083 must flag ALTER TABLE ADD COLUMN NOT NULL without DEFAULT");
    check(findRule(runLint(c::Dialect::PostgreSQL,
                           "ALTER TABLE users ADD COLUMN phone VARCHAR(20) NOT NULL DEFAULT ''",
                           "public", {}, false),
                   "lint.alter_add_not_null_without_default") == nullptr,
          "QSQL083 must not flag ALTER TABLE ADD COLUMN NOT NULL with DEFAULT");
  }

  // QSQL084: lint.select_without_where_or_limit (opt-in)
  {
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users"),
                   "lint.select_without_where_or_limit") == nullptr,
          "QSQL084 must be off by default");
    o::LintOptions optIn;
    optIn.ruleSeverities["QSQL084"] = o::LintSeverity::Hint;
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users", "public", optIn),
                   "lint.select_without_where_or_limit") != nullptr,
          "QSQL084 must fire when explicitly enabled");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT COUNT(*) FROM users", "public", optIn),
                   "lint.select_without_where_or_limit") == nullptr,
          "QSQL084 must skip pure scalar aggregate SELECT COUNT(*)");
    check(findRule(runLint(c::Dialect::PostgreSQL, "SELECT id FROM users LIMIT 10", "public", optIn),
                   "lint.select_without_where_or_limit") == nullptr,
          "QSQL084 must not fire when LIMIT is present");
  }

  // QSQL085: lint.unused_cte_or_subquery_column + fix.remove_unused_output_column
  {
    auto runUnusedLint = [&](c::Dialect d, const std::string &sql, bool withCatalog = true) {
      const c::CatalogSnapshot *snapshot = withCatalog ? &cat : nullptr;
      c::LanguageOptions lo;
      lo.unreferencedOutputLimit = 64;
      c::NameResolutionContext dCtx{"app", "public", d};
      const auto comp = c::compile(d, sql, lo, snapshot, dCtx);
      check(comp && comp->syntaxValid, "QSQL085 query failed to parse: " + sql);
      return o::lintSql(d, sql, *comp, snapshot, dCtx, {});
    };

    // 1. CTE unused trailing column
    {
      const std::string sql = "WITH c AS (SELECT id, name FROM users) SELECT id FROM c";
      const auto diags = runUnusedLint(c::Dialect::PostgreSQL, sql);
      const auto *d = findRule(diags, "lint.unused_cte_or_subquery_column");
      check(d != nullptr && d->severity == c::DiagnosticSeverity::Hint,
            "QSQL085 must emit Hint for unused CTE output column");
      const auto *qf = findFix(*d, "fix.remove_unused_output_column");
      check(qf != nullptr, "QSQL085 must offer fix.remove_unused_output_column");
      const std::string fixed = applyEdits(sql, qf->edits);
      check(fixed == "WITH c AS (SELECT id FROM users) SELECT id FROM c",
            "QSQL085 CTE fix mismatch: " + fixed);
      check(findRule(runUnusedLint(c::Dialect::PostgreSQL, fixed),
                     "lint.unused_cte_or_subquery_column") == nullptr,
            "QSQL085 must clear after removing unused CTE column");
    }

    // 2. Derived subquery unused leading column
    {
      const std::string sql = "SELECT sub.name FROM (SELECT id, name FROM users) sub";
      const auto diags = runUnusedLint(c::Dialect::PostgreSQL, sql);
      const auto *d = findRule(diags, "lint.unused_cte_or_subquery_column");
      check(d != nullptr, "QSQL085 must flag unused derived subquery column");
      const auto *qf = findFix(*d, "fix.remove_unused_output_column");
      check(qf != nullptr, "QSQL085 subquery must offer fix.remove_unused_output_column");
      const std::string fixed = applyEdits(sql, qf->edits);
      check(fixed == "SELECT sub.name FROM (SELECT name FROM users) sub",
            "QSQL085 subquery fix mismatch: " + fixed);
    }

    // 3. CTE with explicit header column list removes BOTH header and body column
    {
      const std::string sql = "WITH c(uid, uname) AS (SELECT id, name FROM users) SELECT uid FROM c";
      const auto diags = runUnusedLint(c::Dialect::PostgreSQL, sql);
      const auto *d = findRule(diags, "lint.unused_cte_or_subquery_column");
      check(d != nullptr, "QSQL085 must flag unused column in CTE with explicit header");
      const auto *qf = findFix(*d, "fix.remove_unused_output_column");
      check(qf != nullptr, "QSQL085 CTE header must offer fix.remove_unused_output_column");
      const std::string fixed = applyEdits(sql, qf->edits);
      check(fixed == "WITH c(uid) AS (SELECT id FROM users) SELECT uid FROM c",
            "QSQL085 CTE header fix mismatch: " + fixed);
    }

    // 4. Works with missing table / no catalog when syntaxValid
    {
      const std::string sql = "WITH c AS (SELECT id, unused_col FROM missing_tbl) SELECT id FROM c";
      const auto diags = runUnusedLint(c::Dialect::PostgreSQL, sql, false);
      check(findRule(diags, "lint.unused_cte_or_subquery_column") != nullptr,
            "QSQL085 must fire without catalog when syntaxValid");
    }

    // 5. Never offers removal QuickFix when only 1 output column exists
    {
      const std::string sql = "WITH c AS (SELECT id FROM users) SELECT COUNT(*) FROM c";
      const auto diags = runUnusedLint(c::Dialect::PostgreSQL, sql);
      const auto *d = findRule(diags, "lint.unused_cte_or_subquery_column");
      check(d != nullptr, "QSQL085 should still highlight single unused output column");
      check(findFix(*d, "fix.remove_unused_output_column") == nullptr,
            "QSQL085 must not offer removal QuickFix for the only output column");
    }
  }
}
