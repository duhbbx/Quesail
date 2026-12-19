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
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    node.typeFamily = eType.family;
    node.nullable = (eType.nullability != compiler::Nullability::NotNull);
    return add(std::move(node));
  };
  const auto makeFallback = [&] {
    RexNode node;
    node.kind = RexKind::ModelRef;
    node.modelRef = ref;
    return emitTyped(std::move(node));
  };
  if (depth > 48) return makeFallback();

  using EK = compiler::ExprKind;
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
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    std::int64_t iVal = 0;
    double dVal = 0.0;
    if (parseExactInt64(e.value, iVal)) {
      node.kind = RexKind::Int64; node.intValue = iVal; node.text = e.value;
      return add(std::move(node));
    }
    if (parseDoubleLiteral(e.value, dVal)) {
      node.kind = RexKind::Double; node.doubleValue = dVal; node.text = e.value;
      return add(std::move(node));
    }
    return makeFallback();
  }
  case EK::String: {
    if (e.value.empty() && eType.nullability != compiler::Nullability::NotNull)
      return makeFallback();
    RexNode node;
    node.kind = RexKind::String; node.text = e.value;
    node.sqlType = e.sqlType; node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Name: {
    if (const auto resolved = resolveColumn(plan, ref)) {
      if (const auto ord = findColumnOrdinal(inputOutputs, *resolved)) {
        RexNode node;
        node.kind = RexKind::InputRef; node.inputOrdinal = *ord; node.column = *resolved;
        node.sqlType = e.sqlType; node.origin = e.origin;
        return add(std::move(node));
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
    node.text = op; node.args = {child}; node.sqlType = e.sqlType; node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::IsNull: {
    if (e.operands.size() != 1) return makeFallback();
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs, depth + 1);
    if (!child) return makeFallback();
    RexNode node;
    node.kind = (upperStr(e.value) == "IS NOT NULL") ? RexKind::IsNotNull : RexKind::IsNull;
    node.args = {child}; node.sqlType = e.sqlType; node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Binary: {
    if (e.operands.size() != 2) return makeFallback();
    const RexId lhs = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
    const RexId rhs = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
    if (!lhs || !rhs) return makeFallback();
    const auto op = upperStr(e.value);
    RexNode node;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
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
    return add(std::move(node));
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
    conj.sqlType = e.sqlType; conj.origin = e.origin;
    const RexId conjId = add(std::move(conj));
    if (op == "NOT BETWEEN") {
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {conjId};
      neg.sqlType = e.sqlType; neg.origin = e.origin;
      return add(std::move(neg));
    }
    return conjId;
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
    list.sqlType = e.sqlType; list.origin = e.origin;
    const RexId listId = add(std::move(list));
    if (op == "NOT IN") {
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {listId};
      neg.sqlType = e.sqlType; neg.origin = e.origin;
      return add(std::move(neg));
    }
    return listId;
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
    node.sqlType = e.sqlType; node.origin = e.origin;
    return add(std::move(node));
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
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    node.typeFamily = eType.family;
    node.nullable = (eType.nullability != compiler::Nullability::NotNull);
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

  using EK = compiler::ExprKind;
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
        node.sqlType = e.sqlType;
        node.origin = e.origin;
        return arena.add(std::move(node));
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
          node.sqlType = e.sqlType;
          node.origin = e.origin;
          return arena.add(std::move(node));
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
        node.sqlType = e.sqlType;
        node.origin = e.origin;
        return arena.add(std::move(node));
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
      plan.program.sourceDialect != compiler::Dialect::PostgreSQL ||
      plan.program.queries.empty();

  auto record = [&](RexId rid) {
    if (!rid) return;
    if (plan.rex.containsModelRef(rid))
      ++summary.modelFallbackExprs;
    else
      ++summary.selfContainedExprs;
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
        !node.predicates.empty() &&
        (forceRefresh || node.rexPredicates.empty()) &&
        node.inputs.size() == 1) {
      const auto inputs = childOutputs(0);
      node.rexPredicates.clear();
      node.rexPredicates.reserve(node.predicates.size());
      for (const auto &pred : node.predicates) {
        const RexId r = lowerExpressionExtended(plan, pred, inputs);
        node.rexPredicates.push_back(r);
        record(r);
      }
      touched = true;
    }

    if ((node.kind == RelKind::Join || node.kind == RelKind::SemiJoin ||
         node.kind == RelKind::AntiJoin || node.kind == RelKind::MarkJoin ||
         node.kind == RelKind::Correlate) &&
        !node.predicates.empty() &&
        (forceRefresh || node.rexPredicates.empty()) &&
        node.inputs.size() == 2) {
      std::vector<ColumnRef> combined = childOutputs(0);
      const auto right = childOutputs(1);
      combined.insert(combined.end(), right.begin(), right.end());
      node.rexPredicates.clear();
      node.rexPredicates.reserve(node.predicates.size());
      for (const auto &pred : node.predicates) {
        const RexId r = lowerExpressionExtended(plan, pred, combined);
        node.rexPredicates.push_back(r);
        record(r);
      }
      touched = true;
    }

    if ((node.kind == RelKind::Calc || node.kind == RelKind::Project ||
         node.kind == RelKind::Sort || node.kind == RelKind::Aggregate ||
         node.kind == RelKind::Values) &&
        !node.keys.empty() &&
        (forceRefresh || refreshKeysAndGroups || node.rexKeys.empty())) {
      const bool isWildcardProject =
          node.kind == RelKind::Project && node.keys.size() == 1 &&
          node.keys.front().query > 0 &&
          node.keys.front().query <= plan.program.queries.size() &&
          modelExpression(plan, node.keys.front()).kind == compiler::ExprKind::Star;
      if (!isWildcardProject) {
        const auto inputs = (node.kind == RelKind::Values)
                                ? std::vector<ColumnRef>{}
                                : childOutputs(0);
        RexSimplifyContext keyCtx;
        keyCtx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
        keyCtx.inputTypes.resize(inputs.size(), compiler::TypeFamily::Unknown);
        keyCtx.nonNullInputs.resize(inputs.size(), false);
        node.rexKeys.clear();
        node.rexKeys.reserve(node.keys.size());
        for (const auto &key : node.keys) {
          RexId r = lowerExpressionExtended(plan, key, inputs);
          if (r) r = simplifyCastAlgebra(plan.rex, r, keyCtx);
          node.rexKeys.push_back(r);
          record(r);
        }
        touched = true;
      }
    }

    if (node.kind == RelKind::Aggregate && !node.groupingSets.empty() &&
        (forceRefresh || refreshKeysAndGroups || node.rexGroupingSets.empty())) {
      const auto inputs = childOutputs(0);
      node.rexGroupingSets.clear();
      node.rexGroupingSets.reserve(node.groupingSets.size());
      for (const auto &gset : node.groupingSets) {
        std::vector<RexId> loweredSet;
        loweredSet.reserve(gset.size());
        for (const auto &key : gset) {
          const RexId r = lowerExpressionExtended(plan, key, inputs);
          loweredSet.push_back(r);
          record(r);
        }
        node.rexGroupingSets.push_back(std::move(loweredSet));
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
