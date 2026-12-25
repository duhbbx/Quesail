#include "hep_internal.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

RelId HepPlanner::removeDependentGroupKeys(RelId id, const RelNode &aggregate, const RelNode &input) {
  using namespace compiler;
  if (!postgresSemantics || aggregate.kind != RelKind::Aggregate ||
      aggregate.distinct || !aggregate.rexGroupingSets.empty() || aggregate.rexKeys.size() < 2 ||
      aggregate.rexKeys.size() > 64 || input.query != aggregate.query) return id;
  const auto &q = modelQuery(plan, aggregate.query);
  if (!q.catalogChecked || q.tables.size() != 1 || q.selectInto || q.expressions.size() > 4096 ||
      !q.groupingSets.empty() || !q.namedWindows.empty()) return id;
  const auto &table = q.tables.front().definition;
  if (!table || table->kind != ObjectKind::Table || !table->complete || !table->arityKnown ||
      !table->primaryKeyKnown || table->primaryKey.empty()) return id;
  if (input.kind != RelKind::Scan && (input.kind != RelKind::Filter || input.inputs.size() != 1 ||
      plan.nodes.at(input.inputs.front()).kind != RelKind::Scan)) return id;
  std::vector<ColumnRef> groupColumns;
  c.charge(aggregate.rexKeys.size() * sizeof(ColumnRef));
  for (auto ref : aggregate.rexKeys) {
    c.stop();
    auto col = rexIsBoundScalarColumn(plan, ref);
    if (!col || col->query != q.id || !rexSignedIntBits(plan, ref)) return id;
    groupColumns.push_back(std::move(*col));
  }
  if (!coversNonNullUniqueKey(properties(aggregate.inputs.front()), groupColumns)) return id;

  // The unique key determines every row in the scan. Retain additional keys
  // when downstream expressions need their group values.
  std::vector<ExprId> work;
  for (const auto &p : q.projections) work.push_back(p.expression);
  for (const auto &o : q.orderBy) work.push_back(o.expression);
  if (q.having) work.push_back(q.having);
  c.charge(q.expressions.size() * (sizeof(ExprId) + sizeof(Binding)));
  std::vector<bool> visited(q.expressions.size());
  std::set<Binding> used;
  while (!work.empty()) {
    c.stop();
    const auto exprId = work.back();
    work.pop_back();
    if (visited.at(exprId)) continue;
    visited[exprId] = true;
    const auto &expr = q.expressions.at(exprId);
    if (expr.query || expr.extraOrEmpty().window || expr.kind == ModelExprKind::Star) return id;
    if (expr.kind == ModelExprKind::Name || expr.outputColumn) {
      if (auto binding = columnIdentity(rexForModelExpr(plan, q.id, exprId))) used.insert(*binding);
      else if (expr.outputColumn && *expr.outputColumn < q.projections.size())
        work.push_back(q.projections[*expr.outputColumn].expression);
      else return id;
    }
    if (expr.kind == ModelExprKind::Call && expr.name.size() == 1 &&
        (expr.nameQuoted.empty() || !expr.nameQuoted.front()) &&
        uppercase(expr.name.front()) == "COUNT" && expr.operands.size() == 1) {
      const auto &arg = q.expressions.at(expr.operands.front());
      if (arg.kind == ModelExprKind::Star && arg.name.empty()) continue;
    }
    work.insert(work.end(), expr.operands.begin(), expr.operands.end());
  }
  RelNode reduced = aggregate;
  reduced.rexKeys.clear();
  for (std::size_t i = 0; i < aggregate.rexKeys.size(); ++i) {
    const auto ref = aggregate.rexKeys[i];
    const auto bi = rexBindingInfo(plan, ref); if (!bi) continue;
    const auto &name = groupColumns[i].name;
    if (used.count({bi->scope, bi->table, bi->column}) ||
        std::find(table->primaryKey.begin(), table->primaryKey.end(), name) != table->primaryKey.end())
      reduced.rexKeys.push_back(ref);
  }
  return reduced.rexKeys.empty() || reduced.rexKeys.size() == aggregate.rexKeys.size()
      ? id : append(std::move(reduced));
}

RelId HepPlanner::removeSingletonAggregate(RelId id, RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.empty() || project.rexKeys.size() > 64) return id;
  const auto &aggregate = plan.nodes.at(project.inputs.front());
  if (aggregate.kind != RelKind::Aggregate || aggregate.query != project.query || aggregate.distinct ||
      !aggregate.rexGroupingSets.empty() || aggregate.rexKeys.empty() || aggregate.rexKeys.size() > 64 ||
      aggregate.inputs.size() != 1) return id;
  const auto input = aggregate.inputs.front();
  const auto &source = plan.nodes.at(input);
  if (!columns(aggregate.outputs, source.outputs) || source.query != project.query ||
      (source.kind != RelKind::Scan && (source.kind != RelKind::Filter || source.inputs.size() != 1 ||
       plan.nodes.at(source.inputs.front()).kind != RelKind::Scan))) return id;
  auto &q = plan.program.queries.at(project.query - 1);
  if (!q.catalogChecked || q.tables.size() != 1 || q.having || q.selectInto || !q.namedWindows.empty() ||
      project.rexKeys.size() != q.projections.size() || project.rexKeys.size() != project.outputs.size()) return id;
  for (const auto &order : q.orderBy) {
    const auto &expr = q.expressions.at(order.expression);
    if (!expr.outputColumn && !boundScalarColumn(plan, rexForModelExpr(plan, q.id, order.expression))) return id;
  }
  const auto bits = [&](RexId ref) { return rexSignedIntBits(plan, ref); };
  std::vector<ColumnRef> groups;
  c.charge(aggregate.rexKeys.size() * sizeof(ColumnRef));
  for (const auto ref : aggregate.rexKeys) {
    c.stop();
    auto col = rexIsBoundScalarColumn(plan, ref);
    if (!col || !bits(ref) || col->query != q.id) return id;
    groups.push_back(std::move(*col));
  }
  const auto &facts = properties(input);
  if (!coversNonNullUniqueKey(facts, groups)) return id;

  enum class Rewrite { Keep, IntegerValue, CountOne, CountNullable, CastBigInt, CastNumeric };
  std::vector<Rewrite> actions;
  c.charge(project.rexKeys.size() * sizeof(Rewrite));
  for (auto ref : project.rexKeys) {
    c.stop();
    const auto [rq, re] = rexProvenance(plan, ref); if (rq != q.id) return id;
    const auto &entry = q.expressions.at(re);
    if (rexIsBoundScalarColumn(plan, ref) || fixedLiteral(ref)) {
      actions.push_back(Rewrite::Keep);
      continue;
    }
    if (entry.kind != ModelExprKind::Call || entry.distinct || entry.extraOrEmpty().window || entry.operands.size() != 1 ||
        (entry.routineResolved && (entry.extraOrEmpty().routineSchema != "pg_catalog" ||
         entry.routineKind != RoutineKind::Aggregate || entry.routineVolatility != FunctionVolatility::Immutable))) return id;
    const auto builtin = builtinOperator(plan.program.sourceDialect, entry.name, entry.nameQuoted, 1);
    if (!builtin || builtin->kind != RoutineKind::Aggregate) return id;
    const RexId argument = rexForChildExpr(plan, ref, entry.operands.front());
    const auto col = boundScalarColumn(plan, argument);
    const auto argBi = rexBindingInfo(plan, argument);
    const auto &inputType = plan.program.types.get(rexExprSqlType(plan, argument));
    const auto &resultType = plan.program.types.get(entry.sqlType);
    const bool extremum = builtin->name == "MIN" || builtin->name == "MAX";
    if (builtin->name == "COUNT" && bits(ref) == 64) {
      if (rexIsBareStar(plan, argument)) actions.push_back(Rewrite::CountOne);
      else if (col) {
        const bool notNull = std::any_of(facts.nonNullColumns.begin(), facts.nonNullColumns.end(),
                                            [&](const auto &known) { return same(*col, known); });
        actions.push_back(notNull ? Rewrite::CountOne : Rewrite::CountNullable);
      } else return id;
    } else if (col && extremum && bits(argument) && rexSameIntegerType(plan, ref, argument)) {
      actions.push_back(Rewrite::IntegerValue);
    } else if (col && argBi && (extremum || builtin->name == "SUM") && boundedPostgresNumeric(inputType) &&
               q.tables[argBi->table].definition->columns[argBi->column].postgresGenerated !=
                   PostgresGeneratedStorage::Virtual &&
               resultType == resolveAggregateType(plan.program.sourceDialect, builtin->name, inputType).type) {
      // Aggregates return unmodified NUMERIC. A bare column would expose
      // its declared precision and scale as part of the output schema.
      actions.push_back(Rewrite::CastNumeric);
    } else if (col && bits(argument) && builtin->name == "SUM") {
      if (bits(argument) != 64 && bits(ref) == 64) actions.push_back(Rewrite::CastBigInt);
      else if (bits(argument) == 64 && resultType.family == TypeFamily::Decimal && !resultType.arrayDimensions &&
               resultType.opaqueName.empty() && !resultType.precision && !resultType.scale)
        actions.push_back(Rewrite::CastNumeric);
      else return id;
    } else return id;
  }
  if (project.rexKeys.size() * 5 + q.expressions.size() > c.options.maxNodes) return id;
  const auto add = [&](ModelExpression entry) {
    c.stop();
    c.charge(sizeof(entry) + entry.value.size() + entry.operands.size() * sizeof(ExprId));
    const auto result = static_cast<ExprId>(q.expressions.size());
    q.expressions.push_back(std::move(entry));
    return result;
  };
  const auto literal = [&](std::string value, SourceRange origin) {
    ModelExpression entry;
    entry.kind = ModelExprKind::Number;
    entry.type = ValueType::Integer;
    entry.origin = origin;
    entry.value = std::move(value);
    return add(std::move(entry));
  };
  for (std::size_t i = 0; i < actions.size(); ++i) {
    const auto action = actions[i];
    if (action == Rewrite::Keep) continue;
    const auto ref = project.rexKeys[i];
    const auto &before = q.expressions.at(rexProvenance(plan, ref).second);
    const auto origin = before.origin;
    const auto type = before.type;
    const auto sqlType = before.sqlType;
    auto operand = before.operands.front();
    ModelExpression replacement;
    if (action == Rewrite::IntegerValue) {
      replacement = q.expressions.at(operand);
    } else {
      if (action == Rewrite::CountOne) operand = literal("1", origin);
      if (action == Rewrite::CountNullable) {
        ModelExpression test;
        test.kind = ModelExprKind::IsNull;
        test.type = ValueType::Boolean;
        test.origin = origin;
        test.value = "IS NULL";
        test.operands = {operand};
        ModelExpression conditional;
        conditional.kind = ModelExprKind::Case;
        conditional.type = ValueType::Integer;
        conditional.origin = origin;
        conditional.value = "searched";
        conditional.operands = {add(std::move(test)), literal("0", origin), literal("1", origin)};
        operand = add(std::move(conditional));
      }
      c.charge(sizeof(BasicTypeSpec<std::vector<std::string>>) + sizeof(std::string) + 8);
      auto target = std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
      target->name = {action == Rewrite::CastNumeric ? "numeric" : "bigint"};
      replacement.kind = ModelExprKind::Cast;
      replacement.castType = std::move(target);
      replacement.operands = {operand};
    }
    replacement.origin = origin;
    replacement.type = type;
    replacement.sqlType = sqlType;
    project.rexKeys[i] = rexForModelExpr(plan, q.id, add(std::move(replacement)));
  }
  project.inputs.front() = input;
  return append(std::move(project));
}

RelId HepPlanner::filterCaseAggregates(RelId id, RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.empty() || project.rexKeys.size()>64)
    return id;
  const auto &aggregate=plan.nodes.at(project.inputs.front());
  if(aggregate.kind!=RelKind::Aggregate || aggregate.query!=project.query ||
     aggregate.distinct || aggregate.inputs.size()!=1 || !aggregate.rexGroupingSets.empty())
    return id;
  auto &query=plan.program.queries.at(project.query-1);
  if(!query.catalogChecked || query.having || query.selectInto || !query.namedWindows.empty() ||
     project.rexKeys.size()!=query.projections.size() ||
     project.rexKeys.size()!=project.outputs.size() ||
     query.expressions.size()+3*project.rexKeys.size()>c.options.maxNodes)
    return id;
  for(const auto &order:query.orderBy) {
    const auto &expression=query.expressions.at(order.expression);
    if((!expression.outputColumn || *expression.outputColumn>=project.rexKeys.size()) &&
       !boundScalarColumn(plan,rexForModelExpr(plan,query.id,order.expression)))return id;
  }
  const auto output=&plan.nodes.at(aggregate.inputs.front()).outputs;
  const auto contains=[&](const ColumnRef &column){
    return std::any_of(output->begin(),output->end(),[&](const auto &candidate){return same(column,candidate);});
  };
  const auto appendExpr=[&](ModelExpression expression) {
    c.charge(sizeof(expression)+expression.operands.size()*sizeof(ExprId));
    const auto expressionId=static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(expression));
    return expressionId;
  };
  bool changed=false;
  for(auto &projection:project.rexKeys) {
    c.stop();
    const auto [pq, pe] = rexProvenance(plan, projection); if (pq != query.id) continue;
    const auto &call = query.expressions.at(pe);
    if(call.kind!=ModelExprKind::Call || call.distinct || call.extraOrEmpty().window || call.operands.size()!=1 ||
       (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
         call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
      continue;
    const auto native=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,1);
    if(!native || native->kind!=RoutineKind::Aggregate ||
       (native->name!="COUNT" && native->name!="SUM" && native->name!="MIN" && native->name!="MAX"))
      continue;
    const RexId conditional=rexForChildExpr(plan,projection,call.operands.front());
    const auto [cq, ce] = rexProvenance(plan, conditional);
    const auto &branch=modelQuery(plan,cq).expressions.at(ce);
    if(branch.kind!=ModelExprKind::Case || branch.value!="searched" || branch.operands.size()!=3 ||
       query.expressions.at(branch.operands[2]).kind!=ModelExprKind::Null)
      continue;
    const RexId predicate=rexForChildExpr(plan,projection,branch.operands[0]);
    const RexId input=rexForChildExpr(plan,projection,branch.operands[1]);
    const auto refs=totalPredicateColumns(plan,predicate);
    if(!refs || !std::all_of(refs->begin(),refs->end(),contains) ||
       !rexSameIntegerType(plan,conditional,input))continue;
    const auto column=rexIsBoundScalarColumn(plan,input);
    const auto [iq, ie] = rexProvenance(plan, input);
    const auto &value=modelQuery(plan,iq).expressions.at(ie);
    const bool literal=(value.kind==ModelExprKind::Number || value.kind==ModelExprKind::Unary) && fixedLiteral(input);
    if((!column || !contains(*column)) && !literal)continue;
    const auto &type=plan.program.types.get(call.sqlType);
    const bool count=native->name=="COUNT";
    if(count && signedIntegerBits(type)!=64)continue;
    if(native->name=="SUM") {
      const auto inputBits=signedIntegerBits(plan.program.types.get(value.sqlType));
      const bool exactNumeric=type.family==TypeFamily::Decimal && !type.precision && !type.scale &&
                              !type.arrayDimensions && type.opaqueName.empty();
      if(inputBits==64 ? !exactNumeric : signedIntegerBits(type)!=64)continue;
    }
    if((native->name=="MIN" || native->name=="MAX") && !rexSameIntegerType(plan,projection,input))
      continue;
    auto rewritten=call;
    ModelExpression filter;
    filter.kind=ModelExprKind::AggregateFilter;
    filter.origin=call.origin;
    filter.type=call.type;
    filter.sqlType=call.sqlType;
    auto argument=ie;
    if(count && literal) {
      ModelExpression star;
      star.kind=ModelExprKind::Star;
      star.origin=value.origin;
      argument=appendExpr(std::move(star));
    }
    rewritten.operands={argument};
    filter.operands={appendExpr(std::move(rewritten)),rexProvenance(plan,predicate).second};
    projection=rexForModelExpr(plan,query.id,appendExpr(std::move(filter)));
    changed=true;
  }
  return changed?append(std::move(project)):id;
}

std::string HepPlanner::nativeUnaryAggregate(RexId ref) const {
  using namespace compiler;
  const auto cs = rexCallSummary(plan, ref);
  if (!cs || rexExprKind(plan, ref) != ModelExprKind::Call || cs->distinct || cs->isWindow || cs->hasWithinGroup ||
      cs->argCount != 1 || !rexIsNativeCatalogRoutine(plan, ref, RoutineKind::Aggregate, true)) return {};
  const auto builtin = builtinOperator(plan.program.sourceDialect, cs->name, cs->nameQuoted, 1);
  return builtin && builtin->kind == RoutineKind::Aggregate ? builtin->name : std::string{};
}

std::string HepPlanner::nativeExtremum(RexId ref) const {
  auto name = nativeUnaryAggregate(ref);
  return name == "MIN" || name == "MAX" ? name : std::string{};
}

RelId HepPlanner::reduceGroupKeyExtrema(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  const auto &group=plan.nodes.at(project.inputs.front());
  if (group.kind!=RelKind::Aggregate || group.query!=project.query || group.distinct ||
      group.rexKeys.empty() || group.rexKeys.size()>64 || !group.rexGroupingSets.empty())
    return id;
  const auto &query=modelQuery(plan,project.query);
  if (!query.catalogChecked || query.selectInto || !query.groupingSets.empty()) return id;
  std::vector<ColumnRef> keys;
  for (auto ref:group.rexKeys) {
    if (const auto outCol=rexOutputColumnOrdinal(plan,ref); outCol && *outCol<query.projections.size())
      ref=rexForModelExpr(plan,query.id,query.projections[*outCol].expression);
    if (const auto field=rexIsBoundScalarColumn(plan,ref)) keys.push_back(*field);
  }
  c.charge(keys.size()*sizeof(ColumnRef));
  bool changed=false;
  for (auto &ref:project.rexKeys) {
    c.stop();
    if (!rexBelongsToQuery(plan,ref,group.query) || nativeExtremum(ref).empty()) continue;
    const RexId arg=rexForOperand(plan,ref,0);
    const auto field=rexIsBoundScalarColumn(plan,arg);
    if (!field || !rexSameIntegerType(plan,ref,arg) || !rexSignedIntBits(plan,arg) ||
        std::none_of(keys.begin(),keys.end(),[&](const auto &key){return same(key,*field);}))
      continue;
    ref=arg;
    changed=true;
  }
  return changed?append(std::move(project)):id;
}

RelId HepPlanner::moveGlobalAggregateFilter(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>32 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto group=plan.nodes.at(project.inputs.front());
  if (group.kind!=RelKind::Aggregate || group.query!=project.query || group.distinct ||
      group.inputs.size()!=1 || !group.rexKeys.empty() || !group.rexGroupingSets.empty())
    return id;
  auto &query=plan.program.queries.at(group.query-1);
  if (!query.catalogChecked || query.having || query.selectInto ||
      query.expressions.size()+2*project.rexKeys.size()+32>c.options.maxNodes)
    return id;
  const auto &filter=plan.nodes.at(group.inputs.front());
  if (filter.kind!=RelKind::Filter || filter.query!=group.query || filter.inputs.size()!=1 ||
      filter.rexPredicates.empty() || filter.rexPredicates.size()>32)
    return id;
  const auto source=filter.inputs.front();
  const auto &scan=plan.nodes.at(source);
  if (scan.kind!=RelKind::Scan || scan.query!=group.query || !scan.table ||
      !columns(scan.outputs,filter.outputs) || properties(source).mayHaveEffects)
    return id;
  for (const auto ref:filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan,ref,query.id)) return id;
    const auto fields=totalPredicateColumns(plan,ref);
    if (!fields || std::any_of(fields->begin(),fields->end(),[&](const auto &field) {
          return !containsOutput(scan,field);
        }))
      return id;
  }
  for (const auto ref:project.rexKeys) {
    c.stop();
    const auto [rq,re]=rexProvenance(plan,ref); if (rq!=query.id) return id;
    const auto &call=query.expressions.at(re);
    if (call.kind!=ModelExprKind::Call || call.extraOrEmpty().window || call.distinct ||
        call.operands.size()!=1 || (call.routineResolved &&
        (call.extraOrEmpty().routineSchema!="pg_catalog" || call.routineKind!=RoutineKind::Aggregate ||
         call.routineVolatility!=FunctionVolatility::Immutable)))
      return id;
    const auto op=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,1);
    if (!op || op->kind!=RoutineKind::Aggregate ||
        (op->name!="COUNT" && op->name!="MIN" && op->name!="MAX" && op->name!="SUM" && op->name!="AVG"))
      return id;
    const RexId arg=rexForChildExpr(plan,ref,call.operands.front());
    if (op->name=="COUNT" && rexIsBareStar(plan,arg)) continue;
    const auto col=boundScalarColumn(plan,arg);
    if (!col || !containsOutput(scan,*col) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg))))
      return id;
  }
  if (std::any_of(query.orderBy.begin(),query.orderBy.end(),[&](const auto &item) {
        return !query.expressions.at(item.expression).outputColumn;
      }))
    return id;
  const auto add=[&](ModelExpression value) {
    c.charge(sizeof(value)+value.value.size()+value.operands.size()*sizeof(ExprId));
    const auto result=static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(value));
    return result;
  };
  auto predicate=rexProvenance(plan,filter.rexPredicates.front()).second;
  for (std::size_t i=1; i<filter.rexPredicates.size(); ++i) {
    ModelExpression both;
    both.kind=ModelExprKind::Binary;
    both.value="AND";
    both.origin=filter.origin;
    both.type=ValueType::Boolean;
    both.sqlType=query.expressions.at(predicate).sqlType;
    both.operands={predicate,rexProvenance(plan,filter.rexPredicates[i]).second};
    predicate=add(std::move(both));
  }
  for (auto &ref:project.rexKeys) {
    const auto [rq,re]=rexProvenance(plan,ref);
    const auto &call=modelQuery(plan,rq).expressions.at(re);
    ModelExpression aggregateFilter;
    aggregateFilter.kind=ModelExprKind::AggregateFilter;
    aggregateFilter.origin=call.origin;
    aggregateFilter.type=call.type;
    aggregateFilter.sqlType=call.sqlType;
    aggregateFilter.operands={re,predicate};
    ref=rexForModelExpr(plan,query.id,add(std::move(aggregateFilter)));
  }
  group.inputs={source};
  project.inputs={append(std::move(group))};
  return append(std::move(project));
}

RelId HepPlanner::mergeAggregateProject(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto aggregate=plan.nodes.at(project.inputs.front());
  if (aggregate.kind!=RelKind::Aggregate || aggregate.query!=project.query || aggregate.distinct ||
      aggregate.inputs.size()!=1 || aggregate.rexKeys.size()>64 || !aggregate.rexGroupingSets.empty())
    return id;
  const auto &derived=plan.nodes.at(aggregate.inputs.front());
  const auto &outer=modelQuery(plan,project.query);
  if (derived.kind!=RelKind::Subquery || derived.query!=outer.id || !derived.table ||
      derived.inputs.size()!=1 || derived.materialized || derived.correlated || derived.scalar ||
      !outer.catalogChecked || outer.tables.size()!=1 || outer.selectInto || outer.having ||
      !outer.namedWindows.empty())
    return id;
  const auto &binding=outer.tables.at(*derived.table);
  const auto &view=plan.nodes.at(derived.inputs.front());
  if (!binding.name.empty() || !binding.query || !binding.definition ||
      view.kind!=RelKind::Project || view.query!=binding.query || view.inputs.size()!=1 ||
      view.rexKeys.size()!=view.outputs.size() || view.outputs.size()!=derived.outputs.size())
    return id;
  const auto sourceId=view.inputs.front();
  const auto &source=plan.nodes.at(sourceId);
  const auto *base=source.kind==RelKind::Filter && source.inputs.size()==1
      ?&plan.nodes.at(source.inputs.front()):&source;
  if (base->kind==RelKind::Project && base->query==view.query && base->inputs.size()==1 &&
      base->rexKeys.size()==base->outputs.size()) {
    const auto &input=plan.nodes.at(base->inputs.front());
    for (std::size_t i=0; i<base->rexKeys.size(); ++i) {
      const auto field=boundScalarColumn(plan,base->rexKeys[i]);
      if (!field || !same(*field,base->outputs[i]) || !containsOutput(input,*field))
        return id;
    }
    base=&input;
  }
  auto &inner=plan.program.queries.at(view.query-1);
  if (base->kind!=RelKind::Scan || inner.tables.size()!=1 || !inner.catalogChecked ||
      base->query!=inner.id || source.query!=inner.id || inner.selectInto || inner.limit ||
      inner.offset || !inner.orderBy.empty() || inner.expressions.size()+project.rexKeys.size()>c.options.maxNodes ||
      std::any_of(outer.orderBy.begin(),outer.orderBy.end(),[&](const auto &item) {
        return !outer.expressions.at(item.expression).outputColumn;
      }))
    return id;
  for (auto ref:view.rexKeys) {
    c.stop();
    const auto field=boundScalarColumn(plan,ref);
    if (!field || !containsOutput(source,*field) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,ref))))
      return id;
  }
  const auto rebind=[&](RexId ref)->std::optional<RexId> {
    if (!rexBelongsToQuery(plan,ref,outer.id)) return {};
    if (const auto outCol=rexOutputColumnOrdinal(plan,ref)) {
      if (*outCol>=outer.projections.size()) return {};
      ref=rexForModelExpr(plan,outer.id,outer.projections[*outCol].expression);
    }
    const auto bi=rexBindingInfo(plan,ref);
    const auto column=rexIsBoundScalarColumn(plan,ref);
    if (!bi || !column || column->table!=derived.table || !containsOutput(derived,*column)) return {};
    const auto ordinal=bi->column;
    if (ordinal>=view.rexKeys.size() || !rexSameIntegerType(plan,ref,view.rexKeys[ordinal])) return {};
    return view.rexKeys[ordinal];
  };
  for (auto &key:aggregate.rexKeys) {
    c.stop();
    const auto input=rebind(key);
    if (!input) return id;
    key=*input;
  }
  std::vector<std::optional<ModelExpression>> calls(project.rexKeys.size());
  c.charge(calls.size()*sizeof(calls.front()));
  for (std::size_t i=0; i<project.rexKeys.size(); ++i) {
    c.stop();
    auto &ref=project.rexKeys[i];
    if (const auto input=rebind(ref)) {
      ref=*input;
      continue;
    }
    const auto [rq,re]=rexProvenance(plan,ref); if (rq!=outer.id) return id;
    const auto &call=outer.expressions.at(re);
    const auto op=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,call.operands.size());
    if (call.kind!=ModelExprKind::Call || call.extraOrEmpty().window || call.operands.size()!=1 ||
        !op || op->kind!=RoutineKind::Aggregate ||
        (op->name!="COUNT" && op->name!="MIN" && op->name!="MAX" && op->name!="SUM" && op->name!="AVG") ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
        call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
      return id;
    const auto arg=rebind(rexForChildExpr(plan,ref,call.operands.front()));
    // COUNT(*) does not need a derived column but its star is scoped to
    // the original query, so leave that form to the native baseline.
    if (!arg) return id;
    c.charge(sizeof(ExprId)+call.name.size()*(sizeof(std::string)+16));
    calls[i]=call;
    calls[i]->operands={rexProvenance(plan,*arg).second};
  }
  for (std::size_t i=0; i<calls.size(); ++i) {
    if (!calls[i]) continue;
    c.charge(sizeof(ModelExpression));
    const auto newExprId=static_cast<ExprId>(inner.expressions.size());
    inner.expressions.push_back(std::move(*calls[i]));
    project.rexKeys[i]=rexForModelExpr(plan,inner.id,newExprId);
  }
  aggregate.query=inner.id;
  aggregate.inputs={sourceId};
  aggregate.outputs=source.outputs;
  project.query=inner.id;
  project.inputs={append(std::move(aggregate))};
  RelNode output;
  output.kind=RelKind::Rename;
  output.query=outer.id;
  output.origin=project.origin;
  output.outputs=project.outputs;
  output.inputs={append(std::move(project))};
  return append(std::move(output));
}

RelId HepPlanner::expandDistinctAggregates(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto group=plan.nodes.at(project.inputs.front());
  if (group.kind!=RelKind::Aggregate || group.query!=project.query || group.distinct ||
      group.inputs.size()!=1 || group.rexKeys.size()>64 || !group.rexGroupingSets.empty())
    return id;
  auto &query=plan.program.queries.at(group.query-1);
  if (!query.catalogChecked || query.having || query.selectInto || !query.groupingSets.empty() ||
      query.expressions.size()+project.rexKeys.size()*2>c.options.maxNodes ||
      std::any_of(query.orderBy.begin(),query.orderBy.end(),[&](const auto &item) {
        return !query.expressions.at(item.expression).outputColumn;
      }))
    return id;
  const auto &source=plan.nodes.at(group.inputs.front());
  if (source.query!=query.id || (source.kind!=RelKind::Scan && source.kind!=RelKind::Filter &&
                                source.kind!=RelKind::Project))
    return id;
  RelNode columnsBeforeDistinct;
  columnsBeforeDistinct.kind=RelKind::Project;
  columnsBeforeDistinct.query=query.id;
  columnsBeforeDistinct.origin=group.origin;
  columnsBeforeDistinct.inputs=group.inputs;
  const auto addColumn=[&](RexId ref)->std::optional<ColumnRef> {
    if (!rexBelongsToQuery(plan,ref,query.id)) return {};
    if (const auto outCol=rexOutputColumnOrdinal(plan,ref); outCol && *outCol<query.projections.size())
      ref=rexForModelExpr(plan,query.id,query.projections[*outCol].expression);
    const auto col=rexIsBoundScalarColumn(plan,ref);
    if (!col || !containsOutput(source,*col) || !rexSignedIntBits(plan,ref))
      return {};
    if (!containsOutput(columnsBeforeDistinct,*col)) {
      columnsBeforeDistinct.rexKeys.push_back(ref);
      columnsBeforeDistinct.outputs.push_back(*col);
    }
    return col;
  };
  for (const auto ref:group.rexKeys) {
    c.stop();
    if (!addColumn(ref)) return id;
  }
  const auto groupColumns=columnsBeforeDistinct.outputs;
  std::vector<std::size_t> aggregates;
  std::optional<ColumnRef> argument;
  for (std::size_t i=0;i<project.rexKeys.size();++i) {
    c.stop();
    const auto ref=project.rexKeys[i];
    const auto [rq,re]=rexProvenance(plan,ref); if (rq!=query.id) return id;
    const auto &expr=query.expressions.at(re);
    const auto grouped=boundScalarColumn(plan,ref);
    if (grouped && std::any_of(groupColumns.begin(),groupColumns.end(),[&](const auto &key) {
          return same(key,*grouped);
        }))
      continue;
    const bool filtered = expr.kind == ModelExprKind::AggregateFilter;
    if (filtered && expr.operands.size() != 2) return id;
    const auto &call = filtered ? query.expressions.at(expr.operands.front()) : expr;
    const auto op = builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,call.operands.size());
    if (call.kind!=ModelExprKind::Call || !call.distinct || call.extraOrEmpty().window || call.operands.size()!=1 ||
        !op || op->kind!=RoutineKind::Aggregate ||
        (op->name!="COUNT" && op->name!="MIN" && op->name!="MAX" && op->name!="SUM" && op->name!="AVG") ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
        call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
      return id;
    const auto column=addColumn(rexForChildExpr(plan,ref,call.operands.front()));
    if (!column || (argument && !same(*argument,*column))) return id;
    argument=column;
    aggregates.push_back(i);
  }
  if (aggregates.empty()) return id;
  for (const auto ordinal : aggregates) {
    c.stop();
    const auto [oq,oe]=rexProvenance(plan,project.rexKeys[ordinal]);
    const auto &expr=modelQuery(plan,oq).expressions.at(oe);
    if (expr.kind != ModelExprKind::AggregateFilter) continue;
    const auto fields = totalPredicateColumns(plan, rexForChildExpr(plan, project.rexKeys[ordinal], expr.operands[1]));
    // A filter on the retained tuple has the same truth value for copies
    // of that tuple. Keep FILTER above deduplication so groups that have no
    // matching rows still produce their original aggregate result.
    if (!fields || !std::all_of(fields->begin(), fields->end(), [&](const auto &field) {
          return containsOutput(columnsBeforeDistinct, field);
        }))
      return id;
  }
  const auto appendExpression = [&](ModelExpression expression) {
    c.charge(sizeof(expression) + expression.operands.size() * sizeof(ExprId) +
             expression.name.size() * sizeof(std::string));
    for (const auto &name : expression.name) c.charge(name.size());
    const auto id = static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(expression));
    return id;
  };
  for (const auto ordinal : aggregates) {
    c.stop();
    auto expr = query.expressions.at(rexProvenance(plan, project.rexKeys[ordinal]).second);
    if (expr.kind == ModelExprKind::AggregateFilter) {
      auto call = query.expressions.at(expr.operands.front());
      call.distinct = false;
      expr.operands.front() = appendExpression(std::move(call));
    } else {
      expr.distinct = false;
    }
    project.rexKeys[ordinal] = rexForModelExpr(plan, query.id, appendExpression(std::move(expr)));
  }
  auto deduplicate=columnsBeforeDistinct;
  deduplicate.kind=RelKind::Aggregate;
  deduplicate.distinct=true;
  deduplicate.inputs={append(std::move(columnsBeforeDistinct))};
  group.outputs=deduplicate.outputs;
  group.inputs={append(std::move(deduplicate))};
  project.inputs={append(std::move(group))};
  return append(std::move(project));
}

RelId HepPlanner::pruneAggregateOutputs(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  const auto &derived=plan.nodes.at(project.inputs.front());
  const auto &query=modelQuery(plan,project.query);
  if (derived.kind!=RelKind::Subquery || derived.query!=query.id || !derived.table ||
      derived.inputs.size()!=1 || derived.materialized || derived.correlated || derived.scalar ||
      derived.outputs.size()>128 || !query.catalogChecked ||
      std::any_of(query.orderBy.begin(),query.orderBy.end(),[&](const auto &item) {
        return !query.expressions.at(item.expression).outputColumn;
      }))
    return id;
  const auto &binding=query.tables.at(*derived.table);
  auto aggregates=plan.nodes.at(derived.inputs.front());
  if (!binding.query || !binding.name.empty() || aggregates.kind!=RelKind::Project ||
      aggregates.query!=binding.query || aggregates.inputs.size()!=1 ||
      aggregates.outputs.size()!=derived.outputs.size() ||
      aggregates.rexKeys.size()!=aggregates.outputs.size())
    return id;
  const auto &group=plan.nodes.at(aggregates.inputs.front());
  const auto &inner=modelQuery(plan,aggregates.query);
  if (group.kind!=RelKind::Aggregate || group.distinct || group.query!=aggregates.query ||
      !inner.catalogChecked || inner.limit || inner.offset || inner.having ||
      !inner.orderBy.empty())
    return id;
  std::vector<bool> needed(derived.outputs.size());
  for (const auto key:project.rexKeys) {
    c.stop();
    const auto col=boundScalarColumn(plan,key); const auto bi=rexBindingInfo(plan,key);
    if (!col || !bi || col->query!=query.id || col->table!=derived.table) return id;
    const auto ordinal=bi->column;
    if (ordinal>=derived.outputs.size() || !same(derived.outputs[ordinal],*col)) return id;
    needed[ordinal]=true;
  }
  RelNode columns;
  columns.kind=RelKind::Rename;
  columns.query=query.id;
  columns.origin=derived.origin;
  auto result=aggregates;
  result.rexKeys.clear();
  result.outputs.clear();
  for (std::size_t i=0;i<needed.size();++i) {
    c.stop();
    const auto ref=aggregates.rexKeys[i];
    if (needed[i]) {
      columns.outputs.push_back(derived.outputs[i]);
      result.rexKeys.push_back(ref);
      result.outputs.push_back(aggregates.outputs[i]);
      continue;
    }
    if (boundScalarColumn(plan,ref)) continue;
    if (nativeExtremum(ref).empty()) return id;
    const RexId arg=rexForOperand(plan,ref,0);
    if (!boundScalarColumn(plan,arg) || !sameIntegerType(plan,ref,arg) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg))))
      return id;
  }
  if (result.outputs.size()==aggregates.outputs.size()) return id;
  columns.inputs={append(std::move(result))};
  project.inputs={append(std::move(columns))};
  return append(std::move(project));
}

RelId HepPlanner::preaggregateJoinInput(RelId id,RelNode project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto aggregate=plan.nodes.at(project.inputs.front());
  const auto &query=modelQuery(plan,project.query);
  if (aggregate.kind!=RelKind::Aggregate || aggregate.query!=project.query || aggregate.distinct ||
      aggregate.inputs.size()!=1 || aggregate.rexKeys.size()>64 || !aggregate.rexGroupingSets.empty() ||
      !query.catalogChecked || query.having || query.selectInto || !query.groupingSets.empty() ||
      std::any_of(query.orderBy.begin(),query.orderBy.end(),[&](const auto &item) {
        return !query.expressions.at(item.expression).outputColumn;
      }))
    return id;
  auto join=plan.nodes.at(aggregate.inputs.front());
  if (join.kind!=RelKind::Join || join.join!=JoinKind::Inner || join.distinct || join.correlated ||
      join.fixedOrder || join.query!=query.id || join.inputs.size()!=2 || join.rexPredicates.size()!=1)
    return id;
  const auto equality=integerEqualityColumns(plan,join.rexPredicates.front());
  const auto [oq,oe]=rexProvenance(plan,join.rexPredicates.front());
  if (!equality || oq!=query.id) return id;
  const auto &on=query.expressions.at(oe);
  const auto &left=plan.nodes.at(join.inputs.front()), &right=plan.nodes.at(join.inputs.back());
  const auto &rawLeft=left.kind==RelKind::Filter && left.inputs.size()==1
      ?plan.nodes.at(left.inputs.front()):left;
  const auto &rawRight=right.kind==RelKind::Filter && right.inputs.size()==1
      ?plan.nodes.at(right.inputs.front()):right;
  const auto repeatable=[&](const RelNode &node) {
    if (node.kind!=RelKind::Scan || !node.table || node.query!=query.id) return false;
    const auto &def=query.tables.at(*node.table).definition;
    return def && def->kind==ObjectKind::Table && def->noDescendantsKnown &&
        def->rowSecurityDisabledKnown;
  };
  if (!repeatable(rawLeft) || !repeatable(rawRight)) return id;
  const auto aggregateSource=properties(join.inputs.front()).mayHaveEffects;
  const auto otherSource=properties(join.inputs.back()).mayHaveEffects;
  if (aggregateSource || otherSource) return id;

  using State=std::pair<ColumnRef,RexId>;
  std::map<std::size_t,State> grouped, states;
  const auto originalKey=[&](RexId ref) {
    if (const auto outCol=rexOutputColumnOrdinal(plan,ref); outCol && rexBelongsToQuery(plan,ref,query.id) && *outCol<query.projections.size())
      return rexForModelExpr(plan,query.id,query.projections[*outCol].expression);
    return ref;
  };
  const auto groupColumn=[&](RexId ref) {
    const auto column=boundScalarColumn(plan,ref);
    if (!column || !containsOutput(left,*column)) return false;
    const auto bi=rexBindingInfo(plan,ref); if (!bi) return false;
    const auto ordinal=bi->column;
    grouped.try_emplace(ordinal,State{*column,ref});
    return true;
  };
  for (auto operand:on.operands) groupColumn(rexForModelExpr(plan,query.id,operand));
  if (grouped.size()!=1) return id;
  std::vector<ColumnRef> groupKeys;
  for (auto ref:aggregate.rexKeys) {
    c.stop();
    ref=originalKey(ref);
    const auto col=boundScalarColumn(plan,ref);
    if (!col || !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,ref))) ||
        (!groupColumn(ref) && !containsOutput(right,*col)))
      return id;
    groupKeys.push_back(*col);
  }
  for (auto ref:project.rexKeys) {
    c.stop();
    const auto column=boundScalarColumn(plan,ref);
    if (column && std::any_of(groupKeys.begin(),groupKeys.end(),[&](const auto &group){return same(group,*column);}))
      continue;
    const auto op=nativeExtremum(ref);
    if (!rexBelongsToQuery(plan,ref,query.id) || op.empty()) return id;
    const RexId arg=rexForOperand(plan,ref,0);
    const auto field=boundScalarColumn(plan,arg); const auto bi=rexBindingInfo(plan,arg);
    if (!field || !bi || !containsOutput(left,*field) || !sameIntegerType(plan,ref,arg) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg))))
      return id;
    const auto ordinal=bi->column;
    if (grouped.count(ordinal)) continue;
    const auto iter=states.try_emplace(ordinal,State{*field,ref});
    if (!iter.second && op!=nativeExtremum(iter.first->second.second)) return id;
  }
  if (states.empty()) return id;
  c.charge((grouped.size()+states.size())*128);

  auto partial=aggregate;
  partial.inputs={join.inputs.front()};
  partial.outputs=left.outputs;
  partial.rexKeys.clear();
  auto selection=project;
  selection.rexKeys.clear();
  selection.outputs.clear();
  for (const auto &[ordinal,field]:grouped) {
    partial.rexKeys.push_back(field.second);
    selection.rexKeys.push_back(field.second);
    selection.outputs.push_back(field.first);
  }
  for (const auto &[ordinal,field]:states) {
    selection.rexKeys.push_back(field.second);
    selection.outputs.push_back(field.first);
  }
  join.outputs=selection.outputs;
  join.outputs.insert(join.outputs.end(),right.outputs.begin(),right.outputs.end());
  selection.inputs={append(std::move(partial))};
  join.inputs.front()=append(std::move(selection));
  aggregate.outputs=join.outputs;
  aggregate.inputs={append(std::move(join))};
  project.inputs={append(std::move(aggregate))};
  return append(std::move(project));
}

RelId HepPlanner::mergeExtremumAggregates(RelId id, const RelNode &project) {
  using namespace compiler;
  if(!postgresSemantics || project.kind!=RelKind::Project ||
     project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
     project.rexKeys.size()!=project.outputs.size())return id;
  const auto &top=plan.nodes.at(project.inputs.front());
  if(top.kind!=RelKind::Aggregate || top.query!=project.query || top.distinct ||
     top.inputs.size()!=1 || !top.rexGroupingSets.empty() || top.rexKeys.size()>64)return id;
  const auto &derived=plan.nodes.at(top.inputs.front());
  if(derived.kind!=RelKind::Subquery || derived.inputs.size()!=1 || derived.query!=top.query ||
     !derived.table || derived.scalar || derived.correlated || derived.materialized)return id;
  const auto &innerProject=plan.nodes.at(derived.inputs.front());
  if(innerProject.kind!=RelKind::Project || innerProject.inputs.size()!=1 ||
     innerProject.rexKeys.size()!=innerProject.outputs.size() ||
     derived.outputs.size()!=innerProject.outputs.size())return id;
  const auto &bottom=plan.nodes.at(innerProject.inputs.front());
  if(bottom.kind!=RelKind::Aggregate || bottom.query!=innerProject.query || bottom.distinct ||
     bottom.inputs.size()!=1 || bottom.rexKeys.empty() || bottom.rexKeys.size()>64 ||
     !bottom.rexGroupingSets.empty())return id;
  const auto &input=plan.nodes.at(bottom.inputs.front());
  const auto &scan=input.kind==RelKind::Filter && input.inputs.size()==1?
      plan.nodes.at(input.inputs.front()):input;
  if(scan.kind!=RelKind::Scan || scan.query!=bottom.query || properties(
      input.kind==RelKind::Filter?input.inputs.front():bottom.inputs.front()).mayHaveEffects)return id;
  const auto &parent=modelQuery(plan,project.query);
  const auto &child=modelQuery(plan,innerProject.query);
  if(!parent.catalogChecked || !child.catalogChecked || parent.tables.size()!=1 ||
     parent.having || child.having || parent.where ||
     parent.selectInto || child.selectInto || !parent.ctes.empty() ||
     !parent.orderBy.empty() || parent.limit || parent.offset)return id;
  if(*derived.table>=parent.tables.size() || parent.tables[*derived.table].query!=child.id)
    return id;
  const auto sameSigned=[&](RexId left,RexId right) {
    const auto bits=[&](RexId value) {
      return signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,value)));
    };
    const auto width=bits(left);
    return width && width==bits(right);
  };
  const auto inputProjection=[&](RexId ref)->std::optional<RexId> {
    const auto [rq,re]=rexProvenance(plan,ref); if(rq!=parent.id)return {};
    const auto &expression=parent.expressions.at(re);
    if(expression.kind!=ModelExprKind::Name || !expression.binding || expression.localSymbol ||
       expression.outputColumn || !expression.extraOrEmpty().coalescedBindings.empty() ||
       expression.binding->scope!=parent.id || expression.binding->table!=*derived.table ||
       expression.binding->column>=innerProject.rexKeys.size())
      return {};
    auto input=innerProject.rexKeys[expression.binding->column];
    return rexBelongsToQuery(plan,input,child.id) && sameSigned(ref,input)?std::optional<RexId>{input}:std::nullopt;
  };
  for(auto ref:innerProject.rexKeys) {
    c.stop();
    if(!rexBelongsToQuery(plan,ref,child.id))return id;
    if(boundScalarColumn(plan,ref) || fixedLiteral(ref))continue;
    if(nativeExtremum(ref).empty())return id;
    const RexId operand=rexForOperand(plan,ref,0);
    if(!boundScalarColumn(plan,operand) || !sameSigned(ref,operand))return id;
  }
  std::vector<ColumnRef> bottomGroup, mergedGroup;
  c.charge((bottom.rexKeys.size()+top.rexKeys.size())*sizeof(ColumnRef));
  for(auto key:bottom.rexKeys) {
    c.stop();
    const auto col=boundScalarColumn(plan,key);
    if(!col || col->query!=child.id)return id;
    bottomGroup.push_back(*col);
  }
  auto combined=bottom;
  combined.rexKeys.clear();
  for(auto key:top.rexKeys) {
    c.stop();
    auto mapped=inputProjection(key);
    const auto column=mapped?boundScalarColumn(plan,*mapped):std::nullopt;
    if(!column || std::none_of(bottomGroup.begin(),bottomGroup.end(),[&](const auto &item){return same(*column,item);}))
      return id;
    mergedGroup.push_back(*column);
    combined.rexKeys.push_back(*mapped);
  }
  auto merged=project;
  merged.query=child.id;
  bool foundExtremum=false;
  for(auto &result:merged.rexKeys) {
    c.stop();
    if(const auto mapped=inputProjection(result)) {
      const auto column=boundScalarColumn(plan,*mapped);
      if(!column || std::none_of(mergedGroup.begin(),mergedGroup.end(),[&](const auto &item){return same(*column,item);}))
        return id;
      result=*mapped;
      continue;
    }
    const auto op=nativeExtremum(result);
    if(op.empty() || !rexBelongsToQuery(plan,result,parent.id))return id;
    const auto source=inputProjection(rexForOperand(plan,result,0));
    if(!source || nativeExtremum(*source)!=op || !sameSigned(result,*source))return id;
    const RexId operand=rexForOperand(plan,*source,0);
    if(!boundScalarColumn(plan,operand) || !sameSigned(*source,operand))return id;
    result=*source;
    foundExtremum=true;
  }
  if(!foundExtremum)return id;
  merged.inputs={append(std::move(combined))};
  return append(std::move(merged));
}

RelId HepPlanner::reduceBigintAverage(RelId id,const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size()) return id;
  const auto &group=plan.nodes.at(project.inputs.front());
  if (group.kind!=RelKind::Aggregate || group.query!=project.query || group.distinct ||
      group.inputs.size()!=1 || !group.rexGroupingSets.empty()) return id;
  auto &q=plan.program.queries.at(project.query-1);
  if (!q.catalogChecked || q.having || !q.groupingSets.empty() || !q.namedWindows.empty() ||
      q.expressions.size()+project.rexKeys.size()*3>c.options.maxNodes) return id;
  for (const auto &order:q.orderBy) {
    const auto &key=q.expressions.at(order.expression);
    if (!key.outputColumn || *key.outputColumn>=project.rexKeys.size()) return id;
  }
  using Domain=std::pair<Binding,bool>;
  struct Terms {ExprId sum=0,count=0;};
  struct Rewrite {std::size_t slot; Domain domain;};
  std::map<Domain,Terms> shared;
  std::vector<Rewrite> averages;
  c.charge(project.rexKeys.size()*(sizeof(Rewrite)+sizeof(Domain)+sizeof(Terms)+3*sizeof(void *)));
  for (std::size_t i=0;i<project.rexKeys.size();++i) {
    c.stop();
    const auto ref=project.rexKeys[i];
    const auto [rq,re]=rexProvenance(plan,ref); if (rq!=q.id) continue;
    const auto &call=q.expressions.at(re);
    if (call.kind!=ModelExprKind::Call || call.extraOrEmpty().window || call.query ||
        call.operands.size()!=1) continue;
    const auto routine=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,1);
    if (!routine || routine->kind!=RoutineKind::Aggregate ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
          call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
      continue;
    const auto &name=routine->name;
    if (name!="AVG" && name!="SUM" && name!="COUNT") continue;
    const RexId operand=rexForChildExpr(plan,ref,call.operands.front());
    const auto argument=columnIdentity(operand);
    const auto &type=plan.program.types.get(rexExprSqlType(plan,operand));
    if (!argument || !boundScalarColumn(plan,operand) || signedIntegerBits(type)!=64) continue;
    if (plan.program.types.get(call.sqlType)!=resolveAggregateType(plan.program.sourceDialect,name,type).type)
      continue;
    const Domain domain{*argument,call.distinct};
    auto &terms=shared[domain];
    if (name=="AVG") averages.push_back({i,domain});
    if (name=="SUM") terms.sum=re;
    if (name=="COUNT") terms.count=re;
  }
  if (averages.empty()) return id;
  const auto typeBytes=plan.program.types.accountedBytes();
  const auto intType=plan.program.types.intern(resolveAggregateType(plan.program.sourceDialect,"COUNT",{}).type);
  c.charge(plan.program.types.accountedBytes()-typeBytes);
  const auto add=[&](ModelExpression e) {
    c.charge(sizeof(e)+e.name.size()*sizeof(std::string)+32+e.operands.size()*sizeof(ExprId));
    const auto expr=static_cast<ExprId>(q.expressions.size());
    q.expressions.push_back(std::move(e));
    return expr;
  };
  auto result=project;
  for (const auto &rewrite:averages) {
    c.stop();
    const auto &avg=q.expressions.at(rexProvenance(plan,project.rexKeys[rewrite.slot]).second);
    const auto origin=avg.origin;
    const auto argument=avg.operands.front();
    const auto resultType=avg.sqlType;
    const auto resultCategory=avg.type;
    const bool distinct=avg.distinct;
    auto &terms=shared.at(rewrite.domain);
    const auto aggregate=[&](const char *name,TypeId type,ValueType category) {
      ModelExpression call;
      call.kind=ModelExprKind::Call;
      call.name={"pg_catalog",name};
      call.origin=origin;
      call.operands={argument};
      call.sqlType=type;
      call.type=category;
      call.distinct=distinct;
      return add(std::move(call));
    };
    if (!terms.sum) terms.sum=aggregate("sum",resultType,resultCategory);
    if (!terms.count) terms.count=aggregate("count",intType,ValueType::Integer);
    ModelExpression division;
    division.kind=ModelExprKind::Call;
    division.name={"pg_catalog","numeric_div"};
    division.origin=origin;
    division.operands={terms.sum,terms.count};
    division.sqlType=resultType;
    division.type=resultCategory;
    result.rexKeys[rewrite.slot]=rexForModelExpr(plan,q.id,add(std::move(division)));
  }
  return append(std::move(result));
}

RelId HepPlanner::splitGroupingSets(RelId id, const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.empty() || project.rexKeys.size() > 32 ||
      project.rexKeys.size() != project.outputs.size()) return id;
  auto aggregateId = project.inputs.front();
  const auto &queryShape = modelQuery(plan, project.query);
  std::optional<RelNode> having;
  if (queryShape.having) {
    const auto &filter = plan.nodes.at(aggregateId);
    if (filter.kind != RelKind::Filter || filter.query != project.query ||
        filter.inputs.size() != 1 || filter.rexPredicates.empty()) return id;
    having = filter;
    aggregateId = filter.inputs.front();
  }
  const auto aggregate = plan.nodes.at(aggregateId);
  if (aggregate.kind != RelKind::Aggregate || aggregate.query != project.query ||
      aggregate.distinct || aggregate.inputs.size() != 1 ||
      aggregate.rexGroupingSets.size() < 2 || aggregate.rexGroupingSets.size() > 32 ||
      aggregate.rexKeys.size() > 32) return id;
  auto &query = plan.program.queries.at(project.query - 1);
  if (!query.catalogChecked || query.selectInto || !query.namedWindows.empty() ||
      query.projections.size() != project.rexKeys.size() || properties(aggregate.inputs.front()).mayHaveEffects)
    return id;
  // At the outer sort, only keys already present in the output are usable.
  for (const auto &order : query.orderBy) {
    const auto &key = query.expressions.at(order.expression);
    if (!key.outputColumn || *key.outputColumn >= project.rexKeys.size()) return id;
  }

  const auto &input = plan.nodes.at(aggregate.inputs.front());
  const auto scalar = [&](RexId ref) -> std::optional<Binding> {
    const auto column = rexIsBoundScalarColumn(plan, ref);
    if (!column || column->query != query.id || !containsOutput(input, *column)) return {};
    if (postgresGroupingType(plan.program.types.get(rexExprSqlType(plan, ref))).empty()) return {};
    if (auto id = columnIdentity(ref)) return id;
    const auto bi = rexBindingInfo(plan, ref);
    return bi ? std::optional<Binding>{Binding{bi->scope, bi->table, bi->column}} : std::nullopt;
  };
  c.charge(aggregate.rexKeys.size() * (sizeof(Binding) + sizeof(std::size_t) + 3 * sizeof(void *)) +
           aggregate.rexGroupingSets.size() * sizeof(std::uint32_t));
  std::map<Binding,std::size_t> positions;
  for (const auto key : aggregate.rexKeys) {
    c.stop();
    const auto binding = scalar(key);
    if (!binding) return id;
    positions.try_emplace(*binding, positions.size());
  }
  std::vector<std::uint32_t> setMasks;
  for (const auto &set : aggregate.rexGroupingSets) {
    c.stop();
    std::uint32_t mask = 0;
    for (const auto key : set) {
      const auto binding = scalar(key);
      if (!binding) return id;
      const auto pos = positions.find(*binding);
      if (pos == positions.end()) return id;
      mask |= std::uint32_t(1) << pos->second;
    }
    setMasks.push_back(mask);
  }
  struct Rewrite {
    ExprId expression;
    std::optional<std::size_t> groupColumn;
    std::vector<std::size_t> groupingArguments;
  };
  std::vector<Rewrite> rewrites;
  std::set<ExprId> verified;
  const auto check = [&](const auto &checkChild, RexId ref, bool predicate,
                         std::size_t depth) -> bool {
    c.stop();
    const auto [rq, eid] = rexProvenance(plan, ref);
    if (rq != query.id || depth >= c.options.maxDepth) return false;
    if (verified.count(eid)) return true;
    const auto &expr = query.expressions.at(eid);
    Rewrite rewrite{eid, {}, {}};
    if (const auto binding = scalar(ref)) {
      const auto pos = positions.find(*binding);
      if (pos == positions.end()) return false;
      rewrite.groupColumn = pos->second;
    } else if (expr.kind == ModelExprKind::Call) {
      if (expr.extraOrEmpty().window || expr.query || expr.operands.empty() ||
          (expr.routineResolved && (expr.extraOrEmpty().routineSchema != "pg_catalog" ||
                                   expr.routineVolatility != FunctionVolatility::Immutable))) return false;
      const auto builtin = builtinOperator(plan.program.sourceDialect, expr.name, expr.nameQuoted, expr.operands.size());
      if (!builtin || (expr.routineResolved && expr.routineKind != builtin->kind)) return false;
      if (builtin->name == "GROUPING") {
        if (expr.distinct || expr.operands.size() > 31) return false;
        c.charge(expr.operands.size() * sizeof(std::size_t));
        rewrite.groupingArguments.reserve(expr.operands.size());
        for (const auto argument : expr.operands) {
          const auto binding = scalar(rexForModelExpr(plan, query.id, argument));
          if (!binding) return false;
          const auto pos = positions.find(*binding);
          if (pos == positions.end()) return false;
          rewrite.groupingArguments.push_back(pos->second);
        }
      } else {
        if (builtin->kind != RoutineKind::Aggregate || expr.operands.size() != 1 ||
            (builtin->name != "COUNT" && builtin->name != "SUM" &&
             builtin->name != "MIN" && builtin->name != "MAX" && builtin->name != "AVG")) return false;
        const RexId argument = rexForChildExpr(plan, ref, expr.operands.front());
        const auto bits = signedIntegerBits(plan.program.types.get(rexExprSqlType(plan, argument)));
        if (!(builtin->name == "COUNT" && !expr.distinct && rexIsBareStar(plan, argument)) &&
            (!bits || !scalar(argument))) return false;
        if ((builtin->name == "SUM" || builtin->name == "AVG") && bits != 64) return false;
        c.charge(sizeof(ExprId) + 3 * sizeof(void *));
        verified.insert(eid);
        return true; // Aggregate operands still read the original input rows.
      }
    } else {
      if (!predicate || expr.extraOrEmpty().window || expr.query || expr.outputColumn) return false;
      const bool literal = (expr.kind == ModelExprKind::Number &&
                            signedIntegerBits(plan.program.types.get(expr.sqlType))) ||
                           (expr.kind == ModelExprKind::Boolean && !expr.extraOrEmpty().unresolvedBooleanName) ||
                           expr.kind == ModelExprKind::Null;
      const auto &op = expr.value;
      const bool binary = expr.kind == ModelExprKind::Binary && expr.operands.size() == 2 &&
          (op == "AND" || op == "OR" || op == "=" || op == "<>" || op == "!=" ||
           op == "<" || op == "<=" || op == ">" || op == ">=");
      const bool unary = expr.operands.size() == 1 && ((expr.kind == ModelExprKind::Unary && op == "NOT") ||
          expr.kind == ModelExprKind::IsNull || expr.kind == ModelExprKind::TruthTest);
      if (!literal && !binary && !unary) return false;
      for (auto operand : expr.operands)
        if (!checkChild(checkChild, rexForModelExpr(plan, query.id, operand), true, depth + 1)) return false;
      if (literal) {
        c.charge(sizeof(ExprId) + 3 * sizeof(void *));
        verified.insert(eid);
        return true;
      }
    }
    c.charge(sizeof(Rewrite) + sizeof(ExprId) + 3 * sizeof(void *));
    verified.insert(eid);
    rewrites.push_back(std::move(rewrite));
    return true;
  };
  for (const auto ref : project.rexKeys)
    if (!check(check, ref, false, 0)) return id;
  if (having)
    for (const auto ref : having->rexPredicates)
      if (!check(check, ref, true, 0)) return id;
  const auto maxExpressions = rewrites.size() * aggregate.rexGroupingSets.size() * 2;
  if (query.expressions.size() + maxExpressions > c.options.maxNodes) return id;

  const auto appendExpr = [&](ModelExpression value) {
    c.charge(sizeof(value) + value.value.size() + value.operands.size() * sizeof(ExprId));
    const auto ref = ExprId(query.expressions.size());
    query.expressions.push_back(std::move(value));
    return ref;
  };
  std::map<ExprId, ExprId> missingColumns;
  std::map<std::pair<ExprId, std::uint32_t>, ExprId> groupingValues;
  RelNode united;
  united.kind = RelKind::SetOperation;
  united.setKind = SetKind::Union;
  united.query = project.query;
  united.origin = project.origin;
  united.outputs = project.outputs;
  for (std::size_t i = 0; i < aggregate.rexGroupingSets.size(); ++i) {
    c.stop();
    auto branch = project;
    std::map<ExprId, ExprId> rewritten;
    const auto replace = [&](ExprId expression) {
      const auto it = rewritten.find(expression);
      return it == rewritten.end() ? expression : it->second;
    };
    const auto present = [&](std::size_t slot) {
      return (setMasks[i] & (std::uint32_t(1) << slot)) != 0;
    };
    for (const auto &action : rewrites) {
      c.stop();
      const auto originalId = action.expression;
      const auto &original = query.expressions.at(originalId);
      ExprId replacement = originalId;
      if (action.groupColumn) {
        if (present(*action.groupColumn)) continue;
        const auto match = missingColumns.find(originalId);
        if (match != missingColumns.end()) {
          replacement = match->second;
        } else {
          const auto type = original.type;
          const auto sqlType = original.sqlType;
          const auto origin = original.origin;
          ModelExpression null;
          null.kind = ModelExprKind::Null;
          null.type = ValueType::Null;
          null.origin = origin;
          const auto nullRef = appendExpr(std::move(null));
          const auto typeName = postgresGroupingType(plan.program.types.get(sqlType));
          auto target = std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
          c.charge(sizeof(*target) + sizeof(std::string) + typeName.size());
          target->name = {std::string(typeName)};
          ModelExpression cast;
          cast.kind = ModelExprKind::Cast;
          cast.type = type;
          cast.sqlType = sqlType;
          cast.origin = origin;
          cast.castType = std::move(target);
          cast.operands = {nullRef};
          replacement = appendExpr(std::move(cast));
          c.charge(sizeof(ExprId) * 2 + 3 * sizeof(void *));
          missingColumns.emplace(originalId, replacement);
        }
      } else if (!action.groupingArguments.empty()) {
        std::uint32_t mask = 0;
        for (const auto slot : action.groupingArguments)
          mask = (mask << 1) | std::uint32_t(!present(slot));
        const auto key = std::make_pair(originalId, mask);
        const auto match = groupingValues.find(key);
        if (match != groupingValues.end()) {
          replacement = match->second;
        } else {
          ModelExpression value;
          value.kind = ModelExprKind::Number;
          value.type = ValueType::Integer;
          value.sqlType = original.sqlType;
          value.origin = original.origin;
          value.value = std::to_string(mask);
          replacement = appendExpr(std::move(value));
          c.charge(sizeof(key) + sizeof(ExprId) + 3 * sizeof(void *));
          groupingValues.emplace(key, replacement);
        }
      } else if (std::any_of(original.operands.begin(), original.operands.end(),
                            [&](ExprId operand) { return replace(operand) != operand; })) {
        auto predicate = original;
        for (auto &operand : predicate.operands) operand = replace(operand);
        replacement = appendExpr(std::move(predicate));
      }
      if (replacement != originalId) {
        c.charge(sizeof(ExprId) * 2 + 3 * sizeof(void *));
        rewritten.emplace(originalId, replacement);
      }
    }
    for (auto &key : branch.rexKeys) {
      const auto orig = rexProvenance(plan, key).second;
      if (const auto next = replace(orig); next != orig)
        key = rexForModelExpr(plan, query.id, next);
    }
    auto grouped = aggregate;
    grouped.rexKeys = aggregate.rexGroupingSets[i];
    grouped.rexGroupingSets.clear();
    auto branchInput = append(std::move(grouped));
    if (having) {
      auto filter = *having;
      filter.inputs = {branchInput};
      for (auto &predicate : filter.rexPredicates) {
        const auto orig = rexProvenance(plan, predicate).second;
        if (const auto next = replace(orig); next != orig)
          predicate = rexForModelExpr(plan, query.id, next);
      }
      branchInput = append(std::move(filter));
    }
    branch.inputs = {branchInput};
    united.inputs.push_back(append(std::move(branch)));
  }
  return append(std::move(united));
}

} // namespace quesail::sql::optimizer::detail
