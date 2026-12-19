#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "ir_render_common.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using ir_render_detail::emitPaginationSql;
using ir_render_detail::renderBoundRexSql;
using ir_render_detail::UnboundRexEnv;
using ir_render_detail::upperStr;
using ir_render_detail::validIntBound;

struct MultiBlockCtx {
  const LogicalPlan &plan;
  const DialectSpec &spec;
  OptimizerDialectPolicy policy;
  std::unordered_map<compiler::QueryId, std::string> cteNameByQuery;
  std::unordered_map<RelId, std::string> wrappedAliasByRel;
  std::unordered_map<std::string, std::string> derivedColAlias;
  int subAliasSeq = 0;
  std::unordered_set<RelId> activeBlocks;
  std::size_t depth = 0;
  std::size_t visits = 0;
  const compiler::GenerationOptions *options = nullptr;
  bool stopped = false;
  bool resourceLimited = false;
  static constexpr std::size_t kMaxDepth = 64;
  std::string errorMsg;

  bool checkBudget(std::size_t projectedBytes = 0) {
    if (!options) return true;
    if (options->shouldStop && options->shouldStop()) {
      stopped = true;
      errorMsg = "relational SQL generation cancelled";
      return false;
    }
    if (++visits > options->maxVisits || projectedBytes > options->maxBytes) {
      resourceLimited = true;
      errorMsg = projectedBytes > options->maxBytes ? "relational SQL byte limit exceeded"
                                                    : "relational SQL visit limit exceeded";
      return false;
    }
    return true;
  }

  static bool isBlockPeelableKind(RelKind kind) {
    return kind == RelKind::Limit || kind == RelKind::Sort ||
           kind == RelKind::Project || kind == RelKind::Calc ||
           kind == RelKind::Filter || kind == RelKind::Aggregate ||
           kind == RelKind::Window || kind == RelKind::SetOperation ||
           kind == RelKind::RepeatUnion;
  }

  static std::string derivedColKey(const ColumnRef &col) {
    return std::to_string(col.query) + ":" + std::to_string(col.table) + ":" + upperStr(col.name);
  }

  void registerDerivedOutputs(const std::vector<ColumnRef> &outputs, const std::string &alias) {
    if (alias.empty()) return;
    for (const auto &col : outputs) {
      if (!col.name.empty())
        derivedColAlias[derivedColKey(col)] = alias;
    }
  }

  std::string resolveDerivedCol(const ColumnRef &col) const {
    if (col.name.empty()) return {};
    auto it = derivedColAlias.find(derivedColKey(col));
    if (it == derivedColAlias.end()) return {};
    return policy.quoteIdentifier(it->second) + "." + policy.quoteIdentifier(col.name);
  }

  const RelNode &nodeAt(RelId id) const { return plan.nodes.at(id); }

  std::string nextSubAlias() { return "sub" + std::to_string(++subAliasSeq); }

  std::string quoteTableParts(const std::vector<std::string> &parts) const {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i) out.push_back('.');
      out += policy.quoteIdentifier(parts[i]);
    }
    return out;
  }

  std::string formatAliasSuffix(const std::string &alias) const {
    if (alias.empty()) return {};
    return (spec.supportsAsOnDerivedTable ? " AS " : " ") + policy.quoteIdentifier(alias);
  }

  std::string emitPagination(const RelNode &limitNode, const RelNode *sortNode) const {
    return emitPaginationSql(limitNode, sortNode, policy);
  }

  using UnboundEnv = UnboundRexEnv;

  std::string renderBoundRex(const compiler::ModelStatement &q, RexId rid,
                             const std::vector<ColumnRef> &scopeOutputs,
                             bool qualifyCols) const {
    if (!rid || plan.rex.containsModelRef(rid)) return {};
    auto resolve = [&](std::size_t ord) -> std::string {
      if (ord >= scopeOutputs.size()) return policy.quoteIdentifier("col");
      std::string derived = resolveDerivedCol(scopeOutputs[ord]);
      if (!derived.empty()) return derived;
      return ir_render_detail::resolveColumnRefSql(q, scopeOutputs[ord], policy, qualifyCols);
    };
    return renderRexDialectSql(plan.rex, rid, policy, resolve, nullptr);
  }

  std::string renderAstCallOrWindow(const compiler::ModelStatement &q,
                                    compiler::ExprId eid,
                                    UnboundEnv &uenv,
                                    bool qualifyCols) {
    if (!eid || eid >= q.expressions.size()) return {};
    const auto &e = q.expressions[eid];
    if (e.kind == compiler::ExprKind::Call && e.name.size() == 1) {
      const std::string fn = spec.mapScalarFunction(e.name.back());
      if (upperStr(e.name.back()) == "COUNT" && e.operands.size() == 1 &&
          e.operands[0] && e.operands[0] < q.expressions.size() &&
          q.expressions[e.operands[0]].kind == compiler::ExprKind::Star) {
        return "COUNT(*)";
      }
      if (upperStr(e.name.back()) == "COUNT" && e.operands.empty()) {
        return "COUNT(*)";
      }
      std::vector<std::string> args;
      args.reserve(e.operands.size());
      for (const auto opId : e.operands) {
        const RexId r = uenv.lowerAst(plan, q, opId, policy, qualifyCols, true);
        if (!r) return {};
        args.push_back(uenv.renderUnbound(simplifyCastAlgebra(uenv.arena, r, uenv.ctx), policy));
      }
      std::string out = fn + "(";
      if (e.distinct && !args.empty()) out += "DISTINCT ";
      for (std::size_t i = 0; i < args.size(); ++i) {
        if (i) out += ", ";
        out += args[i];
      }
      out.push_back(')');
      return out;
    }

    if (e.kind == compiler::ExprKind::Window && e.extraOrEmpty().window && !e.operands.empty()) {
      const auto &w = *e.extraOrEmpty().window;
      if (w.between || w.start != compiler::WindowBound::None ||
          w.end != compiler::WindowBound::None || w.exclusion != compiler::WindowExclusion::None ||
          !w.frameUnit.empty())
        return {};
      const std::string callSql = renderAstCallOrWindow(q, e.operands[0], uenv, qualifyCols);
      if (callSql.empty()) return {};
      if (1 + w.partitions + w.ordering.size() > e.operands.size()) return {};
      std::string over = " OVER (";
      bool needSpace = false;
      if (w.partitions > 0) {
        over += "PARTITION BY ";
        for (std::size_t i = 0; i < w.partitions; ++i) {
          if (i) over += ", ";
          const RexId pr = uenv.lowerAst(plan, q, e.operands[1 + i], policy, qualifyCols, true);
          if (!pr) return {};
          over += uenv.renderUnbound(pr, policy);
        }
        needSpace = true;
      }
      if (!w.ordering.empty()) {
        if (needSpace) over.push_back(' ');
        over += "ORDER BY ";
        for (std::size_t i = 0; i < w.ordering.size(); ++i) {
          if (i) over += ", ";
          const RexId kr = uenv.lowerAst(plan, q, e.operands[1 + w.partitions + i], policy, qualifyCols, true);
          if (!kr) return {};
          const std::string kSql = uenv.renderUnbound(kr, policy);
          const auto &ord = w.ordering[i];
          if (!policy.supportsNullsOrdering && (ord.nulls == "FIRST" || ord.nulls == "LAST")) {
            over += "CASE WHEN " + kSql +
                    (ord.nulls == "FIRST" ? " IS NULL THEN 0 ELSE 1 END, "
                                          : " IS NULL THEN 1 ELSE 0 END, ");
          }
          over += kSql + (ord.descending ? " DESC" : " ASC");
          if (policy.supportsNullsOrdering) {
            if (ord.nulls == "FIRST") over += " NULLS FIRST";
            else if (ord.nulls == "LAST") over += " NULLS LAST";
          }
        }
      }
      over.push_back(')');
      return callSql + over;
    }

    const RexId r = uenv.lowerAst(plan, q, eid, policy, qualifyCols, true);
    if (!r) return {};
    return uenv.renderUnbound(simplifyCastAlgebra(uenv.arena, r, uenv.ctx), policy);
  }

  std::string renderFromRel(RelId id, const compiler::ModelStatement &q,
                            std::size_t &leafCount, std::string &err) {
    if (id == 0 || id >= plan.nodes.size()) {
      err = "invalid FROM node";
      return {};
    }
    const RelNode &n = nodeAt(id);

    if (n.kind == RelKind::Join) {
      if (n.inputs.size() != 2 || n.correlated || n.scalar ||
          (n.join != compiler::JoinKind::Inner &&
           n.join != compiler::JoinKind::Left &&
           n.join != compiler::JoinKind::Right &&
           n.join != compiler::JoinKind::Full &&
           n.join != compiler::JoinKind::Cross)) {
        err = "unsupported join variant in RelToSql";
        return {};
      }
      const std::string leftSql = renderFromRel(n.inputs[0], q, leafCount, err);
      if (leftSql.empty()) return {};
      const std::string rightSql = renderFromRel(n.inputs[1], q, leafCount, err);
      if (rightSql.empty()) return {};

      std::string out = leftSql;
      switch (n.join) {
      case compiler::JoinKind::Cross: out += " CROSS JOIN "; break;
      case compiler::JoinKind::Left: out += " LEFT JOIN "; break;
      case compiler::JoinKind::Right: out += " RIGHT JOIN "; break;
      case compiler::JoinKind::Full: out += " FULL JOIN "; break;
      default: out += " INNER JOIN "; break;
      }
      out += rightSql;
      if (n.join != compiler::JoinKind::Cross) {
        std::vector<std::string> onParts;
        if (q.catalogChecked && isFullySelfContainedRex(plan.rex, n.rexPredicates)) {
          std::vector<ColumnRef> combined = nodeAt(n.inputs[0]).outputs;
          const auto &rOut = nodeAt(n.inputs[1]).outputs;
          combined.insert(combined.end(), rOut.begin(), rOut.end());
          for (const RexId rid : n.rexPredicates)
            onParts.push_back(renderBoundRex(q, rid, combined, true));
        } else {
          UnboundEnv uenv;
          uenv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
          uenv.ctx.unknownAsFalse = true;
          uenv.resolveColOverride = [this](const ColumnRef &col) { return resolveDerivedCol(col); };
          for (const auto &pref : n.predicates) {
            const RexId r = uenv.lowerAst(plan, q, pref.expression, policy, true);
            if (!r) {
              err = "join ON expression unsupported in RelToSql";
              return {};
            }
            onParts.push_back(uenv.renderUnbound(r, policy));
          }
        }
        if (onParts.empty()) {
          err = "non-cross join requires ON predicate";
          return {};
        }
        out += " ON ";
        for (std::size_t i = 0; i < onParts.size(); ++i) {
          if (i) out += " AND ";
          out += onParts[i];
        }
      }
      return out;
    }

    if (n.kind == RelKind::WorkingTableScan && n.workingTableOf) {
      auto it = cteNameByQuery.find(n.workingTableOf);
      if (it == cteNameByQuery.end()) {
        err = "working table references unknown CTE";
        return {};
      }
      ++leafCount;
      std::string alias;
      if (n.table && *n.table < q.tables.size()) alias = q.tables[*n.table].alias;
      return policy.quoteIdentifier(it->second) + formatAliasSuffix(alias);
    }

    if (n.kind == RelKind::Subquery && !n.inputs.empty()) {
      ++leafCount;
      std::string alias;
      compiler::QueryId refQuery = 0;
      if (n.table && *n.table < q.tables.size()) {
        const auto &tbl = q.tables[*n.table];
        if (tbl.rowMatch || tbl.pivot || tbl.unpivot || tbl.jsonTable ||
            tbl.inheritance != compiler::TableInheritance::Default || !tbl.columnAliases.empty()) {
          err = "table modifier unsupported in RelToSql";
          return {};
        }
        refQuery = tbl.query;
        alias = tbl.alias.empty() ? nextSubAlias() : tbl.alias;
        auto cteIt = cteNameByQuery.find(tbl.query);
        if (cteIt != cteNameByQuery.end()) {
          return policy.quoteIdentifier(cteIt->second) + formatAliasSuffix(tbl.alias);
        }
      } else {
        alias = nextSubAlias();
      }
      (void)refQuery;
      std::string innerErr;
      const std::string subSql = renderBlock(n.inputs[0], false, innerErr);
      if (subSql.empty()) {
        err = innerErr;
        return {};
      }
      registerDerivedOutputs(n.outputs, alias);
      registerDerivedOutputs(nodeAt(n.inputs[0]).outputs, alias);
      return "(" + subSql + ")" + formatAliasSuffix(alias);
    }

    if (n.kind == RelKind::Scan && n.inputs.empty()) {
      if (!n.table || *n.table >= q.tables.size()) {
        err = "scan lacks table binding";
        return {};
      }
      const auto &tbl = q.tables[*n.table];
      if (tbl.rowMatch || tbl.pivot || tbl.unpivot || tbl.jsonTable ||
          tbl.inheritance != compiler::TableInheritance::Default || !tbl.columnAliases.empty()) {
        err = "scan modifier requires PlanRenderer";
        return {};
      }
      auto cteIt = tbl.query ? cteNameByQuery.find(tbl.query) : cteNameByQuery.end();
      ++leafCount;
      if (cteIt != cteNameByQuery.end())
        return policy.quoteIdentifier(cteIt->second) + formatAliasSuffix(tbl.alias);
      if (tbl.name.empty()) {
        err = "scan table missing name";
        return {};
      }
      return quoteTableParts(tbl.name) + formatAliasSuffix(tbl.alias);
    }

    // Semantic boundary fallback: wrap nested operator chain (e.g. Limit/Aggregate) as derived table.
    if (!isBlockPeelableKind(n.kind) || activeBlocks.count(id) != 0) {
      err = "operator requires PlanRenderer";
      return {};
    }
    ++leafCount;
    std::string innerErr;
    const std::string subSql = renderBlock(id, false, innerErr);
    if (subSql.empty()) {
      err = innerErr;
      return {};
    }
    const std::string alias = nextSubAlias();
    wrappedAliasByRel[id] = alias;
    registerDerivedOutputs(nodeAt(id).outputs, alias);
    return "(" + subSql + ")" + formatAliasSuffix(alias);
  }

  std::string renderBlock(RelId blockRoot, bool topLevel, std::string &err) {
    if (blockRoot == 0 || blockRoot >= plan.nodes.size()) {
      err = "invalid RelId";
      return {};
    }
    if (!checkBudget()) {
      err = errorMsg;
      return {};
    }
    if (depth >= kMaxDepth) {
      err = "RelToSql nesting depth limit exceeded";
      return {};
    }
    if (!activeBlocks.insert(blockRoot).second) {
      err = "recursive RelId cycle requires PlanRenderer";
      return {};
    }
    struct BlockGuard {
      std::unordered_set<RelId> &set;
      std::size_t &d;
      RelId id;
      ~BlockGuard() {
        --d;
        set.erase(id);
      }
    } blockGuard{activeBlocks, depth, blockRoot};
    ++depth;
    const RelNode &topNode = nodeAt(blockRoot);
    if (!topNode.integerWidenings.empty() || topNode.sampling) {
      err = "typed widening/sampling requires PlanRenderer";
      return {};
    }
    if (!topNode.query || topNode.query > plan.program.queries.size()) {
      err = "missing query scope";
      return {};
    }
    const auto &q = plan.program.queries[topNode.query - 1];
    if (topNode.kind == RelKind::Rename || topNode.kind == RelKind::Coerce) {
      if (topNode.inputs.size() == 1) return renderBlock(topNode.inputs.front(), topLevel, err);
    }
    if (topNode.kind == RelKind::Values && topNode.inputs.empty() && topNode.valueCount == 1 &&
        !topNode.keys.empty() && topNode.keys.size() == topNode.outputs.size()) {
      UnboundEnv venv;
      venv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
      std::string out = "SELECT ";
      for (std::size_t i = 0; i < topNode.keys.size(); ++i) {
        if (i) out += ", ";
        const std::string exprSql = renderAstCallOrWindow(q, topNode.keys[i].expression, venv, false);
        if (exprSql.empty()) { err = "Values expression requires PlanRenderer"; return {}; }
        out += exprSql;
        if (!topNode.outputs[i].name.empty()) out += " AS " + policy.quoteIdentifier(topNode.outputs[i].name);
      }
      if (spec.requiresDualForTablelessSelect) out += " FROM DUAL";
      return out;
    }
    if ((topNode.kind == RelKind::SemiJoin || topNode.kind == RelKind::AntiJoin) &&
        topNode.inputs.size() == 2 && !topNode.predicates.empty() &&
        q.catalogChecked && isFullySelfContainedRex(plan.rex, topNode.rexPredicates)) {
      const std::string outerSql = renderBlock(topNode.inputs[0], topLevel, err);
      if (outerSql.empty()) return {};
      const std::string innerSql = renderBlock(topNode.inputs[1], false, err);
      if (innerSql.empty()) return {};
      std::vector<ColumnRef> combined = nodeAt(topNode.inputs[0]).outputs;
      const auto &rOut = nodeAt(topNode.inputs[1]).outputs;
      combined.insert(combined.end(), rOut.begin(), rOut.end());
      std::string predSql;
      for (std::size_t i = 0; i < topNode.rexPredicates.size(); ++i) {
        if (i) predSql += " AND ";
        const std::string piece = renderBoundRex(q, topNode.rexPredicates[i], combined, true);
        if (piece.empty()) { err = "membership predicate requires PlanRenderer"; return {}; }
        predSql += piece;
      }
      const std::string kw = (topNode.kind == RelKind::AntiJoin) ? "NOT EXISTS" : "EXISTS";
      return "SELECT * FROM (" + outerSql + ")" + formatAliasSuffix(nextSubAlias()) +
             " WHERE " + kw + " (SELECT 1 FROM (" + innerSql + ")" +
             formatAliasSuffix(nextSubAlias()) + " WHERE " + predSql + ")";
    }
    if (q.kind != compiler::StatementKind::Select || q.selectInto || q.valuesQuery ||
        !q.distinctOn.empty() || q.qualify || q.prewhere) {
      err = "query clause requires PlanRenderer";
      return {};
    }

    // Handle RepeatUnion (recursive CTE union) or SetOperation (UNION/INTERSECT/EXCEPT)
    if (topNode.kind == RelKind::RepeatUnion && topNode.inputs.size() == 2) {
      const std::string seedSql = renderBlock(topNode.inputs[0], false, err);
      if (seedSql.empty()) return {};
      const std::string stepSql = renderBlock(topNode.inputs[1], false, err);
      if (stepSql.empty()) return {};
      return seedSql + (topNode.distinct ? " UNION " : " UNION ALL ") + stepSql;
    }

    if (topNode.kind == RelKind::SetOperation && topNode.inputs.size() == 2) {
      // Synthesized union-aggregate state outputs require PlanRenderer's column pruning & state aliases.
      for (const auto &col : topNode.outputs) {
        if (col.name.rfind("aggregate_state_", 0) == 0) {
          err = "union aggregate state requires PlanRenderer";
          return {};
        }
      }
      const auto &ln = nodeAt(topNode.inputs[0]);
      const auto &rn = nodeAt(topNode.inputs[1]);
      std::string lSql = renderBlock(topNode.inputs[0], false, err);
      if (lSql.empty()) return {};
      std::string rSql = renderBlock(topNode.inputs[1], false, err);
      if (rSql.empty()) return {};
      if (ln.kind == RelKind::Limit || ln.kind == RelKind::Sort) lSql = "(" + lSql + ")";
      if (rn.kind == RelKind::Limit || rn.kind == RelKind::Sort) rSql = "(" + rSql + ")";
      std::string op;
      switch (topNode.setKind) {
      case compiler::SetKind::Union:
        op = topNode.distinct ? " UNION " : " UNION ALL ";
        break;
      case compiler::SetKind::Intersect:
        op = topNode.distinct ? " INTERSECT " : " INTERSECT ALL ";
        break;
      case compiler::SetKind::Except:
        op = std::string(" ") + std::string(spec.exceptKeyword) +
             (topNode.distinct ? " " : " ALL ");
        break;
      }
      return lSql + op + rSql;
    }

    if (topNode.kind == RelKind::Subquery && topNode.inputs.size() == 1 && !topNode.table) {
      return renderBlock(topNode.inputs[0], topLevel, err);
    }

    RelId cur = blockRoot;
    auto advance = [&](const RelNode &n) -> bool {
      if (n.inputs.size() != 1) return false;
      cur = n.inputs.front();
      return cur > 0 && cur < plan.nodes.size();
    };

    const RelNode *limitNode = nullptr;
    const RelNode *sortNode = nullptr;
    bool distinctSelect = false;
    const RelNode *projectNode = nullptr;
    const RelNode *havingNode = nullptr;
    const RelNode *aggNode = nullptr;
    const RelNode *whereNode = nullptr;

    if (nodeAt(cur).kind == RelKind::Limit) {
      limitNode = &nodeAt(cur);
      if (limitNode->withTies || !limitNode->rowOffset ||
          !validIntBound(*limitNode->rowOffset) ||
          (limitNode->rowLimit && !validIntBound(*limitNode->rowLimit)) ||
          (!limitNode->rowLimit && !limitNode->keys.empty())) {
        err = "pagination shape requires PlanRenderer";
        return {};
      }
      if (!advance(*limitNode)) {
        err = "invalid Limit input";
        return {};
      }
      // SetOperation wrapped by outer ORDER BY / LIMIT
      if (nodeAt(cur).kind == RelKind::SetOperation || nodeAt(cur).kind == RelKind::Sort) {
        if (nodeAt(cur).kind == RelKind::Sort) {
          sortNode = &nodeAt(cur);
          if (!advance(*sortNode)) {
            err = "invalid Sort input";
            return {};
          }
        }
        if (nodeAt(cur).kind == RelKind::SetOperation) {
          std::string baseSql = renderBlock(cur, false, err);
          if (baseSql.empty()) return {};
          if (sortNode) {
            const auto &sq = plan.program.queries[sortNode->query - 1];
            UnboundEnv uenv;
            baseSql += " ORDER BY ";
            for (std::size_t i = 0; i < sortNode->keys.size(); ++i) {
              if (i) baseSql += ", ";
              const auto &sk = sq.expressions.at(sortNode->keys[i].expression);
              std::string kSql;
              if (sk.outputColumn && *sk.outputColumn < sq.projections.size()) {
                kSql = renderAstCallOrWindow(sq, sq.projections[*sk.outputColumn].expression, uenv, false);
              }
              if (kSql.empty()) kSql = renderAstCallOrWindow(sq, sortNode->keys[i].expression, uenv, false);
              if (kSql.empty()) {
                err = "set-op sort key unsupported";
                return {};
              }
              baseSql += kSql + (sortNode->descending[i] ? " DESC" : " ASC");
            }
          }
          if (limitNode) baseSql += emitPagination(*limitNode, sortNode);
          return baseSql;
        }
      }
    }

    if (!sortNode && nodeAt(cur).kind == RelKind::Sort) {
      sortNode = &nodeAt(cur);
      if (!advance(*sortNode)) {
        err = "invalid Sort input";
        return {};
      }
      if (nodeAt(cur).kind == RelKind::SetOperation) {
        std::string baseSql = renderBlock(cur, false, err);
        if (baseSql.empty()) return {};
        const auto &sq = plan.program.queries[sortNode->query - 1];
        UnboundEnv senv;
        baseSql += " ORDER BY ";
        for (std::size_t i = 0; i < sortNode->keys.size(); ++i) {
          if (i) baseSql += ", ";
          const auto &sk = sq.expressions.at(sortNode->keys[i].expression);
          std::string kSql;
          if (sk.outputColumn && *sk.outputColumn < sq.projections.size())
            kSql = renderAstCallOrWindow(sq, sq.projections[*sk.outputColumn].expression, senv, false);
          if (kSql.empty()) kSql = renderAstCallOrWindow(sq, sortNode->keys[i].expression, senv, false);
          if (kSql.empty()) {
            err = "set-op sort key unsupported";
            return {};
          }
          baseSql += kSql + (sortNode->descending[i] ? " DESC" : " ASC");
        }
        return baseSql;
      }
    }
    if (nodeAt(cur).kind == RelKind::Aggregate && nodeAt(cur).distinct) {
      distinctSelect = true;
      if (!advance(nodeAt(cur))) {
        err = "invalid Distinct input";
        return {};
      }
    }
    if (nodeAt(cur).kind == RelKind::Project || nodeAt(cur).kind == RelKind::Calc) {
      projectNode = &nodeAt(cur);
      if (projectNode->kind == RelKind::Calc &&
          (!projectNode->predicates.empty() || !projectNode->rexPredicates.empty()))
        whereNode = projectNode;
      if (!advance(*projectNode)) {
        err = "invalid Project/Calc input";
        return {};
      }
    }
    if (nodeAt(cur).kind == RelKind::Window) {
      if (!advance(nodeAt(cur))) {
        err = "invalid Window input";
        return {};
      }
    }
    if (nodeAt(cur).kind == RelKind::Filter) {
      const auto *f = &nodeAt(cur);
      if (!advance(*f)) {
        err = "invalid Filter input";
        return {};
      }
      if (nodeAt(cur).kind == RelKind::Aggregate)
        havingNode = f;
      else
        whereNode = f;
    }
    if (nodeAt(cur).kind == RelKind::Aggregate && !nodeAt(cur).distinct) {
      aggNode = &nodeAt(cur);
      if (!aggNode->groupingSets.empty()) {
        err = "GROUPING SETS requires PlanRenderer";
        return {};
      }
      if (!advance(*aggNode)) {
        err = "invalid Aggregate input";
        return {};
      }
    }
    if (nodeAt(cur).kind == RelKind::Filter) {
      if (whereNode) {
        err = "stacked filters require derived block";
        return {};
      }
      whereNode = &nodeAt(cur);
      if (!advance(*whereNode)) {
        err = "invalid WHERE input";
        return {};
      }
    }

    struct DerivedScopeGuard {
      std::unordered_map<std::string, std::string> &target;
      std::unordered_map<std::string, std::string> saved;
      explicit DerivedScopeGuard(std::unordered_map<std::string, std::string> &m)
          : target(m), saved(std::move(m)) {
        target.clear();
      }
      ~DerivedScopeGuard() { target = std::move(saved); }
    } derivedGuard(derivedColAlias);

    const RelKind curKind = nodeAt(cur).kind;
    if (cur == blockRoot && curKind != RelKind::Scan && curKind != RelKind::Join &&
        curKind != RelKind::WorkingTableScan && curKind != RelKind::Subquery) {
      err = "operator requires PlanRenderer";
      return {};
    }
    std::size_t leafCount = 0;
    const std::string fromBody = renderFromRel(cur, q, leafCount, err);
    if (fromBody.empty()) return {};
    const std::string fromSql = " FROM " + fromBody;
    const bool qualifyCols = (leafCount > 1);

    UnboundEnv uenv;
    uenv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
    uenv.ctx.unknownAsFalse = true;
    uenv.resolveColOverride = [this](const ColumnRef &col) { return resolveDerivedCol(col); };

    const std::vector<ColumnRef> emptyCols;
    const auto &projInputCols =
        (projectNode && projectNode->inputs.size() == 1)
            ? nodeAt(projectNode->inputs[0]).outputs
            : emptyCols;

    bool hasWildcardProjection = false;
    for (const auto &p : q.projections) {
      if (!p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty()) {
        err = "wildcard modifiers require PlanRenderer";
        return {};
      }
      if (p.expression < q.expressions.size() &&
          q.expressions[p.expression].kind == compiler::ExprKind::Star) {
        hasWildcardProjection = true;
      }
    }

    std::vector<std::string> selectItems;
    std::vector<std::string> projExprOnly;
    if (projectNode != nullptr && !projectNode->keys.empty() &&
        projectNode->keys.size() == projectNode->outputs.size() && !hasWildcardProjection) {
      for (std::size_t i = 0; i < projectNode->keys.size(); ++i) {
        const auto &kref = projectNode->keys[i];
        if (!kref.query || kref.query > plan.program.queries.size()) {
          err = "invalid projection query binding";
          return {};
        }
        const auto &keyQ = plan.program.queries[kref.query - 1];
        if (!kref.expression || kref.expression >= keyQ.expressions.size()) {
          err = "invalid projection expression binding";
          return {};
        }
        const auto &pe = keyQ.expressions[kref.expression];
        std::string exprSql;
        if (pe.kind == compiler::ExprKind::Star) {
          exprSql = (pe.name.size() >= 2)
                        ? (policy.quoteIdentifier(pe.name[pe.name.size() - 2]) + ".*")
                        : "*";
          selectItems.push_back(exprSql);
          projExprOnly.push_back(exprSql);
          continue;
        }
        const bool isCountCall =
            pe.kind == compiler::ExprKind::Call && !pe.name.empty() &&
            upperStr(pe.name.back()) == "COUNT";
        if (keyQ.id == q.id && q.catalogChecked && i < projectNode->rexKeys.size() &&
            !plan.rex.containsModelRef(projectNode->rexKeys[i]) &&
            pe.kind != compiler::ExprKind::Window && !isCountCall) {
          exprSql = renderBoundRex(q, projectNode->rexKeys[i], projInputCols, qualifyCols);
        }
        if (exprSql.empty()) {
          exprSql = renderAstCallOrWindow(keyQ, kref.expression, uenv, qualifyCols);
        }
        if (exprSql.empty()) {
          err = "projection unsupported in RelToSql";
          return {};
        }
        projExprOnly.push_back(exprSql);
        std::string alias;
        if (projectNode->keys.size() == q.projections.size() && i < q.projections.size() &&
            !q.projections[i].alias.empty()) {
          alias = q.projections[i].alias;
        } else if (!topLevel) {
          const std::string &outName = projectNode->outputs[i].name;
          if (!outName.empty() && outName != "expression") {
            if (pe.kind != compiler::ExprKind::Name) {
              alias = outName;
            } else {
              std::string bareColName = pe.name.empty() ? std::string{} : pe.name.back();
              if (pe.binding && pe.binding->scope == keyQ.id &&
                  pe.binding->table < keyQ.tables.size()) {
                const auto &tbl = keyQ.tables[pe.binding->table];
                if (tbl.definition && pe.binding->column < tbl.definition->columns.size())
                  bareColName = tbl.definition->columns[pe.binding->column].name;
              }
              if (outName != bareColName)
                alias = outName;
            }
          }
        }
        if (!alias.empty())
          exprSql += " AS " + policy.quoteIdentifier(alias);
        selectItems.push_back(std::move(exprSql));
      }
    } else if (!topLevel && projectNode == nullptr && !topNode.outputs.empty() &&
               (topNode.outputs.size() != q.projections.size() || (q.tables.size() > 1 && leafCount == 1))) {
      // Pushed-down Filter over a single Scan inside a multi-table JOIN must emit its own outputs.
      for (const auto &outCol : topNode.outputs) {
        if (outCol.name.empty()) { err = "derived block output lacks column name"; return {}; }
        std::string exprSql = resolveDerivedCol(outCol);
        if (exprSql.empty())
          exprSql = ir_render_detail::resolveColumnRefSql(q, outCol, policy, qualifyCols && leafCount > 1);
        if (exprSql.empty()) { err = "derived block output requires PlanRenderer"; return {}; }
        projExprOnly.push_back(exprSql);
        selectItems.push_back(std::move(exprSql));
      }
    } else {
      for (std::size_t i = 0; i < q.projections.size(); ++i) {
        const auto &p = q.projections[i];
        const auto &pe = q.expressions.at(p.expression);
        std::string exprSql;
        if (pe.kind == compiler::ExprKind::Star) {
          exprSql = (pe.name.size() >= 2)
                        ? (policy.quoteIdentifier(pe.name[pe.name.size() - 2]) + ".*")
                        : "*";
          selectItems.push_back(exprSql);
          projExprOnly.push_back(exprSql);
          continue;
        }
        const bool isCountCall =
            pe.kind == compiler::ExprKind::Call && !pe.name.empty() &&
            upperStr(pe.name.back()) == "COUNT";
        if (q.catalogChecked && projectNode && i < projectNode->rexKeys.size() &&
            !plan.rex.containsModelRef(projectNode->rexKeys[i]) &&
            pe.kind != compiler::ExprKind::Window && !isCountCall) {
          exprSql = renderBoundRex(q, projectNode->rexKeys[i], projInputCols, qualifyCols);
        }
        if (exprSql.empty()) {
          exprSql = renderAstCallOrWindow(q, p.expression, uenv, qualifyCols);
        }
        if (exprSql.empty()) {
          err = "projection unsupported in RelToSql";
          return {};
        }
        projExprOnly.push_back(exprSql);
        if (!p.alias.empty())
          exprSql += " AS " + policy.quoteIdentifier(p.alias);
        selectItems.push_back(std::move(exprSql));
      }
    }
    if (selectItems.empty()) {
      err = "empty SELECT list";
      return {};
    }

    std::string whereSql;
    if (whereNode && (!whereNode->rexPredicates.empty() || !whereNode->predicates.empty())) {
      const auto &wInputs = whereNode->inputs.size() == 1 ? nodeAt(whereNode->inputs[0]).outputs : emptyCols;
      std::vector<std::string> parts;
      if (q.catalogChecked && isFullySelfContainedRex(plan.rex, whereNode->rexPredicates)) {
        for (const RexId rid : whereNode->rexPredicates) {
          const auto &rn = plan.rex.get(rid);
          if (rn.kind == RexKind::Boolean && rn.boolValue) continue;
          parts.push_back(renderBoundRex(q, rid, wInputs, qualifyCols));
        }
      } else {
        std::vector<RexId> rawTerms;
        for (const auto &pref : whereNode->predicates) {
          const RexId r = uenv.lowerAst(plan, q, pref.expression, policy, qualifyCols);
          if (!r) {
            err = "WHERE predicate unsupported in RelToSql";
            return {};
          }
          uenv.arena.collectConjuncts(r, rawTerms);
        }
        const auto alg = simplifyConjunctsAlgebra(uenv.arena, rawTerms, uenv.ctx);
        if (alg.contradiction) {
          parts.push_back(policy.supportsBooleanLiterals ? "FALSE" : "1 = 0");
        } else if (!alg.tautology) {
          for (const RexId cid : alg.conjuncts) {
            const auto &cn = uenv.arena.get(cid);
            if (cn.kind == RexKind::Boolean && cn.boolValue) continue;
            parts.push_back(uenv.renderUnbound(cid, policy));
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

    std::string groupSql;
    if (aggNode && !aggNode->keys.empty()) {
      const auto &gInputs = aggNode->inputs.size() == 1 ? nodeAt(aggNode->inputs[0]).outputs : emptyCols;
      groupSql = " GROUP BY ";
      for (std::size_t i = 0; i < aggNode->keys.size(); ++i) {
        if (i) groupSql += ", ";
        std::string gSql;
        if (q.catalogChecked && i < aggNode->rexKeys.size() &&
            !plan.rex.containsModelRef(aggNode->rexKeys[i])) {
          gSql = renderBoundRex(q, aggNode->rexKeys[i], gInputs, qualifyCols);
        } else {
          gSql = renderAstCallOrWindow(q, aggNode->keys[i].expression, uenv, qualifyCols);
        }
        if (gSql.empty()) {
          err = "GROUP BY key unsupported";
          return {};
        }
        groupSql += gSql;
      }
    }

    std::string havingSql;
    if (havingNode) {
      const auto &hInputs = havingNode->inputs.size() == 1 ? nodeAt(havingNode->inputs[0]).outputs : emptyCols;
      std::vector<std::string> hParts;
      if (q.catalogChecked && isFullySelfContainedRex(plan.rex, havingNode->rexPredicates)) {
        for (const RexId rid : havingNode->rexPredicates)
          hParts.push_back(renderBoundRex(q, rid, hInputs, qualifyCols));
      } else {
        for (const auto &pref : havingNode->predicates) {
          std::string hp = renderAstCallOrWindow(q, pref.expression, uenv, qualifyCols);
          if (hp.empty()) {
            err = "HAVING predicate unsupported";
            return {};
          }
          hParts.push_back(std::move(hp));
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

    std::string orderSql;
    if (sortNode) {
      if (sortNode->keys.empty() || sortNode->keys.size() != sortNode->descending.size() ||
          sortNode->keys.size() != sortNode->nullOrdering.size()) {
        err = "incomplete sort metadata";
        return {};
      }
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
          if (rn.kind == RexKind::InputRef && rn.inputOrdinal < projExprOnly.size())
            keySql = projExprOnly[rn.inputOrdinal];
          else
            keySql = renderBoundRex(q, rx, sInputs, qualifyCols);
        } else {
          keySql = renderAstCallOrWindow(q, sortNode->keys[i].expression, uenv, qualifyCols);
        }
        if (keySql.empty()) {
          err = "ORDER BY key unsupported";
          return {};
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
    if (limitNode) pageSql = emitPagination(*limitNode, sortNode);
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
    sql += fromSql + whereSql + groupSql + havingSql + orderSql + pageSql;
    return sql;
  }

  RelId findCteRoot(compiler::QueryId cteQueryId) const {
    for (std::size_t i = plan.nodes.size(); i > 1;) {
      --i;
      const auto &n = plan.nodes[i];
      if (n.kind == RelKind::Subquery && n.inputs.size() == 1 && n.table) {
        if (n.query > 0 && n.query <= plan.program.queries.size()) {
          const auto &parentQ = plan.program.queries[n.query - 1];
          if (*n.table < parentQ.tables.size() && parentQ.tables[*n.table].query == cteQueryId) {
            return n.inputs.front();
          }
        }
      }
    }
    for (std::size_t i = plan.nodes.size(); i > 1;) {
      --i;
      const auto &n = plan.nodes[i];
      if (n.query == cteQueryId && n.kind != RelKind::WorkingTableScan)
        return static_cast<RelId>(i);
    }
    return 0;
  }
};

} // namespace

compiler::GeneratedSql renderMultiBlockRelSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options) {
  using compiler::DiagnosticCode;
  auto decline = [&](const std::string &msg, DiagnosticCode code = DiagnosticCode::UnsupportedSyntax)
      -> compiler::GeneratedSql {
    return {{}, {{code, {}, msg}}};
  };

  const DialectSpec &spec = dialectSpecFor(target);
  if (!spec.supportsPlanSql)
    return decline("target dialect does not support Rel/Rex SQL emission");
  if (root == 0 || root >= plan.nodes.size() || plan.program.queries.empty())
    return decline("multi-block RelToSql requires a valid plan");
  for (const auto &pq : plan.program.queries) {
    if (options.shouldStop && options.shouldStop())
      return decline("relational SQL generation cancelled", DiagnosticCode::Stopped);
    if (pq.kind != compiler::StatementKind::Select || pq.selectInto)
      return decline("relational SQL backend only emits read-only SELECT plans");
    if (plan.program.sourceDialect == compiler::Dialect::PostgreSQL) {
      for (const auto &proj : pq.projections) {
        if (!proj.expression || proj.expression >= pq.expressions.size()) continue;
        const auto &e = pq.expressions[proj.expression];
        if (!e.binding || e.binding->scope != pq.id || e.binding->table >= pq.tables.size()) continue;
        const auto &def = pq.tables[e.binding->table].definition;
        if (def && e.binding->column < def->columns.size() &&
            def->columns[e.binding->column].postgresGenerated == compiler::PostgresGeneratedStorage::Virtual) {
          return decline("PostgreSQL virtual generated column requires PlanRenderer");
        }
      }
    }
  }

  const RelNode &rootNode = plan.nodes.at(root);
  if (!rootNode.query || rootNode.query > plan.program.queries.size())
    return decline("root relation missing query binding");
  const auto &rootQuery = plan.program.queries[rootNode.query - 1];

  MultiBlockCtx ctx{plan, spec, optimizerDialectPolicy(target), {}, {}, {}, 0, {}, 0, 0, &options, false, false, {}};
  for (const auto &cte : rootQuery.ctes) {
    if (cte.query && !cte.name.empty())
      ctx.cteNameByQuery[cte.query] = cte.name;
  }

  std::string withPrefix;
  if (!rootQuery.ctes.empty()) {
    withPrefix = (rootQuery.recursiveWith && spec.supportsRecursiveKeyword)
                     ? "WITH RECURSIVE "
                     : "WITH ";
    bool first = true;
    for (const auto &cte : rootQuery.ctes) {
      if (!cte.query || cte.name.empty())
        return decline("CTE lacks query body or name");
      const RelId cteRoot = ctx.findCteRoot(cte.query);
      if (!cteRoot)
        return decline("unreferenced or unlowered CTE requires PlanRenderer");
      std::string err;
      const std::string bodySql = ctx.renderBlock(cteRoot, false, err);
      if (bodySql.empty())
        return decline(err.empty() ? "CTE body unsupported in RelToSql" : err);
      if (!first) withPrefix += ", ";
      first = false;
      withPrefix += ctx.policy.quoteIdentifier(cte.name);
      if (!cte.columns.empty()) {
        withPrefix += "(";
        for (std::size_t ci = 0; ci < cte.columns.size(); ++ci) {
          if (ci) withPrefix += ", ";
          withPrefix += ctx.policy.quoteIdentifier(cte.columns[ci]);
        }
        withPrefix += ")";
      }
      withPrefix += " AS (" + bodySql + ")";
    }
    withPrefix += " ";
  }

  std::string err;
  std::string mainSql = ctx.renderBlock(root, true, err);
  if (mainSql.empty()) {
    const auto code = ctx.stopped ? DiagnosticCode::Stopped
                                  : (ctx.resourceLimited ? DiagnosticCode::ResourceLimit
                                                         : DiagnosticCode::UnsupportedSyntax);
    return decline(err.empty() ? "query shape requires PlanRenderer" : err, code);
  }
  const std::string fullSql = withPrefix + mainSql + ";";
  if (fullSql.size() > options.maxBytes)
    return decline("relational SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
  return {fullSql, {}};
}

} // namespace quesail::sql::optimizer
