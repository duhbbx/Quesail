#include "memo_internal.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"

namespace quesail::sql::optimizer::detail {

std::set<std::pair<QueryId, std::size_t>> Memo::tables(RelId id) {
  std::set<std::pair<QueryId, std::size_t>> out;
  std::vector<RelId> work{id};
  std::set<RelId> seen;
  while (!work.empty()) {
    auto next = work.back();
    work.pop_back();
    if (!seen.insert(next).second)
      continue;
    const auto &n = node(next);
    if (n.table)
      out.insert({n.query, *n.table});
    work.insert(work.end(), n.inputs.begin(), n.inputs.end());
  }
  return out;
}

bool Memo::contained(const std::vector<ColumnRef> &refs,
                     const std::set<std::pair<QueryId, std::size_t>> &subset) {
  return !refs.empty() &&
         std::all_of(refs.begin(), refs.end(), [&](const auto &col) {
           return subset.count({col.query, col.table});
         });
}

bool Memo::inner(const RelNode &n) const {
  return n.kind == RelKind::Join &&
         (n.join == JoinKind::Inner || n.join == JoinKind::Cross) &&
         n.inputs.size() == 2 && !n.distinct && !n.fixedOrder;
}

bool Memo::safe(const std::vector<RexId> &predicates) {
  for (auto p : predicates)
    if (!movableExpression(c, p))
      return false;
  return true;
}

RelId Memo::filterInput(const RelNode &owner, RelId input, std::vector<RexId> predicates) {
  RelNode filter;
  filter.kind = RelKind::Filter;
  filter.query = owner.query;
  filter.origin = owner.origin;
  filter.inputs = {input};
  filter.outputs = node(input).outputs;
  filter.rexPredicates = std::move(predicates);
  return make(std::move(filter));
}

void Memo::pushJoinCondition(GroupId group, RelId id, const RelNode &join) {
  if (join.kind != RelKind::Join || join.inputs.size() != 2 || join.fixedOrder || join.distinct ||
      join.rexPredicates.empty() || modelQuery(logical, join.query).kind != StatementKind::Select)
    return;
  const bool pushLeft = join.join == JoinKind::Inner || join.join == JoinKind::Right;
  const bool pushRight = join.join == JoinKind::Inner || join.join == JoinKind::Left;
  if (!pushLeft && !pushRight) return;
  const auto &left = node(join.inputs[0]);
  const auto &right = node(join.inputs[1]);
  if (left.kind != RelKind::Scan || right.kind != RelKind::Scan || !left.table || !right.table ||
      left.query != join.query || right.query != join.query || left.table == right.table)
    return;
  for (auto input : join.inputs) {
    const auto *proof = properties(input);
    if (!proof || proof->mayHaveEffects) return;
  }
  std::vector<RexId> lhs, rhs, residual;
  for (auto ref : join.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(logical, ref, join.query)) return;
    const auto columns = totalPredicateColumns(logical, ref);
    if (!columns) return;
    const auto only = [&](std::size_t table) {
      return !columns->empty() && std::all_of(columns->begin(), columns->end(),
          [&](const auto &column) { return column.query == join.query && column.table == table; });
    };
    if (pushLeft && only(*left.table)) lhs.push_back(ref);
    else if (pushRight && only(*right.table)) rhs.push_back(ref);
    else residual.push_back(ref);
  }
  if (lhs.empty() && rhs.empty()) return;
  auto pushed = join;
  if (!lhs.empty()) pushed.inputs[0] = filterInput(join, join.inputs[0], std::move(lhs));
  if (!rhs.empty()) pushed.inputs[1] = filterInput(join, join.inputs[1], std::move(rhs));
  pushed.rexPredicates = std::move(residual);
  equivalent(group, std::move(pushed), "JoinConditionPushDown", id,
             "将无副作用的单侧 ON 条件移入内连接输入或外连接的非保留侧，仍保留外连接行");
}

bool Memo::orderedJoinOutputs(const RelNode &join) const {
  const auto &left = node(join.inputs[0]).outputs;
  const auto &right = node(join.inputs[1]).outputs;
  return join.outputs.size() == left.size() + right.size() &&
         std::equal(left.begin(), left.end(), join.outputs.begin(), sameColumn) &&
         std::equal(right.begin(), right.end(), join.outputs.begin() + left.size(), sameColumn);
}

bool Memo::verifiedGraphScan(const RelNode &relation, QueryId queryId) {
  if (relation.kind != RelKind::Scan || relation.query != queryId || !relation.table ||
      *relation.table >= query(queryId).tables.size() || !relation.inputs.empty() ||
      !relation.rexPredicates.empty())
    return false;
  const auto &schema = query(queryId).tables.at(*relation.table).definition;
  return schema && schema->kind == ObjectKind::Table && schema->complete && schema->arityKnown &&
         schema->rowSecurityDisabledKnown && schema->noDescendantsKnown &&
         relation.outputs.size() == schema->columns.size();
}

JoinMask Memo::collectJoinTree(RelId id, QueryId queryId, JoinGraph &graph, std::size_t depth,
                               bool preserveOuter) {
  c.stop();
  const auto &relation = node(id);
  if (relation.query != queryId || relation.correlated || depth >= maxJoinSearchInputs)
    return 0;
  if (verifiedGraphScan(relation, queryId)) {
    const auto table = *relation.table;
    if (graph.scans.size() >= maxJoinSearchInputs || table >= graph.tableMasks.size() ||
        graph.tableMasks[table])
      return 0;
    const auto mask = JoinMask(JoinMask{1} << graph.scans.size());
    graph.scans.push_back(id);
    graph.tableMasks[table] = mask;
    return mask;
  }
  if (preserveOuter && relation.kind == RelKind::Join && !relation.fixedOrder &&
      !relation.distinct &&
      (relation.join == JoinKind::Left || relation.join == JoinKind::Right ||
       relation.join == JoinKind::Full) &&
      relation.inputs.size() == 2 && relation.rexPredicates.size() == 1 &&
      orderedJoinOutputs(relation) && graph.scans.size() < maxJoinSearchInputs &&
      rexBelongsToQuery(logical, relation.rexPredicates.front(), queryId) &&
      integerEqualityColumns(logical, relation.rexPredicates.front())) {
    const auto &left = node(relation.inputs.front()), &right = node(relation.inputs.back());
    if (!verifiedGraphScan(left, queryId) || !verifiedGraphScan(right, queryId) ||
        left.table == right.table || *left.table >= graph.tableMasks.size() ||
        *right.table >= graph.tableMasks.size() || graph.tableMasks[*left.table] ||
        graph.tableMasks[*right.table])
      return 0;
    const auto mask = JoinMask(JoinMask{1} << graph.scans.size());
    graph.scans.push_back(id);
    graph.tableMasks[*left.table] = graph.tableMasks[*right.table] = mask;
    ++graph.preservedOuterInputs;
    return mask;
  }
  if (!inner(relation) || !orderedJoinOutputs(relation))
    return 0;
  const auto left = collectJoinTree(relation.inputs.front(), queryId, graph, depth + 1, preserveOuter);
  if (!left) return 0;
  const auto right = collectJoinTree(relation.inputs.back(), queryId, graph, depth + 1, preserveOuter);
  if (!right || relation.rexPredicates.size() > 64 - graph.conditions.size()) return 0;
  graph.conditions.insert(graph.conditions.end(), relation.rexPredicates.begin(),
                          relation.rexPredicates.end());
  graph.originalLeft[left | right] = left;
  return JoinMask(left | right);
}

std::optional<JoinMask> Memo::joinConditionInputs(RexId ref, const JoinGraph &graph,
                                                  std::size_t &visits, std::size_t depth) {
  c.stop();
  if (++visits > 256 || depth > 16) return {};
  if (!rexExprFlags(logical, ref).hasModel) return {};
  const auto [qid, eid] = rexProvenance(logical, ref);
  const auto &expression = exprAt(logical, qid, eid);
  if (expression.kind == ModelExprKind::Binary && expression.operands.size() == 2 &&
      (expression.value == "AND" || expression.value == "OR")) {
    const auto left = joinConditionInputs(rexForChildExpr(logical, ref, expression.operands[0]),
                                          graph, visits, depth + 1);
    if (!left) return {};
    const auto right = joinConditionInputs(rexForChildExpr(logical, ref, expression.operands[1]),
                                           graph, visits, depth + 1);
    return right ? std::optional<JoinMask>{JoinMask(*left | *right)} : std::nullopt;
  }
  const auto fields = totalPredicateColumns(logical, ref);
  if (!fields) return {};
  JoinMask mask = 0;
  for (const auto &field : *fields) {
    if (field.query != qid || field.table >= graph.tableMasks.size() ||
        !graph.tableMasks[field.table])
      return {};
    mask = JoinMask(mask | graph.tableMasks[field.table]);
  }
  return mask;
}

std::vector<RexId> Memo::outputBindings(const RelNode &root) {
  auto &scope = logical.program.queries.at(root.query - 1);
  if (scope.expressions.size() + root.outputs.size() > c.options.maxNodes) return {};
  std::map<std::pair<std::size_t, std::size_t>, ExprId> available;
  for (std::size_t i = 1; i < scope.expressions.size(); ++i) {
    c.stop();
    const auto &entry = scope.expressions[i];
    if (!entry.binding) continue;
    const auto id = static_cast<ExprId>(i);
    const auto key = std::make_pair(entry.binding->table, entry.binding->column);
    if (!available.count(key) && boundScalarColumn(logical, rexForModelExpr(logical, root.query, id))) {
      available.emplace(key, id);
      c.charge(64);
    }
  }
  std::vector<RexId> result;
  c.charge(root.outputs.size() * sizeof(RexId));
  for (const auto &out : root.outputs) {
    c.stop();
    if (out.query != root.query || out.table >= scope.tables.size()) return {};
    const auto &table = scope.tables[out.table];
    if (!table.definition) return {};
    const auto &columns = table.definition->columns;
    const auto found = std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
      return column.name == out.name;
    });
    if (found == columns.end()) return {};
    const auto ordinal = std::size_t(found - columns.begin());
    const auto existing = available.find({out.table, ordinal});
    if (existing != available.end()) {
      result.push_back(rexForModelExpr(logical, root.query, existing->second));
      continue;
    }
    if (!found->sqlType) return {};
    ModelExpression expression;
    expression.kind = ModelExprKind::Name;
    expression.origin = root.origin;
    expression.name = {out.name};
    expression.nameQuoted = {true};
    expression.type = found->type;
    expression.binding = ColumnBinding{out.table, ordinal, root.query};
    const auto bytes = logical.program.types.accountedBytes();
    expression.sqlType = logical.program.types.intern(*found->sqlType);
    c.charge(logical.program.types.accountedBytes() - bytes + sizeof(expression) +
             sizeof(std::string) + out.name.size() + sizeof(bool));
    const auto newExprId = static_cast<ExprId>(scope.expressions.size());
    scope.expressions.push_back(std::move(expression));
    result.push_back(rexForModelExpr(logical, root.query, newExprId));
  }
  return result;
}

std::optional<std::vector<std::vector<ColumnRef>>> Memo::joinProjection(
    const RelNode &root, const JoinGraph &graph, const std::vector<JoinSearchTerm> &terms) {
  const auto &scope = query(root.query);
  if (root.rexKeys.size() != root.outputs.size() || root.rexKeys.empty() ||
      std::any_of(scope.orderBy.begin(), scope.orderBy.end(), [&](const auto &item) {
        return !exprAt(logical, scope.id, item.expression).outputColumn;
      }))
    return {};
  std::set<std::pair<std::size_t, std::string>> needed;
  for (auto ref : root.rexKeys) {
    c.stop();
    const auto field = rexIsBoundScalarColumn(logical, ref);
    if (!field || field->query != scope.id) return {};
    needed.emplace(field->table, field->name);
  }
  for (const auto &term : terms)
    for (const auto &field : referencedColumns(c, term.expression))
      needed.emplace(field.table, field.name);
  c.charge(needed.size() * 96);
  std::vector<std::vector<ColumnRef>> outputs;
  for (auto scan : graph.scans) {
    std::vector<ColumnRef> fields;
    const auto &source = node(scan);
    for (const auto &field : source.outputs) {
      c.stop();
      if (needed.count({field.table, field.name})) fields.push_back(field);
    }
    if (fields.empty() && !source.outputs.empty()) fields.push_back(source.outputs.front());
    c.charge(fields.size() * sizeof(ColumnRef));
    outputs.push_back(std::move(fields));
  }
  return outputs;
}

void Memo::reorderJoinGraph(GroupId group, RelId id, const RelNode &root) {
  if (!c.options.joinAssociation || !optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql ||
      root.outputs.empty() || root.outputs.size() > 128)
    return;
  const bool projected = root.kind == RelKind::Project && root.inputs.size() == 1;
  const auto body = projected ? root.inputs.front() : id;
  const auto &input = node(body);
  const bool filter = input.kind == RelKind::Filter && input.inputs.size() == 1;
  if (!inner(input) && (!filter || !c.options.filterPushdown || !inner(node(input.inputs.front()))))
    return;
  const auto &scope = query(root.query);
  if (!scope.catalogChecked || scope.kind != StatementKind::Select) return;
  JoinGraph graph;
  if (filter && input.rexPredicates.size() > 64) return;
  if (filter) graph.conditions = input.rexPredicates;
  const auto full = collectJoinTree(filter ? input.inputs.front() : body, root.query, graph, 0, true);
  if (!full || graph.scans.size() < 3 || graph.conditions.empty()) return;
  c.charge(graph.scans.size() * (sizeof(RelId) + sizeof(JoinSearchInput)) +
           graph.conditions.size() * (sizeof(RexId) + sizeof(JoinSearchTerm)));

  std::vector<JoinSearchTerm> terms;
  for (auto ref : graph.conditions) {
    std::size_t visits = 0;
    if (!rexBelongsToQuery(logical, ref, root.query)) return;
    const auto inputs = joinConditionInputs(ref, graph, visits);
    if (!inputs || !*inputs) return;
    terms.push_back({ref, *inputs, selectivity(ref).first});
  }
  const auto projectedFields = projected ? joinProjection(root, graph, terms) : std::nullopt;
  if (projected && !projectedFields) return;
  bool trims = false;
  if (projectedFields)
    for (std::size_t i = 0; i < graph.scans.size(); ++i)
      trims |= (*projectedFields)[i].size() < node(graph.scans[i]).outputs.size();
  if (projected && !trims) return;
  auto scans = graph.scans;
  std::sort(scans.begin(), scans.end());
  auto conditions = graph.conditions;
  const auto expressionOrder = [&](RexId a, RexId b) { return rexProvenance(logical, a) < rexProvenance(logical, b); };
  std::sort(conditions.begin(), conditions.end(), expressionOrder);
  JoinGraphKey signature;
  signature.query = root.query;
  signature.scans = scans;
  signature.conditions.reserve(conditions.size());
  for (const auto expression : conditions)
    signature.conditions.push_back(rexProvenance(logical, expression));
  if (projected) {
    signature.keys.reserve(root.rexKeys.size());
    for (const auto key : root.rexKeys)
      signature.keys.push_back(rexProvenance(logical, key));
  }
  const std::size_t sigBytes = signature.approxBytes();
  if (!joinGraphs.insert(std::move(signature)).second) return;
  c.charge(sigBytes + 80);
  std::vector<JoinSearchInput> inputs;
  for (std::size_t i = 0; i < graph.scans.size(); ++i) {
    const auto scan = graph.scans[i];
    const auto &estimate = groups.at(intern(scan)).estimate;
    auto width = estimate.bytes;
    if (projectedFields && !node(scan).outputs.empty())
      width = std::max(1., width * (*projectedFields)[i].size() / node(scan).outputs.size());
    inputs.push_back({estimate.rows, width});
  }
  std::vector<RelId> leaves = graph.scans;
  bool leavesReady = false;
  std::vector<RexId> restore;
  enum class Method { LeftDeep, DynamicProgramming, PushThrough };
  std::vector<std::pair<Method, JoinOrder>> alternatives;
  if (!projected && graph.scans.size() == 3) {
    const auto left = graph.originalLeft[full];
    const auto first = graph.originalLeft[left];
    const auto right = JoinMask(full ^ left);
    const auto middle = JoinMask(first | right);
    if (first && right && !(right & (right - 1)) &&
        std::any_of(terms.begin(), terms.end(), [&](const auto &term) { return term.inputs == middle; })) {
      JoinOrder push;
      push.left.resize(full + 1);
      c.charge(push.left.size() * sizeof(JoinMask));
      push.left[full] = middle;
      push.left[middle] = first;
      alternatives.emplace_back(Method::PushThrough, std::move(push));
    }
  }
  alternatives.emplace_back(Method::LeftDeep, searchJoinOrder(c, inputs, terms, true));
  alternatives.emplace_back(Method::DynamicProgramming, searchJoinOrder(c, inputs, terms, false));
  for (const auto &alternative : alternatives) {
    const auto method = alternative.first;
    const auto &order = alternative.second;
    if (order.left.empty()) continue;
    const auto original = [&](const auto &self, JoinMask subset) -> bool {
      const auto left = order.left[subset];
      return graph.originalLeft[subset] == left &&
             (!left || (self(self, left) && self(self, JoinMask(subset ^ left))));
    };
    if (!filter && !trims && original(original, full)) continue;
    if (!leavesReady) {
      for (std::size_t i = 0; i < leaves.size(); ++i) {
        std::vector<RexId> predicates;
        for (const auto &term : terms)
          if (term.inputs == (JoinMask{1} << i)) predicates.push_back(term.expression);
        if (!predicates.empty())
          leaves[i] = filterInput(root, leaves[i], std::move(predicates));
        if (projectedFields && (*projectedFields)[i].size() < node(leaves[i]).outputs.size()) {
          RelNode narrow;
          narrow.kind = RelKind::Project;
          narrow.query = root.query;
          narrow.origin = root.origin;
          narrow.inputs = {leaves[i]};
          narrow.outputs = (*projectedFields)[i];
          narrow.rexKeys = outputBindings(narrow);
          if (narrow.rexKeys.empty()) return;
          leaves[i] = make(std::move(narrow));
        }
      }
      leavesReady = true;
    }
    const auto build = [&](const auto &self, JoinMask subset) -> RelId {
      c.stop();
      const auto leftMask = order.left[subset];
      if (!leftMask) {
        for (std::size_t i = 0; i < leaves.size(); ++i)
          if ((JoinMask{1} << i) == subset) return leaves[i];
        c.fail(root.origin, "join search leaf bit has no input");
      }
      const auto rightMask = JoinMask(subset ^ leftMask);
      RelNode join;
      join.kind = RelKind::Join;
      join.query = root.query;
      join.origin = root.origin;
      join.inputs = {self(self, leftMask), self(self, rightMask)};
      for (const auto input : join.inputs) {
        const auto &fields = node(input).outputs;
        join.outputs.insert(join.outputs.end(), fields.begin(), fields.end());
      }
      for (const auto &term : terms)
        if ((term.inputs & subset) == term.inputs && (term.inputs & leftMask) &&
            (term.inputs & rightMask))
          join.rexPredicates.push_back(term.expression);
      join.join = join.rexPredicates.empty() ? JoinKind::Cross : JoinKind::Inner;
      return make(std::move(join));
    };
    const auto tree = build(build, full);
    auto answer = node(tree);
    if (projected) {
      answer = root;
      answer.inputs = {tree};
    } else if (answer.outputs.size() != root.outputs.size()) {
      return;
    } else if (!std::equal(answer.outputs.begin(), answer.outputs.end(), root.outputs.begin(),
                           sameColumn)) {
      if (restore.empty()) restore = outputBindings(root);
      if (restore.empty()) return;
      answer = RelNode{};
      answer.kind = RelKind::Project;
      answer.query = root.query;
      answer.origin = root.origin;
      answer.inputs = {tree};
      answer.outputs = root.outputs;
      answer.rexKeys = restore;
    }
    const auto name = method == Method::PushThrough
        ? "JoinPushThroughJoin"
        : (method == Method::LeftDeep ? "MultiJoinLeftDeep" : "DphypJoinReorder");
    std::string detail =
        projected ? "各连接输入只保留结果和原有谓词使用的字段，并比较缩窄后的连接计划"
                  : method == Method::PushThrough
                        ? "交换三表连接中的第二和第三个输入，使首尾表的条件提前应用"
                        : method == Method::LeftDeep
                              ? "将多表连接按原有谓词及统计量排列为左深树，恢复原输出顺序"
                              : "按子集计算连接代价，比较允许两侧同时成组的顺序。每条条件只在其所有输入可见后求值";
    if (graph.preservedOuterInputs)
      detail += "。外连接作为一个完整输入保留，补 NULL 的关系保持原位";
    equivalent(group, std::move(answer), projected ? "MultiJoinProjectTranspose" : name, id, detail);
  }
}

void Memo::extractJoinFilter(GroupId group, RelId id, const RelNode &join) {
  if (!optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql || !inner(join) ||
      join.join != JoinKind::Inner || join.correlated || join.rexPredicates.empty() ||
      join.rexPredicates.size() > 32 || !orderedJoinOutputs(join))
    return;
  const auto &owner = query(join.query);
  if (!owner.catalogChecked || owner.kind != StatementKind::Select ||
      std::any_of(join.inputs.begin(), join.inputs.end(), [&](auto child) {
        return node(child).kind != RelKind::Scan || node(child).query != join.query;
      }))
    return;
  for (const auto ref : join.rexPredicates) {
    c.stop();
    if (!rexBelongsToQuery(logical, ref, join.query) || !totalPredicateColumns(logical, ref)) return;
  }
  auto cross = join;
  cross.join = JoinKind::Cross;
  cross.rexPredicates.clear();
  RelNode filter;
  filter.kind = RelKind::Filter;
  filter.query = join.query;
  filter.origin = join.origin;
  filter.inputs = {make(std::move(cross))};
  filter.outputs = join.outputs;
  filter.rexPredicates = join.rexPredicates;
  equivalent(group, std::move(filter), "JoinExtractFilter", id,
             "将内连接的安全条件提取到笛卡尔连接上方，保留列绑定和 SQL 三值逻辑");
}

void Memo::transposeJoinProjection(GroupId group, RelId id, const RelNode &relation) {
  if (!optimizerDialectPolicy(logical.program.sourceProfile()).isExactPostgreSql || !inner(relation) ||
      relation.correlated || relation.outputs.size() > 128 || !orderedJoinOutputs(relation) ||
      !query(relation.query).catalogChecked)
    return;
  for (auto ref : relation.rexPredicates)
    if (!rexBelongsToQuery(logical, ref, relation.query) || !totalPredicateColumns(logical, ref)) return;
  const auto &owner = query(relation.query);
  auto join = relation;
  bool changed = false;
  for (auto &input : join.inputs) {
    c.stop();
    const auto &derived = node(input);
    if (derived.kind != RelKind::Subquery || derived.inputs.size() != 1 || !derived.table ||
        derived.correlated || derived.scalar || derived.materialized)
      continue;
    const auto &binding = owner.tables.at(*derived.table);
    const auto &projection = node(derived.inputs.front());
    if (!binding.query || !binding.name.empty() || projection.kind != RelKind::Project ||
        projection.query != binding.query || projection.inputs.size() != 1 ||
        projection.outputs.size() != derived.outputs.size() ||
        projection.rexKeys.size() != projection.outputs.size())
      continue;
    const auto sourceId = projection.inputs.front();
    const auto &source = node(sourceId);
    if (source.kind != RelKind::Scan || source.outputs.size() > 128 ||
        source.outputs.size() <= derived.outputs.size())
      continue;
    RelNode renamed;
    renamed.kind = RelKind::Rename;
    renamed.query = relation.query;
    renamed.origin = derived.origin;
    renamed.inputs = {sourceId};
    renamed.outputs = source.outputs;
    std::set<std::size_t> mapped;
    for (std::size_t i = 0; i < projection.rexKeys.size(); ++i) {
      c.stop();
      const auto field = boundScalarColumn(logical, projection.rexKeys[i]);
      if (!field) break;
      const auto kp = rexBindingInfo(logical, projection.rexKeys[i]);
      if (!kp) break;
      const auto ordinal = kp->column;
      if (ordinal >= source.outputs.size() || !sameColumn(*field, source.outputs[ordinal]) ||
          !mapped.insert(ordinal).second)
        break;
      renamed.outputs[ordinal] = derived.outputs[i];
    }
    if (mapped.size() != projection.rexKeys.size()) continue;
    input = make(std::move(renamed));
    changed = true;
  }
  if (!changed) return;
  auto keys = outputBindings(relation);
  if (keys.empty()) return;
  join.outputs.clear();
  for (auto input : join.inputs) {
    const auto &columns = node(input).outputs;
    join.outputs.insert(join.outputs.end(), columns.begin(), columns.end());
  }
  RelNode projection;
  projection.kind = RelKind::Project;
  projection.query = relation.query;
  projection.origin = relation.origin;
  projection.inputs = {make(std::move(join))};
  projection.outputs = relation.outputs;
  projection.rexKeys = std::move(keys);
  equivalent(group, std::move(projection), "JoinProjectTranspose", id,
             "从内连接输入提起直接列投影，按原位置恢复结果。连接仍使用经过验证的同一列绑定");
}

} // namespace quesail::sql::optimizer::detail
