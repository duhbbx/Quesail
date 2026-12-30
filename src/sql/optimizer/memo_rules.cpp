#include "memo_internal.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

RexId Memo::booleanExpression(QueryId queryId,SourceRange origin,TypeId type,
                              ModelExprKind kind,std::string operation,std::vector<ExprId> operands) {
  c.stop();
  auto &query=logical.program.queries.at(queryId-1);
  if (query.expressions.size()>=c.options.maxNodes) throw MemoLimit{};
  ModelExpression expression;
  expression.origin=origin;
  expression.kind=kind;
  expression.type=ValueType::Boolean;
  expression.sqlType=type;
  expression.value=std::move(operation);
  expression.operands=std::move(operands);
  c.charge(sizeof(expression)+expression.value.size()+expression.operands.size()*sizeof(ExprId));
  const auto id=static_cast<ExprId>(query.expressions.size());
  query.expressions.push_back(std::move(expression));
  return rexForModelExpr(logical,queryId,id);
}

bool Memo::wideningKey(RexId ref,const RelNode &source) {
  if (!rexExprFlags(logical,ref).hasModel) return false;
  const auto [cq,ce]=rexProvenance(logical,ref); const auto &cast=exprAt(logical,cq,ce);
  if (cast.kind!=ModelExprKind::Cast || !cast.castType || cast.operands.size()!=1 ||
      signedIntegerBits(logical.program.types.get(cast.sqlType))!=64)
    return false;
  const RexId inner=rexForChildExpr(logical,ref,cast.operands.front());
  const auto sourceType=rexSignedIntBits(logical,inner);
  const auto field=rexIsBoundScalarColumn(logical,inner);
  return sourceType && *sourceType<64 && field &&
      std::any_of(source.outputs.begin(),source.outputs.end(),[&](const auto &col) {
        return sameColumn(col,*field);
      });
}

std::optional<ColumnRef> Memo::appendPrivateField(QueryId queryId,RexId value,std::string_view prefix) {
  c.stop();
  auto &owner=logical.program.queries.at(queryId-1);
  if (owner.tables.size()>=256 || owner.expressions.size()>=c.options.maxNodes)
    return {};
  const auto [vq,ve]=rexProvenance(logical,value); const auto &original=exprAt(logical,vq,ve);
  const auto ordinal=owner.tables.size();
  const auto name=std::string(prefix)+std::to_string(ordinal);
  auto definition=std::make_shared<TableDefinition>();
  definition->name=name;
  definition->columns={{name,original.type,
      std::make_shared<const SqlType>(logical.program.types.get(original.sqlType))}};
  ModelTable binding;
  binding.pseudo=true;
  binding.definition=std::move(definition);
  ModelExpression key;
  key.kind=ModelExprKind::Name;
  key.origin=original.origin;
  key.name={name};
  key.nameQuoted={true};
  key.type=original.type;
  key.sqlType=original.sqlType;
  key.binding=ColumnBinding{ordinal,0,owner.id};
  c.charge(sizeof(ModelTable)+sizeof(TableDefinition)+sizeof(ColumnDefinition)+sizeof(SqlType)+
           sizeof(ModelExpression)+6*name.size()+128);
  owner.tables.push_back(std::move(binding));
  owner.expressions.push_back(std::move(key));
  return ColumnRef{queryId,ordinal,name};
}

void Memo::pushComputedEquality(GroupId group,RelId id,const RelNode &operation) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || operation.rexPredicates.size()!=1 ||
      operation.outputs.empty() || operation.outputs.size()>64)
    return;
  const bool filter=operation.kind==RelKind::Filter && operation.inputs.size()==1;
  const auto &scope=query(operation.query);
  if (!scope.catalogChecked || (filter ? !scope.scope.parent :
      !inner(operation) || operation.join!=JoinKind::Inner || !orderedJoinOutputs(operation)))
    return;
  const auto predicate=operation.rexPredicates.front();
  const auto [pq,pe]=rexProvenance(logical,predicate);
  if (!rexExprFlags(logical,predicate).hasModel || pq!=scope.id) return;
  const auto &expression=exprAt(logical,pq,pe);
  if (expression.kind!=ModelExprKind::Binary || expression.value!="=" || expression.operands.size()!=2 ||
      !rexSameIntegerType(logical,rexForOperand(logical,predicate,0),rexForOperand(logical,predicate,1)))
    return;
  for (std::size_t side=0;side<operation.inputs.size();++side) {
    c.stop();
    const auto inputId=operation.inputs[side];
    const auto &input=node(inputId);
    if (input.kind!=RelKind::Scan || input.query!=scope.id || !input.table) continue;
    std::optional<std::size_t> position;
    for (std::size_t i=0;i<2;++i)
      if (wideningKey(rexForChildExpr(logical,predicate,expression.operands[i]),input)) position=i;
    if (!position) continue;
    const auto computed=expression.operands[*position];
    const RexId computedRex=rexForChildExpr(logical,predicate,computed);
    const RexId other=rexForChildExpr(logical,predicate,expression.operands[1-*position]);
    const auto opposite=scopedScalarColumn(logical,other,filter?*scope.scope.parent:scope.id);
    if (!opposite || (!filter &&
        std::none_of(node(operation.inputs[1-side]).outputs.begin(),node(operation.inputs[1-side]).outputs.end(),
                     [&](const auto &field){return sameColumn(field,*opposite); })))
      continue;
    auto lower=RelNode{};
    lower.kind=RelKind::Project;
    lower.query=scope.id;
    lower.origin=operation.origin;
    lower.inputs={inputId};
    lower.outputs=input.outputs;
    auto rewritten=expression;
    auto restore=outputBindings(operation);
    lower.rexKeys=outputBindings(lower);
    if (restore.empty() || lower.rexKeys.size()!=lower.outputs.size()) return;
    auto &owner=logical.program.queries.at(scope.id-1);
    if (owner.expressions.size()+2>c.options.maxNodes) return;
    rewritten.operands[*position]=static_cast<ExprId>(owner.expressions.size());
    const auto field=appendPrivateField(scope.id,computedRex,"quesail_key_");
    if (!field) return;
    const auto condExprId=static_cast<ExprId>(owner.expressions.size());
    c.charge(sizeof(rewritten)+rewritten.operands.size()*sizeof(ExprId)+rewritten.value.size());
    owner.expressions.push_back(std::move(rewritten));
    const RexId condition=rexForModelExpr(logical,owner.id,condExprId);
    lower.rexKeys.push_back(computedRex);
    lower.outputs.push_back(*field);
    auto planned=operation;
    planned.inputs[side]=make(std::move(lower));
    planned.rexPredicates={condition};
    planned.outputs.clear();
    for (const auto child:planned.inputs) {
      const auto &fields=node(child).outputs;
      planned.outputs.insert(planned.outputs.end(),fields.begin(),fields.end());
    }
    RelNode output;
    output.kind=RelKind::Project;
    output.query=owner.id;
    output.origin=operation.origin;
    output.inputs={make(std::move(planned))};
    output.outputs=operation.outputs;
    output.rexKeys=std::move(restore);
    equivalent(group,std::move(output),filter?"FilterFlattenCorrelatedCondition":"JoinPushExpressions",id,
               "在输入上先计算可证明无溢出的整数加宽键，比较绑定列后去掉临时字段");
    return;
  }
}

void Memo::groupConstantWithDummyRow(GroupId group,RelId id,const RelNode &project) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
      project.kind!=RelKind::Project || project.inputs.size()!=1 ||
      project.rexKeys.size()!=project.outputs.size())
    return;
  auto aggregate=node(project.inputs.front());
  if (aggregate.kind!=RelKind::Aggregate || aggregate.query!=project.query ||
      aggregate.distinct || aggregate.inputs.size()!=1 || aggregate.rexKeys.empty() ||
      aggregate.rexKeys.size()>16 || !aggregate.rexGroupingSets.empty())
    return;
  const auto &owner=query(project.query);
  if (!owner.catalogChecked || owner.having ||
      std::any_of(owner.orderBy.begin(),owner.orderBy.end(),[&](const auto &item) {
        return !exprAt(logical,owner.id,item.expression).outputColumn;
      }))
    return;
  const auto inputId=aggregate.inputs.front();
  const auto &input=node(inputId);
  if (input.kind!=RelKind::Scan && input.kind!=RelKind::Filter) return;
  std::vector<std::pair<std::size_t,RexId>> constants;
  for (std::size_t i=0;i<aggregate.rexKeys.size();++i) {
    const auto key=aggregate.rexKeys[i];
    if (!rexBelongsToQuery(logical,key,owner.id)) return;
    auto expr=key;
    if (const auto outCol=rexOutputColumnOrdinal(logical,key)) {
      if (*outCol>=project.rexKeys.size()) return;
      expr=project.rexKeys[*outCol];
    }
    const auto [eq,ee]=rexProvenance(logical,expr); const auto &resolved=exprAt(logical,eq,ee);
    if (!rexSignedIntBits(logical,expr)) return;
    if (resolved.kind==ModelExprKind::Number && !resolved.outputColumn &&
        !resolved.value.empty() && resolved.value.find_first_not_of("0123456789")==std::string::npos)
      constants.emplace_back(i,expr);
    else if (!rexIsBoundScalarColumn(logical,expr))
      return;
  }
  if (constants.empty() || owner.tables.size()+constants.size()>256 ||
      owner.expressions.size()+constants.size()>c.options.maxNodes)
    return;
  RelNode dummy;
  dummy.kind=RelKind::Values;
  dummy.query=owner.id;
  dummy.origin=aggregate.origin;
  for (const auto &[position,ref]:constants) {
    const auto field=appendPrivateField(owner.id,ref,"quesail_group_");
    if (!field) return;
    dummy.rexKeys.push_back(ref);
    dummy.outputs.push_back(*field);
    dummy.valueTypes.push_back(rexExprSqlType(logical,ref));
    aggregate.rexKeys[position]=rexForModelExpr(logical,owner.id,static_cast<ExprId>(owner.expressions.size()-1));
  }
  RelNode join;
  join.kind=RelKind::Join;
  join.join=JoinKind::Cross;
  join.query=owner.id;
  join.origin=aggregate.origin;
  join.outputs=input.outputs;
  join.outputs.insert(join.outputs.end(),dummy.outputs.begin(),dummy.outputs.end());
  join.inputs={inputId,make(std::move(dummy))};
  aggregate.outputs=join.outputs;
  aggregate.inputs={make(std::move(join))};
  auto result=project;
  result.inputs={make(std::move(aggregate))};
  equivalent(group,std::move(result),"AggregateProjectConstantToDummyJoin",id,
             "用只含一行类型化常量的 VALUES 保存分组键，空输入仍产生零个分组");
}

void Memo::expandNullSafeConditions(GroupId group,RelId id,const RelNode &relation) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || relation.rexPredicates.empty() ||
      relation.rexPredicates.size()>32 ||
      (relation.kind!=RelKind::Filter && relation.kind!=RelKind::Join) ||
      (relation.kind==RelKind::Join && (relation.join==JoinKind::Full || relation.fixedOrder)) ||
      !query(relation.query).catalogChecked)
    return;
  auto expanded=relation; bool changed=false;
  for (auto &ref:expanded.rexPredicates) {
    const auto [bq,be]=rexProvenance(logical,ref);
    if (!rexExprFlags(logical,ref).hasModel || bq!=relation.query) continue;
    const auto &before=exprAt(logical,bq,be);
    if (before.kind!=ModelExprKind::Binary || before.value!="IS NOT DISTINCT FROM" || before.operands.size()!=2) continue;
    const auto a=before.operands[0], b=before.operands[1], type=before.sqlType;
    const RexId left=rexForChildExpr(logical,ref,a), right=rexForChildExpr(logical,ref,b);
    if (!rexIsBoundScalarColumn(logical,left) || !rexIsBoundScalarColumn(logical,right) || !rexSameIntegerType(logical,left,right) || !rexSignedIntBits(logical,left)) continue;
    const auto mk=[&](ModelExprKind kind,std::string operation,std::vector<ExprId> operands) {
      return rexProvenance(logical,booleanExpression(relation.query,relation.origin,type,kind,std::move(operation),std::move(operands))).second;
    };
    const auto nonNullEqual=mk(ModelExprKind::TruthTest,"IS TRUE",{mk(ModelExprKind::Binary,"=",{a,b})});
    const auto bothNull=mk(ModelExprKind::Binary,"AND",{mk(ModelExprKind::IsNull,"IS NULL",{a}),mk(ModelExprKind::IsNull,"IS NULL",{b})});
    ref=booleanExpression(relation.query,relation.origin,type,ModelExprKind::Binary,"OR",{nonNullEqual,bothNull}); changed=true;
  }
  if (changed)
    equivalent(group,std::move(expanded),relation.kind==RelKind::Filter?"FilterRemoveIsNotDistinctFrom":
               "JoinConditionExpandIsNotDistinctFrom",id,
               "以相等为 TRUE 或两列均为 NULL 展开同类型整数的 NULL 安全相等，保持布尔结果");
}

void Memo::splitDisjunctiveJoin(GroupId group,RelId id,const RelNode &join) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || !inner(join) ||
      join.join!=JoinKind::Inner || join.rexPredicates.empty() || join.rexPredicates.size()>16 ||
      !query(join.query).catalogChecked || !query(join.query).groupingSets.empty() ||
      !orderedJoinOutputs(join))
    return;
  JoinGraph graph;
  if (!collectJoinTree(id,join.query,graph) || graph.scans.size()!=2) return;
  for (auto source:graph.scans) {
    const auto &definition=query(join.query).tables.at(*node(source).table).definition;
    if (!std::all_of(definition->columns.begin(),definition->columns.end(),[](const auto &column) {
          return column.sqlType && signedIntegerBits(*column.sqlType).has_value();
        }))
      return;
  }
  std::size_t position=join.rexPredicates.size();
  ExprId first=0,second=0;
  TypeId type=0;
  for (std::size_t i=0;i<join.rexPredicates.size();++i) {
    const auto predicate=join.rexPredicates[i];
    const auto [pq,pe]=rexProvenance(logical,predicate); if (pq!=join.query) return;
    const auto &expr=exprAt(logical,pq,pe);
    if (expr.kind!=ModelExprKind::Binary || expr.value!="OR" || expr.operands.size()!=2) {
      if (!totalPredicateColumns(logical,predicate)) return;
      continue;
    }
    if (first) return; // A single OR keeps the number of full scans bounded.
    first=expr.operands[0];
    second=expr.operands[1];
    type=expr.sqlType;
    position=i;
  }
  if (!first) return;
  for (auto term:{first,second}) {
    std::size_t visits=0;
    const RexId ref=rexForModelExpr(logical,join.query,term);
    if (!integerEqualityColumns(logical,ref) || joinConditionInputs(ref,graph,visits)!=JoinMask{3})
      return;
  }
  auto left=join;
  auto right=join;
  left.rexPredicates[position]=rexForModelExpr(logical,join.query,first);
  right.rexPredicates[position]=rexForModelExpr(logical,join.query,second);
  const auto exclusion=booleanExpression(join.query,join.origin,type,ModelExprKind::TruthTest,"IS NOT TRUE",{first});
  const auto leftRows=make(std::move(left));
  const auto rightRows=filterInput(join,make(std::move(right)),{exclusion});
  RelNode appendRows;
  appendRows.kind=RelKind::SetOperation;
  appendRows.query=join.query;
  appendRows.origin=join.origin;
  appendRows.outputs=join.outputs;
  appendRows.inputs={leftRows,rightRows};
  equivalent(group,std::move(appendRows),"JoinExpandOrToUnion",id,
             "两个等值分支可独立优化。第二支排除第一条件为 TRUE 的匹配，保留原行重数和未知条件");
}

std::vector<RexId> Memo::conjuncts(RexId ref) {
  const QueryId qid=rexProvenance(logical,ref).first;
  std::vector<RexId> result,work{ref};
  while (!work.empty() && work.size()+result.size()<=16) {
    c.stop();
    const auto current=work.back();
    work.pop_back();
    if (const auto [cq,ce]=rexProvenance(logical,current); rexExprFlags(logical,current).hasModel)
      if (const auto &expr=exprAt(logical,cq,ce); expr.kind==ModelExprKind::Binary && expr.value=="AND" && expr.operands.size()==2) {
        work.push_back(rexForModelExpr(logical,qid,expr.operands[1]));
        work.push_back(rexForModelExpr(logical,qid,expr.operands[0]));
        continue;
      }
    result.push_back(current);
  }
  return work.empty()?result:std::vector<RexId>{};
}

void Memo::inferDisjunctFilters(GroupId group,RelId id,const RelNode &owner) {
  if (!c.options.filterPushdown || !dialectPolicy.usesStrictPostgresCatalogSemantics ||
      owner.rexPredicates.empty() || owner.rexPredicates.size()>16 || !query(owner.query).catalogChecked)
    return;
  const bool external=owner.kind==RelKind::Filter && owner.inputs.size()==1;
  const auto joinId=external?owner.inputs.front():id;
  auto join=node(joinId);
  if (!inner(join) || join.query!=owner.query) return;
  JoinGraph graph;
  const auto all=collectJoinTree(joinId,owner.query,graph);
  if (!all) return;
  const std::array<JoinMask,2> sides{graph.originalLeft[all],JoinMask(all^graph.originalLeft[all])};
  for (const auto ref:graph.conditions) {
    std::size_t visits=0;
    if (!rexBelongsToQuery(logical,ref,owner.query) || !joinConditionInputs(ref,graph,visits)) return;
  }
  for (const auto ref:owner.rexPredicates) {
    std::size_t visits=0;
    if (!rexBelongsToQuery(logical,ref,owner.query) || !joinConditionInputs(ref,graph,visits)) return;
  }
  for (const auto ref:owner.rexPredicates) {
    const auto condProv = rexProvenance(logical, ref); const auto qid = condProv.first, ceid = condProv.second; const auto &condition = exprAt(logical, qid, ceid);
    if (condition.kind!=ModelExprKind::Binary || condition.value!="OR" || condition.operands.size()!=2)
      continue;
    const auto type=condition.sqlType;
    const auto begin=conjuncts(rexForChildExpr(logical,ref,condition.operands[0]));
    const auto end=conjuncts(rexForChildExpr(logical,ref,condition.operands[1]));
    if (begin.empty() || end.empty()) continue;
    bool changed=false, multipleTables=false;
    for (std::size_t side=0;side<sides.size();++side) {
      const auto candidates=[&](const std::vector<RexId> &terms) {
        std::vector<ExprId> result;
        for (const auto term:terms) {
          std::size_t visits=0;
          const auto mask=joinConditionInputs(term,graph,visits);
          if (mask && *mask && (*mask&sides[side])==*mask) result.push_back(rexProvenance(logical,term).second);
        }
        return result;
      };
      const auto a=candidates(begin),b=candidates(end);
      if (a.empty() || b.empty()) continue;
      const auto combine=[&](const std::vector<ExprId> &terms) {
        auto result=terms.front();
        for (std::size_t i=1;i<terms.size();++i)
          result=rexProvenance(logical,booleanExpression(qid,owner.origin,type,ModelExprKind::Binary,"AND",{result,terms[i]})).second;
        return result;
      };
      const auto left=combine(a),right=combine(b);
      const auto inferred=booleanExpression(qid,owner.origin,type,ModelExprKind::Binary,"OR",{left,right});
      join.inputs[side]=filterInput(owner,join.inputs[side],{inferred});
      changed=true;
      multipleTables|=(sides[side]&(sides[side]-1))!=0;
    }
    if (!changed) continue;
    auto answer=join;
    if (external) {
      const auto filtered=make(std::move(answer));
      answer=owner;
      answer.inputs={filtered};
    }
    equivalent(group,std::move(answer),multipleTables?"ExpandDisjunctionForJoinInputs":"ExpandDisjunctionForTable",id,
               "每个 OR 分支都必须满足相应输入的部分条件，因此可先过滤该输入，同时保留原 OR 的完整判定");
    return;
  }
}

void Memo::splitFullJoin(GroupId group,RelId id,const RelNode &join) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || join.kind!=RelKind::Join ||
      join.join!=JoinKind::Full || join.inputs.size()!=2 || join.distinct || join.fixedOrder ||
      join.correlated || join.rexPredicates.empty() || join.rexPredicates.size()>32 ||
      join.outputs.empty() || join.outputs.size()>64 || !orderedJoinOutputs(join))
    return;
  auto &owner=logical.program.queries.at(join.query-1);
  if (!owner.catalogChecked || owner.kind!=StatementKind::Select || !owner.groupingSets.empty() ||
      owner.expressions.size()>=c.options.maxNodes)
    return;
  for (const auto id:join.inputs) {
    c.stop();
    const auto &scan=node(id);
    if (scan.kind!=RelKind::Scan || scan.query!=join.query || !scan.table ||
        *scan.table>=owner.tables.size())
      return;
    const auto &table=owner.tables[*scan.table].definition;
    if (!table || table->kind!=ObjectKind::Table || !table->complete || !table->arityKnown ||
        !table->noDescendantsKnown || !table->rowSecurityDisabledKnown ||
        table->columns.size()!=scan.outputs.size() ||
        !std::all_of(table->columns.begin(),table->columns.end(),[](const auto &field) {
          return field.sqlType && signedIntegerBits(*field.sqlType).has_value();
        }))
      return;
  }
  const auto &left=node(join.inputs.front()), &right=node(join.inputs.back());
  std::optional<ExprId> matchColumn;
  for (const auto ref:join.rexPredicates) {
    c.stop();
    const auto [rq,re]=rexProvenance(logical,ref); if (rq!=join.query || !totalPredicateColumns(logical,ref)) return;
    if (matchColumn || !integerEqualityColumns(logical,ref)) continue;
    const auto &equal=exprAt(logical,rq,re);
    const auto &first=owner.expressions.at(equal.operands.front());
    const auto &second=owner.expressions.at(equal.operands.back());
    if (first.binding && second.binding) {
      if (first.binding->table==left.table && second.binding->table==right.table)
        matchColumn=equal.operands.front();
      else if (second.binding->table==left.table && first.binding->table==right.table)
        matchColumn=equal.operands.back();
    }
  }
  if (!matchColumn) return;

  // Matched rows necessarily have a non-NULL left equality key. The
  // right-join's padded NULL is therefore an unambiguous unmatched marker.
  ModelExpression unmatched;
  unmatched.kind=ModelExprKind::IsNull;
  unmatched.origin=join.origin;
  unmatched.type=ValueType::Boolean;
  unmatched.sqlType=rexExprSqlType(logical,join.rexPredicates.front());
  unmatched.value="IS NULL";
  unmatched.operands={*matchColumn};
  const auto predExprId=static_cast<ExprId>(owner.expressions.size());
  c.charge(sizeof(unmatched)+sizeof(ExprId)+unmatched.value.size());
  owner.expressions.push_back(std::move(unmatched));
  const RexId predicate=rexForModelExpr(logical,join.query,predExprId);
  auto keepLeft=join;
  keepLeft.join=JoinKind::Left;
  auto probeRight=join;
  probeRight.join=JoinKind::Right;
  auto leftRows=make(std::move(keepLeft));
  auto rightOnly=filterInput(join,make(std::move(probeRight)),{predicate});
  RelNode combined;
  combined.kind=RelKind::SetOperation;
  combined.query=join.query;
  combined.origin=join.origin;
  combined.setKind=SetKind::Union;
  combined.inputs={leftRows,rightOnly};
  combined.outputs=join.outputs;
  equivalent(group,std::move(combined),"FullToLeftAndRightJoin",id,
             "左连接保留全部匹配和左侧未匹配的行，再合并右连接中左键补 NULL 的行，保留重复和列顺序");
}

std::optional<TypeId> Memo::outputType(const RelNode &relation, std::size_t ordinal) const {
  const auto &source = query(relation.query);
  if (source.kind != StatementKind::Select || relation.outputs.size() != source.projections.size() ||
      ordinal >= relation.outputs.size() || relation.outputs[ordinal].name == "*")
    return {};
  const auto &value = exprAt(logical, source.id, source.projections[ordinal].expression);
  if (value.kind == ModelExprKind::Star) return {};
  auto typeId = value.sqlType;
  if (relation.kind == RelKind::Coerce) {
    const auto found = std::lower_bound(relation.integerWidenings.begin(), relation.integerWidenings.end(), ordinal,
          [](const auto &conversion, auto column) { return conversion.ordinal < column; });
    if (found != relation.integerWidenings.end() && found->ordinal == ordinal)
      typeId = found->target;
  }
  if (!typeId) return {};
  return typeId;
}

std::optional<TypeId> Memo::integerOutputType(const RelNode &relation, std::size_t ordinal) const {
  const auto type = outputType(relation, ordinal);
  return type && signedIntegerBits(logical.program.types.get(*type)) ? type : std::nullopt;
}

bool Memo::sameIntegerOutputs(const RelNode &left, const RelNode &right) {
  const auto width = left.outputs.size();
  if (!width || width != right.outputs.size()) return false;
  for (std::size_t i = 0; i < width; ++i) {
    c.stop();
    const auto a = integerOutputType(left, i), b = integerOutputType(right, i);
    if (!a || !b || logical.program.types.get(*a).bits != logical.program.types.get(*b).bits)
      return false;
  }
  return true;
}

void Memo::coerceSetInputs(GroupId group, RelId id, const RelNode &set) {
  if (!nativePostgres(logical.program.sourceProfile()) || set.kind != RelKind::SetOperation ||
      set.setAlgorithm != SetAlgorithm::Native || set.inputs.size() != 2 ||
      set.outputs.empty() || set.outputs.size() > 64)
    return;
  const auto &source = query(set.query);
  if (!source.setOperation || source.setOperation->recursive ||
      node(set.inputs[0]).query != source.setOperation->left ||
      node(set.inputs[1]).query != source.setOperation->right)
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects) return;
  std::vector<RelNode> casts;
  std::vector<bool> exactInput(set.outputs.size());
  for (const auto arm : set.inputs) {
    const auto &branch = node(arm);
    if (branch.outputs.size() != set.outputs.size()) return;
    RelNode coerce;
    coerce.kind = RelKind::Coerce;
    coerce.query = branch.query;
    coerce.origin = branch.origin;
    coerce.inputs = {arm};
    coerce.outputs = branch.outputs;
    for (std::size_t i = 0; i < set.outputs.size(); ++i) {
      c.stop();
      const auto input = outputType(branch, i), output = outputType(set, i);
      if (!input || !output) return;
      const auto &actual = logical.program.types.get(*input);
      const auto &expected = logical.program.types.get(*output);
      if (identicalPostgresUnionTypes(expected, actual)) {
        exactInput[i] = true;
        continue;
      }
      const auto from = signedIntegerBits(actual);
      const auto to = signedIntegerBits(expected);
      if (!from || !to || *from >= *to) return;
      coerce.integerWidenings.push_back({i, *input, *output});
    }
    casts.push_back(std::move(coerce));
  }
  if (std::find(exactInput.begin(), exactInput.end(), false) != exactInput.end()) return;
  auto replacement = set;
  bool changed = false;
  for (std::size_t i = 0; i < casts.size(); ++i) {
    if (casts[i].integerWidenings.empty()) continue;
    replacement.inputs[i] = make(std::move(casts[i]));
    changed = true;
  }
  if (changed)
    equivalent(group, std::move(replacement), "CoerceInputs", id,
               "按集合公共类型显式扩宽有符号整数列，保留列位置、NULL 和顺序");
}

bool Memo::directSetProjection(const RelNode &project, const RelNode &set) {
  if (project.kind != RelKind::Project || project.query != set.query ||
      project.inputs.size() != 1 || project.rexKeys.size() != set.outputs.size() ||
      project.outputs.size() != set.outputs.size())
    return false;
  const auto &owner = query(set.query);
  if (!owner.setOperation || owner.projections.size() != project.rexKeys.size())
    return false;
  for (std::size_t i = 0; i < project.rexKeys.size(); ++i) {
    if (!sameColumn(project.outputs[i], set.outputs[i]) ||
        rexProvenance(logical, project.rexKeys[i]) != std::pair<QueryId, ExprId>{set.query, owner.projections[i].expression})
      return false;
  }
  return true;
}

void Memo::mergeSets(GroupId group, RelId id, const RelNode &set) {
  constexpr std::size_t maxArms = 64;
  if (!c.options.unionMerge || !dialectPolicy.usesStrictPostgresCatalogSemantics ||
      set.kind != RelKind::SetOperation || set.setAlgorithm!=SetAlgorithm::Native ||
      set.inputs.size() < 2 || set.inputs.size() >= maxArms)
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects ||
      !std::all_of(set.inputs.begin(),set.inputs.end(),[&](RelId arm) {
        return sameIntegerOutputs(set,node(arm));
      }))
    return;
  const auto matching = [&](const RelNode &child) {
    return child.kind == RelKind::SetOperation && child.setKind == set.setKind &&
           child.distinct == set.distinct && child.setAlgorithm==SetAlgorithm::Native;
  };
  auto merged = set;
  merged.inputs.clear();
  auto remaining = maxArms - set.inputs.size();
  for (std::size_t i=0; i<set.inputs.size(); ++i) {
    c.stop();
    const auto arm = set.inputs[i];
    // Difference associates only on the left. Keep the evaluation order
    // and reject mixed ALL / DISTINCT boundaries for every operator.
    if (set.setKind == SetKind::Except && i) {
      merged.inputs.push_back(arm);
      continue;
    }
    auto child = node(arm);
    if (child.kind == RelKind::Project && child.inputs.size() == 1) {
      const auto &inside = node(child.inputs.front());
      if (matching(inside) && directSetProjection(child, inside))
        child = inside;
    }
    if (matching(child) && sameIntegerOutputs(set, child) &&
        child.inputs.size() >= 2 && child.inputs.size() - 1 <= remaining &&
        std::all_of(child.inputs.begin(), child.inputs.end(), [&](auto branch) {
          return sameIntegerOutputs(child, node(branch));
        })) {
      merged.inputs.insert(merged.inputs.end(), child.inputs.begin(), child.inputs.end());
      remaining -= child.inputs.size() - 1;
    } else {
      merged.inputs.push_back(arm);
    }
  }
  if (merged.inputs.size() <= set.inputs.size()) return;
  const char *name=set.setKind==SetKind::Union ? "UnionMerge" :
                   set.setKind==SetKind::Intersect ? "IntersectMerge" : "ExceptMerge";
  equivalent(group, std::move(merged), name, id,
      "合并同类型、同重复语义的嵌套集合，保留分支顺序、行重数与输出位置");
}

void Memo::reorderIntersect(GroupId group, RelId id, const RelNode &set) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
      set.kind != RelKind::SetOperation || set.setKind != SetKind::Intersect ||
      set.setAlgorithm!=SetAlgorithm::Native || set.inputs.size() != 2)
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects ||
      !sameIntegerOutputs(set, node(set.inputs[0])) || !sameIntegerOutputs(set, node(set.inputs[1])))
    return;
  const auto left = groups.at(intern(set.inputs[0])).estimate;
  const auto right = groups.at(intern(set.inputs[1])).estimate;
  if (right.rows >= left.rows) return;
  auto reordered = set;
  std::swap(reordered.inputs[0], reordered.inputs[1]);
  equivalent(group, std::move(reordered), "IntersectReorder", id,
             "将已验证的 INTERSECT 小输入放在哈希构建侧，保留原输出列名和重复语义");
}

void Memo::alternateDistinctSets(GroupId group,RelId id,const RelNode &set) {
  if (!c.options.alternateSetAlgorithms || !dialectPolicy.usesStrictPostgresCatalogSemantics ||
      set.kind!=RelKind::SetOperation || set.setKind==SetKind::Union || !set.distinct ||
      set.setAlgorithm!=SetAlgorithm::Native || set.inputs.size()<2 || set.inputs.size()>64 ||
      set.outputs.empty() || set.outputs.size()>64)
    return;
  const auto *facts=properties(id);
  if (!facts || facts->mayHaveEffects ||
      !std::all_of(set.inputs.begin(),set.inputs.end(),[&](auto arm) {
        return sameIntegerOutputs(set,node(arm));
      }))
    return;
  const bool intersect=set.setKind==SetKind::Intersect;
  auto membership=set;
  membership.setAlgorithm=SetAlgorithm::NullSafeMembership;
  equivalent(group,std::move(membership),intersect?"IntersectToSemiJoin":"MinusToAntiJoin",id,
             "用 NULL 安全的逐列匹配检查各分支，再按完整输出行去重");
  if (intersect) {
    auto exists=set;
    exists.setAlgorithm=SetAlgorithm::CorrelatedExists;
    equivalent(group,std::move(exists),"IntersectToExists",id,
               "对首分支的候选行执行可提前结束的相关 EXISTS，保留整行 NULL 匹配及最终去重");
  }
  auto aggregate=set;
  aggregate.setAlgorithm=SetAlgorithm::BranchAggregate;
  equivalent(group,std::move(aggregate),intersect?"IntersectToDistinct":"MinusToDistinct",id,
             "记录每行来自的分支，按完整结果行分组并检查各分支是否包含该行");
}

void Memo::transposeSemiJoinFilter(GroupId group,RelId id,const RelNode &semi) {
  if (!c.options.filterPushdown || !dialectPolicy.usesStrictPostgresCatalogSemantics ||
      semi.kind!=RelKind::SemiJoin || semi.inputs.size()!=2 || !membershipColumns(logical,semi))
    return;
  auto filter=node(semi.inputs.front());
  if (filter.kind!=RelKind::Filter || filter.inputs.size()!=1 || filter.rexPredicates.empty() ||
      filter.rexPredicates.size()>64 || filter.query!=semi.query)
    return;
  const auto *left=properties(filter.inputs.front()), *right=properties(semi.inputs[1]);
  if (!left || !right || left->mayHaveEffects || right->mayHaveEffects ||
      !std::all_of(filter.rexPredicates.begin(),filter.rexPredicates.end(),[&](auto predicate) {
        return rexBelongsToQuery(logical,predicate,semi.query) && totalPredicateColumns(logical,predicate).has_value();
      }))
    return;
  auto earlier=semi;
  earlier.inputs.front()=filter.inputs.front();
  filter.inputs={make(std::move(earlier))};
  equivalent(group,std::move(filter),"SemiJoinFilterTranspose",id,
             "同一左行独立检查条件和半连接匹配，比较两种执行顺序的成本");
}

std::optional<RelNode> Memo::membershipForJoin(const RelNode &join) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || !inner(join) || join.correlated ||
      join.join!=JoinKind::Inner || join.rexPredicates.size()!=1 ||
      !query(join.query).catalogChecked || !rexBelongsToQuery(logical,join.rexPredicates.front(),join.query) ||
      !integerEqualityColumns(logical,join.rexPredicates.front()))
    return {};
  const RexId pred=join.rexPredicates.front();
  const auto [pq,pe]=rexProvenance(logical,pred); const auto &expression=exprAt(logical,pq,pe);
  RelNode semi;
  semi.kind=RelKind::SemiJoin;
  semi.query=join.query;
  semi.origin=join.origin;
  semi.inputs=join.inputs;
  semi.outputs=node(join.inputs.front()).outputs;
  semi.rexPredicates=join.rexPredicates;
  semi.membershipKeys=JoinKeyPair{rexForChildExpr(logical,pred,expression.operands.front()),
                                  rexForChildExpr(logical,pred,expression.operands.back())};
  if (!membershipColumns(logical,semi))
    std::swap(semi.membershipKeys->left,semi.membershipKeys->right);
  return membershipColumns(logical,semi)?std::optional<RelNode>{std::move(semi)}:std::nullopt;
}

void Memo::correlateEquijoin(GroupId group,RelId id,const RelNode &join) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || join.kind!=RelKind::Join ||
      join.inputs.size()!=2 || (join.join!=JoinKind::Inner && join.join!=JoinKind::Left) ||
      join.fixedOrder || join.distinct || join.correlated || !orderedJoinOutputs(join))
    return;
  const auto &left=node(join.inputs.front()), &right=node(join.inputs.back());
  if (left.kind!=RelKind::Scan || right.kind!=RelKind::Scan || !right.table ||
      left.query!=join.query || right.query!=join.query)
    return;
  const auto &definition=query(join.query).tables.at(*right.table).definition;
  if (!definition || definition->kind!=ObjectKind::Table || !definition->noDescendantsKnown ||
      !definition->rowSecurityDisabledKnown)
    return;
  auto innerJoin=join;
  innerJoin.join=JoinKind::Inner;
  const auto keys=membershipForJoin(innerJoin);
  if (!keys) return;
  auto correlate=join;
  correlate.kind=RelKind::Correlate;
  correlate.correlated=true;
  correlate.correlationKeys=keys->membershipKeys;
  equivalent(group,std::move(correlate),"JoinToCorrelate",id,
             "以左键为参数探测右侧，在同一 Memo 中比较普通连接和依赖查找，保留左连接补 NULL");
}

void Memo::convertUniqueJoinToSemi(GroupId group,RelId id,const RelNode &project) {
  if (project.kind!=RelKind::Project || project.inputs.size()!=1 || project.rexKeys.empty() ||
      project.rexKeys.size()>64 || project.rexKeys.size()!=project.outputs.size())
    return;
  const auto &join=node(project.inputs.front());
  auto semi=membershipForJoin(join);
  if (!semi || join.query!=project.query) return;
  const auto &owner=query(project.query);
  if (std::any_of(owner.orderBy.begin(),owner.orderBy.end(),[&](const auto &item){
        return !exprAt(logical,owner.id,item.expression).outputColumn;
      }))
    return;
  const auto keys=membershipColumns(logical,*semi);
  const auto *right=properties(semi->inputs.back());
  if (!keys || !right || right->mayHaveEffects || !coversNonNullUniqueKey(*right,{keys->second}))
    return;
  const auto &rightTable=owner.tables.at(keys->second.table).definition;
  if (keys->second.query!=owner.id || !rightTable || !rightTable->rowSecurityDisabledKnown)
    return;
  const auto &left=node(semi->inputs.front());
  for (auto ref:project.rexKeys) {
    c.stop();
    const auto field=rexIsBoundScalarColumn(logical,ref);
    if (!field || field->query!=owner.id ||
        std::none_of(left.outputs.begin(),left.outputs.end(),[&](const auto &out){return sameColumn(out,*field);}))
      return;
  }
  auto reduced=project;
  reduced.inputs={make(std::move(*semi))};
  equivalent(group,std::move(reduced),"SemiJoin",id,
             "右侧连接键唯一且投影只使用左侧字段。将每行至多一次的内连接改为存在性检查");
}

void Memo::redundantSemiJoin(GroupId group,RelId id,const RelNode &join) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || !inner(join) ||
      join.join!=JoinKind::Inner || join.rexPredicates.size()!=1)
    return;
  const auto &left=node(join.inputs.front()), &right=node(join.inputs.back());
  if (left.kind==RelKind::SemiJoin && left.inputs.size()==2 && left.inputs.back()==join.inputs.back() &&
      left.rexPredicates.size()==1 && rexSameRef(logical,left.rexPredicates.front(),join.rexPredicates.front()) &&
      membershipColumns(logical,left)) {
    auto restored=join;
    restored.inputs.front()=left.inputs.front();
    equivalent(group,std::move(restored),"SemiJoinRemove",id,
               "后续内连接已经检查同一输入与同一等值条件，移除重复的存在性检查");
    return;
  }
  if (!c.options.filterPushdown || left.kind!=RelKind::Scan || right.kind!=RelKind::Scan)
    return;
  JoinGraph graph;
  if (!collectJoinTree(id,join.query,graph) || graph.scans.size()!=2) return;
  auto semi=membershipForJoin(join);
  if (!semi) return;
  auto filtered=join;
  filtered.inputs.front()=make(std::move(*semi));
  equivalent(group,std::move(filtered),"JoinAddRedundantSemiJoin",id,
             "加入可提前筛掉无匹配左行的半连接，原内连接仍保留右侧输出和匹配重数");
}

void Memo::transposeSemiInput(GroupId group,RelId id,const RelNode &semi) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || semi.kind!=RelKind::SemiJoin)
    return;
  const auto keys=membershipColumns(logical,semi);
  const auto *right=semi.inputs.size()==2?properties(semi.inputs.back()):nullptr;
  if (!keys || !right || right->mayHaveEffects) return;
  auto outer=node(semi.inputs.front());
  if (outer.query!=semi.query) return;
  if (outer.kind==RelKind::Project && outer.inputs.size()==1 &&
      outer.rexKeys.size()==outer.outputs.size()) {
    const auto calc=asScalarCalc(c,outer);
    if (!calc) return;
    auto moved=semi;
    moved.inputs.front()=outer.inputs.front();
    moved.outputs=node(moved.inputs.front()).outputs;
    const auto projected=std::find_if(outer.outputs.begin(),outer.outputs.end(),[&](const auto &field) {
      return sameColumn(field,keys->first);
    });
    if (projected==outer.outputs.end()) return;
    moved.membershipKeys->left=outer.rexKeys[std::size_t(projected-outer.outputs.begin())];
    if (!membershipColumns(logical,moved)) return;
    outer.inputs={make(std::move(moved))};
    equivalent(group,std::move(outer),"SemiJoinProjectTranspose",id,
               "按输出位置将半连接键绑定到直接投影前，在投影前执行存在性检查");
  } else if (inner(outer) && !outer.correlated && orderedJoinOutputs(outer)) {
    for (auto ref:outer.rexPredicates)
      if (!totalPredicateColumns(logical,ref)) return;
    for (std::size_t side=0;side<2;++side) {
      auto moved=semi;
      moved.inputs.front()=outer.inputs[side];
      moved.outputs=node(moved.inputs.front()).outputs;
      if (!membershipColumns(logical,moved)) continue;
      outer.inputs[side]=make(std::move(moved));
      equivalent(group,std::move(outer),"SemiJoinJoinTranspose",id,
                 "半连接键只来自内连接的一侧，在这一侧先检查存在性并保持原列顺序");
      return;
    }
  }
}

void Memo::distributeJoinOverUnion(GroupId group,RelId id,const RelNode &join) {
  if (!c.options.joinUnionTranspose || !dialectPolicy.usesStrictPostgresCatalogSemantics ||
      join.kind!=RelKind::Join || join.distinct || join.correlated || join.fixedOrder ||
      join.inputs.size()!=2 || join.outputs.empty() || join.outputs.size()>64 ||
      join.rexPredicates.empty() || join.rexPredicates.size()>16)
    return;
  const auto &ownerQuery=query(join.query);
  if (!ownerQuery.catalogChecked || !ownerQuery.groupingSets.empty()) return;
  const auto &left=node(join.inputs[0]), &right=node(join.inputs[1]);
  if (left.outputs.size()+right.outputs.size()!=join.outputs.size() ||
      !std::equal(left.outputs.begin(),left.outputs.end(),join.outputs.begin(),sameColumn) ||
      !std::equal(right.outputs.begin(),right.outputs.end(),join.outputs.begin()+left.outputs.size(),sameColumn))
    return;
  for (std::size_t side=0;side<2;++side) {
    if (join.join!=JoinKind::Inner && !(side==0 && join.join==JoinKind::Left) &&
        !(side==1 && join.join==JoinKind::Right)) continue;
    const auto unionId=join.inputs[side], otherId=join.inputs[1-side];
    auto derived=node(unionId);
    const auto &other=node(otherId);
    if (derived.kind!=RelKind::Subquery || derived.query!=join.query || !derived.table ||
        derived.inputs.size()!=1 || derived.scalar || derived.correlated || derived.materialized ||
        other.kind!=RelKind::Scan || other.query!=join.query || !other.table ||
        derived.table==other.table)
      continue;
    const auto &binding=ownerQuery.tables.at(*derived.table);
    if (!binding.query || !binding.name.empty() || !binding.definition ||
        binding.definition->columns.size()!=derived.outputs.size()) continue;
    auto root=node(derived.inputs.front());
    if (root.kind==RelKind::Project && root.inputs.size()==1) {
      const auto &inside=node(root.inputs.front());
      if (isUnionAll(inside) && directSetProjection(root,inside)) root=inside;
    }
    const auto *unionFacts=properties(unionId), *otherFacts=properties(otherId);
    if (!isUnionAll(root) || root.query!=binding.query || root.inputs.size()<2 ||
        root.inputs.size()>8 || root.outputs.size()!=derived.outputs.size() ||
        !unionFacts || !otherFacts || unionFacts->mayHaveEffects || otherFacts->mayHaveEffects ||
        !std::all_of(root.inputs.begin(),root.inputs.end(),[&](auto arm) {
          return sameIntegerOutputs(root,node(arm));
        }))
      continue;
    if (!std::all_of(join.outputs.begin(),join.outputs.end(),[&](const auto &field) {
          if (field.query!=join.query || field.table>=ownerQuery.tables.size()) return false;
          const auto &definition=ownerQuery.tables[field.table].definition;
          if (!definition) return false;
          const auto column=std::find_if(definition->columns.begin(),definition->columns.end(),
              [&](const auto &item){return item.name==field.name;});
          if (column==definition->columns.end()) return false;
          // The derived output's type comes from the resolved set, whose
          // arms were checked above. Its catalog descriptor only has names.
          return field.table==derived.table ||
                 (column->sqlType && signedIntegerBits(*column->sqlType).has_value());
        }))
      continue;
    if (!std::all_of(join.rexPredicates.begin(),join.rexPredicates.end(),[&](auto ref) {
          if (!rexBelongsToQuery(logical,ref,join.query)) return false;
          const auto equality=integerEqualityColumns(logical,ref,IntegerEquality::ExactSigned);
          return equality &&
              ((equality->first.table==derived.table && equality->second.table==other.table) ||
               (equality->first.table==other.table && equality->second.table==derived.table));
        }))
      continue;
    RelNode result;
    result.kind=RelKind::SetOperation;
    result.query=join.query;
    result.origin=join.origin;
    result.outputs=join.outputs;
    for (auto arm:root.inputs) {
      c.stop();
      auto branch=join;
      derived.inputs={arm};
      branch.inputs[side]=make(derived);
      result.inputs.push_back(make(std::move(branch)));
    }
    equivalent(group,std::move(result),"JoinUnionTranspose",id,
               "将已验证的内连接或外连接保留侧分配到 UNION ALL 各分支，保持重数和补 NULL");
  }
}

void Memo::unionToDistinct(GroupId group, RelId id, const RelNode &set) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
      set.kind != RelKind::SetOperation || set.setKind != SetKind::Union ||
      !set.distinct || set.inputs.size() != 2)
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects ||
      !std::all_of(set.inputs.begin(), set.inputs.end(), [&](RelId arm) {
        return sameIntegerOutputs(set, node(arm));
      }))
    return;
  auto all = set;
  all.distinct = false;
  RelNode aggregate;
  aggregate.kind = RelKind::Aggregate;
  aggregate.query = set.query;
  aggregate.origin = set.origin;
  aggregate.outputs = set.outputs;
  aggregate.distinct = true;
  std::set<std::string> names;
  const auto &source = query(set.query);
  for (std::size_t i = 0; i < set.outputs.size(); ++i) {
    const RexId ref = rexForModelExpr(logical, source.id, source.projections[i].expression);
    const auto col = rexIsBoundScalarColumn(logical, ref);
    if (!col || !sameColumn(*col, set.outputs[i]) || !names.insert(col->name).second)
      return;
    aggregate.rexKeys.push_back(ref);
  }
  aggregate.inputs = {make(std::move(all))};
  equivalent(group, std::move(aggregate), "UnionToDistinct", id,
             "以定宽整数 UNION ALL 读取原分支，再按完整结果行去重");
}

void Memo::pullUpUnionDistinct(GroupId group, RelId id, const RelNode &set) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
      set.kind != RelKind::SetOperation || set.setKind != SetKind::Union ||
      !set.distinct || set.inputs.size() != 2 || set.outputs.empty() ||
      set.outputs.size() > 64)
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects)
    return;
  for (auto input : set.inputs)
    if (!sameIntegerOutputs(set,node(input))) return;
  auto unified=set;
  for (auto &arm : unified.inputs) {
    c.stop();
    const auto &distinct=node(arm);
    if (distinct.kind!=RelKind::Aggregate || !distinct.distinct ||
        distinct.inputs.size()!=1 || !distinct.rexGroupingSets.empty() ||
        distinct.rexKeys.size()!=set.outputs.size())
      continue;
    const auto &projection=node(distinct.inputs.front());
    if(projection.kind!=RelKind::Project || projection.inputs.size()!=1 ||
       projection.query!=distinct.query || projection.rexKeys.size()!=distinct.rexKeys.size() ||
       projection.outputs.size()!=distinct.outputs.size() ||
       !sameIntegerOutputs(set,projection))
      continue;
    bool sameRows=true;
    for(std::size_t i=0;i<projection.rexKeys.size();++i) {
      if (!rexSameRef(logical,projection.rexKeys[i],distinct.rexKeys[i]) ||
          !sameColumn(projection.outputs[i],distinct.outputs[i])) {
        sameRows=false;
        break;
      }
    }
    if(sameRows)arm=distinct.inputs.front();
  }
  if(unified.inputs!=set.inputs)
    equivalent(group,std::move(unified),"AggregateUnionAggregate",id,
               "外层 UNION 已按完整定宽整数行去重，移除分支的重复去重并保留 NULL 和列顺序");
}

void Memo::transposeSortProject(GroupId group, RelId id, const RelNode &sort) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
      sort.kind != RelKind::Sort || sort.inputs.size() != 1 ||
      sort.rexKeys.empty())
    return;
  const auto &project = node(sort.inputs.front());
  if (project.kind != RelKind::Project || project.query != sort.query ||
      project.inputs.size() != 1 || project.rexKeys.empty() ||
      project.rexKeys.size() != project.outputs.size())
    return;
  const auto *proof = properties(id);
  if (!proof || proof->mayHaveEffects)
    return;

  const auto &input = node(project.inputs.front());
  using ColumnKey = std::tuple<QueryId, std::size_t, std::string>;
  std::map<ColumnKey, std::size_t> inputCounts;
  for (const auto &col : input.outputs)
    ++inputCounts[{col.query, col.table, col.name}];
  const auto available = [&](RexId ref) {
    const auto column = rexIsBoundScalarColumn(logical, ref);
    if (!column)
      return false;
    const auto found = inputCounts.find({column->query, column->table, column->name});
    return found != inputCounts.end() && found->second == 1;
  };
  std::set<ColumnKey> names;
  for (std::size_t i = 0; i < project.rexKeys.size(); ++i) {
    c.stop();
    const auto &out = project.outputs[i];
    if (!available(project.rexKeys[i]) || !names.emplace(out.query, out.table, out.name).second)
      return;
  }

  auto inside = sort;
  inside.inputs = project.inputs;
  inside.outputs = input.outputs;
  for (auto &key : inside.rexKeys) {
    if (const auto outCol = rexOutputColumnOrdinal(logical, key)) {
      if (*outCol >= project.rexKeys.size())
        return;
      key = project.rexKeys[*outCol];
    }
    if (!available(key))
      return;
  }
  auto outside = project;
  outside.inputs = {make(std::move(inside))};
  equivalent(group, std::move(outside), "SortProjectTranspose", id,
             "在直接列投影之前排序，按输出位置还原排序列，保留方向和 NULL 顺序");
}

void Memo::copyJoinSort(GroupId group,RelId id,const RelNode &sort) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || sort.kind!=RelKind::Sort ||
      sort.inputs.size()!=1 || sort.rexKeys.empty() || sort.rexKeys.size()>32 ||
      sort.descending.size()!=sort.rexKeys.size() || sort.nullOrdering.size()!=sort.rexKeys.size())
    return;
  auto sourceId=sort.inputs.front();
  std::optional<RelNode> projection;
  const auto &sourceNode=node(sourceId);
  if (sourceNode.kind==RelKind::Project) {
    if (sourceNode.query!=sort.query || sourceNode.inputs.size()!=1 ||
        sourceNode.rexKeys.size()!=sourceNode.outputs.size() ||
        !std::all_of(sourceNode.rexKeys.begin(),sourceNode.rexKeys.end(),[&](const auto ref) {
          return rexIsBoundScalarColumn(logical,ref).has_value();
        }))
      return;
    projection=sourceNode;
    sourceId=sourceNode.inputs.front();
  }
  auto join=node(sourceId);
  if (join.kind!=RelKind::Join || join.query!=sort.query || join.inputs.size()!=2 ||
      join.distinct || join.correlated || join.fixedOrder || !orderedJoinOutputs(join))
    return;
  const auto &left=node(join.inputs[0]), &right=node(join.inputs[1]);
  if (left.kind!=RelKind::Scan || right.kind!=RelKind::Scan ||
      !query(join.query).catalogChecked || !left.table || !right.table)
    return;
  std::array<RelNode,2> copies;
  for (std::size_t i=0; i<sort.rexKeys.size(); ++i) {
    c.stop();
    auto ref=sort.rexKeys[i];
    const auto &scope=query(sort.query);
    if (!rexBelongsToQuery(logical,ref,scope.id)) return;
    if (const auto outCol=rexOutputColumnOrdinal(logical,ref)) {
      if (*outCol>=scope.projections.size()) return;
      ref=rexForModelExpr(logical,scope.id,scope.projections[*outCol].expression);
    }
    const auto field=rexIsBoundScalarColumn(logical,ref);
    if (!field || !rexSignedIntBits(logical,ref))
      return;
    const auto side=field->table==left.table?0u:1u;
    const auto &source=side?right:left;
    if (std::none_of(source.outputs.begin(),source.outputs.end(),[&](const auto &column) {
          return sameColumn(column,*field);
        }))
      return;
    auto &copy=copies[side];
    copy.rexKeys.push_back(ref);
    copy.descending.push_back(sort.descending[i]);
    copy.nullOrdering.push_back(sort.nullOrdering[i]);
  }
  for (std::size_t side=0; side<copies.size(); ++side) {
    auto &copy=copies[side];
    if (copy.rexKeys.empty()) continue;
    copy.kind=RelKind::Sort;
    copy.query=sort.query;
    copy.origin=sort.origin;
    copy.inputs={join.inputs[side]};
    copy.outputs=node(join.inputs[side]).outputs;
    join.inputs[side]=make(std::move(copy));
  }
  auto input=make(std::move(join));
  if (projection) {
    projection->inputs={input};
    input=make(std::move(*projection));
  }
  auto retained=sort;
  retained.inputs={input};
  equivalent(group,std::move(retained),"SortJoinCopy",id,
             "将可分别求值的整型排序键复制到连接输入，保留全局排序与所有分页语义");
}

void Memo::scalarCalcAlternatives(GroupId group,RelId id,const RelNode &relation) {
  const auto upper=asScalarCalc(c,relation);
  if (!upper) return;
  const auto &input=node(upper->inputs.front());
  if (relation.kind!=RelKind::Calc) {
    equivalent(group,*upper,relation.kind==RelKind::Project?"ProjectToCalc":"FilterToCalc",id,
               "用 Calc 表示同一作用域的标量过滤或直接列投影");
    // Adding an alternative may grow the owning node arena.
  } else if (isIdentityCalc(logical,relation)) {
    equivalent(group,input,"CalcRemove",id,"完全相同的无条件 Calc 可直接使用输入");
    return;
  }
  const auto lower=asScalarCalc(c,node(upper->inputs.front()));
  if (!lower) return;
  if (auto fused=mergeScalarCalcs(c,*upper,*lower)) {
    const auto rule=relation.kind==RelKind::Project?"ProjectCalcMerge":
        relation.kind==RelKind::Filter?"FilterCalcMerge":"CalcMerge";
    equivalent(group,std::move(*fused),rule,id,
               "合并相邻的标量过滤及列投影，在同一行上先检查条件再计算输出");
  }
}

void Memo::transposeAggregateFilter(GroupId group,RelId id,const RelNode &aggregate) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || aggregate.kind!=RelKind::Aggregate ||
      aggregate.distinct || aggregate.inputs.size()!=1 || aggregate.rexKeys.empty() ||
      aggregate.rexKeys.size()>64 || !aggregate.rexGroupingSets.empty())
    return;
  const auto &owner=query(aggregate.query);
  if (!owner.catalogChecked || owner.having || !owner.namedWindows.empty() ||
      owner.projections.empty() || owner.projections.size()>64)
    return;
  auto filter=node(aggregate.inputs.front());
  if (filter.kind!=RelKind::Filter || filter.query!=aggregate.query || filter.inputs.size()!=1 ||
      filter.rexPredicates.empty() || filter.rexPredicates.size()>32)
    return;
  const auto &source=node(filter.inputs.front());
  if (source.kind!=RelKind::Scan || source.query!=aggregate.query ||
      !properties(filter.inputs.front()) || properties(filter.inputs.front())->mayHaveEffects)
    return;
  std::vector<ColumnRef> keys;
  for (auto key:aggregate.rexKeys) {
    c.stop();
    if (!rexBelongsToQuery(logical,key,owner.id)) return;
    if (const auto outCol=rexOutputColumnOrdinal(logical,key)) {
      if (*outCol>=owner.projections.size()) return;
      key=rexForModelExpr(logical,owner.id,owner.projections[*outCol].expression);
    }
    const auto field=rexIsBoundScalarColumn(logical,key);
    if (!field || !rexSignedIntBits(logical,key))
      return;
    keys.push_back(*field);
  }
  const auto grouped=[&](const ColumnRef &field) {
    return std::any_of(keys.begin(),keys.end(),[&](const auto &key){return sameColumn(key,field);});
  };
  for (auto predicate:filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(logical,predicate,owner.id)) return;
    const auto fields=totalPredicateColumns(logical,predicate);
    if (!fields || !std::all_of(fields->begin(),fields->end(),grouped)) return;
  }
  // Extra groups will be computed and then discarded. Limit the rule to
  // group references and native extrema with no evaluation errors.
  for (const auto &output:owner.projections) {
    c.stop();
    const RexId ref=rexForModelExpr(logical,owner.id,output.expression);
    if (const auto field=boundScalarColumn(logical,ref); field && grouped(*field)) continue;
    const auto [rq,re]=rexProvenance(logical,ref); const auto &call=exprAt(logical,rq,re);
    const auto op=builtinOperator(logical.program.sourceDialect,call.name,call.nameQuoted,call.operands.size());
    if (call.kind!=ModelExprKind::Call || call.distinct || call.extraOrEmpty().window || call.operands.size()!=1 ||
        !op || op->kind!=RoutineKind::Aggregate || (op->name!="MIN" && op->name!="MAX") ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
        call.routineKind!=RoutineKind::Aggregate || call.routineVolatility!=FunctionVolatility::Immutable)))
      return;
    const RexId arg=rexForChildExpr(logical,ref,call.operands.front());
    if (!rexIsBoundScalarColumn(logical,arg) || !rexSameIntegerType(logical,ref,arg) || !rexSignedIntBits(logical,arg))
      return;
  }
  auto input=aggregate;
  input.inputs=filter.inputs;
  filter.inputs={make(std::move(input))};
  equivalent(group,std::move(filter),"AggregateFilterTranspose",id,
             "先按已验证的整数键分组，再以相同键条件过滤。为聚合物化表匹配保留额外候选");
}

std::optional<LiteralTuple> Memo::literalTuple(const RelNode &values, std::size_t offset,
                                           const std::vector<int> &widths) {
  LiteralTuple tuple(widths.size());
  for (std::size_t j = 0; j < widths.size(); ++j) {
    c.stop();
    const auto ref = values.rexKeys[offset + j];
    const auto [rq, re] = rexProvenance(logical, ref); const auto &expression = exprAt(logical, rq, re);
    if (expression.kind == ModelExprKind::Null) continue;
    if (signedIntegerBits(logical.program.types.get(expression.sqlType)) != widths[j]) return {};
    const ModelExpression *literal = &expression;
    std::string sign;
    if (expression.kind == ModelExprKind::Unary && expression.operands.size() == 1 &&
        (expression.value == "+" || expression.value == "-")) {
      literal = &exprAt(logical, rq, expression.operands.front());
      if (expression.value == "-") sign = "-";
    }
    if (literal->kind != ModelExprKind::Number || literal->value.size() > 19) return {};
    const auto text = sign + literal->value;
    const auto *end = text.data() + text.size();
    std::int64_t number = 0;
    const auto parsed = std::from_chars(text.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
    tuple[j] = number;
  }
  return tuple;
}

void Memo::foldValuesUnion(GroupId group, RelId id, const RelNode &set) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || set.kind != RelKind::SetOperation ||
      set.setKind != SetKind::Union || set.inputs.size() < 2 || set.inputs.size() > 16 ||
      set.outputs.empty() || set.outputs.size() > 32) return;
  const auto width = set.outputs.size();
  std::vector<int> widths;
  for (std::size_t i = 0; i < width; ++i) {
    const auto type = integerOutputType(set, i);
    if (!type) return;
    widths.push_back(*logical.program.types.get(*type).bits);
  }
  std::size_t count = 0;
  for (auto ref : set.inputs) {
    c.stop();
    const auto &values = node(ref);
    if (values.kind != RelKind::Values || !values.inputs.empty() || values.valueCount > 256 - count ||
        values.outputs.size() != width || values.rexKeys.size() != values.valueCount * width ||
        !sameIntegerOutputs(set, values)) return;
    count += values.valueCount;
  }
  c.charge(count * (sizeof(LiteralTuple) + 3 * sizeof(void *) +
                       width * (sizeof(LiteralTuple::value_type) + sizeof(RexId))));
  auto result = set;
  result.kind = RelKind::Values;
  result.distinct = false;
  result.valueCount = 0;
  result.inputs.clear();
  result.rexKeys.clear();
  result.rexKeys.reserve(count * width);
  std::set<LiteralTuple> seen;
  for (auto ref : set.inputs) {
    const auto &values = node(ref);
    for (std::size_t offset = 0; offset < values.rexKeys.size(); offset += width) {
      auto row = literalTuple(values, offset, widths);
      if (!row) return;
      if (set.distinct && !seen.insert(std::move(*row)).second) continue;
      ++result.valueCount;
      result.rexKeys.insert(result.rexKeys.end(), values.rexKeys.begin() + offset, values.rexKeys.begin() + offset + width);
    }
  }
  equivalent(group, std::move(result), "UnionToValues", id,
             "已验证的同类型整数 VALUES 合并为一组字面量行，保留 ALL 重复或按整行去重");
}

std::string Memo::sharedArmSignature(RelId id,const RelNode &set) {
  const auto &projection=node(id);
  if (projection.kind!=RelKind::Project || projection.inputs.size()!=1 ||
      projection.rexKeys.size()!=set.outputs.size() || !sameIntegerOutputs(set,projection))
    return {};
  const auto &owner=query(projection.query);
  if (!owner.catalogChecked || owner.tables.size()!=1 || owner.selectInto ||
      !owner.ctes.empty() || !owner.modifiers.empty())
    return {};
  const auto &body=node(projection.inputs.front());
  const auto filtered=body.kind==RelKind::Filter && body.inputs.size()==1;
  const auto &scan=filtered?node(body.inputs.front()):body;
  if (scan.kind!=RelKind::Scan || scan.query!=owner.id || !scan.table || *scan.table!=0 ||
      (filtered && (body.query!=owner.id || body.rexPredicates.size()>32)))
    return {};
  const auto &binding=owner.tables.front();
  const auto &table=binding.definition;
  if (!table || table->kind!=ObjectKind::Table || table->database.empty() || table->schema.empty() ||
      !table->noDescendantsKnown || !table->rowSecurityDisabledKnown || !table->complete ||
      !table->arityKnown)
    return {};
  std::ostringstream signature;
  const auto str=[&](std::string_view value) { signature<<value.size()<<':'<<value; };
  str(table->database);
  str(table->schema);
  str(table->name);
  signature<<'/'<<int(binding.inheritance)<<'/';
  for (auto ref:projection.rexKeys) {
    c.stop();
    const auto col=rexIsBoundScalarColumn(logical,ref);
    if (!col || col->query!=owner.id || col->table!=0) return {};
    const auto bind=rexBindingInfo(logical,ref);
    const auto bits=rexSignedIntBits(logical,ref);
    if (!bind || !bits) return {};
    signature<<bind->column<<','<<*bits<<';';
  }
  if (filtered) for (auto ref:body.rexPredicates) {
    c.stop();
    const auto used=totalPredicateColumns(logical,ref);
    const auto [pq,pe]=rexProvenance(logical,ref);
    if (!used || pq!=owner.id) return {};
    const auto &predicate=exprAt(logical,pq,pe);
    signature<<'/'<<static_cast<int>(predicate.kind)<<':';
    str(predicate.value);
    for (auto operand:predicate.operands) {
      const auto &value=exprAt(logical,pq,operand);
      if (value.kind==ModelExprKind::Name && value.binding && value.binding->scope==owner.id &&
          value.binding->table==0) {
        signature<<'c'<<value.binding->column<<';';
      } else if (value.kind==ModelExprKind::Number) {
        signature<<'n';
        str(value.value);
      } else {
        return {};
      }
    }
  }
  auto key=signature.str();
  c.charge(key.size()+80);
  return key;
}

RelId Memo::materializeSharedInput(RelId producer,SourceRange origin) {
  using namespace compiler;
  const auto &source=node(producer);
  if (logical.program.queries.size()>=c.options.maxNodes) throw MemoLimit{};
  const auto queryId=static_cast<QueryId>(logical.program.queries.size()+1);
  auto definition=std::make_shared<TableDefinition>();
  definition->name="quesail_shared_"+std::to_string(queryId);
  RelNode consume;
  consume.kind=RelKind::Subquery;
  consume.query=queryId;
  consume.origin=origin;
  consume.inputs={producer};
  consume.table=0;
  consume.materialized=true;
  for (std::size_t i=0;i<source.outputs.size();++i) {
    const auto type=integerOutputType(source,i);
    if (!type) return 0;
    const auto name="field_"+std::to_string(i);
    definition->columns.push_back({name,ValueType::Integer,
        std::make_shared<const SqlType>(logical.program.types.get(*type))});
    consume.outputs.push_back({queryId,0,name});
  }
  ModelStatement wrapper;
  wrapper.id=queryId;
  wrapper.origin=origin;
  wrapper.catalogChecked=true;
  wrapper.context=query(source.query).context;
  ModelTable binding;
  binding.name={definition->name};
  binding.query=source.query;
  binding.definition=std::move(definition);
  binding.cteMaterialization=CteMaterialization::Materialized;
  c.charge(sizeof(wrapper)+sizeof(binding)+sizeof(TableDefinition)+
           source.outputs.size()*(sizeof(ColumnDefinition)+sizeof(SqlType)+64));
  wrapper.tables.push_back(std::move(binding));
  logical.program.queries.push_back(std::move(wrapper));
  return make(std::move(consume));
}

void Memo::shareUnionInputs(GroupId group,RelId id,const RelNode &set) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || !isUnionAll(set) ||
      set.inputs.size()<2 || set.inputs.size()>8 || set.outputs.empty() || set.outputs.size()>32)
    return;
  auto combined=set;
  std::map<std::string,std::vector<std::size_t>> matches;
  for (std::size_t i=0;i<set.inputs.size();++i) {
    auto key=sharedArmSignature(set.inputs[i],set);
    if (!key.empty()) matches[std::move(key)].push_back(i);
  }
  std::vector<SharedRelation> evidence;
  for (const auto &[key,positions]:matches) {
    c.stop();
    if (positions.size()<2) continue;
    auto entry=sharedInputs.find(key);
    if (entry==sharedInputs.end()) {
      const auto consumer=materializeSharedInput(set.inputs[positions.front()],set.origin);
      if (!consumer) continue;
      c.charge(key.size()+64);
      entry=sharedInputs.emplace(key,consumer).first;
    }
    for (auto position:positions) combined.inputs[position]=entry->second;
    evidence.push_back({node(entry->second).inputs.front(),entry->second,positions.size()});
  }
  if (!evidence.empty() && equivalent(group,std::move(combined),"CombineSimpleEquivalence",id,
      "相同类型、投影和条件的 UNION ALL 分支共用一次物化读取，每个分支仍保留原有结果重数")) {
    c.charge(evidence.size()*sizeof(SharedRelation));
    c.result.sharedRelations.insert(c.result.sharedRelations.end(),evidence.begin(),evidence.end());
  }
}

void Memo::foldLiteralDistinct(GroupId group, RelId id, const RelNode &aggregate) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || aggregate.kind != RelKind::Aggregate ||
      !aggregate.distinct || aggregate.inputs.size() != 1 || aggregate.outputs.empty() ||
      aggregate.outputs.size() > 32) return;
  const auto &query = modelQuery(logical, aggregate.query);
  const auto width = aggregate.outputs.size();
  if (!query.distinct || query.projections.size() != width) return;
  std::vector<int> widths;
  for (const auto &projection : query.projections) {
    const auto &expression = exprAt(logical, query.id, projection.expression);
    const auto bits = signedIntegerBits(logical.program.types.get(expression.sqlType));
    if (!bits || expression.kind != ModelExprKind::Name || !expression.binding) return;
    widths.push_back(*bits);
  }

  auto input = aggregate.inputs.front();
  for (std::size_t depth = 0; depth < 8; ++depth) {
    c.stop();
    const auto &wrapper = node(input);
    if (wrapper.kind == RelKind::Values) break;
    if (wrapper.inputs.size() != 1 || wrapper.outputs.size() != width || wrapper.materialized ||
        wrapper.correlated || wrapper.scalar) return;
    const auto &source = node(wrapper.inputs.front());
    if (source.outputs.size() != width) return;
    if (wrapper.kind == RelKind::Project) {
      if (wrapper.rexKeys.size() != width) return;
      for (std::size_t i = 0; i < width; ++i) {
        const auto column = rexIsBoundScalarColumn(logical, wrapper.rexKeys[i]);
        if (!column || !sameColumn(*column, source.outputs[i])) return;
      }
    } else if (wrapper.kind != RelKind::Subquery && wrapper.kind != RelKind::Rename) return;
    input = wrapper.inputs.front();
  }
  const auto &values = node(input);
  if (values.kind != RelKind::Values || values.outputs.size() != width || values.valueCount > 256 ||
      values.rexKeys.size() != values.valueCount * width || !values.inputs.empty()) return;
  auto replacement = aggregate;
  replacement.kind = RelKind::Values;
  replacement.inputs.clear();
  replacement.rexKeys.clear();
  replacement.distinct = false;
  replacement.valueCount = 0;
  c.charge(values.valueCount * (sizeof(LiteralTuple) + 3 * sizeof(void *) +
                             width * (sizeof(LiteralTuple::value_type) + sizeof(RexId))));
  std::set<LiteralTuple> seen;
  for (std::size_t cell = 0; cell < values.rexKeys.size(); cell += width) {
    auto tuple = literalTuple(values, cell, widths);
    if (!tuple) return;
    if (!seen.insert(std::move(*tuple)).second) continue;
    ++replacement.valueCount;
    replacement.rexKeys.insert(replacement.rexKeys.end(), values.rexKeys.begin() + cell, values.rexKeys.begin() + cell + width);
  }
  if (replacement.valueCount == values.valueCount) return;
  equivalent(group, std::move(replacement), "AggregateValues", id,
             "对有界的同类型整数 VALUES 做整行去重，保留 NULL 与输出列位置");
}

void Memo::foldEmptyAggregate(GroupId group, RelId id, const RelNode &project) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || project.kind != RelKind::Project ||
      project.inputs.size() != 1 || project.rexKeys.empty() || project.rexKeys.size() != project.outputs.size())
    return;
  const auto &aggregate = node(project.inputs.front());
  if (aggregate.kind != RelKind::Aggregate || aggregate.query != project.query || aggregate.distinct ||
      !aggregate.rexKeys.empty() || !aggregate.rexGroupingSets.empty() || aggregate.inputs.size() != 1)
    return;
  const auto &query = modelQuery(logical, project.query);
  // A fold must not mask a missing or effectful source (such as a view or
  // table function). The first implementation proves only a direct base
  // source or a scalar SELECT without FROM.
  const auto input = aggregate.inputs.front();
  const auto &relation = node(input);
  const auto base = relation.kind == RelKind::Filter && relation.inputs.size() == 1
      ? relation.inputs.front() : input;
  const auto &source = node(base);
  if (source.kind != RelKind::Values && source.kind != RelKind::Scan) return;
  const auto *proof = properties(base);
  if (!proof || proof->mayHaveEffects) return;
  const auto &alternatives = groups.at(intern(input)).alternatives;
  if (std::none_of(alternatives.begin(), alternatives.end(), [&](auto candidate) {
        const auto &values = node(candidate);
        return values.kind == RelKind::Values && values.valueCount == 0;
      })) return;

  std::vector<ModelExpression> constants;
  c.charge(project.rexKeys.size() * sizeof(ModelExpression));
  for (auto ref : project.rexKeys) {
    c.stop();
    const auto [cq, ce] = rexProvenance(logical, ref); const auto &call = exprAt(logical, cq, ce);
    if (cq != query.id || call.kind != ModelExprKind::Call || call.distinct || call.extraOrEmpty().window ||
        call.name.empty() || call.operands.size() != 1 ||
        (call.routineResolved && (call.extraOrEmpty().routineSchema != "pg_catalog" || call.routineKind != RoutineKind::Aggregate ||
                                  call.routineVolatility != FunctionVolatility::Immutable))) return;
    const auto name = uppercase(call.name.back());
    if (name != "COUNT" && name != "SUM" && name != "MIN" && name != "MAX") return;
    const auto op = builtinOperator(logical.program.sourceDialect, call.name, call.nameQuoted, 1);
    if (!op || op->kind != RoutineKind::Aggregate) return;
    const RexId argument = rexForChildExpr(logical, ref, call.operands.front());
    const auto &result = logical.program.types.get(call.sqlType);
    const bool star = name == "COUNT" && rexIsBareStar(logical, argument);
    if ((!star && (!rexIsBoundScalarColumn(logical, argument) || !rexSignedIntBits(logical, argument))) ||
        result.arrayDimensions || !result.opaqueName.empty() ||
        (name == "COUNT" ? signedIntegerBits(result) != 64
                         : !signedIntegerBits(result) && result.family != TypeFamily::Decimal)) return;
    ModelExpression literal;
    literal.kind = name == "COUNT" ? ModelExprKind::Number : ModelExprKind::Null;
    literal.type = name == "COUNT" ? ValueType::Integer : ValueType::Null;
    if (name == "COUNT") literal.value = "0";
    literal.sqlType = call.sqlType;
    literal.origin = call.origin;
    constants.push_back(std::move(literal));
  }
  auto replacement = project;
  replacement.kind = RelKind::Values;
  replacement.inputs.clear();
  replacement.rexKeys.clear();
  replacement.valueCount = 1;
  auto &arena = logical.program.queries.at(project.query - 1).expressions;
  for (auto &constant : constants) {
    c.stop();
    c.charge(sizeof(ModelExpression) + constant.value.size());
    const auto newExprId = static_cast<ExprId>(arena.size());
    arena.push_back(std::move(constant));
    replacement.rexKeys.push_back(rexForModelExpr(logical, project.query, newExprId));
  }
  equivalent(group, std::move(replacement), "AggregateValues", id,
             "空输入上的全局聚合仍输出一行，COUNT 为 0，SUM / MIN / MAX 为带类型 NULL");
}

void Memo::limitExtremum(GroupId group, RelId id, const RelNode &project) {
  const auto lookup = matchExtremumLookup(logical, project);
  if (!lookup) return;
  const auto scan = node(lookup->scan);
  auto aggregate = node(project.inputs.front());
  auto &context = logical.program.queries.at(project.query - 1);
  auto filter = scan;
  filter.kind = RelKind::Filter;
  filter.table.reset();
  filter.inputs = {lookup->scan};
  const auto input = lookup->argExpr;
  ModelExpression present;
  present.kind = ModelExprKind::IsNull;
  present.value = "IS NOT NULL";
  present.type = ValueType::Boolean;
  present.operands = {input};
  present.origin = exprAt(logical, lookup->query, input).origin;
  SqlType type;
  type.family = TypeFamily::Boolean;
  type.nullability = Nullability::NotNull;
  c.charge(sizeof(ModelExpression) + 512);
  present.sqlType = logical.program.types.intern(type);
  const auto predExprId = static_cast<ExprId>(context.expressions.size());
  context.expressions.push_back(std::move(present));
  filter.rexPredicates = {rexForModelExpr(logical, project.query, predExprId)};
  auto sort = scan;
  sort.kind = RelKind::Sort;
  sort.table.reset();
  sort.inputs = {make(std::move(filter))};
  sort.rexKeys = {rexForModelExpr(logical, lookup->query, input)};
  sort.descending = {lookup->descending};
  sort.nullOrdering = {"LAST"};
  auto limit = scan;
  limit.kind = RelKind::Limit;
  limit.table.reset();
  limit.inputs = {make(std::move(sort))};
  limit.rowOffset = 0;
  limit.rowLimit = 1;
  // Keep the final global aggregate: empty/all-NULL input still emits one
  // NULL rather than an empty result. Its argument type and alias stay intact.
  aggregate.inputs = {make(std::move(limit))};
  auto answer = project;
  answer.inputs = {make(std::move(aggregate))};
  equivalent(group, std::move(answer), "AggregateMinMaxToLimit", id,
             "对有确定范围的数值列，MIN / MAX 跳过 NULL 后取有序首行，最终聚合保留空输入的 NULL");
}

std::optional<RelNode> Memo::unnestInput(const RelNode &relation) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || relation.kind!=RelKind::Correlate ||
      relation.join!=JoinKind::Cross || relation.distinct || relation.inputs.size()!=2 ||
      !relation.rexPredicates.empty())
    return {};
  const auto &left=node(relation.inputs.front()),&right=node(relation.inputs.back());
  if (left.query!=relation.query || right.kind!=RelKind::Subquery || !right.correlated ||
      !right.table || right.query!=relation.query || right.inputs.size()!=1 ||
      !orderedJoinOutputs(relation))
    return {};
  const auto &inner=node(right.inputs.front());
  if (inner.kind!=RelKind::Unnest || inner.rexKeys.size()!=1 ||
      inner.outputs.size()!=(inner.withOrdinality?2:1) || right.outputs.size()!=inner.outputs.size() ||
      inner.inputs.size()!=1 || node(inner.inputs.front()).kind!=RelKind::Values ||
      query(inner.query).scope.parent!=relation.query)
    return {};
  const auto ref=inner.rexKeys.front();
  const auto field=rexBindingInfo(logical,ref);
  if (!field || !field->resolved || field->scope!=relation.query)
    return {};
  const auto &owner=query(relation.query);
  if (field->table>=owner.tables.size() || !owner.tables[field->table].definition ||
      field->column>=owner.tables[field->table].definition->columns.size())
    return {};
  const ColumnRef column{owner.id,field->table,owner.tables[field->table].definition->columns[field->column].name};
  if (std::none_of(left.outputs.begin(),left.outputs.end(),[&](const auto &out) {
        return sameColumn(out,column);
      }))
    return {};
  RelNode expanded;
  expanded.kind=RelKind::Unnest;
  expanded.query=relation.query;
  expanded.origin=relation.origin;
  expanded.inputs={relation.inputs.front()};
  expanded.outputs=relation.outputs;
  expanded.rexKeys=inner.rexKeys;
  expanded.withOrdinality=inner.withOrdinality;
  return expanded;
}

void Memo::unnestAlternatives(GroupId group,RelId id,const RelNode &n) {
  if (auto expanded=unnestInput(n)) {
    equivalent(group,std::move(*expanded),"UnnestDecorrelate",id,
               "把关联子查询中的单个整数数组展开合并为左输入上的展开算子");
    return;
  }
  if (!c.options.filterPushdown || n.kind!=RelKind::Filter || n.inputs.size()!=1 ||
      n.rexPredicates.empty())
    return;
  auto expanded=unnestInput(node(n.inputs.front()));
  if (!expanded) return;
  const auto &left=node(expanded->inputs.front());
  for (const auto ref:n.rexPredicates) {
    const auto columns=totalPredicateColumns(logical,ref);
    if (!rexBelongsToQuery(logical,ref,left.query) || !columns ||
        std::any_of(columns->begin(),columns->end(),[&](const auto &field) {
          return std::none_of(left.outputs.begin(),left.outputs.end(),[&](const auto &output) {
            return sameColumn(output,field);
          });
        }))
      return;
  }
  auto filter=n;
  filter.inputs=expanded->inputs;
  filter.outputs=left.outputs;
  expanded->inputs={make(std::move(filter))};
  equivalent(group,std::move(*expanded),"FilterTableFunctionTranspose",id,
             "过滤只用数组函数按原身份透传的列，在展开前评估整数条件");
}

void Memo::sampleAlternatives(GroupId group,RelId id,const RelNode &n) {
  if (!dialectPolicy.usesStrictPostgresCatalogSemantics || n.inputs.size()!=1) return;
  const auto deterministic=[](const RelNode &sample) {
    return sample.kind==RelKind::Sample && sample.sampling && sample.inputs.size()==1 &&
        (sample.sampling->milliPercent==0 || sample.sampling->milliPercent==TableSampling::full);
  };
  const auto source=node(n.inputs.front());
  if (deterministic(n) && verifiedGraphScan(source,n.query)) {
    auto replacement=n;
    replacement.kind=RelKind::Filter;
    replacement.sampling.reset();
    replacement.rexPredicates={booleanExpression(n.query,n.origin,0,ModelExprKind::Boolean,
        n.sampling->milliPercent?"TRUE":"FALSE",{})};
    equivalent(group,std::move(replacement),"SampleToFilter",id,
               "固定百分比为 0 或 100，原生 BERNOULLI 始终拒绝或保留每一行");
  }
  if (n.kind!=RelKind::Filter || n.rexPredicates.empty() || !deterministic(source) ||
      !verifiedGraphScan(node(source.inputs.front()),n.query))
    return;
  if (std::any_of(n.rexPredicates.begin(),n.rexPredicates.end(),[&](auto ref) {
        return !rexBelongsToQuery(logical,ref,n.query) || !totalPredicateColumns(logical,ref);
      }))
    return;
  auto inner=n;
  inner.inputs=source.inputs;
  auto replacement=source;
  replacement.inputs={make(std::move(inner))};
  equivalent(group,std::move(replacement),"FilterSampleTranspose",id,
             "在端点采样前评估无副作用的过滤条件，保留行和列的身份");
}

void Memo::rules(GroupId group, RelId id) {
  const auto n = node(id);
  scalarCalcAlternatives(group,id,n);
  sampleAlternatives(group,id,n);
  unnestAlternatives(group,id,n);
  groupConstantWithDummyRow(group,id,n);
  if (auto reduced=reduceDecimalPredicates(c,n))
    equivalent(group,std::move(*reduced),"ReduceDecimals",id,
               "定宽整数可无损转换到指定 numeric 域，比较常量也是整数，使用原生整数比较");
  expandNullSafeConditions(group,id,n);
  pushComputedEquality(group,id,n);
  reorderJoinGraph(group,id,n);
  coerceSetInputs(group, id, n);
  reorderIntersect(group, id, n);
  mergeSets(group, id, n);
  alternateDistinctSets(group,id,n);
  transposeSemiJoinFilter(group,id,n);
  convertUniqueJoinToSemi(group,id,n);
  correlateEquijoin(group,id,n);
  redundantSemiJoin(group,id,n);
  transposeSemiInput(group,id,n);
  distributeJoinOverUnion(group,id,n);
  splitFullJoin(group,id,n);
  splitDisjunctiveJoin(group,id,n);
  inferDisjunctFilters(group,id,n);
  transposeJoinProjection(group,id,n);
  foldValuesUnion(group, id, n);
  shareUnionInputs(group,id,n);
  unionToDistinct(group, id, n);
  pullUpUnionDistinct(group,id,n);
  transposeSortProject(group, id, n);
  copyJoinSort(group,id,n);
  transposeAggregateFilter(group,id,n);
  foldEmptyAggregate(group, id, n);
  foldLiteralDistinct(group, id, n);
  limitExtremum(group, id, n);
  if (c.options.filterPushdown) {
    pushJoinCondition(group, id, n);
    extractJoinFilter(group,id,n);
  }
  if (c.options.filterPushdown && n.kind == RelKind::Filter &&
      n.inputs.size() == 1 && !n.rexPredicates.empty() &&
      (!dialectPolicy.usesStrictPostgresCatalogSemantics ||
       postgresOperatorsUnshadowed(logical, n.query))) {
    bool allConstTrue = true;
    bool anyConstFalse = false;
    bool allConstKnown = true;
    for (const RexId rid : n.rexPredicates) {
      const auto &rn = logical.rex.get(rid);
      if (rn.kind == RexKind::Boolean && !rn.boolValue) {
        anyConstFalse = true;
        allConstTrue = false;
      } else if (!(rn.kind == RexKind::Boolean && rn.boolValue)) {
        allConstTrue = false;
        allConstKnown = false;
      }
    }
    const auto &child = node(n.inputs[0]);
    const auto *facts = properties(n.inputs[0]);
    if (anyConstFalse && allConstKnown && facts && !facts->mayHaveEffects &&
        (child.kind == RelKind::Scan || child.kind == RelKind::Values)) {
      RelNode empty;
      empty.kind = RelKind::Values;
      empty.query = n.query;
      empty.origin = n.origin;
      empty.outputs = n.outputs;
      empty.valueCount = 0;
      equivalent(group, std::move(empty), "FilterToEmpty", id,
                 "精确常量条件拒绝所有行，可直接使用空结果");
    } else if (allConstTrue) {
      auto childCopy = node(n.inputs[0]);
      childCopy.outputs = n.outputs;
      equivalent(group, std::move(childCopy), "FilterRemoveTrue", id,
                 "精确常量条件恒为 TRUE，移除过滤并保留输入关系");
    }
  }
  if (c.options.filterPushdown && n.kind == RelKind::Filter &&
      n.inputs.size() == 1 && !n.rexPredicates.empty()) {
    bool allKnown = true;
    auto remaining = n;
    remaining.rexPredicates.clear();
    for (auto predicate : n.rexPredicates) {
      const auto value = constantPredicate(predicate);
      allKnown &= value.has_value();
      if (value != 1) remaining.rexPredicates.push_back(predicate);
    }
    if (allKnown && !remaining.rexPredicates.empty()) {
      const auto &child = node(n.inputs[0]);
      const auto *facts = properties(n.inputs[0]);
      if (child.kind == RelKind::Scan ||
          (child.kind == RelKind::Values && facts && !facts->mayHaveEffects)) {
        RelNode empty;
        empty.kind = RelKind::Values;
        empty.query = n.query;
        empty.origin = n.origin;
        empty.outputs = n.outputs;
        empty.valueCount = 0;
        equivalent(group, std::move(empty), "FilterToEmpty", id,
                   "精确常量条件拒绝所有行，可直接使用空结果");
      }
    } else if (remaining.rexPredicates.empty()) {
      auto child = node(n.inputs[0]);
      child.outputs = n.outputs;
      equivalent(group, std::move(child), "FilterRemoveTrue", id,
                 "精确常量条件恒为 TRUE，移除过滤并保留输入关系");
    } else if (remaining.rexPredicates.size() < n.rexPredicates.size()) {
      equivalent(group, std::move(remaining), "FilterRemoveTrueConjunct", id,
                 "移除恒为 TRUE 的条件，其余条件及作用域保留");
    }
  }
  if (c.options.joinCommutation && inner(n) && safe(n.rexPredicates)) {
    auto swapped = n;
    std::swap(swapped.inputs[0], swapped.inputs[1]);
    equivalent(group, std::move(swapped), "JoinCommute", id,
               "INNER/CROSS join operands commute; stable output column "
               "identities are retained");
  }
  if (c.options.filterPushdown && n.kind == RelKind::Filter &&
      n.inputs.size() == 1) {
    auto childGroup = intern(n.inputs[0]);
    auto variants = groups[childGroup].alternatives;
    for (auto joinId : variants) {
      const auto join = node(joinId);
      if (!inner(join) || !safe(join.rexPredicates))
        continue;
      const auto leftTables = tables(join.inputs[0]),
                 rightTables = tables(join.inputs[1]);
      std::vector<RexId> left, right, residual;
      for (auto p : n.rexPredicates) {
        auto refs = referencedColumns(c, p);
        if (movableExpression(c, p) && contained(refs, leftTables))
          left.push_back(p);
        else if (movableExpression(c, p) && contained(refs, rightTables))
          right.push_back(p);
        else
          residual.push_back(p);
      }
      if (left.empty() && right.empty())
        continue;
      auto pushed = join;
      if (!left.empty()) pushed.inputs[0] = filterInput(n, join.inputs[0], std::move(left));
      if (!right.empty()) pushed.inputs[1] = filterInput(n, join.inputs[1], std::move(right));
      pushed.outputs = n.outputs;
      if (residual.empty())
        equivalent(group, std::move(pushed), "FilterJoinPushDown", id,
                   "single-input predicates pushed below an INNER join; no "
                   "outer join or volatile expression rewrite");
      else {
        auto next = make(std::move(pushed));
        auto f = n;
        f.inputs = {next};
        f.rexPredicates = residual;
        equivalent(
            group, std::move(f), "FilterJoinPushDown", id,
            "independent predicates pushed down; cross-input/unsupported "
            "predicates remain above the join");
      }
    }
  }
  if (c.options.joinAssociation && inner(n) && safe(n.rexPredicates)) {
    auto leftGroup = intern(n.inputs[0]);
    auto variants = groups[leftGroup].alternatives;
    for (auto leftId : variants) {
      const auto left = node(leftId);
      if (!inner(left) || !safe(left.rexPredicates))
        continue;
      auto bc = tables(left.inputs[1]);
      auto cs = tables(n.inputs[1]);
      bc.insert(cs.begin(), cs.end());
      std::vector<RexId> middle, upper;
      auto all = left.rexPredicates;
      all.insert(all.end(), n.rexPredicates.begin(), n.rexPredicates.end());
      for (auto p : all)
        if (contained(referencedColumns(c, p), bc))
          middle.push_back(p);
        else
          upper.push_back(p);
      RelNode joined;
      joined.kind = RelKind::Join;
      joined.query = n.query;
      joined.origin = n.origin;
      joined.join = middle.empty() ? JoinKind::Cross : JoinKind::Inner;
      joined.inputs = {left.inputs[1], n.inputs[1]};
      joined.rexPredicates = middle;
      joined.outputs = node(joined.inputs[0]).outputs;
      const auto extra = node(joined.inputs[1]).outputs;
      joined.outputs.insert(joined.outputs.end(), extra.begin(), extra.end());
      auto mid = make(std::move(joined));
      auto root = n;
      root.inputs = {left.inputs[0], mid};
      root.rexPredicates = upper;
      root.join = upper.empty() ? JoinKind::Cross : JoinKind::Inner;
      equivalent(group, std::move(root), "JoinAssociate", id,
                 "INNER join association with each predicate retained at a "
                 "scope containing its referenced inputs");
    }
  }
}

} // namespace quesail::sql::optimizer::detail
