// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/cst/direct_parser.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace quesail::sql;
namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;
namespace opt = quesail::sql::optimizer;

static bool isSliceInsideSource(std::string_view slice, const std::string &source) noexcept {
  if (slice.empty()) return true;
  const char *srcBegin = source.data();
  const char *srcEnd = source.data() + source.size();
  return slice.data() >= srcBegin && (slice.data() + slice.size()) <= srcEnd;
}

static std::shared_ptr<const cst::GreenToken> mkTok(std::string text, sc::TokenKind tk,
                                                    std::string leadWs = {}) {
  std::vector<cst::GreenTrivia> lead;
  if (!leadWs.empty()) lead.push_back({cst::SyntaxKind::WhitespaceTrivia, std::move(leadWs)});
  return cst::GreenToken::make(cst::SyntaxKind::Token, tk, text, text, std::move(lead));
}

static void testEventStreamLeftRecursionAndAbandon() {
  // Tokens representing: a + b * c
  const std::string src = "a + b * c";
  std::vector<std::shared_ptr<const cst::GreenToken>> toks = {
      mkTok("a", sc::TokenKind::Word),
      mkTok("+", sc::TokenKind::Symbol, " "),
      mkTok("b", sc::TokenKind::Word, " "),
      mkTok("*", sc::TokenKind::Symbol, " "),
      mkTok("c", sc::TokenKind::Word, " "),
  };

  cst::CstEventStream stream;
  stream.startNode(cst::SyntaxKind::Script);

  // Speculative branch abandoned cleanly
  const auto specCp = stream.checkpoint();
  stream.startNode(cst::SyntaxKind::ErrorNode);
  stream.token(0);
  stream.finishNode();
  stream.abandon(specCp);

  // Left-recursive wrapping via checkpoint() + startNodeAt()
  const auto exprCp = stream.checkpoint();
  stream.startNode(cst::SyntaxKind::QualifiedName);
  stream.token(0); // a
  stream.finishNode();

  stream.startNodeAt(exprCp, cst::SyntaxKind::BinaryExpression);
  stream.token(1); // +

  const auto rhsCp = stream.checkpoint();
  stream.startNode(cst::SyntaxKind::QualifiedName);
  stream.token(2); // b
  stream.finishNode();

  stream.startNodeAt(rhsCp, cst::SyntaxKind::BinaryExpression);
  stream.token(3); // *
  stream.token(4); // c
  stream.finishNode(); // inner BinaryExpression

  stream.finishNode(); // outer BinaryExpression
  stream.finishNode(); // Script

  const auto built = cst::buildGreenTreeFromEvents(src, toks, stream);
  assert(built.green != nullptr);
  assert(built.green->toText() == src);
  assert(!built.green->hasErrors);

  const auto root = cst::SyntaxRef::root(built.green.get(), src);
  const auto outer = root.firstChildOfKind(cst::SyntaxKind::BinaryExpression).as<cst::BinaryExprRef>();
  assert(outer.has_value());
  assert(outer->fullText() == "a + b * c");
  assert(isSliceInsideSource(outer->fullText(), src));
  assert(outer->lhs().text() == "a");
  assert(outer->operatorToken().text() == "+");
  const auto inner = outer->rhs().as<cst::BinaryExprRef>();
  assert(inner.has_value());
  assert(inner->operatorToken().text() == "*");
  assert(isSliceInsideSource(inner->fullText(), src));
}

static void testMissingTokenZeroWidthLossless() {
  const std::string src = "SELECT a FROM  WHERE b = 1";
  std::vector<std::shared_ptr<const cst::GreenToken>> toks = {
      mkTok("SELECT", sc::TokenKind::Word),
      mkTok("a", sc::TokenKind::Word, " "),
      mkTok("FROM", sc::TokenKind::Word, " "),
      mkTok("WHERE", sc::TokenKind::Word, "  "),
      mkTok("b", sc::TokenKind::Word, " "),
      mkTok("=", sc::TokenKind::Symbol, " "),
      mkTok("1", sc::TokenKind::Number, " "),
  };

  cst::CstEventStream stream;
  stream.startNode(cst::SyntaxKind::Script);
  stream.startNode(cst::SyntaxKind::Statement);
  stream.token(0); // SELECT
  stream.token(1); // a
  stream.token(2); // FROM
  stream.missingToken("table name", {14, 14});
  stream.token(3); // WHERE
  stream.token(4); // b
  stream.token(5); // =
  stream.token(6); // 1
  stream.finishNode();
  stream.finishNode();

  const auto built = cst::buildGreenTreeFromEvents(src, toks, stream);
  assert(built.green != nullptr);
  assert(built.green->toText() == src);
  assert(built.green->hasErrors);
  assert(!built.diagnostics.empty());

  const auto root = cst::ScriptRef::root(built.green.get(), src);
  const auto stmtIt = root.statements().begin();
  assert(stmtIt != root.statements().end());
  const auto stmt = *stmtIt;
  const auto miss = stmt.firstChildOfKind(cst::SyntaxKind::Missing).as<cst::MissingNodeRef>();
  assert(miss.has_value());
  assert(miss->isMissing());
  assert(miss->widthBytes() == 0);
  assert(miss->fullText().empty());
}

static void testZeroCopyTypedViewsOnRealSql() {
  const std::string sql =
      "WITH active_users AS (SELECT id, name FROM users WHERE active = 1) "
      "SELECT u.id, o.total FROM active_users u JOIN orders o ON u.id = o.user_id "
      "WHERE o.total > 100 ORDER BY o.total DESC LIMIT 10;";
  const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
  assert(parsed.compilation && parsed.compilation->syntaxValid);
  assert(parsed.cst.green != nullptr);
  assert(parsed.cst.green->toText() == sql);

  const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
  std::size_t stmtCount = 0;
  for (const auto stmt : script.statements()) {
    ++stmtCount;
    assert(isSliceInsideSource(stmt.fullText(), sql));
    if (const auto wc = stmt.withClause()) {
      assert(isSliceInsideSource(wc->fullText(), sql));
      std::size_t cteCount = 0;
      for (const auto cte : wc->ctes()) {
        ++cteCount;
        assert(isSliceInsideSource(cte.fullText(), sql));
        assert(isSliceInsideSource(cte.nameToken().text(), sql));
      }
      assert(cteCount >= 1);
    }
    if (const auto sel = stmt.selectClause()) {
      assert(sel->selectToken().text() == "SELECT");
      assert(isSliceInsideSource(sel->fullText(), sql));
    }
    if (const auto from = stmt.fromClause()) {
      assert(from->fromToken().text() == "FROM");
      assert(isSliceInsideSource(from->fullText(), sql));
    }
    if (const auto wh = stmt.whereClause()) {
      assert(wh->whereToken().text() == "WHERE");
      assert(isSliceInsideSource(wh->fullText(), sql));
    }
    if (const auto ob = stmt.orderByClause()) {
      assert(ob->orderToken().text() == "ORDER");
      assert(isSliceInsideSource(ob->fullText(), sql));
    }
    if (const auto lim = stmt.limitClause()) {
      assert(isSliceInsideSource(lim->fullText(), sql));
    }
  }
  assert(stmtCount == 1);

  // DDL zero-copy CreateTableRef check
  const std::string ddl = "CREATE TABLE items (id INT, title VARCHAR(64));";
  const auto ddlParsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, ddl);
  assert(ddlParsed.cst.green && ddlParsed.cst.green->toText() == ddl);
  const auto ddlScript = cst::ScriptRef::root(ddlParsed.cst.green.get(), ddl);
  for (const auto stmt : ddlScript.statements()) {
    assert(isSliceInsideSource(stmt.fullText(), ddl));
    if (const auto ct = stmt.createTableClause()) {
      assert(isSliceInsideSource(ct->fullText(), ddl));
    }
  }
}

static void testSinglePassQueryGraphIntegration() {
  opt::SqlQueryGraph graph;
  const std::string uri = "file:///single_pass_v15.sql";
  const std::string sql = "SELECT a, b FROM items WHERE a > 10 ORDER BY b;";
  opt::LintOptions lintOpts;
  lintOpts.enabled = true;

  const auto res = graph.analyzeScriptContext(
      uri, sql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts,
      /*procedural=*/false, /*runScriptContext=*/false, /*computeQuickFixes=*/false);
  assert(res.compilation && res.compilation->syntaxValid);

  const auto green = graph.cachedCst(uri, sql, sc::Dialect::PostgreSQL, {});
  assert(green != nullptr);
  assert(green->toText() == sql);

  const auto st = graph.stats();
  assert(st.singlePassCstParses >= 1);

  const auto script = cst::ScriptRef::root(green.get(), sql);
  assert(script.statements().begin() != script.statements().end());
  const auto stmt = *script.statements().begin();
  assert(isSliceInsideSource(stmt.fullText(), sql));
  if (const auto sel = stmt.selectClause()) {
    assert(isSliceInsideSource(sel->text(), sql));
  }
}

static void collectSyntaxKinds(cst::SyntaxRef ref,
                               std::size_t &missingCount,
                               bool &hasSelect,
                               bool &hasFrom,
                               bool &hasWhere,
                               bool &hasOrderBy) {
  const auto k = ref.kind();
  if (k == cst::SyntaxKind::Missing) ++missingCount;
  if (k == cst::SyntaxKind::SelectClause) hasSelect = true;
  if (k == cst::SyntaxKind::FromClause) hasFrom = true;
  if (k == cst::SyntaxKind::WhereClause) hasWhere = true;
  if (k == cst::SyntaxKind::OrderByClause) hasOrderBy = true;
  for (const auto child : ref.children()) {
    if (child.isNode()) {
      collectSyntaxKinds(child, missingCount, hasSelect, hasFrom, hasWhere, hasOrderBy);
    }
  }
}

static void testMainParserEmitsLiveMissingNodes() {
  const std::string sql = "SELECT a, FROM users WHERE id = ORDER BY id";
  const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
  assert(parsed.cst.green != nullptr);
  assert(parsed.cst.green->toText() == sql);

  std::size_t missingCount = 0;
  bool hasSelect = false;
  bool hasFrom = false;
  bool hasWhere = false;
  bool hasOrderBy = false;
  const auto root = cst::SyntaxRef::root(parsed.cst.green.get(), sql);
  collectSyntaxKinds(root, missingCount, hasSelect, hasFrom, hasWhere, hasOrderBy);
  assert(missingCount >= 1);
  assert(hasSelect);
  assert(hasFrom);
  assert(hasWhere);
  assert(hasOrderBy);
}

static void testParserCheckpointAndSpeculativeRollback() {
  // 1. Direct recorder checkpoint/rollback drops speculative spans & missing sites.
  cst::ParserCstEventRecorder rec;
  const std::size_t keepHandle = rec.openSpan(cst::SyntaxKind::Statement, 0);
  rec.finishSpan(keepHandle, 10);
  const auto cp = rec.checkpoint();
  const std::size_t dropHandle = rec.openSpan(cst::SyntaxKind::ErrorNode, 10);
  rec.finishSpan(dropHandle, 20);
  rec.recordMissing("SPECULATIVE", {12, 12});
  assert(rec.spans().size() == 2);
  assert(rec.missingSites().size() == 1);
  rec.rollback(cp);
  assert(rec.spans().size() == 1);
  assert(rec.missingSites().empty());
  assert(rec.recordedCount() == 1);

  // 2. Real speculative backtracking parses stay 100% byte-lossless.
  const struct {
    sc::Dialect dialect;
    sc::SqlExtension ext;
    const char *sql;
  } cases[] = {
      {sc::Dialect::Oracle, sc::SqlExtension::None, "SELECT DAY FROM t"},
      {sc::Dialect::MySQL, sc::SqlExtension::ClickHouse, "SELECT INTERVAL 1 + 2"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None, "CREATE FUNCTION f(INT, x INT) RETURNS INT LANGUAGE SQL AS $$ SELECT 1 $$"},
  };
  for (const auto &c : cases) {
    sc::LanguageOptions opts;
    opts.extension = c.ext;
    const auto parsed = cst::parseSqlCstWithMainParser(c.dialect, c.sql, opts);
    assert(parsed.cst.green != nullptr);
    assert(parsed.cst.green->toText() == c.sql);
  }
}

static void testZeroCopyDmlDdlAndSetOpViews() {
  // INSERT ... VALUES ... RETURNING
  {
    const std::string sql = "INSERT INTO items (id, title) VALUES (1, 'a'), (2, 'b') RETURNING id;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    assert(isSliceInsideSource(stmt.fullText(), sql));
    const auto ins = stmt.insertClause();
    assert(ins.has_value());
    assert(ins->insertToken().text() == "INSERT");
    assert(ins->intoToken().text() == "INTO");
    assert(isSliceInsideSource(ins->fullText(), sql));
    assert(ins->valuesClause().has_value());
    assert(isSliceInsideSource(ins->valuesClause()->fullText(), sql));
    assert(ins->returningClause().has_value());
    assert(isSliceInsideSource(ins->returningClause()->fullText(), sql));
  }

  // UPDATE ... SET ... WHERE ...
  {
    const std::string sql = "UPDATE items SET title = 'x' WHERE id = 1;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto upd = stmt.updateClause();
    assert(upd.has_value());
    assert(upd->updateToken().text() == "UPDATE");
    assert(upd->setClause().has_value());
    assert(isSliceInsideSource(upd->setClause()->fullText(), sql));
    assert(upd->whereClause().has_value());
    assert(isSliceInsideSource(upd->whereClause()->fullText(), sql));
  }

  // DELETE ... WHERE ...
  {
    const std::string sql = "DELETE FROM items WHERE id = 1;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto del = stmt.deleteClause();
    assert(del.has_value());
    assert(del->deleteToken().text() == "DELETE");
    assert(del->fromToken().text() == "FROM");
    assert(del->whereClause().has_value());
    assert(isSliceInsideSource(del->whereClause()->fullText(), sql));
  }

  // CREATE TABLE "QuotedTbl" (...), ALTER TABLE, DROP TABLE
  {
    const std::string sql = "CREATE TABLE \"QuotedTbl\" (id INT, name TEXT);";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto ct = stmt.createTableClause();
    assert(ct.has_value());
    assert(isSliceInsideSource(ct->fullText(), sql));
    const auto qn = stmt.firstChildOfKindRecursive(cst::SyntaxKind::QualifiedName);
    if (qn) {
      assert(isSliceInsideSource(qn.unquotedText(), sql));
      assert(qn.unquotedText() == "QuotedTbl");
    }
  }
  {
    const std::string sql = "ALTER TABLE items ADD COLUMN note TEXT;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    assert(stmt.alterClause().has_value());
    assert(stmt.alterClause()->alterToken().text() == "ALTER");
    assert(isSliceInsideSource(stmt.alterClause()->fullText(), sql));
  }
  {
    const std::string sql = "DROP TABLE items;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    assert(stmt.dropClause().has_value());
    assert(stmt.dropClause()->dropToken().text() == "DROP");
    assert(isSliceInsideSource(stmt.dropClause()->fullText(), sql));
  }

  // UNION ALL & OVER(...)
  {
    const std::string sql =
        "SELECT id FROM a UNION ALL SELECT id FROM b;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto so = stmt.setOperationClause();
    assert(so.has_value());
    assert(isSliceInsideSource(so->fullText(), sql));
  }
  {
    const std::string sql = "SELECT COUNT(*) OVER (PARTITION BY a ORDER BY b) FROM items;";
    const auto parsed = cst::parseSqlCstWithMainParser(sc::Dialect::PostgreSQL, sql);
    assert(parsed.cst.green && parsed.cst.green->toText() == sql);
    const auto script = cst::ScriptRef::root(parsed.cst.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto ov = stmt.firstChildOfKindRecursive(cst::SyntaxKind::OverClause).as<cst::OverClauseRef>();
    assert(ov.has_value());
    assert(ov->overToken().text() == "OVER");
    assert(isSliceInsideSource(ov->fullText(), sql));
  }
}

void testDirectFineGrainedCstParser() {
  // 1. Byte-lossless invariant across rich SQL, DML, DDL, transaction & broken SQL.
  const char *corpus[] = {
      "SELECT u.id AS uid, a + b * c, CASE WHEN x > 1 THEN 'hi' ELSE 'lo' END, "
      "ROW_NUMBER() OVER (PARTITION BY dept ORDER BY salary DESC) "
      "FROM users u LEFT JOIN orders o ON u.id = o.user_id "
      "WHERE u.id IN (1, 2, 3) AND u.dept IS NOT NULL "
      "GROUP BY u.id HAVING COUNT(*) > 1 ORDER BY u.id DESC LIMIT 10 OFFSET 5;",
      "WITH active_u(uid) AS (SELECT id FROM users WHERE active = TRUE) SELECT uid FROM active_u UNION ALL SELECT id FROM orders;",
      "INSERT INTO users (id, name) VALUES (1, 'a'), (2, 'b') RETURNING id;",
      "UPDATE users SET name = 'c' WHERE id = 1 RETURNING id;",
      "DELETE FROM users WHERE id = 1 RETURNING id;",
      "CREATE TABLE items (id BIGINT NOT NULL PRIMARY KEY, title VARCHAR(64));",
      "CREATE OR REPLACE VIEW v_u AS SELECT id FROM users;",
      "CREATE UNIQUE INDEX idx_u_name ON users (name);",
      "ALTER TABLE users ADD COLUMN age INT, DROP COLUMN dept;",
      "DROP TABLE IF EXISTS users CASCADE;",
      "TRUNCATE TABLE users;",
      "BEGIN; COMMIT;",
      "SELECT u.id FROM users WHERE ",
  };
  for (const char *sql : corpus) {
    const auto res = cst::parseSqlCst(sc::Dialect::PostgreSQL, sql, {}, nullptr,
                                      /*preferMainParserEvents=*/false);
    assert(res.green != nullptr);
    assert(res.green->toText() == sql);
  }

  // 2. Pratt precedence: `a + b * c` nests `b * c` as rhs of `+`.
  {
    const std::string sql = "SELECT a + b * c FROM t;";
    const auto res = cst::parseSqlCstDirect(sc::Dialect::PostgreSQL, sql);
    assert(res.green && res.green->toText() == sql);
    const auto script = cst::ScriptRef::root(res.green.get(), sql);
    const auto stmt = *script.statements().begin();
    const auto bin = stmt.firstChildOfKindRecursive(cst::SyntaxKind::BinaryExpression)
                         .as<cst::BinaryExprRef>();
    assert(bin.has_value());
    assert(bin->operatorToken().text() == "+");
    const auto rhsBin = bin->rhs().as<cst::BinaryExprRef>();
    assert(rhsBin.has_value());
    assert(rhsBin->operatorToken().text() == "*");
  }

  // 3. FunctionCall + OverClause + CaseExpression + SubqueryExpression + AlterAction + Missing.
  {
    const std::string sql =
        "SELECT COUNT(*) OVER (PARTITION BY d ORDER BY s), "
        "CASE WHEN x > 0 THEN 1 ELSE 0 END, "
        "(SELECT MAX(id) FROM t2) FROM t1 WHERE ";
    const auto res = cst::parseSqlCstDirect(sc::Dialect::PostgreSQL, sql);
    assert(res.green && res.green->toText() == sql);
    const auto stmt = *cst::ScriptRef::root(res.green.get(), sql).statements().begin();
    const auto fn = stmt.firstChildOfKindRecursive(cst::SyntaxKind::FunctionCall)
                        .as<cst::FunctionCallRef>();
    assert(fn.has_value() && fn->overClause());
    assert(stmt.firstChildOfKindRecursive(cst::SyntaxKind::CaseExpression).as<cst::CaseExprRef>().has_value());
    assert(stmt.firstChildOfKindRecursive(cst::SyntaxKind::SubqueryExpression).as<cst::SubqueryExprRef>().has_value());
    assert(static_cast<bool>(stmt.firstChildOfKindRecursive(cst::SyntaxKind::Missing)));
  }
  {
    const std::string sql = "ALTER TABLE users ADD COLUMN age INT, DROP COLUMN dept;";
    const auto res = cst::parseSqlCstDirect(sc::Dialect::PostgreSQL, sql);
    assert(res.green && res.green->toText() == sql);
    const auto stmt = *cst::ScriptRef::root(res.green.get(), sql).statements().begin();
    const auto alt = stmt.alterClause();
    assert(alt.has_value());
    std::size_t nActions = 0;
    for (const auto a : alt->actions()) { (void)a; ++nActions; }
    assert(nActions == 2);
  }
}

void testIncrementalDirectCstSession() {
  // 1. Multi-statement incremental edit with preferMainParserEvents=false (zero ASTContext).
  {
    const std::string script =
        "SELECT id, name FROM users WHERE id = 1;\n"
        "SELECT id, total FROM orders WHERE total > 10;\n"
        "SELECT dept, COUNT(*) FROM users GROUP BY dept;\n";
    cst::IncrementalCstSession session(sc::Dialect::PostgreSQL, script, {},
                                       /*preferMainParserEvents=*/false);
    assert(!session.preferMainParserEvents());
    assert(session.greenRoot() && session.greenRoot()->toText() == script);

    const auto pos = script.find("total > 10");
    assert(pos != std::string::npos);
    const auto st = session.applyEdit({{pos, pos + 10}, "total > 999"});
    assert(st.reusedSubtrees >= 1);
    assert(session.greenRoot() && session.greenRoot()->toText() == session.text());

    // Confirm fine-grained nodes are preserved on reparsed statement.
    const auto rootRef = cst::ScriptRef::root(session.greenRoot().get(), session.text());
    bool sawBinary = false;
    bool sawSelectItems = false;
    for (const auto stmt : rootRef.statements()) {
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::BinaryExpression)) sawBinary = true;
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::SelectItemList)) sawSelectItems = true;
    }
    assert(sawBinary && sawSelectItems);
  }

  // 2. Single-statement 2-clause splice with preferMainParserEvents=false.
  {
    const std::string sql = "SELECT a, b FROM users;";
    cst::IncrementalCstSession session(sc::Dialect::PostgreSQL, sql, {},
                                       /*preferMainParserEvents=*/false);
    const auto pos = sql.find("b FROM");
    assert(pos != std::string::npos);
    const auto st = session.applyEdit({{pos + 1, pos + 1}, ", c"});
    assert(st.reusedInnerBlocks >= 1);
    assert(session.text() == "SELECT a, b, c FROM users;");
    assert(session.greenRoot() && session.greenRoot()->toText() == session.text());

    const auto comp = sc::compileCstDirectFromGreen(
        sc::Dialect::PostgreSQL, session.text(), *session.greenRoot(), {});
    assert(comp && comp->ok() && comp->ast.queryCount() == 0);
  }
}

void testDefaultDirectCstAndFormatterParity() {
  // 1. Default IncrementalCstSession runs zero-ASTContext direct CST.
  {
    const std::string sql = "SELECT a + 1 FROM t WHERE b = 2;";
    cst::IncrementalCstSession session(sc::Dialect::PostgreSQL, sql);
    assert(!session.preferMainParserEvents());
    assert(session.greenRoot() && session.greenRoot()->toText() == sql);
  }

  // 2. Default parseSqlCst produces fine-grained nodes without passing false.
  {
    const std::string sql = "SELECT a + 1 FROM t WHERE b = 2;";
    const auto parsed = cst::parseSqlCst(sc::Dialect::PostgreSQL, sql);
    assert(parsed.green && !parsed.green->hasErrors && parsed.green->toText() == sql);
    const auto rootRef = cst::ScriptRef::root(parsed.green.get(), sql);
    bool sawBinary = false, sawSelectItem = false, sawFrom = false, sawWhere = false;
    for (const auto stmt : rootRef.statements()) {
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::BinaryExpression)) sawBinary = true;
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::SelectItem)) sawSelectItem = true;
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::FromClause)) sawFrom = true;
      if (stmt.firstChildOfKindRecursive(cst::SyntaxKind::WhereClause)) sawWhere = true;
    }
    assert(sawBinary && sawSelectItem && sawFrom && sawWhere);
  }

  // 3. IncrementalBlockCstEngine matches default parseSqlCst structurally.
  {
    const std::string multi = "SELECT 1 FROM t1;\nSELECT id FROM t2 WHERE x = 3;\n";
    cst::IncrementalBlockCstEngine eng(sc::Dialect::PostgreSQL, multi);
    const auto full = cst::parseSqlCst(sc::Dialect::PostgreSQL, multi);
    assert(cst::greenNodesEqual(*eng.greenRoot(), *full.green));

    const std::string pkg =
        "CREATE OR REPLACE PACKAGE BODY p IS\n"
        "  FUNCTION f RETURN NUMBER IS BEGIN RETURN 1; END;\n"
        "END p;\n";
    cst::IncrementalBlockCstEngine pkgEng(sc::Dialect::Oracle, pkg);
    const auto pkgFull = cst::parseSqlCst(sc::Dialect::Oracle, pkg);
    assert(cst::greenNodesEqual(*pkgEng.greenRoot(), *pkgFull.green));
  }

  // 4. Direct-CST formatter & range formatter preserve trivia and recover on errors.
  {
    const std::string sql = "select id,name from users where active=1;\nselect a, FROM orders;";
    const auto fmt = cst::formatSqlCstPreservingTrivia(sc::Dialect::PostgreSQL, sql);
    assert(fmt.ok && fmt.formattedStatements >= 1 && fmt.verbatimErrorStatements >= 1);
    assert(fmt.sql.find("FROM users") != std::string::npos);
    assert(fmt.sql.find("select a, FROM orders;") != std::string::npos);

    const std::string rangeSql = "select 1;\nselect id,name from users where id=5;\nselect 2;";
    const std::size_t off = rangeSql.find("users");
    const auto rfmt = cst::formatStatementRangePreservingTrivia(
        sc::Dialect::PostgreSQL, rangeSql, {off, off + 5});
    assert(rfmt.ok && rfmt.newText.find("FROM users") != std::string::npos);
  }
}

int main() {
  testEventStreamLeftRecursionAndAbandon();
  testMissingTokenZeroWidthLossless();
  testZeroCopyTypedViewsOnRealSql();
  testZeroCopyDmlDdlAndSetOpViews();
  testSinglePassQueryGraphIntegration();
  testMainParserEmitsLiveMissingNodes();
  testParserCheckpointAndSpeculativeRollback();
  testDirectFineGrainedCstParser();
  testIncrementalDirectCstSession();
  testDefaultDirectCstAndFormatterParity();
  std::cout << "quesail-sql-cst-event-zero-copy-ast passed\n";
  return 0;
}
