#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
namespace quesail::sql::compiler::printer_detail {

void Printer::tableName(const ModelTable &table, bool partitionAfterAlias, bool writeTarget) {
    if (table.inheritance != TableInheritance::Default && !pg())
      fail("explicit table inheritance requires PostgreSQL scan semantics");
    if (table.inheritance == TableInheritance::Only)
      put("ONLY ");
    if (table.sqlServerTableVariable) {
      if (!mssql() || dialect != program.sourceDialect || table.name.size() != 1)
        fail("a table variable requires the source Transact-SQL batch semantics");
      parameter(table.name.front());
    } else {
      if (table.informixLocation)
        fail("Informix database and server qualifiers require the original statement");
      const bool omittedSchema = program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::SqlServer) &&
                                 table.name.size() == 3 && table.name[1].empty();
      if (omittedSchema && !mssql())
        fail("SQL Server database..table requires an explicit schema for a different target dialect");
      name(table.name, omittedSchema);
    }
    if (table.oracleDatabaseLink) {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
        fail("remote table references require Oracle database link semantics");
      put("@");
      identifier(table.oracleDatabaseLink->name);
    }
    if (writeTarget && table.cockroachHints) cockroachTableHints(*table.cockroachHints);
    if (table.inheritance == TableInheritance::IncludeDescendants)
      put(" *");
    if (!writeTarget && table.cockroachHints) cockroachTableHints(*table.cockroachHints);
    if (!partitionAfterAlias) partitionSelection(table);
  }

void Printer::indexHints(const ModelTable &table) {
    if (!table.indexHints.empty() && dialect != program.sourceDialect)
      fail("table index hints require the original dialect and physical indexes");
    for (const auto &hint : table.indexHints) {
      switch (hint.kind) {
      case IndexHintKind::IndexedBy:
        if (!sqlite() || hint.indexes.size() != 1)
          fail("INDEXED BY requires one SQLite index", DiagnosticCode::InvalidQueryShape);
        put(" INDEXED BY ");
        identifier(hint.indexes.front());
        continue;
      case IndexHintKind::NotIndexed:
        if (!sqlite()) fail("NOT INDEXED requires SQLite");
        put(" NOT INDEXED");
        continue;
      case IndexHintKind::Use: put(" USE INDEX"); break;
      case IndexHintKind::Force: put(" FORCE INDEX"); break;
      case IndexHintKind::Ignore: put(" IGNORE INDEX"); break;
      }
      if (!mysql()) fail("this index hint requires a MySQL-family dialect");
      switch (hint.scope) {
      case IndexHintScope::Default: break;
      case IndexHintScope::Join: put(" FOR JOIN"); break;
      case IndexHintScope::OrderBy: put(" FOR ORDER BY"); break;
      case IndexHintScope::GroupBy: put(" FOR GROUP BY"); break;
      }
      put(" (");
      separated(hint.indexes, [&](const auto &entry) { identifier(entry); });
      put(")");
    }
  }

void Printer::sqlServerTableHints(const ModelTable &table) {
    if (table.sqlServerHints.empty()) return;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server table hints require native locking and access-path semantics");
    using H = SqlServerTableHintKind;
    const auto index = [&](const auto &entry) {
      if (const auto *number = std::get_if<std::uint32_t>(&entry)) put(std::to_string(*number));
      else identifier(std::get<std::string>(entry));
    };
    put(" WITH (");
    separated(table.sqlServerHints, [&](const auto &hint) {
      put(sqlServerTableHintName(hint.kind));
      if (hint.kind == H::Index) {
        put(" (");
        separated(hint.indexes, index);
        put(")");
      } else if (hint.kind == H::ForceSeek && !hint.indexes.empty()) {
        put(" (");
        index(hint.indexes.front());
        put(" (");
        separated(hint.seekColumns, [&](const auto &name) { identifier(name); });
        put("))");
      } else if (hint.spatialCells) {
        put(" = ");
        put(std::to_string(*hint.spatialCells));
      }
    });
    put(")");
  }

void Printer::transaction(const ModelStatement &q) {
    if (!q.transaction || program.sourceDialect != dialect)
      fail("transaction control requires the original dialect and session policy");
    const auto &control = *q.transaction;
    if (mysql() && control.chain==TransactionEndOption::Yes && control.release==TransactionEndOption::Yes)
      fail("AND CHAIN cannot be combined with RELEASE",DiagnosticCode::InvalidQueryShape);
    if (control.tiDbSnapshot) {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || control.access != TransactionAccess::ReadOnly ||
          (control.action != TransactionAction::Begin && control.action != TransactionAction::SetSnapshot))
        fail("invalid TiDB historical transaction control", DiagnosticCode::InvalidQueryShape);
      if (control.action == TransactionAction::Begin)
        put("START TRANSACTION");
      else
        put(control.tiDbExplicitSession ? "SET SESSION TRANSACTION" : "SET TRANSACTION");
      put(" READ ONLY AS OF TIMESTAMP ");
      expr(q, control.tiDbSnapshot->timestamp);
      return;
    }
    const bool nativeCockroach = targetExtension == SqlExtension::CockroachDb &&
                                 program.sourceExtension == SqlExtension::CockroachDb;
    if ((control.cockroachTimestamp || control.cockroachPriority != TransactionPriority::Default ||
         control.action == TransactionAction::SetCharacteristics) && !nativeCockroach)
      fail("CockroachDB transaction characteristics require the original product profile");
    if (control.cockroachTimestamp && control.access == TransactionAccess::ReadWrite)
      fail("AS OF SYSTEM TIME cannot be combined with READ WRITE", DiagnosticCode::InvalidQueryShape);
    switch (control.action) {
    case TransactionAction::SetConstraintTiming:
      fail("Aurora DSQL SET CONSTRAINTS is available for local analysis");
    case TransactionAction::OracleSet: {
      const bool access = control.access != TransactionAccess::Default;
      const bool isolation = control.isolation != TransactionIsolation::Default;
      const auto modes = unsigned(access) + unsigned(isolation) + unsigned(bool(control.oracleRollbackSegment));
      if (!oracle() || modes > 1 || (!modes && !control.oracleTransactionName) ||
          (isolation && control.isolation != TransactionIsolation::Serializable &&
           control.isolation != TransactionIsolation::ReadCommitted))
        fail("invalid Oracle SET TRANSACTION options", DiagnosticCode::InvalidQueryShape);
      put("SET TRANSACTION");
      if (access) put(control.access == TransactionAccess::ReadOnly ? " READ ONLY" : " READ WRITE");
      if (isolation) put(control.isolation == TransactionIsolation::Serializable
                            ? " ISOLATION LEVEL SERIALIZABLE" : " ISOLATION LEVEL READ COMMITTED");
      if (control.oracleRollbackSegment) {
        put(" USE ROLLBACK SEGMENT ");
        identifier(*control.oracleRollbackSegment);
      }
      if (control.oracleTransactionName) {
        put(control.oracleNationalName ? " NAME N" : " NAME ");
        literal(*control.oracleTransactionName);
      }
      break;
    }
    case TransactionAction::SetSnapshot:
      fail("TiDB transaction snapshot timestamp is missing", DiagnosticCode::InvalidQueryShape);
    case TransactionAction::SetCharacteristics:
    case TransactionAction::Begin: {
      if (oracle()) fail("Oracle does not have a standalone BEGIN transaction");
      if (control.action == TransactionAction::SetCharacteristics) put("SET TRANSACTION");
      else put(mysql() ? "START TRANSACTION" : (mssql() || dialectPrinterTraits(dialect).isMonetDbEngine) ? "BEGIN TRANSACTION" : "BEGIN");
      switch (control.mode) {
      case TransactionStartMode::Default: break;
      case TransactionStartMode::Deferred: put(" DEFERRED"); break;
      case TransactionStartMode::Immediate: put(" IMMEDIATE"); break;
      case TransactionStartMode::Exclusive: put(" EXCLUSIVE"); break;
      }
      if (control.name) { put(" "); identifier(*control.name); }
      std::vector<std::string> options;
      if (control.consistentSnapshot) options.push_back("WITH CONSISTENT SNAPSHOT");
      switch (control.isolation) {
      case TransactionIsolation::Default: break;
      case TransactionIsolation::ReadUncommitted: options.push_back("ISOLATION LEVEL READ UNCOMMITTED"); break;
      case TransactionIsolation::ReadCommitted: options.push_back("ISOLATION LEVEL READ COMMITTED"); break;
      case TransactionIsolation::RepeatableRead: options.push_back("ISOLATION LEVEL REPEATABLE READ"); break;
      case TransactionIsolation::Serializable: options.push_back("ISOLATION LEVEL SERIALIZABLE"); break;
      case TransactionIsolation::Snapshot:
        if (!dialectPrinterTraits(dialect).isMonetDbEngine) fail("cannot preserve MonetDB snapshot isolation in the target dialect");
        options.push_back("ISOLATION LEVEL SNAPSHOT");
        break;
      }
      if (control.access == TransactionAccess::ReadOnly) options.push_back("READ ONLY");
      if (control.access == TransactionAccess::ReadWrite) options.push_back("READ WRITE");
      if (control.deferrable) options.push_back(*control.deferrable ? "DEFERRABLE" : "NOT DEFERRABLE");
      switch (control.cockroachPriority) {
      case TransactionPriority::Default: break;
      case TransactionPriority::Low: options.emplace_back("PRIORITY LOW"); break;
      case TransactionPriority::Normal: options.emplace_back("PRIORITY NORMAL"); break;
      case TransactionPriority::High: options.emplace_back("PRIORITY HIGH"); break;
      }
      if (!options.empty()) {
        put(" ");
        separated(options, [&](const auto &value) { put(value); });
      }
      if (control.cockroachTimestamp) {
        put(options.empty() ? " AS OF SYSTEM TIME " : ", AS OF SYSTEM TIME ");
        expr(q, control.cockroachTimestamp, ExpressionRoot::Delimited);
      }
      break;
    }
    case TransactionAction::Savepoint:
    case TransactionAction::RollbackTo:
    case TransactionAction::NamedRollback:
    case TransactionAction::Release:
      if (!control.name) fail("transaction control requires a name", DiagnosticCode::InvalidQueryShape);
      if (control.action == TransactionAction::Savepoint) put(mssql() ? "SAVE TRANSACTION " : "SAVEPOINT ");
      else if (control.action == TransactionAction::RollbackTo) {
        put("ROLLBACK");
        if (dialectPrinterTraits(dialect).isMonetDbEngine && control.chain != TransactionEndOption::Default)
          put(control.chain == TransactionEndOption::Yes ? " AND CHAIN" : " AND NO CHAIN");
        put(" TO SAVEPOINT ");
      }
      else if (control.action == TransactionAction::NamedRollback) put("ROLLBACK TRANSACTION ");
      else put("RELEASE SAVEPOINT ");
      identifier(*control.name);
      break;
    case TransactionAction::Commit:
    case TransactionAction::Rollback:
      put(control.action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK");
      if (control.name) { put(" TRANSACTION "); identifier(*control.name); }
      if (control.chain != TransactionEndOption::Default)
        put(control.chain == TransactionEndOption::Yes ? " AND CHAIN" : " AND NO CHAIN");
      if (control.release != TransactionEndOption::Default)
        put(control.release == TransactionEndOption::Yes ? " RELEASE" : " NO RELEASE");
      break;
    }
  }

void Printer::prepared(const ModelStatement &q) {
    if (!q.prepared || (!mysql() && !pg() && !trino()) || program.sourceDialect != dialect)
      fail("prepared statement controls require the original dialect");
    const auto &command = *q.prepared;
    switch (command.action) {
    case PreparedAction::Prepare:
      put("PREPARE ");
      identifier(command.name);
      if (pg()) {
        if (!q.source || command.source || command.all)
          fail("PostgreSQL PREPARE requires a statement body");
        if (!command.parameterTypes.empty()) {
          put(" (");
          separated(command.parameterTypes, [&](const auto &spec) { type(spec); });
          put(")");
        }
        put(" AS ");
        statement(q.source);
      } else {
        put(" FROM ");
        if (trino()) {
          if (!q.source || command.source || command.all || !command.parameterTypes.empty())
            fail("Trino PREPARE requires an inline statement body");
          statement(q.source);
        } else {
          expr(q, command.source);
        }
      }
      break;
    case PreparedAction::Execute:
      put("EXECUTE ");
      identifier(command.name);
      if (!command.arguments.empty()) {
        put(pg() ? "(" : " USING ");
        separated(command.arguments, [&](auto argument) { expr(q, argument); });
        if (pg()) put(")");
      }
      break;
    case PreparedAction::ExecuteImmediate:
      if (!trino() || !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoExecuteImmediate) ||
          !command.source || expression(q, command.source).kind != ExprKind::String)
        fail("EXECUTE IMMEDIATE requires a Trino SQL string literal");
      put("EXECUTE IMMEDIATE ");
      expr(q, command.source);
      if (!command.arguments.empty()) {
        put(" USING ");
        separated(command.arguments, [&](auto argument) { expr(q, argument); });
      }
      break;
    case PreparedAction::Deallocate:
      put("DEALLOCATE PREPARE ");
      if (pg() && command.all) put("ALL");
      else identifier(command.name);
      break;
    case PreparedAction::DescribeInput:
    case PreparedAction::DescribeOutput:
      if (!trino() || command.all) fail("prepared input and output inspection requires Trino");
      put(command.action == PreparedAction::DescribeInput ? "DESCRIBE INPUT " : "DESCRIBE OUTPUT ");
      identifier(command.name);
      break;
    }
  }

void Printer::mySqlRoleSelection(RoleMode mode, const std::vector<RoleAccount> &roles) {
    switch (mode) {
    case RoleMode::Default: put("DEFAULT"); break;
    case RoleMode::None: put("NONE"); break;
    case RoleMode::All: put("ALL"); break;
    case RoleMode::AllExcept:
      put("ALL EXCEPT ");
      mySqlAccounts(roles);
      break;
    case RoleMode::Named:
      mySqlAccounts(roles);
      break;
    }
  }

void Printer::mySqlAccountAuthentication(const MySqlAuthentication &auth) {
    using Method = MySqlAuthenticationMethod;
    if (auth.method == Method::DiscardOldPassword) {
      put(" DISCARD OLD PASSWORD");
      return;
    }
    put(" IDENTIFIED");
    if (auth.plugin) {
      put(" WITH ");
      literal(*auth.plugin);
    }
    if (auth.method == Method::RandomPassword) {
      put(" BY RANDOM PASSWORD");
    } else if (auth.method != Method::Plugin) {
      if (!auth.credential) fail("missing MySQL authentication value", DiagnosticCode::InvalidQueryShape);
      put(auth.method == Method::PluginCredential ? " AS " : auth.method == Method::LegacyHash ? " BY PASSWORD " : " BY ");
      if (auth.binaryCredential) {
        if (!mySqlBinaryLiteral(*auth.credential)) fail("invalid binary MySQL authentication value");
        put(*auth.credential);
      } else literal(*auth.credential);
    }
    mySqlPasswordChangeOptions(auth);
  }

void Printer::mySqlSetPassword(const MySqlAccountManagement &command) {
    using Method = MySqlAuthenticationMethod;
    if (command.targets.size() != 1 || command.targets.front().authentication.size() != 1)
      fail("invalid MySQL password change", DiagnosticCode::InvalidQueryShape);
    const auto &target = command.targets.front();
    const auto &auth = target.authentication.front();
    put("SET PASSWORD");
    if (command.explicitPasswordAccount) {
      put(" FOR ");
      mySqlAccount(target.account);
    }
    if (auth.method == Method::RandomPassword) put(" TO RANDOM");
    else if (auth.credential && (auth.method == Method::Password || auth.method == Method::LegacyPasswordFunction)) {
      const bool legacy = auth.method == Method::LegacyPasswordFunction;
      put(legacy ? " = PASSWORD(" : " = ");
      literal(*auth.credential);
      if (legacy) put(")");
    } else fail("invalid MySQL password change value", DiagnosticCode::InvalidQueryShape);
    mySqlPasswordChangeOptions(auth);
  }

void Printer::mySqlFactorChange(const MySqlFactorChange &change) {
    using Action = MySqlFactorAction;
    switch (change.action) {
    case Action::Add: put(" ADD "); break;
    case Action::Modify: put(" MODIFY "); break;
    case Action::Drop: put(" DROP "); break;
    default: put(" "); break;
    }
    put(std::to_string(change.factor));
    put(" FACTOR");
    switch (change.action) {
    case Action::Add:
    case Action::Modify:
      if (!change.authentication) fail("missing MySQL factor authentication", DiagnosticCode::InvalidQueryShape);
      mySqlAccountAuthentication(*change.authentication);
      break;
    case Action::Drop: break;
    case Action::InitiateRegistration: put(" INITIATE REGISTRATION"); break;
    case Action::FinishRegistration:
      if (!change.challengeResponse) fail("missing MySQL registration response", DiagnosticCode::InvalidQueryShape);
      put(" FINISH REGISTRATION SET CHALLENGE_RESPONSE AS ");
      if (change.binaryChallenge) {
        if (!mySqlBinaryLiteral(*change.challengeResponse)) fail("invalid binary MySQL registration response");
        put(*change.challengeResponse);
      } else literal(*change.challengeResponse);
      break;
    case Action::Unregister: put(" UNREGISTER"); break;
    }
  }

void Printer::mySqlAccountManagement(const ModelStatement &q) {
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || !q.ext().mySqlAccount)
      fail("account changes require MySQL's native authentication and authorization semantics");
    using Action = MySqlAccountAction;
    using Tls = MySqlTlsRequirement;
    using Resource = MySqlAccountResource;
    using Policy = MySqlPasswordPolicy;
    using Value = MySqlPolicyValue;
    const auto &command = *q.ext().mySqlAccount;
    switch (command.action) {
    case Action::CreateUser: put("CREATE USER "); break;
    case Action::AlterUser: put("ALTER USER "); break;
    case Action::DropUser: put("DROP USER "); break;
    case Action::RenameUser: put("RENAME USER "); break;
    case Action::CreateRole: put("CREATE ROLE "); break;
    case Action::DropRole: put("DROP ROLE "); break;
    case Action::SetPassword: mySqlSetPassword(command); return;
    }
    if (command.guarded)
      put(command.action == Action::CreateUser || command.action == Action::CreateRole ? "IF NOT EXISTS " : "IF EXISTS ");
    separated(command.targets, [&](const MySqlAccountManagement::Target &target) {
      if (target.currentSessionFunction) put("USER()");
      else mySqlAccount(target.account);
      if (target.renameTo) {
        put(" TO ");
        mySqlAccount(*target.renameTo);
      }
      for (std::size_t i = 0; i < target.authentication.size(); ++i) {
        if (i) put(" AND");
        mySqlAccountAuthentication(target.authentication[i]);
      }
      if (target.initialAuthentication) {
        put(" INITIAL AUTHENTICATION");
        mySqlAccountAuthentication(*target.initialAuthentication);
      }
      for (const auto &change : target.factorChanges) mySqlFactorChange(change);
    });
    if (command.defaultRoleMode) {
      put(" DEFAULT ROLE ");
      mySqlRoleSelection(*command.defaultRoleMode, command.defaultRoles);
    }
    if (!command.tls.empty()) put(" REQUIRE ");
    for (std::size_t i = 0; i < command.tls.size(); ++i) {
      if (i) put(" AND ");
      const auto &rule = command.tls[i];
      switch (rule.kind) {
      case Tls::None: put("NONE"); break;
      case Tls::Ssl: put("SSL"); break;
      case Tls::X509: put("X509"); break;
      case Tls::Cipher: put("CIPHER "); literal(rule.value); break;
      case Tls::Issuer: put("ISSUER "); literal(rule.value); break;
      case Tls::Subject: put("SUBJECT "); literal(rule.value); break;
      }
    }
    if (!command.resources.empty()) put(" WITH");
    for (const auto &rule : command.resources) {
      switch (rule.kind) {
      case Resource::QueriesPerHour: put(" MAX_QUERIES_PER_HOUR "); break;
      case Resource::UpdatesPerHour: put(" MAX_UPDATES_PER_HOUR "); break;
      case Resource::ConnectionsPerHour: put(" MAX_CONNECTIONS_PER_HOUR "); break;
      case Resource::UserConnections: put(" MAX_USER_CONNECTIONS "); break;
      }
      put(std::to_string(rule.count));
    }
    for (const auto &rule : command.passwordPolicy) {
      switch (rule.kind) {
      case Policy::Expire: put(" PASSWORD EXPIRE"); break;
      case Policy::History: put(" PASSWORD HISTORY"); break;
      case Policy::ReuseInterval: put(" PASSWORD REUSE INTERVAL"); break;
      case Policy::RequireCurrent: put(" PASSWORD REQUIRE CURRENT"); break;
      case Policy::FailedLoginAttempts: put(" FAILED_LOGIN_ATTEMPTS"); break;
      case Policy::LockTime: put(" PASSWORD_LOCK_TIME"); break;
      case Policy::AccountLock: put(" ACCOUNT"); break;
      }
      switch (rule.value) {
      case Value::Unspecified: break;
      case Value::Default: put(" DEFAULT"); break;
      case Value::Never: put(" NEVER"); break;
      case Value::Optional: put(" OPTIONAL"); break;
      case Value::Unbounded: put(" UNBOUNDED"); break;
      case Value::Lock: put(" LOCK"); break;
      case Value::Unlock: put(" UNLOCK"); break;
      case Value::Count:
        put(rule.kind == Policy::Expire ? " INTERVAL " : " ");
        put(std::to_string(rule.count));
        if (rule.kind == Policy::Expire || rule.kind == Policy::ReuseInterval) put(" DAY");
        break;
      }
    }
    if (command.comment) { put(" COMMENT "); literal(*command.comment); }
    if (command.attribute) { put(" ATTRIBUTE "); literal(*command.attribute); }
  }

void Printer::mySqlReplicationControl(const ModelStatement &q) {
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || !q.ext().mySqlReplication)
      fail("replication control requires MySQL's native replication semantics");
    using Action = MySqlReplicationAction;
    using Until = MySqlReplicationStopAt;
    const auto &command = *q.ext().mySqlReplication;
    const auto channel = [&](const std::optional<std::string> &name) {
      if (!name) return;
      put(" FOR CHANNEL ");
      literal(*name);
    };
    const auto option = [&](const MySqlReplicationOption &entry) {
      const auto spelling = mySqlReplicationOptionSpelling(entry);
      if (spelling.empty()) fail("unknown MySQL replication option", DiagnosticCode::InvalidQueryShape);
      put(spelling);
      put(" = ");
      if (const auto *value = std::get_if<std::string>(&entry.value)) {
        if (entry.quotedValue) literal(*value);
        else if (numeric(*value) || *value == "ON" || *value == "OFF" || *value == "STREAM" ||
                 *value == "GENERATE" || *value == "LOCAL") put(*value);
        else fail("invalid MySQL replication option value", DiagnosticCode::InvalidQueryShape);
      } else if (const auto *value = std::get_if<std::uint64_t>(&entry.value)) put(std::to_string(*value));
      else if (const auto *account = std::get_if<RoleAccount>(&entry.value)) mySqlAccount(*account);
      else if (const auto *ids = std::get_if<std::vector<std::uint64_t>>(&entry.value)) {
        put("(");
        separated(*ids, [&](const auto value) { put(std::to_string(value)); });
        put(")");
      } else put("NULL");
    };
    put(mySqlReplicationHead(command));
    switch (command.action) {
    case Action::FlushPrivileges:
      return;
    case Action::Reset:
      put(" ");
      separated(command.resets, [&](const MySqlReplication::Reset &entry) {
        put(mySqlReplicationResetSpelling(entry));
        if (entry.binaryLogs) {
          if (entry.nextLogIndex) { put(" TO "); put(std::to_string(*entry.nextLogIndex)); }
        } else {
          if (entry.all) put(" ALL");
          channel(entry.channel);
        }
      });
      return;
    case Action::PurgeBinaryLogs:
      if (command.logFile) { put(" TO "); literal(*command.logFile); }
      else if (q.arguments.size() == 1) { put(" BEFORE "); expr(q, q.arguments.front(), ExpressionRoot::Delimited); }
      else fail("PURGE BINARY LOGS requires a cutoff", DiagnosticCode::InvalidQueryShape);
      return;
    case Action::ChangeSource:
      put(" ");
      separated(command.options, option);
      break;
    case Action::Start: case Action::Stop: {
      if (command.ioThread) put(" IO_THREAD");
      if (command.sqlThread) put(command.ioThread ? ", SQL_THREAD" : " SQL_THREAD");
      std::size_t offset = 0;
      switch (command.until) {
      case Until::None: break;
      case Until::AfterParallelGaps: put(" UNTIL SQL_AFTER_MTS_GAPS"); break;
      case Until::BeforeGtid: case Until::AfterGtid:
        if (!command.gtidSet) fail("replication UNTIL requires a GTID set", DiagnosticCode::InvalidQueryShape);
        put(command.until == Until::BeforeGtid ? " UNTIL SQL_BEFORE_GTIDS = " : " UNTIL SQL_AFTER_GTIDS = ");
        literal(*command.gtidSet);
        break;
      case Until::SourcePosition: case Until::RelayPosition:
        if (command.options.size() < 2) fail("replication UNTIL requires a file and position", DiagnosticCode::InvalidQueryShape);
        put(" UNTIL "); option(command.options[0]); put(", "); option(command.options[1]);
        offset = 2;
        break;
      }
      for (; offset < command.options.size(); ++offset) { put(" "); option(command.options[offset]); }
      break;
    }
    }
    channel(command.channel);
  }

void Printer::oracleStorageCommand(const ModelStatement &query) {
    if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None || !query.ext().oracleStorage)
      fail("storage changes require native Oracle file and tablespace semantics");
    using Action = OracleStorageAction;
    using State = OracleStorageState;
    using Extents = OracleExtentManagement;
    using Space = OracleStorageKind;
    const auto &storage = *query.ext().oracleStorage;
    const auto size = [&](const OracleStorageSize &value) {
      if (value.unit > 6 || value.amount > (std::numeric_limits<std::uint64_t>::max() >> (10 * value.unit)))
        fail("invalid Oracle storage size", DiagnosticCode::InvalidQueryShape);
      put(oracleStorageSizeText(value));
    };
    const auto requiredSize = [&](const std::optional<OracleStorageSize> &value) {
      if (!value) fail("missing Oracle storage size", DiagnosticCode::InvalidQueryShape);
      size(*value);
    };
    const auto requiredName = [&](const std::optional<std::string> &value) {
      if (!value) fail("missing Oracle tablespace or group name", DiagnosticCode::InvalidQueryShape);
      identifier(*value);
    };
    const auto autoextend = [&](const std::optional<OracleFileAutoextend> &setting) {
      if (!setting) fail("missing Oracle AUTOEXTEND setting", DiagnosticCode::InvalidQueryShape);
      put(setting->enabled ? " AUTOEXTEND ON" : " AUTOEXTEND OFF");
      if (setting->next) { put(" NEXT "); size(*setting->next); }
      if (setting->unlimited) put(" MAXSIZE UNLIMITED");
      else if (setting->maximum) { put(" MAXSIZE "); size(*setting->maximum); }
    };
    const auto reference = [&] {
      if (!storage.reference) fail("missing Oracle file reference", DiagnosticCode::InvalidQueryShape);
      if (const auto *file = std::get_if<std::string>(&*storage.reference)) literal(*file, false);
      else put(std::to_string(std::get<std::uint64_t>(*storage.reference)));
    };
    const auto files = [&] {
      if (storage.files.empty()) fail("missing Oracle file specification", DiagnosticCode::InvalidQueryShape);
      separated(storage.files, [&](const auto &file) {
        if (file.name) { put(" "); literal(*file.name, false); }
        if (file.size) { put(" SIZE "); size(*file.size); }
        if (file.reuse) put(" REUSE");
        if (file.autoextend) autoextend(file.autoextend);
      });
    };
    const auto group = [&] {
      put(" TABLESPACE GROUP ");
      if (storage.clearGroup) literal("", false);
      else requiredName(storage.group);
    };
    const auto state = [&] {
      switch (storage.state) {
      case State::Default: break;
      case State::Online: put(" ONLINE"); break;
      case State::Offline: put(" OFFLINE"); break;
      case State::OfflineNormal: put(" OFFLINE NORMAL"); break;
      case State::OfflineTemporary: put(" OFFLINE TEMPORARY"); break;
      case State::OfflineImmediate: put(" OFFLINE IMMEDIATE"); break;
      case State::ReadOnly: put(" READ ONLY"); break;
      case State::ReadWrite: put(" READ WRITE"); break;
      }
    };
    const auto action = storage.action;
    if (action == Action::DatabaseFileResize || action == Action::DatabaseFileAutoextend) {
      put(storage.tempfile ? "ALTER DATABASE TEMPFILE " : "ALTER DATABASE DATAFILE ");
      reference();
      if (action == Action::DatabaseFileResize) { put(" RESIZE "); requiredSize(storage.size); }
      else autoextend(storage.autoextend);
      return;
    }
    if (action == Action::DefaultPermanent || action == Action::DefaultTemporary) {
      put(action == Action::DefaultTemporary ? "ALTER DATABASE DEFAULT TEMPORARY TABLESPACE "
                                             : "ALTER DATABASE DEFAULT TABLESPACE ");
      requiredName(storage.name);
      return;
    }
    if (action == Action::Create) {
      put("CREATE ");
      if (storage.bigfile) put(*storage.bigfile ? "BIGFILE " : "SMALLFILE ");
      if (storage.kind == Space::Temporary) put("TEMPORARY ");
      if (storage.kind == Space::Undo) put("UNDO ");
    } else put(action == Action::Drop ? "DROP " : "ALTER ");
    put("TABLESPACE ");
    if (storage.guarded) put(action == Action::Create ? "IF NOT EXISTS " : "IF EXISTS ");
    requiredName(storage.name);
    switch (action) {
    case Action::Create:
      if (!storage.files.empty()) {
        put(storage.kind == Space::Temporary ? " TEMPFILE" : " DATAFILE");
        files();
      }
      if (storage.group || storage.clearGroup) group();
      if (storage.minimumExtent) { put(" MINIMUM EXTENT "); size(*storage.minimumExtent); }
      if (storage.blockSize) { put(" BLOCKSIZE "); size(*storage.blockSize); }
      if (storage.logging) put(*storage.logging ? " LOGGING" : " NOLOGGING");
      if (storage.forceLogging) put(" FORCE LOGGING");
      state();
      if (storage.extents != Extents::Default) {
        put(storage.extents == Extents::Dictionary ? " EXTENT MANAGEMENT DICTIONARY" : " EXTENT MANAGEMENT LOCAL");
        if (storage.extents == Extents::Autoallocate) put(" AUTOALLOCATE");
        if (storage.extents == Extents::Uniform) put(" UNIFORM");
        if (storage.uniformSize) { put(" SIZE "); size(*storage.uniformSize); }
      }
      if (storage.segmentAuto) put(*storage.segmentAuto ? " SEGMENT SPACE MANAGEMENT AUTO" : " SEGMENT SPACE MANAGEMENT MANUAL");
      if (storage.flashback) put(*storage.flashback ? " FLASHBACK ON" : " FLASHBACK OFF");
      if (storage.retention) put(*storage.retention ? " RETENTION GUARANTEE" : " RETENTION NOGUARANTEE");
      break;
    case Action::Drop:
      if (storage.includingContents) put(" INCLUDING CONTENTS");
      if (storage.removeFiles) put(*storage.removeFiles ? " AND DATAFILES" : " KEEP DATAFILES");
      if (storage.cascadeConstraints) put(" CASCADE CONSTRAINTS");
      break;
    case Action::AddFile: put(storage.tempfile ? " ADD TEMPFILE" : " ADD DATAFILE"); files(); break;
    case Action::DropFile: put(storage.tempfile ? " DROP TEMPFILE " : " DROP DATAFILE "); reference(); break;
    case Action::Rename: put(" RENAME TO "); requiredName(storage.rename); break;
    case Action::Resize: put(" RESIZE "); requiredSize(storage.size); break;
    case Action::Autoextend: autoextend(storage.autoextend); break;
    case Action::Shrink:
      put(" SHRINK SPACE");
      if (storage.size) { put(" KEEP "); size(*storage.size); }
      break;
    case Action::Coalesce: put(" COALESCE"); break;
    case Action::Group: group(); break;
    case Action::Retention: put(storage.retention == true ? " RETENTION GUARANTEE" : " RETENTION NOGUARANTEE"); break;
    case Action::Logging: put(storage.logging == true ? " LOGGING" : " NOLOGGING"); break;
    case Action::Status: state(); break;
    default: fail("invalid Oracle storage operation", DiagnosticCode::InvalidQueryShape);
    }
  }

void Printer::table(const ModelStatement &q, std::size_t index) {
    if (index >= q.tables.size())
      fail("invalid table reference", DiagnosticCode::InvalidQueryShape);
    const auto &t = q.tables[index];
    if (t.spannerChangeRead)
      fail("Spanner change streams require their native streaming request");
    if (t.mysqlDual) {
      if (!mysql() || dialect != program.sourceDialect) fail("DUAL requires MySQL event schedule semantics");
      put("DUAL");
      return;
    }
    if (t.pseudo)
      fail("pseudo-table cannot be a FROM source");
    if (const auto &series = t.integerSeries) {
      if ((!pg() && !mssql()) || program.sourceDialect != dialect || t.alias.empty() ||
          !t.definition || t.definition->columns.size() != 1 ||
          (series->bits != 32 && series->bits != 64) || series->step == 0)
        fail("invalid portable integer series", DiagnosticCode::InvalidQueryShape);
      const auto &output = t.definition->columns.front().name;
      const bool wrapped = mssql() && output != "value";
      if (wrapped) {
        put("(SELECT [value] AS ");
        identifier(output);
        put(" FROM ");
      }
      put(pg() ? "pg_catalog.generate_series(" : "GENERATE_SERIES(");
      const auto bound = [&](const auto &value) {
        if (series->bits == 32 && value && (*value < std::numeric_limits<std::int32_t>::min() ||
                                           *value > std::numeric_limits<std::int32_t>::max()))
          fail("integer series argument exceeds its type", DiagnosticCode::InvalidQueryShape);
        put("CAST(");
        put(value ? std::to_string(*value) : "NULL");
        put(series->bits == 64 ? " AS BIGINT)" : " AS INT)");
      };
      bound(series->start);
      put(", ");
      bound(series->stop);
      put(", ");
      bound(series->step);
      put(wrapped ? ")) AS " : ") AS ");
      identifier(t.alias);
      if (pg()) {
        put("(");
        identifier(output);
        put(")");
      }
      return;
    }
    if (t.pivot && pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres)) {
      postgresPivot(q,t);
      return;
    }
    if (t.unpivot && pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres)) {
      postgresUnpivot(q,t);
      return;
    }
    if (t.clickHouseMerge)
      fail("ClickHouse merge requires native table selection");
    if (t.derbyTableFunction)
      fail("Derby table functions require the original statement");
    if (t.firebirdProcedure) {
      if (!firebird() || !dialectPrinterTraits(program.sourceDialect).isFirebirdEngine)
        fail("Firebird selectable procedures require native row-source semantics");
      name(t.name);
      if (!t.firebirdProcedure->arguments.empty()) {
        put("(");
        separated(t.firebirdProcedure->arguments, [&](auto id) { expr(q, id, ExpressionRoot::Delimited); });
        put(")");
      }
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
      }
      return;
    }
    if (t.trinoUnnest) {
      const auto &unnest = t.trinoUnnest->syntax;
      const auto &elementTypes = t.trinoUnnest->postgresElementTypes;
      const bool postgresZip = !elementTypes.empty() && pg() &&
          program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && usesCoreSqlGrammar(targetExtension);
      const bool nativeUnnest = elementTypes.empty() && trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino);
      if (!nativeUnnest && !postgresZip)
        fail("Trino UNNEST requires native row-source semantics");
      if (unnest.arguments.empty() || (t.alias.empty() && !t.columnAliases.empty()))
        fail("invalid Trino UNNEST row source", DiagnosticCode::InvalidQueryShape);
      if (postgresZip) {
        if (elementTypes.size() != unnest.arguments.size() || t.alias.empty() ||
            t.columnAliases.size() != unnest.arguments.size() + std::size_t(unnest.withOrdinality))
          fail("the PostgreSQL UNNEST mapping requires explicit output names", DiagnosticCode::InvalidQueryShape);
        const bool zip = unnest.arguments.size() > 1;
        if (zip) put("ROWS FROM (");
        for (std::size_t i = 0; i < unnest.arguments.size(); ++i) {
          if (i) put(", ");
          const auto argument = unnest.arguments[i];
          const auto &element = elementTypes[i];
          if (element != "BOOLEAN" && element != "SMALLINT" && element != "INTEGER" && element != "BIGINT" &&
              element != "BYTEA")
            fail("invalid PostgreSQL UNNEST array element type", DiagnosticCode::InvalidQueryShape);
          put("pg_catalog.unnest(");
          const bool cast = expression(q, argument).kind == ExprKind::ArrayConstructor;
          if (cast) put("CAST(");
          expr(q, argument, ExpressionRoot::Delimited);
          if (cast) { put(" AS "); put(element == "BYTEA" ? "pg_catalog.bytea" : element); put("[])"); }
          put(")");
        }
        if (zip) put(")");
      } else {
        put("UNNEST(");
        separated(unnest.arguments, [&](auto argument) { expr(q, argument, ExpressionRoot::Delimited); });
        put(")");
      }
      if (unnest.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.snowflakeFlatten)
      fail("Snowflake FLATTEN SQL generation requires native row-source support");
    if (t.h2RowFunction) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect)
        fail("H2 row functions require native row-source semantics");
      const auto &function = *t.h2RowFunction;
      if (function.rangeSchema) {
        identifier(*function.rangeSchema);
        put(".");
      }
      put(h2RowFunctionName(function.kind));
      put("(");
      if (h2TypedTable(function.kind)) {
        if (function.columns.empty() || function.columns.size() != function.arguments.size() ||
            function.withOrdinality || function.rangeSchema)
          fail("invalid H2 typed table declaration", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < function.columns.size(); ++i) {
          if (i) put(", ");
          const auto &column = function.columns[i];
          identifier(column.name);
          put(" ");
          type(*column.type);
          put(" = ");
          expr(q, function.arguments[i]);
        }
      } else {
        separated(function.arguments, [&](const auto &argument) { expr(q, argument); });
      }
      put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.oracleRowSource) {
      const auto &row = t.oracleRowSource->syntax;
      if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension)
        fail("Oracle row sources need native table function and collection semantics");
      const bool wrapper = row.form == OracleRowSource::Form::Collection;
      if (wrapper) put("TABLE(");
      const auto &input = q.expressions.at(row.value);
      if (wrapper && input.kind == ExprKind::Subquery) expressionQuery(input.query);
      else expr(q, row.value);
      if (wrapper) put(")");
      if (!t.alias.empty()) {
        put(" ");
        identifier(t.alias);
      }
      return;
    }
    if (t.postgresTableFunction) {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
        fail("PostgreSQL functions in FROM require native row-source semantics");
      const auto &function = *t.postgresTableFunction;
      if (function.members.empty() || (!function.rowsFrom && function.members.size() != 1))
        fail("invalid PostgreSQL function members", DiagnosticCode::InvalidQueryShape);
      const auto columns = [&](const auto &items) {
        put("(");
        separated(items, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
        });
        put(")");
      };
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (function.rowsFrom) put("ROWS FROM(");
      separated(function.members, [&](const auto &member) {
        expr(q, member.call);
        if (function.rowsFrom && !member.columns.empty()) {
          put(" AS ");
          columns(member.columns);
        }
      });
      if (function.rowsFrom) put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      const auto &typed = function.members.front().columns;
      if (!t.inferredFunctionAlias || (!function.rowsFrom && !typed.empty()) || !t.columnAliases.empty()) {
        put(" AS ");
        if (!t.inferredFunctionAlias) identifier(t.alias);
        if (!function.rowsFrom && !typed.empty()) columns(typed);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.postgresFunction!=PostgresRowFunction::None) {
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || !t.query || t.alias.empty())
        fail("set-returning function requires compatible PostgreSQL semantics");
      const auto &rows=query(t.query);
      if (rows.projections.size()!=1 || rows.projections.front().alias.empty())
        fail("set-returning function has an incomplete output shape",DiagnosticCode::InvalidQueryShape);
      const auto &projection=rows.projections.front();
      expr(rows,projection.expression);
      if (t.ordinalityColumn) put(" WITH ORDINALITY");
      const auto defaultAlias=t.postgresFunction==PostgresRowFunction::Unnest?"unnest":"generate_series";
      const bool omitAlias=t.sourceFunctionColumnAliases && t.inferredFunctionAlias && t.alias==defaultAlias;
      const auto effectiveColumn=omitAlias?std::string(defaultAlias):t.alias;
      auto aliases=t.sourceFunctionColumnAliases.value_or(t.ordinalityColumn?2:1);
      if((!aliases && projection.alias!=effectiveColumn) || (t.ordinalityColumn && *t.ordinalityColumn!="ordinality" && aliases<2))
        aliases=t.ordinalityColumn?2:1;
      if(aliases>2 || (aliases==2 && !t.ordinalityColumn))
        fail("invalid PostgreSQL function column alias count",DiagnosticCode::InvalidQueryShape);
      if(!omitAlias || aliases) {
        put(" AS ");identifier(t.alias);
      }
      if(aliases) {
        put("(");identifier(projection.alias);
        if (aliases==2) {put(", ");identifier(*t.ordinalityColumn);}
        put(")");
      }
      return;
    }
    if (t.sqlServerFunction) {
      if (!mssql() || program.sourceDialect != dialect)
        fail("SQL Server table-valued functions require native row-source semantics");
      const auto &function = *t.sqlServerFunction;
      const auto builtin = sqlServerRowFunctionName(function.kind);
      if (function.kind != SqlServerRowFunction::XmlNodes && !builtin.empty() && !t.columnAliases.empty())
        fail("built-in SQL Server table functions do not accept output column alias lists");
      if (function.kind == SqlServerRowFunction::XmlNodes) {
        if (!function.xmlReceiver || t.alias.empty() || t.columnAliases.size() != 1 ||
            function.arguments.size() != 1 || q.expressions.at(function.arguments.front()).kind != ExprKind::String)
          fail("invalid SQL Server XML nodes row source", DiagnosticCode::InvalidQueryShape);
        expr(q, function.xmlReceiver);
        put(".nodes");
      } else if (builtin.empty()) name(t.name);
      else put(builtin);
      put("(");
      if (const auto &fts = function.fullText) {
        using Target = SqlServerFullTextTarget;
        const auto property = fts->target.target == Target::Property;
        const auto list = fts->target.target == Target::Columns;
        const auto all = fts->target.target == Target::AllColumns;
        if (!sqlServerRankedFullText(function.kind) || fts->relation.empty() || fts->relation.size() > 4 ||
            fts->relation.back().empty() || (fts->relation.size() == 4 && !fts->relation.front().empty()) ||
            function.arguments.size() != 1u + std::size_t(fts->language) + std::size_t(fts->limit) ||
            (all ? !fts->columns.empty() : list ? fts->columns.empty() : fts->columns.size() != 1) ||
            property != fts->target.property.has_value())
          fail("invalid SQL Server ranked full-text row source", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < fts->relation.size(); ++i) {
          if (i) put(".");
          if (!fts->relation[i].empty()) identifier(fts->relation[i]);
        }
        put(", ");
        if (all) {
          put("*");
        } else if (property) {
          put("PROPERTY(");
          identifier(fts->columns.front().name);
          put(", ");
          literal(fts->target.property->name, fts->target.property->unicodeString);
          put(")");
        } else {
          if (list) put("(");
          separated(fts->columns, [&](const auto &column) { identifier(column.name); });
          if (list) put(")");
        }
        put(", ");
        expr(q, function.arguments.front());
        if (fts->language) {
          put(", LANGUAGE ");
          expr(q, function.arguments.at(1));
        }
        if (fts->limit) {
          put(", ");
          expr(q, function.arguments.back());
        }
      } else {
        separated(function.arguments, [&](const auto id) { expr(q, id); });
      }
      put(")");
      if (!function.columns.empty()) {
        put(" WITH (");
        separated(function.columns, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
          if (column.path) {
            if (q.expressions.at(column.path).kind != ExprKind::String)
              fail("OPENJSON output path must be a string literal", DiagnosticCode::InvalidQueryShape);
            put(" ");
            expr(q, column.path);
          }
          if (column.asJson) put(" AS JSON");
        });
        put(")");
      }
    } else if (t.postgresJsonTable) {
      if (!pg() || program.sourceDialect != dialect)
        fail("PostgreSQL JSON_TABLE requires native path evaluation and row expansion");
      const auto &json = *t.postgresJsonTable;
      if (t.sourceLateralKeyword) put("LATERAL ");
      put("JSON_TABLE(");
      expr(q, json.document);
      postgresJsonFormat(json.format);
      put(", ");
      literal(json.path);
      if (json.pathName) {
        put(" AS ");
        identifier(*json.pathName);
      }
      if (!json.passing.empty()) {
        put(" PASSING ");
        separated(json.passing, [&](const auto &argument) {
          expr(q, argument.value);
          postgresJsonFormat(argument.declaration.format);
          put(" AS ");
          identifier(argument.declaration.name);
        });
      }
      postgresJsonColumns(q, json.columns, 0);
      postgresJsonResponse(q, json.onError, " ON ERROR");
      put(")");
    } else if (t.sqliteJsonWalk) {
      if (!sqlite() || program.sourceDialect != dialect)
        fail("SQLite JSON walkers require the native virtual-table semantics");
      tableName(t);
      if (t.sqliteJsonWalk->explicitCall) {
        put("(");
        separated(t.sqliteJsonWalk->arguments, [&](const auto argument) { expr(q, argument); });
        put(")");
      }
    } else if (t.jsonTable) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || t.alias.empty())
        fail("JSON_TABLE requires a native MySQL document and relation alias");
      put("JSON_TABLE(");
      expr(q, t.jsonTable->document);
      put(", ");
      literal(t.jsonTable->path);
      jsonTableColumns(t.jsonTable->columns, 0);
      put(")");
    } else if (t.name.empty()) {
      if (t.sourceLateralKeyword && pg()) put("LATERAL ");
      put("(");
      statement(t.query);
      put(")");
    } else
      tableName(t);
    if (t.oracleFlashback) {
      if (!oracle() || program.sourceDialect != dialect)
        fail("Oracle flashback requires native historical row-source semantics");
      const auto &flashback = *t.oracleFlashback;
      const auto unit = [&](OracleFlashbackUnit value) {
        put(value == OracleFlashbackUnit::Scn ? " SCN " : " TIMESTAMP ");
      };
      if (flashback.versions) {
        const auto &range = *flashback.versions;
        put(" VERSIONS BETWEEN");
        unit(range.unit);
        if (range.lower) expr(q, range.lower);
        else put("MINVALUE");
        put(" AND ");
        if (range.upper) expr(q, range.upper);
        else put("MAXVALUE");
      }
      if (flashback.asOf) {
        put(" AS OF");
        unit(flashback.asOf->unit);
        expr(q, flashback.asOf->value);
      }
    }
    if (t.doltRevision)
      fail("Dolt table revisions require the original versioned row source");
    if (t.snowflakeTimeTravel)
      fail("Snowflake Time Travel requires the original historical row source");
    if (t.hsqlDbHistory) {
      if (!dialectPrinterTraits(dialect).isHsqlDbEngine || program.sourceDialect != dialect)
        fail("HyperSQL system-time reads need native history semantics");
      const auto &history = *t.hsqlDbHistory;
      put(" FOR SYSTEM_TIME ");
      switch (history.mode) {
      case HsqlDbHistoricalReadMode::AsOf: put("AS OF "); break;
      case HsqlDbHistoricalReadMode::FromTo: put("FROM "); break;
      case HsqlDbHistoricalReadMode::Between: put("BETWEEN "); break;
      }
      expr(q, history.lower);
      if (history.upper) {
        put(history.mode == HsqlDbHistoricalReadMode::FromTo ? " TO " : " AND ");
        expr(q, history.upper);
      }
    }
    if (t.rowMatch) rowMatch(*t.rowMatch);
    std::string inputAlias=t.alias;
    if (t.pivot) inputAlias=t.pivot->inputAlias.value_or(std::string{});
    if (t.unpivot) inputAlias=t.unpivot->inputAlias.value_or(std::string{});
    if (t.name.empty() && t.query && inputAlias.empty() && !sqlite() && !oracle() && !pg() && !trino())
      fail("target requires an explicit derived table alias");
    if (!inputAlias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(inputAlias);
    }
    if (t.tiDbSnapshot) {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect)
        fail("TiDB stale reads require the native historical snapshot");
      put(" AS OF TIMESTAMP ");
      expr(q, t.tiDbSnapshot->timestamp);
    }
    indexHints(t);
    sqlServerTableHints(t);
    if (!t.columnAliases.empty()) {
      const bool namedPostgresSource = pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && !t.name.empty();
      if (!allowsDerivedColumnAliases(dialect) || inputAlias.empty() ||
          (!namedPostgresSource && !t.sqlServerFunction && !t.postgresJsonTable && (!t.query || !t.name.empty())))
        fail("target does not support this derived table column alias list");
      if (dialect != program.sourceDialect && !pg() &&
          (!t.definition || !t.definition->arityKnown || t.definition->columns.size() != t.columnAliases.size()))
        fail("target requires one derived alias per column; source has a partial alias list");
      put(" (");
      separated(t.columnAliases, [&](const auto &name) { identifier(name); });
      put(")");
    }
    if (t.sampling) {
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || t.query ||
          t.sampling->milliPercent>TableSampling::full)
        fail("TABLESAMPLE requires native PostgreSQL scan and sampling semantics");
      put(t.sampling->method == TableSamplingMethod::System ? " TABLESAMPLE SYSTEM (" : " TABLESAMPLE BERNOULLI (");
      put(tableSamplePercent(t.sampling->milliPercent));
      put(")");
      if (t.sampling->repeatable) {
        put(" REPEATABLE (");
        put(std::to_string(*t.sampling->repeatable));
        put(")");
      }
    }
    if (t.pivot) pivot(q, *t.pivot);
    if (t.unpivot) unpivot(q,*t.unpivot);
  }

void Printer::rowMatch(const ModelRowMatch &match) {
    if (!oracle() || dialect!=program.sourceDialect ||
        (match.comparison!="=" && match.comparison!="<>" && match.comparison!="<" &&
         match.comparison!=">" && match.comparison!="<=" && match.comparison!=">=") ||
        (!match.nullOrdering.empty() && match.nullOrdering!="FIRST" && match.nullOrdering!="LAST"))
      fail("MATCH_RECOGNIZE requires native Oracle row pattern semantics");
    put(" MATCH_RECOGNIZE (");
    if (match.partition) {
      put("PARTITION BY ");
      identifier(*match.partition);
      put(" ");
    }
    put("ORDER BY ");
    identifier(match.order);
    put(match.descending?" DESC":" ASC");
    if (!match.nullOrdering.empty()) {
      put(" NULLS ");
      put(match.nullOrdering);
    }
    put(" MEASURES COUNT(*) AS ");
    identifier(match.measure);
    put(" ONE ROW PER MATCH AFTER MATCH SKIP PAST LAST ROW PATTERN (");
    identifier(match.variable);
    put("+) DEFINE ");
    identifier(match.variable);
    put(" AS ");
    identifier(match.variable);
    put(".");
    identifier(match.testColumn);
    put(" ");
    put(match.comparison);
    put(" ");
    put(std::to_string(match.threshold));
    put(")");
  }

void Printer::postgresTransformSource(const ModelTable &table,std::string_view alias,std::size_t width) {
    put(" FROM (");
    if (table.name.empty()) statement(table.query);
    else {
      put("SELECT * FROM ");
      tableName(table);
    }
    put(") AS ");
    identifier(std::string(alias));
    put(" (");
    for (std::size_t i=0;i<width;++i) {
      if (i) put(", ");
      identifier("__nvd_col_"+std::to_string(i));
    }
    put(")");
  }

void Printer::postgresPivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.pivot;
    if (table.sampling || !shape.relationAlias || !table.pivotInput || !table.definition ||
        !table.definition->complete || shape.axisOrdinals.empty() || shape.buckets.empty() ||
        table.definition->columns.size()!=shape.groupingOrdinals.size()+shape.buckets.size())
      fail("Calcite PIVOT emission needs resolved columns and an output alias");
    const auto aggregate=asciiUpper(shape.aggregate);
    if (aggregate!="COUNT" && aggregate!="SUM" && aggregate!="MIN" && aggregate!="MAX" && aggregate!="AVG")
      fail("unsupported PostgreSQL PIVOT aggregate");
    if (!shape.argumentOrdinal && aggregate!="COUNT")
      fail("PostgreSQL PIVOT aggregate is missing its input",DiagnosticCode::InvalidQueryShape);
    constexpr auto source="__nvd_pivot_input";
    const auto field=[&](std::size_t ordinal) {
      if (ordinal>=table.pivotInput->columns.size())
        fail("invalid PostgreSQL PIVOT input ordinal",DiagnosticCode::InvalidQueryShape);
      identifier(source);
      put(".");
      identifier("__nvd_col_"+std::to_string(ordinal));
    };
    put("(SELECT ");
    for (std::size_t i=0;i<shape.groupingOrdinals.size();++i) {
      field(shape.groupingOrdinals[i]);
      put(" AS ");
      identifier(table.definition->columns[i].name);
      put(", ");
    }
    for (std::size_t i=0;i<shape.buckets.size();++i) {
      const auto &bucket=shape.buckets[i];
      if (i) put(", ");
      put("pg_catalog.");
      put(aggregate);
      put("(");
      if (shape.argumentOrdinal) field(*shape.argumentOrdinal);
      else put("*");
      put(") FILTER (WHERE ");
      if (bucket.values.size()!=shape.axisOrdinals.size())
        fail("invalid PostgreSQL PIVOT bucket width",DiagnosticCode::InvalidQueryShape);
      for (std::size_t j=0;j<bucket.values.size();++j) {
        if (j) put(" AND ");
        field(shape.axisOrdinals[j]);
        put(" = ");
        expr(query,bucket.values[j]);
      }
      put(") AS ");
      identifier(table.definition->columns[shape.groupingOrdinals.size()+i].name);
    }
    postgresTransformSource(table,source,table.pivotInput->columns.size());
    put(" GROUP BY ");
    if (shape.groupingOrdinals.empty()) put("()");
    else separated(shape.groupingOrdinals,field);
    put(") AS ");
    identifier(*shape.relationAlias);
  }

void Printer::postgresUnpivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.unpivot;
    if (!table.query || table.sampling || !shape.relationAlias || !table.unpivotInput ||
        !table.definition || !table.definition->complete || shape.measures.empty() ||
        shape.descriptors.empty() || shape.inputOrdinals.empty() || shape.inputOrdinals.size()!=shape.inputs.size())
      fail("Calcite UNPIVOT emission needs a derived input with resolved columns");
    const std::string source="__nvd_unpivot_input",values="__nvd_unpivot_values";
    const auto sourceColumn=[&](std::size_t ordinal) { return "__nvd_col_"+std::to_string(ordinal); };
    const auto field=[&](const std::string &alias,const std::string &column) {
      identifier(alias);
      put(".");
      identifier(column);
    };
    put("(SELECT ");
    for (auto ordinal:shape.retainedOrdinals) {
      field(source,sourceColumn(ordinal));
      put(" AS ");
      identifier(table.unpivotInput->columns.at(ordinal).name);
      put(", ");
    }
    for (const auto &label:shape.descriptors) {
      field(values,label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { field(values,measure); });
    postgresTransformSource(table,source,table.unpivotInput->columns.size());
    put(" CROSS JOIN LATERAL (VALUES ");
    for (std::size_t i=0;i<shape.inputs.size();++i) {
      const auto &input=shape.inputs[i];
      if (shape.inputOrdinals[i].size()!=shape.measures.size() || input.columns.size()!=shape.measures.size() ||
          (!input.labels.empty() && input.labels.size()!=shape.descriptors.size()))
        fail("invalid Calcite UNPIVOT row mapping",DiagnosticCode::InvalidQueryShape);
      if (i) put(", ");
      put("(");
      const auto defaultLabel=input.labels.empty()?unpivotDefaultLabel(input.columns):std::string{};
      for (std::size_t j=0;j<shape.descriptors.size();++j) {
        put("CAST(");
        if (input.labels.empty()) literal(defaultLabel);
        else expr(query,input.labels[j]);
        put(" AS text), ");
      }
      separated(shape.inputOrdinals[i],[&](auto ordinal) { field(source,sourceColumn(ordinal)); });
      put(")");
    }
    put(") AS ");
    identifier(values);
    put(" (");
    for (const auto &label:shape.descriptors) {
      identifier(label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { identifier(measure); });
    put(")");
    if (!shape.includeNulls.value_or(false)) {
      put(" WHERE ");
      for (std::size_t i=0;i<shape.measures.size();++i) {
        if (i) put(" OR ");
        field(values,shape.measures[i]);
        put(" IS NOT NULL");
      }
    }
    put(") AS ");
    identifier(*shape.relationAlias);
  }

void Printer::unpivot(const ModelStatement &query,const ModelUnpivot &unpivot) {
    if (dialect!=program.sourceDialect || (!oracle() && !mssql()))
      fail("UNPIVOT requires an explicit target mapping");
    if (unpivot.inputs.empty() || unpivot.measures.empty() || unpivot.descriptors.empty() ||
        (mssql() && (!unpivot.relationAlias || unpivot.includeNulls ||
                     unpivot.measures.size()!=1 || unpivot.descriptors.size()!=1)))
      fail("invalid UNPIVOT model",DiagnosticCode::InvalidQueryShape);
    const auto names=[&](const std::vector<std::string> &columns) {
      if (columns.size()>1) put("(");
      separated(columns,[&](const auto &column) { identifier(column); });
      if (columns.size()>1) put(")");
    };
    put(" UNPIVOT");
    if (unpivot.includeNulls)
      put(*unpivot.includeNulls?" INCLUDE NULLS":" EXCLUDE NULLS");
    put(" (");
    names(unpivot.measures);
    put(" FOR ");
    names(unpivot.descriptors);
    put(" IN (");
    separated(unpivot.inputs,[&](const auto &input) {
      if (input.columns.size()!=unpivot.measures.size()) fail("invalid UNPIVOT input tuple");
      names(input.columns);
      if (!input.labels.empty()) {
        if (!oracle() || input.labels.size()!=unpivot.descriptors.size()) fail("invalid UNPIVOT label tuple");
        put(" AS ");
        if (input.labels.size()>1) put("(");
        separated(input.labels,[&](auto label) { expr(query,label); });
        if (input.labels.size()>1) put(")");
      }
    });
    put("))");
    if (unpivot.relationAlias) {
      put(oracle()?" ":" AS ");
      identifier(*unpivot.relationAlias);
    }
  }

void Printer::pivot(const ModelStatement &q, const ModelPivot &pivot) {
    if (dialect != program.sourceDialect || (!oracle() && !mssql()))
      fail("PIVOT requires proven target grouping and output column semantics");
    const auto &fn = pivot.aggregate;
    if ((fn != "SUM" && fn != "AVG" && fn != "MIN" && fn != "MAX" && fn != "COUNT" &&
         !(mssql() && fn == "COUNT_BIG")) || pivot.axes.size()!=1 || pivot.buckets.empty() ||
        (pivot.argument.empty() && !(oracle() && fn == "COUNT")) ||
        (mssql() && (!pivot.relationAlias || pivot.aggregateAlias)))
      fail("invalid PIVOT model", DiagnosticCode::InvalidQueryShape);
    put(" PIVOT (");
    put(fn);
    put("(");
    if (pivot.argument.empty()) put("*");
    else name(pivot.argument);
    put(")");
    if (pivot.aggregateAlias) { put(" AS "); identifier(*pivot.aggregateAlias); }
    put(" FOR ");
    identifier(pivot.axes.front());
    put(" IN (");
    separated(pivot.buckets, [&](const auto &bucket) {
      if (mssql()) {
        if (!bucket.name || !bucket.values.empty()) fail("invalid SQL Server PIVOT output column");
        identifier(*bucket.name);
      } else {
        if (bucket.values.size()!=1) fail("Oracle PIVOT needs a static IN value");
        expr(q,bucket.values.front());
        if (bucket.name) { put(" AS "); identifier(*bucket.name); }
      }
    });
    put("))");
    if (pivot.relationAlias) {
      put(oracle() ? " " : " AS ");
      identifier(*pivot.relationAlias);
    }
  }

void Printer::postgresJsonResponse(const ModelStatement &q, const PostgresJsonBehavior &behavior, const char *event) {
    using Response = PostgresJsonResponse;
    switch (behavior.response) {
    case Response::Unspecified: return;
    case Response::Null: put(" NULL"); break;
    case Response::Error: put(" ERROR"); break;
    case Response::Default: put(" DEFAULT "); expr(q, behavior.fallback); break;
    case Response::True: put(" TRUE"); break;
    case Response::False: put(" FALSE"); break;
    case Response::Unknown: put(" UNKNOWN"); break;
    case Response::EmptyArray: put(" EMPTY ARRAY"); break;
    case Response::EmptyObject: put(" EMPTY OBJECT"); break;
    }
    put(event);
  }

void Printer::postgresJsonColumns(const ModelStatement &q,
      const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &columns,
      std::size_t depth) {
    using Kind = JsonTableColumnKind;
    using Wrapper = PostgresJsonWrapper;
    if (columns.empty()) fail("JSON_TABLE requires at least one column", DiagnosticCode::InvalidQueryShape);
    if (depth >= 128)
      fail("JSON_TABLE column nesting exceeds output limit", DiagnosticCode::ResourceLimit);
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      if (column.kind == Kind::Nested) {
        if (!column.path) fail("NESTED PATH requires a path literal", DiagnosticCode::InvalidQueryShape);
        put("NESTED PATH ");
        literal(*column.path);
        if (column.pathName) {
          put(" AS ");
          identifier(*column.pathName);
        }
        postgresJsonColumns(q, column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE column lacks a name", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == Kind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      if (column.kind == Kind::Exists) put(" EXISTS");
      postgresJsonFormat(column.format);
      if (column.path) {
        put(" PATH ");
        literal(*column.path);
      }
      switch (column.wrapper) {
      case Wrapper::Default: break;
      case Wrapper::Without: put(" WITHOUT WRAPPER"); break;
      case Wrapper::Conditional: put(" WITH CONDITIONAL WRAPPER"); break;
      case Wrapper::Unconditional: put(" WITH UNCONDITIONAL WRAPPER"); break;
      }
      if (column.quotes == PostgresJsonQuotes::Keep) put(" KEEP QUOTES");
      if (column.quotes == PostgresJsonQuotes::Omit) put(" OMIT QUOTES");
      postgresJsonResponse(q, column.onEmpty, " ON EMPTY");
      postgresJsonResponse(q, column.onError, " ON ERROR");
    });
    put(")");
  }

void Printer::jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string,std::vector<std::string>>> &columns,
                        std::size_t depth) {
    if (columns.empty() || depth >= options.maxNesting)
      fail("invalid or over-budget JSON_TABLE column structure", DiagnosticCode::ResourceLimit);
    auto response = [&](const JsonTableResponse &behavior, const char *event) {
      switch (behavior.kind) {
      case JsonTableResponseKind::Unspecified: return;
      case JsonTableResponseKind::Null: put(" NULL"); break;
      case JsonTableResponseKind::Error: put(" ERROR"); break;
      case JsonTableResponseKind::Default: put(" DEFAULT "); literal(behavior.json); break;
      }
      put(event);
    };
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      tick();
      if (column.kind == JsonTableColumnKind::Nested) {
        put("NESTED PATH ");
        literal(column.path);
        jsonTableColumns(column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE output column name is missing", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == JsonTableColumnKind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      put(column.kind == JsonTableColumnKind::Exists ? " EXISTS PATH " : " PATH ");
      literal(column.path);
      response(column.onEmpty, " ON EMPTY");
      response(column.onError, " ON ERROR");
    });
    put(")");
  }

void Printer::relation(const ModelStatement &q, RelationId root) {
    struct Action {
      RelationId relation = 0;
      ExprId expression = 0;
      std::string text;
      bool allowComma = true;
    };
    std::vector<Action> work{{root, 0, {}}};
    auto text = [&](std::string t) { work.push_back({0, 0, std::move(t)}); };
    while (!work.empty()) {
      tick();
      auto a = std::move(work.back());
      work.pop_back();
      if (a.expression) {
        expr(q, a.expression, ExpressionRoot::Delimited);
        continue;
      }
      if (!a.relation) {
        put(a.text);
        continue;
      }
      if (a.relation > q.relations.size())
        fail("invalid relation reference", DiagnosticCode::InvalidQueryShape);
      const auto &r = q.relations[a.relation - 1];
      if (!r.left) {
        table(q, r.table);
        continue;
      }
      if (!r.right)
        fail("join missing right operand", DiagnosticCode::InvalidQueryShape);
      const bool nativeTrino = trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino);
      const bool nativeComma = r.comma && (nativeTrino || (pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres)));
      const bool sqliteSource = dialectPrinterTraits(program.sourceDialect).isSqliteEngine;
      const bool sqliteComma = sqlite() && sqliteSource && r.comma;
      if (sqliteSource && !sqlite() && ((r.comma && (r.condition || !r.usingColumns.empty())) ||
          (!r.natural && r.join != JoinKind::Cross && !r.condition && r.usingColumns.empty())))
        fail("SQLite join precedence or omitted condition requires a target rewrite");
      if(nativeComma) {
        if(!a.allowComma || r.join!=JoinKind::Cross || r.condition || r.natural || !r.usingColumns.empty())
          fail("comma source list cannot be used as a joined-table operand",DiagnosticCode::InvalidQueryShape);
        work.push_back({r.right,0,{}});text(", ");work.push_back({r.left,0,{}});
        continue;
      }
      const bool sourceInner=pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) &&
          r.sourceJoinKind==JoinKind::Inner && r.join==JoinKind::Cross && r.lateral &&
          !r.implicitLateral && !r.condition && !r.natural && r.usingColumns.empty();
      std::string join;
      if (r.fixedOrder && sqlite() && sqliteSource && r.join == JoinKind::Cross) {
        join = "CROSS JOIN";
      } else if (r.fixedOrder) {
        if (!mysql() || (r.lateral && !r.implicitLateral) || r.join != JoinKind::Inner || r.natural)
          fail("fixed join order requires a native STRAIGHT_JOIN");
        join = "STRAIGHT_JOIN";
      } else if (r.lateral && !r.implicitLateral && !nativeTrino) {
        const bool postgresPredicate = pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres);
        if ((!mssql() && !oracle() && !pg()) ||
            (r.join != JoinKind::Cross && r.join != JoinKind::Left &&
             !(postgresPredicate && r.join == JoinKind::Inner)) ||
            (!postgresPredicate && (r.condition || r.natural || !r.usingColumns.empty())))
          fail("invalid lateral relation");
        if (pg()) {
          const bool keyword=program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || r.sourceLateralKeyword.value_or(true);
          join = r.join == JoinKind::Left ? "LEFT JOIN" :
                 sourceInner || r.join == JoinKind::Inner ? "INNER JOIN" : "CROSS JOIN";
          if(keyword) join+=" LATERAL";
        }
        else join = r.join == JoinKind::Left ? "OUTER APPLY" : "CROSS APPLY";
      } else switch (r.join) {
      case JoinKind::Inner:
        if (mysql() && dialectPrinterTraits(program.sourceDialect).isMySqlFamilyEngine && r.sourceJoinKind == JoinKind::Cross)
          join = "CROSS JOIN";
        else join = r.natural && dialectPrinterTraits(dialect).isTiDbEngine ? "JOIN" : "INNER JOIN";
        break;
      case JoinKind::Left:
        join = "LEFT JOIN";
        break;
      case JoinKind::Right:
        join = "RIGHT JOIN";
        break;
      case JoinKind::Full:
        join = "FULL JOIN";
        break;
      case JoinKind::Cross:
        join = "CROSS JOIN";
        break;
      default:
        fail("invalid JOIN kind", DiagnosticCode::InvalidQueryShape);
      }
      if (pg() && !r.lateral && r.sourceLateralKeyword.value_or(false)) join += " LATERAL";
      put("(");
      text(")");
      if (pg() && r.lateral && !r.condition && !r.natural && r.usingColumns.empty() &&
          (r.join == JoinKind::Left || sourceInner)) {
        text(" ON TRUE");
      } else if (r.condition) {
        work.push_back({0, r.condition, {}});
        text(" ON ");
      } else if (!r.usingColumns.empty()) {

        text(")");
        for (std::size_t i = r.usingColumns.size(); i > 0; --i) {
          text(quotedIdentifier(r.usingColumns[i - 1]));
          if (i > 1)
            text(", ");
        }
        text(" USING (");
      }
      work.push_back({r.right, 0, {},false});
      text(sqliteComma ? ", " : " " + std::string(r.natural ? "NATURAL " : "") + join + " ");
      work.push_back({r.left, 0, {},false});
    }
  }

void Printer::projections(const ModelStatement &q,
                   const std::vector<ModelProjection> &projections) {
    if (projections.empty())
      fail("empty projection list", DiagnosticCode::InvalidQueryShape);
    separated(projections, [&](const auto &p) {
      if (!p.trinoWildcardAliases.empty() || expression(q, p.expression).kind == ExprKind::TrinoRowWildcard)
        fail("Trino ROW wildcard expansion requires native output shape semantics");
      if (!p.excludedColumns.empty())
        fail("wildcard exclusions require a verified target-specific rewrite");
      if (!p.replacements.empty() || !p.renames.empty())
        fail("wildcard replacements or renames require a verified target-specific rewrite");
      if (p.sqlServerAssignment) sqlServerAssignmentHead(*p.sqlServerAssignment);
      expr(q, p.expression, ExpressionRoot::Delimited);
      bool nativeDefault=false;
      if(pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) && p.implicitAlias) {
        auto field=p.expression;
        while(expression(q,field).kind==ExprKind::Subscript && !expression(q,field).operands.empty()) {
          tick();field=expression(q,field).operands.front();
        }
        const auto &base=expression(q,field);
        nativeDefault=(base.kind==ExprKind::ArrayConstructor && p.alias=="array") ||
            (field!=p.expression && base.kind==ExprKind::Name && !base.name.empty() && p.alias==base.name.back()) ||
            (field==p.expression && base.kind==ExprKind::Call && !base.name.empty() &&
             base.name.back()=="generate_series" && p.alias==base.name.back());
      }
      if (!p.alias.empty() && !nativeDefault) {
        put(" AS ");
        identifier(p.alias);
      }
    });
  }

void Printer::assignments(const ModelStatement &q,
                   const std::vector<Assignment> &assignments) {
    if (assignments.empty())
      fail("empty SET assignments", DiagnosticCode::InvalidQueryShape);
    separated(assignments, [&](const auto &a) {
      if (a.targets.empty() && !a.sqlServerVariable)
        fail("assignment has no target", DiagnosticCode::InvalidQueryShape);
      if ((a.sqlServerVariable || a.sqlServerOperation != SqlServerScalarOperator::Assign) &&
          (!mssql() || dialect != program.sourceDialect))
        fail("compound or variable column assignments require native SQL Server semantics");
      if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
        if (a.sqlServerVariable || a.targets.size() != 1 || expression(q,a.value).kind != ExprKind::String)
          fail("XML modify requires one column and an XML DML literal", DiagnosticCode::InvalidQueryShape);
        expr(q, a.targets.front());
        put(".modify(");
        expr(q, a.value, ExpressionRoot::Delimited);
        put(")");
        return;
      }
      if (a.sqlServerVariable) {
        expr(q, a.sqlServerVariable);
        if (!a.targets.empty()) put(" = ");
      }
      if (a.targets.size() > 1)
        put("(");
      separated(a.targets, [&](auto id) { expr(q, id); });
      if (a.targets.size() > 1)
        put(")");
      const auto operation = sqlServerScalarOperatorName(a.sqlServerOperation);
      if (operation.empty()) fail("unrecognized assignment operator");
      put(" " + std::string(operation) + " ");
      expr(q, a.value, ExpressionRoot::Delimited);
    });
  }

void Printer::order(const ModelStatement &q) {
    if (q.orderBy.empty())
      return;
    put(q.hierarchy && q.hierarchy->orderSiblingsRange.end ? " ORDER SIBLINGS BY " : " ORDER BY ");
    separated(q.orderBy, [&](const auto &o) {
      expr(q, o.expression, ExpressionRoot::Delimited);
      if (o.descending)
        put(" DESC");
      else if (o.explicitAscending && (pg() || db2()) && program.sourceDialect == dialect)
        put(" ASC");
      if (!o.nulls.empty()) {
        if (o.nulls != "FIRST" && o.nulls != "LAST")
          fail("invalid NULL ordering");
        put(" NULLS ");
        put(o.nulls);
      }
    });
  }

void Printer::where(const ModelStatement &q) {
    if (q.ext().currentOf) {
      const auto &cursor = *q.ext().currentOf;
      if (q.where || program.sourceDialect != dialect || (!pg() && !oracle() && !mssql() && !firebird()) ||
          (cursor.kind != CursorReferenceKind::Named && !mssql()))
        fail("positioned writes require the source cursor semantics");
      put(" WHERE CURRENT OF ");
      if (cursor.kind == CursorReferenceKind::Global) put("GLOBAL ");
      const auto local = cursor.localSymbol;
      if (local && (local >= options.localNames.size() || options.localNames[local].positional))
        fail("positioned write requires its named procedure cursor");
      if (cursor.kind == CursorReferenceKind::Variable)
        parameter(local ? "@" + options.localNames[local].name : cursor.name);
      else
        identifier(local ? options.localNames[local].name : cursor.name);
    } else if (q.where) {
      put(" WHERE ");
      expr(q, q.where, ExpressionRoot::Delimited);
    }
  }

void Printer::exasolSkyline(const ModelStatement &q) {
    if (!q.ext().exasolSkyline) return;
    if (!dialectPrinterTraits(dialect).isExasolEngine || !dialectPrinterTraits(program.sourceDialect).isExasolEngine ||
        (q.kind != StatementKind::Select && q.kind != StatementKind::Update && q.kind != StatementKind::Delete))
      fail("PREFERRING requires the native Exasol Skyline semantics");
    const auto &skyline = *q.ext().exasolSkyline;
    using Kind = ExasolPreferenceKind;
    enum class Token { Term, Close, Plus, PriorTo };
    std::vector<std::pair<Token, std::size_t>> pending{{Token::Term, skyline.root}};
    put(" PREFERRING ");
    while (!pending.empty()) {
      tick();
      const auto [token, index] = pending.back();
      pending.pop_back();
      if (token == Token::Close) { put(")"); continue; }
      if (token == Token::Plus) { put(" PLUS "); continue; }
      if (token == Token::PriorTo) { put(" PRIOR TO "); continue; }
      if (!index || index > skyline.terms.size()) fail("invalid Exasol preference term", DiagnosticCode::InvalidQueryShape);
      const auto &term = skyline.terms[index - 1];
      if (term.left >= index || term.right >= index) fail("cyclic Exasol preference term", DiagnosticCode::InvalidQueryShape);
      switch (term.kind) {
      case Kind::Group:
      case Kind::Inverse: {
        const bool unwrap = term.kind == Kind::Group && term.left && term.left <= skyline.terms.size() &&
            skyline.terms[term.left - 1].kind == Kind::Predicate;
        if (!unwrap) { put(term.kind == Kind::Inverse ? "INVERSE(" : "("); pending.emplace_back(Token::Close, 0); }
        pending.emplace_back(Token::Term, term.left);
        break;
      }
      case Kind::Plus:
      case Kind::PriorTo:
        pending.emplace_back(Token::Term, term.right);
        pending.emplace_back(term.kind == Kind::Plus ? Token::Plus : Token::PriorTo, 0);
        pending.emplace_back(Token::Term, term.left);
        break;
      case Kind::High:
      case Kind::Low:
      case Kind::Predicate:
        if (term.kind == Kind::High) put("HIGH ");
        else if (term.kind == Kind::Low) put("LOW ");
        expr(q, term.expression, ExpressionRoot::Delimited);
        break;
      }
    }
    if (!skyline.partitionBy.empty()) {
      put(" PARTITION BY ");
      separated(skyline.partitionBy, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    }
  }

void Printer::sqlServerCursor(const ModelStatement &q) {
    if (!mssql() || program.sourceDialect != dialect)
      fail("Transact-SQL cursors require the source cursor semantics");
    const auto &cursor = *q.ext().sqlServerCursor;
    using Action = SqlServerCursorAction;
    using Scope = SqlServerCursorScope;
    using Scroll = SqlServerCursorScroll;
    using Storage = SqlServerCursorStorage;
    using Access = SqlServerCursorAccess;
    using Tail = SqlServerCursorTail;
    const auto variable = [&](std::string_view original, std::uint32_t id) {
      if (id) {
        if (id >= options.localNames.size() || options.localNames[id].name.empty())
          fail("cursor operation has an unresolved local variable");
        parameter("@" + options.localNames[id].name);
      } else {
        parameter(original);
      }
    };
    const auto name = [&] {
      if (cursor.reference == CursorReferenceKind::Global) put("GLOBAL ");
      if (cursor.reference == CursorReferenceKind::Variable) variable(cursor.name, cursor.localSymbol);
      else identifier(cursor.name);
    };
    if (cursor.action == Action::DeclareVariable) {
      put("DECLARE ");
      name();
      put(" CURSOR");
      return;
    }
    if (cursor.action == Action::Declare || cursor.action == Action::Assign) {
      if (!q.source || query(q.source).kind != StatementKind::Select)
        fail("cursor declaration is missing its SELECT");
      put(cursor.action == Action::Declare ? "DECLARE " : "SET ");
      name();
      if (cursor.action == Action::Assign) put(" =");
      if (cursor.insensitive) put(" INSENSITIVE");
      if (cursor.isoScroll) put(" SCROLL");
      put(" CURSOR");
      if (cursor.scope == Scope::Local) put(" LOCAL");
      if (cursor.scope == Scope::Global) put(" GLOBAL");
      if (cursor.scroll == Scroll::ForwardOnly) put(" FORWARD_ONLY");
      if (cursor.scroll == Scroll::Scroll) put(" SCROLL");
      switch (cursor.storage) {
      case Storage::Default: break;
      case Storage::Static: put(" STATIC"); break;
      case Storage::Keyset: put(" KEYSET"); break;
      case Storage::Dynamic: put(" DYNAMIC"); break;
      case Storage::FastForward: put(" FAST_FORWARD"); break;
      }
      switch (cursor.access) {
      case Access::Default: break;
      case Access::ReadOnly: put(" READ_ONLY"); break;
      case Access::ScrollLocks: put(" SCROLL_LOCKS"); break;
      case Access::Optimistic: put(" OPTIMISTIC"); break;
      }
      if (cursor.typeWarning) put(" TYPE_WARNING");
      put(" FOR ");
      statement(q.source);
      if (cursor.tail == Tail::ReadOnly) put(" FOR READ ONLY");
      if (cursor.tail == Tail::Update) {
        put(" FOR UPDATE");
        if (!cursor.updateColumns.empty()) {
          put(" OF ");
          separated(cursor.updateColumns, [&](const auto &column) { this->name(column); });
        }
      }
      return;
    }
    switch (cursor.action) {
    case Action::Open: put("OPEN "); break;
    case Action::Close: put("CLOSE "); break;
    case Action::Deallocate: put("DEALLOCATE "); break;
    case Action::Fetch:
      put("FETCH ");
      if (cursor.fetch) {
        const auto *direction = pgCursorDirectionName(*cursor.fetch);
        if (!direction) fail("invalid cursor fetch direction");
        put(direction);
        if (cursor.offset) put(" " + std::to_string(*cursor.offset));
        if (cursor.offsetVariable) {
          put(" ");
          variable(*cursor.offsetVariable, cursor.offsetSymbol);
        }
        put(" FROM ");
      }
      break;
    default: fail("invalid cursor command");
    }
    name();
    if (!cursor.destinations.empty()) {
      if (cursor.destinationSymbols.size() != cursor.destinations.size())
        fail("invalid cursor destinations");
      put(" INTO ");
      for (std::size_t i = 0; i < cursor.destinations.size(); ++i) {
        if (i) put(", ");
        variable(cursor.destinations[i], cursor.destinationSymbols[i]);
      }
    }
  }

void Printer::returning(const ModelStatement &q) {
    if (q.ext().cockroachReturningNothing) {
      if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachReturningNothing) ||
          program.sourceExtension != targetExtension || !q.returning.empty() || q.ext().outputInto)
        fail("RETURNING NOTHING requires native CockroachDB write output");
      put(" RETURNING NOTHING");
      return;
    }
    if (q.ext().outputInto) {
      if (!mssql()) fail("target cannot preserve OUTPUT INTO");
      const auto &sink=*q.ext().outputInto;
      put(" OUTPUT ");
      projections(q,sink.projections);
      put(" INTO ");
      if (!sink.tableVariable.empty()) {
        if (!sink.table.empty() || sink.tableVariable.size()<2 || sink.tableVariable.front()!='@')
          fail("invalid OUTPUT table variable",DiagnosticCode::InvalidQueryShape);
        parameter(sink.tableVariable);
      } else {
        if (sink.table.empty() || sink.table.size()>3)
          fail("invalid OUTPUT INTO table",DiagnosticCode::InvalidQueryShape);
        name(sink.table);
      }
      if (!sink.columns.empty()) {
        put(" (");
        separated(sink.columns,[&](const auto &column) { identifier(column); });
        put(")");
      }
    }
    if (q.returning.empty())
      return;
    if ((dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) &&
        dialect != program.sourceDialect)
      fail("MariaDB RETURNING requires the original write and result-set semantics");
    if (q.ext().postgresReturning && (!pg() || dialect != program.sourceDialect))
      fail("PostgreSQL RETURNING requires the source row-version output semantics");
    if (q.ext().firebirdReturning && (!firebird() || program.sourceDialect != dialect))
      fail("Firebird RETURNING requires native row-version output semantics");
    put(mssql() ? " OUTPUT " : " RETURNING ");
    if (q.ext().postgresReturning && !q.ext().postgresReturning->aliases.empty()) {
      const auto &aliases = q.ext().postgresReturning->aliases;
      if (aliases.size() > 2 || (aliases.size() == 2 && (aliases[0].version == aliases[1].version || aliases[0].name == aliases[1].name)))
        fail("duplicate PostgreSQL RETURNING row alias", DiagnosticCode::InvalidQueryShape);
      put("WITH (");
      separated(aliases, [&](const auto &alias) {
        put(alias.version == DmlRowVersion::Old ? "OLD AS " : "NEW AS ");
        identifier(alias.name);
      });
      put(") ");
    }
    projections(q, q.returning);
    if (!q.returningInto.empty() && !oracle())
      fail("Oracle RETURNING destinations require native PL/SQL or client bind semantics");
    if (oracle()) {
      if (q.returningInto.empty())
        fail("Oracle RETURNING needs INTO bindings");
      put(q.ext().oracleBulkReturning ? " BULK COLLECT INTO " : " INTO ");
      separated(q.returningInto, [&](auto e) { expr(q, e); });
    }
  }

void Printer::target(const ModelStatement &q, bool withAlias) {
    const auto &t = q.targetReference ? q.targetReference : q.target;
    if (!t)
      fail("statement has no target", DiagnosticCode::InvalidQueryShape);
    if (t->name.empty() && oracle() && program.sourceDialect == dialect && withAlias &&
        q.kind == StatementKind::Update && q.targetTable && q.tables.at(*q.targetTable).query) {
      table(q, *q.targetTable);
      return;
    }
    const bool partitionAfterAlias = dialect == referenceEngineDialect(CoreReferenceEngine::MySql) && q.kind == StatementKind::Delete;
    tableName(*t, partitionAfterAlias, true);
    if (q.kind == StatementKind::Merge) sqlServerTableHints(*t);
    if (withAlias && !t->alias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(t->alias);
    }
    if (partitionAfterAlias) partitionSelection(*t);
    indexHints(*t);
    if (q.kind != StatementKind::Merge) sqlServerTableHints(*t);
  }

void Printer::mySqlFileFormat(const MySqlFileFormat &format) {
    if (format.characterSet) {
      put(" CHARACTER SET ");
      identifier(*format.characterSet);
    }
    bool emittedFields = false, emittedLines = false;
    for (const auto &delimiter : format.delimiters) {
      const auto clause = mySqlFileDelimiterName(delimiter.kind);
      const bool lines = mySqlLineDelimiter(delimiter.kind);
      if (clause.empty() || (!lines && emittedLines))
        fail("invalid MySQL file delimiter order", DiagnosticCode::InvalidQueryShape);
      put(lines && !emittedLines ? " LINES " : !lines && !emittedFields ? " FIELDS " : " ");
      put(clause);
      put(" ");
      literal(delimiter.value);
      emittedLines |= lines;
      emittedFields |= !lines;
    }
  }

void Printer::mySqlVariableDestination(const ModelStatement &q, MySqlIntoPlacement placement) {
    if (!q.ext().mysqlSelectInto) return;
    const auto &into = *q.ext().mysqlSelectInto;
    const auto destination = (q.setOperation || q.ext().mySqlQueryGroup) && into.placement == MySqlIntoPlacement::Projection
        ? MySqlIntoPlacement::Trailing : into.placement;
    if (destination != placement) return;
    put(" INTO ");
    separated(into.targets, [&](const auto &target) {
      if (target.userVariable) {
        if (target.localSymbol || !isCanonicalMySqlUserVariable(target.name))
          fail("invalid MySQL user variable destination", DiagnosticCode::InvalidQueryShape);
        put(target.name);
        return;
      }
      if (!target.localSymbol || target.localSymbol >= options.localNames.size() ||
          options.localNames[target.localSymbol].name.empty())
        fail("unbound MySQL local destination", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[target.localSymbol].name);
    });
  }

void Printer::mySqlLoadData(const ModelStatement &q) {
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || !q.ext().mysqlLoadData)
      fail("LOAD DATA requires native MySQL file and row handling");
    const auto &load = *q.ext().mysqlLoadData;
    put("LOAD DATA");
    if (load.priority == MySqlLoadPriority::Low) put(" LOW_PRIORITY");
    else if (load.priority == MySqlLoadPriority::Concurrent) put(" CONCURRENT");
    if (load.local) put(" LOCAL");
    put(" INFILE ");
    literal(load.filePath);
    if (load.duplicates == MySqlLoadDuplicates::Replace) put(" REPLACE");
    else if (load.duplicates == MySqlLoadDuplicates::Ignore) put(" IGNORE");
    put(" INTO TABLE ");
    target(q, false);
    mySqlFileFormat(load.format);
    if (load.skipRows) {
      put(" IGNORE ");
      put(std::to_string(*load.skipRows));
      put(" ROWS");
    }
    if (load.inputFields) {
      put(" (");
      separated(*load.inputFields, [&](const MySqlLoadField &field) {
        if (field.column && *field.column < q.columns.size() && field.userVariable.empty())
          identifier(q.columns[*field.column]);
        else if (!field.column && isCanonicalMySqlUserVariable(field.userVariable))
          parameter(field.userVariable, true);
        else fail("invalid LOAD DATA input field", DiagnosticCode::InvalidQueryShape);
      });
      put(")");
    }
    if (!q.assignments.empty()) {
      put(" SET ");
      assignments(q, q.assignments);
    }
  }

void Printer::top(const ModelStatement &q) {
    if (dameng() && q.kind == StatementKind::Select && q.limitSyntax == LimitSyntax::Top) {
      put("TOP (");
      expr(q, q.limit, ExpressionRoot::Delimited);
      put(")");
      if (q.limitUnit == RowLimitUnit::Percent) put(" PERCENT");
      if (q.limitWithTies) put(" WITH TIES");
      put(" ");
    } else if (mssql() && q.limit && !q.offset) {
      put("TOP (");
      expr(q, q.limit, ExpressionRoot::Delimited);
      put(")");
      if (q.limitUnit == RowLimitUnit::Percent) put(" PERCENT");
      if (q.limitWithTies) put(" WITH TIES");
      put(" ");
    }
  }

void Printer::mySqlTrailingLocks(const ModelStatement &q, std::size_t outerLocks) {
    const auto count = mySqlRowLockSuffixCount(q);
    if (!count) return;
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
      fail("query tail locks require their native MySQL scope");
    const auto *leaf = &q;
    std::size_t depth = 0;
    while (const auto input = mySqlRowLockInput(*leaf)) {
      tick();
      if (++depth >= options.maxNesting) fail("excessive query nesting for row locks", DiagnosticCode::ResourceLimit);
      leaf = &query(input);
    }
    if (outerLocks > leaf->rowLocks.size() || count > leaf->rowLocks.size() - outerLocks)
      fail("invalid MySQL locking suffix", DiagnosticCode::InvalidQueryShape);
    const auto end = leaf->rowLocks.size() - outerLocks;
    emitRowLocks(leaf->rowLocks, end - count, end);
  }

void Printer::setQuery(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into) {
    const auto &set = *q.setOperation;
    const auto tailLocks = set.mySqlTrailingRowLocks;
    if (set.mySqlSharedCtes && (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None))
      fail("shared MySQL WITH bindings between set operands require native output semantics");
    if (set.recursive && (q.limit || q.offset) && dialect != program.sourceDialect &&
        hasFeatureGrammar(program.sourceProfile(), SqlFeature::BoundedRecursiveUnion))
      fail("recursive CTE LIMIT needs the source engine's bounded recursion semantics");
    const DialectProfile target{dialect, targetExtension};
    if (set.all && !supportsSetAll(target, set.kind))
      fail("target does not support ALL for this set operator");
    auto operand = [&](QueryId id, bool right) {
      const auto &child = query(id);
      const auto skippedLocks = right ? outerLocks + tailLocks : 0;
      const bool prefixLimit = firebird() && child.limitSyntax == LimitSyntax::FirebirdFirstSkip;
      bool grouped = !child.ctes.empty() || !child.orderBy.empty() ||
                     child.rowNumberRange || (!prefixLimit && (child.offset || (child.limit && !mssql()))) ||
                     child.rowLocks.size() > skippedLocks || child.ext().damengReadOnly || child.ext().sqlServerOutput.has_value() ||
                     mySqlRowLockSuffixCount(child) != 0;
      if (child.setOperation) {
        const auto priority = setPriority(child.setOperation->kind),
                   parent = setPriority(set.kind);
        grouped |= right ? priority <= parent : priority < parent;
      }
      if (grouped && sqlite())
        fail("grouped set operand needs an explicit SQLite derived-query "
             "wrapper");
      if (grouped)
        put("(");
      statement(id, skippedLocks, right ? nullptr : into);
      if (grouped)
        put(")");
    };
    operand(set.left, false);
    put(set.kind == SetKind::Union       ? " UNION "
        : set.kind == SetKind::Intersect ? " INTERSECT "
        : ((oracle() && !dameng()) || dialectPrinterTraits(dialect).isOceanBaseEngine) ? " MINUS "
                                         : " EXCEPT ");
    if (set.all)
      put("ALL ");
    operand(set.right, true);
    order(q);
    if (mssql() && q.limit && !q.offset)
      fail("SQL Server set LIMIT/TOP requires an explicit derived-query "
           "wrapper");
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q);
    mySqlTrailingLocks(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
  }

void Printer::rankedDistinctSelection(const ModelStatement &q) {
    const auto &ranking = *q.distinctSelection;
    if ((!oracle() && !mssql() && dialect != referenceEngineDialect(CoreReferenceEngine::MySql)) || !q.from ||
        ranking.partitionKeys.empty() || ranking.orderKeys.empty() || ranking.orderKeys.size() != q.orderBy.size())
      fail("invalid target ranking rewrite for DISTINCT ON", DiagnosticCode::InvalidQueryShape);
    const std::string derived = "nvd_ranked_rows";
    const std::string rank = "nvd_row_rank";
    const auto projectionName = [](std::size_t index) { return "nvd_result_" + std::to_string(index + 1); };
    const auto orderName = [](std::size_t index) { return "nvd_order_" + std::to_string(index + 1); };
    const auto qualifiedColumn = [&](const std::string &column) {
      identifier(derived);
      put(".");
      identifier(column);
    };
    const auto orderBy = [&](const auto &emitKey) {
      put(" ORDER BY ");
      for (std::size_t index = 0; index < q.orderBy.size(); ++index) {
        tick();
        if (index) put(", ");
        const auto &item = q.orderBy[index];
        const bool nullFirst = item.nulls.empty() ? item.descending : item.nulls == "FIRST";
        if (!oracle() && nullFirst == item.descending) {
          put("CASE WHEN ");
          emitKey(index);
          put(nullFirst ? " IS NULL THEN 0 ELSE 1 END, " : " IS NULL THEN 1 ELSE 0 END, ");
        }
        emitKey(index);
        if (item.descending) put(" DESC");
        if (oracle() && !item.nulls.empty()) put(nullFirst ? " NULLS FIRST" : " NULLS LAST");
      }
    };
    put("SELECT ");
    top(q);
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      tick();
      if (index) put(", ");
      const auto &entry = q.projections[index];
      const auto &value = expression(q, entry.expression);
      if (value.kind != ExprKind::Name || value.name.empty())
        fail("invalid DISTINCT ON output binding", DiagnosticCode::InvalidQueryShape);
      qualifiedColumn(projectionName(index));
      put(" AS ");
      identifier(entry.alias.empty() ? value.name.back() : entry.alias);
    }
    put(" FROM (SELECT ");
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      if (index) put(", ");
      expr(q, q.projections[index].expression, ExpressionRoot::Delimited);
      put(" AS ");
      identifier(projectionName(index));
    }
    for (std::size_t index = 0; index < ranking.orderKeys.size(); ++index) {
      put(", ");
      expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited);
      put(" AS ");
      identifier(orderName(index));
    }
    put(", ROW_NUMBER() OVER (PARTITION BY ");
    separated(ranking.partitionKeys, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    orderBy([&](std::size_t index) { expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited); });
    put(") AS ");
    identifier(rank);
    put(" FROM ");
    relation(q, q.from);
    where(q);
    put(") ");
    identifier(derived);
    put(" WHERE ");
    qualifiedColumn(rank);
    put(" = 1");
    orderBy([&](std::size_t index) { qualifiedColumn(orderName(index)); });
    pagination(q);
  }

void Printer::selectAssignment(const ModelStatement &q) {
    if (!q.ext().oracleBulkSelectInto.empty()) {
      if (!oracle() || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
          program.sourceExtension != SqlExtension::None || q.selectInto)
        fail("SELECT BULK COLLECT INTO requires native Oracle PL/SQL");
      put(" BULK COLLECT INTO ");
      separated(q.ext().oracleBulkSelectInto, [&](auto id) { expr(q, id); });
      return;
    }
    if (!q.selectInto) return;
    const auto &assignment = *q.selectInto;
    put(pg() && assignment.mode == SelectIntoMode::ExactlyOne ? " INTO STRICT " : " INTO ");
    auto field = assignment.fields.begin();
    std::size_t index = 0;
    separated(assignment.targets, [&](auto id) {
      if (!id || id >= options.localNames.size() || options.localNames[id].name.empty())
        fail("unbound SELECT INTO target in routine generation", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[id].name);
      if (field != assignment.fields.end() && field->target == index) {
        const bool mariaDbField = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect == dialect &&
                                  field->path.size() == 1;
        const bool firebirdField = firebird() && q.context.firebirdDmlTrigger && field->path.size() == 1;
        if ((!oracle() && !pg() && !mariaDbField && !firebirdField) || field->path.empty())
          fail("invalid SELECT INTO record field for target", DiagnosticCode::InvalidQueryShape);
        for (const auto &member : field->path) {
          put(".");
          identifier(member);
        }
        ++field;
      }
      ++index;
    });
    if (field != assignment.fields.end())
      fail("invalid SELECT INTO field target position", DiagnosticCode::InvalidQueryShape);
  }

void Printer::select(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into) {
    if (q.distinctSelection) {
      rankedDistinctSelection(q);
      return;
    }
    if (q.ext().h2TableCall) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect || q.tables.size() != 1 ||
          !q.tables.front().h2RowFunction || !h2TypedTable(q.tables.front().h2RowFunction->kind))
        fail("H2 CALL TABLE requires native row-source semantics");
      put("CALL ");
      table(q, 0);
      return;
    }
    if (q.setOperation) {
      setQuery(q, outerLocks, into);
      return;
    }
    if (q.ext().mySqlQueryGroup) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
        fail("grouped query tails and WITH scopes require native MySQL output semantics");
      if (q.tables.size() != 1 || !q.tables.front().query || !q.rowLocks.empty())
        fail("invalid parenthesized query input or locking placement", DiagnosticCode::InvalidQueryShape);
      put("(");
      statement(q.tables.front().query, outerLocks + q.ext().mySqlQueryGroup->trailingRowLocks);
      put(")");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      mySqlTrailingLocks(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    if (q.valuesQuery) {
      if (q.rows.empty() || (q.sqlServerValueConstructor && (!mssql() || q.limit || q.offset || !q.orderBy.empty())) ||
          (!q.sqlServerValueConstructor && dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !pg() && !sqlite() && !h2() && !db2() && !trino() && !dialectPrinterTraits(dialect).isDerbyEngine))
        fail("invalid VALUES query or dialect");
      put("VALUES ");
      separated(q.rows, [&](const auto &row) {
        if (dialect == referenceEngineDialect(CoreReferenceEngine::MySql)) put("ROW");
        put("(");
        separated(row, [&](auto cell) { expr(q, cell); });
        put(")");
      });
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      db2ReadOptions(q);
      return;
    }
    if (q.tableQuery != TableQuerySyntax::None) {
      if (q.tables.size() != 1 || q.tables.front().name.empty() ||
          (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !pg() && !h2() && !trino()) ||
          (!pg() && q.tableQuery != TableQuerySyntax::Table))
        fail("invalid TABLE-query relation or dialect");
      put(q.tableQuery == TableQuerySyntax::Only ? "TABLE ONLY " : "TABLE ");
      name(q.tables.front().name);
      if (q.tableQuery == TableQuerySyntax::IncludeDescendants) put(" *");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    put("SELECT ");
    firebirdSelectPrefix(q);
    if (q.distinct) {
      put("DISTINCT ");
      if (!q.distinctOn.empty()) {
        if ((!pg() && !h2()) || program.sourceDialect != dialect)
          fail("DISTINCT ON requires its native row-selection semantics");
        put("ON (");
        separated(q.distinctOn, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
        put(") ");
      }
    }
    if (q.fixedJoinOrder) {
      if (!mysql()) fail("SELECT STRAIGHT_JOIN is unavailable in the target dialect");
      put("STRAIGHT_JOIN ");
    }
    top(q);
    if (!q.projections.empty() || !pg() || q.distinct)
      projections(q, q.projections);
    if (into) {
      put(" INTO ");
      name(into->name);
    }
    mySqlFileOutput(q, MySqlFileOutputPlacement::Projection);
    mySqlVariableDestination(q, MySqlIntoPlacement::Projection);
    if (!firebird()) selectAssignment(q);
    if (q.from) {
      put(" FROM ");
      relation(q, q.from);
    }
    if (q.systemTime) {
      if (!q.from || !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachHistoricalRead) ||
          program.sourceExtension != targetExtension || !q.rowLocks.empty())
        fail("AS OF SYSTEM TIME requires a native CockroachDB read");
      put(" AS OF SYSTEM TIME ");
      expr(q, q.systemTime, ExpressionRoot::Delimited);
    }
    where(q);
    if (q.hierarchy) {
      const auto &tree = *q.hierarchy;
      const auto startWith = [&] {
        if (!tree.startWith) return;
        put(" START WITH ");
        expr(q, tree.startWith, ExpressionRoot::Delimited);
      };
      const bool startFirst = tree.startWithRange.begin < tree.connectByRange.begin;
      if (startFirst) startWith();
      put(tree.noCycle ? " CONNECT BY NOCYCLE " : " CONNECT BY ");
      expr(q, tree.connectBy, ExpressionRoot::Delimited);
      if (!startFirst) startWith();
    }
    exasolSkyline(q);
    if (q.groupQuantifier && (!pg() || program.sourceDialect != dialect || q.groupByAll ||
                              (q.groupBy.empty() && q.groupingSets.empty())))
      fail("explicit grouping-set quantifiers require PostgreSQL 14 or an equivalent target rewrite");
    const auto grouping = q.groupQuantifier ?
        (q.groupQuantifier->value == GroupingQuantifier::All ? " GROUP BY ALL " : " GROUP BY DISTINCT ") :
        " GROUP BY ";
    if (q.groupByAll) {
      if (!oracle() || program.sourceDialect != dialect || !q.groupingSets.empty())
        fail("GROUP BY ALL requires native Oracle semantics or explicit inferred group keys");
      put(" GROUP BY ALL");
    } else if(!q.groupingSets.empty()) {
      if(q.groupingSets.size()>4096)fail("grouping set generation limit exceeded",DiagnosticCode::ResourceLimit);
      if(sqlite())fail("SQLite cannot represent grouping sets");
      if(mysql()) {
        bool rollup=q.groupingSets.size()==q.groupBy.size()+1 && !q.groupBy.empty();
        if(rollup)for(std::size_t i=0;i<q.groupingSets.size();++i)
          rollup &= q.groupingSets[i].size()==q.groupBy.size()-i && std::equal(q.groupingSets[i].begin(),q.groupingSets[i].end(),q.groupBy.begin());
        if(!rollup)fail("target MySQL-family syntax cannot represent these grouping sets without a relational rewrite");
        put(" GROUP BY ");separated(q.groupBy,[&](auto e){expr(q,e);});put(" WITH ROLLUP");
      } else {
        put(grouping);put("GROUPING SETS (");separated(q.groupingSets,[&](const auto &set){tick();put("(");separated(set,[&](auto e){expr(q,e);});put(")");});put(")");
      }
    } else if (!q.groupBy.empty()) {
      put(grouping);
      separated(q.groupBy, [&](auto e) { expr(q, e); });
    }
    if (q.having) {
      put(" HAVING ");
      expr(q, q.having, ExpressionRoot::Delimited);
    }
    namedWindowClause(q);
    if (q.qualify) {
      put(" QUALIFY ");
      expr(q, q.qualify, ExpressionRoot::Delimited);
    }
    order(q);
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
    if (firebird()) selectAssignment(q);
  }

void Printer::db2ReadOptions(const ModelStatement &q) {
    if (!q.ext().db2Read) return;
    const auto &read = *q.ext().db2Read;
    if (read.readOnly) put(" FOR READ ONLY");
    if (read.optimizeForRows) {
      put(" OPTIMIZE FOR ");
      if (!*read.optimizeForRows || *read.optimizeForRows > 2147483647u)
        fail("invalid Db2 optimization row count", DiagnosticCode::InvalidQueryShape);
      put(std::to_string(*read.optimizeForRows));
      put(*read.optimizeForRows == 1 ? " ROW" : " ROWS");
    }
    if (read.isolation) {
      const auto level = db2IsolationName(*read.isolation);
      if (level.empty()) fail("invalid Db2 isolation level", DiagnosticCode::InvalidQueryShape);
      put(" WITH ");
      put(level);
    }
    if (read.keepLocks) {
      const auto mode = db2KeepLocksName(*read.keepLocks);
      if (mode.empty() || (read.isolation != Db2Isolation::RepeatableRead &&
                           read.isolation != Db2Isolation::ReadStability))
        fail("invalid Db2 retained-lock request", DiagnosticCode::InvalidQueryShape);
      put(" USE AND KEEP ");
      put(mode);
      put(" LOCKS");
    }
  }

void Printer::sqlServerOutput(const ModelStatement &q) {
    if (!q.ext().sqlServerOutput) return;
    const auto &output = *q.ext().sqlServerOutput;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server FOR output requires native serialization or cursor semantics");
    put(" FOR ");
    put(sqlServerOutputName(output.mode));
    const auto name = [&](ExprId id) {
      if (!id) return;
      if (q.expressions.at(id).kind != ExprKind::String)
        fail("invalid SQL Server FOR output name", DiagnosticCode::InvalidQueryShape);
      put("(");
      expr(q, id);
      put(")");
    };
    name(output.rowName);
    if (output.root) {
      put(", ROOT");
      name(output.rootName);
    }
    if (output.includeNullValues) put(", INCLUDE_NULL_VALUES");
    if (output.withoutArrayWrapper) put(", WITHOUT_ARRAY_WRAPPER");
    if (output.binaryBase64) put(", BINARY BASE64");
    if (output.typedXml) put(", TYPE");
    if (output.xmlData) put(", XMLDATA");
    if (output.xmlSchema) {
      put(", XMLSCHEMA");
      name(output.schemaNamespace);
    }
    if (output.elements != XmlElementPolicy::None) {
      put(", ELEMENTS");
      if (output.elements == XmlElementPolicy::Absent) put(" ABSENT");
      else if (output.elements == XmlElementPolicy::XsiNil) put(" XSINIL");
    }
  }

void Printer::emitRowLocks(const std::vector<ModelRowLock> &locks, std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i) {
      const auto &lock = locks[i];
      tick();
      const bool extended = lock.wait == RowLockWait::Forever || lock.explicitWait;
      if (extended && (!oracle() ||
          !hasFeatureGrammar({dialect, program.sourceExtension}, SqlFeature::OracleExtendedRowLockWait) ||
          lock.waitSeconds ||
          (lock.explicitWait && lock.wait != RowLockWait::Wait)))
        fail("invalid Oracle extended row locking wait", DiagnosticCode::InvalidQueryShape);
      if (lock.legacyShare) put(" LOCK IN SHARE MODE");
      else {
        put(" FOR ");
        put(rowLockStrengthName(lock.strength));
        if (!lock.targets.empty()) {
          put(" OF ");
          separated(lock.targets, [&](const auto &target) { name(target); });
        }
      }
      if (lock.wait == RowLockWait::NoWait) put(" NOWAIT");
      else if (lock.wait == RowLockWait::SkipLocked) put(" SKIP LOCKED");
      else if (lock.wait == RowLockWait::Forever) put(" WAIT FOREVER");
      else if (lock.explicitWait) {
        const auto &duration = *lock.explicitWait;
        const auto unit = rowLockWaitUnitName(duration.unit);
        if (unit.empty() || duration.interval.empty() ||
            duration.interval.find_first_not_of("0123456789") != std::string::npos ||
            duration.interval.size() > 10 ||
            (duration.interval.size() == 10 && duration.interval > "4294967295"))
          fail("invalid Oracle row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(duration.interval);
        put(" ");
        put(unit);
      } else if (lock.waitSeconds) {
        if (!numeric(*lock.waitSeconds)) fail("invalid row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(*lock.waitSeconds);
      }
    }
  }

void Printer::firebirdSelectPrefix(const ModelStatement &q) {
    if (!firebird() || q.limitSyntax != LimitSyntax::FirebirdFirstSkip) return;
    const auto bound = [&](std::string_view keyword, ExprId id) {
      if (!id) return;
      const auto &value = q.expressions.at(id);
      const bool parenthesize = value.kind != ExprKind::Parameter &&
          (value.kind != ExprKind::Number || value.value.find_first_not_of("0123456789") != std::string::npos);
      put(keyword);
      if (parenthesize) put("(");
      expr(q, id, ExpressionRoot::Delimited);
      if (parenthesize) put(")");
      put(" ");
    };
    bound("FIRST ", q.limit);
    bound("SKIP ", q.offset);
  }

void Printer::pagination(const ModelStatement &q) {
    if (q.rowNumberRange) {
      if (!firebird()) fail("inclusive ROWS TO bounds require Firebird row-number semantics");
      put(" ROWS ");
      expr(q, q.rowNumberRange->first, ExpressionRoot::Delimited);
      put(" TO ");
      expr(q, q.rowNumberRange->last, ExpressionRoot::Delimited);
      return;
    }
    if (dameng() && q.limitSyntax == LimitSyntax::Top) return;
    if (dameng() && (q.limitSyntax == LimitSyntax::LimitOffset || q.limitSyntax == LimitSyntax::CommaLimit)) {
      const auto bound = [&](ExprId id) {
        const auto kind = q.expressions.at(id).kind;
        const bool enclosed = kind != ExprKind::Number && kind != ExprKind::Parameter;
        if (enclosed) put("(");
        expr(q, id, ExpressionRoot::Delimited);
        if (enclosed) put(")");
      };
      put(" LIMIT ");
      bound(q.limit);
      if (q.offset) {
        put(" OFFSET ");
        bound(q.offset);
      }
      return;
    }
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdFirstSkip) return;
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdRows) {
      if (!q.limit || q.offset) fail("invalid Firebird ROWS count", DiagnosticCode::InvalidQueryShape);
      put(" ROWS ");
      expr(q, q.limit, ExpressionRoot::Delimited);
      return;
    }
    if (trino()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
      if (q.limitWithTies) {
        put(" FETCH FIRST ");
        expr(q, q.limit);
        put(" ROWS WITH TIES");
      } else if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
      return;
    }
    if (q.limitWithTies && (pg() || oracle() || h2())) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      put(" FETCH FIRST ");
      expr(q, q.limit);
      put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS WITH TIES" : " ROWS WITH TIES");
      return;
    }
    if (mysql() || pg() || sqlite() || h2()) {
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      } else if (q.offset && sqlite())
        put(" LIMIT -1");
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
    } else if (oracle() || mssql() || db2() || firebird()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      if (q.limit && (oracle() || db2() || firebird() || q.offset)) {
        put((db2() || firebird()) && !q.offset ? " FETCH FIRST " : " FETCH NEXT ");
        expr(q, q.limit);
        put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS ONLY" : " ROWS ONLY");
      }
    }
  }

void Printer::insert(const ModelStatement &q) {
    if (q.ext().firebirdUpsert && (!firebird() || program.sourceDialect != dialect ||
        q.insertSource != InsertSource::Values || q.rows.size() != 1 || !q.conflicts.empty() ||
        q.replaceExisting || q.ext().cockroachUpsert))
      fail("UPDATE OR INSERT requires Firebird matching and write semantics");
    if (q.replaceExisting && ((!mysql() && !dameng()) || !q.conflicts.empty()))
      fail("REPLACE requires native delete/insert and unique-key semantics");
    if (q.ext().cockroachUpsert && (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachUpsert) ||
        program.sourceExtension != targetExtension || q.replaceExisting || !q.conflicts.empty() ||
        q.identityOverride != IdentityOverride::None))
      fail("UPSERT requires native CockroachDB primary-key conflict semantics");
    put(q.ext().firebirdUpsert ? "UPDATE OR INSERT " :
        q.ext().cockroachUpsert ? "UPSERT " : q.replaceExisting ? "REPLACE " : "INSERT ");
    if (q.ext().mySqlDelayed) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect)
        fail("DELAYED requires its original MySQL insert semantics");
      put("DELAYED ");
    }
    for (const auto &modifier : q.modifiers) {
      static const std::unordered_set<std::string> allowed = {
          "IGNORE",     "LOW_PRIORITY", "HIGH_PRIORITY", "OR IGNORE",
          "OR REPLACE", "OR ABORT",     "OR ROLLBACK",   "OR FAIL"};
      if (!allowed.count(modifier))
        fail("unsupported INSERT modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    put("INTO ");
    target(q);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &col) { identifier(col); });
      put(")");
    }
    if (mssql())
      returning(q);
    identityOverride(q.identityOverride, q.insertSource == InsertSource::DefaultValues);
    switch (q.insertSource) {
    case InsertSource::Values:
      writeValues(q);
      break;
    case InsertSource::Query:
      put(" ");
      statement(q.source);
      break;
    case InsertSource::DefaultValues:
      put(" DEFAULT VALUES");
      break;
    case InsertSource::Assignments:
      put(" SET ");
      assignments(q, q.assignments);
      break;
    default:
      fail("INSERT source missing", DiagnosticCode::InvalidQueryShape);
    }
    if (q.ext().firebirdUpsert) {
      if (!q.ext().firebirdUpsert->matching.empty()) {
        put(" MATCHING (");
        separated(q.ext().firebirdUpsert->matching, [&](const auto &column) { identifier(column); });
        put(")");
      }
      order(q);
      pagination(q);
    }
    if ((!sqlite() && q.conflicts.size() > 1) || (sqlite() && !q.conflicts.empty() &&
        (!dialectPrinterTraits(program.sourceDialect).isSqliteEngine || q.insertSource == InsertSource::DefaultValues)))
      fail("UPSERT branches require their native dialect and a supported INSERT source");
    for (std::size_t i = 0; i < q.conflicts.size(); ++i) {
      tick();
      const auto &arm = q.conflicts[i];
      if (arm.targets.empty() && i + 1 != q.conflicts.size())
        fail("only the final SQLite ON CONFLICT clause may omit its target", DiagnosticCode::InvalidQueryShape);
      conflictArm(q, arm);
    }
    if (!mssql())
      returning(q);
  }

void Printer::conflictArm(const ModelStatement &q, const ModelConflict &conflict) {
    if (!conflict.rowAlias.empty()) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || q.replaceExisting ||
          (q.insertSource != InsertSource::Values && q.insertSource != InsertSource::Assignments))
        fail("incoming row aliases require native MySQL VALUES or SET");
      put(" AS ");
      identifier(conflict.rowAlias);
      if (!conflict.columnAliases.empty()) {
        put("(");
        separated(conflict.columnAliases, [&](const auto &col) { identifier(col); });
        put(")");
      }
    }
    if (isDuplicateKeyAction(conflict.action)) {
      const bool openGauss = targetExtension == SqlExtension::OpenGauss && program.sourceExtension == targetExtension;
      if (!mysql() && !openGauss && !(dameng() && program.sourceExtension == targetExtension)) fail("ON DUPLICATE KEY UPDATE requires a compatible native target");
      put(" ON DUPLICATE KEY UPDATE ");
      if (conflict.action == ConflictAction::DuplicateKeyNothing) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE NOTHING requires openGauss");
        put("NOTHING");
      } else assignments(q, conflict.assignments);
      if (conflict.where) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE WHERE requires openGauss");
        put(" WHERE ");
        expr(q, conflict.where);
      }
    } else if (conflict.action != ConflictAction::None) {
      if ((!pg() && !sqlite()) || program.sourceDialect != dialect)
        fail("ON CONFLICT requires the same dialect's uniqueness behavior");
      const auto select = conflict.action == ConflictAction::Select;
      if (select && (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresConflictSelect) ||
                     (conflict.targets.empty() && conflict.constraint.empty()) || q.returning.empty() ||
                     !conflict.assignments.empty()))
        fail("ON CONFLICT DO SELECT needs a native PostgreSQL conflict target and RETURNING");
      if (!select && conflict.selectLock)
        fail("conflict row locking requires DO SELECT", DiagnosticCode::InvalidQueryShape);
      put(" ON CONFLICT");
      if (!conflict.targets.empty()) {
        put(" (");
        separated(conflict.targets, [&](const auto &target) {
          if (target.parenthesized) put("(");
          expr(q, target.expression, target.parenthesized ? ExpressionRoot::Delimited : ExpressionRoot::Default);
          if (target.parenthesized) put(")");
          if (!target.collation.empty()) {
            put(" COLLATE ");
            put(collationName(target.collation));
          }
          if (!target.operatorClass.empty()) {
            if (!pg()) fail("operator classes require a native PostgreSQL conflict target");
            put(" ");
            name(target.operatorClass);
            if (!target.operatorClassOptions.empty())
              postgresIndexOptions(target.operatorClassOptions, false);
          }
          if (target.sort == ConflictSort::Ascending) put(" ASC");
          else if (target.sort == ConflictSort::Descending) put(" DESC");
        });
        put(")");
      } else if (!conflict.constraint.empty()) {
        put(" ON CONSTRAINT ");
        identifier(conflict.constraint);
      }
      if (conflict.targetWhere) {
        put(" WHERE ");
        expr(q, conflict.targetWhere);
      }
      if (conflict.action == ConflictAction::Nothing)
        put(" DO NOTHING");
      else {
        if (select) {
          put(" DO SELECT");
          if (conflict.selectLock) {
            put(" FOR ");
            put(rowLockStrengthName(*conflict.selectLock));
          }
        } else {
          put(" DO UPDATE SET ");
          assignments(q, conflict.assignments);
        }
        if (conflict.where) {
          put(" WHERE ");
          expr(q, conflict.where);
        }
      }
    }
  }

void Printer::update(const ModelStatement &q) {
    put("UPDATE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "HIGH_PRIORITY" && modifier != "IGNORE" &&
          modifier.rfind("OR ", 0) != 0)
        fail("unsupported UPDATE modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    if (mysql())
      relation(q, q.sourceFrom);
    else
      target(q, !mssql());
    db2BusinessPortion(q, q.ext().db2BusinessPortion);
    put(" SET ");
    assignments(q, q.assignments);
    if (mssql())
      returning(q);
    if (!mysql() && q.sourceFrom) {
      put(" FROM ");
      relation(q, q.sourceFrom);
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }

void Printer::deleteStatement(const ModelStatement &q) {
    const auto &deletionTarget=q.targetReference?q.targetReference:q.target;
    if (dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::MariaDb) &&
        q.deleteTargets.empty() && deletionTarget && !deletionTarget->alias.empty())
      fail("MariaDB single-table DELETE aliases require a version-aware source");
    if (!mysql() && !q.modifiers.empty()) fail("DELETE modifiers require a MySQL-family target");
    put("DELETE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "HIGH_PRIORITY" && modifier != "QUICK" &&
          modifier != "IGNORE")
        fail("unsupported DELETE modifier");
    }
    const std::vector<std::string_view> modifierOrder=dialectPrinterTraits(dialect).isOceanBaseEngine?
        std::vector<std::string_view>{"IGNORE","LOW_PRIORITY","QUICK"}:
        std::vector<std::string_view>{"LOW_PRIORITY","HIGH_PRIORITY","QUICK","IGNORE"};
    for (const auto modifier:modifierOrder)
      if (std::find(q.modifiers.begin(),q.modifiers.end(),modifier)!=q.modifiers.end()) {
        put(modifier);
        put(" ");
      }
    top(q);
    if (mysql() && !q.deleteTargets.empty()) {
      separated(q.deleteTargets, [&](const auto &n) { name(n); });
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else if (mssql() && q.sourceFrom) {
      target(q, false);
      returning(q);
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else {
      put("FROM ");
      target(q);
      db2BusinessPortion(q, q.ext().db2BusinessPortion);
      if (mssql())
        returning(q);
      if (q.sourceFrom) {
        put(oracle() ? " FROM " : " USING ");
        relation(q, q.sourceFrom);
      }
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }

void Printer::h2KeyedMerge(const ModelStatement &q) {
    put("MERGE INTO ");
    target(q, false);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (!q.ext().h2MergeKeys->empty()) {
      put(" KEY (");
      separated(*q.ext().h2MergeKeys, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (q.insertSource == InsertSource::Values)
      writeValues(q);
    else if (q.insertSource == InsertSource::Query) {
      put(" ");
      statement(q.source);
    } else {
      fail("H2 MERGE requires VALUES or a source query", DiagnosticCode::InvalidQueryShape);
    }
  }

void Printer::sqlServerStatisticsOptions(const std::vector<SqlServerStatisticsOption> &options) {
    if (options.empty()) return;
    put(" WITH ");
    separated(options, [&](const auto &option) {
      put(sqlServerStatisticsOptionName(option.kind));
      if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
        put(" " + std::to_string(sample->size));
        put(sample->percent ? " PERCENT" : " ROWS");
      } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
        put(" ON PARTITIONS (");
        separated(*partitions, [&](const auto &partition) {
          put(std::to_string(partition.first));
          if (partition.second) put(" TO " + std::to_string(*partition.second));
        });
        put(")");
      } else if (const auto *value = std::get_if<bool>(&option.value)) {
        put(*value ? " = ON" : " = OFF");
      } else if (const auto *value = std::get_if<std::uint64_t>(&option.value)) {
        put(" = " + std::to_string(*value));
      }
    });
  }

void Printer::oracleErrorLogging(const ModelStatement &q) {
    if (!q.ext().oracleErrorLogging) return;
    const auto &log = *q.ext().oracleErrorLogging;
    if (!oracle() || targetExtension != SqlExtension::None || program.sourceDialect != dialect ||
        program.sourceExtension != targetExtension)
      fail("LOG ERRORS requires native Oracle error logging semantics");
    if (log.table.size() > 2 || (log.rejectLimit && log.unlimited) || (log.tag && log.tag >= q.expressions.size()))
      fail("invalid Oracle LOG ERRORS model", DiagnosticCode::InvalidQueryShape);
    put(" LOG ERRORS");
    if (!log.table.empty()) {
      put(" INTO ");
      name(log.table);
    }
    if (log.tag) {
      put(" (");
      expr(q, log.tag, ExpressionRoot::Delimited);
      put(")");
    }
    if (log.unlimited) put(" REJECT LIMIT UNLIMITED");
    else if (log.rejectLimit) put(" REJECT LIMIT " + std::to_string(*log.rejectLimit));
  }

void Printer::merge(const ModelStatement &q) {
    if ((dialectPrinterTraits(dialect).isDerbyEngine || dialectPrinterTraits(program.sourceDialect).isDerbyEngine) && dialect != program.sourceDialect)
      fail("Derby MERGE requires native branch binding and generated column semantics");
    if ((db2() || dialectPrinterTraits(program.sourceDialect).isDb2Engine) && dialect != program.sourceDialect)
      fail("Db2 MERGE requires native row matching and update semantics");
    if (q.ext().db2MergeElseIgnore && !db2())
      fail("ELSE IGNORE is specific to Db2 LUW MERGE");
    if ((h2() || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::H2)) && dialect != program.sourceDialect)
      fail("H2 MERGE requires native row matching and update semantics");
    if (q.ext().h2MergeKeys) {
      if (!h2()) fail("KEY-based MERGE requires H2");
      h2KeyedMerge(q);
      return;
    }
    const bool oracleReturning = hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OracleMergeReturning) &&
        program.sourceDialect == dialect && program.sourceExtension == targetExtension;
    if ((!mssql() && q.ext().outputInto) || (!mssql() && !pg() && !oracleReturning && !q.returning.empty()) ||
        (!oracleReturning && !q.returningInto.empty()))
      fail("MERGE output clauses are not covered");
    if (mysql() || sqlite())
      fail("MERGE is unavailable in target dialect");
    if (!q.mergeOn || !q.sourceFrom || q.mergeClauses.empty())
      fail("incomplete MERGE model", DiagnosticCode::InvalidQueryShape);
    put("MERGE ");
    top(q);
    put("INTO ");
    target(q);
    put(" USING ");
    relation(q, q.sourceFrom);
    put(" ON ");
    if (oracle())
      put("(");
    expr(q, q.mergeOn);
    if (oracle())
      put(")");
    for (const auto &clause : q.mergeClauses) {
      put(" WHEN ");
      if (clause.match == MergeMatch::Matched)
        put("MATCHED");
      else if (clause.match == MergeMatch::NotMatchedTarget)
        put("NOT MATCHED");
      else {
        if (!mssql() && !(pg() && program.sourceDialect == dialect))
          fail("NOT MATCHED BY SOURCE is unavailable in target baseline");
        put("NOT MATCHED BY SOURCE");
      }
      if (!oracle() && clause.condition) {
        put(" AND ");
        expr(q, clause.condition);
      }
      put(" THEN ");
      if (clause.db2Signal && clause.action != MergeAction::Signal)
        fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
      switch (clause.action) {
      case MergeAction::Update:
        put("UPDATE SET ");
        assignments(q, clause.assignments);
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Delete:
        if (oracle())
          fail("Oracle MERGE DELETE must follow UPDATE");
        put("DELETE");
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Nothing:
        if (dialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("DO NOTHING is PostgreSQL-specific");
        put("DO NOTHING");
        break;
      case MergeAction::Signal:
        if (!db2() || !clause.db2Signal || !validDb2MergeSqlState(clause.db2Signal->sqlState))
          fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
        put("SIGNAL SQLSTATE ");
        literal(clause.db2Signal->sqlState);
        if (clause.db2Signal->message) {
          put(" SET MESSAGE_TEXT = ");
          expr(q, clause.db2Signal->message, ExpressionRoot::Delimited);
        }
        break;
      case MergeAction::Insert:
        put("INSERT");
        if (!clause.columns.empty()) {
          put(" (");
          separated(clause.columns,
                    [&](const auto &column) { identifier(column); });
          put(")");
        }
        identityOverride(clause.identityOverride, clause.defaultValues);
        if (clause.defaultValues) {
          if (oracle() || db2())
            fail("this MERGE dialect requires an explicit VALUES list");
          put(" DEFAULT VALUES");
        } else {
          put(" VALUES (");
          separated(clause.values, [&](auto id) { expr(q, id); });
          put(")");
        }
        break;
      }
      if (oracle() && clause.condition) {
        put(" WHERE ");
        expr(q, clause.condition);
      }
      if (clause.deleteWhere) {
        if (!oracle() || clause.action != MergeAction::Update)
          fail("post-update DELETE predicate is Oracle-specific");
        put(" DELETE WHERE ");
        expr(q, clause.deleteWhere);
      }
    }
    if (q.ext().db2MergeElseIgnore) put(" ELSE IGNORE");
    writeIsolation(q);
    oracleErrorLogging(q);
    if (mssql() || pg() || oracleReturning) returning(q);
  }

auto Printer::dorisCastProjection(const ModelStatement &q) -> bool {
    if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
        q.kind != StatementKind::Select || q.projections.empty() || !q.tables.empty() ||
        q.from || q.source || !q.ctes.empty() || q.selectInto || q.ext().mysqlSelectInto ||
        q.where || q.prewhere || q.having || q.qualify || q.setOperation || q.valuesQuery ||
        q.distinct || q.distinctSelection || q.fixedJoinOrder || !q.modifiers.empty() ||
        !q.groupBy.empty() || !q.groupingSets.empty() || !q.orderBy.empty() ||
        !q.namedWindows.empty() || q.limit || q.offset || !q.rowLocks.empty() ||
        q.ext().mySqlQueryGroup || q.tableQuery != TableQuerySyntax::None)
      return false;
    for (const auto &field : q.projections) {
      tick();
      const auto &root = expression(q, field.expression);
      if (root.kind != ExprKind::Cast && root.kind != ExprKind::Convert) return false;
    }
    for (std::size_t i = 1; i < q.expressions.size(); ++i) {
      tick();
      const auto &e = q.expressions[i];
      if (e.query || e.extraOrEmpty().window || e.distinct || e.extraOrEmpty().withinGroup || e.extraOrEmpty().aggregateInputOrder) return false;
      switch (e.kind) {
      case ExprKind::Number: case ExprKind::Null: case ExprKind::Boolean:
      case ExprKind::String: case ExprKind::Parameter: case ExprKind::ArrayConstructor:
        break;
      case ExprKind::Unary:
        if (e.value != "+" && e.value != "-") return false;
        break;
      case ExprKind::Subscript:
        if (e.value == ".") return false;
        break;
      case ExprKind::Call: {
        if (e.routineResolved || e.name.size() != 1) return false;
        const auto op = builtinOperator(program.sourceProfile(q), e.name, e.nameQuoted, e.argumentCount());
        if (!op || !isDorisGrammar(op->nativeProfile) || !detail::dorisCollectionFunction(op->name) ||
            e.argumentCount() < op->minArguments || e.argumentCount() > op->maxArguments) return false;
        break;
      }
      case ExprKind::Cast: case ExprKind::Convert:
        if (!e.castType || (e.kind == ExprKind::Convert && e.value != "TRY_CAST")) return false;
        if (!e.castType->structured && (e.castType->name.size() != 1 ||
            (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front()) ||
            !detail::dorisSignatureType(asciiUpper(e.castType->name.front())))) return false;
        break;
      default: return false;
      }
    }
    return true;
  }

} // namespace quesail::sql::compiler::printer_detail
