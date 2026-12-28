#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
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

    c::TableDefinition events{
        "app", "public", "events",
        {{"event_id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::NotNull}), true},
         {"tenant_id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::NotNull}), false},
         {"user_id", c::ValueType::Integer, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Integer, c::Nullability::Nullable}), false},
         {"created_at", c::ValueType::String, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::Date, c::Nullability::Nullable}), false},
         {"code", c::ValueType::String, std::make_shared<c::SqlType>(c::SqlType{c::TypeFamily::VarCharacter, c::Nullability::Nullable}), false}}};
    events.primaryKey = {"event_id"};
    events.primaryKeyKnown = true;
    events.indexPrefixes = {{"tenant_id", "user_id", "created_at"}, {"code"}};
    cat.tables.push_back(events);

    const c::NameResolutionContext ctx{"app", "public", c::Dialect::PostgreSQL};
    auto runLint = [&](c::Dialect d, const std::string &sql, o::LintOptions opts = {}) {
      c::NameResolutionContext dCtx{"app", "public", d};
      const auto comp = c::compile(d, sql, {}, &cat, dCtx);
      check(comp && comp->syntaxValid, "Lint test query failed to parse: " + sql);
      return o::lintSql(d, sql, *comp, &cat, dCtx, opts);
    };

    // 1. lint.dml_without_where
    {
      const std::string delSql = "DELETE\nFROM users";
      const auto d1 = runLint(c::Dialect::PostgreSQL, delSql);
      const auto *r1 = findRule(d1, "lint.dml_without_where");
      check(r1 && r1->severity == c::DiagnosticSeverity::Warning, "DELETE without WHERE must warn");
      check(delSql.substr(r1->range.begin, r1->range.end - r1->range.begin) == "DELETE",
            "DELETE without WHERE range must cover only DELETE");
      const std::string updSql = "UPDATE\n  users\nSET age = 1";
      const auto d2 = runLint(c::Dialect::PostgreSQL, updSql);
      const auto *r2 = findRule(d2, "lint.dml_without_where");
      check(r2 != nullptr, "UPDATE without WHERE must warn");
      check(updSql.substr(r2->range.begin, r2->range.end - r2->range.begin) == "UPDATE",
            "UPDATE without WHERE range must cover only UPDATE");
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

    // 13. lint.implicit_type_conversion + quote/unquote Quick-Fixes
    {
      const std::string strNumSql = "SELECT id FROM users WHERE username = 123";
      const auto d1 = runLint(c::Dialect::PostgreSQL, strNumSql);
      const auto *r1 = findRule(d1, "lint.implicit_type_conversion");
      check(r1 && r1->severity == c::DiagnosticSeverity::Warning && !r1->quickFixes.empty(),
            "String column compared to number must trigger implicit_type_conversion with Quick-Fix");
      check(applyEdits(strNumSql, r1->quickFixes.front().edits) == "SELECT id FROM users WHERE username = '123'",
            "Quote literal Quick-Fix must wrap 123 in quotes");

      const std::string numStrSql = "SELECT id FROM users WHERE age = '42'";
      const auto d2 = runLint(c::Dialect::PostgreSQL, numStrSql);
      const auto *r2 = findRule(d2, "lint.implicit_type_conversion");
      check(r2 && r2->severity == c::DiagnosticSeverity::Warning && !r2->quickFixes.empty(),
            "Integer column compared to numeric string must trigger implicit_type_conversion");
      check(applyEdits(numStrSql, r2->quickFixes.front().edits) == "SELECT id FROM users WHERE age = 42",
            "Unquote literal Quick-Fix must produce age = 42");

      const auto d3 = runLint(c::Dialect::PostgreSQL, "SELECT id FROM users WHERE created_at = 20260101");
      check(findRule(d3, "lint.implicit_type_conversion") != nullptr,
            "Date column compared to number must warn implicit_type_conversion");
    }

    // 14. lint.index_prefix_mismatch
    {
      const auto dBad = runLint(c::Dialect::PostgreSQL, "SELECT event_id FROM events WHERE user_id = 7");
      const auto *rb = findRule(dBad, "lint.index_prefix_mismatch");
      check(rb && rb->severity == c::DiagnosticSeverity::Info &&
                rb->message.find("tenant_id") != std::string::npos,
            "Filtering non-leading composite index column must warn index_prefix_mismatch");

      const auto dOk = runLint(c::Dialect::PostgreSQL,
                               "SELECT event_id FROM events WHERE tenant_id = 1 AND user_id = 7");
      check(findRule(dOk, "lint.index_prefix_mismatch") == nullptr,
            "Filtering leading composite index column alongside second key must not warn");

      const auto dLead = runLint(c::Dialect::PostgreSQL, "SELECT event_id FROM events WHERE code = 'ok'");
      check(findRule(dLead, "lint.index_prefix_mismatch") == nullptr,
            "Filtering column that leads an index must not warn");
    }

    // 15. lint.deep_offset_pagination
    {
      const auto dDeep = runLint(c::Dialect::PostgreSQL,
                                 "SELECT id FROM users ORDER BY id LIMIT 20 OFFSET 5000");
      const auto *rd = findRule(dDeep, "lint.deep_offset_pagination");
      check(rd && rd->severity == c::DiagnosticSeverity::Info,
            "OFFSET >= 1000 must emit deep_offset_pagination Info");
      const auto dShallow = runLint(c::Dialect::PostgreSQL,
                                    "SELECT id FROM users ORDER BY id LIMIT 20 OFFSET 20");
      check(findRule(dShallow, "lint.deep_offset_pagination") == nullptr,
            "Small OFFSET < 1000 must not emit deep_offset_pagination");
    }

    // 16. lint.group_by_non_aggregated + fix.add_to_group_by + PK exemption
    {
      const std::string gbSql = "SELECT age, username, COUNT(*) FROM users GROUP BY age";
      const auto dGb = runLint(c::Dialect::PostgreSQL, gbSql);
      const auto *rg = findRule(dGb, "lint.group_by_non_aggregated");
      check(rg && rg->severity == c::DiagnosticSeverity::Warning && !rg->quickFixes.empty(),
            "Ungrouped SELECT column must emit group_by_non_aggregated with Quick-Fix");
      const std::string fixed = applyEdits(gbSql, rg->quickFixes.front().edits);
      check(fixed == "SELECT age, username, COUNT(*) FROM users GROUP BY age, username",
            "add_to_group_by Quick-Fix got: " + fixed);
      const auto recomp = c::compile(c::Dialect::PostgreSQL, fixed, {}, &cat, ctx);
      check(recomp && recomp->ok(), "add_to_group_by output must compile cleanly");

      const auto dPk = runLint(c::Dialect::PostgreSQL,
                               "SELECT id, username, COUNT(*) FROM users GROUP BY id");
      check(findRule(dPk, "lint.group_by_non_aggregated") == nullptr,
            "Primary-key grouped query must not flag functionally determined columns");

      // SELECT * + GROUP BY on non-PK column flags ungrouped columns
      const std::string starGb = "SELECT * FROM users GROUP BY age";
      const auto dStar = runLint(c::Dialect::PostgreSQL, starGb);
      const auto *rsg = findRule(dStar, "lint.group_by_non_aggregated");
      check(rsg && rsg->severity == c::DiagnosticSeverity::Warning &&
                !rsg->quickFixes.empty() &&
                rsg->quickFixes.front().id == "fix.replace_star_with_group_by",
            "SELECT * with GROUP BY age must emit lint.group_by_non_aggregated + Quick-Fix");
      check(applyEdits(starGb, rsg->quickFixes.front().edits) ==
                "SELECT age FROM users GROUP BY age",
            "replace_star_with_group_by must replace '*' with GROUP BY columns");

      // SELECT * + GROUP BY id (PK covered) must not false-positive
      const auto dStarPk = runLint(c::Dialect::PostgreSQL,
                                   "SELECT * FROM users GROUP BY id");
      check(findRule(dStarPk, "lint.group_by_non_aggregated") == nullptr,
            "Single-table SELECT * with PK GROUP BY id must not warn");

      // Self-join alias collision: GROUP BY a.id must NOT exempt b.* or b.id
      const std::string selfJoinSql =
          "SELECT * FROM users a LEFT JOIN users b ON a.id = b.id "
          "WHERE a.id > 10 GROUP BY a.id HAVING a.id > 10";
      const auto dSelf = runLint(c::Dialect::PostgreSQL, selfJoinSql);
      const auto *rSelf = findRule(dSelf, "lint.group_by_non_aggregated");
      check(rSelf && rSelf->message.find("b.") != std::string::npos,
            "Self-join SELECT * with GROUP BY a.id must flag ungrouped b.* columns");

      const std::string selfJoinExplicit =
          "SELECT b.id FROM users a LEFT JOIN users b ON a.id = b.id GROUP BY a.id";
      const auto dSelfExp = runLint(c::Dialect::PostgreSQL, selfJoinExplicit);
      check(findRule(dSelfExp, "lint.group_by_non_aggregated") != nullptr,
            "Self-join explicit b.id with GROUP BY a.id must not be exempted by column name match");

      // Unknown table SELECT * + GROUP BY must still warn
      const auto dUnknown = runLint(c::Dialect::PostgreSQL,
                                    "SELECT * FROM unknown_tbl GROUP BY id");
      check(findRule(dUnknown, "lint.group_by_non_aggregated") != nullptr,
            "SELECT * on unknown schema with GROUP BY must warn");
    }

    // 17. lint.unused_cte -> fix.remove_unused_cte (single and multi CTE)
    {
      const std::string multi = "WITH dead AS (SELECT id FROM users), live AS (SELECT id FROM users) SELECT id FROM live";
      const auto dMulti = runLint(c::Dialect::PostgreSQL, multi);
      const auto *rm = findRule(dMulti, "lint.unused_cte");
      check(rm && !rm->quickFixes.empty() && rm->quickFixes.front().id == "fix.remove_unused_cte",
            "Unused CTE in multi-CTE query must expose fix.remove_unused_cte");
      const std::string fixedMulti = applyEdits(multi, rm->quickFixes.front().edits);
      const auto rcMulti = c::compile(c::Dialect::PostgreSQL, fixedMulti, {}, &cat, ctx);
      check(rcMulti && rcMulti->ok() && fixedMulti.find("dead") == std::string::npos,
            "Multi-CTE removal must compile and drop dead CTE, got: " + fixedMulti);

      const std::string single = "WITH dead AS (SELECT id FROM users) SELECT id FROM users";
      const auto dSingle = runLint(c::Dialect::PostgreSQL, single);
      const auto *rs = findRule(dSingle, "lint.unused_cte");
      check(rs && !rs->quickFixes.empty() && rs->quickFixes.front().id == "fix.remove_unused_cte",
            "Unused sole CTE must expose fix.remove_unused_cte");
      const std::string fixedSingle = applyEdits(single, rs->quickFixes.front().edits);
      const auto rcSingle = c::compile(c::Dialect::PostgreSQL, fixedSingle, {}, &cat, ctx);
      check(rcSingle && rcSingle->ok() && fixedSingle.find("WITH") == std::string::npos,
            "Single-CTE removal must compile and remove WITH clause, got: " + fixedSingle);
    }

    // 18. Inline suppression comments (-- quesail-lint-disable-next-line / disable-line / block / string non-suppression)
    {
      const auto s1 = runLint(c::Dialect::PostgreSQL,
                              "-- quesail-lint-disable-next-line lint.select_star\nSELECT * FROM users");
      check(findRule(s1, "lint.select_star") == nullptr,
            "disable-next-line must suppress specified rule on following line");

      const auto s2 = runLint(c::Dialect::PostgreSQL,
                              "SELECT * FROM users -- quesail-lint-disable-line all");
      check(findRule(s2, "lint.select_star") == nullptr,
            "disable-line all must suppress rules on same line");

      const auto s3 = runLint(c::Dialect::PostgreSQL,
                              "/* quesail-lint-disable-next-line lint.null_comparison */\nSELECT id FROM users WHERE age = NULL");
      check(findRule(s3, "lint.null_comparison") == nullptr,
            "Block comment disable-next-line must suppress rule");

      const auto sLit = runLint(c::Dialect::PostgreSQL,
                                "SELECT * FROM users WHERE username = '-- quesail-lint-disable-line all'");
      check(findRule(sLit, "lint.select_star") != nullptr,
            "Directive inside string literal must NEVER suppress lint rules");
    }

    // 19. Phase 20A: INSERT column list / arity, DISTINCT ORDER BY, duplicate alias, UNION arity
    {
      // 19a. lint.insert_without_column_list + fix.insert_add_column_list
      const std::string insNoCols = "INSERT INTO orders VALUES (1, 2, 3)";
      const auto dIns1 = runLint(c::Dialect::PostgreSQL, insNoCols);
      const auto *rInsCols = findRule(dIns1, "lint.insert_without_column_list");
      check(rInsCols && rInsCols->severity == c::DiagnosticSeverity::Hint &&
                !rInsCols->quickFixes.empty() && rInsCols->quickFixes.front().id == "fix.insert_add_column_list",
            "INSERT without column list must offer fix.insert_add_column_list");
      const std::string insFixed = applyEdits(insNoCols, rInsCols->quickFixes.front().edits);
      check(insFixed == "INSERT INTO orders (order_id, user_id, status) VALUES (1, 2, 3)",
            "fix.insert_add_column_list got: " + insFixed);
      const auto dInsFixed = runLint(c::Dialect::PostgreSQL, insFixed);
      check(findRule(dInsFixed, "lint.insert_without_column_list") == nullptr,
            "INSERT with explicit column list must not warn");

      // 19b. lint.insert_column_value_mismatch
      const auto dInsBad = runLint(c::Dialect::PostgreSQL, "INSERT INTO orders (order_id, user_id) VALUES (1)");
      check(findRule(dInsBad, "lint.insert_column_value_mismatch") != nullptr,
            "INSERT with fewer values than target columns must warn");
      check(findRule(dIns1, "lint.insert_column_value_mismatch") == nullptr,
            "INSERT matching table column count must not trigger arity mismatch");

      // 19c. lint.distinct_order_by_mismatch
      const auto dDistBad = runLint(c::Dialect::PostgreSQL,
                                    "SELECT DISTINCT age FROM users ORDER BY username");
      check(findRule(dDistBad, "lint.distinct_order_by_mismatch") != nullptr,
            "SELECT DISTINCT ordering by non-projected column must warn");
      const auto dDistOk = runLint(c::Dialect::PostgreSQL,
                                   "SELECT DISTINCT age, username FROM users ORDER BY username");
      check(findRule(dDistOk, "lint.distinct_order_by_mismatch") == nullptr,
            "SELECT DISTINCT ordering by projected column must not warn");

      // 19d. lint.duplicate_projection_alias
      const auto dDup = runLint(c::Dialect::PostgreSQL,
                                "SELECT id AS x, age AS x FROM users");
      check(findRule(dDup, "lint.duplicate_projection_alias") != nullptr,
            "Duplicate SELECT output alias must warn");
      const auto dUnique = runLint(c::Dialect::PostgreSQL,
                                   "SELECT id AS x, age AS y FROM users");
      check(findRule(dUnique, "lint.duplicate_projection_alias") == nullptr,
            "Distinct SELECT output aliases must not warn");

      // 19e. lint.union_branch_arity_mismatch
      const auto dUnionBad = runLint(c::Dialect::PostgreSQL,
                                     "SELECT id FROM users UNION SELECT order_id, user_id FROM orders");
      check(findRule(dUnionBad, "lint.union_branch_arity_mismatch") != nullptr,
            "UNION branch arity mismatch must warn");
      const auto dUnionOk = runLint(c::Dialect::PostgreSQL,
                                    "SELECT id FROM users UNION SELECT order_id FROM orders");
      check(findRule(dUnionOk, "lint.union_branch_arity_mismatch") == nullptr,
            "Matched UNION branch arity must not warn");
    }

    // 20. Phase 25: Unified LintRuleRegistry, JSON profile config & inline suppression
    {
      const auto &reg = o::LintRuleRegistry::instance();
      const auto rules = reg.allRules();
      check(rules.size() >= 19, "LintRuleRegistry must register all built-in rules");
      check(reg.findRule("lint.select_star") && reg.findRule("QSQL002") &&
                reg.findRule("QSQL002")->id == "lint.select_star",
            "Registry lookup must work by both rule ID and QSQL code");

      // Severity override by QSQL code & rule ID
      o::LintOptions sevOpts;
      sevOpts.ruleSeverities["QSQL002"] = o::LintSeverity::Error;
      sevOpts.ruleSeverities["lint.null_comparison"] = o::LintSeverity::Off;
      const auto comp = c::compile(c::Dialect::PostgreSQL,
                                   "SELECT * FROM users WHERE age = NULL", {}, &cat,
                                   {"app", "public", c::Dialect::PostgreSQL});
      const auto dSev = o::lintSql(c::Dialect::PostgreSQL,
                                   "SELECT * FROM users WHERE age = NULL", *comp, &cat,
                                   {"app", "public", c::Dialect::PostgreSQL}, sevOpts);
      const auto *starSev = findRule(dSev, "lint.select_star");
      check(starSev && starSev->severity == c::DiagnosticSeverity::Error,
            "Severity override via QSQL002 must elevate lint.select_star to Error");
      check(findRule(dSev, "lint.null_comparison") == nullptr,
            "LintSeverity::Off must suppress lint.null_comparison");

      // JSON config parsing
      std::string jsonErr;
      const auto parsed = o::LintOptions::parseJsonConfig(R"({
        "enabled": true,
        "maxDiagnostics": 16,
        "respectInlineSuppressions": false,
        "disabledRules": ["lint.order_by_ordinal"],
        "rules": {
          "QSQL002": "warning",
          "lint.dml_without_where": "error"
        }
      })", &jsonErr);
      check(parsed.has_value() && jsonErr.empty(), "Valid JSON lint config must parse cleanly");
      check(parsed->maxDiagnostics == 16 && !parsed->respectInlineSuppressions &&
                parsed->disabledRules.count("lint.order_by_ordinal") == 1 &&
                parsed->ruleSeverities.at("QSQL002") == o::LintSeverity::Warning &&
                parsed->ruleSeverities.at("lint.dml_without_where") == o::LintSeverity::Error,
            "Parsed LintOptions fields must match JSON config");

      std::string badErr;
      check(!o::LintOptions::parseJsonConfig("{\"rules\": {\"QSQL002\": \"bogus\"}}", &badErr).has_value() &&
                !badErr.empty(),
            "Invalid severity in JSON lint config must fail with diagnostic message");

      // Inline suppression (-- quesail-disable-next-line, -- quesail-disable-line, /* quesail-disable */ ... /* quesail-enable */)
      const auto sNext = runLint(c::Dialect::PostgreSQL,
                                 "-- quesail-disable-next-line QSQL002\nSELECT * FROM users");
      check(findRule(sNext, "lint.select_star") == nullptr,
            "quesail-disable-next-line by QSQL code must suppress rule");

      const auto sSame = runLint(c::Dialect::PostgreSQL,
                                 "SELECT * FROM users -- quesail-disable-line lint.select_star");
      check(findRule(sSame, "lint.select_star") == nullptr,
            "quesail-disable-line by rule ID must suppress rule");

      const std::string blkSql =
          "/* quesail-disable QSQL002 */\n"
          "SELECT * FROM users;\n"
          "/* quesail-enable QSQL002 */\n"
          "SELECT * FROM orders;";
      const auto dBlk = runLint(c::Dialect::PostgreSQL, blkSql);
      check(dBlk.size() == 1 && dBlk.front().ruleId == "lint.select_star" &&
                dBlk.front().range.begin > blkSql.find("orders") - 20,
            "Block quesail-disable/enable must suppress only the enclosed SELECT *");

      // respectInlineSuppressions = false bypasses suppression comments
      const std::string lineSql = "SELECT * FROM users";
      const auto dWithFix = runLint(c::Dialect::PostgreSQL, lineSql);
      const auto *starDiag = findRule(dWithFix, "lint.select_star");
      check(starDiag != nullptr, "SELECT * must emit lint.select_star");
      const c::QuickFix *supFix = nullptr;
      for (const auto &qf : starDiag->quickFixes) {
        if (qf.id == "fix.suppress_lint_line") supFix = &qf;
      }
      check(supFix != nullptr, "Emitted lint diagnostic must offer fix.suppress_lint_line");
      const std::string suppressedSql = applyEdits(lineSql, supFix->edits);
      const auto dAfterFix = runLint(c::Dialect::PostgreSQL, suppressedSql);
      check(findRule(dAfterFix, "lint.select_star") == nullptr,
            "Applying fix.suppress_lint_line must silence lint.select_star");
      const auto compSup = c::compile(c::Dialect::PostgreSQL, suppressedSql, {}, &cat,
                                      {"app", "public", c::Dialect::PostgreSQL});
      const auto dBypass = o::lintSql(c::Dialect::PostgreSQL, suppressedSql, *compSup, &cat,
                                      {"app", "public", c::Dialect::PostgreSQL}, *parsed);
      check(findRule(dBypass, "lint.select_star") != nullptr,
            "respectInlineSuppressions = false must bypass inline suppression");
    }

    // 21. Phase 32 + 43 + 46 + Arch v2 + Semantic traps + MariaDB + v13 Proc SSA: 58-rule LintRuleRegistry (QSQL001-QSQL055, QSQL071-QSQL073) & flat rule JSON config
    {
      const auto &reg = o::LintRuleRegistry::instance();
      const auto allRules = reg.allRules();
      check(allRules.size() == 84,
            "LintRuleRegistry must register 84 rules (QSQL001-QSQL084), got: " +
                std::to_string(allRules.size()));
      check(reg.findRule("QSQL056") && reg.findRule("lint.missing_statement_semicolon"),
            "Registry must expose QSQL056 / lint.missing_statement_semicolon");
      for (int code = 57; code <= 70; ++code) {
        const std::string qcode = "QSQL0" + std::to_string(code);
        check(reg.findRule(qcode).has_value(), "Registry must expose " + qcode);
      }
      for (int code = 79; code <= 84; ++code) {
        const std::string qcode = "QSQL0" + std::to_string(code);
        check(reg.findRule(qcode).has_value(), "Registry must expose " + qcode);
      }
      check(reg.findRule("QSQL020") && reg.findRule("QSQL040") &&
                reg.findRule("QSQL041") && reg.findRule("QSQL044") &&
                reg.findRule("QSQL045") && reg.findRule("QSQL046") &&
                reg.findRule("QSQL047") && reg.findRule("QSQL048") &&
                reg.findRule("QSQL071") && reg.findRule("QSQL072") &&
                reg.findRule("QSQL073") &&
                reg.findRule("QSQL049") && reg.findRule("QSQL050") &&
                reg.findRule("QSQL051") && reg.findRule("QSQL052") &&
                reg.findRule("QSQL053"),
            "Registry must expose QSQL020 through QSQL053 and QSQL071-QSQL073");

      std::string flatErr;
      const auto flatOpts = o::LintOptions::parseJsonConfig(
          R"({"QSQL002":"error","QSQL020":"off"})", &flatErr);
      check(flatOpts.has_value() && flatErr.empty() &&
                flatOpts->ruleSeverities.at("QSQL002") == o::LintSeverity::Error &&
                flatOpts->ruleSeverities.at("QSQL020") == o::LintSeverity::Off,
            "Flat JSON rule severity overrides must parse cleanly");

      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM orders)"),
                     "lint.not_in_subquery") != nullptr,
            "QSQL020 not_in_subquery must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT u.id FROM users u, orders o WHERE u.id = o.user_id"),
                     "lint.implicit_comma_join") != nullptr,
            "QSQL021 implicit_comma_join must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT id FROM users WHERE age = age"),
                     "lint.self_comparison") != nullptr,
            "QSQL022 self_comparison must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT COUNT(1) FROM users"),
                     "lint.count_const_literal") != nullptr,
            "QSQL026 count_const_literal must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT id FROM users WHERE username = ''"),
                     "lint.empty_string_comparison") != nullptr,
            "QSQL035 empty_string_comparison must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "DELETE FROM users WHERE 1 = 1"),
                     "lint.delete_all_via_where_true") != nullptr,
            "QSQL038 delete_all_via_where_true must fire");
      check(findRule(runLint(c::Dialect::PostgreSQL,
                             "SELECT id FROM users LIMIT 10"),
                     "lint.offset_without_order_by") != nullptr,
            "QSQL040 offset_without_order_by must fire");
    }

    // 22. Phase 43: Procedural CFG & Dataflow Lint Analyzer (QSQL041-QSQL044)
    {
      // 22a. PL/pgSQL unused, uninitialized, unreachable, and unclosed cursor
      const std::string pgProc =
          "CREATE OR REPLACE FUNCTION check_proc(p_in INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
          "DECLARE\n"
          "  v_unused INT := 1;\n"
          "  v_uninit INT;\n"
          "  v_init INT;\n"
          "  c_users CURSOR FOR SELECT id FROM users;\n"
          "BEGIN\n"
          "  IF p_in > 0 THEN\n"
          "    v_init := 10;\n"
          "  ELSE\n"
          "    v_init := 20;\n"
          "  END IF;\n"
          "  OPEN c_users;\n"
          "  RETURN v_uninit + v_init;\n"
          "  v_init := 99;\n"
          "END;\n"
          "$$;";
      const auto pgFlow = o::analyzeProceduralSql(c::Dialect::PostgreSQL, pgProc, {}, &cat);
      check(findRule(pgFlow, "lint.proc_unused_variable") != nullptr,
            "QSQL041 must flag unused v_unused");
      const auto *uninitDiag = findRule(pgFlow, "lint.proc_uninitialized_variable");
      check(uninitDiag != nullptr && uninitDiag->message.find("v_uninit") != std::string::npos,
            "QSQL042 must flag uninitialized v_uninit");
      // v_init initialized in both IF/ELSE branches must NOT trigger QSQL042
      for (const auto &d : pgFlow) {
        if (d.ruleId == "lint.proc_uninitialized_variable") {
          check(d.message.find("v_init") == std::string::npos,
                "QSQL042 must not false-positive when both IF/ELSE branches initialize variable");
        }
      }
      check(findRule(pgFlow, "lint.proc_unreachable_code") != nullptr,
            "QSQL043 must flag unreachable assignment after RETURN");
      check(findRule(pgFlow, "lint.proc_unclosed_cursor") != nullptr,
            "QSQL044 must flag unclosed cursor c_users");

      // Also verify analyzeProceduralFlow directly over compileRoutine + severity override
      const auto rc = c::compileRoutine(c::Dialect::PostgreSQL, pgProc, {}, &cat);
      check(rc.model.rootBody != 0 && !rc.model.nodes.empty(),
            "compileRoutine must build RoutineModel for PL/pgSQL test");
      o::LintOptions errOpts;
      errOpts.ruleSeverities["QSQL041"] = o::LintSeverity::Error;
      const auto pgFlowDirect = o::analyzeProceduralFlow(rc, pgProc, errOpts);
      const auto *rUnusedErr = findRule(pgFlowDirect, "lint.proc_unused_variable");
      check(rUnusedErr && rUnusedErr->severity == c::DiagnosticSeverity::Error,
            "QSQL041 severity override must apply in analyzeProceduralFlow");

      // 22b. Properly initialized & closed cursor yields zero QSQL041-QSQL044 warnings
      const std::string pgClean =
          "CREATE FUNCTION clean_proc(p_in INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
          "DECLARE\n"
          "  v_val INT := 0;\n"
          "  c_u CURSOR FOR SELECT id FROM users;\n"
          "BEGIN\n"
          "  OPEN c_u;\n"
          "  FETCH c_u INTO v_val;\n"
          "  CLOSE c_u;\n"
          "  RETURN COALESCE(v_val, p_in);\n"
          "END;\n"
          "$$;";
      const auto cleanDiags = o::analyzeProceduralSql(c::Dialect::PostgreSQL, pgClean, {}, &cat);
      check(cleanDiags.empty(), "Clean PL/pgSQL routine must emit zero procedural flow warnings");

      // 22c. Inline suppression works cleanly
      const std::string pgSup =
          "CREATE FUNCTION sup_proc() RETURNS INT LANGUAGE plpgsql AS $$\n"
          "DECLARE\n"
          "  v_unused INT := 1; -- quesail-disable-line lint.proc_unused_variable\n"
          "BEGIN\n"
          "  RETURN 1;\n"
          "END;\n"
          "$$;";
      const auto supDiags = o::analyzeProceduralSql(c::Dialect::PostgreSQL, pgSup, {}, &cat);
      check(findRule(supDiags, "lint.proc_unused_variable") == nullptr,
            "Inline quesail-disable-line must suppress QSQL041");

      // 22d. Oracle PL/SQL routine coverage (unused + unreachable + unclosed cursor)
      const std::string oraProc =
          "CREATE PROCEDURE ora_proc IS\n"
          "  v_dead NUMBER := 5;\n"
          "  CURSOR c_ord IS SELECT order_id FROM orders;\n"
          "BEGIN\n"
          "  OPEN c_ord;\n"
          "  RETURN;\n"
          "  v_dead := 10;\n"
          "END;";
      const auto oraDiags = o::analyzeProceduralSql(c::Dialect::Oracle, oraProc, {}, &cat);
      check(findRule(oraDiags, "lint.proc_unused_variable") != nullptr,
            "Oracle PL/SQL unused variable must fire");
      check(findRule(oraDiags, "lint.proc_unreachable_code") != nullptr,
            "Oracle PL/SQL unreachable statement must fire");
      check(findRule(oraDiags, "lint.proc_unclosed_cursor") != nullptr,
            "Oracle PL/SQL unclosed cursor must fire");
    }

    // 23. Phase 46: Procedural rules QSQL045-QSQL047
    {
      const c::NameResolutionContext oraCtx{"app", "public", c::Dialect::Oracle};

      // QSQL045: Variable/column shadowing when unqualified name matches both local var/param and column
      const std::string pgShadow =
          "CREATE FUNCTION shadow_fn(p_id INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
          "DECLARE\n"
          "  id INT := 1;\n"
          "  v_res INT := 0;\n"
          "BEGIN\n"
          "  SELECT count(*) INTO v_res FROM users WHERE id = p_id;\n"
          "  RETURN COALESCE(v_res, id);\n"
          "END;\n"
          "$$;";
      const auto shadowDiags = o::analyzeProceduralSql(c::Dialect::PostgreSQL, pgShadow, {}, &cat, ctx);
      check(findRule(shadowDiags, "lint.proc_variable_column_shadowing") != nullptr,
            "QSQL045 must warn on unqualified identifier matching both variable and table column");

      const std::string pgQualified =
          "CREATE FUNCTION qual_fn(p_id INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
          "DECLARE\n"
          "  id INT := 1;\n"
          "  v_res INT := 0;\n"
          "BEGIN\n"
          "  SELECT u.id INTO v_res FROM users u WHERE u.id = p_id;\n"
          "  RETURN COALESCE(v_res, id);\n"
          "END;\n"
          "$$;";
      const auto qualDiags = o::analyzeProceduralSql(c::Dialect::PostgreSQL, pgQualified, {}, &cat, ctx);
      check(findRule(qualDiags, "lint.proc_variable_column_shadowing") == nullptr,
            "QSQL045 must not fire when table columns are explicitly qualified");

      // QSQL046: Oracle SELECT INTO without enclosing EXCEPTION handler
      const std::string oraNoHandler =
          "CREATE PROCEDURE fetch_user(p_id NUMBER) IS\n"
          "  v_name VARCHAR2(100);\n"
          "BEGIN\n"
          "  SELECT username INTO v_name FROM users WHERE id = p_id;\n"
          "END;";
      const auto noHandlerDiags = o::analyzeProceduralSql(c::Dialect::Oracle, oraNoHandler, {}, &cat, oraCtx);
      check(findRule(noHandlerDiags, "lint.proc_select_into_no_handler") != nullptr,
            "QSQL046 must fire for SELECT INTO without EXCEPTION handler");

      const std::string oraWithHandler =
          "CREATE PROCEDURE fetch_user_safe(p_id NUMBER) IS\n"
          "  v_name VARCHAR2(100);\n"
          "BEGIN\n"
          "  SELECT username INTO v_name FROM users WHERE id = p_id;\n"
          "EXCEPTION\n"
          "  WHEN NO_DATA_FOUND THEN\n"
          "    v_name := NULL;\n"
          "END;";
      const auto withHandlerDiags =
          o::analyzeProceduralSql(c::Dialect::Oracle, oraWithHandler, {}, &cat, oraCtx);
      check(findRule(withHandlerDiags, "lint.proc_select_into_no_handler") == nullptr,
            "QSQL046 must not fire when SELECT INTO is enclosed in an EXCEPTION handler");

      // QSQL047: COMMIT inside procedural loop vs outside loop
      const std::string oraCommitLoop =
          "CREATE PROCEDURE batch_loop IS\n"
          "BEGIN\n"
          "  FOR i IN 1..10 LOOP\n"
          "    INSERT INTO users (id) VALUES (i);\n"
          "    COMMIT;\n"
          "  END LOOP;\n"
          "END;";
      const auto commitLoopDiags = o::analyzeProceduralSql(c::Dialect::Oracle, oraCommitLoop, {}, &cat, oraCtx);
      check(findRule(commitLoopDiags, "lint.proc_commit_in_loop") != nullptr,
            "QSQL047 must warn on COMMIT inside a procedural loop");

      const std::string oraCommitOutside =
          "CREATE PROCEDURE batch_once IS\n"
          "BEGIN\n"
          "  FOR i IN 1..10 LOOP\n"
          "    INSERT INTO users (id) VALUES (i);\n"
          "  END LOOP;\n"
          "  COMMIT;\n"
          "END;";
      const auto commitOutsideDiags =
          o::analyzeProceduralSql(c::Dialect::Oracle, oraCommitOutside, {}, &cat, oraCtx);
      check(findRule(commitOutsideDiags, "lint.proc_commit_in_loop") == nullptr,
            "QSQL047 must not fire when COMMIT is outside the loop");
    }

    // 24. Declarative custom Lint rule DSL (JSON & YAML rule packs)
    {
      const std::string yamlPack =
          "# Team SQL standards\n"
          "enabled: true\n"
          "disabledRules:\n"
          "  - lint.select_star\n"
          "customRules:\n"
          "  - id: team.ban_nvl\n"
          "    kind: banned_function\n"
          "    severity: error\n"
          "    dialects: [oracle, postgresql]\n"
          "    functions: [NVL]\n"
          "    message: \"Use COALESCE instead of {{match}}\"\n"
          "    quickFix:\n"
          "      title: \"Replace with COALESCE\"\n"
          "      position: replace\n"
          "      replacement: \"COALESCE\"\n"
          "  - id: team.no_cross_join\n"
          "    kind: banned_keyword\n"
          "    severity: warning\n"
          "    keywords: [\"CROSS JOIN\"]\n"
          "  - id: team.no_select_star_cst\n"
          "    kind: cst_node\n"
          "    severity: info\n"
          "    nodeKinds: [SelectClause]\n"
          "    textContains: \"*\"\n"
          "  - id: team.table_prefix\n"
          "    kind: naming_convention\n"
          "    target: table\n"
          "    requiredPrefix: \"t_\"\n"
          "    caseStyle: snake_case\n"
          "    severity: warning\n"
          "    quickFix:\n"
          "      title: \"Prefix with t_\"\n"
          "      position: before\n"
          "      replacement: \"{{prefix}}\"\n"
          "  - id: team.table_comment\n"
          "    kind: require_table_comment\n"
          "    requireColumnComments: true\n"
          "    severity: warning\n"
          "    quickFix:\n"
          "      title: \"Add table comment\"\n"
          "      position: append_statement\n"
          "      replacement: \" COMMENT='TODO'\"\n";
      std::string parseErr;
      const auto yamlOpts = o::LintOptions::parseConfig(yamlPack, &parseErr);
      check(yamlOpts.has_value(), "YAML rule pack must parse: " + parseErr);
      check(yamlOpts->customRules.size() == 5, "YAML pack must load 5 custom rules");

      const std::string qSql =
          "SELECT *, NVL(a, 0) FROM users u CROSS JOIN orders o;";
      const auto qComp = c::compile(c::Dialect::PostgreSQL, qSql, {}, &cat, ctx);
      const auto qDiags = o::lintSql(c::Dialect::PostgreSQL, qSql, *qComp, &cat, ctx, *yamlOpts);
      const auto *nvlDiag = findRule(qDiags, "team.ban_nvl");
      check(nvlDiag != nullptr && nvlDiag->severity == c::DiagnosticSeverity::Error &&
                !nvlDiag->quickFixes.empty() &&
                nvlDiag->quickFixes.front().edits.front().replacement == "COALESCE",
            "team.ban_nvl must fire with COALESCE quickFix");
      check(findRule(qDiags, "team.no_cross_join") != nullptr,
            "team.no_cross_join must fire on CROSS JOIN");
      check(findRule(qDiags, "team.no_select_star_cst") != nullptr,
            "team.no_select_star_cst must fire on SelectClause containing '*'");
      check(findRule(qDiags, "lint.select_star") == nullptr,
            "disabledRules in YAML pack must suppress lint.select_star");

      // Dialect filter: oracle/postgresql rule must NOT fire on MySQL
      const auto myComp = c::compile(c::Dialect::MySQL, "SELECT NVL(a, 0) FROM users;");
      const auto myDiags = o::lintSql(c::Dialect::MySQL, "SELECT NVL(a, 0) FROM users;", *myComp, nullptr, {}, *yamlOpts);
      check(findRule(myDiags, "team.ban_nvl") == nullptr,
            "dialect filter must skip team.ban_nvl on MySQL");

      // Inline suppression works for custom rules too
      const std::string supSql = "SELECT NVL(a, 0) FROM users; -- quesail-disable-line team.ban_nvl";
      const auto supComp = c::compile(c::Dialect::PostgreSQL, supSql);
      const auto supDiags = o::lintSql(c::Dialect::PostgreSQL, supSql, *supComp, nullptr, {}, *yamlOpts);
      check(findRule(supDiags, "team.ban_nvl") == nullptr,
            "quesail-disable-line must suppress custom rule team.ban_nvl");

      // Naming convention + table/column comment checks + quickFix templates
      const std::string badDdl = "CREATE TABLE BadUsers (id INT, name VARCHAR(32));";
      const auto badComp = c::compile(c::Dialect::MySQL, badDdl);
      const auto badDiags = o::lintSql(c::Dialect::MySQL, badDdl, *badComp, nullptr, {}, *yamlOpts);
      const auto *prefixDiag = findRule(badDiags, "team.table_prefix");
      check(prefixDiag != nullptr && !prefixDiag->quickFixes.empty() &&
                prefixDiag->quickFixes.front().edits.front().replacement == "t_",
            "team.table_prefix must flag BadUsers with t_ prefix quickFix");
      const auto *commentDiag = findRule(badDiags, "team.table_comment");
      check(commentDiag != nullptr && !commentDiag->quickFixes.empty(),
            "team.table_comment must flag table/columns without COMMENT");

      // Valid table with prefix and comments passes
      const std::string goodDdl =
          "CREATE TABLE t_users (id INT COMMENT 'pk', name VARCHAR(32) COMMENT 'n') COMMENT='users';";
      const auto goodComp = c::compile(c::Dialect::MySQL, goodDdl);
      const auto goodDiags = o::lintSql(c::Dialect::MySQL, goodDdl, *goodComp, nullptr, {}, *yamlOpts);
      check(findRule(goodDiags, "team.table_prefix") == nullptr,
            "t_users must satisfy team.table_prefix");
      check(findRule(goodDiags, "team.table_comment") == nullptr,
            "table & columns with COMMENT must satisfy team.table_comment");

      // JSON custom rule pack via legacy parseJsonConfig path (Desktop/LSP compatibility)
      const std::string jsonPack = R"({
        "customRules": [{
          "id": "team.ban_sleep",
          "kind": "banned_function",
          "functions": ["PG_SLEEP"],
          "severity": "error"
        }]
      })";
      const auto jsonOpts = o::LintOptions::parseJsonConfig(jsonPack, &parseErr);
      check(jsonOpts.has_value() && jsonOpts->customRules.size() == 1,
            "parseJsonConfig must support customRules JSON packs: " + parseErr);
    }

    // QSQL036: lint.select_for_update_without_where respects same-level LIMIT
    {
      const auto subWithLimit = runLint(
          c::Dialect::PostgreSQL,
          "SELECT * FROM (SELECT * FROM users ORDER BY id LIMIT 3 FOR UPDATE) t;");
      check(findRule(subWithLimit, "lint.select_for_update_without_where") == nullptr,
            "subquery ORDER BY ... LIMIT 3 FOR UPDATE must not warn select_for_update_without_where");
      const auto topWithLimit = runLint(
          c::Dialect::PostgreSQL,
          "SELECT id FROM users ORDER BY id LIMIT 3 FOR UPDATE;");
      check(findRule(topWithLimit, "lint.select_for_update_without_where") == nullptr,
            "top-level ORDER BY ... LIMIT 3 FOR UPDATE must not warn select_for_update_without_where");
      const auto noWhereNoLimit = runLint(
          c::Dialect::PostgreSQL,
          "SELECT id FROM users FOR UPDATE;");
      check(findRule(noWhereNoLimit, "lint.select_for_update_without_where") != nullptr,
            "SELECT ... FOR UPDATE without WHERE or LIMIT must still warn");
      const auto innerNoLimit = runLint(
          c::Dialect::PostgreSQL,
          "SELECT * FROM (SELECT id FROM users ORDER BY id FOR UPDATE) t LIMIT 3;");
      check(findRule(innerNoLimit, "lint.select_for_update_without_where") != nullptr,
            "subquery FOR UPDATE without WHERE/LIMIT must still warn even when outer query has LIMIT");
    }

    // QSQL056: lint.missing_statement_semicolon on unseparated consecutive top-level statements
    {
      const std::string tsqlScript =
          "CREATE TABLE dbo.demo (id INT, name NVARCHAR(20));\n"
          "INSERT INTO dbo.demo VALUES (1, N'a'), (2, N'b'), (3, N'c');\n"
          "\n"
          "UPDATE dbo.demo SET name = N'x' WHERE id = 1\n"
          "SELECT id, name FROM dbo.demo";
      const auto tsqlDiags = runLint(c::Dialect::SQLServer, tsqlScript);
      int qsql056Count = 0;
      const c::Diagnostic *qsql056Diag = nullptr;
      for (const auto &d : tsqlDiags) {
        if (d.ruleId == "lint.missing_statement_semicolon") {
          ++qsql056Count;
          qsql056Diag = &d;
        }
      }
      check(qsql056Count == 1 && qsql056Diag != nullptr,
            "QSQL056 must fire once for unseparated UPDATE + SELECT in SQL Server");
      check(qsql056Diag->severity == c::DiagnosticSeverity::Hint,
            "QSQL056 default severity must be Hint");
      const std::size_t selectPos = tsqlScript.find("SELECT id");
      check(qsql056Diag->range.begin == selectPos &&
                qsql056Diag->range.end == selectPos + 6,
            "QSQL056 must highlight the SELECT keyword");
      const c::QuickFix *insertSemiFix = nullptr;
      for (const auto &qf : qsql056Diag->quickFixes) {
        if (qf.id == "fix.insert_statement_semicolon") insertSemiFix = &qf;
      }
      check(insertSemiFix != nullptr,
            "QSQL056 must provide fix.insert_statement_semicolon quick fix");
      const std::string fixedSql = applyEdits(tsqlScript, insertSemiFix->edits);
      check(fixedSql.find("WHERE id = 1;") != std::string::npos,
            "Applying fix.insert_statement_semicolon must append ';' after preceding statement");
      check(findRule(runLint(c::Dialect::SQLServer, fixedSql),
                     "lint.missing_statement_semicolon") == nullptr,
            "Re-linting after inserting ';' must not emit QSQL056");

      const std::string goSeparated =
          "UPDATE dbo.demo SET name = N'x' WHERE id = 1\n"
          "GO\n"
          "SELECT id, name FROM dbo.demo";
      check(findRule(runLint(c::Dialect::SQLServer, goSeparated),
                     "lint.missing_statement_semicolon") == nullptr,
            "GO batch separator must not trigger QSQL056");

      const std::string trailingComment =
          "UPDATE dbo.demo SET name = N'x' WHERE id = 1 -- note\n"
          "SELECT id, name FROM dbo.demo";
      const auto commentDiags = runLint(c::Dialect::SQLServer, trailingComment);
      const auto *commentDiag = findRule(commentDiags, "lint.missing_statement_semicolon");
      check(commentDiag != nullptr,
            "Trailing inline comment must not hide missing ';' before next statement");
      const c::QuickFix *commentFix = nullptr;
      for (const auto &qf : commentDiag->quickFixes) {
        if (qf.id == "fix.insert_statement_semicolon") commentFix = &qf;
      }
      check(commentFix != nullptr &&
                applyEdits(trailingComment, commentFix->edits)
                        .find("WHERE id = 1; -- note") != std::string::npos,
            "fix.insert_statement_semicolon must insert ';' before trailing inline comment");

      const std::string suppressed =
          "UPDATE dbo.demo SET name = N'x' WHERE id = 1\n"
          "SELECT id, name FROM dbo.demo -- quesail-disable-line QSQL056";
      check(findRule(runLint(c::Dialect::SQLServer, suppressed),
                     "lint.missing_statement_semicolon") == nullptr,
            "Inline quesail-disable-line QSQL056 must suppress missing semicolon hint");
    }

    extern void runExtendedLintRuleTests();
    runExtendedLintRuleTests();

    std::cout << "PASS SQL static lint engine (84 rules + custom JSON/YAML DSL + procedural CFG, RexSimplify Quick-Fixes, lineage, suppression)\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL lint test: " << e.what() << '\n';
    return 1;
  }
}
