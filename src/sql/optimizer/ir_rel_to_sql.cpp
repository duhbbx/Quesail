#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "ir_rel_to_sql_advanced.hpp"
#include "ir_rel_to_sql_canonical.hpp"
#include "ir_render_common.hpp"
#include "quesail/sql/compiler/dialect_render_spec.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using ir_render_detail::renderBoundRexSql;
using ir_render_detail::UnboundRexEnv;
using ir_render_detail::upperStr;
using ir_render_detail::validIntBound;

struct MultiBlockCtx {
  const LogicalPlan &plan;
  const DialectSpec &spec;
  OptimizerDialectPolicy policy;
  ir_advanced::CtePlan ctePlan;
  ir_advanced::DemandMap demandMap;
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

  const ir_advanced::DemandMask *demandFor(RelId id, std::size_t width) const {
    return ir_advanced::demandForNode(demandMap, id, width);
  }

  std::string renderValueCellSql(const compiler::ModelStatement &q, RexId rid) {
    if (!rid || rid >= plan.rex.nodes.size()) return {};
    if (!plan.rex.containsModelRef(rid)) {
      bool bad = false;
      auto noInput = [&](std::size_t) -> std::string { bad = true; return {}; };
      std::string rexSql = renderRexDialectSql(plan.rex, rid, policy, noInput, nullptr);
      if (!bad && !rexSql.empty()) return rexSql;
    }
    if (const auto eid = rexProvenance(plan, rid).second) {
      UnboundEnv venv;
      venv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
      const std::string astSql = renderAstCallOrWindow(q, eid, venv, false);
      if (!astSql.empty()) return astSql;
    }
    return {};
  }

  ir_advanced::RenderCallbacks makeAdvancedCallbacks() {
    ir_advanced::RenderCallbacks cb;
    cb.renderBlock = [this](RelId id, std::string &e) { return renderBlock(id, false, e); };
    cb.renderValueCell = [this](const compiler::ModelStatement &q, RexId rid) {
      return renderValueCellSql(q, rid);
    };
    cb.nextAlias = [this]() { return nextSubAlias(); };
    cb.checkBudget = [this](std::size_t projectedBytes, std::string &e) {
      if (!checkBudget(projectedBytes)) {
        e = errorMsg;
        return false;
      }
      return true;
    };
    return cb;
  }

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
    std::vector<std::string_view> views;
    views.reserve(parts.size());
    for (const auto &p : parts) views.emplace_back(p);
    return compiler::dialectRenderSpec(spec.profile).quoteQualified(views);
  }

  std::string formatAliasSuffix(const std::string &alias) const {
    if (alias.empty()) return {};
    return (spec.supportsAsOnDerivedTable ? " AS " : " ") + policy.quoteIdentifier(alias);
  }

  std::string emitPagination(const RelNode &limitNode, const RelNode *sortNode) const {
    const auto &rs = compiler::dialectRenderSpec(spec.profile);
    if (policy.pagination == PlanPaginationStyle::TopOrOffsetFetch &&
        !sortNode && limitNode.rowOffset && *limitNode.rowOffset == 0)
      return {};
    const auto lim = limitNode.rowLimit
                         ? std::optional<std::int64_t>(static_cast<std::int64_t>(*limitNode.rowLimit))
                         : std::nullopt;
    const auto off = limitNode.rowOffset
                         ? std::optional<std::int64_t>(static_cast<std::int64_t>(*limitNode.rowOffset))
                         : std::nullopt;
    if (policy.pagination == PlanPaginationStyle::TopOrOffsetFetch) {
      std::string prefix = sortNode ? "" : " ORDER BY (SELECT NULL)";
      const auto effectiveOff = off.value_or(0);
      return prefix + " OFFSET " + std::to_string(effectiveOff) + " ROWS" +
             (lim ? (" FETCH NEXT " + std::to_string(*lim) + " ROWS ONLY") : "");
    }
    const std::string page = rs.renderPagination(lim, off);
    return page.empty() ? page : (" " + page);
  }

  using UnboundEnv = UnboundRexEnv;

  RexId lowerRexForUnbound(const compiler::ModelStatement &q, RexId rid,
                           const std::vector<ColumnRef> &scopeOutputs,
                           UnboundEnv &uenv, bool qualifyCols, std::size_t depth = 0) {
    if (!rid || rid >= plan.rex.nodes.size() || depth > 32) return 0;
    if (const auto eid = rexProvenance(plan, rid).second)
      return uenv.lowerAst(plan, q, eid, policy, qualifyCols);
    const auto &rn = plan.rex.nodes[rid];
    RexNode out;
    out.kind = rn.kind; out.text = rn.text; out.intValue = rn.intValue;
    out.doubleValue = rn.doubleValue; out.boolValue = rn.boolValue;
    out.sqlType = rn.sqlType; out.origin = rn.origin; out.nullable = rn.nullable;
    if (rn.kind == RexKind::InputRef) {
      ColumnRef col;
      if (rn.column && !rn.column->name.empty()) col = *rn.column;
      else if (rn.inputOrdinal < scopeOutputs.size()) col = scopeOutputs[rn.inputOrdinal];
      if (col.name.empty()) return 0;
      std::string text = resolveDerivedCol(col);
      if (text.empty()) text = ir_render_detail::resolveColumnRefSql(q, col, policy, qualifyCols);
      if (text.empty()) return 0;
      const std::string key = "@:" + upperStr(text);
      auto it = uenv.keyToOrd.find(key);
      std::size_t ord = 0;
      if (it != uenv.keyToOrd.end()) {
        ord = it->second;
      } else {
        ord = uenv.colSql.size();
        uenv.colSql.push_back(std::move(text));
        uenv.ctx.nonNullInputs.push_back(false);
        uenv.ctx.inputTypes.push_back(compiler::TypeFamily::Unknown);
        uenv.keyToOrd.emplace(key, ord);
      }
      out.kind = RexKind::InputRef; out.inputOrdinal = ord; out.column = col;
      return uenv.arena.add(std::move(out));
    }
    if (rn.kind == RexKind::Binary || rn.kind == RexKind::And || rn.kind == RexKind::Or ||
        rn.kind == RexKind::Not || rn.kind == RexKind::IsNull || rn.kind == RexKind::IsNotNull ||
        rn.kind == RexKind::InList) {
      out.args.reserve(rn.args.size());
      for (const RexId a : rn.args) {
        const RexId la = lowerRexForUnbound(q, a, scopeOutputs, uenv, qualifyCols, depth + 1);
        if (!la) return 0;
        out.args.push_back(la);
      }
      return uenv.arena.add(std::move(out));
    }
    if (rn.kind == RexKind::Int64 || rn.kind == RexKind::Double || rn.kind == RexKind::String ||
        rn.kind == RexKind::Boolean || rn.kind == RexKind::Null)
      return uenv.arena.add(std::move(out));
    return 0;
  }

  std::string renderBoundRex(const compiler::ModelStatement &q, RexId rid,
                             const std::vector<ColumnRef> &scopeOutputs,
                             bool qualifyCols) const {
    if (!rid || plan.rex.containsModelRef(rid)) return {};
    bool bad = false;
    auto resolve = [&](std::size_t ord) -> std::string {
      if (ord >= scopeOutputs.size()) { bad = true; return {}; }
      std::string derived = resolveDerivedCol(scopeOutputs[ord]);
      if (!derived.empty()) return derived;
      return ir_render_detail::resolveColumnRefSql(q, scopeOutputs[ord], policy, qualifyCols);
    };
    std::string rendered = renderRexDialectSql(plan.rex, rid, policy, resolve, nullptr);
    return bad ? std::string{} : rendered;
  }

  std::string renderAstCallOrWindow(const compiler::ModelStatement &q,
                                    compiler::ExprId eid,
                                    UnboundEnv &uenv,
                                    bool qualifyCols) {
    if (!eid || eid >= q.expressions.size()) return {};
    const auto &e = q.expressions[eid];
    if (e.kind == compiler::ModelExprKind::Call && e.name.size() == 1) {
      const std::string upName = upperStr(e.name.back());
      if ((e.routineKind == compiler::RoutineKind::Aggregate ||
           upName == "STDDEV" || upName == "STDDEV_POP" || upName == "STDDEV_SAMP" ||
           upName == "VARIANCE" || upName == "VAR_POP" || upName == "VAR_SAMP" ||
           upName == "ARRAY_AGG" || upName == "STRING_AGG" || upName == "GROUP_CONCAT" ||
           upName == "JSON_AGG" || upName == "JSONB_AGG" || upName == "BOOL_AND" ||
           upName == "BOOL_OR" || upName == "EVERY" || upName == "BIT_AND" ||
           upName == "BIT_OR" || upName == "BIT_XOR" || upName == "MEDIAN" ||
           upName == "PERCENTILE_CONT" || upName == "PERCENTILE_DISC") &&
          upName != "COUNT" && upName != "SUM" && upName != "MIN" &&
          upName != "MAX" && upName != "AVG") {
        return {};
      }
      const std::string fn = spec.mapScalarFunction(e.name.back());
      if (upperStr(e.name.back()) == "COUNT" && e.operands.size() == 1 &&
          e.operands[0] && e.operands[0] < q.expressions.size() &&
          q.expressions[e.operands[0]].kind == compiler::ModelExprKind::Star) {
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

    if (e.kind == compiler::ModelExprKind::Window && e.extraOrEmpty().window && !e.operands.empty()) {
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
          for (const RexId rid : n.rexPredicates) {
            auto p = renderBoundRex(q, rid, combined, true);
            if (p.empty()) { err = "join ON expression out of scope"; return {}; }
            onParts.push_back(std::move(p));
          }
        } else {
          UnboundEnv uenv;
          uenv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
          uenv.ctx.unknownAsFalse = true;
          uenv.resolveColOverride = [this](const ColumnRef &col) { return resolveDerivedCol(col); };
          std::vector<ColumnRef> combined = nodeAt(n.inputs[0]).outputs;
          const auto &rOut = nodeAt(n.inputs[1]).outputs;
          combined.insert(combined.end(), rOut.begin(), rOut.end());
          for (const RexId pref : n.rexPredicates) {
            const RexId r = lowerRexForUnbound(q, pref, combined, uenv, true);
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
      auto it = ctePlan.nameByQuery.find(n.workingTableOf);
      if (it == ctePlan.nameByQuery.end()) {
        err = "working table references unknown CTE";
        return {};
      }
      ++leafCount;
      std::string alias;
      if (n.table && *n.table < q.tables.size()) alias = q.tables[*n.table].alias;
      registerDerivedOutputs(n.outputs, alias.empty() ? it->second : alias);
      return policy.quoteIdentifier(it->second) + formatAliasSuffix(alias);
    }

    if (n.kind == RelKind::Subquery && !n.inputs.empty()) {
      ++leafCount;
      std::string alias;
      std::string explicitAlias;
      if (n.table && *n.table < q.tables.size()) {
        const auto &tbl = q.tables[*n.table];
        if (tbl.rowMatch || tbl.pivot || tbl.unpivot || tbl.jsonTable ||
            tbl.inheritance != compiler::TableInheritance::Default || !tbl.columnAliases.empty()) {
          err = "table modifier unsupported in RelToSql";
          return {};
        }
        explicitAlias = tbl.alias;
        alias = tbl.alias.empty() ? nextSubAlias() : tbl.alias;
        auto cteIt = tbl.query ? ctePlan.nameByQuery.find(tbl.query) : ctePlan.nameByQuery.end();
        if (cteIt != ctePlan.nameByQuery.end()) {
          registerDerivedOutputs(n.outputs, explicitAlias.empty() ? cteIt->second : explicitAlias);
          return policy.quoteIdentifier(cteIt->second) + formatAliasSuffix(explicitAlias);
        }
      } else {
        alias = nextSubAlias();
      }
      auto relCteIt = ctePlan.nameByRel.find(n.inputs[0]);
      if (relCteIt != ctePlan.nameByRel.end()) {
        registerDerivedOutputs(n.outputs, explicitAlias.empty() ? relCteIt->second : explicitAlias);
        return policy.quoteIdentifier(relCteIt->second) + formatAliasSuffix(explicitAlias);
      }
      std::string innerErr;
      const std::string subSql = renderBlock(n.inputs[0], false, innerErr);
      if (subSql.empty()) {
        err = innerErr;
        return {};
      }
      const auto &innerOuts = nodeAt(n.inputs[0]).outputs;
      if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql && q.catalogChecked &&
          (n.outputs.size() != innerOuts.size() || !std::equal(n.outputs.begin(), n.outputs.end(), innerOuts.begin(),
              [](const ColumnRef &a, const ColumnRef &b) { return a.name == b.name; }))) {
        err = "subquery column rename requires canonical renderer";
        return {};
      }
      registerDerivedOutputs(n.outputs, alias);
      registerDerivedOutputs(innerOuts, alias);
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
        err = "scan modifier requires canonical renderer";
        return {};
      }
      auto cteIt = tbl.query ? ctePlan.nameByQuery.find(tbl.query) : ctePlan.nameByQuery.end();
      ++leafCount;
      if (cteIt != ctePlan.nameByQuery.end()) {
        registerDerivedOutputs(n.outputs, tbl.alias.empty() ? cteIt->second : tbl.alias);
        return policy.quoteIdentifier(cteIt->second) + formatAliasSuffix(tbl.alias);
      }
      if (tbl.name.empty()) {
        err = "scan table missing name";
        return {};
      }
      return quoteTableParts(tbl.name) + formatAliasSuffix(tbl.alias);
    }

    // Semantic boundary fallback: wrap nested operator chain (e.g. Limit/Aggregate) as derived table.
    if (!isBlockPeelableKind(n.kind) || activeBlocks.count(id) != 0) {
      err = "operator requires canonical renderer";
      return {};
    }
    const auto &derivedOuts = nodeAt(id).outputs;
    std::unordered_set<std::string> seenOutNames;
    for (const auto &outCol : derivedOuts) {
      if (!outCol.name.empty() && !seenOutNames.insert(upperStr(outCol.name)).second) {
        err = "duplicate derived output columns require canonical renderer";
        return {};
      }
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

  bool appendSetOpOrderBy(const RelNode &sortNode, std::string &baseSql, std::string &err) {
    const auto &sq = plan.program.queries[sortNode.query - 1];
    UnboundEnv uenv;
    baseSql += " ORDER BY ";
    for (std::size_t i = 0; i < sortNode.rexKeys.size(); ++i) {
      if (i) baseSql += ", ";
      const auto sortExprId = rexProvenance(plan, sortNode.rexKeys[i]).second;
      const auto &sk = sq.expressions.at(sortExprId);
      std::string kSql;
      if (sk.outputColumn && *sk.outputColumn < sq.projections.size())
        kSql = renderAstCallOrWindow(sq, sq.projections[*sk.outputColumn].expression, uenv, false);
      if (kSql.empty()) kSql = renderAstCallOrWindow(sq, sortExprId, uenv, false);
      if (kSql.empty()) { err = "set-op sort key unsupported"; return false; }
      baseSql += kSql + (sortNode.descending[i] ? " DESC" : " ASC");
    }
    return true;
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
      err = "recursive RelId cycle requires canonical renderer";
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
      err = "typed widening/sampling requires canonical renderer";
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
    if (topNode.kind == RelKind::Values &&
        (!topNode.valueTypes.empty() || topNode.valueCount == 0 ||
         (topNode.valueCount > 1 && !topNode.rexKeys.empty()))) {
      return ir_advanced::renderTypedValuesSql(
          plan, topNode, q, policy,
          topLevel ? nullptr : demandFor(blockRoot, topNode.outputs.size()),
          topLevel, makeAdvancedCallbacks(), err);
    }
    if (topNode.kind == RelKind::SetOperation && topNode.setAlgorithm != SetAlgorithm::Native) {
      return ir_advanced::renderAlternateSetOpSql(
          plan, topNode, policy,
          topLevel ? nullptr : demandFor(blockRoot, topNode.outputs.size()),
          topLevel, makeAdvancedCallbacks(), err);
    }
    if (topNode.kind == RelKind::Values && topNode.inputs.empty() && topNode.valueCount == 1 &&
        !topNode.rexKeys.empty() && topNode.rexKeys.size() == topNode.outputs.size()) {
      UnboundEnv venv;
      venv.ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
      std::string out = "SELECT ";
      for (std::size_t i = 0; i < topNode.rexKeys.size(); ++i) {
        if (i) out += ", ";
        const std::string exprSql = renderAstCallOrWindow(q, rexProvenance(plan, topNode.rexKeys[i]).second, venv, false);
        if (exprSql.empty()) { err = "Values expression requires canonical renderer"; return {}; }
        out += exprSql;
        if (!topNode.outputs[i].name.empty()) out += " AS " + policy.quoteIdentifier(topNode.outputs[i].name);
      }
      if (spec.requiresDualForTablelessSelect) out += " FROM DUAL";
      return out;
    }
    if ((topNode.kind == RelKind::SemiJoin || topNode.kind == RelKind::AntiJoin) &&
        topNode.inputs.size() == 2 && !topNode.rexPredicates.empty() &&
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
        if (piece.empty()) { err = "membership predicate requires canonical renderer"; return {}; }
        predSql += piece;
      }
      const std::string kw = (topNode.kind == RelKind::AntiJoin) ? "NOT EXISTS" : "EXISTS";
      return "SELECT * FROM (" + outerSql + ")" + formatAliasSuffix(nextSubAlias()) +
             " WHERE " + kw + " (SELECT 1 FROM (" + innerSql + ")" +
             formatAliasSuffix(nextSubAlias()) + " WHERE " + predSql + ")";
    }
    if (q.kind != compiler::StatementKind::Select || q.selectInto || q.valuesQuery ||
        !q.distinctOn.empty() || q.qualify || q.prewhere) {
      err = "query clause requires canonical renderer";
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

    if (topNode.kind == RelKind::SetOperation && topNode.inputs.size() >= 2) {
      // Synthesized union-aggregate state outputs require canonical column pruning & state aliases.
      for (const auto &col : topNode.outputs) {
        if (col.name.rfind("aggregate_state_", 0) == 0) {
          err = "union aggregate state requires canonical renderer";
          return {};
        }
      }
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
      std::string setSql;
      for (std::size_t arm = 0; arm < topNode.inputs.size(); ++arm) {
        if (!checkBudget(setSql.size())) { err = errorMsg; return {}; }
        const RelId armId = topNode.inputs[arm];
        const auto &an = nodeAt(armId);
        std::string aSql = renderBlock(armId, false, err);
        if (aSql.empty()) return {};
        if (an.kind == RelKind::Limit || an.kind == RelKind::Sort) aSql = "(" + aSql + ")";
        if (arm) setSql += op;
        setSql += aSql;
      }
      const auto *setDemand = topLevel ? nullptr : demandFor(blockRoot, topNode.outputs.size());
      const bool mustWrapPruned =
          setDemand && (topNode.distinct || topNode.setKind != compiler::SetKind::Union) &&
          std::find(setDemand->begin(), setDemand->end(), false) != setDemand->end();
      if (mustWrapPruned) {
        bool uniqueNames = !topNode.outputs.empty();
        std::unordered_set<std::string> seenNames;
        for (const auto &c : topNode.outputs) {
          if (c.name.empty() || !seenNames.insert(upperStr(c.name)).second) {
            uniqueNames = false;
            break;
          }
        }
        if (uniqueNames) {
          const std::string outerAlias = nextSubAlias();
          std::string wrapped = "SELECT ";
          bool any = false;
          for (std::size_t i = 0; i < topNode.outputs.size(); ++i) {
            if (!(*setDemand)[i]) continue;
            if (any) wrapped += ", ";
            wrapped += policy.quoteIdentifier(outerAlias) + "." +
                       policy.quoteIdentifier(topNode.outputs[i].name);
            any = true;
          }
          if (!any) wrapped += "1";
          return wrapped + " FROM (" + setSql + ")" + formatAliasSuffix(outerAlias);
        }
      }
      return setSql;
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
    RelId projectNodeId = 0;
    const RelNode *havingNode = nullptr;
    const RelNode *aggNode = nullptr;
    const RelNode *whereNode = nullptr;

    if (nodeAt(cur).kind == RelKind::Limit) {
      limitNode = &nodeAt(cur);
      if (limitNode->withTies || !limitNode->rowOffset ||
          !validIntBound(*limitNode->rowOffset) ||
          (limitNode->rowLimit && !validIntBound(*limitNode->rowLimit)) ||
          (!limitNode->rowLimit && !limitNode->rexKeys.empty())) {
        err = "pagination shape requires canonical renderer";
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
          if (sortNode && !appendSetOpOrderBy(*sortNode, baseSql, err)) return {};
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
        if (!appendSetOpOrderBy(*sortNode, baseSql, err)) return {};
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
      projectNodeId = cur;
      projectNode = &nodeAt(cur);
      if (projectNode->kind == RelKind::Calc && !projectNode->rexPredicates.empty())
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
      if (!aggNode->rexGroupingSets.empty()) {
        err = "GROUPING SETS requires canonical renderer";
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
      err = "operator requires canonical renderer";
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
        err = "wildcard modifiers require canonical renderer";
        return {};
      }
      if (p.expression < q.expressions.size() &&
          q.expressions[p.expression].kind == compiler::ModelExprKind::Star) {
        hasWildcardProjection = true;
      }
    }

    std::vector<std::string> selectItems;
    std::vector<std::string> projExprOnly;
    const ir_advanced::DemandMask *projDemand =
        (!topLevel && projectNode != nullptr)
            ? demandFor(projectNodeId, projectNode->outputs.size())
            : nullptr;
    if (projectNode != nullptr && !projectNode->rexKeys.empty() &&
        projectNode->rexKeys.size() == projectNode->outputs.size() && !hasWildcardProjection) {
      for (std::size_t i = 0; i < projectNode->rexKeys.size(); ++i) {
        if (!topLevel && !distinctSelect && projDemand && i < projDemand->size() && !(*projDemand)[i]) {
          projExprOnly.emplace_back();
          continue;
        }
        const RexId kref = projectNode->rexKeys[i];
        const auto [kQuery, kExpr] = rexProvenance(plan, kref);
        if (!kQuery || kQuery > plan.program.queries.size()) {
          err = "invalid projection query binding";
          return {};
        }
        const auto &keyQ = plan.program.queries[kQuery - 1];
        if (!kExpr || kExpr >= keyQ.expressions.size()) {
          err = "invalid projection expression binding";
          return {};
        }
        const auto &pe = keyQ.expressions[kExpr];
        std::string exprSql;
        if (pe.kind == compiler::ModelExprKind::Star) {
          exprSql = (pe.name.size() >= 2)
                        ? (policy.quoteIdentifier(pe.name[pe.name.size() - 2]) + ".*")
                        : "*";
          selectItems.push_back(exprSql);
          projExprOnly.push_back(exprSql);
          continue;
        }
        if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql &&
            policy.isExactPostgreSql &&
            q.catalogChecked && pe.kind == compiler::ModelExprKind::Cast) {
          err = "PostgreSQL CAST projection requires canonical renderer";
          return {};
        }
        const bool isAggCall =
            pe.kind == compiler::ModelExprKind::Call &&
            (pe.routineKind == compiler::RoutineKind::Aggregate ||
             (!pe.name.empty() && upperStr(pe.name.back()) == "COUNT"));
        if (keyQ.id == q.id && q.catalogChecked &&
            !plan.rex.containsModelRef(kref) &&
            pe.kind != compiler::ModelExprKind::Window && !isAggCall) {
          exprSql = renderBoundRex(q, kref, projInputCols, qualifyCols);
        }
        if (exprSql.empty()) {
          exprSql = renderAstCallOrWindow(keyQ, kExpr, uenv, qualifyCols);
        }
        if (exprSql.empty()) {
          err = "projection unsupported in RelToSql";
          return {};
        }
        projExprOnly.push_back(exprSql);
        std::string alias;
        if (topLevel && projectNode->rexKeys.size() == q.projections.size() && i < q.projections.size() &&
            !q.projections[i].alias.empty()) {
          alias = q.projections[i].alias;
        } else if (!topLevel) {
          const std::string &outName = projectNode->outputs[i].name;
          if (!outName.empty() && outName != "expression") {
            if (pe.kind != compiler::ModelExprKind::Name) {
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
      if (selectItems.empty() && !topLevel && projDemand) {
        selectItems.emplace_back("1");
      }
    } else if (!topLevel && hasWildcardProjection && projectNode != nullptr &&
               !distinctSelect && projDemand != nullptr && !projectNode->outputs.empty()) {
      for (std::size_t i = 0; i < projectNode->outputs.size(); ++i) {
        if (!(*projDemand)[i]) {
          projExprOnly.emplace_back();
          continue;
        }
        const auto &outCol = projectNode->outputs[i];
        if (outCol.name.empty()) { err = "derived block output lacks column name"; return {}; }
        std::string exprSql = resolveDerivedCol(outCol);
        if (exprSql.empty())
          exprSql = ir_render_detail::resolveColumnRefSql(q, outCol, policy, qualifyCols && leafCount > 1);
        if (exprSql.empty()) { err = "derived block output requires canonical renderer"; return {}; }
        projExprOnly.push_back(exprSql);
        selectItems.push_back(std::move(exprSql));
      }
      if (selectItems.empty()) selectItems.emplace_back("1");
    } else if (!topLevel && projectNode == nullptr) {
      const ir_advanced::DemandMask *blockDemand = demandFor(blockRoot, topNode.outputs.size());
      if (!blockDemand && optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql && q.catalogChecked) {
        const bool hasUnusedCol = std::any_of(topNode.outputs.begin(), topNode.outputs.end(),
            [&](const ColumnRef &outCol) {
              return std::none_of(q.expressions.begin(), q.expressions.end(),
                  [&](const compiler::ModelExpression &e) {
                    if (!e.binding || e.binding->scope != outCol.query || e.binding->table != outCol.table)
                      return false;
                    if (e.binding->table >= q.tables.size()) return false;
                    const auto &def = q.tables[e.binding->table].definition;
                    return def && e.binding->column < def->columns.size() &&
                           def->columns[e.binding->column].name == outCol.name;
                  });
            });
        if (hasUnusedCol) {
          err = "derived block exposes unused table column; requires canonical renderer";
          return {};
        }
      }
      if (topNode.outputs.empty()) {
        err = "derived block output lacks column list";
        return {};
      }
      // Derived block without Project emits only demanded outputs, never outer q.projections.
      for (std::size_t i = 0; i < topNode.outputs.size(); ++i) {
        if (!distinctSelect && blockDemand && !(*blockDemand)[i]) {
          projExprOnly.emplace_back();
          continue;
        }
        const auto &outCol = topNode.outputs[i];
        if (outCol.name.empty()) { err = "derived block output lacks column name"; return {}; }
        std::string exprSql = resolveDerivedCol(outCol);
        if (exprSql.empty())
          exprSql = ir_render_detail::resolveColumnRefSql(q, outCol, policy, qualifyCols && leafCount > 1);
        if (exprSql.empty()) { err = "derived block output requires canonical renderer"; return {}; }
        projExprOnly.push_back(exprSql);
        selectItems.push_back(std::move(exprSql));
      }
      if (selectItems.empty()) selectItems.emplace_back("1");
    } else {
      for (std::size_t i = 0; i < q.projections.size(); ++i) {
        const auto &p = q.projections[i];
        const auto &pe = q.expressions.at(p.expression);
        std::string exprSql;
        if (pe.kind == compiler::ModelExprKind::Star) {
          exprSql = (pe.name.size() >= 2)
                        ? (policy.quoteIdentifier(pe.name[pe.name.size() - 2]) + ".*")
                        : "*";
          selectItems.push_back(exprSql);
          projExprOnly.push_back(exprSql);
          continue;
        }
        if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql &&
            policy.isExactPostgreSql &&
            q.catalogChecked && pe.kind == compiler::ModelExprKind::Cast) {
          err = "PostgreSQL CAST projection requires canonical renderer";
          return {};
        }
        const bool isAggCall =
            pe.kind == compiler::ModelExprKind::Call &&
            (pe.routineKind == compiler::RoutineKind::Aggregate ||
             (!pe.name.empty() && upperStr(pe.name.back()) == "COUNT"));
        if (q.catalogChecked && projectNode && i < projectNode->rexKeys.size() &&
            !plan.rex.containsModelRef(projectNode->rexKeys[i]) &&
            pe.kind != compiler::ModelExprKind::Window && !isAggCall) {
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
    if (whereNode && !whereNode->rexPredicates.empty()) {
      const auto &wInputs = whereNode->inputs.size() == 1 ? nodeAt(whereNode->inputs[0]).outputs : emptyCols;
      std::vector<std::string> parts;
      if (q.catalogChecked && isFullySelfContainedRex(plan.rex, whereNode->rexPredicates)) {
        for (const RexId rid : whereNode->rexPredicates) {
          const auto &rn = plan.rex.get(rid);
          if (rn.kind == RexKind::Boolean && rn.boolValue) continue;
          auto p = renderBoundRex(q, rid, wInputs, qualifyCols);
          if (p.empty()) { err = "WHERE predicate out of scope"; return {}; }
          parts.push_back(std::move(p));
        }
      } else {
        std::vector<RexId> rawTerms;
        for (const RexId pref : whereNode->rexPredicates) {
          const RexId r = lowerRexForUnbound(q, pref, wInputs, uenv, qualifyCols);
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
    if (aggNode && !aggNode->rexKeys.empty()) {
      const auto &gInputs = aggNode->inputs.size() == 1 ? nodeAt(aggNode->inputs[0]).outputs : emptyCols;
      groupSql = " GROUP BY ";
      for (std::size_t i = 0; i < aggNode->rexKeys.size(); ++i) {
        if (i) groupSql += ", ";
        std::string gSql;
        const RexId gk = aggNode->rexKeys[i];
        const auto gEid = rexProvenance(plan, gk).second;
        const compiler::ModelExpression *gkExpr =
            (gEid && gEid < q.expressions.size()) ? &q.expressions[gEid] : nullptr;
        if (gkExpr && gkExpr->outputColumn && *gkExpr->outputColumn < projExprOnly.size()) {
          gSql = projExprOnly[*gkExpr->outputColumn];
        } else if (q.catalogChecked && !plan.rex.containsModelRef(gk)) {
          gSql = renderBoundRex(q, gk, gInputs, qualifyCols);
        } else {
          gSql = renderAstCallOrWindow(q, gEid, uenv, qualifyCols);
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
        for (const RexId rid : havingNode->rexPredicates) {
          auto hp = renderBoundRex(q, rid, hInputs, qualifyCols);
          if (hp.empty()) { err = "HAVING predicate out of scope"; return {}; }
          hParts.push_back(std::move(hp));
        }
      } else {
        for (const RexId pref : havingNode->rexPredicates) {
          std::string hp = renderAstCallOrWindow(q, rexProvenance(plan, pref).second, uenv, qualifyCols);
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
      if (sortNode->rexKeys.empty() || sortNode->rexKeys.size() != sortNode->descending.size() ||
          sortNode->rexKeys.size() != sortNode->nullOrdering.size()) {
        err = "incomplete sort metadata";
        return {};
      }
      orderSql = " ORDER BY ";
      const auto &sInputs = sortNode->inputs.size() == 1 ? nodeAt(sortNode->inputs[0]).outputs : emptyCols;
      for (std::size_t i = 0; i < sortNode->rexKeys.size(); ++i) {
        if (i) orderSql += ", ";
        std::string keySql;
        const RexId rx = sortNode->rexKeys[i];
        const auto sortExprId = rexProvenance(plan, rx).second;
        const compiler::ModelExpression *skExpr =
            (sortExprId && sortExprId < q.expressions.size()) ? &q.expressions[sortExprId] : nullptr;
        if (skExpr && skExpr->outputColumn && *skExpr->outputColumn < projExprOnly.size()) {
          keySql = projExprOnly[*skExpr->outputColumn];
        } else if (q.catalogChecked && !plan.rex.containsModelRef(rx)) {
          const auto &rn = plan.rex.get(rx);
          if (rn.kind == RexKind::InputRef && rn.inputOrdinal < projExprOnly.size())
            keySql = projExprOnly[rn.inputOrdinal];
          else
            keySql = renderBoundRex(q, rx, sInputs, qualifyCols);
        } else {
          keySql = renderAstCallOrWindow(q, sortExprId, uenv, qualifyCols);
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
        if (policy.supportsNullsOrdering && (nullOrd == "FIRST" || nullOrd == "LAST")) {
          const auto &rs = compiler::dialectRenderSpec(spec.profile);
          const std::string rendered = rs.renderNullsOrder(nullOrd == "FIRST");
          if (!rendered.empty()) orderSql += " " + rendered;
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
      sql += compiler::dialectRenderSpec(spec.profile)
                 .renderPagination(static_cast<std::int64_t>(*limitNode->rowLimit), std::nullopt) +
             " ";
    for (std::size_t i = 0; i < selectItems.size(); ++i) {
      if (i) sql += ", ";
      sql += selectItems[i];
    }
    sql += fromSql + whereSql + groupSql + havingSql + orderSql + pageSql;
    return sql;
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
    if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) {
      for (const auto &proj : pq.projections) {
        if (!proj.expression || proj.expression >= pq.expressions.size()) continue;
        const auto &e = pq.expressions[proj.expression];
        if (!e.binding || e.binding->scope != pq.id || e.binding->table >= pq.tables.size()) continue;
        const auto &def = pq.tables[e.binding->table].definition;
        if (def && e.binding->column < def->columns.size() &&
            def->columns[e.binding->column].postgresGenerated == compiler::PostgresGeneratedStorage::Virtual) {
          return decline("PostgreSQL virtual generated column requires canonical renderer");
        }
      }
    }
  }

  const RelNode &rootNode = plan.nodes.at(root);
  if (!rootNode.query || rootNode.query > plan.program.queries.size())
    return decline("root relation missing query binding");

  MultiBlockCtx ctx{plan, spec, optimizerDialectPolicy(target), {}, {}, {}, {}, 0, {}, 0, 0, &options, false, false, {}};
  std::string cteErr;
  if (!ir_advanced::discoverCtes(plan, root, options, ctx.ctePlan, cteErr)) {
    const auto code = (options.shouldStop && options.shouldStop()) ||
                              cteErr == "relational SQL generation cancelled"
                          ? DiagnosticCode::Stopped
                          : (cteErr == "relational SQL visit limit exceeded" ||
                                     cteErr == "relational SQL byte limit exceeded"
                                 ? DiagnosticCode::ResourceLimit
                                 : DiagnosticCode::UnsupportedSyntax);
    return decline(cteErr.empty() ? "CTE discovery failed" : cteErr, code);
  }
  if (ctx.ctePlan.hasRecursive || plan.program.queries[rootNode.query - 1].recursiveWith)
    return decline("recursive CTE query requires canonical renderer",
                   DiagnosticCode::UnsupportedSyntax);
  for (const auto &cte : ctx.ctePlan.ctes) {
    if (cte.name.rfind("quesail_shared_", 0) == 0)
      return decline("shared materialized CTE requires canonical renderer",
                     DiagnosticCode::UnsupportedSyntax);
  }
  ctx.demandMap = ir_advanced::computeColumnDemand(plan, root, ctx.ctePlan);

  std::string withPrefix;
  if (!ir_advanced::emitWithPrefix(plan, ctx.ctePlan, ctx.policy, ctx.makeAdvancedCallbacks(), withPrefix, cteErr)) {
    const auto code = ctx.stopped || cteErr == "relational SQL generation cancelled"
                          ? DiagnosticCode::Stopped
                          : (ctx.resourceLimited || cteErr == "relational SQL visit limit exceeded" ||
                                     cteErr == "relational SQL byte limit exceeded"
                                 ? DiagnosticCode::ResourceLimit
                                 : DiagnosticCode::UnsupportedSyntax);
    return decline(cteErr.empty() ? "CTE body unsupported in RelToSql" : cteErr, code);
  }

  std::string err;
  std::string mainSql = ctx.renderBlock(root, true, err);
  if (mainSql.empty()) {
    const auto code = ctx.stopped ? DiagnosticCode::Stopped
                                  : (ctx.resourceLimited ? DiagnosticCode::ResourceLimit
                                                         : DiagnosticCode::UnsupportedSyntax);
    return decline(err.empty() ? "query shape requires canonical renderer" : err, code);
  }
  const std::string fullSql = withPrefix + mainSql + ";";
  if (fullSql.size() > options.maxBytes)
    return decline("relational SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
  return {fullSql, {}};
}

compiler::GeneratedSql renderUnifiedRelSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options, PlanSqlStyle style) {
  if (style != PlanSqlStyle::CanonicalSubquery) {
    auto flat = renderMultiBlockRelSql(plan, root, target, options);
    if (style == PlanSqlStyle::MultiBlockOnly || flat.ok() ||
        (!flat.diagnostics.empty() &&
         flat.diagnostics.front().code == compiler::DiagnosticCode::Stopped))
      return flat;
  }
  return ir_canonical_detail::renderCanonicalRelSql(plan, root, target, options);
}

} // namespace quesail::sql::optimizer
