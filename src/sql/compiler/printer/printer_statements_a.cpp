#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/dialect_render_spec.hpp"
#include <cstdint>
namespace quesail::sql::compiler::printer_detail {

auto Printer::printStatementControl(const ModelStatement &q, QueryId id, std::size_t outerLocks, const ModelDdl *into) -> StmtDispatch {
  (void)id; (void)outerLocks; (void)into;
  switch (q.kind) {
    case StatementKind::TiDbRecovery: {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect || !q.ext().tiDbRecovery)
        fail("recovery requires the original TiDB DDL history semantics");
      using Action = TiDbRecoveryAction;
      const auto &command = *q.ext().tiDbRecovery;
      const bool byJob = command.action == Action::RecoverJob;
      const bool recover = byJob || command.action == Action::RecoverTable;
      if ((byJob && (!command.job || !command.historicalName.empty())) ||
          (!recover && command.job) || (recover && command.newName) ||
          (command.job && *command.job > static_cast<std::uint64_t>(INT64_MAX)))
        fail("invalid TiDB recovery command arguments", DiagnosticCode::InvalidQueryShape);
      put(tiDbRecoveryName(command.action));
      if (command.action != Action::RecoverJob) {
        if (command.historicalName.empty() || command.historicalName.size() >
            (command.action == Action::FlashbackDatabase ? 1u : 2u))
          fail("invalid historical recovery name", DiagnosticCode::InvalidQueryShape);
        put(" ");
        name(command.historicalName);
      }
      if (command.job) put(" " + std::to_string(*command.job));
      if (command.newName) {
        put(" TO ");
        identifier(*command.newName);
      }
      break;
    }
    case StatementKind::TiDbIndexAdvisor: {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect || !q.ext().tiDbIndexAdvisor)
        fail("the index advisor requires native TiDB workload and settings semantics");
      const auto &command = *q.ext().tiDbIndexAdvisor;
      const auto action = tiDbAdvisorActionName(command.action);
      if (action.empty() || (command.action != TiDbAdvisorAction::Run && command.queryText) ||
          (command.action == TiDbAdvisorAction::Show && !command.options.empty()) ||
          (command.action == TiDbAdvisorAction::Set && command.options.empty()))
        fail("invalid TiDB index advisor action or arguments", DiagnosticCode::InvalidQueryShape);
      put("RECOMMEND INDEX ");
      put(action);
      if (command.queryText) {
        const auto &text = expression(q, command.queryText);
        if (text.kind != ExprKind::String)
          fail("TiDB index advisor FOR expects quoted SQL text", DiagnosticCode::InvalidQueryShape);
        put(" FOR ");
        literal(text.value);
      }
      if (!command.options.empty()) put(command.action == TiDbAdvisorAction::Run ? " WITH " : " ");
      bool comma = false;
      for (const auto &option : command.options) {
        const auto name = tiDbAdvisorOptionName(option.kind);
        if (name.empty() || (option.kind == TiDbAdvisorOptionKind::Timeout) != std::holds_alternative<std::string>(option.value))
          fail("invalid TiDB index advisor option", DiagnosticCode::InvalidQueryShape);
        if (comma) put(", ");
        comma = true;
        put(name);
        put(" = ");
        if (const auto *duration = std::get_if<std::string>(&option.value))
          literal(*duration);
        else
          put(std::to_string(std::get<std::uint64_t>(option.value)));
      }
      break;
    }
    case StatementKind::Explain: {
      if (q.ext().db2Explain) {
        const auto &explain = *q.ext().db2Explain;
        if (!db2() || program.sourceDialect != dialect || !q.source || !db2ExplainStatementKind(query(q.source).kind))
          fail("Db2 EXPLAIN requires its native planner and a supported SQL statement");
        put("EXPLAIN ");
        switch (explain.plan) {
        case Db2ExplainPlan::Selection: put("PLAN SELECTION"); break;
        case Db2ExplainPlan::All: put("ALL"); break;
        case Db2ExplainPlan::Plan: put("PLAN"); break;
        }
        switch (explain.snapshot) {
        case Db2ExplainSnapshot::None: break;
        case Db2ExplainSnapshot::Include: put(" WITH SNAPSHOT"); break;
        case Db2ExplainSnapshot::Only: put(" FOR SNAPSHOT"); break;
        }
        if (explain.reoptOnce) put(" WITH REOPT ONCE");
        if (explain.queryNumber) {
          if (!*explain.queryNumber || *explain.queryNumber > 2147483647u)
            fail("invalid Db2 EXPLAIN query number", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYNO = " + std::to_string(*explain.queryNumber));
        }
        if (explain.queryTag) {
          if (explain.queryTag->size() > 20 || explain.queryTag->find('\0') != std::string::npos)
            fail("invalid Db2 EXPLAIN query tag", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYTAG = ");
          literal(*explain.queryTag);
        }
        put(" FOR ");
        statement(q.source);
        break;
      }
      if (q.ext().trinoExplain) {
        if (!trino() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Trino) || !q.source)
          fail("Trino EXPLAIN requires the native planner and a source statement");
        const auto &explain = *q.ext().trinoExplain;
        if (const auto error = trinoExplainError(explain, targetExtension); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.verbose) put("VERBOSE ");
        if (!explain.options.empty()) {
          put("(");
          separated(explain.options, [&](const TrinoExplainOption &option) {
            const auto name = trinoExplainOptionName(option.value);
            if (name.empty()) fail("invalid Trino EXPLAIN option", DiagnosticCode::InvalidQueryShape);
            put(std::holds_alternative<TrinoExplainType>(option.value) ? "TYPE " : "FORMAT ");
            put(name);
          });
          put(") ");
        }
        statement(q.source);
        break;
      }
      if (q.ext().damengExplain) {
        const auto &command = *q.ext().damengExplain;
        if (targetExtension != SqlExtension::Dameng || program.sourceExtension != targetExtension || !q.source ||
            (command.planName && !command.structured) ||
            (command.structured && query(q.source).kind == StatementKind::Merge))
          fail("Dameng EXPLAIN requires its native execution-plan form");
        put("EXPLAIN ");
        if (command.planName) {
          put("AS ");
          identifier(*command.planName);
          put(" ");
        }
        if (command.structured) put("FOR ");
        statement(q.source);
        break;
      }
      if (q.ext().oceanBaseExplain) {
        if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseExplainNative) || !q.source)
          fail("OceanBase EXPLAIN requires the source tenant mode");
        const auto &command = *q.ext().oceanBaseExplain;
        put("EXPLAIN ");
        if (!command.into.empty()) {
          if (command.into.size() > 2) fail("invalid OceanBase EXPLAIN destination");
          put("INTO ");
          name(command.into);
          put(" ");
        }
        if (command.statementId) {
          put("SET STATEMENT_ID = ");
          literal(*command.statementId);
          put(" ");
        }
        const auto mode = oceanBaseExplainModeName(command.mode);
        if (!mode.empty()) { put(mode); put(" "); }
        const auto pretty = oceanBaseExplainPrettyName(command.pretty);
        if (!pretty.empty()) { put(pretty); put(" "); }
        statement(q.source);
        break;
      }
      if (q.ext().cockroachExplain) {
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachExplain) ||
            program.sourceExtension != targetExtension || !q.source)
          fail("CockroachDB EXPLAIN requires the original product profile and a source statement");
        const auto &explain = *q.ext().cockroachExplain;
        if (const auto error = cockroachExplainError(explain); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        auto options = cockroachExplainFlagNames(explain);
        if (const auto mode = cockroachExplainModeName(explain.mode); !mode.empty())
          options.insert(options.begin(), mode);
        if (!options.empty()) {
          put("(");
          separated(options, [&](std::string_view option) { put(option); });
          put(") ");
        }
        if (explain.mode == CockroachExplainMode::Fingerprint) {
          if (!explain.fingerprintSource || explain.fingerprintSource->empty())
            fail("EXPLAIN (FINGERPRINT) requires the original statement text", DiagnosticCode::InvalidQueryShape);
          put(*explain.fingerprintSource);
        } else {
          statement(q.source);
        }
        break;
      }
      if (q.ext().mysqlExplain && q.ext().mysqlExplain->olap) {
        const auto &command = *q.ext().mysqlExplain;
        const auto &plan = *command.olap;
        const auto *option = detail::olapExplainOption(plan.mode);
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
            !isOlapExtension(targetExtension) || program.sourceExtension != targetExtension)
          fail("执行计划必须使用源数据库的方言");
        if (command.format || command.intoVariable || command.schema || command.connection ||
            command.analyze != (plan.mode == OlapExplainMode::Analyze) ||
            (plan.mode != OlapExplainMode::Default && (!option || !option->available(targetExtension))) ||
            (plan.process && (!option || !option->acceptsProcess(targetExtension))) || !q.source ||
            query(q.source).replaceExisting || !detail::olapExplainSource(plan.mode, query(q.source).kind))
          fail("无效的执行计划模式或目标语句", DiagnosticCode::InvalidQueryShape);
        put("EXPLAIN ");
        if (option) {
          put(option->word);
          put(" ");
          if (option->requiresPlan(targetExtension)) put("PLAN ");
          if (plan.process) put("PROCESS ");
        }
        statement(q.source);
        break;
      }
      if (q.ext().mysqlExplain) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
            program.sourceExtension != SqlExtension::None)
          fail("MySQL EXPLAIN requires the source MySQL plan semantics");
        const auto &explain = *q.ext().mysqlExplain;
        const auto kind = q.source ? query(q.source).kind : StatementKind::Explain;
        if ((explain.connection && (q.source || explain.analyze || explain.schema || explain.intoVariable)) ||
            (!explain.connection && kind != StatementKind::Select && kind != StatementKind::Insert &&
             kind != StatementKind::Update && kind != StatementKind::Delete) ||
            (explain.analyze && explain.format == MySqlExplainFormat::Traditional) ||
            (explain.intoVariable && (explain.analyze || explain.format != MySqlExplainFormat::Json ||
             explain.intoVariable->size() < 2 || explain.intoVariable->front() != '@' || (*explain.intoVariable)[1] == '@')))
          fail("invalid MySQL EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = mySqlExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid MySQL EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          put(format);
          put(" ");
        }
        if (explain.intoVariable) {
          put("INTO ");
          parameter(*explain.intoVariable, true);
          put(" ");
        }
        if (explain.schema) {
          put("FOR SCHEMA ");
          identifier(*explain.schema);
          put(" ");
        }
        if (explain.connection)
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        else
          statement(q.source);
        break;
      }
      if (q.ext().tiDbExplain) {
        if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect)
          fail("TiDB EXPLAIN requires the native plan semantics");
        const auto &explain = *q.ext().tiDbExplain;
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = tiDbExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid TiDB EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          literal(std::string(format));
          put(" ");
        }
        if (explain.connection) {
          if (explain.analyze || q.source)
            fail("invalid TiDB EXPLAIN FOR CONNECTION shape", DiagnosticCode::InvalidQueryShape);
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        } else {
          if (!q.source) fail("TiDB EXPLAIN requires a query", DiagnosticCode::InvalidQueryShape);
          statement(q.source);
        }
        break;
      }
      if (q.ext().h2Explain) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect || !q.source)
          fail("H2 EXPLAIN requires the original dialect and explained statement");
        using Kind = StatementKind;
        const auto kind = query(q.source).kind;
        if (kind != Kind::Select && kind != Kind::Insert && kind != Kind::Update &&
            kind != Kind::Delete && kind != Kind::Merge)
          fail("invalid H2 EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put("EXPLAIN ");
        if (*q.ext().h2Explain == H2ExplainMode::PlanFor) put("PLAN FOR ");
        if (*q.ext().h2Explain == H2ExplainMode::Analyze) put("ANALYZE ");
        statement(q.source);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !q.ext().postgresExplain || !q.source || query(q.source).kind == StatementKind::Explain)
        fail("EXPLAIN requires the source product's query and option semantics");
      put("EXPLAIN ");
      if (!q.ext().postgresExplain->options.empty()) {
        put("(");
        separated(q.ext().postgresExplain->options, [&](const auto &option) {
          using Kind = PgExplainOptionKind;
          const auto key = pgExplainOptionName(option.kind);
          if (key.empty()) fail("invalid EXPLAIN option");
          put(std::string(key) + " ");
          if (const auto *value = std::get_if<PgExplainFormat>(&option.value);
              value && option.kind == Kind::Format && !pgExplainFormatName(*value).empty()) {
            put(std::string(pgExplainFormatName(*value)));
          } else if (const auto *serialization = std::get_if<PgExplainSerialize>(&option.value);
                     serialization && option.kind == Kind::Serialize &&
                     !pgExplainSerializeName(*serialization).empty()) {
            put(std::string(pgExplainSerializeName(*serialization)));
          } else if (const auto *enabled = std::get_if<bool>(&option.value);
                     enabled && option.kind != Kind::Serialize && option.kind != Kind::Format) {
            put(*enabled ? "ON" : "OFF");
          } else {
            fail("EXPLAIN option value does not match its declared type", DiagnosticCode::InvalidQueryShape);
          }
        });
        put(") ");
      }
      if (q.ext().postgresExplain->sourceForIdentifiers)
        put(*q.ext().postgresExplain->sourceForIdentifiers);
      else
        statement(q.source);
      break;
    }
    case StatementKind::Cursor: {
      if (q.ext().sqlServerCursor) {
        sqlServerCursor(q);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || !q.ext().postgresCursor)
        fail("cursor controls require the source PostgreSQL session semantics");
      const auto &cursor = *q.ext().postgresCursor;
      switch (cursor.action) {
      case PgCursorAction::Declare:
        if (!q.source || query(q.source).kind != StatementKind::Select || cursor.name.empty())
          fail("DECLARE CURSOR requires a name and query");
        put("DECLARE ");
        identifier(cursor.name);
        if (cursor.binary) put(" BINARY");
        if (cursor.sensitivity != PgCursorSensitivity::Default)
          put(cursor.sensitivity == PgCursorSensitivity::Asensitive ? " ASENSITIVE" : " INSENSITIVE");
        if (cursor.scroll != PgCursorScroll::Default)
          put(cursor.scroll == PgCursorScroll::Yes ? " SCROLL" : " NO SCROLL");
        put(" CURSOR");
        if (cursor.hold) put(*cursor.hold ? " WITH HOLD" : " WITHOUT HOLD");
        put(" FOR ");
        statement(q.source);
        break;
      case PgCursorAction::Fetch:
      case PgCursorAction::Move: {
        const auto *direction = pgCursorDirectionName(cursor.direction);
        if (cursor.name.empty() || !direction)
          fail("FETCH or MOVE requires a cursor and a valid direction");
        put(cursor.action == PgCursorAction::Fetch ? "FETCH " : "MOVE ");
        put(direction);
        if (cursor.count) put(" " + std::to_string(*cursor.count));
        if (cursor.all) put(" ALL");
        put(" FROM ");
        identifier(cursor.name);
        break;
      }
      case PgCursorAction::Close:
        put("CLOSE ");
        if (cursor.all) put("ALL");
        else identifier(cursor.name);
        break;
      }
      break;
    }
    case StatementKind::MultiInsert: {
      if (!oracle() || program.sourceDialect != dialect || !q.ext().oracleMultiInsert ||
          q.ext().oracleMultiInsert->branches.empty() || !q.source ||
          query(q.source).kind != StatementKind::Select)
        fail("multi-table INSERT requires Oracle row routing semantics");
      const auto &insert = *q.ext().oracleMultiInsert;
      put(insert.first ? "INSERT FIRST" : "INSERT ALL");
      for (const auto &branch : insert.branches) {
        if (branch.condition) {
          put(" WHEN ");
          expr(q, branch.condition);
          put(" THEN");
        } else if (branch.fallback) {
          put(" ELSE");
        }
        for (const auto &destination : branch.targets) {
          put(" INTO ");
          name(destination.table);
          if (!destination.columns.empty()) {
            put(" (");
            separated(destination.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
          if (!destination.values.empty()) {
            put(" VALUES (");
            separated(destination.values, [&](auto value) { expr(q, value, ExpressionRoot::Delimited); });
            put(")");
          }
        }
      }
      put(" ");
      statement(q.source);
      break;
    }
    case StatementKind::Db2SetIsolation: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetIsolation)
        fail("Db2 SET CURRENT ISOLATION requires the native session semantics");
      const auto level = q.ext().db2SetIsolation->level;
      const auto value = level ? db2IsolationName(*level) : std::string_view("RESET");
      if (value.empty()) fail("invalid Db2 session isolation level", DiagnosticCode::InvalidQueryShape);
      put("SET CURRENT ISOLATION = ");
      put(value);
      break;
    }
    case StatementKind::Db2SetLockTimeout: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetLockTimeout)
        fail("Db2 SET CURRENT LOCK TIMEOUT requires native session semantics");
      const auto &setting = *q.ext().db2SetLockTimeout;
      put("SET CURRENT LOCK TIMEOUT = ");
      if (!setting.hostVariable.empty()) {
        if (setting.seconds || !db2SchemaHostVariable(setting.hostVariable))
          fail("invalid Db2 timeout host variable", DiagnosticCode::InvalidQueryShape);
        put(setting.hostVariable);
      } else if (!setting.seconds) {
        put("NULL");
      } else if (*setting.seconds == -1) {
        put("WAIT");
      } else if (*setting.seconds == 0) {
        put("NOT WAIT");
      } else {
        if (*setting.seconds < 1 || *setting.seconds > 32767)
          fail("invalid Db2 lock timeout", DiagnosticCode::InvalidQueryShape);
        put("WAIT " + std::to_string(*setting.seconds));
      }
      break;
    }
    case StatementKind::FirebirdSession: {
      if (!firebird() || program.sourceDialect != dialect || !q.ext().firebirdSession)
        fail("Firebird session management requires native session semantics");
      const auto &action = q.ext().firebirdSession->action;
      if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action)) {
        const auto mode = firebirdDecFloatRoundingName(*rounding);
        if (mode.empty()) fail("invalid Firebird DECFLOAT rounding mode", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT ROUND ");
        put(mode);
      } else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action)) {
        if (traps->mask & ~allFirebirdDecFloatTraps)
          fail("invalid Firebird DECFLOAT trap mask", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT TRAPS TO");
        const char *separator = " ";
        for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i) {
          if (!(traps->mask & firebirdDecFloatTrapBit(i))) continue;
          put(separator);
          put(firebirdDecFloatTrapNames[i]);
          separator = ", ";
        }
      } else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action)) {
        put("SET TIME ZONE ");
        if (zone->zone) {
          if (!firebirdTimeZoneError(*zone->zone).empty())
            fail("invalid Firebird session time zone", DiagnosticCode::InvalidQueryShape);
          firebirdLiteralPrefix(zone->charset);
          if (zone->binary) {
            put("X'");
            put(encodeHexOctets(*zone->zone));
            put("'");
          } else {
            literal(*zone->zone);
          }
        } else {
          put("LOCAL");
        }
      } else {
        put("ALTER SESSION RESET");
      }
      break;
    }
    case StatementKind::Db2SetPath: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetPath || q.ext().db2SetPath->terms.empty())
        fail("Db2 SET PATH requires the native routine search path");
      put("SET PATH = ");
      separated(q.ext().db2SetPath->terms, [&](const auto &term) {
        switch (term.kind) {
        case Db2PathTermKind::Identifier: identifier(term.value); break;
        case Db2PathTermKind::String: literal(term.value); break;
        case Db2PathTermKind::HostVariable:
          if (!db2SchemaHostVariable(term.value)) fail("invalid Db2 path host variable");
          put(term.value);
          break;
        case Db2PathTermKind::SystemPath: put("SYSTEM PATH"); break;
        case Db2PathTermKind::CurrentPath: put("CURRENT PATH"); break;
        case Db2PathTermKind::PackagePath: put("CURRENT PACKAGE PATH"); break;
        case Db2PathTermKind::User: put("USER"); break;
        }
      });
      break;
    }
    case StatementKind::H2SetMode: {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || !q.ext().h2SetMode || h2ModeName(q.ext().h2SetMode->extension).empty())
        fail("H2 SET MODE requires a supported native compatibility mode");
      put("SET MODE ");
      put(h2ModeName(q.ext().h2SetMode->extension));
      break;
    }
    case StatementKind::InformixDatabaseSession:
      fail("Informix database session commands require native database selection");
    case StatementKind::DorisCreateIndexPolicy:
    case StatementKind::DorisDropIndexPolicy: {
      if (!q.ext().dorisIndexPolicy || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          targetExtension != program.sourceExtension || q.ext().dorisIndexPolicy->name.empty() ||
          !q.ext().dorisIndexPolicy->validFor(q.kind, targetExtension))
        fail("倒排索引组件需要保留原数据库方言和操作");
      const auto &policy = *q.ext().dorisIndexPolicy;
      const bool drop = q.kind == StatementKind::DorisDropIndexPolicy;
      put(drop ? "DROP " : "CREATE ");
      for (const auto &entry : detail::dorisIndexPolicies)
        if (entry.listing == policy.listing) put(entry.show);
      if (policy.guarded) put(drop ? " IF EXISTS" : " IF NOT EXISTS");
      put(" ");
      identifier(policy.name);
      if (!drop) dorisProperties(policy.properties, true);
      break;
    }
    case StatementKind::DorisBuildIndex:
    case StatementKind::DorisCancelBuildIndex: {
      if (!q.ext().dorisIndexBuild || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          targetExtension != program.sourceExtension || !q.ext().dorisIndexBuild->validFor(q.kind, targetExtension))
        fail("索引构建任务需要保留原方言和操作范围");
      const auto &build = *q.ext().dorisIndexBuild;
      if (q.kind == StatementKind::DorisCancelBuildIndex) put("CANCEL ");
      put("BUILD INDEX ");
      if (build.index) {
        identifier(*build.index);
        put(" ");
      }
      put("ON ");
      name(build.table);
      if (!build.partitions.empty()) {
        put(build.temporary ? " TEMPORARY PARTITION (" : " PARTITION (");
        separated(build.partitions, [&](const auto &partition) { identifier(partition.value); });
        put(")");
      }
      if (!build.jobs.empty()) {
        put(" (");
        separated(build.jobs, [&](const auto &job) { put(std::to_string(job.id)); });
        put(")");
      }
      break;
    }
    case StatementKind::OlapMetadataRefresh: {
      if (!q.ext().olapRefresh || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          !isOlapExtension(targetExtension) || targetExtension != program.sourceExtension)
        fail("外部元数据刷新要求相同的源和目标方言");
      const auto &refresh = *q.ext().olapRefresh;
      if (!refresh.validFor(targetExtension))
        fail("刷新目标或选项与数据库方言不匹配", DiagnosticCode::InvalidQueryShape);
      put(targetExtension == SqlExtension::StarRocks ? "REFRESH EXTERNAL " : "REFRESH ");
      put(olapRefreshObjectName(refresh.kind));
      put(" ");
      name(refresh.target);
      if (!refresh.partitions.empty()) {
        put(" PARTITION (");
        separated(refresh.partitions, [&](const auto &partition) { literal(partition.value); });
        put(")");
      }
      if (refresh.invalidCache)
        put(*refresh.invalidCache ? " PROPERTIES ('invalid_cache' = 'true')" :
                                    " PROPERTIES ('invalid_cache' = 'false')");
      break;
    }
    case StatementKind::UseSchema:
      if (q.ext().olapNamespace) {
        const auto &change = *q.ext().olapNamespace;
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
            !isOlapExtension(targetExtension) || targetExtension != program.sourceExtension)
          fail("目录切换要求相同的数据库方言");
        if (change.kind == OlapNamespaceKind::UseDatabase) {
          if (!q.useSchema) fail("USE 缺少数据库名");
          put("USE ");
          if (change.catalog) {
            identifier(*change.catalog);
            put(".");
          }
          identifier(*q.useSchema);
        } else {
          if (!change.catalog || q.useSchema ||
              (change.kind == OlapNamespaceKind::SwitchCatalog) != isDorisGrammar(targetExtension))
            fail("无效的目录切换语句");
          if (change.kind == OlapNamespaceKind::UseCatalog) {
            put("USE ");
            literal("CATALOG " + *change.catalog);
          } else {
            put(change.kind == OlapNamespaceKind::SetCatalog ? "SET CATALOG " : "SWITCH ");
            if (change.catalogLiteral) literal(*change.catalog);
            else identifier(*change.catalog);
          }
        }
        break;
      }
      if (program.sourceDialect != dialect || !q.useSchema ||
          (!dialectPrinterTraits(dialect).isMonetDbEngine && ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer)) ||
           program.sourceExtension != SqlExtension::None || targetExtension != SqlExtension::None)))
        fail("schema selection requires native session semantics");
      put(dialectPrinterTraits(dialect).isMonetDbEngine ? "SET SCHEMA " : "USE ");
      identifier(*q.useSchema);
      break;
    case StatementKind::MySqlDo:
      if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlDo))
        fail("DO requires native expression execution without a result set");
      put("DO ");
      projections(q, q.projections);
      break;
    case StatementKind::MySqlSignal: {
      if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)) || program.sourceDialect != dialect ||
          !q.ext().mysqlSignal || q.ext().mysqlSignal->resignal || q.ext().mysqlSignal->conditionName ||
          !validMySqlSignalState(q.ext().mysqlSignal->sqlState) || q.ext().mysqlSignal->assignments.size() != q.arguments.size())
        fail("standalone SIGNAL requires a native MySQL-compatible diagnostic context");
      put("SIGNAL SQLSTATE ");
      literal(q.ext().mysqlSignal->sqlState);
      if (!q.arguments.empty()) put(" SET ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        const auto *field = mysqlDiagnosticInfo(q.ext().mysqlSignal->assignments[i].field);
        if (!field || field->use != MySqlDiagnosticUse::SignalAndCondition)
          fail("invalid MySQL SIGNAL condition information field", DiagnosticCode::InvalidQueryShape);
        if (i) put(", ");
        put(field->spelling);
        put(" = ");
        expr(q, q.arguments[i], ExpressionRoot::Delimited);
      }
      break;
    }
    case StatementKind::MySqlSetVariables: {
      if (!mysql() || program.sourceDialect != dialect || !q.ext().mysqlSetTargets ||
          q.ext().mysqlSetTargets->empty() || q.ext().mysqlSetTargets->size() != q.arguments.size())
        fail("MySQL SET requires the native session and server variable semantics");
      put("SET ");
      for (std::size_t i = 0; i < q.ext().mysqlSetTargets->size(); ++i) {
        if (i) put(", ");
        const auto &target = q.ext().mysqlSetTargets->at(i);
        const auto scope = mySqlSetScopeName(target.scope);
        const auto value = q.arguments[i];
        if (target.kind == MySqlSetTargetKind::UserVariable) {
          if (target.name.size() != 1 || !scope.empty() || !isCanonicalMySqlUserVariable(target.name.front()) || !value)
            fail("invalid user variable assignment", DiagnosticCode::InvalidQueryShape);
          put(target.name.front());
        } else {
          if (target.name.empty() || target.name.size() > 2)
            fail("invalid system variable assignment name", DiagnosticCode::InvalidQueryShape);
          if (target.kind == MySqlSetTargetKind::DoubleAtSystemVariable) {
            if (target.scope == MySqlSetScope::Persist || target.scope == MySqlSetScope::PersistOnly)
              fail("invalid qualified system variable scope", DiagnosticCode::InvalidQueryShape);
            put("@@");
            if (!scope.empty()) {
              put(scope);
              put(".");
            }
            for (std::size_t part = 0; part < target.name.size(); ++part) {
              const auto &spelling = target.name[part];
              if (spelling.empty() || std::any_of(spelling.begin(), spelling.end(), [](const unsigned char ch) {
                    return ch == '.' || !mySqlVariableWordCharacter(ch);
                  }))
                fail("invalid qualified system variable name", DiagnosticCode::InvalidQueryShape);
              if (part) put(".");
              put(spelling);
            }
          } else {
            if (!scope.empty()) {
              put(scope);
              put(" ");
            }
            name(target.name);
          }
        }
        put(" = ");
        if (value) expr(q, value, ExpressionRoot::Delimited);
        else put("DEFAULT");
      }
      break;
    }
    case StatementKind::PostgresSearchPath: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresSearchPath)
        fail("search_path requires PostgreSQL session and namespace semantics");
      postgresSearchPathSetting(*q.ext().postgresSearchPath);
      break;
    }
    case StatementKind::PostgresRole:
      postgresRole(q);
      break;
    case StatementKind::MySqlAccount:
      mySqlAccountManagement(q);
      break;
    case StatementKind::MySqlReplication:
      mySqlReplicationControl(q);
      break;
    case StatementKind::OracleStorage:
      oracleStorageCommand(q);
      break;
    case StatementKind::PostgresEventTrigger:
      postgresEventTrigger(q);
      return StmtDispatch::ReturnEarly;
    case StatementKind::PostgresForeignData:
      postgresForeignData(q);
      return StmtDispatch::ReturnEarly;
    case StatementKind::OracleDatabaseLink: {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
          !q.ext().oracleDatabaseLink) fail("database links require Oracle remote connection semantics");
      using Action = OracleDatabaseLinkAction;
      using Mode = OracleDatabaseLinkMode;
      const auto &link = *q.ext().oracleDatabaseLink;
      const bool create = link.action == Action::Create;
      put(create ? "CREATE " : link.action == Action::Alter ? "ALTER " : "DROP ");
      if (link.shared) put("SHARED ");
      if (link.publicLink) put("PUBLIC ");
      put("DATABASE LINK ");
      if (link.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      identifier(link.name);
      const auto identity = [&](const auto &value, const char *keyword, const char *fixedKeyword) {
        put(keyword);
        if (!value.credential.empty()) {
          put(" WITH ");
          name(value.credential);
        } else if (value.password) {
          put(fixedKeyword);
          identifier(value.user);
          put(" IDENTIFIED BY ");
          const auto &password = *value.password;
          if (password.quoted) identifier(password.value);
          else {
            if (password.value.empty() ||
                password.value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos)
              fail("invalid unquoted database link password", DiagnosticCode::InvalidQueryShape);
            put(password.value);
          }
        } else {
          fail("database link identity requires a credential or password", DiagnosticCode::InvalidQueryShape);
        }
      };
      if (link.mode == Mode::CurrentUser) put(" CONNECT TO CURRENT_USER");
      if (link.connection) identity(*link.connection, " CONNECT", " TO ");
      if (link.authentication) identity(*link.authentication, " AUTHENTICATED", " BY ");
      if (link.service) {
        put(" USING ");
        literal(*link.service);
      }
      return StmtDispatch::ReturnEarly;
    }
    case StatementKind::OracleSynonym: {
      if (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::OracleSynonym) ||
          program.sourceProfile() != DialectProfile{dialect, targetExtension} || !q.ext().oracleSynonym)
        fail("Oracle synonyms require the native namespace, database link and editioning semantics");
      using Action = OracleSynonymAction;
      const auto &synonym = *q.ext().oracleSynonym;
      const bool create = synonym.action == Action::Create;
      const bool drop = synonym.action == Action::Drop;
      if (targetExtension == SqlExtension::OceanBaseOracle &&
          ((!create && !drop) || synonym.editionable || synonym.force || synonym.guarded ||
           synonym.sharing != OracleSynonymSharing::Default))
        fail("synonym options require native Oracle deployment semantics");
      put(create ? "CREATE " : drop ? "DROP " : "ALTER ");
      if (create && synonym.replace) put("OR REPLACE ");
      if (create && synonym.editionable) put(*synonym.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (synonym.publicSynonym) put("PUBLIC ");
      put("SYNONYM ");
      if (synonym.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      name(synonym.name);
      if (create) {
        if (synonym.sharing != OracleSynonymSharing::Default)
          put(synonym.sharing == OracleSynonymSharing::Metadata ? " SHARING = METADATA" : " SHARING = NONE");
        put(" FOR ");
        name(synonym.target);
        if (!synonym.databaseLink.empty()) {
          put("@");
          name(synonym.databaseLink);
        }
      } else if (drop) {
        if (synonym.force) put(" FORCE");
      } else if (synonym.action == Action::Compile) {
        put(" COMPILE");
      } else {
        if (!synonym.editionable) fail("Oracle synonym editioning mode is missing", DiagnosticCode::InvalidQueryShape);
        put(*synonym.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      }
      break;
    }
    case StatementKind::Grant:
    case StatementKind::Revoke:
    case StatementKind::Deny:
      if (q.ext().sqlServerPermission) sqlServerPermission(q);
      else if (q.ext().oraclePrivilege) oraclePrivilege(q);
      else if (q.ext().mySqlPrivilege) mySqlPrivilege(q);
      else postgresPrivilege(q);
      break;
    case StatementKind::PostgresReindex:
      postgresReindex(q);
      break;
    case StatementKind::PostgresCluster: {
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None || !q.ext().postgresCluster)
        fail("CLUSTER requires PostgreSQL physical maintenance semantics");
      const auto &cluster = *q.ext().postgresCluster;
      put("CLUSTER");
      if (cluster.parenthesizedOptions)
        put(cluster.verbose.value_or(true) ? " (VERBOSE TRUE)" : " (VERBOSE FALSE)");
      else if (cluster.verbose.value_or(false)) put(" VERBOSE");
      if (!cluster.table.empty()) {
        put(" ");
        name(cluster.table);
      }
      if (cluster.index) {
        put(" USING ");
        identifier(*cluster.index);
      }
      break;
    }
    case StatementKind::PostgresPublication:
      postgresPublication(q);
      break;
    case StatementKind::PostgresSubscription:
      postgresSubscription(q);
      break;
    case StatementKind::PostgresRepack:
      postgresRepack(q);
      break;
    case StatementKind::PostgresWalWait:
      postgresWalWait(q);
      break;
    case StatementKind::SqlServerSet: {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || program.sourceDialect != dialect ||
          !q.ext().sqlServerSet || q.ext().sqlServerSet->options.empty())
        fail("the SET statement requires native SQL Server session semantics");
      const auto &setting = *q.ext().sqlServerSet;
      const auto *first = sqlServerSetSpelling(setting.options.front());
      if (!first) fail("unknown SQL Server SET option", DiagnosticCode::InvalidQueryShape);
      put(first->statistics ? "SET STATISTICS " : "SET ");
      separated(setting.options, [&](SqlServerSetOption option) {
        const auto *spelling = sqlServerSetSpelling(option);
        if (!spelling || spelling->statistics != first->statistics)
          fail("incompatible SQL Server SET options", DiagnosticCode::InvalidQueryShape);
        put(spelling->name);
      });
      put(setting.enabled ? " ON" : " OFF");
      break;
    }
    case StatementKind::PostgresListen:
    case StatementKind::PostgresNotify:
    case StatementKind::PostgresUnlisten: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ext().postgresNotification)
        fail("the notification statement requires native PostgreSQL session semantics");
      const auto &notification = *q.ext().postgresNotification;
      put(statementKindName(q.kind));
      put(" ");
      if (notification.channel) identifier(*notification.channel);
      else if (q.kind == StatementKind::PostgresUnlisten) put("*");
      else fail("missing PostgreSQL notification channel", DiagnosticCode::InvalidQueryShape);
      if (notification.payload) {
        if (q.kind != StatementKind::PostgresNotify)
          fail("unexpected PostgreSQL notification payload", DiagnosticCode::InvalidQueryShape);
        put(", ");
        literal(*notification.payload);
      }
      break;
    }
    case StatementKind::PostgresRuntimeSetting: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresRuntimeSetting)
        fail("the run-time setting requires native PostgreSQL session semantics");
      if (q.ext().postgresRuntimeSetting->polarPartitionValidation &&
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
        fail("this partition validation parameter requires a compatible PolarDB target");
      postgresParameterSetting(*q.ext().postgresRuntimeSetting);
      break;
    }
    case StatementKind::Db2SetSchema: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2Schema)
        fail("Db2 SET SCHEMA requires the native session namespace");
      const auto &setting = *q.ext().db2Schema;
      put("SET SCHEMA = ");
      if (setting.kind != Db2SchemaValueKind::HostVariable && !db2SchemaValueFits(setting.value))
        fail("invalid Db2 schema setting", DiagnosticCode::InvalidQueryShape);
      switch (setting.kind) {
      case Db2SchemaValueKind::Identifier:
        identifier(setting.value);
        break;
      case Db2SchemaValueKind::String:
        literal(setting.value);
        break;
      case Db2SchemaValueKind::HostVariable:
        if (!db2SchemaHostVariable(setting.value)) fail("invalid Db2 schema host variable");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Authorization:
        if (!db2SchemaAuthorization(setting.value)) fail("invalid Db2 schema authorization register");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Default:
        fail("Db2 for i default schema changes have their own session semantics");
      }
      break;
    }
    case StatementKind::DamengIdentityInsert: {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng || !q.ext().damengIdentityInsert)
        fail("SET IDENTITY_INSERT requires Dameng session semantics");
      const auto &command = *q.ext().damengIdentityInsert;
      put("SET IDENTITY_INSERT ");
      name(command.table);
      put(command.enabled ? " ON" : " OFF");
      if (command.replaceNull) put(" WITH REPLACE NULL");
      break;
    }
    case StatementKind::TrinoSession: {
      if (!trino() || program.sourceDialect != dialect || !q.ext().trinoSession)
        fail("Trino session statements require the native catalog and session semantics");
      const auto &command = *q.ext().trinoSession;
      using Action = TrinoSessionAction;
      put(trinoSessionActionName(command.action));
      put(" ");
      switch (command.action) {
      case Action::Use:
      case Action::ResetProperty:
        name(command.name);
        break;
      case Action::SetProperty:
        name(command.name);
        put(" = ");
        expr(q, command.value);
        break;
      case Action::SetPath:
        if (command.path.empty()) fail("SET PATH requires at least one entry", DiagnosticCode::InvalidQueryShape);
        separated(command.path, [&](const auto &entry) { name(entry); });
        break;
      case Action::SetRole:
        if (program.sourceExtension != targetExtension)
          fail("Trino and legacy PrestoSQL use different implicit role scopes");
        if (command.role == TrinoRoleSelection::All) put("ALL");
        else if (command.role == TrinoRoleSelection::None) put("NONE");
        else name(command.name);
        if (!command.roleCatalog.empty()) {
          put(" IN ");
          name(command.roleCatalog);
        }
        break;
      case Action::SetTimeZone:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoSetTimeZone))
          fail("SET TIME ZONE requires Trino 359 or newer", DiagnosticCode::UnsupportedVersion);
        if (command.value) expr(q, command.value);
        else put("LOCAL");
        break;
      }
      break;
    }
    case StatementKind::OracleSession: {
      if (q.ext().oracleCloseLink) {
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
            targetExtension != SqlExtension::None || q.ext().oracleSession || q.ext().oracleCloseLink->name.empty())
          fail("closing a database link requires a native Oracle session");
        put("ALTER SESSION CLOSE DATABASE LINK ");
        identifier(q.ext().oracleCloseLink->name);
        break;
      }
      if (!oracle() || program.sourceDialect != dialect || !q.ext().oracleSession || q.ext().oracleSession->empty())
        fail("ALTER SESSION SET requires Oracle session settings");
      put("ALTER SESSION SET");
      for (const auto &setting : *q.ext().oracleSession) {
        if (const auto issue = validateOracleSessionSetting(setting))
          fail(*issue, DiagnosticCode::InvalidQueryShape);
        put(" ");
        put(setting.parameter);
        put(" = ");
        switch (setting.kind) {
        case OracleSessionValueKind::Identifier: identifier(setting.value); break;
        case OracleSessionValueKind::String: literal(setting.value); break;
        case OracleSessionValueKind::Keyword:
        case OracleSessionValueKind::Number: put(setting.value); break;
        }
      }
      break;
    }
    case StatementKind::Transaction:
      transaction(q);
      break;
    case StatementKind::Prepared:
      prepared(q);
      break;
    case StatementKind::Role:
      role(q);
      break;
    case StatementKind::MySqlLoadData:
      mySqlLoadData(q);
      break;
    case StatementKind::Copy: {
      if (q.ext().sqlServerBulkInsert)
        fail("BULK INSERT SQL generation requires the original source location");
      if (!pg() || program.sourceDialect != dialect || !q.copy)
        fail("COPY requires PostgreSQL client stream semantics");
      const auto &copy = *q.copy;
      const bool from = copy.direction == CopyDirection::From;
      if ((copy.direction != CopyDirection::From && copy.direction != CopyDirection::To) ||
          bool(q.source) == bool(q.target) || (q.source && (from || !copy.columns.empty())) ||
          (!from && q.where) || (copy.forceQuoteAll && !copy.forceQuote.empty()))
        fail("invalid PostgreSQL COPY transfer shape", DiagnosticCode::InvalidQueryShape);
      if ((copy.format == CopyFormat::Json || copy.forceArray) &&
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresCopyJson))
        fail("COPY JSON options require the native PostgreSQL profile");
      if (const auto error = copyOptionError(copy)) fail(error->message, error->code);
      const auto names = [&](const auto &columns) {
        put("(");
        separated(columns, [&](const auto &column) { identifier(column); });
        put(")");
      };
      put("COPY ");
      if (q.source) {
        put("(");
        statement(q.source);
        put(")");
      } else {
        name(q.target->name);
        if (!copy.columns.empty()) { put(" "); names(copy.columns); }
      }
      put(from ? " FROM STDIN" : " TO STDOUT");
      bool first = true;
      const auto option = [&](std::string_view label) {
        put(first ? " WITH (" : ", ");
        first = false;
        put(label);
        put(" ");
      };
      if (copy.format) {
        if (!*copyFormatName(*copy.format)) fail("invalid COPY format", DiagnosticCode::InvalidQueryShape);
        option("FORMAT"); put(copyFormatName(*copy.format));
      }
      if (copy.header) {
        if (!*copyHeaderName(*copy.header)) fail("invalid COPY header mode", DiagnosticCode::InvalidQueryShape);
        option("HEADER"); put(copyHeaderName(*copy.header));
      }
      if (copy.freeze) { option("FREEZE"); put(*copy.freeze ? "TRUE" : "FALSE"); }
      if (copy.forceArray) { option("FORCE_ARRAY"); put(*copy.forceArray ? "TRUE" : "FALSE"); }
      const auto stringOption = [&](std::string_view label, const std::optional<std::string> &value) {
        if (value) { option(label); literal(*value); }
      };
      stringOption("DELIMITER", copy.delimiter);
      stringOption("NULL", copy.nullMarker);
      stringOption("QUOTE", copy.quote);
      stringOption("ESCAPE", copy.escape);
      stringOption("ENCODING", copy.encoding);
      if (copy.forceQuoteAll) { option("FORCE_QUOTE"); put("*"); }
      else if (!copy.forceQuote.empty()) { option("FORCE_QUOTE"); names(copy.forceQuote); }
      if (!copy.forceNotNull.empty()) { option("FORCE_NOT_NULL"); names(copy.forceNotNull); }
      if (!copy.forceNull.empty()) { option("FORCE_NULL"); names(copy.forceNull); }
      if (!first) put(")");
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      break;
    }
  default: return StmtDispatch::Unhandled;
  }
  return StmtDispatch::Handled;
}

} // namespace quesail::sql::compiler::printer_detail
