#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include <cstdint>
namespace quesail::sql::compiler::printer_detail {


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


} // namespace quesail::sql::compiler::printer_detail
