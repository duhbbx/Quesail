#include "hep_internal.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

bool HepPlanner::scalarType(RexId ref) const {
  const auto &type = plan.program.types.get(rexExprSqlType(plan, ref));
  return type.family != compiler::TypeFamily::Unknown &&
         type.family != compiler::TypeFamily::Null && !type.arrayDimensions &&
         !type.sqliteAffinity && type.opaqueName.empty();
}

std::optional<unsigned> HepPlanner::postgresPredicateOnNullSide(RexId ref, std::size_t nullSide,
      std::size_t otherSide, std::size_t &visited, std::size_t depth) {
  using namespace compiler;
  c.stop();
  if (++visited > 1024 || depth >= c.options.maxDepth || !rexExprFlags(plan, ref).hasModel) return {};
  const auto [qid, eid] = rexProvenance(plan, ref);
  const auto &expression = modelQuery(plan, qid).expressions.at(eid);
  const auto operand = [&](std::size_t index) { return rexForChildExpr(plan, ref, expression.operands[index]); };
  const auto recurse = [&](std::size_t index) {
    return postgresPredicateOnNullSide(operand(index), nullSide, otherSide, visited, depth + 1);
  };
  const auto nullExtendedColumn = [&](RexId value) -> std::optional<bool> {
    const auto column = rexIsBoundScalarColumn(plan, value);
    if (!column || (column->table != nullSide && column->table != otherSide)) return {};
    return column->table == nullSide;
  };
  if (expression.kind == ModelExprKind::Null) return Unknown;
  if (expression.kind == ModelExprKind::Boolean && !expression.extraOrEmpty().unresolvedBooleanName)
    return expression.value == "TRUE" ? True : False;
  if (expression.kind == ModelExprKind::Name && plan.program.types.get(expression.sqlType).family == TypeFamily::Boolean) {
    if (const auto extended = nullExtendedColumn(ref)) return *extended ? Unknown : False | Unknown | True;
    return {};
  }
  if (expression.kind == ModelExprKind::IsNull && expression.operands.size() == 1 &&
      (expression.value == "IS NULL" || expression.value == "IS NOT NULL")) {
    const auto extended = nullExtendedColumn(operand(0));
    if (!extended) return {};
    if (!*extended) return False | True;
    return expression.value == "IS NULL" ? True : False;
  }
  if (expression.kind == ModelExprKind::Unary && expression.value == "NOT" && expression.operands.size() == 1) {
    const auto state = recurse(0);
    if (!state) return {};
    return (*state & Unknown) | ((*state & False) ? True : 0u) | ((*state & True) ? False : 0u);
  }
  if (expression.kind == ModelExprKind::TruthTest && expression.operands.size() == 1) {
    const auto state = recurse(0);
    if (!state) return {};
    const std::string_view test = expression.value;
    if (test.substr(0, 3) != "IS ") return {};
    const bool negated = test.substr(0, 7) == "IS NOT ";
    const auto suffix = test.substr(negated ? 7 : 3);
    if (suffix != "TRUE" && suffix != "FALSE" && suffix != "UNKNOWN") return {};
    const auto expected = suffix == "TRUE" ? True : suffix == "FALSE" ? False : Unknown;
    return ((*state & expected) ? (negated ? False : True) : 0u) |
           ((*state & ~expected) ? (negated ? True : False) : 0u);
  }
  if (expression.kind != ModelExprKind::Binary || expression.operands.size() != 2) return {};
  const auto &op = expression.value;
  if (op == "AND" || op == "OR") {
    const auto left = recurse(0), right = recurse(1);
    if (!left || !right) return {};
    return combineTruth(*left, *right, op == "AND");
  }
  const bool distinct = op == "IS DISTINCT FROM", sameValue = op == "IS NOT DISTINCT FROM";
  const bool nullSafe = distinct || sameValue;
  if (!nullSafe && op != "=" && op != "<>" && op != "!=" && op != "<" && op != "<=" && op != ">" && op != ">=")
    return {};
  struct IntegerNullability { bool canBeNull, canBeValue; };
  const auto integerState = [&](RexId value) -> std::optional<IntegerNullability> {
    // Explicit = NULL can have different semantics with transform_null_equals.
    if (nullSafe && rexIsNullLiteral(plan, value)) return IntegerNullability{true, false};
    if (!rexSignedIntBits(plan, value)) return {};
    if (rexIsExactIntLiteral(plan, value)) return IntegerNullability{false, true};
    if (const auto extended = nullExtendedColumn(value)) return IntegerNullability{true, !*extended};
    return {};
  };
  const auto left = integerState(operand(0)), right = integerState(operand(1));
  if (!left || !right) return {};
  unsigned result = left->canBeValue && right->canBeValue ? False | True : 0u;
  if (nullSafe) {
    if (left->canBeNull && right->canBeNull) result |= distinct ? False : True;
    if ((left->canBeNull && right->canBeValue) || (left->canBeValue && right->canBeNull))
      result |= distinct ? True : False;
  } else if (left->canBeNull || right->canBeNull) {
    result |= Unknown;
  }
  return result;
}

RelId HepPlanner::simplifyOuterJoin(RelId id, const RelNode &filter, RelNode join) {
  using compiler::ModelExprKind;
  using compiler::JoinKind;
  if (!c.options.filterPushdown || filter.kind != RelKind::Filter ||
      filter.rexPredicates.empty() || join.kind != RelKind::Join ||
      join.inputs.size() != 2 || join.rexPredicates.empty() || join.distinct || join.fixedOrder ||
      join.query != filter.query ||
      (join.join != JoinKind::Left && join.join != JoinKind::Right &&
       join.join != JoinKind::Full))
    return id;
  const auto &left = plan.nodes.at(join.inputs[0]);
  const auto &right = plan.nodes.at(join.inputs[1]);
  if (left.kind != RelKind::Scan || right.kind != RelKind::Scan ||
      left.query != join.query || right.query != join.query ||
      !left.table || !right.table || left.table == right.table ||
      properties(join.inputs[0]).mayHaveEffects || properties(join.inputs[1]).mayHaveEffects)
    return id;
  if (!rexAllSignedIntEquiJoin(plan, join, left, right)) {
    for (auto ref : join.rexPredicates) {
      c.stop(); const auto keys = integerEqualityColumns(plan, ref);
      if (!rexBelongsToQuery(plan, ref, join.query) || !keys || keys->first.table == keys->second.table ||
          (keys->first.table != left.table && keys->first.table != right.table) ||
          (keys->second.table != left.table && keys->second.table != right.table)) return id;
    }
  }
  bool rejectsNullLeft = false, rejectsNullRight = false, postgres = postgresSemantics;
  std::size_t visited = 0;
  if (postgres || !rexOuterJoinNullRejection(plan, filter, join, left, right, rejectsNullLeft, rejectsNullRight)) {
    rejectsNullLeft = rejectsNullRight = false;
    for (auto ref : filter.rexPredicates) {
      c.stop(); const auto [rq, re] = rexProvenance(plan, ref); if (rq != join.query) return id;
      if (postgres) {
        const auto nullLeft = postgresPredicateOnNullSide(ref, *left.table, *right.table, visited);
        const auto nullRight = postgresPredicateOnNullSide(ref, *right.table, *left.table, visited);
        if (!nullLeft || !nullRight) return id;
        rejectsNullLeft |= !(*nullLeft & True); rejectsNullRight |= !(*nullRight & True); continue;
      }
      const auto &predicate = modelQuery(plan, rq).expressions.at(re);
      if (predicate.kind != ModelExprKind::IsNull || predicate.operands.size() != 1 ||
          (predicate.value != "IS NULL" && predicate.value != "IS NOT NULL")) return id;
      const auto column = rexIsBoundScalarColumn(plan, rexForChildExpr(plan, ref, predicate.operands.front()));
      if (!column || (column->table != left.table && column->table != right.table)) return id;
      if (predicate.value == "IS NOT NULL") { rejectsNullLeft |= column->table == left.table; rejectsNullRight |= column->table == right.table; }
    }
  }
  auto reduced = join.join;
  if (join.join == JoinKind::Full) {
    if (rejectsNullLeft && rejectsNullRight) reduced = JoinKind::Inner;
    else if (rejectsNullLeft) reduced = JoinKind::Left;
    else if (rejectsNullRight) reduced = JoinKind::Right;
  } else if ((join.join == JoinKind::Left && rejectsNullRight) ||
             (join.join == JoinKind::Right && rejectsNullLeft)) {
    reduced = JoinKind::Inner;
  }
  if (reduced == join.join) return id;
  join.join = reduced;
  auto replacement = filter;
  replacement.inputs.front() = append(std::move(join));
  return append(std::move(replacement));
}

std::optional<RelNode> HepPlanner::membershipPreFilter(const RelNode &where,RexId selected) {
  const auto &left=plan.nodes.at(where.inputs.front());
  auto filter=where;
  filter.inputs.resize(1);
  filter.rexPredicates.clear();
  for (auto ref:where.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan,ref,where.query)) return {};
    if (rexSameRef(plan,ref,selected)) continue;
    const auto columns=totalPredicateColumns(plan,ref);
    if (!columns || !std::all_of(columns->begin(),columns->end(),[&](const auto &field) {
          return containsOutput(left,field);
        }))
      return {};
    filter.rexPredicates.push_back(ref);
  }
  return filter;
}

RelId HepPlanner::decorrelateExists(RelId id, const RelNode &where) {
  using compiler::ModelExprKind;
  if (where.kind != RelKind::Filter || where.inputs.size() != 2 ||
      where.rexPredicates.empty() || where.rexPredicates.size()>64)
    return id;
  const auto &outer = modelQuery(plan, where.query);
  if (outer.kind != compiler::StatementKind::Select || !outer.where)
    return id;
  const auto selected=std::find_if(where.rexPredicates.begin(),where.rexPredicates.end(),[&](auto ref) {
    if(!rexExprFlags(plan,ref).hasModel)return false;
    const auto k=rexExprKind(plan,ref);
    if(k==ModelExprKind::Exists)return true;
    const auto ops=rexExprOperands(plan,ref);
    return k==ModelExprKind::Unary && rexExprOpValue(plan,ref)=="NOT" && ops.size()==1 &&
        rexModelQuery(plan,ref).expressions.at(ops.front()).kind==ModelExprKind::Exists;
  });
  if (selected==where.rexPredicates.end() || !rexBelongsToQuery(plan,*selected,where.query)) return id;
  const auto *exists = &outer.expressions.at(rexProvenance(plan, *selected).second);
  const bool negated = exists->kind == ModelExprKind::Unary && exists->value == "NOT" &&
                       exists->operands.size() == 1;
  if (negated)
    exists = &outer.expressions.at(exists->operands.front());
  if (exists->kind != ModelExprKind::Exists || !exists->query)
    return id;

  const auto &left = plan.nodes.at(where.inputs[0]);
  const auto &dependency = plan.nodes.at(where.inputs[1]);
  if (left.kind != RelKind::Scan || left.query != outer.id || !left.table ||
      !columns(where.outputs, left.outputs) ||
      dependency.kind != RelKind::Subquery || !dependency.scalar ||
      !dependency.correlated || dependency.inputs.size() != 1)
    return id;
  const auto &inner = modelQuery(plan, exists->query);
  const auto &project = plan.nodes.at(dependency.inputs.front());
  // Check the original query as well as the rewritten child. A previously
  // removed LIMIT, sort, or DISTINCT must not mask an unsupported shape.
  if (inner.kind != compiler::StatementKind::Select || inner.scope.parent != outer.id ||
      inner.distinct || inner.limit || inner.offset || inner.having ||
      !inner.groupBy.empty() || !inner.groupingSets.empty() || !inner.orderBy.empty() ||
      !inner.ctes.empty() || inner.tables.size() != 1 ||
      project.kind != RelKind::Project || project.query != inner.id ||
      project.rexKeys.size() != 1 || project.inputs.size() != 1)
    return id;
  if (!rexExprFlags(plan, project.rexKeys.front()).hasModel ||
      rexExprKind(plan, project.rexKeys.front()) != ModelExprKind::Number ||
      rexExprOpValue(plan, project.rexKeys.front()) != "1")
    return id;
  const auto &restriction = plan.nodes.at(project.inputs.front());
  if (restriction.kind != RelKind::Filter || restriction.query != inner.id ||
      restriction.inputs.size() != 1 || restriction.rexPredicates.size() != 1)
    return id;
  const auto [rq, re] = rexProvenance(plan, restriction.rexPredicates.front());
  if (rq != inner.id || re != inner.where) return id;
  const auto rightId = restriction.inputs.front();
  const auto &right = plan.nodes.at(rightId);
  if (right.kind != RelKind::Scan || right.query != inner.id || !right.table ||
      properties(where.inputs[0]).mayHaveEffects || properties(rightId).mayHaveEffects)
    return id;
  RelNode membership = where;
  membership.kind = negated ? RelKind::AntiJoin : RelKind::SemiJoin;
  membership.inputs[1] = rightId;
  membership.rexPredicates = restriction.rexPredicates;
  membership.membershipKeys = correlatedIntegerEqualityKey(plan, restriction.rexPredicates.front(), outer.id);
  if (!membershipColumns(plan, membership)) return id;
  auto pre=membershipPreFilter(where,*selected);
  if (!pre) return id;
  if (!pre->rexPredicates.empty()) membership.inputs[0]=append(std::move(*pre));
  return append(std::move(membership));
}

RelId HepPlanner::rewriteInSubquery(RelId id, const RelNode &where,bool marked) {
  using namespace compiler;
  if (marked && !postgresSemantics) return id;
  if (where.kind != RelKind::Filter || where.inputs.size() != 2 ||
      where.rexPredicates.empty() || where.rexPredicates.size()>64)
    return id;
  const auto &outer = modelQuery(plan, where.query);
  const auto operand=[&](RexId ref)->const ModelExpression * {
    if(!rexExprFlags(plan,ref).hasModel)return nullptr;
    const auto [qid,eid]=rexProvenance(plan,ref);
    const auto &test=modelQuery(plan,qid).expressions.at(eid);
    if (!marked) return &test;
    if (test.kind!=ModelExprKind::TruthTest || test.operands.size()!=1 ||
        (test.value!="IS TRUE" && test.value!="IS NOT TRUE")) return nullptr;
    return &modelQuery(plan,qid).expressions.at(test.operands.front());
  };
  const auto selected=std::find_if(where.rexPredicates.begin(),where.rexPredicates.end(),[&](auto ref) {
    const auto *value=operand(ref);
    return value && value->query && (value->kind==ModelExprKind::In || value->kind==ModelExprKind::Quantified);
  });
  if (selected==where.rexPredicates.end() || !rexBelongsToQuery(plan,*selected,where.query)) return id;
  const auto &predicate=*operand(*selected);
  const bool in = (predicate.kind == compiler::ModelExprKind::In && predicate.value == "IN") ||
                  (predicate.kind == compiler::ModelExprKind::Quantified &&
                   (predicate.value == "= ANY" || predicate.value == "= SOME"));
  if (marked && !in) return id;
  const bool anti = (marked && rexExprOpValue(plan,*selected)=="IS NOT TRUE") ||
                    (predicate.kind == compiler::ModelExprKind::In && predicate.value == "NOT IN") ||
                    (predicate.kind == compiler::ModelExprKind::Quantified &&
                     (predicate.value == "<> ALL" || predicate.value == "!= ALL"));
  if (outer.kind != compiler::StatementKind::Select || !outer.where ||
      (!in && !anti) || !predicate.query || predicate.operands.size() != 1)
    return id;
  const auto &left = plan.nodes.at(where.inputs[0]);
  const auto &dependency = plan.nodes.at(where.inputs[1]);
  if (left.kind != RelKind::Scan || left.query != outer.id || !columns(where.outputs, left.outputs) ||
      dependency.kind != RelKind::Subquery || !dependency.scalar || dependency.correlated ||
      dependency.inputs.size() != 1)
    return id;
  const auto &inner = modelQuery(plan, predicate.query);
  const bool postgres = postgresSemantics;
  if (inner.kind != compiler::StatementKind::Select || (!postgres && inner.where) || inner.having ||
      inner.distinct || inner.limit || inner.offset || inner.setOperation ||
      !inner.groupBy.empty() || !inner.groupingSets.empty() || !inner.orderBy.empty() ||
      !inner.ctes.empty() || inner.tables.size() != 1 || inner.projections.size() != 1)
    return id;

  auto rightId = dependency.inputs.front();
  const auto &source = plan.nodes.at(rightId);
  if (source.kind == RelKind::Project && source.inputs.size() == 1)
    rightId = source.inputs.front();
  const auto &right = plan.nodes.at(rightId);
  const bool safeRight = right.kind == RelKind::Scan ? !properties(rightId).mayHaveEffects
      : postgres && safeMembershipInputFilter(right);
  if (right.query != inner.id || !safeRight || properties(where.inputs[0]).mayHaveEffects)
    return id;
  auto membership = where;
  membership.kind = anti ? RelKind::AntiJoin : RelKind::SemiJoin;
  membership.inputs[1] = rightId;
  membership.rexPredicates={*selected};
  membership.membershipKeys = JoinKeyPair{
      rexForModelExpr(plan, outer.id, predicate.operands.front()),
      rexForModelExpr(plan, inner.id, inner.projections.front().expression)};
  const auto keys = membershipColumns(plan, membership);
  if (!keys) return id;
  if (anti && !marked && !postgresSemantics) {
    const auto isNonNull = [&](RelId input, const ColumnRef &key) {
      const auto &fields = properties(input).nonNullColumns;
      return std::any_of(fields.begin(), fields.end(), [&](const auto &field) { return same(field, key); });
    };
    // Other dialects still require hard nullability proofs. PostgreSQL's
    // interpreter and SQL emitter both implement the null-aware operation.
    if (!isNonNull(where.inputs[0], keys->first) || !isNonNull(rightId, keys->second))
      return id;
  }
  auto pre=membershipPreFilter(where,*selected);
  if (!pre) return id;
  if (!pre->rexPredicates.empty()) membership.inputs[0]=append(std::move(*pre));
  return append(std::move(membership));
}

bool HepPlanner::directProjection(const RelNode &project, const RelNode &input) {
  if (project.kind != RelKind::Project || project.rexKeys.size() != project.outputs.size()) return false;
  for (std::size_t i = 0; i < project.rexKeys.size(); ++i) {
    c.stop();
    const auto field = rexIsBoundScalarColumn(plan, project.rexKeys[i]);
    if (!field || !same(*field, project.outputs[i]) || !containsOutput(input, *field)) return false;
  }
  return true;
}

bool HepPlanner::safeMembershipInputFilter(const RelNode &filter) {
  using compiler::ModelExprKind;
  if (filter.kind != RelKind::Filter || filter.inputs.size() != 1 || filter.rexPredicates.empty() ||
      !postgresOperatorsUnshadowed(plan, filter.query)) return false;
  const auto &input = plan.nodes.at(filter.inputs.front());
  if (input.query != filter.query || !columns(input.outputs, filter.outputs)) return false;
  if (input.kind != RelKind::Scan) {
    if (input.kind != RelKind::Project || input.inputs.size() != 1) return false;
    const auto &scan = plan.nodes.at(input.inputs.front());
    if (scan.kind != RelKind::Scan || scan.query != filter.query || !directProjection(input, scan)) return false;
  }
  if (properties(filter.inputs.front()).mayHaveEffects) return false;
  auto pending = filter.rexPredicates;
  std::size_t checked = 0;
  while (!pending.empty()) {
    c.stop();
    const auto ref = pending.back();
    pending.pop_back();
    if (++checked > 64) return false;
    if (!rexHasProvenance(plan, ref)) {
      const auto &rn = plan.rex.get(ref);
      if (rn.kind == RexKind::InputRef && rn.column && rn.column->query == filter.query &&
          containsOutput(input, *rn.column) &&
          postgresGroupingType(plan.program.types.get(rn.sqlType)) == "boolean")
        continue;
      if ((rn.kind == RexKind::IsNull || rn.kind == RexKind::IsNotNull) && rn.args.size() == 1) {
        const auto &arg = plan.rex.get(rn.args.front());
        if (arg.kind == RexKind::InputRef && arg.column && arg.column->query == filter.query &&
            containsOutput(input, *arg.column) &&
            !postgresGroupingType(plan.program.types.get(arg.sqlType)).empty())
          continue;
      }
      if (rn.kind == RexKind::And || rn.kind == RexKind::Or || rn.kind == RexKind::Not) {
        for (const RexId a : rn.args) pending.push_back(a);
        continue;
      }
      return false;
    }
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq != filter.query) return false;
    const auto &expression = modelQuery(plan, rq).expressions.at(re);
    if (const auto fields = totalPredicateColumns(plan, ref)) {
      if (std::any_of(fields->begin(), fields->end(), [&](const auto &field) { return !containsOutput(input, field); }))
        return false;
    } else if (const auto comparison = transitiveComparison(ref)) {
      if (!containsOutput(input, comparison->column)) return false;
    } else if (const auto field = boundScalarColumn(plan, ref)) {
      if (postgresGroupingType(plan.program.types.get(expression.sqlType)) != "boolean" || !containsOutput(input, *field))
        return false;
    } else if ((expression.kind == ModelExprKind::Binary && (expression.value == "AND" || expression.value == "OR")) ||
               (expression.kind == ModelExprKind::Unary && expression.value == "NOT") || expression.kind == ModelExprKind::TruthTest) {
      for (const auto operand : expression.operands) pending.push_back(rexForChildExpr(plan, ref, operand));
    } else return false;
  }
  return true;
}

std::optional<RelId> HepPlanner::preservedOuterScan(const RelNode &join,compiler::QueryId owner,
                                          bool requireUnique) {
  using compiler::JoinKind;
  if (join.kind != RelKind::Join || join.distinct || join.fixedOrder || join.inputs.size() != 2 ||
      join.query != owner || join.rexPredicates.empty() ||
      (join.join != JoinKind::Left && join.join != JoinKind::Right))
    return {};
  const std::size_t preserved = join.join == JoinKind::Left ? 0 : 1;
  const auto keepId = join.inputs[preserved], dropId = join.inputs[1 - preserved];
  const auto scanFor=[&](RelId input) -> const RelNode & {
    const auto *source=&plan.nodes.at(input);
    for (int step=0;step<2 && source->query==owner && source->inputs.size()==1;++step) {
      const auto &below=plan.nodes.at(source->inputs.front());
      if (source->kind==RelKind::Filter && columns(source->outputs,below.outputs)) {
        source=&below;
        continue;
      }
      if (!directProjection(*source, below)) break;
      source=&below;
    }
    return *source;
  };
  const auto &keep=scanFor(keepId), &drop=scanFor(dropId);
  if (keep.kind != RelKind::Scan || drop.kind != RelKind::Scan ||
      keep.query != owner || drop.query != owner || !keep.table || !drop.table ||
      keep.table == drop.table)
    return {};
  if (postgresSemantics) {
    const auto &query=modelQuery(plan,owner);
    const auto &source=query.tables.at(*drop.table);
    const bool only=source.inheritance==compiler::TableInheritance::Only ||
                    query.tableQuery==compiler::TableQuerySyntax::Only;
    if (!source.definition || !source.definition->rowSecurityDisabledKnown ||
        (!only && !source.definition->noDescendantsKnown)) return {};
  }
  const auto &discarded = properties(dropId);
  if (discarded.mayHaveEffects || (requireUnique && discarded.uniqueKeys.empty()))
    return {};

  std::set<std::string> matched;
  for (auto ref : join.rexPredicates) {
    c.stop();
    auto equality=integerEqualityColumns(plan,ref);
    const bool nullSafe=!equality;
    if (nullSafe) equality=integerNullSafeEqualityColumns(plan,ref);
    if (!equality || !rexBelongsToQuery(plan,ref,owner)) return {};
    const auto &a = equality->first, &b = equality->second;
    const auto *dropped=&a,*keptOperand=&b;
    if (b.table==drop.table) std::swap(dropped,keptOperand);
    if (dropped->table!=drop.table || keptOperand->table!=keep.table) return {};
    if (requireUnique && nullSafe) {
      const auto hasProof=[](const RelProperties &relation,const ColumnRef &column) {
        return std::any_of(relation.nonNullColumns.begin(),relation.nonNullColumns.end(),
                           [&](const auto &candidate) { return same(candidate,column); });
      };
      if (!hasProof(discarded,*dropped) && !hasProof(properties(keepId),*keptOperand)) continue;
    }
    matched.insert(dropped->name);
  }
  if (!requireUnique) return keepId;
  const bool unique = std::any_of(discarded.uniqueKeys.begin(), discarded.uniqueKeys.end(),
      [&](const auto &key) {
        return !key.empty() && std::all_of(key.begin(), key.end(), [&](const auto &column) {
          return column.query == owner && column.table == drop.table && matched.count(column.name);
        });
      });
  return unique?std::optional<RelId>{keepId}:std::nullopt;
}

RelId HepPlanner::removeUnusedOuterJoin(RelId id, const RelNode &project) {
  if (project.kind != RelKind::Project || project.inputs.size() != 1 ||
      project.rexKeys.empty() || project.rexKeys.size() != project.outputs.size())
    return id;
  const auto &query = modelQuery(plan, project.query);
  // The current representation can resolve ORDER BY against hidden input
  // columns after Project. Keep those queries until that lineage is explicit.
  if (query.kind != compiler::StatementKind::Select || query.where || query.having ||
      !query.groupBy.empty() || !query.groupingSets.empty() || !query.orderBy.empty())
    return id;
  const auto keep=preservedOuterScan(plan.nodes.at(project.inputs.front()),query.id,true);
  if (!keep) return id;
  for (auto ref : project.rexKeys) {
    c.stop();
    const auto column = rexIsBoundScalarColumn(plan, ref);
    if (!column || !containsOutput(plan.nodes.at(*keep),*column)) return id;
  }
  auto replacement = project;
  replacement.inputs.front() = *keep;
  return append(std::move(replacement));
}

RelId HepPlanner::removeAggregateJoin(RelId id,const RelNode &top) {
  using namespace compiler;
  if (!postgresSemantics || top.inputs.size()!=1 ||
      (top.kind!=RelKind::Project && !(top.kind==RelKind::Aggregate && top.distinct)))
    return id;
  const auto &q=modelQuery(plan,top.query);
  if (q.kind!=StatementKind::Select || q.where || q.having || !q.groupingSets.empty() ||
      std::any_of(q.orderBy.begin(),q.orderBy.end(),[&](const auto &key) {
        return !q.expressions.at(key.expression).outputColumn;
      }))
    return id;
  const bool deduplicate=top.kind==RelKind::Aggregate;
  auto child=plan.nodes.at(top.inputs.front());
  if (child.query!=q.id || child.inputs.size()!=1 || child.distinct ||
      child.kind!=(deduplicate?RelKind::Project:RelKind::Aggregate))
    return id;
  const auto &projection=deduplicate?child:top;
  if (projection.rexKeys.empty() || projection.rexKeys.size()!=projection.outputs.size() ||
      projection.rexKeys.size()>128)
    return id;
  const auto keep=preservedOuterScan(plan.nodes.at(child.inputs.front()),q.id,false);
  if (!keep || properties(*keep).mayHaveEffects) return id;
  const auto &scan=plan.nodes.at(*keep);
  const auto keptColumn=[&](RexId ref) {
    const auto column=rexIsBoundScalarColumn(plan,ref);
    return column && containsOutput(scan,*column) &&
           signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,ref)));
  };
  if (!deduplicate) {
    for (auto key:child.rexKeys) {
      c.stop();
      if (const auto outCol=rexOutputColumnOrdinal(plan,key); outCol && *outCol<projection.rexKeys.size())
        key=projection.rexKeys[*outCol];
      if (!keptColumn(key)) return id;
    }
  }
  for (auto ref:projection.rexKeys) {
    c.stop();
    if (keptColumn(ref)) continue;
    const auto cs=rexCallSummary(plan,ref);
    if (deduplicate || !cs || rexExprKind(plan,ref)!=ModelExprKind::Call || cs->argCount!=1 ||
        !keptColumn(rexForOperand(plan,ref,0)) ||
        !rexIsNativeCatalogRoutine(plan,ref,RoutineKind::Aggregate,true))
      return id;
    const auto native=builtinOperator(plan.program.sourceDialect,cs->name,cs->nameQuoted,1);
    if (!native || (native->name!="MIN" && native->name!="MAX" &&
                    !(cs->distinct && (native->name=="COUNT" || native->name=="SUM"))))
      return id;
  }
  child.inputs.front()=*keep;
  if (!deduplicate) child.outputs=scan.outputs;
  auto result=top;
  result.inputs.front()=append(std::move(child));
  return append(std::move(result));
}

RelId HepPlanner::removeChainedOuterInput(RelId id,RelNode project,bool aggregated) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>64 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  const auto &query=modelQuery(plan,project.query);
  if (!query.catalogChecked || query.where || query.having || query.selectInto ||
      !query.groupingSets.empty() ||
      std::any_of(query.orderBy.begin(),query.orderBy.end(),[&](const auto &item) {
        return !query.expressions.at(item.expression).outputColumn;
      }))
    return id;
  auto source=project.inputs.front();
  std::optional<RelNode> group;
  if (aggregated) {
    const auto &child=plan.nodes.at(source);
    if (child.kind!=RelKind::Aggregate || child.distinct || child.inputs.size()!=1 ||
        child.query!=project.query || child.rexKeys.size()>64 || !child.rexGroupingSets.empty())
      return id;
    group=child;
    source=child.inputs.front();
  }
  auto join=plan.nodes.at(source);
  if (join.kind!=RelKind::Join || join.join!=JoinKind::Left || join.query!=query.id ||
      join.distinct || join.fixedOrder || join.correlated || join.inputs.size()!=2 ||
      join.rexPredicates.empty() || join.rexPredicates.size()>64)
    return id;
  const auto &nested=plan.nodes.at(join.inputs.front());
  if (nested.kind!=RelKind::Join || nested.join!=JoinKind::Left || nested.correlated ||
      nested.inputs.size()!=2 || !preservedOuterScan(nested,query.id,true))
    return id;
  const auto &drop=plan.nodes.at(nested.inputs.back());
  if (drop.outputs.empty()) return id;
  const auto unused=drop.outputs.front().table;
  if (unused>=query.tables.size() || !query.tables[unused].definition ||
      !query.tables[unused].definition->rowSecurityDisabledKnown ||
      !query.tables[unused].definition->noDescendantsKnown)
    return id;
  const auto &left=plan.nodes.at(nested.inputs.front()), &right=plan.nodes.at(join.inputs.back());
  const auto kept=[&](const ColumnRef &col) {
    return col.query==query.id && (containsOutput(left,col) || containsOutput(right,col));
  };
  const auto keptField=[&](RexId ref) {
    if (const auto outCol=rexOutputColumnOrdinal(plan,ref); outCol && rexBelongsToQuery(plan,ref,query.id) && *outCol<query.projections.size())
      ref=rexForModelExpr(plan,query.id,query.projections[*outCol].expression);
    const auto col=rexIsBoundScalarColumn(plan,ref);
    return col && kept(*col);
  };
  for (auto ref:join.rexPredicates) {
    c.stop();
    const auto fields=totalPredicateColumns(plan,ref);
    if (!rexBelongsToQuery(plan,ref,query.id) || !fields || !std::all_of(fields->begin(),fields->end(),kept))
      return id;
  }
  if (group)
    for (auto ref:group->rexKeys)
      if (!keptField(ref)) return id;
  for (auto ref:project.rexKeys) {
    c.stop();
    if (keptField(ref)) continue;
    const auto cs=rexCallSummary(plan,ref);
    if (!group || !rexBelongsToQuery(plan,ref,query.id) || !cs || rexExprKind(plan,ref)!=ModelExprKind::Call ||
        cs->isWindow || cs->argCount!=1 || !rexIsNativeCatalogRoutine(plan,ref,RoutineKind::Aggregate,true))
      return id;
    const auto op=builtinOperator(plan.program.sourceDialect,cs->name,cs->nameQuoted,1);
    if (!op || op->kind!=RoutineKind::Aggregate ||
        (op->name!="COUNT" && op->name!="SUM" && op->name!="MIN" && op->name!="MAX" && op->name!="AVG"))
      return id;
    const RexId arg=rexForOperand(plan,ref,0);
    if (op->name=="COUNT" && !cs->distinct && rexIsBareStar(plan,arg)) continue;
    if (!keptField(arg)) return id;
  }
  join.inputs.front()=nested.inputs.front();
  join.outputs=left.outputs;
  join.outputs.insert(join.outputs.end(),right.outputs.begin(),right.outputs.end());
  if (group) group->outputs=join.outputs;
  auto remaining=append(std::move(join));
  if (group) {
    group->inputs={remaining};
    remaining=append(std::move(*group));
  }
  project.inputs={remaining};
  return append(std::move(project));
}

RelId HepPlanner::trimJoinInputs(RelId id,const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>128 ||
      project.rexKeys.size()!=project.outputs.size()) return id;
  auto join=plan.nodes.at(project.inputs.front());
  if (join.kind!=RelKind::Join || join.query!=project.query || join.inputs.size()!=2 ||
      join.fixedOrder || join.correlated || join.distinct || join.rexPredicates.size()>64)
    return id;
  const auto &q=modelQuery(plan,project.query);
  // The adjacent top-N rule operates on the original scans. Its local
  // prefix is a stronger reduction than a projection alone.
  if (!q.catalogChecked || q.tables.size()!=2 || q.limit || q.offset) return id;
  const auto &left=plan.nodes.at(join.inputs[0]);
  const auto &right=plan.nodes.at(join.inputs[1]);
  const std::array<const RelNode *,2> children{&left,&right};
  std::array<const RelNode *,2> scans{};
  for (std::size_t i=0;i<children.size();++i) {
    const auto &input=*children[i];
    const auto &scan=input.kind==RelKind::Filter && input.inputs.size()==1
        ?plan.nodes.at(input.inputs.front()):input;
    if (scan.kind!=RelKind::Scan || scan.query!=q.id || input.query!=q.id ||
        !scan.table || *scan.table>=q.tables.size() || scan.outputs.size()>256 ||
        !columns(scan.outputs,input.outputs))
      return id;
    const auto &def=q.tables[*scan.table].definition;
    if (!def || def->kind!=ObjectKind::Table || !def->complete || !def->arityKnown)
      return id;
    scans[i]=&scan;
  }
  if (scans[0]->table==scans[1]->table) return id;

  std::array<std::map<std::size_t,RexId>,2> needed;
  const auto require=[&](RexId ref) {
    const auto field=rexIsBoundScalarColumn(plan,ref);
    if (!field || field->query!=q.id) return false;
    const auto bi=rexBindingInfo(plan,ref); if (!bi) return false;
    const auto column=bi->column;
    const std::size_t side=field->table==scans[0]->table?0:1;
    const auto &scan=*scans[side];
    if (field->table!=scan.table || column>=scan.outputs.size() ||
        !same(scan.outputs[column],*field)) return false;
    if (needed[side].try_emplace(column,ref).second)
      c.charge(sizeof(column)+sizeof(ref)+3*sizeof(void *));
    return true;
  };
  for (auto ref:project.rexKeys) {
    c.stop();
    if (!require(ref)) return id;
  }
  for (const auto &item:q.orderBy) {
    const auto &order=q.expressions.at(item.expression);
    if (order.outputColumn && *order.outputColumn<project.rexKeys.size()) continue;
    const auto orderColumn=boundScalarColumn(plan,rexForModelExpr(plan,q.id,item.expression));
    if (!orderColumn || std::none_of(project.rexKeys.begin(),project.rexKeys.end(),[&](auto ref) {
           const auto selected=boundScalarColumn(plan,ref);
           return selected && same(*selected,*orderColumn);
         })) return id;
  }
  for (auto ref:join.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan,ref,q.id) || !integerEqualityColumns(plan,ref,IntegerEquality::ExactSigned) ||
        !require(rexForOperand(plan,ref,0)) || !require(rexForOperand(plan,ref,1)))
      return id;
  }
  if (needed[0].empty() || needed[1].empty() ||
      (needed[0].size()==left.outputs.size() && needed[1].size()==right.outputs.size()))
    return id;

  join.outputs.clear();
  for (std::size_t i=0;i<needed.size();++i) {
    if (needed[i].size()!=plan.nodes.at(join.inputs[i]).outputs.size()) {
      RelNode projection;
      projection.kind=RelKind::Project;
      projection.query=q.id;
      projection.origin=join.origin;
      projection.inputs={join.inputs[i]};
      for (const auto &[column,ref]:needed[i]) {
        projection.outputs.push_back(plan.nodes.at(join.inputs[i]).outputs[column]);
        projection.rexKeys.push_back(ref);
      }
      join.inputs[i]=append(std::move(projection));
    }
    const auto &projected=plan.nodes.at(join.inputs[i]).outputs;
    join.outputs.insert(join.outputs.end(),projected.begin(),projected.end());
  }
  auto result=project;
  result.inputs={append(std::move(join))};
  return append(std::move(result));
}

RelId HepPlanner::trimUnaryInput(RelId id,const RelNode &project,RelKind operation) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>128 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto middle=plan.nodes.at(project.inputs.front());
  if (middle.kind!=operation || middle.query!=project.query || middle.inputs.size()!=1 ||
      (operation!=RelKind::Aggregate && !middle.rexKeys.empty()) ||
      middle.distinct || middle.rexKeys.size()>128 || middle.rexPredicates.size()>384)
    return id;
  const auto source=middle.inputs.front();
  const auto &scan=plan.nodes.at(source);
  if (scan.kind!=RelKind::Scan || scan.query!=project.query || !scan.table ||
      scan.outputs.size()>256 || !columns(scan.outputs,middle.outputs) ||
      properties(source).mayHaveEffects)
    return id;
  const auto &q=modelQuery(plan,project.query);
  if (std::any_of(q.orderBy.begin(),q.orderBy.end(),[&](const auto &item) {
        return !q.expressions.at(item.expression).outputColumn;
      }))
    return id;
  std::map<std::size_t,RexId> needed;
  std::set<compiler::ExprId> seen;
  std::vector<RexId> work=project.rexKeys;
  work.insert(work.end(),middle.rexPredicates.begin(),middle.rexPredicates.end());
  work.insert(work.end(),middle.rexKeys.begin(),middle.rexKeys.end());
  for (const auto &group:middle.rexGroupingSets) {
    if (group.size()>512 || work.size()>512-group.size()) return id;
    work.insert(work.end(),group.begin(),group.end());
  }
  while (!work.empty()) {
    c.stop();
    const auto ref=work.back();
    work.pop_back();
    if (!rexHasProvenance(plan, ref)) {
      const auto &rn = plan.rex.get(ref);
      if (rn.kind == RexKind::InputRef && rn.inputOrdinal < scan.outputs.size() && (!rn.column || same(*rn.column, scan.outputs[rn.inputOrdinal]))) { needed.emplace(rn.inputOrdinal, ref); continue; }
      if (rn.kind == RexKind::Null || rn.kind == RexKind::Boolean || rn.kind == RexKind::Int64 || rn.kind == RexKind::Double || rn.kind == RexKind::String || rn.kind == RexKind::Parameter) continue;
      if (rn.kind == RexKind::Binary || rn.kind == RexKind::Unary || rn.kind == RexKind::And || rn.kind == RexKind::Or || rn.kind == RexKind::Not || rn.kind == RexKind::IsNull || rn.kind == RexKind::IsNotNull || rn.kind == RexKind::InList || rn.kind == RexKind::Cast) { work.insert(work.end(), rn.args.begin(), rn.args.end()); continue; }
      return id;
    }
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq!=q.id) return id;
    if (!seen.insert(re).second) continue;
    if (seen.size()>512) return id;
    c.charge(sizeof(ExprId)+sizeof(RexId)+4*sizeof(void *));
    const auto &value=q.expressions.at(re);
    if (value.query || value.localSymbol || value.outputColumn) return id;
    if (value.kind==ModelExprKind::Name) {
      const auto field=boundScalarColumn(plan,ref);
      if (!field || field->table!=scan.table || value.binding->column>=scan.outputs.size() ||
          !same(*field,scan.outputs[value.binding->column]))
        return id;
      if (needed.emplace(value.binding->column,ref).second)
        c.charge(sizeof(std::size_t)+sizeof(RexId)+4*sizeof(void *));
    } else if (value.kind==ModelExprKind::Star && !value.name.empty()) {
      return id; // Whole-row arguments can depend on columns outside the list.
    }
    if (value.operands.size()>512-work.size()) return id;
    for (auto operand:value.operands) work.push_back(rexForChildExpr(plan,ref,operand));
  }
  if (needed.empty() || needed.size()==scan.outputs.size()) return id;
  RelNode narrow;
  narrow.kind=RelKind::Project;
  narrow.query=q.id;
  narrow.origin=middle.origin;
  narrow.inputs={source};
  std::vector<RexId> remap;
  if (!middle.rexPredicates.empty())
    remap.assign(scan.outputs.size(), 0);
  for (const auto &[column,ref]:needed) {
    if (!middle.rexPredicates.empty() && column < remap.size()) {
      RexNode mapped;
      mapped.kind = RexKind::InputRef;
      mapped.inputOrdinal = narrow.outputs.size();
      mapped.column = scan.outputs[column];
      mapped.sqlType = rexExprSqlType(plan, ref);
      mapped.origin = middle.origin;
      remap[column] = plan.rex.add(std::move(mapped));
    }
    narrow.outputs.push_back(scan.outputs[column]);
    narrow.rexKeys.push_back(ref);
  }
  if (!middle.rexPredicates.empty()) {
    for (RexId &rid : middle.rexPredicates)
      rid = plan.rex.substituteInputs(rid, remap, false);
  }
  middle.outputs=narrow.outputs;
  middle.inputs={append(std::move(narrow))};
  auto result=project;
  result.inputs={append(std::move(middle))};
  return append(std::move(result));
}

RelId HepPlanner::trimCorrelateInputs(RelId id,const RelNode &project) {
  using namespace compiler;
  if (!postgresSemantics || project.kind!=RelKind::Project ||
      project.inputs.size()!=1 || project.rexKeys.empty() || project.rexKeys.size()>128 ||
      project.rexKeys.size()!=project.outputs.size())
    return id;
  auto correlate=plan.nodes.at(project.inputs.front());
  if (correlate.kind!=RelKind::Correlate || correlate.query!=project.query ||
      correlate.inputs.size()!=2 || correlate.distinct || !correlate.rexPredicates.empty() ||
      (correlate.join!=JoinKind::Cross && correlate.join!=JoinKind::Left))
    return id;
  auto &owner=plan.program.queries.at(project.query-1);
  const auto &left=plan.nodes.at(correlate.inputs[0]), &right=plan.nodes.at(correlate.inputs[1]);
  const std::array<const RelNode *,2> sources{&left,&right};
  if (!owner.catalogChecked || left.kind!=RelKind::Scan || right.kind!=RelKind::Subquery ||
      right.materialized || left.query!=owner.id || right.query!=owner.id ||
      !left.table || !right.table || left.table==right.table ||
      left.outputs.size()>256 || right.outputs.size()>256 ||
      std::any_of(owner.orderBy.begin(),owner.orderBy.end(),[&](const auto &key) {
        return !owner.expressions.at(key.expression).outputColumn;
      }))
    return id;
  std::array<std::map<std::size_t,RexId>,2> required;
  const auto require=[&](RexId ref,std::size_t side) {
    const auto &source=*sources[side];
    const auto col=scopedScalarColumn(plan,ref,owner.id);
    if (!col || col->table!=source.table) return false;
    const auto bi=rexBindingInfo(plan,ref); if (!bi) return false;
    const auto ordinal=bi->column;
    if (ordinal>=source.outputs.size() || !same(*col,source.outputs[ordinal])) return false;
    if (required[side].emplace(ordinal,ref).second)
      c.charge(sizeof(std::size_t)+sizeof(RexId)+4*sizeof(void *));
    return true;
  };
  for (auto ref:project.rexKeys) {
    c.stop();
    if (!rexBelongsToQuery(plan,ref,owner.id) || (!require(ref,0) && !require(ref,1))) return id;
  }
  // Any nested query may read a column through its enclosing LATERAL
  // frame, even when the immediate right projection never uses it.
  std::size_t visits=0;
  for (const auto &child:plan.program.queries) {
    if (child.id==owner.id || !child.scope.parent) continue;
    for (std::size_t i=1;i<child.expressions.size();++i) {
      c.stop();
      if (++visits>65536) return id;
      const auto &value=child.expressions[i];
      if ((value.kind==ModelExprKind::Star && !value.name.empty()) ||
          std::any_of(value.extraOrEmpty().coalescedBindings.begin(),value.extraOrEmpty().coalescedBindings.end(),[&](const auto &col) {
            return col.scope==owner.id && col.table==left.table;
          }))
        return id;
      if (value.binding && value.binding->scope==owner.id && value.binding->table==left.table &&
          !require(rexForModelExpr(plan,child.id,static_cast<ExprId>(i)),0))
        return id;
    }
  }
  const auto narrower=[&](std::size_t side) {
    return !required[side].empty() && required[side].size()<sources[side]->outputs.size();
  };
  if ((!narrower(0) && !narrower(1)) ||
      owner.expressions.size()+required[0].size()>c.options.maxNodes)
    return id;
  // Hold output copies while appending new nodes to the owning DAG.
  const std::array originalOutputs{left.outputs,right.outputs};
  const std::array<bool,2> trim{narrower(0),narrower(1)};
  correlate.outputs.clear();
  for (std::size_t side=0;side<2;++side) {
    if (trim[side]) {
      RelNode narrowed;
      narrowed.kind=RelKind::Project;
      narrowed.query=owner.id;
      narrowed.origin=correlate.origin;
      narrowed.inputs={correlate.inputs[side]};
      for (const auto &[column,expression]:required[side]) {
        auto ref=expression;
        if (!rexBelongsToQuery(plan,ref,owner.id)) {
          const auto newId=rexCloneForQuery(plan,owner.id,ref);
          c.charge(sizeof(ModelExpression)+rexExprName(plan,ref).size()*32);
          ref=rexForModelExpr(plan,owner.id,newId);
        }
        narrowed.outputs.push_back(originalOutputs[side][column]);
        narrowed.rexKeys.push_back(ref);
      }
      correlate.inputs[side]=append(std::move(narrowed));
    }
    const auto &outputs=plan.nodes.at(correlate.inputs[side]).outputs;
    correlate.outputs.insert(correlate.outputs.end(),outputs.begin(),outputs.end());
  }
  auto result=project;
  result.inputs={append(std::move(correlate))};
  return append(std::move(result));
}

RelId HepPlanner::pushAggregateFilter(RelId id, const RelNode &filter, RelNode aggregate) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      filter.kind != RelKind::Filter || filter.rexPredicates.empty() ||
      aggregate.kind != RelKind::Aggregate || aggregate.query != filter.query || aggregate.distinct ||
      aggregate.rexKeys.empty() || !aggregate.rexGroupingSets.empty() || aggregate.inputs.size() != 1)
    return id;
  const auto input = aggregate.inputs.front();
  const auto &scan = plan.nodes.at(input);
  if (scan.kind != RelKind::Scan || scan.query != aggregate.query || !scan.table ||
      !columns(filter.outputs, scan.outputs) || properties(input).mayHaveEffects)
    return id;
  const auto &q = modelQuery(plan, filter.query);
  if (q.kind != StatementKind::Select || !q.having)
    return id;

  std::set<std::string> grouped;
  for (auto key : aggregate.rexKeys) {
    c.stop();
    if (const auto outCol=rexOutputColumnOrdinal(plan,key); outCol && *outCol<q.projections.size())
      key=rexForModelExpr(plan,q.id,q.projections[*outCol].expression);
    const auto col = rexIsBoundScalarColumn(plan, key);
    if (!col || col->query != q.id || col->table != *scan.table) return id;
    grouped.insert(col->name);
  }
  const auto isGrouped = [&](const ColumnRef &col) {
    return col.query == q.id && col.table == *scan.table && grouped.count(col.name);
  };
  const auto safeOutput = [&](RexId ref) {
    if (auto col = rexIsBoundScalarColumn(plan, ref)) return isGrouped(*col);
    const auto cs = rexCallSummary(plan, ref);
    if (!cs || rexExprKind(plan, ref) != ModelExprKind::Call ||
        !rexIsNativeCatalogRoutine(plan, ref, RoutineKind::Aggregate, true) ||
        cs->isWindow || cs->distinct || cs->argCount != 1)
      return false;
    const auto builtin = builtinOperator(plan.program.sourceDialect, cs->name, cs->nameQuoted, 1);
    const auto [rq, re] = rexProvenance(plan, ref);
    const auto &argument = q.expressions.at(modelQuery(plan, rq).expressions.at(re).operands.front());
    return builtin && builtin->name == "COUNT" && argument.kind == ModelExprKind::Star && argument.name.size() <= 1;
  };
  for (const auto &projection : q.projections) {
    c.stop();
    if (!safeOutput(rexForModelExpr(plan, q.id, projection.expression))) return id;
  }
  for (const auto &order : q.orderBy) {
    c.stop();
    const auto &orderKey = q.expressions.at(order.expression);
    const auto expr = orderKey.outputColumn && *orderKey.outputColumn < q.projections.size() ?
        q.projections[*orderKey.outputColumn].expression : order.expression;
    if (!safeOutput(rexForModelExpr(plan, q.id, expr))) return id;
  }
  for (auto predicate : filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan, predicate, q.id)) return id;
    const auto refs = totalPredicateColumns(plan, predicate);
    if (!refs || refs->empty() || !std::all_of(refs->begin(), refs->end(), isGrouped))
      return id;
  }
  auto early = filter;
  early.inputs = {input};
  aggregate.inputs = {append(std::move(early))};
  return append(std::move(aggregate));
}

RelId HepPlanner::pushUnpivotFilter(RelId id,const RelNode &filter,RelNode unpivot) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      filter.kind!=RelKind::Filter || filter.rexPredicates.empty() ||
      unpivot.kind!=RelKind::Unpivot || unpivot.query!=filter.query ||
      unpivot.inputs.size()!=1 || !unpivot.table) return id;
  const auto &q=modelQuery(plan,unpivot.query);
  if (*unpivot.table>=q.tables.size()) return id;
  const auto &binding=q.tables[*unpivot.table];
  const auto &shape=binding.unpivot;
  const auto source=unpivot.inputs.front();
  const auto &input=plan.nodes.at(source);
  if (!shape || !binding.definition || !binding.definition->complete ||
      !binding.unpivotInput || properties(source).mayHaveEffects ||
      unpivot.outputs.size()!=binding.definition->columns.size() ||
      unpivot.outputs.size()!=shape->retainedOrdinals.size()+shape->descriptors.size()+shape->measures.size())
    return id;
  for (std::size_t i=shape->retainedOrdinals.size()+shape->descriptors.size();i<unpivot.outputs.size();++i) {
    c.stop();
    const auto &type=binding.definition->columns[i].sqlType;
    if (!type || !signedIntegerBits(*type)) return id;
  }
  std::set<std::string> retained;
  for (std::size_t i=0;i<shape->retainedOrdinals.size();++i) {
    c.stop();
    const auto position=shape->retainedOrdinals[i];
    const auto &out=unpivot.outputs[i];
    if (position>=input.outputs.size() || !same(out,input.outputs[position]) ||
        out.query!=q.id || out.table!=*unpivot.table || !retained.insert(out.name).second) return id;
  }
  auto early=filter;
  early.inputs={source};
  early.outputs=input.outputs;
  early.rexPredicates.clear();
  auto residual=filter;
  residual.rexPredicates.clear();
  for (auto predicate:filter.rexPredicates) {
    c.stop();
    const auto refs=rexBelongsToQuery(plan,predicate,q.id)?totalPredicateColumns(plan,predicate):std::nullopt;
    const bool safe=refs && !refs->empty() && std::all_of(refs->begin(),refs->end(),[&](const auto &field) {
      return field.query==q.id && field.table==*unpivot.table && retained.count(field.name);
    });
    (safe?early.rexPredicates:residual.rexPredicates).push_back(predicate);
  }
  if (early.rexPredicates.empty()) return id;
  unpivot.inputs={append(std::move(early))};
  const auto expanded=append(std::move(unpivot));
  if (residual.rexPredicates.empty()) return expanded;
  residual.inputs={expanded};
  return append(std::move(residual));
}

RelId HepPlanner::pushCorrelateFilter(RelId id,const RelNode &filter,RelNode correlate) {
  using namespace compiler;
  if (!postgresSemantics || filter.kind!=RelKind::Filter ||
      filter.rexPredicates.empty() || filter.rexPredicates.size()>64 ||
      correlate.kind!=RelKind::Correlate || correlate.query!=filter.query || !correlate.correlated ||
      correlate.inputs.size()!=2 || correlate.distinct || !correlate.rexPredicates.empty() ||
      (correlate.join!=JoinKind::Cross && correlate.join!=JoinKind::Left))
    return id;
  const auto &left=plan.nodes.at(correlate.inputs[0]), &right=plan.nodes.at(correlate.inputs[1]);
  if (left.query!=filter.query || right.kind!=RelKind::Subquery ||
      properties(correlate.inputs[0]).mayHaveEffects || properties(correlate.inputs[1]).mayHaveEffects)
    return id;

  c.charge(2*filter.rexPredicates.size()*sizeof(RexId));
  std::vector<RexId> early,residual;
  for (auto predicate:filter.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(plan,predicate,filter.query)) return id;
    const auto refs=totalPredicateColumns(plan,predicate);
    if (!refs) return id;
    auto &target=!refs->empty() &&
        std::all_of(refs->begin(),refs->end(),[&](const auto &field) {
          return containsOutput(left,field);
        }) ? early : residual;
    target.push_back(predicate);
  }
  if (early.empty()) return id;

  auto leftFilter=filter;
  leftFilter.inputs={correlate.inputs[0]};
  leftFilter.outputs=left.outputs;
  leftFilter.rexPredicates=std::move(early);
  correlate.inputs[0]=append(std::move(leftFilter));
  const auto pushed=append(std::move(correlate));
  if (residual.empty()) return pushed;
  auto result=filter;
  result.inputs={pushed};
  result.rexPredicates=std::move(residual);
  return append(std::move(result));
}

RelId HepPlanner::deriveJoinNullFilters(RelId id, RelNode join) {
  using namespace compiler;
  if (!postgresSemantics || join.kind != RelKind::Join ||
      join.inputs.size() != 2 || join.fixedOrder || join.distinct || join.correlated ||
      join.rexPredicates.empty() || join.rexPredicates.size() > 64 ||
      (join.join != JoinKind::Inner && join.join != JoinKind::Left && join.join != JoinKind::Right)) return id;
  const auto &lhs = plan.nodes.at(join.inputs[0]);
  const auto &rhs = plan.nodes.at(join.inputs[1]);
  auto &q = plan.program.queries.at(join.query - 1);
  if (!q.catalogChecked || lhs.kind != RelKind::Scan || rhs.kind != RelKind::Scan ||
      !lhs.table || !rhs.table || lhs.query != q.id || rhs.query != q.id || lhs.table == rhs.table) return id;
  const auto &leftFacts = properties(join.inputs[0]), &rightFacts = properties(join.inputs[1]);
  if (leftFacts.mayHaveEffects || rightFacts.mayHaveEffects) return id;
  const std::array available{&leftFacts.nonNullColumns, &rightFacts.nonNullColumns};
  std::array<std::map<std::size_t,RexId>,2> filters;
  for (const auto ref : join.rexPredicates) {
    c.stop();
    const auto equality = integerEqualityColumns(plan, ref, IntegerEquality::ExactSigned);
    const auto [rq, re] = rexProvenance(plan, ref);
    if (rq != q.id || !equality) return id;
    const bool reversed = equality->first.table == *rhs.table && equality->second.table == *lhs.table;
    if (!reversed && !(equality->first.table == *lhs.table && equality->second.table == *rhs.table)) return id;
    const auto &condition = q.expressions.at(re);
    const auto record = [&](std::size_t side, const ColumnRef &column, ExprId expression) {
      const auto &facts = *available[side];
      if (std::any_of(facts.begin(), facts.end(), [&](const auto &known) { return same(known,column); })) return;
      const auto &bound = *q.expressions.at(expression).binding;
      if (filters[side].emplace(bound.column, rexForModelExpr(plan, q.id, expression)).second)
        c.charge(sizeof(std::pair<std::size_t,RexId>) + 4 * sizeof(void *));
    };
    if (join.join != JoinKind::Left)
      record(0, reversed ? equality->second : equality->first, condition.operands[reversed ? 1 : 0]);
    if (join.join != JoinKind::Right)
      record(1, reversed ? equality->first : equality->second, condition.operands[reversed ? 0 : 1]);
  }
  if (filters[0].empty() && filters[1].empty()) return id;
  if (q.expressions.size() + filters[0].size() + filters[1].size() > c.options.maxNodes) return id;
  const auto boolean = plan.program.types.intern(categoryType(ValueType::Boolean, Nullability::NotNull));
  for (std::size_t i = 0; i < filters.size(); ++i) {
    if (filters[i].empty()) continue;
    RelNode filter;
    filter.kind = RelKind::Filter;
    filter.query = q.id;
    filter.origin = join.origin;
    filter.inputs = {join.inputs[i]};
    filter.outputs = plan.nodes.at(join.inputs[i]).outputs;
    for (const auto &item : filters[i]) {
      c.stop();
      ModelExpression test;
      test.kind = ModelExprKind::IsNull;
      test.value = "IS NOT NULL";
      test.origin = rexExprOrigin(plan, item.second);
      test.type = ValueType::Boolean;
      test.sqlType = boolean;
      test.operands = {rexProvenance(plan, item.second).second};
      c.charge(sizeof(test) + test.value.size() + sizeof(ExprId));
      const auto newId = static_cast<ExprId>(q.expressions.size());
      q.expressions.push_back(std::move(test));
      filter.rexPredicates.push_back(rexForModelExpr(plan, q.id, newId));
    }
    join.inputs[i] = append(std::move(filter));
  }
  return append(std::move(join));
}

std::optional<JoinComparison> HepPlanner::transitiveComparison(RexId ref) {
  using namespace compiler;
  const auto [qid, eid] = rexProvenance(plan, ref);
  if (!qid || !postgresOperatorsUnshadowed(plan, qid)) return {};
  const auto &expr = modelQuery(plan, qid).expressions.at(eid);
  const auto &op = expr.value;
  if (expr.kind != ModelExprKind::Binary || expr.operands.size() != 2 ||
      (op != "=" && op != "<" && op != "<=" && op != ">" && op != ">=")) return {};
  for (unsigned i = 0; i != 2; ++i) {
    const RexId key = rexForChildExpr(plan, ref, expr.operands[i]);
    const RexId literal = rexForChildExpr(plan, ref, expr.operands[1 - i]);
    auto column = rexIsBoundScalarColumn(plan, key);
    if (!column || !rexSignedIntBits(plan, key)) continue;
    const auto number = rexIsExactIntLiteral(plan, literal);
    if (!number) continue;
    auto operation = op;
    if (i && op != "=") operation.front() = op.front() == '<' ? '>' : '<';
    return JoinComparison{std::move(*column), std::move(operation), *number, rexProvenance(plan, literal).second, expr.origin, expr.sqlType};
  }
  return {};
}

bool HepPlanner::totalTransitivePredicates(const std::vector<RexId> &terms, compiler::QueryId query) {
  return terms.size() <= 32 && std::all_of(terms.begin(), terms.end(), [&](auto term) {
    c.stop();
    return rexBelongsToQuery(plan, term, query) &&
           (totalPredicateColumns(plan, term).has_value() || transitiveComparison(term).has_value());
  });
}

std::optional<std::size_t> HepPlanner::transitiveBaseTable(RelId input, const compiler::ModelStatement &q) {
  const auto &scan = plan.nodes.at(input);
  if (scan.kind != RelKind::Scan || scan.scanSource != ScanSource::BaseTable || scan.query != q.id ||
      !scan.table || *scan.table >= q.tables.size() || !scan.inputs.empty() || !scan.rexPredicates.empty() ||
      scan.sampling || properties(input).mayHaveEffects)
    return {};
  const auto &table = q.tables[*scan.table].definition;
  if (!table || !table->complete || !table->arityKnown ||
      !table->rowSecurityDisabledKnown || !table->noDescendantsKnown)
    return {};
  return scan.table;
}

bool HepPlanner::canSkipEmptyFilteredScan(const RelNode &filter) {
  if (!postgresSemantics ||
      !compiler::usesCoreSqlGrammar(plan.program.sourceExtension) ||
      filter.kind != RelKind::Filter || filter.inputs.size() != 1 ||
      filter.rexPredicates.empty() || filter.rexPredicates.size() > 32) return false;
  const auto &q = modelQuery(plan, filter.query);
  if (!transitiveBaseTable(filter.inputs.front(), q)) return false;
  auto pending = filter.rexPredicates;
  std::size_t visits = 0;
  while (!pending.empty()) {
    c.stop();
    if (++visits > 128) return false;
    const auto ref = pending.back();
    pending.pop_back();
    const auto [rq, re] = rexProvenance(plan, ref); if (rq != filter.query) return false;
    if (totalPredicateColumns(plan, ref) || totalPostgresIntegerSearch(plan, ref)) continue;
    const auto &expression = q.expressions.at(re);
    const bool logical = expression.kind == compiler::ModelExprKind::Binary && expression.operands.size() == 2 &&
        (expression.value == "AND" || expression.value == "OR");
    const bool negated = expression.kind == compiler::ModelExprKind::Unary && expression.operands.size() == 1 &&
        expression.value == "NOT";
    if (!logical && !negated) return false;
    for (const auto term : expression.operands) pending.push_back(rexForChildExpr(plan, ref, term));
  }
  return true;
}

RelId HepPlanner::filterInferredJoinInput(RelId input, compiler::ModelStatement &q, compiler::SourceRange origin,
                               const std::vector<JoinInference> &inferred) {
  using namespace compiler;
  if (inferred.empty()) return input;
  RelNode filter;
  filter.kind = RelKind::Filter;
  filter.query = q.id;
  filter.origin = origin;
  filter.inputs = {input};
  filter.outputs = plan.nodes.at(input).outputs;
  for (const auto &condition : inferred) {
    ModelExpression expression;
    expression.kind = ModelExprKind::Binary;
    expression.type = ValueType::Boolean;
    expression.sqlType = condition.condition.type;
    expression.value = condition.condition.operation;
    expression.origin = condition.condition.origin;
    expression.operands = {condition.key, condition.condition.literal};
    c.charge(sizeof(expression) + expression.value.size() + 2 * sizeof(ExprId));
    const auto newId = static_cast<ExprId>(q.expressions.size());
    q.expressions.push_back(std::move(expression));
    filter.rexPredicates.push_back(rexForModelExpr(plan, q.id, newId));
  }
  return append(std::move(filter));
}

RelId HepPlanner::pushTransitiveInnerGraph(RelId id, compiler::ModelStatement &q) {
  using namespace compiler;
  std::vector<RelId> pending{id}, traversal;
  std::set<RelId> seen;
  std::map<std::size_t, RelId> scans;
  std::size_t predicateCount = 0;
  while (!pending.empty()) {
    c.stop();
    const auto nodeId = pending.back();
    pending.pop_back();
    if (traversal.size() >= 40 || !seen.insert(nodeId).second) return id;
    traversal.push_back(nodeId);
    const auto &node = plan.nodes.at(nodeId);
    if (node.query != q.id || node.fixedOrder || node.distinct || node.correlated) return id;
    if (node.kind == RelKind::Scan) {
      const auto table = transitiveBaseTable(nodeId, q);
      if (!table || scans.size() >= 6 || !scans.emplace(*table, nodeId).second) return id;
      continue;
    }
    if (node.kind == RelKind::Join) {
      if (node.join != JoinKind::Inner || node.inputs.size() != 2) return id;
    } else if (node.kind != RelKind::Filter || node.inputs.size() != 1) {
      return id;
    }
    predicateCount += node.rexPredicates.size();
    if (predicateCount > 64 || !totalTransitivePredicates(node.rexPredicates, q.id)) return id;
    pending.insert(pending.end(), node.inputs.rbegin(), node.inputs.rend());
  }
  if (scans.size() < 3) return id;
  c.charge(traversal.size() * 8 * sizeof(RelId) + predicateCount * sizeof(RexId));

  using MemberKey = std::pair<std::size_t, std::string>;
  struct Member {
    ColumnRef column;
    ExprId expression;
    std::size_t parent;
  };
  std::map<MemberKey, std::size_t> positions;
  std::vector<Member> members;
  const auto insertMember = [&](const ColumnRef &field, ExprId expression) {
    const auto [entry, inserted] = positions.emplace(MemberKey{field.table, field.name}, members.size());
    if (inserted) {
      c.charge(sizeof(Member) + sizeof(MemberKey) + 4 * sizeof(void *) + field.name.size() * 2);
      members.push_back({field, expression, entry->second});
    }
    return entry->second;
  };
  const auto root = [&](std::size_t member) {
    while (members[member].parent != member) {
      members[member].parent = members[members[member].parent].parent;
      member = members[member].parent;
    }
    return member;
  };
  std::map<RelId, std::size_t> singleTables;
  std::map<std::size_t, std::set<JoinRestriction>> known;
  std::vector<JoinComparison> facts;
  for (auto it = traversal.rbegin(); it != traversal.rend(); ++it) {
    const auto &node = plan.nodes.at(*it);
    if (node.kind == RelKind::Scan) {
      singleTables.emplace(*it, *node.table);
    } else if (node.kind == RelKind::Filter) {
      const auto child = singleTables.find(node.inputs.front());
      if (child != singleTables.end()) singleTables.emplace(*it, child->second);
    }
    const auto local = singleTables.find(*it);
    for (const auto term : node.rexPredicates) {
      c.stop();
      if (const auto eq = integerEqualityColumns(plan, term, IntegerEquality::ExactSigned);
          eq && eq->first.table != eq->second.table &&
          scans.count(eq->first.table) && scans.count(eq->second.table)) {
        const auto [tq, te] = rexProvenance(plan, term);
        const auto &expression = modelQuery(plan, tq).expressions.at(te);
        const auto left = insertMember(eq->first, expression.operands.front());
        const auto right = insertMember(eq->second, expression.operands.back());
        members[root(right)].parent = root(left);
      }
      if (auto comparison = transitiveComparison(term)) {
        if (local != singleTables.end() && local->second == comparison->column.table) {
          auto &restrictions = known[local->second];
          if (restrictions.emplace(comparison->column.name, comparison->operation, comparison->value).second)
            c.charge(sizeof(JoinRestriction) + 4 * sizeof(void *) +
                     comparison->column.name.size() + comparison->operation.size());
        }
        c.charge(sizeof(JoinComparison) + comparison->column.name.size() + comparison->operation.size());
        facts.push_back(std::move(*comparison));
      }
    }
  }
  std::map<std::size_t, std::vector<JoinInference>> inferred;
  std::size_t count = 0;
  for (const auto &fact : facts) {
    const auto source = positions.find({fact.column.table, fact.column.name});
    if (source == positions.end()) continue;
    const auto component = root(source->second);
    for (std::size_t i = 0; i < members.size(); ++i) {
      c.stop();
      const auto &member = members[i];
      if (root(i) != component) continue;
      auto &conditions = inferred[member.column.table];
      if (conditions.size() >= 16 ||
          !known[member.column.table].emplace(member.column.name, fact.operation, fact.value).second)
        continue;
      c.charge(sizeof(JoinRestriction) + sizeof(JoinInference) + 4 * sizeof(void *) +
               fact.column.name.size() + member.column.name.size() + 2 * fact.operation.size());
      conditions.push_back({member.expression, fact});
      ++count;
    }
  }
  if (!count || q.expressions.size() + count > c.options.maxNodes) return id;
  std::map<RelId, RelId> rebuilt;
  for (auto it = traversal.rbegin(); it != traversal.rend(); ++it) {
    auto node = plan.nodes.at(*it);
    auto replacement = *it;
    if (node.kind == RelKind::Scan) {
      const auto filters = inferred.find(*node.table);
      if (filters != inferred.end())
        replacement = filterInferredJoinInput(*it, q, node.origin, filters->second);
    } else {
      bool changed = false;
      for (auto &child : node.inputs) {
        const auto next = rebuilt.at(child);
        changed |= next != child;
        child = next;
      }
      if (changed) replacement = append(std::move(node));
    }
    rebuilt.emplace(*it, replacement);
  }
  return rebuilt.at(id);
}

RelId HepPlanner::pushTransitiveJoinPredicates(RelId id, const RelNode &owner) {
  using namespace compiler;
  if (!c.options.filterPushdown || !postgresSemantics ||
      !usesCoreSqlGrammar(plan.program.sourceExtension)) return id;
  const bool external = owner.kind == RelKind::Filter && owner.inputs.size() == 1;
  const auto &candidate = external ? plan.nodes.at(owner.inputs.front()) : owner;
  if (candidate.kind != RelKind::Join || candidate.query != owner.query || candidate.inputs.size() != 2 ||
      candidate.fixedOrder || candidate.distinct || candidate.correlated || candidate.rexPredicates.empty() ||
      (candidate.join != JoinKind::Inner && candidate.join != JoinKind::Left && candidate.join != JoinKind::Right)) return id;
  auto &q = plan.program.queries.at(candidate.query - 1);
  if (!q.catalogChecked) return id;
  const auto nestedJoin = [&](RelId input) {
    for (unsigned depth = 0; depth != 4; ++depth) {
      const auto &node = plan.nodes.at(input);
      if (node.kind == RelKind::Join) return true;
      if (node.kind != RelKind::Filter || node.inputs.size() != 1) return false;
      input = node.inputs.front();
    }
    return false;
  };
  if (candidate.join == JoinKind::Inner && std::any_of(candidate.inputs.begin(), candidate.inputs.end(), nestedJoin)) {
    if (const auto expanded = pushTransitiveInnerGraph(id, q); expanded != id) return expanded;
  }
  if (!totalTransitivePredicates(candidate.rexPredicates, q.id) ||
      (external && !totalTransitivePredicates(owner.rexPredicates, q.id))) return id;

  std::array<std::size_t,2> tables{};
  std::array<std::vector<RexId>,2> filters;
  for (std::size_t side = 0; side < tables.size(); ++side) {
    auto input = candidate.inputs[side];
    for (unsigned depth = 0; plan.nodes.at(input).kind == RelKind::Filter; ++depth) {
      const auto &filter = plan.nodes.at(input);
      if (depth >= 4 || filter.inputs.size() != 1 || filter.query != q.id ||
          !totalTransitivePredicates(filter.rexPredicates, q.id) ||
          filter.rexPredicates.size() + filters[side].size() > 32) return id;
      filters[side].insert(filters[side].end(), filter.rexPredicates.begin(), filter.rexPredicates.end());
      input = filter.inputs.front();
    }
    const auto table = transitiveBaseTable(input, q);
    if (!table) return id;
    tables[side] = *table;
  }
  if (tables[0] == tables[1]) return id;
  std::array<std::set<JoinRestriction>,2> known;
  std::array<std::vector<JoinComparison>,2> facts;
  const auto collect = [&](RexId ref, std::optional<std::size_t> below) {
    c.stop();
    auto test = transitiveComparison(ref);
    if (!test) return;
    const auto side = test->column.table == tables[0] ? 0u : 1u;
    if (test->column.table != tables[side] || (below && *below != side)) return;
    if (below) {
      const auto [where, inserted] = known[side].emplace(test->column.name, test->operation, test->value);
      if (inserted) c.charge(sizeof(JoinRestriction) + 4 * sizeof(void *) + test->column.name.size() + test->operation.size());
    }
    c.charge(sizeof(JoinComparison) + test->column.name.size() + test->operation.size());
    facts[side].push_back(std::move(*test));
  };
  for (std::size_t side = 0; side < filters.size(); ++side)
    for (auto term : filters[side]) collect(term, side);
  for (auto term : candidate.rexPredicates) collect(term, {});
  if (external)
    for (auto term : owner.rexPredicates) collect(term, {});

  std::array<std::vector<JoinInference>,2> inferred;
  for (auto term : candidate.rexPredicates) {
    c.stop();
    const auto equal = integerEqualityColumns(plan, term);
    if (!equal) continue;
    const auto reversed = equal->first.table == tables[1] && equal->second.table == tables[0];
    if (!reversed && (equal->first.table != tables[0] || equal->second.table != tables[1])) continue;
    const auto [tq, te] = rexProvenance(plan, term);
    const auto &expr = modelQuery(plan, tq).expressions.at(te);
    const std::array keys{expr.operands[reversed ? 1 : 0], expr.operands[reversed ? 0 : 1]};
    const std::array<const ColumnRef *,2> columns{reversed ? &equal->second : &equal->first,
                                                 reversed ? &equal->first : &equal->second};
    for (std::size_t from = 0; from < facts.size(); ++from) {
      if ((candidate.join == JoinKind::Left && from == 1) || (candidate.join == JoinKind::Right && from == 0)) continue;
      const auto to = 1 - from;
      for (const auto &test : facts[from]) {
        if (inferred[to].size() >= 16 || !same(test.column, *columns[from])) continue;
        if (!known[to].emplace(columns[to]->name, test.operation, test.value).second) continue;
        c.charge(sizeof(JoinInference) + sizeof(JoinRestriction) + 4 * sizeof(void *) +
                 test.column.name.size() + columns[to]->name.size() + 2 * test.operation.size());
        inferred[to].push_back({keys[to], test});
      }
    }
  }
  const auto count = inferred[0].size() + inferred[1].size();
  if (!count || q.expressions.size() + count > c.options.maxNodes) return id;
  auto join = candidate;
  for (std::size_t side = 0; side < inferred.size(); ++side)
    join.inputs[side] = filterInferredJoinInput(join.inputs[side], q, join.origin, inferred[side]);
  const auto pushed = append(std::move(join));
  if (!external) return pushed;
  auto result = owner;
  result.inputs = {pushed};
  return append(std::move(result));
}

namespace {

struct UnnestCorrelatedEq {
  RexId outerExpr = 0, innerExpr = 0;
  ColumnRef outerCol, innerCol;
};
std::string uppercaseAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}
bool containsSingleOutput(const RelNode &node, const ColumnRef &col) {
  return std::count_if(node.outputs.begin(), node.outputs.end(), [&](const ColumnRef &out) {
           return same(out, col);
         }) == 1;
}
bool isPureInnerExpr(LogicalPlan &plan, RexId ref, compiler::QueryId innerQueryId,
                     const RelNode &innerSource, std::size_t depth = 0) {
  using compiler::ModelExprKind;
  if (depth > 32 || !rexExprFlags(plan, ref).hasModel) return false;
  const auto [qid, eid] = rexProvenance(plan, ref);
  const auto &e = modelQuery(plan, qid).expressions.at(eid);
  if (e.localSymbol || e.kind == ModelExprKind::Subquery || e.kind == ModelExprKind::Exists) return false;
  if ((e.kind == ModelExprKind::In || e.kind == ModelExprKind::Quantified) && e.query != 0) return false;
  if (e.binding && e.binding->scope != innerQueryId) return false;
  if (e.kind == ModelExprKind::Name) {
    const auto col = boundScalarColumn(plan, ref);
    return col && containsSingleOutput(innerSource, *col);
  }
  if (e.kind == ModelExprKind::Call) {
    if (e.extraOrEmpty().window || e.extraOrEmpty().withinGroup) return false;
    const auto builtin = compiler::builtinOperator(
        plan.program.sourceDialect, e.name, e.nameQuoted, e.operands.size());
    if (!builtin || builtin->mayThrow ||
        compiler::callVolatility(e, plan.program.sourceDialect) !=
            compiler::FunctionVolatility::Immutable)
      return false;
  }
  const auto ops = e.operands;
  for (const auto op : ops) {
    if (!isPureInnerExpr(plan, rexForChildExpr(plan, ref, op), innerQueryId, innerSource, depth + 1))
      return false;
  }
  return true;
}
bool isExprUsingOnlyColumns(LogicalPlan &plan, RexId ref,
                            compiler::QueryId queryId, const RelNode &allowedNode,
                            std::size_t depth = 0) {
  using compiler::ModelExprKind;
  if (depth > 32 || !rexExprFlags(plan, ref).hasModel) return false;
  const auto [qid, eid] = rexProvenance(plan, ref);
  const auto &e = modelQuery(plan, qid).expressions.at(eid);
  if (e.localSymbol || e.kind == ModelExprKind::Subquery || e.kind == ModelExprKind::Exists) return false;
  if ((e.kind == ModelExprKind::In || e.kind == ModelExprKind::Quantified) && e.query != 0) return false;
  if (e.binding && e.binding->scope != queryId) return false;
  if (e.kind == ModelExprKind::Name) {
    const auto col = resolveColumn(plan, ref);
    return col && containsSingleOutput(allowedNode, *col);
  }
  if (e.kind == ModelExprKind::Call) {
    if (e.extraOrEmpty().window || e.extraOrEmpty().withinGroup) return false;
    const auto builtin = compiler::builtinOperator(
        plan.program.sourceDialect, e.name, e.nameQuoted, e.operands.size());
    if (!builtin || builtin->mayThrow ||
        compiler::callVolatility(e, plan.program.sourceDialect) !=
            compiler::FunctionVolatility::Immutable)
      return false;
  }
  const auto ops = e.operands;
  for (const auto op : ops) {
    if (!isExprUsingOnlyColumns(plan, rexForChildExpr(plan, ref, op), queryId, allowedNode, depth + 1))
      return false;
  }
  return true;
}
std::optional<UnnestCorrelatedEq> extractCorrelatedEquality(
    LogicalPlan &plan, RexId predRef, compiler::QueryId outerQueryId,
    const RelNode &leftNode, const RelNode &innerSource) {
  using compiler::ModelExprKind;
  using compiler::TypeFamily;
  if (!rexExprFlags(plan, predRef).hasModel) return {};
  const auto [pq, pe] = rexProvenance(plan, predRef);
  const auto &e = modelQuery(plan, pq).expressions.at(pe);
  if (e.kind != ModelExprKind::Binary || e.value != "=" || e.operands.size() != 2) return {};
  const RexId lhs = rexForChildExpr(plan, predRef, e.operands[0]);
  const RexId rhs = rexForChildExpr(plan, predRef, e.operands[1]);
  auto tryPair = [&](RexId oRef, RexId iRef) -> std::optional<UnnestCorrelatedEq> {
    const auto oCol = scopedScalarColumn(plan, oRef, outerQueryId);
    const auto iCol = boundScalarColumn(plan, iRef);
    if (!oCol || !iCol) return {};
    if (!containsSingleOutput(leftNode, *oCol) || !containsSingleOutput(innerSource, *iCol))
      return {};
    const auto &oType = plan.program.types.get(rexExprSqlType(plan, oRef));
    const auto &iType = plan.program.types.get(rexExprSqlType(plan, iRef));
    if (oType.family == TypeFamily::Unknown || oType.family == TypeFamily::Null ||
        oType.family != iType.family)
      return {};
    return UnnestCorrelatedEq{oRef, iRef, *oCol, *iCol};
  };
  if (auto eq = tryPair(lhs, rhs)) return eq;
  return tryPair(rhs, lhs);
}
// Strict COUNT-bug guard: only NULL-on-empty scalar aggregates are safe when
// turning a correlated aggregate subquery into an inner/left group-by join.
bool isSafeNullOnEmptyAggregate(const LogicalPlan &plan, RexId ref) {
  using compiler::ModelExprKind;
  const auto cs = rexCallSummary(plan, ref);
  if (!cs || rexExprKind(plan, ref) != ModelExprKind::Call || cs->argCount != 1 || cs->isWindow || cs->hasWithinGroup)
    return false;
  std::string fn;
  if (const auto builtin = compiler::builtinOperator(plan.program.sourceDialect, cs->name, cs->nameQuoted, 1)) {
    if (builtin->kind != compiler::RoutineKind::Aggregate) return false;
    fn = uppercaseAscii(builtin->name);
  } else fn = cs->upperName;
  return fn == "AVG" || fn == "MIN" || fn == "MAX" || fn == "SUM";
}

std::optional<std::pair<ColumnRef, compiler::ExprId>> appendSyntheticColumn(
    LogicalPlan &plan, PlannerContext &c, compiler::QueryId outerQueryId,
    const compiler::ModelExpression &sampleExpr, std::string_view prefix) {
  using namespace compiler;
  if (!outerQueryId || outerQueryId > plan.program.queries.size()) return {};
  auto &owner = plan.program.queries[outerQueryId - 1];
  if (owner.tables.size() >= 256 || owner.expressions.size() >= c.options.maxNodes) return {};
  const std::size_t ordinal = owner.tables.size();
  const std::string name = std::string(prefix) + std::to_string(ordinal);
  auto definition = std::make_shared<TableDefinition>();
  definition->name = name;
  ColumnDefinition colDef;
  colDef.name = name;
  colDef.type = sampleExpr.type;
  colDef.sqlType = std::make_shared<const SqlType>(plan.program.types.get(sampleExpr.sqlType));
  definition->columns.push_back(std::move(colDef));
  ModelTable binding;
  binding.pseudo = true;
  binding.definition = std::move(definition);
  ModelExpression key;
  key.kind = ModelExprKind::Name;
  key.origin = sampleExpr.origin;
  key.name = {name};
  key.nameQuoted = {true};
  key.type = sampleExpr.type;
  key.sqlType = sampleExpr.sqlType;
  key.binding = ColumnBinding{ordinal, 0, outerQueryId};
  c.charge(sizeof(ModelTable) + sizeof(TableDefinition) + sizeof(ColumnDefinition) +
           sizeof(ModelExpression) + 4 * name.size() + 64);
  owner.tables.push_back(std::move(binding));
  const ExprId exprId = static_cast<ExprId>(owner.expressions.size());
  owner.expressions.push_back(std::move(key));
  return std::pair<ColumnRef, ExprId>{ColumnRef{outerQueryId, ordinal, name}, exprId};
}

std::optional<RelNode> buildOutputRestoreProject(
    LogicalPlan &plan, PlannerContext &c, compiler::QueryId outerQueryId,
    compiler::SourceRange origin, RelId inputId, const std::vector<ColumnRef> &targetOutputs) {
  using namespace compiler;
  if (!outerQueryId || outerQueryId > plan.program.queries.size()) return {};
  auto &owner = plan.program.queries[outerQueryId - 1];
  RelNode proj;
  proj.kind = RelKind::Project;
  proj.query = outerQueryId;
  proj.origin = origin;
  proj.inputs = {inputId};
  proj.outputs = targetOutputs;
  for (const auto &col : targetOutputs) {
    if (col.query != outerQueryId || col.table >= owner.tables.size()) return {};
    ExprId matched = 0;
    for (ExprId i = 1; i < owner.expressions.size(); ++i) {
      const auto &e = owner.expressions[i];
      if (e.kind == ModelExprKind::Name && !e.localSymbol && !e.outputColumn && e.binding &&
          e.binding->scope == col.query && e.binding->table == col.table) {
        const auto resolved = resolveColumn(plan, rexForModelExpr(plan, outerQueryId, i));
        if (resolved && same(*resolved, col)) {
          matched = i;
          break;
        }
      }
    }
    if (!matched) {
      const auto &tbl = owner.tables[col.table];
      if (!tbl.definition) return {};
      std::optional<std::size_t> colIdx;
      for (std::size_t k = 0; k < tbl.definition->columns.size(); ++k) {
        if (tbl.definition->columns[k].name == col.name) {
          colIdx = k;
          break;
        }
      }
      if (!colIdx || owner.expressions.size() >= c.options.maxNodes) return {};
      const auto &cdef = tbl.definition->columns[*colIdx];
      ModelExpression refExpr;
      refExpr.kind = ModelExprKind::Name;
      refExpr.origin = origin;
      refExpr.name = {cdef.name};
      refExpr.type = cdef.type;
      if (cdef.sqlType)
        refExpr.sqlType = plan.program.types.intern(*cdef.sqlType);
      refExpr.binding = ColumnBinding{col.table, *colIdx, outerQueryId};
      c.charge(sizeof(ModelExpression) + cdef.name.size());
      matched = static_cast<ExprId>(owner.expressions.size());
      owner.expressions.push_back(std::move(refExpr));
    }
    proj.rexKeys.push_back(rexForModelExpr(plan, outerQueryId, matched));
  }
  return proj;
}
} // namespace
RelId HepPlanner::unnestDependentJoin(RelId id, const RelNode &node) {
  using namespace compiler;
  if (node.inputs.size() != 2 || node.query == 0 || node.query > plan.program.queries.size())
    return id;
  const auto &outer = modelQuery(plan, node.query);
  if (outer.kind != StatementKind::Select) return id;
  // Pattern A: Correlated scalar aggregate subquery in WHERE Filter.
  if (node.kind == RelKind::Filter && !node.rexPredicates.empty() && node.rexPredicates.size() <= 64) {
    const auto &left = plan.nodes.at(node.inputs[0]);
    const auto &dependency = plan.nodes.at(node.inputs[1]);
    if (left.query == outer.id && columns(node.outputs, left.outputs) &&
        dependency.kind == RelKind::Subquery && dependency.scalar &&
        dependency.correlated && dependency.inputs.size() == 1 &&
        !properties(node.inputs[0]).mayHaveEffects) {
      auto isSupportedCmpOp = [](const std::string &op) {
        return op == "=" || op == "<>" || op == "!=" ||
               op == "<" || op == "<=" || op == ">" || op == ">=";
      };
      for (const auto selectedRef : node.rexPredicates) {
        c.stop();
        const auto [sq, se] = rexProvenance(plan, selectedRef);
        if (sq != outer.id) continue;
        const auto &cmpExpr = outer.expressions.at(se);
        if (cmpExpr.kind != ModelExprKind::Binary || cmpExpr.operands.size() != 2 ||
            !isSupportedCmpOp(cmpExpr.value))
          continue;
        std::optional<std::size_t> subqSlot;
        for (std::size_t s = 0; s < 2; ++s) {
          const auto &op = outer.expressions.at(cmpExpr.operands[s]);
          if (op.kind == ModelExprKind::Subquery && op.query != 0) {
            if (subqSlot) { subqSlot.reset(); break; }
            subqSlot = s;
          }
        }
        if (!subqSlot) continue;
        const ExprId subqOperandId = cmpExpr.operands[*subqSlot];
        const ExprId otherOperandId = cmpExpr.operands[1 - *subqSlot];
        if (!isExprUsingOnlyColumns(plan, rexForModelExpr(plan, outer.id, otherOperandId), outer.id, left))
          continue;
        const auto &subqExpr = outer.expressions.at(subqOperandId);
        const auto &inner = modelQuery(plan, subqExpr.query);
        if (inner.kind != StatementKind::Select || inner.scope.parent != outer.id ||
            inner.distinct || inner.limit || inner.offset || inner.having ||
            inner.setOperation || !inner.groupBy.empty() || !inner.groupingSets.empty() ||
            !inner.orderBy.empty() || !inner.ctes.empty() ||
            inner.tables.size() != 1 || inner.projections.size() != 1)
          continue;
        const auto &innerProject = plan.nodes.at(dependency.inputs.front());
        if (innerProject.kind != RelKind::Project || innerProject.query != inner.id ||
            innerProject.inputs.size() != 1 || innerProject.rexKeys.size() != 1)
          continue;
        const auto aggRef = innerProject.rexKeys.front();
        if (!isSafeNullOnEmptyAggregate(plan, aggRef)) continue;
        const auto &innerAgg = plan.nodes.at(innerProject.inputs.front());
        if (innerAgg.kind != RelKind::Aggregate || innerAgg.query != inner.id ||
            innerAgg.distinct || !innerAgg.rexKeys.empty() || !innerAgg.rexGroupingSets.empty() ||
            innerAgg.inputs.size() != 1)
          continue;
        const auto &innerFilter = plan.nodes.at(innerAgg.inputs.front());
        if (innerFilter.kind != RelKind::Filter || innerFilter.query != inner.id ||
            innerFilter.inputs.size() != 1 || innerFilter.rexPredicates.empty())
          continue;
        const RelId innerSourceId = innerFilter.inputs.front();
        const auto &innerSource = plan.nodes.at(innerSourceId);
        if (innerSource.query != inner.id || properties(innerSourceId).mayHaveEffects)
          continue;
        const auto [aq, ae] = rexProvenance(plan, aggRef);
        const auto &aggCallExpr = modelQuery(plan, aq).expressions.at(ae);
        if (!isPureInnerExpr(plan, rexForChildExpr(plan, aggRef, aggCallExpr.operands.front()), inner.id, innerSource))
          continue;
        std::vector<RexId> corrPreds;
        std::vector<UnnestCorrelatedEq> corrEqs;
        std::vector<RexId> localInnerPreds;
        bool validInnerPreds = true;
        for (const auto pRef : innerFilter.rexPredicates) {
          c.stop();
          if (!rexBelongsToQuery(plan, pRef, inner.id)) { validInnerPreds = false; break; }
          if (const auto eq = extractCorrelatedEquality(plan, pRef, outer.id, left, innerSource)) {
            corrPreds.push_back(pRef);
            corrEqs.push_back(*eq);
          } else if (isPureInnerExpr(plan, pRef, inner.id, innerSource)) {
            localInnerPreds.push_back(pRef);
          } else {
            validInnerPreds = false;
            break;
          }
        }
        if (!validInnerPreds || corrPreds.empty()) continue;
        auto pre = membershipPreFilter(node, selectedRef);
        if (!pre) continue;
        const QueryId outerId = outer.id;
        const QueryId innerId = inner.id;
        const ModelExpression cmpExprCopy = cmpExpr;
        const ModelExpression aggCallExprCopy = aggCallExpr;
        const auto innerSourceOutputs = innerSource.outputs;
        const SourceRange innerFilterOrigin = innerFilter.origin;
        const SourceRange innerAggOrigin = innerAgg.origin;
        const SourceRange innerProjOrigin = innerProject.origin;
        RelId innerInputId = innerSourceId;
        if (!localInnerPreds.empty()) {
          RelNode localFilter;
          localFilter.kind = RelKind::Filter;
          localFilter.query = innerId;
          localFilter.origin = innerFilterOrigin;
          localFilter.inputs = {innerSourceId};
          localFilter.outputs = innerSourceOutputs;
          localFilter.rexPredicates = std::move(localInnerPreds);
          innerInputId = append(std::move(localFilter));
        }
        std::vector<RexId> groupKeys;
        std::vector<ColumnRef> groupCols;
        for (const auto &eq : corrEqs) {
          const bool seen = std::any_of(groupCols.begin(), groupCols.end(),
                                        [&](const ColumnRef &col) { return same(col, eq.innerCol); });
          if (!seen) {
            groupKeys.push_back(eq.innerExpr);
            groupCols.push_back(eq.innerCol);
          }
        }
        RelNode newAgg;
        newAgg.kind = RelKind::Aggregate;
        newAgg.query = innerId;
        newAgg.origin = innerAggOrigin;
        newAgg.inputs = {innerInputId};
        newAgg.outputs = innerSourceOutputs;
        newAgg.rexKeys = groupKeys;
        const RelId newAggId = append(std::move(newAgg));
        const auto aggFieldAndExpr =
            appendSyntheticColumn(plan, c, outerId, aggCallExprCopy, "quesail_unnest_agg_");
        if (!aggFieldAndExpr) continue;
        const auto [aggField, aggRefExprId] = *aggFieldAndExpr;
        RelNode newInnerProj;
        newInnerProj.kind = RelKind::Project;
        newInnerProj.query = innerId;
        newInnerProj.origin = innerProjOrigin;
        newInnerProj.inputs = {newAggId};
        newInnerProj.rexKeys = groupKeys;
        newInnerProj.rexKeys.push_back(aggRef);
        newInnerProj.outputs = groupCols;
        newInnerProj.outputs.push_back(aggField);
        const RelId newInnerProjId = append(std::move(newInnerProj));
        RelId leftInputId = node.inputs[0];
        if (!pre->rexPredicates.empty()) leftInputId = append(std::move(*pre));
        RelNode joinNode;
        joinNode.kind = RelKind::Join;
        joinNode.join = JoinKind::Inner;
        joinNode.correlated = false;
        joinNode.query = outerId;
        joinNode.origin = node.origin;
        joinNode.inputs = {leftInputId, newInnerProjId};
        joinNode.rexPredicates = std::move(corrPreds);
        joinNode.outputs = plan.nodes.at(leftInputId).outputs;
        const auto &rOut = plan.nodes.at(newInnerProjId).outputs;
        joinNode.outputs.insert(joinNode.outputs.end(), rOut.begin(), rOut.end());
        const RelId joinId = append(std::move(joinNode));
        auto &outerQueryMut = plan.program.queries[outerId - 1];
        if (outerQueryMut.expressions.size() >= c.options.maxNodes) continue;
        ModelExpression rewrittenCmp = cmpExprCopy;
        rewrittenCmp.operands[*subqSlot] = aggRefExprId;
        c.charge(sizeof(ModelExpression) + rewrittenCmp.operands.size() * sizeof(ExprId));
        const ExprId rewrittenCmpId = static_cast<ExprId>(outerQueryMut.expressions.size());
        outerQueryMut.expressions.push_back(std::move(rewrittenCmp));
        RelNode postFilter;
        postFilter.kind = RelKind::Filter;
        postFilter.query = outerId;
        postFilter.origin = node.origin;
        postFilter.inputs = {joinId};
        postFilter.outputs = plan.nodes.at(joinId).outputs;
        postFilter.rexPredicates = {rexForModelExpr(plan, outerId, rewrittenCmpId)};
        const RelId postFilterId = append(std::move(postFilter));
        auto restore = buildOutputRestoreProject(
            plan, c, outerId, node.origin, postFilterId, node.outputs);
        if (!restore) continue;
        return append(std::move(*restore));
      }
    }
    return id;
  }
  // Pattern B: LATERAL RelKind::Correlate -> regular RelKind::Join.
  if (node.kind == RelKind::Correlate && node.correlated && !node.distinct && !node.fixedOrder &&
      (node.join == JoinKind::Inner || node.join == JoinKind::Cross || node.join == JoinKind::Left)) {
    const auto &left = plan.nodes.at(node.inputs[0]);
    const auto &right = plan.nodes.at(node.inputs[1]);
    if (left.query != outer.id || right.kind != RelKind::Subquery || right.scalar ||
        !right.table || right.inputs.size() != 1 ||
        properties(node.inputs[0]).mayHaveEffects)
      return id;
    const auto &innerProject = plan.nodes.at(right.inputs[0]);
    if (innerProject.kind != RelKind::Project || innerProject.inputs.size() != 1 ||
        innerProject.query == 0 || innerProject.query == outer.id ||
        innerProject.rexKeys.size() != innerProject.outputs.size())
      return id;
    const auto &inner = modelQuery(plan, innerProject.query);
    if (inner.kind != StatementKind::Select || inner.scope.parent != outer.id ||
        inner.distinct || inner.limit || inner.offset || inner.having ||
        inner.setOperation || !inner.orderBy.empty() || !inner.ctes.empty() ||
        inner.tables.size() != 1)
      return id;
    const RelNode *innerAggPtr = nullptr;
    const RelNode *innerFilterPtr = nullptr;
    const auto &projInput = plan.nodes.at(innerProject.inputs[0]);
    if (projInput.kind == RelKind::Aggregate) {
      if (projInput.query != inner.id || projInput.distinct || !projInput.rexGroupingSets.empty() ||
          projInput.inputs.size() != 1)
        return id;
      innerAggPtr = &projInput;
      const auto &aggInput = plan.nodes.at(projInput.inputs[0]);
      if (aggInput.kind != RelKind::Filter || aggInput.query != inner.id || aggInput.inputs.size() != 1)
        return id;
      innerFilterPtr = &aggInput;
    } else if (projInput.kind == RelKind::Filter && inner.groupBy.empty() && inner.groupingSets.empty()) {
      if (projInput.query != inner.id || projInput.inputs.size() != 1)
        return id;
      innerFilterPtr = &projInput;
    } else {
      return id;
    }
    if (innerFilterPtr->rexPredicates.empty()) return id;
    const RelId innerSourceId = innerFilterPtr->inputs[0];
    const auto &innerSource = plan.nodes.at(innerSourceId);
    if (innerSource.query != inner.id || properties(innerSourceId).mayHaveEffects)
      return id;
    // For LEFT LATERAL with global aggregate (empty GROUP BY before unnest),
    // guard non-key projections against COUNT-bug if we convert into a grouped join.
    if (innerAggPtr && node.join == JoinKind::Left && innerAggPtr->rexKeys.empty()) {
      for (const auto projKey : innerProject.rexKeys) {
        if (!isSafeNullOnEmptyAggregate(plan, projKey)) return id;
      }
    }
    for (const auto projKey : innerProject.rexKeys) {
      if (!rexExprFlags(plan, projKey).hasModel) return id;
      if (innerAggPtr && isSafeNullOnEmptyAggregate(plan, projKey)) {
        if (!isPureInnerExpr(plan, rexForOperand(plan, projKey, 0), inner.id, innerSource))
          return id;
      } else if (!isPureInnerExpr(plan, projKey, inner.id, innerSource)) {
        return id;
      }
    }
    std::vector<RexId> corrPreds;
    std::vector<UnnestCorrelatedEq> corrEqs;
    std::vector<RexId> localInnerPreds;
    for (const auto pRef : innerFilterPtr->rexPredicates) {
      c.stop();
      if (!rexBelongsToQuery(plan, pRef, inner.id)) return id;
      if (const auto eq = extractCorrelatedEquality(plan, pRef, outer.id, left, innerSource)) {
        corrPreds.push_back(pRef);
        corrEqs.push_back(*eq);
      } else if (isPureInnerExpr(plan, pRef, inner.id, innerSource)) {
        localInnerPreds.push_back(pRef);
      } else {
        return id;
      }
    }
    if (corrPreds.empty()) return id;
    const QueryId innerId = inner.id;
    const auto innerSourceOutputs = innerSource.outputs;
    const SourceRange innerFilterOrigin = innerFilterPtr->origin;
    std::optional<RelNode> innerAggCopy;
    if (innerAggPtr) innerAggCopy = *innerAggPtr;
    RelNode newInnerProj = innerProject;
    RelNode newSubquery = right;
    RelId rebuiltInnerId = innerSourceId;
    if (!localInnerPreds.empty()) {
      RelNode localFilter;
      localFilter.kind = RelKind::Filter;
      localFilter.query = innerId;
      localFilter.origin = innerFilterOrigin;
      localFilter.inputs = {innerSourceId};
      localFilter.outputs = innerSourceOutputs;
      localFilter.rexPredicates = std::move(localInnerPreds);
      rebuiltInnerId = append(std::move(localFilter));
    }
    if (innerAggCopy) {
      RelNode newAgg = std::move(*innerAggCopy);
      newAgg.inputs = {rebuiltInnerId};
      newAgg.outputs = innerSourceOutputs;
      for (const auto &eq : corrEqs) {
        const bool alreadyKey = std::any_of(newAgg.rexKeys.begin(), newAgg.rexKeys.end(), [&](RexId k) {
          const auto col = rexIsBoundScalarColumn(plan, k);
          return col && same(*col, eq.innerCol);
        });
        if (!alreadyKey) newAgg.rexKeys.push_back(eq.innerExpr);
      }
      rebuiltInnerId = append(std::move(newAgg));
    }
    newInnerProj.inputs = {rebuiltInnerId};
    newSubquery.correlated = false;
    newSubquery.inputs = {append(std::move(newInnerProj))};
    const RelId newSubqId = append(std::move(newSubquery));
    RelNode joinNode = node;
    joinNode.kind = RelKind::Join;
    joinNode.join = (node.join == JoinKind::Cross ? JoinKind::Inner : node.join);
    joinNode.correlated = false;
    joinNode.inputs = {node.inputs[0], newSubqId};
    joinNode.rexPredicates.insert(joinNode.rexPredicates.end(), corrPreds.begin(), corrPreds.end());
    joinNode.outputs = node.outputs;
    return append(std::move(joinNode));
  }
  return id;
}

} // namespace quesail::sql::optimizer::detail
