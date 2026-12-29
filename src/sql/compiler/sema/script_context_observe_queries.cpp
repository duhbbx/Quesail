// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_context_observe_internal.hpp"

namespace quesail::sql::compiler::script_context_detail {

ObserveStepResult observeCatalogOrNonRelationDdl(
    const ModelProgram &program, const ModelStatement &q,
    ObserveQueriesHost &host) {
  auto &self = host.context;
  const auto done = [](std::optional<Diagnostic> diag = {}) {
    return ObserveStepResult::done(std::move(diag));
  };
  if (q.ext().oracleStorage) {
    using Action = OracleStorageAction;
    using Space = OracleStorageKind;
    const auto &storage = *q.ext().oracleStorage;
    if (!storage.name) return done(); // ALTER DATABASE DATAFILE/TEMPFILE references a file directly.
    const auto &name = *storage.name;
    const auto action = storage.action;
    const auto [known, foundState] = host.findOracleTablespace(name);
    const bool present = known && foundState.has_value();
    const auto error = [&](std::string message, DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
      return Diagnostic{code, storage.origin, std::move(message)};
    };
    const auto record = [&](const std::string &key, std::optional<OracleTablespaceState> entry) -> std::optional<Diagnostic> {
      const auto [exists, existing] = host.findOracleTablespace(key);
      (void)existing;
      if (!exists && (host.oracleTablespaceCount() >= 4096 || key.size() > 1024))
        return error("script Oracle tablespaces exceed the object/name limit", DiagnosticCode::ResourceLimit);
      host.setOracleTablespace(key, entry);
      return {};
    };
    if (action == Action::Create) {
      if (present && !storage.guarded) return done(error("Oracle tablespace already exists in this script: " + name, DiagnosticCode::DuplicateAlias));
      // Existing storage settings are unknown when a guarded CREATE may do nothing.
      if (storage.guarded && (!known || present)) return done();
      return done(record(name, OracleTablespaceState{storage.kind, storage.bigfile}));
    }
    if (known && !present) {
      if (!storage.guarded) return done(error("Oracle tablespace was dropped earlier in this script: " + name));
      return done();
    }
    if (action == Action::Drop) return done(record(name, std::nullopt));
    if (action == Action::Rename && storage.rename && *storage.rename != name) {
      const auto [destKnown, destState] = host.findOracleTablespace(*storage.rename);
      if (destKnown && destState)
        return done(error("Oracle tablespace already exists in this script: " + *storage.rename, DiagnosticCode::DuplicateAlias));
      if (!present && storage.guarded) return done();
      if (!present) {
        if (auto problem = record(name, std::nullopt)) return done(problem);
        host.eraseOracleTablespace(*storage.rename); // The source layout was not known.
        return done();
      }
      if (auto problem = record(*storage.rename, foundState)) return done(problem);
      return done(record(name, std::nullopt));
    }
    if (!present) return done();
    const auto &state = *foundState;
    const bool temporary = state.kind == Space::Temporary;
    if ((action == Action::AddFile || action == Action::DropFile) && storage.tempfile != temporary)
      return done(error("Oracle file kind differs from the tablespace declared in this script"));
    if ((action == Action::AddFile || action == Action::DropFile) && state.bigfile == true)
      return done(error("a BIGFILE tablespace cannot add or drop individual files"));
    if ((action == Action::Resize || action == Action::Autoextend) && state.bigfile == false)
      return done(error("resize a SMALLFILE tablespace through ALTER DATABASE DATAFILE or TEMPFILE"));
    if ((action == Action::Shrink || action == Action::Group || action == Action::DefaultTemporary) && !temporary)
      return done(error("this Oracle storage command requires a temporary tablespace"));
    if ((action == Action::Logging || action == Action::DefaultPermanent) && state.kind != Space::Permanent)
      return done(error("this Oracle storage command requires a permanent tablespace"));
    if (action == Action::Retention && state.kind != Space::Undo)
      return done(error("RETENTION requires an undo tablespace"));
    return done();
  }
  if (q.ext().postgresEventTrigger) {
    using Action = PgEventTriggerAction;
    constexpr auto kind = CatalogObjectKind::EventTrigger;
    const auto &trigger = *q.ext().postgresEventTrigger;
    const auto identity = [&](const auto &name) { return host.objectKey(kind, q.context, {name}, {}); };
    const auto state = [&](const auto &key) -> std::optional<bool> {
      const auto found = host.objects.find(key);
      return found == host.objects.end() ? std::nullopt : std::optional{found->second.has_value()};
    };
    const auto origin = q.origin;
    const auto error = [&](std::string message) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    const auto primary = identity(trigger.name);
    const auto present = state(primary);
    if (trigger.action == Action::Create && present == true)
      return done(error("event trigger is already declared in this script"));
    if (trigger.action != Action::Create && present == false) {
      if (trigger.guarded) return done();
      return done(error("event trigger was dropped or renamed earlier in this script"));
    }
    const bool create = trigger.action == Action::Create;
    const bool drop = trigger.action == Action::Drop;
    if (!create && !drop && !trigger.rename) return done();
    std::optional<ObserveObjectKey> renamed;
    if (trigger.rename) {
      renamed = identity(*trigger.rename);
      if (state(*renamed) == true || *trigger.rename == trigger.name)
        return done(error("event trigger rename destination already exists"));
    }
    const auto charge = sizeof(primary) + sizeof(CatalogObjectDefinition) +
        2 * (q.context.database.size() + trigger.name.size() + (trigger.rename ? trigger.rename->size() : 0));
    if (host.objects.size() + !present.has_value() + (renamed && !state(*renamed).has_value()) > 4096 ||
        charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, origin, "script event triggers exceed the object/byte budget"});
    host.bytes += charge;
    if (!create) host.putObject(primary, std::nullopt);
    if (!drop) {
      const auto &name = trigger.rename ? *trigger.rename : trigger.name;
      host.putObject(renamed ? *renamed : primary,
                     CatalogObjectDefinition{kind, q.context.database, {}, name, {}, "PostgreSQL event trigger"});
    }
    return done();
  }
  if (q.ext().postgresForeignData) return done(host.observePostgresForeignData(q));
  if (q.ext().oracleDatabaseLink) {
    const auto &link = *q.ext().oracleDatabaseLink;
    using Action = OracleDatabaseLinkAction;
    using Mode = OracleDatabaseLinkMode;
    constexpr auto kind = CatalogObjectKind::DatabaseLink;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    // A private link belongs to the connected user even after CURRENT_SCHEMA changes.
    auto owner = q.context;
    if (host.oracleSessionSchema) owner.schema = host.names.schema;
    if (edb) owner.schema = link.publicLink ? "public" : std::string{};
    else if (link.publicLink) owner.schema = "PUBLIC";
    const auto key = host.objectKey(kind, owner, {link.name}, {});
    const auto found = host.objects.find(key);
    const bool known = found != host.objects.end();
    const bool present = known && found->second.has_value();
    const auto issue = [&](std::string message, SourceRange origin) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    if (link.action == Action::Create && present) {
      if (link.guarded) return done();
      return done(issue("this database link already exists in the script", link.nameOrigin));
    }
    if (link.action != Action::Create && known && !present) {
      if (link.guarded) return done();
      return done(issue("this database link was dropped earlier in the script", link.nameOrigin));
    }
    if (link.action == Action::Alter) {
      if (edb) return done();
      if (!present || !found->second->oracleDatabaseLinkState) return done();
      const auto &state = *found->second->oracleDatabaseLinkState;
      if (link.shared != state.shared)
        return done(issue("ALTER DATABASE LINK must preserve the link's SHARED mode", link.nameOrigin));
      if (!link.shared && link.mode == Mode::FixedUser) {
        if (state.mode == Mode::ConnectedUser || state.mode == Mode::CurrentUser)
          return done(issue("a connected-user or current-user database link has no stored password to change", link.nameOrigin));
        if (state.mode == Mode::FixedUser && link.connection->user != state.fixedUser)
          return done(issue("ALTER DATABASE LINK cannot change the fixed username", link.connection->origin));
      }
      if (link.authentication && link.authentication->password && !state.authenticationUser.empty() &&
          link.authentication->user != state.authenticationUser)
        return done(issue("ALTER SHARED DATABASE LINK cannot change the authentication username", link.authentication->origin));
      return done();
    }
    const auto &identity = std::get<1>(key);
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + sizeof(OracleDatabaseLinkState) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size()) +
        (link.connection ? link.connection->user.size() : 0) +
        (link.authentication ? link.authentication->user.size() : 0);
    if ((!known && host.objects.size() >= 4096) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script database links exceed the object/byte budget"});
    if (!edb) host.finish();
    host.bytes += charge;
    if (link.action == Action::Drop) {
      host.putObject(key, std::nullopt);
    } else {
      CatalogObjectDefinition object{kind, identity.database, identity.schema, link.name, {},
                                     edb ? "EDB database link" : "Oracle database link"};
      if (!link.guarded || known)
        object.oracleDatabaseLinkState = std::make_shared<OracleDatabaseLinkState>(OracleDatabaseLinkState{
            link.mode, link.shared, link.connection ? link.connection->user : std::string{},
            link.authentication ? link.authentication->user : std::string{}});
      host.putObject(key, std::move(object));
    }
    return done();
  }
  if (q.ext().oracleSynonym) {
    const auto &synonym = *q.ext().oracleSynonym;
    using Action = OracleSynonymAction;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (synonym.name.empty() || (synonym.action == Action::Create && synonym.target.empty()))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing synonym name or target"});
    auto name = synonym.publicSynonym ? std::vector<std::string>{edb ? "public" : "PUBLIC", synonym.name.back()}
                                     : synonym.name;
    if (edb && name.size() == 1) {
      if (synonym.action == Action::Create) {
        if (!q.context.schema.empty()) name.insert(name.begin(), q.context.schema);
        else if (q.context.postgresSearchPath || q.context.postgresSearchPathUnknown) return done();
      } else {
        for (const auto &schema : edbLookupSchemas(q.context)) {
          if (schema == "$user") return done();
          const std::vector<std::string> qualified{schema, name.front()};
          if (!self.findOracleSynonym(q.context, qualified)) continue;
          name = qualified;
          break;
        }
      }
    }
    constexpr auto kind = CatalogObjectKind::Synonym;
    const auto key = host.objectKey(kind, q.context, name, {});
    const auto found = host.objects.find(key);
    const bool known = found != host.objects.end();
    const bool present = known ? found->second.has_value() : edb && self.findOracleSynonym(q.context, name).has_value();
    if (synonym.action == Action::Create) {
      if (present && synonym.guarded) return done();
      if ((present && !synonym.replace) || ((edb || !synonym.publicSynonym) && self.findTable(q.context, name)))
        return done(Diagnostic{DiagnosticCode::DuplicateAlias, synonym.nameOrigin,
                               "an object with this synonym name already exists"});
    } else if (known && !present && !synonym.guarded) {
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, synonym.nameOrigin,
                             "the synonym was dropped earlier in this script"});
    }
    if (synonym.action != Action::Create && synonym.action != Action::Drop) return done();
    const auto &identity = std::get<1>(key);
    auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size());
    if (synonym.action == Action::Create) {
      charge += sizeof(OracleSynonymReference) + q.context.schema.size();
      for (const auto &part : synonym.target) charge += sizeof(part) + part.size();
    }
    if ((!known && host.objects.size() >= 4096) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script synonyms exceed the object/byte budget"});
    if (!edb) host.finish(); // Oracle synonym DDL commits separately from the current transaction.
    host.bytes += charge;
    if (synonym.action == Action::Drop) {
      host.putObject(key, std::nullopt);
      return done();
    }
    CatalogObjectDefinition object{kind, identity.database, identity.schema, synonym.name.back(), {},
                                   edb ? "EDB synonym" : "Oracle synonym"};
    if (!synonym.guarded || known) {
      auto reference = std::make_shared<OracleSynonymReference>();
      reference->target = synonym.target;
      if (reference->target.size() == 1) {
        auto schema = q.context.schema;
        if (edb && synonym.databaseLink.empty()) {
          if (const auto relation = self.findTable(q.context, reference->target)) schema = relation->schema;
        }
        reference->target.insert(reference->target.begin(), std::move(schema));
      }
      reference->remote = !synonym.databaseLink.empty();
      object.oracleSynonym = std::move(reference);
    }
    host.putObject(key, std::move(object));
    return done();
  }
  if (q.ext().postgresExtension) {
    if (!postgresExtensionMembershipOnly(q.ext().postgresExtension->action)) host.inherited = false;
    return done();
  }
  if (q.kind == StatementKind::Call) {
    self.invalidate();
    return done();
  }
  if (q.package) {
    const auto &package = *q.package;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (package.drop && package.bodyOnly) {
      if (!edb) host.finish();
      return done(); // A body drop keeps the public specification and its declarations.
    }
    const auto owner = host.key(q.context, package.name);
    auto charge = sizeof(Key) + owner.database.size() + owner.schema.size() + owner.name.size();
    PackageDeclarationData declared;
    for (const auto &member : package.declarations) {
      const bool procedure = member.kind == PackageDeclarationKind::Procedure;
      if (!procedure && member.kind != PackageDeclarationKind::Function) {
        if ((edb || dialectScriptTraits(host.dialect).isOracle) && (member.kind == PackageDeclarationKind::Variable || member.kind == PackageDeclarationKind::Constant)) {
          charge += sizeof(PackageVariableDefinition) + member.name.size() + typeSyntaxBytes(member.type);
          if (declared.variables.size() >= 4096 || charge > 8 * 1024 * 1024 - host.bytes)
            return done(Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script package variable budget exceeded"});
          declared.variables.push_back({member.name, member.type, member.kind == PackageDeclarationKind::Constant});
        } else if ((edb || dialectScriptTraits(host.dialect).isOracle) && (member.kind == PackageDeclarationKind::RecordType ||
                          member.kind == PackageDeclarationKind::RefCursorType)) {
          charge += sizeof(PackageTypeDefinition) + member.name.size();
          if (member.cursorResult) charge += typeSyntaxBytes(*member.cursorResult);
          for (const auto &field : member.recordFields)
            charge += sizeof(field) + field.name.size() + typeSyntaxBytes(field.type);
          if (declared.types.size() >= 4096 || charge > 8 * 1024 * 1024 - host.bytes)
            return done(Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script EDB package type budget exceeded"});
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
      routine.resultType = typeCategory(member.type.name, host.dialect);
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
      if (declared.routines.size() >= 1024 || charge > 8 * 1024 * 1024 - host.bytes)
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package signature budget exceeded"});
    }
    if ((host.packageCount() >= 1024 && !host.packageExists(owner)) ||
        charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package declaration budget exceeded"});
    if (!edb) host.finish(); // Oracle package DDL implicitly commits.
    host.storePackage(owner, std::move(declared));
    if (!package.bodyOnly) host.staleOracleSignatures.erase({owner, OracleRoutineObject::Package});
    host.bytes += charge;
    const ObserveObjectKey object{CatalogObjectKind::Package, owner, {}};
    if (package.drop) host.putObject(object, {});
    else host.putObject(object, CatalogObjectDefinition{CatalogObjectKind::Package,
        owner.database, owner.schema, owner.name, {}, edb ? "SPL package" : "PL/SQL package"});
    return done();
  }
  if (const auto &partition = q.ext().sqlServerPartitionDdl) {
    using Action = SqlServerPartitionAction;
    constexpr auto function = CatalogObjectKind::PartitionFunction;
    constexpr auto scheme = CatalogObjectKind::PartitionScheme;
    const auto kind = sqlServerPartitionSchemeAction(partition->action) ? scheme : function;
    const auto identity = host.objectKey(kind, q.context, {partition->name}, {});
    const auto previous = host.objects.find(identity);
    const bool known = previous != host.objects.end();
    const bool present = known && previous->second.has_value();
    if (q.kind == StatementKind::Create && present)
      return done(Diagnostic{DiagnosticCode::DuplicateAlias, partition->nameOrigin,
                             "SQL Server partition object already exists in this script"});
    if (q.kind != StatementKind::Create && known && !present)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                             "SQL Server partition object has already been dropped in this script"});
    if (partition->action == Action::DropScheme) {
      const auto &key = std::get<1>(identity);
      for (const auto &[table, relation] : host.relations)
        if (table.database == key.database && relation.state == State::Present &&
            relation.table.sqlServerPartitionScheme &&
            self.columnNameEquals(*relation.table.sqlServerPartitionScheme, partition->name))
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                                 "a table in this script still uses this partition scheme"});
    }
    if (partition->action == Action::DropFunction) {
      const auto &key = std::get<1>(identity);
      for (const auto &[dependent, definition] : host.objects)
        if (std::get<0>(dependent) == scheme && std::get<1>(dependent).database == key.database &&
            definition && self.columnNameEquals(definition->parent, partition->name))
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                                 "a partition scheme in this script still references this function"});
    }
    if (partition->action == Action::CreateScheme) {
      const auto input = host.objects.find(host.objectKey(function, q.context, {*partition->function}, {}));
      if (input != host.objects.end()) {
        if (!input->second)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                                 "the partition function referenced by this scheme has been dropped"});
        const auto count = input->second->sqlServerPartitionCount;
        if (!partition->allFilegroups && count && partition->filegroups.size() < *count)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                                 "the partition scheme needs at least one filegroup per partition"});
      }
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) +
        2 * partition->name.size() + 2 * q.context.database.size() +
        (partition->function ? partition->function->size() : 0);
    if ((!known && host.objects.size() >= 4096) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, partition->origin, "script partition context exceeds its budget"});
    if (q.kind == StatementKind::Drop) {
      host.putObject(identity, {});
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
      host.putObject(identity, std::move(entry));
    } else if (kind == function && present && previous->second->sqlServerPartitionCount) {
      auto entry = *previous->second;
      auto &count = *entry.sqlServerPartitionCount;
      if (partition->action == Action::SplitFunction) {
        if (count == 15000)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function already has 15000 partitions"});
        ++count;
      } else {
        if (count <= 1)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function has no boundary to merge"});
        --count;
      }
      host.putObject(identity, std::move(entry));
    } else return done();
    host.bytes += charge;
    return done();
  }
  if (q.ext().sqlServerCreateStatistics || !q.ext().sqlServerDropStatistics.empty()) {
    const auto count = q.ext().sqlServerCreateStatistics ? 1 : q.ext().sqlServerDropStatistics.size();
    if (count > 1024 || host.objects.size() > 1024 - count)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds object budget"});
    struct Change {
      ObserveObjectKey key;
      std::optional<CatalogObjectDefinition> object;
    };
    std::vector<Change> changes;
    std::size_t charge = 0;
    const auto record = [&](const std::vector<std::string> &table, const std::string &name, bool create) {
      auto relation = host.key(q.context, table);
      if (const auto resolved = self.findTable(q.context, table))
        relation = host.key({resolved->database, resolved->schema, host.dialect}, {resolved->name});
      auto key = host.key({relation.database, relation.schema, host.dialect}, {name});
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
    if (charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds byte budget"});
    for (auto &change : changes) host.putObject(std::move(change.key), std::move(change.object));
    host.bytes += charge;
    return done();
  }
  if (q.ext().oracleRoutineAlter) {
    const auto &alter = *q.ext().oracleRoutineAlter;
    if (alter.object == OracleRoutineObject::Trigger) return done();
    if (alter.compile && alter.part != OraclePackageCompilePart::Body &&
        (!alter.reuseSettings || std::any_of(alter.settings.begin(), alter.settings.end(), [](const auto &setting) {
          return setting.parameter == "PLSQL_CCFLAGS";
        }))) {
      // A new compiler environment can change conditional declarations.
      const auto identity = std::make_pair(host.key(q.context, alter.name), alter.object);
      if (!host.staleOracleSignatures.count(identity)) {
        const auto &key = identity.first;
        const auto charge = sizeof(identity) + 4 * sizeof(void *) + key.database.size() + key.schema.size() + key.name.size();
        if (host.staleOracleSignatures.size() >= 1024 || charge > 8 * 1024 * 1024 - host.bytes)
          return done(Diagnostic{DiagnosticCode::ResourceLimit, alter.nameOrigin, "script routine context exceeds its budget"});
        host.staleOracleSignatures.insert(identity);
        host.bytes += charge;
      }
      if (alter.object != OracleRoutineObject::Package)
        host.eraseOracleRoutine(identity.first, alter.object == OracleRoutineObject::Procedure);
    }
    return done();
  }
  if (q.ext().druidIngestion && q.source && q.targetReference && !q.targetReference->name.empty()) {
    const auto &reference = q.targetReference->name;
    const auto identity = host.key(q.context, reference);
    auto table = host.output(program, q.source);
    const auto previous = self.findTable(q.context, reference);
    if (previous && previous->kindKnown && previous->kind != ObjectKind::Table)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Druid ingestion target must be a datasource"});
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
      } else if (!self.tableLookupComplete(q.context, reference)) {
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
    return done(host.put(identity, {State::Present, std::move(table)}, q.origin));
  }
  if (!q.ddl)
    return done();
  const auto &ddl = *q.ddl;
  if (dialectScriptTraits(host.dialect).isSqlServer && q.kind == StatementKind::Drop &&
      (ddl.object == ObjectKind::Function || ddl.object == ObjectKind::Procedure)) {
    const auto drop = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto key = host.key(q.context, name);
      RoutineDefinition entry;
      entry.database = key.database;
      entry.schema = key.schema;
      entry.name = key.name;
      entry.procedure = ddl.object == ObjectKind::Procedure;
      return host.recordRoutine(std::move(entry), true, q.origin);
    };
    if (ddl.names.empty()) return done(drop(ddl.name));
    for (const auto &name : ddl.names)
      if (auto diagnostic = drop(name)) return done(diagnostic);
    return done();
  }
  if (ddl.mySqlTablespace) return done(host.observeMySqlTablespace(q));
  if (syntaxDialectTraits(program.sourceProfile(q)).isNativeMySql && ddl.object == ObjectKind::Table) {
    const auto checkTablespace = [&](const std::string &name, SourceRange origin) -> std::optional<Diagnostic> {
      const auto existing = host.objects.find(host.objectKey(CatalogObjectKind::Tablespace, q.context, {name}, {}));
      if (existing != host.objects.end() && (!existing->second || existing->second->mySqlUndoActive.has_value()))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "an InnoDB table cannot use a dropped or undo tablespace"};
      return {};
    };
    if (q.kind == StatementKind::Create && !ddl.tablespace.empty())
      if (auto error = checkTablespace(ddl.tablespace, q.origin)) return done(error);
    for (const auto &action : ddl.actions)
      if (action.kind == AlterKind::MySqlSetTablespace && action.name)
        if (auto error = checkTablespace(*action.name, action.origin)) return done(error);
  }
  if (ddl.postgresPartitionLink && ddl.postgresPartitionLink->polarSkipConstraintValidation &&
      host.polarEffectiveSkipPartitionValidation == false)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, *ddl.postgresPartitionLink->polarSkipConstraintValidation,
                           "NOCHECK_CONSTRAINT requires polar_enable_skip_partition_constraint_check to be enabled"});
  if (ddl.object == ObjectKind::Type) {
    if (!dialectScriptTraits(host.dialect).isSqlServer) return done(host.observePostgresType(q));
    if (ddl.name.empty() || (q.kind != StatementKind::Create && q.kind != StatementKind::Drop)) return done();
    auto typeContext = q.context;
    if (typeContext.schema.empty()) typeContext.schema = "dbo";
    const bool create = q.kind == StatementKind::Create;
    auto key = host.objectKey(CatalogObjectKind::Type, typeContext, ddl.name, {});
    if (!create)
      if (const auto type = self.findSqlServerType(typeContext, ddl.name))
        key = host.objectKey(CatalogObjectKind::Type, typeContext, {type->schema, type->name}, {});
    const auto existing = host.objects.find(key);
    if (existing != host.objects.end() && create == existing->second.has_value()) {
      if (!create && ddl.ifExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
          create ? "table type already declared in this script" : "type already dropped in this script"});
    }
    const auto charge = sizeof(ObserveObjects::value_type) + 3 * (q.origin.end - q.origin.begin) +
        ddl.definitions.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    if ((existing == host.objects.end() && host.objects.size() >= 4096) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table type context exceeds its budget"});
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
    host.putObject(std::move(key), std::move(entry));
    host.bytes += charge;
    return done();
  }
  if (ddl.duckDbMacro) return done(host.observeDuckDbMacro(program, q));
  constexpr auto tableGroup = CatalogObjectKind::TableGroup;
  if (ddl.object == ObjectKind::TableGroup && !ddl.name.empty()) {
    const auto key = host.objectKey(tableGroup, q.context, ddl.name, {});
    const auto entry = host.objects.find(key);
    const auto known = entry == host.objects.end() ? std::optional<bool>{} :
                                                   std::optional{entry->second.has_value()};
    const bool create = q.kind == StatementKind::Create;
    const bool drop = q.kind == StatementKind::Drop;
    if (create && known == true) {
      if (ddl.ifNotExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already created in this script"});
    }
    if (!create && known == false) {
      if (drop && ddl.ifExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already dropped in this script"});
    }
    for (const auto &member : ddl.oceanBaseTableGroupMembers) {
      const auto relation = self.findTable(q.context, member.table);
      if (!relation && self.tableLookupComplete(q.context, member.table))
        return done(Diagnostic{DiagnosticCode::UnknownTable, member.origin, "table group member does not exist"});
      if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, member.origin, "table group members must be tables"});
    }
    if (!create && !drop) return done();
    const auto &name = ddl.name.back();
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((!known.has_value() && host.objects.size() >= 1024) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table group context exceeds its budget"});
    host.bytes += charge;
    if (create) {
      host.putObject(key, CatalogObjectDefinition{tableGroup, {}, {}, name, {}, "OceanBase table group"});
    } else {
      host.putObject(key, std::nullopt);
    }
    return done();
  }
  for (const auto &option : ddl.distribution) {
    if (option.kind != DistributionOptionKind::TableGroup) continue;
    const auto *name = std::get_if<std::string>(&option.value);
    if (!name || name->empty()) continue;
    const auto entry = host.objects.find(host.objectKey(tableGroup, q.context, {*name}, {}));
    if (entry != host.objects.end() && !entry->second)
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, option.origin, "table group already dropped in this script"});
  }
  const bool tableChanged = ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop ||
       q.kind == StatementKind::Truncate || q.kind == StatementKind::Rename);
  if (tableChanged && (program.sourceExtension == SqlExtension::SpannerPostgres || program.sourceExtension == SqlExtension::Spanner))
    if (const auto issue = host.spannerStreamDependency(q)) return done(issue);
  const bool indexChanged = ddl.object == ObjectKind::Index && !ddl.indexedTable.empty() &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Drop);
  if (!host.mysqlHandlers.empty() && (tableChanged || indexChanged)) {
    for (auto &[alias, handler] : host.mysqlHandlers) {
      (void)alias;
      if (!handler.open) continue;
      const auto source = host.key(q.context, handler.table);
      const auto affects = [&](const auto &target) {
        const auto key = host.key(q.context, target);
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
  if (ddl.athenaPartitionChange) return done();
  if (program.sourceExtension == SqlExtension::Dameng && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Drop || q.kind == StatementKind::Rename ||
       std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
         return action.kind == AlterKind::RenameTable;
       })))
    host.names.damengIdentityInsert.reset();
  if (ddl.definitions.size() > 8192 || ddl.columns.size() > 8192 ||
      ddl.actions.size() > 8192)
    return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin,
                           "script declaration column/action budget exceeded"});
  if (dialectScriptTraits(host.dialect).isPostgres &&
      ((usesCoreSqlGrammar(program.sourceExtension) &&
        (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema)) ||
       (program.sourceExtension == SqlExtension::OpenGauss && ddl.object == ObjectKind::Database)) &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop)) {
    if (!ddl.postgresNamespace || ddl.postgresNamespace->elements.empty() || ddl.name.empty())
      return done(host.observePostgresNamespace(q));
    return done(host.runAtomic([&]() -> std::optional<Diagnostic> {
      auto error = host.observePostgresNamespace(q);
      for (const auto child : ddl.postgresNamespace->elements) {
        if (error) break;
        error = self.observe(program, child);
      }
      return error;
    }));
  }
  if (dialectScriptTraits(host.dialect).isMonetDb && q.kind == StatementKind::Drop &&
      ddl.object == ObjectKind::Schema && !q.context.schema.empty() &&
      ((!ddl.name.empty() && host.canonical(ddl.name.back()) == host.canonical(q.context.schema)) ||
       std::any_of(ddl.names.begin(), ddl.names.end(), [&](const auto &name) {
         return !name.empty() && host.canonical(name.back()) == host.canonical(q.context.schema);
       })))
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB cannot drop the current schema"});
  if (dialectScriptTraits(host.dialect).isH2 && ddl.object == ObjectKind::Schema && !ddl.name.empty()) {
    const auto schema = host.key(q.context, {ddl.name.back(), ""});
    const auto current = host.h2SchemaState(schema);
    const auto identity = host.objectKey(CatalogObjectKind::Schema, q.context, ddl.name, {});
    const bool create = q.kind == StatementKind::Create;
    if (create && current == State::Present) {
      if (ddl.ifNotExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema is already declared: " + ddl.name.back()});
    }
    if (create && ddl.ifNotExists && current == State::Unknown) return done();
    if (q.kind == StatementKind::Drop && current == State::Absent) {
      if (ddl.ifExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was already dropped: " + ddl.name.back()});
    }
    if (!create && q.kind != StatementKind::Drop) return done();
    const auto owns = [&](const Key &object) {
      return object.database == schema.database && object.schema == schema.schema;
    };
    if (!create && ddl.dropBehavior != DropBehavior::Cascade &&
        (std::any_of(host.relations.begin(), host.relations.end(), [&](const auto &relation) {
           return owns(relation.first) && relation.second.state == State::Present;
         }) || std::any_of(host.objects.begin(), host.objects.end(), [&](const auto &object) {
           return owns(std::get<1>(object.first)) && object.second.has_value();
         })))
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DROP SCHEMA requires an empty schema or CASCADE"});
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + ddl.name.back().size() * 2;
    if ((current == State::Unknown && host.objects.size() >= 1024) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "H2 schema catalog exceeds its budget"});
    host.bytes += charge;
    if (create) {
      host.putObject(identity, CatalogObjectDefinition{CatalogObjectKind::Schema, schema.database, {}, ddl.name.back()});
    } else {
      for (auto &[name, relation] : host.relations)
        if (owns(name)) relation = {State::Absent, {}};
      for (auto &[name, object] : host.objects)
        if (owns(std::get<1>(name))) object.reset();
      host.putObject(identity, std::nullopt);
    }
    return done();
  }
  if (dialectScriptTraits(host.dialect).isCnosDb && ddl.object == ObjectKind::Database && !ddl.name.empty()) {
    using Kind = CnosDbDatabaseOptionKind;
    const auto &name = ddl.name.back();
    const auto identity = host.objectKey(CatalogObjectKind::Database, q.context, {name}, {});
    const auto prior = host.objects.find(identity);
    const bool created = q.kind == StatementKind::Create;
    const bool dropped = q.kind == StatementKind::Drop;
    if (created && prior != host.objects.end() && prior->second) {
      if (ddl.ifNotExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database already exists: " + name});
    }
    if (!created && prior != host.objects.end() && !prior->second) {
      if (dropped && ddl.ifExists) return done();
      return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database was dropped: " + name});
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((prior == host.objects.end() && host.objects.size() >= 1024) || charge > 8 * 1024 * 1024 - host.bytes)
      return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database declarations exceed the context budget"});
    if (dropped) {
      std::vector<Key> tables;
      const auto physical = host.canonical(name);
      auto required = charge;
      for (const auto &[key, entry] : host.relations) {
        if (key.database != physical || key.schema != q.context.schema || entry.state != State::Present) continue;
        tables.push_back(key);
        required += host.relationCharge(key, {State::Absent, {}});
      }
      if ((!tables.empty() && host.relations.size() >= 1024) || required > 8 * 1024 * 1024 - host.bytes)
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database drop exceeds the context budget"});
      for (auto &key : tables)
        if (auto error = host.put(std::move(key), {State::Absent, {}}, q.origin)) return done(error);
      host.bytes += charge;
      host.putObject(identity, std::nullopt);
    } else {
      std::vector<CnosDbDatabaseOption> options;
      if (prior != host.objects.end() && prior->second && prior->second->cnosDbDatabaseOptions)
        options = *prior->second->cnosDbDatabaseOptions;
      for (const auto &option : ddl.cnosDbDatabaseOptions) {
        const auto previous = std::find_if(options.begin(), options.end(),
                                           [&](const auto &other) { return other.kind == option.kind; });
        if (previous == options.end()) options.push_back(option);
        else *previous = option;
      }
      const bool certainCreate = created && (!ddl.ifNotExists || (prior != host.objects.end() && !prior->second));
      if (certainCreate && std::none_of(options.begin(), options.end(),
                                       [](const auto &option) { return option.kind == Kind::Precision; }))
        options.push_back({Kind::Precision, CnosDbPrecision::Nanosecond, {}, {}, {}});
      if (created && !certainCreate) options.clear();
      std::size_t values = 0;
      for (const auto &option : options) {
        values += sizeof(option) + option.spelling.size();
        if (const auto *text = std::get_if<std::string>(&option.value)) values += text->size();
      }
      if (values > 8 * 1024 * 1024 - host.bytes - charge)
        return done(Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database options exceed the context budget"});
      host.bytes += charge + values;
      CatalogObjectDefinition object{CatalogObjectKind::Database, {}, q.context.schema, name};
      object.cnosDbDatabaseOptions = std::make_shared<const std::vector<CnosDbDatabaseOption>>(std::move(options));
      host.putObject(identity, std::move(object));
    }
    return done();
  }
  if (ddl.postgresTablespaceMove) return done(); // Selection can depend on server-side ownership.
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema) {
    if (dialectScriptTraits(host.dialect).isDb2) host.clearDeclarations();
    else self.invalidate();
    return done();
  }
  if (dialectScriptTraits(host.dialect).isH2 && !ddl.name.empty() && host.h2SchemaState(host.key(q.context,
      ddl.indexedTable.empty() ? ddl.name : ddl.indexedTable)) == State::Absent)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DDL targets a schema dropped earlier in this script"});
  if (dialectScriptTraits(host.dialect).isCassandra && ddl.object == ObjectKind::Table &&
      !ddl.name.empty() && host.cqlKeyspaceState(host.key(q.context, ddl.name).schema) == State::Absent)
    return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL table belongs to a dropped keyspace"});
  if (q.context.db2SchemaUnknown) {
    const auto usesCurrent = [](const auto &name) { return name.size() == 1; };
    if (usesCurrent(ddl.name) || usesCurrent(ddl.indexedTable) ||
        std::any_of(ddl.names.begin(), ddl.names.end(), usesCurrent) ||
        std::any_of(ddl.renames.begin(), ddl.renames.end(), [&](const auto &rename) {
          return usesCurrent(rename.first);
        })) {
      host.clearDeclarations();
      return done();
    }
  }
  if (program.sourceExtension == SqlExtension::AuroraDsql && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter)) {
    const auto reference = [&](const auto &constraint) -> std::optional<Diagnostic> {
      if (constraint.kind != ConstraintKind::ForeignKey) return {};
      const auto child = host.key(q.context, ddl.name);
      const auto parent = host.key(q.context, constraint.referencedTable);
      if (q.kind == StatementKind::Create && !(child < parent) && !(parent < child)) {
        if (!ddl.likeTable.empty()) return {};
        for (const auto &name : constraint.referencedColumns)
          if (std::none_of(ddl.definitions.begin(), ddl.definitions.end(),
                           [&](const auto &column) { return column.name == name; }))
            return Diagnostic{DiagnosticCode::UnknownColumn, constraint.origin, "referenced column does not exist: " + name};
        return {};
      }
      const auto target = self.findTable(q.context, constraint.referencedTable);
      if (!target) {
        if (self.tableLookupComplete(q.context, constraint.referencedTable))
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
      if (auto error = reference(constraint)) return done(error);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        if (auto error = reference(constraint)) return done(error);
    for (const auto &action : ddl.actions) {
      if (action.constraint)
        if (auto error = reference(*action.constraint)) return done(error);
      if (action.column)
        for (const auto &constraint : action.column->constraints)
          if (auto error = reference(constraint)) return done(error);
    }
  }
  if (ddl.auroraDsqlSequence && ddl.auroraDsqlSequence->ownedBy && !ddl.auroraDsqlSequence->ownedBy->empty()) {
    const auto &owner = *ddl.auroraDsqlSequence->ownedBy;
    const auto origin = ddl.auroraDsqlSequence->origin;
    const std::vector<std::string> tableName(owner.begin(), owner.end() - 1);
    if (const auto table = self.findTable(q.context, tableName)) {
      if (table->kindKnown && table->kind != ObjectKind::Table)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence owner must be a table column"});
      if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
              [&](const auto &column) { return column.name == owner.back(); }))
        return done(Diagnostic{DiagnosticCode::UnknownColumn, origin, "sequence owner column does not exist: " + owner.back()});
      const auto sequenceSchema = host.key(q.context, ddl.name).schema;
      if (!table->schema.empty() && !sequenceSchema.empty() && table->schema != sequenceSchema)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence and owner table must be in the same schema"});
    } else if (self.tableLookupComplete(q.context, tableName)) {
      return done(Diagnostic{DiagnosticCode::UnknownTable, origin, "sequence owner table does not exist"});
    }
  }
  if(ddl.object==ObjectKind::Index || ddl.object==ObjectKind::Sequence) {
    if (ddl.cqlIndex && ddl.name.empty()) return done(); // The server selects the name.
    const auto kind = ddl.object==ObjectKind::Index ?
        CatalogObjectKind::Index : CatalogObjectKind::Sequence;
    const bool mariaSequence = dialectScriptTraits(host.dialect).isMariaDb && ddl.object == ObjectKind::Sequence;
    const bool h2Sequence = dialectScriptTraits(host.dialect).isH2 && ddl.object == ObjectKind::Sequence;
    std::shared_ptr<const SqlType> h2SequenceType;
    if (h2Sequence && q.kind == StatementKind::Create) {
      SqlType type;
      if (ddl.h2SequenceType) {
        const auto &syntax = *ddl.h2SequenceType;
        auto resolved = resolveDeclaredType(syntax, program.sourceProfile(q), TypeUse::Declaration);
        if (!resolved.error.empty())
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, std::move(resolved.error)});
        type = std::move(resolved.type);
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Floating &&
              !((type.family == TypeFamily::Numeric || type.family == TypeFamily::Decimal) && type.scale.value_or(0) == 0)))
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, "H2 requires an integral sequence domain"});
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
      const auto key = host.objectKey(kind, q.context, ddl.name, {});
      const auto prior = host.objects.find(key);
      const bool dropped = prior != host.objects.end() && !prior->second;
      if (q.kind == StatementKind::Create && ddl.ifNotExists && !dropped) {
        if (prior != host.objects.end() || self.findMariaDbSequenceType(q.context, ddl.name)) return done();
        detail.clear();
      } else {
        if (q.kind == StatementKind::Alter && ddl.ifExists &&
            (prior == host.objects.end() || !prior->second) && !self.findMariaDbSequenceType(q.context, ddl.name)) return done();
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
      const auto &hostTable = owner ? *owner : ddl.indexedTable;
      auto objectContext=q.context;
      if (ddl.object == ObjectKind::Index && name.size() == 1 && !hostTable.empty()) {
        if (auto table = self.findTable(q.context, hostTable)) {
          objectContext = relationNamespace(q.context, host.dialect, table->database, table->schema);
        } else if (q.context.olapCatalogs) {
          const auto resolved = host.key(q.context, hostTable);
          objectContext = relationNamespace(q.context, host.dialect, resolved.database, resolved.schema);
        } else if (hostTable.size() >= 2) {
          objectContext.schema = hostTable[hostTable.size()-2];
          if ((host.cockroachIndexes || host.olapIndexes) && hostTable.size() == 3) objectContext.database = hostTable.front();
        }
      }
      auto key=host.key(objectContext,name);
      const auto parent = ddl.object == ObjectKind::Index && !hostTable.empty() ? hostTable.back() : std::string{};
      auto objectKey = host.objectKey(kind, objectContext, name, parent);
      std::size_t charge=sizeof(CatalogObjectDefinition)+sizeof(Key)+key.database.size()*2+key.schema.size()*2+key.name.size()*2+parent.size()*2+detail.size();
      std::vector<std::string> keys;
      if (isDorisGrammar(program.sourceExtension) && kind == CatalogObjectKind::Index) {
        // IF NOT EXISTS preserves the original keys. A missing entry in a
        // partial catalog, unlike a script tombstone, does not prove absence.
        const auto prior = host.objects.find(objectKey);
        if (prior != host.objects.end()) {
          if (present && prior->second) {
            if (ddl.ifNotExists) return {};
            return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "当前表已存在索引 " + key.name};
          }
          if (!present && !prior->second && !ddl.ifExists)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "当前表的索引已删除 " + key.name};
        } else if (present && ddl.ifNotExists && !name.empty() && !hostTable.empty() && host.baseCurrent()) {
          const auto wanted = fold(name.back());
          const auto matches = [&](const auto &entry) { return fold(entry) == wanted; };
          if (!self.matchingTableObjects(q.context, hostTable, kind, 1, matches).empty()) return {};
        }
      }
      if (dialectScriptTraits(host.dialect).isMonetDb && kind == CatalogObjectKind::Index) {
        const auto prior = host.objects.find(objectKey);
        if (present && prior != host.objects.end() && prior->second) {
          if (ddl.ifNotExists) return {};
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "MonetDB index already exists in this schema: " + key.name};
        }
        if (!present && prior != host.objects.end() && !prior->second) {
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
        const auto prior = host.objects.find(objectKey);
        if (present) {
          bool exists = prior != host.objects.end() && prior->second.has_value();
          if (!exists && prior == host.objects.end() && host.baseCurrent() && !host.cqlShadowsBase(key.schema)) {
            const auto original = host.base->listObjects(objectContext, kind, 1024);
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
        } else if (prior != host.objects.end() && !prior->second) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL index was dropped earlier in this script: " + key.name};
        }
      }
      FunctionalColumns functional;
      const bool mysqlIndex = kind == CatalogObjectKind::Index && dialectScriptTraits(host.dialect).isMySql &&
                              program.sourceExtension == SqlExtension::None;
      if (present && mysqlIndex && !ddl.ifNotExists && !ddl.mysqlSpecialIndex) {
        functional = mysqlFunctionalColumns(q, ddl.keys);
        charge += functionalColumnBytes(functional);
      }
      if (renamedKeys) {
        for (const auto &column : *renamedKeys) charge += sizeof(std::string) + column.size();
        keys = *renamedKeys;
      } else if (present && ddl.object == ObjectKind::Index &&
                 (dialectScriptTraits(host.dialect).isSqlServer || host.cockroachIndexes || host.olapIndexes ||
                  (mysqlIndex && !ddl.mysqlSpecialIndex && !ddl.ifNotExists))) {
        for (const auto &entry : ddl.keys) {
          const auto &expression = q.expressions.at(entry.expression);
          if (entry.mysqlExpressionKey || expression.kind != ExprKind::Name || expression.name.size() != 1) { keys.clear(); break; }
          keys.push_back(expression.name.front());
          charge += sizeof(std::string) + keys.back().size();
        }
      }
      if(host.objects.size()>=1024 || charge>8*1024*1024-host.bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit,q.origin,"script object context budget exceeded"};
      host.bytes+=charge;
      if (present) {
        CatalogObjectDefinition object{kind, key.database, key.schema, name.empty() ? std::string{} : name.back(),
                                      parent, detail, std::move(keys)};
        object.mysqlFunctionalColumns = std::move(functional);
        if (h2Sequence) {
          object.schema = std::get<1>(objectKey).schema;
          object.h2SequenceType = h2SequenceType;
        }
        host.putObject(std::move(objectKey), std::move(object));
      } else host.putObject(std::move(objectKey), std::nullopt);
      return {};
    };
    if (h2Sequence) {
      const auto sequence = self.findH2Sequence(q.context, ddl.name);
      if (q.kind == StatementKind::Create) {
        if (ddl.ifNotExists && !sequence.dropped) return done();
        if (sequence.type)
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is already declared"});
      } else if (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop) {
        if (sequence.dropped) {
          if (ddl.ifExists) return done();
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is absent from the script catalog"});
        }
        if (q.kind == StatementKind::Alter) return done();
      }
    }
    if (host.cockroachIndexes && ddl.object == ObjectKind::Index) {
      if (q.kind == StatementKind::Create) {
        if (ddl.name.empty()) return done(); // Name chosen by the server.
        if (ddl.ifNotExists && !ddl.indexedTable.empty()) {
          const auto matches = [&](const auto &entry) { return entry == ddl.name.back(); };
          if (!self.matchingTableObjects(q.context, ddl.indexedTable, kind, 1, matches).empty()) return done();
        }
      }
      if (ddl.cockroachIndex && !ddl.cockroachIndex->targets.empty()) {
        const auto &index = *ddl.cockroachIndex;
        const bool drop = q.kind == StatementKind::Drop;
        // Comments and visibility changes preserve the name and key order.
        if (!drop && (q.kind != StatementKind::Alter || !index.renameTo)) return done();
        if (index.targets.size() != (drop ? ddl.names.size() : 1u))
          return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "索引操作的目标数量不一致"});
        // Resolve unqualified names once. Never erase every index of the
        // same name if the table cannot be inferred from the local catalog.
        std::map<Key, std::vector<std::string>> owners;
        if (std::any_of(index.targets.begin(), index.targets.end(), [](const auto &t) { return t.owner.empty(); })) {
          const auto candidates = self.listObjects(q.context, kind, 1025);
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
        return done(host.runAtomic([&]() -> std::optional<Diagnostic> {
          std::optional<Diagnostic> error;
          for (std::size_t i = 0; i < index.targets.size() && !error; ++i) {
            const auto &name = drop ? ddl.names[i] : ddl.name;
            if (name.empty()) continue;
            auto owner = index.targets[i].owner;
            if (owner.empty()) {
              const auto known = owners.find(host.key(q.context, name));
              if (known == owners.end() || known->second.empty()) continue;
              owner = known->second;
            }
            std::vector<std::string> previousKeys;
            if (index.renameTo) {
              if (ddl.ifExists) {
                const auto matches = [&](const auto &entry) { return entry == name.back(); };
                if (self.matchingTableObjects(q.context, owner, kind, 1, matches).empty()) continue;
              }
              previousKeys = self.tableIndexKeys(q.context, owner, name.back());
            }
            error = put({name.back()}, false, &owner);
            if (!error && index.renameTo) error = put({*index.renameTo}, true, &owner, &previousKeys);
          }
          return error;
        }));
      }
    }
    if(q.kind==StatementKind::Create)return done(put(ddl.name,true));
    if (q.kind == StatementKind::Alter && ddl.cubridSerialOwner) {
      const auto &owner = *ddl.cubridSerialOwner;
      if (host.key(q.context, ddl.name).schema == host.canonical(owner)) return done();
      const std::vector<std::string> destination{owner, ddl.name.back()};
      if (self.cubridSerialPresence(q.context, destination) == true)
        return done(Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                               "CUBRID target schema already has a SERIAL with this name"});
      return done(host.runAtomic([&]() -> std::optional<Diagnostic> {
        auto error = put(ddl.name, false);
        if (!error) error = put(destination, true);
        return error;
      }));
    }
    if (mariaSequence && q.kind == StatementKind::Alter && ddl.mariaDbSequenceType)
      return done(put(ddl.name, true));
    if(q.kind==StatementKind::Drop) {
      if(ddl.names.empty())return done(put(ddl.name,false));
      for(const auto &name:ddl.names)if(auto error=put(name,false))return done(error);
    }
    return done();
  }
  if (ddl.postgresRefresh) {
    const auto current = self.findTable(q.context, ddl.name);
    if (!current || current->kind != ObjectKind::MaterializedView) return done();
    auto table = *current;
    table.postgresMaterializedViewPopulated = ddl.postgresRefresh->withData.value_or(true);
    auto identity = host.key(q.context, {table.database, table.schema, table.name});
    const auto prior = host.relations.find(identity);
    const bool inheritsCatalog = prior == host.relations.end() ? host.baseCurrent() : prior->second.retainsCatalogObjects;
    return done(host.put(std::move(identity), {State::Present, std::move(table), inheritsCatalog}, q.origin));
  }
  if (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::View &&
      ddl.object != ObjectKind::MaterializedView && ddl.object != ObjectKind::Projection)
    return done();
  return ObserveStepResult::next();
}

} // namespace quesail::sql::compiler::script_context_detail
