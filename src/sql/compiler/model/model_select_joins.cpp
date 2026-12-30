// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>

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

void Lowering::lowerRelationsBlock(const ModelStatement &s, ModelSelect &m, std::size_t tableOffset,
                                   std::unordered_map<ExprId, ExprId> &ids) {
    for (const auto &r : s.relations) {
      ModelRelation out;
      out.left = r.left;
      out.right = r.right;
      out.table = r.table + tableOffset;
      const bool explicitLateral = lowerLateralAsApply(s, r);
      out.join = explicitLateral && r.join == JoinKind::Inner ? JoinKind::Cross : r.join;
      if (dialectSemanticTraits(c.dialect).isTrino && r.right) {
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left && s.tables.at(right.table).trinoUnnest) {
          if (r.condition) {
            SourceRange onRange{};
            if (!trinoUnnestConditionIsTrue(c, parsed, r.condition, &onRange, findCstJoinByRange(c, r.range)))
              c.report(DiagnosticCode::InvalidQueryShape, onRange, "Trino JOIN involving UNNEST requires ON TRUE");
          } else if (!r.usingColumns.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, r.usingOrigins.empty() ? r.range : r.usingOrigins.front(),
                     "Trino JOIN involving UNNEST requires ON TRUE");
          }
        }
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && r.join == JoinKind::Cross && (r.condition || !r.usingColumns.empty())) {
        out.join = JoinKind::Inner;
        out.sourceJoinKind = JoinKind::Cross;
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left) m.tables.at(right.table + tableOffset).join = JoinKind::Inner;
      }
      out.ksqlJoinWindow = r.ksqlJoinWindow;
      out.clickHouseJoin = r.clickHouseJoin;
      if (r.questDbTimeJoin) {
        auto timeJoin = std::make_shared<ModelQuestDbTimeJoin>();
        timeJoin->kind = r.questDbTimeJoin->kind;
        timeJoin->origin = r.questDbTimeJoin->origin;
        timeJoin->tolerance = r.questDbTimeJoin->tolerance;
        for (const auto &key : r.questDbTimeJoin->sameNameKeys)
          timeJoin->sameNameKeys.push_back({key.name, key.origin});
        out.questDbTimeJoin = std::move(timeJoin);
      }
      out.condition = explicitLateral ? 0 : ids[r.condition];
      out.natural = r.natural;
      out.lateral = r.lateral;
      out.implicitLateral = r.implicitLateral;
      out.fixedOrder = r.fixedOrder;
      out.comma = r.comma;
      if (dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isSparkSql || dialectSemanticTraits(c.dialect).isSnowflake)
        out.sourceLateralKeyword = r.explicitLateral;
      if(dialectSemanticTraits(c.dialect).isPostgres) out.sourceJoinKind=r.join;
      out.usingColumns = r.usingColumns; out.usingOrigins = r.usingOrigins; out.range = r.range;
      m.relations.push_back(std::move(out));
    }
    m.from = s.from;
    m.sourceFrom = s.from;
}

void Lowering::lowerDmlClausesBlock(const ModelStatement &s, ModelSelect &m,
                                    std::unordered_map<ExprId, ExprId> &ids) {
    auto lowerAssignments = [&](const std::vector<Assignment> &in,
                                std::vector<Assignment> &out) {
      for (const auto &a : in) {
        Assignment b;
        for (auto e : a.targets)
          b.targets.push_back(ids[e]);
        b.value = ids[a.value];
        b.sqlServerVariable = ids[a.sqlServerVariable];
        b.sqlServerOperation = a.sqlServerOperation;
        out.push_back(std::move(b));
      }
    };
    lowerAssignments(s.assignments, m.assignments);
    const auto lowerPortion = [&](auto portion) -> std::optional<Db2BusinessPortion> {
      if (!portion) return std::nullopt;
      Db2BusinessPortion out = *portion;
      out.from = ids.at(out.from);
      out.to = ids.at(out.to);
      return out;
    };
    m.mutExt().db2BusinessPortion = lowerPortion(s.ext().db2BusinessPortion);
    m.mergeOn = ids.at(s.mergeOn);
    if (const auto &written = s.ext().oracleErrorLogging) {
      auto &log = m.mutExt().oracleErrorLogging.emplace();
      log.table = written->table;
      log.tableOrigin = written->tableOrigin;
      log.tag = ids.at(written->tag);
      log.rejectLimit = written->rejectLimit;
      log.unlimited = written->unlimited;
      log.origin = written->origin;
      // The error table is a second write destination, never a row source.
      // Its implicit name depends on the actual target resolved by Oracle.
      if (log.table.empty() || !catalog) {
        m.catalogChecked = false;
      } else if (!catalog->findTable(names, log.table)) {
        m.catalogChecked = false;
        if (catalog->tableLookupComplete(names, log.table))
          c.report(DiagnosticCode::UnknownTable, log.tableOrigin, "Oracle error logging table not found");
      }
    }
    for (const auto &in : s.mergeClauses) {
      ModelMergeClause out;
      out.match = in.match;
      out.action = in.action;
      out.condition = ids.at(in.condition);
      out.deleteWhere = ids.at(in.deleteWhere);
      out.defaultValues = in.defaultValues;
      out.identityOverride = in.identityOverride;
      out.db2Signal = in.db2Signal;
      out.db2BusinessPortion = lowerPortion(in.db2BusinessPortion);
      if (out.db2Signal) out.db2Signal->message = ids.at(out.db2Signal->message);
      out.origin = in.origin;
      out.columns = in.columns; out.columnOrigins = in.columnOrigins;
      for (auto id : in.values)
        out.values.push_back(ids.at(id));
      lowerAssignments(in.assignments, out.assignments);
      m.mergeClauses.push_back(std::move(out));
    }
    for (auto &term : m.mutExt().couchbaseUpdates) {
      term.target = ids.at(term.target);
      term.value = ids.at(term.value);
      term.when = ids.at(term.when);
      for (auto &iterator : term.iterators) iterator.input = ids.at(iterator.input);
    }
    if (s.ext().couchbaseInsert) {
      m.mutExt().couchbaseInsert = *s.ext().couchbaseInsert;
      auto &insert = *m.mutExt().couchbaseInsert;
      insert.key = ids.at(insert.key);
      insert.value = ids.at(insert.value);
      insert.options = ids.at(insert.options);
    }
    m.mutExt().vitessRows = ids.at(s.ext().vitessRows);
    for (const auto &row : s.rows) {
      std::vector<ExprId> values;
      for (auto e : row)
        values.push_back(ids[e]);
      m.rows.push_back(std::move(values));
    }
    for (const auto &p : s.returning) {
      const auto expression = ids.at(p.expression);
      const bool hasAlias = p.aliasOrigin.end > p.aliasOrigin.begin || !p.alias.empty();
      const bool implicitZone = !hasAlias && dialectSemanticTraits(c.dialect).isPostgres && c.options.extension != SqlExtension::DuckDb &&
                                m.expressions.at(expression).kind == ExprKind::AtTimeZone;
      ModelProjection projection{expression, hasAlias ? p.alias : implicitZone ? "timezone" : ""};
      projection.implicitAlias = implicitZone;
      projection.aliasOrigin = p.aliasOrigin;
      m.returning.push_back(std::move(projection));
    }
    for (auto e : s.returningInto)
      m.returningInto.push_back(ids[e]);
    for (auto e : s.ext().oracleBulkSelectInto)
      m.mutExt().oracleBulkSelectInto.push_back(ids[e]);
    if (s.ext().outputInto) {
      const auto &syntax=*s.ext().outputInto;
      auto &sink=m.mutExt().outputInto.emplace();
      sink.table=syntax.table;
      sink.tableVariable=syntax.tableVariable;
      sink.origin=syntax.origin;
      sink.tableOrigin=syntax.tableOrigin;
      sink.columns=syntax.columns; sink.columnOrigins=syntax.columnOrigins;
      for (const auto &p:syntax.projections)
        sink.projections.push_back({ids.at(p.expression),p.alias});
      const bool transition = names.sqlServerTriggerTable && sqlServerTriggerRowsetName(sink.table);
      const auto table = catalog && !transition && !sink.table.empty() ?
          catalog->findTable(names, sink.table) : std::nullopt;
      const auto *binding = sink.tableVariable.empty() ? nullptr :
          sqlServerLocalTableBinding(names, sink.tableVariable);
      const auto local = binding ? binding->definition : nullptr;
      if (binding && binding->readOnly)
        c.report(DiagnosticCode::InvalidQueryShape, sink.tableOrigin,
                 "table-valued parameter " + binding->name() + " is READONLY");
      const auto *tableDefinition = local ? local.get() : table ? &*table : nullptr;
      if (!sink.tableVariable.empty() && !local && names.sqlServerTablesComplete)
        c.report(DiagnosticCode::UnknownTable, sink.tableOrigin,
                 "OUTPUT INTO table variable is not declared in this batch: " + sink.tableVariable);
      if (transition) {
        c.report(DiagnosticCode::InvalidQueryShape, sink.tableOrigin,
                 "SQL Server inserted and deleted trigger rowsets are read-only");
      } else if (!sink.table.empty()) {
        if (table && table->kind!=ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape,sink.tableOrigin,"OUTPUT INTO requires a table");
        else if (!table && catalog && catalog->tableLookupComplete(names,sink.table))
          c.report(DiagnosticCode::UnknownTable,sink.tableOrigin,"OUTPUT INTO table not found");
      }
      validateTargetColumns(sink.columns,makeWrittenParts(syntax.columns,syntax.columnOrigins,syntax.tableOrigin),tableDefinition,"OUTPUT INTO");
      if (!sink.columns.empty() && sink.columns.size()!=sink.projections.size() &&
          std::none_of(sink.projections.begin(),sink.projections.end(),[&](const auto &p) {
            return m.expressions.at(p.expression).kind==ExprKind::Star;
          }))
        c.report(DiagnosticCode::InvalidQueryShape,sink.origin,"OUTPUT projection count differs from the INTO columns");
    }
    m.replaceExisting = s.replaceExisting;
    m.nativeUpsert = s.nativeUpsert;
    for (const auto &arm : s.conflicts) {
      checkStop(c);
      auto &out = m.conflicts.emplace_back();
      out.action = arm.action;
      out.origin = arm.origin;
      out.actionRange = arm.actionRange;
      out.selectLock = arm.selectLock;
      out.targetWhere = ids.at(arm.targetWhere);
      out.where = ids.at(arm.where);
      lowerAssignments(arm.assignments, out.assignments);
      if (!arm.constraint.empty()) out.constraint = arm.constraint;
      if (!arm.rowAlias.empty()) {
        out.rowAlias = arm.rowAlias;
        std::set<std::string> aliases;
        for (const auto &name : arm.columnAliases) {
          if (!aliases.insert(asciiUpper(name)).second)
            c.report(DiagnosticCode::DuplicateAlias, arm.origin,
                     "duplicate inserted column alias: " + name);
          out.columnAliases.push_back(name);
        }
      }
      for (const auto &target : arm.targets) {
        auto &mapped = out.targets.emplace_back();
        mapped.expression = ids.at(target.expression);
        mapped.collation = target.collation;
        mapped.sort = target.sort;
        mapped.parenthesized = target.parenthesized;
        mapped.operatorClass = target.operatorClass;
        for (const auto &option : target.operatorClassOptions)
          mapped.operatorClassOptions.push_back({option.name, option.argument});
      }
    }
}

void Lowering::bindSelectAndDmlBlock(const ModelStatement &s, ModelSelect &m, const Visible &visible,
                                     const std::shared_ptr<const Shape> &visibleShape,
                                     const std::vector<std::shared_ptr<const Shape>> &shapes,
                                     const std::optional<std::size_t> &insertSourceWidth,
                                     const std::unordered_map<ExprId, ExprId> &ids, const Ctes &ctes,
                                     const Frames &outer, bool commandBody, bool oracleSequenceProjection,
                                     PendingExpressions &pendingQueries) {
    const bool couchbaseQuery = dialectSemanticTraits(c.dialect).isCouchbaseSql && m.kind == StatementKind::Select;
    for (const auto &item : m.ext().clickHouseScalars)
      bind(m, item.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (couchbaseQuery)
      bindCouchbaseDeclarations(m, visible, ctes, outer, pendingQueries, visibleShape);
    for (auto &p : m.projections) {
      resolveTrinoProjection(m, p, visible);
      bind(m, p.expression, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      if (dialectSemanticTraits(c.dialect).isMariaDb && m.context.environment == SemanticEnvironment::Sql &&
          m.expressions.at(p.expression).kind == ExprKind::Row)
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(p.expression).origin,
                 "a MariaDB SELECT output requires a scalar value at each position");
      if (isDorisGrammar(c.options.extension) && p.alias.empty()) {
        const auto &access = m.expressions.at(p.expression);
        if (access.kind == ExprKind::Subscript && access.value == "." && access.operands.size() == 2) {
          p.alias = m.expressions.at(access.operands.back()).value;
          p.implicitAlias = true;
        }
      }
      if (m.context.redshiftSuperSettings && (p.alias.empty() || p.implicitAlias)) {
        const auto *path = &m.expressions.at(p.expression);
        while (path->kind == ExprKind::Subscript && path->value != ".")
          path = &m.expressions.at(path->operands.front());
        if (path->dialectOrEmpty().redshiftSuperColumnParts || (path->kind == ExprKind::Subscript && path->value == ".")) {
          const auto name = path->dialectOrEmpty().redshiftSuperColumnParts ? path->name.back() :
              m.expressions.at(path->operands.back()).value;
          p.alias = canonicalIdentifier(c.dialect, name, m.context.redshiftSuperSettings->caseSensitiveIdentifiers);
          p.implicitAlias = true;
        }
      }
      bindCompositeProjection(m, p);
      for (const auto &replacement : p.replacements)
        bind(m, replacement.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (s.ext().googleSqlValueTable)
      m.mutExt().googleSqlValueTable = googleSqlValueFields(m, s.ext().googleSqlValueTable->syntax, visible, *visibleShape);
    if (dialectSemanticTraits(c.dialect).isGoogleSql && m.kind == StatementKind::Select && m.distinct && !m.from)
      c.report(DiagnosticCode::InvalidQueryShape, s.origin, "GoogleSQL SELECT DISTINCT requires FROM");
    if (m.ext().sqlServerOutput && isSqlServerJsonOutput(m.ext().sqlServerOutput->mode))
      validateJsonOutputNames(m);
    for (const auto &window : m.namedWindows)
      for (auto key : window.keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.prewhere, visible, false, ctes, outer, pendingQueries, visibleShape);
    const bool sqlAnywhereAliases = dialectSemanticTraits(c.dialect).isSqlAnywhere && m.kind == StatementKind::Select;
    if (!couchbaseQuery) bind(m, m.where, visible, sqlAnywhereAliases, ctes, outer, pendingQueries, visibleShape, 1, false, sqlAnywhereAliases);
    if (const auto &w = m.ext().cqlWrite; w && w->ifCondition) { ExprId cond = w->ifCondition; bind(m, cond, visible, false, ctes, outer, pendingQueries, visibleShape); m.mutExt().cqlWrite->ifCondition = cond; }
    if (const auto &w = m.ext().cqlWrite; w && !w->deleteTargets.empty()) for (std::size_t ti = 0; ti < w->deleteTargets.size(); ++ti) { ExprId t = w->deleteTargets[ti]; bind(m, t, visible, false, ctes, outer, pendingQueries, visibleShape); m.mutExt().cqlWrite->deleteTargets[ti] = t; }
    if (m.ext().teradataSample)
      for (const auto &group : m.ext().teradataSample->groups)
        bind(m, group.predicate, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.ext().exasolSkyline) {
      for (const auto &term : m.ext().exasolSkyline->terms)
        bind(m, term.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto key : m.ext().exasolSkyline->partitionBy)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.ext().sqlServerCreateStatistics)
      bind(m, m.ext().sqlServerCreateStatistics->filter, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.ext().postgresStatistics) {
      for (const auto &element : m.ext().postgresStatistics->elements)
        bind(m, element.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      validatePostgresStatistics(c, m);
    }
    if (m.ext().mysqlHandler && m.ext().mysqlHandler->action == MySqlHandlerAction::Read)
      for (const auto &value : m.expressions) {
        if (value.kind != ExprKind::Call || value.value == "KEYWORD" ||
            builtinOperator(c.dialect, value.name, value.nameQuoted, value.argumentCount())) continue;
        if (value.name.size() > 1 ||
            (catalog && catalog->current() && !catalog->findRoutines(names, value.name, false).empty()))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "HANDLER READ does not allow stored functions");
      }
    if (m.rowPolicy)
      bind(m, m.rowPolicy->check, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.hierarchy) {
      bind(m, m.hierarchy->startWith, visible, false, ctes, outer, pendingQueries, visibleShape);
      bind(m, m.hierarchy->connectBy, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.qualify, visible, true, ctes, outer, pendingQueries, visibleShape,
         1, false, dialectSemanticTraits(activeProfile()).bindsQualifyInputFirst);
    if (m.qualify && c.options.extension == SqlExtension::FabricWarehouse) {
      std::vector<ExprId> pending{m.qualify};
      std::vector<bool> seen(m.expressions.size());
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        if (!id || seen[id]) continue;
        seen[id] = true;
        const auto &expression = m.expressions[id];
        if (expression.outputColumn && !lookup(Frame{&m, visible, visibleShape}, expression).bindings.empty())
          c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                   "Fabric Warehouse QUALIFY alias conflicts with an input column");
        pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
      }
    }
    if (m.ext().tdengineWindow) {
      for (const auto key : m.ext().tdengineWindow->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto value : m.ext().tdengineWindow->fillValues)
        bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (m.ext().questDbLatest) {
      bind(m, m.ext().questDbLatest->timestamp, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (auto key : m.ext().questDbLatest->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.ext().questDbSample)
      for (const auto &fill : m.ext().questDbSample->fill)
        // QuestDB 9.1 retains the PREV argument in the syntax and uses the current slot for interpolation.
        if (fill.kind == QuestDbFillKind::Value)
          bind(m, fill.value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    bind(m, m.systemTime, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    if (m.limitBy) {
      bind(m, m.limitBy->count, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      bind(m, m.limitBy->offset, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      for (auto key : m.limitBy->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape);
      for (const auto &item : m.limitBy->order)
        bind(m, item.expression, visible, true, ctes, outer, pendingQueries, visibleShape);
    }
    bind(m, m.ext().verticaProjectionSegmentation, visible, true, ctes, outer, pendingQueries,
         visibleShape, 1, false, true);
    const bool mysqlAliases = dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql);
    const bool expressionAliases = sqlAnywhereAliases || dialectSemanticTraits(activeProfile()).allowsExpressionAliases;
    const bool oracleGroupingAliases =
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    const bool oracleGroupingPositions = m.context.oracleGroupByPositionEnabled &&
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available;
    if (dialectSemanticTraits(c.dialect).isOracle && m.kind == StatementKind::Select &&
        (m.groupByAll || (oracleGroupingPositions && !m.groupBy.empty())))
      expandOracleGroupingWildcards(m, visible, *visibleShape);
    const bool starOutput = std::any_of(
        m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return m.expressions[p.expression].kind == ExprKind::Star || p.compositeFields;
        });
    std::optional<std::size_t> outputWidth;
    if (m.hasCompositeExpansion) {
      outputWidth = 0;
      for (const auto &p : m.projections) {
        if (p.compositeFields ? !p.compositeFields->arityKnown :
                               m.expressions.at(p.expression).kind == ExprKind::Star) {
          outputWidth.reset();
          break;
        }
        *outputWidth += p.compositeFields ? p.compositeFields->columns.size() : 1;
      }
    }
    if (m.ext().mySqlQueryGroup && m.tables.front().definition && m.tables.front().definition->arityKnown)
      outputWidth = m.tables.front().definition->columns.size();
    const bool h2GroupByPosition = m.ext().h2ActiveMode == SqlExtension::H2Postgres ||
                                   (m.ext().h2ActiveMode && h2MySqlFamilyMode(*m.ext().h2ActiveMode));
    auto ordinal = [&](ExprId id, bool positions, const char *clause, bool h2Group = false) {
      auto &e = m.expressions[id];
      const auto &literal = h2Group && e.kind == ExprKind::Unary && (e.value == "+" || e.value == "-") &&
          e.operands.size() == 1 ? m.expressions.at(e.operands.front()) : e;
      const bool integer =
          literal.kind == ExprKind::Number && !literal.value.empty() &&
          literal.value.find_first_not_of("0123456789") == std::string::npos;
      if (dialectSemanticTraits(c.dialect).isPostgres && c.options.extension != SqlExtension::DuckDb) {
        if ((e.kind == ExprKind::Number && !integer) ||
            e.kind == ExprKind::String || e.kind == ExprKind::Boolean ||
            e.kind == ExprKind::Null) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string("non-integer constant in ") + clause);
          return;
        }
        if (e.kind == ExprKind::Unary && e.value == "-" &&
            e.operands.size() == 1 &&
            m.expressions[e.operands[0]].kind == ExprKind::Number) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
      }
      if (!positions || !integer)
        return;
      const auto parsedNumber = parseStrictUint64(literal.value);
      if (!parsedNumber) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 std::string(clause) +
                     " position is outside the SELECT list");
        return;
      }
      {
        auto number = *parsedNumber;
        if (!number || (h2Group && e.kind == ExprKind::Unary && e.value == "-") || (!starOutput && number > m.projections.size()) ||
            (outputWidth && number > *outputWidth)) {
          if (c.options.extension == SqlExtension::ClickHouse && std::string_view(clause) == "GROUP BY") return; c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
        // '*' expands to an output shape that need not have one projection
        // node per column. Keep that case unresolved instead of guessing.
        if (!starOutput)
          e.outputColumn = std::size_t(number - 1);
        else if (dialectSemanticTraits(c.dialect).isTrino && m.hasCompositeExpansion && outputWidth) {
          for (std::size_t index = 0; index < m.projections.size(); ++index) {
            const auto &fields = m.projections[index].compositeFields;
            const auto width = fields ? fields->columns.size() : 1;
            if (number <= width) {
              e.outputColumn = index;
              e.extraMut().expandedOutputField = fields ? std::uint32_t(number) : 0;
              break;
            }
            number -= width;
          }
        }
      }
    };
    if (m.kind == StatementKind::Select) {
      for (auto id : m.groupBy) {
        if (!oracleGroupingPositions) {
          ordinal(id, mysqlAliases || dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isSqlite ||
                       isDataFusionSql(c.dialect) || h2GroupByPosition, "GROUP BY", h2GroupByPosition);
          continue;
        }
        if (const auto position = oracleGroupingPosition(m, id)) {
          auto &key = m.expressions.at(id);
          if (*position == std::numeric_limits<std::size_t>::max())
            c.report(DiagnosticCode::UnsupportedSyntax, key.origin, "cannot resolve this Oracle GROUP BY position exactly");
          else if (!*position || (!starOutput && *position > m.projections.size()))
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "GROUP BY position is outside the SELECT list");
          else if (!starOutput)
            key.outputColumn = *position - 1;
        }
      }
      for (const auto &order : m.orderBy)
        ordinal(order.expression, !couchbaseQuery, "ORDER BY");
      if (dialectSemanticTraits(c.dialect).isPostgres)
        for (const auto key : m.distinctOn)
          ordinal(key, true, "DISTINCT ON");
    }
    if (!couchbaseQuery)
      for (auto id : m.groupBy)
        bind(m, id, visible,
             oracleGroupingAliases || expressionAliases || dialectSemanticTraits(c.dialect).isPostgres, ctes, outer,
             pendingQueries, visibleShape, 1, true, expressionAliases);
    if (m.ext().ksqlQuery && m.ext().ksqlQuery->partition)
      for (const auto key : m.ext().ksqlQuery->partition->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.having, visible, oracleGroupingAliases || expressionAliases, ctes, outer, pendingQueries,
         visibleShape, 1, true, true, mysqlAliases);
    if (m.qualify && !m.orderBy.empty() && c.options.extension == SqlExtension::StarRocks) {
      // StarRocks applies QUALIFY in a wrapper query. Its ORDER BY can see
      // projected names, but cannot see the inner relation qualifiers.
      auto definition = output(m);
      definition.name = "__QUALIFY__TABLE";
      const auto &filter = m.expressions[m.qualify];
      definition.columns.push_back({"__QUALIFY__VALUE", m.expressions[filter.operands.front()].type});
      ModelTable wrapper;
      wrapper.name = {definition.name};
      wrapper.alias = definition.name;
      wrapper.pseudo = true;
      wrapper.definition = std::make_shared<const TableDefinition>(std::move(definition));
      const Visible orderScope{m.tables.size()};
      m.scope.tables.push_back({wrapper.alias, m.tables.size()});
      m.tables.push_back(std::move(wrapper));
      const auto orderShape = shapeForTables(m, orderScope);
      for (const auto &o : m.orderBy)
        bind(m, o.expression, orderScope, false, ctes, outer, pendingQueries, orderShape);
    } else {
      for (const auto &o : m.orderBy)
        bind(m, o.expression, visible, true, ctes, outer, pendingQueries,
             visibleShape, 1, false, expressionAliases || dialectSemanticTraits(c.dialect).isExasol);
    }
    bind(m, m.ext().cubridOrderFilter, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindClickHouseFill(m, visible, ctes, outer, pendingQueries, visibleShape);
    if (m.ext().sparkPartitioning) {
      for (const auto key : m.ext().sparkPartitioning->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
      for (const auto &key : m.ext().sparkPartitioning->localOrder)
        bind(m, key.expression, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
    }
    for (const auto key : m.distinctOn)
      bind(m, key, visible, !m.ext().irisDistinctBy, ctes, outer, pendingQueries, visibleShape);
    for (std::size_t i = 0; i < m.relations.size(); ++i)
      if (m.relations[i].condition) {
        auto scope = relationLeaves(m, RelationId(i + 1), [&] { checkStop(c); });
        bind(m, m.relations[i].condition, scope, false, ctes, outer,
             pendingQueries, shapes[i]);
      }
    for (const auto &target : m.deleteTargets)
      if (std::none_of(m.tables.begin(), m.tables.end(), [&](const auto &t) {
            return (t.name == target && !(dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && !t.alias.empty())) ||
                   (target.size() == 1 && !t.alias.empty() &&
                    t.alias == target.front());
          }))
        c.report(DiagnosticCode::UnknownTable, s.origin,
                 "DELETE target is not present in FROM/JOIN");
    const Visible targetVisible =
        m.targetTable ? Visible{*m.targetTable} : Visible{};
    const auto targetShape = shapeForTables(m, targetVisible);
    const bool derbyMerge = dialectSemanticTraits(c.dialect).isDerby && m.kind == StatementKind::Merge;
    auto bindAssignments =
        [&](const std::vector<Assignment> &assignments, const Visible &rhsScope,
            std::shared_ptr<const Shape> rhsShape, bool multi) {
          std::vector<std::pair<std::string,bool>> assignedColumns;
          const bool strictAssignments = dialectSemanticTraits(c.dialect).usesStrictDmlAssignments ||
                                         derbyMerge ||
                                         (dialectSemanticTraits(c.dialect).isDb2 && m.kind == StatementKind::Merge);
          for (const auto &a : assignments) {
            if (a.sqlServerVariable) {
              const auto &variable = m.expressions.at(a.sqlServerVariable);
              // A read can be an external parameter. A DML destination must
              // name a writable scalar in the current batch or procedure.
              if (!variable.localSymbol && !variable.sqlServerOrEmpty().scalar && !names.sqlServerScalarsComplete)
                resolveSqlServerScalar(variable.value, variable.origin, true);
              bind(m, a.sqlServerVariable, {}, false, ctes, outer, pendingQueries, {});
            }
            for (std::size_t i=0;i<a.targets.size();++i) {
              const auto e=a.targets[i];
              const auto &destination=m.expressions[e];
              const bool partial=destination.kind==ExprKind::Subscript;
              const auto root=partial?destination.operands.front():e;
              auto &targetName = m.expressions[root].name;
              std::vector<std::string> writtenName;
              if (derbyMerge && targetName.size() > 1) {
                // Derby resolves a MERGE assignment on the target using the
                // final column name, independent of its written qualifier.
                writtenName = std::move(targetName);
                targetName = {writtenName.back()};
              }
              m.expressions[root].localSymbol = 0;
              bind(m, root, multi ? visible : targetVisible, false, ctes, outer,
                   pendingQueries, multi ? visibleShape : targetShape);
              if (!writtenName.empty()) targetName = std::move(writtenName);
              if (partial) {
                for (auto part=std::next(destination.operands.begin());part!=destination.operands.end();++part)
                  bind(m,*part,rhsScope,false,ctes,outer,pendingQueries,rhsShape);
                const auto &assigned=m.expressions[a.value];
                const auto &value=assigned.kind==ExprKind::Row && assigned.operands.size()==a.targets.size()
                    ?m.expressions[assigned.operands[i]]:assigned;
                if (value.kind==ExprKind::Default)
                  c.report(DiagnosticCode::InvalidQueryShape,value.origin,
                           "DEFAULT is unavailable for a subscripted assignment");
              }
              const auto &target = m.expressions[root];
              if (c.options.extension == SqlExtension::Babelfish && target.binding &&
                  target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                const auto &definition = m.tables[target.binding->table].definition;
                if (definition && target.binding->column < definition->columns.size()) {
                  const auto &column = definition->columns[target.binding->column];
                  if (column.sqlType && column.sqlType->flavor == "rowversion")
                    c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                             "Babelfish UPDATE cannot write a ROWVERSION column: " + column.name);
                }
              }
              if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
                const ColumnDefinition *column = nullptr;
                if (target.binding && target.binding->scope == m.id && target.binding->table < m.tables.size()) {
                  const auto &definition = m.tables[target.binding->table].definition;
                  if (definition && target.binding->column < definition->columns.size())
                    column = &definition->columns[target.binding->column];
                }
                validateSqlServerXmlModify(column ? column->sqlType.get() : nullptr,
                                           column ? column->type : ValueType::Unknown, target.origin);
              }
              if(m.kind==StatementKind::TriggerSet && !outer.empty() &&
                 outer.back().query->trigger && target.name.size()==2 &&
                 asciiUpper(target.name.front())=="NEW") {
                const auto &trigger=*outer.back().query->trigger;
                if(trigger.timing!=TriggerTiming::Before || trigger.event==TriggerEvent::Delete)
                  c.report(DiagnosticCode::InvalidQueryShape,target.origin,
                           "SET NEW is only valid in a BEFORE INSERT or BEFORE UPDATE trigger");
              }
              if (strictAssignments && !target.name.empty()) {
                if (std::any_of(assignedColumns.begin(), assignedColumns.end(),
                                [&](const auto &previous) {
                                  return (!partial || !previous.second) && columnEquals(previous.first,target.name.back());
                                }))
                  c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                           "target column is assigned more than once in the "
                           "same SET clause");
                assignedColumns.emplace_back(target.name.back(),partial);
              }
            }
            bind(m, a.value, rhsScope, false, ctes, outer, pendingQueries,
                 rhsShape, std::max<std::size_t>(1, a.targets.size()));
          }
        };
    const auto bindPortion = [&](const auto &portion,
                                 const std::vector<Assignment> &assignments, const Visible &scope,
                                 const std::shared_ptr<const Shape> &relationShape) {
      if (!portion) return;
      bind(m, portion->from, scope, false, ctes, outer, pendingQueries, relationShape);
      bind(m, portion->to, scope, false, ctes, outer, pendingQueries, relationShape);
      validateDb2BusinessPortion(c, m, *portion, assignments);
    };
    if (m.kind == StatementKind::Merge) {
      bind(m, m.mergeOn, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      Visible sourceVisible;
      for (auto table : visible)
        if (!m.targetTable || table != *m.targetTable)
          sourceVisible.push_back(table);
      const auto sourceShape = shapeForTables(m, sourceVisible);
      const auto disallowDerbyMergeAggregates = [&](ExprId root) {
        if (!root) return;
        std::vector<ExprId> remaining{root};
        while (!remaining.empty()) {
          checkStop(c);
          const auto &value = m.expressions.at(remaining.back());
          remaining.pop_back();
          if (value.kind == ExprKind::Call) {
            const auto builtin = builtinOperator(derbySemanticDialect(), value.name, value.nameQuoted, value.operands.size());
            if (value.routineKind == RoutineKind::Aggregate ||
                (!value.routineResolved && builtin && builtin->kind == RoutineKind::Aggregate))
              c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                       "Derby MERGE does not accept an aggregate expression in this clause");
          }
          remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
        }
      };
      if (derbyMerge && m.target && sourceVisible.size() == 1) {
        disallowDerbyMergeAggregates(m.mergeOn);
        const auto &sourceTable = m.tables.at(sourceVisible.front());
        const auto &target = *m.target;
        const auto visibleName = [](const ModelTable &table) {
          return !table.alias.empty() ? table.alias : table.name.back();
        };
        if (visibleName(sourceTable) == visibleName(target))
          c.report(DiagnosticCode::DuplicateAlias, sourceTable.sourceNameOrigin,
                   "Derby MERGE source and target must have different correlation names");
        const auto checkRelation = [&](const ModelTable &table, const bool source) {
          if (table.definition && table.definition->kindKnown && table.definition->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                     source ? "Derby MERGE source must be a base table or table function"
                            : "Derby MERGE target must be a base table");
        };
        checkRelation(sourceTable, true);
        checkRelation(target, false);
      }
      for (std::size_t i = 0; i < m.mergeClauses.size(); ++i) {
        const auto &clause = m.mergeClauses[i];
        const auto &branchVisible =
            derbyMerge || clause.match == MergeMatch::Matched ? visible
            : clause.match == MergeMatch::NotMatchedTarget ? sourceVisible
                                                           : targetVisible;
        const auto branchShape =
            derbyMerge || clause.match == MergeMatch::Matched ? visibleShape
            : clause.match == MergeMatch::NotMatchedTarget ? sourceShape
                                                           : targetShape;
        bind(m, clause.condition, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        bind(m, clause.deleteWhere, branchVisible, false, ctes, outer,
             pendingQueries, branchShape);
        if (clause.db2Signal)
          bind(m, clause.db2Signal->message, branchVisible, false, ctes, outer,
               pendingQueries, branchShape);
        bindAssignments(clause.assignments, branchVisible, branchShape, false);
        bindPortion(clause.db2BusinessPortion, clause.assignments, branchVisible, branchShape);
        for (auto id : clause.values)
          bind(m, id, branchVisible, false, ctes, outer, pendingQueries,
               branchShape);
        if (derbyMerge) {
          disallowDerbyMergeAggregates(clause.condition);
          for (const auto &assignment : clause.assignments) disallowDerbyMergeAggregates(assignment.value);
          for (const auto value : clause.values) disallowDerbyMergeAggregates(value);
        }
        if (derbyMerge && clause.match == MergeMatch::NotMatchedTarget && m.targetTable) {
          auto remaining = clause.values;
          if (clause.condition) remaining.push_back(clause.condition);
          while (!remaining.empty()) {
            checkStop(c);
            const auto &value = m.expressions.at(remaining.back());
            remaining.pop_back();
            const auto target = *m.targetTable;
            bool targetReference = value.binding && value.binding->scope == m.id && value.binding->table == target;
            if (!value.binding && value.kind == ExprKind::Name && value.name.size() > 1) {
              const std::vector<std::string> qualifier(value.name.begin(), value.name.end() - 1);
              targetReference = matchesTable(m, target, qualifier);
            }
            if (targetReference)
              c.report(DiagnosticCode::UnknownColumn, value.origin,
                       "Derby MERGE WHEN NOT MATCHED cannot refer to the target row");
            remaining.insert(remaining.end(), value.operands.begin(), value.operands.end());
          }
        }
        validateTargetColumns(clause.columns,makeWrittenParts(s.mergeClauses[i].columns,s.mergeClauses[i].columnOrigins,s.mergeClauses[i].origin),
                              m.target?m.target->definition.get():nullptr,"MERGE INSERT");
        if (clause.action == MergeAction::Insert && !clause.defaultValues && clause.columns.empty())
          validateImplicitInsertWidth(m, clause.values.size(), clause.origin);
      }
      if (dialectSemanticTraits(c.dialect).isOracle && m.targetTable) {
        std::set<std::string> keys;
        std::vector<ExprId> pending{m.mergeOn};
        std::set<ExprId> seen;
        while (!pending.empty()) {
          checkStop(c);
          const auto id = pending.back();
          pending.pop_back();
          if (!seen.insert(id).second)
            continue;
          const auto &e = m.expressions.at(id);
          if (e.kind == ExprKind::Name && !e.name.empty()) {
            bool target = e.binding && e.binding->scope == m.id &&
                          e.binding->table == *m.targetTable;
            if (!e.binding && e.name.size() > 1 && m.target) {
              const std::vector<std::string> qualifier(e.name.begin(), e.name.end() - 1);
              target = matchesTable(m, *m.targetTable, qualifier);
            }
            if (target)
              keys.insert(e.name.back());
          }
          pending.insert(pending.end(), e.operands.begin(), e.operands.end());
        }
        m.mutExt().oracleMergeOnColumns.assign(keys.begin(), keys.end());
        for (const auto &clause : m.mergeClauses)
          for (const auto &a : clause.assignments)
            for (auto id : a.targets) {
              const auto &e = m.expressions.at(id);
              if (!e.name.empty() && keys.count(e.name.back()))
                c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                         "Oracle MERGE cannot update a target column "
                         "referenced by ON");
            }
      }
    }
    bindAssignments(
        m.assignments, m.kind == StatementKind::Insert ? Visible{} : visible,
        m.kind == StatementKind::Insert ? std::make_shared<const Shape>()
                                        : visibleShape,
        s.targetInTables && s.kind == StatementKind::Update);
    if (m.ext().oracleErrorLogging && m.ext().oracleErrorLogging->tag)
      bind(m, m.ext().oracleErrorLogging->tag, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindPortion(m.ext().db2BusinessPortion, m.assignments, targetVisible, targetShape);
    for (const auto &row : m.rows)
      for (auto e : row)
        bind(m, e, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
    if (!m.ext().couchbaseUpdates.empty())
      bindCouchbaseUpdates(m, targetVisible, ctes, outer, pendingQueries, targetShape);
    if (m.ext().couchbaseInsert && m.ext().couchbaseInsert->key)
      bindCouchbaseInsertSource(m, ctes, outer, pendingQueries);
    std::optional<std::size_t> excludedTable;
    for (std::size_t i = 0; i < m.conflicts.size(); ++i) {
      checkStop(c);
      auto &arm = m.conflicts[i];
      for (const auto &target : arm.targets)
        bind(m, target.expression, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      bind(m, arm.targetWhere, targetVisible, false, ctes, outer, pendingQueries, targetShape);
      Visible conflictVisible = targetVisible;
      auto conflictShape = targetShape;
      const bool openGaussExcluded = c.options.extension == SqlExtension::OpenGauss &&
          arm.action == ConflictAction::DuplicateKey &&
          (!c.options.openGaussMode || !isMySqlOpenGaussMode(*c.options.openGaussMode));
      if ((arm.action == ConflictAction::Update || arm.action == ConflictAction::Select ||
           openGaussExcluded) && m.target) {
        // SQLite gives a target explicitly named or aliased excluded priority
        // over the proposed row of the same name.
        const auto &targetName = m.target->alias.empty() ? m.target->name.back() : m.target->alias;
        if (!dialectSemanticTraits(c.dialect).isSqlite || asciiUpper(targetName) != "EXCLUDED") {
          if (!excludedTable) {
            auto excluded = *m.target;
            excluded.name = {"excluded"};
            excluded.alias = "excluded";
            excluded.pseudo = true;
            excludedTable = m.tables.size();
            m.scope.tables.push_back({excluded.alias, *excludedTable});
            m.tables.push_back(std::move(excluded));
          }
          arm.incomingTable = excludedTable;
          conflictVisible.push_back(*excludedTable);
        }
      }
      if (!arm.rowAlias.empty() && m.target) {
        if (relationEquals(arm.rowAlias, m.target->name.back()))
          c.report(DiagnosticCode::DuplicateAlias, s.conflicts[i].origin,
                   "inserted row alias conflicts with the target table");
        auto incoming = insertedRow(m, arm);
        arm.incomingTable = m.tables.size();
        conflictVisible.push_back(*arm.incomingTable);
        m.scope.tables.push_back({incoming.alias, *arm.incomingTable});
        m.tables.push_back(std::move(incoming));
        // MySQL also exposes incoming columns to unqualified references.
        conflictShape = shapeForTables(m, conflictVisible);
      }
      bindAssignments(arm.assignments, conflictVisible, conflictShape, false);
      bind(m, arm.where, conflictVisible, false, ctes, outer, pendingQueries, conflictShape);
    }
    Visible returnVisible = visible;
    auto returnShape = visibleShape;
    if (dialectSemanticTraits(activeProfile()).isNativeOracle &&
        m.kind == StatementKind::Merge && m.targetTable && !m.returning.empty()) {
      returnVisible = {*m.targetTable};
      returnShape = shapeForTables(m, returnVisible);
    }
    if (s.ext().postgresReturning && m.target) { PostgresReturning<NamePart> ret; ret.origin = s.ext().postgresReturning->origin; for (const auto &a : s.ext().postgresReturning->aliases) ret.aliases.push_back({a.version, {a.name, false, a.origin}, a.origin}); bindPostgresReturning(ret, m, returnVisible); }
    if (s.ext().firebirdReturning && m.target) {
      for (const auto version : {DmlRowVersion::Old, DmlRowVersion::New}) {
        auto row = *m.target;
        row.alias = version == DmlRowVersion::Old ? "OLD" : "NEW";
        row.name = {row.alias};
        row.pseudo = true;
        row.rowVersion = version;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({row.alias, m.tables.size()});
        m.tables.push_back(std::move(row));
      }
    }
    const bool sqlServerOutput = dialectSemanticTraits(c.dialect).isSqlServer && (!m.returning.empty() || m.ext().outputInto);
    if (sqlServerOutput && m.target && m.targetTable) {
      // T-SQL OUTPUT reads the target through inserted/deleted. Other
      // source relations are accessible only by qualified column references.
      returnVisible.erase(std::remove(returnVisible.begin(),returnVisible.end(),*m.targetTable),returnVisible.end());
      returnShape=std::make_shared<const Shape>();
      for (const auto *label : {"inserted", "deleted"}) {
        if ((m.kind == StatementKind::Insert &&
             std::string(label) == "deleted") ||
            (m.kind == StatementKind::Delete &&
             std::string(label) == "inserted"))
          continue;
        auto pseudo = *m.target;
        pseudo.name = {label};
        pseudo.alias = label;
        pseudo.pseudo = true;
        returnVisible.push_back(m.tables.size());
        m.scope.tables.push_back({label, m.tables.size()});
        m.tables.push_back(std::move(pseudo));
      }
    }
    const auto bindOutput=[&](const ModelProjection &p) {
      const auto &expression=m.expressions.at(p.expression);
      if (sqlServerOutput && expression.kind==ExprKind::Star && expression.name.empty())
        c.report(DiagnosticCode::InvalidQueryShape,expression.origin,
                 "OUTPUT star requires a row or table qualifier");
      bind(m, p.expression, returnVisible, false, ctes, outer, pendingQueries,
           returnShape);
    };
    for (auto &p : m.returning) {
      bindOutput(p);
      bindCompositeProjection(m, p);
    }
    if (m.ext().outputInto)
      for (const auto &p:m.ext().outputInto->projections) bindOutput(p);
    for (auto e : m.returningInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, m.context.oraclePlSql);
    for (auto e : m.ext().oracleBulkSelectInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, true);
    // SQL++ LIMIT and OFFSET can read enclosing bindings, but not
    // declarations of the query whose rows they are bounding.
    if (!m.ext().couchbaseBindings.empty()) couchbaseLocalNames.erase(m.id);
    const Frames noPaginationOuter;
    const auto &paginationOuter = dialectSemanticTraits(c.dialect).isSqlite || dialectSemanticTraits(c.dialect).isOracle
        ? noPaginationOuter : outer;
    if ((m.limit || m.offset) && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresPaginationScope)) {
      // Resolve before checking the owner. Hiding the current FROM would
      // silently bind an illegal inner reference to a same-named outer row.
      postgresPaginationScopes.insert(m.id);
      struct LeavePagination {
        std::unordered_set<QueryId> &scopes;
        QueryId id;
        ~LeavePagination() { scopes.erase(id); }
      } leavePagination{postgresPaginationScopes, m.id};
      for (auto id : {m.limit, m.offset})
        bind(m, id, visible, false, ctes, paginationOuter, pendingQueries, visibleShape);
    } else {
      bind(m, m.limit, {}, false, ctes, paginationOuter, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, paginationOuter, pendingQueries,
           std::make_shared<const Shape>());
    }
    if (m.rowNumberRange)
      for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
        bind(m, endpoint, {}, false, ctes, paginationOuter, pendingQueries, std::make_shared<const Shape>());
    if (m.ext().mysqlSignal) validateMySqlSignal(c, m);
    for (auto argument : m.arguments)
      bind(m, argument, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>());
    if (m.ext().sqlServerExecute) {
      const auto &execute = *m.ext().sqlServerExecute;
      if (catalog && execute.resultDefinitions)
        for (const auto &result : *execute.resultDefinitions) {
          checkStop(c);
          const auto *ref = std::get_if<SqlServerResultReference>(&result.shape);
          if (!ref || ref->kind != SqlServerResultReference::Kind::TableType) continue;
          const auto type = catalog->findSqlServerType(names, ref->name);
          if (type && !type->sqlServerTableType)
            c.report(DiagnosticCode::InvalidQueryShape, ref->origin, "AS TYPE requires a SQL Server table type");
        }
      for (const auto id : {execute.returnStatus, execute.moduleVariable})
        bind(m, id, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
      if (execute.dynamic) {
        for (const auto fragment : execute.dynamic->command)
          bind(m, fragment, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        bind(m, execute.dynamic->principal, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
      }
      if (execute.spExecuteSql) {
        bindSqlServerDynamicParameters(c, m, catalog);
      } else {
        const auto names = namedActuals(m, m.arguments);
        std::set<std::string_view> supplied;
        bool duplicate = false;
        for (std::size_t i = 0; i < names.size(); ++i) {
          if (!names[i].empty() && !supplied.insert(names[i]).second) {
            duplicate = true;
            c.report(DiagnosticCode::RoutineArgumentName, m.expressions[m.arguments[i]].origin,
                     "EXECUTE parameter is named more than once");
          }
        }
        if (!duplicate && !m.routine.empty() && m.routine.size() <= 3 &&
            std::none_of(m.routine.begin(), m.routine.end(), [](const auto &part) { return part.empty(); }))
          validateRoutine(m.routine, m.arguments.size(), true, s.origin, nullptr, names, true, &m);
      }
    } else if (!m.routine.empty() && !m.ext().oracleRoutineLink && !bindOracleCollectionProcedure(m)) {
      validateRoutine(m.routine, m.arguments.size(), true, s.origin, nullptr, namedActuals(m, m.arguments));
    }
    validateDdlBlock(s, m, visible, visibleShape, ctes, outer, pendingQueries);
    if (m.transaction && m.transaction->cockroachTimestamp) {
      auto &timestamp = m.transaction->cockroachTimestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (const auto error = validateCockroachTimestampSyntax(c, m, timestamp, true))
        c.report(error->code, error->range, error->message);
    }
    if (m.transaction && m.transaction->tiDbSnapshot) {
      auto &timestamp = m.transaction->tiDbSnapshot->timestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      validateTiDbTimestamp(c, m, timestamp);
    }
    if (dialectSemanticTraits(c.dialect).isDerby || (dialectSemanticTraits(c.dialect).isPostgres &&
        (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)))
      validateGeneratedColumnWrites(c, m, insertSourceWidth);
    if (hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns))
      mysql_generated::validateWrites(c, m, insertSourceWidth);
    if (c.options.extension == SqlExtension::Dameng)
      validateDamengIdentityWrites(m, s);
    if (detail::oracleSequenceProfile(activeProfile()))
      validateOracleSequenceUse(m, loweringDepth == 1 || oracleSequenceProjection);
    if (dialectSemanticTraits(activeProfile()).isNativeSqlServer)
      validateSqlServerSequenceDefaults(m);
    if (dialectSemanticTraits(activeProfile()).isNativeOracle)
      validateOracleViewWrite(c, m);
    if (m.ext().derbyCursor && m.ext().derbyCursor->mode == DerbyCursorMode::Update) validateDerbyUpdatableCursor(m);
    if (!m.rowLocks.empty() && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresRowLocks)) {
      const auto features = inspectQueryFeatures(m, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      const auto restriction = m.distinct ? "DISTINCT" :
          (!m.groupBy.empty() || !m.groupingSets.empty() || m.having) ? "GROUP BY or HAVING" :
          features && features->aggregate ? "aggregate functions" :
          features && features->window ? "window functions" :
          features && features->tableFunction ? "set-returning projections" : nullptr;
      if (restriction)
        c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
                 std::string("row locking cannot be applied in a query with ") + restriction);
    }
    if (m.ddl && m.ddl->object == ObjectKind::Index && dialectSemanticTraits(c.dialect).isOracle)
      validateOracleIndex(c, m);
    if (c.options.extension == SqlExtension::DuckDb)
      prepareDuckDbColumns(m);
    if (m.valuesQuery) finishValuesOutput(m);
    if (m.ext().mysqlSelectInto && (!m.setOperation || m.tables.front().definition->arityKnown)) {
      const auto shape = output(m);
      if (shape.arityKnown && shape.columns.size() != m.ext().mysqlSelectInto->targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.ext().mysqlSelectInto->origin,
                 "SELECT INTO variable count does not match the output columns");
    }
    if (std::any_of(m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return p.duckDbExpanded || !p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty() ||
              (dialectSemanticTraits(c.dialect).isQuestDb && !p.alias.empty()) ||
              (c.options.extension == SqlExtension::DuckDb && m.expressions.at(p.expression).kind == ExprKind::Star);
        }))
      (void)output(m, OutputUse::CheckExclusions);
    if (dialectSemanticTraits(c.dialect).isExasol) bindExasolLocalAliases(c, m);
    validateMariaDbSequenceOptions(c, m);
    if (m.ddl && m.ddl->couchbaseNamespace) validateCouchbaseNamespace(c, m);
    if (m.ddl && m.ddl->couchbaseIndex) validateCouchbaseIndex(c, m);
    if (m.ext().vitessSequence)
      validateVitessSequence(c, m, loweringDepth > 1 && !commandBody);
}

} // namespace quesail::sql::compiler::model_detail
