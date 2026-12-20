// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

struct LogicalPlan;

struct ExpressionRef {
  compiler::QueryId query = 0;
  compiler::ExprId expression = 0;
};

struct ColumnRef {
  compiler::QueryId query = 0;
  std::size_t table = 0;
  std::string name;
};

using RexId = std::uint32_t; // 0 is reserved (invalid).

enum class RexKind {
  Null,
  Boolean,
  Int64,
  Double,
  String,
  InputRef,
  Unary,
  Binary,
  Call,
  Cast,
  Case, // args = [cond0, val0, ..., (optional trailing elseVal)]
  InList, // args[0] = lhs, args[1..N] = candidate values
  IsNull,
  IsNotNull,
  Not,
  And,
  Or,
  Parameter,
  ModelRef
};

struct RexSimplifyContext {
  std::vector<bool> nonNullInputs;
  std::vector<compiler::TypeFamily> inputTypes;
  compiler::DialectProfile dialect{};
  bool unknownAsFalse = false;
  std::size_t maxDepth = 48;
  std::size_t maxNodes = 4096;
};

struct RexNode {
  RexKind kind = RexKind::Null;
  std::int64_t intValue = 0;
  double doubleValue = 0.0;
  bool boolValue = false;
  bool distinct = false;
  std::string text;
  std::size_t inputOrdinal = 0;
  std::optional<ColumnRef> column;
  ExpressionRef modelRef{};
  std::vector<RexId> args;
  compiler::TypeId sqlType = 0;
  compiler::SourceRange origin{};
  compiler::TypeFamily typeFamily = compiler::TypeFamily::Unknown;
  bool nullable = true;
  std::optional<std::uint8_t> signedIntBits;
  bool isUnsignedInt = false;
  bool isAggregateCall = false;
  bool isWindowCall = false;
  bool hasSubquery = false;
  bool isVolatile = false;
  std::optional<std::size_t> outputColumn;
};

// Hash-consed expression arena owned by LogicalPlan so logical rewrites and
// constant folding can build/simplify expressions without mutating ModelProgram.
struct RexArena {
  std::vector<RexNode> nodes; // Index 0 reserved.
  std::unordered_map<std::uint64_t, std::vector<RexId>> internBuckets_;
  std::uint64_t dedupHits_ = 0;

  RexArena();
  RexId add(RexNode node);
  RexId intern(RexNode node);
  std::uint64_t dedupHits() const { return dedupHits_; }
  const RexNode &get(RexId id) const;
  std::size_t size() const;
  bool empty() const { return size() == 0; }
  std::size_t accountedBytes() const;

  RexId lowerModelExpression(const LogicalPlan &plan, ExpressionRef ref,
                             const std::vector<ColumnRef> &inputOutputs,
                             std::size_t depth = 0);
  RexId simplify(RexId id);
  RexId simplify(RexId id, const RexSimplifyContext &ctx, std::size_t depth = 0);
  RexId substituteInputs(RexId id, const std::vector<RexId> &replacements,
                         bool skipNullTests = false, std::size_t depth = 0);
  void collectConjuncts(RexId id, std::vector<RexId> &out, std::size_t depth = 0) const;
  bool containsModelRef(RexId id, std::size_t depth = 0) const;
  std::size_t nodeCount(RexId id, std::size_t depth = 0) const;
  bool structurallyEqual(RexId a, RexId b, std::size_t depth = 0) const;
  bool sameShapeIgnoringMeta(RexId a, RexId b, std::size_t depth = 0) const;

  std::string renderSql(
      RexId id, const OptimizerDialectPolicy &policy,
      const std::function<std::string(std::size_t)> &resolveInput,
      const std::function<std::string(ExpressionRef)> &renderModelFallback) const;
};

} // namespace quesail::sql::optimizer
