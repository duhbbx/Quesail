#include "quesail/sql/optimizer/ir_flat_render.hpp"
#include "ir_render_common.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"

namespace quesail::sql::optimizer {
namespace {

using ir_render_detail::emitPaginationSql;
using ir_render_detail::renderBoundRexSql;
using ir_render_detail::UnboundRexEnv;
using ir_render_detail::validIntBound;

std::string renderFromTable(const compiler::ModelTable &tbl,
                            const OptimizerDialectPolicy &policy) {
  if (tbl.name.empty()) return {};
  std::string out;
  for (std::size_t i = 0; i < tbl.name.size(); ++i) {
    if (i) out.push_back('.');
    out += policy.quoteIdentifier(tbl.name[i]);
  }
  if (!tbl.alias.empty()) {
    out += policy.supportsAsOnDerivedTable ? " AS " : " ";
    out += policy.quoteIdentifier(tbl.alias);
  }
  return out;
}

} // namespace

compiler::GeneratedSql renderFlatSingleBlockSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &) {
  using compiler::DiagnosticCode;
  auto decline = [&](const char *msg) -> compiler::GeneratedSql {
    return {{}, {{DiagnosticCode::UnsupportedSyntax, {}, msg}}};
  };

  const OptimizerDialectPolicy policy = optimizerDialectPolicy(target);
  if (!policy.supportsPlanSql)
    return decline("target dialect does not support Rel/Rex SQL emission");
  if (root == 0 || root >= plan.nodes.size() || plan.program.queries.size() != 1)
    return decline("flat IR emitter requires a single query block");

  const auto &q = plan.program.queries.front();
  if (q.kind != compiler::StatementKind::Select || q.selectInto || q.valuesQuery ||
      !q.ctes.empty() || !q.distinctOn.empty() || q.qualify || q.prewhere)
    return decline("query block shape requires full PlanRenderer");

  RelId cur = root;
  auto nodeAt = [&](RelId id) -> const RelNode & { return plan.nodes.at(id); };

  const RelNode *limitNode = nullptr;
  const RelNode *sortNode = nullptr;
  bool distinctSelect = false;
  const RelNode *projectNode = nullptr;
  const RelNode *havingNode = nullptr;
  const RelNode *aggNode = nullptr;
  const RelNode *whereNode = nullptr;
  const RelNode *joinNode = nullptr;
  std::vector<const RelNode *> scans;

  auto advanceSingle = [&](const RelNode &n) -> bool {
    if (n.inputs.size() != 1) return false;
    cur = n.inputs.front();
    return cur > 0 && cur < plan.nodes.size();
  };

  if (nodeAt(cur).kind == RelKind::Limit) {
    limitNode = &nodeAt(cur);
    if (limitNode->withTies || !limitNode->rowOffset ||
        !validIntBound(*limitNode->rowOffset) ||
        (limitNode->rowLimit && !validIntBound(*limitNode->rowLimit)) ||
        (!limitNode->rowLimit && !limitNode->keys.empty()))
      return decline("pagination requires bounded integer literals without ties");
    if (!advanceSingle(*limitNode)) return decline("invalid limit input");
  }
  if (nodeAt(cur).kind == RelKind::Sort) {
    sortNode = &nodeAt(cur);
    if (!advanceSingle(*sortNode)) return decline("invalid sort input");
  }
  if (nodeAt(cur).kind == RelKind::Aggregate && nodeAt(cur).distinct) {
    distinctSelect = true;
    if (!advanceSingle(nodeAt(cur))) return decline("invalid distinct input");
  }
  if (nodeAt(cur).kind == RelKind::Project || nodeAt(cur).kind == RelKind::Calc) {
    projectNode = &nodeAt(cur);
    if (projectNode->kind == RelKind::Calc &&
        (!projectNode->predicates.empty() || !projectNode->rexPredicates.empty()))
      whereNode = projectNode;
    if (!advanceSingle(*projectNode)) return decline("invalid project input");
  }
  if (nodeAt(cur).kind == RelKind::Filter) {
    const auto *f = &nodeAt(cur);
    if (!advanceSingle(*f)) return decline("invalid filter input");
    if (nodeAt(cur).kind == RelKind::Aggregate)
      havingNode = f;
    else
      whereNode = f;
  }
  if (nodeAt(cur).kind == RelKind::Aggregate && !nodeAt(cur).distinct) {
    aggNode = &nodeAt(cur);
    if (!aggNode->groupingSets.empty())
      return decline("GROUPING SETS uses full PlanRenderer");
    if (!advanceSingle(*aggNode)) return decline("invalid aggregate input");
  }
  if (nodeAt(cur).kind == RelKind::Filter) {
    if (whereNode) return decline("stacked filters require nested rendering");
    whereNode = &nodeAt(cur);
    if (!advanceSingle(*whereNode)) return decline("invalid where input");
  }
  if (nodeAt(cur).kind == RelKind::Join) {
    joinNode = &nodeAt(cur);
    if (joinNode->inputs.size() != 2 || joinNode->correlated || joinNode->scalar ||
        (joinNode->join != compiler::JoinKind::Inner &&
         joinNode->join != compiler::JoinKind::Left &&
         joinNode->join != compiler::JoinKind::Right &&
         joinNode->join != compiler::JoinKind::Full &&
         joinNode->join != compiler::JoinKind::Cross))
      return decline("join kind requires full PlanRenderer");
    const auto &l = nodeAt(joinNode->inputs[0]);
    const auto &r = nodeAt(joinNode->inputs[1]);
    if (l.kind != RelKind::Scan || r.kind != RelKind::Scan ||
        !l.inputs.empty() || !r.inputs.empty())
      return decline("nested join sources require full PlanRenderer");
    scans = {&l, &r};
  } else if (nodeAt(cur).kind == RelKind::Scan && nodeAt(cur).inputs.empty()) {
    scans = {&nodeAt(cur)};
  } else {
    return decline("unsupported operator chain for flat emission");
  }

  for (const auto *s : scans) {
    if (!s->table || *s->table >= q.tables.size())
      return decline("scan lacks table binding");
    const auto &tbl = q.tables[*s->table];
    if (tbl.name.empty() || tbl.query || tbl.rowMatch || tbl.pivot || tbl.unpivot ||
        tbl.jsonTable || tbl.inheritance != compiler::TableInheritance::Default ||
        !tbl.columnAliases.empty())
      return decline("table binding modifier requires full PlanRenderer");
  }

  const bool qualifyCols = (scans.size() > 1);
  UnboundRexEnv uenv;
  uenv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
  uenv.ctx.unknownAsFalse = true;

  auto renderBoundRex = [&](RexId rid, const std::vector<ColumnRef> &scopeOutputs) -> std::string {
    return renderBoundRexSql(plan, q, rid, scopeOutputs, policy, qualifyCols);
  };

  auto renderUnbound = [&](RexId rid) -> std::string {
    return uenv.renderUnbound(rid, policy);
  };

  // Emit FROM clause
  std::string fromSql = " FROM ";
  if (joinNode) {
    const auto &lt = q.tables[*scans[0]->table];
    const auto &rt = q.tables[*scans[1]->table];
    fromSql += renderFromTable(lt, policy);
    switch (joinNode->join) {
    case compiler::JoinKind::Cross: fromSql += " CROSS JOIN "; break;
    case compiler::JoinKind::Left: fromSql += " LEFT JOIN "; break;
    case compiler::JoinKind::Right: fromSql += " RIGHT JOIN "; break;
    case compiler::JoinKind::Full: fromSql += " FULL JOIN "; break;
    default: fromSql += " INNER JOIN "; break;
    }
    fromSql += renderFromTable(rt, policy);
    if (joinNode->join != compiler::JoinKind::Cross) {
      std::vector<std::string> onParts;
      if (q.catalogChecked && isFullySelfContainedRex(plan.rex, joinNode->rexPredicates)) {
        std::vector<ColumnRef> combined = scans[0]->outputs;
        combined.insert(combined.end(), scans[1]->outputs.begin(), scans[1]->outputs.end());
        for (const RexId rid : joinNode->rexPredicates)
          onParts.push_back(renderBoundRex(rid, combined));
      } else {
        for (const auto &pref : joinNode->predicates) {
          const RexId r = uenv.lowerAst(plan, q, pref.expression, policy, true);
          if (!r) return decline("join ON expression unsupported in flat emitter");
          onParts.push_back(renderUnbound(r));
        }
      }
      if (onParts.empty())
        return decline("non-cross join requires ON condition");
      fromSql += " ON ";
      for (std::size_t i = 0; i < onParts.size(); ++i) {
        if (i) fromSql += " AND ";
        fromSql += onParts[i];
      }
    }
  } else {
    fromSql += renderFromTable(q.tables[*scans[0]->table], policy);
  }

  // Emit SELECT projection items
  std::vector<std::string> selectItems;
  std::vector<std::string> projExprOnly;
  const std::vector<ColumnRef> emptyCols;
  const auto &projInputCols = projectNode && projectNode->inputs.size() == 1
                                  ? nodeAt(projectNode->inputs[0]).outputs
                                  : emptyCols;

  for (std::size_t i = 0; i < q.projections.size(); ++i) {
    const auto &p = q.projections[i];
    if (!p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty())
      return decline("wildcard modifiers require full PlanRenderer");
    const auto &pe = q.expressions.at(p.expression);
    std::string exprSql;
    if (pe.kind == compiler::ExprKind::Star) {
      if (pe.name.size() >= 2)
        exprSql = policy.quoteIdentifier(pe.name[pe.name.size() - 2]) + ".*";
      else
        exprSql = "*";
      selectItems.push_back(exprSql);
      projExprOnly.push_back(exprSql);
      continue;
    }
    if (q.catalogChecked && projectNode &&
        i < projectNode->rexKeys.size() &&
        !plan.rex.containsModelRef(projectNode->rexKeys[i])) {
      exprSql = renderBoundRex(projectNode->rexKeys[i], projInputCols);
    } else {
      RexId r = uenv.lowerAst(plan, q, p.expression, policy, qualifyCols);
      if (!r) return decline("projection expression unsupported in flat emitter");
      r = simplifyCastAlgebra(uenv.arena, r, uenv.ctx);
      exprSql = renderUnbound(r);
    }
    if (exprSql.empty()) return decline("empty projection expression");
    projExprOnly.push_back(exprSql);
    if (!p.alias.empty())
      exprSql += " AS " + policy.quoteIdentifier(p.alias);
    selectItems.push_back(std::move(exprSql));
  }
  if (selectItems.empty())
    return decline("flat emitter requires non-empty SELECT list");

  // Emit WHERE clause
  std::string whereSql;
  if (whereNode && (!whereNode->rexPredicates.empty() || !whereNode->predicates.empty())) {
    const auto &wInputs = whereNode->inputs.size() == 1 ? nodeAt(whereNode->inputs[0]).outputs : emptyCols;
    std::vector<std::string> parts;
    if (q.catalogChecked && isFullySelfContainedRex(plan.rex, whereNode->rexPredicates)) {
      for (const RexId rid : whereNode->rexPredicates) {
        const auto &rn = plan.rex.get(rid);
        if (rn.kind == RexKind::Boolean && rn.boolValue) continue;
        parts.push_back(renderBoundRex(rid, wInputs));
      }
    } else {
      std::vector<RexId> rawTerms;
      for (const auto &pref : whereNode->predicates) {
        const RexId r = uenv.lowerAst(plan, q, pref.expression, policy, qualifyCols);
        if (!r) return decline("WHERE expression unsupported in flat emitter");
        uenv.arena.collectConjuncts(r, rawTerms);
      }
      const auto alg = simplifyConjunctsAlgebra(uenv.arena, rawTerms, uenv.ctx);
      if (alg.contradiction) {
        parts.push_back(policy.supportsBooleanLiterals ? "FALSE" : "1 = 0");
      } else if (!alg.tautology) {
        for (const RexId cid : alg.conjuncts) {
          const auto &cn = uenv.arena.get(cid);
          if (cn.kind == RexKind::Boolean && cn.boolValue) continue;
          parts.push_back(renderUnbound(cid));
        }
      }
    }
    if (!parts.empty()) {
      whereSql = " WHERE ";
      for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) whereSql += " AND ";
        whereSql += parts[i];
      }
    }
  }

  // Emit GROUP BY & HAVING clauses
  std::string groupSql;
  if (aggNode) {
    const auto &gInputs = aggNode->inputs.size() == 1 ? nodeAt(aggNode->inputs[0]).outputs : emptyCols;
    if (!aggNode->keys.empty()) {
      groupSql = " GROUP BY ";
      for (std::size_t i = 0; i < aggNode->keys.size(); ++i) {
        if (i) groupSql += ", ";
        std::string gSql;
        if (q.catalogChecked && i < aggNode->rexKeys.size() &&
            !plan.rex.containsModelRef(aggNode->rexKeys[i])) {
          gSql = renderBoundRex(aggNode->rexKeys[i], gInputs);
        } else {
          const RexId r = uenv.lowerAst(plan, q, aggNode->keys[i].expression, policy, qualifyCols);
          if (!r) return decline("GROUP BY key unsupported in flat emitter");
          gSql = renderUnbound(r);
        }
        groupSql += gSql;
      }
    }
  }

  std::string havingSql;
  if (havingNode) {
    const auto &hInputs = havingNode->inputs.size() == 1 ? nodeAt(havingNode->inputs[0]).outputs : emptyCols;
    std::vector<std::string> hParts;
    if (q.catalogChecked && isFullySelfContainedRex(plan.rex, havingNode->rexPredicates)) {
      for (const RexId rid : havingNode->rexPredicates)
        hParts.push_back(renderBoundRex(rid, hInputs));
    } else {
      for (const auto &pref : havingNode->predicates) {
        const RexId r = uenv.lowerAst(plan, q, pref.expression, policy, qualifyCols);
        if (!r) return decline("HAVING expression unsupported in flat emitter");
        hParts.push_back(renderUnbound(r));
      }
    }
    if (!hParts.empty()) {
      havingSql = " HAVING ";
      for (std::size_t i = 0; i < hParts.size(); ++i) {
        if (i) havingSql += " AND ";
        havingSql += hParts[i];
      }
    }
  }

  // Emit ORDER BY clause
  std::string orderSql;
  if (sortNode) {
    if (sortNode->keys.empty() || sortNode->keys.size() != sortNode->descending.size() ||
        sortNode->keys.size() != sortNode->nullOrdering.size())
      return decline("incomplete sort metadata");
    orderSql = " ORDER BY ";
    const auto &sInputs = sortNode->inputs.size() == 1 ? nodeAt(sortNode->inputs[0]).outputs : emptyCols;
    for (std::size_t i = 0; i < sortNode->keys.size(); ++i) {
      if (i) orderSql += ", ";
      std::string keySql;
      const auto &skExpr = q.expressions.at(sortNode->keys[i].expression);
      if (skExpr.outputColumn && *skExpr.outputColumn < projExprOnly.size()) {
        keySql = projExprOnly[*skExpr.outputColumn];
      } else if (q.catalogChecked && i < sortNode->rexKeys.size() &&
                 !plan.rex.containsModelRef(sortNode->rexKeys[i])) {
        const RexId rx = sortNode->rexKeys[i];
        const auto &rn = plan.rex.get(rx);
        if (rn.kind == RexKind::InputRef && rn.inputOrdinal < projExprOnly.size()) {
          keySql = projExprOnly[rn.inputOrdinal];
        } else {
          keySql = renderBoundRex(rx, sInputs);
        }
      } else {
        const RexId r = uenv.lowerAst(plan, q, sortNode->keys[i].expression, policy, qualifyCols);
        if (!r) return decline("ORDER BY expression unsupported in flat emitter");
        keySql = renderUnbound(r);
      }

      const std::string &nullOrd = sortNode->nullOrdering[i];
      if (!policy.supportsNullsOrdering && (nullOrd == "FIRST" || nullOrd == "LAST")) {
        orderSql += "CASE WHEN " + keySql +
                    (nullOrd == "FIRST" ? " IS NULL THEN 0 ELSE 1 END, "
                                        : " IS NULL THEN 1 ELSE 0 END, ");
      }
      orderSql += keySql + (sortNode->descending[i] ? " DESC" : " ASC");
      if (policy.supportsNullsOrdering) {
        if (nullOrd == "FIRST") orderSql += " NULLS FIRST";
        else if (nullOrd == "LAST") orderSql += " NULLS LAST";
      }
    }
  }

  std::string pageSql;
  if (limitNode)
    pageSql = emitPaginationSql(*limitNode, sortNode, policy);

  const bool useSqlServerTop =
      limitNode && policy.pagination == PlanPaginationStyle::TopOrOffsetFetch &&
      !sortNode && limitNode->rowOffset && *limitNode->rowOffset == 0 && limitNode->rowLimit;

  std::string sql = "SELECT ";
  if (distinctSelect) sql += "DISTINCT ";
  if (useSqlServerTop)
    sql += "TOP (" + std::to_string(static_cast<std::uint64_t>(*limitNode->rowLimit)) + ") ";
  for (std::size_t i = 0; i < selectItems.size(); ++i) {
    if (i) sql += ", ";
    sql += selectItems[i];
  }
  sql += fromSql + whereSql + groupSql + havingSql + orderSql + pageSql + ";";
  return {std::move(sql), {}};
}

} // namespace quesail::sql::optimizer
