// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "model_ir.hpp"

namespace quesail::sql::compiler {

// Every link is local to one compiled statement. A source offset, rather
// than a normalized spelling, keeps self-joins and nested scopes distinct.
enum class AliasUse { Qualifier, UnqualifiedField, OutputReference, OutputExpression };

template<class Visit, class Stop>
void visitAliasReferences(const ModelProgram &model, Visit visit, Stop stop) {
  const auto written = [](SourceRange range) { return range.begin < range.end; };
  if (model.queries.empty() || stop()) return;
  std::vector<bool> positional(model.queries.size(), false);
  std::vector<const std::vector<SourceRange> *> headers(model.queries.size(), nullptr);
  for (const auto &query : model.queries) {
    if (stop()) return;
    for (const auto &cte : query.ctes) {
      if (stop()) return;
      if (cte.query && cte.query <= headers.size() && !cte.columnOrigins.empty())
        headers[cte.query - 1] = &cte.columnOrigins;
    }
    if (!query.id || query.id > positional.size() || query.kind != StatementKind::Select ||
        query.setOperation || query.valuesQuery || query.ext().googleSqlValueTable || query.hasCompositeExpansion)
      continue;
    bool direct = true;
    for (const auto &p : query.projections) {
      if (stop()) return;
      if (!p.expression || p.expression >= query.expressions.size()) {
        direct = false;
        continue;
      }
      const auto &value = query.expressions[p.expression];
      if (value.kind == ExprKind::Star || p.compositeFields || p.duckDbExpanded ||
          !p.trinoWildcardAliases.empty() || !p.trinoWildcardRelations.empty() ||
          !p.trinoWildcardColumns.empty()) {
        direct = false;
        continue;
      }
      if (written(p.aliasOrigin) && written(value.origin))
        visit(p.aliasOrigin, value.origin, AliasUse::OutputExpression);
    }
    positional[query.id - 1] = direct;
  }
  // A CTE declaration belongs to the producer. A derived column list
  // belongs to one scan only, even when it renames that same CTE again.
  const auto linkHeader = [&](QueryId id, const std::vector<SourceRange> &ranges) {
    if (!id || id > positional.size() || !positional[id - 1]) return;
    const auto &producer = model.queries[id - 1];
    if (ranges.size() > producer.projections.size()) return;
    for (std::size_t slot = 0; slot < ranges.size(); ++slot) {
      if (stop()) return;
      const auto expression = producer.projections[slot].expression;
      if (written(ranges[slot])) visit(ranges[slot], producer.expressions[expression].origin,
                                      AliasUse::OutputExpression);
    }
  };
  for (const auto &query : model.queries) {
    if (stop()) return;
    if (query.id && query.id <= headers.size() && headers[query.id - 1])
      linkHeader(query.id, *headers[query.id - 1]);
    for (const auto &input : query.tables) {
      if (stop()) return;
      if (!input.columnAliasOrigins.empty() && !input.workingTableOf && !input.pivot && !input.unpivot &&
          !input.rowMatch && !input.ordinalityColumn)
        linkHeader(input.query, input.columnAliasOrigins);
    }
    for (const auto &e : query.expressions) {
      if (stop()) return;
      const auto &ext = e.extraOrEmpty();
      if ((e.kind != ExprKind::Name && e.kind != ExprKind::Star) || !written(e.origin) ||
          e.localSymbol || ext.localRecordMember || !ext.coalescedBindings.empty()) continue;
      if (e.outputColumn) {
        if (e.kind == ExprKind::Name && !ext.expandedOutputField && *e.outputColumn < query.projections.size()) {
          const auto declaration = query.projections[*e.outputColumn].aliasOrigin;
          if (written(declaration)) visit(declaration, e.origin, AliasUse::OutputReference);
        }
        continue;
      }
      const auto source = [&](const auto &ref) -> const ModelTable * {
        if (!ref.scope || ref.scope > model.queries.size()) return nullptr;
        const auto &tables = model.queries[ref.scope - 1].tables;
        return ref.table < tables.size() ? &tables[ref.table] : nullptr;
      };
      const auto *table = e.binding ? source(*e.binding) : ext.rowBinding ? source(*ext.rowBinding) : nullptr;
      const auto declaration = table ? table->aliasOrigin : ext.qualifierDeclaration;
      if (written(declaration))
        visit(declaration, e.origin, written(ext.qualifierDeclaration) || ext.rowBinding
            ? AliasUse::Qualifier : AliasUse::UnqualifiedField);

      if (!table || !e.binding || table->workingTableOf || table->pseudo || table->pivot ||
          table->unpivot || table->rowMatch || table->ordinalityColumn || table->postgresTableFunction ||
          table->postgresJsonTable || table->sqlServerFunction || !table->definition ||
          !table->definition->arityKnown || !table->definition->complete) continue;
      const auto &columns = table->definition->columns;
      const auto slot = e.binding->column;
      if (slot >= columns.size()) continue;
      // A positional rename belongs to this scan of a base table or query.
      if (slot < table->columnAliases.size()) {
        if (slot < table->columnAliasOrigins.size() && table->columnAliases[slot] == columns[slot].name)
          visit(table->columnAliasOrigins[slot], e.origin, AliasUse::OutputReference);
        continue;
      }
      // Only cross the derived-table boundary for a one-to-one projection.
      if (!table->query || table->query > positional.size() || !positional[table->query - 1]) continue;
      const auto &outputs = model.queries[table->query - 1].projections;
      if (columns.size() != outputs.size()) continue;
      const auto *header = headers[table->query - 1];
      if (header && slot < header->size()) {
        visit((*header)[slot], e.origin, AliasUse::OutputReference);
      } else {
        const auto &p = outputs[slot];
        if (written(p.aliasOrigin) && !p.alias.empty() && p.alias == columns[slot].name)
          visit(p.aliasOrigin, e.origin, AliasUse::OutputReference);
      }
    }
  }
}

} // namespace quesail::sql::compiler
