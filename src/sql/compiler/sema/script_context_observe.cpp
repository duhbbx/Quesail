#include "script_context_observe_internal.hpp"

namespace quesail::sql::compiler {
namespace script_context_detail {
struct CnosDbDatabaseLookup {
  bool dropped = false;
  std::shared_ptr<const std::vector<CnosDbDatabaseOption>> options;
};
struct SqlServerPartitionLookup {
  bool found = false;
  bool dropped = false;
  std::shared_ptr<const SqlType> parameterType;
};
struct CreateTableHost {
  Dialect dialect;
  std::function<std::optional<TableDefinition>(const NameResolutionContext &, const std::vector<std::string> &)> findTable;
  std::function<bool(const NameResolutionContext &, const std::vector<std::string> &)> tableLookupComplete;
  std::function<bool(std::string_view, std::string_view)> columnNameEquals;
  std::function<bool(const NameResolutionContext &, const std::string &)> droppedPostgresForeignServer;
  std::function<std::optional<Diagnostic>(const ModelStatement &, const Key &, const TableDefinition *, const TableDefinition *)> checkSpannerViewDependencies;
  std::function<std::uint64_t()> nextPostgresTableIdentity;
  std::function<std::optional<Diagnostic>(TableDefinition &, const BasicPgInheritance<std::vector<std::string>> &, const NameResolutionContext &)> mergePostgresInheritedColumns;
  std::function<CnosDbDatabaseLookup(const NameResolutionContext &, const std::string &)> findCnosDbDatabase;
  std::function<SqlServerPartitionLookup(const std::string &, const std::string &)> findSqlServerPartitionInfo;
};
std::optional<Diagnostic> populateCreatedTableDefinition(
    TableDefinition &table, const ModelProgram &program, const ModelStatement &q,
    const ModelDdl &ddl, const Key &key, bool nativeOracleView, bool onPrebuilt,
    const std::shared_ptr<const BasicOracleView<std::string>> &oracleView,
    const CreateTableHost &host);
} // namespace script_context_detail

std::optional<Diagnostic> ScriptContext::observe(const ModelProgram &program, QueryId id) {
  if (program.sourceExtension != SqlExtension::AuroraDsql || !id || id > program.queries.size())
    return observeStatement(program, id);
  const auto &statement = program.queries[id - 1];
  if (!d->transactionStart) {
    auto error = observeStatement(program, id);
    if (!error && statement.transaction && statement.transaction->action == TransactionAction::Begin)
      d->auroraDsqlWork.readOnly = statement.transaction->access == TransactionAccess::ReadOnly;
    return error;
  }
  auto &work = d->auroraDsqlWork;
  if (work.rejected && statement.transaction && statement.transaction->action == TransactionAction::Commit) {
    d->rewind(*d->transactionStart);
    d->finish();
    return {};
  }
  bool schemaChange = false, write = false;
  std::vector<QueryId> pending{id};
  std::set<QueryId> visited;
  while (!pending.empty()) {
    const auto next = pending.back();
    pending.pop_back();
    if (!next || next > program.queries.size() || !visited.insert(next).second) continue;
    const auto &query = program.queries[next - 1];
    schemaChange |= query.transactionEffect == TransactionEffect::TransactionalDdl;
    write |= query.kind == StatementKind::Insert || query.kind == StatementKind::Update ||
             query.kind == StatementKind::Delete || query.kind == StatementKind::Merge;
    for (const auto &cte : query.ctes) pending.push_back(cte.query);
    if (query.ext().postgresExplain && query.ext().postgresExplain->analyze()) pending.push_back(query.source);
  }
  const auto reject = [&](std::string message) -> std::optional<Diagnostic> {
    work.rejected = true;
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin, std::move(message)};
  };
  if (work.readOnly && (schemaChange || write))
    return reject("Aurora DSQL READ ONLY transactions cannot change data or schema");
  if (schemaChange && work.schemaChange)
    return reject("an Aurora DSQL transaction can contain only one DDL statement");
  if ((schemaChange && work.write) || (write && work.schemaChange))
    return reject("Aurora DSQL cannot mix DDL and data modifications in one transaction");
  auto error = observeStatement(program, id);
  if (!error && d->transactionStart) {
    work.schemaChange |= schemaChange;
    work.write |= write;
  }
  return error;
}

std::optional<Diagnostic> ScriptContext::observeStatement(const ModelProgram &program, QueryId id) {
  if (!id || id > program.queries.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape,
                      {},
                      "invalid script statement reference"};
  if (isOlapExtension(program.sourceExtension)) d->olapIndexes = true;
  if (program.sourceExtension == SqlExtension::CockroachDb) d->cockroachIndexes = true;
  const auto &q = program.queries[id - 1];
  const auto observeIoTDbTree = [&](const ModelProgram &, const ModelStatement &stmt) -> std::optional<Diagnostic> {
    if (stmt.ddl && stmt.ddl->iotDbTree) {
      const auto &definition = *stmt.ddl->iotDbTree;
      auto path = stmt.ddl->name;
      if (!definition.aligned) path.pop_back();
      if (path.size() < 2) return {};
      const auto found = d->iotDbDevices.find(path);
      std::vector<Impl::IoTDbMeasurement> measurements;
      if (found != d->iotDbDevices.end()) measurements = found->second;
      else if (d->iotDbDevices.size() >= 1024)
        return Diagnostic{DiagnosticCode::ResourceLimit, stmt.origin, "IoTDB device context exceeds the script budget"};
      std::size_t bytes = 0;
      if (found == d->iotDbDevices.end()) {
        bytes = sizeof(path);
        for (const auto &component : path) bytes += sizeof(component) + component.size();
      }
      std::set<std::string_view> names;
      for (const auto &item : measurements) {
        names.insert(item.column.name);
        if (item.alias) names.insert(*item.alias);
      }
      for (const auto &item : definition.measurements) {
        if (!names.insert(item.name).second || (item.alias && !names.insert(*item.alias).second))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, item.origin, "IoTDB measurement or alias already exists on the device"};
        bytes += sizeof(Impl::IoTDbMeasurement) + sizeof(SqlType) + item.name.size() +
                 (item.alias ? item.alias->size() : 0);
      }
      if (measurements.size() + definition.measurements.size() > 2048 || bytes > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, stmt.origin, "IoTDB measurement context exceeds the script budget"};
      for (const auto &item : definition.measurements) {
        BasicColumnSpec<std::string, std::vector<std::string>> column;
        column.name = item.name;
        column.type.name.push_back(item.type);
        measurements.push_back({declaredColumn(column, d->dialect), item.alias});
      }
      d->iotDbDevices.insert_or_assign(std::move(path), std::move(measurements));
      d->bytes += bytes;
    } else if (stmt.ext().iotDbCommand && stmt.kind == StatementKind::Drop) {
      const auto &command = *stmt.ext().iotDbCommand;
      d->iotDbCatalogInherited = false;
      for (const auto &path : command.paths) {
        if (!path.wildcards.empty()) {
          // Pattern deletion invalidates exact device hints collected earlier.
          d->iotDbDevices.clear();
          break;
        }
        if (command.kind == IoTDbTreeCommandKind::DeleteDatabases) {
          auto found = d->iotDbDevices.lower_bound(path.parts);
          while (found != d->iotDbDevices.end() && found->first.size() >= path.parts.size() &&
                 std::equal(path.parts.begin(), path.parts.end(), found->first.begin()))
            found = d->iotDbDevices.erase(found);
        } else {
          auto device = path.parts;
          const auto &measurement = path.parts.back();
          device.pop_back();
          if (auto found = d->iotDbDevices.find(device); found != d->iotDbDevices.end()) {
            auto &entries = found->second;
            entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto &item) {
              return item.column.name == measurement || item.alias == measurement;
            }), entries.end());
          }
        }
      }
    }
    return {};
  };

  script_context_detail::ObserveSessionsHost sessionHost{
      *this, d->dialect, d->base, d->names, d->bytes, d->inherited, d->relations,
      d->mysqlHandlers, d->mysqlUserVariables, d->postgresNotificationChannels,
      d->sqlServerCursors, d->ydbParameters, d->ydbDeclarationsOpen, d->h2Mode,
      d->sqlAnywhereQuotedIdentifier, d->sqlAnywhereLimitKeyword, d->sqlAnywhereLimitNonKeyword,
      d->sqlServerQuotedIdentifier, d->sqlServerAnsiNulls, d->babelfishPendingQuotedIdentifier,
      d->babelfishPendingRowversion, d->babelfishEstimatedPlan, d->crateObjectKeyOverride,
      d->synapseMultiColumnDistribution, d->polarSessionSkipPartitionValidation,
      d->polarEffectiveSkipPartitionValidation, d->pgDefaultRoutinePolicy,
      d->pgSessionRoutinePolicy, d->pgEffectiveRoutinePolicy, d->ivoryDefaultMode,
      d->ivorySessionMode, d->ivoryEffectiveMode, d->edbDefaults, d->edbSession,
      d->edbEffective, d->redshiftDefaults, d->redshiftSession, d->redshiftEffective,
      d->pgSessionPrincipalUnknown, d->pgEffectivePrincipalUnknown, d->selectedSchema,
      d->drillPlugin, d->sqlServerDatabase, d->trinoCatalog, d->trinoSchema,
      d->olapCatalog, d->oracleSessionSchema, d->oracleGroupByPosition, d->vitessTarget,
      d->vitessInTransaction, d->vitessVSchema, d->mysqlNdbDisk, d->olapRefreshes,
      d->olapRefreshBytes, d->olapRefreshOverflow, d->dorisDatabases, d->dorisDatabaseBytes,
      d->cursorNamespaceComplete, d->preparedNamespaceComplete, d->cursorGeneration,
      d->auroraDsqlWork.rejected,
      [&]() { return d->transactionStart.has_value(); },
      [&]() { return d->baseCurrent(); },
      [&](bool fromSavepoint) { d->begin(fromSavepoint); },
      [&]() { d->finish(); },
      [&](bool typeDdlRollbackUnknown) { d->rewind(*d->transactionStart, typeDdlRollbackUnknown); },
      [&]() { return d->savepoints.size(); },
      [&](const std::string &name) { d->savepoints.push_back({name, d->checkpoint()}); },
      [&](const std::string &name, bool isRollbackTo, bool typeDdlRollbackUnknown) {
        const auto found = std::find_if(d->savepoints.rbegin(), d->savepoints.rend(),
                                       [&](const auto &point) { return point.name == name; });
        if (found == d->savepoints.rend()) return false;
        if (isRollbackTo) {
          d->rewind(found->checkpoint, typeDdlRollbackUnknown);
          d->savepoints.erase(found.base(), d->savepoints.end());
        } else {
          d->savepoints.erase(std::prev(found.base()), d->savepoints.end());
          if (d->startsWithSavepoint && d->savepoints.empty()) d->finish();
        }
        return true;
      },
      [&](bool keepMySqlSession) { d->clearDeclarations(keepMySqlSession); },
      [&](std::string s) { return d->canonical(std::move(s)); },
      [&](const NameResolutionContext &ctx, const std::vector<std::string> &name) { return d->key(ctx, name); },
      [&](const NameResolutionContext &ctx, const std::vector<std::string> &parts) { return d->olapRefreshKey(ctx, parts); },
      [&](const std::string &catalog) -> std::optional<std::string> {
        for (const auto *layer = this; layer; ) {
          const auto found = layer->d->dorisDatabases.find(catalog);
          if (found != layer->d->dorisDatabases.end()) return found->second;
          layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
        }
        return std::nullopt;
      },
      [&](Key k, DeclaredRelation r, SourceRange o) { return d->put(std::move(k), std::move(r), o); },
      [&](std::string_view name) { return d->cqlKeyspaceState(name); },
      [&](const Key &k) { return d->h2SchemaState(k); },
      [&]() { return d->visibleNdbDisk(); },
      observeIoTDbTree,
      [&](const ModelProgram &p, const ModelStatement &s) { return d->observeSqlAnywhereVariable(p, s, *this); },
      [&](const ModelStatement &s) { return d->observePinotTable(s, *this); },
      [&](const ModelStatement &s, SqlExtension ext) { return observeDorisPolicy(s, ext); },
      [&](const ModelStatement &s) { return d->observeCouchbaseNamespace(s, *this); },
      [&](const ModelStatement &s) { return d->observeCouchbaseIndex(s); },
      [&](const ModelStatement &s) { return d->observeCqlKeyspace(s); },
      [&](const ModelStatement &s) { return d->observeDb2zStorage(s); },
      [&](const ModelPgPublication &pub, const NameResolutionContext &ctx) {
        return d->observePostgresPublication(pub, ctx);
      },
      [&](const ModelSpannerStream &stream, const NameResolutionContext &ctx) {
        return d->observeSpannerChangeStream(stream, ctx);
      },
      [&](const ModelPgSubscription &sub, const NameResolutionContext &ctx) {
        return d->observePostgresSubscription(sub, ctx);
      },
      [&](bool local, std::shared_ptr<const std::vector<PgSearchPathEntry>> entries, bool unknown) {
        d->pgEffectivePath = unknown ? Impl::PgPathState{{}, true} : Impl::PgPathState{std::move(entries), false};
        if (!local) d->pgSessionPath = d->pgEffectivePath;
      },
      [&](const DrillQuotingChange &quoting) {
        if (!d->drillQuotingState) d->drillQuotingState.emplace();
        auto &changes = *d->drillQuotingState;
        (quoting.system ? changes.system : changes.session) = quoting;
      },
      [&]() {
        switch (d->oracleTransaction) {
        case Impl::OracleTransaction::Current: return script_context_detail::OracleTxState::Current;
        case Impl::OracleTransaction::Active: return script_context_detail::OracleTxState::Active;
        case Impl::OracleTransaction::ReadOnly: return script_context_detail::OracleTxState::ReadOnly;
        }
        return script_context_detail::OracleTxState::Current;
      },
      [&](script_context_detail::OracleTxState state) {
        switch (state) {
        case script_context_detail::OracleTxState::Current: d->oracleTransaction = Impl::OracleTransaction::Current; break;
        case script_context_detail::OracleTxState::Active: d->oracleTransaction = Impl::OracleTransaction::Active; break;
        case script_context_detail::OracleTxState::ReadOnly: d->oracleTransaction = Impl::OracleTransaction::ReadOnly; break;
        }
      },
      [&](const std::string &name) -> std::optional<script_context_detail::CursorEntry> {
        const auto found = d->cursors.find(name);
        if (found == d->cursors.end()) return std::nullopt;
        return script_context_detail::CursorEntry{
            found->second.generation, found->second.open, found->second.held, found->second.scroll};
      },
      [&](const std::string &name, script_context_detail::CursorEntry entry) {
        d->cursors[name] = {entry.generation, entry.open, entry.held, entry.scroll};
      },
      [&]() { return d->cursors.size(); },
      [&]() { d->cursors.clear(); },
      [&]() {
        for (auto &[name, cursor] : d->cursors) {
          (void)name;
          if (!cursor.held) cursor.open = false;
        }
      },
      [&](const std::string &name) -> std::optional<script_context_detail::PreparedEntry> {
        const auto found = d->prepared.find(name);
        if (found == d->prepared.end()) return std::nullopt;
        return script_context_detail::PreparedEntry{
            found->second.allocated, found->second.parameters, found->second.preservesHandles};
      },
      [&](const std::string &name, script_context_detail::PreparedEntry entry) {
        d->prepared[name] = {entry.allocated, entry.parameters, entry.preservesHandles};
      },
      [&]() { return d->prepared.size(); },
      [&]() { d->prepared.clear(); }};
  if (const auto sessionStep = script_context_detail::observeSessionStatement(program, id, q, sessionHost);
      sessionStep.handled)
    return sessionStep.error;
  if (q.ext().postgresRole) return d->observePostgresRole(*q.ext().postgresRole);
  if (q.ext().mySqlAccount) return d->observeMySqlAccounts(*q.ext().mySqlAccount, q.origin);
  if (q.ext().mySqlReplication && q.ext().mySqlReplication->action == MySqlReplicationAction::FlushPrivileges) {
    d->forgetMySqlAccounts();
    return {};
  }
  script_context_detail::ObserveQueriesHost queryHost{
      *this, d->dialect, d->base, d->names, d->bytes, d->inherited,
      d->olapIndexes, d->cockroachIndexes, d->relations, d->objects,
      d->mysqlHandlers, d->staleOracleSignatures, d->oracleSessionSchema,
      d->polarEffectiveSkipPartitionValidation,
      [&]() { return d->transactionStart.has_value(); },
      [&]() { return d->baseCurrent(); },
      [&]() { d->finish(); },
      [&]() { d->clearDeclarations(); },
      [&](const std::function<std::optional<Diagnostic>()> &fn) -> std::optional<Diagnostic> {
        const auto checkpoint = d->checkpoint();
        const bool standalone = !d->transactionStart;
        if (standalone) d->begin();
        auto error = fn();
        if (error) d->rewind(checkpoint);
        if (standalone) d->finish();
        return error;
      },
      [&](std::string s) { return d->canonical(std::move(s)); },
      [&](const NameResolutionContext &ctx, const std::vector<std::string> &name) { return d->key(ctx, name); },
      [&](const std::string &db, const std::string &schema, const std::string &name) {
        return d->packageKey(db, schema, name);
      },
      [&](CatalogObjectKind kind, const NameResolutionContext &ctx,
          const std::vector<std::string> &name, const std::string &parent) {
        return d->objectKey(kind, ctx, name, parent);
      },
      [&](Key k, DeclaredRelation r, SourceRange o) { return d->put(std::move(k), std::move(r), o); },
      [&](Impl::ObjectKey k, std::optional<CatalogObjectDefinition> v) { d->putObject(std::move(k), std::move(v)); },
      [&](const Key &k, const DeclaredRelation &r) { return Impl::relationCharge(k, r); },
      [&](const ModelProgram &p, QueryId qid) { return d->output(p, qid); },
      [&](RoutineDefinition def, bool dropped, SourceRange o) { return d->recordRoutine(std::move(def), dropped, o); },
      [&](const Key &k) { return d->h2SchemaState(k); },
      [&](std::string_view name) { return d->cqlKeyspaceState(name); },
      [&](std::string_view name) { return d->cqlShadowsBase(name); },
      [&](const ModelStatement &s) { return d->spannerStreamDependency(s); },
      [&](const ModelStatement &s) { return d->observePostgresForeignData(s); },
      [&](const ModelStatement &s) { return d->observeMySqlTablespace(s); },
      [&](const ModelStatement &s) { return d->observePostgresType(s, *this); },
      [&](const ModelProgram &p, const ModelStatement &s) { return d->observeDuckDbMacro(p, s); },
      [&](const ModelStatement &s) { return d->observePostgresNamespace(s); },
      [&](const std::string &name) -> std::pair<bool, std::optional<script_context_detail::OracleTablespaceState>> {
        const auto found = d->oracleTablespaces.find(name);
        if (found == d->oracleTablespaces.end()) return {false, std::nullopt};
        if (!found->second) return {true, std::nullopt};
        return {true, script_context_detail::OracleTablespaceState{found->second->kind, found->second->bigfile}};
      },
      [&]() { return d->oracleTablespaces.size(); },
      [&](const std::string &name, std::optional<script_context_detail::OracleTablespaceState> entry) {
        std::optional<Impl::OracleTablespace> mapped;
        if (entry) mapped = Impl::OracleTablespace{entry->kind, entry->bigfile};
        d->oracleTablespaces.insert_or_assign(name, std::move(mapped));
      },
      [&](const std::string &name) { d->oracleTablespaces.erase(name); },
      [&](const Key &k) { return d->packages.count(k) != 0; },
      [&]() { return d->packages.size(); },
      [&](const Key &owner, script_context_detail::PackageDeclarationData data) {
        if (d->transactionStart) d->remember(d->packages, d->packageUndo, owner);
        d->packages.insert_or_assign(owner, Impl::Package{
            std::move(data.routines), std::move(data.variables), std::move(data.types)});
      },
      [&](const Key &target, bool procedure) {
        d->routines.erase(std::remove_if(d->routines.begin(), d->routines.end(), [&](const auto &routine) {
          if (!routine.packageName.empty() || routine.procedure != procedure) return false;
          const auto key = d->packageKey(routine.database, routine.schema, routine.name);
          return key.database == target.database && key.schema == target.schema && key.name == target.name;
        }), d->routines.end());
      }};
  if (const auto queryStep = script_context_detail::observeCatalogOrNonRelationDdl(program, q, queryHost);
      queryStep.handled)
    return queryStep.error;
  const auto &ddl = *q.ddl;
  if (q.context.derbySchemaUnknown && ddl.name.size() == 1) return {};
  std::optional<NameResolutionContext> db2iCreateNamespace;
  if (q.context.db2iLibraryLookup && q.kind == StatementKind::Create && ddl.name.size() == 1) {
    if (!q.context.db2iCurrentLibrary) return {};
    db2iCreateNamespace = q.context;
    db2iCreateNamespace->db2iLibraryLookup = false;
    db2iCreateNamespace->schema = *q.context.db2iCurrentLibrary;
  }
  const auto &ddlNames = db2iCreateNamespace ? *db2iCreateNamespace : q.context;
  const auto targetKey = [&](const std::vector<std::string> &name) {
    if (const auto owners = sqlServerOwners(ddlNames, name, false); !owners.empty()) {
      // CREATE declares in the first owner. ALTER and DROP may instead
      // resolve to dbo. Store a single physical key for both spellings.
      if (q.kind != StatementKind::Create) {
        if (const auto target = findTable(ddlNames, name); target && !target->schema.empty())
          return d->relationKey(ddlNames, {target->schema, name.front()});
      }
      return d->relationKey(ddlNames, {owners.front(), name.front()});
    }
    if (ddlNames.db2iLibraryLookup && name.size() == 1)
      if (const auto target = findTable(ddlNames, name))
        return d->relationKey(ddlNames, {target->schema, name.front()});
    return d->relationKey(ddlNames, name);
  };
  auto key = q.kind == StatementKind::Create && !dialectScriptTraits(d->dialect).isSqlServer
      ? d->key(ddlNames, ddl.name) : targetKey(ddl.name);
  const bool mysqlTable = dialectScriptTraits(d->dialect).isMySql && program.sourceExtension == SqlExtension::None &&
                          ddl.object == ObjectKind::Table;
  if (mysqlTable && ddl.temporary) d->mysqlTemporaryLayers = true;
  if (mysqlTable && d->mysqlTemporaryLayers) {
    if (q.kind == StatementKind::Create && ddl.temporary) {
      key.localTemporary = true;
      const auto *local = d->scopedRelation(key, true);
      if (local && local->state == State::Present) {
        if (ddl.ifNotExists) return {};
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "temporary table already declared in this session"};
      }
    } else if (q.kind == StatementKind::Alter) {
      key = d->visibleOwner(key);
    } else if (q.kind == StatementKind::Rename) {
      for (const auto &rename : ddl.renames)
        if (d->visibleOwner(targetKey(rename.first)).localTemporary)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "RENAME TABLE cannot move a temporary table"};
    }
  }
  if (dialectScriptTraits(d->dialect).isSqlAnywhere && !ddl.name.empty() && ddl.object == ObjectKind::Table) {
    const auto *local = d->scopedRelation(key, true);
    const bool localExists = local && local->state == State::Present;
    if (q.kind == StatementKind::Create) {
      key.localTemporary = ddl.sqlAnywhereTemporaryTable && ddl.sqlAnywhereTemporaryTable->local();
      if (!key.localTemporary && localExists)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SQL Anywhere local temporary table already occupies this name in the session"};
      if (key.localTemporary && localExists) {
        if (ddl.ifNotExists) return {};
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SQL Anywhere local temporary table already exists in this scope"};
      }
    } else if (q.kind == StatementKind::Alter && localExists) {
      key.localTemporary = true;
    }
  }
  if (ddl.hasExt<DerbyTemporaryTable>()) {
    key.localTemporary = true;
    const auto *local = d->scopedRelation(key, true);
    if (local && local->state == State::Present)
      return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin,
                        "Derby declared temporary table already exists in SESSION"};
  }
  const auto &oracleView = ddl.oracleView;
  if (q.kind == StatementKind::Alter && oracleView) {
    const auto view = findTable(q.context, ddl.name);
    if (!view) {
      if (!ddl.ifExists && tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Oracle view to alter does not exist"};
      return {};
    }
    if (view->kindKnown && view->kind != ddl.object)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle view maintenance targets a different object kind"};
    const auto action = oracleView->action;
    if (action != OracleViewAction::ReadOnly && action != OracleViewAction::ReadWrite) {
      if (action == OracleViewAction::Compile || ddl.object != ObjectKind::View) return {};
      auto definition = *view;
      if (auto diagnostic = alterOracleViewConstraints(definition, *oracleView)) return diagnostic;
      return d->put(std::move(key), {State::Present, std::move(definition)}, q.origin);
    }
    if (view->oracleEditioningView == false)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, oracleView->origin, "only Oracle editioning views can change their read mode"};
    auto definition = *view;
    definition.oracleViewReadOnly = action == OracleViewAction::ReadOnly;
    return d->put(std::move(key), {State::Present, std::move(definition)}, q.origin);
  }
  if (q.kind == StatementKind::Drop && oracleView && oracleView->action == OracleViewAction::PreserveTable) {
    auto view = findTable(q.context, ddl.name);
    if (!view) {
      if (!tableLookupComplete(q.context, ddl.name))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Oracle materialized view to drop does not exist"};
    }
    if (view->kindKnown && view->kind != ObjectKind::MaterializedView) {
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "PRESERVE TABLE requires an Oracle materialized view"};
    }
    view->kind = ObjectKind::Table;
    view->kindKnown = true;
    return d->put(std::move(key), {State::Present, std::move(*view)}, q.origin);
  }
  const bool explicitPostgresPath = dialectScriptTraits(d->dialect).isPostgres &&
      (q.context.postgresSearchPath || q.context.postgresSearchPathUnknown);
  if (explicitPostgresPath && q.kind == StatementKind::Create && ddl.temporary) key.schema = "pg_temp";
  if (explicitPostgresPath && !ddl.temporary && ddl.name.size() == 1) {
    if (q.kind == StatementKind::Create && key.schema.empty()) return {};
    if (q.kind == StatementKind::Alter) {
      if (!tableLookupComplete(q.context, ddl.name)) return {};
      if (const auto target = findTable(q.context, ddl.name)) key.schema = target->schema;
    }
  }
  const bool spannerViewRules = program.sourceExtension == SqlExtension::Spanner ||
                                program.sourceExtension == SqlExtension::SpannerPostgres;
  if (spannerViewRules) {
    if (q.kind == StatementKind::Drop) {
      const auto &drops = ddl.names.empty() ? std::vector<std::vector<std::string>>{ddl.name} : ddl.names;
      for (const auto &name : drops)
        if (const auto error = d->checkSpannerViewDependencies(q, targetKey(name))) return error;
    }
    if (q.kind == StatementKind::Rename)
      for (const auto &rename : ddl.renames)
        if (const auto error = d->checkSpannerViewDependencies(q, targetKey(rename.first))) return error;
    if (q.kind == StatementKind::Alter)
      for (const auto &action : ddl.actions) {
        const bool relation = action.kind == AlterKind::RenameTable;
        const bool column = action.name && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn);
        if (relation || column)
          if (const auto error = d->checkSpannerViewDependencies(q, key, nullptr, nullptr,
                                                               column ? &*action.name : nullptr, action.origin))
            return error;
      }
  }
  const bool tracksIndexes = (ddl.object == ObjectKind::Table &&
      (hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) ||
       isDorisGrammar(program.sourceExtension))) ||
      (program.sourceExtension == SqlExtension::StarRocks &&
       (ddl.object == ObjectKind::Table || ddl.object == ObjectKind::MaterializedView));
  const auto putTable = [&](Key identity, TableDefinition table, bool keepIndexes,
                            std::optional<Impl::RelationChange> related = {}) -> std::optional<Diagnostic> {
    Impl::IndexEdits edits;
    if (tracksIndexes && identity.name == key.name)
      if (auto error = d->stageIndexEdits(*this, q, table, keepIndexes, edits))
        return error;
    const auto prior = d->relations.find(key);
    const bool inheritIndexes = keepIndexes &&
        (prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects);
    if (auto error = d->put(std::move(identity), {State::Present, std::move(table), inheritIndexes},
                            q.origin, edits.bytes, std::move(related)))
      return error;
    d->commitIndexEdits(std::move(edits));
    return {};
  };
  if (dialectScriptTraits(d->dialect).isVertica && q.kind != StatementKind::Create) {
    const bool projectionCommand = ddl.object == ObjectKind::Projection;
    const auto validateProjectionKind = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto relation = findTable(ddlNames, name);
      if (relation && relation->kindKnown &&
          (relation->kind == ObjectKind::Projection ? !projectionCommand :
             projectionCommand && d->relations.count(targetKey(name))))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "this Vertica DDL targets the wrong relation kind: " + name.back()};
      if (projectionCommand && !relation && !ddl.ifExists && d->relations.count(targetKey(name)) &&
          tableLookupComplete(ddlNames, name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "Vertica projection was dropped or renamed earlier: " + name.back()};
      return {};
    };
    if (auto error = validateProjectionKind(ddl.name)) return error;
    for (const auto &name : ddl.names)
      if (auto error = validateProjectionKind(name)) return error;
    if (ddl.verticaProjection && q.kind == StatementKind::Alter) {
      const auto &command = *ddl.verticaProjection;
      auto relation = findTable(ddlNames, ddl.name);
      if (!relation || relation->kind != ObjectKind::Projection) return {};
      using Action = VerticaProjectionAction;
      switch (command.action) {
      case Action::Rename: {
        const std::vector<std::string> destination{key.schema, *command.rename};
        auto context = ddlNames;
        context.database = key.database;
        auto newKey = d->key(context, destination);
        if (!(newKey < key) && !(key < newKey)) return {};
        if (findTable(context, destination))
          return Diagnostic{DiagnosticCode::DuplicateAlias, command.origin, "Vertica projection rename destination already exists"};
        relation->name = *command.rename;
        return putTable(std::move(newKey), std::move(*relation), false,
                        Impl::RelationChange{std::move(key), {State::Absent, {}}});
      }
      case Action::Enable:
      case Action::Disable:
        relation->verticaProjectionEnabled = command.action == Action::Enable;
        break;
      case Action::SetRange:
      case Action::RemoveRange:
        if (relation->verticaProjectionHasRange == false)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, command.origin,
                            "Vertica ALTER PARTITION RANGE requires an existing range projection"};
        relation->verticaProjectionHasRange = command.action == Action::SetRange &&
            (q.expressions.at(command.lower).kind != ExprKind::Null ||
             q.expressions.at(command.upper).kind != ExprKind::Null);
        break;
      default: return {};
      }
      return putTable(std::move(key), std::move(*relation), true);
    }
  }
  if (ddl.snowflakeDynamicTable && q.kind != StatementKind::Create) {
    const auto &dynamic = *ddl.snowflakeDynamicTable;
    const auto checkTarget = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto relation = findTable(ddlNames, name);
      if (relation && !relation->snowflakeDynamicTable) {
        const auto local = d->relations.find(targetKey(name));
        if ((relation->kindKnown && relation->kind != ObjectKind::Table) ||
            (local != d->relations.end() && local->second.state == State::Present))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                            "Snowflake DYNAMIC TABLE action targets a different relation kind: " + name.back()};
      }
      if (!relation && !ddl.ifExists && tableLookupComplete(ddlNames, name))
        return Diagnostic{DiagnosticCode::UnknownTable, dynamic.origin,
                          "Snowflake dynamic table does not exist: " + name.back()};
      return {};
    };
    if (dynamic.action == SnowflakeDynamicAction::Refresh) {
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                          "Snowflake dynamic table refresh cannot run inside a transaction block"};
      std::set<Key> visited;
      for (const auto &name : ddl.names) {
        if (auto error = checkTarget(name)) {
          if (ddl.ifExists) continue;
          return error;
        }
        if (ddl.ifExists && tableLookupComplete(ddlNames, name) && !findTable(ddlNames, name)) continue;
        if (!visited.insert(targetKey(name)).second)
          return Diagnostic{DiagnosticCode::DuplicateAlias, dynamic.origin,
                            "Snowflake dynamic table refresh repeats a target: " + name.back()};
      }
      return {};
    }
    if (auto error = checkTarget(ddl.name)) return error;
    if (q.kind == StatementKind::Alter) {
      auto relation = findTable(ddlNames, ddl.name);
      if (!relation) return {};
      if (dynamic.action == SnowflakeDynamicAction::Rename) {
        const auto &destination = ddl.renames.front().second;
        auto destinationNames = ddlNames;
        destinationNames.database = key.database;
        destinationNames.schema = key.schema;
        auto newKey = d->key(destinationNames, destination);
        if (!(key < newKey) && !(newKey < key)) return {};
        if (findTable(destinationNames, destination))
          return Diagnostic{DiagnosticCode::DuplicateAlias, dynamic.origin,
                            "Snowflake dynamic table rename destination already exists"};
        relation->database = newKey.database;
        relation->schema = newKey.schema;
        relation->name = newKey.name;
        return putTable(std::move(newKey), std::move(*relation), false,
                        Impl::RelationChange{std::move(key), {State::Absent, {}}});
      }
      if (!relation->snowflakeDynamicTable) return {};
      auto catalog = std::make_shared<SnowflakeDynamicTableCatalog>(*relation->snowflakeDynamicTable);
      if (dynamic.action == SnowflakeDynamicAction::Set) {
        if (catalog->transient && dynamic.retentionDays && *dynamic.retentionDays > 1)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                            "Snowflake transient dynamic tables can retain data for at most one day"};
        if (dynamic.lag) {
          catalog->lag = dynamic.lag;
          catalog->schedulerEnabled = true;
        }
        if (dynamic.schedulerEnabled) {
          if (*dynamic.schedulerEnabled && !catalog->lag)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                              "Snowflake dynamic table scheduling needs TARGET_LAG"};
          catalog->schedulerEnabled = *dynamic.schedulerEnabled;
          if (!catalog->schedulerEnabled) catalog->lag.reset();
        }
        if (dynamic.warehouse) catalog->warehouse = dynamic.warehouse;
      } else {
        catalog->suspended = dynamic.action == SnowflakeDynamicAction::Suspend;
      }
      relation->snowflakeDynamicTable = std::move(catalog);
      return putTable(std::move(key), std::move(*relation), true);
    }
  }
  if (q.kind == StatementKind::Drop) {
    const auto names = ddl.names.empty()
                           ? std::vector<std::vector<std::string>>{ddl.name}
                           : ddl.names;
    if (syntaxDialectTraits(program.sourceProfile(q)).isNativePostgres &&
        (ddl.object == ObjectKind::View || ddl.object == ObjectKind::MaterializedView)) {
      // Check every target before recording any removal. IF EXISTS suppresses
      // an absent view, not a table or materialized view with the same name.
      for (const auto &name : names) {
        if (name.empty()) continue;
        const auto target = findTable(q.context, name);
        if (target && target->kindKnown && target->kind != ddl.object)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "删除的视图与现有对象类型不一致：" + name.back()};
        if (!target && !ddl.ifExists && tableLookupComplete(q.context, name))
          return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "要删除的视图不存在：" + name.back()};
      }
    }
    if (dialectScriptTraits(d->dialect).isPostgres && ddl.object == ObjectKind::Table) {
      std::set<std::uint64_t> inheritanceRoots;
      bool mayHaveDescendants = false;
      for (const auto &name : names) {
        const auto current = findTable(q.context, name);
        if (!current) continue;
        if (program.sourceExtension == SqlExtension::None && current->kindKnown &&
            (current->kind == ObjectKind::View || current->kind == ObjectKind::MaterializedView))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "DROP TABLE 不能用于删除视图：" + current->name};
        if (ddl.postgresForeignTable ? !current->postgresForeignServer : current->postgresForeignServer.has_value())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "DROP TABLE and DROP FOREIGN TABLE address different relation kinds"};
        if (current->postgresTableIdentity) {
          inheritanceRoots.insert(current->postgresTableIdentity);
          mayHaveDescendants |= !current->noDescendantsKnown;
        }
      }
      if (ddl.dropBehavior != DropBehavior::Cascade && mayHaveDescendants &&
          !d->postgresInheritanceDescendants(std::move(inheritanceRoots)).empty())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "a PostgreSQL table in this script still inherits the target"};
    }
    if (program.sourceExtension == SqlExtension::Db2ForZos && ddl.object == ObjectKind::Table)
      for (const auto &name : names)
        if (const auto table = findTable(ddlNames, name); table && table->db2zTable &&
            table->db2zTable->restrictOnDrop && table->db2zTable->restrictOnDrop->value)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "Db2 for z/OS table is protected by RESTRICT ON DROP: " + table->name};
    for (const auto &name : names) {
      if (ddlNames.db2iLibraryLookup && name.size() == 1 && !tableLookupComplete(ddlNames, name)) continue;
      auto target = targetKey(name);
      // DROP TEMPORARY never eliminates a permanent declaration, even
      // when IF EXISTS finds no temporary table in this script.
      if (mysqlTable && ddl.temporary) {
        target.localTemporary = true;
      } else if (d->layeredRelation(target) && ddl.object == ObjectKind::Table) {
        if (const auto *local = d->scopedRelation(target, true); local && local->state == State::Present)
          target.localTemporary = true;
      }
      if (explicitPostgresPath && name.size() == 1) {
        if (!tableLookupComplete(q.context, name)) continue;
        const auto table = findTable(q.context, name);
        if (!table) continue;
        target.schema = table->schema;
      }
      if (auto error = d->put(target, {State::Absent, {}}, q.origin))
        return error;
      if (dialectScriptTraits(d->dialect).isMonetDb && ddl.object == ObjectKind::Table)
        d->updateMonetDbIndexParents(target);
      if (dialectScriptTraits(d->dialect).isCassandra && ddl.object == ObjectKind::Table) {
        for (auto index = d->objects.begin(); index != d->objects.end();) {
          const auto &identity = std::get<1>(index->first);
          if (std::get<0>(index->first) == CatalogObjectKind::Index && index->second &&
              identity.database == target.database && identity.schema == target.schema &&
              index->second->parent == target.name)
            index = d->objects.erase(index);
          else ++index;
        }
      }
    }
    // CASCADE can affect dependent objects outside the declared table itself.
    if (ddl.dropBehavior == DropBehavior::Cascade ||
        ddl.dropBehavior == DropBehavior::CascadeConstraints)
      invalidate();
    return {};
  }
  const bool replacingView = q.kind == StatementKind::Alter && ddl.object == ObjectKind::View && q.source;
  if (q.kind == StatementKind::Create || replacingView) {
    const bool nativeOracleView = dialectScriptTraits(program.sourceDialect).isOracle &&
        usesCoreSqlGrammar(program.sourceExtension) && ddl.object == ObjectKind::View;
    const bool onPrebuilt = oracleView && oracleView->build == OracleMaterializedBuild::Prebuilt;
    if (ddl.hasExt<SpannerViewSecurity>()) {
      const auto target = findTable(q.context, ddl.name);
      if (target && (!ddl.orReplace || (target->kindKnown && target->kind != ObjectKind::View)))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "Spanner view name already belongs to a relation"};
    }
    if (replacingView) {
      const auto target = findTable(q.context, ddl.name);
      if (!target && tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "view to alter does not exist"};
      if (target && target->kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "view definition targets a different object kind"};
    }
    std::optional<Impl::RelationChange> db2iReplacement;
    std::shared_ptr<const Db2iObjectOptions> inheritedDb2iNames;
    if (isDb2ForI(program.sourceExtension)) {
      const auto logical = d->relationKey(ddlNames, ddl.name);
      const auto previous = d->relations.find(logical);
      const bool exists = previous != d->relations.end() && previous->second.state == State::Present;
      const auto *system = ddl.db2iObject && ddl.db2iObject->systemName ?
          &*ddl.db2iObject->systemName : nullptr;
      if (exists && logical.name != key.name) {
        if (!ddl.orReplace || system || previous->second.table.kind != ddl.object)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "SQL object name is already used as a Db2 for i system name"};
        key = logical;
        inheritedDb2iNames = previous->second.table.db2iObject;
      }
      if (system) {
        auto physical = ddl.name;
        physical.back() = system->name;
        const auto used = d->relationKey(ddlNames, physical);
        const auto registered = d->relations.find(used);
        const bool systemExists = registered != d->relations.end() && registered->second.state == State::Present;
        if (exists && (!systemExists || used.name != key.name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "SQL object name is already registered with another Db2 for i system name"};
        if (systemExists && used.name != key.name) {
          if (!ddl.orReplace || registered->second.table.kind != ddl.object)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, system->origin,
                              "Db2 for i system object name is already used in this library: " + system->name};
          db2iReplacement = Impl::RelationChange{used, {State::Absent, {}}};
        }
      }
    }
    auto prior = d->relations.find(key);
    if (prior != d->relations.end() && prior->second.state == State::Present &&
        !ddl.ifNotExists && !ddl.orReplace && !ddl.sqlServerCreateOrAlter && !replacingView && !ddl.temporary &&
        !(onPrebuilt && prior->second.table.kind == ObjectKind::Table))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "relation is already declared in this script context"};
    if (ddl.ifNotExists && mysqlTable && !key.localTemporary && d->visibleOwner(key).localTemporary) {
      // A permanent CREATE is guarded by the permanent namespace, even
      // though subsequent reads still resolve to the temporary table.
      if (const auto *permanent = d->scopedRelation(key, false)) {
        if (permanent->state != State::Absent) return {};
      } else {
        const auto *base = d->unscopedBaseCatalog();
        if (base && base->findTable(q.context, ddl.name)) return {};
        if (!base || !base->tableLookupComplete(q.context, ddl.name))
          return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      }
    } else if (ddl.ifNotExists && !key.localTemporary) {
      const auto existing = findTable(q.context, ddl.name);
      if (existing && (!onPrebuilt || existing->kind != ObjectKind::Table))
        return {};
      if (!tableLookupComplete(q.context, ddl.name))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
    }
    TableDefinition table;
    if (ddl.snowflakeClone) {
      const auto &clone = *ddl.snowflakeClone;
      const auto source = clone.snapshot ? std::optional<TableDefinition>{} : findTable(q.context, clone.source);
      if (source) table = *source;
      else table.complete = table.arityKnown = false;
    } else if (ddl.virtualTable) {
      table.complete = table.arityKnown = false;
    } else if (ddl.postgresPartitionLink) {
      const auto parent = findTable(q.context, ddl.postgresPartitionLink->relation);
      if (parent) table = *parent;
      else table.complete = table.arityKnown = false;
      table.rowSecurityDisabledKnown = false;
    } else if (!ddl.likeTable.empty()) {
      auto existing = findTable(q.context, ddl.likeTable);
      if (existing)
        table = *existing;
      else if (dialectScriptTraits(d->dialect).isSqlAnywhere && tableLookupComplete(q.context, ddl.likeTable))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "SQL Anywhere LIKE source table does not exist"};
      else
        table.complete = table.arityKnown = false;
    } else if (q.derivedTableDefinition) {
      table = *q.derivedTableDefinition;
    } else if (q.source) {
      table = d->output(program, q.source);
    }
    if (program.sourceExtension == SqlExtension::MySqlNdb && ddl.object == ObjectKind::Table && !ddl.engine.empty())
      table.mysqlNdbEngine = mysqlNdbEngine(ddl.engine);
    if (ddl.db2zTable) {
      if (auto error = d->db2zCatalog().checkTable(*ddl.db2zTable, ddl)) return error;
      const auto &location = ddl.db2zTable->location;
      if (location && location->kind == Db2zTableLocation::Kind::TableSpace)
        for (const auto &[identity, relation] : d->relations) {
          if (relation.state != State::Present || !relation.table.db2zTable) continue;
          const auto &previousLocation = relation.table.db2zTable->location;
          if (previousLocation && previousLocation->kind == Db2zTableLocation::Kind::TableSpace &&
              previousLocation->database->name == location->database->name &&
              previousLocation->target->name == location->target->name)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, location->target->origin,
                              "Db2 for z/OS universal table space already contains a table: " + identity.name};
        }
      table.db2zTable = ddl.db2zTable;
    }
    if (isDb2ForI(program.sourceExtension)) {
      table.db2iObject = ddl.db2iObject;
      if (inheritedDb2iNames && inheritedDb2iNames->systemName) {
        auto names = table.db2iObject ? std::make_shared<Db2iObjectOptions>(*table.db2iObject)
                                    : std::make_shared<Db2iObjectOptions>();
        names->systemName = inheritedDb2iNames->systemName;
        table.db2iObject = std::move(names);
      }
    }
    script_context_detail::CreateTableHost createHost;
    createHost.dialect = d->dialect;
    createHost.findTable = [&](const NameResolutionContext &ctx, const std::vector<std::string> &name) {
      return findTable(ctx, name);
    };
    createHost.tableLookupComplete = [&](const NameResolutionContext &ctx, const std::vector<std::string> &name) {
      return tableLookupComplete(ctx, name);
    };
    createHost.columnNameEquals = [&](std::string_view a, std::string_view b) {
      return columnNameEquals(a, b);
    };
    createHost.droppedPostgresForeignServer = [&](const NameResolutionContext &ctx, const std::string &server) {
      return d->droppedPostgresForeignServer(ctx, server);
    };
    createHost.checkSpannerViewDependencies = [&](const ModelStatement &stmt, const Key &viewKey,
                                                   const TableDefinition *prior, const TableDefinition *next) {
      return d->checkSpannerViewDependencies(stmt, viewKey, prior, next);
    };
    createHost.nextPostgresTableIdentity = [&]() { return ++d->nextPostgresTableIdentity; };
    createHost.mergePostgresInheritedColumns = [&](TableDefinition &target,
                                                   const BasicPgInheritance<std::vector<std::string>> &inh,
                                                   const NameResolutionContext &ctx) {
      return mergePostgresInheritedColumns(target, inh, this, ctx);
    };
    createHost.findCnosDbDatabase = [&](const NameResolutionContext &ctx, const std::string &dbName) {
      script_context_detail::CnosDbDatabaseLookup result;
      const auto found = d->objects.find(d->objectKey(CatalogObjectKind::Database, ctx, {dbName}, {}));
      if (found != d->objects.end()) {
        if (!found->second) result.dropped = true;
        else result.options = found->second->cnosDbDatabaseOptions;
      }
      return result;
    };
    createHost.findSqlServerPartitionInfo = [&](const std::string &dbName, const std::string &dataSpace) {
      script_context_detail::SqlServerPartitionLookup result;
      const NameResolutionContext database{dbName, {}, referenceEngineDialect(CoreReferenceEngine::SqlServer)};
      const auto scheme = d->objects.find(d->objectKey(CatalogObjectKind::PartitionScheme, database, {dataSpace}, {}));
      if (scheme != d->objects.end()) {
        result.found = true;
        if (!scheme->second) {
          result.dropped = true;
        } else {
          const auto function = d->objects.find(
              d->objectKey(CatalogObjectKind::PartitionFunction, database, {scheme->second->parent}, {}));
          if (function != d->objects.end() && function->second)
            result.parameterType = function->second->sqlServerPartitionParameterType;
        }
      }
      return result;
    };
    if (auto error = script_context_detail::populateCreatedTableDefinition(
            table, program, q, ddl, key, nativeOracleView, onPrebuilt, oracleView, createHost))
      return error;
    std::optional<Impl::RelationChange> parentEdit;
    if (ddl.postgresPartitionLink) {
      const auto &link = *ddl.postgresPartitionLink;
      if (auto parent = findTable(q.context, link.relation); parent && parent->noDescendantsKnown) {
        parent->noDescendantsKnown = false;
        const NameResolutionContext actual{parent->database, parent->schema, d->dialect};
        auto parentKey = d->key(actual, {parent->name});
        const auto prior = d->relations.find(parentKey);
        const auto keepsObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
        parentEdit.emplace(std::move(parentKey), DeclaredRelation{State::Present, std::move(*parent), keepsObjects});
      }
    }
    if (ddl.postgresInheritance || (ddl.postgresForeignTable && !ddl.postgresForeignTable->parents.empty())) {
      auto parents = ddl.postgresForeignTable ? ddl.postgresForeignTable->parents : std::vector<std::vector<std::string>>{};
      if (ddl.postgresInheritance)
        for (const auto &parent : ddl.postgresInheritance->parents) parents.push_back(parent.name);
      std::map<Key, DeclaredRelation> ancestors;
      for (const auto &name : parents) {
        if (auto parent = findTable(q.context, name); parent && parent->noDescendantsKnown) {
          parent->noDescendantsKnown = false;
          auto parentKey = d->key({parent->database, parent->schema, d->dialect}, {parent->name});
          const auto prior = d->relations.find(parentKey);
          const auto keepObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
          ancestors.insert_or_assign(std::move(parentKey), DeclaredRelation{State::Present, std::move(*parent), keepObjects});
        }
      }
      std::size_t charge = 0, count = 1;
      for (const auto &[identity, relation] : ancestors) {
        charge += Impl::relationCharge(identity, relation);
        count += !d->relations.count(identity);
      }
      if (d->relations.size() + count > 1024 || charge > 8 * 1024 * 1024 - d->bytes ||
          Impl::relationCharge(key, {State::Present, table, false}) > 8 * 1024 * 1024 - d->bytes - charge)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "PostgreSQL table inheritance exceeds script context limits"};
      if (auto error = putTable(key, std::move(table), false, std::move(parentEdit))) return error;
      for (auto &[identity, relation] : ancestors) {
        if (d->transactionStart) d->remember(d->relations, d->relationUndo, identity);
        d->relations.insert_or_assign(identity, std::move(relation));
      }
      d->bytes += charge;
      return {};
    }
    if (const auto *rowIds = ddl.getExt<EdbTableRowIds>(); rowIds && rowIds->enabled) {
      const auto origin = rowIds->origin.value_or(q.origin);
      if (std::any_of(table.columns.begin(), table.columns.end(),
                      [](const auto &column) { return column.name == "rowid"; }))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "EDB table declares a column with the same name as its system ROWID"};
      BasicColumnSpec<std::string, std::vector<std::string>> rowId;
      rowId.name = "rowid";
      rowId.type.name = {"rowid"};
      rowId.nullable = false;
      auto column = declaredColumn(rowId, program.sourceProfile(q));
      column.hidden = true;
      column.edbSystemRowId = true;
      table.columns.push_back(std::move(column));
    }
    if (program.sourceExtension == SqlExtension::AuroraDsql && ddl.object == ObjectKind::Table)
      if (auto error = declareAuroraDsqlConstraints(table, ddl)) return error;
    if (db2iReplacement) return putTable(key, std::move(table), false, std::move(db2iReplacement));
    return putTable(key, std::move(table), false, std::move(parentEdit));
  }
  if (program.sourceExtension == SqlExtension::StarRocks &&
      ddl.object == ObjectKind::MaterializedView && ddl.olap && ddl.olap->view &&
      (q.kind == StatementKind::Alter || q.kind == StatementKind::RefreshMaterializedView)) {
    // Refreshes, property changes and status changes do not change the
    // output shape. Only a rename or atomic swap moves column definitions.
    const auto &view = *ddl.olap->view;
    const bool swap = view.action == StarRocksViewAction::Swap;
    auto source = findTable(q.context, ddl.name);
    if (!source && tableLookupComplete(q.context, ddl.name))
      return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "materialized view does not exist"};
    if (source && source->kindKnown && source->kind != ObjectKind::MaterializedView &&
        tableLookupComplete(q.context, ddl.name))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "expected a materialized view"};
    if (!swap && view.action != StarRocksViewAction::Rename) return {};
    if ((!swap && ddl.renames.size() != 1) || ddl.name.empty()) return {};
    auto target = swap ? view.swapTarget : ddl.renames.front().second;
    if (target.empty()) return {};
    if (target.size() == 1 && ddl.name.size() == 2) target.insert(target.begin(), ddl.name.front());
    auto destination = targetKey(target);
    if (destination.database != key.database || destination.schema != key.schema)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, view.actionOrigin,
                        "materialized views must be in the same database"};
    if (!(key < destination) && !(destination < key))
      return Diagnostic{DiagnosticCode::DuplicateAlias, view.actionOrigin, "materialized view names must differ"};
    auto other = findTable(q.context, target);
    if (swap) {
      if (!other && tableLookupComplete(q.context, target))
        return Diagnostic{DiagnosticCode::UnknownTable, view.actionOrigin, "swap target does not exist"};
      if (other && other->kindKnown && other->kind != ObjectKind::MaterializedView &&
          tableLookupComplete(q.context, target))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, view.actionOrigin, "SWAP WITH requires a materialized view"};
    } else if (other) {
      return Diagnostic{DiagnosticCode::DuplicateAlias, view.actionOrigin, "materialized view rename target already exists"};
    }
    const auto moveShape = [](std::optional<TableDefinition> &table, const std::string &name) -> DeclaredRelation {
      if (!table || (table->kindKnown && table->kind != ObjectKind::MaterializedView))
        return {State::Unknown, {}};
      table->name = name;
      return {State::Present, std::move(*table)};
    };
    // Preserve both sides or neither when the script budget is exhausted.
    auto oldName = swap ? moveShape(other, ddl.name.back()) : DeclaredRelation{State::Absent, {}};
    Impl::IndexEdits edits;
    if (auto error = d->stageViewIndexMove(q, key, destination, target.back(), swap, edits))
      return error;
    if (auto error = d->put(std::move(destination), moveShape(source, target.back()), view.actionOrigin,
                            edits.bytes, Impl::RelationChange{std::move(key), std::move(oldName)}))
      return error;
    d->commitIndexEdits(std::move(edits));
    return {};
  }
  if (q.kind == StatementKind::Alter && ddl.db2zTable) {
    auto found = findTable(q.context, ddl.name);
    if (!found) {
      if (tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Db2 for z/OS ALTER TABLE target is missing"};
      return {};
    }
    if (found->kind != ObjectKind::Table)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Db2 for z/OS table options require a base table"};
    auto table = found->db2zTable ? std::make_shared<Db2zTableOptions>(*found->db2zTable)
                                 : std::make_shared<Db2zTableOptions>();
    const auto &updated = *ddl.db2zTable;
    if (updated.restrictOnDrop) table->restrictOnDrop = updated.restrictOnDrop;
    if (updated.dataCapture) table->dataCapture = updated.dataCapture;
    if (updated.audit) table->audit = updated.audit;
    if (updated.validationProcedure) table->validationProcedure = updated.validationProcedure;
    if (updated.volatileTable) table->volatileTable = updated.volatileTable;
    if (updated.append) table->append = updated.append;
    if (auto error = d->db2zCatalog().checkTable(*table, ddl)) return error;
    found->db2zTable = std::move(table);
    return putTable(std::move(key), std::move(*found), true);
  }
  if (q.kind == StatementKind::Alter) {
    if (dialectScriptTraits(d->dialect).isMySql && program.sourceExtension == SqlExtension::None)
      if (auto error = d->checkFunctionalColumnDrop(ddl, key)) return error;
    if (ddl.sqlServerTableSwitch) return {}; // SWITCH moves rows without changing either table's schema.
    auto found = findTable(q.context, ddl.name);
    if (!found) {
      if (tableLookupComplete(q.context, ddl.name)) {
        if (ddl.ifExists)
          return {};
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "ALTER target does not exist in this script context"};
      }
      if (!canInferAlterColumns(ddl, program.sourceProfile(q)))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      // Only reached for an indeterminate lookup. Complete catalogs and
      // earlier DROP statements keep their missing-object diagnostics.
      auto &partial = found.emplace();
      partial.database = key.database;
      partial.schema = key.schema;
      partial.name = ddl.name.back();
      partial.kindKnown = partial.complete = partial.arityKnown = false;
    }
    auto table = *found;
    if (ddl.object == ObjectKind::View && syntaxDialectTraits(program.sourceProfile(q)).isNativePostgres) {
      if (table.kindKnown && table.kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ALTER VIEW 的目标不是普通视图"};
      if (ddl.postgresViewOptions && ddl.postgresViewOptions->check && table.postgresViewBlocksCheck)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.postgresViewOptions->origin,
                          "不能为不可自动更新的视图设置 check_option"};
      if (ddl.postgresViewOwner || ddl.postgresViewOptions) return {};
      const bool rename = ddl.actions.size() == 1 && ddl.actions.front().kind == AlterKind::RenameTable &&
                          ddl.actions.front().newName;
      if (ddl.postgresViewSchema || rename) {
        if (table.sessionTemporary && ddl.postgresViewSchema)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "临时视图不能移动到其他模式"};
        const auto &schema = ddl.postgresViewSchema ? *ddl.postgresViewSchema :
                             table.schema.empty() ? key.schema : table.schema;
        const auto &name = rename ? *ddl.actions.front().newName : table.name;
        const std::vector<std::string> target{key.database, schema, name};
        auto destination = d->key(q.context, target);
        if (!(key < destination) && !(destination < key)) {
          if (ddl.postgresViewSchema) return {};
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "视图的新名称与现有名称相同"};
        }
        if (findTable(q.context, target))
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "目标模式中已存在同名关系：" + name};
        table.name = name;
        table.schema = destination.schema;
        return putTable(std::move(destination), std::move(table), false,
                        Impl::RelationChange{key, {State::Absent, {}}});
      }
      if (ddl.actions.size() == 1 && ddl.actions.front().name) {
        const auto &action = ddl.actions.front();
        if (table.complete && std::none_of(table.columns.begin(), table.columns.end(),
                [&](const auto &column) { return column.name == *action.name; }))
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "视图没有此列：" + *action.name};
        if (action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault) return {};
        if (action.kind == AlterKind::RenameColumn && action.name == action.newName)
          return Diagnostic{DiagnosticCode::DuplicateAlias, action.origin, "列的新名称与现有名称相同"};
      }
    }
    if (program.sourceExtension == SqlExtension::FabricWarehouse) {
      if (auto error = alterFabricWarehouseTable(table, q, *this)) return error;
      return putTable(std::move(key), std::move(table), true);
    }
    if (ddl.voltDbTable) {
      auto descriptor = table.voltDb ? std::make_shared<VoltDbCatalog>(*table.voltDb) : std::make_shared<VoltDbCatalog>();
      if (ddl.voltDbTable->partition) descriptor->partition = ddl.voltDbTable->partition;
      if (ddl.voltDbTable->ttl || ddl.voltDbTable->dropTtl) descriptor->ttlPresent = !ddl.voltDbTable->dropTtl;
      table.voltDb = std::move(descriptor);
    }
    if (const auto *nt = ddl.getExt<NetezzaTableOptions>(); nt && nt->retentionDays) {
      if (table.sessionTemporary)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, nt->origin,
                          "Netezza temporary tables do not have historical retention"};
      table.netezzaRetentionDays = nt->retentionDays;
    }
    if (dialectScriptTraits(d->dialect).isTrino && ddl.object == ObjectKind::MaterializedView) {
      if (ddl.renames.empty()) return {};
      const auto &target = ddl.renames.front().second;
      auto newKey = d->key(q.context, target);
      if (newKey.database != key.database)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "Trino cannot rename a materialized view across catalogs"};
      if (!(key < newKey) && !(newKey < key)) return {};
      if (findTable(q.context, target))
        return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "materialized view rename target already exists"};
      table.database = newKey.database;
      table.schema = newKey.schema;
      table.name = target.back();
      return putTable(std::move(newKey), std::move(table), false,
                      Impl::RelationChange{std::move(key), {State::Absent, {}}});
    }
    if (program.sourceExtension == SqlExtension::SynapseDedicated && ddl.actions.size() == 1 &&
        ddl.actions.front().kind == AlterKind::RenameTable && ddl.actions.front().newName) {
      const auto &rename = ddl.actions.front();
      if (table.kindKnown && table.kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, rename.origin, "Synapse RENAME OBJECT targets a user table"};
      const auto &newName = *rename.newName;
      const std::vector<std::string> target{key.database, key.schema, newName};
      auto newKey = d->key(q.context, target);
      if (!(key < newKey) && !(newKey < key)) return {};
      if (findTable(q.context, target))
        return Diagnostic{DiagnosticCode::DuplicateAlias, rename.origin, "Synapse rename destination already exists"};
      table.name = newName;
      return putTable(std::move(newKey), std::move(table), false,
                      Impl::RelationChange{std::move(key), {State::Absent, {}}});
    }
    if (ddl.postgresForeignTable && !table.postgresForeignServer)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ALTER FOREIGN TABLE targets a local relation"};
    if (const auto &partition = ddl.oraclePartitionOperation; partition && !partition->subpartition) {
      if (partition->kind == OraclePartitionOperationKind::Drop)
        table.oracleRangeHasUnboundedEnd = false; // The selector can include the high partition.
      if (partition->kind == OraclePartitionOperationKind::Add &&
          partition->addMethod == OraclePartitionMethod::Range && !partition->definitions.empty())
        table.oracleRangeHasUnboundedEnd = oracleUnboundedRangeEnd(partition->definitions.back());
      return putTable(key, std::move(table), true);
    }
    if (ddl.postgresPartitionLink) {
      if (d->transactionStart && ddl.postgresPartitionLink->action == PgPartitionLinkAction::DetachConcurrently)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "concurrent partition detach must run outside the active script transaction"};
      table.noDescendantsKnown = false;
      std::optional<Impl::RelationChange> related;
      if (auto child = findTable(q.context, ddl.postgresPartitionLink->relation)) {
        auto childKey = d->key({child->database, child->schema, d->dialect}, {child->name});
        if (!(key < childKey) && !(childKey < key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.postgresPartitionLink->relationOrigin,
                            "a PostgreSQL partition cannot be its own parent"};
        child->postgresPartitionChild = ddl.postgresPartitionLink->action == PgPartitionLinkAction::Attach;
        const auto prior = d->relations.find(childKey);
        const bool inheritsObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
        related = Impl::RelationChange{std::move(childKey), {State::Present, std::move(*child), inheritsObjects}};
      }
      return putTable(key, std::move(table), true, std::move(related));
    }
    if (program.sourceExtension == SqlExtension::SpannerPostgres) {
      for (const auto &action : ddl.actions)
        if (const auto error = checkSpannerGeneratedColumnChange(table, action)) return error;
      updateSpannerGeneratedDependencies(table, q);
    }
    if (table.db2BusinessPeriod)
      for (const auto &action : ddl.actions) {
        auto &period = *table.db2BusinessPeriod;
        if (!action.name || (*action.name != period.start && *action.name != period.end)) continue;
        if (action.kind == AlterKind::RenameColumn && action.newName) {
          (*action.name == period.start ? period.start : period.end) = *action.newName;
        } else if (action.kind == AlterKind::DropColumn || action.kind == AlterKind::AlterType ||
                   action.kind == AlterKind::DropNotNull) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Db2 cannot drop or change a BUSINESS_TIME period boundary"};
        }
      }
    if (auto error = applyTableAlterations(table, ddl, program.sourceProfile(q),
          [this](auto left, auto right) { return columnNameEquals(left, right); }))
      return error;
    if (spannerViewRules && std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AlterType || action.kind == AlterKind::ModifyColumn;
        }))
      if (const auto error = d->checkSpannerViewDependencies(q, key, &*found, &table)) return error;
    if (program.sourceExtension == SqlExtension::MySqlNdb && !ddl.engine.empty())
      table.mysqlNdbEngine = mysqlNdbEngine(ddl.engine);
    if (dialectScriptTraits(program.sourceProfile(q)).isFireboltFamily && !ddl.actions.empty())
      table.fireboltAdvisoryKeys.reset();
    if (program.sourceExtension == SqlExtension::Dameng) {
      auto &generated = table.damengGeneratedColumn;
      const auto touchesGenerated = [&](const auto &name) {
        return generated && generated->kind != IdentityKind::None && name &&
            columnNameEquals(*name, generated->name);
      };
      for (const auto &action : ddl.actions) {
        if (action.column && action.column->identity != IdentityKind::None) {
          if (generated && generated->kind != IdentityKind::None)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                              "Dameng table already has an auto-generated column"};
          if (action.kind == AlterKind::AddColumn || action.kind == AlterKind::ModifyColumn)
            generated = {action.column->name, action.column->identity};
        } else if (action.kind == AlterKind::RenameColumn && action.newName && touchesGenerated(action.name)) {
          generated->name = *action.newName;
        } else if (action.kind == AlterKind::DropColumn && touchesGenerated(action.name)) {
          generated.emplace();
          d->names.damengIdentityInsert.reset();
        } else if (action.kind == AlterKind::ModifyColumn && action.column &&
                   touchesGenerated(std::optional<std::string_view>{action.column->name})) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Dameng cannot modify the definition of an auto-generated column"};
        }
      }
      if (generated && generated->kind != IdentityKind::None)
        for (auto &column : table.columns)
          if (columnNameEquals(column.name, generated->name)) column.nonNullKnown = true;
    }
    auto newKey = key;
    if (table.name != found->name) newKey.name = d->canonical(table.name);
    if (newKey.name != key.name && dialectScriptTraits(d->dialect).isMonetDb) {
      if (findTable(q.context, {newKey.schema, table.name}))
        return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "MonetDB table rename target already exists"};
      const auto destination = table.name;
      if (auto error = putTable(std::move(newKey), std::move(table), false,
                               Impl::RelationChange{key, {State::Absent, {}}}))
        return error;
      d->updateMonetDbIndexParents(key, &destination);
      return {};
    }
    if (newKey.name != key.name)
      if (auto error = d->put(key, {State::Absent, {}}, q.origin))
        return error;
    // Adding columns does not remove the existing T-SQL indexes or
    // statistics. Do not resurrect inherited objects after DROP / CREATE.
    const bool sqlServerAdd = dialectScriptTraits(d->dialect).isSqlServer && ddl.object == ObjectKind::Table &&
        !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AddColumn;
        });
    const bool keepIndexes = (tracksIndexes || sqlServerAdd) && newKey.name == key.name &&
        !ddl.partition && !ddl.partitionOperation &&
        std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return mysqlIndexAlteration(action.kind) || action.kind == AlterKind::AddColumn ||
                 action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault ||
                 action.kind == AlterKind::SetColumnVisibility || action.kind == AlterKind::MySqlSetTablespace;
        });
    const auto inheritanceRoot = table.noDescendantsKnown ? 0 : table.postgresTableIdentity;
    if (inheritanceRoot && !ddl.actions.empty()) {
      const auto &first = ddl.actions.front();
      const bool additions = std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
        return action.kind == AlterKind::AddColumn && action.column;
      });
      const bool rename = ddl.actions.size() == 1 && first.kind == AlterKind::RenameColumn && first.name && first.newName;
      const bool onlyType = ddl.postgresAlterScope == PgAlterTableScope::Only &&
          std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return action.kind == AlterKind::AlterType;
          });
      if (additions && table.columns.size() == found->columns.size())
        return putTable(std::move(newKey), std::move(table), keepIndexes); // All additions were guarded no-ops.
      if (additions || rename || onlyType) {
        const auto descendants = d->postgresInheritanceDescendants({inheritanceRoot});
        if (!descendants.empty() && ddl.postgresAlterScope == PgAlterTableScope::Only)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, first.origin,
                            "this ALTER TABLE ONLY operation would leave inherited columns inconsistent"};
        // Each descendant is visited once, including a diamond. Stage all
        // shapes before publishing the parent so a conflict is atomic.
        std::vector<Impl::RelationChange> edits;
        std::size_t charge = 0;
        for (const auto &child : descendants) {
          auto relation = d->relations.at(child);
          auto &shape = relation.table;
          auto error = additions
              ? propagatePostgresColumnAddition(shape, table, found->columns.size(), first.origin)
              : propagatePostgresColumnRename(shape, *first.name, *first.newName, first.origin);
          if (error) return error;
          charge += Impl::relationCharge(child, relation);
          if (shape.columns.size() > 8192 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "PostgreSQL inheritance exceeds script context limits"};
          edits.emplace_back(child, std::move(relation));
        }
        const auto prior = d->relations.find(key);
        const bool inheritObjects = keepIndexes &&
            (prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects);
        if (auto error = d->put(std::move(newKey), {State::Present, std::move(table), inheritObjects}, q.origin, charge))
          return error;
        for (auto &[child, relation] : edits) {
          if (d->transactionStart) d->remember(d->relations, d->relationUndo, child);
          d->relations.at(child) = std::move(relation);
        }
        return {};
      }
    }
    if (auto error = putTable(std::move(newKey), std::move(table), keepIndexes)) return error;
    if (inheritanceRoot && ddl.postgresAlterScope != PgAlterTableScope::Only &&
        std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          switch (action.kind) {
            case AlterKind::AddColumn: case AlterKind::DropColumn: case AlterKind::RenameColumn:
            case AlterKind::AlterType: case AlterKind::SetNotNull: case AlterKind::DropNotNull:
            case AlterKind::SetGenerationExpression: case AlterKind::DropGenerationExpression:
              return true;
            default:
              return false;
          }
        })) {
      for (const auto &child : d->postgresInheritanceDescendants({inheritanceRoot})) {
        auto &relation = d->relations.at(child);
        if (d->transactionStart) d->relationUndo.emplace_back(child, relation);
        auto &shape = relation.table;
        // PostgreSQL recursively edits inherited columns. When exact local
        // overrides are unavailable, keep relation identity and discard the stale shape.
        shape.columns.clear();
        shape.complete = shape.arityKnown = shape.primaryKeyKnown = false;
        shape.primaryKey.clear();
        shape.strictUniqueKeys.clear();
        shape.postgresTemporalKeys.reset();
        shape.postgresTemporalKeysComplete = false;
      }
    }
    return {};
  }
  if (q.kind == StatementKind::Rename) {
    if (program.sourceExtension == SqlExtension::MySqlNdb && ddl.renames.size() == 1) {
      const auto &[source, destination] = ddl.renames.front();
      if (auto relation = findTable(q.context, source); relation && relation->mysqlNdbEngine.has_value()) {
        if (relation->sessionTemporary)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE cannot move a temporary table"};
        auto renamed = d->key(q.context, destination);
        if (!(key < renamed) && !(renamed < key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE requires a distinct name"};
        if (findTable(q.context, destination))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE destination already exists"};
        relation->name = destination.back();
        relation->database = renamed.database;
        relation->schema = renamed.schema;
        Impl::RelationChange removed{key, {State::Absent, {}}};
        return d->put(std::move(renamed), {State::Present, std::move(*relation)}, q.origin, 0, std::move(removed));
      }
    }
    // A MySQL RENAME TABLE closes handlers on the source tables only.
    auto handlers = std::move(d->mysqlHandlers);
    invalidate();
    d->mysqlHandlers = std::move(handlers);
    return {};
  }
  return {};
}

} // namespace quesail::sql::compiler
