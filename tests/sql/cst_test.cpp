#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/compiler/compiler.hpp"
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

} // namespace

int main() {
  testLosslessRoundTripAcrossDialects();
  testStructureClausesAndRedNavigation();
  testLocalErrorRecoveryPreservesSubsequentStatements();
  std::cout << "quesail-sql-cst-tests (Phase 28) passed\n";
  return 0;
}
