// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <functional>

namespace quesail::sql::compiler::model_detail {

namespace {
std::vector<NamePart> makeWrittenParts(const std::vector<std::string> &cols,
                                       const std::vector<SourceRange> &origins = {},
                                       SourceRange fallback = {}) {
  std::vector<NamePart> parts;
  parts.reserve(cols.size());
  for (std::size_t i = 0; i < cols.size(); ++i)
    parts.push_back({cols[i], false, i < origins.size() ? origins[i] : fallback});
  return parts;
}
} // namespace

OrderItem Lowering::lowerOrderItem(const std::unordered_map<ExprId, ExprId> &ids, OrderItem order) const {
      order.expression = ids.at(order.expression);
      if (order.clickHouseFill) {
        auto fill = std::make_shared<ClickHouseOrderFill>(*order.clickHouseFill);
        fill->from = ids.at(fill->from);
        fill->to = ids.at(fill->to);
        fill->step = ids.at(fill->step);
        fill->staleness = ids.at(fill->staleness);
        order.clickHouseFill = std::move(fill);
      }
      return order;
}

void Lowering::bindClickHouseFill(ModelSelect &m, const Visible &scope, const Ctes &ctes, const Frames &frames,
                                  PendingExpressions &pendingQueries, const std::shared_ptr<const Shape> &shape) {
      const auto bindOperand = [&](ExprId id) {
        bind(m, id, scope, true, ctes, frames, pendingQueries, shape, 1, false, true);
      };
      for (const auto &order : m.orderBy)
        if (const auto &fill = order.clickHouseFill)
          for (const auto id : {fill->from, fill->to, fill->step, fill->staleness})
            bindOperand(id);
      if (m.ext().clickHouseInterpolation)
        for (const auto &item : m.ext().clickHouseInterpolation->items) {
          bindOperand(item.target);
          bindOperand(item.expression);
        }
}

bool Lowering::lowerCtesAndSetOp(const ModelStatement &s, ModelSelect &m,
                                 const std::unordered_map<ExprId, ExprId> &ids, Ctes &ctes, const Frames &outer,
                                 Ctes *mySqlQueryCtes, const ModelStatement::CTE *recursiveCte, bool commandBody,
                                 PendingExpressions &pendingQueries) {
    std::unordered_set<std::string> localCtes;
    if (!s.ctes.empty()) ctes.local.reserve(s.ctes.size());
    if (s.recursiveWith)
      for (const auto &syntax : s.ctes)
        ctes.local[cteKey(syntax.name)] = {};
    m.ctes.resize(s.ctes.size());
    for (const auto index : cteDependencyOrder(s)) {
      const auto &syntax = s.ctes[index];
      ModelSelect::CTE out;
      out.name = syntax.name;
      out.origin = syntax.origin;
      out.materialization = syntax.materialization;
      const auto key = cteKey(out.name);
      if (!localCtes.insert(key).second)
        c.report(DiagnosticCode::DuplicateAlias, syntax.origin,
                 "duplicate CTE name: " + out.name);
      const auto &body=parsed.query(syntax.query);
      const bool writes=body.kind!=StatementKind::Select && body.kind!=StatementKind::DialectDataTransfer;
      if (writes && loweringDepth != 1 && !commandBody)
        c.report(DiagnosticCode::InvalidQueryShape,syntax.origin,
                 "a data-modifying CTE must belong to a top-level statement");
      const bool fabric = c.options.extension == SqlExtension::FabricWarehouse;
      if (fabric) fabricCteDefinitions.push_back(key);
      // For implicit recursion, build a working descriptor only when the
      // step actually names this CTE. Schema-qualified tables remain physical.
      bool recursiveStep = s.recursiveWith;
      if (!recursiveStep && body.setOperation && body.ctes.empty() &&
          detail::allowsRecursiveStep(c.dialect, c.options.extension, false, !syntax.columns.empty(), *body.setOperation)) {
        const auto &step = parsed.query(body.setOperation->right);
        recursiveStep = std::any_of(step.tables.begin(), step.tables.end(), [&](const auto &table) {
          return table.name.size() == 1 && cteKey(table.name.front()) == key;
        });
      }
      out.query = run(body, ctes, outer, recursiveStep ? &syntax : nullptr);
      if (fabric) fabricCteDefinitions.pop_back();
      const auto &lowered=c.model.queries[out.query-1];
      const bool returns=!writes || !lowered.returning.empty();
      auto definition = output(lowered, OutputUse::Relation); if (body.kind == StatementKind::DialectDataTransfer) { definition.complete = false; definition.arityKnown = false; }
      deduplicateDuckDbColumns(definition);
      definition.name = out.name;
      if (!syntax.columns.empty()) {
        if (syntax.columns.size() > c.options.limits.columnsPerQuery)
          limit("CTE column count limit exceeded");
        chargeColumns(syntax.columns.size());
        if (definition.arityKnown &&
            (definition.columns.size() < syntax.columns.size() ||
             (!dialectSemanticTraits(c.dialect).isPostgres && definition.columns.size() != syntax.columns.size())))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.origin,
                   "CTE column list does not match query output count");
        out.columns = syntax.columns;
        out.columnOrigins = syntax.columnOrigins;
        outputUsage.declaration(out.query, syntax.columnOrigins);
        assignCteColumns(definition, out.columns, syntax.origin);
      }
      applySqliteBooleanOutputNames(definition);
      if (syntax.search || syntax.cycle) bindCteTraversal(syntax, m, out, definition, ids);
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      ctes.local[key] = {out.query, out.definition, 0, 0, out.materialization, returns};
      m.ctes[index] = std::move(out);
    }
    if (s.setOperation) {
      if (m.ext().derbyCursor && m.ext().derbyCursor->mode == DerbyCursorMode::Update)
        c.report(DiagnosticCode::InvalidQueryShape, m.ext().derbyCursor->origin,
                 "Derby FOR UPDATE requires a simple SELECT over one base table");
      auto set = *s.setOperation;
      const auto leftBegin = c.model.queries.size();
      const auto beforeOperands = ctes.mySqlWithClauses;
      set.left = run(parsed.query(set.left), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes = ctes.mySqlWithClauses != beforeOperands;
      auto definition = output(c.model.queries.at(set.left - 1));
      // A WITH local to a PostgreSQL UNION may introduce independent helpers.
      // It was bound above without the working table. A local binding of the
      // same name shadows the outer CTE in both arms.
      const bool recursiveCandidate = recursiveCte && set.kind == SetKind::Union &&
          (s.ctes.empty() || (dialectSemanticTraits(activeProfile()).isNativePostgres &&
                              !ctes.local.count(cteKey(recursiveCte->name))));
      if (recursiveCandidate) {
        const auto name = recursiveCte->name;
        if (s.limit && hasFeatureGrammar(activeProfile(), SqlFeature::BoundedRecursiveUnion)) {
          for (auto i = leftBegin; i < c.model.queries.size(); ++i) {
            checkStop(c);
            for (const auto &table : c.model.queries[i].tables)
              if (!table.query && !table.pseudo && table.name.size() == 1 && relationEquals(table.name.front(), name))
                c.report(DiagnosticCode::UnsupportedSyntax, table.sourceNameOrigin,
                         "bounded recursive CTE currently requires a single recursive member");
          }
        }
        auto working = definition;
        working.name = name;
        if (!recursiveCte->columns.empty()) {
          if (recursiveCte->columns.size() > c.options.limits.columnsPerQuery)
            limit("recursive CTE column count limit exceeded");
          chargeColumns(recursiveCte->columns.size());
          assignCteColumns(working, recursiveCte->columns, recursiveCte->origin);
        }
        applySqliteBooleanOutputNames(working);
        const auto member = static_cast<QueryId>(c.model.queries.size() + 1);
        ctes.local[cteKey(name)] = {set.left, std::make_shared<const TableDefinition>(std::move(working)), m.id, member};
      }
      set.right = run(parsed.query(set.right), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes |= ctes.mySqlWithClauses != beforeOperands &&
          (!s.orderBy.empty() || s.limit || s.offset);
      const auto &member = c.model.queries.at(set.right - 1);
      if (dialectSemanticTraits(c.dialect).isMySql && member.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      const auto right = output(member);
      if (recursiveCandidate && validateRecursiveMember(s, member, m.id)) {
        set.recursive = true;
        const bool declaredPostgresColumns = dialectSemanticTraits(activeProfile()).isNativePostgres &&
                                             !recursiveCte->columns.empty();
        if (!dialectSemanticTraits(c.dialect).isMariaDb && ((!definition.arityKnown && !declaredPostgresColumns) || (!definition.complete && recursiveCte->columns.empty())))
          c.report(DiagnosticCode::UnsupportedSyntax, s.origin,
                   "recursive CTE seed output needs a known shape and named columns");
      }
      m.setOperation = set;
      const auto &seed = c.model.queries.at(set.left - 1);
      if (seed.ext().googleSqlValueTable && member.ext().googleSqlValueTable) {
        auto valueTable = std::make_shared<ModelGoogleSqlValueTable>();
        valueTable->syntax = seed.ext().googleSqlValueTable->syntax;
        valueTable->arityKnown = seed.ext().googleSqlValueTable->arityKnown && member.ext().googleSqlValueTable->arityKnown;
        m.mutExt().googleSqlValueTable = std::move(valueTable);
      } else if (seed.ext().googleSqlValueTable || member.ext().googleSqlValueTable) {
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "GoogleSQL set operands must agree on whether they produce value tables");
      }
      if (!m.ext().googleSqlValueTable && !set.byName && definition.arityKnown && right.arityKnown &&
          definition.columns.size() != right.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "set operands must return the same number of columns");
      definition.arityKnown &= right.arityKnown;
      definition.complete &= definition.arityKnown;
      for (std::size_t i = 0;
           i < definition.columns.size() && i < right.columns.size(); ++i) {
        auto &a = definition.columns[i].type;
        const auto b = right.columns[i].type;
        if (set.recursive)
          continue; // Recursive columns use the seed descriptor; exact type checks run after binding.
        if (a == ValueType::Null)
          a = b;
        else if (b != ValueType::Null && a != b)
          a = (a == ValueType::Integer && b == ValueType::Decimal) ||
                      (a == ValueType::Decimal && b == ValueType::Integer)
                  ? ValueType::Decimal
                  : ValueType::Unknown;
      }
      ModelTable result;
      result.name = {"__set_result"};
      result.alias = "__set_result";
      result.query = set.left;
      result.pseudo = true;
      definition.name = "__set_result";
      result.definition = std::make_shared<const TableDefinition>(definition);
      m.tables.push_back(result);
      m.scope.tables.push_back({result.alias, 0});
      for (std::size_t i = 0; i < definition.columns.size(); ++i) {
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.origin;
        column.name = {definition.columns[i].name};
        column.type = definition.columns[i].type;
        column.binding = ColumnBinding{0, i, m.id};
        auto id = ExprId(m.expressions.size());
        m.expressions.push_back(std::move(column));
        m.projections.push_back({id, definition.columns[i].name});
      }
      const auto shape = shapeForTables(m, {0});
      queryShapes[m.id] = shape;
      for (const auto &sourceOrder : s.orderBy) {
        const auto order = lowerOrderItem(ids, sourceOrder);
        m.orderBy.push_back(order);
        auto &expression = m.expressions.at(order.expression);
        if (expression.kind == ExprKind::Name && expression.name.size() != 1)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "set ORDER BY cannot use an operand table qualifier");
        else if (expression.kind == ExprKind::Number) {
          bool valid = false;
          try {
            auto n = std::stoull(expression.value);
            valid = expression.value.find_first_not_of("0123456789") ==
                        std::string::npos &&
                    n > 0 &&
                    (!definition.arityKnown || n <= definition.columns.size());
            if (valid && definition.arityKnown)
              expression.outputColumn = std::size_t(n - 1);
          } catch (...) {
          }
          if (!valid)
            c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                     "set ORDER BY position is outside the output column list");
        } else if (expression.kind != ExprKind::Name &&
                   !(dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)))
          c.report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                   "set ORDER BY in this baseline accepts output names or "
                   "column positions");
        else
          bind(m, order.expression, {0}, true, ctes, {}, pendingQueries, shape);
      }
      bindClickHouseFill(m, {0}, ctes, {}, pendingQueries, shape);
      bind(m, m.ext().cubridOrderFilter, {0}, true, ctes, {}, pendingQueries, shape);
      m.limit = ids.at(s.limit);
      m.offset = ids.at(s.offset);
      m.limitSyntax = s.limitSyntax;
      m.limitWithTies = s.limitWithTies;
      m.limitUnit = s.limitUnit;
      if (s.rowNumberRange) {
        const auto &range = *s.rowNumberRange;
        m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
        for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
          bind(m, endpoint, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      bind(m, m.limit, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      return true;
    }
    return false;
}

void Lowering::lowerCommandsAndInspections(const ModelStatement &s, ModelSelect &m, std::size_t tableOffset,
                                           const std::unordered_map<ExprId, ExprId> &ids, const Ctes &ctes,
                                           const Frames &outer, PendingExpressions &pendingQueries) {
    if (s.pragma) {
      auto &pragma = m.pragma.emplace(*s.pragma);
      pragma.argument = ids.at(pragma.argument);
    }
    if (s.ext().sqliteMaintenance) {
      auto &maint = m.mutExt().sqliteMaintenance.emplace(*s.ext().sqliteMaintenance);
      maint.filename = ids.at(maint.filename);
      if (maint.action == SqliteMaintenanceAction::Vacuum)
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      bind(m, maint.filename, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
    }
    if (s.ext().sqlServerUpdateStatistics) {
      const auto &statistics = *s.ext().sqlServerUpdateStatistics;
      std::set<std::string> written;
      for (const auto &name : statistics.statistics) {
        checkStop(c);
        if (!written.insert(name).second)
          c.report(DiagnosticCode::InvalidQueryShape, statistics.tableOrigin, "statistics name appears more than once");
      }
      if (catalog && !catalog->findTable(names, statistics.table) &&
          catalog->tableLookupComplete(names, statistics.table))
        c.report(DiagnosticCode::UnknownTable, statistics.tableOrigin,
                 "UPDATE STATISTICS target not found in the supplied catalog");
      validateSqlServerStatisticsOptions(c, statistics.options, false);
      m.mutExt().sqlServerUpdateStatistics = statistics;
    }
    if (const auto &source = s.ext().sqlServerPartitionDdl) {
      auto command = std::make_shared<ModelSqlServerPartition>(*source);
      for (auto &boundary : command->boundaries) {
        boundary = ids.at(boundary);
        bind(m, boundary, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
      }
      m.mutExt().sqlServerPartitionDdl = std::move(command);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPartitionDdl(c, m);
    }
    if (s.ext().sqlServerCreateStatistics) {
      auto &statistics = m.mutExt().sqlServerCreateStatistics.emplace(*s.ext().sqlServerCreateStatistics);
      statistics.filter = ids.at(statistics.filter);
      const auto *definition = m.tables.empty() ? nullptr : m.tables.front().definition.get();
      validateTargetColumns(statistics.columns, makeWrittenParts(statistics.columns, {}, statistics.tableOrigin), definition, "statistics");
      validateSqlServerStatisticsOptions(c, statistics.options, true, statistics.filter != 0);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (!s.ext().sqlServerDropStatistics.empty()) {
      std::set<std::pair<std::vector<std::string>, std::string>> written;
      for (const auto &target : s.ext().sqlServerDropStatistics) {
        checkStop(c);
        auto key = target.table;
        auto keyName = target.name;
        if (catalog && catalog->columnNameEquals("a", "A")) {
          for (auto &part : key) part = asciiUpper(part);
          keyName = asciiUpper(keyName);
        }
        if (!written.emplace(std::move(key), std::move(keyName)).second)
          c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics name appears more than once on this relation");
        if (catalog && catalog->current()) {
          if (!catalog->findTable(names, target.table) && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, target.origin, "DROP STATISTICS target not found in the supplied catalog");
          const auto matches = [&](const auto &index) {
            checkStop(c);
            return columnEquals(index, target.name);
          };
          if (!catalog->matchingTableObjects(names, target.table, CatalogObjectKind::Index, 1, matches).empty())
            c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics owned by an index require DROP INDEX");
        }
      }
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.ext().postgresStatistics) {
      auto &statistics = m.mutExt().postgresStatistics.emplace(*s.ext().postgresStatistics);
      for (auto &element : statistics.elements) element.expression = ids.at(element.expression);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.ext().sqlServerBulkInsert) {
      const auto &bulk = *s.ext().sqlServerBulkInsert;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      for (const auto &item : bulk.options) {
        if (item.ignored) continue;
        if (const auto *columns = std::get_if<std::vector<BasicSqlServerBulkOrder<std::string>>>(&item.value)) {
          for (const auto &column : *columns) {
            checkStop(c);
            if (definition && definition->complete &&
                std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &candidate) {
                  return columnEquals(candidate.name, column.column);
                }))
              c.report(DiagnosticCode::UnknownColumn, column.origin, "BULK INSERT ORDER column not found");
          }
        }
      }
    }
    if (const auto *fabricCopySrc = s.ext<BasicFabricCopy<NamePart>>()) {
      const auto &source = *fabricCopySrc;
      auto copy = BasicFabricCopy<std::string>{};
      copy.format = source.format;
      copy.sources = source.sources;
      copy.options = source.options;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto *identity = definition && definition->fabricWarehouse && definition->fabricWarehouse->identity
                                 ? &*definition->fabricWarehouse->identity : nullptr;
      const auto identityInsert = std::find_if(source.options.begin(), source.options.end(), [](const auto &option) {
        return option.kind == FabricCopyOptionKind::IdentityInsert;
      });
      const bool copyIdentity = identityInsert != source.options.end() && std::get<bool>(identityInsert->value);
      bool mapsIdentity = false;
      for (const auto &mapping : source.columns) {
        checkStop(c);
        auto name = identifier(c, mapping.target);
        if (std::any_of(copy.columns.begin(), copy.columns.end(), [&](const auto &column) {
              return columnEquals(column.target, name);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, mapping.target.range, "Fabric COPY target column appears more than once");
        if (definition && definition->complete &&
            std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &column) {
              return columnEquals(column.name, name);
            }))
          c.report(DiagnosticCode::UnknownColumn, mapping.target.range, "Fabric COPY target column not found");
        if (identity && columnEquals(*identity, name)) {
          mapsIdentity = true;
          if (mapping.defaultValue)
            c.report(DiagnosticCode::InvalidQueryShape, mapping.origin, "Fabric COPY cannot supply a default for its IDENTITY column");
        }
        const auto value = ids.at(mapping.defaultValue);
        if (value)
          bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
        copy.columns.push_back({std::move(name), value, mapping.sourceField, mapping.origin});
      }
      if (identity && (copyIdentity ? !copy.columns.empty() && !mapsIdentity : copy.columns.empty() || mapsIdentity))
        c.report(DiagnosticCode::InvalidQueryShape, s.origin, copyIdentity
            ? "Fabric COPY with IDENTITY_INSERT ON must map the IDENTITY column in its column list"
            : "Fabric COPY with IDENTITY_INSERT OFF requires a column list that omits the IDENTITY column");
      m.setExt<BasicFabricCopy<std::string>>(std::move(copy));
    }
    if (s.copy) {
      const auto &copy = *s.copy;
      if (const auto error = copyOptionError(copy, s.origin)) c.report(error->code, error->range, error->message);
      const auto checkColumns = [&](const auto &cols, const auto &origins, bool force) {
        std::set<std::string> seen;
        for (std::size_t i = 0; i < cols.size(); ++i) {
          checkStop(c);
          const auto range = i < origins.size() ? origins[i] : s.origin;
          if (!force && !seen.insert(cols[i]).second)
            c.report(DiagnosticCode::InvalidQueryShape, range, "COPY column appears more than once");
          if (m.target && m.target->definition && m.target->definition->complete &&
              std::none_of(m.target->definition->columns.begin(),m.target->definition->columns.end(),
                           [&](const auto &column){return columnEquals(column.name,cols[i]);}))
            c.report(DiagnosticCode::UnknownColumn, range, "COPY column not found in the supplied catalog");
          if (force && !copy.columns.empty() && std::find(copy.columns.begin(),copy.columns.end(),cols[i])==copy.columns.end())
            c.report(DiagnosticCode::InvalidQueryShape, range, "COPY FORCE column is not in the transfer column list");
        }
      };
      checkColumns(copy.columns, copy.columnOrigins, false);
      checkColumns(copy.forceQuote, copy.forceQuoteOrigins, true);
      checkColumns(copy.forceNotNull, copy.forceNotNullOrigins, true);
      checkColumns(copy.forceNull, copy.forceNullOrigins, true);
      if (s.where && !pendingQueries.queries.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(ids.at(s.where)).origin,
                 "COPY WHERE does not accept a subquery");
      m.copy = s.copy;
    }
    if (s.vacuum) {
      using Kind = VacuumOptionKind;
      const auto &vacuum = *s.vacuum;
      const bool analyzeStatement = s.kind == StatementKind::PostgresAnalyze;
      const std::string command = analyzeStatement ? "ANALYZE" : "VACUUM";
      const auto last = [&](Kind kind) -> const VacuumOption * {
        const auto option = std::find_if(vacuum.options.rbegin(), vacuum.options.rend(),
                                         [&](const auto &value) { return value.kind == kind; });
        return option == vacuum.options.rend() ? nullptr : &*option;
      };
      const auto enabled = [&](Kind kind, bool defaultValue = false) {
        const auto option = last(kind);
        if (!option) return defaultValue;
        const auto value = std::get_if<bool>(&option->argument);
        return !value || *value;
      };
      if (enabled(Kind::Full)) {
        if (const auto *parallel = last(Kind::Parallel); parallel && std::get<int>(parallel->argument) > 0)
          c.report(DiagnosticCode::InvalidQueryShape, parallel->origin, "VACUUM FULL cannot run in parallel");
        if (enabled(Kind::DisablePageSkipping))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::DisablePageSkipping)->origin,
                   "VACUUM FULL cannot disable page skipping");
        if (!enabled(Kind::ProcessToast, true))
          c.report(DiagnosticCode::InvalidQueryShape, last(Kind::ProcessToast)->origin,
                   "VACUUM FULL requires PROCESS_TOAST");
      }
      const bool analyze = analyzeStatement || enabled(Kind::Analyze);
      for (const auto &target : vacuum.targets) {
        checkStop(c);
        const auto colOrigin = [&](std::size_t i) {
          return i < target.columnOrigins.size() ? target.columnOrigins[i] : target.origin;
        };
        if (!target.columns.empty() && !analyze)
          c.report(DiagnosticCode::InvalidQueryShape, colOrigin(0),
                   "VACUUM column lists require the ANALYZE option");
        if (catalog) {
          const auto table = catalog->findTable(names, target.name);
          if (!table && catalog->tableLookupComplete(names, target.name))
            c.report(DiagnosticCode::UnknownTable, target.origin,
                     command + " target not found in supplied catalog snapshot");
          if (table && table->complete && table->arityKnown) for (std::size_t i = 0; i < target.columns.size(); ++i) {
            if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return catalog->columnNameEquals(column.name, target.columns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, colOrigin(i),
                       command + " column not found in supplied catalog snapshot");
          }
        }
      }
      m.vacuum = s.vacuum;
      m.transactionEffect = analyzeStatement ? TransactionEffect::TransactionalDdl : TransactionEffect::ForbiddenInTransaction;
    }
    if (s.kind == StatementKind::PostgresCheckpoint) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    else lowerDialectStatement(c, s, m);
    if (s.ext().mysqlHandler) {
      const auto &command = *s.ext().mysqlHandler;
      if (command.action == MySqlHandlerAction::Open && catalog) {
        const auto table = catalog->findTable(names, command.name);
        if (table && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, command.nameOrigin, "HANDLER OPEN requires a base table");
        else if (!table && catalog->current() && catalog->tableLookupComplete(names, command.name))
          c.report(DiagnosticCode::UnknownTable, command.nameOrigin, "HANDLER OPEN table not found");
      }
      if (command.action == MySqlHandlerAction::Read) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto active = script ? script->mysqlHandler(command.name.front()) : std::nullopt;
        ModelTable table;
        table.name = command.name; // The open handle's name is the visible SQL qualifier.
        table.alias = command.name.front();
        if (active && active->open) {
          if (auto definition = catalog->findTable(names, active->table)) {
            chargeColumns(definition->columns.size());
            if (command.index && !s.arguments.empty()) {
              auto keys = asciiUpper(*command.index) == "PRIMARY" && definition->primaryKeyKnown
                  ? definition->primaryKey : catalog->tableIndexKeys(names, active->table, *command.index);
              if (!keys.empty() && s.arguments.size() > keys.size())
                c.report(DiagnosticCode::InvalidQueryShape, command.indexOrigin,
                         "HANDLER key value count exceeds the number of index parts");
            }
            table.definition = std::make_shared<const TableDefinition>(std::move(*definition));
          }
        }
        m.scope.tables.push_back({table.alias, m.tables.size()});
        m.tables.push_back(std::move(table));
        ModelRelation relation;
        relation.table = m.tables.size() - 1;
        m.relations.push_back(relation);
        m.from = static_cast<RelationId>(m.relations.size());
      }
    }
    if (s.tableLock) {
      const auto &lock = *s.tableLock;
      std::set<std::pair<std::string, std::string>> sessionAliases;
      for (const auto &target : lock.targets) {
        checkStop(c);
        const SourceRange range = target.nameOrigin.end > target.nameOrigin.begin ? target.nameOrigin : target.origin;
        if (catalog) {
          const auto object = catalog->findTable(names, target.name);
          if (!object && catalog->current() && catalog->tableLookupComplete(names, target.name))
            c.report(DiagnosticCode::UnknownTable, range, "lock target not found in supplied catalog snapshot");
          if (object && dialectSemanticTraits(c.dialect).isPostgres && object->kind == ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, range, "PostgreSQL cannot lock a materialized view with LOCK TABLE");
          if (object && dialectSemanticTraits(c.dialect).isDb2 &&
              (object->kind != ObjectKind::Table || object->sessionTemporary || object->schema == "SYSIBM"))
            c.report(DiagnosticCode::InvalidQueryShape, range,
                     "Db2 LUW LOCK TABLE requires a persistent user table or a federated nickname");
          if (object && target.partition && object->kind == ObjectKind::View)
            c.report(DiagnosticCode::InvalidQueryShape, range, "an Oracle partition lock requires a table");
        }
        if (target.sessionMode) {
          const auto &database = target.name.size() == 2 ? target.name.front() : names.database;
          if (!sessionAliases.emplace(database, target.alias.value_or(target.name.back())).second)
            c.report(DiagnosticCode::DuplicateAlias, range,
                     "duplicate table or alias in LOCK TABLES");
        }
      }
      m.tableLock = s.tableLock;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.kind == StatementKind::UnlockTables)
      m.transactionEffect = TransactionEffect::Dynamic;
    if (const auto *unloadSyntax = s.ext<BasicAthenaUnload<NamePart>>()) {
      auto command = BasicAthenaUnload<std::string>{};
      const auto &syntax = *unloadSyntax;
      command.destination = syntax.destination;
      command.destinationOrigin = syntax.destinationOrigin;
      command.origin = syntax.origin;
      for (const auto &property : syntax.properties) {
        checkStop(c);
        if (const auto range = trinoColumnOrQuery(parsed, property.value))
          c.report(DiagnosticCode::InvalidQueryShape, *range, "Athena UNLOAD properties cannot reference columns or subqueries");
        command.properties.push_back({identifier(c, property.name), ids.at(property.value), property.origin});
      }
      m.setExt<BasicAthenaUnload<std::string>>(std::move(command));
    }
    if (s.ext().trinoSession) {
      auto &command = m.mutExt().trinoSession.emplace(*s.ext().trinoSession);
      const auto rawValue = command.value;
      command.value = ids.at(rawValue);
      if (const auto range = trinoColumnOrQuery(parsed, rawValue))
        c.report(DiagnosticCode::InvalidQueryShape, *range, "Trino session values cannot reference columns or subqueries");
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (m.ext().drillCommand && m.ext().drillCommand->kind != DrillCommandKind::Use) {
      auto definition = drillCommandOutput(m.ext().drillCommand->kind);
      chargeColumns(definition.columns.size());
      if (m.where) {
        // The metadata command evaluates WHERE against its own output columns.
        for (auto &expression : m.expressions)
          if (expression.kind == ExprKind::Name && expression.name.size() == 1)
            expression.name.front() = asciiUpper(expression.name.front());
      }
      ModelTable output;
      output.name = {definition.name};
      output.pseudo = true;
      output.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.scope.tables.push_back({output.name.front(), 0});
      m.tables.push_back(std::move(output));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.inspection) {
      auto &inspection = m.inspection.emplace(*s.inspection);
      const auto targetOrigin = inspection.targetOrigin.end > inspection.targetOrigin.begin
          ? inspection.targetOrigin : s.origin;
      if (isDorisGrammar(c.options.extension) && inspection.kind == InspectionKind::CreateDefinition &&
          inspection.object == InspectionObject::Procedure && !inspection.target.empty()) {
        if (!catalog || !catalog->routineLookupComplete(names, inspection.target, true))
          m.catalogChecked = false;
        else if (catalog->findRoutines(names, inspection.target, true).empty())
          c.report(DiagnosticCode::UnknownRoutine, targetOrigin,
                   "在指定数据库中未找到该存储过程");
      }
      if (inspection.dorisFunction) {
        const auto &signature = *inspection.dorisFunction;
        // Database snapshots are not a registry of GLOBAL or SESSION UDFs.
        // Resolve only the declared owner and only trust known formal lists.
        if (catalog && signature.scope == DorisFunctionScope::Default) {
          auto lookup = names;
          auto function = inspection.target;
          if (!signature.owner.empty()) {
            if (signature.owner.size() == 2) {
              lookup.database = signature.owner.front();
              lookup.separateMySqlSchema = true;
            }
            function = {signature.owner.back(), inspection.target.back()};
          }
          const auto candidates = catalog->findRoutines(lookup, function, false);
          if (!catalog->routineLookupComplete(lookup, function, false)) m.catalogChecked = false;
          else if (candidates.empty()) {
            c.report(DiagnosticCode::UnknownRoutine, targetOrigin,
                     "在指定数据库中未找到该函数");
          } else if (std::none_of(candidates.begin(), candidates.end(), [&](const RoutineDefinition &routine) {
                       return routine.variadic || !routine.parameters ||
                              routine.parameters->size() == signature.arguments.size();
                     })) {
            c.report(DiagnosticCode::RoutineArgumentCount, signature.origin, "函数签名的参数数量与可用重载不匹配");
          }
        } else m.catalogChecked = false;
      }
      inspection.pattern = ids.at(inspection.pattern);
      inspection.escape = ids.at(inspection.escape);
      if (inspection.doltRevision) {
        auto &revision = *inspection.doltRevision;
        revision.expression = ids.at(revision.expression);
        bind(m, revision.expression, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        m.catalogChecked = false;
      }
      const bool relation = inspection.kind == InspectionKind::Columns || olapPartitionListing(inspection.kind) ||
          (inspection.kind == InspectionKind::Describe && inspection.object == InspectionObject::Table) ||
          inspection.kind == InspectionKind::TableStatistics || inspection.kind == InspectionKind::DuckDbSummarize ||
          (inspection.kind == InspectionKind::Grants && inspection.object == InspectionObject::Table) ||
          inspection.kind == InspectionKind::Indexes || (inspection.kind == InspectionKind::CreateDefinition &&
          (inspection.object == InspectionObject::Table || inspection.object == InspectionObject::View ||
           inspection.object == InspectionObject::MaterializedView));
      if (relation && catalog && !inspection.doltRevision && !inspection.target.empty()) {
        // A synchronous Doris MV is a local rollup, not a schema object.
        // Only the base table can be resolved against a relation snapshot.
        const bool rollup = !inspection.dorisBaseTable.empty();
        auto targetName = rollup ? inspection.dorisBaseTable : inspection.target;
        if (inspection.pinotTableType)
          targetName.back() += *inspection.pinotTableType == PinotTableType::Offline ? "_OFFLINE" : "_REALTIME";
        if (inspection.database && targetName.size() == 1)
          targetName.insert(targetName.begin(), *inspection.database);
        if (inspection.catalog && targetName.size() == 2)
          targetName.insert(targetName.begin(), *inspection.catalog);
        const auto target = catalog->findTable(names, targetName);
        if (!target && catalog->tableLookupComplete(names, targetName))
          c.report(DiagnosticCode::UnknownTable, targetOrigin, "inspection target not found in supplied catalog snapshot");
        else if (target && target->kindKnown && isOlapExtension(c.options.extension) &&
                 (inspection.dorisBrief || inspection.object == InspectionObject::MaterializedView) &&
                 catalog->tableLookupComplete(names, targetName)) {
          if ((rollup || inspection.dorisBrief) && target->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, targetOrigin, "此语句要求指定基表");
          else if (!rollup && inspection.object == InspectionObject::MaterializedView &&
                   target->kind != ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, targetOrigin, "SHOW CREATE MATERIALIZED VIEW 需要物化视图");
        }
      }
      addInspectionOutput(m, inspectionOutput(inspection, names, c.options));
    }
    if (s.ext().vitessShow) {
      auto show = std::make_shared<ModelVitessShow>(*s.ext().vitessShow);
      show->pattern = ids.at(show->pattern);
      show->filter = ids.at(show->filter);
      if (show->kind == VitessShowKind::Migrations || show->kind == VitessShowKind::MigrationLogs) {
        const auto &route = names.vitessTarget;
        if (route && route->tablet != VitessTablet::Default && route->tablet != VitessTablet::Unknown &&
            route->tablet != VitessTablet::Primary)
          c.report(DiagnosticCode::InvalidQueryShape, show->origin, "Vitess migration inspection requires a primary tablet route");
      }
      addInspectionOutput(m, vitessShowOutput(*show));
      m.mutExt().vitessShow = std::move(show);
    }
    if (m.ext().vitessExplain) addInspectionOutput(m, vitessExplainOutput(m.ext().vitessExplain->mode));
    if (s.target) {
      ModelTable reference = *s.target;
      reference.lateralLeft = reference.lateralOuter = 0;
      foldRedshiftTable(reference);
      if (c.options.extension == SqlExtension::MySqlNdb && s.kind == StatementKind::Insert &&
          catalog && !reference.partitionSelection.empty()) {
        const auto target = catalog->findTable(names, reference.name);
        if (target && target->mysqlNdbEngine == true)
          c.report(DiagnosticCode::InvalidQueryShape, reference.partitionSelectionRange,
                   "explicit partition selection is unavailable on NDB tables");
      }
      if (reference.cockroachHints && tableOffset && m.targetTable)
        reference.cockroachHints = m.tables.at(*m.targetTable).cockroachHints;
      if (!tableOffset && !reference.sqlServerHints.empty())
        validateSqlServerTableHints(c, *s.target, reference, s.kind, catalog, names);
      m.targetReference = std::move(reference);
    }
}

std::optional<std::size_t> Lowering::lowerQuerySourceAndInserts(
    const ModelStatement &s, ModelSelect &m, const std::unordered_map<ExprId, ExprId> &ids,
    const Ctes &ctes, const Frames &outer, bool commandBody, PendingExpressions &pendingQueries) {
    if (s.source) {
      const bool createAs = dialectSemanticTraits(c.dialect).isPostgres && s.kind == StatementKind::Create &&
          s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::MaterializedView) &&
          (loweringDepth == 1 || commandBody);
      const bool prepared = dialectSemanticTraits(c.dialect).isPostgres && m.prepared &&
                            m.prepared->action == PreparedAction::Prepare;
      const auto outerParameters = names.postgresPreparedParameters;
      if (prepared && !m.prepared->parameterTypes.empty()) {
        auto declared = std::make_shared<std::vector<SqlType>>();
        for (const auto &syntax : m.prepared->parameterTypes) {
          const auto resolved = resolveDeclaredType(syntax, c.dialect, TypeUse::Signature);
          if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, resolved.error);
          auto base = resolved.type;
          base.precision.reset();
          base.scale.reset();
          base.length.reset();
          base.nullability = Nullability::Unknown;
          if (base.arrayDimensions) base.arrayDimensions = 1;
          declared->push_back(std::move(base));
        }
        names.postgresPreparedParameters = std::move(declared);
      }
      const bool oracleSequenceSource = detail::oracleSequenceProfile(activeProfile()) &&
                                        detail::oracleSequenceSource(s);
      if (m.ext().mysqlExplain && m.ext().mysqlExplain->schema)
        names.database = names.schema = *m.ext().mysqlExplain->schema;
      const bool oracleViewSource = dialectSemanticTraits(activeProfile()).isNativeOracle &&
          m.ddl && (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView);
      const auto originalSchema = names.schema;
      if (oracleViewSource && m.ddl->name.size() == 2) names.schema = m.ddl->name.front();
      const auto sourceDiagnostics = c.diagnostics.size();
      if (m.ddl && m.ddl->duckDbMacro) {
        m.source = lowerDuckDbMacroBody(*m.ddl->duckDbMacro, parsed.query(s.source), ctes, outer);
      } else if (m.ddl && m.ddl->postgresRecursiveView) {
        m.source = lowerPostgresRecursiveView(s, ctes, outer);
      } else {
        struct RestoreCatalog {
          const CatalogSnapshot *&active;
          const CatalogSnapshot *previous;
          ~RestoreCatalog() { active = previous; }
        } restore{catalog, catalog};
        // A fingerprint describes the statement text. The server does not
        // resolve its references against the deployed catalog.
        if (s.ext().cockroachExplain && s.ext().cockroachExplain->mode == CockroachExplainMode::Fingerprint)
          catalog = nullptr;
        m.source = run(parsed.query(s.source), ctes, outer, nullptr,
                       s.ext().h2Explain || s.ext().db2Explain || s.ext().postgresExplain || s.ext().mysqlExplain || s.ext().tiDbExplain ||
                           s.ext().cockroachExplain || s.ext().oceanBaseExplain || s.ext().damengExplain || s.ext().trinoExplain ||
                           s.ext().vitessExplain || createAs || prepared || (dialectSemanticTraits(c.dialect).isTrino && m.prepared), oracleSequenceSource);
      }
      if (m.ddl && m.ddl->hasExt<SpannerViewSecurity>()) validateSpannerViewQuery(c, m);
      if (dialectSemanticTraits(c.dialect).isDerby && m.ddl && m.ddl->object == ObjectKind::View)
        validateDerbyPersistentTables(c, m.source - 1);
      if (m.ext().vitessExplain && m.ext().vitessExplain->executes()) {
        const auto &source = c.model.queries.at(m.source - 1);
        const bool writes = source.kind != StatementKind::Select;
        if (writes) {
          m.transactionEffect = TransactionEffect::Dynamic;
          if (m.ext().vitessExplain->mode != VitessExplainMode::Trace && !m.ext().vitessExplain->allowDml)
            c.report(DiagnosticCode::InvalidQueryShape, m.ext().vitessExplain->origin,
                     "VEXPLAIN QUERIES and ALL require the EXECUTE_DML_QUERIES directive for writes");
        } else if (source.ext().vitessSequence) {
          m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
        }
      }
      if (dialectSemanticTraits(c.dialect).isGoogleSql && m.kind == StatementKind::Create && m.ddl &&
          m.ddl->object == ObjectKind::Table && c.model.queries.at(m.source - 1).ext().googleSqlValueTable)
        c.report(DiagnosticCode::InvalidQueryShape, c.model.queries.at(m.source - 1).origin,
                 "GoogleSQL CREATE TABLE AS requires a named-column query result");
      if (dialectSemanticTraits(c.dialect).isTrino && m.ddl && m.ddl->object == ObjectKind::Table && !m.ddl->columns.empty()) {
        const auto result = output(c.model.queries.at(m.source - 1));
        if (result.arityKnown && result.columns.size() != m.ddl->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, s.origin, "Trino CREATE TABLE AS output alias count does not match the query");
      }
      if (oracleViewSource) {
        retainOracleViewBindingDiagnostics(c, *m.ddl, sourceDiagnostics);
        validateOracleViewKeys(c, *m.ddl, names, catalog);
        names.schema = originalSchema;
        if (m.ddl->columns.empty()) {
          const auto result = output(c.model.queries.at(m.source - 1));
          if (result.complete) {
            std::set<std::string_view> namesSeen;
            for (const auto &column : result.columns)
              if (!column.name.empty() && !namesSeen.insert(column.name).second)
                c.report(DiagnosticCode::InvalidQueryShape, s.origin,
                         "duplicate Oracle view output name: " + column.name);
          }
        }
        validateOracleViewSource(c, *m.ddl, c.model.queries.at(m.source - 1));
      }
      if (m.ext().mysqlExplain && m.ext().mysqlExplain->schema) {
        names.database = m.context.database;
        names.schema = m.context.schema;
      }
      names.postgresPreparedParameters = outerParameters;
    }
    if (s.ext().druidIngestion && m.source) {
      m.mutExt().druidIngestion = *s.ext().druidIngestion;
      auto &ingestion = *m.mutExt().druidIngestion;
      ingestion.overwriteWhere = ids.at(ingestion.overwriteWhere);
      for (auto &key : ingestion.clusteredBy) key.expression = ids.at(key.expression);
      const auto &input = c.model.queries.at(m.source - 1);
      validateDruidIngestion(c, m, input, output(input));
    }
    if (s.ext().oracleMultiInsert) {
      auto insert = std::make_shared<ModelOracleMultiInsert>(*s.ext().oracleMultiInsert);
      auto sourceShape = output(c.model.queries.at(m.source - 1));
      const auto width = sourceShape.columns.size();
      const auto knownWidth = sourceShape.arityKnown;
      ModelTable input;
      input.pseudo = true;
      input.query = m.source;
      input.definition = std::make_shared<const TableDefinition>(std::move(sourceShape));
      const auto inputIndex = m.tables.size();
      m.tables.push_back(std::move(input)); m.scope.tables.push_back({{}, inputIndex});
      const Visible row{inputIndex};
      const auto scope = shapeForTables(m, row);
      for (auto &branch : insert->branches) {
        checkStop(c);
        branch.condition = ids.at(branch.condition);
        bind(m, branch.condition, row, false, ctes, outer, pendingQueries, scope);
        for (auto &target : branch.targets) {
          checkStop(c);
          const auto found = catalog ? catalog->findTable(names, target.table) : std::nullopt;
          if (found && found->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, target.tableOrigin,
                     "Oracle multi-table INSERT destinations must be base tables");
          if (!found && catalog && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, target.tableOrigin,
                     "multi-table INSERT destination is not in the supplied catalog");
          validateTargetColumns(target.columns,
                                makeWrittenParts(target.columns, target.columnOrigins, target.tableOrigin),
                                found ? &*found : nullptr, "INSERT");
          if (target.values.empty() && !target.columns.empty() && knownWidth && target.columns.size() != width)
            c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                     "multi-table INSERT destination columns do not match the source SELECT width");
          for (auto &value : target.values) {
            value = ids.at(value);
            bind(m, value, row, false, ctes, outer, pendingQueries, scope);
          }
        }
      }
      m.mutExt().oracleMultiInsert = std::move(insert);
    }
    if (m.source && m.ddl && (!m.ddl->tableIndexes.empty() || m.ddl->lakehouseLayout || m.ddl->mppLayout ||
                             m.ddl->questDbTable || m.ddl->monetDbTable || m.ddl->teradataCtas ||
                             ((usesPartialCtasNames(c.options.extension) || m.ddl->hasExt<NetezzaTableOptions>() || m.ddl->timesTenTable) &&
                              m.ddl->object == ObjectKind::Table))) {
      auto &table=m.tables.front();
      auto combined=*table.definition;
      const auto &sourceQuery = c.model.queries[m.source - 1];
      auto source = output(sourceQuery);
      if (m.ddl->teradataCtas) {
        const auto &ctas = *m.ddl->teradataCtas;
        if (m.ddl->globalTemporary && !m.ddl->withNoData)
          c.report(DiagnosticCode::InvalidQueryShape, ctas.dataOrigin,
                   "Teradata global temporary CTAS requires WITH NO DATA");
        if (ctas.tableSource && m.ddl->withNoData && !sourceQuery.tables.empty()) {
          const auto &definition = sourceQuery.tables.front().definition;
          if (definition && definition->sessionTemporary)
            c.report(DiagnosticCode::InvalidQueryShape, ctas.sourceOrigin,
                     "Teradata cannot copy a volatile source table with WITH NO DATA");
        }
      }
      if (usesPartialCtasNames(c.options.extension) || m.ddl->hasExt<NetezzaTableOptions>() || m.ddl->timesTenTable ||
          m.ddl->teradataCtas) {
        const auto &declared = m.ddl->columns;
        if (source.arityKnown && declared.size() > source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "too many CTAS column names for the query width");
        if ((m.ddl->timesTenTable || m.ddl->teradataCtas) && source.arityKnown && !declared.empty() &&
            declared.size() < source.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CTAS column names must match the source width");
        if (!source.arityKnown && declared.size() > source.columns.size())
          source.columns.resize(declared.size());
        for (std::size_t i = 0; i < std::min(declared.size(), source.columns.size()); ++i)
          source.columns[i].name = declared[i];
        if (m.ddl->teradataCtas && source.arityKnown && declared.size() == source.columns.size())
          source.complete = true;
        std::unordered_set<std::string_view> seen;
        for (std::size_t i = 0; i < source.columns.size(); ++i) {
          const auto &column = source.columns[i].name;
          if (column.empty() && m.ddl->teradataCtas && source.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, m.ddl->teradataCtas->sourceOrigin,
                     "Teradata CTAS expressions need an output alias or a target column name");
          if (!column.empty() && !seen.insert(column).second) {
            const auto range = (m.ddl->parseOrigins && i < m.ddl->parseOrigins->columns.size()) ? m.ddl->parseOrigins->columns[i] : m.origin;
            c.report(DiagnosticCode::DuplicateAlias, range, "duplicate CTAS output column: " + column);
          }
        }
      }
      chargeColumns(source.columns.size());
      std::set<std::string> known;
      const auto shapeKey = [&](const auto &column) {
        return dialectSemanticTraits(activeProfile()).usesCaseSensitiveCtasKeys
            ? column.name : asciiUpper(column.name);
      };
      for (const auto &column:combined.columns) known.insert(shapeKey(column));
      for (auto &column:source.columns)
        if (known.insert(shapeKey(column)).second) combined.columns.push_back(std::move(column));
      combined.complete=source.complete;
      combined.arityKnown=source.arityKnown;
      table.definition=std::make_shared<const TableDefinition>(std::move(combined));
    }
    if (m.source && m.ddl && m.ddl->snowflakeDynamicTable) {
      const auto &dynamic = *m.ddl->snowflakeDynamicTable;
      const auto &source = c.model.queries.at(m.source - 1);
      const auto shape = output(source);
      const auto &declared = m.ddl->columns;
      std::unordered_set<std::string_view> seen;
      if (declared.empty()) {
        for (const auto &column : shape.columns) {
          checkStop(c);
          if (column.name.empty()) {
            if (shape.arityKnown)
              c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                       "Snowflake dynamic table expressions need output names or an explicit column list");
          } else if (!seen.insert(column.name).second) {
            c.report(DiagnosticCode::DuplicateAlias, source.origin,
                     "duplicate Snowflake dynamic table output column: " + column.name);
          }
        }
      } else {
        if (shape.arityKnown && declared.size() != shape.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, dynamic.origin,
                   "Snowflake dynamic table column list must match the query width");
        for (std::size_t i = 0; i < declared.size(); ++i) {
          checkStop(c);
          if (!seen.insert(declared[i]).second)
            c.report(DiagnosticCode::DuplicateAlias, (m.ddl->parseOrigins && i < m.ddl->parseOrigins->columns.size()) ? m.ddl->parseOrigins->columns[i] : dynamic.origin,
                     "duplicate Snowflake dynamic table output column: " + declared[i]);
        }
      }
      if (dynamic.lag && dynamic.lag->seconds) {
        for (const auto &relation : source.tables) {
          checkStop(c);
          if (!relation.definition || !relation.definition->snowflakeDynamicTable) continue;
          const auto &upstream = *relation.definition->snowflakeDynamicTable;
          if (upstream.lag && upstream.lag->seconds && *dynamic.lag->seconds < *upstream.lag->seconds)
            c.report(DiagnosticCode::InvalidQueryShape, dynamic.lag->origin,
                     "Snowflake dynamic table target lag cannot be shorter than its upstream dynamic table target lag");
        }
      }
    }
    if (m.kind == StatementKind::Truncate && dialectSemanticTraits(c.dialect).isSnowflake && m.ddl && catalog) {
      for (std::size_t i = 0; i < m.ddl->names.size(); ++i) {
        checkStop(c);
        const auto relation = catalog->findTable(names, m.ddl->names[i]);
        if (relation && relation->snowflakeDynamicTable)
          c.report(DiagnosticCode::InvalidQueryShape, m.ddl->names.size() == 1 ? m.ddl->nameOrigin : m.origin,
                   "Snowflake dynamic tables cannot be truncated");
      }
    }
    if (m.source && m.ddl && m.ddl->drillTable) {
      const auto shape = output(c.model.queries[m.source - 1]);
      validateDrillCtas(c, m, shape);
    }
    if (c.options.extension == SqlExtension::Athena && m.source && m.kind == StatementKind::Create &&
        m.ddl && m.ddl->object == ObjectKind::Table && m.ddl->trino)
      validateAthenaCtas(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.source && m.hasExt<BasicAthenaUnload<std::string>>())
      validateAthenaUnload(c, m, output(c.model.queries.at(m.source - 1)));
    if (m.ddl && m.ddl->yellowbrickLayout) {
      TableDefinition shape;
      if (m.source) {
        shape = output(c.model.queries.at(m.source - 1));
      } else {
        for (const auto &column : m.ddl->definitions) {
          checkStop(c);
          shape.columns.push_back(declaredColumn(column, activeProfile()));
        }
      }
      validateYellowbrickLayout(c, m, std::move(shape));
    }
    if (m.kind == StatementKind::Create && m.source && m.ddl &&
        (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView) &&
        dialectSemanticTraits(activeProfile()).isNativePostgres) {
      const auto &source = c.model.queries.at(m.source - 1);
      // The recursive UNION must preserve its seed's descriptor. Its
      // synthetic projection only records names and would lose cast widths
      // and collations needed by a later CREATE OR REPLACE VIEW.
      const auto &descriptor = source.setOperation && source.setOperation->recursive
          ? c.model.queries.at(source.setOperation->left - 1) : source;
      auto fields = output(descriptor, OutputUse::PostgresView);
      if (source.setOperation && !source.tables.empty() && source.tables.front().definition &&
          !source.tables.front().definition->arityKnown)
        fields.complete = fields.arityKnown = false;
      if (m.ddl->postgresRecursiveView) {
        chargeColumns(m.ddl->columns.size());
        if (const auto error = projectPostgresRecursiveView(*m.ddl, fields))
          c.report(error->code, error->range, error->message);
      }
      m.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(fields));
    }
    if (m.source && m.kind == StatementKind::Create && m.ddl && isDorisGrammar(c.options.extension) &&
        (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView ||
         (m.ddl->object == ObjectKind::Table && m.ddl->definitions.empty()))) {
      const auto &source = c.model.at(m.source - 1);
      if (source.kind == StatementKind::Select && !source.setOperation)
        m.derivedTableDefinition = std::make_shared<const TableDefinition>(output(source, OutputUse::Relation));
    }
    // Materialized-view layout keys address the outputs of the AS query.
    // Reuse the compiler's wildcard expansion, including EXCLUDE and USING.
    if (m.source && m.kind == StatementKind::Create && m.ddl && m.ddl->columns.empty() &&
        m.ddl->object == ObjectKind::MaterializedView && c.options.extension == SqlExtension::StarRocks) {
      const auto &source = c.model.queries.at(m.source - 1);
      if (!source.setOperation && std::any_of(source.projections.begin(), source.projections.end(),
          [&](const auto &field) { return source.expressions.at(field.expression).kind == ExprKind::Star; }))
        m.derivedTableDefinition = std::make_shared<const TableDefinition>(output(source, OutputUse::Relation));
    }
    if (m.source && m.ddl && m.ddl->verticaProjection)
      validateVerticaProjection(m, c.model.queries.at(m.source - 1));
    if (m.source && m.ddl && (m.ddl->sapAseSelectInto || m.ddl->sqlServerSelectInto)) {
      const auto origin = m.ddl->sqlServerSelectInto ? *m.ddl->sqlServerSelectInto : m.ddl->sapAseSelectInto->origin;
      const std::string operation = m.ddl->sqlServerSelectInto ? "SQL Server SELECT INTO" : "SAP ASE SELECT INTO";
      auto definition = output(c.model.queries.at(m.source - 1));
      if (catalog && catalog->findTable(names, m.ddl->name))
        c.report(DiagnosticCode::DuplicateAlias, origin, operation + " destination already exists");
      std::unordered_set<std::string> columns;
      for (const auto &column : definition.columns) {
        checkStop(c);
        if (column.name.empty()) {
          if (definition.arityKnown)
            c.report(DiagnosticCode::InvalidQueryShape, origin, operation + " requires named output columns");
        } else if (!columns.insert(c.options.sqlServerCaseSensitiveIdentifiers.value_or(false)
                       ? column.name : asciiUpper(column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, origin,
                   "duplicate " + operation + " output column: " + column.name);
      }
      m.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(definition));
    }
    if (m.source && m.ddl && isEmbeddedJavaSql(c.dialect) &&
        m.kind == StatementKind::Create && m.ddl->object == ObjectKind::Table &&
        !m.ddl->columns.empty()) {
      const auto shape = output(c.model.queries[m.source - 1]);
      if (shape.arityKnown && shape.columns.size() != m.ddl->columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "CREATE TABLE AS column list does not match the query width");
      std::set<std::string_view> seen;
      for (const auto &column : m.ddl->columns)
        if (!seen.insert(column).second)
          c.report(DiagnosticCode::DuplicateAlias, m.origin, "duplicate CREATE TABLE AS output column: " + column);
    }
    if (m.source && m.ddl && m.ddl->materializeView) {
      const auto &view = *m.ddl->materializeView;
      const auto shape = output(c.model.queries[m.source - 1]);
      const auto &declared = m.ddl->columns;
      const auto checkColumns = [&](const auto &columns) {
        std::set<std::string_view> seen;
        for (const auto &column : columns) {
          checkStop(c);
          if (!seen.insert(column.name).second)
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "duplicate Materialize view option column: " + column.name);
          const bool listed = declared.empty()
              ? std::any_of(shape.columns.begin(), shape.columns.end(), [&](const auto &c) { return c.name == column.name; })
              : std::find(declared.begin(), declared.end(), column.name) != declared.end();
          if (!listed && (!declared.empty() || shape.complete))
            c.report(DiagnosticCode::UnknownColumn, column.origin, "unknown Materialize view output column: " + column.name);
        }
      };
      if (!declared.empty() && shape.arityKnown && declared.size() != shape.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Materialize view column list does not match the query width");
      checkColumns(view.assertNotNull);
      checkColumns(view.partitionBy);
    }
    std::optional<std::size_t> insertSourceWidth;
    if (m.ext().mysqlLoadData && m.target && m.target->definition && m.target->definition->complete) {
      const auto colOrigin = [&](std::size_t i) { return s.parseOrigins && i < s.parseOrigins->columns.size() ? s.parseOrigins->columns[i] : s.origin; };
      // MySQL permits repeated input columns. Each occurrence consumes a
      // field, and the later value wins.
      for (std::size_t i = 0; i < m.columns.size(); ++i) {
        checkStop(c);
        if (std::none_of(m.target->definition->columns.begin(), m.target->definition->columns.end(),
                        [&](const auto &column) { return columnEquals(column.name, m.columns[i]); }))
          c.report(DiagnosticCode::UnknownColumn, colOrigin(i),
                   "unknown LOAD DATA target column: " + m.columns[i]);
      }
    }
    if ((m.kind == StatementKind::Insert && !m.ext().druidIngestion && !m.ext().couchbaseInsert) || m.ext().h2MergeKeys) {
      const auto colOrigin = [&](std::size_t i) { return s.parseOrigins && i < s.parseOrigins->columns.size() ? s.parseOrigins->columns[i] : s.origin; };
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto label = m.ext().h2MergeKeys ? "MERGE" : m.ext().firebirdUpsert ? "UPDATE OR INSERT" : "INSERT";
      validateTargetColumns(m.columns, makeWrittenParts(s.columns, s.parseOrigins ? s.parseOrigins->columns : std::vector<SourceRange>{}, s.origin), definition, label);
      if (c.options.extension == SqlExtension::Babelfish && definition) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const auto rowversion = std::any_of(definition->columns.begin(), definition->columns.end(),
              [&](const auto &column) {
                return columnEquals(column.name, name) && column.sqlType && column.sqlType->flavor == "rowversion";
              });
          if (rowversion)
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "Babelfish INSERT cannot explicitly write a ROWVERSION column: " + name);
        }
      }
      if (dialectSemanticTraits(c.dialect).isFlink && definition)
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          if (std::any_of(definition->columns.begin(), definition->columns.end(),
                          [&](const auto &column) { return column.name == name && !column.writable; }))
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "Flink INSERT cannot write computed or virtual metadata column: " + name);
        }
      if (dialectSemanticTraits(c.dialect).isKsqlDb && m.insertSource == InsertSource::Values) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const bool readOnly = name == "ROWPARTITION" || name == "ROWOFFSET" ||
              (definition && std::any_of(definition->columns.begin(), definition->columns.end(),
                  [&](const auto &column) { return column.name == name && !column.hidden && !column.writable; }));
          if (readOnly)
            c.report(DiagnosticCode::InvalidQueryShape, colOrigin(i),
                     "ksqlDB INSERT VALUES cannot write metadata column: " + name);
        }
      }
      if (dialectSemanticTraits(c.dialect).isH2 && definition && !m.rows.empty())
        validateH2GeneratedValueRows(m, *definition);
      if (dialectSemanticTraits(c.dialect).isHsqlDb && definition && !m.rows.empty())
        validateHsqlDbInsertPeriodValues(m, *definition);
      if (m.ext().firebirdUpsert)
        validateFirebirdUpsert(m, s, definition);
      if (m.nativeUpsert && definition && definition->primaryKeyKnown) {
        if (m.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey && definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                   "SAP HANA WITH PRIMARY KEY needs a primary key on the target");
        if (!m.columns.empty() && m.nativeUpsert->mode != NativeUpsertMode::Phoenix)
          for (const auto &key : definition->primaryKey) {
            checkStop(c);
            if (std::none_of(m.columns.begin(), m.columns.end(),
                            [&](const auto &column) { return columnEquals(column, key); }))
              c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                       "UPSERT must supply the target primary key column: " + key);
          }
      }
      if (m.ext().h2MergeKeys) {
        validateTargetColumns(*m.ext().h2MergeKeys, makeWrittenParts(*s.ext().h2MergeKeys, {}, s.target ? s.target->sourceRange : s.origin), definition, "MERGE KEY");
        if (m.ext().h2MergeKeys->empty() && definition && definition->primaryKeyKnown &&
            definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                   m.ext().h2Replace ? "H2 REPLACE requires a primary key on the target"
                               : "H2 MERGE without KEY requires a primary key on the target");
        if (!m.columns.empty() && !m.rows.empty()) {
          const auto *keys = m.ext().h2MergeKeys->empty()
              ? definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr
              : &*m.ext().h2MergeKeys;
          if (keys)
            for (const auto &key : *keys)
              if (std::none_of(m.columns.begin(), m.columns.end(),
                              [&](const auto &column) { return columnEquals(column, key); }))
                c.report(DiagnosticCode::InvalidQueryShape, s.target->sourceRange,
                         "H2 MERGE key must be included in the value columns: " + key);
        }
      }
      const auto validateWidth = [&](std::size_t supplied, SourceRange origin) {
        if (m.ext().h2MergeKeys && definition && definition->complete && definition->arityKnown) {
          if (supplied != definition->columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "H2 MERGE row width must match the target column count");
        } else {
          validateImplicitInsertWidth(m, supplied, origin);
        }
      };
      for (const auto &row : m.rows) {
        const auto location=row.empty()?m.origin:SourceRange{
            m.expressions.at(row.front()).origin.begin,m.expressions.at(row.back()).origin.end};
        if (!m.rows.empty() && row.size()!=m.rows.front().size())
          c.report(DiagnosticCode::InvalidQueryShape,location,"VALUES row widths differ");
        if (!m.columns.empty() && row.size()!=m.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, location, std::string(label) + " column/value counts differ");
      }
      if (m.source) {
        const auto &source = c.model.queries[m.source - 1];
        const auto sourceOutput = output(source);
        if (sourceOutput.arityKnown) {
          insertSourceWidth = sourceOutput.columns.size();
          if (!m.columns.empty() && m.columns.size() != sourceOutput.columns.size())
            c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                     std::string(label) + " column/source query counts differ");
          else if (m.columns.empty())
            validateWidth(sourceOutput.columns.size(), source.origin);
        }
      } else if (m.columns.empty() && !m.rows.empty()) {
        const auto &row = m.rows.front();
        if (!row.empty())
          validateWidth(row.size(),
              {m.expressions[row.front()].origin.begin, m.expressions[row.back()].origin.end});
      }
    }
    return insertSourceWidth;
}

} // namespace quesail::sql::compiler::model_detail
