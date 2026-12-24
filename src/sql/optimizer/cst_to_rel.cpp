// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_to_rel_internal.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using namespace cst_rel_detail;
using compiler::CatalogSnapshot;
using compiler::Dialect;
using compiler::JoinKind;
using compiler::LanguageOptions;
using compiler::ModelSelect;
using compiler::ModelTable;
using compiler::NameResolutionContext;
using compiler::SetKind;
using compiler::SourceRange;
using compiler::StatementKind;
using compiler::TokenKind;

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
  for (const auto child : ref.children()) collectTokens(child, out, depth + 1);
}

void collectMissingDiagnostics(cst::SyntaxRef ref, std::vector<std::string> &diags,
                               std::size_t depth = 0) {
  if (!ref || depth > 96 || diags.size() >= 32) return;
  if (ref.isMissing()) {
    diags.push_back("missing syntax at byte " + std::to_string(ref.offset()));
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) collectMissingDiagnostics(child, diags, depth + 1);
  }
}

struct CteEntry {
  std::string name;
  RelId root = 0;
  std::vector<ColumnRef> outputs;
};

using CteMap = std::unordered_map<std::string, CteEntry>;

struct ParsedTableRef {
  bool isSubquery = false;
  std::vector<TokenSlice> subqueryTokens;
  std::vector<std::string> parts;
  std::string alias;
  SourceRange origin{};
};

bool parseTableRef(TokenCursor &cur, ParsedTableRef &out) {
  if (cur.eof()) return false;
  if (cur.atSym("(")) {
    const SourceRange startR = cur.peek().range;
    out.subqueryTokens = extractBalancedParens(cur);
    out.isSubquery = true;
    out.origin = startR;
  } else if (isIdentToken(cur.peek())) {
    const auto first = cur.take();
    out.origin = first.range;
    out.parts.push_back(stripIdentQuotes(first.text));
    while (cur.eatSym(".")) {
      if (!isIdentToken(cur.peek())) break;
      const auto part = cur.take();
      out.parts.push_back(stripIdentQuotes(part.text));
      out.origin.end = part.range.end;
    }
  } else {
    return false;
  }
  if (cur.eatWord("AS") && isIdentToken(cur.peek())) {
    out.alias = stripIdentQuotes(cur.take().text);
  } else if (!cur.eof() && isIdentToken(cur.peek())) {
    const std::string_view w = cur.peek().text;
    if (!isClauseBoundaryWord(w) && !isJoinStarterWord(w) &&
        !eqUpper(w, "ON") && !eqUpper(w, "USING") && !eqUpper(w, "OUTER") &&
        !eqUpper(w, "SET")) {
      out.alias = stripIdentQuotes(cur.take().text);
    }
  }
  return true;
}

JoinKind consumeJoinKind(TokenCursor &cur) {
  JoinKind kind = JoinKind::Inner;
  while (!cur.eof() && cur.peek().kind == TokenKind::Word) {
    const std::string_view w = cur.peek().text;
    if (eqUpper(w, "INNER")) { kind = JoinKind::Inner; cur.take(); }
    else if (eqUpper(w, "LEFT")) { kind = JoinKind::Left; cur.take(); }
    else if (eqUpper(w, "RIGHT")) { kind = JoinKind::Right; cur.take(); }
    else if (eqUpper(w, "FULL")) { kind = JoinKind::Full; cur.take(); }
    else if (eqUpper(w, "CROSS")) { kind = JoinKind::Cross; cur.take(); }
    else if (eqUpper(w, "OUTER") || eqUpper(w, "NATURAL")) { cur.take(); }
    else break;
  }
  cur.eatWord("JOIN");
  return kind;
}

RelId appendRel(LogicalPlan &plan, RelNode node) {
  plan.nodes.push_back(std::move(node));
  return static_cast<RelId>(plan.nodes.size() - 1);
}

bool parseUint64(std::string_view s, double &out) noexcept {
  if (s.empty()) return false;
  std::uint64_t val = 0;
  const auto res = std::from_chars(s.data(), s.data() + s.size(), val);
  if (res.ec != std::errc{} || res.ptr != s.data() + s.size()) return false;
  out = static_cast<double>(val);
  return true;
}

struct QueryLoweringCtx {
  LogicalPlan &plan;
  ModelSelect &queryModel;
  std::vector<std::string> &scanTables;
  Dialect dialect;
  const CatalogSnapshot *catalog;
  CteMap ctes;

  RelId lowerQueryTokens(const std::vector<TokenSlice> &tokens, int depth);
  RelId lowerSingleSelectTokens(const std::vector<TokenSlice> &tokens, int depth);
  RelId createSourceRel(ScopeBindings &scope, const ParsedTableRef &tbl, int depth);
};

RelId QueryLoweringCtx::createSourceRel(ScopeBindings &scope,
                                        const ParsedTableRef &tbl,
                                        int depth) {
  if (tbl.isSubquery && depth < 16) {
    const RelId subRoot = lowerQueryTokens(tbl.subqueryTokens, depth + 1);
    const std::size_t tableIdx = queryModel.tables.size();
    ModelTable mt;
    mt.alias = tbl.alias;
    mt.sourceNameOrigin = tbl.origin;
    queryModel.tables.push_back(std::move(mt));

    TableInfo info;
    info.index = tableIdx;
    info.alias = tbl.alias;
    info.outputBase = scope.columns.size();
    scope.tables.push_back(info);

    RelNode sub;
    sub.kind = RelKind::Subquery;
    sub.query = 1;
    if (subRoot) {
      sub.inputs = {subRoot};
      for (const auto &col : plan.nodes[subRoot].outputs) {
        const std::size_t ord = scope.addColumn(tableIdx, col.name);
        sub.outputs.push_back(scope.columns[ord]);
      }
    }
    sub.origin = tbl.origin;
    return appendRel(plan, std::move(sub));
  }

  if (tbl.parts.size() == 1) {
    const auto cteIt = ctes.find(upperCopy(tbl.parts.front()));
    if (cteIt != ctes.end()) {
      const std::size_t tableIdx = queryModel.tables.size();
      ModelTable mt;
      mt.name = tbl.parts;
      mt.alias = tbl.alias;
      mt.sourceNameOrigin = tbl.origin;
      queryModel.tables.push_back(std::move(mt));

      TableInfo info;
      info.index = tableIdx;
      info.tableName = cteIt->second.name;
      info.alias = tbl.alias;
      info.outputBase = scope.columns.size();
      scope.tables.push_back(info);

      RelNode sub;
      sub.kind = RelKind::Subquery;
      sub.query = 1;
      sub.inputs = {cteIt->second.root};
      sub.origin = tbl.origin;
      for (const auto &col : cteIt->second.outputs) {
        const std::size_t ord = scope.addColumn(tableIdx, col.name);
        sub.outputs.push_back(scope.columns[ord]);
      }
      return appendRel(plan, std::move(sub));
    }
  }

  const std::size_t tableIdx = queryModel.tables.size();
  ModelTable mt;
  mt.name = tbl.parts;
  mt.alias = tbl.alias;
  mt.sourceNameOrigin = tbl.origin;

  std::shared_ptr<const compiler::TableDefinition> catalogDef;
  if (catalog && !tbl.parts.empty()) {
    NameResolutionContext names;
    names.dialect = dialect;
    if (auto found = catalog->findTable(names, tbl.parts)) {
      catalogDef = std::make_shared<compiler::TableDefinition>(*found);
      mt.definition = catalogDef;
    }
  }
  queryModel.tables.push_back(std::move(mt));
  if (!tbl.parts.empty()) scanTables.push_back(tbl.parts.back());

  TableInfo info;
  info.index = tableIdx;
  info.tableName = tbl.parts.empty() ? std::string{} : tbl.parts.back();
  info.alias = tbl.alias;
  info.outputBase = scope.columns.size();
  info.hasCatalogSchema = (catalogDef != nullptr);
  scope.tables.push_back(info);

  RelNode scan;
  scan.kind = RelKind::Scan;
  scan.query = 1;
  scan.table = tableIdx;
  scan.origin = tbl.origin;
  if (catalogDef) {
    for (const auto &col : catalogDef->columns) {
      const std::size_t ord = scope.addColumn(tableIdx, col.name);
      scan.outputs.push_back(scope.columns[ord]);
    }
  }
  return appendRel(plan, std::move(scan));
}

void parseTrailingOrderLimit(const std::vector<TokenSlice> &orderTokens,
                             const std::vector<TokenSlice> &limitTokens,
                             LogicalPlan &plan,
                             CstExprLowerer &exprLowerer,
                             RelId &currentRoot) {
  if (!orderTokens.empty()) {
    std::size_t start = 0;
    if (start < orderTokens.size() && orderTokens[start].kind == TokenKind::Word &&
        eqUpper(orderTokens[start].text, "ORDER")) ++start;
    if (start < orderTokens.size() && orderTokens[start].kind == TokenKind::Word &&
        eqUpper(orderTokens[start].text, "BY")) ++start;
    RelNode sort;
    sort.kind = RelKind::Sort;
    sort.query = 1;
    sort.inputs = {currentRoot};
    sort.outputs = plan.nodes[currentRoot].outputs;
    sort.origin = {orderTokens.front().range.begin, orderTokens.back().range.end};
    for (const auto &item : splitTopLevelCommas(orderTokens, start)) {
      if (item.empty()) continue;
      std::size_t end = item.size();
      bool desc = false;
      std::string nulls;
      if (end >= 2 && item[end - 2].kind == TokenKind::Word &&
          eqUpper(item[end - 2].text, "NULLS") && item[end - 1].kind == TokenKind::Word &&
          (eqUpper(item[end - 1].text, "FIRST") || eqUpper(item[end - 1].text, "LAST"))) {
        nulls = upperCopy(item[end - 1].text);
        end -= 2;
      }
      if (end >= 1 && item[end - 1].kind == TokenKind::Word) {
        if (eqUpper(item[end - 1].text, "DESC")) { desc = true; --end; }
        else if (eqUpper(item[end - 1].text, "ASC")) { desc = false; --end; }
      }
      std::vector<TokenSlice> exprSlice(item.begin(),
                                        item.begin() + static_cast<std::ptrdiff_t>(end));
      TokenCursor oCur{exprSlice, 0};
      if (const RexId kid = exprLowerer.parseExpression(oCur, 0)) {
        sort.rexKeys.push_back(kid);
        sort.descending.push_back(desc);
        sort.nullOrdering.push_back(std::move(nulls));
      }
    }
    if (!sort.rexKeys.empty()) currentRoot = appendRel(plan, std::move(sort));
  }

  if (!limitTokens.empty()) {
    TokenCursor cur{limitTokens, 0};
    std::optional<double> limitVal;
    std::optional<double> offsetVal;
    RexId limitRex = 0;

    if (cur.eatWord("LIMIT")) {
      double firstNum = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, firstNum)) {
        const auto nt = cur.take();
        if (cur.eatSym(",")) {
          double secondNum = 0;
          if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
              parseUint64(cur.peek().text, secondNum)) {
            const auto ct = cur.take();
            offsetVal = firstNum;
            limitVal = secondNum;
            RexNode ln;
            ln.kind = RexKind::Int64;
            ln.intValue = static_cast<std::int64_t>(secondNum);
            ln.origin = ct.range;
            ln.nullable = false;
            limitRex = plan.rex.add(std::move(ln));
          }
        } else {
          limitVal = firstNum;
          RexNode ln;
          ln.kind = RexKind::Int64;
          ln.intValue = static_cast<std::int64_t>(firstNum);
          ln.origin = nt.range;
          ln.nullable = false;
          limitRex = plan.rex.add(std::move(ln));
        }
      }
      if (cur.eatWord("OFFSET")) {
        double offNum = 0;
        if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
            parseUint64(cur.peek().text, offNum)) {
          cur.take();
          offsetVal = offNum;
        }
      }
    } else if (cur.eatWord("OFFSET")) {
      double offNum = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, offNum)) {
        cur.take();
        offsetVal = offNum;
      }
    } else if (cur.eatWord("FETCH")) {
      cur.eatWord("FIRST");
      cur.eatWord("NEXT");
      double nVal = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, nVal)) {
        const auto nt = cur.take();
        limitVal = nVal;
        RexNode ln;
        ln.kind = RexKind::Int64;
        ln.intValue = static_cast<std::int64_t>(nVal);
        ln.origin = nt.range;
        ln.nullable = false;
        limitRex = plan.rex.add(std::move(ln));
      }
    }

    if (limitVal || offsetVal) {
      RelNode lim;
      lim.kind = RelKind::Limit;
      lim.query = 1;
      lim.inputs = {currentRoot};
      lim.outputs = plan.nodes[currentRoot].outputs;
      lim.rowLimit = limitVal;
      lim.rowOffset = offsetVal ? offsetVal : std::optional<double>{0};
      lim.origin = {limitTokens.front().range.begin, limitTokens.back().range.end};
      if (limitRex) lim.rexKeys.push_back(limitRex);
      currentRoot = appendRel(plan, std::move(lim));
    }
  }
}

RelId QueryLoweringCtx::lowerSingleSelectTokens(const std::vector<TokenSlice> &tokens,
                                                int depth) {
  if (tokens.empty() || depth > 16) return 0;

  std::vector<TokenSlice> selectToks, fromToks, whereToks, groupToks, havingToks,
      orderToks, limitToks;
  enum class Clause { None, Select, From, Where, Group, Having, Order, Limit };
  Clause active = Clause::None;
  int parenDepth = 0;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
    } else if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth > 0) --parenDepth;
    } else if (parenDepth == 0 && t.kind == TokenKind::Word) {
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

  ScopeBindings scope;
  CstExprLowerer exprLowerer(plan.rex, scope);
  RelId currentRoot = 0;

  // FROM & JOIN
  if (!fromToks.empty()) {
    TokenCursor cur{fromToks, 0};
    ParsedTableRef baseTbl;
    if (parseTableRef(cur, baseTbl)) {
      currentRoot = createSourceRel(scope, baseTbl, depth);
    }
    while (!cur.eof()) {
      if (cur.eatSym(",")) {
        ParsedTableRef nextTbl;
        if (!parseTableRef(cur, nextTbl)) break;
        const RelId rhs = createSourceRel(scope, nextTbl, depth);
        RelNode join;
        join.kind = RelKind::Join;
        join.query = 1;
        join.join = JoinKind::Cross;
        join.inputs = {currentRoot, rhs};
        join.outputs = scope.columns;
        join.origin = nextTbl.origin;
        currentRoot = appendRel(plan, std::move(join));
      } else if (cur.peek().kind == TokenKind::Word && isJoinStarterWord(cur.peek().text)) {
        const JoinKind jk = consumeJoinKind(cur);
        ParsedTableRef rhsTbl;
        if (!parseTableRef(cur, rhsTbl)) break;
        const RelId rhs = createSourceRel(scope, rhsTbl, depth);
        std::vector<RexId> joinPreds;
        if (cur.eatWord("ON")) {
          std::vector<TokenSlice> onTokens;
          int pd = 0;
          while (!cur.eof()) {
            if (pd == 0 && cur.peek().kind == TokenKind::Word &&
                (isJoinStarterWord(cur.peek().text) || isClauseBoundaryWord(cur.peek().text)))
              break;
            if (pd == 0 && cur.atSym(",")) break;
            if (cur.atSym("(")) ++pd;
            else if (cur.atSym(")") && pd > 0) --pd;
            onTokens.push_back(cur.take());
          }
          joinPreds = exprLowerer.parseConjuncts(onTokens);
        }
        RelNode join;
        join.kind = RelKind::Join;
        join.query = 1;
        join.join = jk;
        join.inputs = {currentRoot, rhs};
        join.rexPredicates = std::move(joinPreds);
        join.outputs = scope.columns;
        join.origin = rhsTbl.origin;
        currentRoot = appendRel(plan, std::move(join));
      } else {
        cur.take();
      }
    }
  }

  if (!currentRoot) {
    RelNode values;
    values.kind = RelKind::Values;
    values.query = 1;
    values.valueCount = 1;
    if (!tokens.empty()) values.origin = {tokens.front().range.begin, tokens.back().range.end};
    currentRoot = appendRel(plan, std::move(values));
  }

  // WHERE -> Filter
  if (!whereToks.empty()) {
    auto preds = exprLowerer.parseConjuncts(whereToks);
    if (!preds.empty()) {
      RelNode filter;
      filter.kind = RelKind::Filter;
      filter.query = 1;
      filter.inputs = {currentRoot};
      filter.rexPredicates = std::move(preds);
      filter.outputs = scope.columns;
      filter.origin = {whereToks.front().range.begin, whereToks.back().range.end};
      currentRoot = appendRel(plan, std::move(filter));
    }
  }

  // SELECT items (parsed early to detect aggregates, windows, DISTINCT)
  bool selectDistinct = false;
  std::vector<RexId> projExprs;
  std::vector<ColumnRef> projOutputs;
  if (!selectToks.empty()) {
    std::size_t start = 0;
    if (start < selectToks.size() && selectToks[start].kind == TokenKind::Word &&
        eqUpper(selectToks[start].text, "DISTINCT")) {
      selectDistinct = true;
      ++start;
    } else if (start < selectToks.size() && selectToks[start].kind == TokenKind::Word &&
               eqUpper(selectToks[start].text, "ALL")) {
      ++start;
    }
    const auto items = splitTopLevelCommas(selectToks, start);
    for (std::size_t i = 0; i < items.size(); ++i) {
      const auto &item = items[i];
      if (item.empty()) continue;
      std::string alias;
      std::size_t exprEnd = item.size();
      if (item.size() >= 3 && item[item.size() - 2].kind == TokenKind::Word &&
          eqUpper(item[item.size() - 2].text, "AS") && isIdentToken(item.back())) {
        alias = stripIdentQuotes(item.back().text);
        exprEnd = item.size() - 2;
      } else if (item.size() >= 2 && isIdentToken(item.back()) &&
                 !eqUpper(item.back().text, "NULL") && !eqUpper(item.back().text, "TRUE") &&
                 !eqUpper(item.back().text, "FALSE") && !eqUpper(item.back().text, "END")) {
        const auto &prev = item[item.size() - 2];
        const bool prevCanEndExpr =
            isIdentToken(prev) || prev.kind == TokenKind::Number ||
            prev.kind == TokenKind::String ||
            (prev.kind == TokenKind::Symbol && prev.text == ")");
        if (prevCanEndExpr) {
          alias = stripIdentQuotes(item.back().text);
          exprEnd = item.size() - 1;
        }
      }
      std::vector<TokenSlice> exprTokens(item.begin(),
                                         item.begin() + static_cast<std::ptrdiff_t>(exprEnd));
      TokenCursor eCur{exprTokens, 0};
      const RexId eid = exprLowerer.parseExpression(eCur, 0);
      if (!eid) continue;
      projExprs.push_back(eid);
      if (!alias.empty()) {
        projOutputs.push_back({1, std::size_t(-1), std::move(alias)});
      } else {
        const auto &rn = plan.rex.get(eid);
        if (rn.kind == RexKind::InputRef && rn.column) projOutputs.push_back(*rn.column);
        else projOutputs.push_back({1, std::size_t(-1), "expr_" + std::to_string(i)});
      }
    }
  }

  // GROUP BY & HAVING
  std::vector<RexId> groupKeys;
  if (!groupToks.empty()) {
    for (const auto &item : splitTopLevelCommas(groupToks, 0)) {
      TokenCursor gCur{item, 0};
      if (const RexId gid = exprLowerer.parseExpression(gCur, 0)) groupKeys.push_back(gid);
    }
  }
  std::vector<RexId> havingPreds;
  if (!havingToks.empty()) havingPreds = exprLowerer.parseConjuncts(havingToks);

  if (!groupKeys.empty() || exprLowerer.sawAggregate || !havingPreds.empty()) {
    RelNode agg;
    agg.kind = RelKind::Aggregate;
    agg.query = 1;
    agg.inputs = {currentRoot};
    agg.rexKeys = std::move(groupKeys);
    agg.outputs = scope.columns;
    agg.origin = {tokens.front().range.begin, tokens.back().range.end};
    currentRoot = appendRel(plan, std::move(agg));
  }
  if (!havingPreds.empty()) {
    RelNode having;
    having.kind = RelKind::Filter;
    having.query = 1;
    having.inputs = {currentRoot};
    having.rexPredicates = std::move(havingPreds);
    having.outputs = scope.columns;
    having.origin = {havingToks.front().range.begin, havingToks.back().range.end};
    currentRoot = appendRel(plan, std::move(having));
  }

  // Window functions -> RelKind::Window
  if (exprLowerer.sawWindow) {
    RelNode win;
    win.kind = RelKind::Window;
    win.query = 1;
    win.inputs = {currentRoot};
    win.outputs = scope.columns;
    win.windowGroups = std::move(exprLowerer.windowGroups);
    win.origin = {tokens.front().range.begin, tokens.back().range.end};
    currentRoot = appendRel(plan, std::move(win));
  }

  // SELECT -> Project
  RelNode proj;
  proj.kind = RelKind::Project;
  proj.query = 1;
  proj.inputs = {currentRoot};
  proj.rexKeys = projExprs;
  proj.outputs = projOutputs;
  proj.distinct = selectDistinct;
  if (!selectToks.empty()) {
    proj.origin = {selectToks.front().range.begin, selectToks.back().range.end};
  }
  currentRoot = appendRel(plan, std::move(proj));

  if (selectDistinct) {
    RelNode dist;
    dist.kind = RelKind::Aggregate;
    dist.query = 1;
    dist.distinct = true;
    dist.inputs = {currentRoot};
    dist.rexKeys = std::move(projExprs);
    dist.outputs = std::move(projOutputs);
    dist.origin = plan.nodes[currentRoot].origin;
    currentRoot = appendRel(plan, std::move(dist));
  }

  parseTrailingOrderLimit(orderToks, limitToks, plan, exprLowerer, currentRoot);
  return currentRoot;
}

RelId QueryLoweringCtx::lowerQueryTokens(const std::vector<TokenSlice> &tokens, int depth) {
  if (tokens.empty() || depth > 16) return 0;

  TokenCursor cur{tokens, 0};
  // Parse WITH [RECURSIVE] CTE definitions if present.
  if (cur.eatWord("WITH")) {
    cur.eatWord("RECURSIVE");
    while (!cur.eof()) {
      if (!isIdentToken(cur.peek())) break;
      const std::string cteName = stripIdentQuotes(cur.take().text);
      std::vector<std::string> colOverrides;
      if (cur.atSym("(")) {
        const auto colToks = extractBalancedParens(cur);
        for (const auto &cItem : splitTopLevelCommas(colToks, 0)) {
          if (!cItem.empty() && isIdentToken(cItem.front())) {
            colOverrides.push_back(stripIdentQuotes(cItem.front().text));
          }
        }
      }
      cur.eatWord("AS");
      cur.eatWord("MATERIALIZED");
      if (cur.atWord("NOT") && cur.atWord("MATERIALIZED", 1)) {
        cur.take();
        cur.take();
      }
      if (!cur.atSym("(")) break;
      const auto cteBodyToks = extractBalancedParens(cur);
      const RelId cteRoot = lowerQueryTokens(cteBodyToks, depth + 1);
      if (cteRoot) {
        CteEntry entry;
        entry.name = cteName;
        entry.root = cteRoot;
        entry.outputs = plan.nodes[cteRoot].outputs;
        for (std::size_t i = 0; i < colOverrides.size() && i < entry.outputs.size(); ++i) {
          entry.outputs[i].name = colOverrides[i];
        }
        ctes[upperCopy(cteName)] = std::move(entry);
      }
      if (!cur.eatSym(",")) break;
    }
  }

  std::vector<TokenSlice> bodyToks(tokens.begin() + static_cast<std::ptrdiff_t>(cur.pos),
                                   tokens.end());
  if (bodyToks.empty()) return 0;

  // Split top-level set operations: UNION [ALL] / INTERSECT [ALL] / EXCEPT [ALL].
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
    return lowerSingleSelectTokens(branches.front(), depth);
  }

  // Peel trailing ORDER BY / LIMIT off the final set branch so they wrap SetOperation.
  std::vector<TokenSlice> tailOrder, tailLimit;
  auto &lastBranch = branches.back();
  std::size_t splitPos = lastBranch.size();
  int pd = 0;
  for (std::size_t i = 0; i < lastBranch.size(); ++i) {
    const auto &t = lastBranch[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++pd;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && pd > 0) --pd;
    else if (pd == 0 && t.kind == TokenKind::Word &&
             (eqUpper(t.text, "ORDER") || eqUpper(t.text, "LIMIT") || eqUpper(t.text, "FETCH"))) {
      splitPos = i;
      break;
    }
  }
  if (splitPos < lastBranch.size()) {
    bool inLimit = false;
    for (std::size_t i = splitPos; i < lastBranch.size(); ++i) {
      const auto &t = lastBranch[i];
      if (!inLimit && t.kind == TokenKind::Word &&
          (eqUpper(t.text, "LIMIT") || eqUpper(t.text, "OFFSET") || eqUpper(t.text, "FETCH"))) {
        inLimit = true;
      }
      if (inLimit) tailLimit.push_back(t);
      else tailOrder.push_back(t);
    }
    lastBranch.resize(splitPos);
  }

  RelId acc = lowerSingleSelectTokens(branches[0], depth + 1);
  for (std::size_t b = 1; b < branches.size(); ++b) {
    const RelId rhs = lowerSingleSelectTokens(branches[b], depth + 1);
    if (!acc || !rhs) continue;
    RelNode setNode;
    setNode.kind = RelKind::SetOperation;
    setNode.query = 1;
    setNode.setKind = setKinds[b - 1].first;
    setNode.distinct = !setKinds[b - 1].second;
    setNode.inputs = {acc, rhs};
    setNode.outputs = plan.nodes[acc].outputs;
    setNode.origin = {branches[b].front().range.begin, branches[b].back().range.end};
    acc = appendRel(plan, std::move(setNode));
  }

  ScopeBindings dummyScope;
  CstExprLowerer tailExpr(plan.rex, dummyScope);
  parseTrailingOrderLimit(tailOrder, tailLimit, plan, tailExpr, acc);
  return acc;
}

} // namespace

CstToRelResult lowerCstToRel(const cst::GreenNode &root,
                             std::string_view source,
                             Dialect dialect,
                             const CatalogSnapshot *catalog) {
  CstToRelResult result;
  result.plan.program.sourceDialect = dialect;
  result.plan.nodes.emplace_back(); // Reserve ID 0.

  ModelSelect q;
  q.id = 1;
  q.kind = StatementKind::Select;
  result.plan.program.queries.push_back(std::move(q));
  result.plan.program.roots = {1};

  const auto script = cst::ScriptRef::root(&root, source);
  std::optional<cst::StatementRef> targetStmt;
  for (const auto stmt : script.statements()) {
    std::vector<TokenSlice> peekToks;
    collectTokens(stmt, peekToks);
    if (!peekToks.empty() && peekToks.front().kind == TokenKind::Word &&
        (eqUpper(peekToks.front().text, "SELECT") || eqUpper(peekToks.front().text, "WITH"))) {
      targetStmt = stmt;
      break;
    }
    if (stmt.selectClause()) {
      targetStmt = stmt;
      break;
    }
  }
  if (!targetStmt) {
    result.diagnostics.push_back("no SELECT statement found in CST");
    return result;
  }

  collectMissingDiagnostics(*targetStmt, result.diagnostics);
  std::vector<TokenSlice> stmtTokens;
  collectTokens(*targetStmt, stmtTokens);

  QueryLoweringCtx ctx{
      result.plan,
      result.plan.program.queries[0],
      result.scanTables,
      dialect,
      catalog,
      {}};
  result.plan.root = ctx.lowerQueryTokens(stmtTokens, 0);
  result.loweredFromCst = (result.plan.root != 0);
  return result;
}

CstToRelResult lowerCstToRel(Dialect dialect,
                             std::string_view source,
                             const CatalogSnapshot *catalog,
                             LanguageOptions options) {
  const auto parsed = cst::parseSqlCst(dialect, source, options);
  if (!parsed.green) {
    CstToRelResult fail;
    fail.plan.program.sourceDialect = dialect;
    fail.diagnostics.push_back("failed to parse SQL CST");
    return fail;
  }
  return lowerCstToRel(*parsed.green, source, dialect, catalog);
}

} // namespace quesail::sql::optimizer
