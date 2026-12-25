#include "optimizer_internal.hpp"
#include "rex_model_bridge.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

#include <algorithm>

namespace quesail::sql::optimizer {
namespace {
bool same(const ColumnRef &a,const ColumnRef &b) {
  return a.query==b.query && a.table==b.table && a.name==b.name;
}

bool sameOutputs(const RelNode &a,const RelNode &b) {
  return a.outputs.size()==b.outputs.size() &&
      std::equal(a.outputs.begin(),a.outputs.end(),b.outputs.begin(),same);
}

bool contains(const RelNode &source,const ColumnRef &field) {
  return std::count_if(source.outputs.begin(),source.outputs.end(),[&](const auto &col) {
    return same(col,field);
  })==1;
}

std::optional<std::size_t> projectedField(const RelNode &calc,const ColumnRef &field) {
  const auto position=std::find_if(calc.outputs.begin(),calc.outputs.end(),
      [&](const auto &entry){return same(entry,field);});
  if (position==calc.outputs.end() || !contains(calc,field)) return {};
  return static_cast<std::size_t>(position-calc.outputs.begin());
}
std::optional<std::vector<ColumnRef>> calcPredicateColumns(LogicalPlan &plan,
                                                           RexId condition) {
  if (auto cols = totalPredicateColumns(plan, condition))
    return cols;
  if (optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql)
    return {};
  using compiler::ModelExprKind;
  const auto fl = rexExprFlags(plan, condition);
  if (!fl.hasModel) return {};
  const auto kind = rexExprKind(plan, condition);
  const auto val = rexExprOpValue(plan, condition);
  const auto ops = rexExprOperands(plan, condition);
  if (kind == ModelExprKind::Boolean && !fl.unresolvedBooleanName)
    return std::vector<ColumnRef>{};
  if (kind == ModelExprKind::IsNull && ops.size() == 1 && (val == "IS NULL" || val == "IS NOT NULL")) {
    const RexId arg = rexForChildExpr(plan, condition, ops.front());
    if (auto col = boundScalarColumn(plan, arg))
      return std::vector<ColumnRef>{std::move(*col)};
    return {};
  }
  if (kind == ModelExprKind::Binary && ops.size() == 2 &&
      (val == "=" || val == "<>" || val == "!=" || val == "<" || val == ">" || val == "<=" || val == ">=")) {
    const RexId lref = rexForChildExpr(plan, condition, ops[0]);
    const RexId rref = rexForChildExpr(plan, condition, ops[1]);
    auto a = boundScalarColumn(plan, lref);
    auto b = boundScalarColumn(plan, rref);
    if (a && b)
      return std::vector<ColumnRef>{std::move(*a), std::move(*b)};
    if (bool(a) != bool(b)) {
      const auto ok = rexExprKind(plan, a ? rref : lref);
      if (ok == ModelExprKind::Number || ok == ModelExprKind::String ||
          ok == ModelExprKind::Boolean || ok == ModelExprKind::Parameter)
        return std::vector<ColumnRef>{a ? std::move(*a) : std::move(*b)};
    }
  }
  return {};
}
} // namespace

std::optional<RelNode> asScalarCalc(PlannerContext &context,const RelNode &relation) {
  using namespace compiler;
  auto &plan=context.result.logical;
  if (!supportsPlanSqlGeneration(plan.program.sourceProfile()) || relation.inputs.size()!=1 ||
      relation.outputs.empty() || relation.outputs.size()>128 || relation.rexPredicates.size()>64 ||
      (relation.kind!=RelKind::Filter && relation.kind!=RelKind::Project && relation.kind!=RelKind::Calc))
    return {};
  const auto &input=plan.nodes.at(relation.inputs.front());
  const auto &query=modelQuery(plan,relation.query);
  if (input.query!=relation.query || !query.catalogChecked || query.kind!=StatementKind::Select ||
      (input.kind!=RelKind::Scan && input.kind!=RelKind::Filter &&
       input.kind!=RelKind::Project && input.kind!=RelKind::Calc))
    return {};
  if (input.kind==RelKind::Project && input.inputs.size()==1) {
    const auto &below=plan.nodes.at(input.inputs.front());
    if (below.kind==RelKind::Window || below.kind==RelKind::Aggregate) return {};
  }
  if (relation.rexKeys.empty()) {
    if (relation.kind==RelKind::Project || !sameOutputs(relation,input)) return {};
  } else if (relation.rexKeys.size()!=relation.outputs.size() || relation.kind==RelKind::Filter) {
    return {};
  }
  for (const auto key:relation.rexKeys) {
    context.stop();
    if (!rexBelongsToQuery(plan, key, input.query)) return {};
    const auto field=boundScalarColumn(plan, key);
    if (!field || !contains(input,*field)) return {};
  }
  for (const auto condition:relation.rexPredicates) {
    context.stop();
    if (!rexBelongsToQuery(plan, condition, input.query)) return {};
    const auto fields=calcPredicateColumns(plan, condition);
    if (!fields || std::any_of(fields->begin(),fields->end(),[&](const auto &col) {
          return !contains(input,col);
        }))
      return {};
  }
  auto calc=relation;
  calc.kind=RelKind::Calc;
  return calc;
}

std::optional<RelNode> mergeScalarCalcs(PlannerContext &context,const RelNode &upper,
                                      const RelNode &lower) {
  auto &plan=context.result.logical;
  if (upper.kind!=RelKind::Calc || lower.kind!=RelKind::Calc || lower.inputs.size()!=1 ||
      upper.query!=lower.query || upper.rexPredicates.size()+lower.rexPredicates.size()>64)
    return {};
  auto calc=upper;
  const auto preservesField=[&](const ColumnRef &field) {
    const auto position=projectedField(lower,field);
    if (!position) return false;
    if (lower.rexKeys.empty()) return true;
    const auto source=boundScalarColumn(plan,lower.rexKeys.at(*position));
    return source && same(*source,field);
  };
  // The upper predicate stays in its original bindings. Only direct fields
  // that the lower projection leaves unchanged may cross that projection.
  for (const auto condition:upper.rexPredicates) {
    context.stop();
    if (!rexExprFlags(plan, condition).hasModel) return {};
    const auto fields=calcPredicateColumns(plan, condition);
    if (!fields || !std::all_of(fields->begin(),fields->end(),preservesField)) return {};
  }
  for (const auto condition:lower.rexPredicates) {
    if (!rexExprFlags(plan, condition).hasModel) return {};
  }
  if (calc.rexKeys.empty()) {
    calc.rexKeys=lower.rexKeys;
  } else if (!lower.rexKeys.empty()) {
    for (auto &ref:calc.rexKeys) {
      context.stop();
      const auto field=boundScalarColumn(plan, ref);
      if (!field) return {};
      const auto position=projectedField(lower,*field);
      if (!position) return {};
      const auto input=lower.rexKeys.at(*position);
      if (!(plan.program.types.get(rexExprSqlType(plan, input))==
            plan.program.types.get(rexExprSqlType(plan, ref))))
        return {};
      ref=input;
    }
  }
  calc.inputs=lower.inputs;
  calc.rexPredicates=lower.rexPredicates;
  calc.rexPredicates.insert(calc.rexPredicates.end(),upper.rexPredicates.begin(),upper.rexPredicates.end());
  return calc;
}

bool isIdentityCalc(const LogicalPlan &plan,const RelNode &relation) {
  if (relation.kind!=RelKind::Calc || relation.inputs.size()!=1 || !relation.rexPredicates.empty()) return false;
  const auto &input=plan.nodes.at(relation.inputs.front());
  if (!sameOutputs(relation,input)) return false;
  if (relation.rexKeys.empty()) return true;
  if (relation.rexKeys.size()!=input.outputs.size()) return false;
  for (std::size_t i=0;i<relation.rexKeys.size();++i) {
    const auto field=boundScalarColumn(plan,relation.rexKeys[i]);
    if (!field || !same(*field,input.outputs[i])) return false;
  }
  return true;
}

std::optional<RelNode> reduceDecimalPredicates(PlannerContext &context,const RelNode &original) {
  using namespace compiler;
  auto &plan=context.result.logical;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || original.inputs.size()!=1 ||
      !postgresOperatorsUnshadowed(plan, original.query) || original.rexPredicates.empty() || original.rexPredicates.size()>64 ||
      (original.kind!=RelKind::Filter && original.kind!=RelKind::Calc))
    return {};
  auto &scope=plan.program.queries.at(original.query-1);
  if (!scope.catalogChecked || scope.expressions.size()+2*original.rexPredicates.size()>context.options.maxNodes)
    return {};
  const auto &input=plan.nodes.at(original.inputs.front());
  const auto integerCast=[&](RexId ref)->std::optional<ExprId> {
    const auto ops = rexExprOperands(plan, ref);
    if (rexExprKind(plan, ref)!=ModelExprKind::Cast || !rexExprFlags(plan, ref).hasCastType || ops.size()!=1) return {};
    const auto &output=plan.program.types.get(rexExprSqlType(plan, ref));
    if (output.family!=TypeFamily::Decimal || output.arrayDimensions || !output.opaqueName.empty() ||
        output.sqliteAffinity || (output.scale && *output.scale!=0))
      return {};
    const RexId arg = rexForChildExpr(plan, ref, ops.front());
    const auto field=boundScalarColumn(plan,arg);
    const auto bits=signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,arg)));
    if (!field || !bits || !contains(input,*field)) return {};
    const auto required=*bits==64?19:*bits==32?10:5;
    if (output.precision && *output.precision<required) return {};
    return rexProvenance(plan, arg).second;
  };
  const auto fixedInteger=[&](RexId ref)->std::optional<std::string> {
    const auto exprVal = rexExprOpValue(plan, ref);
    if (rexExprKind(plan, ref)!=ModelExprKind::Number || exprVal.size()>56) return {};
    const auto decimal=LocalNumeric::parse(exprVal);
    if (!decimal) return {};
    auto value=decimal->decimal();
    const auto dot=value.find('.');
    if (dot!=std::string::npos) {
      if (value.find_first_not_of('0',dot+1)!=std::string::npos) return {};
      value.resize(dot);
    }
    // Keep the literal in the native int4 range, rather than silently
    // rationalizing a comparison that would still need numeric coercion.
    if (value.empty() || value.size()>9 || value.find_first_not_of("0123456789")!=std::string::npos)
      return {};
    return value;
  };
  auto reduced=original;
  bool changed=false;
  for (auto &ref:reduced.rexPredicates) {
    context.stop();
    const QueryId qid = rexProvenance(plan, ref).first;
    if (qid!=scope.id) continue;
    const auto pval = rexExprOpValue(plan, ref);
    const auto pops = rexExprOperands(plan, ref);
    if (rexExprKind(plan, ref)!=ModelExprKind::Binary || pops.size()!=2 ||
        (pval!="=" && pval!="<>" && pval!="!=" &&
         pval!="<" && pval!=">" && pval!="<=" && pval!=">="))
      continue;
    const RexId left = rexForChildExpr(plan, ref, pops[0]);
    const RexId right = rexForChildExpr(plan, ref, pops[1]);
    const auto a=integerCast(left),b=integerCast(right);
    if (!a && !b) continue;
    std::vector<ExprId> newOps;
    if (a && b) {
      if (!sameIntegerType(plan, rexForModelExpr(plan, qid, *a), rexForModelExpr(plan, qid, *b))) continue;
      newOps={*a,*b};
    } else {
      const RexId literalRef=a?right:left;
      const auto integral=fixedInteger(literalRef);
      if (!integral) continue;
      SqlType integer;
      integer.family=TypeFamily::Integer;
      integer.bits=32;
      integer.unsignedInteger=false;
      integer.nullability=Nullability::NotNull;
      const auto before=plan.program.types.accountedBytes();
      const auto litType=plan.program.types.intern(std::move(integer));
      context.charge(plan.program.types.accountedBytes()-before);
      const auto id=rexCloneAsIntLiteral(plan, qid, literalRef, *integral, litType);
      context.charge(sizeof(ModelExpression)+integral->size());
      newOps=a?std::vector<ExprId>{*a,id}:std::vector<ExprId>{id,*b};
    }
    const auto newExprId=rexCloneForQuery(plan, qid, ref, &newOps);
    context.charge(sizeof(ModelExpression)+pval.size()+newOps.size()*sizeof(ExprId));
    ref=rexForModelExpr(plan, qid, newExprId);
    changed=true;
  }
  return changed?std::optional<RelNode>{std::move(reduced)}:std::nullopt;
}
} // namespace quesail::sql::optimizer
