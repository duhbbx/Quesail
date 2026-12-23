#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler {
namespace script_context_detail {
std::vector<std::string> edbLookupSchemas(const NameResolutionContext &context) {
  if (!context.postgresSearchPath) {
    if (context.postgresSearchPathUnknown) return {};
    if (context.schema == "public") return {context.schema};
    return {context.schema, "public"};
  }
  const auto &path = *context.postgresSearchPath;
  if (path.size() > 64) return {};
  std::vector<std::string> schemas;
  schemas.reserve(path.size() + 2);
  for (const auto implicit : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [implicit](const auto &entry) { return entry.name == implicit; }))
      schemas.emplace_back(implicit);
  for (const auto &entry : path) if (!entry.name.empty()) schemas.push_back(entry.name);
  return schemas;
}

std::optional<Diagnostic> checkPreparedCall(const ModelStatement &statement, bool allocated,
                                                    bool known, std::optional<std::size_t> parameters) {
  const auto &command = *statement.prepared;
  if (known && !allocated)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin,
                      "prepared statement is not allocated: " + command.name};
  if (command.action == PreparedAction::Execute && parameters && *parameters != command.arguments.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin,
                      "EXECUTE argument count does not match the prepared statement"};
  return {};
}

} // namespace script_context_detail

ScriptContext::ScriptContext(Dialect dialect, const CatalogSnapshot *base,
                             NameResolutionContext names)
    : d(std::make_unique<Impl>()) {
  d->dialect = dialect;
  d->base = base;
  d->names = std::move(names);
  d->names.dialect = dialect;
  if (dialectScriptTraits(dialect).isMySql)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->mysqlTemporaryLayers = parent->d->mysqlTemporaryLayers;
  if (dialectScriptTraits(dialect).isSqlAnywhere) {
    for (const auto &symbol : d->names.localSymbols())
      d->sqlAnywhereVariableId = std::max(d->sqlAnywhereVariableId, symbol.symbol);
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect) {
      d->sqlAnywhereVariables = parent->d->sqlAnywhereVariables;
      d->sqlAnywhereVariableId = std::max(d->sqlAnywhereVariableId, parent->d->sqlAnywhereVariableId);
      d->sqlAnywhereQuotedIdentifier = parent->d->sqlAnywhereQuotedIdentifier;
      d->sqlAnywhereLimitKeyword = parent->d->sqlAnywhereLimitKeyword;
      d->sqlAnywhereLimitNonKeyword = parent->d->sqlAnywhereLimitNonKeyword;
    }
  }
  if (d->names.separateMySqlSchema || d->names.olapCatalogs || dialectScriptTraits(dialect).isCassandra)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect) {
      d->selectedSchema = parent->d->selectedSchema;
      if (d->names.olapCatalogs) d->olapCatalog = parent->d->olapCatalog;
    }
  if (dialectScriptTraits(dialect).isDrill)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect)
      d->drillQuotingState = parent->d->drillQuotingState;
  if (dialectScriptTraits(dialect).isSqlServer)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base)) {
      d->synapseMultiColumnDistribution = parent->d->synapseMultiColumnDistribution;
      d->babelfishEstimatedPlan = parent->d->babelfishEstimatedPlan;
    }
  if (dialectScriptTraits(dialect).isTiDb)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->names.tiDbReadContext = parent->namesAtStatement({}).tiDbReadContext;
  if (dialectScriptTraits(dialect).isDb2)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->names = parent->namesAtStatement(std::move(d->names));
  if (dialectScriptTraits(dialect).isPostgres) {
    d->pgDefaultRoutinePolicy = d->names.postgresRoutineNamePolicy;
    d->ivoryDefaultMode = d->names.ivorySqlMode;
    d->edbDefaults = d->names.edbCompatibility;
    d->redshiftDefaults = d->names.redshiftSuperSettings;
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base)) {
      d->names.cockroachTransactionTimestamp = parent->namesAtStatement({}).cockroachTransactionTimestamp;
      d->names.crateErrorOnUnknownObjectKey = parent->d->names.crateErrorOnUnknownObjectKey;
      d->crateObjectKeyOverride = parent->d->crateObjectKeyOverride;
      d->pgDefaultRoutinePolicy = parent->d->pgDefaultRoutinePolicy;
      d->names.postgresRoutineNamePolicy = parent->d->pgEffectiveRoutinePolicy;
      d->names.polarSkipPartitionValidation = parent->d->polarEffectiveSkipPartitionValidation;
      d->ivoryDefaultMode = parent->d->ivoryDefaultMode;
      d->names.ivorySqlMode = parent->d->ivoryEffectiveMode;
      if (parent->d->redshiftEffective) {
        d->redshiftDefaults = parent->d->redshiftDefaults;
        d->names.redshiftSuperSettings = parent->d->redshiftEffective;
      }
      if (d->names.edbCompatibility && parent->d->edbEffective) {
        d->edbDefaults = parent->d->edbDefaults;
        d->names.edbCompatibility = parent->d->edbEffective;
      }
    }
    d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy = d->names.postgresRoutineNamePolicy;
    d->polarSessionSkipPartitionValidation = d->polarEffectiveSkipPartitionValidation = d->names.polarSkipPartitionValidation;
    d->pgSessionPath = d->pgEffectivePath = {d->names.postgresSearchPath, d->names.postgresSearchPathUnknown};
    d->ivorySessionMode = d->ivoryEffectiveMode = d->names.ivorySqlMode;
    d->edbSession = d->edbEffective = d->names.edbCompatibility;
    d->redshiftSession = d->redshiftEffective = d->names.redshiftSuperSettings;
  }
  d->names.sqlServerTablesComplete = dialectScriptTraits(dialect).isSqlServer;
  const auto dt = dialectScriptTraits(dialect);
  d->insensitive = !dt.forcesCaseSensitiveIdentifiers &&
      (dt.isSqlite || caseInsensitiveIdentifiers(dialect) ||
       (base ? base->relationNameEquals("A", "a") : dt.isSqlServer));
  if (!base && dialectScriptTraits(dialect).isSqlServer && d->names.sqlServerQueryCaseSensitive)
    d->insensitive = !*d->names.sqlServerQueryCaseSensitive;
  if (d->names.fabricWarehouseCaseSensitive) d->insensitive = !*d->names.fabricWarehouseCaseSensitive;
  if (dialectScriptTraits(dialect).isSqlAnywhere && !d->sqlAnywhereVariables.empty()) d->rebuildSqlAnywhereScope();
}
ScriptContext::~ScriptContext() = default;
void ScriptContext::endPinotRequest() { d->names.pinotRequestOptions.reset(); }
void ScriptContext::invalidate() {
  d->clearDeclarations();
  d->prepared.clear();
  d->preparedNamespaceComplete = false;
  d->cursors.clear();
  d->cursorGeneration = 0;
  d->cursorNamespaceComplete = false;
  d->sqlServerCursors.clear();
  d->mysqlHandlers.clear();
  d->mysqlUserVariables.clear();
  d->names.sqlServerTablesComplete = false;
  d->names.sqlServerScalars.reset();
  d->names.sqlServerScalarsComplete = false;
  d->oracleTransaction = Impl::OracleTransaction::Current;
  d->oracleSessionSchema.reset();
  d->trinoCatalog.reset();
  d->trinoSchema.reset();
  d->olapCatalog.reset();
  d->olapRefreshes.clear();
  d->olapRefreshBytes = 0;
  d->olapRefreshOverflow = false;
  d->dorisPolicies.clear();
  d->dorisPolicyBytes = 0;
  d->dorisDatabases.clear();
  d->dorisDatabaseBytes = 0;
  d->selectedSchema.reset();
  d->sqlServerDatabase.reset();
  d->names.informixDatabaseScope = InformixDatabaseScope::Inherited;
  d->vitessTarget.reset();
  d->vitessInTransaction = false;
  d->vitessVSchema.reset();
  d->drillPlugin.reset();
  d->drillQuotingState.reset();
  d->names.pinotRequestOptions.reset();
  d->pinotTables.clear();
  d->synapseMultiColumnDistribution.reset();
  d->names.trinoRoutinePath.reset();
  d->names.damengIdentityInsert.reset();
  d->names.firebirdDecFloat = {};
  d->names.firebirdTimeZone.reset();
  d->crateObjectKeyOverride.reset();
  d->polarSessionSkipPartitionValidation.reset();
  d->polarEffectiveSkipPartitionValidation.reset();
  d->oracleGroupByPosition.reset();
  d->oracleTablespaces.clear();
  d->names.tiDbReadContext = TiDbReadContext::Current;
  d->names.cockroachTransactionTimestamp.reset();
  if (dialectScriptTraits(d->dialect).isPostgres && (d->pgSessionPath.entries || d->pgSessionPath.unknown))
    d->pgSessionPath = d->pgEffectivePath = {{}, true};
  if (dialectScriptTraits(d->dialect).isDb2) {
    d->names.schema.clear();
    d->names.db2iLibraryLookup = false;
    d->names.db2SchemaUnknown = true;
    d->names.db2SessionIsolation.reset();
    d->names.db2LockTimeoutSeconds.reset();
    d->names.db2RoutinePath.reset();
  }
}
std::vector<std::string> ScriptContext::mysqlUserVariables(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> variables;
  for (const auto &entry : d->mysqlUserVariables) {
    if (variables.size() >= limit) break;
    if (!accept || accept(entry.second)) variables.push_back(entry.second);
  }
  return variables;
}
std::vector<std::string> ScriptContext::sqlServerCursorNames(bool globalOnly, std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[key, cursor] : d->sqlServerCursors) {
    if (names.size() >= limit) break;
    if (globalOnly && !key.first) continue;
    if (!globalOnly && key.first && d->sqlServerCursors.count({false, key.second})) continue;
    if (!accept || accept(cursor)) names.push_back(cursor);
  }
  return names;
}
NameResolutionContext ScriptContext::namesAtStatement(NameResolutionContext result) const {
  if (d->oracleSessionSchema) result.schema = *d->oracleSessionSchema;
  if (d->sqlServerDatabase) result.database = *d->sqlServerDatabase;
  if (d->olapCatalog) {
    result.database = *d->olapCatalog;
    result.olapCatalogs = true;
    result.separateMySqlSchema = true;
  }
  if (d->selectedSchema) {
    result.schema = *d->selectedSchema;
    if (dialectScriptTraits(d->dialect).isMySql && !result.separateMySqlSchema) result.database = *d->selectedSchema;
  }
  if (dialectScriptTraits(d->dialect).isInformix &&
      d->names.informixDatabaseScope != InformixDatabaseScope::Inherited) {
    result.database = d->names.database;
    result.informixDatabaseScope = d->names.informixDatabaseScope;
  }
  if (dialectScriptTraits(d->dialect).isDerby && d->selectedSchema)
    result.derbySchemaUnknown = d->selectedSchema->empty();
  if (d->vitessTarget) {
    result.vitessTarget = d->vitessTarget;
    result.database = result.schema = d->vitessTarget->keyspace;
  }
  if (d->drillPlugin) result.database = *d->drillPlugin;
  if (dialectScriptTraits(d->dialect).isPinot) result.pinotRequestOptions = d->names.pinotRequestOptions;
  if (dialectScriptTraits(d->dialect).isSqlAnywhere) {
    result.localScope = d->sqlAnywhereVariableScope ? d->sqlAnywhereVariableScope : d->names.localScope;
    result.locals = result.localScope ? std::vector<ExternalSymbol>{} : d->names.locals;
    result.localPolicy = LocalNamePolicy::PreferColumns;
  }
  if (d->trinoCatalog) result.database = *d->trinoCatalog;
  if (d->trinoSchema) result.schema = *d->trinoSchema;
  if (dialectScriptTraits(d->dialect).isTrino) result.trinoRoutinePath = d->names.trinoRoutinePath;
  if (d->names.damengIdentityInsert) result.damengIdentityInsert = d->names.damengIdentityInsert;
  if (d->oracleGroupByPosition) result.oracleGroupByPositionEnabled = *d->oracleGroupByPosition;
  if (dialectScriptTraits(d->dialect).isTiDb) result.tiDbReadContext = d->names.tiDbReadContext;
  if (dialectScriptTraits(d->dialect).isPostgres) {
    result.cockroachTransactionTimestamp = d->names.cockroachTransactionTimestamp;
    result.postgresRoutineNamePolicy = d->pgEffectiveRoutinePolicy;
    result.polarSkipPartitionValidation = d->polarEffectiveSkipPartitionValidation;
    result.ivorySqlMode = d->ivoryEffectiveMode;
    if (d->edbEffective) result.edbCompatibility = d->edbEffective;
    if (d->redshiftEffective) result.redshiftSuperSettings = d->redshiftEffective;
    result.crateErrorOnUnknownObjectKey = d->crateObjectKeyOverride ?
        d->crateObjectKeyOverride : d->names.crateErrorOnUnknownObjectKey;
    result.postgresSearchPath = d->pgEffectivePath.entries;
    result.postgresSearchPathUnknown = d->pgEffectivePath.unknown ||
        (d->pgEffectivePrincipalUnknown && !result.postgresSearchPath);
    if (result.postgresSearchPath || result.postgresSearchPathUnknown) {
      result.schema.clear();
      if (result.postgresSearchPath && !result.postgresSearchPathUnknown) {
        for (const auto &entry : *result.postgresSearchPath) {
          const auto &schema = entry.name;
          if (schema.empty()) continue;
          if (schema == "$user" || schema == "pg_temp") break;
          const auto declaration = d->objects.find(d->objectKey(CatalogObjectKind::Schema, result, {schema}, {}));
          if (declaration != d->objects.end() && !declaration->second) continue;
          // A creation target may be outside the completion list's first
          // page. Probe the exact spelling after checking script tombstones.
          // Keep the original lookahead for list-only catalog providers.
          if (declaration != d->objects.end() || schema == "pg_catalog" || schema == d->names.schema ||
              (d->baseCurrent() && !d->base->matchingObjects(result, CatalogObjectKind::Schema, 512,
                  [&](const auto &, const auto &, const auto &candidate, const auto &) {
                    return candidate == schema;
                  }).empty()))
            result.schema = schema;
          // An unverified first entry might exist and be the creation target.
          break;
        }
      }
    }
  }
  if (dialectScriptTraits(d->dialect).isDb2) {
    result.schema = d->names.schema;
    result.db2iLibraryLookup = d->names.db2iLibraryLookup;
    result.db2SchemaUnknown = d->names.db2SchemaUnknown;
    result.db2SessionIsolation = d->names.db2SessionIsolation;
    result.db2LockTimeoutSeconds = d->names.db2LockTimeoutSeconds;
    result.db2RoutinePath = d->names.db2RoutinePath;
  }
  if (dialectScriptTraits(d->dialect).isFirebird) {
    result.firebirdDecFloat = d->names.firebirdDecFloat;
    result.firebirdTimeZone = d->names.firebirdTimeZone;
  }
  if (dialectScriptTraits(d->dialect).isSqlServer) {
    result.sqlServerTables = d->names.sqlServerTables;
    result.sqlServerTablesComplete = d->names.sqlServerTablesComplete;
    result.sqlServerScalars = d->names.sqlServerScalars;
    result.sqlServerScalarsComplete = d->names.sqlServerScalarsComplete;
  }
  return result;
}
void ScriptContext::applyLanguageOptions(LanguageOptions &options) const {
  if (dialectScriptTraits(d->dialect).isDrill && d->drillQuotingState) {
    const auto &changes = *d->drillQuotingState;
    if (changes.system) options.drillQuotingState.apply(*changes.system);
    if (changes.session) options.drillQuotingState.apply(*changes.session);
  }
  if (d->h2Mode) options.extension = *d->h2Mode;
  if (d->sqlAnywhereQuotedIdentifier) options.sqlAnywhereQuotedIdentifier = *d->sqlAnywhereQuotedIdentifier;
  if (d->sqlAnywhereLimitKeyword) options.sqlAnywhereLimitKeyword = *d->sqlAnywhereLimitKeyword;
  if (d->sqlAnywhereLimitNonKeyword) options.sqlAnywhereLimitNonKeyword = *d->sqlAnywhereLimitNonKeyword;
  if (d->sqlServerQuotedIdentifier) {
    if (options.extension == SqlExtension::SapAse)
      options.sapAseQuotedIdentifier = d->sqlServerQuotedIdentifier;
    else
      options.sqlServerQuotedIdentifier = *d->sqlServerQuotedIdentifier;
  }
  if (options.extension == SqlExtension::Babelfish && d->babelfishRowversion)
    options.babelfishRowversion = *d->babelfishRowversion;
  if (d->synapseMultiColumnDistribution) options.synapseMultiColumnDistribution = *d->synapseMultiColumnDistribution;
  if (d->sqlServerAnsiNulls) {
    // The deprecated OFF mode still works in SQL Server 2022 (16.x).
    // A script setting alone cannot establish OFF on an unverified release.
    const bool offSupported = options.sqlServerMajor && *options.sqlServerMajor <= 16;
    options.sqlServerAnsiNulls = *d->sqlServerAnsiNulls || offSupported ? d->sqlServerAnsiNulls : std::nullopt;
  }
}
void ScriptContext::sqlServerBatchBoundary() {
  if (d->babelfishPendingQuotedIdentifier)
    d->sqlServerQuotedIdentifier = std::exchange(d->babelfishPendingQuotedIdentifier, std::nullopt);
  if (d->babelfishPendingRowversion)
    d->babelfishRowversion = std::exchange(d->babelfishPendingRowversion, std::nullopt);
  d->names.sqlServerTables.reset();
  d->names.sqlServerTablesComplete = true;
  d->names.sqlServerScalars.reset();
  d->names.sqlServerScalarsComplete = true;
  for (auto it = d->sqlServerCursors.begin(); it != d->sqlServerCursors.end();)
    if (!it->first.first) it = d->sqlServerCursors.erase(it);
    else ++it;
}
std::vector<std::string> ScriptContext::cursorNames(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[name, handle] : d->cursors) {
    if (names.size() >= limit) break;
    if (handle.open && (!accept || accept(name))) names.push_back(name);
  }
  return names;
}
std::vector<std::string> ScriptContext::postgresNotificationChannels(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &name : d->postgresNotificationChannels) {
    if (names.size() >= limit) break;
    if (!accept || accept(name)) names.push_back(name);
  }
  return names;
}
std::vector<std::string> ScriptContext::preparedNames(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[name, handle] : d->prepared) {
    if (names.size() >= limit) break;
    if (handle.allocated && (!accept || accept(name))) names.push_back(name);
  }
  return names;
}
std::optional<ScriptContext::MySqlHandlerBinding> ScriptContext::mysqlHandler(std::string_view alias) const {
  if (const auto found = d->mysqlHandlers.find(d->canonical(std::string(alias)));
      found != d->mysqlHandlers.end())
    return found->second;
  if (d->inherited)
    if (const auto *prior = dynamic_cast<const ScriptContext *>(d->base))
      return prior->mysqlHandler(alias);
  return {};
}
std::vector<ScriptContext::MySqlHandlerBinding> ScriptContext::mysqlHandlers(std::size_t limit, const NameFilter &accept) const {
  std::vector<MySqlHandlerBinding> active;
  for (const auto &[key, binding] : d->mysqlHandlers) {
    if (active.size() >= limit) break;
    if (binding.open && (!accept || accept(binding.alias))) active.push_back(binding);
  }
  // Match mysqlHandler(alias): a local CLOSE also shadows an outer OPEN.
  if (d->inherited && active.size() < limit) {
    if (const auto *prior = dynamic_cast<const ScriptContext *>(d->base)) {
      const auto visible = [&](const std::string &alias) {
        return !d->mysqlHandlers.count(d->canonical(alias)) && (!accept || accept(alias));
      };
      auto inherited = prior->mysqlHandlers(limit - active.size(), visible);
      active.insert(active.end(), std::make_move_iterator(inherited.begin()), std::make_move_iterator(inherited.end()));
    }
  }
  return active;
}
bool ScriptContext::current() const {
  return d->baseCurrent() || !d->relations.empty() || !d->routines.empty() || !d->objects.empty() ||
      !d->cqlKeyspaces.empty() || !d->couchbaseScopes.empty() || !d->dorisPolicies.empty();
}
std::vector<std::string> ScriptContext::sqlServerRelationPath(const NameResolutionContext &ctx) const {
  if (!dialectScriptTraits(d->dialect).isSqlServer || !d->baseCurrent()) return {};
  return d->base->sqlServerRelationPath(ctx);
}

std::vector<std::string> ScriptContext::sqlServerOwners(
    const NameResolutionContext &ctx, const std::vector<std::string> &name, bool overlayOnly) const {
  if (!dialectScriptTraits(d->dialect).isSqlServer || name.size() != 1 || name.front().empty() ||
      name.front().front() == '#' || name.front().front() == '@' ||
      (overlayOnly && d->relations.empty())) return {};
  auto owners = sqlServerRelationPath(ctx);
  // Leave unrelated names to the provider. This also preserves positive
  // hits from a partial snapshot when no declaration could shadow them.
  if (overlayOnly && std::none_of(owners.begin(), owners.end(), [&](const auto &owner) {
        return d->relations.count(d->relationKey(ctx, {owner, name.front()})) != 0;
      })) return {};
  return owners;
}

std::pair<std::optional<TableDefinition>, bool> ScriptContext::sqlServerPathRelation(
    const NameResolutionContext &ctx, const std::string &name, const std::vector<std::string> &owners) const {
  // Resolve each owner against the overlay before the underlying snapshot.
  // In particular, a dropped default-schema table can expose dbo's table,
  // while a partial first owner cannot prove that the fallback is visible.
  for (const auto &owner : owners) {
    const std::vector<std::string> qualified{owner, name};
    if (auto table = findTable(ctx, qualified)) return {std::move(table), true};
    if (!tableLookupComplete(ctx, qualified)) return {{}, false};
  }
  return {{}, true};
}

bool ScriptContext::relationNameEquals(std::string_view a,
                                       std::string_view b) const {
  return d->insensitive ? fold(std::string(a)) == fold(std::string(b)) : a == b;
}
bool ScriptContext::columnNameEquals(std::string_view a,
                                     std::string_view b) const {
  if (d->names.fabricWarehouseCaseSensitive) return relationNameEquals(a, b);
  if (d->base && !dialectScriptTraits(d->dialect).isSqlite)
    return d->base->columnNameEquals(a, b);
  if (dialectScriptTraits(d->dialect).isSqlServer) return relationNameEquals(a, b);
  return mysql(d->dialect) || dialectScriptTraits(d->dialect).isSqlite
             ? fold(std::string(a)) == fold(std::string(b))
             : a == b;
}
const DeclaredRelation *ScriptContext::Impl::scopedRelation(Key identity, bool local) const {
  identity.localTemporary = local;
  for (auto scope = this; scope;) {
    if (const auto found = scope->relations.find(identity); found != scope->relations.end())
      return &found->second;
    const auto *parent = scope->baseCurrent() ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == dialect ? parent->d.get() : nullptr;
  }
  return nullptr;
}
const CatalogSnapshot *ScriptContext::Impl::unscopedBaseCatalog() const {
  auto scope = this;
  while (scope->baseCurrent()) {
    const auto *parent = dynamic_cast<const ScriptContext *>(scope->base);
    if (!parent || parent->d->dialect != dialect) return scope->base;
    scope = parent->d.get();
  }
  return nullptr;
}
std::optional<TableDefinition>
ScriptContext::findTable(const NameResolutionContext &ctx,
                         const std::vector<std::string> &name) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1)
    return {};
  if (dialectScriptTraits(d->dialect).isIoTDbTree) {
    if (name.empty()) return {};
    if (const auto found = d->iotDbDevices.find(name); found != d->iotDbDevices.end()) {
      TableDefinition device;
      device.name = name.back();
      device.complete = device.arityKnown = false;
      for (const auto &item : found->second) {
        device.columns.push_back(item.column);
        if (item.alias) {
          auto alias = item.column;
          alias.name = *item.alias;
          alias.hidden = true;
          device.columns.push_back(std::move(alias));
        }
      }
      return device;
    }
    return d->iotDbCatalogInherited && d->baseCurrent() ? d->base->findTable(ctx, name) : std::nullopt;
  }
  if (name.empty() || name.size() > 3)
    return {};
  if (ctx.db2iLibraryLookup && name.size() == 1) return db2iLibraryRelation(ctx, name.front()).first;
  if (const auto owners = sqlServerOwners(ctx, name); !owners.empty())
    return sqlServerPathRelation(ctx, name.front(), owners).first;
  if ((ctx.db2SchemaUnknown || ctx.derbySchemaUnknown) && name.size() == 1) return {};
  if (dialectScriptTraits(d->dialect).isPostgres && name.size() == 1 && (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRelation(ctx, name.front()).first;
  if (dialectScriptTraits(d->dialect).isOracle &&
      name == std::vector<std::string>{"SYS", "DUAL"}) {
    TableDefinition table;
    table.database = ctx.database;
    table.schema = "SYS";
    table.name = "DUAL";
    table.columns = {{"DUMMY", ValueType::String}};
    return table;
  }
  auto key = d->relationKey(ctx, name);
  if (d->layeredRelation(key)) {
    const auto *local = d->scopedRelation(key, true);
    if (local && local->state != State::Absent)
      return local->state == State::Present ? std::optional<TableDefinition>{local->table} : std::nullopt;
    if (const auto *permanent = d->scopedRelation(key, false))
      return permanent->state == State::Present ? std::optional<TableDefinition>{permanent->table} : std::nullopt;
    const auto *base = d->unscopedBaseCatalog();
    auto found = base ? base->findTable(ctx, name) : std::nullopt;
    return local && found && found->sessionTemporary ? std::nullopt : found;
  }
  if (dialectScriptTraits(d->dialect).isPinot) {
    if (const auto physical = d->pinotPhysicalState(key)) {
      if (*physical == State::Absent) return {};
      if (const auto found = d->relations.find(key);
          found != d->relations.end() && found->second.state == State::Present) {
        auto table = found->second.table;
        table.name = name.back();
        return table;
      }
      return {};
    }
  }
  if (auto it = d->relations.find(key); it != d->relations.end())
    return it->second.state == State::Present
               ? std::optional<TableDefinition>{it->second.table}
               : std::optional<TableDefinition>{};
  if (d->h2SchemaState(key) != State::Unknown || d->cqlShadowsBase(key.schema) ||
      d->couchbaseShadowsBase(key) || !d->baseCurrent()) return {};
  if (d->pgSchemaOrigins.empty()) {
    auto table = d->base->findTable(ctx, name);
    if (table && d->olapRefreshed(ctx, name, Impl::OlapEvidence::Columns))
      table->complete = table->arityKnown = false;
    return table;
  }
  const auto physical = d->postgresPhysicalName(key, name);
  auto table = physical ? d->base->findTable(ctx, *physical) : std::nullopt;
  if (table && *physical != name) table->schema = key.schema;
  return table;
}
bool ScriptContext::mayListOracleMembers(std::string_view qualifier) const {
  // Script-local packages, routines and sequences are not in the inherited
  // index. Keep the full lookup whenever the script could add candidates.
  if (!dialectScriptTraits(d->dialect).isOracle || !d->objects.empty() || !d->routines.empty() ||
      !d->packages.empty() || !d->baseCurrent()) return true;
  return d->base->mayListOracleMembers(qualifier);
}

void ScriptContext::visitCachedColumnNames(const NameResolutionContext &ctx,
                                           const std::vector<std::string> &name,
                                           const std::function<bool(std::string)> &visit) const {
  // A DROP, unresolved ALTER or local declaration is a shadow even when
  // findTable returned no definition. Do not resurrect old column names.
  const bool oracle = dialectScriptTraits(d->dialect).isOracle;
  if ((!mysql(d->dialect) && !oracle) || !d->inherited || !d->base || name.empty() || name.size() > 2 ||
      d->relations.count(d->relationKey(ctx, name))) return;
  // A script-local synonym or owner change can redirect a seemingly
  // simple reference even when no table declaration was recorded.
  if (oracle && (d->oracleSessionSchema || !d->objects.empty() || !d->relations.empty())) return;
  d->base->visitCachedColumnNames(ctx, name, visit);
}
std::optional<CatalogObjectDefinition> ScriptContext::findOracleSynonym(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return {};
  const auto key = d->objectKey(CatalogObjectKind::Synonym, ctx, name, {});
  if (const auto found = d->objects.find(key); found != d->objects.end()) return found->second;
  if (!d->baseCurrent()) return {};
  if (!ctx.edbCompatibility || d->pgSchemaOrigins.empty()) return d->base->findOracleSynonym(ctx, name);
  const auto &identity = std::get<1>(key);
  const auto physical = d->postgresPhysicalName(identity, name);
  auto result = physical ? d->base->findOracleSynonym(ctx, *physical) : std::nullopt;
  if (result) result->schema = identity.schema;
  return result;
}


ScriptContext::OracleRelation ScriptContext::resolveEdbRelation(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  using Status = OracleSynonymResolution;
  if (name.empty() || name.size() > 2) return {findTable(context, name), Status::None};
  std::vector<std::pair<std::string, std::string>> visited;
  auto target = name;
  bool provisional = false;
  while (visited.size() < 64) {
    std::optional<TableDefinition> table;
    std::optional<CatalogObjectDefinition> alias;
    const auto bind = [&](const std::vector<std::string> &qualified) {
      table = findTable(context, qualified);
      if (table) return true;
      alias = findOracleSynonym(context, qualified);
      return alias.has_value();
    };
    if (target.size() == 1) {
      for (const auto &schema : edbLookupSchemas(context)) {
        if (schema == "$user") {
          provisional = true;
          continue;
        }
        const std::vector<std::string> qualified{schema, target.back()};
        if (bind(qualified)) break;
        provisional |= !tableLookupComplete(context, qualified);
      }
    } else {
      bind(target);
    }
    if (table) {
      if (provisional) table->complete = table->arityKnown = false;
      return {std::move(table), visited.empty() ? Status::None : provisional ? Status::Provisional : Status::Resolved};
    }
    if (!alias) {
      if (visited.empty()) return {};
      return {{}, !provisional && tableLookupComplete(context, target) ? Status::Broken : Status::Unresolved};
    }
    const auto identity = std::make_pair(alias->schema, alias->name);
    if (std::find(visited.begin(), visited.end(), identity) != visited.end())
      return {{}, provisional ? Status::Unresolved : Status::Cycle};
    if (!alias->oracleSynonym || alias->oracleSynonym->target.empty()) return {{}, Status::Unresolved};
    if (alias->oracleSynonym->remote) return {{}, Status::Remote};
    visited.push_back(identity);
    target = alias->oracleSynonym->target;
  }
  return {{}, Status::DepthLimit};
}

ScriptContext::OracleRelation ScriptContext::resolveOracleRelationIn(
    const CatalogSnapshot &catalog, const NameResolutionContext &ctx, const std::vector<std::string> &name) {
  using Status = OracleSynonymResolution;
  if (name.empty() || name.size() > 2) return {catalog.findTable(ctx, name), Status::None};
  std::vector<std::pair<std::string, std::string>> visited;
  std::shared_ptr<const OracleSynonymReference> reference;
  const auto *target = &name;
  bool allowPublic = name.size() == 1;
  bool provisional = false;
  while (visited.size() < 64) {
    if (auto table = catalog.findTable(ctx, *target)) {
      if (provisional) {
        table->complete = false;
        table->arityKnown = false;
      }
      return {std::move(table), visited.empty() ? Status::None : provisional ? Status::Provisional : Status::Resolved};
    }
    const auto &owner = target->size() == 2 ? target->front() : ctx.schema;
    auto alias = owner == "PUBLIC" ? std::optional<CatalogObjectDefinition>{} : catalog.findOracleSynonym(ctx, *target);
    if (!alias && allowPublic) {
      alias = catalog.findOracleSynonym(ctx, {"PUBLIC", target->back()});
      // Incomplete schema metadata cannot rule out a real object shadowing a public synonym.
      if (alias && !catalog.tableLookupComplete(ctx, *target)) provisional = true;
    }
    if (!alias) {
      if (visited.empty()) return {};
      return {{}, !provisional && catalog.tableLookupComplete(ctx, *target) ? Status::Broken : Status::Unresolved};
    }
    const auto identity = std::make_pair(alias->schema, alias->name);
    if (std::find(visited.begin(), visited.end(), identity) != visited.end())
      return {{}, provisional ? Status::Unresolved : Status::Cycle};
    if (!alias->oracleSynonym || alias->oracleSynonym->target.empty()) return {{}, Status::Unresolved};
    if (alias->oracleSynonym->remote) return {{}, Status::Remote};
    visited.push_back(identity);
    reference = std::move(alias->oracleSynonym);
    target = &reference->target;
    // Oracle permits public fallback inside a synonym chain, even when the synonym's target was qualified.
    allowPublic = true;
  }
  return {{}, Status::DepthLimit};
}
bool ScriptContext::tableLookupComplete(
    const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1)
    return false;
  if (!informixCatalogVisible(ctx)) return false;
  if (name.empty() || name.size() > 3)
    return false;
  if (ctx.db2iLibraryLookup && name.size() == 1) return db2iLibraryRelation(ctx, name.front()).second;
  if (const auto owners = sqlServerOwners(ctx, name); !owners.empty())
    return sqlServerPathRelation(ctx, name.front(), owners).second;
  if ((ctx.db2SchemaUnknown || ctx.derbySchemaUnknown) && name.size() == 1) return false;
  if (dialectScriptTraits(d->dialect).isPostgres && name.size() == 1 && (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRelation(ctx, name.front()).second;
  auto key = d->relationKey(ctx, name);
  if (d->layeredRelation(key)) {
    if (const auto *local = d->scopedRelation(key, true)) {
      if (local->state != State::Absent) return local->state == State::Present;
      if (dialectScriptTraits(d->dialect).isSqlAnywhere && !name.back().empty() && name.back().front() == '#') return true;
    }
    if (const auto *permanent = d->scopedRelation(key, false))
      return permanent->state != State::Unknown;
    const auto *base = d->unscopedBaseCatalog();
    return base && base->tableLookupComplete(ctx, name);
  }
  if (dialectScriptTraits(d->dialect).isPinot && d->pinotPhysicalState(key)) return true;
  if (auto it = d->relations.find(key); it != d->relations.end())
    return it->second.state != State::Unknown;
  if (d->h2SchemaState(key) != State::Unknown || d->cqlShadowsBase(key.schema) || d->couchbaseShadowsBase(key)) return true;
  if (d->olapRefreshed(ctx, name, Impl::OlapEvidence::Tables)) return false;
  if (d->pgForeignImports.count({key.database, {}, key.schema})) return false;
  if (!d->pgSchemaOrigins.empty()) {
    const auto physical = d->postgresPhysicalName(key, name);
    return !physical || (d->baseCurrent() && d->base->tableLookupComplete(ctx, *physical));
  }
  return d->baseCurrent() && d->base->tableLookupComplete(ctx, name);
}
std::pair<std::optional<TableDefinition>, bool>
ScriptContext::db2iLibraryRelation(const NameResolutionContext &context, const std::string &name) const {
  if (!context.db2iLibraryList) return {{}, false};
  auto names = context;
  names.db2iLibraryLookup = false;
  names.db2SchemaUnknown = false;
  std::vector<std::string> qualified{{}, name};
  for (const auto &library : *context.db2iLibraryList) {
    if (library.empty()) return {{}, false};
    qualified.front() = library;
    if (auto table = findTable(names, qualified)) return {std::move(table), true};
    if (!tableLookupComplete(names, qualified)) return {{}, false};
  }
  return {{}, true};
}
std::pair<std::optional<TableDefinition>, bool>
ScriptContext::postgresPathRelation(const NameResolutionContext &ctx, const std::string &name) const {
  if (!ctx.postgresSearchPath || ctx.postgresSearchPath->size() > 64) return {{}, false};
  std::optional<TableDefinition> table;
  bool complete = true;
  const auto consider = [&](const std::string &schema) {
    if (schema == "$user") {
      complete = false;
      return false;
    }
    if (schema.empty()) return false;
    const std::vector<std::string> qualified{schema, name};
    table = findTable(ctx, qualified);
    if (table) {
      // Keep candidate names for completion when an earlier namespace is unverified.
      if (!complete) table->complete = table->arityKnown = false;
      return true;
    }
    complete &= tableLookupComplete(ctx, qualified);
    return false;
  };
  const auto &path = *ctx.postgresSearchPath;
  for (const std::string implicit : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [&](const auto &entry) { return entry.name == implicit; }) && consider(implicit))
      return {std::move(table), complete};
  for (const auto &entry : path)
    if (consider(entry.name)) break;
  return {std::move(table), complete};
}
ScriptContext::H2SequenceBinding ScriptContext::findH2Sequence(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  const auto key = d->objectKey(CatalogObjectKind::Sequence, context, name, {});
  for (auto scope = d.get(); scope;) {
    if (const auto entry = scope->objects.find(key); entry != scope->objects.end())
      return entry->second ? H2SequenceBinding{entry->second->h2SequenceType} : H2SequenceBinding{{}, true};
    if (scope->h2SchemaState(std::get<1>(key)) != State::Unknown)
      return {{}, true};
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && dialectScriptTraits(parent->d->dialect).isH2 ? parent->d.get() : nullptr;
  }
  return {};
}

std::optional<bool> ScriptContext::cubridSerialPresence(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  const auto key = d->objectKey(CatalogObjectKind::Sequence, context, name, {});
  for (auto scope = d.get(); scope; ) {
    if (const auto entry = scope->objects.find(key); entry != scope->objects.end())
      return entry->second.has_value();
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && dialectScriptTraits(parent->d->dialect).isCubrid ? parent->d.get() : nullptr;
  }
  return {};
}
ScriptContext::Impl::SqlAnywhereVariableKey ScriptContext::Impl::sqlAnywhereVariableKey(
    bool database, const NameResolutionContext &context, const std::vector<std::string> &name) const {
  auto identity = key(context, name);
  if (!database) identity.schema.clear();
  return {database, std::move(identity)};
}
bool ScriptContext::sqlAnywhereVariableWasDropped(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return false;
  bool dropped = false;
  const auto present = [&](const Impl::SqlAnywhereVariableKey &key) {
    const auto entry = d->sqlAnywhereVariables.find(key);
    if (entry == d->sqlAnywhereVariables.end()) return false;
    if (entry->second) return true;
    dropped = true;
    return false;
  };
  if (name.size() == 1 && present(d->sqlAnywhereVariableKey(false, context, name))) return false;
  if (present(d->sqlAnywhereVariableKey(true, context, name))) return false;
  if (name.size() == 1 && present(d->sqlAnywhereVariableKey(true, context, {"PUBLIC", name.front()}))) return false;
  return dropped;
}
void ScriptContext::Impl::rebuildSqlAnywhereScope() {
  std::vector<ExternalSymbol> symbols = names.localSymbols();
  const auto currentOwner = canonical(names.schema);
  const auto currentDatabase = canonical(names.database);
  std::vector<ExternalSymbol> publicAliases;
  for (const auto &[key, symbol] : sqlAnywhereVariables) {
    if (!symbol || key.second.database != currentDatabase) continue;
    symbols.push_back(*symbol);
    if (!key.first) continue;
    auto unqualified = *symbol;
    unqualified.name = {unqualified.name.back()};
    if (key.second.schema == currentOwner) symbols.push_back(std::move(unqualified));
    else if (key.second.schema == "public") publicAliases.push_back(std::move(unqualified));
  }
  symbols.insert(symbols.end(), std::make_move_iterator(publicAliases.begin()), std::make_move_iterator(publicAliases.end()));
  sqlAnywhereVariableScope = std::make_shared<const LocalBindingScope>(
      std::move(symbols), scriptReferenceProfile(ScriptRefEngine::SqlAnywhere), [] {});
}
std::optional<Diagnostic> ScriptContext::Impl::observeSqlAnywhereVariable(
    const ModelProgram &program, const ModelStatement &query, const ScriptContext &script) {
  const auto &variable = *query.sqlAnywhereVariable;
  if (variable.action == SqlAnywhereVariableAction::Assign) {
    if (script.sqlAnywhereVariableWasDropped(query.context, variable.name))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.nameOrigin,
                        "SQL Anywhere variable was dropped earlier in this script"};
    return {};
  }
  auto identity = sqlAnywhereVariableKey(variable.database, query.context, variable.name);
  auto prior = sqlAnywhereVariables.find(identity);
  if (variable.action == SqlAnywhereVariableAction::Drop && variable.database && variable.name.size() == 1 &&
      (prior == sqlAnywhereVariables.end() || !prior->second)) {
    const auto publicKey = sqlAnywhereVariableKey(true, query.context, {"PUBLIC", variable.name.front()});
    if (const auto candidate = sqlAnywhereVariables.find(publicKey);
        candidate != sqlAnywhereVariables.end() && candidate->second) {
      identity = publicKey;
      prior = candidate;
    }
  }
  if (variable.action == SqlAnywhereVariableAction::Drop && prior != sqlAnywhereVariables.end() && !prior->second) {
    if (variable.existenceGuard) return {};
    return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.nameOrigin,
                      "SQL Anywhere variable was dropped earlier in this script"};
  }
  if (prior == sqlAnywhereVariables.end() && sqlAnywhereVariables.size() >= 512)
    return Diagnostic{DiagnosticCode::ResourceLimit, variable.origin, "SQL Anywhere variable scope exceeds the analysis limit"};
  if (variable.action == SqlAnywhereVariableAction::Drop) {
    sqlAnywhereVariables.insert_or_assign(std::move(identity), std::nullopt);
  } else {
    if (variable.existenceGuard && (prior == sqlAnywhereVariables.end() || prior->second))
      return {}; // A server-side variable may already exist with another type.
    if (prior != sqlAnywhereVariables.end() && prior->second && !variable.replace)
      return Diagnostic{DiagnosticCode::DuplicateAlias, variable.nameOrigin,
                        "SQL Anywhere variable already exists in this scope"};
    if (sqlAnywhereVariableId == std::numeric_limits<std::uint32_t>::max())
      return Diagnostic{DiagnosticCode::ResourceLimit, variable.origin, "SQL Anywhere variable ID limit exceeded"};
    auto resolved = resolveDeclaredType(*variable.type, program.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.type->origin, std::move(resolved.error)};
    auto name = variable.name;
    if (variable.database && name.size() == 1 && !identity.second.schema.empty())
      name.insert(name.begin(), identity.second.schema);
    ExternalSymbol symbol{std::move(name), ++sqlAnywhereVariableId, valueCategory(resolved.type),
                          std::make_shared<const SqlType>(std::move(resolved.type))};
    sqlAnywhereVariables.insert_or_assign(std::move(identity), std::move(symbol));
  }
  rebuildSqlAnywhereScope();
  return {};
}
std::optional<SqlType> ScriptContext::findMariaDbSequenceType(const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (!dialectScriptTraits(d->dialect).isMariaDb || name.empty() || name.size() > 2) return {};
  const auto key = d->objectKey(CatalogObjectKind::Sequence, ctx, name, {});
  if (const auto found = d->objects.find(key); found != d->objects.end())
    return found->second && !found->second->detail.empty() ?
        catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::MariaDb), found->second->detail) : std::nullopt;
  return d->baseCurrent() ? d->base->findMariaDbSequenceType(ctx, name) : std::nullopt;
}
std::optional<CatalogObjectDefinition> ScriptContext::findSqlServerType(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (!dialectScriptTraits(ctx.dialect).isSqlServer || name.empty() || name.size() > 2) return {};
  const auto find = [&](const std::string &owner) -> std::optional<CatalogObjectDefinition> {
    const std::vector<std::string> qualified{owner, name.back()};
    const auto key = d->objectKey(CatalogObjectKind::Type, ctx, qualified, {});
    const auto entry = d->objects.find(key);
    if (entry != d->objects.end()) return entry->second;
    return d->baseCurrent() ? d->base->findSqlServerType(ctx, qualified) : std::nullopt;
  };
  if (name.size() == 2) return find(name.front());
  if (!ctx.schema.empty() && !relationNameEquals(ctx.schema, "dbo"))
    if (auto type = find(ctx.schema)) return type;
  return find("dbo");
}
std::optional<CatalogObjectDefinition> ScriptContext::findPostgresType(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 3 || !dialectScriptTraits(ctx.dialect).isPostgres) return {};
  const auto find = [&](const std::vector<std::string> &spelling) -> std::optional<CatalogObjectDefinition> {
    const auto key = d->objectKey(CatalogObjectKind::Type, ctx, spelling, {});
    const auto entry = d->objects.find(key);
    if (entry != d->objects.end()) return entry->second;
    return d->baseCurrent() ? d->base->findPostgresType(ctx, spelling) : std::optional<CatalogObjectDefinition>{};
  };
  if (name.size() != 1) return find(name);
  if (ctx.postgresSearchPathUnknown) return {};
  if (!ctx.postgresSearchPath) return find(name);
  const auto &path = *ctx.postgresSearchPath;
  if (path.size() > 64) return {};
  for (const std::string schema : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [&](const auto &entry) { return entry.name == schema; }))
      if (auto type = find({schema, name.front()})) return type;
  for (const auto &entry : path) {
    if (entry.name == "$user") return {};
    if (auto type = find({entry.name, name.front()})) return type;
  }
  return {};
}
std::optional<Diagnostic> ScriptContext::Impl::observePostgresType(
    const ModelStatement &query, const ScriptContext &context) {
  const auto &ddl = *query.ddl;
  const bool create = query.kind == StatementKind::Create;
  const bool alter = query.kind == StatementKind::Alter;
  if (!create && !alter && query.kind != StatementKind::Drop) return {};
  constexpr auto kind = CatalogObjectKind::Type;
  Objects changes;
  bool affectsDependents = !create && ddl.dropBehavior == DropBehavior::Cascade;
  const auto identityOf = [&](const CatalogObjectDefinition &object) {
    return ObjectKey{kind, {object.database, object.schema, object.name}, {}};
  };
  const auto edit = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
    if (name.empty()) return {};
    auto identity = objectKey(kind, query.context, name, {});
    if (!create)
      if (const auto known = context.findPostgresType(query.context, name)) identity = identityOf(*known);
    const auto found = objects.find(identity);
    const bool knownDuplicate = found != objects.end() && found->second && found->second->postgresType;
    const bool knownAbsent = found != objects.end() && !found->second;
    if (create ? knownDuplicate : knownAbsent) {
      if (!create && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
          create ? "type already declared in this script" : "type already dropped in this script"};
    }
    if (!create) {
      changes.insert_or_assign(identity, std::nullopt);
      return {};
    }
    const auto &owner = std::get<1>(identity);
    auto type = std::make_shared<PostgresTypeDefinition>();
    type->enumeration = ddl.postgresEnumLabels;
    if (type->enumeration) {
      type->enumValues.reserve(type->enumeration->size());
      for (const auto &label : *type->enumeration) type->enumValues.insert(label.value);
    } else {
      auto composite = std::make_shared<TableDefinition>();
      composite->database = owner.database;
      composite->schema = owner.schema;
      composite->name = owner.name;
      composite->kind = ObjectKind::Type;
      for (const auto &field : ddl.definitions) composite->columns.push_back(declaredColumn(field, dialect));
      type->composite = std::move(composite);
    }
    CatalogObjectDefinition object{kind, owner.database, owner.schema, owner.name, {},
                                   type->enumeration ? "enumeration" : "composite type"};
    object.postgresType = std::move(type);
    changes.insert_or_assign(identity, std::move(object));
    return {};
  };
  if (alter) {
    if (!ddl.postgresTypeAlter) return {};
    auto known = context.findPostgresType(query.context, ddl.name);
    if (!known) return {};
    const auto original = identityOf(*known);
    const auto error = std::visit([&](const auto &change) -> std::optional<Diagnostic> {
      using Change = std::decay_t<decltype(change)>;
      if constexpr (std::is_same_v<Change, PgTypeRename<std::string>> ||
                    std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
        if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) known->name = change.newName;
        else known->schema = change.schema;
        const auto &former = std::get<1>(original);
        if (known->name != former.name || known->schema != former.schema) {
          changes.emplace(original, std::nullopt);
          if (known->postgresType && known->postgresType->composite) {
            auto type = std::make_shared<PostgresTypeDefinition>(*known->postgresType);
            auto record = std::make_shared<TableDefinition>(*type->composite);
            record->schema = known->schema;
            record->name = known->name;
            type->composite = std::move(record);
            known->postgresType = std::move(type);
          }
        }
      } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
        return {}; // Ownership does not change the type's value shape.
      } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
        if (!known->postgresType) return {};
        if (!known->postgresType->enumeration)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "the type is not an enum"};
        const auto &old = *known->postgresType;
        if (old.enumValues.count(change.label.value)) {
          if (change.ifNotExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, change.label.origin, "enum label already exists"};
        }
        if (change.existing && !old.enumValues.count(change.existing->value))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, change.existing->origin, "referenced enum label does not exist"};
        auto labels = std::make_shared<std::vector<PostgresEnumLabel>>(*old.enumeration);
        auto position = labels->end();
        if (change.existing)
          position = std::find_if(labels->begin(), labels->end(), [&](const auto &label) {
            return label.value == change.existing->value;
          });
        if (change.action == PgEnumValueAction::Rename) *position = change.label;
        else {
          if (change.action == PgEnumValueAction::InsertAfter) ++position;
          labels->insert(position, change.label);
        }
        auto type = std::make_shared<PostgresTypeDefinition>();
        type->enumeration = std::move(labels);
        type->enumValues.reserve(type->enumeration->size());
        for (const auto &label : *type->enumeration) type->enumValues.insert(label.value);
        known->postgresType = std::move(type);
      } else {
        if (!known->postgresType) return {};
        if (!known->postgresType->composite)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "the type is not composite"};
        using Action = PgTypeAttributeAction;
        affectsDependents = std::any_of(change.begin(), change.end(), [](const auto &attribute) {
          return attribute.behavior == DropBehavior::Cascade;
        });
        std::set<std::string> touched;
        for (const auto &attribute : change) {
          // The engine applies grouped alterations in internal passes.
          // Repeated edits to the same attribute need that ordering to
          // establish a complete shape.
          if (!touched.insert(attribute.attribute).second) {
            known->postgresType.reset();
            changes.emplace(original, std::move(known));
            return {};
          }
        }
        const auto &previous = *known->postgresType->composite;
        auto record = std::make_shared<TableDefinition>(previous);
        std::unordered_map<std::string_view, std::size_t> fields;
        fields.reserve(previous.columns.size());
        for (std::size_t i = 0; i < previous.columns.size(); ++i) fields.emplace(previous.columns[i].name, i);
        std::vector<bool> dropped(previous.columns.size() + change.size(), false);
        for (const auto &attribute : change) {
          const auto field = fields.find(attribute.attribute);
          const bool present = field != fields.end();
          if (attribute.action == Action::Add && present)
            return Diagnostic{DiagnosticCode::DuplicateAlias, attribute.attributeOrigin, "composite attribute already exists"};
          if (attribute.action != Action::Add && !present) {
            if (attribute.ifExists) continue;
            return Diagnostic{DiagnosticCode::UnknownColumn, attribute.attributeOrigin, "composite attribute does not exist"};
          }
          if (attribute.action == Action::Drop) dropped[field->second] = true;
          else if (attribute.action == Action::Rename) {
            if (attribute.attribute != *attribute.newName && fields.count(*attribute.newName))
              return Diagnostic{DiagnosticCode::DuplicateAlias, attribute.origin, "new composite attribute name already exists"};
            record->columns[field->second].name = *attribute.newName;
          } else {
            BasicColumnSpec<std::string, std::vector<std::string>> column;
            column.name = attribute.attribute;
            column.type = *attribute.type;
            column.collation = attribute.collation;
            auto definition = declaredColumn(column, dialect);
            if (attribute.action == Action::Add) record->columns.push_back(std::move(definition));
            else record->columns[field->second] = std::move(definition);
          }
        }
        std::size_t ordinal = 0;
        record->columns.erase(std::remove_if(record->columns.begin(), record->columns.end(),
            [&](const auto &) { return dropped[ordinal++]; }), record->columns.end());
        auto type = std::make_shared<PostgresTypeDefinition>();
        type->composite = std::move(record);
        known->postgresType = std::move(type);
      }
      if (known) {
        const auto identity = identityOf(*known);
        changes.insert_or_assign(identity, std::move(known));
      }
      return {};
    }, *ddl.postgresTypeAlter);
    if (error) return error;
  } else if (create || ddl.names.empty()) {
    if (auto diagnostic = edit(ddl.name)) return diagnostic;
  } else {
    for (const auto &name : ddl.names)
      if (auto diagnostic = edit(name)) return diagnostic;
  }
  std::size_t newEntries = 0, charge = 3 * (query.origin.end - query.origin.begin);
  for (const auto &[identity, object] : changes) {
    newEntries += !objects.count(identity);
    charge += sizeof(Objects::value_type);
    const auto &key = std::get<1>(identity);
    charge += 2 * (key.database.size() + key.schema.size() + key.name.size());
    if (object && object->postgresType && object->postgresType->composite)
      for (const auto &column : object->postgresType->composite->columns)
        charge += sizeof(ColumnDefinition) + sizeof(SqlType) + column.name.size();
    else if (object && object->postgresType && object->postgresType->enumeration)
      for (const auto &label : *object->postgresType->enumeration)
        charge += sizeof(PostgresEnumLabel) + sizeof(std::string) + 4 * sizeof(void *) + 2 * label.value.size();
  }
  if (objects.size() + newEntries > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "script type context exceeds its budget"};
  bytes += charge;
  for (auto &entry : changes) putObject(entry.first, std::move(entry.second));
  if (affectsDependents) inherited = false;
  return {};
}
State ScriptContext::Impl::mySqlAccountState(const ObjectKey &key) const {
  for (auto layer = this; layer;) {
    if (const auto found = layer->objects.find(key); found != layer->objects.end())
      return found->second ? State::Present : State::Absent;
    const auto *parent = layer->baseMySqlAccountsCurrent()
        ? dynamic_cast<const ScriptContext *>(layer->base) : nullptr;
    layer = parent ? parent->d.get() : nullptr;
  }
  return State::Unknown;
}

std::optional<Diagnostic> ScriptContext::Impl::observeMySqlAccounts(const MySqlAccountManagement &command, SourceRange origin) {
  using Action = MySqlAccountAction;
  constexpr auto kind = CatalogObjectKind::MySqlAccount;
  finish(); // Account statements sit outside MySQL DML transaction boundaries.
  if (!command.atomic) return {}; // The legacy server can apply part of an account list on failure.
  const bool rename = command.action == Action::RenameUser;
  const bool create = command.action == Action::CreateUser || command.action == Action::CreateRole;
  const bool drop = command.action == Action::DropUser || command.action == Action::DropRole;
  const auto identity = [&](const RoleAccount &account) -> ObjectKey {
    return {kind, {{}, fold(account.host.value_or("%")), account.name}, {}};
  };
  if ((rename || drop) && std::any_of(command.targets.begin(), command.targets.end(), [](const auto &target) {
        return target.account.currentUser || (target.renameTo && target.renameTo->currentUser);
      })) {
    forgetMySqlAccounts();
    return {};
  }
  Objects changes;
  const auto state = [&](const ObjectKey &key) {
    const auto pending = changes.find(key);
    if (pending != changes.end()) return pending->second ? State::Present : State::Absent;
    return mySqlAccountState(key);
  };
  const auto add = [&](const ObjectKey &key) {
    const auto &name = std::get<1>(key);
    changes.insert_or_assign(key, CatalogObjectDefinition{kind, {}, name.schema, name.name, {}, "MySQL account"});
  };
  for (const auto &target : command.targets) {
    const auto &account = target.account;
    if (account.currentUser || target.currentSessionFunction) continue;
    const auto key = identity(account);
    const auto known = state(key);
    if (create) {
      if (known == State::Present && command.guarded) continue;
      if (known == State::Present)
        return Diagnostic{DiagnosticCode::DuplicateAlias, account.range, "MySQL account already exists in this script"};
      add(key);
    } else {
      if (known == State::Absent && command.guarded) continue;
      if (known == State::Absent)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, account.range, "MySQL account was removed earlier in this script"};
      if (rename) {
        if (!target.renameTo)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, account.range, "MySQL account rename has no destination"};
        const auto to = identity(*target.renameTo);
        if (state(to) == State::Present || (std::get<1>(key).name == std::get<1>(to).name &&
                                          std::get<1>(key).schema == std::get<1>(to).schema))
          return Diagnostic{DiagnosticCode::DuplicateAlias, target.renameTo->range,
                            "MySQL account rename destination already exists"};
        changes.insert_or_assign(key, std::nullopt);
        add(to);
      } else if (drop) changes.insert_or_assign(key, std::nullopt);
      else if (known == State::Unknown && !command.guarded) add(key);
    }
  }
  if (!command.guarded)
    for (const auto &role : command.defaultRoles)
      if (!role.currentUser && state(identity(role)) == State::Absent)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, role.range, "MySQL default role was removed earlier in this script"};
  std::size_t added = 0, charge = 0;
  for (const auto &[key, object] : changes) {
    const auto &name = std::get<1>(key);
    added += objects.count(key) == 0;
    charge += sizeof(key) + sizeof(object) + 2 * (name.name.size() + name.schema.size());
  }
  if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, origin, "MySQL account declarations exceed the script budget"};
  bytes += charge;
  for (auto &[key, object] : changes) putObject(key, std::move(object));
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresSubscription(
    const ModelPgSubscription &command, const NameResolutionContext &context) {
  using Action = PgSubscriptionAction;
  using Option = PgSubscriptionOption;
  constexpr auto kind = CatalogObjectKind::Subscription;
  const auto key = [&](const std::string &name) { return objectKey(kind, context, {name}, {}); };
  const auto action = command.action;
  const auto identity = key(command.name);
  const auto previous = objects.find(identity);
  const bool known = previous != objects.end();
  const bool present = known && previous->second.has_value();
  const auto error = [&](std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigin, std::move(message)};
  };
  if (action == Action::Create && present)
    return error("PostgreSQL subscription already exists in this script: " + command.name);
  if (action != Action::Create && known && !present && !command.ifExists)
    return error("PostgreSQL subscription has been dropped or renamed: " + command.name);
  auto state = std::make_shared<PgSubscriptionState>();
  if (present && previous->second->postgresSubscriptionState)
    *state = *previous->second->postgresSubscriptionState;

  if ((pgSubscriptionRefreshes(command) || action == Action::RefreshSequences) && state->enabled == false)
    return error("a disabled PostgreSQL subscription cannot refresh");
  if (transactionStart && (pgSubscriptionEffect(command) == TransactionEffect::ForbiddenInTransaction ||
      (action == Action::Drop && state->hasSlot == true)))
    return error("this PostgreSQL subscription operation must run outside the active script transaction");
  if (action == Action::Enable && state->hasSlot == false)
    return error("assign a replication slot before enabling the PostgreSQL subscription");

  const auto flag = [&](Option option) { return pgSubscriptionBoolean(command, option); };
  const auto slot = pgSubscriptionText(command, Option::SlotName);
  if (action == Action::Create) {
    state->enabled = flag(Option::Connect).value_or(true) && flag(Option::Enabled).value_or(true);
    state->hasSlot = slot != "none";
  } else if (action == Action::SetOptions) {
    if (slot == "none" && state->enabled == true)
      return error("disable the PostgreSQL subscription before unsetting its slot");
    if (state->hasSlot == false && (flag(Option::Failover).has_value() || flag(Option::TwoPhase) == true))
      return error("assign a replication slot before changing failover or enabling two-phase replication");
    if (slot) state->hasSlot = *slot != "none";
  } else if (action == Action::Disable || action == Action::Enable) {
    state->enabled = action == Action::Enable;
  }

  std::size_t listBytes = 0;
  if (action == Action::Create || action == Action::SetPublications) {
    state->publications = std::make_shared<const std::vector<std::string>>(command.publications);
  } else if ((action == Action::AddPublications || action == Action::DropPublications) && state->publications) {
    const auto &previousList = *state->publications;
    std::unordered_set<std::string_view> names(previousList.begin(), previousList.end());
    const bool add = action == Action::AddPublications;
    for (std::size_t i = 0; i < command.publications.size(); ++i) {
      const auto &publication = command.publications[i];
      if (add ? !names.insert(publication).second : !names.erase(publication))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, command.publicationOrigins[i],
                          add ? "publication is already in this subscription: " + publication
                              : "publication is absent from this subscription: " + publication};
    }
    if (names.empty()) return error("a PostgreSQL subscription needs at least one publication");
    std::vector<std::string> list;
    list.reserve(names.size());
    for (const auto &publication : previousList)
      if (names.count(publication)) list.push_back(publication);
    if (add) list.insert(list.end(), command.publications.begin(), command.publications.end());
    state->publications = std::make_shared<const std::vector<std::string>>(std::move(list));
  }
  if (state->publications && (!present || !previous->second->postgresSubscriptionState ||
      previous->second->postgresSubscriptionState->publications != state->publications)) {
    if (state->publications->size() > 4096)
      return Diagnostic{DiagnosticCode::ResourceLimit, command.origin, "script subscription publication list exceeds the object budget"};
    for (const auto &publication : *state->publications) listBytes += sizeof(std::string) + publication.size();
  }

  Objects changes;
  const auto declare = [&](const std::string &name) {
    CatalogObjectDefinition entry{kind, context.database, {}, name, {}, "PostgreSQL subscription"};
    entry.postgresSubscriptionState = state;
    changes.insert_or_assign(key(name), std::move(entry));
  };
  if (action == Action::Drop) changes.insert_or_assign(identity, std::nullopt);
  else if (action == Action::Rename) {
    if (!command.rename) return error("subscription replacement name is missing");
    const auto destination = objects.find(key(*command.rename));
    if (destination != objects.end() && destination->second)
      return error("PostgreSQL subscription already exists in this script: " + *command.rename);
    changes.insert_or_assign(identity, std::nullopt);
    declare(*command.rename);
  } else declare(command.name);

  std::size_t added = 0, charge = listBytes;
  for (const auto &[objectKey, value] : changes) {
    if (!objects.count(objectKey)) ++added;
    const auto &object = std::get<1>(objectKey);
    charge += sizeof(objectKey) + sizeof(value) + object.name.size() + object.database.size();
    if (value) charge += sizeof(PgSubscriptionState) + value->name.size() + value->database.size() + value->detail.size();
  }
  if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, command.origin, "script subscriptions exceed the object/byte budget"};
  bytes += charge;
  for (auto &[objectKey, value] : changes) putObject(objectKey, std::move(value));
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresNamespace(const ModelStatement &statement) {
  using Action = PgNamespaceAction;
  const auto &ddl = *statement.ddl;
  if (ddl.name.empty()) return {}; // AUTHORIZATION of an implicit session principal has no written schema name.
  const bool schema = ddl.object == ObjectKind::Schema;
  const auto kind = schema ? CatalogObjectKind::Schema : CatalogObjectKind::Database;
  const auto &context = statement.context;
  const auto &target = ddl.name.front();
  const auto identity = [&](const std::string &name) { return objectKey(kind, context, {name}, {}); };
  const auto state = [&](const std::string &name) -> std::optional<bool> {
    const auto declaration = objects.find(identity(name));
    if (declaration != objects.end()) return declaration->second.has_value();
    if (baseCurrent()) {
      const auto existing = base->listObjects(context, kind, 512);
      if (std::any_of(existing.begin(), existing.end(), [&](const auto &entry) { return entry.name == name; }))
        return true;
    }
    return {};
  };
  const auto error = [&](std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin, std::move(message)};
  };
  if (transactionStart && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return error("this database operation cannot run inside a transaction block");
  const auto &ns = ddl.postgresNamespace;
  const bool rename = ns && ns->action == Action::Rename;
  const bool create = statement.kind == StatementKind::Create;
  const bool drop = statement.kind == StatementKind::Drop;
  const auto previous = state(target);
  if (create && previous == true) {
    if (ddl.ifNotExists) return {};
    return error("PostgreSQL database or schema already exists: " + target);
  }
  if (!create && !drop && previous == false)
    return error("PostgreSQL database or schema was removed earlier in the script: " + target);
  if (!schema && !context.database.empty() && target == context.database && (drop || rename))
    return error("cannot drop or rename the currently connected PostgreSQL database");
  if (!schema && create && !context.database.empty() && target == context.database)
    return error("the currently connected PostgreSQL database already exists");
  if (rename && (!ns->newName || *ns->newName == target || state(*ns->newName) == true))
    return error("PostgreSQL database or schema rename destination already exists");
  if (!create && !drop && !rename) return {};
  Objects objectChanges;
  PgSchemaOrigins schemaChanges;
  Relations relationChanges;
  PgRoutineSchemas routineChanges;
  PgForeignImports foreignImportChanges;
  const auto declare = [&](const std::string &name) {
    objectChanges.insert_or_assign(identity(name),
        CatalogObjectDefinition{kind, schema ? context.database : std::string{}, {}, name, {}, "script declaration"});
  };
  if (create) {
    declare(target);
    if (schema && (!ddl.ifNotExists || previous == false)) schemaChanges[{context.database, {}, target}] = std::nullopt;
  } else {
    const auto names = ddl.names.empty() ? std::vector<std::vector<std::string>>{ddl.name} : ddl.names;
    const auto changeSchema = [&](const std::string &name, const std::optional<std::string> &replacement) -> bool {
      if (!schema) return true;
      Key schemaIdentity{context.database, {}, name};
      if (replacement)
        schemaChanges[{context.database, {}, *replacement}] =
            postgresPhysicalSchema({context.database, name, {}});
      if (pgForeignImports.count(schemaIdentity)) {
        foreignImportChanges.emplace(schemaIdentity, false);
        if (replacement) foreignImportChanges.emplace(Key{context.database, {}, *replacement}, true);
      }
      schemaChanges[std::move(schemaIdentity)] = std::nullopt;
      for (const auto &[key, relation] : relations) {
        if (key.database != context.database || key.schema != name || relation.state == State::Absent) continue;
        if (!replacement && ddl.dropBehavior != DropBehavior::Cascade && relation.state == State::Present) return false;
        if (replacement) {
          auto moved = relation;
          moved.table.schema = *replacement;
          relationChanges.insert_or_assign({key.database, *replacement, key.name}, std::move(moved));
        }
        relationChanges.insert_or_assign(key, DeclaredRelation{State::Absent, {}});
      }
      for (std::size_t index = 0; index < routines.size(); ++index) {
        if (routines[index].database != context.database || postgresRoutineSchema(index) != name) continue;
        if (!replacement && ddl.dropBehavior != DropBehavior::Cascade) return false;
        routineChanges[index] = replacement;
      }
      for (const auto &[key, object] : objects) {
        const auto &objectId = std::get<1>(key);
        if (objectId.database != context.database || objectId.schema != name) continue;
        if (replacement) {
          auto move = object;
          if (move) move->schema = *replacement;
          objectChanges[{std::get<0>(key), {context.database, *replacement, objectId.name}, std::get<2>(key)}] = std::move(move);
        }
        objectChanges[key] = std::nullopt;
      }
      return true;
    };
    for (const auto &name : names) {
      const auto old = state(name.front());
      if (drop && old == false) {
        if (ddl.ifExists) continue;
        return error("PostgreSQL database or schema was already removed: " + name.front());
      }
      if (!changeSchema(name.front(), rename ? ns->newName : std::nullopt))
        return error("a PostgreSQL schema with dependent objects requires DROP SCHEMA CASCADE");
      objectChanges[identity(name.front())] = std::nullopt;
    }
    if (rename) declare(*ns->newName);
  }
  const auto adds = [](const auto &changes, const auto &state) {
    return std::count_if(changes.begin(), changes.end(), [&](const auto &entry) { return !state.count(entry.first); });
  };
  std::size_t charge = 0;
  for (const auto &[key, relation] : relationChanges) charge += relationCharge(key, relation);
  for (const auto &[key, value] : objectChanges) {
    const auto &entry = std::get<1>(key);
    charge += sizeof(key) + sizeof(value) + 2 * (entry.database.size() + entry.schema.size() + entry.name.size());
  }
  for (const auto &[key, value] : schemaChanges)
    charge += sizeof(key) + sizeof(value) + key.database.size() + key.name.size() + (value ? value->size() : 0);
  for (const auto &[index, value] : routineChanges)
    charge += sizeof(index) + sizeof(value) + (value ? value->size() : 0);
  for (const auto &[key, value] : foreignImportChanges)
    charge += sizeof(key) + sizeof(value) + key.database.size() + key.name.size();
  if (objects.size() + adds(objectChanges, objects) > 4096 ||
      relations.size() + adds(relationChanges, relations) > 1024 ||
      pgForeignImports.size() + adds(foreignImportChanges, pgForeignImports) > 1024 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, statement.origin, "PostgreSQL namespace changes exceed the script context budget"};
  for (auto &[key, value] : relationChanges) {
    if (transactionStart) remember(relations, relationUndo, key);
    relations.insert_or_assign(key, std::move(value));
  }
  for (auto &[key, value] : objectChanges) putObject(key, std::move(value));
  for (auto &[key, value] : schemaChanges) {
    if (transactionStart) remember(pgSchemaOrigins, pgSchemaUndo, key);
    pgSchemaOrigins.insert_or_assign(key, std::move(value));
  }
  for (auto &[index, value] : routineChanges) {
    if (transactionStart) remember(pgRoutineSchemas, pgRoutineSchemaUndo, index);
    pgRoutineSchemas.insert_or_assign(index, std::move(value));
  }
  for (const auto &[key, value] : foreignImportChanges) {
    if (transactionStart) remember(pgForeignImports, pgForeignImportUndo, key);
    if (value) pgForeignImports.insert_or_assign(key, true);
    else pgForeignImports.erase(key);
  }
  bytes += charge;
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresForeignData(const ModelStatement &query) {
  using Action = PgForeignDataAction;
  using Object = PgForeignDataObject;
  constexpr auto wrapperKind = CatalogObjectKind::ForeignDataWrapper;
  constexpr auto serverKind = CatalogObjectKind::ForeignServer;
  const auto &command = *query.postgresForeignData;
  const auto &context = query.context;
  const auto key = [&](auto kind, const std::string &name) {
    return objectKey(kind, context, {name}, {});
  };
  const auto issue = [&](std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, std::move(message)};
  };
  if (command.server && droppedPostgresForeignServer(context, *command.server) &&
      !(command.action == Action::Drop && command.guarded))
    return issue("foreign-data command references a server dropped or renamed earlier in this script");
  if (command.action == Action::Import) {
    if (!command.namespaceTarget) return issue("IMPORT FOREIGN SCHEMA requires a local schema");
    const Key schema{context.database, {}, *command.namespaceTarget};
    const auto charge = sizeof(schema) + schema.database.size() + schema.name.size();
    if (!pgForeignImports.count(schema)) {
      if (pgForeignImports.size() >= 1024 || charge > 8 * 1024 * 1024 - bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "foreign schema imports exceed script context limits"};
      if (transactionStart) remember(pgForeignImports, pgForeignImportUndo, schema);
      pgForeignImports.emplace(schema, true);
      bytes += charge;
    }
    // Keep positive declarations and unmodified schema metadata. A wrapper can
    // import a name dropped earlier in this schema, so old tombstones expire.
    for (auto it = relations.begin(); it != relations.end();) {
      const auto &name = it->first;
      if (name.database != schema.database || name.schema != schema.name || it->second.state == State::Present) {
        ++it;
        continue;
      }
      if (transactionStart) remember(relations, relationUndo, name);
      it = relations.erase(it);
    }
    return {};
  }
  if (command.object == Object::UserMapping) return {};
  if (!command.name) return issue("missing foreign-data object name");
  const bool wrapper = command.object == Object::Wrapper;
  const auto kind = wrapper ? wrapperKind : serverKind;
  const auto identity = key(kind, *command.name);
  const auto found = objects.find(identity);
  const bool known = found != objects.end();
  const bool present = known && found->second.has_value();
  if (command.action == Action::Create) {
    if (present) {
      if (command.guarded) return {};
      return issue("foreign-data object is already declared in this script");
    }
    if (command.wrapper) {
      const auto dependency = objects.find(key(wrapperKind, *command.wrapper));
      if (dependency != objects.end() && !dependency->second)
        return issue("server references a wrapper dropped or renamed earlier in this script");
    }
  } else if (known && !present) {
    if (command.guarded) return {};
    return issue("foreign-data object was dropped or renamed earlier in this script");
  }
  if (command.rename && *command.name == *command.rename) return {};
  if (command.action == Action::Alter && !command.rename) return {};

  Objects edits;
  std::map<Key, DeclaredRelation> remoteTables;
  auto object = present ? *found->second : CatalogObjectDefinition{
      kind, context.database, {}, *command.name, {}, wrapper ? "PostgreSQL foreign-data wrapper" : "PostgreSQL foreign server"};
  if (command.action == Action::Create) {
    if (command.wrapper && (!command.guarded || known)) object.parent = *command.wrapper;
    edits.emplace(identity, std::move(object));
  } else {
    edits.emplace(identity, std::nullopt);
    std::set<std::string> affectedServers;
    if (!wrapper) affectedServers.insert(*command.name);
    if (command.rename) {
      const auto target = key(kind, *command.rename);
      if (const auto existing = objects.find(target); existing != objects.end() && existing->second)
        return issue("a foreign-data object already has the target name");
      object.name = *command.rename;
      edits.emplace(target, std::move(object));
    }
    if (wrapper) {
      for (const auto &[id, server] : objects) {
        if (std::get<0>(id) != serverKind || std::get<1>(id).database != context.database ||
            !server || server->parent != *command.name) continue;
        if (command.rename) {
          auto renamed = *server;
          renamed.parent = *command.rename;
          edits.emplace(id, std::move(renamed));
        } else {
          affectedServers.insert(server->name);
          if (command.dropBehavior != DropBehavior::Cascade)
            return issue("dropping this wrapper also requires dropping its declared servers");
          edits.emplace(id, std::nullopt);
        }
      }
    }
    for (const auto &[id, relation] : relations) {
      if (id.database != context.database || relation.state != State::Present || !relation.table.postgresForeignServer ||
          !affectedServers.count(*relation.table.postgresForeignServer)) continue;
      if (command.rename) {
        auto renamed = relation;
        renamed.table.postgresForeignServer = *command.rename;
        remoteTables.emplace(id, std::move(renamed));
      } else if (command.dropBehavior == DropBehavior::Cascade) {
        remoteTables.emplace(id, DeclaredRelation{State::Absent, {}});
      } else {
        return issue("dropping this server also requires dropping its declared foreign tables");
      }
    }
  }

  std::size_t charge = 0, extra = 0;
  for (const auto &[id, value] : edits) {
    const auto &object = std::get<1>(id);
    charge += sizeof(id) + object.database.size() + object.name.size();
    if (value) charge += sizeof(*value) + value->database.size() + value->name.size() +
        value->parent.size() + value->detail.size();
    extra += !objects.count(id);
  }
  for (const auto &[id, value] : remoteTables) charge += relationCharge(id, value);
  if (objects.size() + extra > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "foreign-data declarations exceed script context limits"};
  bytes += charge;
  if (command.action == Action::Drop && command.dropBehavior == DropBehavior::Cascade) inherited = false;
  for (auto &[id, value] : edits) putObject(id, std::move(value));
  for (auto &[id, value] : remoteTables) {
    if (transactionStart) remember(relations, relationUndo, id);
    relations.insert_or_assign(id, std::move(value));
  }
  return {};
}

std::vector<std::string> ScriptContext::matchingNamespaces(
    const NameResolutionContext &ctx, CatalogObjectKind kind, std::size_t limit,
    const NamespaceNameFilter &accept) const {
  const bool databases = kind == CatalogObjectKind::Database;
  if (!limit || (!databases && kind != CatalogObjectKind::Schema)) return {};
  if (!dialectScriptTraits(d->dialect).isSqlServer && !ctx.olapCatalogs && !(databases && mysql(d->dialect) && !ctx.separateMySqlSchema))
    return CatalogSnapshot::matchingNamespaces(ctx, kind, limit, accept);

  std::vector<std::string> names;
  std::set<std::string> seen;
  const auto database = d->canonical(ctx.database);
  const auto eligible = [&](const std::string &name) {
    return !name.empty() && !seen.count(name) && (!accept || accept(name)) && seen.insert(name).second;
  };
  // Script-local declarations shadow both explicit and inferred entries.
  for (const auto &[key, object] : d->objects) {
    if (names.size() == limit) return names;
    if (std::get<0>(key) == kind && object && std::get<1>(key).database == database && eligible(object->name))
      names.push_back(object->name);
  }
  const auto visible = [&](const std::string &name) {
    return !d->objects.count(d->objectKey(kind, ctx, {name}, {})) && eligible(name);
  };
  for (const auto &[key, relation] : d->relations) {
    if (names.size() == limit) return names;
    if (relation.state != State::Present || (!databases && key.database != database)) continue;
    if (databases && ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.database.empty() &&
        (relation.table.schema.empty() || relation.table.database == relation.table.schema)) continue;
    const auto &name = databases ? relation.table.database : relation.table.schema;
    if (visible(name)) names.push_back(name);
  }
  // Namespace hints can come from sibling snapshots while the active
  // database is loading. An invalidated script must still hide its base.
  if (d->inherited && d->base && names.size() < limit) {
    auto inherited = d->base->matchingNamespaces(ctx, kind, limit - names.size(), visible);
    names.insert(names.end(), std::make_move_iterator(inherited.begin()), std::make_move_iterator(inherited.end()));
  }
  return names;
}
std::vector<CatalogObjectDefinition>
ScriptContext::listObjects(const NameResolutionContext &ctx,CatalogObjectKind kind,std::size_t limit) const {
  return matchingObjects(ctx, kind, limit, {});
}
std::vector<CatalogObjectDefinition> ScriptContext::matchingObjects(
    const NameResolutionContext &ctx, CatalogObjectKind kind, std::size_t limit,
    const CatalogObjectNameFilter &accept) const {
  if (!limit || (kind != CatalogObjectKind::Database && !informixCatalogVisible(ctx))) return {};
  const bool account = kind == CatalogObjectKind::MySqlAccount;
  const bool postgresDatabase = dialectScriptTraits(d->dialect).isPostgres && kind == CatalogObjectKind::Database;
  const bool global = kind == CatalogObjectKind::Role || kind == CatalogObjectKind::TableGroup ||
                      kind == CatalogObjectKind::Tablespace || account || postgresDatabase;
  // CQL index names are unique in the keyspace but disappear with their table.
  const bool tableScoped = d->objectNameScopedToTable(kind) ||
      (kind == CatalogObjectKind::Index && dialectScriptTraits(d->dialect).isCassandra);
  const auto ownerKey = [&](const std::string &database, const std::string &schema, const std::string &parent) {
    if (dialectScriptTraits(d->dialect).isSqlServer && !parent.empty() && parent.front() == '#')
      return d->relationKey(ctx, {database, schema, parent});
    return d->visibleOwner(d->key(relationNamespace(ctx, d->dialect, database, schema), {parent}));
  };
  const auto active = d->canonical(ctx.database);
  std::vector<CatalogObjectDefinition> out;
  for (const auto &[key, object] : d->objects) {
    if (out.size() == limit) return out;
    if (std::get<0>(key) != kind || !object || (!global && std::get<1>(key).database != active)) continue;
    if (tableScoped) {
      const auto identity = ownerKey(object->database, object->schema, object->parent);
      if (identity.localTemporary != std::get<1>(key).localTemporary) continue;
      const auto owner = d->relations.find(identity);
      if (owner != d->relations.end() && owner->second.state != State::Present) continue;
    }
    if (!accept || accept(object->database, object->schema, object->name, object->parent))
      out.push_back(*object);
  }
  if (dialectScriptTraits(d->dialect).isCassandra && kind == CatalogObjectKind::Schema)
    for (const auto &[name, state] : d->cqlKeyspaces) {
      if (out.size() == limit) return out;
      if (state != State::Absent && (!accept || accept(ctx.database, {}, name, {})))
        out.push_back({kind, ctx.database, {}, name, {}, "CQL keyspace"});
    }
  if (kind == CatalogObjectKind::Projection)
    for (const auto &[key, relation] : d->relations) {
      if (out.size() == limit) return out;
      if (key.database == active && relation.state == State::Present &&
          relation.table.kind == ObjectKind::Projection &&
          (!accept || accept(key.database, key.schema, relation.table.name, {})))
        out.push_back({kind, key.database, key.schema, relation.table.name, {}, "Vertica projection"});
    }
  if (out.size() == limit || !(account ? d->baseMySqlAccountsCurrent() : d->baseCurrent())) return out;
  const bool schemaBound = kind != CatalogObjectKind::Schema && !postgresDatabase && !d->pgSchemaOrigins.empty();
  const auto moves = schemaBound ? d->postgresSchemaMoves(ctx.database) : std::map<std::string, std::string>{};
  // Resolve inherited names in the script's namespace before running the
  // caller's predicate. A hidden object must not consume an exact-match slot.
  const auto visible = [&](const std::string &database, const std::string &schema,
                           const std::string &name, const std::string &parent) {
    const auto exposed = schemaBound && !schema.empty() ? d->postgresVisibleSchema(moves, database, schema) : &schema;
    if (!exposed) return false;
    if (dialectScriptTraits(d->dialect).isCassandra) {
      if (kind == CatalogObjectKind::Schema ? d->cqlKeyspaces.count(name) != 0 : d->cqlShadowsBase(*exposed))
        return false;
    }
    if (tableScoped && !d->inheritsRelationObjects(ownerKey(database, *exposed, parent))) return false;
    if (kind == CatalogObjectKind::Projection) {
      if (d->relations.count(d->key(relationNamespace(ctx, d->dialect, database, *exposed), {name}))) return false;
    } else if (!d->objects.empty()) {
      const auto scope = relationNamespace(ctx, d->dialect, database, *exposed);
      const auto identity = d->objectKey(kind, scope, {name}, parent);
      if (d->objects.count(identity) ||
          (!exposed->empty() && d->h2SchemaState(std::get<1>(identity)) != State::Unknown)) return false;
    }
    return !accept || accept(database, *exposed, name, parent);
  };
  appendInherited(out, d->base->matchingObjects(ctx, kind, limit - out.size(), visible), moves, limit);
  return out;
}
bool ScriptContext::cockroachIndexRemoved(const NameResolutionContext &ctx,
    const std::vector<std::string> &table, std::string_view index) const {
  if (!d->cockroachIndexes || table.empty() || index.empty()) return false;
  const auto owner = d->key(ctx, table);
  const Key identity{owner.database, owner.schema, std::string(index)};
  const auto found = d->objects.find({CatalogObjectKind::Index, identity, owner.name});
  return found != d->objects.end() && !found->second;
}
std::optional<InspectionKind> ScriptContext::dorisIndexPolicyKind(std::string_view name) const {
  const auto it = d->dorisPolicies.find(detail::dorisPolicyKey(name));
  if (it != d->dorisPolicies.end())
    return it->second.certain ? it->second.kind : std::optional<InspectionKind>{};
  return d->baseCurrent() ? d->base->dorisIndexPolicyKind(name) : std::nullopt;
}

bool ScriptContext::dorisIndexPolicyRemoved(std::string_view name) const {
  const auto it = d->dorisPolicies.find(detail::dorisPolicyKey(name));
  if (it != d->dorisPolicies.end()) return !it->second.kind;
  return d->baseCurrent() && d->base->dorisIndexPolicyRemoved(name);
}

std::vector<std::string> ScriptContext::listDorisIndexPolicies(InspectionKind kind, std::size_t limit) const {
  std::vector<std::string> out;
  if (!limit || !dorisIndexPolicyListing(kind)) return out;
  for (const auto &item : d->dorisPolicies) {
    if (item.second.kind != kind) continue;
    out.push_back(item.second.name);
    if (out.size() == limit) return out;
  }
  if (d->baseCurrent()) {
    const auto room = limit - out.size();
    const auto extra = std::min(d->dorisPolicies.size(), std::numeric_limits<std::size_t>::max() - room);
    for (const auto &candidate : d->base->listDorisIndexPolicies(kind, room + extra)) {
      if (d->dorisPolicies.count(detail::dorisPolicyKey(candidate))) continue;
      out.push_back(candidate);
      if (out.size() == limit) break;
    }
  }
  return out;
}

// Server objects outlive USE / SWITCH and cannot be rolled back by a
// transaction on the current database. Store only names and dependencies,
// never the property values or a pointer into the preceding compilation.
std::optional<Diagnostic> ScriptContext::observeDorisPolicy(const ModelStatement &q, SqlExtension extension) {
  if (!dialectScriptTraits(d->dialect).isMySql || !q.dorisIndexPolicy ||
      !q.dorisIndexPolicy->validFor(q.kind, extension))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的倒排索引组件操作"};
  const auto &policy = *q.dorisIndexPolicy;
  const auto key = detail::dorisPolicyKey(policy.name);
  if (key.empty()) return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "组件名称不能为空"};
  const auto previous = dorisIndexPolicyKind(key);
  // IF NOT EXISTS establishes presence but does not prove which kind
  // already owned the name. Keep completion hints separate from binding.
  bool present = previous.has_value();
  if (!present) for (const auto *layer = this; layer; ) {
    const auto local = layer->d->dorisPolicies.find(key);
    if (local != layer->d->dorisPolicies.end()) {
      present = local->second.kind.has_value();
      break;
    }
    layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
  }
  const bool removed = !previous && dorisIndexPolicyRemoved(key);
  Impl::DorisPolicyEntry next;
  next.bytes = key.size();
  if (q.kind == StatementKind::DorisDropIndexPolicy) {
    if (previous && *previous != policy.listing)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.kindRange, "删除的组件类型与已有定义不一致"};
    if (removed && !policy.guarded)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "该倒排索引组件已在脚本中删除"};
    // A nearer DROP or replacement shadows dependencies from an outer script.
    std::unordered_set<std::string> shadowed;
    for (const auto *layer = this; layer; ) {
      for (const auto &[owner, entry] : layer->d->dorisPolicies) {
        if (!shadowed.insert(owner).second) continue;
        if (entry.dependencies.count(key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange,
                            "该组件仍由脚本中的分析器或规范化器引用"};
      }
      layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
    }
  } else {
    if (present) {
      if (policy.guarded) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "服务器中已有同名倒排索引组件"};
    }
    // A conditional create against an unknown registry could be a no-op.
    // Offer its name but do not ascribe a new pipeline to an existing object.
    next.kind = policy.listing;
    next.name = policy.name;
    next.bytes += next.name.size();
    next.certain = !policy.guarded || removed;
    if (next.certain) for (const auto &ref : policy.references) {
      auto target = detail::dorisPolicyKey(ref.name);
      if (detail::dorisBuiltinName(target, ref.listing)) continue;
      if (next.dependencies.insert(target).second) next.bytes += target.size() + sizeof(std::string);
    }
  }
  const auto found = d->dorisPolicies.find(key);
  const auto used = d->dorisPolicyBytes - (found == d->dorisPolicies.end() ? 0 : found->second.bytes);
  if (next.bytes > 1024 * 1024 - used || (found == d->dorisPolicies.end() && d->dorisPolicies.size() >= 1024))
    return Diagnostic{DiagnosticCode::ResourceLimit, policy.nameRange, "脚本中的倒排索引组件超过限制"};
  d->dorisPolicyBytes = used + next.bytes;
  d->dorisPolicies.insert_or_assign(key, std::move(next));
  return {};
}

std::vector<std::string> ScriptContext::listTableIndexes(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Index, limit, {});
}
std::vector<std::string> ScriptContext::listTableStatistics(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Statistic, limit, {});
}
std::vector<std::string> ScriptContext::matchingTableObjects(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, CatalogObjectKind type, std::size_t limit,
    const TableObjectNameFilter &accept) const {
  if (type != CatalogObjectKind::Index && type != CatalogObjectKind::Statistic) return {};
  if (!limit || name.empty() || (ctx.db2SchemaUnknown && name.size() == 1)) return {};
  if (!sqlServerOwners(ctx, name).empty()) {
    const auto table = findTable(ctx, name);
    if (!table || table->schema.empty()) return {};
    return matchingTableObjects(ctx, {table->schema, name.front()}, type, limit, accept);
  }
  const auto key = d->visibleOwner(d->relationKey(ctx, name));
  const auto declared = d->relations.find(key);
  if (declared != d->relations.end() && declared->second.state != State::Present) return {};
  std::vector<std::string> out;
  const auto table = findTable(ctx, name);
  const bool index = type == CatalogObjectKind::Index;
  const bool eligible = table
      ? table->kind == ObjectKind::Table || dialectScriptTraits(d->dialect).isSqlServer ||
        (table->kind == ObjectKind::MaterializedView && (d->cockroachIndexes || (d->olapIndexes && index)))
      : index && (d->cockroachIndexes || d->olapIndexes);
  const auto owner = relationNamespace(ctx, d->dialect, table ? table->database : key.database,
                                       table ? table->schema : key.schema);
  const auto &ownerName = table ? table->name : key.name;
  const auto canonicalOwner = d->canonical(ownerName);
  const auto ownerKey = d->key(owner, {ownerName});
  bool shadows = false;
  for (const auto &[entry, object] : d->objects) {
    const auto &[kind, objectKey, parent] = entry;
    if (kind != type || objectKey.database != ownerKey.database || objectKey.schema != ownerKey.schema ||
        objectKey.localTemporary != key.localTemporary || (!parent.empty() && parent != canonicalOwner)) continue;
    shadows = true;
    if (eligible && object && d->canonical(object->parent) == canonicalOwner && (!accept || accept(object->name))) {
      out.push_back(object->name);
      if (out.size() == limit) return out;
    }
  }
  if (!d->inheritsRelationObjects(key) || !d->baseCurrent()) return out;
  const auto from = d->pgSchemaOrigins.empty() ? std::optional<std::vector<std::string>>{name}
                                              : d->postgresPhysicalName(key, name);
  if (!from) return out;
  // Do not spend the caller's exact/prefix budget on a dropped or replaced
  // name. A replacement has already been offered from the script overlay.
  TableObjectNameFilter visible;
  if (shadows)
    visible = [&](const std::string &candidate) {
      return !d->objects.count(d->objectKey(type, owner, {candidate}, ownerName)) &&
             (!accept || accept(candidate));
    };
  auto cached = d->base->matchingTableObjects(ctx, *from, type, limit - out.size(), shadows ? visible : accept);
  if (out.empty()) return cached;
  out.insert(out.end(), std::make_move_iterator(cached.begin()), std::make_move_iterator(cached.end()));
  return out;
}
std::vector<std::string> ScriptContext::tableIndexKeys(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::string_view index) const {
  if (name.empty() || index.empty() || (ctx.db2SchemaUnknown && name.size() == 1)) return {};
  if (!sqlServerOwners(ctx, name).empty()) {
    const auto table = findTable(ctx, name);
    if (!table || table->schema.empty()) return {};
    return tableIndexKeys(ctx, {table->schema, name.front()}, index);
  }
  const auto key = d->visibleOwner(d->relationKey(ctx, name));
  const auto declared = d->relations.find(key);
  if (declared != d->relations.end() && declared->second.state != State::Present) return {};
  const auto table = findTable(ctx, name);
  if (!table && !d->cockroachIndexes && !d->olapIndexes) return {};
  const auto owner = relationNamespace(ctx, d->dialect, table ? table->database : key.database,
                                       table ? table->schema : key.schema);
  const auto &ownerName = table ? table->name : key.name;
  const auto found = d->objects.find(d->objectKey(CatalogObjectKind::Index, owner, {std::string(index)}, ownerName));
  if (found != d->objects.end()) {
    if (!found->second || d->canonical(found->second->parent) != d->canonical(ownerName)) return {};
    return found->second->indexKeys;
  }
  if (!d->inheritsRelationObjects(key) || !d->baseCurrent()) return {};
  if (d->pgSchemaOrigins.empty()) return d->base->tableIndexKeys(ctx, name, index);
  if (const auto from = d->postgresPhysicalName(key, name)) return d->base->tableIndexKeys(ctx, *from, index);
  return {};
}
std::vector<TableDefinition>
ScriptContext::listRelations(const NameResolutionContext &ctx,
                             std::size_t limit) const {
  return matchingRelations(ctx,limit,{});
}
std::vector<TableDefinition>
ScriptContext::completionRelations(const NameResolutionContext &ctx, std::size_t limit,
                                   const RelationNameFilter &accept) const {
  // current() is true even for a DROP tombstone. Never bypass the normal
  // shadowing rules if there is any local catalog state. A non-inherited
  // scope represents an unknown namespace or transaction boundary.
  if (!mysql(d->dialect) || !d->inherited || !d->base || current() || ctx.database.empty())
    return matchingRelations(ctx, limit, accept);
  // A SELECT before FROM should not make a warm Doris name cache disappear.
  // Catalog switches can leave the active database unknown and a REFRESH
  // may invalidate cached names even without creating a local declaration.
  if (ctx.olapCatalogs) {
    if ((ctx.separateMySqlSchema && ctx.schema.empty()) ||
        d->olapRefreshOverflow || !d->olapRefreshes.empty())
      return matchingRelations(ctx, limit, accept);
  } else if (ctx.separateMySqlSchema) {
    return matchingRelations(ctx, limit, accept);
  }
  return d->base->matchingRelations(ctx, limit, accept);
}
std::vector<TableDefinition>
ScriptContext::matchingRelations(const NameResolutionContext &ctx,std::size_t limit,
                                 const RelationNameFilter &accept) const {
  if (!informixCatalogVisible(ctx)) return {};
  const auto moves = d->postgresSchemaMoves(ctx.database);
  const auto visible=[&](const std::string &database,const std::string &schema,
                         const std::string &name, ObjectKind kind) {
    const auto exposed = d->pgSchemaOrigins.empty() ? &schema
        : d->postgresVisibleSchema(moves, database, schema);
    if (!exposed || d->cqlShadowsBase(*exposed)) return false;
    if (d->relations.empty() && !dialectScriptTraits(d->dialect).isCouchbaseSql && !dialectScriptTraits(d->dialect).isH2)
      return !accept || accept(database, *exposed, name, kind);
    const auto key = dialectScriptTraits(d->dialect).isSqlServer && !name.empty() && name.front() == '#'
        ? d->relationKey(ctx, {database, *exposed, name})
        : d->key(relationNamespace(ctx, d->dialect, database, *exposed), {name});
    if (d->relations.count(key) || d->couchbaseShadowsBase(key) ||
        d->h2SchemaState(key) != State::Unknown) return false;
    if (d->layeredRelation(key)) {
      auto local = key;
      local.localTemporary = true;
      const auto own = d->relations.find(local);
      if (own != d->relations.end() && own->second.state == State::Present) return false;
    }
    return !accept || accept(database, *exposed, name, kind);
  };
  // A capped catalog scan must not hide declarations made by the script
  // itself. Run local filters first: completion filters can have their own
  // exact/prefix quotas, so reserving space after scanning is too late.
  std::vector<TableDefinition> out;
  const auto database = d->canonical(ctx.database);
  if (d->mysqlTemporaryLayers && d->baseCurrent() && dynamic_cast<const ScriptContext *>(d->base)) {
    // A nested script can drop a temporary table declared by its parent.
    // Asking the parent for its visible rows would return the now-hidden
    // temporary shape and omit the permanent one. Resolve both layers from
    // the child's viewpoint before consuming any completion quota.
    for (const auto *layer = d.get(); layer;) {
      for (const auto &[identity, declaration] : layer->relations) {
        if (out.size() >= limit) return out;
        if (identity.database != database || declaration.state != State::Present) continue;
        const auto active = d->visibleOwner(identity);
        if (identity.localTemporary != active.localTemporary ||
            d->scopedRelation(identity, active.localTemporary) != &declaration) continue;
        const auto &table = declaration.table;
        if (!accept || accept(table.database, table.schema, table.name, table.kind)) out.push_back(table);
      }
      const auto *parent = layer->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->base) : nullptr;
      layer = parent && parent->d->dialect == d->dialect ? parent->d.get() : nullptr;
    }
    if (const auto *base = d->unscopedBaseCatalog(); base && out.size() < limit) {
      const auto inherited = [&](const auto &db, const auto &schema, const auto &name, ObjectKind kind) {
        const auto identity = d->key(relationNamespace(ctx, d->dialect, db, schema), {name});
        return !d->scopedRelation(identity, false) && !d->visibleOwner(identity).localTemporary &&
               (!accept || accept(db, schema, name, kind));
      };
      appendInherited(out, base->matchingRelations(ctx, limit - out.size(), inherited), moves, limit);
    }
    return out;
  }
  const bool tempdb = dialectScriptTraits(d->dialect).isSqlServer && fold(database) == "tempdb";
  const bool currentSqlServer = dialectScriptTraits(d->dialect).isSqlServer &&
      (database == d->canonical(d->currentSqlServerDatabase()) || (tempdb && fold(d->currentSqlServerDatabase()) == "tempdb"));
  for (const auto &entry : d->relations) {
    if (out.size() >= limit) break;
    if (entry.second.state != State::Present) continue;
    const auto &table = entry.second.table;
    // Complete session tables without inserting "tempdb.dbo." in ordinary
    // FROM lists. Only an external tempdb lookup needs the physical schema.
    if ((currentSqlServer || tempdb) && table.sessionTemporary) {
      const auto &schema = currentSqlServer ? ctx.schema : table.schema;
      if (!accept || accept(ctx.database, schema, table.name, table.kind)) {
        out.push_back(table);
        out.back().database = ctx.database;
        out.back().schema = schema;
      }
      continue;
    }
    if (entry.first.database != database) continue;
    if (d->layeredRelation(entry.first) && !entry.first.localTemporary)
      if (const auto *local = d->scopedRelation(entry.first, true);
          local && local->state == State::Present) continue;
    if (!accept || accept(table.database, table.schema, table.name, table.kind)) out.push_back(table);
  }
  if (out.size() < limit && d->baseCurrent()) {
    appendInherited(out, d->base->matchingRelations(ctx, limit - out.size(), visible), moves, limit);
  }
  return out;
}
Key ScriptContext::Impl::duckDbMacroKey(const NameResolutionContext &context,
                                        const std::vector<std::string> &name, bool temporary) {
  const auto &database = name.size() == 3 ? name.front() : context.database;
  const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
  return {temporary ? "temp" : fold(database.empty() ? "memory" : database),
          fold(temporary && name.size() == 1 ? "main" : (schema.empty() ? "main" : schema)),
          fold(name.back())};
}
std::vector<Key> ScriptContext::Impl::duckDbMacroKeys(const NameResolutionContext &context,
                                                       const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 3) return {};
  std::vector<Key> keys;
  if (name.size() == 1 || (name.size() == 2 && fold(name.front()) == "main"))
    keys.push_back(duckDbMacroKey(context, name, true));
  keys.push_back(duckDbMacroKey(context, name));
  return keys;
}
std::shared_ptr<const RoutineDefinition>
ScriptContext::Impl::exactDuckDbMacro(const DuckDbMacroKey &key) const {
  for (const auto *scope = this; scope;) {
    const auto found = scope->duckDbMacros.find(key);
    if (found != scope->duckDbMacros.end()) return found->second;
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent ? parent->d.get() : nullptr;
  }
  return {};
}
std::shared_ptr<const RoutineDefinition>
ScriptContext::duckDbMacro(const NameResolutionContext &context,
                          const std::vector<std::string> &name, bool table) const {
  for (const auto &key : Impl::duckDbMacroKeys(context, name))
    if (auto definition = d->exactDuckDbMacro({key, table})) return definition;
  return {};
}
std::optional<Diagnostic>
ScriptContext::Impl::observeDuckDbMacro(const ModelProgram &program, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &macro = *ddl.duckDbMacro;
  if (ddl.name.empty() || ddl.name.size() > 3) return {};
  const auto budget = [&] {
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "script macro context exceeds its budget"};
  };
  const auto publish = [&](DuckDbMacroKey key, std::shared_ptr<const RoutineDefinition> definition, std::size_t charge) {
    if (transactionStart) remember(duckDbMacros, duckDbMacroUndo, key);
    bytes += charge;
    duckDbMacros.insert_or_assign(std::move(key), std::move(definition));
  };
  if (query.kind == StatementKind::Drop) {
    const auto keys = duckDbMacroKeys(query.context, ddl.name);
    // Without TABLE, DuckDB attempts the scalar namespace before the table namespace.
    for (bool table : {false, true}) {
      if (macro.table && !table) continue;
      for (const auto &key : keys) {
        if (!exactDuckDbMacro({key, table})) continue;
        const auto charge = sizeof(DuckDbMacroKey) + key.database.size() + key.schema.size() + key.name.size();
        if (charge > 8 * 1024 * 1024 - bytes) return budget();
        publish({key, table}, {}, charge);
        return {};
      }
    }
    return {};
  }
  if (query.kind != StatementKind::Create || ddl.ifNotExists) return {};
  const auto key = duckDbMacroKey(query.context, ddl.name, ddl.temporary);
  const DuckDbMacroKey identity{key, macro.table};
  if (!ddl.orReplace && exactDuckDbMacro(identity))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "macro already created in this script"};
  auto definition = std::make_shared<RoutineDefinition>();
  definition->database = key.database;
  definition->schema = key.schema;
  definition->name = ddl.name.back();
  definition->kind = macro.table ? RoutineKind::TableFunction : RoutineKind::Scalar;
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  std::size_t charge = sizeof(*definition) + sizeof(identity) +
      2 * (key.database.size() + key.schema.size() + key.name.size());
  for (const auto &parameter : macro.parameters) {
    auto &formal = parameters->emplace_back();
    formal.name = parameter.name;
    if (parameter.type && !parameter.type->name.empty()) formal.typeName = parameter.type->name.back();
    formal.hasDefault = parameter.defaultValue != 0;
    definition->minArguments += !formal.hasDefault;
    charge += sizeof(formal) + formal.name.size() + formal.typeName.size();
  }
  definition->maxArguments = parameters->size();
  definition->parameters = std::move(parameters);
  if (macro.table && query.source && query.source <= program.queries.size()) {
    const auto &body = program.queries[query.source - 1];
    auto shape = std::make_shared<TableDefinition>();
    std::set<std::string> aliases;
    if (!body.setOperation && !body.valuesQuery)
      for (const auto &projection : body.projections) {
        const auto &expression = body.expressions.at(projection.expression);
        if (projection.alias.empty() || projection.implicitAlias ||
            projection.duckDbExpanded || expression.kind == ExprKind::Star ||
            !aliases.insert(fold(projection.alias)).second) break;
        shape->columns.push_back({projection.alias, ValueType::Unknown});
      }
    if (!shape->columns.empty() && shape->columns.size() == body.projections.size()) {
      for (const auto &column : shape->columns) charge += sizeof(column) + column.name.size();
      definition->tableResult = std::move(shape);
    }
  }
  if ((!duckDbMacros.count(identity) && duckDbMacros.size() >= 1024) || charge > 8 * 1024 * 1024 - bytes)
    return budget();
  publish(identity, std::move(definition), charge);
  return {};
}
std::vector<PackageVariableDefinition> ScriptContext::findEdbPackageVariables(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if ((!dialectScriptTraits(d->dialect).isPostgres && !dialectScriptTraits(d->dialect).isOracle) || name.empty() || name.size() > 2) return {};
  const auto package = d->packages.find(d->key(ctx, name));
  if (package != d->packages.end()) return package->second.variables;
  return d->baseCurrent() ? d->base->findEdbPackageVariables(ctx, name) : std::vector<PackageVariableDefinition>{};
}

std::vector<PackageTypeDefinition> ScriptContext::findEdbPackageTypes(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if ((!dialectScriptTraits(d->dialect).isPostgres && !dialectScriptTraits(d->dialect).isOracle) || name.empty() || name.size() > 2) return {};
  const auto package = d->packages.find(d->key(ctx, name));
  if (package != d->packages.end()) return package->second.types;
  return d->baseCurrent() ? d->base->findEdbPackageTypes(ctx, name) : std::vector<PackageTypeDefinition>{};
}

std::vector<RoutineDefinition>
ScriptContext::findRoutines(const NameResolutionContext &ctx,
                            const std::vector<std::string> &name,
                            bool procedure) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (dialectScriptTraits(d->dialect).isPostgres && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRoutines(ctx, name.front(), procedure);
  if (dialectScriptTraits(d->dialect).isDb2 && name.size() == 1) {
    std::vector<RoutineDefinition> routines;
    if (!routineLookupComplete(ctx, name, procedure)) return routines;
    const auto append = [&](const std::string &schema) {
      auto qualified = findRoutines(ctx, {schema, name.front()}, procedure);
      routines.insert(routines.end(), std::make_move_iterator(qualified.begin()),
                      std::make_move_iterator(qualified.end()));
    };
    const auto &path = *ctx.db2RoutinePath;
    if (std::find(path.begin(), path.end(), "SYSIBM") == path.end()) append("SYSIBM");
    for (const auto &schema : path) append(schema);
    return routines;
  }
  const auto key = d->key(ctx, name);
  auto out = std::vector<RoutineDefinition>{};
  if (d->h2SchemaState(key) == State::Unknown && d->baseCurrent()) {
    if (d->pgSchemaOrigins.empty()) out = d->base->findRoutines(ctx, name, procedure);
    else if (const auto physical = d->postgresPhysicalName(key, name)) {
      out = d->base->findRoutines(ctx, *physical, procedure);
      if (*physical != name)
        for (auto &routine : out) routine.schema = key.schema;
    }
  }
  const auto replacements = d->postgresReplacements(procedure, &key);
  out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &item) {
    return replacements.hides(item, item.schema) ||
           d->oracleSignatureStale(item.database, item.schema, item.packageName, item.name, item.procedure);
  }), out.end());
  for (std::size_t index = 0; index < d->routines.size(); ++index) {
    const auto &routine = d->routines[index];
    const auto schema = d->postgresRoutineSchema(index);
    if (!schema) continue;
    if (routine.procedure == procedure &&
        (routine.packageName.empty()
          ? d->canonical(routine.database) == key.database && d->canonical(std::string(*schema)) == key.schema &&
            (mysql(d->dialect) ? fold(routine.name) == fold(key.name) : relationNameEquals(routine.name, key.name))
          : oraclePackagedRoutineMatches(ctx, routine, name))) {
      if (dialectScriptTraits(d->dialect).isSqlServer) out.clear();
      if (routine.dropped || replacements.hides(routine, *schema, index + 1)) continue;
      out.push_back(routine);
      if (out.back().schema != *schema) out.back().schema = *schema;
    }
  }
  if ((dialectScriptTraits(d->dialect).isOracle || ctx.edbCompatibility) && name.size() >= 2 && name.size() <= 3) {
    const auto &owner = name.size() == 3 ? name.front() : ctx.schema;
    const auto package = d->packages.find(d->packageKey(ctx.database, owner, name[name.size() - 2]));
    if (package != d->packages.end()) {
      out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &item) {
        return oraclePackagedRoutineMatches(ctx, item, name);
      }), out.end());
      if (!d->staleOracleSignatures.count({package->first, OracleRoutineObject::Package}))
        for (const auto &item : package->second.routines)
          if (item.procedure == procedure && item.name == name.back()) out.push_back(item);
    }
  }
  return out;
}
bool ScriptContext::routineLookupComplete(const NameResolutionContext &ctx,
                                          const std::vector<std::string> &name,
                                          bool procedure) const {
  if (!informixCatalogVisible(ctx)) return false;
  if (dialectScriptTraits(d->dialect).isPostgres && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown)) {
    const auto owners = ctx.postgresRoutinePath();
    if (owners.empty()) return false;
    for (const auto &owner : owners) {
      const std::vector<std::string> qualified{owner, name.front()};
      const auto physical = d->postgresPhysicalName(d->key(ctx, qualified), qualified);
      if (physical && (!d->baseCurrent() || !d->base->routineLookupComplete(ctx, *physical, procedure)))
        return false;
    }
    // A missing unqualified function can still be a built-in.
    return procedure || !findRoutines(ctx, name, false).empty();
  }
  if (dialectScriptTraits(d->dialect).isDb2 && name.size() == 1) {
    if (!ctx.db2RoutinePath || !d->baseCurrent() ||
        (!procedure && builtinOperator(scriptReferenceDialect(ScriptRefEngine::Db2), name, {}, 0))) return false;
    const auto verified = [&](const std::string &schema) {
      return d->base->routineLookupComplete(ctx, {schema, name.front()}, procedure);
    };
    const auto &path = *ctx.db2RoutinePath;
    return verified("SYSIBM") && std::all_of(path.begin(), path.end(), [&](const auto &schema) {
      return schema == "SYSIBM" || verified(schema);
    });
  }
  if (ctx.olapCatalogs && ((ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1) ||
      d->olapRefreshed(ctx, name, Impl::OlapEvidence::Routines))) return false;
  if (dialectScriptTraits(d->dialect).isH2 && d->h2SchemaState(d->key(ctx, name)) != State::Unknown)
    return true;
  if (!findRoutines(ctx, name, procedure).empty())
    return true;
  if (dialectScriptTraits(d->dialect).isSqlServer) {
    const auto key = d->key(ctx, name);
    for (const auto &entry : d->routines)
      if (entry.dropped && entry.procedure == procedure && entry.database == key.database &&
          entry.schema == key.schema && relationNameEquals(entry.name, key.name)) return true;
  }
  if (dialectScriptTraits(d->dialect).isOracle && !name.empty() && name.size() <= 3) {
    const auto schema = name.size() == 2 ? name.front() : ctx.schema;
    if (name.size() <= 2 && d->oracleSignatureStale(ctx.database, schema, {}, name.back(), procedure))
      return false;
    const auto owner = name.size() == 3 ? name.front() : ctx.schema;
    if (name.size() >= 2 &&
        d->oracleSignatureStale(ctx.database, owner, name[name.size() - 2], name.back(), procedure))
      return false;
  }
  if ((dialectScriptTraits(d->dialect).isOracle || ctx.edbCompatibility) && name.size() == 3 &&
      d->packages.count(d->packageKey(ctx.database, name[0], name[1])))
    return true;
  if (!d->pgSchemaOrigins.empty() && !name.empty()) {
    const auto physical = d->postgresPhysicalName(d->key(ctx, name), name);
    return !physical || (d->baseCurrent() && d->base->routineLookupComplete(ctx, *physical, procedure));
  }
  return d->baseCurrent() &&
         d->base->routineLookupComplete(ctx, name, procedure);
}
std::vector<RoutineDefinition>
ScriptContext::listRoutines(const NameResolutionContext &ctx, bool procedure,
                            std::size_t limit) const {
  return matchingRoutines(ctx,procedure,limit,{});
}
std::vector<RoutineDefinition>
ScriptContext::matchingRoutines(const NameResolutionContext &ctx,bool procedure,std::size_t limit,
                                const RoutineNameFilter &accept) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (!limit) return {};
  const auto replacements = d->postgresReplacements(procedure);
  const auto moves = d->postgresSchemaMoves(ctx.database);
  std::map<Key, const RoutineDefinition *> latest;
  if (dialectScriptTraits(d->dialect).isSqlServer)
    for (const auto &routine : d->routines)
      if (routine.procedure == procedure)
        latest[d->key(ctx, {routine.database, routine.schema, routine.name})] = &routine;
  std::vector<RoutineDefinition> out;
  if (!procedure) {
    const auto database = fold(ctx.database.empty() ? "memory" : ctx.database);
    for (const auto &[identity, macro] : d->duckDbMacros) {
      if (out.size() >= limit) break;
      const auto &key = identity.first;
      if (!macro || (key.database != database && key.database != "temp") ||
          (accept && !accept(database, macro->schema, {}, macro->name))) continue;
      out.push_back(*macro);
      out.back().database = ctx.database;
    }
  }
  const auto append = [&](const auto &routines) {
    for (const auto &routine : routines) {
      if (out.size() >= limit) break;
      if (routine.procedure == procedure && relationNameEquals(routine.database, ctx.database) &&
          (!accept || accept(routine.database, routine.schema, routine.packageName, routine.name)))
        out.push_back(routine);
    }
  };
  for (std::size_t index = 0; index < d->routines.size() && out.size() < limit; ++index) {
    const auto &routine = d->routines[index];
    const auto schema = d->postgresRoutineSchema(index);
    if (routine.dropped || (!latest.empty() && routine.procedure == procedure &&
        latest.at(d->key(ctx, {routine.database, routine.schema, routine.name})) != &routine)) continue;
    if (schema && routine.procedure == procedure && relationNameEquals(routine.database, ctx.database) &&
        !replacements.hides(routine, *schema, index + 1) &&
        (!accept || accept(routine.database, std::string(*schema), routine.packageName, routine.name))) {
      out.push_back(routine);
      if (out.back().schema != *schema) out.back().schema = *schema;
    }
  }
  for (const auto &package : d->packages) {
    if (out.size() >= limit) break;
    if (!d->staleOracleSignatures.count({package.first, OracleRoutineObject::Package}))
      append(package.second.routines);
  }
  if (out.size() < limit && d->baseCurrent()) {
    const auto visible = [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
      const auto exposed = d->pgSchemaOrigins.empty() ? &schema
          : d->postgresVisibleSchema(moves, database, schema);
      if (dialectScriptTraits(d->dialect).isH2 && d->h2SchemaState(d->key(ctx, {database, schema, name})) != State::Unknown)
        return false;
      if (!latest.empty() && latest.count(d->key(ctx, {database, schema, name}))) return false;
      return exposed && (package.empty() || !d->packages.count(d->packageKey(database, *exposed, package))) &&
             !d->oracleSignatureStale(database, schema, package, name, procedure) &&
             (!accept || accept(database, *exposed, package, name));
    };
    // A name-only filter cannot distinguish overloads. Allow one extra
    // inherited descriptor per replaced signature, then filter by identity
    // before charging the visible completion budget.
    const auto remaining = limit - out.size();
    const auto extra = std::min(replacements.count, std::numeric_limits<std::size_t>::max() - remaining);
    auto cached = d->base->matchingRoutines(ctx, procedure, remaining + extra, visible);
    if (extra) {
      cached.erase(std::remove_if(cached.begin(), cached.end(), [&](const auto &item) {
        const auto schema = d->postgresVisibleSchema(moves, item.database, item.schema);
        return !schema || replacements.hides(item, *schema);
      }), cached.end());
    }
    appendInherited(out, std::move(cached), moves, limit);
  }
  return out;
}
std::optional<Diagnostic>
ScriptContext::declareRoutine(const std::vector<std::string> &name,
                              RoutineDefinition definition,
                              SourceRange origin, bool ifNotExists) {
  return declareRoutineImpl(name, std::move(definition), origin, ifNotExists, false);
}
std::optional<Diagnostic>
ScriptContext::declareRoutineImpl(const std::vector<std::string> &name, RoutineDefinition definition,
                                  SourceRange origin, bool ifNotExists, bool replaceFunction) {
  if(definition.kind==RoutineKind::Unknown)
    definition.kind=definition.procedure?RoutineKind::Procedure:RoutineKind::Scalar;
  if (name.empty() || name.size() > 3) {
    invalidate();
    return {};
  }
  auto target = name;
  if (dialectScriptTraits(d->dialect).isPostgres && name.size() == 1 &&
      (d->pgEffectivePath.entries || d->pgEffectivePath.unknown || d->pgEffectivePrincipalUnknown)) {
    // CREATE uses the current creation namespace, not the editor's original
    // owner or the first implicit lookup namespace (pg_catalog).
    const auto current = namesAtStatement(d->names);
    if (current.schema.empty()) return {};
    target.insert(target.begin(), current.schema);
  }
  if (ifNotExists) {
    // A guarded declaration may leave an existing signature unchanged.
    if (!findRoutines(d->names, target, definition.procedure).empty() ||
        !routineLookupComplete(d->names, target, definition.procedure))
      return {};
  }
  auto key = d->key(d->names, target);
  definition.database = key.database;
  definition.schema = key.schema;
  definition.name = name.back();
  return d->recordRoutine(std::move(definition), false, origin, replaceFunction);
}
std::optional<Diagnostic> ScriptContext::observe(const RoutineCompilation &routine) {
  if (d->babelfishEstimatedPlan) return {};
  const auto &ast = routine.ast;
  if (ast.oraclePackageBody || ast.mysqlEvent || ast.mySqlTrigger || ast.damengTrigger ||
      ast.sqlServerTrigger || (ast.firebirdModule && ast.firebirdModule->trigger)) {
    if ((ast.oraclePackageBody && !ast.edbSpl) || ast.damengTrigger)
      d->oracleTransaction = Impl::OracleTransaction::Current;
    return {};
  }
  if (!ast.anonymousBlock) {
    auto signature = routineSignature(ast);
    if (ast.sqlServerInlineTable) signature.tableResult = routine.model.sqlServerInlineResult;
    const bool replace = ast.action == RoutineDefinitionAction::CreateOrReplace;
    const bool replaceFunction = replace && ast.function && postgresRoutineIdentities(ast.dialect, ast.extension);
    auto result = declareRoutineImpl(ast.name, std::move(signature), ast.origin,
                                     ast.ifNotExists && !replace, replaceFunction);
    if (!result && dialectScriptTraits(d->dialect).isOracle)
      d->oracleTransaction = Impl::OracleTransaction::Current;
    return result;
  }
  // An anonymous block executes now. A routine definition only declares a name.
  for (const auto &node : routine.model.nodes) {
    if (node.syntax.dynamicSqlArguments || node.syntax.oracleDynamicSql || node.syntax.firebirdDynamicSql ||
        std::any_of(node.code.queries.begin(), node.code.queries.end(),
                    [](const auto &query) {
                      return query.kind == StatementKind::Call ||
                          (query.firebirdSession && std::holds_alternative<FirebirdSessionReset>(query.firebirdSession->action));
                    })) {
      invalidate();
      return {};
    }
    for (const auto &query : node.code.queries) {
      if (!query.firebirdSession) continue;
      // Runtime control flow can select a different setting.
      if (std::holds_alternative<FirebirdTimeZoneSetting>(query.firebirdSession->action))
        d->names.firebirdTimeZone.reset();
      else
        d->names.firebirdDecFloat = {};
    }
  }
  return {};
}

const SqlType *ScriptContext::ydbParameterType(std::string_view name) const {
  const auto found = d->ydbParameters.find(name);
  if (found != d->ydbParameters.end()) return &found->second;
  const auto *parent = dynamic_cast<const ScriptContext *>(d->base);
  return parent ? parent->ydbParameterType(name) : nullptr;
}

} // namespace quesail::sql::compiler
