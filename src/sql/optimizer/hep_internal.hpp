#pragma once
#include "optimizer_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <charconv>
#include <tuple>

namespace quesail::sql::optimizer::detail {

struct HepLimit {};
inline bool same(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}
inline bool columns(const std::vector<ColumnRef> &a, const std::vector<ColumnRef> &b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
}
inline bool expressions(const std::vector<ExpressionRef> &a, const std::vector<ExpressionRef> &b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
      [](const auto &x, const auto &y) { return x.query == y.query && x.expression == y.expression; });
}

enum class SqlTruth { False, Unknown, True };
inline constexpr unsigned truthBit(SqlTruth value) { return 1u << static_cast<unsigned>(value); }
inline constexpr auto False = truthBit(SqlTruth::False);
inline constexpr auto Unknown = truthBit(SqlTruth::Unknown);
inline constexpr auto True = truthBit(SqlTruth::True);
inline constexpr std::array sqlTruthValues{SqlTruth::False, SqlTruth::Unknown, SqlTruth::True};

inline unsigned combineTruth(unsigned left, unsigned right, bool conjunction) {
  unsigned result = 0;
  for (const auto a : sqlTruthValues)
    for (const auto b : sqlTruthValues)
      if ((left & truthBit(a)) && (right & truthBit(b)))
        result |= truthBit(conjunction ? std::min(a, b) : std::max(a, b));
  return result;
}

using Binding=std::tuple<compiler::QueryId,std::size_t,std::size_t>;
enum class SetColumnTypes { SignedIntegers, NativeScalars };
struct VerifiedSetArm {
  RelId input;
  std::vector<IntegerWidening> widenings;
};
struct SetFilterArm {
  RelId scan;
  std::vector<ExpressionRef> projection, predicates;
};
enum class ProjectionFilterPath { Direct, Sort, Window };
struct JoinComparison {
  ColumnRef column;
  std::string operation;
  std::int64_t value;
  compiler::ExprId literal;
  compiler::SourceRange origin;
  compiler::TypeId type;
};
using JoinRestriction = std::tuple<std::string, std::string, std::int64_t>;
struct JoinInference {
  compiler::ExprId key;
  JoinComparison condition;
};

class HepPlanner {
  PlannerContext &c;
  LogicalPlan &plan;
  const bool postgresSemantics;
  RelMetadataQuery metadata;
  std::size_t charged=0;
  std::map<RelId,RelId> memo;
  std::set<RelId> active;
  RelId append(RelNode n);
  const RelProperties &properties(RelId id);
  compiler::TypeId outputType(RelId id,std::size_t ordinal,std::size_t depth=0);
  void preserveValuesTypes(RelId original,RelNode &values);
  bool literalLimit(const RelNode &n) const;
  std::optional<Binding> columnIdentity(ExpressionRef ref,std::size_t depth=0);
  RelId removeDependentGroupKeys(RelId id, const RelNode &aggregate, const RelNode &input);
  RelId removeSingletonAggregate(RelId id, RelNode project);
  RelId filterCaseAggregates(RelId id, RelNode project);
  std::string nativeUnaryAggregate(ExpressionRef ref) const;
  std::string nativeExtremum(ExpressionRef ref) const;
  RelId reduceGroupKeyExtrema(RelId id,RelNode project);
  RelId moveGlobalAggregateFilter(RelId id,RelNode project);
  RelId mergeAggregateProject(RelId id,RelNode project);
  RelId expandDistinctAggregates(RelId id,RelNode project);
  RelId pruneAggregateOutputs(RelId id,RelNode project);
  RelId preaggregateJoinInput(RelId id,RelNode project);
  RelId mergeExtremumAggregates(RelId id, const RelNode &project);
  RelId reduceBigintAverage(RelId id,const RelNode &project);
  RelId splitGroupingSets(RelId id, const RelNode &project);
  bool pureSortKey(ExpressionRef ref,std::size_t depth=0);
  bool fixedLiteral(ExpressionRef ref, std::size_t depth = 0);
  RelId mergeDirectProjections(RelId id, const RelNode &outer);
  bool exactValuesType(const compiler::SqlType &type) const;
  bool valuesPredicate(ExpressionRef ref, const RelNode &input, std::size_t depth = 0);
  RelId reduceValues(RelId id, const RelNode &operation);
  std::optional<std::map<Binding,compiler::ExprId>> columnsFixedByFilter(RelId input, compiler::QueryId query);
  RelId pullUpConstantGroupKeys(RelId id,const RelNode &project);
  RelId removeConstantSortKeys(RelId id, const RelNode &sort);
  bool pureSortKeys(const RelNode &n);
  bool scalarType(ExpressionRef ref) const;
  std::optional<unsigned> postgresPredicateOnNullSide(ExpressionRef ref, std::size_t nullSide,
      std::size_t otherSide, std::size_t &visited, std::size_t depth = 0);
  RelId simplifyOuterJoin(RelId id, const RelNode &filter, RelNode join);
  std::optional<RelNode> membershipPreFilter(const RelNode &where,ExpressionRef selected);
  RelId decorrelateExists(RelId id, const RelNode &where);
  RelId decorrelateOrSubquery(RelId id, const RelNode &where);
  RelId unnestDependentJoin(RelId id, const RelNode &node);
  RelId unnestScalarProjection(RelId id, const RelNode &project);
  RelId rewriteInSubquery(RelId id, const RelNode &where,bool marked=false);
  bool directProjection(const RelNode &project, const RelNode &input);
  bool safeMembershipInputFilter(const RelNode &filter);
  std::optional<RelId> preservedOuterScan(const RelNode &join,compiler::QueryId owner,
                                          bool requireUnique);
  RelId removeUnusedOuterJoin(RelId id, const RelNode &project);
  RelId removeAggregateJoin(RelId id,const RelNode &top);
  RelId removeChainedOuterInput(RelId id,RelNode project,bool aggregated);
  RelId trimJoinInputs(RelId id,const RelNode &project);
  RelId trimUnaryInput(RelId id,const RelNode &project,RelKind operation);
  RelId trimCorrelateInputs(RelId id,const RelNode &project);
  RelId pushAggregateFilter(RelId id, const RelNode &filter, RelNode aggregate);
  RelId pushUnpivotFilter(RelId id,const RelNode &filter,RelNode unpivot);
  RelId pushCorrelateFilter(RelId id,const RelNode &filter,RelNode correlate);
  const RelNode *directSetInput(RelId id, compiler::QueryId owner);
  std::optional<std::vector<RelId>> collectDirectSetArms(const RelNode &root);
  compiler::TypeId directSetArmType(RelId leaf, std::size_t ordinal);
  std::optional<std::vector<RelId>> verifiedAggregateUnionLeaves(const RelNode &root);
  RelId pullUpUnionConstants(RelId id,const RelNode &set);
  RelId pushProjectionIntoUnion(RelId id,const RelNode &project);
  RelId pushAggregateIntoUnion(RelId id, const RelNode &project);
  std::optional<std::vector<VerifiedSetArm>> verifySetArms(
      const RelNode &set, const compiler::ModelStatement &owner, SetColumnTypes allowed);
  RelId applySetWidenings(VerifiedSetArm arm);
  RelId pushSetFilter(RelId id, const RelNode &filter, const RelNode &wrapper);
  std::optional<SetFilterArm> setFilterArm(RelId input, compiler::QueryId owner,
                                             const RelNode &set);
  RelId mergeSetFilters(RelId id,const RelNode &set);
  std::optional<std::set<std::string>> commonWindowPartitions(const RelNode &project,RelId scanId);
  RelId markNonNullWindowSums(RelId id,RelNode window);
  RelId pushProjectionFilter(RelId id, const RelNode &filter, RelNode wrapper,
                             ProjectionFilterPath path = ProjectionFilterPath::Direct);
  RelId pushUnionTopN(RelId id, const RelNode &limit, RelNode sort);
  RelId pushOuterJoinTopN(RelId id, const RelNode &limit, RelNode sort);
  static bool containsOutput(const RelNode &node, const ColumnRef &column);
  RelId pruneSetInput(RelId id, const RelNode &set);
  RelId deriveJoinNullFilters(RelId id, RelNode join);
  std::optional<JoinComparison> transitiveComparison(ExpressionRef ref);
  RelId removeDuplicatePredicates(RelId id, const RelNode &filter);
  RelId removeWeakerIntegerBounds(RelId id, const RelNode &filter);
  RelId narrowIntegerPointSets(RelId id, const RelNode &filter);
  RexSimplifyContext buildRexCtx(RelId relId);
  RelId applyRexSimplify(RelId id, const RelNode &n);
  RelId applyDeclarativeRule(RelId id, std::string_view ruleName);
  RelId applyRexJoinEquivalencePushdown(RelId id, const RelNode &join);
  bool totalTransitivePredicates(const std::vector<ExpressionRef> &terms, compiler::QueryId query);
  std::optional<std::size_t> transitiveBaseTable(RelId input, const compiler::ModelStatement &q);
  bool canSkipEmptyFilteredScan(const RelNode &filter);
  RelId filterInferredJoinInput(RelId input, compiler::ModelStatement &q, compiler::SourceRange origin,
                               const std::vector<JoinInference> &inferred);
  RelId pushTransitiveInnerGraph(RelId id, compiler::ModelStatement &q);
  RelId pushTransitiveJoinPredicates(RelId id, const RelNode &owner);
  RelId rule(RelId id,HepRule rule);
  RelId apply(RelId id,const std::vector<HepRule> &rules);
  RelId visit(RelId id,std::size_t depth,const std::vector<HepRule> &rules);
public:
  explicit HepPlanner(PlannerContext &context):c(context),plan(context.result.logical),
      postgresSemantics(nativePostgres(plan.program.sourceProfile())),
      metadata(plan,{context.options.maxNodes,context.options.maxDepth,
        std::min<std::size_t>(4*1024*1024,context.options.maxBytes),[&context]{context.stop();return false;}}){}
  RelId run();
};

} // namespace quesail::sql::optimizer::detail
