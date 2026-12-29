// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_context_observe_internal.hpp"

namespace quesail::sql::compiler::script_context_detail {

ObserveStepResult observeSessionStatement(
    const ModelProgram &program, QueryId id, const ModelStatement &q,
    ObserveSessionsHost &host) {
  auto &self = host.context;
  const auto done = [](std::optional<Diagnostic> diag = {}) {
    return ObserveStepResult::done(std::move(diag));
  };
  if (dialectScriptTraits(host.dialect).isInformix) {
    using Scope = InformixDatabaseScope;
    const auto transition = [&](Scope scope, const std::string &database) {
      host.names.informixDatabaseScope = scope;
      host.names.database = canonicalIdentifier(scriptReferenceDialect(ScriptRefEngine::Informix), database, false);
      host.clearCursors();
      host.cursorNamespaceComplete = true;
    };
    if (q.ext().informixDatabaseSession) {
      const auto &session = *q.ext().informixDatabaseSession;
      if (host.inTransaction())
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin,
                               "end the active transaction before changing the Informix database"});
      if (session.close && q.context.informixDatabaseScope == Scope::Closed)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin, "no Informix database is open"});
      transition(session.close ? Scope::Closed : session.server.empty() ? Scope::Local : Scope::Remote,
                 session.database);
      return done();
    }
    if (q.ddl && q.ddl->object == ObjectKind::Database && q.ddl->name.size() == 1) {
      const auto &database = q.ddl->name.front();
      if (host.inTransaction())
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                               "end the active transaction before changing Informix databases"});
      if (q.kind == StatementKind::Create) {
        transition(Scope::Local, database);
        return done();
      }
      if (q.kind == StatementKind::Drop) {
        if (q.context.informixDatabaseScope != Scope::Remote &&
            canonicalIdentifier(scriptReferenceDialect(ScriptRefEngine::Informix), q.context.database, false) == database)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                                 "close the current Informix database before dropping it"});
        for (auto &[name, relation] : host.relations)
          if (name.database == database) relation = {State::Absent, {}};
        return done();
      }
    }
    if (q.context.informixDatabaseScope == Scope::Closed)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "no Informix database is open"});
    if (q.context.informixDatabaseScope == Scope::Remote && !q.transaction) return done();
  }
  if (q.ext().mysqlNdbDisk) {
    if (!host.mysqlNdbDisk) {
      const auto *previous = host.visibleNdbDisk();
      host.mysqlNdbDisk = std::make_unique<MySqlNdbDiskCatalog>(previous);
    }
    const auto error = host.mysqlNdbDisk->observe(q);
    if (!error && host.inTransaction()) host.finish();
    return done(error);
  }
  if (q.ddl && q.ddl->mysqlNdbStorage && q.ddl->mysqlNdbStorage->tablespace &&
      (q.ddl->engine.empty() || mysqlNdbEngine(q.ddl->engine))) {
    const auto &storage = *q.ddl->mysqlNdbStorage;
    if (const auto *disk = host.visibleNdbDisk(); disk && disk->isTablespace(*storage.tablespace) == false)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, storage.tablespaceOrigin,
                             "NDB tablespace does not exist: " + *storage.tablespace});
  }
  if ((dialectScriptTraits(host.dialect).isH2 || dialectScriptTraits(host.dialect).isSnowflake) && host.inTransaction() &&
      q.transactionEffect == TransactionEffect::ImplicitCommit)
    host.finish();
  if (q.ext().h2SetMode) {
    host.h2Mode = q.ext().h2SetMode->extension;
    return done();
  }
  if (program.sourceExtension == SqlExtension::Babelfish) {
    if (q.ext().sqlServerSet)
      if (const auto estimated = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::BabelfishShowplanAll)) {
        host.babelfishEstimatedPlan = *estimated;
        return done();
      }
    if (host.babelfishEstimatedPlan) return done();
    if (q.ext().sqlServerExecute && q.ext().sqlServerExecute->babelfishRowversion) {
      host.babelfishPendingRowversion = q.ext().sqlServerExecute->babelfishRowversion->mode;
      return done();
    }
  }
  if (const auto *maintenance = q.ext<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>()) {
    if (host.inTransaction())
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, maintenance->origin,
                             "Netezza maintenance must run outside a transaction"});
    return done();
  }
  if (q.ext().sqlAnywhereVariable) return done(host.observeSqlAnywhereVariable(program, q));
  if (q.ext().sqlAnywhereSetting) {
    const auto &setting = *q.ext().sqlAnywhereSetting;
    switch (setting.kind) {
      case SqlAnywhereOptionKind::QuotedIdentifier:
        host.sqlAnywhereQuotedIdentifier = setting.value ? std::optional<bool>{asciiUpper(*setting.value) == "ON"} : std::nullopt;
        break;
      case SqlAnywhereOptionKind::ReservedKeywords:
        host.sqlAnywhereLimitKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
      case SqlAnywhereOptionKind::NonKeywords:
        host.sqlAnywhereLimitNonKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
    }
    return done();
  }
  if (dialectScriptTraits(host.dialect).isYdb && !q.ext().ydbDeclaration &&
      q.kind != StatementKind::Pragma && q.kind != StatementKind::UseSchema)
    host.ydbDeclarationsOpen = false;
  if (q.ext().ydbDeclaration) {
    const auto &declaration = *q.ext().ydbDeclaration;
    if (!host.ydbDeclarationsOpen)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.origin,
                             "YDB DECLARE belongs before query and DDL statements"});
    if (self.ydbParameterType(declaration.name)) return done();
    auto resolved = resolveDeclaredType(declaration.type, program.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty())
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin, std::move(resolved.error)});
    if (resolved.type.family == TypeFamily::Unknown) {
      const auto &name = resolved.type.opaqueName;
      const auto kind = name.size() == 1 ? asciiUpper(name.front()) : std::string{};
      if (kind != "JSON" && kind != "JSONDOCUMENT" && kind != "YSON" &&
          kind != "UUID" && kind != "DYNUMBER" && kind != "VOID" && kind != "NULL")
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin,
                               "unknown or unsupported YDB parameter type"});
    }
    resolved.type.nullability = declaration.optional ? Nullability::Nullable : Nullability::NotNull;
    host.ydbParameters.emplace(declaration.name, std::move(resolved.type));
    return done();
  }
  if (dialectScriptTraits(host.dialect).isIoTDbTree)
    return done(host.observeIoTDbTree(program, q));
  if (q.ext().sqlServerSet) {
    if (const auto value = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::QuotedIdentifier)) {
      if (program.sourceExtension == SqlExtension::Babelfish) host.babelfishPendingQuotedIdentifier = value;
      else host.sqlServerQuotedIdentifier = value;
    }
    if (const auto value = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::AnsiNulls))
      host.sqlServerAnsiNulls = value;
    return done();
  }
  if (q.ext().postgresNotification) {
    const auto &channel = q.ext().postgresNotification->channel;
    if (channel && channel->size() <= 1024 && host.postgresNotificationChannels.size() < 512)
      host.postgresNotificationChannels.insert(*channel);
    return done();
  }
  const auto rememberUserVariable = [&](const std::string &spelling) {
    if (host.mysqlUserVariables.size() >= mySqlTrackedUserVariables || spelling.size() > mySqlTrackedVariableBytes) return;
    const auto name = mySqlUserVariableName(spelling);
    if (!name.empty()) host.mysqlUserVariables.try_emplace(asciiUpper(name), spelling);
  };
  if (q.ext().mysqlExpressionWrites && (!q.ext().mysqlExplain || q.ext().mysqlExplain->analyze))
    for (const auto &write : *q.ext().mysqlExpressionWrites) {
      if (host.mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      rememberUserVariable(write.userVariable);
    }
  if (const auto &targets = q.ext().mysqlSetTargets) {
    for (const auto &target : *targets) {
      if (host.mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.kind == MySqlSetTargetKind::UserVariable && target.name.size() == 1)
        rememberUserVariable(target.name.front());
    }
    return done();
  }
  if (const auto &load = q.ext().mysqlLoadData) {
    if (load->inputFields)
      for (const auto &field : *load->inputFields) {
        if (host.mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
        rememberUserVariable(field.userVariable);
      }
    return done();
  }
  if (const auto &into = q.ext().mysqlSelectInto) {
    for (const auto &target : into->targets) {
      if (host.mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.userVariable) rememberUserVariable(target.name);
    }
    return done();
  }
  if (const auto &setting = q.ext().postgresSearchPath) {
    const bool local = setting->action == PgSearchPathAction::SetLocal;
    if (setting->action == PgSearchPathAction::Show || (local && !host.inTransaction())) return done();
    const bool useDefault = setting->useDefault || setting->action == PgSearchPathAction::Reset;
    host.setPgSearchPath(local,
        useDefault ? std::shared_ptr<const std::vector<PgSearchPathEntry>>{} :
        std::shared_ptr<const std::vector<PgSearchPathEntry>>(setting, &setting->schemas),
        useDefault);
    return done();
  }
  if (const auto &setting = q.ext().postgresRuntimeSetting) {
    if (const auto &policy = setting->crateObjectKeyPolicy) {
      // CrateDB accepts SET LOCAL without changing this session option.
      if (setting->action == PgSettingAction::Set)
        host.crateObjectKeyOverride = policy->errorOnUnknownKey;
      return done();
    }
    if (setting->system) {
      if (host.inTransaction())
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, setting->system->origin,
                               "ALTER SYSTEM cannot run inside a PostgreSQL transaction block"});
      return done(); // Persisted settings do not replace explicit session settings.
    }
    const bool local = setting->action == PgSettingAction::SetLocal;
    if (setting->action == PgSettingAction::Show || (local && !host.inTransaction())) return done();
    if (setting->action == PgSettingAction::Reset && setting->form == PgSettingForm::All) {
      host.setPgSearchPath(false, {}, true);
      host.pgSessionRoutinePolicy = host.pgEffectiveRoutinePolicy = host.pgDefaultRoutinePolicy;
      host.ivorySessionMode = host.ivoryEffectiveMode = host.ivoryDefaultMode;
      host.edbSession = host.edbEffective = host.edbDefaults;
      host.redshiftSession = host.redshiftEffective = host.redshiftDefaults;
      host.polarSessionSkipPartitionValidation.reset();
      host.polarEffectiveSkipPartitionValidation.reset();
    }
    if (const auto &policy = setting->routineNamePolicy) {
      host.pgEffectiveRoutinePolicy = policy->value.value_or(host.pgDefaultRoutinePolicy);
      if (!local) host.pgSessionRoutinePolicy = host.pgEffectiveRoutinePolicy;
    }
    if (setting->ivoryCompatibility && setting->ivoryCompatibility->valid) {
      host.ivoryEffectiveMode = setting->ivoryCompatibility->value.value_or(host.ivoryDefaultMode);
      if (!local) host.ivorySessionMode = host.ivoryEffectiveMode;
    }
    if (setting->edbAssignment && host.edbEffective) {
      const auto &assignment = *setting->edbAssignment;
      const auto enabled = assignment.enabled.value_or(host.edbDefaults->value(assignment.setting));
      host.edbEffective->value(assignment.setting) = enabled;
      if (!local) host.edbSession->value(assignment.setting) = enabled;
    }
    if (setting->redshiftAssignment) {
      const auto &assignment = *setting->redshiftAssignment;
      if (!host.redshiftDefaults) host.redshiftDefaults = q.context.redshiftSuperSettings.value_or(RedshiftSuperSettings{});
      if (!host.redshiftEffective) host.redshiftEffective = host.redshiftSession = host.redshiftDefaults;
      const bool enabled = assignment.enabled.value_or(host.redshiftDefaults->value(assignment.option));
      host.redshiftEffective->value(assignment.option) = enabled;
      if (!local) host.redshiftSession->value(assignment.option) = enabled;
    }
    if (const auto &policy = setting->polarPartitionValidation) {
      host.polarEffectiveSkipPartitionValidation = policy->skip;
      if (!local) host.polarSessionSkipPartitionValidation = policy->skip;
    }
    if (setting->parameter.size() == 1) {
      const auto parameter = asciiUpper(setting->parameter.front());
      if (parameter == "ROLE" || parameter == "SESSION_AUTHORIZATION") {
        host.pgEffectivePrincipalUnknown = true;
        if (!local) host.pgSessionPrincipalUnknown = true;
      }
    }
    return done();
  }
  if (q.ext().damengIdentityInsert) {
    auto setting = *q.ext().damengIdentityInsert;
    if (!setting.enabled) setting.table.clear();
    else if (setting.table.size() == 1) {
      const auto known = self.findTable(q.context, setting.table);
      const auto &schema = known && !known->schema.empty() ? known->schema : q.context.schema;
      if (!schema.empty()) setting.table.insert(setting.table.begin(), schema);
    }
    host.names.damengIdentityInsert =
        std::make_shared<const BasicDamengIdentityInsert<std::vector<std::string>>>(std::move(setting));
    return done();
  }
  if (q.ext().db2SetPath) return done(observeDb2Path(host.names, *q.ext().db2SetPath));
  if (const auto *compat = q.ext<SynapseCompatibility>()) {
    host.synapseMultiColumnDistribution = compat->level >= 50;
    return done();
  }
  if (dialectScriptTraits(host.dialect).isPinot) {
    if (q.kind == StatementKind::PinotSetOption) {
      auto pending = host.names.pinotRequestOptions ? *host.names.pinotRequestOptions : PinotQueryOptions{};
      const auto &option = q.ext<PinotQueryOptions>()->front();
      const auto key = asciiUpper(option.name);
      const auto match = std::find_if(pending.begin(), pending.end(), [&](const auto &previous) {
        return asciiUpper(previous.name) == key;
      });
      if (match == pending.end()) pending.push_back(option);
      else *match = option;
      host.names.pinotRequestOptions = std::make_shared<const PinotQueryOptions>(std::move(pending));
      return done();
    }
    self.endPinotRequest();
    if (q.ddl && q.ddl->pinotTable) return done(host.observePinotTable(q));
  }
  if (q.ext().drillCommand) {
    const auto &command = *q.ext().drillCommand;
    if (command.kind == DrillCommandKind::Use) {
      host.drillPlugin = command.workspace.front();
      host.selectedSchema = command.workspace.size() == 2 ? command.workspace.back() : std::string{};
    } else if (command.quoting) {
      host.setDrillQuoting(*command.quoting);
    }
    return done();
  }
  if (program.sourceExtension == SqlExtension::Vitess) {
    if (q.transaction) {
      const auto &control = *q.transaction;
      if (control.action == TransactionAction::Begin) host.vitessInTransaction = true;
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        host.vitessInTransaction = control.chain == TransactionEndOption::Yes;
      if (control.release == TransactionEndOption::Yes) self.invalidate();
      return done();
    }
    if (q.transactionEffect == TransactionEffect::ImplicitCommit) host.vitessInTransaction = false;
  }
  if (q.context.vitessTarget &&
      (q.kind == StatementKind::Insert || q.kind == StatementKind::Update || q.kind == StatementKind::Delete)) {
    const auto tablet = q.context.vitessTarget->tablet;
    if (tablet != VitessTablet::Default && tablet != VitessTablet::Unknown && tablet != VitessTablet::Primary)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Vitess writes require a primary tablet route"});
  }
  if (q.ext().vitessTarget) {
    const auto &route = *q.ext().vitessTarget;
    if (host.vitessInTransaction && (route.tabletCell ||
        (route.tablet != VitessTablet::Default && route.tablet != VitessTablet::Primary)))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, route.origin,
                             "Vitess cannot change to a specific tablet or non-primary route in an active transaction"});
    host.vitessTarget = q.ext().vitessTarget;
    return done();
  }
  if (host.vitessVSchema) {
    if (q.ext().vitessSequence) return done(host.vitessVSchema->checkSequence(q));
    if (q.ext().vitessExplain && q.source) {
      const auto &explained = program.at(q.source - 1);
      if (explained.ext().vitessSequence) return done(host.vitessVSchema->checkSequence(explained));
    }
  }
  if (q.ext().vitessVSchema) {
    if (!host.vitessVSchema) host.vitessVSchema = std::make_unique<VitessScriptVSchema>();
    return done(host.vitessVSchema->observe(q, self));
  }
  if (q.ext().dorisIndexPolicy || q.kind == StatementKind::DorisCreateIndexPolicy ||
      q.kind == StatementKind::DorisDropIndexPolicy)
    return done(host.observeDorisPolicy(q, program.sourceExtension));
  if (q.kind == StatementKind::DorisBuildIndex || q.kind == StatementKind::DorisCancelBuildIndex ||
      q.ext().dorisIndexBuild) {
    if (!dialectScriptTraits(host.dialect).isMySql || !q.ext().dorisIndexBuild ||
        !q.ext().dorisIndexBuild->validFor(q.kind, program.sourceExtension))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的索引构建任务"});
    // Neither backfilling nor cancelling a job changes the index definition.
    return done();
  }
  if (q.kind == StatementKind::OlapMetadataRefresh || q.ext().olapRefresh) {
    if (!dialectScriptTraits(host.dialect).isMySql || q.kind != StatementKind::OlapMetadataRefresh ||
        !q.ext().olapRefresh || !q.ext().olapRefresh->validFor(program.sourceExtension))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的外部元数据刷新语句"});
    const auto &refresh = *q.ext().olapRefresh;
    if (host.olapRefreshOverflow || !refresh.partitions.empty()) return done();
    Key scope;
    if (refresh.kind == OlapRefreshKind::Catalog) {
      scope.database = host.canonical(refresh.target.front());
    } else {
      auto parts = refresh.target;
      if (refresh.kind == OlapRefreshKind::Database) parts.emplace_back();
      scope = host.olapRefreshKey(q.context, parts);
    }
    const bool columns = refresh.invalidCache.value_or(true);
    if (auto prior = host.olapRefreshes.find(scope); prior != host.olapRefreshes.end()) {
      // A later inventory-only refresh cannot restore a prior snapshot.
      prior->second |= columns;
      return done();
    }
    const auto bytes = scope.database.size() + scope.schema.size() + scope.name.size();
    if (host.olapRefreshes.size() >= 1024 || bytes > 256 * 1024 - host.olapRefreshBytes) {
      // Prefer incomplete offline diagnostics to rejecting a valid long script.
      host.olapRefreshOverflow = true;
      host.olapRefreshes.clear();
      return done();
    }
    host.olapRefreshes.emplace(std::move(scope), columns);
    host.olapRefreshBytes += bytes;
    return done();
  }
  if (q.ext().olapNamespace) {
    const auto &command = *q.ext().olapNamespace;
    const auto &prior = q.context;
    const bool doris = isDorisGrammar(program.sourceExtension);
    if (!isOlapExtension(program.sourceExtension) || !dialectScriptTraits(host.dialect).isMySql ||
        (command.kind == OlapNamespaceKind::UseDatabase) != bool(q.useSchema) ||
        (!command.catalog && !q.useSchema))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的目录或数据库切换语句"});
    if (doris && command.catalog && prior.separateMySqlSchema && !prior.database.empty() &&
        !prior.schema.empty()) {
      auto previous = host.dorisDatabases.find(prior.database);
      const bool fresh = previous == host.dorisDatabases.end();
      const auto size = host.dorisDatabaseBytes + prior.schema.size() + (fresh ? prior.database.size() : 0)
                        - (fresh ? 0 : previous->second.size());
      if (size > 256 * 1024 || (fresh && host.dorisDatabases.size() >= 1024))
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "脚本中记录的目录和数据库名称超过限制"});
      host.dorisDatabases.insert_or_assign(prior.database, prior.schema);
      host.dorisDatabaseBytes = size;
    }
    // StarRocks clears the database on a catalog switch. Never substitute
    // the editor's original database for an unknown server-side default.
    host.selectedSchema = q.useSchema.value_or(std::string{});
    if (command.catalog) host.olapCatalog = command.catalog;
    else if (prior.separateMySqlSchema) host.olapCatalog = prior.database;
    if (doris && command.catalog && !q.useSchema) {
      if (const auto found = host.findDorisDatabase(*command.catalog))
        host.selectedSchema = *found;
    }
    return done();
  }
  if (q.useSchema) {
    if (dialectScriptTraits(host.dialect).isH2 && host.h2SchemaState(host.key(q.context, {*q.useSchema, ""})) == State::Absent)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was dropped earlier: " + *q.useSchema});
    if (dialectScriptTraits(host.dialect).isCassandra && host.cqlKeyspaceState(*q.useSchema) == State::Absent)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                             "CQL keyspace was dropped earlier in this script: " + *q.useSchema});
    // In T-SQL USE selects a database, not a schema. GO only ends the
    // batch, so preserve the database and the configured schema separately.
    if (dialectScriptTraits(host.dialect).isSqlServer) host.sqlServerDatabase = *q.useSchema;
    else host.selectedSchema = *q.useSchema;
    return done();
  }
  if (q.kind == StatementKind::UseSchema && dialectScriptTraits(host.dialect).isDerby && !q.arguments.empty()) {
    host.selectedSchema = std::string{};
    return done();
  }
  if (q.ddl && q.ddl->couchbaseNamespace) return done(host.observeCouchbaseNamespace(q));
  if (q.ddl && q.ddl->couchbaseIndex) return done(host.observeCouchbaseIndex(q));
  if (q.ddl && q.ddl->hasExt<CqlKeyspaceSpec>()) return done(host.observeCqlKeyspace(q));
  if (q.ext().trinoSession) {
    const auto &setting = *q.ext().trinoSession;
    if (setting.action == TrinoSessionAction::Use && !setting.name.empty()) {
      if (setting.name.size() == 2) host.trinoCatalog = setting.name.front();
      host.trinoSchema = setting.name.back();
    } else if (setting.action == TrinoSessionAction::SetPath) {
      host.names.trinoRoutinePath = std::make_shared<const std::vector<std::vector<std::string>>>(setting.path);
    } else if (setting.action == TrinoSessionAction::SetRole) {
      host.inherited = false;
    }
    return done();
  }
  if (q.ext().db2zStorage) return done(host.observeDb2zStorage(q));
  if (q.ext().db2SetIsolation) {
    host.names.db2SessionIsolation = q.ext().db2SetIsolation->level;
    return done();
  }
  if (q.ext().db2SetLockTimeout) {
    host.names.db2LockTimeoutSeconds = q.ext().db2SetLockTimeout->seconds;
    return done();
  }
  if (q.ext().firebirdSession) {
    const auto &action = q.ext().firebirdSession->action;
    if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action))
      host.names.firebirdDecFloat.rounding = *rounding;
    else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action))
      host.names.firebirdDecFloat.traps = *traps;
    else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action))
      host.names.firebirdTimeZone = zone->zone ? std::make_shared<const std::string>(*zone->zone) : nullptr;
    else
      self.invalidate(); // The reset rolls back active work, runs attachment triggers, and reloads connection defaults.
    return done();
  }
  if (q.ext().db2Schema) {
    const auto &setting = *q.ext().db2Schema;
    if (setting.kind == Db2SchemaValueKind::Default) {
      host.names.db2iLibraryLookup = program.sourceExtension == SqlExtension::Db2ForISystem;
      host.names.schema = host.names.db2iLibraryLookup ? std::string{} : host.names.db2iDefaultSchema.value_or("");
      host.names.db2SchemaUnknown = !host.names.db2iLibraryLookup && host.names.schema.empty();
      return done();
    }
    host.names.db2iLibraryLookup = false;
    host.names.db2SchemaUnknown = setting.kind == Db2SchemaValueKind::Authorization ||
                                  setting.kind == Db2SchemaValueKind::HostVariable;
    host.names.schema = host.names.db2SchemaUnknown ? std::string{} : setting.value;
    return done();
  }
  const auto initialTiDbRead = host.names.tiDbReadContext;
  if (dialectScriptTraits(host.dialect).isTiDb)
    if (auto issue = observeTiDbSnapshotContext(host.names.tiDbReadContext, program, id)) return done(issue);
  if (dialectScriptTraits(host.dialect).isOracle) {
    // Closing a session's remote connection neither drops its catalog entry
    // nor establishes a different local schema or transaction.
    if (q.ext().oracleCloseLink) return done();
    if (q.ext().oracleSession) {
      for (const auto &setting : *q.ext().oracleSession)
        if (const auto issue = validateOracleSessionSetting(setting))
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, setting.valueOrigin, *issue});
      for (const auto &setting : *q.ext().oracleSession) {
        if (setting.parameter == "CURRENT_SCHEMA") host.oracleSessionSchema = setting.value;
        if (setting.parameter == "GROUP_BY_POSITION_ENABLED")
          host.oracleGroupByPosition = setting.value == "TRUE";
      }
      return done();
    }
    using Tx = OracleTxState;
    const auto action = q.transaction ? std::optional<TransactionAction>(q.transaction->action) : std::nullopt;
    if (action == TransactionAction::OracleSet) {
      if (host.oracleTransaction() != Tx::Current)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                               "SET TRANSACTION must be the first statement of the Oracle transaction"});
      host.setOracleTransaction(q.transaction->access == TransactionAccess::ReadOnly ? Tx::ReadOnly : Tx::Active);
    } else if (action == TransactionAction::Commit || action == TransactionAction::Rollback ||
               q.transactionEffect == TransactionEffect::ImplicitCommit || q.kind == StatementKind::Call ||
               q.transactionEffect == TransactionEffect::Dynamic) {
      host.setOracleTransaction(Tx::Current);
    } else {
      const bool write = q.kind == StatementKind::Insert || q.kind == StatementKind::Update ||
                         q.kind == StatementKind::Delete || q.kind == StatementKind::Merge;
      if (host.oracleTransaction() == Tx::ReadOnly && (write || !q.rowLocks.empty()))
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape,
                               q.rowLocks.empty() ? q.origin : q.rowLocks.front().origin,
                               "Oracle read-only transaction does not allow DML or SELECT FOR UPDATE"});
      // UPDATE, DELETE, MERGE and row locks may affect no rows. A successful
      // INSERT VALUES always starts a transaction, including in an empty table.
      if (q.kind == StatementKind::Insert && q.insertSource == InsertSource::Values)
        host.setOracleTransaction(Tx::Active);
    }
  }
  if (q.ext().tiDbRecovery) {
    using Action = TiDbRecoveryAction;
    const auto &command = *q.ext().tiDbRecovery;
    if (command.action == Action::RecoverJob || command.action == Action::FlashbackDatabase) {
      self.invalidate();
      return done();
    }
    auto name = command.historicalName;
    if (name.empty())
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing TiDB recovery table name"});
    if (command.newName) name.back() = *command.newName;
    const auto key = host.key(q.context, name);
    TableDefinition restored;
    restored.database = key.database;
    restored.schema = key.schema;
    restored.name = name.back();
    restored.complete = restored.arityKnown = false;
    return done(host.put(key, {State::Present, std::move(restored)}, q.origin));
  }
  if (q.ext().cockroachExplain) {
    if (q.ext().cockroachExplain->analyze && q.source) return done(self.observe(program, q.source));
    return done();
  }
  if (q.ext().trinoExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &inner = program.queries[q.source - 1];
      if (inner.prepared && q.ext().trinoExplain->analyze &&
          (inner.prepared->action == PreparedAction::Execute || inner.prepared->action == PreparedAction::ExecuteImmediate))
        return done(self.observe(program, q.source));
      if (inner.prepared && inner.prepared->action == PreparedAction::Execute) {
        const auto known = host.findPrepared(inner.prepared->name);
        return done(checkPreparedCall(inner, known && known->allocated,
            known.has_value(), known ? known->parameters : std::nullopt));
      }
    }
    return done();
  }
  if (q.ext().postgresExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &statement = program.queries[q.source - 1];
      if (statement.prepared && statement.prepared->action == PreparedAction::Execute) {
        if (!q.ext().postgresExplain->analyze()) {
          const auto known = host.findPrepared(statement.prepared->name);
          return done(checkPreparedCall(statement, known && known->allocated,
              known.has_value() || host.preparedNamespaceComplete,
              known ? known->parameters : std::nullopt));
        }
        return done(self.observe(program, q.source));
      }
      if (q.ext().postgresExplain->analyze() && (statement.kind == StatementKind::Create || statement.ext().currentOf))
        return done(self.observe(program, q.source));
    }
    return done();
  }
  if (q.ext().currentOf && !q.ext().currentOf->localSymbol && dialectScriptTraits(host.dialect).isPostgres) {
    const auto &reference = *q.ext().currentOf;
    const auto cursor = host.findCursor(reference.name);
    if (cursor ? !cursor->open : host.cursorNamespaceComplete)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                             "cursor is closed or undeclared: " + reference.name});
  }
  if (q.ext().sqlServerScalarDeclarations) {
    auto active = host.names;
    active.sqlServerScalarCaseSensitive = q.context.sqlServerScalarCaseSensitive;
    auto variables = active.sqlServerScalars ? std::make_shared<std::vector<SqlServerLocalScalar>>(*active.sqlServerScalars)
                                             : std::make_shared<std::vector<SqlServerLocalScalar>>();
    active.sqlServerScalars = variables;
    for (const auto &declaration : *q.ext().sqlServerScalarDeclarations) {
      const auto &name = declaration.binding.variable;
      if (variables->size() >= 1024)
        return done(Diagnostic{DiagnosticCode::ResourceLimit, name.origin, "SQL Server scalar variable count exceeded"});
      if (sqlServerScalarIndex(active, name.name) || sqlServerLocalTable(active, name.name) ||
          host.sqlServerCursors.count({false, fold(name.name)}))
        return done(Diagnostic{DiagnosticCode::DuplicateAlias, name.origin,
                               "SQL Server variable is already declared in this batch: " + name.name});
      if (const auto &type = declaration.tableType) {
        if (auto issue = declareSqlServerLocalTable(active, {type, name.origin, type, false, name.name}))
          return done(issue);
      } else {
        variables->push_back(declaration.binding);
      }
    }
    host.names.sqlServerTables = std::move(active.sqlServerTables);
    host.names.sqlServerScalars = std::move(variables);
    return done();
  }
  if (q.kind == StatementKind::DeclareTableVariable) {
    if (q.ddl && !q.ddl->name.empty() && sqlServerScalarIndex(q.context, q.ddl->name.front()))
      return done(Diagnostic{DiagnosticCode::DuplicateAlias, q.origin,
                             "SQL Server variable is already declared in this batch: " + q.ddl->name.front()});
    return done(declareSqlServerLocalTable(host.names, q));
  }
  if (q.ext().sqlServerCursor) {
    const auto &cursor = *q.ext().sqlServerCursor;
    using Action = SqlServerCursorAction;
    const auto spelling = fold(cursor.name);
    if (cursor.action == Action::Declare || cursor.action == Action::DeclareVariable ||
        cursor.action == Action::Assign) {
      const bool variable = cursor.reference == CursorReferenceKind::Variable;
      if (cursor.action == Action::DeclareVariable && sqlServerScalarIndex(q.context, cursor.name))
        return done(Diagnostic{DiagnosticCode::DuplicateAlias, cursor.nameOrigin,
                               "SQL Server variable is already declared in this batch: " + cursor.name});
      const bool global = !variable && cursor.scope == SqlServerCursorScope::Global;
      if (host.sqlServerCursors.size() < 1024 || host.sqlServerCursors.count({global, spelling}))
        host.sqlServerCursors[{global, spelling}] = cursor.name;
    } else if (cursor.action == Action::Deallocate) {
      const bool global = cursor.reference == CursorReferenceKind::Global;
      if (!host.sqlServerCursors.erase({global, spelling}) &&
          cursor.reference == CursorReferenceKind::Named)
        host.sqlServerCursors.erase({true, spelling});
    }
    return done();
  }
  if (q.ext().mysqlHandler) {
    const auto &command = *q.ext().mysqlHandler;
    const auto &alias = command.alias ? *command.alias : command.name.back();
    const auto key = host.canonical(alias);
    const auto active = self.mysqlHandler(alias);
    if (command.action == MySqlHandlerAction::Read || command.action == MySqlHandlerAction::Close) {
      if (active && !active->open)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigin,
                               "HANDLER was closed earlier in this script: " + alias});
      if (command.action == MySqlHandlerAction::Read) return done();
    } else if (active && active->open) {
      return done(Diagnostic{DiagnosticCode::DuplicateAlias, command.nameOrigin,
                             "HANDLER already has an open table or alias: " + alias});
    }
    if (alias.size() > 1024 || (!host.mysqlHandlers.count(key) && host.mysqlHandlers.size() >= 1024))
      return done(Diagnostic{DiagnosticCode::ResourceLimit, command.nameOrigin, "HANDLER context limit exceeded"});
    if (command.action == MySqlHandlerAction::Close) {
      host.mysqlHandlers[key] = {alias, {}, false};
    } else {
      auto name = command.name;
      if (name.size() == 1 && !q.context.database.empty()) name.insert(name.begin(), q.context.database);
      host.mysqlHandlers[key] = {alias, std::move(name), true};
    }
    return done();
  }
  if (q.ext().postgresCursor) {
    const auto &command = *q.ext().postgresCursor;
    using Action = PgCursorAction;
    if (command.action == Action::Close && command.all) {
      host.clearCursors();
      host.cursorNamespaceComplete = true;
      return done();
    }
    const auto known = host.findCursor(command.name);
    const bool used = known.has_value();
    const bool open = used && known->open;
    if (command.action == Action::Declare || command.action == Action::Close) {
      if (command.name.empty() || command.name.size() > 4096 ||
          (!used && host.cursorCount() >= 1024))
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "cursor declaration context limit exceeded"});
    }
    if (command.action == Action::Declare) {
      if (open)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is already declared: " + command.name});
      host.setCursor(command.name, {++host.cursorGeneration, true, command.hold == true, command.scroll});
      return done();
    }
    if (!open && (used || host.cursorNamespaceComplete))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is closed or undeclared: " + command.name});
    if (command.action == Action::Close) {
      auto closed = known.value_or(CursorEntry{});
      closed.open = false;
      host.setCursor(command.name, closed);
    } else if (open && known->scroll == PgCursorScroll::No) {
      const auto direction = command.direction;
      const bool movesBackwards = direction == PgCursorDirection::Prior ||
          (direction == PgCursorDirection::Backward && (!command.count || *command.count > 0)) ||
          ((direction == PgCursorDirection::Forward || direction == PgCursorDirection::Relative) &&
           command.count && *command.count < 0);
      if (movesBackwards)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor was declared NO SCROLL: " + command.name});
    }
    return done();
  }
  if (host.inTransaction() && q.ext().postgresReindex && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                           "this PostgreSQL REINDEX form must run outside the active script transaction"});
  if (host.inTransaction() && q.kind == StatementKind::Drop && q.ddl &&
      q.ddl->postgresIndexConcurrently && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                           "PostgreSQL DROP INDEX CONCURRENTLY must run outside the active script transaction"});
  if (q.ext().postgresPublication) return done(host.observePostgresPublication(*q.ext().postgresPublication, q.context));
  if (q.ext().spannerChangeStream) {
    if (host.inTransaction())
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                             "Spanner change stream DDL requires execution outside an explicit transaction"});
    return done(host.observeSpannerChangeStream(*q.ext().spannerChangeStream, q.context));
  }
  if (q.ext().postgresSubscription) return done(host.observePostgresSubscription(*q.ext().postgresSubscription, q.context));
  if (host.inTransaction() && q.ext().postgresCluster && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                           "this PostgreSQL CLUSTER form must run outside the active script transaction"});
  if (host.inTransaction() && q.ext().postgresRepack && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                           "this PostgreSQL REPACK form must run outside the active script transaction"});
  if (host.inTransaction() && q.ext().sqliteMaintenance && q.ext().sqliteMaintenance->action == SqliteMaintenanceAction::Vacuum)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                           "SQLite VACUUM must run outside the active script transaction"});
  if (q.role) {
    if (q.role->scope == RoleScope::Session)
      host.clearDeclarations(false);
    return done();
  }
  if (q.prepared) {
    const auto &command = *q.prepared;
    if (command.action == PreparedAction::ExecuteImmediate) {
      if (!command.preservesHandles) self.invalidate();
      return done();
    }
    const bool postgres = dialectScriptTraits(host.dialect).isPostgres;
    if (postgres && command.action == PreparedAction::Deallocate && command.all) {
      host.clearPrepared();
      host.preparedNamespaceComplete = true;
      return done();
    }
    const bool caseSensitive = postgres || dialectScriptTraits(host.dialect).isTrino;
    const auto name = caseSensitive ? command.name : fold(command.name);
    const auto known = host.findPrepared(name);
    if (name.empty() || name.size() > 4096 ||
        (!known && host.preparedCount() >= 1024))
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "prepared statement context limit exceeded"});
    if (command.action == PreparedAction::Prepare) {
      if (postgres && known && known->allocated)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement already exists: " + name});
      host.setPrepared(name, {true, command.parameterCount, command.preservesHandles});
    } else {
      if (caseSensitive)
        if (auto error = checkPreparedCall(q, known && known->allocated,
                known.has_value() || host.preparedNamespaceComplete,
                known ? known->parameters : std::nullopt))
          return done(error);
      if (known && !known->allocated)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement has been deallocated: " + command.name});
      if (command.action == PreparedAction::Deallocate) {
        host.setPrepared(name, {false, {}, false});
      } else if (command.action == PreparedAction::Execute) {
        if (known && known->parameters &&
            *known->parameters != command.arguments.size())
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                                 "EXECUTE USING argument count does not match the prepared statement"});
        // A runtime statement may execute DDL or invoke a procedure that
        // alters the session's prepared statements.
        if (caseSensitive || (known && known->preservesHandles))
          host.clearDeclarations(false);
        else
          self.invalidate();
      }
    }
    return done();
  }
  if (q.transaction) {
    const auto &control = *q.transaction;
    if (program.sourceExtension == SqlExtension::CockroachDb) {
      auto &snapshot = host.names.cockroachTransactionTimestamp;
      if (control.access == TransactionAccess::ReadWrite && snapshot)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                               "a CockroachDB historical transaction cannot switch to READ WRITE"});
      if (control.cockroachTimestamp) {
        // Standalone SET TRANSACTION modifies that statement's implicit
        // transaction only. It cannot affect the next standalone query.
        if (control.action == TransactionAction::Begin || host.inTransaction() || snapshot) {
          const auto &time = q.expressions.at(control.cockroachTimestamp);
          snapshot = std::make_shared<const std::string>(fixedCockroachTimestamp(time).value_or(std::string{}));
        }
      }
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        snapshot.reset();
    }
    const bool tracked = dialectTransactionTraits(host.dialect).tracksTransactionScriptState;
    if (!tracked) {
      if (control.release == TransactionEndOption::Yes)
        self.invalidate();
      else if (!tiDbHistoricalRead(initialTiDbRead) &&
               (control.action == TransactionAction::Rollback || control.action == TransactionAction::RollbackTo ||
                control.action == TransactionAction::NamedRollback))
        host.clearDeclarations(dialectScriptTraits(host.dialect).isMySql);
      return done();
    }
    switch (control.action) {
    case TransactionAction::Begin:
      if (dialectScriptTraits(host.dialect).isInformix && host.inTransaction())
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Informix transaction is already active"});
      if (dialectScriptTraits(host.dialect).isMonetDb && host.inTransaction())
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB transaction is already active"});
      host.begin(false);
      break;
    case TransactionAction::Commit:
      host.closeUnheldCursors();
      host.finish();
      if (control.chain == TransactionEndOption::Yes) host.begin(false);
      break;
    case TransactionAction::Rollback:
      if (host.inTransaction()) {
        host.rewindToStart(program.sourceExtension == SqlExtension::YugabyteDb);
        host.finish();
      } else if (!dialectTransactionTraits(host.dialect).preservesStateOnUnmatchedRollback) {
        self.invalidate();
      }
      if (control.chain == TransactionEndOption::Yes) host.begin(false);
      break;
    case TransactionAction::Savepoint:
    case TransactionAction::RollbackTo:
    case TransactionAction::Release: {
      if (!control.name || control.name->size() > 4096)
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "invalid or over-budget savepoint name"});
      const auto name=dialectScriptTraits(host.dialect).isSqlite?fold(*control.name):*control.name;
      if (control.action == TransactionAction::Savepoint) {
        if (host.savepointCount() >= 128)
          return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script savepoint limit exceeded"});
        if (dialectScriptTraits(host.dialect).isSqlite) host.begin(true);
        if (host.inTransaction()) host.pushSavepoint(name);
        break;
      }
      const bool found = host.restoreSavepoint(
          name, control.action == TransactionAction::RollbackTo,
          program.sourceExtension == SqlExtension::YugabyteDb);
      if (!found) {
        // H2 DDL is already committed even if the savepoint is session-local.
        if (!dialectScriptTraits(host.dialect).isH2) self.invalidate();
      }
      break;
    }
    case TransactionAction::SetConstraintTiming:
      if (!host.inTransaction() || !control.constraintsDeferred) break;
      for (const auto &name : control.constraintNames) {
        std::string_view schema;
        if (name.size() == 2) schema = name.front();
        else if (q.context.postgresSearchPath && q.context.postgresSearchPath->size() == 1)
          schema = q.context.postgresSearchPath->front().name;
        if (schema.empty() || schema == "$user") continue;
        for (const auto &[key, relation] : host.relations) {
          if (key.schema != schema || (!q.context.database.empty() && key.database != q.context.database) ||
              relation.state != State::Present || !relation.table.auroraDsqlConstraints) continue;
          for (const auto &constraint : *relation.table.auroraDsqlConstraints)
            if (constraint.name == name.back() &&
                (constraint.kind != ConstraintKind::ForeignKey || !constraint.deferrable)) {
              host.auroraDsqlRejected = true;
              return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                                     "SET CONSTRAINTS requires a deferrable foreign key: " + name.back()});
            }
        }
      }
      break;
    case TransactionAction::SetCharacteristics:
      break;
    case TransactionAction::SetSnapshot:
    case TransactionAction::OracleSet:
    case TransactionAction::NamedRollback:
      self.invalidate();
      break;
    }
    return done();
  }
  return ObserveStepResult::next();
}

} // namespace quesail::sql::compiler::script_context_detail
