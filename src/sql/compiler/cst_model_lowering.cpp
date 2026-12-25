// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

using namespace cst_model_detail;

void collectTokens(cst::SyntaxRef ref, std::vector<TokenSlice> &out, std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto k = ref.kind();
    if (k == cst::SyntaxKind::Semicolon || k == cst::SyntaxKind::EndOfFile) return;
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view txt = ref.text();
    if (!txt.empty()) out.push_back({gt->tokenKind, txt, ref.textRange()});
    return;
  }
  for (const auto child : ref.children()) {
    collectTokens(child, out, depth + 1);
  }
}

void collectMissingDiagnostics(cst::SyntaxRef ref,
                               std::vector<Diagnostic> &diags,
                               std::size_t depth = 0) {
  if (!ref || depth > 96 || diags.size() >= 32) return;
  if (ref.isMissing()) {
    diags.push_back({DiagnosticCode::ExpectedToken,
                     ref.fullRange(),
                     "missing syntax in CST",
                     {},
                     {}});
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) collectMissingDiagnostics(child, diags, depth + 1);
  }
}

JoinKind consumeJoinKind(TokenCursor &cur, bool &isNatural) {
  isNatural = false;
  JoinKind kind = JoinKind::Inner;
  while (!cur.eof() && cur.peek().kind == TokenKind::Word) {
    const std::string_view w = cur.peek().text;
    if (eqUpper(w, "INNER")) { kind = JoinKind::Inner; cur.take(); }
    else if (eqUpper(w, "LEFT")) { kind = JoinKind::Left; cur.take(); }
    else if (eqUpper(w, "RIGHT")) { kind = JoinKind::Right; cur.take(); }
    else if (eqUpper(w, "FULL")) { kind = JoinKind::Full; cur.take(); }
    else if (eqUpper(w, "CROSS")) { kind = JoinKind::Cross; cur.take(); }
    else if (eqUpper(w, "NATURAL")) { isNatural = true; cur.take(); }
    else if (eqUpper(w, "OUTER")) { cur.take(); }
    else break;
  }
  cur.eatWord("JOIN");
  return kind;
}

void parseTrailingLimit(const std::vector<TokenSlice> &limitTokens,
                        ModelLoweringCtx &ctx,
                        ModelStatement &q,
                        const CteMap &ctes,
                        const std::vector<ScopeFrame> &outerFrames,
                        int depth) {
  if (limitTokens.empty()) return;
  TokenCursor cur{limitTokens, 0};
  if (cur.eatWord("LIMIT")) {
    const ExprId first = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
    if (cur.eatSym(",")) {
      const ExprId second = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
      q.offset = first;
      q.limit = second;
      q.limitSyntax = LimitSyntax::CommaLimit;
    } else {
      q.limit = first;
      q.limitSyntax = LimitSyntax::LimitOffset;
    }
    if (cur.eatWord("OFFSET")) {
      q.offset = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
    }
  } else if (cur.eatWord("OFFSET")) {
    q.offset = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
    q.limitSyntax = LimitSyntax::LimitOffset;
    if (cur.eatWord("FETCH")) {
      cur.eatWord("FIRST");
      cur.eatWord("NEXT");
      q.limit = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
      q.limitSyntax = LimitSyntax::Fetch;
    }
  } else if (cur.eatWord("FETCH")) {
    cur.eatWord("FIRST");
    cur.eatWord("NEXT");
    q.limit = ctx.lowerExpression(q, cur, ctes, outerFrames, depth + 1);
    q.limitSyntax = LimitSyntax::Fetch;
  }
}

} // namespace

namespace cst_model_detail {

std::vector<std::string> parseQualifiedName(TokenCursor &cur, SourceRange &range) {
  std::vector<std::string> parts;
  if (!isIdentToken(cur.peek())) return parts;
  const auto first = cur.take();
  range = first.range;
  parts.push_back(stripIdentQuotes(first.text));
  while (cur.eatSym(".")) {
    if (!isIdentToken(cur.peek())) break;
    const auto next = cur.take();
    parts.push_back(stripIdentQuotes(next.text));
    range.end = next.range.end;
  }
  return parts;
}

ModelLoweringCtx::ModelLoweringCtx(ModelProgram &program,
                                   std::vector<QueryId> &bindingOrder,
                                   std::vector<Diagnostic> &diagnostics,
                                   Dialect dialect,
                                   const CatalogSnapshot *catalog,
                                   const NameResolutionContext &names)
    : program(program),
      bindingOrder(bindingOrder),
      diagnostics(diagnostics),
      dialect(dialect),
      catalog(catalog),
      names(names) {}

QueryId ModelLoweringCtx::allocateQuery(StatementKind kind, SourceRange origin) {
  ModelStatement q;
  q.id = static_cast<QueryId>(program.queries.size() + 1);
  q.kind = kind;
  q.origin = origin;
  q.context = names;
  q.expressions.emplace_back(); // Reserve ExprId 0.
  program.queries.push_back(std::move(q));
  return static_cast<QueryId>(program.queries.size());
}

std::vector<ScopeFrame> ModelLoweringCtx::snapshotFrames(
    const std::vector<ScopeFrame> &outerFrames,
    const ModelStatement &q) const {
  std::vector<ScopeFrame> frames = outerFrames;
  frames.push_back({q.id, q.tables});
  return frames;
}

ExprId ModelLoweringCtx::lowerExpressionSlice(ModelStatement &q,
                                              const std::vector<TokenSlice> &tokens,
                                              const CteMap &ctes,
                                              const std::vector<ScopeFrame> &outerFrames,
                                              int depth) {
  if (tokens.empty()) return 0;
  TokenCursor cur{tokens, 0};
  return lowerExpression(q, cur, ctes, outerFrames, depth);
}

ExprId ModelLoweringCtx::lowerExpression(ModelStatement &q,
                                         TokenCursor &cur,
                                         const CteMap &ctes,
                                         const std::vector<ScopeFrame> &outerFrames,
                                         int depth) {
  ExprLowerer lowerer(*this, q.id, ctes, outerFrames, depth);
  return lowerer.parseExpression(cur, 0);
}

std::shared_ptr<const TableDefinition> ModelLoweringCtx::buildOutputDefinition(QueryId queryId) const {
  if (queryId == 0 || queryId > program.queries.size()) return {};
  const auto &q = program.queries[queryId - 1];
  if (q.setOperation && q.setOperation->left != 0) {
    return buildOutputDefinition(q.setOperation->left);
  }
  auto def = std::make_shared<TableDefinition>();
  for (const auto &proj : q.projections) {
    if (proj.expression == 0 || proj.expression >= q.expressions.size()) continue;
    const auto &expr = q.expressions[proj.expression];
    if (expr.kind == ExprKind::Star) {
      if (expr.name.empty()) {
        for (const auto &t : q.tables) {
          if (!t.definition) {
            def->complete = false;
            def->arityKnown = false;
            continue;
          }
          for (const auto &col : t.definition->columns) {
            def->columns.push_back(col);
          }
        }
      } else {
        const std::string &qual = expr.name.back();
        for (const auto &t : q.tables) {
          const std::string_view eff = !t.alias.empty() ? std::string_view(t.alias)
                                                        : (!t.name.empty() ? std::string_view(t.name.back()) : std::string_view{});
          if (eqUpper(eff, upperCopy(qual)) && t.definition) {
            for (const auto &col : t.definition->columns) {
              def->columns.push_back(col);
            }
          }
        }
      }
      continue;
    }
    ColumnDefinition col;
    if (!proj.alias.empty()) {
      col.name = proj.alias;
    } else if (expr.kind == ExprKind::Name && !expr.name.empty()) {
      col.name = expr.name.back();
    } else if (expr.kind == ExprKind::Call && !expr.value.empty()) {
      col.name = expr.value;
    } else {
      col.name = "column_" + std::to_string(def->columns.size() + 1);
    }
    col.type = expr.type;
    if (expr.binding && expr.binding->table < q.tables.size()) {
      const auto &srcTbl = q.tables[expr.binding->table];
      if (srcTbl.definition && expr.binding->column < srcTbl.definition->columns.size()) {
        const auto &srcCol = srcTbl.definition->columns[expr.binding->column];
        if (col.type == ValueType::Unknown) col.type = srcCol.type;
        col.sqlType = srcCol.sqlType;
        col.nonNullKnown = srcCol.nonNullKnown;
      }
    }
    def->columns.push_back(std::move(col));
  }
  return def;
}

std::vector<ModelProjection> ModelLoweringCtx::lowerProjectionList(
    ModelStatement &q,
    const std::vector<TokenSlice> &itemsTokens,
    const CteMap &ctes,
    const std::vector<ScopeFrame> &outerFrames,
    int depth) {
  std::vector<ModelProjection> out;
  const auto items = splitTopLevelCommas(itemsTokens);
  for (const auto &item : items) {
    if (item.empty()) continue;
    std::string alias;
    SourceRange aliasOrigin{};
    bool implicitAlias = false;
    std::size_t exprEnd = item.size();
    if (item.size() >= 3 && item[item.size() - 2].kind == TokenKind::Word &&
        eqUpper(item[item.size() - 2].text, "AS") && isIdentToken(item.back())) {
      alias = stripIdentQuotes(item.back().text);
      aliasOrigin = item.back().range;
      exprEnd = item.size() - 2;
    } else if (item.size() >= 2 && isIdentToken(item.back()) &&
               !eqUpper(item.back().text, "NULL") && !eqUpper(item.back().text, "TRUE") &&
               !eqUpper(item.back().text, "FALSE") && !eqUpper(item.back().text, "END")) {
      const auto &prev = item[item.size() - 2];
      const bool prevCanEnd =
          isIdentToken(prev) || prev.kind == TokenKind::Number ||
          prev.kind == TokenKind::String ||
          (prev.kind == TokenKind::Symbol && prev.text == ")");
      if (prevCanEnd) {
        alias = stripIdentQuotes(item.back().text);
        aliasOrigin = item.back().range;
        implicitAlias = true;
        exprEnd = item.size() - 1;
      }
    }
    std::vector<TokenSlice> exprToks(item.begin(),
                                     item.begin() + static_cast<std::ptrdiff_t>(exprEnd));
    const ExprId eid = lowerExpressionSlice(q, exprToks, ctes, outerFrames, depth + 1);
    if (!eid) continue;
    ModelProjection proj;
    proj.expression = eid;
    proj.alias = std::move(alias);
    proj.implicitAlias = implicitAlias;
    proj.aliasOrigin = aliasOrigin;
    out.push_back(std::move(proj));
  }
  return out;
}

std::vector<OrderItem> ModelLoweringCtx::lowerOrderByList(
    ModelStatement &q,
    const std::vector<TokenSlice> &orderTokens,
    const CteMap &ctes,
    const std::vector<ScopeFrame> &outerFrames,
    int depth) {
  std::vector<OrderItem> out;
  for (const auto &item : splitTopLevelCommas(orderTokens)) {
    if (item.empty()) continue;
    std::size_t end = item.size();
    OrderItem oi;
    if (end >= 2 && item[end - 2].kind == TokenKind::Word &&
        eqUpper(item[end - 2].text, "NULLS") && item[end - 1].kind == TokenKind::Word &&
        (eqUpper(item[end - 1].text, "FIRST") || eqUpper(item[end - 1].text, "LAST"))) {
      oi.nulls = upperCopy(item[end - 1].text);
      end -= 2;
    }
    if (end >= 1 && item[end - 1].kind == TokenKind::Word) {
      if (eqUpper(item[end - 1].text, "DESC")) { oi.descending = true; --end; }
      else if (eqUpper(item[end - 1].text, "ASC")) { oi.explicitAscending = true; --end; }
    }
    std::vector<TokenSlice> exprToks(item.begin(),
                                     item.begin() + static_cast<std::ptrdiff_t>(end));
    oi.expression = lowerExpressionSlice(q, exprToks, ctes, outerFrames, depth + 1);
    if (oi.expression) out.push_back(std::move(oi));
  }
  return out;
}

std::size_t ModelLoweringCtx::addTableRef(QueryId qid,
                                          TokenCursor &cur,
                                          const CteMap &ctes,
                                          const std::vector<ScopeFrame> &outerFrames,
                                          int depth,
                                          bool allowAlias) {
  ModelTable mt;
  if (cur.atSym("(")) {
    mt.sourceNameOrigin = cur.peek().range;
    const auto subToks = extractBalancedParens(cur);
    mt.sourceNameOrigin.end = cur.previous().range.end;
    if (depth < 16 && looksLikeSelectQuery(subToks)) {
      mt.query = lowerSelectOrWith(subToks, ctes, outerFrames, depth + 1);
      mt.definition = buildOutputDefinition(mt.query);
    }
  } else {
    mt.name = parseQualifiedName(cur, mt.sourceNameOrigin);
    if (mt.name.size() == 1) {
      const auto it = ctes.find(upperCopy(mt.name.front()));
      if (it != ctes.end()) {
        mt.query = it->second.query;
        mt.definition = it->second.definition;
      }
    }
    if (!mt.definition && catalog && !mt.name.empty()) {
      if (auto found = catalog->findTable(names, mt.name)) {
        mt.definition = std::make_shared<TableDefinition>(*found);
      }
    }
  }

  if (allowAlias) {
    if (cur.eatWord("AS") && isIdentToken(cur.peek())) {
      mt.aliasOrigin = cur.peek().range;
      mt.alias = stripIdentQuotes(cur.take().text);
    } else if (!cur.eof() && isIdentToken(cur.peek())) {
      const std::string_view w = cur.peek().text;
      if (!isClauseBoundaryWord(w) && !isJoinStarterWord(w) &&
          !eqUpper(w, "ON") && !eqUpper(w, "USING") && !eqUpper(w, "OUTER") &&
          !eqUpper(w, "SET")) {
        mt.aliasOrigin = cur.peek().range;
        mt.alias = stripIdentQuotes(cur.take().text);
      }
    }
  }

  auto &q = program.queries[qid - 1];
  const std::size_t idx = q.tables.size();
  const std::string scopeName = !mt.alias.empty() ? mt.alias
                                                  : (!mt.name.empty() ? mt.name.back() : std::string{});
  if (!scopeName.empty()) {
    q.scope.tables.push_back({scopeName, idx});
  }
  q.tables.push_back(std::move(mt));
  return idx;
}

QueryId ModelLoweringCtx::lowerSingleSelect(const std::vector<TokenSlice> &tokens,
                                            const CteMap &ctes,
                                            const std::vector<ScopeFrame> &outerFrames,
                                            int depth) {
  const SourceRange origin = tokens.empty()
                                 ? SourceRange{}
                                 : SourceRange{tokens.front().range.begin, tokens.back().range.end};
  const QueryId qid = allocateQuery(StatementKind::Select, origin);

  std::vector<TokenSlice> selectToks, fromToks, whereToks, groupToks, havingToks,
      orderToks, limitToks;
  enum class Clause { None, Select, From, Where, Group, Having, Order, Limit };
  Clause active = Clause::None;
  int parenDepth = 0;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++parenDepth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && parenDepth > 0) --parenDepth;
    else if (parenDepth == 0 && t.kind == TokenKind::Word) {
      if (eqUpper(t.text, "SELECT")) { active = Clause::Select; continue; }
      if (eqUpper(t.text, "FROM") && active == Clause::Select) { active = Clause::From; continue; }
      if (eqUpper(t.text, "WHERE")) { active = Clause::Where; continue; }
      if (eqUpper(t.text, "GROUP")) {
        active = Clause::Group;
        if (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
            eqUpper(tokens[i + 1].text, "BY")) ++i;
        continue;
      }
      if (eqUpper(t.text, "HAVING")) { active = Clause::Having; continue; }
      if (eqUpper(t.text, "ORDER")) {
        active = Clause::Order;
        if (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
            eqUpper(tokens[i + 1].text, "BY")) ++i;
        continue;
      }
      if (eqUpper(t.text, "LIMIT") || eqUpper(t.text, "FETCH")) {
        active = Clause::Limit;
        limitToks.push_back(t);
        continue;
      }
      if (eqUpper(t.text, "OFFSET") && active != Clause::Limit) {
        active = Clause::Limit;
        limitToks.push_back(t);
        continue;
      }
    }
    switch (active) {
    case Clause::Select: selectToks.push_back(t); break;
    case Clause::From: fromToks.push_back(t); break;
    case Clause::Where: whereToks.push_back(t); break;
    case Clause::Group: groupToks.push_back(t); break;
    case Clause::Having: havingToks.push_back(t); break;
    case Clause::Order: orderToks.push_back(t); break;
    case Clause::Limit: limitToks.push_back(t); break;
    default: break;
    }
  }

  // FROM & JOIN
  if (!fromToks.empty()) {
    TokenCursor cur{fromToks, 0};
    const std::size_t baseTbl = addTableRef(qid, cur, ctes, outerFrames, depth + 1);
    auto &q = program.queries[qid - 1];
    ModelRelation leaf;
    leaf.table = baseTbl;
    leaf.join = JoinKind::First;
    q.relations.push_back(std::move(leaf));
    q.from = static_cast<RelationId>(q.relations.size());

    while (!cur.eof()) {
      if (cur.eatSym(",")) {
        const std::size_t rhsTbl = addTableRef(qid, cur, ctes, outerFrames, depth + 1);
        auto &qm2 = program.queries[qid - 1];
        ModelRelation rhsLeaf;
        rhsLeaf.table = rhsTbl;
        rhsLeaf.join = JoinKind::Cross;
        qm2.relations.push_back(std::move(rhsLeaf));
        const RelationId rhsRel = static_cast<RelationId>(qm2.relations.size());
        ModelRelation joinRel;
        joinRel.left = qm2.from;
        joinRel.right = rhsRel;
        joinRel.table = rhsTbl;
        joinRel.join = JoinKind::Cross;
        joinRel.comma = true;
        qm2.relations.push_back(std::move(joinRel));
        qm2.from = static_cast<RelationId>(qm2.relations.size());
      } else if (cur.peek().kind == TokenKind::Word && isJoinStarterWord(cur.peek().text)) {
        bool isNatural = false;
        const JoinKind jk = consumeJoinKind(cur, isNatural);
        const std::size_t rhsTbl = addTableRef(qid, cur, ctes, outerFrames, depth + 1);
        auto &qm2 = program.queries[qid - 1];
        ModelRelation rhsLeaf;
        rhsLeaf.table = rhsTbl;
        rhsLeaf.join = jk;
        qm2.relations.push_back(std::move(rhsLeaf));
        const RelationId rhsRel = static_cast<RelationId>(qm2.relations.size());

        ModelRelation joinRel;
        joinRel.left = qm2.from;
        joinRel.right = rhsRel;
        joinRel.table = rhsTbl;
        joinRel.join = jk;
        joinRel.natural = isNatural;
        if (cur.eatWord("ON")) {
          std::vector<TokenSlice> onToks;
          int pd = 0;
          while (!cur.eof()) {
            if (pd == 0 && cur.peek().kind == TokenKind::Word &&
                (isJoinStarterWord(cur.peek().text) || isClauseBoundaryWord(cur.peek().text))) {
              break;
            }
            if (pd == 0 && cur.atSym(",")) break;
            if (cur.atSym("(")) ++pd;
            else if (cur.atSym(")") && pd > 0) --pd;
            onToks.push_back(cur.take());
          }
          const ExprId cond = lowerExpressionSlice(qm2, onToks, ctes, outerFrames, depth + 1);
          auto &qm3 = program.queries[qid - 1];
          joinRel.condition = cond;
          qm3.tables[rhsTbl].condition = cond;
        } else if (cur.eatWord("USING") && cur.atSym("(")) {
          const auto uToks = extractBalancedParens(cur);
          for (const auto &uItem : splitTopLevelCommas(uToks)) {
            if (!uItem.empty() && isIdentToken(uItem.front())) {
              joinRel.usingColumns.push_back(stripIdentQuotes(uItem.front().text));
            }
          }
        }
        qm2.relations.push_back(std::move(joinRel));
        qm2.from = static_cast<RelationId>(qm2.relations.size());
      } else {
        cur.take();
      }
    }
  }

  // SELECT list
  if (!selectToks.empty()) {
    std::size_t start = 0;
    bool distinct = false;
    if (selectToks[start].kind == TokenKind::Word && eqUpper(selectToks[start].text, "DISTINCT")) {
      distinct = true;
      ++start;
    } else if (selectToks[start].kind == TokenKind::Word && eqUpper(selectToks[start].text, "ALL")) {
      ++start;
    }
    std::vector<TokenSlice> items(selectToks.begin() + static_cast<std::ptrdiff_t>(start),
                                  selectToks.end());
    auto &q = program.queries[qid - 1];
    q.distinct = distinct;
    auto projs = lowerProjectionList(q, items, ctes, outerFrames, depth + 1);
    program.queries[qid - 1].projections = std::move(projs);
  }

  // WHERE
  if (!whereToks.empty()) {
    auto &q = program.queries[qid - 1];
    const ExprId w = lowerExpressionSlice(q, whereToks, ctes, outerFrames, depth + 1);
    program.queries[qid - 1].where = w;
  }

  // GROUP BY
  if (!groupToks.empty()) {
    for (const auto &item : splitTopLevelCommas(groupToks)) {
      auto &q = program.queries[qid - 1];
      if (const ExprId gid = lowerExpressionSlice(q, item, ctes, outerFrames, depth + 1)) {
        program.queries[qid - 1].groupBy.push_back(gid);
      }
    }
  }

  // HAVING
  if (!havingToks.empty()) {
    auto &q = program.queries[qid - 1];
    const ExprId h = lowerExpressionSlice(q, havingToks, ctes, outerFrames, depth + 1);
    program.queries[qid - 1].having = h;
  }

  // ORDER BY
  if (!orderToks.empty()) {
    auto &q = program.queries[qid - 1];
    auto orders = lowerOrderByList(q, orderToks, ctes, outerFrames, depth + 1);
    program.queries[qid - 1].orderBy = std::move(orders);
  }

  // LIMIT / OFFSET / FETCH
  if (!limitToks.empty()) {
    auto &q = program.queries[qid - 1];
    parseTrailingLimit(limitToks, *this, q, ctes, outerFrames, depth + 1);
  }

  bindingOrder.push_back(qid);
  return qid;
}

QueryId ModelLoweringCtx::lowerSelectOrWith(const std::vector<TokenSlice> &tokens,
                                            const CteMap &parentCtes,
                                            const std::vector<ScopeFrame> &outerFrames,
                                            int depth) {
  if (tokens.empty() || depth > 16) return 0;
  CteMap ctes = parentCtes;
  std::vector<ModelStatement::CTE> loweredCtes;
  bool recursiveWith = false;
  TokenCursor cur{tokens, 0};

  if (cur.eatWord("WITH")) {
    recursiveWith = cur.eatWord("RECURSIVE");
    while (!cur.eof() && isIdentToken(cur.peek())) {
      ModelStatement::CTE cte;
      cte.name = stripIdentQuotes(cur.take().text);
      if (cur.atSym("(")) {
        const auto cols = extractBalancedParens(cur);
        for (const auto &cItem : splitTopLevelCommas(cols)) {
          if (!cItem.empty() && isIdentToken(cItem.front())) {
            cte.columns.push_back(stripIdentQuotes(cItem.front().text));
            cte.columnOrigins.push_back(cItem.front().range);
          }
        }
      }
      cur.eatWord("AS");
      if (cur.eatWord("MATERIALIZED")) {
        cte.materialization = CteMaterialization::Materialized;
      } else if (cur.atWord("NOT") && cur.atWord("MATERIALIZED", 1)) {
        cur.take();
        cur.take();
        cte.materialization = CteMaterialization::NotMaterialized;
      }
      if (!cur.atSym("(")) break;
      const auto body = extractBalancedParens(cur);
      cte.query = lowerSelectOrWith(body, ctes, outerFrames, depth + 1);
      auto def = std::make_shared<TableDefinition>();
      if (auto inferred = buildOutputDefinition(cte.query)) *def = *inferred;
      for (std::size_t i = 0; i < cte.columns.size(); ++i) {
        if (i < def->columns.size()) def->columns[i].name = cte.columns[i];
        else {
          ColumnDefinition col;
          col.name = cte.columns[i];
          col.type = ValueType::Unknown;
          def->columns.push_back(std::move(col));
        }
      }
      cte.definition = def;
      ctes[upperCopy(cte.name)] = {cte.name, cte.query, def};
      loweredCtes.push_back(std::move(cte));
      if (!cur.eatSym(",")) break;
    }
  }

  std::vector<TokenSlice> bodyToks(tokens.begin() + static_cast<std::ptrdiff_t>(cur.pos),
                                   tokens.end());
  if (bodyToks.empty()) return 0;

  // Split top-level set operations.
  std::vector<std::vector<TokenSlice>> branches;
  std::vector<std::pair<SetKind, bool>> setKinds;
  std::vector<TokenSlice> current;
  int parenDepth = 0;
  for (std::size_t i = 0; i < bodyToks.size(); ++i) {
    const auto &t = bodyToks[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++parenDepth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && parenDepth > 0) --parenDepth;
    else if (parenDepth == 0 && t.kind == TokenKind::Word && isSetOpWord(t.text)) {
      branches.push_back(std::move(current));
      current.clear();
      const bool isAll = (i + 1 < bodyToks.size() && bodyToks[i + 1].kind == TokenKind::Word &&
                          eqUpper(bodyToks[i + 1].text, "ALL"));
      if (isAll) ++i;
      if (eqUpper(t.text, "UNION")) setKinds.push_back({SetKind::Union, isAll});
      else if (eqUpper(t.text, "INTERSECT")) setKinds.push_back({SetKind::Intersect, isAll});
      else setKinds.push_back({SetKind::Except, isAll});
      continue;
    }
    current.push_back(t);
  }
  branches.push_back(std::move(current));

  if (branches.size() == 1) {
    const QueryId qid = lowerSingleSelect(branches.front(), ctes, outerFrames, depth);
    if (qid != 0 && !loweredCtes.empty()) {
      program.queries[qid - 1].origin.begin = tokens.front().range.begin;
      program.queries[qid - 1].ctes = std::move(loweredCtes);
      program.queries[qid - 1].recursiveWith = recursiveWith;
    }
    return qid;
  }

  // Peel trailing ORDER BY / LIMIT off final branch onto outer SetOperation query.
  std::vector<TokenSlice> tailOrder, tailLimit;
  auto &last = branches.back();
  std::size_t splitPos = last.size();
  int pd = 0;
  for (std::size_t i = 0; i < last.size(); ++i) {
    const auto &t = last[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++pd;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && pd > 0) --pd;
    else if (pd == 0 && t.kind == TokenKind::Word &&
             (eqUpper(t.text, "ORDER") || eqUpper(t.text, "LIMIT") || eqUpper(t.text, "FETCH"))) {
      splitPos = i;
      break;
    }
  }
  if (splitPos < last.size()) {
    bool inLimit = false;
    for (std::size_t i = splitPos; i < last.size(); ++i) {
      const auto &t = last[i];
      if (!inLimit && t.kind == TokenKind::Word &&
          (eqUpper(t.text, "LIMIT") || eqUpper(t.text, "OFFSET") || eqUpper(t.text, "FETCH"))) {
        inLimit = true;
      }
      if (inLimit) tailLimit.push_back(t);
      else tailOrder.push_back(t);
    }
    last.resize(splitPos);
  }

  QueryId acc = lowerSingleSelect(branches[0], ctes, outerFrames, depth + 1);
  for (std::size_t b = 1; b < branches.size(); ++b) {
    const QueryId rhs = lowerSingleSelect(branches[b], ctes, outerFrames, depth + 1);
    const SourceRange setOrigin = {tokens.front().range.begin, branches[b].back().range.end};
    const QueryId parent = allocateQuery(StatementKind::Select, setOrigin);
    SetOperation op;
    op.kind = setKinds[b - 1].first;
    op.all = setKinds[b - 1].second;
    op.left = acc;
    op.right = rhs;
    op.origin = setOrigin;
    program.queries[parent - 1].setOperation = std::move(op);
    bindingOrder.push_back(parent);
    acc = parent;
  }

  if (!loweredCtes.empty()) {
    program.queries[acc - 1].ctes = std::move(loweredCtes);
    program.queries[acc - 1].recursiveWith = recursiveWith;
  }
  if (!tailOrder.empty()) {
    std::size_t s = 0;
    if (tailOrder[s].kind == TokenKind::Word && eqUpper(tailOrder[s].text, "ORDER")) ++s;
    if (s < tailOrder.size() && tailOrder[s].kind == TokenKind::Word && eqUpper(tailOrder[s].text, "BY")) ++s;
    std::vector<TokenSlice> oItems(tailOrder.begin() + static_cast<std::ptrdiff_t>(s), tailOrder.end());
    auto &q = program.queries[acc - 1];
    auto orders = lowerOrderByList(q, oItems, ctes, outerFrames, depth + 1);
    program.queries[acc - 1].orderBy = std::move(orders);
  }
  if (!tailLimit.empty()) {
    auto &q = program.queries[acc - 1];
    parseTrailingLimit(tailLimit, *this, q, ctes, outerFrames, depth + 1);
  }
  return acc;
}

std::optional<QueryId> ModelLoweringCtx::lowerInsert(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // INSERT
  cur.eatWord("INTO");
  const QueryId qid = allocateQuery(StatementKind::Insert,
                                    {startTok.range.begin, tokens.back().range.end});
  const std::size_t targetIdx = addTableRef(qid, cur, {}, {}, 0, /*allowAlias=*/false);
  auto &q = program.queries[qid - 1];
  q.target = q.tables[targetIdx];
  q.targetTable = targetIdx;

  if (cur.atSym("(") && !(cur.peek(1).kind == TokenKind::Word && eqUpper(cur.peek(1).text, "SELECT"))) {
    const auto colToks = extractBalancedParens(cur);
    for (const auto &cItem : splitTopLevelCommas(colToks)) {
      if (!cItem.empty() && isIdentToken(cItem.front())) {
        q.columns.push_back(stripIdentQuotes(cItem.front().text));
      }
    }
  }

  if (cur.eatWord("VALUES")) {
    q.insertSource = InsertSource::Values;
    while (cur.atSym("(")) {
      const auto rowToks = extractBalancedParens(cur);
      std::vector<ExprId> row;
      for (const auto &cell : splitTopLevelCommas(rowToks)) {
        if (const ExprId cid = lowerExpressionSlice(q, cell, {}, {}, 1)) {
          row.push_back(cid);
        }
      }
      q.rows.push_back(std::move(row));
      if (!cur.eatSym(",")) break;
    }
  } else if (cur.atWord("SELECT") || cur.atWord("WITH")) {
    std::vector<TokenSlice> srcToks;
    int pd = 0;
    while (!cur.eof()) {
      if (pd == 0 && cur.atWord("RETURNING")) break;
      if (cur.atSym("(")) ++pd;
      else if (cur.atSym(")") && pd > 0) --pd;
      srcToks.push_back(cur.take());
    }
    const QueryId srcId = lowerSelectOrWith(srcToks, {}, {}, 1);
    program.queries[qid - 1].insertSource = InsertSource::Query;
    program.queries[qid - 1].source = srcId;
  }

  if (cur.eatWord("RETURNING")) {
    std::vector<TokenSlice> retToks;
    while (!cur.eof()) retToks.push_back(cur.take());
    auto &qm = program.queries[qid - 1];
    auto ret = lowerProjectionList(qm, retToks, {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerUpdate(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // UPDATE
  const QueryId qid = allocateQuery(StatementKind::Update,
                                    {startTok.range.begin, tokens.back().range.end});
  const std::size_t targetIdx = addTableRef(qid, cur, {}, {}, 0, /*allowAlias=*/true);
  auto &q = program.queries[qid - 1];
  q.target = q.tables[targetIdx];
  q.targetTable = targetIdx;
  ModelRelation leaf;
  leaf.table = targetIdx;
  q.relations.push_back(std::move(leaf));
  q.from = 1;

  if (cur.eatWord("SET")) {
    std::vector<TokenSlice> setToks;
    int pd = 0;
    while (!cur.eof()) {
      if (pd == 0 && (cur.atWord("WHERE") || cur.atWord("FROM") || cur.atWord("RETURNING"))) break;
      if (cur.atSym("(")) ++pd;
      else if (cur.atSym(")") && pd > 0) --pd;
      setToks.push_back(cur.take());
    }
    for (const auto &item : splitTopLevelCommas(setToks)) {
      TokenCursor ac{item, 0};
      SourceRange tr{};
      const auto colParts = parseQualifiedName(ac, tr);
      if (colParts.empty() || !ac.eatSym("=")) continue;
      ModelExpression targetExpr;
      targetExpr.kind = ExprKind::Name;
      targetExpr.name = colParts;
      targetExpr.value = colParts.back();
      targetExpr.origin = tr;
      bindColumnName(q, targetExpr, {});
      const ExprId tid = addExpr(q, std::move(targetExpr));
      std::vector<TokenSlice> rhsToks(item.begin() + static_cast<std::ptrdiff_t>(ac.pos),
                                      item.end());
      const ExprId vid = lowerExpressionSlice(q, rhsToks, {}, {}, 1);
      if (vid) {
        Assignment asgn;
        asgn.targets.push_back(tid);
        asgn.value = vid;
        program.queries[qid - 1].assignments.push_back(std::move(asgn));
      }
    }
  }

  if (cur.eatWord("WHERE")) {
    std::vector<TokenSlice> wToks;
    int pd = 0;
    while (!cur.eof()) {
      if (pd == 0 && cur.atWord("RETURNING")) break;
      if (cur.atSym("(")) ++pd;
      else if (cur.atSym(")") && pd > 0) --pd;
      wToks.push_back(cur.take());
    }
    const ExprId w = lowerExpressionSlice(program.queries[qid - 1], wToks, {}, {}, 1);
    program.queries[qid - 1].where = w;
  }
  if (cur.eatWord("RETURNING")) {
    std::vector<TokenSlice> rToks;
    while (!cur.eof()) rToks.push_back(cur.take());
    auto ret = lowerProjectionList(program.queries[qid - 1], rToks, {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerDelete(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // DELETE
  cur.eatWord("FROM");
  const QueryId qid = allocateQuery(StatementKind::Delete,
                                    {startTok.range.begin, tokens.back().range.end});
  const std::size_t targetIdx = addTableRef(qid, cur, {}, {}, 0, /*allowAlias=*/true);
  auto &q = program.queries[qid - 1];
  q.target = q.tables[targetIdx];
  q.targetTable = targetIdx;
  ModelRelation leaf;
  leaf.table = targetIdx;
  q.relations.push_back(std::move(leaf));
  q.from = 1;

  if (cur.eatWord("WHERE")) {
    std::vector<TokenSlice> wToks;
    int pd = 0;
    while (!cur.eof()) {
      if (pd == 0 && cur.atWord("RETURNING")) break;
      if (cur.atSym("(")) ++pd;
      else if (cur.atSym(")") && pd > 0) --pd;
      wToks.push_back(cur.take());
    }
    const ExprId w = lowerExpressionSlice(program.queries[qid - 1], wToks, {}, {}, 1);
    program.queries[qid - 1].where = w;
  }
  if (cur.eatWord("RETURNING")) {
    std::vector<TokenSlice> rToks;
    while (!cur.eof()) rToks.push_back(cur.take());
    auto ret = lowerProjectionList(program.queries[qid - 1], rToks, {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerCreateTable(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take(); // CREATE
  bool temp = false;
  if (cur.eatWord("TEMP") || cur.eatWord("TEMPORARY")) temp = true;
  if (!cur.eatWord("TABLE")) return std::nullopt;

  bool ifNotExists = false;
  if (cur.atWord("IF") && cur.atWord("NOT", 1) && cur.atWord("EXISTS", 2)) {
    cur.take();
    cur.take();
    cur.take();
    ifNotExists = true;
  }

  SourceRange nameRange{};
  auto tblName = parseQualifiedName(cur, nameRange);
  if (tblName.empty()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Create,
                                    {startTok.range.begin, tokens.back().range.end});
  auto &q = program.queries[qid - 1];
  ModelDdl ddl;
  ddl.object = ObjectKind::Table;
  ddl.name = std::move(tblName);
  ddl.ifNotExists = ifNotExists;
  ddl.temporary = temp;

  if (cur.atSym("(")) {
    const auto bodyToks = extractBalancedParens(cur);
    for (const auto &item : splitTopLevelCommas(bodyToks)) {
      if (item.empty()) continue;
      TokenCursor cc{item, 0};
      if (cc.atWord("PRIMARY") || cc.atWord("UNIQUE") || cc.atWord("FOREIGN") ||
          cc.atWord("CONSTRAINT") || cc.atWord("CHECK")) {
        BasicConstraint<std::string, std::vector<std::string>> con;
        con.origin = {item.front().range.begin, item.back().range.end};
        if (cc.eatWord("CONSTRAINT") && isIdentToken(cc.peek())) {
          con.name = stripIdentQuotes(cc.take().text);
        }
        if (cc.eatWord("PRIMARY")) {
          cc.eatWord("KEY");
          con.kind = ConstraintKind::PrimaryKey;
        } else if (cc.eatWord("UNIQUE")) {
          con.kind = ConstraintKind::Unique;
        } else if (cc.eatWord("FOREIGN")) {
          cc.eatWord("KEY");
          con.kind = ConstraintKind::ForeignKey;
        } else {
          con.kind = ConstraintKind::Check;
        }
        if (cc.atSym("(")) {
          const auto cols = extractBalancedParens(cc);
          for (const auto &cPart : splitTopLevelCommas(cols)) {
            if (!cPart.empty() && isIdentToken(cPart.front())) {
              con.columns.push_back(stripIdentQuotes(cPart.front().text));
            }
          }
        }
        ddl.constraints.push_back(std::move(con));
        continue;
      }
      if (!isIdentToken(cc.peek())) continue;
      BasicColumnSpec<std::string, std::vector<std::string>> col;
      col.origin = {item.front().range.begin, item.back().range.end};
      col.name = stripIdentQuotes(cc.take().text);
      if (auto spec = parseTypeSpec(cc)) {
        col.type = *spec;
      }
      while (!cc.eof()) {
        if (cc.atWord("NOT") && cc.atWord("NULL", 1)) {
          cc.take();
          cc.take();
          col.nullable = false;
        } else if (cc.eatWord("NULL")) {
          col.nullable = true;
        } else if (cc.atWord("PRIMARY") && cc.atWord("KEY", 1)) {
          cc.take();
          cc.take();
          BasicConstraint<std::string, std::vector<std::string>> pk;
          pk.kind = ConstraintKind::PrimaryKey;
          pk.origin = col.origin;
          col.constraints.push_back(std::move(pk));
        } else if (cc.eatWord("UNIQUE")) {
          BasicConstraint<std::string, std::vector<std::string>> uq;
          uq.kind = ConstraintKind::Unique;
          uq.origin = col.origin;
          col.constraints.push_back(std::move(uq));
        } else {
          cc.take();
        }
      }
      ddl.definitions.push_back(std::move(col));
    }
  }
  q.ddl = std::move(ddl);
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerTransaction(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const auto startTok = cur.take();
  ModelTransaction tx;
  if (eqUpper(startTok.text, "BEGIN") || eqUpper(startTok.text, "START")) {
    tx.action = TransactionAction::Begin;
  } else if (eqUpper(startTok.text, "COMMIT")) {
    tx.action = TransactionAction::Commit;
  } else if (eqUpper(startTok.text, "SAVEPOINT")) {
    tx.action = TransactionAction::Savepoint;
    if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
  } else if (eqUpper(startTok.text, "RELEASE")) {
    tx.action = TransactionAction::Release;
    cur.eatWord("SAVEPOINT");
    if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
  } else if (eqUpper(startTok.text, "ROLLBACK")) {
    cur.eatWord("TRANSACTION");
    cur.eatWord("WORK");
    if (cur.eatWord("TO")) {
      cur.eatWord("SAVEPOINT");
      tx.action = TransactionAction::RollbackTo;
      if (isIdentToken(cur.peek())) tx.name = stripIdentQuotes(cur.take().text);
    } else {
      tx.action = TransactionAction::Rollback;
    }
  } else {
    return std::nullopt;
  }
  const QueryId qid = allocateQuery(StatementKind::Transaction,
                                    {startTok.range.begin, tokens.back().range.end});
  program.queries[qid - 1].transaction = std::move(tx);
  bindingOrder.push_back(qid);
  return qid;
}

bool hasUnsupportedClauseTokens(const std::vector<TokenSlice> &tokens) {
  if (tokens.empty() || tokens.front().kind != TokenKind::Word) return true;
  const std::string_view head = tokens.front().text;
  const bool isSelect = eqUpper(head, "SELECT") || eqUpper(head, "WITH");
  const bool isInsert = eqUpper(head, "INSERT");
  const bool isUpdate = eqUpper(head, "UPDATE");
  const bool isDelete = eqUpper(head, "DELETE");
  const bool isCreate = eqUpper(head, "CREATE");
  const bool isDrop = eqUpper(head, "DROP");
  const bool isTruncate = eqUpper(head, "TRUNCATE");
  const bool isAlter = eqUpper(head, "ALTER");
  bool isCreateView = false;
  if (isCreate) {
    for (std::size_t k = 1; k < std::min<std::size_t>(tokens.size(), 6); ++k) {
      if (tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "VIEW")) {
        isCreateView = true;
        break;
      }
      if (tokens[k].kind == TokenKind::Word &&
          (eqUpper(tokens[k].text, "TABLE") || eqUpper(tokens[k].text, "INDEX") ||
           eqUpper(tokens[k].text, "SCHEMA") || eqUpper(tokens[k].text, "DATABASE"))) {
        break;
      }
    }
  }

  // Conservative rejection of unmodeled dialect extensions so compile()/QueryGraph
  // fall back 100% faithfully to the full parser instead of dropping semantics.
  int parenDepth = 0;
  bool overPending = false;
  int overParenDepth = -1;
  bool sawValuesOrSet = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
      if (overPending && overParenDepth < 0) {
        overParenDepth = parenDepth;
        overPending = false;
      }
      continue;
    }
    if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth == overParenDepth) overParenDepth = -1;
      if (parenDepth > 0) --parenDepth;
      continue;
    }
    if (t.kind != TokenKind::Word) continue;
    const std::string_view w = t.text;

    if (eqUpper(w, "OVER")) { overPending = true; continue; }
    if (overParenDepth >= 0 && parenDepth >= overParenDepth &&
        (eqUpper(w, "ROWS") || eqUpper(w, "RANGE") || eqUpper(w, "GROUPS"))) {
      return true;
    }
    if (eqUpper(w, "FOR") || eqUpper(w, "LOCK") || eqUpper(w, "LATERAL") ||
        eqUpper(w, "QUALIFY") || eqUpper(w, "PREWHERE") || eqUpper(w, "WINDOW") ||
        eqUpper(w, "ROLLUP") || eqUpper(w, "CUBE") || eqUpper(w, "GROUPING") ||
        eqUpper(w, "FILTER") || eqUpper(w, "WITHIN") || eqUpper(w, "TOP") ||
        eqUpper(w, "TABLESAMPLE") || eqUpper(w, "SAMPLE") || eqUpper(w, "PIVOT") ||
        eqUpper(w, "UNPIVOT") || eqUpper(w, "MATCH_RECOGNIZE") || eqUpper(w, "CONNECT") ||
        eqUpper(w, "PRIOR") || eqUpper(w, "CONFLICT") || eqUpper(w, "DUPLICATE") ||
        eqUpper(w, "IGNORE") || (!isCreateView && eqUpper(w, "REPLACE")) || eqUpper(w, "MERGE") ||
        eqUpper(w, "OUTFILE") || eqUpper(w, "DUMPFILE") || eqUpper(w, "COLLATE") ||
        eqUpper(w, "ESCAPE") || eqUpper(w, "SIMILAR") || eqUpper(w, "REGEX") ||
        eqUpper(w, "REGEXP") || eqUpper(w, "RLIKE") || eqUpper(w, "INTERVAL") ||
        eqUpper(w, "EXTRACT") || eqUpper(w, "SUBSTRING") || eqUpper(w, "TRIM") ||
        eqUpper(w, "OVERLAY") || eqUpper(w, "POSITION") || eqUpper(w, "JSON_TABLE") ||
        eqUpper(w, "UNNEST") || eqUpper(w, "GENERATED") || eqUpper(w, "AUTO_INCREMENT") ||
        eqUpper(w, "IDENTITY") || eqUpper(w, "REFERENCES") || eqUpper(w, "FOREIGN")) {
      return true;
    }
    if (eqUpper(w, "AT") && i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
        eqUpper(tokens[i + 1].text, "TIME")) {
      return true;
    }
    if (eqUpper(w, "DISTINCT") && i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
        eqUpper(tokens[i + 1].text, "ON")) {
      return true;
    }
    if (isSelect && eqUpper(w, "INTO")) return true;
    if (isInsert && (eqUpper(w, "VALUES") || eqUpper(w, "SET"))) sawValuesOrSet = true;
    if (isInsert && sawValuesOrSet && eqUpper(w, "ON")) return true;
    if (isInsert && eqUpper(w, "DEFAULT") && i + 1 < tokens.size() &&
        tokens[i + 1].kind == TokenKind::Word && eqUpper(tokens[i + 1].text, "VALUES")) {
      return true;
    }
    if (isUpdate && parenDepth == 0 && eqUpper(w, "FROM")) return true;
    if (isDelete && parenDepth == 0 && eqUpper(w, "USING")) return true;
    if (isCreate && !isCreateView && (eqUpper(w, "CHECK") || eqUpper(w, "LIKE"))) return true;
    if (isCreate && !isCreateView && parenDepth == 0 && eqUpper(w, "AS")) return true;
    if (isCreate && !isCreateView && parenDepth == 0 && eqUpper(w, "DEFAULT")) return true;
    if ((isDrop || isTruncate || isCreate || isAlter) &&
        (eqUpper(w, "CONCURRENTLY") || eqUpper(w, "PURGE") || eqUpper(w, "ONLY"))) {
      return true;
    }
  }
  return false;
}

std::optional<QueryId> ModelLoweringCtx::lowerStatementTokens(const std::vector<TokenSlice> &tokens) {
  if (tokens.empty() || tokens.front().kind != TokenKind::Word) return std::nullopt;
  if (hasUnsupportedClauseTokens(tokens)) return std::nullopt;
  const std::string_view head = tokens.front().text;
  if (eqUpper(head, "SELECT") || eqUpper(head, "WITH")) {
    return lowerSelectOrWith(tokens, {}, {}, 0);
  }
  if (eqUpper(head, "INSERT")) return lowerInsert(tokens);
  if (eqUpper(head, "UPDATE")) return lowerUpdate(tokens);
  if (eqUpper(head, "DELETE")) return lowerDelete(tokens);
  if (eqUpper(head, "CREATE")) return lowerCreateDdl(tokens);
  if (eqUpper(head, "DROP")) return lowerDrop(tokens);
  if (eqUpper(head, "TRUNCATE")) return lowerTruncate(tokens);
  if (eqUpper(head, "ALTER")) return lowerAlterTable(tokens);
  if (eqUpper(head, "BEGIN") || eqUpper(head, "START") || eqUpper(head, "COMMIT") ||
      eqUpper(head, "ROLLBACK") || eqUpper(head, "SAVEPOINT") || eqUpper(head, "RELEASE")) {
    return lowerTransaction(tokens);
  }
  return std::nullopt;
}

void appendTokensFromGreen(const cst::GreenNode &node,
                           std::size_t &off,
                           std::vector<Token> &out,
                           std::size_t depth = 0) {
  if (depth > 128) return;
  auto emitTrivia = [&](const std::vector<cst::GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind == cst::SyntaxKind::LineCommentTrivia ||
          tr.kind == cst::SyntaxKind::BlockCommentTrivia) {
        out.push_back({TokenKind::Comment, {off, off + tr.text.size()}, tr.text});
      }
      off += tr.text.size();
    }
  };
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
      if (!tk) continue;
      emitTrivia(tk->leadingTrivia);
      if (tk->kind != cst::SyntaxKind::EndOfFile && !tk->text.empty()) {
        out.push_back({tk->tokenKind,
                       {off, off + tk->text.size()},
                       tk->value.empty() ? tk->text : tk->value});
        off += tk->text.size();
      }
      emitTrivia(tk->trailingTrivia);
    } else if (const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
      appendTokensFromGreen(*sub, off, out, depth + 1);
    }
  }
}

} // namespace cst_model_detail

void populateCompilationFromGreen(const cst::GreenNode &green, Compilation &comp) {
  comp.tokens.clear();
  std::size_t off = 0;
  appendTokensFromGreen(green, off, comp.tokens);
  comp.tokens.push_back({TokenKind::End, {off, off}, ""});

  comp.statements.clear();
  comp.statements.reserve(comp.model.roots.size());
  for (const QueryId qid : comp.model.roots) {
    if (qid >= 1 && qid <= comp.model.queries.size()) {
      SelectStatement st;
      st.kind = comp.model.queries[qid - 1].kind;
      st.range = comp.model.queries[qid - 1].origin;
      comp.statements.push_back(std::move(st));
    }
  }
}

CstModelLoweringResult lowerCstToModel(const cst::GreenNode &root,
                                       std::string_view source,
                                       Dialect dialect,
                                       const CatalogSnapshot *catalog,
                                       NameResolutionContext names,
                                       LanguageOptions options) {
  (void)options;
  CstModelLoweringResult out;
  out.program.sourceDialect = dialect;
  out.program.sourceExtension = options.extension;
  names.dialect = dialect;

  ModelLoweringCtx ctx(out.program, out.bindingOrder, out.diagnostics, dialect, catalog, names);
  bool allSupported = true;
  std::size_t stmtCount = 0;
  auto lowerOneStmt = [&](cst::StatementRef stmt) {
    std::vector<TokenSlice> toks;
    collectTokens(stmt, toks);
    if (toks.empty()) return;
    ++stmtCount;
    collectMissingDiagnostics(stmt, out.diagnostics);
    if (auto rootId = ctx.lowerStatementTokens(toks)) {
      out.program.roots.push_back(*rootId);
    } else {
      allSupported = false;
    }
  };
  if (root.kind == cst::SyntaxKind::Statement) {
    lowerOneStmt(cst::StatementRef(cst::SyntaxRef::root(&root, source)));
  } else {
    const auto script = cst::ScriptRef::root(&root, source);
    for (const auto stmt : script.statements()) {
      lowerOneStmt(stmt);
    }
  }
  out.supported = (stmtCount > 0) && allSupported;
  return out;
}

CstModelLoweringResult lowerSqlCstToModel(Dialect dialect,
                                          std::string_view source,
                                          const CatalogSnapshot *catalog,
                                          NameResolutionContext names,
                                          LanguageOptions options) {
  const auto parsed = cst::parseSqlCst(dialect, source, options, /*cache=*/nullptr,
                                       /*preferMainParserEvents=*/false);
  if (!parsed.green) {
    CstModelLoweringResult empty;
    empty.program.sourceDialect = dialect;
    empty.diagnostics = parsed.diagnostics;
    return empty;
  }
  auto res = lowerCstToModel(*parsed.green, source, dialect, catalog, std::move(names), options);
  res.diagnostics.insert(res.diagnostics.begin(),
                         parsed.diagnostics.begin(),
                         parsed.diagnostics.end());
  return res;
}

std::unique_ptr<Compilation> compileCstDirectToAnalyzedModel(Dialect dialect,
                                                             std::string source,
                                                             LanguageOptions options,
                                                             const CatalogSnapshot *catalog,
                                                             NameResolutionContext names) {
  const auto parsed = cst::parseSqlCst(dialect, source, options, /*cache=*/nullptr,
                                       /*preferMainParserEvents=*/false);
  if (parsed.green && parsed.diagnostics.empty()) {
    return compileCstDirectFromGreen(dialect, std::move(source), *parsed.green, options, catalog,
                                     std::move(names));
  }
  names.dialect = dialect;
  auto comp = std::make_unique<Compilation>(dialect, std::move(source), options, "<cst-direct>");
  comp->names = names;
  comp->diagnostics = parsed.diagnostics;
  comp->syntaxValid = false;
  return comp;
}

std::unique_ptr<Compilation> compileCstDirectFromGreen(Dialect dialect,
                                                       std::string source,
                                                       const cst::GreenNode &green,
                                                       LanguageOptions options,
                                                       const CatalogSnapshot *catalog,
                                                       NameResolutionContext names) {
  names.dialect = dialect;
  auto comp = std::make_unique<Compilation>(dialect, std::move(source), options, "<cst-direct>");
  comp->names = names;
  auto lowered = lowerCstToModel(green, comp->source.text(), dialect, catalog, names, options);
  comp->model = std::move(lowered.program);
  comp->diagnostics = std::move(lowered.diagnostics);
  comp->syntaxValid = lowered.supported && comp->diagnostics.empty();
  if (comp->syntaxValid) {
    populateCompilationFromGreen(green, *comp);
    inferSqlTypes(*comp, lowered.bindingOrder, 0, 0);
    validateModelSemantics(*comp, lowered.bindingOrder);
  }
  return comp;
}

} // namespace quesail::sql::compiler
