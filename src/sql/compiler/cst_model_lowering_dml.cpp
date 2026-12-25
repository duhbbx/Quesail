// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include <algorithm>

namespace quesail::sql::compiler::cst_model_detail {

std::optional<QueryId> ModelLoweringCtx::lowerInsertRef(cst::InsertClauseRef ins, SourceRange origin) {
  const auto kids = directChildren(ins);
  if (kids.empty()) return std::nullopt;
  std::size_t idx = 0;
  if (isWordRef(kids[idx], "INSERT")) ++idx;
  if (idx < kids.size() && isWordRef(kids[idx], "INTO")) ++idx;
  if (idx >= kids.size()) return std::nullopt;

  const QueryId qid = allocateQuery(StatementKind::Insert, origin);
  const std::size_t targetIdx = addTableRefFromCst(qid, kids[idx++], {}, {}, {}, 0);
  {
    auto &q = program.queries[qid - 1];
    q.target = q.tables[targetIdx];
    q.targetTable = targetIdx;
  }

  if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::InsertColumnList) {
    for (const auto colTok : kids[idx++].children()) {
      std::string colName;
      if (extractSingleIdent(colTok, colName)) {
        program.queries[qid - 1].columns.push_back(std::move(colName));
      }
    }
  }

  if (idx + 1 < kids.size() && isWordRef(kids[idx], "DEFAULT") &&
      isWordRef(kids[idx + 1], "VALUES")) {
    program.queries[qid - 1].insertSource = InsertSource::DefaultValues;
    idx += 2;
  } else if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::ValuesClause) {
    program.queries[qid - 1].insertSource = InsertSource::Values;
    const auto vals = cst::ValuesClauseRef(kids[idx++]);
    for (const auto rowGroup : vals.rowGroups()) {
      std::vector<ExprId> row;
      for (const auto cell : rowGroup.children()) {
        if (isSkippableRef(cell) || isSymRef(cell, "(") ||
            isSymRef(cell, ")") || isSymRef(cell, ",")) {
          continue;
        }
        if (const ExprId cid = lowerExprRef(qid, cell, {}, {}, 1)) {
          row.push_back(cid);
        }
      }
      if (row.empty()) return std::nullopt;
      program.queries[qid - 1].rows.push_back(std::move(row));
    }
  } else {
    std::vector<cst::SyntaxRef> queryClauses;
    while (idx < kids.size() && kids[idx].kind() != cst::SyntaxKind::ReturningClause &&
           !isWordRef(kids[idx], "ON")) {
      if (kids[idx].isNode()) queryClauses.push_back(kids[idx]);
      ++idx;
    }
    if (!queryClauses.empty()) {
      const SourceRange qr = {shiftedRange(queryClauses.front()).begin,
                              shiftedRange(queryClauses.back()).end};
      const QueryId srcId = lowerSelectOrWithClauses(queryClauses, qr, {}, {}, 1);
      program.queries[qid - 1].insertSource = InsertSource::Query;
      program.queries[qid - 1].source = srcId;
    }
  }

  lowerInsertConflictsRef(qid, kids, idx);

  if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::ReturningClause) {
    const auto retClause = cst::ReturningClauseRef(kids[idx]);
    auto ret = lowerSelectItemListRef(qid, retClause.firstChildOfKind(cst::SyntaxKind::SelectItemList), {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerUpdateRef(cst::UpdateClauseRef upd, SourceRange origin) {
  const auto kids = directChildren(upd);
  if (kids.empty()) return std::nullopt;
  std::size_t idx = 0;
  if (isWordRef(kids[idx], "UPDATE")) ++idx;
  if (idx >= kids.size()) return std::nullopt;

  const auto tblNode = kids[idx++];
  cst::SyntaxRef aliasTok;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "AS") && isIdentRef(kids[idx + 1])) {
    aliasTok = kids[idx + 1];
    idx += 2;
  } else if (idx < kids.size() && isTableAliasCandidate(kids[idx])) {
    aliasTok = kids[idx++];
  }

  const QueryId qid = allocateQuery(StatementKind::Update, origin);
  const std::size_t targetIdx = addTableRefFromCst(qid, tblNode, aliasTok, {}, {}, 0);
  {
    auto &q = program.queries[qid - 1];
    q.target = q.tables[targetIdx];
    q.targetTable = targetIdx;
    ModelRelation leaf;
    leaf.table = targetIdx;
    q.relations.push_back(std::move(leaf));
    q.from = 1;
  }

  // Optional UPDATE ... FROM ... [JOIN ...] sources so SET/WHERE bind source aliases.
  for (const auto c : kids) {
    if (c.kind() == cst::SyntaxKind::FromClause) {
      appendFromClauseRef(qid, cst::FromClauseRef(c), {}, {}, 0);
    } else if (c.kind() == cst::SyntaxKind::JoinClause) {
      appendJoinClauseRef(qid, cst::JoinClauseRef(c), {}, {}, 0);
    }
  }

  if (auto setClause = upd.setClause()) {
    for (const auto asgnRef : setClause->assignments()) {
      const auto aKids = directChildren(asgnRef);
      if (aKids.size() < 3 || !isSymRef(aKids[1], "=")) continue;
      ModelExpression targetExpr;
      targetExpr.kind = ModelExprKind::Name;
      if (auto qn = aKids[0].as<cst::QualifiedNameRef>()) {
        std::vector<bool> quoted;
        bool star = false;
        readQualifiedNameRef(*qn, targetExpr.name, quoted, star);
        targetExpr.nameQuoted = std::move(quoted);
      } else if (isIdentRef(aKids[0])) {
        targetExpr.name.push_back(stripIdentQuotes(aKids[0].text()));
      }
      if (targetExpr.name.empty()) continue;
      targetExpr.value = targetExpr.name.back();
      targetExpr.origin = shiftedRange(aKids[0]);
      bindColumnName(program.queries[qid - 1], targetExpr, {});
      const ExprId tid = addExpr(qid, std::move(targetExpr));
      const ExprId vid = lowerExprRef(qid, aKids[2], {}, {}, 1);
      if (vid) {
        Assignment asgn;
        asgn.targets.push_back(tid);
        asgn.value = vid;
        program.queries[qid - 1].assignments.push_back(std::move(asgn));
      }
    }
  }

  if (program.queries[qid - 1].assignments.empty()) return std::nullopt;
  if (auto wc = upd.whereClause()) {
    for (const auto c : directChildren(*wc)) {
      if (isWordRef(c, "WHERE")) continue;
      const ExprId w = lowerExprRef(qid, c, {}, {}, 1);
      program.queries[qid - 1].where = w;
      break;
    }
  }
  if (auto rc = upd.returningClause()) {
    auto ret = lowerSelectItemListRef(qid, rc->firstChildOfKind(cst::SyntaxKind::SelectItemList), {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerDeleteRef(cst::DeleteClauseRef del, SourceRange origin) {
  const auto kids = directChildren(del);
  if (kids.empty()) return std::nullopt;
  const auto fromClause = del.firstChildOfKind(cst::SyntaxKind::FromClause);
  if (!fromClause) return std::nullopt;
  const auto fKids = directChildren(fromClause);
  std::size_t fIdx = 0;
  if (fIdx < fKids.size() && isWordRef(fKids[fIdx], "FROM")) ++fIdx;
  if (fIdx >= fKids.size()) return std::nullopt;

  const auto tblNode = fKids[fIdx++];
  cst::SyntaxRef aliasTok;
  if (fIdx + 1 < fKids.size() && isWordRef(fKids[fIdx], "AS") && isIdentRef(fKids[fIdx + 1])) {
    aliasTok = fKids[fIdx + 1];
  } else if (fIdx < fKids.size() && isTableAliasCandidate(fKids[fIdx])) {
    aliasTok = fKids[fIdx];
  }

  const QueryId qid = allocateQuery(StatementKind::Delete, origin);
  const std::size_t targetIdx = addTableRefFromCst(qid, tblNode, aliasTok, {}, {}, 0);
  {
    auto &q = program.queries[qid - 1];
    q.target = q.tables[targetIdx];
    q.targetTable = targetIdx;
    ModelRelation leaf;
    leaf.table = targetIdx;
    q.relations.push_back(std::move(leaf));
    q.from = 1;
  }

  // Optional DELETE ... USING ... [JOIN ...] sources so WHERE binds source aliases.
  for (std::size_t i = 0; i < kids.size(); ++i) {
    if (isWordRef(kids[i], "USING")) {
      ++i;
      while (i < kids.size() && kids[i].kind() != cst::SyntaxKind::WhereClause &&
             kids[i].kind() != cst::SyntaxKind::ReturningClause &&
             kids[i].kind() != cst::SyntaxKind::JoinClause) {
        if (isSymRef(kids[i], ",")) { ++i; continue; }
        const auto usingTblNode = kids[i++];
        cst::SyntaxRef usingAliasTok;
        if (i + 1 < kids.size() && isWordRef(kids[i], "AS") && isIdentRef(kids[i + 1])) {
          usingAliasTok = kids[i + 1];
          i += 2;
        } else if (i < kids.size() && isTableAliasCandidate(kids[i])) {
          usingAliasTok = kids[i++];
        }
        const std::size_t tblIdx = addTableRefFromCst(qid, usingTblNode, usingAliasTok, {}, {}, 1);
        auto &qm = program.queries[qid - 1];
        ModelRelation rhsLeaf;
        rhsLeaf.table = tblIdx;
        rhsLeaf.join = JoinKind::Cross;
        qm.relations.push_back(std::move(rhsLeaf));
        const RelationId rhsRel = static_cast<RelationId>(qm.relations.size());
        ModelRelation joinRel;
        joinRel.left = qm.from;
        joinRel.right = rhsRel;
        joinRel.table = tblIdx;
        joinRel.join = JoinKind::Cross;
        joinRel.comma = true;
        qm.relations.push_back(std::move(joinRel));
        qm.from = static_cast<RelationId>(qm.relations.size());
      }
      while (i < kids.size() && kids[i].kind() == cst::SyntaxKind::JoinClause) {
        appendJoinClauseRef(qid, cst::JoinClauseRef(kids[i++]), {}, {}, 0);
      }
      break;
    }
  }

  if (auto wc = del.whereClause()) {
    for (const auto c : directChildren(*wc)) {
      if (isWordRef(c, "WHERE")) continue;
      const ExprId w = lowerExprRef(qid, c, {}, {}, 1);
      program.queries[qid - 1].where = w;
      break;
    }
  }
  if (auto rc = del.returningClause()) {
    auto ret = lowerSelectItemListRef(qid, rc->firstChildOfKind(cst::SyntaxKind::SelectItemList), {}, {}, 1);
    program.queries[qid - 1].returning = std::move(ret);
  }
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerMergeRef(cst::MergeClauseRef mrg, SourceRange origin) {
  const auto kids = directChildren(mrg);
  if (kids.empty()) return std::nullopt;
  std::size_t idx = 0;
  if (isWordRef(kids[idx], "MERGE")) ++idx;
  if (idx < kids.size() && isWordRef(kids[idx], "INTO")) ++idx;
  if (idx >= kids.size()) return std::nullopt;

  const auto tgtNode = kids[idx++];
  cst::SyntaxRef tgtAlias;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "AS") && isIdentRef(kids[idx + 1])) {
    tgtAlias = kids[idx + 1];
    idx += 2;
  } else if (idx < kids.size() && !isWordRef(kids[idx], "USING") && isTableAliasCandidate(kids[idx])) {
    tgtAlias = kids[idx++];
  }
  if (idx >= kids.size() || !isWordRef(kids[idx], "USING")) return std::nullopt;
  ++idx;
  if (idx >= kids.size()) return std::nullopt;

  const auto srcNode = kids[idx++];
  cst::SyntaxRef srcAlias;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "AS") && isIdentRef(kids[idx + 1])) {
    srcAlias = kids[idx + 1];
    idx += 2;
  } else if (idx < kids.size() && !isWordRef(kids[idx], "ON") && isTableAliasCandidate(kids[idx])) {
    srcAlias = kids[idx++];
  }

  const QueryId qid = allocateQuery(StatementKind::Merge, origin);
  const std::size_t tgtIdx = addTableRefFromCst(qid, tgtNode, tgtAlias, {}, {}, 0);
  const std::size_t srcIdx = addTableRefFromCst(qid, srcNode, srcAlias, {}, {}, 0);
  {
    auto &q = program.queries[qid - 1];
    q.target = q.tables[tgtIdx];
    q.targetTable = tgtIdx;
    ModelRelation leaf;
    leaf.table = srcIdx;
    leaf.join = JoinKind::First;
    q.relations.push_back(std::move(leaf));
    q.from = 1;
  }

  if (idx < kids.size() && isWordRef(kids[idx], "ON")) {
    ++idx;
    if (idx < kids.size()) {
      const ExprId onExpr = lowerExprRef(qid, kids[idx++], {}, {}, 1);
      program.queries[qid - 1].mergeOn = onExpr;
    }
  }

  while (idx < kids.size() && isWordRef(kids[idx], "WHEN")) {
    ModelMergeClause clause;
    clause.origin = shiftedRange(kids[idx++]);
    if (idx < kids.size() && isWordRef(kids[idx], "NOT")) {
      ++idx;
      if (idx < kids.size() && isWordRef(kids[idx], "MATCHED")) ++idx;
      clause.match = MergeMatch::NotMatchedTarget;
      if (idx < kids.size() && isWordRef(kids[idx], "BY")) return std::nullopt;
    } else if (idx < kids.size() && isWordRef(kids[idx], "MATCHED")) {
      ++idx;
      clause.match = MergeMatch::Matched;
    } else {
      return std::nullopt;
    }
    if (idx < kids.size() && isWordRef(kids[idx], "AND")) {
      ++idx;
      if (idx < kids.size()) {
        clause.condition = lowerExprRef(qid, kids[idx++], {}, {}, 1);
      }
    }
    if (idx >= kids.size() || !isWordRef(kids[idx], "THEN")) return std::nullopt;
    ++idx;
    if (idx >= kids.size()) return std::nullopt;

    if (isWordRef(kids[idx], "UPDATE")) {
      ++idx;
      clause.action = MergeAction::Update;
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::SetClause) {
        const auto setRef = cst::SetClauseRef(kids[idx++]);
        for (const auto asgnRef : setRef.assignments()) {
          const auto aKids = directChildren(asgnRef);
          if (aKids.size() < 3 || !isSymRef(aKids[1], "=")) continue;
          ModelExpression targetExpr;
          targetExpr.kind = ModelExprKind::Name;
          if (auto qn = aKids[0].as<cst::QualifiedNameRef>()) {
            std::vector<bool> quoted;
            bool star = false;
            readQualifiedNameRef(*qn, targetExpr.name, quoted, star);
            targetExpr.nameQuoted = std::move(quoted);
          } else if (isIdentRef(aKids[0])) {
            targetExpr.name.push_back(stripIdentQuotes(aKids[0].text()));
          }
          if (targetExpr.name.empty()) continue;
          targetExpr.value = targetExpr.name.back();
          targetExpr.origin = shiftedRange(aKids[0]);
          bindColumnName(program.queries[qid - 1], targetExpr, {});
          const ExprId tid = addExpr(qid, std::move(targetExpr));
          const ExprId vid = lowerExprRef(qid, aKids[2], {}, {}, 1);
          if (vid) {
            Assignment asgn;
            asgn.targets.push_back(tid);
            asgn.value = vid;
            clause.assignments.push_back(std::move(asgn));
          }
        }
      }
    } else if (isWordRef(kids[idx], "DELETE")) {
      ++idx;
      clause.action = MergeAction::Delete;
    } else if (isWordRef(kids[idx], "INSERT")) {
      ++idx;
      clause.action = MergeAction::Insert;
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::InsertColumnList) {
        for (const auto colTok : kids[idx++].children()) {
          std::string colName;
          if (extractSingleIdent(colTok, colName)) {
            clause.columns.push_back(std::move(colName));
          }
        }
      }
      if (idx + 1 < kids.size() && isWordRef(kids[idx], "DEFAULT") &&
          isWordRef(kids[idx + 1], "VALUES")) {
        return std::nullopt;
      }
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::ValuesClause) {
        const auto vals = cst::ValuesClauseRef(kids[idx++]);
        for (const auto rowGroup : vals.rowGroups()) {
          for (const auto cell : rowGroup.children()) {
            if (isSkippableRef(cell) || isSymRef(cell, "(") ||
                isSymRef(cell, ")") || isSymRef(cell, ",")) {
              continue;
            }
            if (const ExprId cid = lowerExprRef(qid, cell, {}, {}, 1)) {
              clause.values.push_back(cid);
            }
          }
          break;
        }
      }
    } else if (isWordRef(kids[idx], "DO")) {
      ++idx;
      if (idx < kids.size() && isWordRef(kids[idx], "NOTHING")) ++idx;
      clause.action = MergeAction::Nothing;
    } else {
      return std::nullopt;
    }
    if (idx > 0) clause.origin.end = shiftedRange(kids[idx - 1]).end;
    program.queries[qid - 1].mergeClauses.push_back(std::move(clause));
  }

  if (program.queries[qid - 1].mergeClauses.empty() || hadUnsupportedFeature) return std::nullopt;
  bindingOrder.push_back(qid);
  return qid;
}

std::optional<QueryId> ModelLoweringCtx::lowerValuesQueryRef(cst::StatementRef stmt, SourceRange origin) {
  const auto st = syntaxDialectTraits(dialect);
  if (!st.supportsValuesQuery) return std::nullopt;
  const auto valsRef = stmt.firstChildOfKind(cst::SyntaxKind::ValuesClause);
  if (!valsRef) return std::nullopt;
  const auto vals = cst::ValuesClauseRef(valsRef);

  const QueryId qid = allocateQuery(StatementKind::Select, origin);
  auto &q = program.queries[qid - 1];
  q.valuesQuery = true;
  std::size_t width = 0;
  for (const auto rowGroup : vals.rowGroups()) {
    std::vector<ExprId> row;
    for (const auto cell : rowGroup.children()) {
      if (isSkippableRef(cell) || isSymRef(cell, "(") ||
          isSymRef(cell, ")") || isSymRef(cell, ",")) continue;
      const ExprId cid = lowerExprRef(qid, cell, {}, {}, 1);
      if (!cid) { hadUnsupportedFeature = true; return std::nullopt; }
      row.push_back(cid);
    }
    if (row.empty()) { hadUnsupportedFeature = true; return std::nullopt; }
    if (width == 0) width = row.size();
    else if (row.size() != width) { hadUnsupportedFeature = true; return std::nullopt; }
    program.queries[qid - 1].rows.push_back(std::move(row));
  }
  if (program.queries[qid - 1].rows.empty() || width == 0) {
    hadUnsupportedFeature = true;
    return std::nullopt;
  }

  TableDefinition def;
  def.name = "__values_result";
  auto &qm = program.queries[qid - 1];
  for (std::size_t i = 0; i < width; ++i) {
    std::string colName = (st.isH2 ? "C" : "column") + std::to_string(i + 1);
    if (st.isMySql) colName = "column_" + std::to_string(i);
    def.columns.push_back({colName, ValueType::Unknown});
    ModelExpression col;
    col.kind = ModelExprKind::Name;
    col.origin = origin;
    col.name = {colName};
    col.binding = ColumnBinding{0, i, qid};
    qm.projections.push_back({ExprId(qm.expressions.size()), colName});
    qm.expressions.push_back(std::move(col));
  }
  ModelTable pseudo;
  pseudo.name = {def.name};
  pseudo.pseudo = true;
  pseudo.definition = std::make_shared<const TableDefinition>(std::move(def));
  qm.tables.push_back(std::move(pseudo));
  ModelRelation leaf;
  qm.relations.push_back(std::move(leaf));
  qm.from = 1;

  for (const auto ch : stmt.children()) {
    if (ch.kind() == cst::SyntaxKind::OrderByClause) {
      qm.orderBy = lowerOrderByClauseRef(qid, cst::OrderByClauseRef(ch), {}, {}, 1);
    } else if (ch.kind() == cst::SyntaxKind::LimitClause) {
      const auto kids = directChildren(ch);
      std::size_t idx = 0;
      if (idx < kids.size() && isWordRef(kids[idx], "LIMIT")) {
        ++idx;
        if (idx < kids.size()) {
          qm.limit = lowerExprRef(qid, kids[idx++], {}, {}, 1);
          qm.limitSyntax = LimitSyntax::LimitOffset;
        }
        if (idx + 1 < kids.size() && isWordRef(kids[idx], "OFFSET")) {
          qm.offset = lowerExprRef(qid, kids[idx + 1], {}, {}, 1);
        }
      }
    }
  }
  bindingOrder.push_back(qid);
  return qid;
}

void ModelLoweringCtx::lowerGroupByAndWindowRef(QueryId qid,
                                                cst::GroupByClauseRef groupClause,
                                                cst::WindowClauseRef windowClause,
                                                const CteMap &ctes,
                                                const std::vector<ScopeFrame> &outerFrames,
                                                int depth) {
  // GROUP BY (including ROLLUP / CUBE / GROUPING SETS)
  if (groupClause) {
    const auto kids = directChildren(groupClause);
    std::size_t idx = 0;
    if (idx < kids.size() && isWordRef(kids[idx], "GROUP")) ++idx;
    if (idx < kids.size() && isWordRef(kids[idx], "BY")) ++idx;
    if (idx < kids.size() && (isWordRef(kids[idx], "ALL") || isWordRef(kids[idx], "DISTINCT"))) {
      program.queries[qid - 1].groupQuantifier = GroupingSetQuantifier{
          isWordRef(kids[idx], "DISTINCT") ? GroupingQuantifier::Distinct : GroupingQuantifier::All,
          shiftedRange(kids[idx])};
      ++idx;
    }
    bool advanced = false;
    std::vector<std::vector<ExprId>> sets;
    while (idx < kids.size()) {
      if (isSymRef(kids[idx], ",")) { ++idx; continue; }
      if (idx + 2 < kids.size() && isWordRef(kids[idx], "GROUPING") &&
          isWordRef(kids[idx + 1], "SETS") &&
          kids[idx + 2].kind() == cst::SyntaxKind::ParenthesizedGroup) {
        advanced = true;
        for (const auto item : kids[idx + 2].children()) {
          if (isSkippableRef(item) || isSymRef(item, "(") ||
              isSymRef(item, ")") || isSymRef(item, ",")) continue;
          std::vector<ExprId> g;
          if (item.kind() == cst::SyntaxKind::ParenthesizedGroup) {
            for (const auto inner : item.children()) {
              if (isSkippableRef(inner) || isSymRef(inner, "(") ||
                  isSymRef(inner, ")") || isSymRef(inner, ",")) continue;
              if (const ExprId eid = lowerExprRef(qid, inner, ctes, outerFrames, depth + 1)) g.push_back(eid);
            }
          } else if (const ExprId eid = lowerExprRef(qid, item, ctes, outerFrames, depth + 1)) {
            g.push_back(eid);
          }
          if (sets.size() >= 64) { hadUnsupportedFeature = true; break; }
          sets.push_back(std::move(g));
        }
        idx += 3;
        continue;
      }
      if (auto fn = kids[idx].as<cst::FunctionCallRef>()) {
        const auto fnKids = directChildren(*fn);
        std::string fnName;
        if (!fnKids.empty()) {
          if (auto qn = fnKids[0].as<cst::QualifiedNameRef>()) {
            std::vector<std::string> parts;
            std::vector<bool> quoted;
            bool star = false;
            readQualifiedNameRef(*qn, parts, quoted, star);
            if (parts.size() == 1 && !quoted.front()) fnName = upperCopy(parts.front());
          } else if (isIdentRef(fnKids[0])) {
            fnName = upperCopy(fnKids[0].text());
          }
        }
        if (fnName == "ROLLUP" || fnName == "CUBE") {
          const bool isCube = (fnName == "CUBE");
          advanced = true;
          std::vector<ExprId> units;
          if (auto al = fn->argumentList()) {
            for (const auto a : directChildren(al)) {
              if (isSymRef(a, "(") || isSymRef(a, ")") || isSymRef(a, ",")) continue;
              if (const ExprId eid = lowerExprRef(qid, a, ctes, outerFrames, depth + 1)) units.push_back(eid);
            }
          }
          if (isCube) {
            sets = {{}};
            for (ExprId u : units) {
              const std::size_t n = sets.size();
              if (n * 2 > 64) { hadUnsupportedFeature = true; break; }
              for (std::size_t s = 0; s < n; ++s) {
                auto copy = sets[s];
                copy.push_back(u);
                sets.push_back(std::move(copy));
              }
            }
          } else {
            std::vector<ExprId> all = units;
            sets.push_back(all);
            while (!all.empty()) { all.pop_back(); sets.push_back(all); }
          }
          ++idx;
          continue;
        }
      }
      if (const ExprId gid = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
        program.queries[qid - 1].groupBy.push_back(gid);
      }
    }
    if (advanced) {
      auto &gb = program.queries[qid - 1].groupBy;
      for (const auto &set : sets)
        for (const ExprId id : set)
          if (std::find(gb.begin(), gb.end(), id) == gb.end()) gb.push_back(id);
      program.queries[qid - 1].groupingSets = std::move(sets);
    }
  }

  // Named WINDOW w AS (...)
  if (windowClause) {
    const auto kids = directChildren(windowClause);
    std::size_t idx = 0;
    if (idx < kids.size() && isWordRef(kids[idx], "WINDOW")) ++idx;
    while (idx < kids.size()) {
      if (isSymRef(kids[idx], ",")) { ++idx; continue; }
      if (!isIdentRef(kids[idx])) break;
      ModelStatement::NamedWindow nw;
      nw.name = stripIdentQuotes(kids[idx].text());
      nw.origin = shiftedRange(kids[idx++]);
      if (idx < kids.size() && isWordRef(kids[idx], "AS")) ++idx;
      if (idx < kids.size() && isSymRef(kids[idx], "(")) {
        SmallRefVec<16> body;
        ++idx;
        int pd = 1;
        while (idx < kids.size() && pd > 0) {
          if (isSymRef(kids[idx], "(")) ++pd;
          else if (isSymRef(kids[idx], ")")) { if (--pd == 0) { ++idx; break; } }
          body.push_back(kids[idx++]);
        }
        parseWindowSpecFromKids(body, 0, nw.specification, nw.keys, qid, ctes, outerFrames, depth + 1);
      }
      program.queries[qid - 1].namedWindows.push_back(std::move(nw));
    }
    auto &qm = program.queries[qid - 1];
    for (auto &expr : qm.expressions) {
      if (expr.kind != ModelExprKind::Window) continue;
      if (!expr.ext || !expr.ext->windowSource || !expr.ext->windowSource->bare) continue;
      const auto &refName = expr.ext->windowSource->reference;
      for (const auto &nw : qm.namedWindows) {
        if (eqUpper(nw.name, upperCopy(refName))) {
          const ExprId base = expr.operands.empty() ? 0 : expr.operands.front();
          expr.extraMut().window = nw.specification;
          expr.operands.clear();
          if (base) expr.operands.push_back(base);
          expr.operands.insert(expr.operands.end(), nw.keys.begin(), nw.keys.end());
          break;
        }
      }
    }
  }
}

} // namespace quesail::sql::compiler::cst_model_detail
