#include "model_internal.hpp"
#include "mysql_variables.hpp"

namespace quesail::sql::compiler::model_detail {

auto Lowering::run(const SelectStatement &s, const Ctes &parentCtes, Frames outer,
              const CommonTableExpression *recursiveCte, bool commandBody,
              bool oracleSequenceProjection, Ctes *mySqlQueryCtes) -> QueryId {
    checkStop(c);
    if (detail::lowCompilerStack()) limit("insufficient stack for query lowering");
    if (++loweringDepth > c.options.limits.nesting)
      limit("query lowering depth limit exceeded");
    struct LeaveDepth {
      std::size_t &depth;
      ~LeaveDepth() { --depth; }
    } leaveDepth{loweringDepth};
    struct RestoreHistoricalRead {
      bool &active;
      bool enclosing;
      ~RestoreHistoricalRead() { active = enclosing; }
    } restoreHistoricalRead{names.cockroachHistoricalRead, names.cockroachHistoricalRead};
    names.cockroachHistoricalRead |= s.systemTime != 0;
    // A real subquery starts a new scope. Native MySQL visits parenthesized
    // query expressions and set operands in one unit, replacing its active
    // WITH list whenever it encounters another clause.
    Ctes ownCtes{parentCtes.visibleScope(), {}};
    auto &ctes = mySqlQueryCtes ? *mySqlQueryCtes : ownCtes;
    if (c.dialect == Dialect::MySQL && c.options.extension == SqlExtension::None) {
      mySqlQueryCtes = &ctes;
      if (!s.ctes.empty()) {
        ctes.local.clear();
        ++ctes.mySqlWithClauses;
      }
    }
    if (c.model.queries.size() >= c.options.limits.queries)
      limit("query count limit exceeded");
    ModelSelect m;
    m.id = static_cast<QueryId>(c.model.queries.size() + 1);
    c.model.queries.emplace_back(); // Reserve ID before descending; never
                                    // retain arena references.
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
        part = canonicalIdentifier(Dialect::PostgreSQL, std::move(part), false);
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
        const auto &value = c.ast.expression(projection.expression);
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
    if (c.dialect == Dialect::H2) {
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
      m.damengIdentityInsert = BasicDamengIdentityInsert<std::vector<std::string>>{
          table, command.enabled, command.replaceNull, command.origin};
    }
    if (s.damengExplain) {
      const auto &command = *s.damengExplain;
      auto &lowered = m.damengExplain.emplace();
      lowered.structured = command.structured;
      lowered.origin = command.origin;
      if (command.planName) lowered.planName = identifier(c, *command.planName);
      if (s.source && command.structured && c.ast.query(s.source).kind == StatementKind::Merge)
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
      if (c.dialect == Dialect::H2 || c.dialect == Dialect::MonetDb || c.dialect == Dialect::SQLServer ||
          (c.dialect == Dialect::MySQL && c.options.extension == SqlExtension::None))
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.kind == StatementKind::UseSchema && c.dialect == Dialect::Derby)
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
      if (source.name) storage->name = identifier(c, *source.name);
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
        const auto *symbol = localBinding(canonicalLocalName({target.name}, activeProfile()));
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
      if (c.dialect == Dialect::MonetDb && control.access == TransactionAccess::ReadOnly)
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
      if (c.dialect == Dialect::Oracle && interval &&
          (interval->size() > 10 || (interval->size() == 10 && *interval > "4294967295")))
        c.report(DiagnosticCode::InvalidQueryShape, lock.origin, "Oracle WAIT interval exceeds the unsigned 32-bit range");
      m.rowLocks.push_back(std::move(out));
    }
    if (!m.rowLocks.empty() &&
        ((s.valuesQuery && c.dialect != Dialect::MySQL) ||
         (s.setOperation && !isMySqlDialect(c.dialect) && c.dialect != Dialect::H2)))
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "row locking cannot be applied to a set operation or VALUES");
    if (!m.rowLocks.empty() && c.dialect == Dialect::Oracle &&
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
    if ((c.dialect == Dialect::Oracle || c.dialect == Dialect::TiDB || c.dialect == Dialect::Db2 || c.dialect == Dialect::Trino ||
         c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::Firebird || c.dialect == Dialect::Drill ||
         c.dialect == Dialect::Cassandra || c.dialect == Dialect::Pinot || c.dialect == Dialect::SqlAnywhere ||
         c.dialect == Dialect::H2 || c.dialect == Dialect::Informix || c.dialect == Dialect::MonetDb ||
         names.separateMySqlSchema || names.olapCatalogs || c.options.extension == SqlExtension::Vitess) &&
        loweringDepth == 1)
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
        names = script->namesAtStatement(std::move(names));
    names.cockroachHistoricalRead |= bool(names.cockroachTransactionTimestamp);
    if (c.dialect == Dialect::SQLServer && loweringDepth == 1) {
      auto language = c.options;
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
        script->applyLanguageOptions(language);
        const auto batch = script->namesAtStatement({});
        if (!batch.database.empty()) names.database = batch.database;
        names.sqlServerTables = batch.sqlServerTables;
        names.sqlServerScalars = batch.sqlServerScalars;
        names.sqlServerScalarsComplete = batch.sqlServerScalarsComplete;
      }
      names.sqlServerAnsiNulls = language.sqlServerAnsiNulls;
      names.synapseMultiColumnDistribution = language.synapseMultiColumnDistribution;
      names.sqlServerQuotedIdentifier = language.tsqlQuotedIdentifier();
      scalarDeclarationNames.clear();
      if (s.sqlServerScalarDeclarations)
        for (const auto &declaration : *s.sqlServerScalarDeclarations) {
          const auto &variable = declaration.variable;
          if (!scalarDeclarationNames.insert(scalarNameKey(variable.name)).second)
            c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                     "SQL Server variable is already declared in this statement: " + variable.name);
        }
    }
    if (s.db2iLabel) m.db2iLabel = lowerDb2iLabel(c, *s.db2iLabel, names, catalog);
    m.context = names;
    m.sqlAnywhereSetting = s.sqlAnywhereSetting;
    if (s.sqlAnywhereSetting)
      m.transactionEffect = s.sqlAnywhereSetting->temporary ? TransactionEffect::NonTransactionalWithoutCommit
                                                            : TransactionEffect::ImplicitCommit;
    if (s.sqlAnywhereVariable) {
      const auto &syntax = *s.sqlAnywhereVariable;
      auto &variable = m.sqlAnywhereVariable.emplace();
      variable.action = syntax.action;
      variable.name = qualified(c, syntax.name);
      variable.database = syntax.database;
      variable.replace = syntax.replace;
      variable.existenceGuard = syntax.existenceGuard;
      variable.origin = syntax.origin;
      variable.nameOrigin = syntax.nameOrigin;
      if (syntax.type)
        variable.type = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c, *syntax.type));
      m.transactionEffect = syntax.database && syntax.action != SqlAnywhereVariableAction::Assign
          ? TransactionEffect::ImplicitCommit : TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.ksqlQuery = s.ksqlQuery;
    if (const auto *maintenance = s.ext<BasicNetezzaMaintenance<QualifiedName, NamePart>>()) {
      const auto &command = *maintenance;
      auto &out = m.emplaceExt<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>();
      out.table = qualified(c, command.table);
      for (const auto &column : command.columns) out.columns.push_back(identifier(c, column));
      out.groom = command.groom;
      out.reclaim = command.reclaim;
      out.backupSet = command.backupSet;
      out.origin = command.origin;
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.sqlAnywhereCursor) {
      const auto &cursor = *s.sqlAnywhereCursor;
      auto &out = m.sqlAnywhereCursor.emplace();
      out.mode = cursor.mode;
      out.origin = cursor.origin;
      for (const auto &column : cursor.columns) out.columns.push_back(identifier(c, column));
    }
    if (s.sqlServerScalarDeclarations) {
      auto declarations = std::make_shared<std::vector<ModelSqlServerScalarDeclaration>>();
      for (std::size_t i = 0; i < s.sqlServerScalarDeclarations->size(); ++i) {
        const auto &syntax = s.sqlServerScalarDeclarations->at(i);
        auto type = lowerTypeSpec(c, syntax.type);
        auto resolved = resolveDeclaredType(type, activeProfile(), TypeUse::Declaration);
        const auto base = type.name.size() == 1 ? asciiUpper(type.name.front()) : std::string{};
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, resolved.error);
        else if (base == "TEXT" || base == "NTEXT" || base == "IMAGE")
          c.report(DiagnosticCode::InvalidQueryShape, type.origin,
                   "SQL Server scalar variables cannot use TEXT, NTEXT or IMAGE");
        resolved.type.nullability = Nullability::Nullable;
        const auto object = catalog && resolved.type.family == TypeFamily::Unknown
            ? catalog->findSqlServerType(names, type.name) : std::nullopt;
        auto tableType = object ? object->sqlServerTableType : nullptr;
        if (tableType && s.arguments[i])
          c.report(DiagnosticCode::InvalidQueryShape, c.ast.expression(s.arguments[i]).range,
                   "a declared table variable cannot have a scalar initializer");
        if (tableType && (!type.arguments.empty() || !type.modifiers.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, type.origin, "a table type takes no type arguments");
        declarations->push_back({{syntax.variable, std::make_shared<const SqlType>(std::move(resolved.type))},
                                 std::move(type), std::move(tableType)});
      }
      m.sqlServerScalarDeclarations = std::move(declarations);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.sqlServerScalarAssignment) {
      m.sqlServerScalarAssignment = lowerSqlServerAssignment(*s.sqlServerScalarAssignment);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (loweringDepth > 1)
      m.context.environment = SemanticEnvironment::Sql;
    m.distinct = s.distinct;
    m.couchbaseProjection = s.couchbaseProjection;
    m.couchbaseReturning = s.couchbaseReturning;
    m.catalogChecked = catalog && catalog->current() && !tiDbHistoricalRead(m.context.tiDbReadContext) &&
        !m.context.cockroachHistoricalRead && !s.oracleRoutineLink && !s.oracleCloseLink;
    if (s.dorisIndexPolicy) {
      const auto &in = *s.dorisIndexPolicy;
      auto policy = std::make_shared<ModelDorisIndexPolicy>();
      policy->listing = in.listing;
      policy->name = c.ast.identifier(in.name.identifier);
      policy->guarded = in.guarded;
      policy->origin = in.origin;
      policy->kindRange = in.kindRange;
      policy->nameRange = in.nameRange;
      policy->propertiesRange = in.propertiesRange;
      chargeColumns(in.properties.size());
      policy->properties = in.properties;
      policy->propertyRanges = in.propertyRanges;
      if (!policy->validFor(s.kind, c.options.extension))
        c.report(DiagnosticCode::InvalidQueryShape, in.origin, "倒排索引组件与操作不匹配");
      else if (s.kind == StatementKind::DorisCreateIndexPolicy)
        detail::lowerDorisPipeline(c, *policy, m.catalogChecked ? catalog : nullptr, [&] { chargeColumns(1); });
      m.dorisIndexPolicy = std::move(policy);
      // The policy registry is separate from ordinary relation metadata.
      m.catalogChecked = false;
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.dorisIndexBuild) {
      const auto &in = *s.dorisIndexBuild;
      auto build = std::make_shared<ModelDorisIndexBuild>();
      build->table = qualified(c, in.table);
      if (in.index) build->index = identifier(c, *in.index);
      build->tableRange = in.tableRange;
      build->indexRange = in.indexRange;
      build->selectorRange = in.selectorRange;
      build->origin = in.origin;
      build->jobs = in.jobs;
      build->partitions = in.partitions;
      build->temporary = in.temporary;
      if (!build->validFor(s.kind, c.options.extension))
        c.report(DiagnosticCode::InvalidQueryShape, in.origin, "索引构建任务与目标方言或选择范围不匹配");
      else if (m.catalogChecked) {
        const auto table = catalog->findTable(names, build->table);
        const bool complete = catalog->tableLookupComplete(names, build->table);
        if (!table && complete)
          c.report(DiagnosticCode::UnknownTable, in.tableRange, "找不到索引构建所属的表");
        else if (table && table->kindKnown && table->kind == ObjectKind::View && complete)
          c.report(DiagnosticCode::InvalidQueryShape, in.tableRange, "普通视图不能作为索引构建目标");
        if (build->index) {
          build->keyColumns = catalog->tableIndexKeys(names, build->table, *build->index);
          chargeColumns(build->keyColumns.size());
        }
        // A relation snapshot cannot prove job or partition membership.
        // An unknown index key is not proof that the index is missing.
        m.catalogChecked = complete && table && !build->keyColumns.empty() && build->partitions.empty();
      }
      m.dorisIndexBuild = std::move(build);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.postgresPublication) {
      m.postgresPublication = lowerPgPublication(c, *s.postgresPublication, names, catalog,
          [&](const auto &predicateScope) { return run(predicateScope); });
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.spannerChangeStream) {
      m.spannerChangeStream = std::make_shared<const ModelSpannerStream>(
          lowerSpannerChangeStream(c, *s.spannerChangeStream, names, catalog));
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    }
    if (s.postgresSubscription) {
      m.postgresSubscription = lowerPgSubscription(c, *s.postgresSubscription);
      m.transactionEffect = pgSubscriptionEffect(*m.postgresSubscription);
    }
    if (s.postgresReindex) {
      m.postgresReindex = lowerPgReindex(c, *s.postgresReindex, names, catalog);
      const auto &command = *m.postgresReindex;
      const auto target = command.target;
      m.transactionEffect = command.usesConcurrentRebuild() || command.partitionedTarget ||
          (target != PgReindexTarget::Index && target != PgReindexTarget::Table)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.postgresCluster) {
      const auto &syntax = *s.postgresCluster;
      auto cluster = std::make_shared<ModelPgCluster>();
      cluster->table = qualified(c, syntax.table);
      cluster->tableOrigin = syntax.tableOrigin;
      if (syntax.index) cluster->index = identifier(c, *syntax.index);
      cluster->verbose = syntax.verbose;
      cluster->parenthesizedOptions = syntax.parenthesizedOptions;
      if (cluster->table.size() == 3 && !names.database.empty() && cluster->table.front() != names.database)
        c.report(DiagnosticCode::InvalidQueryShape, syntax.tableOrigin, "CLUSTER can only target the current database");
      if (!cluster->table.empty() && catalog && catalog->current()) {
        const auto table = catalog->findTable(names, cluster->table);
        if (!table && catalog->tableLookupComplete(names, cluster->table))
          c.report(DiagnosticCode::UnknownTable, syntax.tableOrigin, "unknown PostgreSQL CLUSTER relation");
        if (table && table->kindKnown && table->kind != ObjectKind::Table && table->kind != ObjectKind::MaterializedView)
          c.report(DiagnosticCode::InvalidQueryShape, syntax.tableOrigin, "CLUSTER requires a table or materialized view");
        cluster->partitioned = table && table->postgresPartitionStrategy &&
            table->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned;
        if (cluster->partitioned) {
          if (!c.options.postgresAtLeast(15))
            c.report(DiagnosticCode::UnsupportedVersion, syntax.tableOrigin,
                     "CLUSTER on a partitioned table requires PostgreSQL 15 or later");
          else if (!cluster->index)
            c.report(DiagnosticCode::InvalidQueryShape, syntax.tableOrigin,
                     "CLUSTER on a partitioned table requires USING an index");
        }
      }
      m.transactionEffect = cluster->table.empty() || cluster->partitioned ?
          TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
      m.postgresCluster = std::move(cluster);
    }
    if (s.postgresRepack) {
      m.postgresRepack = lowerPgRepack(c, *s.postgresRepack, names, catalog);
      const auto &command = *m.postgresRepack;
      m.transactionEffect = command.table.empty() || command.partitionedTarget || command.settings.analyze.value_or(false) ||
          command.settings.concurrently.value_or(false)
          ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
    }
    if (s.postgresExtension) {
      const auto &syntax = *s.postgresExtension;
      auto edit = std::make_shared<ModelPgExtension>();
      edit->action = syntax.action;
      edit->dropBehavior = syntax.dropBehavior;
      edit->hasExistenceGuard = syntax.hasExistenceGuard;
      edit->cascade = syntax.cascade;
      edit->origin = syntax.origin;
      edit->version = syntax.version;
      for (const auto &name : syntax.names) edit->names.push_back(identifier(c, name));
      if (syntax.schema) edit->schema = identifier(c, *syntax.schema);
      if (syntax.member) {
        const auto &source = *syntax.member;
        auto &member = edit->member.emplace();
        member.kind = source.kind;
        member.origin = source.origin;
        member.name = qualified(c, source.name);
        if (source.accessMethod) member.accessMethod = identifier(c, *source.accessMethod);
        if (source.language) member.language = identifier(c, *source.language);
        if (source.sourceType) member.sourceType = lowerTypeSpec(c, *source.sourceType);
        if (source.targetType) member.targetType = lowerTypeSpec(c, *source.targetType);
        if (source.signature) {
          auto &arguments = member.signature.emplace().arguments;
          for (const auto &part : source.signature->arguments) {
            auto &argument = arguments.emplace_back();
            argument.mode = part.mode;
            if (part.name) argument.name = identifier(c, *part.name);
            argument.type = lowerTypeSpec(c, part.type);
          }
        }
      }
      m.postgresExtension = std::move(edit);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresExtension(c, m, catalog);
    }
    if (s.postgresPrivilege) {
      m.postgresPrivilege = lowerPostgresPrivilege(c, *s.postgresPrivilege);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validatePostgresPrivilege(c, m, catalog);
    }
    if (s.oraclePrivilege) {
      m.oraclePrivilege = lowerOraclePrivilege(c, *s.oraclePrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateOraclePrivilege(c, m, catalog);
    }
    if (s.sqlServerPermission) {
      m.sqlServerPermission = lowerSqlServerPermissions(c, *s.sqlServerPermission);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPermissions(c, m, catalog);
    }
    if (s.mySqlPrivilege) {
      m.mySqlPrivilege = lowerMySqlPrivilege(c, *s.mySqlPrivilege);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      validateMySqlPrivilege(c, m, catalog);
    }
    if (s.mySqlAccount) {
      m.mySqlAccount = s.mySqlAccount;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.mySqlReplication) {
      m.mySqlReplication = s.mySqlReplication;
      if (s.mySqlReplication->action != MySqlReplicationAction::PurgeBinaryLogs)
        m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.tiDbRecovery) {
      using Action = TiDbRecoveryAction;
      const auto &syntax = *s.tiDbRecovery;
      auto &recovery = m.tiDbRecovery.emplace();
      recovery.action = syntax.action;
      recovery.historicalName = qualified(c, syntax.historicalName);
      if (syntax.newName) recovery.newName = identifier(c, *syntax.newName);
      recovery.job = syntax.job;
      recovery.origin = syntax.origin;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (m.catalogChecked && !recovery.historicalName.empty()) {
        auto destination = recovery.historicalName;
        if (recovery.newName) destination.back() = *recovery.newName;
        const auto origin = syntax.newName ? syntax.newName->range : syntax.historicalName.back().range;
        bool exists = false;
        if (recovery.action == Action::FlashbackDatabase) {
          const auto databases = catalog->listObjects(names, CatalogObjectKind::Database, 1024);
          exists = std::any_of(databases.begin(), databases.end(), [&](const auto &database) {
            return catalog->relationNameEquals(database.name, destination.back());
          });
        } else {
          exists = bool(catalog->findTable(names, destination));
        }
        if (exists)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "TiDB recovery destination already exists: " + destination.back());
      }
    }
    if (!outer.empty()) {
      m.scope.parent = outer.back().query->id;
      m.scope.parentTables = outer.back().visible;
    }
    RestoreNamespace restoreNamespace{names, {}, {}};
    std::shared_ptr<ModelTrigger> trigger;
    Ctes derbyTriggerTables;
    std::string triggerSchema;
    lowerTriggerBlock(s, m, trigger, derbyTriggerTables, triggerSchema, restoreNamespace);
    std::unordered_map<ExprId, ExprId> ids{{0, 0}};
    std::vector<ExprId> ordered;
    auto work = expressionInputs(s);
    while (!work.empty()) {
      auto id = work.back();
      work.pop_back();
      if (!id || !ids.emplace(id, 0).second)
        continue;
      ordered.push_back(id);
      if ((ordered.size() & 255u) == 0)
        checkStop(c);
      for (auto child : c.ast.expression(id).operands)
        work.push_back(child);
    }
    std::sort(ordered.begin(), ordered.end());
    // Resolving a named window adds forward AST edges to its later definition.
    // Lower every operand first while preserving source-ID order where
    // possible.
    std::vector<ExprId> topological;
    std::unordered_map<ExprId, unsigned char> visited;
    for (auto root : ordered) {
      std::vector<std::pair<ExprId, bool>> stack{{root, false}};
      while (!stack.empty()) {
        auto [id, exit] = stack.back();
        stack.pop_back();
        if (exit) {
          visited[id] = 2;
          topological.push_back(id);
          continue;
        }
        if (visited[id] == 2)
          continue;
        if (visited[id] == 1) {
          c.report(DiagnosticCode::InvalidQueryShape,
                   c.ast.expression(id).range, "cyclic expression dependency");
          throw CompilationAborted{};
        }
        visited[id] = 1;
        stack.push_back({id, true});
        const auto &operands = c.ast.expression(id).operands;
        for (auto it = operands.rbegin(); it != operands.rend(); ++it)
          if (*it)
            stack.push_back({*it, false});
        if ((visited.size() & 255u) == 0)
          checkStop(c);
      }
    }
    ordered = std::move(topological);
    PendingExpressions pendingQueries;
    std::map<std::vector<std::string>, std::optional<bool>> mariaDbSequenceTypes;
    std::unordered_set<ExprId> tableArguments;
    if (names.sqlServerTables) {
      const auto allowTableArgument = [&](ExprId id) {
        if (!id) return;
        if (c.ast.expression(id).kind == ExprKind::NamedArgument) id = c.ast.expression(id).operands.front();
        if (c.ast.expression(id).kind == ExprKind::OutputArgument) id = c.ast.expression(id).operands.front();
        const auto &value = c.ast.expression(id);
        if (value.kind == ExprKind::Parameter && sqlServerLocalTable(names, value.value))
          tableArguments.insert(id);
      };
      if (s.sqlServerExecute) {
        const auto first = s.sqlServerExecute->spExecuteSql ? std::min<std::size_t>(2, s.arguments.size()) : 0;
        for (std::size_t index = first; index < s.arguments.size(); ++index)
          allowTableArgument(s.arguments[index]);
      }
      for (const auto id : ordered) {
        const auto &expression = c.ast.expression(id);
        // A native SQL Server user-defined function is schema-qualified.
        if (expression.kind == ExprKind::Call && expression.name.size() > 1)
          for (const auto operand : expression.operands) allowTableArgument(operand);
      }
    }
    m.expressions.emplace_back();
    for (auto id : ordered) {
      if ((id & 255u) == 0)
        checkStop(c);
      const auto &e = c.ast.expression(id);
      ModelExpression out;
      if (e.exasolLocalAlias) out.dialectMut().exasolLocalAlias = e.exasolLocalAlias;
      out.kind = c.options.extension == SqlExtension::H2Oracle && e.kind == ExprKind::String && e.value.empty()
          ? ExprKind::Null : e.kind;
      if (e.kind == ExprKind::MySqlUserVariableAssignment) {
        const auto &assigned = c.ast.expression(e.operands.front());
        if (assigned.kind == ExprKind::Row)
          c.report(DiagnosticCode::InvalidQueryShape, assigned.range, "a user variable assignment requires one value");
        if (s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::Index))
          c.report(DiagnosticCode::InvalidQueryShape, e.range,
                   "a stored MySQL table or index expression cannot assign a user variable");
        if (mysqlExpressionWrites.size() < mySqlTrackedUserVariables && mysqlWrittenNames.insert(e.value).second)
          mysqlExpressionWrites.push_back({e.value, e.range});
      }
      out.interval=e.interval;
      if (e.castType) out.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(lowerTypeSpec(c,*e.castType));
      if (catalog && (out.kind == ExprKind::Cast || out.kind == ExprKind::TypeAnnotation) && out.castType &&
          hasFeatureGrammar(activeProfile(), SqlFeature::PostgresUserTypes)) {
        const auto resolved = resolveDeclaredType(*out.castType, activeProfile(), TypeUse::Cast);
        if (!resolved.type.opaqueName.empty())
          if (const auto object = catalog->findPostgresType(names, resolved.type.opaqueName);
              object && object->postgresType) {
              setPostgresComposite(out, object->postgresType->composite, resolved.type);
              const auto &input = c.ast.expression(e.operands.front());
              if (!out.castType->arrayDimensions && object->postgresType->enumeration && input.kind == ExprKind::String &&
                  !object->postgresType->enumValues.count(input.value))
                c.report(DiagnosticCode::InvalidQueryShape, input.range, "value is not a label of " + object->name);
              if (out.postgresOrEmpty().compositeResult && !out.postgresOrEmpty().compositeArray && input.kind == ExprKind::Row &&
                  input.operands.size() != out.postgresOrEmpty().compositeResult->columns.size())
                c.report(DiagnosticCode::InvalidQueryShape, input.range, "row width does not match composite type " + object->name);
          }
      }
      out.origin = e.range;
      out.value = e.value;
      if (e.openGaussIncomingValue) out.postgresMut().openGaussIncomingValue = true;
      if (e.h2IncomingValue) out.dialectMut().h2IncomingValue = true;
      if (!e.mySqlLiteralIntroducer.empty()) out.mysqlMut().literalIntroducer = e.mySqlLiteralIntroducer;
      if (e.firebirdLiteralCharset) out.dialectMut().firebirdLiteralCharset = e.firebirdLiteralCharset;
      if (e.oracleSequenceDatabaseLink)
        out.oracleMut().sequenceDatabaseLink = std::make_shared<const std::vector<std::string>>(qualified(c, *e.oracleSequenceDatabaseLink));
      if (e.duckDbLambdaBodyName)
        for (const auto &part : e.name) out.name.push_back(c.ast.identifier(part.identifier));
      else out.name = qualified(c, e.name);
      if (((c.dialect == Dialect::Trino || c.options.extension == SqlExtension::ClickHouse) &&
           e.kind == ExprKind::Name && e.name.size() > 1) || e.kind == ExprKind::TrinoRowField) {
        auto ranges = std::make_shared<std::vector<SourceRange>>();
        ranges->reserve(e.name.size());
        for (const auto &part : e.name) ranges->push_back(part.range);
        if (c.options.extension == SqlExtension::ClickHouse) out.clickHouseMut().nameRanges = std::move(ranges);
        else out.dialectMut().trinoNameRanges = std::move(ranges);
      }
      const auto &redshift = m.context.redshiftSuperSettings;
      if (redshift && e.kind == ExprKind::Name && e.name.size() > 1 && redshift->caseSensitiveAttributes) {
        auto sourcePath = std::make_shared<std::vector<std::string>>();
        for (const auto &part : e.name) sourcePath->push_back(c.ast.identifier(part.identifier));
        out.dialectMut().redshiftSourcePath = std::move(sourcePath);
      }
      if (redshift && e.kind == ExprKind::String && e.name.size() == 1) {
        const bool preserve = e.name.front().quoted ? redshift->caseSensitiveIdentifiers : redshift->caseSensitiveAttributes;
        out.value = canonicalIdentifier(c.dialect, std::move(out.value), preserve);
        out.name.clear();
      }
      if (out.kind == ExprKind::SequenceValue && c.dialect == Dialect::MariaDB && catalog && c.options.mariaDbAtLeast(11, 5)) {
        std::optional<bool> storageUnsigned;
        if (const auto found = mariaDbSequenceTypes.find(out.name); found != mariaDbSequenceTypes.end()) {
          storageUnsigned = found->second;
        } else {
          if (const auto storage = catalog->findMariaDbSequenceType(m.context, out.name);
              storage && storage->family == TypeFamily::Integer)
            storageUnsigned = storage->unsignedInteger;
          if (mariaDbSequenceTypes.size() < 128) mariaDbSequenceTypes.emplace(out.name, storageUnsigned);
        }
        if (storageUnsigned)
          try {
            out.sqlType = c.model.types.intern(mariaDbSequenceResultType(c.options, storageUnsigned),
                                               c.options.limits.types);
          } catch (const std::length_error &error) {
            limit(error.what());
          }
      }
      for (const auto &part : e.name)
        out.nameQuoted.push_back(part.quoted);
      if (c.dialect == Dialect::H2) {
        const bool explicitSequence = out.kind == ExprKind::SequenceValue;
        const bool qualifiedSequence = supportsH2ModeFeature(c.options.extension, H2ModeFeature::SequencePseudoColumn) &&
            out.kind == ExprKind::Name && out.name.size() >= 2 && out.name.size() <= 3 &&
            !out.nameQuoted.back() && (out.name.back() == "NEXTVAL" || out.name.back() == "CURRVAL");
        if (explicitSequence || qualifiedSequence)
          if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
            auto name = out.name;
            if (qualifiedSequence) name.pop_back();
            const auto sequence = script->findH2Sequence(names, name);
            if (sequence.type) {
              if (qualifiedSequence) {
                out.value = std::move(out.name.back());
                out.name.pop_back();
                out.nameQuoted.pop_back();
                out.kind = ExprKind::SequenceValue;
              }
              try {
                out.sqlType = c.model.types.intern(*sequence.type, c.options.limits.types);
              } catch (const std::length_error &error) {
                limit(error.what());
              }
            } else if (explicitSequence && sequence.dropped) {
              c.report(DiagnosticCode::InvalidQueryShape, out.origin, "H2 sequence is absent from the script catalog");
            }
          }
      }
      if ((c.dialect == Dialect::SQLServer || c.dialect == Dialect::Oracle) && e.kind == ExprKind::String) {
        const auto raw = c.source.slice(e.range);
        if (!raw.empty() && (raw.front() == 'N' || raw.front() == 'n'))
          out.extraMut().unicodeString = true;
      }
      out.distinct = e.distinct;
      if (e.window) out.extraMut().window = e.window;
      if (e.windowNullTreatment) out.extraMut().windowNullTreatment = e.windowNullTreatment;
      if (e.windowValuePosition) out.extraMut().windowValuePosition = e.windowValuePosition;
      if (e.windowSource) out.extraMut().windowSource = e.windowSource;
      if (e.kind == ExprKind::Case && !e.explicitElse) out.extraMut().implicitCaseElse = true;
      if (e.withinGroup) out.extraMut().withinGroup = e.withinGroup;
      if (e.jsonConstructor) out.extraMut().jsonConstructor = e.jsonConstructor;
      if (e.sqlServerJsonClause) out.sqlServerMut().jsonClause = e.sqlServerJsonClause;
      if (e.oracleRoutineLink) {
        out.oracleMut().routineLink = e.oracleRoutineLink;
        m.catalogChecked = false;
      }
      if (e.oracleListAgg) out.oracleMut().listAgg = e.oracleListAgg;
      if (e.mysqlGroupConcat) out.mysqlMut().groupConcat = e.mysqlGroupConcat;
      if (e.aggregateInputOrder) out.extraMut().aggregateInputOrder = e.aggregateInputOrder;
      if (e.mySqlJsonValue) out.mysqlMut().jsonValue = e.mySqlJsonValue;
      if (e.sqlServerFullText) out.sqlServerMut().fullText = e.sqlServerFullText;
      if (e.sqlServerTriggerTest) out.sqlServerMut().triggerTest = e.sqlServerTriggerTest;
      if (e.mySqlFullText) out.mysqlMut().fullText = e.mySqlFullText;
      if (e.postgresJsonPredicate) out.postgresMut().jsonPredicate = e.postgresJsonPredicate;
      if (e.postgresJson) {
        const auto &source = *e.postgresJson;
        BasicPostgresJsonCall<std::string> syntax;
        syntax.function = source.function;
        syntax.inputFormat = source.inputFormat;
        syntax.outputFormat = source.outputFormat;
        syntax.wrapper = source.wrapper;
        syntax.quotes = source.quotes;
        syntax.onEmpty = source.onEmpty;
        syntax.onError = source.onError;
        for (const auto &argument : source.passing)
          syntax.passing.push_back({identifier(c, argument.name), argument.format});
        out.postgresMut().json = std::make_shared<const BasicPostgresJsonCall<std::string>>(std::move(syntax));
      }
      for (auto operand : e.operands)
        out.operands.push_back(ids.at(operand));
      if (e.duckDbColumns) {
        DuckDbColumnSelection<ModelProjection> selector;
        selector.kind = e.duckDbColumns->kind;
        selector.literals = e.duckDbColumns->literals;
        selector.qualifierSpelling = e.duckDbColumns->qualifierSpelling;
        if (e.duckDbColumns->wildcard)
          selector.wildcard = std::make_shared<const ModelProjection>(
              lowerProjection(*e.duckDbColumns->wildcard, ids));
        out.duckDbMut().columns = std::make_shared<const DuckDbColumnSelection<ModelProjection>>(std::move(selector));
      }
      if (e.duckDbLambda) {
        std::vector<DuckDbLambdaParameter<std::string>> parameters;
        for (const auto &parameter : *e.duckDbLambda)
          parameters.push_back({c.ast.identifier(parameter.name.identifier), parameter.symbol});
        out.duckDbMut().lambda = std::make_shared<const decltype(parameters)>(std::move(parameters));
      }
      if (e.clickHouseSubstitution) out.clickHouseMut().substitution = e.clickHouseSubstitution;
      if (e.duckDbLambdaSymbol) out.duckDbMut().lambdaSymbol = e.duckDbLambdaSymbol;
      if (e.oracleAssociativeIteration) out.oracleMut().associativeIteration = e.oracleAssociativeIteration;
      if (e.oracleIteratorCursor) {
        out.oracleMut().iteratorCursor = e.oracleIteratorCursor;
        out.oracleMut().iteratorRow = e.oracleIteratorCursor->row;
      }
      if (e.oracleIteratorSymbol) out.oracleMut().iteratorSymbol = e.oracleIteratorSymbol;
      if (auto location = lowerInformixLocation(e.informixLocation))
        out.dialectMut().informixLocation = std::move(location);
      out.type = literalType(out);
      if (c.options.extension == SqlExtension::EdbAdvancedServer && s.hierarchy && s.hierarchy->connectBy &&
          out.kind == ExprKind::Name && out.name.size() == 1 && !out.nameQuoted.front() && out.name.front() == "level") {
        out.kind = ExprKind::HierarchyValue;
        out.value = "LEVEL";
        out.name.clear();
        out.nameQuoted.clear();
        out.type = ValueType::Integer;
      }
      if (s.mySqlQueryGroup && out.kind == ExprKind::Name && out.name.size() > 1)
        c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                 "outer ORDER BY cannot use a table qualifier from the parenthesized query");
      if (const auto newRow = mySqlTransitionRow(m.context, out)) {
        const auto &rows = *m.context.mySqlTriggerRows;
        out.localSymbol = *newRow ? rows.newSymbol : rows.oldSymbol;
        out.extraMut().localRecordMember = true;
        out.extraMut().localRecordMembers = 1;
        out.extraMut().localRecord = rows.definition;
        if (!out.localSymbol) {
          c.report(DiagnosticCode::InvalidQueryShape, e.name.front().range,
                   *newRow ? "this trigger event has no NEW row" : "this trigger event has no OLD row");
        } else if (rows.definition) {
          const auto field = asciiUpper(out.name.back());
          const auto &columns = rows.definition->columns;
          const auto found = std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
            return asciiUpper(column.name) == field;
          });
          if (found != columns.end()) {
            out.name.back() = found->name;
            out.type = found->type;
          } else if (rows.definition->complete) {
            c.report(DiagnosticCode::UnknownColumn, e.name.back().range,
                     "column not found in MySQL trigger row: " + out.name.back());
          }
        }
      } else if (!out.clickHouseOrEmpty().substitution && !out.duckDbOrEmpty().lambdaSymbol && !out.oracleOrEmpty().iteratorSymbol &&
                 (out.kind == ExprKind::Name || out.kind == ExprKind::Parameter ||
          (c.dialect == Dialect::SqlAnywhere && out.kind == ExprKind::Variable) ||
          (c.dialect == Dialect::PostgreSQL && out.kind == ExprKind::Star && !out.name.empty()))) {
        const bool firebirdPsql = c.dialect == Dialect::Firebird && c.names.firebirdPsql;
        const bool damengTriggerField = c.dialect == Dialect::Oracle &&
            m.context.damengTrigger != DamengTriggerContext::None &&
            out.kind == ExprKind::Parameter && out.name.size() == 2;
        const bool firebirdSqlColumn = firebirdPsql && out.kind == ExprKind::Name &&
            m.context.environment == SemanticEnvironment::Sql;
        auto spelling = out.kind == ExprKind::Parameter && !firebirdPsql && !damengTriggerField
                            ? std::vector<std::string>{out.value}
                            : out.name;
        spelling = canonicalLocalName(std::move(spelling), activeProfile());
        if (!firebirdSqlColumn && out.kind != ExprKind::Star)
          if (const auto *local = localBinding(spelling)) {
            out.localSymbol = local->symbol;
            out.type = local->type;
            out.oracleMut().collectionValue = local->oracleCollection;
          }
        if (!out.localSymbol && spelling.size() > 1 && c.dialect == Dialect::Oracle) {
          for (std::size_t base = std::min<std::size_t>(2, spelling.size() - 1); base > 0; --base) {
            const std::vector<std::string> prefix(spelling.begin(), spelling.begin() + base);
            const auto *record = localBinding(prefix, true);
            if (!record) continue;
            const auto field = findProceduralRecordField(
                record->recordDefinition, spelling.begin() + base, spelling.end(),
                catalog && catalog->columnNameEquals("a", "A"));
            out.extraMut().localRecord = field.owner;
            if (!field.missing) {
              out.localSymbol = record->symbol;
              out.extraMut().localRecordMember = true;
              out.extraMut().localRecordMembers = static_cast<std::uint8_t>(spelling.size() - base);
              out.type = field.column ? field.column->type : ValueType::Unknown;
              if (field.column) out.oracleMut().collectionValue = field.column->oracleCollection;
            }
            break;
          }
        } else if (!out.localSymbol && spelling.size() > 1) {
          const auto field = spelling.back();
          spelling.pop_back();
          if (const auto *record = localBinding(spelling, true)) {
            out.extraMut().localRecord = record->recordDefinition;
            const auto *definition = out.extraOrEmpty().localRecord.get();
            const ColumnDefinition *column = nullptr;
            if (definition && out.kind != ExprKind::Star) {
              const bool mariaDb = c.dialect == Dialect::MariaDB;
              if (mariaDb) {
                const auto expected = asciiUpper(field);
                for (const auto &candidate : definition->columns)
                  if (asciiUpper(candidate.name) == expected) {
                    column = &candidate;
                    break;
                  }
                if (column) out.name.back() = column->name;
              } else if (catalog && catalog->columnNameEquals("a", "A")) {
                for (const auto &candidate : definition->columns)
                  if (catalog->columnNameEquals(candidate.name, field)) {
                    column = &candidate;
                    break;
                  }
              } else {
                for (const auto &candidate : definition->columns)
                  if (candidate.name == field) {
                    column = &candidate;
                    break;
                  }
              }
            }
            if (column || out.kind == ExprKind::Star || !definition || !definition->complete) {
              out.localSymbol = record->symbol;
              out.extraMut().localRecordMember = true;
              out.type = column ? column->type : ValueType::Unknown;
            }
          }
        }
        if (damengTriggerField && !out.localSymbol)
          c.report(DiagnosticCode::UnknownColumn, out.extraOrEmpty().localRecord ? e.name.back().range : e.name.front().range,
                   out.extraOrEmpty().localRecord ? "field not found in trigger row: " + out.name.back()
                                   : "unavailable trigger row: " + out.name.front());
      }
      if (out.kind == ExprKind::Name && !out.localSymbol && out.name.size() == 1 && m.context.mySqlTriggerRows &&
          featureStatus(c.dialect, c.options, SqlFeature::MariaDbTriggerEvents) == FeatureStatus::Available) {
        const auto predicate = asciiUpper(out.name.front());
        for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete}) {
          if (predicate != mariaDbTriggerPredicateName(event)) continue;
          if (!(m.context.mySqlTriggerRows->events & triggerEventBit(event)))
            c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                     predicate + " requires a corresponding event in this trigger definition");
          out.kind = ExprKind::MariaDbTriggerPredicate;
          out.value = predicate;
          out.name.clear();
          out.nameQuoted.clear();
          out.type = ValueType::Boolean;
          break;
        }
      }
      if (c.dialect == Dialect::Ydb && out.kind == ExprKind::Parameter) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto *type = script ? script->ydbParameterType(out.value) : nullptr;
        if (type) {
          out.sqlType = c.model.types.intern(*type);
          out.type = valueCategory(*type);
        } else
          c.report(DiagnosticCode::UnknownParameter, out.origin, "undeclared YDB query parameter: " + out.value);
      }
      if (c.dialect == Dialect::SQLServer && out.kind == ExprKind::Parameter && !out.localSymbol &&
          !out.value.empty() && out.value.front() == '@' && !tableArguments.count(id)) {
        if (sqlServerLocalTable(names, out.value))
          c.report(DiagnosticCode::InvalidQueryShape, out.origin,
                   "table variable cannot be used as a scalar expression: " + out.value);
        else
          out.sqlServerMut().scalar = resolveSqlServerScalar(out.value, out.origin);
      }
      if (c.dialect == Dialect::Oracle && out.kind == ExprKind::Name && !out.localSymbol && !out.oracleOrEmpty().iteratorSymbol &&
          c.names.environment != SemanticEnvironment::Sql &&
          std::any_of(c.names.routines.begin(), c.names.routines.end(), [&](const auto &candidate) {
            return !candidate.procedure && !candidate.oracleRecordType &&
                oracleLocalRoutineMatches(candidate, out.name);
          }))
        out.kind = ExprKind::Call;
      if (e.kind == ExprKind::Case && !e.explicitElse) {
        ModelExpression null;
        null.kind = ExprKind::Null;
        null.type = ValueType::Null;
        null.origin = {e.range.end, e.range.end};
        out.operands.push_back(static_cast<ExprId>(m.expressions.size()));
        m.expressions.push_back(std::move(null));
      }
      ids[id] = static_cast<ExprId>(m.expressions.size());
      if (e.query)
        pendingQueries.queries[ids[id]] = e.query;
      if (isDorisGrammar(c.options.extension) && out.kind == ExprKind::Name &&
          e.name.size() > 1 && e.name.size() == out.name.size())
        pendingQueries.dorisPaths.emplace(ids[id], id);
      if (c.dialect == Dialect::SQLServer) {
        if (out.kind == ExprKind::Call && (e.name.size() == 2 || e.name.size() == 3))
          pendingQueries.sqlServerReceivers.emplace(ids[id],
              SourceRange{e.range.begin, e.name[e.name.size() - 2].range.end});
        prepareSqlServerMethodType(m, out);
      }
      m.expressions.push_back(std::move(out));
    }
    m.sqlAnywhereStartAt = ids.at(s.sqlAnywhereStartAt);
    m.cubridOrderFilter = ids.at(s.cubridOrderFilter);
    if (s.cubridIndexHints) {
      auto &hints = m.cubridIndexHints.emplace();
      hints.origin = s.cubridIndexHints->origin;
      hints.mode = s.cubridIndexHints->mode;
      for (const auto &index : s.cubridIndexHints->indexes) {
        auto limit = index.keyLimit;
        limit.count = ids.at(limit.count);
        limit.offset = ids.at(limit.offset);
        hints.indexes.push_back({qualified(c, index.name), index.disposition, limit, index.origin});
      }
    }
    const auto lowerOrder = [&](OrderItem order) {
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
    };
    if (s.clickHouseInterpolation) {
      auto interpolation = std::make_shared<ClickHouseInterpolation>(*s.clickHouseInterpolation);
      for (auto &item : interpolation->items) {
        item.target = ids.at(item.target);
        item.expression = ids.at(item.expression);
      }
      m.clickHouseInterpolation = std::move(interpolation);
    }
    const auto bindFill = [&](const Visible &scope, const Frames &frames,
                              const std::shared_ptr<const Shape> &shape) {
      const auto bindOperand = [&](ExprId id) {
        bind(m, id, scope, true, ctes, frames, pendingQueries, shape, 1, false, true);
      };
      for (const auto &order : m.orderBy)
        if (const auto &fill = order.clickHouseFill)
          for (const auto id : {fill->from, fill->to, fill->step, fill->staleness})
            bindOperand(id);
      if (m.clickHouseInterpolation)
        for (const auto &item : m.clickHouseInterpolation->items) {
          bindOperand(item.target);
          bindOperand(item.expression);
        }
    };
    if(s.package)lowerPackage(m,*s.package,ids);
    if (s.sqlServerOutput) {
      m.sqlServerOutput = s.sqlServerOutput;
      auto &output = *m.sqlServerOutput;
      output.rowName = ids.at(output.rowName);
      output.rootName = ids.at(output.rootName);
      output.schemaNamespace = ids.at(output.schemaNamespace);
      using Mode = SqlServerOutputMode;
      if (c.options.extension == SqlExtension::FabricWarehouse && isSqlServerJsonOutput(output.mode) && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "Fabric Warehouse FOR JSON must be the outermost query operator");
      if (output.mode == Mode::Browse && (s.setOperation || loweringDepth > 1))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR BROWSE requires a top-level SELECT without a set operator");
      if (output.mode != Mode::Browse && s.setOperation && loweringDepth > 1)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "use a wrapping SELECT to serialize a nested SQL Server set operation");
      if (output.mode == Mode::JsonAuto && !s.setOperation && s.tables.empty())
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "FOR JSON AUTO requires at least one table in FROM");
      if (output.elements != XmlElementPolicy::None && output.mode == Mode::XmlExplicit)
        c.report(DiagnosticCode::InvalidQueryShape, output.origin, "FOR XML EXPLICIT does not use the ELEMENTS directive");
      if ((output.xmlSchema && output.mode != Mode::XmlAuto && output.mode != Mode::XmlRaw) ||
          (output.xmlData && output.mode == Mode::XmlPath) || (output.xmlData && output.xmlSchema))
        c.report(DiagnosticCode::InvalidQueryShape, output.origin,
                 "XML output schema directives are incompatible with this mode or each other");
    }
    for (const auto &p : s.projections) {
      const auto expression=ids.at(p.expression);
      auto alias = p.alias ? (c.options.extension == SqlExtension::DuckDb
          ? c.ast.identifier(p.alias->identifier) : identifier(c, *p.alias)) : std::string{};
      if (!p.alias && c.dialect == Dialect::PostgreSQL) {
        auto field=expression;
        bool collated = false;
        while (m.expressions.at(field).kind == ExprKind::Subscript ||
               m.expressions.at(field).kind == ExprKind::Collate) {
          collated = collated || m.expressions.at(field).kind == ExprKind::Collate;
          field = m.expressions.at(field).operands.front();
        }
        const auto &base=m.expressions.at(field);
        if (collated && base.kind == ExprKind::Call && !base.name.empty()) alias = base.name.back();
        else if (base.kind == ExprKind::AtTimeZone && c.options.extension != SqlExtension::DuckDb) alias = "timezone";
        else if (base.kind==ExprKind::ArrayConstructor) alias="array";
        else if (field!=expression && base.kind==ExprKind::Name && !base.name.empty()) alias=base.name.back();
        else if (field==expression && base.kind==ExprKind::Call &&
                 !base.name.empty() && base.name.back()=="generate_series") alias=base.name.back();
      }
      auto projection = lowerProjection(p, ids);
      projection.alias = std::move(alias);
      projection.implicitAlias = !p.alias && !projection.alias.empty();
      if (p.sqlServerAssignment) projection.sqlServerAssignment = lowerSqlServerAssignment(*p.sqlServerAssignment);
      m.projections.push_back(std::move(projection));
    }
    if (m.sqlServerAssignsFromSelect()) {
      const auto origin = m.projections.front().sqlServerAssignment->variable.origin;
      if (loweringDepth != 1 || s.setOperation || s.target || s.sqlServerOutput)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "SQL Server variable assignments require a standalone SELECT without a set operation, INTO or FOR output");
      std::unordered_set<std::string> written;
      for (const auto &projection : m.projections) {
        const auto &variable = projection.sqlServerAssignment->variable;
        if (!written.insert(scalarNameKey(variable.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, variable.origin,
                   "SQL Server SELECT assigns the same variable more than once: " + variable.name);
      }
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (!s.clickHouseScalars.empty()) {
      ctes.scalars = std::make_unique<std::unordered_map<std::string, Ctes::Scalar>>();
      for (const auto &item : s.clickHouseScalars) {
        checkStop(c);
        auto name = identifier(c, item.name);
        const auto value = ids.at(item.expression);
        // Keep a reference to the defining query instead of cloning the
        // expression into every use (especially chains of repeated aliases).
        const Ctes::Scalar symbol{{m.id, value}, item.origin.end};
        if (!ctes.scalars->emplace(name, symbol).second)
          c.report(DiagnosticCode::DuplicateAlias, item.name.range, "duplicate scalar WITH name: " + name);
        m.clickHouseScalars.push_back({std::move(name), value, item.origin});
      }
    }
    std::unordered_set<std::string> localCtes;
    if (!s.ctes.empty()) ctes.local.reserve(s.ctes.size());
    if (s.recursiveWith)
      for (const auto &syntax : s.ctes)
        ctes.local[cteKey(identifier(c, syntax.name))] = {};
    m.ctes.resize(s.ctes.size());
    for (const auto index : cteDependencyOrder(s)) {
      const auto &syntax = s.ctes[index];
      ModelSelect::CTE out;
      out.name = identifier(c, syntax.name);
      out.materialization = syntax.materialization;
      const auto key = cteKey(out.name);
      if (!localCtes.insert(key).second)
        c.report(DiagnosticCode::DuplicateAlias, syntax.range,
                 "duplicate CTE name: " + out.name);
      const auto &body=c.ast.query(syntax.query);
      const bool writes=body.kind!=StatementKind::Select;
      if (writes && loweringDepth != 1 && !commandBody)
        c.report(DiagnosticCode::InvalidQueryShape,syntax.range,
                 "a data-modifying CTE must belong to a top-level statement");
      const bool fabric = c.options.extension == SqlExtension::FabricWarehouse;
      if (fabric) fabricCteDefinitions.push_back(key);
      // For implicit recursion, build a working descriptor only when the
      // step actually names this CTE. Schema-qualified tables remain physical.
      bool recursiveStep = s.recursiveWith;
      if (!recursiveStep && body.setOperation && body.ctes.empty() &&
          detail::allowsRecursiveStep(c.dialect, c.options.extension, false, !syntax.columns.empty(), *body.setOperation)) {
        const auto &step = c.ast.query(body.setOperation->right);
        recursiveStep = std::any_of(step.tables.begin(), step.tables.end(), [&](const auto &table) {
          return table.name.size() == 1 && cteKey(identifier(c, table.name.front())) == key;
        });
      }
      out.query = run(body, ctes, outer, recursiveStep ? &syntax : nullptr);
      if (fabric) fabricCteDefinitions.pop_back();
      const auto &lowered=c.model.queries[out.query-1];
      const bool returns=!writes || !lowered.returning.empty();
      auto definition = output(lowered, OutputUse::Relation);
      deduplicateDuckDbColumns(definition);
      definition.name = out.name;
      if (!syntax.columns.empty()) {
        if (syntax.columns.size() > c.options.limits.columnsPerQuery)
          limit("CTE column count limit exceeded");
        chargeColumns(syntax.columns.size());
        if (definition.arityKnown &&
            (definition.columns.size() < syntax.columns.size() ||
             (c.dialect != Dialect::PostgreSQL && definition.columns.size() != syntax.columns.size())))
          c.report(DiagnosticCode::InvalidQueryShape, syntax.range,
                   "CTE column list does not match query output count");
        for (const auto &name : syntax.columns) {
          out.columns.push_back(identifier(c, name));
          out.columnOrigins.push_back(name.range);
        }
        outputUsage.declaration(out.query, syntax.columns);
        assignCteColumns(definition, out.columns, syntax.range);
      }
      applySqliteBooleanOutputNames(definition);
      if (syntax.search || syntax.cycle) bindCteTraversal(syntax, m, out, definition, ids);
      out.definition = std::make_shared<const TableDefinition>(std::move(definition));
      ctes.local[key] = {out.query, out.definition, 0, 0, out.materialization, returns};
      m.ctes[index] = std::move(out);
    }
    if (s.setOperation) {
      if (m.derbyCursor && m.derbyCursor->mode == DerbyCursorMode::Update)
        c.report(DiagnosticCode::InvalidQueryShape, m.derbyCursor->origin,
                 "Derby FOR UPDATE requires a simple SELECT over one base table");
      auto set = *s.setOperation;
      const auto leftBegin = c.model.queries.size();
      const auto beforeOperands = ctes.mySqlWithClauses;
      set.left = run(c.ast.query(set.left), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes = ctes.mySqlWithClauses != beforeOperands;
      auto definition = output(c.model.queries.at(set.left - 1));
      // A WITH local to a PostgreSQL UNION may introduce independent helpers.
      // It was bound above without the working table. A local binding of the
      // same name shadows the outer CTE in both arms.
      const bool recursiveCandidate = recursiveCte && set.kind == SetKind::Union &&
          (s.ctes.empty() || (activeProfile() == DialectProfile{Dialect::PostgreSQL} &&
                              !ctes.local.count(cteKey(identifier(c, recursiveCte->name)))));
      if (recursiveCandidate) {
        const auto name = identifier(c, recursiveCte->name);
        if (s.limit.count && hasFeatureGrammar(activeProfile(), SqlFeature::BoundedRecursiveUnion)) {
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
          std::vector<std::string> names;
          for (const auto &column : recursiveCte->columns)
            names.push_back(identifier(c, column));
          assignCteColumns(working, names, recursiveCte->range);
        }
        applySqliteBooleanOutputNames(working);
        const auto member = static_cast<QueryId>(c.model.queries.size() + 1);
        ctes.local[cteKey(name)] = {set.left, std::make_shared<const TableDefinition>(std::move(working)), m.id, member};
      }
      set.right = run(c.ast.query(set.right), ctes, outer, nullptr, false, false, mySqlQueryCtes);
      set.mySqlSharedCtes |= ctes.mySqlWithClauses != beforeOperands &&
          (!s.orderBy.empty() || s.limit.count || s.limit.offset);
      const auto &member = c.model.queries.at(set.right - 1);
      if (c.dialect == Dialect::MySQL && member.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      const auto right = output(member);
      if (recursiveCandidate && validateRecursiveMember(s, member, m.id)) {
        set.recursive = true;
        const bool declaredPostgresColumns = activeProfile() == DialectProfile{Dialect::PostgreSQL} &&
                                             !recursiveCte->columns.empty();
        if ((!definition.arityKnown && !declaredPostgresColumns) ||
            (!definition.complete && recursiveCte->columns.empty()))
          c.report(DiagnosticCode::UnsupportedSyntax, s.range,
                   "recursive CTE seed output needs a known shape and named columns");
      }
      m.setOperation = set;
      const auto &seed = c.model.queries.at(set.left - 1);
      if (seed.googleSqlValueTable && member.googleSqlValueTable) {
        auto valueTable = std::make_shared<ModelGoogleSqlValueTable>();
        valueTable->syntax = seed.googleSqlValueTable->syntax;
        valueTable->arityKnown = seed.googleSqlValueTable->arityKnown && member.googleSqlValueTable->arityKnown;
        m.googleSqlValueTable = std::move(valueTable);
      } else if (seed.googleSqlValueTable || member.googleSqlValueTable) {
        c.report(DiagnosticCode::InvalidQueryShape, set.origin,
                 "GoogleSQL set operands must agree on whether they produce value tables");
      }
      if (!m.googleSqlValueTable && definition.arityKnown && right.arityKnown &&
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
        column.origin = s.range;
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
        const auto order = lowerOrder(sourceOrder);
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
                   !(isMySqlDialect(c.dialect)))
          c.report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                   "set ORDER BY in this baseline accepts output names or "
                   "column positions");
        else
          bind(m, order.expression, {0}, true, ctes, {}, pendingQueries, shape);
      }
      bindFill({0}, {}, shape);
      bind(m, m.cubridOrderFilter, {0}, true, ctes, {}, pendingQueries, shape);
      m.limit = ids.at(s.limit.count);
      m.offset = ids.at(s.limit.offset);
      m.limitSyntax = s.limit.syntax;
      m.limitWithTies = s.limit.withTies;
      m.limitUnit = s.limit.unit;
      if (s.limit.rowNumberRange) {
        const auto &range = *s.limit.rowNumberRange;
        m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
        for (const auto endpoint : {m.rowNumberRange->first, m.rowNumberRange->last})
          bind(m, endpoint, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
      }
      bind(m, m.limit, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      bind(m, m.offset, {}, false, ctes, {}, pendingQueries,
           std::make_shared<const Shape>());
      const auto id = m.id;
      c.model.queries[id - 1] = std::move(m);
      bindingOrder.push_back(id);
      return id;
    }
    auto tables = s.tables;
    std::size_t tableOffset = 0;
    if (s.tiDbIndexAdvisor) {
      auto command = std::make_shared<TiDbIndexAdvisor>(*s.tiDbIndexAdvisor);
      command->queryText = ids.at(command->queryText);
      m.tiDbIndexAdvisor = std::move(command);
    }
    if (s.prepared) {
      auto &prepared = m.prepared.emplace();
      prepared.action = s.prepared->action;
      prepared.all = s.prepared->all;
      const bool immediate = prepared.action == PreparedAction::ExecuteImmediate;
      if (!prepared.all && !immediate) prepared.name = identifier(c, s.prepared->name);
      prepared.parameterCount = s.prepared->parameterCount;
      for (const auto &type : s.prepared->parameterTypes)
        prepared.parameterTypes.push_back(lowerTypeSpec(c, type));
      prepared.source = ids.at(s.prepared->source);
      if (c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::Trino) prepared.preservesHandles = true;
      if (immediate) {
        const auto &payload = m.expressions.at(prepared.source);
        if (const auto checked = analyzeTrinoImmediate(c, payload)) {
          prepared.parameterCount = checked->argumentCount;
          prepared.preservesHandles = checked->preservesScope;
          if (*prepared.parameterCount != s.prepared->arguments.size())
            c.report(DiagnosticCode::InvalidQueryShape, payload.origin,
                     "EXECUTE IMMEDIATE USING argument count does not match the SQL literal");
        }
      } else if (prepared.source) {
        inspectPreparedSource(c, m.expressions.at(prepared.source), prepared);
      }
      for (auto argument : s.prepared->arguments) {
        prepared.arguments.push_back(ids.at(argument));
        if (c.dialect != Dialect::Trino) continue;
        if (const auto range = trinoColumnOrQuery(c, argument))
          c.report(DiagnosticCode::InvalidQueryShape, *range,
                   "Trino EXECUTE USING requires expressions without column references or subqueries");
      }
      if (prepared.action == PreparedAction::Execute || immediate)
        m.transactionEffect = TransactionEffect::Dynamic;
    }
    if (s.target && !s.druidIngestion) {
      const auto targetName = qualified(c, s.target->name);
      for (std::size_t i = 0; i < tables.size(); ++i) {
        const auto tableName = qualified(c, tables[i].name);
        const auto symbol =
            tables[i].alias
                ? identifier(c, *tables[i].alias)
                : (!tableName.empty() ? tableName.back() : std::string{});
        if ((s.targetInTables || (c.dialect == Dialect::SQLServer &&
                                  s.kind != StatementKind::Merge)) &&
            ((tableName == targetName && !(isMySqlDialect(c.dialect) &&
                 s.kind==StatementKind::Delete && tables[i].alias)) ||
             (targetName.size() == 1 && symbol == targetName.back()))) {
          m.targetTable = i;
          break;
        }
      }
      if (s.targetInTables && !m.targetTable)
        c.report(DiagnosticCode::UnknownTable, s.target->range,
                 "DML target is not present in FROM/JOIN");
      if (!m.targetTable) {
        tables.insert(tables.begin(), *s.target);
        m.targetTable = 0;
        tableOffset = 1;
      }
    }
    lowerTablesBlock(s, m, tables, tableOffset, ids, ctes, outer, mySqlQueryCtes, pendingQueries);
    for (auto argument : s.arguments)
      m.arguments.push_back(ids[argument]);
    if (s.sqlServerExecute) {
      m.sqlServerExecute = s.sqlServerExecute;
      auto &execute = *m.sqlServerExecute;
      if (execute.returnStatus) execute.returnStatus = ids.at(execute.returnStatus);
      if (execute.moduleVariable) execute.moduleVariable = ids.at(execute.moduleVariable);
      if (execute.dynamic) {
        for (auto &fragment : execute.dynamic->command) fragment = ids.at(fragment);
        if (execute.dynamic->principal) execute.dynamic->principal = ids.at(execute.dynamic->principal);
      }
      if (execute.spExecuteSql) {
        auto &system = *execute.spExecuteSql;
        if (system.statement) system.statement = ids.at(system.statement);
        if (system.declarations) system.declarations = ids.at(system.declarations);
      }
      m.transactionEffect = TransactionEffect::Dynamic;
    }
    for (const auto &window : s.namedWindows) {
      ModelSelect::NamedWindow out;
      out.name = identifier(c, window.name);
      out.specification = window.specification;
      out.source=window.source;
      out.origin = window.name.range;
      for (auto key : window.keys)
        out.keys.push_back(ids.at(key));
      m.namedWindows.push_back(std::move(out));
    }
    m.prewhere = ids[s.prewhere];
    m.qualify = ids[s.qualify];
    if (s.teradataSample) {
      auto sample = std::make_shared<TeradataSample>(*s.teradataSample);
      for (auto &group : sample->groups) group.predicate = ids.at(group.predicate);
      m.teradataSample = std::move(sample);
    }
    if (s.exasolSkyline) {
      auto skyline = std::make_shared<ExasolSkyline>(*s.exasolSkyline);
      for (auto &term : skyline->terms) term.expression = ids[term.expression];
      for (auto &key : skyline->partitionBy) key = ids[key];
      m.exasolSkyline = std::move(skyline);
    }
    if (s.manticoreOptions) {
      auto options = std::make_shared<std::vector<BasicManticoreQueryOption<std::string>>>();
      for (const auto &written : *s.manticoreOptions) {
        auto &option = options->emplace_back();
        option.name = identifier(c, written.name);
        option.value = ids.at(written.value);
        option.origin = written.origin;
        for (const auto &[key, weight] : written.weights)
          option.weights.emplace_back(identifier(c, key), weight);
      }
      m.manticoreOptions = std::move(options);
    }
    if (s.tdengineWindow) {
      m.tdengineWindow = s.tdengineWindow;
      for (auto &key : m.tdengineWindow->keys) key = ids.at(key);
      for (auto &value : m.tdengineWindow->fillValues) value = ids.at(value);
    }
    if (s.questDbLatest) {
      m.questDbLatest = s.questDbLatest;
      m.questDbLatest->timestamp = ids.at(m.questDbLatest->timestamp);
      for (auto &key : m.questDbLatest->keys) key = ids.at(key);
    }
    if (s.questDbSample) {
      m.questDbSample = s.questDbSample;
      for (auto &fill : m.questDbSample->fill) fill.value = ids.at(fill.value);
    }
    m.systemTime = ids[s.systemTime];
    m.verticaProjectionSegmentation = ids.at(s.verticaProjectionSegmentation);
    m.fabricWarehouseFromFirst = s.fabricWarehouseFromFirst;
    m.fabricWarehouseOrderAll = s.fabricWarehouseOrderAll;
    m.fabricWarehouseSnapshot = s.fabricWarehouseSnapshot;
    m.groupByAll = s.groupByAll;
    m.groupQuantifier = s.groupQuantifier;
    if (s.cqlRead) {
      m.cqlRead = s.cqlRead;
      m.cqlRead->perPartitionLimit = ids.at(s.cqlRead->perPartitionLimit);
    }
    if (s.cqlWrite) {
      m.cqlWrite = s.cqlWrite;
      m.cqlWrite->ttl = ids.at(s.cqlWrite->ttl);
      m.cqlWrite->timestamp = ids.at(s.cqlWrite->timestamp);
    }
    if (s.limitBy) {
      m.limitBy = *s.limitBy;
      m.limitBy->count = ids.at(m.limitBy->count);
      m.limitBy->offset = ids.at(m.limitBy->offset);
      for (auto &key : m.limitBy->keys) key = ids.at(key);
      for (auto &item : m.limitBy->order) item.expression = ids.at(item.expression);
    }
    if (s.vitessSequence) {
      auto read = std::make_shared<VitessSequenceRead>(*s.vitessSequence);
      read->count = ids.at(read->count);
      m.vitessSequence = std::move(read);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.where = ids[s.where];
    if (const auto &cursor = s.currentOf) {
      auto &positioned = m.currentOf.emplace();
      positioned.name = identifier(c, cursor->name);
      positioned.kind = cursor->kind;
      positioned.origin = cursor->origin;
      positioned.nameOrigin = cursor->nameOrigin;
      if (c.dialect == Dialect::PostgreSQL || cursor->kind == CursorReferenceKind::Variable) {
        const auto local = std::find_if(names.localSymbols().begin(), names.localSymbols().end(), [&](const auto &symbol) {
          if (symbol.name.size() != 1 || symbol.name.front() != positioned.name)
            return false;
          return c.dialect != Dialect::PostgreSQL ||
              (symbol.sqlType && !symbol.sqlType->arrayDimensions &&
               !symbol.sqlType->opaqueName.empty() && symbol.sqlType->opaqueName.back() == "refcursor");
        });
        if (local != names.localSymbols().end()) positioned.localSymbol = local->symbol;
      }
    }
    if (s.rowPolicy) {
      const auto &source = *s.rowPolicy;
      auto policy = std::make_shared<ModelRowPolicy>();
      policy->action = source.action;
      policy->name = identifier(c, source.name);
      policy->behavior = source.behavior;
      policy->command = source.command;
      policy->ifExists = source.ifExists;
      policy->dropBehavior = source.dropBehavior;
      policy->check = ids.at(source.check);
      if (source.newName) policy->newName = identifier(c, *source.newName);
      for (const auto &role : source.roles) {
        const auto name = role.name ? std::optional<std::string>{identifier(c, *role.name)} : std::nullopt;
        policy->roles.push_back({role.kind, name});
      }
      m.rowPolicy = std::move(policy);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      if (m.targetTable) {
        const auto &table = m.tables.at(*m.targetTable);
        if (table.definition && table.definition->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   "PostgreSQL row policies require a table");
      }
    }
    m.having = ids[s.having];
    if (s.hierarchy) {
      m.hierarchy = s.hierarchy;
      m.hierarchy->startWith = ids.at(s.hierarchy->startWith);
      m.hierarchy->connectBy = ids.at(s.hierarchy->connectBy);
    }
    m.limit = ids[s.limit.count];
    m.offset = ids[s.limit.offset];
    m.limitSyntax = s.limit.syntax;
    m.limitWithTies = s.limit.withTies;
    m.limitUnit = s.limit.unit;
    if (s.limit.rowNumberRange) {
      const auto &range = *s.limit.rowNumberRange;
      m.rowNumberRange = RowNumberRange{ids.at(range.first), ids.at(range.last), range.origin};
    }
    for (auto id : s.groupBy)
      m.groupBy.push_back(ids[id]);
    for (const auto &binding : s.couchbaseBindings)
      m.couchbaseBindings.push_back({binding.kind, identifier(c, binding.name), ids.at(binding.value), binding.origin});
    if (m.ksqlQuery && m.ksqlQuery->partition)
      for (auto &id : m.ksqlQuery->partition->keys) id = ids.at(id);
    for(const auto &set:s.groupingSets) {
      std::vector<ExprId> mapped;for(auto id:set)mapped.push_back(ids.at(id));m.groupingSets.push_back(std::move(mapped));
    }
    m.accessDistinctRow = s.accessDistinctRow;
    m.irisDistinctBy = s.irisDistinctBy;
    m.irisNoLock = s.irisNoLock;
    for (const auto key : s.distinctOn)
      m.distinctOn.push_back(ids.at(key));
    for (const auto &order : s.orderBy)
      m.orderBy.push_back(lowerOrder(order));
    if (s.sparkPartitioning) {
      auto partition = std::make_shared<SparkPartitioning>(*s.sparkPartitioning);
      for (auto &key : partition->keys) key = ids.at(key);
      for (auto &key : partition->localOrder) key = lowerOrder(key);
      m.sparkPartitioning = std::move(partition);
    }
    lowerDdlSyntaxBlock(s, m, ids, trigger, ctes, pendingQueries);
    if (s.target && m.targetTable) {
      m.target = m.tables[*m.targetTable];
      if (m.target->definition && m.target->definition->monetDbAccessMode) {
        const auto mode = *m.target->definition->monetDbAccessMode;
        const bool insert = m.kind == StatementKind::Insert;
        const bool update = m.kind == StatementKind::Update || m.kind == StatementKind::Delete || m.kind == StatementKind::Merge;
        if ((insert && mode == MonetDbAccessMode::ReadOnly) || (update && mode != MonetDbAccessMode::ReadWrite))
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "MonetDB table access mode does not allow this write");
      }
      if (m.target->definition && m.target->definition->snowflakeDynamicTable)
        c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                 "Snowflake dynamic tables are read-only");
      if (m.target->sqlServerTriggerRowset)
        c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                 "SQL Server inserted and deleted trigger rowsets are read-only");
      if (m.target->sqlServerTableVariable) {
        const auto *binding = sqlServerLocalTableBinding(names, m.target->name.front());
        if (binding && binding->readOnly)
          c.report(DiagnosticCode::InvalidQueryShape, m.target->sourceNameOrigin,
                   "table-valued parameter " + binding->name() + " is READONLY");
      }
    }
    for (const auto &r : s.relations) {
      ModelRelation out;
      out.left = r.left;
      out.right = r.right;
      out.table = r.table + tableOffset;
      const bool explicitLateral = lowerLateralAsApply(s, r);
      out.join = explicitLateral && r.join == JoinKind::Inner ? JoinKind::Cross : r.join;
      if (c.dialect == Dialect::Trino && r.right) {
        const auto &right = s.relations.at(r.right - 1);
        if (!right.left && s.tables.at(right.table).trinoUnnest) {
          if (r.condition) {
            const auto &on = c.ast.expression(r.condition);
            if (on.kind != ExprKind::Boolean || asciiUpper(on.value) != "TRUE")
              c.report(DiagnosticCode::InvalidQueryShape, on.range, "Trino JOIN involving UNNEST requires ON TRUE");
          } else if (!r.usingColumns.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, r.usingColumns.front().range,
                     "Trino JOIN involving UNNEST requires ON TRUE");
          }
        }
      }
      if (isMySqlDialect(c.dialect) && r.join == JoinKind::Cross && (r.condition || !r.usingColumns.empty())) {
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
          timeJoin->sameNameKeys.push_back({identifier(c, key.name), key.origin});
        out.questDbTimeJoin = std::move(timeJoin);
      }
      out.condition = explicitLateral ? 0 : ids[r.condition];
      out.natural = r.natural;
      out.lateral = r.lateral;
      out.implicitLateral = r.implicitLateral;
      out.fixedOrder = r.fixedOrder;
      out.comma = r.comma;
      if (c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SparkSql || c.dialect == Dialect::Snowflake)
        out.sourceLateralKeyword = r.explicitLateral;
      if(c.dialect==Dialect::PostgreSQL) out.sourceJoinKind=r.join;
      for (const auto &col : r.usingColumns)
        out.usingColumns.push_back(identifier(c, col));
      m.relations.push_back(std::move(out));
    }
    m.from = s.from;
    m.sourceFrom = s.from;
    if (s.pragma) {
      const auto &in = *s.pragma;
      m.pragma = ModelPragma{qualified(c, in.name), in.style, ids.at(in.argument)};
    }
    if (s.sqliteMaintenance) {
      const auto &in = *s.sqliteMaintenance;
      const auto filename = ids.at(in.filename);
      m.sqliteMaintenance = ModelSqliteMaintenance{in.action, qualified(c, in.target), filename, in.targetRange};
      if (in.action == SqliteMaintenanceAction::Vacuum)
        m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
      bind(m, filename, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
    }
    if (s.sqlServerUpdateStatistics) {
      const auto &syntax = *s.sqlServerUpdateStatistics;
      auto &statistics = m.sqlServerUpdateStatistics.emplace();
      statistics.table = qualified(c, syntax.table);
      statistics.parenthesized = syntax.parenthesized;
      statistics.options = syntax.options;
      statistics.tableOrigin = syntax.tableOrigin;
      std::set<std::string> written;
      for (const auto &part : syntax.statistics) {
        checkStop(c);
        auto name = identifier(c, part);
        if (!written.insert(name).second)
          c.report(DiagnosticCode::InvalidQueryShape, part.range, "statistics name appears more than once");
        statistics.statistics.push_back(std::move(name));
      }
      if (catalog && !catalog->findTable(names, statistics.table) &&
          catalog->tableLookupComplete(names, statistics.table))
        c.report(DiagnosticCode::UnknownTable, statistics.tableOrigin,
                 "UPDATE STATISTICS target not found in the supplied catalog");
      validateSqlServerStatisticsOptions(c, statistics.options, false);
    }
    if (const auto &source = s.sqlServerPartitionDdl) {
      auto command = std::make_shared<ModelSqlServerPartition>();
      command->action = source->action;
      command->name = identifier(c, source->name);
      command->origin = source->origin;
      command->nameOrigin = source->nameOrigin;
      if (source->function) command->function = identifier(c, *source->function);
      if (source->collation) command->collation = identifier(c, *source->collation);
      if (source->parameterType) command->parameterType = lowerTypeSpec(c, *source->parameterType);
      command->rangeRight = source->rangeRight;
      command->allFilegroups = source->allFilegroups;
      for (const auto &filegroup : source->filegroups) command->filegroups.push_back(identifier(c, filegroup));
      for (const auto boundary : source->boundaries) {
        const auto value = ids.at(boundary);
        bind(m, value, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        command->boundaries.push_back(value);
      }
      m.sqlServerPartitionDdl = std::move(command);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
      validateSqlServerPartitionDdl(c, m);
    }
    if (s.sqlServerCreateStatistics) {
      const auto &syntax = *s.sqlServerCreateStatistics;
      auto &statistics = m.sqlServerCreateStatistics.emplace();
      statistics.name = identifier(c, syntax.name);
      statistics.table = qualified(c, syntax.table);
      statistics.tableOrigin = syntax.tableOrigin;
      statistics.filter = ids.at(syntax.filter);
      statistics.options = syntax.options;
      for (const auto &column : syntax.columns)
        statistics.columns.push_back(identifier(c, column));
      const auto *definition = m.tables.empty() ? nullptr : m.tables.front().definition.get();
      validateTargetColumns(statistics.columns, syntax.columns, definition, "statistics");
      validateSqlServerStatisticsOptions(c, statistics.options, true, statistics.filter != 0);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (!s.sqlServerDropStatistics.empty()) {
      std::set<std::pair<std::vector<std::string>, std::string>> written;
      for (const auto &target : s.sqlServerDropStatistics) {
        checkStop(c);
        auto table = qualified(c, target.table);
        auto name = identifier(c, target.name);
        auto key = table;
        auto keyName = name;
        if (catalog && catalog->columnNameEquals("a", "A")) {
          for (auto &part : key) part = asciiUpper(part);
          keyName = asciiUpper(name);
        }
        if (!written.emplace(std::move(key), std::move(keyName)).second)
          c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics name appears more than once on this relation");
        if (catalog && catalog->current()) {
          if (!catalog->findTable(names, table) && catalog->tableLookupComplete(names, table))
            c.report(DiagnosticCode::UnknownTable, target.origin, "DROP STATISTICS target not found in the supplied catalog");
          const auto matches = [&](const auto &index) {
            checkStop(c);
            return columnEquals(index, name);
          };
          if (!catalog->matchingTableObjects(names, table, CatalogObjectKind::Index, 1, matches).empty())
            c.report(DiagnosticCode::InvalidQueryShape, target.nameOrigin, "statistics owned by an index require DROP INDEX");
        }
        m.sqlServerDropStatistics.push_back({std::move(table), std::move(name), target.origin, target.nameOrigin});
      }
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.postgresStatistics) {
      const auto &syntax = *s.postgresStatistics;
      auto &statistics = m.postgresStatistics.emplace();
      statistics.action = syntax.action;
      statistics.ifExists = syntax.ifExists;
      statistics.ifNotExists = syntax.ifNotExists;
      statistics.kinds = syntax.kinds;
      statistics.elements = syntax.elements;
      statistics.target = syntax.target;
      statistics.targetOrigin = syntax.targetOrigin;
      statistics.dropBehavior = syntax.dropBehavior;
      if (syntax.newName) statistics.newName = identifier(c, *syntax.newName);
      if (syntax.relationAlias) statistics.relationAlias = identifier(c, *syntax.relationAlias);
      statistics.owner.kind = syntax.owner.kind;
      if (syntax.owner.name) statistics.owner.name = identifier(c, *syntax.owner.name);
      for (const auto &name : syntax.names) statistics.names.push_back(qualified(c, name));
      for (auto &element : statistics.elements) element.expression = ids.at(element.expression);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.sqlServerBulkInsert) {
      const auto &syntax = *s.sqlServerBulkInsert;
      auto bulk = std::make_shared<BasicSqlServerBulkInsert<std::string>>();
      bulk->sourceKind = syntax.sourceKind;
      bulk->format = syntax.format;
      bulk->sourceLocation = syntax.sourceLocation;
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      for (const auto &item : syntax.options) {
        BasicSqlServerBulkOption<std::string> option{item.kind, true, item.ignored, item.origin};
        std::visit([&](const auto &value) {
          using Value = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<Value, std::vector<BasicSqlServerBulkOrder<NamePart>>>) {
            std::vector<BasicSqlServerBulkOrder<std::string>> columns;
            columns.reserve(value.size());
            for (const auto &column : value) {
              checkStop(c);
              auto name = identifier(c, column.column);
              if (!item.ignored && definition && definition->complete &&
                  std::none_of(definition->columns.begin(), definition->columns.end(), [&](const auto &candidate) {
                    return columnEquals(candidate.name, name);
                  }))
                c.report(DiagnosticCode::UnknownColumn, column.column.range, "BULK INSERT ORDER column not found");
              columns.push_back({std::move(name), column.descending, column.origin});
            }
            option.value = std::move(columns);
          } else {
            option.value = value;
          }
        }, item.value);
        bulk->options.push_back(std::move(option));
      }
      m.sqlServerBulkInsert = std::move(bulk);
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
        c.report(DiagnosticCode::InvalidQueryShape, s.range, copyIdentity
            ? "Fabric COPY with IDENTITY_INSERT ON must map the IDENTITY column in its column list"
            : "Fabric COPY with IDENTITY_INSERT OFF requires a column list that omits the IDENTITY column");
      m.setExt<BasicFabricCopy<std::string>>(std::move(copy));
    }
    if (s.copy) {
      const auto &syntax = *s.copy;
      auto copy = std::make_shared<ModelCopy>();
      static_cast<CopyOptions &>(*copy) = syntax;
      copy->columns = qualified(c, syntax.columns);
      copy->forceQuote = qualified(c, syntax.forceQuote);
      copy->forceNotNull = qualified(c, syntax.forceNotNull);
      copy->forceNull = qualified(c, syntax.forceNull);
      if (const auto error = copyOptionError(*copy, s.range)) c.report(error->code, error->range, error->message);
      const auto checkColumns = [&](const auto &cols, const auto &parts, bool force) {
        std::set<std::string> seen;
        for (std::size_t i = 0; i < cols.size(); ++i) {
          checkStop(c);
          if (!force && !seen.insert(cols[i]).second)
            c.report(DiagnosticCode::InvalidQueryShape, parts[i].range, "COPY column appears more than once");
          if (m.target && m.target->definition && m.target->definition->complete &&
              std::none_of(m.target->definition->columns.begin(),m.target->definition->columns.end(),
                           [&](const auto &column){return columnEquals(column.name,cols[i]);}))
            c.report(DiagnosticCode::UnknownColumn, parts[i].range, "COPY column not found in the supplied catalog");
          if (force && !copy->columns.empty() && std::find(copy->columns.begin(),copy->columns.end(),cols[i])==copy->columns.end())
            c.report(DiagnosticCode::InvalidQueryShape, parts[i].range, "COPY FORCE column is not in the transfer column list");
        }
      };
      checkColumns(copy->columns, syntax.columns, false);
      checkColumns(copy->forceQuote, syntax.forceQuote, true);
      checkColumns(copy->forceNotNull, syntax.forceNotNull, true);
      checkColumns(copy->forceNull, syntax.forceNull, true);
      if (s.where && !pendingQueries.queries.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.expressions.at(ids.at(s.where)).origin,
                 "COPY WHERE does not accept a subquery");
      m.copy = std::move(copy);
    }
    if (s.vacuum) {
      using Kind = VacuumOptionKind;
      const auto &in = *s.vacuum;
      auto vacuum = std::make_shared<ModelVacuum>();
      const bool analyzeStatement = s.kind == StatementKind::PostgresAnalyze;
      const std::string command = analyzeStatement ? "ANALYZE" : "VACUUM";
      vacuum->legacyAnalyzeOptions = in.legacyAnalyzeOptions;
      vacuum->options = in.options;
      const auto last = [&](Kind kind) -> const VacuumOption * {
        const auto option = std::find_if(in.options.rbegin(), in.options.rend(),
                                         [&](const auto &value) { return value.kind == kind; });
        return option == in.options.rend() ? nullptr : &*option;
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
      for (const auto &target : in.targets) {
        checkStop(c);
        auto name = qualified(c, target.name);
        auto columns = qualified(c, target.columns);
        if (!columns.empty() && !analyze)
          c.report(DiagnosticCode::InvalidQueryShape, target.columns.front().range,
                   "VACUUM column lists require the ANALYZE option");
        if (catalog) {
          const auto table = catalog->findTable(names, name);
          if (!table && catalog->tableLookupComplete(names, name))
            c.report(DiagnosticCode::UnknownTable, {target.name.front().range.begin, target.name.back().range.end},
                     command + " target not found in supplied catalog snapshot");
          if (table && table->complete && table->arityKnown) for (std::size_t i = 0; i < columns.size(); ++i) {
            if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                  return catalog->columnNameEquals(column.name, columns[i]);
                }))
              c.report(DiagnosticCode::UnknownColumn, target.columns[i].range,
                       command + " column not found in supplied catalog snapshot");
          }
        }
        vacuum->targets.push_back({std::move(name), std::move(columns), target.origin, target.only, target.descendants});
      }
      m.vacuum = std::move(vacuum);
      m.transactionEffect = analyzeStatement ? TransactionEffect::TransactionalDdl : TransactionEffect::ForbiddenInTransaction;
    }
    if (s.kind == StatementKind::PostgresCheckpoint)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.mysqlHandler) {
      const auto &input = *s.mysqlHandler;
      auto command = std::make_shared<ModelMySqlHandler>();
      command->action = input.action;
      command->name = qualified(c, input.name);
      command->nameOrigin = input.nameOrigin;
      command->indexOrigin = input.indexOrigin;
      command->access = input.access;
      if (input.index) command->index = identifier(c, *input.index);
      if (input.alias) command->alias = identifier(c, *input.alias);
      if (input.action == MySqlHandlerAction::Open && catalog) {
        const auto table = catalog->findTable(names, command->name);
        if (table && table->kind != ObjectKind::Table)
          c.report(DiagnosticCode::InvalidQueryShape, input.nameOrigin, "HANDLER OPEN requires a base table");
        else if (!table && catalog->current() && catalog->tableLookupComplete(names, command->name))
          c.report(DiagnosticCode::UnknownTable, input.nameOrigin, "HANDLER OPEN table not found");
      }
      if (input.action == MySqlHandlerAction::Read) {
        const auto *script = dynamic_cast<const ScriptContext *>(catalog);
        const auto active = script ? script->mysqlHandler(command->name.front()) : std::nullopt;
        ModelTable table;
        table.name = command->name; // The open handle's name is the visible SQL qualifier.
        table.alias = command->name.front();
        if (active && active->open) {
          if (auto definition = catalog->findTable(names, active->table)) {
            chargeColumns(definition->columns.size());
            if (command->index && !s.arguments.empty()) {
              auto keys = asciiUpper(*command->index) == "PRIMARY" && definition->primaryKeyKnown
                  ? definition->primaryKey : catalog->tableIndexKeys(names, active->table, *command->index);
              if (!keys.empty() && s.arguments.size() > keys.size())
                c.report(DiagnosticCode::InvalidQueryShape, input.indexOrigin,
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
      m.mysqlHandler = std::move(command);
    }
    if (s.tableLock) {
      const auto &input = *s.tableLock;
      auto lock = std::make_shared<ModelTableLock>();
      lock->mode = input.mode;
      lock->nowait = input.nowait;
      lock->waitSeconds = input.waitSeconds;
      lock->decimalWaitSeconds = input.decimalWaitSeconds;
      std::set<std::pair<std::string, std::string>> sessionAliases;
      for (const auto &target : input.targets) {
        checkStop(c);
        auto name = qualified(c, target.name);
        const SourceRange range{target.name.front().range.begin, target.name.back().range.end};
        if (catalog) {
          const auto object = catalog->findTable(names, name);
          if (!object && catalog->current() && catalog->tableLookupComplete(names, name))
            c.report(DiagnosticCode::UnknownTable, range, "lock target not found in supplied catalog snapshot");
          if (object && c.dialect == Dialect::PostgreSQL && object->kind == ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, range, "PostgreSQL cannot lock a materialized view with LOCK TABLE");
          if (object && c.dialect == Dialect::Db2 &&
              (object->kind != ObjectKind::Table || object->sessionTemporary || object->schema == "SYSIBM"))
            c.report(DiagnosticCode::InvalidQueryShape, range,
                     "Db2 LUW LOCK TABLE requires a persistent user table or a federated nickname");
          if (object && target.partition && object->kind == ObjectKind::View)
            c.report(DiagnosticCode::InvalidQueryShape, range, "an Oracle partition lock requires a table");
        }
        const auto partition = target.partition
            ? std::optional<std::string>{identifier(c, *target.partition)} : std::nullopt;
        const auto alias = target.alias
            ? std::optional<std::string>{identifier(c, *target.alias)} : std::nullopt;
        if (target.sessionMode) {
          const auto &database = name.size() == 2 ? name.front() : names.database;
          if (!sessionAliases.emplace(database, alias.value_or(name.back())).second)
            c.report(DiagnosticCode::DuplicateAlias, target.alias ? target.alias->range : range,
                     "duplicate table or alias in LOCK TABLES");
        }
        lock->targets.push_back({std::move(name), partition, target.inheritance,
                                 target.subpartition, target.origin, alias, target.sessionMode});
      }
      m.tableLock = std::move(lock);
      if (isMySqlDialect(c.dialect)) m.transactionEffect = TransactionEffect::ImplicitCommit;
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
        if (const auto range = trinoColumnOrQuery(c, property.value))
          c.report(DiagnosticCode::InvalidQueryShape, *range, "Athena UNLOAD properties cannot reference columns or subqueries");
        command.properties.push_back({identifier(c, property.name), ids.at(property.value), property.origin});
      }
      m.setExt<BasicAthenaUnload<std::string>>(std::move(command));
    }
    if (s.trinoSession) {
      const auto &syntax = *s.trinoSession;
      auto &command = m.trinoSession.emplace();
      command.action = syntax.action;
      command.name = qualified(c, syntax.name);
      command.value = ids.at(syntax.value);
      command.origin = syntax.origin;
      command.role = syntax.role;
      command.roleCatalog = qualified(c, syntax.roleCatalog);
      for (const auto &entry : syntax.path) command.path.push_back(qualified(c, entry));
      if (const auto range = trinoColumnOrQuery(c, syntax.value))
        c.report(DiagnosticCode::InvalidQueryShape, *range, "Trino session values cannot reference columns or subqueries");
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (m.drillCommand && m.drillCommand->kind != DrillCommandKind::Use) {
      auto definition = drillCommandOutput(m.drillCommand->kind);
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
      const auto &in = *s.inspection;
      ModelInspection inspection;
      inspection.kind = in.kind; inspection.object = in.object;
      inspection.scope = in.scope; inspection.full = in.full;
      inspection.extended = in.extended; inspection.ifNotExists = in.ifNotExists;
      inspection.dorisBrief = in.dorisBrief;
      inspection.dorisBaseTable = qualified(c, in.dorisBaseTable);
      inspection.describeAll = in.describeAll;
      inspection.catalogLiteral = in.catalogLiteral;
      if (in.catalog) inspection.catalog = identifier(c, *in.catalog);
      inspection.target = qualified(c, in.target);
      if (isDorisGrammar(c.options.extension) && in.kind == InspectionKind::CreateDefinition &&
          in.object == InspectionObject::Procedure && !in.target.empty()) {
        if (!catalog || !catalog->routineLookupComplete(names, inspection.target, true))
          m.catalogChecked = false;
        else if (catalog->findRoutines(names, inspection.target, true).empty())
          c.report(DiagnosticCode::UnknownRoutine,
                   {in.target.front().range.begin, in.target.back().range.end},
                   "在指定数据库中未找到该存储过程");
      }
      if (in.dorisFunction) {
        const auto &syntax = *in.dorisFunction;
        auto signature = std::make_shared<BasicDorisFunctionSignature<std::vector<std::string>>>();
        signature->scope = syntax.scope;
        signature->origin = syntax.origin;
        signature->owner = qualified(c, syntax.owner);
        signature->arguments.reserve(syntax.arguments.size());
        for (const auto &argument : syntax.arguments)
          signature->arguments.push_back(lowerTypeSpec(c, argument));
        // Database snapshots are not a registry of GLOBAL or SESSION UDFs.
        // Resolve only the declared owner and only trust known formal lists.
        if (catalog && signature->scope == DorisFunctionScope::Default) {
          auto lookup = names;
          auto function = inspection.target;
          if (!signature->owner.empty()) {
            if (signature->owner.size() == 2) {
              lookup.database = signature->owner.front();
              lookup.separateMySqlSchema = true;
            }
            function = {signature->owner.back(), inspection.target.back()};
          }
          const auto candidates = catalog->findRoutines(lookup, function, false);
          if (!catalog->routineLookupComplete(lookup, function, false)) m.catalogChecked = false;
          else if (candidates.empty()) {
            c.report(DiagnosticCode::UnknownRoutine,
                     {in.target.front().range.begin, in.target.back().range.end},
                     "在指定数据库中未找到该函数");
          } else if (std::none_of(candidates.begin(), candidates.end(), [&](const RoutineDefinition &routine) {
                       return routine.variadic || !routine.parameters ||
                              routine.parameters->size() == signature->arguments.size();
                     })) {
            c.report(DiagnosticCode::RoutineArgumentCount, syntax.origin, "函数签名的参数数量与可用重载不匹配");
          }
        } else m.catalogChecked = false;
        inspection.dorisFunction = std::move(signature);
      }
      if (in.database) inspection.database = identifier(c, *in.database);
      if (in.column) inspection.column = identifier(c, *in.column);
      inspection.pattern = ids.at(in.pattern);
      inspection.escape = ids.at(in.escape);
      inspection.jobCount = in.jobCount;
      inspection.diagnosticOptions = in.diagnosticOptions;
      inspection.pinotTableType = in.pinotTableType;
      if (in.doltRevision) {
        inspection.doltRevision = in.doltRevision;
        auto &revision = *inspection.doltRevision;
        revision.expression = ids.at(revision.expression);
        bind(m, revision.expression, {}, false, ctes, outer, pendingQueries, std::make_shared<const Shape>());
        m.catalogChecked = false;
      }
      inspection.legacyReplicationTerminology = in.legacyReplicationTerminology;
      inspection.replicationChannel = in.replicationChannel;
      const bool relation = in.kind == InspectionKind::Columns || olapPartitionListing(in.kind) ||
          (in.kind == InspectionKind::Describe && in.object == InspectionObject::Table) ||
          in.kind == InspectionKind::TableStatistics || in.kind == InspectionKind::DuckDbSummarize ||
          (in.kind == InspectionKind::Grants && in.object == InspectionObject::Table) ||
          in.kind == InspectionKind::Indexes || (in.kind == InspectionKind::CreateDefinition &&
          (in.object == InspectionObject::Table || in.object == InspectionObject::View ||
           in.object == InspectionObject::MaterializedView));
      if (relation && catalog && !inspection.doltRevision && !inspection.target.empty()) {
        // A synchronous Doris MV is a local rollup, not a schema object.
        // Only the base table can be resolved against a relation snapshot.
        const bool rollup = !in.dorisBaseTable.empty();
        auto targetName = rollup ? inspection.dorisBaseTable : inspection.target;
        if (inspection.pinotTableType)
          targetName.back() += *inspection.pinotTableType == PinotTableType::Offline ? "_OFFLINE" : "_REALTIME";
        if (inspection.database && targetName.size() == 1)
          targetName.insert(targetName.begin(), *inspection.database);
        if (inspection.catalog && targetName.size() == 2)
          targetName.insert(targetName.begin(), *inspection.catalog);
        const auto target = catalog->findTable(names, targetName);
        const auto &path = rollup ? in.dorisBaseTable : in.target;
        const SourceRange range{path.front().range.begin, path.back().range.end};
        if (!target && catalog->tableLookupComplete(names, targetName))
          c.report(DiagnosticCode::UnknownTable, range, "inspection target not found in supplied catalog snapshot");
        else if (target && target->kindKnown && isOlapExtension(c.options.extension) &&
                 (in.dorisBrief || in.object == InspectionObject::MaterializedView) &&
                 catalog->tableLookupComplete(names, targetName)) {
          if ((rollup || in.dorisBrief) && target->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, range, "此语句要求指定基表");
          else if (!rollup && in.object == InspectionObject::MaterializedView &&
                   target->kind != ObjectKind::MaterializedView)
            c.report(DiagnosticCode::InvalidQueryShape, range, "SHOW CREATE MATERIALIZED VIEW 需要物化视图");
        }
      }
      addInspectionOutput(m, inspectionOutput(inspection, names, c.options));
      m.inspection = std::move(inspection);
    }
    if (s.vitessShow) {
      const auto &syntax = *s.vitessShow;
      auto show = std::make_shared<ModelVitessShow>();
      show->kind = syntax.kind;
      show->table = qualified(c, syntax.table);
      show->migrationId = syntax.migrationId;
      show->pattern = ids.at(syntax.pattern);
      show->filter = ids.at(syntax.filter);
      show->filterIgnored = syntax.filterIgnored;
      show->origin = syntax.origin;
      show->route = syntax.route;
      if (show->kind == VitessShowKind::Migrations || show->kind == VitessShowKind::MigrationLogs) {
        const auto &route = names.vitessTarget;
        if (route && route->tablet != VitessTablet::Default && route->tablet != VitessTablet::Unknown &&
            route->tablet != VitessTablet::Primary)
          c.report(DiagnosticCode::InvalidQueryShape, show->origin, "Vitess migration inspection requires a primary tablet route");
      }
      addInspectionOutput(m, vitessShowOutput(*show));
      m.vitessShow = std::move(show);
    }
    if (m.vitessExplain) addInspectionOutput(m, vitessExplainOutput(m.vitessExplain->mode));


    if (s.target) {
      ModelTable reference;
      reference.name = qualified(c, s.target->name);
      reference.oracleDatabaseLink = s.target->oracleDatabaseLink;
      reference.informixLocation = lowerInformixLocation(s.target->informixLocation);
      reference.sqlServerTableVariable = s.target->sqlServerTableVariable;
      reference.alias = s.target->alias ? identifier(c, *s.target->alias) : "";
      reference.inheritance = s.target->inheritance;
      reference.partitionSelection = qualified(c, s.target->partitionSelection);
      reference.partitionSelectionRange = s.target->partitionSelectionRange;
      if (c.options.extension == SqlExtension::MySqlNdb && s.kind == StatementKind::Insert &&
          catalog && !reference.partitionSelection.empty()) {
        const auto target = catalog->findTable(names, reference.name);
        if (target && target->mysqlNdbEngine == true)
          c.report(DiagnosticCode::InvalidQueryShape, reference.partitionSelectionRange,
                   "explicit partition selection is unavailable on NDB tables");
      }
      if (s.target->cockroachHints) {
        if (tableOffset && m.targetTable) reference.cockroachHints = m.tables.at(*m.targetTable).cockroachHints;
        else reference.cockroachHints = lowerCockroachHints(*s.target->cockroachHints);
      }
      reference.indexHints = lowerIndexHints(*s.target);
      reference.sqlServerHints = lowerSqlServerHints(*s.target);
      if (!tableOffset && !reference.sqlServerHints.empty())
        validateSqlServerTableHints(c, *s.target, reference, s.kind, catalog, names);
      m.targetReference = std::move(reference);
    }
    if (s.valuesQuery) {
      const auto width = s.rows.front().size();
      if (width > c.options.limits.columnsPerQuery)
        limit("VALUES output column limit exceeded");
      chargeColumns(width);
      TableDefinition definition;
      definition.name = "__values_result";
      for (std::size_t i = 0; i < width; ++i) {
        auto name = (c.dialect == Dialect::H2 ? "C" : "column") + std::to_string(i + 1);
        if (c.dialect == Dialect::MySQL) name = "column_" + std::to_string(i);
        if (c.dialect == Dialect::Drill || c.dialect == Dialect::Druid) name = "EXPR$" + std::to_string(i);
        definition.columns.push_back({name, ValueType::Unknown});
        ModelExpression column;
        column.kind = ExprKind::Name;
        column.origin = s.range;
        column.name = {name};
        column.binding = ColumnBinding{0, i, m.id};
        m.projections.push_back({ExprId(m.expressions.size()), name});
        m.expressions.push_back(std::move(column));
      }
      ModelTable result;
      result.name = {definition.name};
      result.pseudo = true;
      result.definition = std::make_shared<const TableDefinition>(std::move(definition));
      m.tables.push_back(std::move(result));
      ModelRelation leaf;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (s.ddl && !m.tables.empty()) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      m.from = RelationId(m.relations.size());
    }
    if (tableOffset) {
      ModelRelation leaf;
      leaf.table = 0;
      m.relations.push_back(leaf);
      const auto targetRoot = RelationId(m.relations.size());
      if (m.from) {
        ModelRelation cross;
        cross.left = targetRoot;
        cross.right = m.from;
        cross.join = JoinKind::Cross;
        m.relations.push_back(cross);
        m.from = RelationId(m.relations.size());
      } else
        m.from = targetRoot;
    }
    Visible visible;
    for (std::size_t i = 0; i < m.tables.size(); ++i)
      visible.push_back(i);
    auto shapes = relationShapes(m);
    auto shape = m.from ? shapes[m.from - 1] : std::make_shared<const Shape>();
    queryShapes[m.id] = shape;
    const auto visibleShape = shape;
    for (const auto &table : m.tables)
      if (table.sqliteJsonWalk)
        for (const auto argument : table.sqliteJsonWalk->arguments)
          bind(m, argument, visible, false, ctes, outer, pendingQueries, visibleShape);
    // H2 accepts FOR UPDATE OF names for compatibility and ignores those names.
    if (!s.rowLocks.empty() && c.dialect != Dialect::H2)
      validateRowLockTargets(s, m, visible, shape);
    if (trigger && !trigger->drop) {
      trigger->when = ids.at(s.trigger->when);
      const auto firstQuery = c.model.queries.size();
      derbyTriggerTables.parent = ctes.visibleScope();
      const auto &sources = trigger->derby ? derbyTriggerTables : ctes;
      bind(m, trigger->when, visible, false, sources, outer, pendingQueries, visibleShape);
      auto triggerScope = outer;
      triggerScope.push_back({&m, visible, visibleShape});
      for (auto step : s.trigger->body) trigger->body.push_back(run(c.ast.query(step), sources, triggerScope));
      if (trigger->derby) validateDerbyTrigger(c, m, firstQuery);
      if (!triggerSchema.empty()) for (std::size_t i = firstQuery; i < c.model.queries.size(); ++i) {
        const auto &step = c.model.queries[i];
        for (const auto &table : step.tables)
          if (!table.query && !table.pseudo && table.name.size() == 2 &&
              asciiUpper(table.name[0]) != asciiUpper(triggerSchema))
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "SQLite persistent trigger body references another schema");
      }
    }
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
    m.db2BusinessPortion = lowerPortion(s.db2BusinessPortion);
    m.mergeOn = ids.at(s.mergeOn);
    if (const auto &written = s.oracleErrorLogging) {
      auto &log = m.oracleErrorLogging.emplace();
      log.table = qualified(c, written->table);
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
    m.db2MergeElseIgnore = s.db2MergeElseIgnore;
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
      for (const auto &col : in.columns)
        out.columns.push_back(identifier(c, col));
      for (auto id : in.values)
        out.values.push_back(ids.at(id));
      lowerAssignments(in.assignments, out.assignments);
      m.mergeClauses.push_back(std::move(out));
    }
    m.couchbaseUpdates = s.couchbaseUpdates;
    for (auto &term : m.couchbaseUpdates) {
      term.target = ids.at(term.target);
      term.value = ids.at(term.value);
      term.when = ids.at(term.when);
      for (auto &iterator : term.iterators) iterator.input = ids.at(iterator.input);
    }
    if (s.couchbaseInsert) {
      m.couchbaseInsert = *s.couchbaseInsert;
      auto &insert = *m.couchbaseInsert;
      insert.key = ids.at(insert.key);
      insert.value = ids.at(insert.value);
      insert.options = ids.at(insert.options);
    }
    m.vitessRows = ids.at(s.vitessRows);
    for (const auto &row : s.rows) {
      std::vector<ExprId> values;
      for (auto e : row)
        values.push_back(ids[e]);
      m.rows.push_back(std::move(values));
    }
    for (const auto &p : s.returning) {
      const auto expression = ids.at(p.expression);
      const bool implicitZone = !p.alias && c.dialect == Dialect::PostgreSQL && c.options.extension != SqlExtension::DuckDb &&
                                m.expressions.at(expression).kind == ExprKind::AtTimeZone;
      ModelProjection projection{expression, p.alias ? identifier(c, *p.alias) : implicitZone ? "timezone" : ""};
      projection.implicitAlias = implicitZone;
      m.returning.push_back(std::move(projection));
    }
    for (auto e : s.returningInto)
      m.returningInto.push_back(ids[e]);
    for (auto e : s.oracleBulkSelectInto)
      m.oracleBulkSelectInto.push_back(ids[e]);
    m.oracleBulkReturning = s.oracleBulkReturning;
    if (s.outputInto) {
      const auto &syntax=*s.outputInto;
      auto &sink=m.outputInto.emplace();
      sink.table=qualified(c,syntax.table);
      sink.tableVariable=syntax.tableVariable;
      sink.origin=syntax.origin;
      sink.tableOrigin=syntax.tableOrigin;
      for (const auto &col:syntax.columns) sink.columns.push_back(identifier(c,col));
      for (const auto &p:syntax.projections)
        sink.projections.push_back({ids.at(p.expression),p.alias?identifier(c,*p.alias):""});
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
      validateTargetColumns(sink.columns,syntax.columns,tableDefinition,"OUTPUT INTO");
      if (!sink.columns.empty() && sink.columns.size()!=sink.projections.size() &&
          std::none_of(sink.projections.begin(),sink.projections.end(),[&](const auto &p) {
            return m.expressions.at(p.expression).kind==ExprKind::Star;
          }))
        c.report(DiagnosticCode::InvalidQueryShape,sink.origin,"OUTPUT projection count differs from the INTO columns");
    }
    m.replaceExisting = s.replaceExisting;
    m.cockroachUpsert = s.cockroachUpsert;
    m.nativeUpsert = s.nativeUpsert;
    m.cockroachReturningNothing = s.cockroachReturningNothing;
    m.mySqlDelayed = s.mySqlDelayed;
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
      if (arm.constraint) out.constraint = identifier(c, *arm.constraint);
      if (arm.rowAlias) {
        out.rowAlias = identifier(c, *arm.rowAlias);
        std::set<std::string> aliases;
        for (const auto &part : arm.columnAliases) {
          auto name = identifier(c, part);
          if (!aliases.insert(asciiUpper(name)).second)
            c.report(DiagnosticCode::DuplicateAlias, part.range,
                     "duplicate inserted column alias: " + name);
          out.columnAliases.push_back(std::move(name));
        }
      }
      for (const auto &target : arm.targets) {
        auto &mapped = out.targets.emplace_back();
        mapped.expression = ids.at(target.expression);
        mapped.collation = qualified(c, target.collation);
        mapped.sort = target.sort;
        mapped.parenthesized = target.parenthesized;
        mapped.operatorClass = qualified(c, target.operatorClass);
        for (const auto &option : target.operatorClassOptions)
          mapped.operatorClassOptions.push_back({qualified(c, option.name), option.argument});
      }
    }
    if (s.source) {
      const bool createAs = c.dialect == Dialect::PostgreSQL && s.kind == StatementKind::Create &&
          s.ddl && (s.ddl->object == ObjectKind::Table || s.ddl->object == ObjectKind::MaterializedView) &&
          (loweringDepth == 1 || commandBody);
      const bool prepared = c.dialect == Dialect::PostgreSQL && m.prepared &&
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
      if (m.mysqlExplain && m.mysqlExplain->schema)
        names.database = names.schema = *m.mysqlExplain->schema;
      const bool oracleViewSource = c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
          m.ddl && (m.ddl->object == ObjectKind::View || m.ddl->object == ObjectKind::MaterializedView);
      const auto originalSchema = names.schema;
      if (oracleViewSource && m.ddl->name.size() == 2) names.schema = m.ddl->name.front();
      const auto sourceDiagnostics = c.diagnostics.size();
      if (m.ddl && m.ddl->duckDbMacro) {
        m.source = lowerDuckDbMacroBody(*m.ddl->duckDbMacro, c.ast.query(s.source), ctes, outer);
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
        if (s.cockroachExplain && s.cockroachExplain->mode == CockroachExplainMode::Fingerprint)
          catalog = nullptr;
        m.source = run(c.ast.query(s.source), ctes, outer, nullptr,
                       s.h2Explain || s.db2Explain || s.postgresExplain || s.mysqlExplain || s.tiDbExplain ||
                           s.cockroachExplain || s.oceanBaseExplain || s.damengExplain || s.trinoExplain ||
                           s.vitessExplain || createAs || prepared || (c.dialect == Dialect::Trino && m.prepared), oracleSequenceSource);
      }
      if (m.ddl && m.ddl->spannerViewSecurity) validateSpannerViewQuery(c, m);
      if (c.dialect == Dialect::Derby && m.ddl && m.ddl->object == ObjectKind::View)
        validateDerbyPersistentTables(c, m.source - 1);
      if (m.vitessExplain && m.vitessExplain->executes()) {
        const auto &source = c.model.queries.at(m.source - 1);
        const bool writes = source.kind != StatementKind::Select;
        if (writes) {
          m.transactionEffect = TransactionEffect::Dynamic;
          if (m.vitessExplain->mode != VitessExplainMode::Trace && !m.vitessExplain->allowDml)
            c.report(DiagnosticCode::InvalidQueryShape, m.vitessExplain->origin,
                     "VEXPLAIN QUERIES and ALL require the EXECUTE_DML_QUERIES directive for writes");
        } else if (source.vitessSequence) {
          m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
        }
      }
      if (c.dialect == Dialect::GoogleSql && m.kind == StatementKind::Create && m.ddl &&
          m.ddl->object == ObjectKind::Table && c.model.queries.at(m.source - 1).googleSqlValueTable)
        c.report(DiagnosticCode::InvalidQueryShape, c.model.queries.at(m.source - 1).origin,
                 "GoogleSQL CREATE TABLE AS requires a named-column query result");
      if (c.dialect == Dialect::Trino && m.ddl && m.ddl->object == ObjectKind::Table && !m.ddl->columns.empty()) {
        const auto result = output(c.model.queries.at(m.source - 1));
        if (result.arityKnown && result.columns.size() != m.ddl->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, s.range, "Trino CREATE TABLE AS output alias count does not match the query");
      }
      if (oracleViewSource) {
        retainOracleViewBindingDiagnostics(c, *m.ddl, sourceDiagnostics);
        validateOracleViewKeys(c, *s.ddl, *m.ddl, names, catalog);
        names.schema = originalSchema;
        if (m.ddl->columns.empty()) {
          const auto result = output(c.model.queries.at(m.source - 1));
          if (result.complete) {
            std::set<std::string_view> namesSeen;
            for (const auto &column : result.columns)
              if (!column.name.empty() && !namesSeen.insert(column.name).second)
                c.report(DiagnosticCode::InvalidQueryShape, s.range,
                         "duplicate Oracle view output name: " + column.name);
          }
        }
        validateOracleViewSource(c, *m.ddl, c.model.queries.at(m.source - 1));
      }
      if (m.mysqlExplain && m.mysqlExplain->schema) {
        names.database = m.context.database;
        names.schema = m.context.schema;
      }
      names.postgresPreparedParameters = outerParameters;
    }
    if (s.druidIngestion && m.source) {
      m.druidIngestion = *s.druidIngestion;
      auto &ingestion = *m.druidIngestion;
      ingestion.overwriteWhere = ids.at(ingestion.overwriteWhere);
      for (auto &key : ingestion.clusteredBy) key.expression = ids.at(key.expression);
      const auto &input = c.model.queries.at(m.source - 1);
      validateDruidIngestion(c, m, input, output(input));
    }
    if (s.oracleMultiInsert) {
      auto insert = std::make_shared<ModelOracleMultiInsert>();
      insert->first = s.oracleMultiInsert->first;
      auto sourceShape = output(c.model.queries.at(m.source - 1));
      const auto width = sourceShape.columns.size();
      const auto knownWidth = sourceShape.arityKnown;
      ModelTable input;
      input.pseudo = true;
      input.query = m.source;
      input.definition = std::make_shared<const TableDefinition>(std::move(sourceShape));
      const auto inputIndex = m.tables.size();
      m.tables.push_back(std::move(input));
      const Visible row{inputIndex};
      const auto scope = shapeForTables(m, row);
      for (const auto &written : s.oracleMultiInsert->branches) {
        checkStop(c);
        auto &branch = insert->branches.emplace_back();
        branch.condition = ids.at(written.condition);
        branch.fallback = written.fallback;
        branch.origin = written.origin;
        bind(m, branch.condition, row, false, ctes, outer, pendingQueries, scope);
        for (const auto &entry : written.targets) {
          checkStop(c);
          auto &target = branch.targets.emplace_back();
          target.table = qualified(c, entry.table);
          target.columns = qualified(c, entry.columns);
          target.origin = entry.origin;
          target.tableOrigin = entry.tableOrigin;
          const auto found = catalog ? catalog->findTable(names, target.table) : std::nullopt;
          if (found && found->kind != ObjectKind::Table)
            c.report(DiagnosticCode::InvalidQueryShape, entry.tableOrigin,
                     "Oracle multi-table INSERT destinations must be base tables");
          if (!found && catalog && catalog->tableLookupComplete(names, target.table))
            c.report(DiagnosticCode::UnknownTable, entry.tableOrigin,
                     "multi-table INSERT destination is not in the supplied catalog");
          validateTargetColumns(target.columns, entry.columns, found ? &*found : nullptr, "INSERT");
          if (entry.values.empty() && !target.columns.empty() && knownWidth && target.columns.size() != width)
            c.report(DiagnosticCode::InvalidQueryShape, entry.origin,
                     "multi-table INSERT destination columns do not match the source SELECT width");
          for (auto value : entry.values) {
            const auto lowered = ids.at(value);
            bind(m, lowered, row, false, ctes, outer, pendingQueries, scope);
            target.values.push_back(lowered);
          }
        }
      }
      m.oracleMultiInsert = std::move(insert);
    }
    if (m.source && m.ddl && (!m.ddl->tableIndexes.empty() || m.ddl->lakehouseLayout || m.ddl->mppLayout ||
                             m.ddl->questDbTable || m.ddl->monetDbTable || m.ddl->teradataCtas ||
                             ((usesPartialCtasNames(c.options.extension) || m.ddl->netezzaTable || m.ddl->timesTenTable) &&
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
      if (usesPartialCtasNames(c.options.extension) || m.ddl->netezzaTable || m.ddl->timesTenTable ||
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
            const auto range = i < declared.size() ? s.ddl->columns[i].range : m.origin;
            c.report(DiagnosticCode::DuplicateAlias, range, "duplicate CTAS output column: " + column);
          }
        }
      }
      chargeColumns(source.columns.size());
      std::set<std::string> known;
      const auto shapeKey = [&](const auto &column) {
        return isLakehouseSql(c.dialect) || c.dialect == Dialect::Exasol || c.dialect == Dialect::Netezza ||
            usesPartialCtasNames(c.options.extension) || c.dialect == Dialect::MonetDb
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
            c.report(DiagnosticCode::DuplicateAlias, s.ddl->columns[i].range,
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
    if (m.kind == StatementKind::Truncate && c.dialect == Dialect::Snowflake && m.ddl && catalog) {
      for (std::size_t i = 0; i < m.ddl->names.size(); ++i) {
        checkStop(c);
        const auto relation = catalog->findTable(names, m.ddl->names[i]);
        if (relation && relation->snowflakeDynamicTable)
          c.report(DiagnosticCode::InvalidQueryShape, s.ddl->names[i].back().range,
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
        activeProfile() == DialectProfile{Dialect::PostgreSQL}) {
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
    if (m.mysqlLoadData && m.target && m.target->definition && m.target->definition->complete) {
      // MySQL permits repeated input columns. Each occurrence consumes a
      // field, and the later value wins.
      for (std::size_t i = 0; i < m.columns.size(); ++i) {
        checkStop(c);
        if (std::none_of(m.target->definition->columns.begin(), m.target->definition->columns.end(),
                        [&](const auto &column) { return columnEquals(column.name, m.columns[i]); }))
          c.report(DiagnosticCode::UnknownColumn, s.columns[i].range,
                   "unknown LOAD DATA target column: " + m.columns[i]);
      }
    }
    if ((m.kind == StatementKind::Insert && !m.druidIngestion && !m.couchbaseInsert) || m.h2MergeKeys) {
      const auto *definition = m.target ? m.target->definition.get() : nullptr;
      const auto label = m.h2MergeKeys ? "MERGE" : m.firebirdUpsert ? "UPDATE OR INSERT" : "INSERT";
      validateTargetColumns(m.columns, s.columns, definition, label);
      if (c.options.extension == SqlExtension::Babelfish && definition) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const auto rowversion = std::any_of(definition->columns.begin(), definition->columns.end(),
              [&](const auto &column) {
                return columnEquals(column.name, name) && column.sqlType && column.sqlType->flavor == "rowversion";
              });
          if (rowversion)
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "Babelfish INSERT cannot explicitly write a ROWVERSION column: " + name);
        }
      }
      if (c.dialect == Dialect::Flink && definition)
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          if (std::any_of(definition->columns.begin(), definition->columns.end(),
                          [&](const auto &column) { return column.name == name && !column.writable; }))
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "Flink INSERT cannot write computed or virtual metadata column: " + name);
        }
      if (c.dialect == Dialect::KsqlDb && m.insertSource == InsertSource::Values) {
        for (std::size_t i = 0; i < m.columns.size(); ++i) {
          checkStop(c);
          const auto &name = m.columns[i];
          const bool readOnly = name == "ROWPARTITION" || name == "ROWOFFSET" ||
              (definition && std::any_of(definition->columns.begin(), definition->columns.end(),
                  [&](const auto &column) { return column.name == name && !column.hidden && !column.writable; }));
          if (readOnly)
            c.report(DiagnosticCode::InvalidQueryShape, s.columns[i].range,
                     "ksqlDB INSERT VALUES cannot write metadata column: " + name);
        }
      }
      if (c.dialect == Dialect::H2 && definition && !m.rows.empty())
        validateH2GeneratedValueRows(m, *definition);
      if (c.dialect == Dialect::HsqlDb && definition && !m.rows.empty())
        validateHsqlDbInsertPeriodValues(m, *definition);
      if (m.firebirdUpsert)
        validateFirebirdUpsert(m, s, definition);
      if (m.nativeUpsert && definition && definition->primaryKeyKnown) {
        if (m.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey && definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   "SAP HANA WITH PRIMARY KEY needs a primary key on the target");
        if (!m.columns.empty() && m.nativeUpsert->mode != NativeUpsertMode::Phoenix)
          for (const auto &key : definition->primaryKey) {
            checkStop(c);
            if (std::none_of(m.columns.begin(), m.columns.end(),
                            [&](const auto &column) { return columnEquals(column, key); }))
              c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                       "UPSERT must supply the target primary key column: " + key);
          }
      }
      if (m.h2MergeKeys) {
        validateTargetColumns(*m.h2MergeKeys, *s.h2MergeKeys, definition, "MERGE KEY");
        if (m.h2MergeKeys->empty() && definition && definition->primaryKeyKnown &&
            definition->primaryKey.empty())
          c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                   m.h2Replace ? "H2 REPLACE requires a primary key on the target"
                               : "H2 MERGE without KEY requires a primary key on the target");
        if (!m.columns.empty() && !m.rows.empty()) {
          const auto *keys = m.h2MergeKeys->empty()
              ? definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr
              : &*m.h2MergeKeys;
          if (keys)
            for (const auto &key : *keys)
              if (std::none_of(m.columns.begin(), m.columns.end(),
                              [&](const auto &column) { return columnEquals(column, key); }))
                c.report(DiagnosticCode::InvalidQueryShape, s.target->range,
                         "H2 MERGE key must be included in the value columns: " + key);
        }
      }
      const auto validateWidth = [&](std::size_t supplied, SourceRange origin) {
        if (m.h2MergeKeys && definition && definition->complete && definition->arityKnown) {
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
    const bool couchbaseQuery = c.dialect == Dialect::CouchbaseSql && m.kind == StatementKind::Select;
    for (const auto &item : m.clickHouseScalars)
      bind(m, item.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (couchbaseQuery)
      bindCouchbaseDeclarations(m, visible, ctes, outer, pendingQueries, visibleShape);
    for (auto &p : m.projections) {
      resolveTrinoProjection(m, p, visible);
      bind(m, p.expression, visible, false, ctes, outer, pendingQueries,
           visibleShape);
      if (c.dialect == Dialect::MariaDB && m.context.environment == SemanticEnvironment::Sql &&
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
    if (s.googleSqlValueTable)
      m.googleSqlValueTable = googleSqlValueFields(m, *s.googleSqlValueTable, visible, *visibleShape);
    if (c.dialect == Dialect::GoogleSql && m.kind == StatementKind::Select && m.distinct && !m.from)
      c.report(DiagnosticCode::InvalidQueryShape, s.range, "GoogleSQL SELECT DISTINCT requires FROM");
    if (m.sqlServerOutput && isSqlServerJsonOutput(m.sqlServerOutput->mode))
      validateJsonOutputNames(m);
    for (const auto &window : m.namedWindows)
      for (auto key : window.keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    bind(m, m.prewhere, visible, false, ctes, outer, pendingQueries, visibleShape);
    const bool sqlAnywhereAliases = c.dialect == Dialect::SqlAnywhere && m.kind == StatementKind::Select;
    if (!couchbaseQuery)
      bind(m, m.where, visible, sqlAnywhereAliases, ctes, outer, pendingQueries,
           visibleShape, 1, false, sqlAnywhereAliases);
    if (m.teradataSample)
      for (const auto &group : m.teradataSample->groups)
        bind(m, group.predicate, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.exasolSkyline) {
      for (const auto &term : m.exasolSkyline->terms)
        bind(m, term.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto key : m.exasolSkyline->partitionBy)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.sqlServerCreateStatistics)
      bind(m, m.sqlServerCreateStatistics->filter, visible, false, ctes, outer, pendingQueries, visibleShape);
    if (m.postgresStatistics) {
      for (const auto &element : m.postgresStatistics->elements)
        bind(m, element.expression, visible, false, ctes, outer, pendingQueries, visibleShape);
      validatePostgresStatistics(c, m);
    }
    if (m.mysqlHandler && m.mysqlHandler->action == MySqlHandlerAction::Read)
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
         1, false, c.dialect == Dialect::H2 || isWarehouseSql(c.dialect) || isLakehouseSql(c.dialect) ||
             c.dialect == Dialect::Snowflake || c.dialect == Dialect::Teradata ||
             c.dialect == Dialect::Pinot || c.dialect == Dialect::Exasol ||
             c.options.extension == SqlExtension::DuckDb || c.options.extension == SqlExtension::Redshift ||
             c.options.extension == SqlExtension::FabricWarehouse);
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
    if (m.tdengineWindow) {
      for (const auto key : m.tdengineWindow->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (const auto value : m.tdengineWindow->fillValues)
        bind(m, value, {}, false, ctes, {}, pendingQueries, std::make_shared<const Shape>());
    }
    if (m.questDbLatest) {
      bind(m, m.questDbLatest->timestamp, visible, false, ctes, outer, pendingQueries, visibleShape);
      for (auto key : m.questDbLatest->keys)
        bind(m, key, visible, false, ctes, outer, pendingQueries, visibleShape);
    }
    if (m.questDbSample)
      for (const auto &fill : m.questDbSample->fill)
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
    bind(m, m.verticaProjectionSegmentation, visible, true, ctes, outer, pendingQueries,
         visibleShape, 1, false, true);
    const bool mysqlAliases = isMySqlDialect(c.dialect);
    const bool expressionAliases = mysqlAliases || sqlAnywhereAliases || c.dialect == Dialect::SQLite ||
        isWarehouseSql(c.dialect) || isLakehouseSql(c.dialect) || c.dialect == Dialect::Snowflake ||
        isDataFusionSql(c.dialect) || c.dialect == Dialect::Vertica;
    const bool oracleGroupingAliases =
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available;
    const bool oracleGroupingPositions = m.context.oracleGroupByPositionEnabled &&
        featureStatus(c.dialect, c.options, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available;
    if (c.dialect == Dialect::Oracle && m.kind == StatementKind::Select &&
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
    if (m.mySqlQueryGroup && m.tables.front().definition && m.tables.front().definition->arityKnown)
      outputWidth = m.tables.front().definition->columns.size();
    const bool h2GroupByPosition = m.h2ActiveMode == SqlExtension::H2Postgres ||
                                   (m.h2ActiveMode && h2MySqlFamilyMode(*m.h2ActiveMode));
    auto ordinal = [&](ExprId id, bool positions, const char *clause, bool h2Group = false) {
      auto &e = m.expressions[id];
      const auto &literal = h2Group && e.kind == ExprKind::Unary && (e.value == "+" || e.value == "-") &&
          e.operands.size() == 1 ? m.expressions.at(e.operands.front()) : e;
      const bool integer =
          literal.kind == ExprKind::Number && !literal.value.empty() &&
          literal.value.find_first_not_of("0123456789") == std::string::npos;
      if (c.dialect == Dialect::PostgreSQL) {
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
      try {
        auto number = std::stoull(literal.value);
        if (!number || (h2Group && e.kind == ExprKind::Unary && e.value == "-") || (!starOutput && number > m.projections.size()) ||
            (outputWidth && number > *outputWidth)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   std::string(clause) +
                       " position is outside the SELECT list");
          return;
        }
        // '*' expands to an output shape that need not have one projection
        // node per column. Keep that case unresolved instead of guessing.
        if (!starOutput)
          e.outputColumn = std::size_t(number - 1);
        else if (c.dialect == Dialect::Trino && m.hasCompositeExpansion && outputWidth) {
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
      } catch (const std::out_of_range &) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 std::string(clause) + " position is outside the SELECT list");
      }
    };
    if (m.kind == StatementKind::Select) {
      for (auto id : m.groupBy) {
        if (!oracleGroupingPositions) {
          ordinal(id, mysqlAliases || c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SQLite ||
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
      if (c.dialect == Dialect::PostgreSQL)
        for (const auto key : m.distinctOn)
          ordinal(key, true, "DISTINCT ON");
    }
    if (!couchbaseQuery)
      for (auto id : m.groupBy)
        bind(m, id, visible,
             oracleGroupingAliases || expressionAliases || c.dialect == Dialect::PostgreSQL, ctes, outer,
             pendingQueries, visibleShape, 1, true, expressionAliases);
    if (m.ksqlQuery && m.ksqlQuery->partition)
      for (const auto key : m.ksqlQuery->partition->keys)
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
             visibleShape, 1, false, expressionAliases || c.dialect == Dialect::Exasol);
    }
    bind(m, m.cubridOrderFilter, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindFill(visible, outer, visibleShape);
    if (m.sparkPartitioning) {
      for (const auto key : m.sparkPartitioning->keys)
        bind(m, key, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
      for (const auto &key : m.sparkPartitioning->localOrder)
        bind(m, key.expression, visible, true, ctes, outer, pendingQueries, visibleShape, 1, false, true);
    }
    for (const auto key : m.distinctOn)
      bind(m, key, visible, !m.irisDistinctBy, ctes, outer, pendingQueries, visibleShape);
    for (std::size_t i = 0; i < m.relations.size(); ++i)
      if (m.relations[i].condition) {
        auto scope = relationLeaves(m, RelationId(i + 1), [&] { checkStop(c); });
        bind(m, m.relations[i].condition, scope, false, ctes, outer,
             pendingQueries, shapes[i]);
      }
    for (const auto &target : m.deleteTargets)
      if (std::none_of(m.tables.begin(), m.tables.end(), [&](const auto &t) {
            return (t.name == target && !(isMySqlDialect(c.dialect) && !t.alias.empty())) ||
                   (target.size() == 1 && !t.alias.empty() &&
                    t.alias == target.front());
          }))
        c.report(DiagnosticCode::UnknownTable, s.range,
                 "DELETE target is not present in FROM/JOIN");
    const Visible targetVisible =
        m.targetTable ? Visible{*m.targetTable} : Visible{};
    const auto targetShape = shapeForTables(m, targetVisible);
    const bool derbyMerge = c.dialect == Dialect::Derby && m.kind == StatementKind::Merge;
    auto bindAssignments =
        [&](const std::vector<Assignment> &assignments, const Visible &rhsScope,
            std::shared_ptr<const Shape> rhsShape, bool multi) {
          std::vector<std::pair<std::string,bool>> assignedColumns;
          const bool strictAssignments = c.dialect == Dialect::PostgreSQL ||
                                         c.dialect == Dialect::Oracle ||
                                         c.dialect == Dialect::SQLServer ||
                                         derbyMerge ||
                                         (c.dialect == Dialect::Db2 && m.kind == StatementKind::Merge);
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
            const auto builtin = builtinOperator(Dialect::Derby, value.name, value.nameQuoted, value.operands.size());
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
        validateTargetColumns(clause.columns,s.mergeClauses[i].columns,
                              m.target?m.target->definition.get():nullptr,"MERGE INSERT");
        if (clause.action == MergeAction::Insert && !clause.defaultValues && clause.columns.empty())
          validateImplicitInsertWidth(m, clause.values.size(), clause.origin);
      }
      if (c.dialect == Dialect::Oracle && m.targetTable) {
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
        m.oracleMergeOnColumns.assign(keys.begin(), keys.end());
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
    if (m.oracleErrorLogging && m.oracleErrorLogging->tag)
      bind(m, m.oracleErrorLogging->tag, visible, false, ctes, outer, pendingQueries, visibleShape);
    bindPortion(m.db2BusinessPortion, m.assignments, targetVisible, targetShape);
    for (const auto &row : m.rows)
      for (auto e : row)
        bind(m, e, {}, false, ctes, outer, pendingQueries,
             std::make_shared<const Shape>());
    if (!m.couchbaseUpdates.empty())
      bindCouchbaseUpdates(m, targetVisible, ctes, outer, pendingQueries, targetShape);
    if (m.couchbaseInsert && m.couchbaseInsert->key)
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
          arm.action == ConflictClause::Action::DuplicateKey && c.options.openGaussMode != OpenGaussMode::MySql;
      if ((arm.action == ConflictClause::Action::Update || arm.action == ConflictClause::Action::Select ||
           openGaussExcluded) && m.target) {
        // SQLite gives a target explicitly named or aliased excluded priority
        // over the proposed row of the same name.
        const auto &targetName = m.target->alias.empty() ? m.target->name.back() : m.target->alias;
        if (c.dialect != Dialect::SQLite || asciiUpper(targetName) != "EXCLUDED") {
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
          c.report(DiagnosticCode::DuplicateAlias, s.conflicts[i].rowAlias->range,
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
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None &&
        m.kind == StatementKind::Merge && m.targetTable && !m.returning.empty()) {
      returnVisible = {*m.targetTable};
      returnShape = shapeForTables(m, returnVisible);
    }
    if (s.postgresReturning && m.target) bindPostgresReturning(*s.postgresReturning, m, returnVisible);
    if (s.firebirdReturning && m.target) {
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
    const bool sqlServerOutput = c.dialect == Dialect::SQLServer && (!m.returning.empty() || m.outputInto);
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
    if (m.outputInto)
      for (const auto &p:m.outputInto->projections) bindOutput(p);
    for (auto e : m.returningInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, m.context.oraclePlSql);
    for (auto e : m.oracleBulkSelectInto)
      bind(m, e, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>(), 1, false, false, false, false, false, true);
    // SQL++ LIMIT and OFFSET can read enclosing bindings, but not
    // declarations of the query whose rows they are bounding.
    if (!m.couchbaseBindings.empty()) couchbaseLocalNames.erase(m.id);
    const Frames noPaginationOuter;
    const auto &paginationOuter = c.dialect == Dialect::SQLite || c.dialect == Dialect::Oracle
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
    if (m.mysqlSignal) validateMySqlSignal(c, m);
    for (auto argument : m.arguments)
      bind(m, argument, {}, false, ctes, outer, pendingQueries,
           std::make_shared<const Shape>());
    if (m.sqlServerExecute) {
      const auto &execute = *m.sqlServerExecute;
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
          validateRoutine(m.routine, m.arguments.size(), true, s.range, nullptr, names, true, &m);
      }
    } else if (!m.routine.empty() && !m.oracleRoutineLink && !bindOracleCollectionProcedure(m)) {
      validateRoutine(m.routine, m.arguments.size(), true, s.range, nullptr, namedActuals(m, m.arguments));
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
    if (c.dialect == Dialect::Derby || (c.dialect == Dialect::PostgreSQL &&
        (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)))
      validateGeneratedColumnWrites(c, m, insertSourceWidth);
    if (hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns))
      mysql_generated::validateWrites(c, m, insertSourceWidth);
    if (c.options.extension == SqlExtension::Dameng)
      validateDamengIdentityWrites(m, s);
    auto id = m.id;
    if (detail::oracleSequenceProfile(activeProfile()))
      validateOracleSequenceUse(m, loweringDepth == 1 || oracleSequenceProjection);
    if (activeProfile() == DialectProfile{Dialect::SQLServer})
      validateSqlServerSequenceDefaults(m);
    if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None)
      validateOracleViewWrite(c, m);
    if (m.derbyCursor && m.derbyCursor->mode == DerbyCursorMode::Update) validateDerbyUpdatableCursor(s, m);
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
    if (m.ddl && m.ddl->object == ObjectKind::Index && c.dialect == Dialect::Oracle)
      validateOracleIndex(c, m);
    if (c.options.extension == SqlExtension::DuckDb)
      prepareDuckDbColumns(m);
    if (m.valuesQuery) finishValuesOutput(m);
    if (m.mysqlSelectInto && (!m.setOperation || m.tables.front().definition->arityKnown)) {
      const auto shape = output(m);
      if (shape.arityKnown && shape.columns.size() != m.mysqlSelectInto->targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, m.mysqlSelectInto->origin,
                 "SELECT INTO variable count does not match the output columns");
    }
    if (std::any_of(m.projections.begin(), m.projections.end(), [&](const auto &p) {
          return p.duckDbExpanded || !p.excludedColumns.empty() || !p.replacements.empty() || !p.renames.empty() ||
              (c.dialect == Dialect::QuestDb && !p.alias.empty()) ||
              (c.options.extension == SqlExtension::DuckDb && m.expressions.at(p.expression).kind == ExprKind::Star);
        }))
      (void)output(m, OutputUse::CheckExclusions);
    if (c.dialect == Dialect::Exasol) bindExasolLocalAliases(c, m);
    validateMariaDbSequenceOptions(c, m);
    if (m.ddl && m.ddl->couchbaseNamespace) validateCouchbaseNamespace(c, m);
    if (m.ddl && m.ddl->couchbaseIndex) validateCouchbaseIndex(c, m);
    if (m.vitessSequence)
      validateVitessSequence(c, m, loweringDepth > 1 && !commandBody);
    c.model.queries[id - 1] = std::move(m);
    bindingOrder.push_back(id);
    return id;
  }

} // namespace quesail::sql::compiler::model_detail
