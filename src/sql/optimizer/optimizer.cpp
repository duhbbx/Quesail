#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/null_comparison.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <tuple>
namespace quesail::sql::optimizer {
std::optional<TableStatistics>
MemoryStatistics::table(const compiler::NameResolutionContext &context,
                        const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 3)
    return {};
  auto database = context.database, schema = context.schema;
  if (name.size() == 3) {
    database = name[0];
    schema = name[1];
  } else if (name.size() == 2) {
    if (optimizerDialectPolicy({context.dialect, compiler::SqlExtension::None}).usesDatabaseAsTwoPartQualifier)
      database = name[0];
    else
      schema = name[0];
  }
  if (optimizerDialectPolicy({context.dialect, compiler::SqlExtension::None}).usesDatabaseAsTwoPartQualifier &&
      schema.empty())
    schema = database;
  for (const auto &t : tables)
    if (t.database == database && t.schema == schema && t.name == name.back())
      return t;
  return {};
}
double Cost::score(const CostWeights &weights) const {
  const auto score =
      cpu * weights.cpu + io * weights.io + memory * weights.memory;
  return std::isfinite(score) ? std::min(1e100, score) : 1e100;
}
void PlannerContext::charge(std::size_t bytes) {
  // Conservative accounting includes vector capacity and associative-node
  // overhead.
  if (bytes > (options.maxBytes - result.accountedBytes) / 2)
    throw PlannerBudget{};
  result.accountedBytes += bytes * 2;
}
void PlannerContext::chargeNode(const RelNode &n) {
  if (n.outputs.size() > 4096 || n.rexPredicates.size() > 4096 ||
      n.rexKeys.size() > 4096 || n.integerWidenings.size() > 4096 ||
      n.valueTypes.size()>4096 || n.nonNullWindowSums.size()>4096)
    throw PlannerBudget{};
  std::size_t bytes =
      sizeof(n) + n.inputs.size() * sizeof(RelId) +
      (n.rexPredicates.size() + n.rexKeys.size() + n.nonNullWindowSums.size()) * sizeof(RexId) +
      n.outputs.size() * sizeof(ColumnRef) + n.integerWidenings.size() * sizeof(IntegerWidening) +
      n.valueTypes.size()*sizeof(compiler::TypeId);
  if (n.rexGroupingSets.size() > 256) throw PlannerBudget{};
  std::size_t refs=0;
  for (const auto &rset : n.rexGroupingSets) {
    if (rset.size() > 8192 - refs) throw PlannerBudget{};
    refs += rset.size(); bytes += sizeof(rset) + rset.size() * sizeof(RexId);
  }
  if (n.windowGroups.size()>256) throw PlannerBudget{};
  for (const auto &window:n.windowGroups) {
    if (window.functions.size()>8192-refs) throw PlannerBudget{};
    refs+=window.functions.size();
    bytes+=sizeof(window)+window.functions.size()*sizeof(RexId);
  }
  for (const auto &column : n.outputs)
    bytes += column.name.size();
  for (const auto &nulls : n.nullOrdering)
    bytes += sizeof(nulls) + nulls.size();
  charge(bytes);
}
void PlannerContext::stop() const {
  if (options.shouldStop && options.shouldStop())
    throw PlannerStopped{};
  if (std::chrono::steady_clock::now() >= deadline)
    throw PlannerBudget{};
}
void PlannerContext::fail(compiler::SourceRange origin,
                          const std::string &message) const {
  throw PlannerFailure{
      {compiler::DiagnosticCode::UnsupportedSyntax, origin, message}};
}
namespace {
constexpr std::string_view arrayWhitespace=" \t\n\r\f\v";
void skipArrayWhitespace(std::string_view &text) {
  const auto first=text.find_first_not_of(arrayWhitespace);
  text.remove_prefix(std::min(first,text.size()));
}
bool takeArrayToken(std::string_view &text,char token) {
  skipArrayWhitespace(text);
  if (text.empty() || text.front()!=token) return false;
  text.remove_prefix(1);
  return true;
}
std::optional<std::int64_t> arrayInteger(std::string_view &text) {
  skipArrayWhitespace(text);
  if (!text.empty() && text.front()=='+') {
    text.remove_prefix(1);
    if (text.empty() || text.front()<'0' || text.front()>'9') return {};
  }
  if (text.empty()) return {};
  std::int64_t value=0;
  const auto result=std::from_chars(text.data(),text.data()+text.size(),value);
  if (result.ec!=std::errc{}) return {};
  text.remove_prefix(static_cast<std::size_t>(result.ptr-text.data()));
  return value;
}
bool inArrayIntegerDomain(std::int64_t value,int bits) {
  if (bits==64) return true;
  const auto bound=std::int64_t{1}<<(bits-1);
  return value>=-bound && value<bound;
}
bool arrayNull(std::string_view text) {
  if (text.size()!=4) return false;
  constexpr std::string_view name="NULL";
  for (std::size_t i=0;i<name.size();++i)
    if (text[i]!=name[i] && text[i]!=name[i]+('a'-'A')) return false;
  return true;
}
const compiler::ModelExpression &exprAt(const LogicalPlan &plan,
                                        compiler::QueryId qid,
                                        compiler::ExprId eid) {
  const auto &q = modelQuery(plan, qid);
  if (!eid || eid >= q.expressions.size())
    throw std::out_of_range("invalid optimizer expression reference");
  return q.expressions[eid];
}
std::optional<std::int64_t> exactModelInteger(const LogicalPlan &plan,
                                              compiler::QueryId qid,
                                              compiler::ExprId eid) {
  using compiler::ModelExprKind;
  const auto &expression = exprAt(plan, qid, eid);
  const auto *number = &expression;
  bool negative = false;
  if (expression.kind == ModelExprKind::Unary && expression.operands.size() == 1 &&
      (expression.value == "+" || expression.value == "-")) {
    negative = expression.value == "-";
    number = &exprAt(plan, qid, expression.operands.front());
  }
  if (number->kind != ModelExprKind::Number || number->value.empty() || number->value.size() > 32 ||
      number->value.find_first_not_of("0123456789") != std::string::npos)
    return {};
  std::uint64_t magnitude = 0;
  const auto end = number->value.data() + number->value.size();
  const auto converted = std::from_chars(number->value.data(), end, magnitude);
  if (converted.ec != std::errc{} || converted.ptr != end) return {};
  if (negative && magnitude == std::uint64_t(INT64_MAX) + 1) return INT64_MIN;
  if (magnitude > std::uint64_t(INT64_MAX)) return {};
  return negative ? -static_cast<std::int64_t>(magnitude) : static_cast<std::int64_t>(magnitude);
}
std::optional<ColumnRef> scopedBoundModelColumn(const LogicalPlan &plan,
                                                compiler::QueryId qid,
                                                compiler::ExprId eid,
                                                compiler::QueryId scope) {
  const auto &expression = exprAt(plan, qid, eid);
  if (expression.kind != compiler::ModelExprKind::Name || expression.localSymbol ||
      expression.outputColumn || !expression.binding ||
      !expression.extraOrEmpty().coalescedBindings.empty() ||
      expression.binding->scope != scope)
    return {};
  const auto &query = modelQuery(plan, scope);
  const auto &binding = *expression.binding;
  if (binding.table >= query.tables.size()) return {};
  const auto &definition = query.tables[binding.table].definition;
  if (!definition || binding.column >= definition->columns.size()) return {};
  return ColumnRef{scope, binding.table, definition->columns[binding.column].name};
}
std::optional<ColumnRef> scopedScalarModelColumn(const LogicalPlan &plan,
                                                 compiler::QueryId qid,
                                                 compiler::ExprId eid,
                                                 compiler::QueryId scope) {
  using compiler::TypeFamily;
  const auto &type = plan.program.types.get(exprAt(plan, qid, eid).sqlType);
  if (type.family == TypeFamily::Unknown || type.family == TypeFamily::Null ||
      type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty())
    return {};
  return scopedBoundModelColumn(plan, qid, eid, scope);
}
std::optional<ColumnRef> boundScalarModelColumn(const LogicalPlan &plan,
                                                compiler::QueryId qid,
                                                compiler::ExprId eid) {
  return scopedScalarModelColumn(plan, qid, eid, qid);
}
bool sameModelIntegerType(const LogicalPlan &plan, compiler::QueryId lq, compiler::ExprId le,
                          compiler::QueryId rq, compiler::ExprId re) {
  const auto &leftType = plan.program.types.get(exprAt(plan, lq, le).sqlType);
  const auto &rightType = plan.program.types.get(exprAt(plan, rq, re).sqlType);
  using compiler::TypeFamily;
  return leftType.family == TypeFamily::Integer && rightType.family == TypeFamily::Integer &&
         leftType.bits && leftType.bits == rightType.bits && leftType.unsignedInteger &&
         leftType.unsignedInteger == rightType.unsignedInteger &&
         leftType.flavor == rightType.flavor;
}
struct ModelPair {
  compiler::QueryId query = 0;
  compiler::ExprId left = 0, right = 0;
};
struct ModelNullTest {
  compiler::QueryId query = 0;
  compiler::ExprId expr = 0;
  bool testsNull = false;
  bool alwaysNull = false;
};
} // namespace
IntegerArrayLiteral postgresIntegerArrayLiteral(const LogicalPlan &plan,RexId reference,
      std::size_t maxElements,const std::function<void(std::size_t)> &chargeWork) {
  using namespace compiler;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) return {};
  const auto prov = rexProvenance(plan, reference);
  const auto qid = prov.first;
  const auto eid = prov.second;
  if (!qid) return {};
  const auto &root = exprAt(plan, qid, eid);
  const bool cast=root.kind==ModelExprKind::Cast && root.operands.size()==1;
  auto type=plan.program.types.get(root.sqlType);
  if ((!cast && root.kind!=ModelExprKind::ArrayConstructor) || type.arrayDimensions<1) return {};
  type.arrayDimensions=0;
  const auto bits=signedIntegerBits(type);
  if (!bits) return {};
  const auto &argument=cast?exprAt(plan,qid,root.operands.front()):root;
  if (argument.kind==ModelExprKind::ArrayConstructor) {
    IntegerArrayLiteral literal{IntegerArrayStatus::Ready,{}};
    const auto append=[&](const ModelExpression &element) {
      if (literal.elements.size()==maxElements) {
        literal.status=IntegerArrayStatus::ResourceLimit;
        return false;
      }
      if (element.kind==ModelExprKind::Null) {
        literal.elements.push_back({});
        return true;
      }
      const auto *number=&element;
      if (element.kind==ModelExprKind::Unary && element.operands.size()==1 &&
          (element.value=="+" || element.value=="-"))
        number=&exprAt(plan,qid,element.operands.front());
      if (number->kind!=ModelExprKind::Number || number->value.size()>32 ||
          number->value.find_first_not_of("0123456789")!=std::string::npos) return false;
      const auto signedValue=number==&element?number->value:element.value+number->value;
      std::string_view digits=signedValue;
      const auto value=arrayInteger(digits);
      if (!value || !digits.empty() || !inArrayIntegerDomain(*value,*bits)) return false;
      literal.elements.push_back(*value);
      return true;
    };
    using Shape=std::vector<std::size_t>;
    std::size_t visited=0;
    const auto flatten=[&](const auto &self,const ModelExpression &array,unsigned depth)->std::optional<Shape> {
      if (depth>=postgresArrayMaxDimensions || array.query) return {};
      if (++visited>8192) {
        literal.status=IntegerArrayStatus::ResourceLimit;
        return {};
      }
      if (chargeWork) chargeWork(1);
      if (array.operands.empty()) return Shape{0};
      const auto &first=exprAt(plan,qid,array.operands.front());
      const bool nested=first.kind==ModelExprKind::ArrayConstructor;
      std::optional<Shape> extent;
      for (const auto id:array.operands) {
        const auto &element=exprAt(plan,qid,id);
        if (chargeWork) chargeWork(1);
        if ((element.kind==ModelExprKind::ArrayConstructor)!=nested) return {};
        if (nested) {
          auto shape=self(self,element,depth+1);
          if (!shape || (extent && *shape!=*extent)) return {};
          if (!extent) extent=std::move(shape);
        } else if (!append(element)) return {};
      }
      if (extent && *extent==Shape{0}) return extent;
      Shape result{array.operands.size()};
      if (extent) result.insert(result.end(),extent->begin(),extent->end());
      return result;
    };
    const auto shape=flatten(flatten,argument,0);
    if (!shape)
      return {literal.status==IntegerArrayStatus::ResourceLimit?literal.status:IntegerArrayStatus::Unsupported,{}};
    if (!literal.elements.empty())
      for (const auto size:*shape) literal.dimensions.push_back({1,size});
    return literal;
  }
  if (argument.kind==ModelExprKind::Null) return {IntegerArrayStatus::Ready,{},{},true};
  if (argument.kind!=ModelExprKind::String) return {};
  std::string_view text=argument.value;
  if (text.size()>64*1024) return {IntegerArrayStatus::ResourceLimit,{}};
  if (chargeWork) chargeWork(text.size()+1);
  std::optional<std::size_t> extent;
  std::int32_t lower=1;
  if (takeArrayToken(text,'[')) {
    const auto low=arrayInteger(text);
    if (!low || !inArrayIntegerDomain(*low,32) || !takeArrayToken(text,':')) return {};
    const auto high=arrayInteger(text);
    if (!high || !inArrayIntegerDomain(*high,32) || *high<*low ||
        !takeArrayToken(text,']') || !takeArrayToken(text,'=')) return {};
    const auto count=static_cast<std::uint64_t>(*high-*low)+1;
    if (count>maxElements) return {IntegerArrayStatus::ResourceLimit,{}};
    extent=static_cast<std::size_t>(count);
    lower=static_cast<std::int32_t>(*low);
  }
  if (!takeArrayToken(text,'{')) return {};
  IntegerArrayLiteral literal{IntegerArrayStatus::Ready,{}};
  if (!takeArrayToken(text,'}')) {
    do {
      skipArrayWhitespace(text);
      if (chargeWork) chargeWork(1);
      if (literal.elements.size()==maxElements) return {IntegerArrayStatus::ResourceLimit,{}};
      const bool quoted=takeArrayToken(text,'"');
      const auto end=quoted?text.find('"'):text.find_first_of(",}");
      if (end==std::string_view::npos) return {};
      auto element=text.substr(0,end);
      const auto last=element.find_last_not_of(arrayWhitespace);
      if (last==std::string_view::npos) return {};
      element=element.substr(0,last+1);
      text.remove_prefix(end+static_cast<std::size_t>(quoted));
      if (!quoted && arrayNull(element)) literal.elements.push_back({});
      else {
        const auto value=arrayInteger(element);
        if (!value || !element.empty() || !inArrayIntegerDomain(*value,*bits)) return {};
        literal.elements.push_back(*value);
      }
    } while (takeArrayToken(text,','));
    if (!takeArrayToken(text,'}')) return {};
  }
  skipArrayWhitespace(text);
  if (!text.empty() || (extent && *extent!=literal.elements.size())) return {};
  if (!literal.elements.empty()) literal.dimensions.push_back({lower,literal.elements.size()});
  return literal;
}
std::optional<ArrayQueryInput> postgresIntegerArrayQuery(const LogicalPlan &plan,const RelNode &node) {
  using namespace compiler;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || node.kind!=RelKind::Unnest ||
      node.rexKeys.size()!=1 || node.inputs.size()!=2) return {};
  const auto ref=node.rexKeys.front();
  const auto [qid, eid] = rexProvenance(plan, ref); if (!qid) return {};
  const auto &value = exprAt(plan, qid, eid);
  if (value.kind!=ModelExprKind::ArrayConstructor || !value.query) return {};
  const auto &dependency=plan.nodes.at(node.inputs.back());
  if (dependency.kind!=RelKind::Subquery || !dependency.scalar || dependency.query!=qid ||
      dependency.inputs.size()!=1) return {};
  const auto root=dependency.inputs.front();
  const auto &input=plan.nodes.at(root);
  if (input.query!=value.query || input.outputs.size()!=1) return {};
  const auto &query=modelQuery(plan,value.query);
  if (query.projections.size()!=1 ||
      !signedIntegerBits(plan.program.types.get(query.expressions.at(query.projections.front().expression).sqlType)))
    return {};
  return ArrayQueryInput{root,dependency.correlated};
}
std::optional<std::uint64_t> integerSeriesCount(std::int64_t start,std::int64_t stop,std::int64_t step) {
  if (!step) return {};
  if ((step>0 && start>stop) || (step<0 && start<stop)) return 0;
  const auto distance=step>0?std::uint64_t(stop)-std::uint64_t(start):std::uint64_t(start)-std::uint64_t(stop);
  // Unsigned subtraction handles the full distance between signed extremes
  // and the magnitude of INT64_MIN without overflowing signed arithmetic.
  const auto stride=step>0?std::uint64_t(step):0-std::uint64_t(step);
  const auto intervals=distance/stride;
  if (intervals==UINT64_MAX) return {};
  return intervals+1;
}
std::optional<std::uint64_t> postgresIntegerSeriesRows(const LogicalPlan &plan,const RelNode &node) {
  using compiler::ModelExprKind;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || node.kind!=RelKind::Series ||
      node.rexKeys.size()<2 || node.rexKeys.size()>3) return {};
  std::int64_t values[]{0,0,1};
  for (std::size_t i=0;i<node.rexKeys.size();++i) {
    const auto ref=node.rexKeys[i];
    auto [qid, eid] = rexProvenance(plan, ref); if (!qid) return {};
    const auto &argument = exprAt(plan, qid, eid);
    const auto bits=signedIntegerBits(plan.program.types.get(argument.sqlType));
    const bool unwrapped=argument.kind==ModelExprKind::Cast && bits && argument.operands.size()==1;
    if (unwrapped) eid=argument.operands.front();
    if (exprAt(plan,qid,eid).kind==ModelExprKind::Null) return 0; // The native function is strict.
    const auto value=unwrapped?exactModelInteger(plan,qid,eid):exactIntegerLiteral(plan,ref);
    if (!value || !bits || !inArrayIntegerDomain(*value,*bits)) return {};
    values[i]=*value;
  }
  return integerSeriesCount(values[0],values[1],values[2]);
}
std::string_view postgresGroupingType(const compiler::SqlType &type) {
  if (const auto bits = signedIntegerBits(type))
    return *bits == 16 ? "smallint" : *bits == 32 ? "integer" : "bigint";
  if (type.family == compiler::TypeFamily::Boolean && !type.arrayDimensions &&
      !type.sqliteAffinity && type.opaqueName.empty() && type.flavor.empty())
    return "boolean";
  return {};
}
std::optional<ExtremumLookup> matchExtremumLookup(const LogicalPlan &plan, const RelNode &project) {
  using namespace compiler;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.size() != 1 || project.outputs.size() != 1)
    return {};
  const auto &query = modelQuery(plan, project.query);
  const auto &aggregate = plan.nodes.at(project.inputs.front());
  if (!query.catalogChecked || aggregate.kind != RelKind::Aggregate || aggregate.distinct ||
      aggregate.query != project.query || !aggregate.rexKeys.empty() || !aggregate.rexGroupingSets.empty() ||
      aggregate.inputs.size() != 1) return {};
  const auto scanId = aggregate.inputs.front();
  const auto &scan = plan.nodes.at(scanId);
  if (scan.kind != RelKind::Scan || !scan.table || scan.query != project.query ||
      *scan.table >= query.tables.size()) return {};
  const auto &table = query.tables[*scan.table].definition;
  if (!table || table->kind != ObjectKind::Table || !table->complete || !table->arityKnown) return {};
  const auto key = project.rexKeys.front();
  const auto [qid, keyEid] = rexProvenance(plan, key);
  if (!qid || qid != project.query) return {};
  const auto &call = exprAt(plan, qid, keyEid);
  if (call.kind != ModelExprKind::Call || call.distinct || call.extraOrEmpty().window ||
      call.operands.size() != 1 || call.name.empty()) return {};
  const auto builtin = builtinOperator(plan.program.sourceDialect, call.name, call.nameQuoted, 1);
  if (!builtin || builtin->kind != RoutineKind::Aggregate ||
      (call.routineResolved && (call.extraOrEmpty().routineSchema != "pg_catalog" ||
       call.routineKind != RoutineKind::Aggregate || call.routineVolatility != FunctionVolatility::Immutable)))
    return {};
  const auto name = uppercase(call.name.back());
  if (name != "MIN" && name != "MAX") return {};
  const auto argExpr = call.operands.front();
  const auto &value = exprAt(plan, qid, argExpr);
  const auto &inputType = plan.program.types.get(value.sqlType);
  if (!boundScalarModelColumn(plan, qid, argExpr) || !value.binding || value.binding->table != *scan.table ||
      value.binding->column >= scan.outputs.size() ||
      scan.outputs[value.binding->column].name != table->columns[value.binding->column].name ||
      table->columns[value.binding->column].postgresGenerated == PostgresGeneratedStorage::Virtual)
    return {};
  if (signedIntegerBits(inputType)) {
    if (!sameModelIntegerType(plan, qid, keyEid, qid, argExpr)) return {};
  } else if (!boundedPostgresNumeric(inputType) ||
             plan.program.types.get(call.sqlType) !=
                 resolveAggregateType(plan.program.sourceDialect, name, inputType).type) {
    return {};
  }
  return ExtremumLookup{scanId, qid, argExpr, value.binding->column, name == "MAX"};
}
bool isUnionAll(const RelNode &rel) {
  return rel.kind == RelKind::SetOperation && rel.setKind == compiler::SetKind::Union && !rel.distinct;
}

static std::optional<ModelPair> integerEqualityOperands(
    const LogicalPlan &plan, compiler::QueryId qid, compiler::ExprId eid,
    IntegerEquality comparison = IntegerEquality::SameType) {
  if (!qid || !eid) return {};
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql && !postgresOperatorsUnshadowed(plan, qid)) return {};
  const auto &condition = exprAt(plan, qid, eid);
  if (condition.kind != compiler::ModelExprKind::Binary || condition.value != "=" ||
      condition.operands.size() != 2)
    return {};
  const ModelPair keys{qid, condition.operands[0], condition.operands[1]};
  if (comparison == IntegerEquality::SameType)
    return sameModelIntegerType(plan, qid, keys.left, qid, keys.right) ? std::optional<ModelPair>(keys) : std::nullopt;
  const auto exact = [&](compiler::ExprId key) {
    return signedIntegerBits(plan.program.types.get(exprAt(plan, qid, key).sqlType)).has_value();
  };
  if (!exact(keys.left) || !exact(keys.right)) return {};
  return keys;
}
std::optional<std::pair<ColumnRef, ColumnRef>>
integerEqualityColumns(const LogicalPlan &plan, RexId ref, IntegerEquality comparison) {
  const auto [qid, eid] = rexProvenance(plan, ref); if (!qid) return {};
  const auto operands = integerEqualityOperands(plan, qid, eid, comparison);
  if (!operands) return {};
  auto a = boundScalarModelColumn(plan, qid, operands->left),
       b = boundScalarModelColumn(plan, qid, operands->right);
  if (!a || !b) return {};
  return std::make_pair(std::move(*a), std::move(*b));
}
std::optional<std::pair<ColumnRef,ColumnRef>>
integerNullSafeEqualityColumns(const LogicalPlan &plan,RexId ref) {
  const auto [qid, eid] = rexProvenance(plan, ref); if (!qid) return {};
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || !postgresOperatorsUnshadowed(plan, qid)) return {};
  const auto &condition = exprAt(plan, qid, eid);
  if (condition.kind!=compiler::ModelExprKind::Binary || condition.value!="IS NOT DISTINCT FROM" ||
      condition.operands.size()!=2) return {};
  const auto first=condition.operands[0],second=condition.operands[1];
  if (!sameModelIntegerType(plan,qid,first,qid,second)) return {};
  auto a=boundScalarModelColumn(plan,qid,first),b=boundScalarModelColumn(plan,qid,second);
  if (!a || !b) return {};
  return std::make_pair(std::move(*a),std::move(*b));
}
// Keep the source expression intact. Only use an equivalent NULL test when
// proving filter facts, never for rows, unknown types or overloaded operators.
static std::optional<ModelNullTest> scalarNullTestRef(
    const LogicalPlan &plan, compiler::QueryId qid, compiler::ExprId eid) {
  using namespace compiler;
  if (!qid || !eid) return {};
  const auto &e = exprAt(plan, qid, eid);
  if (e.kind == ModelExprKind::IsNull && e.operands.size() == 1 &&
      (e.value == "IS NULL" || e.value == "IS NOT NULL")) {
    const auto arg = e.operands.front();
    const auto &value = exprAt(plan, qid, arg);
    const bool testsNull = e.value == "IS NULL";
    if (value.kind == ModelExprKind::Call && value.name.size() == 1 && extremumName(uppercase(value.name.front())) &&
        postgresOperatorsUnshadowed(plan, qid) &&
        integerExtremum(plan.program.sourceProfile(), modelQuery(plan, qid), value, &plan.program)) {
      // NULLs do not contribute to PostgreSQL extrema. A list made of
      // exactly one repeated binding and NULLs has the column's NULL test.
      std::optional<ExprId> first;
      for (const auto id : value.operands) {
        const auto &operand = exprAt(plan, qid, id);
        if (operand.kind == ModelExprKind::Null) continue;
        if (!boundScalarModelColumn(plan, qid, id)) return {};
        if (first) {
          const auto &previous = exprAt(plan, qid, *first);
          if (previous.binding->table != operand.binding->table ||
              previous.binding->column != operand.binding->column) return {};
        } else first = id;
      }
      if (first) return ModelNullTest{qid, *first, testsNull};
    }
    if (value.kind == ModelExprKind::Call && value.name.size() == 1 && uppercase(value.name.front()) == "NULLIF" &&
        (value.nameQuoted.empty() || !value.nameQuoted.front()) && !value.routineResolved && !value.distinct &&
        !value.extraOrEmpty().window && value.operands.size() == 2 && postgresOperatorsUnshadowed(plan, qid)) {
      const auto left = value.operands[0], right = value.operands[1];
      const auto &a = exprAt(plan, qid, left), &b = exprAt(plan, qid, right);
      // Built-in signed integer equality is strict and reflexive. Require
      // the exact binding so two aliases or an outer reference cannot match.
      if (boundScalarModelColumn(plan, qid, left) && signedIntegerBits(plan.program.types.get(a.sqlType))) {
        if (b.kind == ModelExprKind::Null) return ModelNullTest{qid, left, testsNull};
        if (boundScalarModelColumn(plan, qid, right) && sameModelIntegerType(plan, qid, left, qid, right) &&
            a.binding->table == b.binding->table && a.binding->column == b.binding->column)
          return ModelNullTest{qid, left, testsNull, true};
      }
    }
    return ModelNullTest{qid, arg, testsNull};
  }
  if (e.kind != ModelExprKind::Binary || e.operands.size() != 2) return {};
  const auto comparison = nullComparison(e.value);
  if (comparison == NullComparison::None || plan.program.sourceExtension != SqlExtension::None) return {};
  const auto policy = optimizerDialectPolicy(plan.program.sourceProfile());
  if (!policy.supportsNullSafeIntegerComparison) return {};
  if (policy.isExactPostgreSql && !postgresOperatorsUnshadowed(plan, qid)) return {};
  auto column = e.operands.front(), other = e.operands.back();
  if (exprAt(plan, qid, column).kind == ModelExprKind::Null) std::swap(column, other);
  if (exprAt(plan, qid, other).kind != ModelExprKind::Null || !boundScalarModelColumn(plan, qid, column) ||
      !signedIntegerBits(plan.program.types.get(exprAt(plan, qid, column).sqlType))) return {};
  return ModelNullTest{qid, column, comparison == NullComparison::Same};
}
std::optional<ScalarNullTest> scalarNullTest(LogicalPlan &plan, RexId ref) {
  const auto [qid, eid] = rexProvenance(plan, ref);
  if (!qid) {
    const auto &rn = plan.rex.get(ref);
    if ((rn.kind == RexKind::IsNull || rn.kind == RexKind::IsNotNull) && rn.args.size() == 1)
      return ScalarNullTest{rn.args.front(), rn.kind == RexKind::IsNull};
    return {};
  }
  const auto test = scalarNullTestRef(plan, qid, eid);
  if (!test) return {};
  return ScalarNullTest{rexForModelExpr(plan, test->query, test->expr), test->testsNull, test->alwaysNull};
}
std::optional<std::vector<ColumnRef>> totalPredicateColumns(const LogicalPlan &plan,
                                                               RexId ref) {
  using compiler::Dialect;
  using compiler::ModelExprKind;
  using compiler::TypeFamily;
  const auto [qid, eid] = rexProvenance(plan, ref); if (!qid) return {};
  const auto &condition = exprAt(plan, qid, eid);
  if (condition.kind == ModelExprKind::Boolean) {
    if (condition.extraOrEmpty().unresolvedBooleanName) return {};
    return std::vector<ColumnRef>{};
  }
  if (const auto test = scalarNullTestRef(plan, qid, eid); test &&
      optimizerDialectPolicy(plan.program.sourceProfile()).supportsTotalScalarNullTest) {
    if (auto column = boundScalarModelColumn(plan, test->query, test->expr))
      return std::vector<ColumnRef>{std::move(*column)};
    return {};
  }
  if (condition.kind != ModelExprKind::Binary || condition.operands.size() != 2 ||
      (condition.value != "=" && condition.value != "<>" && condition.value != "!=" &&
       condition.value != "<" && condition.value != ">" && condition.value != "<=" && condition.value != ">="))
    return {};
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql && !postgresOperatorsUnshadowed(plan, qid)) return {};
  const auto left = condition.operands[0], right = condition.operands[1];
  auto a = boundScalarModelColumn(plan, qid, left), b = boundScalarModelColumn(plan, qid, right);
  const bool postgres = nativePostgres(plan.program.sourceProfile());
  if (a && b) {
    if (sameModelIntegerType(plan, qid, left, qid, right) || (postgres &&
        signedIntegerBits(plan.program.types.get(exprAt(plan, qid, left).sqlType)) &&
        signedIntegerBits(plan.program.types.get(exprAt(plan, qid, right).sqlType))))
      return std::vector<ColumnRef>{std::move(*a), std::move(*b)};
    return {};
  }
  if (bool(a) == bool(b)) return {};
  const auto &value = exprAt(plan, qid, a ? right : left);
  const auto &type = plan.program.types.get(exprAt(plan, qid, a ? left : right).sqlType);
  if (postgres && signedIntegerBits(type) && exactModelInteger(plan, qid, a ? right : left))
    return std::vector<ColumnRef>{a ? std::move(*a) : std::move(*b)};
  // The literal fits a signed 32-bit value. Comparing it to a native integer
  // of at least that width does not need a narrowing or textual conversion.
  if (type.family != TypeFamily::Integer || !type.bits || *type.bits < 32 ||
      !type.unsignedInteger || value.kind != ModelExprKind::Number || value.value.empty() ||
      value.value.size() > 9 || value.value.find_first_not_of("0123456789") != std::string::npos)
    return {};
  return std::vector<ColumnRef>{a ? std::move(*a) : std::move(*b)};
}
std::optional<JoinKeyPair> correlatedIntegerEqualityKey(LogicalPlan &plan, RexId ref,
                                                        compiler::QueryId outer) {
  const auto [qid, eid] = rexProvenance(plan, ref);
  if (!outer || !qid || qid == outer) return {};
  const auto operands = integerEqualityOperands(plan, qid, eid);
  if (!operands) return {};
  if (scopedScalarModelColumn(plan, qid, operands->left, outer) && boundScalarModelColumn(plan, qid, operands->right))
    return JoinKeyPair{rexForModelExpr(plan, qid, operands->left), rexForModelExpr(plan, qid, operands->right)};
  if (scopedScalarModelColumn(plan, qid, operands->right, outer) && boundScalarModelColumn(plan, qid, operands->left))
    return JoinKeyPair{rexForModelExpr(plan, qid, operands->right), rexForModelExpr(plan, qid, operands->left)};
  return {};
}
static std::optional<std::pair<ColumnRef,ColumnRef>>
boundJoinKeys(const LogicalPlan &plan,const RelNode &join,const JoinKeyPair &keys) {
  if (join.inputs.size()!=2 || join.rexPredicates.size()!=1) return {};
  const auto &outer=plan.nodes.at(join.inputs[0]);
  const auto &inner = plan.nodes.at(join.inputs[1]);
  if (!rexHasProvenance(plan, keys.left) || !rexHasProvenance(plan, keys.right)) return {};
  const auto left = rexBindingInfo(plan, keys.left), right = rexBindingInfo(plan, keys.right);
  if (!left || !right || (left->scope == right->scope && left->table == right->table))
    return {};
  auto a = scopedScalarColumn(plan, keys.left, left->scope);
  auto b = scopedScalarColumn(plan, keys.right, right->scope);
  const auto contains=[](const RelNode &input,const ColumnRef &key) {
    return std::count_if(input.outputs.begin(),input.outputs.end(),[&](const auto &field) {
      return key.query==field.query && key.table==field.table && key.name==field.name;
    })==1;
  };
  if (!a || !b || !contains(outer,*a) || !contains(inner,*b)) return {};
  return std::make_pair(std::move(*a), std::move(*b));
}
std::optional<std::pair<ColumnRef,ColumnRef>>
membershipColumns(const LogicalPlan &plan,const RelNode &join) {
  if (!join.membershipKeys || join.rexPredicates.size() != 1) return {};
  const auto &keys = *join.membershipKeys;
  if (!rexExprFlags(plan, keys.left).hasModel || !rexExprFlags(plan, keys.right).hasModel) return {};
  const auto &left = plan.program.types.get(rexExprSqlType(plan, keys.left));
  const auto &right = plan.program.types.get(rexExprSqlType(plan, keys.right));
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) {
    const auto pqid = rexProvenance(plan, join.rexPredicates.front()).first;
    if (!postgresOperatorsUnshadowed(plan, pqid ? pqid : join.query)) return {};
    const bool integer = signedIntegerBits(left) && signedIntegerBits(right);
    const bool boolean = postgresGroupingType(left) == "boolean" && postgresGroupingType(right) == "boolean";
    if (!integer && !boolean) return {};
  } else if (!signedIntegerBits(left) || !sameIntegerType(plan, keys.left, keys.right)) return {};
  return boundJoinKeys(plan, join, keys);
}
bool nullAwareAntiJoin(const LogicalPlan &plan, const RelNode &join) {
  using compiler::ModelExprKind;
  if (join.kind != RelKind::AntiJoin || join.rexPredicates.size() != 1) return false;
  const auto pred = join.rexPredicates.front();
  if (!rexExprFlags(plan, pred).hasModel) return false;
  const auto [pq, pe] = rexProvenance(plan, pred); const auto &test = exprAt(plan, pq, pe);
  return (test.kind == ModelExprKind::In && test.value == "NOT IN") ||
         (test.kind == ModelExprKind::Quantified && (test.value == "<> ALL" || test.value == "!= ALL"));
}
std::optional<std::pair<ColumnRef,ColumnRef>>
correlationColumns(const LogicalPlan &plan,const RelNode &join) {
  if (!join.correlationKeys) return {};
  const auto &keys = *join.correlationKeys;
  if (!rexExprFlags(plan, keys.left).hasModel || !sameIntegerType(plan, keys.left, keys.right) ||
      !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan, keys.left)))) return {};
  return boundJoinKeys(plan, join, keys);
}
std::vector<ColumnRef> referencedColumns(PlannerContext &c, RexId ref) {
  std::vector<ColumnRef> out;
  const auto [qid, rootEid] = rexProvenance(c.result.logical, ref);
  if (!qid) {
    std::vector<RexId> work{ref};
    std::set<RexId> seen;
    while (!work.empty()) {
      c.stop();
      const auto id = work.back();
      work.pop_back();
      if (!id || !seen.insert(id).second) continue;
      if (seen.size() > c.options.maxNodes) c.fail({}, "expression reference limit exceeded");
      const auto &rn = c.result.logical.rex.get(id);
      if (rn.column) out.push_back(*rn.column);
      work.insert(work.end(), rn.args.begin(), rn.args.end());
    }
    return out;
  }
  std::vector<compiler::ExprId> work{rootEid};
  std::set<compiler::ExprId> seen;
  const auto &q = modelQuery(c.result.logical, qid);
  while (!work.empty()) {
    c.stop();
    auto id = work.back();
    work.pop_back();
    if (!seen.insert(id).second)
      continue;
    if (seen.size() > c.options.maxNodes)
      c.fail(q.origin, "expression reference limit exceeded");
    const auto &e = exprAt(c.result.logical, q.id, id);
    if (e.kind == compiler::ModelExprKind::Name || e.outputColumn) {
      const RexId nodeRex = id == rootEid ? ref : rexForModelExpr(c.result.logical, q.id, id);
      if (auto col = resolveColumn(c.result.logical, nodeRex))
        out.push_back(*col);
    }
    work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
  return out;
}
bool movableExpression(PlannerContext &c, RexId ref) {
  const auto [qid, rootEid] = rexProvenance(c.result.logical, ref);
  if (!qid) {
    std::vector<RexId> work{ref};
    std::set<RexId> seen;
    while (!work.empty()) {
      c.stop();
      const auto id = work.back();
      work.pop_back();
      if (!id || !seen.insert(id).second) continue;
      if (seen.size() > c.options.maxNodes) return false;
      const auto &rn = c.result.logical.rex.get(id);
      switch (rn.kind) {
      case RexKind::InputRef:
        if (!rn.column) return false;
        break;
      case RexKind::Null: case RexKind::Boolean: case RexKind::Int64:
      case RexKind::Double: case RexKind::String: case RexKind::IsNull:
      case RexKind::IsNotNull: case RexKind::Not: case RexKind::And: case RexKind::Or:
        break;
      case RexKind::Binary:
        if (rn.text != "=" && rn.text != "<>" && rn.text != "!=" && rn.text != "<" &&
            rn.text != ">" && rn.text != "<=" && rn.text != ">=")
          return false;
        break;
      default:
        return false;
      }
      work.insert(work.end(), rn.args.begin(), rn.args.end());
    }
    return true;
  }
  std::vector<compiler::ExprId> work{rootEid};
  std::set<compiler::ExprId> seen;
  const auto &q = modelQuery(c.result.logical, qid);
  while (!work.empty()) {
    c.stop();
    auto id = work.back();
    work.pop_back();
    if (!seen.insert(id).second)
      continue;
    if (seen.size() > c.options.maxNodes)
      return false;
    const auto &e = exprAt(c.result.logical, q.id, id);
    if (e.localSymbol || e.query || e.extraOrEmpty().window || e.extraOrEmpty().unresolvedBooleanName)
      return false;
    switch (e.kind) {
    case compiler::ModelExprKind::Name: {
      const RexId nodeRex = id == rootEid ? ref : rexForModelExpr(c.result.logical, q.id, id);
      if (!resolveColumn(c.result.logical, nodeRex))
        return false;
      break;
    }
    case compiler::ModelExprKind::Number:
    case compiler::ModelExprKind::String:
    case compiler::ModelExprKind::Null:
    case compiler::ModelExprKind::Boolean:
      break;
    case compiler::ModelExprKind::Binary:
      if (e.value != "AND" && e.value != "OR" && e.value != "=" &&
          e.value != "<>" && e.value != "!=" && e.value != "<" &&
          e.value != ">" && e.value != "<=" && e.value != ">=")
        return false;
      break;
    case compiler::ModelExprKind::IsNull:
      break;
    case compiler::ModelExprKind::Unary:
      if (e.value != "NOT" && e.value != "IS NULL" && e.value != "IS NOT NULL")
        return false;
      break;
    default:
      return false;
    }
    work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
  return true;
}
void lowerLogical(PlannerContext &context, const compiler::ModelProgram &model) {
  const auto &options = context.options;
  context.stop();
  if (!model.polarDbHints.empty())
    context.fail(model.polarDbHints.front(), "local optimization cannot model PolarDB optimizer hints");
  if (model.queries.size() > options.maxNodes || model.roots.size() != 1)
    context.fail({}, "local optimization requires one bounded statement");
  context.charge(model.types.accountedBytes());
  for (const auto &q : model.queries) {
    for (const auto &cte:q.ctes)
      if (!cte.query || cte.query>model.queries.size() ||
          model.queries[cte.query-1].kind!=compiler::StatementKind::Select)
        context.fail(q.origin,"local planning requires read-only, bound CTEs");
    if (q.selectInto || !q.ext().oracleBulkSelectInto.empty())
      context.fail(q.origin, "procedural SELECT INTO changes local state and requires a routine plan");
    if (q.sqlServerAssignsFromSelect())
      context.fail(q.origin, "SQL Server SELECT assignments change local variables and require a native batch");
    if (q.ext().mysqlFileOutput)
      context.fail(q.ext().mysqlFileOutput->origin, "MySQL file output has external effects and requires the native server");
    if (q.ext().mysqlSelectInto)
      context.fail(q.ext().mysqlSelectInto->origin, "MySQL SELECT INTO writes variables and requires the native server");
    if (q.ext().mysqlExpressionWrites && !q.ext().mysqlExpressionWrites->empty())
      context.fail(q.ext().mysqlExpressionWrites->front().origin,
                   "MySQL user variable assignments require the native server's evaluation order");
    if (q.ext().mySqlQueryGroup)
      context.fail(q.ext().mySqlQueryGroup->origin, q.ext().mySqlQueryGroup->layeredTail
          ? "layered MySQL query tails require native ordering guarantees"
          : "grouped MySQL WITH clauses require a scope-preserving native plan");
    if (q.setOperation && q.setOperation->mySqlSharedCtes)
      context.fail(q.setOperation->origin, "shared MySQL WITH bindings require a scope-preserving native plan");
    if (q.rowNumberRange)
      context.fail(q.rowNumberRange->origin, "inclusive ROWS TO bounds require the database optimizer");
    if (q.limitUnit == compiler::RowLimitUnit::Percent)
      context.fail(q.origin, "Oracle percentage pagination requires the native query planner");
    if (q.limitWithTies && (q.kind != compiler::StatementKind::Select ||
        !q.limit || q.limit >= q.expressions.size() ||
        (q.orderBy.empty() && !optimizerDialectPolicy(model.sourceProfile()).allowsWithTiesWithoutOrderBy)))
      context.fail(q.origin, "invalid WITH TIES limit in optimizer input");
    if (q.scope.parentTables)
      context.charge(q.scope.parentTables->size() * sizeof(std::size_t));
    const auto nativeAssignment = [](const auto &assignment) {
      return assignment.sqlServerVariable || assignment.sqlServerOperation != compiler::SqlServerScalarOperator::Assign;
    };
    if (std::any_of(q.assignments.begin(), q.assignments.end(), nativeAssignment))
      context.fail(q.origin, "SQL Server variable or compound updates require the native query planner");
    if (q.groupingSets.size()>256) context.fail(q.origin,"optimizer grouping set limit exceeded");
    std::size_t groupingReferences=0;
    for (const auto &set:q.groupingSets) {
      if(set.size()>8192-groupingReferences)context.fail(q.origin,"optimizer grouping reference limit exceeded");
      groupingReferences+=set.size();
      for(auto e:set) {
        if(!e || e>=q.expressions.size() || std::find(q.groupBy.begin(),q.groupBy.end(),e)==q.groupBy.end())
          context.fail(q.origin,"invalid grouping-set expression reference");
      }
      context.charge(sizeof(set)+set.size()*sizeof(compiler::ExprId));
    }
    if (q.ext().oracleErrorLogging)
      context.fail(q.ext().oracleErrorLogging->origin, "Oracle DML error logging needs the native write planner");
    if (q.kind==compiler::StatementKind::Merge) {
      using namespace compiler;
      if (q.ext().h2MergeKeys)
        context.fail(q.origin, "H2 KEY-based MERGE requires the database optimizer");
      if (optimizerDialectPolicy(model.sourceProfile()).requiresNativeMergePlanner)
        context.fail(q.origin, "Db2 MERGE requires the database optimizer");
      if (!q.mergeOn || q.mergeOn>=q.expressions.size() || !q.targetTable ||
          *q.targetTable>=q.tables.size() || !q.sourceFrom || q.sourceFrom>=q.relations.size() ||
          q.mergeClauses.empty() || q.mergeClauses.size()>256 || q.limit || q.offset)
        context.fail(q.origin,"MERGE planning needs a bound target, source, join predicate and ordered actions without TOP");
      const auto valid=[&](ExprId ref) { return ref && ref<q.expressions.size(); };
      for (const auto &branch:q.mergeClauses) {
        context.stop();
        if (static_cast<unsigned>(branch.match)>static_cast<unsigned>(MergeMatch::NotMatchedSource) ||
            static_cast<unsigned>(branch.action)>static_cast<unsigned>(MergeAction::Nothing) ||
            (branch.condition && !valid(branch.condition)) || (branch.deleteWhere && !valid(branch.deleteWhere)) ||
            branch.assignments.size()>4096 || branch.values.size()>4096 || branch.columns.size()>4096 ||
            !std::all_of(branch.values.begin(),branch.values.end(),valid))
          context.fail(branch.origin,"invalid MERGE action in optimizer input");
        context.charge(sizeof(branch)+branch.values.size()*sizeof(ExprId));
        for (const auto &name:branch.columns) context.charge(sizeof(name)+name.size());
        for (const auto &assignment:branch.assignments) {
          if (nativeAssignment(assignment))
            context.fail(branch.origin, "SQL Server variable or compound updates require the native query planner");
          if (!valid(assignment.value) || assignment.targets.empty() || assignment.targets.size()>4096 ||
              !std::all_of(assignment.targets.begin(),assignment.targets.end(),valid))
            context.fail(branch.origin,"invalid MERGE assignment in optimizer input");
          context.charge(sizeof(assignment)+assignment.targets.size()*sizeof(ExprId));
        }
      }
    }
    if (q.ext().db2Read)
      context.fail(q.ext().db2Read->origin, "Db2 cursor and isolation clauses require the database optimizer");
    if (q.ext().db2WriteIsolation || q.context.db2SessionIsolation)
      context.fail(q.ext().db2WriteIsolation ? q.ext().db2WriteIsolation->origin : q.origin,
                   "Db2 write or session isolation requires the database optimizer");
    if (!q.rowLocks.empty())
      context.fail(q.rowLocks.front().origin, "locking reads must use the database optimizer");
    if (q.hasCompositeExpansion)
      context.fail(q.origin, "composite expansion uses the database's field and evaluation order");
    if (!q.distinctOn.empty())
      context.fail(q.origin, "DISTINCT ON requires row selection with native PostgreSQL tie-breaking");
    if (!q.ext().sqlServerQueryHints.empty())
      context.fail(q.ext().sqlServerQueryHints.front().origin, "SQL Server query hints require the server optimizer");
    if (q.ext().sqlServerOutput)
      context.fail(q.ext().sqlServerOutput->origin, "SQL Server FOR output must use the database optimizer");
    if (q.ext().teradataSample)
      context.fail(q.ext().teradataSample->origin, "Teradata sampling requires the native engine's allocation policy");
    if (q.ext().exasolSkyline)
      context.fail(q.ext().exasolSkyline->origin, "Exasol Skyline preferences require the database optimizer");
    if (q.hierarchy)
      context.fail(q.hierarchy->connectByRange, "Oracle hierarchical queries must use the database optimizer");
    for (const auto &cte : q.ctes) {
      if (cte.search) context.fail(cte.search->origin, "recursive SEARCH must use the database optimizer");
      if (cte.cycle) context.fail(cte.cycle->origin, "recursive CYCLE must use the database optimizer");
    }
    if (q.conflicts.size() > 1)
      context.fail(q.origin, "ordered SQLite UPSERT branches must use the database optimizer");
    if (q.identityOverride != compiler::IdentityOverride::None ||
        std::any_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &branch) {
          return branch.identityOverride != compiler::IdentityOverride::None;
        }))
      context.fail(q.origin, "identity overrides must use the database optimizer");
    if (q.prewhere || q.qualify || q.systemTime || q.context.cockroachHistoricalRead || q.limitBy || q.groupByAll ||
        !q.ext().clickHouseScalars.empty() || q.ext().clickHouseInterpolation || q.ext().clickHouseSettings ||
        std::any_of(q.relations.begin(), q.relations.end(), [](const auto &r) { return bool(r.clickHouseJoin); }) ||
        std::any_of(q.orderBy.begin(), q.orderBy.end(), [](const auto &item) {
          return bool(item.clickHouseFill);
        }) ||
        std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
          return table.finalRead || table.clickHouseSampling || table.clickHouseMerge || !table.partitionSelection.empty();
        }))
      context.fail(q.origin, "vendor query modifiers require the database optimizer");
    if (q.ddl || q.expressions.size() > 65536 ||
        q.tables.size() > options.maxNodes ||
        q.relations.size() > options.maxNodes ||
        q.rows.size() > options.maxNodes)
      context.fail(q.origin,
                   "statement shape exceeds local optimizer limits");
    if (q.context.localSymbols().size() > 4096 || q.context.routines.size() > 4096 ||
        q.namedWindows.size() > 1024)
      context.fail(q.origin, "optimizer scope payload exceeds limits");
    if (q.targetReference && !q.targetReference->sqlServerHints.empty())
      context.fail(q.targetReference->sqlServerHints.front().origin, "SQL Server target hints must use the database optimizer");
    for (const auto &table : q.tables) {
      if (table.spannerChangeRead)
        context.fail(table.spannerChangeRead->origin, "Spanner change streams require a native streaming query");
      if (table.hsqlDbHistory)
        context.fail(table.hsqlDbHistory->origin, "HyperSQL system-time reads require the native history storage");
      if (table.definition && table.definition->postgresForeignServer)
        context.fail(table.sourceNameOrigin, "foreign table scans require the database optimizer and wrapper capabilities");
      if (table.oracleDatabaseLink)
        context.fail(table.oracleDatabaseLink->origin, "remote relations must use the database optimizer");
      if (table.oracleSynonym != compiler::OracleSynonymResolution::None)
        context.fail(table.sourceNameOrigin, "Oracle synonym access paths must use the database optimizer");
      if (table.cockroachHints)
        context.fail(table.cockroachHints->origin, "CockroachDB 表提示需由数据库优化器处理");
      if (!table.indexHints.empty())
        context.fail(table.indexHints.front().origin, "table index hints must use the database optimizer");
      if (!table.sqlServerHints.empty())
        context.fail(table.sqlServerHints.front().origin, "SQL Server table hints must use the database optimizer");
      if (table.sqlServerFunction)
        context.fail(table.sourceNameOrigin, "SQL Server table-valued functions must use the database optimizer");
      if (table.postgresTableFunction)
        context.fail(table.sourceNameOrigin, "PostgreSQL functions in FROM must use the database optimizer");
      if (table.definition && table.definition->columns.size() > 4096)
        context.fail(q.origin, "optimizer table output exceeds 4096 columns");
      std::size_t bytes = table.alias.size();
      if (table.ordinalityColumn) {
        if (table.postgresFunction==compiler::PostgresRowFunction::None || !table.query ||
            !table.definition || table.definition->columns.size()!=2)
          context.fail(q.origin,"invalid array ordinality in optimizer input");
        bytes += table.ordinalityColumn->size();
      }
      for (const auto &part : table.name)
        bytes += sizeof(part) + part.size();
      if (table.columnAliases.size() > 4096)
        context.fail(q.origin, "optimizer derived alias limit exceeded");
      for (const auto &alias : table.columnAliases)
        bytes += sizeof(alias) + alias.size();
      context.charge(bytes);
      if (table.jsonTable) {
        const auto &json = *table.jsonTable;
        if (!json.document || json.document >= q.expressions.size() ||
            json.documentTables.size() > q.tables.size() ||
            std::any_of(json.documentTables.begin(), json.documentTables.end(),
                        [&](const auto index) { return index >= q.tables.size(); }))
          context.fail(q.origin,"invalid JSON_TABLE document scope");
        context.charge(sizeof(json)+json.path.size()+json.documentTables.size()*sizeof(std::size_t));
        using Columns=decltype(json.columns);
        std::vector<std::pair<const Columns *,std::size_t>> pending{{&json.columns,0}};
        std::size_t count=0;
        while (!pending.empty()) {
          context.stop();
          const auto [columns,depth] = pending.back();
          pending.pop_back();
          if (depth > options.maxDepth || columns->size() > 4096-count)
            context.fail(q.origin,"JSON_TABLE planner column limit exceeded");
          count += columns->size();
          for (const auto &column : *columns) {
            context.charge(sizeof(column)+column.path.size()+column.onEmpty.json.size()+
                column.onError.json.size()+(column.name?column.name->size():0)+
                compiler::typeSyntaxBytes(column.type));
            if (!column.children.empty()) pending.push_back({&column.children,depth+1});
          }
        }
      }
    }
    std::size_t references = 0;
    if (q.conflicts.size()>options.maxNodes)
      context.fail(q.origin, "UPSERT clause limit exceeded");
    for (const auto &arm : q.conflicts) {
      if (arm.columnAliases.size() > 4096 || arm.targets.size() > 4096 ||
          (arm.incomingTable && *arm.incomingTable >= q.tables.size()))
        context.fail(arm.origin, "invalid or over-budget UPSERT branch");
      context.charge(sizeof(arm) + arm.rowAlias.size() + arm.constraint.size());
      for (const auto &alias : arm.columnAliases) context.charge(sizeof(alias) + alias.size());
      for (const auto &target : arm.targets) {
        context.charge(sizeof(target));
        for (const auto &part : target.collation) context.charge(sizeof(part)+part.size());
        for (const auto &part : target.operatorClass) context.charge(sizeof(part)+part.size());
        if (target.operatorClassOptions.size() > 4096)
          context.fail(arm.origin, "operator class option limit exceeded");
        for (const auto &option : target.operatorClassOptions) {
          context.charge(sizeof(option)+option.argument.value.size());
          for (const auto &part : option.name) context.charge(sizeof(part)+part.size());
        }
      }
    }
    if (q.transaction && q.transaction->name)
      context.charge(q.transaction->name->size());
    if (q.prepared) {
      if (q.prepared->arguments.size()>4096)
        context.fail(q.origin,"optimizer prepared argument limit exceeded");
      context.charge(q.prepared->name.size()+q.prepared->arguments.size()*sizeof(compiler::ExprId));
    }
    for (const auto &row : q.rows) {
      if (row.size() > 65536 || references > 65536 - row.size())
        context.fail(q.origin, "optimizer VALUES reference limit exceeded");
      references += row.size();
      context.charge(sizeof(row) + row.size() * sizeof(compiler::ExprId));
    }
    for (const auto &local : q.context.localSymbols()) {
      std::size_t bytes = sizeof(local);
      for (const auto &part : local.name)
        bytes += sizeof(part) + part.size();
      context.charge(bytes);
    }
    for (const auto &routine : q.context.routines)
      context.charge(sizeof(routine) + routine.database.size() +
                     routine.schema.size() + routine.name.size());
    context.charge(q.projections.size() * sizeof(compiler::ModelProjection) +
                   q.orderBy.size() * sizeof(compiler::OrderItem) +
                   q.groupBy.size() * sizeof(compiler::ExprId));
    context.charge(sizeof(q) +
                   q.expressions.size() * sizeof(compiler::ModelExpression) +
                   q.tables.size() * sizeof(compiler::ModelTable) +
                   q.relations.size() * sizeof(compiler::ModelRelation));
    if (q.ext().outputInto) {
      const auto &output=*q.ext().outputInto;
      context.charge(output.tableVariable.size()+
          output.projections.size()*sizeof(compiler::ModelProjection)+
          (output.table.size()+output.columns.size())*sizeof(std::string));
      for (const auto &piece:output.table) context.charge(piece.size());
      for (const auto &column:output.columns) context.charge(column.size());
      for (const auto &projection:output.projections) context.charge(projection.alias.size());
    }
    for (const auto &e : q.expressions) {
      if (e.sqlServerOrEmpty().jsonClause)
        context.fail(e.origin, "JSON function clauses require native SQL Server evaluation");
      if (e.kind == compiler::ModelExprKind::Db2OrderOf)
        context.fail(e.origin, "Db2 inherited sort keys require native planning");
      if (e.kind == compiler::ModelExprKind::OracleRemoteCall)
        context.fail(e.origin, "Oracle remote calls require a native database link session");
      if (e.kind == compiler::ModelExprKind::SequenceValue || e.kind == compiler::ModelExprKind::OracleSequenceValue)
        context.fail(e.origin, "sequence values depend on native evaluation order and session state");
      if (e.kind == compiler::ModelExprKind::Name && (e.value == "ORACLE_ROWID" || e.value == "ORACLE_ROWNUM"))
        context.fail(e.origin, "Oracle pseudocolumns require native row semantics");
      if (e.oracleOrEmpty().listAgg) context.fail(e.origin, "Oracle LISTAGG must use the database optimizer");
      if (e.mysqlOrEmpty().groupConcat)
        context.fail(e.origin, e.mysqlOrEmpty().groupConcat->jsonArray ? "MariaDB JSON_ARRAYAGG must use the database optimizer"
                                                            : "GROUP_CONCAT must use the database optimizer");
      if (e.kind == compiler::ModelExprKind::Db2SpecialRegister)
        context.fail(e.origin, "Db2 special registers must use the database's current session");
      if (e.extraOrEmpty().aggregateInputOrder)
        context.fail(e.origin, "aggregate ORDER BY must use the database optimizer");
      if (e.kind == compiler::ModelExprKind::NamedArgument || e.kind == compiler::ModelExprKind::OutputArgument)
        context.fail(e.origin, "named and output routine arguments must use the database optimizer");
      if (e.kind == compiler::ModelExprKind::BinaryLiteral)
        context.fail(e.origin, "binary literals require native type and encoding semantics");
      if (e.dialectOrEmpty().firebirdLiteralCharset)
        context.fail(e.dialectOrEmpty().firebirdLiteralCharset->origin, "Firebird character-set literals require native encoding semantics");
      std::size_t bytes =
          e.value.size() + e.extraOrEmpty().routineSchema.size() + e.operands.size() * sizeof(compiler::ExprId);
      for (const auto &name : e.name)
        bytes += sizeof(std::string) + name.size();
      if (e.extraOrEmpty().windowNullTreatment && (e.kind != compiler::ModelExprKind::Window || !e.extraOrEmpty().window ||
           e.operands.empty() || compiler::windowNullTreatmentName(e.extraOrEmpty().windowNullTreatment->mode).empty()))
        context.fail(e.origin, "invalid window NULL treatment in optimizer input");
      if (e.extraOrEmpty().windowValuePosition && (e.kind != compiler::ModelExprKind::Window || !e.extraOrEmpty().window ||
           e.operands.empty() || compiler::windowValuePositionName(e.extraOrEmpty().windowValuePosition->direction).empty()))
        context.fail(e.origin, "invalid NTH_VALUE position in optimizer input");
      if(e.extraOrEmpty().window) {
        const auto &window=*e.extraOrEmpty().window;
        if(window.ordering.size()>4096 || window.partitions>4096 ||
           static_cast<unsigned>(window.exclusion)>static_cast<unsigned>(compiler::WindowExclusion::Ties))
          context.fail(e.origin,"invalid or over-budget window specification in optimizer input");
        bytes+=sizeof(compiler::WindowSpec)+window.frameUnit.size()+window.ordering.size()*sizeof(compiler::WindowOrdering);
        for(const auto &order:window.ordering)bytes+=order.nulls.size();
      }
      if(e.interval)bytes+=sizeof(compiler::IntervalSpec);
      if(e.extraOrEmpty().withinGroup)bytes+=sizeof(compiler::WindowOrdering)+e.extraOrEmpty().withinGroup->nulls.size();
      if(e.castType)bytes+=compiler::typeSyntaxBytes(*e.castType);
      context.charge(bytes);
    }
  }
  context.result.logical.program = model;
  buildLogical(context);
}
void lowerFilterPredicatesToRex(LogicalPlan &plan, std::size_t maxNodes,
                                bool simplify) {
  lowerAllRelExpressionsToRex(plan, maxNodes, false);
  if (!simplify) return;
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    auto &node = plan.nodes[i];
    if (node.kind != RelKind::Filter || node.rexPredicates.empty() || node.inputs.size() != 1)
      continue;
    if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql &&
        !postgresOperatorsUnshadowed(plan, node.query))
      continue;
    const auto &childNode = plan.nodes[node.inputs.front()];
    const auto &inputOutputs = childNode.outputs;
    RexSimplifyContext rexCtx;
    rexCtx.unknownAsFalse = true;
    rexCtx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
    rexCtx.inputTypes.resize(inputOutputs.size(), compiler::TypeFamily::Unknown);
    if (childNode.kind == RelKind::Scan && childNode.table &&
        childNode.query > 0 && childNode.query <= plan.program.queries.size()) {
      const auto &q = modelQuery(plan, childNode.query);
      if (*childNode.table < q.tables.size() && q.tables[*childNode.table].definition) {
        const auto &cols = q.tables[*childNode.table].definition->columns;
        rexCtx.nonNullInputs.resize(inputOutputs.size(), false);
        for (std::size_t cIdx = 0; cIdx < inputOutputs.size(); ++cIdx) {
          for (const auto &col : cols) {
            if (col.name == inputOutputs[cIdx].name) {
              rexCtx.nonNullInputs[cIdx] = col.nonNullKnown;
              if (col.sqlType && col.sqlType->family != compiler::TypeFamily::Unknown)
                rexCtx.inputTypes[cIdx] = col.sqlType->family;
              else if (col.type == compiler::ValueType::Integer)
                rexCtx.inputTypes[cIdx] = compiler::TypeFamily::Integer;
              break;
            }
          }
        }
      }
    }
    const bool allPure = std::all_of(node.rexPredicates.begin(), node.rexPredicates.end(),
        [&](RexId rid) { return rid && !plan.rex.containsModelRef(rid); });
    if (allPure && node.rexPredicates.size() > 1) {
      RexNode combined; combined.kind = RexKind::And; combined.args = node.rexPredicates;
      const RexId s = plan.rex.simplify(plan.rex.add(std::move(combined)), rexCtx);
      if (s) node.rexPredicates = {s};
    } else {
      for (RexId &rid : node.rexPredicates) {
        if (!rid || plan.rex.containsModelRef(rid)) continue;
        const RexId s = plan.rex.simplify(rid, rexCtx);
        if (s && s != rid && !plan.rex.structurallyEqual(s, rid)) rid = s;
      }
    }
  }
}

LogicalPlan buildLogicalPlan(const compiler::ModelProgram &model,
                             PlannerOptions options) {
  OptimizationResult tmp;
  tmp.logical.program = model;
  tmp.logical.nodes.emplace_back();
  options.maxNodes = std::max<std::size_t>(1, std::min<std::size_t>(16384, options.maxNodes));
  options.maxDepth = std::max<std::size_t>(1, std::min<std::size_t>(128, options.maxDepth));
  options.maxBytes = std::clamp<std::size_t>(options.maxBytes, 65536, 256 * 1024 * 1024);
  options.maxTimeMs = std::clamp<std::size_t>(options.maxTimeMs, 1, 10000);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(options.maxTimeMs);
  PlannerContext context{tmp, nullptr, options, deadline};
  try {
    buildLogical(context);
    lowerFilterPredicatesToRex(tmp.logical, 32768);
  } catch (...) {
    return LogicalPlan{};
  }
  return std::move(tmp.logical);
}
OptimizationResult optimize(const compiler::ModelProgram &model,
                            const StatisticsProvider *statistics,
                            PlannerOptions options) {
  OptimizationResult result;
  const auto began = std::chrono::steady_clock::now();
  try {
    if (!std::isfinite(options.assumedRows) || options.assumedRows < 0 ||
        options.assumedRows > 1e15 || !std::isfinite(options.assumedRowBytes) ||
        options.assumedRowBytes <= 0 || !std::isfinite(options.memoryBytes) ||
        options.memoryBytes <= 0 || !std::isfinite(options.pageBytes) ||
        options.pageBytes <= 0 || !std::isfinite(options.weights.cpu) ||
        options.weights.cpu < 0 || !std::isfinite(options.weights.io) ||
        options.weights.io < 0 || !std::isfinite(options.weights.memory) ||
        options.weights.memory < 0 ||
        options.weights.cpu + options.weights.io + options.weights.memory <= 0)
      throw std::invalid_argument("invalid local cost model options");
    options.maxGroups = std::max<std::size_t>(
        1, std::min<std::size_t>(8192, options.maxGroups));
    options.maxExpressions = std::max<std::size_t>(
        1, std::min<std::size_t>(32768, options.maxExpressions));
    options.maxNodes = std::max<std::size_t>(
        1, std::min<std::size_t>(16384, options.maxNodes));
    options.maxDepth =
        std::max<std::size_t>(1, std::min<std::size_t>(128, options.maxDepth));
    options.maxBytes =
        std::clamp<std::size_t>(options.maxBytes, 65536, 256 * 1024 * 1024);
    options.maxTimeMs = std::clamp<std::size_t>(options.maxTimeMs, 1, 10000);
    options.maxRuleMatches =
        std::min<std::size_t>(options.maxRuleMatches, 65536);
    options.heuristic.maxPasses=std::min<std::size_t>(64,options.heuristic.maxPasses);
    options.heuristic.maxMatches=std::min<std::size_t>(65536,options.heuristic.maxMatches);
    if(options.heuristic.rules.size()>128 || options.heuristic.substitutions.size()>128 ||
       static_cast<unsigned>(options.heuristic.order)>1)
      throw std::invalid_argument("invalid Hep program shape or match order");
    for (const auto *phase:{&options.heuristic.rules,&options.heuristic.substitutions})
      for (auto rule:*phase)
        if (static_cast<unsigned>(rule)>=static_cast<unsigned>(HepRule::Count))
          throw std::invalid_argument("unknown Hep program rule");
    result.weights = options.weights;
    result.configuration = options;
    result.configuration.shouldStop = {};
    PlannerContext context{result, statistics, options,
                           began +
                               std::chrono::milliseconds(options.maxTimeMs)};
    lowerLogical(context, model);
    syncMissingRexOnPlan(result.logical, options.maxExpressions);
    searchMemo(context);
    syncMissingRexOnPlan(result.logical, options.maxExpressions);
    inspectAdvice(context);
  } catch (const PlannerStopped &) {
    result.searchComplete = false;
    result.diagnostics.push_back(
        {compiler::DiagnosticCode::Stopped,
         {},
         "local planning cancelled or time budget exhausted"});
  } catch (const PlannerBudget &) {
    result.searchComplete = false;
    if (result.baseline.root) {
      if (!result.best.root || result.best.root >= result.best.nodes.size())
        result.best = result.baseline;
      result.advice.push_back({AdviceKind::SearchLimit,
                               {},
                               "本地分析达到时间或空间预算",
                               "保留完整基线计划；请缩小查询或调整分析预算。"});
    } else
      result.diagnostics.push_back({compiler::DiagnosticCode::ResourceLimit,
                                    {},
                                    "local planning time or space budget "
                                    "exhausted before baseline was complete"});
  } catch (const PlannerFailure &e) {
    result.diagnostics.push_back(e.diagnostic);
  } catch (const std::exception &e) {
    result.diagnostics.push_back(
        {compiler::DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  result.elapsedMs = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - began)
                         .count();
  return result;
}
const char *relKindName(RelKind kind) {
  switch (kind) {
  case RelKind::Calc:
    return "Calc";
  case RelKind::Sample:
    return "Sample";
  case RelKind::Unnest:
    return "Unnest";
  case RelKind::Series:
    return "GenerateSeries";
  case RelKind::Match:
    return "Match";
  case RelKind::Unpivot:
    return "Unpivot";
  case RelKind::Pivot:
    return "Pivot";
  case RelKind::Values:
    return "Values";
  case RelKind::Scan:
    return "Scan";
  case RelKind::Filter:
    return "Filter";
  case RelKind::Join:
    return "Join";
  case RelKind::SetOperation:
    return "Set Operation";
  case RelKind::Aggregate:
    return "Aggregate";
  case RelKind::Project:
    return "Project";
  case RelKind::Sort:
    return "Sort";
  case RelKind::Limit:
    return "Limit";
  case RelKind::Window:
    return "Window";
  case RelKind::Subquery:
    return "Subquery";
  case RelKind::Modify:
    return "Modify";
  case RelKind::WorkingTableScan:
    return "Working Table Scan";
  case RelKind::RepeatUnion:
    return "Repeat Union";
  case RelKind::Correlate:
    return "Correlate";
  case RelKind::SemiJoin:
    return "Semi Join";
  case RelKind::AntiJoin:
    return "Anti Join";
  case RelKind::MarkJoin:
    return "Mark Join";
  case RelKind::TableFunction:
    return "Table Function";
  case RelKind::Rename:
    return "Rename Columns";
  case RelKind::Coerce:
    return "Widen Integer Columns";
  }
  return "Unknown";
}
const char *physicalKindName(PhysicalKind kind) {
  switch (kind) {
  case PhysicalKind::Calc:
    return "Calc";
  case PhysicalKind::Sample:
    return "Bernoulli Sample";
  case PhysicalKind::Unnest:
    return "Array Unnest";
  case PhysicalKind::Series:
    return "Generate Series";
  case PhysicalKind::Match:
    return "Row Pattern Match";
  case PhysicalKind::Unpivot:
    return "Unpivot";
  case PhysicalKind::Pivot:
    return "Pivot Aggregate";
  case PhysicalKind::Exchange:
    return "Exchange";
  case PhysicalKind::Values:
    return "Values";
  case PhysicalKind::TableScan:
    return "Table Scan";
  case PhysicalKind::IndexScan:
    return "Index Scan";
  case PhysicalKind::Filter:
    return "Filter";
  case PhysicalKind::NestedLoopJoin:
    return "Nested Loop Join";
  case PhysicalKind::MergeJoin:
    return "Merge Join";
  case PhysicalKind::HashJoin:
    return "Hash Join";
  case PhysicalKind::Append:
    return "Append";
  case PhysicalKind::MergeUnion:
    return "Merge Union";
  case PhysicalKind::HashSet:
    return "Hash Set";
  case PhysicalKind::SortSet:
    return "Sort Set";
  case PhysicalKind::HashAggregate:
    return "Hash Aggregate";
  case PhysicalKind::SortAggregate:
    return "Sort Aggregate";
  case PhysicalKind::Project:
    return "Project";
  case PhysicalKind::Sort:
    return "Sort";
  case PhysicalKind::TopNSort:
    return "Top-N Sort";
  case PhysicalKind::Limit:
    return "Limit";
  case PhysicalKind::Window:
    return "Window";
  case PhysicalKind::Subquery:
    return "Subquery";
  case PhysicalKind::Modify:
    return "Modify";
  case PhysicalKind::Empty:
    return "Empty";
  case PhysicalKind::WorkingTableScan:
    return "Working Table Scan";
  case PhysicalKind::RepeatUnion:
    return "Repeat Union";
  case PhysicalKind::CorrelatedNestedLoop:
    return "Correlated Nested Loop";
  case PhysicalKind::NestedLoopSemiJoin:
    return "Nested Loop Semi Join";
  case PhysicalKind::NestedLoopAntiJoin:
    return "Nested Loop Anti Join";
  case PhysicalKind::HashSemiJoin:
    return "Hash Semi Join";
  case PhysicalKind::HashAntiJoin:
    return "Hash Anti Join";
  case PhysicalKind::NestedLoopMarkJoin:
    return "Nested Loop Mark Join";
  case PhysicalKind::HashMarkJoin:
    return "Hash Mark Join";
  case PhysicalKind::TableFunctionScan:
    return "Table Function Scan";
  }
  return "Unknown";
}
const char *distributionKindName(DistributionKind kind) {
  switch (kind) {
  case DistributionKind::Any:
    return "any";
  case DistributionKind::Singleton:
    return "singleton";
  case DistributionKind::Hash:
    return "hash";
  case DistributionKind::Broadcast:
    return "broadcast";
  }
  return "any";
}
bool DistributionTrait::operator==(const DistributionTrait &other) const {
  if (kind != other.kind || keys.size() != other.keys.size()) return false;
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (keys[i].query != other.keys[i].query || keys[i].table != other.keys[i].table ||
        keys[i].name != other.keys[i].name)
      return false;
  }
  return true;
}
bool DistributionTrait::operator<(const DistributionTrait &other) const {
  if (kind != other.kind) return static_cast<int>(kind) < static_cast<int>(other.kind);
  return std::lexicographical_compare(
      keys.begin(), keys.end(), other.keys.begin(), other.keys.end(),
      [](const ColumnRef &a, const ColumnRef &b) {
        return std::tie(a.query, a.table, a.name) < std::tie(b.query, b.table, b.name);
      });
}
bool DistributionTrait::satisfies(const DistributionTrait &required) const {
  if (required.kind == DistributionKind::Any) return true;
  if (required.kind == DistributionKind::Singleton) return kind == DistributionKind::Singleton;
  if (required.kind == DistributionKind::Broadcast) return kind == DistributionKind::Broadcast;
  if (required.kind == DistributionKind::Hash) return *this == required;
  return false;
}
std::size_t DistributionTrait::approxBytes() const {
  std::size_t bytes = sizeof(DistributionTrait);
  for (const auto &k : keys) bytes += sizeof(ColumnRef) + k.name.size();
  return bytes;
}
const char *statisticsSourceName(StatisticsSource source) {
  switch (source) {
  case StatisticsSource::Assumed:
    return "assumed";
  case StatisticsSource::Manual:
    return "manual";
  case StatisticsSource::ServerCatalog:
    return "server catalog estimate";
  case StatisticsSource::ExplainFeedback:
    return "explain-feedback";
  }
  return "unknown";
}
} // namespace quesail::sql::optimizer
