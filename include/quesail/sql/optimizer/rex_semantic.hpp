// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

struct RexEqualityPair {
  RexId left = 0;
  RexId right = 0;
  bool nullSafe = false;
};

struct RexNullTestInfo {
  RexId argument = 0;
  bool testsNull = true;
  bool alwaysNull = false;
};

struct RexBindingInfo {
  compiler::QueryId scope = 0;
  std::size_t table = 0;
  std::size_t column = 0;
  bool localSymbol = false;
  bool hasCoalescedBindings = false;
  std::optional<std::size_t> outputColumn;
  bool resolved = false;
};

struct RexCallSummary {
  std::string upperName;
  std::vector<std::string> name;
  std::vector<bool> nameQuoted;
  std::size_t argCount = 0;
  bool distinct = false;
  bool isAggregate = false;
  bool isWindow = false;
  bool hasWithinGroup = false;
  bool routineResolved = false;
  std::string routineSchema;
  compiler::RoutineKind routineKind = compiler::RoutineKind::Unknown;
  compiler::FunctionVolatility routineVolatility = compiler::FunctionVolatility::Unknown;
  bool hasSubquery = false;
};

struct RexExprFlags {
  bool valid = false;
  bool hasModel = false;
  bool distinct = false;
  bool localSymbol = false;
  bool hasCastType = false;
  bool hasWindow = false;
  bool hasWithinGroup = false;
  bool hasSubquery = false;
  bool unresolvedBooleanName = false;
  bool hasCoalescedBindings = false;
  bool routineResolved = false;
  bool hasOutputColumn = false;
  bool hasBinding = false;
};

// Pure-Rex semantic predicates reading self-contained RexNode fields directly,
// falling back to rex_model_bridge only when node.kind == RexKind::ModelRef.

std::optional<std::uint8_t> rexSignedIntBits(const LogicalPlan &plan, RexId id);

bool rexSameIntegerType(const LogicalPlan &plan, RexId left, RexId right);

std::optional<ColumnRef> rexIsBoundScalarColumn(const LogicalPlan &plan, RexId id);

std::optional<std::int64_t> rexIsExactIntLiteral(const LogicalPlan &plan, RexId id);

// Returns nullopt for unlowered ModelRef nodes because extracting child RexIds requires mutation.
std::optional<RexEqualityPair> rexExtractEqualityPair(const LogicalPlan &plan, RexId id);

// Returns nullopt for unlowered ModelRef nodes because extracting child RexIds requires mutation.
std::optional<RexNullTestInfo> rexExtractNullTest(const LogicalPlan &plan, RexId id);

// True if expression contains volatile calls, subqueries, aggregates, or window calls.
bool rexHasSideEffects(const LogicalPlan &plan, RexId id, std::size_t maxDepth = 48);

std::optional<std::size_t> rexOutputColumnOrdinal(const LogicalPlan &plan, RexId id);

// Returns uppercased unqualified call name for Call nodes, empty otherwise.
std::string rexCallUpperName(const LogicalPlan &plan, RexId id);

// Provenance helpers (never leak internal model expression pointers or handles).
std::pair<compiler::QueryId, compiler::ExprId> rexProvenance(const LogicalPlan &plan, RexId id);
bool rexHasProvenance(const LogicalPlan &plan, RexId id);
bool rexBelongsToQuery(const LogicalPlan &plan, RexId id, compiler::QueryId qid);
// True when id is valid, has no model provenance, and contains no ModelRef descendants.
bool rexIsPure(const LogicalPlan &plan, RexId id);
// Formats {"query":Q,"expression":E} for diagnostic plan dumps.
std::string rexFormatProvenanceJson(const LogicalPlan &plan, RexId id);

// Semantic inspection wrappers covering optimizer passes without exposing ModelExpression.
std::optional<RexBindingInfo> rexBindingInfo(const LogicalPlan &plan, RexId id);
std::optional<RexCallSummary> rexCallSummary(const LogicalPlan &plan, RexId id);
std::optional<compiler::WindowSpec> rexWindowSpec(const LogicalPlan &plan, RexId id);
RexExprFlags rexExprFlags(const LogicalPlan &plan, RexId id);
std::string rexExprOpValue(const LogicalPlan &plan, RexId id);
std::vector<compiler::ExprId> rexExprOperands(const LogicalPlan &plan, RexId id);
std::vector<std::string> rexExprName(const LogicalPlan &plan, RexId id);
std::vector<bool> rexExprNameQuoted(const LogicalPlan &plan, RexId id);
compiler::ValueType rexExprValueType(const LogicalPlan &plan, RexId id);
compiler::QueryId rexExprSubqueryId(const LogicalPlan &plan, RexId id);
compiler::FunctionVolatility rexCallVolatility(const LogicalPlan &plan, RexId id);
// True for an unqualified bare '*' (ModelExprKind::Star with empty name).
bool rexIsBareStar(const LogicalPlan &plan, RexId id);
// True for a literal NULL (ModelExprKind::Null or pure RexKind::Null).
bool rexIsNullLiteral(const LogicalPlan &plan, RexId id);
// True if id is a Call matching a native pg_catalog routine (or unresolved) with given kind.
bool rexIsNativeCatalogRoutine(const LogicalPlan &plan, RexId id,
                               compiler::RoutineKind expectedKind,
                               bool requireImmutable = true);

// Pure-Rex predicate builder for IS NOT NULL.
RexId rexMakeNotNullPredicate(LogicalPlan &plan, RexId arg);

// Model-arena cloning helpers (return new ExprId in targetQuery, 0 if invalid/over limit).
compiler::ExprId rexCloneForQuery(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId,
    const std::vector<compiler::ExprId> *overrideOperands = nullptr);
compiler::ExprId rexCloneClearingDistinct(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId);
compiler::ExprId rexCloneAsIntLiteral(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceLiteral,
    std::string value, compiler::TypeId sqlType);
compiler::ExprId rexCloneRebinding(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId,
    const std::function<std::optional<compiler::ExprId>(RexId)> &remapLeaf,
    std::size_t maxNodes = 0, std::size_t depth = 0);

} // namespace quesail::sql::optimizer
