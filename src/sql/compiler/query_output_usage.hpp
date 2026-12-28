#pragma once

#include "parser.hpp"
#include <algorithm>
#include <unordered_map>

namespace quesail::sql::compiler::detail {

// Editor-only read analysis. A producer can be scanned under several names
// and column alias lists. Map reads back through (scope, table, ordinal), not
// through spelling, and union all scans of the same query. Never rewrite SQL.
class QueryOutputUsage {
  struct Reads {
    bool opaque = false;
    std::vector<bool> columns;
    std::vector<SourceRange> declaredNames;
  };
  Compilation &c;
  std::unordered_map<QueryId, Reads> reads;
  std::size_t remaining;
  bool step() {
    if (!remaining) return false;
    if ((remaining & 255u) == 0 && c.options.shouldStop && c.options.shouldStop()) {
      remaining = 0;
      return false;
    }
    --remaining;
    return true;
  }
  void cover(QueryId id) {
    if (id) reads[id].opaque = true;
  }
  Reads *scan(const ModelTable &input) {
    if (!input.query || !step()) return nullptr;
    auto &entry = reads[input.query];
    if (entry.opaque) return nullptr;
    // These sources do not have a one-to-one output index mapping.
    const auto &shape = input.definition;
    if (!shape || !shape->arityKnown || !shape->complete || input.pseudo ||
        input.workingTableOf || input.pivot || input.unpivot || input.rowMatch ||
        input.ordinalityColumn || input.postgresTableFunction || input.postgresJsonTable ||
        input.sqlServerFunction || shape->columns.empty() ||
        shape->columns.size() > c.options.limits.columnsPerQuery) {
      entry.opaque = true;
      return nullptr;
    }
    if (entry.columns.empty()) entry.columns.resize(shape->columns.size());
    else if (entry.columns.size() != shape->columns.size()) {
      entry.opaque = true;
      return nullptr;
    }
    return &entry;
  }
  const ModelTable *source(QueryId scope, std::size_t table) const {
    if (!scope || scope > c.model.queries.size()) return nullptr;
    const auto &sources = c.model.queries[scope - 1].tables;
    return table < sources.size() ? &sources[table] : nullptr;
  }
  void read(const ModelTable &input, std::size_t ordinal) {
    if (auto *entry = scan(input)) {
      if (ordinal >= entry->columns.size()) entry->opaque = true;
      else entry->columns[ordinal] = true;
    }
  }
  void use(const ColumnBinding &column) {
    const auto *input = source(column.scope, column.table);
    if (!input || !input->query) return;
    // The virtual __set_result scans the left side for the output schema,
    // not as a real consumer of every column of that operand.
    if (input->pseudo && c.model.queries[column.scope - 1].setOperation) return;
    read(*input, column.column);
  }
  void distributeUnion(const ModelStatement &query, const std::vector<bool> &used) {
    const auto &set = *query.setOperation;
    // DISTINCT, INTERSECT, EXCEPT and recursive comparisons can depend on
    // the entire row. Only a positional UNION ALL preserves independent slots.
    if (set.kind != SetKind::Union || !set.all || set.recursive || query.limitBy ||
        query.ext().fabricWarehouseOrderAll || query.ext().googleSqlValueTable) return;
    for (const auto &order : query.orderBy)
      if (!order.expression || order.expression >= query.expressions.size() ||
          !query.expressions.at(order.expression).outputColumn) return;
    for (auto child : {set.left, set.right}) {
      if (child <= query.id || child > c.model.queries.size()) continue;
      const auto &arm = c.model.queries[child - 1];
      if (arm.projections.size() != used.size()) continue;
      auto &target = reads[child];
      if (target.opaque) continue;
      if (target.columns.empty()) target.columns = used;
      else if (target.columns.size() != used.size()) target.opaque = true;
      else for (std::size_t i = 0; i < used.size(); ++i) {
        if (!step()) return;
        if (used[i]) target.columns[i] = true;
      }
    }
  }
  static bool simple(const ModelStatement &query) {
    return query.kind == StatementKind::Select && !query.setOperation && !query.distinct &&
        query.distinctOn.empty() && !query.groupByAll && !query.valuesQuery &&
        !query.hasCompositeExpansion && !query.ext().googleSqlValueTable && !query.ext().mySqlQueryGroup &&
        !query.ext().sqlServerOutput && !query.ext().fabricWarehouseOrderAll;
  }

public:
  explicit QueryOutputUsage(Compilation &compilation)
      : c(compilation), remaining(c.options.unreferencedOutputLimit
            ? std::min<std::size_t>(c.options.limits.nodes, 125000) * 8 : 0) {}
  bool enabled() const { return remaining && c.model.queries.size() > 1; }
  bool inspectSource() { return step(); }

  // A written CTE column list or derived-table header gives an expression
  // another display location. Per-scan renames of a shared CTE are not its
  // declaration: the same output can have many different consumer names.
  void declaration(QueryId id, const std::vector<SourceRange> &ranges) {
    if (!id || ranges.empty() || !enabled()) return;
    auto &out = reads[id].declaredNames;
    for (const auto &r : ranges) { if (!step()) return; out.push_back(r); }
  }
  void declaration(QueryId id, const std::vector<NamePart> &names) {
    if (!id || names.empty() || !enabled()) return;
    auto &ranges = reads[id].declaredNames;
    for (const auto &name : names) {
      if (!step()) return;
      ranges.push_back(name.range);
    }
  }

  // The binder still has lexical frames for correlated references and the
  // dialect's actual name comparison. An incomplete catalog can leave a name
  // unbound. Protect any plausible read without creating a binding.
  template<class Equal>
  void possible(const ModelTable &input, std::string_view name, Equal equal) {
    auto *entry = scan(input);
    if (!entry) return;
    for (std::size_t i = 0; i < entry->columns.size(); ++i) {
      if (!step()) return;
      if (equal(input.definition->columns[i].name, name)) entry->columns[i] = true;
    }
  }
  void whole(const ModelTable &input) {
    if (input.query && step()) cover(input.query);
  }

  void joinKey(const ModelStatement &owner, const std::vector<ColumnBinding> &bindings) {
    for (const auto &key : bindings) {
      if (!step()) return;
      if (key.table < owner.tables.size()) read(owner.tables[key.table], key.column);
    }
  }

  bool canAnalyzeOutputs() const {
    if (!enabled() || !c.syntaxValid) return false;
    for (const auto &d : c.diagnostics) {
      if (d.code != DiagnosticCode::UnknownTable &&
          d.code != DiagnosticCode::UnknownColumn &&
          d.code != DiagnosticCode::AmbiguousColumn &&
          d.code != DiagnosticCode::UnknownRoutine &&
          d.code != DiagnosticCode::UnknownParameter &&
          d.code != DiagnosticCode::RoutineArgumentCount &&
          d.code != DiagnosticCode::RoutineArgumentName) {
        return false;
      }
    }
    return true;
  }

  void finish() {
    if (!canAnalyzeOutputs()) return;
    // Ordinary scripts with unrelated top-level statements need no second
    // walk of their expression arenas.
    if (reads.empty() && std::none_of(c.model.queries.begin(), c.model.queries.end(), [](const auto &q) {
          return std::any_of(q.tables.begin(), q.tables.end(), [](const auto &t) {
            return t.query && !t.pseudo && !t.workingTableOf;
          });
        })) return;
    for (const auto &q : c.model.queries) {
      if (!step()) return;
      bool all = q.kind != StatementKind::Select;
      for (const auto &p : q.projections) {
        if (!step()) return;
        if (p.expression >= q.expressions.size()) { all = true; break; }
        const auto &item = q.expressions.at(p.expression);
        // COUNT(*) reads cardinality, not every projected value. Qualified
        // stars are recorded in bindName at the frame where they resolved.
        if ((item.kind == ExprKind::Star && item.name.size() < 2) || p.compositeFields ||
            !p.trinoWildcardRelations.empty() || !p.trinoWildcardColumns.empty())
          all = true;
      }
      // A wildcard argument to a row constructor or a dialect function
      // such as OBJECT_CONSTRUCT(*) may consume every column. COUNT(*)
      // and COUNT_BIG(*) are the special cardinality-only forms.
      for (const auto &expr : q.expressions) {
        if (all) break;
        if (!step()) return;
        for (const auto operand : expr.operands) {
          if (!step()) return;
          if (operand >= q.expressions.size()) return;
          const auto &argument = q.expressions[operand];
          if (argument.kind != ExprKind::Star || argument.name.size() >= 2) continue;
          if (expr.kind == ExprKind::Call && expr.name.size() == 1 &&
              expr.operands.size() == 1 && !expr.distinct &&
              (expr.nameQuoted.empty() || !expr.nameQuoted.front())) {
            const auto name = asciiUpper(expr.name.front());
            if (name == "COUNT" || (name == "COUNT_BIG" && c.dialect == Dialect::SQLServer)) continue;
          }
          all = true;
          break;
        }
      }
      for (const auto &input : q.tables) {
        if (!step()) return;
        if (q.setOperation && input.pseudo) continue;
        if (all) whole(input);
        else scan(input);
      }
      for (const auto &expr : q.expressions) {
        if (!step()) return;
        if (expr.binding) use(*expr.binding);
        for (const auto &column : expr.extraOrEmpty().coalescedBindings) {
          if (!step()) return;
          use(column);
        }
        if (expr.extraOrEmpty().rowBinding) {
          const auto &row = *expr.extraOrEmpty().rowBinding;
          if (const auto *input = source(row.scope, row.table)) whole(*input);
        }
      }
    }
    // Delay publication until all consumers (including later siblings and
    // correlated subqueries) have been visited. Budget exhaustion is silent.
    std::vector<UnreferencedOutput> result;
    for (const auto &query : c.model.queries) {
      if (!step()) return;
      const auto found = reads.find(query.id);
      if (found == reads.end() || found->second.opaque) continue;
      auto &used = found->second.columns;
      if (used.size() != query.projections.size()) continue;
      for (const auto &expr : query.expressions) {
        if (!step()) return;
        if (expr.outputColumn && *expr.outputColumn < used.size()) used[*expr.outputColumn] = true;
      }
      if (query.setOperation) {
        // The lowerer reserves a parent's ID before descending to its
        // operands. Propagate live ordinals once in parent-to-child order.
        distributeUnion(query, used);
        continue;
      }
      if (!simple(query)) continue;
      // Expansion can shift every subsequent ordinal. Even equal widths
      // don't prove a stable correspondence (renames, exclusions, etc.).
      if (std::any_of(query.projections.begin(), query.projections.end(), [&](const auto &p) {
            return p.compositeFields || p.sqlServerAssignment ||
                p.expression >= query.expressions.size() ||
                query.expressions.at(p.expression).kind == ExprKind::Star;
          })) continue;
      for (std::size_t i = 0; i < used.size(); ++i) {
        if (!step()) return;
        if (used[i]) continue;
        const auto &projection = query.projections[i];
        if (projection.expression >= query.expressions.size()) continue;
        const auto &expr = query.expressions.at(projection.expression);
        auto range = expr.origin;
        if (range.begin >= range.end) continue;
        if (projection.aliasOrigin.begin < projection.aliasOrigin.end) {
          range.begin = std::min(range.begin, projection.aliasOrigin.begin);
          range.end = std::max(range.end, projection.aliasOrigin.end);
        }
        if (range.begin < query.origin.begin || range.end > query.origin.end ||
            range.end > c.source.text().size()) continue;
        const auto &names = found->second.declaredNames;
        const auto header = i < names.size() ? names[i] : SourceRange{};
        result.push_back({query.id, i, range, header});
        if (result.size() >= c.options.unreferencedOutputLimit) break;
      }
      if (result.size() >= c.options.unreferencedOutputLimit) break;
    }
    if (!remaining || (c.options.shouldStop && c.options.shouldStop())) return;
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {
      return a.range.begin < b.range.begin;
    });
    c.unreferencedOutputs = std::move(result);
  }
};
} // namespace quesail::sql::compiler::detail
