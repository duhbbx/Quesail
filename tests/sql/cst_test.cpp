#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_map.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#define CST_REQUIRE(cond)                                                                      \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "CST_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond    \
                << "\n";                                                                       \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)
#undef assert
#define assert CST_REQUIRE

namespace {

using namespace quesail::sql;
using namespace quesail::sql::cst;
using compiler::Dialect;

bool findKindRecursive(const RedNode &node, SyntaxKind kind) {
  if (node.kind() == kind) return true;
  for (const auto &c : node.children()) {
    if (findKindRecursive(*c, kind)) return true;
  }
  return false;
}

std::size_t countKindRecursive(const RedNode &node, SyntaxKind kind) {
  std::size_t n = (node.kind() == kind) ? 1 : 0;
  for (const auto &c : node.children()) {
    n += countKindRecursive(*c, kind);
  }
  return n;
}

void testLosslessRoundTripAcrossDialects() {
  struct Sample {
    Dialect dialect;
    const char *sql;
  };
  const std::vector<Sample> samples = {
      {Dialect::PostgreSQL,
       "  -- 头部注释\r\n"
       "WITH regional AS (\n"
       "  SELECT id, name /* 中间块注释 */ FROM users\n"
       "  WHERE note = $tag$hello; 'world'$tag$\n"
       ")\n"
       "SELECT * FROM regional;\n"
       "  /* 尾随注释 */\n"},
      {Dialect::MySQL,
       "# hash comment\n"
       "SELECT `id`, '中文''字面量' AS label\n"
       "FROM `orders`\n"
       "WHERE total > 100;\n\n"},
      {Dialect::Oracle,
       "-- PL/SQL block\n"
       "SELECT q'[quoted ; inner]' FROM dual;\n"
       "BEGIN\n"
       "  SELECT 1 INTO v_x FROM dual;\n"
       "END;\n"},
      {Dialect::SQLServer,
       "SELECT [Col A], N'中文' FROM [dbo].[Users] WHERE [id] = 1;\r\n"},
      {Dialect::SQLite,
       "SELECT \"col\", 'text' FROM \"items\";  -- eol"},
      {Dialect::Snowflake,
       "SELECT VALUE:customer::STRING FROM tbl, LATERAL FLATTEN(INPUT => items);"},
      {Dialect::GoogleSql,
       "SELECT `project.dataset.table`, STRUCT(1 AS a, 'b' AS b) AS s FROM items;"},
      {Dialect::MariaDB,
       "SELECT id, NEXT VALUE FOR seq_id FROM orders WHERE amount > 0;"},
      {Dialect::Trino,
       "WITH t AS (SELECT 1 AS a) SELECT a FROM t ORDER BY a DESC LIMIT 5;"},
      {Dialect::PostgreSQL, ""},
      {Dialect::PostgreSQL, "   \r\n-- only comments and spaces\n/* tail */  "},
  };

  for (const auto &s : samples) {
    const auto parsed = parseSqlCst(s.dialect, s.sql);
    assert(parsed.green != nullptr);
    assert(parsed.green->toText() == s.sql);
    const auto red = parsed.redRoot();
    assert(red != nullptr);
    assert(red->toText() == s.sql);
    assert(red->fullRange().begin == 0);
    assert(red->fullRange().end == std::string_view(s.sql).size());
  }
}

void testStructureClausesAndRedNavigation() {
  const std::string sql =
      "WITH active_users AS (\n"
      "  SELECT id, org_id FROM users WHERE active = 1\n"
      ")\n"
      "SELECT u.id, o.name\n"
      "FROM active_users u\n"
      "INNER JOIN orgs o ON u.org_id = o.id\n"
      "WHERE o.enabled = 1\n"
      "ORDER BY u.id;\n";

  const auto parsed = parseSqlCst(Dialect::PostgreSQL, sql);
  const auto red = parsed.redRoot();
  assert(!parsed.green->hasErrors);
  assert(findKindRecursive(*red, SyntaxKind::WithClause));
  assert(findKindRecursive(*red, SyntaxKind::CteDefinition));
  assert(findKindRecursive(*red, SyntaxKind::SubqueryExpression));
  assert(findKindRecursive(*red, SyntaxKind::SelectClause));
  assert(findKindRecursive(*red, SyntaxKind::FromClause));
  assert(findKindRecursive(*red, SyntaxKind::JoinClause));
  assert(findKindRecursive(*red, SyntaxKind::WhereClause));
  assert(findKindRecursive(*red, SyntaxKind::OrderByClause));

  // Verify RedNode textRange and parent links around "users"
  const std::size_t usersOff = sql.find("FROM users") + 5;
  assert(usersOff != std::string::npos);
  const auto tok = red->deepestTokenAt(usersOff);
  assert(tok != nullptr);
  assert(tok->isToken());
  const auto r = tok->textRange();
  assert(sql.substr(r.begin, r.end - r.begin) == "users");
  assert(tok->parentNode() != nullptr);
}

void testLocalErrorRecoveryPreservesSubsequentStatements() {
  // 1. Unmatched ')' inside statement 1, valid statement 2 follows.
  {
    const std::string sql = "SELECT a + ) b FROM t1; SELECT id FROM t2;";
    const auto parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    assert(parsed.green->toText() == sql);
    assert(parsed.green->hasErrors);
    assert(!parsed.diagnostics.empty());

    const auto red = parsed.redRoot();
    const auto stmts = red->children();
    // Expect 2 Statement nodes + 1 EndOfFile token
    assert(stmts.size() == 3);
    assert(stmts[0]->kind() == SyntaxKind::Statement);
    assert(stmts[0]->containsError());
    assert(findKindRecursive(*stmts[0], SyntaxKind::ErrorNode));
    assert(stmts[1]->kind() == SyntaxKind::Statement);
    assert(!stmts[1]->containsError());
    assert(findKindRecursive(*stmts[1], SyntaxKind::SelectClause));
    assert(findKindRecursive(*stmts[1], SyntaxKind::FromClause));
  }

  // 2. Unclosed '(' inside statement 1 recovered locally at ';', statement 2 stays clean.
  {
    const std::string sql = "SELECT (a + b FROM t1; SELECT name FROM users;";
    const auto parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    assert(parsed.green->toText() == sql);
    assert(parsed.green->hasErrors);
    assert(countKindRecursive(*parsed.redRoot(), SyntaxKind::ErrorNode) >= 1);

    const auto stmts = parsed.redRoot()->children();
    assert(stmts.size() == 3);
    assert(stmts[0]->containsError());
    assert(!stmts[1]->containsError());
  }

  // 3. Unterminated string literal preserves exact bytes in Green/Red CST.
  {
    const std::string sql = "SELECT 'unclosed";
    const auto parsed = parseSqlCst(Dialect::MySQL, sql);
    assert(parsed.green->toText() == sql);
    assert(parsed.green->hasErrors);
  }
}

std::string applyEditsDescending(std::string source, std::vector<compiler::TextEdit> edits) {
  std::sort(edits.begin(), edits.end(), [](const auto &a, const auto &b) {
    if (a.range.begin != b.range.begin) return a.range.begin > b.range.begin;
    return a.range.end > b.range.end;
  });
  for (const auto &e : edits) {
    source.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return source;
}

void testCstRangeFormatting() {
  const std::string stmt1 = "select   1   as   keep_me_untouched;\n\n";
  const std::string stmt2 = "select id,name from users where active=1 order by id;";
  const std::string stmt3 = "\n\n  select   2  as  also_untouched;";
  const std::string full = stmt1 + stmt2 + stmt3;

  const std::size_t selBegin = stmt1.size() + 5;
  const std::size_t selEnd = stmt1.size() + 18;
  const auto res = compiler::formatSqlRange(Dialect::PostgreSQL, full, {selBegin, selEnd});
  assert(res.ok());
  assert(res.sql.rfind(stmt1, 0) == 0);
  assert(res.sql.size() > stmt1.size() + stmt3.size());
  assert(res.sql.compare(res.sql.size() - stmt3.size(), stmt3.size(), stmt3) == 0);
  // Target middle statement should have canonical formatting applied.
  assert(res.sql.find("FROM users") != std::string::npos);
  assert(res.sql.find("keep_me_untouched") != std::string::npos);
  assert(res.sql.find("also_untouched") != std::string::npos);
}

void testCstFoldingBreadcrumbsAndSelection() {
  const std::string sql =
      "WITH active_users AS (\n"
      "  SELECT id, org_id\n"
      "  FROM users\n"
      "  WHERE active = 1\n"
      ")\n"
      "SELECT u.id\n"
      "FROM active_users u\n"
      "INNER JOIN orgs o ON u.org_id = o.id\n"
      "WHERE o.enabled = 1;\n";

  const auto parsed = parseSqlCst(Dialect::PostgreSQL, sql);
  const auto red = parsed.redRoot();
  const auto folds = computeCstFoldRegions(*red, sql);
  bool hasWith = false, hasCte = false, hasSubquery = false, hasStmt = false;
  for (const auto &f : folds) {
    assert(f.range.begin < f.range.end && f.range.end <= sql.size());
    if (f.kind == SyntaxKind::WithClause) hasWith = true;
    if (f.kind == SyntaxKind::CteDefinition) hasCte = true;
    if (f.kind == SyntaxKind::SubqueryExpression) hasSubquery = true;
    if (f.kind == SyntaxKind::Statement) hasStmt = true;
  }
  assert(hasWith && hasCte && hasSubquery && hasStmt);

  const std::size_t off = sql.find("active = 1");
  assert(off != std::string::npos);
  const auto crumbs = computeCstBreadcrumbs(*red, off, sql);
  assert(crumbs.size() >= 7);
  assert(crumbs.front().kind == SyntaxKind::Statement);
  assert(crumbs[crumbs.size() - 4].kind == SyntaxKind::WhereClause);
  assert(crumbs[crumbs.size() - 3].kind == SyntaxKind::BinaryExpression);
  assert(crumbs[crumbs.size() - 2].kind == SyntaxKind::NameExpr);
  assert(crumbs.back().kind == SyntaxKind::QualifiedName);

  const auto chain = computeCstSelectionChain(*red, {off, off + 6});
  assert(chain.size() >= 3);
  for (std::size_t i = 1; i < chain.size(); ++i) {
    assert(chain[i].begin <= chain[i - 1].begin);
    assert(chain[i].end >= chain[i - 1].end);
    assert((chain[i].end - chain[i].begin) > (chain[i - 1].end - chain[i - 1].begin));
  }
}

void testMultiStepSemanticRefactorings() {
  // Setup small catalog for unambiguous column resolution
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  usersDef.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersDef);

  compiler::TableDefinition orgsDef;
  orgsDef.name = "orgs";
  orgsDef.columns.push_back({"id", compiler::ValueType::Integer});
  orgsDef.columns.push_back({"title", compiler::ValueType::String});
  catalog.tables.push_back(orgsDef);

  // 1. fix.qualify_columns
  {
    const std::string sql =
        "SELECT email, title FROM users u JOIN orgs o ON u.org_id = o.id WHERE org_id > 0";
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    assert(comp != nullptr);
    const auto fixes = compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog, {}, 10);
    bool found = false;
    for (const auto &f : fixes) {
      if (f.id == "fix.qualify_columns") {
        found = true;
        const std::string rewritten = applyEditsDescending(sql, f.edits);
        assert(rewritten ==
               "SELECT u.email, o.title FROM users u JOIN orgs o ON u.org_id = o.id WHERE u.org_id > 0");
      }
    }
    assert(found);
  }

  // 2a. fix.comma_join_to_inner_join (sole WHERE predicate)
  {
    const std::string sql = "SELECT u.id, o.title FROM users u, orgs o WHERE u.org_id = o.id";
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    const auto fixes = compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog, {}, 25);
    bool found = false;
    for (const auto &f : fixes) {
      if (f.id == "fix.comma_join_to_inner_join") {
        found = true;
        const std::string rewritten = applyEditsDescending(sql, f.edits);
        assert(rewritten == "SELECT u.id, o.title FROM users u INNER JOIN orgs o ON u.org_id = o.id");
        const auto recompiled = compiler::compile(Dialect::PostgreSQL, rewritten, {}, &catalog);
        assert(recompiled && recompiled->ok());
      }
    }
    assert(found);
  }

  // 2b. fix.comma_join_to_inner_join (conjunctive WHERE predicate)
  {
    const std::string sql =
        "SELECT u.id FROM users u, orgs o WHERE u.org_id = o.id AND o.id > 5";
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    const auto fixes = compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog, {}, 20);
    bool found = false;
    for (const auto &f : fixes) {
      if (f.id == "fix.comma_join_to_inner_join") {
        found = true;
        const std::string rewritten = applyEditsDescending(sql, f.edits);
        assert(rewritten ==
               "SELECT u.id FROM users u INNER JOIN orgs o ON u.org_id = o.id WHERE o.id > 5");
        const auto recompiled = compiler::compile(Dialect::PostgreSQL, rewritten, {}, &catalog);
        assert(recompiled && recompiled->ok());
      }
    }
    assert(found);
  }
}

void testIncrementalCstReuseAndLatencyBudget() {
  std::string script;
  script.reserve(32768);
  for (int i = 0; i < 40; ++i) {
    script += "-- Statement #" + std::to_string(i) + "\n";
    script += "WITH cte_" + std::to_string(i) + " AS (\n";
    script += "  SELECT id, name, org_id\n";
    script += "  FROM users\n";
    script += "  WHERE status = 'ACTIVE'\n";
    for (int j = 0; j < 20; ++j) {
      script += "    AND score_" + std::to_string(j) + " >= " + std::to_string(j) + "\n";
    }
    script += ")\n";
    script += "SELECT c.id, c.name\n";
    script += "FROM cte_" + std::to_string(i) + " c\n";
    script += "WHERE c.org_id = " + std::to_string(i + 1) + ";\n";
  }

  IncrementalCstSession session(Dialect::PostgreSQL, script);
  const auto oldRoot = session.greenRoot();
  assert(oldRoot != nullptr);
  assert(oldRoot->toText() == script);
  assert(session.lastStats().totalStatements == 40);

  const std::string marker = "c.org_id = 21;";
  const std::size_t editPos = script.find(marker);
  assert(editPos != std::string::npos);

  const auto t0 = std::chrono::steady_clock::now();
  const auto stats = session.applyEdit({{editPos, editPos + marker.size()}, "c.org_id = 999;"});
  const auto t1 = std::chrono::steady_clock::now();
  const double elapsedMs =
      std::chrono::duration<double, std::milli>(t1 - t0).count();

  const auto newRoot = session.greenRoot();
  CST_REQUIRE(newRoot != nullptr);
  CST_REQUIRE(newRoot->toText() == session.text());
  CST_REQUIRE(stats.totalStatements == 40);
  CST_REQUIRE(stats.reusedSubtrees >= 38);
  CST_REQUIRE(stats.reparsedSubtrees <= 2);
  CST_REQUIRE(elapsedMs < 50.0);

  // Pointer-identical reuse of unaffected prefix (stmt #0) and suffix (stmt #39)
  CST_REQUIRE(newRoot->children.size() == oldRoot->children.size());
  CST_REQUIRE(std::get<std::shared_ptr<const GreenNode>>(newRoot->children[0]).get() ==
              std::get<std::shared_ptr<const GreenNode>>(oldRoot->children[0]).get());
  CST_REQUIRE(std::get<std::shared_ptr<const GreenNode>>(newRoot->children[39]).get() ==
              std::get<std::shared_ptr<const GreenNode>>(oldRoot->children[39]).get());

  // Exact structural hash & diagnostic parity with full parse
  const auto fresh = parseSqlCst(Dialect::PostgreSQL, session.text());
  CST_REQUIRE(newRoot->contentHash == fresh.green->contentHash);
  CST_REQUIRE(newRoot->children.size() == fresh.green->children.size());
  CST_REQUIRE(session.diagnostics().size() == fresh.diagnostics.size());

  std::cout << "Incremental CST 40-stmt edit: reused=" << stats.reusedSubtrees
            << "/40, reparsed=" << stats.reparsedSubtrees
            << ", latency=" << elapsedMs << " ms\n";
}

void testDeterministicEditingFuzzSuite1000Cases() {
  const std::vector<Dialect> dialects = {
      Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,    Dialect::SQLServer,
      Dialect::SQLite,     Dialect::Snowflake, Dialect::GoogleSql, Dialect::Trino};
  const std::vector<std::string> payloads = {
      "",
      " ",
      "\n",
      ";",
      "(",
      ")",
      "'str'",
      "'",
      "/*",
      "*/",
      "-- note\n",
      "中文",
      " SELECT a FROM t WHERE b = 1 ",
      " AND x > 0",
      "UNION ALL SELECT 1",
  };

  std::mt19937_64 rng(20261218ULL);
  std::size_t totalCases = 0;

  for (const Dialect dialect : dialects) {
    const std::string seedSql =
        "WITH cte AS (SELECT id, name FROM users WHERE active = 1)\n"
        "SELECT id, name FROM cte;\n"
        "SELECT a, b FROM t2 WHERE a > 10;\n"
        "INSERT INTO audit (msg) VALUES ('ok');\n"
        "DELETE FROM tmp WHERE id = 0;\n";
    IncrementalCstSession session(dialect, seedSql);

    for (int step = 0; step < 250; ++step) {
      const std::size_t curLen = session.text().size();
      std::size_t begin = 0;
      std::size_t end = 0;
      if (curLen > 0) {
        const std::size_t mode = rng() % 5;
        if (mode == 0) { // BOF edit
          begin = 0;
          end = std::min<std::size_t>(curLen, rng() % 4);
        } else if (mode == 1) { // EOF edit
          end = curLen;
          begin = curLen - std::min<std::size_t>(curLen, rng() % 4);
        } else {
          begin = rng() % (curLen + 1);
          const std::size_t maxSpan = curLen - begin;
          end = begin + (maxSpan > 0 ? (rng() % std::min<std::size_t>(maxSpan + 1, 16)) : 0);
        }
      }
      const std::string &rep = payloads[rng() % payloads.size()];
      session.applyEdit({{begin, end}, rep});

      const auto incRoot = session.greenRoot();
      CST_REQUIRE(incRoot != nullptr);
      CST_REQUIRE(incRoot->toText() == session.text());

      const auto fresh = parseSqlCst(dialect, session.text());
      CST_REQUIRE(fresh.green != nullptr);
      if (incRoot->children.size() != fresh.green->children.size() ||
          incRoot->contentHash != fresh.green->contentHash ||
          session.diagnostics().size() != fresh.diagnostics.size()) {
        std::cerr << "Fuzz parity mismatch at case #" << totalCases
                  << " step=" << step
                  << " incStmts=" << incRoot->children.size()
                  << " freshStmts=" << fresh.green->children.size()
                  << " incDiags=" << session.diagnostics().size()
                  << " freshDiags=" << fresh.diagnostics.size()
                  << "\nSQL:\n"
                  << session.text() << "\n";
        CST_REQUIRE(false);
      }

      const auto red = session.redRoot();
      const auto folds = computeCstFoldRegions(*red, session.text());
      for (const auto &f : folds) {
        CST_REQUIRE(f.range.begin <= f.range.end && f.range.end <= session.text().size());
      }
      const std::size_t probeOff = session.text().empty() ? 0 : (rng() % (session.text().size() + 1));
      const auto crumbs = computeCstBreadcrumbs(*red, probeOff, session.text());
      for (const auto &c : crumbs) {
        CST_REQUIRE(c.range.begin <= c.range.end && c.range.end <= session.text().size());
      }
      const auto chain = computeCstSelectionChain(*red, {probeOff, probeOff});
      for (const auto &r : chain) {
        CST_REQUIRE(r.begin <= r.end && r.end <= session.text().size());
      }

      ++totalCases;
    }
  }
  CST_REQUIRE(totalCases == 2000);
  std::cout << "Deterministic incremental CST editing fuzz suite passed ("
            << totalCases << " cases across " << dialects.size() << " dialects)\n";
}

void testPhase34ExpressionLevelCstNodes() {
  const std::string sql =
      "SELECT COALESCE(email, 'none') AS primary_email, "
      "CASE WHEN active = 1 THEN 'yes' ELSE 'no' END AS flag "
      "FROM users WHERE id = 42;";
  const auto parsed = parseSqlCst(Dialect::PostgreSQL, sql);
  CST_REQUIRE(parsed.green && parsed.green->toText() == sql);
  const auto red = parsed.redRoot();
  CST_REQUIRE(findKindRecursive(*red, SyntaxKind::SelectItemList));
  CST_REQUIRE(countKindRecursive(*red, SyntaxKind::SelectItem) == 2);
  CST_REQUIRE(findKindRecursive(*red, SyntaxKind::FunctionCall));
  CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ArgumentList));
  CST_REQUIRE(findKindRecursive(*red, SyntaxKind::CaseExpression));
  CST_REQUIRE(findKindRecursive(*red, SyntaxKind::BinaryExpression));

  const auto crumbs = computeCstBreadcrumbs(*red, sql.find("'none'"), sql);
  bool sawSelectItem = false, sawCall = false, sawArgList = false;
  for (const auto &c : crumbs) {
    if (c.kind == SyntaxKind::SelectItem) sawSelectItem = true;
    if (c.kind == SyntaxKind::FunctionCall) sawCall = true;
    if (c.kind == SyntaxKind::ArgumentList) sawArgList = true;
  }
  CST_REQUIRE(sawSelectItem && sawCall && sawArgList);

  const auto caseCrumbs = computeCstBreadcrumbs(*red, sql.find("'yes'"), sql);
  bool sawCase = false;
  for (const auto &c : caseCrumbs) {
    if (c.kind == SyntaxKind::CaseExpression) sawCase = true;
  }
  CST_REQUIRE(sawCase);
}

void testPhase32OptimizerQuickFixesAndInlayHints() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  usersDef.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersDef);

  compiler::TableDefinition orgsDef;
  orgsDef.name = "orgs";
  orgsDef.columns.push_back({"id", compiler::ValueType::Integer});
  orgsDef.columns.push_back({"title", compiler::ValueType::String});
  catalog.tables.push_back(orgsDef);

  auto runFix = [&](const std::string &sql, std::size_t cursor, const std::string &fixId) {
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(comp != nullptr && comp->syntaxValid);
    const auto fixes =
        compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog, {}, cursor);
    for (const auto &f : fixes) {
      if (f.id == fixId) return applyEditsDescending(sql, f.edits);
    }
    std::cerr << "Missing quick fix " << fixId << " for SQL: " << sql << "\n";
    CST_REQUIRE(false);
    return std::string{};
  };

  // 1. fix.expand_star_from_catalog
  {
    const std::string fixed = runFix("SELECT * FROM users", 8, "fix.expand_star_from_catalog");
    CST_REQUIRE(fixed == "SELECT id, email, org_id FROM users");
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());

    // Dameng / Oracle upper-folding: lowercase columns in quoted "customers" MUST be quoted on expansion.
    compiler::MemoryCatalog dmCatalog;
    compiler::TableDefinition customers;
    customers.database = "app";
    customers.schema = "PUBLIC";
    customers.name = "customers";
    for (const char *col : {"customer_id", "full_name", "email", "city", "created_at"})
      customers.columns.push_back({col, compiler::ValueType::String});
    dmCatalog.tables.push_back(customers);

    compiler::LanguageOptions dmOpts;
    dmOpts.extension = compiler::SqlExtension::Dameng;
    compiler::NameResolutionContext dmCtx{"app", "PUBLIC", Dialect::Oracle};
    const std::string dmSql = "SELECT * FROM \"customers\"";
    const auto dmComp = compiler::compile(Dialect::Oracle, dmSql, dmOpts, &dmCatalog, dmCtx);
    CST_REQUIRE(dmComp && dmComp->ok());
    const auto dmFixes =
        compiler::computeSqlQuickFixes(Dialect::Oracle, dmSql, *dmComp, &dmCatalog, dmCtx, 8);
    std::string dmFixed;
    for (const auto &f : dmFixes) {
      if (f.id == "fix.expand_star" || f.id == "fix.expand_star_from_catalog") {
        dmFixed = applyEditsDescending(dmSql, f.edits);
        break;
      }
    }
    CST_REQUIRE(dmFixed ==
                "SELECT \"customer_id\", \"full_name\", \"email\", \"city\", \"created_at\" FROM \"customers\"");
    const auto dmRecomp =
        compiler::compile(Dialect::Oracle, dmFixed, dmOpts, &dmCatalog, dmCtx);
    CST_REQUIRE(dmRecomp && dmRecomp->ok());
  }

  // 2. fix.sargable_year_predicate
  {
    const std::string sql = "SELECT id FROM users WHERE YEAR(email) = 2026";
    const std::string fixed = runFix(sql, sql.find("YEAR"), "fix.sargable_year_predicate");
    CST_REQUIRE(fixed ==
                "SELECT id FROM users WHERE email >= '2026-01-01' AND email < '2027-01-01'");
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }

  // 3. fix.not_in_to_not_exists
  {
    const std::string sql = "SELECT id FROM users WHERE org_id NOT IN (SELECT id FROM orgs)";
    const std::string fixed = runFix(sql, sql.find("NOT IN"), "fix.not_in_to_not_exists");
    CST_REQUIRE(fixed ==
                "SELECT id FROM users WHERE NOT EXISTS (SELECT 1 FROM orgs WHERE orgs.id = org_id)");
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }

  // 4. fix.inline_cte
  {
    const std::string sql = "WITH active AS (SELECT id FROM users WHERE org_id > 0) SELECT a.id FROM active a";
    const std::string fixed = runFix(sql, sql.find("active"), "fix.inline_cte");
    CST_REQUIRE(fixed.find("WITH") == std::string::npos);
    CST_REQUIRE(fixed.find("(SELECT id FROM users WHERE org_id > 0) a") != std::string::npos);
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }

  // 5. computeSqlInlayHints (INSERT VALUES + ORDER BY ordinal)
  {
    const std::string insSql = "INSERT INTO users (id, email) VALUES (42, 'a@b.c')";
    const auto insComp = compiler::compile(Dialect::PostgreSQL, insSql, {}, &catalog);
    const auto insHints = compiler::computeSqlInlayHints(Dialect::PostgreSQL, insSql, *insComp, &catalog);
    CST_REQUIRE(insHints.size() == 2);
    CST_REQUIRE(insHints[0].label == "id: ");
    CST_REQUIRE(insHints[1].label == "email: ");

    const std::string ordSql = "SELECT email AS mail FROM users ORDER BY 1";
    const auto ordComp = compiler::compile(Dialect::PostgreSQL, ordSql, {}, &catalog);
    const auto ordHints = compiler::computeSqlInlayHints(Dialect::PostgreSQL, ordSql, *ordComp, &catalog);
    CST_REQUIRE(ordHints.size() == 1);
    CST_REQUIRE(ordHints[0].label == "/* mail */");
  }
}

void testPhase35StringInterner() {
  StringInternerConfig cfg;
  cfg.maxEntries = 3;
  cfg.maxStringBytes = 8;
  cfg.maxBytes = 1024;
  StringInterner interner(cfg);

  const SymbolId s1 = interner.intern("SELECT");
  const SymbolId s2 = interner.intern("SELECT");
  const SymbolId s3 = interner.intern("FROM");
  CST_REQUIRE(s1 != kInvalidSymbol);
  CST_REQUIRE(s1 == s2);
  CST_REQUIRE(s3 != kInvalidSymbol && s3 != s1);
  CST_REQUIRE(interner.lookup("SELECT") == s1);
  CST_REQUIRE(!interner.lookup("WHERE").has_value());
  CST_REQUIRE(interner.resolve(s1) == "SELECT");
  CST_REQUIRE(interner.resolve(s3) == "FROM");
  CST_REQUIRE(interner.resolve(kInvalidSymbol).empty());

  // Exceeding maxStringBytes should bypass without evicting/failing
  const SymbolId big = interner.intern("TOO_LONG_IDENTIFIER");
  CST_REQUIRE(big == kInvalidSymbol);

  // Fill remaining capacity (maxEntries = 3)
  const SymbolId s4 = interner.intern("WHERE");
  CST_REQUIRE(s4 != kInvalidSymbol);
  const SymbolId overCap = interner.intern("GROUP");
  CST_REQUIRE(overCap == kInvalidSymbol);

  const auto st = interner.stats();
  CST_REQUIRE(st.entries == 3);
  CST_REQUIRE(st.hits == 1);
  CST_REQUIRE(st.misses == 3);
  CST_REQUIRE(st.bypassed == 2);
  CST_REQUIRE(st.totalBytes == std::string("SELECT").size() + 4 + 5);

  interner.clear();
  const auto cleared = interner.stats();
  CST_REQUIRE(cleared.entries == 0 && cleared.totalBytes == 0 && cleared.hits == 0);
  CST_REQUIRE(!interner.lookup("SELECT").has_value());
}

void collectAllTokens(const GreenNode &node, std::vector<const GreenToken *> &out) {
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      out.push_back(std::get<std::shared_ptr<const GreenToken>>(c).get());
    } else {
      collectAllTokens(*std::get<std::shared_ptr<const GreenNode>>(c), out);
    }
  }
}

void testPhase35GreenCacheTokenAndTriviaIsolation() {
  GreenNodeCache cache;
  const std::string sql =
      "SELECT id FROM users;\n"
      "/*a*/ SELECT id FROM users;\n"
      "/*b*/ SELECT id FROM users;\n"
      "/*a*/ SELECT id FROM users;\n";

  const CstParseResult res = parseSqlCst(Dialect::PostgreSQL, sql, {}, &cache);
  CST_REQUIRE(res.green != nullptr);
  CST_REQUIRE(res.green->toText() == sql);

  std::vector<const GreenToken *> tokens;
  collectAllTokens(*res.green, tokens);

  std::vector<const GreenToken *> selectTokens;
  std::vector<const GreenToken *> idTokens;
  for (const GreenToken *t : tokens) {
    if (t->text == "SELECT") selectTokens.push_back(t);
    if (t->text == "id") idTokens.push_back(t);
  }
  CST_REQUIRE(selectTokens.size() == 4);
  CST_REQUIRE(idTokens.size() == 4);

  // Leading trivia differs between stmt 0 ("\n" none), stmt 1 ("/*a*/ "), stmt 2 ("/*b*/ ")
  CST_REQUIRE(selectTokens[0] != selectTokens[1]);
  CST_REQUIRE(selectTokens[1] != selectTokens[2]);
  // Stmt 1 and stmt 3 have identical leading trivia ("\n" + "/*a*/ ") -> exact pointer reuse
  CST_REQUIRE(selectTokens[1] == selectTokens[3]);

  // All 4 "id" tokens have identical text and single leading space trivia -> shared pointer!
  for (std::size_t i = 1; i < idTokens.size(); ++i) {
    CST_REQUIRE(idTokens[i] == idTokens[0]);
  }
}

void collectNodesByKind(const GreenNode &node,
                        SyntaxKind kind,
                        std::vector<const GreenNode *> &out) {
  if (node.kind == kind) out.push_back(&node);
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      collectNodesByKind(*std::get<std::shared_ptr<const GreenNode>>(c), kind, out);
    }
  }
}

void testPhase35GreenCacheSubtreeDeduplication() {
  GreenNodeCache cache;
  const std::string sql =
      "SELECT COALESCE(a, 0) FROM t1 WHERE id = 1;\n"
      "SELECT COALESCE(a, 0) FROM t1 WHERE id = 1;\n";

  const CstParseResult res = parseSqlCst(Dialect::PostgreSQL, sql, {}, &cache);
  CST_REQUIRE(res.green != nullptr);
  CST_REQUIRE(res.green->toText() == sql);

  std::vector<const GreenNode *> calls;
  std::vector<const GreenNode *> items;
  std::vector<const GreenNode *> wheres;
  collectNodesByKind(*res.green, SyntaxKind::FunctionCall, calls);
  collectNodesByKind(*res.green, SyntaxKind::SelectItem, items);
  collectNodesByKind(*res.green, SyntaxKind::WhereClause, wheres);

  CST_REQUIRE(calls.size() == 2 && calls[0] == calls[1]);
  CST_REQUIRE(items.size() == 2 && items[0] == items[1]);
  CST_REQUIRE(wheres.size() == 2 && wheres[0] == wheres[1]);

  // Note: stmt 0 has no leading newline on SELECT while stmt 1 starts with '\n', so top Statement
  // tokens differ by trivia; a third identical line reuses the Statement node pointer itself.
  const std::string sql3 = sql + "SELECT COALESCE(a, 0) FROM t1 WHERE id = 1;\n";
  const CstParseResult res3 = parseSqlCst(Dialect::PostgreSQL, sql3, {}, &cache);
  CST_REQUIRE(res3.green->toText() == sql3);
  std::vector<const GreenNode *> stmts;
  collectNodesByKind(*res3.green, SyntaxKind::Statement, stmts);
  CST_REQUIRE(stmts.size() == 3);
  CST_REQUIRE(stmts[0] != stmts[1]);
  CST_REQUIRE(stmts[1] == stmts[2]);
}

void testPhase35IncrementalCacheAndLargeScriptBenchmark() {
  std::string script;
  script.reserve(40000);
  for (int i = 0; i < 500; ++i) {
    if (i % 2 == 0) {
      script += "SELECT COALESCE(id, 0), email FROM users WHERE org_id = 10;\n";
    } else {
      script += "INSERT INTO audit_log (user_id, event_name) VALUES (1, 'login');\n";
    }
  }

  IncrementalCstSession session(Dialect::PostgreSQL, script);
  CST_REQUIRE(session.greenRoot()->toText() == session.text());
  const auto initCache = session.cacheStats();
  CST_REQUIRE(initCache.tokenHits > 0);
  CST_REQUIRE(initCache.nodeHits > 0);
  const std::uint64_t totalTokLookups =
      initCache.tokenHits + initCache.tokenMisses + initCache.tokenBypassed;
  CST_REQUIRE(totalTokLookups > 0);
  CST_REQUIRE(initCache.tokenHits * 100 / totalTokLookups > 80);

  // Bounded capacity test
  GreenNodeCacheConfig smallCfg;
  smallCfg.maxTokens = 12;
  smallCfg.maxNodes = 8;
  GreenNodeCache boundedCache(smallCfg);
  const CstParseResult boundedRes = parseSqlCst(Dialect::PostgreSQL, script, {}, &boundedCache);
  CST_REQUIRE(boundedRes.green->toText() == script);
  const auto boundedStats = boundedCache.stats();
  CST_REQUIRE(boundedStats.cachedTokens <= smallCfg.maxTokens);
  CST_REQUIRE(boundedStats.cachedNodes <= smallCfg.maxNodes);

  // Incremental edit triggers reparsing of edited statement while hitting cache & reusing prefixes
  const std::size_t pos = session.text().find("org_id = 10");
  CST_REQUIRE(pos != std::string::npos);
  const auto incStats = session.applyEdit({{pos + 9, pos + 11}, "20"});
  CST_REQUIRE(session.greenRoot()->toText() == session.text());
  CST_REQUIRE(incStats.totalStatements == 500);
  CST_REQUIRE(incStats.reusedSubtrees == 499);
  const auto afterStats = session.cacheStats();
  CST_REQUIRE(afterStats.tokenHits >= initCache.tokenHits);
}

void testPhase36TypedCstWrappers() {
  const std::string sql =
      "WITH RECURSIVE active AS (SELECT id FROM users) "
      "SELECT DISTINCT u.id, COALESCE(u.email, 'none') AS user_email, "
      "CASE WHEN u.org_id > 0 THEN 1 ELSE 0 END flag "
      "FROM users u INNER JOIN orgs o ON u.org_id = o.id "
      "WHERE u.id = 42 GROUP BY u.id, u.email HAVING COUNT(*) > 1 "
      "ORDER BY u.id DESC LIMIT 10;";

  const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
  const auto script = SyntaxNodeView::cast<ScriptView>(parsed.redRoot());
  CST_REQUIRE(script.has_value());
  const auto stmts = script->statements();
  CST_REQUIRE(stmts.size() == 1);
  const auto &stmt = stmts[0];
  CST_REQUIRE(stmt.isSelectStatement());
  CST_REQUIRE(stmt.semicolonToken() != nullptr);

  const auto with = stmt.withClause();
  CST_REQUIRE(with.has_value());
  CST_REQUIRE(with->withToken() != nullptr);
  CST_REQUIRE(with->recursiveToken() != nullptr);
  const auto ctes = with->cteDefinitions();
  CST_REQUIRE(ctes.size() == 1);
  CST_REQUIRE(ctes[0].nameToken() && ctes[0].nameToken()->token->text == "active");
  CST_REQUIRE(ctes[0].asToken() != nullptr);
  CST_REQUIRE(ctes[0].subquery() != nullptr);

  const auto select = stmt.selectClause();
  CST_REQUIRE(select.has_value());
  CST_REQUIRE(select->selectToken() != nullptr);
  CST_REQUIRE(select->quantifierToken() && select->quantifierToken()->token->text == "DISTINCT");
  const auto itemList = select->itemList();
  CST_REQUIRE(itemList.has_value());
  CST_REQUIRE(itemList->commaTokens().size() == 2);
  const auto items = itemList->items();
  CST_REQUIRE(items.size() == 3);
  CST_REQUIRE(!items[0].isStar());
  CST_REQUIRE(items[1].aliasToken() && items[1].aliasToken()->token->text == "user_email");
  CST_REQUIRE(items[2].aliasToken() && items[2].aliasToken()->token->text == "flag");

  const auto callRed = items[1].firstChildOfKind(SyntaxKind::FunctionCall);
  const auto callView = SyntaxNodeView::cast<FunctionCallView>(callRed);
  CST_REQUIRE(callView.has_value());
  CST_REQUIRE(callView->calleeToken() && callView->calleeToken()->token->text == "COALESCE");
  const auto args = callView->argumentList();
  CST_REQUIRE(args.has_value() && args->openParen() && args->closeParen());
  CST_REQUIRE(args->argumentRanges().size() == 2);

  const auto caseRed = items[2].firstChildOfKind(SyntaxKind::CaseExpression);
  const auto caseView = SyntaxNodeView::cast<CaseExpressionView>(caseRed);
  CST_REQUIRE(caseView.has_value());
  CST_REQUIRE(caseView->caseToken() && caseView->endToken());
  CST_REQUIRE(caseView->whenTokens().size() == 1);

  const auto from = stmt.fromClause();
  CST_REQUIRE(from.has_value() && from->fromToken());
  const auto joins = from->joins();
  CST_REQUIRE(joins.size() == 1);
  CST_REQUIRE(joins[0].joinKeywordToken() != nullptr);
  CST_REQUIRE(joins[0].onToken() != nullptr);
  CST_REQUIRE(!joins[0].conditionNodes().empty());

  const auto where = stmt.whereClause();
  CST_REQUIRE(where.has_value() && where->whereToken());
  const auto whereBins = where->binaryExpressions();
  CST_REQUIRE(whereBins.size() == 1);
  CST_REQUIRE(whereBins[0].operatorToken() && whereBins[0].operatorToken()->token->text == "=");
  const auto rhs = whereBins[0].rhs();
  CST_REQUIRE(rhs != nullptr);
  if (rhs->token) {
    CST_REQUIRE(rhs->token->text == "42");
  } else {
    CST_REQUIRE(rhs->kind() == SyntaxKind::NumberLiteral);
    CST_REQUIRE(!rhs->children().empty() && rhs->children().front()->token &&
                rhs->children().front()->token->text == "42");
  }

  const auto groupBy = stmt.groupByClause();
  CST_REQUIRE(groupBy.has_value() && groupBy->groupToken() && groupBy->byToken() &&
              groupBy->lastItemToken());
  const auto having = stmt.havingClause();
  CST_REQUIRE(having.has_value() && having->havingToken());
  const auto orderBy = stmt.orderByClause();
  CST_REQUIRE(orderBy.has_value() && orderBy->orderToken() && orderBy->byToken());
  const auto limit = stmt.limitClause();
  CST_REQUIRE(limit.has_value() && limit->leadToken());
}

void testPhase36CstEditorLosslessMutations() {
  // 1. replaceNode preserves leading & trailing comments + rebuilds green CST
  {
    const std::string sql = "SELECT id FROM users WHERE /* keep before */ id = 1 /* keep after */";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    auto root = parsed.redRoot();
    auto stmtView = SyntaxNodeView::cast<StatementView>(root->children().front());
    CST_REQUIRE(stmtView.has_value());
    auto where = stmtView->whereClause();
    const auto whereBins = where->binaryExpressions();
    CST_REQUIRE(whereBins.size() == 1);
    const auto bin = whereBins.front();

    CstEditor editor(Dialect::PostgreSQL, sql, root);
    CST_REQUIRE(editor.replaceNode(*bin.syntax(), "id = 2"));
    const auto res = editor.commit(/*rebuildCst=*/true);
    CST_REQUIRE(res.ok);
    CST_REQUIRE(res.newText == "SELECT id FROM users WHERE /* keep before */ id = 2 /* keep after */");
    CST_REQUIRE(res.newGreen && res.newGreen->toText() == res.newText);
  }

  // 2. replaceTokenText, insertBefore (preserveLeadingTrivia), insertAfter
  {
    const std::string sql = "SELECT /* keep col */ name FROM users";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    auto root = parsed.redRoot();
    const std::size_t namePos = sql.find("name");
    CstEditor editor(Dialect::PostgreSQL, sql, root);
    auto tok = editor.findExactToken({namePos, namePos + 4});
    CST_REQUIRE(tok != nullptr);
    CST_REQUIRE(editor.replaceTokenText(*tok, "full_name"));
    CST_REQUIRE(editor.insertBefore(*tok, "u.", /*preserveLeadingTrivia=*/true));
    CST_REQUIRE(editor.insertAfter(*tok, " AS nm"));
    const auto res = editor.commit();
    CST_REQUIRE(res.ok);
    CST_REQUIRE(res.newText == "SELECT /* keep col */ u.full_name AS nm FROM users");
  }

  // 3. removeListItem on first, middle, and last SelectItem preserving comments
  {
    const std::string sql = "SELECT a, /* c1 */ b, /* c2 */ c FROM t";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    auto stmt = SyntaxNodeView::cast<StatementView>(parsed.redRoot()->children().front());
    CST_REQUIRE(stmt.has_value());
    auto items = stmt->selectClause()->itemList()->items();
    CST_REQUIRE(items.size() == 3);

    {
      CstEditor ed(Dialect::PostgreSQL, sql, parsed.redRoot());
      CST_REQUIRE(ed.removeListItem(*items[0].syntax()));
      const auto r = ed.commit();
      CST_REQUIRE(r.ok && r.newText == "SELECT /* c1 */ b, /* c2 */ c FROM t");
    }
    {
      CstEditor ed(Dialect::PostgreSQL, sql, parsed.redRoot());
      CST_REQUIRE(ed.removeListItem(*items[1].syntax()));
      const auto r = ed.commit();
      CST_REQUIRE(r.ok && r.newText == "SELECT a, /* c1 */ /* c2 */ c FROM t");
    }
    {
      CstEditor ed(Dialect::PostgreSQL, sql, parsed.redRoot());
      CST_REQUIRE(ed.removeListItem(*items[2].syntax()));
      const auto r = ed.commit();
      CST_REQUIRE(r.ok && r.newText == "SELECT a, /* c1 */ b /* c2 */  FROM t");
    }
  }

  // 4. Overlapping edits rejected cleanly
  {
    const std::string sql = "SELECT id FROM users";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    CstEditor editor(Dialect::PostgreSQL, sql, parsed.redRoot());
    CST_REQUIRE(editor.replaceRange({7, 14}, "x"));
    CST_REQUIRE(editor.replaceRange({10, 19}, "y"));
    const auto res = editor.commit();
    CST_REQUIRE(!res.ok);
    CST_REQUIRE(!res.error.empty());
  }
}

void testPhase36QuickFixAndRenameCommentPreservation() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersTable;
  usersTable.name = "users";
  usersTable.columns.push_back({"id", compiler::ValueType::Integer});
  usersTable.columns.push_back({"email", compiler::ValueType::String});
  usersTable.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersTable);

  auto applyTextEdits = [](std::string sql, std::vector<compiler::TextEdit> edits) {
    std::sort(edits.begin(), edits.end(), [](const compiler::TextEdit &a, const compiler::TextEdit &b) {
      return a.range.begin > b.range.begin;
    });
    for (const auto &e : edits) {
      sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
    }
    return sql;
  };

  auto runFix = [&](const std::string &sql, std::size_t cursor, const std::string &id) {
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    const auto fixes = compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog, {}, cursor);
    for (const auto &f : fixes) {
      if (f.id == id) return applyTextEdits(sql, f.edits);
    }
    CST_REQUIRE(false);
    return sql;
  };

  // 1. Single CTE inline preserves leading comment before WITH
  {
    const std::string sql =
        "/* top comment */\nWITH active AS (SELECT id FROM users WHERE org_id > 0) "
        "SELECT a.id FROM active a";
    const std::string fixed = runFix(sql, sql.find("active"), "fix.inline_cte");
    CST_REQUIRE(fixed.find("/* top comment */\n") == 0);
    CST_REQUIRE(fixed.find("WITH") == std::string::npos);
    CST_REQUIRE(fixed.find("(SELECT id FROM users WHERE org_id > 0) a") != std::string::npos);
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }

  // 2. Multi-CTE inline removes only the inlined CTE and preserves sibling CTE + comment
  {
    const std::string sql =
        "WITH c1 AS (SELECT id FROM users), /* keep sibling */ "
        "c2 AS (SELECT id FROM users WHERE org_id > 0) "
        "SELECT x.id FROM c1 x JOIN c2 y ON x.id = y.id";
    const std::string fixed = runFix(sql, sql.find("c2"), "fix.inline_cte");
    CST_REQUIRE(fixed.find("WITH c1 AS") == 0);
    CST_REQUIRE(fixed.find("/* keep sibling */") != std::string::npos);
    CST_REQUIRE(fixed.find("c2 AS") == std::string::npos);
    const auto rc = compiler::compile(Dialect::PostgreSQL, fixed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }

  // 3. fix.sargable_year_predicate and fix.expand_star_from_catalog preserve comments
  {
    const std::string yrSql = "SELECT id FROM users WHERE /* sarg */ YEAR(email) = 2026 /* end */";
    const std::string fixedYr = runFix(yrSql, yrSql.find("YEAR"), "fix.sargable_year_predicate");
    CST_REQUIRE(fixedYr.find("/* sarg */ email >= '2026-01-01' AND email < '2027-01-01' /* end */") !=
                std::string::npos);

    const std::string starSql = "SELECT /* cols */ * /* from */ FROM users";
    const std::string fixedStar = runFix(starSql, starSql.find('*'), "fix.expand_star_from_catalog");
    CST_REQUIRE(fixedStar == "SELECT /* cols */ id, email, org_id /* from */ FROM users");
  }

  // 4. Rename via CstEditor preserves adjacent comments and validates
  {
    const std::string sql =
        "WITH /* cte */ src AS (SELECT id FROM users) "
        "SELECT /* ref */ src.id FROM /* use */ src";
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    const auto plan = compiler::computeSqlRenameEdits(Dialect::PostgreSQL, sql, *comp,
                                                      sql.find("src"), "base_users");
    CST_REQUIRE(plan.ok);
    const std::string renamed = applyTextEdits(sql, plan.edits);
    CST_REQUIRE(renamed ==
                "WITH /* cte */ base_users AS (SELECT id FROM users) "
                "SELECT /* ref */ base_users.id FROM /* use */ base_users");
    const auto rc = compiler::compile(Dialect::PostgreSQL, renamed, {}, &catalog);
    CST_REQUIRE(rc && rc->ok());
  }
}

void testPhase37DeepCstGrammarRefinement() {
  // 1. Precedence-nested expressions, UnaryExpression, QualifiedName, OverClause
  {
    const std::string sql =
        "SELECT u.id, SUM(u.score) OVER (PARTITION BY u.org_id ORDER BY u.id) AS total "
        "FROM public.users u "
        "WHERE NOT a + b * c = 10 AND d > 5 OR e = 1;";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, sql);
    CST_REQUIRE(parsed.green && parsed.green->toText() == sql);
    const auto red = parsed.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::QualifiedName));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::OverClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::UnaryExpression));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::BinaryExpression));

    auto stmt = SyntaxNodeView::cast<StatementView>(red->children().front());
    CST_REQUIRE(stmt.has_value());
    auto where = stmt->whereClause();
    CST_REQUIRE(where.has_value());
    const auto topBins = where->binaryExpressions();
    CST_REQUIRE(topBins.size() == 1);
    CST_REQUIRE(topBins[0].operatorToken() && topBins[0].operatorToken()->token->text == "OR");
    auto andExpr = SyntaxNodeView::cast<BinaryExpressionView>(topBins[0].lhs());
    CST_REQUIRE(andExpr.has_value() && andExpr->operatorToken()->token->text == "AND");
    auto unaryExpr = SyntaxNodeView::cast<UnaryExpressionView>(andExpr->lhs());
    CST_REQUIRE(unaryExpr.has_value() && unaryExpr->operatorToken()->token->text == "NOT");
    auto eqExpr = SyntaxNodeView::cast<BinaryExpressionView>(unaryExpr->operand());
    CST_REQUIRE(eqExpr.has_value() && eqExpr->operatorToken()->token->text == "=");
    auto addExpr = SyntaxNodeView::cast<BinaryExpressionView>(eqExpr->lhs());
    CST_REQUIRE(addExpr.has_value() && addExpr->operatorToken()->token->text == "+");
    auto mulExpr = SyntaxNodeView::cast<BinaryExpressionView>(addExpr->rhs());
    CST_REQUIRE(mulExpr.has_value() && mulExpr->operatorToken()->token->text == "*");
  }

  // 2. DDL CREATE TABLE -> CreateClause, ColumnDefList, ColumnDef, ConstraintDef
  {
    const std::string ddl =
        "CREATE TABLE orders (\n"
        "  id BIGINT PRIMARY KEY,\n"
        "  user_id INT NOT NULL,\n"
        "  CONSTRAINT fk_user FOREIGN KEY (user_id) REFERENCES users(id)\n"
        ");";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, ddl);
    CST_REQUIRE(parsed.green && parsed.green->toText() == ddl);
    const auto red = parsed.redRoot();
    auto stmt = SyntaxNodeView::cast<StatementView>(red->children().front());
    CST_REQUIRE(stmt.has_value());
    auto createView = stmt->createClause();
    CST_REQUIRE(createView.has_value());
    CST_REQUIRE(createView->createToken() && createView->tableKeyword());
    CST_REQUIRE(createView->tableNameNode() != nullptr);
    auto colList = createView->columnDefList();
    CST_REQUIRE(colList.has_value());
    CST_REQUIRE(colList->columns().size() == 2);
    CST_REQUIRE(colList->constraints().size() == 1);
    CST_REQUIRE(colList->columns()[0].nameToken()->token->text == "id");
    CST_REQUIRE(colList->columns()[1].nameToken()->token->text == "user_id");
    CST_REQUIRE(colList->constraints()[0].nameToken()->token->text == "fk_user");
  }

  // 3. DML INSERT and UPDATE structural nodes
  {
    const std::string dml =
        "INSERT INTO users (id, email) VALUES (1, 'a'), (2, 'b'); "
        "UPDATE users SET email = 'x', org_id = 2 WHERE id = 1;";
    const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, dml);
    CST_REQUIRE(parsed.green && parsed.green->toText() == dml);
    auto script = SyntaxNodeView::cast<ScriptView>(parsed.redRoot());
    CST_REQUIRE(script.has_value() && script->statements().size() == 2);
    const auto ins = script->statements()[0].insertClause();
    CST_REQUIRE(ins.has_value());
    CST_REQUIRE(ins->columnList().has_value() && ins->columnList()->columnTokens().size() == 2);
    CST_REQUIRE(ins->valuesClause().has_value() && ins->valuesClause()->rowGroups().size() == 2);

    const auto upd = script->statements()[1].updateClause();
    CST_REQUIRE(upd.has_value() && upd->setClause().has_value());
    CST_REQUIRE(upd->setClause()->assignments().size() == 2);
  }
}

void testPhase37SyntaxMapBidirectionalAnchoring() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  usersDef.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersDef);

  const std::string sql = "SELECT u.id + 1 AS next_id, u.email FROM users u WHERE u.org_id = 10;";
  const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
  CST_REQUIRE(comp && comp->ok());
  const auto cst = parseSqlCst(Dialect::PostgreSQL, sql);
  const auto red = cst.redRoot();
  const SyntaxMap map = SyntaxMap::build(red, *comp);
  CST_REQUIRE(map.anchorCount() > 0);

  // AST -> CST
  const auto stmtId = comp->model.roots.front();
  const auto stmtNode = map.resolveStatement(*red, stmtId);
  CST_REQUIRE(stmtNode != nullptr && stmtNode->kind() == SyntaxKind::Statement);
  const auto tblPtr = map.syntaxForTable(stmtId, 0);
  CST_REQUIRE(tblPtr.has_value() && tblPtr->valid());

  const auto &stmtModel = comp->model.at(stmtId - 1);
  bool checkedExpr = false;
  for (compiler::ExprId eid = 0; eid < stmtModel.expressions.size(); ++eid) {
    const auto &e = stmtModel.expressions[eid];
    if (e.kind == compiler::ExprKind::Binary && e.value == "+") {
      const auto resolved = map.resolveExpression(*red, stmtId, eid);
      CST_REQUIRE(resolved != nullptr);
      CST_REQUIRE(resolved->kind() == SyntaxKind::BinaryExpression);
      checkedExpr = true;
      break;
    }
  }
  CST_REQUIRE(checkedExpr);

  // CST -> AST
  const std::size_t colOff = sql.find("u.id");
  CST_REQUIRE(colOff != std::string::npos);
  const auto sem = map.deepestSemanticAt(colOff + 2);
  CST_REQUIRE(sem.has_value());
  CST_REQUIRE(sem->inferredType.has_value());
  CST_REQUIRE(sem->inferredType->family == compiler::TypeFamily::Integer);
}

void testPhase37MainParserCstEventStreamPilot() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersDef);

  compiler::TableDefinition orgsDef;
  orgsDef.name = "orgs";
  orgsDef.columns.push_back({"id", compiler::ValueType::Integer});
  catalog.tables.push_back(orgsDef);

  // 1. Multi-clause SELECT with JOIN, precedence arithmetic, comments
  {
    const std::string sql =
        "SELECT /* proj */ u.id + 1 * 2 FROM users u "
        "INNER JOIN orgs o ON u.org_id = o.id "
        "WHERE u.id > 0 GROUP BY u.id ORDER BY u.id LIMIT 5; -- tail\n";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(out.compilation && out.compilation->ok());
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    CST_REQUIRE(out.parserEventCount > 0);
    const auto red = out.cst.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::Statement));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::SelectClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::FromClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::JoinClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::WhereClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::GroupByClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::OrderByClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::LimitClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::BinaryExpression));
  }

  // 2. DDL CREATE TABLE with comments
  {
    const std::string ddl =
        "CREATE TABLE orders (/* pk */ id BIGINT PRIMARY KEY, total NUMERIC(10, 2));";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, ddl, {}, &catalog);
    CST_REQUIRE(out.compilation && out.compilation->ok());
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == ddl);
    const auto red = out.cst.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::CreateClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ColumnDefList));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ColumnDef));
  }

  // 3. Broken SQL still yields 100% lossless Green CST without crashing
  {
    const std::string broken = "SELECT a FROM /* err */ WHERE ; SELECT 1;";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, broken, {}, &catalog);
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == broken);
    CST_REQUIRE(out.cst.green->hasErrors || (out.compilation && !out.compilation->ok()));
  }
}

void testPhase39MainParserFullDmlCteExprDdlEvents() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  usersDef.columns.push_back({"org_id", compiler::ValueType::Integer});
  catalog.tables.push_back(usersDef);

  // 1. WITH + CTE + SubqueryExpression + CaseExpression + FunctionCall + OverClause + QualifiedName + OrderByClause
  {
    const std::string sql =
        "WITH active AS (\n"
        "  SELECT u.id, u.org_id FROM users u WHERE u.id > 0\n"
        ")\n"
        "SELECT CASE WHEN a.org_id IS NULL THEN 0 ELSE 1 END, "
        "COUNT(a.id) OVER (PARTITION BY a.org_id ORDER BY a.id), "
        "(SELECT MAX(x.id) FROM users x) "
        "FROM active a ORDER BY (a.id + 1);";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(out.compilation && out.compilation->ok());
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    const auto red = out.cst.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::WithClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::CteDefinition));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::CaseExpression));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::FunctionCall));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ArgumentList));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::OverClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::QualifiedName));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::SubqueryExpression));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ParenthesizedGroup));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::OrderByClause));
  }

  // 2. Full DML: INSERT, UPDATE, DELETE
  {
    const std::string sql =
        "INSERT INTO users (id, email) VALUES (1, 'a@b.c'), (2, 'd@e.f');\n"
        "UPDATE users SET email = 'x@y.z', org_id = 3 WHERE id = 1;\n"
        "DELETE FROM users WHERE id = 2;\n";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(out.compilation && out.compilation->ok());
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    const auto red = out.cst.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::InsertClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::InsertColumnList));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::ValuesClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::UpdateClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::SetClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::Assignment));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::DeleteClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::FromClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::WhereClause));
  }

  // 3. DDL ALTER / DROP
  {
    const std::string sql = "ALTER TABLE users ADD COLUMN bio TEXT; DROP TABLE old_users;";
    const auto out = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(out.compilation && out.compilation->ok());
    CST_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    const auto red = out.cst.redRoot();
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::AlterClause));
    CST_REQUIRE(findKindRecursive(*red, SyntaxKind::DropClause));
  }

  // 4. IncrementalCstSession on unified main-Parser CST + fallback on broken SQL
  {
    const std::string script =
        "SELECT 1;\n"
        "UPDATE users SET email = 'a' WHERE id = 1;\n"
        "SELECT CASE WHEN 1 = 1 THEN 2 ELSE 3 END;\n";
    IncrementalCstSession session(Dialect::PostgreSQL, script);
    CST_REQUIRE(session.greenRoot() && session.greenRoot()->toText() == script);
    const auto red1 = session.redRoot();
    CST_REQUIRE(findKindRecursive(*red1, SyntaxKind::UpdateClause));
    CST_REQUIRE(findKindRecursive(*red1, SyntaxKind::SetClause));
    CST_REQUIRE(findKindRecursive(*red1, SyntaxKind::CaseExpression));

    // Edit middle statement only -> prefix & suffix should be reused losslessly
    const std::size_t pos = script.find("'a'");
    CST_REQUIRE(pos != std::string::npos);
    const auto st = session.applyEdit({{pos + 1, pos + 2}, "updated"});
    CST_REQUIRE(session.greenRoot()->toText() ==
                "SELECT 1;\n"
                "UPDATE users SET email = 'updated' WHERE id = 1;\n"
                "SELECT CASE WHEN 1 = 1 THEN 2 ELSE 3 END;\n");
    CST_REQUIRE(st.reusedSubtrees >= 2);
    CST_REQUIRE(st.reparsedSubtrees >= 1);

    // Edit with broken SQL -> seamless fallback without losing bytes
    const std::string cur = session.text();
    const std::size_t casePos = cur.find("CASE");
    CST_REQUIRE(casePos != std::string::npos);
    session.applyEdit({{casePos, casePos + 4}, "CASE ((("});
    CST_REQUIRE(session.greenRoot() && session.greenRoot()->toText() == session.text());
    CST_REQUIRE(session.greenRoot()->hasErrors);
  }
}

void testPhase41AllQuickFixesViaCstEditorAndLosslessFormat() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  catalog.tables.push_back(usersDef);

  compiler::TableDefinition ordersDef;
  ordersDef.name = "orders";
  ordersDef.columns.push_back({"id", compiler::ValueType::Integer});
  ordersDef.columns.push_back({"user_id", compiler::ValueType::Integer});
  catalog.tables.push_back(ordersDef);

  auto applyFixById = [&](const std::string &sql, const std::string &fixId,
                          std::size_t cursorPos) -> std::string {
    const auto comp = compiler::compile(Dialect::PostgreSQL, sql, {}, &catalog);
    CST_REQUIRE(comp != nullptr);
    const auto fixes = compiler::computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, &catalog,
                                                      {}, cursorPos);
    for (const auto &f : fixes) {
      if (f.id == fixId) return applyEditsDescending(sql, f.edits);
    }
    return {};
  };

  // 1. Migrated QuickFixes preserve surrounding comments verbatim
  {
    const std::string sql = "SELECT /* keep-comment */ emial FROM users u;";
    const auto fixed = applyFixById(sql, "fix.did_you_mean", sql.find("emial") + 1);
    CST_REQUIRE(fixed == "SELECT /* keep-comment */ email FROM users u;");
  }
  {
    const std::string sql = "SELECT /* ambig */ id FROM users u JOIN orders o ON u.id = o.user_id;";
    const auto fixed = applyFixById(sql, "fix.qualify_column", sql.find("id FROM") + 1);
    CST_REQUIRE(!fixed.empty() && fixed.find("/* ambig */") != std::string::npos);
  }
  {
    const std::string sql = "SELECT u.id FROM users u JOIN orders u ON u.id = u.user_id;";
    const auto fixed = applyFixById(sql, "fix.rename_duplicate_alias", sql.find("orders u") + 7);
    CST_REQUIRE(!fixed.empty() && fixed.find("u_2") != std::string::npos);
  }
  {
    const std::string sql = "SELECT /* in */ id FROM users WHERE id IN (1, 2, 3);";
    const auto fixed = applyFixById(sql, "fix.in_list_to_or_chain", sql.find("IN (") + 1);
    CST_REQUIRE(fixed.find("/* in */") != std::string::npos &&
                fixed.find("id = 1 OR id = 2 OR id = 3") != std::string::npos);
  }
  {
    const std::string sql = "SELECT /* comma */ u.id, o.user_id FROM users u, orders o WHERE u.id = o.user_id AND u.id > 0;";
    const auto fixed = applyFixById(sql, "fix.comma_join_to_inner_join", sql.find("users u") + 1);
    CST_REQUIRE(fixed.find("/* comma */") != std::string::npos &&
                fixed.find("INNER JOIN") != std::string::npos);
  }
  {
    const std::string sql = "SELECT /* subq */ s.id FROM (SELECT id FROM users) s;";
    const auto fixed = applyFixById(sql, "fix.extract_subquery_to_cte", sql.find("FROM users"));
    CST_REQUIRE(fixed.find("WITH s AS") != std::string::npos &&
                fixed.find("/* subq */") != std::string::npos);
  }

  // 2. formatStatementRangePreservingTrivia leaves sibling statements and edge comments byte-identical
  {
    const std::string stmt1 = "select   1   as   keep_verbatim;\n";
    const std::string leadComment = "-- header comment must survive\n";
    const std::string stmt2 = "select id,email from users where id=1;";
    const std::string trailComment = " /* inline tail */";
    const std::string stmt3 = "\nselect   2  as  also_verbatim;";
    const std::string full = stmt1 + leadComment + stmt2 + trailComment + stmt3;

    const std::size_t off = stmt1.size() + leadComment.size() + 3;
    const auto res = formatStatementRangePreservingTrivia(
        Dialect::PostgreSQL, full, {off, off + 10});
    CST_REQUIRE(res.ok);
    CST_REQUIRE(res.newText.rfind(stmt1 + leadComment, 0) == 0);
    const std::string tail = trailComment + stmt3;
    CST_REQUIRE(res.newText.compare(res.newText.size() - tail.size(), tail.size(), tail) == 0);
    CST_REQUIRE(res.newText.find("FROM users") != std::string::npos);
  }
}

void testPhase45MergeUnionReturningAndDefaultMainParserSession() {
  compiler::MemoryCatalog catalog;
  compiler::TableDefinition usersDef;
  usersDef.name = "users";
  usersDef.columns.push_back({"id", compiler::ValueType::Integer});
  usersDef.columns.push_back({"email", compiler::ValueType::String});
  catalog.tables.push_back(usersDef);

  compiler::TableDefinition stageDef;
  stageDef.name = "stage_users";
  stageDef.columns.push_back({"id", compiler::ValueType::Integer});
  stageDef.columns.push_back({"email", compiler::ValueType::String});
  catalog.tables.push_back(stageDef);

  // 1. MERGE + RETURNING + UNION/INTERSECT/EXCEPT via main parser events
  {
    const std::string mergeSql =
        "MERGE INTO users t USING stage_users s ON t.id = s.id "
        "WHEN MATCHED THEN UPDATE SET email = s.email "
        "WHEN NOT MATCHED THEN INSERT (id, email) VALUES (s.id, s.email);";
    const auto outM = parseSqlCstWithMainParser(Dialect::PostgreSQL, mergeSql, {}, &catalog);
    CST_REQUIRE(outM.compilation && outM.compilation->ok());
    CST_REQUIRE(outM.cst.green && outM.cst.green->toText() == mergeSql);
    CST_REQUIRE(findKindRecursive(*outM.cst.redRoot(), SyntaxKind::MergeClause));

    const std::string retSql =
        "UPDATE users SET email = 'z@x.com' WHERE id = 1 RETURNING id, email;";
    const auto outR = parseSqlCstWithMainParser(Dialect::PostgreSQL, retSql, {}, &catalog);
    CST_REQUIRE(outR.compilation && outR.compilation->ok());
    CST_REQUIRE(outR.cst.green && outR.cst.green->toText() == retSql);
    CST_REQUIRE(findKindRecursive(*outR.cst.redRoot(), SyntaxKind::ReturningClause));

    const std::string setSql =
        "SELECT id FROM users UNION ALL SELECT id FROM stage_users ORDER BY id;";
    const auto outS = parseSqlCstWithMainParser(Dialect::PostgreSQL, setSql, {}, &catalog);
    CST_REQUIRE(outS.compilation && outS.compilation->ok());
    CST_REQUIRE(outS.cst.green && outS.cst.green->toText() == setSql);
    CST_REQUIRE(findKindRecursive(*outS.cst.redRoot(), SyntaxKind::SetOperationClause));
  }

  // 2. 40-statement script edit latency + 200-case fuzz on unified main-Parser CST
  {
    std::string script;
    for (int i = 0; i < 40; ++i) {
      script += "SELECT id, email FROM users WHERE id = " + std::to_string(i) + ";\n";
    }
    IncrementalCstSession sess(Dialect::PostgreSQL, script);
    CST_REQUIRE(sess.greenRoot()->toText() == script);
    const std::size_t pos = script.find("= 20;");
    CST_REQUIRE(pos != std::string::npos);
    const auto t0 = std::chrono::steady_clock::now();
    const auto st = sess.applyEdit({{pos + 2, pos + 4}, "999"});
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    CST_REQUIRE(st.reusedSubtrees == 39 && st.reparsedSubtrees == 1);
    CST_REQUIRE(ms < 15.0);

    std::mt19937 rng(4245u);
    const std::vector<std::string> patches = {" id ", " + 1 ", " /* c */ ", " UNION SELECT 1 FROM users ", " (( ", "';"};
    for (int k = 0; k < 200; ++k) {
      const std::string &cur = sess.text();
      if (cur.size() < 20) break;
      const std::size_t b = rng() % (cur.size() - 5);
      const std::size_t len = rng() % std::min<std::size_t>(6, cur.size() - b);
      const std::string &rep = patches[rng() % patches.size()];
      sess.applyEdit({{b, b + len}, rep});
      CST_REQUIRE(sess.greenRoot() && sess.greenRoot()->toText() == sess.text());
    }
  }
}

void testPhase48LosslessCstDocumentFormatter() {
  // 1. Multi-statement SQL with header comments, inline /* block */, trailing -- line comments,
  // CTE, LEFT JOIN, CASE WHEN, quoted identifiers, string literals, and trailing file comment.
  const std::string src =
      "-- header comment line 1\n"
      "-- header comment line 2\n"
      "with cte as (select id, email from users) "
      "select /* inline col */ u.\"FirstName\", u.id, -- keep select comment\n"
      "case when u.id > 0 then 'LowerKept' else 'Zero' end "
      "from cte u left join users b on u.id=b.id "
      "where u.id between 1 and 10 and u.email='keep@example.com' -- keep where comment\n"
      "order by u.id desc;\n"
      "insert into users(id,email) values(9,'v@x.com');\n"
      "-- trailing eof comment";

  const auto r1 = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, src);
  CST_REQUIRE(r1.ok);
  CST_REQUIRE(r1.formattedStatements == 2);
  CST_REQUIRE(r1.preservedComments == 6);
  CST_REQUIRE(r1.sql.find("-- header comment line 1") != std::string::npos);
  CST_REQUIRE(r1.sql.find("-- header comment line 2") != std::string::npos);
  CST_REQUIRE(r1.sql.find("/* inline col */") != std::string::npos);
  CST_REQUIRE(r1.sql.find("-- keep select comment") != std::string::npos);
  CST_REQUIRE(r1.sql.find("-- keep where comment") != std::string::npos);
  CST_REQUIRE(r1.sql.find("-- trailing eof comment") != std::string::npos);
  CST_REQUIRE(r1.sql.find("\"FirstName\"") != std::string::npos);
  CST_REQUIRE(r1.sql.find("'LowerKept'") != std::string::npos);
  CST_REQUIRE(r1.sql.find("'keep@example.com'") != std::string::npos);
  CST_REQUIRE(r1.sql.find("SELECT") != std::string::npos);
  CST_REQUIRE(r1.sql.find("LEFT JOIN") != std::string::npos);
  CST_REQUIRE(r1.sql.find("INSERT INTO") != std::string::npos);

  // Idempotency
  const auto r2 = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r1.sql);
  CST_REQUIRE(r2.ok);
  CST_REQUIRE(r2.sql == r1.sql);

  // 2. KeywordCase::Lower and KeywordCase::Preserve
  {
    compiler::FormatStyle lowerStyle;
    lowerStyle.keywordCase = compiler::KeywordCase::Lower;
    const auto rl = formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "SELECT /* keep */ id FROM users WHERE id=1;", lowerStyle);
    CST_REQUIRE(rl.ok);
    CST_REQUIRE(rl.sql.find("select") != std::string::npos);
    CST_REQUIRE(rl.sql.find("from") != std::string::npos);
    CST_REQUIRE(rl.sql.find("/* keep */") != std::string::npos);

    compiler::FormatStyle keepStyle;
    keepStyle.keywordCase = compiler::KeywordCase::Preserve;
    const auto rk = formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "SeLeCt id fRoM users;", keepStyle);
    CST_REQUIRE(rk.ok);
    CST_REQUIRE(rk.sql.find("SeLeCt") != std::string::npos);
    CST_REQUIRE(rk.sql.find("fRoM") != std::string::npos);
  }

  // 3. Partial-error script preserves broken statement verbatim while formatting healthy siblings
  {
    const std::string mixed = "select   1+2;\nselect from ((;\nselect   id   from   users;";
    const auto rm = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, mixed);
    CST_REQUIRE(rm.ok);
    CST_REQUIRE(rm.verbatimErrorStatements >= 1);
    CST_REQUIRE(rm.formattedStatements >= 1);
    CST_REQUIRE(rm.sql.find("select from ((;") != std::string::npos);
    CST_REQUIRE(rm.sql.find("1 + 2") != std::string::npos);
    CST_REQUIRE(rm.sql.find("SELECT id") != std::string::npos);
    CST_REQUIRE(rm.sql.find("FROM users;") != std::string::npos);
  }
}

void testPhase49SubBlockIncrementalCstReuse() {
  // 1. 10-CTE single query: editing inside CTE #7 reuses all 9 sibling CteDefinitions (< 10ms)
  {
    std::string sql = "WITH\n";
    for (int i = 1; i <= 10; ++i) {
      sql += "  c" + std::to_string(i) + " AS (SELECT id FROM " +
             (i == 1 ? std::string("users") : ("c" + std::to_string(i - 1))) +
             " WHERE id = " + std::to_string(i) + ")";
      if (i < 10) sql += ",";
      sql += "\n";
    }
    sql += "SELECT id FROM c10;";

    IncrementalCstSession sess(Dialect::PostgreSQL, sql);
    CST_REQUIRE(sess.greenRoot()->toText() == sql);

    const std::size_t pos = sql.find("WHERE id = 7)");
    CST_REQUIRE(pos != std::string::npos);
    const auto t0 = std::chrono::steady_clock::now();
    const auto st = sess.applyEdit({{pos + 11, pos + 12}, "777"});
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    CST_REQUIRE(st.reusedInnerBlocks >= 9);
    CST_REQUIRE(st.reparsedInnerBlocks == 1);
    CST_REQUIRE(sess.greenRoot()->toText() == sess.text());
    CST_REQUIRE(ms < 10.0);
  }

  // 2. Single procedural routine with 8 sibling BEGIN...END sub-blocks: editing block #5 reuses >= 7 blocks
  {
    std::string proc = "CREATE PROCEDURE big_proc() IS\nBEGIN\n";
    for (int i = 1; i <= 8; ++i) {
      proc += "  BEGIN v_x := " + std::to_string(i) + "; END;\n";
    }
    proc += "END;";

    IncrementalCstSession sess(Dialect::Oracle, proc);
    CST_REQUIRE(sess.greenRoot()->toText() == proc);

    const std::size_t pos = proc.find("v_x := 5;");
    CST_REQUIRE(pos != std::string::npos);
    const auto st = sess.applyEdit({{pos + 7, pos + 8}, "555"});
    CST_REQUIRE(st.reusedInnerBlocks >= 7);
    CST_REQUIRE(st.reparsedInnerBlocks == 1);
    CST_REQUIRE(sess.greenRoot()->toText() == sess.text());
  }
}

void testPhase51MainParserCreateClauseAndSelectItemEvents() {
  // 1. Multi-item SELECT via parseSqlCstWithMainParser and IncrementalCstSession
  {
    const std::string sql = "SELECT u.id, u.email AS mail FROM users u;";
    const auto mainOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql);
    CST_REQUIRE(mainOut.cst.green && mainOut.cst.green->toText() == sql);
    const auto rootRed = RedNode::makeRoot(mainOut.cst.green);
    const auto script = SyntaxNodeView::cast<ScriptView>(rootRed);
    CST_REQUIRE(script.has_value());
    const auto stmts = script->statements();
    CST_REQUIRE(stmts.size() == 1);
    const auto sel = stmts[0].selectClause();
    CST_REQUIRE(sel.has_value());
    const auto list = sel->itemList();
    CST_REQUIRE(list.has_value());
    const auto items = list->items();
    CST_REQUIRE(items.size() == 2);
    CST_REQUIRE(items[1].aliasToken() != nullptr);

    IncrementalCstSession sess(Dialect::PostgreSQL, sql);
    CST_REQUIRE(sess.greenRoot()->toText() == sql);
    const auto sessRoot = RedNode::makeRoot(sess.greenRoot());
    const auto sessScript = SyntaxNodeView::cast<ScriptView>(sessRoot);
    CST_REQUIRE(sessScript.has_value() && sessScript->statements().size() == 1);
    const auto sessSel = sessScript->statements()[0].selectClause();
    CST_REQUIRE(sessSel && sessSel->itemList() && sessSel->itemList()->items().size() == 2);
  }

  // 2. Single-item SELECT preserves SelectItemList -> SelectItem nesting on identical byte span
  {
    const std::string sql = "SELECT * FROM users;";
    const auto mainOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql);
    CST_REQUIRE(mainOut.cst.green && mainOut.cst.green->toText() == sql);
    const auto rootRed = RedNode::makeRoot(mainOut.cst.green);
    const auto script = SyntaxNodeView::cast<ScriptView>(rootRed);
    CST_REQUIRE(script && script->statements().size() == 1);
    const auto sel = script->statements()[0].selectClause();
    CST_REQUIRE(sel && sel->itemList());
    const auto items = sel->itemList()->items();
    CST_REQUIRE(items.size() == 1);
    CST_REQUIRE(items[0].isStar());
  }

  // 3. CREATE TABLE produces CreateClause and ColumnDefList cleanly
  {
    const std::string sql = "CREATE TABLE t1 (id INT PRIMARY KEY, name TEXT);";
    const auto mainOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql);
    CST_REQUIRE(mainOut.cst.green && mainOut.cst.green->toText() == sql);
    const auto rootRed = RedNode::makeRoot(mainOut.cst.green);
    const auto script = SyntaxNodeView::cast<ScriptView>(rootRed);
    CST_REQUIRE(script && script->statements().size() == 1);
    const auto cc = script->statements()[0].createClause();
    CST_REQUIRE(cc.has_value());
    CST_REQUIRE(cc->columnDefList().has_value());
  }
}

bool containsSyntaxKind(const GreenNode &node, SyntaxKind target) {
  if (node.kind == target)
    return true;
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub && containsSyntaxKind(*sub, target))
        return true;
    }
  }
  return false;
}

void testPhase52MainParserErrorStateCstAndSingleLex() {
  // 1. Broken projection statement yields main-parser ErrorNode CST directly & preserves lossless bytes
  {
    const std::string sql = "SELECT a, + FROM users; SELECT b FROM orders;";
    const auto mainOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, sql);
    CST_REQUIRE(mainOut.compilation != nullptr);
    CST_REQUIRE(mainOut.cst.green && mainOut.cst.green->toText() == sql);
    CST_REQUIRE(containsSyntaxKind(*mainOut.cst.green, SyntaxKind::ErrorNode));

    IncrementalCstSession sess(Dialect::PostgreSQL, sql);
    CST_REQUIRE(sess.greenRoot()->toText() == sql);
    const auto rootRed = RedNode::makeRoot(sess.greenRoot());
    const auto script = SyntaxNodeView::cast<ScriptView>(rootRed);
    CST_REQUIRE(script && script->statements().size() == 2);
    CST_REQUIRE(script->statements()[0].syntax()->green->hasErrors);
    CST_REQUIRE(!script->statements()[1].syntax()->green->hasErrors);
    CST_REQUIRE(script->statements()[1].selectClause().has_value());
    CST_REQUIRE(script->statements()[1].selectClause()->itemList().has_value());
  }

  // 2. Missing projection before FROM + lossless formatter keeps broken statement verbatim
  {
    const std::string sql = "SELECT a, FROM users;\nselect b from orders;";
    IncrementalCstSession sess(Dialect::PostgreSQL, sql);
    CST_REQUIRE(sess.greenRoot()->toText() == sql);
    const auto rootRed = RedNode::makeRoot(sess.greenRoot());
    const auto script = SyntaxNodeView::cast<ScriptView>(rootRed);
    CST_REQUIRE(script && script->statements().size() == 2);
    CST_REQUIRE(script->statements()[0].syntax()->green->hasErrors);

    const auto fmt = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, sql);
    CST_REQUIRE(fmt.ok);
    CST_REQUIRE(fmt.verbatimErrorStatements >= 1);
    CST_REQUIRE(fmt.formattedStatements >= 1);
    CST_REQUIRE(fmt.sql.find("SELECT a, FROM users;") != std::string::npos);
    CST_REQUIRE(fmt.sql.find("SELECT b") != std::string::npos);
  }
}

void testPhase53RefactoringsAndConfigurableCstFormat() {
  auto applyFixById = [](Dialect dialect, const std::string &sql, std::size_t cursor,
                         const std::string &id) -> std::string {
    const auto comp = compile(dialect, sql);
    CST_REQUIRE(comp != nullptr);
    const auto fixes = computeSqlQuickFixes(dialect, sql, *comp, nullptr, {}, cursor);
    for (const auto &qf : fixes) {
      if (qf.id == id && !qf.edits.empty()) {
        std::string out = sql;
        auto edits = qf.edits;
        std::sort(edits.begin(), edits.end(),
                  [](const compiler::TextEdit &a, const compiler::TextEdit &b) {
          return a.range.begin != b.range.begin ? a.range.begin > b.range.begin
                                                : a.range.end > b.range.end;
        });
        for (const auto &ed : edits) {
          out.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
        }
        return out;
      }
    }
    return {};
  };

  // 1. fix.or_chain_to_in_list
  {
    const std::string sql =
        "SELECT id FROM users WHERE /* keep */ status = 'a' OR status = 'b' OR status = 'c';";
    const std::size_t pos = sql.find("status = 'b'");
    CST_REQUIRE(pos != std::string::npos);
    const std::string rewritten = applyFixById(Dialect::PostgreSQL, sql, pos, "fix.or_chain_to_in_list");
    CST_REQUIRE(rewritten.find("status IN ('a', 'b', 'c')") != std::string::npos);
    CST_REQUIRE(rewritten.find("/* keep */") != std::string::npos);
  }

  // 2. fix.case_is_null_to_coalesce (IS NULL and IS NOT NULL)
  {
    const std::string sql1 = "SELECT CASE WHEN email IS NULL THEN 'n/a' ELSE email END FROM users;";
    const std::string out1 =
        applyFixById(Dialect::PostgreSQL, sql1, sql1.find("CASE"), "fix.case_is_null_to_coalesce");
    CST_REQUIRE(out1.find("COALESCE(email, 'n/a')") != std::string::npos);

    const std::string sql2 =
        "SELECT CASE WHEN email IS NOT NULL THEN email ELSE 'none' END FROM users;";
    const std::string out2 =
        applyFixById(Dialect::PostgreSQL, sql2, sql2.find("CASE"), "fix.case_is_null_to_coalesce");
    CST_REQUIRE(out2.find("COALESCE(email, 'none')") != std::string::npos);
  }

  // 3. fix.distinct_to_group_by
  {
    const std::string sql = "SELECT DISTINCT /* cmt */ id, email FROM users ORDER BY id;";
    const std::string out =
        applyFixById(Dialect::PostgreSQL, sql, sql.find("DISTINCT"), "fix.distinct_to_group_by");
    CST_REQUIRE(out.find("DISTINCT") == std::string::npos);
    CST_REQUIRE(out.find("GROUP BY id, email") != std::string::npos);
    CST_REQUIRE(out.find("/* cmt */") != std::string::npos);
  }

  // 4. Configurable CST formatter: Leading commas + Vertical DDL columns + CASE branches
  {
    compiler::FormatStyle st;
    st.commaPosition = compiler::CommaPosition::Leading;
    st.selectList = compiler::ListLayout::Vertical;
    st.ddlColumns = compiler::ListLayout::Vertical;
    st.indentCaseBranches = true;

    const std::string ddlSql =
        "CREATE TABLE items (/* pk */ id INT PRIMARY KEY, name TEXT, qty INT);";
    const auto ddlFmt = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, ddlSql, st);
    CST_REQUIRE(ddlFmt.ok);
    CST_REQUIRE(ddlFmt.sql.find("/* pk */") != std::string::npos);
    CST_REQUIRE(ddlFmt.sql.find("\n  , name") != std::string::npos);

    const std::string qSql =
        "SELECT id, CASE WHEN qty > 0 THEN 1 ELSE 0 END AS flag, name FROM items;";
    const auto qFmt = formatSqlCstPreservingTrivia(Dialect::PostgreSQL, qSql, st);
    CST_REQUIRE(qFmt.ok);
    CST_REQUIRE(qFmt.sql.find("\n  WHEN") != std::string::npos ||
                qFmt.sql.find("\n    WHEN") != std::string::npos);
    CST_REQUIRE(qFmt.sql.find("\n    ELSE") != std::string::npos ||
                qFmt.sql.find("\n  ELSE") != std::string::npos);
    CST_REQUIRE(qFmt.sql.find("\n  , name") != std::string::npos ||
                qFmt.sql.find(", name") != std::string::npos);
  }
}

void testFormatSqlPreferredAndRangePreferred() {
  const std::string sql =
      "-- header comment\n"
      "select a, b /* mid */ from t where a = 1;\n"
      "select from where (((;\n"
      "select c from t2; -- tail\n";
  const auto r1 = formatSqlPreferred(Dialect::PostgreSQL, sql);
  assert(r1.ok() && r1.syntaxSupported);
  assert(r1.sql.find("-- header comment") != std::string::npos);
  assert(r1.sql.find("/* mid */") != std::string::npos);
  assert(r1.sql.find("-- tail") != std::string::npos);
  assert(r1.sql.find("select from where (((;") != std::string::npos);
  const auto r2 = formatSqlPreferred(Dialect::PostgreSQL, r1.sql);
  assert(r2.ok() && r2.sql == r1.sql);

  const std::string rangeSrc = "select a from t1;\nselect x,y from t2 where x=1;";
  const std::size_t secondStart = rangeSrc.find("select x");
  const auto rr = formatSqlRangePreferred(
      Dialect::PostgreSQL, rangeSrc, {secondStart, rangeSrc.size()});
  assert(rr.ok() && rr.syntaxSupported);
  assert(rr.sql.find("select a from t1;") == 0);
  assert(rr.sql.find("SELECT") != std::string::npos);
}

void testCstFormatterDdlAndProceduralBodies() {
  // 1. Trailing DDL options on CREATE TABLE and CREATE SEQUENCE
  compiler::FormatStyle ddlStyle;
  ddlStyle.ddlOptions = compiler::ListLayout::Vertical;
  const std::string tblSql =
      "create table items (id int primary key, label varchar(256), amt decimal(18, 4)) "
      "ENGINE = InnoDB DEFAULT CHARSET = utf8mb4;";
  const auto tblFmt = formatSqlCstPreservingTrivia(Dialect::MySQL, tblSql, ddlStyle);
  assert(tblFmt.ok);
  assert(tblFmt.sql.find("varchar(256)") != std::string::npos ||
         tblFmt.sql.find("VARCHAR(256)") != std::string::npos);
  assert(tblFmt.sql.find("decimal(18, 4)") != std::string::npos ||
         tblFmt.sql.find("DECIMAL(18, 4)") != std::string::npos);
  assert(tblFmt.sql.find("\n  ENGINE = InnoDB") != std::string::npos);
  assert(tblFmt.sql.find("\n  DEFAULT CHARSET = utf8mb4") != std::string::npos);
  assert(formatSqlCstPreservingTrivia(Dialect::MySQL, tblFmt.sql, ddlStyle).sql == tblFmt.sql);

  const auto seqFmt = formatSqlCstPreservingTrivia(
      Dialect::PostgreSQL, "create sequence seq start with 1 increment by 2;", ddlStyle);
  assert(seqFmt.ok);
  assert(seqFmt.sql.find("\n  START WITH 1") != std::string::npos);
  assert(seqFmt.sql.find("\n  INCREMENT BY 2") != std::string::npos);

  // 2. Empty parentheses and type modifiers stay tight even under Vertical layout
  compiler::FormatStyle vertStyle;
  vertStyle.ddlColumns = compiler::ListLayout::Vertical;
  vertStyle.functionArguments = compiler::ListLayout::Vertical;
  const auto tightFmt = formatSqlCstPreservingTrivia(
      Dialect::Oracle, "ALTER TABLE t MODIFY (label varchar2(256 CHAR), amount number(18, -2));",
      vertStyle);
  assert(tightFmt.ok);
  assert(tightFmt.sql.find("varchar2(256 CHAR)") != std::string::npos ||
         tightFmt.sql.find("VARCHAR2(256 CHAR)") != std::string::npos);

  // 3. Standalone procedural block indentation & idempotence
  const std::string blockSql =
      "DECLARE v_x INT; BEGIN IF v_x > 0 THEN RETURN v_x; ELSE RETURN 0; END IF; END;";
  const auto blockFmt = formatSqlPreferred(Dialect::PostgreSQL, blockSql);
  assert(blockFmt.ok());
  assert(blockFmt.sql.find("DECLARE\n  v_x INT;\nBEGIN\n") == 0);
  assert(blockFmt.sql.find("\nEND;") != std::string::npos);
  assert(formatSqlPreferred(Dialect::PostgreSQL, blockFmt.sql).sql == blockFmt.sql);

  // 4. Dollar-quoted PL/pgSQL body formatted recursively; non-SQL python body preserved verbatim
  const std::string plpgsql =
      "CREATE OR REPLACE FUNCTION f() RETURNS int LANGUAGE plpgsql AS $body$ "
      "BEGIN RETURN 1; END; $body$;";
  const auto plFmt = formatSqlPreferred(Dialect::PostgreSQL, plpgsql);
  assert(plFmt.ok());
  assert(plFmt.sql.find("$body$\nBEGIN\n  RETURN 1;\nEND;\n$body$") != std::string::npos);

  const std::string pyFn =
      "CREATE FUNCTION pyf() RETURNS text LANGUAGE python AS $$not a SQL body$$;";
  const auto pyFmt = formatSqlPreferred(Dialect::PostgreSQL, pyFn);
  assert(pyFmt.ok());
  assert(pyFmt.sql.find("$$not a SQL body$$") != std::string::npos);

  // 5. Exact FormatTokenMapping populated on formatSqlPreferred
  const std::string qSrc = "select a, b from t where a = 1;";
  const auto pref = formatSqlPreferred(Dialect::PostgreSQL, qSrc);
  assert(pref.ok() && pref.syntaxSupported && !pref.mapping.empty());
  for (const auto &m : pref.mapping) {
    assert(m.before.end <= qSrc.size());
    assert(m.after.end <= pref.sql.size());
  }
}

} // namespace

int main() {
  testLosslessRoundTripAcrossDialects();
  testStructureClausesAndRedNavigation();
  testLocalErrorRecoveryPreservesSubsequentStatements();
  testCstRangeFormatting();
  testCstFoldingBreadcrumbsAndSelection();
  testMultiStepSemanticRefactorings();
  testIncrementalCstReuseAndLatencyBudget();
  testDeterministicEditingFuzzSuite1000Cases();
  testPhase32OptimizerQuickFixesAndInlayHints();
  testPhase34ExpressionLevelCstNodes();
  testPhase35StringInterner();
  testPhase35GreenCacheTokenAndTriviaIsolation();
  testPhase35GreenCacheSubtreeDeduplication();
  testPhase35IncrementalCacheAndLargeScriptBenchmark();
  testPhase36TypedCstWrappers();
  testPhase36CstEditorLosslessMutations();
  testPhase36QuickFixAndRenameCommentPreservation();
  testPhase37DeepCstGrammarRefinement();
  testPhase37SyntaxMapBidirectionalAnchoring();
  testPhase37MainParserCstEventStreamPilot();
  testPhase39MainParserFullDmlCteExprDdlEvents();
  testPhase41AllQuickFixesViaCstEditorAndLosslessFormat();
  testPhase45MergeUnionReturningAndDefaultMainParserSession();
  testPhase48LosslessCstDocumentFormatter();
  testPhase49SubBlockIncrementalCstReuse();
  testPhase51MainParserCreateClauseAndSelectItemEvents();
  testPhase52MainParserErrorStateCstAndSingleLex();
  testPhase53RefactoringsAndConfigurableCstFormat();
  testFormatSqlPreferredAndRangePreferred();
  testCstFormatterDdlAndProceduralBodies();
  std::cout << "quesail-sql-cst-tests (Phases 28-53) passed\n";
  return 0;
}
