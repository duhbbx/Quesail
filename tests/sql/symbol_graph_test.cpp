#include "quesail/sql/compiler/symbol_graph.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace quesail::sql::compiler;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) throw std::runtime_error(msg);
}

std::string applyEdits(std::string sql, const std::vector<TextEdit> &edits) {
  auto sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
    return a.range.begin != b.range.begin ? a.range.begin > b.range.begin : a.range.end > b.range.end;
  });
  for (const auto &e : sorted) {
    sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return sql;
}

MemoryCatalog buildCatalog() {
  MemoryCatalog cat;
  cat.tables.push_back({"app", "public", "users",
                        {{"id", ValueType::Integer},
                         {"name", ValueType::String},
                         {"email", ValueType::String}},
                        true, true});
  cat.tables.push_back({"app", "public", "orders",
                        {{"id", ValueType::Integer},
                         {"user_id", ValueType::Integer},
                         {"amount", ValueType::Decimal}},
                        true, true});
  return cat;
}

} // namespace

int main() {
  try {
    const auto cat = buildCatalog();
    const NameResolutionContext ctx{"app", "public", Dialect::PostgreSQL};

    // 1. Sibling statements with same alias 'u' must stay isolated
    {
      const std::string sql = "SELECT u.id FROM users u; SELECT u.id FROM orders u;";
      const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, ctx);
      const auto graph = SqlSymbolGraph::build(Dialect::PostgreSQL, sql, *comp);

      const auto posFirst = sql.find("u.id");
      const auto posSecond = sql.find("u.id", posFirst + 1);
      const auto *s1 = graph.symbolAtOffset(posFirst);
      const auto *s2 = graph.symbolAtOffset(posSecond);
      check(s1 && s2 && s1->id != s2->id, "Sibling aliases 'u' must have distinct SymbolIds");

      const auto occ1 = collectSymbolOccurrences(Dialect::PostgreSQL, sql, *comp, posFirst);
      const auto occ2 = collectSymbolOccurrences(Dialect::PostgreSQL, sql, *comp, posSecond);
      check(occ1.size() == 2 && occ1.front().begin == posFirst && occ1.back().end <= sql.find(';'),
            "First statement 'u' occurrences must not bleed into second statement");
      check(occ2.size() == 2 && occ2.front().begin >= sql.find(';'),
            "Second statement 'u' occurrences must not bleed into first statement");
    }

    // 2. Shadowed inner subquery alias 'u' vs outer 'u' + correlated outer 'o'
    {
      const std::string sql =
          "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.user_id = 1);";
      const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, ctx);
      const auto graph = SqlSymbolGraph::build(Dialect::PostgreSQL, sql, *comp);

      const auto outerPos = sql.find("u.id");
      const auto innerPos = sql.find("u.user_id");
      const auto *outerSym = graph.symbolAtOffset(outerPos);
      const auto *innerSym = graph.symbolAtOffset(innerPos);
      check(outerSym && innerSym && outerSym->id != innerSym->id,
            "Shadowed subquery alias must resolve to distinct inner SymbolDef");
      check(graph.referencesFor(outerSym->id).size() == 2,
            "Outer 'u' must only include outer ref + outer decl");
      check(graph.referencesFor(innerSym->id).size() == 2,
            "Inner 'u' must only include inner ref + inner decl");

      // Correlated outer reference
      const std::string corrSql =
          "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id);";
      const auto corrComp = compile(Dialect::PostgreSQL, corrSql, {}, &cat, ctx);
      const auto corrGraph = SqlSymbolGraph::build(Dialect::PostgreSQL, corrSql, *corrComp);
      const auto *corrOuter = corrGraph.symbolAtOffset(corrSql.find("u.id"));
      check(corrOuter != nullptr, "Correlated outer alias missing");
      check(corrGraph.referencesFor(corrOuter->id).size() == 3,
            "Correlated outer 'u' must have 3 refs (outer u.id + decl u + inner = u.id)");
    }

    // 3. CTE declarations, reads, qualifiers & unused symbol detection
    {
      const std::string sql =
          "WITH used_cte AS (SELECT id FROM users), "
          "unused_cte AS (SELECT id FROM orders) "
          "SELECT uc.id, used_cte.id FROM used_cte uc;";
      const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, ctx);
      const auto graph = SqlSymbolGraph::build(Dialect::PostgreSQL, sql, *comp);

      const auto *cteSym = graph.symbolAtOffset(sql.find("used_cte AS"));
      check(cteSym && cteSym->kind == SqlSymbolKind::Cte, "Must resolve CTE symbol");
      const auto cteRefs = graph.referencesFor(cteSym->id);
      // Declaration + used_cte.id qualifier + FROM used_cte
      check(cteRefs.size() == 3, "used_cte must have 3 refs, got " + std::to_string(cteRefs.size()));

      const auto unused = graph.unusedSymbols();
      bool foundUnusedCte = false;
      for (const auto *u : unused) {
        if (u->kind == SqlSymbolKind::Cte && u->canonicalName == "UNUSED_CTE") {
          foundUnusedCte = true;
        }
      }
      check(foundUnusedCte, "unusedSymbols() must detect UNUSED_CTE");
    }

    // 4. Cross-statement DDL reference resolution (CREATE TEMP TABLE -> SELECT)
    {
      const std::string sql =
          "CREATE TEMP TABLE tmp_items (id INT, label TEXT);\n"
          "SELECT t.id FROM tmp_items t;";
      const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, ctx);
      const auto graph = SqlSymbolGraph::build(Dialect::PostgreSQL, sql, *comp);

      const auto *tblSym = graph.symbolAtOffset(sql.find("tmp_items ("));
      check(tblSym && tblSym->kind == SqlSymbolKind::Table,
            "CREATE TEMP TABLE must register Table symbol in Script scope");
      const auto refs = graph.referencesFor(tblSym->id);
      check(refs.size() == 2,
            "tmp_items must link declaration and downstream FROM read, got " + std::to_string(refs.size()));
    }

    // 5. Phase 27: Scope-safe Rename across CTEs, shadowed aliases, correlated outer aliases,
    //    dialect auto-quoting, collision rejection & opaque/comment guards
    {
      // 5a. Rename CTE across declaration, qualified ref & FROM
      const std::string cteSql =
          "WITH active_users AS (SELECT id FROM users)\n"
          "SELECT active_users.id FROM active_users;";
      const auto cteComp = compile(Dialect::PostgreSQL, cteSql, {}, &cat, ctx);
      const auto ctePlan = computeSqlRenameEdits(
          Dialect::PostgreSQL, cteSql, *cteComp, cteSql.find("active_users."), "verified_users");
      check(ctePlan.ok && ctePlan.edits.size() == 3,
            "CTE rename must produce 3 edits (decl + qualifier + FROM)");
      const std::string cteRenamed = applyEdits(cteSql, ctePlan.edits);
      check(cteRenamed ==
                "WITH verified_users AS (SELECT id FROM users)\n"
                "SELECT verified_users.id FROM verified_users;",
            "Unexpected CTE rename output: " + cteRenamed);

      // 5b. Rename shadowed inner alias without touching outer alias
      const std::string shSql =
          "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.user_id = 1);";
      const auto shComp = compile(Dialect::PostgreSQL, shSql, {}, &cat, ctx);
      const auto innerPlan = computeSqlRenameEdits(
          Dialect::PostgreSQL, shSql, *shComp, shSql.find("u.user_id"), "ord");
      check(innerPlan.ok && innerPlan.edits.size() == 2,
            "Inner shadowed alias rename must produce 2 edits");
      check(applyEdits(shSql, innerPlan.edits) ==
                "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders ord WHERE ord.user_id = 1);",
            "Shadowed inner alias rename must preserve outer 'u'");

      // 5c. Correlated outer alias rename updates inner subquery reference
      const std::string corrSql =
          "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id);";
      const auto corrComp = compile(Dialect::PostgreSQL, corrSql, {}, &cat, ctx);
      const auto corrPlan = computeSqlRenameEdits(
          Dialect::PostgreSQL, corrSql, *corrComp, corrSql.find("u.id"), "usr");
      check(corrPlan.ok && corrPlan.edits.size() == 3,
            "Correlated outer alias rename must update outer + decl + inner ref");
      check(applyEdits(corrSql, corrPlan.edits) ==
                "SELECT usr.id FROM users usr WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = usr.id);",
            "Correlated alias rename mismatch");

      // 5d. Dialect-aware identifier quoting when renaming to reserved word / spaced name
      const std::string qSql = "SELECT u.id FROM users u;";
      const auto pgQ = computeSqlRenameEdits(
          Dialect::PostgreSQL, qSql, *compile(Dialect::PostgreSQL, qSql, {}, &cat, ctx),
          qSql.find("u.id"), "order");
      check(pgQ.ok && applyEdits(qSql, pgQ.edits) == "SELECT \"order\".id FROM users \"order\";",
            "PostgreSQL rename to reserved word must double-quote");

      const auto myQ = computeSqlRenameEdits(
          Dialect::MySQL, qSql, *compile(Dialect::MySQL, qSql, {}, &cat, {"app", "public", Dialect::MySQL}),
          qSql.find("u.id"), "my alias");
      check(myQ.ok && applyEdits(qSql, myQ.edits) == "SELECT `my alias`.id FROM users `my alias`;",
            "MySQL rename to spaced identifier must backtick-quote");

      const auto ssQ = computeSqlRenameEdits(
          Dialect::SQLServer, qSql,
          *compile(Dialect::SQLServer, qSql, {}, &cat, {"app", "dbo", Dialect::SQLServer}),
          qSql.find("u.id"), "order");
      check(ssQ.ok && applyEdits(qSql, ssQ.edits) == "SELECT [order].id FROM users [order];",
            "SQL Server rename to reserved word must bracket-quote");

      // 5e. Collision detection & invalid cursor targets
      const std::string colSql = "SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id;";
      const auto colComp = compile(Dialect::PostgreSQL, colSql, {}, &cat, ctx);
      const auto colPlan = computeSqlRenameEdits(
          Dialect::PostgreSQL, colSql, *colComp, colSql.find("u.id"), "o");
      check(!colPlan.ok && colPlan.symbol != 0 && !colPlan.error.empty(),
            "Renaming alias 'u' to sibling alias 'o' must fail collision check");

      const auto emptyPlan = computeSqlRenameEdits(
          Dialect::PostgreSQL, colSql, *colComp, colSql.find("FROM"), "x");
      check(!emptyPlan.ok && emptyPlan.symbol == 0,
            "Keyword token must not expose rename edits");
    }

    std::cout << "PASS SqlSymbolGraph (scopes, shadowing, correlation, CTEs, DDL index, safe rename)\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL symbol_graph: " << e.what() << '\n';
    return 1;
  }
}
