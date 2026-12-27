#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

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
  if (dialectScriptTraits(d->dialect).isInformix) {
    using Scope = InformixDatabaseScope;
    const auto transition = [&](Scope scope, const std::string &database) {
      d->names.informixDatabaseScope = scope;
      d->names.database = canonicalIdentifier(scriptReferenceDialect(ScriptRefEngine::Informix), database, false);
      d->cursors.clear();
      d->cursorNamespaceComplete = true;
    };
    if (q.ext().informixDatabaseSession) {
      const auto &session = *q.ext().informixDatabaseSession;
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin,
                          "end the active transaction before changing the Informix database"};
      if (session.close && q.context.informixDatabaseScope == Scope::Closed)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin, "no Informix database is open"};
      transition(session.close ? Scope::Closed : session.server.empty() ? Scope::Local : Scope::Remote,
                 session.database);
      return {};
    }
    if (q.ddl && q.ddl->object == ObjectKind::Database && q.ddl->name.size() == 1) {
      const auto &database = q.ddl->name.front();
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "end the active transaction before changing Informix databases"};
      if (q.kind == StatementKind::Create) {
        transition(Scope::Local, database);
        return {};
      }
      if (q.kind == StatementKind::Drop) {
        if (q.context.informixDatabaseScope != Scope::Remote &&
            canonicalIdentifier(scriptReferenceDialect(ScriptRefEngine::Informix), q.context.database, false) == database)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "close the current Informix database before dropping it"};
        for (auto &[name, relation] : d->relations)
          if (name.database == database) relation = {State::Absent, {}};
        return {};
      }
    }
    if (q.context.informixDatabaseScope == Scope::Closed)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "no Informix database is open"};
    if (q.context.informixDatabaseScope == Scope::Remote && !q.transaction) return {};
  }
  if (q.ext().mysqlNdbDisk) {
    if (!d->mysqlNdbDisk) {
      const auto *previous = d->visibleNdbDisk();
      d->mysqlNdbDisk = std::make_unique<MySqlNdbDiskCatalog>(previous);
    }
    const auto error = d->mysqlNdbDisk->observe(q);
    if (!error && d->transactionStart) d->finish();
    return error;
  }
  if (q.ddl && q.ddl->mysqlNdbStorage && q.ddl->mysqlNdbStorage->tablespace &&
      (q.ddl->engine.empty() || mysqlNdbEngine(q.ddl->engine))) {
    const auto &storage = *q.ddl->mysqlNdbStorage;
    if (const auto *disk = d->visibleNdbDisk(); disk && disk->isTablespace(*storage.tablespace) == false)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, storage.tablespaceOrigin,
                        "NDB tablespace does not exist: " + *storage.tablespace};
  }
  if ((dialectScriptTraits(d->dialect).isH2 || dialectScriptTraits(d->dialect).isSnowflake) && d->transactionStart &&
      q.transactionEffect == TransactionEffect::ImplicitCommit)
    d->finish();
  if (q.ext().h2SetMode) {
    d->h2Mode = q.ext().h2SetMode->extension;
    return {};
  }
  if (program.sourceExtension == SqlExtension::Babelfish) {
    if (q.ext().sqlServerSet)
      if (const auto estimated = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::BabelfishShowplanAll)) {
        d->babelfishEstimatedPlan = *estimated;
        return {};
      }
    if (d->babelfishEstimatedPlan) return {};
    if (q.ext().sqlServerExecute && q.ext().sqlServerExecute->babelfishRowversion) {
      d->babelfishPendingRowversion = q.ext().sqlServerExecute->babelfishRowversion->mode;
      return {};
    }
  }
  if (const auto *maintenance = q.ext<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>()) {
    if (d->transactionStart)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, maintenance->origin,
                        "Netezza maintenance must run outside a transaction"};
    return {};
  }
  if (q.ext().sqlAnywhereVariable) return d->observeSqlAnywhereVariable(program, q, *this);
  if (q.ext().sqlAnywhereSetting) {
    const auto &setting = *q.ext().sqlAnywhereSetting;
    switch (setting.kind) {
      case SqlAnywhereOptionKind::QuotedIdentifier:
        d->sqlAnywhereQuotedIdentifier = setting.value ? std::optional<bool>{asciiUpper(*setting.value) == "ON"} : std::nullopt;
        break;
      case SqlAnywhereOptionKind::ReservedKeywords:
        d->sqlAnywhereLimitKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
      case SqlAnywhereOptionKind::NonKeywords:
        d->sqlAnywhereLimitNonKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
    }
    return {};
  }
  if (dialectScriptTraits(d->dialect).isYdb && !q.ext().ydbDeclaration &&
      q.kind != StatementKind::Pragma && q.kind != StatementKind::UseSchema)
    d->ydbDeclarationsOpen = false;
  if (q.ext().ydbDeclaration) {
    const auto &declaration = *q.ext().ydbDeclaration;
    if (!d->ydbDeclarationsOpen)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.origin,
                        "YDB DECLARE belongs before query and DDL statements"};
    if (ydbParameterType(declaration.name)) return {};
    auto resolved = resolveDeclaredType(declaration.type, program.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin, std::move(resolved.error)};
    if (resolved.type.family == TypeFamily::Unknown) {
      const auto &name = resolved.type.opaqueName;
      const auto kind = name.size() == 1 ? asciiUpper(name.front()) : std::string{};
      if (kind != "JSON" && kind != "JSONDOCUMENT" && kind != "YSON" &&
          kind != "UUID" && kind != "DYNUMBER" && kind != "VOID" && kind != "NULL")
        return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin,
                          "unknown or unsupported YDB parameter type"};
    }
    resolved.type.nullability = declaration.optional ? Nullability::Nullable : Nullability::NotNull;
    d->ydbParameters.emplace(declaration.name, std::move(resolved.type));
    return {};
  }
  if (dialectScriptTraits(d->dialect).isIoTDbTree) {
    if (q.ddl && q.ddl->iotDbTree) {
      const auto &definition = *q.ddl->iotDbTree;
      auto path = q.ddl->name;
      if (!definition.aligned) path.pop_back();
      if (path.size() < 2) return {};
      const auto found = d->iotDbDevices.find(path);
      std::vector<Impl::IoTDbMeasurement> measurements;
      if (found != d->iotDbDevices.end()) measurements = found->second;
      else if (d->iotDbDevices.size() >= 1024)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "IoTDB device context exceeds the script budget"};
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
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "IoTDB measurement context exceeds the script budget"};
      for (const auto &item : definition.measurements) {
        BasicColumnSpec<std::string, std::vector<std::string>> column;
        column.name = item.name;
        column.type.name.push_back(item.type);
        measurements.push_back({declaredColumn(column, d->dialect), item.alias});
      }
      d->iotDbDevices.insert_or_assign(std::move(path), std::move(measurements));
      d->bytes += bytes;
    } else if (q.ext().iotDbCommand && q.kind == StatementKind::Drop) {
      const auto &command = *q.ext().iotDbCommand;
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
  }
  if (q.ext().sqlServerSet) {
    if (const auto value = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::QuotedIdentifier)) {
      if (program.sourceExtension == SqlExtension::Babelfish) d->babelfishPendingQuotedIdentifier = value;
      else d->sqlServerQuotedIdentifier = value;
    }
    if (const auto value = sqlServerSessionChange(*q.ext().sqlServerSet, SqlServerSetOption::AnsiNulls))
      d->sqlServerAnsiNulls = value;
    return {};
  }
  if (q.ext().postgresNotification) {
    const auto &channel = q.ext().postgresNotification->channel;
    if (channel && channel->size() <= 1024 && d->postgresNotificationChannels.size() < 512)
      d->postgresNotificationChannels.insert(*channel);
    return {};
  }
  const auto rememberUserVariable = [&](const std::string &spelling) {
    if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables || spelling.size() > mySqlTrackedVariableBytes) return;
    const auto name = mySqlUserVariableName(spelling);
    if (!name.empty()) d->mysqlUserVariables.try_emplace(asciiUpper(name), spelling);
  };
  if (q.ext().mysqlExpressionWrites && (!q.ext().mysqlExplain || q.ext().mysqlExplain->analyze))
    for (const auto &write : *q.ext().mysqlExpressionWrites) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      rememberUserVariable(write.userVariable);
    }
  if (const auto &targets = q.ext().mysqlSetTargets) {
    for (const auto &target : *targets) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.kind == MySqlSetTargetKind::UserVariable && target.name.size() == 1)
        rememberUserVariable(target.name.front());
    }
    return {};
  }
  if (const auto &load = q.ext().mysqlLoadData) {
    if (load->inputFields)
      for (const auto &field : *load->inputFields) {
        if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
        rememberUserVariable(field.userVariable);
      }
    return {};
  }
  if (const auto &into = q.ext().mysqlSelectInto) {
    for (const auto &target : into->targets) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.userVariable) rememberUserVariable(target.name);
    }
    return {};
  }
  if (const auto &setting = q.ext().postgresSearchPath) {
    const bool local = setting->action == PgSearchPathAction::SetLocal;
    if (setting->action == PgSearchPathAction::Show || (local && !d->transactionStart)) return {};
    const bool useDefault = setting->useDefault || setting->action == PgSearchPathAction::Reset;
    d->pgEffectivePath = useDefault ? Impl::PgPathState{{}, true} :
        Impl::PgPathState{std::shared_ptr<const std::vector<PgSearchPathEntry>>(setting, &setting->schemas), false};
    if (!local) d->pgSessionPath = d->pgEffectivePath;
    return {};
  }
  if (const auto &setting = q.ext().postgresRuntimeSetting) {
    if (const auto &policy = setting->crateObjectKeyPolicy) {
      // CrateDB accepts SET LOCAL without changing this session option.
      if (setting->action == PgSettingAction::Set)
        d->crateObjectKeyOverride = policy->errorOnUnknownKey;
      return {};
    }
    if (setting->system) {
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, setting->system->origin,
                          "ALTER SYSTEM cannot run inside a PostgreSQL transaction block"};
      return {}; // Persisted settings do not replace explicit session settings.
    }
    const bool local = setting->action == PgSettingAction::SetLocal;
    if (setting->action == PgSettingAction::Show || (local && !d->transactionStart)) return {};
    if (setting->action == PgSettingAction::Reset && setting->form == PgSettingForm::All) {
      d->pgSessionPath = d->pgEffectivePath = Impl::PgPathState{{}, true};
      d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy = d->pgDefaultRoutinePolicy;
      d->ivorySessionMode = d->ivoryEffectiveMode = d->ivoryDefaultMode;
      d->edbSession = d->edbEffective = d->edbDefaults;
      d->redshiftSession = d->redshiftEffective = d->redshiftDefaults;
      d->polarSessionSkipPartitionValidation.reset();
      d->polarEffectiveSkipPartitionValidation.reset();
    }
    if (const auto &policy = setting->routineNamePolicy) {
      d->pgEffectiveRoutinePolicy = policy->value.value_or(d->pgDefaultRoutinePolicy);
      if (!local) d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy;
    }
    if (setting->ivoryCompatibility && setting->ivoryCompatibility->valid) {
      d->ivoryEffectiveMode = setting->ivoryCompatibility->value.value_or(d->ivoryDefaultMode);
      if (!local) d->ivorySessionMode = d->ivoryEffectiveMode;
    }
    if (setting->edbAssignment && d->edbEffective) {
      const auto &assignment = *setting->edbAssignment;
      const auto enabled = assignment.enabled.value_or(d->edbDefaults->value(assignment.setting));
      d->edbEffective->value(assignment.setting) = enabled;
      if (!local) d->edbSession->value(assignment.setting) = enabled;
    }
    if (setting->redshiftAssignment) {
      const auto &assignment = *setting->redshiftAssignment;
      if (!d->redshiftDefaults) d->redshiftDefaults = q.context.redshiftSuperSettings.value_or(RedshiftSuperSettings{});
      if (!d->redshiftEffective) d->redshiftEffective = d->redshiftSession = d->redshiftDefaults;
      const bool enabled = assignment.enabled.value_or(d->redshiftDefaults->value(assignment.option));
      d->redshiftEffective->value(assignment.option) = enabled;
      if (!local) d->redshiftSession->value(assignment.option) = enabled;
    }
    if (const auto &policy = setting->polarPartitionValidation) {
      d->polarEffectiveSkipPartitionValidation = policy->skip;
      if (!local) d->polarSessionSkipPartitionValidation = policy->skip;
    }
    if (setting->parameter.size() == 1) {
      const auto parameter = asciiUpper(setting->parameter.front());
      if (parameter == "ROLE" || parameter == "SESSION_AUTHORIZATION") {
        d->pgEffectivePrincipalUnknown = true;
        if (!local) d->pgSessionPrincipalUnknown = true;
      }
    }
    return {};
  }
  if (q.ext().damengIdentityInsert) {
    auto setting = *q.ext().damengIdentityInsert;
    if (!setting.enabled) setting.table.clear();
    else if (setting.table.size() == 1) {
      const auto known = findTable(q.context, setting.table);
      const auto &schema = known && !known->schema.empty() ? known->schema : q.context.schema;
      if (!schema.empty()) setting.table.insert(setting.table.begin(), schema);
    }
    d->names.damengIdentityInsert =
        std::make_shared<const BasicDamengIdentityInsert<std::vector<std::string>>>(std::move(setting));
    return {};
  }
  if (q.ext().db2SetPath) return observeDb2Path(d->names, *q.ext().db2SetPath);
  if (const auto *compat = q.ext<SynapseCompatibility>()) {
    d->synapseMultiColumnDistribution = compat->level >= 50;
    return {};
  }
  if (dialectScriptTraits(d->dialect).isPinot) {
    if (q.kind == StatementKind::PinotSetOption) {
      auto pending = d->names.pinotRequestOptions ? *d->names.pinotRequestOptions : PinotQueryOptions{};
      const auto &option = q.ext<PinotQueryOptions>()->front();
      const auto key = asciiUpper(option.name);
      const auto match = std::find_if(pending.begin(), pending.end(), [&](const auto &previous) {
        return asciiUpper(previous.name) == key;
      });
      if (match == pending.end()) pending.push_back(option);
      else *match = option;
      d->names.pinotRequestOptions = std::make_shared<const PinotQueryOptions>(std::move(pending));
      return {};
    }
    endPinotRequest();
    if (q.ddl && q.ddl->pinotTable) return d->observePinotTable(q, *this);
  }
  if (q.ext().drillCommand) {
    const auto &command = *q.ext().drillCommand;
    if (command.kind == DrillCommandKind::Use) {
      d->drillPlugin = command.workspace.front();
      d->selectedSchema = command.workspace.size() == 2 ? command.workspace.back() : std::string{};
    } else if (command.quoting) {
      if (!d->drillQuotingState) d->drillQuotingState.emplace();
      auto &changes = *d->drillQuotingState;
      (command.quoting->system ? changes.system : changes.session) = *command.quoting;
    }
    return {};
  }
  if (program.sourceExtension == SqlExtension::Vitess) {
    if (q.transaction) {
      const auto &control = *q.transaction;
      if (control.action == TransactionAction::Begin) d->vitessInTransaction = true;
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        d->vitessInTransaction = control.chain == TransactionEndOption::Yes;
      if (control.release == TransactionEndOption::Yes) invalidate();
      return {};
    }
    if (q.transactionEffect == TransactionEffect::ImplicitCommit) d->vitessInTransaction = false;
  }
  if (q.context.vitessTarget &&
      (q.kind == StatementKind::Insert || q.kind == StatementKind::Update || q.kind == StatementKind::Delete)) {
    const auto tablet = q.context.vitessTarget->tablet;
    if (tablet != VitessTablet::Default && tablet != VitessTablet::Unknown && tablet != VitessTablet::Primary)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Vitess writes require a primary tablet route"};
  }
  if (q.ext().vitessTarget) {
    const auto &route = *q.ext().vitessTarget;
    if (d->vitessInTransaction && (route.tabletCell ||
        (route.tablet != VitessTablet::Default && route.tablet != VitessTablet::Primary)))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, route.origin,
                        "Vitess cannot change to a specific tablet or non-primary route in an active transaction"};
    d->vitessTarget = q.ext().vitessTarget;
    return {};
  }
  if (d->vitessVSchema) {
    if (q.ext().vitessSequence) return d->vitessVSchema->checkSequence(q);
    if (q.ext().vitessExplain && q.source) {
      const auto &explained = program.at(q.source - 1);
      if (explained.ext().vitessSequence) return d->vitessVSchema->checkSequence(explained);
    }
  }
  if (q.ext().vitessVSchema) {
    if (!d->vitessVSchema) d->vitessVSchema = std::make_unique<VitessScriptVSchema>();
    return d->vitessVSchema->observe(q, *this);
  }
  if (q.ext().dorisIndexPolicy || q.kind == StatementKind::DorisCreateIndexPolicy ||
      q.kind == StatementKind::DorisDropIndexPolicy)
    return observeDorisPolicy(q, program.sourceExtension);
  if (q.kind == StatementKind::DorisBuildIndex || q.kind == StatementKind::DorisCancelBuildIndex ||
      q.ext().dorisIndexBuild) {
    if (!dialectScriptTraits(d->dialect).isMySql || !q.ext().dorisIndexBuild ||
        !q.ext().dorisIndexBuild->validFor(q.kind, program.sourceExtension))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的索引构建任务"};
    // Neither backfilling nor cancelling a job changes the index definition.
    return {};
  }
  if (q.kind == StatementKind::OlapMetadataRefresh || q.ext().olapRefresh) {
    if (!dialectScriptTraits(d->dialect).isMySql || q.kind != StatementKind::OlapMetadataRefresh ||
        !q.ext().olapRefresh || !q.ext().olapRefresh->validFor(program.sourceExtension))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的外部元数据刷新语句"};
    const auto &refresh = *q.ext().olapRefresh;
    if (d->olapRefreshOverflow || !refresh.partitions.empty()) return {};
    Key scope;
    if (refresh.kind == OlapRefreshKind::Catalog) {
      scope.database = d->canonical(refresh.target.front());
    } else {
      auto parts = refresh.target;
      if (refresh.kind == OlapRefreshKind::Database) parts.emplace_back();
      scope = d->olapRefreshKey(q.context, parts);
    }
    const bool columns = refresh.invalidCache.value_or(true);
    if (auto prior = d->olapRefreshes.find(scope); prior != d->olapRefreshes.end()) {
      // A later inventory-only refresh cannot restore a prior snapshot.
      prior->second |= columns;
      return {};
    }
    const auto bytes = scope.database.size() + scope.schema.size() + scope.name.size();
    if (d->olapRefreshes.size() >= 1024 || bytes > 256 * 1024 - d->olapRefreshBytes) {
      // Prefer incomplete offline diagnostics to rejecting a valid long script.
      d->olapRefreshOverflow = true;
      d->olapRefreshes.clear();
      return {};
    }
    d->olapRefreshes.emplace(std::move(scope), columns);
    d->olapRefreshBytes += bytes;
    return {};
  }
  if (q.ext().olapNamespace) {
    const auto &command = *q.ext().olapNamespace;
    const auto &prior = q.context;
    const bool doris = isDorisGrammar(program.sourceExtension);
    if (!isOlapExtension(program.sourceExtension) || !dialectScriptTraits(d->dialect).isMySql ||
        (command.kind == OlapNamespaceKind::UseDatabase) != bool(q.useSchema) ||
        (!command.catalog && !q.useSchema))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的目录或数据库切换语句"};
    if (doris && command.catalog && prior.separateMySqlSchema && !prior.database.empty() &&
        !prior.schema.empty()) {
      auto previous = d->dorisDatabases.find(prior.database);
      const bool fresh = previous == d->dorisDatabases.end();
      const auto size = d->dorisDatabaseBytes + prior.schema.size() + (fresh ? prior.database.size() : 0)
                        - (fresh ? 0 : previous->second.size());
      if (size > 256 * 1024 || (fresh && d->dorisDatabases.size() >= 1024))
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "脚本中记录的目录和数据库名称超过限制"};
      d->dorisDatabases.insert_or_assign(prior.database, prior.schema);
      d->dorisDatabaseBytes = size;
    }
    // StarRocks clears the database on a catalog switch. Never substitute
    // the editor's original database for an unknown server-side default.
    d->selectedSchema = q.useSchema.value_or(std::string{});
    if (command.catalog) d->olapCatalog = command.catalog;
    else if (prior.separateMySqlSchema) d->olapCatalog = prior.database;
    if (doris && command.catalog && !q.useSchema) {
      for (const auto *layer = this; layer; ) {
        const auto found = layer->d->dorisDatabases.find(*command.catalog);
        if (found != layer->d->dorisDatabases.end()) {
          d->selectedSchema = found->second;
          break;
        }
        layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
      }
    }
    return {};
  }
  if (q.useSchema) {
    if (dialectScriptTraits(d->dialect).isH2 && d->h2SchemaState(d->key(q.context, {*q.useSchema, ""})) == State::Absent)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was dropped earlier: " + *q.useSchema};
    if (dialectScriptTraits(d->dialect).isCassandra && d->cqlKeyspaceState(*q.useSchema) == State::Absent)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "CQL keyspace was dropped earlier in this script: " + *q.useSchema};
    // In T-SQL USE selects a database, not a schema. GO only ends the
    // batch, so preserve the database and the configured schema separately.
    if (dialectScriptTraits(d->dialect).isSqlServer) d->sqlServerDatabase = *q.useSchema;
    else d->selectedSchema = *q.useSchema;
    return {};
  }
  if (q.kind == StatementKind::UseSchema && dialectScriptTraits(d->dialect).isDerby && !q.arguments.empty()) {
    d->selectedSchema = std::string{};
    return {};
  }
  if (q.ddl && q.ddl->couchbaseNamespace) return d->observeCouchbaseNamespace(q, *this);
  if (q.ddl && q.ddl->couchbaseIndex) return d->observeCouchbaseIndex(q);
  if (q.ddl && q.ddl->hasExt<CqlKeyspaceSpec>()) return d->observeCqlKeyspace(q);
  if (q.ext().trinoSession) {
    const auto &setting = *q.ext().trinoSession;
    if (setting.action == TrinoSessionAction::Use && !setting.name.empty()) {
      if (setting.name.size() == 2) d->trinoCatalog = setting.name.front();
      d->trinoSchema = setting.name.back();
    } else if (setting.action == TrinoSessionAction::SetPath) {
      d->names.trinoRoutinePath = std::make_shared<const std::vector<std::vector<std::string>>>(setting.path);
    } else if (setting.action == TrinoSessionAction::SetRole) {
      d->inherited = false;
    }
    return {};
  }
  if (q.ext().db2zStorage) return d->observeDb2zStorage(q);
  if (q.ext().db2SetIsolation) {
    d->names.db2SessionIsolation = q.ext().db2SetIsolation->level;
    return {};
  }
  if (q.ext().db2SetLockTimeout) {
    d->names.db2LockTimeoutSeconds = q.ext().db2SetLockTimeout->seconds;
    return {};
  }
  if (q.ext().firebirdSession) {
    const auto &action = q.ext().firebirdSession->action;
    if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action))
      d->names.firebirdDecFloat.rounding = *rounding;
    else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action))
      d->names.firebirdDecFloat.traps = *traps;
    else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action))
      d->names.firebirdTimeZone = zone->zone ? std::make_shared<const std::string>(*zone->zone) : nullptr;
    else
      invalidate(); // The reset rolls back active work, runs attachment triggers, and reloads connection defaults.
    return {};
  }
  if (q.ext().db2Schema) {
    const auto &setting = *q.ext().db2Schema;
    if (setting.kind == Db2SchemaValueKind::Default) {
      d->names.db2iLibraryLookup = program.sourceExtension == SqlExtension::Db2ForISystem;
      d->names.schema = d->names.db2iLibraryLookup ? std::string{} : d->names.db2iDefaultSchema.value_or("");
      d->names.db2SchemaUnknown = !d->names.db2iLibraryLookup && d->names.schema.empty();
      return {};
    }
    d->names.db2iLibraryLookup = false;
    d->names.db2SchemaUnknown = setting.kind == Db2SchemaValueKind::Authorization ||
                                setting.kind == Db2SchemaValueKind::HostVariable;
    d->names.schema = d->names.db2SchemaUnknown ? std::string{} : setting.value;
    return {};
  }
  const auto initialTiDbRead = d->names.tiDbReadContext;
  if (dialectScriptTraits(d->dialect).isTiDb)
    if (auto issue = observeTiDbSnapshotContext(d->names.tiDbReadContext, program, id)) return issue;
  if (dialectScriptTraits(d->dialect).isOracle) {
    // Closing a session's remote connection neither drops its catalog entry
    // nor establishes a different local schema or transaction.
    if (q.ext().oracleCloseLink) return {};
    if (q.ext().oracleSession) {
      for (const auto &setting : *q.ext().oracleSession)
        if (const auto issue = validateOracleSessionSetting(setting))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, setting.valueOrigin, *issue};
      for (const auto &setting : *q.ext().oracleSession) {
        if (setting.parameter == "CURRENT_SCHEMA") d->oracleSessionSchema = setting.value;
        if (setting.parameter == "GROUP_BY_POSITION_ENABLED")
          d->oracleGroupByPosition = setting.value == "TRUE";
      }
      return {};
    }
    using State = Impl::OracleTransaction;
    const auto action = q.transaction ? std::optional<TransactionAction>(q.transaction->action) : std::nullopt;
    if (action == TransactionAction::OracleSet) {
      if (d->oracleTransaction != State::Current)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SET TRANSACTION must be the first statement of the Oracle transaction"};
      d->oracleTransaction = q.transaction->access == TransactionAccess::ReadOnly ? State::ReadOnly : State::Active;
    } else if (action == TransactionAction::Commit || action == TransactionAction::Rollback ||
               q.transactionEffect == TransactionEffect::ImplicitCommit || q.kind == StatementKind::Call ||
               q.transactionEffect == TransactionEffect::Dynamic) {
      d->oracleTransaction = State::Current;
    } else {
      const bool write = q.kind == StatementKind::Insert || q.kind == StatementKind::Update ||
                         q.kind == StatementKind::Delete || q.kind == StatementKind::Merge;
      if (d->oracleTransaction == State::ReadOnly && (write || !q.rowLocks.empty()))
        return Diagnostic{DiagnosticCode::InvalidQueryShape,
                          q.rowLocks.empty() ? q.origin : q.rowLocks.front().origin,
                          "Oracle read-only transaction does not allow DML or SELECT FOR UPDATE"};
      // UPDATE, DELETE, MERGE and row locks may affect no rows. A successful
      // INSERT VALUES always starts a transaction, including in an empty table.
      if (q.kind == StatementKind::Insert && q.insertSource == InsertSource::Values)
        d->oracleTransaction = State::Active;
    }
  }
  if (q.ext().tiDbRecovery) {
    using Action = TiDbRecoveryAction;
    const auto &command = *q.ext().tiDbRecovery;
    if (command.action == Action::RecoverJob || command.action == Action::FlashbackDatabase) {
      invalidate();
      return {};
    }
    auto name = command.historicalName;
    if (name.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing TiDB recovery table name"};
    if (command.newName) name.back() = *command.newName;
    const auto key = d->key(q.context, name);
    TableDefinition restored;
    restored.database = key.database;
    restored.schema = key.schema;
    restored.name = name.back();
    restored.complete = restored.arityKnown = false;
    return d->put(key, {State::Present, std::move(restored)}, q.origin);
  }
  if (q.ext().cockroachExplain) {
    if (q.ext().cockroachExplain->analyze && q.source) return observe(program, q.source);
    return {};
  }
  if (q.ext().trinoExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &inner = program.queries[q.source - 1];
      if (inner.prepared && q.ext().trinoExplain->analyze &&
          (inner.prepared->action == PreparedAction::Execute || inner.prepared->action == PreparedAction::ExecuteImmediate))
        return observe(program, q.source);
      if (inner.prepared && inner.prepared->action == PreparedAction::Execute) {
        const auto known = d->prepared.find(inner.prepared->name);
        return checkPreparedCall(inner, known != d->prepared.end() && known->second.allocated,
            known != d->prepared.end(), known != d->prepared.end() ? known->second.parameters : std::nullopt);
      }
    }
    return {};
  }
  if (q.ext().postgresExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &statement = program.queries[q.source - 1];
      if (statement.prepared && statement.prepared->action == PreparedAction::Execute) {
        if (!q.ext().postgresExplain->analyze()) {
          const auto known = d->prepared.find(statement.prepared->name);
          return checkPreparedCall(statement, known != d->prepared.end() && known->second.allocated,
              known != d->prepared.end() || d->preparedNamespaceComplete,
              known != d->prepared.end() ? known->second.parameters : std::nullopt);
        }
        return observe(program, q.source);
      }
      if (q.ext().postgresExplain->analyze() && (statement.kind == StatementKind::Create || statement.ext().currentOf))
        return observe(program, q.source);
    }
    return {};
  }
  if (q.ext().currentOf && !q.ext().currentOf->localSymbol && dialectScriptTraits(d->dialect).isPostgres) {
    const auto &reference = *q.ext().currentOf;
    const auto cursor = d->cursors.find(reference.name);
    if (cursor != d->cursors.end() ? !cursor->second.open : d->cursorNamespaceComplete)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                        "cursor is closed or undeclared: " + reference.name};
  }
  if (q.ext().sqlServerScalarDeclarations) {
    auto active = d->names;
    active.sqlServerScalarCaseSensitive = q.context.sqlServerScalarCaseSensitive;
    auto variables = active.sqlServerScalars ? std::make_shared<std::vector<SqlServerLocalScalar>>(*active.sqlServerScalars)
                                             : std::make_shared<std::vector<SqlServerLocalScalar>>();
    active.sqlServerScalars = variables;
    for (const auto &declaration : *q.ext().sqlServerScalarDeclarations) {
      const auto &name = declaration.binding.variable;
      if (variables->size() >= 1024)
        return Diagnostic{DiagnosticCode::ResourceLimit, name.origin, "SQL Server scalar variable count exceeded"};
      if (sqlServerScalarIndex(active, name.name) || sqlServerLocalTable(active, name.name) ||
          d->sqlServerCursors.count({false, fold(name.name)}))
        return Diagnostic{DiagnosticCode::DuplicateAlias, name.origin,
                          "SQL Server variable is already declared in this batch: " + name.name};
      if (const auto &type = declaration.tableType) {
        if (auto issue = declareSqlServerLocalTable(active, {type, name.origin, type, false, name.name}))
          return issue;
      } else {
        variables->push_back(declaration.binding);
      }
    }
    d->names.sqlServerTables = std::move(active.sqlServerTables);
    d->names.sqlServerScalars = std::move(variables);
    return {};
  }
  if (q.kind == StatementKind::DeclareTableVariable) {
    if (q.ddl && !q.ddl->name.empty() && sqlServerScalarIndex(q.context, q.ddl->name.front()))
      return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin,
                        "SQL Server variable is already declared in this batch: " + q.ddl->name.front()};
    return declareSqlServerLocalTable(d->names, q);
  }
  if (q.ext().sqlServerCursor) {
    const auto &cursor = *q.ext().sqlServerCursor;
    using Action = SqlServerCursorAction;
    const auto spelling = fold(cursor.name);
    if (cursor.action == Action::Declare || cursor.action == Action::DeclareVariable ||
        cursor.action == Action::Assign) {
      const bool variable = cursor.reference == CursorReferenceKind::Variable;
      if (cursor.action == Action::DeclareVariable && sqlServerScalarIndex(q.context, cursor.name))
        return Diagnostic{DiagnosticCode::DuplicateAlias, cursor.nameOrigin,
                          "SQL Server variable is already declared in this batch: " + cursor.name};
      const bool global = !variable && cursor.scope == SqlServerCursorScope::Global;
      if (d->sqlServerCursors.size() < 1024 || d->sqlServerCursors.count({global, spelling}))
        d->sqlServerCursors[{global, spelling}] = cursor.name;
    } else if (cursor.action == Action::Deallocate) {
      const bool global = cursor.reference == CursorReferenceKind::Global;
      if (!d->sqlServerCursors.erase({global, spelling}) &&
          cursor.reference == CursorReferenceKind::Named)
        d->sqlServerCursors.erase({true, spelling});
    }
    return {};
  }
  if (q.ext().mysqlHandler) {
    const auto &command = *q.ext().mysqlHandler;
    const auto &alias = command.alias ? *command.alias : command.name.back();
    const auto key = d->canonical(alias);
    const auto active = mysqlHandler(alias);
    if (command.action == MySqlHandlerAction::Read || command.action == MySqlHandlerAction::Close) {
      if (active && !active->open)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigin,
                          "HANDLER was closed earlier in this script: " + alias};
      if (command.action == MySqlHandlerAction::Read) return {};
    } else if (active && active->open) {
      return Diagnostic{DiagnosticCode::DuplicateAlias, command.nameOrigin,
                        "HANDLER already has an open table or alias: " + alias};
    }
    if (alias.size() > 1024 || (!d->mysqlHandlers.count(key) && d->mysqlHandlers.size() >= 1024))
      return Diagnostic{DiagnosticCode::ResourceLimit, command.nameOrigin, "HANDLER context limit exceeded"};
    if (command.action == MySqlHandlerAction::Close) {
      d->mysqlHandlers[key] = {alias, {}, false};
    } else {
      auto name = command.name;
      if (name.size() == 1 && !q.context.database.empty()) name.insert(name.begin(), q.context.database);
      d->mysqlHandlers[key] = {alias, std::move(name), true};
    }
    return {};
  }
  if (q.ext().postgresCursor) {
    const auto &command = *q.ext().postgresCursor;
    using Action = PgCursorAction;
    if (command.action == Action::Close && command.all) {
      d->cursors.clear();
      d->cursorNamespaceComplete = true;
      return {};
    }
    const auto known = d->cursors.find(command.name);
    const bool used = known != d->cursors.end();
    const bool open = used && known->second.open;
    if (command.action == Action::Declare || command.action == Action::Close) {
      if (command.name.empty() || command.name.size() > 4096 ||
          (!used && d->cursors.size() >= 1024))
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "cursor declaration context limit exceeded"};
    }
    if (command.action == Action::Declare) {
      if (open)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is already declared: " + command.name};
      d->cursors[command.name] = {++d->cursorGeneration, true, command.hold == true, command.scroll};
      return {};
    }
    if (!open && (used || d->cursorNamespaceComplete))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is closed or undeclared: " + command.name};
    if (command.action == Action::Close) {
      d->cursors[command.name].open = false;
    } else if (open && known->second.scroll == PgCursorScroll::No) {
      const auto direction = command.direction;
      const bool movesBackwards = direction == PgCursorDirection::Prior ||
          (direction == PgCursorDirection::Backward && (!command.count || *command.count > 0)) ||
          ((direction == PgCursorDirection::Forward || direction == PgCursorDirection::Relative) &&
           command.count && *command.count < 0);
      if (movesBackwards)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor was declared NO SCROLL: " + command.name};
    }
    return {};
  }
  if (d->transactionStart && q.ext().postgresReindex && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL REINDEX form must run outside the active script transaction"};
  if (d->transactionStart && q.kind == StatementKind::Drop && q.ddl &&
      q.ddl->postgresIndexConcurrently && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "PostgreSQL DROP INDEX CONCURRENTLY must run outside the active script transaction"};
  if (q.ext().postgresPublication) return d->observePostgresPublication(*q.ext().postgresPublication, q.context);
  if (q.ext().spannerChangeStream) {
    if (d->transactionStart)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "Spanner change stream DDL requires execution outside an explicit transaction"};
    return d->observeSpannerChangeStream(*q.ext().spannerChangeStream, q.context);
  }
  if (q.ext().postgresSubscription) return d->observePostgresSubscription(*q.ext().postgresSubscription, q.context);
  if (d->transactionStart && q.ext().postgresCluster && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL CLUSTER form must run outside the active script transaction"};
  if (d->transactionStart && q.ext().postgresRepack && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL REPACK form must run outside the active script transaction"};
  if (d->transactionStart && q.ext().sqliteMaintenance && q.ext().sqliteMaintenance->action == SqliteMaintenanceAction::Vacuum)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "SQLite VACUUM must run outside the active script transaction"};
  if (q.role) {
    if (q.role->scope == RoleScope::Session)
      d->clearDeclarations();
    return {};
  }
  if (q.prepared) {
    const auto &command = *q.prepared;
    if (command.action == PreparedAction::ExecuteImmediate) {
      if (!command.preservesHandles) invalidate();
      return {};
    }
    const bool postgres = dialectScriptTraits(d->dialect).isPostgres;
    if (postgres && command.action == PreparedAction::Deallocate && command.all) {
      d->prepared.clear();
      d->preparedNamespaceComplete = true;
      return {};
    }
    const bool caseSensitive = postgres || dialectScriptTraits(d->dialect).isTrino;
    const auto name = caseSensitive ? command.name : fold(command.name);
    const auto known = d->prepared.find(name);
    if (name.empty() || name.size() > 4096 ||
        (known == d->prepared.end() && d->prepared.size() >= 1024))
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "prepared statement context limit exceeded"};
    if (command.action == PreparedAction::Prepare) {
      if (postgres && known != d->prepared.end() && known->second.allocated)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement already exists: " + name};
      d->prepared[name] = {true, command.parameterCount, command.preservesHandles};
    } else {
      if (caseSensitive)
        if (auto error = checkPreparedCall(q, known != d->prepared.end() && known->second.allocated,
                known != d->prepared.end() || d->preparedNamespaceComplete,
                known != d->prepared.end() ? known->second.parameters : std::nullopt))
          return error;
      if (known != d->prepared.end() && !known->second.allocated)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement has been deallocated: " + command.name};
      if (command.action == PreparedAction::Deallocate) {
        d->prepared[name] = {false, {}};
      } else if (command.action == PreparedAction::Execute) {
        if (known != d->prepared.end() && known->second.parameters &&
            *known->second.parameters != command.arguments.size())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "EXECUTE USING argument count does not match the prepared statement"};
        // A runtime statement may execute DDL or invoke a procedure that
        // alters the session's prepared statements.
        if (caseSensitive || (known != d->prepared.end() && known->second.preservesHandles))
          d->clearDeclarations();
        else
          invalidate();
      }
    }
    return {};
  }
  if (q.transaction) {
    const auto &control = *q.transaction;
    if (program.sourceExtension == SqlExtension::CockroachDb) {
      auto &snapshot = d->names.cockroachTransactionTimestamp;
      if (control.access == TransactionAccess::ReadWrite && snapshot)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "a CockroachDB historical transaction cannot switch to READ WRITE"};
      if (control.cockroachTimestamp) {
        // Standalone SET TRANSACTION modifies that statement's implicit
        // transaction only. It cannot affect the next standalone query.
        if (control.action == TransactionAction::Begin || d->transactionStart || snapshot) {
          const auto &time = q.expressions.at(control.cockroachTimestamp);
          snapshot = std::make_shared<const std::string>(fixedCockroachTimestamp(time).value_or(std::string{}));
        }
      }
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        snapshot.reset();
    }
    const bool tracked = dialectTransactionTraits(d->dialect).tracksTransactionScriptState;
    if (!tracked) {
      if (control.release == TransactionEndOption::Yes)
        invalidate();
      else if (!tiDbHistoricalRead(initialTiDbRead) &&
               (control.action == TransactionAction::Rollback || control.action == TransactionAction::RollbackTo ||
                control.action == TransactionAction::NamedRollback))
        d->clearDeclarations(dialectScriptTraits(d->dialect).isMySql);
      return {};
    }
    switch (control.action) {
    case TransactionAction::Begin:
      if (dialectScriptTraits(d->dialect).isInformix && d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Informix transaction is already active"};
      if (dialectScriptTraits(d->dialect).isMonetDb && d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB transaction is already active"};
      d->begin();
      break;
    case TransactionAction::Commit:
      for (auto &[name, cursor] : d->cursors) {
        (void)name;
        if (!cursor.held) cursor.open = false;
      }
      d->finish();
      if (control.chain == TransactionEndOption::Yes) d->begin();
      break;
    case TransactionAction::Rollback:
      if (d->transactionStart) {
        d->rewind(*d->transactionStart, program.sourceExtension == SqlExtension::YugabyteDb);
        d->finish();
      } else if (!dialectTransactionTraits(d->dialect).preservesStateOnUnmatchedRollback) {
        invalidate();
      }
      if (control.chain == TransactionEndOption::Yes) d->begin();
      break;
    case TransactionAction::Savepoint:
    case TransactionAction::RollbackTo:
    case TransactionAction::Release: {
      if (!control.name || control.name->size() > 4096)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "invalid or over-budget savepoint name"};
      const auto name=dialectScriptTraits(d->dialect).isSqlite?fold(*control.name):*control.name;
      if (control.action == TransactionAction::Savepoint) {
        if (d->savepoints.size() >= 128)
          return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script savepoint limit exceeded"};
        if (dialectScriptTraits(d->dialect).isSqlite) d->begin(true);
        if (d->transactionStart) d->savepoints.push_back({name, d->checkpoint()});
        break;
      }
      const auto found = std::find_if(d->savepoints.rbegin(), d->savepoints.rend(),
                                     [&](const auto &point) { return point.name == name; });
      if (found == d->savepoints.rend()) {
        // H2 DDL is already committed even if the savepoint is session-local.
        if (!dialectScriptTraits(d->dialect).isH2) invalidate();
        break;
      }
      if (control.action == TransactionAction::RollbackTo) {
        d->rewind(found->checkpoint, program.sourceExtension == SqlExtension::YugabyteDb);
        d->savepoints.erase(found.base(), d->savepoints.end());
      } else {
        d->savepoints.erase(std::prev(found.base()), d->savepoints.end());
        if (d->startsWithSavepoint && d->savepoints.empty()) d->finish();
      }
      break;
    }
    case TransactionAction::SetConstraintTiming:
      if (!d->transactionStart || !control.constraintsDeferred) break;
      for (const auto &name : control.constraintNames) {
        std::string_view schema;
        if (name.size() == 2) schema = name.front();
        else if (q.context.postgresSearchPath && q.context.postgresSearchPath->size() == 1)
          schema = q.context.postgresSearchPath->front().name;
        if (schema.empty() || schema == "$user") continue;
        for (const auto &[key, relation] : d->relations) {
          if (key.schema != schema || (!q.context.database.empty() && key.database != q.context.database) ||
              relation.state != State::Present || !relation.table.auroraDsqlConstraints) continue;
          for (const auto &constraint : *relation.table.auroraDsqlConstraints)
            if (constraint.name == name.back() &&
                (constraint.kind != ConstraintKind::ForeignKey || !constraint.deferrable)) {
              d->auroraDsqlWork.rejected = true;
              return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                                "SET CONSTRAINTS requires a deferrable foreign key: " + name.back()};
            }
        }
      }
      break;
    case TransactionAction::SetCharacteristics:
      break;
    case TransactionAction::SetSnapshot:
    case TransactionAction::OracleSet:
    case TransactionAction::NamedRollback:
      invalidate();
      break;
    }
    return {};
  }
  if (q.ext().postgresRole) return d->observePostgresRole(*q.ext().postgresRole);
  if (q.ext().mySqlAccount) return d->observeMySqlAccounts(*q.ext().mySqlAccount, q.origin);
  if (q.ext().mySqlReplication && q.ext().mySqlReplication->action == MySqlReplicationAction::FlushPrivileges) {
    d->forgetMySqlAccounts();
    return {};
  }
  if (q.ext().oracleStorage) {
    using Action = OracleStorageAction;
    using Space = OracleStorageKind;
    const auto &storage = *q.ext().oracleStorage;
    if (!storage.name) return {}; // ALTER DATABASE DATAFILE/TEMPFILE references a file directly.
    const auto &name = *storage.name;
    const auto action = storage.action;
    auto &spaces = d->oracleTablespaces;
    const auto found = spaces.find(name);
    const bool known = found != spaces.end();
    const bool present = known && found->second.has_value();
    const auto error = [&](std::string message, DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
      return Diagnostic{code, storage.origin, std::move(message)};
    };
    const auto record = [&](const std::string &key, std::optional<Impl::OracleTablespace> entry) -> std::optional<Diagnostic> {
      if (!spaces.count(key) && (spaces.size() >= 4096 || key.size() > 1024))
        return error("script Oracle tablespaces exceed the object/name limit", DiagnosticCode::ResourceLimit);
      spaces.insert_or_assign(key, entry);
      return {};
    };
    if (action == Action::Create) {
      if (present && !storage.guarded) return error("Oracle tablespace already exists in this script: " + name, DiagnosticCode::DuplicateAlias);
      // Existing storage settings are unknown when a guarded CREATE may do nothing.
      if (storage.guarded && (!known || present)) return {};
      return record(name, Impl::OracleTablespace{storage.kind, storage.bigfile});
    }
    if (known && !present) {
      if (!storage.guarded) return error("Oracle tablespace was dropped earlier in this script: " + name);
      return {};
    }
    if (action == Action::Drop) return record(name, std::nullopt);
    if (action == Action::Rename && storage.rename && *storage.rename != name) {
      const auto destination = spaces.find(*storage.rename);
      if (destination != spaces.end() && destination->second)
        return error("Oracle tablespace already exists in this script: " + *storage.rename, DiagnosticCode::DuplicateAlias);
      if (!present && storage.guarded) return {};
      if (!present) {
        if (auto problem = record(name, std::nullopt)) return problem;
        spaces.erase(*storage.rename); // The source layout was not known.
        return {};
      }
      if (auto problem = record(*storage.rename, found->second)) return problem;
      return record(name, std::nullopt);
    }
    if (!present) return {};
    const auto &state = *found->second;
    const bool temporary = state.kind == Space::Temporary;
    if ((action == Action::AddFile || action == Action::DropFile) && storage.tempfile != temporary)
      return error("Oracle file kind differs from the tablespace declared in this script");
    if ((action == Action::AddFile || action == Action::DropFile) && state.bigfile == true)
      return error("a BIGFILE tablespace cannot add or drop individual files");
    if ((action == Action::Resize || action == Action::Autoextend) && state.bigfile == false)
      return error("resize a SMALLFILE tablespace through ALTER DATABASE DATAFILE or TEMPFILE");
    if ((action == Action::Shrink || action == Action::Group || action == Action::DefaultTemporary) && !temporary)
      return error("this Oracle storage command requires a temporary tablespace");
    if ((action == Action::Logging || action == Action::DefaultPermanent) && state.kind != Space::Permanent)
      return error("this Oracle storage command requires a permanent tablespace");
    if (action == Action::Retention && state.kind != Space::Undo)
      return error("RETENTION requires an undo tablespace");
    return {};
  }
  if (q.ext().postgresEventTrigger) {
    using Action = PgEventTriggerAction;
    constexpr auto kind = CatalogObjectKind::EventTrigger;
    const auto &trigger = *q.ext().postgresEventTrigger;
    const auto identity = [&](const auto &name) { return d->objectKey(kind, q.context, {name}, {}); };
    const auto state = [&](const auto &key) -> std::optional<bool> {
      const auto found = d->objects.find(key);
      return found == d->objects.end() ? std::nullopt : std::optional{found->second.has_value()};
    };
    const auto origin = q.origin;
    const auto error = [&](std::string message) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    const auto primary = identity(trigger.name);
    const auto present = state(primary);
    if (trigger.action == Action::Create && present == true)
      return error("event trigger is already declared in this script");
    if (trigger.action != Action::Create && present == false) {
      if (trigger.guarded) return {};
      return error("event trigger was dropped or renamed earlier in this script");
    }
    const bool create = trigger.action == Action::Create;
    const bool drop = trigger.action == Action::Drop;
    if (!create && !drop && !trigger.rename) return {};
    std::optional<Impl::ObjectKey> renamed;
    if (trigger.rename) {
      renamed = identity(*trigger.rename);
      if (state(*renamed) == true || *trigger.rename == trigger.name)
        return error("event trigger rename destination already exists");
    }
    const auto charge = sizeof(primary) + sizeof(CatalogObjectDefinition) +
        2 * (q.context.database.size() + trigger.name.size() + (trigger.rename ? trigger.rename->size() : 0));
    if (d->objects.size() + !present.has_value() + (renamed && !state(*renamed).has_value()) > 4096 ||
        charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, origin, "script event triggers exceed the object/byte budget"};
    d->bytes += charge;
    if (!create) d->putObject(primary, std::nullopt);
    if (!drop) {
      const auto &name = trigger.rename ? *trigger.rename : trigger.name;
      d->putObject(renamed ? *renamed : primary,
                   CatalogObjectDefinition{kind, q.context.database, {}, name, {}, "PostgreSQL event trigger"});
    }
    return {};
  }
  if (q.ext().postgresForeignData) return d->observePostgresForeignData(q);
  if (q.ext().oracleDatabaseLink) {
    const auto &link = *q.ext().oracleDatabaseLink;
    using Action = OracleDatabaseLinkAction;
    using Mode = OracleDatabaseLinkMode;
    constexpr auto kind = CatalogObjectKind::DatabaseLink;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    // A private link belongs to the connected user even after CURRENT_SCHEMA changes.
    auto owner = q.context;
    if (d->oracleSessionSchema) owner.schema = d->names.schema;
    if (edb) owner.schema = link.publicLink ? "public" : std::string{};
    else if (link.publicLink) owner.schema = "PUBLIC";
    const auto key = d->objectKey(kind, owner, {link.name}, {});
    const auto found = d->objects.find(key);
    const bool known = found != d->objects.end();
    const bool present = known && found->second.has_value();
    const auto issue = [&](std::string message, SourceRange origin) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    if (link.action == Action::Create && present) {
      if (link.guarded) return {};
      return issue("this database link already exists in the script", link.nameOrigin);
    }
    if (link.action != Action::Create && known && !present) {
      if (link.guarded) return {};
      return issue("this database link was dropped earlier in the script", link.nameOrigin);
    }
    if (link.action == Action::Alter) {
      if (edb) return {};
      if (!present || !found->second->oracleDatabaseLinkState) return {};
      const auto &state = *found->second->oracleDatabaseLinkState;
      if (link.shared != state.shared)
        return issue("ALTER DATABASE LINK must preserve the link's SHARED mode", link.nameOrigin);
      if (!link.shared && link.mode == Mode::FixedUser) {
        if (state.mode == Mode::ConnectedUser || state.mode == Mode::CurrentUser)
          return issue("a connected-user or current-user database link has no stored password to change", link.nameOrigin);
        if (state.mode == Mode::FixedUser && link.connection->user != state.fixedUser)
          return issue("ALTER DATABASE LINK cannot change the fixed username", link.connection->origin);
      }
      if (link.authentication && link.authentication->password && !state.authenticationUser.empty() &&
          link.authentication->user != state.authenticationUser)
        return issue("ALTER SHARED DATABASE LINK cannot change the authentication username", link.authentication->origin);
      return {};
    }
    const auto &identity = std::get<1>(key);
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + sizeof(OracleDatabaseLinkState) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size()) +
        (link.connection ? link.connection->user.size() : 0) +
        (link.authentication ? link.authentication->user.size() : 0);
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script database links exceed the object/byte budget"};
    if (!edb) d->finish();
    d->bytes += charge;
    if (link.action == Action::Drop) {
      d->putObject(key, std::nullopt);
    } else {
      CatalogObjectDefinition object{kind, identity.database, identity.schema, link.name, {},
                                     edb ? "EDB database link" : "Oracle database link"};
      if (!link.guarded || known)
        object.oracleDatabaseLinkState = std::make_shared<OracleDatabaseLinkState>(OracleDatabaseLinkState{
            link.mode, link.shared, link.connection ? link.connection->user : std::string{},
            link.authentication ? link.authentication->user : std::string{}});
      d->putObject(key, std::move(object));
    }
    return {};
  }
  if (q.ext().oracleSynonym) {
    const auto &synonym = *q.ext().oracleSynonym;
    using Action = OracleSynonymAction;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (synonym.name.empty() || (synonym.action == Action::Create && synonym.target.empty()))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing synonym name or target"};
    auto name = synonym.publicSynonym ? std::vector<std::string>{edb ? "public" : "PUBLIC", synonym.name.back()}
                                     : synonym.name;
    if (edb && name.size() == 1) {
      if (synonym.action == Action::Create) {
        if (!q.context.schema.empty()) name.insert(name.begin(), q.context.schema);
        else if (q.context.postgresSearchPath || q.context.postgresSearchPathUnknown) return {};
      } else {
        for (const auto &schema : edbLookupSchemas(q.context)) {
          if (schema == "$user") return {};
          const std::vector<std::string> qualified{schema, name.front()};
          if (!findOracleSynonym(q.context, qualified)) continue;
          name = qualified;
          break;
        }
      }
    }
    constexpr auto kind = CatalogObjectKind::Synonym;
    const auto key = d->objectKey(kind, q.context, name, {});
    const auto found = d->objects.find(key);
    const bool known = found != d->objects.end();
    const bool present = known ? found->second.has_value() : edb && findOracleSynonym(q.context, name).has_value();
    if (synonym.action == Action::Create) {
      if (present && synonym.guarded) return {};
      if ((present && !synonym.replace) || ((edb || !synonym.publicSynonym) && findTable(q.context, name)))
        return Diagnostic{DiagnosticCode::DuplicateAlias, synonym.nameOrigin,
                          "an object with this synonym name already exists"};
    } else if (known && !present && !synonym.guarded) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, synonym.nameOrigin,
                        "the synonym was dropped earlier in this script"};
    }
    if (synonym.action != Action::Create && synonym.action != Action::Drop) return {};
    const auto &identity = std::get<1>(key);
    auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size());
    if (synonym.action == Action::Create) {
      charge += sizeof(OracleSynonymReference) + q.context.schema.size();
      for (const auto &part : synonym.target) charge += sizeof(part) + part.size();
    }
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script synonyms exceed the object/byte budget"};
    if (!edb) d->finish(); // Oracle synonym DDL commits separately from the current transaction.
    d->bytes += charge;
    if (synonym.action == Action::Drop) {
      d->putObject(key, std::nullopt);
      return {};
    }
    CatalogObjectDefinition object{kind, identity.database, identity.schema, synonym.name.back(), {},
                                   edb ? "EDB synonym" : "Oracle synonym"};
    if (!synonym.guarded || known) {
      auto reference = std::make_shared<OracleSynonymReference>();
      reference->target = synonym.target;
      if (reference->target.size() == 1) {
        auto schema = q.context.schema;
        if (edb && synonym.databaseLink.empty()) {
          if (const auto relation = findTable(q.context, reference->target)) schema = relation->schema;
        }
        reference->target.insert(reference->target.begin(), std::move(schema));
      }
      reference->remote = !synonym.databaseLink.empty();
      object.oracleSynonym = std::move(reference);
    }
    d->putObject(key, std::move(object));
    return {};
  }
  if (q.ext().postgresExtension) {
    if (!postgresExtensionMembershipOnly(q.ext().postgresExtension->action)) d->inherited = false;
    return {};
  }
  if (q.kind == StatementKind::Call) {
    invalidate();
    return {};
  }
  if (q.package) {
    const auto &package = *q.package;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (package.drop && package.bodyOnly) {
      if (!edb) d->finish();
      return {}; // A body drop keeps the public specification and its declarations.
    }
    const auto owner = d->key(q.context, package.name);
    auto charge = sizeof(Key) + owner.database.size() + owner.schema.size() + owner.name.size();
    Impl::Package declared;
    for (const auto &member : package.declarations) {
      const bool procedure = member.kind == PackageDeclarationKind::Procedure;
      if (!procedure && member.kind != PackageDeclarationKind::Function) {
        if ((edb || dialectScriptTraits(d->dialect).isOracle) && (member.kind == PackageDeclarationKind::Variable || member.kind == PackageDeclarationKind::Constant)) {
          charge += sizeof(PackageVariableDefinition) + member.name.size() + typeSyntaxBytes(member.type);
          if (declared.variables.size() >= 4096 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script package variable budget exceeded"};
          declared.variables.push_back({member.name, member.type, member.kind == PackageDeclarationKind::Constant});
        } else if ((edb || dialectScriptTraits(d->dialect).isOracle) && (member.kind == PackageDeclarationKind::RecordType ||
                          member.kind == PackageDeclarationKind::RefCursorType)) {
          charge += sizeof(PackageTypeDefinition) + member.name.size();
          if (member.cursorResult) charge += typeSyntaxBytes(*member.cursorResult);
          for (const auto &field : member.recordFields)
            charge += sizeof(field) + field.name.size() + typeSyntaxBytes(field.type);
          if (declared.types.size() >= 4096 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script EDB package type budget exceeded"};
          auto &definition = declared.types.emplace_back(member);
          for (auto &field : definition.recordFields) {
            field.catalogDefault = field.initializer != 0;
            field.initializer = 0;
          }
        }
        continue;
      }
      RoutineDefinition routine{owner.database, owner.schema, member.name,
                                member.parameters.size(), member.parameters.size(), procedure};
      routine.packageName = owner.name;
      routine.kind = procedure ? RoutineKind::Procedure : RoutineKind::Scalar;
      if (member.oracleSqlMacro) routine.oracleSqlMacro = member.oracleSqlMacro->kind;
      routine.resultType = typeCategory(member.type.name, d->dialect);
      if (!procedure)
        routine.sqlType = std::make_shared<const SqlType>(
            resolveDeclaredType(member.type, program.sourceProfile(), TypeUse::Signature).type);
      auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
      charge += sizeof(RoutineDefinition) + member.name.size() + routine.packageName.size() +
                owner.database.size() + owner.schema.size() + typeSyntaxBytes(member.type);
      for (const auto &parameter : member.parameters) {
        if (parameter.defaultValue) --routine.minArguments;
        auto &formal = parameters->emplace_back(RoutineFormalParameter{parameter.name, parameter.defaultValue != 0});
        if (program.sourceExtension == SqlExtension::Dameng) {
          formal.damengMode = parameter.mode;
          if (!parameter.type.name.empty()) formal.typeName = parameter.type.name.back();
          charge += formal.typeName.size();
        }
        if (routine.oracleSqlMacro && parameter.type.anchor == TypeAnchor::None)
          formal.oracleMacroOperand = oracleMacroOperandKind(parameter.type.name);
        charge += sizeof(RoutineFormalParameter) + parameter.name.size();
      }
      routine.parameters = std::move(parameters);
      declared.routines.push_back(std::move(routine));
      if (declared.routines.size() >= 1024 || charge > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package signature budget exceeded"};
    }
    if ((d->packages.size() >= 1024 && !d->packages.count(owner)) ||
        charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package declaration budget exceeded"};
    if (!edb) d->finish(); // Oracle package DDL implicitly commits.
    if (d->transactionStart) d->remember(d->packages, d->packageUndo, owner);
    d->packages.insert_or_assign(owner, std::move(declared));
    if (!package.bodyOnly) d->staleOracleSignatures.erase({owner, OracleRoutineObject::Package});
    d->bytes += charge;
    const Impl::ObjectKey object{CatalogObjectKind::Package, owner, {}};
    if (package.drop) d->putObject(object, {});
    else d->putObject(object, CatalogObjectDefinition{CatalogObjectKind::Package,
        owner.database, owner.schema, owner.name, {}, edb ? "SPL package" : "PL/SQL package"});
    return {};
  }
  if (const auto &partition = q.ext().sqlServerPartitionDdl) {
    using Action = SqlServerPartitionAction;
    constexpr auto function = CatalogObjectKind::PartitionFunction;
    constexpr auto scheme = CatalogObjectKind::PartitionScheme;
    const auto kind = sqlServerPartitionSchemeAction(partition->action) ? scheme : function;
    const auto identity = d->objectKey(kind, q.context, {partition->name}, {});
    const auto previous = d->objects.find(identity);
    const bool known = previous != d->objects.end();
    const bool present = known && previous->second.has_value();
    if (q.kind == StatementKind::Create && present)
      return Diagnostic{DiagnosticCode::DuplicateAlias, partition->nameOrigin,
                        "SQL Server partition object already exists in this script"};
    if (q.kind != StatementKind::Create && known && !present)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                        "SQL Server partition object has already been dropped in this script"};
    if (partition->action == Action::DropScheme) {
      const auto &key = std::get<1>(identity);
      for (const auto &[table, relation] : d->relations)
        if (table.database == key.database && relation.state == State::Present &&
            relation.table.sqlServerPartitionScheme &&
            columnNameEquals(*relation.table.sqlServerPartitionScheme, partition->name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                            "a table in this script still uses this partition scheme"};
    }
    if (partition->action == Action::DropFunction) {
      const auto &key = std::get<1>(identity);
      for (const auto &[dependent, definition] : d->objects)
        if (std::get<0>(dependent) == scheme && std::get<1>(dependent).database == key.database &&
            definition && columnNameEquals(definition->parent, partition->name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                            "a partition scheme in this script still references this function"};
    }
    if (partition->action == Action::CreateScheme) {
      const auto input = d->objects.find(d->objectKey(function, q.context, {*partition->function}, {}));
      if (input != d->objects.end()) {
        if (!input->second)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                            "the partition function referenced by this scheme has been dropped"};
        const auto count = input->second->sqlServerPartitionCount;
        if (!partition->allFilegroups && count && partition->filegroups.size() < *count)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                            "the partition scheme needs at least one filegroup per partition"};
      }
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) +
        2 * partition->name.size() + 2 * q.context.database.size() +
        (partition->function ? partition->function->size() : 0);
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, partition->origin, "script partition context exceeds its budget"};
    if (q.kind == StatementKind::Drop) {
      d->putObject(identity, {});
    } else if (q.kind == StatementKind::Create) {
      const auto &key = std::get<1>(identity);
      CatalogObjectDefinition entry{kind, key.database, {}, partition->name, partition->function.value_or(""),
          kind == function ? "SQL Server partition function" : "SQL Server partition scheme"};
      if (kind == function) {
        entry.sqlServerPartitionCount = partition->boundaries.size() + 1;
        if (partition->parameterType)
          entry.sqlServerPartitionParameterType = std::make_shared<const SqlType>(
              resolveDeclaredType(*partition->parameterType, program.sourceProfile(q), TypeUse::Declaration).type);
      }
      d->putObject(identity, std::move(entry));
    } else if (kind == function && present && previous->second->sqlServerPartitionCount) {
      auto entry = *previous->second;
      auto &count = *entry.sqlServerPartitionCount;
      if (partition->action == Action::SplitFunction) {
        if (count == 15000)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function already has 15000 partitions"};
        ++count;
      } else {
        if (count <= 1)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function has no boundary to merge"};
        --count;
      }
      d->putObject(identity, std::move(entry));
    } else return {};
    d->bytes += charge;
    return {};
  }
  if (q.ext().sqlServerCreateStatistics || !q.ext().sqlServerDropStatistics.empty()) {
    const auto count = q.ext().sqlServerCreateStatistics ? 1 : q.ext().sqlServerDropStatistics.size();
    if (count > 1024 || d->objects.size() > 1024 - count)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds object budget"};
    struct Change {
      Impl::ObjectKey key;
      std::optional<CatalogObjectDefinition> object;
    };
    std::vector<Change> changes;
    std::size_t charge = 0;
    const auto record = [&](const std::vector<std::string> &table, const std::string &name, bool create) {
      auto relation = d->key(q.context, table);
      if (const auto resolved = findTable(q.context, table))
        relation = d->key({resolved->database, resolved->schema, d->dialect}, {resolved->name});
      auto key = d->key({relation.database, relation.schema, d->dialect}, {name});
      constexpr auto kind = CatalogObjectKind::Statistic;
      charge += sizeof(Change) + 2 * (key.database.size() + key.schema.size() + name.size() + relation.name.size());
      Change change{{kind, key, relation.name}, {}};
      if (create)
        change.object = CatalogObjectDefinition{kind, key.database, key.schema, name, relation.name, "script declaration"};
      changes.push_back(std::move(change));
    };
    if (const auto &statistics = q.ext().sqlServerCreateStatistics)
      record(statistics->table, statistics->name, true);
    else
      for (const auto &target : q.ext().sqlServerDropStatistics)
        record(target.table, target.name, false);
    if (charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds byte budget"};
    for (auto &change : changes) d->putObject(std::move(change.key), std::move(change.object));
    d->bytes += charge;
    return {};
  }
  if (q.ext().oracleRoutineAlter) {
    const auto &alter = *q.ext().oracleRoutineAlter;
    if (alter.object == OracleRoutineObject::Trigger) return {};
    if (alter.compile && alter.part != OraclePackageCompilePart::Body &&
        (!alter.reuseSettings || std::any_of(alter.settings.begin(), alter.settings.end(), [](const auto &setting) {
          return setting.parameter == "PLSQL_CCFLAGS";
        }))) {
      // A new compiler environment can change conditional declarations.
      const auto identity = std::make_pair(d->key(q.context, alter.name), alter.object);
      if (!d->staleOracleSignatures.count(identity)) {
        const auto &key = identity.first;
        const auto charge = sizeof(identity) + 4 * sizeof(void *) + key.database.size() + key.schema.size() + key.name.size();
        if (d->staleOracleSignatures.size() >= 1024 || charge > 8 * 1024 * 1024 - d->bytes)
          return Diagnostic{DiagnosticCode::ResourceLimit, alter.nameOrigin, "script routine context exceeds its budget"};
        d->staleOracleSignatures.insert(identity);
        d->bytes += charge;
      }
      if (alter.object != OracleRoutineObject::Package) {
        const bool procedure = alter.object == OracleRoutineObject::Procedure;
        d->routines.erase(std::remove_if(d->routines.begin(), d->routines.end(), [&](const auto &routine) {
          if (!routine.packageName.empty() || routine.procedure != procedure) return false;
          const auto key = d->packageKey(routine.database, routine.schema, routine.name);
          const auto &target = identity.first;
          return key.database == target.database && key.schema == target.schema && key.name == target.name;
        }), d->routines.end());
      }
    }
    return {};
  }
  if (q.ext().druidIngestion && q.source && q.targetReference && !q.targetReference->name.empty()) {
    const auto &reference = q.targetReference->name;
    const auto identity = d->key(q.context, reference);
    auto table = d->output(program, q.source);
    const auto previous = findTable(q.context, reference);
    if (previous && previous->kindKnown && previous->kind != ObjectKind::Table)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Druid ingestion target must be a datasource"};
    if (q.ext().druidIngestion->overwrite != DruidOverwriteMode::All) {
      if (previous) {
        std::unordered_set<std::string_view> loaded;
        for (const auto &column : table.columns) loaded.insert(column.name);
        std::vector<ColumnDefinition> retained;
        for (const auto &column : previous->columns)
          if (!loaded.count(column.name)) retained.push_back(column);
        table.columns.insert(table.columns.end(), retained.begin(), retained.end());
        table.complete &= previous->complete;
        table.arityKnown &= previous->arityKnown;
      } else if (!tableLookupComplete(q.context, reference)) {
        table.complete = false;
        table.arityKnown = false;
      }
    }
    if (std::none_of(table.columns.begin(), table.columns.end(), [](const auto &column) { return column.name == "__time"; })) {
      SqlType timestamp;
      timestamp.family = TypeFamily::Timestamp;
      ColumnDefinition time{"__time", valueCategory(timestamp), std::make_shared<const SqlType>(std::move(timestamp))};
      table.columns.insert(table.columns.begin(), std::move(time));
    }
    table.database = identity.database;
    table.schema = identity.schema;
    table.name = identity.name;
    return d->put(identity, {State::Present, std::move(table)}, q.origin);
  }
  if (!q.ddl)
    return {};
  const auto &ddl = *q.ddl;
  if (dialectScriptTraits(d->dialect).isSqlServer && q.kind == StatementKind::Drop &&
      (ddl.object == ObjectKind::Function || ddl.object == ObjectKind::Procedure)) {
    const auto drop = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto key = d->key(q.context, name);
      RoutineDefinition entry;
      entry.database = key.database;
      entry.schema = key.schema;
      entry.name = key.name;
      entry.procedure = ddl.object == ObjectKind::Procedure;
      return d->recordRoutine(std::move(entry), true, q.origin);
    };
    if (ddl.names.empty()) return drop(ddl.name);
    for (const auto &name : ddl.names)
      if (auto diagnostic = drop(name)) return diagnostic;
    return {};
  }
  if (ddl.mySqlTablespace) return d->observeMySqlTablespace(q);
  if (syntaxDialectTraits(program.sourceProfile(q)).isNativeMySql && ddl.object == ObjectKind::Table) {
    const auto checkTablespace = [&](const std::string &name, SourceRange origin) -> std::optional<Diagnostic> {
      const auto existing = d->objects.find(d->objectKey(CatalogObjectKind::Tablespace, q.context, {name}, {}));
      if (existing != d->objects.end() && (!existing->second || existing->second->mySqlUndoActive.has_value()))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "an InnoDB table cannot use a dropped or undo tablespace"};
      return {};
    };
    if (q.kind == StatementKind::Create && !ddl.tablespace.empty())
      if (auto error = checkTablespace(ddl.tablespace, q.origin)) return error;
    for (const auto &action : ddl.actions)
      if (action.kind == AlterKind::MySqlSetTablespace && action.name)
        if (auto error = checkTablespace(*action.name, action.origin)) return error;
  }
  if (ddl.postgresPartitionLink && ddl.postgresPartitionLink->polarSkipConstraintValidation &&
      d->polarEffectiveSkipPartitionValidation == false)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, *ddl.postgresPartitionLink->polarSkipConstraintValidation,
                      "NOCHECK_CONSTRAINT requires polar_enable_skip_partition_constraint_check to be enabled"};
  if (ddl.object == ObjectKind::Type) {
    if (!dialectScriptTraits(d->dialect).isSqlServer) return d->observePostgresType(q, *this);
    if (ddl.name.empty() || (q.kind != StatementKind::Create && q.kind != StatementKind::Drop)) return {};
    auto typeContext = q.context;
    if (typeContext.schema.empty()) typeContext.schema = "dbo";
    const bool create = q.kind == StatementKind::Create;
    auto key = d->objectKey(CatalogObjectKind::Type, typeContext, ddl.name, {});
    if (!create)
      if (const auto type = findSqlServerType(typeContext, ddl.name))
        key = d->objectKey(CatalogObjectKind::Type, typeContext, {type->schema, type->name}, {});
    const auto existing = d->objects.find(key);
    if (existing != d->objects.end() && create == existing->second.has_value()) {
      if (!create && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
          create ? "table type already declared in this script" : "type already dropped in this script"};
    }
    const auto charge = sizeof(Impl::Objects::value_type) + 3 * (q.origin.end - q.origin.begin) +
        ddl.definitions.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    if ((existing == d->objects.end() && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table type context exceeds its budget"};
    std::optional<CatalogObjectDefinition> entry;
    if (create) {
      auto shape = sqlServerTableShape(q);
      shape.kind = ObjectKind::Type;
      shape.database = typeContext.database;
      shape.schema = ddl.name.size() == 2 ? ddl.name.front() : typeContext.schema;
      entry = CatalogObjectDefinition{CatalogObjectKind::Type, shape.database, shape.schema, shape.name,
                                      {}, "SQL Server table type"};
      entry->sqlServerTableType = std::make_shared<const TableDefinition>(std::move(shape));
    }
    d->putObject(std::move(key), std::move(entry));
    d->bytes += charge;
    return {};
  }
  if (ddl.duckDbMacro) return d->observeDuckDbMacro(program, q);
  constexpr auto tableGroup = CatalogObjectKind::TableGroup;
  if (ddl.object == ObjectKind::TableGroup && !ddl.name.empty()) {
    const auto key = d->objectKey(tableGroup, q.context, ddl.name, {});
    const auto entry = d->objects.find(key);
    const auto known = entry == d->objects.end() ? std::optional<bool>{} :
                                                   std::optional{entry->second.has_value()};
    const bool create = q.kind == StatementKind::Create;
    const bool drop = q.kind == StatementKind::Drop;
    if (create && known == true) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already created in this script"};
    }
    if (!create && known == false) {
      if (drop && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already dropped in this script"};
    }
    for (const auto &member : ddl.oceanBaseTableGroupMembers) {
      const auto relation = findTable(q.context, member.table);
      if (!relation && tableLookupComplete(q.context, member.table))
        return Diagnostic{DiagnosticCode::UnknownTable, member.origin, "table group member does not exist"};
      if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, member.origin, "table group members must be tables"};
    }
    if (!create && !drop) return {};
    const auto &name = ddl.name.back();
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((!known.has_value() && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table group context exceeds its budget"};
    d->bytes += charge;
    if (create) {
      d->putObject(key, CatalogObjectDefinition{tableGroup, {}, {}, name, {}, "OceanBase table group"});
    } else {
      d->putObject(key, std::nullopt);
    }
    return {};
  }
  for (const auto &option : ddl.distribution) {
    if (option.kind != DistributionOptionKind::TableGroup) continue;
    const auto *name = std::get_if<std::string>(&option.value);
    if (!name || name->empty()) continue;
    const auto entry = d->objects.find(d->objectKey(tableGroup, q.context, {*name}, {}));
    if (entry != d->objects.end() && !entry->second)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, option.origin, "table group already dropped in this script"};
  }
  const bool tableChanged = ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop ||
       q.kind == StatementKind::Truncate || q.kind == StatementKind::Rename);
  if (tableChanged && (program.sourceExtension == SqlExtension::SpannerPostgres || program.sourceExtension == SqlExtension::Spanner))
    if (const auto issue = d->spannerStreamDependency(q)) return issue;
  const bool indexChanged = ddl.object == ObjectKind::Index && !ddl.indexedTable.empty() &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Drop);
  if (!d->mysqlHandlers.empty() && (tableChanged || indexChanged)) {
    for (auto &[alias, handler] : d->mysqlHandlers) {
      (void)alias;
      if (!handler.open) continue;
      const auto source = d->key(q.context, handler.table);
      const auto affects = [&](const auto &target) {
        const auto key = d->key(q.context, target);
        return source.database == key.database && source.schema == key.schema && source.name == key.name;
      };
      if (indexChanged ? affects(ddl.indexedTable) :
          (!ddl.name.empty() && affects(ddl.name)) ||
          std::any_of(ddl.names.begin(), ddl.names.end(), affects) ||
          std::any_of(ddl.renames.begin(), ddl.renames.end(),
                      [&](const auto &rename) { return affects(rename.first); }))
        handler.open = false;
    }
  }
  if (ddl.athenaPartitionChange) return {};
  if (program.sourceExtension == SqlExtension::Dameng && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Drop || q.kind == StatementKind::Rename ||
       std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
         return action.kind == AlterKind::RenameTable;
       })))
    d->names.damengIdentityInsert.reset();
  if (ddl.definitions.size() > 8192 || ddl.columns.size() > 8192 ||
      ddl.actions.size() > 8192)
    return Diagnostic{DiagnosticCode::ResourceLimit, q.origin,
                      "script declaration column/action budget exceeded"};
  if (dialectScriptTraits(d->dialect).isPostgres &&
      ((usesCoreSqlGrammar(program.sourceExtension) &&
        (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema)) ||
       (program.sourceExtension == SqlExtension::OpenGauss && ddl.object == ObjectKind::Database)) &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop)) {
    if (!ddl.postgresNamespace || ddl.postgresNamespace->elements.empty() || ddl.name.empty())
      return d->observePostgresNamespace(q);
    const auto checkpoint = d->checkpoint();
    const bool standalone = !d->transactionStart;
    if (standalone) d->begin();
    auto error = d->observePostgresNamespace(q);
    for (const auto child : ddl.postgresNamespace->elements) {
      if (error) break;
      error = observe(program, child);
    }
    if (error) d->rewind(checkpoint);
    if (standalone) d->finish();
    return error;
  }
  if (dialectScriptTraits(d->dialect).isMonetDb && q.kind == StatementKind::Drop &&
      ddl.object == ObjectKind::Schema && !q.context.schema.empty() &&
      ((!ddl.name.empty() && d->canonical(ddl.name.back()) == d->canonical(q.context.schema)) ||
       std::any_of(ddl.names.begin(), ddl.names.end(), [&](const auto &name) {
         return !name.empty() && d->canonical(name.back()) == d->canonical(q.context.schema);
       })))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB cannot drop the current schema"};
  if (dialectScriptTraits(d->dialect).isH2 && ddl.object == ObjectKind::Schema && !ddl.name.empty()) {
    const auto schema = d->key(q.context, {ddl.name.back(), ""});
    const auto current = d->h2SchemaState(schema);
    const auto identity = d->objectKey(CatalogObjectKind::Schema, q.context, ddl.name, {});
    const bool create = q.kind == StatementKind::Create;
    if (create && current == State::Present) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema is already declared: " + ddl.name.back()};
    }
    if (create && ddl.ifNotExists && current == State::Unknown) return {};
    if (q.kind == StatementKind::Drop && current == State::Absent) {
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was already dropped: " + ddl.name.back()};
    }
    if (!create && q.kind != StatementKind::Drop) return {};
    const auto owns = [&](const Key &object) {
      return object.database == schema.database && object.schema == schema.schema;
    };
    if (!create && ddl.dropBehavior != DropBehavior::Cascade &&
        (std::any_of(d->relations.begin(), d->relations.end(), [&](const auto &relation) {
           return owns(relation.first) && relation.second.state == State::Present;
         }) || std::any_of(d->objects.begin(), d->objects.end(), [&](const auto &object) {
           return owns(std::get<1>(object.first)) && object.second.has_value();
         })))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DROP SCHEMA requires an empty schema or CASCADE"};
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + ddl.name.back().size() * 2;
    if ((current == State::Unknown && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "H2 schema catalog exceeds its budget"};
    d->bytes += charge;
    if (create) {
      d->putObject(identity, CatalogObjectDefinition{CatalogObjectKind::Schema, schema.database, {}, ddl.name.back()});
    } else {
      for (auto &[name, relation] : d->relations)
        if (owns(name)) relation = {State::Absent, {}};
      for (auto &[name, object] : d->objects)
        if (owns(std::get<1>(name))) object.reset();
      d->putObject(identity, std::nullopt);
    }
    return {};
  }
  if (dialectScriptTraits(d->dialect).isCnosDb && ddl.object == ObjectKind::Database && !ddl.name.empty()) {
    using Kind = CnosDbDatabaseOptionKind;
    const auto &name = ddl.name.back();
    const auto identity = d->objectKey(CatalogObjectKind::Database, q.context, {name}, {});
    const auto prior = d->objects.find(identity);
    const bool created = q.kind == StatementKind::Create;
    const bool dropped = q.kind == StatementKind::Drop;
    if (created && prior != d->objects.end() && prior->second) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database already exists: " + name};
    }
    if (!created && prior != d->objects.end() && !prior->second) {
      if (dropped && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database was dropped: " + name};
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((prior == d->objects.end() && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database declarations exceed the context budget"};
    if (dropped) {
      std::vector<Key> tables;
      const auto physical = d->canonical(name);
      auto required = charge;
      for (const auto &[key, entry] : d->relations) {
        if (key.database != physical || key.schema != q.context.schema || entry.state != State::Present) continue;
        tables.push_back(key);
        required += d->relationCharge(key, {State::Absent, {}});
      }
      if ((!tables.empty() && d->relations.size() >= 1024) || required > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database drop exceeds the context budget"};
      for (auto &key : tables)
        if (auto error = d->put(std::move(key), {State::Absent, {}}, q.origin)) return error;
      d->bytes += charge;
      d->putObject(identity, std::nullopt);
    } else {
      std::vector<CnosDbDatabaseOption> options;
      if (prior != d->objects.end() && prior->second && prior->second->cnosDbDatabaseOptions)
        options = *prior->second->cnosDbDatabaseOptions;
      for (const auto &option : ddl.cnosDbDatabaseOptions) {
        const auto previous = std::find_if(options.begin(), options.end(),
                                           [&](const auto &other) { return other.kind == option.kind; });
        if (previous == options.end()) options.push_back(option);
        else *previous = option;
      }
      const bool certainCreate = created && (!ddl.ifNotExists || (prior != d->objects.end() && !prior->second));
      if (certainCreate && std::none_of(options.begin(), options.end(),
                                       [](const auto &option) { return option.kind == Kind::Precision; }))
        options.push_back({Kind::Precision, CnosDbPrecision::Nanosecond, {}, {}, {}});
      if (created && !certainCreate) options.clear();
      std::size_t values = 0;
      for (const auto &option : options) {
        values += sizeof(option) + option.spelling.size();
        if (const auto *text = std::get_if<std::string>(&option.value)) values += text->size();
      }
      if (values > 8 * 1024 * 1024 - d->bytes - charge)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database options exceed the context budget"};
      d->bytes += charge + values;
      CatalogObjectDefinition object{CatalogObjectKind::Database, {}, q.context.schema, name};
      object.cnosDbDatabaseOptions = std::make_shared<const std::vector<CnosDbDatabaseOption>>(std::move(options));
      d->putObject(identity, std::move(object));
    }
    return {};
  }
  if (ddl.postgresTablespaceMove) return {}; // Selection can depend on server-side ownership.
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema) {
    if (dialectScriptTraits(d->dialect).isDb2) d->clearDeclarations();
    else invalidate();
    return {};
  }
  if (dialectScriptTraits(d->dialect).isH2 && !ddl.name.empty() && d->h2SchemaState(d->key(q.context,
      ddl.indexedTable.empty() ? ddl.name : ddl.indexedTable)) == State::Absent)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DDL targets a schema dropped earlier in this script"};
  if (dialectScriptTraits(d->dialect).isCassandra && ddl.object == ObjectKind::Table &&
      !ddl.name.empty() && d->cqlKeyspaceState(d->key(q.context, ddl.name).schema) == State::Absent)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL table belongs to a dropped keyspace"};
  if (q.context.db2SchemaUnknown) {
    const auto usesCurrent = [](const auto &name) { return name.size() == 1; };
    if (usesCurrent(ddl.name) || usesCurrent(ddl.indexedTable) ||
        std::any_of(ddl.names.begin(), ddl.names.end(), usesCurrent) ||
        std::any_of(ddl.renames.begin(), ddl.renames.end(), [&](const auto &rename) {
          return usesCurrent(rename.first);
        })) {
      d->clearDeclarations();
      return {};
    }
  }
  if (program.sourceExtension == SqlExtension::AuroraDsql && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter)) {
    const auto reference = [&](const auto &constraint) -> std::optional<Diagnostic> {
      if (constraint.kind != ConstraintKind::ForeignKey) return {};
      const auto child = d->key(q.context, ddl.name);
      const auto parent = d->key(q.context, constraint.referencedTable);
      if (q.kind == StatementKind::Create && !(child < parent) && !(parent < child)) {
        if (!ddl.likeTable.empty()) return {};
        for (const auto &name : constraint.referencedColumns)
          if (std::none_of(ddl.definitions.begin(), ddl.definitions.end(),
                           [&](const auto &column) { return column.name == name; }))
            return Diagnostic{DiagnosticCode::UnknownColumn, constraint.origin, "referenced column does not exist: " + name};
        return {};
      }
      const auto target = findTable(q.context, constraint.referencedTable);
      if (!target) {
        if (tableLookupComplete(q.context, constraint.referencedTable))
          return Diagnostic{DiagnosticCode::UnknownTable, constraint.origin, "referenced table does not exist"};
        return {};
      }
      if (target->kindKnown && target->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, constraint.origin, "foreign keys must reference a table"};
      if (constraint.referencedColumns.empty() && target->primaryKeyKnown &&
          target->primaryKey.size() != constraint.columns.size())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, constraint.origin,
                          "foreign key column count does not match the referenced primary key"};
      if (target->complete)
        for (const auto &name : constraint.referencedColumns)
          if (std::none_of(target->columns.begin(), target->columns.end(),
                           [&](const auto &column) { return column.name == name; }))
            return Diagnostic{DiagnosticCode::UnknownColumn, constraint.origin, "referenced column does not exist: " + name};
      return {};
    };
    for (const auto &constraint : ddl.constraints)
      if (auto error = reference(constraint)) return error;
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        if (auto error = reference(constraint)) return error;
    for (const auto &action : ddl.actions) {
      if (action.constraint)
        if (auto error = reference(*action.constraint)) return error;
      if (action.column)
        for (const auto &constraint : action.column->constraints)
          if (auto error = reference(constraint)) return error;
    }
  }
  if (ddl.auroraDsqlSequence && ddl.auroraDsqlSequence->ownedBy && !ddl.auroraDsqlSequence->ownedBy->empty()) {
    const auto &owner = *ddl.auroraDsqlSequence->ownedBy;
    const auto origin = ddl.auroraDsqlSequence->origin;
    const std::vector<std::string> tableName(owner.begin(), owner.end() - 1);
    if (const auto table = findTable(q.context, tableName)) {
      if (table->kindKnown && table->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence owner must be a table column"};
      if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
              [&](const auto &column) { return column.name == owner.back(); }))
        return Diagnostic{DiagnosticCode::UnknownColumn, origin, "sequence owner column does not exist: " + owner.back()};
      const auto sequenceSchema = d->key(q.context, ddl.name).schema;
      if (!table->schema.empty() && !sequenceSchema.empty() && table->schema != sequenceSchema)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence and owner table must be in the same schema"};
    } else if (tableLookupComplete(q.context, tableName)) {
      return Diagnostic{DiagnosticCode::UnknownTable, origin, "sequence owner table does not exist"};
    }
  }
  if(ddl.object==ObjectKind::Index || ddl.object==ObjectKind::Sequence) {
    if (ddl.cqlIndex && ddl.name.empty()) return {}; // The server selects the name.
    const auto kind = ddl.object==ObjectKind::Index ?
        CatalogObjectKind::Index : CatalogObjectKind::Sequence;
    const bool mariaSequence = dialectScriptTraits(d->dialect).isMariaDb && ddl.object == ObjectKind::Sequence;
    const bool h2Sequence = dialectScriptTraits(d->dialect).isH2 && ddl.object == ObjectKind::Sequence;
    std::shared_ptr<const SqlType> h2SequenceType;
    if (h2Sequence && q.kind == StatementKind::Create) {
      SqlType type;
      if (ddl.h2SequenceType) {
        const auto &syntax = *ddl.h2SequenceType;
        auto resolved = resolveDeclaredType(syntax, program.sourceProfile(q), TypeUse::Declaration);
        if (!resolved.error.empty())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, std::move(resolved.error)};
        type = std::move(resolved.type);
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Floating &&
              !((type.family == TypeFamily::Numeric || type.family == TypeFamily::Decimal) && type.scale.value_or(0) == 0)))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, "H2 requires an integral sequence domain"};
      } else if (program.sourceProfile(q).extension == SqlExtension::H2Oracle) {
        type.family = TypeFamily::Decimal;
        type.precision = 19;
        type.scale = 0;
      } else {
        type.family = TypeFamily::Integer;
        type.bits = 64;
        type.unsignedInteger = false;
      }
      type.nullability = Nullability::NotNull;
      h2SequenceType = std::make_shared<const SqlType>(std::move(type));
    }
    std::string detail = "script declaration";
    if (mariaSequence && (q.kind == StatementKind::Create || ddl.mariaDbSequenceType)) {
      const auto key = d->objectKey(kind, q.context, ddl.name, {});
      const auto prior = d->objects.find(key);
      const bool dropped = prior != d->objects.end() && !prior->second;
      if (q.kind == StatementKind::Create && ddl.ifNotExists && !dropped) {
        if (prior != d->objects.end() || findMariaDbSequenceType(q.context, ddl.name)) return {};
        detail.clear();
      } else {
        if (q.kind == StatementKind::Alter && ddl.ifExists &&
            (prior == d->objects.end() || !prior->second) && !findMariaDbSequenceType(q.context, ddl.name)) return {};
        detail = "bigint";
        if (ddl.mariaDbSequenceType) {
          const auto &type = *ddl.mariaDbSequenceType;
          detail = type.name.front();
          if (std::find(type.modifiers.begin(), type.modifiers.end(), "UNSIGNED") != type.modifiers.end())
            detail += " UNSIGNED";
        }
      }
    }
    auto put=[&](const std::vector<std::string> &name, bool present,
                 const std::vector<std::string> *owner = nullptr,
                 const std::vector<std::string> *renamedKeys = nullptr)->std::optional<Diagnostic>{
      const auto &host = owner ? *owner : ddl.indexedTable;
      auto objectContext=q.context;
      if (ddl.object == ObjectKind::Index && name.size() == 1 && !host.empty()) {
        if (auto table = findTable(q.context, host)) {
          objectContext = relationNamespace(q.context, d->dialect, table->database, table->schema);
        } else if (q.context.olapCatalogs) {
          const auto resolved = d->key(q.context, host);
          objectContext = relationNamespace(q.context, d->dialect, resolved.database, resolved.schema);
        } else if (host.size() >= 2) {
          objectContext.schema = host[host.size()-2];
          if ((d->cockroachIndexes || d->olapIndexes) && host.size() == 3) objectContext.database = host.front();
        }
      }
      auto key=d->key(objectContext,name);
      const auto parent = ddl.object == ObjectKind::Index && !host.empty() ? host.back() : std::string{};
      auto objectKey = d->objectKey(kind, objectContext, name, parent);
      std::size_t charge=sizeof(CatalogObjectDefinition)+sizeof(Key)+key.database.size()*2+key.schema.size()*2+key.name.size()*2+parent.size()*2+detail.size();
      std::vector<std::string> keys;
      if (isDorisGrammar(program.sourceExtension) && kind == CatalogObjectKind::Index) {
        // IF NOT EXISTS preserves the original keys. A missing entry in a
        // partial catalog, unlike a script tombstone, does not prove absence.
        const auto prior = d->objects.find(objectKey);
        if (prior != d->objects.end()) {
          if (present && prior->second) {
            if (ddl.ifNotExists) return {};
            return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "当前表已存在索引 " + key.name};
          }
          if (!present && !prior->second && !ddl.ifExists)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "当前表的索引已删除 " + key.name};
        } else if (present && ddl.ifNotExists && !name.empty() && !host.empty() && d->baseCurrent()) {
          const auto wanted = fold(name.back());
          const auto matches = [&](const auto &entry) { return fold(entry) == wanted; };
          if (!matchingTableObjects(q.context, host, kind, 1, matches).empty()) return {};
        }
      }
      if (dialectScriptTraits(d->dialect).isMonetDb && kind == CatalogObjectKind::Index) {
        const auto prior = d->objects.find(objectKey);
        if (present && prior != d->objects.end() && prior->second) {
          if (ddl.ifNotExists) return {};
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "MonetDB index already exists in this schema: " + key.name};
        }
        if (!present && prior != d->objects.end() && !prior->second) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB index was already dropped: " + key.name};
        }
        if (present) {
          for (const auto &entry : ddl.keys) {
            const auto &expression = q.expressions.at(entry.expression);
            if (expression.kind != ExprKind::Name || expression.name.size() != 1) continue;
            keys.push_back(expression.name.front());
            charge += sizeof(std::string) + keys.back().size();
          }
        }
      }
      if (ddl.cqlIndex) {
        const auto prior = d->objects.find(objectKey);
        if (present) {
          bool exists = prior != d->objects.end() && prior->second.has_value();
          if (!exists && prior == d->objects.end() && d->baseCurrent() && !d->cqlShadowsBase(key.schema)) {
            const auto original = d->base->listObjects(objectContext, kind, 1024);
            exists = std::any_of(original.begin(), original.end(), [&](const auto &object) {
              return object.schema == key.schema && object.name == key.name;
            });
          }
          if (exists) {
            if (ddl.ifNotExists) return {};
            return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "CQL index already exists in this keyspace: " + key.name};
          }
          for (const auto &target : ddl.cqlIndex->targets) {
            keys.push_back(target.column);
            charge += sizeof(std::string) + target.column.size();
          }
        } else if (prior != d->objects.end() && !prior->second) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL index was dropped earlier in this script: " + key.name};
        }
      }
      FunctionalColumns functional;
      const bool mysqlIndex = kind == CatalogObjectKind::Index && dialectScriptTraits(d->dialect).isMySql &&
                              program.sourceExtension == SqlExtension::None;
      if (present && mysqlIndex && !ddl.ifNotExists && !ddl.mysqlSpecialIndex) {
        functional = mysqlFunctionalColumns(q, ddl.keys);
        charge += functionalColumnBytes(functional);
      }
      if (renamedKeys) {
        for (const auto &column : *renamedKeys) charge += sizeof(std::string) + column.size();
        keys = *renamedKeys;
      } else if (present && ddl.object == ObjectKind::Index &&
                 (dialectScriptTraits(d->dialect).isSqlServer || d->cockroachIndexes || d->olapIndexes ||
                  (mysqlIndex && !ddl.mysqlSpecialIndex && !ddl.ifNotExists))) {
        for (const auto &entry : ddl.keys) {
          const auto &expression = q.expressions.at(entry.expression);
          if (entry.mysqlExpressionKey || expression.kind != ExprKind::Name || expression.name.size() != 1) { keys.clear(); break; }
          keys.push_back(expression.name.front());
          charge += sizeof(std::string) + keys.back().size();
        }
      }
      if(d->objects.size()>=1024 || charge>8*1024*1024-d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit,q.origin,"script object context budget exceeded"};
      d->bytes+=charge;
      if (present) {
        CatalogObjectDefinition object{kind, key.database, key.schema, name.empty() ? std::string{} : name.back(),
                                      parent, detail, std::move(keys)};
        object.mysqlFunctionalColumns = std::move(functional);
        if (h2Sequence) {
          object.schema = std::get<1>(objectKey).schema;
          object.h2SequenceType = h2SequenceType;
        }
        d->putObject(std::move(objectKey), std::move(object));
      } else d->putObject(std::move(objectKey), std::nullopt);
      return {};
    };
    if (h2Sequence) {
      const auto sequence = findH2Sequence(q.context, ddl.name);
      if (q.kind == StatementKind::Create) {
        if (ddl.ifNotExists && !sequence.dropped) return {};
        if (sequence.type)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is already declared"};
      } else if (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop) {
        if (sequence.dropped) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is absent from the script catalog"};
        }
        if (q.kind == StatementKind::Alter) return {};
      }
    }
    if (d->cockroachIndexes && ddl.object == ObjectKind::Index) {
      if (q.kind == StatementKind::Create) {
        if (ddl.name.empty()) return {}; // Name chosen by the server.
        if (ddl.ifNotExists && !ddl.indexedTable.empty()) {
          const auto matches = [&](const auto &entry) { return entry == ddl.name.back(); };
          if (!matchingTableObjects(q.context, ddl.indexedTable, kind, 1, matches).empty()) return {};
        }
      }
      if (ddl.cockroachIndex && !ddl.cockroachIndex->targets.empty()) {
        const auto &index = *ddl.cockroachIndex;
        const bool drop = q.kind == StatementKind::Drop;
        // Comments and visibility changes preserve the name and key order.
        if (!drop && (q.kind != StatementKind::Alter || !index.renameTo)) return {};
        if (index.targets.size() != (drop ? ddl.names.size() : 1u))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "索引操作的目标数量不一致"};
        // Resolve unqualified names once. Never erase every index of the
        // same name if the table cannot be inferred from the local catalog.
        std::map<Key, std::vector<std::string>> owners;
        if (std::any_of(index.targets.begin(), index.targets.end(), [](const auto &t) { return t.owner.empty(); })) {
          const auto candidates = listObjects(q.context, kind, 1025);
          if (candidates.size() <= 1024) {
            for (const auto &candidate : candidates) {
              if (candidate.parent.empty()) continue;
              const Key id{candidate.database, candidate.schema, candidate.name};
              auto [it, inserted] = owners.emplace(id, std::vector<std::string>{
                  candidate.database, candidate.schema, candidate.parent});
              if (!inserted && !it->second.empty() && it->second.back() != candidate.parent)
                it->second.clear();
            }
          }
        }
        const auto checkpoint = d->checkpoint();
        const bool standalone = !d->transactionStart;
        if (standalone) d->begin();
        std::optional<Diagnostic> error;
        for (std::size_t i = 0; i < index.targets.size() && !error; ++i) {
          const auto &name = drop ? ddl.names[i] : ddl.name;
          if (name.empty()) continue;
          auto owner = index.targets[i].owner;
          if (owner.empty()) {
            const auto known = owners.find(d->key(q.context, name));
            if (known == owners.end() || known->second.empty()) continue;
            owner = known->second;
          }
          std::vector<std::string> previousKeys;
          if (index.renameTo) {
            if (ddl.ifExists) {
              const auto matches = [&](const auto &entry) { return entry == name.back(); };
              if (matchingTableObjects(q.context, owner, kind, 1, matches).empty()) continue;
            }
            previousKeys = tableIndexKeys(q.context, owner, name.back());
          }
          error = put({name.back()}, false, &owner);
          if (!error && index.renameTo) error = put({*index.renameTo}, true, &owner, &previousKeys);
        }
        if (error) d->rewind(checkpoint);
        if (standalone) d->finish();
        return error;
      }
    }
    if(q.kind==StatementKind::Create)return put(ddl.name,true);
    if (q.kind == StatementKind::Alter && ddl.cubridSerialOwner) {
      const auto &owner = *ddl.cubridSerialOwner;
      if (d->key(q.context, ddl.name).schema == d->canonical(owner)) return {};
      const std::vector<std::string> destination{owner, ddl.name.back()};
      if (cubridSerialPresence(q.context, destination) == true)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "CUBRID target schema already has a SERIAL with this name"};
      const auto checkpoint = d->checkpoint();
      const bool standalone = !d->transactionStart;
      if (standalone) d->begin();
      auto error = put(ddl.name, false);
      if (!error) error = put(destination, true);
      if (error) d->rewind(checkpoint);
      if (standalone) d->finish();
      return error;
    }
    if (mariaSequence && q.kind == StatementKind::Alter && ddl.mariaDbSequenceType)
      return put(ddl.name, true);
    if(q.kind==StatementKind::Drop) {
      if(ddl.names.empty())return put(ddl.name,false);
      for(const auto &name:ddl.names)if(auto error=put(name,false))return error;
    }
    return {};
  }
  if (ddl.postgresRefresh) {
    const auto current = findTable(q.context, ddl.name);
    if (!current || current->kind != ObjectKind::MaterializedView) return {};
    auto table = *current;
    table.postgresMaterializedViewPopulated = ddl.postgresRefresh->withData.value_or(true);
    auto identity = d->key(q.context, {table.database, table.schema, table.name});
    const auto prior = d->relations.find(identity);
    const bool inheritsCatalog = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
    return d->put(std::move(identity), {State::Present, std::move(table), inheritsCatalog}, q.origin);
  }
  if (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::View &&
      ddl.object != ObjectKind::MaterializedView && ddl.object != ObjectKind::Projection)
    return {};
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
