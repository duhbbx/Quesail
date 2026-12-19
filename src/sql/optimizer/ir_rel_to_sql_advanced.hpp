#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer::ir_advanced {

using DemandMask = std::vector<bool>;
using DemandMap = std::unordered_map<RelId, DemandMask>;

struct DiscoveredCte {
  std::string name;
  compiler::QueryId queryId = 0; // 0 when an unnamed shared RelId is hoisted
  RelId bodyRoot = 0;
  std::vector<std::string> columns;
  compiler::CteMaterialization materialization = compiler::CteMaterialization::Default;
  bool recursive = false;
};

struct CtePlan {
  std::vector<DiscoveredCte> ctes;
  std::unordered_map<compiler::QueryId, std::string> nameByQuery;
  std::unordered_map<RelId, std::string> nameByRel;
  bool hasRecursive = false;
};

struct RenderCallbacks {
  // Renders a non-top-level relational block. Returns empty string and sets err on failure.
  std::function<std::string(RelId, std::string &)> renderBlock;
  // Renders a VALUES cell expression (RexId) within query scope. Returns empty string on failure.
  std::function<std::string(const compiler::ModelStatement &, RexId)> renderValueCell;
  // Allocates a unique derived-table alias (e.g. "sub1", "sub2").
  std::function<std::string()> nextAlias;
  // Enforces stop / visit / byte budgets; sets err and returns false if exceeded.
  std::function<bool(std::size_t, std::string &)> checkBudget;
};

// Materialized and shared CTE discovery (post-order DAG walk + explicit query CTEs).
bool discoverCtes(const LogicalPlan &plan,
                  RelId root,
                  const compiler::GenerationOptions &options,
                  CtePlan &out,
                  std::string &err);

// Emits "WITH [RECURSIVE] name[(cols)] AS [MATERIALIZED|NOT MATERIALIZED] (...) ".
// Leaves out empty and returns true when ctePlan.ctes is empty.
bool emitWithPrefix(const LogicalPlan &plan,
                    const CtePlan &ctePlan,
                    const OptimizerDialectPolicy &policy,
                    const RenderCallbacks &cb,
                    std::string &out,
                    std::string &err);

// Top-down column demand propagation across relational operators so inner derived blocks
// project only demanded columns (preventing exposure of unreferenced columns under GRANT).
DemandMap computeColumnDemand(const LogicalPlan &plan,
                              RelId root,
                              const CtePlan &ctePlan);

// Returns the demand mask for id when present and matching width, otherwise nullptr.
const DemandMask *demandForNode(const DemandMap &map, RelId id, std::size_t width);

// Dialect-accurate SQL type formatting for typed VALUES CAST(... AS <type>).
std::string formatValueTypeSql(const LogicalPlan &plan,
                               compiler::TypeId typeId,
                               const OptimizerDialectPolicy &policy);

// Empty (valueCount == 0) and multi-row typed VALUES emitter honoring
// policy.supportsNativeValues, policy.requiresDualForTablelessSelect,
// policy.supportsBooleanLiterals, and policy.supportsAsOnDerivedTable.
std::string renderTypedValuesSql(const LogicalPlan &plan,
                                 const RelNode &node,
                                 const compiler::ModelStatement &q,
                                 const OptimizerDialectPolicy &policy,
                                 const DemandMask *demand,
                                 bool topLevel,
                                 const RenderCallbacks &cb,
                                 std::string &err);

// Dialect-accurate null-safe equality predicate (IS NOT DISTINCT FROM, <=>, or IS NULL fallback).
std::string formatNullSafeEq(const std::string &lhs,
                             const std::string &rhs,
                             const OptimizerDialectPolicy &policy);

// Alternate SetOperation emitter for SetAlgorithm::NullSafeMembership,
// SetAlgorithm::CorrelatedExists, and SetAlgorithm::BranchAggregate.
std::string renderAlternateSetOpSql(const LogicalPlan &plan,
                                    const RelNode &node,
                                    const OptimizerDialectPolicy &policy,
                                    const DemandMask *demand,
                                    bool topLevel,
                                    const RenderCallbacks &cb,
                                    std::string &err);

} // namespace quesail::sql::optimizer::ir_advanced
