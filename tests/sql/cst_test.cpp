#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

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
  const std::size_t usersOff = sql.find("users");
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
  assert(crumbs.size() >= 4);
  assert(crumbs.front().kind == SyntaxKind::Statement);
  assert(crumbs.back().kind == SyntaxKind::WhereClause);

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

} // namespace

int main() {
  testLosslessRoundTripAcrossDialects();
  testStructureClausesAndRedNavigation();
  testLocalErrorRecoveryPreservesSubsequentStatements();
  testCstRangeFormatting();
  testCstFoldingBreadcrumbsAndSelection();
  testMultiStepSemanticRefactorings();
  std::cout << "quesail-sql-cst-tests (Phases 28-29) passed\n";
  return 0;
}
