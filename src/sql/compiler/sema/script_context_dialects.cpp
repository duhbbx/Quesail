#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler {

Key ScriptContext::Impl::spannerViewKey(Key identity) const {
  if (dialectScriptTraits(dialect).isGoogleSql) {
    identity.database = asciiUpper(identity.database);
    identity.schema = asciiUpper(identity.schema);
    identity.name = asciiUpper(identity.name);
  }
  return identity;
}

ScriptContext::Impl::SpannerViews ScriptContext::Impl::spannerKnownViews() const {
  SpannerViews result;
  std::set<Key> visited;
  for (auto scope = this; scope;) {
    for (const auto &[name, relation] : scope->relations) {
      const auto identity = spannerViewKey(name);
      if (!visited.insert(identity).second) continue;
      if (relation.state == State::Present && relation.table.spannerViewReferences)
        result.emplace(identity, &relation.table);
    }
    const auto *parent = scope->baseCurrent() ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == dialect ? parent->d.get() : nullptr;
  }
  return result;
}

std::optional<Diagnostic> ScriptContext::Impl::checkSpannerViewDependencies(const ModelStatement &query,
    const Key &target, const TableDefinition *before, const TableDefinition *after,
    const std::string *column, SourceRange origin) const {
  const auto identity = spannerViewKey(target);
  const auto refKey = [&](const SpannerViewReference &reference) {
    return spannerViewKey({reference.database, reference.schema, reference.relation});
  };
  const auto equalKey = [](const Key &left, const Key &right) { return !(left < right) && !(right < left); };
  const auto equalName = [&](std::string_view a, std::string_view b) {
    return dialectScriptTraits(dialect).isGoogleSql ? asciiUpper(a) == asciiUpper(b) : a == b;
  };
  const auto &views = spannerKnownViews();
  if (after && after->spannerViewReferences) {
    std::vector<const std::vector<SpannerViewReference> *> pending{after->spannerViewReferences.get()};
    std::set<Key> visited;
    while (!pending.empty()) {
      const auto *references = pending.back();
      pending.pop_back();
      for (const auto &reference : *references) {
        const auto dependency = refKey(reference);
        if (equalKey(dependency, identity))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
                            "Spanner view replacement would create a recursive dependency"};
        if (!visited.insert(dependency).second) continue;
        if (const auto entry = views.find(dependency); entry != views.end())
          pending.push_back(entry->second->spannerViewReferences.get());
      }
    }
  }
  const auto find = [&](const TableDefinition &definition, const std::string &name) {
    const auto entry = std::find_if(definition.columns.begin(), definition.columns.end(),
                                   [&](const auto &candidate) { return equalName(name, candidate.name); });
    return entry == definition.columns.end() ? static_cast<const ColumnDefinition *>(nullptr) : &*entry;
  };
  const auto normalizedFamily = [](const SqlType &type) {
    return type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter
        ? TypeFamily::String : type.family;
  };
  if (origin.begin == origin.end) origin = query.origin;
  for (const auto &[name, view] : views) {
    if (equalKey(name, identity)) continue;
    for (const auto &dependency : *view->spannerViewReferences) {
      if (!equalKey(refKey(dependency), identity)) continue;
      if (!after) {
        if (column && std::none_of(dependency.columns.begin(), dependency.columns.end(),
                                  [&](const auto &field) { return equalName(*column, field); })) continue;
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "Spanner relation change is blocked by dependent view " + view->name};
      }
      if (after->complete)
        for (const auto &field : dependency.columns)
          if (!find(*after, field))
            return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                              "Spanner view " + view->name + " depends on retained column " + field};
      if (!before) continue;
      for (const auto &field : dependency.projectedColumns) {
        const auto *oldColumn = find(*before, field);
        const auto *newColumn = find(*after, field);
        if (!oldColumn || !newColumn || !oldColumn->sqlType || !newColumn->sqlType) continue;
        const auto &oldType = *oldColumn->sqlType;
        const auto &newType = *newColumn->sqlType;
        if (oldType.family != TypeFamily::Unknown && newType.family != TypeFamily::Unknown &&
            (normalizedFamily(oldType) != normalizedFamily(newType) || oldType.arrayDimensions != newType.arrayDimensions))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                            "Spanner view " + view->name + " depends on the output type of column " + field};
      }
    }
  }
  return {};
}

ScriptContext::Impl::ObjectKey ScriptContext::Impl::spannerStreamKey(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  auto identity = objectKey(CatalogObjectKind::ChangeStream, context, name, {});
  if (dialectScriptTraits(dialect).isGoogleSql) {
    auto &key = std::get<1>(identity);
    key.schema.clear();
    key.name = asciiUpper(key.name);
  }
  return identity;
}

const std::optional<CatalogObjectDefinition> *ScriptContext::Impl::spannerStreamEntry(const ObjectKey &identity) const {
  for (auto scope = this; scope;) {
    const auto entry = scope->objects.find(identity);
    if (entry != scope->objects.end()) return &entry->second;
    const auto *parent = scope->baseCurrent() ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == dialect ? parent->d.get() : nullptr;
  }
  return nullptr;
}

bool ScriptContext::hasSpannerChangeStream(const NameResolutionContext &context,
                                          const std::vector<std::string> &name) const {
  return spannerChangeStreamPresence(context, name).value_or(false);
}

std::optional<bool> ScriptContext::spannerChangeStreamPresence(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  if (const auto *known = d->spannerStreamEntry(d->spannerStreamKey(context, name))) return known->has_value();
  return d->baseCurrent() ? d->base->spannerChangeStreamPresence(context, name) : std::nullopt;
}

std::optional<Diagnostic> ScriptContext::Impl::observeSpannerChangeStream(
    const ModelSpannerStream &command, const NameResolutionContext &context) {
  using Action = SpannerStreamAction;
  constexpr auto kind = CatalogObjectKind::ChangeStream;
  const auto identity = spannerStreamKey(context, command.name);
  const auto &key = std::get<1>(identity);
  const auto *known = spannerStreamEntry(identity);
  const bool present = known ? known->has_value() : baseCurrent() && base->hasSpannerChangeStream(context, command.name);
  const auto issue = [&](DiagnosticCode code, std::string text) {
    return Diagnostic{code, command.origin, std::move(text)};
  };
  if (command.action == Action::Create && present) {
    if (command.guarded) return {};
    return issue(DiagnosticCode::DuplicateAlias, "Spanner change stream already exists: " + key.name);
  }
  if (command.action != Action::Create && known && !present) {
    if (command.action == Action::Drop && command.guarded) return {};
    return issue(DiagnosticCode::InvalidQueryShape, "Spanner change stream was dropped earlier: " + key.name);
  }
  const auto keyBytes = sizeof(ObjectKey) + key.database.size() + key.schema.size() + key.name.size();
  const auto exceedsCatalogBudget = [&](std::size_t charge) {
    return (!objects.count(identity) && objects.size() >= 4096) || charge > 8 * 1024 * 1024 - bytes;
  };
  if (command.action == Action::Drop) {
    if (exceedsCatalogBudget(keyBytes))
      return issue(DiagnosticCode::ResourceLimit, "Spanner change stream catalog limit exceeded");
    putObject(identity, {});
    bytes += keyBytes;
    return {};
  }
  const auto prior = known && present ? (*known)->spannerChangeStream : nullptr;
  auto updated = prior ? std::make_shared<ModelSpannerStream>(*prior) : std::make_shared<ModelSpannerStream>(command);
  if (command.action == Action::SetTracking || command.action == Action::DropTracking) {
    if (command.action == Action::DropTracking && prior && prior->tracking == SpannerStreamTracking::None &&
        prior->action != Action::SetOptions && prior->action != Action::ResetOptions)
      return issue(DiagnosticCode::InvalidQueryShape, "Spanner change stream has no tracking clause to remove");
    updated->tracking = command.tracking;
    updated->targets = command.targets;
    updated->action = command.action;
  } else if (command.action == Action::SetOptions || command.action == Action::ResetOptions) {
    for (const auto &option : command.options) {
      auto &options = updated->options;
      options.erase(std::remove_if(options.begin(), options.end(),
                                  [&](const auto &old) { return old.kind == option.kind; }), options.end());
      if (!std::holds_alternative<std::monostate>(option.value)) options.push_back(option);
    }
  }
  auto charge = keyBytes + sizeof(CatalogObjectDefinition) + sizeof(ModelSpannerStream);
  for (const auto &part : updated->name) charge += sizeof(part) + part.size();
  for (const auto &option : updated->options) {
    charge += sizeof(option);
    if (const auto *duration = std::get_if<SpannerStreamDuration>(&option.value)) charge += duration->spelling.size();
  }
  for (const auto &target : updated->targets) {
    charge += sizeof(target);
    for (const auto &part : target.table) charge += sizeof(part) + part.size();
    if (target.columns)
      for (const auto &column : *target.columns) charge += sizeof(column) + column.size();
  }
  if (exceedsCatalogBudget(charge))
    return issue(DiagnosticCode::ResourceLimit, "Spanner change stream catalog limit exceeded");
  CatalogObjectDefinition entry{kind, key.database, key.schema, command.name.back(), {}, "Spanner change stream"};
  entry.spannerChangeStream = std::move(updated);
  putObject(identity, std::move(entry));
  bytes += charge;
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::spannerStreamDependency(const ModelStatement &query) const {
  const auto &ddl = *query.ddl;
  const bool dropsTable = query.kind == StatementKind::Drop;
  const bool dropsColumns = query.kind == StatementKind::Alter &&
      std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) { return action.kind == AlterKind::DropColumn; });
  if (!dropsTable && !dropsColumns) return {};
  const auto columnKey = [&](const std::string &name) { return dialectScriptTraits(dialect).isGoogleSql ? asciiUpper(name) : name; };
  const auto tableKey = [&](const auto &name) {
    auto identity = key(query.context, name);
    if (dialectScriptTraits(dialect).isPostgres && identity.schema.empty()) identity.schema = "public";
    return std::make_pair(columnKey(identity.schema), columnKey(identity.name));
  };
  const auto database = canonical(query.context.database);
  std::set<ObjectKey> seen;
  for (auto scope = this; scope;) {
    for (const auto &[identity, value] : scope->objects) {
      if (std::get<0>(identity) != CatalogObjectKind::ChangeStream ||
          std::get<1>(identity).database != database || !seen.insert(identity).second ||
          !value || !value->spannerChangeStream) continue;
      for (const auto &target : value->spannerChangeStream->targets) {
        const auto tracked = tableKey(target.table);
        if (dropsTable && (tracked == tableKey(ddl.name) ||
            std::any_of(ddl.names.begin(), ddl.names.end(), [&](const auto &name) { return tracked == tableKey(name); })))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
                            "Spanner change stream " + value->name + " explicitly tracks this table"};
        if (dropsColumns && tracked == tableKey(ddl.name) && target.columns)
          for (const auto &action : ddl.actions)
            if (action.kind == AlterKind::DropColumn && action.name &&
                std::any_of(target.columns->begin(), target.columns->end(), [&](const auto &column) {
                  return columnKey(column) == columnKey(*action.name);
                }))
              return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                                "Spanner change stream " + value->name + " explicitly tracks column " + *action.name};
      }
    }
    const auto *parent = scope->baseCurrent() ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == dialect ? parent->d.get() : nullptr;
  }
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresPublication(
    const ModelPgPublication &command, const NameResolutionContext &context) {
  using Action = PgPublicationAction;
  using Scope = PgPublicationScope;
  constexpr auto kind = CatalogObjectKind::Publication;
  if (command.names.empty() || (command.action == Action::Rename && !command.rename))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, command.origin, "missing PostgreSQL publication name"};
  const auto identity = [&](const std::string &name) { return objectKey(kind, context, {name}, {}); };
  const auto declared = [&](const auto &name) { return objects.find(identity(name)); };
  const auto &name = command.names.front();
  const auto known = declared(name);
  const auto present = known != objects.end() && known->second.has_value();
  const auto previous = present ? known->second->postgresPublicationScope : std::nullopt;
  if (command.action == Action::Create && present)
    return Diagnostic{DiagnosticCode::DuplicateAlias, command.nameOrigins.front(),
                      "PostgreSQL publication already exists in this script: " + name};
  if (command.action != Action::Create && !command.ifExists) {
    for (std::size_t i = 0; i < command.names.size(); ++i) {
      const auto target = declared(command.names[i]);
      if (target != objects.end() && !target->second)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigins[i],
                          "PostgreSQL publication has been dropped or renamed: " + command.names[i]};
    }
  }
  const auto requested = command.allTables && command.allSequences ? Scope::AllTablesAndSequences :
      command.allTables ? Scope::AllTables : command.allSequences ? Scope::AllSequences :
      command.members.empty() ? Scope::Empty : Scope::Explicit;
  const bool previousAll = previous == Scope::AllTables || previous == Scope::AllSequences ||
      previous == Scope::AllTablesAndSequences;
  if (previousAll && (command.action == Action::Add || command.action == Action::Remove ||
       (command.action == Action::SetMembers && requested == Scope::Explicit)))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, command.origin,
                      "an ALL TABLES or ALL SEQUENCES publication cannot use explicit member edits"};
  Objects changes;
  const auto declare = [&](const std::string &newName, std::optional<Scope> scope) {
    CatalogObjectDefinition entry{kind, context.database, {}, newName, {}, "PostgreSQL publication"};
    entry.postgresPublicationScope = scope;
    changes.insert_or_assign(identity(newName), std::move(entry));
  };
  if (command.action == Action::Create || command.action == Action::SetMembers) {
    declare(name, requested);
  } else if (command.action == Action::Add) {
    declare(name, Scope::Explicit);
  } else if (command.action == Action::Remove) {
    declare(name, std::nullopt);
  } else if (command.action == Action::Drop) {
    for (const auto &target : command.names) changes.insert_or_assign(identity(target), std::nullopt);
  } else if (command.action == Action::Rename) {
    const auto replacement = declared(*command.rename);
    if (replacement != objects.end() && replacement->second)
      return Diagnostic{DiagnosticCode::DuplicateAlias, command.origin,
                        "PostgreSQL publication already exists in this script: " + *command.rename};
    changes.insert_or_assign(identity(name), std::nullopt);
    declare(*command.rename, previous);
  }
  std::size_t added = 0, charge = 0;
  for (const auto &[key, value] : changes) {
    if (!objects.count(key)) ++added;
    const auto &object = std::get<1>(key);
    charge += sizeof(key) + sizeof(value) + object.name.size() + object.database.size();
    if (value) charge += value->name.size() + value->database.size() + value->detail.size();
  }
  if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, command.origin, "script publication declarations exceed the object/byte budget"};
  bytes += charge;
  for (auto &[key, value] : changes) putObject(key, std::move(value));
  return {};
}

std::optional<State> ScriptContext::Impl::couchbaseScopeState(const Key &scopeKey) const {
  for (const auto *catalog = this; catalog;) {
    if (const auto scope = catalog->couchbaseScopes.find(scopeKey); scope != catalog->couchbaseScopes.end())
      return scope->second;
    const auto *parent = catalog->inherited ? dynamic_cast<const ScriptContext *>(catalog->base) : nullptr;
    catalog = parent && dialectScriptTraits(parent->d->dialect).isCouchbaseSql ? parent->d.get() : nullptr;
  }
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observeCouchbaseIndex(const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &command = *ddl.couchbaseIndex;
  if (command.engine == CouchbaseIndexEngine::Fts) return {};
  auto host = key(query.context, ddl.indexedTable);
  if (ddl.indexedTable.size() == 1 && (command.legacyDropTarget || host.database.empty() || host.schema.empty()))
    host = {ddl.indexedTable.front(), "_default", "_default"};
  auto context = query.context;
  context.database = host.database;
  context.schema = host.schema;
  const auto kind = CatalogObjectKind::Index;
  const auto entryKey = [&](std::string_view name) {
    return objectKey(kind, context, {std::string(name)}, host.name);
  };
  const auto issue = [&](DiagnosticCode code, SourceRange origin, std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{code, origin, std::move(message)};
  };
  if (command.action == CouchbaseIndexAction::Build) {
    const auto validate = [&](std::string_view name, SourceRange origin) -> std::optional<Diagnostic> {
      const auto local = objects.find(entryKey(name));
      if (local != objects.end() && !local->second)
        return issue(DiagnosticCode::InvalidQueryShape, origin, "Couchbase index was dropped earlier in this script: " + std::string(name));
      return {};
    };
    for (const auto &entry : command.build) {
      if (const auto *name = std::get_if<std::string>(&entry.value)) {
        if (auto error = validate(*name, entry.origin)) return error;
      } else {
        const auto &value = query.expressions.at(std::get<ExprId>(entry.value));
        if (value.kind == ExprKind::String) {
          if (auto error = validate(value.value, value.origin)) return error;
        } else if (value.kind == ExprKind::ArrayConstructor) {
          for (const auto element : value.operands) {
            const auto &name = query.expressions.at(element);
            if (name.kind == ExprKind::String)
              if (auto error = validate(name.value, name.origin)) return error;
          }
        }
      }
    }
    return {};
  }
  const auto name = ddl.name.empty() ? std::string("#primary") : ddl.name.front();
  const auto identity = entryKey(name);
  const auto existing = objects.find(identity);
  const bool create = command.action == CouchbaseIndexAction::Create;
  if (existing != objects.end()) {
    const bool present = existing->second.has_value();
    if (create && present)
      return ddl.ifNotExists ? std::nullopt :
          issue(DiagnosticCode::DuplicateAlias, command.origin, "Couchbase index already exists on this collection: " + name);
    if (!create && !present)
      return ddl.ifExists ? std::nullopt :
          issue(DiagnosticCode::InvalidQueryShape, command.origin, "Couchbase index was dropped earlier in this script: " + name);
  } else if (create && baseCurrent() && !couchbaseShadowsBase(host) && !relations.count(host)) {
    const auto inheritedIndexes = base->listObjects(context, kind, 4096);
    if (std::any_of(inheritedIndexes.begin(), inheritedIndexes.end(), [&](const auto &index) {
          return index.database == host.database && index.schema == host.schema &&
                 index.parent == host.name && index.name == name;
        }))
      return ddl.ifNotExists ? std::nullopt :
          issue(DiagnosticCode::DuplicateAlias, command.origin, "Couchbase index already exists on this collection: " + name);
  }
  const auto charge = couchbaseIndexCharge(identity);
  if (existing == objects.end()) {
    if (objects.size() >= 4096 || charge > 8 * 1024 * 1024 - bytes)
      return issue(DiagnosticCode::ResourceLimit, command.origin, "Couchbase script index declaration limit exceeded");
    bytes += charge;
  }
  if (create)
    putObject(identity, CatalogObjectDefinition{kind, host.database, host.schema, name, host.name, "script declaration"});
  else
    putObject(identity, std::nullopt);
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observeCouchbaseNamespace(
    const ModelStatement &query, const ScriptContext &catalog) {
  const auto &ddl = *query.ddl;
  const auto &command = *ddl.couchbaseNamespace;
  const bool create = query.kind == StatementKind::Create;
  const auto issue = [&](DiagnosticCode code, std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{code, command.nameOrigin, std::move(message)};
  };
  if (command.object == CouchbaseNamespaceObject::Collection) {
    auto identity = key(query.context, ddl.name);
    if (identity.database.empty() || identity.schema.empty()) return {};
    const auto scope = couchbaseScopeState({identity.database, identity.schema, {}});
    if (scope == State::Absent)
      return issue(DiagnosticCode::UnknownTable, "Couchbase collection belongs to a scope dropped earlier in the script");
    const auto existing = catalog.findTable(query.context, ddl.name);
    if (create && existing) {
      if (ddl.ifNotExists) return {};
      return issue(DiagnosticCode::InvalidQueryShape, "Couchbase collection already exists: " + identity.name);
    }
    if (!create && !existing && catalog.tableLookupComplete(query.context, ddl.name) && !ddl.ifExists)
      return issue(DiagnosticCode::UnknownTable, "Couchbase collection does not exist: " + identity.name);
    if (!create) {
      if (auto error = put(identity, {State::Absent, {}}, command.origin)) return error;
      forgetCouchbaseIndexes(identity.database, identity.schema, identity.name);
      return {};
    }
    TableDefinition table{identity.database, identity.schema, identity.name, {}};
    table.complete = table.arityKnown = false;
    return put(std::move(identity), {State::Present, std::move(table)}, command.origin);
  }

  const Key identity{ddl.name.front(), ddl.name.back(), {}};
  const auto state = couchbaseScopeState(identity);
  bool exists = state && *state != State::Absent;
  if (!state && baseCurrent()) {
    auto context = query.context;
    context.database = identity.database;
    context.schema.clear();
    const auto scopes = base->listObjects(context, CatalogObjectKind::Schema, 4096);
    exists = std::any_of(scopes.begin(), scopes.end(), [&](const auto &scope) {
      return scope.database == identity.database && scope.name == identity.schema;
    });
  }
  if (create && exists)
    return ddl.ifNotExists ? std::nullopt :
        issue(DiagnosticCode::InvalidQueryShape, "Couchbase scope already exists: " + identity.schema);
  if (!create && state == State::Absent)
    return ddl.ifExists ? std::nullopt :
        issue(DiagnosticCode::UnknownTable, "Couchbase scope was dropped earlier in the script: " + identity.schema);
  if (!couchbaseScopes.count(identity)) {
    const auto charge = sizeof(decltype(couchbaseScopes)::value_type) + identity.database.size() + identity.schema.size();
    if (couchbaseScopes.size() >= 4096 || charge > 8 * 1024 * 1024 - bytes)
      return issue(DiagnosticCode::ResourceLimit, "Couchbase script scope declaration limit exceeded");
    bytes += charge;
  }
  if (create) {
    // Guarded creation can leave an existing scope and its collections intact.
    couchbaseScopes.insert_or_assign(identity, !state && ddl.ifNotExists ? State::Unknown : State::Present);
    return {};
  }
  couchbaseScopes.insert_or_assign(identity, State::Absent);
  forgetCouchbaseIndexes(identity.database, identity.schema, {});
  auto relation = relations.lower_bound(identity);
  while (relation != relations.end() && relation->first.database == identity.database &&
         relation->first.schema == identity.schema) {
    bytes -= relationCharge(relation->first, relation->second);
    relation = relations.erase(relation);
  }
  return {};
}

std::optional<State> ScriptContext::Impl::cqlKeyspaceState(std::string_view name) const {
  for (const auto *scope = this; scope;) {
    if (const auto found = scope->cqlKeyspaces.find(name); found != scope->cqlKeyspaces.end())
      return found->second;
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && dialectScriptTraits(parent->d->dialect).isCassandra ? parent->d.get() : nullptr;
  }
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePinotTable(
    const ModelStatement &query, const ScriptContext &catalog) {
  const auto &ddl = *query.ddl;
  auto name = ddl.name;
  auto type = ddl.pinotTable->type;
  if (name.empty() || (query.kind == StatementKind::Create && !type))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "incomplete Apache Pinot table declaration"};
  if (query.kind == StatementKind::Drop && !type)
    if (const auto physical = pinotPhysicalName(name.back())) {
      type = physical->second;
      name.back().resize(physical->first.size());
    }
  auto identity = key(query.context, name);
  const auto existing = pinotTables.find(identity);
  const auto prior = catalog.findTable(query.context, name);
  const auto initial = catalog.tableLookupComplete(query.context, name) && !prior ? State::Absent : State::Unknown;
  auto variants = existing == pinotTables.end() ? PinotVariants{initial, initial} : existing->second;
  const auto change = [&](DeclaredRelation relation) -> std::optional<Diagnostic> {
    if (auto error = put(identity, std::move(relation), query.origin)) return error;
    pinotTables.insert_or_assign(identity, variants);
    return {};
  };
  if (query.kind == StatementKind::Drop) {
    const bool missing = type ? variants[static_cast<std::size_t>(*type)] == State::Absent :
        variants[0] == State::Absent && variants[1] == State::Absent;
    if (missing) {
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::UnknownTable, query.origin, "Apache Pinot table to drop does not exist"};
    }
    if (!type) {
      variants.fill(State::Absent);
      return change({State::Absent, {}});
    }
    const auto variant = static_cast<std::size_t>(*type);
    variants[variant] = State::Absent;
    const auto remaining = variants[1 - variant];
    if (remaining == State::Present && prior)
      return change({State::Present, *prior});
    return change({remaining == State::Absent ? State::Absent : State::Unknown, {}});
  }

  const auto variant = static_cast<std::size_t>(*type);
  if (variants[variant] == State::Present) {
    if (ddl.ifNotExists) return {};
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
                      "this physical Apache Pinot table is already declared in the script"};
  }
  if (ddl.ifNotExists && variants[variant] == State::Unknown) {
    if (prior) return {};
    return change({State::Unknown, {}});
  }
  TableDefinition table;
  table.database = identity.database;
  table.name = identity.name;
  for (const auto &column : ddl.definitions) table.columns.push_back(declaredColumn(column, scriptReferenceDialect(ScriptRefEngine::Pinot)));
  if (!ddl.constraints.empty()) table.primaryKey = ddl.constraints.front().columns;
  if (variants[1 - variant] == State::Present && prior) {
    const auto sameColumn = [](const auto &left, const auto &right) {
      return left.name == right.name && left.nonNullKnown == right.nonNullKnown &&
          left.sqlType && right.sqlType && *left.sqlType == *right.sqlType;
    };
    if (table.primaryKey != prior->primaryKey || table.columns.size() != prior->columns.size() ||
        !std::equal(table.columns.begin(), table.columns.end(), prior->columns.begin(), sameColumn))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
                        "physical Apache Pinot variants must share the logical table schema"};
  }
  variants[variant] = State::Present;
  return change({State::Present, std::move(table)});
}

std::optional<Diagnostic> ScriptContext::Impl::observeCqlKeyspace(const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &name = ddl.name.front();
  const auto state = cqlKeyspaceState(name);
  const auto issue = [&](std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, std::move(message)};
  };
  if (query.kind == StatementKind::Create) {
    bool exists = state == State::Present || state == State::Unknown;
    if (!state && baseCurrent()) {
      const auto schemas = base->listObjects(query.context, CatalogObjectKind::Schema, 4096);
      exists = std::any_of(schemas.begin(), schemas.end(), [&](const auto &schema) { return schema.name == name; });
    }
    if (exists) return ddl.ifNotExists ? std::nullopt : issue("CQL keyspace already exists: " + name);
  } else if (state == State::Absent) {
    return ddl.ifExists ? std::nullopt : issue("CQL keyspace was dropped earlier in this script: " + name);
  }
  if (query.kind == StatementKind::Alter) return {};
  const auto charge = sizeof(decltype(cqlKeyspaces)::value_type) + name.size();
  if (!cqlKeyspaces.count(name)) {
    if (cqlKeyspaces.size() >= 4096 || charge > 8 * 1024 * 1024 - bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "CQL keyspace declaration limit exceeded"};
    bytes += charge;
  }
  if (query.kind == StatementKind::Drop) {
    cqlKeyspaces.insert_or_assign(name, State::Absent);
    auto relation = relations.lower_bound({query.context.database, name, {}});
    while (relation != relations.end() && relation->first.database == query.context.database &&
           relation->first.schema == name) {
      bytes -= relationCharge(relation->first, relation->second);
      relation = relations.erase(relation);
    }
    for (auto object = objects.begin(); object != objects.end();) {
      const auto &identity = std::get<1>(object->first);
      if (identity.database == query.context.database && identity.schema == name) object = objects.erase(object);
      else ++object;
    }
  } else {
    const bool mayExistInBase = ddl.ifNotExists && !state && baseCurrent();
    cqlKeyspaces.insert_or_assign(name, mayExistInBase ? State::Unknown : State::Present);
  }
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observeDb2zStorage(const ModelStatement &query) {
  const auto &command = *query.ext().db2zStorage;
  const auto *space = std::get_if<Db2zTableSpaceOptions>(&command.options);
  const bool dropDatabase = query.kind == StatementKind::Drop && std::holds_alternative<Db2zDatabaseOptions>(command.options);
  const bool dropSpace = query.kind == StatementKind::Drop && space;
  const bool disableLogging = space && space->logged && !space->logged->value;
  std::vector<DeclaredRelation *> removed;
  if (dropDatabase || dropSpace || disableLogging) {
    const auto database = dropDatabase ? command.name.name : space->database ? space->database->name : "DSNDB04";
    for (auto &[key, relation] : relations) {
      (void)key;
      if (relation.state != State::Present || !relation.table.db2zTable) continue;
      const auto &table = *relation.table.db2zTable;
      if (!table.location || !table.location->database || table.location->database->name != database) continue;
      if (!dropDatabase && (!table.location->target || table.location->target->name != command.name.name)) continue;
      if (disableLogging && table.dataCapture && table.dataCapture->value)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, space->logged->origin,
                          "Db2 for z/OS DATA CAPTURE CHANGES requires this table space to remain logged"};
      if (dropDatabase || dropSpace) {
        if (table.restrictOnDrop && table.restrictOnDrop->value)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, command.name.origin,
                            "Db2 for z/OS table restricts dropping its physical storage: " + relation.table.name};
        removed.push_back(&relation);
      }
    }
  }
  if (auto error = db2zCatalog().observe(query)) return error;
  for (auto *relation : removed) *relation = DeclaredRelation{State::Absent, {}};
  return {};
}

std::vector<Key> ScriptContext::Impl::postgresInheritanceDescendants(std::set<std::uint64_t> roots) const {
  if (roots.empty()) return {};
  using Child = std::pair<std::uint64_t, const Key *>;
  std::map<std::uint64_t, std::vector<Child>> children;
  for (const auto &[key, relation] : relations) {
    const auto &table = relation.table;
    if (relation.state != State::Present || !table.postgresTableIdentity || !table.postgresInheritedParents) continue;
    for (const auto parent : *table.postgresInheritedParents)
      children[parent].push_back({table.postgresTableIdentity, &key});
  }
  std::vector<std::uint64_t> pending(roots.begin(), roots.end());
  std::vector<Key> result;
  for (std::size_t i = 0; i < pending.size(); ++i)
    if (const auto direct = children.find(pending[i]); direct != children.end())
      for (const auto &[id, key] : direct->second)
        if (roots.insert(id).second) {
          result.push_back(*key);
          pending.push_back(id);
        }
  return result;
}

std::optional<Diagnostic> ScriptContext::Impl::observeMySqlTablespace(const ModelStatement &q) {
  const auto &ddl = *q.ddl;
  const auto &space = *ddl.mySqlTablespace;
  const auto &name = ddl.name.front();
  constexpr auto kind = CatalogObjectKind::Tablespace;
  const auto identity = objectKey(kind, q.context, ddl.name, {});
  const auto prior = objects.find(identity);
  const auto *existing = prior != objects.end() && prior->second ? &*prior->second : nullptr;
  const auto reject = [&](std::string reason) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, space.origin, std::move(reason)};
  };
  if (q.kind == StatementKind::Create && existing)
    return reject("InnoDB tablespace is already declared in this script");
  if (q.kind != StatementKind::Create && prior != objects.end() && !existing)
    return reject("InnoDB tablespace was dropped or renamed earlier in this script");
  if (existing && existing->mySqlUndoActive.has_value() != space.undo)
    return reject("TABLESPACE and UNDO TABLESPACE target different InnoDB storage kinds");

  const auto usesSpace = [&](const DeclaredRelation &relation) {
    return relation.state == State::Present && relation.table.mySqlTablespace == name;
  };
  if (q.kind == StatementKind::Drop) {
    if (existing && existing->mySqlUndoActive == true)
      return reject("an InnoDB undo tablespace must be inactive before it can become empty");
    if (!space.undo && std::any_of(relations.begin(), relations.end(), [&](const auto &entry) {
          return usesSpace(entry.second);
        }))
      return reject("an InnoDB table in this script still uses the tablespace");
  }
  auto destination = identity;
  if (space.renamed) {
    destination = objectKey(kind, q.context, {*space.renamed}, {});
    const auto previousDestination = objects.find(destination);
    if (*space.renamed == name || (previousDestination != objects.end() && previousDestination->second))
      return reject("the new tablespace name is already in use");
  }
  std::size_t charge = sizeof(Objects::value_type) + name.size() * 2;
  if (space.renamed) {
    charge += sizeof(Objects::value_type) + space.renamed->size() * 2;
    if (space.renamed->size() > name.size())
      for (const auto &[key, relation] : relations)
        if (usesSpace(relation)) charge += space.renamed->size() - name.size();
  }
  if (objects.size() + (prior == objects.end()) + (space.renamed && !objects.count(destination)) > 4096 ||
      charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, space.origin, "InnoDB tablespaces exceed the script context budget"};

  if (q.kind == StatementKind::Drop || space.renamed) putObject(identity, {});
  if (q.kind != StatementKind::Drop) {
    const auto chosen = space.renamed.value_or(name);
    CatalogObjectDefinition entry{kind, {}, {}, chosen, {}, space.undo ? "InnoDB undo tablespace" : "InnoDB tablespace"};
    if (space.undo) entry.mySqlUndoActive = space.active.value_or(true);
    putObject(destination, std::move(entry));
    if (space.renamed)
      for (auto &[key, relation] : relations)
        if (usesSpace(relation)) relation.table.mySqlTablespace = chosen;
  }
  bytes += charge;
  return {};
}

void ScriptContext::markUnparsedRelation(const NameResolutionContext &ctx,
                                         const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 3 || d->relations.size() >= 1024) return;
  auto identity = d->relationKey(ctx, name);
  if (d->relations.find(identity) == d->relations.end())
    (void)d->put(std::move(identity), {State::Unknown, {}}, {});
}

} // namespace quesail::sql::compiler
