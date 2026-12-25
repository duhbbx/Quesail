// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "interpreter_internal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <type_traits>

namespace quesail::sql::optimizer {
namespace interpreter_eval_detail {
using namespace compiler;
using namespace interpreter_detail;
using Rows = std::vector<LocalRow>;

enum class Truth { Null, False, True };
enum class AggregateKind { Count, Sum, SumNumeric, Average, Min, Max, Mode, PercentileDisc };
struct AggregateTerm {
  AggregateKind kind;
  SourceRange origin;
  Scalar argument, filter;
  bool distinct;
  bool descending = false;
  std::optional<double> fraction;
};
struct OrderedCounts {
  std::map<std::int64_t, std::size_t> frequencies;
  std::size_t rows = 0, modeFrequency = 0;
};
struct Accumulator {
  LocalValue value;
  std::set<LocalValue> seen;
  std::uint32_t averageCount = 0;
  std::unique_ptr<OrderedCounts> ordered;
};
enum class Ranking { RowNumber, Rank, DenseRank };
enum class FrameUnit { Rows, Peers, NumericRange };
struct FrameBound {
  WindowBound kind;
  std::uint64_t offset = 0;
};
struct WindowFrame {
  FrameUnit unit = FrameUnit::Peers;
  FrameBound start{WindowBound::UnboundedPreceding};
  FrameBound end{WindowBound::CurrentRow};
  WindowExclusion exclusion = WindowExclusion::None;
};
struct TileBuckets {
  std::size_t count = 0;
  Scalar countExpression;
};
struct FrameValue {
  Scalar value, positionExpression;
  std::size_t position = 1;
  bool fromEnd = false;
};
struct OffsetValue {
  Scalar value, fallback, offsetExpression;
  std::size_t offset = 1;
  bool following = false;
};
struct WindowTerm {
  std::variant<Ranking, TileBuckets, FrameValue, OffsetValue, AggregateTerm> function;
  SourceRange origin;
  std::vector<Scalar> partition, order;
  std::vector<bool> descending;
  std::vector<std::string> nullOrdering;
  WindowFrame frame;
  bool sumZero = false;
  bool ignoreNulls = false;
};
struct WindowOrder {
  Rows partitions, keys;
  std::vector<std::size_t> order;
};
struct EvalHost {
  bool sqlite = false;
  bool binaryTextComparison = false;
  std::size_t maxDepth = 0;
  std::size_t &evaluationDepth;
  std::deque<LocalRow> &evaluationStacks;
  const std::vector<IntegerArrayLiteral> &arrayLiterals;
  std::function<void(SourceRange, std::size_t)> step;
  std::function<void(SourceRange, std::size_t)> charge;
  std::function<LocalValue(const Instruction &, const LocalValue &, const LocalRow &)> subqueryValue;
};

std::optional<Op> scalarOperation(const ModelExpression &e);
LocalValue eval(EvalHost &host, const Scalar &scalar, const LocalRow &row);
void accumulate(EvalHost &host, const AggregateTerm &term, Accumulator &result, const LocalRow &row);
LocalValue finishAggregate(EvalHost &host, const AggregateTerm &term, const Accumulator &state);
void windowRows(EvalHost &host, const WindowTerm &term, const WindowOrder &layout, Rows &rows, std::size_t slot);
} // namespace interpreter_eval_detail

namespace interpreter_eval_detail {
namespace {
[[noreturn]] void fail(SourceRange at, std::string message,
                       DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) {
  throw RuntimeFailure{{code, at, std::move(message)}};
}
void requireNonText(const LocalValue &value, SourceRange at) {
  if (std::holds_alternative<LocalText>(value))
    fail(at, "local text comparison requires a verified collation");
}
LocalValue boolean(EvalHost &host, bool value) {
  if (host.sqlite) return std::int64_t(value);
  return value;
}
Truth truth(EvalHost &host, const LocalValue &value, SourceRange at) {
  if (isNull(value)) return Truth::Null;
  if (auto b = std::get_if<bool>(&value)) return *b ? Truth::True : Truth::False;
  if (host.sqlite) {
    if (auto integer = std::get_if<std::int64_t>(&value)) return *integer ? Truth::True : Truth::False;
  }
  fail(at, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
}
LocalValue truthValue(EvalHost &host, Truth value) {
  return value == Truth::Null ? LocalValue{std::monostate{}} : boolean(host, value == Truth::True);
}
LocalNumeric numericValue(const LocalValue &value, SourceRange origin) {
  if (const auto *numeric = std::get_if<LocalNumeric>(&value)) return *numeric;
  if (const auto *integer = std::get_if<std::int64_t>(&value)) return LocalNumeric(*integer);
  fail(origin, "local numeric operation requires an exact integer value");
}
bool int32(std::int64_t value) {
  return value >= std::numeric_limits<std::int32_t>::min() &&
         value <= std::numeric_limits<std::int32_t>::max();
}

LocalValue evalInteger(EvalHost &host, const Instruction &instruction, const LocalValue &a,
                       const LocalValue &b);
  LocalValue unary(EvalHost &host, const Instruction &instruction, const LocalValue &a) {
    const auto at = instruction.origin;
    switch (instruction.op) {
    case Op::IsNull: return boolean(host, isNull(a));
    case Op::IsNotNull: return boolean(host, !isNull(a));
    case Op::ExactNumeric:
      if (isNull(a) || std::holds_alternative<LocalNumeric>(a)) return a;
      host.charge(at,LocalNumeric::storageBytes); return numericValue(a,at);
    case Op::TypedNumeric: {
      if (isNull(a)) return a;
      host.charge(at,LocalNumeric::storageBytes);
      const auto scale=static_cast<int>(std::get<std::int64_t>(instruction.literal));
      auto result=numericValue(a,at).withTypeModifier(static_cast<int>(instruction.argument),scale);
      if (!result) fail(at,"local numeric value exceeds the cast precision",DiagnosticCode::InvalidQueryShape);
      return std::move(*result);
    }
    case Op::NumericToInteger: {
      if (isNull(a)) return a;
      host.charge(at,LocalNumeric::storageBytes+LocalNumeric::maxFormattedBytes);
      const auto rounded=numericValue(a,at).withTypeModifier(27,0);
      const auto value=rounded?exactIntegerText(rounded->decimal()):std::nullopt;
      if (!value || !fitsSignedInteger(*value,static_cast<int>(instruction.argument)))
        fail(at,"local numeric value exceeds the integer cast range",DiagnosticCode::InvalidQueryShape);
      return *value;
    }
    case Op::NumericNegative: {
      if (isNull(a)) return a;
      host.charge(at,LocalNumeric::storageBytes); LocalNumeric value; value.subtract(numericValue(a,at)); return value;
    }
    case Op::TruthTest: return boolean(host, (truth(host, a, at) == truth(host, instruction.literal, at)) != bool(instruction.argument));
    case Op::Not: { const auto t = truth(host, a, at); return t == Truth::Null ? a : boolean(host, t == Truth::False); }
    default: break;
    }
    return isNull(a) ? a : evalInteger(host, instruction, LocalValue{std::int64_t(0)}, a);
  }
  bool arithmetic(Op op) {
    return op == Op::Positive || op == Op::Negative || op == Op::Add ||
           op == Op::Subtract || op == Op::Multiply || op == Op::Divide || op == Op::Modulo;
  }
  LocalValue evalInteger(EvalHost &host, const Instruction &instruction, const LocalValue &a,
                         const LocalValue &b) {
    const auto at = instruction.origin;
    const auto x = std::get_if<std::int64_t>(&a), y = std::get_if<std::int64_t>(&b);
    if (!x || !y || !instruction.argument)
      fail(at, "local arithmetic requires a resolved signed integer result type");
    const auto maximum = instruction.argument == 64 ? std::numeric_limits<std::int64_t>::max()
        : (std::int64_t(1) << (instruction.argument - 1)) - 1;
    const auto minimum = -maximum - 1;
    const auto overflow = [&]() -> LocalValue {
      fail(at, host.sqlite ? "SQLite arithmetic would promote to an unsupported REAL result"
                     : "local arithmetic exceeds the PostgreSQL integer result range",
           DiagnosticCode::InvalidQueryShape);
    };
    if (*x < minimum || *x > maximum || *y < minimum || *y > maximum) return overflow();
    switch (instruction.op) {
    case Op::Positive: return *y;
    case Op::Add:
      if ((*y > 0 && *x > maximum - *y) || (*y < 0 && *x < minimum - *y)) return overflow();
      return *x + *y;
    case Op::Negative:
    case Op::Subtract:
      if ((*y < 0 && *x > maximum + *y) || (*y > 0 && *x < minimum + *y)) return overflow();
      return *x - *y;
    case Op::Multiply: {
      const auto magnitude = [](std::int64_t value) {
        return value < 0 ? std::uint64_t(0) - std::uint64_t(value) : std::uint64_t(value);
      };
      const auto bound = std::uint64_t(maximum) + ((*x < 0) != (*y < 0));
      if (*y && magnitude(*x) > bound / magnitude(*y)) return overflow();
      return *x * *y;
    }
    case Op::Divide:
    case Op::Modulo:
      if (!*y) {
        if (host.sqlite) return std::monostate{};
        fail(at, "local integer division by zero", DiagnosticCode::InvalidQueryShape);
      }
      if (*x == minimum && *y == -1)
        return instruction.op == Op::Modulo ? LocalValue{std::int64_t(0)} : overflow();
      return instruction.op == Op::Divide ? *x / *y : *x % *y;
    default:
      fail(at, "invalid local integer operator", DiagnosticCode::InvalidQueryShape);
    }
  }
  LocalValue binary(EvalHost &host, const Instruction &instruction, const LocalValue &a, const LocalValue &b) {
    const auto op = instruction.op;
    const auto at = instruction.origin;
    if (op == Op::Greatest || op == Op::Least) {
      if (isNull(a)) return b;
      if (isNull(b)) return a;
      const auto comparison = op == Op::Greatest ? Op::Greater : Op::Less;
      return truth(host, binary(host, {comparison, at}, b, a), at) == Truth::True ? b : a;
    }
    if (op == Op::NullIf)
      return truth(host, binary(host, {Op::Equal, at}, a, b), at) == Truth::True ? LocalValue{} : a;
    if (op == Op::And || op == Op::Or) {
      const auto l = truth(host, a, at), r = truth(host, b, at);
      const auto decisive = op == Op::And ? Truth::False : Truth::True;
      if (l == decisive || r == decisive) return truthValue(host, decisive);
      if (l == Truth::Null || r == Truth::Null) return std::monostate{};
      return truthValue(host, l);
    }
    if (op == Op::SqliteTruthEqual || op == Op::SqliteTruthDifferent) {
      const auto equal = truth(host, a, at) == truth(host, b, at);
      return boolean(host, op == Op::SqliteTruthEqual ? equal : !equal);
    }
    if (isNull(a) || isNull(b)) {
      if (op == Op::Distinct) return boolean(host, isNull(a) != isNull(b));
      if (op == Op::NotDistinct) return boolean(host, isNull(a) == isNull(b));
      return std::monostate{};
    }
    if (op==Op::NumericAdd || op==Op::NumericSubtract) {
      host.charge(at,LocalNumeric::storageBytes);
      auto result=numericValue(a,at);
      const auto rhs=numericValue(b,at);
      const bool fits=op==Op::NumericAdd?result.add(rhs):result.subtract(rhs);
      if (!fits) fail(at,"local numeric result exceeds 27 digits",DiagnosticCode::ResourceLimit);
      return result;
    }
    if (op==Op::NumericMultiply) {
      host.charge(at,LocalNumeric::storageBytes);
      auto result=numericValue(a,at).multipliedBy(numericValue(b,at));
      if (!result) fail(at,"local numeric product exceeds its decimal range",DiagnosticCode::ResourceLimit);
      return std::move(*result);
    }
    if (op==Op::NumericDivide || op==Op::NumericModulo) {
      host.step(at,64); host.charge(at,LocalNumeric::storageBytes);
      const auto left=numericValue(a,at), right=numericValue(b,at);
      if (right==LocalNumeric{}) fail(at,"local numeric division by zero",DiagnosticCode::InvalidQueryShape);
      auto result=op==Op::NumericDivide?left.dividedBy(right):left.remainder(right);
      if (!result) fail(at,"local numeric quotient exceeds its decimal range",DiagnosticCode::ResourceLimit);
      return std::move(*result);
    }
    if (arithmetic(op)) return evalInteger(host, instruction, a, b);
    if (!host.binaryTextComparison) { requireNonText(a, at); requireNonText(b, at); }
    const auto comparison=[&]() {
      if (a.index()==b.index()) return a==b?0:a<b?-1:1;
      const auto *left=std::get_if<LocalNumeric>(&a), *right=std::get_if<LocalNumeric>(&b);
      const auto *li=std::get_if<std::int64_t>(&a), *ri=std::get_if<std::int64_t>(&b);
      if (left && ri) return left->compare(*ri); if (right && li) return -right->compare(*li);
      fail(at,"local comparison requires compatible value types",DiagnosticCode::InvalidQueryShape);
    }();
    switch (op) {
    case Op::Equal: case Op::NotDistinct: return boolean(host, comparison==0);
    case Op::Distinct: case Op::NotEqual: return boolean(host, comparison!=0);
    case Op::Less: return boolean(host, comparison<0); case Op::LessEqual: return boolean(host, comparison<=0);
    case Op::Greater: return boolean(host, comparison>0); case Op::GreaterEqual: return boolean(host, comparison>=0);
    default: fail(at, "invalid local scalar operator", DiagnosticCode::InvalidQueryShape);
    }
  }

} // namespace

std::optional<Op> scalarOperation(const ModelExpression &e) {
    if (e.operands.size() == 1) {
      if (e.kind == ModelExprKind::IsNull) return e.value == "IS NULL" ? std::optional{Op::IsNull} : e.value == "IS NOT NULL" ? std::optional{Op::IsNotNull} : std::nullopt;
      if (e.kind == ModelExprKind::Unary) return e.value == "NOT" ? std::optional{Op::Not} : e.value == "+" ? std::optional{Op::Positive} : e.value == "-" ? std::optional{Op::Negative} : std::nullopt;
      return {};
    }
    if (e.operands.size() != 2 || e.kind != ModelExprKind::Binary) return {};
    const auto &name = e.value;
    if (name == "+") return Op::Add; if (name == "-") return Op::Subtract;
    if (name == "*") return Op::Multiply; if (name == "/") return Op::Divide;
    if (name == "%") return Op::Modulo; if (name == "AND") return Op::And; if (name == "OR") return Op::Or;
    if (name == "IS DISTINCT FROM") return Op::Distinct;
    if (name == "IS NOT DISTINCT FROM") return Op::NotDistinct;
    return comparisonOperation(name);
  }

  LocalValue cachedLike(EvalHost &host, const Instruction &instruction, const LocalValue &value,
                        const LocalValue &pattern, const LocalValue *escape) {
    if (isNull(value) || isNull(pattern) || (escape && isNull(*escape))) return LocalValue{};
    const auto origin = instruction.origin;
    const auto text = [&](const LocalValue &operand) {
      const auto *field = std::get_if<LocalText>(&operand);
      if (!field) fail(origin, "cached LIKE requires text operands");
      return std::string_view(field->utf8());
    };
    const auto character = [](std::string_view input, std::size_t offset) {
      std::size_t end = offset + 1;
      while (end < input.size() && (static_cast<unsigned char>(input[end]) & 0xc0u) == 0x80u) ++end;
      return input.substr(offset, end - offset);
    };
    const auto haystack = text(value), wildcard = text(pattern);
    const auto escapeChar = escape ? text(*escape) : std::string_view{};
    if (escape && (escapeChar.empty() || character(escapeChar, 0).size() != escapeChar.size()))
      fail(origin, "cached LIKE needs one escape character");
    const auto readPattern = [&](std::size_t& offset) {
      auto symbol = character(wildcard, offset);
      offset += symbol.size();
      if (symbol != escapeChar) return std::pair{symbol, false};
      if (offset == wildcard.size()) fail(origin, "cached LIKE has a missing escaped character");
      symbol = character(wildcard, offset);
      offset += symbol.size();
      if (symbol != "_" && symbol != "%" && symbol != escapeChar)
        fail(origin, "cached LIKE escape can only quote a wildcard or itself");
      return std::pair{symbol, true};
    };
    for (std::size_t offset = 0; offset < wildcard.size();) {
      host.step(origin, 1);
      readPattern(offset);
    }
    std::size_t needle = 0, data = 0, afterPercent = 0, percentData = 0;
    while (data < haystack.size()) {
      host.step(origin, 1);
      const auto current = character(haystack, data);
      if (needle < wildcard.size()) {
        const auto [symbol, escaped] = readPattern(needle);
        if (!escaped && symbol == "%") {
          afterPercent = needle;
          percentData = data;
          continue;
        }
        if (symbol == current || (!escaped && symbol == "_")) {
          data += current.size();
          continue;
        }
      }
      if (!afterPercent) return boolean(host, false);
      percentData += character(haystack, percentData).size();
      data = percentData;
      needle = afterPercent;
    }
    while (needle < wildcard.size()) {
      host.step(origin, 1);
      const auto [symbol, escaped] = readPattern(needle);
      if (escaped || symbol != "%") return boolean(host, false);
    }
    return boolean(host, true);
  }
  LocalValue eval(EvalHost &host, const Scalar &scalar, const LocalRow &row) {
    const auto level = host.evaluationDepth++;
    struct Leave { std::size_t &depth; ~Leave() { --depth; } } leave{host.evaluationDepth};
    if (level >= host.maxDepth)
      fail(scalar.front().origin, "local scalar subquery nesting limit exceeded", DiagnosticCode::ResourceLimit);
    if (host.evaluationStacks.size() == level) {
      host.charge(scalar.front().origin, sizeof(LocalRow));
      host.evaluationStacks.emplace_back();
    }
    auto &stack = host.evaluationStacks.at(level);
    stack.clear();
    if (stack.capacity() < scalar.size()) {
      host.charge(scalar.front().origin, scalar.size() * sizeof(LocalValue));
      stack.reserve(scalar.size());
    }
    for (std::size_t index = 0; index < scalar.size();) {
      const auto &op = scalar[index++];
      host.step(op.origin, 1);
      switch (op.op) {
      case Op::Literal: stack.push_back(op.literal); break;
      case Op::Load: stack.push_back(row.at(op.argument)); break;
      case Op::ScalarSubquery: case Op::ExistsSubquery:
        stack.push_back(host.subqueryValue(op,LocalValue{},row));
        break;
      case Op::InSubquery:
        stack.back() = host.subqueryValue(op,stack.back(),row);
        break;
      case Op::ArrayIndex: {
        const auto &array=host.arrayLiterals.at(op.argument);
        const auto count=static_cast<std::size_t>(std::get<std::int64_t>(op.literal));
        const auto begin=stack.size()-count;
        std::optional<std::size_t> position;
        if (count==array.dimensions.size()) {
          position=0;
          for (std::size_t axis=0;axis<count;++axis) {
            const auto &dimension=array.dimensions[axis];
            const auto *index=std::get_if<std::int64_t>(&stack[begin+axis]);
            if (!index || *index<dimension.lower ||
                static_cast<std::uint64_t>(*index-dimension.lower)>=dimension.size) {
              position.reset();
              break;
            }
            *position=*position*dimension.size+static_cast<std::size_t>(*index-dimension.lower);
          }
        }
        const auto value=position?array.elements.at(*position):std::nullopt;
        stack.resize(begin);
        stack.push_back(value?LocalValue{*value}:LocalValue{});
        break;
      }
      case Op::ArrayCompare: {
        const auto &array=host.arrayLiterals.at(op.argument);
        if (array.nullValue) {
          stack.back()=std::monostate{};
          break;
        }
        const auto packed=std::get<std::int64_t>(op.literal);
        const auto operation=static_cast<Op>(packed/2);
        const auto identity=packed%2?Truth::True:Truth::False;
        const auto decisive=packed%2?Truth::False:Truth::True;
        auto result=identity;
        for (const auto &item:array.elements) {
          host.step(op.origin, 1);
          const auto element=item?LocalValue{*item}:LocalValue{};
          const auto compared=truth(host, binary(host, {operation,op.origin},stack.back(),element),op.origin);
          if (compared==decisive) {
            result=decisive;
            break;
          }
          if (compared==Truth::Null) result=Truth::Null;
        }
        stack.back()=truthValue(host, result);
        break;
      }
      case Op::Duplicate: stack.push_back(stack.back()); break;
      case Op::Pop: stack.pop_back(); break;
      case Op::Jump: index = op.argument; break;
      case Op::JumpUnlessTrue:
        if (truth(host, stack.back(), op.origin) != Truth::True) index = op.argument;
        stack.pop_back();
        break;
      case Op::Positive: case Op::Negative: case Op::ExactNumeric: case Op::TypedNumeric:
      case Op::NumericToInteger: case Op::NumericNegative: case Op::Not:
      case Op::IsNull: case Op::IsNotNull: case Op::TruthTest:
        stack.back() = unary(host, op, stack.back());
        break;
      case Op::Like: {
        const auto base = stack.size() - op.argument;
        auto result = cachedLike(host, op, stack[base], stack[base + 1], op.argument == 3 ? &stack[base + 2] : nullptr);
        stack.resize(base);
        stack.push_back(std::move(result));
        break;
      }
      case Op::Between: {
        const auto high = stack.back();
        stack.pop_back();
        const auto low = stack.back();
        stack.pop_back();
        const auto value = stack.back();
        auto within = [&](const LocalValue &from, const LocalValue &to) {
          return binary(host, {Op::And, op.origin},
                        binary(host, {Op::GreaterEqual, op.origin}, value, from),
                        binary(host, {Op::LessEqual, op.origin}, value, to));
        };
        auto result = within(low, high);
        if (op.argument) result = binary(host, {Op::Or, op.origin}, result, within(high, low));
        stack.back() = result;
        break;
      }
      case Op::In: {
        const auto slot = stack.size() - op.argument - 1;
        auto result = Truth::False;
        const auto comparisonDomain=[](const LocalValue &value) {
          return std::holds_alternative<LocalNumeric>(value)?LocalValue{std::int64_t{0}}.index():value.index();
        };
        auto comparisonType = comparisonDomain(stack[slot]);
        for (auto i = slot + 1; i < stack.size(); ++i) {
          host.step(op.origin, 1);
          if (!isNull(stack[i])) {
            if (comparisonType && comparisonType != comparisonDomain(stack[i]))
              fail(op.origin, "local IN list needs compatible scalar types", DiagnosticCode::InvalidQueryShape);
            comparisonType = comparisonDomain(stack[i]);
          }
          const auto match = truth(host, binary(host, {Op::Equal, op.origin}, stack[slot], stack[i]), op.origin);
          if (match == Truth::True || result == Truth::False) result = match;
        }
        stack.resize(slot + 1);
        stack.back() = truthValue(host, result);
        break;
      }
      default: {
        auto right = stack.back();
        stack.pop_back();
        stack.back() = binary(host, op, stack.back(), right);
        break;
      }
      }
    }
    return stack.back();
  }

  void accumulate(EvalHost &host, const AggregateTerm &term, Accumulator &result, const LocalRow &row) {
    host.step(term.origin, 1);
    if (!term.filter.empty() && truth(host, eval(host, term.filter, row), term.filter.back().origin) != Truth::True) return;
    auto value = term.argument.empty() ? LocalValue{std::int64_t{1}} : eval(host, term.argument, row);
    if (isNull(value)) return;
    if (term.distinct) {
      requireNonText(value, term.origin);
      if (result.seen.count(value)) return;
      host.charge(term.origin, sizeof(LocalValue) + 3 * sizeof(void *));
      result.seen.insert(value);
    }
    if (term.kind == AggregateKind::Count) {
      result.value = isNull(result.value) ? std::int64_t{1} : std::get<std::int64_t>(result.value) + 1;
      return;
    }
    if (term.kind==AggregateKind::SumNumeric || term.kind==AggregateKind::Average) {
      if (isNull(result.value)) {
        host.charge(term.origin,LocalNumeric::storageBytes);
        result.value=LocalNumeric{};
      }
      auto &sum=std::get<LocalNumeric>(result.value);
      const auto *integer=std::get_if<std::int64_t>(&value);
      if (!(integer?sum.add(*integer):sum.add(numericValue(value,term.origin))))
        fail(term.origin,"local aggregate exceeded its decimal accumulator capacity",DiagnosticCode::ResourceLimit);
      if (term.kind==AggregateKind::Average) ++result.averageCount;
      return;
    }
    if (const auto *numeric=std::get_if<LocalNumeric>(&value);
        numeric && (term.kind==AggregateKind::Min || term.kind==AggregateKind::Max)) {
      if (isNull(result.value) ||
          (term.kind==AggregateKind::Min?*numeric<numericValue(result.value,term.origin)
                                       :*numeric>numericValue(result.value,term.origin)))
        result.value=*numeric;
      return;
    }
    const auto number = std::get_if<std::int64_t>(&value);
    if (!number || (!host.sqlite && term.kind == AggregateKind::Sum && !int32(*number)))
      fail(term.origin, "local numeric aggregate requires an exact supported integer input");
    if (term.kind==AggregateKind::Mode || term.kind==AggregateKind::PercentileDisc) {
      if (!result.ordered) {
        host.charge(term.origin,sizeof(OrderedCounts));
        result.ordered=std::make_unique<OrderedCounts>();
      }
      auto &counts=*result.ordered;
      auto [entry,inserted]=counts.frequencies.try_emplace(*number,0);
      if (inserted) host.charge(term.origin,sizeof(*entry)+4*sizeof(void *));
      const auto frequency=++entry->second;
      ++counts.rows;
      if (term.kind==AggregateKind::Mode &&
          (frequency > counts.modeFrequency ||
          (frequency == counts.modeFrequency && (term.descending ? *number > std::get<std::int64_t>(result.value)
                                                                : *number < std::get<std::int64_t>(result.value))))) {
        counts.modeFrequency=frequency;
        result.value=*number;
      }
      return;
    }
    if (isNull(result.value)) {
      result.value = *number;
      return;
    }
    auto &current = std::get<std::int64_t>(result.value);
    if (term.kind == AggregateKind::Min) current = std::min(current, *number);
    else if (term.kind == AggregateKind::Max) current = std::max(current, *number);
    else {
      if ((*number > 0 && current > std::numeric_limits<std::int64_t>::max() - *number) ||
          (*number < 0 && current < std::numeric_limits<std::int64_t>::min() - *number))
        fail(term.origin, "local SUM exceeds the exact integer range", DiagnosticCode::InvalidQueryShape);
      current += *number;
    }
  }
  LocalValue finishAggregate(EvalHost &host, const AggregateTerm &term, const Accumulator &state) {
    if (term.kind==AggregateKind::Count && isNull(state.value)) return std::int64_t{0};
    if (term.kind==AggregateKind::PercentileDisc) {
      if (!term.fraction) return {};
      const auto fraction=*term.fraction;
      if (!std::isfinite(fraction) || fraction<0 || fraction>1)
        fail(term.origin,"percentile fraction must be between 0 and 1",DiagnosticCode::InvalidQueryShape);
      if (!state.ordered || !state.ordered->rows) return {};
      const auto &frequencies=state.ordered->frequencies;
      auto rank=std::max(std::size_t{1},static_cast<std::size_t>(std::ceil(fraction*state.ordered->rows)));
      const auto visit=[&](auto begin,auto end) -> LocalValue {
        for (auto it=begin;it!=end;++it) {
          host.step(term.origin, 1);
          if (rank<=it->second) return it->first;
          rank-=it->second;
        }
        fail(term.origin,"percentile count does not match its retained values",DiagnosticCode::InvalidQueryShape);
      };
      return term.descending?visit(frequencies.rbegin(),frequencies.rend()):visit(frequencies.begin(),frequencies.end());
    }
    if (term.kind!=AggregateKind::Average || !state.averageCount) return state.value;
    host.charge(term.origin,LocalNumeric::storageBytes);
    const auto average=std::get<LocalNumeric>(state.value).dividedByCount(state.averageCount);
    if (!average)
      fail(term.origin,"local AVG result exceeds its decimal scale budget",DiagnosticCode::ResourceLimit);
    return *average;
  }

namespace {
std::optional<std::int64_t> windowIntegerValue(EvalHost &host, const Scalar &expression,
                                               const LocalRow &row, std::string_view operation) {
  const auto value = eval(host, expression, row);
  if (isNull(value)) return {};
  const auto number = std::get_if<std::int64_t>(&value);
  if (!number || !int32(*number))
    fail(expression.back().origin, "local " + std::string(operation) + " exceeded the signed integer range",
         DiagnosticCode::InvalidQueryShape);
  return *number;
}

  void rankPartition(EvalHost &host, const WindowTerm &term, Ranking ranking, std::size_t first, std::size_t last,
                     const std::vector<std::size_t> &order, const Rows &keys, Rows &rows, std::size_t slot) {
    std::int64_t rank = 1, dense = 1;
    for (auto i = first; i < last; ++i) {
      host.step(term.origin, term.order.size() + 1);
      const auto position = static_cast<std::int64_t>(i - first + 1);
      if (i > first && keys[order[i]] != keys[order[i - 1]]) {
        rank = position;
        ++dense;
      }
      rows[order[i]][slot] = ranking == Ranking::RowNumber ? position : ranking == Ranking::Rank ? rank : dense;
    }
  }
  void tilePartition(EvalHost &host, const WindowTerm &term, const TileBuckets &buckets, std::size_t first, std::size_t last,
                     const std::vector<std::size_t> &order, Rows &rows, std::size_t slot) {
    const auto size = last - first;
    auto count=buckets.count;
    auto start=first;
    // PostgreSQL initializes NTILE with the first non-NULL argument, using
    // the full partition size. Before initialization the outputs remain NULL.
    if (!buckets.countExpression.empty())
      for (;start<last;++start) {
        host.step(term.origin, 1);
        const auto value=windowIntegerValue(host, buckets.countExpression,rows[order[start]],"NTILE count");
        if (!value) continue;
        if (*value<=0)
          fail(buckets.countExpression.back().origin,"NTILE count must be greater than zero",
               DiagnosticCode::InvalidQueryShape);
        count=static_cast<std::size_t>(*value);
        break;
      }
    if (start==last) return;
    const auto small = size / count;
    const auto largeBuckets = size % count;
    const auto largeSpan = (small + 1) * largeBuckets;
    for (std::size_t i = 0; i < last-start; ++i) {
      host.step(term.origin, 1);
      const auto bucket = i < largeSpan ? i / (small + 1)
                                       : largeBuckets + (i - largeSpan) / small;
      rows[order[start + i]][slot] = static_cast<std::int64_t>(bucket + 1);
    }
  }
  struct NonNullWindowPositions {
    std::vector<std::size_t> before, positions;
  };
  NonNullWindowPositions nonNullWindowPositions(EvalHost &host, const WindowTerm &term, const Scalar &value,
        std::size_t first, std::size_t last, const std::vector<std::size_t> &order, const Rows &rows) {
    const auto count = last - first;
    host.charge(term.origin, (count + 1) * sizeof(std::size_t));
    host.charge(term.origin, count * sizeof(std::size_t));
    NonNullWindowPositions index;
    index.before.resize(count + 1);
    index.positions.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      host.step(term.origin, 1);
      if (!isNull(eval(host, value, rows[order[first + i]]))) index.positions.push_back(i);
      index.before[i + 1] = index.positions.size();
    }
    return index;
  }
  void offsetPartition(EvalHost &host, const WindowTerm &term, const OffsetValue &value, std::size_t first,
                       std::size_t last, const std::vector<std::size_t> &order, Rows &rows,
                       std::size_t slot) {
    const auto nonNull = term.ignoreNulls ? nonNullWindowPositions(host, term, value.value, first, last, order, rows)
                                          : NonNullWindowPositions{};
    for (auto i = first; i < last; ++i) {
      host.step(term.origin, 1);
      auto &row = rows[order[i]];
      auto distance=value.offset;
      auto following=value.following;
      if (!value.offsetExpression.empty()) {
        const auto integer=windowIntegerValue(host, value.offsetExpression,row,"LAG/LEAD offset");
        if (!integer) continue;
        following=following!=(*integer<0);
        distance=std::size_t(*integer<0?-*integer:*integer);
      }
      std::optional<std::size_t> neighbor;
      if (term.ignoreNulls && distance) {
        const auto pivot = nonNull.before[i - first + std::size_t(following)];
        if (following ? distance <= nonNull.positions.size() - pivot : distance <= pivot)
          neighbor = first + nonNull.positions[following ? pivot + distance - 1 : pivot - distance];
      } else if (following ? distance < last - i : distance <= i - first) {
        neighbor = following ? i + distance : i - distance;
      }
      if (neighbor) {
        row[slot] = eval(host, value.value, rows[order[*neighbor]]);
      } else if (!value.fallback.empty()) {
        row[slot] = eval(host, value.fallback, row);
      }
    }
  }
  std::size_t frameEdge(FrameBound bound, std::size_t position, std::size_t count, bool end) {
    switch (bound.kind) {
    case WindowBound::UnboundedPreceding: return 0;
    case WindowBound::UnboundedFollowing: return count;
    case WindowBound::Preceding: return bound.offset <= position ? position - bound.offset + end : 0;
    case WindowBound::Following: return bound.offset < count - position ? position + bound.offset + end : count;
    default: return position + end;
    }
  }
  struct RangePartition {
    // Numeric keys are contiguous. Normalizing descending order makes every
    // numeric boundary monotone, so each cursor traverses the slice once.
    std::vector<std::int64_t> keys;
    std::size_t first = 0, lower = 0, upper = 0;
  };
  RangePartition rangePartition(EvalHost &host, const WindowTerm &term, std::size_t first, std::size_t last,
                                const std::vector<std::size_t> &order, const Rows &keys) {
    RangePartition range;
    host.charge(term.origin, (last - first) * sizeof(std::int64_t));
    range.keys.reserve(last - first);
    for (auto i = first; i < last; ++i) {
      host.step(term.origin, 1);
      const auto &key = keys[order[i]].front();
      if (isNull(key)) {
        if (range.keys.empty()) ++range.first;
        continue;
      }
      const auto integer = std::get_if<std::int64_t>(&key);
      if (!integer || !int32(*integer))
        fail(term.origin, "local offset RANGE requires a 32-bit integer ORDER BY value");
      range.keys.push_back(term.descending.front() ? -*integer : *integer);
    }
    return range;
  }
  std::size_t rangeEdge(EvalHost &host, RangePartition &range, FrameBound bound, std::size_t i,
                        std::size_t count, std::size_t peerEdge, bool end, SourceRange origin) {
    if (bound.kind == WindowBound::UnboundedPreceding) return 0;
    if (bound.kind == WindowBound::UnboundedFollowing) return count;
    if (bound.kind == WindowBound::CurrentRow || i < range.first || i - range.first >= range.keys.size())
      return peerEdge;
    const auto distance = static_cast<std::int64_t>(bound.offset);
    const auto threshold = range.keys[i - range.first] +
        (bound.kind == WindowBound::Preceding ? -distance : distance);
    auto &cursor = end ? range.upper : range.lower;
    while (cursor < range.keys.size() && (end ? range.keys[cursor] <= threshold : range.keys[cursor] < threshold)) {
      host.step(origin, 1);
      ++cursor;
    }
    return range.first + cursor;
  }
  struct FrameSlices {
    struct Slice { std::size_t begin, end; };
    std::array<Slice, 3> slices{};
    std::size_t size = 0;
    void add(std::size_t begin, std::size_t end) {
      if (begin < end) slices[size++] = {begin, end};
    }
  };
  template <typename Consumer>
  void windowFrames(EvalHost &host, const WindowTerm &term, std::size_t first, std::size_t last,
                    const std::vector<std::size_t> &order, const Rows &keys, Consumer consume) {
    const auto count = last - first;
    std::vector<std::size_t> peers;
    const bool byPeers = term.frame.unit == FrameUnit::Peers;
    const bool byRange = term.frame.unit == FrameUnit::NumericRange;
    auto range = byRange ? rangePartition(host, term, first, last, order, keys) : RangePartition{};
    const auto exclusion = term.frame.exclusion;
    const bool excludePeers = exclusion == WindowExclusion::Group || exclusion == WindowExclusion::Ties;
    const bool needsPeers = byPeers || byRange || excludePeers;
    if (needsPeers) {
      host.charge(term.origin, (count + 1) * sizeof(std::size_t));
      peers.reserve(count + 1);
      peers.push_back(0);
      for (std::size_t i = 1; i < count; ++i) {
        host.step(term.origin, term.order.size() + 1);
        if (keys[order[first + i]] != keys[order[first + i - 1]]) peers.push_back(i);
      }
      peers.push_back(count);
    }
    std::size_t group = 0;
    for (std::size_t i = 0; i < count; ++i) {
      host.step(term.origin, 1);
      if (needsPeers && i == peers[group + 1]) ++group;
      const auto edge = [&](FrameBound bound, bool end) {
        if (byRange) return rangeEdge(host, range, bound, i, count, peers[group + end], end, term.origin);
        if (byPeers) return peers[frameEdge(bound, group, peers.size() - 1, end)];
        return frameEdge(bound, i, count, end);
      };
      const auto begin = edge(term.frame.start, false);
      const auto end = edge(term.frame.end, true);
      FrameSlices frame;
      if (begin < end && (excludePeers || exclusion == WindowExclusion::CurrentRow)) {
        const auto cutBegin = std::max(begin, excludePeers ? peers[group] : i);
        const auto cutEnd = std::min(end, excludePeers ? peers[group + 1] : i + 1);
        if (cutBegin < cutEnd) {
          frame.add(begin, cutBegin);
          if (exclusion == WindowExclusion::Ties && cutBegin <= i && i < cutEnd) frame.add(i, i + 1);
          frame.add(cutEnd, end);
        } else {
          frame.add(begin, end);
        }
      } else frame.add(begin, end);
      consume(i, frame);
    }
  }
  void frameValuePartition(EvalHost &host, const WindowTerm &term, const FrameValue &value,
                           std::size_t first, std::size_t last, const std::vector<std::size_t> &order,
                           const Rows &keys, Rows &rows, std::size_t slot) {
    const auto nonNull = term.ignoreNulls ? nonNullWindowPositions(host, term, value.value, first, last, order, rows)
                                          : NonNullWindowPositions{};
    windowFrames(host, term, first, last, order, keys, [&](std::size_t i, const FrameSlices &frame) {
      auto position = value.position - 1;
      auto &current=rows[order[first+i]];
      if (!value.positionExpression.empty()) {
        const auto ordinal=windowIntegerValue(host, value.positionExpression,current,"NTH_VALUE position");
        if (!ordinal) return;
        if (*ordinal<=0)
          fail(value.positionExpression.back().origin,"NTH_VALUE position must be greater than zero",
               DiagnosticCode::InvalidQueryShape);
        position=static_cast<std::size_t>(*ordinal-1);
      }
      for (std::size_t index = 0; index < frame.size; ++index) {
        const auto &segment = frame.slices[value.fromEnd ? frame.size - 1 - index : index];
        const auto begin = term.ignoreNulls ? nonNull.before[segment.begin] : segment.begin;
        const auto end = term.ignoreNulls ? nonNull.before[segment.end] : segment.end;
        const auto size = end - begin;
        if (position < size) {
          const auto rank = value.fromEnd ? end - 1 - position : begin + position;
          const auto selected = term.ignoreNulls ? nonNull.positions[rank] : rank;
          current[slot] = eval(host, value.value, rows[order[first + selected]]);
          return;
        }
        position -= size;
      }
    });
  }
  template <class Sum>
  void aggregateWindow(EvalHost &host, const WindowTerm &term,const AggregateTerm &aggregate,
                       std::size_t first,std::size_t last,const std::vector<std::size_t> &order,
                       const Rows &keys,Rows &rows,std::size_t slot) {
    struct Prefix { std::int64_t count=0; Sum sum{}; };
    const auto count = last - first;
    host.charge(term.origin,(count+1)*sizeof(Prefix));
    if constexpr (std::is_same_v<Sum,LocalNumeric>)
      host.charge(term.origin,(count+1)*LocalNumeric::storageBytes);
    std::vector<Prefix> prefix(count+1);
    // A numeric sum preserves the greatest display scale of the actual frame.
    // Prefix subtraction alone can retain an excluded row's fractional scale.
    std::vector<std::uint8_t> scales;
    std::int64_t positive = 0, negative = 0;
    bool hasNull=false;
    for (std::size_t i = 0; i < count; ++i) {
      host.step(term.origin, 1);
      const auto &row = rows[order[first + i]];
      auto &next = prefix[i + 1];
      next = prefix[i];
      if (!aggregate.filter.empty() && truth(host, eval(host, aggregate.filter, row), aggregate.origin) != Truth::True) continue;
      const auto value = aggregate.argument.empty() ? LocalValue{std::int64_t{1}} : eval(host, aggregate.argument, row);
      if (isNull(value)) {
        hasNull=true;
        continue;
      }
      ++next.count;
      if (aggregate.kind == AggregateKind::Count) continue;
      if constexpr (std::is_same_v<Sum,LocalNumeric>) {
        const auto numeric=numericValue(value,aggregate.origin);
        if (!next.sum.add(numeric))
          fail(aggregate.origin,"local window aggregate exceeded its decimal capacity",DiagnosticCode::ResourceLimit);
        if (numeric.scale() && scales.empty()) {
          host.charge(term.origin,2*count*sizeof(std::uint8_t));
          scales.resize(2*count);
        }
        if (!scales.empty()) scales[count+i]=static_cast<std::uint8_t>(numeric.scale());
      } else {
        const auto *integer=std::get_if<std::int64_t>(&value);
        if (!integer || (!host.sqlite && !int32(*integer)))
          fail(aggregate.origin,"local window SUM requires an exact supported integer input");
        // Bounding each sign makes every selected subset safe to sum.
        if ((*integer > 0 && positive > std::numeric_limits<std::int64_t>::max() - *integer) ||
            (*integer < 0 && negative < std::numeric_limits<std::int64_t>::min() - *integer))
          fail(aggregate.origin,"local window SUM cannot prove exact integers throughout the partition");
        (*integer > 0 ? positive : negative) += *integer;
        next.sum += *integer;
      }
    }
    for (auto i=scales.empty()?0:count-1;i>0;--i) {
      host.step(term.origin, 1);
      scales[i]=std::max(scales[2*i],scales[2*i+1]);
    }
    const auto scaleOf=[&](std::size_t begin,std::size_t end) {
      std::uint8_t maximum=0;
      if (scales.empty()) return maximum;
      for (begin+=count,end+=count;begin<end;begin/=2,end/=2) {
        host.step(term.origin, 1);
        if (begin%2) maximum=std::max(maximum,scales[begin++]);
        if (end%2) maximum=std::max(maximum,scales[--end]);
      }
      return maximum;
    };
    const bool sumZero=term.sumZero && !hasNull &&
        (aggregate.kind==AggregateKind::Sum || aggregate.kind==AggregateKind::SumNumeric);
    windowFrames(host, term,first,last,order,keys,[&](std::size_t i,const FrameSlices &frame) {
      Prefix total;
      std::uint8_t scale=0;
      for (std::size_t index=0;index<frame.size;++index) {
        const auto &segment = frame.slices[index];
        if (!sumZero) total.count += prefix[segment.end].count - prefix[segment.begin].count;
        if constexpr (std::is_same_v<Sum,LocalNumeric>) {
          auto slice=prefix[segment.end].sum;
          if (!slice.subtract(prefix[segment.begin].sum) || !total.sum.add(slice))
            fail(aggregate.origin,"local window frame exceeded its decimal capacity",DiagnosticCode::ResourceLimit);
          scale=std::max(scale,scaleOf(segment.begin,segment.end));
        } else {
          total.sum += prefix[segment.end].sum - prefix[segment.begin].sum;
        }
      }
      auto &result = rows[order[first + i]][slot];
      if (aggregate.kind==AggregateKind::Count) {
        result=total.count;
      } else if (sumZero || total.count) {
        if constexpr (std::is_same_v<Sum,LocalNumeric>) {
          host.charge(term.origin,LocalNumeric::storageBytes);
          if (!total.sum.setDisplayScale(scale))
            fail(aggregate.origin,"window numeric scale does not match its frame",DiagnosticCode::InvalidQueryShape);
          if (aggregate.kind==AggregateKind::Average) {
            const auto average=total.sum.dividedByCount(static_cast<std::uint32_t>(total.count));
            if (!average)
              fail(aggregate.origin,"local window AVG result exceeds its decimal scale budget",DiagnosticCode::ResourceLimit);
            result=*average;
            return;
          }
        }
        result=total.sum;
      }
    });
  }
  void extremaWindow(EvalHost &host, const WindowTerm &term,const AggregateTerm &aggregate,
                     std::size_t first,std::size_t last,const std::vector<std::size_t> &order,
                     const Rows &keys,Rows &rows,std::size_t slot) {
    using Value=std::optional<std::int64_t>;
    const auto count=last-first;
    host.charge(term.origin,2*count*sizeof(Value));
    std::vector<Value> tree(2*count);
    const bool minimum=aggregate.kind==AggregateKind::Min;
    const auto combine=[minimum](Value left,Value right)->Value {
      if (!left) return right;
      if (!right) return left;
      return minimum?std::min(*left,*right):std::max(*left,*right);
    };
    for (std::size_t i=0;i<count;++i) {
      host.step(term.origin, 1);
      const auto &row=rows[order[first+i]];
      if (!aggregate.filter.empty() && truth(host, eval(host, aggregate.filter,row),aggregate.origin)!=Truth::True) continue;
      const auto value=eval(host, aggregate.argument,row);
      if (isNull(value)) continue;
      const auto integer=std::get_if<std::int64_t>(&value);
      if (!integer) fail(aggregate.origin,"local window MIN/MAX requires an integer storage value");
      tree[count+i]=*integer;
    }
    for (auto i=count-1;i>0;--i) {
      host.step(term.origin, 1);
      tree[i]=combine(tree[2*i],tree[2*i+1]);
    }
    windowFrames(host, term,first,last,order,keys,[&](std::size_t row,const FrameSlices &frame) {
      Value result;
      for (std::size_t slice=0;slice<frame.size;++slice) {
        auto begin=frame.slices[slice].begin+count;
        auto end=frame.slices[slice].end+count;
        while (begin<end) {
          host.step(term.origin, 1);
          if (begin%2) result=combine(result,tree[begin++]);
          if (end%2) result=combine(result,tree[--end]);
          begin/=2;
          end/=2;
        }
      }
      if (result) rows[order[first+row]][slot]=*result;
    });
  }
  void aggregatePartition(EvalHost &host, const WindowTerm &term,const AggregateTerm &aggregate,
                          std::size_t first,std::size_t last,const std::vector<std::size_t> &order,
                          const Rows &keys,Rows &rows,std::size_t slot) {
    if (aggregate.kind==AggregateKind::Min || aggregate.kind==AggregateKind::Max)
      extremaWindow(host, term,aggregate,first,last,order,keys,rows,slot);
    else if (aggregate.kind==AggregateKind::SumNumeric || aggregate.kind==AggregateKind::Average)
      aggregateWindow<LocalNumeric>(host, term,aggregate,first,last,order,keys,rows,slot);
    else
      aggregateWindow<std::int64_t>(host, term,aggregate,first,last,order,keys,rows,slot);
  }

} // namespace

  void windowRows(EvalHost &host, const WindowTerm &term, const WindowOrder &layout, Rows &rows,std::size_t slot) {
    const auto &order=layout.order;
    const auto &keys=layout.keys;
    const auto &partition=layout.partitions;
    for (std::size_t first = 0; first < order.size();) {
      auto last = first + 1;
      while (last < order.size() && partition[order[first]] == partition[order[last]]) {
        host.step(term.origin, term.partition.size() + 1);
        ++last;
      }
      if (const auto ranking = std::get_if<Ranking>(&term.function))
        rankPartition(host, term, *ranking, first, last, order, keys, rows, slot);
      else if (const auto buckets = std::get_if<TileBuckets>(&term.function))
        tilePartition(host, term, *buckets, first, last, order, rows, slot);
      else if (const auto value = std::get_if<FrameValue>(&term.function))
        frameValuePartition(host, term, *value, first, last, order, keys, rows, slot);
      else if (const auto offset = std::get_if<OffsetValue>(&term.function))
        offsetPartition(host, term, *offset, first, last, order, rows, slot);
      else
        aggregatePartition(host, term, std::get<AggregateTerm>(term.function), first, last, order, keys, rows, slot);
      first = last;
    }
  }

} // namespace interpreter_eval_detail
} // namespace quesail::sql::optimizer
