// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#define QUESAIL_INTERPRETER_IMPL
#include "interpreter_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <locale>
#include <numeric>
#include <sstream>

namespace quesail::sql::optimizer::interpreter_detail {

void Interpreter::emitExpansionRow(Rows &rows,const RelNode &n,const LocalRow &input,
                      LocalValue value,std::size_t ordinal) {
  step(n.origin,n.outputs.size()+1);
  LocalRow row;
  row.reserve(n.outputs.size());
  row.insert(row.end(),input.begin(),input.end());
  row.push_back(std::move(value));
  if (n.withOrdinality) row.push_back(static_cast<std::int64_t>(ordinal));
  rows.push_back(std::move(row));
}
Rows Interpreter::integerSeries(const RelNode &n,std::size_t depth) {
  if (sqlite || n.inputs.empty() || n.rexKeys.size()<2 || n.rexKeys.size()>3)
    fail(n.origin,"invalid local PostgreSQL integer series",DiagnosticCode::InvalidQueryShape);
  const auto &input=plan.nodes.at(n.inputs.front());
  if (n.outputs.size()!=input.outputs.size()+(n.withOrdinality?2:1))
    fail(n.origin,"invalid local integer series output width",DiagnosticCode::InvalidQueryShape);
  const auto expressions=compileRexList(n.rexKeys,&input,false,n.origin);
  const auto source=execute(n.inputs.front(),depth+1);
  Rows rows;
  for (const auto &row:source) {
    std::int64_t values[]{0,0,1};
    bool empty=false;
    for (std::size_t i=0;i<expressions.size();++i) {
      const auto value=eval(expressions[i],row);
      if (const auto *integer=std::get_if<std::int64_t>(&value)) values[i]=*integer;
      else if (isNull(value)) empty=true;
      else fail(n.origin,"local series requires signed integer inputs",DiagnosticCode::InvalidQueryShape);
    }
    if (empty) continue;
    if (!values[2]) fail(n.origin,"PostgreSQL generate_series step size cannot equal zero",DiagnosticCode::InvalidQueryShape);
    const auto count=integerSeriesCount(values[0],values[1],values[2]);
    if (!count || *count>limits.maxRows-rows.size())
      fail(n.origin,"local integer series exceeded its output row budget",DiagnosticCode::ResourceLimit);
    rowBudget(n.origin,n.outputs.size(),static_cast<std::size_t>(*count));
    auto value=values[0];
    for (std::size_t i=0;i<*count;++i) {
      emitExpansionRow(rows,n,row,value,i+1);
      if (i+1<*count) value+=values[2]; // The next value remains within the verified start/stop bounds.
    }
  }
  return rows;
}
Rows Interpreter::unnest(const RelNode &n,std::size_t depth) {
  const auto query=postgresIntegerArrayQuery(plan,n);
  if (sqlite || n.rexKeys.size()!=1 || (n.inputs.size()!=1 && !query))
    fail(n.origin,"invalid local PostgreSQL array expansion",DiagnosticCode::InvalidQueryShape);
  const auto &inputNode=plan.nodes.at(n.inputs.front());
  const auto &input=inputNode.outputs;
  if (n.outputs.size()!=input.size()+(n.withOrdinality?2:1) ||
      !std::equal(input.begin(),input.end(),n.outputs.begin(),[](const auto &a,const auto &b) {
        return a.query==b.query && a.table==b.table && a.name==b.name;
      }))
    fail(n.origin,"local array expansion changes input field identity",DiagnosticCode::InvalidQueryShape);
  if (query) {
    const auto source=execute(n.inputs.front(),depth+1);
    Rows rows;
    for (const auto &inputRow:source) {
      std::optional<SubqueryRows> temporary;
      if (query->correlated)
        temporary.emplace(SubqueryRows{executeDependent(query->root,depth+1,inputNode,inputRow),std::nullopt});
      const auto &items=query->correlated?temporary->rows:subqueryRows(query->root,n.origin,temporary).rows;
      if (items.size()>limits.maxRows-rows.size())
        fail(n.origin,"local UNNEST exceeded its output row budget",DiagnosticCode::ResourceLimit);
      rowBudget(n.origin,n.outputs.size(),items.size());
      std::size_t ordinal=0;
      for (const auto &item:items) {
        if (item.size()!=1 || (!isNull(item.front()) && !std::holds_alternative<std::int64_t>(item.front())))
          fail(n.origin,"local ARRAY query returned a value outside its signed integer type",DiagnosticCode::InvalidQueryShape);
        emitExpansionRow(rows,n,inputRow,item.front(),++ordinal);
      }
    }
    return rows;
  }
  const auto elementBudget=std::min(limits.maxRows,(limits.maxBytes-bytes)/(2*sizeof(std::optional<std::int64_t>)));
  const auto literal=postgresIntegerArrayLiteral(plan,n.rexKeys.front(),elementBudget,
      [&](std::size_t work) { step(n.origin,work); });
  if (literal.status==IntegerArrayStatus::ResourceLimit)
    fail(n.origin,"local array literal exceeds the expansion budget",DiagnosticCode::ResourceLimit);
  if (literal.status!=IntegerArrayStatus::Ready)
    fail(n.origin,"local UNNEST requires a rectangular signed integer array literal or a single-column signed integer ARRAY query");
  charge(n.origin,literal.elements.size()*sizeof(literal.elements.front()));
  const auto source=execute(n.inputs.front(),depth+1);
  const auto count=literal.elements.size();
  if (count && source.size()>limits.maxRows/count)
    fail(n.origin,"local UNNEST exceeded its output row budget",DiagnosticCode::ResourceLimit);
  rowBudget(n.origin,n.outputs.size(),source.size()*count);
  Rows rows;
  rows.reserve(source.size()*count);
  for (const auto &inputRow:source)
    for (std::size_t i=0;i<count;++i) {
      const auto &element=literal.elements[i];
      emitExpansionRow(rows,n,inputRow,element?LocalValue{*element}:LocalValue{std::monostate{}},i+1);
    }
  return rows;
}
std::optional<OperatorInfo> Interpreter::nativeOperator(const ModelExpression &call, RoutineKind kind) const {
  if (call.kind != ModelExprKind::Call || call.extraOrEmpty().window ||
      (call.routineResolved && (sqlite || call.extraOrEmpty().routineSchema != "pg_catalog" ||
       call.routineKind != kind || call.routineVolatility != FunctionVolatility::Immutable)))
    return std::nullopt;
  const auto builtin = builtinOperator(plan.program.sourceDialect, call.name, call.nameQuoted, call.operands.size());
  return builtin && builtin->kind == kind ? builtin : std::nullopt;
}
std::optional<double> Interpreter::literalFraction(ModelRef ref) {
  const auto *value=&exprAt(ref);
  const auto &type=plan.program.types.get(value->sqlType);
  if (value->kind==ModelExprKind::Cast && value->operands.size()==1 &&
      type.family==TypeFamily::Floating && type.bits==64 && !type.arrayDimensions && type.opaqueName.empty())
    value=&exprAt({ref.query,value->operands.front()});
  bool negative=false;
  if (value->kind==ModelExprKind::Unary && value->operands.size()==1 &&
      (value->value=="+" || value->value=="-")) {
    negative=value->value=="-";
    value=&exprAt({ref.query,value->operands.front()});
  }
  if (value->kind==ModelExprKind::Null) return {};
  if (value->kind!=ModelExprKind::Number || value->value.size()>128)
    fail(value->origin,"local discrete percentile needs a bounded numeric literal or NULL fraction");
  std::istringstream input(value->value);
  input.imbue(std::locale::classic());
  double fraction=0;
  if (!(input>>fraction) || !input.eof())
    fail(value->origin,"discrete percentile fraction is outside the supported double precision range");
  return negative?-fraction:fraction;
}
Interpreter::AggregateTerm Interpreter::aggregateTerm(ModelRef ref, const ModelExpression &expression,
                            const ModelExpression &call, AggregateKind kind,
                            const RelNode &input, const ComputedBindings *bindings) {
  const bool percentile=kind==AggregateKind::PercentileDisc;
  const bool emptyCount=sqlite && kind==AggregateKind::Count && call.operands.empty() && !call.distinct;
  if (!emptyCount && call.operands.size() != (percentile?2u:1u))
    fail(expression.origin, "local aggregate requires one exact scalar");
  AggregateTerm term{kind, expression.origin, {}, {}, call.distinct, false, {}};
  if (!capturedRows.empty() && !bindings) {
    // PostgreSQL can attach an aggregate that uses only outer variables
    // to an enclosing query block. The local operator owns only this block.
    std::vector<ExprId> pending{ref.expression};
    while (!pending.empty()) {
      const auto &part=exprAt({ref.query,pending.back()});
      pending.pop_back();
      step(part.origin);
      if (part.query || (part.binding && part.binding->scope!=ref.query))
        fail(part.origin,"local aggregate requires arguments owned by its query block");
      pending.insert(pending.end(),part.operands.begin(),part.operands.end());
    }
  }
  if (!emptyCount) {
    const ModelRef argument{ref.query, call.operands.back()};
    const auto &arg = exprAt(argument);
    const auto &argumentType=plan.program.types.get(arg.sqlType);
    if (!sqlite && kind==AggregateKind::Sum &&
        (signedIntegerBits(argumentType)==64 || numericType(argumentType)))
      term.kind=AggregateKind::SumNumeric;
    if (kind==AggregateKind::Average &&
        (sqlite || (!signedIntegerBits(argumentType) && !numericType(argumentType))))
      fail(arg.origin,"local AVG requires an exact PostgreSQL integer or numeric input");
    if (kind==AggregateKind::Mode || percentile) {
      if (!call.extraOrEmpty().withinGroup || !signedIntegerBits(argumentType))
        fail(arg.origin,"local ordered-set aggregate requires a signed PostgreSQL integer ordering value");
      term.descending=call.extraOrEmpty().withinGroup->descending;
      if (percentile) term.fraction=literalFraction({ref.query,call.operands.front()});
    }
    if (arg.kind != ModelExprKind::Star) {
      if (!sqlite && kind != AggregateKind::Count && arg.type == ValueType::Boolean)
        fail(arg.origin, "local PostgreSQL SUM/MIN/MAX requires an integer input");
      compileScalar(term.argument, argument, &input, false, 0, bindings);
    } else if (kind != AggregateKind::Count || call.distinct || arg.name.size() > 1) {
      fail(arg.origin, "local wildcard aggregate requires COUNT(*)");
    }
  }
  if (expression.kind == ModelExprKind::AggregateFilter) {
    if (expression.operands.size() != 2)
      fail(expression.origin, "invalid aggregate FILTER shape", DiagnosticCode::InvalidQueryShape);
    const ModelRef refFilter{ref.query, expression.operands.back()};
    const auto &predicate = exprAt(refFilter);
    if (!sqlite && predicate.type != ValueType::Boolean && predicate.type != ValueType::Null &&
        predicate.type != ValueType::Unknown)
      fail(predicate.origin, "aggregate FILTER requires a Boolean predicate", DiagnosticCode::InvalidQueryShape);
    compileScalar(term.filter, refFilter, &input, false, 0, bindings);
  }
  return term;
}
std::vector<Interpreter::AggregateTerm> Interpreter::aggregateTerms(const RelNode &project, const RelNode *having,
    const RelNode &input, ComputedBindings &bindings, std::vector<ModelRef> &grouping) {
  const auto &query = modelQuery(plan, project.query);
  std::vector<ModelRef> work;
  for (RexId rid : project.rexKeys) pushRexWork(rid, work);
  if (having) for (RexId rid : having->rexPredicates) pushRexWork(rid, work);
  std::set<ExprId> visited;
  std::vector<AggregateTerm> terms;
  while (!work.empty()) {
    const auto ref = work.back();
    work.pop_back();
    if (ref.query != query.id) fail(project.origin, "aggregate term is outside the query block");
    const auto &expression = exprAt(ref);
    step(expression.origin);
    if (!visited.insert(ref.expression).second) continue;
    if (expression.kind == ModelExprKind::Window && !expression.operands.empty()) {
      const auto &base = exprAt({query.id, expression.operands.front()});
      const bool filtered = base.kind == ModelExprKind::AggregateFilter && base.operands.size() == 2;
      const auto &call = filtered ? exprAt({query.id, base.operands.front()}) : base;
      for (auto child : call.operands) work.push_back({query.id, child});
      if (filtered) work.push_back({query.id, base.operands.back()});
      for (auto child = expression.operands.begin() + 1; child != expression.operands.end(); ++child)
        work.push_back({query.id, *child});
      continue;
    }
    const bool filtered = expression.kind == ModelExprKind::AggregateFilter;
    if (filtered && expression.operands.size() != 2)
      fail(expression.origin, "invalid aggregate FILTER shape", DiagnosticCode::InvalidQueryShape);
    const auto &call = filtered ? exprAt({query.id, expression.operands.front()}) : expression;
    if (!sqlite && !filtered) {
      const auto scalar = nativeOperator(call, RoutineKind::Scalar);
      if (scalar && scalar->name == "GROUPING") {
        charge(expression.origin, sizeof(ModelRef));
        grouping.push_back(ref);
        continue;
      }
    }
    const auto builtin = nativeOperator(call, RoutineKind::Aggregate);
    if (!builtin) {
      for (auto child : expression.operands) work.push_back({query.id, child});
      continue;
    }
    const auto &name = builtin->name;
    const bool mode=name=="MODE" && call.extraOrEmpty().withinGroup;
    const bool percentile=name=="PERCENTILE_DISC" && call.extraOrEmpty().withinGroup;
    const bool emptyCount=sqlite && name=="COUNT" && call.operands.empty() && !call.distinct;
    if ((!emptyCount && call.operands.size()!=(percentile?2u:1u)) ||
        (!mode && !percentile && name!="COUNT" && name!="SUM" && name!="AVG" && name!="MIN" && name!="MAX"))
      fail(expression.origin,"local aggregate requires a supported function of one exact scalar");
    const auto kind=percentile?AggregateKind::PercentileDisc:mode?AggregateKind::Mode:
        name=="COUNT"?AggregateKind::Count:name=="SUM"?AggregateKind::Sum:
        name=="AVG"?AggregateKind::Average:name=="MIN"?AggregateKind::Min:AggregateKind::Max;
    charge(expression.origin, sizeof(AggregateTerm) + 2 * sizeof(std::size_t));
    bindings.terms.emplace(ref.expression, input.outputs.size() + terms.size());
    terms.push_back(aggregateTerm(ref, expression, call, kind, input));
  }
  return terms;
}
void Interpreter::accumulate(const AggregateTerm &term, Accumulator &result, const LocalRow &row) {
  auto host = evalHost();
  interpreter_eval_detail::accumulate(host, term, result, row);
}
LocalValue Interpreter::finishAggregate(const AggregateTerm &term, const Accumulator &state) {
  auto host = evalHost();
  return interpreter_eval_detail::finishAggregate(host, term, state);
}
std::pair<const RelNode *, const RelNode *> Interpreter::groupedInput(const RelNode &input) const {
  if (input.kind == RelKind::Aggregate && !input.distinct) return {&input, nullptr};
  if (input.kind == RelKind::Filter && !input.inputs.empty()) {
    const auto &group = plan.nodes.at(input.inputs.front());
    if (group.kind == RelKind::Aggregate && !group.distinct) return {&group, &input};
  }
  return {nullptr, nullptr};
}
std::size_t Interpreter::groupingSlot(ModelRef ref, const RelNode &input) {
  const auto &query = modelQuery(plan, ref.query);
  const auto *key = &exprAt(ref);
  if (key->outputColumn && *key->outputColumn < query.projections.size())
    key = &exprAt({query.id, query.projections[*key->outputColumn].expression});
  step(key->origin, input.outputs.size() + 1);
  if (key->kind != ModelExprKind::Name)
    fail(key->origin, "local GROUP BY requires directly bound columns");
  return binding(*key, &input);
}
Interpreter::GroupedRows Interpreter::aggregateRows(const RelNode &project, const RelNode &aggregate,
                          const RelNode *having, std::size_t depth) {
  if (aggregate.query != project.query || aggregate.inputs.size() != 1 ||
      (sqlite && !aggregate.rexGroupingSets.empty()) || (having && having->query != project.query) ||
      project.rexKeys.size() != project.outputs.size())
    fail(project.origin, "local aggregation requires explicit projection and simple grouping columns");
  if (having) checkScalarDependencies(*having, 1);
  const auto &input = plan.nodes.at(aggregate.inputs.front());
  ComputedBindings bindings{project.query, {}, std::set<std::size_t>{}};
  for (RexId rid : aggregate.rexKeys) {
    const auto slot = groupingSlot(refOf(rid), input);
    if (bindings.groupedColumns->insert(slot).second)
      charge(aggregate.origin, sizeof(std::size_t) + 3 * sizeof(void *));
  }
  std::vector<ModelRef> grouping;
  const auto terms = aggregateTerms(project, having, input, bindings, grouping);
  std::vector<std::vector<std::size_t>> maskColumns;
  const auto maskBase = input.outputs.size() + terms.size();
  for (auto ref : grouping) {
    const auto &call = exprAt(ref);
    if (call.operands.empty() || call.operands.size() > 31)
      fail(call.origin, "invalid GROUPING column count", DiagnosticCode::InvalidQueryShape);
    charge(call.origin, sizeof(std::vector<std::size_t>) + (2 + call.operands.size()) * sizeof(std::size_t));
    std::vector<std::size_t> columns;
    for (auto id : call.operands) {
      const auto slot = groupingSlot({ref.query, id}, input);
      if (!bindings.groupedColumns->count(slot))
        fail(call.origin, "GROUPING argument is outside the grouping columns", DiagnosticCode::InvalidQueryShape);
      columns.push_back(slot);
    }
    bindings.terms.emplace(ref.expression, maskBase + maskColumns.size());
    maskColumns.push_back(std::move(columns));
  }
  const auto restrictions = having ? compilePredicates(*having, input, &bindings) : std::vector<Scalar>{};
  const auto source = execute(aggregate.inputs.front(), depth + 1);
  Rows output;
  const auto width = maskBase + maskColumns.size();
  const auto appendGroups = [&](const std::vector<std::size_t> &slots) {
    std::map<LocalRow, std::vector<Accumulator>> groups;
    const auto createGroup = [&](const LocalRow &key) -> std::vector<Accumulator> & {
      if (groups.size() >= limits.maxRows)
        fail(aggregate.origin, "local grouping exceeds its row budget", DiagnosticCode::ResourceLimit);
      charge(project.origin, sizeof(LocalRow) + key.size() * sizeof(LocalValue) +
                             terms.size() * sizeof(Accumulator) + 4 * sizeof(void *));
      return groups.try_emplace(key, terms.size()).first->second;
    };
    if (slots.empty()) createGroup({});
    charge(project.origin, slots.size() * sizeof(LocalValue) + maskColumns.size() * sizeof(std::int64_t));
    LocalRow key(slots.size());
    for (const auto &row : source) {
      step(project.origin, slots.size() + 1);
      for (std::size_t i = 0; i < slots.size(); ++i) {
        key[i] = row.at(slots[i]);
        requireNonText(key[i], aggregate.origin);
      }
      const auto group = groups.find(key);
      auto &values = group == groups.end() ? createGroup(key) : group->second;
      for (std::size_t i = 0; i < terms.size(); ++i) accumulate(terms[i], values[i], row);
    }
    std::vector<std::int64_t> masks;
    for (const auto &columns : maskColumns) {
      std::int64_t mask = 0;
      for (auto slot : columns) {
        step(project.origin);
        mask = mask * 2 + !std::binary_search(slots.begin(), slots.end(), slot);
      }
      masks.push_back(mask);
    }
    rowBudget(project.origin, width, groups.size());
    for (const auto &[group, values] : groups) {
      step(project.origin, slots.size() + terms.size() + masks.size() + 1);
      LocalRow groupRow(width);
      for (std::size_t i = 0; i < slots.size(); ++i) groupRow[slots[i]] = group[i];
      for (std::size_t i=0;i<terms.size();++i)
        groupRow[input.outputs.size()+i]=finishAggregate(terms[i],values[i]);
      for (std::size_t i = 0; i < masks.size(); ++i) groupRow[maskBase + i] = masks[i];
      if (!matches(restrictions, groupRow)) continue;
      if (output.size() >= limits.maxRows)
        fail(aggregate.origin, "local grouping sets exceed their combined row budget", DiagnosticCode::ResourceLimit);
      output.push_back(std::move(groupRow));
    }
  };
  if (aggregate.rexGroupingSets.empty()) {
    charge(aggregate.origin, bindings.groupedColumns->size() * sizeof(std::size_t));
    const std::vector<std::size_t> slots(bindings.groupedColumns->begin(), bindings.groupedColumns->end());
    appendGroups(slots);
  } else for (const auto &set : aggregate.rexGroupingSets) {
    charge(aggregate.origin, set.size() * sizeof(std::size_t));
    std::vector<std::size_t> slots;
    for (RexId rid : set) slots.push_back(groupingSlot(refOf(rid), input));
    std::sort(slots.begin(), slots.end());
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
    appendGroups(slots);
  }
  return {input, std::move(bindings), std::move(output)};
}
std::size_t Interpreter::windowIntegerArgument(ModelRef ref, bool allowZero) {
  const auto &arg = exprAt(ref);
  const auto *message = allowZero ? "local window offset requires a nonnegative 32-bit integer literal"
                                  : "local window position requires a positive 32-bit integer literal";
  if (arg.kind != ModelExprKind::Number)
    fail(arg.origin, message);
  const auto number = integer(arg.value, arg.origin);
  if (!int32(number) || number < (allowZero ? 0 : 1))
    fail(arg.origin, message);
  return static_cast<std::size_t>(number);
}
void Interpreter::compileWindowInteger(Scalar &output,ModelRef ref,const RelNode &input,
                          const ComputedBindings &bindings,std::string_view operation) {
  const auto &argument=exprAt(ref);
  const auto bits=signedIntegerBits(plan.program.types.get(argument.sqlType));
  if (argument.kind!=ModelExprKind::Null && (!bits || *bits>32))
    fail(argument.origin,"local PostgreSQL "+std::string(operation)+" requires a signed integer argument");
  compileScalar(output,ref,&input,false,0,&bindings);
}
std::optional<std::int64_t> Interpreter::windowIntegerValue(const Scalar &expression,const LocalRow &row,
                                              std::string_view operation) {
  const auto value=eval(expression,row);
  if (isNull(value)) return {};
  const auto number=std::get_if<std::int64_t>(&value);
  if (!number || !int32(*number))
    fail(expression.back().origin,"local "+std::string(operation)+" exceeded the signed integer range",
         DiagnosticCode::InvalidQueryShape);
  return *number;
}
Scalar Interpreter::directWindowValue(ModelRef ref, const RelNode &input, const ComputedBindings &bindings) {
  Scalar scalar;
  compileScalar(scalar, ref, &input, false, 0, &bindings);
  if (scalar.size() != 1 || (scalar.front().op != Op::Load && scalar.front().op != Op::Literal))
    fail(exprAt(ref).origin, "local window value requires a literal or an already computed input");
  return scalar;
}
Interpreter::WindowFrame Interpreter::windowFrame(ModelRef ref, const ModelExpression &e, std::size_t offset) {
  const auto &spec = *e.extraOrEmpty().window;
  if (spec.frameUnit.empty() && offset == e.operands.size()) return {};
  if (spec.frameUnit != "ROWS" && spec.frameUnit != "GROUPS" && spec.frameUnit != "RANGE")
    fail(e.origin, "invalid local window frame unit", DiagnosticCode::InvalidQueryShape);
  auto bound = [&](WindowBound kind) -> FrameBound {
    if (kind != WindowBound::Preceding && kind != WindowBound::Following)
      return {kind == WindowBound::None ? WindowBound::CurrentRow : kind};
    if (offset >= e.operands.size())
      fail(e.origin, "missing local window frame offset", DiagnosticCode::InvalidQueryShape);
    Scalar scalar;
    compileScalar(scalar, {ref.query, e.operands[offset++]}, nullptr, false);
    const auto value = eval(scalar, {});
    const auto integer = std::get_if<std::int64_t>(&value);
    if (!integer || *integer < 0)
      fail(scalar.back().origin, "local window offset requires a nonnegative exact integer");
    if (spec.frameUnit == "RANGE" && !int32(*integer))
      fail(scalar.back().origin, "local RANGE offsets require a nonnegative 32-bit integer");
    return {kind, static_cast<std::uint64_t>(*integer)};
  };
  WindowFrame frame{spec.frameUnit == "ROWS" ? FrameUnit::Rows : FrameUnit::Peers,
                    bound(spec.start), bound(spec.end), spec.exclusion};
  if (offset != e.operands.size())
    fail(e.origin, "invalid local window frame offset count", DiagnosticCode::InvalidQueryShape);
  const auto boundedOffset = [](FrameBound b) {
    return b.kind == WindowBound::Preceding || b.kind == WindowBound::Following;
  };
  if (spec.frameUnit == "RANGE" && (boundedOffset(frame.start) || boundedOffset(frame.end))) {
    if (spec.ordering.size() != 1)
      fail(e.origin, "local RANGE offsets require one ORDER BY key", DiagnosticCode::InvalidQueryShape);
    frame.unit = FrameUnit::NumericRange;
  }
  return frame;
}
Interpreter::WindowTerm Interpreter::windowTerm(ModelRef ref, const ModelExpression &e, const RelNode &input,
                      const ComputedBindings &bindings) {
  if (!e.extraOrEmpty().window || e.operands.size() < 1 + e.extraOrEmpty().window->partitions + e.extraOrEmpty().window->ordering.size())
    fail(e.origin, "invalid local window shape", DiagnosticCode::InvalidQueryShape);
  const auto &base = exprAt({ref.query, e.operands.front()});
  const bool filtered = base.kind == ModelExprKind::AggregateFilter && base.operands.size() == 2;
  const auto &call = filtered ? exprAt({ref.query, base.operands.front()}) : base;
  WindowTerm term{Ranking::RowNumber, e.origin, {}, {}, {}, {}, {}};
  term.ignoreNulls = e.extraOrEmpty().windowNullTreatment && e.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore;
  const auto frameOffset = 1 + e.extraOrEmpty().window->partitions + e.extraOrEmpty().window->ordering.size();
  const bool defaultFrame = e.extraOrEmpty().window->frameUnit.empty() && e.extraOrEmpty().window->exclusion == WindowExclusion::None &&
                            frameOffset == e.operands.size();
  const auto window = !filtered && !call.distinct ? nativeOperator(call, RoutineKind::Window) : std::nullopt;
  if (window && (window->name == "ROW_NUMBER" || window->name == "RANK" ||
                 window->name == "DENSE_RANK" || window->name == "NTILE")) {
    if (!defaultFrame)
      fail(e.origin, "local ranking currently requires an implicit frame");
    if (window->name == "NTILE") {
      TileBuckets buckets;
      const ModelRef count{ref.query,call.operands.front()};
      if (sqlite) buckets.count=windowIntegerArgument(count);
      else compileWindowInteger(buckets.countExpression,count,input,bindings,"NTILE");
      term.function=std::move(buckets);
    } else
      term.function = window->name == "ROW_NUMBER" ? Ranking::RowNumber :
                      window->name == "RANK" ? Ranking::Rank : Ranking::DenseRank;
  } else if (window && (window->name == "FIRST_VALUE" || window->name == "LAST_VALUE" ||
                        window->name == "NTH_VALUE")) {
    FrameValue value;
    value.value = directWindowValue({ref.query, call.operands.front()}, input, bindings);
    if (window->name == "NTH_VALUE") {
      const ModelRef position{ref.query,call.operands[1]};
      if (sqlite) value.position=windowIntegerArgument(position);
      else compileWindowInteger(value.positionExpression,position,input,bindings,"NTH_VALUE");
    }
    value.fromEnd = window->name == "LAST_VALUE";
    term.function = std::move(value);
    term.frame = windowFrame(ref, e, frameOffset);
  } else if (window && (window->name == "LAG" || window->name == "LEAD")) {
    if (!defaultFrame)
      fail(e.origin, "local LAG and LEAD currently require an implicit frame");
    OffsetValue value;
    const ModelRef refValue{ref.query, call.operands.front()};
    value.value = directWindowValue(refValue, input, bindings);
    value.following = window->name == "LEAD";
    if (call.operands.size() >= 2) {
      const ModelRef offset{ref.query,call.operands[1]};
      if (sqlite) value.offset=windowIntegerArgument(offset,true);
      else compileWindowInteger(value.offsetExpression,offset,input,bindings,"LAG/LEAD offset");
    }
    if (call.operands.size() == 3) {
      const ModelRef refDefault{ref.query, call.operands[2]};
      const auto &argument = exprAt(refValue);
      const auto &fallback = exprAt(refDefault);
      const auto supported = [](ValueType type) {
        return type == ValueType::Null || type == ValueType::Integer || type == ValueType::Boolean;
      };
      if (!sqlite && (!supported(argument.type) || !supported(fallback.type) ||
          (argument.type != fallback.type && argument.type != ValueType::Null && fallback.type != ValueType::Null)))
        fail(fallback.origin, "local PostgreSQL LAG and LEAD need compatible exact value and default types");
      value.fallback = directWindowValue(refDefault, input, bindings);
    }
    term.function = std::move(value);
  } else {
    const auto aggregate = nativeOperator(call, RoutineKind::Aggregate);
    if (!aggregate || call.distinct ||
        (aggregate->name!="COUNT" && aggregate->name!="SUM" && aggregate->name!="AVG" &&
         aggregate->name!="MIN" && aggregate->name!="MAX"))
      fail(e.origin,"this window function is unavailable in local execution");
    const auto kind=aggregate->name=="COUNT"?AggregateKind::Count:
        aggregate->name=="AVG"?AggregateKind::Average:aggregate->name=="MIN"?AggregateKind::Min:
        aggregate->name=="MAX"?AggregateKind::Max:AggregateKind::Sum;
    if (!sqlite && (kind==AggregateKind::Min || kind==AggregateKind::Max) && call.operands.size()==1) {
      const auto &argument=exprAt({ref.query,call.operands.front()});
      if (argument.kind!=ModelExprKind::Null && !signedIntegerBits(plan.program.types.get(argument.sqlType)))
        fail(argument.origin,"local window MIN/MAX requires a signed integer input");
    }
    term.function=aggregateTerm(ref,base,call,kind,input,&bindings);
    term.frame = windowFrame(ref, e, frameOffset);
  }
  std::vector<ModelRef> partitions, ordering;
  for (std::size_t i = 0; i < e.extraOrEmpty().window->partitions; ++i)
    partitions.push_back({ref.query, e.operands[1 + i]});
  for (std::size_t i = 0; i < e.extraOrEmpty().window->ordering.size(); ++i) {
    ordering.push_back({ref.query, e.operands[1 + e.extraOrEmpty().window->partitions + i]});
    term.descending.push_back(e.extraOrEmpty().window->ordering[i].descending);
    term.nullOrdering.push_back(e.extraOrEmpty().window->ordering[i].nulls);
  }
  term.partition = compileAll(partitions, &input, false, e.origin, &bindings);
  term.order = compileAll(ordering, &input, false, e.origin, &bindings);
  return term;
}
Interpreter::WindowOrder Interpreter::orderWindow(const WindowTerm &term,const Rows &rows) {
  WindowOrder result{evaluateKeys(term.partition,rows,term.origin),
                     evaluateKeys(term.order,rows,term.origin),{}};
  charge(term.origin, rows.size() * sizeof(std::size_t));
  result.order.resize(rows.size());
  std::iota(result.order.begin(),result.order.end(),std::size_t{0});
  if (!term.partition.empty() || !term.order.empty()) {
    std::stable_sort(result.order.begin(),result.order.end(),[&](auto left,auto right) {
      step(term.origin,term.partition.size()+1);
      if (result.partitions[left]!=result.partitions[right])
        return result.partitions[left]<result.partitions[right];
      return orderedBefore(result.keys[left],result.keys[right],term.descending,term.nullOrdering,term.origin);
    });
  }
  return result;
}
void Interpreter::windowRows(const WindowTerm &term, const WindowOrder &layout, Rows &rows, std::size_t slot) {
  auto host = evalHost();
  interpreter_eval_detail::windowRows(host, term, layout, rows, slot);
}
Rows Interpreter::windowProjection(const RelNode &project, const RelNode &window, std::size_t depth) {
  if (window.query != project.query || window.inputs.size() != 1)
    fail(window.origin, "local window requires one independent input");
  const auto &input = plan.nodes.at(window.inputs.front());
  const auto [group, having] = groupedInput(input);
  auto data = group ? aggregateRows(project, *group, having, depth + 1 + bool(having)) :
      GroupedRows{input, {project.query, {}, std::nullopt}, execute(window.inputs.front(), depth + 1)};
  auto &bindings = data.bindings;
  auto &rows = data.rows;
  const auto width = data.schema.outputs.size() + bindings.terms.size();
  std::vector<WindowTerm> terms;
  std::vector<ModelRef> work;
  for (RexId rid : project.rexKeys) pushRexWork(rid, work);
  std::set<ExprId> visited;
  while (!work.empty()) {
    const auto ref = work.back();
    work.pop_back();
    const auto &e = exprAt(ref);
    step(e.origin);
    if (ref.query != project.query || !visited.insert(ref.expression).second) continue;
    if (e.kind == ModelExprKind::Window) {
      charge(e.origin, sizeof(WindowTerm) + 2 * sizeof(std::size_t));
      terms.push_back(windowTerm(ref, e, data.schema, bindings));
      bindings.terms.emplace(ref.expression, width + terms.size() - 1);
    } else {
      for (auto arg : e.operands) work.push_back({ref.query, arg});
    }
  }
  rowBudget(window.origin, width + terms.size(), rows.size());
  for (auto &row : rows) row.resize(width + terms.size());
  std::vector<bool> completed(terms.size());
  charge(window.origin,completed.size());
  for (const auto &group:window.windowGroups) {
    std::optional<WindowOrder> order;
    for (RexId rid:group.functions) {
      step(window.origin);
      const auto ref=refOf(rid);
      if (ref.query!=project.query) continue;
      const auto slot=bindings.terms.find(ref.expression);
      if (slot==bindings.terms.end() || slot->second<width || slot->second-width>=terms.size()) continue;
      const auto term=slot->second-width;
      if (completed[term]) continue;
      terms[term].sumZero=std::any_of(window.nonNullWindowSums.begin(),window.nonNullWindowSums.end(),
          [&](RexId proof){return rexSameRef(plan,proof,rid);});
      if (!order) order=orderWindow(terms[term],rows);
      windowRows(terms[term],*order,rows,slot->second);
      completed[term]=true;
    }
  }
  for (std::size_t i=0;i<terms.size();++i)
    if (!completed[i]) windowRows(terms[i],orderWindow(terms[i],rows),rows,width+i);
  return projection(project, data.schema, std::move(rows), &bindings);
}
Rows Interpreter::unpivot(const RelNode &node,const ModelStatement &query,std::size_t depth) {
  if (sqlite || !node.table || *node.table>=query.tables.size() || node.inputs.size()!=1)
    fail(node.origin,"invalid local UNPIVOT relation");
  const auto &table=query.tables[*node.table];
  const auto &shape=table.unpivot;
  if (!shape || !table.unpivotInput || !table.definition || !table.definition->complete ||
      shape->measures.empty() || shape->descriptors.empty() || shape->inputs.empty() ||
      shape->inputOrdinals.size()!=shape->inputs.size() ||
      node.outputs.size()!=shape->retainedOrdinals.size()+shape->descriptors.size()+shape->measures.size())
    fail(node.origin,"local UNPIVOT requires a resolved row input");
  const auto firstMeasure=shape->retainedOrdinals.size()+shape->descriptors.size();
  for (std::size_t i=firstMeasure;i<node.outputs.size();++i) {
    const auto &type=table.definition->columns.at(i).sqlType;
    if (!type || !signedIntegerBits(*type))
      fail(node.origin,"local UNPIVOT requires verified signed integer measures");
  }
  charge(node.origin,shape->inputs.size()*(sizeof(LocalRow)+shape->descriptors.size()*sizeof(LocalValue)));
  std::vector<LocalRow> labels;
  for (std::size_t i=0;i<shape->inputs.size();++i) {
    const auto &input=shape->inputs[i];
    if (shape->inputOrdinals[i].size()!=shape->measures.size() || input.columns.size()!=shape->measures.size() ||
        (!input.labels.empty() && input.labels.size()!=shape->descriptors.size()))
      fail(input.origin,"invalid local UNPIVOT branch",DiagnosticCode::InvalidQueryShape);
    LocalRow row;
    if (input.labels.empty()) {
      auto label=unpivotDefaultLabel(input.columns);
      charge(input.origin,sizeof(std::string)+label.size());
      row.assign(shape->descriptors.size(),LocalText(std::move(label)));
    } else {
      for (auto id:input.labels) {
        step(input.origin);
        const auto &value=exprAt({query.id,id});
        if (value.kind==ModelExprKind::String) {
          charge(value.origin,sizeof(std::string)+value.value.size());
          row.emplace_back(LocalText(value.value));
        } else if (value.kind==ModelExprKind::Null) {
          row.emplace_back();
        } else {
          fail(value.origin,"local UNPIVOT requires text or NULL labels");
        }
      }
    }
    labels.push_back(std::move(row));
  }
  auto source=execute(node.inputs.front(),depth+1);
  Rows output;
  const bool include=shape->includeNulls.value_or(false);
  for (const auto &row:source)
    for (std::size_t i=0;i<shape->inputOrdinals.size();++i) {
      const auto &measures=shape->inputOrdinals[i];
      bool anyValue=false;
      for (auto ordinal:measures) {
        step(node.origin);
        const auto &value=row.at(ordinal);
        if (isNull(value)) continue;
        if (!std::holds_alternative<std::int64_t>(value))
          fail(node.origin,"local UNPIVOT received a noninteger measure",DiagnosticCode::InvalidQueryShape);
        anyValue=true;
      }
      if (!include && !anyValue) continue;
      if (output.size()==limits.maxRows)
        fail(node.origin,"local UNPIVOT expansion exceeded the row budget",DiagnosticCode::ResourceLimit);
      rowBudget(node.origin,node.outputs.size(),1);
      LocalRow result;
      result.reserve(node.outputs.size());
      for (auto column:shape->retainedOrdinals) result.push_back(row.at(column));
      result.insert(result.end(),labels[i].begin(),labels[i].end());
      for (auto ordinal:measures) result.push_back(row.at(ordinal));
      output.push_back(std::move(result));
    }
  return output;
}
Rows Interpreter::pivot(const RelNode &node,const ModelStatement &query,std::size_t depth) {
  if (sqlite || !node.table || *node.table>=query.tables.size() || node.inputs.size()!=1)
    fail(node.origin,"invalid local PIVOT relation");
  const auto &table=query.tables[*node.table];
  const auto &shape=table.pivot;
  if (!shape || !table.definition || !table.definition->complete ||
      !table.pivotInput || shape->axisOrdinals.empty() || shape->buckets.empty() ||
      node.outputs.size()!=shape->groupingOrdinals.size()+shape->buckets.size())
    fail(node.origin,"local PIVOT needs a resolved input relation");
  const auto &fields=table.pivotInput->columns;
  for (auto axis:shape->axisOrdinals) {
    step(node.origin);
    if (axis>=fields.size() || !fields[axis].sqlType || !signedIntegerBits(*fields[axis].sqlType))
      fail(node.origin,"local PIVOT requires verified signed integer axes");
  }
  auto kind=AggregateKind::Count;
  if (shape->aggregate=="SUM") kind=AggregateKind::Sum;
  else if (shape->aggregate=="AVG") kind=AggregateKind::Average;
  else if (shape->aggregate=="MIN") kind=AggregateKind::Min;
  else if (shape->aggregate=="MAX") kind=AggregateKind::Max;
  else if (shape->aggregate!="COUNT") fail(shape->origin,"unsupported local PIVOT aggregate");
  AggregateTerm term{kind,shape->argumentOrigin,{},{},false,false,{}};
  if (shape->argumentOrdinal) {
    const auto column=*shape->argumentOrdinal;
    if (column>=fields.size())
      fail(shape->argumentOrigin,"invalid local PIVOT aggregate input",DiagnosticCode::InvalidQueryShape);
    if (kind!=AggregateKind::Count) {
      const auto &type=fields[column].sqlType;
      if (!type || (!signedIntegerBits(*type) && !numericType(*type)))
        fail(shape->argumentOrigin,"local PIVOT numeric aggregates require exact input types");
      if (kind==AggregateKind::Sum && (signedIntegerBits(*type)==64 || numericType(*type)))
        term.kind=AggregateKind::SumNumeric;
    }
    instruction(term.argument,{Op::Load,shape->argumentOrigin,{},column});
  } else if (kind!=AggregateKind::Count) {
    fail(shape->argumentOrigin,"local PIVOT aggregate input is missing",DiagnosticCode::InvalidQueryShape);
  }
  using AxisKey=std::vector<std::int64_t>;
  std::map<AxisKey,std::vector<std::size_t>> buckets;
  AxisKey axisKey(shape->axisOrdinals.size());
  charge(node.origin,axisKey.size()*sizeof(std::int64_t));
  const auto lookupKey=[&](auto valueAt) {
    bool nonNull=true;
    for (std::size_t i=0;i<axisKey.size();++i) {
      step(node.origin);
      const auto value=valueAt(i);
      if (value) axisKey[i]=*value;
      else nonNull=false;
    }
    return nonNull;
  };
  for (std::size_t i=0;i<shape->buckets.size();++i) {
    const auto &bucket=shape->buckets[i];
    if (bucket.values.size()!=axisKey.size())
      fail(bucket.origin,"invalid local PIVOT bucket width",DiagnosticCode::InvalidQueryShape);
    if (!lookupKey([&](std::size_t j)->std::optional<std::int64_t> {
          const ModelRef ref{query.id,bucket.values[j]};
          if (exprAt(ref).kind==ModelExprKind::Null) return {};
          const auto value=exactIntLiteral(ref);
          if (!value) fail(bucket.origin,"local PIVOT bucket requires an exact signed integer or NULL");
          return value;
        })) continue;
    auto [found,inserted]=buckets.try_emplace(axisKey);
    charge(bucket.origin,sizeof(std::size_t)+(inserted?sizeof(*found)+4*sizeof(void *)+
          axisKey.size()*sizeof(std::int64_t):0));
    found->second.push_back(i);
  }
  const auto source=execute(node.inputs.front(),depth+1);
  const auto width=shape->buckets.size();
  const auto &ordinals=shape->groupingOrdinals;
  std::map<LocalRow,std::vector<Accumulator>> groups;
  const auto groupValues=[&](const LocalRow &key)->std::vector<Accumulator>& {
    const auto search=groups.lower_bound(key);
    if (search!=groups.end() && !(key<search->first)) return search->second;
    if (groups.size()>=limits.maxRows)
      fail(node.origin,"local PIVOT groups exceed the row budget",DiagnosticCode::ResourceLimit);
    charge(node.origin,sizeof(LocalRow)+key.size()*sizeof(LocalValue)+width*sizeof(Accumulator)+4*sizeof(void *));
    return groups.try_emplace(search,key,width)->second;
  };
  if (ordinals.empty()) groupValues({});
  charge(node.origin,ordinals.size()*sizeof(LocalValue));
  LocalRow key(ordinals.size());
  for (const auto &row:source) {
    step(node.origin,ordinals.size()+1);
    for (std::size_t i=0;i<ordinals.size();++i) {
      key[i]=row.at(ordinals[i]);
      requireNonText(key[i],node.origin);
    }
    auto &values=groupValues(key);
    if (!lookupKey([&](std::size_t i)->std::optional<std::int64_t> {
          const auto &axisValue=row.at(shape->axisOrdinals[i]);
          if (isNull(axisValue)) return {};
          const auto number=std::get_if<std::int64_t>(&axisValue);
          if (!number)
            fail(node.origin,"local PIVOT received a noninteger axis",DiagnosticCode::InvalidQueryShape);
          return *number;
        })) continue;
    const auto found=buckets.find(axisKey);
    if (found==buckets.end()) continue;
    for (auto bucket:found->second) accumulate(term,values[bucket],row);
  }
  rowBudget(node.origin,node.outputs.size(),groups.size());
  Rows result;
  result.reserve(groups.size());
  for (const auto &[key,values]:groups) {
    step(node.origin,ordinals.size()+width+1);
    result.push_back(key);
    auto &row=result.back();
    row.reserve(node.outputs.size());
    for (const auto &value:values) row.push_back(finishAggregate(term,value));
  }
  return result;
}

} // namespace quesail::sql::optimizer::interpreter_detail
