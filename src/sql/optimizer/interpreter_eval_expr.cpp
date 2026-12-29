// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#define QUESAIL_INTERPRETER_IMPL
#include "interpreter_internal.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <limits>
#include <unordered_map>

namespace quesail::sql::optimizer::interpreter_detail {

interpreter_eval_detail::EvalHost Interpreter::evalHost() {
  return interpreter_eval_detail::EvalHost{
      sqlite,
      limits.binaryTextComparison,
      limits.maxDepth,
      evaluationDepth,
      evaluationStacks,
      arrayLiterals,
      [this](SourceRange at, std::size_t count) { step(at, count); },
      [this](SourceRange at, std::size_t count) { charge(at, count); },
      [this](const Instruction &op, const LocalValue &value, const LocalRow &row) {
        return subqueryValue(op, value, row);
      }};
}
RexId Interpreter::arrayRexId(ModelRef ref, SourceRange at) {
  for (std::size_t i = 1; i < plan.rex.nodes.size(); ++i)
    if (rexProvenance(plan, static_cast<RexId>(i)) == std::pair<QueryId, ExprId>{ref.query, ref.expression}) return static_cast<RexId>(i);
  if (!mutablePlan) return 0;
  const auto &e = exprAt(ref); charge(at, sizeof(RexNode)); RexNode rn;
  rn.kind = RexKind::ModelRef; rn.sqlType = e.sqlType; rn.origin = e.origin;
  rn.modelRef.query = ref.query; rn.modelRef.expression = ref.expression;
  if (mutablePlan->rex.nodes.empty()) mutablePlan->rex.nodes.emplace_back();
  mutablePlan->rex.nodes.push_back(std::move(rn)); return static_cast<RexId>(mutablePlan->rex.nodes.size() - 1);
}
std::optional<std::int64_t> Interpreter::exactIntLiteral(ModelRef ref) const {
  const auto &e = exprAt(ref); const auto *n = &e; bool neg = false;
  if (e.kind == ModelExprKind::Unary && e.operands.size() == 1 && (e.value == "+" || e.value == "-")) { neg = e.value == "-"; n = &exprAt(ref.query, e.operands.front()); }
  if (n->kind != ModelExprKind::Number || n->value.empty() || n->value.size() > 32 || n->value.find_first_not_of("0123456789") != std::string::npos) return {};
  std::uint64_t m = 0; const auto *end = n->value.data() + n->value.size();
  if (const auto r = std::from_chars(n->value.data(), end, m); r.ec != std::errc{} || r.ptr != end) return {};
  if (neg && m == std::uint64_t(INT64_MAX) + 1) return INT64_MIN;
  return m > std::uint64_t(INT64_MAX) ? std::nullopt : std::optional<std::int64_t>(neg ? -static_cast<std::int64_t>(m) : static_cast<std::int64_t>(m));
}
std::optional<ColumnRef> Interpreter::boundScalarCol(ModelRef ref) const {
  const auto &e = exprAt(ref); const auto &t = plan.program.types.get(e.sqlType);
  if (t.family == TypeFamily::Unknown || t.family == TypeFamily::Null || t.arrayDimensions || t.sqliteAffinity || !t.opaqueName.empty() || e.kind != ModelExprKind::Name || e.localSymbol || e.outputColumn || !e.binding || !e.extraOrEmpty().coalescedBindings.empty() || e.binding->scope != ref.query) return {};
  const auto &q = modelQuery(plan, ref.query); if (e.binding->table >= q.tables.size()) return {};
  const auto &def = q.tables[e.binding->table].definition;
  return (!def || e.binding->column >= def->columns.size()) ? std::nullopt : std::optional<ColumnRef>{{ref.query, e.binding->table, def->columns[e.binding->column].name}};
}
bool Interpreter::sameIntType(ModelRef a, ModelRef b) const {
  const auto &lt = plan.program.types.get(exprAt(a).sqlType), &rt = plan.program.types.get(exprAt(b).sqlType);
  return lt.family == TypeFamily::Integer && rt.family == TypeFamily::Integer && lt.bits && lt.bits == rt.bits && lt.unsignedInteger && lt.unsignedInteger == rt.unsignedInteger && lt.flavor == rt.flavor;
}
void Interpreter::pushRexWork(RexId rid, std::vector<ModelRef> &work) const {
  for (std::vector<RexId> st{rid}; !st.empty();) {
    const RexId cur = st.back(); st.pop_back(); if (!cur || cur >= plan.rex.nodes.size()) continue;
    if (const auto mr = refOf(cur); mr.query && mr.expression) work.push_back(mr);
    else { const auto &rn = plan.rex.get(cur); st.insert(st.end(), rn.args.begin(), rn.args.end()); }
  }
}
Interpreter::Truth Interpreter::truth(const LocalValue &value, SourceRange at) const {
  if (isNull(value)) return Truth::Null;
  if (auto boolean = std::get_if<bool>(&value)) return *boolean ? Truth::True : Truth::False;
  if (sqlite) {
    if (auto integer = std::get_if<std::int64_t>(&value)) return *integer ? Truth::True : Truth::False;
  }
  fail(at, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
}
std::int64_t Interpreter::integer(const std::string &text, SourceRange at) {
  const auto value=exactIntegerText(text);
  if (!value) fail(at,"local evaluator supports only exact signed integer literals");
  return *value;
}
LocalValue Interpreter::integerLiteral(const ModelExpression &expression,const std::string &text) {
  if (!sqlite && numericType(plan.program.types.get(expression.sqlType))) {
    const auto decimal=LocalNumeric::parse(text);
    if (!decimal) fail(expression.origin,"local numeric literals require a plain decimal within 27 integer and 27 fractional digits");
    charge(expression.origin,LocalNumeric::storageBytes);
    return *decimal;
  }
  return integer(text,expression.origin);
}
LocalNumeric Interpreter::numericValue(const LocalValue &value,SourceRange origin) {
  if (const auto *numeric=std::get_if<LocalNumeric>(&value)) return *numeric;
  if (const auto *integer=std::get_if<std::int64_t>(&value)) return LocalNumeric(*integer);
  fail(origin,"local numeric operation requires an exact integer value");
}
bool Interpreter::int32(std::int64_t value) {
  return value >= std::numeric_limits<std::int32_t>::min() &&
         value <= std::numeric_limits<std::int32_t>::max();
}
std::size_t Interpreter::registerIntegerArray(ModelRef ref,SourceRange at) {
  const auto rid=arrayRexId(ref,at);
  if (!rid) fail(at,"local array operation requires a signed integer array literal");
  constexpr auto cellSize=sizeof(std::optional<std::int64_t>);
  const auto elementBudget=std::min<std::size_t>(65536,(limits.maxBytes-bytes)/(2*cellSize));
  auto array=postgresIntegerArrayLiteral(plan,rid,elementBudget,[&](auto work) { step(at,work); });
  if (array.status==IntegerArrayStatus::ResourceLimit)
    fail(at,"local integer array exceeds the literal budget",DiagnosticCode::ResourceLimit);
  if (array.status!=IntegerArrayStatus::Ready)
    fail(at,"local array operation requires a signed integer array literal");
  charge(at,sizeof(array)+array.elements.size()*cellSize+
            array.dimensions.size()*sizeof(IntegerArrayLiteral::Dimension));
  const auto slot=arrayLiterals.size();
  arrayLiterals.push_back(std::move(array));
  return slot;
}
std::size_t Interpreter::binding(const ModelExpression &expression, const RelNode *input) const {
  if (!input || !expression.binding || !expression.extraOrEmpty().coalescedBindings.empty())
    fail(expression.origin, "local evaluator requires a directly bound input column");
  const auto &column = *expression.binding;
  const auto &owner = modelQuery(plan, column.scope);
  if (column.table >= owner.tables.size() || !owner.tables[column.table].definition ||
      column.column >= owner.tables[column.table].definition->columns.size())
    fail(expression.origin, "invalid local input column", DiagnosticCode::InvalidQueryShape);
  const auto &name = owner.tables[column.table].definition->columns[column.column].name;
  std::optional<std::size_t> slot;
  for (std::size_t i = 0; i < input->outputs.size(); ++i) {
    const auto &output = input->outputs[i];
    if (column.scope == output.query && column.table == output.table && name == output.name) {
      if (slot) fail(expression.origin, "local input column identity is ambiguous");
      slot = i;
    }
  }
  if (!slot) fail(expression.origin, "local sort or filter requires a column outside the input projection");
  return *slot;
}
const LocalValue *Interpreter::parameterBinding(const ModelExpression &e) const {
  if (sqlite || !parameters || e.kind!=ModelExprKind::Parameter) return nullptr;
  const auto p=parameterPosition(e.value);
  return p && *p<=parameters->size() ? &parameters->at(*p-1) : nullptr;
}
const LocalValue *Interpreter::capturedColumn(ModelRef ref) {
  const auto &e=exprAt(ref); if (!e.binding || e.binding->scope==ref.query) return nullptr;
  for (auto frame=capturedRows.rbegin(); frame!=capturedRows.rend(); ++frame) {
    step(e.origin); if (frame->schema.query!=e.binding->scope) continue;
    step(e.origin,frame->schema.outputs.size()); return &frame->row.at(binding(e,&frame->schema));
  }
  return nullptr;
}
void Interpreter::compileScalar(Scalar &out, ModelRef ref, const RelNode *input,
                   bool projected, std::size_t depth, const ComputedBindings *aggregate) {
  const auto &e = exprAt(ref);
  step(e.origin);
  if (depth >= limits.maxDepth)
    fail(e.origin, "local expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
  if (aggregate && ref.query == aggregate->query) {
    const auto term = aggregate->terms.find(ref.expression);
    if (term != aggregate->terms.end()) {
      instruction(out, {Op::Load, e.origin, std::monostate{}, term->second});
      return;
    }
  }
  if (e.localSymbol || e.extraOrEmpty().window)
    fail(e.origin, "expression has a procedure, subquery or unsupported window dependency");
  const bool usesOperator = (e.kind == ModelExprKind::Binary && e.value != "AND" && e.value != "OR") ||
      (e.kind == ModelExprKind::Unary && e.value != "NOT") ||
      e.kind == ModelExprKind::Between || e.kind == ModelExprKind::In || e.kind == ModelExprKind::Quantified ||
      (e.kind == ModelExprKind::Case && e.value == "simple");
  if (usesOperator && !sqlite && !postgresOperatorsUnshadowed(plan, ref.query))
    fail(e.origin, "PostgreSQL search_path may resolve this operator to a user definition");
  if (e.query) {
    const auto dependency = subqueries.find({ref.query, e.query});
    if (dependency == subqueries.end())
      fail(e.origin, "local expression requires a compiled subquery");
    const auto &query = modelQuery(plan, e.query);
    const RelNode *capture=nullptr;
    if (dependency->second.correlated) {
      if (sqlite || !input || input->query!=ref.query || query.scope.parent!=ref.query || aggregate)
        fail(e.origin,"local correlated expression needs a PostgreSQL input in its declared scope");
      capture=input;
    }
    const bool exists = e.kind == ModelExprKind::Exists && e.operands.empty();
    const bool scalar = e.kind == ModelExprKind::Subquery && e.operands.empty();
    const bool any=!sqlite && e.kind==ModelExprKind::Quantified && (e.value=="= ANY" || e.value=="= SOME");
    const bool all=!sqlite && e.kind==ModelExprKind::Quantified && (e.value=="<> ALL" || e.value=="!= ALL");
    const bool in=e.operands.size()==1 &&
        (any || all || (e.kind==ModelExprKind::In && (e.value=="IN" || e.value=="NOT IN")));
    if (!exists && !scalar && !in)
      fail(e.origin, "unsupported local subquery expression");
    if (exists && capture &&
        std::any_of(query.projections.begin(),query.projections.end(),[&](const auto &output) {
          const auto &value=exprAt({query.id,output.expression});
          return value.kind!=ModelExprKind::Name && value.kind!=ModelExprKind::Number &&
                 value.kind!=ModelExprKind::Null && value.kind!=ModelExprKind::Boolean;
        }))
      fail(e.origin,"local correlated EXISTS requires a directly bound or literal projection");
    if (!exists && plan.nodes.at(dependency->second.root).outputs.size() != 1)
      fail(e.origin, "scalar subquery requires one output column", DiagnosticCode::InvalidQueryShape);
    if (!sqlite && !exists) {
      if (query.projections.size() != 1)
        fail(e.origin, "local PostgreSQL subquery needs a resolved scalar output type");
      const auto &output = exprAt({query.id, query.projections.front().expression});
      if (output.type != ValueType::Integer && output.type != ValueType::Boolean &&
          !(scalar && (output.type==ValueType::String || output.type==ValueType::Decimal)))
        fail(output.origin, "local PostgreSQL subquery needs a supported scalar output");
      if (in) {
        const auto &value = exprAt({ref.query, e.operands.front()});
        if (value.type != output.type && value.type != ValueType::Null)
          fail(value.origin, "local PostgreSQL IN subquery needs compatible exact operand types");
      }
    }
    if (in) compileScalar(out, {ref.query, e.operands.front()}, input, projected, depth + 1, aggregate);
    const auto operation = exists ? Op::ExistsSubquery : scalar ? Op::ScalarSubquery : Op::InSubquery;
    instruction(out, {operation, e.origin, std::monostate{}, dependency->second.root,capture});
    if (in && (e.value=="NOT IN" || all)) instruction(out, {Op::Not, e.origin});
    return;
  }
  if (e.outputColumn) {
    if (!projected || !input || *e.outputColumn >= input->outputs.size() ||
        input->outputs.size() != modelQuery(plan, ref.query).projections.size())
      fail(e.origin, "local output reference lacks a supported projection slot");
    instruction(out, {Op::Load, e.origin, std::monostate{}, *e.outputColumn});
    return;
  }
  if (limits.binaryTextComparison && (e.kind == ModelExprKind::Binary || e.kind == ModelExprKind::LikeEscape) &&
      (e.value == "LIKE" || e.value == "NOT LIKE")) {
    const std::size_t operands = e.kind == ModelExprKind::LikeEscape ? 3 : 2;
    if (e.operands.size() != operands) fail(e.origin, "invalid cached LIKE predicate");
    for (const auto operand : e.operands)
      compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
    instruction(out, {Op::Like, e.origin, {}, operands});
    if (e.value == "NOT LIKE") instruction(out, {Op::Not, e.origin});
    return;
  }
  switch (e.kind) {
  case ModelExprKind::Null:
    instruction(out, {Op::Literal, e.origin});
    return;
  case ModelExprKind::Boolean:
    if (e.extraOrEmpty().unresolvedBooleanName)
      fail(e.origin, "SQLite Boolean word needs known column names");
    if (sqlite && input) {
      step(e.origin, input->outputs.size());
      if (std::any_of(input->outputs.begin(), input->outputs.end(), [&](const auto &column) {
            return column.name.size() == e.value.size() && uppercase(column.name) == e.value;
          }))
        fail(e.origin, "SQLite Boolean keyword is shadowed by a visible column");
    }
    instruction(out, {Op::Literal, e.origin, boolean(e.value == "TRUE")});
    return;
  case ModelExprKind::Number:
    instruction(out, {Op::Literal,e.origin,integerLiteral(e,e.value)});
    return;
  case ModelExprKind::String:
    if (!limits.binaryTextComparison)
      fail(e.origin, "text comparison requires an explicit local collation");
    charge(e.origin, sizeof(std::string) + e.value.size());
    instruction(out, {Op::Literal, e.origin, LocalText(e.value)});
    return;
  case ModelExprKind::Parameter: {
    const auto *binding=parameterBinding(e);
    if (!binding) fail(e.origin,"local query parameters require PostgreSQL prepare and execute");
    instruction(out,{Op::Literal,e.origin,*binding});
    if (numericType(plan.program.types.get(e.sqlType)) && std::holds_alternative<std::int64_t>(*binding))
      instruction(out,{Op::ExactNumeric,e.origin});
    return;
  }
  case ModelExprKind::Cast: {
    if (sqlite || e.operands.size()!=1)
      fail(e.origin,"local CAST requires a supported PostgreSQL scalar domain");
    const auto &from=exprAt({ref.query,e.operands.front()});
    const auto &sourceType=plan.program.types.get(from.sqlType);
    const auto &destination=plan.program.types.get(e.sqlType);
    const bool null=from.kind==ModelExprKind::Null;
    const bool boolean=plainBoolean(destination) && (null || plainBoolean(sourceType));
    const auto bits=signedIntegerBits(destination);
    const bool integer=bits && (null || signedIntegerBits(sourceType) || numericType(sourceType));
    const bool numeric=numericType(destination) &&
        (null || signedIntegerBits(sourceType) || numericType(sourceType));
    if (!boolean && !integer && !numeric)
      fail(e.origin,"local CAST requires an exact integer, numeric or Boolean conversion");
    compileScalar(out,{ref.query,e.operands.front()},input,projected,depth+1,aggregate);
    if (integer)
      instruction(out,{numericType(sourceType)?Op::NumericToInteger:Op::Positive,e.origin,
                       std::monostate{},static_cast<std::size_t>(*bits)});
    if (numeric) {
      if (!destination.precision) instruction(out,{Op::ExactNumeric,e.origin});
      else {
        const auto scale=destination.scale.value_or(0);
        if (scale < -LocalNumeric::maxScale || scale>LocalNumeric::maxScale)
          fail(e.origin,"local numeric cast scale must be within -27 to 27",DiagnosticCode::ResourceLimit);
        instruction(out,{Op::TypedNumeric,e.origin,std::int64_t(scale),
                         static_cast<std::size_t>(*destination.precision)});
      }
    }
    return;
  }
  case ModelExprKind::Subscript: {
    const auto axes=e.value.size();
    if (sqlite || !axes || e.operands.size()!=axes+1 ||
        !std::all_of(e.value.begin(),e.value.end(),[](auto c) {
          return c==static_cast<char>(SubscriptKind::Index);
        }))
      fail(e.origin,"local array access requires element subscripts");
    const auto slot=registerIntegerArray({ref.query,e.operands.front()},e.origin);
    for (std::size_t i=1;i<e.operands.size();++i) {
      const ModelRef index{ref.query,e.operands[i]};
      const auto &value=exprAt(index);
      const auto &type=plan.program.types.get(value.sqlType);
      if (!signedIntegerBits(type) && !numericType(type) && value.kind!=ModelExprKind::Null)
        fail(value.origin,"local array subscript requires signed integer or exact numeric");
      compileScalar(out,index,input,projected,depth+1,aggregate);
      instruction(out,{numericType(type)?Op::NumericToInteger:Op::Positive,value.origin,std::monostate{},32});
    }
    instruction(out,{Op::ArrayIndex,e.origin,static_cast<std::int64_t>(axes),slot});
    return;
  }
  case ModelExprKind::Quantified: {
    const auto name=std::string_view(e.value);
    const auto space=name.find(' ');
    if (sqlite || e.operands.size()!=2 || space==std::string_view::npos)
      fail(e.origin,"invalid local PostgreSQL array comparison",DiagnosticCode::InvalidQueryShape);
    const auto operation=comparisonOperation(name.substr(0,space));
    const auto quantifier=name.substr(space+1);
    if (!operation || (quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL"))
      fail(e.origin,"unsupported local PostgreSQL array comparison");
    const ModelRef left{ref.query,e.operands.front()};
    const auto &operand=exprAt(left);
    const auto &type=plan.program.types.get(operand.sqlType);
    if (operand.kind!=ModelExprKind::Null && !signedIntegerBits(type) && !numericType(type))
      fail(operand.origin,"local PostgreSQL array comparison needs an exact numeric left operand");
    const auto slot=registerIntegerArray({ref.query,e.operands.back()},e.origin);
    compileScalar(out,left,input,projected,depth+1,aggregate);
    const auto packed=2*static_cast<std::int64_t>(*operation)+(quantifier=="ALL");
    instruction(out,{Op::ArrayCompare,e.origin,packed,slot});
    return;
  }
  case ModelExprKind::Name: {
    if (const auto *captured=capturedColumn(ref)) {
      // Bytecode for each dependent invocation is built with that
      // invocation's row. Captures are constant while it executes.
      instruction(out,{Op::Literal,e.origin,*captured});
      return;
    }
    step(e.origin, input ? input->outputs.size() : 0);
    const auto slot = binding(e, input);
    if (aggregate && aggregate->groupedColumns && !aggregate->groupedColumns->count(slot))
      fail(e.origin, "local grouped projection requires a grouping column or aggregate result");
    instruction(out, {Op::Load, e.origin, std::monostate{}, slot});
    return;
  }
  case ModelExprKind::Call: {
    // Native conditional expressions have different evaluation contracts.
    const bool pgNative = nativePostgres(plan.program.sourceProfile());
    if ((!pgNative && !sqlite) || e.routineResolved || e.name.size() != 1 ||
        (!e.nameQuoted.empty() && e.nameQuoted.front()) || e.extraOrEmpty().window || e.distinct || e.operands.empty()) break;
    const auto &result = plan.program.types.get(e.sqlType);
    const auto name = uppercase(e.name.front());
    if (sqlite && name != "COALESCE" && !(name == "IFNULL" && e.operands.size() == 2)) break;
    if (!sqlite && !signedIntegerBits(result) && !numericType(result) && !plainBoolean(result)) {
      // PG resolves an all-NULL list to text, but no collation comparison
      // occurs. Only admit actual NULL tokens, never nullable expressions.
      if (!compiler::extremumName(name) || !std::all_of(e.operands.begin(), e.operands.end(), [&](auto id) {
            return exprAt({ref.query, id}).kind == ModelExprKind::Null;
          })) break;
    }
    if (!sqlite && compiler::extremumName(name)) {
      if (!postgresOperatorsUnshadowed(plan, ref.query)) break;
      // Unlike COALESCE, every argument must be evaluated. Reduce in
      // input order without building a temporary vector of local values.
      bool first = true;
      for (const auto id : e.operands) {
        const ModelRef arg{ref.query, id};
        const auto &value = exprAt(arg);
        const auto &type = plan.program.types.get(value.sqlType);
        if (value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) :
            (signedIntegerBits(type) || (numericType(result) && numericType(type)))))
          fail(value.origin, "extremum requires a supported scalar comparison domain");
        compileScalar(out, arg, input, projected, depth + 1, aggregate);
        if (!first) instruction(out, {name == "GREATEST" ? Op::Greatest : Op::Least, e.origin});
        first = false;
      }
      if (numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
      return;
    }
    if (!sqlite && name == "NULLIF") {
      if (e.operands.size() != 2 || !postgresOperatorsUnshadowed(plan, ref.query)) break;
      // Both arguments execute once, including the right side when the
      // left is NULL. Preserve the promoted left value for an unknown test.
      for (const auto id : e.operands) {
        const ModelRef arg{ref.query, id};
        const auto &value = exprAt(arg);
        const auto &type = plan.program.types.get(value.sqlType);
        if (value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) :
            (signedIntegerBits(type) || numericType(type))))
          fail(value.origin, "NULLIF equality requires a supported native scalar domain");
        compileScalar(out, arg, input, projected, depth + 1, aggregate);
      }
      instruction(out, {Op::NullIf, e.origin});
      if (numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
      return;
    }
    if (name != "COALESCE" && !(sqlite && name == "IFNULL")) break;
    std::vector<std::size_t> finish; charge(e.origin, e.operands.size() * sizeof(std::size_t));
    for (std::size_t i = 0; i < e.operands.size(); ++i) {
      const ModelRef arg{ref.query, e.operands[i]}; const auto &value = exprAt(arg); const auto &type = plan.program.types.get(value.sqlType);
      if (!sqlite && value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) : (signedIntegerBits(type) || (numericType(result) && numericType(type))))) fail(value.origin, "COALESCE operand requires a native type coercion");
      compileScalar(out, arg, input, projected, depth + 1, aggregate);
      if (i + 1 == e.operands.size()) break;
      // Test a copy. Keep the original non-null value on the stack and jump past remaining alternatives.
      instruction(out, {Op::Duplicate, value.origin}); instruction(out, {Op::IsNull, value.origin});
      finish.push_back(out.size()); instruction(out, {Op::JumpUnlessTrue, value.origin}); instruction(out, {Op::Pop, value.origin});
    }
    for (auto jump : finish) out[jump].argument = out.size();
    if (!sqlite && numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
    return;
  }
  case ModelExprKind::Case:
    compileCase(out,ref.query,e,input,projected,depth+1,aggregate);
    if (!sqlite && numericType(plan.program.types.get(e.sqlType)))
      instruction(out,{Op::ExactNumeric,e.origin});
    return;
  case ModelExprKind::TruthTest: {
    const bool negate = e.value.compare(0, 7, "IS NOT ") == 0;
    if (sqlite || e.operands.size() != 1 || e.value.compare(0, 3, "IS ") != 0)
      fail(e.origin, "invalid local truth test", DiagnosticCode::InvalidQueryShape);
    const auto expected = e.value.substr(negate ? 7 : 3);
    if (expected != "TRUE" && expected != "FALSE" && expected != "UNKNOWN")
      fail(e.origin, "invalid local truth test", DiagnosticCode::InvalidQueryShape);
    compileScalar(out, {ref.query, e.operands[0]}, input, projected, depth + 1, aggregate);
    instruction(out, {Op::TruthTest, e.origin,
        expected == "UNKNOWN" ? LocalValue{} : boolean(expected == "TRUE"), negate});
    return;
  }
  case ModelExprKind::Between:
  case ModelExprKind::In: {
    const bool between = e.kind == ModelExprKind::Between;
    const bool symmetric = e.value == "BETWEEN SYMMETRIC" || e.value == "NOT BETWEEN SYMMETRIC";
    const bool negate = e.value.compare(0, 4, "NOT ") == 0;
    const bool valid = between ?
        e.operands.size() == 3 && (symmetric || e.value == "BETWEEN" || e.value == "NOT BETWEEN") :
        (e.operands.size() >= 2 || (sqlite && e.operands.size() == 1)) &&
            (e.value == "IN" || e.value == "NOT IN");
    if (e.query || !valid)
      fail(e.origin, "local predicate needs a scalar BETWEEN or a literal/expression IN list");
    for (auto operand : e.operands)
      compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
    instruction(out, {between ? Op::Between : Op::In, e.origin, std::monostate{},
                      between ? std::size_t(symmetric) : e.operands.size() - 1});
    if (negate) instruction(out, {Op::Not, e.origin});
    return;
  }
  default:
    break;
  }
  auto operation = scalarOperation(e);
  if (!operation)
    fail(e.origin, "expression is outside the supported local scalar operations");
  if (*operation == Op::Negative) {
    auto operand = e.operands.front();
    bool negative = true;
    auto operandDepth = depth;
    while (true) {
      if (++operandDepth >= limits.maxDepth)
        fail(e.origin, "local expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
      const auto &inner = exprAt({ref.query, operand});
      step(inner.origin);
      if (inner.kind == ModelExprKind::Number) {
        instruction(out, {Op::Literal, e.origin,
            integerLiteral(e,negative?"-"+inner.value:inner.value)});
        return;
      }
      if (sqlite || inner.kind != ModelExprKind::Unary || inner.value != "-" ||
          inner.operands.size() != 1)
        break;
      negative = !negative;
      operand = inner.operands.front();
    }
  }
  for (auto operand : e.operands)
    compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
  if (sqlite && (*operation == Op::Distinct || *operation == Op::NotDistinct) &&
      exprAt({ref.query, e.operands[1]}).kind == ModelExprKind::Boolean)
    operation = *operation == Op::Distinct ? Op::SqliteTruthDifferent : Op::SqliteTruthEqual;
  const auto &type=plan.program.types.get(e.sqlType);
  if (!sqlite && numericType(type)) {
    std::optional<Op> numeric;
    switch (*operation) {
    case Op::Positive:numeric=Op::ExactNumeric;break;
    case Op::Negative:numeric=Op::NumericNegative;break;
    case Op::Add:numeric=Op::NumericAdd;break;
    case Op::Subtract:numeric=Op::NumericSubtract;break;
    case Op::Multiply:numeric=Op::NumericMultiply;break;
    case Op::Divide:numeric=Op::NumericDivide;break;
    case Op::Modulo:numeric=Op::NumericModulo;break;
    default:break;
    }
    if (numeric) {
      instruction(out,{*numeric,e.origin});
      return;
    }
  }
  std::size_t width = 0;
  if (arithmetic(*operation)) {
    if (sqlite)
      width = 64;
    else
      width = signedIntegerBits(type).value_or(0);
  }
  instruction(out, {*operation, e.origin, std::monostate{}, width});
}
void Interpreter::compileCase(Scalar &out, QueryId query, const ModelExpression &e,
                 const RelNode *input, bool projected, std::size_t depth,
                 const ComputedBindings *aggregate) {
  const bool simple = e.value == "simple";
  const std::size_t first = simple ? 1 : 0;
  if ((!simple && e.value != "searched") || e.operands.size() < first + 3 ||
      (e.operands.size() - first) % 2 != 1)
    fail(e.origin, "invalid CASE expression shape", DiagnosticCode::InvalidQueryShape);
  const auto compileOperand = [&](ExprId id) {
    compileScalar(out, {query, id}, input, projected, depth, aggregate);
  };
  const auto inferred = [&](ExprId id) { return exprAt({query, id}).type; };
  const auto validatePredicate = [&](ExprId condition) {
    if (sqlite) return;
    const auto type = inferred(condition);
    if (simple) {
      const auto selector = inferred(e.operands.front());
      if ((selector == ValueType::Integer && type == ValueType::Boolean) ||
          (selector == ValueType::Boolean && type == ValueType::Integer))
        fail(exprAt({query, condition}).origin,
             "CASE selector and WHEN value use incompatible types", DiagnosticCode::InvalidQueryShape);
      return;
    }
    if (type != ValueType::Boolean && type != ValueType::Null && type != ValueType::Unknown)
      fail(exprAt({query, condition}).origin,
           "CASE WHEN requires a Boolean predicate", DiagnosticCode::InvalidQueryShape);
  };
  bool sawInteger = false, sawBoolean = false;
  const auto branchType = [&](ExprId value) {
    sawInteger |= inferred(value) == ValueType::Integer;
    sawBoolean |= inferred(value) == ValueType::Boolean;
  };
  if (simple) compileOperand(e.operands.front());
  std::vector<std::size_t> finish;
  charge(e.origin, e.operands.size() * sizeof(std::size_t));
  for (std::size_t i = first; i + 1 < e.operands.size() - 1; i += 2) {
    validatePredicate(e.operands[i]);
    if (simple) instruction(out, {Op::Duplicate, e.origin});
    compileOperand(e.operands[i]);
    if (simple) instruction(out, {Op::Equal, e.origin});
    const auto next = out.size();
    instruction(out, {Op::JumpUnlessTrue, exprAt({query, e.operands[i]}).origin});
    if (simple) instruction(out, {Op::Pop, e.origin});
    branchType(e.operands[i + 1]);
    compileOperand(e.operands[i + 1]);
    finish.push_back(out.size());
    instruction(out, {Op::Jump, e.origin});
    out[next].argument = out.size();
  }
  if (simple) instruction(out, {Op::Pop, e.origin});
  branchType(e.operands.back());
  compileOperand(e.operands.back());
  if (!sqlite && sawInteger && sawBoolean)
    fail(e.origin, "CASE results have incompatible integer and Boolean types", DiagnosticCode::InvalidQueryShape);
  for (auto jump : finish) out[jump].argument = out.size();
}
bool Interpreter::arithmetic(Op op) {
  return op == Op::Positive || op == Op::Negative || op == Op::Add ||
         op == Op::Subtract || op == Op::Multiply || op == Op::Divide || op == Op::Modulo;
}
std::optional<Op> Interpreter::scalarOperation(const ModelExpression &e) {
  return interpreter_eval_detail::scalarOperation(e);
}
Interpreter::SubqueryRows &Interpreter::subqueryRows(RelId root, SourceRange origin, std::optional<SubqueryRows> &uncached) {
  if (!working.empty()) {
    uncached.emplace(SubqueryRows{execute(root, relationalDepth + 1), std::nullopt});
    return *uncached;
  }
  auto &cache=capturedRows.empty()?subqueryCache:capturedRows.back().subqueries;
  if (const auto known = cache.find(root); known != cache.end()) return known->second;
  auto rows = execute(root, relationalDepth + 1);
  charge(origin, sizeof(SubqueryRows) + 3 * sizeof(void *));
  return cache.emplace(root, SubqueryRows{std::move(rows), std::nullopt}).first->second;
}
LocalValue Interpreter::subqueryValue(const Instruction &op,const LocalValue &value,const LocalRow &input) {
  std::optional<SubqueryRows> uncached;
  const auto root=static_cast<RelId>(op.argument);
  if (op.capturedInput)
    uncached.emplace(SubqueryRows{executeDependent(root,relationalDepth+1,*op.capturedInput,input),
                                 std::nullopt});
  auto &result=op.capturedInput?*uncached:subqueryRows(root,op.origin,uncached);
  if (op.op == Op::ExistsSubquery) return boolean(!result.rows.empty());
  if (result.rows.empty()) return op.op == Op::InSubquery ? boolean(false) : LocalValue{};
  if (op.op == Op::ScalarSubquery) {
    if (!sqlite && result.rows.size() > 1)
      fail(op.origin, "scalar subquery returned more than one row", DiagnosticCode::InvalidQueryShape);
    return result.rows.front().at(0);
  }
  if (isNull(value)) return std::monostate{};
  requireNonText(value, op.origin);
  if (!result.membership) {
    auto &members = result.membership.emplace();
    for (const auto &row : result.rows) {
      step(op.origin);
      const auto &cell = row.at(0);
      requireNonText(cell, op.origin);
      if (!isNull(cell) && cell.index() != value.index())
        fail(op.origin, "local IN subquery rows have incompatible scalar types", DiagnosticCode::InvalidQueryShape);
      if (members.count(cell)) continue;
      charge(op.origin, sizeof(LocalValue) + 3 * sizeof(void *));
      members.insert(cell);
    }
  }
  if (result.membership->count(value)) return boolean(true);
  return result.membership->count(LocalValue{}) ? LocalValue{} : boolean(false);
}
LocalValue Interpreter::eval(const Scalar &scalar, const LocalRow &row) {
  auto host = evalHost();
  return interpreter_eval_detail::eval(host, scalar, row);
}
void Interpreter::foldConstant(Scalar &e) {
  if (e.size() > 1 && std::none_of(e.begin(), e.end(), [](const auto &op) { return op.op == Op::Load; })) {
    const auto origin = e.back().origin; auto v = eval(e, {}); e.resize(1); e.front() = {Op::Literal, origin, std::move(v)};
  }
}
std::vector<Scalar> Interpreter::compileAll(const std::vector<ModelRef> &keys, const RelNode *input,
                               bool projected, SourceRange at, const ComputedBindings *aggregate) {
  charge(at, keys.size() * sizeof(Scalar));
  std::vector<Scalar> expressions(keys.size());
  for (std::size_t i = 0; i < keys.size(); ++i) {
    compileScalar(expressions[i], keys[i], input, projected, 0, aggregate);
    foldConstant(expressions[i]);
  }
  return expressions;
}
std::vector<Scalar> Interpreter::compileRexList(const std::vector<RexId> &rexKeys, const RelNode *input,
                                   bool projected, SourceRange at, const ComputedBindings *agg) {
  charge(at, rexKeys.size() * sizeof(Scalar));
  std::vector<Scalar> out;
  if (!agg && !rexKeys.empty()) {
    auto ctx = makeRexCtx(input, projected, agg);
    if (compileRexKeyList(ctx, rexKeys, input, at, out)) {
      for (auto &e : out) foldConstant(e);
      return out;
    }
  }
  out.resize(rexKeys.size());
  for (std::size_t i = 0; i < rexKeys.size(); ++i) {
    const auto mr = refOf(rexKeys[i]);
    if (mr.query && mr.expression) compileScalar(out[i], mr, input, projected, 0, agg);
    else {
      auto ctx = makeRexCtx(input, projected, nullptr);
      if (!compileRexNode(ctx, rexKeys[i], input, at, out[i], 0))
        fail(at, "unsupported pure Rex expression in local interpreter");
    }
    foldConstant(out[i]);
  }
  return out;
}
void Interpreter::compatible(const Rows &rows, std::vector<std::size_t> &types, SourceRange at) {
  for (const auto &row : rows) {
    if (row.size() != types.size())
      fail(at, "local operator output shape is inconsistent", DiagnosticCode::InvalidQueryShape);
    step(at, row.size() + 1);
    for (std::size_t i = 0; i < row.size(); ++i) {
      if (isNull(row[i])) continue;
      requireNonText(row[i], at);
      if (types[i] && types[i] != row[i].index())
        fail(at, "local output columns require consistent value types", DiagnosticCode::InvalidQueryShape);
      types[i] = row[i].index();
    }
  }
}
std::vector<std::size_t> Interpreter::numericColumns(const RelNode &n) {
  const auto &query=modelQuery(plan,n.query);
  std::vector<std::size_t> positions;
  if (sqlite || query.projections.size()!=n.outputs.size()) return positions;
  for (std::size_t i=0;i<query.projections.size();++i) {
    const auto &e=exprAt({query.id,query.projections[i].expression});
    step(e.origin);
    if (numericType(plan.program.types.get(e.sqlType))) {
      charge(e.origin,sizeof(std::size_t));
      positions.push_back(i);
    }
  }
  return positions;
}
void Interpreter::normalizeNumericRows(Rows &rows,const std::vector<std::size_t> &positions,SourceRange origin) {
  if (positions.empty()) return;
  for (auto &row:rows) {
    step(origin,positions.size()+1);
    for (auto i:positions) {
      auto &value=row.at(i);
      if (!isNull(value) && !std::holds_alternative<LocalNumeric>(value)) {
        charge(origin,LocalNumeric::storageBytes);
        value=numericValue(value,origin);
      }
    }
  }
}
Rows Interpreter::values(const RelNode &n) {
  const auto width = n.outputs.size();
  rowBudget(n.origin, width, n.valueCount);
  if (n.rexKeys.empty() && !n.valueCount) return {};
  if (n.rexKeys.empty() && !width && n.valueCount == 1) return {LocalRow{}};
  if (!width || n.rexKeys.size() != width * n.valueCount)
    fail(n.origin, "local VALUES shape is inconsistent", DiagnosticCode::InvalidQueryShape);
  Rows out;
  out.reserve(n.valueCount);
  std::size_t index = 0;
  for (std::size_t i = 0; i < n.valueCount; ++i) {
    LocalRow row;
    row.reserve(width);
    for (std::size_t j = 0; j < width; ++j) {
      const RexId rid = n.rexKeys.at(index++);
      Scalar value;
      if (!tryCompileRex(rid, nullptr, nullptr, n.origin, value))
        compileScalar(value, refOf(rid), nullptr, false);
      row.push_back(eval(value, {}));
    }
    out.push_back(std::move(row));
  }
  normalizeNumericRows(out,numericColumns(n),n.origin);
  std::vector<std::size_t> types(width);
  compatible(out,types,n.origin);
  return out;
}
Rows Interpreter::projection(const RelNode &n, const RelNode &input, Rows rows,
                const ComputedBindings *computed) {
  if (!computed && n.rexKeys.size() == 1) {
    const auto mr = refOf(n.rexKeys.front());
    if (mr.query && mr.expression) {
      const auto &key = exprAt(mr);
      const auto qualifiedStar=[&] {
        if (key.name.size()!=2) return false;
        const auto &query=modelQuery(plan,n.query);
        const auto &first=input.outputs.front();
        if (first.query!=n.query || first.table>=query.tables.size()) return false;
        const auto &table=query.tables[first.table];
        return (table.unpivot || table.pivot) && table.alias==key.name.front() &&
            std::all_of(input.outputs.begin(),input.outputs.end(),[&](const auto &field) {
              return field.query==first.query && field.table==first.table;
            });
      };
      if (key.kind == ModelExprKind::Star && !input.outputs.empty() &&
          (key.name.empty() || qualifiedStar()) &&
          n.outputs.size() == input.outputs.size() &&
          std::equal(n.outputs.begin(), n.outputs.end(), input.outputs.begin(), [](const auto &a, const auto &b) {
            return a.query == b.query && a.table == b.table && a.name == b.name;
          })) return rows;
    }
  }
  if (n.rexKeys.size() != n.outputs.size())
    fail(n.origin, "local projection requires explicit output columns");
  const auto expressions = compileKeys(n, input, false, computed);
  rowBudget(n.origin, expressions.size(), rows.size());
  for (auto &row : rows) {
    step(n.origin);
    LocalRow result;
    result.reserve(expressions.size());
    for (const auto &value : expressions)
      result.push_back(eval(value, row));
    row = std::move(result);
  }
  return rows;
}
RexCompileContext Interpreter::makeRexCtx(const RelNode *input, bool projected, const ComputedBindings *agg) {
  return {plan, limits, sqlite, [this](SourceRange at) { step(at); }, [this](SourceRange at, std::size_t n) { charge(at, n); },
      [this](Scalar &t, Instruction e) { instruction(t, std::move(e)); }, [](SourceRange at, std::string m) { fail(at, std::move(m)); },
      [this, input, projected, agg](RexId rid, Scalar &t, std::size_t d) {
        const auto mr = refOf(rid); if (!mr.query || !mr.expression) fail(plan.rex.get(rid).origin, "missing model provenance"); compileScalar(t, mr, input, projected, d, agg); }};
}
bool Interpreter::tryCompileRex(RexId id, const RelNode *input, const ComputedBindings *agg, SourceRange origin, Scalar &out, std::size_t depth) {
  if (agg != nullptr) return false;
  auto ctx = makeRexCtx(input, false, agg); return compileRexNode(ctx, id, input, origin, out, depth);
}
std::vector<Scalar> Interpreter::compileKeys(const RelNode &n, const RelNode &input, bool projected, const ComputedBindings *agg) {
  return compileRexList(n.rexKeys, &input, projected, n.origin, agg);
}
std::vector<Scalar> Interpreter::compilePredicates(const RelNode &n, const RelNode &input, const ComputedBindings *aggregate) {
  if (!sqlite) {
    for (const RexId rid : n.rexPredicates) {
      if (!rid || rid >= plan.rex.nodes.size()) continue;
      const auto mr = refOf(rid);
      if (mr.query && mr.expression) {
        const auto &e = exprAt(mr);
        if (e.type != ValueType::Boolean && e.type != ValueType::Null && e.type != ValueType::Unknown)
          fail(e.origin, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
      } else {
        const auto &rn = plan.rex.get(rid);
        if (rn.typeFamily != TypeFamily::Boolean && rn.typeFamily != TypeFamily::Null && rn.typeFamily != TypeFamily::Unknown)
          fail(rn.origin, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
      }
    }
  }
  return compileRexList(n.rexPredicates, &input, false, n.origin, aggregate);
}
bool Interpreter::matches(const std::vector<Scalar> &expressions, const LocalRow &row) {
  bool kept = true;
  for (const auto &expression : expressions)
    kept &= truth(eval(expression, row), expression.back().origin) == Truth::True;
  return kept;
}
Rows Interpreter::filter(const RelNode &n, const RelNode &input, Rows rows) {
  const auto expressions = compilePredicates(n, input);
  rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
    step(n.origin); return !matches(expressions, row);
  }), rows.end());
  return rows;
}
Rows Interpreter::scalarCalc(const RelNode &n,const RelNode &input,Rows rows) {
  const auto conditions=compilePredicates(n,input);
  const auto projected=compileKeys(n,input,false);
  std::size_t kept=0;
  for (auto &row:rows) {
    step(n.origin);
    if (!matches(conditions,row)) continue;
    auto &target=rows[kept++];
    if (projected.empty()) {
      if (&target!=&row) target=std::move(row);
    } else {
      rowBudget(n.origin,projected.size(),kept);
      LocalRow values;
      values.reserve(projected.size());
      for (const auto &value:projected) values.push_back(eval(value,row));
      target=std::move(values);
    }
  }
  rows.resize(kept);
  return rows;
}
std::optional<std::size_t> Interpreter::scanColumn(ModelRef ref,const RelNode &scan) {
  if (sqlite || scan.kind!=RelKind::Scan || !scan.table || scan.query!=ref.query) return {};
  const auto &q=modelQuery(plan,scan.query);
  if (!q.catalogChecked || *scan.table>=q.tables.size()) return {};
  const auto &binding=q.tables[*scan.table];
  if (binding.pivot || binding.unpivot || !binding.definition) return {};
  const auto &table=*binding.definition;
  const auto &e=exprAt(ref);
  if (!table.complete || table.kind!=ObjectKind::Table || e.kind!=ModelExprKind::Name ||
      !e.binding || e.localSymbol || e.outputColumn || !e.extraOrEmpty().coalescedBindings.empty() ||
      e.binding->scope!=scan.query || e.binding->table!=*scan.table ||
      e.binding->column>=table.columns.size()) return {};
  return e.binding->column;
}
std::optional<std::size_t> Interpreter::scanExactColumn(ModelRef ref,const RelNode &scan,bool allowNumeric) {
  const auto ordinal=scanColumn(ref,scan);
  if (!ordinal) return {};
  const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
  const auto &type=table.columns[*ordinal].sqlType;
  return type && (signedIntegerBits(*type) || (allowNumeric && numericType(*type))) ? ordinal : std::nullopt;
}
std::optional<RelationKeySet> Interpreter::scanMembershipKeys(ModelRef ref,const RelNode &scan) {
  const auto &predicate=exprAt(ref);
  const bool list=predicate.kind==ModelExprKind::In && predicate.value=="IN" &&
                  predicate.operands.size()>1 && predicate.operands.size()<=257;
  const bool quantified=predicate.kind==ModelExprKind::Quantified && predicate.operands.size()==2 &&
                        (predicate.value=="= ANY" || predicate.value=="= SOME");
  if (predicate.query || (!list && !quantified)) return {};
  const auto ordinal=scanExactColumn({ref.query,predicate.operands.front()},scan,false);
  if (!ordinal) return {};
  const auto &type=modelQuery(plan,scan.query).tables[*scan.table].definition->columns[*ordinal].sqlType;
  const auto width=*signedIntegerBits(*type);
  RelationKeySet keys;
  keys.columns.push_back({*ordinal,width});
  const auto add=[&](std::int64_t value) {
    if (!fitsSignedInteger(value,width) ||
        std::any_of(keys.keys.begin(),keys.keys.end(),[&](const auto &key) {return key[0]==value;}))
      return true;
    if (keys.keys.size()==RelationKeySet::maxKeys) return false;
    keys.keys.push_back({value});
    return true;
  };
  if (list) {
    for (std::size_t i=1;i<predicate.operands.size();++i) {
      step(predicate.origin);
      const ModelRef item{ref.query,predicate.operands[i]};
      const auto &expression=exprAt(item);
      if (expression.kind==ModelExprKind::Null) continue;
      if (!signedIntegerBits(plan.program.types.get(expression.sqlType))) return {};
      auto value=exactIntLiteral(item);
      if (const auto *bound=parameterBinding(expression)) {
        if (isNull(*bound)) continue;
        const auto *integer=std::get_if<std::int64_t>(bound);
        if (!integer) return {};
        value=*integer;
      }
      if (!value || !add(*value)) return {};
    }
  } else {
    const ModelRef source{ref.query,predicate.operands.back()};
    const auto &array=exprAt(source);
    const auto &body=array.kind==ModelExprKind::Cast && array.operands.size()==1?
        exprAt({ref.query,array.operands.front()}):array;
    // Bracket arrays and typed NULL do not depend on PostgreSQL's
    // session-specific parsing of textual array values.
    if (body.kind!=ModelExprKind::ArrayConstructor && body.kind!=ModelExprKind::Null) return {};
    const auto sourceRid=arrayRexId(source,predicate.origin);
    if (!sourceRid) return {};
    const auto literal=postgresIntegerArrayLiteral(plan,sourceRid,256,[&](auto work) {step(predicate.origin,work);});
    if (literal.status!=IntegerArrayStatus::Ready) return {};
    for (const auto &value:literal.elements)
      if (value && !add(*value)) return {};
  }
  charge(predicate.origin,sizeof(RelationKeySet)+keys.keys.size()*sizeof(RelationKeySet::Key));
  return keys;
}
std::optional<std::int64_t> Interpreter::scanIntegerLiteral(ModelRef ref) {
  const auto &value=exprAt(ref);
  if (!signedIntegerBits(plan.program.types.get(value.sqlType))) return {};
  if (value.kind==ModelExprKind::Number) return exactIntegerText(value.value);
  if (value.kind==ModelExprKind::Unary && value.operands.size()==1 &&
      (value.value=="+" || value.value=="-")) {
    const auto &literal=exprAt({ref.query,value.operands.front()});
    if (literal.kind==ModelExprKind::Number && literal.value.size()<=19)
      return exactIntegerText(value.value=="-" ? "-"+literal.value : literal.value);
  }
  return {};
}
std::optional<LocalNumeric> Interpreter::scanNumericLiteral(ModelRef ref) {
  const auto &value=exprAt(ref);
  if (!numericType(plan.program.types.get(value.sqlType))) return {};
  if (value.kind==ModelExprKind::Number && value.value.size()<=128)
    return LocalNumeric::parse(value.value);
  if (value.kind==ModelExprKind::Unary && value.operands.size()==1 && (value.value=="+" || value.value=="-")) {
    const auto &literal=exprAt({ref.query,value.operands.front()});
    if (literal.kind==ModelExprKind::Number && literal.value.size()<=128)
      return LocalNumeric::parse(value.value=="-"?"-"+literal.value:literal.value);
  }
  return {};
}
std::optional<RelationPredicate> Interpreter::scanPredicate(ModelRef ref, const RelNode &scan) {
  const auto column=[&](ExprId id) { return scanExactColumn({ref.query,id},scan); };
  const auto &e=exprAt(ref);
  if (e.kind==ModelExprKind::IsNull && e.operands.size()==1 &&
      (e.value=="IS NULL" || e.value=="IS NOT NULL")) {
    const auto index=scanColumn({ref.query,e.operands.front()},scan);
    if (!index) return {};
    return RelationPredicate{*index,e.value=="IS NULL"?RelationPredicateKind::IsNull:RelationPredicateKind::IsNotNull};
  }
  if (e.kind!=ModelExprKind::Binary || e.operands.size()!=2) return {};
  auto index=column(e.operands.front());
  const bool reversed=!index;
  if (reversed) index=column(e.operands[1]);
  if (!index) return {};
  const ModelRef constant{ref.query,e.operands[reversed?0:1]};
  const auto &value=exprAt(constant);
  const auto &type=plan.program.types.get(value.sqlType);
  const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
  const bool numericColumn=numericType(*table.columns[*index].sqlType);
  const auto *bound=parameterBinding(value);
  if (!bound && (signedIntegerBits(type) || (numericColumn && numericType(type))))
    bound=capturedColumn(constant);
  const auto *integer=bound?std::get_if<std::int64_t>(bound):nullptr;
  const auto number=integer?std::optional<std::int64_t>(*integer):scanIntegerLiteral(constant);
  const bool null=value.kind==ModelExprKind::Null || (bound && isNull(*bound));
  std::optional<LocalNumeric> numeric;
  if (numericColumn && !number && !null) {
    if (const auto *decimal=bound?std::get_if<LocalNumeric>(bound):nullptr) numeric=*decimal;
    else numeric=scanNumericLiteral(constant);
  }
  if (!number && !null && !numeric) return {};
  if (numeric) charge(e.origin,LocalNumeric::storageBytes);
  const auto &op = e.value;
  RelationPredicateKind kind;
  if (op == "=") kind = RelationPredicateKind::Equal;
  else if (op == "<>" || op == "!=") kind = RelationPredicateKind::NotEqual;
  else if (op == "<") kind = reversed ? RelationPredicateKind::Greater : RelationPredicateKind::Less;
  else if (op == "<=") kind = reversed ? RelationPredicateKind::GreaterEqual : RelationPredicateKind::LessEqual;
  else if (op == ">") kind = reversed ? RelationPredicateKind::Less : RelationPredicateKind::Greater;
  else if (op == ">=") kind = reversed ? RelationPredicateKind::LessEqual : RelationPredicateKind::GreaterEqual;
  else return {};
  return RelationPredicate{*index,kind,number.value_or(0),null,std::move(numeric)};
}
std::optional<RelationKeySet> Interpreter::scanDisjunctionKeys(ModelRef root,const RelNode &scan) {
  const auto &expression=exprAt(root);
  if (expression.kind!=ModelExprKind::Binary || expression.value!="OR") return {};
  std::optional<RelationKeySet> combined;
  std::vector<ModelRef> pending{root};
  charge(expression.origin,sizeof(ModelRef));
  std::size_t visited=0;
  while (!pending.empty()) {
    if (++visited>2*RelationKeySet::maxKeys-1) return {};
    const auto ref=pending.back();
    pending.pop_back();
    const auto &arm=exprAt(ref);
    step(arm.origin);
    if (arm.kind==ModelExprKind::Binary && arm.value=="OR" && arm.operands.size()==2) {
      charge(arm.origin,2*sizeof(ModelRef));
      pending.push_back({ref.query,arm.operands.back()});
      pending.push_back({ref.query,arm.operands.front()});
      continue;
    }
    auto keys=scanMembershipKeys(ref,scan);
    if (!keys) {
      const auto equal=scanPredicate(ref,scan);
      if (!equal || equal->kind!=RelationPredicateKind::Equal || equal->numericConstant) return {};
      const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
      const auto &type=table.columns.at(equal->column).sqlType;
      const auto width=type?signedIntegerBits(*type):std::nullopt;
      if (!width) return {};
      keys.emplace();
      keys->columns.push_back({equal->column,*width});
      if (!equal->constantIsNull && fitsSignedInteger(equal->constant,*width))
        keys->keys.push_back({equal->constant});
      charge(arm.origin,sizeof(RelationKeySet)+sizeof(RelationKeySet::Column)+
                        keys->keys.size()*sizeof(RelationKeySet::Key));
    }
    if (!combined) {
      combined=std::move(keys);
      continue;
    }
    if (combined->columns.front().ordinal!=keys->columns.front().ordinal) return {};
    for (const auto &key:keys->keys) {
      step(arm.origin,combined->keys.size()+1);
      if (std::find(combined->keys.begin(),combined->keys.end(),key)!=combined->keys.end()) continue;
      if (combined->keys.size()==RelationKeySet::maxKeys) return {};
      charge(arm.origin,sizeof(RelationKeySet::Key));
      combined->keys.push_back(key);
    }
  }
  return combined;
}
std::optional<Interpreter::ScanRestrictions> Interpreter::scanRestrictions(const RelNode &filter, const RelNode &scan,
                                                 bool allowMembership) {
  if (filter.query != scan.query || filter.inputs.size() != 1 || filter.rexPredicates.size() > 64) return {};
  ScanRestrictions out;
  std::map<std::size_t, RelationKeySet> byColumn;
  charge(filter.origin, filter.rexPredicates.size() * sizeof(RelationPredicate));
  for (RexId rid : filter.rexPredicates) {
    step(filter.origin);
    const auto ref = refOf(rid);
    if (!ref.query || !ref.expression) return {};
    if (auto predicate = scanPredicate(ref, scan)) {
      out.predicates.push_back(std::move(*predicate));
      continue;
    }
    auto keys = allowMembership ? scanMembershipKeys(ref, scan) : std::nullopt;
    if (!keys && allowMembership) keys=scanDisjunctionKeys(ref,scan);
    // Only prefilter when every conjunct has a non-throwing supported form.
    if (!keys) return {};
    const auto ordinal = keys->columns.front().ordinal;
    auto [entry, inserted] = byColumn.try_emplace(ordinal, std::move(*keys));
    if (inserted) {
      charge(filter.origin, sizeof(decltype(byColumn)::value_type));
      continue;
    }
    auto &intersection = entry->second.keys;
    intersection.erase(std::remove_if(intersection.begin(), intersection.end(), [&](const auto &key) {
      step(filter.origin, keys->keys.size() + 1);
      return std::find(keys->keys.begin(), keys->keys.end(), key) == keys->keys.end();
    }), intersection.end());
  }
  if (!byColumn.empty()) {
    out.coversAllPredicates = byColumn.size() == 1;
    // One independent key set is enough for a scan hint. Every original
    // conjunct is still evaluated by Filter or Calc after the source read.
    const auto smallest = std::min_element(byColumn.begin(), byColumn.end(), [](const auto &left, const auto &right) {
      return left.second.keys.size() < right.second.keys.size();
    });
    out.keys = std::move(smallest->second);
  }
  return out;
}
Interpreter::JoinPredicates Interpreter::joinScanPredicates(const RelNode &n, const RelNode *where) {
  if (!relations || sqlite || n.inputs.size() != 2 || n.fixedOrder || n.distinct || n.correlated ||
      n.rexPredicates.size() > 64 || (n.join != JoinKind::Inner && n.join != JoinKind::Left &&
                                   n.join != JoinKind::Right && n.join != JoinKind::Cross)) return {};
  const auto &left = plan.nodes.at(n.inputs[0]);
  const auto &right = plan.nodes.at(n.inputs[1]);
  if (left.kind != RelKind::Scan || right.kind != RelKind::Scan || !left.table || !right.table ||
      left.table == right.table || left.query != n.query || right.query != n.query) return {};
  const auto &query = modelQuery(plan, n.query);
  if (!query.catalogChecked) return {};
  const auto int32Column = [&](const ColumnBinding &binding) {
    if (binding.table >= query.tables.size()) return false;
    const auto &table = query.tables[binding.table].definition;
    if (!table || binding.column >= table->columns.size()) return false;
    const auto &type = table->columns[binding.column].sqlType;
    return type && signedIntegerBits(*type) == 32;
  };
  const auto side = [&](ModelRef ref) -> std::optional<std::pair<std::size_t, RelationPredicate>> {
    if (!ref.query || !ref.expression) return {};
    if (auto predicate = scanPredicate(ref, left)) return std::make_pair(0u, *predicate);
    if (auto predicate = scanPredicate(ref, right)) return std::make_pair(1u, *predicate);
    return {};
  };
  JoinPredicates on;
  using ColumnPair = std::array<std::size_t, 2>;
  std::vector<ColumnPair> equalityKeys;
  charge(n.origin, n.rexPredicates.size() * (sizeof(RelationPredicate) + sizeof(ColumnPair)));
  for (RexId rid : n.rexPredicates) {
    step(n.origin);
    const auto ref = refOf(rid);
    if (const auto predicate = side(ref)) {
      const auto i = predicate->first;
      // Preserved-side conditions affect whether a row matches, not
      // whether the outer join emits the preserved row.
      if ((i == 0 && n.join != JoinKind::Left) || (i == 1 && n.join != JoinKind::Right))
        on[i].push_back(predicate->second);
      continue;
    }
    const auto equal = integerEqualityColumns(plan, rid, IntegerEquality::ExactSigned);
    if (ref.query != n.query || !ref.expression || !equal ||
        !((equal->first.table == *left.table && equal->second.table == *right.table) ||
          (equal->second.table == *left.table && equal->first.table == *right.table))) return {};
    const auto &test = exprAt(ref);
    const auto &a = *exprAt({ref.query, test.operands[0]}).binding;
    const auto &b = *exprAt({ref.query, test.operands[1]}).binding;
    if (int32Column(a) && int32Column(b))
      equalityKeys.push_back(a.table == *left.table ? ColumnPair{a.column, b.column}
                                                    : ColumnPair{b.column, a.column});
  }
  JoinPredicates restriction;
  if (where && where->query == n.query && where->rexPredicates.size() <= 64) {
    charge(where->origin, where->rexPredicates.size() * sizeof(RelationPredicate));
    for (RexId rid : where->rexPredicates) {
      step(where->origin);
      const auto predicate = side(refOf(rid));
      if (!predicate) {
        restriction = {};
        break;
      }
      const auto i = predicate->first;
      // Applying WHERE on the null-extended side may manufacture a row
      // that now satisfies the original filter.
      if ((i == 0 && n.join != JoinKind::Right) || (i == 1 && n.join != JoinKind::Left))
        restriction[i].push_back(predicate->second);
    }
  }
  for (std::size_t i = 0; i < on.size(); ++i)
    on[i].insert(on[i].end(), restriction[i].begin(), restriction[i].end());
  const auto add = [&](std::size_t side, RelationPredicate predicate) {
    if (on[side].size() >= 64) return;
    const auto existing = std::any_of(on[side].begin(), on[side].end(), [&](const auto &p) {
      return p.column == predicate.column && p.kind == predicate.kind &&
             p.constant == predicate.constant && p.constantIsNull == predicate.constantIsNull &&
             p.numericConstant == predicate.numericConstant;
    });
    if (!existing) {
      charge(n.origin, sizeof(RelationPredicate));
      on[side].push_back(predicate);
    }
  };
  const std::array originalSizes{on[0].size(), on[1].size()};
  for (std::size_t from = 0; from < on.size(); ++from) {
    const auto to = 1 - from;
    if ((to == 0 && n.join == JoinKind::Left) || (to == 1 && n.join == JoinKind::Right))
      continue;
    for (const auto &key : equalityKeys) {
      for (std::size_t i = 0; i < originalSizes[from] && on[to].size() < 64; ++i) {
        step(n.origin);
        const auto source = on[from][i];
        if (source.column != key[from] || source.kind == RelationPredicateKind::IsNull ||
            source.numericConstant) continue;
        add(to, {key[to], source.kind, source.constant, source.constantIsNull});
      }
    }
  }
  for (const auto &key : equalityKeys) {
    if (n.join != JoinKind::Left) add(0, {key[0], RelationPredicateKind::IsNotNull});
    if (n.join != JoinKind::Right) add(1, {key[1], RelationPredicateKind::IsNotNull});
  }
  return on;
}

} // namespace quesail::sql::optimizer::interpreter_detail
