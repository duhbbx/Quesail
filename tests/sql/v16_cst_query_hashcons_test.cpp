// SPDX-License-Identifier: Apache-2.0
#include "quesail/sql/cst/cst_query.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/green_arena.hpp"
#include "quesail/sql/cst/incremental_projection.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"

#include <cassert>
#include <iostream>
#include <memory>
#include <string>

using namespace quesail::sql;
using namespace quesail::sql::cst;

static std::shared_ptr<const GreenNode> makeTokNode(SyntaxKind kind, const std::string &text) {
  auto tok = std::make_shared<GreenToken>();
  tok->kind = SyntaxKind::Token;
  tok->tokenKind = compiler::TokenKind::Word;
  tok->text = text;
  tok->value = text;
  auto n = std::make_shared<GreenNode>();
  n->kind = kind;
  n->children.push_back(tok);
  n->widthBytes = text.size();
  return n;
}

int main() {
  // 1. GreenArena Hash-Consing on 100 repeated table DDL blocks
  auto script = std::make_shared<GreenNode>();
  script->kind = SyntaxKind::Script;
  std::string expectedText;
  for (int i = 0; i < 100; ++i) {
    auto colDef = std::make_shared<GreenNode>();
    colDef->kind = SyntaxKind::ColumnDef;
    auto cName = makeTokNode(SyntaxKind::QualifiedName, "created_at");
    auto cType = makeTokNode(SyntaxKind::Token, " TIMESTAMP NOT NULL");
    colDef->children.push_back(cName);
    colDef->children.push_back(cType);
    colDef->widthBytes = cName->widthBytes + cType->widthBytes;
    expectedText += colDef->toText();
    script->children.push_back(colDef);
    script->widthBytes += colDef->widthBytes;
  }

  GreenArena arena;
  const GreenArenaNodeId rootId = arena.packGreenTree(*script);
  assert(arena.arenaToText(rootId) == expectedText);
  assert(arena.dedupNodeHits() >= 99);
  assert(arena.dedupTokenHits() >= 198);
  assert(arena.dedupSavedBytes() > 0);
  const auto unpacked = arena.unpackGreenTree(rootId);
  assert(unpacked && unpacked->toText() == expectedText);

  // 2. Declarative S-Expression CST Query Engine
  const std::string qsrc = "SELECT order_id amount";
  auto mkGreenTok = [](const std::string &txt) {
    auto t = std::make_shared<GreenToken>();
    t->kind = SyntaxKind::Token;
    t->tokenKind = compiler::TokenKind::Word;
    t->text = txt;
    t->value = txt;
    return t;
  };
  const std::vector<std::shared_ptr<const GreenToken>> qtokens = {
      mkGreenTok("SELECT"),
      mkGreenTok(" order_id"),
      mkGreenTok(" amount"),
  };
  CstEventStream stream;
  stream.startNode(SyntaxKind::Script);
  stream.startNode(SyntaxKind::SelectClause);
  stream.token(0);
  stream.startNode(SyntaxKind::SelectItem);
  stream.token(1);
  stream.finishNode();
  stream.startNode(SyntaxKind::SelectItem);
  stream.token(2);
  stream.finishNode();
  stream.finishNode();
  stream.startNode(SyntaxKind::WhereClause);
  stream.missingToken("expected condition", compiler::SourceRange{qsrc.size(), qsrc.size()});
  stream.finishNode();
  stream.finishNode();

  const auto parsedRes = buildGreenTreeFromEvents(qsrc, qtokens, stream);
  const auto tree = parsedRes.green;
  assert(tree && tree->toText() == qsrc);
  SyntaxRef rootRef = SyntaxRef::root(tree.get(), qsrc);

  CstQuery q1;
  std::string err;
  assert(compileCstQuery("(SelectItem) @item (#match-ci? @item \"amount\")", q1, &err));
  const auto m1 = runCstQuery(q1, rootRef);
  assert(m1.size() == 1);
  assert(m1[0].findCapture("item") != nullptr);

  CstQuery q2;
  assert(compileCstQuery("[(SelectClause) (WhereClause)] @clause", q2, &err));
  assert(runCstQuery(q2, rootRef).size() == 2);

  CstQuery q3;
  assert(compileCstQuery("(Missing) @miss (#is-missing? @miss)", q3, &err));
  assert(runCstQuery(q3, rootRef).size() == 1);

  CstQuery badQ;
  assert(!compileCstQuery("(NoSuchSyntaxKind)", badQ, &err));
  assert(!err.empty());

  // 3. Wide 200-column SELECT projection incremental Split & Splice
  std::string oldList;
  for (int i = 0; i < 200; ++i) {
    oldList += "c" + std::to_string(i);
    if (i < 199) oldList += ", ";
  }
  const auto oldRes = reparseSelectProjectionIncremental(nullptr, "", oldList, 0, 0, oldList.size());
  assert(oldRes.stats.totalItems == 200);
  assert(oldRes.stats.byteLossless);

  const std::string target = "c100,";
  const std::size_t pos = oldList.find(target);
  assert(pos != std::string::npos);
  std::string newList = oldList;
  newList.replace(pos, target.size(), "c100 AS renamed_col,");
  const auto incRes = reparseSelectProjectionIncremental(
      oldRes.root, oldList, newList, pos, pos + target.size(), pos + std::string("c100 AS renamed_col,").size());
  assert(incRes.stats.totalItems == 200);
  assert(incRes.stats.reusedItems == 199);
  assert(incRes.stats.reparsedItems == 1);
  assert(incRes.stats.reuseRatio() >= 0.99);
  assert(incRes.stats.byteLossless);

  // 4. 12-CTE WITH list incremental Split & Splice
  std::string oldWith;
  for (int i = 0; i < 12; ++i) {
    oldWith += "cte_" + std::to_string(i) + " AS (SELECT " + std::to_string(i) + ")";
    if (i < 11) oldWith += ", ";
  }
  const auto oldW = reparseWithCteListIncremental(nullptr, "", oldWith, 0, 0, oldWith.size());
  const std::string cteTarget = "SELECT 5";
  const std::size_t ctePos = oldWith.find(cteTarget);
  std::string newWith = oldWith;
  newWith.replace(ctePos, cteTarget.size(), "SELECT 555");
  const auto incW = reparseWithCteListIncremental(
      oldW.root, oldWith, newWith, ctePos, ctePos + cteTarget.size(), ctePos + std::string("SELECT 555").size());
  assert(incW.stats.totalItems == 12);
  assert(incW.stats.reusedItems == 11);
  assert(incW.stats.reparsedItems == 1);
  assert(incW.stats.byteLossless);

  std::cout << "[v16-1B] dedupNodeHits=" << arena.dedupNodeHits()
            << " dedupTokenHits=" << arena.dedupTokenHits()
            << " dedupSavedBytes=" << arena.dedupSavedBytes()
            << " selectReusePct=" << (incRes.stats.reuseRatio() * 100.0)
            << " cteReusePct=" << (incW.stats.reuseRatio() * 100.0)
            << "\n";
  return 0;
}
