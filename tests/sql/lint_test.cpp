#include "quesail/sql/optimizer/lint.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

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

} // namespace

int main() {
  try {
    c::MemoryCatalog cat;
    c::TableDefinition users{
        "app", "public", "users",
        {{"id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::NotNull}), true},
         {"age", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::Nullable}), false},
         {"username", c::ValueType::String, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::VarCharacter, c::Nullability::Nullable}), false},
         {"created_at", c::ValueType::String, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Date, c::Nullability::Nullable}), false}}};
    users.primaryKey = {"id"};
    users.primaryKeyKnown = true;
    cat.tables.push_back(users);

    c::TableDefinition orders{
        "app", "public", "orders",
        {{"order_id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::NotNull}), true},
         {"user_id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::Nullable}), false},
         {"status", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::Nullable}), false}}};
    orders.primaryKey = {"order_id"};
    orders.primaryKeyKnown = true;
    cat.tables.push_back(orders);

    const c::NameResolutionContext ctx{"app", "public", c::Dialect::PostgreSQL};
    auto runLint = [&](c::Dialect d, const std::string &sql, o::LintOptions opts = {}) {
      c::NameResolutionContext dCtx{"app", "public", d};
      const auto comp = c::compile(d, sql, {}, &cat, dCtx);
      check(comp && comp->syntaxValid, "Lint test query failed to parse: " + sql);
      return o::lintSql(d, sql, *comp, &cat, dCtx, opts);
    };

    // 1. lint.dml_without_where
    {
      const auto d1 = runLint(c::Dialect::PostgreSQL, "DELETE FROM users");
      const auto *r1 = findRule(d1, "lint.dml_without_where");
      check(r1 && r1->severity == c::DiagnosticSeverity::Warning, "DELETE without WHERE must warn");
      const auto d2 = runLint(c::Dialect::PostgreSQL, "UPDATE users SET age = 1");
      check(findRule(d2, "lint.dml_without_where") != nullptr, "UPDATE without WHERE must warn");
      const auto d3 = runLint(c::Dialect::PostgreSQL, "DELETE FROM users WHERE id = 1");
      check(findRule(d3, "lint.dml_without_where") == nullptr, "DELETE with WHERE must not trigger dml_without_where");
    }

    // 2. lint.select_star + Quick-Fix expansion
    {
      const std::string sql = "SELECT * FROM users";
      const auto diags = runLint(c::Dialect::PostgreSQL, sql);
      const auto *r = findRule(diags, "lint.select_star");
      check(r && r->severity == c::DiagnosticSeverity::Hint && !r->quickFixes.empty(),
            "SELECT * must emit Hint with expand quick fix");
      const std::string fixed = applyEdits(sql, r->quickFixes.front().edits);
      const auto recomp = c::compile(c::Dialect::PostgreSQL, fixed, {}, &cat, ctx);
      check(recomp && recomp->ok() && fixed.find('*') == std::string::npos,
            "SELECT * lint Quick-Fix must compile without '*'");
    }

    // 3. lint.non_sargable_predicate via RexArena::simplify + OptimizerDialectPolicy
    {
      const std::string sql = "SELECT id FROM users WHERE age + 1 = 10";
      const auto diags = runLint(c::Dialect::PostgreSQL, sql);
      const auto *r = findRule(diags, "lint.non_sargable_predicate");
      check(r && r->severity == c::DiagnosticSeverity::Warning && !r->quickFixes.empty(),
            "Arithmetic predicate on column must trigger non_sargable_predicate with Quick-Fix");
      const std::string fixed = applyEdits(sql, r->quickFixes.front().edits);
      check(fixed.find("age = 9") != std::string::npos,
            "RexSimplify should fold 'age + 1 = 10' -> 'age = 9', got: " + fixed);
      const auto recomp = c::compile(c::Dialect::PostgreSQL, fixed, {}, &cat, ctx);
      check(recomp && recomp->ok(), "Rewritten arithmetic predicate must compile");

      const std::string yearSql = "SELECT id FROM users WHERE YEAR(created_at) = 2026";
      const auto yDiags = runLint(c::Dialect::MySQL, yearSql);
      const auto *yr = findRule(yDiags, "lint.non_sargable_predicate");
      check(yr && !yr->quickFixes.empty(),
            "YEAR(created_at) = 2026 must emit non_sargable_predicate with Quick-Fix");
      const std::string yFixed = applyEdits(yearSql, yr->quickFixes.front().edits);
      check(yFixed.find("2026-01-01") != std::string::npos && yFixed.find("2027-01-01") != std::string::npos,
            "YEAR(created_at) = 2026 should rewrite via RexSimplify to half-open range, got: " + yFixed);
    }

    // 4. lint.or_chain_to_in via RexArena::simplify -> InList + renderSql
    {
      const std::string sql = "SELECT order_id FROM orders WHERE status = 1 OR status = 2 OR status = 3";
      const auto diags = runLint(c::Dialect::PostgreSQL, sql);
      const auto *r = findRule(diags, "lint.or_chain_to_in");
      check(r && r->severity == c::DiagnosticSeverity::Info && !r->quickFixes.empty(),
            "3+ OR equalities must trigger or_chain_to_in with IN-list Quick-Fix");
      const std::string fixed = applyEdits(sql, r->quickFixes.front().edits);
      check(fixed.find("IN (1, 2, 3)") != std::string::npos,
            "OR chain should simplify via RexArena to IN (1, 2, 3), got: " + fixed);
      const auto recomp = c::compile(c::Dialect::PostgreSQL, fixed, {}, &cat, ctx);
      check(recomp && recomp->ok(), "OR->IN Quick-Fix output must compile cleanly");
    }

    // 5. lint.constant_filter via RexArena::simplify
    {
      const std::string sqlTrue = "SELECT id FROM users WHERE 1 = 1";
      const auto dTrue = runLint(c::Dialect::PostgreSQL, sqlTrue);
      const auto *rt = findRule(dTrue, "lint.constant_filter");
      check(rt && rt->severity == c::DiagnosticSeverity::Warning && !rt->quickFixes.empty(),
            "WHERE 1 = 1 must warn constant_filter with removal Quick-Fix");
      const std::string fixed = applyEdits(sqlTrue, rt->quickFixes.front().edits);
      check(fixed == "SELECT id FROM users", "Constant WHERE removal got: " + fixed);

      const std::string sqlFalse = "SELECT id FROM users WHERE age = 1 AND age = 2";
      const auto dFalse = runLint(c::Dialect::PostgreSQL, sqlFalse);
      check(findRule(dFalse, "lint.constant_filter") != nullptr,
            "Contradictory WHERE must warn constant_filter via RexSimplify");
    }

    // 6. lint.null_comparison + Quick-Fix
    {
      const std::string sql = "SELECT id FROM users WHERE age = NULL";
      const auto diags = runLint(c::Dialect::PostgreSQL, sql);
      const auto *r = findRule(diags, "lint.null_comparison");
      check(r && r->severity == c::DiagnosticSeverity::Warning && !r->quickFixes.empty(),
            "= NULL must warn null_comparison with IS NULL Quick-Fix");
      const std::string fixed = applyEdits(sql, r->quickFixes.front().edits);
      check(fixed == "SELECT id FROM users WHERE age IS NULL", "Null comparison fix got: " + fixed);
      const auto recomp = c::compile(c::Dialect::PostgreSQL, fixed, {}, &cat, ctx);
      check(recomp && recomp->ok(), "IS NULL rewrite must compile cleanly");
    }

    // 7. lint.cross_join_implicit
    {
      const auto diags = runLint(c::Dialect::PostgreSQL, "SELECT u.id FROM users u, orders o");
      const auto *r = findRule(diags, "lint.cross_join_implicit");
      check(r && r->severity == c::DiagnosticSeverity::Warning, "Comma join must warn cross_join_implicit");
      const auto explicitCross = runLint(c::Dialect::PostgreSQL, "SELECT u.id FROM users u CROSS JOIN orders o");
      check(findRule(explicitCross, "lint.cross_join_implicit") == nullptr,
            "Explicit CROSS JOIN must not trigger cross_join_implicit");
    }

    // 8. lint.leading_wildcard_like
    {
      const auto diags = runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE username LIKE '%alice'");
      const auto *r = findRule(diags, "lint.leading_wildcard_like");
      check(r && r->severity == c::DiagnosticSeverity::Info,
            "LIKE '%alice' must emit leading_wildcard_like Info");
    }

    // 9. lint.unused_cte
    {
      const auto diags = runLint(c::Dialect::PostgreSQL,
                                 "WITH dead_cte AS (SELECT id FROM users), live_cte AS (SELECT id FROM users) SELECT id FROM live_cte");
      const auto *r = findRule(diags, "lint.unused_cte");
      check(r && r->severity == c::DiagnosticSeverity::Hint && r->message.find("dead_cte") != std::string::npos,
            "Unreferenced CTE must emit unused_cte Hint");
    }

    // 10. lint.order_by_ordinal + Quick-Fix
    {
      const std::string sql = "SELECT username AS uname FROM users ORDER BY 1";
      const auto diags = runLint(c::Dialect::PostgreSQL, sql);
      const auto *r = findRule(diags, "lint.order_by_ordinal");
      check(r && r->severity == c::DiagnosticSeverity::Hint && !r->quickFixes.empty(),
            "ORDER BY 1 must emit order_by_ordinal Hint with Quick-Fix");
      const std::string fixed = applyEdits(sql, r->quickFixes.front().edits);
      check(fixed == "SELECT username AS uname FROM users ORDER BY uname",
            "ORDER BY ordinal fix got: " + fixed);
    }

    // 11. disabledRules + maxDiagnostics filtering
    {
      o::LintOptions opts;
      opts.disabledRules.insert("lint.select_star");
      const auto diags = runLint(c::Dialect::PostgreSQL, "SELECT * FROM users WHERE age = NULL", opts);
      check(findRule(diags, "lint.select_star") == nullptr &&
                findRule(diags, "lint.null_comparison") != nullptr,
            "disabledRules must suppress only suppressed rules");
    }

    // 12. formatColumnLineage via RelMetadataQuery::columnOrigins
    {
      const std::string linSql = "WITH active AS (SELECT u.id, u.username FROM users u) SELECT a.username FROM active a";
      const auto comp = c::compile(c::Dialect::PostgreSQL, linSql, {}, &cat, ctx);
      check(comp && comp->ok() && !comp->model.roots.empty(), "Lineage query must compile");
      const auto &rootStmt = comp->model.at(comp->model.roots.front() - 1);
      const auto lin = o::formatColumnLineage(rootStmt, 0, comp->model);
      check(lin && lin->find("users.username") != std::string::npos,
            "formatColumnLineage must trace through CTE back to users.username");
    }

    std::cout << "PASS SQL static lint engine (all 10 rules, RexSimplify Quick-Fixes, lineage)\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL lint test: " << e.what() << '\n';
    return 1;
  }
}
