// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"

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

} // namespace quesail::sql::compiler::cst_model_detail
