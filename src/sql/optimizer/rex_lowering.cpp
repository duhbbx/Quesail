#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "optimizer_internal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>

namespace quesail::sql::optimizer {
namespace {

std::string upperStr(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool isPortableScalarOrAggregateFn(std::string_view fn) {
  return fn == "COALESCE" || fn == "NVL" || fn == "IFNULL" || fn == "ISNULL" ||
         fn == "ABS" || fn == "LOWER" || fn == "UPPER" || fn == "LENGTH" ||
         fn == "CHAR_LENGTH" || fn == "LEN" || fn == "NULLIF" || fn == "YEAR" ||
         fn == "DATE" || fn == "SUBSTR" || fn == "SUBSTRING" || fn == "CEIL" ||
         fn == "CEILING" || fn == "FLOOR" || fn == "ROUND" || fn == "TRIM" ||
         fn == "LTRIM" || fn == "RTRIM" || fn == "COUNT" || fn == "SUM" ||
         fn == "MIN" || fn == "MAX" || fn == "AVG";
}

std::string formatSimpleCastType(const compiler::BasicTypeSpec<std::vector<std::string>> &mt) {
  if (mt.name.empty() || mt.arrayDimensions > 0 || !mt.modifiers.empty() ||
      mt.name.size() > 2)
    return {};
  std::string out = upperStr(mt.name[0]);
  for (std::size_t i = 1; i < mt.name.size(); ++i)
    out += " " + upperStr(mt.name[i]);
  if (!mt.arguments.empty()) {
    out.push_back('(');
    for (std::size_t i = 0; i < mt.arguments.size(); ++i) {
      if (i) out += ", ";
      out += mt.arguments[i].value;
    }
    out.push_back(')');
  }
  return out;
}

bool parseExactInt64(const std::string &spelling, std::int64_t &out) {
  if (spelling.empty()) return false;
  std::size_t pos = (spelling[0] == '+' || spelling[0] == '-') ? 1 : 0;
  if (pos >= spelling.size()) return false;
  for (std::size_t i = pos; i < spelling.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(spelling[i]))) return false;
  }
  char *endPtr = nullptr;
  errno = 0;
  const long long val = std::strtoll(spelling.c_str(), &endPtr, 10);
  if (errno == ERANGE || endPtr != spelling.c_str() + spelling.size()) return false;
  out = static_cast<std::int64_t>(val);
  return true;
}

bool parseDoubleLiteral(const std::string &spelling, double &out) {
  if (spelling.empty()) return false;
  char *endPtr = nullptr;
  errno = 0;
  const double val = std::strtod(spelling.c_str(), &endPtr);
  if (errno == ERANGE || endPtr != spelling.c_str() + spelling.size() || !std::isfinite(val))
    return false;
  out = val;
  return true;
}

std::optional<std::size_t> findColumnOrdinal(const std::vector<ColumnRef> &outputs,
                                             const ColumnRef &col) {
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    if (outputs[i].query == col.query && outputs[i].table == col.table &&
        outputs[i].name == col.name)
      return i;
  }
  return std::nullopt;
}

bool safeAddI64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if ((b > 0 && a > (std::numeric_limits<std::int64_t>::max)() - b) ||
      (b < 0 && a < (std::numeric_limits<std::int64_t>::min)() - b))
    return false;
  out = a + b;
  return true;
}

bool safeSubI64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if ((b < 0 && a > (std::numeric_limits<std::int64_t>::max)() + b) ||
      (b > 0 && a < (std::numeric_limits<std::int64_t>::min)() + b))
    return false;
  out = a - b;
  return true;
}

bool safeMulI64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if (a == 0 || b == 0) { out = 0; return true; }
  if ((a == -1 && b == (std::numeric_limits<std::int64_t>::min)()) ||
      (b == -1 && a == (std::numeric_limits<std::int64_t>::min)()))
    return false;
  if (a > 0) {
    if (b > 0 && a > (std::numeric_limits<std::int64_t>::max)() / b) return false;
    if (b < 0 && b < (std::numeric_limits<std::int64_t>::min)() / a) return false;
  } else {
    if (b > 0 && a < (std::numeric_limits<std::int64_t>::min)() / b) return false;
    if (b < 0 && a < (std::numeric_limits<std::int64_t>::max)() / b) return false;
  }
  out = a * b;
  return true;
}

bool isKnownAggregateFn(std::string_view fn) {
  return fn == "COUNT" || fn == "SUM" || fn == "MIN" || fn == "MAX" || fn == "AVG" ||
         fn == "ARRAY_AGG" || fn == "STRING_AGG" || fn == "GROUP_CONCAT" ||
         fn == "JSON_AGG" || fn == "JSONB_AGG" || fn == "BOOL_AND" ||
         fn == "BOOL_OR" || fn == "EVERY" || fn == "STDDEV" ||
         fn == "STDDEV_POP" || fn == "STDDEV_SAMP" || fn == "VARIANCE" ||
         fn == "VAR_POP" || fn == "VAR_SAMP" || fn == "BIT_AND" ||
         fn == "BIT_OR" || fn == "BIT_XOR" || fn == "MEDIAN" ||
         fn == "PERCENTILE_CONT" || fn == "PERCENTILE_DISC" ||
         fn == "COUNT_IF" || fn == "ANY_VALUE";
}

bool isKnownVolatileFn(std::string_view fn) {
  return fn == "RANDOM" || fn == "RAND" || fn == "UUID" ||
         fn == "UUID_GENERATE_V4" || fn == "GEN_RANDOM_UUID" ||
         fn == "CLOCK_TIMESTAMP" || fn == "TIME_OF_DAY" || fn == "TIMEOFDAY" ||
         fn == "NEXTVAL" || fn == "SETVAL" || fn == "CURRVAL" ||
         fn == "LASTVAL" || fn == "TXID_CURRENT" || fn == "PG_CURRENT_XACT_ID" ||
         fn == "LAST_INSERT_ID" || fn == "NEWID" || fn == "SYS_GUID" ||
         fn == "GUID" || fn == "RANDOMBLOB";
}

void stampSemanticFields(RexNode &node, const compiler::ModelExpression &e,
                         const compiler::SqlType &eType, const RexArena &arena,
                         ExpressionRef ref) {
  node.sqlType = e.sqlType;
  node.origin = e.origin;
  node.typeFamily = eType.family;
  node.nullable = (eType.nullability != compiler::Nullability::NotNull);
  node.modelRef = ref;
  node.signedIntBits.reset();
  node.isUnsignedInt =
      (eType.family == compiler::TypeFamily::Integer && eType.unsignedInteger == true);
  if (eType.family == compiler::TypeFamily::Integer && eType.unsignedInteger == false &&
      (eType.bits == 16 || eType.bits == 32 || eType.bits == 64) && eType.flavor.empty() &&
      eType.opaqueName.empty() && !eType.arrayDimensions && !eType.sqliteAffinity) {
    node.signedIntBits = static_cast<std::uint8_t>(*eType.bits);
  }
  const bool selfAgg = (e.routineKind == compiler::RoutineKind::Aggregate) ||
                       (!e.routineResolved && node.kind == RexKind::Call &&
                        isKnownAggregateFn(node.text));
  const bool selfWin = static_cast<bool>(e.extraOrEmpty().window) ||
                       (e.routineKind == compiler::RoutineKind::Window);
  const bool selfSubq = (e.query != 0) ||
                        (e.kind == compiler::ModelExprKind::Subquery) ||
                        (e.kind == compiler::ModelExprKind::Exists);
  const bool selfVol = (e.routineVolatility == compiler::FunctionVolatility::Volatile) ||
                       (!e.routineResolved && node.kind == RexKind::Call &&
                        isKnownVolatileFn(node.text));
  node.isAggregateCall = selfAgg;
  node.isWindowCall = selfWin;
  node.hasSubquery = selfSubq;
  node.isVolatile = selfVol;
  for (const RexId arg : node.args) {
    const auto &an = arena.get(arg);
    if (an.isAggregateCall) node.isAggregateCall = true;
    if (an.isWindowCall) node.isWindowCall = true;
    if (an.hasSubquery) node.hasSubquery = true;
    if (an.isVolatile) node.isVolatile = true;
  }
  node.outputColumn = e.outputColumn;
}

bool isPureForDuplication(const RexArena &arena, RexId id, std::size_t depth = 0) {
  if (id == 0 || id >= arena.nodes.size() || depth > 24) return false;
  const auto &n = arena.nodes[id];
  if (n.kind == RexKind::ModelRef || n.kind == RexKind::Call) return false;
  for (const RexId arg : n.args) {
    if (!isPureForDuplication(arena, arg, depth + 1)) return false;
  }
  return true;
}

} // namespace

RexId RexArena::lowerModelExpression(const LogicalPlan &plan, ExpressionRef ref,
                                     const std::vector<ColumnRef> &inputOutputs,
                                     std::size_t depth) {
  if (ref.query == 0 || ref.query > plan.program.queries.size()) return 0;
  const auto &q = modelQuery(plan, ref.query);
  if (ref.expression == 0 || ref.expression >= q.expressions.size()) return 0;
  const auto &e = modelExpression(plan, ref);
  const auto &eType = plan.program.types.get(e.sqlType);
  const auto emitTyped = [&](RexNode node) -> RexId {
    stampSemanticFields(node, e, eType, *this, ref);
    return add(std::move(node));
  };
  const auto makeFallback = [&] {
    RexNode node;
    node.kind = RexKind::ModelRef;
    node.modelRef = ref;
    return emitTyped(std::move(node));
  };
  if (depth > 48) return makeFallback();

  using EK = compiler::ModelExprKind;
  switch (e.kind) {
  case EK::Null: {
    RexNode node;
    node.kind = RexKind::Null;
    return emitTyped(std::move(node));
  }
  case EK::Parameter: {
    RexNode node;
    node.kind = RexKind::Parameter;
    node.text = e.value.empty() ? "?" : e.value;
    return emitTyped(std::move(node));
  }
  case EK::Boolean: {
    if (e.extraOrEmpty().unresolvedBooleanName) return makeFallback();
    RexNode node;
    node.kind = RexKind::Boolean;
    node.boolValue = upperStr(e.value) == "TRUE";
    return emitTyped(std::move(node));
  }
  case EK::Number: {
    RexNode node;
    std::int64_t iVal = 0;
    double dVal = 0.0;
    if (parseExactInt64(e.value, iVal)) {
      node.kind = RexKind::Int64; node.intValue = iVal; node.text = e.value;
      return emitTyped(std::move(node));
    }
    if (parseDoubleLiteral(e.value, dVal)) {
      node.kind = RexKind::Double; node.doubleValue = dVal; node.text = e.value;
      return emitTyped(std::move(node));
    }
    return makeFallback();
  }
  case EK::String: {
    if (e.value.empty() && eType.nullability != compiler::Nullability::NotNull)
      return makeFallback();
    RexNode node;
    node.kind = RexKind::String; node.text = e.value;
    return emitTyped(std::move(node));
  }
  case EK::Name: {
    if (const auto resolved = resolveModelColumn(plan, ref)) {
      if (const auto ord = findColumnOrdinal(inputOutputs, *resolved)) {
        RexNode node;
        node.kind = RexKind::InputRef; node.inputOrdinal = *ord; node.column = *resolved;
        return emitTyped(std::move(node));
      }
    }
    return makeFallback();
  }
  case EK::Unary: {
    if (e.operands.size() != 1) return makeFallback();
    const auto op = upperStr(e.value);
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs, depth + 1);
    if (!child) return makeFallback();
    RexNode node;
    node.kind = (op == "NOT") ? RexKind::Not : RexKind::Unary;
    node.text = op; node.args = {child};
    return emitTyped(std::move(node));
  }
  case EK::IsNull: {
    if (e.operands.size() != 1) return makeFallback();
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs, depth + 1);
    if (!child) return makeFallback();
    RexNode node;
    node.kind = (upperStr(e.value) == "IS NOT NULL") ? RexKind::IsNotNull : RexKind::IsNull;
    node.args = {child};
    return emitTyped(std::move(node));
  }
  case EK::Binary: {
    if (e.operands.size() != 2) return makeFallback();
    const RexId lhs = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
    const RexId rhs = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
    if (!lhs || !rhs) return makeFallback();
    const auto op = upperStr(e.value);
    RexNode node;
    if (op == "AND") {
      node.kind = RexKind::And; node.args = {lhs, rhs};
    } else if (op == "OR") {
      node.kind = RexKind::Or; node.args = {lhs, rhs};
    } else if (op == "+" || op == "-" || op == "*" || op == "/" ||
               op == "=" || op == "<>" || op == "!=" || op == "<" ||
               op == "<=" || op == ">" || op == ">=" || op == "||") {
      if (op == "+" || op == "-" || op == "*" || op == "/") {
        const auto &ln = get(lhs);
        const auto &rn = get(rhs);
        if (ln.kind == RexKind::Int64 && rn.kind == RexKind::Int64) {
          const int bits = eType.bits.value_or(32);
          if (bits <= 32) {
            std::int64_t val = 0;
            bool ok = false;
            if (op == "+") ok = safeAddI64(ln.intValue, rn.intValue, val);
            else if (op == "-") ok = safeSubI64(ln.intValue, rn.intValue, val);
            else if (op == "*") ok = safeMulI64(ln.intValue, rn.intValue, val);
            else if (op == "/" && rn.intValue != 0 &&
                     !(ln.intValue == (std::numeric_limits<std::int64_t>::min)() && rn.intValue == -1)) {
              val = ln.intValue / rn.intValue;
              ok = true;
            }
            if (!ok || val < -2147483648LL || val > 2147483647LL)
              return makeFallback();
          }
        }
      }
      node.kind = RexKind::Binary; node.text = (op == "!=") ? "<>" : op; node.args = {lhs, rhs};
    } else {
      return makeFallback();
    }
    return emitTyped(std::move(node));
  }
  case EK::Between: {
    const auto op = upperStr(e.value);
    if (e.operands.size() != 3 || (op != "BETWEEN" && op != "NOT BETWEEN")) return makeFallback();
    const RexId val = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
    const RexId lo = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
    const RexId hi = lowerModelExpression(plan, {ref.query, e.operands[2]}, inputOutputs, depth + 1);
    if (!val || !lo || !hi || !isPureForDuplication(*this, val) || nodeCount(val) > 16)
      return makeFallback();
    RexNode ge; ge.kind = RexKind::Binary; ge.text = ">="; ge.args = {val, lo};
    ge.sqlType = e.sqlType; ge.origin = e.origin;
    RexNode le; le.kind = RexKind::Binary; le.text = "<="; le.args = {val, hi};
    le.sqlType = e.sqlType; le.origin = e.origin;
    const RexId geId = add(std::move(ge));
    const RexId leId = add(std::move(le));
    RexNode conj; conj.kind = RexKind::And; conj.args = {geId, leId};
    if (op == "NOT BETWEEN") {
      conj.sqlType = e.sqlType; conj.origin = e.origin;
      const RexId conjId = add(std::move(conj));
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {conjId};
      return emitTyped(std::move(neg));
    }
    return emitTyped(std::move(conj));
  }
  case EK::In: {
    const auto op = upperStr(e.value);
    if (e.query || (op != "IN" && op != "NOT IN") || e.operands.size() < 2 || e.operands.size() > 65)
      return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a) return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode list; list.kind = RexKind::InList; list.args = std::move(loweredArgs);
    if (op == "NOT IN") {
      list.sqlType = e.sqlType; list.origin = e.origin;
      const RexId listId = add(std::move(list));
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {listId};
      return emitTyped(std::move(neg));
    }
    return emitTyped(std::move(list));
  }
  case EK::Call: {
    if (e.name.size() != 1 || e.distinct || e.extraOrEmpty().window) return makeFallback();
    const auto fn = upperStr(e.name.back());
    if (!isPortableScalarOrAggregateFn(fn)) return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      if (argExpr && argExpr < q.expressions.size() && q.expressions[argExpr].kind == EK::Star)
        return makeFallback();
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a) return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode node; node.kind = RexKind::Call; node.text = fn; node.args = std::move(loweredArgs);
    return emitTyped(std::move(node));
  }
  case EK::Case: {
    if (e.operands.size() < 2 || !e.value.empty()) return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a) return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode node; node.kind = RexKind::Case; node.args = std::move(loweredArgs);
    return emitTyped(std::move(node));
  }
  default:
    return makeFallback();
  }
}

RexId lowerExpressionExtended(LogicalPlan &plan, ExpressionRef ref,
                                const std::vector<ColumnRef> &inputOutputs,
                                std::size_t depth) {
  RexArena &arena = plan.rex;
  if (ref.query == 0 || ref.query > plan.program.queries.size())
    return 0;
  const auto &q = modelQuery(plan, ref.query);
  if (ref.expression == 0 || ref.expression >= q.expressions.size())
    return 0;
  const auto &e = modelExpression(plan, ref);
  const auto &eType = plan.program.types.get(e.sqlType);

  auto emitNode = [&](RexNode node) -> RexId {
    stampSemanticFields(node, e, eType, arena, ref);
    return arena.add(std::move(node));
  };

  auto makeFallback = [&] {
    RexNode node;
    node.kind = RexKind::ModelRef;
    node.modelRef = ref;
    return emitNode(std::move(node));
  };
  if (depth > 48)
    return makeFallback();

  if (e.outputColumn && *e.outputColumn < inputOutputs.size()) {
    RexNode node;
    node.kind = RexKind::InputRef;
    node.inputOrdinal = *e.outputColumn;
    node.column = inputOutputs[*e.outputColumn];
    return emitNode(std::move(node));
  }

  using EK = compiler::ModelExprKind;
  if (e.kind == EK::Cast && e.operands.size() == 1 && !e.distinct && !e.extraOrEmpty().window) {
    const std::string typeText = e.castType ? formatSimpleCastType(*e.castType) : upperStr(e.value);
    if (!typeText.empty()) {
      const RexId inner = lowerExpressionExtended(plan, {ref.query, e.operands.front()},
                                                  inputOutputs, depth + 1);
      if (inner) {
        RexNode node;
        node.kind = RexKind::Cast;
        node.text = typeText;
        node.args = {inner};
        return emitNode(std::move(node));
      }
    }
    return makeFallback();
  }

  if (e.kind == EK::Call && e.name.size() == 1 && !e.extraOrEmpty().window) {
    const std::string fn = upperStr(e.name.back());
    if (isPortableScalarOrAggregateFn(fn)) {
      bool hasStar = false;
      for (const auto argExpr : e.operands) {
        if (argExpr && argExpr < q.expressions.size() &&
            q.expressions[argExpr].kind == EK::Star) {
          hasStar = true;
          break;
        }
      }
      if (!hasStar) {
        std::vector<RexId> loweredArgs;
        loweredArgs.reserve(e.operands.size());
        bool ok = true;
        for (const auto argExpr : e.operands) {
          const RexId a = lowerExpressionExtended(plan, {ref.query, argExpr},
                                                  inputOutputs, depth + 1);
          if (!a) {
            ok = false;
            break;
          }
          loweredArgs.push_back(a);
        }
        if (ok) {
          RexNode node;
          node.kind = RexKind::Call;
          node.distinct = e.distinct;
          node.text = fn;
          node.args = std::move(loweredArgs);
          return emitNode(std::move(node));
        }
      }
    }
    return makeFallback();
  }

  const RexId attempt = arena.lowerModelExpression(plan, ref, inputOutputs, depth);
  if (attempt && !arena.containsModelRef(attempt))
    return attempt;

  auto needsExtendedSubLowering = [&](auto &self, compiler::ExprId eid, std::size_t d) -> bool {
    if (!eid || eid >= q.expressions.size() || d > 24) return false;
    const auto &sub = q.expressions[eid];
    if (sub.kind == EK::Cast || sub.outputColumn.has_value()) return true;
    if (sub.kind == EK::Call && sub.name.size() == 1 && !sub.extraOrEmpty().window &&
        isPortableScalarOrAggregateFn(upperStr(sub.name.back())))
      return true;
    for (const auto child : sub.operands) {
      if (self(self, child, d + 1)) return true;
    }
    return false;
  };

  if (e.kind == EK::Binary && e.operands.size() == 2 &&
      (needsExtendedSubLowering(needsExtendedSubLowering, e.operands[0], 0) ||
       needsExtendedSubLowering(needsExtendedSubLowering, e.operands[1], 0))) {
    const std::string op = upperStr(e.value);
    if (op == "AND" || op == "OR" || op == "+" || op == "-" || op == "*" || op == "/" ||
        op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" ||
        op == ">" || op == ">=" || op == "||") {
      const RexId l = lowerExpressionExtended(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
      const RexId r = lowerExpressionExtended(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
      if (l && r) {
        RexNode node;
        node.kind = (op == "AND") ? RexKind::And : (op == "OR" ? RexKind::Or : RexKind::Binary);
        node.text = (op == "!=") ? "<>" : op;
        node.args = {l, r};
        return emitNode(std::move(node));
      }
    }
  }
  return attempt ? attempt : makeFallback();
}

RexLoweringSummary lowerAllRelExpressionsToRex(LogicalPlan &plan,
                                               std::size_t maxNodes,
                                               bool forceRefresh,
                                               bool refreshKeysAndGroups) {
  RexLoweringSummary summary;
  const bool allowPgOperators =
      !optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql ||
      plan.program.queries.empty();

  auto record = [&](RexId rid) {
    if (!rid) return;
    if (plan.rex.containsModelRef(rid))
      ++summary.modelFallbackExprs;
    else
      ++summary.selfContainedExprs;
  };

  auto rexInputsMatch = [&](const auto &self, RexId id, const std::vector<ColumnRef> &inputs,
                            std::size_t depth) -> bool {
    if (!id || id >= plan.rex.nodes.size() || depth > 32) return false;
    const auto &rn = plan.rex.nodes[id];
    if (rn.kind == RexKind::InputRef) {
      if (rn.inputOrdinal >= inputs.size()) return false;
      if (rn.column && !rn.column->name.empty()) {
        const auto &target = inputs[rn.inputOrdinal];
        if (target.query != rn.column->query || target.table != rn.column->table ||
            target.name != rn.column->name)
          return false;
      }
      return true;
    }
    for (const RexId arg : rn.args) {
      if (!self(self, arg, inputs, depth + 1)) return false;
    }
    return true;
  };

  auto relink = [&](RexId rid, const std::vector<ColumnRef> &inputs) -> RexId {
    if (!rid || rid >= plan.rex.nodes.size()) return rid;
    const auto &cur = plan.rex.nodes[rid];
    if (cur.kind != RexKind::ModelRef && !forceRefresh &&
        rexInputsMatch(rexInputsMatch, rid, inputs, 0)) {
      record(rid);
      return rid;
    }
    const ExpressionRef ref = cur.modelRef;
    if (!ref.query || ref.query > plan.program.queries.size() ||
        !ref.expression || ref.expression >= plan.program.queries[ref.query - 1].expressions.size()) {
      record(rid);
      return rid;
    }
    RexId r = lowerExpressionExtended(plan, ref, inputs);
    if (r) {
      if (plan.rex.nodes[r].modelRef.query != ref.query ||
          plan.rex.nodes[r].modelRef.expression != ref.expression) {
        RexNode copy = plan.rex.nodes[r];
        copy.modelRef = ref;
        plan.rex.nodes.push_back(std::move(copy));
        r = static_cast<RexId>(plan.rex.nodes.size() - 1);
      }
      record(r);
      return r;
    }
    record(rid);
    return rid;
  };

  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    if (plan.rex.size() >= maxNodes)
      break;
    auto &node = plan.nodes[i];
    if (!allowPgOperators && node.query > 0 && node.query <= plan.program.queries.size() &&
        !postgresOperatorsUnshadowed(plan, node.query))
      continue;

    const auto childOutputs = [&](std::size_t idx) -> std::vector<ColumnRef> {
      if (idx >= node.inputs.size() || node.inputs[idx] == 0 ||
          node.inputs[idx] >= plan.nodes.size())
        return {};
      return plan.nodes[node.inputs[idx]].outputs;
    };

    bool touched = false;
    if ((node.kind == RelKind::Filter || node.kind == RelKind::Calc) &&
        !node.rexPredicates.empty() && node.inputs.size() == 1) {
      const auto inputs = childOutputs(0);
      for (auto &rid : node.rexPredicates) rid = relink(rid, inputs);
      touched = true;
    }

    if ((node.kind == RelKind::Join || node.kind == RelKind::SemiJoin ||
         node.kind == RelKind::AntiJoin || node.kind == RelKind::MarkJoin ||
         node.kind == RelKind::Correlate) &&
        !node.rexPredicates.empty() && node.inputs.size() == 2) {
      std::vector<ColumnRef> combined = childOutputs(0);
      const auto right = childOutputs(1);
      combined.insert(combined.end(), right.begin(), right.end());
      for (auto &rid : node.rexPredicates) rid = relink(rid, combined);
      touched = true;
    }

    if ((node.kind == RelKind::Calc || node.kind == RelKind::Project ||
         node.kind == RelKind::Sort || node.kind == RelKind::Aggregate ||
         node.kind == RelKind::Values) &&
        !node.rexKeys.empty() && (forceRefresh || refreshKeysAndGroups)) {
      const bool isWildcardProject =
          node.kind == RelKind::Project && node.rexKeys.size() == 1 &&
          node.rexKeys.front() > 0 && node.rexKeys.front() < plan.rex.nodes.size() &&
          plan.rex.nodes[node.rexKeys.front()].modelRef.query > 0 &&
          plan.rex.nodes[node.rexKeys.front()].modelRef.query <= plan.program.queries.size() &&
          plan.rex.nodes[node.rexKeys.front()].modelRef.expression > 0 &&
          modelExpression(plan, plan.rex.nodes[node.rexKeys.front()].modelRef).kind ==
              compiler::ModelExprKind::Star;
      if (!isWildcardProject) {
        const auto inputs = (node.kind == RelKind::Values)
                                ? std::vector<ColumnRef>{}
                                : childOutputs(0);
        RexSimplifyContext keyCtx;
        keyCtx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
        keyCtx.inputTypes.resize(inputs.size(), compiler::TypeFamily::Unknown);
        keyCtx.nonNullInputs.resize(inputs.size(), false);
        for (auto &rid : node.rexKeys) {
          rid = relink(rid, inputs);
          const auto &rn = plan.rex.get(rid);
          const bool keepPgCast = optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql &&
              (rn.kind == RexKind::Cast || (rn.modelRef.query && rn.modelRef.expression &&
               modelExpression(plan, rn.modelRef).kind == compiler::ModelExprKind::Cast));
          if (rid && rn.kind != RexKind::ModelRef && !keepPgCast) {
            const RexId simp = simplifyCastAlgebra(plan.rex, rid, keyCtx);
            if (simp && simp != rid) {
              RexNode copy = plan.rex.nodes[simp];
              copy.modelRef = plan.rex.nodes[rid].modelRef;
              plan.rex.nodes.push_back(std::move(copy));
              rid = static_cast<RexId>(plan.rex.nodes.size() - 1);
            }
          }
        }
        touched = true;
      }
    }

    if (node.kind == RelKind::Aggregate && !node.rexGroupingSets.empty() &&
        (forceRefresh || refreshKeysAndGroups)) {
      const auto inputs = childOutputs(0);
      for (auto &gset : node.rexGroupingSets) {
        for (auto &rid : gset) rid = relink(rid, inputs);
      }
      touched = true;
    }

    if (touched)
      ++summary.loweredNodes;
  }

  return summary;
}

bool isFullySelfContainedRex(const RexArena &arena, const std::vector<RexId> &ids) {
  if (ids.empty())
    return false;
  for (const RexId id : ids) {
    if (!id || arena.containsModelRef(id))
      return false;
  }
  return true;
}

} // namespace quesail::sql::optimizer
