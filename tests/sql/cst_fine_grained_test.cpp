// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/pure_cst_views.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "../../src/sql/compiler/routine/routine_internal.hpp"
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#define FG_REQUIRE(cond)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::cerr << "FG_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n";\
      std::exit(1);                                                                                \
    }                                                                                              \
  } while (0)

namespace {

using namespace quesail::sql;
using namespace quesail::sql::cst;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SqlOutlineNode;
using compiler::routine_detail::RoutineParser;

std::shared_ptr<const RedNode> findFirstKind(const RedNode &node, SyntaxKind target) {
  for (const auto &c : node.children()) {
    if (!c) continue;
    if (c->kind() == target) return c;
    if (auto found = findFirstKind(*c, target)) return found;
  }
  return nullptr;
}

std::size_t countKind(const RedNode &node, SyntaxKind target) {
  std::size_t n = (node.kind() == target) ? 1 : 0;
  for (const auto &c : node.children()) {
    if (c) n += countKind(*c, target);
  }
  return n;
}

const SqlOutlineNode *findOutlineNode(const std::vector<SqlOutlineNode> &nodes,
                                      std::string_view prefix) {
  for (const auto &n : nodes) {
    if (n.label.compare(0, prefix.size(), prefix) == 0) return &n;
    if (auto *child = findOutlineNode(n.children, prefix)) return child;
  }
  return nullptr;
}

void verifySpansValid(const ParserCstEventRecorder &rec, std::size_t sourceLen) {
  for (const auto &sp : rec.spans()) {
    if (sp.completed) {
      FG_REQUIRE(sp.range.begin < sp.range.end);
      FG_REQUIRE(sp.range.end <= sourceLen);
    } else {
      FG_REQUIRE(sp.range.end == sp.range.begin);
    }
  }
}

void testSyntaxKindNames() {
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::CreateTableClause)) == "CreateTableClause");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::PartitionClause)) == "PartitionClause");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::StorageClause)) == "StorageClause");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::IndexDef)) == "IndexDef");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::AlterAction)) == "AlterAction");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::ViewClause)) == "ViewClause");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::TriggerClause)) == "TriggerClause");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::PackageSpec)) == "PackageSpec");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::RoutineHeader)) == "RoutineHeader");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::ParameterList)) == "ParameterList");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::DeclareSection)) == "DeclareSection");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::IfStatement)) == "IfStatement");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::LoopStatement)) == "LoopStatement");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::ExceptionBlock)) == "ExceptionBlock");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::CursorDecl)) == "CursorDecl");
  FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::PackageBody)) == "PackageBody");
}

void testFineGrainedDml() {
  const std::string pgInsert =
      "INSERT INTO users (id, name) VALUES (1, 'alice'), (2, 'bob') RETURNING id, name;";
  const auto insOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgInsert);
  FG_REQUIRE(insOut.cst.green && insOut.cst.green->toText() == pgInsert);
  const auto insRed = insOut.cst.redRoot();
  const auto insNode = findFirstKind(*insRed, SyntaxKind::InsertClause);
  FG_REQUIRE(insNode != nullptr);
  auto insView = SyntaxNodeView::cast<InsertClauseView>(insNode);
  FG_REQUIRE(insView.has_value());
  FG_REQUIRE(insView->insertToken() != nullptr);
  FG_REQUIRE(insView->columnList().has_value());
  FG_REQUIRE(insView->columnList()->columnTokens().size() == 2);
  FG_REQUIRE(insView->valuesClause().has_value());
  FG_REQUIRE(insView->valuesClause()->valuesToken() != nullptr);
  FG_REQUIRE(findFirstKind(*insRed, SyntaxKind::ReturningClause) != nullptr);
  auto retView = SyntaxNodeView::cast<ReturningClauseView>(
      findFirstKind(*insRed, SyntaxKind::ReturningClause));
  FG_REQUIRE(retView.has_value() && retView->returningToken() != nullptr);

  const std::string pgUpdate = "UPDATE users SET name = 'carol', active = true WHERE id = 1 RETURNING id;";
  const auto updOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgUpdate);
  FG_REQUIRE(updOut.cst.green && updOut.cst.green->toText() == pgUpdate);
  const auto updRed = updOut.cst.redRoot();
  auto updView = SyntaxNodeView::cast<UpdateClauseView>(findFirstKind(*updRed, SyntaxKind::UpdateClause));
  FG_REQUIRE(updView.has_value() && updView->updateToken() != nullptr);
  FG_REQUIRE(findFirstKind(*updRed, SyntaxKind::SetClause) != nullptr);
  FG_REQUIRE(countKind(*updRed, SyntaxKind::Assignment) >= 2);
  FG_REQUIRE(findFirstKind(*updRed, SyntaxKind::ReturningClause) != nullptr);

  const std::string pgDelete = "DELETE FROM users WHERE id = 1 RETURNING id;";
  const auto delOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgDelete);
  FG_REQUIRE(delOut.cst.green && delOut.cst.green->toText() == pgDelete);
  const auto delRed = delOut.cst.redRoot();
  auto delView = SyntaxNodeView::cast<DeleteClauseView>(findFirstKind(*delRed, SyntaxKind::DeleteClause));
  FG_REQUIRE(delView.has_value() && delView->deleteToken() != nullptr);
  FG_REQUIRE(delView->fromToken() != nullptr);
  FG_REQUIRE(findFirstKind(*delRed, SyntaxKind::ReturningClause) != nullptr);

  const std::string myInsertSet = "INSERT INTO users SET id = 1, name = 'dan';";
  const auto myOut = parseSqlCstWithMainParser(Dialect::MySQL, myInsertSet);
  FG_REQUIRE(myOut.cst.green && myOut.cst.green->toText() == myInsertSet);
  FG_REQUIRE(findFirstKind(*myOut.cst.redRoot(), SyntaxKind::InsertClause) != nullptr);
  FG_REQUIRE(findFirstKind(*myOut.cst.redRoot(), SyntaxKind::SetClause) != nullptr);
}

void testFineGrainedDdl() {
  const std::string pgCreateTable =
      "CREATE TABLE events (id INT NOT NULL, created_at DATE, CONSTRAINT pk_events PRIMARY KEY (id)) "
      "PARTITION BY RANGE (created_at);";
  const auto ctOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgCreateTable);
  FG_REQUIRE(ctOut.cst.green && ctOut.cst.green->toText() == pgCreateTable);
  const auto ctRed = ctOut.cst.redRoot();
  auto ctView = SyntaxNodeView::cast<CreateTableClauseView>(
      findFirstKind(*ctRed, SyntaxKind::CreateTableClause));
  FG_REQUIRE(ctView.has_value());
  FG_REQUIRE(ctView->tableKeyword() != nullptr);
  FG_REQUIRE(ctView->tableNameNode() != nullptr);
  FG_REQUIRE(findFirstKind(*ctRed, SyntaxKind::ColumnDefList) != nullptr);
  FG_REQUIRE(findFirstKind(*ctRed, SyntaxKind::PartitionClause) != nullptr);
  auto partView = SyntaxNodeView::cast<PartitionClauseView>(
      findFirstKind(*ctRed, SyntaxKind::PartitionClause));
  FG_REQUIRE(partView.has_value() && partView->partitionToken() != nullptr &&
             partView->byToken() != nullptr);

  const std::string myCreateTable =
      "CREATE TABLE logs (id INT PRIMARY KEY, body TEXT) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;";
  const auto myCtOut = parseSqlCstWithMainParser(Dialect::MySQL, myCreateTable);
  FG_REQUIRE(myCtOut.cst.green && myCtOut.cst.green->toText() == myCreateTable);
  FG_REQUIRE(findFirstKind(*myCtOut.cst.redRoot(), SyntaxKind::CreateTableClause) != nullptr);
  auto stView = SyntaxNodeView::cast<StorageClauseView>(
      findFirstKind(*myCtOut.cst.redRoot(), SyntaxKind::StorageClause));
  FG_REQUIRE(stView.has_value() && stView->leadToken() != nullptr);

  const std::string pgIndex = "CREATE INDEX idx_events_id ON events (id) WITH (fillfactor = 90);";
  const auto idxOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgIndex);
  FG_REQUIRE(idxOut.cst.green && idxOut.cst.green->toText() == pgIndex);
  auto idxView = SyntaxNodeView::cast<IndexDefView>(findFirstKind(*idxOut.cst.redRoot(), SyntaxKind::IndexDef));
  FG_REQUIRE(idxView.has_value());
  FG_REQUIRE(idxView->indexKeyword() != nullptr);
  FG_REQUIRE(idxView->nameToken() != nullptr);
  FG_REQUIRE(idxView->onToken() != nullptr);
  FG_REQUIRE(findFirstKind(*idxOut.cst.redRoot(), SyntaxKind::StorageClause) != nullptr);

  const std::string pgAlter = "ALTER TABLE events ADD COLUMN tag TEXT, DROP COLUMN old_tag;";
  const auto altOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgAlter);
  FG_REQUIRE(altOut.cst.green && altOut.cst.green->toText() == pgAlter);
  FG_REQUIRE(countKind(*altOut.cst.redRoot(), SyntaxKind::AlterAction) == 2);
  auto actView = SyntaxNodeView::cast<AlterActionView>(
      findFirstKind(*altOut.cst.redRoot(), SyntaxKind::AlterAction));
  FG_REQUIRE(actView.has_value() && actView->actionToken() != nullptr);

  const std::string pgView = "CREATE VIEW v_events AS SELECT id FROM events;";
  const auto vOut = parseSqlCstWithMainParser(Dialect::PostgreSQL, pgView);
  FG_REQUIRE(vOut.cst.green && vOut.cst.green->toText() == pgView);
  auto viewView = SyntaxNodeView::cast<ViewClauseView>(
      findFirstKind(*vOut.cst.redRoot(), SyntaxKind::ViewClause));
  FG_REQUIRE(viewView.has_value() && viewView->viewKeyword() != nullptr && viewView->asToken() != nullptr);

  const std::string myAltView = "ALTER VIEW v_events AS SELECT id FROM events;";
  const auto avOut = parseSqlCstWithMainParser(Dialect::MySQL, myAltView);
  FG_REQUIRE(avOut.cst.green && avOut.cst.green->toText() == myAltView);
  FG_REQUIRE(findFirstKind(*avOut.cst.redRoot(), SyntaxKind::ViewClause) != nullptr);

  const std::string sqliteTrig =
      "CREATE TRIGGER tr_events AFTER INSERT ON events BEGIN SELECT 1; END;";
  const auto trOut = parseSqlCstWithMainParser(Dialect::SQLite, sqliteTrig);
  FG_REQUIRE(trOut.cst.green && trOut.cst.green->toText() == sqliteTrig);
  auto trView = SyntaxNodeView::cast<TriggerClauseView>(
      findFirstKind(*trOut.cst.redRoot(), SyntaxKind::TriggerClause));
  FG_REQUIRE(trView.has_value() && trView->triggerKeyword() != nullptr);

  const std::string oraPkgSpec =
      "CREATE OR REPLACE PACKAGE billing AS PROCEDURE invoice(p_id IN NUMBER); END billing;";
  const auto pkgOut = parseSqlCstWithMainParser(Dialect::Oracle, oraPkgSpec);
  FG_REQUIRE(pkgOut.cst.green && pkgOut.cst.green->toText() == oraPkgSpec);
  auto pkgView = SyntaxNodeView::cast<PackageSpecView>(
      findFirstKind(*pkgOut.cst.redRoot(), SyntaxKind::PackageSpec));
  FG_REQUIRE(pkgView.has_value() && pkgView->packageKeyword() != nullptr && pkgView->nameNode() != nullptr);
}

void testTruncatedDmlAndDdlRecovery() {
  struct Case {
    Dialect dialect;
    const char *sql;
  };
  const std::vector<Case> cases = {
      {Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1,"},
      {Dialect::PostgreSQL, "UPDATE users SET name ="},
      {Dialect::PostgreSQL, "DELETE FROM users WHERE"},
      {Dialect::PostgreSQL, "CREATE TABLE broken (id INT,"},
      {Dialect::PostgreSQL, "ALTER TABLE broken ADD COLUMN"},
      {Dialect::PostgreSQL, "CREATE VIEW v_broken AS SELECT FROM"},
      {Dialect::Oracle, "CREATE OR REPLACE PACKAGE broken_pkg AS PROCEDURE p("},
      {Dialect::SQLite, "CREATE TRIGGER tr_bad AFTER INSERT ON t BEGIN"},
  };
  for (const auto &tc : cases) {
    ParserCstEventRecorder rec;
    auto comp = compiler::parseSyntaxWithCstEvents(tc.dialect, tc.sql, {}, &rec);
    FG_REQUIRE(comp != nullptr);
    verifySpansValid(rec, std::string_view(tc.sql).size());
    auto cst = buildGreenCstFromParserEvents(tc.dialect, tc.sql, *comp, rec);
    FG_REQUIRE(cst.green != nullptr);
    FG_REQUIRE(cst.green->toText() == tc.sql);
    FG_REQUIRE(cst.green->hasErrors);
  }
}

void testRoutineParserCstEvents() {
  {
    const std::string oraProc =
        "CREATE OR REPLACE PROCEDURE demo_proc(p_id IN NUMBER, p_name IN VARCHAR2) IS\n"
        "  CURSOR c_items IS SELECT 1 FROM DUAL;\n"
        "  v_count NUMBER := 0;\n"
        "BEGIN\n"
        "  IF p_id > 0 THEN\n"
        "    LOOP\n"
        "      v_count := v_count + 1;\n"
        "      EXIT;\n"
        "    END LOOP;\n"
        "  END IF;\n"
        "EXCEPTION\n"
        "  WHEN OTHERS THEN\n"
        "    NULL;\n"
        "END demo_proc;";
    ParserCstEventRecorder rec;
    RoutineParser parser(Dialect::Oracle, oraProc, LanguageOptions{});
    parser.setCstEventRecorder(&rec);
    const auto compiled = parser.parse();
    FG_REQUIRE(compiled.diagnostics.empty());
    verifySpansValid(rec, oraProc.size());
    const auto cst = buildGreenCstFromParserEvents(Dialect::Oracle, oraProc, rec);
    FG_REQUIRE(cst.green && cst.green->toText() == oraProc);
    const auto red = cst.redRoot();
    auto hdr = SyntaxNodeView::cast<RoutineHeaderView>(findFirstKind(*red, SyntaxKind::RoutineHeader));
    FG_REQUIRE(hdr.has_value() && hdr->kindToken() != nullptr);
    auto params = SyntaxNodeView::cast<ParameterListView>(findFirstKind(*red, SyntaxKind::ParameterList));
    FG_REQUIRE(params.has_value() && params->openParen() != nullptr && params->closeParen() != nullptr);
    FG_REQUIRE(params->parameterRanges().size() == 2);
    auto decl = SyntaxNodeView::cast<DeclareSectionView>(findFirstKind(*red, SyntaxKind::DeclareSection));
    FG_REQUIRE(decl.has_value());
    auto cur = SyntaxNodeView::cast<CursorDeclView>(findFirstKind(*red, SyntaxKind::CursorDecl));
    FG_REQUIRE(cur.has_value() && cur->cursorKeyword() != nullptr);
    auto blk = SyntaxNodeView::cast<BeginEndBlockView>(findFirstKind(*red, SyntaxKind::BeginEndBlock));
    FG_REQUIRE(blk.has_value() && blk->beginToken() != nullptr && blk->endToken() != nullptr);
    auto ifView = SyntaxNodeView::cast<IfStatementView>(findFirstKind(*red, SyntaxKind::IfStatement));
    FG_REQUIRE(ifView.has_value() && ifView->ifToken() != nullptr && ifView->thenToken() != nullptr);
    auto loopView = SyntaxNodeView::cast<LoopStatementView>(findFirstKind(*red, SyntaxKind::LoopStatement));
    FG_REQUIRE(loopView.has_value() && loopView->leadToken() != nullptr && loopView->endToken() != nullptr);
    auto excView = SyntaxNodeView::cast<ExceptionBlockView>(findFirstKind(*red, SyntaxKind::ExceptionBlock));
    FG_REQUIRE(excView.has_value() && excView->exceptionToken() != nullptr && !excView->whenTokens().empty());
  }

  {
    const std::string oraBody =
        "CREATE OR REPLACE PACKAGE BODY orders_api AS\n"
        "  PROCEDURE submit_order(p_id IN NUMBER) IS\n"
        "  BEGIN\n"
        "    IF p_id > 0 THEN\n"
        "      NULL;\n"
        "    END IF;\n"
        "  EXCEPTION\n"
        "    WHEN OTHERS THEN\n"
        "      NULL;\n"
        "  END submit_order;\n"
        "  FUNCTION calc_total(p_id IN NUMBER) RETURN NUMBER IS\n"
        "  BEGIN\n"
        "    RETURN p_id;\n"
        "  END calc_total;\n"
        "BEGIN\n"
        "  NULL;\n"
        "END orders_api;";
    ParserCstEventRecorder rec;
    RoutineParser parser(Dialect::Oracle, oraBody, LanguageOptions{});
    parser.setCstEventRecorder(&rec);
    const auto compiled = parser.parse();
    FG_REQUIRE(compiled.diagnostics.empty());
    verifySpansValid(rec, oraBody.size());
    const auto cst = buildGreenCstFromParserEvents(Dialect::Oracle, oraBody, rec);
    FG_REQUIRE(cst.green && cst.green->toText() == oraBody);
    const auto red = cst.redRoot();
    auto pkgBody = SyntaxNodeView::cast<PackageBodyView>(findFirstKind(*red, SyntaxKind::PackageBody));
    FG_REQUIRE(pkgBody.has_value() && pkgBody->packageKeyword() != nullptr && pkgBody->bodyKeyword() != nullptr);
    FG_REQUIRE(countKind(*red, SyntaxKind::RoutineHeader) >= 2);
    FG_REQUIRE(countKind(*red, SyntaxKind::ParameterList) >= 2);
    FG_REQUIRE(countKind(*red, SyntaxKind::BeginEndBlock) >= 3);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::IfStatement) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::ExceptionBlock) != nullptr);
  }

  {
    const std::string myProc =
        "CREATE PROCEDURE my_loop(IN n INT) BEGIN "
        "DECLARE x INT DEFAULT 0; "
        "DECLARE c CURSOR FOR SELECT 1; "
        "LOOP SET x = x + 1; END LOOP; END";
    ParserCstEventRecorder rec;
    RoutineParser parser(Dialect::MySQL, myProc, LanguageOptions{});
    parser.setCstEventRecorder(&rec);
    const auto compiled = parser.parse();
    FG_REQUIRE(compiled.diagnostics.empty());
    verifySpansValid(rec, myProc.size());
    const auto cst = buildGreenCstFromParserEvents(Dialect::MySQL, myProc, rec);
    FG_REQUIRE(cst.green && cst.green->toText() == myProc);
    const auto red = cst.redRoot();
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::RoutineHeader) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::ParameterList) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::DeclareSection) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::CursorDecl) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::BeginEndBlock) != nullptr);
    FG_REQUIRE(findFirstKind(*red, SyntaxKind::LoopStatement) != nullptr);
  }

  const std::vector<std::string> truncatedRoutines = {
      "CREATE OR REPLACE PROCEDURE bad(p IN NUMBER) IS BEGIN IF p > 0 THEN",
      "CREATE OR REPLACE PACKAGE BODY bad_pkg AS PROCEDURE p(x IN NUMBER) IS BEGIN",
  };
  for (const auto &sql : truncatedRoutines) {
    ParserCstEventRecorder rec;
    RoutineParser parser(Dialect::Oracle, sql, LanguageOptions{});
    parser.setCstEventRecorder(&rec);
    const auto compiled = parser.parse();
    FG_REQUIRE(!compiled.diagnostics.empty());
    verifySpansValid(rec, sql.size());
    const auto cst = buildGreenCstFromParserEvents(Dialect::Oracle, sql, rec);
    FG_REQUIRE(cst.green && cst.green->toText() == sql);
  }
}

void testUnifiedPackageSpecAndBodyOutline() {
  const std::string script =
      "CREATE PACKAGE orders_api AS\n"
      "  PROCEDURE submit_order(p_id IN NUMBER);\n"
      "  FUNCTION calc_total(p_id IN NUMBER) RETURN NUMBER;\n"
      "END orders_api;\n/\n"
      "CREATE OR REPLACE PACKAGE BODY orders_api AS\n"
      "  PROCEDURE submit_order(p_id IN NUMBER) IS\n"
      "    v_ok NUMBER := 0;\n"
      "  BEGIN\n"
      "    IF p_id > 0 THEN v_ok := 1; END IF;\n"
      "  EXCEPTION\n"
      "    WHEN OTHERS THEN NULL;\n"
      "  END submit_order;\n"
      "  FUNCTION calc_total(p_id IN NUMBER) RETURN NUMBER IS\n"
      "  BEGIN\n"
      "    RETURN p_id;\n"
      "  END calc_total;\n"
      "BEGIN\n"
      "  NULL;\n"
      "END orders_api;\n/\n"
      "DROP PACKAGE BODY orders_api;";
  const auto outline = compiler::outlineSql(Dialect::Oracle, script);
  FG_REQUIRE(outline.roots.size() == 3);
  FG_REQUIRE(outline.roots[0].label == "CREATE PACKAGE orders_api");
  const auto *specProc = findOutlineNode(outline.roots[0].children, "PROCEDURE submit_order");
  const auto *specFunc = findOutlineNode(outline.roots[0].children, "FUNCTION calc_total");
  FG_REQUIRE(specProc != nullptr && findOutlineNode(specProc->children, "PARAM p_id") != nullptr);
  FG_REQUIRE(specFunc != nullptr && findOutlineNode(specFunc->children, "PARAM p_id") != nullptr);

  FG_REQUIRE(outline.roots[1].label == "CREATE PACKAGE BODY orders_api");
  FG_REQUIRE(findOutlineNode(outline.roots[1].children, "HEADER") != nullptr);
  const auto *bodyProc = findOutlineNode(outline.roots[1].children, "PROCEDURE submit_order");
  const auto *bodyFunc = findOutlineNode(outline.roots[1].children, "FUNCTION calc_total");
  FG_REQUIRE(bodyProc != nullptr && findOutlineNode(bodyProc->children, "PARAM p_id") != nullptr);
  FG_REQUIRE(bodyProc != nullptr && findOutlineNode(bodyProc->children, "WHEN OTHERS") != nullptr);
  FG_REQUIRE(bodyFunc != nullptr && findOutlineNode(bodyFunc->children, "PARAM p_id") != nullptr);

  FG_REQUIRE(outline.roots[2].label == "DROP PACKAGE BODY orders_api");
}

void collectKinds(const GreenNode &node, std::set<SyntaxKind> &seen) {
  seen.insert(node.kind);
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        collectKinds(*sub, seen);
      }
    }
  }
}

void testMainParserFineGrainedSpans() {
  const std::string sql =
      "SELECT u.id, u.score + 1 AS next_score, COALESCE(u.name, 'anon') AS label, "
      "CASE WHEN u.active = 1 THEN 10 ELSE 0 END AS flag, "
      "(SELECT COUNT(*) FROM orders o WHERE o.user_id = u.id) AS ord_cnt "
      "FROM users u WHERE u.id > 0";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                             Dialect::SQLServer, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, sql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::SelectItemList) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::SelectItem) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::BinaryExpression) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::FunctionCall) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ArgumentList) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::QualifiedName) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::CaseExpression) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::SubqueryExpression) > 0);
  }
  const std::string richSql =
      "WITH active_users AS (SELECT u.id, u.name FROM users u WHERE u.active = 1) "
      "SELECT au.id, CAST(au.id AS INT) AS id_int, "
      "ROW_NUMBER() OVER (ORDER BY au.id) AS rn, -1 AS neg "
      "FROM active_users au JOIN orders o ON o.user_id = au.id "
      "GROUP BY au.id, au.name HAVING COUNT(*) > 0 "
      "ORDER BY au.id";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                             Dialect::SQLServer, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, richSql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == richSql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::WithClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::CteDefinition) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::JoinClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::GroupByClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::HavingClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::OrderByClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::OverClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::UnaryExpression) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::FunctionCall) > 0);
  }
  const std::string setOpSql = "SELECT id FROM users UNION ALL SELECT user_id FROM orders";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                             Dialect::SQLServer, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, setOpSql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == setOpSql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::SetOperationClause) > 0);
  }
  const std::string winSql =
      "SELECT SUM(amount) OVER w FROM orders WINDOW w AS (PARTITION BY user_id ORDER BY id)";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, winSql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == winSql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::WindowClause) > 0);
  }
  const std::string dmlSql =
      "INSERT INTO users (id, name) VALUES (1, 'a'); "
      "UPDATE users SET name = 'b' WHERE id = 1; "
      "DELETE FROM users WHERE id = 1";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, dmlSql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == dmlSql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::InsertClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::InsertColumnList) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ValuesClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::UpdateClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::SetClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::Assignment) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::DeleteClause) > 0);
  }
  const std::string ddlSql =
      "CREATE TABLE t (id INT, CONSTRAINT pk_t PRIMARY KEY (id)); "
      "CREATE VIEW v AS SELECT 1 AS x; "
      "CREATE INDEX idx_t ON t (id); "
      "ALTER TABLE t ADD COLUMN name VARCHAR(32); "
      "DROP TABLE t";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, ddlSql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == ddlSql);
    std::set<SyntaxKind> seen;
    collectKinds(*out.cst.green, seen);
    FG_REQUIRE(seen.count(SyntaxKind::CreateTableClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ColumnDefList) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ColumnDef) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ConstraintDef) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::ViewClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::IndexDef) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::AlterClause) > 0);
    FG_REQUIRE(seen.count(SyntaxKind::DropClause) > 0);
  }
}

void testZeroCopyTypedViewsOnMainParserCst() {
  const std::string sql =
      "SELECT u.id AS uid, u.name, CASE WHEN u.active = 1 THEN 'y' ELSE 'n' END AS flag "
      "FROM users u";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, sql);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == sql);
    const auto red = out.cst.redRoot();
    const auto script = ScriptRef::root(out.cst.green.get(), sql);
    bool sawStmt = false;
    bool sawQualified = false;
    bool sawCase = false;
    bool sawSelectAlias = false;
    for (const auto stmt : script.statements()) {
      sawStmt = true;
      auto walk = [&](auto &self, SyntaxRef node) -> void {
        if (!node || !node.isNode()) return;
        if (auto qn = node.as<QualifiedNameRef>()) {
          if (qn->partCount() >= 2 && qn->firstPart() && qn->lastPart()) sawQualified = true;
        }
        if (auto ce = node.as<CaseExprRef>()) {
          if (ce->caseToken() && ce->elseToken() && ce->endToken()) sawCase = true;
        }
        if (auto si = node.as<SelectItemRef>()) {
          if (si->aliasToken() && si->aliasToken().text() == "uid") sawSelectAlias = true;
        }
        for (const auto ch : node.children()) {
          if (ch.isNode()) self(self, ch);
        }
      };
      walk(walk, stmt);
    }
    FG_REQUIRE(sawStmt && sawQualified && sawCase && sawSelectAlias);
    (void)red;
  }

  const std::string ddl =
      "CREATE TABLE t (id INT, CONSTRAINT pk_t PRIMARY KEY (id)); "
      "CREATE VIEW v AS SELECT 1 AS x; "
      "CREATE INDEX idx_t ON t (id); "
      "ALTER TABLE t ADD COLUMN name VARCHAR(32)";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto out = parseSqlCstWithMainParser(dialect, ddl);
    FG_REQUIRE(out.cst.green && out.cst.green->toText() == ddl);
    const auto script = ScriptRef::root(out.cst.green.get(), ddl);
    bool sawCreateTbl = false;
    bool sawConstraint = false;
    bool sawView = false;
    bool sawIndex = false;
    bool sawAlterAction = false;
    for (const auto stmt : script.statements()) {
      if (auto ct = stmt.createTableClause()) {
        if (auto cols = ct->columnDefList()) {
          std::size_t colCount = 0;
          for (const auto c : cols->columns()) {
            if (c.nameToken()) ++colCount;
          }
          for (const auto con : cols->constraints()) {
            if (con.nameToken() && con.nameToken().text() == "pk_t" &&
                con.kindToken() && con.kindToken().text() == "PRIMARY") {
              sawConstraint = true;
            }
          }
          if (colCount >= 1) sawCreateTbl = true;
        }
      }
      if (auto cc = stmt.createClause()) {
        if (auto v = cc->viewClause(); v && v->viewToken() && v->asToken()) sawView = true;
        if (auto idx = cc->indexDef(); idx && idx->indexToken() && idx->onToken()) sawIndex = true;
      }
      if (auto ac = stmt.alterClause()) {
        for (const auto act : ac->actions()) {
          if (act.actionToken()) sawAlterAction = true;
        }
      }
    }
    FG_REQUIRE(sawCreateTbl && sawConstraint && sawView && sawIndex);
    (void)sawAlterAction;
  }
}

} // namespace

int main() {
  testSyntaxKindNames();
  testFineGrainedDml();
  testFineGrainedDdl();
  testTruncatedDmlAndDdlRecovery();
  testRoutineParserCstEvents();
  testUnifiedPackageSpecAndBodyOutline();
  testMainParserFineGrainedSpans();
  testZeroCopyTypedViewsOnMainParserCst();
  {
    const SyntaxKind frozenKinds[] = {
        SyntaxKind::DialectClause, SyntaxKind::DialectStatement,
        SyntaxKind::TruncateClause, SyntaxKind::TransactionClause,
        SyntaxKind::ConflictClause, SyntaxKind::MergeActionClause,
        SyntaxKind::OptionClause, SyntaxKind::TypeSpec,
        SyntaxKind::CastExpression, SyntaxKind::LiteralExpression,
        SyntaxKind::VarDecl, SyntaxKind::ReturnStatement,
        SyntaxKind::AssignStatement, SyntaxKind::CallStatement,
        SyntaxKind::EmbeddedSqlStatement,
    };
    for (const auto k : frozenKinds) {
      const std::string_view name = syntaxKindName(k);
      FG_REQUIRE(!name.empty() && name != "Unknown");
    }
    const std::string sql = "TRUNCATE TABLE users";
    const auto tok = [](std::string text, compiler::TokenKind tk, std::string lead = "") {
      auto t = std::make_shared<GreenToken>();
      t->kind = SyntaxKind::Token;
      t->tokenKind = tk;
      t->text = std::move(text);
      if (!lead.empty()) t->leadingTrivia.push_back({SyntaxKind::WhitespaceTrivia, std::move(lead)});
      return t;
    };
    auto qn = std::make_shared<GreenNode>();
    qn->kind = SyntaxKind::QualifiedName;
    qn->children.push_back(tok("users", compiler::TokenKind::Word, " "));
    auto tr = std::make_shared<GreenNode>();
    tr->kind = SyntaxKind::TruncateClause;
    tr->children.push_back(tok("TRUNCATE", compiler::TokenKind::Word));
    tr->children.push_back(tok("TABLE", compiler::TokenKind::Word, " "));
    tr->children.push_back(qn);
    auto st = std::make_shared<GreenNode>();
    st->kind = SyntaxKind::Statement;
    st->children.push_back(tr);
    auto root = std::make_shared<GreenNode>();
    root->kind = SyntaxKind::Script;
    root->children.push_back(st);
    FG_REQUIRE(root->toText() == sql);
    const auto script = ScriptRef::root(root.get(), sql);
    bool sawTrunc = false;
    for (const auto s : script.statements()) {
      if (auto tc = s.truncateClause()) {
        sawTrunc = tc->truncateToken().text() == "TRUNCATE" &&
                   tc->targetName() && tc->targetName().firstToken().text() == "users";
      }
    }
    FG_REQUIRE(sawTrunc);
    // Verify zero-copy typed views bind cleanly for all remaining Wave 1 frozen kinds.
    auto makeNode = [](SyntaxKind k, std::vector<GreenNode::Child> kids) {
      auto n = std::make_shared<GreenNode>();
      n->kind = k;
      n->children = std::move(kids);
      return n;
    };
    const auto optN = makeNode(SyntaxKind::OptionClause, {tok("WITH", compiler::TokenKind::Word)});
    FG_REQUIRE(SyntaxRef::root(optN.get(), "WITH").as<OptionClauseRef>().has_value());
    const auto dcN = makeNode(SyntaxKind::DialectClause, {tok("QUALIFY", compiler::TokenKind::Word), optN});
    const auto dcRef = SyntaxRef::root(dcN.get(), "QUALIFYWITH").as<DialectClauseRef>();
    FG_REQUIRE(dcRef && dcRef->headKeyword().text() == "QUALIFY");
    const auto dsN = makeNode(SyntaxKind::DialectStatement, {tok("SHOW", compiler::TokenKind::Word), dcN, optN});
    FG_REQUIRE(SyntaxRef::root(dsN.get(), "SHOW").as<DialectStatementRef>().has_value());
    const auto txN = makeNode(SyntaxKind::TransactionClause, {tok("SAVEPOINT", compiler::TokenKind::Word), tok("sp1", compiler::TokenKind::Word, " ")});
    const auto txRef = SyntaxRef::root(txN.get(), "SAVEPOINT sp1").as<TransactionClauseRef>();
    FG_REQUIRE(txRef && txRef->savepointName().text() == "sp1");
    const auto cfN = makeNode(SyntaxKind::ConflictClause, {tok("ON", compiler::TokenKind::Word)});
    FG_REQUIRE(SyntaxRef::root(cfN.get(), "ON").as<ConflictClauseRef>().has_value());
    const auto maN = makeNode(SyntaxKind::MergeActionClause, {tok("WHEN", compiler::TokenKind::Word), tok("UPDATE", compiler::TokenKind::Word, " ")});
    const auto maRef = SyntaxRef::root(maN.get(), "WHEN UPDATE").as<MergeActionClauseRef>();
    FG_REQUIRE(maRef && maRef->actionToken().text() == "UPDATE");
    const auto tsN = makeNode(SyntaxKind::TypeSpec, {qn});
    FG_REQUIRE(SyntaxRef::root(tsN.get(), "users").as<TypeSpecRef>().has_value());
    const auto caN = makeNode(SyntaxKind::CastExpression, {tok("CAST", compiler::TokenKind::Word), tok("x", compiler::TokenKind::Word, " "), tsN});
    const auto caRef = SyntaxRef::root(caN.get(), "CAST x users").as<CastExprRef>();
    FG_REQUIRE(caRef && caRef->inputExpr().text() == "x" && caRef->typeSpec().has_value());
    const auto liN = makeNode(SyntaxKind::LiteralExpression, {tok("DATE", compiler::TokenKind::Word)});
    FG_REQUIRE(SyntaxRef::root(liN.get(), "DATE").as<LiteralExprRef>().has_value());
    const auto rhN = makeNode(SyntaxKind::RoutineHeader, {qn});
    FG_REQUIRE(SyntaxRef::root(rhN.get(), "users").as<RoutineHeaderRef>().has_value());
    const auto vdN = makeNode(SyntaxKind::VarDecl, {tok("v_id", compiler::TokenKind::Word), tsN});
    const auto vdRef = SyntaxRef::root(vdN.get(), "v_idusers").as<VarDeclRef>();
    FG_REQUIRE(vdRef && vdRef->nameToken().text() == "v_id" && vdRef->typeSpec().has_value());
    const auto rtN = makeNode(SyntaxKind::ReturnStatement, {tok("RETURN", compiler::TokenKind::Word), tok("1", compiler::TokenKind::Number, " ")});
    const auto rtRef = SyntaxRef::root(rtN.get(), "RETURN 1").as<ReturnStmtRef>();
    FG_REQUIRE(rtRef && rtRef->valueExpr().text() == "1");
    const auto asN = makeNode(SyntaxKind::AssignStatement, {tok("x", compiler::TokenKind::Word), tok(":=", compiler::TokenKind::Symbol), tok("1", compiler::TokenKind::Number)});
    const auto asRef = SyntaxRef::root(asN.get(), "x:=1").as<AssignStmtRef>();
    FG_REQUIRE(asRef && asRef->targetExpr().text() == "x" && asRef->valueExpr().text() == "1");
    const auto clN = makeNode(SyntaxKind::CallStatement, {tok("CALL", compiler::TokenKind::Word), qn});
    FG_REQUIRE(SyntaxRef::root(clN.get(), "CALL users").as<CallStmtRef>().has_value());
    const auto esN = makeNode(SyntaxKind::EmbeddedSqlStatement, {st});
    const auto esRef = SyntaxRef::root(esN.get(), sql).as<EmbeddedSqlStmtRef>();
    FG_REQUIRE(esRef && esRef->innerStatement().has_value());
  }
  // Wave P1: 280+ SyntaxKind taxonomy, zero-copy views/cursor, and DialectAstParser spans.
  {
    FG_REQUIRE(kSyntaxKindCount >= 280);
    for (std::size_t i = 0; i < kSyntaxKindCount; ++i) {
      const auto k = static_cast<SyntaxKind>(i);
      const char *nm = syntaxKindName(k);
      FG_REQUIRE(nm && nm[0] != '\0' && std::string_view(nm) != "Unknown");
    }
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectAdminDdlStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectGrantStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectMaintenanceStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectSessionStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectDataTransferStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectDmlStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectDynamicExecStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::DialectExplainStatement));
    FG_REQUIRE(isDialectStatementKind(SyntaxKind::RoutineBlockStatement));
    FG_REQUIRE(isExpressionSyntaxKind(SyntaxKind::BetweenExpr));
    FG_REQUIRE(isExpressionSyntaxKind(SyntaxKind::NameExpr));
    FG_REQUIRE(isExpressionSyntaxKind(SyntaxKind::OracleSequenceValueExpr));
    FG_REQUIRE(!isExpressionSyntaxKind(SyntaxKind::WhereClause));
    FG_REQUIRE(isStatementSyntaxKind(SyntaxKind::DialectExplainStatement));
    FG_REQUIRE(isClauseSyntaxKind(SyntaxKind::TableSourceNode));
    FG_REQUIRE(isDialectClauseSyntaxKind(SyntaxKind::OracleFlashbackClause));
    FG_REQUIRE(!isDialectClauseSyntaxKind(SyntaxKind::SelectClause));

    // Nested same-range spans obey exact priority ordering:
    // Statement(0) -> SelectClause(2) -> SelectItemList(4) -> SelectItem(5) -> NameExpr(8) -> QualifiedName(9)
    const std::string q = "SELECT a FROM t;";
    ParserCstEventRecorder rec;
    rec.recordSpan(SyntaxKind::Statement, {0, q.size()});
    rec.recordSpan(SyntaxKind::SelectClause, {7, 8});
    rec.recordSpan(SyntaxKind::SelectItemList, {7, 8});
    rec.recordSpan(SyntaxKind::SelectItem, {7, 8});
    rec.recordSpan(SyntaxKind::NameExpr, {7, 8});
    rec.recordSpan(SyntaxKind::QualifiedName, {7, 8});
    const auto built = buildGreenCstFromParserEvents(compiler::Dialect::PostgreSQL, q, rec);
    FG_REQUIRE(built.green && built.green->toText() == q);
    const auto rootRef = SyntaxRef::root(built.green.get(), q);
    const auto sc = findFirstDescendantOfKind(rootRef, SyntaxKind::SelectClause);
    FG_REQUIRE(sc.has_value());
    const auto sil = findFirstDescendantOfKind(*sc, SyntaxKind::SelectItemList);
    FG_REQUIRE(sil.has_value());
    const auto si = findFirstDescendantOfKind(*sil, SyntaxKind::SelectItem);
    FG_REQUIRE(si.has_value());
    const auto ne = findFirstDescendantOfKind(*si, SyntaxKind::NameExpr);
    FG_REQUIRE(ne.has_value() && ne->as<NameExprRef>().has_value());
    const auto qn = findFirstDescendantOfKind(*ne, SyntaxKind::QualifiedName);
    FG_REQUIRE(qn.has_value() && qn->firstToken().text() == "a");

    // SyntaxCursor and identifier/qualified-name zero-copy readers.
    auto mkTok = [](std::string_view text, compiler::TokenKind tk, std::string_view lead = "") {
      std::vector<GreenTrivia> lv;
      if (!lead.empty()) lv.push_back({SyntaxKind::WhitespaceTrivia, std::string(lead)});
      return GreenToken::make(SyntaxKind::Token, tk, std::string(text), std::string(text), std::move(lv));
    };
    auto mkNode = [](SyntaxKind k, std::vector<GreenNode::Child> kids) {
      auto n = std::make_shared<GreenNode>();
      n->kind = k;
      n->children = std::move(kids);
      for (const auto &c : n->children) {
        n->widthBytes += std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
                             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
                             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
      }
      return n;
    };
    const std::string qnSql = "\"my\"\"schema\".`users`.[id]";
    const auto qnNode = mkNode(SyntaxKind::QualifiedName, {
        mkTok("\"my\"\"schema\"", compiler::TokenKind::Identifier),
        mkTok(".", compiler::TokenKind::Symbol),
        mkTok("`users`", compiler::TokenKind::Identifier),
        mkTok(".", compiler::TokenKind::Symbol),
        mkTok("[id]", compiler::TokenKind::Identifier),
    });
    const auto parts = extractQualifiedNameParts(SyntaxRef::root(qnNode.get(), qnSql));
    FG_REQUIRE(parts.size() == 3);
    FG_REQUIRE(parts[0].text == "my\"schema" && parts[0].quoted);
    FG_REQUIRE(parts[1].text == "users" && parts[1].quoted);
    FG_REQUIRE(parts[2].text == "id" && parts[2].quoted);

    const std::string curSql = "SELECT DISTINCT a";
    const auto curNode = mkNode(SyntaxKind::SelectClause, {
        mkTok("SELECT", compiler::TokenKind::Word),
        mkTok("DISTINCT", compiler::TokenKind::Word, " "),
        mkTok("a", compiler::TokenKind::Word, " "),
    });
    SyntaxCursor cur(SyntaxRef::root(curNode.get(), curSql));
    FG_REQUIRE(cur.size() == 3 && cur.atWord("SELECT"));
    FG_REQUIRE(cur.eatWord("SELECT") && cur.eatWord("DISTINCT"));
    FG_REQUIRE(cur.remaining() == 1);
    bool quoted = true;
    FG_REQUIRE(extractUnquotedIdentifier(cur.consume(), &quoted) == "a" && !quoted);
    FG_REQUIRE(cur.eof());

    // DialectAstParser exact statement kind emission (byte-lossless).
    const std::string dxSql = "EXECUTE IMMEDIATE 'SELECT 1';";
    const auto dxRes = parseSqlCst(compiler::Dialect::Snowflake, dxSql);
    FG_REQUIRE(dxRes.green && dxRes.green->toText() == dxSql);
    const auto dxRef = SyntaxRef::root(dxRes.green.get(), dxSql);
    const auto dxNode = findFirstDescendantOfKind(dxRef, SyntaxKind::DialectDynamicExecStatement);
    FG_REQUIRE(dxNode.has_value() && dxNode->as<DialectDynamicExecStmtRef>().has_value());
  }
  // Part B: IDE resilient partial-SQL local recovery across PG/MySQL/SQLite/Oracle.
  {
    auto checkRecovery = [](compiler::Dialect d, const std::string &sql,
                            std::initializer_list<SyntaxKind> requiredKinds) {
      const auto res = parseSqlCst(d, sql);
      FG_REQUIRE(res.green && res.green->toText() == sql);
      const auto rootRef = SyntaxRef::root(res.green.get(), sql);
      for (const auto k : requiredKinds) {
        FG_REQUIRE(findFirstDescendantOfKind(rootRef, k).has_value());
      }
      FG_REQUIRE(findFirstDescendantOfKind(rootRef, SyntaxKind::Missing).has_value());
      const auto comp = compiler::compile(d, sql, {});
      FG_REQUIRE(comp && !comp->ok() && !comp->diagnostics.empty());
    };
    for (const auto d : {compiler::Dialect::PostgreSQL, compiler::Dialect::MySQL,
                         compiler::Dialect::SQLite, compiler::Dialect::Oracle}) {
      // 1. Incomplete JOIN ON binary RHS preserves JoinClause & WhereClause.
      checkRecovery(d, "SELECT u.id FROM users u JOIN orders o ON u.id =  WHERE o.total > 10;",
                    {SyntaxKind::FromClause, SyntaxKind::JoinClause, SyntaxKind::WhereClause});
      // 2. Unclosed '(' in WHERE preserves ParenthesizedGroup, WhereClause, and OrderByClause.
      checkRecovery(d, "SELECT id FROM users WHERE (age > 18 AND status = 'active' ORDER BY id;",
                    {SyntaxKind::ParenthesizedGroup, SyntaxKind::WhereClause, SyntaxKind::OrderByClause});
      // 3. Incomplete CASE missing END preserves CaseExpression, SelectClause, and FromClause.
      checkRecovery(d, "SELECT id, CASE WHEN age > 18 THEN 'adult' FROM users;",
                    {SyntaxKind::CaseExpression, SyntaxKind::SelectClause, SyntaxKind::FromClause});
      // 4. Trailing commas in GROUP BY / ORDER BY preserve GroupByClause, OrderByClause, LimitClause.
      if (d != compiler::Dialect::Oracle) {
        checkRecovery(d, "SELECT id FROM users GROUP BY id, ORDER BY id, LIMIT 10;",
                      {SyntaxKind::GroupByClause, SyntaxKind::OrderByClause, SyntaxKind::LimitClause});
      }
      // 5. UPDATE SET missing RHS & trailing comma preserve SetClause and WhereClause.
      checkRecovery(d, "UPDATE users SET name = , age = 20 WHERE id = 1;",
                    {SyntaxKind::SetClause, SyntaxKind::WhereClause});
      checkRecovery(d, "UPDATE users SET name = 'a', WHERE id = 1;",
                    {SyntaxKind::SetClause, SyntaxKind::WhereClause});
      // 6. INSERT trailing commas in column list & VALUES preserve InsertColumnList and ValuesClause.
      checkRecovery(d, "INSERT INTO users (id, ) VALUES (1, );",
                    {SyntaxKind::InsertColumnList, SyntaxKind::ValuesClause});
    }
  }
  // Part C: Wave P2-P5 fine-grained expressions, clauses, DML/DDL, and frontends.
  {
    auto requireKinds = [](compiler::Dialect d, const std::string &sql,
                           std::initializer_list<SyntaxKind> expected,
                           compiler::LanguageOptions opts = {}) {
      const auto res = parseSqlCst(d, sql, opts);
      FG_REQUIRE(res.green && res.green->toText() == sql);
      const auto rootRef = SyntaxRef::root(res.green.get(), sql);
      for (const auto k : expected) {
        if (!findFirstDescendantOfKind(rootRef, k).has_value()) {
          std::cerr << "Missing SyntaxKind " << syntaxKindName(k) << " in: " << sql << "\n";
          std::exit(1);
        }
      }
    };
    // Wave P2 core expressions & literals.
    requireKinds(Dialect::PostgreSQL,
                 "SELECT a, 42, 'hi', true, NULL, INTERVAL '1 day', EXTRACT(YEAR FROM d), "
                 "d AT TIME ZONE 'UTC' FROM t WHERE a BETWEEN 1 AND 5 AND a IN (1, 2) "
                 "AND a IS NOT NULL AND a IS TRUE AND EXISTS (SELECT 1 FROM t2);",
                 {SyntaxKind::NameExpr, SyntaxKind::NumberLiteral, SyntaxKind::StringLiteral,
                  SyntaxKind::BooleanLiteral, SyntaxKind::NullLiteral, SyntaxKind::IntervalExpr,
                  SyntaxKind::ExtractExpr, SyntaxKind::AtTimeZoneExpr, SyntaxKind::BetweenExpr,
                  SyntaxKind::InExpr, SyntaxKind::IsNullExpr, SyntaxKind::TruthTestExpr,
                  SyntaxKind::ExistsExpr});
    // Wave P3 core query clauses.
    requireKinds(Dialect::PostgreSQL,
                 "SELECT u.id AS uid, COUNT(*) OVER (ORDER BY u.id ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW), "
                 "CASE WHEN u.id > 0 THEN 1 ELSE 0 END "
                 "FROM users u JOIN orders o ON u.id = o.user_id "
                 "JOIN tags tg USING (id) "
                 "GROUP BY GROUPING SETS ((u.id), ());",
                 {SyntaxKind::TableSourceNode, SyntaxKind::TableAliasClause, SyntaxKind::AliasClause,
                  SyntaxKind::OnClause, SyntaxKind::UsingClause, SyntaxKind::WhenClause,
                  SyntaxKind::ElseClause, SyntaxKind::WindowExpr, SyntaxKind::WindowFrameClause,
                  SyntaxKind::GroupingSetsClause});
    // Wave P4 DML / MERGE / DDL statements.
    requireKinds(Dialect::MySQL, "LOCK TABLES users READ;",
                 {SyntaxKind::LockTableStatement});
    requireKinds(Dialect::Oracle,
                 "INSERT ALL INTO t1 (a) VALUES (1) INTO t2 (b) VALUES (2) SELECT 1 FROM dual;",
                 {SyntaxKind::MultiInsertStatement});
    requireKinds(Dialect::PostgreSQL,
                 "MERGE INTO target t USING src s ON t.id = s.id "
                 "WHEN MATCHED THEN UPDATE SET val = s.val "
                 "WHEN NOT MATCHED THEN INSERT (id, val) VALUES (s.id, s.val);",
                 {SyntaxKind::MergeClause, SyntaxKind::OnClause, SyntaxKind::WhenClause});
    // Wave P5 frontends (Spanner previously zero-hook, ClickHouse SETTINGS/IN/INTERVAL).
    {
      compiler::LanguageOptions spOpts;
      spOpts.extension = compiler::SqlExtension::SpannerPostgres;
      requireKinds(Dialect::PostgreSQL,
                   "CREATE CHANGE STREAM cs_orders FOR ALL WITH (retention_period = '7d');",
                   {SyntaxKind::SpannerChangeStreamStatement, SyntaxKind::OptionClause}, spOpts);
      compiler::LanguageOptions chOpts;
      chOpts.extension = compiler::SqlExtension::ClickHouse;
      requireKinds(Dialect::MySQL,
                   "SELECT 1 FROM t WHERE id IN (1, 2) SETTINGS max_threads = 4;",
                   {SyntaxKind::ClickHouseSettingsClause, SyntaxKind::InExpr}, chOpts);
    }
  }
  // Part D: Wave P5 closure + Wave P6 + Wave P9 (compile()->cstRoot, Pure-CST outline,
  // Postgres GRAPH_TABLE & GROUP BY ALL fine-grained CST spans).
  {
    // 1. compile() populates Compilation::cstRoot losslessly across PG/MySQL/Oracle.
    for (const auto &tc : {
             std::pair<Dialect, std::string>{Dialect::PostgreSQL, "SELECT id, name FROM users WHERE id = 1;"},
             std::pair<Dialect, std::string>{Dialect::MySQL, "SELECT id FROM users LIMIT 5;"},
             std::pair<Dialect, std::string>{Dialect::Oracle, "SELECT id FROM users WHERE ROWNUM <= 5;"}}) {
      const auto comp = compiler::compile(tc.first, tc.second, {});
      FG_REQUIRE(comp != nullptr && comp->cstRoot != nullptr);
      FG_REQUIRE(comp->cstRoot->toText() == tc.second);
    }
    // 2. outlineSql preserves source casing, strips synthetic default schema, and avoids duplicate CTE body.
    {
      const std::string pgCte =
          "WITH active_u AS (SELECT id FROM users WHERE active = 1) "
          "SELECT u.id FROM active_u u JOIN orders o ON u.id = o.user_id;";
      const auto out = compiler::outlineSql(Dialect::PostgreSQL, pgCte);
      FG_REQUIRE(out.roots.size() == 1);
      const auto *fromNode = findOutlineNode(out.roots[0].children, "FROM active_u");
      FG_REQUIRE(fromNode != nullptr);
      FG_REQUIRE(findOutlineNode(fromNode->children, "FROM users") == nullptr);
      const auto *cteNode = findOutlineNode(out.roots[0].children, "CTE active_u");
      FG_REQUIRE(cteNode != nullptr && findOutlineNode(cteNode->children, "FROM users") != nullptr);
    }
    {
      compiler::LanguageOptions spOpts;
      spOpts.extension = compiler::SqlExtension::SpannerPostgres;
      const auto spOut = compiler::outlineSql(
          Dialect::PostgreSQL,
          "CREATE CHANGE STREAM reporting FOR events() WITH (retention_period = '36h');", spOpts);
      FG_REQUIRE(spOut.roots.size() == 1 && spOut.roots[0].label == "CREATE CHANGE STREAM reporting");
    }
    // 3. Wave P5 closure: PostgreSQL GROUP BY ALL & GRAPH_TABLE(...) fine-grained CST spans.
    {
      compiler::LanguageOptions pg19Opts;
      pg19Opts.postgresMajor = 19;
      const std::string gSql = "SELECT dept, COUNT(*) FROM emp GROUP BY ALL;";
      const auto gRes = parseSqlCst(Dialect::PostgreSQL, gSql, pg19Opts);
      FG_REQUIRE(gRes.green && gRes.green->toText() == gSql);
      const auto gRef = SyntaxRef::root(gRes.green.get(), gSql);
      FG_REQUIRE(findFirstDescendantOfKind(gRef, SyntaxKind::GroupingSetsClause).has_value());
    }
    {
      const std::string gtSql =
          "SELECT gt.person_id FROM GRAPH_TABLE (social MATCH (p IS person) "
          "WHERE p.age > 20 COLUMNS (p.id AS person_id)) gt;";
      const auto gtRes = parseSqlCst(Dialect::PostgreSQL, gtSql);
      FG_REQUIRE(gtRes.green && gtRes.green->toText() == gtSql);
      const auto gtRef = SyntaxRef::root(gtRes.green.get(), gtSql);
      FG_REQUIRE(findFirstDescendantOfKind(gtRef, SyntaxKind::PostgresTableFunctionClause).has_value());
      FG_REQUIRE(findFirstDescendantOfKind(gtRef, SyntaxKind::ColumnDefList).has_value());
      FG_REQUIRE(findFirstDescendantOfKind(gtRef, SyntaxKind::WhereClause).has_value());
    }
    // 4. Expanded CST classification on specialized statements.
    {
      const std::string dynSql = "EXECUTE IMMEDIATE 'SELECT 1';";
      const auto dynRes = parseSqlCst(Dialect::Snowflake, dynSql);
      FG_REQUIRE(dynRes.green && dynRes.green->toText() == dynSql);
      FG_REQUIRE(findFirstDescendantOfKind(SyntaxRef::root(dynRes.green.get(), dynSql),
                                           SyntaxKind::DialectDynamicExecStatement).has_value());
    }
  }
  // Part E: Wave P7-P9 Pure-CST CTE dependency ordering, Derby updatable cursor range,
  // and Oracle/PG row lock target validation (Pure-CST, zero legacy arena).
  {
    // 1. PostgreSQL WITH RECURSIVE forward-reference ordering succeeds via Pure-CST walker.
    {
      const std::string fwdSql =
          "WITH RECURSIVE a AS (SELECT id FROM b), b AS (SELECT 1 AS id) SELECT id FROM a;";
      const auto comp = compiler::compile(Dialect::PostgreSQL, fwdSql, {});
      FG_REQUIRE(comp != nullptr && comp->cstRoot != nullptr && comp->cstRoot->toText() == fwdSql);
      FG_REQUIRE(comp->diagnostics.empty());
    }
    // 2. PostgreSQL WITH RECURSIVE mutual recursion is still rejected via Pure-CST walker.
    {
      const std::string cycSql =
          "WITH RECURSIVE a AS (SELECT id FROM b), b AS (SELECT id FROM a) SELECT id FROM a;";
      const auto comp = compiler::compile(Dialect::PostgreSQL, cycSql, {});
      FG_REQUIRE(comp != nullptr && !comp->diagnostics.empty());
      bool sawMutual = false;
      for (const auto &d : comp->diagnostics) {
        if (d.message.find("mutual recursion") != std::string::npos) sawMutual = true;
      }
      FG_REQUIRE(sawMutual);
    }
    // 3. Derby FOR UPDATE OF unknown column reports diagnostic on exact source token span.
    {
      compiler::MemoryCatalog cat;
      compiler::TableDefinition tbl;
      tbl.name = "USERS";
      tbl.complete = true;
      tbl.columns.push_back({"ID", compiler::ValueType::Integer});
      cat.tables.push_back(tbl);
      const std::string derbySql = "SELECT ID FROM USERS FOR UPDATE OF MISSING_COL";
      const auto comp = compiler::compile(Dialect::Derby, derbySql, {}, &cat);
      FG_REQUIRE(comp != nullptr && !comp->diagnostics.empty());
      const auto expectPos = derbySql.find("MISSING_COL");
      bool sawSpan = false;
      for (const auto &d : comp->diagnostics) {
        if (d.message.find("MISSING_COL") != std::string::npos &&
            d.range.begin == expectPos && d.range.end == expectPos + 11) {
          sawSpan = true;
        }
      }
      FG_REQUIRE(sawSpan);
    }
    // 4. PostgreSQL row-lock target validation resolves target spans directly from tokens.
    {
      const std::string lockSql = "SELECT u.id FROM users u FOR UPDATE OF missing_tbl;";
      const auto comp = compiler::compile(Dialect::PostgreSQL, lockSql, {});
      FG_REQUIRE(comp != nullptr && !comp->diagnostics.empty());
      const auto expectPos = lockSql.find("missing_tbl");
      bool sawSpan = false;
      for (const auto &d : comp->diagnostics) {
        if (d.range.begin == expectPos && d.range.end == expectPos + 11) sawSpan = true;
      }
      FG_REQUIRE(sawSpan);
    }
    // 5. Transactional ParserCheckpoint keeps CST lossless & clean across speculative branches.
    {
      struct SpecCase {
        Dialect dialect;
        compiler::SqlExtension ext;
        const char *sql;
      };
      const SpecCase cases[] = {
          {Dialect::MySQL, compiler::SqlExtension::ClickHouse, "SELECT INTERVAL 5 DAYS;"},
          {Dialect::MySQL, compiler::SqlExtension::ClickHouse, "SELECT interval_col FROM t;"},
          {Dialect::Oracle, compiler::SqlExtension::None,
           "SELECT EXTRACT(DAY FROM (b - a) DAY TO SECOND) FROM t"},
          {Dialect::PostgreSQL, compiler::SqlExtension::None,
           "DROP PROCEDURE billing.worker(IN amount integer);"},
          {Dialect::Oracle, compiler::SqlExtension::Dameng,
           "CREATE OR REPLACE PACKAGE demo_pkg AS PROCEDURE p(x INT); END demo_pkg;"},
      };
      for (const auto &sc : cases) {
        compiler::LanguageOptions opts;
        opts.extension = sc.ext;
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(sc.dialect, sc.sql, opts, &rec);
        FG_REQUIRE(comp != nullptr && comp->syntaxValid);
        verifySpansValid(rec, std::string_view(sc.sql).size());
        auto cst = buildGreenCstFromParserEvents(sc.dialect, sc.sql, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == sc.sql);
      }
      // Invalid routine signature must preserve its ExpectedToken diagnostic across unwind.
      const auto badDrop = compiler::compile(Dialect::PostgreSQL, "DROP PROCEDURE worker(IN);", {});
      FG_REQUIRE(badDrop != nullptr && !badDrop->syntaxValid && !badDrop->diagnostics.empty());
    }
    // 6. Partial CST preservation on truncated SQL keeps prefix clauses intact.
    {
      const auto findKind = [](const auto &self, const GreenNode &n, SyntaxKind kind) -> bool {
        if (n.kind == kind) return true;
        for (const auto &child : n.children) {
          if (const auto *sub = std::get_if<std::shared_ptr<const GreenNode>>(&child)) {
            if (*sub && self(self, **sub, kind)) return true;
          }
        }
        return false;
      };
      {
        const std::string brokenSelect = "SELECT a, b FROM users WHERE x =";
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(Dialect::PostgreSQL, brokenSelect, {}, &rec);
        FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
        auto cst = buildGreenCstFromParserEvents(Dialect::PostgreSQL, brokenSelect, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == brokenSelect);
        FG_REQUIRE(cst.green->hasErrors);
        FG_REQUIRE(findKind(findKind, *cst.green, SyntaxKind::WhereClause));
        FG_REQUIRE(findKind(findKind, *cst.green, SyntaxKind::SelectClause));
        FG_REQUIRE(findKind(findKind, *cst.green, SyntaxKind::FromClause));
      }
      {
        const std::string brokenUpdate = "UPDATE users SET name =";
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(Dialect::PostgreSQL, brokenUpdate, {}, &rec);
        FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
        auto cst = buildGreenCstFromParserEvents(Dialect::PostgreSQL, brokenUpdate, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == brokenUpdate);
        FG_REQUIRE(cst.green->hasErrors);
        FG_REQUIRE(findKind(findKind, *cst.green, SyntaxKind::UpdateClause));
      }
      {
        const std::string brokenCreate = "CREATE TABLE broken (id INT,";
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(Dialect::PostgreSQL, brokenCreate, {}, &rec);
        FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
        auto cst = buildGreenCstFromParserEvents(Dialect::PostgreSQL, brokenCreate, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == brokenCreate);
        FG_REQUIRE(cst.green->hasErrors);
        FG_REQUIRE(findKind(findKind, *cst.green, SyntaxKind::CreateTableClause));
      }
    }
    // 7. First-class zero-width SyntaxKind::MissingToken carries expected token text.
    {
      auto findMissingTokens = [](const GreenNode &root) {
        std::vector<std::pair<std::size_t, std::shared_ptr<const GreenToken>>> out;
        auto walk = [&](const auto &self, const GreenNode &n, std::size_t off) -> void {
          std::size_t cur = off;
          for (const auto &ch : n.children) {
            if (const auto *tp = std::get_if<std::shared_ptr<const GreenToken>>(&ch)) {
              if (*tp) {
                if ((*tp)->kind == SyntaxKind::MissingToken) {
                  out.emplace_back(cur, *tp);
                }
                cur += (*tp)->widthBytes();
              }
            } else if (const auto *np = std::get_if<std::shared_ptr<const GreenNode>>(&ch)) {
              if (*np) {
                self(self, **np, cur);
                cur += (*np)->widthBytes;
              }
            }
          }
        };
        walk(walk, root, 0);
        return out;
      };

      const std::string truncSelect = "SELECT a FROM users WHERE x =";
      ParserCstEventRecorder rec;
      auto comp = compiler::parseSyntaxWithCstEvents(Dialect::PostgreSQL, truncSelect, {}, &rec);
      FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
      FG_REQUIRE(!rec.missingSites().empty());
      const std::string expectedLabel = rec.missingSites().front().expected;
      auto cst = buildGreenCstFromParserEvents(Dialect::PostgreSQL, truncSelect, *comp, rec);
      FG_REQUIRE(cst.green != nullptr && cst.green->toText() == truncSelect);
      FG_REQUIRE(cst.green->hasErrors);
      const auto found = findMissingTokens(*cst.green);
      FG_REQUIRE(!found.empty());
      FG_REQUIRE(found.front().second->kind == SyntaxKind::MissingToken);
      FG_REQUIRE(found.front().second->tokenKind == compiler::TokenKind::End);
      FG_REQUIRE(found.front().second->text.empty());
      FG_REQUIRE(found.front().second->widthBytes() == 0);
      FG_REQUIRE(found.front().second->hasError);
      FG_REQUIRE(found.front().second->value == expectedLabel);
      FG_REQUIRE(found.front().first == truncSelect.size());

      // Verify exact byte position and expected token for a recorded missing site.
      const std::string midSql = "SELECT a FROM  WHERE b = 1;";
      ParserCstEventRecorder rec2;
      rec2.recordMissing("table_name", {14, 14});
      auto cst2 = buildGreenCstFromParserEvents(Dialect::PostgreSQL, midSql, rec2);
      FG_REQUIRE(cst2.green != nullptr && cst2.green->toText() == midSql);
      FG_REQUIRE(cst2.green->hasErrors);
      const auto found2 = findMissingTokens(*cst2.green);
      FG_REQUIRE(found2.size() == 1);
      FG_REQUIRE(found2[0].second->kind == SyntaxKind::MissingToken);
      FG_REQUIRE(found2[0].second->tokenKind == compiler::TokenKind::End);
      FG_REQUIRE(found2[0].second->text.empty());
      FG_REQUIRE(found2[0].second->hasError);
      FG_REQUIRE(found2[0].second->value == "table_name");
      FG_REQUIRE(found2[0].first == 13);
      FG_REQUIRE(std::string_view(syntaxKindName(SyntaxKind::MissingToken)) == "MissingToken");
    }
    // Phase C-2b: multi-clause structured error recovery preserves downstream clauses
    // and guarantees 100% byte-lossless green->toText() == sql across 5 major dialects.
    {
      const std::vector<std::pair<std::string, std::vector<SyntaxKind>>> cases = {
          {"SELECT a +, b FROM users WHERE id = 1 GROUP BY b HAVING COUNT(*) > 0 ORDER BY b",
           {SyntaxKind::FromClause, SyntaxKind::WhereClause, SyntaxKind::GroupByClause,
            SyntaxKind::HavingClause, SyntaxKind::OrderByClause}},
          {"SELECT a FROM users WHERE a = ORDER BY a",
           {SyntaxKind::FromClause, SyntaxKind::WhereClause, SyntaxKind::OrderByClause}},
          {"SELECT a FROM users JOIN orders ON WHERE a = 1 ORDER BY a",
           {SyntaxKind::FromClause, SyntaxKind::WhereClause, SyntaxKind::OrderByClause}},
      };
      for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                                 Dialect::SQLServer, Dialect::SQLite}) {
        for (const auto &[sql, expectedKinds] : cases) {
          ParserCstEventRecorder rec;
          auto comp = compiler::parseSyntaxWithCstEvents(dialect, sql, {}, &rec);
          FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
          verifySpansValid(rec, sql.size());
          auto cst = buildGreenCstFromParserEvents(dialect, sql, *comp, rec);
          FG_REQUIRE(cst.green != nullptr && cst.green->toText() == sql);
          FG_REQUIRE(cst.green->hasErrors);
          std::set<SyntaxKind> seen;
          collectKinds(*cst.green, seen);
          for (const auto k : expectedKinds) {
            FG_REQUIRE(seen.count(k) > 0);
          }
        }
      }
      // Malformed LIMIT / ORDER tail still preserves preceding WHERE & ORDER BY.
      for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
        const std::string badLimit = "SELECT a FROM users WHERE id = 1 ORDER BY a LIMIT";
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(dialect, badLimit, {}, &rec);
        FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
        auto cst = buildGreenCstFromParserEvents(dialect, badLimit, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == badLimit);
        FG_REQUIRE(cst.green->hasErrors);
        std::set<SyntaxKind> seen;
        collectKinds(*cst.green, seen);
        FG_REQUIRE(seen.count(SyntaxKind::FromClause) > 0);
        FG_REQUIRE(seen.count(SyntaxKind::WhereClause) > 0);
        FG_REQUIRE(seen.count(SyntaxKind::OrderByClause) > 0);
      }
      // Missing BY in ORDER clause keeps OrderByClause structured and lossless.
      {
        const std::string missingBy = "SELECT a FROM users ORDER a LIMIT 5";
        ParserCstEventRecorder rec;
        auto comp = compiler::parseSyntaxWithCstEvents(Dialect::PostgreSQL, missingBy, {}, &rec);
        FG_REQUIRE(comp != nullptr && !comp->syntaxValid);
        auto cst = buildGreenCstFromParserEvents(Dialect::PostgreSQL, missingBy, *comp, rec);
        FG_REQUIRE(cst.green != nullptr && cst.green->toText() == missingBy);
        FG_REQUIRE(cst.green->hasErrors);
        std::set<SyntaxKind> seen;
        collectKinds(*cst.green, seen);
        FG_REQUIRE(seen.count(SyntaxKind::FromClause) > 0);
        FG_REQUIRE(seen.count(SyntaxKind::OrderByClause) > 0);
      }
    }
  }
  std::cout << "cst_fine_grained_test passed\n";
  return 0;
}
