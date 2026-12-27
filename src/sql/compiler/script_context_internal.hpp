#pragma once

#include "cloneable_unique_ptr.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "doris_policy.hpp"
#include "parser.hpp"
#include "oracle_view.hpp"
#include "oracle_partition.hpp"
#include "postgres_extension.hpp"
#include "postgres_routine_inputs.hpp"
#include "postgres_view.hpp"
#include "postgres_subscription.hpp"
#include "postgres_temporal_constraints.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "db2_registers.hpp"
#include "db2z_storage.hpp"
#include "mysql_variables.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_ndb.hpp"
#include "sqlserver_session.hpp"
#include "sqlserver_local_scalar.hpp"
#include "local_scope.hpp"
#include "vitess_vschema.hpp"
#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include "sqlserver_partition_ddl.hpp"

namespace quesail::sql::compiler {
namespace script_context_detail {
inline bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
inline std::string fold(std::string s) {
  for (auto &c : s)
    if (c >= 'A' && c <= 'Z')
      c += 32;
  return s;
}
// Schema moves apply only to the inherited snapshot. Script declarations
// already use their visible names, including schemas recreated after a drop.
template<class Definition>
void appendInherited(std::vector<Definition> &out, std::vector<Definition> cached,
                     const std::map<std::string, std::string> &moves, std::size_t limit) {
  if (cached.size() > limit - out.size()) cached.resize(limit - out.size());
  if (!moves.empty())
    for (auto &item : cached)
      if (const auto moved = moves.find(item.schema); moved != moves.end()) item.schema = moved->second;
  if (out.empty()) out = std::move(cached);
  else out.insert(out.end(), std::make_move_iterator(cached.begin()), std::make_move_iterator(cached.end()));
}

struct Key {
  std::string database, schema, name;
  bool localTemporary = false;
  bool operator<(const Key &b) const {
    return std::tie(database, schema, name, localTemporary) <
           std::tie(b.database, b.schema, b.name, b.localTemporary);
  }
};
enum class State { Present, Absent, Unknown };

// MySQL CTAS puts declarations absent from the SELECT first. A declared
// override takes the position of the matching SELECT output. Generated
// values read from another table become ordinary materialized fields.
inline std::optional<Diagnostic> appendMySqlSelectColumns(TableDefinition &result, TableDefinition &source,
                                                  SourceRange origin) {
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

// An unguarded ALTER may establish a few columns even when the client has
// no base snapshot. Retain just those positive facts. A missing name in
// this shape must never prove an unknown column or a wildcard row width.
inline bool canInferAlterColumns(const ModelDdl &ddl, DialectProfile profile) {
  if (ddl.ifExists || ddl.name.empty() || ddl.object != ObjectKind::Table || ddl.postgresForeignTable ||
      ddl.partition || ddl.partitionOperation || ddl.postgresPartitionLink || ddl.oraclePartitionOperation)
    return false;
  const bool mysqlColumns = hasFeatureGrammar(profile, SqlFeature::MySqlColumnPlacement);
  const bool standard = profile.extension == SqlExtension::None &&
      (profile.dialect == Dialect::PostgreSQL || profile.dialect == Dialect::SQLServer ||
       profile.dialect == Dialect::Oracle || profile.dialect == Dialect::SQLite);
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

inline bool informixCatalogVisible(const NameResolutionContext &context) {
  return context.informixDatabaseScope != InformixDatabaseScope::Remote &&
         context.informixDatabaseScope != InformixDatabaseScope::Closed;
}
// An index inherits its resolved table's namespace, including when the
// statement named an external catalog before any USE or SWITCH command.
inline NameResolutionContext relationNamespace(const NameResolutionContext &scope, Dialect dialect,
                                        const std::string &database, const std::string &schema) {
  NameResolutionContext owner{database, schema, dialect};
  owner.olapCatalogs = scope.olapCatalogs;
  owner.separateMySqlSchema = scope.separateMySqlSchema ||
      (scope.olapCatalogs && !schema.empty() && database != schema);
  return owner;
}
// Dependencies of expressions are not ordered index columns. Retain
// only bound names, never a reference to another compilation's ExprIds.
using FunctionalColumns = std::shared_ptr<const std::vector<std::string>>;
template<class Keys>
FunctionalColumns mysqlFunctionalColumns(const ModelStatement &q, const Keys &keys) {
  std::set<std::string> columns;
  for (const auto &key : keys) {
    if (!key.mysqlFunctionalInputs) continue;
    for (const auto id : key.mysqlFunctionalInputs->columns) {
      const auto &input = q.expressions.at(id);
      if (!input.binding || input.binding->scope != q.id || input.binding->table >= q.tables.size()) continue;
      const auto &table = q.tables[input.binding->table];
      if (!table.definition || input.binding->column >= table.definition->columns.size()) continue;
      columns.insert(fold(table.definition->columns[input.binding->column].name));
    }
  }
  if (columns.empty()) return {};
  return std::make_shared<const std::vector<std::string>>(columns.begin(), columns.end());
}
inline std::size_t functionalColumnBytes(const FunctionalColumns &inputs) {
  if (!inputs) return 0;
  std::size_t bytes = sizeof(*inputs);
  for (const auto &column : *inputs) bytes += sizeof(column) + column.size();
  return bytes;
}

struct DeclaredRelation {
  State state = State::Unknown;
  TableDefinition table;
  bool retainsCatalogObjects = false;
};

std::vector<std::string> edbLookupSchemas(const NameResolutionContext &context);
std::optional<Diagnostic> checkPreparedCall(const ModelStatement &statement, bool allocated,
                                            bool known, std::optional<std::size_t> parameters);
} // namespace script_context_detail

using script_context_detail::FunctionalColumns;
using script_context_detail::Key;
using script_context_detail::State;
using script_context_detail::DeclaredRelation;
using script_context_detail::mysql;
using script_context_detail::fold;
using script_context_detail::appendInherited;
using script_context_detail::appendMySqlSelectColumns;
using script_context_detail::canInferAlterColumns;
using script_context_detail::informixCatalogVisible;
using script_context_detail::relationNamespace;
using script_context_detail::mysqlFunctionalColumns;
using script_context_detail::functionalColumnBytes;
using script_context_detail::edbLookupSchemas;
using script_context_detail::checkPreparedCall;

struct ScriptContext::Impl {
  Dialect dialect;
  const CatalogSnapshot *base;
  NameResolutionContext names;
  bool olapIndexes = false;
  bool cockroachIndexes = false;
  bool inherited = true, insensitive = false;
  std::size_t bytes = 0;
  using Relations = std::map<Key, DeclaredRelation>;
  using ObjectKey = std::tuple<CatalogObjectKind, Key, std::string>;
  using Objects = std::map<ObjectKey, std::optional<CatalogObjectDefinition>>;
  using PgSchemaOrigins = std::map<Key, std::optional<std::string>>;
  using PgRoutineSchemas = std::map<std::size_t, std::optional<std::string>>;
  using PgForeignImports = std::map<Key, bool>;
  using DuckDbMacroKey = std::pair<Key, bool>; // Scalar and table macros occupy distinct namespaces.
  using DuckDbMacros = std::map<DuckDbMacroKey, std::shared_ptr<const RoutineDefinition>>;
  template<class Map>
  using UndoLog = std::vector<std::pair<typename Map::key_type,
                                       std::optional<typename Map::mapped_type>>>;
  Relations relations;
  std::uint64_t nextPostgresTableIdentity = 0;
  std::vector<Key> postgresInheritanceDescendants(std::set<std::uint64_t> roots) const;
  using SpannerViews = std::map<Key, const TableDefinition *>;
  Key spannerViewKey(Key) const;
  SpannerViews spannerKnownViews() const;
  std::optional<Diagnostic> checkSpannerViewDependencies(const ModelStatement &, const Key &,
      const TableDefinition *before = nullptr, const TableDefinition *after = nullptr,
      const std::string *column = nullptr, SourceRange origin = {}) const;
  std::map<Key, Key> db2iSystemRelations;
  using PinotVariants = std::array<State, 2>;
  std::map<Key, PinotVariants> pinotTables;
  std::optional<Diagnostic> observePinotTable(const ModelStatement &, const ScriptContext &);
  static std::optional<std::pair<std::string_view, PinotTableType>> pinotPhysicalName(std::string_view name) {
    constexpr std::pair<std::string_view, PinotTableType> suffixes[]{
        {"_OFFLINE", PinotTableType::Offline}, {"_REALTIME", PinotTableType::Realtime}};
    for (const auto &[suffix, type] : suffixes)
      if (name.size() > suffix.size() && name.substr(name.size() - suffix.size()) == suffix)
        return std::pair{name.substr(0, name.size() - suffix.size()), type};
    return {};
  }
  std::optional<State> pinotPhysicalState(Key &key) const {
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
  // Present means freshly created in this script, Unknown means guarded create
  // with no evidence about the preexisting catalog, Absent is a DROP tombstone.
  std::map<std::string, State, std::less<>> cqlKeyspaces;
  std::optional<State> cqlKeyspaceState(std::string_view) const;
  bool cqlShadowsBase(std::string_view name) const {
    const auto found = cqlKeyspaces.find(name);
    return found != cqlKeyspaces.end() && found->second != State::Unknown;
  }
  std::optional<Diagnostic> observeCqlKeyspace(const ModelStatement &);
  std::map<Key, State> couchbaseScopes;
  std::optional<State> couchbaseScopeState(const Key &) const;
  bool couchbaseShadowsBase(const Key &key) const {
    return dialect == Dialect::CouchbaseSql &&
           couchbaseScopeState({key.database, key.schema, {}}).value_or(State::Unknown) != State::Unknown;
  }
  std::optional<Diagnostic> observeCouchbaseNamespace(const ModelStatement &, const ScriptContext &);
  std::optional<Diagnostic> observeCouchbaseIndex(const ModelStatement &);
  static std::size_t couchbaseIndexCharge(const ObjectKey &identity) {
    const auto &[kind, key, parent] = identity;
    (void)kind;
    return sizeof(ObjectKey) + sizeof(CatalogObjectDefinition) +
        2 * (key.database.size() + key.schema.size() + key.name.size() + parent.size());
  }
  void forgetCouchbaseIndexes(std::string_view bucket, std::string_view scope, std::string_view collection) {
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
  std::map<std::string, SqlType, std::less<>> ydbParameters;
  bool ydbDeclarationsOpen = true;
  using SqlAnywhereVariableKey = std::pair<bool, Key>;
  std::map<SqlAnywhereVariableKey, std::optional<ExternalSymbol>> sqlAnywhereVariables;
  std::shared_ptr<const LocalBindingScope> sqlAnywhereVariableScope;
  std::uint32_t sqlAnywhereVariableId = 0;
  std::optional<SqlExtension> h2Mode;
  std::optional<bool> sqlAnywhereQuotedIdentifier, sqlAnywhereLimitKeyword, sqlAnywhereLimitNonKeyword;
  // Only native MySQL scripts declaring or dropping TEMPORARY TABLE
  // need two namespaces. A USE changes the database, not the session.
  bool mysqlTemporaryLayers = false;
  bool layeredRelation(const Key &key) const {
    return mysqlTemporaryLayers || dialect == Dialect::SqlAnywhere ||
           (dialect == Dialect::Derby && key.schema == "SESSION");
  }
  Key visibleOwner(Key identity) const {
    if (mysqlTemporaryLayers) {
      const auto *local = scopedRelation(identity, true);
      identity.localTemporary = local && local->state == State::Present;
    }
    return identity;
  }
  const DeclaredRelation *scopedRelation(Key identity, bool local) const;
  const CatalogSnapshot *unscopedBaseCatalog() const;
  SqlAnywhereVariableKey sqlAnywhereVariableKey(bool database, const NameResolutionContext &,
                                                const std::vector<std::string> &) const;
  std::optional<Diagnostic> observeSqlAnywhereVariable(const ModelProgram &, const ModelStatement &,
                                                       const ScriptContext &);
  void rebuildSqlAnywhereScope();
  struct IoTDbMeasurement {
    ColumnDefinition column;
    std::optional<std::string> alias;
  };
  std::map<std::vector<std::string>, std::vector<IoTDbMeasurement>> iotDbDevices;
  bool iotDbCatalogInherited = true;
  // Keep DROP in the script overlay so a deleted routine cannot reappear
  // through the immutable catalog. An unmodeled rollback clears the overlay.
  struct RoutineEntry : RoutineDefinition {
    bool dropped = false;
    bool replaceFunction = false;
  };
  std::vector<RoutineEntry> routines;
  std::optional<Diagnostic> recordRoutine(RoutineDefinition definition, bool dropped, SourceRange origin,
                                          bool replaceFunction = false) {
    auto charge = sizeof(RoutineEntry) + definition.database.size() + definition.schema.size() + definition.name.size();
    if (definition.parameters)
      for (const auto &formal : *definition.parameters)
        charge += sizeof(formal) + formal.name.size() + formal.typeName.size();
    if (definition.tableResult)
      for (const auto &column : definition.tableResult->columns)
        charge += sizeof(column) + column.name.size();
    if (routines.size() >= 1024 || charge > 8 * 1024 * 1024 - bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, origin, "script routine declaration budget exceeded"};
    bytes += charge;
    routines.push_back({std::move(definition), dropped, replaceFunction});
    return {};
  }
  struct Package {
    std::vector<RoutineDefinition> routines;
    std::vector<PackageVariableDefinition> variables;
    std::vector<PackageTypeDefinition> types;
  };
  using Packages = std::map<Key, Package>;
  Packages packages;
  UndoLog<Packages> packageUndo;
  std::set<std::pair<Key, OracleRoutineObject>> staleOracleSignatures;
  Objects objects;
  PgSchemaOrigins pgSchemaOrigins;
  PgRoutineSchemas pgRoutineSchemas;
  PgForeignImports pgForeignImports;
  DuckDbMacros duckDbMacros;
  bool inheritedMySqlAccounts = true;
  UndoLog<Relations> relationUndo;
  UndoLog<Objects> objectUndo;
  UndoLog<PgSchemaOrigins> pgSchemaUndo;
  UndoLog<PgRoutineSchemas> pgRoutineSchemaUndo;
  UndoLog<PgForeignImports> pgForeignImportUndo;
  UndoLog<DuckDbMacros> duckDbMacroUndo;
  struct PgPathState {
    std::shared_ptr<const std::vector<PgSearchPathEntry>> entries;
    bool unknown = false;
  };
  PgPathState pgSessionPath, pgEffectivePath;
  // Replay only scopes touched by this script. A system change must
  // preserve an existing session override; RESET SESSION clears it.
  struct DrillQuoteOverrides {
    std::optional<DrillQuotingChange> system, session;
  };
  std::optional<DrillQuoteOverrides> drillQuotingState;
  LocalNamePolicy pgDefaultRoutinePolicy = LocalNamePolicy::ErrorOnConflict;
  LocalNamePolicy pgSessionRoutinePolicy = LocalNamePolicy::ErrorOnConflict;
  LocalNamePolicy pgEffectiveRoutinePolicy = LocalNamePolicy::ErrorOnConflict;
  std::optional<bool> polarSessionSkipPartitionValidation, polarEffectiveSkipPartitionValidation;
  IvorySqlMode ivoryDefaultMode = IvorySqlMode::PostgreSQL;
  IvorySqlMode ivorySessionMode = IvorySqlMode::PostgreSQL;
  IvorySqlMode ivoryEffectiveMode = IvorySqlMode::PostgreSQL;
  std::optional<EdbCompatibility> edbDefaults, edbSession, edbEffective;
  std::optional<RedshiftSuperSettings> redshiftDefaults, redshiftSession, redshiftEffective;
  std::optional<bool> crateObjectKeyOverride;
  bool pgSessionPrincipalUnknown = false, pgEffectivePrincipalUnknown = false;
  struct Checkpoint {
    std::size_t relationEdits, objectEdits, pgSchemaEdits, pgRoutineSchemaEdits, pgForeignImportEdits, duckDbMacroEdits, packageEdits;
    std::size_t routines, bytes, cursorGeneration;
    PgPathState pgSessionPath, pgEffectivePath;
    LocalNamePolicy pgSessionRoutinePolicy, pgEffectiveRoutinePolicy;
    std::optional<bool> polarSessionSkipPartitionValidation, polarEffectiveSkipPartitionValidation;
    IvorySqlMode ivorySessionMode, ivoryEffectiveMode;
    std::optional<EdbCompatibility> edbSession, edbEffective;
    std::optional<RedshiftSuperSettings> redshiftSession, redshiftEffective;
    bool pgSessionPrincipalUnknown, pgEffectivePrincipalUnknown, inherited;
  };
  struct Savepoint {
    std::string name;
    Checkpoint checkpoint;
  };
  std::optional<Checkpoint> transactionStart;
  struct AuroraDsqlWork {
    bool schemaChange = false;
    bool write = false;
    bool readOnly = false;
    bool rejected = false;
  } auroraDsqlWork;

  std::vector<Savepoint> savepoints;
  enum class OracleTransaction { Current, Active, ReadOnly };
  OracleTransaction oracleTransaction = OracleTransaction::Current;
  std::optional<std::string> oracleSessionSchema;
  std::optional<std::string> trinoCatalog, trinoSchema;
  std::optional<std::string> olapCatalog;
  // Script-local refreshes weaken negative evidence from the original snapshot.
  // Empty table / schema slots denote database / catalog scope respectively.
  // The flag distinguishes invalidating columns from reloading just the inventory.
  std::map<Key, bool> olapRefreshes;
  std::size_t olapRefreshBytes = 0;
  bool olapRefreshOverflow = false;
  // Doris remembers the last explicitly selected database per catalog.
  // This auxiliary session cache has its own bounded lifetime and budget.
  struct DorisPolicyEntry {
    std::string name;
    bool certain = false; // Conditional definitions can supply hints without proving a type.
    std::optional<InspectionKind> kind; // Tombstone if explicitly dropped.
    std::unordered_set<std::string> dependencies;
    std::size_t bytes = 0;
  };
  std::map<std::string, DorisPolicyEntry> dorisPolicies;
  std::size_t dorisPolicyBytes = 0;
  std::map<std::string, std::string> dorisDatabases;
  std::size_t dorisDatabaseBytes = 0;
  std::optional<std::string> selectedSchema, drillPlugin, sqlServerDatabase;
  const std::string &currentSqlServerDatabase() const {
    return sqlServerDatabase ? *sqlServerDatabase : names.database;
  }
  std::shared_ptr<const VitessRoutingTarget> vitessTarget;
  bool vitessInTransaction = false;
  CloneableUniquePtr<VitessScriptVSchema> vitessVSchema;
  CloneableUniquePtr<Db2zScriptStorage> db2zStorage;
  Db2zScriptStorage &db2zCatalog() {
    if (!db2zStorage) db2zStorage = std::make_unique<Db2zScriptStorage>();
    return *db2zStorage;
  }
  std::optional<Diagnostic> observeDb2zStorage(const ModelStatement &);
  CloneableUniquePtr<MySqlNdbDiskCatalog> mysqlNdbDisk;
  const MySqlNdbDiskCatalog *visibleNdbDisk() const {
    for (auto *scope = this; scope; ) {
      if (scope->mysqlNdbDisk) return scope->mysqlNdbDisk.get();
      const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
      scope = parent ? parent->d.get() : nullptr;
    }
    return nullptr;
  }
  std::optional<bool> oracleGroupByPosition;
  struct OracleTablespace {
    OracleStorageKind kind;
    std::optional<bool> bigfile;
  };
  std::map<std::string, std::optional<OracleTablespace>> oracleTablespaces;
  std::optional<bool> sqlServerQuotedIdentifier, sqlServerAnsiNulls, synapseMultiColumnDistribution;
  std::optional<bool> babelfishPendingQuotedIdentifier;
  std::optional<BabelfishRowversionMode> babelfishRowversion, babelfishPendingRowversion;
  bool babelfishEstimatedPlan = false;
  bool startsWithSavepoint = false;
  struct PreparedHandle {
    bool allocated = true;
    std::optional<std::size_t> parameters;
    bool preservesHandles = false;
  };
  std::map<std::string, PreparedHandle> prepared;
  bool preparedNamespaceComplete = false;
  struct CursorHandle {
    std::size_t generation = 0;
    bool open = false, held = false;
    PgCursorScroll scroll = PgCursorScroll::Default;
  };
  std::map<std::string, CursorHandle> cursors;
  std::map<std::pair<bool,std::string>, std::string> sqlServerCursors;
  std::map<std::string, MySqlHandlerBinding> mysqlHandlers;
  std::map<std::string, std::string> mysqlUserVariables;
  std::set<std::string> postgresNotificationChannels; // Names referenced in the script, not active listeners.
  std::size_t cursorGeneration = 0;
  bool cursorNamespaceComplete = false;

  template<class Map>
  static void remember(Map &map, UndoLog<Map> &log, const typename Map::key_type &key) {
    const auto found = map.find(key);
    std::optional<typename Map::mapped_type> previous;
    if (found != map.end()) previous.emplace(std::move(found->second));
    log.emplace_back(key, std::move(previous));
  }
  template<class Map>
  static void rewind(Map &map, UndoLog<Map> &log, std::size_t position) {
    while (log.size() > position) {
      auto &entry = log.back();
      if (entry.second) map.insert_or_assign(std::move(entry.first), std::move(*entry.second));
      else map.erase(entry.first);
      log.pop_back();
    }
  }
  Checkpoint checkpoint() const {
    return {relationUndo.size(), objectUndo.size(), pgSchemaUndo.size(), pgRoutineSchemaUndo.size(),
            pgForeignImportUndo.size(), duckDbMacroUndo.size(), packageUndo.size(),
            routines.size(), bytes, cursorGeneration,
            pgSessionPath, pgEffectivePath, pgSessionRoutinePolicy, pgEffectiveRoutinePolicy,
            polarSessionSkipPartitionValidation, polarEffectiveSkipPartitionValidation,
            ivorySessionMode, ivoryEffectiveMode, edbSession, edbEffective, redshiftSession, redshiftEffective,
            pgSessionPrincipalUnknown, pgEffectivePrincipalUnknown, inherited};
  }
  void begin(bool fromSavepoint = false) {
    if (!transactionStart) {
      transactionStart = checkpoint();
      startsWithSavepoint = fromSavepoint;
    }
  }
  void rewind(Checkpoint state, bool typeDdlRollbackUnknown = false) {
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
  void finish() {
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
  void clearDeclarations(bool keepMySqlSession = false) {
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
  std::string canonical(std::string s) const {
    return insensitive ? fold(std::move(s)) : s;
  }
  Key key(const NameResolutionContext &ctx,
          const std::vector<std::string> &name) const {
    Key out{ctx.database, ctx.schema,
            name.empty() ? std::string{} : name.back()};
    if (name.size() == 3) {
      out.database = name[0];
      out.schema = name[1];
    } else if (name.size() == 2) {
      if ((mysql(dialect) && !ctx.separateMySqlSchema) ||
          dialect == Dialect::Pinot || dialect == Dialect::CnosDb)
        out.database = name[0];
      else
        out.schema = name[0];
    }
    if (mysql(dialect) && !ctx.separateMySqlSchema && !(ctx.olapCatalogs && name.size() == 3))
      out.schema = out.database;
    if (dialect == Dialect::H2 && out.schema.empty()) out.schema = "PUBLIC";
    if (dialect == Dialect::Derby && out.schema.empty() && !ctx.derbySchemaUnknown) out.schema = "APP";
    if (dialect == Dialect::Pinot) out.schema.clear();
    out.database = canonical(out.database);
    out.schema = canonical(out.schema);
    out.name = canonical(out.name);
    return out;
  }
  Key olapRefreshKey(const NameResolutionContext &ctx, const std::vector<std::string> &parts) const {
    auto scope = key(ctx, parts);
    // A legacy (db, db) snapshot doesn't identify a catalog. Keep this
    // distinct from an explicit catalog with the same spelling as the db.
    if (!ctx.separateMySqlSchema && parts.size() < 3) scope.database.clear();
    return scope;
  }
  enum class OlapEvidence { Tables, Columns, Routines };
  bool olapRefreshed(const NameResolutionContext &ctx, const std::vector<std::string> &parts,
                     OlapEvidence evidence) const {
    if (!ctx.olapCatalogs) return false;
    if (olapRefreshOverflow) return true;
    if (olapRefreshes.empty()) return false;
    auto scope = olapRefreshKey(ctx, parts);
    const auto matches = [&] {
      const auto it = olapRefreshes.find(scope);
      return it != olapRefreshes.end() && (evidence != OlapEvidence::Columns || it->second);
    };
    // REFRESH TABLE x must not affect a routine which is also named x.
    if (evidence != OlapEvidence::Routines && matches()) return true;
    scope.name.clear();
    if (matches()) return true;
    scope.schema.clear();
    return !scope.database.empty() && matches();
  }
  Key relationKey(const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
    auto identity = key(ctx, name);
    // One physical entry for #t, dbo.#t, tempdb..#t and tempdb.dbo.#t.
    // Do not borrow a script table for another database or a custom schema.
    if (dialect == Dialect::SQLServer && !identity.name.empty() && identity.name.front() == '#') {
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
  Key packageKey(const std::string &database, const std::string &owner, const std::string &name) const {
    return key({database, owner, dialect}, {name});
  }
  static Key duckDbMacroKey(const NameResolutionContext &, const std::vector<std::string> &, bool temporary = false);
  static std::vector<Key> duckDbMacroKeys(const NameResolutionContext &, const std::vector<std::string> &);
  std::shared_ptr<const RoutineDefinition> exactDuckDbMacro(const DuckDbMacroKey &) const;
  std::optional<Diagnostic> observeDuckDbMacro(const ModelProgram &, const ModelStatement &);
  bool oracleSignatureStale(const std::string &database, const std::string &schema,
                           const std::string &package, const std::string &name, bool procedure) const {
    if (staleOracleSignatures.empty()) return false;
    const auto object = !package.empty() ? OracleRoutineObject::Package :
        procedure ? OracleRoutineObject::Procedure : OracleRoutineObject::Function;
    return staleOracleSignatures.count({packageKey(database, schema, package.empty() ? name : package), object});
  }
  bool objectNameScopedToTable(CatalogObjectKind kind) const {
    return kind == CatalogObjectKind::Statistic ||
        (kind == CatalogObjectKind::Index &&
         (mysql(dialect) || dialect == Dialect::SQLServer || dialect == Dialect::CouchbaseSql || cockroachIndexes));
  }
  ObjectKey objectKey(CatalogObjectKind kind, const NameResolutionContext &ctx,
                      const std::vector<std::string> &name, const std::string &parent) const {
    // PostgreSQL roles and databases are cluster-wide and quoted names retain case.
    if (kind == CatalogObjectKind::Role || kind == CatalogObjectKind::TableGroup ||
        kind == CatalogObjectKind::Tablespace ||
        (dialect == Dialect::PostgreSQL && kind == CatalogObjectKind::Database))
      return {kind, {{}, {}, name.empty() ? std::string{} : name.back()}, {}};
    if (dialect == Dialect::CnosDb && kind == CatalogObjectKind::Database)
      return {kind, {{}, ctx.schema, name.empty() ? std::string{} : canonical(name.back())}, {}};
    if (kind == CatalogObjectKind::MySqlAccount)
      return {kind, {{}, fold(ctx.schema), name.empty() ? std::string{} : name.back()}, {}};
    auto object = key(ctx, name);
    if (kind == CatalogObjectKind::Schema || kind == CatalogObjectKind::Publication ||
        kind == CatalogObjectKind::Subscription || kind == CatalogObjectKind::ForeignDataWrapper ||
        kind == CatalogObjectKind::ForeignServer || kind == CatalogObjectKind::EventTrigger ||
        kind == CatalogObjectKind::PartitionFunction || kind == CatalogObjectKind::PartitionScheme) object.schema.clear();
    if (kind == CatalogObjectKind::Index && mysql(dialect)) {
      object.name = fold(std::move(object.name));
      if (mysqlTemporaryLayers && !parent.empty())
        object.localTemporary = visibleOwner(key(ctx, {parent})).localTemporary;
    }
    return {kind, std::move(object), objectNameScopedToTable(kind) ? canonical(parent) : std::string{}};
  }
  State h2SchemaState(const Key &object) const {
    if (dialect != Dialect::H2) return State::Unknown;
    const auto state = objects.find({CatalogObjectKind::Schema, {object.database, {}, object.schema}, {}});
    if (state == objects.end()) return State::Unknown;
    return state->second ? State::Present : State::Absent;
  }
  bool baseCurrent() const { return inherited && !pgEffectivePrincipalUnknown && base && base->current(); }
  bool inheritsRelationObjects(const Key &owner) const {
    const auto declaration = relations.find(owner);
    if (declaration != relations.end() &&
        (declaration->second.state != State::Present || !declaration->second.retainsCatalogObjects))
      return false;
    return h2SchemaState(owner) == State::Unknown && !cqlShadowsBase(owner.schema) &&
           !couchbaseShadowsBase(owner);
  }
  bool baseMySqlAccountsCurrent() const { return inheritedMySqlAccounts && base && base->current(); }
  void forgetMySqlAccounts() {
    for (auto it = objects.begin(); it != objects.end();) {
      if (std::get<0>(it->first) == CatalogObjectKind::MySqlAccount) it = objects.erase(it);
      else ++it;
    }
    inheritedMySqlAccounts = false;
  }
  std::optional<Diagnostic> observeMySqlAccounts(const MySqlAccountManagement &, SourceRange);
  std::optional<Diagnostic> observeMySqlTablespace(const ModelStatement &);
  State mySqlAccountState(const ObjectKey &) const;
  using RelationChange = std::pair<Key, DeclaredRelation>;
  static std::size_t relationCharge(const Key &key, const DeclaredRelation &relation) {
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
  std::optional<Diagnostic> put(Key key, DeclaredRelation relation, SourceRange origin,
                                std::size_t objectBytes = 0, std::optional<RelationChange> related = {}) {
    const auto charge = relationCharge(key, relation) +
        (related ? relationCharge(related->first, related->second) : 0);
    const auto extra = related && !relations.count(related->first) ? 1u : 0u;
    if (relations.size() + extra >= 1024 || relation.table.columns.size() > 8192 ||
        (related && related->second.table.columns.size() > 8192) ||
        objectBytes > 8 * 1024 * 1024 - bytes || charge > 8 * 1024 * 1024 - bytes - objectBytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, origin,
                        "script declaration context exceeds object/column/byte budget"};
    const auto write = [&](Key identity, DeclaredRelation change) {
      if (transactionStart) remember(relations, relationUndo, identity);
      if (change.state == State::Present && change.table.db2iObject && change.table.db2iObject->systemName) {
        auto physical = identity;
        physical.name = canonical(change.table.db2iObject->systemName->name);
        db2iSystemRelations[std::move(physical)] = identity;
      }
      relations.insert_or_assign(std::move(identity), std::move(change));
    };
    bytes += charge + objectBytes;
    if (related) write(std::move(related->first), std::move(related->second));
    write(std::move(key), std::move(relation));
    return {};
  }
  void putObject(ObjectKey key, std::optional<CatalogObjectDefinition> object) {
    if (transactionStart) remember(objects, objectUndo, key);
    objects.insert_or_assign(std::move(key), std::move(object));
  }
  void updateMonetDbIndexParents(const Key &table, const std::string *destination = nullptr) {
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
  std::optional<Diagnostic> observePostgresNamespace(const ModelStatement &);
  std::optional<Diagnostic> observePostgresType(const ModelStatement &, const ScriptContext &);
  std::optional<Diagnostic> observePostgresForeignData(const ModelStatement &);
  bool droppedPostgresForeignServer(const NameResolutionContext &context, const std::string &name) const {
    const auto entry = objects.find(objectKey(CatalogObjectKind::ForeignServer, context, {name}, {}));
    return entry != objects.end() && !entry->second;
  }
  // A missing physical schema denotes a schema created or removed by the script.
  std::optional<std::string> postgresPhysicalSchema(const Key &key) const {
    if (pgSchemaOrigins.empty()) return key.schema;
    const auto found = pgSchemaOrigins.find({key.database, {}, key.schema});
    return found == pgSchemaOrigins.end() ? std::optional<std::string>{key.schema} : found->second;
  }
  std::map<std::string, std::string> postgresSchemaMoves(const std::string &database) const {
    std::map<std::string, std::string> result;
    for (const auto &[key, original] : pgSchemaOrigins)
      if (key.database == database && original && *original != key.name) result.emplace(*original, key.name);
    return result;
  }
  const std::string *postgresVisibleSchema(const std::map<std::string, std::string> &moves,
      const std::string &database, const std::string &schema) const {
    if (const auto moved = moves.find(schema); moved != moves.end()) return &moved->second;
    if (const auto modified = pgSchemaOrigins.find({database, {}, schema});
        modified != pgSchemaOrigins.end() && modified->second != schema) return nullptr;
    return &schema;
  }
  std::optional<std::vector<std::string>> postgresPhysicalName(const Key &key, const std::vector<std::string> &name) const {
    const auto physical = postgresPhysicalSchema(key);
    if (!physical) return {};
    if (*physical == key.schema || name.empty()) return name;
    auto result = name;
    if (result.size() == 1) result.insert(result.begin(), *physical);
    else result[result.size() - 2] = *physical;
    return result;
  }
  std::optional<std::string_view> postgresRoutineSchema(std::size_t index) const {
    const auto moved = pgRoutineSchemas.find(index);
    if (moved == pgRoutineSchemas.end()) return routines[index].schema;
    if (moved->second) return *moved->second;
    return {};
  }
  // Keep replacement history in the append-only declaration log. Rollback
  // truncates that log, and schema moves change the effective owner. Derive
  // this short-lived index from the current state so neither needs a second
  // undo log. Its views point into script entries and pgRoutineSchemas.
  struct PgReplacements {
    using OwnerName = std::tuple<std::string_view, std::string_view, std::string_view>;
    std::map<OwnerName, std::map<PostgresRoutineInputs, std::size_t>> entries;
    std::size_t count = 0;

    bool hides(const RoutineDefinition &candidate, std::string_view schema,
               std::size_t declaration = 0) const {
      if (entries.empty() || candidate.procedure || !candidate.packageName.empty() ||
          candidate.kind == RoutineKind::Aggregate || candidate.kind == RoutineKind::Window) return false;
      const auto owner = entries.find({candidate.database, schema, candidate.name});
      if (owner == entries.end()) return false;
      const auto inputs = postgresRoutineInputs(candidate);
      if (!inputs) return false;
      const auto replacement = owner->second.find(*inputs);
      return replacement != owner->second.end() && declaration < replacement->second;
    }
  };

  PgReplacements postgresReplacements(bool procedure, const Key *target = nullptr) const {
    PgReplacements result;
    if (dialect != Dialect::PostgreSQL || procedure) return result;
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
  std::optional<Diagnostic> observePostgresPublication(const ModelPgPublication &, const NameResolutionContext &);
  ObjectKey spannerStreamKey(const NameResolutionContext &, const std::vector<std::string> &) const;
  const std::optional<CatalogObjectDefinition> *spannerStreamEntry(const ObjectKey &) const;
  std::optional<Diagnostic> observeSpannerChangeStream(const ModelSpannerStream &, const NameResolutionContext &);
  std::optional<Diagnostic> spannerStreamDependency(const ModelStatement &) const;
  std::optional<Diagnostic> observePostgresSubscription(const ModelPgSubscription &, const NameResolutionContext &);
  std::optional<Diagnostic> observePostgresRole(const ModelPgRole &role) {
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
  // A nearer ordinary index, DROP or replacement table shadows older
  // dependencies. An incomplete catalog cannot prove a column is unused.
  std::map<std::string, FunctionalColumns> functionalIndexes(const Key &owner) const {
    std::map<std::string, FunctionalColumns> result;
    if (dialect != Dialect::MySQL) return result;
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

  std::optional<Diagnostic> checkFunctionalColumnDrop(const ModelDdl &ddl, const Key &owner) const {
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

  struct IndexEdits {
    Objects changes;
    std::size_t bytes = 0;
  };
  std::optional<Diagnostic> stageIndexEdits(const ScriptContext &catalog, const ModelStatement &q,
                                           const TableDefinition &table, bool keepCurrentNames,
                                           IndexEdits &edits) {
    constexpr auto kind = CatalogObjectKind::Index;
    const auto &ddl = *q.ddl;
    const auto relation = relationNamespace(q.context, dialect, table.database, table.schema);
    auto owner = key(relation, {table.name});
    // CREATE stages its indexes before the relation becomes visible.
    owner.localTemporary = mysqlTemporaryLayers && table.sessionTemporary;
    const auto indexId = [&](const std::string &index) {
      auto id = objectKey(kind, relation, {index}, table.name);
      std::get<1>(id).localTemporary = owner.localTemporary;
      return id;
    };
    const auto makeIndex = [&](const std::string &index, std::vector<std::string> fields) {
      return CatalogObjectDefinition{kind, table.database, table.schema, index, table.name,
                                     "script declaration", std::move(fields)};
    };
    const auto stageDefinition = [&](const BasicTableIndex<std::string> &index, bool guard) {
      if (!index.name) return;
      std::vector<std::string> fields;
      if (!guard && !index.mysqlSpecialIndex) {
        for (const auto &key : index.keys) {
          const auto &expr = q.expressions.at(key.expression);
          if (key.mysqlExpressionKey || expr.kind != ExprKind::Name || expr.name.size() != 1) {
            fields.clear();
            break;
          }
          fields.push_back(expr.name.front());
        }
      }
      auto entry = makeIndex(*index.name, std::move(fields));
      if (dialect == Dialect::MySQL && !guard)
        entry.mysqlFunctionalColumns = mysqlFunctionalColumns(q, index.keys);
      edits.changes.insert_or_assign(indexId(*index.name), std::move(entry));
    };
    if (!keepCurrentNames) {
      for (const auto &[object, value] : objects) {
        const auto &[objectKind, index, parent] = object;
        if (value && objectKind == kind && parent == owner.name &&
            index.localTemporary == owner.localTemporary && index.database == owner.database && index.schema == owner.schema)
          edits.changes.emplace(object, std::nullopt);
      }
    }
    if (q.kind == StatementKind::Create) {
      if (ddl.object == ObjectKind::MaterializedView && ddl.olap && ddl.olap->view)
        for (const auto &index : ddl.olap->view->indexes)
          edits.changes.insert_or_assign(indexId(index.name), makeIndex(index.name, {index.column}));
      for (const auto &index : ddl.tableIndexes) stageDefinition(index, false);
    } else {
      std::map<std::string, unsigned> uses;
      for (const auto &action : ddl.actions) {
        if (!mysqlIndexAlteration(action.kind) || action.kind == AlterKind::SetIndexVisibility) continue;
        if (action.name) ++uses[fold(*action.name)];
        if (action.newName) ++uses[fold(*action.newName)];
        if (action.index && action.index->name) ++uses[fold(*action.index->name)];
      }
      // A late referenced index must not disappear behind unrelated names.
      // Preserve the original spelling for key and functional-column lookup.
      std::map<std::string, std::string> names;
      if (!uses.empty() && std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &a) {
            return a.kind == AlterKind::RenameIndex || (a.index && a.ifNotExists);
          })) {
        const auto referenced = [&](const std::string &index) { return uses.count(fold(index)) != 0; };
        for (const auto &index : catalog.matchingTableObjects(q.context, ddl.name, kind, uses.size(), referenced))
          names.emplace(fold(index), index);
      }
      const auto dependencies = !names.empty() && dialect == Dialect::MySQL
          ? functionalIndexes(owner) : std::map<std::string, FunctionalColumns>{};
      const auto ambiguous = [&](const std::string &name) { return uses.at(fold(name)) > 1; };
      for (const auto &action : ddl.actions) {
        if (action.kind == AlterKind::AddIndex && action.index && action.index->name) {
          const auto &name = *action.index->name;
          if (ambiguous(name)) {
            // Some engines validate conflicting clauses in separate phases.
            edits.changes.insert_or_assign(indexId(name), std::nullopt);
          } else if (!action.ifNotExists || !names.count(fold(name))) {
            stageDefinition(*action.index, action.ifNotExists);
          }
        } else if (action.kind == AlterKind::DropIndex && action.name) {
          edits.changes.insert_or_assign(indexId(*action.name), std::nullopt);
        } else if (action.kind == AlterKind::RenameIndex && action.name && action.newName) {
          const auto existing = names.find(fold(*action.name));
          const bool known = existing != names.end();
          const bool exact = !ambiguous(*action.name) && !ambiguous(*action.newName);
          if (known || !action.ifExists)
            edits.changes.insert_or_assign(indexId(*action.name), std::nullopt);
          if (exact && known && keepCurrentNames) {
            auto renamed = makeIndex(*action.newName, catalog.tableIndexKeys(q.context, ddl.name, existing->second));
            const auto prior = dependencies.find(existing->first);
            if (prior != dependencies.end()) renamed.mysqlFunctionalColumns = prior->second;
            edits.changes.insert_or_assign(indexId(*action.newName), std::move(renamed));
          } else if (!exact)
            edits.changes.insert_or_assign(indexId(*action.newName), std::nullopt);
        }
      }
    }
    return budgetIndexEdits(q, edits);
  }
  std::optional<Diagnostic> stageViewIndexMove(const ModelStatement &q, const Key &from,
                                               const Key &to, const std::string &newName,
                                               bool swap, IndexEdits &edits) const {
    // Read from the original overlay on both passes so identical index
    // names on the two views cannot overwrite each other during SWAP.
    const auto relevant = [&](const ObjectKey &object) {
      const auto &[kind, index, owner] = object;
      return kind == CatalogObjectKind::Index && index.database == from.database &&
          index.schema == from.schema && (owner == from.name || owner == to.name);
    };
    for (const auto &[object, value] : objects)
      if (value && relevant(object)) edits.changes.emplace(object, std::nullopt);
    std::size_t remaining = 8 * 1024 * 1024 - bytes;
    for (const auto &[object, value] : objects) {
      if (!value || !relevant(object)) continue;
      const auto &[kind, index, owner] = object;
      const bool forward = owner == from.name;
      if (!forward && !swap) continue;
      const auto &parent = forward ? newName : q.ddl->name.back();
      if (parent.size() > remaining)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "view index names exceed script budget"};
      remaining -= parent.size();
      auto moved = *value;
      moved.parent = parent;
      edits.changes.insert_or_assign(ObjectKey{kind, index, forward ? to.name : from.name}, std::move(moved));
    }
    return budgetIndexEdits(q, edits);
  }
  static std::size_t indexCharge(const ObjectKey &object, const std::optional<CatalogObjectDefinition> &value) {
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
  std::optional<Diagnostic> budgetIndexEdits(const ModelStatement &q, IndexEdits &edits) const {
    std::size_t newEntries = 0;
    for (const auto &[object, value] : edits.changes) {
      newEntries += !objects.count(object);
      edits.bytes += indexCharge(object, value);
    }
    if (objects.size() + newEntries > 1024 || edits.bytes > 8 * 1024 * 1024 - bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script index context exceeds object or byte budget"};
    return {};
  }
  void commitIndexEdits(IndexEdits edits) {
    for (auto entry = edits.changes.begin(); entry != edits.changes.end();) {
      auto object = edits.changes.extract(entry++);
      putObject(std::move(object.key()), std::move(object.mapped()));
    }
  }
  TableDefinition output(const ModelProgram &program, QueryId id) const {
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
        if (program.sourceDialect == Dialect::MySQL && e.kind == ExprKind::Name &&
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
};

} // namespace quesail::sql::compiler
