// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#define QUESAIL_INTERPRETER_IMPL
#include "interpreter_internal.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <numeric>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
class PreparedLocalQuery {
public:
  const LogicalPlan plan;
  const std::vector<LocalParameter> parameters;
  const std::size_t accountedBytes;

  PreparedLocalQuery(LogicalPlan logical, std::vector<LocalParameter> inputs, std::size_t bytes)
      : plan(std::move(logical)), parameters(std::move(inputs)), accountedBytes(bytes) {}
};

namespace interpreter_detail {

Rows Interpreter::join(const RelNode &n, const RelNode &lhs, const RelNode &rhs,
          const Rows &left, const Rows &right) {
  const auto width = n.outputs.size(), leftWidth = lhs.outputs.size(), rightWidth = rhs.outputs.size();
  const bool preserveLeft = n.join == JoinKind::Left || n.join == JoinKind::Full;
  const bool preserveRight = n.join == JoinKind::Right || n.join == JoinKind::Full;
  const bool unsupportedOrder = n.fixedOrder && !(sqlite && n.join == JoinKind::Cross);
  if (n.distinct || unsupportedOrder || n.correlated || n.join == JoinKind::First ||
      width != leftWidth + rightWidth)
    fail(n.origin, "local join requires independent inputs without column coalescing");
  const auto expressions = compilePredicates(n, n);
  using JoinKey = std::array<std::int64_t, 4>;
  struct JoinKeyHash {
    std::size_t operator()(const JoinKey &key) const {
      std::size_t seed = 0;
      for (auto value : key)
        seed ^= std::hash<std::int64_t>{}(value) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
      return seed;
    }
  };
  std::array<std::size_t, JoinKey{}.size()> leftSlots{}, rightSlots{};
  std::size_t keyCount = 0;
  constexpr auto entryBytes = sizeof(std::pair<const JoinKey,std::vector<std::size_t>>) +
      4 * sizeof(void *) + sizeof(std::size_t);
  const bool preferLeft = n.join == JoinKind::Inner && left.size() < right.size();
  const auto hashRows = preferLeft ? left.size() : right.size();
  if (!sqlite && !n.rexPredicates.empty() && n.rexPredicates.size() <= leftSlots.size() &&
      left.size() >= 16 && right.size() >= 16 &&
      hashRows <= (limits.maxBytes - bytes) / (2 * entryBytes)) {
    const auto slot = [](const RelNode &input, const ColumnRef &key) -> std::optional<std::size_t> {
      std::optional<std::size_t> found;
      for (std::size_t i = 0; i < input.outputs.size(); ++i) {
        const auto &output = input.outputs[i];
        if (output.query != key.query || output.table != key.table || output.name != key.name) continue;
        if (found) return {};
        found = i;
      }
      return found;
    };
    for (auto predicate : n.rexPredicates) {
      const auto equality = integerEqualityColumns(plan, predicate, IntegerEquality::ExactSigned);
      if (!equality) break;
      auto l = slot(lhs, equality->first), r = slot(rhs, equality->second);
      if (!l || !r) {
        l = slot(lhs, equality->second);
        r = slot(rhs, equality->first);
      }
      if (!l || !r) break;
      leftSlots[keyCount] = *l;
      rightSlots[keyCount] = *r;
      ++keyCount;
    }
    if (keyCount != n.rexPredicates.size()) keyCount = 0;
  }
  const auto integerKey = [&](const LocalRow &row, const auto &slots) -> std::optional<JoinKey> {
    JoinKey key{};
    for (std::size_t i = 0; i < keyCount; ++i) {
      const auto &value = row.at(slots[i]);
      if (isNull(value)) return std::nullopt;
      const auto component = std::get_if<std::int64_t>(&value);
      if (!component)
        fail(n.origin, "local integer join key does not match its bound type", DiagnosticCode::InvalidQueryShape);
      key[i] = *component;
    }
    return key;
  };
  // Inner joins may build either side. Outer joins retain the original
  // probe/build orientation, including their unmatched-row handling.
  const bool buildLeft = keyCount && preferLeft;
  const auto &probe = buildLeft ? right : left;
  const auto &build = buildLeft ? left : right;
  const auto &probeSlots = buildLeft ? rightSlots : leftSlots;
  const auto &buildSlots = buildLeft ? leftSlots : rightSlots;
  const auto probeOffset = buildLeft ? leftWidth : 0;
  const auto buildOffset = buildLeft ? 0 : leftWidth;
  const auto probeWidth = buildLeft ? rightWidth : leftWidth;
  const auto buildWidth = buildLeft ? leftWidth : rightWidth;
  std::unordered_map<JoinKey,std::vector<std::size_t>,JoinKeyHash> index;
  if (keyCount) {
    charge(n.origin, build.size() * entryBytes);
    index.reserve(build.size());
    for (std::size_t i = 0; i < build.size(); ++i) {
      step(n.origin, keyCount);
      if (const auto key = integerKey(build[i], buildSlots)) index[*key].push_back(i);
    }
  }
  charge(n.origin, (preserveRight ? right.size() : 0) + width * sizeof(LocalValue));
  std::vector<bool> matchedRight(preserveRight ? right.size() : 0);
  LocalRow pair(width);
  Rows output;
  auto emit = [&]() {
    if (output.size() >= limits.maxRows)
      fail(n.origin, "local interpreter exceeded its row budget", DiagnosticCode::ResourceLimit);
    charge(n.origin, sizeof(LocalRow) + width * sizeof(LocalValue));
    output.push_back(pair);
  };
  for (const auto &row : probe) {
    step(n.origin, probeWidth + 1);
    std::copy(row.begin(), row.end(), pair.begin() + probeOffset);
    bool matched = false;
    const auto visit = [&](std::size_t j) {
      step(n.origin, buildWidth + 1);
      std::copy(build[j].begin(), build[j].end(), pair.begin() + buildOffset);
      if (!keyCount && !matches(expressions, pair)) return;
      matched = true;
      if (preserveRight) matchedRight[j] = true;
      emit();
    };
    if (keyCount) {
      step(n.origin, keyCount);
      if (const auto key = integerKey(row, probeSlots)) {
        const auto found = index.find(*key);
        if (found != index.end())
          for (auto j : found->second) visit(j);
      }
    } else {
      for (std::size_t j = 0; j < build.size(); ++j) visit(j);
    }
    if (preserveLeft && !matched) {
      std::fill(pair.begin() + leftWidth, pair.end(), LocalValue{std::monostate{}});
      emit();
    }
  }
  if (preserveRight) {
    std::fill(pair.begin(), pair.begin() + leftWidth, LocalValue{std::monostate{}});
    for (std::size_t j = 0; j < right.size(); ++j) {
      step(n.origin, rightWidth + 1);
      if (matchedRight[j]) continue;
      std::copy(right[j].begin(), right[j].end(), pair.begin() + leftWidth);
      emit();
    }
  }
  return output;
}
Rows Interpreter::executeDependent(RelId id,std::size_t depth,const RelNode &schema,const LocalRow &row) {
  charge(schema.origin,sizeof(CapturedRow));
  capturedRows.push_back({schema,row,{}});
  auto rows=execute(id,depth);
  capturedRows.pop_back();
  return rows;
}
Rows Interpreter::correlate(const RelNode &join,std::size_t depth) {
  if (sqlite || join.inputs.size()!=2 || join.distinct || !join.correlated ||
      !join.rexPredicates.empty() || (join.join!=JoinKind::Cross && join.join!=JoinKind::Left))
    fail(join.origin,"local LATERAL requires a PostgreSQL CROSS or LEFT dependent join");
  const auto &left=plan.nodes.at(join.inputs[0]);
  const auto &right=plan.nodes.at(join.inputs[1]);
  const auto &owner=modelQuery(plan,join.query);
  if (right.kind!=RelKind::Subquery || right.scalar || right.materialized ||
      right.query!=join.query || !right.table || *right.table>=owner.tables.size() ||
      left.query!=join.query || join.outputs.size()!=left.outputs.size()+right.outputs.size())
    fail(join.origin,"local LATERAL requires a bound derived right input");
  const auto &derived=owner.tables[*right.table];
  const auto &inner=modelQuery(plan,derived.query);
  if (!derived.name.empty() || inner.scope.parent!=join.query || !inner.scope.parentTables)
    fail(join.origin,"local LATERAL requires verified outer scope bindings");
  auto input=execute(join.inputs[0],depth+1);
  Rows result;
  for (const auto &row:input) {
    step(join.origin);
    auto matches=executeDependent(join.inputs[1],depth+1,left,row);
    const auto append=[&](LocalRow values) {
      if (result.size()>=limits.maxRows)
        fail(join.origin,"local LATERAL exceeded its output row budget",DiagnosticCode::ResourceLimit);
      step(join.origin,join.outputs.size());
      charge(join.origin,sizeof(LocalRow)+join.outputs.size()*sizeof(LocalValue));
      values.insert(values.begin(),row.begin(),row.end());
      result.push_back(std::move(values));
    };
    if (matches.empty() && join.join==JoinKind::Left) append(LocalRow(right.outputs.size()));
    for (auto &match:matches) append(std::move(match));
  }
  return result;
}
Rows Interpreter::membership(const RelNode &join,std::size_t depth) {
  const auto fields=membershipColumns(plan,join);
  if (sqlite || !fields)
    fail(join.origin,"local membership requires verified PostgreSQL signed integer or Boolean keys");
  const auto &keys=*join.membershipKeys;
  const auto width=signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,keys.right)));
  const auto keyOf = [&](const LocalValue &value) -> std::optional<std::int64_t> {
    if (std::holds_alternative<std::monostate>(value)) return {};
    if (width) {
      if (const auto *key = std::get_if<std::int64_t>(&value)) return *key;
    } else if (const auto *key = std::get_if<bool>(&value)) return *key ? 1 : 0;
    fail(join.origin, "local membership row has an incompatible key type");
  };
  const auto slot=[&](RelId source,const ColumnRef &field) {
    const auto &columns=plan.nodes.at(source).outputs;
    const auto found=std::find_if(columns.begin(),columns.end(),[&](const auto &column) {
      return column.query==field.query && column.table==field.table && column.name==field.name;
    });
    return static_cast<std::size_t>(found-columns.begin());
  };
  const auto leftOrdinal=slot(join.inputs.front(),fields->first);
  const auto rightOrdinal=slot(join.inputs.back(),fields->second);
  const bool anti=join.kind==RelKind::AntiJoin, mark=join.kind==RelKind::MarkJoin, nullAware=nullAwareAntiJoin(plan,join);
  auto outer=execute(join.inputs[0],depth+1);
  if (outer.empty()) return outer;
  const RelationKeySet *lookup=nullptr;
  RelationKeySet keysAtSource;
  if (relations && width && !nullAware && !(mark && join.distinct) && plan.nodes.at(join.inputs.back()).kind==RelKind::Scan && outer.size()<=RelationKeySet::maxKeys) {
    charge(join.origin,sizeof(RelationKeySet::Column)+outer.size()*sizeof(RelationKeySet::Key));
    keysAtSource.columns.push_back({rexBindingInfo(plan,keys.right)->column,*width}); keysAtSource.keys.reserve(outer.size());
    for (const auto &row:outer) {
      step(join.origin); if (const auto value=keyOf(row.at(leftOrdinal)); value && fitsSignedInteger(*value, *width)) keysAtSource.keys.push_back({*value,0,0,0});
    }
    std::sort(keysAtSource.keys.begin(),keysAtSource.keys.end());
    keysAtSource.keys.erase(std::unique(keysAtSource.keys.begin(),keysAtSource.keys.end()),keysAtSource.keys.end());
    lookup=&keysAtSource;
  }
  auto inner=execute(join.inputs[1],depth+1,{},nullptr,nullptr,lookup);
  std::unordered_set<std::int64_t> matches;
  const auto keyCapacity = width ? inner.size() : std::min<std::size_t>(2, inner.size());
  charge(join.origin,keyCapacity*(sizeof(std::int64_t)+4*sizeof(void *)));
  matches.reserve(keyCapacity);
  bool hasNull=false;
  for (const auto &row:inner) {
    step(join.origin);
    if (const auto key=keyOf(row.at(rightOrdinal))) matches.insert(*key);
    else hasNull=true;
  }
  if (mark) {
    for (auto &row:outer) {
      step(join.origin); const auto key=keyOf(row.at(leftOrdinal)); const bool exists=key && matches.find(*key)!=matches.end();
      row.push_back(join.distinct?(exists?boolean(true):(!inner.empty() && (!key || hasNull)?LocalValue{}:boolean(false))):boolean(exists));
    }
    return outer;
  }
  const auto removed=std::remove_if(outer.begin(),outer.end(),[&](const auto &row) {
    step(join.origin); const auto key=keyOf(row.at(leftOrdinal)); const bool exists=key && matches.find(*key)!=matches.end();
    return (nullAware && !inner.empty() && (!key || hasNull)) || exists==anti;
  });
  outer.erase(removed,outer.end());
  return outer;
}
Rows Interpreter::deduplicate(const RelNode &n, Rows rows) {
  rowBudget(n.origin, n.outputs.size(), rows.size());
  std::set<LocalRow> seen;
  const auto firstDropped = std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
    step(n.origin, row.size() + 1);
    for (const auto &value : row) requireNonText(value, n.origin);
    return !seen.insert(row).second;
  });
  rows.erase(firstDropped, rows.end());
  return rows;
}
Rows Interpreter::set(const RelNode &n, Rows left, Rows right) {
  struct RowHash {
    std::size_t operator()(const LocalRow &row) const {
      auto hash = row.size();
      for (const auto &value : row) {
        const auto cell = std::visit([](const auto &scalar) -> std::size_t {
          using T = std::decay_t<decltype(scalar)>;
          if constexpr (std::is_same_v<T, LocalText>) return std::hash<std::string_view>{}(scalar.utf8());
          else if constexpr (std::is_same_v<T, LocalNumeric>) return scalar.hash();
          else return std::hash<T>{}(scalar);
        }, value);
        hash ^= cell + std::size_t{0x9e3779b9u} + (hash << 6) + (hash >> 2);
      }
      return hash;
    }
  };
  const auto numeric=numericColumns(n);
  normalizeNumericRows(left,numeric,n.origin);
  normalizeNumericRows(right,numeric,n.origin);
  std::vector<std::size_t> types(n.outputs.size());
  compatible(left, types, n.origin);
  compatible(right, types, n.origin);
  const bool intersect = n.setKind == SetKind::Intersect;
  // Equal numeric cells can have different display scales. Preserve the
  // left arm's representative when returning matched numeric rows.
  const bool buildLeft=intersect && numeric.empty() && left.size()<=right.size();
  auto &build=buildLeft?left:right;
  auto &probe=buildLeft?right:left;
  charge(n.origin, build.size() * (sizeof(std::pair<const LocalRow, std::size_t>) + 4 * sizeof(void *)));
  std::unordered_map<LocalRow, std::size_t, RowHash> counts;
  counts.reserve(build.size());
  for (auto &row : build) {
    step(n.origin, row.size() + 1);
    ++counts[std::move(row)];
  }
  const auto firstDropped = std::remove_if(probe.begin(), probe.end(), [&](const auto &row) {
    step(n.origin, row.size() + 1);
    const auto found = counts.find(row);
    const auto matches = found != counts.end() && found->second != 0;
    if (matches && !n.distinct) --found->second;
    return matches != intersect;
  });
  probe.erase(firstDropped, probe.end());
  if (n.distinct) return deduplicate(n, std::move(probe));
  return std::move(probe);
}
Rows Interpreter::unionRows(const RelNode &n, std::size_t depth) {
  Rows output;
  const auto numeric=numericColumns(n);
  std::vector<std::size_t> types(n.outputs.size());
  for (auto input : n.inputs) {
    auto rows = execute(input, depth + 1);
    normalizeNumericRows(rows,numeric,n.origin);
    compatible(rows,types,n.origin);
    if (rows.size() > limits.maxRows - output.size())
      fail(n.origin, "local interpreter exceeded its row budget", DiagnosticCode::ResourceLimit);
    charge(n.origin, rows.size() * sizeof(LocalRow));
    output.insert(output.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
  }
  return n.distinct ? deduplicate(n, std::move(output)) : std::move(output);
}
Rows Interpreter::repeatUnion(const RelNode &n, std::size_t depth) {
  if (sqlite || n.setKind != SetKind::Union || !n.workingTableOf || n.inputs.size() != 2)
    fail(n.origin, "local recursive execution requires a PostgreSQL working-table UNION");
  const auto seed = n.inputs[0];
  auto delta = execute(seed, depth + 1);
  const auto width = n.outputs.size();
  std::vector<std::size_t> types(width);
  compatible(delta, types, n.origin);
  if (!delta.empty() && std::any_of(types.begin(), types.end(), [](auto type) { return type == 0; }))
    fail(n.origin, "local recursion requires a known non-NULL seed value for each output type");
  std::set<LocalRow> seen;
  const auto removeSeen = [&](Rows &rows) {
    if (!n.distinct) return;
    rowBudget(n.origin, width, rows.size());
    const auto duplicate = std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
      step(n.origin, width + 1);
      return !seen.insert(row).second;
    });
    rows.erase(duplicate, rows.end());
  };
  removeSeen(delta);
  Rows out;
  for (std::size_t iteration = 0; !delta.empty(); ++iteration) {
    step(n.origin);
    if (iteration >= limits.maxIterations || delta.size() > limits.maxRows - out.size())
      fail(n.origin, "local recursive query exceeded its iteration or row budget", DiagnosticCode::ResourceLimit);
    const auto inserted = working.emplace(n.workingTableOf, WorkingRows{delta, seed, width});
    if (!inserted.second)
      fail(n.origin, "recursive work table re-entered its owner", DiagnosticCode::InvalidQueryShape);
    auto next = execute(n.inputs[1], depth + 1);
    working.erase(inserted.first);
    compatible(next, types, n.origin);
    removeSeen(next);
    rowBudget(n.origin, width, delta.size());
    out.insert(out.end(), std::make_move_iterator(delta.begin()), std::make_move_iterator(delta.end()));
    delta = std::move(next);
  }
  return out;
}
Rows Interpreter::workingRows(const RelNode &n) {
  const auto source = working.find(n.workingTableOf);
  if (source == working.end() || source->second.seed != n.workingSeed ||
      n.outputs.size() != source->second.width || !n.inputs.empty())
    fail(n.origin, "recursive work table has no compatible active iteration", DiagnosticCode::InvalidQueryShape);
  const auto &rows = source->second.rows;
  rowBudget(n.origin, n.outputs.size(), rows.size());
  step(n.origin, rows.size());
  return rows;
}
Rows Interpreter::evaluateKeys(const std::vector<Scalar> &expressions, const Rows &rows, SourceRange origin) {
  rowBudget(origin, expressions.size(), rows.size());
  Rows keys;
  keys.reserve(rows.size());
  for (const auto &row : rows) {
    LocalRow key;
    key.reserve(expressions.size());
    for (const auto &expression : expressions) key.push_back(eval(expression, row));
    keys.push_back(std::move(key));
  }
  std::vector<std::size_t> types(expressions.size());
  compatible(keys, types, origin);
  return keys;
}
bool Interpreter::orderedBefore(const LocalRow &a, const LocalRow &b, const std::vector<bool> &descending,
                   const std::vector<std::string> &nullOrdering, SourceRange origin) {
  step(origin, a.size() + 1);
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] == b[i]) continue;
    if (isNull(a[i]) || isNull(b[i])) {
      const bool first = nullOrdering[i] == "FIRST" ||
          (nullOrdering[i].empty() && descending[i] != sqlite);
      return isNull(a[i]) == first;
    }
    return descending[i] ? b[i] < a[i] : a[i] < b[i];
  }
  return false;
}
Rows Interpreter::sort(const RelNode &n, const RelNode &input, Rows rows) {
  if (n.rexKeys.size() != n.descending.size() || n.rexKeys.size() != n.nullOrdering.size())
    fail(n.origin, "invalid local sort key shape", DiagnosticCode::InvalidQueryShape);
  const auto expressions = compileKeys(n, input, true);
  const auto keys = evaluateKeys(expressions, rows, n.origin);
  charge(n.origin, rows.size() * sizeof(std::size_t) + sizeof(LocalRow) * rows.size());
  std::vector<std::size_t> order(rows.size()); std::iota(order.begin(), order.end(), std::size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](auto l, auto r) { return orderedBefore(keys[l], keys[r], n.descending, n.nullOrdering, n.origin); });
  Rows sorted; sorted.reserve(rows.size());
  for (auto i : order) sorted.push_back(std::move(rows[i]));
  return sorted;
}
Interpreter::Pagination Interpreter::pagination(const RelNode &n) {
  const auto &query=modelQuery(plan,n.query);
  const auto binding=[&](ExprId id) -> std::optional<std::uint64_t> {
    if (sqlite || !parameters || !id)
      fail(n.origin,"local pagination requires nonnegative integer literals or prepared parameters");
    const auto &expression=exprAt({query.id,id});
    const auto *value=parameterBinding(expression);
    if (!value) fail(expression.origin,"local pagination requires a direct prepared parameter");
    if (isNull(*value)) return {};
    const auto *number=std::get_if<std::int64_t>(value);
    if (!number || *number<0)
      fail(expression.origin,"local pagination requires a nonnegative bound integer",DiagnosticCode::InvalidQueryShape);
    return static_cast<std::uint64_t>(*number);
  };
  Pagination page;
  page.offset=n.rowOffset ? static_cast<std::uint64_t>(*n.rowOffset) : binding(query.offset).value_or(0);
  if (n.rowLimit) page.limit=static_cast<std::uint64_t>(*n.rowLimit);
  else if (!n.rexKeys.empty()) page.limit=binding(query.limit);
  return page;
}

Rows Interpreter::limit(const RelNode &n, const RelNode &input, Rows rows, const Pagination &page) {
  const auto skip=static_cast<std::size_t>(std::min<std::uint64_t>(page.offset,rows.size()));
  rows.erase(rows.begin(),rows.begin()+skip);
  if (!page.limit || *page.limit>=rows.size()) return rows;
  auto end=static_cast<std::size_t>(*page.limit);
  if (n.withTies && end > 0) {
    if (input.kind != RelKind::Sort || input.inputs.size() != 1 || input.rexKeys.empty())
      fail(n.origin, "local WITH TIES needs an ordered input", DiagnosticCode::InvalidQueryShape);
    const auto &schema = plan.nodes.at(input.inputs.front());
    const auto keys = compileRexList(input.rexKeys, &schema, true, input.origin);
    charge(n.origin, keys.size() * sizeof(LocalValue));
    LocalRow last;
    last.reserve(keys.size());
    for (const auto &key : keys) last.push_back(eval(key, rows[end - 1]));
    auto peer = [&](const LocalRow &row) {
      for (std::size_t i = 0; i < keys.size(); ++i)
        if (last[i] != eval(keys[i], row)) return false;
      return true;
    };
    while (end < rows.size() && peer(rows[end])) ++end;
  }
  rows.resize(end);
  return rows;
}
void Interpreter::checkScalarDependencies(const RelNode &n, std::size_t primary) {
  if (n.inputs.size() < primary)
    fail(n.origin, "local operator is missing a relational input", DiagnosticCode::InvalidQueryShape);
  for (std::size_t i = primary; i < n.inputs.size(); ++i) {
    step(n.origin);
    const auto &dependency = plan.nodes.at(n.inputs[i]);
    if (dependency.kind != RelKind::Subquery || !dependency.scalar)
      fail(dependency.origin, "local operator has an unsupported dependent input");
  }
}
void Interpreter::collectScanColumns() {
  for (const auto &node : plan.nodes) {
    step(node.origin);
    if (node.kind != RelKind::Scan || !node.table) continue;
    charge(node.origin, node.outputs.size() + 96);
    const auto &bound=modelQuery(plan,node.query).tables.at(*node.table);
    scanColumns.try_emplace({node.query,*node.table},node.outputs.size(),
                            bool(bound.pivot || bound.unpivot));
  }
  const auto mark = [&](const ColumnBinding &column, SourceRange at) {
    const auto found = scanColumns.find({column.scope,column.table});
    if (found == scanColumns.end()) return;
    const auto &binding=modelQuery(plan,column.scope).tables.at(column.table);
    // Transform outputs have their own ordinal space. The scan carries
    // the full source shape for grouping, matching and NULL tests.
    if (binding.pivot || binding.unpivot) return;
    if (column.column >= found->second.size())
      fail(at, "invalid federated scan column binding", DiagnosticCode::InvalidQueryShape);
    found->second[column.column] = true;
  };
  for (const auto &query : plan.program.queries) {
    for (const auto &e : query.expressions) {
      step(e.origin);
      if (e.binding) mark(*e.binding, e.origin);
      for (const auto &column : e.extraOrEmpty().coalescedBindings) {
        step(e.origin);
        mark(column, e.origin);
      }
    }
    const bool star = query.tableQuery != TableQuerySyntax::None ||
        std::any_of(query.projections.begin(), query.projections.end(), [&](const auto &slot) {
          return exprAt({query.id,slot.expression}).kind == ModelExprKind::Star;
        });
    if (!star) continue;
    for (auto input = scanColumns.lower_bound({query.id,0});
         input != scanColumns.end() && input->first.first == query.id; ++input)
      std::fill(input->second.begin(), input->second.end(), true);
  }
}
std::optional<RelationKeySet> Interpreter::lookupJoinKeys(const RelNode &join, const Rows &leftRows) {
  if (!relations || join.fixedOrder || join.correlated || join.distinct || join.rexPredicates.empty() ||
      join.rexPredicates.size()>RelationKeySet::maxWidth ||
      join.inputs.size() != 2 || (join.join != JoinKind::Inner && join.join != JoinKind::Left) ||
      leftRows.size()>RelationKeySet::maxKeys) return {};
  const auto &left = plan.nodes.at(join.inputs[0]), &right = plan.nodes.at(join.inputs[1]);
  if(left.kind!=RelKind::Scan || right.kind!=RelKind::Scan)return {};
  const auto &query=modelQuery(plan,right.query);
  std::array<std::size_t,RelationKeySet::maxWidth> sourceOrdinals{};
  RelationKeySet result;
  charge(join.origin, join.rexPredicates.size()*sizeof(RelationKeySet::Column)+
                     leftRows.size()*sizeof(RelationKeySet::Key));
  for(RexId rid:join.rexPredicates) {
    step(join.origin);
    const auto ref=refOf(rid);
    if(!ref.query || !ref.expression) return {};
    const auto &predicate=exprAt(ref);
    if(predicate.kind!=ModelExprKind::Binary || predicate.value!="=" || predicate.operands.size()!=2)
      return {};
    const ModelRef a{ref.query,predicate.operands[0]}, b{ref.query,predicate.operands[1]};
    auto source=scanExactColumn(a,left,false);
    auto target=scanExactColumn(b,right,false);
    if(!source || !target) {
      source=scanExactColumn(b,left,false);
      target=scanExactColumn(a,right,false);
    }
    if(!source || !target)return {};
    const auto &type=query.tables.at(*right.table).definition->columns.at(*target).sqlType;
    const auto width=signedIntegerBits(*type);
    sourceOrdinals[result.columns.size()]=*source;
    result.columns.push_back({*target,*width});
  }
  result.keys.reserve(leftRows.size());
  for (const auto &row : leftRows) {
    RelationKeySet::Key key{};
    bool matches=true;
    for(std::size_t i=0;i<result.columns.size();++i) {
      step(join.origin);
      const auto value=std::get_if<std::int64_t>(&row.at(sourceOrdinals[i]));
      const auto bits=result.columns[i].width;
      if(!value) {
        matches=false;
        break;
      }
      if(bits<64) {
        const auto bound=std::int64_t{1}<<(bits-1);
        if(*value< -bound || *value>=bound) {
          matches=false;
          break;
        }
      }
      key[i]=*value;
    }
    if(matches)result.keys.push_back(key);
  }
  std::sort(result.keys.begin(), result.keys.end());
  result.keys.erase(std::unique(result.keys.begin(), result.keys.end()), result.keys.end());
  return result;
}
std::optional<Interpreter::PageAtScan> Interpreter::orderedPage(const RelNode &limit,const Pagination &counts) {
  if (!relations || sqlite || limit.withTies || limit.inputs.size() != 1 ||
      !counts.limit || counts.offset>limits.maxRows || *counts.limit>limits.maxRows-counts.offset)
    return {};
  const auto &sort = plan.nodes.at(limit.inputs.front());
  if (sort.kind != RelKind::Sort || sort.query != limit.query || sort.inputs.size() != 1 ||
      sort.rexKeys.empty() || sort.rexKeys.size() != sort.descending.size() ||
      sort.rexKeys.size() != sort.nullOrdering.size())
    return {};
  const auto &project = plan.nodes.at(sort.inputs.front());
  if (project.kind != RelKind::Project || project.query != sort.query || project.inputs.size() != 1 ||
      project.rexKeys.empty() || project.rexKeys.size() != project.outputs.size())
    return {};
  auto source = project.inputs.front();
  const auto &below = plan.nodes.at(source);
  if (below.kind == RelKind::Filter) {
    if (below.inputs.size() != 1) return {};
    source = below.inputs.front();
  }
  const auto &scan = plan.nodes.at(source);
  const auto &q = modelQuery(plan, project.query);
  if (scan.kind != RelKind::Scan || scan.query != q.id || !scan.table || *scan.table >= q.tables.size())
    return {};
  const auto &bound = q.tables.at(*scan.table);
  if (!q.catalogChecked || !bound.definition || !bound.definition->complete ||
      bound.definition->kind != ObjectKind::Table || !relations->supportsOrderedReads(*bound.definition))
    return {};
  if (below.kind == RelKind::Filter) {
    const auto filters=scanRestrictions(below,scan,relations->supportsOrderedKeyReads(*bound.definition));
    if (!filters || !filters->coversAllPredicates ||
        !relations->supportsOrderedFilters(*bound.definition,filters->predicates)) return {};
  }

  charge(limit.origin, project.rexKeys.size() * (sizeof(std::size_t) + sizeof(char)) +
                       sort.rexKeys.size() * sizeof(RelationOrderKey));
  std::vector<std::size_t> ordinals;
  for (RexId rid : project.rexKeys) {
    const auto ref = refOf(rid);
    if (!ref.query || !ref.expression) return {};
    const auto &column = exprAt(ref);
    step(column.origin);
    if (!boundScalarColumn(plan, rid) || column.binding->table != *scan.table ||
        !signedIntegerBits(plan.program.types.get(column.sqlType)))
      return {};
    ordinals.push_back(column.binding->column);
  }
  std::vector<char> ordered(ordinals.size());
  PageAtScan out{source, {static_cast<std::size_t>(*counts.limit + counts.offset), {}}};
  for (std::size_t i = 0; i < sort.rexKeys.size(); ++i) {
    const auto rid=sort.rexKeys[i];
    const auto ref=refOf(rid);
    if (!ref.query || !ref.expression) return {};
    const auto &key = exprAt(ref);
    step(key.origin);
    auto projected=key.outputColumn;
    if (!projected && boundScalarColumn(plan,rid) && key.binding->table==*scan.table) {
      const auto column=key.binding->column;
      step(key.origin,ordinals.size());
      const auto found=std::find(ordinals.begin(),ordinals.end(),column);
      if (found!=ordinals.end() && std::find(std::next(found),ordinals.end(),column)==ordinals.end())
        projected=std::size_t(std::distance(ordinals.begin(),found));
    }
    if (!projected || *projected>=ordinals.size()) return {};
    const auto output=*projected;
    ordered[output] = true;
    out.page.order.push_back({ordinals[output], sort.descending[i],
        sort.nullOrdering[i] == "FIRST" || (sort.nullOrdering[i].empty() && sort.descending[i])});
  }
  // If every visible value participates in the order, truncation at a
  // tie cannot select a different visible row from that tie group.
  if (std::find(ordered.begin(), ordered.end(), false) != ordered.end()) return {};
  return out;
}
Rows Interpreter::scan(const RelNode &n, const ModelStatement &query, const std::vector<RelationPredicate> &predicates,
          const RelationPage *page, const RelationKeySet *keySet) {
  if (!relations)
    fail(n.origin, "table scan requires an explicit local relation provider");
  if (!query.catalogChecked || !n.table || *n.table >= query.tables.size())
    fail(n.origin, "local table scan requires complete bound catalog metadata");
  const auto &bound = query.tables.at(*n.table);
  const auto &definition=sourceDefinition(bound);
  if (!definition || !definition->complete || !definition->arityKnown ||
      definition->database.empty() || definition->name.empty() || n.outputs.empty() ||
      definition->columns.size() != n.outputs.size() || bound.pseudo || bound.query ||
      !bound.columnAliases.empty())
    fail(n.origin, "local table scan requires a verified relation and output shape");
  const auto &table = *definition;
  charge(n.origin, table.columns.size() * sizeof(std::size_t));
  std::vector<std::size_t> columns;
  columns.reserve(table.columns.size());
  const auto &needed = scanColumns.at({n.query,*n.table});
  for (std::size_t i = 0; i < table.columns.size(); ++i) {
    step(n.origin);
    const auto &column = table.columns[i];
    if (n.outputs[i].name != column.name)
      fail(n.origin, "local scan column identities do not match the catalog", DiagnosticCode::InvalidQueryShape);
    if (!needed[i]) continue;
    const auto &type = column.sqlType;
    if (!type || type->arrayDimensions || !type->opaqueName.empty())
      fail(n.origin, "local table scan requires verified scalar column types");
    columns.push_back(i);
    if (type->family == TypeFamily::Boolean || type->family == TypeFamily::Character ||
        type->family == TypeFamily::VarCharacter || type->family == TypeFamily::String ||
        (!sqlite && numericType(*type))) continue;
    if (type->family != TypeFamily::Integer ||
        !(type->unsignedInteger == false || (sqlite && type->sqliteAffinity)) ||
        (type->bits && (*type->bits < 2 || *type->bits > 64)))
      fail(n.origin, "local table scan supports signed integer, Boolean, numeric and text columns");
    if (!type->bits && !(sqlite && type->sqliteAffinity))
      fail(n.origin, "local table scan needs a known integer width");
  }
  const auto shouldStop = [end = deadline, cancelled = limits.shouldStop] {
    return Clock::now() >= end || (cancelled && cancelled());
  };
  auto cursor = relations->open({table, bound.inheritance, limits.maxRows,
      limits.maxBytes - bytes, deadline, shouldStop, columns, predicates, page, keySet});
  step(n.origin);
  if (!cursor)
    fail(n.origin, "local relation source was not found");
  Rows rows;
  for (;;) {
    step(n.origin);
    auto row = cursor->next();
    step(n.origin);
    if (!row) break;
    if (page && rows.size() == page->prefixRows)
      fail(n.origin, "ordered relation provider exceeded its requested prefix", DiagnosticCode::InvalidQueryShape);
    if (rows.size() == limits.maxRows)
      fail(n.origin, "local table scan exceeded its row budget", DiagnosticCode::ResourceLimit);
    if (row->size() != columns.size())
      fail(n.origin, "local relation provider returned an unexpected row width", DiagnosticCode::InvalidQueryShape);
    charge(n.origin, sizeof(LocalRow) + table.columns.size() * sizeof(LocalValue));
    for (std::size_t i = 0; i < columns.size(); ++i) {
      step(n.origin);
      auto &value = row->at(i);
      if (isNull(value)) continue;
      const auto &type = *table.columns[columns[i]].sqlType;
      if (type.family == TypeFamily::Boolean) {
        const auto flag = std::get_if<bool>(&value);
        if (!flag)
          fail(n.origin, "local relation provider returned a non-Boolean value", DiagnosticCode::InvalidQueryShape);
        value = boolean(*flag);
      } else if (type.family == TypeFamily::Integer) {
        const auto number = std::get_if<std::int64_t>(&value);
        if (!number)
          fail(n.origin, "local relation provider returned a non-integer value", DiagnosticCode::InvalidQueryShape);
        const auto bits = type.bits.value_or(64);
        if (bits < 64) {
          const auto range = std::int64_t{1} << (bits - 1);
          if (*number < -range || *number >= range)
            fail(n.origin, "local relation provider returned an out-of-range integer",
                 DiagnosticCode::InvalidQueryShape);
        }
      } else if (numericType(type)) {
        const auto numeric=std::get_if<LocalNumeric>(&value);
        if (!numeric || (type.scale && numeric->scale()!=std::size_t(std::max(*type.scale,0))))
          fail(n.origin,"local relation provider returned a numeric value of the wrong type or scale",
               DiagnosticCode::InvalidQueryShape);
        charge(n.origin,LocalNumeric::storageBytes);
      } else {
        const auto text = std::get_if<LocalText>(&value);
        if (!text)
          fail(n.origin, "local relation provider returned a non-text value", DiagnosticCode::InvalidQueryShape);
        charge(n.origin, sizeof(std::string) + text->utf8().size());
      }
    }
    if (row->size() == table.columns.size()) {
      rows.push_back(std::move(*row));
    } else {
      LocalRow expanded(table.columns.size());
      for (std::size_t i = 0; i < row->size(); ++i)
        expanded[columns[i]] = std::move(row->at(i));
      rows.push_back(std::move(expanded));
    }
  }
  return rows;
}
std::optional<Rows> Interpreter::readExtremum(const RelNode &project) {
  if (!relations) return {};
  const auto lookup = matchExtremumLookup(plan, project);
  if (!lookup) return {};
  // A bounded native numeric scan can hide NaN in rows outside its prefix.
  // Local numeric execution must keep validating every scanned value.
  if (!signedIntegerBits(plan.program.types.get(exprAt(lookup->query, lookup->argExpr).sqlType)))
    return {};
  const auto &source = plan.nodes.at(lookup->scan);
  const auto &scope = modelQuery(plan, source.query);
  if (!relations->supportsOrderedReads(*scope.tables[*source.table].definition)) return {};
  const std::vector<RelationPredicate> predicates{{lookup->column, RelationPredicateKind::IsNotNull}};
  if (!relations->supportsOrderedFilters(*scope.tables[*source.table].definition,predicates)) return {};
  const RelationPage page{1, {{lookup->column, lookup->descending, false}}};
  auto input = scan(source, scope, predicates, &page);
  auto value = input.empty() ? LocalValue{} : std::move(input.front().at(lookup->column));
  if (!input.empty() && isNull(value))
    fail(project.origin, "ordered relation provider did not apply the extremum predicate", DiagnosticCode::InvalidQueryShape);
  rowBudget(project.origin, 1, 1);
  return Rows{{std::move(value)}};
}
Rows Interpreter::execute(RelId id, std::size_t depth, const std::vector<RelationPredicate> &predicates,
             const PageAtScan *page, const RelNode *whereAboveJoin,
             const RelationKeySet *keySet) {
  const auto &n = plan.nodes.at(id);
  step(n.origin);
  if (depth >= limits.maxDepth)
    fail(n.origin, "local relational nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Restore { std::size_t &current, previous; ~Restore() { current = previous; } }
      restore{relationalDepth, relationalDepth};
  relationalDepth = depth;
  const auto &q = modelQuery(plan, n.query);
  if (q.kind != StatementKind::Select)
    fail(q.origin, "local interpretation requires a SELECT or VALUES query");
  if (n.kind == RelKind::Values) return values(n);
  if (n.kind == RelKind::Unnest) return unnest(n,depth);
  if (n.kind == RelKind::Unpivot) return unpivot(n,q,depth);
  if (n.kind == RelKind::Pivot) return pivot(n,q,depth);
  if (n.kind == RelKind::Series) return integerSeries(n,depth);
  if (n.kind == RelKind::Sample) {
    if (!n.sampling || n.inputs.size()!=1 ||
        (n.sampling->milliPercent!=0 && n.sampling->milliPercent!=TableSampling::full))
      fail(n.origin,"nontrivial TABLESAMPLE requires the native PostgreSQL scan");
    if (n.sampling->milliPercent==0)
      fail(n.origin,"local sampling requires provider authorization even for an empty result");
    return execute(n.inputs.front(),depth+1);
  }
  if (n.kind == RelKind::Scan)
    return scan(n, q, predicates, page && page->scan == id ? &page->page : nullptr, keySet);
  if (n.kind == RelKind::RepeatUnion) return repeatUnion(n, depth);
  if (n.kind == RelKind::WorkingTableScan) return workingRows(n);
  if (n.kind == RelKind::Correlate) return correlate(n,depth);
  if (n.kind==RelKind::SemiJoin || n.kind==RelKind::AntiJoin || n.kind==RelKind::MarkJoin) return membership(n,depth);
  if (n.kind == RelKind::SetOperation) {
    if (n.inputs.size() < 2 || n.inputs.size() > 64)
      fail(n.origin, "invalid local set input arity", DiagnosticCode::InvalidQueryShape);
    if (n.setKind == SetKind::Union) return unionRows(n, depth);
    auto rows=execute(n.inputs.front(),depth+1);
    for (std::size_t i=1; i<n.inputs.size(); ++i)
      rows=set(n,std::move(rows),execute(n.inputs[i],depth+1));
    return rows;
  }
  if (n.kind == RelKind::Join) {
    checkScalarDependencies(n, 2);
    const auto push = joinScanPredicates(n, whereAboveJoin);
    auto left = execute(n.inputs.at(0), depth + 1, push[0]);
    const auto keys = lookupJoinKeys(n, left);
    auto right = execute(n.inputs.at(1), depth + 1, push[1], nullptr, nullptr, keys ? &*keys : nullptr);
    return join(n, plan.nodes.at(n.inputs[0]), plan.nodes.at(n.inputs[1]), left, right);
  }
  switch (n.kind) {
  case RelKind::Filter: case RelKind::Project: case RelKind::Calc: case RelKind::Sort:
  case RelKind::Limit: case RelKind::Rename: case RelKind::Coerce:
    break;
  case RelKind::Aggregate:
    if (!n.distinct || !q.distinct) fail(n.origin, "local interpretation currently supports DISTINCT without aggregates");
    break;
  case RelKind::Subquery:
    if (!n.table || n.scalar || (n.correlated && capturedRows.empty()))
      fail(n.origin, "local subquery execution requires a derived input in its declared scope");
    break;
  default:
    fail(n.origin, "relational operator requires unsupported runtime semantics or a database");
  }
  checkScalarDependencies(n, 1);
  const auto &input = plan.nodes.at(n.inputs.front());
  if (n.kind == RelKind::Project) {
    if (auto extremum = readExtremum(n)) return std::move(*extremum);
    if (input.kind == RelKind::Window)
      return windowProjection(n, input, depth + 1);
    const auto [group, having] = groupedInput(input);
    if (group) {
      auto data = aggregateRows(n, *group, having, depth + 1 + bool(having));
      return projection(n, data.schema, std::move(data.rows), &data.bindings);
    }
  }
  if (n.kind == RelKind::Subquery && n.materialized) {
    if (input.outputs.size() != n.outputs.size())
      fail(n.origin, "materialized CTE column shape is incomplete");
    std::optional<SubqueryRows> uncached;
    const auto &retained = subqueryRows(n.inputs.front(), n.origin, uncached).rows;
    rowBudget(n.origin, n.outputs.size(), retained.size());
    return retained;
  }
  const bool filterScan=relations && (n.kind==RelKind::Filter || n.kind==RelKind::Calc) && input.kind==RelKind::Scan;
  const auto restrictions = filterScan ? scanRestrictions(n, input).value_or(ScanRestrictions{}) : ScanRestrictions{};
  const auto counts = n.kind==RelKind::Limit ? pagination(n) : Pagination{};
  const auto candidate = page || n.kind!=RelKind::Limit ? std::nullopt : orderedPage(n,counts);
  const auto *where = n.kind == RelKind::Filter && n.inputs.size() == 1 && input.kind == RelKind::Join ? &n : nullptr;
  auto rows=execute(n.inputs.front(),depth+1,restrictions.predicates,candidate?&*candidate:page,where,
                    restrictions.keys?&*restrictions.keys:nullptr);
  switch (n.kind) {
  case RelKind::Calc: return scalarCalc(n,input,std::move(rows));
  case RelKind::Project: return projection(n, input, std::move(rows));
  case RelKind::Filter: return filter(n, input, std::move(rows));
  case RelKind::Sort: return sort(n, input, std::move(rows));
  case RelKind::Limit: return limit(n, input, std::move(rows), counts);
  case RelKind::Aggregate: return deduplicate(n, std::move(rows));
  case RelKind::Rename: case RelKind::Coerce: case RelKind::Subquery:
    if (input.outputs.size() != n.outputs.size())
      fail(n.origin, "derived relation column shape is incomplete");
    return rows;
  default:
    fail(n.origin, "invalid local relational operator", DiagnosticCode::InvalidQueryShape);
  }
}
int Interpreter::constantTruth(RexId ref) {
  Scalar scalar;
  if (!tryCompileRex(ref, nullptr, nullptr, plan.rex.get(ref).origin, scalar)) {
    const auto mref = refOf(ref);
    if (!mref.query || !mref.expression)
      fail(plan.rex.get(ref).origin, "non-constant Rex predicate");
    compileScalar(scalar, mref, nullptr, false);
  }
  const auto value = truth(eval(scalar, {}), scalar.back().origin);
  return value == Truth::Null ? -1 : value == Truth::True ? 1 : 0;
}
std::vector<std::size_t> Interpreter::literalFilter(const RelNode &filter, const RelNode &input,
                                       const RelNode &literal) {
  const auto predicates = compilePredicates(filter, input);
  const auto rows = values(literal);
  std::vector<std::size_t> kept;
  rowBudget(filter.origin, 1, rows.size());
  kept.reserve(rows.size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    step(filter.origin);
    if (matches(predicates, rows[i])) kept.push_back(i);
  }
  return kept;
}

LocalExchangeResult Interpreter::exchangePlan(const LocalExchangeSpec &spec) {
  const auto &root=plan.nodes.at(plan.root);
  const auto &query=modelQuery(plan,root.query);
  if (spec.partitions==0 || spec.partitions>128 || spec.keys.empty() || spec.keys.size()>32 ||
      query.setOperation || !query.groupingSets.empty() || query.projections.size()!=root.outputs.size())
    fail(root.origin,"local hash exchange needs 1–128 partitions and explicit output positions",
         DiagnosticCode::InvalidQueryShape);
  const auto literal=[&](const ModelExpression &expression) {
    if (expression.kind==ModelExprKind::Number) return exactIntegerText(expression.value).has_value();
    if (expression.kind!=ModelExprKind::Cast || expression.operands.size()!=1) return false;
    const auto &operand=exprAt({query.id,expression.operands.front()});
    return operand.kind==ModelExprKind::Null || (operand.kind==ModelExprKind::Number &&
        exactIntegerText(operand.value).has_value());
  };
  std::set<std::size_t> positions;
  LocalExchangeResult result;
  for (auto position:spec.keys) {
    step(root.origin);
    if (position>=query.projections.size() || !positions.insert(position).second)
      fail(root.origin,"local exchange keys must be distinct valid output ordinals",
           DiagnosticCode::InvalidQueryShape);
    const ModelRef projected{query.id,query.projections[position].expression};
    const auto &value=exprAt(projected);
    if (!signedIntegerBits(plan.program.types.get(value.sqlType)))
      fail(value.origin,"local hash exchange requires verified signed integer keys");
    bool constant=literal(value);
    if (const auto column=boundScalarCol(projected);column && query.where) {
      std::vector<ExprId> pending{query.where};
      while (!pending.empty() && !constant) {
        step(value.origin);
        const auto &predicate=exprAt({query.id,pending.back()});
        pending.pop_back();
        if (predicate.kind==ModelExprKind::Binary && predicate.value=="AND" && predicate.operands.size()==2) {
          pending.insert(pending.end(),predicate.operands.begin(),predicate.operands.end());
          continue;
        }
        const auto sameBinding=[&](ExprId candidate) {
          const auto field=boundScalarCol({query.id,candidate});
          return field && field->query==column->query && field->table==column->table &&
              field->name==column->name;
        };
        if (predicate.kind==ModelExprKind::IsNull && predicate.value=="IS NULL" && predicate.operands.size()==1)
          constant=sameBinding(predicate.operands.front());
        if (predicate.kind==ModelExprKind::Binary && predicate.value=="=" && predicate.operands.size()==2) {
          for (std::size_t i=0;i<2;++i) {
            const ModelRef bound{query.id,predicate.operands[i]};
            const ModelRef other{query.id,predicate.operands[1-i]};
            constant|=sameBinding(bound.expression) && sameIntType(bound,other) &&
                literal(exprAt(other));
          }
        }
      }
    }
    if (constant) result.removedConstantKeys.push_back(position);
    else result.keys.push_back(position);
  }
  const auto partitions=result.keys.empty()?std::size_t{1}:spec.partitions;
  charge(root.origin,(partitions+1)*sizeof(std::size_t));
  result.offsets.resize(partitions+1);
  return result;
}
void Interpreter::exchangeRows(Interpretation &out,LocalExchangeResult distribution,SourceRange origin) {
  const auto partitions=distribution.offsets.size()-1;
  if (partitions==1) {
    distribution.offsets.back()=out.rows.size();
    out.exchange=std::move(distribution);
    return;
  }
  charge(origin,out.rows.size()*(sizeof(std::size_t)+sizeof(LocalRow))+
                partitions*sizeof(std::size_t));
  std::vector<std::size_t> destinations;
  destinations.reserve(out.rows.size());
  for (const auto &row:out.rows) {
    step(origin,distribution.keys.size()+1);
    std::uint64_t hash=0xcbf29ce484222325ULL;
    for (auto position:distribution.keys) {
      const auto &value=row.at(position);
      if (const auto integer=std::get_if<std::int64_t>(&value))
        hash^=(static_cast<std::uint64_t>(*integer)*0x9e3779b97f4a7c15ULL);
      else if (isNull(value))
        hash^=0x517cc1b727220a95ULL;
      else
        fail(origin,"exchange key did not produce an integer or NULL",DiagnosticCode::InvalidQueryShape);
      hash*=0x100000001b3ULL;
      hash^=hash>>32;
    }
    const auto bucket=static_cast<std::size_t>(hash%partitions);
    destinations.push_back(bucket);
    ++distribution.offsets[bucket+1];
  }
  for (std::size_t i=1;i<distribution.offsets.size();++i)
    distribution.offsets[i]+=distribution.offsets[i-1];
  auto cursor=distribution.offsets;
  Rows arranged(out.rows.size());
  for (std::size_t i=0;i<out.rows.size();++i) {
    step(origin);
    arranged[cursor[destinations[i]]++]=std::move(out.rows[i]);
  }
  out.rows=std::move(arranged);
  out.exchange=std::move(distribution);
}
Interpretation Interpreter::run(const LocalExchangeSpec *exchange) {
  if (relations) collectScanColumns();
  for (const auto &node : plan.nodes) {
    step(node.origin);
    if (node.kind != RelKind::Subquery || !node.scalar || node.inputs.size() != 1) continue;
    const auto child = node.inputs.front();
    const auto key = std::make_pair(node.query, plan.nodes.at(child).query);
    if (subqueries.count(key)) continue;
    charge(node.origin, sizeof(key) + sizeof(SubqueryPlan) + 3 * sizeof(void *));
    subqueries.emplace(key, SubqueryPlan{child, node.correlated});
  }
  Interpretation out;
  auto distribution=exchange?std::optional<LocalExchangeResult>(exchangePlan(*exchange)):std::nullopt;
  out.rows = execute(plan.root);
  const auto origin = plan.nodes.at(plan.root).origin;
  for (const auto &row : out.rows) {
    step(origin, row.size() + 1);
    for (const auto &value : row) {
      if (auto text = std::get_if<LocalText>(&value)) {
        // An output can repeat a shared cell many times. Budget the JSON
        // spelling separately from the backing text charged at its scan.
        const auto size = text->utf8().size();
        if (size > limits.maxBytes / 6)
          fail(origin, "local text output exceeded its byte budget", DiagnosticCode::ResourceLimit);
        charge(origin, size * 6);
      } else if (std::holds_alternative<LocalNumeric>(value)) {
        charge(origin,LocalNumeric::maxFormattedBytes+2);
      }
    }
  }
  for (const auto &column : plan.nodes.at(plan.root).outputs) {
    charge(plan.nodes.at(plan.root).origin, sizeof(column.name) + column.name.size());
    out.columns.push_back(column.name);
  }
  if (distribution) exchangeRows(out,std::move(*distribution),origin);
  return out;
}

} // namespace interpreter_detail

namespace {
using namespace compiler;
using namespace interpreter_detail;
using Rows = std::vector<LocalRow>;
using Clock = std::chrono::steady_clock;
} // namespace

std::optional<int> evaluateConstantTruth(PlannerContext &context, RexId ref) {
  auto &plan = context.result.logical;
  if (!supportsLocalEvaluation(plan.program.sourceProfile()))
    return std::nullopt;
  InterpreterLimits limits; limits.maxSteps = 512;
  limits.maxBytes = std::min<std::size_t>(32 * 1024, context.options.maxBytes - context.result.accountedBytes);
  limits.maxDepth = std::min<std::size_t>(32, context.options.maxDepth);
  limits.shouldStop = [&] { context.stop(); return false; };
  try { return Interpreter(plan, limits, context.deadline, nullptr, nullptr, &plan).constantTruth(ref); }
  catch (const RuntimeFailure &) { return std::nullopt; }
  catch (const std::out_of_range &) { return std::nullopt; }
}

std::optional<std::vector<std::size_t>> evaluateLiteralFilter(
    PlannerContext &context, const RelNode &filter, const RelNode &input, const RelNode &values) {
  if (!supportsLocalEvaluation(context.result.logical.program.sourceProfile())) return std::nullopt;
  InterpreterLimits limits; limits.maxRows = 256; limits.maxSteps = 16384;
  limits.maxBytes = std::min<std::size_t>(128 * 1024, context.options.maxBytes - context.result.accountedBytes);
  limits.maxDepth = std::min<std::size_t>(32, context.options.maxDepth);
  limits.shouldStop = [&] { context.stop(); return false; };
  try { return Interpreter(context.result.logical, limits, context.deadline, nullptr, nullptr, &context.result.logical).literalFilter(filter, input, values); }
  catch (const RuntimeFailure &) { return std::nullopt; }
}

namespace {
  void normalizeLimits(InterpreterLimits &limits) {
    limits.maxRows=std::clamp<std::size_t>(limits.maxRows,1,100000); limits.maxSteps=std::clamp<std::size_t>(limits.maxSteps,1,10000000);
    limits.maxBytes=std::clamp<std::size_t>(limits.maxBytes,65536,128*1024*1024); limits.maxDepth=std::clamp<std::size_t>(limits.maxDepth,1,128);
    limits.maxTimeMs=std::clamp<std::size_t>(limits.maxTimeMs,1,10000); limits.maxIterations=std::clamp<std::size_t>(limits.maxIterations,1,4096);
  }
  template <class Run> auto guardedLocal(Run run) {
    decltype(run()) result;
    try { return run(); }
    catch (const RuntimeFailure &e) { result.diagnostics.push_back(e.diagnostic); }
    catch (const RelationScanError &e) { result.diagnostics.push_back({e.code, {}, e.message}); }
    catch (const PlannerFailure &e) { result.diagnostics.push_back(e.diagnostic); }
    catch (const PlannerBudget &) { result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "local interpreter lowering budget exceeded"}); }
    catch (const PlannerStopped &) { result.diagnostics.push_back({DiagnosticCode::Stopped, {}, "local interpretation cancelled"}); }
    catch (const std::bad_alloc &) { result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "local interpreter allocation failed"}); }
    catch (const std::exception &e) { result.diagnostics.push_back({DiagnosticCode::InvalidQueryShape, {}, e.what()}); }
    return result;
  }
  PlannerOptions localPlannerOptions(const InterpreterLimits &limits) {
    PlannerOptions o; o.maxDepth=limits.maxDepth; o.maxBytes=limits.maxBytes; o.shouldStop=limits.shouldStop;
    o.heuristic.rules={HepRule::DecorrelateExists,HepRule::RewriteInSubquery,HepRule::MarkToSemiOrAntiJoin,HepRule::FilterCorrelate,HepRule::FilterWindowTranspose,HepRule::CalcMerge,HepRule::ProjectOverSumToSum0};
    o.heuristic.maxPasses=4; o.heuristic.maxMatches=512; return o;
  }
  void rewriteLocalInputs(PlannerContext &context) {
    auto &plan=context.result.logical; const auto &root=plan.nodes.at(plan.root);
    const bool scalarPipeline=root.kind==RelKind::Project && root.inputs.size()==1 && plan.nodes.at(root.inputs.front()).kind==RelKind::Filter;
    if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || (!scalarPipeline && std::none_of(plan.nodes.begin(),plan.nodes.end(),[](const auto &n) { return n.kind==RelKind::Correlate || n.kind==RelKind::Window || (n.kind==RelKind::Subquery && n.scalar); }))) return;
    plan.root=runHep(context);
  }

std::vector<LocalParameter> collectLocalParameters(PlannerContext &context) {
  const auto &model=context.result.logical.program;
  std::map<std::size_t,LocalParameter> positional;
  for (const auto &query:model.queries) {
    context.stop();
    for (std::size_t i=1;i<query.expressions.size();++i) {
      if ((i & 255u)==0) context.stop();
      const auto &expression=query.expressions[i];
      if (expression.kind!=ModelExprKind::Parameter) continue;
      const auto position=parameterPosition(expression.value);
      if (!position || expression.localSymbol)
        context.fail(expression.origin,"local prepare requires positional parameters from $1 through $1024");
      const auto &type=model.types.get(expression.sqlType);
      if (!plainBoolean(type) && !signedIntegerBits(type) && !numericType(type))
        context.fail(expression.origin,"local parameter needs a resolved signed integer, numeric or Boolean type");
      const auto existing=positional.find(*position);
      if (existing==positional.end()) {
        context.charge(2*sizeof(LocalParameter)+sizeof(std::size_t)+3*sizeof(void *));
        positional.emplace(*position,LocalParameter{*position,type,expression.origin});
      } else if (existing->second.type!=type) {
        context.fail(expression.origin,"local parameter has conflicting types in one query");
      }
    }
  }
  std::vector<LocalParameter> parameters;
  parameters.reserve(positional.size());
  for (auto &[position,parameter]:positional) {
    if (position!=parameters.size()+1)
      context.fail(parameter.firstUse,"local prepare needs contiguous parameter positions starting at $1");
    parameters.push_back(std::move(parameter));
  }
  return parameters;
}

void ensureArrayRex(PlannerContext &context) {
  auto &plan = context.result.logical; if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) return;
  if (plan.rex.nodes.empty()) plan.rex.nodes.emplace_back();
  for (const auto &q : plan.program.queries) {
    context.stop();
    for (std::size_t i = 1; i < q.expressions.size(); ++i) {
      if ((i & 255u) == 0) context.stop();
      const auto &e = q.expressions[i];
      const ExprId c = (e.kind == ModelExprKind::Subscript && !e.operands.empty()) ? e.operands.front() : (e.kind == ModelExprKind::Quantified && e.operands.size() == 2) ? e.operands.back() : 0;
      if (!c || c >= q.expressions.size() || plan.program.types.get(q.expressions[c].sqlType).arrayDimensions < 1) continue;
      bool exists = false;
      for (std::size_t r = 1; r < plan.rex.nodes.size(); ++r) if (rexProvenance(plan, static_cast<RexId>(r)) == std::pair<QueryId, ExprId>{q.id, c}) { exists = true; break; }
      if (exists) continue;
      context.charge(sizeof(RexNode)); RexNode rn; rn.kind = RexKind::ModelRef; rn.sqlType = q.expressions[c].sqlType; rn.origin = q.expressions[c].origin;
      rn.modelRef.query = q.id; rn.modelRef.expression = c; plan.rex.nodes.push_back(std::move(rn));
    }
  }
}

Interpretation runInterpretation(const ModelProgram &model, InterpreterLimits limits,
                                 RelationProvider *relations,const LocalExchangeSpec *exchange=nullptr) {
  return guardedLocal([&] {
    if (!supportsLocalEvaluation(model.sourceProfile()))
      throw RuntimeFailure{{DiagnosticCode::UnsupportedSyntax, {},
                            "local interpretation requires native PostgreSQL or SQLite semantics"}};
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    const auto options=localPlannerOptions(limits);
    OptimizationResult lowering;
    PlannerContext context{lowering,nullptr,options,deadline};
    lowerLogical(context,model);
    if (relations) rewriteLocalInputs(context);
    lowerFilterPredicatesToRex(lowering.logical, 4096, false);
    ensureArrayRex(context);
    limits.maxBytes-=lowering.accountedBytes;
    return Interpreter(lowering.logical,limits,deadline,relations).run(exchange);
  });
}

Interpretation runPrepared(const PreparedLocalQuery &query, const LocalRow &bindings,
                           InterpreterLimits limits, RelationProvider *relations) {
  return guardedLocal([&] {
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    if (limits.shouldStop && limits.shouldStop())
      throw RuntimeFailure{{DiagnosticCode::Stopped,{},"local interpretation cancelled"}};
    if (bindings.size()!=query.parameters.size()) {
      const auto origin=bindings.size()<query.parameters.size()
          ?query.parameters[bindings.size()].firstUse:SourceRange{};
      throw RuntimeFailure{{DiagnosticCode::InvalidQueryShape,origin,
                            "local query requires one binding per prepared parameter"}};
    }
    auto inputBytes=bindings.size()*sizeof(LocalValue);
    for (std::size_t i=0;i<bindings.size();++i) {
      const auto &value=bindings[i];
      if (isNull(value)) continue;
      const auto &parameter=query.parameters[i];
      const auto bits=signedIntegerBits(parameter.type);
      const auto *number=std::get_if<std::int64_t>(&value);
      const bool decimal=std::holds_alternative<LocalNumeric>(value);
      const bool compatible=bits ? number && fitsSignedInteger(*number,*bits) :
          numericType(parameter.type) ? number || decimal : std::holds_alternative<bool>(value);
      if (!compatible)
        throw RuntimeFailure{{DiagnosticCode::InvalidQueryShape,parameter.firstUse,
                              "binding for $"+std::to_string(parameter.position)+" does not fit its prepared type"}};
      if (decimal) inputBytes+=LocalNumeric::storageBytes;
    }
    if (query.accountedBytes>limits.maxBytes || inputBytes>limits.maxBytes-query.accountedBytes)
      throw RuntimeFailure{{DiagnosticCode::ResourceLimit,{},"prepared plan and bindings exceed the allocation budget"}};
    limits.maxBytes-=query.accountedBytes+inputBytes;
    return Interpreter(query.plan,limits,deadline,relations,&bindings).run();
  });
}
} // namespace

LocalPreparation prepareLocalQuery(const ModelProgram &model, InterpreterLimits limits) {
  return guardedLocal([&] {
    if (!nativePostgres(model.sourceProfile()))
      throw RuntimeFailure{{DiagnosticCode::UnsupportedSyntax,{},"local prepare requires native PostgreSQL semantics"}};
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    const auto options=localPlannerOptions(limits);
    OptimizationResult lowering;
    PlannerContext context{lowering,nullptr,options,deadline};
    lowerLogical(context,model);
    for (const auto &query:lowering.logical.program.queries) {
      context.stop();
      if (query.kind!=StatementKind::Select)
        context.fail(query.origin,"local prepare requires a read-only SELECT");
    }
    auto parameters=collectLocalParameters(context);
    rewriteLocalInputs(context);
    lowerFilterPredicatesToRex(lowering.logical, 4096, false);
    ensureArrayRex(context);
    context.charge(sizeof(PreparedLocalQuery)+2*sizeof(void *));
    return LocalPreparation{std::make_shared<const PreparedLocalQuery>(
        std::move(lowering.logical),std::move(parameters),lowering.accountedBytes),{}};
  });
}

const std::vector<LocalParameter> &localParameters(const PreparedLocalQuery &query) { return query.parameters; }

Interpretation executeLocalQuery(const PreparedLocalQuery &q, const LocalRow &b, InterpreterLimits l) { return runPrepared(q,b,std::move(l),nullptr); }
Interpretation executeLocalQueryWithRelations(const PreparedLocalQuery &q, const LocalRow &b, RelationProvider &r, InterpreterLimits l) { return runPrepared(q,b,std::move(l),&r); }
Interpretation interpret(const ModelProgram &m, InterpreterLimits l) { return runInterpretation(m, std::move(l), nullptr); }
Interpretation interpretWithRelations(const ModelProgram &m, RelationProvider &r, InterpreterLimits l) { return runInterpretation(m, std::move(l), &r); }
Interpretation interpretPartitioned(const ModelProgram &m, const LocalExchangeSpec &e, InterpreterLimits l) { return runInterpretation(m,std::move(l),nullptr,&e); }
Interpretation interpretPartitionedWithRelations(const ModelProgram &m, const LocalExchangeSpec &e, RelationProvider &r, InterpreterLimits l) { return runInterpretation(m,std::move(l),&r,&e); }
std::optional<LocalValue> parseLocalBinding(std::string_view text) {
  if (text=="null") return LocalValue{}; if (text=="true") return LocalValue{true}; if (text=="false") return LocalValue{false};
  const bool plus=text.size()>1 && text.front()=='+' && text[1]>='0' && text[1]<='9';
  if (const auto number=exactIntegerText(plus?text.substr(1):text)) return LocalValue{*number};
  if (auto decimal=LocalNumeric::parse(text)) return LocalValue{std::move(*decimal)};
  return {};
}} // namespace quesail::sql::optimizer
