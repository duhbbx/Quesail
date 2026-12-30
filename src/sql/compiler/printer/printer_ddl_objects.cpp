#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"

namespace quesail::sql::compiler::printer_detail {

void Printer::postgresPartitionBounds(const ModelStatement &q, const PgPartitionBounds &bounds) {
  using Kind = PgPartitionBoundKind;
  if (bounds.kind == Kind::Default) {
    put(" DEFAULT");
    return;
  }
  put(" FOR VALUES ");
  if (bounds.kind == Kind::Hash) {
    put("WITH (MODULUS ");
    put(std::to_string(bounds.modulus));
    put(", REMAINDER ");
    put(std::to_string(bounds.remainder));
    put(")");
    return;
  }
  const auto values = [&](const auto &list) {
    put("(");
    separated(list, [&](const auto &datum) {
      if (datum.kind == PgPartitionDatumKind::Minimum) put("MINVALUE");
      else if (datum.kind == PgPartitionDatumKind::Maximum) put("MAXVALUE");
      else expr(q, datum.expression, ExpressionRoot::Delimited);
    });
    put(")");
  };
  if (bounds.kind == Kind::List) {
    put("IN ");
    values(bounds.lower);
    return;
  }
  put("FROM ");
  values(bounds.lower);
  put(" TO ");
  values(bounds.upper);
}
void Printer::postgresReindex(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresReindex)
    fail("REINDEX requires PostgreSQL index-storage and locking semantics");
  const auto &command = *q.ext().postgresReindex;
  put("REINDEX");
  bool opened = false;
  const auto option = [&](std::string_view spelling) {
    put(opened ? ", " : " (");
    opened = true;
    put(spelling);
  };
  if (command.verbose) {
    option("VERBOSE");
    if (!*command.verbose) put(" OFF");
  }
  if (command.concurrently) {
    option("CONCURRENTLY");
    if (!*command.concurrently) put(" OFF");
  }
  if (command.tablespace) {
    option("TABLESPACE ");
    identifier(*command.tablespace);
  }
  if (opened) put(")");
  put(" ");
  put(pgReindexTargetName(command.target));
  if (command.concurrentlyKeyword) put(" CONCURRENTLY");
  if (!command.name.empty()) {
    put(" ");
    name(command.name);
  }
}
void Printer::postgresPublication(const ModelStatement &q) {
  using Action = PgPublicationAction;
  using Kind = PgPublicationMemberKind;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresPublication)
    fail("publication SQL requires native PostgreSQL logical replication");
  const auto &command = *q.ext().postgresPublication;
  if (command.names.empty()) fail("publication statement has no name");
  const auto action = command.action;
  const bool create = action == Action::Create, drop = action == Action::Drop;
  put(create ? "CREATE PUBLICATION " : drop ? "DROP PUBLICATION " : "ALTER PUBLICATION ");
  if (command.ifExists) put("IF EXISTS ");
  separated(command.names, [&](const auto &value) { identifier(value); });
  if (drop) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  const auto members = [&](const auto &list) {
    std::optional<bool> tables;
    for (const auto &member : list) {
      const bool isTable = member.kind == Kind::Table;
      if (tables) put(", ");
      if (!tables || *tables != isTable) put(isTable ? "TABLE " : "TABLES IN SCHEMA ");
      tables = isTable;
      if (member.kind == Kind::CurrentSchema) put("CURRENT_SCHEMA");
      else {
        if (member.inheritance == TableInheritance::Only) put("ONLY ");
        name(member.name);
        if (member.inheritance == TableInheritance::IncludeDescendants) put("*");
        if (!member.columns.empty()) {
          put(" (");
          separated(member.columns, [&](const auto &column) { identifier(column); });
          put(")");
        }
        if (member.filter) {
          put(" WHERE (");
          expr(program.at(member.filter->scope - 1), member.filter->expression, ExpressionRoot::Delimited);
          put(")");
        }
      }
    }
  };
  if (action == Action::Owner) {
    put(" OWNER TO ");
    if (!command.owner) fail("publication owner is missing");
    if (command.owner->name) identifier(*command.owner->name);
    else put(postgresRoleReferenceName(command.owner->kind));
  } else if (action == Action::Rename) {
    if (!command.rename) fail("publication replacement name is missing");
    put(" RENAME TO ");
    identifier(*command.rename);
  } else if (!command.members.empty() || command.allTables || command.allSequences) {
    put(" ");
    put(create ? "FOR" : pgPublicationActionName(action));
    put(" ");
    if (command.allTables) {
      put("ALL TABLES");
      if (!command.exclusions.empty()) {
        put(" EXCEPT (");
        members(command.exclusions);
        put(")");
      }
    }
    if (command.allSequences) put(command.allTables ? ", ALL SEQUENCES" : "ALL SEQUENCES");
    if (!command.members.empty()) members(command.members);
  }
  if (command.options) {
    put(create ? " WITH (" : " SET (");
    const auto &options = *command.options;
    bool hasOption = false;
    const auto option = [&](std::string_view name) {
      if (hasOption) put(", ");
      put(name);
      put(" = ");
      hasOption = true;
    };
    if (options.publish) {
      option("publish");
      literal(pgPublicationOperationsText(*options.publish));
    }
    if (options.viaPartitionRoot) {
      option("publish_via_partition_root");
      put(*options.viaPartitionRoot ? "TRUE" : "FALSE");
    }
    if (options.generatedColumns) {
      option("publish_generated_columns");
      literal(*options.generatedColumns == PgPublicationGeneratedColumns::Stored ? "stored" : "none");
    }
    put(")");
  }
}
void Printer::postgresSubscription(const ModelStatement &q) {
  using Action = PgSubscriptionAction;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresSubscription)
    fail("subscription SQL requires native PostgreSQL logical replication");
  const auto &command = *q.ext().postgresSubscription;
  const auto action = command.action;
  put(action == Action::Create ? "CREATE SUBSCRIPTION " : action == Action::Drop ? "DROP SUBSCRIPTION " : "ALTER SUBSCRIPTION ");
  if (command.ifExists) put("IF EXISTS ");
  identifier(command.name);
  if (action == Action::Drop) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (action != Action::Create && action != Action::Connection && action != Action::Server) {
    put(" ");
    put(pgSubscriptionActionName(action));
  }
  if (command.connection) {
    put(" CONNECTION ");
    literal(*command.connection);
  } else if (command.server) {
    put(" SERVER ");
    identifier(*command.server);
  }
  if (!command.publications.empty()) {
    put(action == Action::Create ? " PUBLICATION " : " ");
    separated(command.publications, [&](const auto &publication) { identifier(publication); });
  }
  if (action == Action::Skip) {
    put(" (lsn = ");
    if (command.skipLsn) literal(pgWalPositionText(*command.skipLsn));
    else put("NONE");
    put(")");
  }
  if (action == Action::Owner) {
    if (!command.owner) fail("subscription owner is missing");
    put(" ");
    if (command.owner->name) identifier(*command.owner->name);
    else put(postgresRoleReferenceName(command.owner->kind));
  }
  if (action == Action::Rename) {
    if (!command.rename) fail("subscription replacement name is missing");
    put(" ");
    identifier(*command.rename);
  }
  if (!command.settings.empty()) {
    put(action == Action::SetOptions ? " (" : " WITH (");
    separated(command.settings, [&](const auto &option) {
      put(pgSubscriptionOptionName(option.option));
      put(" = ");
      if (const auto *boolean = std::get_if<bool>(&option.value)) put(*boolean ? "TRUE" : "FALSE");
      else if (const auto *integer = std::get_if<std::int32_t>(&option.value)) put(std::to_string(*integer));
      else if (const auto *duration = std::get_if<PgSubscriptionDuration>(&option.value)) literal(duration->setting);
      else literal(std::get<std::string>(option.value));
    });
    put(")");
  }
}
void Printer::postgresRepack(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresRepack)
    fail("REPACK requires PostgreSQL storage and locking semantics");
  const auto &command = *q.ext().postgresRepack;
  put("REPACK");
  bool opened = false;
  const auto option = [&](PgRepackOption kind, const std::optional<bool> &enabled) {
    if (!enabled) return;
    put(opened ? ", " : " (");
    opened = true;
    put(pgRepackOptionName(kind));
    if (!*enabled) put(" OFF");
  };
  option(PgRepackOption::Verbose, command.settings.verbose);
  option(PgRepackOption::Analyze, command.settings.analyze);
  option(PgRepackOption::Concurrently, command.settings.concurrently);
  if (opened) put(")");
  if (!command.table.empty()) {
    put(" ");
    name(command.table);
    if (!command.columns.empty()) {
      put(" (");
      separated(command.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  }
  if (command.usingIndex) {
    put(" USING INDEX");
    if (command.index) {
      put(" ");
      identifier(*command.index);
    }
  }
}
void Printer::postgresWalWait(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresWalWait)
    fail("WAIT FOR LSN requires the native PostgreSQL WAL protocol");
  const auto &command = *q.ext().postgresWalWait;
  put("WAIT FOR LSN ");
  literal(pgWalPositionText(command.lsn));
  bool opened = false;
  const auto option = [&](std::string_view keyword) {
    put(opened ? ", " : " WITH (");
    opened = true;
    put(keyword);
  };
  if (command.mode) {
    option("MODE ");
    literal(std::string(pgWalWaitModeName(*command.mode)));
  }
  if (command.timeoutMilliseconds) {
    option("TIMEOUT ");
    literal(std::to_string(*command.timeoutMilliseconds));
  }
  if (command.noThrow) {
    option("NO_THROW");
    if (!*command.noThrow) put(" OFF");
  }
  if (opened) put(")");
}
void Printer::mySqlPrivilege(const ModelStatement &q) {
  if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
      program.sourceExtension != SqlExtension::None)
    fail("MySQL privileges require native account, grant and authorization semantics");
  const auto &grant = *q.ext().mySqlPrivilege;
  if (grant.grantees.empty()) fail("missing MySQL grantees", DiagnosticCode::InvalidQueryShape);
  const bool revoke = q.kind == StatementKind::Revoke;
  put(revoke ? "REVOKE " : "GRANT ");
  if (grant.ifExists) put("IF EXISTS ");
  switch (grant.form) {
  case MySqlPrivilegeForm::Objects:
    if (grant.items.empty()) fail("missing MySQL privileges", DiagnosticCode::InvalidQueryShape);
    separated(grant.items, [&](const auto &item) {
      if (!mySqlPrivilegeName(item.privilege)) fail("invalid MySQL privilege name", DiagnosticCode::InvalidQueryShape);
      put(item.privilege);
      if (item.privilege == "ALL") put(" PRIVILEGES");
      if (!item.columns.empty()) {
        put(" (");
        separated(item.columns, [&](const auto &column) { identifier(column); });
        put(")");
      }
    });
    put(" ON ");
    switch (grant.scope) {
    case MySqlPrivilegeScope::CurrentDatabase: put("*"); break;
    case MySqlPrivilegeScope::Global: put("*.*"); break;
    case MySqlPrivilegeScope::Database: name(grant.target); put(".*"); break;
    case MySqlPrivilegeScope::Table: name(grant.target); break;
    case MySqlPrivilegeScope::Function: put("FUNCTION "); name(grant.target); break;
    case MySqlPrivilegeScope::Procedure: put("PROCEDURE "); name(grant.target); break;
    }
    break;
  case MySqlPrivilegeForm::Roles:
    if (grant.roles.empty()) fail("missing MySQL role list", DiagnosticCode::InvalidQueryShape);
    mySqlAccounts(grant.roles);
    break;
  case MySqlPrivilegeForm::Proxy:
    if (!grant.proxyTarget) fail("missing MySQL proxy target", DiagnosticCode::InvalidQueryShape);
    put("PROXY ON ");
    mySqlAccount(*grant.proxyTarget);
    break;
  case MySqlPrivilegeForm::RevokeAll:
    put("ALL PRIVILEGES, GRANT OPTION");
    break;
  }
  put(revoke ? " FROM " : " TO ");
  mySqlAccounts(grant.grantees);
  if (grant.grantOption) put(" WITH GRANT OPTION");
  if (grant.adminOption) put(" WITH ADMIN OPTION");
  if (grant.grantor) {
    put(" AS ");
    mySqlAccount(*grant.grantor);
    if (grant.grantorRoleMode) {
      put(" WITH ROLE ");
      mySqlRoleSelection(*grant.grantorRoleMode, grant.grantorRoles);
    }
  }
  if (grant.ignoreUnknownUser) put(" IGNORE UNKNOWN USER");
}
void Printer::oraclePrivilege(const ModelStatement &q) {
  if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None || !q.ext().oraclePrivilege)
    fail("Oracle privileges require native scope, ownership and delegation semantics");
  const auto &grant = *q.ext().oraclePrivilege;
  const bool revoke = q.kind == StatementKind::Revoke;
  if (grant.items.empty() || grant.grantees.empty()) fail("missing Oracle privileges or grantees", DiagnosticCode::InvalidQueryShape);
  put(revoke ? "REVOKE " : "GRANT ");
  separated(grant.items, [&](const auto &item) {
    if (item.role) identifier(*item.role);
    else {
      if (!oraclePrivilegeKeyword(item.keyword, grant.targetKind)) fail("invalid Oracle privilege name", DiagnosticCode::InvalidQueryShape);
      put(item.keyword);
      if (item.keyword == "ALL") put(" PRIVILEGES");
    }
    if (!item.columns.empty()) {
      if (revoke) fail("Oracle revokes require the object privilege", DiagnosticCode::InvalidQueryShape);
      put(" (");
      separated(item.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
  });
  if (grant.targetKind) {
    put(" ON ");
    if (const auto target = oraclePrivilegeTargetName(*grant.targetKind); !target.empty()) {
      put(target);
      put(" ");
    }
    name(grant.target);
  }
  put(revoke ? " FROM " : " TO ");
  separated(grant.grantees, [&](const auto &grantee) {
    if (grantee.name) identifier(*grantee.name);
    else put("PUBLIC");
  });
  if (grant.hierarchy) put(" WITH HIERARCHY OPTION");
  if (const auto option = oraclePrivilegeDelegationName(grant.delegation); !option.empty()) {
    put(" WITH ");
    put(option);
    put(" OPTION");
  }
  if (grant.cascadeConstraints) put(" CASCADE CONSTRAINTS");
  if (grant.force) put(" FORCE");
  if (grant.container == OraclePrivilegeContainer::Current) put(" CONTAINER = CURRENT");
  else if (grant.container == OraclePrivilegeContainer::All) put(" CONTAINER = ALL");
}
void Printer::postgresRoutineIdentity(const BasicRoutineIdentity<std::string, std::vector<std::string>> &signature) {
  if (!pg()) fail("target cannot express PostgreSQL routine signatures");
  put("(");
  separated(signature.arguments, [&](const auto &argument) {
    switch (argument.mode) {
    case RoutineIdentityMode::Implicit: break;
    case RoutineIdentityMode::In: put("IN "); break;
    case RoutineIdentityMode::Out: put("OUT "); break;
    case RoutineIdentityMode::InOut: put("INOUT "); break;
    case RoutineIdentityMode::Variadic: put("VARIADIC "); break;
    }
    if (argument.name) {
      identifier(*argument.name);
      put(" ");
    }
    if (argument.type.anchor == TypeAnchor::Type) {
      name(argument.type.name);
      put("%TYPE");
    } else {
      type(argument.type);
    }
  });
  put(")");
}
void Printer::postgresSearchPathSetting(const PgSearchPath &setting) {
  if (setting.action == PgSearchPathAction::Show) put("SHOW search_path");
  else if (setting.action == PgSearchPathAction::Reset) put("RESET search_path");
  else {
    put(setting.action == PgSearchPathAction::SetLocal ? "SET LOCAL search_path TO " : "SET search_path TO ");
    if (setting.useDefault) put("DEFAULT");
    else if (setting.schemas.empty()) put("NULL");
    else separated(setting.schemas, [&](const auto &entry) {
      if (!entry.numeric) literal(entry.name);
      else if (signedNumeric(entry.name)) put(entry.name);
      else fail("invalid numeric search_path value", DiagnosticCode::InvalidQueryShape);
    });
  }
}

void Printer::postgresParameterSetting(const PgRuntimeSetting &setting) {
  if (setting.redshiftAssignment && targetExtension != SqlExtension::Redshift)
    fail("Redshift SUPER configuration requires the source dialect");

  const bool set = setting.action == PgSettingAction::Set || setting.action == PgSettingAction::SetLocal;
  const bool zone = setting.form == PgSettingForm::TimeZone;
  if (const auto &system = setting.system) {
    if (program.sourceExtension != targetExtension || !usesCoreSqlGrammar(targetExtension))
      fail("ALTER SYSTEM requires the same PostgreSQL product and configuration scope");
    if (zone || (setting.action != PgSettingAction::Set && setting.action != PgSettingAction::Reset))
      fail("ALTER SYSTEM requires a persistent SET or RESET", DiagnosticCode::InvalidQueryShape);
    if ((system->cluster || system->reload || system->force) &&
        !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbAlterSystemOptions))
      fail("ALTER SYSTEM options require PolarDB PostgreSQL");
    put("ALTER SYSTEM ");
    if (system->cluster) put("FOR CLUSTER ");
    if (system->reload) put("RELOAD ");
    if (system->force) put("FORCE ");
  }
  if (setting.action == PgSettingAction::Show) put("SHOW ");
  else if (setting.action == PgSettingAction::Reset) put("RESET ");
  else put(setting.action == PgSettingAction::SetLocal ? "SET LOCAL " : "SET ");
  if (setting.form == PgSettingForm::All) {
    if (set) fail("invalid PostgreSQL ALL assignment", DiagnosticCode::InvalidQueryShape);
    put("ALL");
    return;
  }
  if (zone) put("TIME ZONE");
  else {
    if (setting.parameter.empty()) fail("missing PostgreSQL parameter name", DiagnosticCode::InvalidQueryShape);
    name(setting.parameter);
  }
  if (!set) return;
  put(zone ? " " : " TO ");
  if (setting.values.empty() || (zone && setting.values.size() != 1))
    fail("invalid PostgreSQL parameter value count", DiagnosticCode::InvalidQueryShape);
  separated(setting.values, [&](const PgSettingValue &value) {
    switch (value.kind) {
    case PgSettingValueKind::Text:
      literal(value.value);
      break;
    case PgSettingValueKind::Number:
      if (!signedNumeric(value.value)) fail("invalid PostgreSQL setting number", DiagnosticCode::InvalidQueryShape);
      put(value.value);
      break;
    case PgSettingValueKind::Default:
    case PgSettingValueKind::EmptyList:
      if (setting.values.size() != 1 || (zone && value.kind == PgSettingValueKind::EmptyList))
        fail("invalid PostgreSQL default or empty-list setting", DiagnosticCode::InvalidQueryShape);
      put(value.kind == PgSettingValueKind::Default ? "DEFAULT" : "NULL");
      break;
    case PgSettingValueKind::Interval:
      if (!zone) fail("interval setting requires SET TIME ZONE", DiagnosticCode::InvalidQueryShape);
      put("INTERVAL");
      if (value.intervalPrecision) {
        if (*value.intervalPrecision < 0 || value.intervalFields != PgSettingIntervalFields::Unspecified)
          fail("invalid PostgreSQL time zone interval precision", DiagnosticCode::InvalidQueryShape);
        put("(" + std::to_string(*value.intervalPrecision) + ")");
      }
      put(" ");
      literal(value.value);
      if (value.intervalFields == PgSettingIntervalFields::Hour) put(" HOUR");
      else if (value.intervalFields == PgSettingIntervalFields::HourToMinute) put(" HOUR TO MINUTE");
      break;
    }
  });
}

void Printer::postgresEventTrigger(const ModelStatement &query) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
      !query.ext().postgresEventTrigger)
    fail("event triggers require PostgreSQL event and function semantics");
  using Action = PgEventTriggerAction;
  const auto &trigger = *query.ext().postgresEventTrigger;
  const auto action = trigger.action;
  put(action == Action::Create ? "CREATE " : action == Action::Drop ? "DROP " :
      action == Action::Comment ? "COMMENT ON " : "ALTER ");
  put("EVENT TRIGGER ");
  if (trigger.guarded) put("IF EXISTS ");
  identifier(trigger.name);
  switch (action) {
  case Action::Create:
    put(" ON ");
    put(postgresEventTriggerEventName(trigger.event));
    if (!trigger.tags.empty()) {
      put(" WHEN TAG IN (");
      separated(trigger.tags, [&](const auto &tag) { literal(tag); });
      put(")");
    }
    put(trigger.executeProcedure ? " EXECUTE PROCEDURE " : " EXECUTE FUNCTION ");
    name(trigger.function);
    put("()");
    break;
  case Action::FireMode:
    switch (trigger.fireMode) {
    case PgTableFireMode::Origin: put(" ENABLE"); break;
    case PgTableFireMode::Disabled: put(" DISABLE"); break;
    case PgTableFireMode::Replica: put(" ENABLE REPLICA"); break;
    case PgTableFireMode::Always: put(" ENABLE ALWAYS"); break;
    }
    break;
  case Action::Rename:
    if (!trigger.rename) fail("missing event trigger rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*trigger.rename);
    break;
  case Action::Owner:
    if (!trigger.owner) fail("missing event trigger owner", DiagnosticCode::InvalidQueryShape);
    put(" OWNER TO ");
    if (trigger.owner->name) identifier(*trigger.owner->name);
    else if (const auto role = postgresRoleReferenceName(trigger.owner->kind); !role.empty()) put(role);
    else fail("unknown event trigger owner", DiagnosticCode::InvalidQueryShape);
    break;
  case Action::Comment:
    put(" IS ");
    if (trigger.comment) literal(*trigger.comment);
    else put("NULL");
    break;
  case Action::Drop:
    if (trigger.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (trigger.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    break;
  }
}

void Printer::postgresForeignOptions(const std::vector<PgForeignOption> &options, bool leadingSpace) {
  if (options.empty()) return;
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension))
    fail("foreign-data options require the native wrapper validator");
  put(leadingSpace ? " OPTIONS (" : "OPTIONS (");
  separated(options, [&](const auto &option) {
    using Action = PgForeignOptionAction;
    switch (option.action) {
    case Action::Implicit: break;
    case Action::Add: put("ADD "); break;
    case Action::Set: put("SET "); break;
    case Action::Drop: put("DROP "); break;
    }
    identifier(option.name);
    if (option.value) {
      put(" ");
      literal(*option.value);
    }
  });
  put(")");
}

void Printer::postgresForeignData(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresForeignData)
    fail("foreign-data commands require PostgreSQL wrapper and connection semantics");
  using Action = PgForeignDataAction;
  using Object = PgForeignDataObject;
  using Filter = PgForeignTableFilter;
  const auto &command = *q.ext().postgresForeignData;
  const auto id = [&](const auto &value) {
    if (!value) fail("missing PostgreSQL foreign-data identifier", DiagnosticCode::InvalidQueryShape);
    identifier(*value);
  };
  const auto principal = [&](const auto &role) {
    if (!role) fail("missing foreign-data role", DiagnosticCode::InvalidQueryShape);
    if (role->kind == PgRoleReferenceKind::Named) id(role->name);
    else if (const auto spelling = postgresRoleReferenceName(role->kind); !spelling.empty()) put(spelling);
    else fail("unknown foreign-data role", DiagnosticCode::InvalidQueryShape);
  };
  if (command.action == Action::Import) {
    put("IMPORT FOREIGN SCHEMA ");
    id(command.name);
    if (command.filter != Filter::All) {
      put(command.filter == Filter::Limit ? " LIMIT TO (" : " EXCEPT (");
      separated(command.tables, [&](const auto &entry) { identifier(entry); });
      put(")");
    }
    put(" FROM SERVER ");
    id(command.server);
    put(" INTO ");
    id(command.namespaceTarget);
    postgresForeignOptions(command.options);
    return;
  }
  const bool creating = command.action == Action::Create;
  const bool dropping = command.action == Action::Drop;
  put(creating ? "CREATE " : dropping ? "DROP " : "ALTER ");
  switch (command.object) {
  case Object::Wrapper: put("FOREIGN DATA WRAPPER "); break;
  case Object::Server: put("SERVER "); break;
  case Object::UserMapping: put("USER MAPPING "); break;
  case Object::Schema: fail("invalid foreign-data command", DiagnosticCode::InvalidQueryShape);
  }
  if (command.guarded) put(creating ? "IF NOT EXISTS " : "IF EXISTS ");
  if (command.object == Object::UserMapping) {
    put("FOR ");
    principal(command.principal);
    put(" SERVER ");
    id(command.server);
  } else {
    id(command.name);
  }
  if (dropping) {
    if (command.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    else if (command.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (command.owner) {
    put(" OWNER TO ");
    principal(command.owner);
    return;
  }
  if (command.rename) {
    put(" RENAME TO ");
    id(command.rename);
    return;
  }
  if (command.serverType) {
    put(" TYPE ");
    literal(*command.serverType);
  }
  if (command.setVersion) {
    put(" VERSION ");
    if (command.serverVersion) literal(*command.serverVersion);
    else put("NULL");
  }
  if (command.wrapper) {
    put(" FOREIGN DATA WRAPPER ");
    id(command.wrapper);
  }
  const auto callback = [&](std::string_view kind, const auto &function) {
    if (!function) return;
    put(function->empty() ? " NO " : " ");
    put(kind);
    if (!function->empty()) {
      put(" ");
      name(*function);
    }
  };
  callback("HANDLER", command.handler);
  callback("VALIDATOR", command.validator);
  callback("CONNECTION", command.connection);
  postgresForeignOptions(command.options);
}

void Printer::postgresRole(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresRole)
    fail("role administration requires PostgreSQL cluster role and authentication semantics");
  using Action = PgRoleAction;
  const auto &role = *q.ext().postgresRole;
  const auto principal = [&](const ModelPgRole::Reference &ref) {
    if (ref.kind == PgRoleReferenceKind::Named && ref.name) identifier(*ref.name);
    else if (const auto spelling = postgresRoleReferenceName(ref.kind); !spelling.empty()) put(spelling);
    else fail("missing PostgreSQL role name", DiagnosticCode::InvalidQueryShape);
  };
  put(role.action == Action::Create ? "CREATE " : role.action == Action::Drop ? "DROP " : "ALTER ");
  switch (role.spelling) {
  case PgRoleSpelling::Role: put("ROLE "); break;
  case PgRoleSpelling::User: put("USER "); break;
  case PgRoleSpelling::Group: put("GROUP "); break;
  }
  if (role.ifExists) put("IF EXISTS ");
  if (role.all) put("ALL");
  else if (!role.targets.empty()) separated(role.targets, principal);
  else fail("missing PostgreSQL role target", DiagnosticCode::InvalidQueryShape);
  switch (role.action) {
  case Action::Drop:
    return;
  case Action::Rename:
    if (!role.newName) fail("missing PostgreSQL role rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*role.newName);
    return;
  case Action::AddMembers:
  case Action::DropMembers:
    put(role.action == Action::AddMembers ? " ADD USER " : " DROP USER ");
    separated(role.members, principal);
    return;
  case Action::Configure:
    if (!role.setting) fail("missing PostgreSQL role configuration", DiagnosticCode::InvalidQueryShape);
    if (role.database) {
      put(" IN DATABASE ");
      identifier(*role.database);
    }
    put(" ");
    postgresPersistedSetting(*role.setting);
    return;
  case Action::Create:
  case Action::Alter:
    break;
  }
  for (const auto &entry : role.flags) {
    const auto flagKind = entry.first;
    const auto enabled = entry.second;
    const auto spelling = std::find_if(postgresRoleFlags.begin(), postgresRoleFlags.end(),
        [&](const auto &flag) { return flag.kind == flagKind; });
    if (spelling == postgresRoleFlags.end()) fail("invalid PostgreSQL role attribute", DiagnosticCode::InvalidQueryShape);
    put(" ");
    put(enabled ? spelling->enabled : spelling->disabled);
  }
  if (role.connectionLimit) put(" CONNECTION LIMIT " + std::to_string(*role.connectionLimit));
  if (role.password) {
    put(role.password->encrypted ? " ENCRYPTED PASSWORD " : " PASSWORD ");
    if (role.password->value) literal(*role.password->value);
    else put("NULL");
  }
  if (role.validUntil) {
    put(" VALID UNTIL ");
    literal(*role.validUntil);
  }
  if (role.sysid) put(" SYSID " + std::to_string(*role.sysid));
  for (const auto &membership : role.membership) {
    switch (membership.kind) {
    case PgRoleMembership::InRole: put(" IN ROLE "); break;
    case PgRoleMembership::Members: put(" ROLE "); break;
    case PgRoleMembership::Administrators: put(" ADMIN "); break;
    }
    separated(membership.roles, principal);
  }
}

void Printer::postgresPrivilege(const ModelStatement &q) {
  if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresPrivilege)
    fail("PostgreSQL privileges require native roles, ownership and grant semantics");
  const auto &change = *q.ext().postgresPrivilege;
  const bool revoke = q.kind == StatementKind::Revoke;
  const auto principal = [&](const auto &role) {
    if (role.kind == PgRoleReferenceKind::Named && role.name) identifier(*role.name);
    else if (const auto keyword = postgresRoleReferenceName(role.kind); !keyword.empty()) put(keyword);
    else fail("missing PostgreSQL role name", DiagnosticCode::InvalidQueryShape);
  };
  put(revoke ? "REVOKE " : "GRANT ");
  if (change.revokeOption) {
    if (!revoke) fail("only REVOKE accepts OPTION FOR", DiagnosticCode::InvalidQueryShape);
    put(postgresPrivilegeOptionName(*change.revokeOption));
    put(" OPTION FOR ");
  }
  if (change.objectKind) {
    if (change.privileges.empty() || change.objects.empty()) fail("missing PostgreSQL privilege or target", DiagnosticCode::InvalidQueryShape);
    separated(change.privileges, [&](const auto &privilege) {
      put(postgresPrivilegeName(privilege.kind));
      if (privilege.kind == PgPrivilege::All) put(" PRIVILEGES");
      if (!privilege.columns.empty()) {
        put(" (");
        separated(privilege.columns, [&](const auto &column) { identifier(column); });
        put(")");
      }
    });
    put(change.allInSchema ? " ON ALL " : " ON ");
    const auto targetKind = postgresPrivilegeObjectName(*change.objectKind, change.allInSchema);
    if (targetKind.empty()) fail("invalid PostgreSQL privilege object", DiagnosticCode::InvalidQueryShape);
    put(targetKind);
    put(change.allInSchema ? " IN SCHEMA " : " ");
    separated(change.objects, [&](const auto &target) {
      if (target.oid) put(std::to_string(*target.oid));
      else name(target.name);
      if (target.signature) postgresRoutineIdentity(*target.signature);
    });
  } else {
    if (change.roles.empty()) fail("missing membership role", DiagnosticCode::InvalidQueryShape);
    separated(change.roles, [&](const auto &role) { identifier(role); });
  }
  put(revoke ? " FROM " : " TO ");
  if (change.grantees.empty()) fail("missing PostgreSQL grantee", DiagnosticCode::InvalidQueryShape);
  separated(change.grantees, principal);
  if (!change.options.empty()) {
    put(" WITH ");
    separated(change.options, [&](const auto &option) {
      put(postgresPrivilegeOptionName(option.first));
      put(option.second ? " OPTION" : " FALSE");
    });
  }
  if (change.grantor) {
    put(" GRANTED BY ");
    principal(*change.grantor);
  }
  if (change.behavior == DropBehavior::Cascade) put(" CASCADE");
  else if (change.behavior == DropBehavior::Restrict) put(" RESTRICT");
}
void Printer::postgresPersistedSetting(const PgRoleSetting &setting) {
  if (const auto *parameter = std::get_if<PgRuntimeSetting>(&setting)) postgresParameterSetting(*parameter);
  else if (const auto *path = std::get_if<PgSearchPath>(&setting)) postgresSearchPathSetting(*path);
  else {
    put("SET ");
    name(std::get<PgRoleSettingFromCurrent>(setting).parameter);
    put(" FROM CURRENT");
  }
}

void Printer::postgresNamespace(const ModelStatement &statement, const ModelDdl &ddl) {
  const auto &ns = *ddl.postgresNamespace;
  const bool openGauss = targetExtension == SqlExtension::OpenGauss && ddl.object == ObjectKind::Database;
  const bool core = usesCoreSqlGrammar(program.sourceExtension) && usesCoreSqlGrammar(targetExtension);
  if (!pg() || program.sourceDialect != dialect || (!core && !(openGauss && program.sourceExtension == targetExtension)))
    fail("PostgreSQL database and schema options require their native target");
  const auto object = ddl.object == ObjectKind::Schema ? "SCHEMA" : "DATABASE";
  const auto role = [&](const BasicPgRoleReference<std::string> &owner) {
    if (owner.name) identifier(*owner.name);
    else put(postgresRoleReferenceName(owner.kind));
  };
  const auto emitOptions = [&] {
    for (const auto &option : ns.options) {
      put(" ");
      put(postgresDatabaseOption(option.kind).name);
      put(" ");
      std::visit([&](const auto &value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, std::monostate>) put("DEFAULT");
        else if constexpr (std::is_same_v<Value, PgDatabaseNameValue<std::string>>) identifier(value.name);
        else if constexpr (std::is_same_v<Value, std::string>) literal(value);
        else if constexpr (std::is_same_v<Value, bool>) put(value ? "TRUE" : "FALSE");
        else if constexpr (std::is_same_v<Value, OpenGaussMode>) literal(std::string(openGaussModeName(value)));
        else put(std::to_string(value));
      }, option.value);
    }
  };
  if (statement.kind == StatementKind::Create) {
    put("CREATE ");
    put(object);
    if (ddl.ifNotExists) put(" IF NOT EXISTS");
    if (!ns.inferredSchemaName) {
      put(" ");
      name(ddl.name);
    }
    if (ns.owner) {
      put(" AUTHORIZATION ");
      role(*ns.owner);
    }
    emitOptions();
    for (const auto child : ns.elements) {
      put("\n  ");
      this->statement(child);
    }
    return;
  }
  if (statement.kind == StatementKind::Drop) {
    put(ddl.ifExists ? "DROP DATABASE IF EXISTS " : "DROP DATABASE ");
    name(ddl.name);
    put(" WITH (FORCE)");
    return;
  }
  put("ALTER ");
  put(object);
  put(" ");
  name(ddl.name);
  using Action = PgNamespaceAction;
  switch (ns.action) {
  case Action::Options: emitOptions(); break;
  case Action::Rename:
    if (!ns.newName) fail("missing PostgreSQL rename destination", DiagnosticCode::InvalidQueryShape);
    put(" RENAME TO ");
    identifier(*ns.newName);
    break;
  case Action::Owner:
    if (!ns.owner) fail("missing PostgreSQL object owner", DiagnosticCode::InvalidQueryShape);
    put(" OWNER TO ");
    role(*ns.owner);
    break;
  case Action::Tablespace:
    if (!ns.tablespace) fail("missing PostgreSQL tablespace", DiagnosticCode::InvalidQueryShape);
    put(" SET TABLESPACE ");
    identifier(*ns.tablespace);
    break;
  case Action::RefreshCollation: put(" REFRESH COLLATION VERSION"); break;
  case Action::Configure:
    if (!ns.setting) fail("missing PostgreSQL persisted setting", DiagnosticCode::InvalidQueryShape);
    put(" ");
    postgresPersistedSetting(*ns.setting);
    break;
  case Action::Define:
  case Action::ForceDrop:
    fail("invalid PostgreSQL namespace action", DiagnosticCode::InvalidQueryShape);
  }
}

void Printer::oracleViewKey(const BasicOracleViewKey<std::string> &key) {
  if (key.name) {
    put("CONSTRAINT ");
    identifier(*key.name);
    put(" ");
  }
  const auto fields = [&](const std::vector<std::string> &columns) {
    put(" (");
    separated(columns, [&](const auto &column) { identifier(column); });
    put(")");
  };
  if (key.kind == ConstraintKind::PrimaryKey) put("PRIMARY KEY");
  else if (key.kind == ConstraintKind::Unique) put("UNIQUE");
  else if (key.kind != ConstraintKind::ForeignKey) fail("unsupported Oracle view constraint");
  else if (!key.inlineColumn) put("FOREIGN KEY");
  if (!key.inlineColumn) fields(key.columns);
  if (key.kind == ConstraintKind::ForeignKey) {
    put(key.inlineColumn ? "REFERENCES " : " REFERENCES ");
    name(key.referencedTable);
    if (!key.referencedColumns.empty()) fields(key.referencedColumns);
  }
  if (key.rely) put(*key.rely ? " RELY" : " NORELY");
  put(" DISABLE");
  if (key.explicitNovalidate) put(" NOVALIDATE");
}

void Printer::oracleMaterializedOptions(const ModelOracleView &view) {
  if (view.tablespace) {
    put(" TABLESPACE ");
    identifier(*view.tablespace);
  }
  if (view.build == OracleMaterializedBuild::Prebuilt) {
    put(" ON PREBUILT TABLE");
    if (view.reducedPrecision) put(*view.reducedPrecision ? " WITH REDUCED PRECISION" : " WITHOUT REDUCED PRECISION");
  } else if (view.build) {
    put(" BUILD ");
    put(oracleMaterializedBuildName(*view.build));
  }
  if (view.usingIndex) put(*view.usingIndex ? " USING INDEX" : " USING NO INDEX");
  if (view.refresh == OracleMaterializedRefresh::Never) {
    put(" NEVER REFRESH");
  } else if (view.refreshClause) {
    put(" REFRESH");
    if (view.refresh) {
      put(" ");
      put(oracleMaterializedRefreshName(*view.refresh));
    }
    if (view.timing) {
      put(" ON ");
      put(oracleRefreshTimingName(*view.timing));
    }
    if (view.refreshIdentity)
      put(*view.refreshIdentity == OracleMaterializedIdentity::RowId ? " WITH ROWID" : " WITH PRIMARY KEY");
  }
  if (view.queryRewrite) put(*view.queryRewrite ? " ENABLE QUERY REWRITE" : " DISABLE QUERY REWRITE");
}

void Printer::oracleIndexOptions(const ModelOracleIndex &index) {
  using Kind = OracleIndexOptionKind;
  for (const auto &option : index.options) {
    poll();
    put(" ");
    switch (option.kind) {
    case Kind::Tablespace:
      put("TABLESPACE ");
      identifier(std::get<std::string>(option.value));
      break;
    case Kind::Reverse: put(std::get<bool>(option.value) ? "REVERSE" : "NOREVERSE"); break;
    case Kind::Sort: put(std::get<bool>(option.value) ? "SORT" : "NOSORT"); break;
    case Kind::Logging: put(std::get<bool>(option.value) ? "LOGGING" : "NOLOGGING"); break;
    case Kind::Visibility: put(std::get<bool>(option.value) ? "VISIBLE" : "INVISIBLE"); break;
    case Kind::FullIndexing: put(std::get<bool>(option.value) ? "INDEXING FULL" : "INDEXING PARTIAL"); break;
    case Kind::Parallel: {
      const auto &parallel = std::get<OracleIndexParallel>(option.value);
      put(parallel.mode == OracleIndexParallelism::Serial ? "NOPARALLEL" : "PARALLEL");
      if (parallel.mode == OracleIndexParallelism::ExplicitDegree) put(" " + std::to_string(parallel.degree));
      break;
    }
    case Kind::Compression: {
      const auto &compression = std::get<OracleIndexCompression>(option.value);
      put(oracleIndexCompressionName(compression.mode));
      if (compression.prefix) put(" " + std::to_string(*compression.prefix));
      break;
    }
    case Kind::PctFree:
    case Kind::IniTrans:
      put(oracleIndexOptionName(option.kind));
      put(" " + std::to_string(std::get<unsigned>(option.value)));
      break;
    default:
      put(oracleIndexOptionName(option.kind));
      break;
    }
  }
}
void Printer::oracleDomainIndex(const ModelStatement &q,
                                const BasicOracleDomainIndex<std::string, std::vector<std::string>> &index) {
  if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != SqlExtension::None)
    fail("Oracle domain index options require native cartridge semantics");
  if (index.type.empty() || index.type.size() > 2 || (!index.local && !index.partitions.empty()))
    fail("invalid Oracle domain index shape", DiagnosticCode::InvalidQueryShape);
  const auto parameters = [&](const std::string &value) {
    put(" PARAMETERS (");
    literal(value);
    put(")");
  };
  put(" INDEXTYPE IS ");
  name(index.type);
  if (index.online) put(" ONLINE");
  if (!index.filterColumns.empty()) {
    put(" FILTER BY ");
    separated(index.filterColumns, [&](auto column) { expr(q, column); });
  }
  if (!index.orderColumns.empty()) {
    put(" ORDER BY ");
    separated(index.orderColumns, [&](const auto &order) {
      expr(q, order.column);
      if (order.descending) put(" DESC");
    });
  }
  if (index.local) {
    put(" LOCAL");
    if (!index.partitions.empty()) {
      put(" (");
      separated(index.partitions, [&](const auto &partition) {
        put("PARTITION ");
        identifier(partition.name);
        if (partition.parameters) parameters(*partition.parameters);
      });
      put(")");
    }
  }
  switch (index.parallelism) {
  case OracleIndexParallelism::Unspecified: break;
  case OracleIndexParallelism::Serial: put(" NOPARALLEL"); break;
  case OracleIndexParallelism::DefaultDegree: put(" PARALLEL"); break;
  case OracleIndexParallelism::ExplicitDegree:
    if (!index.degree) fail("invalid Oracle index parallel degree", DiagnosticCode::InvalidQueryShape);
    put(" PARALLEL " + std::to_string(index.degree));
    break;
  }
  if (index.parameters) parameters(*index.parameters);
  if (index.unusable) put(" UNUSABLE");
}
void Printer::duckDbMacro(const ModelStatement &q, const ModelDdl &d) {
  const auto &macro = *d.duckDbMacro;
  if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::DuckDbMacros) ||
      program.sourceExtension != targetExtension || d.name.empty())
    fail("DuckDB macro definitions require their native compatibility profile");
  if (q.kind == StatementKind::Drop) {
    put(macro.functionKeyword ? "DROP FUNCTION " : macro.table ? "DROP MACRO TABLE " : "DROP MACRO ");
    if (d.ifExists) put("IF EXISTS ");
    name(d.name);
    if (d.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
    if (d.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
    return;
  }
  if (q.kind != StatementKind::Create || !q.source)
    fail("invalid DuckDB macro definition", DiagnosticCode::InvalidQueryShape);
  put("CREATE ");
  if (d.orReplace) put("OR REPLACE ");
  if (d.temporary) put("TEMPORARY ");
  put(macro.functionKeyword ? "FUNCTION " : "MACRO ");
  if (d.ifNotExists) put("IF NOT EXISTS ");
  name(d.name);
  put("(");
  separated(macro.parameters, [&](const auto &parameter) {
    identifier(parameter.name);
    if (parameter.type) {
      put(" ");
      type(*parameter.type);
    }
    if (parameter.defaultValue) {
      put(" := ");
      expr(q, parameter.defaultValue);
    }
  });
  put(") AS ");
  duckDbMacroParameterCount = macro.parameters.size();
  if (macro.table) {
    put("TABLE ");
    statement(q.source);
  } else {
    const auto &body = query(q.source);
    if (body.kind != StatementKind::Select || body.projections.size() != 1 || body.from)
      fail("invalid DuckDB scalar macro expression", DiagnosticCode::InvalidQueryShape);
    expr(body, body.projections.front().expression);
  }
  duckDbMacroParameterCount = 0;
}

void Printer::trinoDdl(const ModelStatement &q, const ModelDdl &ddl) {
  if (!trino() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Trino))
    fail("connector properties and Trino object options require their native SQL representation");
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (materialized && q.kind == StatementKind::Drop) {
    put(ddl.ifExists ? "DROP MATERIALIZED VIEW IF EXISTS " : "DROP MATERIALIZED VIEW ");
    name(ddl.name);
    return;
  }
  if (materialized && q.kind == StatementKind::Alter && ddl.renames.size() == 1) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoRenameMaterializedView))
      fail("materialized view RENAME requires Trino 364 or newer", DiagnosticCode::UnsupportedVersion);
    put(ddl.ifExists ? "ALTER MATERIALIZED VIEW IF EXISTS " : "ALTER MATERIALIZED VIEW ");
    name(ddl.name);
    put(" RENAME TO ");
    name(ddl.renames.front().second);
    return;
  }
  if (!ddl.trino) fail("Trino object options are missing", DiagnosticCode::InvalidQueryShape);
  const auto &native = *ddl.trino;
  const auto properties = [&](const auto &values) {
    separated(values, [&](const auto &property) {
      identifier(property.name);
      put(" = ");
      if (property.value) expr(q, property.value, ExpressionRoot::Delimited);
      else put("DEFAULT");
    });
  };
  if (q.kind == StatementKind::Alter) {
    const auto feature = materialized ? SqlFeature::TrinoMaterializedViewProperties : SqlFeature::TrinoSetTableProperties;
    if (!hasFeatureGrammar({dialect, targetExtension}, feature))
      fail("ALTER SET PROPERTIES is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
    put(materialized ? "ALTER MATERIALIZED VIEW " : "ALTER TABLE ");
    name(ddl.name);
    put(" SET PROPERTIES ");
    properties(native.properties);
    return;
  }
  if (q.kind != StatementKind::Create ||
      (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::View && ddl.object != ObjectKind::Schema &&
       !materialized))
    fail("invalid native Trino object definition", DiagnosticCode::InvalidQueryShape);
  if (targetExtension == SqlExtension::PrestoSql && ddl.object == ObjectKind::Table && ddl.orReplace)
    fail("CREATE OR REPLACE TABLE is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
  if (targetExtension == SqlExtension::PrestoSql && ddl.object == ObjectKind::View && ddl.ifNotExists)
    fail("CREATE VIEW IF NOT EXISTS is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
  put(ddl.orReplace ? "CREATE OR REPLACE " : "CREATE ");
  put(objectKindName(ddl.object));
  put(ddl.ifNotExists ? " IF NOT EXISTS " : " ");
  name(ddl.name);
  if (ddl.object == ObjectKind::Table && !q.source) {
    put(" (");
    std::size_t likeIndex = 0, columnOptions = 0;
    bool comma = false;
    const auto separate = [&] {
      if (comma) put(", ");
      comma = true;
    };
    for (std::size_t i = 0; i <= ddl.definitions.size(); ++i) {
      while (likeIndex < native.likes.size() && native.likes[likeIndex].beforeColumn == i) {
        const auto &like = native.likes[likeIndex++];
        separate();
        put("LIKE ");
        name(like.table);
        if (like.including) put(*like.including ? " INCLUDING PROPERTIES" : " EXCLUDING PROPERTIES");
      }
      if (i == ddl.definitions.size()) break;
      const auto &column = ddl.definitions[i];
      separate();
      identifier(column.name);
      put(" ");
      type(column.type);
      if (column.defaultValue) {
        if (targetExtension == SqlExtension::PrestoSql)
          fail("column DEFAULT is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
        put(" DEFAULT ");
        expr(q, column.defaultValue, ExpressionRoot::Delimited);
      }
      if (column.nullable && !*column.nullable) put(" NOT NULL");
      if (column.comment) {
        put(" COMMENT ");
        literal(*column.comment);
      }
      if (columnOptions < native.columnProperties.size() && native.columnProperties[columnOptions].first == i) {
        put(" WITH (");
        properties(native.columnProperties[columnOptions++].second);
        put(")");
      }
    }
    if (!comma || likeIndex != native.likes.size() || columnOptions != native.columnProperties.size())
      fail("invalid Trino table definition order", DiagnosticCode::InvalidQueryShape);
    put(")");
  } else if (!ddl.columns.empty()) {
    put(" (");
    separated(ddl.columns, [&](const auto &column) { identifier(column); });
    put(")");
  }
  if (native.gracePeriod) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoMaterializedViewGracePeriod))
      fail("GRACE PERIOD requires Trino 411 or newer", DiagnosticCode::UnsupportedVersion);
    put(" GRACE PERIOD ");
    expr(q, native.gracePeriod);
  }
  if (native.whenStale) {
    if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoMaterializedViewStaleness))
      fail("WHEN STALE requires Trino 479 or newer", DiagnosticCode::UnsupportedVersion);
    put(*native.whenStale == TrinoStaleViewAction::Inline ? " WHEN STALE INLINE" : " WHEN STALE FAIL");
  }
  if (ddl.tableComment) {
    put(" COMMENT ");
    literal(*ddl.tableComment);
  }
  if (native.authorization) {
    put(" AUTHORIZATION ");
    if (native.authorization->kind == TrinoPrincipalKind::Role) put("ROLE ");
    if (native.authorization->kind == TrinoPrincipalKind::User) put("USER ");
    identifier(native.authorization->name);
  }
  if (native.viewSecurity)
    put(*native.viewSecurity == TrinoViewSecurity::Invoker ? " SECURITY INVOKER" : " SECURITY DEFINER");
  if (!native.properties.empty()) {
    put(" WITH (");
    properties(native.properties);
    put(")");
  }
  if (q.source) {
    put(" AS ");
    statement(q.source);
    if (native.withData) put(*native.withData ? " WITH DATA" : " WITH NO DATA");
  }
}

void Printer::sqlServerLocalTableDefinition(const ModelStatement &query, const ModelDdl &table) {
  std::vector<const BasicSqlServerLocalIndex<std::string> *> inlineIndexes(table.definitions.size(), nullptr);
  for (const auto &index : table.sqlServerLocalIndexes) {
    if (!index.inlineColumn) continue;
    auto &slot = inlineIndexes.at(*index.inlineColumn);
    if (slot) fail("more than one inline index on a local table column", DiagnosticCode::InvalidQueryShape);
    slot = &index;
  }
  const auto indexDefinition = [&](const auto &index) {
    if (index.keys.empty()) fail("SQL Server inline index has no key columns", DiagnosticCode::InvalidQueryShape);
    put("INDEX ");
    identifier(index.name);
    if (index.unique) put(" UNIQUE");
    if (index.clustering != PrimaryKeyClustering::Unspecified)
      put(index.clustering == PrimaryKeyClustering::Clustered ? " CLUSTERED" : " NONCLUSTERED");
    if (index.hashBuckets) put(" HASH");
    if (index.explicitKeys) {
      put(" (");
      separated(index.keys, [&](const auto &key) {
        identifier(key.name);
        if (key.descending) put(*key.descending ? " DESC" : " ASC");
      });
      put(")");
    }
    if (!index.included.empty()) {
      put(" INCLUDE (");
      separated(index.included, [&](const auto &column) { identifier(column.name); });
      put(")");
    }
    if (index.hashBuckets) put(" WITH (BUCKET_COUNT = " + std::to_string(index.hashBuckets->count) + ")");
  };
  put("(");
  for (std::size_t i = 0; i < table.definitions.size(); ++i) {
    if (i) put(", ");
    column(query, table.definitions[i]);
    if (const auto *index = inlineIndexes[i]) {
      put(" ");
      indexDefinition(*index);
    }
  }
  for (const auto &key : table.constraints) {
    put(", ");
    constraint(query, key);
  }
  for (const auto &index : table.sqlServerLocalIndexes)
    if (!index.inlineColumn) {
      put(", ");
      indexDefinition(index);
    }
  put(")");
  if (table.sqlServerMemoryOptimization)
    put(table.sqlServerMemoryOptimization->enabled ? " WITH (MEMORY_OPTIMIZED = ON)" : " WITH (MEMORY_OPTIMIZED = OFF)");
}

void Printer::starRocksView(const ModelStatement &q, const ModelDdl &ddl) {
  if (program.sourceExtension != SqlExtension::StarRocks || targetExtension != SqlExtension::StarRocks ||
      program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) ||
      ddl.object != ObjectKind::MaterializedView || !ddl.olap || !ddl.olap->view ||
      ddl.name.empty() || ddl.name.size() > 2)
    fail("StarRocks materialized view policy requires the original dialect");
  const auto &layout = *ddl.olap;
  const auto &view = *layout.view;
  using Action = StarRocksViewAction;
  const auto scheme = [&] {
    put(" REFRESH ");
    if (view.start == OlapRefreshStart::Immediate) put("IMMEDIATE ");
    else if (view.start == OlapRefreshStart::Deferred) put("DEFERRED ");
    switch (view.refresh) {
    case OlapRefreshMode::Async: put("ASYNC"); break;
    case OlapRefreshMode::OnChange: put("ON_CHANGE"); break;
    case OlapRefreshMode::Manual: put("MANUAL"); break;
    case OlapRefreshMode::Schedule:
      if (!view.schedule) fail("missing StarRocks schedule interval");
      put("SCHEDULE");
      break;
    default: fail("missing StarRocks refresh policy");
    }
    if (!view.schedule) return;
    const auto &plan = *view.schedule;
    if ((view.refresh != OlapRefreshMode::Async && view.refresh != OlapRefreshMode::Schedule) ||
        !plan.interval || (plan.unit != "SECOND" && plan.unit != "MINUTE" &&
                           plan.unit != "HOUR" && plan.unit != "DAY"))
      fail("invalid StarRocks refresh interval");
    if (plan.startRange.end) {
      put(" START (");
      literal(plan.startTime);
      put(")");
    }
    put(" EVERY (INTERVAL ");
    put(std::to_string(plan.interval));
    put(" ");
    put(plan.unit);
    put(")");
  };

  if (q.kind == StatementKind::RefreshMaterializedView) {
    const bool cancel = view.action == Action::CancelRefresh;
    if ((!cancel && view.action != Action::Refresh) || !view.request)
      fail("invalid StarRocks refresh command");
    const auto &request = *view.request;
    if (cancel) put("CANCEL ");
    put("REFRESH MATERIALIZED VIEW ");
    name(ddl.name);
    if (request.lowerRange.end) {
      put(" PARTITION START (");
      literal(request.lower);
      put(") END (");
      literal(request.upper);
      put(")");
    } else if (!request.keys.empty()) {
      put(" PARTITION (");
      separated(request.keys, [&](const auto &key) {
        poll();
        if (key.empty() || (!request.compositeKeys && key.size() != 1)) fail("invalid partition key");
        if (request.compositeKeys) put("(");
        separated(key, [&](const auto &field) {
          if (field.value) literal(*field.value);
          else put("NULL");
        });
        if (request.compositeKeys) put(")");
      });
      put(")");
    }
    if (request.force) put(" FORCE");
    if (request.wait == StarRocksRefreshWait::Sync) put(" WITH SYNC MODE");
    else if (request.wait == StarRocksRefreshWait::Async) put(" WITH ASYNC MODE");
    if (request.priority) {
      put(" WITH PRIORITY ");
      put(std::to_string(*request.priority));
    }
    return;
  }

  if (q.kind == StatementKind::Drop && view.action == Action::ForceDrop) {
    put("DROP MATERIALIZED VIEW ");
    if (ddl.ifExists) put("IF EXISTS ");
    name(ddl.name);
    put(" FORCE");
    return;
  }
  if (q.kind == StatementKind::Alter) {
    put("ALTER MATERIALIZED VIEW ");
    name(ddl.name);
    switch (view.action) {
    case Action::ChangeRefresh: scheme(); break;
    case Action::Activate: put(" ACTIVE"); break;
    case Action::Deactivate: put(" INACTIVE"); break;
    case Action::Rename:
      if (ddl.renames.size() != 1) fail("missing materialized view rename target");
      put(" RENAME ");
      name(ddl.renames.front().second);
      break;
    case Action::Swap:
      put(" SWAP WITH ");
      name(view.swapTarget);
      break;
    case Action::SetProperties:
      if (layout.properties.empty()) fail("missing materialized view properties");
      put(" SET (");
      separated(layout.properties, [&](const auto &property) {
        literal(property.first);
        put(" = ");
        literal(property.second);
      });
      put(")");
      break;
    default: fail("invalid StarRocks materialized view alteration");
    }
    return;
  }

  if (q.kind != StatementKind::Create || view.action != Action::Definition ||
      !q.source || query(q.source).kind != StatementKind::Select || ddl.orReplace || ddl.temporary)
    fail("invalid StarRocks materialized view definition");
  const auto columns = [&](const auto &names) {
    if (names.empty()) fail("missing materialized view columns");
    put(" (");
    separated(names, [&](const auto &column) { identifier(column); });
    put(")");
  };
  if (ddl.columns.empty() && !view.indexes.empty())
    fail("materialized view indexes require an explicit output list");
  put("CREATE MATERIALIZED VIEW ");
  if (ddl.ifNotExists) put("IF NOT EXISTS ");
  name(ddl.name);
  if (!ddl.columns.empty()) {
    put(" (");
    std::size_t next = 0;
    for (std::size_t i = 0; i < ddl.columns.size(); ++i) {
      if (i) put(", ");
      identifier(ddl.columns[i]);
      if (next < view.columnComments.size() && view.columnComments[next].index == i) {
        put(" COMMENT ");
        literal(view.columnComments[next++].text);
      }
    }
    if (next != view.columnComments.size()) fail("invalid materialized view column comment position");
    for (const auto &index : view.indexes) {
      poll();
      put(", INDEX ");
      identifier(index.name);
      put(" (");
      identifier(index.column);
      put(")");
      starRocksIndexOptions(index);
    }
    put(")");
  }
  if (ddl.tableComment) {
    put(" COMMENT ");
    literal(*ddl.tableComment);
  }
  if (view.partitionColumn) {
    put(" PARTITION BY ");
    if (!view.dateTruncUnit.empty()) {
      put("date_trunc(");
      literal(view.dateTruncUnit);
      put(", ");
      identifier(*view.partitionColumn);
      put(")");
    } else if (!view.str2dateFormat.empty()) {
      put("str2date(");
      identifier(*view.partitionColumn);
      put(", ");
      literal(view.str2dateFormat);
      put(")");
    } else {
      if (!view.additionalPartitionColumns.empty()) put("(");
      identifier(*view.partitionColumn);
      for (const auto &column : view.additionalPartitionColumns) {
        put(", ");
        identifier(column);
      }
      if (!view.additionalPartitionColumns.empty()) put(")");
    }
  }
  if (layout.distribution != OlapDistribution::Unspecified) {
    if (layout.distribution == OlapDistribution::Hash) {
      put(" DISTRIBUTED BY HASH");
      columns(layout.distributionColumns);
    } else put(" DISTRIBUTED BY RANDOM");
    if (layout.buckets) {
      put(" BUCKETS ");
      put(std::to_string(*layout.buckets));
    }
  }
  if (view.refresh != OlapRefreshMode::Unspecified) scheme();
  if (!layout.sortColumns.empty()) {
    put(" ORDER BY");
    columns(layout.sortColumns);
  }
  dorisProperties(layout.properties);
  put(" AS ");
  statement(q.source);
}


} // namespace quesail::sql::compiler::printer_detail
