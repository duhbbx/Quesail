#include "memo_internal.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

PlanId Memo::append(PhysicalNode n) {
  if (physical->nodes.size() >= c.options.maxExpressions * 4)
    throw MemoLimit{};
  if(n.group && n.group<groups.size()) {
    const auto &bounds=groups[n.group].bounds;n.rows=std::max(n.rows,double(bounds.minimum));
    if(bounds.maximum)n.rows=std::min(n.rows,double(*bounds.maximum));
  }
  n.total = n.self;
  std::set<PlanId> materializations;
  for (auto input:n.inputs) {
    const auto &source=physical->nodes.at(input);
    const auto &rel=node(source.logical);
    if (n.kind==PhysicalKind::Append && rel.kind==RelKind::Subquery && rel.materialized &&
        !materializations.insert(input).second) {
      const auto bytes=source.rows*source.rowBytes;
      n.total=plus(n.total,{source.rows*.01,
          bytes>c.options.memoryBytes?bytes/c.options.pageBytes:0.,0.});
    } else {
      n.total=plus(n.total,source.total);
    }
  }
  c.charge(sizeof(n) + n.inputs.size() * sizeof(PlanId) + n.object.size() +
           n.index.size() + n.description.size() +
           n.rexPredicates.size() * sizeof(RexId) +
           n.ordering.size() * sizeof(ColumnRef) +
           n.orderKeys.size() * sizeof(OrderKey) +
           n.scanOrdinals.size() * sizeof(std::size_t));
  physical->nodes.push_back(std::move(n));
  ++physicalCount;
  return PlanId(physical->nodes.size() - 1);
}

std::vector<OrderKey> Memo::orderingKeys(const RelNode &n) {
  std::vector<OrderKey> out;
  const std::vector<ColumnRef> emptyCols;
  const auto &inCols = n.inputs.empty() ? emptyCols : node(n.inputs.front()).outputs;
  for (std::size_t i = 0; i < n.rexKeys.size(); ++i) {
    auto col = rexResolveColumn(logical.rex, n.rexKeys[i], inCols);
    if (!col) col = resolveColumn(logical, n.rexKeys[i]);
    if (!col) return {};
    out.push_back(OrderKey{std::move(*col), i < n.descending.size() && n.descending[i],
                           i < n.nullOrdering.size() ? n.nullOrdering[i] : std::string{}});
  }
  return out;
}

std::vector<OrderKey> Memo::ascendingOrderingKeys(const RelNode &n) {
  auto keys = orderingKeys(n);
  for (const auto &k : keys)
    if (k.descending || !k.nullOrdering.empty())
      return {};
  return keys;
}

bool Memo::ordered(const std::vector<OrderKey> &offered,
               const std::vector<OrderKey> &required) {
  return !required.empty() && offered.size() >= required.size() &&
         std::equal(required.begin(), required.end(), offered.begin(),
                    sameOrderKey);
}

bool Memo::equijoin(const RelNode &n) {
  if (n.inputs.size() != 2 || n.rexPredicates.empty()) return false;
  const auto &lc = node(n.inputs[0]).outputs, &rc = node(n.inputs[1]).outputs;
  for (const RexId rid : n.rexPredicates)
    if (rexEqualityColumns(logical, rid, lc, rc)) return true;
  auto left = tables(n.inputs[0]), right = tables(n.inputs[1]);
  std::vector<ColumnRef> combined = lc; combined.insert(combined.end(), rc.begin(), rc.end());
  auto matchSides = [&](const std::optional<ColumnRef> &a, const std::optional<ColumnRef> &b) {
    return a && b && ((left.count({a->query, a->table}) && right.count({b->query, b->table})) ||
                      (right.count({a->query, a->table}) && left.count({b->query, b->table})));
  };
  for (auto p : n.rexPredicates) {
    if (const auto [pq, pe] = rexProvenance(logical, p); rexExprFlags(logical, p).hasModel)
      if (const auto &e = exprAt(logical, pq, pe); e.kind == ExprKind::Binary && e.value == "=" && e.operands.size() == 2 &&
          matchSides(resolveColumn(logical, rexForChildExpr(logical, p, e.operands[0])),
                     resolveColumn(logical, rexForChildExpr(logical, p, e.operands[1])))) return true;
    const auto &rn = logical.rex.get(p);
    if (rn.kind == RexKind::Binary && rn.text == "=" && rn.args.size() == 2) {
      auto colOf = [&](RexId x) { auto c = rexResolveColumn(logical.rex, x, combined); return c ? c : resolveColumn(logical, x); };
      if (matchSides(colOf(rn.args[0]), colOf(rn.args[1]))) return true;
    }
  }
  return false;
}

std::optional<MergeJoinOrder> Memo::mergeJoinOrder(
      const RelNode &join,const std::vector<OrderKey> &requestedKeys) {
  for (const auto &k : requestedKeys)
    if (k.descending || !k.nullOrdering.empty())
      return {};
  const auto requested = orderKeysToColumns(requestedKeys);
  using compiler::Dialect;
  if (logical.program.sourceDialect!=Dialect::PostgreSQL || join.kind!=RelKind::Join ||
      join.inputs.size()!=2 || join.fixedOrder || join.distinct || join.correlated ||
      join.rexPredicates.empty() || join.rexPredicates.size()>8 ||
      (join.join!=JoinKind::Inner && join.join!=JoinKind::Left && join.join!=JoinKind::Right) ||
      !query(join.query).catalogChecked)
    return {};
  const auto *lhs=properties(join.inputs[0]), *rhs=properties(join.inputs[1]);
  if (!lhs || !rhs || lhs->mayHaveEffects || rhs->mayHaveEffects) return {};
  const auto inOutput=[](const RelNode &n,const ColumnRef &field) {
    return std::count_if(n.outputs.begin(),n.outputs.end(),
        [&](const auto &column){return sameColumn(column,field);})==1;
  };
  const auto &left=node(join.inputs[0]), &right=node(join.inputs[1]);
  std::vector<std::array<ColumnRef,2>> pairs;
  c.charge(join.rexPredicates.size()*(sizeof(pairs.front())+2*sizeof(ColumnRef)+sizeof(std::size_t)+sizeof(bool)));
  for (auto ref:join.rexPredicates) {
    c.stop();
    auto pair=integerEqualityColumns(logical,ref,IntegerEquality::ExactSigned);
    if (!rexBelongsToQuery(logical,ref,join.query) || !pair) return {};
    auto &a=pair->first;
    auto &b=pair->second;
    if (inOutput(right,a) && inOutput(left,b)) std::swap(a,b);
    if (!inOutput(left,a) || !inOutput(right,b) || inOutput(right,a) || inOutput(left,b) ||
        !inOutput(join,a) || !inOutput(join,b) ||
        std::any_of(pairs.begin(),pairs.end(),[&](const auto &old) {
          return sameColumn(old[0],a) || sameColumn(old[1],b);
        })) return {};
    pairs.push_back({std::move(a),std::move(b)});
  }
  MergeJoinOrder out;
  out.outputSide=join.join==JoinKind::Right?1:0;
  std::vector<std::size_t> prefix;
  const auto match=[&](std::size_t side) {
    prefix.clear();
    for (const auto &column:requested) {
      const auto found=std::find_if(pairs.begin(),pairs.end(),
          [&](const auto &pair){return sameColumn(pair[side],column);});
      if (found==pairs.end()) return false;
      const auto slot=static_cast<std::size_t>(found-pairs.begin());
      if (std::find(prefix.begin(),prefix.end(),slot)!=prefix.end()) return false;
      prefix.push_back(slot);
    }
    return true;
  };
  if (!match(out.outputSide)) {
    if (join.join==JoinKind::Inner && match(1)) out.outputSide=1;
    else prefix.clear();
  }
  for (std::size_t i=0;i<pairs.size();++i)
    if (std::find(prefix.begin(),prefix.end(),i)==prefix.end()) prefix.push_back(i);
  for (auto slot:prefix) {
    out.keys[0].push_back(std::move(pairs[slot][0]));
    out.keys[1].push_back(std::move(pairs[slot][1]));
  }
  return out;
}

PhysicalNode Memo::mergeJoin(const RelNode &join,PhysicalNode base,const MergeJoinOrder &order) {
  for (std::size_t side=0;side<order.keys.size();++side)
    base.inputs[side]=solve(intern(join.inputs[side]),columnsToOrderKeys(order.keys[side]));
  base.kind=PhysicalKind::MergeJoin;
  assignNodeOrdering(base, columnsToOrderKeys(order.keys[order.outputSide]));
  const auto &left=physical->nodes.at(base.inputs[0]), &right=physical->nodes.at(base.inputs[1]);
  const auto outer=order.outputSide;
  const auto inner=1-outer;
  const auto &build=physical->nodes.at(base.inputs[inner]);
  base.buildLeft=inner==0;
  const auto *outerFacts=properties(join.inputs[outer]);
  const auto *innerFacts=properties(join.inputs[inner]);
  double distinct=1;
  for (const auto &key:order.keys[inner]) {
    const auto estimate=ndv(key);
    distinct=std::max(distinct,estimate.first);
    base.assumedStatistics|=estimate.second;
  }
  const auto oneOrKey=[](const RelProperties *facts,const std::vector<ColumnRef> &keys) {
    return facts && ((facts->rows.maximum && *facts->rows.maximum<=1) ||
        coversNonNullUniqueKey(*facts,keys));
  };
  const bool single=oneOrKey(outerFacts,order.keys[outer]);
  const bool unique=oneOrKey(innerFacts,order.keys[inner]);
  const auto runRows=single || unique ? std::min(1.0,build.rows)
      : std::clamp(build.rows/distinct,0.0,build.rows);
  const auto bytes=bounded(left.rowBytes+right.rowBytes+runRows*build.rowBytes);
  base.self.cpu=bounded((left.rows+right.rows)*join.rexPredicates.size()+base.rows);
  base.self.memory=std::min(bytes,c.options.memoryBytes);
  base.self.io=bytes>c.options.memoryBytes?bounded(2*bytes/c.options.pageBytes):0;
  base.description=base.self.io>0
      ?"merge ordered integer keys; estimated duplicate run spills"
      :"merge ordered integer keys; retain only the current duplicate run";
  return base;
}

bool Memo::isRankingWindowName(std::string upperName) {
  return upperName == "ROW_NUMBER" || upperName == "RANK" || upperName == "DENSE_RANK";
}

std::optional<TopNPerGroupInfo> Memo::detectTopNPerGroup(const RelNode &filterNode,
                                                      double fallbackInputRows) {
  if (!dialectPolicy.supportsTopNPerGroupPushdown ||
      filterNode.kind != RelKind::Filter || filterNode.inputs.size() != 1 ||
      filterNode.rexPredicates.empty())
    return {};

  RelId cur = filterNode.inputs.front();
  const RelNode *projectNode = nullptr;
  const RelNode *windowNode = nullptr;
  RelId windowId = 0;
  for (int depth = 0; depth < 6; ++depth) {
    const auto &r = node(cur);
    if (r.kind == RelKind::Window) {
      windowNode = &r;
      windowId = cur;
      break;
    }
    if ((r.kind == RelKind::Project || r.kind == RelKind::Subquery ||
         r.kind == RelKind::Rename || r.kind == RelKind::Coerce) &&
        r.inputs.size() == 1 && !r.materialized && !r.correlated && !r.scalar) {
      if (r.kind == RelKind::Project && !projectNode)
        projectNode = &r;
      cur = r.inputs.front();
      continue;
    }
    break;
  }
  if (!windowNode || windowNode->inputs.size() != 1)
    return {};

  std::vector<RexId> rankWindows;
  for (const auto &wg : windowNode->windowGroups) {
    for (const auto wref : wg.functions) {
      if (const auto [wq, weid] = rexProvenance(logical, wref); rexExprFlags(logical, wref).hasModel)
        if (const auto &we = exprAt(logical, wq, weid); we.kind == ExprKind::Window && !we.operands.empty())
          if (const auto &call = exprAt(logical, wq, we.operands.front()); !call.name.empty() && isRankingWindowName(uppercase(call.name.back())))
            rankWindows.push_back(wref);
    }
  }
  if (rankWindows.empty())
    return {};

  auto isRankColumn = [&](const ColumnRef &col) -> std::optional<RexId> {
    if (projectNode) {
      const std::size_t n = std::min(projectNode->outputs.size(), projectNode->rexKeys.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (projectNode->outputs[i].name != col.name &&
            !sameColumn(projectNode->outputs[i], col))
          continue;
        const auto kref = projectNode->rexKeys[i];
        if (const auto [kq, keid] = rexProvenance(logical, kref); rexExprFlags(logical, kref).hasModel)
          if (const auto &ke = exprAt(logical, kq, keid); ke.kind == ExprKind::Window && !ke.operands.empty())
            if (const auto &call = exprAt(logical, kq, ke.operands.front()); !call.name.empty() && isRankingWindowName(uppercase(call.name.back())))
              return kref;
      }
    }
    return {};
  };

  std::optional<std::size_t> bestLimit;
  std::optional<RexId> matchedWindow;
  for (const auto pred : filterNode.rexPredicates) {
    if (!rexExprFlags(logical, pred).hasModel) continue;
    const auto [pq, pe] = rexProvenance(logical, pred); const auto &ep = exprAt(logical, pq, pe);
    if (ep.kind != ExprKind::Binary || ep.operands.size() != 2) continue;
    const RexId lhs = rexForChildExpr(logical, pred, ep.operands[0]);
    const RexId rhs = rexForChildExpr(logical, pred, ep.operands[1]);
    auto a = resolveColumn(logical, lhs);
    auto b = resolveColumn(logical, rhs);
    std::string op = ep.value;
    std::optional<ColumnRef> col;
    std::optional<double> num;
    if (a && !b) {
      col = a;
      num = numericLiteral(rhs);
    } else if (b && !a) {
      col = b;
      num = numericLiteral(lhs);
      op = (op == "<") ? ">" : (op == "<=") ? ">=" : (op == ">") ? "<"
         : (op == ">=") ? "<=" : op;
    }
    if (!col || !num || !std::isfinite(*num))
      continue;
    const auto winExpr = isRankColumn(*col);
    if (!winExpr)
      continue;
    std::optional<std::size_t> lim;
    if (op == "<=" && *num >= 1.0 && *num <= 10000.0)
      lim = static_cast<std::size_t>(std::floor(*num));
    else if (op == "<" && *num > 1.0 && *num <= 10001.0) {
      const double ceilMinus = std::ceil(*num) - 1.0;
      if (ceilMinus >= 1.0)
        lim = static_cast<std::size_t>(ceilMinus);
    } else if (op == "=" && std::floor(*num) == 1.0 && *num == 1.0) {
      lim = 1;
    }
    if (lim && (!bestLimit || *lim < *bestLimit)) {
      bestLimit = *lim;
      matchedWindow = *winExpr;
    }
  }
  if (!bestLimit || !matchedWindow)
    return {};

  double partEst = 1.0;
  if (!rexExprFlags(logical, *matchedWindow).hasModel) return {};
  const auto [wq, weid] = rexProvenance(logical, *matchedWindow); const auto &we = exprAt(logical, wq, weid);
  const std::size_t partCount =
      we.extraOrEmpty().window ? we.extraOrEmpty().window->partitions : 0;
  for (std::size_t pIdx = 0; pIdx < partCount && 1 + pIdx < we.operands.size(); ++pIdx) {
    const RexId pRef = rexForChildExpr(logical, *matchedWindow, we.operands[1 + pIdx]);
    if (const auto pCol = resolveColumn(logical, pRef)) {
      partEst = std::min(std::max(1.0, fallbackInputRows),
                         partEst * ndv(*pCol).first);
    } else {
      partEst = std::min(std::max(1.0, fallbackInputRows),
                         partEst * std::sqrt(std::max(1.0, fallbackInputRows)));
    }
  }
  partEst = std::clamp(partEst, 1.0, std::max(1.0, fallbackInputRows));
  return TopNPerGroupInfo{windowId, *bestLimit, partEst};
}

std::pair<std::size_t, std::size_t> Memo::estimatePrunedPartitions(
      const TableStatistics &t, QueryId scanQuery, std::size_t scanTable,
      const RelNode &filterNode) {
  if (!dialectPolicy.supportsPartitionPruning || !t.partitioning ||
      t.partitioning->totalPartitions <= 1)
    return {0, 0};
  const std::size_t total = t.partitioning->totalPartitions;
  const std::string &partCol = t.partitioning->column;
  if (partCol.empty())
    return {total, total};

  bool matchedAny = false;
  std::optional<double> minVal, maxVal;
  bool minIncl = true, maxIncl = true;
  std::vector<std::string> allowedList;
  bool hasExactOrIn = false;
  std::size_t exactInCount = total;
  double rangeSel = 1.0;

  auto matchScanPartCol = [&](const ColumnRef &col) {
    return col.query == scanQuery && col.table == scanTable && col.name == partCol;
  };
  auto applyBound = [&](const std::string &op, RexId litRef, RexId predRef) {
    matchedAny = true;
    if (op == "=") {
      if (const auto k = literalKey(litRef)) {
        hasExactOrIn = true;
        exactInCount = std::min<std::size_t>(exactInCount, 1);
        allowedList = {*k};
      }
      if (const auto num = numericLiteral(litRef)) {
        minVal = minVal ? std::max(*minVal, *num) : *num;
        maxVal = maxVal ? std::min(*maxVal, *num) : *num;
        minIncl = true;
        maxIncl = true;
      }
    } else if (const auto num = numericLiteral(litRef)) {
      if (op == ">" || op == ">=") {
        if (!minVal || *num > *minVal) {
          minVal = *num;
          minIncl = (op == ">=");
        }
      } else if (op == "<" || op == "<=") {
        if (!maxVal || *num < *maxVal) {
          maxVal = *num;
          maxIncl = (op == "<=");
        }
      }
      rangeSel = std::min(rangeSel, selectivity(predRef).first);
    }
  };

  for (const auto pred : filterNode.rexPredicates) {
    if (!rexExprFlags(logical, pred).hasModel) continue;
    const auto [pq, pe] = rexProvenance(logical, pred); const auto &e = exprAt(logical, pq, pe);
    if (e.kind == ExprKind::Binary && e.operands.size() == 2) {
      const RexId lhs = rexForChildExpr(logical, pred, e.operands[0]);
      const RexId rhs = rexForChildExpr(logical, pred, e.operands[1]);
      auto a = resolveColumn(logical, lhs);
      auto b = resolveColumn(logical, rhs);
      if (a && !b && matchScanPartCol(*a)) {
        applyBound(e.value, rhs, pred);
      } else if (b && !a && matchScanPartCol(*b)) {
        const std::string flipped = e.value == "<" ? ">" : e.value == "<=" ? ">="
                                  : e.value == ">" ? "<" : e.value == ">=" ? "<=" : e.value;
        applyBound(flipped, lhs, pred);
      }
    } else if (e.kind == ExprKind::Between && !e.query &&
               e.value == "BETWEEN" && e.operands.size() == 3) {
      auto col = resolveColumn(logical, rexForChildExpr(logical, pred, e.operands[0]));
      auto low = numericLiteral(rexForChildExpr(logical, pred, e.operands[1]));
      auto high = numericLiteral(rexForChildExpr(logical, pred, e.operands[2]));
      if (col && matchScanPartCol(*col) && low && high) {
        matchedAny = true;
        if (!minVal || *low > *minVal) { minVal = *low; minIncl = true; }
        if (!maxVal || *high < *maxVal) { maxVal = *high; maxIncl = true; }
        rangeSel = std::min(rangeSel, selectivity(pred).first);
      }
    } else if (e.kind == ExprKind::In && !e.query &&
               e.value == "IN" && e.operands.size() >= 2) {
      auto col = resolveColumn(logical, rexForChildExpr(logical, pred, e.operands[0]));
      if (col && matchScanPartCol(*col)) {
        std::vector<std::string> keys;
        bool allKnown = true;
        for (std::size_t idx = 1; idx < e.operands.size(); ++idx) {
          if (const auto k = literalKey(rexForChildExpr(logical, pred, e.operands[idx])))
            keys.push_back(*k);
          else
            allKnown = false;
        }
        if (allKnown && !keys.empty()) {
          matchedAny = true;
          hasExactOrIn = true;
          exactInCount = std::min(exactInCount, keys.size());
          allowedList = std::move(keys);
        }
      }
    }
  }
  if (!matchedAny)
    return {total, total};

  if (!t.partitioning->partitions.empty()) {
    std::size_t hits = 0;
    for (const auto &part : t.partitioning->partitions) {
      bool ok = true;
      if (maxVal && part.lowerInclusive) {
        if (maxIncl ? (*maxVal < *part.lowerInclusive)
                    : (*maxVal <= *part.lowerInclusive))
          ok = false;
      }
      if (ok && minVal && part.upperExclusive) {
        if (*minVal >= *part.upperExclusive)
          ok = false;
      }
      if (ok && !part.listValues.empty() && !allowedList.empty()) {
        const bool anyMatch = std::any_of(allowedList.begin(), allowedList.end(),
            [&](const std::string &v) {
              return std::find(part.listValues.begin(), part.listValues.end(), v) !=
                     part.listValues.end();
            });
        if (!anyMatch)
          ok = false;
      }
      if (ok)
        ++hits;
    }
    return {std::min(hits, total), total};
  }

  if (hasExactOrIn)
    return {std::min(exactInCount, total), total};
  const std::size_t est = std::clamp<std::size_t>(
      static_cast<std::size_t>(std::ceil(double(total) * rangeSel)), 1, total);
  return {est, total};
}


PlanId Memo::enforce(PlanId input, const std::vector<OrderKey> &required) {
  if (required.empty() || ordered(physical->nodes[input].orderKeys, required))
    return input;
  const auto original = physical->nodes[input];
  PhysicalNode sort;
  sort.kind = PhysicalKind::Sort;
  sort.group = original.group;
  sort.logical = original.logical;
  sort.inputs = {input};
  sort.rows = original.rows;
  sort.rowBytes = original.rowBytes;
  sort.distribution = original.distribution;
  sort.assumedStatistics = original.assumedStatistics;
  assignNodeOrdering(sort, required);
  sort.self.cpu = sort.rows * std::log2(std::max(2.0, sort.rows));
  sort.self.memory = bounded(sort.rows * sort.rowBytes);
  sort.self.io = sort.self.memory > c.options.memoryBytes
                     ? 2 * sort.self.memory / c.options.pageBytes
                     : 0;
  sort.description = "ordering trait enforcer";
  return append(std::move(sort));
}

PlanId Memo::enforceDistribution(PlanId input, const DistributionTrait &required) {
  if (!c.options.enableDistributionPlanning ||
      required.kind == DistributionKind::Any ||
      physical->nodes[input].distribution.satisfies(required))
    return input;
  const auto original = physical->nodes[input];
  PhysicalNode ex;
  ex.kind = PhysicalKind::Exchange;
  ex.group = original.group;
  ex.logical = original.logical;
  ex.inputs = {input};
  ex.rows = original.rows;
  ex.rowBytes = original.rowBytes;
  ex.assumedStatistics = original.assumedStatistics;
  ex.distribution = required;
  const double bytes = bounded(original.rows * original.rowBytes);
  const double partitions = static_cast<double>(std::max<std::size_t>(1, c.options.parallelPartitions));
  const double netScale = std::max(0.0, c.options.networkByteCost);
  if (required.kind == DistributionKind::Broadcast) {
    ex.self.cpu = bounded(original.rows * partitions * 0.5);
    ex.self.io = bounded((bytes / std::max(1.0, c.options.pageBytes)) * netScale * partitions);
    ex.description = "broadcast exchange";
  } else if (required.kind == DistributionKind::Hash) {
    ex.self.cpu = bounded(original.rows * 1.2);
    ex.self.io = bounded((bytes / std::max(1.0, c.options.pageBytes)) * netScale);
    ex.description = "hash exchange";
  } else {
    ex.self.cpu = bounded(original.rows * 0.8);
    ex.self.io = bounded((bytes / std::max(1.0, c.options.pageBytes)) * netScale);
    ex.description = "gather to singleton";
  }
  return append(std::move(ex));
}

std::optional<std::vector<std::vector<OrderKey>>>
  Memo::mergeUnionOrder(const RelNode &set, const std::vector<OrderKey> &requiredKeys) {
  if (logical.program.sourceDialect != Dialect::PostgreSQL || requiredKeys.empty()) return std::nullopt;
  for (const auto &k : requiredKeys)
    if (k.descending || !k.nullOrdering.empty())
      return std::nullopt;
  const auto required = orderKeysToColumns(requiredKeys);
  const auto &owner = query(set.query);
  if (!owner.setOperation || owner.setOperation->recursive || set.inputs.size() < 2)
    return std::nullopt;
  if (set.inputs.size() == 2 && (node(set.inputs[0]).query != owner.setOperation->left ||
                                node(set.inputs[1]).query != owner.setOperation->right))
    return std::nullopt;
  const auto width = set.outputs.size();
  for (auto arm : set.inputs) {
    const auto *facts = properties(arm);
    const auto &branch = node(arm);
    if (!facts || facts->mayHaveEffects || branch.outputs.size() != width ||
        query(branch.query).projections.size() != width) return std::nullopt;
  }
  const auto unique = [&](const auto &outputs, const ColumnRef &key) {
    return std::count_if(outputs.begin(), outputs.end(),
                         [&](const auto &column) { return sameColumn(column, key); }) == 1;
  };
  std::vector<std::vector<OrderKey>> result(set.inputs.size());
  for (const auto &key : required) {
    c.stop();
    if (!unique(set.outputs, key)) return std::nullopt;
    const auto position = static_cast<std::size_t>(std::find_if(set.outputs.begin(), set.outputs.end(),
        [&](const auto &column) { return sameColumn(column, key); }) - set.outputs.begin());
    const auto expected = integerOutputType(set, position);
    if (!expected) return std::nullopt;
    for (std::size_t i = 0; i < set.inputs.size(); ++i) {
      c.stop();
      const auto &branch = node(set.inputs[i]);
      const auto &model = query(branch.query);
      const RexId keyRef = rexForModelExpr(logical, model.id, model.projections[position].expression);
      const auto observed = integerOutputType(branch, position);
      if (!boundScalarColumn(logical, keyRef) || !observed ||
          logical.program.types.get(*expected).bits != logical.program.types.get(*observed).bits ||
          !unique(branch.outputs, branch.outputs[position]))
        return std::nullopt;
      result[i].push_back(OrderKey{branch.outputs[position], false, {}});
    }
  }
  return result;
}

std::optional<PhysicalNode> Memo::nonNullIndexFirst(const RelNode &limit, const RelNode &sort,
                                                     PhysicalNode base) {
  if (logical.program.sourceDialect != Dialect::PostgreSQL ||
      limit.rowLimit != 1 || limit.rowOffset != 0 || sort.rexKeys.size() != 1 ||
      sort.descending.size() != 1) return {};
  const auto &filter = node(sort.inputs.front());
  if (filter.kind != RelKind::Filter || filter.inputs.size() != 1 || filter.rexPredicates.size() != 1)
    return {};
  const auto &scan = node(filter.inputs.front());
  if (scan.kind != RelKind::Scan || !scan.table || scan.query != sort.query) return {};
  const auto &query = modelQuery(logical, scan.query);
  const auto &source = query.tables[*scan.table];
  if (!query.catalogChecked || !source.definition || source.definition->kind != ObjectKind::Table ||
      !(source.inheritance == TableInheritance::Only || source.definition->noDescendantsKnown)) return {};
  const auto predicate = filter.rexPredicates.front();
  if (!rexExprFlags(logical, predicate).hasModel) return {};
  const auto [cq, ce] = rexProvenance(logical, predicate); const auto &condition = exprAt(logical, cq, ce);
  if (condition.kind != ExprKind::IsNull || condition.value != "IS NOT NULL" || condition.operands.size() != 1) return {};
  const auto key = sort.rexKeys.front();
  const auto column = boundScalarColumn(logical, key);
  const auto nonNull = boundScalarColumn(logical, rexForChildExpr(logical, predicate, condition.operands.front()));
  const auto &type = logical.program.types.get(rexExprSqlType(logical, key));
  if (!column || !nonNull || !sameColumn(*column, *nonNull) || column->query != scan.query ||
      column->table != *scan.table || (!signedIntegerBits(type) && !boundedPostgresNumeric(type)))
    return {};
  const auto &stats = table(scan.query, *scan.table);
  const IndexStatistics *best = nullptr;
  for (const auto &index : stats.indexes) {
    c.stop();
    if (!index.ordered || index.columns.empty() || index.columns.front() != column->name) continue;
    if (!best || index.pages.value_or(stats.rows) < best->pages.value_or(stats.rows)) best = &index;
  }
  if (!best) return {};
  base.kind = PhysicalKind::IndexScan;
  base.inputs.clear();
  base.rexPredicates = filter.rexPredicates;
  base.object = (stats.schema.empty() ? "" : stats.schema + ".") + stats.name;
  base.index = best->name;
  assignNodeOrdering(base, orderingKeys(sort));
  base.backwardIndexScan = sort.descending.front();
  base.self.cpu = 1 + std::log2(std::max(2., stats.rows));
  base.self.io = 1 + std::ceil(std::log2(std::max(2., best->pages.value_or(stats.rows))) / 6.);
  base.self.memory = base.rowBytes;
  base.description = sort.descending.front()
      ? "backward ordered index seek, skip NULL and read at most one row"
      : "forward ordered index seek, skip NULL and read at most one row";
  return base;
}

std::optional<PhysicalNode> Memo::projectedScan(const RelNode &project,const PhysicalNode &child,
                                             const PhysicalNode &output) {
  if (project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>256 ||
      project.rexKeys.size()!=project.outputs.size() || !child.inputs.empty() ||
      child.logical!=project.inputs.front() ||
      (child.kind!=PhysicalKind::TableScan && child.kind!=PhysicalKind::IndexScan))
    return {};
  const auto &scan=node(project.inputs.front());
  const auto &q=query(project.query);
  if (scan.kind!=RelKind::Scan || scan.query!=q.id || !q.catalogChecked ||
      !scan.table || *scan.table>=q.tables.size() || project.rexKeys.size()>=scan.outputs.size())
    return {};
  const auto &definition=q.tables[*scan.table].definition;
  if (!definition || definition->kind!=compiler::ObjectKind::Table || !definition->complete ||
      !definition->arityKnown || definition->columns.size()!=scan.outputs.size())
    return {};
  auto result=child;
  result.logical=output.logical;
  result.group=output.group;
  copyNodeOrdering(result, output);
  result.rowBytes=0;
  const auto &statistics=table(q.id,*scan.table);
  c.charge(project.rexKeys.size()*sizeof(std::size_t));
  result.scanOrdinals.reserve(project.rexKeys.size());
  for (auto ref:project.rexKeys) {
    c.stop();
    std::optional<ColumnRef> field;
    std::size_t ordinal = 0;
    if (rexBelongsToQuery(logical, ref, q.id)) {
      field = boundScalarColumn(logical, ref);
      const auto bind = rexBindingInfo(logical, ref);
      if (!field || field->table != scan.table || !bind) return {};
      ordinal = bind->column;
    } else {
      const auto &rn = logical.rex.get(ref);
      if (rn.kind != RexKind::InputRef || !rn.column || rn.column->query != q.id || rn.column->table != scan.table)
        return {};
      field = *rn.column;
      ordinal = rn.inputOrdinal;
    }
    if (ordinal>=scan.outputs.size() || !sameColumn(*field,scan.outputs[ordinal]))
      return {};
    result.scanOrdinals.push_back(ordinal);
    const auto info=std::find_if(statistics.columns.begin(),statistics.columns.end(),[&](const auto &col) {
      return col.name==field->name;
    });
    const auto average=info==statistics.columns.end()?std::nullopt:info->averageBytes;
    result.rowBytes+=std::max(1.0,average.value_or(16));
    result.assumedStatistics|=!average.has_value();
  }
  result.rowBytes=std::max(8.0,result.rowBytes);
  result.description+="; project source columns at scan";
  return result;
}

PlanId Memo::implementation(GroupId group, RelId id,
                        const std::vector<OrderKey> &required,
                        const DistributionTrait &requiredDist) {
  const auto n = node(id);
  std::vector<PlanId> children;
  for (std::size_t i = 0; i < n.inputs.size(); ++i) {
    std::vector<OrderKey> childOrder;
    if (i == 0 && n.kind == RelKind::Sort)
      childOrder = orderingKeys(n);
    else if (i == 0 && (n.kind == RelKind::Project ||
                       (n.kind==RelKind::Calc && !n.rexKeys.empty()))) {
      for (const auto &key : required) {
        auto match = std::find_if(
            n.outputs.begin(), n.outputs.end(),
            [&](const auto &out) { return sameColumn(out, key.column); });
        if (match == n.outputs.end()) {
          childOrder.clear();
          break;
        }
        const auto index = std::size_t(match - n.outputs.begin());
        const bool star =
            std::any_of(n.rexKeys.begin(), n.rexKeys.end(), [&](auto keyRef) {
              return rexExprKind(logical, keyRef) == ExprKind::Star;
            });
        std::optional<ColumnRef> input;
        if (index < n.rexKeys.size()) {
          const auto kind = rexExprKind(logical, n.rexKeys[index]);
          if (kind == ExprKind::Name)
            input = resolveColumn(logical, n.rexKeys[index]);
          else if (kind == ExprKind::Star)
            input = key.column;
        } else if (star)
          input = key.column;
        if (!input) {
          childOrder.clear();
          break;
        }
        childOrder.push_back(OrderKey{*input, key.descending, key.nullOrdering});
      }
    } else if (i == 0 &&
               (n.kind == RelKind::Filter || n.kind == RelKind::Limit ||
                n.kind == RelKind::Coerce || n.kind==RelKind::Calc))
      childOrder = required;
    children.push_back(solve(intern(n.inputs[i]), childOrder, {}));
  }
  auto addPlan = [&](PhysicalNode node) {
    PlanId p = append(std::move(node));
    if (c.options.enableDistributionPlanning && requiredDist.kind != DistributionKind::Any)
      p = enforceDistribution(p, requiredDist);
    return enforce(p, required);
  };
  const auto estimate = groups[group].estimate;
  PhysicalNode base;
  base.group = group;
  base.logical = id;
  base.inputs = children;
  base.rows = estimate.rows;
  base.rowBytes = estimate.bytes;
  base.assumedStatistics = estimate.assumed;
  base.rexPredicates = n.rexPredicates;
  const auto inputRows =
      children.empty() ? 0 : physical->nodes[children[0]].rows;
  auto choose = [&](PlanId a, PlanId b) {
    return physical->nodes[b].total.score(c.options.weights) + 1e-9 <
                   physical->nodes[a].total.score(c.options.weights)
               ? b
               : a;
  };
  for (std::size_t i = 1; i < children.size(); ++i)
    if (node(n.inputs[i]).scalar && node(n.inputs[i]).correlated) {
      const auto &sub = physical->nodes[children[i]];
      base.self.cpu = bounded(base.self.cpu +
                              sub.total.cpu * std::max(0.0, inputRows - 1));
      base.self.io =
          bounded(base.self.io + sub.total.io * std::max(0.0, inputRows - 1));
    }
  switch (n.kind) {
  case RelKind::Values:
    base.rows=double(n.valueCount);
    base.kind =
        n.valueCount == 0 ? PhysicalKind::Empty : PhysicalKind::Values;
    base.self.cpu = base.rows * .01 + n.rexKeys.size() * .01;
    return addPlan(base);
  case RelKind::TableFunction:
    base.kind = PhysicalKind::TableFunctionScan;
    base.object = "JSON_TABLE";
    base.description = "assumed eight output rows per JSON document; path cardinality is unknown";
    base.self.cpu = base.rows * .5 + 1;
    return addPlan(base);
  case RelKind::WorkingTableScan:
    base.kind = PhysicalKind::WorkingTableScan;
    base.description = "per-iteration working rows estimated from seed shape and cardinality";
    base.self.cpu = base.rows * .03;
    return addPlan(base);
  case RelKind::Scan: {
    base.kind = PhysicalKind::TableScan;
    const auto &t = table(n.query, *n.table);
    base.rows=t.rows;
    base.object = (t.schema.empty() ? "" : t.schema + ".") + t.name;
    base.description =
        std::string(statisticsSourceName(t.source)) + ": " + t.provenance;
    base.self.cpu = base.rows * .1;
    base.self.io = std::max(
        1.0, std::ceil(base.rows * base.rowBytes / c.options.pageBytes) *
                 dialectPolicy.scanIoMultiplier);
    if (t.partitioning && t.partitioning->totalPartitions > 0) {
      base.totalPartitions = t.partitioning->totalPartitions;
      base.scannedPartitions = t.partitioning->totalPartitions;
      if (c.options.enableDistributionPlanning && !t.partitioning->column.empty()) {
        for (const auto &outCol : n.outputs) {
          if (outCol.name == t.partitioning->column) {
            base.distribution = {DistributionKind::Hash, {outCol}};
            break;
          }
        }
      }
    }
    auto best = addPlan(base);
    if (dialectPolicy.supportsBitmapOrIndexScan)
    for (const auto &index : t.indexes)
      if (index.ordered && !index.columns.empty()) {
        const double indexPages = index.pages.value_or(
            std::max(1.0, std::ceil(base.rows * 24 / c.options.pageBytes)));
        const bool covering = isIndexCovering(index, n.outputs);
        for (bool backward : {false, true}) {
          auto candidate = base;
          candidate.kind = PhysicalKind::IndexScan;
          candidate.index = index.name;
          candidate.indexOnly = covering;
          candidate.backwardIndexScan = backward;
          std::vector<OrderKey> keys;
          keys.reserve(index.columns.size());
          for (const auto &col : index.columns)
            keys.push_back(OrderKey{{n.query, *n.table, col}, backward, {}});
          assignNodeOrdering(candidate, std::move(keys));
          if (covering) {
            candidate.self.cpu = base.rows * .12;
            candidate.self.io = indexPages;
            candidate.description += backward ? "; backward ordered index-only covering scan"
                                              : "; index-only covering scan";
          } else {
            candidate.self.cpu = base.rows * .2;
            candidate.self.io = indexPages + base.self.io;
            if (backward)
              candidate.description += "; backward ordered index scan";
          }
          best = choose(best, addPlan(candidate));
        }
      }
    return best;
  }
  case RelKind::Sample:
    base.kind=PhysicalKind::Sample;
    base.rows=bounded(inputRows*n.sampling->milliPercent/TableSampling::full);
    base.self.cpu=inputRows*.05;
    base.description=std::string("PostgreSQL ") + tableSamplingMethodName(n.sampling->method) + " " +
                     tableSamplePercent(n.sampling->milliPercent) + "%";
    return addPlan(base);
  case RelKind::Unnest: {
    const auto literal=postgresIntegerArrayLiteral(logical,n.rexKeys.front(),4096);
    const auto query=postgresIntegerArrayQuery(logical,n);
    const bool direct=literal.status==IntegerArrayStatus::Ready;
    const double elements=direct?literal.elements.size():query?physical->nodes[children.back()].rows:8;
    base.kind=PhysicalKind::Unnest;
    base.rows=bounded(inputRows*elements);
    base.self.cpu=bounded(base.self.cpu+base.rows*.2);
    if (direct)
      base.description="verified PostgreSQL array literal with "+std::to_string(literal.elements.size())+" elements";
    else if (query)
      base.description="PostgreSQL ARRAY query row estimate per input row";
    else
      base.description="assumed eight elements per native PostgreSQL integer array";
    return addPlan(base);
  }
  case RelKind::Series: {
    const auto rows=postgresIntegerSeriesRows(logical,n);
    base.kind=PhysicalKind::Series;
    base.rows=bounded(inputRows*rows.value_or(1000));
    base.self.cpu=bounded(base.self.cpu+base.rows*.2);
    base.description=rows?"verified PostgreSQL integer series with "+std::to_string(*rows)+" rows":
                          "assumed 1,000 rows per integer series with unknown bounds";
    return addPlan(base);
  }
  case RelKind::Match:
    base.kind=PhysicalKind::Match;
    base.rows=std::min(inputRows,base.rows);
    base.self.cpu=bounded(inputRows*(1+std::log2(std::max(1.,inputRows))));
    base.self.memory=std::min(c.options.memoryBytes,inputRows*physical->nodes[children.front()].rowBytes);
    base.description="Oracle ordered greedy single-variable runs; row count assumes an unknown pass rate";
    return addPlan(base);
  case RelKind::Unpivot: {
    const auto &shape=*query(n.query).tables.at(*n.table).unpivot;
    base.kind=PhysicalKind::Unpivot;
    base.rows=bounded(inputRows*unpivotFactor(n,base.assumedStatistics));
    base.self.cpu=bounded(inputRows*shape.inputOrdinals.size()*shape.measures.size()*.2+base.rows*.1);
    base.description=shape.includeNulls.value_or(false)?"UNPIVOT preserves NULL measures":
                                                         "UNPIVOT filters NULL measures";
    return addPlan(base);
  }
  case RelKind::Pivot: {
    const auto &shape=*query(n.query).tables.at(*n.table).pivot;
    base.kind=PhysicalKind::Pivot;
    base.rows=pivotRows(n,inputRows,base.assumedStatistics);
    base.self.cpu=bounded(inputRows*(1.+shape.axisOrdinals.size()*.12+shape.buckets.size()*.2));
    base.self.memory=std::min(c.options.memoryBytes,bounded(base.rows*base.rowBytes));
    base.description=shape.aggregate+" across "+std::to_string(shape.buckets.size())+
        " buckets; "+std::to_string(shape.groupingOrdinals.size())+" implicit group columns";
    return addPlan(base);
  }
  case RelKind::Filter: {
    base.rows=std::min(base.rows,inputRows);
    base.kind = PhysicalKind::Filter;
    const std::size_t filterTermsCount = std::max<std::size_t>(1, n.rexPredicates.size());
    base.self.cpu = bounded(base.self.cpu + inputRows * filterTermsCount);
    copyNodeOrdering(base, physical->nodes[children[0]]);
    if (c.options.enableDistributionPlanning)
      base.distribution = physical->nodes[children[0]].distribution;
    auto best = addPlan(base);
    const auto &input=node(n.inputs[0]);
    const auto &physicalInput=physical->nodes[children[0]];
    const bool projected=input.kind==RelKind::Project && input.inputs.size()==1 &&
                         physicalInput.logical==n.inputs[0] && !physicalInput.scanOrdinals.empty();
    const auto &scan=node(projected?input.inputs.front():n.inputs[0]);
    const auto ordinals=projected?physicalInput.scanOrdinals:std::vector<std::size_t>{};
    if (n.inputs.size() == 1 && scan.kind == RelKind::Scan && scan.table) {
      const auto &t = table(scan.query, *scan.table);
      struct AtomicPred {
        std::string col;
        bool isEquality = false;
        double selectivityEst = 1.0;
      };
      std::vector<AtomicPred> atomicPreds;
      std::vector<ColumnRef> neededCols = n.outputs;
      std::size_t totalConjuncts = 0;

      auto collectNeededCol = [&](const ColumnRef &cr) {
        if (std::none_of(neededCols.begin(), neededCols.end(),
                         [&](const auto &ex) { return sameColumn(ex, cr); }))
          neededCols.push_back(cr);
      };

      if (!n.rexPredicates.empty()) {
        std::vector<RexId> conjuncts;
        for (const RexId rid : n.rexPredicates) logical.rex.collectConjuncts(rid, conjuncts);
        RexSimplifyContext eqCtx; eqCtx.unknownAsFalse = true;
        eqCtx.dialect = {logical.program.sourceDialect, logical.program.sourceExtension};
        const auto eqRes = deriveEquivalentPredicates(logical.rex, conjuncts, eqCtx);
        conjuncts.insert(conjuncts.end(), eqRes.derivedPredicates.begin(), eqRes.derivedPredicates.end());
        totalConjuncts = conjuncts.size();
        const auto &inOutputs = input.outputs;
        auto collectRefs = [&](auto &self, RexId rx, std::size_t d) -> void {
          if (rx == 0 || rx >= logical.rex.nodes.size() || d > 24) return;
          const auto &rn = logical.rex.get(rx);
          if (rn.kind == RexKind::InputRef && rn.inputOrdinal < inOutputs.size()) { collectNeededCol(inOutputs[rn.inputOrdinal]); return; }
          for (const RexId a : rn.args) self(self, a, d + 1);
        };
        auto isLiteralOrParam = [](const RexNode &rn) {
          return rn.kind == RexKind::Int64 || rn.kind == RexKind::Double ||
                 rn.kind == RexKind::String || rn.kind == RexKind::Boolean ||
                 rn.kind == RexKind::Parameter;
        };
        for (const RexId cid : conjuncts) {
          collectRefs(collectRefs, cid, 0);
          const auto &cn = logical.rex.get(cid);
          if (cn.kind == RexKind::Binary && cn.args.size() == 2 &&
              (cn.text == "=" || cn.text == "<" || cn.text == "<=" || cn.text == ">" || cn.text == ">=")) {
            const auto colOf = [&](RexId argId) -> std::optional<ColumnRef> {
              const auto &n = logical.rex.get(argId);
              if (n.kind == RexKind::InputRef && n.inputOrdinal < inOutputs.size()) return inOutputs[n.inputOrdinal];
              return n.kind == RexKind::ModelRef ? resolveColumn(logical, argId) : std::nullopt;
            };
            const auto &ln = logical.rex.get(cn.args[0]), &rn = logical.rex.get(cn.args[1]);
            std::optional<ColumnRef> colOpt; const RexNode *valNode = nullptr; bool flipped = false;
            if (isLiteralOrParam(rn) && (colOpt = colOf(cn.args[0]))) valNode = &rn;
            else if (isLiteralOrParam(ln) && (colOpt = colOf(cn.args[1]))) { valNode = &ln; flipped = true; }
            if (colOpt && valNode) {
              const auto &col = *colOpt;
              if (col.query == scan.query && col.table == *scan.table) {
                collectNeededCol(col);
                const bool isEq = (cn.text == "=");
                const double dNdV = std::max(1.0, ndv(col).first), nonNull = 1.0 - nullFraction(col);
                double est = isEq ? nonNull / dNdV : std::min(0.35, nonNull * 0.35);
                bool statAssumed = false;
                if (isEq) {
                  std::optional<std::string> k;
                  if (valNode->kind == RexKind::String) k = valNode->text;
                  else if (valNode->kind == RexKind::Boolean) k = valNode->boolValue ? "true" : "false";
                  else if (valNode->kind == RexKind::Int64) k = std::to_string(valNode->intValue);
                  else if (valNode->kind == RexKind::Double) k = valNode->text;
                  if (k) { if (const auto mp = mcvEqualitySelectivity(col, *k, nonNull, statAssumed)) est = *mp; }
                } else {
                  std::optional<double> num;
                  if (valNode->kind == RexKind::Int64) num = double(valNode->intValue);
                  else if (valNode->kind == RexKind::Double) num = valNode->doubleValue;
                  if (num) {
                    std::string op = cn.text;
                    if (flipped) op = (op == "<") ? ">" : (op == "<=") ? ">=" : (op == ">") ? "<" : "<=";
                    if (const auto hp = histogramRangeSelectivity(col, op, *num, nonNull, statAssumed)) est = *hp;
                  }
                }
                atomicPreds.push_back({col.name, isEq, std::clamp(est, 1.0 / std::max(1.0, t.rows), 1.0)});
              }
            }
          } else if (cn.kind == RexKind::InList && cn.args.size() >= 2) {
            const auto &ln = logical.rex.get(cn.args[0]);
            std::optional<ColumnRef> colOpt = (ln.kind == RexKind::InputRef && ln.inputOrdinal < inOutputs.size())
                ? std::optional<ColumnRef>(inOutputs[ln.inputOrdinal])
                : (ln.kind == RexKind::ModelRef ? resolveColumn(logical, cn.args[0]) : std::nullopt);
            if (colOpt) {
              bool allLit = true;
              for (std::size_t j = 1; j < cn.args.size(); ++j)
                if (!isLiteralOrParam(logical.rex.get(cn.args[j]))) { allLit = false; break; }
              const auto &col = *colOpt;
              if (allLit && col.query == scan.query && col.table == *scan.table) {
                collectNeededCol(col);
                const double dNdV = std::max(1.0, ndv(col).first), nonNull = 1.0 - nullFraction(col);
                const double est = std::min(1.0, nonNull * double(cn.args.size() - 1) / dNdV);
                atomicPreds.push_back({col.name, true, std::clamp(est, 1.0 / std::max(1.0, t.rows), 1.0)});
              }
            }
          } else if (cn.kind == RexKind::ModelRef && rexExprFlags(logical, cid).hasModel) {
            const auto [cq, ce] = rexProvenance(logical, cid); const auto &ep = exprAt(logical, cq, ce);
            if (ep.kind == ExprKind::Binary && ep.operands.size() == 2 &&
                (ep.value == "=" || ep.value == "<" || ep.value == ">" || ep.value == "<=" || ep.value == ">=")) {
              auto a = resolveColumn(logical, rexForChildExpr(logical, cid, ep.operands[0]));
              auto b = resolveColumn(logical, rexForChildExpr(logical, cid, ep.operands[1]));
              const auto &other = exprAt(logical, cq, a ? ep.operands[1] : ep.operands[0]);
              auto col = a ? a : b;
              if (col && col->query == scan.query && col->table == *scan.table &&
                  (other.kind == ExprKind::Number || other.kind == ExprKind::String || other.kind == ExprKind::Parameter)) {
                collectNeededCol(*col);
                atomicPreds.push_back({col->name, ep.value == "=", selectivity(cid).first});
              }
            } else if (ep.kind == ExprKind::In && !ep.query && ep.value == "IN" && ep.operands.size() >= 2) {
              auto col = resolveColumn(logical, rexForChildExpr(logical, cid, ep.operands[0]));
              if (col && col->query == scan.query && col->table == *scan.table) {
                collectNeededCol(*col);
                atomicPreds.push_back({col->name, true, selectivity(cid).first});
              }
            }
          }
        }
      }

      const auto [prunedParts, totalParts] =
          estimatePrunedPartitions(t, scan.query, *scan.table, n);
      const bool partitionPruned = totalParts > 1 && prunedParts < totalParts;
      const double partitionRatio =
          partitionPruned ? double(prunedParts) / double(totalParts) : 1.0;
      if (partitionPruned) {
        auto prunedScan = base;
        prunedScan.kind = PhysicalKind::TableScan;
        prunedScan.inputs.clear();
        prunedScan.scanOrdinals = ordinals;
        prunedScan.object = (t.schema.empty() ? "" : t.schema + ".") + t.name;
        prunedScan.totalPartitions = totalParts;
        prunedScan.scannedPartitions = prunedParts;
        prunedScan.self.cpu = bounded(t.rows * partitionRatio * (.1 + filterTermsCount));
        prunedScan.self.io = prunedParts == 0
            ? 0.0
            : std::max(1.0, std::ceil(t.rows * t.averageRowBytes * partitionRatio /
                                      c.options.pageBytes) *
                                dialectPolicy.scanIoMultiplier);
        prunedScan.description =
            std::string(statisticsSourceName(t.source)) + ": " + t.provenance +
            "; partition pruning (" + std::to_string(prunedParts) + "/" +
            std::to_string(totalParts) + " partitions)";
        clearNodeOrdering(prunedScan);
        best = choose(best, addPlan(std::move(prunedScan)));
      }

      if (dialectPolicy.supportsBitmapOrIndexScan)
      for (const auto &index : t.indexes) {
        if (index.columns.empty())
          continue;
        std::vector<std::string> seekCols;
        double accessFraction = 1.0;
        std::size_t matchedCount = 0;
        for (const auto &idxCol : index.columns) {
          const AtomicPred *bestPred = nullptr;
          std::size_t eqCountOnCol = 0;
          for (const auto &ap : atomicPreds) {
            if (ap.col != idxCol)
              continue;
            if (!bestPred || (ap.isEquality && !bestPred->isEquality) ||
                (ap.isEquality == bestPred->isEquality && ap.selectivityEst < bestPred->selectivityEst))
              bestPred = &ap;
            if (ap.isEquality)
              ++eqCountOnCol;
          }
          if (!bestPred)
            break;
          seekCols.push_back(idxCol);
          if (bestPred->isEquality) {
            accessFraction = std::clamp(accessFraction * bestPred->selectivityEst,
                                        1.0 / std::max(1.0, t.rows), 1.0);
            matchedCount += eqCountOnCol;
          } else {
            accessFraction = std::clamp(accessFraction * bestPred->selectivityEst,
                                        1.0 / std::max(1.0, t.rows), 1.0);
            ++matchedCount;
            break; // Trailing range ends B-tree seek prefix.
          }
        }
        if (seekCols.empty())
          continue;

        const bool covering = isIndexCovering(index, neededCols);
        const std::size_t residualCount =
            totalConjuncts > matchedCount ? totalConjuncts - matchedCount : 0;
        const double accessRows = t.rows * accessFraction;

        for (bool backward : {false, true}) {
          if (backward && !index.ordered)
            break;
          auto candidate = base;
          candidate.kind = PhysicalKind::IndexScan;
          candidate.inputs.clear();
          candidate.scanOrdinals = ordinals;
          candidate.index = index.name;
          candidate.object = (t.schema.empty() ? "" : t.schema + ".") + t.name;
          candidate.indexOnly = covering;
          candidate.backwardIndexScan = backward;
          candidate.indexSeekColumns = seekCols;
          candidate.indexResidualPredicates = residualCount;
          if (totalParts > 0) {
            candidate.totalPartitions = totalParts;
            candidate.scannedPartitions = partitionPruned ? prunedParts : totalParts;
          }
          if (covering) {
            candidate.description = backward
                ? "backward ordered index-only covering scan"
                : "index-only covering scan";
            candidate.self.cpu = std::max(1.0, std::log2(t.rows + 1)) +
                                 accessRows * (0.6 + residualCount);
            const double indexLeafPages = std::max(
                1.0, std::ceil(accessRows * 24.0 / c.options.pageBytes));
            candidate.self.io =
                std::max(1.0, std::log2(std::max(2.0, t.rows)) / 4.0) +
                indexLeafPages;
          } else {
            candidate.description = backward
                ? "backward ordered index access + residual filter; selectivity estimate"
                : "index access + residual filter; selectivity estimate";
            candidate.self.cpu = std::max(1.0, std::log2(t.rows + 1)) +
                                 accessRows * (1.2 + filterTermsCount);
            candidate.self.io =
                std::max(1.0, std::log2(std::max(2.0, t.rows)) / 4.0) +
                accessRows * 2;
          }
          clearNodeOrdering(candidate);
          if (index.ordered) {
            std::vector<OrderKey> keys;
            for (const auto &col : index.columns) {
              ColumnRef key{scan.query, *scan.table, col};
              if (projected && std::none_of(n.outputs.begin(), n.outputs.end(),
                                            [&](const auto &field) { return sameColumn(field, key); }))
                break;
              keys.push_back(OrderKey{std::move(key), backward, {}});
            }
            assignNodeOrdering(candidate, std::move(keys));
          }
          best = choose(best, addPlan(candidate));
        }
      }
    }
    if (const auto topN = detectTopNPerGroup(n, inputRows)) {
      const auto &winNode = node(topN->windowRelId);
      const auto winChild = solve(intern(winNode.inputs.front()));
      const auto &winInput = physical->nodes[winChild];
      auto topCandidate = base;
      topCandidate.kind = PhysicalKind::Window;
      topCandidate.inputs = {winChild};
      topCandidate.topNPerGroupLimit = topN->limit;
      topCandidate.rows = std::min(winInput.rows,
          std::max(1.0, topN->partitions) * double(topN->limit));
      topCandidate.self.cpu = bounded(
          winInput.rows * std::log2(std::max(2.0, double(topN->limit) + 1.0)));
      topCandidate.self.memory = std::min(
          c.options.memoryBytes, bounded(topCandidate.rows * base.rowBytes));
      topCandidate.self.io = topCandidate.self.memory > c.options.memoryBytes
          ? 2.0 * topCandidate.self.memory / c.options.pageBytes
          : 0.0;
      topCandidate.description = "top-N per group (limit " +
          std::to_string(topN->limit) + " per partition)";
      best = choose(best, addPlan(std::move(topCandidate)));
    }
    return best;
  }
  case RelKind::Correlate: {
    if (children.size() != 2) c.fail(n.origin, "correlate requires two physical inputs");
    const auto &left = physical->nodes[children[0]];
    const auto &right = physical->nodes[children[1]];
    base.kind = PhysicalKind::CorrelatedNestedLoop;
    base.rows = bounded(left.rows * right.rows);
    for (auto predicate : n.rexPredicates)
      base.rows = bounded(base.rows * selectivity(predicate).first);
    if (n.join == JoinKind::Left) base.rows = std::max(base.rows,left.rows);
    base.assumedStatistics = true;
    const auto repeated = std::max(0.0, left.rows - 1.0);
    base.self.cpu = bounded(base.self.cpu + repeated * right.total.cpu + base.rows * .1);
    base.self.io = bounded(base.self.io + repeated * right.total.io);
    copyNodeOrdering(base, left);
    base.description = n.join == JoinKind::Left ? "outer lateral join; restart the right input for each left row and null-extend empty results"
                                              : "lateral join; restart the right input for each left row";
    if (n.correlationKeys) {
      const auto keys=correlationColumns(logical,n);
      if (!keys) c.fail(n.origin,"invalid parameterized join key");
      const auto &source=table(keys->second.query,keys->second.table);
      const auto index=std::find_if(source.indexes.begin(),source.indexes.end(),[&](const auto &item) {
        return !item.columns.empty() && item.columns.front()==keys->second.name;
      });
      base.description="parameterized right lookup on "+keys->second.name;
      if (index!=source.indexes.end()) {
        base.self.cpu=bounded(left.rows*std::log2(std::max(2.,right.rows))+base.rows*.1);
        base.self.io=bounded(left.rows*std::max(1.,std::log2(index->pages.value_or(2.))*.2));
        base.description+="; a matching index is available";
      }
    }
    return addPlan(base);
  }
  case RelKind::SemiJoin: case RelKind::AntiJoin: case RelKind::MarkJoin:
  case RelKind::Join: {
    if (children.size() < 2) c.fail(n.origin, "invalid physical join");
    const auto left = physical->nodes[children[0]], right = physical->nodes[children[1]];
    const bool membership = n.kind != RelKind::Join;
    const bool nullAware = nullAwareAntiJoin(logical, n);
    if (n.kind == RelKind::MarkJoin) {
      base.rows = left.rows; base.kind = PhysicalKind::NestedLoopMarkJoin;
      base.description = n.distinct ? "null-aware mark join; preserve every left row with 3VL boolean mark" : "existence mark join; preserve every left row with boolean mark";
    } else if (membership) {
      base.rows = std::min(base.rows, left.rows);
      if (!right.rows)
        base.rows = n.kind == RelKind::AntiJoin ? left.rows : 0;
      base.kind = n.kind == RelKind::SemiJoin ? PhysicalKind::NestedLoopSemiJoin : PhysicalKind::NestedLoopAntiJoin;
      base.description = nullAware ? "null-aware anti join; empty right input preserves every left row"
                                   : "test right-side existence; preserve left duplicates and ignore NULL equality";
    } else if(n.join==JoinKind::Inner || n.join==JoinKind::Cross) {if(left.rows==0 || right.rows==0)base.rows=0;}
    else if(n.join==JoinKind::Left) {if(left.rows==0)base.rows=0;else if(right.rows==0)base.rows=left.rows;}
    else if(n.join==JoinKind::Right) {if(right.rows==0)base.rows=0;else if(left.rows==0)base.rows=right.rows;}
    else if(n.join==JoinKind::Full) {if(left.rows==0)base.rows=right.rows;else if(right.rows==0)base.rows=left.rows;}
    if (!membership) base.kind = PhysicalKind::NestedLoopJoin;
    if (n.fixedOrder) base.description = "source relation preserves the left-to-right evaluation order";
    base.self.cpu = bounded(left.rows * right.rows *
                            std::max<std::size_t>(1, n.rexPredicates.size()));
    base.self.memory =
        std::min(c.options.memoryBytes, right.rows * right.rowBytes);
    if (right.rows * right.rowBytes > c.options.memoryBytes)
      base.self.io =
          bounded(left.rows * std::ceil(right.rows * right.rowBytes /
                                        c.options.pageBytes));
    copyNodeOrdering(base, left);
    auto best = addPlan(base);
    if (!n.fixedOrder && (membership || equijoin(n))) {
      std::vector<ColumnRef> eqLeftCols, eqRightCols;
      if (c.options.enableDistributionPlanning) {
        if (membership) {
          if (const auto keys = membershipColumns(logical, n)) {
            eqLeftCols.push_back(keys->first);
            eqRightCols.push_back(keys->second);
          }
        } else if (n.inputs.size() == 2) {
          const auto leftTbls = tables(n.inputs[0]);
          const auto rightTbls = tables(n.inputs[1]);
          for (const auto p : n.rexPredicates) {
            std::optional<ColumnRef> a, b; bool isModelEq = false;
            if (rexExprFlags(logical, p).hasModel) {
              const auto [pq, pe] = rexProvenance(logical, p); const auto &e = exprAt(logical, pq, pe);
              if (e.kind == ExprKind::Binary && e.value == "=" && e.operands.size() == 2) {
                isModelEq = true;
                a = resolveColumn(logical, rexForChildExpr(logical, p, e.operands[0]));
                b = resolveColumn(logical, rexForChildExpr(logical, p, e.operands[1]));
              }
            }
            if (!isModelEq) if (const auto pair = rexEqualityColumns(logical, p, node(n.inputs[0]).outputs, node(n.inputs[1]).outputs)) {
              a = pair->first; b = pair->second;
            }
            if (a && b) {
              if (leftTbls.count({a->query, a->table}) && rightTbls.count({b->query, b->table})) {
                eqLeftCols.push_back(*a); eqRightCols.push_back(*b);
              } else if (rightTbls.count({a->query, a->table}) && leftTbls.count({b->query, b->table})) {
                eqLeftCols.push_back(*b); eqRightCols.push_back(*a);
              }
            }
          }
        }
      }
      auto buildHashNode = [&](bool buildLeft, const PhysicalNode &leftNode,
                               const PhysicalNode &rightNode, PlanId lPlan, PlanId rPlan,
                               DistributionTrait outDist) {
        auto hash = base;
        hash.kind = n.kind == RelKind::SemiJoin ? PhysicalKind::HashSemiJoin : n.kind == RelKind::AntiJoin ? PhysicalKind::HashAntiJoin : n.kind == RelKind::MarkJoin ? PhysicalKind::HashMarkJoin : PhysicalKind::HashJoin;
        hash.buildLeft = buildLeft;
        hash.inputs = {lPlan, rPlan};
        hash.distribution = std::move(outDist);
        clearNodeOrdering(hash);
        const auto &build = buildLeft ? leftNode : rightNode;
        const auto &probe = buildLeft ? rightNode : leftNode;
        const auto bytes = bounded(build.rows * build.rowBytes * 1.3);
        hash.self.memory = bytes;
        hash.self.cpu = bounded(
            ((leftNode.rows + rightNode.rows) * 3 +
             base.rows * std::max<std::size_t>(1, n.rexPredicates.size())) *
            dialectPolicy.hashJoinMultiplier);
        hash.self.io = 0;
        if (bytes > c.options.memoryBytes) {
          const auto passes = 1 + std::ceil(std::log2(bytes / c.options.memoryBytes));
          hash.self.io = bounded(2 * passes * (bytes + probe.rows * probe.rowBytes) /
                                 c.options.pageBytes);
          hash.description = "estimated partition spill; build side exceeds the configured memory budget";
        } else {
          hash.description = buildLeft ? "hash build left" : "hash build right";
        }
        if (nullAware) hash.description += "; track right-side NULLs and empty input";
        return addPlan(std::move(hash));
      };
      for (bool buildLeft : {false, true}) {
        if (membership && buildLeft) break;
        if (c.options.enableDistributionPlanning && !eqLeftCols.empty()) {
          const DistributionTrait reqL{DistributionKind::Hash, eqLeftCols};
          const DistributionTrait reqR{DistributionKind::Hash, eqRightCols};
          const PlanId lHash = solve(intern(n.inputs[0]), {}, reqL);
          const PlanId rHash = solve(intern(n.inputs[1]), {}, reqR);
          const DistributionTrait outDist =
              (!membership && n.join == JoinKind::Right) ? reqR : reqL;
          best = choose(best, buildHashNode(buildLeft, physical->nodes[lHash],
                                            physical->nodes[rHash], lHash, rHash, outDist));
          if (!buildLeft &&
              (membership || n.join == JoinKind::Inner || n.join == JoinKind::Left)) {
            const PlanId rBcast = solve(intern(n.inputs[1]), {}, {DistributionKind::Broadcast, {}});
            const auto &lNode = physical->nodes[children[0]];
            best = choose(best, buildHashNode(false, lNode, physical->nodes[rBcast],
                                              children[0], rBcast, lNode.distribution));
          }
          if (buildLeft && !membership &&
              (n.join == JoinKind::Inner || n.join == JoinKind::Right)) {
            const PlanId lBcast = solve(intern(n.inputs[0]), {}, {DistributionKind::Broadcast, {}});
            const auto &rNode = physical->nodes[children[1]];
            best = choose(best, buildHashNode(true, physical->nodes[lBcast], rNode,
                                              lBcast, children[1], rNode.distribution));
          }
        } else {
          best = choose(best, buildHashNode(buildLeft, left, right, children[0], children[1], {}));
        }
      }
    }
    if (const auto keys=mergeJoinOrder(n,required))
      best=choose(best,addPlan(mergeJoin(n,base,*keys)));
    return best;
  }
  case RelKind::SetOperation: {
    if (children.size() < 2)
      c.fail(n.origin, "invalid set physical input arity");
    const auto firstRows = physical->nodes[children.front()].rows;
    double input = 0, minRows=firstRows, maxRightRows=0;
    for (std::size_t i=0; i<children.size(); ++i) {
      const auto rows=physical->nodes[children[i]].rows;
      input = bounded(input + rows);
      minRows=std::min(minRows,rows);
      if (i) maxRightRows=std::max(maxRightRows,rows);
    }
    if(n.setKind==SetKind::Union)base.rows=n.distinct?std::min(base.rows,input):input;
    else if(n.setKind==SetKind::Intersect)base.rows=std::min(base.rows,minRows);
    else base.rows=std::min(base.rows,firstRows);
    if (n.setAlgorithm!=SetAlgorithm::Native) {
      if (!n.distinct || n.setKind==SetKind::Union)
        c.fail(n.origin,"alternate set implementation requires a distinct intersection or difference");
      if (n.setAlgorithm==SetAlgorithm::NullSafeMembership) {
        base.kind=n.setKind==SetKind::Intersect?PhysicalKind::HashSemiJoin:PhysicalKind::HashAntiJoin;
        base.description="null-safe membership on all columns followed by distinct";
        base.self.cpu=bounded(input+firstRows*(children.size()-1)*.3+base.rows*.8);
        base.self.memory=bounded((maxRightRows+base.rows)*base.rowBytes*1.3);
      } else if (n.setAlgorithm==SetAlgorithm::CorrelatedExists) {
        base.kind=PhysicalKind::NestedLoopSemiJoin;
        base.description="correlated existence probes on complete null-safe rows followed by distinct";
        double probes=firstRows;
        for (std::size_t i=1; i<children.size(); ++i) {
          const auto rows=physical->nodes[children[i]].rows;
          base.self.cpu=bounded(base.self.cpu+probes*(1+rows*.75));
          probes=std::min(probes,rows)*.5;
        }
        base.self.cpu=bounded(base.self.cpu+firstRows*.8);
        base.self.memory=bounded(base.rows*base.rowBytes*1.3);
        base.assumedStatistics=true;
      } else {
        base.kind=PhysicalKind::HashAggregate;
        base.description="group complete rows and track membership by input";
        const auto groups=std::max({firstRows,maxRightRows,base.rows,std::min(input,std::sqrt(input)*4)});
        base.self.cpu=bounded(input*(1.5+children.size()*.05));
        base.self.memory=bounded(groups*(base.rowBytes+children.size()+16));
      }
      if (base.self.memory>c.options.memoryBytes)
        base.self.io=2*base.self.memory/c.options.pageBytes;
      return addPlan(base);
    }
    base.description =
        std::string(n.setKind == SetKind::Union       ? "UNION"
                    : n.setKind == SetKind::Intersect ? "INTERSECT"
                                                      : "EXCEPT") +
        (n.distinct ? " DISTINCT" : " ALL");
    if (n.setKind == SetKind::Union && !n.distinct) {
      base.kind = PhysicalKind::Append;
      base.self.cpu = input * .01;
      const auto appendPlan = addPlan(base);
      const auto orders = mergeUnionOrder(n, required);
      if (!orders) return appendPlan;
      auto merge = base;
      merge.kind = PhysicalKind::MergeUnion;
      merge.description = "ordered UNION ALL merge using identical integer key types";
      assignNodeOrdering(merge, required);
      for (std::size_t i = 0; i < n.inputs.size(); ++i)
        merge.inputs[i] = solve(intern(n.inputs[i]), (*orders)[i]);
      merge.self.cpu = input * std::max<std::size_t>(1, required.size()) *
          std::log2(static_cast<double>(children.size())) * .1;
      merge.self.memory = children.size() * merge.rowBytes;
      return choose(appendPlan, addPlan(std::move(merge)));
    }
    base.kind = PhysicalKind::HashSet;
    base.self.cpu = input * 2;
    double buildRows = input;
    if (n.setKind == SetKind::Intersect) {
      buildRows = firstRows;
      base.description += "; retain first-input key counts";
    } else if (n.setKind == SetKind::Except) {
      buildRows = maxRightRows;
      base.description += "; subtract right-side key counts in order";
    }
    base.self.memory = bounded(buildRows * base.rowBytes * 1.3);
    if (base.self.memory > c.options.memoryBytes)
      base.self.io = 2 * base.self.memory / c.options.pageBytes;
    auto best = addPlan(base);
    auto sorted = base;
    sorted.kind = PhysicalKind::SortSet;
    sorted.description = "sort set inputs and compare multiplicities";
    sorted.self.cpu = input * std::log2(std::max(2.0, input));
    sorted.self.memory = bounded(input * base.rowBytes);
    sorted.self.io = sorted.self.memory > c.options.memoryBytes
                         ? 2 * sorted.self.memory / c.options.pageBytes
                         : 0;
    return choose(best, addPlan(sorted));
  }
  case RelKind::RepeatUnion: {
    if (children.size() != 2) c.fail(n.origin, "repeat union requires two physical inputs");
    const auto &seed = physical->nodes[children[0]];
    const auto &step = physical->nodes[children[1]];
    base.kind = PhysicalKind::RepeatUnion;
    const auto *seedFacts = properties(n.inputs[0]);
    if (seedFacts && seedFacts->rows.maximum && !*seedFacts->rows.maximum) {
      base.inputs.resize(1);
      base.rows = 0;
      base.assumedStatistics = seed.assumedStatistics;
      base.description = "seed is proved empty; recursive step is not entered";
      return addPlan(base);
    }
    base.assumedIterations = assumedRecursiveIterations;
    base.assumedStatistics = true;
    base.rows = bounded(seed.rows + assumedRecursiveIterations * step.rows);
    const auto repeated = double(assumedRecursiveIterations - 1);
    base.self.cpu = bounded(base.self.cpu + repeated * step.total.cpu +
                            base.rows * (n.distinct ? 1.5 : .1));
    base.self.io = bounded(base.self.io + repeated * step.total.io);
    const auto retainedRows = n.distinct ? base.rows : std::max(seed.rows, step.rows);
    base.self.memory = bounded(retainedRows * base.rowBytes);
    if (base.self.memory > c.options.memoryBytes)
      base.self.io = bounded(base.self.io + 2 * base.self.memory / c.options.pageBytes);
    base.description = n.distinct ? "recursive distinct union with accumulated duplicate tracking"
                                  : "recursive union all with a reusable working table";
    base.description += "; cost assumes " + std::to_string(assumedRecursiveIterations) + " iterations";
    return addPlan(base);
  }
  case RelKind::Aggregate: {
    if(inputRows==0) {
      if(!n.rexGroupingSets.empty())base.rows=double(std::count_if(n.rexGroupingSets.begin(),n.rexGroupingSets.end(),[](const auto &set){return set.empty();}));
      else base.rows=n.rexKeys.empty() && !n.distinct?1:0;
    }
    base.kind = PhysicalKind::HashAggregate;
    base.self.cpu = bounded(inputRows * 2 * std::max<std::size_t>(1,n.rexGroupingSets.size()) + n.rexGroupingSets.size());
    const auto keyCpu = inputRows * .15 * n.rexKeys.size();
    if (n.rexGroupingSets.empty()) base.self.cpu = bounded(base.self.cpu + keyCpu);
    base.self.memory =
        bounded(base.rows * std::max(32.0, base.rowBytes) * 1.5);
    if (base.self.memory > c.options.memoryBytes)
      base.self.io = 2 * base.self.memory / c.options.pageBytes;
    if (!n.rexGroupingSets.empty()) {
      base.description="hash states for "+std::to_string(n.rexGroupingSets.size())+" ordered grouping sets (estimate)";
      clearNodeOrdering(base);
      return addPlan(base); // An ordinary sorted aggregate cannot implement arbitrary sets.
    }
    if (c.options.enableDistributionPlanning) {
      std::vector<ColumnRef> groupCols;
      bool allCols = true;
      for (const auto k : n.rexKeys) {
        if (const auto col = resolveColumn(logical, k)) groupCols.push_back(*col);
        else { allCols = false; break; }
      }
      if (allCols) {
        const DistributionTrait req = groupCols.empty()
            ? DistributionTrait{DistributionKind::Singleton, {}}
            : DistributionTrait{DistributionKind::Hash, groupCols};
        base.inputs[0] = solve(intern(n.inputs.front()), {}, req);
        base.distribution = req;
      }
    }
    auto best = addPlan(base);
    auto sorted = base;
    sorted.kind = PhysicalKind::SortAggregate;
    const auto keys = ascendingOrderingKeys(n);
    bool ready = ordered(physical->nodes[children[0]].orderKeys, keys);
    const auto &columns = node(n.inputs.front()).outputs;
    if (!ready && !keys.empty() &&
        std::all_of(keys.begin(), keys.end(), [&](const auto &key) {
          return std::count_if(columns.begin(), columns.end(),
                               [&](const auto &col) { return sameColumn(key.column, col); }) == 1;
        })) {
      const auto input = solve(intern(n.inputs.front()), keys);
      const auto &orderedInput = physical->nodes[input];
      const auto sortCpu = inputRows * std::log2(std::max(2.0, inputRows));
      const auto sortBytes = bounded(inputRows * base.rowBytes);
      const auto sortIo = sortBytes > c.options.memoryBytes ? 2 * sortBytes / c.options.pageBytes : 0;
      const auto local = plus(physical->nodes[children[0]].total, {sortCpu, sortIo, sortBytes});
      if (orderedInput.total.score(c.options.weights) <= local.score(c.options.weights)) {
        sorted.inputs[0] = input;
        ready = true;
      }
    }
    sorted.self.cpu =
        inputRows + keyCpu +
        (ready ? 0 : inputRows * std::log2(std::max(2.0, inputRows)));
    sorted.self.memory = ready ? base.rowBytes : inputRows * base.rowBytes;
    sorted.self.io = sorted.self.memory > c.options.memoryBytes
                         ? 2 * sorted.self.memory / c.options.pageBytes
                         : 0;
    assignNodeOrdering(sorted, keys);
    return choose(best, addPlan(sorted));
  }
  case RelKind::Project:
  case RelKind::Calc: {
    const bool calc=n.kind==RelKind::Calc;
    base.rows=calc && !n.rexPredicates.empty()?std::min(inputRows,base.rows):inputRows;
    base.kind=calc?PhysicalKind::Calc:PhysicalKind::Project;
    if (calc) {
      base.self.cpu=bounded(inputRows*(.05+n.rexPredicates.size()*.75));
      base.description="scalar predicates and projection in one pass";
      if (n.rexKeys.empty()) {
        copyNodeOrdering(base, physical->nodes[children[0]]);
        if (c.options.enableDistributionPlanning)
          base.distribution = physical->nodes[children[0]].distribution;
        return addPlan(base);
      }
    }
    if (c.options.enableDistributionPlanning) {
      const auto &childDist = physical->nodes[children[0]].distribution;
      if (childDist.kind == DistributionKind::Hash) {
        const bool allKept = std::all_of(childDist.keys.begin(), childDist.keys.end(),
            [&](const ColumnRef &k) {
              return std::any_of(n.outputs.begin(), n.outputs.end(),
                                 [&](const ColumnRef &o) { return sameColumn(o, k); });
            });
        base.distribution = allKept ? childDist : DistributionTrait{};
      } else {
        base.distribution = childDist;
      }
    }
    base.self.cpu =
        bounded(base.self.cpu +
                base.rows * std::max<std::size_t>(1, n.rexKeys.size()) * .1);
    clearNodeOrdering(base);
    for (const auto &inKey : physical->nodes[children[0]].orderKeys) {
      bool mapped = false;
      if (std::any_of(n.rexKeys.begin(), n.rexKeys.end(), [&](auto key) {
            return rexExprKind(logical, key) == ExprKind::Star;
          })) {
        const auto found = std::find_if(
            n.outputs.begin(), n.outputs.end(),
            [&](const auto &column) { return sameColumn(column, inKey.column); });
        if (found != n.outputs.end()) {
          base.ordering.push_back(*found);
          base.orderKeys.push_back(OrderKey{*found, inKey.descending, inKey.nullOrdering});
          mapped = true;
        }
      }
      for (std::size_t i = 0;
           !mapped && i < n.rexKeys.size() && i < n.outputs.size(); ++i) {
        if (rexExprKind(logical, n.rexKeys[i]) == ExprKind::Name)
          if (auto column = resolveColumn(logical, n.rexKeys[i]);
              column && sameColumn(*column, inKey.column)) {
            base.ordering.push_back(n.outputs[i]);
            base.orderKeys.push_back(OrderKey{n.outputs[i], inKey.descending, inKey.nullOrdering});
            mapped = true;
            break;
          }
      }
      if (!mapped)
        break;
    }
    auto projected=calc?std::nullopt:projectedScan(n,physical->nodes[children.front()],base);
    const auto baseline=addPlan(base);
    return projected?choose(baseline,addPlan(std::move(*projected))):baseline;
  }
  case RelKind::Sort: {
    base.rows=inputRows;
    base.kind = PhysicalKind::Sort;
    assignNodeOrdering(base, orderingKeys(n));
    const bool ready =
        ordered(physical->nodes[children[0]].orderKeys, base.orderKeys);
    base.self.cpu =
        ready ? 0 : inputRows * std::log2(std::max(2.0, inputRows));
    base.self.memory = ready ? 0 : bounded(inputRows * base.rowBytes);
    base.self.io = base.self.memory > c.options.memoryBytes
                       ? 2 * base.self.memory / c.options.pageBytes
                       : 0;
    if (ready)
      base.description = "required ordering already provided by the input";
    return addPlan(base);
  }
  case RelKind::Limit: {
    if (n.withTies) {
      base.rows = n.rowLimit == 0 ? 0 : std::max(0., inputRows - n.rowOffset.value_or(0));
      base.description = "WITH TIES keeps peers of the last ordered row; peer count is not estimated";
    } else if(n.rowOffset && n.rowLimit)base.rows=std::min(std::max(0.,inputRows-*n.rowOffset),*n.rowLimit);
    else base.rows=std::min(base.rows,inputRows);
    base.kind = PhysicalKind::Limit;
    base.self.cpu = base.rows * .01;
    copyNodeOrdering(base, physical->nodes[children[0]]);
    auto best = addPlan(base);
    const auto sort = node(n.inputs[0]);
    if (!n.withTies && n.rowLimit && n.rowOffset && sort.kind == RelKind::Sort &&
        sort.inputs.size() == 1) {
      auto child = solve(intern(sort.inputs[0]));
      const auto input = physical->nodes[child];
      auto top = base;
      top.kind = PhysicalKind::TopNSort;
      top.inputs = {child};
      const auto capacity =
          std::max(1.0, std::min(input.rows, *n.rowLimit + *n.rowOffset));
      top.self.cpu = input.rows * std::log2(std::max(2.0, capacity));
      top.self.memory = capacity * input.rowBytes;
      top.self.io =
          top.self.memory > c.options.memoryBytes
              ? 2 * input.rows * input.rowBytes / c.options.pageBytes
              : 0;
      assignNodeOrdering(top, orderingKeys(sort));
      top.description = "bounded top-N heap; input still fully inspected";
      best = choose(best, addPlan(top));
      if (auto orderedIndex = nonNullIndexFirst(n, sort, base))
        best = choose(best, addPlan(std::move(*orderedIndex)));
    }
    return best;
  }
  case RelKind::Window: {
    base.rows=inputRows;
    base.kind = PhysicalKind::Window;
    std::size_t ordered=0,functions=0,extrema=0,ignoreNulls=0;
    for (const auto &group:n.windowGroups) {
      ordered+=group.ordered;
      functions+=group.functions.size();
      for (const auto ref:group.functions) {
        c.stop();
        if (!rexExprFlags(logical, ref).hasModel) continue;
        const auto [wq, we] = rexProvenance(logical, ref); const auto &window = exprAt(logical, wq, we);
        if (window.extraOrEmpty().windowNullTreatment && window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore)
          ++ignoreNulls;
        if (window.operands.empty()) continue;
        const auto *call=&exprAt(logical,wq,window.operands.front());
        if (call->kind==ExprKind::AggregateFilter && !call->operands.empty())
          call=&exprAt(logical,wq,call->operands.front());
        const auto op=builtinOperator(logical.program.sourceDialect,call->name,call->nameQuoted,call->operands.size());
        if (op && op->kind==RoutineKind::Aggregate && (op->name=="MIN" || op->name=="MAX")) ++extrema;
      }
    }
    const auto passes=std::log2(std::max(2.0,inputRows));
    base.self.cpu =
        bounded(inputRows*(passes*(ordered+extrema)+
            std::max<std::size_t>(1,functions) + ignoreNulls - n.nonNullWindowSums.size()*.05));
    const auto workspace = std::max(extrema ? 2*sizeof(std::optional<std::int64_t>) : 0,
                                    ignoreNulls ? 2*sizeof(std::size_t) : 0);
    base.self.memory = bounded(inputRows*(base.rowBytes + workspace) + (ignoreNulls ? sizeof(std::size_t) : 0));
    base.self.io = base.self.memory > c.options.memoryBytes
                       ? 2 * base.self.memory / c.options.pageBytes
                       : 0;
    base.description = std::to_string(n.windowGroups.size())+" window groups; "+
                       std::to_string(ordered)+" partition/order passes";
    if (extrema) base.description+=", "+std::to_string(extrema)+" frame extrema";
    if (ignoreNulls) base.description += ", " + std::to_string(ignoreNulls) + " non-null position indexes";
    return addPlan(base);
  }
  case RelKind::Subquery:
    base.kind = PhysicalKind::Subquery;
    base.cteMaterialized = n.materialized;
    base.description =
        (n.materialized && n.cteReferenceCount >= 2)
            ? ("auto-materialized shared CTE (" +
               std::to_string(n.cteReferenceCount) + " references)")
            : n.materialized ? "explicitly materialized CTE boundary"
            : n.correlated ? "correlated subquery dependency"
                           : "derived/CTE/scalar dependency";
    base.self.cpu = base.rows * .01;
    if (n.materialized) {
      base.self.memory=bounded(base.rows*base.rowBytes);
      if (base.self.memory>c.options.memoryBytes)
        base.self.io=2*base.self.memory/c.options.pageBytes;
    }
    return addPlan(base);
  case RelKind::Coerce:
    base.kind = PhysicalKind::Project;
    base.rows = inputRows;
    copyNodeOrdering(base, physical->nodes[children.front()]);
    base.self.cpu = bounded(inputRows * .02 * n.integerWidenings.size());
    base.description = "exact signed integer widening with preserved input order";
    return addPlan(base);
  case RelKind::Rename:
    base.kind = PhysicalKind::Project;
    base.rows = inputRows;
    base.description = "preserve the original set output columns by position";
    return addPlan(base);
  case RelKind::Modify:
    base.kind = PhysicalKind::Modify;
    base.self.cpu = base.rows * 2;
    base.self.io = base.rows * base.rowBytes / c.options.pageBytes;
    if (modelQuery(logical,n.query).kind==StatementKind::Merge) {
      base.assumedStatistics=true;
      base.description="MERGE candidate rows; ordered branch selectivity, duplicate-match errors and write effects are not modeled";
      return addPlan(base);
    }
    base.description = modelQuery(logical, n.query).replaceExisting
                           ? "REPLACE may delete conflicting rows and insert replacements; conflict and trigger costs are unknown"
                           : "generic row modification estimate; locks, triggers, constraint/index maintenance not modeled";
    return addPlan(base);
  }
  c.fail(n.origin, "unknown logical operator");
}

PlanId Memo::solve(GroupId group, const std::vector<OrderKey> &required,
                 const DistributionTrait &requiredDist) {
  c.stop();
  const DistributionTrait effDist =
      c.options.enableDistributionPlanning ? requiredDist : DistributionTrait{};
  TraitKey trait{group, {required}, effDist};
  if (auto it = winners.find(trait); it != winners.end())
    return it->second;
  c.charge(trait.approxBytes() + 128);
  if (!solving.insert(trait).second)
    c.fail(node(groups[group].original).origin, "cyclic memo dependency");
  PlanId best = 0;
  auto alternatives = baseline ? std::vector<RelId>{groups[group].original}
                               : groups[group].alternatives;
  for (auto rel : alternatives) {
    auto candidate = implementation(group, rel, required, effDist);
    if (!best ||
        physical->nodes[candidate].total.score(c.options.weights) + 1e-9 <
            physical->nodes[best].total.score(c.options.weights))
      best = candidate;
  }
  solving.erase(trait);
  winners[trait] = best;
  return best;
}

void Memo::build(PhysicalPlan &target, GroupId root, bool original) {
  physical = &target; target.nodes.clear(); target.nodes.emplace_back();
  winners.clear(); solving.clear(); baseline = original;
  const DistributionTrait rootDist = (c.options.enableDistributionPlanning && !original)
      ? DistributionTrait{DistributionKind::Singleton, {}} : DistributionTrait{};
  target.root = solve(root, {}, rootDist);
}

} // namespace quesail::sql::optimizer::detail
