#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/dialect_render_spec.hpp"
#include <cstdint>
namespace quesail::sql::compiler::printer_detail {

auto Printer::printStatementExtended(const ModelStatement &q, QueryId id, std::size_t outerLocks, const ModelDdl *into) -> StmtDispatch {
  (void)id; (void)outerLocks; (void)into;
  switch (q.kind) {
    case StatementKind::Trigger: {
      if (program.sourceDialect != dialect || !q.trigger)
        fail("trigger generation requires its original dialect");
      const auto &trigger = *q.trigger;
      if (const auto &native = trigger.derby) {
        if (!dialectPrinterTraits(dialect).isDerbyEngine || trigger.name.empty())
          fail("invalid Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
        put(trigger.drop ? "DROP TRIGGER " : "CREATE TRIGGER ");
        name(trigger.name);
        if (!trigger.drop) {
          if (trigger.target.empty() || trigger.body.size() != 1 ||
              (trigger.timing != TriggerTiming::Before && trigger.timing != TriggerTiming::After))
            fail("incomplete Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
          put(trigger.timing == TriggerTiming::Before ? " NO CASCADE BEFORE " : " AFTER ");
          put(triggerEventName(trigger.event));
          if (!trigger.updateColumns.empty()) {
            put(" OF ");
            separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
          }
          put(" ON ");
          name(trigger.target);
          if (!native->transitions.empty()) {
            put(" REFERENCING");
            for (const auto &transition : native->transitions) {
              put(transition.oldValue ? " OLD" : " NEW");
              if (transition.table) put("_TABLE");
              put(" AS ");
              identifier(transition.name);
            }
          }
          if (trigger.explicitRow) put(" FOR EACH ROW");
          else if (native->explicitStatement) put(" FOR EACH STATEMENT");
          if (native->db2SqlMode) put(" MODE DB2SQL");
          if (trigger.when) {
            put(" WHEN (");
            expr(q, trigger.when);
            put(")");
          }
          put(" ");
          statement(trigger.body.front());
        }
        break;
      }
      if (trigger.postgres) {
        if (!pg() || trigger.name.size() != 1 || trigger.target.empty())
          fail("invalid PostgreSQL trigger declaration", DiagnosticCode::InvalidQueryShape);
        const auto &native = *trigger.postgres;
        if (trigger.drop) {
          put("DROP TRIGGER ");
          if (trigger.ifGuard) put("IF EXISTS ");
          name(trigger.name);
          put(" ON ");
          name(trigger.target);
          if (native.cascade) put(*native.cascade ? " CASCADE" : " RESTRICT");
        } else {
          if (native.events.empty() || native.function.empty())
            fail("missing PostgreSQL trigger event or handler", DiagnosticCode::InvalidQueryShape);
          put(native.replace ? "CREATE OR REPLACE " : "CREATE ");
          if (native.constraint) put("CONSTRAINT ");
          put("TRIGGER ");
          name(trigger.name);
          put(" ");
          put(triggerTimingName(trigger.timing));
          put(" ");
          for (std::size_t i = 0; i < native.events.size(); ++i) {
            if (i) put(" OR ");
            put(triggerEventName(native.events[i]));
            if (native.events[i] == TriggerEvent::Update && !trigger.updateColumns.empty()) {
              put(" OF ");
              separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
            }
          }
          put(" ON ");
          name(trigger.target);
          if (!native.referencedTable.empty()) {
            put(" FROM ");
            name(native.referencedTable);
          }
          if (native.deferrable) put(*native.deferrable ? " DEFERRABLE" : " NOT DEFERRABLE");
          if (native.initiallyDeferred)
            put(*native.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
          if (!native.transitionTables.empty()) {
            put(" REFERENCING");
            for (const auto &entry : native.transitionTables) {
              put(entry.oldRow ? " OLD TABLE AS " : " NEW TABLE AS ");
              identifier(entry.name);
            }
          }
          put(trigger.explicitRow ? " FOR EACH ROW" : " FOR EACH STATEMENT");
          if (trigger.when) { put(" WHEN ("); expr(q, trigger.when); put(")"); }
          put(native.useProcedureKeyword ? " EXECUTE PROCEDURE " : " EXECUTE FUNCTION ");
          name(native.function);
          put("(");
          separated(native.arguments, [&](const auto &argument) { literal(argument); });
          put(")");
        }
        break;
      }
      if (!sqlite() && !mysql()) fail("trigger model requires MySQL-family or SQLite syntax");
      if (trigger.name.empty() || trigger.name.size() > 2)
        fail("invalid trigger name", DiagnosticCode::InvalidQueryShape);
      if (trigger.drop) {
        put("DROP TRIGGER ");
        if (trigger.ifGuard) put("IF EXISTS ");
        name(trigger.name);
        break;
      }
      const auto *timing = triggerTimingName(trigger.timing);
      const auto *event = triggerEventName(trigger.event);
      if (!*event || (!*timing && trigger.timing != TriggerTiming::Default) || trigger.target.empty() ||
          trigger.target.size() > 2 || trigger.body.empty() ||
          (!trigger.updateColumns.empty() && trigger.event != TriggerEvent::Update) ||
          (sqlite() && (!trigger.compound || trigger.definer || trigger.relativeTrigger)) ||
          (mysql() && (!trigger.explicitRow || trigger.temporary || trigger.when ||
             !trigger.updateColumns.empty() || (trigger.timing!=TriggerTiming::Before &&
             trigger.timing!=TriggerTiming::After))) ||
          (trigger.order!=TriggerOrder::None)!=trigger.relativeTrigger.has_value() ||
          (!trigger.compound && trigger.body.size()!=1))
        fail("invalid trigger header or empty body", DiagnosticCode::InvalidQueryShape);
      put(trigger.temporary ? "CREATE TEMP " : "CREATE ");
      if(trigger.definer) {
        put("DEFINER = ");
        if(trigger.definer->currentUser)put("CURRENT_USER");
        else {literal(trigger.definer->user);put("@");literal(trigger.definer->host);}
        put(" ");
      }
      put("TRIGGER ");
      if (trigger.ifGuard) put("IF NOT EXISTS ");
      name(trigger.name);
      if (*timing) { put(" "); put(timing); }
      put(" ");
      put(event);
      if (!trigger.updateColumns.empty()) {
        put(" OF ");
        separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
      }
      put(" ON ");
      name(trigger.target);
      if (trigger.explicitRow) put(" FOR EACH ROW");
      if(trigger.relativeTrigger) {
        if(trigger.order==TriggerOrder::Follows)put(" FOLLOWS ");
        else if(trigger.order==TriggerOrder::Precedes)put(" PRECEDES ");
        else fail("invalid trigger ordering",DiagnosticCode::InvalidQueryShape);
        identifier(*trigger.relativeTrigger);
      }
      if (trigger.when) { put(" WHEN "); expr(q, trigger.when); }
      put(trigger.compound?" BEGIN ":" ");
      for (const auto step : trigger.body) {
        tick();
        if (!step || step > program.queries.size())
          fail("invalid trigger step reference", DiagnosticCode::InvalidQueryShape);
        const auto &body = program.queries.at(step - 1);
        const bool modification = body.kind == StatementKind::Insert || body.kind == StatementKind::Update ||
                                  body.kind == StatementKind::Delete;
        if (!modification && body.kind != (sqlite()?StatementKind::Select:StatementKind::TriggerSet) &&
            !(mysql() && body.kind == StatementKind::MySqlDo))
          fail("invalid trigger step kind",DiagnosticCode::InvalidQueryShape);
        if(sqlite() && (!body.ctes.empty() || !body.returning.empty() ||
           body.insertSource == InsertSource::DefaultValues ||
           (modification && (!body.target || body.target->name.size()!=1 || !body.orderBy.empty() ||
                             body.limit || body.offset))))
          fail("invalid SQLite trigger body shape",DiagnosticCode::InvalidQueryShape);
        statement(step);
        if(trigger.compound)put("; ");
      }
      if(trigger.compound)put("END");
      break;
    }
    case StatementKind::TriggerSet: {
      if(!mysql() || !q.scope.parent || !query(*q.scope.parent).trigger)
        fail("trigger SET requires a MySQL-family trigger scope",DiagnosticCode::InvalidQueryShape);
      put("SET ");
      assignments(q,q.assignments);
      break;
    }
    case StatementKind::Package: {
      using Kind=PackageDeclarationKind;
      if(!oracle() || program.sourceDialect!=dialect || !q.package)
        fail("Oracle packages require the original dialect");
      const auto &package=*q.package;
      if(package.name.empty() || package.name.size()>2)
        fail("invalid package name",DiagnosticCode::InvalidQueryShape);
      if(package.drop) {
        put(package.bodyOnly ? "DROP PACKAGE BODY " : "DROP PACKAGE ");
        name(package.name);
        break;
      }
      put(package.replace?"CREATE OR REPLACE ":"CREATE ");
      if(package.edition==PackageEdition::Editionable)put("EDITIONABLE ");
      if(package.edition==PackageEdition::NonEditionable)put("NONEDITIONABLE ");
      put("PACKAGE ");name(package.name);
      if(package.auth==PackageAuth::CurrentUser)put(" AUTHID CURRENT_USER");
      if(package.auth==PackageAuth::Definer)put(" AUTHID DEFINER");
      put(" AS ");
      for(const auto &member:package.declarations) {
        tick();
        const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
        if(member.kind==Kind::Procedure)put("PROCEDURE ");
        if(member.kind==Kind::Function)put("FUNCTION ");
        identifier(member.name);
        if(routine) {
          if(!member.parameters.empty()) {
            put("(");
            separated(member.parameters,[&](const auto &parameter) {
              identifier(parameter.name);
              if(parameter.mode==ParameterMode::In)put(" IN ");
              if(parameter.mode==ParameterMode::InOut)put(" IN OUT ");
              if(parameter.mode==ParameterMode::Out)put(" OUT ");
              if(parameter.noCopy)put("NOCOPY ");
              type(parameter.type);
              if(parameter.defaultValue) {put(" DEFAULT ");expr(q,parameter.defaultValue);}
            });
            put(")");
          }
          if(member.kind==Kind::Function) {
            put(" RETURN ");type(member.type);
            if(member.deterministic)put(" DETERMINISTIC");
            if(member.oracleSqlMacro) {
              put(" ");
              put(oracleMacroSpelling(*member.oracleSqlMacro));
            }
          }
        } else if(member.kind==Kind::Exception) {
          put(" EXCEPTION");
        } else {
          put(member.kind==Kind::Constant?" CONSTANT ":" ");
          type(member.type);
          if(member.initializer) {put(" := ");expr(q,member.initializer);}
        }
        put("; ");
      }
      put("END");
      if(package.endName) {put(" ");identifier(*package.endName);}
      break;
    }
    case StatementKind::PostgresExtension: {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ext().postgresExtension || q.ext().postgresExtension->names.empty())
        fail("extension deployment requires native PostgreSQL extension semantics");
      using Action = PgExtensionAction;
      using Kind = PgExtensionMemberKind;
      const auto &edit = *q.ext().postgresExtension;
      if (edit.action != Action::Drop && edit.names.size() != 1)
        fail("this PostgreSQL extension action requires a single name", DiagnosticCode::InvalidQueryShape);
      if (edit.action == Action::Create) {
        put("CREATE EXTENSION ");
        if (edit.hasExistenceGuard) put("IF NOT EXISTS ");
        identifier(edit.names.front());
        if (edit.schema) {
          put(" SCHEMA ");
          identifier(*edit.schema);
        }
        if (edit.version) {
          put(" VERSION ");
          literal(*edit.version);
        }
        if (edit.cascade) put(" CASCADE");
      } else if (edit.action == Action::Drop) {
        put("DROP EXTENSION ");
        if (edit.hasExistenceGuard) put("IF EXISTS ");
        separated(edit.names, [&](const auto &item) { identifier(item); });
        if (edit.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (edit.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
      } else {
        put("ALTER EXTENSION ");
        identifier(edit.names.front());
        if (edit.action == Action::Update) {
          put(" UPDATE");
          if (edit.version) {
            put(" TO ");
            literal(*edit.version);
          }
        } else if (edit.action == Action::SetSchema) {
          if (!edit.schema) fail("missing target schema for extension relocation", DiagnosticCode::InvalidQueryShape);
          put(" SET SCHEMA ");
          identifier(*edit.schema);
        } else {
          if (!edit.member) fail("missing PostgreSQL extension member", DiagnosticCode::InvalidQueryShape);
          const auto &member = *edit.member;
          put(edit.action == Action::AddMember ? " ADD " : " DROP ");
          put(postgresExtensionMemberName(member.kind));
          if (member.kind == Kind::Cast) {
            if (!member.sourceType || !member.targetType)
              fail("extension cast membership requires both cast types", DiagnosticCode::InvalidQueryShape);
            put(" (");
            type(*member.sourceType);
            put(" AS ");
            type(*member.targetType);
            put(")");
          } else if (member.kind == Kind::Transform) {
            if (!member.sourceType || !member.language)
              fail("extension transform membership requires a type and language", DiagnosticCode::InvalidQueryShape);
            put(" FOR ");
            type(*member.sourceType);
            put(" LANGUAGE ");
            identifier(*member.language);
          } else {
            put(" ");
            name(member.name);
            if (member.signature) postgresRoutineIdentity(*member.signature);
            if (member.accessMethod) {
              put(" USING ");
              identifier(*member.accessMethod);
            }
          }
        }
      }
      break;
    }
    case StatementKind::RowPolicy: {
      if (!pg() || program.sourceDialect != dialect || !q.rowPolicy || !q.targetReference)
        fail("row policies require the original PostgreSQL security semantics");
      const auto &policy = *q.rowPolicy;
      const bool create = policy.action == RowPolicyAction::Create;
      const bool drop = policy.action == RowPolicyAction::Drop;
      put(create ? "CREATE POLICY " : drop ? "DROP POLICY " : "ALTER POLICY ");
      if (policy.ifExists) put("IF EXISTS ");
      identifier(policy.name);
      put(" ON ");
      name(q.targetReference->name);
      if (drop) {
        if (policy.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (policy.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      if (policy.action == RowPolicyAction::Rename) {
        if (!policy.newName) fail("policy rename requires a new name", DiagnosticCode::InvalidQueryShape);
        put(" RENAME TO ");
        identifier(*policy.newName);
        break;
      }
      if (policy.behavior) put(*policy.behavior == RowPolicyBehavior::Permissive
          ? " AS PERMISSIVE" : " AS RESTRICTIVE");
      if (policy.command) {
        put(" FOR ");
        put(rowPolicyCommandName(*policy.command));
      }
      if (!policy.roles.empty()) {
        put(" TO ");
        separated(policy.roles, [&](const auto &role) {
          if (role.kind == RowPolicyRoleKind::Named) {
            if (!role.name) fail("policy role name is missing", DiagnosticCode::InvalidQueryShape);
            identifier(*role.name);
          } else put(rowPolicyRoleName(role.kind));
        });
      }
      if (q.where) {
        put(" USING (");
        expr(q, q.where);
        put(")");
      }
      if (policy.check) {
        put(" WITH CHECK (");
        expr(q, policy.check);
        put(")");
      }
      break;
    }
    case StatementKind::MySqlHandler: {
      if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)) ||
          program.sourceDialect != dialect || !q.ext().mysqlHandler)
        fail("HANDLER requires its original MySQL or MariaDB session");
      const auto &handler = *q.ext().mysqlHandler;
      put("HANDLER ");
      name(handler.name);
      switch (handler.action) {
      case MySqlHandlerAction::Open:
        put(" OPEN");
        if (handler.alias) { put(" AS "); identifier(*handler.alias); }
        break;
      case MySqlHandlerAction::Read:
        put(" READ ");
        if (handler.index) { identifier(*handler.index); put(" "); }
        put(mysqlHandlerAccess(handler.access));
        if (!q.arguments.empty()) {
          put(" (");
          separated(q.arguments, [&](auto value) { expr(q, value); });
          put(")");
        }
        where(q);
        pagination(q);
        break;
      case MySqlHandlerAction::Close:
        put(" CLOSE");
        break;
      }
      break;
    }
    case StatementKind::UnlockTables:
      if (program.sourceDialect != dialect || (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
        fail("UNLOCK TABLES requires the original MySQL or MariaDB session semantics");
      put("UNLOCK TABLES");
      break;
    case StatementKind::LockTable: {
      if (program.sourceDialect != dialect || !q.tableLock)
        fail("LOCK TABLE requires the original dialect's lock semantics");
      const auto &lock = *q.tableLock;
      if (dialect == referenceEngineDialect(CoreReferenceEngine::MySql) || dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) {
        const bool maria = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb);
        if (lock.targets.empty() || lock.mode || lock.waitSeconds ||
            (!maria && (lock.nowait || lock.decimalWaitSeconds)) ||
            (lock.nowait && lock.decimalWaitSeconds))
          fail("invalid MySQL-family table lock model", DiagnosticCode::InvalidQueryShape);
        put("LOCK TABLES ");
        separated(lock.targets, [&](const auto &entry) {
          using Mode = TableLockMode;
          if (entry.name.empty() || entry.name.size() > 2 || !entry.sessionMode || entry.partition ||
              entry.inheritance != TableInheritance::Default)
            fail("invalid MySQL-family lock target", DiagnosticCode::InvalidQueryShape);
          const auto mode = *entry.sessionMode;
          if (mode != Mode::Read && mode != Mode::ReadLocal && mode != Mode::Write &&
              mode != Mode::LowPriorityWrite && !(maria && mode == Mode::WriteConcurrent))
            fail("invalid MySQL-family lock mode", DiagnosticCode::InvalidQueryShape);
          name(entry.name);
          if (entry.alias) {
            put(" AS ");
            identifier(*entry.alias);
          }
          put(" ");
          put(tableLockModeName(mode));
        });
        if (lock.nowait) put(" NOWAIT");
        if (lock.decimalWaitSeconds) {
          if (!numeric(*lock.decimalWaitSeconds))
            fail("invalid MariaDB WAIT value", DiagnosticCode::InvalidQueryShape);
          put(" WAIT ");
          put(*lock.decimalWaitSeconds);
        }
        break;
      }
      if (!pg() && !oracle() && !db2()) fail("LOCK TABLE requires a supported native dialect");
      if (db2() && (lock.targets.size() != 1 ||
          (lock.mode != TableLockMode::Share && lock.mode != TableLockMode::Exclusive) ||
          lock.nowait || lock.waitSeconds || lock.targets.front().partition ||
          lock.targets.front().inheritance != TableInheritance::Default))
        fail("invalid Db2 LUW LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      if (lock.targets.empty() || (oracle() && !lock.mode) ||
          lock.decimalWaitSeconds || (lock.waitSeconds && (pg() || lock.nowait)) ||
          std::any_of(lock.targets.begin(), lock.targets.end(),
              [](const auto &entry) { return bool(entry.sessionMode) || bool(entry.alias); }))
        fail("invalid LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      put("LOCK TABLE ");
      separated(lock.targets, [&](const auto &target) {
        if (target.inheritance == TableInheritance::Only) put("ONLY ");
        name(target.name);
        if (target.inheritance == TableInheritance::IncludeDescendants) put(" *");
        if (target.partition) {
          put(target.subpartition ? " SUBPARTITION (" : " PARTITION (");
          identifier(*target.partition);
          put(")");
        }
      });
      if (lock.mode) {
        put(" IN ");
        put(tableLockModeName(*lock.mode));
        put(" MODE");
      }
      if (lock.nowait) put(" NOWAIT");
      if (lock.waitSeconds) {
        put(" WAIT ");
        put(std::to_string(*lock.waitSeconds));
      }
      break;
    }
    case StatementKind::DialectAdminDdl: case StatementKind::DialectGrant: case StatementKind::DialectMaintenance: case StatementKind::DialectSession: case StatementKind::DialectDataTransfer: case StatementKind::DialectDml: case StatementKind::DialectDynamicExec: case StatementKind::DialectExplain: case StatementKind::RoutineBlock: printDialectAstStatement(q); break;
    case StatementKind::PostgresCheckpoint:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
        fail("CHECKPOINT requires native PostgreSQL server semantics");
      put("CHECKPOINT"); break;
    case StatementKind::PostgresAnalyze:
    case StatementKind::Vacuum: {
      const bool analyze = q.kind == StatementKind::PostgresAnalyze;
      if (!pg() || program.sourceDialect != dialect || !q.vacuum ||
          (analyze && (targetExtension != SqlExtension::None || program.sourceExtension != SqlExtension::None)))
        fail("maintenance statement requires the original PostgreSQL dialect");
      put(analyze ? "ANALYZE" : "VACUUM");
      if (analyze && q.vacuum->legacyAnalyzeOptions) put(" VERBOSE");
      else if (!q.vacuum->options.empty()) {
        put(" (");
        separated(q.vacuum->options, [&](const auto &option) {
          const auto *spelling = vacuumOptionName(option.kind);
          if (!*spelling) fail("invalid VACUUM option", DiagnosticCode::InvalidQueryShape);
          put(spelling);
          if (option.kind == VacuumOptionKind::BufferUsageLimit) {
            const auto size = std::get_if<std::string>(&option.argument);
            if (!analyze || !size)
              fail("invalid ANALYZE buffer size", DiagnosticCode::InvalidQueryShape);
            put(" ");
            literal(*size);
          } else if (option.kind == VacuumOptionKind::Parallel) {
            const auto workers = std::get_if<int>(&option.argument);
            if (!workers || *workers < 0 || *workers > 1024)
              fail("invalid VACUUM PARALLEL value", DiagnosticCode::InvalidQueryShape);
            put(" " + std::to_string(*workers));
          } else if (!std::holds_alternative<std::monostate>(option.argument)) {
            if (option.kind == VacuumOptionKind::IndexCleanup) {
              const auto cleanup = std::get_if<VacuumIndexCleanup>(&option.argument);
              if (!cleanup || !*vacuumIndexCleanupName(*cleanup))
                fail("invalid VACUUM INDEX_CLEANUP value", DiagnosticCode::InvalidQueryShape);
              put(" ");
              put(vacuumIndexCleanupName(*cleanup));
            } else {
              const auto enabled = std::get_if<bool>(&option.argument);
              if (!enabled) fail("invalid VACUUM boolean value", DiagnosticCode::InvalidQueryShape);
              put(*enabled ? " TRUE" : " FALSE");
            }
          }
        });
        put(")");
      }
      if (!q.vacuum->targets.empty()) {
        put(" ");
        separated(q.vacuum->targets, [&](const auto &target) {
          if (target.name.empty() || target.name.size() > 3)
            fail("invalid PostgreSQL maintenance relation name", DiagnosticCode::InvalidQueryShape);
          if (target.only) put("ONLY ");
          name(target.name);
          if (target.descendants) put(" *");
          if (!target.columns.empty()) {
            put(" (");
            separated(target.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
        });
      }
      break;
    }
    case StatementKind::SqlServerUpdateStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || !q.ext().sqlServerUpdateStatistics)
        fail("UPDATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.ext().sqlServerUpdateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3)
        fail("UPDATE STATISTICS requires a valid target", DiagnosticCode::InvalidQueryShape);
      put("UPDATE STATISTICS ");
      name(statistics.table, true);
      if (!statistics.statistics.empty()) {
        const bool list = statistics.parenthesized || statistics.statistics.size() > 1;
        put(list ? " (" : " ");
        separated(statistics.statistics, [&](const auto &statistic) { identifier(statistic); });
        if (list) put(")");
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerCreateStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || !q.ext().sqlServerCreateStatistics)
        fail("CREATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.ext().sqlServerCreateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3 || statistics.columns.empty())
        fail("CREATE STATISTICS requires a table and columns", DiagnosticCode::InvalidQueryShape);
      put("CREATE STATISTICS ");
      identifier(statistics.name);
      put(" ON ");
      name(statistics.table, true);
      put(" (");
      separated(statistics.columns, [&](const auto &column) { identifier(column); });
      put(")");
      if (statistics.filter) {
        if (!validSqlServerIndexFilter(statistics.filter, [&](ExprId id) -> const ModelExpression & {
            return expression(q, id);
          }))
          fail("invalid SQL Server statistics filter", DiagnosticCode::InvalidQueryShape);
        put(" WHERE ");
        expr(q, statistics.filter);
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerDropStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || q.ext().sqlServerDropStatistics.empty())
        fail("DROP STATISTICS requires native SQL Server statistics");
      put("DROP STATISTICS ");
      separated(q.ext().sqlServerDropStatistics, [&](const auto &statistic) {
        if (statistic.table.empty() || statistic.table.size() > 3)
          fail("DROP STATISTICS requires a table and name", DiagnosticCode::InvalidQueryShape);
        name(statistic.table, true);
        put(".");
        identifier(statistic.name);
      });
      break;
    }
    case StatementKind::PostgresStatistics: {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !q.ext().postgresStatistics)
        fail("extended statistics require PostgreSQL");
      const auto &statistics = *q.ext().postgresStatistics;
      using Action = PostgresStatisticsAction;
      if (statistics.action == Action::Create) {
        if (q.tables.empty() || statistics.elements.empty())
          fail("statistics are missing a relation or dimension", DiagnosticCode::InvalidQueryShape);
        put("CREATE STATISTICS");
        if (statistics.ifNotExists) put(" IF NOT EXISTS");
        if (!statistics.names.empty()) { put(" "); name(statistics.names.front()); }
        if (!statistics.kinds.empty()) {
          put(" (");
          separated(statistics.kinds, [&](const auto kind) { put(postgresStatisticsKindName(kind)); });
          put(")");
        }
        put(" ON ");
        separated(statistics.elements, [&](const auto &element) {
          if (element.parenthesized) put("(");
          expr(q, element.expression);
          if (element.parenthesized) put(")");
        });
        const auto &table = q.tables.front();
        put(" FROM ");
        if (table.inheritance == TableInheritance::Only) put("ONLY ");
        name(table.name);
        if (table.inheritance == TableInheritance::IncludeDescendants) put("*");
        if (statistics.relationAlias) { put(" AS "); identifier(*statistics.relationAlias); }
        break;
      }
      if (statistics.names.empty())
        fail("expected a statistics object name", DiagnosticCode::InvalidQueryShape);
      if (statistics.action == Action::Drop) {
        put("DROP STATISTICS ");
        if (statistics.ifExists) put("IF EXISTS ");
        separated(statistics.names, [&](const auto &entry) { name(entry); });
        if (statistics.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (statistics.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      put("ALTER STATISTICS ");
      if (statistics.ifExists) put("IF EXISTS ");
      name(statistics.names.front());
      if (statistics.action == Action::Target) {
        put(" SET STATISTICS ");
        put(statistics.target ? std::to_string(*statistics.target) : "DEFAULT");
      } else if (statistics.action == Action::Owner) {
        put(" OWNER TO ");
        if (statistics.owner.name) identifier(*statistics.owner.name);
        else put(rowPolicyRoleName(statistics.owner.kind));
      } else {
        if (!statistics.newName)
          fail("statistics are missing an alteration target", DiagnosticCode::InvalidQueryShape);
        put(statistics.action == Action::Rename ? " RENAME TO " : " SET SCHEMA ");
        identifier(*statistics.newName);
      }
      break;
    }
    case StatementKind::SqliteMaintenance: {
      if (!sqlite() || program.sourceDialect != dialect || !q.ext().sqliteMaintenance)
        fail("SQLite maintenance requires the original storage engine and file semantics");
      const auto &operation = *q.ext().sqliteMaintenance;
      const bool vacuum = operation.action == SqliteMaintenanceAction::Vacuum;
      if (operation.target.size() > (vacuum ? 1u : 2u) || (!vacuum && operation.filename))
        fail("invalid SQLite maintenance argument shape", DiagnosticCode::InvalidQueryShape);
      const auto action = sqliteMaintenanceName(operation.action);
      if (!*action) fail("unknown SQLite maintenance action", DiagnosticCode::InvalidQueryShape);
      put(action);
      if (!operation.target.empty()) {
        put(" ");
        name(operation.target);
      }
      if (operation.filename) {
        put(" INTO ");
        expr(q, operation.filename);
      }
      break;
    }
    case StatementKind::Pragma: {
      if (!sqlite() || program.sourceDialect != dialect || !q.pragma)
        fail("PRAGMA requires the original SQLite dialect");
      const auto &pragma = *q.pragma;
      if (pragma.name.empty() || pragma.name.size() > 2 ||
          static_cast<unsigned>(pragma.style) > static_cast<unsigned>(PragmaArgumentStyle::Parenthesized) ||
          bool(pragma.argument) != (pragma.style != PragmaArgumentStyle::None))
        fail("invalid PRAGMA argument shape", DiagnosticCode::InvalidQueryShape);
      put("PRAGMA ");
      name(pragma.name);
      if (pragma.argument) {
        const bool parens = pragma.style == PragmaArgumentStyle::Parenthesized;
        put(parens ? "(" : " = ");
        auto value = pragma.argument;
        const auto &argument = q.expressions.at(value);
        if (argument.kind == ExprKind::Unary && argument.operands.size() == 1 &&
            (argument.value == "-" || argument.value == "+") &&
            argument.operands.front() &&
            q.expressions.at(argument.operands.front()).kind == ExprKind::Number) {
          // PRAGMA's signed-number production accepts a sign directly before
          // the number. General SQL unary expressions add parentheses.
          put(argument.value);
          value = argument.operands.front();
        } else if (argument.kind != ExprKind::Number && argument.kind != ExprKind::String) {
          fail("PRAGMA argument must be a name or signed number", DiagnosticCode::InvalidQueryShape);
        }
        expr(q, value);
        if (parens) put(")");
      }
      break;
    }
    case StatementKind::Inspect: {
      if (targetExtension == SqlExtension::DuckDb && program.sourceExtension == targetExtension &&
          dialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && program.sourceDialect == dialect && q.inspection) {
        const auto &inspection = *q.inspection;
        if ((inspection.kind != InspectionKind::DuckDbSummarize && inspection.kind != InspectionKind::Describe) ||
            inspection.object != InspectionObject::Table || inspection.full || inspection.extended ||
            inspection.column || inspection.database || inspection.catalog || inspection.pattern || q.where ||
            inspection.target.size() > 3 || (bool(q.source) != inspection.target.empty()) ||
            (q.source && (query(q.source).kind != StatementKind::Select || query(q.source).selectInto)))
          fail("invalid DuckDB inspection source", DiagnosticCode::InvalidQueryShape);
        put(inspectionKindName(inspection.kind));
        put(" ");
        if (q.source) statement(q.source);
        else name(inspection.target);
        break;
      }
      const bool cnosDb = dialectPrinterTraits(dialect).isCnosDbEngine;
      if ((!mysql() && !trino() && !cnosDb) || program.sourceDialect != dialect || !q.inspection)
        fail("inspection statements require the source database's metadata semantics");
      const auto &inspection = *q.inspection;
      if (inspection.object == InspectionObject::Procedure && isDorisGrammar(program.sourceExtension) &&
          (targetExtension != program.sourceExtension || inspection.kind != InspectionKind::CreateDefinition ||
           inspection.target.empty() || inspection.target.size() > 3))
        fail("存储过程定义查询要求保留原数据库方言与完整对象名");
      if (inspection.dorisFunction) {
        const auto &signature = *inspection.dorisFunction;
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || !isDorisGrammar(targetExtension) ||
            targetExtension != program.sourceExtension || inspection.kind != InspectionKind::CreateDefinition ||
            inspection.object != InspectionObject::Function || inspection.target.empty() || inspection.target.size() > 2 ||
            signature.owner.size() > 2 || inspection.full || inspection.extended || inspection.dorisBrief ||
            inspection.scope != InspectionScope::Default || inspection.database || inspection.catalog ||
            !inspection.dorisBaseTable.empty() || (inspection.target.size() == 2 && !signature.owner.empty() &&
            inspection.target.front() != signature.owner.back()))
          fail("函数签名需要保留 Doris 方言及原始数据库限定名", DiagnosticCode::InvalidQueryShape);
        put("SHOW CREATE ");
        if (signature.scope != DorisFunctionScope::Default) {
          put(dorisFunctionScopeName(signature.scope));
          put(" ");
        }
        put("FUNCTION ");
        name(inspection.target);
        put("(");
        separated(signature.arguments, [&](const auto &argument) {
          tick();
          const auto typeName = argument.name.empty() ? std::string{} : asciiUpper(argument.name.front());
          if (!argument.structured && !argument.arrayDimensions &&
              !detail::validDorisSignatureType(typeName, argument))
            fail("无效的函数签名参数类型", DiagnosticCode::InvalidQueryShape);
          type(argument);
        });
        put(")");
        if (!signature.owner.empty()) {
          put(" FROM ");
          name(signature.owner);
        }
        break;
      }
      if (inspection.dorisBrief || !inspection.dorisBaseTable.empty()) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || !isDorisGrammar(targetExtension) ||
            program.sourceExtension != targetExtension || inspection.kind != InspectionKind::CreateDefinition ||
            inspection.scope != InspectionScope::Default || inspection.extended || inspection.full ||
            inspection.ifNotExists || inspection.database || inspection.catalog || inspection.pattern ||
            inspection.target.empty() || inspection.target.size() > 3 ||
            (inspection.dorisBrief && inspection.object != InspectionObject::Table) ||
            (!inspection.dorisBaseTable.empty() && (inspection.object != InspectionObject::MaterializedView ||
                inspection.target.size() != 1 || inspection.dorisBaseTable.size() > 3)))
          fail("简略建表定义和同步物化视图查询需要保留 Doris 方言及原始对象类型", DiagnosticCode::InvalidQueryShape);
      }
      if (inspection.describeAll || inspection.object == InspectionObject::Catalog || inspection.catalog ||
          inspection.catalogLiteral || olapTableJobs(inspection.kind) || olapPartitionListing(inspection.kind)) {
        if (!mysql() || !isOlapExtension(targetExtension) || program.sourceExtension != targetExtension)
          fail("目录和索引查询必须保留源方言");
        if ((inspection.describeAll && (inspection.kind != InspectionKind::Describe ||
              inspection.column || inspection.pattern || inspection.target.empty())) ||
            (inspection.object == InspectionObject::Catalog &&
             ((inspection.kind != InspectionKind::CreateDefinition && inspection.kind != InspectionKind::DorisCatalog) ||
              inspection.target.size() != 1)) ||
            (inspection.catalogLiteral && (inspection.object != InspectionObject::Catalog ||
              targetExtension != SqlExtension::StarRocks)) ||
            (inspection.catalog && (!inspection.database || inspection.target.empty() ||
              inspection.target.size() > 2 ||
              (inspection.kind != InspectionKind::Columns && inspection.kind != InspectionKind::Indexes))) ||
            (inspection.kind == InspectionKind::DorisIndexBuildJobs && !inspection.target.empty()) ||
            (olapTableJobs(inspection.kind) && (!olapShowListing(inspection.kind, targetExtension) ||
              inspection.pattern || inspection.target.size() > 2 || (inspection.database && !inspection.target.empty()))) ||
            (olapPartitionListing(inspection.kind) && (inspection.pattern || inspection.database ||
              inspection.target.empty() || inspection.target.size() > 3)))
          fail("目录或索引检查语句的结构不正确", DiagnosticCode::InvalidQueryShape);
      }
      if (dorisIndexPolicyListing(inspection.kind)) {
        if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
            !inspection.target.empty() || inspection.database || inspection.catalog || inspection.pattern ||
            q.where || !q.orderBy.empty() || q.limit || q.offset || inspection.full || inspection.extended)
          fail("查询倒排索引分析组件需要保留原方言且不接受额外子句");
        put("SHOW ");
        put(inspectionKindName(inspection.kind));
        break;
      }
      if (inspection.kind == InspectionKind::DorisCatalog) {
        if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
            inspection.object != InspectionObject::Catalog || inspection.target.size() != 1)
          fail("SHOW CATALOG 需要 Doris 兼容方言及一个目录名");
        put("SHOW CATALOG ");
        identifier(inspection.target.front());
        break;
      }
      const bool starRocksListing = inspection.kind == InspectionKind::StarRocksMaterializedViews ||
                                    inspection.kind == InspectionKind::StarRocksMaterializedViewJobs;
      if (starRocksListing && (!mysql() || targetExtension != SqlExtension::StarRocks ||
                               program.sourceExtension != targetExtension ||
                               inspection.object != InspectionObject::MaterializedView ||
                               (inspection.database && !inspection.target.empty()) ||
                               (inspection.pattern && inspection.kind == InspectionKind::StarRocksMaterializedViewJobs)))
        fail("invalid StarRocks materialized view inspection or target profile");
      if (mysql() && inspection.object == InspectionObject::MaterializedView &&
          (!isOlapExtension(targetExtension) || targetExtension != program.sourceExtension))
        fail("SHOW CREATE MATERIALIZED VIEW requires the original analytical MySQL profile");
      if (cnosDb) {
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else {
          put("SHOW "); put(inspectionKindName(inspection.kind));
        }
        break;
      }
      if (trino()) {
        if (targetExtension == SqlExtension::PrestoSql &&
            ((inspection.kind == InspectionKind::Functions && !inspection.target.empty()) ||
             (inspection.kind == InspectionKind::CreateDefinition && inspection.object == InspectionObject::Function) ||
             (inspection.kind == InspectionKind::Grants && inspection.object == InspectionObject::Schema)))
          fail("PrestoSQL 350 lacks this form of metadata inspection", DiagnosticCode::UnsupportedVersion);
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); name(inspection.target);
          break;
        }
        put("SHOW ");
        put(inspectionKindName(inspection.kind));
        if (inspection.kind == InspectionKind::CreateDefinition) {
          put(" "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (inspection.kind == InspectionKind::TableStatistics) {
          put(" FOR ");
          if (q.source) { put("("); statement(q.source); put(")"); }
          else name(inspection.target);
        } else if (inspection.kind == InspectionKind::Grants && !inspection.target.empty()) {
          put(" ON "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (!inspection.target.empty()) {
          put(" FROM "); name(inspection.target);
        }
        if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
        if (inspection.escape) { put(" ESCAPE "); expr(q, inspection.escape); }
        break;
      }
      if (inspection.kind == InspectionKind::DdlStatus ||
          inspection.kind == InspectionKind::DdlJobs) {
        if (!dialectPrinterTraits(dialect).isTiDbEngine) fail("ADMIN SHOW DDL requires TiDB");
        put(inspectionKindName(inspection.kind));
        if (inspection.jobCount) put(" " + std::to_string(*inspection.jobCount));
        if (q.where) { put(" WHERE "); expr(q, q.where); }
        break;
      }
      if (inspection.kind == InspectionKind::Warnings || inspection.kind == InspectionKind::Errors) {
        if (!inspection.diagnosticOptions || (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
          fail("diagnostic inspection requires native MySQL or MariaDB diagnostics");
        const auto &options = *inspection.diagnosticOptions;
        if ((options.countOnly && options.count) || (options.offset && !options.count))
          fail("invalid diagnostic inspection limit", DiagnosticCode::InvalidQueryShape);
        put(options.countOnly ? "SHOW COUNT(*) " : "SHOW ");
        put(inspectionKindName(inspection.kind));
        if (options.count) {
          put(" LIMIT ");
          if (options.offset) {
            put(std::to_string(*options.offset));
            put(", ");
          }
          put(std::to_string(*options.count));
        }
        break;
      }
      if (inspection.kind == InspectionKind::Describe) {
        put("DESCRIBE "); name(inspection.target);
        if (inspection.describeAll) put(" ALL");
        if (inspection.column) { put(" "); identifier(*inspection.column); }
        if (inspection.pattern) { put(" "); expr(q, inspection.pattern); }
        break;
      }
      if (const auto replication = mysqlReplicationInspectionName(inspection.kind, inspection.legacyReplicationTerminology)) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceExtension != SqlExtension::None)
          fail("replication inspection requires native MySQL");
        put("SHOW ");
        put(replication);
        if (inspection.replicationChannel) {
          if (inspection.kind != InspectionKind::ReplicaStatus)
            fail("FOR CHANNEL requires replica status", DiagnosticCode::InvalidQueryShape);
          put(" FOR CHANNEL ");
          literal(*inspection.replicationChannel);
        }
        break;
      }
      put("SHOW ");
      if (inspection.dorisBrief) put("BRIEF ");
      if (inspection.extended) put("EXTENDED ");
      if (inspection.full) put("FULL ");
      if (inspection.scope == InspectionScope::Global) put("GLOBAL ");
      if (inspection.scope == InspectionScope::Session) put("SESSION ");
      put(inspectionKindName(inspection.kind));
      if (inspection.kind == InspectionKind::CreateDefinition) {
        put(" "); put(inspectionObjectName(inspection.object));
        if (inspection.ifNotExists) put(" IF NOT EXISTS");
        put(" ");
        if (inspection.catalogLiteral) literal(inspection.target.front());
        else name(inspection.target);
        if (!inspection.dorisBaseTable.empty()) {
          put(" ON ");
          name(inspection.dorisBaseTable);
        }
      } else if (!inspection.target.empty()) { put(" FROM "); name(inspection.target); }
      if (inspection.database) {
        put(" FROM ");
        if (inspection.catalog) { identifier(*inspection.catalog); put("."); }
        identifier(*inspection.database);
      }
      if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      if (starRocksListing || olapTableJobs(inspection.kind) || olapPartitionListing(inspection.kind) ||
          (targetExtension == SqlExtension::StarRocks && olapShowListing(inspection.kind, targetExtension))) {
        order(q);
        if (q.offset && !q.limit) fail("SHOW 语句中的 OFFSET 需要 LIMIT");
        pagination(q);
      }
      break;
    }
    case StatementKind::Merge:
      merge(q);
      break;
    case StatementKind::Call:
      if (const auto &call = q.ext().oracleCollectionProcedure) {
        const auto &method = nativeOracleCollectionMethod(call->method, true);
        if (!call->receiver || call->receiver >= options.localNames.size() ||
            options.localNames[call->receiver].name.empty())
          fail("unbound collection receiver in target backend", DiagnosticCode::InvalidQueryShape);
        const auto &receiver = options.localNames[call->receiver];
        put("CALL ");
        if (!receiver.scope.empty()) {
          identifier(receiver.scope);
          put(".");
        }
        identifier(receiver.name);
        put(".");
        put(method.name);
        put("(");
        separated(q.arguments, [&](auto argument) { expr(q, argument); });
        put(")");
        break;
      }
      if (dialectPrinterTraits(program.sourceDialect).isFirebirdEngine || firebird()) {
        if (!firebird() || !dialectPrinterTraits(program.sourceDialect).isFirebirdEngine)
          fail("Firebird EXECUTE PROCEDURE requires a matching output parameter policy");
        if (q.routine.empty() || q.routine.size() > 2)
          fail("invalid Firebird procedure name", DiagnosticCode::InvalidQueryShape);
        put("EXECUTE PROCEDURE ");
        name(q.routine);
        if (!q.arguments.empty()) {
          put("(");
          separated(q.arguments, [&](auto id) { expr(q, id); });
          put(")");
        }
      } else if (q.ext().sqlServerExecute) {
        if (!mssql() || program.sourceDialect != dialect)
          fail("EXECUTE requires SQL Server module and return-value semantics");
        const auto &execute = *q.ext().sqlServerExecute;
        put("EXEC ");
        if (execute.returnStatus) {
          expr(q, execute.returnStatus);
          put(" = ");
        }
        if (execute.dynamic) {
          const auto &dynamic = *execute.dynamic;
          put("(");
          for (std::size_t i = 0; i < dynamic.command.size(); ++i) {
            if (i) put(" + ");
            expr(q, dynamic.command[i]);
          }
          if (!q.arguments.empty()) {
            put(", ");
            separated(q.arguments, [&](auto id) { expr(q, id); });
          }
          put(")");
          if (dynamic.principalKind != SqlServerExecutionPrincipal::None) {
            put(dynamic.principalKind == SqlServerExecutionPrincipal::User ? " AS USER = " : " AS LOGIN = ");
            expr(q, dynamic.principal);
          }
          if (dynamic.linkedServer) {
            put(" AT ");
            identifier(*dynamic.linkedServer);
          }
        } else if (execute.moduleVariable) {
          expr(q, execute.moduleVariable);
        } else {
          if (q.routine.empty() || q.routine.front().empty() || q.routine.back().empty())
            fail("missing EXECUTE module name", DiagnosticCode::InvalidQueryShape);
          for (std::size_t i = 0; i < q.routine.size(); ++i) {
            if (i) put(".");
            if (!q.routine[i].empty()) identifier(q.routine[i]);
          }
        }
        if (!execute.dynamic && !q.arguments.empty()) {
          put(" ");
          separated(q.arguments, [&](auto id) { expr(q, id); });
        }
        if (execute.recompile) put(" WITH RECOMPILE");
        if (execute.resultSets != SqlServerResultSets::Default) {
          put(execute.recompile ? ", RESULT SETS " : " WITH RESULT SETS ");
          if (execute.resultSets == SqlServerResultSets::None) put("NONE");
          else if (execute.resultSets == SqlServerResultSets::Undefined) put("UNDEFINED");
          else {
            if (!execute.resultDefinitions || execute.resultDefinitions->empty())
              fail("EXECUTE result definitions are missing", DiagnosticCode::InvalidQueryShape);
            put("(");
            separated(*execute.resultDefinitions, [&](const auto &definition) {
              if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
                if (columns->empty()) fail("an EXECUTE result set requires at least one column", DiagnosticCode::InvalidQueryShape);
                put("(");
                separated(*columns, [&](const SqlServerResultColumn &column) {
                  identifier(column.name);
                  put(" ");
                  type(column.type);
                  if (column.collation) { put(" COLLATE "); put(collationName({*column.collation})); }
                  if (column.nullable) put(*column.nullable ? " NULL" : " NOT NULL");
                });
                put(")");
              } else if (const auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
                put(reference->kind == SqlServerResultReference::Kind::Object ? "AS OBJECT " : "AS TYPE ");
                const auto &name = reference->name;
                if (name.empty() || name.front().empty() || name.back().empty())
                  fail("missing EXECUTE result reference name", DiagnosticCode::InvalidQueryShape);
                for (std::size_t i = 0; i < name.size(); ++i) {
                  if (i) put(".");
                  if (!name[i].empty()) identifier(name[i]);
                }
              } else {
                put("AS FOR XML");
              }
            });
            put(")");
          }
        }
      } else {
        if (q.ext().damengCall) {
          if (!oracle() || !dameng() || program.sourceDialect != dialect || program.sourceExtension != targetExtension)
            fail("Dameng module calls require matching native invocation semantics");
          if (q.routine.empty() || q.routine.size() > 3 || (!q.ext().damengCall->parenthesized &&
              (!q.arguments.empty() || (!q.ext().damengCall->explicitCall && q.routine.size() == 1 && !q.ext().oracleRoutineLink))))
            fail("invalid Dameng module invocation", DiagnosticCode::InvalidQueryShape);
        }
        if (!q.ext().damengCall || q.ext().damengCall->explicitCall) put("CALL ");
        name(q.routine);
        if (q.ext().oracleRoutineLink) {
          if (!oracle() || (targetExtension != SqlExtension::None && !dameng()) || program.sourceDialect != dialect ||
              program.sourceExtension != targetExtension || q.routine.empty() || q.routine.size() > 3 ||
              q.ext().oracleRoutineLink->name.empty())
            fail("remote procedures require matching native database link semantics");
          put("@");
          identifier(q.ext().oracleRoutineLink->name);
        }
        if (q.ext().damengCall && !q.ext().damengCall->parenthesized) break;
        put("(");
        separated(q.arguments, [&](auto id) { expr(q, id); });
        put(")");
      }
      break;
    case StatementKind::Select:
      select(q, outerLocks, into);
      break;
    case StatementKind::Insert:
      insert(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::Update:
      update(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::Delete:
      deleteStatement(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::RefreshMaterializedView: {
      if (q.ddl && q.ddl->olap && q.ddl->olap->view) {
        starRocksView(q, *q.ddl);
        break;
      }
      if (trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) && q.ddl && !q.ddl->postgresRefresh &&
          q.ddl->object == ObjectKind::MaterializedView) {
        put("REFRESH MATERIALIZED VIEW ");
        name(q.ddl->name);
        break;
      }
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ddl || !q.ddl->postgresRefresh || q.ddl->object != ObjectKind::MaterializedView)
        fail("REFRESH MATERIALIZED VIEW requires native PostgreSQL materialization semantics");
      const auto &refresh = *q.ddl->postgresRefresh;
      if (refresh.concurrently && refresh.withData == false)
        fail("CONCURRENTLY cannot be combined with WITH NO DATA", DiagnosticCode::InvalidQueryShape);
      put("REFRESH MATERIALIZED VIEW ");
      if (refresh.concurrently) put("CONCURRENTLY ");
      name(q.ddl->name);
      if (refresh.withData) put(*refresh.withData ? " WITH DATA" : " WITH NO DATA");
      break;
    }
    case StatementKind::SqlServerDeclareScalar: {
      if (!mssql() || dialect != program.sourceDialect || !q.ext().sqlServerScalarDeclarations ||
          q.ext().sqlServerScalarDeclarations->size() != q.arguments.size() || q.arguments.empty())
        fail("scalar declarations require Transact-SQL batch semantics");
      put("DECLARE ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        if (i) put(", ");
        const auto &declaration = (*q.ext().sqlServerScalarDeclarations)[i];
        parameter(declaration.binding.variable.name);
        put(" ");
        type(declaration.type);
        if (q.arguments[i]) {
          put(" = ");
          expr(q, q.arguments[i]);
        }
      }
      break;
    }
    case StatementKind::SqlServerAssignScalar: {
      if (!q.ext().sqlServerScalarAssignment || q.arguments.size() != 1 || !q.arguments.front())
        fail("scalar assignments require Transact-SQL batch semantics");
      put("SET ");
      sqlServerAssignmentHead(*q.ext().sqlServerScalarAssignment);
      expr(q, q.arguments.front());
      if (q.ext().sqlServerScalarAssignment->operation == SqlServerScalarOperator::XmlModify) put(")");
      break;
    }
    case StatementKind::DeclareTableVariable: {
      if (!mssql() || dialect != program.sourceDialect || !q.ddl || q.ddl->name.size() != 1 ||
          q.ddl->definitions.empty())
        fail("a table variable declaration requires Transact-SQL batch semantics");
      put("DECLARE ");
      parameter(q.ddl->name.front());
      put(" TABLE ");
      sqlServerLocalTableDefinition(q, *q.ddl);
      break;
    }
  default: return StmtDispatch::Unhandled;
  }
  return StmtDispatch::Handled;
}

} // namespace quesail::sql::compiler::printer_detail
