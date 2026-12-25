#include "ir_rel_to_sql_canonical.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <new>
#include <stdexcept>

namespace quesail::sql::optimizer::ir_canonical_detail {
using namespace compiler;

namespace {

bool canonicalIsUnionAll(const RelNode &rel) {
  return rel.kind == RelKind::SetOperation && rel.setKind == SetKind::Union && !rel.distinct;
}

const char *canonicalRelKindName(RelKind kind) {
  switch (kind) {
  case RelKind::Calc: return "Calc";
  case RelKind::Sample: return "Sample";
  case RelKind::Unnest: return "Unnest";
  case RelKind::Series: return "GenerateSeries";
  case RelKind::Match: return "Match";
  case RelKind::Unpivot: return "Unpivot";
  case RelKind::Pivot: return "Pivot";
  case RelKind::Values: return "Values";
  case RelKind::Scan: return "Scan";
  case RelKind::Filter: return "Filter";
  case RelKind::Join: return "Join";
  case RelKind::SetOperation: return "Set Operation";
  case RelKind::Aggregate: return "Aggregate";
  case RelKind::Project: return "Project";
  case RelKind::Sort: return "Sort";
  case RelKind::Limit: return "Limit";
  case RelKind::Window: return "Window";
  case RelKind::Subquery: return "Subquery";
  case RelKind::Modify: return "Modify";
  case RelKind::WorkingTableScan: return "Working Table Scan";
  case RelKind::RepeatUnion: return "Repeat Union";
  case RelKind::Correlate: return "Correlate";
  case RelKind::SemiJoin: return "Semi Join";
  case RelKind::AntiJoin: return "Anti Join";
  case RelKind::MarkJoin: return "Mark Join";
  case RelKind::TableFunction: return "Table Function";
  case RelKind::Rename: return "Rename Columns";
  case RelKind::Coerce: return "Widen Integer Columns";
  }
  return "Unknown";
}

} // namespace

void CanonicalRelSqlRenderer::values(const RelNode &n, const Demand &needed, bool visible) {
  const bool typed = n.valueTypes.size() == n.outputs.size();
  const std::size_t cellCount = n.rexKeys.size();
  if (!n.valueCount) {
    if (!typed || cellCount)
      fail(n.origin, "relational SQL requires resolved output types for an empty relation");
    write("SELECT ");
    fields(n, needed, visible, [&](auto i) {
      write("CAST(NULL AS ");
      typeSql(n.valueTypes[i], n.origin);
      write(")");
    });
    if (policy.requiresDualForTablelessSelect) write(" FROM DUAL");
    write(policy.supportsBooleanLiterals ? " WHERE FALSE" : " WHERE 1 = 0");
    return;
  }
  if (n.valueCount == 1 && n.outputs.empty() && !cellCount) {
    write("SELECT 1");
    if (policy.requiresDualForTablelessSelect) write(" FROM DUAL");
    return;
  }
  if (n.outputs.empty() || n.outputs.size() > options.maxVisits / n.valueCount ||
      cellCount != n.outputs.size() * n.valueCount)
    fail(n.origin, "relational SQL requires typed nonempty VALUES rows");
  Input source{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size())};
  write("SELECT ");
  inputColumns(n, source, needed, visible);
  if (!policy.supportsNativeValues) {
    write(" FROM (");
    for (std::size_t row = 0; row < n.valueCount; ++row) {
      if (row) write(" UNION ALL ");
      write("SELECT ");
      for (std::size_t i = 0; i < n.outputs.size(); ++i) {
        if (i) write(", ");
        if (typed && nativePostgres(policy.profile)) write("CAST(");
        emitKey(n, row * n.outputs.size() + i, {});
        if (typed && nativePostgres(policy.profile)) {
          write(" AS ");
          typeSql(n.valueTypes[i], n.origin);
          write(")");
        }
        if (row == 0) {
          write(" AS ");
          identifier(slotName(i));
        }
      }
      if (policy.requiresDualForTablelessSelect) write(" FROM DUAL");
    }
    write(")");
    tableAliasSpace();
    identifier(source.alias);
    return;
  }
  write(" FROM (VALUES ");
  for (std::size_t row = 0; row < n.valueCount; ++row) {
    if (row) write(", ");
    write("(");
    for (std::size_t i = 0; i < n.outputs.size(); ++i) {
      if (i) write(", ");
      if (typed) write("CAST(");
      emitKey(n, row * n.outputs.size() + i, {});
      if (typed) {
        write(" AS ");
        typeSql(n.valueTypes[i], n.origin);
        write(")");
      }
    }
    write(")");
  }
  write(")");
  tableAliasSpace();
  identifier(source.alias);
  write("(");
  for (std::size_t i = 0; i < n.outputs.size(); ++i) {
    if (i) write(", ");
    identifier(slotName(i));
  }
  write(")");
}

void CanonicalRelSqlRenderer::scan(const RelNode &n, const ModelStatement &q,
                                   const Demand &needed, bool visible,
                                   const TableSampling *sampling) {
  if (!q.catalogChecked || !n.table || *n.table >= q.tables.size())
    fail(n.origin, "relational SQL scan needs a verified catalog binding");
  const auto &binding = q.tables[*n.table];
  const auto &table = sourceDefinition(binding);
  const bool mysqlDbAsSchema =
      policy.usesMySqlOrMariaDbCast &&
      table && table->schema.empty() && !table->database.empty();
  const std::string qualifier =
      table ? (!table->schema.empty() ? table->schema : table->database) : std::string{};
  if (!table || !table->complete ||
      (table->kind != ObjectKind::Table &&
       (table->kind != ObjectKind::MaterializedView || n.scanSource != ScanSource::MaterializedView ||
        binding.inheritance != TableInheritance::Default || q.tableQuery == TableQuerySyntax::Only)) ||
      qualifier.empty() || (!mysqlDbAsSchema && !table->database.empty() && table->database != q.context.database) ||
      !binding.columnAliases.empty() || n.outputs.empty() ||
      n.outputs.size() != table->columns.size())
    fail(n.origin, "relational SQL scan needs a complete table in the current database");
  const std::string alias = "r" + std::to_string(++nextAlias);
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) {
    const auto &ref = n.outputs[i];
    if (ref.query != q.id || ref.table != *n.table || ref.name != table->columns[i].name)
      fail(n.origin, "relational SQL scan column identity changed",
           DiagnosticCode::InvalidQueryShape);
    if (table->columns[i].postgresGenerated == PostgresGeneratedStorage::Virtual)
      fail(n.origin, "virtual generated columns require native evaluation order");
    identifier(alias);
    write(".");
    identifier(ref.name);
  });
  write(" FROM ");
  if (binding.inheritance == TableInheritance::Only || q.tableQuery == TableQuerySyntax::Only)
    write("ONLY ");
  identifier(qualifier);
  write(".");
  identifier(table->name);
  if (binding.inheritance == TableInheritance::IncludeDescendants) write("*");
  tableAliasSpace();
  identifier(alias);
  if (sampling) {
    write(sampling->method == TableSamplingMethod::System ? " TABLESAMPLE SYSTEM ("
                                                          : " TABLESAMPLE BERNOULLI (");
    write(tableSamplePercent(sampling->milliPercent));
    write(")");
    if (sampling->repeatable) {
      write(" REPEATABLE (");
      write(std::to_string(*sampling->repeatable));
      write(")");
    }
  }
}

std::string CanonicalRelSqlRenderer::cteName(QueryId id) {
  return "quesail_cte_" + std::to_string(id);
}

const ModelTable &CanonicalRelSqlRenderer::relationalBinding(const RelNode &n) {
  const auto &q = modelQuery(plan, n.query);
  if (!n.table || *n.table >= q.tables.size() || n.scalar)
    fail(n.origin, "relational SQL needs a derived table or CTE");
  const auto &binding = q.tables[*n.table];
  const auto &definition = sourceDefinition(binding);
  const bool cteMatMismatch =
      (binding.cteMaterialization == CteMaterialization::Materialized && !n.materialized) ||
      (binding.cteMaterialization == CteMaterialization::NotMaterialized && n.materialized) ||
      (binding.cteMaterialization == CteMaterialization::Default && n.materialized &&
       n.cteReferenceCount < 2);
  if (!binding.query || binding.workingTableOf || !definition || !definition->arityKnown ||
      n.outputs.size() != definition->columns.size() || cteMatMismatch ||
      (n.correlated && !binding.name.empty()))
    fail(n.origin, "relational SQL needs complete derived relation bindings");
  for (std::size_t i = 0; i < n.outputs.size(); ++i) {
    const auto &output = n.outputs[i];
    if (output.query != q.id || output.table != *n.table ||
        output.name != definition->columns[i].name)
      fail(n.origin, "relational SQL derived column identity changed",
           DiagnosticCode::InvalidQueryShape);
  }
  return binding;
}

void CanonicalRelSqlRenderer::discoverCtes(RelId id, std::vector<bool> &done,
                                           std::vector<bool> &active, std::size_t depth) {
  const auto &n = node(id);
  if (done[id]) return;
  visit(n.origin);
  if (active[id] || depth >= std::min<std::size_t>(128, options.maxNesting))
    fail(n.origin, "cyclic or excessive relational SQL dependency depth",
         DiagnosticCode::ResourceLimit);
  active[id] = true;
  for (auto child : n.inputs) discoverCtes(child, done, active, depth + 1);
  if (n.kind == RelKind::Subquery && n.scalar) {
    const auto &inner = unary(n);
    const auto [found, inserted] = scalarInputs.try_emplace(
        std::make_pair(n.query, inner.query), ScalarDependency{n.inputs.front(), n.correlated});
    if (!inserted &&
        (found->second.root != n.inputs.front() || found->second.correlated != n.correlated))
      fail(n.origin, "relational SQL has inconsistent scalar dependency plans",
           DiagnosticCode::InvalidQueryShape);
  } else if (n.kind == RelKind::Subquery) {
    const auto &binding = relationalBinding(n);
    if (!binding.name.empty()) {
      unary(n);
      const auto &query = modelQuery(plan, binding.query);
      const Cte definition{n.inputs.front(), binding.cteMaterialization,
                           query.setOperation && query.setOperation->recursive};
      const auto [known, inserted] = ctes.try_emplace(binding.query, definition);
      if (inserted) cteOrder.push_back(binding.query);
      else if (known->second.root != definition.root ||
               known->second.materialization != definition.materialization)
        fail(n.origin, "relational SQL CTE has inconsistent definitions",
             DiagnosticCode::InvalidQueryShape);
    }
  }
  active[id] = false;
  done[id] = true;
}

void CanonicalRelSqlRenderer::recursiveDefinition(QueryId owner, const Cte &definition) {
  const auto *repeat = &node(definition.root);
  if (repeat->kind == RelKind::Project && repeat->rexKeys.size() == repeat->outputs.size()) {
    const auto &src = unary(*repeat);
    sameShape(*repeat, src);
    for (std::size_t i = 0; i < repeat->rexKeys.size(); ++i) {
      const auto col = boundScalarColumn(plan, repeat->rexKeys[i]);
      if (!col || !sameColumn(*col, src.outputs[i]))
        fail(repeat->origin, "recursive SQL projection changes a working-table column");
    }
    repeat = &src;
  }
  if (repeat->kind != RelKind::RepeatUnion || repeat->setKind != SetKind::Union ||
      repeat->query != owner || repeat->workingTableOf != owner || repeat->inputs.size() != 2 ||
      repeat->outputs.empty())
    fail(repeat->origin, "relational SQL recursive CTE requires a seed and recursive UNION member");
  const auto width = repeat->outputs.size();
  if (node(repeat->inputs[0]).outputs.size() != width ||
      node(repeat->inputs[1]).outputs.size() != width)
    fail(repeat->origin, "recursive SQL seed and step must have the same output width");
  for (std::size_t i = 0; i < width; ++i) {
    const auto seed = integerWidth(repeat->inputs[0], i);
    if (!seed || seed != integerWidth(repeat->inputs[1], i))
      fail(repeat->origin, "relational SQL recursive UNION needs identical verified integer types");
  }
  const Demand all(width, true);
  write("(");
  rows(repeat->inputs[0], all, false, 1);
  write(repeat->distinct ? ") UNION (" : ") UNION ALL (");
  recursiveScope = owner;
  recursiveStep(repeat->inputs[1], all);
  recursiveScope.reset();
  write(")");
}

void CanonicalRelSqlRenderer::verifyWorkingTable(const RelNode &n) {
  if (!recursiveScope || n.workingTableOf != *recursiveScope || !n.table || !n.workingSeed)
    fail(n.origin, "relational SQL working table is outside its recursive step");
  const auto &owner = modelQuery(plan, n.query);
  const auto &binding = owner.tables.at(*n.table);
  if (binding.workingTableOf != *recursiveScope || !binding.definition ||
      binding.definition->columns.size() != n.outputs.size() ||
      node(n.workingSeed).outputs.size() != n.outputs.size())
    fail(n.origin, "relational SQL working-table output shape is incomplete");
  for (std::size_t i = 0; i < n.outputs.size(); ++i) {
    if (n.outputs[i].query != owner.id || n.outputs[i].table != *n.table ||
        n.outputs[i].name != binding.definition->columns[i].name)
      fail(n.origin, "relational SQL working-table column identity changed",
           DiagnosticCode::InvalidQueryShape);
  }
}

void CanonicalRelSqlRenderer::workingFrom(const Input &source) {
  identifier(cteName(*recursiveScope));
  tableAliasSpace();
  identifier(source.alias);
}

void CanonicalRelSqlRenderer::workingTable(const RelNode &n, const Demand &needed, bool visible) {
  verifyWorkingTable(n);
  Input source{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size())};
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) { column(source, i); });
  write(" FROM ");
  workingFrom(source);
}

void CanonicalRelSqlRenderer::recursiveStep(RelId id, const Demand &needed) {
  const auto &root = node(id);
  const auto *projectNode = root.kind == RelKind::Project ? &root : nullptr;
  const auto &body = projectNode ? unary(*projectNode) : root;
  const auto *filter = body.kind == RelKind::Filter ? &body : nullptr;
  const auto &sourceNode = filter ? unary(*filter) : body;
  if (filter) sameShape(*filter, sourceNode);
  const std::size_t pCount = projectNode ? projectNode->rexKeys.size() : 0;
  if (projectNode && pCount != projectNode->outputs.size())
    fail(root.origin, "relational SQL recursive projection needs explicit columns");
  if (projectNode && sourceNode.kind == RelKind::Join && sourceNode.inputs.size() == 2 &&
      !sourceNode.distinct && !sourceNode.correlated &&
      (sourceNode.join == JoinKind::Inner || sourceNode.join == JoinKind::Cross)) {
    auto left = input(sourceNode.inputs[0]);
    auto right = input(sourceNode.inputs[1]);
    const bool leftWorking = left.node->kind == RelKind::WorkingTableScan;
    const bool rightWorking = right.node->kind == RelKind::WorkingTableScan;
    if (leftWorking == rightWorking ||
        hasPredicates(sourceNode) == (sourceNode.join == JoinKind::Cross))
      fail(root.origin, "relational SQL recursive join needs one direct working-table input");
    verifyWorkingTable(*(leftWorking ? left.node : right.node));
    write("SELECT ");
    fields(root, needed, false, [&](auto i) { emitKey(*projectNode, i, {&left, &right}); });
    const auto suffix = collectSuffix([&] {
      if (sourceNode.join == JoinKind::Inner) {
        write(" ON ");
        predicates(sourceNode, {&left, &right});
      }
      if (filter) {
        write(" WHERE ");
        predicates(*filter, {&left, &right});
      }
    });
    write(" FROM ");
    if (leftWorking) workingFrom(left);
    else from(sourceNode.inputs[0], left, 1);
    write(sourceNode.join == JoinKind::Inner ? " INNER JOIN " : " CROSS JOIN ");
    if (rightWorking) workingFrom(right);
    else from(sourceNode.inputs[1], right, 1);
    appendSuffix(suffix);
    return;
  }
  if (sourceNode.kind != RelKind::WorkingTableScan) {
    if (root.kind == RelKind::Values) {
      rows(id, needed, false, 1);
      return;
    }
    fail(root.origin, "relational SQL recursive member needs a direct working-table input");
  }
  verifyWorkingTable(sourceNode);
  Input source{&sourceNode, "r" + std::to_string(++nextAlias), Demand(sourceNode.outputs.size())};
  write("SELECT ");
  fields(root, needed, false, [&](auto i) {
    if (projectNode) emitKey(*projectNode, i, {&source});
    else column(source, i);
  });
  write(" FROM ");
  workingFrom(source);
  if (filter) {
    write(" WHERE ");
    predicates(*filter, {&source});
  }
}

void CanonicalRelSqlRenderer::emitCtes() {
  const bool recursive = std::any_of(ctes.begin(), ctes.end(),
                                     [](const auto &entry) { return entry.second.recursive; });
  for (std::size_t i = 0; i < cteOrder.size(); ++i) {
    const auto id = cteOrder[i];
    const auto &definition = ctes.at(id);
    const auto width = node(definition.root).outputs.size();
    if (!width) fail(node(definition.root).origin, "relational SQL CTE has no output shape");
    write(i ? ", " : (recursive && policy.supportsRecursiveKeyword) ? "WITH RECURSIVE " : "WITH ");
    identifier(cteName(id));
    write(" AS ");
    if (policy.supportsCteMaterializedHint) {
      if (definition.materialization == CteMaterialization::Materialized) write("MATERIALIZED ");
      if (definition.materialization == CteMaterialization::NotMaterialized)
        write("NOT MATERIALIZED ");
    }
    write("(");
    if (definition.recursive) recursiveDefinition(id, definition);
    else rows(definition.root, Demand(width, true), false, 0);
    write(")");
  }
  if (!cteOrder.empty()) write(" ");
}

void CanonicalRelSqlRenderer::positionalProjection(const RelNode &n, const Demand &needed,
                                                   bool visible, std::size_t depth) {
  const auto sourceId = n.inputs.front();
  auto source = input(sourceId);
  if (n.outputs.size() != source.node->outputs.size())
    fail(n.origin, "relational SQL positional projection changed the column count",
         DiagnosticCode::InvalidQueryShape);
  const auto *binding = n.kind == RelKind::Subquery ? &relationalBinding(n) : nullptr;
  if (n.correlated && (outerInputs.empty() || !binding ||
                       modelQuery(plan, binding->query).scope.parent != n.query))
    fail(n.origin, "relational SQL correlated input requires its LATERAL scope");
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) { column(source, i); });
  write(" FROM ");
  if (binding && !binding->name.empty()) {
    if (!ctes.count(binding->query))
      fail(n.origin, "relational SQL CTE was not declared", DiagnosticCode::InvalidQueryShape);
    identifier(cteName(binding->query));
    tableAliasSpace();
    identifier(source.alias);
  } else {
    from(sourceId, source, depth);
  }
}

void CanonicalRelSqlRenderer::distinctRows(const RelNode &n, const Demand &needed, bool visible,
                                           std::size_t depth) {
  const auto sourceId = n.inputs.front();
  auto source = input(sourceId);
  sameShape(n, *source.node);
  if (n.outputs.empty())
    fail(n.origin, "relational SQL DISTINCT requires its complete row shape");
  const bool narrowed = std::find(needed.begin(), needed.end(), false) != needed.end();
  const Input allFields{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size(), true)};
  if (narrowed) {
    auto deduplicated = allFields;
    write("SELECT ");
    inputColumns(n, deduplicated, needed, visible);
    write(" FROM (");
  }
  write("SELECT DISTINCT ");
  inputColumns(n, source, allFields.columns, narrowed ? false : visible);
  write(" FROM ");
  from(sourceId, source, depth);
  if (narrowed) {
    write(")");
    tableAliasSpace();
    identifier(allFields.alias);
  }
}

void CanonicalRelSqlRenderer::scalarCalc(const RelNode &n, const Demand &needed, bool visible,
                                         std::size_t depth) {
  const auto sourceId = n.inputs.front();
  auto source = input(sourceId);
  const std::size_t keyCount = n.rexKeys.size();
  write("SELECT ");
  if (!keyCount) {
    sameShape(n, *source.node);
    inputColumns(n, source, needed, visible);
  } else {
    if (keyCount != n.outputs.size())
      fail(n.origin, "relational SQL Calc has incomplete projection",
           DiagnosticCode::InvalidQueryShape);
    fields(n, needed, visible, [&](auto i) { emitKey(n, i, {&source}); });
  }
  const auto suffix = collectSuffix([&] {
    if (hasPredicates(n)) {
      write(" WHERE ");
      predicates(n, {&source});
    }
  });
  write(" FROM ");
  from(sourceId, source, depth);
  appendSuffix(suffix);
}

void CanonicalRelSqlRenderer::project(const RelNode &n, const ModelStatement &q,
                                      const Demand &needed, bool visible, std::size_t depth) {
  auto sourceId = n.inputs.front();
  const auto &child = node(sourceId);
  const bool windowed = child.kind == RelKind::Window;
  if (windowed) {
    const auto &below = unary(child);
    sameShape(child, below);
    if (child.query != q.id)
      fail(child.origin, "relational SQL window input is outside its query block");
    sourceId = child.inputs.front();
  }
  const auto &body = node(sourceId);
  const RelNode *having = nullptr;
  const RelNode *group = nullptr;
  if (body.kind == RelKind::Aggregate) {
    group = &body;
  } else if (body.kind == RelKind::Filter && body.inputs.size() == 1 &&
             node(body.inputs.front()).kind == RelKind::Aggregate) {
    having = &body;
    group = &node(body.inputs.front());
  }
  if (group) {
    visit(group->origin);
    if (having) visit(having->origin);
    if (group->query != q.id || group->distinct ||
        (having && (having->query != q.id || !hasPredicates(*having))))
      fail(group->origin, "invalid grouped projection shape", DiagnosticCode::InvalidQueryShape);
    sameShape(*group, unary(*group));
    sourceId = group->inputs.front();
  }
  auto source = input(sourceId);
  bool star = false;
  if (!group && n.rexKeys.size() == 1) {
    const auto *firstExpr = tryExprAt(n.rexKeys.front());
    star = firstExpr && firstExpr->kind == ModelExprKind::Star;
  }
  const std::size_t keyCount = n.rexKeys.size();
  if (!star && (keyCount != n.outputs.size() || !keyCount))
    fail(n.origin, "relational SQL projection requires explicit columns");
  const auto mode = windowed ? (group ? ExpressionScope::GroupedWindow : ExpressionScope::Windowed)
                             : (group ? ExpressionScope::Grouped : ExpressionScope::Scalar);
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) {
    if (star) {
      const auto &outputs = source.node->outputs;
      const auto same = [&](const auto &candidate) { return sameColumn(candidate, n.outputs[i]); };
      const auto position = std::find_if(outputs.begin(), outputs.end(), same);
      if (position == outputs.end() || std::find_if(position + 1, outputs.end(), same) != outputs.end())
        fail(n.origin, "relational SQL wildcard field is ambiguous",
             DiagnosticCode::InvalidQueryShape);
      column(source, static_cast<std::size_t>(position - outputs.begin()));
      return;
    }
    emitKey(n, i, {&source}, mode);
  });
  const auto suffix = collectSuffix([&] {
    if (group) groupBy(*group, source);
    if (having) {
      write(" HAVING ");
      predicates(*having, {&source}, ExpressionScope::Grouped);
    }
  });
  write(" FROM ");
  from(sourceId, source, depth);
  appendSuffix(suffix);
}

void CanonicalRelSqlRenderer::groupingUnion(const RelNode &n, const ModelStatement &query,
                                            const Demand &needed, bool visible,
                                            std::size_t depth) {
  if (!canonicalIsUnionAll(n) || query.setOperation || query.groupingSets.empty() ||
      n.inputs.size() < 2 || n.inputs.size() > 32)
    fail(n.origin, "relational SQL set operation needs verified grouping-set branches");
  for (std::size_t arm = 0; arm < n.inputs.size(); ++arm) {
    const auto id = n.inputs[arm];
    const auto &branch = node(id);
    sameShape(n, branch);
    if (branch.kind != RelKind::Project || branch.query != query.id ||
        branch.rexKeys.size() != query.projections.size())
      fail(branch.origin, "invalid grouping-set branch projection",
           DiagnosticCode::InvalidQueryShape);
    auto *group = &unary(branch);
    if (group->kind == RelKind::Filter) {
      if (!query.having || group->query != query.id || group->rexPredicates.empty())
        fail(group->origin, "invalid grouping-set branch HAVING",
             DiagnosticCode::InvalidQueryShape);
      group = &unary(*group);
    }
    if (group->kind != RelKind::Aggregate || !group->rexGroupingSets.empty())
      fail(group->origin, "invalid grouping-set branch aggregate",
           DiagnosticCode::InvalidQueryShape);
    for (std::size_t i = 0; i < branch.rexKeys.size(); ++i) {
      visit(branch.origin);
      const auto *rp = tryExprAt(branch.rexKeys[i]);
      if (!rp)
        fail(branch.origin, "grouping-set branch output type changed",
             DiagnosticCode::InvalidQueryShape);
      const auto &result = *rp;
      const auto &original = exprAt(query.id, query.projections[i].expression);
      if (!result.sqlType || result.sqlType != original.sqlType)
        fail(result.origin, "grouping-set branch output type changed",
             DiagnosticCode::InvalidQueryShape);
    }
    if (arm) write(" UNION ALL ");
    write("(");
    rows(id, needed, visible, depth + 1);
    write(")");
  }
}

void CanonicalRelSqlRenderer::coerce(const RelNode &n, const Demand &needed, bool visible,
                                     std::size_t depth) {
  auto source = input(n.inputs.front());
  sameShape(n, *source.node);
  if (n.integerWidenings.empty() || n.integerWidenings.size() > n.outputs.size())
    fail(n.origin, "relational SQL integer widening needs valid output ordinals");
  std::vector<int> widths(n.outputs.size(), 0);
  for (const auto &coercion : n.integerWidenings) {
    visit(n.origin);
    const auto fromBits = signedIntegerBits(plan.program.types.get(coercion.source));
    const auto toBits = signedIntegerBits(plan.program.types.get(coercion.target));
    if (coercion.ordinal >= widths.size() || widths[coercion.ordinal] || !fromBits || !toBits ||
        *fromBits >= *toBits || integerWidth(n.inputs.front(), coercion.ordinal) != fromBits)
      fail(n.origin, "relational SQL integer widening is not verified");
    widths[coercion.ordinal] = *toBits;
  }
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) {
    if (!widths[i]) {
      column(source, i);
      return;
    }
    write("CAST(");
    column(source, i);
    write(widths[i] == 64 ? " AS bigint)" : " AS integer)");
  });
  write(" FROM ");
  from(n.inputs.front(), source, depth);
}

void CanonicalRelSqlRenderer::setMembership(const RelNode &n, const Demand &needed, bool visible,
                                            std::size_t depth) {
  const bool narrow = std::find(needed.begin(), needed.end(), false) != needed.end();
  if (narrow) {
    Input projected{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size())};
    write("SELECT ");
    inputColumns(n, projected, needed, visible);
    write(" FROM (");
    setMembership(n, Demand(n.outputs.size(), true), false, depth + 1);
    write(")");
    tableAliasSpace();
    identifier(projected.alias);
    return;
  }
  auto left = input(n.inputs.front());
  write("SELECT DISTINCT ");
  fields(n, needed, visible, [&](auto i) { column(left, i); });
  write(" FROM ");
  from(n.inputs.front(), left, depth);
  for (std::size_t arm = 1; arm < n.inputs.size(); ++arm) {
    auto right = input(n.inputs[arm]);
    std::fill(right.columns.begin(), right.columns.end(), true);
    write(arm == 1 ? " WHERE " : " AND ");
    if (n.setKind == SetKind::Except) write("NOT ");
    write("EXISTS (SELECT 1 FROM ");
    from(n.inputs[arm], right, depth);
    write(" WHERE ");
    for (std::size_t i = 0; i < n.outputs.size(); ++i) {
      visit(n.origin);
      if (i) write(" AND ");
      column(left, i);
      write(" IS NOT DISTINCT FROM ");
      column(right, i);
    }
    write(")");
  }
}

void CanonicalRelSqlRenderer::setBranchAggregate(const RelNode &n, const Demand &needed,
                                                 bool visible, std::size_t depth) {
  constexpr std::string_view branchName = "quesail_branch";
  Input combined{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size(), true)};
  write("SELECT ");
  inputColumns(n, combined, needed, visible);
  write(" FROM (");
  for (std::size_t arm = 0; arm < n.inputs.size(); ++arm) {
    auto source = input(n.inputs[arm]);
    if (arm) write(" UNION ALL ");
    write("SELECT ");
    fields(n, combined.columns, false, [&](auto i) { column(source, i); });
    write(", ");
    write(std::to_string(arm));
    write(" AS ");
    identifier(branchName);
    write(" FROM ");
    from(n.inputs[arm], source, depth);
  }
  write(")");
  tableAliasSpace();
  identifier(combined.alias);
  write(" GROUP BY ");
  for (std::size_t i = 0; i < n.outputs.size(); ++i) {
    visit(n.origin);
    if (i) write(", ");
    column(combined, i);
  }
  write(" HAVING ");
  for (std::size_t arm = 0; arm < n.inputs.size(); ++arm) {
    visit(n.origin);
    if (arm) write(" AND ");
    write("COUNT(*) FILTER (WHERE ");
    identifier(combined.alias);
    write(".");
    identifier(branchName);
    write(" = ");
    write(std::to_string(arm));
    write(n.setKind == SetKind::Except && arm ? ") = 0" : ") > 0");
  }
}

void CanonicalRelSqlRenderer::setOperation(const RelNode &n, const ModelStatement &query,
                                           const Demand &needed, bool visible, std::size_t depth) {
  if (!query.setOperation && !query.groupingSets.empty()) {
    groupingUnion(n, query, needed, visible, depth);
    return;
  }
  if (n.inputs.size() < 2 || n.inputs.size() > 64)
    fail(n.origin, "relational SQL set operation needs bounded explicit arms");
  std::vector<int> widths(n.outputs.size());
  std::vector<bool> exactNumeric(n.outputs.size());
  std::vector<const SqlType *> exactScalars(n.outputs.size());
  const bool allowExactNumeric =
      n.setKind == SetKind::Union && !n.distinct && n.setAlgorithm == SetAlgorithm::Native;
  const bool allowNativeScalars =
      n.setAlgorithm == SetAlgorithm::Native && nativePostgres(plan.program.sourceProfile());
  for (std::size_t arm = 0; arm < n.inputs.size(); ++arm) {
    const auto child = n.inputs[arm];
    if (n.outputs.size() != node(child).outputs.size())
      fail(n.origin, "relational SQL set operation changed the column count",
           DiagnosticCode::InvalidQueryShape);
    for (std::size_t i = 0; i < n.outputs.size(); ++i) {
      const auto width = integerWidth(child, i);
      const bool exact = !width && allowExactNumeric && exactNumericUnionState(child, i);
      const auto *scalar = !width && !exact && allowNativeScalars
                               ? directUnionFieldType(child, i)
                               : nullptr;
      const auto *expectedScalar = arm ? exactScalars[i] : scalar;
      if ((!width && !exact && !scalar) || (arm && exact != exactNumeric[i]) ||
          ((scalar || expectedScalar) &&
           (!scalar || !expectedScalar || !identicalPostgresUnionTypes(*scalar, *expectedScalar))) ||
          (n.setAlgorithm != SetAlgorithm::Native && arm && width != widths[i]))
        fail(n.origin,
             "relational SQL set inputs require verified integer types, matching native columns or exact aggregate states");
      if (!arm) {
        widths[i] = width.value_or(0);
        exactNumeric[i] = exact;
        exactScalars[i] = scalar;
      }
    }
  }
  if (n.setAlgorithm != SetAlgorithm::Native) {
    if (!n.distinct || n.setKind == SetKind::Union || n.outputs.empty() ||
        (n.setAlgorithm == SetAlgorithm::CorrelatedExists && n.setKind != SetKind::Intersect))
      fail(n.origin, "alternate relational SQL set requires distinct intersection or difference");
    if (n.setAlgorithm == SetAlgorithm::BranchAggregate)
      setBranchAggregate(n, needed, visible, depth);
    else
      setMembership(n, needed, visible, depth);
    return;
  }
  std::string_view keyword;
  switch (n.setKind) {
  case SetKind::Union: keyword = " UNION"; break;
  case SetKind::Intersect: keyword = " INTERSECT"; break;
  case SetKind::Except: keyword = " EXCEPT"; break;
  }
  Input combined{&n, "r" + std::to_string(++nextAlias), Demand(n.outputs.size())};
  write("SELECT ");
  inputColumns(n, combined, needed, visible);
  write(" FROM (");
  // Non-ALL sets and INTERSECT/EXCEPT account for every field when comparing rows.
  const auto armsDemand = canonicalIsUnionAll(n) ? combined.columns : Demand(n.outputs.size(), true);
  for (std::size_t i = 0; i < n.inputs.size(); ++i) {
    if (i) {
      write(keyword);
      write(n.distinct ? " " : " ALL ");
    }
    write("(");
    rows(n.inputs[i], armsDemand, false, depth + 1);
    write(")");
  }
  write(")");
  tableAliasSpace();
  identifier(combined.alias);
}

void CanonicalRelSqlRenderer::membership(const RelNode &n, const Demand &needed, bool visible,
                                         std::size_t depth) {
  const auto keys = resolveMembershipColumns(n);
  if (!keys) fail(n.origin, "relational SQL membership needs a verified equality key pair");
  auto outer = input(n.inputs[0]);
  auto inner = input(n.inputs[1]);
  const auto slot = [&](const Input &source, const ColumnRef &field) {
    const auto &columns = source.node->outputs;
    const auto match = [&](const auto &candidate) { return sameColumn(candidate, field); };
    const auto found = std::find_if(columns.begin(), columns.end(), match);
    if (found == columns.end() || std::find_if(found + 1, columns.end(), match) != columns.end())
      fail(n.origin, "relational SQL membership key has no unique input slot",
           DiagnosticCode::InvalidQueryShape);
    return static_cast<std::size_t>(found - columns.begin());
  };
  const auto outerKey = slot(outer, keys->first);
  const auto innerKey = slot(inner, keys->second);
  outer.columns[outerKey] = true;
  inner.columns[innerKey] = true;
  if (n.kind == RelKind::MarkJoin) {
    const auto width = outer.node->outputs.size();
    if (n.outputs.size() != width + 1 ||
        !std::equal(outer.node->outputs.begin(), outer.node->outputs.end(), n.outputs.begin(),
                    sameColumn))
      fail(n.origin, "relational SQL mark join changed left output shape",
           DiagnosticCode::InvalidQueryShape);
    write("SELECT ");
    fields(n, needed, visible, [&](auto i) {
      if (i < width) {
        column(outer, i);
        return;
      }
      if (n.distinct) {
        write("(");
        column(outer, outerKey);
        write(" IN (SELECT ");
        column(inner, innerKey);
        write(" FROM ");
        from(n.inputs[1], inner, depth);
        write("))");
      } else {
        write("(EXISTS (SELECT 1 FROM ");
        from(n.inputs[1], inner, depth);
        write(" WHERE ");
        column(outer, outerKey);
        write(" = ");
        column(inner, innerKey);
        write("))");
      }
    });
    write(" FROM ");
    from(n.inputs[0], outer, depth);
    return;
  }
  write("SELECT ");
  inputColumns(n, outer, needed, visible);
  write(" FROM ");
  from(n.inputs[0], outer, depth);
  if (isNullAwareAntiJoin(n)) {
    write(" WHERE ");
    column(outer, outerKey);
    write(" NOT IN (SELECT ");
    column(inner, innerKey);
    write(" FROM ");
    from(n.inputs[1], inner, depth);
    write(")");
    return;
  }
  write(n.kind == RelKind::AntiJoin ? " WHERE NOT EXISTS (SELECT 1 FROM "
                                    : " WHERE EXISTS (SELECT 1 FROM ");
  from(n.inputs[1], inner, depth);
  write(" WHERE ");
  column(outer, outerKey);
  write(" = ");
  column(inner, innerKey);
  write(")");
}

void CanonicalRelSqlRenderer::rowExpansion(const RelNode &n, const Demand &needed, bool visible,
                                           std::size_t depth) {
  const bool series = n.kind == RelKind::Series;
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || n.inputs.empty() ||
      (series ? (n.rexKeys.size() < 2 || n.rexKeys.size() > 3) : n.rexKeys.size() != 1))
    fail(n.origin, "invalid native PostgreSQL row expansion");
  auto source = input(n.inputs.front());
  const auto width = source.node->outputs.size();
  if (n.outputs.size() != width + (n.withOrdinality ? 2 : 1) ||
      !std::equal(source.node->outputs.begin(), source.node->outputs.end(), n.outputs.begin(),
                  sameColumn))
    fail(n.origin, "native row expansion changed input field identity",
         DiagnosticCode::InvalidQueryShape);
  const auto alias = "r" + std::to_string(++nextAlias);
  write("SELECT ");
  fields(n, needed, visible, [&](auto ordinal) {
    if (ordinal < width) {
      column(source, ordinal);
    } else {
      identifier(alias);
      write(".");
      identifier(ordinal == width ? "value" : "ordinality");
    }
  });
  const auto call = collectSuffix([&] {
    write(series ? " CROSS JOIN LATERAL pg_catalog.generate_series("
                 : " CROSS JOIN LATERAL pg_catalog.unnest(");
    if (series) {
      for (std::size_t i = 0; i < n.rexKeys.size(); ++i) {
        if (i) write(", ");
        emitKey(n, i, {&source});
      }
    } else {
      integerArrayArgument(n.rexKeys.front(), source);
    }
    write(n.withOrdinality ? ") WITH ORDINALITY AS " : ") AS ");
    identifier(alias);
    write("(");
    identifier("value");
    if (n.withOrdinality) {
      write(", ");
      identifier("ordinality");
    }
    write(")");
  });
  write(" FROM ");
  from(n.inputs.front(), source, depth);
  appendSuffix(call);
}

void CanonicalRelSqlRenderer::pivot(const RelNode &n, const ModelStatement &q,
                                    const Demand &needed, bool visible, std::size_t depth) {
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || n.inputs.size() != 1 || !n.table ||
      *n.table >= q.tables.size())
    fail(n.origin, "relational SQL needs a resolved PostgreSQL PIVOT");
  const auto &table = q.tables[*n.table];
  auto source = input(n.inputs.front());
  const auto &shape = table.pivot;
  if (!shape || !table.definition || !table.definition->complete || !table.pivotInput ||
      source.node->outputs.size() != table.pivotInput->columns.size() ||
      n.outputs.size() != table.definition->columns.size() ||
      n.outputs.size() != shape->groupingOrdinals.size() + shape->buckets.size() ||
      shape->axisOrdinals.empty() || shape->buckets.empty())
    fail(n.origin, "invalid relational SQL PIVOT shape", DiagnosticCode::InvalidQueryShape);
  const auto &aggregate = shape->aggregate;
  if (aggregate != "COUNT" && aggregate != "SUM" && aggregate != "MIN" && aggregate != "MAX" &&
      aggregate != "AVG")
    fail(n.origin, "relational SQL cannot emit this PIVOT aggregate");
  if (!shape->argumentOrdinal && aggregate != "COUNT")
    fail(n.origin, "relational SQL PIVOT aggregate input is missing",
         DiagnosticCode::InvalidQueryShape);
  const auto groups = shape->groupingOrdinals.size();
  const auto sourceField = [&](std::size_t i) {
    if (i >= source.node->outputs.size())
      fail(n.origin, "invalid relational SQL PIVOT input ordinal",
           DiagnosticCode::InvalidQueryShape);
    const auto &field = source.node->outputs[i];
    if (field.query != q.id || field.table != *n.table ||
        field.name != table.pivotInput->columns[i].name)
      fail(n.origin, "relational SQL PIVOT changed an input binding",
           DiagnosticCode::InvalidQueryShape);
    column(source, i);
  };
  write("SELECT ");
  fields(n, needed, visible, [&](std::size_t i) {
    const auto &output = n.outputs[i];
    if (output.query != q.id || output.table != *n.table ||
        output.name != table.definition->columns[i].name)
      fail(n.origin, "relational SQL PIVOT changed an output binding",
           DiagnosticCode::InvalidQueryShape);
    if (i < groups) {
      sourceField(shape->groupingOrdinals[i]);
      return;
    }
    const auto &bucket = shape->buckets[i - groups];
    write("pg_catalog.");
    write(aggregate);
    write("(");
    if (shape->argumentOrdinal) sourceField(*shape->argumentOrdinal);
    else write("*");
    write(") FILTER (WHERE ");
    if (bucket.values.size() != shape->axisOrdinals.size())
      fail(bucket.origin, "invalid relational SQL PIVOT bucket width",
           DiagnosticCode::InvalidQueryShape);
    for (std::size_t j = 0; j < bucket.values.size(); ++j) {
      visit(bucket.origin);
      if (j) write(" AND ");
      sourceField(shape->axisOrdinals[j]);
      write(" = ");
      expression(q.id, bucket.values[j], {});
    }
    write(")");
  });
  const auto grouping = collectSuffix([&] {
    write(" GROUP BY ");
    if (!groups) write("()");
    for (std::size_t i = 0; i < groups; ++i) {
      if (i) write(", ");
      visit(n.origin);
      sourceField(shape->groupingOrdinals[i]);
    }
  });
  write(" FROM ");
  from(n.inputs.front(), source, depth);
  appendSuffix(grouping);
}

void CanonicalRelSqlRenderer::unpivot(const RelNode &n, const ModelStatement &q,
                                      const Demand &needed, bool visible, std::size_t depth) {
  if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || n.inputs.size() != 1 || !n.table ||
      *n.table >= q.tables.size())
    fail(n.origin, "relational SQL needs a resolved PostgreSQL UNPIVOT");
  const auto &table = q.tables[*n.table];
  auto source = input(n.inputs.front());
  const auto &shape = table.unpivot;
  if (!shape || !table.definition || !table.definition->complete || !table.unpivotInput ||
      source.node->outputs.size() != table.unpivotInput->columns.size() ||
      n.outputs.size() != table.definition->columns.size() ||
      n.outputs.size() !=
          shape->retainedOrdinals.size() + shape->descriptors.size() + shape->measures.size() ||
      shape->inputs.empty() || shape->inputs.size() != shape->inputOrdinals.size() ||
      shape->descriptors.empty() || shape->measures.empty())
    fail(n.origin, "invalid relational SQL UNPIVOT shape", DiagnosticCode::InvalidQueryShape);
  const auto checkField = [&](const ColumnRef &ref, const std::string &name) {
    visit(n.origin);
    if (ref.query != q.id || ref.table != *n.table || ref.name != name)
      fail(n.origin, "relational SQL UNPIVOT changed a column binding",
           DiagnosticCode::InvalidQueryShape);
  };
  for (std::size_t i = 0; i < n.outputs.size(); ++i)
    checkField(n.outputs[i], table.definition->columns[i].name);
  for (std::size_t i = 0; i < source.node->outputs.size(); ++i)
    checkField(source.node->outputs[i], table.unpivotInput->columns[i].name);
  const auto sourceField = [&](std::size_t i) {
    if (i >= source.node->outputs.size())
      fail(n.origin, "invalid relational SQL UNPIVOT input ordinal",
           DiagnosticCode::InvalidQueryShape);
    column(source, i);
  };
  const auto retained = shape->retainedOrdinals.size();
  const auto labels = shape->descriptors.size();
  const auto measures = shape->measures.size();
  const auto alias = "r" + std::to_string(++nextAlias);
  const auto expandedField = [&](std::size_t i) {
    identifier(alias);
    write(".");
    identifier(slotName(i));
  };
  write("SELECT ");
  fields(n, needed, visible, [&](std::size_t i) {
    if (i < retained) sourceField(shape->retainedOrdinals[i]);
    else expandedField(i - retained);
  });
  const auto expansion = collectSuffix([&] {
    write(" CROSS JOIN LATERAL (VALUES ");
    for (std::size_t i = 0; i < shape->inputs.size(); ++i) {
      const auto &branch = shape->inputs[i];
      const auto &ordinals = shape->inputOrdinals[i];
      if (ordinals.size() != measures || branch.columns.size() != measures ||
          (!branch.labels.empty() && branch.labels.size() != labels))
        fail(branch.origin, "invalid relational SQL UNPIVOT branch width",
             DiagnosticCode::InvalidQueryShape);
      if (i) write(", ");
      write("(");
      const auto defaultLabel =
          branch.labels.empty() ? unpivotDefaultLabel(branch.columns) : std::string{};
      for (std::size_t j = 0; j < labels; ++j) {
        visit(branch.origin);
        if (branch.labels.empty()) {
          unpivotText(defaultLabel, branch.origin);
        } else {
          const auto &value = exprAt(q.id, branch.labels[j]);
          if (value.kind == ModelExprKind::Null) write("NULL::pg_catalog.text");
          else if (value.kind == ModelExprKind::String) unpivotText(value.value, value.origin);
          else fail(value.origin, "relational SQL UNPIVOT requires text or NULL labels");
        }
        write(", ");
      }
      for (std::size_t j = 0; j < measures; ++j) {
        visit(branch.origin);
        if (j) write(", ");
        sourceField(ordinals[j]);
      }
      write(")");
    }
    write(")");
    tableAliasSpace();
    identifier(alias);
    write("(");
    for (std::size_t i = 0; i < labels + measures; ++i) {
      if (i) write(", ");
      identifier(slotName(i));
    }
    write(")");
    if (!shape->includeNulls.value_or(false)) {
      write(" WHERE ");
      for (std::size_t i = 0; i < measures; ++i) {
        if (i) write(" OR ");
        expandedField(labels + i);
        write(" IS NOT NULL");
      }
    }
  });
  write(" FROM ");
  from(n.inputs.front(), source, depth);
  appendSuffix(expansion);
}

void CanonicalRelSqlRenderer::join(const RelNode &n, const Demand &needed, bool visible,
                                   std::size_t depth) {
  const bool lateral = n.kind == RelKind::Correlate;
  if (n.inputs.size() != 2 || n.distinct || n.correlated != lateral)
    fail(n.origin,
         "relational SQL join needs two inputs and an explicit ON condition or CROSS JOIN");
  auto left = input(n.inputs[0]);
  auto right = input(n.inputs[1]);
  const auto width = left.node->outputs.size();
  if (n.outputs.size() != width + right.node->outputs.size())
    fail(n.origin, "relational join output width changed", DiagnosticCode::InvalidQueryShape);
  std::string_view op;
  switch (n.join) {
  case JoinKind::Inner: op = " INNER JOIN "; break;
  case JoinKind::Left: op = " LEFT JOIN "; break;
  case JoinKind::Right: op = " RIGHT JOIN "; break;
  case JoinKind::Full: op = " FULL JOIN "; break;
  case JoinKind::Cross: op = " CROSS JOIN "; break;
  default: fail(n.origin, "relational SQL join kind is unsupported");
  }
  if (lateral) {
    if (n.correlationKeys) {
      if ((n.join != JoinKind::Inner && n.join != JoinKind::Left) || !resolveCorrelationColumns(n))
        fail(n.origin, "relational SQL requires a verified parameterized join key");
    } else {
      const auto &dependent = right.node->kind == RelKind::Project ? unary(*right.node) : *right.node;
      if ((n.join != JoinKind::Cross && n.join != JoinKind::Left) || !n.rexPredicates.empty() ||
          dependent.kind != RelKind::Subquery || dependent.query != n.query ||
          right.node->query != n.query)
        fail(n.origin, "relational SQL LATERAL requires CROSS or LEFT and a derived right input");
      const auto &binding = relationalBinding(dependent);
      const auto &inner = modelQuery(plan, binding.query);
      if (!binding.name.empty() || inner.scope.parent != n.query || !inner.scope.parentTables)
        fail(n.origin, "relational SQL LATERAL requires verified outer scope bindings");
    }
  } else if (hasPredicates(n) == (n.join == JoinKind::Cross)) {
    fail(n.origin, "relational SQL join predicate shape is unsupported");
  }
  write("SELECT ");
  fields(n, needed, visible, [&](auto i) {
    auto &source = i < width ? left : right;
    const auto ordinal = i < width ? i : i - width;
    if (!sameColumn(n.outputs[i], source.node->outputs[ordinal]))
      fail(n.origin, "relational join output position changed", DiagnosticCode::InvalidQueryShape);
    column(source, ordinal);
  });
  const auto suffix = collectSuffix([&] {
    if (lateral) {
      write(op);
      write("LATERAL ");
      if (n.correlationKeys) {
        auto probe = input(n.inputs.back());
        write("(SELECT ");
        inputColumns(*probe.node, probe, right.columns, false);
        const auto where = collectSuffix([&] {
          write(" WHERE ");
          predicates(n, {&left, &probe});
        });
        write(" FROM ");
        from(n.inputs.back(), probe, depth);
        appendSuffix(where);
        write(")");
        tableAliasSpace();
        identifier(right.alias);
        write(policy.supportsBooleanLiterals ? " ON TRUE" : " ON 1 = 1");
        return;
      }
      // Render the right input first to discover the outer columns it
      // needs; insert its SQL after the left input in the final statement.
      outerInputs.push_back(&left);
      from(n.inputs[1], right, depth);
      outerInputs.pop_back();
      if (n.join == JoinKind::Left) write(" ON TRUE");
      return;
    }
    if (!hasPredicates(n)) return;
    write(" ON ");
    predicates(n, {&left, &right});
  });
  write(" FROM ");
  from(n.inputs[0], left, depth);
  if (!lateral) {
    write(op);
    from(n.inputs[1], right, depth);
  }
  appendSuffix(suffix);
}

void CanonicalRelSqlRenderer::rows(RelId id, const Demand &needed, bool visible,
                                   std::size_t depth) {
  const auto &n = node(id);
  visit(n.origin);
  struct RestoreDepth {
    std::size_t &current;
    std::size_t previous;
    ~RestoreDepth() { current = previous; }
  } restoreDepth{rowDepth, rowDepth};
  rowDepth = depth;
  if (needed.size() != n.outputs.size())
    fail(n.origin, "relational SQL output demand has a different width",
         DiagnosticCode::InvalidQueryShape);
  if (depth >= std::min<std::size_t>(128, options.maxNesting))
    fail(n.origin, "relational SQL nesting limit exceeded", DiagnosticCode::ResourceLimit);
  if (visible && n.outputs.empty())
    fail(n.origin, "relational SQL needs explicit output columns");
  const auto &q = modelQuery(plan, n.query);
  if (q.kind != StatementKind::Select || q.selectInto)
    fail(n.origin, "relational SQL backend only emits read-only SELECT plans");
  if (n.kind == RelKind::Scan || n.kind == RelKind::Values) {
    if (!n.inputs.empty())
      fail(n.origin, "relational SQL leaf has an input", DiagnosticCode::InvalidQueryShape);
    if (n.kind == RelKind::Scan) scan(n, q, needed, visible);
    else values(n, needed, visible);
    return;
  }
  if (n.kind == RelKind::WorkingTableScan) {
    if (!n.inputs.empty())
      fail(n.origin, "invalid relational SQL working-table inputs",
           DiagnosticCode::InvalidQueryShape);
    workingTable(n, needed, visible);
    return;
  }
  if (n.kind == RelKind::Join || n.kind == RelKind::Correlate) {
    join(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Unnest || n.kind == RelKind::Series) {
    rowExpansion(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Unpivot) {
    unpivot(n, q, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Pivot) {
    pivot(n, q, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::SetOperation) {
    setOperation(n, q, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::SemiJoin || n.kind == RelKind::AntiJoin || n.kind == RelKind::MarkJoin) {
    membership(n, needed, visible, depth);
    return;
  }
  const auto &child = primary(n);
  if (n.kind == RelKind::Sample) {
    sameShape(n, child);
    if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || !n.sampling ||
        n.sampling->milliPercent > TableSampling::full)
      fail(n.origin, "relational SQL requires a valid PostgreSQL sample");
    if (child.kind == RelKind::Scan && child.inputs.empty()) {
      scan(child, q, needed, visible, &*n.sampling);
      return;
    }
    if (n.sampling->milliPercent == TableSampling::full) {
      rows(n.inputs.front(), needed, visible, depth + 1);
      return;
    }
    if (n.sampling->milliPercent != 0)
      fail(n.origin, "nontrivial sampling must retain its native scan");
    auto source = input(n.inputs.front());
    write("SELECT ");
    inputColumns(n, source, needed, visible);
    write(" FROM ");
    from(n.inputs.front(), source, depth);
    write(" WHERE FALSE");
    return;
  }
  if (n.kind == RelKind::Calc) {
    scalarCalc(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Subquery || n.kind == RelKind::Rename) {
    positionalProjection(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Coerce) {
    coerce(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Aggregate && n.distinct) {
    distinctRows(n, needed, visible, depth);
    return;
  }
  if (n.kind == RelKind::Project) {
    project(n, q, needed, visible, depth);
    return;
  }
  if (n.kind != RelKind::Sort && n.kind != RelKind::Limit && n.kind != RelKind::Filter)
    fail(n.origin, std::string("relational SQL backend does not support ") + canonicalRelKindName(n.kind));
  sameShape(n, child);
  const auto *ordering = n.kind == RelKind::Sort ? &n : nullptr;
  auto sourceId = n.inputs.front();
  if (n.kind == RelKind::Limit && child.kind == RelKind::Sort) {
    visit(child.origin);
    sameShape(child, unary(child));
    ordering = &child;
    sourceId = child.inputs.front();
  }
  auto source = input(sourceId);
  const bool useSqlServerTop =
      n.kind == RelKind::Limit && policy.pagination == PlanPaginationStyle::TopOrOffsetFetch &&
      !ordering && n.rowOffset && *n.rowOffset == 0 && n.rowLimit &&
      std::isfinite(*n.rowLimit) && *n.rowLimit >= 0 && *n.rowLimit <= 9007199254740991. &&
      std::floor(*n.rowLimit) == *n.rowLimit;
  write("SELECT ");
  if (useSqlServerTop) {
    write("TOP (");
    write(std::to_string(static_cast<std::uint64_t>(*n.rowLimit)));
    write(") ");
  }
  inputColumns(n, source, needed, visible);
  const auto suffix = collectSuffix([&] {
    if (n.kind == RelKind::Filter) {
      if (n.rexPredicates.empty()) fail(n.origin, "relational SQL filter needs a predicate");
      write(" WHERE ");
      predicates(n, {&source});
    }
    if (ordering) order(*ordering, source);
    if (n.kind == RelKind::Limit) page(n, ordering);
  });
  write(" FROM ");
  from(sourceId, source, depth);
  appendSuffix(suffix);
}

CanonicalRelSqlRenderer::CanonicalRelSqlRenderer(const LogicalPlan &p,
                                                 const GenerationOptions &limits,
                                                 DialectProfile target)
    : plan(p), policy(optimizerDialectPolicy(target)), options(limits) {}

std::string CanonicalRelSqlRenderer::run(RelId root) {
  if (!policy.supportsPlanSql)
    fail({}, "relational SQL generation is not supported for this dialect");
  // An unused data-modifying CTE is still executed by PostgreSQL. A
  // read-only emitter must reject one even when it is outside the root DAG.
  for (const auto &query : plan.program.queries) {
    visit(query.origin);
    if (query.kind != StatementKind::Select || query.selectInto)
      fail(query.origin, "relational SQL backend only emits read-only SELECT plans");
  }
  std::vector<bool> done(plan.nodes.size());
  std::vector<bool> active(plan.nodes.size());
  discoverCtes(root, done, active, 0);
  emitCtes();
  rows(root, Demand(node(root).outputs.size(), true), true, 0);
  write(";");
  return std::move(sql);
}

GeneratedSql renderCanonicalRelSql(const LogicalPlan &plan, RelId root, DialectProfile target,
                                   const GenerationOptions &options) {
  try {
    return {CanonicalRelSqlRenderer(plan, options, target).run(root), {}};
  } catch (const RenderFailure &error) {
    return {{}, {error.diagnostic}};
  } catch (const std::bad_alloc &) {
    return {{}, {{DiagnosticCode::ResourceLimit, {}, "relational SQL allocation failed"}}};
  } catch (const std::exception &error) {
    return {{}, {{DiagnosticCode::InvalidQueryShape, {}, error.what()}}};
  }
}

} // namespace quesail::sql::optimizer::ir_canonical_detail
