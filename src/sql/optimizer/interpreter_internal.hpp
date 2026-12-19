#pragma once

#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace quesail::sql::optimizer::interpreter_detail {

using namespace compiler;

enum class Op {
  Literal, Load, Duplicate, Pop, Jump, JumpUnlessTrue, Positive, Negative, ExactNumeric,
  TypedNumeric, NumericToInteger, NumericNegative, Not, IsNull, IsNotNull,
  Add, Subtract, NumericAdd, NumericSubtract, NumericMultiply, NumericDivide, NumericModulo,
  Multiply, Divide, Modulo, And, Or,
  Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Distinct, NotDistinct, NullIf, Greatest, Least,
  SqliteTruthEqual, SqliteTruthDifferent, TruthTest, Between, In, Like,
  ScalarSubquery, ExistsSubquery, InSubquery, ArrayIndex, ArrayCompare
};

struct Instruction {
  Op op;
  SourceRange origin;
  LocalValue literal = std::monostate{};
  std::size_t argument = 0;
  const RelNode *capturedInput = nullptr;
};

using Scalar = std::vector<Instruction>;

struct RuntimeFailure {
  Diagnostic diagnostic;
};

inline bool isNull(const LocalValue &value) {
  return std::holds_alternative<std::monostate>(value);
}

constexpr std::size_t maxLocalParameters = 1024;

inline std::optional<std::size_t> parameterPosition(std::string_view spelling) {
  if (spelling.size() < 2 || spelling.size() > 5 || spelling.front() != '$' || spelling[1] == '0')
    return {};
  std::size_t position = 0;
  const auto end = spelling.data() + spelling.size();
  const auto parsed = std::from_chars(spelling.data() + 1, end, position);
  if (parsed.ec != std::errc{} || parsed.ptr != end || position > maxLocalParameters) return {};
  return position;
}

inline std::optional<std::int64_t> exactIntegerText(std::string_view value) {
  if (value.empty()) return {};
  std::int64_t number = 0;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return number;
}

inline bool plainBoolean(const SqlType &type) {
  return type.family == TypeFamily::Boolean && type.flavor.empty() &&
         !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty();
}

inline bool numericType(const SqlType &type) {
  return type.family == TypeFamily::Decimal && !type.arrayDimensions &&
         !type.sqliteAffinity && type.opaqueName.empty() && type.flavor.empty();
}

inline bool fitsSignedInteger(std::int64_t value, int bits) {
  if (bits == 64) return true;
  const auto bound = std::int64_t(1) << (bits - 1);
  return value >= -bound && value < bound;
}

inline std::optional<Op> comparisonOperation(std::string_view name) {
  if (name == "=") return Op::Equal;
  if (name == "<>" || name == "!=") return Op::NotEqual;
  if (name == "<") return Op::Less;
  if (name == "<=") return Op::LessEqual;
  if (name == ">") return Op::Greater;
  if (name == ">=") return Op::GreaterEqual;
  return {};
}

struct RexCompileContext {
  const LogicalPlan &plan;
  const InterpreterLimits &limits;
  bool sqlite = false;
  std::function<void(SourceRange)> step;
  std::function<void(SourceRange, std::size_t)> charge;
  std::function<void(Scalar &, Instruction)> emit;
  std::function<void(SourceRange, std::string)> fail;
  std::function<void(ExpressionRef, Scalar &, std::size_t)> compileFallbackModel;
};

bool compileRexNode(RexCompileContext &ctx, RexId id, const RelNode *input,
                    SourceRange fallbackOrigin, Scalar &out, std::size_t depth = 0);

bool compileRexKeyList(RexCompileContext &ctx, const std::vector<RexId> &rexKeys,
                       const RelNode *input, SourceRange fallbackOrigin,
                       std::vector<Scalar> &out);

} // namespace quesail::sql::optimizer::interpreter_detail
