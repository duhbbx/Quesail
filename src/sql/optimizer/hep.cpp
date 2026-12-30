#include "hep_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer {
namespace detail {

RelId HepPlanner::append(RelNode n) {
  c.stop();
  if(plan.nodes.size()>=c.options.maxNodes)throw HepLimit{};
  c.chargeNode(n);plan.nodes.push_back(std::move(n));return RelId(plan.nodes.size()-1);
}

const RelProperties &HepPlanner::properties(RelId id) {
  const auto *p=metadata.properties(id);
  const auto bytes=metadata.accountedBytes();
  if(bytes>charged){c.charge(bytes-charged);charged=bytes;}
  if(!p) {
    if(metadata.status()==MetadataStatus::Stopped)throw PlannerStopped{};
    if(metadata.status()==MetadataStatus::ResourceLimit)throw HepLimit{};
    c.fail({},metadata.message());
  }
  return *p;
}

compiler::TypeId HepPlanner::outputType(RelId id,std::size_t ordinal,std::size_t depth) {
  using namespace compiler;
  c.stop();
  const auto &n=plan.nodes.at(id);
  if (depth>=c.options.maxDepth || ordinal>=n.outputs.size()) return 0;
  if (n.valueTypes.size()==n.outputs.size()) return n.valueTypes[ordinal];
  const auto &q=modelQuery(plan,n.query);
  if (n.kind==RelKind::Scan && n.table && *n.table<q.tables.size() && q.catalogChecked) {
    const auto &table=q.tables[*n.table].definition;
    if (!table || ordinal>=table->columns.size() || !table->columns[ordinal].sqlType ||
        table->columns[ordinal].name!=n.outputs[ordinal].name)
      return 0;
    const auto before=plan.program.types.accountedBytes();
    const auto type=plan.program.types.intern(*table->columns[ordinal].sqlType);
    c.charge(plan.program.types.accountedBytes()-before);
    return type;
  }
  if ((n.kind==RelKind::Project || n.kind==RelKind::Calc) && n.rexKeys.size()==n.outputs.size()) {
    if (rexExprFlags(plan,n.rexKeys[ordinal]).hasModel && rexExprKind(plan,n.rexKeys[ordinal])!=ModelExprKind::Star)
      return rexExprSqlType(plan,n.rexKeys[ordinal]);
    if (const auto t=plan.rex.get(n.rexKeys[ordinal]).sqlType) return t;
  }
  if (n.kind==RelKind::SetOperation || n.kind==RelKind::Values)
    return q.projections.size()==n.outputs.size()
        ?q.expressions.at(q.projections[ordinal].expression).sqlType:0;
  if (n.kind==RelKind::Join && n.inputs.size()==2 && !n.distinct) {
    const auto width=plan.nodes.at(n.inputs[0]).outputs.size();
    const auto side=ordinal<width?0u:1u;
    const auto position=side?ordinal-width:ordinal;
    const auto &child=plan.nodes.at(n.inputs[side]);
    if (position>=child.outputs.size() || !same(child.outputs[position],n.outputs[ordinal])) return 0;
    return outputType(n.inputs[side],position,depth+1);
  }
  if (n.kind==RelKind::Coerce) {
    for (const auto &conversion:n.integerWidenings)
      if (conversion.ordinal==ordinal) return conversion.target;
  }
  if (n.inputs.empty()) return 0;
  const auto &child=plan.nodes.at(n.inputs.front());
  if (child.outputs.size()!=n.outputs.size()) return 0;
  if (n.kind!=RelKind::Subquery && n.kind!=RelKind::Rename &&
      !same(n.outputs[ordinal],child.outputs[ordinal])) return 0;
  return outputType(n.inputs.front(),ordinal,depth+1);
}

void HepPlanner::preserveValuesTypes(RelId original,RelNode &values) {
  if (!postgresSemantics ||
      values.outputs.size()>256 || values.outputs.size()!=plan.nodes.at(original).outputs.size())
    return;
  std::vector<compiler::TypeId> types;
  c.charge(values.outputs.size()*sizeof(compiler::TypeId));
  for (std::size_t i=0;i<values.outputs.size();++i) {
    const auto type=outputType(original,i);
    if (!type) return;
    types.push_back(type);
  }
  values.valueTypes=std::move(types);
}

bool HepPlanner::literalLimit(const RelNode &n) const {
  auto valid=[](std::optional<double> x){return x && std::isfinite(*x) && *x>=0 && *x<=9007199254740991. && std::floor(*x)==*x;};
  return !n.withTies && valid(n.rowOffset) && (valid(n.rowLimit) || (!n.rowLimit && n.rexKeys.empty()));
}

std::optional<Binding> HepPlanner::columnIdentity(RexId ref,std::size_t depth) {
  if(depth>16 || !rexExprFlags(plan,ref).hasModel)return {};
  const auto [qid,eid]=rexProvenance(plan,ref);const auto &q=modelQuery(plan,qid);const auto &e=q.expressions.at(eid);
  if(e.outputColumn && *e.outputColumn<q.projections.size()) {
    const auto projected=q.projections[*e.outputColumn].expression;
    if(projected==eid)return {};
    return columnIdentity(rexForModelExpr(plan,q.id,projected),depth+1);
  }
  if(e.kind!=compiler::ModelExprKind::Name || e.localSymbol || !e.binding || !e.extraOrEmpty().coalescedBindings.empty())return {};
  const auto &b=*e.binding;if(!b.scope || b.scope>plan.program.queries.size())return {};
  const auto &owner=modelQuery(plan,b.scope);
  if(b.table>=owner.tables.size() || !owner.tables[b.table].definition || b.column>=owner.tables[b.table].definition->columns.size())return {};
  return Binding{b.scope,b.table,b.column};
}

bool HepPlanner::pureSortKey(RexId ref,std::size_t depth) {
  if(depth>16 || !rexExprFlags(plan,ref).hasModel)return false;
  const auto [qid,eid]=rexProvenance(plan,ref);const auto &q=modelQuery(plan,qid);const auto &e=q.expressions.at(eid);
  if(e.outputColumn && *e.outputColumn<q.projections.size()) {
    const auto id=q.projections[*e.outputColumn].expression;
    return id!=eid && pureSortKey(rexForModelExpr(plan,q.id,id),depth+1);
  }
  if(columnIdentity(ref))return true;
  if(e.kind==compiler::ModelExprKind::String || e.kind==compiler::ModelExprKind::Null ||
     (e.kind==compiler::ModelExprKind::Boolean && !e.extraOrEmpty().unresolvedBooleanName))return true;
  if(e.kind==compiler::ModelExprKind::Number)return !e.value.empty() && e.value.size()<=15 && e.value.find_first_not_of("0123456789")==std::string::npos;
  if(e.kind==compiler::ModelExprKind::Unary && (e.value=="+" || e.value=="-") && e.operands.size()==1) {
    const auto child=rexForModelExpr(plan,q.id,e.operands[0]);
    return rexExprKind(plan,child)==compiler::ModelExprKind::Number && pureSortKey(child,depth+1);
  }
  return false;
}

bool HepPlanner::fixedLiteral(RexId ref, std::size_t depth) {
  using compiler::ModelExprKind;
  if (depth >= c.options.maxDepth || !rexExprFlags(plan, ref).hasModel) return false;
  const auto [qid, eid] = rexProvenance(plan, ref);
  const auto &q = modelQuery(plan, qid); const auto &e = q.expressions.at(eid);
  if (e.outputColumn) {
    if (*e.outputColumn >= q.projections.size()) return false;
    const auto projected = q.projections[*e.outputColumn].expression;
    return projected != eid && fixedLiteral(rexForModelExpr(plan, qid, projected), depth + 1);
  }
  if (e.kind == ModelExprKind::Null) return true;
  if (e.kind == ModelExprKind::Boolean) return !e.extraOrEmpty().unresolvedBooleanName;
  if (e.kind == ModelExprKind::Number)
    return !e.value.empty() && e.value.size() <= 9 && e.value.find_first_not_of("0123456789") == std::string::npos;
  if (e.kind == ModelExprKind::Unary && (e.value == "-" || e.value == "+") && e.operands.size() == 1) {
    const RexId value = rexForModelExpr(plan, qid, e.operands.front());
    return rexExprKind(plan, value) == ModelExprKind::Number && fixedLiteral(value, depth + 1);
  }
  return false;
}

RelId HepPlanner::mergeDirectProjections(RelId id, const RelNode &outer) {
  using namespace compiler;
  if (!postgresSemantics ||
      outer.kind != RelKind::Project || outer.inputs.size() != 1 ||
      outer.rexKeys.empty() || outer.rexKeys.size() > 64 || outer.rexKeys.size() != outer.outputs.size())
    return id;
  const auto &wrapper = plan.nodes.at(outer.inputs.front());
  if (wrapper.kind != RelKind::Subquery || wrapper.query != outer.query || !wrapper.table ||
      wrapper.inputs.size() != 1 || wrapper.materialized || wrapper.correlated || wrapper.scalar)
    return id;
  const auto &query = modelQuery(plan, outer.query);
  const auto &relation = query.tables.at(*wrapper.table);
  if (!query.catalogChecked || query.selectInto || !query.orderBy.empty() ||
      !relation.query || !relation.definition || !relation.definition->arityKnown)
    return id;
  const auto innerId = wrapper.inputs.front();
  const auto &inner = plan.nodes.at(innerId);
  if (inner.kind != RelKind::Project || inner.query != relation.query || inner.inputs.size() != 1 ||
      inner.rexKeys.empty() || inner.rexKeys.size() > 64 || inner.rexKeys.size() != inner.outputs.size() ||
      inner.outputs.size() != wrapper.outputs.size() || properties(innerId).mayHaveEffects)
    return id;
  const auto &input = plan.nodes.at(inner.inputs.front());
  if (input.query != inner.query || (input.kind != RelKind::Scan &&
      (input.kind != RelKind::Filter || input.inputs.size() != 1 ||
       plan.nodes.at(input.inputs.front()).kind != RelKind::Scan))) return id;
  for (const auto ref : inner.rexKeys) {
    c.stop();
    const auto col = boundScalarColumn(plan, ref);
    if (!rexBelongsToQuery(plan, ref, inner.query) ||
        !(fixedLiteral(ref) || (col && containsOutput(input, *col)))) return id;
  }
  auto result = outer;
  result.query = inner.query;
  result.inputs = inner.inputs;
  for (auto &ref : result.rexKeys) {
    c.stop();
    const auto col = boundScalarColumn(plan, ref);
    const auto bi = rexBindingInfo(plan, ref);
    if (!col || !bi || col->query != outer.query || col->table != *wrapper.table) return id;
    const auto position = bi->column;
    if (position >= inner.rexKeys.size() || !same(wrapper.outputs.at(position), *col)) return id;
    const auto next = inner.rexKeys.at(position);
    auto before = plan.program.types.get(rexExprSqlType(plan, ref));
    auto after = plan.program.types.get(rexExprSqlType(plan, next));
    before.nullability = after.nullability = Nullability::Unknown;
    if (before.family == TypeFamily::Unknown || before != after) return id;
    ref = next;
  }
  return append(std::move(result));
}

bool HepPlanner::exactValuesType(const compiler::SqlType &type) const {
  return signedIntegerBits(type) || (type.family == compiler::TypeFamily::Boolean &&
         type.flavor.empty() && type.opaqueName.empty() && !type.arrayDimensions);
}

bool HepPlanner::valuesPredicate(RexId ref, const RelNode &input, std::size_t depth) {
  using namespace compiler;
  c.stop();
  if (depth >= c.options.maxDepth || depth >= 24 || !rexExprFlags(plan, ref).hasModel) return false;
  const auto [qid, eid] = rexProvenance(plan, ref); const auto &e = modelQuery(plan, qid).expressions.at(eid);
  if (e.query || e.extraOrEmpty().window || e.localSymbol || e.outputColumn) return false;
  if (e.kind == ModelExprKind::Name) {
    const auto column = boundScalarColumn(plan, ref);
    return column && exactValuesType(plan.program.types.get(e.sqlType)) &&
        std::count_if(input.outputs.begin(), input.outputs.end(),
            [&](const auto &out) { return same(out, *column); }) == 1;
  }
  if (fixedLiteral(ref)) return true;
  static constexpr std::array<std::string_view, 11> binary{{"!=","<","<=","<>","=",">",">=","AND","IS DISTINCT FROM","IS NOT DISTINCT FROM","OR"}};
  static_assert(quesail::sql::compiler::isSortedWords(binary));
  const bool comparison = e.kind == ModelExprKind::Binary && e.operands.size() == 2 && quesail::sql::compiler::containsSortedWord(binary, e.value);
  const bool negation = e.kind == ModelExprKind::Unary && e.operands.size() == 1 && e.value == "NOT";
  const bool nullTest = e.kind == ModelExprKind::IsNull && e.operands.size() == 1 &&
      (e.value == "IS NULL" || e.value == "IS NOT NULL");
  const bool truthTest = e.kind == ModelExprKind::TruthTest && e.operands.size() == 1;
  const bool between = e.kind == ModelExprKind::Between && e.operands.size() == 3;
  const bool list = e.kind == ModelExprKind::In && e.operands.size() >= 2 && e.operands.size() <= 33;
  if (!comparison && !negation && !nullTest && !truthTest && !between && !list) return false;
  return std::all_of(e.operands.begin(), e.operands.end(), [&](auto child) {
    return valuesPredicate(rexForChildExpr(plan, ref, child), input, depth + 1);
  });
}

RelId HepPlanner::reduceValues(RelId id, const RelNode &operation) {
  using namespace compiler;
  if (!postgresSemantics ||
      (operation.kind != RelKind::Filter && operation.kind != RelKind::Project) ||
      operation.inputs.size() != 1) return id;
  const auto &input = plan.nodes.at(operation.inputs.front());
  if (!input.table || input.query != operation.query || input.outputs.empty() ||
      input.outputs.size() > 32) return id;
  const RelNode *source = &input;
  if (input.kind == RelKind::Subquery && !input.scalar && !input.correlated &&
      !input.materialized && input.inputs.size() == 1) {
    source = &plan.nodes.at(input.inputs.front());
    if (!modelQuery(plan, source->query).valuesQuery) return id;
  }
  const auto width = input.outputs.size();
  if (source->kind != RelKind::Values || !source->inputs.empty() ||
      !source->valueCount || source->valueCount > 256 || source->outputs.size() != width ||
      source->rexKeys.size() != width * source->valueCount) return id;
  const auto &query = modelQuery(plan, input.query);
  const auto &relation = query.tables.at(*input.table);
  const auto &table = relation.definition;
  if (!table || !table->arityKnown || table->columns.size() != width || !relation.query) return id;
  const auto &values = modelQuery(plan, relation.query);
  if (!values.valuesQuery || values.projections.size() != width) return id;
  std::vector<const SqlType *> types;
  types.reserve(width);
  for (std::size_t i = 0; i < width; ++i) {
    const auto &column = table->columns.at(i);
    const auto &projection = values.expressions.at(values.projections.at(i).expression);
    const auto &type = plan.program.types.get(projection.sqlType);
    if (!exactValuesType(type) ||
        !same(input.outputs.at(i), {input.query, *input.table, column.name})) return id;
    types.push_back(&type);
  }
  // Every source value must be literal and already have the output column's
  // PostgreSQL domain. Implicit widening, collations and effectful cells
  // cannot be removed or pre-evaluated using this rule.
  for (std::size_t i = 0; i < source->rexKeys.size(); ++i) {
    c.stop();
    const auto ref = source->rexKeys.at(i);
    const auto fl = rexExprFlags(plan, ref);
    if (!fl.hasModel || fl.hasOutputColumn || !fixedLiteral(ref)) return id;
    if (rexExprKind(plan, ref) == ModelExprKind::Null) continue;
    const auto &actual = plan.program.types.get(rexExprSqlType(plan, ref));
    const auto &expected = *types.at(i % width);
    if (actual.family != expected.family || actual.bits != expected.bits ||
        !exactValuesType(actual)) return id;
  }
  RelNode out;
  out.kind = RelKind::Values;
  out.query = operation.query;
  out.origin = operation.origin;
  out.outputs = operation.outputs;
  if (operation.kind == RelKind::Filter) {
    if (!columns(operation.outputs, input.outputs) || operation.rexPredicates.empty() ||
        operation.rexPredicates.size() > 32 ||
        !std::all_of(operation.rexPredicates.begin(), operation.rexPredicates.end(), [&](auto pred) {
          return valuesPredicate(pred, input);
        })) return id;
    const auto retained = evaluateLiteralFilter(c, operation, input, *source);
    if (!retained) return id;
    // The alias binding is still available for a succeeding projection.
    out.table = input.table;
    out.valueCount = retained->size();
    c.charge(out.valueCount * width * sizeof(RexId));
    out.rexKeys.reserve(out.valueCount * width);
    for (const auto row : *retained) {
      const auto begin = source->rexKeys.begin() + row * width;
      out.rexKeys.insert(out.rexKeys.end(), begin, begin + width);
    }
  } else {
    if (operation.rexKeys.empty() || operation.rexKeys.size() > 32 ||
        operation.rexKeys.size() != operation.outputs.size()) return id;
    std::vector<std::size_t> ordinals;
    ordinals.reserve(operation.rexKeys.size());
    for (const auto key : operation.rexKeys) {
      const auto column = boundScalarColumn(plan, key);
      if (!column || column->query != input.query || column->table != *input.table) return id;
      const auto bi = rexBindingInfo(plan, key);
      if (!bi) return id;
      const auto position = bi->column;
      if (position >= width || !same(input.outputs.at(position), *column)) return id;
      ordinals.push_back(position);
    }
    out.valueCount = source->valueCount;
    c.charge(out.valueCount * ordinals.size() * sizeof(RexId));
    out.rexKeys.reserve(out.valueCount * ordinals.size());
    for (std::size_t i = 0; i < out.valueCount; ++i) {
      c.stop();
      for (const auto ordinal : ordinals) out.rexKeys.push_back(source->rexKeys[i * width + ordinal]);
    }
  }
  preserveValuesTypes(id,out);
  return append(std::move(out));
}

std::optional<std::map<Binding,compiler::ExprId>> HepPlanner::columnsFixedByFilter(RelId input, compiler::QueryId query) {
  using namespace compiler;
  const auto &q = modelQuery(plan, query);
  if (!q.catalogChecked) return {};
  std::map<Binding,ExprId> known;
  const auto integerColumn = [&](RexId ref) -> std::optional<Binding> {
    const auto identity = columnIdentity(ref);
    if (!identity || std::get<0>(*identity) != query || !boundScalarColumn(plan, ref) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan, ref)))) return {};
    return identity;
  };
  const auto integerLiteral = [&](RexId ref) {
    const auto fl = rexExprFlags(plan, ref);
    return fl.hasModel && !fl.hasOutputColumn && fixedLiteral(ref) &&
        signedIntegerBits(plan.program.types.get(rexExprSqlType(plan, ref))).has_value();
  };
  for (std::size_t depth = 0; depth < c.options.maxDepth; ++depth) {
    c.stop();
    const auto &node = plan.nodes.at(input);
    if (node.query != query) return {};
    if (node.kind == RelKind::Scan && node.table && *node.table < q.tables.size()) {
      const auto &definition = q.tables[*node.table].definition;
      if (!definition || definition->kind != ObjectKind::Table ||
          !definition->complete || !definition->arityKnown) return {};
      for (const auto &column : known) if (std::get<1>(column.first) != *node.table) return {};
      return known;
    }
    if (node.inputs.size() != 1) return {};
    input = node.inputs.front();
    if (node.kind == RelKind::Project) {
      for (auto key : node.rexKeys) {
        c.stop();
        if (!rexBelongsToQuery(plan, key, query) || (!fixedLiteral(key) && !boundScalarColumn(plan, key))) return {};
      }
      continue;
    }
    if (node.kind != RelKind::Filter) return {};
    for (const auto ref : node.rexPredicates) {
      c.stop();
      const auto [rq, re] = rexProvenance(plan, ref);
      if (rq != query) return {};
      const auto &e = q.expressions.at(re);
      std::optional<Binding> fixed;
      ExprId constant=0;
      if (e.kind == ModelExprKind::IsNull && e.value == "IS NULL" && e.operands.size() == 1) {
        fixed = integerColumn(rexForChildExpr(plan, ref, e.operands.front()));
      } else if (e.kind == ModelExprKind::Binary && e.value == "=" && e.operands.size() == 2) {
        const RexId left = rexForChildExpr(plan, ref, e.operands.front());
        const RexId right = rexForChildExpr(plan, ref, e.operands.back());
        if (integerLiteral(left)) {
          fixed=integerColumn(right);
          constant=rexProvenance(plan, left).second;
        } else if (integerLiteral(right)) {
          fixed=integerColumn(left);
          constant=rexProvenance(plan, right).second;
        }
      }
      // Every restriction on this path must be a total, verified predicate.
      if (!fixed) return {};
      if (known.try_emplace(*fixed,constant).second)
        c.charge(sizeof(Binding) + sizeof(ExprId) + 3 * sizeof(void *));
    }
  }
  return {};
}

RelId HepPlanner::pullUpConstantGroupKeys(RelId id,const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size()) return id;
  auto group=plan.nodes.at(project.inputs.front());
  if (group.kind!=RelKind::Aggregate || group.query!=project.query || group.inputs.size()!=1 ||
      group.distinct || !group.rexGroupingSets.empty() || group.rexKeys.size()<2 || group.rexKeys.size()>64) return id;
  auto &q=plan.program.queries.at(project.query-1);
  if (!q.catalogChecked || q.having || !q.groupingSets.empty() || !q.namedWindows.empty() ||
      q.projections.size()!=project.rexKeys.size() ||
      q.expressions.size()+project.rexKeys.size()*2>c.options.maxNodes) return id;
  const auto fixed=columnsFixedByFilter(group.inputs.front(),q.id);
  if (!fixed || fixed->empty()) return id;
  for (const auto &order:q.orderBy) {
    const auto &key=q.expressions.at(order.expression);
    if (!key.outputColumn || *key.outputColumn>=project.rexKeys.size()) return id;
  }
  auto remaining=group;
  remaining.rexKeys.clear();
  std::vector<Binding> removed;
  c.charge(group.rexKeys.size() * (sizeof(Binding) + sizeof(RexId)));
  for (auto key:group.rexKeys) {
    c.stop();
    const auto binding=columnIdentity(key);
    if (!rexBelongsToQuery(plan,key,q.id) || !binding || !boundScalarColumn(plan,key) ||
        !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,key)))) return id;
    if (fixed->count(*binding)) removed.push_back(*binding);
    else remaining.rexKeys.push_back(key);
  }
  if (removed.empty()) return id;
  if (remaining.rexKeys.empty()) {
    // Ordinary GROUP BY over zero rows yields zero groups. A global group
    // would yield one, so even a wholly fixed grouping keeps one key.
    remaining.rexKeys.push_back(group.rexKeys.front());
    const auto retained=removed.front();
    removed.erase(std::remove(removed.begin(),removed.end(),retained),removed.end());
    if (removed.empty()) return id;
  }

  struct RestoreConstant { std::size_t slot; ExprId value; int bits; };
  std::vector<RestoreConstant> constants;
  c.charge(project.rexKeys.size()*sizeof(RestoreConstant));
  for (std::size_t i=0;i<project.rexKeys.size();++i) {
    c.stop();
    const auto ref=project.rexKeys[i];
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq!=q.id) return id;
    const auto &old=q.expressions.at(re);
    if (old.query || old.extraOrEmpty().window || old.localSymbol) return id;
    if (const auto identity=columnIdentity(ref)) {
      if (std::find(removed.begin(),removed.end(),*identity)==removed.end()) continue;
      const auto bits=signedIntegerBits(plan.program.types.get(old.sqlType));
      if (!bits) return id;
      const auto constant=fixed->at(*identity);
      if (constant && *bits==16 && q.expressions.at(constant).sqlType!=old.sqlType) {
        const auto &literal=q.expressions.at(constant);
        const bool negative=literal.kind==ModelExprKind::Unary && literal.value=="-";
        const auto &digits=literal.kind==ModelExprKind::Unary
            ? q.expressions.at(literal.operands.front()).value:literal.value;
        unsigned value=0;
        const auto end=digits.data()+digits.size();
        const auto parsed=std::from_chars(digits.data(),end,value);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || value>(negative?32768u:32767u)) return id;
      }
      constants.push_back({i,constant,*bits});
      continue;
    }
    if (old.kind!=ModelExprKind::Call || old.operands.size()!=1) return id;
    const auto builtin=builtinOperator(plan.program.sourceDialect,old.name,old.nameQuoted,1);
    if (!builtin || builtin->kind!=RoutineKind::Aggregate ||
        (old.routineResolved && (old.extraOrEmpty().routineSchema!="pg_catalog" ||
          old.routineKind!=RoutineKind::Aggregate || old.routineVolatility!=FunctionVolatility::Immutable)) ||
        (builtin->name!="COUNT" && builtin->name!="MIN" && builtin->name!="MAX" && builtin->name!="SUM"))
      return id;
    const RexId arg = rexForModelExpr(plan, q.id, old.operands.front());
    if (builtin->name=="COUNT" && !old.distinct && rexIsBareStar(plan,arg)) continue;
    if (!boundScalarColumn(plan,arg) || !signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg)))) return id;
  }
  auto projection=project;
  for (auto [slot,constant,bits]:constants) {
    const auto origin=rexExprOrigin(plan,project.rexKeys[slot]);
    const auto outputType=rexExprSqlType(plan,project.rexKeys[slot]);
    if (constant && q.expressions.at(constant).sqlType==outputType) {
      projection.rexKeys[slot]=rexForModelExpr(plan,q.id,constant);
      continue;
    }
    if (!constant) {
      ModelExpression null;
      null.kind=ModelExprKind::Null;
      null.origin=origin;
      null.type=ValueType::Null;
      constant=static_cast<ExprId>(q.expressions.size());
      c.charge(sizeof(null));
      q.expressions.push_back(std::move(null));
    }
    auto target=std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
    target->name={bits==16?"smallint":bits==32?"integer":"bigint"};
    ModelExpression cast;
    cast.kind=ModelExprKind::Cast;
    cast.origin=origin;
    cast.type=ValueType::Integer;
    cast.sqlType=outputType;
    cast.castType=std::move(target);
    cast.operands={constant};
    c.charge(sizeof(cast)+sizeof(*cast.castType)+sizeof(std::string)+sizeof(ExprId)+8);
    const auto castId=static_cast<ExprId>(q.expressions.size());
    q.expressions.push_back(std::move(cast));
    projection.rexKeys[slot]=rexForModelExpr(plan,q.id,castId);
  }
  projection.inputs={append(std::move(remaining))};
  return append(std::move(projection));
}

RelId HepPlanner::removeConstantSortKeys(RelId id, const RelNode &sort) {
  if (!postgresSemantics || sort.kind != RelKind::Sort ||
      sort.rexKeys.empty() || sort.descending.size() != sort.rexKeys.size() ||
      sort.nullOrdering.size() != sort.rexKeys.size()) return id;
  const auto known = columnsFixedByFilter(sort.inputs.front(), sort.query);
  if (!known && properties(sort.inputs.front()).mayHaveEffects) return id;
  c.charge(sort.rexKeys.size() * (sizeof(RexId) + sizeof(std::string) + sizeof(bool)));
  auto replacement = sort;
  replacement.rexKeys.clear();
  replacement.descending.clear();
  replacement.nullOrdering.clear();
  for (std::size_t i = 0; i < sort.rexKeys.size(); ++i) {
    c.stop();
    const auto key = sort.rexKeys[i];
    const auto identity = columnIdentity(key);
    if (fixedLiteral(key) || (identity && known && known->count(*identity))) continue;
    replacement.rexKeys.push_back(key);
    replacement.descending.push_back(sort.descending[i]);
    replacement.nullOrdering.push_back(sort.nullOrdering[i]);
  }
  if (replacement.rexKeys.size() == sort.rexKeys.size()) return id;
  if (replacement.rexKeys.empty()) {
    if (!modelQuery(plan, sort.query).limitWithTies) return sort.inputs.front();
    if (sort.rexKeys.size() == 1) return id;
    // A constant key still represents a single peer group for WITH TIES.
    replacement.rexKeys.push_back(sort.rexKeys.front());
    replacement.descending.push_back(sort.descending.front());
    replacement.nullOrdering.push_back(sort.nullOrdering.front());
  }
  return append(std::move(replacement));
}

bool HepPlanner::pureSortKeys(const RelNode &n) {
  if(n.rexKeys.size()>4096)throw HepLimit{};
  for(auto ref:n.rexKeys){c.stop();if(!pureSortKey(ref))return false;}
  return true;
}

RelId HepPlanner::removeDuplicatePredicates(RelId id, const RelNode &filter) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      !usesCoreSqlGrammar(plan.program.sourceExtension) || filter.kind != RelKind::Filter ||
      filter.rexPredicates.size() < 2 || filter.rexPredicates.size() > 4096) return id;
  using PredicateKey = std::tuple<QueryId, std::size_t, std::string, std::string, std::int64_t>;
  std::set<PredicateKey> seen;
  auto reduced = filter;
  reduced.rexPredicates.clear();
  for (const auto ref : filter.rexPredicates) {
    c.stop();
    std::optional<PredicateKey> key;
    if (const auto [rq, re] = rexProvenance(plan, ref); rq == filter.query) {
      const auto &expression = modelQuery(plan, rq).expressions.at(re);
      if (const auto compared = transitiveComparison(ref)) {
        const auto &column = compared->column;
        key.emplace(column.query, column.table, column.name, compared->operation, compared->value);
      } else if (expression.kind == ModelExprKind::IsNull && expression.operands.size() == 1) {
        const RexId operand = rexForChildExpr(plan, ref, expression.operands.front());
        if (const auto column = boundScalarColumn(plan, operand); column && scalarType(operand))
          key.emplace(column->query, column->table, column->name, expression.value, 0);
      }
    }
    if (key) {
      const auto &columnName = std::get<2>(*key);
      c.charge(sizeof(PredicateKey) + 96 + columnName.size());
      if (!seen.insert(std::move(*key)).second) continue;
    }
    reduced.rexPredicates.push_back(ref);
  }
  return reduced.rexPredicates.size() == filter.rexPredicates.size() ? id : append(std::move(reduced));
}

RelId HepPlanner::removeWeakerIntegerBounds(RelId id, const RelNode &filter) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      !usesCoreSqlGrammar(plan.program.sourceExtension) || filter.kind != RelKind::Filter ||
      filter.rexPredicates.size() < 2 || filter.rexPredicates.size() > 4096) return id;
  using BindingAndDirection = std::tuple<QueryId, std::size_t, std::size_t, bool>;
  struct Bound {
    BindingAndDirection key;
    std::int64_t value;
    bool strict;
  };
  c.charge(filter.rexPredicates.size() * sizeof(std::optional<Bound>));
  std::vector<std::optional<Bound>> recognized(filter.rexPredicates.size());
  std::map<BindingAndDirection, Bound> strongest;
  for (std::size_t i = 0; i < filter.rexPredicates.size(); ++i) {
    c.stop();
    const auto ref = filter.rexPredicates[i];
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq != filter.query) continue;
    const auto comparison = transitiveComparison(ref);
    if (!comparison || comparison->operation == "=") continue;
    const auto &expression = modelQuery(plan, rq).expressions.at(re);
    const auto columnId = expression.operands.front() == comparison->literal
        ? expression.operands.back() : expression.operands.front();
    const auto bi = rexBindingInfo(plan, rexForChildExpr(plan, ref, columnId));
    if (!bi || bi->scope != filter.query) continue;
    const bool lower = comparison->operation.front() == '>';
    const Bound bound{{bi->scope, bi->table, bi->column, lower},
                      comparison->value, comparison->operation.size() == 1};
    recognized[i] = bound;
    auto [position, fresh] = strongest.try_emplace(bound.key, bound);
    if (fresh) {
      c.charge(sizeof(BindingAndDirection) + sizeof(Bound) + 4 * sizeof(void *));
      continue;
    }
    auto &previous = position->second;
    const bool tighterValue = lower ? bound.value > previous.value : bound.value < previous.value;
    if (tighterValue || (bound.value == previous.value && bound.strict && !previous.strict))
      previous = bound;
  }
  auto reduced = filter;
  reduced.rexPredicates.clear();
  for (std::size_t i = 0; i < filter.rexPredicates.size(); ++i) {
    c.stop();
    if (const auto &bound = recognized[i]) {
      const auto &best = strongest.at(bound->key);
      if (bound->value != best.value || bound->strict != best.strict) continue;
    }
    reduced.rexPredicates.push_back(filter.rexPredicates[i]);
  }
  return reduced.rexPredicates.size() == filter.rexPredicates.size() ? id : append(std::move(reduced));
}

RelId HepPlanner::narrowIntegerPointSets(RelId id, const RelNode &filter) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      !usesCoreSqlGrammar(plan.program.sourceExtension) || filter.kind != RelKind::Filter ||
      filter.rexPredicates.empty() || filter.rexPredicates.size() > 256) return id;
  const auto membership = [&](RexId ref) {
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq != filter.query) return false;
    const auto &expression = modelQuery(plan, rq).expressions.at(re);
    return expression.kind == ModelExprKind::In && expression.value == "IN" && !expression.query &&
        expression.operands.size() >= 3 && expression.operands.size() <= 33;
  };
  if (std::none_of(filter.rexPredicates.begin(), filter.rexPredicates.end(), membership)) return id;
  const auto &proof = properties(id);
  if (!proof.integerDomains || (proof.mayHaveEffects && !canSkipEmptyFilteredScan(filter))) return id;

  auto result = filter;
  auto &query = plan.program.queries.at(filter.query - 1);
  bool changed = false;
  for (auto &ref : result.rexPredicates) {
    c.stop();
    if (query.expressions.size() >= c.options.maxNodes) break;
    if (!membership(ref) || !totalPostgresIntegerSearch(plan, ref)) continue;
    const auto source = query.expressions.at(rexProvenance(plan, ref).second);
    const auto column = boundScalarColumn(plan, rexForChildExpr(plan, ref, source.operands.front()));
    if (!column) continue;
    const auto domain = std::find_if(proof.integerDomains->begin(), proof.integerDomains->end(),
        [&](const auto &entry) {
          return entry.column.query == column->query && entry.column.table == column->table &&
                 entry.column.name == column->name;
        });
    if (domain == proof.integerDomains->end()) continue;
    std::vector<ExprId> retained{source.operands.front()};
    std::set<std::int64_t> points;
    for (std::size_t i = 1; i < source.operands.size(); ++i) {
      const auto item = source.operands[i];
      const RexId itemRef = rexForChildExpr(plan, ref, item);
      if (rexIsNullLiteral(plan, itemRef)) {
        retained.push_back(item);
        continue;
      }
      const auto point = exactIntegerLiteral(plan, itemRef);
      if (!point) { retained.clear(); break; }
      const auto range = std::lower_bound(domain->ranges.begin(), domain->ranges.end(), *point,
          [](const auto &interval, auto value) { return interval.high < value; });
      if (range != domain->ranges.end() && range->low <= *point && points.insert(*point).second)
        retained.push_back(item);
    }
    // Keep NULL operands and every surrounding predicate. The domain is
    // an upper bound on rows that can pass this filter, not a replacement
    // for the predicates that established it.
    if (points.empty() || retained.empty() || retained.size() == source.operands.size()) continue;
    auto narrowed = source;
    narrowed.operands = std::move(retained);
    c.charge(sizeof(narrowed) + narrowed.value.size() + narrowed.operands.size() * sizeof(ExprId));
    const auto newExprId = static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(narrowed));
    ref = rexForModelExpr(plan, filter.query, newExprId);
    changed = true;
  }
  return changed ? append(std::move(result)) : id;
}

RexSimplifyContext HepPlanner::buildRexCtx(RelId relId) {
  RexSimplifyContext ctx;
  ctx.unknownAsFalse = true;
  ctx.dialect = {plan.program.sourceDialect, plan.program.sourceExtension};
  const auto &rel = plan.nodes.at(relId);
  const auto &props = properties(relId);
  ctx.nonNullInputs.resize(rel.outputs.size(), false);
  ctx.inputTypes.resize(rel.outputs.size(), compiler::TypeFamily::Unknown);
  for (std::size_t i = 0; i < rel.outputs.size(); ++i) {
    ctx.nonNullInputs[i] = std::any_of(props.nonNullColumns.begin(), props.nonNullColumns.end(),
        [&](const auto &known) { return same(known, rel.outputs[i]); });
    if (const auto t = outputType(relId, i))
      ctx.inputTypes[i] = plan.program.types.get(t).family;
  }
  RelId scanId = relId;
  for (int hops = 0; hops < 4 && plan.nodes.at(scanId).kind != RelKind::Scan &&
                     plan.nodes.at(scanId).inputs.size() == 1; ++hops)
    scanId = plan.nodes.at(scanId).inputs.front();
  const auto &baseRel = plan.nodes.at(scanId);
  if (baseRel.kind == RelKind::Scan && baseRel.table &&
      baseRel.query > 0 && baseRel.query <= plan.program.queries.size()) {
    const auto &q = modelQuery(plan, baseRel.query);
    if (*baseRel.table < q.tables.size() && q.tables[*baseRel.table].definition) {
      const auto &cols = q.tables[*baseRel.table].definition->columns;
      for (std::size_t i = 0; i < rel.outputs.size(); ++i) {
        for (const auto &col : cols) {
          if (col.name == rel.outputs[i].name) {
            if (col.nonNullKnown && relId == scanId)
              ctx.nonNullInputs[i] = true;
            if (ctx.inputTypes[i] == compiler::TypeFamily::Unknown) {
              if (col.sqlType && col.sqlType->family != compiler::TypeFamily::Unknown)
                ctx.inputTypes[i] = col.sqlType->family;
              else if (col.type == compiler::ValueType::Integer)
                ctx.inputTypes[i] = compiler::TypeFamily::Integer;
            }
            break;
          }
        }
      }
    }
  }
  return ctx;
}

RelId HepPlanner::applyRexSimplify(RelId id, const RelNode &n) {
  if (n.rexPredicates.size() > 128 || plan.rex.size() >= 32768)
    return id;
  if (postgresSemantics && n.query > 0 && n.query <= plan.program.queries.size() &&
      !compiler::postgresCatalogOperatorsFirst(modelQuery(plan, n.query).context))
    return id;

  // Inner/Cross Join & Calc/Project/Sort direct Rex simplification
  if ((n.kind == RelKind::Join || n.kind == RelKind::SemiJoin || n.kind == RelKind::AntiJoin) &&
      n.inputs.size() == 2 && !n.rexPredicates.empty() && n.join == compiler::JoinKind::Inner) {
    RexSimplifyContext joinCtx = buildRexCtx(n.inputs[0]);
    const RexSimplifyContext rCtx = buildRexCtx(n.inputs[1]);
    joinCtx.nonNullInputs.insert(joinCtx.nonNullInputs.end(), rCtx.nonNullInputs.begin(), rCtx.nonNullInputs.end());
    joinCtx.inputTypes.insert(joinCtx.inputTypes.end(), rCtx.inputTypes.begin(), rCtx.inputTypes.end());
    joinCtx.unknownAsFalse = true;
    const auto eqRes = deriveEquivalentPredicates(plan.rex, n.rexPredicates, joinCtx);
    if (eqRes.contradiction) {
      RelNode updated = n;
      RexNode fNode; fNode.kind = RexKind::Boolean; fNode.boolValue = false;
      updated.rexPredicates = {plan.rex.add(std::move(fNode))};
      return append(std::move(updated));
    }
    const auto alg = simplifyConjunctsAlgebra(plan.rex, n.rexPredicates, joinCtx);
    if (alg.changed && !alg.contradiction) {
      auto mapped = alg.conjuncts;
      for (RexId &cid : mapped) for (const RexId orig : n.rexPredicates) {
        if (!orig) continue;
        const auto &a = plan.rex.get(orig), &b = plan.rex.get(cid);
        const bool commuted = a.kind == RexKind::Binary && b.kind == RexKind::Binary && a.text == b.text &&
            (a.text == "=" || a.text == "<>" || a.text == "!=") && a.args.size() == 2 && b.args.size() == 2 &&
            plan.rex.structurallyEqual(a.args[0], b.args[1]) && plan.rex.structurallyEqual(a.args[1], b.args[0]);
        if (plan.rex.sameShapeIgnoringMeta(orig, cid) || commuted) { cid = orig; break; }
      }
      if (mapped == n.rexPredicates) return applyRexJoinEquivalencePushdown(id, n);
      RelNode updated = n; updated.rexPredicates = std::move(mapped);
      const RelId sid = append(std::move(updated)); return applyRexJoinEquivalencePushdown(sid, plan.nodes.at(sid));
    }
    return applyRexJoinEquivalencePushdown(id, n);
  }
  if ((n.kind == RelKind::Calc || n.kind == RelKind::Project || n.kind == RelKind::Sort) &&
      n.inputs.size() == 1 && !n.rexKeys.empty() && n.rexPredicates.empty()) {
    const RexSimplifyContext keyCtx = buildRexCtx(n.inputs.front());
    std::vector<RexId> newKeys;
    newKeys.reserve(n.rexKeys.size());
    bool keyChanged = false;
    for (const RexId rk : n.rexKeys) {
      const bool keepPgCast = postgresSemantics && rexExprKind(plan, rk) == compiler::ModelExprKind::Cast;
      const RexId sk = keepPgCast ? rk : simplifyCastAlgebra(plan.rex, plan.rex.simplify(rk, keyCtx), keyCtx);
      const bool eq = !sk || sk == rk || plan.rex.structurallyEqual(sk, rk);
      if (!eq) keyChanged = true; newKeys.push_back(eq ? rk : sk);
    }
    if (!keyChanged) return id;
    RelNode updated = n; updated.rexKeys = std::move(newKeys); return append(std::move(updated));
  }

  if (n.kind != RelKind::Filter || n.inputs.size() != 1 || n.rexPredicates.empty())
    return id;
  const RelId inputId = n.inputs.front();
  const auto &child = plan.nodes.at(inputId);

  // Sub-pass A: Filter-Project computed expression inlining pushdown (with optional Subquery wrapper).
  if (c.options.filterPushdown && columns(n.outputs, child.outputs)) {
    const bool hasWrapper = child.kind == RelKind::Subquery && !child.scalar &&
                            !child.correlated && !child.materialized &&
                            child.inputs.size() == 1 && child.query == n.query && child.table;
    if (child.kind == RelKind::Project || hasWrapper) {
      const RelId projectId = hasWrapper ? child.inputs.front() : inputId;
      const auto &project = plan.nodes.at(projectId);
      if (project.kind == RelKind::Project && project.inputs.size() == 1 &&
          !project.rexKeys.empty() && project.rexKeys.size() == project.outputs.size() &&
          project.outputs.size() == child.outputs.size() &&
          !properties(project.inputs.front()).mayHaveEffects) {
        const RelId grandId = project.inputs.front();
        const auto &grandChild = plan.nodes.at(grandId);
        if (grandChild.kind == RelKind::Scan || grandChild.kind == RelKind::Filter ||
            grandChild.kind == RelKind::Project) {
          const auto &filterTerms = n.rexPredicates;
          const bool allPureRex = !filterTerms.empty() &&
              std::all_of(filterTerms.begin(), filterTerms.end(), [&](RexId t) {
                return t != 0 && !plan.rex.containsModelRef(t);
              });
          auto isSafeInlineRex = [&](auto &self, RexId rx, std::size_t d) -> bool {
            if (rx == 0 || rx >= plan.rex.nodes.size() || d > 24)
              return false;
            const auto &rn = plan.rex.get(rx);
            if (rn.kind == RexKind::ModelRef || rn.kind == RexKind::Call)
              return false;
            if (rn.kind == RexKind::Binary && rn.text == "/")
              return false;
            for (const RexId a : rn.args) {
              if (!self(self, a, d + 1))
                return false;
            }
            return true;
          };
          if (allPureRex) {
            std::vector<RexId> projRex;
            projRex.reserve(project.rexKeys.size());
            bool projOk = true;
            for (const RexId key : project.rexKeys) {
              const auto [kq, ke] = rexProvenance(plan, key);
              const RexId r = rexIsSelfContained(plan, key)
                  ? key : rexLowerModelExpr(plan, kq, ke, grandChild.outputs);
              if (!r || !isSafeInlineRex(isSafeInlineRex, r, 0) || plan.rex.nodeCount(r) > 32) {
                projOk = false;
                break;
              }
              projRex.push_back(r);
            }
            if (projOk) {
              bool hasComputedExpr = false;
              for (const RexId pr : projRex) {
                if (plan.rex.get(pr).kind != RexKind::InputRef) {
                  hasComputedExpr = true;
                  break;
                }
              }
              if (hasComputedExpr) {
                const RexId filterRoot = [&] {
                  if (filterTerms.size() == 1)
                    return filterTerms.front();
                  RexNode conj;
                  conj.kind = RexKind::And;
                  conj.args = filterTerms;
                  conj.origin = n.origin;
                  return plan.rex.add(std::move(conj));
                }();
                const RexId inlined = plan.rex.substituteInputs(filterRoot, projRex, /*skipNullTests=*/false);
                const RexSimplifyContext grandCtx = buildRexCtx(grandId);
                const RexId simplified = plan.rex.simplify(inlined, grandCtx);
                if (simplified && plan.rex.nodeCount(simplified) <= 64) {
                  const auto &sn = plan.rex.get(simplified);
                  std::vector<RexId> pushedConjuncts;
                  if (sn.kind == RexKind::Boolean || sn.kind == RexKind::Null)
                    pushedConjuncts.push_back(simplified);
                  else
                    plan.rex.collectConjuncts(simplified, pushedConjuncts);
                  if (!pushedConjuncts.empty()) {
                    RelNode pushedFilter;
                    pushedFilter.kind = RelKind::Filter;
                    pushedFilter.query = grandChild.query;
                    pushedFilter.origin = n.origin;
                    pushedFilter.inputs = {grandId};
                    pushedFilter.outputs = grandChild.outputs;
                    pushedFilter.rexPredicates = std::move(pushedConjuncts);
                    const RelId pushedFilterId = append(std::move(pushedFilter));
                    RelNode newProject = project;
                    newProject.inputs = {pushedFilterId};
                    const RelId newProjectId = append(std::move(newProject));
                    if (!hasWrapper)
                      return newProjectId;
                    RelNode newWrapper = child;
                    newWrapper.inputs = {newProjectId};
                    return append(std::move(newWrapper));
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  // Sub-pass B: In-place Filter rexPredicates unified algebraic simplification.
  const auto &origTerms = n.rexPredicates;
  if (origTerms.empty())
    return id;
  const bool hasOpaqueTerm = std::any_of(origTerms.begin(), origTerms.end(), [&](RexId t) {
    return !t || plan.rex.containsModelRef(t);
  });
  const RexSimplifyContext rexCtx = buildRexCtx(inputId);
  const auto eqRes = deriveEquivalentPredicates(plan.rex, origTerms, rexCtx);
  if (eqRes.contradiction && !hasOpaqueTerm) {
    RelNode updated = n;
    RexNode fNode; fNode.kind = RexKind::Boolean; fNode.boolValue = false;
    updated.rexPredicates = {plan.rex.add(std::move(fNode))};
    return append(std::move(updated));
  }
  const auto alg = simplifyConjunctsAlgebra(plan.rex, origTerms, rexCtx);
  if (alg.contradiction && hasOpaqueTerm)
    return id;
  std::vector<RexId> newConjuncts = alg.conjuncts;
  if (newConjuncts.empty())
    return id;
  std::vector<RexId> currentConjuncts;
  for (const RexId t : n.rexPredicates)
    plan.rex.collectConjuncts(t, currentConjuncts);
  for (RexId &cId : newConjuncts) {
    for (const RexId orig : currentConjuncts) {
      if (orig && plan.rex.sameShapeIgnoringMeta(orig, cId)) { cId = orig; break; }
    }
  }
  if (currentConjuncts.size() == newConjuncts.size()) {
    bool identical = true;
    for (std::size_t i = 0; i < currentConjuncts.size(); ++i) {
      if (!plan.rex.sameShapeIgnoringMeta(currentConjuncts[i], newConjuncts[i])) {
        identical = false;
        break;
      }
    }
    if (identical)
      return id;
  }
  RelNode updated = n;
  updated.rexPredicates = std::move(newConjuncts);
  return append(std::move(updated));
}

RelId HepPlanner::applyDeclarativeRule(RelId id, std::string_view ruleName) {
  c.stop();
  RelRuleContext ctx{plan, [this](RelNode node) { return append(std::move(node)); }, c.options.maxNodes};
  const auto &reg = sharedDeclarativeRelRules();
  return ruleName.empty() ? reg.applyNode(ctx, id) : reg.applyNamedRule(ctx, id, ruleName);
}

RelId HepPlanner::rule(RelId id,HepRule rule) {
  const auto n=plan.nodes.at(id);
  if (rule == HepRule::DeclarativeRules)
    return applyDeclarativeRule(id, {});
  if (rule == HepRule::RexSimplify)
    return applyRexSimplify(id, n);
  if (rule == HepRule::DecorrelateExists)
    return decorrelateExists(id, n);
  if (rule == HepRule::DecorrelateOrSubquery)
    return decorrelateOrSubquery(id, n);
  if (rule == HepRule::UnnestDependentJoin)
    return unnestDependentJoin(id, n);
  if (rule == HepRule::UnnestScalarProjection)
    return unnestScalarProjection(id, n);
  if (rule == HepRule::RewriteInSubquery)
    return rewriteInSubquery(id, n);
  if (rule == HepRule::MarkToSemiOrAntiJoin) {
    if (const RelId res = rewriteInSubquery(id, n, true); res != id) return res;
    const bool allPure = std::all_of(n.rexPredicates.begin(), n.rexPredicates.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
    return allPure ? applyDeclarativeRule(id, "DeclarativeMarkJoinToSemiOrAnti") : id;
  }
  if (rule == HepRule::RemoveUnusedOuterJoin)
    return removeUnusedOuterJoin(id, n);
  if (rule == HepRule::AggregateRemove)
    return removeSingletonAggregate(id, n);
  if (rule == HepRule::AggregateJoinRemove)
    return removeAggregateJoin(id,n);
  if (rule == HepRule::AggregateCaseToFilter)
    return filterCaseAggregates(id,n);
  if (rule == HepRule::AggregateReduceFunctionsOnGroupKeys)
    return reduceGroupKeyExtrema(id,n);
  if (rule == HepRule::AggregateFilterToFilteredAggregate)
    return moveGlobalAggregateFilter(id,n);
  if (rule == HepRule::AggregateExtractProject)
    return trimUnaryInput(id,n,RelKind::Aggregate);
  if (rule == HepRule::AggregateProjectMerge)
    return mergeAggregateProject(id,n);
  if (rule == HepRule::AggregateExpandDistinct)
    return expandDistinctAggregates(id,n);
  if (rule == HepRule::ProjectAggregateMerge)
    return pruneAggregateOutputs(id,n);
  if (rule==HepRule::AggregateJoinTranspose)
    return preaggregateJoinInput(id,n);
  if (rule == HepRule::ProjectJoinJoinRemove || rule==HepRule::AggregateJoinJoinRemove)
    return removeChainedOuterInput(id,n,rule==HepRule::AggregateJoinJoinRemove);
  if (rule==HepRule::ProjectOverSumToSum0)
    return markNonNullWindowSums(id,n);
  if (rule == HepRule::AggregateMerge)
    return mergeExtremumAggregates(id,n);
  if (rule == HepRule::AggregateUnionTranspose)
    return pushAggregateIntoUnion(id,n);
  if (rule == HepRule::AggregateGroupingSetsToUnion)
    return splitGroupingSets(id,n);
  if (rule == HepRule::JoinDeriveNotNull)
    return deriveJoinNullFilters(id, n);
  if (rule == HepRule::JoinPushTransitivePredicates)
    return pushTransitiveJoinPredicates(id, n);
  if (rule == HepRule::ValuesReduce)
    return reduceValues(id, n);
  if (rule == HepRule::ProjectMerge) {
    if (const RelId res = mergeDirectProjections(id, n); res != id) return res;
    const bool allPure = std::all_of(n.rexKeys.begin(), n.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
    return allPure ? applyDeclarativeRule(id, "DeclarativeProjectMergeRex") : id;
  }
  if (rule == HepRule::AggregateProjectPullUpConstants)
    return pullUpConstantGroupKeys(id,n);
  if (rule == HepRule::ProjectJoinTranspose)
    return trimJoinInputs(id,n);
  if (rule == HepRule::ProjectFilterTranspose)
    return trimUnaryInput(id,n,RelKind::Filter);
  if (rule == HepRule::ProjectWindowTranspose)
    return trimUnaryInput(id,n,RelKind::Window);
  if (rule == HepRule::ProjectCorrelateTranspose)
    return trimCorrelateInputs(id,n);
  if (rule == HepRule::AggregateReduceFunctions)
    return reduceBigintAverage(id,n);
  if (rule == HepRule::ProjectSetOpTranspose)
    return pushProjectionIntoUnion(id,n);
  if (rule == HepRule::UnionPullUpConstants)
    return pullUpUnionConstants(id,n);
  if (rule == HepRule::SetOpToFilter)
    return mergeSetFilters(id,n);
  if (rule==HepRule::CalcRemove) {
    if (isIdentityCalc(plan, n)) return n.inputs.front();
    const bool allPure = std::all_of(n.rexPredicates.begin(), n.rexPredicates.end(), [&](RexId r){ return !rexHasProvenance(plan, r); }) &&
                         std::all_of(n.rexKeys.begin(), n.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
    return allPure ? applyDeclarativeRule(id, "DeclarativeCalcRemoveIdentity") : id;
  }
  if (rule==HepRule::CalcMerge) {
    const auto upper=asScalarCalc(c,n);
    if (!upper) return id;
    const auto lower=asScalarCalc(c,plan.nodes.at(upper->inputs.front()));
    if (!lower) return id;
    auto merged=mergeScalarCalcs(c,*upper,*lower);
    return merged?append(std::move(*merged)):id;
  }
  if (rule==HepRule::CalcSplit) {
    if (n.kind!=RelKind::Calc || !asScalarCalc(c,n)) return id;
    auto source=n.inputs.front();
    if (!n.rexPredicates.empty()) {
      RelNode filter;
      filter.kind=RelKind::Filter;
      filter.query=n.query;
      filter.origin=n.origin;
      filter.inputs={source};
      filter.outputs=plan.nodes.at(source).outputs;
      filter.rexPredicates=n.rexPredicates;
      source=append(std::move(filter));
    }
    if (n.rexKeys.empty()) return source;
    auto projected=n;
    projected.kind=RelKind::Project;
    projected.inputs={source};
    projected.rexPredicates.clear();
    return append(std::move(projected));
  }
  // Empty results preserve this operator's output identity, including aliases
  // and set/outer-join output names. Never return an input with a different
  // row shape. Hard metadata, not estimated row counts, proves emptiness.
  if(rule==HepRule::PruneEmpty) {
    switch(n.kind) {
    case RelKind::Filter:case RelKind::Project:case RelKind::Sort:
    case RelKind::Limit:case RelKind::Window:case RelKind::Aggregate:
    case RelKind::Join:case RelKind::SetOperation:break;
    default:return id;
    }
    const auto expected=(n.kind==RelKind::Join || n.kind==RelKind::SetOperation)?2u:1u;
    if(n.inputs.size()!=expected)return id; // dependent subqueries remain barriers
    const auto &props=properties(id);
    if(props.mayHaveEffects && (props.rows.maximum != 0 || !canSkipEmptyFilteredScan(n))) return id;
    if(props.rows.maximum != 0) return pruneSetInput(id, n);
    RelNode empty;empty.kind=RelKind::Values;empty.query=n.query;empty.origin=n.origin;
    empty.outputs=n.outputs;empty.valueCount=0;
    preserveValuesTypes(id,empty);
    return append(std::move(empty));
  }
  if(n.inputs.size()!=1)return id;
  const auto input=n.inputs[0];const auto child=plan.nodes.at(input);
  if(!columns(n.outputs,child.outputs))return id;
  switch(rule) {
  case HepRule::PruneEmpty:case HepRule::RexSimplify:case HepRule::DeclarativeRules:case HepRule::DecorrelateExists:case HepRule::DecorrelateOrSubquery:case HepRule::UnnestDependentJoin:case HepRule::UnnestScalarProjection:case HepRule::RemoveUnusedOuterJoin:
  case HepRule::RewriteInSubquery:case HepRule::MarkToSemiOrAntiJoin:
  case HepRule::AggregateRemove:case HepRule::AggregateJoinRemove:
  case HepRule::JoinDeriveNotNull:case HepRule::JoinPushTransitivePredicates:
  case HepRule::AggregateCaseToFilter:case HepRule::AggregateMerge:case HepRule::ValuesReduce:
  case HepRule::AggregateReduceFunctionsOnGroupKeys:case HepRule::AggregateExtractProject:
  case HepRule::AggregateFilterToFilteredAggregate:
  case HepRule::AggregateProjectMerge:case HepRule::AggregateExpandDistinct:
  case HepRule::ProjectAggregateMerge:
  case HepRule::AggregateJoinTranspose:
  case HepRule::ProjectJoinJoinRemove:case HepRule::AggregateJoinJoinRemove:case HepRule::ProjectOverSumToSum0:
  case HepRule::AggregateUnionTranspose:case HepRule::ProjectMerge:
  case HepRule::AggregateGroupingSetsToUnion:case HepRule::AggregateProjectPullUpConstants:
  case HepRule::ProjectJoinTranspose:case HepRule::ProjectFilterTranspose:
  case HepRule::ProjectWindowTranspose:case HepRule::ProjectCorrelateTranspose:
  case HepRule::AggregateReduceFunctions:
  case HepRule::ProjectSetOpTranspose:case HepRule::UnionPullUpConstants:
  case HepRule::SetOpToFilter:case HepRule::CalcMerge:case HepRule::CalcSplit:case HepRule::CalcRemove:
  case HepRule::Count:
    break; // handled before unary / output-shape restrictions
  case HepRule::SimplifyOuterJoin:
    return simplifyOuterJoin(id, n, child);
  case HepRule::FilterAggregateTranspose:
    return pushAggregateFilter(id, n, child);
  case HepRule::FilterCorrelate:
    return pushCorrelateFilter(id, n, child);
  case HepRule::FilterUnpivotTranspose:
    return pushUnpivotFilter(id,n,child);
  case HepRule::FilterSetOpTranspose:
    return pushSetFilter(id, n, child);
  case HepRule::FilterProjectTranspose:
    return pushProjectionFilter(id, n, child);
  case HepRule::FilterSortTranspose:
    return pushProjectionFilter(id, n, child, ProjectionFilterPath::Sort);
  case HepRule::FilterWindowTranspose:
    return pushProjectionFilter(id,n,child,ProjectionFilterPath::Window);
  case HepRule::SortUnionTranspose:
    return pushUnionTopN(id, n, child);
  case HepRule::SortJoinTranspose:
    return pushOuterJoinTopN(id, n, child);
  case HepRule::FilterNullability: {
    if(n.kind!=RelKind::Filter || n.rexPredicates.empty())break;
    if(n.rexPredicates.size()>4096)throw HepLimit{};
    c.charge(n.rexPredicates.size()*sizeof(RexId));
    const auto &props=properties(input);
    bool impossible = false, contradictory = false, pureNullTests = true;
    std::map<Binding, bool> tests;
    auto reduced = n;
    reduced.rexPredicates.clear();
    for(auto ref:n.rexPredicates) {
      c.stop();
      const auto test = scalarNullTest(plan, ref);
      if (!test) {pureNullTests=false;reduced.rexPredicates.push_back(ref);continue;}
      const auto value = test->argument;
      const auto identity=columnIdentity(value);const auto col=resolveColumn(plan,value);
      if(!identity || !col || (optimizerDialectPolicy(plan.program.sourceProfile()).requiresScalarNullTestType && !scalarType(value))) {pureNullTests=false;reduced.rexPredicates.push_back(ref);continue;}
      const bool testsNull = test->testsNull;
      if (test->alwaysNull) {
        if (testsNull) continue;
        // Retain the predicate unless the whole filtered scan can be
        // skipped, including its row policies and every other conjunct.
        contradictory = true;
        reduced.rexPredicates.push_back(ref);
        continue;
      }
      if (rexBelongsToQuery(plan, ref, n.query) && std::get<0>(*identity) == n.query && scalarType(value)) {
        const auto [known, inserted] = tests.try_emplace(*identity, testsNull);
        if (inserted) c.charge(sizeof(Binding) + 64);
        else if (known->second != testsNull) contradictory = true;
      }
      const bool nonNull=std::any_of(props.nonNullColumns.begin(),props.nonNullColumns.end(),[&](const auto &known){return same(known,*col);});
      if(nonNull && !testsNull)continue;
      if(nonNull)impossible=true;
      reduced.rexPredicates.push_back(ref);
    }
    const bool provenContradiction = contradictory && pureNullTests && canSkipEmptyFilteredScan(n);
    if((impossible || provenContradiction) && pureNullTests && !props.mayHaveEffects &&
       (child.kind==RelKind::Scan || child.kind==RelKind::Values)) {
      RelNode empty;empty.kind=RelKind::Values;empty.query=n.query;empty.origin=n.origin;empty.outputs=n.outputs;empty.valueCount=0;
      preserveValuesTypes(id,empty);
      return append(std::move(empty));
    }
    if(reduced.rexPredicates.empty())return input;
    if(reduced.rexPredicates.size()!=n.rexPredicates.size())return append(std::move(reduced));
    break;
  }
  case HepRule::FilterMerge:
    if(c.options.filterPushdown && n.kind==RelKind::Filter && child.kind==RelKind::Filter && child.inputs.size()==1) {
      if (n.rexPredicates.empty() && child.rexPredicates.empty()) return id;
      bool allMovable = true;
      for(auto ref:n.rexPredicates) if(!movableExpression(c,ref)) { allMovable = false; break; }
      for(auto ref:child.rexPredicates) if(!movableExpression(c,ref)) { allMovable = false; break; }
      if (allMovable) {
        auto merged=n;merged.inputs=child.inputs;merged.rexPredicates=child.rexPredicates;
        merged.rexPredicates.insert(merged.rexPredicates.end(),n.rexPredicates.begin(),n.rexPredicates.end());
        if(merged.rexPredicates.size()>4096)throw HepLimit{};
        return append(std::move(merged));
      }
      const bool allPure = std::all_of(n.rexPredicates.begin(), n.rexPredicates.end(), [&](RexId r){ return !rexHasProvenance(plan, r); }) &&
                           std::all_of(child.rexPredicates.begin(), child.rexPredicates.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
      if (allPure) return applyDeclarativeRule(id, "DeclarativeFilterMerge");
      return id;
    }
    break;
  case HepRule::FilterDuplicatePredicates: {
    if (const RelId res = removeDuplicatePredicates(id, n); res != id) return res;
    const bool allPure = std::all_of(n.rexPredicates.begin(), n.rexPredicates.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
    return allPure ? applyDeclarativeRule(id, "DeclarativeFilterDeduplicate") : id;
  }
  case HepRule::FilterIntegerBounds:
    return removeWeakerIntegerBounds(id, n);
  case HepRule::FilterIntegerPointSets:
    return narrowIntegerPointSets(id, n);
  case HepRule::ProjectRemove:
    if(n.kind==RelKind::Project && !n.rexKeys.empty()) {
      if(n.rexKeys.size()==1) {
        if(rexExprFlags(plan,n.rexKeys[0]).hasModel && rexExprKind(plan,n.rexKeys[0])==compiler::ModelExprKind::Star)
          return rexExprName(plan,n.rexKeys[0]).empty() || !child.outputs.empty()?input:id;
      }
      if(n.rexKeys.size()!=child.outputs.size())break;
      bool allMatched = true;
      for(std::size_t i=0;i<n.rexKeys.size();++i) {
        const auto fl=rexExprFlags(plan,n.rexKeys[i]);
        if(!fl.hasModel || rexExprKind(plan,n.rexKeys[i])!=compiler::ModelExprKind::Name || fl.localSymbol){allMatched=false;break;}
        auto col=resolveColumn(plan,n.rexKeys[i]);if(!col || !same(*col,child.outputs[i])){allMatched=false;break;}
      }
      if (allMatched) return input;
      const bool allPure = std::all_of(n.rexKeys.begin(), n.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
      return allPure ? applyDeclarativeRule(id, "DeclarativeProjectRemoveIdentity") : id;
    }
    break;
  case HepRule::SortRemove:
    if(n.kind==RelKind::Sort && child.kind==RelKind::Sort && child.inputs.size()==1) {
      if(rexRefsEqual(plan,n.rexKeys,child.rexKeys) && n.descending==child.descending && n.nullOrdering==child.nullOrdering && pureSortKeys(n))
        return input;
      const bool allPure = std::all_of(n.rexKeys.begin(), n.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); }) &&
                           std::all_of(child.rexKeys.begin(), child.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
      return allPure ? applyDeclarativeRule(id, "DeclarativeSortRemoveRedundant") : id;
    }
    break;
  case HepRule::SortLimitRemove: {
    if(n.kind!=RelKind::Sort && n.kind!=RelKind::Limit)break;
    const auto &props=properties(input);
    if(!props.rows.maximum || props.mayHaveEffects)break;
    if(n.kind==RelKind::Sort) {
      if(*props.rows.maximum<=1 && pureSortKeys(n))return input;
    } else if(literalLimit(n) && n.rowLimit && *n.rowLimit>0 && *n.rowOffset==0 &&
              *props.rows.maximum<=static_cast<std::uint64_t>(*n.rowLimit))return input;
    break;
  }
  case HepRule::SortDuplicateKeys: {
    if(n.kind!=RelKind::Sort || n.rexKeys.size()<2 || n.descending.size()!=n.rexKeys.size() || n.nullOrdering.size()!=n.rexKeys.size())break;
    if(n.rexKeys.size()>4096)throw HepLimit{};
    c.charge(n.rexKeys.size()*(sizeof(Binding)+96+sizeof(RexId)+sizeof(std::string)));
    std::set<Binding> seen;auto reduced=n;
    reduced.rexKeys.clear();reduced.descending.clear();reduced.nullOrdering.clear();
    for(std::size_t i=0;i<n.rexKeys.size();++i) {
      c.stop();auto identity=columnIdentity(n.rexKeys[i]);
      if(identity && !seen.insert(*identity).second)continue;
      reduced.rexKeys.push_back(n.rexKeys[i]);reduced.descending.push_back(n.descending[i]);reduced.nullOrdering.push_back(n.nullOrdering[i]);
    }
    if(reduced.rexKeys.size()!=n.rexKeys.size())return append(std::move(reduced));
    const bool allPure = std::all_of(n.rexKeys.begin(), n.rexKeys.end(), [&](RexId r){ return !rexHasProvenance(plan, r); });
    return allPure ? applyDeclarativeRule(id, "DeclarativeSortDeduplicateKeys") : id;
  }
  case HepRule::SortConstantKeys:
    return removeConstantSortKeys(id, n);
  case HepRule::AggregateDuplicateKeys:
    return removeDependentGroupKeys(id, n, child);
  case HepRule::LimitMerge:
    if(n.kind==RelKind::Limit && child.kind==RelKind::Limit && child.inputs.size()==1 && literalLimit(n) && literalLimit(child) &&
        !properties(child.inputs[0]).mayHaveEffects) {
      auto merged=n;
      const double offset=*n.rowOffset+*child.rowOffset;
      if(offset>9007199254740991.)return id;
      merged.inputs=child.inputs;merged.rowOffset=offset;
      if(child.rowLimit) {
        auto remaining=std::max(0.,*child.rowLimit-*n.rowOffset);
        merged.rowLimit=n.rowLimit?std::min(*n.rowLimit,remaining):remaining;
      }
      // Both offsets/limits are now represented by relational literals. Old
      // source expression IDs are retained only on the original DAG.
      merged.rexKeys.clear();return append(std::move(merged));
    }
    if (n.kind==RelKind::Limit && child.kind==RelKind::Limit && child.inputs.size()==1 &&
        !properties(child.inputs[0]).mayHaveEffects)
      return applyDeclarativeRule(id, "DeclarativeLimitMerge");
    break;
  case HepRule::DistinctRemove:
    if(n.kind==RelKind::Aggregate && n.distinct) {
      const auto &props=properties(input);
      if(props.rows.maximum && *props.rows.maximum<=1)return input;
      for(const auto &key:props.uniqueKeys)
        if(!key.empty() && std::all_of(key.begin(),key.end(),[&](const auto &col){return std::any_of(child.outputs.begin(),child.outputs.end(),[&](const auto &out){return same(out,col);});}))return input;
    }
    break;
  }
  return id;
}

RelId HepPlanner::apply(RelId id,const std::vector<HepRule> &rules) {
  for(auto selected:rules) {
    c.stop();
    if(c.result.heuristicMatches>=c.options.heuristic.maxMatches)throw HepLimit{};
    ++c.result.heuristicMatches;
    auto after=rule(id,selected);
    if(after!=id) {
      c.charge(sizeof(RuleEvent)+192);
      std::string reason="有界 Hep 程序：满足形状、稳定输出与规则前提；未改写原 SQL";
      if(selected==HepRule::PruneEmpty) {
        const auto kind=plan.nodes.at(after).kind;
        reason=kind==RelKind::Rename || kind==RelKind::Aggregate
            ? "集合分支硬行数上界为零，删除该分支，按位置保留输出列和原集合的重复行语义"
            : "硬行数上界为零且完整关系没有已知求值影响，保留原输出身份。空输入上的全局聚合仍可能返回行";
      }
      if(selected==HepRule::FilterNullability)
        reason="使用同一标量列绑定上的互斥 NULL 测试，或已验证的非空约束、主键和输入谓词。保留其他求值条件";
      if(selected==HepRule::FilterDuplicatePredicates)reason="同一列绑定上的整数比较或标量 NULL 测试重复出现。保留首次求值、三值逻辑和其他条件";
      if(selected==HepRule::FilterIntegerBounds)reason="同一整数列的同向范围条件只需保留最严格的边界。保留 NULL 语义和其他谓词";
      if(selected==HepRule::FilterIntegerPointSets)reason="根据整数列的可能取值范围缩小 IN 候选，保留 NULL 项以及建立范围的所有筛选条件";
      if(selected==HepRule::SimplifyOuterJoin)reason="筛选条件在补 NULL 的未匹配行上无法为 TRUE，缩小外连接保留的范围。保留原 ON 和 WHERE 条件";
      if(selected==HepRule::SortLimitRemove)reason="硬行数上界证明排序 / 正整数 LIMIT 冗余；输入和排序键没有已知求值影响，非零 OFFSET 保留；统计估计不作证明";
      if(selected==HepRule::SortConstantKeys)reason="排序键由字面量、精确整数等值或 IS NULL 固定。保留其他排序键的方向与 NULL 顺序，WITH TIES 全为常量时保留一个键";
      if(selected==HepRule::SortDuplicateKeys)reason="重复排序键解析到相同作用域 / 表 / 列绑定；保留首次出现的方向和 NULL 顺序，不合并函数或未知列";
      if(selected==HepRule::AggregateDuplicateKeys)reason="分组保留完整、已验证且非空的唯一键，去掉下游未引用的依赖列。保留输出身份和分组集合语义";
      if(selected==HepRule::AggregateRemove)reason="完整非空唯一键证明每组最多一行。用同类型列值、计数或加宽转换替代受支持的聚合";
      if(selected==HepRule::AggregateJoinRemove)reason="保留侧行都存在，另一侧只能增加重复。仅引用保留侧的去重、极值和已验证 DISTINCT 聚合可以消除匹配侧";
      if(selected==HepRule::AggregateCaseToFilter)reason="单分支 CASE 的其余输入为 NULL，原生聚合会忽略。保留比较逻辑、结果类型和空组语义，把条件放入各自的 FILTER";
      if(selected==HepRule::AggregateReduceFunctionsOnGroupKeys)reason="同一普通分组内的键值相同。直接读取定宽整数分组键代替同类型 MIN 或 MAX，保留 NULL 分组";
      if(selected==HepRule::AggregateFilterToFilteredAggregate)reason="全局聚合的输入条件可放进每个原生聚合的 FILTER。条件为未知的行不参与聚合，空输入仍返回一行";
      if(selected==HepRule::AggregateExtractProject)reason="先选择分组、分组集合和聚合输出实际引用的字段，保留输出位置、类型与聚合参数";
      if(selected==HepRule::AggregateProjectMerge)reason="按派生表输出位置把分组键和原生聚合参数绑定回输入字段，保留底层过滤、列名和类型";
      if(selected==HepRule::AggregateExpandDistinct)reason="先按分组键和同一个 DISTINCT 参数去重，再运行保留类型的普通聚合。空全局组、NULL 和输出别名保持不变";
      if(selected==HepRule::ProjectAggregateMerge)reason="省去外层投影未引用且可安全舍弃的派生聚合字段，保留分组和引用列的原绑定";
      if(selected==HepRule::AggregateJoinTranspose)reason="先按左侧连接键和相关分组键计算整数极值，再连接并做同种极值聚合。保留 NULL 和空全局组";
      if(selected==HepRule::ProjectJoinJoinRemove || selected==HepRule::AggregateJoinJoinRemove)
        reason="中间左连接的匹配键唯一，后续条件和结果都未使用该输入，可以移除这一层而保持整行重数";
      if(selected==HepRule::ProjectOverSumToSum0)reason="每个窗口帧都保留当前行，且整数求和参数已验证非空。运行时可省去每帧的非空计数";
      if(selected==HepRule::AggregateMerge)reason="外层分组键是内层分组键的子集，已验证的同类型 MIN/MIN 与 MAX/MAX 可只聚合一次，保留 NULL 和全局空组";
      if(selected==HepRule::AggregateUnionTranspose)reason="在 UNION ALL 分支先计算极值、计数及精确数值状态。匹配精度和小数位的 NUMERIC 可计算极值；FILTER 保留在原聚合中，AVG 共享同条件的 SUM 和非空 COUNT";
      if(selected==HepRule::AggregateProjectPullUpConstants)reason="已验证的筛选让部分整数分组键保持同值。聚合仅使用变化的键，投影恢复原类型的常量，至少保留一个分组键以维护空输入语义";
      if(selected==HepRule::AggregateGroupingSetsToUnion)reason="各分组集合独立聚合后用 UNION ALL 合并。缺席的键补入同类型 NULL，按分支计算 GROUPING，保留重复集合和空输入上的总计";
      if(selected==HepRule::ValuesReduce)reason="在已知类型的字面量 VALUES 行上预先计算整数/布尔过滤，或按列位置完成直接投影。保留列名、重复行和三值逻辑";
      if(selected==HepRule::ProjectMerge)reason="按位置合并派生表的直接列投影。保留结果列名、顺序、类型与底层过滤，避免重复读取和投影无用字段";
      if(selected==HepRule::JoinDeriveNotNull)reason="已验证的整数等值键在 NULL 时无法匹配。仅过滤两侧内连接输入或外连接的可补 NULL 输入";
      if(selected==HepRule::JoinPushTransitivePredicates)reason="整数等值键匹配时值相同。在对应输入提前应用已验证的范围条件，同时保留原条件、重复行和外连接补 NULL 语义";
      if(selected==HepRule::SimplifyOuterJoin)reason="按 SQL 三值逻辑验证，某侧补 NULL 后 WHERE 不可能为 TRUE，可收紧连接类型并保留原过滤条件";
      if(selected==HepRule::DecorrelateExists)reason="EXISTS / NOT EXISTS 只依赖是否有同类型整数等值匹配；保留左侧重复行，右侧重复不放大结果，NULL 不构成匹配";
      if(selected==HepRule::DecorrelateOrSubquery)reason="OR 分支中的 EXISTS / IN 改写为保留全部左行并产出布尔标记列的 MarkJoin（IN 保持三值逻辑 NULL 语义）";
      if(selected==HepRule::UnnestDependentJoin)reason="将相关标量聚合子查询或 LATERAL 依赖连接去相关化为普通等值连接与分组聚合";
      if(selected==HepRule::UnnestScalarProjection)reason="SELECT 投影中的相关标量聚合子查询改写为 LEFT JOIN 分组聚合，COUNT 空组自动补 0 避免 COUNT-bug";
      if(selected==HepRule::RewriteInSubquery)reason="WHERE IN 保留找到等值匹配的行；NOT IN 保留空集与 NULL 的三值逻辑";
      if(selected==HepRule::MarkToSemiOrAntiJoin)reason="IS TRUE 仅接受存在等值匹配的行。IS NOT TRUE 同时接受 FALSE 与 UNKNOWN，因此可用普通反连接";
      if(selected==HepRule::RemoveUnusedOuterJoin)reason="投影只引用保留侧，另一侧的完整唯一键证明每行至多匹配一次；外连接仍保留未匹配行，基线保持原连接";
      if(selected==HepRule::FilterAggregateTranspose)reason="HAVING 只检查有明确绑定的分组列，先过滤输入可减少聚合行。全局聚合与分组集合保留原计划";
      if(selected==HepRule::FilterCorrelate)reason="将已验证且只依赖左行的条件移到 LATERAL 左输入，减少右侧调用；保留右列条件与外连接补 NULL";
      if(selected==HepRule::FilterUnpivotTranspose)reason="先按原样保留的输入列筛选，再展开整数度量；生成的标签和度量继续在展开后筛选";
      if(selected==HepRule::FilterProjectTranspose)reason="按位置将派生表过滤中的别名绑定回基表列，在直接列投影前过滤";
      if(selected==HepRule::FilterSortTranspose)reason="将可安全求值的派生表过滤移动到排序和直接列投影之前。保留原排序方向、NULL 排序和输出别名，分页仍是边界";
      if(selected==HepRule::FilterWindowTranspose)reason="按所有窗口共有的整数分区键整组过滤，保留参与排序和计算名次的每个分区。窗口结果条件仍在计算后检查";
      if(selected==HepRule::FilterSetOpTranspose)reason="集合各分支按原输出列的位置和类型应用过滤，保留重复行和 NULL 的集合语义";
      if(selected==HepRule::SetOpToFilter)reason="两个分支对同一张普通表选择相同列。合并扫描并使用 OR、AND 或 IS NOT TRUE，保留集合输出、重复行和 NULL 的语义";
      if(selected==HepRule::SortUnionTranspose)reason="UNION ALL 各分支最多保留 LIMIT + OFFSET 行。分支排序涵盖全部输出列，保留全局排序与分页";
      if(selected==HepRule::AggregateReduceFunctions)reason="PostgreSQL 的 bigint 平均值分解为精确 SUM 和非空 COUNT，以原生 numeric 除法保留精度、NULL 与重复行语义；复用已存在的同组状态";
      if(selected==HepRule::UnionPullUpConstants)reason="UNION ALL 两侧同值同类型的常量从分支投影提到集合上方，保留原列位置、输出类型和重复行";
      if(selected==HepRule::ProjectSetOpTranspose)reason="UNION ALL 各分支按相同位置保留列，保留集合类型、重复行、NULL 和输出列名";
      if(selected==HepRule::ProjectJoinTranspose)reason="连接输入只携带投影、连接键及已暴露排序所需的列，减少连接中的行宽，保留原输出名与顺序";
      if(selected==HepRule::ProjectFilterTranspose)reason="扫描先取投影和过滤共同需要的列，保留原过滤、结果列名和列顺序";
      if(selected==HepRule::ProjectWindowTranspose)reason="窗口输入只携带输出、分区、排序和帧表达式所需的列，保留原窗口计算与结果列";
      if(selected==HepRule::ProjectCorrelateTranspose)reason="LATERAL 两侧保留输出所需字段，左侧还保留所有被嵌套右查询绑定的列";
      if(selected==HepRule::SortJoinTranspose)reason="外连接按保留侧的非空唯一键确定顺序，匹配侧的唯一键保证每行只产生一行。在保留侧先读 LIMIT + OFFSET 行，保留全局排序和分页";
      if(selected==HepRule::RexSimplify)reason="基于 RexArena 对过滤表达式执行代数化简、De Morgan 下推、Sargable 改写与常量区间收缩";
      if(selected==HepRule::DeclarativeRules)reason="声明式 RelRule 模式匹配改写（纯 Rex 合并、恒等消除、分页折叠与 MarkJoin 化简）";
      const bool substitution=&rules==&c.options.heuristic.substitutions;
      c.result.rules.push_back({hepRuleName(selected),std::move(reason),0,id,after,true,substitution});
      id=after;
    }
  }
  return id;
}

RelId HepPlanner::visit(RelId id,std::size_t depth,const std::vector<HepRule> &rules) {
  c.stop();
  if(!id || id>=plan.nodes.size())c.fail({},"invalid Hep node reference");
  if(auto it=memo.find(id);it!=memo.end())return it->second;
  if(depth>=c.options.maxDepth)throw HepLimit{};
  if(!active.insert(id).second)c.fail({},"cycle in Hep input DAG");
  struct Leave {std::set<RelId> &active;RelId id;~Leave(){active.erase(id);}} leave{active,id};
  auto current=id;
  if(c.options.heuristic.order==HepMatchOrder::TopDown)current=apply(current,rules);
  auto n=plan.nodes.at(current);bool changed=false;
  for(auto &input:n.inputs){auto next=visit(input,depth+1,rules);changed|=input!=next;input=next;}
  if(changed)current=append(std::move(n));
  if(c.options.heuristic.order==HepMatchOrder::BottomUp)current=apply(current,rules);
  c.charge(96);memo[id]=current;return current;
}

RelId HepPlanner::run() {
  auto root=plan.root;
  if(!c.options.heuristic.enabled || !c.options.maxRuleMatches)return root;
  try {
    for (const auto *phase:{&c.options.heuristic.substitutions,&c.options.heuristic.rules}) {
      if (phase->empty()) continue;
      bool stable=false;
      for(std::size_t pass=0;pass<c.options.heuristic.maxPasses;++pass) {
        memo.clear();
        active.clear();
        const auto next=visit(root,0,*phase);
        ++c.result.heuristicPasses;
        if (next==root) {
          stable=true;
          break;
        }
        root=next;
      }
      if (!stable) throw HepLimit{};
    }
  } catch(const HepLimit &) {
    c.result.heuristicComplete=false;c.result.searchComplete=false;
    c.result.advice.push_back({AdviceKind::SearchLimit,{},"启发式规则达到遍数 / 匹配 / 元数据限额","保留完整基线及已完成的遍历结果；后续成本搜索仍有独立规则限额。"});
  }
  return root;
}

} // namespace detail

using detail::HepPlanner;

RelId runHep(PlannerContext &context){return HepPlanner(context).run();}
const char* hepRuleName(HepRule rule) {
  switch(rule) {
  case HepRule::FilterMerge:return "HepFilterMerge";
  case HepRule::ProjectRemove:return "HepProjectRemove";
  case HepRule::ProjectMerge:return "HepProjectMerge";
  case HepRule::SortRemove:return "HepSortRemove";
  case HepRule::LimitMerge:return "HepLimitMerge";
  case HepRule::DistinctRemove:return "HepDistinctRemove";
  case HepRule::SortLimitRemove:return "HepSortLimitRemove";
  case HepRule::SortDuplicateKeys:return "HepSortDuplicateKeys";
  case HepRule::SortConstantKeys:return "HepSortConstantKeys";
  case HepRule::AggregateDuplicateKeys:return "HepAggregateDuplicateKeys";
  case HepRule::AggregateRemove:return "HepAggregateRemove";
  case HepRule::AggregateJoinRemove:return "HepAggregateJoinRemove";
  case HepRule::AggregateCaseToFilter:return "HepAggregateCaseToFilter";
  case HepRule::AggregateReduceFunctionsOnGroupKeys:return "HepAggregateReduceFunctionsOnGroupKeys";
  case HepRule::AggregateFilterToFilteredAggregate:return "HepAggregateFilterToFilteredAggregate";
  case HepRule::AggregateExtractProject:return "HepAggregateExtractProject";
  case HepRule::AggregateProjectMerge:return "HepAggregateProjectMerge";
  case HepRule::AggregateExpandDistinct:return "HepAggregateExpandDistinct";
  case HepRule::ProjectAggregateMerge:return "HepProjectAggregateMerge";
  case HepRule::AggregateJoinTranspose:return "HepAggregateJoinTranspose";
  case HepRule::ProjectJoinJoinRemove:return "HepProjectJoinJoinRemove";
  case HepRule::AggregateJoinJoinRemove:return "HepAggregateJoinJoinRemove";
  case HepRule::ProjectOverSumToSum0:return "HepProjectOverSumToSum0";
  case HepRule::AggregateMerge:return "HepAggregateMerge";
  case HepRule::AggregateUnionTranspose:return "HepAggregateUnionTranspose";
  case HepRule::AggregateGroupingSetsToUnion:return "HepAggregateGroupingSetsToUnion";
  case HepRule::AggregateProjectPullUpConstants:return "HepAggregateProjectPullUpConstants";
  case HepRule::ValuesReduce:return "HepValuesReduce";
  case HepRule::JoinDeriveNotNull:return "HepJoinDeriveNotNull";
  case HepRule::JoinPushTransitivePredicates:return "HepJoinPushTransitivePredicates";
  case HepRule::FilterNullability:return "HepFilterNullability";
  case HepRule::FilterDuplicatePredicates:return "HepFilterDuplicatePredicates";
  case HepRule::FilterIntegerBounds:return "HepFilterIntegerBounds";
  case HepRule::FilterIntegerPointSets:return "HepFilterIntegerPointSets";
  case HepRule::RexSimplify:return "HepRexSimplify";
  case HepRule::DeclarativeRules:return "HepDeclarativeRules";
  case HepRule::PruneEmpty:return "HepPruneEmpty";
  case HepRule::SimplifyOuterJoin:return "HepSimplifyOuterJoin";
  case HepRule::DecorrelateExists:return "HepDecorrelateExists";
  case HepRule::DecorrelateOrSubquery:return "HepDecorrelateOrSubquery";
  case HepRule::UnnestDependentJoin:return "HepUnnestDependentJoin";
  case HepRule::UnnestScalarProjection:return "HepUnnestScalarProjection";
  case HepRule::RewriteInSubquery:return "HepRewriteInSubquery";
  case HepRule::MarkToSemiOrAntiJoin:return "HepMarkToSemiOrAntiJoin";
  case HepRule::RemoveUnusedOuterJoin:return "HepRemoveUnusedOuterJoin";
  case HepRule::FilterAggregateTranspose:return "HepFilterAggregateTranspose";
  case HepRule::FilterCorrelate:return "HepFilterCorrelate";
  case HepRule::FilterUnpivotTranspose:return "HepFilterUnpivotTranspose";
  case HepRule::FilterSetOpTranspose:return "HepFilterSetOpTranspose";
  case HepRule::SetOpToFilter:return "HepSetOpToFilter";
  case HepRule::CalcMerge:return "HepCalcMerge";
  case HepRule::CalcSplit:return "HepCalcSplit";
  case HepRule::CalcRemove:return "HepCalcRemove";
  case HepRule::FilterProjectTranspose:return "HepFilterProjectTranspose";
  case HepRule::FilterSortTranspose:return "HepFilterSortTranspose";
  case HepRule::FilterWindowTranspose:return "HepFilterWindowTranspose";
  case HepRule::SortUnionTranspose:return "HepSortUnionTranspose";
  case HepRule::SortJoinTranspose:return "HepSortJoinTranspose";
  case HepRule::ProjectJoinTranspose:return "HepProjectJoinTranspose";
  case HepRule::ProjectFilterTranspose:return "HepProjectFilterTranspose";
  case HepRule::ProjectWindowTranspose:return "HepProjectWindowTranspose";
  case HepRule::ProjectCorrelateTranspose:return "HepProjectCorrelateTranspose";
  case HepRule::ProjectSetOpTranspose:return "HepProjectSetOpTranspose";
  case HepRule::UnionPullUpConstants:return "HepUnionPullUpConstants";
  case HepRule::AggregateReduceFunctions:return "HepAggregateReduceFunctions";
  case HepRule::Count:break;
  }
  return "UnknownHepRule";
}
} // namespace quesail::sql::optimizer
