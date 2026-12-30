#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <cstdint>
namespace quesail::sql::compiler {
using namespace script_context_detail;

namespace script_context_detail {
std::optional<Diagnostic> appendMySqlSelectColumns(TableDefinition &result, TableDefinition &source, SourceRange origin) {
  std::map<std::string, std::size_t> projected;
  for (std::size_t i = 0; i < source.columns.size(); ++i) {
    auto &field = source.columns[i];
    field.mysqlGenerated = MySqlGeneratedStorage::Ordinary;
    field.mysqlAutoIncrement = false;
    field.nonNullKnown = false;
    field.hidden = false;
    if (field.sqlType && field.sqlType->nullability != Nullability::Unknown) {
      auto type = *field.sqlType;
      type.nullability = Nullability::Unknown;
      field.sqlType = std::make_shared<const SqlType>(std::move(type));
    }
    if (field.name.empty()) continue;
    if (!projected.emplace(asciiUpper(field.name), i).second)
      return Diagnostic{DiagnosticCode::DuplicateAlias, origin, "查询结果包含重复的建表列名：" + field.name};
  }
  std::vector<ColumnDefinition> ordered;
  ordered.reserve(result.columns.size() + source.columns.size());
  for (auto &field : result.columns) {
    const auto found = projected.find(asciiUpper(field.name));
    if (found == projected.end()) ordered.push_back(std::move(field));
    else if (field.mysqlGenerated != MySqlGeneratedStorage::Ordinary)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "建表查询不能向生成列写入值：" + field.name};
    else source.columns[found->second] = std::move(field);
  }
  for (auto &field : source.columns) ordered.push_back(std::move(field));
  result.columns = std::move(ordered);
  result.complete = source.complete;
  result.arityKnown = source.arityKnown && source.complete;
  return {};
}
bool canInferAlterColumns(const ModelDdl &ddl, DialectProfile profile) {
  if (ddl.ifExists || ddl.name.empty() || ddl.object != ObjectKind::Table || ddl.postgresForeignTable ||
      ddl.partition || ddl.partitionOperation || ddl.postgresPartitionLink || ddl.oraclePartitionOperation)
    return false;
  const bool mysqlColumns = hasFeatureGrammar(profile, SqlFeature::MySqlColumnPlacement);
  const auto st = dialectSemanticTraits(profile.dialect);
  const bool standard = profile.extension == SqlExtension::None &&
      (st.isPostgres || st.isSqlServer || st.isOracle || st.isSqlite);
  if (!standard && !mysqlColumns && profile.extension != SqlExtension::Dameng) return false;
  bool establishesColumn = false;
  for (const auto &action : ddl.actions) {
    switch (action.kind) {
    case AlterKind::AddColumn:
    case AlterKind::RenameColumn:
    case AlterKind::ModifyColumn:
    case AlterKind::ChangeColumn:
      if (!action.ifExists) establishesColumn = true;
      break;
    case AlterKind::DropColumn:
    case AlterKind::AddConstraint:
    case AlterKind::DropConstraint:
    case AlterKind::SetDefault:
    case AlterKind::DropDefault:
    case AlterKind::SetColumnVisibility:
      break;
    default:
      if (!mysqlColumns || !mysqlIndexAlteration(action.kind)) return false;
    }
  }
  return establishesColumn;
}
} // namespace script_context_detail


std::optional<State> ScriptContext::Impl::pinotPhysicalState(Key &key) const {
    const auto physical = pinotPhysicalName(key.name);
    if (!physical) return {};
    auto logical = key;
    logical.name = physical->first;
    const auto found = pinotTables.find(logical);
    if (found == pinotTables.end()) return {};
    const auto state = found->second[static_cast<std::size_t>(physical->second)];
    if (state == State::Unknown) return {};
    key = std::move(logical);
    return state;
  }


void ScriptContext::Impl::forgetCouchbaseIndexes(std::string_view bucket, std::string_view scope, std::string_view collection) {
    for (auto index = objects.lower_bound({CatalogObjectKind::Index,
                                          {std::string(bucket), std::string(scope), {}}, {}});
         index != objects.end();) {
      const auto &[kind, key, parent] = index->first;
      if (kind != CatalogObjectKind::Index || key.database != bucket || key.schema != scope) break;
      if (collection.empty() || parent == collection) {
        bytes -= couchbaseIndexCharge(index->first);
        index = objects.erase(index);
      } else {
        ++index;
      }
    }
  }


Key ScriptContext::Impl::visibleOwner(Key identity) const {
    if (mysqlTemporaryLayers) {
      const auto *local = scopedRelation(identity, true);
      identity.localTemporary = local && local->state == State::Present;
    }
    return identity;
  }



ScriptContext::Impl::Checkpoint ScriptContext::Impl::checkpoint() const {
    return {relationUndo.size(), objectUndo.size(), pgSchemaUndo.size(), pgRoutineSchemaUndo.size(),
            pgForeignImportUndo.size(), duckDbMacroUndo.size(), packageUndo.size(),
            routines.size(), bytes, cursorGeneration,
            pgSessionPath, pgEffectivePath, pgSessionRoutinePolicy, pgEffectiveRoutinePolicy,
            polarSessionSkipPartitionValidation, polarEffectiveSkipPartitionValidation,
            ivorySessionMode, ivoryEffectiveMode, edbSession, edbEffective, redshiftSession, redshiftEffective,
            pgSessionPrincipalUnknown, pgEffectivePrincipalUnknown, inherited};
  }


void ScriptContext::Impl::begin(bool fromSavepoint) {
    if (!transactionStart) {
      transactionStart = checkpoint();
      startsWithSavepoint = fromSavepoint;
    }
  }


void ScriptContext::Impl::rewind(Checkpoint state, bool typeDdlRollbackUnknown) {
    std::set<ObjectKey> uncertainTypes;
    if (typeDdlRollbackUnknown)
      for (std::size_t i = state.objectEdits; i < objectUndo.size(); ++i)
        if (std::get<0>(objectUndo[i].first) == CatalogObjectKind::Type)
          uncertainTypes.insert(objectUndo[i].first);
    rewind(relations, relationUndo, state.relationEdits);
    rewind(objects, objectUndo, state.objectEdits);
    rewind(pgSchemaOrigins, pgSchemaUndo, state.pgSchemaEdits);
    rewind(pgRoutineSchemas, pgRoutineSchemaUndo, state.pgRoutineSchemaEdits);
    rewind(pgForeignImports, pgForeignImportUndo, state.pgForeignImportEdits);
    rewind(duckDbMacros, duckDbMacroUndo, state.duckDbMacroEdits);
    rewind(packages, packageUndo, state.packageEdits);
    routines.resize(state.routines);
    bytes = state.bytes;
    pgSessionPath = std::move(state.pgSessionPath);
    pgEffectivePath = std::move(state.pgEffectivePath);
    pgSessionRoutinePolicy = state.pgSessionRoutinePolicy;
    pgEffectiveRoutinePolicy = state.pgEffectiveRoutinePolicy;
    polarSessionSkipPartitionValidation = state.polarSessionSkipPartitionValidation;
    polarEffectiveSkipPartitionValidation = state.polarEffectiveSkipPartitionValidation;
    ivorySessionMode = state.ivorySessionMode;
    ivoryEffectiveMode = state.ivoryEffectiveMode;
    edbSession = state.edbSession;
    edbEffective = state.edbEffective;
    redshiftSession = state.redshiftSession;
    redshiftEffective = state.redshiftEffective;
    pgSessionPrincipalUnknown = state.pgSessionPrincipalUnknown;
    pgEffectivePrincipalUnknown = state.pgEffectivePrincipalUnknown;
    inherited = state.inherited;
    // YugabyteDB can run DDL in a separate transaction or roll it back with
    // the outer transaction, depending on server settings and isolation.
    // Suppress stale shapes for precisely the affected type identities.
    for (const auto &identity : uncertainTypes) {
      const auto &key = std::get<1>(identity);
      bytes += sizeof(Objects::value_type) + 2 * (key.database.size() + key.schema.size() + key.name.size());
      putObject(identity, CatalogObjectDefinition{CatalogObjectKind::Type, key.database, key.schema, key.name});
    }
    for (auto &[name, cursor] : cursors) {
      (void)name;
      if (cursor.generation > state.cursorGeneration) cursor.open = false;
    }
  }

void ScriptContext::Impl::finish() {
    pgEffectivePath = pgSessionPath;
    pgEffectiveRoutinePolicy = pgSessionRoutinePolicy;
    polarEffectiveSkipPartitionValidation = polarSessionSkipPartitionValidation;
    pgEffectivePrincipalUnknown = pgSessionPrincipalUnknown;
    ivoryEffectiveMode = ivorySessionMode;
    edbEffective = edbSession;
    redshiftEffective = redshiftSession;
    transactionStart.reset();
    auroraDsqlWork = {};
    savepoints.clear();
    relationUndo.clear();
    objectUndo.clear();
    pgSchemaUndo.clear();
    pgRoutineSchemaUndo.clear();
    pgForeignImportUndo.clear();
    duckDbMacroUndo.clear();
    packageUndo.clear();
    startsWithSavepoint = false;
  }


void ScriptContext::Impl::clearDeclarations(bool keepMySqlSession) {
    db2iSystemRelations.clear();
    db2zStorage.reset();
    mysqlNdbDisk.reset();
    finish();
    inherited = false;
    // MySQL ROLLBACK does not undo CREATE/DROP TEMPORARY TABLE. Discard
    // ordinary facts conservatively, but keep the session's live shapes.
    if (keepMySqlSession && mysqlTemporaryLayers) {
      for (auto it = relations.begin(); it != relations.end();) {
        if (it->first.localTemporary && it->second.state == State::Present) ++it;
        else it = relations.erase(it);
      }
      mysqlTemporaryLayers = !relations.empty();
    } else {
      mysqlTemporaryLayers = false;
      relations.clear();
    }
    cqlKeyspaces.clear();
    couchbaseScopes.clear();
    routines.clear();
    packages.clear();
    staleOracleSignatures.clear();
    pgSchemaOrigins.clear();
    pgRoutineSchemas.clear();
    pgForeignImports.clear();
    duckDbMacros.clear();
    if (keepMySqlSession) {
      const auto priorBytes = bytes;
      bytes = 0;
      for (const auto &[identity, relation] : relations) bytes += relationCharge(identity, relation);
      for (auto it = objects.begin(); it != objects.end();) {
        const auto &[kind, name, parent] = it->first;
        if (kind == CatalogObjectKind::MySqlAccount) {
          bytes += sizeof(it->first) + sizeof(it->second) + 2 * (name.name.size() + name.schema.size());
        } else if (kind == CatalogObjectKind::Index && name.localTemporary && it->second &&
                   relations.count({name.database, name.schema, parent, true})) {
          bytes += indexCharge(it->first, it->second);
        } else {
          it = objects.erase(it);
          continue;
        }
        ++it;
      }
      // Recount retained entries without increasing the previous budget
      // (standalone CREATE INDEX uses a different charging policy).
      bytes = std::min(bytes, priorBytes);
    } else {
      objects.clear();
      inheritedMySqlAccounts = false;
      bytes = 0;
    }
  }


std::string ScriptContext::Impl::canonical(std::string s) const {
    return insensitive ? fold(std::move(s)) : s;
  }


Key ScriptContext::Impl::relationKey(const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
    auto identity = key(ctx, name);
    // One physical entry for #t, dbo.#t, tempdb..#t and tempdb.dbo.#t.
    // Do not borrow a script table for another database or a custom schema.
    if (dialectSemanticTraits(dialect).isSqlServer && !identity.name.empty() && identity.name.front() == '#') {
      const bool dbo = fold(identity.schema) == "dbo";
      const bool current = identity.database == canonical(currentSqlServerDatabase());
      const bool tempdb = fold(identity.database) == "tempdb";
      if (name.size() == 1 || (tempdb && (identity.schema.empty() || dbo)) ||
          (!tempdb && current && (dbo || identity.schema == canonical(names.schema)))) {
        identity.database = "tempdb";
        identity.schema = "dbo";
      }
    }
    if (db2iSystemRelations.empty()) return identity;
    const auto alias = db2iSystemRelations.find(identity);
    if (alias == db2iSystemRelations.end()) return identity;
    const auto direct = relations.find(identity);
    if (direct != relations.end() && direct->second.state == State::Present) return identity;
    return alias->second;
  }


Key ScriptContext::Impl::packageKey(const std::string &database, const std::string &owner, const std::string &name) const {
    return key({database, owner, dialect}, {name});
  }


bool ScriptContext::Impl::objectNameScopedToTable(CatalogObjectKind kind) const {
    return kind == CatalogObjectKind::Statistic ||
        (kind == CatalogObjectKind::Index &&
         (mysql(dialect) || dialectSemanticTraits(dialect).isSqlServer || dialectSemanticTraits(dialect).isCouchbaseSql || cockroachIndexes));
  }


State ScriptContext::Impl::h2SchemaState(const Key &object) const {
    if (!dialectSemanticTraits(dialect).isH2) return State::Unknown;
    const auto state = objects.find({CatalogObjectKind::Schema, {object.database, {}, object.schema}, {}});
    if (state == objects.end()) return State::Unknown;
    return state->second ? State::Present : State::Absent;
  }


void ScriptContext::Impl::forgetMySqlAccounts() {
    for (auto it = objects.begin(); it != objects.end();) {
      if (std::get<0>(it->first) == CatalogObjectKind::MySqlAccount) it = objects.erase(it);
      else ++it;
    }
    inheritedMySqlAccounts = false;
  }


std::size_t ScriptContext::Impl::relationCharge(const Key &key, const DeclaredRelation &relation) {
    std::size_t charge = sizeof(DeclaredRelation) + sizeof(Key) + key.database.size() +
        key.schema.size() + key.name.size() + relation.table.name.size() +
        relation.table.database.size() + relation.table.schema.size() +
        (relation.table.tiDbTtlColumn ? relation.table.tiDbTtlColumn->size() : 0) +
        (relation.table.spannerTtlColumn ? relation.table.spannerTtlColumn->size() : 0) +
        (relation.table.postgresForeignServer ? relation.table.postgresForeignServer->size() : 0);
    charge += relation.table.comment.size();
    for (const auto &column : relation.table.columns)
      charge += sizeof(column) + column.name.size() + column.comment.size();
    if (relation.table.fireboltAdvisoryKeys)
      for (const auto &key : *relation.table.fireboltAdvisoryKeys) {
        charge += sizeof(key);
        for (const auto &column : key) charge += sizeof(column) + column.size();
      }
    if (relation.table.spannerGeneratedDependencies)
      for (const auto &[column, sources] : *relation.table.spannerGeneratedDependencies) {
        charge += sizeof(column) + column.size() + sizeof(sources);
        for (const auto &source : sources) charge += sizeof(source) + source.size();
      }
    if (relation.table.spannerViewReferences)
      for (const auto &ref : *relation.table.spannerViewReferences) {
        charge += sizeof(ref) + ref.database.size() + ref.schema.size() + ref.relation.size();
        for (const auto &column : ref.columns) charge += sizeof(column) + column.size();
        for (const auto &column : ref.projectedColumns) charge += sizeof(column) + column.size();
      }
    for (const auto &name : relation.table.primaryKey) charge += sizeof(name) + name.size();
    if (relation.table.ydbIndexes)
      for (const auto &[name, columns] : *relation.table.ydbIndexes) {
        charge += sizeof(name) + name.size() + sizeof(columns);
        for (const auto &column : columns) charge += sizeof(column) + column.size();
      }
    if (relation.table.spannerKeyDescending) charge += (relation.table.spannerKeyDescending->size() + 7) / 8;
    if (relation.table.postgresTemporalKeys)
      for (const auto &key : *relation.table.postgresTemporalKeys) {
        charge += sizeof(key);
        for (const auto &name : key.columns) charge += sizeof(name) + name.size();
      }
    if (relation.table.postgresInheritedParents)
      charge += relation.table.postgresInheritedParents->size() * sizeof(std::uint64_t);
    if (relation.table.mySqlTablespace) charge += relation.table.mySqlTablespace->size();
    if (relation.table.oracleConstraints)
      for (const auto &constraint : *relation.table.oracleConstraints) {
        charge += sizeof(constraint) + (constraint.name ? constraint.name->size() : 0);
        for (const auto &column : constraint.columns) charge += sizeof(column) + column.size();
      }
    if (relation.table.auroraDsqlConstraints)
      for (const auto &constraint : *relation.table.auroraDsqlConstraints)
        charge += sizeof(constraint) + constraint.name.size();
    if (relation.table.fabricWarehouse) {
      const auto &table = *relation.table.fabricWarehouse;
      const auto names = [](const auto &items) {
        std::size_t bytes = 0;
        for (const auto &name : items) bytes += sizeof(name) + name.size();
        return bytes;
      };
      charge += sizeof(table) + names(table.layout.clusteringColumns) +
          table.layout.clusteringOrigins.size() * sizeof(SourceRange) +
          (table.identity ? table.identity->size() : 0);
      for (const auto &constraint : table.advisoryKeys)
        charge += sizeof(constraint) + constraint.name.size() + names(constraint.columns) +
            names(constraint.referencedTable) + names(constraint.referencedColumns);
    }
    return charge;
  }


void ScriptContext::Impl::updateMonetDbIndexParents(const Key &table, const std::string *destination) {
    const auto kind = CatalogObjectKind::Index;
    for (auto current = objects.lower_bound({kind, {table.database, table.schema, {}}, {}});
         current != objects.end(); ++current) {
      const auto &[identity, object] = *current;
      const auto &[objectKind, key, parentKey] = identity;
      if (objectKind != kind || key.database != table.database || key.schema != table.schema) break;
      if (!object || canonical(object->parent) != table.name) continue;
      if (destination) {
        auto renamed = *object;
        renamed.parent = *destination;
        putObject(identity, std::move(renamed));
      } else {
        putObject(identity, std::nullopt);
      }
    }
  }


bool ScriptContext::Impl::droppedPostgresForeignServer(const NameResolutionContext &context, const std::string &name) const {
    const auto entry = objects.find(objectKey(CatalogObjectKind::ForeignServer, context, {name}, {}));
    return entry != objects.end() && !entry->second;
  }


std::optional<std::string> ScriptContext::Impl::postgresPhysicalSchema(const Key &key) const {
    if (pgSchemaOrigins.empty()) return key.schema;
    const auto found = pgSchemaOrigins.find({key.database, {}, key.schema});
    return found == pgSchemaOrigins.end() ? std::optional<std::string>{key.schema} : found->second;
  }


std::map<std::string, std::string> ScriptContext::Impl::postgresSchemaMoves(const std::string &database) const {
    std::map<std::string, std::string> result;
    for (const auto &[key, original] : pgSchemaOrigins)
      if (key.database == database && original && *original != key.name) result.emplace(*original, key.name);
    return result;
  }


std::optional<std::vector<std::string>> ScriptContext::Impl::postgresPhysicalName(const Key &key, const std::vector<std::string> &name) const {
    const auto physical = postgresPhysicalSchema(key);
    if (!physical) return {};
    if (*physical == key.schema || name.empty()) return name;
    auto result = name;
    if (result.size() == 1) result.insert(result.begin(), *physical);
    else result[result.size() - 2] = *physical;
    return result;
  }


std::optional<std::string_view> ScriptContext::Impl::postgresRoutineSchema(std::size_t index) const {
    const auto moved = pgRoutineSchemas.find(index);
    if (moved == pgRoutineSchemas.end()) return routines[index].schema;
    if (moved->second) return *moved->second;
    return {};
  }


ScriptContext::Impl::PgReplacements ScriptContext::Impl::postgresReplacements(bool procedure, const Key *target) const {
    PgReplacements result;
    if (!dialectSemanticTraits(dialect).isPostgres || procedure) return result;
    for (std::size_t i = 0; i < routines.size(); ++i) {
      const auto &entry = routines[i];
      if (!entry.replaceFunction || (target && (entry.name != target->name ||
          entry.database != target->database))) continue;
      const auto schema = postgresRoutineSchema(i);
      if (!schema || (target && *schema != target->schema)) continue;
      if (auto inputs = postgresRoutineInputs(entry)) {
        auto &overloads = result.entries[{entry.database, *schema, entry.name}];
        // Zero denotes an inherited row. Local declarations are one-based.
        if (overloads.insert_or_assign(std::move(*inputs), i + 1).second) ++result.count;
      }
    }
    return result;
  }


std::optional<Diagnostic> ScriptContext::Impl::observePostgresRole(const ModelPgRole &role) {
    using Action = PgRoleAction;
    constexpr auto kind = CatalogObjectKind::Role;
    if ((role.action == Action::Create || role.action == Action::Rename || role.action == Action::Drop) &&
        (role.targets.empty() || std::any_of(role.targets.begin(), role.targets.end(),
             [](const auto &target) { return !target.name; }) || (role.action == Action::Rename && !role.newName)))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, role.origin, "missing PostgreSQL role name"};
    const auto key = [&](const std::string &name) { return objectKey(kind, names, {name}, {}); };
    const auto state = [&](const std::string &name) -> std::optional<bool> {
      const auto entry = objects.find(key(name));
      return entry == objects.end() ? std::nullopt : std::optional<bool>(entry->second.has_value());
    };
    const auto missing = [&](const auto &roles) -> std::optional<Diagnostic> {
      for (const auto &ref : roles)
        if (ref.name && state(*ref.name) == false)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, ref.origin,
                            "PostgreSQL role has been dropped or renamed earlier in this script: " + *ref.name};
      return {};
    };
    const auto duplicate = [&](const std::string &name, SourceRange origin) -> std::optional<Diagnostic> {
      if (state(name) == true)
        return Diagnostic{DiagnosticCode::DuplicateAlias, origin, "PostgreSQL role already exists in this script: " + name};
      return {};
    };
    if (role.action != Action::Create && !(role.action == Action::Drop && role.ifExists))
      if (auto error = missing(role.targets)) return error;
    if (auto error = missing(role.members)) return error;
    for (const auto &membership : role.membership)
      if (auto error = missing(membership.roles)) return error;
    Objects changes;
    const auto declare = [&](const auto &name) {
      changes.insert_or_assign(key(name), CatalogObjectDefinition{kind, {}, {}, name, {}, "PostgreSQL role"});
    };
    if (role.action == Action::Create) {
      const auto &target = role.targets.front();
      if (auto error = duplicate(*target.name, target.origin)) return error;
      declare(*target.name);
    } else if (role.action == Action::Rename) {
      if (auto error = duplicate(*role.newName, role.origin)) return error;
      changes.insert_or_assign(key(*role.targets.front().name), std::nullopt);
      declare(*role.newName);
    } else if (role.action == Action::Drop) {
      for (const auto &target : role.targets)
        changes.insert_or_assign(key(*target.name), std::nullopt);
    }
    std::size_t added = 0, charge = 0;
    for (const auto &[key, value] : changes) {
      if (!objects.count(key)) ++added;
      charge += sizeof(key) + sizeof(value) + std::get<1>(key).name.size() + (value ? value->name.size() : 0);
    }
    if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, role.origin, "script role declarations exceed the object/byte budget"};
    bytes += charge;
    for (auto &[key, value] : changes) putObject(key, std::move(value));
    return {};
  }


std::map<std::string, FunctionalColumns> ScriptContext::Impl::functionalIndexes(const Key &owner) const {
    std::map<std::string, FunctionalColumns> result;
    if (!dialectSemanticTraits(dialect).isMySql) return result;
    for (const auto *layer = this; layer;) {
      const auto relation = layer->relations.find(owner);
      if (relation != layer->relations.end() && relation->second.state == State::Absent) break;
      for (const auto &[id, object] : layer->objects) {
        const auto &[kind, identity, parent] = id;
        if (kind != CatalogObjectKind::Index || parent != owner.name ||
            identity.localTemporary != owner.localTemporary || identity.database != owner.database || identity.schema != owner.schema) continue;
        result.emplace(identity.name, object ? object->mysqlFunctionalColumns : FunctionalColumns{});
      }
      if (relation != layer->relations.end() && !relation->second.retainsCatalogObjects) break;
      const auto *parent = layer->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->base) : nullptr;
      layer = parent ? parent->d.get() : nullptr;
    }
    return result;
  }


std::optional<Diagnostic> ScriptContext::Impl::checkFunctionalColumnDrop(const ModelDdl &ddl, const Key &owner) const {
    std::map<std::string, SourceRange> droppedColumns;
    std::set<std::string> droppedIndexes;
    for (const auto &action : ddl.actions) {
      if (!action.name) continue;
      if (action.kind == AlterKind::DropColumn) droppedColumns.emplace(fold(*action.name), action.origin);
      if (action.kind == AlterKind::DropIndex) droppedIndexes.insert(fold(*action.name));
    }
    if (droppedColumns.empty()) return {};
    for (const auto &[name, inputs] : functionalIndexes(owner)) {
      if (!inputs || droppedIndexes.count(name)) continue;
      for (const auto &column : *inputs) {
        const auto drop = droppedColumns.find(column);
        if (drop != droppedColumns.end())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, drop->second,
                            "此列仍被函数索引引用，请先删除关联索引"};
      }
    }
    return {};
  }


std::size_t ScriptContext::Impl::indexCharge(const ObjectKey &object, const std::optional<CatalogObjectDefinition> &value) {
    const auto &[kind, index, parent] = object;
    (void)kind;
    auto charge = sizeof(Objects::value_type) + 4 * sizeof(void *) +
        index.database.size() + index.schema.size() + index.name.size() + parent.size();
    if (value) {
      charge += value->database.size() + value->schema.size() + value->name.size() +
                value->parent.size() + value->detail.size();
      charge += functionalColumnBytes(value->mysqlFunctionalColumns);
      for (const auto &field : value->indexKeys) charge += sizeof(field) + field.size();
    }
    return charge;
  }


std::optional<Diagnostic> ScriptContext::Impl::budgetIndexEdits(const ModelStatement &q, IndexEdits &edits) const {
    std::size_t newEntries = 0;
    for (const auto &[object, value] : edits.changes) {
      newEntries += !objects.count(object);
      edits.bytes += indexCharge(object, value);
    }
    if (objects.size() + newEntries > 1024 || edits.bytes > 8 * 1024 * 1024 - bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script index context exceeds object or byte budget"};
    return {};
  }


void ScriptContext::Impl::commitIndexEdits(IndexEdits edits) {
    for (auto entry = edits.changes.begin(); entry != edits.changes.end();) {
      auto object = edits.changes.extract(entry++);
      putObject(std::move(object.key()), std::move(object.mapped()));
    }
  }


TableDefinition ScriptContext::Impl::output(const ModelProgram &program, QueryId id) const {
    TableDefinition out;
    if (!id || id > program.queries.size()) {
      out.complete = out.arityKnown = false;
      return out;
    }
    const auto &q = program.queries[id - 1];
    if (q.projections.size() > 8192) {
      out.complete = out.arityKnown = false;
      return out;
    }
    for (const auto &p : q.projections) {
      if (out.columns.size() >= 8192) {
        out.complete = out.arityKnown = false;
        return out;
      }
      const auto &e = q.expressions.at(p.expression);
      if (e.kind == ExprKind::Star) {
        const ModelTable *table = nullptr;
        if (q.tables.size() == 1)
          table = &q.tables[0];
        else if (e.name.size() > 1)
          for (const auto &t : q.tables)
            if ((!t.alias.empty() && t.alias == e.name[e.name.size() - 2]) ||
                (t.alias.empty() && !t.name.empty() &&
                 t.name.back() == e.name[e.name.size() - 2])) {
              table = &t;
              break;
            }
        if (table && table->definition) {
          for (const auto &column : table->definition->columns) {
            if (column.hidden) continue;
            if (out.columns.size() >= 8192) {
              out.complete = out.arityKnown = false;
              return out;
            }
            out.columns.push_back(column);
          }
          out.complete &= table->definition->complete;
          out.arityKnown &= table->definition->arityKnown;
        } else
          out.complete = out.arityKnown = false;
      } else {
        auto name = p.alias;
        if (name.empty() && e.kind == ExprKind::Name && !e.name.empty())
          name = e.name.back();
        if (name.empty())
          out.complete = false;
        auto type = program.types.get(e.sqlType);
        const bool spanner = program.sourceExtension == SqlExtension::Spanner ||
                             program.sourceExtension == SqlExtension::SpannerPostgres;
        if (!e.sqlType && (isEmbeddedJavaSql(dialect) || program.sourceExtension == SqlExtension::EdbAdvancedServer || spanner) &&
            e.kind == ExprKind::Name && e.binding &&
            e.binding->scope == id && e.binding->table < q.tables.size()) {
          // The next statement binds before batch-wide type inference. Preserve
          // the storage type already known for a direct column projection.
          const auto &table = q.tables[e.binding->table].definition;
          if (table && e.binding->column < table->columns.size() && table->columns[e.binding->column].sqlType) {
            type = *table->columns[e.binding->column].sqlType;
            type.nullability = Nullability::Unknown;
          }
        }
        if (spanner && type.family == TypeFamily::Unknown) {
          if (e.castType) type = resolveDeclaredType(*e.castType, program.sourceProfile(q), TypeUse::Cast).type;
          else type = categoryType(e.type);
        }
        const auto category = spanner ? valueCategory(type) : e.type;
        out.columns.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
        // A view alias on a direct field keeps its generation restriction.
        // Expressions computed from that field do not inherit its identity.
        if (dialectSemanticTraits(program.sourceDialect).isMySql && e.kind == ExprKind::Name &&
            e.binding && e.binding->scope == id && e.binding->table < q.tables.size() &&
            e.extraOrEmpty().coalescedBindings.empty()) {
          const auto &source = q.tables[e.binding->table].definition;
          if (source && e.binding->column < source->columns.size())
            out.columns.back().mysqlGenerated = source->columns[e.binding->column].mysqlGenerated;
        }
      }
    }
    return out;
  }

}
