#pragma once
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/qualified_interval.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "quesail/sql/compiler/null_comparison.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer::detail {

constexpr std::size_t assumedRecursiveIterations = 8;
using namespace compiler;
struct MemoLimit : PlannerBudget {};
struct Estimate {
  double rows = 0, bytes = 64;
  bool assumed = false;
};
inline bool sameColumn(const ColumnRef &a, const ColumnRef &b);
struct RelDigest {
  RelKind kind = RelKind::Values;
  compiler::QueryId query = 0;
  std::optional<std::size_t> table;
  ScanSource scanSource = ScanSource::Unverified;
  compiler::JoinKind join = compiler::JoinKind::Inner;
  compiler::SetKind setKind = compiler::SetKind::Union;
  SetAlgorithm setAlgorithm = SetAlgorithm::Native;
  bool distinct = false, scalar = false, correlated = false,
       fixedOrder = false, materialized = false,
       withTies = false, withOrdinality = false;
  std::size_t valueCount = 1;
  compiler::QueryId workingTableOf = 0;
  RelId workingSeed = 0;
  std::optional<double> rowLimit, rowOffset;
  std::optional<compiler::TableSampling> sampling;
  std::vector<GroupId> inputGroups;
  std::vector<ExpressionRef> predicates;
  std::vector<RexId> rexPredicates;
  std::optional<JoinKeyPair> membershipKeys;
  std::optional<JoinKeyPair> correlationKeys;
  std::vector<ExpressionRef> keys;
  std::vector<IntegerWidening> integerWidenings;
  std::vector<compiler::TypeId> valueTypes;
  std::vector<std::vector<ExpressionRef>> groupingSets;
  std::vector<WindowGroup> windowGroups;
  std::vector<ExpressionRef> nonNullWindowSums;
  std::vector<ColumnRef> outputs;
  std::vector<bool> descending;
  std::vector<std::string> nullOrdering;
  std::size_t hashValue = 0;

  static void hashCombine(std::size_t &seed, std::size_t v) {
    seed ^= v + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
  }
  static bool sameExpr(const ExpressionRef &a, const ExpressionRef &b) {
    return a.query == b.query && a.expression == b.expression;
  }
  static bool sameOptDouble(const std::optional<double> &a, const std::optional<double> &b) {
    if (a.has_value() != b.has_value())
      return false;
    return !a || *a == *b;
  }
  static std::size_t hashDouble(double d) {
    if (d == 0.0)
      d = 0.0; // Canonicalize -0.0
    return std::hash<double>{}(d);
  }
  void computeHash() {
    std::size_t h = std::hash<int>{}(static_cast<int>(kind));
    hashCombine(h, std::hash<compiler::QueryId>{}(query));
    hashCombine(h, table ? (*table + 1) : 0);
    hashCombine(h, static_cast<std::size_t>(scanSource));
    hashCombine(h, static_cast<std::size_t>(join));
    hashCombine(h, static_cast<std::size_t>(setKind));
    hashCombine(h, static_cast<std::size_t>(setAlgorithm));
    const std::size_t flags = (std::size_t(distinct) << 0) | (std::size_t(scalar) << 1) |
                              (std::size_t(correlated) << 2) | (std::size_t(fixedOrder) << 3) |
                              (std::size_t(materialized) << 4) | (std::size_t(withTies) << 5) |
                              (std::size_t(withOrdinality) << 6);
    hashCombine(h, flags);
    hashCombine(h, valueCount);
    hashCombine(h, workingTableOf);
    hashCombine(h, workingSeed);
    if (rowLimit)
      hashCombine(h, hashDouble(*rowLimit));
    if (rowOffset)
      hashCombine(h, hashDouble(*rowOffset));
    if (sampling) {
      hashCombine(h, static_cast<std::size_t>(sampling->method));
      hashCombine(h, sampling->milliPercent);
      if (sampling->repeatable)
        hashCombine(h, *sampling->repeatable);
    }
    for (const auto g : inputGroups)
      hashCombine(h, g);
    for (const auto &p : predicates) {
      hashCombine(h, p.query);
      hashCombine(h, p.expression);
    }
    for (const auto rp : rexPredicates)
      hashCombine(h, rp);
    if (membershipKeys) {
      hashCombine(h, membershipKeys->left.query);
      hashCombine(h, membershipKeys->left.expression);
      hashCombine(h, membershipKeys->right.query);
      hashCombine(h, membershipKeys->right.expression);
    }
    if (correlationKeys) {
      hashCombine(h, correlationKeys->left.query);
      hashCombine(h, correlationKeys->left.expression);
      hashCombine(h, correlationKeys->right.query);
      hashCombine(h, correlationKeys->right.expression);
    }
    for (const auto &k : keys) {
      hashCombine(h, k.query);
      hashCombine(h, k.expression);
    }
    for (const auto &w : integerWidenings) {
      hashCombine(h, w.ordinal);
      hashCombine(h, w.source);
      hashCombine(h, w.target);
    }
    for (const auto t : valueTypes)
      hashCombine(h, t);
    for (const auto &gs : groupingSets) {
      hashCombine(h, gs.size());
      for (const auto &r : gs) {
        hashCombine(h, r.query);
        hashCombine(h, r.expression);
      }
    }
    for (const auto &wg : windowGroups) {
      hashCombine(h, wg.ordered ? 1 : 0);
      for (const auto &r : wg.functions) {
        hashCombine(h, r.query);
        hashCombine(h, r.expression);
      }
    }
    for (const auto &z : nonNullWindowSums) {
      hashCombine(h, z.query);
      hashCombine(h, z.expression);
    }
    for (const auto &o : outputs) {
      hashCombine(h, o.query);
      hashCombine(h, o.table);
      hashCombine(h, std::hash<std::string>{}(o.name));
    }
    for (const bool d : descending)
      hashCombine(h, d ? 1 : 0);
    for (const auto &n : nullOrdering)
      hashCombine(h, std::hash<std::string>{}(n));
    hashValue = h;
  }

  std::size_t approxBytes() const {
    std::size_t total = sizeof(RelDigest) +
                        inputGroups.size() * sizeof(GroupId) +
                        predicates.size() * sizeof(ExpressionRef) +
                        rexPredicates.size() * sizeof(RexId) +
                        keys.size() * sizeof(ExpressionRef) +
                        integerWidenings.size() * sizeof(IntegerWidening) +
                        valueTypes.size() * sizeof(compiler::TypeId) +
                        nonNullWindowSums.size() * sizeof(ExpressionRef) +
                        outputs.size() * (sizeof(ColumnRef) + 16) +
                        descending.size();
    for (const auto &gs : groupingSets)
      total += gs.size() * sizeof(ExpressionRef);
    for (const auto &wg : windowGroups)
      total += wg.functions.size() * sizeof(ExpressionRef);
    for (const auto &n : nullOrdering)
      total += sizeof(std::string) + n.size();
    return total;
  }

  bool operator==(const RelDigest &other) const {
    if (hashValue != other.hashValue || kind != other.kind || query != other.query ||
        table != other.table || scanSource != other.scanSource || join != other.join ||
        setKind != other.setKind || setAlgorithm != other.setAlgorithm ||
        distinct != other.distinct || scalar != other.scalar ||
        correlated != other.correlated || fixedOrder != other.fixedOrder ||
        materialized != other.materialized || withTies != other.withTies ||
        withOrdinality != other.withOrdinality || valueCount != other.valueCount ||
        workingTableOf != other.workingTableOf || workingSeed != other.workingSeed ||
        !sameOptDouble(rowLimit, other.rowLimit) || !sameOptDouble(rowOffset, other.rowOffset) ||
        inputGroups != other.inputGroups || valueTypes != other.valueTypes ||
        descending != other.descending || nullOrdering != other.nullOrdering ||
        rexPredicates != other.rexPredicates)
      return false;
    if (sampling.has_value() != other.sampling.has_value())
      return false;
    if (sampling && (sampling->method != other.sampling->method ||
                     sampling->milliPercent != other.sampling->milliPercent ||
                     sampling->repeatable != other.sampling->repeatable))
      return false;
    if (predicates.size() != other.predicates.size() ||
        !std::equal(predicates.begin(), predicates.end(), other.predicates.begin(), sameExpr))
      return false;
    if (membershipKeys.has_value() != other.membershipKeys.has_value())
      return false;
    if (membershipKeys && (!sameExpr(membershipKeys->left, other.membershipKeys->left) ||
                           !sameExpr(membershipKeys->right, other.membershipKeys->right)))
      return false;
    if (correlationKeys.has_value() != other.correlationKeys.has_value())
      return false;
    if (correlationKeys && (!sameExpr(correlationKeys->left, other.correlationKeys->left) ||
                            !sameExpr(correlationKeys->right, other.correlationKeys->right)))
      return false;
    if (keys.size() != other.keys.size() ||
        !std::equal(keys.begin(), keys.end(), other.keys.begin(), sameExpr))
      return false;
    if (integerWidenings.size() != other.integerWidenings.size() ||
        !std::equal(integerWidenings.begin(), integerWidenings.end(), other.integerWidenings.begin(),
                    [](const IntegerWidening &a, const IntegerWidening &b) {
                      return a.ordinal == b.ordinal && a.source == b.source && a.target == b.target;
                    }))
      return false;
    if (groupingSets.size() != other.groupingSets.size())
      return false;
    for (std::size_t i = 0; i < groupingSets.size(); ++i) {
      if (groupingSets[i].size() != other.groupingSets[i].size() ||
          !std::equal(groupingSets[i].begin(), groupingSets[i].end(),
                      other.groupingSets[i].begin(), sameExpr))
        return false;
    }
    if (windowGroups.size() != other.windowGroups.size())
      return false;
    for (std::size_t i = 0; i < windowGroups.size(); ++i) {
      if (windowGroups[i].ordered != other.windowGroups[i].ordered ||
          windowGroups[i].functions.size() != other.windowGroups[i].functions.size() ||
          !std::equal(windowGroups[i].functions.begin(), windowGroups[i].functions.end(),
                      other.windowGroups[i].functions.begin(), sameExpr))
        return false;
    }
    if (nonNullWindowSums.size() != other.nonNullWindowSums.size() ||
        !std::equal(nonNullWindowSums.begin(), nonNullWindowSums.end(),
                    other.nonNullWindowSums.begin(), sameExpr))
      return false;
    if (outputs.size() != other.outputs.size() ||
        !std::equal(outputs.begin(), outputs.end(), other.outputs.begin(), sameColumn))
      return false;
    return true;
  }
};

struct RelDigestHash {
  std::size_t operator()(const RelDigest &d) const noexcept { return d.hashValue; }
};

inline bool sameOrderKey(const OrderKey &a, const OrderKey &b) {
  return sameColumn(a.column, b.column) && a.descending == b.descending &&
         a.nullOrdering == b.nullOrdering;
}

inline std::vector<OrderKey> columnsToOrderKeys(const std::vector<ColumnRef> &cols,
                                         bool descending = false) {
  std::vector<OrderKey> out;
  out.reserve(cols.size());
  for (const auto &c : cols)
    out.push_back(OrderKey{c, descending, {}});
  return out;
}

inline std::vector<ColumnRef> orderKeysToColumns(const std::vector<OrderKey> &keys) {
  std::vector<ColumnRef> out;
  out.reserve(keys.size());
  for (const auto &k : keys)
    out.push_back(k.column);
  return out;
}

inline bool isIndexCovering(const IndexStatistics &index, const std::vector<ColumnRef> &needed) {
  if (needed.empty())
    return false;
  for (const auto &col : needed) {
    const bool inKeys = std::find(index.columns.begin(), index.columns.end(), col.name) !=
                        index.columns.end();
    const bool inInc = std::find(index.includeColumns.begin(), index.includeColumns.end(),
                                 col.name) != index.includeColumns.end();
    if (!inKeys && !inInc)
      return false;
  }
  return true;
}

inline void assignNodeOrdering(PhysicalNode &node, std::vector<OrderKey> keys) {
  node.ordering = orderKeysToColumns(keys);
  node.orderKeys = std::move(keys);
}

inline void copyNodeOrdering(PhysicalNode &dst, const PhysicalNode &src) {
  dst.ordering = src.ordering;
  dst.orderKeys = src.orderKeys;
}

inline void clearNodeOrdering(PhysicalNode &node) {
  node.ordering.clear();
  node.orderKeys.clear();
}

struct OrderTrait {
  std::vector<OrderKey> keys;
  bool operator<(const OrderTrait &other) const {
    return std::lexicographical_compare(
        keys.begin(), keys.end(), other.keys.begin(), other.keys.end(),
        [](const OrderKey &a, const OrderKey &b) {
          return std::tie(a.column.query, a.column.table, a.column.name,
                          a.descending, a.nullOrdering) <
                 std::tie(b.column.query, b.column.table, b.column.name,
                          b.descending, b.nullOrdering);
        });
  }
  bool operator==(const OrderTrait &other) const {
    return keys.size() == other.keys.size() &&
           std::equal(keys.begin(), keys.end(), other.keys.begin(), sameOrderKey);
  }
  std::size_t approxBytes() const {
    std::size_t bytes = 0;
    for (const auto &k : keys)
      bytes += sizeof(OrderKey) + k.column.name.size() + k.nullOrdering.size();
    return bytes;
  }
};

struct TraitKey {
  GroupId group = 0;
  OrderTrait order;
  DistributionTrait distribution;
  bool operator<(const TraitKey &other) const {
    if (group != other.group)
      return group < other.group;
    if (!(order == other.order))
      return order < other.order;
    return distribution < other.distribution;
  }
  std::size_t approxBytes() const {
    return sizeof(TraitKey) + order.approxBytes() + distribution.approxBytes();
  }
};

struct JoinGraphKey {
  compiler::QueryId query = 0;
  std::vector<RelId> scans;
  std::vector<std::pair<compiler::QueryId, compiler::ExprId>> conditions;
  std::vector<std::pair<compiler::QueryId, compiler::ExprId>> keys;
  bool operator<(const JoinGraphKey &other) const {
    return std::tie(query, scans, conditions, keys) <
           std::tie(other.query, other.scans, other.conditions, other.keys);
  }
  std::size_t approxBytes() const {
    return sizeof(JoinGraphKey) + scans.size() * sizeof(RelId) +
           (conditions.size() + keys.size()) * sizeof(std::pair<compiler::QueryId, compiler::ExprId>);
  }
};

struct Group {
  RelId original = 0;
  std::vector<RelId> alternatives;
  std::unordered_set<RelDigest, RelDigestHash> digests;
  Estimate estimate;
  RowBounds bounds;
};
inline double bounded(double n) {
  return std::isfinite(n) ? std::max(0.0, std::min(1e80, n)) : 1e80;
}
inline bool sameColumn(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}
inline Cost plus(Cost a, const Cost &b) {
  a.cpu = bounded(a.cpu + b.cpu);
  a.io = bounded(a.io + b.io);
  a.memory = std::max(a.memory, b.memory);
  return a;
}

struct Truth {
  double yes = .25, no = .65;
  bool assumed = true;
};

struct JoinGraph {
  std::vector<RelId> scans;
  std::vector<ExpressionRef> conditions;
  std::array<JoinMask,std::size_t{1}<<maxJoinSearchInputs> originalLeft{};
  std::array<JoinMask,64> tableMasks{};
  std::size_t preservedOuterInputs=0;
};

using LiteralTuple = std::vector<std::optional<std::int64_t>>;

struct MergeJoinOrder {
  std::array<std::vector<ColumnRef>,2> keys;
  std::size_t outputSide = 0;
};

struct TopNPerGroupInfo {
  RelId windowRelId = 0;
  std::size_t limit = 0;
  double partitions = 1.0;
};

class Memo {
  PlannerContext &c;
  LogicalPlan &logical;
  std::unique_ptr<RelMetadataQuery> metadata;
  std::size_t metadataBytes=0;
  const RelProperties *properties(RelId id);
  bool uniqueRows(RelId id);
  std::vector<Group> groups{1};
  std::unordered_map<RelId, GroupId> owner;
  std::unordered_map<RelDigest, GroupId, RelDigestHash> interned;
  std::map<std::pair<QueryId, std::size_t>, TableStatistics> statistics;
  std::map<std::pair<QueryId, ExprId>, std::optional<int>> constantTruths;
  std::set<JoinGraphKey> joinGraphs;
  std::map<std::string,RelId> sharedInputs;
  std::map<TraitKey, PlanId> winners;
  std::set<TraitKey> solving;
  PhysicalPlan *physical = nullptr;
  const OptimizerDialectPolicy dialectPolicy =
      optimizerDialectPolicy(logical.program.sourceProfile());
  bool baseline = false;
  std::size_t expressionCount = 0, physicalCount = 0;
  const RelNode &node(RelId id) const { return logical.nodes.at(id); }
  const ModelSelect &query(QueryId id) const { return modelQuery(logical, id); }
  const TableStatistics &table(QueryId id, std::size_t index);
  bool hasSourceStatistics(const ColumnRef &column) const;
  std::pair<double, bool> ndv(const ColumnRef &col);
  bool knownNullFraction(const ColumnRef &col);
  double nullFraction(const ColumnRef &col);
  const ColumnStatistics *findColumnStats(const ColumnRef &col);
  std::optional<double> numericLiteral(ExpressionRef ref) const;
  std::optional<std::string> literalKey(ExpressionRef ref) const;
  static double histogramCdf(const ColumnStatistics &cs, double value, bool inclusive);
  std::optional<double> mcvEqualitySelectivity(const ColumnRef &col,
                                               const std::string &key,
                                               double nonNull,
                                               bool &assumed);
  std::optional<double> histogramRangeSelectivity(const ColumnRef &col,
                                                  std::string_view op,
                                                  double value,
                                                  double nonNull,
                                                  bool &assumed);
  std::optional<double> advancedColumnPredicateSelectivity(
      const ColumnRef &col, const std::string &op, ExpressionRef litRef, bool &assumed);
  bool nullConstant(const ModelExpression &e) const;
  std::optional<bool> standardNullEquality(QueryId id) const;
  std::optional<int> constantPredicate(ExpressionRef ref, std::size_t depth,
                                       std::size_t &visits);
  std::optional<int> constantPredicate(ExpressionRef ref);
  Truth truth(ExpressionRef ref, std::size_t depth = 0);
  std::pair<double, bool> selectivity(ExpressionRef ref);
  Truth rexTruth(RexId id, const std::vector<ColumnRef> &inputOutputs, std::size_t depth = 0);
  Truth rexAndTruth(const std::vector<RexId> &flatTerms, const std::vector<ColumnRef> &inputOutputs,
                    std::size_t depth = 0);
  std::pair<double, bool> rexSelectivity(RexId id, const std::vector<ColumnRef> &inputOutputs);
  double unpivotFactor(const RelNode &n,bool &assumed);
  double pivotRows(const RelNode &n,double inputRows,bool &assumed);
  Estimate estimate(const RelNode &n);
  RelDigest digest(const RelNode &n);
  GroupId intern(RelId id);
  RelId make(RelNode n);
  bool equivalent(GroupId group, RelNode n, const std::string &rule,
                  RelId before, const std::string &reason);
  std::set<std::pair<QueryId, std::size_t>> tables(RelId id);
  bool contained(const std::vector<ColumnRef> &refs,
                 const std::set<std::pair<QueryId, std::size_t>> &subset);
  bool inner(const RelNode &n) const;
  bool safe(const std::vector<ExpressionRef> &predicates);
  RelId filterInput(const RelNode &owner, RelId input, std::vector<ExpressionRef> predicates);
  void pushJoinCondition(GroupId group, RelId id, const RelNode &join);
  bool orderedJoinOutputs(const RelNode &join) const;
  bool verifiedGraphScan(const RelNode &relation,QueryId queryId);
  JoinMask collectJoinTree(RelId id,QueryId queryId,JoinGraph &graph,std::size_t depth=0,
                           bool preserveOuter=false);
  std::optional<JoinMask> joinConditionInputs(ExpressionRef ref,const JoinGraph &graph,
                                             std::size_t &visits,std::size_t depth=0);
  std::vector<ExpressionRef> outputBindings(const RelNode &root);
  std::optional<std::vector<std::vector<ColumnRef>>> joinProjection(
      const RelNode &root,const JoinGraph &graph,const std::vector<JoinSearchTerm> &terms);
  void reorderJoinGraph(GroupId group,RelId id,const RelNode &root);
  void extractJoinFilter(GroupId group,RelId id,const RelNode &join);
  void transposeJoinProjection(GroupId group,RelId id,const RelNode &relation);
  ExpressionRef booleanExpression(QueryId queryId,SourceRange origin,TypeId type,
                                  ExprKind kind,std::string operation,std::vector<ExprId> operands);
  bool wideningKey(ExpressionRef ref,const RelNode &source);
  std::optional<ColumnRef> appendPrivateField(QueryId queryId,ExpressionRef value,std::string_view prefix);
  void pushComputedEquality(GroupId group,RelId id,const RelNode &operation);
  void groupConstantWithDummyRow(GroupId group,RelId id,const RelNode &project);
  void expandNullSafeConditions(GroupId group,RelId id,const RelNode &relation);
  void splitDisjunctiveJoin(GroupId group,RelId id,const RelNode &join);
  std::vector<ExpressionRef> conjuncts(ExpressionRef ref);
  void inferDisjunctFilters(GroupId group,RelId id,const RelNode &owner);
  void splitFullJoin(GroupId group,RelId id,const RelNode &join);
  std::optional<TypeId> outputType(const RelNode &relation, std::size_t ordinal) const;
  std::optional<TypeId> integerOutputType(const RelNode &relation, std::size_t ordinal) const;
  bool sameIntegerOutputs(const RelNode &left, const RelNode &right);
  void coerceSetInputs(GroupId group, RelId id, const RelNode &set);
  bool directSetProjection(const RelNode &project, const RelNode &set);
  void mergeSets(GroupId group, RelId id, const RelNode &set);
  void reorderIntersect(GroupId group, RelId id, const RelNode &set);
  void alternateDistinctSets(GroupId group,RelId id,const RelNode &set);
  void transposeSemiJoinFilter(GroupId group,RelId id,const RelNode &semi);
  std::optional<RelNode> membershipForJoin(const RelNode &join);
  void correlateEquijoin(GroupId group,RelId id,const RelNode &join);
  void convertUniqueJoinToSemi(GroupId group,RelId id,const RelNode &project);
  void redundantSemiJoin(GroupId group,RelId id,const RelNode &join);
  void transposeSemiInput(GroupId group,RelId id,const RelNode &semi);
  void distributeJoinOverUnion(GroupId group,RelId id,const RelNode &join);
  void unionToDistinct(GroupId group, RelId id, const RelNode &set);
  void pullUpUnionDistinct(GroupId group, RelId id, const RelNode &set);
  void transposeSortProject(GroupId group, RelId id, const RelNode &sort);
  void copyJoinSort(GroupId group,RelId id,const RelNode &sort);
  void scalarCalcAlternatives(GroupId group,RelId id,const RelNode &relation);
  void transposeAggregateFilter(GroupId group,RelId id,const RelNode &aggregate);
  std::optional<LiteralTuple> literalTuple(const RelNode &values, std::size_t offset,
                                           const std::vector<int> &widths);
  void foldValuesUnion(GroupId group, RelId id, const RelNode &set);
  std::string sharedArmSignature(RelId id,const RelNode &set);
  RelId materializeSharedInput(RelId producer,SourceRange origin);
  void shareUnionInputs(GroupId group,RelId id,const RelNode &set);
  void foldLiteralDistinct(GroupId group, RelId id, const RelNode &aggregate);
  void foldEmptyAggregate(GroupId group, RelId id, const RelNode &project);
  void limitExtremum(GroupId group, RelId id, const RelNode &project);
  std::optional<RelNode> unnestInput(const RelNode &relation);
  void unnestAlternatives(GroupId group,RelId id,const RelNode &n);
  void sampleAlternatives(GroupId group,RelId id,const RelNode &n);
  void rules(GroupId group, RelId id);
  PlanId append(PhysicalNode n);
  std::vector<OrderKey> orderingKeys(const RelNode &n);
  std::vector<OrderKey> ascendingOrderingKeys(const RelNode &n);
  bool ordered(const std::vector<OrderKey> &offered,
               const std::vector<OrderKey> &required);
  bool equijoin(const RelNode &n);
  std::optional<MergeJoinOrder> mergeJoinOrder(
      const RelNode &join,const std::vector<OrderKey> &requestedKeys);
  PhysicalNode mergeJoin(const RelNode &join,PhysicalNode base,const MergeJoinOrder &order);
  static bool isRankingWindowName(std::string upperName);
  std::optional<TopNPerGroupInfo> detectTopNPerGroup(const RelNode &filterNode,
                                                      double fallbackInputRows);
  std::pair<std::size_t, std::size_t> estimatePrunedPartitions(
      const TableStatistics &t, QueryId scanQuery, std::size_t scanTable,
      const RelNode &filterNode);
  PlanId enforce(PlanId input, const std::vector<OrderKey> &required);
  PlanId enforceDistribution(PlanId input, const DistributionTrait &required);
  std::optional<std::vector<std::vector<OrderKey>>>
  mergeUnionOrder(const RelNode &set, const std::vector<OrderKey> &requiredKeys);
  std::optional<PhysicalNode> nonNullIndexFirst(const RelNode &limit, const RelNode &sort,
                                                     PhysicalNode base);
  std::optional<PhysicalNode> projectedScan(const RelNode &project,const PhysicalNode &child,
                                             const PhysicalNode &output);
  PlanId implementation(GroupId group, RelId id,
                        const std::vector<OrderKey> &required,
                        const DistributionTrait &requiredDist);
  PlanId solve(GroupId group, const std::vector<OrderKey> &required = {},
               const DistributionTrait &requiredDist = {});
  void build(PhysicalPlan &target, GroupId root, bool original);
public:
  explicit Memo(PlannerContext &context)
      : c(context), logical(c.result.logical) {}
  void run();
};

} // namespace quesail::sql::optimizer::detail
