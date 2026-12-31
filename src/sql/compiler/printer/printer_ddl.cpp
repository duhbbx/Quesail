#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "printer_ddl_internal.hpp"

namespace quesail::sql::compiler::printer_detail {

void Printer::sqlServerPermission(const ModelStatement &q) {
  if (!mssql() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
    fail("SQL Server permission changes require the native authorization hierarchy");
  const auto &command = *q.ext().sqlServerPermission;
  if (command.permissions.empty() || command.principals.empty())
    fail("missing SQL Server permissions or principals", DiagnosticCode::InvalidQueryShape);
  const bool revoke = q.kind == StatementKind::Revoke;
  if (revoke) put(command.grantOptionFor ? "REVOKE GRANT OPTION FOR " : "REVOKE ");
  else put(q.kind == StatementKind::Grant ? "GRANT " : "DENY ");
  const auto writeColumns = [&](const auto &columns) {
    if (columns.empty()) return;
    put(" (");
    separated(columns, [&](const auto &column) { identifier(column); });
    put(")");
  };
  separated(command.permissions, [&](const auto &permission) {
    if (!sqlServerPermissionPhrase(permission.name))
      fail("invalid SQL Server permission name", DiagnosticCode::InvalidQueryShape);
    put(permission.name);
    if (permission.privilegesSpelling) put(" PRIVILEGES");
    writeColumns(permission.columns);
  });
  if (!command.target.empty()) {
    put(" ON ");
    if (command.explicitSecurable) {
      const auto scope = sqlServerSecurableName(command.securable);
      if (scope.empty()) fail("invalid SQL Server securable kind", DiagnosticCode::InvalidQueryShape);
      put(scope);
      put("::");
    }
    name(command.target);
    writeColumns(command.targetColumns);
  }
  put(revoke && !command.revokeTo ? " FROM " : " TO ");
  separated(command.principals, [&](const auto &principal) {
    switch (principal.kind) {
    case SqlServerPrincipalKind::Named:
      if (!principal.name) fail("missing SQL Server principal name", DiagnosticCode::InvalidQueryShape);
      identifier(*principal.name);
      break;
    case SqlServerPrincipalKind::Public: put("PUBLIC"); break;
    case SqlServerPrincipalKind::Null: put("NULL"); break;
    }
  });
  if (command.grantOption) put(" WITH GRANT OPTION");
  if (command.cascade) put(" CASCADE");
  if (command.asPrincipal) {
    put(" AS ");
    identifier(*command.asPrincipal);
  }
}
void Printer::ddl(const ModelStatement &q) {
  if (q.ddl && q.ddl->olap && q.ddl->olap->view) {
    starRocksView(q, *q.ddl);
    return;
  }
  if (q.ddl && q.ddl->sqlServerSelectInto) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || program.sourceExtension != SqlExtension::None)
      fail("SQL Server SELECT INTO requires native table creation semantics");
    if (q.kind != StatementKind::Create || q.ddl->object != ObjectKind::Table ||
        !q.source || query(q.source).kind != StatementKind::Select)
      fail("invalid SELECT INTO source or target", DiagnosticCode::InvalidQueryShape);
    statement(q.source, 0, &*q.ddl);
    return;
  }
  if (const auto &partition = q.ext().sqlServerPartitionDdl) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("partition functions and schemes require native SQL Server storage semantics");
    using Action = SqlServerPartitionAction;
    put(q.kind == StatementKind::Create ? "CREATE " : q.kind == StatementKind::Alter ? "ALTER " : "DROP ");
    put(sqlServerPartitionSchemeAction(partition->action) ? "PARTITION SCHEME " : "PARTITION FUNCTION ");
    identifier(partition->name);
    switch (partition->action) {
      case Action::CreateFunction:
        put(" (");
        type(*partition->parameterType);
        if (partition->collation) {
          put(" COLLATE ");
          identifier(*partition->collation);
        }
        put(") AS RANGE");
        if (partition->rangeRight) put(*partition->rangeRight ? " RIGHT" : " LEFT");
        put(" FOR VALUES (");
        separated(partition->boundaries, [&](auto boundary) { expr(q, boundary); });
        put(")");
        break;
      case Action::CreateScheme:
        put(" AS PARTITION ");
        identifier(*partition->function);
        put(partition->allFilegroups ? " ALL TO (" : " TO (");
        separated(partition->filegroups, [&](const auto &filegroup) { identifier(filegroup); });
        put(")");
        break;
      case Action::SplitFunction:
      case Action::MergeFunction:
        put(partition->action == Action::SplitFunction ? "() SPLIT RANGE (" : "() MERGE RANGE (");
        expr(q, partition->boundaries.front());
        put(")");
        break;
      case Action::NextUsed:
        put(" NEXT USED");
        if (!partition->filegroups.empty()) {
          put(" ");
          identifier(partition->filegroups.front());
        }
        break;
      case Action::DropFunction:
      case Action::DropScheme:
        break;
    }
    return;
  }
  if (q.ddl && q.ddl->teradataCtas)
    fail("Teradata CTAS requires native table-copy semantics");
  if (q.ddl && (q.ddl->trino ||
      (program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) && q.ddl->object == ObjectKind::MaterializedView))) {
    trinoDdl(q, *q.ddl);
    return;
  }
  if (q.ddl && q.ddl->duckDbMacro) {
    duckDbMacro(q, *q.ddl);
    return;
  }
  if (q.ext().sqlServerTriggerMode) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("trigger control requires native Transact-SQL");
    const auto &mode = *q.ext().sqlServerTriggerMode;
    put(mode.enabled ? "ENABLE TRIGGER " : "DISABLE TRIGGER ");
    if (mode.names.empty()) put("ALL");
    else separated(mode.names, [&](const auto &trigger) { name(trigger); });
    put(" ON ");
    switch (mode.scope) {
    case SqlServerTriggerScope::Database: put("DATABASE"); break;
    case SqlServerTriggerScope::Server: put("ALL SERVER"); break;
    case SqlServerTriggerScope::Relation: name(mode.relation); break;
    }
    return;
  }
  if (q.ext().oracleRoutineAlter) {
    const auto &alter = *q.ext().oracleRoutineAlter;
    const bool dmTrigger = program.sourceExtension == SqlExtension::Dameng && alter.object == OracleRoutineObject::Trigger;
    if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension ||
        (program.sourceExtension != SqlExtension::None && !dmTrigger))
      fail("Oracle routine compilation requires its native target");
    if (q.kind != StatementKind::Alter || alter.name.empty() || alter.name.size() > 2 ||
        (int(alter.compile) + int(alter.editionable.has_value()) + int(alter.triggerEnabled.has_value())) != 1 ||
        (alter.triggerEnabled && alter.object != OracleRoutineObject::Trigger) ||
        (alter.part != OraclePackageCompilePart::Default && alter.object != OracleRoutineObject::Package) ||
        (!alter.compile && (alter.debug || alter.reuseSettings || !alter.settings.empty())))
      fail("invalid Oracle routine ALTER model", DiagnosticCode::InvalidQueryShape);
    put("ALTER ");
    put(oracleRoutineObjectName(alter.object));
    put(alter.ifExists ? " IF EXISTS " : " ");
    name(alter.name);
    if (alter.triggerEnabled) {
      put(*alter.triggerEnabled ? " ENABLE" : " DISABLE");
      return;
    }
    if (alter.editionable) {
      put(*alter.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      return;
    }
    put(alter.debug ? " COMPILE DEBUG" : " COMPILE");
    if (const auto part = oraclePackageCompilePartName(alter.part); !part.empty()) {
      put(" ");
      put(part);
    }
    std::unordered_set<std::string> seen;
    for (const auto &setting : alter.settings) {
      tick();
      if (const auto error = validateOracleCompilerSetting(setting))
        fail(*error, DiagnosticCode::InvalidQueryShape);
      if (!seen.insert(setting.parameter).second)
        fail("duplicate Oracle PL/SQL compiler setting", DiagnosticCode::InvalidQueryShape);
      put(" ");
      put(setting.parameter);
      put(" = ");
      if (setting.kind == OracleSessionValueKind::String) literal(setting.value);
      else put(setting.value);
    }
    if (alter.reuseSettings) put(" REUSE SETTINGS");
    return;
  }
  if (!q.ddl)
    fail("DDL statement has no typed definition",
         DiagnosticCode::InvalidQueryShape);
  const auto &d = *q.ddl;
  if (const auto error = mysql_array_index::algorithmError(d)) fail(error->message, error->code);
  if (d.snowflakeClone) fail("Snowflake CLONE requires the original statement");
  if (d.hsqlDbTemporal) fail("HyperSQL system-versioned DDL requires the original statement");
  if (d.verticaProjection) fail("Vertica projection DDL requires the original statement");
  if (d.db2BusinessPeriod && (!db2() || targetExtension != SqlExtension::None))
    fail("Db2 BUSINESS_TIME period declarations require native application-time semantics");
  if ((!d.sqlServerLocalIndexes.empty() || d.sqlServerMemoryOptimization) && (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer)))
    fail("inline indexes on table types require native Transact-SQL");
  if (d.postgresNamespace) {
    postgresNamespace(q, d);
    return;
  }
  if (const auto &space = d.mySqlTablespace) {
    if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
      fail("InnoDB tablespace DDL requires the native MySQL storage model");
    put(q.kind == StatementKind::Create ? "CREATE " : q.kind == StatementKind::Alter ? "ALTER " : "DROP ");
    if (space->undo) put("UNDO ");
    put("TABLESPACE ");
    identifier(d.name.front());
    if (space->file) { put(" ADD DATAFILE "); literal(*space->file); }
    if (space->renamed) { put(" RENAME TO "); identifier(*space->renamed); }
    if (space->active) put(*space->active ? " SET ACTIVE" : " SET INACTIVE");
    if (space->autoextend) put(" AUTOEXTEND_SIZE=" + std::to_string(*space->autoextend));
    if (space->blockSize) put(" FILE_BLOCK_SIZE=" + std::to_string(*space->blockSize));
    if (space->encrypted) put(*space->encrypted ? " ENCRYPTION='Y'" : " ENCRYPTION='N'");
    if (space->comment) { put(" COMMENT="); literal(*space->comment); }
    if (space->engineAttribute) { put(" ENGINE_ATTRIBUTE="); literal(*space->engineAttribute); }
    if (space->waitWritten) put(" WAIT");
    if (space->engineWritten) put(" ENGINE=InnoDB");
    return;
  }
  if (const auto &move = d.postgresTablespaceMove) {
    if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
      fail("moving tables in a tablespace requires native PostgreSQL");
    put("ALTER TABLE ALL IN TABLESPACE ");
    identifier(move->from);
    if (!move->owners.empty()) {
      put(" OWNED BY ");
      separated(move->owners, [&](const auto &role) {
        if (role.name) identifier(*role.name);
        else put(postgresRoleReferenceName(role.kind));
      });
    }
    put(" SET TABLESPACE ");
    identifier(move->to);
    if (move->nowait) put(" NOWAIT");
    return;
  }
  if (oracle() && (d.ifExists || d.ifNotExists) && !oracleExistenceGuardObject(d.object))
    fail("Oracle has no existence guard for this object");
  if (d.oracleView && (!oracle() || (targetExtension != SqlExtension::None && !dameng()) ||
                       program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension))
    fail("Oracle view definition or maintenance requires its native target");
  if (d.oracleIndex) {
    if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != SqlExtension::None)
      fail("Oracle physical index clauses require their native target");
    if (q.kind == StatementKind::Alter) {
      const auto &index = *d.oracleIndex;
      put(d.ifExists ? "ALTER INDEX IF EXISTS " : "ALTER INDEX ");
      name(d.name);
      if (index.operation != OracleIndexOperation::Attributes) {
        put(" ");
        put(oracleIndexOperationName(index.operation));
      }
      if (index.partition) {
        put(index.subpartition ? " SUBPARTITION " : " PARTITION ");
        identifier(*index.partition);
      }
      if (index.rename) {
        put(" ");
        identifier(*index.rename);
      }
      oracleIndexOptions(index);
      return;
    }
  }
  const auto waitAtLowPriority = [&](const SqlServerIndexWait &value) {
    put("WAIT_AT_LOW_PRIORITY (MAX_DURATION = " + std::to_string(value.duration));
    if (value.minutes) put(" MINUTES");
    put(", ABORT_AFTER_WAIT = ");
    put(sqlServerIndexWaitAbortName(value.abort));
    put(")");
  };
  if (const auto &action = d.sqlServerTableSwitch) {
    if (!mssql() || targetExtension != SqlExtension::None ||
        !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
      fail("ALTER TABLE SWITCH requires native SQL Server partition semantics");
    put("ALTER TABLE ");
    name(d.name, true);
    if (action->sourcePartition) {
      put(" SWITCH PARTITION ");
      expr(q, action->sourcePartition);
      put(" TO ");
    } else put(" SWITCH TO ");
    name(action->target, true);
    if (action->targetPartition) {
      put(" PARTITION ");
      expr(q, action->targetPartition);
    }
    if (action->wait) {
      put(" WITH (");
      waitAtLowPriority(*action->wait);
      put(")");
    }
    return;
  }
  if (d.sqlServerAlterIndex) {
    if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer))
      fail("SQL Server index maintenance requires an explicit target deployment policy");
    if (q.kind != StatementKind::Alter || d.object != ObjectKind::Index ||
        d.name.size() > 1 || d.indexedTable.empty() || d.indexedTable.size() > 3)
      fail("invalid SQL Server ALTER INDEX model", DiagnosticCode::InvalidQueryShape);
    const auto &action = *d.sqlServerAlterIndex;
    put("ALTER INDEX ");
    if (d.name.empty()) put("ALL");
    else name(d.name);
    put(" ON ");
    name(d.indexedTable, true);
    put(" ");
    put(sqlServerIndexActionName(action.action));
    if (action.allPartitions) put(" PARTITION = ALL");
    else if (action.partition) {
      put(" PARTITION = ");
      expr(q, action.partition);
    }
    if (!action.options.empty()) {
      put(action.action == SqlServerIndexAction::Set ? " (" : " WITH (");
      separated(action.options, [&](const auto &option) {
        poll();
        if (option.kind == SqlServerIndexOptionKind::WaitAtLowPriority) {
          if (!option.wait) fail("missing index wait options", DiagnosticCode::InvalidQueryShape);
          waitAtLowPriority(*option.wait);
          return;
        }
        put(sqlServerIndexOptionName(option.kind));
        put(" = ");
        if (const auto *toggle = std::get_if<bool>(&option.value)) put(*toggle ? "ON" : "OFF");
        else if (const auto *number = std::get_if<unsigned>(&option.value)) put(std::to_string(*number));
        else put(sqlServerIndexCompressionName(std::get<SqlServerIndexCompression>(option.value)));
        if (option.minutes) put(" MINUTES");
        if (option.wait) {
          put(" (");
          waitAtLowPriority(*option.wait);
          put(")");
        }
        if (!option.partitions.empty()) {
          put(" ON PARTITIONS (");
          separated(option.partitions, [&](const auto &partition) {
            poll();
            put(std::to_string(partition.first));
            if (partition.second) put(" TO " + std::to_string(*partition.second));
          });
          put(")");
        }
      });
      put(")");
    }
    return;
  }
  if ((d.olap && (!isOlapExtension(targetExtension) || targetExtension != program.sourceExtension ||
                 program.sourceDialect != dialect || q.kind != StatementKind::Create ||
                 d.object != ObjectKind::Table || d.olap->view)) ||
      d.tabletCount || !d.yugabyteSplitPoints.empty())
    fail("target has no proven mapping for the distributed layout");
  const auto routine = d.object == ObjectKind::Function || d.object == ObjectKind::Procedure ||
                       d.object == ObjectKind::Routine;
  if (routine && (dialect != program.sourceDialect || (q.kind != StatementKind::Drop &&
                  (q.kind != StatementKind::Comment || !pg()))))
    fail("routine DDL requires an explicit target routine identity and dependency policy");
  const auto routineIdentity = [&](std::size_t index) {
    if (!routine) return;
    if (index >= d.routineIdentities.size())
      fail("missing routine target identity", DiagnosticCode::InvalidQueryShape);
    if (const auto &signature = d.routineIdentities[index]) postgresRoutineIdentity(*signature);
  };
  if (mssql() && d.object==ObjectKind::Sequence) {
    if (d.name.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
    for (const auto &target:d.names)
      if (target.size()>2) fail("SQL Server sequence names permit only a schema qualifier");
  }
  if (d.object==ObjectKind::LoadableFunction) {
    if (dialect!=program.sourceDialect || (dialect!=referenceEngineDialect(CoreReferenceEngine::MySql) && dialect!=referenceEngineDialect(CoreReferenceEngine::MariaDb)))
      fail("loadable functions require a target library and deployment mapping");
    if (!d.hasExt<MySqlLoadableFunction>() || d.name.size()!=1 || q.kind!=StatementKind::Create ||
        (d.orReplace && (dialect!=referenceEngineDialect(CoreReferenceEngine::MariaDb) || d.ifNotExists)))
      fail("invalid loadable function DDL",DiagnosticCode::InvalidQueryShape);
    const auto &function=*d.getExt<MySqlLoadableFunction>();
    const std::string_view result=mysqlLoadableResultName(function.result);
    if (result.empty()) fail("invalid loadable function result",DiagnosticCode::InvalidQueryShape);
    put("CREATE ");
    if (d.orReplace) put("OR REPLACE ");
    if (function.aggregate) put("AGGREGATE ");
    put("FUNCTION ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" RETURNS ");
    put(result);
    put(" SONAME ");
    literal(function.library);
    return;
  }
  if (d.virtualTable) {
    if (!sqlite() || program.sourceDialect != dialect)
      fail("CREATE VIRTUAL TABLE requires the original SQLite dialect");
    const auto &module = *d.virtualTable;
    if (q.kind != StatementKind::Create || d.object != ObjectKind::Table || d.name.empty() ||
        d.name.size() > 2 || module.module.empty() || (!module.argumentList && !module.arguments.empty()) ||
        q.source || !d.definitions.empty() || !d.constraints.empty() || !d.likeTable.empty() || d.orReplace ||
        d.temporary || d.unlogged || d.unique || d.partition)
      fail("invalid SQLite virtual table definition", DiagnosticCode::InvalidQueryShape);
    put("CREATE VIRTUAL TABLE ");
    if (d.ifNotExists) put("IF NOT EXISTS ");
    name(d.name);
    put(" USING ");
    identifier(module.module);
    if (module.argumentList) {
      put("(");
      separated(module.arguments, [&](const auto &argument) {
        poll();
        if (argument.payload.size() > options.maxBytes - sql.size())
          fail("generated SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
        if (const auto error = validateVirtualTableArgument(argument.payload, options.shouldStop))
          fail(error->message, error->code);
        put(argument.payload);
      });
      put(")");
    }
    return;
  }
  auto object = [&] {
    if (d.object == ObjectKind::TableGroup &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseTableGroup))
      fail("target does not support OceanBase TABLEGROUP");
    if (d.object == ObjectKind::Type &&
        ((!mssql() && !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PostgresUserTypes)) ||
         program.sourceDialect != dialect || program.sourceExtension != targetExtension))
      fail("user-defined types require a source-compatible target");
    if (d.postgresForeignTable) {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          d.object != ObjectKind::Table)
        fail("foreign tables require PostgreSQL remote table and constraint semantics");
      put("FOREIGN ");
    }
    put(objectKindName(d.object));
  };
  auto behavior = [&](DropBehavior b) {
    switch (b) {
    case DropBehavior::Default:
      break;
    case DropBehavior::Cascade:
      put(" CASCADE");
      break;
    case DropBehavior::Restrict:
      put(" RESTRICT");
      break;
    case DropBehavior::CascadeConstraints:
      put(" CASCADE CONSTRAINTS");
      break;
    }
  };
  const auto indexVisibility = [&](const CockroachIndexSyntax &index) {
    const auto phrase = cockroachVisibilityName(index.visibility);
    if (phrase.empty()) fail("无效的索引可见性", DiagnosticCode::InvalidQueryShape);
    put(" ");
    put(phrase);
    if (index.visibility == CockroachVisibility::Fraction) {
      if (!cockroachVisibilityFraction(index.fraction))
        fail("CockroachDB 索引可见比例无效", DiagnosticCode::InvalidQueryShape);
      put(" ");
      put(index.fraction);
    }
  };
  if (const auto &index = d.cockroachIndex; index && q.kind != StatementKind::Create) {
    const bool drop = q.kind == StatementKind::Drop;
    const bool comment = q.kind == StatementKind::Comment;
    const bool alter = q.kind == StatementKind::Alter;
    if (!pg() || targetExtension != SqlExtension::CockroachDb || program.sourceExtension != targetExtension ||
        program.sourceDialect != dialect || d.object != ObjectKind::Index || (!drop && !comment && !alter))
      fail("目标方言无法保留 CockroachDB 索引操作");
    if (index->targets.empty() || index->targets.size() != (drop ? d.names.size() : 1u) ||
        (!alter && (index->renameTo || index->visibility != CockroachVisibility::Default)) ||
        (drop && d.dropBehavior == DropBehavior::CascadeConstraints) ||
        (!drop && d.postgresIndexConcurrently) ||
        (comment && (d.ifExists || !d.commentValue)) ||
        (alter && bool(index->renameTo) == (index->visibility != CockroachVisibility::Default)))
      fail("CockroachDB 索引目标或操作不一致", DiagnosticCode::InvalidQueryShape);
    put(drop ? "DROP INDEX " : comment ? "COMMENT ON INDEX " : "ALTER INDEX ");
    if (d.postgresIndexConcurrently) put("CONCURRENTLY ");
    if (d.ifExists) put("IF EXISTS ");
    for (std::size_t i = 0; i < index->targets.size(); ++i) {
      tick();
      if (i) put(", ");
      const auto &owner = index->targets[i].owner;
      const auto &indexName = drop ? d.names[i] : d.name;
      if (indexName.empty() || indexName.size() > 3 || owner.size() > 3 ||
          (!owner.empty() && indexName.size() != 1))
        fail("无效的限定索引名", DiagnosticCode::InvalidQueryShape);
      if (!owner.empty()) {
        name(owner);
        put("@");
      }
      name(indexName);
    }
    if (drop) behavior(d.dropBehavior);
    else if (comment) {
      put(" IS ");
      expr(q, d.commentValue);
    } else if (index->renameTo) {
      put(" RENAME TO ");
      identifier(*index->renameTo);
    } else indexVisibility(*index);
    return;
  }
  const bool alterPgView = q.kind == StatementKind::Alter && d.object == ObjectKind::View &&
      dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile;
  if (alterPgView && (!pg() || targetExtension != SqlExtension::None))
    fail("ALTER VIEW 需要原生 PostgreSQL 目标");
  const auto emitPgViewOptions = [&](bool altering) {
    const auto &options = *d.postgresViewOptions;
    if (!pg() || targetExtension != SqlExtension::None || d.object != ObjectKind::View)
      fail("视图安全与检查选项需要 PostgreSQL 目标");
    if (!options.reset.empty()) {
      if (!altering || options.securityBarrier || options.securityInvoker || options.check)
        fail("RESET 不能与设置视图选项混用", DiagnosticCode::InvalidQueryShape);
      put(" RESET (");
      separated(options.reset, [&](auto key) { put(pgViewOptionName(key)); });
      put(")");
      return;
    }
    put(altering ? " SET (" : " WITH (");
    bool comma = false;
    const auto emitOption = [&](PgViewOptionKey key, std::string_view value) {
      if (comma) put(", ");
      put(pgViewOptionName(key));
      put(" = ");
      put(value);
      comma = true;
    };
    if (options.securityBarrier)
      emitOption(PgViewOptionKey::Barrier, *options.securityBarrier ? "true" : "false");
    if (options.securityInvoker)
      emitOption(PgViewOptionKey::Invoker, *options.securityInvoker ? "true" : "false");
    if (options.check)
      emitOption(PgViewOptionKey::Check, *options.check == PgViewCheck::Local ? "local" : "cascaded");
    if (!comma) fail("视图选项不能为空", DiagnosticCode::InvalidQueryShape);
    put(")");
  };
  const bool redefiningView = q.kind == StatementKind::Alter && d.object == ObjectKind::View && q.source;
  if (redefiningView || d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) {
    if (dialect != program.sourceDialect)
      fail("native view definition requires an explicit target deployment policy");
    if (d.object != ObjectKind::View || !q.source ||
        ((d.sqlServerCreateOrAlter || !d.sqlServerViewAttributes.empty()) && !mssql()) ||
        (d.sqlServerCreateOrAlter && q.kind != StatementKind::Create))
      fail("invalid native view definition", DiagnosticCode::InvalidQueryShape);
  }
  if (q.kind == StatementKind::Create || redefiningView) {
    put(redefiningView ? "ALTER " : d.sqlServerCreateOrAlter ? "CREATE OR ALTER " : "CREATE ");
    if (d.orReplace)
      put("OR REPLACE ");
    if (d.oracleView && d.object == ObjectKind::View) {
      const auto &view = *d.oracleView;
      if (view.force) put(*view.force ? "FORCE " : "NOFORCE ");
      if (view.editionable) put(*view.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (view.editioning) put("EDITIONING ");
    }
    if (d.mysqlViewOptions) {
      if (d.object != ObjectKind::View || dialect != program.sourceDialect ||
          (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
        fail("view algorithm, definer and security require an explicit target mapping");
      const auto &header = *d.mysqlViewOptions;
      if (header.algorithm != MySqlViewAlgorithm::Unspecified) {
        put("ALGORITHM = ");
        put(mysqlViewAlgorithmName(header.algorithm));
        put(" ");
      }
      if (header.definer) {
        put("DEFINER = ");
        if (header.definer->currentUser) put("CURRENT_USER");
        else {
          literal(header.definer->user);
          put("@");
          literal(header.definer->host);
        }
        put(" ");
      }
      if (header.security != MySqlViewSecurity::Unspecified) {
        put("SQL SECURITY ");
        put(mysqlViewSecurityName(header.security));
        put(" ");
      }
    }
    if (d.globalTemporary)
      put("GLOBAL TEMPORARY ");
    else if (d.temporary)
      put("TEMPORARY ");
    if (d.postgresRecursiveView) {
      if (!pg() || targetExtension != SqlExtension::None ||
          !dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile)
        fail("递归视图需要原生 PostgreSQL 目标");
      if (q.kind != StatementKind::Create || d.object != ObjectKind::View || !q.source ||
          d.columns.empty() || !d.viewCheck.empty() || (d.postgresViewOptions && d.postgresViewOptions->check))
        fail("递归视图的定义不完整或包含检查选项", DiagnosticCode::InvalidQueryShape);
      put("RECURSIVE ");
    }
    if (d.unlogged)
      put("UNLOGGED ");
    if (d.unique)
      put("UNIQUE ");
    if (const auto &index = d.cockroachIndex) {
      if (!pg() || targetExtension != SqlExtension::CockroachDb ||
          program.sourceExtension != SqlExtension::CockroachDb || d.object != ObjectKind::Index)
        fail("目标方言无法保留 CockroachDB 索引定义");
      if ((index->prefix != CockroachIndexPrefix::Ordinary && !d.indexMethod.empty()) ||
          (index->stored == CockroachStoredColumns::None) != d.includeColumns.empty() ||
          (index->bucketCount && (!index->hashSharded || *index->bucketCount < 2)) ||
          (index->legacyBucketCount && !index->bucketCount) ||
          (!index->shardColumns.empty() && !index->hashSharded))
        fail("CockroachDB 索引选项不一致", DiagnosticCode::InvalidQueryShape);
      if (index->prefix == CockroachIndexPrefix::Inverted) put("INVERTED ");
      if (index->prefix == CockroachIndexPrefix::Vector) put("VECTOR ");
    }
    if (d.damengIndexKind) {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng)
        fail("the target cannot preserve this Dameng index kind");
      put(*d.damengIndexKind == DamengIndexKind::Spatial ? "SPATIAL " : "BITMAP ");
    }
    if (d.oracleIndex && d.oracleIndex->bitmap) put("BITMAP ");
    if (d.mysqlSpecialIndex) mysqlSpecialIndexPrefix(*d.mysqlSpecialIndex);
    if (d.openGaussLargeSequence) put("LARGE ");
    object();
    if (d.postgresIndexConcurrently) {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || d.object != ObjectKind::Index)
        fail("concurrent index creation requires native PostgreSQL");
      put(" CONCURRENTLY");
    }
    if (d.object==ObjectKind::Index && d.name.empty()) {
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || d.ifNotExists)
        fail("server-chosen index names require native PostgreSQL creation");
    } else {
      put(" ");
      if (d.ifNotExists) {
        if (trino() && d.object == ObjectKind::View && targetExtension == SqlExtension::PrestoSql)
          fail("CREATE VIEW IF NOT EXISTS is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
        put("IF NOT EXISTS ");
      }
      name(d.name);
    }
    switch (d.object) {
    case ObjectKind::Table: {
      if (!d.likeTable.empty()) {
        put(" LIKE ");
        name(d.likeTable);
        break;
      }
      const auto link = d.postgresPartitionLink;
      if (link) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("partition ancestry requires native PostgreSQL semantics");
        if (link->action != PgPartitionLinkAction::CreateChild || !link->bounds)
          fail("invalid PostgreSQL partition child", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION OF ");
        name(link->relation);
      }
      if (pg() && q.source && (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()))
        fail("typed CREATE TABLE AS needs a separate PostgreSQL deployment plan");
      if (!link && d.definitions.empty() && d.constraints.empty() && d.tableIndexes.empty() && !q.source) {
        if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("zero-column tables require native PostgreSQL semantics");
        put(" ()");
      }
      if (!d.definitions.empty() || !d.constraints.empty() || !d.tableIndexes.empty()) {
        if (!d.tableIndexes.empty() && (!mysql() || dialect!=program.sourceDialect))
          fail("inline MySQL indexes need an explicit target deployment mapping");
        put(" (");
        bool comma=false;
        const auto separator=[&] {
          if (comma) put(", ");
          comma=true;
        };
        const auto positioned=[](const auto &item) { return item.origin.end>item.origin.begin; };
        const bool sourceOrder=pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) &&
            !d.constraints.empty() &&
            std::all_of(d.definitions.begin(),d.definitions.end(),positioned) &&
            std::all_of(d.constraints.begin(),d.constraints.end(),positioned);
        if (d.tableIndexes.empty() && !sourceOrder) {
          for (const auto &col:d.definitions) {
            separator();
            column(q,col);
          }
          for (const auto &key:d.constraints) {
            separator();
            constraint(q,key);
          }
        } else {
          // Source order can affect the server's names for unnamed indexes.
          std::size_t col=0,key=0,index=0;
          while (col<d.definitions.size() || key<d.constraints.size() || index<d.tableIndexes.size()) {
            separator();
            const auto columnAt=col<d.definitions.size()?d.definitions[col].origin.begin:std::string::npos;
            const auto constraintAt=key<d.constraints.size()?d.constraints[key].origin.begin:std::string::npos;
            const auto indexAt=index<d.tableIndexes.size()?d.tableIndexes[index].origin.begin:std::string::npos;
            if (columnAt<=constraintAt && columnAt<=indexAt)
              column(q,d.definitions[col++]);
            else if (constraintAt<=indexAt)
              constraint(q,d.constraints[key++]);
            else {
              tableIndex(q, d.tableIndexes[index++]);
            }
          }
        }
        if (d.db2BusinessPeriod) {
          separator();
          put("PERIOD BUSINESS_TIME (");
          identifier(d.db2BusinessPeriod->start);
          put(", ");
          identifier(d.db2BusinessPeriod->end);
          put(")");
        }
        put(")");
      }
      if (link) postgresPartitionBounds(q, *link->bounds);
      if (d.postgresForeignTable) {
        const auto &foreign = *d.postgresForeignTable;
        if (!foreign.server || q.source || d.postgresPartition)
          fail("invalid foreign table model", DiagnosticCode::InvalidQueryShape);
        if (!foreign.parents.empty()) {
          put(" INHERITS (");
          separated(foreign.parents, [&](const auto &parent) { name(parent); });
          put(")");
        }
        put(" SERVER ");
        identifier(*foreign.server);
        postgresForeignOptions(foreign.options);
      }
      if (d.postgresInheritance) {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
          fail("traditional table inheritance requires the native PostgreSQL target");
        put(" INHERITS (");
        separated(d.postgresInheritance->parents, [&](const auto &parent) { name(parent.name); });
        put(")");
      }
      if (d.postgresPartition) {
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
          fail("table partition keys require the native PostgreSQL partitioning strategy");
        const auto &partition = *d.postgresPartition;
        if (partition.keys.empty()) fail("missing PostgreSQL partition keys", DiagnosticCode::InvalidQueryShape);
        put(" PARTITION BY ");
        put(pgPartitionStrategyName(partition.strategy));
        put(" (");
        separated(partition.keys, [&](const auto &key) {
          if (key.column) identifier(*key.column);
          else {
            const auto kind = expression(q, key.expression).kind;
            const bool parenthesized = kind != ExprKind::Call && kind != ExprKind::Extract && kind != ExprKind::Cast;
            if (parenthesized) put("(");
            expr(q, key.expression, ExpressionRoot::Delimited);
            if (parenthesized) put(")");
          }
          if (!key.collation.empty()) {
            put(" COLLATE ");
            name(key.collation);
          }
          if (!key.operatorClass.empty()) {
            put(" ");
            name(key.operatorClass);
          }
        });
        put(")");
      }
      if (const auto &placement = d.sqlServerTablePlacement) {
        if (!mssql() || targetExtension != SqlExtension::None ||
            !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile)
          fail("table filegroup or partition scheme placement requires native SQL Server");
        put(" ON ");
        identifier(placement->dataSpace);
        if (placement->partitionColumn) {
          put(" (");
          identifier(*placement->partitionColumn);
          put(")");
        }
      }
      tableOptions(q, d);
      if (q.source) {
        put(" AS ");
        statement(q.source);
        if (d.withNoData)
          put(" WITH NO DATA");
      }
      break;
    }
    case ObjectKind::View:
    case ObjectKind::MaterializedView:
      if (d.timescaleContinuousAggregate)
        fail("TimescaleDB continuous aggregates require native hypertable metadata");
      if (mssql()) {
        if (d.name.empty() || d.name.size()>2 || d.name.back().find('#')==0)
          fail("SQL Server view name requires a non-temporary name with at most a schema qualifier");
        const auto &source=query(q.source);
        if (!source.orderBy.empty() && !source.limit && !source.offset)
          fail("ORDER BY in a SQL Server view requires TOP or OFFSET");
      }
      if (d.object == ObjectKind::MaterializedView && !pg() && !oracle())
        fail("target has no equivalent native materialized view");
      if (!d.columns.empty()) {
        put(" (");
        std::size_t visibility = 0, nextKey = 0;
        for (std::size_t i = 0; i < d.columns.size(); ++i) {
          if (i) put(", ");
          identifier(d.columns[i]);
          if (!d.oracleView) continue;
          const auto &view = *d.oracleView;
          if (visibility < view.visibility.size() && view.visibility[visibility].first == i)
            put(view.visibility[visibility++].second.visible ? " VISIBLE" : " INVISIBLE");
          while (nextKey < view.keys.size() && view.keys[nextKey].aliasesBefore == i + 1) {
            const auto &key = view.keys[nextKey++];
            put(key.inlineColumn ? " " : ", ");
            oracleViewKey(key);
          }
        }
        if (d.oracleView && (visibility != d.oracleView->visibility.size() || nextKey != d.oracleView->keys.size()))
          fail("invalid Oracle view alias position");
        put(")");
      }
      if (d.object == ObjectKind::MaterializedView &&
          (!d.postgresAccessMethod.empty() || !d.postgresIndexStorage.empty() ||
           !d.tablespace.empty())) {
        if (!pg() || !usesCoreSqlGrammar(program.sourceExtension))
          fail("materialized-view storage options require native PostgreSQL");
        if (!d.postgresAccessMethod.empty()) {
          put(" USING ");
          identifier(d.postgresAccessMethod);
        }
        if (!d.postgresIndexStorage.empty()) {
          put(" WITH");
          postgresIndexOptions(d.postgresIndexStorage, true);
        }
        if (!d.tablespace.empty()) {
          put(" TABLESPACE ");
          identifier(d.tablespace);
        }
      }
      if (d.postgresViewOptions) emitPgViewOptions(false);
      if (!d.sqlServerViewAttributes.empty()) {
        put(" WITH ");
        separated(d.sqlServerViewAttributes, [&](auto attribute) { put(sqlServerViewAttributeName(attribute)); });
      }
      if (d.object == ObjectKind::MaterializedView && (d.damengStorage || d.oracleView)) {
        if (d.damengStorage) damengStorage(*d.damengStorage);
        if (d.oracleView) oracleMaterializedOptions(*d.oracleView);
      } else if (d.oracleView && d.oracleView->bequeathCurrentUser)
        put(*d.oracleView->bequeathCurrentUser ? " BEQUEATH CURRENT_USER" : " BEQUEATH DEFINER");
      put(" AS ");
      statement(q.source);
      if (d.object == ObjectKind::MaterializedView && d.withNoData) {
        if (!pg())
          fail("deferred materialized-view population has different semantics");
        put(" WITH NO DATA");
      }
      if (d.oracleView && d.oracleView->restriction) {
        const auto &view = *d.oracleView;
        put(*view.restriction == OracleViewRestriction::ReadOnly ? " WITH READ ONLY" : " WITH CHECK OPTION");
        if (view.constraint) {
          put(" CONSTRAINT ");
          identifier(*view.constraint);
        }
      } else if (!d.viewCheck.empty()) {
        if (d.viewCheck != "LOCAL" && d.viewCheck != "CASCADED" &&
            d.viewCheck != "DEFAULT")
          fail("invalid view check option");
        put(" WITH ");
        if (d.viewCheck != "DEFAULT") {
          put(d.viewCheck);
          put(" ");
        }
        put("CHECK OPTION");
      }
      break;
    case ObjectKind::Index: {
      if (d.yugabyteIndexNonconcurrently)
        fail("target syntax cannot preserve an explicit YugabyteDB index build mode");
      if (std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return key.yugabyteOrder != YugabyteIndexOrder::Implicit;
          }))
        fail("target has no proven mapping for YugabyteDB index key distribution");
      if (pg() && d.name.size()>1)
        fail("PostgreSQL CREATE INDEX names cannot have a schema qualifier");
      if (pg() && d.indexMethod.size()>1)
        fail("PostgreSQL index access methods cannot have a schema qualifier");
      const bool postgresOptions = d.postgresIndexOnly || d.postgresIndexDescendants ||
          d.postgresIndexNullsDistinct || !d.postgresIndexStorage.empty() ||
          std::any_of(d.keys.begin(), d.keys.end(), [](const auto &key) {
            return !key.collation.empty() || !key.operatorClass.empty() || !key.operatorClassOptions.empty();
          });
      if (postgresOptions && (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres)))
        fail("index options require preservation of native PostgreSQL behavior");
      if (d.postgresIndexOnly && d.postgresIndexDescendants)
        fail("ONLY and explicit descendants are mutually exclusive", DiagnosticCode::InvalidQueryShape);
      put(d.postgresIndexOnly ? " ON ONLY " : " ON ");
      name(d.indexedTable);
      if (d.postgresIndexDescendants) put("*");
      if (!d.indexMethod.empty()) {
        put(" USING ");
        name(d.indexMethod);
      }
      put(" (");
      if (d.keys.empty())
        fail("index has no keys", DiagnosticCode::InvalidQueryShape);
      if (const auto error = mysql_array_index::shapeError(d.keys)) fail(error->message, error->code);
      separated(d.keys, [&](const auto &key) {
        if (mssql()) {
          const auto &column=expression(q,key.expression);
          if (column.kind!=ExprKind::Name || column.name.size()!=1 || key.prefixLength || !key.nulls.empty())
            fail("SQL Server index keys require unqualified columns");
        }
        const auto &value = expression(q, key.expression);
        const bool postgresExpression=pg() &&
            !(value.kind == ExprKind::Name && value.name.size() == 1);
        indexExpression(q, key, postgresExpression);
        if (key.prefixLength) {
          put("(");
          expr(q, key.prefixLength);
          put(")");
        }
        if (!key.collation.empty()) {
          put(" COLLATE ");
          put(collationName(key.collation));
        }
        if (!key.operatorClass.empty()) {
          if (key.operatorClass.size() > 2)
            fail("invalid PostgreSQL index operator class", DiagnosticCode::InvalidQueryShape);
          put(" ");
          name(key.operatorClass);
          if (!key.operatorClassOptions.empty()) postgresIndexOptions(key.operatorClassOptions, false);
        } else if (!key.operatorClassOptions.empty())
          fail("operator class options require an operator class", DiagnosticCode::InvalidQueryShape);
        if (key.descending)
          put(" DESC");
        else if (key.mysqlExplicitAsc)
          put(" ASC");
        if (!key.nulls.empty()) {
          if (key.nulls != "FIRST" && key.nulls != "LAST")
            fail("invalid NULL ordering");
          put(" NULLS ");
          put(key.nulls);
        }
      });
      put(")");
      if (d.oracleDomainIndex) {
        oracleDomainIndex(q, *d.oracleDomainIndex);
        break;
      }
      if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
      if (d.mysqlIndexMethod != TableIndexMethod::Default) {
        if (!nativeKeyOptions()) fail("索引访问方法需要原数据库方言");
        put(d.mysqlIndexMethod == TableIndexMethod::Btree ? " USING BTREE" : " USING HASH");
      }
      if (d.dorisIndex) dorisIndexOptions(*d.dorisIndex);
      if (d.starRocksIndex) starRocksIndexOptions(*d.starRocksIndex);
      if (d.mysqlIndexComment) mysqlIndexComment(*d.mysqlIndexComment);
      if (d.mysqlSpecialIndex) mysqlIndexParser(*d.mysqlSpecialIndex);
      if (d.indexScope != IndexScope::Unspecified) {
        if (!dialectPrinterTraits(dialect).isOceanBaseEngine) fail("target cannot preserve OceanBase index scope");
        put(d.indexScope == IndexScope::Local ? " LOCAL" : " GLOBAL");
      }
      if (d.mysqlIndexVisibility) mysqlIndexVisibility(*d.mysqlIndexVisibility);
      if (d.cockroachIndex && d.cockroachIndex->hashSharded) {
        put(" USING HASH");
        if (d.cockroachIndex->legacyBucketCount)
          put(" WITH BUCKET_COUNT = " + std::to_string(*d.cockroachIndex->bucketCount));
      }
      if (!d.includeColumns.empty()) {
        put(" ");
        put(d.cockroachIndex ? cockroachStoredName(d.cockroachIndex->stored) : std::string_view("INCLUDE"));
        put(" (");
        separated(d.includeColumns, [&](const auto &n) { identifier(n); });
        put(")");
      }
      if (d.postgresIndexNullsDistinct)
        put(*d.postgresIndexNullsDistinct ? " NULLS DISTINCT" : " NULLS NOT DISTINCT");
      if (!d.postgresIndexStorage.empty() || (d.cockroachIndex &&
          ((d.cockroachIndex->bucketCount && !d.cockroachIndex->legacyBucketCount) ||
           !d.cockroachIndex->shardColumns.empty()))) {
        put(" WITH");
        postgresIndexOptions(d.postgresIndexStorage, true, d.cockroachIndex.get());
      }
      if (!d.tablespace.empty()) {
        if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("index TABLESPACE requires native PostgreSQL");
        put(" TABLESPACE ");
        identifier(d.tablespace);
      }
      if (d.damengStorage) damengStorage(*d.damengStorage);
      if (d.predicate && (dialectPrinterTraits(dialect).isTiDbEngine || dialectPrinterTraits(program.sourceDialect).isTiDbEngine)) {
        tiDbIndexPredicate(q, d.predicate);
      } else if (d.predicate) {
        if (mssql() && !validSqlServerIndexFilter(d.predicate,
            [&](ExprId id)->const ModelExpression & {return expression(q,id);}))
          fail("target SQL Server filtered index cannot preserve this predicate");
        put(" WHERE ");
        expr(q, d.predicate);
      }
      if (const auto &index = d.cockroachIndex; index && index->visibility != CockroachVisibility::Default)
        indexVisibility(*index);
      mysqlDdlDirectives(d);
      break;
    }
    case ObjectKind::Sequence:
      sequence(q, d);
      break;
    case ObjectKind::Type:
      if (mssql()) {
        if (d.definitions.empty())
          fail("Transact-SQL table types require column definitions", DiagnosticCode::InvalidQueryShape);
        put(" AS TABLE ");
        sqlServerLocalTableDefinition(q, d);
        break;
      }
      if (d.postgresEnumLabels) {
        put(" AS ENUM (");
        separated(*d.postgresEnumLabels, [&](const auto &label) { literal(label.value); });
      } else {
        put(" AS (");
        separated(d.definitions, [&](const auto &field) {
          identifier(field.name);
          put(" ");
          type(field.type);
          if (!field.collation.empty()) {
            put(" COLLATE ");
            name(field.collation);
          }
        });
      }
      put(")");
      break;
    case ObjectKind::TableGroup:
    case ObjectKind::Schema:
    case ObjectKind::Database:
      tableOptions(q, d);
      break;
    case ObjectKind::LoadableFunction:
    case ObjectKind::Column:
    case ObjectKind::Function:
    case ObjectKind::Procedure:
    case ObjectKind::Routine:
    case ObjectKind::Macro:
    case ObjectKind::Timeseries:
    case ObjectKind::Projection:
    case ObjectKind::Tablespace:
    case ObjectKind::IgniteZone:
      fail("invalid CREATE object dispatch", DiagnosticCode::InvalidQueryShape);
    }
  } else if (q.kind == StatementKind::Alter) {
    struct AlterHost final : DdlAlterHost {
      Printer &self;
      const void *objectCtx;
      void (*objectFn)(const void *);
      const void *behaviorCtx;
      void (*behaviorFn)(const void *, DropBehavior);
      const void *viewOptCtx;
      void (*viewOptFn)(const void *, bool);
      AlterHost(Printer &s, const void *oCtx, void (*oFn)(const void *),
                const void *bCtx, void (*bFn)(const void *, DropBehavior),
                const void *vCtx, void (*vFn)(const void *, bool))
          : DdlAlterHost(s.program, s.dialect, s.targetExtension),
            self(s), objectCtx(oCtx), objectFn(oFn), behaviorCtx(bCtx), behaviorFn(bFn),
            viewOptCtx(vCtx), viewOptFn(vFn) {}
      bool mysql() const override { return self.mysql(); }
      bool pg() const override { return self.pg(); }
      bool oracle() const override { return self.oracle(); }
      bool mssql() const override { return self.mssql(); }
      bool dameng() const override { return self.dameng(); }
      void put(std::string_view text) const override { self.put(text); }
      void identifier(const std::string &value) const override { self.identifier(value); }
      void name(const std::vector<std::string> &parts, bool allowOmittedSchema) const override {
        self.name(parts, allowOmittedSchema);
      }
      void literal(const std::string &value, bool unicode) const override { self.literal(value, unicode); }
      void expr(const ModelStatement &stmt, ExprId root) const override { self.expr(stmt, root); }
      const ModelExpression &expression(const ModelStatement &stmt, ExprId id) const override {
        return self.expression(stmt, id);
      }
      [[noreturn]] void fail(std::string message, DiagnosticCode code) const override {
        self.fail(std::move(message), code);
      }
      void object() const override { objectFn(objectCtx); }
      void behavior(DropBehavior b) const override { behaviorFn(behaviorCtx, b); }
      void emitPgViewOptions(bool altering) const override { viewOptFn(viewOptCtx, altering); }
      void mysqlDdlDirectives(const ModelDdl &ddl) const override { self.mysqlDdlDirectives(ddl); }
      void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) const override {
        self.mysqlIndexVisibility(visibility);
      }
      void oracleMaterializedOptions(const ModelOracleView &view) const override {
        self.oracleMaterializedOptions(view);
      }
      void oraclePartitionOperation(
          const ModelStatement &stmt,
          const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) const override {
        self.oraclePartitionOperation(stmt, operation);
      }
      void oracleViewKey(const BasicOracleViewKey<std::string> &key) const override { self.oracleViewKey(key); }
      void postgresForeignOptions(const std::vector<PgForeignOption> &options, bool leadingSpace) const override {
        self.postgresForeignOptions(options, leadingSpace);
      }
      void postgresPartitionBounds(const ModelStatement &stmt, const PgPartitionBounds &bounds) const override {
        self.postgresPartitionBounds(stmt, bounds);
      }
      void tableIndex(const ModelStatement &stmt, const BasicTableIndex<std::string> &definition,
                      bool guard) const override {
        self.tableIndex(stmt, definition, guard);
      }
    };
    const AlterHost host(
        *this,
        &object, [](const void *ctx) { (*static_cast<const decltype(object) *>(ctx))(); },
        &behavior, [](const void *ctx, DropBehavior b) { (*static_cast<const decltype(behavior) *>(ctx))(b); },
        &emitPgViewOptions,
        [](const void *ctx, bool altering) { (*static_cast<const decltype(emitPgViewOptions) *>(ctx))(altering); });
    printAlterDdl(*this, host, q, d, alterPgView);
  } else if (q.kind == StatementKind::Drop) {
    if (d.object == ObjectKind::MaterializedView &&
        (isOlapExtension(program.sourceExtension) || mysql()) && program.sourceProfile() != DialectProfile{dialect, targetExtension})
      fail("DROP MATERIALIZED VIEW requires the original analytical MySQL profile");
    put("DROP ");
    if (d.temporary)
      put("TEMPORARY ");
    if (d.openGaussLargeSequence)
      put("LARGE ");
    object();
    if (d.postgresIndexConcurrently) {
      if (!pg() || targetExtension != SqlExtension::None || !dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          d.object != ObjectKind::Index || d.names.size() != 1 || d.dropBehavior == DropBehavior::Cascade)
        fail("concurrent index removal requires native PostgreSQL and a single non-cascading target");
      put(" CONCURRENTLY");
    }
    put(" ");
    if (d.ifExists)
      put("IF EXISTS ");
    if (d.names.empty())
      fail("DROP missing targets");
    std::size_t target = 0;
    separated(d.names, [&](const auto &n) {
      name(n);
      routineIdentity(target++);
    });
    if (!d.indexedTable.empty()) {
      put(" ON ");
      name(d.indexedTable);
      if (d.object == ObjectKind::Index) mysqlDdlDirectives(d);
    }
    behavior(d.dropBehavior);
    if (d.oracleIndex) oracleIndexOptions(*d.oracleIndex);
    if (d.oracleView && d.oracleView->action == OracleViewAction::PreserveTable) put(" PRESERVE TABLE");
    if (d.purge)
      put(" PURGE");
  } else if (q.kind == StatementKind::Truncate) {
    put("TRUNCATE TABLE ");
    if (d.truncateTargets.empty())
      fail("TRUNCATE missing per-target semantics");
    separated(d.truncateTargets, [&](const auto &target) {
      if (target.only)
        put("ONLY ");
      name(target.name);
      if (target.descendants)
        put(" *");
    });
    if (d.restartIdentity)
      put(*d.restartIdentity ? " RESTART IDENTITY" : " CONTINUE IDENTITY");
    behavior(d.dropBehavior);
    if (d.reuseStorage)
      put(*d.reuseStorage ? " REUSE STORAGE" : " DROP STORAGE");
  } else if (q.kind == StatementKind::Rename) {
    put(mysql() ? "RENAME TABLE " : "RENAME ");
    if (d.renames.empty())
      fail("RENAME missing pairs");
    separated(d.renames, [&](const auto &pair) {
      name(pair.first);
      put(" TO ");
      name(pair.second);
    });
  } else if (q.kind == StatementKind::Comment) {
    if (!pg() && !oracle()) fail("COMMENT ON has no equivalent in the target dialect");
    put("COMMENT ON ");
    object();
    put(" ");
    name(d.name);
    if (d.commentColumn) {
      put(".");
      identifier(*d.commentColumn);
    }
    routineIdentity(0);
    put(" IS ");
    expr(q, d.commentValue);
  } else
    fail("unsupported statement kind");
}
} // namespace quesail::sql::compiler::printer_detail
