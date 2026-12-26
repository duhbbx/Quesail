#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"

namespace quesail::sql::compiler::model_detail {

void Lowering::lowerTriggerBlock(const SelectStatement &s, ModelSelect &m,
                                 std::shared_ptr<ModelTrigger> &trigger,
                                 Ctes &derbyTriggerTables, std::string &triggerSchema,
                                 RestoreNamespace &restoreNamespace) {
  if (s.trigger) {
    const auto &syntax = *s.trigger;
    trigger = std::make_shared<ModelTrigger>();
    trigger->name = qualified(c, syntax.name);
    trigger->target = qualified(c, syntax.target);
    trigger->targetOrigin = syntax.targetOrigin;
    trigger->event = syntax.event;
    trigger->timing = syntax.timing;
    trigger->drop = syntax.drop;
    trigger->temporary = syntax.temporary;
    trigger->ifGuard = syntax.ifGuard;
    trigger->explicitRow = syntax.explicitRow;
    trigger->compound = syntax.compound;
    trigger->order = syntax.order;
    trigger->definer = syntax.definer;
    if(syntax.relativeTrigger)trigger->relativeTrigger=identifier(c,*syntax.relativeTrigger);
    trigger->updateColumns = qualified(c, syntax.updateColumns);
    if (syntax.postgres)
      lowerPostgresTrigger(syntax, *trigger, s.range);
    if (!syntax.drop) {
      std::optional<TableDefinition> table;
      if(dialectSemanticTraits(c.dialect).isSqlite) {
        const bool explicitSchema = trigger->name.size() == 2;
        const auto schema = explicitSchema ? trigger->name[0] : std::string("main");
        bool temp = syntax.temporary || asciiUpper(schema) == "TEMP" ||
            (!explicitSchema && trigger->target.size() == 2 && asciiUpper(trigger->target[0]) == "TEMP");
        if (syntax.temporary && trigger->name.size() == 2 && asciiUpper(trigger->name[0]) != "TEMP")
          c.report(DiagnosticCode::InvalidQueryShape, s.range, "SQLite TEMP trigger must be stored in the temp schema");
        auto lookup = names;
        if (!temp && (!names.schema.empty() || asciiUpper(schema) != "MAIN")) lookup.schema = schema;
        if (catalog && !explicitSchema && trigger->target.size() == 1) {
          table = catalog->findTable(lookup, {"temp", trigger->target.front()});
          temp |= table.has_value();
        }
        if (!table && catalog) table = catalog->findTable(lookup, trigger->target);
        if (!table && catalog && catalog->tableLookupComplete(lookup, trigger->target))
          c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin, "SQLite trigger target not found in the supplied catalog");
        if (table && ((table->kind == ObjectKind::View) != (syntax.timing == TriggerTiming::InsteadOf)))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin, "SQLite views require INSTEAD OF triggers, and tables require BEFORE or AFTER");
        if (!temp) {
          if (trigger->target.size() == 2 && asciiUpper(schema) != asciiUpper(trigger->target[0]))
            c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin, "SQLite persistent trigger and its target must use the same schema");
          triggerSchema = schema;
          if (names.schema != lookup.schema) {
            restoreNamespace.schema = names.schema;
            m.context.schema = names.schema = lookup.schema;
          }
        }
      } else if (syntax.derby) {
        auto derby = std::make_shared<BasicDerbyTrigger<std::string>>();
        derby->db2SqlMode = syntax.derby->db2SqlMode;
        derby->explicitStatement = syntax.derby->explicitStatement;
        const auto triggerNameSchema = trigger->name.size() == 2 ? trigger->name.front() : names.schema;
        if (triggerNameSchema.rfind("SYS", 0) == 0)
          c.report(DiagnosticCode::InvalidQueryShape, s.range, "Derby triggers cannot use a system schema");
        if (catalog) table = catalog->findTable(names, trigger->target);
        if (!table && catalog && catalog->tableLookupComplete(names, trigger->target))
          c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin, "Derby trigger target was not found");
        const auto schema = table ? table->schema :
            trigger->target.size() > 1 ? trigger->target.front() : names.schema;
        if (schema == "SESSION" || (table && table->sessionTemporary))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                   "Derby trigger targets cannot reference tables in SESSION");
        else if (table && table->kindKnown && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                   "Derby trigger subjects must be base tables");
        if (table && table->complete)
          for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
            if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return columnEquals(column.name, trigger->updateColumns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, syntax.updateColumns[i].range, "Derby UPDATE OF column was not found");
        std::set<std::string> updateColumns;
        for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
          if (!updateColumns.insert(trigger->updateColumns[i]).second)
            c.report(DiagnosticCode::DuplicateAlias, syntax.updateColumns[i].range, "duplicate Derby UPDATE OF column");
        std::array<bool, 2> seen{};
        for (const auto &transition : syntax.derby->transitions) {
          const auto alias = identifier(c, transition.name);
          if (seen[transition.oldValue])
            c.report(DiagnosticCode::DuplicateAlias, transition.origin, "duplicate Derby trigger transition");
          seen[transition.oldValue] = true;
          if (transition.table == trigger->explicitRow)
            c.report(DiagnosticCode::InvalidQueryShape, transition.origin,
                     "Derby row triggers use row transitions and statement triggers use table transitions");
          if ((transition.oldValue && trigger->event == TriggerEvent::Insert) ||
              (!transition.oldValue && trigger->event == TriggerEvent::Delete))
            c.report(DiagnosticCode::InvalidQueryShape, transition.origin, "Derby transition is unavailable for this trigger event");
          if (transition.table && trigger->timing == TriggerTiming::Before)
            c.report(DiagnosticCode::InvalidQueryShape, transition.origin, "Derby BEFORE triggers allow only row transitions");
          derby->transitions.push_back({alias, transition.oldValue, transition.table, transition.origin});
        }
        trigger->derby = std::move(derby);
      } else if (trigger->postgres) {
        if (catalog) table = catalog->findTable(names, trigger->target);
        if (!table && catalog && catalog->tableLookupComplete(names, trigger->target))
          c.report(DiagnosticCode::UnknownTable, syntax.targetOrigin,
                   "PostgreSQL trigger target not found in the supplied catalog");
        if (table) {
          const bool view = table->kind == ObjectKind::View;
          const bool instead = trigger->timing == TriggerTiming::InsteadOf;
          if ((instead && !view) || (view && trigger->explicitRow && !instead) ||
              (view && trigger->postgres->constraint))
            c.report(DiagnosticCode::InvalidQueryShape, syntax.targetOrigin,
                     "invalid trigger timing for the target relation");
          for (std::size_t i = 0; i < trigger->updateColumns.size(); ++i)
            if (table->complete && std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return columnEquals(column.name, trigger->updateColumns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, syntax.updateColumns[i].range,
                       "trigger UPDATE OF column is absent from the target relation");
        }
      } else {
        const auto database=trigger->target.size()==2?trigger->target.front():
                            trigger->name.size()==2?trigger->name.front():names.database;
        auto lookup=names;
        lookup.database=database;
        lookup.schema=database;
        if(trigger->name.size()==2 && trigger->target.size()==2) {
          const auto equal=catalog?catalog->relationNameEquals(trigger->name[0],trigger->target[0]):
                                   trigger->name[0]==trigger->target[0];
          if(!equal)c.report(DiagnosticCode::InvalidQueryShape,syntax.targetOrigin,
                             "MySQL trigger and its subject table must belong to the same database");
        }
        if(catalog)table=catalog->findTable(lookup,trigger->target);
        if(!table && catalog && catalog->tableLookupComplete(lookup,trigger->target))
          c.report(DiagnosticCode::UnknownTable,syntax.targetOrigin,"MySQL trigger target not found in the supplied catalog");
        if(table && table->kind!=ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape,syntax.targetOrigin,"MySQL triggers require a permanent base table");
        if(!database.empty() && names.database!=database) {
          restoreNamespace.database=names.database;
          m.context.database=names.database=database;
        }
        if(!database.empty() && names.schema!=database) {
          restoreNamespace.schema=names.schema;
          m.context.schema=names.schema=database;
        }
      }
      auto definition = table ? std::make_shared<const TableDefinition>(*table) : nullptr;
      const auto addRow = [&](const std::string &label) {
        ModelTable row;
        row.name = {label};
        row.alias = label;
        row.pseudo = true;
        row.definition = definition;
        if (definition) chargeColumns(definition->columns.size());
        m.scope.tables.push_back({label, m.tables.size()});
        m.tables.push_back(std::move(row));
      };
      if (trigger->derby) {
        for (const auto &transition : trigger->derby->transitions) {
          if (!transition.oldValue &&
              std::any_of(trigger->derby->transitions.begin(), trigger->derby->transitions.end(), [&](const auto &other) {
                return other.oldValue && other.name == transition.name;
              })) continue;
          if (!transition.table) {
            addRow(transition.name);
            m.tables.back().rowVersion = transition.oldValue ? DmlRowVersion::Old : DmlRowVersion::New;
            continue;
          }
          auto &scope = derbyTriggerTables.local[cteKey(transition.name)];
          scope.table = definition;
          scope.derbyTransition = true;
        }
      } else if (trigger->postgres) {
        const auto &events = trigger->postgres->events;
        if (trigger->explicitRow) {
          if (std::find(events.begin(), events.end(), TriggerEvent::Insert) == events.end()) addRow("old");
          if (std::find(events.begin(), events.end(), TriggerEvent::Delete) == events.end()) addRow("new");
        }
      } else {
        if (syntax.event != TriggerEvent::Insert) addRow("old");
        if (syntax.event != TriggerEvent::Delete) addRow("new");
      }
    }
    if (syntax.derby && !trigger->derby)
      trigger->derby = std::make_shared<const BasicDerbyTrigger<std::string>>();
    m.trigger = trigger;
    m.transactionEffect = dialectSemanticTraits(c.dialect).isSqlite || dialectSemanticTraits(c.dialect).isPostgres || dialectSemanticTraits(c.dialect).isDerby
        ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
  }
}

std::vector<BasicIndexHint<std::string>> Lowering::lowerIndexHints(const std::vector<BasicIndexHint<NamePart>> &source) {
  std::vector<BasicIndexHint<std::string>> hints;
  for (const auto &hint : source)
    hints.push_back({hint.kind, hint.scope, qualified(c, hint.indexes), hint.origin});
  return hints;
}

std::shared_ptr<BasicCockroachTableHints<std::string>> Lowering::lowerCockroachHints(
    const BasicCockroachTableHints<NamePart> &source) {
  auto hints = std::make_shared<BasicCockroachTableHints<std::string>>();
  hints->origin = source.origin;
  hints->shorthand = source.shorthand;
  hints->items.reserve(source.items.size());
  for (const auto &item : source.items) {
    checkStop(c);
    auto &lower = hints->items.emplace_back();
    lower.kind = item.kind;
    lower.origin = item.origin;
    lower.indexOrigin = item.indexOrigin;
    if (const auto *name = std::get_if<NamePart>(&item.index))
      lower.index = identifier(c, *name);
    else if (const auto *id = std::get_if<std::uint32_t>(&item.index))
      lower.index = *id;
  }
  return hints;
}

std::vector<BasicSqlServerTableHint<std::string>> Lowering::lowerSqlServerHints(const std::vector<BasicSqlServerTableHint<NamePart>> &source) {
  std::vector<BasicSqlServerTableHint<std::string>> hints;
  for (const auto &item : source) {
    BasicSqlServerTableHint<std::string> lower{item.kind, {}, qualified(c, item.seekColumns),
                                               item.spatialCells, item.origin};
    for (const auto &index : item.indexes) {
      if (const auto *number = std::get_if<std::uint32_t>(&index)) lower.indexes.push_back(*number);
      else lower.indexes.push_back(identifier(c, std::get<NamePart>(index)));
    }
    hints.push_back(std::move(lower));
  }
  return hints;
}

void Lowering::lowerTablesBlock(const SelectStatement &s, ModelSelect &m,
                                const std::vector<TableSource> &tables,
                                std::size_t tableOffset,
                                std::unordered_map<ExprId, ExprId> &ids,
                                const Ctes &ctes, const Frames &outer,
                                Ctes *mySqlQueryCtes, PendingExpressions &pendingQueries) {
  for (const auto &t : tables) {
    ModelTable out;
    out.name = qualified(c, t.name);
    out.iotDbWildcards = t.iotDbWildcards;
    out.xuguSubpartition = t.xuguSubpartition;
    out.oracleDatabaseLink = t.oracleDatabaseLink;
    out.informixLocation = lowerInformixLocation(t.informixLocation);
    out.sqlServerTableVariable = t.sqlServerTableVariable; out.sourceRange = t.range;
    if (!t.name.empty())
      out.sourceNameOrigin={t.name.front().range.begin,t.name.back().range.end};
    if (out.informixLocation) out.sourceNameOrigin = out.informixLocation->origin;
    out.alias = t.alias ? identifier(c, *t.alias) : "";
    if (t.alias) out.aliasOrigin = t.alias->range;
    if (t.ydbIndexView) {
      const auto &view = *t.ydbIndexView;
      out.ydbIndexView = {view.index ? std::optional{identifier(c, *view.index)} : std::nullopt,
                          view.origin, view.nameOrigin};
    }
    if (t.questDbTimestampOverride) {
      const auto &timestamp = *t.questDbTimestampOverride;
      out.questDbTimestampOverride = {identifier(c, timestamp.column), timestamp.origin, timestamp.columnOrigin};
    }
    if (t.couchbaseSource) {
      const auto &written = *t.couchbaseSource;
      auto &source = out.couchbaseSource.emplace();
      source.kind = written.kind;
      if (written.nameSpace) source.nameSpace = identifier(c, *written.nameSpace);
      source.expression = ids.at(written.expression);
      source.keys = ids.at(written.keys);
      source.flatten = written.flatten;
      source.primaryKeysKeyword = written.primaryKeysKeyword;
      if (written.indexes) {
        auto &hints = source.indexes.emplace();
        for (const auto &hint : *written.indexes)
          hints.push_back({hint.name ? std::optional{identifier(c, *hint.name)} : std::nullopt,
                           hint.engine, hint.origin});
      }
      source.origin = written.origin;
    }
    out.inheritance = t.inheritance;
    out.partitionSelection = qualified(c, t.partitionSelection);
    out.partitionSelectionRange = t.partitionSelectionRange;
    if (t.cockroachHints) out.cockroachHints = lowerCockroachHints(*t.cockroachHints);
    out.indexHints = lowerIndexHints(t.indexHints);
    out.sqlServerHints = lowerSqlServerHints(t.sqlServerHints);
    out.sampling = t.sampling;
    if (t.tiDbSnapshot) {
      out.tiDbSnapshot = t.tiDbSnapshot;
      m.catalogChecked = false;
      auto &timestamp = out.tiDbSnapshot->timestamp;
      timestamp = ids.at(timestamp);
      bind(m, timestamp, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (t.snowflakeTimeTravel) {
      out.snowflakeTimeTravel = t.snowflakeTimeTravel;
      auto &snapshot = *out.snowflakeTimeTravel;
      snapshot.value = ids.at(snapshot.value);
      if (validateSnowflakeSnapshotExpression(c, m, snapshot))
        bind(m, snapshot.value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (t.hsqlDbHistory) {
      auto history = std::make_shared<HsqlDbHistoricalRead>(*t.hsqlDbHistory);
      const auto noRelations = std::make_shared<const Shape>();
      const auto bindBound = [&](ExprId &bound) {
        if (!bound) return;
        bound = ids.at(bound);
        bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
      };
      bindBound(history->lower);
      bindBound(history->upper);
      out.hsqlDbHistory = std::move(history);
    }
    if (t.netezzaTimeTravel) {
      out.netezzaTimeTravel = t.netezzaTimeTravel;
      const auto noRelations = std::make_shared<const Shape>();
      const auto bindBound = [&](ExprId &bound) {
        if (!bound) return;
        bound = ids.at(bound);
        bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
      };
      bindBound(out.netezzaTimeTravel->lower);
      bindBound(out.netezzaTimeTravel->upper);
    }
    if (t.oracleFlashback) {
      out.oracleFlashback = t.oracleFlashback;
      const auto noRelations = std::make_shared<const Shape>();
      const auto bindBound = [&](ExprId &bound) {
        if (!bound) return;
        bound = ids.at(bound);
        auto &value = m.expressions.at(bound);
        if (value.kind == ExprKind::Name && value.name.size() >= 2 && value.name.size() <= 3 &&
            value.name[value.name.size() - 2] == "DBMS_FLASHBACK" &&
            value.name.back() == "GET_SYSTEM_CHANGE_NUMBER" &&
            (value.name.size() == 2 || value.name.front() == "SYS")) {
          value.kind = ExprKind::Call;
          value.routineResolved = true;
          value.routineKind = RoutineKind::Scalar;
        } else {
          bind(m, bound, {}, false, ctes, {}, pendingQueries, noRelations);
        }
      };
      if (out.oracleFlashback->asOf) bindBound(out.oracleFlashback->asOf->value);
      if (out.oracleFlashback->versions) {
        bindBound(out.oracleFlashback->versions->lower);
        bindBound(out.oracleFlashback->versions->upper);
      }
    }
    out.finalRead = t.finalRead;
    out.clickHouseSampling = t.clickHouseSampling;
    out.postgresFunction=t.postgresFunction;
    out.inferredFunctionAlias=t.inferredFunctionAlias;
    out.sourceLateralKeyword=t.sourceLateralKeyword;
    if(t.postgresFunction!=PostgresRowFunction::None)
      out.sourceFunctionColumnAliases=t.functionColumnAliases;
    if (t.ordinalityColumn)
      out.ordinalityColumn=identifier(c,*t.ordinalityColumn);
    const bool explicitLateral = t.lateralLeft && !t.jsonTable && !t.postgresTableFunction &&
                                 !t.postgresJsonTable && !t.oracleRowSource && !t.trinoUnnest &&
                                 !t.googleSqlUnnest && !t.sparkGenerator && !t.firebirdProcedure && !t.snowflakeFlatten &&
                                 !t.redshiftSuperSource &&
                                 !t.couchbaseSource;
    out.join = explicitLateral && t.join == JoinKind::Inner ? JoinKind::Cross : t.join;
    out.condition = explicitLateral ? 0 : ids[t.condition];
    const auto *cte = out.name.size() == 1 && !t.clickHouseMerge && !out.oracleDatabaseLink && !out.informixLocation &&
        !(out.couchbaseSource && out.couchbaseSource->nameSpace)
        ? ctes.find(cteKey(out.name.front())) : nullptr;
    if (!fabricCteDefinitions.empty() && !cte && out.name.size() == 1 &&
        std::find(fabricCteDefinitions.begin(), fabricCteDefinitions.end(), cteKey(out.name.front())) !=
            fabricCteDefinitions.end())
      c.report(DiagnosticCode::UnsupportedSyntax, out.sourceNameOrigin, "recursive CTEs are unavailable in Fabric Warehouse");
    if (t.snowflakeTimeTravel && cte)
      c.report(DiagnosticCode::InvalidQueryShape, t.snowflakeTimeTravel->origin,
               "Snowflake Time Travel cannot be applied to a common table expression");
    if (t.doltRevision) {
      out.doltRevision = t.doltRevision;
      auto &revision = *out.doltRevision;
      revision.expression = ids.at(revision.expression);
      revision.ignoredOnCte = cte != nullptr;
      if (!cte) {
        m.catalogChecked = false;
        bind(m, revision.expression, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
    }
    if (out.couchbaseSource && out.couchbaseSource->expression) {
      const auto &source = *out.couchbaseSource;
      auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : visible) index += tableOffset;
      const auto shape = shapeForTables(m, visible);
      bind(m, source.expression, visible, false, ctes, outer, pendingQueries, shape);
      if (out.alias.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                 "Couchbase SQL++ expression row sources require a name or alias");
      } else {
        auto definition = std::make_shared<TableDefinition>();
        definition->name = out.alias;
        definition->complete = definition->arityKnown = false;
        definition->columns.push_back({out.alias, ValueType::Unknown});
        chargeColumns(1);
        out.definition = std::move(definition);
      }
      m.catalogChecked = false;
    } else if (out.couchbaseSource && out.couchbaseSource->nameSpace == "system") {
      m.catalogChecked = false;
    } else if (t.clickHouseMerge) {
      out.clickHouseMerge = t.clickHouseMerge;
      auto &merge = *out.clickHouseMerge;
      if (merge.database) merge.database = ids.at(merge.database);
      merge.tablePattern = ids.at(merge.tablePattern);
      // Only the server can enumerate the tables selected by this pattern.
      // A cached physical table called merge is unrelated to this source.
      m.catalogChecked = false;
    } else if (t.drillFileRead) {
      out.drillFileRead = t.drillFileRead;
      TableDefinition file;
      file.name = out.alias.empty() ? out.name.back() : out.alias;
      // The file can supply further columns even when conversion properties
      // are strict. Inline types establish only the written fields.
      file.complete = file.arityKnown = false;
      for (const auto &field : t.drillFileRead->fields) {
        const auto resolved = resolveDeclaredType(*field.type, activeProfile(), TypeUse::Declaration);
        if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, field.type->origin, resolved.error);
        auto type = resolved.type;
        type.nullability = field.notNull ? Nullability::NotNull : Nullability::Nullable;
        file.columns.push_back({field.name, valueCategory(type), std::make_shared<const SqlType>(std::move(type)),
                                field.notNull, true});
      }
      chargeColumns(file.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(file));
      m.catalogChecked = false;
    } else if (t.spannerChangeRead) {
      auto read = std::make_shared<SpannerChangeRead>(*t.spannerChangeRead);
      const auto postgres = c.options.extension == SqlExtension::SpannerPostgres;
      const auto stream = postgres ? std::vector<std::string>{"public", read->stream}
                                   : std::vector<std::string>{read->stream};
      const auto present = catalog && catalog->current()
          ? catalog->spannerChangeStreamPresence(names, stream) : std::nullopt;
      read->streamKnown = present.value_or(false);
      if (!present) m.catalogChecked = false;
      if (present == false)
        c.report(DiagnosticCode::UnknownRoutine, out.sourceNameOrigin,
                 "Spanner change stream was dropped earlier: " + read->stream);
      for (auto &argument : read->arguments)
        argument.expression = ids.at(argument.expression);
      out.spannerChangeRead = std::move(read);
      auto definition = spannerChangeReadShape(out, c.dialect);
      chargeColumns(definition.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
    } else if (t.sqliteJsonWalk) {
      if (cte ||
          (catalog && catalog->tableLookupComplete(names, out.name) && catalog->findTable(names, out.name)))
        c.report(DiagnosticCode::InvalidQueryShape, t.range,
                 "a deployed table or CTE shadows this SQLite JSON row source");
      out.sqliteJsonWalk = t.sqliteJsonWalk;
      for (auto &argument : out.sqliteJsonWalk->arguments) argument = ids.at(argument);
      auto output = sqliteJsonWalkOutput(out.alias.empty() ? out.name.back() : out.alias);
      chargeColumns(output.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(output));
    } else if (t.derbyTableFunction) {
      out.derbyTableFunction = ids.at(t.derbyTableFunction);
      auto &call = m.expressions.at(out.derbyTableFunction);
      auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : visible) index += tableOffset;
      const auto scope = shapeForTables(m, visible);
      for (const auto argument : call.operands)
        bind(m, argument, visible, false, ctes, outer, pendingQueries, scope);
      auto result = derbyTableFunctionOutput(call);
      if (!result.complete) m.catalogChecked = false;
      chargeColumns(result.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(result));
    } else if (t.firebirdProcedure) {
      out.firebirdProcedure = t.firebirdProcedure;
      auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : visible) index += tableOffset;
      const auto scope = shapeForTables(m, visible);
      for (auto &argument : out.firebirdProcedure->arguments) {
        argument = ids.at(argument);
        bind(m, argument, visible, false, ctes, outer, pendingQueries, scope);
      }
      const auto &procedure = *out.firebirdProcedure;
      auto shape = firebirdProcedureOutput(out.name, procedure.arguments.size(), procedure.origin, true);
      if (shape) {
        chargeColumns(shape->columns.size());
        out.definition = std::make_shared<const TableDefinition>(std::move(*shape));
      }
    } else if (t.sparkGenerator) {
      bindSparkGenerator(m, s, t, out, ids, tableOffset, ctes, outer, pendingQueries);
    } else if (t.redshiftSuperSource) {
      bindRedshiftSuperSource(m, s, t, out, ids.at(t.redshiftSuperSource->input), tableOffset, ctes, outer, pendingQueries);
    } else if (t.googleSqlUnnest) {
      bindGoogleSqlUnnest(m, s, t, out, ids[t.googleSqlUnnest->expression], tableOffset, ctes, outer, pendingQueries);
    } else if (t.trinoUnnest) {
      auto function = std::make_shared<ModelTrinoUnnest>();
      function->syntax = *t.trinoUnnest;
      function->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : function->argumentTables) index += tableOffset;
      const auto shape = shapeForTables(m, function->argumentTables);
      const bool restrictLeft = t.join == JoinKind::Right || t.join == JoinKind::Full;
      std::unordered_set<std::size_t> forbiddenTables;
      if (restrictLeft && t.lateralLeft) {
        for (const auto table : lateralInputs(s, t.lateralLeft, m.tables.size() - tableOffset))
          forbiddenTables.insert(table + tableOffset);
      }
      TableDefinition definition;
      definition.name = out.alias;
      for (auto &argument : function->syntax.arguments) {
        argument = ids.at(argument);
        bind(m, argument, function->argumentTables, false, ctes, outer, pendingQueries, shape);
        validateRowSourceArgument(m, argument, forbiddenTables);
        auto type = earlyRowSourceType(m, argument);
        auto fields = trinoUnnestFields(type);
        if (fields.empty()) {
          definition.arityKnown = definition.complete = false;
        } else if (definition.arityKnown) {
          if (fields.size() > c.options.limits.columnsPerQuery - definition.columns.size())
            limit("Trino UNNEST output column limit exceeded");
          definition.columns.insert(definition.columns.end(),
                                    std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
        }
      }
      if (function->syntax.withOrdinality && definition.arityKnown) {
        if (definition.columns.size() == c.options.limits.columnsPerQuery)
          limit("Trino UNNEST output column limit exceeded");
        definition.columns.push_back({{}, ValueType::Integer, std::make_shared<const SqlType>(trinoOrdinalityType())});
      }
      if (!t.columnAliases.empty()) {
        out.columnAliases = qualified(c, t.columnAliases);
        applyDerivedColumnAliases(definition, out.columnAliases,
            {t.columnAliases.front().range.begin, t.columnAliases.back().range.end});
      }
      chargeColumns(definition.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      out.trinoUnnest = std::move(function);
    } else if (t.snowflakeFlatten) {
      auto flatten = std::make_shared<ModelSnowflakeFlatten>();
      flatten->syntax = *t.snowflakeFlatten;
      flatten->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : flatten->argumentTables) index += tableOffset;
      const auto shape = shapeForTables(m, flatten->argumentTables);
      auto &input = flatten->syntax.input;
      input = ids.at(input);
      bind(m, input, flatten->argumentTables, false, ctes, outer, pendingQueries, shape);
      validateRowSourceArgument(m, input, {}, "Snowflake FLATTEN");
      if (auto &path = flatten->syntax.path; path) {
        path = ids.at(path);
        bind(m, path, {}, false, ctes, {}, pendingQueries, shapeForTables(m, {}));
      }
      TableDefinition output;
      output.name = out.alias.empty() ? out.name.back() : out.alias;
      for (const auto &[name, declaration] : {std::pair{"SEQ", "NUMBER(38,0)"}, {"KEY", "VARCHAR"},
                                             {"PATH", "VARCHAR"}, {"INDEX", "NUMBER(38,0)"},
                                             {"VALUE", "VARIANT"}, {"THIS", "VARIANT"}}) {
        auto type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Snowflake), declaration).value_or(SqlType{});
        type.nullability = Nullability::Nullable;
        output.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
      }
      if (!t.columnAliases.empty()) { out.columnAliases = qualified(c, t.columnAliases); applyDerivedColumnAliases(output, out.columnAliases, {t.columnAliases.front().range.begin, t.columnAliases.back().range.end}); } chargeColumns(output.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(output));
      out.snowflakeFlatten = std::move(flatten);
    } else if (t.h2RowFunction) {
      const auto &source = *t.h2RowFunction;
      auto &function = out.h2RowFunction.emplace();
      function.kind = source.kind;
      function.arguments = source.arguments;
      function.withOrdinality = source.withOrdinality;
      function.rangeSchema = source.rangeSchema;
      function.origin = source.origin;
      TableDefinition output;
      output.name = out.alias.empty() ? out.name.back() : out.alias;
      using Kind = H2RowFunctionKind;
      const auto newColumn = [&](std::string name, const std::string &typeText) {
        auto type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::H2), typeText).value_or(SqlType{});
        type.nullability = Nullability::Nullable;
        output.columns.push_back({std::move(name), valueCategory(type),
            std::make_shared<const SqlType>(std::move(type))});
      };
      if (h2TypedTable(function.kind)) {
        std::set<std::string> names;
        for (const auto &column : source.columns) {
          auto name = identifier(c, column.name);
          if (!names.insert(name).second)
            c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate H2 table column: " + name);
          auto type = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c, *column.type));
          auto resolved = resolveDeclaredType(*type, activeProfile(), TypeUse::Declaration);
          if (!resolved.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, type->origin, resolved.error);
          resolved.type.nullability = Nullability::Nullable;
          output.columns.push_back({name, valueCategory(resolved.type),
              std::make_shared<const SqlType>(std::move(resolved.type))});
          function.columns.push_back({std::move(name), std::move(type), column.origin});
        }
      } else if (function.kind == Kind::Unnest) {
        for (std::size_t index = 0; index < function.arguments.size(); ++index) {
          if (output.columns.size() >= c.options.limits.columnsPerQuery)
            limit("H2 row function output column budget exceeded");
          output.columns.push_back({"C" + std::to_string(index + 1), ValueType::Unknown});
        }
        if (function.withOrdinality) newColumn("NORD", "INTEGER");
      } else {
        newColumn("X", "BIGINT");
      }
      if (!t.columnAliases.empty()) {
        out.columnAliases = qualified(c, t.columnAliases);
        const SourceRange aliasRange{t.columnAliases.front().range.begin, t.columnAliases.back().range.end};
        if (out.columnAliases.size() != output.columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, aliasRange,
                   "H2 row function aliases must match its output column count");
        else
          applyDerivedColumnAliases(output, out.columnAliases, aliasRange);
      }
      chargeColumns(output.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(output));
      const auto noRelations = std::make_shared<const Shape>();
      for (auto &argument : function.arguments) {
        argument = ids.at(argument);
        bind(m, argument, {}, false, ctes, {}, pendingQueries, noRelations);
      }
    } else if (t.postgresJsonTable) {
      const auto &syntax = *t.postgresJsonTable;
      auto structure = std::make_shared<ModelPostgresJsonTable>();
      structure->document = ids.at(syntax.document);
      structure->format = syntax.format;
      structure->path = syntax.path;
      if (syntax.pathName) structure->pathName = identifier(c, *syntax.pathName);
      structure->onError = syntax.onError;
      structure->onError.fallback = ids.at(syntax.onError.fallback);
      structure->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : structure->argumentTables) index += tableOffset;
      const auto shape = shapeForTables(m, structure->argumentTables);
      const auto bindArgument = [&](ExprId id) {
        if (id) bind(m, id, structure->argumentTables, false, ctes, outer, pendingQueries, shape);
      };
      bindArgument(structure->document);
      for (const auto &argument : syntax.passing) {
        const auto id = ids.at(argument.value);
        bindArgument(id);
        structure->passing.push_back({{identifier(c, argument.declaration.name), argument.declaration.format}, id});
      }
      bindArgument(structure->onError.fallback);
      TableDefinition output;
      output.name = out.alias.empty() ? out.name.back() : out.alias;
      std::set<std::string> seen;
      if (structure->pathName) seen.insert(*structure->pathName);
      structure->columns = postgresJsonTableColumns(syntax.columns, ids, output, seen, false);
      const auto bindDefaults = [&](const auto &walk, const auto &columns) -> void {
        for (const auto &column : columns) {
          bindArgument(column.onEmpty.fallback);
          bindArgument(column.onError.fallback);
          if (!column.children.empty()) walk(walk, column.children);
        }
      };
      bindDefaults(bindDefaults, structure->columns);
      if (!t.columnAliases.empty()) {
        out.columnAliases = qualified(c, t.columnAliases);
        applyDerivedColumnAliases(output, out.columnAliases, t.range);
      }
      out.definition = std::make_shared<const TableDefinition>(std::move(output));
      out.postgresJsonTable = std::move(structure);
    } else if (t.jsonTable) {
      auto structure = std::make_shared<ModelJsonTable>();
      structure->document = ids.at(t.jsonTable->document);
      structure->path = t.jsonTable->path;
      if (t.lateralLeft)
        structure->documentTables = lateralInputs(s, t.lateralLeft, m.tables.size());
      TableDefinition output;
      output.name = out.alias;
      std::set<std::string> seen;
      structure->columns = jsonTableColumns(t.jsonTable->columns, output, seen, false);
      out.definition = std::make_shared<const TableDefinition>(std::move(output));
      out.jsonTable = std::move(structure);
      const auto &visible = out.jsonTable->documentTables;
      bind(m, out.jsonTable->document, visible, false, ctes, outer, pendingQueries, shapeForTables(m, visible));
    } else if (t.oracleRowSource) {
      auto row = std::make_shared<ModelOracleRowSource>();
      row->syntax = *t.oracleRowSource;
      row->syntax.value = ids.at(row->syntax.value);
      row->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : row->argumentTables) index += tableOffset;
      const auto shape = shapeForTables(m, row->argumentTables);
      bind(m, row->syntax.value, row->argumentTables, false, ctes, outer, pendingQueries, shape,
           1, false, false, false, false, true);
      TableDefinition definition;
      definition.name = out.alias;
      definition.complete = definition.arityKnown = false;
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.catalogChecked = false;
      out.oracleRowSource = std::move(row);
    } else if (t.postgresTableFunction) {
      auto function = std::make_shared<ModelPostgresTableFunction>();
      function->rowsFrom = t.postgresTableFunction->rowsFrom;
      function->withOrdinality = t.postgresTableFunction->withOrdinality;
      function->argumentTables = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : function->argumentTables) index += tableOffset;
      const auto scope = shapeForTables(m, function->argumentTables);
      for (const auto &member : t.postgresTableFunction->members) {
        auto &item = function->members.emplace_back();
        item.call = ids.at(member.call);
        bind(m, item.call, function->argumentTables, false, ctes, outer, pendingQueries, scope,
             1, false, false, false, false, true);
        for (const auto &column : member.columns)
          item.columns.push_back({identifier(c, column.name), lowerTypeSpec(c, column.type), column.origin});
      }
      auto definition = postgresFunctionOutput(m, out, *function);
      if (!t.columnAliases.empty()) {
        out.columnAliases = qualified(c, t.columnAliases);
        applyDerivedColumnAliases(definition, out.columnAliases, t.range);
      }
      chargeColumns(definition.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      out.postgresTableFunction = std::move(function);
    } else if (t.sqlServerFunction) {
      auto function = std::make_shared<ModelSqlServerTableFunction>();
      function->kind = t.sqlServerFunction->kind;
      if (const auto &source = t.sqlServerFunction->fullText) {
        auto &target = function->fullText.emplace();
        target.relation = qualified(c, source->relation);
        target.relationOrigin = source->relationOrigin;
        target.target = source->target;
        target.language = source->language;
        target.limit = source->limit;
        for (const auto &column : source->columns)
          target.columns.push_back({identifier(c, column.name), column.origin});
      }
      if (t.lateralLeft)
        function->argumentTables = lateralInputs(s, t.lateralLeft, m.tables.size());
      const auto argumentShape = shapeForTables(m, function->argumentTables);
      if (t.sqlServerFunction->xmlReceiver) {
        function->xmlReceiver = ids.at(t.sqlServerFunction->xmlReceiver);
        bind(m, function->xmlReceiver, function->argumentTables, false, ctes, outer, pendingQueries, argumentShape);
      } else if (function->kind == SqlServerRowFunction::UserDefined && t.name.size() >= 2 &&
                 asciiUpper(identifier(c, t.name.back())) == "NODES") {
        bindSqlServerXmlRowReceiver(m, out, *function, t, argumentShape, outer);
      }
      for (const auto argument : t.sqlServerFunction->arguments) {
        const auto id = ids.at(argument);
        function->arguments.push_back(id);
        bind(m, id, function->argumentTables, false, ctes, outer, pendingQueries, argumentShape);
      }
      for (const auto &column : t.sqlServerFunction->columns)
        function->columns.push_back({identifier(c, column.name), lowerTypeSpec(c, column.type),
                                     ids.at(column.path), column.asJson, column.origin});
      auto definition = sqlServerFunctionOutput(m, out, *function, t.range);
      if (!t.columnAliases.empty()) {
        for (const auto &name : t.columnAliases) out.columnAliases.push_back(identifier(c, name));
        applyDerivedColumnAliases(definition, out.columnAliases, t.range);
      }
      if (function->kind == SqlServerRowFunction::XmlNodes && (out.alias.empty() || out.columnAliases.size() != 1))
        c.report(DiagnosticCode::InvalidQueryShape, t.range,
                 "the XML nodes method requires a table alias and one output column alias");
      chargeColumns(definition.columns.size());
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      out.sqlServerFunction = std::move(function);
    } else if (t.query) {
      auto frames = outer;
      if (t.lateralLeft || t.lateralOuter) {
        auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
        for (auto &index : visible) index += tableOffset;
        auto shape = shapeForTables(m, visible);
        frames.push_back({&m, std::move(visible), std::move(shape)});
      }
      out.query = run(syntaxQuery(c, t.query), ctes, std::move(frames), nullptr, false, false,
                      s.mySqlQueryGroup ? mySqlQueryCtes : nullptr);
      auto definition = output(c.model.queries[out.query - 1], OutputUse::Relation);
      if (out.ordinalityColumn) {
        chargeColumns(1);
        SqlType type;
        type.family=TypeFamily::Integer;
        type.bits=64;
        type.unsignedInteger=false;
        type.nullability=Nullability::NotNull;
        definition.columns.push_back({*out.ordinalityColumn,ValueType::Integer,
                                      std::make_shared<const SqlType>(std::move(type)),true});
      }
      if (!t.columnAliases.empty()) {
        outputUsage.declaration(out.query, t.columnAliases);
        chargeColumns(t.columnAliases.size());
        for (const auto &name : t.columnAliases) {
          out.columnAliases.push_back(identifier(c, name));
          out.columnAliasOrigins.push_back(name.range);
        }
        applyDerivedColumnAliases(definition, out.columnAliases, t.range);
      }
      applySqliteBooleanOutputNames(definition);
      deduplicateDuckDbColumns(definition);
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
    } else if (t.sqlServerTableVariable) {
      out.definition = sqlServerLocalTable(names, out.name.front());
      if (out.definition) {
        chargeColumns(out.definition->columns.size());
      } else if (names.sqlServerTablesComplete) {
        c.report(DiagnosticCode::UnknownTable, out.sourceNameOrigin,
                 "table variable is not declared in this batch: " + out.name.front());
      }
    } else if (names.sqlServerTriggerTable && sqlServerTriggerRowsetName(out.name)) {
      const auto &subject = *names.sqlServerTriggerTable;
      chargeColumns(subject.columns.size());
      // The subject supplies the shape, not the physical table identity or indexes.
      auto rows = std::make_shared<TableDefinition>();
      rows->name = out.name.front();
      rows->columns = subject.columns;
      rows->complete = subject.complete;
      rows->arityKnown = subject.arityKnown;
      out.sqlServerTriggerRowset = true;
      out.definition = std::move(rows);
    } else if (cte) {
      if (out.tiDbSnapshot)
        c.report(DiagnosticCode::InvalidQueryShape, out.tiDbSnapshot->origin,
                 "TiDB ignores AS OF TIMESTAMP on CTE references; apply it inside the CTE");
      if (out.oracleFlashback)
        c.report(DiagnosticCode::UnsupportedSyntax, out.oracleFlashback->origin,
                 "Oracle flashback on a CTE reference has no reliable historical row-source semantics");
      if (!out.partitionSelection.empty())
        c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                 "partition selection requires a physical table");
      out.query = cte->query;
      out.definition = cte->table;
      out.workingTableOf = cte->recursiveOwner;
      out.cteMaterialization = cte->materialization;
      if (cte->derbyTransition)
        out.pseudo = true;
      else if (!cte->query && !dialectSemanticTraits(c.dialect).isMariaDb)
        c.report(DiagnosticCode::UnsupportedSyntax, t.range,
                 "CTE reference precedes its definition; recursive self reference requires a UNION step");
      else if (!cte->hasRows)
        c.report(DiagnosticCode::InvalidQueryShape,t.range,
                 "a data-modifying CTE needs RETURNING to be used as a row source");
      else if (cte->recursiveOwner && cte->recursiveMember != m.id && !dialectSemanticTraits(c.dialect).isMariaDb)
        c.report(DiagnosticCode::UnsupportedSyntax, t.range,
                 "recursive working table must be a direct input of the recursive SELECT");
    } else if (dialectSemanticTraits(c.dialect).isIoTDbTree) {
      // A prefix may resolve to several devices. An unmatched path legally produces no rows.
      if (catalog && t.iotDbWildcards.empty()) {
        if (auto definition = catalog->findTable(names, out.name)) {
          definition->complete = false;
          definition->arityKnown = false;
          chargeColumns(definition->columns.size());
          out.definition = std::make_shared<const TableDefinition>(std::move(*definition));
        }
      }
      m.catalogChecked = false;
    } else if (out.oracleDatabaseLink || (out.informixLocation && out.informixLocation->server) ||
               names.informixDatabaseScope == InformixDatabaseScope::Remote ||
               names.informixDatabaseScope == InformixDatabaseScope::Closed) {
      // The local catalog, including its negative lookups, has no authority
      // over a remote relation's columns or existence.
      m.catalogChecked = false;
    } else if (!out.tiDbSnapshot && !out.doltRevision && !tiDbHistoricalRead(m.context.tiDbReadContext) &&
               !m.context.cockroachHistoricalRead) {
      // Historical rows can have a different schema from today's catalog.
      std::optional<TableDefinition> definition;
      std::optional<NameResolutionContext> informixDatabase;
      if (out.informixLocation && out.informixLocation->database) {
        informixDatabase = names;
        informixDatabase->database = *out.informixLocation->database;
      }
      const auto &lookupContext = informixDatabase ? *informixDatabase : names;
      // Keep the hole in the model for native printing. A different
      // database can assign a different default schema to the same login.
      const bool omittedSchema = dialectSemanticTraits(c.dialect).isSqlServer &&
                                 out.name.size() == 3 && out.name[1].empty();
      const auto resolved = omittedSchema ? sqlServerRelationCatalogName(out.name, names, catalog)
                                          : std::vector<std::string>{};
      const auto &lookupName = omittedSchema ? resolved : out.name;
      const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
      if (hasFeatureGrammar(activeProfile(), SqlFeature::OracleSynonym) || edb) {
        if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
          auto resolved = edb ? script->resolveEdbRelation(names, out.name)
                              : script->resolveOracleRelation(names, out.name);
          definition = std::move(resolved.table);
          out.oracleSynonym = resolved.synonym;
        } else if (catalog) {
          definition = catalog->findTable(names, out.name);
        }
        // Resolve the public Oracle DUAL synonym only after catalog objects
        // and explicit synonyms. A private synonym can shadow it, even when
        // its target is broken or remote. Do not rewrite the source name.
        if (c.options.extension == SqlExtension::None && catalog && !definition && out.oracleSynonym == OracleSynonymResolution::None &&
            !out.name.empty() && out.name.back() == "DUAL" &&
            ((out.name.size() == 2 && out.name.front() == "SYS") ||
             (out.name.size() == 1 && catalog->tableLookupComplete(names, out.name)))) {
          definition.emplace();
          definition->database = names.database;
          definition->schema = "SYS";
          definition->name = "DUAL";
          definition->columns.push_back({"DUMMY", ValueType::String});
        }
      } else if (omittedSchema && lookupName.empty()) {
        m.catalogChecked = false;
      } else if (catalog) {
        definition = catalog->findTable(lookupContext, lookupName);
      }
      if (!definition && informixDatabase) m.catalogChecked = false;
      const bool ivoryDual = c.options.extension == SqlExtension::IvorySql &&
          !out.name.empty() && out.name.back() == "dual" &&
          ((out.name.size() == 1 && names.ivorySqlMode == IvorySqlMode::Oracle) ||
           (out.name.size() == 2 && out.name.front() == "sys"));
      const bool edbDual = c.options.extension == SqlExtension::EdbAdvancedServer &&
          !out.name.empty() && out.name.back() == "dual" &&
          (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "sys"));
      if (!definition && (ivoryDual || edbDual)) {
        definition.emplace();
        definition->name = "dual";
        definition->columns.push_back({"dummy", ValueType::String});
      }
      if (!definition && dialectSemanticTraits(c.dialect).isH2 && !out.name.empty()) {
        const bool dual = out.name.size() == 1 && out.name.front() == "DUAL";
        const bool db2Dummy = supportsH2ModeFeature(c.options.extension, H2ModeFeature::DummyTable) &&
            out.name.back() == "SYSDUMMY1" &&
            (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYSIBM"));
        if (dual || db2Dummy) {
          definition.emplace();
          if (out.name.size() == 2) definition->schema = out.name.front();
          definition->name = out.name.back();
        }
      }
      if (!definition && c.options.extension == SqlExtension::Dameng)
        resolveDamengBuiltinRelation(out.name, definition);
      if (!definition && dialectSemanticTraits(c.dialect).isSapHana &&
          !out.name.empty() && out.name.back() == "DUMMY" &&
          (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYS"))) {
        definition.emplace();
        definition->name = "DUMMY";
        definition->columns.push_back({"DUMMY", ValueType::String});
      }
      if (!definition && dialectSemanticTraits(c.dialect).isExasol && !out.name.empty() && out.name.back() == "DUAL" &&
          (out.name.size() == 1 || (out.name.size() == 2 && out.name.front() == "SYS"))) {
        definition.emplace();
        definition->database = names.database;
        definition->schema = "SYS";
        definition->name = "DUAL";
        definition->columns.push_back({"DUMMY", ValueType::Null});
      }
      if (!definition && dialectSemanticTraits(c.dialect).isFirebird && out.name.size() == 1 &&
          out.name.front() == "RDB$DATABASE") {
        definition.emplace();
        definition->name = out.name.front();
        // System column availability varies by server version.
        definition->complete = false;
        definition->arityKnown = false;
      }
      if (!definition && dialectSemanticTraits(c.dialect).isFirebird && s.kind == StatementKind::Select) {
        definition = firebirdProcedureOutput(out.name, 0, out.sourceNameOrigin, false);
        if (definition) out.firebirdProcedure = FirebirdProcedureSource{{}, out.sourceNameOrigin};
      }
      if (!definition && dialectSemanticTraits(c.dialect).isSqlite) {
        const auto kind = sqliteJsonWalkRelation(out.name);
        if (kind && sqliteJsonWalkAvailable(c.options, *kind)) {
          out.sqliteJsonWalk = SqliteJsonWalk{*kind, {}, false, t.range};
          definition = sqliteJsonWalkOutput(out.alias.empty() ? out.name.back() : out.alias);
        }
      }
      if (definition && out.couchbaseSource &&
          (definition->name != out.name.back() ||
           (out.name.size() == 3 && (definition->database != out.name[0] || definition->schema != out.name[1]))))
        definition.reset();
      if (definition) {
        if (out.couchbaseSource) {
          definition->complete = definition->arityKnown = false;
          m.catalogChecked = false;
        }
        chargeColumns(definition->columns.size());
        out.definition =
            std::make_shared<const TableDefinition>(std::move(*definition));
      }
      using Synonym = OracleSynonymResolution;
      if (out.oracleSynonym == Synonym::Remote || out.oracleSynonym == Synonym::Unresolved ||
          out.oracleSynonym == Synonym::Provisional) m.catalogChecked = false;
      if (out.oracleSynonym == Synonym::Broken)
        c.report(DiagnosticCode::UnknownTable, out.sourceNameOrigin,
                 edb ? "EDB synonym target is not a visible relation" : c.options.extension == SqlExtension::Dameng ? "Dameng synonym target is no longer available" : "Oracle synonym target is no longer available");
      else if (out.oracleSynonym == Synonym::Cycle)
        c.report(DiagnosticCode::InvalidQueryShape, out.sourceNameOrigin,
                 edb ? "circular EDB synonym resolution" : "circular Oracle synonym resolution");
      else if (out.oracleSynonym == Synonym::DepthLimit)
        c.report(DiagnosticCode::ResourceLimit, out.sourceNameOrigin,
                 "synonym chain exceeds the local resolution limit");
      else if (out.oracleSynonym == Synonym::None && catalog && !out.definition &&
               (!omittedSchema || !lookupName.empty()) && !(s.rowPolicy && s.rowPolicy->ifExists) &&
               catalog->tableLookupComplete(lookupContext, lookupName))
        c.report(DiagnosticCode::UnknownTable,
                 t.name.empty() ? t.range : out.sourceNameOrigin,
                 "table not found in supplied catalog snapshot");
      if (out.definition && out.definition->mysqlNdbEngine == true && !out.partitionSelection.empty())
        c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                 "explicit partition selection is unavailable on NDB tables");
      if (out.definition && out.definition->kind == ObjectKind::View && !out.partitionSelection.empty())
        c.report(DiagnosticCode::InvalidQueryShape, t.partitionSelectionRange,
                 "partition selection is unavailable on views");
    }
    if (dialectSemanticTraits(c.dialect).isPostgres && !t.name.empty() && !t.query &&
        !t.columnAliases.empty() && out.columnAliases.empty()) {
      renamePostgresRelationColumns(t, out);
      if (out.columnAliases.size() == t.columnAliases.size())
        for (const auto &name : t.columnAliases) out.columnAliasOrigins.push_back(name.range);
      if (!out.definition->complete) m.catalogChecked = false;
    }
    if (out.hsqlDbHistory) {
      const auto &definition = out.definition;
      if (out.query || (definition && definition->kindKnown && definition->kind != ObjectKind::Table))
        c.report(DiagnosticCode::InvalidQueryShape, out.hsqlDbHistory->origin,
                 "HyperSQL FOR SYSTEM_TIME requires a versioned base table");
      else if (definition && (definition->sessionTemporary ||
                 (definition->hsqlDbTemporal && definition->hsqlDbTemporal->versioned == false)))
        c.report(DiagnosticCode::InvalidQueryShape, out.hsqlDbHistory->origin,
                 "HyperSQL FOR SYSTEM_TIME requires SYSTEM VERSIONING");
      else if (!definition || !definition->hsqlDbTemporal || !definition->hsqlDbTemporal->versioned)
        m.catalogChecked = false;
    }
    if (out.netezzaTimeTravel) {
      const auto range = out.netezzaTimeTravel->origin;
      if (out.query || (out.definition && out.definition->kindKnown &&
                        out.definition->kind != ObjectKind::Table)) {
        c.report(DiagnosticCode::InvalidQueryShape, range, "Netezza time travel requires a base table");
      } else if (out.definition && (out.definition->sessionTemporary ||
                                    out.definition->netezzaRetentionDays == 0)) {
        c.report(DiagnosticCode::InvalidQueryShape, range, "Netezza time travel requires history retention");
      } else if (out.definition) {
        auto definition = *out.definition;
        auto addColumn = [&](const char *name, Nullability nullability) {
          if (std::any_of(definition.columns.begin(), definition.columns.end(),
                          [&](const auto &column) { return column.name == name; })) return;
          SqlType timestamp;
          timestamp.family = TypeFamily::Timestamp;
          timestamp.timeZone = TimeZoneKind::Without;
          timestamp.nullability = nullability;
          definition.columns.push_back({name, ValueType::Unknown,
              std::make_shared<const SqlType>(std::move(timestamp)), nullability == Nullability::NotNull, true});
          definition.columns.back().writable = false;
        };
        chargeColumns(2);
        addColumn("_SYS_START", Nullability::NotNull);
        addColumn("_SYS_END", Nullability::Nullable);
        out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      }
    }
    if (const auto &view = out.ydbIndexView) {
      if (out.query || (out.definition && out.definition->kindKnown &&
                        out.definition->kind != ObjectKind::Table))
        c.report(DiagnosticCode::InvalidQueryShape, view->origin, "YDB VIEW requires a base table access path");
      else if (view->index && out.definition && out.definition->ydbIndexes &&
               !out.definition->ydbIndexes->count(*view->index))
        c.report(DiagnosticCode::InvalidQueryShape, view->nameOrigin, "unknown YDB secondary index: " + *view->index);
    }
    if (out.definition && out.definition->verticaProjectionEnabled == false)
      c.report(DiagnosticCode::InvalidQueryShape, out.sourceNameOrigin,
               "this Vertica projection was disabled earlier in the script");
    if (!out.sqlServerHints.empty())
      validateSqlServerTableHints(c, t, out, tableOffset && m.tables.empty() ? s.kind : StatementKind::Select, catalog, names);
    if (out.cockroachHints && !out.query && !out.name.empty() &&
        (!out.definition || out.definition->kind != ObjectKind::View)) {
      // A partial catalog cannot disprove an index. Only use an explicit
      // DROP/RENAME from this script, scoped to the resolved owner.
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
        auto owner = out.name;
        if (out.definition && !out.definition->name.empty() && !out.definition->schema.empty())
          owner = {out.definition->database, out.definition->schema, out.definition->name};
        for (const auto &hint : out.cockroachHints->items) {
          checkStop(c);
          const auto *name = std::get_if<std::string>(&hint.index);
          if (!name || (hint.kind == CockroachHintKind::ForceIndex && *name == "primary")) continue;
          if (script->cockroachIndexRemoved(names, owner, *name))
            c.report(DiagnosticCode::InvalidQueryShape, hint.indexOrigin, "当前脚本已删除或重命名该索引：" + *name);
        }
      }
    }
    if (!out.indexHints.empty()) {
      const auto &first = out.indexHints.front();
      if (first.kind == IndexHintKind::IndexedBy && (out.query ||
          (out.definition && out.definition->kind == ObjectKind::View)))
        c.report(DiagnosticCode::InvalidQueryShape, first.origin,
                 "INDEXED BY requires a physical table with the specified index");
      if (dialectSemanticTraits(c.dialect).isMySqlOrMariaDb) {
        std::optional<IndexHintKind> access;
        for (const auto &hint : out.indexHints) {
          if (hint.kind != IndexHintKind::Use && hint.kind != IndexHintKind::Force) continue;
          if (access && *access != hint.kind) {
            c.report(DiagnosticCode::InvalidQueryShape, hint.origin,
                     "USE INDEX and FORCE INDEX cannot be combined on the same table");
            break;
          }
          access = hint.kind;
        }
      }
    }
    if (t.sampling && (out.query || out.jsonTable ||
        (out.definition && out.definition->kind!=ObjectKind::Table &&
         out.definition->kind!=ObjectKind::MaterializedView)))
      c.report(DiagnosticCode::InvalidQueryShape,t.range,
               "TABLESAMPLE requires a table or materialized view");
    if (t.rowMatch) {
      if (m.kind!=StatementKind::Select || t.pivot || t.unpivot)
        c.report(DiagnosticCode::UnsupportedSyntax,t.rowMatch->origin,
                 "MATCH_RECOGNIZE requires an independent SELECT relation");
      applyRowMatch(*t.rowMatch,out);
    }
    if (t.pivot) {
      if (m.targetTable == m.tables.size())
        c.report(DiagnosticCode::InvalidQueryShape, t.pivot->origin, "a PIVOT result is not a writable target");
      applyPivot(*t.pivot, ids, m, out);
    }
    if (t.unpivot) {
      if (m.targetTable==m.tables.size())
        c.report(DiagnosticCode::InvalidQueryShape,t.unpivot->origin,"an UNPIVOT result is not a writable target");
      applyUnpivot(*t.unpivot,ids,m,out);
    }
    if (out.couchbaseSource && out.couchbaseSource->keys) {
      auto visible = lateralTableInputs(s, t, m.tables.size() - tableOffset);
      for (auto &index : visible) index += tableOffset;
      bind(m, out.couchbaseSource->keys, visible, false, ctes, outer, pendingQueries, shapeForTables(m, visible));
    }
    const auto symbol = out.alias.empty() && !out.name.empty() ? out.name.back() : out.alias;
    if (dialectSemanticTraits(c.dialect).isCouchbaseSql && !symbol.empty() &&
        couchbaseOuterName(outer, symbol))
      c.report(DiagnosticCode::DuplicateAlias, t.range,
               "Couchbase SQL++ source name is already in an enclosing scope: " + symbol);
    for (const auto &existing : m.scope.tables) {
      if (symbol.empty() || existing.name != symbol) continue;
      const auto &previous = m.tables[existing.table];
      if (dialectSemanticTraits(c.dialect).isInformix && distinctInformixRelations(m, previous, out)) continue;
      if (names.olapCatalogs) {
        const auto first = detail::olapTablePath(previous, &names);
        const auto second = detail::olapTablePath(out, &names);
        if (!first.database.empty() && !second.database.empty() && !relationEquals(first.database, second.database))
          continue;
        if (!first.catalog.empty() && !second.catalog.empty() && !relationEquals(first.catalog, second.catalog))
          continue;
      }
      const auto left = detail::baseTableOwner(c.dialect, c.options.extension, previous);
      const auto right = detail::baseTableOwner(c.dialect, c.options.extension, out);
      if ((!left.empty() && !right.empty() && !relationEquals(left, right)) || (c.options.extension == SqlExtension::DuckDb && previous.alias.empty() && out.alias.empty() && previous.name.size() == 3 && out.name.size() == 3 && !relationEquals(previous.name.front(), out.name.front()))) continue;
      c.report(DiagnosticCode::DuplicateAlias, t.range, "duplicate table alias: " + symbol);
    }
    m.scope.tables.push_back({symbol, m.tables.size()});
    m.tables.push_back(std::move(out));
  }
}

void Lowering::lowerDdlSyntaxBlock(const SelectStatement &s, ModelSelect &m,
                                   const std::unordered_map<ExprId, ExprId> &ids,
                                   const std::shared_ptr<ModelTrigger> &trigger,
                                   const Ctes &ctes, PendingExpressions &pendingQueries) {
  if (s.ddl) {
    m.ddl = lowerDdl(c, s.kind, *s.ddl, ids);
    if (m.catalogChecked && isDorisGrammar(c.options.extension)) {
      const auto bindPolicy = [&](const std::shared_ptr<const DorisIndexOptions> &index) {
        if (!index || (index->type != DorisIndexType::Inverted && index->type != DorisIndexType::Implicit)) return;
        for (std::size_t i = 0; i < index->properties.size(); ++i) {
          checkStop(c);
          const auto key = asciiUpper(index->properties[i].first);
          if (key != "ANALYZER" && key != "NORMALIZER") continue;
          const auto kind = key == "ANALYZER" ? InspectionKind::DorisAnalyzers : InspectionKind::DorisNormalizers;
          const auto &name = index->properties[i].second;
          if (detail::dorisBuiltinName(detail::dorisPolicyKey(name), kind)) continue;
          const auto known = catalog->dorisIndexPolicyKind(name);
          const auto range = i < index->propertyRanges.size() ? index->propertyRanges[i] : index->propertiesRange;
          if (known && *known != kind)
            c.report(DiagnosticCode::InvalidQueryShape, range, "索引引用的组件类型与属性不匹配");
          else if (!known && catalog->dorisIndexPolicyRemoved(name))
            c.report(DiagnosticCode::InvalidQueryShape, range, "索引引用的组件已在脚本中删除");
        }
      };
      bindPolicy(m.ddl->dorisIndex);
      for (const auto &index : m.ddl->tableIndexes) bindPolicy(index.doris);
      for (const auto &action : m.ddl->actions) if (action.index) bindPolicy(action.index->doris);
    }
    if (m.context.edbCompatibility && c.options.postgresAtLeast(12) &&
        m.kind == StatementKind::Create && m.ddl->object == ObjectKind::Table &&
        !s.source && m.ddl->likeTable.empty() && !m.ddl->postgresForeignTable &&
        !m.ddl->postgresPartitionLink && !m.ddl->hasExt<EdbTableRowIds>()) {
      m.ddl->setExt(EdbTableRowIds{m.context.edbCompatibility->defaultWithRowIds, std::nullopt});
    }
    if (m.context.edbCompatibility && m.context.edbCompatibility->dateColumnsTimestamp) {
      const auto storeDateWithTime = [](auto &type) {
        if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front()) ||
            asciiUpper(type.name.front()) != "DATE" || !type.arguments.empty() || !type.modifiers.empty()) return;
        type.name.front() = "timestamp";
        type.arguments = {{TokenKind::Number, "0"}};
      };
      for (auto &column : m.ddl->definitions) storeDateWithTime(column.type);
      for (auto &action : m.ddl->actions) {
        if (action.column) storeDateWithTime(action.column->type);
        if (action.type) storeDateWithTime(*action.type);
      }
    }
    if (s.kind == StatementKind::Alter && m.ddl->oracleView && m.ddl->object == ObjectKind::View) {
      const auto &view = *m.ddl->oracleView;
      const auto &target = m.ddl->name;
      const bool current = catalog && catalog->current();
      auto existing = current ? catalog->findTable(names, target) : std::optional<TableDefinition>{};
      if (existing && existing->kindKnown && existing->kind != ObjectKind::View)
        c.report(DiagnosticCode::InvalidQueryShape, view.origin, "ALTER VIEW targets a different object kind");
      else if (!existing && current && catalog->tableLookupComplete(names, target)) {
        if (!m.ddl->ifExists) c.report(DiagnosticCode::UnknownTable, view.origin, "Oracle view to alter does not exist");
      } else if (view.action != OracleViewAction::Compile && view.action != OracleViewAction::ReadOnly &&
                 view.action != OracleViewAction::ReadWrite) {
        const auto previousSchema = names.schema;
        if (target.size() == 2) names.schema = target.front();
        validateOracleViewKeys(c, *s.ddl, *m.ddl, names, catalog, existing ? &*existing : nullptr);
        names.schema = previousSchema;
        if (existing) {
          if (const auto error = alterOracleViewConstraints(*existing, view))
            c.report(error->code, error->range, error->message);
        }
      }
    }
    if (isDb2ForI(c.options.extension)) validateDb2iNames(c, *s.ddl, *m.ddl);
    if (m.ddl->couchbaseNamespace)
      bind(m, m.ddl->couchbaseNamespace->options, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    if (const auto &native = s.ddl->trino) {
      const auto option = [&](ExprId value) {
        if (const auto range = trinoColumnOrQuery(c, value))
          c.report(DiagnosticCode::InvalidQueryShape, *range,
                   "Trino property values and column defaults cannot reference columns or subqueries");
      };
      for (const auto &property : native->properties) option(property.value);
      for (const auto &column : native->columnProperties)
        for (const auto &property : column.second) option(property.value);
      for (const auto &column : s.ddl->definitions) option(column.defaultValue);
      if (catalog)
        for (const auto &like : native->likes) {
          const auto name = qualified(c, like.table);
          if (!catalog->findTable(names, name) && catalog->tableLookupComplete(names, name))
            c.report(DiagnosticCode::UnknownTable, like.origin, "table used by Trino LIKE is not in the supplied catalog");
        }
    }
    if (s.ddl->postgresNamespace && !s.ddl->postgresNamespace->elements.empty())
      lowerPostgresSchemaElements(*s.ddl->postgresNamespace, *m.ddl);
    const auto &ddl = *m.ddl;
    const bool transitionDdl = names.sqlServerTriggerTable &&
        ((ddl.object == ObjectKind::Index && sqlServerTriggerRowsetName(ddl.indexedTable)) ||
         (ddl.object == ObjectKind::Table && s.kind != StatementKind::Create &&
          sqlServerTriggerRowsetName(ddl.name)));
    if (transitionDdl) {
      const auto &host = ddl.object == ObjectKind::Index ? s.ddl->indexedTable : s.ddl->name;
      if (!host.empty())
        c.report(DiagnosticCode::InvalidQueryShape, {host.front().range.begin, host.back().range.end},
                 "SQL Server trigger rowsets cannot be modified by DDL");
    }
    if (ddl.snowflakeClone) {
      const auto &clone = *ddl.snowflakeClone;
      if (clone.snapshot && validateSnowflakeSnapshotExpression(c, m, *clone.snapshot))
        bind(m, clone.snapshot->value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      if (!clone.snapshot && ddl.object == ObjectKind::Table && catalog &&
          !(ddl.ifNotExists && catalog->findTable(names, ddl.name))) {
        const auto relation = catalog->findTable(names, clone.source);
        const auto &source = s.ddl->snowflakeClone->source;
        const SourceRange origin{source.front().range.begin, source.back().range.end};
        if (!relation && catalog->tableLookupComplete(names, clone.source))
          c.report(DiagnosticCode::UnknownTable, origin, "Snowflake clone source table was not found");
        else if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "Snowflake table clones require a source table");
      }
    }
    if (ddl.verticaProjection) {
      const auto noRelations = std::make_shared<const Shape>();
      bind(m, ddl.verticaProjection->lower, {}, false, ctes, {}, pendingQueries, noRelations);
      bind(m, ddl.verticaProjection->upper, {}, false, ctes, {}, pendingQueries, noRelations);
    }
    if (ddl.db2BusinessPeriod) validateDb2BusinessPeriod(c, *s.ddl, ddl);
    if (ddl.athenaTable) validateAthenaTable(c, ddl);
    if (ddl.athenaPartitionChange) validateAthenaPartitionChange(c, m, catalog);
    if (ddl.hasExt<SapAseTableLock>() && s.kind == StatementKind::Alter && catalog) {
      const auto relation = catalog->findTable(names, ddl.name);
      const auto &target = s.ddl->name;
      const SourceRange origin{target.front().range.begin, target.back().range.end};
      if (!relation && catalog->tableLookupComplete(names, ddl.name))
        c.report(DiagnosticCode::UnknownTable, origin, "SAP ASE table to alter was not found");
      else if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "SAP ASE LOCK scheme requires a base table");
    }
    if (c.options.extension == SqlExtension::Spanner && s.kind == StatementKind::Create && ddl.object == ObjectKind::Table)
      validateSpannerGoogleTable(c, ddl, *s.ddl);
    if (ddl.spannerInterleave && catalog && catalog->current()) {
      const auto &interleave = *ddl.spannerInterleave;
      const auto parent = catalog->findTable(names, interleave.parent);
      if (!parent && catalog->tableLookupComplete(names, interleave.parent))
        c.report(DiagnosticCode::UnknownTable, interleave.origin, "Spanner interleave parent is not in the catalog");
      if (parent && parent->primaryKeyKnown && !parent->primaryKey.empty()) {
        std::vector<std::string> childKey;
        const BasicConstraint<std::string, std::vector<std::string>> *childPrimary = nullptr;
        for (const auto &constraint : ddl.constraints)
          if (constraint.kind == ConstraintKind::PrimaryKey) {
            childPrimary = &constraint;
            childKey = constraint.columns;
          }
        for (const auto &column : ddl.definitions)
          for (const auto &constraint : column.constraints)
            if (constraint.kind == ConstraintKind::PrimaryKey) childKey.push_back(column.name);
        if (childKey.size() < parent->primaryKey.size() ||
            !std::equal(parent->primaryKey.begin(), parent->primaryKey.end(), childKey.begin()))
          c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                   "Spanner child primary key must start with the parent primary-key columns in order");
        else for (std::size_t i = 0; i < parent->primaryKey.size(); ++i) {
          checkStop(c);
          const auto &key = parent->primaryKey[i];
          if (c.options.extension == SqlExtension::Spanner && parent->spannerKeyDescending &&
              i < parent->spannerKeyDescending->size()) {
            const bool descending = childPrimary && i < childPrimary->spannerKeyDescending.size() &&
                childPrimary->spannerKeyDescending[i].value_or(false);
            if (parent->spannerKeyDescending->at(i) != descending)
              c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                       "Spanner child and parent primary-key columns have different sort orders: " + key);
          }
          const auto parentColumn = std::find_if(parent->columns.begin(), parent->columns.end(),
              [&](const auto &column) { return column.name == key; });
          const auto childColumn = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
              [&](const auto &column) { return column.name == key; });
          if (parentColumn == parent->columns.end() || !parentColumn->sqlType ||
              parentColumn->sqlType->family == TypeFamily::Unknown || childColumn == ddl.definitions.end()) continue;
          const auto resolved = resolveDeclaredType(childColumn->type, activeProfile(), TypeUse::Declaration);
          const auto &source = *parentColumn->sqlType;
          const auto &target = resolved.type;
          if (target.family != TypeFamily::Unknown && (source.family != target.family ||
              source.arrayDimensions != target.arrayDimensions ||
              (source.bits && target.bits && source.bits != target.bits)))
            c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                     "Spanner child and parent primary-key columns have different types: " + key);
          if (c.options.extension == SqlExtension::Spanner) {
            const bool declaredParentKey = parent->spannerKeyDescending.has_value();
            if (source.family == target.family && source.length != target.length &&
                (declaredParentKey || (source.length && target.length)))
              c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                       "Spanner child and parent primary-key columns have different lengths: " + key);
            const bool childNotNull = childColumn->nullable == false;
            if ((parentColumn->nonNullKnown && !childNotNull) ||
                (source.nullability == Nullability::Nullable && childNotNull))
              c.report(DiagnosticCode::InvalidQueryShape, interleave.origin,
                       "Spanner child and parent primary-key columns have different nullability: " + key);
          }
        }
      }
    }
    const bool olapDrop = isOlapExtension(c.options.extension) && s.kind == StatementKind::Drop;
    const bool starRocksCommand = c.options.extension == SqlExtension::StarRocks &&
        (s.kind == StatementKind::Alter || s.kind == StatementKind::RefreshMaterializedView);
    if ((dialectSemanticTraits(c.dialect).isTrino || olapDrop || starRocksCommand) && ddl.object == ObjectKind::MaterializedView &&
        s.kind != StatementKind::Create && catalog && catalog->current()) {
      const auto &parts = s.ddl->name;
      const SourceRange range{parts.front().range.begin, parts.back().range.end};
      const auto target = catalog->findTable(names, ddl.name);
      if (target && target->kindKnown && target->kind != ObjectKind::MaterializedView &&
          ((!olapDrop && !starRocksCommand) || catalog->tableLookupComplete(names, ddl.name)))
        c.report(DiagnosticCode::InvalidQueryShape, range, "materialized view command targets a different relation type");
      else if (!target && !ddl.ifExists && catalog->tableLookupComplete(names, ddl.name))
        c.report(DiagnosticCode::UnknownTable, range, "materialized view does not exist");
      if (starRocksCommand && ddl.olap && ddl.olap->view &&
          ddl.olap->view->action == StarRocksViewAction::Swap && !ddl.olap->view->swapTarget.empty()) {
        auto other = ddl.olap->view->swapTarget;
        if (other.size() == 1 && ddl.name.size() == 2) other.insert(other.begin(), ddl.name.front());
        const auto &tokens = s.ddl->olap->view->swapTarget;
        const SourceRange otherRange{tokens.front().range.begin, tokens.back().range.end};
        if (catalog->tableLookupComplete(names, other)) {
          const auto replacement = catalog->findTable(names, other);
          if (!replacement)
            c.report(DiagnosticCode::UnknownTable, otherRange, "materialized view swap target does not exist");
          else if (replacement->kindKnown && replacement->kind != ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, otherRange, "SWAP WITH requires a materialized view");
        }
      }
    }
    if (ddl.object == ObjectKind::Type && !dialectSemanticTraits(c.dialect).isSqlServer) {
      std::set<std::string> names;
      for (const auto &attribute : ddl.definitions) {
        checkStop(c);
        if (!names.insert(attribute.name).second)
          c.report(DiagnosticCode::DuplicateAlias, attribute.origin, "duplicate composite attribute: " + attribute.name);
      }
      if (ddl.postgresEnumLabels)
        for (const auto &label : *ddl.postgresEnumLabels) {
          checkStop(c);
          if (!names.insert(label.value).second)
            c.report(DiagnosticCode::InvalidQueryShape, label.origin, "duplicate ENUM label: " + label.value);
        }
    }
    if (catalog && catalog->current() && ddl.object == ObjectKind::View && s.source &&
        (s.kind == StatementKind::Alter || ddl.sqlServerCreateOrAlter)) {
      const auto &spelling = s.ddl->name;
      const SourceRange origin{spelling.front().range.begin, spelling.back().range.end};
      const auto target = catalog->findTable(names, ddl.name);
      if (target && target->kind != ObjectKind::View)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "view definition targets an object that is not a view");
      if (!target && s.kind == StatementKind::Alter && catalog->tableLookupComplete(names, ddl.name))
        c.report(DiagnosticCode::UnknownTable, origin, "view to alter not found in supplied catalog snapshot");
    }
    if (ddl.postgresRefresh) {
      const auto &refresh = *ddl.postgresRefresh;
      if (refresh.concurrently && refresh.withData == false)
        c.report(DiagnosticCode::InvalidQueryShape, refresh.origin,
                 "PostgreSQL CONCURRENTLY cannot be combined with WITH NO DATA");
      if (catalog && catalog->current()) {
        const auto target = catalog->findTable(names, ddl.name);
        const SourceRange nameRange{s.ddl->name.front().range.begin, s.ddl->name.back().range.end};
        if (!target && catalog->tableLookupComplete(names, ddl.name))
          c.report(DiagnosticCode::UnknownTable, nameRange, "materialized view to refresh does not exist");
        else if (target && target->kind != ObjectKind::MaterializedView)
          c.report(DiagnosticCode::InvalidQueryShape, nameRange, "REFRESH requires a materialized view");
        else if (target && refresh.concurrently && target->postgresMaterializedViewPopulated == false)
          c.report(DiagnosticCode::InvalidQueryShape, nameRange,
                   "a concurrent refresh requires a populated PostgreSQL materialized view");
      }
    }
    if (ddl.partition && s.kind == StatementKind::Create)
      validateTablePartition(c, m, *s.ddl->partition);
    if (ddl.partitionOperation && catalog) {
      const auto &operation = *ddl.partitionOperation;
      const auto &target = operation.exchangeTable;
      if (!target.empty()) {
        const auto table = catalog->findTable(names, target);
        const auto &source = s.ddl->partitionOperation->exchangeTable;
        const SourceRange origin{source.front().range.begin, source.back().range.end};
        if (!table && catalog->tableLookupComplete(names, target))
          c.report(DiagnosticCode::UnknownTable, origin,
                   "exchange table not found in supplied catalog snapshot");
        else if (table && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "EXCHANGE PARTITION requires a base table");
      }
    }
    if (catalog && ddl.commentColumn) {
      if (const auto table = catalog->findTable(names, ddl.name); table && table->complete &&
          std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return catalog->columnNameEquals(column.name, *ddl.commentColumn);
          }))
        c.report(DiagnosticCode::UnknownColumn, s.ddl->commentColumn->range,
                 "comment target column not found: " + *ddl.commentColumn);
    }
    for (const auto &signature : ddl.routineIdentities)
      if (signature)
        for (const auto &argument : signature->arguments) {
          if (argument.type.anchor != TypeAnchor::None) continue;
          const auto resolved = resolveDeclaredType(argument.type, c.dialect, TypeUse::Signature);
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, argument.type.origin, resolved.error);
        }
    if (ddl.partitionOperation && ddl.partitionOperation->partitionMethod)
      validatePartitionAlterBounds(c, m);
    if (dialectSemanticTraits(c.dialect).isTeradata && !ddl.onCommit.empty() && !ddl.temporary)
      c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Teradata ON COMMIT requires a temporary table");
    if (!ddl.distribution.empty() || dialectSemanticTraits(c.dialect).isTiDb)
      validateDistribution(ddl, s.kind);
    if (ddl.object == ObjectKind::Index && c.options.extension == SqlExtension::YugabyteDb) {
      const bool gin = !ddl.indexMethod.empty() &&
          (ddl.indexMethod.back() == "gin" || ddl.indexMethod.back() == "ybgin");
      if (ddl.tabletCount && (ddl.yugabyteIndexHasRangePrefix() || gin))
        c.report(DiagnosticCode::InvalidQueryShape, ddl.yugabyteSplitOrigin,
                 "SPLIT INTO requires a hash-sharded YugabyteDB index");
      if (!ddl.yugabyteSplitPoints.empty() && (!ddl.yugabyteIndexHasRangePrefix() || gin))
        c.report(DiagnosticCode::InvalidQueryShape, ddl.yugabyteSplitOrigin,
                 "SPLIT AT VALUES requires a range-sharded YugabyteDB index");
      if (ddl.keys.size() > 1) {
        bool priorRange = ddl.keys.front().yugabyteOrder != YugabyteIndexOrder::Hash;
        for (auto i = std::max<std::size_t>(1, ddl.keys.front().yugabyteHashGroupSize);
             i < ddl.keys.size(); ++i) {
          const auto &key = ddl.keys[i];
          if (key.yugabyteOrder == YugabyteIndexOrder::Hash) {
            c.report(DiagnosticCode::InvalidQueryShape, key.yugabyteOrderOrigin,
                     key.yugabyteHashGroupSize ? "a hash group must be the first index key" :
                     priorRange ? "a hash index key cannot follow a range key" :
                                  "multiple hash keys must be written as a single hash group");
            if (key.yugabyteHashGroupSize) i += key.yugabyteHashGroupSize - 1;
          } else {
            priorRange = true;
          }
        }
      }
      for (const auto &point : ddl.yugabyteSplitPoints) {
        checkStop(c);
        if (point.bounds.size() > ddl.keys.size())
          c.report(DiagnosticCode::InvalidQueryShape, point.origin,
                   "a split point cannot contain more values than index keys");
        for (const auto &bound : point.bounds)
          if (bound.expression && m.expressions[bound.expression].kind == ExprKind::Null)
            c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                     "NULL is not allowed in a YugabyteDB range split point");
      }
    }
    if (ddl.couchbaseNamespace || ddl.couchbaseIndex)
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    else if (s.kind == StatementKind::DeclareTableVariable)
      m.transactionEffect = TransactionEffect::PreservesTransaction;
    else if (dialectSemanticTraits(c.dialect).isIoTDbTree)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    else if (dialectSemanticTraits(c.dialect).isSqlAnywhere)
      m.transactionEffect = ddl.sqlAnywhereTemporaryTable &&
          ddl.sqlAnywhereTemporaryTable->scope == SqlAnywhereTemporaryScope::DeclaredLocal
          ? TransactionEffect::NonTransactionalWithoutCommit : TransactionEffect::ImplicitCommit;
    else if (dialectSemanticTraits(c.dialect).isSnowflake)
      m.transactionEffect = ddl.snowflakeDynamicTable &&
              ddl.snowflakeDynamicTable->action == SnowflakeDynamicAction::Refresh
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::ImplicitCommit;
    else if (dialectSemanticTraits(c.dialect).isOracle || dialectSemanticTraits(c.dialect).isH2)
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    else if (dialectSemanticTraits(c.dialect).isMySqlFamily)
      m.transactionEffect =
          ddl.temporary && (s.kind == StatementKind::Create ||
                            s.kind == StatementKind::Drop)
              ? TransactionEffect::NonTransactionalWithoutCommit
              : TransactionEffect::ImplicitCommit;
    else if ((ddl.object == ObjectKind::Database &&
              (!dialectSemanticTraits(c.dialect).isPostgres ||
               (c.options.extension != SqlExtension::None && c.options.extension != SqlExtension::OpenGauss) ||
               s.kind != StatementKind::Alter ||
               (ddl.postgresNamespace && ddl.postgresNamespace->action == PgNamespaceAction::Tablespace))) ||
             // CockroachDB accepts CREATE INDEX CONCURRENTLY as a compatibility no-op.
             (ddl.postgresIndexConcurrently && !(c.options.extension == SqlExtension::CockroachDb &&
                                                 s.kind == StatementKind::Create)) ||
             (ddl.postgresPartitionLink && ddl.postgresPartitionLink->action == PgPartitionLinkAction::DetachConcurrently) ||
             (ddl.sqlServerAlterIndex && ddl.sqlServerAlterIndex->resumable))
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    else
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    const bool createsTable = (s.kind == StatementKind::Create ||
        s.kind == StatementKind::DeclareTableVariable) && (ddl.object == ObjectKind::Table ||
        (dialectSemanticTraits(c.dialect).isSqlServer && ddl.object == ObjectKind::Type));
    const bool namedCtasShape = s.source &&
        (usesPartialCtasNames(c.options.extension) || ddl.hasExt<NetezzaTableOptions>() || ddl.timesTenTable || ddl.teradataCtas);
    if ((createsTable && (!ddl.definitions.empty() || !ddl.tableIndexes.empty() || ddl.lakehouseLayout || ddl.mppLayout || ddl.questDbTable || ddl.monetDbTable || ddl.postgresPartition ||
                          ddl.postgresPartitionLink || ddl.postgresInheritance || namedCtasShape)) ||
        (s.kind == StatementKind::Alter && ddl.object != ObjectKind::View) || ddl.object == ObjectKind::Index) {
      ModelTable local;
      local.name =
          ddl.object == ObjectKind::Index ? ddl.indexedTable : ddl.name;
      if (createsTable) {
        TableDefinition def;
        if (ddl.postgresPartitionLink) {
          const auto parent = catalog ? catalog->findTable(names, ddl.postgresPartitionLink->relation) : std::nullopt;
          if (parent) def = *parent;
          else def.complete = def.arityKnown = false;
        }
        def.name = local.name.back();
        if (ddl.postgresInheritance || dialectSemanticTraits(activeProfile()).isNativeMySql)
          def.sessionTemporary = ddl.temporary;
        const bool mysqlGeneration = hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns);
        const auto colTraits = dialectSemanticTraits(activeProfile());
        for (const auto &col : ddl.definitions) {
          if (colTraits.usesDeclaredColumnMetadata || ddl.postgresInheritance || mysqlGeneration)
            def.columns.push_back(declaredColumn(col,
                colTraits.usesActiveProfileForDeclaredColumn || mysqlGeneration
                    ? activeProfile() : DialectProfile{c.dialect}));
          else def.columns.push_back({col.name, col.type.arrayDimensions
                                                  ? ValueType::Unknown
                                                  : typeCategory(col.type.name, c.dialect)});
        }
        if (ddl.postgresInheritance)
          if (const auto error = mergePostgresInheritedColumns(def, *ddl.postgresInheritance,
                catalog, names, [&] { checkStop(c); })) {
            c.report(error->code, error->range, error->message);
            def.complete = def.arityKnown = false;
          }
        chargeColumns(def.columns.size());
        local.definition =
            std::make_shared<const TableDefinition>(std::move(def));
        local.pseudo = true;
      } else if (transitionDdl) {
        local.sqlServerTriggerRowset = true;
        local.pseudo = true;
      } else if (catalog && !local.name.empty()) {
        auto definition = catalog->findTable(names, local.name);
        if (isDorisGrammar(c.options.extension) && catalog->current() &&
            (ddl.object == ObjectKind::Index ||
             (s.kind == StatementKind::Alter && ddl.object == ObjectKind::Table &&
              std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
                return action.kind == AlterKind::AddIndex || action.kind == AlterKind::DropIndex;
              })))) {
          const auto &host = ddl.object == ObjectKind::Index ? s.ddl->indexedTable : s.ddl->name;
          if (!host.empty() && catalog->tableLookupComplete(names, local.name)) {
            const SourceRange range{host.front().range.begin, host.back().range.end};
            if (!definition && !(s.kind == StatementKind::Drop && ddl.ifExists))
              c.report(DiagnosticCode::UnknownTable, range, "找不到索引所属的表");
            else if (definition && definition->kindKnown && definition->kind == ObjectKind::View)
              c.report(DiagnosticCode::InvalidQueryShape, range, "无法在普通视图上维护 Doris 索引");
          }
        }
        if (ddl.sqlServerAlterIndex && catalog->current() && !definition &&
            std::none_of(local.name.begin(), local.name.end(), [](const auto &part) { return part.empty(); }) &&
            catalog->tableLookupComplete(names, local.name)) {
          const auto &host = s.ddl->indexedTable;
          c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                   "ALTER INDEX target table or view not found");
        }
        if (ddl.couchbaseIndex && !definition && catalog->current() && catalog->tableLookupComplete(names, local.name)) {
          const auto &host = s.ddl->indexedTable;
          c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                   "Couchbase index target collection not found");
        }
        if (ddl.sapIqIndex && !definition && catalog->current() && catalog->tableLookupComplete(names, local.name)) {
          const auto &host = s.ddl->indexedTable;
          c.report(DiagnosticCode::UnknownTable, {host.front().range.begin, host.back().range.end},
                   "SAP IQ index target table not found");
        }
        if (s.kind == StatementKind::Create && ddl.object == ObjectKind::Index &&
            dialectSemanticTraits(c.dialect).isPostgres && catalog->current()) {
          const auto &host = s.ddl->indexedTable;
          const SourceRange origin{host.front().range.begin, host.back().range.end};
          if (!definition && catalog->tableLookupComplete(names, local.name))
            c.report(DiagnosticCode::UnknownTable, origin, "index target relation not found");
          if (definition && definition->kind == ObjectKind::View)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "an ordinary PostgreSQL view cannot be indexed");
          if (definition && definition->complete) {
            for (std::size_t i = 0; i < ddl.includeColumns.size(); ++i) {
              checkStop(c);
              if (std::none_of(definition->columns.begin(), definition->columns.end(),
                  [&](const auto &column) { return columnEquals(column.name, ddl.includeColumns[i]); }))
                c.report(DiagnosticCode::UnknownColumn, s.ddl->includeColumns[i].range, "included index column not found");
            }
          }
        }
        if (definition) {
          chargeColumns(definition->columns.size());
          local.definition =
              std::make_shared<const TableDefinition>(std::move(*definition));
        }
      }
      if (ddl.partition && s.kind == StatementKind::Alter)
        validateTablePartition(c, m, *s.ddl->partition, local.definition.get());
      if (c.options.extension == SqlExtension::CockroachDb && s.kind == StatementKind::Create &&
          ddl.object == ObjectKind::Index && !ddl.includeColumns.empty()) {
        std::set<std::string> seen;
        for (const auto &key : ddl.keys) {
          const auto &value = m.expressions[key.expression];
          if (value.kind == ExprKind::Name && value.name.size() == 1)
            seen.insert(value.name.front());
        }
        if (local.definition && local.definition->primaryKeyKnown)
          seen.insert(local.definition->primaryKey.begin(), local.definition->primaryKey.end());
        for (std::size_t i = 0; i < ddl.includeColumns.size(); ++i) {
          checkStop(c);
          if (!seen.insert(ddl.includeColumns[i]).second)
            c.report(DiagnosticCode::InvalidQueryShape, s.ddl->includeColumns[i].range,
                     "index already contains stored column: " + ddl.includeColumns[i]);
        }
      }
      if (!local.name.empty()) {
        m.scope.tables.push_back({local.name.back(), m.tables.size()});
        m.tables.push_back(std::move(local));
      }
    }
  }
}

void Lowering::validateDdlBlock(const SelectStatement &s, ModelSelect &m,
                                const Visible &visible,
                                const std::shared_ptr<const Shape> &visibleShape,
                                const Ctes &ctes, const Frames &outer,
                                PendingExpressions &pendingQueries) {
  if (m.ddl) {
    auto &ddl = *m.ddl;
    if (const auto error = mysqlAlterDirectiveError(c.dialect, c.options, ddl.mysqlAlterDirectives))
      c.report(error->code, error->range, error->message);
    else if (dialectSemanticTraits(c.dialect).isTiDb) {
      if (const auto error = tiDbIndexAlgorithmError(ddl))
        c.report(error->code, error->range, error->message);
    } else if (dialectSemanticTraits(activeProfile()).isNativeMySql) {
      if (const auto error = mysql_array_index::algorithmError(ddl))
        c.report(error->code, error->range, error->message);
    }
    if (dialectSemanticTraits(c.dialect).isMySql &&
        std::any_of(ddl.mysqlAlterDirectives.begin(), ddl.mysqlAlterDirectives.end(), [](const auto &directive) {
          const auto *algorithm = std::get_if<MySqlAlterAlgorithm>(&directive.value);
          return algorithm && *algorithm == MySqlAlterAlgorithm::Instant;
        }))
      for (const auto &action : ddl.actions)
        if (action.kind == AlterKind::MySqlTableRebuild)
          c.report(DiagnosticCode::InvalidQueryShape, action.origin,
                   "ALTER TABLE FORCE requires a rebuild and cannot use ALGORITHM=INSTANT");
    if (ddl.actions.size() == 1 && catalog && catalog->current()) {
      auto &action = ddl.actions.front();
      if (action.ifNotExists && action.index && action.index->name) {
        const auto wanted = asciiUpper(*action.index->name);
        const auto matches = [&](const auto &index) {
          checkStop(c);
          return asciiUpper(index) == wanted;
        };
        action.indexCreationSkipped =
            !catalog->matchingTableObjects(names, ddl.name, CatalogObjectKind::Index, 1, matches).empty();
      }
    }
    if (dialectSemanticTraits(activeProfile()).isNativePostgres) {
      const auto *table = visible.empty() ? nullptr : m.tables[visible.front()].definition.get();
      for (const auto &action : ddl.actions) {
        if (action.kind != AlterKind::PostgresSetAccessMethod) continue;
        if (action.name && (*action.name == "btree" || *action.name == "hash" || *action.name == "gist" ||
                            *action.name == "spgist" || *action.name == "gin" || *action.name == "brin"))
          c.report(DiagnosticCode::InvalidQueryShape, action.origin, "an index access method cannot be used as a table access method");
        if (table && table->postgresPartitionStrategy.value_or(PgPartitionStrategy::Unpartitioned) !=
                         PgPartitionStrategy::Unpartitioned && !c.options.postgresAtLeast(17))
          c.report(DiagnosticCode::UnsupportedVersion, action.origin,
                   "changing a partitioned table's access method requires PostgreSQL 17 or later");
      }
    }
    if (ddl.transwarpSecondaryIndex && !visible.empty() && m.tables[visible.front()].definition) {
      const auto &index = *ddl.transwarpSecondaryIndex;
      const auto &table = *m.tables[visible.front()].definition;
      if (table.complete && std::none_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
            return asciiUpper(column.name) == asciiUpper(index.column);
          }))
        c.report(DiagnosticCode::UnknownColumn, index.origin, "unknown Transwarp secondary index column: " + index.column);
    }
    const auto ddlShape = m.source && (!ddl.tableIndexes.empty() || ddl.lakehouseLayout || ddl.mppLayout ||
                                     ddl.questDbTable || ddl.monetDbTable)
        ? shapeForTables(m, visible) : visibleShape;
    Visible generationScope = visible;
    auto generationShape = ddlShape;
    const bool pgGeneration = dialectSemanticTraits(c.dialect).isPostgres && usesCoreSqlGrammar(c.options.extension);
    const bool mysqlGeneration = ddl.object == ObjectKind::Table &&
        hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns) &&
        (std::any_of(ddl.definitions.begin(), ddl.definitions.end(), [](const auto &col) { return col.generated != 0; }) ||
         std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
           return action.column && action.column->generated;
         }));
    const bool mysqlAlterGeneration = mysqlGeneration && m.kind == StatementKind::Alter;
    const bool pgAlterGeneration = pgGeneration &&
        std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::SetGenerationExpression;
        }) &&
        std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AddColumn || action.kind == AlterKind::DropColumn ||
                 action.kind == AlterKind::DropGenerationExpression;
        });
    if ((pgAlterGeneration || mysqlAlterGeneration) && visible.size() == 1) {
      auto table = m.tables.at(visible.front());
      TableDefinition result;
      if (table.definition) result = *table.definition;
      else {
        result.name = ddl.name.back();
        result.complete = result.arityKnown = false;
      }
      // Generation expressions see the final table shape, including
      // columns added or moved by sibling actions in this ALTER.
      if (const auto error = applyTableAlterations(result, ddl, activeProfile(),
            [&](auto first, auto second) { checkStop(c); return columnEquals(first, second); }))
        c.report(error->code, error->range, error->message);
      else {
        chargeColumns(result.columns.size());
        table.definition = std::make_shared<const TableDefinition>(std::move(result));
        table.pseudo = true;
        generationScope = {m.tables.size()};
        m.scope.tables.push_back({table.name.back(), generationScope.front()});
        m.tables.push_back(std::move(table));
        generationShape = shapeForTables(m, generationScope);
      }
    }
    auto bindDdl = [&](ExprId e, bool local, bool generation = false, bool afterAlter = false) {
      const auto localScope = afterAlter ? generationScope : local ? visible : Visible{};
      const auto localShape = afterAlter ? generationShape : local ? ddlShape : std::make_shared<const Shape>();
      bind(m, e, localScope, false, ctes, outer, pendingQueries, localShape,
           1, false, false, false, generation);
    };
    auto constraint = [&](const auto &k) { bindDdl(k.check, true); };
    if (ddl.gbase8sLayout && ddl.gbase8sLayout->fragmentation)
      for (const auto &entry : ddl.gbase8sLayout->fragmentation->entries)
        bindDdl(entry.predicate, true);
    if (ddl.tdengineSubtable) {
      const auto &child = *ddl.tdengineSubtable;
      for (const auto value : child.values) bindDdl(value, false);
      const auto parent = catalog ? catalog->findTable(names, ddl.likeTable) : std::nullopt;
      if (parent && parent->tdengineTagNames) {
        const auto &tags = *parent->tdengineTagNames;
        if (child.columns.empty() && child.values.size() != tags.size())
          c.report(DiagnosticCode::InvalidQueryShape, child.origin, "TDengine subtable tag count differs from the supertable");
        std::set<std::string> distinct;
        for (const auto &name : child.columns) {
          if (!distinct.insert(asciiUpper(name)).second)
            c.report(DiagnosticCode::InvalidQueryShape, child.origin, "duplicate TDengine tag: " + name);
          if (std::none_of(tags.begin(), tags.end(), [&](const auto &tag) { return columnEquals(tag, name); }))
            c.report(DiagnosticCode::UnknownColumn, child.origin, "unknown TDengine supertable tag: " + name);
        }
      }
    }
    if (ddl.flinkLayout && ddl.flinkLayout->watermark)
      bindDdl(ddl.flinkLayout->watermark->expression, true);
    if (ddl.risingWaveWatermark) {
      const auto &watermark = *ddl.risingWaveWatermark;
      bindDdl(watermark.expression, true);
      if (!visible.empty() && m.tables[visible.front()].definition) {
        const auto &definition = *m.tables[visible.front()].definition;
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
            [&](const auto &entry) { return columnEquals(entry.name, watermark.column); });
        if (column == definition.columns.end()) {
          if (definition.complete)
            c.report(DiagnosticCode::UnknownColumn, watermark.columnOrigin,
                     "unknown RisingWave watermark column: " + watermark.column);
        } else if (column->sqlType && column->sqlType->family != TypeFamily::Unknown &&
                   ((column->sqlType->family != TypeFamily::Timestamp && !((watermark.withTtl || ddl.risingWaveAppendOnly) && (column->sqlType->family == TypeFamily::Integer || column->sqlType->family == TypeFamily::Date))) || column->sqlType->arrayDimensions)) {
          c.report(DiagnosticCode::InvalidQueryShape, watermark.columnOrigin,
                   "RisingWave watermarks require a timestamp column");
        }
      }
    }
    if (ddl.questDbTable) {
      const auto &layout = *ddl.questDbTable;
      if (layout.partition && !layout.timestamp)
        c.report(DiagnosticCode::InvalidQueryShape, layout.partitionRange,
                 "QuestDB partitioned tables require a designated timestamp");
      if (layout.timestamp && !visible.empty() && m.tables[visible.front()].definition) {
        const auto &definition = *m.tables[visible.front()].definition;
        const auto &origin = s.ddl->questDbTable->timestamp->range;
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
            [&](const auto &entry) { return columnEquals(entry.name, *layout.timestamp); });
        if (column == definition.columns.end()) {
          if (definition.complete)
            c.report(DiagnosticCode::UnknownColumn, origin,
                     "QuestDB designated timestamp column does not exist: " + *layout.timestamp);
        } else if (column->sqlType && column->sqlType->family != TypeFamily::Unknown &&
                   (column->sqlType->family != TypeFamily::Timestamp || column->sqlType->arrayDimensions)) {
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "QuestDB designated timestamp must be TIMESTAMP or TIMESTAMP_NS");
        }
      }
    }
    if (const auto *storagePtr = ddl.getExt<GBase8cStorage>()) {
      const auto &storage = *storagePtr;
      if (storage.fillFactor && (*storage.fillFactor < 10 || *storage.fillFactor > 100))
        c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c FILLFACTOR must be between 10 and 100");
      if (storage.fillFactor && storage.orientation == GBase8cOrientation::Column)
        c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c FILLFACTOR requires row storage");
      if (storage.compressed == true && storage.orientation == GBase8cOrientation::Row)
        c.report(DiagnosticCode::InvalidQueryShape, storage.origin, "GBase 8c COMPRESS requires column storage");
    }
    if (ddl.mppLayout) {
      const auto &layout = *ddl.mppLayout;
      bindDdl(layout.segmentation, true);
      if (layout.targetNodes.size() > 1) {
        std::set<std::string_view> unique;
        for (const auto &node : layout.targetNodes)
          if (!unique.insert(node).second)
            c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate distribution target node");
      }
      if (!visible.empty() && m.tables[visible.front()].definition) {
        const auto &definition = *m.tables[visible.front()].definition;
        const auto comparisonKey = [&](std::string_view name) {
          return caseInsensitiveIdentifiers(c.dialect) || c.options.extension == SqlExtension::GBase8a
              ? asciiUpper(name) : std::string(name);
        };
        std::unordered_map<std::string, const ColumnDefinition *> columns;
        for (const auto &column : definition.columns) columns.emplace(comparisonKey(column.name), &column);
        const auto checkColumns = [&](const auto &names, const auto &syntax, bool partition) {
          std::unordered_set<std::string> seen;
          for (std::size_t i = 0; i < names.size(); ++i) {
            checkStop(c);
            const auto key = comparisonKey(names[i]);
            const auto found = columns.find(key);
            const auto range = syntax[i].range;
            if (!seen.insert(key).second)
              c.report(DiagnosticCode::InvalidQueryShape, range, "duplicate table layout column: " + names[i]);
            if (found == columns.end()) {
              if (definition.complete)
                c.report(DiagnosticCode::UnknownColumn, range, "unknown table layout column: " + names[i]);
            } else if (c.options.extension == SqlExtension::GBase8a && found->second->sqlType) {
              const auto family = found->second->sqlType->family;
              if (family == TypeFamily::Date || family == TypeFamily::Time || family == TypeFamily::Timestamp)
                c.report(DiagnosticCode::InvalidQueryShape, range,
                         "GBase 8a distribution keys do not support temporal columns");
            } else if (!partition && c.options.extension == SqlExtension::GBase8c &&
                       layout.placement == MppPlacement::Modulo && found->second->sqlType) {
              const auto &type = *found->second->sqlType;
              if (type.arrayDimensions || type.family == TypeFamily::Decimal || type.family == TypeFamily::Numeric ||
                  type.family == TypeFamily::Floating || type.family == TypeFamily::Character ||
                  type.family == TypeFamily::VarCharacter || type.family == TypeFamily::String ||
                  type.family == TypeFamily::Bytes || type.family == TypeFamily::Timestamp || type.family == TypeFamily::Time)
                c.report(DiagnosticCode::InvalidQueryShape, range,
                         "GBase 8c MODULO does not support this distribution key type");
            } else if (partition && dialectSemanticTraits(c.dialect).isExasol && found->second->sqlType) {
              const auto &type = *found->second->sqlType;
              if (type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter ||
                  type.family == TypeFamily::String || type.family == TypeFamily::Time || type.arrayDimensions)
                c.report(DiagnosticCode::InvalidQueryShape, range,
                         "Exasol partition columns require fixed-size sortable types");
            }
          }
        };
        const auto &layoutSyntax = *s.ddl->mppLayout;
        checkColumns(layout.distributionColumns, layoutSyntax.distributionColumns, false);
        checkColumns(layout.partitionColumns, layoutSyntax.partitionColumns, true);
        checkColumns(layout.sortColumns, layoutSyntax.sortColumns, false);
      }
    }
    if (ddl.phoenixLayout)
      for (auto split : ddl.phoenixLayout->splitPoints)
        bind(m, split, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    if (ddl.lakehouseLayout) {
      const auto &layout = *ddl.lakehouseLayout;
      for (const auto key : layout.clustering) bindDdl(key, true);
      for (const auto key : layout.partitionExpressions) bindDdl(key, true);
      if (m.kind == StatementKind::Create && ddl.object == ObjectKind::Table &&
          !visible.empty() && m.tables[visible.front()].definition) {
        const auto &definition = *m.tables[visible.front()].definition;
        std::unordered_map<std::string_view, const ColumnDefinition *> columns;
        for (const auto &column : definition.columns) columns.emplace(column.name, &column);
        const auto findColumn = [&](std::string_view name, SourceRange range) -> const ColumnDefinition * {
          const auto found = columns.find(name);
          if (found != columns.end()) return found->second;
          if (definition.complete)
            c.report(DiagnosticCode::UnknownColumn, range, "unknown table layout column: " + std::string(name));
          return nullptr;
        };
        std::set<std::tuple<std::string_view, LakehouseTransform, std::optional<std::uint32_t>>> partitionKeys;
        for (const auto &key : layout.partitions) {
          checkStop(c);
          if (!partitionKeys.emplace(key.column, key.transform, key.size).second)
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "duplicate table partition key");
          const auto *column = findColumn(key.column, key.origin);
          if (!dialectSemanticTraits(c.dialect).isDremio || !column || !column->sqlType) continue;
          const auto &type = *column->sqlType;
          const bool temporal = key.transform == LakehouseTransform::Year || key.transform == LakehouseTransform::Month ||
                                key.transform == LakehouseTransform::Day || key.transform == LakehouseTransform::Hour;
          if (type.structured || type.arrayDimensions || type.flavor == "dremio-variant" ||
              (temporal && type.family != TypeFamily::Unknown && type.family != TypeFamily::Timestamp &&
               (key.transform == LakehouseTransform::Hour || type.family != TypeFamily::Date)))
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "column type is incompatible with the Dremio partition transform");
        }
        std::set<std::string_view> sortKeys;
        for (const auto &key : layout.localSort) {
          checkStop(c);
          findColumn(key, layout.origin);
          if (!sortKeys.insert(key).second)
            c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate table local sort key");
        }
        if (dialectSemanticTraits(c.dialect).isImpala && m.source) {
          const auto source = output(c.model.queries.at(m.source - 1));
          if (!ddl.definitions.empty())
            c.report(DiagnosticCode::InvalidQueryShape, m.origin, "Impala CREATE TABLE AS SELECT must infer column types");
          if (source.complete && layout.partitions.size() <= source.columns.size()) {
            const auto suffix = source.columns.end() - layout.partitions.size();
            if (!std::equal(layout.partitions.begin(), layout.partitions.end(), suffix,
                    [](const auto &key, const auto &column) { return key.column == column.name; }))
              c.report(DiagnosticCode::InvalidQueryShape, layout.origin,
                       "Impala CREATE TABLE AS SELECT must end its projection with the partition columns in order");
          }
        }
      }
    }
    auto column = [&](const auto &col) {
      bindDdl(col.defaultValue, dialectSemanticTraits(c.dialect).isMariaDb);
      bindDdl(col.generated, true, pgGeneration, mysqlAlterGeneration);
      bindDdl(col.identityStart, false);
      bindDdl(col.identityIncrement, false);
      for (const auto &k : col.constraints)
        constraint(k);
    };
    for (const auto &col : ddl.definitions)
      column(col);
    for (const auto &k : ddl.constraints)
      constraint(k);
    for (const auto &action : ddl.actions) {
      const bool altersGeneration = action.kind == AlterKind::SetGenerationExpression;
      bindDdl(action.value, action.kind == AlterKind::AlterType, altersGeneration, altersGeneration);
      if (action.column)
        column(*action.column);
      if (action.constraint)
        constraint(*action.constraint);
    }
    if (mysqlGeneration) {
      const auto *shape = generationScope.size() == 1 ? m.tables.at(generationScope.front()).definition.get() : nullptr;
      mysql_generated::validateDefinitions(c, m, shape);
    }
    const auto bindPartitionValues = [&](const auto &definitions) {
      for (const auto &definition : definitions)
        for (const auto &tuple : definition.values)
          for (const auto &value : tuple) bindDdl(value.expression, false);
    };
    const auto bindIndexPartition = [&](const auto &index, const auto &bindKey) {
      if (!index || !index->partition) return;
      const auto &layout = *index->partition;
      bindKey(layout.keyExpression);
      if (layout.subpartition) bindKey(layout.subpartition->keyExpression);
      bindPartitionValues(layout.definitions);
    };
    if (std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.index && !action.index->ydb;
        })) {
      Visible indexScope = visible;
      auto indexShape = ddlShape;
      if (visible.size() == 1 && !dialectSemanticTraits(c.dialect).isTiDb &&
          std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return !mysqlIndexAlteration(action.kind);
          })) {
        // TiDB checks index columns against the input table. The other
        // MySQL-family frontends bind them against the final change.
        auto table = m.tables.at(visible.front());
        TableDefinition result;
        if (table.definition) result = *table.definition;
        else {
          result.name = ddl.name.back();
          result.complete = result.arityKnown = false;
        }
        if (const auto error = applyTableAlterations(result, ddl, activeProfile(),
              [&](auto first, auto second) { checkStop(c); return columnEquals(first, second); }))
          c.report(error->code, error->range, error->message);
        else {
          chargeColumns(result.columns.size());
          table.definition = std::make_shared<const TableDefinition>(std::move(result));
          table.pseudo = true;
          indexScope = {m.tables.size()};
          m.scope.tables.push_back({table.name.back(), indexScope.front()});
          m.tables.push_back(std::move(table));
          indexShape = shapeForTables(m, indexScope);
        }
      }
      for (const auto &action : ddl.actions)
        if (action.index && !action.indexCreationSkipped) {
          bindIndexPartition(action.index->polarDbX, [&](ExprId expression) {
            bind(m, expression, indexScope, false, ctes, outer, pendingQueries, indexShape);
          });
          bind(m, action.index->predicate, indexScope, false, ctes, outer, pendingQueries, indexShape);
          for (const auto &key : action.index->keys) {
            bind(m, key.expression, indexScope, false, ctes, outer, pendingQueries, indexShape);
            bindDdl(key.prefixLength, false);
          }
        }
    }
    for (const auto &key : ddl.keys) {
      bindDdl(key.expression, true);
      bindDdl(key.prefixLength, false);
    }
    if (ddl.sapIqIndex) validateSapIqIndex(c, m);
    if (ddl.couchbaseIndex) {
      const auto &index = *ddl.couchbaseIndex;
      bindDdl(index.options, false);
      for (const auto key : index.hashPartitionKeys) bindDdl(key, true);
      for (const auto &entry : index.build)
        if (const auto *value = std::get_if<ExprId>(&entry.value)) bindDdl(*value, false);
    }
    if (ddl.oracleDomainIndex) {
      for (const auto column : ddl.oracleDomainIndex->filterColumns) bindDdl(column, true);
      for (const auto &order : ddl.oracleDomainIndex->orderColumns) bindDdl(order.column, true);
    }
    const auto bindIndexKey = [&](ExprId expression) { bindDdl(expression, true); };
    bindIndexPartition(ddl.polarDbXIndex, bindIndexKey);
    for (const auto &index:ddl.tableIndexes) {
      bindIndexPartition(index.polarDbX, bindIndexKey);
      bindDdl(index.predicate, true);
      for (const auto &key:index.keys) {
        bindDdl(key.expression,true);
        bindDdl(key.prefixLength,false);
      }
    }
    mysql_generated::collectIndexInputs(c, m);
    if (ddl.partition) {
      if (s.kind != StatementKind::Alter || ddl.actions.empty()) {
        bindDdl(ddl.partition->keyExpression, true);
        if (ddl.partition->subpartition) bindDdl(ddl.partition->subpartition->keyExpression, true);
      }
      bindPartitionValues(ddl.partition->definitions);
    }
    if (ddl.partitionOperation) bindPartitionValues(ddl.partitionOperation->definitions);
    if (ddl.oraclePartition) {
      visitOraclePartitionExpressions(*ddl.oraclePartition, [&](ExprId expression) { bindDdl(expression, false); });
      validateOraclePartition(c, m);
    }
    if (ddl.oraclePartitionOperation) {
      visitOraclePartitionOperationExpressions(*ddl.oraclePartitionOperation, [&](ExprId expression) {
        bindDdl(expression, false);
      });
      validateOraclePartitionOperation(c, m, catalog);
    }
    if (ddl.postgresPartition) {
      for (const auto &key : ddl.postgresPartition->keys) bindDdl(key.expression, true);
      validatePgPartition(c, m);
    }
    if (ddl.postgresPartitionLink) {
      if (const auto &bounds = ddl.postgresPartitionLink->bounds) {
        for (const auto &datum : bounds->lower) bindDdl(datum.expression, false);
        for (const auto &datum : bounds->upper) bindDdl(datum.expression, false);
      }
      validatePgPartitionLink(c, m, catalog);
    }
    for (const auto &point : ddl.yugabyteSplitPoints)
      for (const auto &bound : point.bounds) bindDdl(bound.expression, false);
    if (ddl.sqlServerAlterIndex) bindDdl(ddl.sqlServerAlterIndex->partition, false);
    if (const auto &action = ddl.sqlServerTableSwitch) {
      bindDdl(action->sourcePartition, false);
      bindDdl(action->targetPartition, false);
      const auto &source = s.ddl->name;
      validateSqlServerSwitchTables(c, m, {source.front().range.begin, source.back().range.end}, catalog);
    }
    bindDdl(ddl.predicate, true);
    if (c.options.extension == SqlExtension::SpannerPostgres || c.options.extension == SqlExtension::Spanner)
      validateSpannerDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
    if (c.options.extension == SqlExtension::Hologres)
      validateHologresDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr);
    if (ddl.cqlIndex && m.kind == StatementKind::Create)
      validateCqlIndex(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
    if (dialectSemanticTraits(DialectProfile{c.dialect, c.options.extension}).isGreenplumExt) validateGreenplumTable(c, m);
    if (ddl.fireboltTable)
      validateFireboltTable(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
    if (ddl.fabricWarehouseTable && !m.source) validateFabricWarehouseTable(c, m, nullptr);
    if (ddl.synapseTable) {
      if (ddl.synapseTable->partition)
        for (const auto bound : ddl.synapseTable->partition->boundaries) bindDdl(bound, false);
      const auto source = m.source ? std::optional{output(c.model.queries[m.source - 1])} : std::nullopt;
      validateSynapseLayout(c, m, source ? &*source : nullptr);
    }
    if (c.options.extension == SqlExtension::CrateDb) {
      if (ddl.crateTable)
        for (const auto &setting : ddl.crateTable->settings) bindDdl(setting.expression, false);
      validateCrateTable(c, m);
    }
    if (dialectSemanticTraits(c.dialect).isYdb) {
      if (ddl.ydbTable)
        for (const auto &setting : ddl.ydbTable->settings) bindDdl(setting.expression, false);
      validateYdbTable(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr);
    }
    if (ddl.monetDbTable) bindDdl(ddl.monetDbTable->key, true);
    if (ddl.monetDbLink) {
      const auto &link = *ddl.monetDbLink;
      bindDdl(link.lower, false);
      bindDdl(link.upper, false);
      for (auto value : link.values) bindDdl(value, false);
    }
    if (dialectSemanticTraits(c.dialect).isMonetDb)
      validateMonetDbDdl(c, m, visible.size() == 1 ? m.tables[visible.front()].definition.get() : nullptr, catalog);
    bindDdl(ddl.commentValue, false);
    if (ddl.duckDbMacro)
      for (const auto &parameter : ddl.duckDbMacro->parameters) {
        bindDdl(parameter.defaultValue, false);
        std::vector<ExprId> work{parameter.defaultValue};
        std::unordered_set<ExprId> visited;
        while (!work.empty()) {
          checkStop(c);
          const auto id = work.back();
          work.pop_back();
          if (!id || !visited.insert(id).second) continue;
          const auto &expression = m.expressions.at(id);
          const bool volatileCall = expression.kind == ExprKind::Call &&
              (callVolatility(expression, c.dialect) == FunctionVolatility::Volatile ||
               (expression.name.size() == 1 &&
                (asciiUpper(expression.name.front()) == "UUID" ||
                 asciiUpper(expression.name.front()) == "GEN_RANDOM_UUID")));
          if (expression.kind == ExprKind::Name || volatileCall ||
              expression.kind == ExprKind::Parameter || expression.query ||
              expression.kind == ExprKind::Window || expression.extraOrEmpty().window ||
              builtinAggregate(expression, c.dialect)) {
            c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                     "DuckDB macro defaults require constant expressions");
            break;
          }
          work.insert(work.end(), expression.operands.begin(), expression.operands.end());
        }
      }
    for (const auto &opt : ddl.sequenceOptions)
      bindDdl(opt.second, false);
    validatePostgresConstraints(c, m, catalog);
    if (dialectSemanticTraits(c.dialect).isSqlServer) validateSqlServerLocalIndexes(c, m);
    if (dialectSemanticTraits(c.dialect).isMariaDb && ddl.object == ObjectKind::Table) {
      std::unordered_set<std::string> primaryColumns;
      for (const auto &key : ddl.constraints)
        if (key.kind == ConstraintKind::PrimaryKey)
          for (const auto &name : key.columns) primaryColumns.insert(asciiUpper(name));
      const auto verify = [&](const auto &column) {
        if (!column.visibility || column.visibility->visible || column.generated ||
            column.identity != IdentityKind::None ||
            (column.type.name.size() == 1 && asciiUpper(column.type.name.front()) == "SERIAL")) return;
        const bool notNull = column.nullable == false ||
            primaryColumns.count(asciiUpper(column.name)) ||
            std::any_of(column.constraints.begin(), column.constraints.end(),
                        [](const auto &key) { return key.kind == ConstraintKind::PrimaryKey; });
        if (notNull && (!column.defaultValue || m.expressions.at(column.defaultValue).kind == ExprKind::Null))
          c.report(DiagnosticCode::InvalidQueryShape, column.visibility->origin,
                   "a non-null MariaDB invisible column requires a non-NULL default or automatic value");
      };
      for (const auto &column : ddl.definitions) verify(column);
      for (const auto &action : ddl.actions)
        if (action.column) verify(*action.column);
    }
    const bool tableType = dialectSemanticTraits(c.dialect).isSqlServer && ddl.object == ObjectKind::Type;
    if ((s.kind == StatementKind::Create || s.kind == StatementKind::DeclareTableVariable) &&
        (ddl.object == ObjectKind::Table || tableType) && (!ddl.definitions.empty() || ddl.postgresInheritance)) {
      if (!ddl.postgresInheritance && std::all_of(ddl.definitions.begin(), ddl.definitions.end(), [](const auto &column) {
            return column.visibility && !column.visibility->visible;
          }))
        c.report(DiagnosticCode::InvalidQueryShape, s.range, "a table must have a visible column");
      using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
      std::unordered_map<std::string, const Column *> columnsSeen;
      std::unordered_set<std::string> constraintsSeen;
      const auto keyName = [&](const std::string &name) {
        return tableType && names.sqlServerScalarCaseSensitive == false ? asciiUpper(name) : name;
      };
      const bool foldFields = hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns);
      const auto columnKey = [&](const std::string &name) {
        return foldFields ? asciiUpper(name) : keyName(name);
      };
      const TableDefinition *inheritedShape = ddl.postgresInheritance && !m.tables.empty() ?
          m.tables.back().definition.get() : nullptr;
      std::unordered_set<std::string_view> inheritedColumns;
      if (inheritedShape)
        for (const auto &column : inheritedShape->columns) inheritedColumns.insert(column.name);
      std::size_t primaryKeys = 0;
      for (const auto &col : ddl.definitions)
        if (!columnsSeen.emplace(columnKey(col.name), &col).second)
          c.report(DiagnosticCode::DuplicateAlias, col.origin,
                   "duplicate declared column: " + col.name);
      auto validateConstraint = [&](const auto &key) {
        if (key.name && !constraintsSeen.emplace(keyName(*key.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, key.origin,
                   "duplicate constraint name");
        if (key.kind == ConstraintKind::PrimaryKey && ++primaryKeys > 1)
          c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                   "multiple primary keys");
        for (const auto &column : key.columns) {
          const auto entry = columnsSeen.find(columnKey(column));
          if (entry == columnsSeen.end()) {
            if (inheritedShape && (!inheritedShape->complete || inheritedColumns.count(column))) continue;
            if (!tableType || names.sqlServerScalarCaseSensitive.has_value() ||
                std::none_of(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &field) {
                  return asciiUpper(field.name) == asciiUpper(column);
                }))
              c.report(DiagnosticCode::UnknownColumn, key.origin,
                       "constraint column is not declared: " + column);
          } else if (tableType && key.kind == ConstraintKind::PrimaryKey && entry->second->nullable == true) {
            c.report(DiagnosticCode::InvalidQueryShape, entry->second->nullabilityOrigin,
                     "a SQL Server table type primary key column cannot be nullable");
          }
        }
      };
      for (const auto &col : ddl.definitions)
        for (const auto &key : col.constraints)
          validateConstraint(key);
      for (const auto &key : ddl.constraints)
        validateConstraint(key);
    }
    // PostgreSQL aliases may cover just a prefix. ScriptContext validates
    // them against the expanded projection and any prior view declaration.
    if (m.source && !ddl.columns.empty() &&
        !((ddl.object == ObjectKind::View || ddl.object == ObjectKind::MaterializedView) &&
          ((m.derivedTableDefinition && dialectSemanticTraits(activeProfile()).isNativePostgres) || c.options.extension == SqlExtension::DuckDb)) &&
        !(ddl.object == ObjectKind::Table && usesPartialCtasNames(c.options.extension))) {
      const auto definition = output(c.model.queries[m.source - 1]);
      if (definition.arityKnown &&
          definition.columns.size() != ddl.columns.size())
        c.report(DiagnosticCode::InvalidQueryShape, s.range,
                 "DDL column/source query counts differ");
    }
  }
}

} // namespace quesail::sql::compiler::model_detail
