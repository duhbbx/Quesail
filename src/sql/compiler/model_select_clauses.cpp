// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <functional>

namespace quesail::sql::compiler::model_detail {

void lowerSelectStatementHeader(
    Compilation &c, const SelectStatement &s, ModelSelect &m,
    const CatalogSnapshot *catalog, const NameResolutionContext &names,
    std::size_t loweringDepth,
    const std::function<const ExternalSymbol *(const std::vector<std::string> &)> &findLocal) {
    m.kind = s.kind;
    if (const auto *compat = s.ext<SynapseCompatibility>())
      m.setExt<SynapseCompatibility>(*compat);
    if (const auto *pinotOpts = s.ext<PinotQueryOptions>())
      m.setExt<PinotQueryOptions>(*pinotOpts);
    m.clickHouseSettings = s.clickHouseSettings;
    m.clickHouseOutput = s.clickHouseOutput;
    if (s.drillCommand) {
      const auto &command = *s.drillCommand;
      auto workspace = qualified(c, command.workspace);
      for (auto &part : workspace)
        part = canonicalIdentifier(referenceEngineDialect(CoreReferenceEngine::Postgres), std::move(part), false);
      m.drillCommand = BasicDrillCommand<std::vector<std::string>>{
          command.kind, std::move(workspace), command.pattern, command.origin, command.quoting};
    }
    if (s.ydbDeclaration) {
      const auto &declaration = *s.ydbDeclaration;
      m.ydbDeclaration = BasicYdbDeclaration<std::vector<std::string>>{
          declaration.name, lowerTypeSpec(c, declaration.type), declaration.optional,
          declaration.origin, declaration.nameOrigin};
    }
    m.mySqlQueryGroup = s.mySqlQueryGroup;
    m.mariaDbDual = s.mariaDbDual;
    if (m.mariaDbDual) {
      for (const auto &projection : s.projections) {
        const auto &value = syntaxExpr(c, projection.expression);
        if (value.kind == ExprKind::Star) {
          c.report(DiagnosticCode::InvalidQueryShape, value.range, "MariaDB DUAL does not expose table columns");
          break;
        }
      }
    }
    m.iotDbRead = s.iotDbRead;
    m.iotDbAlignedWrite = s.iotDbAlignedWrite;
    if (s.iotDbCommand) {
      auto native = std::make_shared<BasicIoTDbTreeCommand<std::string>>();
      native->kind = s.iotDbCommand->kind;
      native->withDatabase = s.iotDbCommand->withDatabase;
      for (const auto &path : s.iotDbCommand->paths)
        native->paths.push_back({qualified(c, path.parts), path.wildcards});
      m.iotDbCommand = std::move(native);
    }
    m.h2Explain = s.h2Explain;
    if (dialectSemanticTraits(c.dialect).isH2) {
      m.h2ActiveMode = c.options.extension;
      m.h2SetMode = s.h2SetMode;
      if (s.h2SetMode) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.mysqlNdbDisk) {
      const auto &source = *s.mysqlNdbDisk;
      auto command = std::make_shared<BasicMySqlNdbDiskCommand<std::string>>();
      command->object = source.object;
      command->operation = source.operation;
      command->name = identifier(c, source.name);
      if (source.logfileGroup) command->logfileGroup = identifier(c, *source.logfileGroup);
      command->file = source.file;
      command->engine = source.engine;
      command->comment = source.comment;
      command->parameters = source.parameters;
      command->dropFile = source.dropFile;
      command->wait = source.wait;
      command->nameOrigin = source.nameOrigin;
      command->fileOrigin = source.fileOrigin;
      command->logfileGroupOrigin = source.logfileGroupOrigin;
      m.mysqlNdbDisk = std::move(command);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    m.db2Explain = s.db2Explain;
    m.mysqlExplain = s.mysqlExplain;
    m.vitessExplain = s.vitessExplain;
    m.tiDbExplain = s.tiDbExplain;
    m.trinoExplain = s.trinoExplain;
    if (m.trinoExplain) {
      if (const auto error = trinoExplainError(*m.trinoExplain, c.options.extension); !error.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.trinoExplain->origin, std::string(error));
    }
    m.damengReadOnly = s.damengReadOnly;
    if (s.damengIdentityInsert) {
      const auto &command = *s.damengIdentityInsert;
      const auto table = qualified(c, command.table);
      const auto found = catalog ? catalog->findTable(names, table) : std::nullopt;
      if (found && (found->kind != ObjectKind::Table ||
                    (found->damengGeneratedColumn && found->damengGeneratedColumn->kind != IdentityKind::Identity)))
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "SET IDENTITY_INSERT requires a table with an identity column");
      if (!found && catalog && catalog->tableLookupComplete(names, table))
        c.report(DiagnosticCode::UnknownTable, command.origin, "IDENTITY_INSERT target is not in the catalog");
      const SourceRange tblOrigin = !command.table.empty()
          ? SourceRange{command.table.front().range.begin, command.table.back().range.end} : SourceRange{};
      m.damengIdentityInsert = BasicDamengIdentityInsert<std::vector<std::string>>{
          table, command.enabled, command.replaceNull, command.origin, tblOrigin};
    }
    if (s.damengExplain) {
      const auto &command = *s.damengExplain;
      auto &lowered = m.damengExplain.emplace();
      lowered.structured = command.structured;
      lowered.origin = command.origin;
      if (command.planName) lowered.planName = identifier(c, *command.planName);
      if (s.source && command.structured && syntaxQuery(c, s.source).kind == StatementKind::Merge)
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "Dameng MERGE requires the text EXPLAIN form");
    }
    if (s.oceanBaseExplain) {
      const auto &command = *s.oceanBaseExplain;
      m.oceanBaseExplain = BasicOceanBaseExplain<std::vector<std::string>>{
          command.mode, command.pretty, qualified(c, command.into), command.statementId, command.origin};
    }
    m.cockroachExplain = s.cockroachExplain;
    m.h2TableCall = s.h2TableCall;
    m.postgresExplain = s.postgresExplain;
    if (s.postgresCursor) {
      const auto &syntax = *s.postgresCursor;
      auto cursor = std::make_shared<ModelPgCursor>();
      cursor->action = syntax.action;
      if (syntax.action != PgCursorAction::Close || !syntax.all)
        cursor->name = identifier(c, syntax.name);
      cursor->sensitivity = syntax.sensitivity;
      cursor->scroll = syntax.scroll;
      cursor->direction = syntax.direction;
      cursor->hold = syntax.hold;
      cursor->count = syntax.count;
      cursor->all = syntax.all;
      cursor->binary = syntax.binary;
      m.postgresCursor = std::move(cursor);
    }
    if (const auto &syntax = s.sqlServerCursor) {
      auto target = std::make_shared<ModelSqlServerCursor>();
      target->action = syntax->action;
      target->reference = syntax->reference;
      target->name = identifier(c, syntax->name);
      target->nameOrigin = syntax->name.range;
      target->scope = syntax->scope;
      target->scroll = syntax->scroll;
      target->storage = syntax->storage;
      target->access = syntax->access;
      target->tail = syntax->tail;
      target->insensitive = syntax->insensitive;
      target->isoScroll = syntax->isoScroll;
      target->typeWarning = syntax->typeWarning;
      target->fetch = syntax->fetch;
      target->offset = syntax->offset;
      const auto local = [&](std::string_view spelling) -> std::uint32_t {
        for (const auto &symbol : c.names.localSymbols())
          if (symbol.name.size() == 1 && asciiUpper(symbol.name.front()) == asciiUpper(spelling))
            return symbol.symbol;
        return 0;
      };
      if (target->reference == CursorReferenceKind::Variable) target->localSymbol = local(target->name);
      if (syntax->offsetVariable) {
        target->offsetVariable = identifier(c, *syntax->offsetVariable);
        target->offsetSymbol = local(*target->offsetVariable);
        target->offsetOrigin = syntax->offsetVariable->range;
      }
      for (const auto &destination : syntax->destinations) {
        target->destinations.push_back(identifier(c, destination));
        target->destinationSymbols.push_back(local(target->destinations.back()));
        target->destinationOrigins.push_back(destination.range);
      }
      for (const auto &column : syntax->updateColumns) {
        target->updateColumns.push_back(qualified(c, column));
        target->updateOrigins.push_back({column.front().range.begin, column.back().range.end});
      }
      m.sqlServerCursor = std::move(target);
    }
    m.fixedJoinOrder = s.fixedJoinOrder;
    m.oracleSession = s.oracleSession;
    m.oracleCloseLink = s.oracleCloseLink;
    m.sqlServerSet = s.sqlServerSet;
    if (m.sqlServerSet) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.db2Schema = s.db2Schema;
    m.db2zStorage = s.db2zStorage;
    if (m.db2Schema && isDb2ForI(c.options.extension) &&
        m.db2Schema->kind != Db2SchemaValueKind::Default && m.db2Schema->value == "*LIBL")
      c.report(DiagnosticCode::InvalidQueryShape, m.db2Schema->origin,
               "SET SCHEMA DEFAULT selects the IBM i library list");
    m.postgresSearchPath = s.postgresSearchPath;
    m.informixDatabaseSession = s.informixDatabaseSession;
    if (m.informixDatabaseSession) m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.olapRefresh) {
      const auto &input = *s.olapRefresh;
      auto refresh = std::make_shared<BasicOlapRefresh<std::vector<std::string>>>();
      refresh->kind = input.kind;
      refresh->target = qualified(c, input.target);
      refresh->invalidCache = input.invalidCache;
      refresh->policyRange = input.policyRange;
      refresh->partitions = input.partitions;
      refresh->origin = input.origin;
      m.olapRefresh = std::move(refresh);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.olapNamespace = s.olapNamespace;
    if (m.olapNamespace) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.useSchema) {
      m.useSchema = identifier(c, *s.useSchema);
      if (dialectSemanticTraits(c.dialect).isH2 || dialectSemanticTraits(c.dialect).isMonetDb || dialectSemanticTraits(c.dialect).isSqlServer ||
          dialectSemanticTraits({c.dialect, c.options.extension}).isNativeMySql)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.kind == StatementKind::UseSchema && dialectSemanticTraits(c.dialect).isDerby)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.vitessTarget) m.vitessTarget = lowerVitessTarget(c, *s.vitessTarget);
    if (s.vitessVSchema) {
      m.vitessVSchema = lowerVitessVSchema(c, *s.vitessVSchema);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.postgresRuntimeSetting = s.postgresRuntimeSetting;
    if (m.postgresRuntimeSetting && m.postgresRuntimeSetting->system)
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.postgresNotification) {
      const auto &syntax = *s.postgresNotification;
      auto notification = std::make_shared<BasicPgNotification<std::string>>();
      if (syntax.channel) notification->channel = identifier(c, *syntax.channel);
      notification->payload = syntax.payload;
      notification->payloadOrigin = syntax.payloadOrigin;
      m.postgresNotification = std::move(notification);
    }
    if (s.postgresRole) {
      m.postgresRole = std::make_shared<const ModelPgRole>(lowerPostgresRole(c, *s.postgresRole));
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleStorage) {
      const auto &source = *s.oracleStorage;
      auto storage = std::make_shared<ModelOracleStorage>();
      static_cast<OracleStorageOptions &>(*storage) = source;
      if (source.name) { storage->name = identifier(c, *source.name); storage->nameOrigin = source.name->range; }
      if (source.rename) storage->rename = identifier(c, *source.rename);
      if (source.group) storage->group = identifier(c, *source.group);
      m.oracleStorage = std::move(storage);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.postgresEventTrigger) {
      const auto &source = *s.postgresEventTrigger;
      auto trigger = std::make_shared<ModelPgEventTrigger>();
      static_cast<PgEventTriggerOptions &>(*trigger) = source;
      trigger->name = identifier(c, source.name);
      trigger->function = qualified(c, source.function);
      if (source.rename) trigger->rename = identifier(c, *source.rename);
      if (source.owner) {
        const auto &role = *source.owner;
        trigger->owner = BasicPgRoleReference<std::string>{role.kind, {}, role.origin};
        if (role.name) trigger->owner->name = identifier(c, *role.name);
      }
      if (!trigger->function.empty() && catalog) {
        const auto routines = catalog->findRoutines(names, trigger->function, false);
        if (!routines.empty() && std::none_of(routines.begin(), routines.end(), [](const auto &routine) {
              return routine.maxArguments == 0 &&
                  (routine.kind == RoutineKind::EventTriggerFunction || routine.kind == RoutineKind::Unknown);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, trigger->functionOrigin,
                   "event trigger callback must take no arguments and return event_trigger");
        if (routines.empty() && catalog->routineLookupComplete(names, trigger->function, false))
          c.report(DiagnosticCode::UnknownRoutine, trigger->functionOrigin,
                   "event trigger callback not found in the supplied catalog");
      }
      m.postgresEventTrigger = std::move(trigger);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.postgresForeignData) {
      const auto &source = *s.postgresForeignData;
      auto data = std::make_shared<ModelPgForeignData>();
      static_cast<PgForeignDataOptions &>(*data) = source;
      const auto name = [&](const auto &value) -> std::optional<std::string> {
        return value ? std::optional<std::string>{identifier(c, *value)} : std::nullopt;
      };
      const auto role = [&](const auto &value) -> std::optional<BasicPgRoleReference<std::string>> {
        return value ? std::optional{BasicPgRoleReference<std::string>{value->kind, name(value->name), value->origin}}
                     : std::nullopt;
      };
      const auto callback = [&](const auto &value) -> std::optional<std::vector<std::string>> {
        return value ? std::optional{qualified(c, *value)} : std::nullopt;
      };
      data->name = name(source.name);
      data->server = name(source.server);
      data->wrapper = name(source.wrapper);
      data->namespaceTarget = name(source.namespaceTarget);
      data->rename = name(source.rename);
      data->principal = role(source.principal);
      data->owner = role(source.owner);
      data->handler = callback(source.handler);
      data->validator = callback(source.validator);
      data->connection = callback(source.connection);
      for (const auto &table : source.tables) data->tables.push_back(identifier(c, table));
      m.postgresForeignData = std::move(data);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleDatabaseLink) {
      const auto &syntax = *s.oracleDatabaseLink;
      auto link = std::make_shared<ModelOracleDatabaseLink>();
      static_cast<OracleDatabaseLinkOptions &>(*link) = syntax;
      const auto lower = [&](const auto &identity) -> std::optional<ModelOracleDatabaseLink::Identity> {
        if (!identity) return {};
        return ModelOracleDatabaseLink::Identity{
            identity->password ? identifier(c, identity->user) : std::string{},
            identity->password, qualified(c, identity->credential), identity->origin};
      };
      link->connection = lower(syntax.connection);
      link->authentication = lower(syntax.authentication);
      if (syntax.edbOwner) {
        const auto &owner = *syntax.edbOwner;
        link->edbOwner = ModelOracleDatabaseLink::Owner{owner.kind,
            owner.name ? std::optional{identifier(c, *owner.name)} : std::nullopt, owner.origin};
      }
      m.oracleDatabaseLink = std::move(link);
      m.transactionEffect = c.options.extension == SqlExtension::EdbAdvancedServer
          ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    if (s.oracleSynonym) {
      const auto &syntax = *s.oracleSynonym;
      auto synonym = std::make_shared<ModelOracleSynonym>();
      synonym->action = syntax.action;
      synonym->name = qualified(c, syntax.name);
      synonym->target = qualified(c, syntax.target);
      synonym->databaseLink = qualified(c, syntax.databaseLink);
      const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
      if (!edb) for (auto &part : synonym->databaseLink) part = asciiUpper(part);
      synonym->newOwner = qualified(c, syntax.newOwner);
      synonym->nameOrigin = syntax.nameOrigin;
      synonym->targetOrigin = syntax.targetOrigin;
      synonym->sharing = syntax.sharing;
      synonym->editionable = syntax.editionable;
      synonym->publicSynonym = syntax.publicSynonym;
      synonym->replace = syntax.replace;
      synonym->guarded = syntax.guarded;
      synonym->force = syntax.force;
      if (!edb && synonym->action == OracleSynonymAction::Create && !synonym->publicSynonym &&
          synonym->databaseLink.empty() && !synonym->name.empty() && !synonym->target.empty()) {
        const auto owner = [&](const auto &parts) -> const std::string & {
          return parts.size() == 2 ? parts.front() : names.schema;
        };
        if (synonym->name.back() == synonym->target.back() && owner(synonym->name) == owner(synonym->target))
          c.report(DiagnosticCode::InvalidQueryShape, synonym->targetOrigin,
                   "an Oracle private synonym cannot name itself as its target");
      }
      m.oracleSynonym = std::move(synonym);
      m.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    m.postgresWalWait = s.postgresWalWait;
    m.mysqlSignal = s.mysqlSignal;
    if (m.mysqlSignal) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.mysqlSetTargets = s.mysqlSetTargets;
    m.mysqlLoadData = s.mysqlLoadData;
    if (m.mysqlLoadData) m.transactionEffect = TransactionEffect::Dynamic;
    m.mysqlFileOutput = s.mysqlFileOutput;
    if (m.mysqlFileOutput || s.mysqlSelectInto)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.mysqlSelectInto) {
      auto into = std::make_shared<MySqlSelectInto>(*s.mysqlSelectInto);
      for (auto &target : into->targets) {
        checkStop(c);
        if (target.userVariable) continue;
        const auto *symbol = findLocal(canonicalLocalName({target.name}, {c.dialect, c.options.extension}));
        if (!symbol || !symbol->symbol)
          c.report(DiagnosticCode::UnknownColumn, target.origin,
                   "undeclared procedural variable: " + target.name);
        else if (!symbol->writable || symbol->record)
          c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                   "SELECT INTO requires a writable scalar variable: " + target.name);
        else target.localSymbol = symbol->symbol;
      }
      m.mysqlSelectInto = std::move(into);
    }
    if (m.mysqlSetTargets) {
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      for (const auto &target : *m.mysqlSetTargets)
        if (target.kind != MySqlSetTargetKind::UserVariable && target.name.size() == 1 &&
            asciiUpper(target.name.front()) == "AUTOCOMMIT" &&
            (target.scope == MySqlSetScope::Implicit || target.scope == MySqlSetScope::Session))
          m.transactionEffect = TransactionEffect::Dynamic;
    }
    m.db2SetPath = s.db2SetPath;
    m.db2SetIsolation = s.db2SetIsolation;
    m.db2SetLockTimeout = s.db2SetLockTimeout;
    if (m.db2Schema || m.db2SetPath || m.db2SetIsolation || m.db2SetLockTimeout)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.firebirdSession = s.firebirdSession;
    if (m.firebirdSession)
      m.transactionEffect = std::holds_alternative<FirebirdSessionReset>(m.firebirdSession->action)
          ? TransactionEffect::Dynamic : TransactionEffect::NonTransactionalWithoutCommit;
    if (s.sqlServerTriggerMode) {
      const auto &syntax = *s.sqlServerTriggerMode;
      auto &mode = m.sqlServerTriggerMode.emplace();
      mode.enabled = syntax.enabled;
      mode.scope = syntax.scope;
      mode.relation = qualified(c, syntax.relation);
      if (catalog && !mode.relation.empty() && catalog->current() &&
          catalog->tableLookupComplete(names, mode.relation) && !catalog->findTable(names, mode.relation))
        c.report(DiagnosticCode::UnknownTable, {syntax.relation.front().range.begin, syntax.relation.back().range.end},
                 "SQL Server trigger target was not found in the supplied catalog");
      for (const auto &name : syntax.names) mode.names.push_back(qualified(c, name));
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleRoutineAlter) {
      const auto &syntax = *s.oracleRoutineAlter;
      auto &alter = m.oracleRoutineAlter.emplace();
      alter.object = syntax.object;
      alter.name = qualified(c, syntax.name);
      alter.nameOrigin = syntax.nameOrigin;
      alter.ifExists = syntax.ifExists;
      alter.compile = syntax.compile;
      alter.debug = syntax.debug;
      alter.reuseSettings = syntax.reuseSettings;
      alter.part = syntax.part;
      alter.editionable = syntax.editionable;
      alter.triggerEnabled = syntax.triggerEnabled;
      alter.settings = syntax.settings;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (!alter.ifExists && (alter.object == OracleRoutineObject::Function || alter.object == OracleRoutineObject::Procedure) &&
          catalog && catalog->current()) {
        const bool procedure = alter.object == OracleRoutineObject::Procedure;
        if (catalog->routineLookupComplete(names, alter.name, procedure) &&
            catalog->findRoutines(names, alter.name, procedure).empty())
          c.report(DiagnosticCode::UnknownRoutine, alter.nameOrigin, "standalone Oracle routine does not exist");
      }
    }
    if (s.transaction) {
      const auto &syntax = *s.transaction;
      auto &control = m.transaction.emplace();
      control.action = syntax.action;
      control.mode = syntax.mode;
      control.isolation = syntax.isolation;
      control.access = syntax.access;
      control.chain = syntax.chain;
      control.release = syntax.release;
      control.deferrable = syntax.deferrable;
      control.consistentSnapshot = syntax.consistentSnapshot;
      control.snapshotAtBegin = syntax.snapshotAtBegin;
      control.constraintsDeferred = syntax.constraintsDeferred;
      for (const auto &name : syntax.constraintNames) control.constraintNames.push_back(qualified(c, name));
      control.tiDbSnapshot = syntax.tiDbSnapshot;
      control.tiDbExplicitSession = syntax.tiDbExplicitSession;
      control.cockroachPriority = syntax.cockroachPriority;
      control.cockroachTimestamp = syntax.cockroachTimestamp;
      control.cockroachSnapshotOrigin = syntax.cockroachSnapshotOrigin;
      if (syntax.oracleRollbackSegment) control.oracleRollbackSegment = identifier(c, *syntax.oracleRollbackSegment);
      control.oracleTransactionName = syntax.oracleTransactionName;
      control.oracleNationalName = syntax.oracleNationalName;
      control.oracleOptionsRange = syntax.oracleOptionsRange;
      control.oracleTransactionNameRange = syntax.oracleTransactionNameRange;
      if (syntax.name) control.name = identifier(c, *syntax.name);
      if (dialectSemanticTraits(c.dialect).isMonetDb && control.access == TransactionAccess::ReadOnly)
        c.report(DiagnosticCode::InvalidQueryShape, s.range, "MonetDB does not support read-only transactions");
      m.transactionEffect = TransactionEffect::ExplicitControl;
    }
    m.role = s.role;
    if (m.role && m.role->scope == RoleScope::AccountDefault)
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    m.recursiveWith = s.recursiveWith;
    m.tableQuery = s.tableQuery;
    m.valuesQuery = s.valuesQuery;
    m.db2Read = s.db2Read;
    if (s.derbyCursor) {
      const auto &written = *s.derbyCursor;
      auto &cursor = m.derbyCursor.emplace();
      cursor.mode = written.mode;
      cursor.isolation = written.isolation;
      cursor.origin = written.origin;
      for (const auto &column : written.columns) cursor.columns.push_back(identifier(c, column));
    }
    m.sapAseIsolation = s.sapAseIsolation;
    if (m.sapAseIsolation && (loweringDepth != 1 || s.sqlServerOutput))
      c.report(DiagnosticCode::InvalidQueryShape, m.sapAseIsolation->origin,
               "SAP ASE AT ISOLATION requires an outer SELECT without FOR BROWSE");
    m.db2WriteIsolation = s.db2WriteIsolation;
    for (const auto &lock : s.rowLocks) {
      ModelRowLock out{lock.strength, lock.wait, {}, lock.legacyShare, lock.origin,
                       lock.waitSeconds, lock.explicitWait, lock.checkAtCommit};
      for (const auto &target : lock.targets)
        out.targets.push_back(qualified(c, target));
      const auto *interval = lock.explicitWait ? &lock.explicitWait->interval :
          lock.waitSeconds ? &*lock.waitSeconds : nullptr;
      if (dialectSemanticTraits(c.dialect).isOracle && interval &&
          (interval->size() > 10 || (interval->size() == 10 && *interval > "4294967295")))
        c.report(DiagnosticCode::InvalidQueryShape, lock.origin, "Oracle WAIT interval exceeds the unsigned 32-bit range");
      m.rowLocks.push_back(std::move(out));
    }
    if (!m.rowLocks.empty() &&
        ((s.valuesQuery && !dialectSemanticTraits(c.dialect).isMySql) ||
         (s.setOperation && !dialectSemanticTraits(c.dialect).isMySqlFamily && !dialectSemanticTraits(c.dialect).isH2)))
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "row locking cannot be applied to a set operation or VALUES");
    if (!m.rowLocks.empty() && dialectSemanticTraits(c.dialect).isOracle &&
        c.options.extension != SqlExtension::Dameng && s.limit.syntax != LimitSyntax::None)
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "Oracle FOR UPDATE cannot be combined with OFFSET or FETCH in the 19c baseline");
    m.sqlServerValueConstructor = s.sqlServerValueConstructor;
    m.sqlServerQueryHints = s.sqlServerQueryHints;
    m.routine = qualified(c, s.routine);
    m.damengCall = s.damengCall;
    m.oracleRoutineLink = s.oracleRoutineLink;
    m.sourceFile = c.source.name();
    m.origin = s.range;
    m.insertSource = s.insertSource;
    m.identityOverride = s.identityOverride;
    if (s.firebirdUpsert)
      m.firebirdUpsert = BasicFirebirdUpsert<std::string>{
          qualified(c, s.firebirdUpsert->matching), s.firebirdUpsert->origin, s.firebirdUpsert->matchingOrigin};
    m.firebirdReturning = s.firebirdReturning;
    m.modifiers = s.modifiers;
    for (const auto &col : s.columns)
      m.columns.push_back(identifier(c, col));
    m.h2Replace = s.h2Replace;
    if (s.h2MergeKeys) {
      auto &keys = m.h2MergeKeys.emplace();
      for (const auto &key : *s.h2MergeKeys) keys.push_back(identifier(c, key));
    }
    for (const auto &target : s.deleteTargets)
      m.deleteTargets.push_back(qualified(c, target));
}

} // namespace quesail::sql::compiler::model_detail
