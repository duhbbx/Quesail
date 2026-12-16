#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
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
  IsNull,
  IsNotNull,
  Not,
  And,
  Or,
  ModelRef
};

struct RexNode {
  RexKind kind = RexKind::Null;
  std::int64_t intValue = 0;
  double doubleValue = 0.0;
  bool boolValue = false;
  std::string text;
  std::size_t inputOrdinal = 0;
  std::optional<ColumnRef> column;
  ExpressionRef modelRef{};
  std::vector<RexId> args;
  compiler::TypeId sqlType = 0;
  compiler::SourceRange origin{};
};

// Mutable expression arena owned by LogicalPlan so logical rewrites and
// constant folding can build/simplify expressions without mutating ModelProgram.
struct RexArena {
  std::vector<RexNode> nodes; // Index 0 reserved.

  RexArena();
  RexId add(RexNode node);
  const RexNode &get(RexId id) const;
  std::size_t size() const;
  bool empty() const { return size() == 0; }
  std::size_t accountedBytes() const;

  RexId lowerModelExpression(const LogicalPlan &plan, ExpressionRef ref,
                             const std::vector<ColumnRef> &inputOutputs);
  RexId simplify(RexId id);
  bool structurallyEqual(RexId a, RexId b) const;

  std::string renderSql(
      RexId id, const OptimizerDialectPolicy &policy,
      const std::function<std::string(std::size_t)> &resolveInput,
      const std::function<std::string(ExpressionRef)> &renderModelFallback) const;
};

} // namespace quesail::sql::optimizer
