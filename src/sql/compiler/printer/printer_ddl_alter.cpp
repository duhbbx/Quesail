#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "printer_ddl_internal.hpp"

namespace quesail::sql::compiler::printer_detail {

void printAlterDdl(Printer &printer, const DdlAlterHost &host, const ModelStatement &q,
                   const ModelDdl &d, bool alterPgView) {
  const auto &program = host.program;
  const auto dialect = host.dialect;
  const auto targetExtension = host.targetExtension;
  const auto mysql = [&] { return host.mysql(); };
  const auto pg = [&] { return host.pg(); };
  const auto oracle = [&] { return host.oracle(); };
  const auto mssql = [&] { return host.mssql(); };
  const auto dameng = [&] { return host.dameng(); };
  const auto put = [&](std::string_view text) { host.put(text); };
  const auto identifier = [&](const std::string &value) { host.identifier(value); };
  const auto name = [&](const std::vector<std::string> &parts, bool allowOmittedSchema = false) {
    host.name(parts, allowOmittedSchema);
  };
  const auto literal = [&](const std::string &value, bool unicode = false) { host.literal(value, unicode); };
  const auto expr = [&](const ModelStatement &stmt, ExprId root) { host.expr(stmt, root); };
  const auto expression = [&](const ModelStatement &stmt, ExprId id) -> const ModelExpression & {
    return host.expression(stmt, id);
  };
  const auto fail = [&](std::string message, DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) {
    host.fail(std::move(message), code);
  };
  const auto separated = [&](const auto &values, auto emit) { host.separated(values, emit); };
  const auto object = [&] { host.object(); };
  const auto behavior = [&](DropBehavior b) { host.behavior(b); };
  const auto emitPgViewOptions = [&](bool altering) { host.emitPgViewOptions(altering); };
  const auto column = [&](const ModelStatement &stmt,
                          const BasicColumnSpec<std::string, std::vector<std::string>> &col,
                          bool allowMissingType = false) { printer.column(stmt, col, allowMissingType); };
  const auto constraint = [&](const ModelStatement &stmt,
                              const BasicConstraint<std::string, std::vector<std::string>> &k,
                              bool inlineColumn = false) { printer.constraint(stmt, k, inlineColumn); };
  const auto type = [&](const BasicTypeSpec<std::vector<std::string>> &t, std::size_t depth = 0) {
    printer.type(t, depth);
  };
  const auto sequence = [&](const ModelStatement &stmt, const ModelDdl &ddl) { printer.sequence(stmt, ddl); };
  const auto distributionOptions = [&](const ModelDdl &ddl, bool alter = false) {
    printer.distributionOptions(ddl, alter);
  };
  const auto tiDbTtlOptions = [&](const ModelStatement &stmt, const BasicTiDbTtl<std::string> &ttl) {
    printer.tiDbTtlOptions(stmt, ttl);
  };
  const auto dorisProperties = [&](const std::vector<std::pair<std::string, std::string>> &properties,
                                   bool includeKeyword = true) {
    printer.dorisProperties(properties, includeKeyword);
  };
  const auto tablePartition = [&](const ModelStatement &stmt, const BasicTablePartition<std::string> &partition) {
    printer.tablePartition(stmt, partition);
  };
  const auto partitionDefinitions = [&](const ModelStatement &stmt,
                                        const std::vector<PartitionDefinition<std::string>> &definitions,
                                        PartitionMethod method, std::size_t width, bool allowSubpartitions) {
    printer.partitionDefinitions(stmt, definitions, method, width, allowSubpartitions);
  };
  const auto damengStorage = [&](const BasicDamengStorage<std::string> &storage) { printer.damengStorage(storage); };
  const auto mysqlDdlDirectives = [&](const ModelDdl &ddl) { host.mysqlDdlDirectives(ddl); };
  const auto mysqlIndexVisibility = [&](const MySqlIndexVisibility &visibility) {
    host.mysqlIndexVisibility(visibility);
  };
  const auto oracleMaterializedOptions = [&](const ModelOracleView &view) { host.oracleMaterializedOptions(view); };
  const auto oraclePartitionOperation = [&](const ModelStatement &stmt,
      const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) {
    host.oraclePartitionOperation(stmt, operation);
  };
  const auto oracleViewKey = [&](const BasicOracleViewKey<std::string> &key) { host.oracleViewKey(key); };
  const auto postgresForeignOptions = [&](const std::vector<PgForeignOption> &options, bool leadingSpace = true) {
    host.postgresForeignOptions(options, leadingSpace);
  };
  const auto postgresPartitionBounds = [&](const ModelStatement &stmt, const PgPartitionBounds &bounds) {
    host.postgresPartitionBounds(stmt, bounds);
  };
  const auto tableIndex = [&](const ModelStatement &stmt, const BasicTableIndex<std::string> &definition,
                              bool guard = false) { host.tableIndex(stmt, definition, guard); };
  const bool maria = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb), tidb = dialectPrinterTraits(dialect).isTiDbEngine;
  put("ALTER ");
  if (d.openGaussLargeSequence) put("LARGE ");
  object();
  put(" ");
  if (d.ifExists) {
    if (!pg() && !(oracle() && oracleExistenceGuardObject(d.object)) &&
        !(maria && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)))
      fail("target cannot preserve ALTER IF EXISTS for this object");
    put("IF EXISTS ");
  }
  if (d.postgresAlterScope != PgAlterTableScope::Implicit &&
      (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension)))
    fail("ALTER TABLE inheritance scope requires native PostgreSQL");
  if (d.postgresAlterScope == PgAlterTableScope::Only) put("ONLY ");
  name(d.name);
  if (d.damengAutoIncrementStart) {
    if (!dameng() || program.sourceExtension != SqlExtension::Dameng) fail("the target cannot preserve the Dameng AUTO_INCREMENT boundary");
    put(" AUTO_INCREMENT=" + std::to_string(*d.damengAutoIncrementStart));
    return;
  }
  if (d.damengStorage) { damengStorage(*d.damengStorage); return; }
  if (d.postgresTypeAlter) {
    put(" ");
    std::visit([&](const auto &change) {
      using Change = std::decay_t<decltype(change)>;
      if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) {
        put("RENAME TO ");
        identifier(change.newName);
      } else if constexpr (std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
        put("SET SCHEMA ");
        identifier(change.schema);
      } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
        put("OWNER TO ");
        if (change.name) identifier(*change.name);
        else put(postgresRoleReferenceName(change.kind));
      } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
        if (change.action == PgEnumValueAction::Rename) {
          if (!change.existing) fail("missing original enum label", DiagnosticCode::InvalidQueryShape);
          put("RENAME VALUE ");
          literal(change.existing->value);
          put(" TO ");
          literal(change.label.value);
        } else {
          put(change.ifNotExists ? "ADD VALUE IF NOT EXISTS " : "ADD VALUE ");
          literal(change.label.value);
          if (change.existing) {
            put(change.action == PgEnumValueAction::InsertBefore ? " BEFORE " : " AFTER ");
            literal(change.existing->value);
          }
        }
      } else {
        separated(change, [&](const auto &attribute) {
          using Action = PgTypeAttributeAction;
          switch (attribute.action) {
          case Action::Add: put("ADD ATTRIBUTE "); break;
          case Action::Drop: put(attribute.ifExists ? "DROP ATTRIBUTE IF EXISTS " : "DROP ATTRIBUTE "); break;
          case Action::Rename: put("RENAME ATTRIBUTE "); break;
          case Action::Retype: put("ALTER ATTRIBUTE "); break;
          }
          identifier(attribute.attribute);
          if (attribute.newName) {
            put(" TO ");
            identifier(*attribute.newName);
          }
          if (attribute.type) {
            put(attribute.action == Action::Retype ? " TYPE " : " ");
            type(*attribute.type);
            if (!attribute.collation.empty()) {
              put(" COLLATE ");
              name(attribute.collation);
            }
          }
          behavior(attribute.behavior);
        });
      }
    }, *d.postgresTypeAlter);
    return;
  }
  if (d.oracleView) {
    const auto &view = *d.oracleView;
    if (view.action == OracleViewAction::ModifyMaterialized) oracleMaterializedOptions(view);
    else {
      put(" ");
      put(oracleViewActionName(view.action));
      if (view.action == OracleViewAction::AddKey) {
        if (view.keys.size() != 1) fail("ALTER VIEW ADD requires a single constraint");
        put(" ");
        oracleViewKey(view.keys.front());
      } else if (view.action == OracleViewAction::ModifyReliance || view.action == OracleViewAction::DropNamed) {
        if (!view.constraint) fail("ALTER VIEW requires a constraint name");
        put(" ");
        identifier(*view.constraint);
        if (view.action == OracleViewAction::ModifyReliance) {
          if (!view.alteredReliance) fail("MODIFY CONSTRAINT requires RELY or NORELY");
          put(*view.alteredReliance ? " RELY" : " NORELY");
        }
      } else if (view.action == OracleViewAction::DropUnique) {
        put(" (");
        separated(view.uniqueColumns, [&](const auto &column) { identifier(column); });
        put(")");
      }
    }
    return;
  }
  if (alterPgView) {
    if (const auto &owner = d.postgresViewOwner) {
      put(" OWNER TO ");
      if (owner->name) identifier(*owner->name);
      else put(postgresRoleReferenceName(owner->kind));
      return;
    }
    if (d.postgresViewSchema) {
      put(" SET SCHEMA ");
      identifier(*d.postgresViewSchema);
      return;
    }
    if (d.postgresViewOptions) {
      emitPgViewOptions(true);
      return;
    }
    if (d.actions.size() != 1 ||
        (d.actions.front().kind != AlterKind::RenameTable && d.actions.front().kind != AlterKind::RenameColumn &&
         d.actions.front().kind != AlterKind::SetDefault && d.actions.front().kind != AlterKind::DropDefault))
      fail("不支持的 ALTER VIEW 操作", DiagnosticCode::InvalidQueryShape);
  }
  if (d.postgresAlterScope == PgAlterTableScope::Descendants) put(" *");
  if (d.oraclePartitionOperation) {
    oraclePartitionOperation(q, *d.oraclePartitionOperation);
    return;
  }
  if (const auto &link = d.postgresPartitionLink) {
    if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
      fail("attach and detach require native PostgreSQL partition semantics");
    if (link->action == PgPartitionLinkAction::CreateChild)
      fail("invalid PostgreSQL partition action", DiagnosticCode::InvalidQueryShape);
    put(link->action == PgPartitionLinkAction::Attach ? " ATTACH PARTITION " : " DETACH PARTITION ");
    name(link->relation);
    if (link->bounds) postgresPartitionBounds(q, *link->bounds);
    if (link->polarSkipConstraintValidation) {
      if (link->action != PgPartitionLinkAction::Attach || !link->bounds ||
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
        fail("NOCHECK_CONSTRAINT requires PolarDB partition validation semantics");
      put(" NOCHECK_CONSTRAINT");
    }
    if (link->action == PgPartitionLinkAction::DetachConcurrently) put(" CONCURRENTLY");
    else if (link->action == PgPartitionLinkAction::FinalizeDetach) put(" FINALIZE");
    return;
  }
  if (d.object == ObjectKind::Sequence) {
    sequence(q, d);
    return;
  }
  if (d.object == ObjectKind::Table && d.tiDbTtl && d.actions.empty()) {
    tiDbTtlOptions(q, *d.tiDbTtl);
    return;
  }
  if (d.object == ObjectKind::TableGroup && !d.oceanBaseTableGroupMembers.empty()) {
    if (targetExtension != SqlExtension::OceanBaseOracle)
      fail("adding members to a table group requires the OceanBase Oracle target profile");
    put(" ADD TABLE ");
    separated(d.oceanBaseTableGroupMembers, [&](const auto &member) { name(member.table); });
    return;
  }
  if ((d.object == ObjectKind::Table || d.object == ObjectKind::TableGroup) &&
      !d.distribution.empty() && d.actions.empty()) {
    distributionOptions(d, true);
    return;
  }
  if ((d.object != ObjectKind::Table && !alterPgView) ||
      (d.actions.empty() && !d.partition && !d.partitionOperation && !d.tableComment && d.mysqlAlterDirectives.empty()))
    fail("unsupported ALTER shape");
  if (!d.actions.empty() && d.actions.front().tableConstraintMode &&
      d.actions.front().kind != AlterKind::TableConstraintMode) {
    if (!dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile ||
        dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || targetExtension != SqlExtension::None)
      fail("ADD constraint validation controls require native SQL Server");
    const auto validate = d.actions.front().tableConstraintMode->validateExisting;
    if (!validate) fail("ADD requires an explicit validation option here", DiagnosticCode::InvalidQueryShape);
    put(*validate ? " WITH CHECK ADD " : " WITH NOCHECK ADD ");
    separated(d.actions, [&](const auto &action) {
      if (!action.tableConstraintMode || action.tableConstraintMode->validateExisting != validate)
        fail("inconsistent SQL Server ADD validation options", DiagnosticCode::InvalidQueryShape);
      if (action.kind == AlterKind::AddConstraint && action.constraint) constraint(q, *action.constraint);
      else if (action.kind == AlterKind::AddColumn && action.column) column(q, *action.column);
      else fail("invalid SQL Server guarded ADD action", DiagnosticCode::InvalidQueryShape);
    });
    return;
  }
  if (d.actions.size() > 1 && mssql() && targetExtension == SqlExtension::None &&
      std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
        return !action.tableConstraintMode && !action.ifNotExists &&
            ((action.kind == AlterKind::AddColumn && action.column) ||
             (action.kind == AlterKind::AddConstraint && action.constraint));
      })) {
    put(" ADD ");
    separated(d.actions, [&](const auto &action) {
      if (action.kind == AlterKind::AddColumn) column(q, *action.column);
      else constraint(q, *action.constraint);
    });
    return;
  }
  if (!d.actions.empty() && mssql() && targetExtension == SqlExtension::None &&
      std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
        return action.name && !action.constraint &&
               (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint);
      })) {
    put(" DROP ");
    separated(d.actions, [&](const auto &action) {
      if (action.dropBehavior != DropBehavior::Default)
        fail("SQL Server cannot preserve this ALTER TABLE DROP behavior");
      put(action.kind == AlterKind::DropColumn ? "COLUMN " : "CONSTRAINT ");
      if (action.ifExists) put("IF EXISTS ");
      identifier(*action.name);
    });
    return;
  }
  if (!d.actions.empty()) put(" ");
  if (dameng() && program.sourceExtension == SqlExtension::Dameng && d.actions.size() > 1 &&
      std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
        return action.kind == AlterKind::AddColumn && action.column && action.ifNotExists;
      })) {
    put("ADD COLUMN IF NOT EXISTS (");
    separated(d.actions, [&](const auto &action) { column(q, *action.column); });
    put(")");
    return;
  }
  if (oracle() && d.actions.size() > 1 &&
      std::all_of(d.actions.begin(), d.actions.end(), [](const auto &action) {
        return action.kind == AlterKind::ModifyColumn && action.column;
      })) {
    put("MODIFY (");
    separated(d.actions, [&](const auto &action) { column(q, *action.column, true); });
    put(")");
    return;
  }
  separated(d.actions, [&](const auto &a) {
    if (a.ifExists && (a.kind == AlterKind::ModifyColumn || a.kind == AlterKind::ChangeColumn) &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::MySqlGuardedColumnReplacement))
      fail("target cannot preserve guarded column replacement");
    switch (a.kind) {
    case AlterKind::ValidateConstraint:
    case AlterKind::RenameConstraint: {
      const bool rename = a.kind == AlterKind::RenameConstraint;
      const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
      const bool postgres = dialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && targetExtension == SqlExtension::None;
      const bool oracleStyle = rename && oracle() && (targetExtension == SqlExtension::None || dameng());
      if (!native || (!postgres && !oracleStyle))
        fail("constraint maintenance requires original dialect semantics");
      if (!a.name || (rename && (!a.newName || d.actions.size() != 1)))
        fail("invalid PostgreSQL constraint action", DiagnosticCode::InvalidQueryShape);
      put(rename ? "RENAME CONSTRAINT " : "VALIDATE CONSTRAINT ");
      identifier(*a.name);
      if (rename) {
        put(" TO ");
        identifier(*a.newName);
      }
      break;
    }
    case AlterKind::SetConstraintTiming:
    case AlterKind::SetColumnStorage:
      fail("Aurora DSQL ALTER TABLE action is available for local analysis");
    case AlterKind::CnosDbSetCodec:
      fail("CnosDB ALTER TABLE SET CODEC is available for local analysis");
    case AlterKind::PostgresForeignOptions:
      if (!d.postgresForeignTable || a.postgresForeignOptions.empty())
        fail("OPTIONS requires a foreign table", DiagnosticCode::InvalidQueryShape);
      if (a.name) {
        put("ALTER COLUMN ");
        identifier(*a.name);
      }
      postgresForeignOptions(a.postgresForeignOptions, a.name.has_value());
      break;
    case AlterKind::PostgresTriggerMode:
    case AlterKind::PostgresRuleMode:
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
        fail("trigger and rule firing modes require native PostgreSQL");
      switch (a.fireMode) {
      case PgTableFireMode::Origin: put("ENABLE "); break;
      case PgTableFireMode::Disabled: put("DISABLE "); break;
      case PgTableFireMode::Replica: put("ENABLE REPLICA "); break;
      case PgTableFireMode::Always: put("ENABLE ALWAYS "); break;
      }
      put(a.kind == AlterKind::PostgresRuleMode ? "RULE " : "TRIGGER ");
      if (a.triggerSelector == PgTriggerSelector::All) put("ALL");
      else if (a.triggerSelector == PgTriggerSelector::User) put("USER");
      else {
        if (!a.name) fail("missing PostgreSQL trigger or rule name", DiagnosticCode::InvalidQueryShape);
        identifier(*a.name);
      }
      break;
    case AlterKind::PostgresSetLogged:
    case AlterKind::PostgresSetUnlogged:
      if (dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          targetExtension != SqlExtension::None)
        fail("SET LOGGED and SET UNLOGGED require native PostgreSQL storage semantics");
      put(a.kind == AlterKind::PostgresSetLogged ? "SET LOGGED" : "SET UNLOGGED");
      break;
    case AlterKind::PostgresClusterIndex:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
        fail("clustering index selection requires native PostgreSQL");
      if (a.name) {
        put("CLUSTER ON ");
        identifier(*a.name);
      } else put("SET WITHOUT CLUSTER");
      break;
    case AlterKind::PostgresReplicaIdentity:
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
        fail("replica identity requires the PostgreSQL logical replication protocol");
      put("REPLICA IDENTITY ");
      switch (a.replicaIdentity) {
      case PgReplicaIdentity::Default: put("DEFAULT"); break;
      case PgReplicaIdentity::Full: put("FULL"); break;
      case PgReplicaIdentity::Nothing: put("NOTHING"); break;
      case PgReplicaIdentity::Index:
        if (!a.name) fail("missing replica identity index name", DiagnosticCode::InvalidQueryShape);
        put("USING INDEX ");
        identifier(*a.name);
        break;
      }
      break;
    case AlterKind::EnableRowSecurity:
    case AlterKind::DisableRowSecurity:
    case AlterKind::ForceRowSecurity:
    case AlterKind::NoForceRowSecurity:
      if (!pg() || program.sourceDialect != dialect)
        fail("row-level security settings require PostgreSQL table security semantics");
      put(a.kind == AlterKind::EnableRowSecurity ? "ENABLE " :
          a.kind == AlterKind::DisableRowSecurity ? "DISABLE " :
          a.kind == AlterKind::ForceRowSecurity ? "FORCE " : "NO FORCE ");
      put("ROW LEVEL SECURITY");
      break;
    case AlterKind::AddColumn:
      if (!a.column)
        fail("ADD missing column", DiagnosticCode::InvalidQueryShape);
      if (a.ifNotExists && !pg() && !maria && !tidb && !dameng())
        fail("target cannot preserve ADD COLUMN IF NOT EXISTS");
      if (a.dorisChange && a.dorisChange->group) {
        if (a.origin.begin == a.dorisChange->group->begin) put("ADD COLUMN (");
        column(q, *a.column);
        if (a.origin.end == a.dorisChange->group->end) put(")");
      } else {
        put(a.ifNotExists ? "ADD COLUMN IF NOT EXISTS " : isDorisGrammar(targetExtension) ? "ADD COLUMN " : "ADD ");
        column(q, *a.column);
      }
      break;
    case AlterKind::AddIndex:
      if (!a.index)
        fail("ADD INDEX missing its index definition", DiagnosticCode::InvalidQueryShape);
      if (program.sourceDialect != dialect || (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) &&
          !(targetExtension == SqlExtension::StarRocks && a.index->starRocks) &&
          !(isDorisGrammar(targetExtension) && a.index->doris)))
        fail("ADD INDEX requires a native MySQL-family target");
      if (a.ifNotExists && !a.index->doris && !mysqlAlterIndexGuard(dialect, a.kind, a.index->unique))
        fail("target cannot preserve ADD INDEX IF NOT EXISTS");
      put("ADD ");
      tableIndex(q, *a.index, a.ifNotExists);
      break;
    case AlterKind::DropIndex:
    case AlterKind::RenameIndex:
    case AlterKind::SetIndexVisibility: {
      if (program.sourceDialect != dialect || (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) &&
          !(isOlapExtension(targetExtension) && program.sourceExtension == targetExtension &&
            a.kind == AlterKind::DropIndex)))
        fail("index maintenance requires a native MySQL-family target");
      const bool rename = a.kind == AlterKind::RenameIndex;
      const bool visibility = a.kind == AlterKind::SetIndexVisibility;
      if (!a.name || (rename && !a.newName))
        fail("index maintenance needs an index name", DiagnosticCode::InvalidQueryShape);
      put(visibility ? "ALTER INDEX " : rename ? "RENAME INDEX " : "DROP INDEX ");
      if (a.ifExists) {
        if (!mysqlAlterIndexGuard(dialect, a.kind) && !isDorisGrammar(targetExtension))
          fail("target cannot preserve index IF EXISTS");
        put("IF EXISTS ");
      }
      identifier(*a.name);
      if (rename) {
        put(" TO ");
        identifier(*a.newName);
      }
      if (visibility) {
        if (!a.indexVisibility) fail("missing index visibility", DiagnosticCode::InvalidQueryShape);
        mysqlIndexVisibility(*a.indexVisibility);
      }
      break;
    }
    case AlterKind::DropColumn:
      if (!a.name)
        fail("DROP missing column");
      put("DROP COLUMN ");
      if (a.ifExists) {
        if (!pg() && !mssql() && !maria && !tidb && !dameng())
          fail("target cannot preserve DROP COLUMN IF EXISTS");
        put("IF EXISTS ");
      }
      identifier(*a.name);
      break;
    case AlterKind::MySqlTableRebuild:
    case AlterKind::MySqlTableCharacterSet: {
      if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
        fail("table rebuild and character set changes require native MySQL storage semantics");
      if (a.kind == AlterKind::MySqlTableRebuild) {
        put("FORCE");
        break;
      }
      if (!a.mysqlTableCharacterSet)
        fail("missing MySQL character set action", DiagnosticCode::InvalidQueryShape);
      const auto &change = *a.mysqlTableCharacterSet;
      if (change.convertsColumns) put("CONVERT TO CHARACTER SET ");
      else if (change.characterSet) put("DEFAULT CHARACTER SET ");
      if (change.databaseDefault) put("DEFAULT");
      else if (change.characterSet) identifier(*change.characterSet);
      if (change.collation) {
        put(change.characterSet || change.databaseDefault ? " COLLATE " : "DEFAULT COLLATE ");
        identifier(*change.collation);
      }
      break;
    }
    case AlterKind::MySqlIndexKeysMode:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None || !a.mysqlIndexKeysEnabled)
        fail("KEYS index control requires the native MySQL storage engine");
      put(*a.mysqlIndexKeysEnabled ? "ENABLE KEYS" : "DISABLE KEYS");
      break;
    case AlterKind::TableConstraintMode: {
      const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
      const bool oracleStyle = oracle() && (targetExtension == SqlExtension::None || dameng());
      const bool sqlServerStyle = mssql() && targetExtension == SqlExtension::None;
      if (!native || (!oracleStyle && !sqlServerStyle))
        fail("constraint state changes require the source dialect");
      if (!a.tableConstraintMode || d.actions.size() != 1 ||
          (oracleStyle && a.tableConstraintMode->names.size() != 1))
        fail("invalid ALTER TABLE constraint control", DiagnosticCode::InvalidQueryShape);
      const auto &mode = *a.tableConstraintMode;
      if (sqlServerStyle) {
        if (mode.validateExisting) put(*mode.validateExisting ? "WITH CHECK " : "WITH NOCHECK ");
        put(mode.enabled ? "CHECK CONSTRAINT " : "NOCHECK CONSTRAINT ");
      } else {
        put(mode.enabled ? "ENABLE " : "DISABLE ");
        if (!dameng() && mode.validateExisting) put(*mode.validateExisting ? "VALIDATE " : "NOVALIDATE ");
        put("CONSTRAINT ");
      }
      if (mode.names.empty()) put("ALL");
      else separated(mode.names, [&](const auto &constraint) { identifier(constraint); });
      if (dameng() && mode.validateExisting) put(*mode.validateExisting ? " VALIDATE" : " NOVALIDATE");
      break;
    }
    case AlterKind::TableTriggerMode: {
      const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
      const bool oracleStyle = oracle() && (targetExtension == SqlExtension::None || dameng());
      const bool sqlServerStyle = mssql() && targetExtension == SqlExtension::None;
      if (!native || (!oracleStyle && !sqlServerStyle))
        fail("table trigger control requires native trigger semantics");
      if (!a.tableTriggerMode || d.actions.size() != 1 ||
          (oracleStyle && !a.tableTriggerMode->names.empty()))
        fail("invalid ALTER TABLE trigger control", DiagnosticCode::InvalidQueryShape);
      put(a.tableTriggerMode->enabled ? "ENABLE " : "DISABLE ");
      if (oracleStyle) put("ALL TRIGGERS");
      else {
        put("TRIGGER ");
        if (a.tableTriggerMode->names.empty()) put("ALL");
        else separated(a.tableTriggerMode->names, [&](const auto &trigger) { identifier(trigger); });
      }
      break;
    }
    case AlterKind::MySqlSetCheckEnforcement:
    case AlterKind::MySqlSetConstraintEnforcement:
    case AlterKind::MySqlDropCheck:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
        fail("CHECK maintenance requires native MySQL");
      if (!a.name || a.checkEnforced.has_value() != (a.kind != AlterKind::MySqlDropCheck))
        fail("invalid MySQL constraint maintenance action", DiagnosticCode::InvalidQueryShape);
      put(a.kind == AlterKind::MySqlSetConstraintEnforcement ? "ALTER CONSTRAINT " :
          a.checkEnforced ? "ALTER CHECK " : "DROP CHECK ");
      identifier(*a.name);
      if (a.checkEnforced) put(*a.checkEnforced ? " ENFORCED" : " NOT ENFORCED");
      break;
    case AlterKind::SetColumnVisibility:
      if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !dameng()) || program.sourceDialect != dialect ||
          (dameng() && program.sourceExtension != SqlExtension::Dameng) || !a.name || !a.columnVisibility)
        fail("column visibility alteration requires native MySQL or Dameng");
      put("ALTER COLUMN ");
      identifier(*a.name);
      put(a.columnVisibility->visible ? " SET VISIBLE" : dameng() ? " SET NOT VISIBLE" : " SET INVISIBLE");
      break;
    case AlterKind::RenameColumn:
      if (!a.name || !a.newName)
        fail("RENAME missing name");
      put("RENAME COLUMN ");
      identifier(*a.name);
      put(" TO ");
      identifier(*a.newName);
      break;
    case AlterKind::RenameTable:
      if (!a.newName)
        fail("RENAME missing new name");
      put("RENAME TO ");
      identifier(*a.newName);
      break;
    case AlterKind::AlterType:
      if (!a.name || !a.type)
        fail("ALTER TYPE missing fields");
      put("ALTER COLUMN ");
      identifier(*a.name);
      put(mssql() ? " " : " TYPE ");
      type(*a.type);
      if (a.value) {
        put(" USING ");
        expr(q, a.value);
      }
      if (a.nullable)
        put(*a.nullable ? " NULL" : " NOT NULL");
      break;
    case AlterKind::SetGenerationExpression:
    case AlterKind::DropGenerationExpression:
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
        fail("ALTER generation expression requires native PostgreSQL semantics");
      if (!a.name) fail("ALTER generation expression is missing its column");
      put("ALTER COLUMN ");
      identifier(*a.name);
      if (a.kind == AlterKind::SetGenerationExpression) {
        put(" SET EXPRESSION AS (");
        expr(q, a.value);
        put(")");
      } else {
        put(" DROP EXPRESSION");
        if (a.ifExists) put(" IF EXISTS");
      }
      break;
    case AlterKind::SetDefault:
    case AlterKind::DropDefault:
    case AlterKind::SetNotNull:
    case AlterKind::DropNotNull:
      if (!a.name)
        fail("ALTER missing column");
      put("ALTER COLUMN ");
      identifier(*a.name);
      switch (a.kind) {
      case AlterKind::SetDefault:
        if (dialectPrinterTraits(dialect).isTiDbEngine && !a.defaultParenthesized) {
          const auto &value=expression(q,a.value);
          const bool literal=value.kind==ExprKind::Number || value.kind==ExprKind::String ||
            value.kind==ExprKind::Null || value.kind==ExprKind::Boolean;
          const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
            (value.value=="+" || value.value=="-") && expression(q,value.operands.front()).kind==ExprKind::Number;
          if (!literal && !signedNumber) fail("TiDB ALTER DEFAULT expressions require parentheses");
        }
        if (a.defaultOnNull && (!dameng() || program.sourceExtension != SqlExtension::Dameng))
          fail("ON NULL defaults require a proven native target mapping");
        put(a.defaultOnNull ? " SET DEFAULT ON NULL " : " SET DEFAULT ");
        if (a.defaultParenthesized) put("(");
        expr(q, a.value);
        if (a.defaultParenthesized) put(")");
        break;
      case AlterKind::DropDefault:
        put(" DROP DEFAULT");
        break;
      case AlterKind::SetNotNull:
        put(" SET NOT NULL");
        break;
      default:
        put(dameng() ? " SET NULL" : " DROP NOT NULL");
      }
      break;
    case AlterKind::AddConstraint:
      if (!a.constraint)
        fail("ADD missing constraint");
      put("ADD ");
      constraint(q, *a.constraint);
      if (a.postgresNotValid) {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
          fail("deferred validation requires native PostgreSQL constraint semantics");
        put(" NOT VALID");
      }
      break;
    case AlterKind::DropConstraint:
      if (a.constraint && a.constraint->kind == ConstraintKind::PrimaryKey) {
        if (oracle() && (program.sourceDialect != dialect || program.sourceExtension != targetExtension))
          fail("DROP PRIMARY KEY requires original Oracle-style semantics");
        if (!mysql() && !oracle())
          fail("target requires a constraint name to drop a primary key");
        put("DROP PRIMARY KEY");
      } else if (a.constraint && a.constraint->kind == ConstraintKind::Unique) {
        if (!oracle() || !dialectPrinterTraits(program.sourceProfile()).isExactOracleProfile || targetExtension != SqlExtension::None)
          fail("DROP UNIQUE by column list requires Oracle");
        put("DROP UNIQUE ");
        put("(");
        separated(a.constraint->columns, [&](const auto &column) { identifier(column); });
        put(")");
      } else if (a.constraint && a.constraint->kind == ConstraintKind::ForeignKey) {
        if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile ||
            dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None || !a.name)
          fail("DROP FOREIGN KEY requires native MySQL");
        put("DROP FOREIGN KEY ");
        identifier(*a.name);
      } else {
        if (!a.name)
          fail("DROP missing constraint");
        put("DROP CONSTRAINT ");
        if (a.ifExists) {
          if (!pg() && !mssql()) fail("target cannot preserve DROP CONSTRAINT IF EXISTS");
          put("IF EXISTS ");
        }
        identifier(*a.name);
      }
      if (a.oracleConstraintDropOnline &&
          (dialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || targetExtension != SqlExtension::None ||
           !dialectPrinterTraits(program.sourceProfile()).isExactOracleProfile))
        fail("online constraint drops require native Oracle semantics");
      if (a.constraintIndexDrop != ConstraintIndexDrop::Default) {
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            (targetExtension != SqlExtension::None && !dameng()))
          fail("constraint index disposition requires native Oracle or Dameng");
        behavior(a.dropBehavior);
        put(a.constraintIndexDrop == ConstraintIndexDrop::Keep ? " KEEP INDEX" : " DROP INDEX");
      } else if (a.oracleConstraintDropOnline) {
        behavior(a.dropBehavior);
      } else break;
      if (a.oracleConstraintDropOnline) put(" ONLINE");
      return;
    case AlterKind::MySqlSetTablespace:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile || !a.name ||
          dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None)
        fail("InnoDB table placement requires the native MySQL storage model");
      put("TABLESPACE ");
      identifier(*a.name);
      break;
    case AlterKind::PostgresSetAccessMethod:
    case AlterKind::PostgresSetTablespace: {
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile || !pg() || targetExtension != SqlExtension::None)
        fail("table storage changes require native PostgreSQL");
      const bool accessMethod = a.kind == AlterKind::PostgresSetAccessMethod;
      put(accessMethod ? "SET ACCESS METHOD " : "SET TABLESPACE ");
      if (a.name) identifier(*a.name);
      else if (accessMethod) put("DEFAULT");
      else fail("missing TABLESPACE name", DiagnosticCode::InvalidQueryShape);
      break;
    }
    case AlterKind::ModifyConstraint: {
      const bool native = dialect == program.sourceDialect && targetExtension == program.sourceExtension;
      if (!native || !oracle() || (targetExtension != SqlExtension::None && !dameng()))
        fail("constraint changes require original Oracle or Dameng semantics");
      if ((!a.name && (!a.constraint || dameng())) || !a.constraintModification)
        fail("missing constraint state to modify", DiagnosticCode::InvalidQueryShape);
      const auto &state = *a.constraintModification;
      put("MODIFY ");
      if (a.name) {
        put("CONSTRAINT ");
        identifier(*a.name);
      }
      if (a.constraint) {
        if (dameng()) put(" TO ");
        if (!dameng() && a.constraint->kind == ConstraintKind::PrimaryKey) put("PRIMARY KEY");
        else constraint(q, *a.constraint);
      }
      if (state.initiallyDeferred) put(*state.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
      if (state.rely) put(*state.rely ? " RELY" : " NORELY");
      if (state.enabled) put(*state.enabled ? " ENABLE" : " DISABLE");
      if (state.validateExisting) put(*state.validateExisting ? " VALIDATE" : " NOVALIDATE");
      break;
    }
    case AlterKind::DorisColumnOrder:
      if (!a.dorisChange || a.dorisChange->order.empty() || !isDorisGrammar(targetExtension))
        fail("missing Doris ORDER BY column sequence", DiagnosticCode::InvalidQueryShape);
      put("ORDER BY (");
      separated(a.dorisChange->order, [&](const auto &field) { identifier(field); });
      put(")");
      break;
    case AlterKind::ModifyColumn:
      if (!a.column)
        fail("MODIFY missing column");
      put(a.ifExists ? "MODIFY COLUMN IF EXISTS " : isDorisGrammar(targetExtension) ? "MODIFY COLUMN " : "MODIFY ");
      column(q, *a.column, oracle());
      break;
    case AlterKind::ChangeColumn:
      if (!a.column || !a.name)
        fail("CHANGE missing fields");
      put(a.ifExists ? "CHANGE COLUMN IF EXISTS " : "CHANGE COLUMN ");
      identifier(*a.name);
      put(" ");
      column(q, *a.column);
      break;
    }
    if (a.mysqlPlacement) {
      const auto &position = *a.mysqlPlacement;
      if (!mysqlPlacementSupported({dialect, targetExtension}, a.kind, position.kind))
        fail("target cannot preserve column placement");
      if (position.kind == MySqlColumnPosition::First) put(" FIRST");
      else {
        if (!position.anchor) fail("missing column position anchor");
        put(position.kind == MySqlColumnPosition::Before ? " BEFORE " : " AFTER ");
        identifier(*position.anchor);
      }
    }
    if (const auto &change = a.dorisChange) {
      if (change->group && change->group->end != a.origin.end) return;
      if (!isDorisGrammar(targetExtension) || targetExtension != program.sourceExtension || dialect != program.sourceDialect)
        fail("Doris schema changes require the original table model");
      if (change->first) put(" FIRST");
      if (change->after) { put(" AFTER "); identifier(*change->after); }
      if (change->rollup) {
        put(a.kind == AlterKind::AddColumn ? " TO " : " FROM ");
        identifier(*change->rollup);
      }
      dorisProperties(change->properties);
    }
    behavior(a.dropBehavior);
  });
  if (d.tableComment) {
    if (!mysql() || !d.engine.empty() || d.mysqlNdbStorage)
      fail("ALTER TABLE COMMENT requires a supported MySQL table option list");
    put(d.actions.empty() ? " COMMENT=" : ", COMMENT=");
    literal(*d.tableComment);
  }
  mysqlDdlDirectives(d);
  if (d.partition) tablePartition(q, *d.partition);
  if (d.partitionOperation) {
    using Kind = PartitionOperationKind;
    const auto &operation = *d.partitionOperation;
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::MySql))
      fail("partition operation requires explicit mapping for this target");
    put(!d.mysqlAlterDirectives.empty() && operation.kind != Kind::Remove ? ", " : " ");
    put(partitionOperationName(operation.kind));
    const auto emitDefinitions = [&] {
      if (!operation.partitionMethod || operation.definitions.empty())
        fail("partition operation requires definitions");
      const auto &first = operation.definitions.front();
      const auto width = first.values.empty() ? 1 : first.values.front().size();
      partitionDefinitions(q, operation.definitions, *operation.partitionMethod, width, true);
    };
    switch (operation.kind) {
    case Kind::Remove:
      break;
    case Kind::Add:
      if (!operation.definitions.empty()) {
        emitDefinitions();
        break;
      }
      put(" PARTITIONS");
      [[fallthrough]];
    case Kind::Coalesce:
      if (!operation.count || !*operation.count || *operation.count > 8192)
        fail("partition operation requires a valid count");
      put(" " + std::to_string(*operation.count));
      break;
    case Kind::Exchange:
      if (operation.targets.size() != 1 || operation.exchangeTable.empty())
        fail("EXCHANGE PARTITION requires a partition and table");
      put(" ");
      identifier(operation.targets.front());
      put(" WITH TABLE ");
      name(operation.exchangeTable);
      if (operation.validation)
        put(*operation.validation ? " WITH VALIDATION" : " WITHOUT VALIDATION");
      break;
    case Kind::Reorganize:
      if (!operation.targets.empty() || !operation.definitions.empty()) {
        if (operation.targets.empty()) fail("REORGANIZE PARTITION requires existing names");
        put(" ");
        separated(operation.targets, [&](const auto &target) { identifier(target); });
        put(" INTO");
        emitDefinitions();
      }
      break;
    default:
      if (operation.all) {
        if (operation.kind == Kind::Drop) fail("DROP PARTITION requires explicit partition names");
        put(" ALL");
      } else {
        if (operation.targets.empty()) fail("partition operation requires partition names");
        put(" ");
        separated(operation.targets, [&](const auto &target) { identifier(target); });
      }
      if (operation.kind == Kind::DiscardTablespace || operation.kind == Kind::ImportTablespace)
        put(" TABLESPACE");
      break;
    }
  }
}

} // namespace quesail::sql::compiler::printer_detail
