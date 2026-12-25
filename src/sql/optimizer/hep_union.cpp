#include "hep_internal.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

const RelNode *HepPlanner::directSetInput(RelId id, compiler::QueryId owner) {
  const auto &node = plan.nodes.at(id);
  if (node.kind != RelKind::Project) return &node;
  if (node.query != owner || node.inputs.size() != 1) return nullptr;
  const auto &input = plan.nodes.at(node.inputs.front());
  if (!columns(node.outputs, input.outputs) || node.rexKeys.size() != input.outputs.size())
    return nullptr;
  for (std::size_t i = 0; i < node.rexKeys.size(); ++i) {
    c.stop();
    const auto col = boundScalarColumn(plan, node.rexKeys[i]);
    if (!col || !same(*col, input.outputs[i])) return nullptr;
  }
  return &input;
}

std::optional<std::vector<RelId>> HepPlanner::collectDirectSetArms(const RelNode &root) {
  constexpr std::size_t maxArms = 8;
  if (root.inputs.size() < 2 || root.inputs.size() > maxArms) return {};
  const auto width = root.outputs.size();
  const bool flatten = isUnionAll(root);
  std::vector<RelId> pending, leaves;
  pending.reserve(maxArms);
  leaves.reserve(maxArms);
  pending.insert(pending.end(), root.inputs.rbegin(), root.inputs.rend());
  c.charge(2 * maxArms * sizeof(RelId));
  while (!pending.empty()) {
    c.stop();
    const auto id = pending.back();
    pending.pop_back();
    const auto &arm = plan.nodes.at(id);
    if (!arm.query || arm.outputs.size() != width || properties(id).mayHaveEffects) return {};
    const auto &query = modelQuery(plan, arm.query);
    if (query.setOperation) {
      if (!flatten) return {};
      const auto *set = directSetInput(id, query.id);
      if (!set || !isUnionAll(*set) || set->query != query.id || set->outputs.size() != width ||
          set->inputs.size() < 2 || set->inputs.size() > maxArms - leaves.size() - pending.size() ||
          query.setOperation->recursive ||
          query.limit || query.offset || !query.orderBy.empty()) return {};
      pending.insert(pending.end(), set->inputs.rbegin(), set->inputs.rend());
      continue;
    }
    if (!query.catalogChecked || query.projections.size() != width ||
        (arm.kind != RelKind::Scan &&
         (arm.kind != RelKind::Project || arm.inputs.size() != 1 || arm.rexKeys.size() != width ||
          plan.nodes.at(arm.inputs.front()).kind != RelKind::Scan))) return {};
    for (std::size_t i = 0; i < width; ++i) {
      const RexId field = rexForModelExpr(plan, query.id, query.projections[i].expression);
      if (arm.kind == RelKind::Project && !rexSameRef(plan, arm.rexKeys[i], field)) return {};
      const auto column = boundScalarColumn(plan, field);
      if (!column || (arm.kind == RelKind::Scan && !same(*column, arm.outputs[i]))) return {};
    }
    leaves.push_back(id);
  }
  return leaves;
}

compiler::TypeId HepPlanner::directSetArmType(RelId leaf, std::size_t ordinal) {
  const auto &query = modelQuery(plan, plan.nodes.at(leaf).query);
  return query.expressions.at(query.projections[ordinal].expression).sqlType;
}

std::optional<std::vector<RelId>> HepPlanner::verifiedAggregateUnionLeaves(const RelNode &root) {
  const auto leaves = collectDirectSetArms(root);
  if (!leaves) return {};
  const auto width = root.outputs.size();
  c.charge(width * sizeof(compiler::TypeId));
  std::vector<compiler::TypeId> types(width);
  for (const auto leaf : *leaves) {
    const auto &query = modelQuery(plan, plan.nodes.at(leaf).query);
    for (std::size_t i = 0; i < width; ++i) {
      c.stop();
      const auto typeId = query.expressions.at(query.projections[i].expression).sqlType;
      const auto &type = plan.program.types.get(typeId);
      const auto bits = signedIntegerBits(type);
      const auto decimal = boundedPostgresNumeric(type);
      if (!bits && !decimal) return {};
      if (leaf != leaves->front()) {
        const auto &expected = plan.program.types.get(types[i]);
        if (bits != signedIntegerBits(expected) || decimal != boundedPostgresNumeric(expected)) return {};
      }
      types[i] = typeId;
    }
  }
  return leaves;
}

RelId HepPlanner::pullUpUnionConstants(RelId id,const RelNode &set) {
  using namespace compiler;
  if (!postgresSemantics || !isUnionAll(set) ||
      set.inputs.size()!=2 || set.outputs.size()<2 || set.outputs.size()>64)
    return id;
  auto &q=plan.program.queries.at(set.query-1);
  if (!q.setOperation || q.setOperation->recursive || q.projections.size()!=set.outputs.size() ||
      q.tables.size()!=1 || !q.tables.front().pseudo ||
      q.expressions.size()+2*set.outputs.size()>c.options.maxNodes)
    return id;
  const auto &left=plan.nodes.at(set.inputs[0]), &right=plan.nodes.at(set.inputs[1]);
  const auto directArm=[&](const RelNode &arm,QueryId expected) {
    return arm.kind==RelKind::Project && arm.query==expected && arm.inputs.size()==1 &&
        arm.rexKeys.size()==set.outputs.size() && arm.outputs.size()==set.outputs.size() &&
        plan.nodes.at(arm.inputs.front()).kind==RelKind::Scan;
  };
  if (!directArm(left,q.setOperation->left) || !directArm(right,q.setOperation->right) ||
      properties(left.inputs.front()).mayHaveEffects || properties(right.inputs.front()).mayHaveEffects)
    return id;
  for (const auto &field:set.outputs)
    if (std::count_if(set.outputs.begin(),set.outputs.end(),[&](const auto &other){return same(field,other);})!=1)
      return id;

  const auto integerLiteral=[](const ModelExpression &e) {
    return e.kind==ModelExprKind::Number && !e.value.empty() && e.value.size()<=19 &&
        e.value.find_first_not_of("0123456789")==std::string::npos;
  };
  const auto typedNull=[&](const ModelExpression &e,QueryId owner) {
    return e.kind==ModelExprKind::Cast && e.operands.size()==1 && e.castType &&
        modelQuery(plan,owner).expressions.at(e.operands.front()).kind==ModelExprKind::Null;
  };
  const auto pure=[&](RexId ref) {
    if (!rexExprFlags(plan,ref).hasModel) return false;
    const auto [qid,eid]=rexProvenance(plan,ref); const auto &expr=modelQuery(plan,qid).expressions.at(eid);
    return !expr.localSymbol && !expr.query && !expr.extraOrEmpty().window &&
        (boundScalarColumn(plan,ref).has_value() || integerLiteral(expr) || typedNull(expr,qid));
  };
  std::vector<bool> fixed(set.outputs.size());
  c.charge(set.outputs.size()*(sizeof(bool)+sizeof(RexId)));
  for (std::size_t i=0;i<set.outputs.size();++i) {
    c.stop();
    const RexId output=rexForModelExpr(plan,q.id,q.projections[i].expression);
    const auto field=rexIsBoundScalarColumn(plan,output);
    const auto [lq,le]=rexProvenance(plan,left.rexKeys[i]); const auto [rq,re]=rexProvenance(plan,right.rexKeys[i]);
    if (!field || !same(*field,set.outputs[i]) || lq!=left.query || rq!=right.query ||
        !rexSameIntegerType(plan,left.rexKeys[i],right.rexKeys[i]) || !rexSameIntegerType(plan,left.rexKeys[i],output) ||
        !pure(left.rexKeys[i]) || !pure(right.rexKeys[i])) return id;
    const auto &a=modelQuery(plan,lq).expressions.at(le), &b=modelQuery(plan,rq).expressions.at(re);
    fixed[i]=(integerLiteral(a) && integerLiteral(b) && a.value==b.value) ||
        (typedNull(a,left.query) && typedNull(b,right.query));
  }
  if (std::all_of(fixed.begin(),fixed.end(),[](auto constant){return constant;}))
    fixed[0]=false; // Retain one field to represent input cardinality.
  if (std::none_of(fixed.begin(),fixed.end(),[](auto constant){return constant;})) return id;

  RelNode projection;
  projection.kind=RelKind::Project;
  projection.query=q.id;
  projection.origin=set.origin;
  projection.outputs=set.outputs;
  const auto add=[&](ModelExpression e) {
    c.charge(sizeof(e)+e.value.size()+e.operands.size()*sizeof(ExprId));
    const auto expression=static_cast<ExprId>(q.expressions.size());
    q.expressions.push_back(std::move(e));
    return expression;
  };
  for (std::size_t i=0;i<fixed.size();++i) {
    c.stop();
    auto value=q.projections[i].expression;
    if (fixed[i]) {
      const auto [lq,le]=rexProvenance(plan,left.rexKeys[i]); auto literal=modelQuery(plan,lq).expressions.at(le);
      if (literal.kind==ModelExprKind::Cast) {
        const auto inner=modelQuery(plan,left.query).expressions.at(literal.operands.front());
        literal.operands={add(inner)};
      }
      value=add(std::move(literal));
    }
    projection.rexKeys.push_back(rexForModelExpr(plan,q.id,value));
  }
  auto shortened=set;
  shortened.outputs.clear();
  for (std::size_t i=0;i<fixed.size();++i)
    if (!fixed[i]) shortened.outputs.push_back(set.outputs[i]);
  for (auto &arm:shortened.inputs) {
    auto branch=plan.nodes.at(arm);
    std::vector<RexId> keys;
    std::vector<ColumnRef> outputs;
    for (std::size_t i=0;i<fixed.size();++i) {
      if (fixed[i]) continue;
      keys.push_back(branch.rexKeys[i]);
      outputs.push_back(branch.outputs[i]);
    }
    branch.rexKeys=std::move(keys);
    branch.outputs=std::move(outputs);
    arm=append(std::move(branch));
  }
  projection.inputs={append(std::move(shortened))};
  return append(std::move(projection));
}

RelId HepPlanner::pushProjectionIntoUnion(RelId id,const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size()) return id;
  const auto &wrapper=plan.nodes.at(project.inputs.front());
  const auto &q=modelQuery(plan,project.query);
  if (!q.catalogChecked || wrapper.kind!=RelKind::Subquery || wrapper.query!=q.id ||
      !wrapper.table || *wrapper.table>=q.tables.size() || wrapper.inputs.size()!=1 ||
      wrapper.correlated || wrapper.scalar || wrapper.materialized || wrapper.outputs.empty() ||
      wrapper.outputs.size()>64)
    return id;
  const auto &relation=q.tables[*wrapper.table];
  if (!relation.name.empty() || !relation.query || !relation.definition ||
      !relation.definition->complete || !relation.definition->arityKnown)
    return id;
  const auto &owner=modelQuery(plan,relation.query);
  const auto *input=directSetInput(wrapper.inputs.front(),owner.id);
  if (!input || !isUnionAll(*input) || !owner.setOperation || owner.setOperation->recursive ||
      owner.limit || owner.offset || !owner.orderBy.empty() ||
      wrapper.outputs.size()!=input->outputs.size())
    return id;
  for (const auto &order:q.orderBy) {
    const auto &key=q.expressions.at(order.expression);
    if (key.outputColumn && *key.outputColumn<project.rexKeys.size()) continue;
    const auto field=boundScalarColumn(plan,rexForModelExpr(plan,q.id,order.expression));
    if (!field || !containsOutput(project,*field)) return id;
  }

  const auto arms=verifySetArms(*input,owner,SetColumnTypes::NativeScalars);
  if (!arms) return id;
  std::vector<std::size_t> positions;
  c.charge(project.rexKeys.size()*sizeof(std::size_t));
  for (auto ref:project.rexKeys) {
    c.stop();
    const auto column=rexIsBoundScalarColumn(plan,ref);
    const auto bi=rexBindingInfo(plan,ref);
    if (!column || column->query!=q.id || !bi || column->table!=wrapper.table) return id;
    const auto ordinal=bi->column;
    if (ordinal>=wrapper.outputs.size() || !same(*column,wrapper.outputs[ordinal])) return id;
    const auto type=owner.expressions.at(owner.projections[ordinal].expression).sqlType;
    if (!identicalPostgresUnionTypes(plan.program.types.get(type),plan.program.types.get(rexExprSqlType(plan,ref))))
      return id;
    positions.push_back(ordinal);
  }
  if (positions.size()>=input->outputs.size()) return id; // The rule reduces row width.
  auto result=*input;
  result.inputs.clear();
  result.outputs.clear();
  for (auto ordinal:positions) result.outputs.push_back(input->outputs[ordinal]);
  for (const auto &arm:*arms) {
    c.stop();
    const auto &branch=plan.nodes.at(arm.input);
    const auto &block=modelQuery(plan,branch.query);
    RelNode narrowed;
    narrowed.kind=RelKind::Project;
    narrowed.query=branch.query;
    narrowed.origin=branch.origin;
    narrowed.inputs=branch.kind==RelKind::Project?branch.inputs:std::vector<RelId>{arm.input};
    std::vector<IntegerWidening> conversions;
    for (std::size_t output=0;output<positions.size();++output) {
      const auto ordinal=positions[output];
      narrowed.outputs.push_back(branch.outputs[ordinal]);
      narrowed.rexKeys.push_back(rexForModelExpr(plan,block.id,block.projections[ordinal].expression));
      const auto cast=std::lower_bound(arm.widenings.begin(),arm.widenings.end(),ordinal,
          [](const auto &conversion, auto column) { return conversion.ordinal<column; });
      if (cast!=arm.widenings.end() && cast->ordinal==ordinal) {
        c.charge(sizeof(IntegerWidening));
        conversions.push_back({output,cast->source,cast->target});
      }
    }
    result.inputs.push_back(applySetWidenings({append(std::move(narrowed)),std::move(conversions)}));
  }
  RelNode rename;
  rename.kind=RelKind::Rename;
  rename.query=project.query;
  rename.origin=project.origin;
  rename.inputs={append(std::move(result))};
  rename.outputs=project.outputs;
  return append(std::move(rename));
}

RelId HepPlanner::pushAggregateIntoUnion(RelId id, const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.empty() || project.rexKeys.size() > 64 ||
      project.rexKeys.size() != project.outputs.size()) return id;
  auto finalAggregate = plan.nodes.at(project.inputs.front());
  if (finalAggregate.kind != RelKind::Aggregate || finalAggregate.query != project.query ||
      finalAggregate.distinct || finalAggregate.inputs.size() != 1 ||
      !finalAggregate.rexGroupingSets.empty() || finalAggregate.rexKeys.size() > 64) return id;
  const auto wrapper = plan.nodes.at(finalAggregate.inputs.front());
  if (wrapper.kind != RelKind::Subquery || wrapper.query != project.query ||
      wrapper.inputs.size() != 1 || !wrapper.table || wrapper.correlated ||
      wrapper.scalar || wrapper.materialized || wrapper.outputs.empty() ||
      wrapper.outputs.size() > 64) return id;
  if (!columns(finalAggregate.outputs, wrapper.outputs)) return id;
  auto &query = plan.program.queries.at(project.query - 1);
  const auto &relation = query.tables.at(*wrapper.table);
  if (!query.catalogChecked || query.where || query.having || query.selectInto ||
      !relation.query || !relation.definition || !relation.definition->arityKnown) return id;
  for (const auto &item : query.orderBy) {
    const auto &expression = query.expressions.at(item.expression);
    if (expression.outputColumn && *expression.outputColumn < project.outputs.size()) continue;
    const auto column = boundScalarColumn(plan, rexForModelExpr(plan, query.id, item.expression));
    if (!column || !containsOutput(project, *column)) return id;
  }
  const auto &unionQuery = modelQuery(plan, relation.query);
  if (!unionQuery.setOperation || unionQuery.setOperation->recursive || unionQuery.limit || unionQuery.offset ||
      !unionQuery.orderBy.empty()) return id;
  const auto *operand = directSetInput(wrapper.inputs.front(), unionQuery.id);
  if (!operand || !isUnionAll(*operand) || operand->query != unionQuery.id || operand->inputs.size() < 2 ||
      operand->outputs.size() != wrapper.outputs.size()) return id;
  const auto leaves = verifiedAggregateUnionLeaves(*operand);
  if (!leaves) return id;
  auto united = *operand;

  const auto width = wrapper.outputs.size();
  std::vector<bool> grouping(width);
  std::vector<RexId> partialKeys;
  std::vector<ColumnRef> partialOutputs;
  c.charge(width * sizeof(bool) + (finalAggregate.rexKeys.size() + project.rexKeys.size()) *
                                   (sizeof(RexId) + sizeof(ColumnRef)));
  const auto integer = [&](RexId ref) { return rexSignedIntBits(plan, ref); };
  const auto position = [&](RexId ref) -> std::optional<std::size_t> {
    const auto column = rexIsBoundScalarColumn(plan, ref);
    if (!column || column->query != query.id || column->table != *wrapper.table) return {};
    const auto bi = rexBindingInfo(plan, ref); if (!bi) return {};
    const auto index = bi->column;
    if (index >= width || !same(wrapper.outputs.at(index), *column)) return {};
    return index;
  };
  for (const auto key : finalAggregate.rexKeys) {
    c.stop();
    const auto index = position(key);
    if (!index || !integer(key) || grouping[*index]) return id;
    grouping[*index] = true;
    partialKeys.push_back(key);
    partialOutputs.push_back(wrapper.outputs[*index]);
  }
  c.charge(partialKeys.size() * sizeof(ColumnRef));
  std::vector<ColumnRef> branchGroups;
  branchGroups.reserve(partialKeys.size());
  const auto redundant = [&](RelId arm) {
    c.stop();
    const auto &facts = properties(arm);
    if (facts.rows.maximum && *facts.rows.maximum <= 1) return true;
    if (partialKeys.empty()) return false;
    const auto &fields = plan.nodes.at(arm).outputs;
    branchGroups.clear();
    for (std::size_t i = 0; i < grouping.size(); ++i)
      if (grouping[i]) branchGroups.push_back(fields[i]);
    return coversNonNullUniqueKey(facts, branchGroups);
  };
  // One row per group in every arm means there is nothing to reduce locally.
  if (std::all_of(leaves->begin(), leaves->end(), redundant)) return id;

  enum class AggregateState { Min, Max, Count, Sum };
  struct PartialState { RexId call; AggregateState operation; ExprId predicate; bool synthesized; };
  struct AggregateOutput { std::size_t value; std::optional<std::size_t> divisor; };
  using FilterOperand = std::variant<std::size_t, std::string>;
  using FilterKey = std::tuple<ModelExprKind, std::string, std::vector<FilterOperand>>;
  std::map<FilterKey, ExprId> verifiedFilters;
  std::map<std::tuple<std::size_t, AggregateState, ExprId>, std::size_t> stateOrdinals;
  std::vector<PartialState> states;
  std::vector<std::optional<AggregateOutput>> finalStates(project.rexKeys.size());
  c.charge(project.rexKeys.size() * 256);
  const auto verifiedFilter = [&](ExprId predicate) -> std::optional<ExprId> {
    const auto &condition = query.expressions.at(predicate);
    const auto fields = totalPredicateColumns(plan, rexForModelExpr(plan, query.id, predicate));
    if (!fields || !std::all_of(fields->begin(), fields->end(), [&](const auto &field) {
          return containsOutput(wrapper, field);
        })) return {};
    std::vector<FilterOperand> operands;
    for (const auto operand : condition.operands) {
      if (const auto index = position(rexForModelExpr(plan, query.id, operand))) {
        operands.push_back(*index);
      } else {
        const auto &value = query.expressions.at(operand);
        if (value.kind != ModelExprKind::Number) return {};
        operands.push_back(value.value);
      }
    }
    return verifiedFilters.try_emplace({condition.kind, condition.value, std::move(operands)}, predicate)
        .first->second;
  };
  const auto useState = [&](std::size_t input, AggregateState operation, ExprId predicate,
                            RexId call, bool synthesized = false) {
    const auto [entry, inserted] = stateOrdinals.try_emplace({input, operation, predicate}, states.size());
    if (inserted) states.push_back({call, operation, predicate, synthesized});
    return entry->second;
  };
  for (std::size_t i = 0; i < project.rexKeys.size(); ++i) {
    c.stop();
    const auto ref = project.rexKeys[i];
    const auto [rq, re] = rexProvenance(plan, ref); if (rq != query.id) return id;
    if (const auto index = position(ref)) { if (!grouping[*index]) return id; continue; }
    RexId callRef = ref; ExprId predicate = 0; const auto &result = query.expressions.at(re);
    if (result.kind == ModelExprKind::AggregateFilter) {
      if (result.operands.size() != 2) return id;
      const auto verified = verifiedFilter(result.operands[1]);
      if (!verified) return id;
      predicate = *verified;
      callRef = rexForChildExpr(plan, ref, result.operands.front());
    }
    const auto name = nativeUnaryAggregate(callRef);
    const bool average = name == "AVG";
    if (name != "MIN" && name != "MAX" && name != "COUNT" && name != "SUM" && !average) return id;
    const auto operation = name == "COUNT" ? AggregateState::Count :
                           name == "SUM" || average ? AggregateState::Sum :
                           name == "MIN" ? AggregateState::Min : AggregateState::Max;
    const auto [cq, ce] = rexProvenance(plan, callRef); const auto &call = modelQuery(plan, cq).expressions.at(ce);
    const RexId argument = rexForChildExpr(plan, callRef, call.operands.front());
    const bool countRows = operation == AggregateState::Count && rexIsBareStar(plan, argument);
    const auto index = countRows ? std::optional<std::size_t>{width} : position(argument);
    if (!index) return id;
    const auto &argumentType = plan.program.types.get(rexExprSqlType(plan, argument));
    const auto decimal = boundedPostgresNumeric(argumentType);
    if (operation == AggregateState::Sum) {
      // A bigint or a numeric typmod bounds each finite input well below
      // the native numeric result limit, even after a bigint row count.
      // Smaller integer SUMs can overflow bigint after reassociation.
      if ((integer(argument) != 64 && !decimal) || plan.program.types.get(call.sqlType) !=
          resolveAggregateType(plan.program.sourceDialect, name, argumentType).type)
        return id;
    } else if (operation == AggregateState::Count) {
      if (integer(ref) != 64 || (!countRows && !integer(argument) && !decimal)) return id;
    } else if (decimal) {
      // Equal inputs have the same declared scale in every arm, so the
      // selected representative has the same numeric representation.
      if (plan.program.types.get(call.sqlType) != resolveAggregateType(plan.program.sourceDialect, name, argumentType).type)
        return id;
    } else if (!integer(argument) || integer(ref) != integer(argument)) return id;
    AggregateOutput output{useState(*index, operation, predicate, callRef, average), std::nullopt};
    if (average) output.divisor = useState(*index, AggregateState::Count, predicate, callRef, true);
    finalStates[i] = output;
  }
  if (states.empty() || query.expressions.size() + 5 * states.size() + project.rexKeys.size() > c.options.maxNodes)
    return id;

  // Separate state slots let one source column serve as a group key and
  // feed distinct aggregates without changing the owning input relation.
  const auto stateTable = query.tables.size();
  auto stateShape = std::make_shared<TableDefinition>();
  ModelTable stateInput;
  stateInput.pseudo = true;
  stateInput.definition = stateShape;
  c.charge(sizeof(TableDefinition) + sizeof(ModelTable) + states.size() * (sizeof(ColumnDefinition) + sizeof(SqlType)));
  std::vector<ExprId> rolledStates;
  rolledStates.reserve(states.size());
  const auto appendExpression = [&](ModelExpression expression) {
    c.charge(sizeof(expression) + expression.operands.size() * sizeof(ExprId) + 64);
    const auto id = static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(expression));
    return id;
  };
  for (std::size_t i = 0; i < states.size(); ++i) {
    c.stop();
    const auto &state = states[i];
    RexId partialRef = state.call;
    const auto [pq, pe] = rexProvenance(plan, partialRef); auto call = modelQuery(plan, pq).expressions.at(pe);
    if (state.synthesized) {
      const bool count = state.operation == AggregateState::Count;
      const auto &operand = query.expressions.at(call.operands.front());
      const auto type = resolveAggregateType(plan.program.sourceDialect, count ? "COUNT" : "SUM",
                                             plan.program.types.get(operand.sqlType)).type;
      const auto before = plan.program.types.accountedBytes();
      ModelExpression partial;
      partial.kind = ModelExprKind::Call;
      partial.origin = call.origin;
      partial.name = {"pg_catalog", count ? "count" : "sum"};
      partial.operands = call.operands;
      partial.sqlType = plan.program.types.intern(type);
      partial.type = valueCategory(type);
      c.charge(plan.program.types.accountedBytes() - before);
      partialRef = rexForModelExpr(plan, query.id, appendExpression(partial));
      call = std::move(partial);
    }
    if (state.predicate) {
      ModelExpression filtered;
      filtered.kind = ModelExprKind::AggregateFilter;
      filtered.origin = call.origin;
      filtered.type = call.type;
      filtered.sqlType = call.sqlType;
      filtered.operands = {rexProvenance(plan, partialRef).second, state.predicate};
      partialRef = rexForModelExpr(plan, query.id, appendExpression(std::move(filtered)));
    }
    const auto field = "aggregate_state_" + std::to_string(i + 1);
    stateShape->columns.push_back({field, call.type, std::make_shared<const SqlType>(plan.program.types.get(call.sqlType))});
    ModelExpression reference;
    reference.kind = ModelExprKind::Name;
    reference.name = {field};
    reference.origin = call.origin;
    reference.type = call.type;
    reference.sqlType = call.sqlType;
    reference.binding = ColumnBinding{stateTable, i, query.id};
    const auto stateRef = appendExpression(std::move(reference));
    partialKeys.push_back(partialRef);
    partialOutputs.push_back({query.id, stateTable, field});
    if (state.operation != AggregateState::Count) {
      call.operands = {stateRef};
      rolledStates.push_back(appendExpression(std::move(call)));
      continue;
    }

    // Each global branch emits a COUNT even when its input is empty.
    // Recombine nonnegative bigint states exactly before restoring bigint.
    const auto before = plan.program.types.accountedBytes();
    const auto numeric = plan.program.types.intern(
        resolveAggregateType(plan.program.sourceDialect, "SUM", plan.program.types.get(call.sqlType)).type);
    c.charge(plan.program.types.accountedBytes() - before);
    ModelExpression sum;
    sum.kind = ModelExprKind::Call;
    sum.origin = call.origin;
    sum.name = {"pg_catalog", "sum"};
    sum.operands = {stateRef};
    sum.type = ValueType::Decimal;
    sum.sqlType = numeric;
    auto bigint = std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
    bigint->name = {"bigint"};
    c.charge(sizeof(*bigint) + sizeof(std::string) + 8);
    ModelExpression cast;
    cast.kind = ModelExprKind::Cast;
    cast.origin = call.origin;
    cast.castType = std::move(bigint);
    cast.operands = {appendExpression(std::move(sum))};
    cast.type = call.type;
    cast.sqlType = call.sqlType;
    rolledStates.push_back(appendExpression(std::move(cast)));
  }
  query.tables.push_back(std::move(stateInput));
  auto result = project;
  for (std::size_t i = 0; i < finalStates.size(); ++i) {
    if (!finalStates[i]) continue;
    const auto output = *finalStates[i];
    const auto value = rolledStates[output.value];
    if (!output.divisor) {
      result.rexKeys[i] = rexForModelExpr(plan, query.id, value);
      continue;
    }
    // A NULL sum denotes no non-NULL inputs. PostgreSQL's strict numeric
    // division returns NULL in that case, including the empty global group.
    ModelExpression division;
    division.kind = ModelExprKind::Call;
    division.origin = rexExprOrigin(plan, project.rexKeys[i]);
    division.name = {"pg_catalog", "numeric_div"};
    division.operands = {value, rolledStates[*output.divisor]};
    division.type = rexExprValueType(plan, project.rexKeys[i]);
    division.sqlType = rexExprSqlType(plan, project.rexKeys[i]);
    result.rexKeys[i] = rexForModelExpr(plan, query.id, appendExpression(std::move(division)));
  }
  united.inputs.clear();
  united.outputs = partialOutputs;
  for (const auto arm : *leaves) {
    auto source = wrapper;
    source.inputs = {arm};
    auto partial = finalAggregate;
    partial.inputs = {append(std::move(source))};
    auto output = project;
    output.inputs = {append(std::move(partial))};
    output.rexKeys = partialKeys;
    output.outputs = partialOutputs;
    united.inputs.push_back(append(std::move(output)));
  }
  finalAggregate.outputs = std::move(partialOutputs);
  finalAggregate.inputs = {append(std::move(united))};
  result.inputs = {append(std::move(finalAggregate))};
  return append(std::move(result));
}

std::optional<std::vector<VerifiedSetArm>> HepPlanner::verifySetArms(
      const RelNode &set, const compiler::ModelStatement &owner, SetColumnTypes allowed) {
  const auto width = set.outputs.size();
  if (set.kind != RelKind::SetOperation || set.setAlgorithm != SetAlgorithm::Native ||
      !owner.setOperation || owner.setOperation->recursive || !width || width > 64 ||
      set.query != owner.id || owner.projections.size() != width)
    return {};
  if (!isUnionAll(set) && (set.inputs.size() != 2 || plan.nodes.at(set.inputs[0]).query != owner.setOperation->left ||
                                                    plan.nodes.at(set.inputs[1]).query != owner.setOperation->right))
    return {};
  const auto leaves = collectDirectSetArms(set);
  if (!leaves) return {};
  std::vector<VerifiedSetArm> arms;
  arms.reserve(leaves->size());
  for (const auto leaf : *leaves) arms.push_back({leaf, {}});
  c.charge(arms.size() * sizeof(VerifiedSetArm));
  for (std::size_t ordinal = 0; ordinal < width; ++ordinal) {
    const auto target = owner.expressions.at(owner.projections[ordinal].expression).sqlType;
    const auto &expected = plan.program.types.get(target);
    const auto bits = signedIntegerBits(expected);
    if (allowed == SetColumnTypes::SignedIntegers && !bits) return {};
    bool hasExactInput = false;
    for (auto &arm : arms) {
      c.stop();
      const auto source = directSetArmType(arm.input, ordinal);
      const auto &actual = plan.program.types.get(source);
      if (identicalPostgresUnionTypes(expected, actual)) {
        hasExactInput = true;
        continue;
      }
      const auto sourceBits = signedIntegerBits(actual);
      if (!bits || !sourceBits || *sourceBits >= *bits) return {};
      c.charge(sizeof(IntegerWidening));
      arm.widenings.push_back({ordinal, source, target});
    }
    if (!hasExactInput) return {};
  }
  return arms;
}

RelId HepPlanner::applySetWidenings(VerifiedSetArm arm) {
  if (arm.widenings.empty()) return arm.input;
  const auto &input = plan.nodes.at(arm.input);
  RelNode cast;
  cast.kind = RelKind::Coerce;
  cast.query = input.query;
  cast.origin = input.origin;
  cast.outputs = input.outputs;
  cast.inputs = {arm.input};
  cast.integerWidenings = std::move(arm.widenings);
  return append(std::move(cast));
}

RelId HepPlanner::pushSetFilter(RelId id, const RelNode &filter, const RelNode &wrapper) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      filter.kind != RelKind::Filter || filter.rexPredicates.empty() ||
      wrapper.kind != RelKind::Subquery || wrapper.correlated || wrapper.scalar || wrapper.materialized ||
      wrapper.inputs.size() != 1 || !wrapper.table || wrapper.query != filter.query)
    return id;
  const auto &query = modelQuery(plan, filter.query);
  if (query.kind != StatementKind::Select || *wrapper.table >= query.tables.size()) return id;
  const auto &table = query.tables[*wrapper.table];
  if (!table.query || !table.definition || !table.definition->complete || !table.definition->arityKnown)
    return id;
  const auto &setQuery = modelQuery(plan, table.query);
  if (!setQuery.setOperation || setQuery.setOperation->recursive || setQuery.limit || setQuery.offset ||
      !setQuery.orderBy.empty()) return id;
  const auto *set = directSetInput(wrapper.inputs.front(), setQuery.id);
  if (!set || set->outputs.size() != wrapper.outputs.size()) return id;
  for (auto predicate : filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan, predicate, query.id)) return id;
    const auto refs = totalPredicateColumns(plan, predicate);
    if (!refs || refs->empty() || !std::all_of(refs->begin(), refs->end(), [&](const auto &column) {
          return column.query == query.id && column.table == *wrapper.table && containsOutput(wrapper, column);
        })) return id;
  }
  auto arms = verifySetArms(*set, setQuery, SetColumnTypes::NativeScalars);
  if (!arms) return id;
  // Each arm keeps the set alias's output coordinates. Predicates still
  // reference their original, immutable query expression arena.
  auto moved = *set;
  moved.outputs = filter.outputs;
  auto wrappedFilter = [&](RelId arm) {
    RelNode alias;
    alias.kind = RelKind::Rename;
    alias.query = wrapper.query;
    alias.origin = wrapper.origin;
    alias.outputs = wrapper.outputs;
    alias.inputs = {arm};
    auto selection = filter;
    selection.inputs = {append(std::move(alias))};
    return append(std::move(selection));
  };
  moved.inputs.clear();
  for (auto &arm : *arms) moved.inputs.push_back(wrappedFilter(applySetWidenings(std::move(arm))));
  return append(std::move(moved));
}

std::optional<SetFilterArm> HepPlanner::setFilterArm(RelId input, compiler::QueryId owner,
                                             const RelNode &set) {
  using namespace compiler;
  const auto &query=modelQuery(plan,owner);
  const auto &root=plan.nodes.at(input);
  const auto width=set.outputs.size();
  if (root.query!=owner || root.outputs.size()!=width || query.projections.size()!=width ||
      !query.catalogChecked || query.tables.size()!=1 || query.limit || query.offset ||
      query.setOperation || query.distinct || query.selectInto || !query.ctes.empty() ||
      !query.modifiers.empty())
    return {};
  const auto &relation=query.tables.front();
  const auto &source=relation.definition;
  if (!source || source->kind!=ObjectKind::Table || !source->complete || !source->arityKnown ||
      !source->rowSecurityDisabledKnown || !source->noDescendantsKnown ||
      source->schema.empty() || source->name.empty() || relation.name.empty() ||
      relation.query || relation.pseudo || !relation.columnAliases.empty())
    return {};

  auto selection=input;
  if (root.kind==RelKind::Project && root.inputs.size()==1 && root.rexKeys.size()==width)
    selection=root.inputs.front();
  const auto &filter=plan.nodes.at(selection);
  if (filter.kind!=RelKind::Filter || filter.query!=owner || filter.inputs.size()!=1 ||
      filter.rexPredicates.empty() || filter.rexPredicates.size()>32)
    return {};
  auto scanId=filter.inputs.front();
  const auto *scan=&plan.nodes.at(scanId);
  if (scan->kind==RelKind::Project && scan->query==owner && scan->inputs.size()==1 &&
      scan->rexKeys.size()==scan->outputs.size()) {
    const auto child=scan->inputs.front();
    for (std::size_t i=0; i<scan->outputs.size(); ++i) {
      const auto field=boundScalarColumn(plan,scan->rexKeys[i]);
      if (!field || !same(*field,scan->outputs[i]) || !containsOutput(plan.nodes.at(child),*field))
        return {};
    }
    scanId=child;
    scan=&plan.nodes.at(scanId);
  }
  if (scan->kind!=RelKind::Scan || scan->query!=owner || scan->table!=0 ||
      !scan->inputs.empty() || !scan->rexPredicates.empty() || properties(scanId).mayHaveEffects)
    return {};

  SetFilterArm arm{scanId,{},filter.rexPredicates};
  c.charge((width+arm.predicates.size())*sizeof(RexId));
  for (std::size_t i=0; i<width; ++i) {
    c.stop();
    const RexId ref=rexForModelExpr(plan,owner,query.projections[i].expression);
    const auto field=boundScalarColumn(plan,ref);
    const auto bits=signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,ref)));
    if (!field || !bits || !containsOutput(filter,*field) ||
        (root.kind==RelKind::Project && !rexSameRef(plan,root.rexKeys[i],ref)) ||
        (root.kind!=RelKind::Project && !same(root.outputs[i],*field)))
      return {};
    arm.projection.push_back(ref);
  }
  for (const auto predicate:arm.predicates) {
    c.stop();
    if (!rexBelongsToQuery(plan,predicate,owner)) return {};
    const auto refs=totalPredicateColumns(plan,predicate);
    if (!refs || !std::all_of(refs->begin(),refs->end(),[&](const auto &field) {
          return containsOutput(*scan,field);
        })) return {};
  }
  return arm;
}

RelId HepPlanner::mergeSetFilters(RelId id,const RelNode &set) {
  using namespace compiler;
  if (!postgresSemantics || set.kind!=RelKind::SetOperation ||
      set.setAlgorithm!=SetAlgorithm::Native || set.inputs.size()!=2 || set.outputs.empty() ||
      set.outputs.size()>64 || (set.setKind==SetKind::Union && !set.distinct))
    return id;
  const auto &owner=modelQuery(plan,set.query);
  if (!owner.setOperation || owner.setOperation->recursive ||
      owner.projections.size()!=set.outputs.size())
    return id;
  const auto left=setFilterArm(set.inputs[0],owner.setOperation->left,set);
  const auto right=setFilterArm(set.inputs[1],owner.setOperation->right,set);
  if (!left || !right) return id;
  const auto scan=plan.nodes.at(left->scan);
  auto &outputQuery=plan.program.queries.at(scan.query-1);
  const auto &rightQuery=modelQuery(plan,plan.nodes.at(right->scan).query);
  const auto &lhs=outputQuery.tables.front();
  const auto &rhs=rightQuery.tables.front();
  const auto &a=*lhs.definition, &b=*rhs.definition;
  if (std::tie(a.database,a.schema,a.name)!=std::tie(b.database,b.schema,b.name) ||
      lhs.inheritance!=rhs.inheritance || a.columns.size()!=b.columns.size())
    return id;
  const auto sameSourceField=[&](std::size_t ordinal) {
    if (ordinal>=a.columns.size()) return false;
    const auto &l=a.columns[ordinal], &r=b.columns[ordinal];
    return l.name==r.name && l.sqlType && r.sqlType && *l.sqlType==*r.sqlType;
  };
  c.charge(set.outputs.size()*sizeof(ColumnRef));
  std::vector<ColumnRef> projected;
  for (std::size_t i=0; i<set.outputs.size(); ++i) {
    c.stop();
    const auto l=left->projection[i], r=right->projection[i];
    const auto lbi=rexBindingInfo(plan,l), rbi=rexBindingInfo(plan,r);
    if (!lbi || !rbi || lbi->column!=rbi->column || !sameSourceField(lbi->column) ||
        !rexSameIntegerType(plan,l,r) ||
        !sameIntegerType(plan,l,rexForModelExpr(plan,owner.id,owner.projections[i].expression)))
      return id;
    projected.push_back(*boundScalarColumn(plan,l));
  }
  // If multiple rows have equal projected values, AND / EXCEPT is valid
  // only when all of those rows agree on both branch predicates.
  const bool keysDetermineRow=set.setKind==SetKind::Union ||
      coversNonNullUniqueKey(properties(left->scan),projected);
  const auto canImport=[&](RexId ref,bool rightSide) {
    const auto [eq,ee]=rexProvenance(plan,ref);
    const auto &expr=modelQuery(plan,eq).expressions.at(ee);
    const auto &srcQuery=rexModelQuery(plan,ref);
    for (auto arg:expr.operands) {
      const auto &value=srcQuery.expressions.at(arg);
      if (value.kind!=ModelExprKind::Name) continue;
      const auto ordinal=value.binding->column;
      if (!sameSourceField(ordinal)) return false;
      const ColumnRef field{outputQuery.id,*scan.table,a.columns[ordinal].name};
      if ((rightSide && !containsOutput(scan,field)) ||
          (!keysDetermineRow && std::none_of(projected.begin(),projected.end(),
              [&](const auto &column){return same(column,field); })))
        return false;
    }
    return true;
  };
  for (const auto ref:left->predicates) if (!canImport(ref,false)) return id;
  for (const auto ref:right->predicates) if (!canImport(ref,true)) return id;
  if (outputQuery.expressions.size()+4*(left->predicates.size()+right->predicates.size())+2>
      c.options.maxNodes)
    return id;

  const auto add=[&](ModelExpression expr) {
    c.stop();
    c.charge(sizeof(expr)+expr.value.size()+expr.operands.size()*sizeof(ExprId));
    for (const auto &name:expr.name) c.charge(sizeof(name)+name.size()+sizeof(bool));
    const auto index=static_cast<ExprId>(outputQuery.expressions.size());
    outputQuery.expressions.push_back(std::move(expr));
    return index;
  };
  const auto import=[&](const auto &self,QueryId qid,ExprId eid)->ExprId {
    auto expr=modelQuery(plan,qid).expressions.at(eid);
    if (expr.binding) {
      expr.binding->scope=outputQuery.id;
      expr.binding->table=*scan.table;
    }
    for (auto &arg:expr.operands) arg=self(self,qid,arg);
    return add(std::move(expr));
  };
  const auto boolType=rexExprSqlType(plan,left->predicates.front());
  const auto boolean=[&](ModelExprKind kind,std::string operation,std::vector<ExprId> operands) {
    ModelExpression expr;
    expr.kind=kind;
    expr.origin=set.origin;
    expr.value=std::move(operation);
    expr.operands=std::move(operands);
    expr.type=ValueType::Boolean;
    expr.sqlType=boolType;
    return add(std::move(expr));
  };
  const auto conjunction=[&](const std::vector<RexId> &refs,bool rebind) {
    ExprId result=0;
    for (auto ref:refs) {
      const auto [rq,re]=rexProvenance(plan,ref);
      const auto expr=rebind?import(import,rq,re):re;
      result=result?boolean(ModelExprKind::Binary,"AND",{result,expr}):expr;
    }
    return result;
  };
  const auto leftCondition=conjunction(left->predicates,false);
  auto rightCondition=conjunction(right->predicates,true);
  if (set.setKind==SetKind::Except)
    rightCondition=boolean(ModelExprKind::TruthTest,"IS NOT TRUE",{rightCondition});
  const auto combined=boolean(ModelExprKind::Binary,set.setKind==SetKind::Union?"OR":"AND",
                              {leftCondition,rightCondition});
  RelNode filter;
  filter.kind=RelKind::Filter;
  filter.query=outputQuery.id;
  filter.origin=set.origin;
  filter.inputs={left->scan};
  filter.outputs=scan.outputs;
  filter.rexPredicates={rexForModelExpr(plan,outputQuery.id,combined)};
  RelNode project;
  project.kind=RelKind::Project;
  project.query=outputQuery.id;
  project.origin=set.origin;
  project.inputs={append(std::move(filter))};
  project.rexKeys=left->projection;
  project.outputs=plan.nodes.at(set.inputs.front()).outputs;
  const auto projectionOutputs=project.outputs;
  auto result=append(std::move(project));
  if (set.distinct) {
    RelNode unique;
    unique.kind=RelKind::Aggregate;
    unique.distinct=true;
    unique.query=outputQuery.id;
    unique.origin=set.origin;
    unique.inputs={result};
    unique.rexKeys=left->projection;
    unique.outputs=projectionOutputs;
    result=append(std::move(unique));
  }
  RelNode rename;
  rename.kind=RelKind::Rename;
  rename.query=set.query;
  rename.origin=set.origin;
  rename.inputs={result};
  rename.outputs=set.outputs;
  return append(std::move(rename));
}

std::optional<std::set<std::string>> HepPlanner::commonWindowPartitions(const RelNode &project,RelId scanId) {
  using namespace compiler;
  const auto &scan=plan.nodes.at(scanId);
  std::optional<std::set<std::string>> common;
  for (auto key:project.rexKeys) {
    c.stop();
    if (!rexExprFlags(plan,key).hasModel) return {};
    if (rexExprKind(plan,key)!=ModelExprKind::Window) continue;
    const auto [qid,eid]=rexProvenance(plan,key);
    const auto &srcQuery=modelQuery(plan,qid);
    const auto &value=srcQuery.expressions.at(eid);
    if (qid!=scan.query || !value.extraOrEmpty().window || !value.extraOrEmpty().window->partitions ||
        !value.extraOrEmpty().window->frameUnit.empty() ||
        value.operands.size()!=1+value.extraOrEmpty().window->partitions+value.extraOrEmpty().window->ordering.size() ||
        value.operands.size()>65)
      return {};
    const auto &call=srcQuery.expressions.at(value.operands.front());
    const auto op=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,call.operands.size());
    if (call.kind!=ModelExprKind::Call || !op || op->kind!=RoutineKind::Window ||
        (op->name!="RANK" && op->name!="DENSE_RANK" && op->name!="ROW_NUMBER") ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
                                  call.routineKind!=RoutineKind::Window)))
      return {};
    std::set<std::string> partitions;
    std::vector<ColumnRef> ordered;
    for (std::size_t i=1;i<value.operands.size();++i) {
      c.stop();
      const RexId ref=rexForModelExpr(plan,qid,value.operands[i]);
      const auto column=boundScalarColumn(plan,ref);
      if (!column || !containsOutput(scan,*column) ||
          !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,ref))))
        return {};
      c.charge(sizeof(ColumnRef)+column->name.size()+4*sizeof(void *));
      if (i<=value.extraOrEmpty().window->partitions) partitions.insert(column->name);
      ordered.push_back(*column);
    }
    if (op->name=="ROW_NUMBER" && !coversNonNullUniqueKey(properties(scanId),ordered))
      return {};
    if (!common) common=std::move(partitions);
    else {
      for (auto it=common->begin();it!=common->end();) {
        if (!partitions.count(*it)) it=common->erase(it);
        else ++it;
      }
    }
    if (common->empty()) return {};
  }
  return common;
}

RelId HepPlanner::markNonNullWindowSums(RelId id,RelNode window) {
  using namespace compiler;
  if (!postgresSemantics || window.kind!=RelKind::Window ||
      window.inputs.size()!=1 || !window.nonNullWindowSums.empty() || window.windowGroups.empty() ||
      !modelQuery(plan,window.query).catalogChecked)
    return id;
  const auto &input=properties(window.inputs.front());
  for (const auto &group:window.windowGroups)
    for (const auto ref:group.functions) {
      c.stop();
      const auto [rq,re]=rexProvenance(plan,ref);
      if (rq!=window.query) continue;
      const auto &srcQuery=modelQuery(plan,rq);
      const auto &value=srcQuery.expressions.at(re);
      if (value.kind!=ModelExprKind::Window || !value.extraOrEmpty().window || value.operands.empty())
        continue;
      const auto &spec=*value.extraOrEmpty().window;
      if (spec.exclusion!=WindowExclusion::None && spec.exclusion!=WindowExclusion::NoOthers)
        continue;
      if (!spec.frameUnit.empty() &&
          (spec.frameUnit!="ROWS" ||
           (spec.start!=WindowBound::UnboundedPreceding && spec.start!=WindowBound::Preceding &&
            spec.start!=WindowBound::CurrentRow) ||
           (spec.end!=WindowBound::CurrentRow && spec.end!=WindowBound::Following &&
            spec.end!=WindowBound::UnboundedFollowing)))
        continue;
      const auto &call=srcQuery.expressions.at(value.operands.front());
      const auto op=builtinOperator(plan.program.sourceDialect,call.name,call.nameQuoted,call.operands.size());
      if (call.kind!=ModelExprKind::Call || call.distinct || call.operands.size()!=1 ||
          !op || op->name!="SUM" || op->kind!=RoutineKind::Aggregate ||
          (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
           call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
        continue;
      const RexId arg=rexForChildExpr(plan,ref,call.operands.front());
      const auto field=boundScalarColumn(plan,arg);
      if (!field || !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg))))
        continue;
      if (std::any_of(input.nonNullColumns.begin(),input.nonNullColumns.end(),[&](const auto &entry){
            return same(entry,*field);
          }))
        window.nonNullWindowSums.push_back(ref);
    }
  return window.nonNullWindowSums.empty()?id:append(std::move(window));
}

RelId HepPlanner::pushProjectionFilter(RelId id, const RelNode &filter, RelNode wrapper,
                             ProjectionFilterPath path) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      filter.kind != RelKind::Filter || filter.rexPredicates.empty() ||
      wrapper.kind != RelKind::Subquery || wrapper.scalar || wrapper.correlated || wrapper.materialized ||
      wrapper.inputs.size() != 1 || wrapper.query != filter.query || !wrapper.table)
    return id;
  const auto &outer = modelQuery(plan, filter.query);
  if (*wrapper.table >= outer.tables.size()) return id;
  const auto &derived = outer.tables[*wrapper.table];
  if (!derived.query || !derived.name.empty() || !derived.definition ||
      !derived.definition->complete || !derived.definition->arityKnown)
    return id;

  auto projectId = wrapper.inputs.front();
  std::optional<RelNode> order;
  if (path==ProjectionFilterPath::Sort) {
    const auto &sort = plan.nodes.at(projectId);
    if (sort.kind != RelKind::Sort || sort.query != derived.query || sort.inputs.size() != 1 ||
        sort.rexKeys.empty() || sort.rexKeys.size() > 64 || !pureSortKeys(sort)) return id;
    order = sort;
    projectId = sort.inputs.front();
  }
  auto project = plan.nodes.at(projectId);
  if (project.kind != RelKind::Project || project.query != derived.query ||
      project.inputs.size() != 1 || project.outputs.empty() ||
      project.outputs.size() != wrapper.outputs.size() ||
      project.rexKeys.size() != project.outputs.size() ||
      (order && !columns(order->outputs, project.outputs)))
    return id;
  auto scanId = project.inputs.front();
  std::optional<RelNode> window;
  std::optional<RelNode> narrowWindowInput;
  std::optional<std::set<std::string>> partitions;
  if (path==ProjectionFilterPath::Window) {
    const auto &input=plan.nodes.at(scanId);
    if (input.kind!=RelKind::Window || input.query!=project.query || input.inputs.size()!=1)
      return id;
    window=input;
    scanId=input.inputs.front();
    const auto &narrow=plan.nodes.at(scanId);
    if (narrow.kind==RelKind::Project && narrow.query==project.query && narrow.inputs.size()==1 &&
        narrow.rexKeys.size()==narrow.outputs.size()) {
      const auto &source=plan.nodes.at(narrow.inputs.front());
      for (std::size_t i=0;i<narrow.rexKeys.size();++i) {
        const auto field=boundScalarColumn(plan,narrow.rexKeys[i]);
        if (!field || !same(*field,narrow.outputs[i]) || !containsOutput(source,*field))
          return id;
      }
      narrowWindowInput=narrow;
      scanId=narrow.inputs.front();
    }
    partitions=commonWindowPartitions(project,scanId);
    if (!partitions) return id;
  }
  const auto &scan = plan.nodes.at(scanId);
  if (scan.kind != RelKind::Scan || properties(window?scanId:projectId).mayHaveEffects)
    return id;

  std::map<std::string, ExprId> inputExpression;
  std::set<std::string> aliasNames;
  for (std::size_t i = 0; i < project.rexKeys.size(); ++i) {
    c.stop();
    const auto key = project.rexKeys[i];
    const auto &aliased = wrapper.outputs[i];
    if (aliased.query!=filter.query || aliased.table!=*wrapper.table) return id;
    if (window && !aliasNames.insert(aliased.name).second) return id;
    if (window) { if (rexExprFlags(plan,key).hasModel && rexExprKind(plan,key)==ModelExprKind::Window) continue; }
    const auto base = rexIsBoundScalarColumn(plan, key);
    if (!base || base->query != project.query || !containsOutput(scan, *base))
      return id;
    if ((!partitions || partitions->count(base->name)) &&
        !inputExpression.emplace(aliased.name,rexProvenance(plan,key).second).second)
      return id;
  }
  c.charge(2*filter.rexPredicates.size()*sizeof(RexId));
  std::vector<RexId> early,residual;
  for (const auto predicate : filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan, predicate, filter.query)) return id;
    const auto used = totalPredicateColumns(plan, predicate);
    if (!used) return id;
    const bool movable=!used->empty() &&
        std::all_of(used->begin(), used->end(), [&](const auto &column) {
          return column.query == filter.query && column.table == *wrapper.table &&
                 inputExpression.count(column.name);
        });
    if (!movable && !window) return id;
    (movable?early:residual).push_back(predicate);
  }
  if (early.empty()) return id;

  // The verified predicate consists only of direct names, constants and a
  // span-safe comparison or NULL test. Rebind into the input's owning query.
  auto &inner = plan.program.queries.at(project.query - 1);
  const auto import = [&](RexId ref) -> ExprId {
    c.stop();
    return rexCloneRebinding(plan, project.query, ref, [&](RexId leaf) -> std::optional<ExprId> {
      if (rexExprKind(plan, leaf) != ModelExprKind::Name) return std::nullopt;
      const auto column = boundScalarColumn(plan, leaf);
      if (!column) c.fail(rexExprOrigin(plan, leaf), "unbound transposed filter column");
      return inputExpression.at(column->name);
    });
  };
  auto moved = filter;
  moved.query = project.query;
  moved.inputs.front() = scanId;
  moved.outputs = scan.outputs;
  moved.rexPredicates=std::move(early);
  for (auto &predicate : moved.rexPredicates) {
    const auto before = inner.expressions.size();
    predicate = rexForModelExpr(plan, project.query, import(predicate));
    c.charge((inner.expressions.size() - before) * (sizeof(ModelExpression) + 16));
  }
  project.inputs.front() = append(std::move(moved));
  if (window) {
    if (narrowWindowInput) {
      narrowWindowInput->inputs.front()=project.inputs.front();
      project.inputs.front()=append(std::move(*narrowWindowInput));
    }
    window->inputs.front()=project.inputs.front();
    project.inputs.front()=append(std::move(*window));
  }
  const auto projection = append(std::move(project));
  if (order) {
    order->inputs.front() = projection;
    wrapper.inputs.front() = append(std::move(*order));
  } else {
    wrapper.inputs.front() = projection;
  }
  const auto replaced=append(std::move(wrapper));
  if (residual.empty()) return replaced;
  auto remaining=filter;
  remaining.inputs={replaced};
  remaining.rexPredicates=std::move(residual);
  return append(std::move(remaining));
}

RelId HepPlanner::pushUnionTopN(RelId id, const RelNode &limit, RelNode sort) {
  using namespace compiler;
  if (!postgresSemantics || limit.kind != RelKind::Limit ||
      !literalLimit(limit) || !limit.rowLimit || *limit.rowLimit <= 0 ||
      *limit.rowLimit > 9007199254740991. - *limit.rowOffset ||
      sort.kind != RelKind::Sort || sort.query != limit.query || sort.inputs.size() != 1 ||
      sort.rexKeys.empty() || sort.rexKeys.size() != sort.descending.size() ||
      sort.rexKeys.size() != sort.nullOrdering.size())
    return id;
  auto set = plan.nodes.at(sort.inputs.front());
  const auto &query = modelQuery(plan, sort.query);
  if (set.query != query.id || !query.setOperation || query.setOperation->recursive ||
      !columns(set.outputs, sort.outputs) || query.tables.size() != 1 || !query.tables[0].pseudo)
    return id;
  if (!isUnionAll(set)) return id;
  auto arms = verifySetArms(set, query, SetColumnTypes::SignedIntegers);
  if (!arms) return id;
  // Two rows that tie on every output position are interchangeable even
  // around OFFSET. An ORDER BY prefix can select different visible rows.
  c.charge(set.outputs.size() * sizeof(char));
  std::vector<char> compared(set.outputs.size());
  for (auto ref : sort.rexKeys) {
    c.stop();
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq != query.id) return id;
    const auto outCol = rexOutputColumnOrdinal(plan, ref);
    if (!outCol || *outCol >= compared.size())
      return id;
    compared[*outCol] = true;
  }
  if (std::find(compared.begin(), compared.end(), false) != compared.end()) return id;
  set.inputs.clear();
  for (auto &arm : *arms) {
    RelNode alias;
    alias.kind = RelKind::Rename;
    alias.query = query.id;
    alias.origin = set.origin;
    alias.inputs = {applySetWidenings(std::move(arm))};
    alias.outputs = set.outputs;
    auto localSort = sort;
    localSort.inputs = {append(std::move(alias))};
    auto localLimit = limit;
    localLimit.inputs = {append(std::move(localSort))};
    localLimit.rowLimit = *limit.rowLimit + *limit.rowOffset;
    localLimit.rowOffset = 0;
    localLimit.rexKeys.clear();
    set.inputs.push_back(append(std::move(localLimit)));
  }
  sort.inputs = {append(std::move(set))};
  auto result = limit;
  result.inputs = {append(std::move(sort))};
  return append(std::move(result));
}

RelId HepPlanner::pushOuterJoinTopN(RelId id, const RelNode &limit, RelNode sort) {
  using namespace compiler;
  if (!postgresSemantics || limit.kind != RelKind::Limit ||
      !literalLimit(limit) || !limit.rowLimit || *limit.rowLimit <= 0 ||
      *limit.rowLimit > 9007199254740991. - *limit.rowOffset ||
      sort.kind != RelKind::Sort || sort.query != limit.query || sort.inputs.size() != 1 ||
      sort.rexKeys.empty() || sort.rexKeys.size() > 64 || sort.rexKeys.size() != sort.descending.size() ||
      sort.rexKeys.size() != sort.nullOrdering.size())
    return id;
  const auto &query = modelQuery(plan, limit.query);
  if (!query.catalogChecked || query.tables.size() != 2) return id;
  auto project = plan.nodes.at(sort.inputs.front());
  if (project.kind != RelKind::Project || project.query != query.id || project.inputs.size() != 1 ||
      project.rexKeys.size() != project.outputs.size() || project.rexKeys.size() > 256 ||
      !columns(project.outputs, sort.outputs))
    return id;
  auto join = plan.nodes.at(project.inputs.front());
  if (join.kind != RelKind::Join || join.query != query.id || join.inputs.size() != 2 ||
      join.fixedOrder || join.distinct || join.correlated ||
      (join.join != JoinKind::Left && join.join != JoinKind::Right) ||
      join.rexPredicates.empty() || join.rexPredicates.size() > 64)
    return id;
  const std::size_t preserved = join.join == JoinKind::Left ? 0 : 1;
  const auto keepId = join.inputs[preserved], matchId = join.inputs[1-preserved];
  const auto &keep = plan.nodes.at(keepId);
  const auto &matched = plan.nodes.at(matchId);
  const auto &matchScan = matched.kind == RelKind::Filter && matched.inputs.size() == 1
      ? plan.nodes.at(matched.inputs.front()) : matched;
  if (keep.kind != RelKind::Scan || matchScan.kind != RelKind::Scan ||
      keep.query != query.id || matchScan.query != query.id ||
      !keep.table || !matchScan.table || keep.table == matchScan.table ||
      properties(keepId).mayHaveEffects || properties(matchId).mayHaveEffects)
    return id;

  for (auto ref : project.rexKeys) {
    c.stop();
    const auto base = rexIsBoundScalarColumn(plan, ref);
    if (!base || base->query != query.id) return id;
  }
  c.charge((join.rexPredicates.size() + sort.rexKeys.size()) * (sizeof(ColumnRef) + sizeof(RexId)));
  std::vector<ColumnRef> matchedKeys;
  matchedKeys.reserve(join.rexPredicates.size());
  for (auto ref : join.rexPredicates) {
    c.stop();
    const auto equality = integerEqualityColumns(plan, ref);
    if (!rexBelongsToQuery(plan, ref, query.id) || !equality) return id;
    const auto &[first, second] = *equality;
    if (first.table == matchScan.table && second.table == keep.table)
      matchedKeys.push_back(first);
    else if (second.table == matchScan.table && first.table == keep.table)
      matchedKeys.push_back(second);
    else
      return id;
  }
  if (!coversNonNullUniqueKey(properties(matchId), matchedKeys)) return id;

  auto localSort = sort;
  std::vector<ColumnRef> orderColumns;
  orderColumns.reserve(sort.rexKeys.size());
  for (auto &ref : localSort.rexKeys) {
    c.stop();
    if (const auto outCol = rexOutputColumnOrdinal(plan, ref)) {
      if (*outCol >= project.rexKeys.size()) return id;
      ref = project.rexKeys[*outCol];
    }
    const auto column = rexIsBoundScalarColumn(plan, ref);
    if (!column || column->query != query.id || column->table != keep.table || !rexSignedIntBits(plan, ref))
      return id;
    orderColumns.push_back(*column);
  }
  // Each retained row produces exactly one joined row, and the preserved
  // non-null key makes the ordering total. Thus the prefix contains the
  // same rows even with OFFSET and NULLs in earlier ordering columns.
  if (!coversNonNullUniqueKey(properties(keepId), orderColumns)) return id;
  localSort.inputs = {keepId};
  localSort.outputs = keep.outputs;
  auto localLimit = limit;
  localLimit.outputs = keep.outputs;
  localLimit.rowLimit = *limit.rowLimit + *limit.rowOffset;
  localLimit.rowOffset = 0;
  localLimit.rexKeys.clear();
  localLimit.inputs = {append(std::move(localSort))};
  join.inputs[preserved] = append(std::move(localLimit));
  project.inputs = {append(std::move(join))};
  sort.inputs = {append(std::move(project))};
  auto result = limit;
  result.inputs = {append(std::move(sort))};
  return append(std::move(result));
}

bool HepPlanner::containsOutput(const RelNode &node, const ColumnRef &column) {
  return std::any_of(node.outputs.begin(), node.outputs.end(),
                     [&](const auto &slot) { return same(slot, column); });
}

RelId HepPlanner::pruneSetInput(RelId id, const RelNode &set) {
  using compiler::SetKind;
  if (!postgresSemantics ||
      set.kind != RelKind::SetOperation || set.setAlgorithm!=SetAlgorithm::Native ||
      set.inputs.size()!=2 ||
      set.setKind == SetKind::Intersect || set.outputs.empty())
    return id;
  const auto &left = properties(set.inputs[0]);
  const auto &right = properties(set.inputs[1]);
  if (left.mayHaveEffects || right.mayHaveEffects) return id;
  const bool leftEmpty = left.rows.maximum == 0;
  const bool rightEmpty = right.rows.maximum == 0;
  if (leftEmpty == rightEmpty || (set.setKind == SetKind::Except && !rightEmpty)) return id;
  const auto &output = modelQuery(plan, set.query);
  if (!output.setOperation || output.projections.size() != set.outputs.size()) return id;
  const auto &lhs = modelQuery(plan, output.setOperation->left);
  const auto &rhs = modelQuery(plan, output.setOperation->right);
  if (lhs.projections.size() != set.outputs.size() || rhs.projections.size() != set.outputs.size() ||
      plan.nodes.at(set.inputs[0]).outputs.size() != set.outputs.size() ||
      plan.nodes.at(set.inputs[1]).outputs.size() != set.outputs.size()) return id;
  for (std::size_t i = 0; i < set.outputs.size(); ++i) {
    c.stop();
    const RexId result = rexForModelExpr(plan, output.id, output.projections[i].expression);
    const RexId a = rexForModelExpr(plan, lhs.id, lhs.projections[i].expression);
    const RexId b = rexForModelExpr(plan, rhs.id, rhs.projections[i].expression);
    const auto scalarInteger = [&](RexId ref) {
      const auto &type = plan.program.types.get(rexExprSqlType(plan, ref));
      return !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty();
    };
    if (set.outputs[i].name == "*" || !scalarInteger(result) || !scalarInteger(a) || !scalarInteger(b) ||
        !sameIntegerType(plan, result, a) || !sameIntegerType(plan, result, b)) return id;
  }
  RelNode rename;
  rename.kind = RelKind::Rename;
  rename.query = set.query;
  rename.origin = set.origin;
  rename.outputs = set.outputs;
  rename.inputs = {set.inputs[leftEmpty ? 1 : 0]};
  const auto surviving=append(std::move(rename));
  if (!set.distinct) return surviving;
  RelNode distinct;
  distinct.kind=RelKind::Aggregate;
  distinct.distinct=true;
  distinct.query=set.query;
  distinct.origin=set.origin;
  distinct.inputs={surviving};
  distinct.outputs=set.outputs;
  for (const auto &field:output.projections)
    distinct.rexKeys.push_back(rexForModelExpr(plan, output.id, field.expression));
  return append(std::move(distinct));
}

} // namespace quesail::sql::optimizer::detail
