#include "quesail/sql/optimizer/rex_semantic.hpp"
#include "rex_model_bridge.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cctype>
#include <charconv>
#include <climits>
#include <string_view>

namespace quesail::sql::optimizer {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::optional<std::uint8_t> sqlTypeSignedIntBits(const compiler::SqlType &type) {
  if (type.family == compiler::TypeFamily::Integer && type.unsignedInteger == false &&
      (type.bits == 16 || type.bits == 32 || type.bits == 64) && type.flavor.empty() &&
      type.opaqueName.empty() && !type.arrayDimensions && !type.sqliteAffinity) {
    return static_cast<std::uint8_t>(*type.bits);
  }
  return std::nullopt;
}

bool sqlTypeIsScalar(const compiler::SqlType &type) {
  using compiler::TypeFamily;
  return type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
         !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty();
}

bool isKnownAggregateName(std::string_view fn) {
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

bool isKnownVolatileName(std::string_view fn) {
  return fn == "RANDOM" || fn == "RAND" || fn == "UUID" ||
         fn == "UUID_GENERATE_V4" || fn == "GEN_RANDOM_UUID" ||
         fn == "CLOCK_TIMESTAMP" || fn == "TIME_OF_DAY" || fn == "TIMEOFDAY" ||
         fn == "NEXTVAL" || fn == "SETVAL" || fn == "CURRVAL" ||
         fn == "LASTVAL" || fn == "TXID_CURRENT" || fn == "PG_CURRENT_XACT_ID" ||
         fn == "LAST_INSERT_ID" || fn == "NEWID" || fn == "SYS_GUID" ||
         fn == "GUID" || fn == "RANDOMBLOB";
}

bool sameIntSqlTypes(const compiler::SqlType &lt, const compiler::SqlType &rt) {
  using compiler::TypeFamily;
  return lt.family == TypeFamily::Integer && rt.family == TypeFamily::Integer &&
         lt.bits && lt.bits == rt.bits && lt.unsignedInteger &&
         lt.unsignedInteger == rt.unsignedInteger && lt.flavor == rt.flavor;
}

bool rexHasSideEffectsImpl(const LogicalPlan &plan, RexId id,
                           std::size_t depth, std::size_t maxDepth) {
  if (!id || id >= plan.rex.nodes.size())
    return false;
  if (depth > maxDepth)
    return true;
  const auto &node = plan.rex.get(id);
  if (node.isVolatile || node.hasSubquery || node.isAggregateCall || node.isWindowCall)
    return true;
  if (node.kind == RexKind::ModelRef) {
    const auto *e = rexTryModelExpr(plan, id);
    if (!e)
      return true;
    if (e->query != 0 || e->kind == compiler::ModelExprKind::Subquery ||
        e->kind == compiler::ModelExprKind::Exists)
      return true;
    if (e->extraOrEmpty().window)
      return true;
    if (e->routineKind == compiler::RoutineKind::Aggregate ||
        e->routineKind == compiler::RoutineKind::Window ||
        e->routineKind == compiler::RoutineKind::Procedure ||
        e->routineKind == compiler::RoutineKind::TableFunction)
      return true;
    if (e->routineVolatility == compiler::FunctionVolatility::Volatile)
      return true;
    if (e->kind == compiler::ModelExprKind::Call && e->name.size() == 1 && !e->routineResolved) {
      const std::string fn = toUpperAscii(e->name.back());
      if (isKnownAggregateName(fn) || isKnownVolatileName(fn))
        return true;
    }
    const auto qid = rexQueryId(plan, id);
    if (qid && qid <= plan.program.queries.size()) {
      const auto &q = plan.program.queries[qid - 1];
      for (const auto opId : e->operands) {
        if (!opId || opId >= q.expressions.size())
          continue;
        const auto &op = q.expressions[opId];
        if (op.query != 0 || op.kind == compiler::ModelExprKind::Subquery ||
            op.kind == compiler::ModelExprKind::Exists || op.extraOrEmpty().window ||
            op.routineKind == compiler::RoutineKind::Aggregate ||
            op.routineKind == compiler::RoutineKind::Window ||
            op.routineVolatility == compiler::FunctionVolatility::Volatile)
          return true;
      }
    }
    return false;
  }
  if (node.kind == RexKind::Call) {
    const std::string fn = toUpperAscii(node.text);
    if (isKnownAggregateName(fn) || isKnownVolatileName(fn))
      return true;
  }
  for (const RexId arg : node.args) {
    if (rexHasSideEffectsImpl(plan, arg, depth + 1, maxDepth))
      return true;
  }
  return false;
}

} // namespace

std::optional<std::uint8_t> rexSignedIntBits(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if (node.kind != RexKind::ModelRef) {
    if (node.signedIntBits)
      return node.signedIntBits;
    if (node.isUnsignedInt)
      return std::nullopt;
    if (node.sqlType != 0)
      return sqlTypeSignedIntBits(plan.program.types.get(node.sqlType));
    return std::nullopt;
  }
  const auto *e = rexTryModelExpr(plan, id);
  if (!e)
    return std::nullopt;
  return sqlTypeSignedIntBits(plan.program.types.get(e->sqlType));
}

bool rexSameIntegerType(const LogicalPlan &plan, RexId left, RexId right) {
  if (!left || !right || left >= plan.rex.nodes.size() || right >= plan.rex.nodes.size())
    return false;
  const auto &la = plan.rex.get(left);
  const auto &rb = plan.rex.get(right);
  if (la.kind != RexKind::ModelRef && rb.kind != RexKind::ModelRef) {
    if (la.signedIntBits && rb.signedIntBits)
      return *la.signedIntBits == *rb.signedIntBits;
    if (la.typeFamily != compiler::TypeFamily::Integer ||
        rb.typeFamily != compiler::TypeFamily::Integer ||
        la.isUnsignedInt != rb.isUnsignedInt)
      return false;
    if (la.sqlType != 0 && rb.sqlType != 0) {
      return sameIntSqlTypes(plan.program.types.get(la.sqlType),
                             plan.program.types.get(rb.sqlType));
    }
    return false;
  }
  const auto lt = rexExprSqlType(plan, left);
  const auto rt = rexExprSqlType(plan, right);
  if (lt == 0 || rt == 0)
    return false;
  return sameIntSqlTypes(plan.program.types.get(lt), plan.program.types.get(rt));
}

std::optional<ColumnRef> rexIsBoundScalarColumn(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if (node.kind == RexKind::InputRef) {
    if (node.outputColumn.has_value() || !node.column || node.column->query == 0)
      return std::nullopt;
    if (node.typeFamily == compiler::TypeFamily::Unknown ||
        node.typeFamily == compiler::TypeFamily::Null)
      return std::nullopt;
    if (node.sqlType != 0 && !sqlTypeIsScalar(plan.program.types.get(node.sqlType)))
      return std::nullopt;
    return *node.column;
  }
  if (node.kind != RexKind::ModelRef)
    return std::nullopt;
  const auto *e = rexTryModelExpr(plan, id);
  if (!e || e->kind != compiler::ModelExprKind::Name || e->localSymbol ||
      e->outputColumn || !e->binding ||
      !e->extraOrEmpty().coalescedBindings.empty())
    return std::nullopt;
  const auto qid = rexQueryId(plan, id);
  if (!qid || e->binding->scope != qid || qid > plan.program.queries.size())
    return std::nullopt;
  if (!sqlTypeIsScalar(plan.program.types.get(e->sqlType)))
    return std::nullopt;
  const auto &query = plan.program.queries[qid - 1];
  const auto &binding = *e->binding;
  if (binding.table >= query.tables.size())
    return std::nullopt;
  const auto &def = query.tables[binding.table].definition;
  if (!def || binding.column >= def->columns.size())
    return std::nullopt;
  return ColumnRef{qid, binding.table, def->columns[binding.column].name};
}

std::optional<std::int64_t> rexIsExactIntLiteral(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if (node.kind == RexKind::Int64)
    return node.intValue;
  if (node.kind == RexKind::Unary && node.args.size() == 1 &&
      (node.text == "+" || node.text == "-")) {
    const auto &arg = plan.rex.get(node.args.front());
    if (arg.kind == RexKind::Int64) {
      if (node.text == "-") {
        if (arg.intValue == INT64_MIN)
          return std::nullopt;
        return -arg.intValue;
      }
      return arg.intValue;
    }
    return std::nullopt;
  }
  if (node.kind != RexKind::ModelRef)
    return std::nullopt;
  const auto *e = rexTryModelExpr(plan, id);
  if (!e)
    return std::nullopt;
  const auto *number = e;
  bool negative = false;
  if (e->kind == compiler::ModelExprKind::Unary && e->operands.size() == 1 &&
      (e->value == "+" || e->value == "-")) {
    negative = (e->value == "-");
    const auto qid = rexQueryId(plan, id);
    if (!qid || qid > plan.program.queries.size())
      return std::nullopt;
    const auto &q = plan.program.queries[qid - 1];
    const auto opId = e->operands.front();
    if (!opId || opId >= q.expressions.size())
      return std::nullopt;
    number = &q.expressions[opId];
  }
  if (number->kind != compiler::ModelExprKind::Number || number->value.empty() ||
      number->value.size() > 32 ||
      number->value.find_first_not_of("0123456789") != std::string::npos)
    return std::nullopt;
  std::uint64_t magnitude = 0;
  const auto end = number->value.data() + number->value.size();
  const auto conv = std::from_chars(number->value.data(), end, magnitude);
  if (conv.ec != std::errc{} || conv.ptr != end)
    return std::nullopt;
  if (negative && magnitude == std::uint64_t(INT64_MAX) + 1)
    return INT64_MIN;
  if (magnitude > std::uint64_t(INT64_MAX))
    return std::nullopt;
  return negative ? -static_cast<std::int64_t>(magnitude)
                  : static_cast<std::int64_t>(magnitude);
}

std::optional<RexEqualityPair> rexExtractEqualityPair(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if (node.kind == RexKind::Binary && node.args.size() == 2) {
    if (node.text == "=")
      return RexEqualityPair{node.args[0], node.args[1], false};
    if (toUpperAscii(node.text) == "IS NOT DISTINCT FROM")
      return RexEqualityPair{node.args[0], node.args[1], true};
  }
  return std::nullopt;
}

std::optional<RexNullTestInfo> rexExtractNullTest(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if ((node.kind == RexKind::IsNull || node.kind == RexKind::IsNotNull) &&
      node.args.size() == 1) {
    return RexNullTestInfo{node.args[0], node.kind == RexKind::IsNull, false};
  }
  return std::nullopt;
}

bool rexHasSideEffects(const LogicalPlan &plan, RexId id, std::size_t maxDepth) {
  return rexHasSideEffectsImpl(plan, id, 0, maxDepth);
}

std::optional<std::size_t> rexOutputColumnOrdinal(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto &node = plan.rex.get(id);
  if (node.kind != RexKind::ModelRef)
    return node.outputColumn;
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->outputColumn;
  return std::nullopt;
}

std::string rexCallUpperName(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {};
  const auto &node = plan.rex.get(id);
  if (node.kind == RexKind::Call)
    return toUpperAscii(node.text);
  if (node.kind != RexKind::ModelRef)
    return {};
  const auto *e = rexTryModelExpr(plan, id);
  if (!e || e->kind != compiler::ModelExprKind::Call || e->name.size() != 1)
    return {};
  return toUpperAscii(e->name.back());
}

std::pair<compiler::QueryId, compiler::ExprId> rexProvenance(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {0, 0};
  return {rexQueryId(plan, id), rexExprId(plan, id)};
}

bool rexHasProvenance(const LogicalPlan &plan, RexId id) {
  return rexProvenance(plan, id).first != 0;
}

bool rexBelongsToQuery(const LogicalPlan &plan, RexId id, compiler::QueryId qid) {
  return qid != 0 && rexProvenance(plan, id).first == qid;
}

bool rexIsPure(const LogicalPlan &plan, RexId id) {
  return id != 0 && id < plan.rex.nodes.size() &&
         !rexHasProvenance(plan, id) && !plan.rex.containsModelRef(id);
}

std::string rexFormatProvenanceJson(const LogicalPlan &plan, RexId id) {
  const auto [qid, eid] = rexProvenance(plan, id);
  return "{\"query\":" + std::to_string(qid) + ",\"expression\":" + std::to_string(eid) + "}";
}

std::optional<RexBindingInfo> rexBindingInfo(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  if (const auto *e = rexTryModelExpr(plan, id)) {
    if (!e->binding)
      return std::nullopt;
    RexBindingInfo info;
    info.scope = e->binding->scope;
    info.table = e->binding->table;
    info.column = e->binding->column;
    info.localSymbol = e->localSymbol != 0;
    info.hasCoalescedBindings = !e->extraOrEmpty().coalescedBindings.empty();
    info.outputColumn = e->outputColumn;
    info.resolved = (e->kind == compiler::ModelExprKind::Name && !info.localSymbol &&
                     !info.hasCoalescedBindings && !info.outputColumn);
    return info;
  }
  return std::nullopt;
}

std::optional<RexCallSummary> rexCallSummary(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  if (const auto *e = rexTryModelExpr(plan, id)) {
    if (e->kind != compiler::ModelExprKind::Call && e->kind != compiler::ModelExprKind::Window)
      return std::nullopt;
    RexCallSummary sum;
    sum.name = e->name;
    sum.nameQuoted = e->nameQuoted;
    if (!e->name.empty())
      sum.upperName = toUpperAscii(e->name.back());
    sum.argCount = e->operands.size();
    sum.distinct = e->distinct;
    sum.isWindow = e->extraOrEmpty().window.has_value() || e->kind == compiler::ModelExprKind::Window ||
                   e->routineKind == compiler::RoutineKind::Window;
    sum.hasWithinGroup = static_cast<bool>(e->extraOrEmpty().withinGroup);
    sum.routineResolved = e->routineResolved;
    sum.routineSchema = e->extraOrEmpty().routineSchema;
    sum.routineKind = e->routineKind;
    sum.routineVolatility = e->routineVolatility;
    sum.hasSubquery = e->query != 0;
    sum.isAggregate = e->routineKind == compiler::RoutineKind::Aggregate ||
                      (e->name.size() == 1 && isKnownAggregateName(sum.upperName));
    return sum;
  }
  const auto &node = plan.rex.get(id);
  if (node.kind != RexKind::Call)
    return std::nullopt;
  RexCallSummary sum;
  sum.upperName = toUpperAscii(node.text);
  sum.name = {node.text};
  sum.argCount = node.args.size();
  sum.distinct = node.distinct;
  sum.isAggregate = node.isAggregateCall || isKnownAggregateName(sum.upperName);
  sum.isWindow = node.isWindowCall;
  sum.hasSubquery = node.hasSubquery;
  return sum;
}

std::optional<compiler::WindowSpec> rexWindowSpec(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return std::nullopt;
  const auto *e = rexTryModelExpr(plan, id);
  if (!e || !e->extraOrEmpty().window)
    return std::nullopt;
  return *e->extraOrEmpty().window;
}

RexExprFlags rexExprFlags(const LogicalPlan &plan, RexId id) {
  RexExprFlags flags;
  if (!id || id >= plan.rex.nodes.size())
    return flags;
  flags.valid = true;
  const auto &node = plan.rex.get(id);
  flags.distinct = node.distinct;
  flags.hasWindow = node.isWindowCall;
  flags.hasSubquery = node.hasSubquery;
  flags.hasOutputColumn = node.outputColumn.has_value();
  if (const auto *e = rexTryModelExpr(plan, id)) {
    const auto &ext = e->extraOrEmpty();
    flags.hasModel = true;
    flags.distinct = e->distinct;
    flags.localSymbol = e->localSymbol != 0;
    flags.hasCastType = static_cast<bool>(e->castType);
    flags.hasWindow = ext.window.has_value();
    flags.hasWithinGroup = static_cast<bool>(ext.withinGroup);
    flags.hasSubquery = e->query != 0 || e->kind == compiler::ModelExprKind::Subquery ||
                        e->kind == compiler::ModelExprKind::Exists;
    flags.unresolvedBooleanName = ext.unresolvedBooleanName;
    flags.hasCoalescedBindings = !ext.coalescedBindings.empty();
    flags.routineResolved = e->routineResolved;
    flags.hasOutputColumn = e->outputColumn.has_value();
    flags.hasBinding = e->binding.has_value();
  }
  return flags;
}

std::string rexExprOpValue(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {};
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->value;
  return plan.rex.get(id).text;
}

std::vector<compiler::ExprId> rexExprOperands(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {};
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->operands;
  return {};
}

std::vector<std::string> rexExprName(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {};
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->name;
  const auto &node = plan.rex.get(id);
  if (node.kind == RexKind::Call && !node.text.empty())
    return {node.text};
  return {};
}

std::vector<bool> rexExprNameQuoted(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return {};
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->nameQuoted;
  return {};
}

compiler::ValueType rexExprValueType(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return compiler::ValueType::Unknown;
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->type;
  return compiler::ValueType::Unknown;
}

compiler::QueryId rexExprSubqueryId(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return 0;
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->query;
  return 0;
}

compiler::FunctionVolatility rexCallVolatility(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return compiler::FunctionVolatility::Unknown;
  const auto *e = rexTryModelExpr(plan, id);
  if (!e || e->kind != compiler::ModelExprKind::Call)
    return compiler::FunctionVolatility::Unknown;
  return compiler::callVolatility(*e, plan.program.sourceDialect);
}

bool rexIsBareStar(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return false;
  const auto *e = rexTryModelExpr(plan, id);
  return e && e->kind == compiler::ModelExprKind::Star && e->name.empty();
}

bool rexIsNullLiteral(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size())
    return false;
  if (const auto *e = rexTryModelExpr(plan, id))
    return e->kind == compiler::ModelExprKind::Null;
  return plan.rex.get(id).kind == RexKind::Null;
}

bool rexIsNativeCatalogRoutine(const LogicalPlan &plan, RexId id,
                               compiler::RoutineKind expectedKind,
                               bool requireImmutable) {
  if (!id || id >= plan.rex.nodes.size())
    return false;
  const auto *e = rexTryModelExpr(plan, id);
  if (!e || e->kind != compiler::ModelExprKind::Call)
    return false;
  if (!e->routineResolved)
    return true;
  if (e->extraOrEmpty().routineSchema != "pg_catalog" || e->routineKind != expectedKind)
    return false;
  if (requireImmutable && e->routineVolatility != compiler::FunctionVolatility::Immutable)
    return false;
  return true;
}

RexId rexMakeNotNullPredicate(LogicalPlan &plan, RexId arg) {
  if (!arg || arg >= plan.rex.nodes.size())
    return 0;
  RexNode pred;
  pred.kind = RexKind::IsNotNull;
  pred.text = "IS NOT NULL";
  pred.args = {arg};
  pred.origin = rexExprOrigin(plan, arg);
  pred.typeFamily = compiler::TypeFamily::Boolean;
  pred.nullable = false;
  if (plan.rex.nodes.empty())
    plan.rex.nodes.emplace_back();
  pred.sqlType = plan.program.types.intern(
      compiler::categoryType(compiler::ValueType::Boolean, compiler::Nullability::NotNull));
  return plan.rex.intern(std::move(pred));
}

compiler::ExprId rexCloneForQuery(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId,
    const std::vector<compiler::ExprId> *overrideOperands) {
  if (!targetQuery || targetQuery > plan.program.queries.size())
    return 0;
  const auto *src = rexTryModelExpr(plan, sourceId);
  if (!src)
    return 0;
  auto &target = plan.program.queries[targetQuery - 1];
  compiler::ModelExpression copy = *src;
  if (overrideOperands)
    copy.operands = *overrideOperands;
  const auto newId = static_cast<compiler::ExprId>(target.expressions.size());
  target.expressions.push_back(std::move(copy));
  return newId;
}

compiler::ExprId rexCloneClearingDistinct(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId) {
  if (!targetQuery || targetQuery > plan.program.queries.size())
    return 0;
  const auto *src = rexTryModelExpr(plan, sourceId);
  if (!src)
    return 0;
  auto &target = plan.program.queries[targetQuery - 1];
  compiler::ModelExpression copy = *src;
  if (copy.kind == compiler::ModelExprKind::AggregateFilter && !copy.operands.empty()) {
    const auto [srcQid, unusedEid] = rexProvenance(plan, sourceId);
    (void)unusedEid;
    if (!srcQid || srcQid > plan.program.queries.size())
      return 0;
    const auto &srcQuery = plan.program.queries[srcQid - 1];
    const auto innerId = copy.operands.front();
    if (!innerId || innerId >= srcQuery.expressions.size())
      return 0;
    compiler::ModelExpression inner = srcQuery.expressions[innerId];
    inner.distinct = false;
    const auto newInnerId = static_cast<compiler::ExprId>(target.expressions.size());
    target.expressions.push_back(std::move(inner));
    copy.operands.front() = newInnerId;
  } else {
    copy.distinct = false;
  }
  const auto newId = static_cast<compiler::ExprId>(target.expressions.size());
  target.expressions.push_back(std::move(copy));
  return newId;
}

compiler::ExprId rexCloneAsIntLiteral(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceLiteral,
    std::string value, compiler::TypeId sqlType) {
  if (!targetQuery || targetQuery > plan.program.queries.size())
    return 0;
  const auto *src = rexTryModelExpr(plan, sourceLiteral);
  if (!src)
    return 0;
  auto &target = plan.program.queries[targetQuery - 1];
  compiler::ModelExpression copy = *src;
  copy.type = compiler::ValueType::Integer;
  copy.value = std::move(value);
  copy.sqlType = sqlType;
  const auto newId = static_cast<compiler::ExprId>(target.expressions.size());
  target.expressions.push_back(std::move(copy));
  return newId;
}

compiler::ExprId rexCloneRebinding(
    LogicalPlan &plan, compiler::QueryId targetQuery, RexId sourceId,
    const std::function<std::optional<compiler::ExprId>(RexId)> &remapLeaf,
    std::size_t maxNodes, std::size_t depth) {
  if (!targetQuery || targetQuery > plan.program.queries.size() || depth > 48)
    return 0;
  const auto *src = rexTryModelExpr(plan, sourceId);
  if (!src)
    return 0;
  if (remapLeaf) {
    if (const auto mapped = remapLeaf(sourceId))
      return *mapped;
  }
  compiler::ModelExpression copy = *src;
  const auto [srcQid, unusedEid] = rexProvenance(plan, sourceId);
  (void)unusedEid;
  if (!srcQid || srcQid > plan.program.queries.size())
    return 0;
  for (auto &child : copy.operands) {
    const RexId childRef = rexForModelExpr(plan, srcQid, child);
    const auto mappedChild = rexCloneRebinding(plan, targetQuery, childRef, remapLeaf, maxNodes, depth + 1);
    if (!mappedChild)
      return 0;
    child = mappedChild;
  }
  auto &target = plan.program.queries[targetQuery - 1];
  if (maxNodes && target.expressions.size() >= maxNodes)
    return 0;
  const auto newId = static_cast<compiler::ExprId>(target.expressions.size());
  target.expressions.push_back(std::move(copy));
  return newId;
}

} // namespace quesail::sql::optimizer
