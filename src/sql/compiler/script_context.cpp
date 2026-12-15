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
namespace {
bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
std::string fold(std::string s) {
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
std::optional<Diagnostic> appendMySqlSelectColumns(TableDefinition &result, TableDefinition &source,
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
bool canInferAlterColumns(const ModelDdl &ddl, DialectProfile profile) {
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

bool informixCatalogVisible(const NameResolutionContext &context) {
  return context.informixDatabaseScope != InformixDatabaseScope::Remote &&
         context.informixDatabaseScope != InformixDatabaseScope::Closed;
}
// An index inherits its resolved table's namespace, including when the
// statement named an external catalog before any USE or SWITCH command.
NameResolutionContext relationNamespace(const NameResolutionContext &scope, Dialect dialect,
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
std::size_t functionalColumnBytes(const FunctionalColumns &inputs) {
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
} // namespace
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
  std::unique_ptr<VitessScriptVSchema> vitessVSchema;
  std::unique_ptr<Db2zScriptStorage> db2zStorage;
  Db2zScriptStorage &db2zCatalog() {
    if (!db2zStorage) db2zStorage = std::make_unique<Db2zScriptStorage>();
    return *db2zStorage;
  }
  std::optional<Diagnostic> observeDb2zStorage(const ModelStatement &);
  std::unique_ptr<MySqlNdbDiskCatalog> mysqlNdbDisk;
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
            e.coalescedBindings.empty()) {
          const auto &source = q.tables[e.binding->table].definition;
          if (source && e.binding->column < source->columns.size())
            out.columns.back().mysqlGenerated = source->columns[e.binding->column].mysqlGenerated;
        }
      }
    }
    return out;
  }
};

Key ScriptContext::Impl::spannerViewKey(Key identity) const {
  if (dialect == Dialect::GoogleSql) {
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
    return dialect == Dialect::GoogleSql ? asciiUpper(a) == asciiUpper(b) : a == b;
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
  if (dialect == Dialect::GoogleSql) {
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
  const auto columnKey = [&](const std::string &name) { return dialect == Dialect::GoogleSql ? asciiUpper(name) : name; };
  const auto tableKey = [&](const auto &name) {
    auto identity = key(query.context, name);
    if (dialect == Dialect::PostgreSQL && identity.schema.empty()) identity.schema = "public";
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
ScriptContext::ScriptContext(Dialect dialect, const CatalogSnapshot *base,
                             NameResolutionContext names)
    : d(std::make_unique<Impl>()) {
  d->dialect = dialect;
  d->base = base;
  d->names = std::move(names);
  d->names.dialect = dialect;
  if (dialect == Dialect::MySQL)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->mysqlTemporaryLayers = parent->d->mysqlTemporaryLayers;
  if (dialect == Dialect::SqlAnywhere) {
    for (const auto &symbol : d->names.localSymbols())
      d->sqlAnywhereVariableId = std::max(d->sqlAnywhereVariableId, symbol.symbol);
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect) {
      d->sqlAnywhereVariables = parent->d->sqlAnywhereVariables;
      d->sqlAnywhereVariableId = std::max(d->sqlAnywhereVariableId, parent->d->sqlAnywhereVariableId);
      d->sqlAnywhereQuotedIdentifier = parent->d->sqlAnywhereQuotedIdentifier;
      d->sqlAnywhereLimitKeyword = parent->d->sqlAnywhereLimitKeyword;
      d->sqlAnywhereLimitNonKeyword = parent->d->sqlAnywhereLimitNonKeyword;
    }
  }
  if (d->names.separateMySqlSchema || d->names.olapCatalogs || dialect == Dialect::Cassandra)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect) {
      d->selectedSchema = parent->d->selectedSchema;
      if (d->names.olapCatalogs) d->olapCatalog = parent->d->olapCatalog;
    }
  if (dialect == Dialect::Drill)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base); parent && parent->d->dialect == dialect)
      d->drillQuotingState = parent->d->drillQuotingState;
  if (dialect == Dialect::SQLServer)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base)) {
      d->synapseMultiColumnDistribution = parent->d->synapseMultiColumnDistribution;
      d->babelfishEstimatedPlan = parent->d->babelfishEstimatedPlan;
    }
  if (dialect == Dialect::TiDB)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->names.tiDbReadContext = parent->namesAtStatement({}).tiDbReadContext;
  if (dialect == Dialect::Db2)
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base))
      d->names = parent->namesAtStatement(std::move(d->names));
  if (dialect == Dialect::PostgreSQL) {
    d->pgDefaultRoutinePolicy = d->names.postgresRoutineNamePolicy;
    d->ivoryDefaultMode = d->names.ivorySqlMode;
    d->edbDefaults = d->names.edbCompatibility;
    d->redshiftDefaults = d->names.redshiftSuperSettings;
    if (const auto *parent = dynamic_cast<const ScriptContext *>(base)) {
      d->names.cockroachTransactionTimestamp = parent->namesAtStatement({}).cockroachTransactionTimestamp;
      d->names.crateErrorOnUnknownObjectKey = parent->d->names.crateErrorOnUnknownObjectKey;
      d->crateObjectKeyOverride = parent->d->crateObjectKeyOverride;
      d->pgDefaultRoutinePolicy = parent->d->pgDefaultRoutinePolicy;
      d->names.postgresRoutineNamePolicy = parent->d->pgEffectiveRoutinePolicy;
      d->names.polarSkipPartitionValidation = parent->d->polarEffectiveSkipPartitionValidation;
      d->ivoryDefaultMode = parent->d->ivoryDefaultMode;
      d->names.ivorySqlMode = parent->d->ivoryEffectiveMode;
      if (parent->d->redshiftEffective) {
        d->redshiftDefaults = parent->d->redshiftDefaults;
        d->names.redshiftSuperSettings = parent->d->redshiftEffective;
      }
      if (d->names.edbCompatibility && parent->d->edbEffective) {
        d->edbDefaults = parent->d->edbDefaults;
        d->names.edbCompatibility = parent->d->edbEffective;
      }
    }
    d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy = d->names.postgresRoutineNamePolicy;
    d->polarSessionSkipPartitionValidation = d->polarEffectiveSkipPartitionValidation = d->names.polarSkipPartitionValidation;
    d->pgSessionPath = d->pgEffectivePath = {d->names.postgresSearchPath, d->names.postgresSearchPathUnknown};
    d->ivorySessionMode = d->ivoryEffectiveMode = d->names.ivorySqlMode;
    d->edbSession = d->edbEffective = d->names.edbCompatibility;
    d->redshiftSession = d->redshiftEffective = d->names.redshiftSuperSettings;
  }
  d->names.sqlServerTablesComplete = dialect == Dialect::SQLServer;
  d->insensitive = dialect != Dialect::CouchbaseSql &&
      dialect != Dialect::Cassandra && dialect != Dialect::Druid && dialect != Dialect::Pinot &&
      dialect != Dialect::KsqlDb && dialect != Dialect::Netezza &&
      (dialect == Dialect::SQLite || caseInsensitiveIdentifiers(dialect) ||
       (base ? base->relationNameEquals("A", "a") : dialect == Dialect::SQLServer));
  if (!base && dialect == Dialect::SQLServer && d->names.sqlServerQueryCaseSensitive)
    d->insensitive = !*d->names.sqlServerQueryCaseSensitive;
  if (d->names.fabricWarehouseCaseSensitive) d->insensitive = !*d->names.fabricWarehouseCaseSensitive;
  if (dialect == Dialect::SqlAnywhere && !d->sqlAnywhereVariables.empty()) d->rebuildSqlAnywhereScope();
}
ScriptContext::~ScriptContext() = default;
void ScriptContext::endPinotRequest() { d->names.pinotRequestOptions.reset(); }
void ScriptContext::invalidate() {
  d->clearDeclarations();
  d->prepared.clear();
  d->preparedNamespaceComplete = false;
  d->cursors.clear();
  d->cursorGeneration = 0;
  d->cursorNamespaceComplete = false;
  d->sqlServerCursors.clear();
  d->mysqlHandlers.clear();
  d->mysqlUserVariables.clear();
  d->names.sqlServerTablesComplete = false;
  d->names.sqlServerScalars.reset();
  d->names.sqlServerScalarsComplete = false;
  d->oracleTransaction = Impl::OracleTransaction::Current;
  d->oracleSessionSchema.reset();
  d->trinoCatalog.reset();
  d->trinoSchema.reset();
  d->olapCatalog.reset();
  d->olapRefreshes.clear();
  d->olapRefreshBytes = 0;
  d->olapRefreshOverflow = false;
  d->dorisPolicies.clear();
  d->dorisPolicyBytes = 0;
  d->dorisDatabases.clear();
  d->dorisDatabaseBytes = 0;
  d->selectedSchema.reset();
  d->sqlServerDatabase.reset();
  d->names.informixDatabaseScope = InformixDatabaseScope::Inherited;
  d->vitessTarget.reset();
  d->vitessInTransaction = false;
  d->vitessVSchema.reset();
  d->drillPlugin.reset();
  d->drillQuotingState.reset();
  d->names.pinotRequestOptions.reset();
  d->pinotTables.clear();
  d->synapseMultiColumnDistribution.reset();
  d->names.trinoRoutinePath.reset();
  d->names.damengIdentityInsert.reset();
  d->names.firebirdDecFloat = {};
  d->names.firebirdTimeZone.reset();
  d->crateObjectKeyOverride.reset();
  d->polarSessionSkipPartitionValidation.reset();
  d->polarEffectiveSkipPartitionValidation.reset();
  d->oracleGroupByPosition.reset();
  d->oracleTablespaces.clear();
  d->names.tiDbReadContext = TiDbReadContext::Current;
  d->names.cockroachTransactionTimestamp.reset();
  if (d->dialect == Dialect::PostgreSQL && (d->pgSessionPath.entries || d->pgSessionPath.unknown))
    d->pgSessionPath = d->pgEffectivePath = {{}, true};
  if (d->dialect == Dialect::Db2) {
    d->names.schema.clear();
    d->names.db2iLibraryLookup = false;
    d->names.db2SchemaUnknown = true;
    d->names.db2SessionIsolation.reset();
    d->names.db2LockTimeoutSeconds.reset();
    d->names.db2RoutinePath.reset();
  }
}
std::vector<std::string> ScriptContext::mysqlUserVariables(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> variables;
  for (const auto &entry : d->mysqlUserVariables) {
    if (variables.size() >= limit) break;
    if (!accept || accept(entry.second)) variables.push_back(entry.second);
  }
  return variables;
}
std::vector<std::string> ScriptContext::sqlServerCursorNames(bool globalOnly, std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[key, cursor] : d->sqlServerCursors) {
    if (names.size() >= limit) break;
    if (globalOnly && !key.first) continue;
    if (!globalOnly && key.first && d->sqlServerCursors.count({false, key.second})) continue;
    if (!accept || accept(cursor)) names.push_back(cursor);
  }
  return names;
}
NameResolutionContext ScriptContext::namesAtStatement(NameResolutionContext result) const {
  if (d->oracleSessionSchema) result.schema = *d->oracleSessionSchema;
  if (d->sqlServerDatabase) result.database = *d->sqlServerDatabase;
  if (d->olapCatalog) {
    result.database = *d->olapCatalog;
    result.olapCatalogs = true;
    result.separateMySqlSchema = true;
  }
  if (d->selectedSchema) {
    result.schema = *d->selectedSchema;
    if (d->dialect == Dialect::MySQL && !result.separateMySqlSchema) result.database = *d->selectedSchema;
  }
  if (d->dialect == Dialect::Informix &&
      d->names.informixDatabaseScope != InformixDatabaseScope::Inherited) {
    result.database = d->names.database;
    result.informixDatabaseScope = d->names.informixDatabaseScope;
  }
  if (d->dialect == Dialect::Derby && d->selectedSchema)
    result.derbySchemaUnknown = d->selectedSchema->empty();
  if (d->vitessTarget) {
    result.vitessTarget = d->vitessTarget;
    result.database = result.schema = d->vitessTarget->keyspace;
  }
  if (d->drillPlugin) result.database = *d->drillPlugin;
  if (d->dialect == Dialect::Pinot) result.pinotRequestOptions = d->names.pinotRequestOptions;
  if (d->dialect == Dialect::SqlAnywhere) {
    result.localScope = d->sqlAnywhereVariableScope ? d->sqlAnywhereVariableScope : d->names.localScope;
    result.locals = result.localScope ? std::vector<ExternalSymbol>{} : d->names.locals;
    result.localPolicy = LocalNamePolicy::PreferColumns;
  }
  if (d->trinoCatalog) result.database = *d->trinoCatalog;
  if (d->trinoSchema) result.schema = *d->trinoSchema;
  if (d->dialect == Dialect::Trino) result.trinoRoutinePath = d->names.trinoRoutinePath;
  if (d->names.damengIdentityInsert) result.damengIdentityInsert = d->names.damengIdentityInsert;
  if (d->oracleGroupByPosition) result.oracleGroupByPositionEnabled = *d->oracleGroupByPosition;
  if (d->dialect == Dialect::TiDB) result.tiDbReadContext = d->names.tiDbReadContext;
  if (d->dialect == Dialect::PostgreSQL) {
    result.cockroachTransactionTimestamp = d->names.cockroachTransactionTimestamp;
    result.postgresRoutineNamePolicy = d->pgEffectiveRoutinePolicy;
    result.polarSkipPartitionValidation = d->polarEffectiveSkipPartitionValidation;
    result.ivorySqlMode = d->ivoryEffectiveMode;
    if (d->edbEffective) result.edbCompatibility = d->edbEffective;
    if (d->redshiftEffective) result.redshiftSuperSettings = d->redshiftEffective;
    result.crateErrorOnUnknownObjectKey = d->crateObjectKeyOverride ?
        d->crateObjectKeyOverride : d->names.crateErrorOnUnknownObjectKey;
    result.postgresSearchPath = d->pgEffectivePath.entries;
    result.postgresSearchPathUnknown = d->pgEffectivePath.unknown ||
        (d->pgEffectivePrincipalUnknown && !result.postgresSearchPath);
    if (result.postgresSearchPath || result.postgresSearchPathUnknown) {
      result.schema.clear();
      if (result.postgresSearchPath && !result.postgresSearchPathUnknown) {
        for (const auto &entry : *result.postgresSearchPath) {
          const auto &schema = entry.name;
          if (schema.empty()) continue;
          if (schema == "$user" || schema == "pg_temp") break;
          const auto declaration = d->objects.find(d->objectKey(CatalogObjectKind::Schema, result, {schema}, {}));
          if (declaration != d->objects.end() && !declaration->second) continue;
          // A creation target may be outside the completion list's first
          // page. Probe the exact spelling after checking script tombstones.
          // Keep the original lookahead for list-only catalog providers.
          if (declaration != d->objects.end() || schema == "pg_catalog" || schema == d->names.schema ||
              (d->baseCurrent() && !d->base->matchingObjects(result, CatalogObjectKind::Schema, 512,
                  [&](const auto &, const auto &, const auto &candidate, const auto &) {
                    return candidate == schema;
                  }).empty()))
            result.schema = schema;
          // An unverified first entry might exist and be the creation target.
          break;
        }
      }
    }
  }
  if (d->dialect == Dialect::Db2) {
    result.schema = d->names.schema;
    result.db2iLibraryLookup = d->names.db2iLibraryLookup;
    result.db2SchemaUnknown = d->names.db2SchemaUnknown;
    result.db2SessionIsolation = d->names.db2SessionIsolation;
    result.db2LockTimeoutSeconds = d->names.db2LockTimeoutSeconds;
    result.db2RoutinePath = d->names.db2RoutinePath;
  }
  if (d->dialect == Dialect::Firebird) {
    result.firebirdDecFloat = d->names.firebirdDecFloat;
    result.firebirdTimeZone = d->names.firebirdTimeZone;
  }
  if (d->dialect == Dialect::SQLServer) {
    result.sqlServerTables = d->names.sqlServerTables;
    result.sqlServerTablesComplete = d->names.sqlServerTablesComplete;
    result.sqlServerScalars = d->names.sqlServerScalars;
    result.sqlServerScalarsComplete = d->names.sqlServerScalarsComplete;
  }
  return result;
}
void ScriptContext::applyLanguageOptions(LanguageOptions &options) const {
  if (d->dialect == Dialect::Drill && d->drillQuotingState) {
    const auto &changes = *d->drillQuotingState;
    if (changes.system) options.drillQuotingState.apply(*changes.system);
    if (changes.session) options.drillQuotingState.apply(*changes.session);
  }
  if (d->h2Mode) options.extension = *d->h2Mode;
  if (d->sqlAnywhereQuotedIdentifier) options.sqlAnywhereQuotedIdentifier = *d->sqlAnywhereQuotedIdentifier;
  if (d->sqlAnywhereLimitKeyword) options.sqlAnywhereLimitKeyword = *d->sqlAnywhereLimitKeyword;
  if (d->sqlAnywhereLimitNonKeyword) options.sqlAnywhereLimitNonKeyword = *d->sqlAnywhereLimitNonKeyword;
  if (d->sqlServerQuotedIdentifier) {
    if (options.extension == SqlExtension::SapAse)
      options.sapAseQuotedIdentifier = d->sqlServerQuotedIdentifier;
    else
      options.sqlServerQuotedIdentifier = *d->sqlServerQuotedIdentifier;
  }
  if (options.extension == SqlExtension::Babelfish && d->babelfishRowversion)
    options.babelfishRowversion = *d->babelfishRowversion;
  if (d->synapseMultiColumnDistribution) options.synapseMultiColumnDistribution = *d->synapseMultiColumnDistribution;
  if (d->sqlServerAnsiNulls) {
    // The deprecated OFF mode still works in SQL Server 2022 (16.x).
    // A script setting alone cannot establish OFF on an unverified release.
    const bool offSupported = options.sqlServerMajor && *options.sqlServerMajor <= 16;
    options.sqlServerAnsiNulls = *d->sqlServerAnsiNulls || offSupported ? d->sqlServerAnsiNulls : std::nullopt;
  }
}
void ScriptContext::sqlServerBatchBoundary() {
  if (d->babelfishPendingQuotedIdentifier)
    d->sqlServerQuotedIdentifier = std::exchange(d->babelfishPendingQuotedIdentifier, std::nullopt);
  if (d->babelfishPendingRowversion)
    d->babelfishRowversion = std::exchange(d->babelfishPendingRowversion, std::nullopt);
  d->names.sqlServerTables.reset();
  d->names.sqlServerTablesComplete = true;
  d->names.sqlServerScalars.reset();
  d->names.sqlServerScalarsComplete = true;
  for (auto it = d->sqlServerCursors.begin(); it != d->sqlServerCursors.end();)
    if (!it->first.first) it = d->sqlServerCursors.erase(it);
    else ++it;
}
std::vector<std::string> ScriptContext::cursorNames(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[name, handle] : d->cursors) {
    if (names.size() >= limit) break;
    if (handle.open && (!accept || accept(name))) names.push_back(name);
  }
  return names;
}
std::vector<std::string> ScriptContext::postgresNotificationChannels(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &name : d->postgresNotificationChannels) {
    if (names.size() >= limit) break;
    if (!accept || accept(name)) names.push_back(name);
  }
  return names;
}
std::vector<std::string> ScriptContext::preparedNames(std::size_t limit, const NameFilter &accept) const {
  std::vector<std::string> names;
  for (const auto &[name, handle] : d->prepared) {
    if (names.size() >= limit) break;
    if (handle.allocated && (!accept || accept(name))) names.push_back(name);
  }
  return names;
}
std::optional<ScriptContext::MySqlHandlerBinding> ScriptContext::mysqlHandler(std::string_view alias) const {
  if (const auto found = d->mysqlHandlers.find(d->canonical(std::string(alias)));
      found != d->mysqlHandlers.end())
    return found->second;
  if (d->inherited)
    if (const auto *prior = dynamic_cast<const ScriptContext *>(d->base))
      return prior->mysqlHandler(alias);
  return {};
}
std::vector<ScriptContext::MySqlHandlerBinding> ScriptContext::mysqlHandlers(std::size_t limit, const NameFilter &accept) const {
  std::vector<MySqlHandlerBinding> active;
  for (const auto &[key, binding] : d->mysqlHandlers) {
    if (active.size() >= limit) break;
    if (binding.open && (!accept || accept(binding.alias))) active.push_back(binding);
  }
  // Match mysqlHandler(alias): a local CLOSE also shadows an outer OPEN.
  if (d->inherited && active.size() < limit) {
    if (const auto *prior = dynamic_cast<const ScriptContext *>(d->base)) {
      const auto visible = [&](const std::string &alias) {
        return !d->mysqlHandlers.count(d->canonical(alias)) && (!accept || accept(alias));
      };
      auto inherited = prior->mysqlHandlers(limit - active.size(), visible);
      active.insert(active.end(), std::make_move_iterator(inherited.begin()), std::make_move_iterator(inherited.end()));
    }
  }
  return active;
}
bool ScriptContext::current() const {
  return d->baseCurrent() || !d->relations.empty() || !d->routines.empty() || !d->objects.empty() ||
      !d->cqlKeyspaces.empty() || !d->couchbaseScopes.empty() || !d->dorisPolicies.empty();
}
std::vector<std::string> ScriptContext::sqlServerRelationPath(const NameResolutionContext &ctx) const {
  if (d->dialect != Dialect::SQLServer || !d->baseCurrent()) return {};
  return d->base->sqlServerRelationPath(ctx);
}

std::vector<std::string> ScriptContext::sqlServerOwners(
    const NameResolutionContext &ctx, const std::vector<std::string> &name, bool overlayOnly) const {
  if (d->dialect != Dialect::SQLServer || name.size() != 1 || name.front().empty() ||
      name.front().front() == '#' || name.front().front() == '@' ||
      (overlayOnly && d->relations.empty())) return {};
  auto owners = sqlServerRelationPath(ctx);
  // Leave unrelated names to the provider. This also preserves positive
  // hits from a partial snapshot when no declaration could shadow them.
  if (overlayOnly && std::none_of(owners.begin(), owners.end(), [&](const auto &owner) {
        return d->relations.count(d->relationKey(ctx, {owner, name.front()})) != 0;
      })) return {};
  return owners;
}

std::pair<std::optional<TableDefinition>, bool> ScriptContext::sqlServerPathRelation(
    const NameResolutionContext &ctx, const std::string &name, const std::vector<std::string> &owners) const {
  // Resolve each owner against the overlay before the underlying snapshot.
  // In particular, a dropped default-schema table can expose dbo's table,
  // while a partial first owner cannot prove that the fallback is visible.
  for (const auto &owner : owners) {
    const std::vector<std::string> qualified{owner, name};
    if (auto table = findTable(ctx, qualified)) return {std::move(table), true};
    if (!tableLookupComplete(ctx, qualified)) return {{}, false};
  }
  return {{}, true};
}

bool ScriptContext::relationNameEquals(std::string_view a,
                                       std::string_view b) const {
  return d->insensitive ? fold(std::string(a)) == fold(std::string(b)) : a == b;
}
bool ScriptContext::columnNameEquals(std::string_view a,
                                     std::string_view b) const {
  if (d->names.fabricWarehouseCaseSensitive) return relationNameEquals(a, b);
  if (d->base && d->dialect != Dialect::SQLite)
    return d->base->columnNameEquals(a, b);
  if (d->dialect == Dialect::SQLServer) return relationNameEquals(a, b);
  return mysql(d->dialect) || d->dialect == Dialect::SQLite
             ? fold(std::string(a)) == fold(std::string(b))
             : a == b;
}
const DeclaredRelation *ScriptContext::Impl::scopedRelation(Key identity, bool local) const {
  identity.localTemporary = local;
  for (auto scope = this; scope;) {
    if (const auto found = scope->relations.find(identity); found != scope->relations.end())
      return &found->second;
    const auto *parent = scope->baseCurrent() ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == dialect ? parent->d.get() : nullptr;
  }
  return nullptr;
}
const CatalogSnapshot *ScriptContext::Impl::unscopedBaseCatalog() const {
  auto scope = this;
  while (scope->baseCurrent()) {
    const auto *parent = dynamic_cast<const ScriptContext *>(scope->base);
    if (!parent || parent->d->dialect != dialect) return scope->base;
    scope = parent->d.get();
  }
  return nullptr;
}
std::optional<TableDefinition>
ScriptContext::findTable(const NameResolutionContext &ctx,
                         const std::vector<std::string> &name) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1)
    return {};
  if (d->dialect == Dialect::IoTDbTree) {
    if (name.empty()) return {};
    if (const auto found = d->iotDbDevices.find(name); found != d->iotDbDevices.end()) {
      TableDefinition device;
      device.name = name.back();
      device.complete = device.arityKnown = false;
      for (const auto &item : found->second) {
        device.columns.push_back(item.column);
        if (item.alias) {
          auto alias = item.column;
          alias.name = *item.alias;
          alias.hidden = true;
          device.columns.push_back(std::move(alias));
        }
      }
      return device;
    }
    return d->iotDbCatalogInherited && d->baseCurrent() ? d->base->findTable(ctx, name) : std::nullopt;
  }
  if (name.empty() || name.size() > 3)
    return {};
  if (ctx.db2iLibraryLookup && name.size() == 1) return db2iLibraryRelation(ctx, name.front()).first;
  if (const auto owners = sqlServerOwners(ctx, name); !owners.empty())
    return sqlServerPathRelation(ctx, name.front(), owners).first;
  if ((ctx.db2SchemaUnknown || ctx.derbySchemaUnknown) && name.size() == 1) return {};
  if (d->dialect == Dialect::PostgreSQL && name.size() == 1 && (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRelation(ctx, name.front()).first;
  if (d->dialect == Dialect::Oracle &&
      name == std::vector<std::string>{"SYS", "DUAL"}) {
    TableDefinition table;
    table.database = ctx.database;
    table.schema = "SYS";
    table.name = "DUAL";
    table.columns = {{"DUMMY", ValueType::String}};
    return table;
  }
  auto key = d->relationKey(ctx, name);
  if (d->layeredRelation(key)) {
    const auto *local = d->scopedRelation(key, true);
    if (local && local->state != State::Absent)
      return local->state == State::Present ? std::optional<TableDefinition>{local->table} : std::nullopt;
    if (const auto *permanent = d->scopedRelation(key, false))
      return permanent->state == State::Present ? std::optional<TableDefinition>{permanent->table} : std::nullopt;
    const auto *base = d->unscopedBaseCatalog();
    auto found = base ? base->findTable(ctx, name) : std::nullopt;
    return local && found && found->sessionTemporary ? std::nullopt : found;
  }
  if (d->dialect == Dialect::Pinot) {
    if (const auto physical = d->pinotPhysicalState(key)) {
      if (*physical == State::Absent) return {};
      if (const auto found = d->relations.find(key);
          found != d->relations.end() && found->second.state == State::Present) {
        auto table = found->second.table;
        table.name = name.back();
        return table;
      }
      return {};
    }
  }
  if (auto it = d->relations.find(key); it != d->relations.end())
    return it->second.state == State::Present
               ? std::optional<TableDefinition>{it->second.table}
               : std::optional<TableDefinition>{};
  if (d->h2SchemaState(key) != State::Unknown || d->cqlShadowsBase(key.schema) ||
      d->couchbaseShadowsBase(key) || !d->baseCurrent()) return {};
  if (d->pgSchemaOrigins.empty()) {
    auto table = d->base->findTable(ctx, name);
    if (table && d->olapRefreshed(ctx, name, Impl::OlapEvidence::Columns))
      table->complete = table->arityKnown = false;
    return table;
  }
  const auto physical = d->postgresPhysicalName(key, name);
  auto table = physical ? d->base->findTable(ctx, *physical) : std::nullopt;
  if (table && *physical != name) table->schema = key.schema;
  return table;
}
bool ScriptContext::mayListOracleMembers(std::string_view qualifier) const {
  // Script-local packages, routines and sequences are not in the inherited
  // index. Keep the full lookup whenever the script could add candidates.
  if (d->dialect != Dialect::Oracle || !d->objects.empty() || !d->routines.empty() ||
      !d->packages.empty() || !d->baseCurrent()) return true;
  return d->base->mayListOracleMembers(qualifier);
}

void ScriptContext::visitCachedColumnNames(const NameResolutionContext &ctx,
                                           const std::vector<std::string> &name,
                                           const std::function<bool(std::string)> &visit) const {
  // A DROP, unresolved ALTER or local declaration is a shadow even when
  // findTable returned no definition. Do not resurrect old column names.
  const bool oracle = d->dialect == Dialect::Oracle;
  if ((!mysql(d->dialect) && !oracle) || !d->inherited || !d->base || name.empty() || name.size() > 2 ||
      d->relations.count(d->relationKey(ctx, name))) return;
  // A script-local synonym or owner change can redirect a seemingly
  // simple reference even when no table declaration was recorded.
  if (oracle && (d->oracleSessionSchema || !d->objects.empty() || !d->relations.empty())) return;
  d->base->visitCachedColumnNames(ctx, name, visit);
}
std::optional<CatalogObjectDefinition> ScriptContext::findOracleSynonym(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return {};
  const auto key = d->objectKey(CatalogObjectKind::Synonym, ctx, name, {});
  if (const auto found = d->objects.find(key); found != d->objects.end()) return found->second;
  if (!d->baseCurrent()) return {};
  if (!ctx.edbCompatibility || d->pgSchemaOrigins.empty()) return d->base->findOracleSynonym(ctx, name);
  const auto &identity = std::get<1>(key);
  const auto physical = d->postgresPhysicalName(identity, name);
  auto result = physical ? d->base->findOracleSynonym(ctx, *physical) : std::nullopt;
  if (result) result->schema = identity.schema;
  return result;
}

namespace {
std::vector<std::string> edbLookupSchemas(const NameResolutionContext &context) {
  if (!context.postgresSearchPath) {
    if (context.postgresSearchPathUnknown) return {};
    if (context.schema == "public") return {context.schema};
    return {context.schema, "public"};
  }
  const auto &path = *context.postgresSearchPath;
  if (path.size() > 64) return {};
  std::vector<std::string> schemas;
  schemas.reserve(path.size() + 2);
  for (const auto implicit : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [implicit](const auto &entry) { return entry.name == implicit; }))
      schemas.emplace_back(implicit);
  for (const auto &entry : path) if (!entry.name.empty()) schemas.push_back(entry.name);
  return schemas;
}
} // namespace

ScriptContext::OracleRelation ScriptContext::resolveEdbRelation(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  using Status = OracleSynonymResolution;
  if (name.empty() || name.size() > 2) return {findTable(context, name), Status::None};
  std::vector<std::pair<std::string, std::string>> visited;
  auto target = name;
  bool provisional = false;
  while (visited.size() < 64) {
    std::optional<TableDefinition> table;
    std::optional<CatalogObjectDefinition> alias;
    const auto bind = [&](const std::vector<std::string> &qualified) {
      table = findTable(context, qualified);
      if (table) return true;
      alias = findOracleSynonym(context, qualified);
      return alias.has_value();
    };
    if (target.size() == 1) {
      for (const auto &schema : edbLookupSchemas(context)) {
        if (schema == "$user") {
          provisional = true;
          continue;
        }
        const std::vector<std::string> qualified{schema, target.back()};
        if (bind(qualified)) break;
        provisional |= !tableLookupComplete(context, qualified);
      }
    } else {
      bind(target);
    }
    if (table) {
      if (provisional) table->complete = table->arityKnown = false;
      return {std::move(table), visited.empty() ? Status::None : provisional ? Status::Provisional : Status::Resolved};
    }
    if (!alias) {
      if (visited.empty()) return {};
      return {{}, !provisional && tableLookupComplete(context, target) ? Status::Broken : Status::Unresolved};
    }
    const auto identity = std::make_pair(alias->schema, alias->name);
    if (std::find(visited.begin(), visited.end(), identity) != visited.end())
      return {{}, provisional ? Status::Unresolved : Status::Cycle};
    if (!alias->oracleSynonym || alias->oracleSynonym->target.empty()) return {{}, Status::Unresolved};
    if (alias->oracleSynonym->remote) return {{}, Status::Remote};
    visited.push_back(identity);
    target = alias->oracleSynonym->target;
  }
  return {{}, Status::DepthLimit};
}

ScriptContext::OracleRelation ScriptContext::resolveOracleRelationIn(
    const CatalogSnapshot &catalog, const NameResolutionContext &ctx, const std::vector<std::string> &name) {
  using Status = OracleSynonymResolution;
  if (name.empty() || name.size() > 2) return {catalog.findTable(ctx, name), Status::None};
  std::vector<std::pair<std::string, std::string>> visited;
  std::shared_ptr<const OracleSynonymReference> reference;
  const auto *target = &name;
  bool allowPublic = name.size() == 1;
  bool provisional = false;
  while (visited.size() < 64) {
    if (auto table = catalog.findTable(ctx, *target)) {
      if (provisional) {
        table->complete = false;
        table->arityKnown = false;
      }
      return {std::move(table), visited.empty() ? Status::None : provisional ? Status::Provisional : Status::Resolved};
    }
    const auto &owner = target->size() == 2 ? target->front() : ctx.schema;
    auto alias = owner == "PUBLIC" ? std::optional<CatalogObjectDefinition>{} : catalog.findOracleSynonym(ctx, *target);
    if (!alias && allowPublic) {
      alias = catalog.findOracleSynonym(ctx, {"PUBLIC", target->back()});
      // Incomplete schema metadata cannot rule out a real object shadowing a public synonym.
      if (alias && !catalog.tableLookupComplete(ctx, *target)) provisional = true;
    }
    if (!alias) {
      if (visited.empty()) return {};
      return {{}, !provisional && catalog.tableLookupComplete(ctx, *target) ? Status::Broken : Status::Unresolved};
    }
    const auto identity = std::make_pair(alias->schema, alias->name);
    if (std::find(visited.begin(), visited.end(), identity) != visited.end())
      return {{}, provisional ? Status::Unresolved : Status::Cycle};
    if (!alias->oracleSynonym || alias->oracleSynonym->target.empty()) return {{}, Status::Unresolved};
    if (alias->oracleSynonym->remote) return {{}, Status::Remote};
    visited.push_back(identity);
    reference = std::move(alias->oracleSynonym);
    target = &reference->target;
    // Oracle permits public fallback inside a synonym chain, even when the synonym's target was qualified.
    allowPublic = true;
  }
  return {{}, Status::DepthLimit};
}
bool ScriptContext::tableLookupComplete(
    const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1)
    return false;
  if (!informixCatalogVisible(ctx)) return false;
  if (name.empty() || name.size() > 3)
    return false;
  if (ctx.db2iLibraryLookup && name.size() == 1) return db2iLibraryRelation(ctx, name.front()).second;
  if (const auto owners = sqlServerOwners(ctx, name); !owners.empty())
    return sqlServerPathRelation(ctx, name.front(), owners).second;
  if ((ctx.db2SchemaUnknown || ctx.derbySchemaUnknown) && name.size() == 1) return false;
  if (d->dialect == Dialect::PostgreSQL && name.size() == 1 && (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRelation(ctx, name.front()).second;
  auto key = d->relationKey(ctx, name);
  if (d->layeredRelation(key)) {
    if (const auto *local = d->scopedRelation(key, true)) {
      if (local->state != State::Absent) return local->state == State::Present;
      if (d->dialect == Dialect::SqlAnywhere && !name.back().empty() && name.back().front() == '#') return true;
    }
    if (const auto *permanent = d->scopedRelation(key, false))
      return permanent->state != State::Unknown;
    const auto *base = d->unscopedBaseCatalog();
    return base && base->tableLookupComplete(ctx, name);
  }
  if (d->dialect == Dialect::Pinot && d->pinotPhysicalState(key)) return true;
  if (auto it = d->relations.find(key); it != d->relations.end())
    return it->second.state != State::Unknown;
  if (d->h2SchemaState(key) != State::Unknown || d->cqlShadowsBase(key.schema) || d->couchbaseShadowsBase(key)) return true;
  if (d->olapRefreshed(ctx, name, Impl::OlapEvidence::Tables)) return false;
  if (d->pgForeignImports.count({key.database, {}, key.schema})) return false;
  if (!d->pgSchemaOrigins.empty()) {
    const auto physical = d->postgresPhysicalName(key, name);
    return !physical || (d->baseCurrent() && d->base->tableLookupComplete(ctx, *physical));
  }
  return d->baseCurrent() && d->base->tableLookupComplete(ctx, name);
}
std::pair<std::optional<TableDefinition>, bool>
ScriptContext::db2iLibraryRelation(const NameResolutionContext &context, const std::string &name) const {
  if (!context.db2iLibraryList) return {{}, false};
  auto names = context;
  names.db2iLibraryLookup = false;
  names.db2SchemaUnknown = false;
  std::vector<std::string> qualified{{}, name};
  for (const auto &library : *context.db2iLibraryList) {
    if (library.empty()) return {{}, false};
    qualified.front() = library;
    if (auto table = findTable(names, qualified)) return {std::move(table), true};
    if (!tableLookupComplete(names, qualified)) return {{}, false};
  }
  return {{}, true};
}
std::pair<std::optional<TableDefinition>, bool>
ScriptContext::postgresPathRelation(const NameResolutionContext &ctx, const std::string &name) const {
  if (!ctx.postgresSearchPath || ctx.postgresSearchPath->size() > 64) return {{}, false};
  std::optional<TableDefinition> table;
  bool complete = true;
  const auto consider = [&](const std::string &schema) {
    if (schema == "$user") {
      complete = false;
      return false;
    }
    if (schema.empty()) return false;
    const std::vector<std::string> qualified{schema, name};
    table = findTable(ctx, qualified);
    if (table) {
      // Keep candidate names for completion when an earlier namespace is unverified.
      if (!complete) table->complete = table->arityKnown = false;
      return true;
    }
    complete &= tableLookupComplete(ctx, qualified);
    return false;
  };
  const auto &path = *ctx.postgresSearchPath;
  for (const std::string implicit : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [&](const auto &entry) { return entry.name == implicit; }) && consider(implicit))
      return {std::move(table), complete};
  for (const auto &entry : path)
    if (consider(entry.name)) break;
  return {std::move(table), complete};
}
ScriptContext::H2SequenceBinding ScriptContext::findH2Sequence(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  const auto key = d->objectKey(CatalogObjectKind::Sequence, context, name, {});
  for (auto scope = d.get(); scope;) {
    if (const auto entry = scope->objects.find(key); entry != scope->objects.end())
      return entry->second ? H2SequenceBinding{entry->second->h2SequenceType} : H2SequenceBinding{{}, true};
    if (scope->h2SchemaState(std::get<1>(key)) != State::Unknown)
      return {{}, true};
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == Dialect::H2 ? parent->d.get() : nullptr;
  }
  return {};
}

std::optional<bool> ScriptContext::cubridSerialPresence(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  const auto key = d->objectKey(CatalogObjectKind::Sequence, context, name, {});
  for (auto scope = d.get(); scope; ) {
    if (const auto entry = scope->objects.find(key); entry != scope->objects.end())
      return entry->second.has_value();
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent && parent->d->dialect == Dialect::Cubrid ? parent->d.get() : nullptr;
  }
  return {};
}
ScriptContext::Impl::SqlAnywhereVariableKey ScriptContext::Impl::sqlAnywhereVariableKey(
    bool database, const NameResolutionContext &context, const std::vector<std::string> &name) const {
  auto identity = key(context, name);
  if (!database) identity.schema.clear();
  return {database, std::move(identity)};
}
bool ScriptContext::sqlAnywhereVariableWasDropped(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return false;
  bool dropped = false;
  const auto present = [&](const Impl::SqlAnywhereVariableKey &key) {
    const auto entry = d->sqlAnywhereVariables.find(key);
    if (entry == d->sqlAnywhereVariables.end()) return false;
    if (entry->second) return true;
    dropped = true;
    return false;
  };
  if (name.size() == 1 && present(d->sqlAnywhereVariableKey(false, context, name))) return false;
  if (present(d->sqlAnywhereVariableKey(true, context, name))) return false;
  if (name.size() == 1 && present(d->sqlAnywhereVariableKey(true, context, {"PUBLIC", name.front()}))) return false;
  return dropped;
}
void ScriptContext::Impl::rebuildSqlAnywhereScope() {
  std::vector<ExternalSymbol> symbols = names.localSymbols();
  const auto currentOwner = canonical(names.schema);
  const auto currentDatabase = canonical(names.database);
  std::vector<ExternalSymbol> publicAliases;
  for (const auto &[key, symbol] : sqlAnywhereVariables) {
    if (!symbol || key.second.database != currentDatabase) continue;
    symbols.push_back(*symbol);
    if (!key.first) continue;
    auto unqualified = *symbol;
    unqualified.name = {unqualified.name.back()};
    if (key.second.schema == currentOwner) symbols.push_back(std::move(unqualified));
    else if (key.second.schema == "public") publicAliases.push_back(std::move(unqualified));
  }
  symbols.insert(symbols.end(), std::make_move_iterator(publicAliases.begin()), std::make_move_iterator(publicAliases.end()));
  sqlAnywhereVariableScope = std::make_shared<const LocalBindingScope>(
      std::move(symbols), DialectProfile{Dialect::SqlAnywhere, SqlExtension::None}, [] {});
}
std::optional<Diagnostic> ScriptContext::Impl::observeSqlAnywhereVariable(
    const ModelProgram &program, const ModelStatement &query, const ScriptContext &script) {
  const auto &variable = *query.sqlAnywhereVariable;
  if (variable.action == SqlAnywhereVariableAction::Assign) {
    if (script.sqlAnywhereVariableWasDropped(query.context, variable.name))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.nameOrigin,
                        "SQL Anywhere variable was dropped earlier in this script"};
    return {};
  }
  auto identity = sqlAnywhereVariableKey(variable.database, query.context, variable.name);
  auto prior = sqlAnywhereVariables.find(identity);
  if (variable.action == SqlAnywhereVariableAction::Drop && variable.database && variable.name.size() == 1 &&
      (prior == sqlAnywhereVariables.end() || !prior->second)) {
    const auto publicKey = sqlAnywhereVariableKey(true, query.context, {"PUBLIC", variable.name.front()});
    if (const auto candidate = sqlAnywhereVariables.find(publicKey);
        candidate != sqlAnywhereVariables.end() && candidate->second) {
      identity = publicKey;
      prior = candidate;
    }
  }
  if (variable.action == SqlAnywhereVariableAction::Drop && prior != sqlAnywhereVariables.end() && !prior->second) {
    if (variable.existenceGuard) return {};
    return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.nameOrigin,
                      "SQL Anywhere variable was dropped earlier in this script"};
  }
  if (prior == sqlAnywhereVariables.end() && sqlAnywhereVariables.size() >= 512)
    return Diagnostic{DiagnosticCode::ResourceLimit, variable.origin, "SQL Anywhere variable scope exceeds the analysis limit"};
  if (variable.action == SqlAnywhereVariableAction::Drop) {
    sqlAnywhereVariables.insert_or_assign(std::move(identity), std::nullopt);
  } else {
    if (variable.existenceGuard && (prior == sqlAnywhereVariables.end() || prior->second))
      return {}; // A server-side variable may already exist with another type.
    if (prior != sqlAnywhereVariables.end() && prior->second && !variable.replace)
      return Diagnostic{DiagnosticCode::DuplicateAlias, variable.nameOrigin,
                        "SQL Anywhere variable already exists in this scope"};
    if (sqlAnywhereVariableId == std::numeric_limits<std::uint32_t>::max())
      return Diagnostic{DiagnosticCode::ResourceLimit, variable.origin, "SQL Anywhere variable ID limit exceeded"};
    auto resolved = resolveDeclaredType(*variable.type, program.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, variable.type->origin, std::move(resolved.error)};
    auto name = variable.name;
    if (variable.database && name.size() == 1 && !identity.second.schema.empty())
      name.insert(name.begin(), identity.second.schema);
    ExternalSymbol symbol{std::move(name), ++sqlAnywhereVariableId, valueCategory(resolved.type),
                          std::make_shared<const SqlType>(std::move(resolved.type))};
    sqlAnywhereVariables.insert_or_assign(std::move(identity), std::move(symbol));
  }
  rebuildSqlAnywhereScope();
  return {};
}
std::optional<SqlType> ScriptContext::findMariaDbSequenceType(const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (d->dialect != Dialect::MariaDB || name.empty() || name.size() > 2) return {};
  const auto key = d->objectKey(CatalogObjectKind::Sequence, ctx, name, {});
  if (const auto found = d->objects.find(key); found != d->objects.end())
    return found->second && !found->second->detail.empty() ?
        catalogTypeFromText(Dialect::MariaDB, found->second->detail) : std::nullopt;
  return d->baseCurrent() ? d->base->findMariaDbSequenceType(ctx, name) : std::nullopt;
}
std::optional<CatalogObjectDefinition> ScriptContext::findSqlServerType(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (ctx.dialect != Dialect::SQLServer || name.empty() || name.size() > 2) return {};
  const auto find = [&](const std::string &owner) -> std::optional<CatalogObjectDefinition> {
    const std::vector<std::string> qualified{owner, name.back()};
    const auto key = d->objectKey(CatalogObjectKind::Type, ctx, qualified, {});
    const auto entry = d->objects.find(key);
    if (entry != d->objects.end()) return entry->second;
    return d->baseCurrent() ? d->base->findSqlServerType(ctx, qualified) : std::nullopt;
  };
  if (name.size() == 2) return find(name.front());
  if (!ctx.schema.empty() && !relationNameEquals(ctx.schema, "dbo"))
    if (auto type = find(ctx.schema)) return type;
  return find("dbo");
}
std::optional<CatalogObjectDefinition> ScriptContext::findPostgresType(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 3 || ctx.dialect != Dialect::PostgreSQL) return {};
  const auto find = [&](const std::vector<std::string> &spelling) -> std::optional<CatalogObjectDefinition> {
    const auto key = d->objectKey(CatalogObjectKind::Type, ctx, spelling, {});
    const auto entry = d->objects.find(key);
    if (entry != d->objects.end()) return entry->second;
    return d->baseCurrent() ? d->base->findPostgresType(ctx, spelling) : std::optional<CatalogObjectDefinition>{};
  };
  if (name.size() != 1) return find(name);
  if (ctx.postgresSearchPathUnknown) return {};
  if (!ctx.postgresSearchPath) return find(name);
  const auto &path = *ctx.postgresSearchPath;
  if (path.size() > 64) return {};
  for (const std::string schema : {"pg_temp", "pg_catalog"})
    if (std::none_of(path.begin(), path.end(), [&](const auto &entry) { return entry.name == schema; }))
      if (auto type = find({schema, name.front()})) return type;
  for (const auto &entry : path) {
    if (entry.name == "$user") return {};
    if (auto type = find({entry.name, name.front()})) return type;
  }
  return {};
}
std::optional<Diagnostic> ScriptContext::Impl::observePostgresType(
    const ModelStatement &query, const ScriptContext &context) {
  const auto &ddl = *query.ddl;
  const bool create = query.kind == StatementKind::Create;
  const bool alter = query.kind == StatementKind::Alter;
  if (!create && !alter && query.kind != StatementKind::Drop) return {};
  constexpr auto kind = CatalogObjectKind::Type;
  Objects changes;
  bool affectsDependents = !create && ddl.dropBehavior == DropBehavior::Cascade;
  const auto identityOf = [&](const CatalogObjectDefinition &object) {
    return ObjectKey{kind, {object.database, object.schema, object.name}, {}};
  };
  const auto edit = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
    if (name.empty()) return {};
    auto identity = objectKey(kind, query.context, name, {});
    if (!create)
      if (const auto known = context.findPostgresType(query.context, name)) identity = identityOf(*known);
    const auto found = objects.find(identity);
    const bool knownDuplicate = found != objects.end() && found->second && found->second->postgresType;
    const bool knownAbsent = found != objects.end() && !found->second;
    if (create ? knownDuplicate : knownAbsent) {
      if (!create && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin,
          create ? "type already declared in this script" : "type already dropped in this script"};
    }
    if (!create) {
      changes.insert_or_assign(identity, std::nullopt);
      return {};
    }
    const auto &owner = std::get<1>(identity);
    auto type = std::make_shared<PostgresTypeDefinition>();
    type->enumeration = ddl.postgresEnumLabels;
    if (type->enumeration) {
      type->enumValues.reserve(type->enumeration->size());
      for (const auto &label : *type->enumeration) type->enumValues.insert(label.value);
    } else {
      auto composite = std::make_shared<TableDefinition>();
      composite->database = owner.database;
      composite->schema = owner.schema;
      composite->name = owner.name;
      composite->kind = ObjectKind::Type;
      for (const auto &field : ddl.definitions) composite->columns.push_back(declaredColumn(field, dialect));
      type->composite = std::move(composite);
    }
    CatalogObjectDefinition object{kind, owner.database, owner.schema, owner.name, {},
                                   type->enumeration ? "enumeration" : "composite type"};
    object.postgresType = std::move(type);
    changes.insert_or_assign(identity, std::move(object));
    return {};
  };
  if (alter) {
    if (!ddl.postgresTypeAlter) return {};
    auto known = context.findPostgresType(query.context, ddl.name);
    if (!known) return {};
    const auto original = identityOf(*known);
    const auto error = std::visit([&](const auto &change) -> std::optional<Diagnostic> {
      using Change = std::decay_t<decltype(change)>;
      if constexpr (std::is_same_v<Change, PgTypeRename<std::string>> ||
                    std::is_same_v<Change, PgTypeSetSchema<std::string>>) {
        if constexpr (std::is_same_v<Change, PgTypeRename<std::string>>) known->name = change.newName;
        else known->schema = change.schema;
        const auto &former = std::get<1>(original);
        if (known->name != former.name || known->schema != former.schema) {
          changes.emplace(original, std::nullopt);
          if (known->postgresType && known->postgresType->composite) {
            auto type = std::make_shared<PostgresTypeDefinition>(*known->postgresType);
            auto record = std::make_shared<TableDefinition>(*type->composite);
            record->schema = known->schema;
            record->name = known->name;
            type->composite = std::move(record);
            known->postgresType = std::move(type);
          }
        }
      } else if constexpr (std::is_same_v<Change, BasicPgRoleReference<std::string>>) {
        return {}; // Ownership does not change the type's value shape.
      } else if constexpr (std::is_same_v<Change, PgEnumAlter>) {
        if (!known->postgresType) return {};
        if (!known->postgresType->enumeration)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "the type is not an enum"};
        const auto &old = *known->postgresType;
        if (old.enumValues.count(change.label.value)) {
          if (change.ifNotExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, change.label.origin, "enum label already exists"};
        }
        if (change.existing && !old.enumValues.count(change.existing->value))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, change.existing->origin, "referenced enum label does not exist"};
        auto labels = std::make_shared<std::vector<PostgresEnumLabel>>(*old.enumeration);
        auto position = labels->end();
        if (change.existing)
          position = std::find_if(labels->begin(), labels->end(), [&](const auto &label) {
            return label.value == change.existing->value;
          });
        if (change.action == PgEnumValueAction::Rename) *position = change.label;
        else {
          if (change.action == PgEnumValueAction::InsertAfter) ++position;
          labels->insert(position, change.label);
        }
        auto type = std::make_shared<PostgresTypeDefinition>();
        type->enumeration = std::move(labels);
        type->enumValues.reserve(type->enumeration->size());
        for (const auto &label : *type->enumeration) type->enumValues.insert(label.value);
        known->postgresType = std::move(type);
      } else {
        if (!known->postgresType) return {};
        if (!known->postgresType->composite)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "the type is not composite"};
        using Action = PgTypeAttributeAction;
        affectsDependents = std::any_of(change.begin(), change.end(), [](const auto &attribute) {
          return attribute.behavior == DropBehavior::Cascade;
        });
        std::set<std::string> touched;
        for (const auto &attribute : change) {
          // The engine applies grouped alterations in internal passes.
          // Repeated edits to the same attribute need that ordering to
          // establish a complete shape.
          if (!touched.insert(attribute.attribute).second) {
            known->postgresType.reset();
            changes.emplace(original, std::move(known));
            return {};
          }
        }
        const auto &previous = *known->postgresType->composite;
        auto record = std::make_shared<TableDefinition>(previous);
        std::unordered_map<std::string_view, std::size_t> fields;
        fields.reserve(previous.columns.size());
        for (std::size_t i = 0; i < previous.columns.size(); ++i) fields.emplace(previous.columns[i].name, i);
        std::vector<bool> dropped(previous.columns.size() + change.size(), false);
        for (const auto &attribute : change) {
          const auto field = fields.find(attribute.attribute);
          const bool present = field != fields.end();
          if (attribute.action == Action::Add && present)
            return Diagnostic{DiagnosticCode::DuplicateAlias, attribute.attributeOrigin, "composite attribute already exists"};
          if (attribute.action != Action::Add && !present) {
            if (attribute.ifExists) continue;
            return Diagnostic{DiagnosticCode::UnknownColumn, attribute.attributeOrigin, "composite attribute does not exist"};
          }
          if (attribute.action == Action::Drop) dropped[field->second] = true;
          else if (attribute.action == Action::Rename) {
            if (attribute.attribute != *attribute.newName && fields.count(*attribute.newName))
              return Diagnostic{DiagnosticCode::DuplicateAlias, attribute.origin, "new composite attribute name already exists"};
            record->columns[field->second].name = *attribute.newName;
          } else {
            BasicColumnSpec<std::string, std::vector<std::string>> column;
            column.name = attribute.attribute;
            column.type = *attribute.type;
            column.collation = attribute.collation;
            auto definition = declaredColumn(column, dialect);
            if (attribute.action == Action::Add) record->columns.push_back(std::move(definition));
            else record->columns[field->second] = std::move(definition);
          }
        }
        std::size_t ordinal = 0;
        record->columns.erase(std::remove_if(record->columns.begin(), record->columns.end(),
            [&](const auto &) { return dropped[ordinal++]; }), record->columns.end());
        auto type = std::make_shared<PostgresTypeDefinition>();
        type->composite = std::move(record);
        known->postgresType = std::move(type);
      }
      if (known) {
        const auto identity = identityOf(*known);
        changes.insert_or_assign(identity, std::move(known));
      }
      return {};
    }, *ddl.postgresTypeAlter);
    if (error) return error;
  } else if (create || ddl.names.empty()) {
    if (auto diagnostic = edit(ddl.name)) return diagnostic;
  } else {
    for (const auto &name : ddl.names)
      if (auto diagnostic = edit(name)) return diagnostic;
  }
  std::size_t newEntries = 0, charge = 3 * (query.origin.end - query.origin.begin);
  for (const auto &[identity, object] : changes) {
    newEntries += !objects.count(identity);
    charge += sizeof(Objects::value_type);
    const auto &key = std::get<1>(identity);
    charge += 2 * (key.database.size() + key.schema.size() + key.name.size());
    if (object && object->postgresType && object->postgresType->composite)
      for (const auto &column : object->postgresType->composite->columns)
        charge += sizeof(ColumnDefinition) + sizeof(SqlType) + column.name.size();
    else if (object && object->postgresType && object->postgresType->enumeration)
      for (const auto &label : *object->postgresType->enumeration)
        charge += sizeof(PostgresEnumLabel) + sizeof(std::string) + 4 * sizeof(void *) + 2 * label.value.size();
  }
  if (objects.size() + newEntries > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "script type context exceeds its budget"};
  bytes += charge;
  for (auto &entry : changes) putObject(entry.first, std::move(entry.second));
  if (affectsDependents) inherited = false;
  return {};
}
State ScriptContext::Impl::mySqlAccountState(const ObjectKey &key) const {
  for (auto layer = this; layer;) {
    if (const auto found = layer->objects.find(key); found != layer->objects.end())
      return found->second ? State::Present : State::Absent;
    const auto *parent = layer->baseMySqlAccountsCurrent()
        ? dynamic_cast<const ScriptContext *>(layer->base) : nullptr;
    layer = parent ? parent->d.get() : nullptr;
  }
  return State::Unknown;
}

std::optional<Diagnostic> ScriptContext::Impl::observeMySqlAccounts(const MySqlAccountManagement &command, SourceRange origin) {
  using Action = MySqlAccountAction;
  constexpr auto kind = CatalogObjectKind::MySqlAccount;
  finish(); // Account statements sit outside MySQL DML transaction boundaries.
  if (!command.atomic) return {}; // The legacy server can apply part of an account list on failure.
  const bool rename = command.action == Action::RenameUser;
  const bool create = command.action == Action::CreateUser || command.action == Action::CreateRole;
  const bool drop = command.action == Action::DropUser || command.action == Action::DropRole;
  const auto identity = [&](const RoleAccount &account) -> ObjectKey {
    return {kind, {{}, fold(account.host.value_or("%")), account.name}, {}};
  };
  if ((rename || drop) && std::any_of(command.targets.begin(), command.targets.end(), [](const auto &target) {
        return target.account.currentUser || (target.renameTo && target.renameTo->currentUser);
      })) {
    forgetMySqlAccounts();
    return {};
  }
  Objects changes;
  const auto state = [&](const ObjectKey &key) {
    const auto pending = changes.find(key);
    if (pending != changes.end()) return pending->second ? State::Present : State::Absent;
    return mySqlAccountState(key);
  };
  const auto add = [&](const ObjectKey &key) {
    const auto &name = std::get<1>(key);
    changes.insert_or_assign(key, CatalogObjectDefinition{kind, {}, name.schema, name.name, {}, "MySQL account"});
  };
  for (const auto &target : command.targets) {
    const auto &account = target.account;
    if (account.currentUser || target.currentSessionFunction) continue;
    const auto key = identity(account);
    const auto known = state(key);
    if (create) {
      if (known == State::Present && command.guarded) continue;
      if (known == State::Present)
        return Diagnostic{DiagnosticCode::DuplicateAlias, account.range, "MySQL account already exists in this script"};
      add(key);
    } else {
      if (known == State::Absent && command.guarded) continue;
      if (known == State::Absent)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, account.range, "MySQL account was removed earlier in this script"};
      if (rename) {
        if (!target.renameTo)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, account.range, "MySQL account rename has no destination"};
        const auto to = identity(*target.renameTo);
        if (state(to) == State::Present || (std::get<1>(key).name == std::get<1>(to).name &&
                                          std::get<1>(key).schema == std::get<1>(to).schema))
          return Diagnostic{DiagnosticCode::DuplicateAlias, target.renameTo->range,
                            "MySQL account rename destination already exists"};
        changes.insert_or_assign(key, std::nullopt);
        add(to);
      } else if (drop) changes.insert_or_assign(key, std::nullopt);
      else if (known == State::Unknown && !command.guarded) add(key);
    }
  }
  if (!command.guarded)
    for (const auto &role : command.defaultRoles)
      if (!role.currentUser && state(identity(role)) == State::Absent)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, role.range, "MySQL default role was removed earlier in this script"};
  std::size_t added = 0, charge = 0;
  for (const auto &[key, object] : changes) {
    const auto &name = std::get<1>(key);
    added += objects.count(key) == 0;
    charge += sizeof(key) + sizeof(object) + 2 * (name.name.size() + name.schema.size());
  }
  if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, origin, "MySQL account declarations exceed the script budget"};
  bytes += charge;
  for (auto &[key, object] : changes) putObject(key, std::move(object));
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresSubscription(
    const ModelPgSubscription &command, const NameResolutionContext &context) {
  using Action = PgSubscriptionAction;
  using Option = PgSubscriptionOption;
  constexpr auto kind = CatalogObjectKind::Subscription;
  const auto key = [&](const std::string &name) { return objectKey(kind, context, {name}, {}); };
  const auto action = command.action;
  const auto identity = key(command.name);
  const auto previous = objects.find(identity);
  const bool known = previous != objects.end();
  const bool present = known && previous->second.has_value();
  const auto error = [&](std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigin, std::move(message)};
  };
  if (action == Action::Create && present)
    return error("PostgreSQL subscription already exists in this script: " + command.name);
  if (action != Action::Create && known && !present && !command.ifExists)
    return error("PostgreSQL subscription has been dropped or renamed: " + command.name);
  auto state = std::make_shared<PgSubscriptionState>();
  if (present && previous->second->postgresSubscriptionState)
    *state = *previous->second->postgresSubscriptionState;

  if ((pgSubscriptionRefreshes(command) || action == Action::RefreshSequences) && state->enabled == false)
    return error("a disabled PostgreSQL subscription cannot refresh");
  if (transactionStart && (pgSubscriptionEffect(command) == TransactionEffect::ForbiddenInTransaction ||
      (action == Action::Drop && state->hasSlot == true)))
    return error("this PostgreSQL subscription operation must run outside the active script transaction");
  if (action == Action::Enable && state->hasSlot == false)
    return error("assign a replication slot before enabling the PostgreSQL subscription");

  const auto flag = [&](Option option) { return pgSubscriptionBoolean(command, option); };
  const auto slot = pgSubscriptionText(command, Option::SlotName);
  if (action == Action::Create) {
    state->enabled = flag(Option::Connect).value_or(true) && flag(Option::Enabled).value_or(true);
    state->hasSlot = slot != "none";
  } else if (action == Action::SetOptions) {
    if (slot == "none" && state->enabled == true)
      return error("disable the PostgreSQL subscription before unsetting its slot");
    if (state->hasSlot == false && (flag(Option::Failover).has_value() || flag(Option::TwoPhase) == true))
      return error("assign a replication slot before changing failover or enabling two-phase replication");
    if (slot) state->hasSlot = *slot != "none";
  } else if (action == Action::Disable || action == Action::Enable) {
    state->enabled = action == Action::Enable;
  }

  std::size_t listBytes = 0;
  if (action == Action::Create || action == Action::SetPublications) {
    state->publications = std::make_shared<const std::vector<std::string>>(command.publications);
  } else if ((action == Action::AddPublications || action == Action::DropPublications) && state->publications) {
    const auto &previousList = *state->publications;
    std::unordered_set<std::string_view> names(previousList.begin(), previousList.end());
    const bool add = action == Action::AddPublications;
    for (std::size_t i = 0; i < command.publications.size(); ++i) {
      const auto &publication = command.publications[i];
      if (add ? !names.insert(publication).second : !names.erase(publication))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, command.publicationOrigins[i],
                          add ? "publication is already in this subscription: " + publication
                              : "publication is absent from this subscription: " + publication};
    }
    if (names.empty()) return error("a PostgreSQL subscription needs at least one publication");
    std::vector<std::string> list;
    list.reserve(names.size());
    for (const auto &publication : previousList)
      if (names.count(publication)) list.push_back(publication);
    if (add) list.insert(list.end(), command.publications.begin(), command.publications.end());
    state->publications = std::make_shared<const std::vector<std::string>>(std::move(list));
  }
  if (state->publications && (!present || !previous->second->postgresSubscriptionState ||
      previous->second->postgresSubscriptionState->publications != state->publications)) {
    if (state->publications->size() > 4096)
      return Diagnostic{DiagnosticCode::ResourceLimit, command.origin, "script subscription publication list exceeds the object budget"};
    for (const auto &publication : *state->publications) listBytes += sizeof(std::string) + publication.size();
  }

  Objects changes;
  const auto declare = [&](const std::string &name) {
    CatalogObjectDefinition entry{kind, context.database, {}, name, {}, "PostgreSQL subscription"};
    entry.postgresSubscriptionState = state;
    changes.insert_or_assign(key(name), std::move(entry));
  };
  if (action == Action::Drop) changes.insert_or_assign(identity, std::nullopt);
  else if (action == Action::Rename) {
    if (!command.rename) return error("subscription replacement name is missing");
    const auto destination = objects.find(key(*command.rename));
    if (destination != objects.end() && destination->second)
      return error("PostgreSQL subscription already exists in this script: " + *command.rename);
    changes.insert_or_assign(identity, std::nullopt);
    declare(*command.rename);
  } else declare(command.name);

  std::size_t added = 0, charge = listBytes;
  for (const auto &[objectKey, value] : changes) {
    if (!objects.count(objectKey)) ++added;
    const auto &object = std::get<1>(objectKey);
    charge += sizeof(objectKey) + sizeof(value) + object.name.size() + object.database.size();
    if (value) charge += sizeof(PgSubscriptionState) + value->name.size() + value->database.size() + value->detail.size();
  }
  if (objects.size() + added > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, command.origin, "script subscriptions exceed the object/byte budget"};
  bytes += charge;
  for (auto &[objectKey, value] : changes) putObject(objectKey, std::move(value));
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresNamespace(const ModelStatement &statement) {
  using Action = PgNamespaceAction;
  const auto &ddl = *statement.ddl;
  if (ddl.name.empty()) return {}; // AUTHORIZATION of an implicit session principal has no written schema name.
  const bool schema = ddl.object == ObjectKind::Schema;
  const auto kind = schema ? CatalogObjectKind::Schema : CatalogObjectKind::Database;
  const auto &context = statement.context;
  const auto &target = ddl.name.front();
  const auto identity = [&](const std::string &name) { return objectKey(kind, context, {name}, {}); };
  const auto state = [&](const std::string &name) -> std::optional<bool> {
    const auto declaration = objects.find(identity(name));
    if (declaration != objects.end()) return declaration->second.has_value();
    if (baseCurrent()) {
      const auto existing = base->listObjects(context, kind, 512);
      if (std::any_of(existing.begin(), existing.end(), [&](const auto &entry) { return entry.name == name; }))
        return true;
    }
    return {};
  };
  const auto error = [&](std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin, std::move(message)};
  };
  if (transactionStart && statement.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return error("this database operation cannot run inside a transaction block");
  const auto &ns = ddl.postgresNamespace;
  const bool rename = ns && ns->action == Action::Rename;
  const bool create = statement.kind == StatementKind::Create;
  const bool drop = statement.kind == StatementKind::Drop;
  const auto previous = state(target);
  if (create && previous == true) {
    if (ddl.ifNotExists) return {};
    return error("PostgreSQL database or schema already exists: " + target);
  }
  if (!create && !drop && previous == false)
    return error("PostgreSQL database or schema was removed earlier in the script: " + target);
  if (!schema && !context.database.empty() && target == context.database && (drop || rename))
    return error("cannot drop or rename the currently connected PostgreSQL database");
  if (!schema && create && !context.database.empty() && target == context.database)
    return error("the currently connected PostgreSQL database already exists");
  if (rename && (!ns->newName || *ns->newName == target || state(*ns->newName) == true))
    return error("PostgreSQL database or schema rename destination already exists");
  if (!create && !drop && !rename) return {};
  Objects objectChanges;
  PgSchemaOrigins schemaChanges;
  Relations relationChanges;
  PgRoutineSchemas routineChanges;
  PgForeignImports foreignImportChanges;
  const auto declare = [&](const std::string &name) {
    objectChanges.insert_or_assign(identity(name),
        CatalogObjectDefinition{kind, schema ? context.database : std::string{}, {}, name, {}, "script declaration"});
  };
  if (create) {
    declare(target);
    if (schema && (!ddl.ifNotExists || previous == false)) schemaChanges[{context.database, {}, target}] = std::nullopt;
  } else {
    const auto names = ddl.names.empty() ? std::vector<std::vector<std::string>>{ddl.name} : ddl.names;
    const auto changeSchema = [&](const std::string &name, const std::optional<std::string> &replacement) -> bool {
      if (!schema) return true;
      Key schemaIdentity{context.database, {}, name};
      if (replacement)
        schemaChanges[{context.database, {}, *replacement}] =
            postgresPhysicalSchema({context.database, name, {}});
      if (pgForeignImports.count(schemaIdentity)) {
        foreignImportChanges.emplace(schemaIdentity, false);
        if (replacement) foreignImportChanges.emplace(Key{context.database, {}, *replacement}, true);
      }
      schemaChanges[std::move(schemaIdentity)] = std::nullopt;
      for (const auto &[key, relation] : relations) {
        if (key.database != context.database || key.schema != name || relation.state == State::Absent) continue;
        if (!replacement && ddl.dropBehavior != DropBehavior::Cascade && relation.state == State::Present) return false;
        if (replacement) {
          auto moved = relation;
          moved.table.schema = *replacement;
          relationChanges.insert_or_assign({key.database, *replacement, key.name}, std::move(moved));
        }
        relationChanges.insert_or_assign(key, DeclaredRelation{State::Absent, {}});
      }
      for (std::size_t index = 0; index < routines.size(); ++index) {
        if (routines[index].database != context.database || postgresRoutineSchema(index) != name) continue;
        if (!replacement && ddl.dropBehavior != DropBehavior::Cascade) return false;
        routineChanges[index] = replacement;
      }
      for (const auto &[key, object] : objects) {
        const auto &objectId = std::get<1>(key);
        if (objectId.database != context.database || objectId.schema != name) continue;
        if (replacement) {
          auto move = object;
          if (move) move->schema = *replacement;
          objectChanges[{std::get<0>(key), {context.database, *replacement, objectId.name}, std::get<2>(key)}] = std::move(move);
        }
        objectChanges[key] = std::nullopt;
      }
      return true;
    };
    for (const auto &name : names) {
      const auto old = state(name.front());
      if (drop && old == false) {
        if (ddl.ifExists) continue;
        return error("PostgreSQL database or schema was already removed: " + name.front());
      }
      if (!changeSchema(name.front(), rename ? ns->newName : std::nullopt))
        return error("a PostgreSQL schema with dependent objects requires DROP SCHEMA CASCADE");
      objectChanges[identity(name.front())] = std::nullopt;
    }
    if (rename) declare(*ns->newName);
  }
  const auto adds = [](const auto &changes, const auto &state) {
    return std::count_if(changes.begin(), changes.end(), [&](const auto &entry) { return !state.count(entry.first); });
  };
  std::size_t charge = 0;
  for (const auto &[key, relation] : relationChanges) charge += relationCharge(key, relation);
  for (const auto &[key, value] : objectChanges) {
    const auto &entry = std::get<1>(key);
    charge += sizeof(key) + sizeof(value) + 2 * (entry.database.size() + entry.schema.size() + entry.name.size());
  }
  for (const auto &[key, value] : schemaChanges)
    charge += sizeof(key) + sizeof(value) + key.database.size() + key.name.size() + (value ? value->size() : 0);
  for (const auto &[index, value] : routineChanges)
    charge += sizeof(index) + sizeof(value) + (value ? value->size() : 0);
  for (const auto &[key, value] : foreignImportChanges)
    charge += sizeof(key) + sizeof(value) + key.database.size() + key.name.size();
  if (objects.size() + adds(objectChanges, objects) > 4096 ||
      relations.size() + adds(relationChanges, relations) > 1024 ||
      pgForeignImports.size() + adds(foreignImportChanges, pgForeignImports) > 1024 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, statement.origin, "PostgreSQL namespace changes exceed the script context budget"};
  for (auto &[key, value] : relationChanges) {
    if (transactionStart) remember(relations, relationUndo, key);
    relations.insert_or_assign(key, std::move(value));
  }
  for (auto &[key, value] : objectChanges) putObject(key, std::move(value));
  for (auto &[key, value] : schemaChanges) {
    if (transactionStart) remember(pgSchemaOrigins, pgSchemaUndo, key);
    pgSchemaOrigins.insert_or_assign(key, std::move(value));
  }
  for (auto &[index, value] : routineChanges) {
    if (transactionStart) remember(pgRoutineSchemas, pgRoutineSchemaUndo, index);
    pgRoutineSchemas.insert_or_assign(index, std::move(value));
  }
  for (const auto &[key, value] : foreignImportChanges) {
    if (transactionStart) remember(pgForeignImports, pgForeignImportUndo, key);
    if (value) pgForeignImports.insert_or_assign(key, true);
    else pgForeignImports.erase(key);
  }
  bytes += charge;
  return {};
}

std::optional<Diagnostic> ScriptContext::Impl::observePostgresForeignData(const ModelStatement &query) {
  using Action = PgForeignDataAction;
  using Object = PgForeignDataObject;
  constexpr auto wrapperKind = CatalogObjectKind::ForeignDataWrapper;
  constexpr auto serverKind = CatalogObjectKind::ForeignServer;
  const auto &command = *query.postgresForeignData;
  const auto &context = query.context;
  const auto key = [&](auto kind, const std::string &name) {
    return objectKey(kind, context, {name}, {});
  };
  const auto issue = [&](std::string message) -> std::optional<Diagnostic> {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, std::move(message)};
  };
  if (command.server && droppedPostgresForeignServer(context, *command.server) &&
      !(command.action == Action::Drop && command.guarded))
    return issue("foreign-data command references a server dropped or renamed earlier in this script");
  if (command.action == Action::Import) {
    if (!command.namespaceTarget) return issue("IMPORT FOREIGN SCHEMA requires a local schema");
    const Key schema{context.database, {}, *command.namespaceTarget};
    const auto charge = sizeof(schema) + schema.database.size() + schema.name.size();
    if (!pgForeignImports.count(schema)) {
      if (pgForeignImports.size() >= 1024 || charge > 8 * 1024 * 1024 - bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "foreign schema imports exceed script context limits"};
      if (transactionStart) remember(pgForeignImports, pgForeignImportUndo, schema);
      pgForeignImports.emplace(schema, true);
      bytes += charge;
    }
    // Keep positive declarations and unmodified schema metadata. A wrapper can
    // import a name dropped earlier in this schema, so old tombstones expire.
    for (auto it = relations.begin(); it != relations.end();) {
      const auto &name = it->first;
      if (name.database != schema.database || name.schema != schema.name || it->second.state == State::Present) {
        ++it;
        continue;
      }
      if (transactionStart) remember(relations, relationUndo, name);
      it = relations.erase(it);
    }
    return {};
  }
  if (command.object == Object::UserMapping) return {};
  if (!command.name) return issue("missing foreign-data object name");
  const bool wrapper = command.object == Object::Wrapper;
  const auto kind = wrapper ? wrapperKind : serverKind;
  const auto identity = key(kind, *command.name);
  const auto found = objects.find(identity);
  const bool known = found != objects.end();
  const bool present = known && found->second.has_value();
  if (command.action == Action::Create) {
    if (present) {
      if (command.guarded) return {};
      return issue("foreign-data object is already declared in this script");
    }
    if (command.wrapper) {
      const auto dependency = objects.find(key(wrapperKind, *command.wrapper));
      if (dependency != objects.end() && !dependency->second)
        return issue("server references a wrapper dropped or renamed earlier in this script");
    }
  } else if (known && !present) {
    if (command.guarded) return {};
    return issue("foreign-data object was dropped or renamed earlier in this script");
  }
  if (command.rename && *command.name == *command.rename) return {};
  if (command.action == Action::Alter && !command.rename) return {};

  Objects edits;
  std::map<Key, DeclaredRelation> remoteTables;
  auto object = present ? *found->second : CatalogObjectDefinition{
      kind, context.database, {}, *command.name, {}, wrapper ? "PostgreSQL foreign-data wrapper" : "PostgreSQL foreign server"};
  if (command.action == Action::Create) {
    if (command.wrapper && (!command.guarded || known)) object.parent = *command.wrapper;
    edits.emplace(identity, std::move(object));
  } else {
    edits.emplace(identity, std::nullopt);
    std::set<std::string> affectedServers;
    if (!wrapper) affectedServers.insert(*command.name);
    if (command.rename) {
      const auto target = key(kind, *command.rename);
      if (const auto existing = objects.find(target); existing != objects.end() && existing->second)
        return issue("a foreign-data object already has the target name");
      object.name = *command.rename;
      edits.emplace(target, std::move(object));
    }
    if (wrapper) {
      for (const auto &[id, server] : objects) {
        if (std::get<0>(id) != serverKind || std::get<1>(id).database != context.database ||
            !server || server->parent != *command.name) continue;
        if (command.rename) {
          auto renamed = *server;
          renamed.parent = *command.rename;
          edits.emplace(id, std::move(renamed));
        } else {
          affectedServers.insert(server->name);
          if (command.dropBehavior != DropBehavior::Cascade)
            return issue("dropping this wrapper also requires dropping its declared servers");
          edits.emplace(id, std::nullopt);
        }
      }
    }
    for (const auto &[id, relation] : relations) {
      if (id.database != context.database || relation.state != State::Present || !relation.table.postgresForeignServer ||
          !affectedServers.count(*relation.table.postgresForeignServer)) continue;
      if (command.rename) {
        auto renamed = relation;
        renamed.table.postgresForeignServer = *command.rename;
        remoteTables.emplace(id, std::move(renamed));
      } else if (command.dropBehavior == DropBehavior::Cascade) {
        remoteTables.emplace(id, DeclaredRelation{State::Absent, {}});
      } else {
        return issue("dropping this server also requires dropping its declared foreign tables");
      }
    }
  }

  std::size_t charge = 0, extra = 0;
  for (const auto &[id, value] : edits) {
    const auto &object = std::get<1>(id);
    charge += sizeof(id) + object.database.size() + object.name.size();
    if (value) charge += sizeof(*value) + value->database.size() + value->name.size() +
        value->parent.size() + value->detail.size();
    extra += !objects.count(id);
  }
  for (const auto &[id, value] : remoteTables) charge += relationCharge(id, value);
  if (objects.size() + extra > 4096 || charge > 8 * 1024 * 1024 - bytes)
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "foreign-data declarations exceed script context limits"};
  bytes += charge;
  if (command.action == Action::Drop && command.dropBehavior == DropBehavior::Cascade) inherited = false;
  for (auto &[id, value] : edits) putObject(id, std::move(value));
  for (auto &[id, value] : remoteTables) {
    if (transactionStart) remember(relations, relationUndo, id);
    relations.insert_or_assign(id, std::move(value));
  }
  return {};
}

std::vector<std::string> ScriptContext::matchingNamespaces(
    const NameResolutionContext &ctx, CatalogObjectKind kind, std::size_t limit,
    const NamespaceNameFilter &accept) const {
  const bool databases = kind == CatalogObjectKind::Database;
  if (!limit || (!databases && kind != CatalogObjectKind::Schema)) return {};
  if (d->dialect != Dialect::SQLServer && !ctx.olapCatalogs && !(databases && mysql(d->dialect) && !ctx.separateMySqlSchema))
    return CatalogSnapshot::matchingNamespaces(ctx, kind, limit, accept);

  std::vector<std::string> names;
  std::set<std::string> seen;
  const auto database = d->canonical(ctx.database);
  const auto eligible = [&](const std::string &name) {
    return !name.empty() && !seen.count(name) && (!accept || accept(name)) && seen.insert(name).second;
  };
  // Script-local declarations shadow both explicit and inferred entries.
  for (const auto &[key, object] : d->objects) {
    if (names.size() == limit) return names;
    if (std::get<0>(key) == kind && object && std::get<1>(key).database == database && eligible(object->name))
      names.push_back(object->name);
  }
  const auto visible = [&](const std::string &name) {
    return !d->objects.count(d->objectKey(kind, ctx, {name}, {})) && eligible(name);
  };
  for (const auto &[key, relation] : d->relations) {
    if (names.size() == limit) return names;
    if (relation.state != State::Present || (!databases && key.database != database)) continue;
    if (databases && ctx.olapCatalogs && ctx.separateMySqlSchema && ctx.database.empty() &&
        (relation.table.schema.empty() || relation.table.database == relation.table.schema)) continue;
    const auto &name = databases ? relation.table.database : relation.table.schema;
    if (visible(name)) names.push_back(name);
  }
  // Namespace hints can come from sibling snapshots while the active
  // database is loading. An invalidated script must still hide its base.
  if (d->inherited && d->base && names.size() < limit) {
    auto inherited = d->base->matchingNamespaces(ctx, kind, limit - names.size(), visible);
    names.insert(names.end(), std::make_move_iterator(inherited.begin()), std::make_move_iterator(inherited.end()));
  }
  return names;
}
std::vector<CatalogObjectDefinition>
ScriptContext::listObjects(const NameResolutionContext &ctx,CatalogObjectKind kind,std::size_t limit) const {
  return matchingObjects(ctx, kind, limit, {});
}
std::vector<CatalogObjectDefinition> ScriptContext::matchingObjects(
    const NameResolutionContext &ctx, CatalogObjectKind kind, std::size_t limit,
    const CatalogObjectNameFilter &accept) const {
  if (!limit || (kind != CatalogObjectKind::Database && !informixCatalogVisible(ctx))) return {};
  const bool account = kind == CatalogObjectKind::MySqlAccount;
  const bool postgresDatabase = d->dialect == Dialect::PostgreSQL && kind == CatalogObjectKind::Database;
  const bool global = kind == CatalogObjectKind::Role || kind == CatalogObjectKind::TableGroup ||
                      kind == CatalogObjectKind::Tablespace || account || postgresDatabase;
  // CQL index names are unique in the keyspace but disappear with their table.
  const bool tableScoped = d->objectNameScopedToTable(kind) ||
      (kind == CatalogObjectKind::Index && d->dialect == Dialect::Cassandra);
  const auto ownerKey = [&](const std::string &database, const std::string &schema, const std::string &parent) {
    if (d->dialect == Dialect::SQLServer && !parent.empty() && parent.front() == '#')
      return d->relationKey(ctx, {database, schema, parent});
    return d->visibleOwner(d->key(relationNamespace(ctx, d->dialect, database, schema), {parent}));
  };
  const auto active = d->canonical(ctx.database);
  std::vector<CatalogObjectDefinition> out;
  for (const auto &[key, object] : d->objects) {
    if (out.size() == limit) return out;
    if (std::get<0>(key) != kind || !object || (!global && std::get<1>(key).database != active)) continue;
    if (tableScoped) {
      const auto identity = ownerKey(object->database, object->schema, object->parent);
      if (identity.localTemporary != std::get<1>(key).localTemporary) continue;
      const auto owner = d->relations.find(identity);
      if (owner != d->relations.end() && owner->second.state != State::Present) continue;
    }
    if (!accept || accept(object->database, object->schema, object->name, object->parent))
      out.push_back(*object);
  }
  if (d->dialect == Dialect::Cassandra && kind == CatalogObjectKind::Schema)
    for (const auto &[name, state] : d->cqlKeyspaces) {
      if (out.size() == limit) return out;
      if (state != State::Absent && (!accept || accept(ctx.database, {}, name, {})))
        out.push_back({kind, ctx.database, {}, name, {}, "CQL keyspace"});
    }
  if (kind == CatalogObjectKind::Projection)
    for (const auto &[key, relation] : d->relations) {
      if (out.size() == limit) return out;
      if (key.database == active && relation.state == State::Present &&
          relation.table.kind == ObjectKind::Projection &&
          (!accept || accept(key.database, key.schema, relation.table.name, {})))
        out.push_back({kind, key.database, key.schema, relation.table.name, {}, "Vertica projection"});
    }
  if (out.size() == limit || !(account ? d->baseMySqlAccountsCurrent() : d->baseCurrent())) return out;
  const bool schemaBound = kind != CatalogObjectKind::Schema && !postgresDatabase && !d->pgSchemaOrigins.empty();
  const auto moves = schemaBound ? d->postgresSchemaMoves(ctx.database) : std::map<std::string, std::string>{};
  // Resolve inherited names in the script's namespace before running the
  // caller's predicate. A hidden object must not consume an exact-match slot.
  const auto visible = [&](const std::string &database, const std::string &schema,
                           const std::string &name, const std::string &parent) {
    const auto exposed = schemaBound && !schema.empty() ? d->postgresVisibleSchema(moves, database, schema) : &schema;
    if (!exposed) return false;
    if (d->dialect == Dialect::Cassandra) {
      if (kind == CatalogObjectKind::Schema ? d->cqlKeyspaces.count(name) != 0 : d->cqlShadowsBase(*exposed))
        return false;
    }
    if (tableScoped && !d->inheritsRelationObjects(ownerKey(database, *exposed, parent))) return false;
    if (kind == CatalogObjectKind::Projection) {
      if (d->relations.count(d->key(relationNamespace(ctx, d->dialect, database, *exposed), {name}))) return false;
    } else if (!d->objects.empty()) {
      const auto scope = relationNamespace(ctx, d->dialect, database, *exposed);
      const auto identity = d->objectKey(kind, scope, {name}, parent);
      if (d->objects.count(identity) ||
          (!exposed->empty() && d->h2SchemaState(std::get<1>(identity)) != State::Unknown)) return false;
    }
    return !accept || accept(database, *exposed, name, parent);
  };
  appendInherited(out, d->base->matchingObjects(ctx, kind, limit - out.size(), visible), moves, limit);
  return out;
}
bool ScriptContext::cockroachIndexRemoved(const NameResolutionContext &ctx,
    const std::vector<std::string> &table, std::string_view index) const {
  if (!d->cockroachIndexes || table.empty() || index.empty()) return false;
  const auto owner = d->key(ctx, table);
  const Key identity{owner.database, owner.schema, std::string(index)};
  const auto found = d->objects.find({CatalogObjectKind::Index, identity, owner.name});
  return found != d->objects.end() && !found->second;
}
std::optional<InspectionKind> ScriptContext::dorisIndexPolicyKind(std::string_view name) const {
  const auto it = d->dorisPolicies.find(detail::dorisPolicyKey(name));
  if (it != d->dorisPolicies.end())
    return it->second.certain ? it->second.kind : std::optional<InspectionKind>{};
  return d->baseCurrent() ? d->base->dorisIndexPolicyKind(name) : std::nullopt;
}

bool ScriptContext::dorisIndexPolicyRemoved(std::string_view name) const {
  const auto it = d->dorisPolicies.find(detail::dorisPolicyKey(name));
  if (it != d->dorisPolicies.end()) return !it->second.kind;
  return d->baseCurrent() && d->base->dorisIndexPolicyRemoved(name);
}

std::vector<std::string> ScriptContext::listDorisIndexPolicies(InspectionKind kind, std::size_t limit) const {
  std::vector<std::string> out;
  if (!limit || !dorisIndexPolicyListing(kind)) return out;
  for (const auto &item : d->dorisPolicies) {
    if (item.second.kind != kind) continue;
    out.push_back(item.second.name);
    if (out.size() == limit) return out;
  }
  if (d->baseCurrent()) {
    const auto room = limit - out.size();
    const auto extra = std::min(d->dorisPolicies.size(), std::numeric_limits<std::size_t>::max() - room);
    for (const auto &candidate : d->base->listDorisIndexPolicies(kind, room + extra)) {
      if (d->dorisPolicies.count(detail::dorisPolicyKey(candidate))) continue;
      out.push_back(candidate);
      if (out.size() == limit) break;
    }
  }
  return out;
}

// Server objects outlive USE / SWITCH and cannot be rolled back by a
// transaction on the current database. Store only names and dependencies,
// never the property values or a pointer into the preceding compilation.
std::optional<Diagnostic> ScriptContext::observeDorisPolicy(const ModelStatement &q, SqlExtension extension) {
  if (d->dialect != Dialect::MySQL || !q.dorisIndexPolicy ||
      !q.dorisIndexPolicy->validFor(q.kind, extension))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的倒排索引组件操作"};
  const auto &policy = *q.dorisIndexPolicy;
  const auto key = detail::dorisPolicyKey(policy.name);
  if (key.empty()) return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "组件名称不能为空"};
  const auto previous = dorisIndexPolicyKind(key);
  // IF NOT EXISTS establishes presence but does not prove which kind
  // already owned the name. Keep completion hints separate from binding.
  bool present = previous.has_value();
  if (!present) for (const auto *layer = this; layer; ) {
    const auto local = layer->d->dorisPolicies.find(key);
    if (local != layer->d->dorisPolicies.end()) {
      present = local->second.kind.has_value();
      break;
    }
    layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
  }
  const bool removed = !previous && dorisIndexPolicyRemoved(key);
  Impl::DorisPolicyEntry next;
  next.bytes = key.size();
  if (q.kind == StatementKind::DorisDropIndexPolicy) {
    if (previous && *previous != policy.listing)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.kindRange, "删除的组件类型与已有定义不一致"};
    if (removed && !policy.guarded)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "该倒排索引组件已在脚本中删除"};
    // A nearer DROP or replacement shadows dependencies from an outer script.
    std::unordered_set<std::string> shadowed;
    for (const auto *layer = this; layer; ) {
      for (const auto &[owner, entry] : layer->d->dorisPolicies) {
        if (!shadowed.insert(owner).second) continue;
        if (entry.dependencies.count(key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange,
                            "该组件仍由脚本中的分析器或规范化器引用"};
      }
      layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
    }
  } else {
    if (present) {
      if (policy.guarded) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, policy.nameRange, "服务器中已有同名倒排索引组件"};
    }
    // A conditional create against an unknown registry could be a no-op.
    // Offer its name but do not ascribe a new pipeline to an existing object.
    next.kind = policy.listing;
    next.name = policy.name;
    next.bytes += next.name.size();
    next.certain = !policy.guarded || removed;
    if (next.certain) for (const auto &ref : policy.references) {
      auto target = detail::dorisPolicyKey(ref.name);
      if (detail::dorisBuiltinName(target, ref.listing)) continue;
      if (next.dependencies.insert(target).second) next.bytes += target.size() + sizeof(std::string);
    }
  }
  const auto found = d->dorisPolicies.find(key);
  const auto used = d->dorisPolicyBytes - (found == d->dorisPolicies.end() ? 0 : found->second.bytes);
  if (next.bytes > 1024 * 1024 - used || (found == d->dorisPolicies.end() && d->dorisPolicies.size() >= 1024))
    return Diagnostic{DiagnosticCode::ResourceLimit, policy.nameRange, "脚本中的倒排索引组件超过限制"};
  d->dorisPolicyBytes = used + next.bytes;
  d->dorisPolicies.insert_or_assign(key, std::move(next));
  return {};
}

std::vector<std::string> ScriptContext::listTableIndexes(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Index, limit, {});
}
std::vector<std::string> ScriptContext::listTableStatistics(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Statistic, limit, {});
}
std::vector<std::string> ScriptContext::matchingTableObjects(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, CatalogObjectKind type, std::size_t limit,
    const TableObjectNameFilter &accept) const {
  if (type != CatalogObjectKind::Index && type != CatalogObjectKind::Statistic) return {};
  if (!limit || name.empty() || (ctx.db2SchemaUnknown && name.size() == 1)) return {};
  if (!sqlServerOwners(ctx, name).empty()) {
    const auto table = findTable(ctx, name);
    if (!table || table->schema.empty()) return {};
    return matchingTableObjects(ctx, {table->schema, name.front()}, type, limit, accept);
  }
  const auto key = d->visibleOwner(d->relationKey(ctx, name));
  const auto declared = d->relations.find(key);
  if (declared != d->relations.end() && declared->second.state != State::Present) return {};
  std::vector<std::string> out;
  const auto table = findTable(ctx, name);
  const bool index = type == CatalogObjectKind::Index;
  const bool eligible = table
      ? table->kind == ObjectKind::Table || d->dialect == Dialect::SQLServer ||
        (table->kind == ObjectKind::MaterializedView && (d->cockroachIndexes || (d->olapIndexes && index)))
      : index && (d->cockroachIndexes || d->olapIndexes);
  const auto owner = relationNamespace(ctx, d->dialect, table ? table->database : key.database,
                                       table ? table->schema : key.schema);
  const auto &ownerName = table ? table->name : key.name;
  const auto canonicalOwner = d->canonical(ownerName);
  const auto ownerKey = d->key(owner, {ownerName});
  bool shadows = false;
  for (const auto &[entry, object] : d->objects) {
    const auto &[kind, objectKey, parent] = entry;
    if (kind != type || objectKey.database != ownerKey.database || objectKey.schema != ownerKey.schema ||
        objectKey.localTemporary != key.localTemporary || (!parent.empty() && parent != canonicalOwner)) continue;
    shadows = true;
    if (eligible && object && d->canonical(object->parent) == canonicalOwner && (!accept || accept(object->name))) {
      out.push_back(object->name);
      if (out.size() == limit) return out;
    }
  }
  if (!d->inheritsRelationObjects(key) || !d->baseCurrent()) return out;
  const auto from = d->pgSchemaOrigins.empty() ? std::optional<std::vector<std::string>>{name}
                                              : d->postgresPhysicalName(key, name);
  if (!from) return out;
  // Do not spend the caller's exact/prefix budget on a dropped or replaced
  // name. A replacement has already been offered from the script overlay.
  TableObjectNameFilter visible;
  if (shadows)
    visible = [&](const std::string &candidate) {
      return !d->objects.count(d->objectKey(type, owner, {candidate}, ownerName)) &&
             (!accept || accept(candidate));
    };
  auto cached = d->base->matchingTableObjects(ctx, *from, type, limit - out.size(), shadows ? visible : accept);
  if (out.empty()) return cached;
  out.insert(out.end(), std::make_move_iterator(cached.begin()), std::make_move_iterator(cached.end()));
  return out;
}
std::vector<std::string> ScriptContext::tableIndexKeys(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::string_view index) const {
  if (name.empty() || index.empty() || (ctx.db2SchemaUnknown && name.size() == 1)) return {};
  if (!sqlServerOwners(ctx, name).empty()) {
    const auto table = findTable(ctx, name);
    if (!table || table->schema.empty()) return {};
    return tableIndexKeys(ctx, {table->schema, name.front()}, index);
  }
  const auto key = d->visibleOwner(d->relationKey(ctx, name));
  const auto declared = d->relations.find(key);
  if (declared != d->relations.end() && declared->second.state != State::Present) return {};
  const auto table = findTable(ctx, name);
  if (!table && !d->cockroachIndexes && !d->olapIndexes) return {};
  const auto owner = relationNamespace(ctx, d->dialect, table ? table->database : key.database,
                                       table ? table->schema : key.schema);
  const auto &ownerName = table ? table->name : key.name;
  const auto found = d->objects.find(d->objectKey(CatalogObjectKind::Index, owner, {std::string(index)}, ownerName));
  if (found != d->objects.end()) {
    if (!found->second || d->canonical(found->second->parent) != d->canonical(ownerName)) return {};
    return found->second->indexKeys;
  }
  if (!d->inheritsRelationObjects(key) || !d->baseCurrent()) return {};
  if (d->pgSchemaOrigins.empty()) return d->base->tableIndexKeys(ctx, name, index);
  if (const auto from = d->postgresPhysicalName(key, name)) return d->base->tableIndexKeys(ctx, *from, index);
  return {};
}
std::vector<TableDefinition>
ScriptContext::listRelations(const NameResolutionContext &ctx,
                             std::size_t limit) const {
  return matchingRelations(ctx,limit,{});
}
std::vector<TableDefinition>
ScriptContext::completionRelations(const NameResolutionContext &ctx, std::size_t limit,
                                   const RelationNameFilter &accept) const {
  // current() is true even for a DROP tombstone. Never bypass the normal
  // shadowing rules if there is any local catalog state. A non-inherited
  // scope represents an unknown namespace or transaction boundary.
  if (!mysql(d->dialect) || !d->inherited || !d->base || current() || ctx.database.empty())
    return matchingRelations(ctx, limit, accept);
  // A SELECT before FROM should not make a warm Doris name cache disappear.
  // Catalog switches can leave the active database unknown and a REFRESH
  // may invalidate cached names even without creating a local declaration.
  if (ctx.olapCatalogs) {
    if ((ctx.separateMySqlSchema && ctx.schema.empty()) ||
        d->olapRefreshOverflow || !d->olapRefreshes.empty())
      return matchingRelations(ctx, limit, accept);
  } else if (ctx.separateMySqlSchema) {
    return matchingRelations(ctx, limit, accept);
  }
  return d->base->matchingRelations(ctx, limit, accept);
}
std::vector<TableDefinition>
ScriptContext::matchingRelations(const NameResolutionContext &ctx,std::size_t limit,
                                 const RelationNameFilter &accept) const {
  if (!informixCatalogVisible(ctx)) return {};
  const auto moves = d->postgresSchemaMoves(ctx.database);
  const auto visible=[&](const std::string &database,const std::string &schema,
                         const std::string &name, ObjectKind kind) {
    const auto exposed = d->pgSchemaOrigins.empty() ? &schema
        : d->postgresVisibleSchema(moves, database, schema);
    if (!exposed || d->cqlShadowsBase(*exposed)) return false;
    if (d->relations.empty() && d->dialect != Dialect::CouchbaseSql && d->dialect != Dialect::H2)
      return !accept || accept(database, *exposed, name, kind);
    const auto key = d->dialect == Dialect::SQLServer && !name.empty() && name.front() == '#'
        ? d->relationKey(ctx, {database, *exposed, name})
        : d->key(relationNamespace(ctx, d->dialect, database, *exposed), {name});
    if (d->relations.count(key) || d->couchbaseShadowsBase(key) ||
        d->h2SchemaState(key) != State::Unknown) return false;
    if (d->layeredRelation(key)) {
      auto local = key;
      local.localTemporary = true;
      const auto own = d->relations.find(local);
      if (own != d->relations.end() && own->second.state == State::Present) return false;
    }
    return !accept || accept(database, *exposed, name, kind);
  };
  // A capped catalog scan must not hide declarations made by the script
  // itself. Run local filters first: completion filters can have their own
  // exact/prefix quotas, so reserving space after scanning is too late.
  std::vector<TableDefinition> out;
  const auto database = d->canonical(ctx.database);
  if (d->mysqlTemporaryLayers && d->baseCurrent() && dynamic_cast<const ScriptContext *>(d->base)) {
    // A nested script can drop a temporary table declared by its parent.
    // Asking the parent for its visible rows would return the now-hidden
    // temporary shape and omit the permanent one. Resolve both layers from
    // the child's viewpoint before consuming any completion quota.
    for (const auto *layer = d.get(); layer;) {
      for (const auto &[identity, declaration] : layer->relations) {
        if (out.size() >= limit) return out;
        if (identity.database != database || declaration.state != State::Present) continue;
        const auto active = d->visibleOwner(identity);
        if (identity.localTemporary != active.localTemporary ||
            d->scopedRelation(identity, active.localTemporary) != &declaration) continue;
        const auto &table = declaration.table;
        if (!accept || accept(table.database, table.schema, table.name, table.kind)) out.push_back(table);
      }
      const auto *parent = layer->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->base) : nullptr;
      layer = parent && parent->d->dialect == d->dialect ? parent->d.get() : nullptr;
    }
    if (const auto *base = d->unscopedBaseCatalog(); base && out.size() < limit) {
      const auto inherited = [&](const auto &db, const auto &schema, const auto &name, ObjectKind kind) {
        const auto identity = d->key(relationNamespace(ctx, d->dialect, db, schema), {name});
        return !d->scopedRelation(identity, false) && !d->visibleOwner(identity).localTemporary &&
               (!accept || accept(db, schema, name, kind));
      };
      appendInherited(out, base->matchingRelations(ctx, limit - out.size(), inherited), moves, limit);
    }
    return out;
  }
  const bool tempdb = d->dialect == Dialect::SQLServer && fold(database) == "tempdb";
  const bool currentSqlServer = d->dialect == Dialect::SQLServer &&
      (database == d->canonical(d->currentSqlServerDatabase()) || (tempdb && fold(d->currentSqlServerDatabase()) == "tempdb"));
  for (const auto &entry : d->relations) {
    if (out.size() >= limit) break;
    if (entry.second.state != State::Present) continue;
    const auto &table = entry.second.table;
    // Complete session tables without inserting "tempdb.dbo." in ordinary
    // FROM lists. Only an external tempdb lookup needs the physical schema.
    if ((currentSqlServer || tempdb) && table.sessionTemporary) {
      const auto &schema = currentSqlServer ? ctx.schema : table.schema;
      if (!accept || accept(ctx.database, schema, table.name, table.kind)) {
        out.push_back(table);
        out.back().database = ctx.database;
        out.back().schema = schema;
      }
      continue;
    }
    if (entry.first.database != database) continue;
    if (d->layeredRelation(entry.first) && !entry.first.localTemporary)
      if (const auto *local = d->scopedRelation(entry.first, true);
          local && local->state == State::Present) continue;
    if (!accept || accept(table.database, table.schema, table.name, table.kind)) out.push_back(table);
  }
  if (out.size() < limit && d->baseCurrent()) {
    appendInherited(out, d->base->matchingRelations(ctx, limit - out.size(), visible), moves, limit);
  }
  return out;
}
Key ScriptContext::Impl::duckDbMacroKey(const NameResolutionContext &context,
                                        const std::vector<std::string> &name, bool temporary) {
  const auto &database = name.size() == 3 ? name.front() : context.database;
  const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
  return {temporary ? "temp" : fold(database.empty() ? "memory" : database),
          fold(temporary && name.size() == 1 ? "main" : (schema.empty() ? "main" : schema)),
          fold(name.back())};
}
std::vector<Key> ScriptContext::Impl::duckDbMacroKeys(const NameResolutionContext &context,
                                                       const std::vector<std::string> &name) {
  if (name.empty() || name.size() > 3) return {};
  std::vector<Key> keys;
  if (name.size() == 1 || (name.size() == 2 && fold(name.front()) == "main"))
    keys.push_back(duckDbMacroKey(context, name, true));
  keys.push_back(duckDbMacroKey(context, name));
  return keys;
}
std::shared_ptr<const RoutineDefinition>
ScriptContext::Impl::exactDuckDbMacro(const DuckDbMacroKey &key) const {
  for (const auto *scope = this; scope;) {
    const auto found = scope->duckDbMacros.find(key);
    if (found != scope->duckDbMacros.end()) return found->second;
    const auto *parent = scope->inherited ? dynamic_cast<const ScriptContext *>(scope->base) : nullptr;
    scope = parent ? parent->d.get() : nullptr;
  }
  return {};
}
std::shared_ptr<const RoutineDefinition>
ScriptContext::duckDbMacro(const NameResolutionContext &context,
                          const std::vector<std::string> &name, bool table) const {
  for (const auto &key : Impl::duckDbMacroKeys(context, name))
    if (auto definition = d->exactDuckDbMacro({key, table})) return definition;
  return {};
}
std::optional<Diagnostic>
ScriptContext::Impl::observeDuckDbMacro(const ModelProgram &program, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &macro = *ddl.duckDbMacro;
  if (ddl.name.empty() || ddl.name.size() > 3) return {};
  const auto budget = [&] {
    return Diagnostic{DiagnosticCode::ResourceLimit, query.origin, "script macro context exceeds its budget"};
  };
  const auto publish = [&](DuckDbMacroKey key, std::shared_ptr<const RoutineDefinition> definition, std::size_t charge) {
    if (transactionStart) remember(duckDbMacros, duckDbMacroUndo, key);
    bytes += charge;
    duckDbMacros.insert_or_assign(std::move(key), std::move(definition));
  };
  if (query.kind == StatementKind::Drop) {
    const auto keys = duckDbMacroKeys(query.context, ddl.name);
    // Without TABLE, DuckDB attempts the scalar namespace before the table namespace.
    for (bool table : {false, true}) {
      if (macro.table && !table) continue;
      for (const auto &key : keys) {
        if (!exactDuckDbMacro({key, table})) continue;
        const auto charge = sizeof(DuckDbMacroKey) + key.database.size() + key.schema.size() + key.name.size();
        if (charge > 8 * 1024 * 1024 - bytes) return budget();
        publish({key, table}, {}, charge);
        return {};
      }
    }
    return {};
  }
  if (query.kind != StatementKind::Create || ddl.ifNotExists) return {};
  const auto key = duckDbMacroKey(query.context, ddl.name, ddl.temporary);
  const DuckDbMacroKey identity{key, macro.table};
  if (!ddl.orReplace && exactDuckDbMacro(identity))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "macro already created in this script"};
  auto definition = std::make_shared<RoutineDefinition>();
  definition->database = key.database;
  definition->schema = key.schema;
  definition->name = ddl.name.back();
  definition->kind = macro.table ? RoutineKind::TableFunction : RoutineKind::Scalar;
  auto parameters = std::make_shared<std::vector<RoutineFormalParameter>>();
  std::size_t charge = sizeof(*definition) + sizeof(identity) +
      2 * (key.database.size() + key.schema.size() + key.name.size());
  for (const auto &parameter : macro.parameters) {
    auto &formal = parameters->emplace_back();
    formal.name = parameter.name;
    if (parameter.type && !parameter.type->name.empty()) formal.typeName = parameter.type->name.back();
    formal.hasDefault = parameter.defaultValue != 0;
    definition->minArguments += !formal.hasDefault;
    charge += sizeof(formal) + formal.name.size() + formal.typeName.size();
  }
  definition->maxArguments = parameters->size();
  definition->parameters = std::move(parameters);
  if (macro.table && query.source && query.source <= program.queries.size()) {
    const auto &body = program.queries[query.source - 1];
    auto shape = std::make_shared<TableDefinition>();
    std::set<std::string> aliases;
    if (!body.setOperation && !body.valuesQuery)
      for (const auto &projection : body.projections) {
        const auto &expression = body.expressions.at(projection.expression);
        if (projection.alias.empty() || projection.implicitAlias ||
            projection.duckDbExpanded || expression.kind == ExprKind::Star ||
            !aliases.insert(fold(projection.alias)).second) break;
        shape->columns.push_back({projection.alias, ValueType::Unknown});
      }
    if (!shape->columns.empty() && shape->columns.size() == body.projections.size()) {
      for (const auto &column : shape->columns) charge += sizeof(column) + column.name.size();
      definition->tableResult = std::move(shape);
    }
  }
  if ((!duckDbMacros.count(identity) && duckDbMacros.size() >= 1024) || charge > 8 * 1024 * 1024 - bytes)
    return budget();
  publish(identity, std::move(definition), charge);
  return {};
}
std::vector<PackageVariableDefinition> ScriptContext::findEdbPackageVariables(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (d->dialect != Dialect::PostgreSQL || name.empty() || name.size() > 2) return {};
  const auto package = d->packages.find(d->key(ctx, name));
  if (package != d->packages.end()) return package->second.variables;
  return d->baseCurrent() ? d->base->findEdbPackageVariables(ctx, name) : std::vector<PackageVariableDefinition>{};
}

std::vector<PackageTypeDefinition> ScriptContext::findEdbPackageTypes(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (d->dialect != Dialect::PostgreSQL || name.empty() || name.size() > 2) return {};
  const auto package = d->packages.find(d->key(ctx, name));
  if (package != d->packages.end()) return package->second.types;
  return d->baseCurrent() ? d->base->findEdbPackageTypes(ctx, name) : std::vector<PackageTypeDefinition>{};
}

std::vector<RoutineDefinition>
ScriptContext::findRoutines(const NameResolutionContext &ctx,
                            const std::vector<std::string> &name,
                            bool procedure) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (d->dialect == Dialect::PostgreSQL && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRoutines(ctx, name.front(), procedure);
  if (d->dialect == Dialect::Db2 && name.size() == 1) {
    std::vector<RoutineDefinition> routines;
    if (!routineLookupComplete(ctx, name, procedure)) return routines;
    const auto append = [&](const std::string &schema) {
      auto qualified = findRoutines(ctx, {schema, name.front()}, procedure);
      routines.insert(routines.end(), std::make_move_iterator(qualified.begin()),
                      std::make_move_iterator(qualified.end()));
    };
    const auto &path = *ctx.db2RoutinePath;
    if (std::find(path.begin(), path.end(), "SYSIBM") == path.end()) append("SYSIBM");
    for (const auto &schema : path) append(schema);
    return routines;
  }
  const auto key = d->key(ctx, name);
  auto out = std::vector<RoutineDefinition>{};
  if (d->h2SchemaState(key) == State::Unknown && d->baseCurrent()) {
    if (d->pgSchemaOrigins.empty()) out = d->base->findRoutines(ctx, name, procedure);
    else if (const auto physical = d->postgresPhysicalName(key, name)) {
      out = d->base->findRoutines(ctx, *physical, procedure);
      if (*physical != name)
        for (auto &routine : out) routine.schema = key.schema;
    }
  }
  const auto replacements = d->postgresReplacements(procedure, &key);
  out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &item) {
    return replacements.hides(item, item.schema) ||
           d->oracleSignatureStale(item.database, item.schema, item.packageName, item.name, item.procedure);
  }), out.end());
  for (std::size_t index = 0; index < d->routines.size(); ++index) {
    const auto &routine = d->routines[index];
    const auto schema = d->postgresRoutineSchema(index);
    if (!schema) continue;
    if (routine.procedure == procedure &&
        (routine.packageName.empty()
          ? d->canonical(routine.database) == key.database && d->canonical(std::string(*schema)) == key.schema &&
            (mysql(d->dialect) ? fold(routine.name) == fold(key.name) : relationNameEquals(routine.name, key.name))
          : oraclePackagedRoutineMatches(ctx, routine, name))) {
      if (d->dialect == Dialect::SQLServer) out.clear();
      if (routine.dropped || replacements.hides(routine, *schema, index + 1)) continue;
      out.push_back(routine);
      if (out.back().schema != *schema) out.back().schema = *schema;
    }
  }
  if ((d->dialect == Dialect::Oracle || ctx.edbCompatibility) && name.size() >= 2 && name.size() <= 3) {
    const auto &owner = name.size() == 3 ? name.front() : ctx.schema;
    const auto package = d->packages.find(d->packageKey(ctx.database, owner, name[name.size() - 2]));
    if (package != d->packages.end()) {
      out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &item) {
        return oraclePackagedRoutineMatches(ctx, item, name);
      }), out.end());
      if (!d->staleOracleSignatures.count({package->first, OracleRoutineObject::Package}))
        for (const auto &item : package->second.routines)
          if (item.procedure == procedure && item.name == name.back()) out.push_back(item);
    }
  }
  return out;
}
bool ScriptContext::routineLookupComplete(const NameResolutionContext &ctx,
                                          const std::vector<std::string> &name,
                                          bool procedure) const {
  if (!informixCatalogVisible(ctx)) return false;
  if (d->dialect == Dialect::PostgreSQL && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown)) {
    const auto owners = ctx.postgresRoutinePath();
    if (owners.empty()) return false;
    for (const auto &owner : owners) {
      const std::vector<std::string> qualified{owner, name.front()};
      const auto physical = d->postgresPhysicalName(d->key(ctx, qualified), qualified);
      if (physical && (!d->baseCurrent() || !d->base->routineLookupComplete(ctx, *physical, procedure)))
        return false;
    }
    // A missing unqualified function can still be a built-in.
    return procedure || !findRoutines(ctx, name, false).empty();
  }
  if (d->dialect == Dialect::Db2 && name.size() == 1) {
    if (!ctx.db2RoutinePath || !d->baseCurrent() ||
        (!procedure && builtinOperator(Dialect::Db2, name, {}, 0))) return false;
    const auto verified = [&](const std::string &schema) {
      return d->base->routineLookupComplete(ctx, {schema, name.front()}, procedure);
    };
    const auto &path = *ctx.db2RoutinePath;
    return verified("SYSIBM") && std::all_of(path.begin(), path.end(), [&](const auto &schema) {
      return schema == "SYSIBM" || verified(schema);
    });
  }
  if (ctx.olapCatalogs && ((ctx.separateMySqlSchema && ctx.schema.empty() && name.size() == 1) ||
      d->olapRefreshed(ctx, name, Impl::OlapEvidence::Routines))) return false;
  if (d->dialect == Dialect::H2 && d->h2SchemaState(d->key(ctx, name)) != State::Unknown)
    return true;
  if (!findRoutines(ctx, name, procedure).empty())
    return true;
  if (d->dialect == Dialect::SQLServer) {
    const auto key = d->key(ctx, name);
    for (const auto &entry : d->routines)
      if (entry.dropped && entry.procedure == procedure && entry.database == key.database &&
          entry.schema == key.schema && relationNameEquals(entry.name, key.name)) return true;
  }
  if (d->dialect == Dialect::Oracle && !name.empty() && name.size() <= 3) {
    const auto schema = name.size() == 2 ? name.front() : ctx.schema;
    if (name.size() <= 2 && d->oracleSignatureStale(ctx.database, schema, {}, name.back(), procedure))
      return false;
    const auto owner = name.size() == 3 ? name.front() : ctx.schema;
    if (name.size() >= 2 &&
        d->oracleSignatureStale(ctx.database, owner, name[name.size() - 2], name.back(), procedure))
      return false;
  }
  if ((d->dialect == Dialect::Oracle || ctx.edbCompatibility) && name.size() == 3 &&
      d->packages.count(d->packageKey(ctx.database, name[0], name[1])))
    return true;
  if (!d->pgSchemaOrigins.empty() && !name.empty()) {
    const auto physical = d->postgresPhysicalName(d->key(ctx, name), name);
    return !physical || (d->baseCurrent() && d->base->routineLookupComplete(ctx, *physical, procedure));
  }
  return d->baseCurrent() &&
         d->base->routineLookupComplete(ctx, name, procedure);
}
std::vector<RoutineDefinition>
ScriptContext::listRoutines(const NameResolutionContext &ctx, bool procedure,
                            std::size_t limit) const {
  return matchingRoutines(ctx,procedure,limit,{});
}
std::vector<RoutineDefinition>
ScriptContext::matchingRoutines(const NameResolutionContext &ctx,bool procedure,std::size_t limit,
                                const RoutineNameFilter &accept) const {
  if (!informixCatalogVisible(ctx)) return {};
  if (!limit) return {};
  const auto replacements = d->postgresReplacements(procedure);
  const auto moves = d->postgresSchemaMoves(ctx.database);
  std::map<Key, const RoutineDefinition *> latest;
  if (d->dialect == Dialect::SQLServer)
    for (const auto &routine : d->routines)
      if (routine.procedure == procedure)
        latest[d->key(ctx, {routine.database, routine.schema, routine.name})] = &routine;
  std::vector<RoutineDefinition> out;
  if (!procedure) {
    const auto database = fold(ctx.database.empty() ? "memory" : ctx.database);
    for (const auto &[identity, macro] : d->duckDbMacros) {
      if (out.size() >= limit) break;
      const auto &key = identity.first;
      if (!macro || (key.database != database && key.database != "temp") ||
          (accept && !accept(database, macro->schema, {}, macro->name))) continue;
      out.push_back(*macro);
      out.back().database = ctx.database;
    }
  }
  const auto append = [&](const auto &routines) {
    for (const auto &routine : routines) {
      if (out.size() >= limit) break;
      if (routine.procedure == procedure && relationNameEquals(routine.database, ctx.database) &&
          (!accept || accept(routine.database, routine.schema, routine.packageName, routine.name)))
        out.push_back(routine);
    }
  };
  for (std::size_t index = 0; index < d->routines.size() && out.size() < limit; ++index) {
    const auto &routine = d->routines[index];
    const auto schema = d->postgresRoutineSchema(index);
    if (routine.dropped || (!latest.empty() && routine.procedure == procedure &&
        latest.at(d->key(ctx, {routine.database, routine.schema, routine.name})) != &routine)) continue;
    if (schema && routine.procedure == procedure && relationNameEquals(routine.database, ctx.database) &&
        !replacements.hides(routine, *schema, index + 1) &&
        (!accept || accept(routine.database, std::string(*schema), routine.packageName, routine.name))) {
      out.push_back(routine);
      if (out.back().schema != *schema) out.back().schema = *schema;
    }
  }
  for (const auto &package : d->packages) {
    if (out.size() >= limit) break;
    if (!d->staleOracleSignatures.count({package.first, OracleRoutineObject::Package}))
      append(package.second.routines);
  }
  if (out.size() < limit && d->baseCurrent()) {
    const auto visible = [&](const auto &database, const auto &schema, const auto &package, const auto &name) {
      const auto exposed = d->pgSchemaOrigins.empty() ? &schema
          : d->postgresVisibleSchema(moves, database, schema);
      if (d->dialect == Dialect::H2 && d->h2SchemaState(d->key(ctx, {database, schema, name})) != State::Unknown)
        return false;
      if (!latest.empty() && latest.count(d->key(ctx, {database, schema, name}))) return false;
      return exposed && (package.empty() || !d->packages.count(d->packageKey(database, *exposed, package))) &&
             !d->oracleSignatureStale(database, schema, package, name, procedure) &&
             (!accept || accept(database, *exposed, package, name));
    };
    // A name-only filter cannot distinguish overloads. Allow one extra
    // inherited descriptor per replaced signature, then filter by identity
    // before charging the visible completion budget.
    const auto remaining = limit - out.size();
    const auto extra = std::min(replacements.count, std::numeric_limits<std::size_t>::max() - remaining);
    auto cached = d->base->matchingRoutines(ctx, procedure, remaining + extra, visible);
    if (extra) {
      cached.erase(std::remove_if(cached.begin(), cached.end(), [&](const auto &item) {
        const auto schema = d->postgresVisibleSchema(moves, item.database, item.schema);
        return !schema || replacements.hides(item, *schema);
      }), cached.end());
    }
    appendInherited(out, std::move(cached), moves, limit);
  }
  return out;
}
std::optional<Diagnostic>
ScriptContext::declareRoutine(const std::vector<std::string> &name,
                              RoutineDefinition definition,
                              SourceRange origin, bool ifNotExists) {
  return declareRoutineImpl(name, std::move(definition), origin, ifNotExists, false);
}
std::optional<Diagnostic>
ScriptContext::declareRoutineImpl(const std::vector<std::string> &name, RoutineDefinition definition,
                                  SourceRange origin, bool ifNotExists, bool replaceFunction) {
  if(definition.kind==RoutineKind::Unknown)
    definition.kind=definition.procedure?RoutineKind::Procedure:RoutineKind::Scalar;
  if (name.empty() || name.size() > 3) {
    invalidate();
    return {};
  }
  auto target = name;
  if (d->dialect == Dialect::PostgreSQL && name.size() == 1 &&
      (d->pgEffectivePath.entries || d->pgEffectivePath.unknown || d->pgEffectivePrincipalUnknown)) {
    // CREATE uses the current creation namespace, not the editor's original
    // owner or the first implicit lookup namespace (pg_catalog).
    const auto current = namesAtStatement(d->names);
    if (current.schema.empty()) return {};
    target.insert(target.begin(), current.schema);
  }
  if (ifNotExists) {
    // A guarded declaration may leave an existing signature unchanged.
    if (!findRoutines(d->names, target, definition.procedure).empty() ||
        !routineLookupComplete(d->names, target, definition.procedure))
      return {};
  }
  auto key = d->key(d->names, target);
  definition.database = key.database;
  definition.schema = key.schema;
  definition.name = name.back();
  return d->recordRoutine(std::move(definition), false, origin, replaceFunction);
}
std::optional<Diagnostic> ScriptContext::observe(const RoutineCompilation &routine) {
  if (d->babelfishEstimatedPlan) return {};
  const auto &ast = routine.ast;
  if (ast.oraclePackageBody || ast.mysqlEvent || ast.mySqlTrigger || ast.damengTrigger ||
      ast.sqlServerTrigger || (ast.firebirdModule && ast.firebirdModule->trigger)) {
    if ((ast.oraclePackageBody && !ast.edbSpl) || ast.damengTrigger)
      d->oracleTransaction = Impl::OracleTransaction::Current;
    return {};
  }
  if (!ast.anonymousBlock) {
    auto signature = routineSignature(ast);
    if (ast.sqlServerInlineTable) signature.tableResult = routine.model.sqlServerInlineResult;
    const bool replace = ast.action == RoutineDefinitionAction::CreateOrReplace;
    const bool replaceFunction = replace && ast.function && postgresRoutineIdentities(ast.dialect, ast.extension);
    auto result = declareRoutineImpl(ast.name, std::move(signature), ast.origin,
                                     ast.ifNotExists && !replace, replaceFunction);
    if (!result && d->dialect == Dialect::Oracle)
      d->oracleTransaction = Impl::OracleTransaction::Current;
    return result;
  }
  // An anonymous block executes now. A routine definition only declares a name.
  for (const auto &node : routine.model.nodes) {
    if (node.syntax.dynamicSqlArguments || node.syntax.oracleDynamicSql || node.syntax.firebirdDynamicSql ||
        std::any_of(node.code.queries.begin(), node.code.queries.end(),
                    [](const auto &query) {
                      return query.kind == StatementKind::Call ||
                          (query.firebirdSession && std::holds_alternative<FirebirdSessionReset>(query.firebirdSession->action));
                    })) {
      invalidate();
      return {};
    }
    for (const auto &query : node.code.queries) {
      if (!query.firebirdSession) continue;
      // Runtime control flow can select a different setting.
      if (std::holds_alternative<FirebirdTimeZoneSetting>(query.firebirdSession->action))
        d->names.firebirdTimeZone.reset();
      else
        d->names.firebirdDecFloat = {};
    }
  }
  return {};
}
namespace {
std::optional<Diagnostic> checkPreparedCall(const ModelStatement &statement, bool allocated,
                                                    bool known, std::optional<std::size_t> parameters) {
  const auto &command = *statement.prepared;
  if (known && !allocated)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin,
                      "prepared statement is not allocated: " + command.name};
  if (command.action == PreparedAction::Execute && parameters && *parameters != command.arguments.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin,
                      "EXECUTE argument count does not match the prepared statement"};
  return {};
}
}
const SqlType *ScriptContext::ydbParameterType(std::string_view name) const {
  const auto found = d->ydbParameters.find(name);
  if (found != d->ydbParameters.end()) return &found->second;
  const auto *parent = dynamic_cast<const ScriptContext *>(d->base);
  return parent ? parent->ydbParameterType(name) : nullptr;
}

std::optional<State> ScriptContext::Impl::couchbaseScopeState(const Key &scopeKey) const {
  for (const auto *catalog = this; catalog;) {
    if (const auto scope = catalog->couchbaseScopes.find(scopeKey); scope != catalog->couchbaseScopes.end())
      return scope->second;
    const auto *parent = catalog->inherited ? dynamic_cast<const ScriptContext *>(catalog->base) : nullptr;
    catalog = parent && parent->d->dialect == Dialect::CouchbaseSql ? parent->d.get() : nullptr;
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
    scope = parent && parent->d->dialect == Dialect::Cassandra ? parent->d.get() : nullptr;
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
  for (const auto &column : ddl.definitions) table.columns.push_back(declaredColumn(column, Dialect::Pinot));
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
  const auto &command = *query.db2zStorage;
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

std::optional<Diagnostic> ScriptContext::observe(const ModelProgram &program, QueryId id) {
  if (program.sourceExtension != SqlExtension::AuroraDsql || !id || id > program.queries.size())
    return observeStatement(program, id);
  const auto &statement = program.queries[id - 1];
  if (!d->transactionStart) {
    auto error = observeStatement(program, id);
    if (!error && statement.transaction && statement.transaction->action == TransactionAction::Begin)
      d->auroraDsqlWork.readOnly = statement.transaction->access == TransactionAccess::ReadOnly;
    return error;
  }
  auto &work = d->auroraDsqlWork;
  if (work.rejected && statement.transaction && statement.transaction->action == TransactionAction::Commit) {
    d->rewind(*d->transactionStart);
    d->finish();
    return {};
  }
  bool schemaChange = false, write = false;
  std::vector<QueryId> pending{id};
  std::set<QueryId> visited;
  while (!pending.empty()) {
    const auto next = pending.back();
    pending.pop_back();
    if (!next || next > program.queries.size() || !visited.insert(next).second) continue;
    const auto &query = program.queries[next - 1];
    schemaChange |= query.transactionEffect == TransactionEffect::TransactionalDdl;
    write |= query.kind == StatementKind::Insert || query.kind == StatementKind::Update ||
             query.kind == StatementKind::Delete || query.kind == StatementKind::Merge;
    for (const auto &cte : query.ctes) pending.push_back(cte.query);
    if (query.postgresExplain && query.postgresExplain->analyze()) pending.push_back(query.source);
  }
  const auto reject = [&](std::string message) -> std::optional<Diagnostic> {
    work.rejected = true;
    return Diagnostic{DiagnosticCode::InvalidQueryShape, statement.origin, std::move(message)};
  };
  if (work.readOnly && (schemaChange || write))
    return reject("Aurora DSQL READ ONLY transactions cannot change data or schema");
  if (schemaChange && work.schemaChange)
    return reject("an Aurora DSQL transaction can contain only one DDL statement");
  if ((schemaChange && work.write) || (write && work.schemaChange))
    return reject("Aurora DSQL cannot mix DDL and data modifications in one transaction");
  auto error = observeStatement(program, id);
  if (!error && d->transactionStart) {
    work.schemaChange |= schemaChange;
    work.write |= write;
  }
  return error;
}

std::optional<Diagnostic> ScriptContext::observeStatement(const ModelProgram &program, QueryId id) {
  if (!id || id > program.queries.size())
    return Diagnostic{DiagnosticCode::InvalidQueryShape,
                      {},
                      "invalid script statement reference"};
  if (isOlapExtension(program.sourceExtension)) d->olapIndexes = true;
  if (program.sourceExtension == SqlExtension::CockroachDb) d->cockroachIndexes = true;
  const auto &q = program.queries[id - 1];
  if (d->dialect == Dialect::Informix) {
    using Scope = InformixDatabaseScope;
    const auto transition = [&](Scope scope, const std::string &database) {
      d->names.informixDatabaseScope = scope;
      d->names.database = canonicalIdentifier(Dialect::Informix, database, false);
      d->cursors.clear();
      d->cursorNamespaceComplete = true;
    };
    if (q.informixDatabaseSession) {
      const auto &session = *q.informixDatabaseSession;
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin,
                          "end the active transaction before changing the Informix database"};
      if (session.close && q.context.informixDatabaseScope == Scope::Closed)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, session.origin, "no Informix database is open"};
      transition(session.close ? Scope::Closed : session.server.empty() ? Scope::Local : Scope::Remote,
                 session.database);
      return {};
    }
    if (q.ddl && q.ddl->object == ObjectKind::Database && q.ddl->name.size() == 1) {
      const auto &database = q.ddl->name.front();
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "end the active transaction before changing Informix databases"};
      if (q.kind == StatementKind::Create) {
        transition(Scope::Local, database);
        return {};
      }
      if (q.kind == StatementKind::Drop) {
        if (q.context.informixDatabaseScope != Scope::Remote &&
            canonicalIdentifier(Dialect::Informix, q.context.database, false) == database)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "close the current Informix database before dropping it"};
        for (auto &[name, relation] : d->relations)
          if (name.database == database) relation = {State::Absent, {}};
        return {};
      }
    }
    if (q.context.informixDatabaseScope == Scope::Closed)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "no Informix database is open"};
    if (q.context.informixDatabaseScope == Scope::Remote && !q.transaction) return {};
  }
  if (q.mysqlNdbDisk) {
    if (!d->mysqlNdbDisk) {
      const auto *previous = d->visibleNdbDisk();
      d->mysqlNdbDisk = std::make_unique<MySqlNdbDiskCatalog>(previous);
    }
    const auto error = d->mysqlNdbDisk->observe(q);
    if (!error && d->transactionStart) d->finish();
    return error;
  }
  if (q.ddl && q.ddl->mysqlNdbStorage && q.ddl->mysqlNdbStorage->tablespace &&
      (q.ddl->engine.empty() || mysqlNdbEngine(q.ddl->engine))) {
    const auto &storage = *q.ddl->mysqlNdbStorage;
    if (const auto *disk = d->visibleNdbDisk(); disk && disk->isTablespace(*storage.tablespace) == false)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, storage.tablespaceOrigin,
                        "NDB tablespace does not exist: " + *storage.tablespace};
  }
  if ((d->dialect == Dialect::H2 || d->dialect == Dialect::Snowflake) && d->transactionStart &&
      q.transactionEffect == TransactionEffect::ImplicitCommit)
    d->finish();
  if (q.h2SetMode) {
    d->h2Mode = q.h2SetMode->extension;
    return {};
  }
  if (program.sourceExtension == SqlExtension::Babelfish) {
    if (q.sqlServerSet)
      if (const auto estimated = sqlServerSessionChange(*q.sqlServerSet, SqlServerSetOption::BabelfishShowplanAll)) {
        d->babelfishEstimatedPlan = *estimated;
        return {};
      }
    if (d->babelfishEstimatedPlan) return {};
    if (q.sqlServerExecute && q.sqlServerExecute->babelfishRowversion) {
      d->babelfishPendingRowversion = q.sqlServerExecute->babelfishRowversion->mode;
      return {};
    }
  }
  if (q.netezzaMaintenance) {
    if (d->transactionStart)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.netezzaMaintenance->origin,
                        "Netezza maintenance must run outside a transaction"};
    return {};
  }
  if (q.sqlAnywhereVariable) return d->observeSqlAnywhereVariable(program, q, *this);
  if (q.sqlAnywhereSetting) {
    const auto &setting = *q.sqlAnywhereSetting;
    switch (setting.kind) {
      case SqlAnywhereOptionKind::QuotedIdentifier:
        d->sqlAnywhereQuotedIdentifier = setting.value ? std::optional<bool>{asciiUpper(*setting.value) == "ON"} : std::nullopt;
        break;
      case SqlAnywhereOptionKind::ReservedKeywords:
        d->sqlAnywhereLimitKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
      case SqlAnywhereOptionKind::NonKeywords:
        d->sqlAnywhereLimitNonKeyword = setting.value && sqlAnywhereLimitInKeywordList(*setting.value);
        break;
    }
    return {};
  }
  if (d->dialect == Dialect::Ydb && !q.ydbDeclaration &&
      q.kind != StatementKind::Pragma && q.kind != StatementKind::UseSchema)
    d->ydbDeclarationsOpen = false;
  if (q.ydbDeclaration) {
    const auto &declaration = *q.ydbDeclaration;
    if (!d->ydbDeclarationsOpen)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.origin,
                        "YDB DECLARE belongs before query and DDL statements"};
    if (ydbParameterType(declaration.name)) return {};
    auto resolved = resolveDeclaredType(declaration.type, program.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin, std::move(resolved.error)};
    if (resolved.type.family == TypeFamily::Unknown) {
      const auto &name = resolved.type.opaqueName;
      const auto kind = name.size() == 1 ? asciiUpper(name.front()) : std::string{};
      if (kind != "JSON" && kind != "JSONDOCUMENT" && kind != "YSON" &&
          kind != "UUID" && kind != "DYNUMBER" && kind != "VOID" && kind != "NULL")
        return Diagnostic{DiagnosticCode::InvalidQueryShape, declaration.type.origin,
                          "unknown or unsupported YDB parameter type"};
    }
    resolved.type.nullability = declaration.optional ? Nullability::Nullable : Nullability::NotNull;
    d->ydbParameters.emplace(declaration.name, std::move(resolved.type));
    return {};
  }
  if (d->dialect == Dialect::IoTDbTree) {
    if (q.ddl && q.ddl->iotDbTree) {
      const auto &definition = *q.ddl->iotDbTree;
      auto path = q.ddl->name;
      if (!definition.aligned) path.pop_back();
      if (path.size() < 2) return {};
      const auto found = d->iotDbDevices.find(path);
      std::vector<Impl::IoTDbMeasurement> measurements;
      if (found != d->iotDbDevices.end()) measurements = found->second;
      else if (d->iotDbDevices.size() >= 1024)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "IoTDB device context exceeds the script budget"};
      std::size_t bytes = 0;
      if (found == d->iotDbDevices.end()) {
        bytes = sizeof(path);
        for (const auto &component : path) bytes += sizeof(component) + component.size();
      }
      std::set<std::string_view> names;
      for (const auto &item : measurements) {
        names.insert(item.column.name);
        if (item.alias) names.insert(*item.alias);
      }
      for (const auto &item : definition.measurements) {
        if (!names.insert(item.name).second || (item.alias && !names.insert(*item.alias).second))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, item.origin, "IoTDB measurement or alias already exists on the device"};
        bytes += sizeof(Impl::IoTDbMeasurement) + sizeof(SqlType) + item.name.size() +
                 (item.alias ? item.alias->size() : 0);
      }
      if (measurements.size() + definition.measurements.size() > 2048 || bytes > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "IoTDB measurement context exceeds the script budget"};
      for (const auto &item : definition.measurements) {
        BasicColumnSpec<std::string, std::vector<std::string>> column;
        column.name = item.name;
        column.type.name.push_back(item.type);
        measurements.push_back({declaredColumn(column, d->dialect), item.alias});
      }
      d->iotDbDevices.insert_or_assign(std::move(path), std::move(measurements));
      d->bytes += bytes;
    } else if (q.iotDbCommand && q.kind == StatementKind::Drop) {
      const auto &command = *q.iotDbCommand;
      d->iotDbCatalogInherited = false;
      for (const auto &path : command.paths) {
        if (!path.wildcards.empty()) {
          // Pattern deletion invalidates exact device hints collected earlier.
          d->iotDbDevices.clear();
          break;
        }
        if (command.kind == IoTDbTreeCommandKind::DeleteDatabases) {
          auto found = d->iotDbDevices.lower_bound(path.parts);
          while (found != d->iotDbDevices.end() && found->first.size() >= path.parts.size() &&
                 std::equal(path.parts.begin(), path.parts.end(), found->first.begin()))
            found = d->iotDbDevices.erase(found);
        } else {
          auto device = path.parts;
          const auto &measurement = path.parts.back();
          device.pop_back();
          if (auto found = d->iotDbDevices.find(device); found != d->iotDbDevices.end()) {
            auto &entries = found->second;
            entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto &item) {
              return item.column.name == measurement || item.alias == measurement;
            }), entries.end());
          }
        }
      }
    }
    return {};
  }
  if (q.sqlServerSet) {
    if (const auto value = sqlServerSessionChange(*q.sqlServerSet, SqlServerSetOption::QuotedIdentifier)) {
      if (program.sourceExtension == SqlExtension::Babelfish) d->babelfishPendingQuotedIdentifier = value;
      else d->sqlServerQuotedIdentifier = value;
    }
    if (const auto value = sqlServerSessionChange(*q.sqlServerSet, SqlServerSetOption::AnsiNulls))
      d->sqlServerAnsiNulls = value;
    return {};
  }
  if (q.postgresNotification) {
    const auto &channel = q.postgresNotification->channel;
    if (channel && channel->size() <= 1024 && d->postgresNotificationChannels.size() < 512)
      d->postgresNotificationChannels.insert(*channel);
    return {};
  }
  const auto rememberUserVariable = [&](const std::string &spelling) {
    if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables || spelling.size() > mySqlTrackedVariableBytes) return;
    const auto name = mySqlUserVariableName(spelling);
    if (!name.empty()) d->mysqlUserVariables.try_emplace(asciiUpper(name), spelling);
  };
  if (q.mysqlExpressionWrites && (!q.mysqlExplain || q.mysqlExplain->analyze))
    for (const auto &write : *q.mysqlExpressionWrites) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      rememberUserVariable(write.userVariable);
    }
  if (const auto &targets = q.mysqlSetTargets) {
    for (const auto &target : *targets) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.kind == MySqlSetTargetKind::UserVariable && target.name.size() == 1)
        rememberUserVariable(target.name.front());
    }
    return {};
  }
  if (const auto &load = q.mysqlLoadData) {
    if (load->inputFields)
      for (const auto &field : *load->inputFields) {
        if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
        rememberUserVariable(field.userVariable);
      }
    return {};
  }
  if (const auto &into = q.mysqlSelectInto) {
    for (const auto &target : into->targets) {
      if (d->mysqlUserVariables.size() >= mySqlTrackedUserVariables) break;
      if (target.userVariable) rememberUserVariable(target.name);
    }
    return {};
  }
  if (const auto &setting = q.postgresSearchPath) {
    const bool local = setting->action == PgSearchPathAction::SetLocal;
    if (setting->action == PgSearchPathAction::Show || (local && !d->transactionStart)) return {};
    const bool useDefault = setting->useDefault || setting->action == PgSearchPathAction::Reset;
    d->pgEffectivePath = useDefault ? Impl::PgPathState{{}, true} :
        Impl::PgPathState{std::shared_ptr<const std::vector<PgSearchPathEntry>>(setting, &setting->schemas), false};
    if (!local) d->pgSessionPath = d->pgEffectivePath;
    return {};
  }
  if (const auto &setting = q.postgresRuntimeSetting) {
    if (const auto &policy = setting->crateObjectKeyPolicy) {
      // CrateDB accepts SET LOCAL without changing this session option.
      if (setting->action == PgSettingAction::Set)
        d->crateObjectKeyOverride = policy->errorOnUnknownKey;
      return {};
    }
    if (setting->system) {
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, setting->system->origin,
                          "ALTER SYSTEM cannot run inside a PostgreSQL transaction block"};
      return {}; // Persisted settings do not replace explicit session settings.
    }
    const bool local = setting->action == PgSettingAction::SetLocal;
    if (setting->action == PgSettingAction::Show || (local && !d->transactionStart)) return {};
    if (setting->action == PgSettingAction::Reset && setting->form == PgSettingForm::All) {
      d->pgSessionPath = d->pgEffectivePath = Impl::PgPathState{{}, true};
      d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy = d->pgDefaultRoutinePolicy;
      d->ivorySessionMode = d->ivoryEffectiveMode = d->ivoryDefaultMode;
      d->edbSession = d->edbEffective = d->edbDefaults;
      d->redshiftSession = d->redshiftEffective = d->redshiftDefaults;
      d->polarSessionSkipPartitionValidation.reset();
      d->polarEffectiveSkipPartitionValidation.reset();
    }
    if (const auto &policy = setting->routineNamePolicy) {
      d->pgEffectiveRoutinePolicy = policy->value.value_or(d->pgDefaultRoutinePolicy);
      if (!local) d->pgSessionRoutinePolicy = d->pgEffectiveRoutinePolicy;
    }
    if (setting->ivoryCompatibility && setting->ivoryCompatibility->valid) {
      d->ivoryEffectiveMode = setting->ivoryCompatibility->value.value_or(d->ivoryDefaultMode);
      if (!local) d->ivorySessionMode = d->ivoryEffectiveMode;
    }
    if (setting->edbAssignment && d->edbEffective) {
      const auto &assignment = *setting->edbAssignment;
      const auto enabled = assignment.enabled.value_or(d->edbDefaults->value(assignment.setting));
      d->edbEffective->value(assignment.setting) = enabled;
      if (!local) d->edbSession->value(assignment.setting) = enabled;
    }
    if (setting->redshiftAssignment) {
      const auto &assignment = *setting->redshiftAssignment;
      if (!d->redshiftDefaults) d->redshiftDefaults = q.context.redshiftSuperSettings.value_or(RedshiftSuperSettings{});
      if (!d->redshiftEffective) d->redshiftEffective = d->redshiftSession = d->redshiftDefaults;
      const bool enabled = assignment.enabled.value_or(d->redshiftDefaults->value(assignment.option));
      d->redshiftEffective->value(assignment.option) = enabled;
      if (!local) d->redshiftSession->value(assignment.option) = enabled;
    }
    if (const auto &policy = setting->polarPartitionValidation) {
      d->polarEffectiveSkipPartitionValidation = policy->skip;
      if (!local) d->polarSessionSkipPartitionValidation = policy->skip;
    }
    if (setting->parameter.size() == 1) {
      const auto parameter = asciiUpper(setting->parameter.front());
      if (parameter == "ROLE" || parameter == "SESSION_AUTHORIZATION") {
        d->pgEffectivePrincipalUnknown = true;
        if (!local) d->pgSessionPrincipalUnknown = true;
      }
    }
    return {};
  }
  if (q.damengIdentityInsert) {
    auto setting = *q.damengIdentityInsert;
    if (!setting.enabled) setting.table.clear();
    else if (setting.table.size() == 1) {
      const auto known = findTable(q.context, setting.table);
      const auto &schema = known && !known->schema.empty() ? known->schema : q.context.schema;
      if (!schema.empty()) setting.table.insert(setting.table.begin(), schema);
    }
    d->names.damengIdentityInsert =
        std::make_shared<const BasicDamengIdentityInsert<std::vector<std::string>>>(std::move(setting));
    return {};
  }
  if (q.db2SetPath) return observeDb2Path(d->names, *q.db2SetPath);
  if (q.synapseCompatibility) {
    d->synapseMultiColumnDistribution = q.synapseCompatibility->level >= 50;
    return {};
  }
  if (d->dialect == Dialect::Pinot) {
    if (q.kind == StatementKind::PinotSetOption) {
      auto pending = d->names.pinotRequestOptions ? *d->names.pinotRequestOptions : PinotQueryOptions{};
      const auto &option = q.pinotOptions->front();
      const auto key = asciiUpper(option.name);
      const auto match = std::find_if(pending.begin(), pending.end(), [&](const auto &previous) {
        return asciiUpper(previous.name) == key;
      });
      if (match == pending.end()) pending.push_back(option);
      else *match = option;
      d->names.pinotRequestOptions = std::make_shared<const PinotQueryOptions>(std::move(pending));
      return {};
    }
    endPinotRequest();
    if (q.ddl && q.ddl->pinotTable) return d->observePinotTable(q, *this);
  }
  if (q.drillCommand) {
    const auto &command = *q.drillCommand;
    if (command.kind == DrillCommandKind::Use) {
      d->drillPlugin = command.workspace.front();
      d->selectedSchema = command.workspace.size() == 2 ? command.workspace.back() : std::string{};
    } else if (command.quoting) {
      if (!d->drillQuotingState) d->drillQuotingState.emplace();
      auto &changes = *d->drillQuotingState;
      (command.quoting->system ? changes.system : changes.session) = *command.quoting;
    }
    return {};
  }
  if (program.sourceExtension == SqlExtension::Vitess) {
    if (q.transaction) {
      const auto &control = *q.transaction;
      if (control.action == TransactionAction::Begin) d->vitessInTransaction = true;
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        d->vitessInTransaction = control.chain == TransactionEndOption::Yes;
      if (control.release == TransactionEndOption::Yes) invalidate();
      return {};
    }
    if (q.transactionEffect == TransactionEffect::ImplicitCommit) d->vitessInTransaction = false;
  }
  if (q.context.vitessTarget &&
      (q.kind == StatementKind::Insert || q.kind == StatementKind::Update || q.kind == StatementKind::Delete)) {
    const auto tablet = q.context.vitessTarget->tablet;
    if (tablet != VitessTablet::Default && tablet != VitessTablet::Unknown && tablet != VitessTablet::Primary)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Vitess writes require a primary tablet route"};
  }
  if (q.vitessTarget) {
    const auto &route = *q.vitessTarget;
    if (d->vitessInTransaction && (route.tabletCell ||
        (route.tablet != VitessTablet::Default && route.tablet != VitessTablet::Primary)))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, route.origin,
                        "Vitess cannot change to a specific tablet or non-primary route in an active transaction"};
    d->vitessTarget = q.vitessTarget;
    return {};
  }
  if (d->vitessVSchema) {
    if (q.vitessSequence) return d->vitessVSchema->checkSequence(q);
    if (q.vitessExplain && q.source) {
      const auto &explained = program.at(q.source - 1);
      if (explained.vitessSequence) return d->vitessVSchema->checkSequence(explained);
    }
  }
  if (q.vitessVSchema) {
    if (!d->vitessVSchema) d->vitessVSchema = std::make_unique<VitessScriptVSchema>();
    return d->vitessVSchema->observe(q, *this);
  }
  if (q.dorisIndexPolicy || q.kind == StatementKind::DorisCreateIndexPolicy ||
      q.kind == StatementKind::DorisDropIndexPolicy)
    return observeDorisPolicy(q, program.sourceExtension);
  if (q.kind == StatementKind::DorisBuildIndex || q.kind == StatementKind::DorisCancelBuildIndex ||
      q.dorisIndexBuild) {
    if (d->dialect != Dialect::MySQL || !q.dorisIndexBuild ||
        !q.dorisIndexBuild->validFor(q.kind, program.sourceExtension))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的索引构建任务"};
    // Neither backfilling nor cancelling a job changes the index definition.
    return {};
  }
  if (q.kind == StatementKind::OlapMetadataRefresh || q.olapRefresh) {
    if (d->dialect != Dialect::MySQL || q.kind != StatementKind::OlapMetadataRefresh ||
        !q.olapRefresh || !q.olapRefresh->validFor(program.sourceExtension))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的外部元数据刷新语句"};
    const auto &refresh = *q.olapRefresh;
    if (d->olapRefreshOverflow || !refresh.partitions.empty()) return {};
    Key scope;
    if (refresh.kind == OlapRefreshKind::Catalog) {
      scope.database = d->canonical(refresh.target.front());
    } else {
      auto parts = refresh.target;
      if (refresh.kind == OlapRefreshKind::Database) parts.emplace_back();
      scope = d->olapRefreshKey(q.context, parts);
    }
    const bool columns = refresh.invalidCache.value_or(true);
    if (auto prior = d->olapRefreshes.find(scope); prior != d->olapRefreshes.end()) {
      // A later inventory-only refresh cannot restore a prior snapshot.
      prior->second |= columns;
      return {};
    }
    const auto bytes = scope.database.size() + scope.schema.size() + scope.name.size();
    if (d->olapRefreshes.size() >= 1024 || bytes > 256 * 1024 - d->olapRefreshBytes) {
      // Prefer incomplete offline diagnostics to rejecting a valid long script.
      d->olapRefreshOverflow = true;
      d->olapRefreshes.clear();
      return {};
    }
    d->olapRefreshes.emplace(std::move(scope), columns);
    d->olapRefreshBytes += bytes;
    return {};
  }
  if (q.olapNamespace) {
    const auto &command = *q.olapNamespace;
    const auto &prior = q.context;
    const bool doris = isDorisGrammar(program.sourceExtension);
    if (!isOlapExtension(program.sourceExtension) || d->dialect != Dialect::MySQL ||
        (command.kind == OlapNamespaceKind::UseDatabase) != bool(q.useSchema) ||
        (!command.catalog && !q.useSchema))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "无效的目录或数据库切换语句"};
    if (doris && command.catalog && prior.separateMySqlSchema && !prior.database.empty() &&
        !prior.schema.empty()) {
      auto previous = d->dorisDatabases.find(prior.database);
      const bool fresh = previous == d->dorisDatabases.end();
      const auto size = d->dorisDatabaseBytes + prior.schema.size() + (fresh ? prior.database.size() : 0)
                        - (fresh ? 0 : previous->second.size());
      if (size > 256 * 1024 || (fresh && d->dorisDatabases.size() >= 1024))
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "脚本中记录的目录和数据库名称超过限制"};
      d->dorisDatabases.insert_or_assign(prior.database, prior.schema);
      d->dorisDatabaseBytes = size;
    }
    // StarRocks clears the database on a catalog switch. Never substitute
    // the editor's original database for an unknown server-side default.
    d->selectedSchema = q.useSchema.value_or(std::string{});
    if (command.catalog) d->olapCatalog = command.catalog;
    else if (prior.separateMySqlSchema) d->olapCatalog = prior.database;
    if (doris && command.catalog && !q.useSchema) {
      for (const auto *layer = this; layer; ) {
        const auto found = layer->d->dorisDatabases.find(*command.catalog);
        if (found != layer->d->dorisDatabases.end()) {
          d->selectedSchema = found->second;
          break;
        }
        layer = layer->d->baseCurrent() ? dynamic_cast<const ScriptContext *>(layer->d->base) : nullptr;
      }
    }
    return {};
  }
  if (q.useSchema) {
    if (d->dialect == Dialect::H2 && d->h2SchemaState(d->key(q.context, {*q.useSchema, ""})) == State::Absent)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was dropped earlier: " + *q.useSchema};
    if (d->dialect == Dialect::Cassandra && d->cqlKeyspaceState(*q.useSchema) == State::Absent)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "CQL keyspace was dropped earlier in this script: " + *q.useSchema};
    // In T-SQL USE selects a database, not a schema. GO only ends the
    // batch, so preserve the database and the configured schema separately.
    if (d->dialect == Dialect::SQLServer) d->sqlServerDatabase = *q.useSchema;
    else d->selectedSchema = *q.useSchema;
    return {};
  }
  if (q.kind == StatementKind::UseSchema && d->dialect == Dialect::Derby && !q.arguments.empty()) {
    d->selectedSchema = std::string{};
    return {};
  }
  if (q.ddl && q.ddl->couchbaseNamespace) return d->observeCouchbaseNamespace(q, *this);
  if (q.ddl && q.ddl->couchbaseIndex) return d->observeCouchbaseIndex(q);
  if (q.ddl && q.ddl->cqlKeyspace) return d->observeCqlKeyspace(q);
  if (q.trinoSession) {
    const auto &setting = *q.trinoSession;
    if (setting.action == TrinoSessionAction::Use && !setting.name.empty()) {
      if (setting.name.size() == 2) d->trinoCatalog = setting.name.front();
      d->trinoSchema = setting.name.back();
    } else if (setting.action == TrinoSessionAction::SetPath) {
      d->names.trinoRoutinePath = std::make_shared<const std::vector<std::vector<std::string>>>(setting.path);
    } else if (setting.action == TrinoSessionAction::SetRole) {
      d->inherited = false;
    }
    return {};
  }
  if (q.db2zStorage) return d->observeDb2zStorage(q);
  if (q.db2SetIsolation) {
    d->names.db2SessionIsolation = q.db2SetIsolation->level;
    return {};
  }
  if (q.db2SetLockTimeout) {
    d->names.db2LockTimeoutSeconds = q.db2SetLockTimeout->seconds;
    return {};
  }
  if (q.firebirdSession) {
    const auto &action = q.firebirdSession->action;
    if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action))
      d->names.firebirdDecFloat.rounding = *rounding;
    else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action))
      d->names.firebirdDecFloat.traps = *traps;
    else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action))
      d->names.firebirdTimeZone = zone->zone ? std::make_shared<const std::string>(*zone->zone) : nullptr;
    else
      invalidate(); // The reset rolls back active work, runs attachment triggers, and reloads connection defaults.
    return {};
  }
  if (q.db2Schema) {
    const auto &setting = *q.db2Schema;
    if (setting.kind == Db2SchemaValueKind::Default) {
      d->names.db2iLibraryLookup = program.sourceExtension == SqlExtension::Db2ForISystem;
      d->names.schema = d->names.db2iLibraryLookup ? std::string{} : d->names.db2iDefaultSchema.value_or("");
      d->names.db2SchemaUnknown = !d->names.db2iLibraryLookup && d->names.schema.empty();
      return {};
    }
    d->names.db2iLibraryLookup = false;
    d->names.db2SchemaUnknown = setting.kind == Db2SchemaValueKind::Authorization ||
                                setting.kind == Db2SchemaValueKind::HostVariable;
    d->names.schema = d->names.db2SchemaUnknown ? std::string{} : setting.value;
    return {};
  }
  const auto initialTiDbRead = d->names.tiDbReadContext;
  if (d->dialect == Dialect::TiDB)
    if (auto issue = observeTiDbSnapshotContext(d->names.tiDbReadContext, program, id)) return issue;
  if (d->dialect == Dialect::Oracle) {
    // Closing a session's remote connection neither drops its catalog entry
    // nor establishes a different local schema or transaction.
    if (q.oracleCloseLink) return {};
    if (q.oracleSession) {
      for (const auto &setting : *q.oracleSession)
        if (const auto issue = validateOracleSessionSetting(setting))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, setting.valueOrigin, *issue};
      for (const auto &setting : *q.oracleSession) {
        if (setting.parameter == "CURRENT_SCHEMA") d->oracleSessionSchema = setting.value;
        if (setting.parameter == "GROUP_BY_POSITION_ENABLED")
          d->oracleGroupByPosition = setting.value == "TRUE";
      }
      return {};
    }
    using State = Impl::OracleTransaction;
    const auto action = q.transaction ? std::optional<TransactionAction>(q.transaction->action) : std::nullopt;
    if (action == TransactionAction::OracleSet) {
      if (d->oracleTransaction != State::Current)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SET TRANSACTION must be the first statement of the Oracle transaction"};
      d->oracleTransaction = q.transaction->access == TransactionAccess::ReadOnly ? State::ReadOnly : State::Active;
    } else if (action == TransactionAction::Commit || action == TransactionAction::Rollback ||
               q.transactionEffect == TransactionEffect::ImplicitCommit || q.kind == StatementKind::Call ||
               q.transactionEffect == TransactionEffect::Dynamic) {
      d->oracleTransaction = State::Current;
    } else {
      const bool write = q.kind == StatementKind::Insert || q.kind == StatementKind::Update ||
                         q.kind == StatementKind::Delete || q.kind == StatementKind::Merge;
      if (d->oracleTransaction == State::ReadOnly && (write || !q.rowLocks.empty()))
        return Diagnostic{DiagnosticCode::InvalidQueryShape,
                          q.rowLocks.empty() ? q.origin : q.rowLocks.front().origin,
                          "Oracle read-only transaction does not allow DML or SELECT FOR UPDATE"};
      // UPDATE, DELETE, MERGE and row locks may affect no rows. A successful
      // INSERT VALUES always starts a transaction, including in an empty table.
      if (q.kind == StatementKind::Insert && q.insertSource == InsertSource::Values)
        d->oracleTransaction = State::Active;
    }
  }
  if (q.tiDbRecovery) {
    using Action = TiDbRecoveryAction;
    const auto &command = *q.tiDbRecovery;
    if (command.action == Action::RecoverJob || command.action == Action::FlashbackDatabase) {
      invalidate();
      return {};
    }
    auto name = command.historicalName;
    if (name.empty())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing TiDB recovery table name"};
    if (command.newName) name.back() = *command.newName;
    const auto key = d->key(q.context, name);
    TableDefinition restored;
    restored.database = key.database;
    restored.schema = key.schema;
    restored.name = name.back();
    restored.complete = restored.arityKnown = false;
    return d->put(key, {State::Present, std::move(restored)}, q.origin);
  }
  if (q.cockroachExplain) {
    if (q.cockroachExplain->analyze && q.source) return observe(program, q.source);
    return {};
  }
  if (q.trinoExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &inner = program.queries[q.source - 1];
      if (inner.prepared && q.trinoExplain->analyze &&
          (inner.prepared->action == PreparedAction::Execute || inner.prepared->action == PreparedAction::ExecuteImmediate))
        return observe(program, q.source);
      if (inner.prepared && inner.prepared->action == PreparedAction::Execute) {
        const auto known = d->prepared.find(inner.prepared->name);
        return checkPreparedCall(inner, known != d->prepared.end() && known->second.allocated,
            known != d->prepared.end(), known != d->prepared.end() ? known->second.parameters : std::nullopt);
      }
    }
    return {};
  }
  if (q.postgresExplain) {
    if (q.source && q.source <= program.queries.size()) {
      const auto &statement = program.queries[q.source - 1];
      if (statement.prepared && statement.prepared->action == PreparedAction::Execute) {
        if (!q.postgresExplain->analyze()) {
          const auto known = d->prepared.find(statement.prepared->name);
          return checkPreparedCall(statement, known != d->prepared.end() && known->second.allocated,
              known != d->prepared.end() || d->preparedNamespaceComplete,
              known != d->prepared.end() ? known->second.parameters : std::nullopt);
        }
        return observe(program, q.source);
      }
      if (q.postgresExplain->analyze() && (statement.kind == StatementKind::Create || statement.currentOf))
        return observe(program, q.source);
    }
    return {};
  }
  if (q.currentOf && !q.currentOf->localSymbol && d->dialect == Dialect::PostgreSQL) {
    const auto &reference = *q.currentOf;
    const auto cursor = d->cursors.find(reference.name);
    if (cursor != d->cursors.end() ? !cursor->second.open : d->cursorNamespaceComplete)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, reference.nameOrigin,
                        "cursor is closed or undeclared: " + reference.name};
  }
  if (q.sqlServerScalarDeclarations) {
    auto active = d->names;
    active.sqlServerScalarCaseSensitive = q.context.sqlServerScalarCaseSensitive;
    auto variables = active.sqlServerScalars ? std::make_shared<std::vector<SqlServerLocalScalar>>(*active.sqlServerScalars)
                                             : std::make_shared<std::vector<SqlServerLocalScalar>>();
    active.sqlServerScalars = variables;
    for (const auto &declaration : *q.sqlServerScalarDeclarations) {
      const auto &name = declaration.binding.variable;
      if (variables->size() >= 1024)
        return Diagnostic{DiagnosticCode::ResourceLimit, name.origin, "SQL Server scalar variable count exceeded"};
      if (sqlServerScalarIndex(active, name.name) || sqlServerLocalTable(active, name.name) ||
          d->sqlServerCursors.count({false, fold(name.name)}))
        return Diagnostic{DiagnosticCode::DuplicateAlias, name.origin,
                          "SQL Server variable is already declared in this batch: " + name.name};
      if (const auto &type = declaration.tableType) {
        if (auto issue = declareSqlServerLocalTable(active, {type, name.origin, type, false, name.name}))
          return issue;
      } else {
        variables->push_back(declaration.binding);
      }
    }
    d->names.sqlServerTables = std::move(active.sqlServerTables);
    d->names.sqlServerScalars = std::move(variables);
    return {};
  }
  if (q.kind == StatementKind::DeclareTableVariable) {
    if (q.ddl && !q.ddl->name.empty() && sqlServerScalarIndex(q.context, q.ddl->name.front()))
      return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin,
                        "SQL Server variable is already declared in this batch: " + q.ddl->name.front()};
    return declareSqlServerLocalTable(d->names, q);
  }
  if (q.sqlServerCursor) {
    const auto &cursor = *q.sqlServerCursor;
    using Action = SqlServerCursorAction;
    const auto spelling = fold(cursor.name);
    if (cursor.action == Action::Declare || cursor.action == Action::DeclareVariable ||
        cursor.action == Action::Assign) {
      const bool variable = cursor.reference == CursorReferenceKind::Variable;
      if (cursor.action == Action::DeclareVariable && sqlServerScalarIndex(q.context, cursor.name))
        return Diagnostic{DiagnosticCode::DuplicateAlias, cursor.nameOrigin,
                          "SQL Server variable is already declared in this batch: " + cursor.name};
      const bool global = !variable && cursor.scope == SqlServerCursorScope::Global;
      if (d->sqlServerCursors.size() < 1024 || d->sqlServerCursors.count({global, spelling}))
        d->sqlServerCursors[{global, spelling}] = cursor.name;
    } else if (cursor.action == Action::Deallocate) {
      const bool global = cursor.reference == CursorReferenceKind::Global;
      if (!d->sqlServerCursors.erase({global, spelling}) &&
          cursor.reference == CursorReferenceKind::Named)
        d->sqlServerCursors.erase({true, spelling});
    }
    return {};
  }
  if (q.mysqlHandler) {
    const auto &command = *q.mysqlHandler;
    const auto &alias = command.alias ? *command.alias : command.name.back();
    const auto key = d->canonical(alias);
    const auto active = mysqlHandler(alias);
    if (command.action == MySqlHandlerAction::Read || command.action == MySqlHandlerAction::Close) {
      if (active && !active->open)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, command.nameOrigin,
                          "HANDLER was closed earlier in this script: " + alias};
      if (command.action == MySqlHandlerAction::Read) return {};
    } else if (active && active->open) {
      return Diagnostic{DiagnosticCode::DuplicateAlias, command.nameOrigin,
                        "HANDLER already has an open table or alias: " + alias};
    }
    if (alias.size() > 1024 || (!d->mysqlHandlers.count(key) && d->mysqlHandlers.size() >= 1024))
      return Diagnostic{DiagnosticCode::ResourceLimit, command.nameOrigin, "HANDLER context limit exceeded"};
    if (command.action == MySqlHandlerAction::Close) {
      d->mysqlHandlers[key] = {alias, {}, false};
    } else {
      auto name = command.name;
      if (name.size() == 1 && !q.context.database.empty()) name.insert(name.begin(), q.context.database);
      d->mysqlHandlers[key] = {alias, std::move(name), true};
    }
    return {};
  }
  if (q.postgresCursor) {
    const auto &command = *q.postgresCursor;
    using Action = PgCursorAction;
    if (command.action == Action::Close && command.all) {
      d->cursors.clear();
      d->cursorNamespaceComplete = true;
      return {};
    }
    const auto known = d->cursors.find(command.name);
    const bool used = known != d->cursors.end();
    const bool open = used && known->second.open;
    if (command.action == Action::Declare || command.action == Action::Close) {
      if (command.name.empty() || command.name.size() > 4096 ||
          (!used && d->cursors.size() >= 1024))
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "cursor declaration context limit exceeded"};
    }
    if (command.action == Action::Declare) {
      if (open)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is already declared: " + command.name};
      d->cursors[command.name] = {++d->cursorGeneration, true, command.hold == true, command.scroll};
      return {};
    }
    if (!open && (used || d->cursorNamespaceComplete))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor is closed or undeclared: " + command.name};
    if (command.action == Action::Close) {
      d->cursors[command.name].open = false;
    } else if (open && known->second.scroll == PgCursorScroll::No) {
      const auto direction = command.direction;
      const bool movesBackwards = direction == PgCursorDirection::Prior ||
          (direction == PgCursorDirection::Backward && (!command.count || *command.count > 0)) ||
          ((direction == PgCursorDirection::Forward || direction == PgCursorDirection::Relative) &&
           command.count && *command.count < 0);
      if (movesBackwards)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "cursor was declared NO SCROLL: " + command.name};
    }
    return {};
  }
  if (d->transactionStart && q.postgresReindex && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL REINDEX form must run outside the active script transaction"};
  if (d->transactionStart && q.kind == StatementKind::Drop && q.ddl &&
      q.ddl->postgresIndexConcurrently && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "PostgreSQL DROP INDEX CONCURRENTLY must run outside the active script transaction"};
  if (q.postgresPublication) return d->observePostgresPublication(*q.postgresPublication, q.context);
  if (q.spannerChangeStream) {
    if (d->transactionStart)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "Spanner change stream DDL requires execution outside an explicit transaction"};
    return d->observeSpannerChangeStream(*q.spannerChangeStream, q.context);
  }
  if (q.postgresSubscription) return d->observePostgresSubscription(*q.postgresSubscription, q.context);
  if (d->transactionStart && q.postgresCluster && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL CLUSTER form must run outside the active script transaction"};
  if (d->transactionStart && q.postgresRepack && q.transactionEffect == TransactionEffect::ForbiddenInTransaction)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "this PostgreSQL REPACK form must run outside the active script transaction"};
  if (d->transactionStart && q.sqliteMaintenance && q.sqliteMaintenance->action == SqliteMaintenanceAction::Vacuum)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                      "SQLite VACUUM must run outside the active script transaction"};
  if (q.role) {
    if (q.role->scope == RoleScope::Session)
      d->clearDeclarations();
    return {};
  }
  if (q.prepared) {
    const auto &command = *q.prepared;
    if (command.action == PreparedAction::ExecuteImmediate) {
      if (!command.preservesHandles) invalidate();
      return {};
    }
    const bool postgres = d->dialect == Dialect::PostgreSQL;
    if (postgres && command.action == PreparedAction::Deallocate && command.all) {
      d->prepared.clear();
      d->preparedNamespaceComplete = true;
      return {};
    }
    const bool caseSensitive = postgres || d->dialect == Dialect::Trino;
    const auto name = caseSensitive ? command.name : fold(command.name);
    const auto known = d->prepared.find(name);
    if (name.empty() || name.size() > 4096 ||
        (known == d->prepared.end() && d->prepared.size() >= 1024))
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "prepared statement context limit exceeded"};
    if (command.action == PreparedAction::Prepare) {
      if (postgres && known != d->prepared.end() && known->second.allocated)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement already exists: " + name};
      d->prepared[name] = {true, command.parameterCount, command.preservesHandles};
    } else {
      if (caseSensitive)
        if (auto error = checkPreparedCall(q, known != d->prepared.end() && known->second.allocated,
                known != d->prepared.end() || d->preparedNamespaceComplete,
                known != d->prepared.end() ? known->second.parameters : std::nullopt))
          return error;
      if (known != d->prepared.end() && !known->second.allocated)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "prepared statement has been deallocated: " + command.name};
      if (command.action == PreparedAction::Deallocate) {
        d->prepared[name] = {false, {}};
      } else if (command.action == PreparedAction::Execute) {
        if (known != d->prepared.end() && known->second.parameters &&
            *known->second.parameters != command.arguments.size())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "EXECUTE USING argument count does not match the prepared statement"};
        // A runtime statement may execute DDL or invoke a procedure that
        // alters the session's prepared statements.
        if (caseSensitive || (known != d->prepared.end() && known->second.preservesHandles))
          d->clearDeclarations();
        else
          invalidate();
      }
    }
    return {};
  }
  if (q.transaction) {
    const auto &control = *q.transaction;
    if (program.sourceExtension == SqlExtension::CockroachDb) {
      auto &snapshot = d->names.cockroachTransactionTimestamp;
      if (control.access == TransactionAccess::ReadWrite && snapshot)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "a CockroachDB historical transaction cannot switch to READ WRITE"};
      if (control.cockroachTimestamp) {
        // Standalone SET TRANSACTION modifies that statement's implicit
        // transaction only. It cannot affect the next standalone query.
        if (control.action == TransactionAction::Begin || d->transactionStart || snapshot) {
          const auto &time = q.expressions.at(control.cockroachTimestamp);
          snapshot = std::make_shared<const std::string>(fixedCockroachTimestamp(time).value_or(std::string{}));
        }
      }
      if (control.action == TransactionAction::Commit || control.action == TransactionAction::Rollback)
        snapshot.reset();
    }
    const bool tracked = d->dialect == Dialect::PostgreSQL || d->dialect == Dialect::SQLite ||
        d->dialect == Dialect::Netezza || d->dialect == Dialect::H2 || d->dialect == Dialect::Snowflake ||
        d->dialect == Dialect::Informix || d->dialect == Dialect::MonetDb;
    if (!tracked) {
      if (control.release == TransactionEndOption::Yes)
        invalidate();
      else if (!tiDbHistoricalRead(initialTiDbRead) &&
               (control.action == TransactionAction::Rollback || control.action == TransactionAction::RollbackTo ||
                control.action == TransactionAction::NamedRollback))
        d->clearDeclarations(d->dialect == Dialect::MySQL);
      return {};
    }
    switch (control.action) {
    case TransactionAction::Begin:
      if (d->dialect == Dialect::Informix && d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Informix transaction is already active"};
      if (d->dialect == Dialect::MonetDb && d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB transaction is already active"};
      d->begin();
      break;
    case TransactionAction::Commit:
      for (auto &[name, cursor] : d->cursors) {
        (void)name;
        if (!cursor.held) cursor.open = false;
      }
      d->finish();
      if (control.chain == TransactionEndOption::Yes) d->begin();
      break;
    case TransactionAction::Rollback:
      if (d->transactionStart) {
        d->rewind(*d->transactionStart, program.sourceExtension == SqlExtension::YugabyteDb);
        d->finish();
      } else if (d->dialect != Dialect::H2 && d->dialect != Dialect::Snowflake &&
                 d->dialect != Dialect::Informix && d->dialect != Dialect::MonetDb) {
        invalidate();
      }
      if (control.chain == TransactionEndOption::Yes) d->begin();
      break;
    case TransactionAction::Savepoint:
    case TransactionAction::RollbackTo:
    case TransactionAction::Release: {
      if (!control.name || control.name->size() > 4096)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "invalid or over-budget savepoint name"};
      const auto name=d->dialect==Dialect::SQLite?fold(*control.name):*control.name;
      if (control.action == TransactionAction::Savepoint) {
        if (d->savepoints.size() >= 128)
          return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script savepoint limit exceeded"};
        if (d->dialect == Dialect::SQLite) d->begin(true);
        if (d->transactionStart) d->savepoints.push_back({name, d->checkpoint()});
        break;
      }
      const auto found = std::find_if(d->savepoints.rbegin(), d->savepoints.rend(),
                                     [&](const auto &point) { return point.name == name; });
      if (found == d->savepoints.rend()) {
        // H2 DDL is already committed even if the savepoint is session-local.
        if (d->dialect != Dialect::H2) invalidate();
        break;
      }
      if (control.action == TransactionAction::RollbackTo) {
        d->rewind(found->checkpoint, program.sourceExtension == SqlExtension::YugabyteDb);
        d->savepoints.erase(found.base(), d->savepoints.end());
      } else {
        d->savepoints.erase(std::prev(found.base()), d->savepoints.end());
        if (d->startsWithSavepoint && d->savepoints.empty()) d->finish();
      }
      break;
    }
    case TransactionAction::SetConstraintTiming:
      if (!d->transactionStart || !control.constraintsDeferred) break;
      for (const auto &name : control.constraintNames) {
        std::string_view schema;
        if (name.size() == 2) schema = name.front();
        else if (q.context.postgresSearchPath && q.context.postgresSearchPath->size() == 1)
          schema = q.context.postgresSearchPath->front().name;
        if (schema.empty() || schema == "$user") continue;
        for (const auto &[key, relation] : d->relations) {
          if (key.schema != schema || (!q.context.database.empty() && key.database != q.context.database) ||
              relation.state != State::Present || !relation.table.auroraDsqlConstraints) continue;
          for (const auto &constraint : *relation.table.auroraDsqlConstraints)
            if (constraint.name == name.back() &&
                (constraint.kind != ConstraintKind::ForeignKey || !constraint.deferrable)) {
              d->auroraDsqlWork.rejected = true;
              return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                                "SET CONSTRAINTS requires a deferrable foreign key: " + name.back()};
            }
        }
      }
      break;
    case TransactionAction::SetCharacteristics:
      break;
    case TransactionAction::SetSnapshot:
    case TransactionAction::OracleSet:
    case TransactionAction::NamedRollback:
      invalidate();
      break;
    }
    return {};
  }
  if (q.postgresRole) return d->observePostgresRole(*q.postgresRole);
  if (q.mySqlAccount) return d->observeMySqlAccounts(*q.mySqlAccount, q.origin);
  if (q.mySqlReplication && q.mySqlReplication->action == MySqlReplicationAction::FlushPrivileges) {
    d->forgetMySqlAccounts();
    return {};
  }
  if (q.oracleStorage) {
    using Action = OracleStorageAction;
    using Space = OracleStorageKind;
    const auto &storage = *q.oracleStorage;
    if (!storage.name) return {}; // ALTER DATABASE DATAFILE/TEMPFILE references a file directly.
    const auto &name = *storage.name;
    const auto action = storage.action;
    auto &spaces = d->oracleTablespaces;
    const auto found = spaces.find(name);
    const bool known = found != spaces.end();
    const bool present = known && found->second.has_value();
    const auto error = [&](std::string message, DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
      return Diagnostic{code, storage.origin, std::move(message)};
    };
    const auto record = [&](const std::string &key, std::optional<Impl::OracleTablespace> entry) -> std::optional<Diagnostic> {
      if (!spaces.count(key) && (spaces.size() >= 4096 || key.size() > 1024))
        return error("script Oracle tablespaces exceed the object/name limit", DiagnosticCode::ResourceLimit);
      spaces.insert_or_assign(key, entry);
      return {};
    };
    if (action == Action::Create) {
      if (present && !storage.guarded) return error("Oracle tablespace already exists in this script: " + name, DiagnosticCode::DuplicateAlias);
      // Existing storage settings are unknown when a guarded CREATE may do nothing.
      if (storage.guarded && (!known || present)) return {};
      return record(name, Impl::OracleTablespace{storage.kind, storage.bigfile});
    }
    if (known && !present) {
      if (!storage.guarded) return error("Oracle tablespace was dropped earlier in this script: " + name);
      return {};
    }
    if (action == Action::Drop) return record(name, std::nullopt);
    if (action == Action::Rename && storage.rename && *storage.rename != name) {
      const auto destination = spaces.find(*storage.rename);
      if (destination != spaces.end() && destination->second)
        return error("Oracle tablespace already exists in this script: " + *storage.rename, DiagnosticCode::DuplicateAlias);
      if (!present && storage.guarded) return {};
      if (!present) {
        if (auto problem = record(name, std::nullopt)) return problem;
        spaces.erase(*storage.rename); // The source layout was not known.
        return {};
      }
      if (auto problem = record(*storage.rename, found->second)) return problem;
      return record(name, std::nullopt);
    }
    if (!present) return {};
    const auto &state = *found->second;
    const bool temporary = state.kind == Space::Temporary;
    if ((action == Action::AddFile || action == Action::DropFile) && storage.tempfile != temporary)
      return error("Oracle file kind differs from the tablespace declared in this script");
    if ((action == Action::AddFile || action == Action::DropFile) && state.bigfile == true)
      return error("a BIGFILE tablespace cannot add or drop individual files");
    if ((action == Action::Resize || action == Action::Autoextend) && state.bigfile == false)
      return error("resize a SMALLFILE tablespace through ALTER DATABASE DATAFILE or TEMPFILE");
    if ((action == Action::Shrink || action == Action::Group || action == Action::DefaultTemporary) && !temporary)
      return error("this Oracle storage command requires a temporary tablespace");
    if ((action == Action::Logging || action == Action::DefaultPermanent) && state.kind != Space::Permanent)
      return error("this Oracle storage command requires a permanent tablespace");
    if (action == Action::Retention && state.kind != Space::Undo)
      return error("RETENTION requires an undo tablespace");
    return {};
  }
  if (q.postgresEventTrigger) {
    using Action = PgEventTriggerAction;
    constexpr auto kind = CatalogObjectKind::EventTrigger;
    const auto &trigger = *q.postgresEventTrigger;
    const auto identity = [&](const auto &name) { return d->objectKey(kind, q.context, {name}, {}); };
    const auto state = [&](const auto &key) -> std::optional<bool> {
      const auto found = d->objects.find(key);
      return found == d->objects.end() ? std::nullopt : std::optional{found->second.has_value()};
    };
    const auto origin = q.origin;
    const auto error = [&](std::string message) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    const auto primary = identity(trigger.name);
    const auto present = state(primary);
    if (trigger.action == Action::Create && present == true)
      return error("event trigger is already declared in this script");
    if (trigger.action != Action::Create && present == false) {
      if (trigger.guarded) return {};
      return error("event trigger was dropped or renamed earlier in this script");
    }
    const bool create = trigger.action == Action::Create;
    const bool drop = trigger.action == Action::Drop;
    if (!create && !drop && !trigger.rename) return {};
    std::optional<Impl::ObjectKey> renamed;
    if (trigger.rename) {
      renamed = identity(*trigger.rename);
      if (state(*renamed) == true || *trigger.rename == trigger.name)
        return error("event trigger rename destination already exists");
    }
    const auto charge = sizeof(primary) + sizeof(CatalogObjectDefinition) +
        2 * (q.context.database.size() + trigger.name.size() + (trigger.rename ? trigger.rename->size() : 0));
    if (d->objects.size() + !present.has_value() + (renamed && !state(*renamed).has_value()) > 4096 ||
        charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, origin, "script event triggers exceed the object/byte budget"};
    d->bytes += charge;
    if (!create) d->putObject(primary, std::nullopt);
    if (!drop) {
      const auto &name = trigger.rename ? *trigger.rename : trigger.name;
      d->putObject(renamed ? *renamed : primary,
                   CatalogObjectDefinition{kind, q.context.database, {}, name, {}, "PostgreSQL event trigger"});
    }
    return {};
  }
  if (q.postgresForeignData) return d->observePostgresForeignData(q);
  if (q.oracleDatabaseLink) {
    const auto &link = *q.oracleDatabaseLink;
    using Action = OracleDatabaseLinkAction;
    using Mode = OracleDatabaseLinkMode;
    constexpr auto kind = CatalogObjectKind::DatabaseLink;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    // A private link belongs to the connected user even after CURRENT_SCHEMA changes.
    auto owner = q.context;
    if (d->oracleSessionSchema) owner.schema = d->names.schema;
    if (edb) owner.schema = link.publicLink ? "public" : std::string{};
    else if (link.publicLink) owner.schema = "PUBLIC";
    const auto key = d->objectKey(kind, owner, {link.name}, {});
    const auto found = d->objects.find(key);
    const bool known = found != d->objects.end();
    const bool present = known && found->second.has_value();
    const auto issue = [&](std::string message, SourceRange origin) -> std::optional<Diagnostic> {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
    };
    if (link.action == Action::Create && present) {
      if (link.guarded) return {};
      return issue("this database link already exists in the script", link.nameOrigin);
    }
    if (link.action != Action::Create && known && !present) {
      if (link.guarded) return {};
      return issue("this database link was dropped earlier in the script", link.nameOrigin);
    }
    if (link.action == Action::Alter) {
      if (edb) return {};
      if (!present || !found->second->oracleDatabaseLinkState) return {};
      const auto &state = *found->second->oracleDatabaseLinkState;
      if (link.shared != state.shared)
        return issue("ALTER DATABASE LINK must preserve the link's SHARED mode", link.nameOrigin);
      if (!link.shared && link.mode == Mode::FixedUser) {
        if (state.mode == Mode::ConnectedUser || state.mode == Mode::CurrentUser)
          return issue("a connected-user or current-user database link has no stored password to change", link.nameOrigin);
        if (state.mode == Mode::FixedUser && link.connection->user != state.fixedUser)
          return issue("ALTER DATABASE LINK cannot change the fixed username", link.connection->origin);
      }
      if (link.authentication && link.authentication->password && !state.authenticationUser.empty() &&
          link.authentication->user != state.authenticationUser)
        return issue("ALTER SHARED DATABASE LINK cannot change the authentication username", link.authentication->origin);
      return {};
    }
    const auto &identity = std::get<1>(key);
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + sizeof(OracleDatabaseLinkState) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size()) +
        (link.connection ? link.connection->user.size() : 0) +
        (link.authentication ? link.authentication->user.size() : 0);
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script database links exceed the object/byte budget"};
    if (!edb) d->finish();
    d->bytes += charge;
    if (link.action == Action::Drop) {
      d->putObject(key, std::nullopt);
    } else {
      CatalogObjectDefinition object{kind, identity.database, identity.schema, link.name, {},
                                     edb ? "EDB database link" : "Oracle database link"};
      if (!link.guarded || known)
        object.oracleDatabaseLinkState = std::make_shared<OracleDatabaseLinkState>(OracleDatabaseLinkState{
            link.mode, link.shared, link.connection ? link.connection->user : std::string{},
            link.authentication ? link.authentication->user : std::string{}});
      d->putObject(key, std::move(object));
    }
    return {};
  }
  if (q.oracleSynonym) {
    const auto &synonym = *q.oracleSynonym;
    using Action = OracleSynonymAction;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (synonym.name.empty() || (synonym.action == Action::Create && synonym.target.empty()))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "missing synonym name or target"};
    auto name = synonym.publicSynonym ? std::vector<std::string>{edb ? "public" : "PUBLIC", synonym.name.back()}
                                     : synonym.name;
    if (edb && name.size() == 1) {
      if (synonym.action == Action::Create) {
        if (!q.context.schema.empty()) name.insert(name.begin(), q.context.schema);
        else if (q.context.postgresSearchPath || q.context.postgresSearchPathUnknown) return {};
      } else {
        for (const auto &schema : edbLookupSchemas(q.context)) {
          if (schema == "$user") return {};
          const std::vector<std::string> qualified{schema, name.front()};
          if (!findOracleSynonym(q.context, qualified)) continue;
          name = qualified;
          break;
        }
      }
    }
    constexpr auto kind = CatalogObjectKind::Synonym;
    const auto key = d->objectKey(kind, q.context, name, {});
    const auto found = d->objects.find(key);
    const bool known = found != d->objects.end();
    const bool present = known ? found->second.has_value() : edb && findOracleSynonym(q.context, name).has_value();
    if (synonym.action == Action::Create) {
      if (present && synonym.guarded) return {};
      if ((present && !synonym.replace) || ((edb || !synonym.publicSynonym) && findTable(q.context, name)))
        return Diagnostic{DiagnosticCode::DuplicateAlias, synonym.nameOrigin,
                          "an object with this synonym name already exists"};
    } else if (known && !present && !synonym.guarded) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, synonym.nameOrigin,
                        "the synonym was dropped earlier in this script"};
    }
    if (synonym.action != Action::Create && synonym.action != Action::Drop) return {};
    const auto &identity = std::get<1>(key);
    auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) +
        2 * (identity.database.size() + identity.schema.size() + identity.name.size());
    if (synonym.action == Action::Create) {
      charge += sizeof(OracleSynonymReference) + q.context.schema.size();
      for (const auto &part : synonym.target) charge += sizeof(part) + part.size();
    }
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script synonyms exceed the object/byte budget"};
    if (!edb) d->finish(); // Oracle synonym DDL commits separately from the current transaction.
    d->bytes += charge;
    if (synonym.action == Action::Drop) {
      d->putObject(key, std::nullopt);
      return {};
    }
    CatalogObjectDefinition object{kind, identity.database, identity.schema, synonym.name.back(), {},
                                   edb ? "EDB synonym" : "Oracle synonym"};
    if (!synonym.guarded || known) {
      auto reference = std::make_shared<OracleSynonymReference>();
      reference->target = synonym.target;
      if (reference->target.size() == 1) {
        auto schema = q.context.schema;
        if (edb && synonym.databaseLink.empty()) {
          if (const auto relation = findTable(q.context, reference->target)) schema = relation->schema;
        }
        reference->target.insert(reference->target.begin(), std::move(schema));
      }
      reference->remote = !synonym.databaseLink.empty();
      object.oracleSynonym = std::move(reference);
    }
    d->putObject(key, std::move(object));
    return {};
  }
  if (q.postgresExtension) {
    if (!postgresExtensionMembershipOnly(q.postgresExtension->action)) d->inherited = false;
    return {};
  }
  if (q.kind == StatementKind::Call) {
    invalidate();
    return {};
  }
  if (q.package) {
    const auto &package = *q.package;
    const bool edb = program.sourceExtension == SqlExtension::EdbAdvancedServer;
    if (package.drop && package.bodyOnly) {
      if (!edb) d->finish();
      return {}; // A body drop keeps the public specification and its declarations.
    }
    const auto owner = d->key(q.context, package.name);
    auto charge = sizeof(Key) + owner.database.size() + owner.schema.size() + owner.name.size();
    Impl::Package declared;
    for (const auto &member : package.declarations) {
      const bool procedure = member.kind == PackageDeclarationKind::Procedure;
      if (!procedure && member.kind != PackageDeclarationKind::Function) {
        if (edb && (member.kind == PackageDeclarationKind::Variable || member.kind == PackageDeclarationKind::Constant)) {
          charge += sizeof(PackageVariableDefinition) + member.name.size() + typeSyntaxBytes(member.type);
          if (declared.variables.size() >= 4096 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script package variable budget exceeded"};
          declared.variables.push_back({member.name, member.type, member.kind == PackageDeclarationKind::Constant});
        } else if (edb && (member.kind == PackageDeclarationKind::RecordType ||
                          member.kind == PackageDeclarationKind::RefCursorType)) {
          charge += sizeof(PackageTypeDefinition) + member.name.size();
          if (member.cursorResult) charge += typeSyntaxBytes(*member.cursorResult);
          for (const auto &field : member.recordFields)
            charge += sizeof(field) + field.name.size() + typeSyntaxBytes(field.type);
          if (declared.types.size() >= 4096 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, member.origin, "script EDB package type budget exceeded"};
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
      routine.resultType = typeCategory(member.type.name, d->dialect);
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
      if (declared.routines.size() >= 1024 || charge > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package signature budget exceeded"};
    }
    if ((d->packages.size() >= 1024 && !d->packages.count(owner)) ||
        charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script package declaration budget exceeded"};
    if (!edb) d->finish(); // Oracle package DDL implicitly commits.
    if (d->transactionStart) d->remember(d->packages, d->packageUndo, owner);
    d->packages.insert_or_assign(owner, std::move(declared));
    if (!package.bodyOnly) d->staleOracleSignatures.erase({owner, OracleRoutineObject::Package});
    d->bytes += charge;
    const Impl::ObjectKey object{CatalogObjectKind::Package, owner, {}};
    if (package.drop) d->putObject(object, {});
    else d->putObject(object, CatalogObjectDefinition{CatalogObjectKind::Package,
        owner.database, owner.schema, owner.name, {}, edb ? "SPL package" : "PL/SQL package"});
    return {};
  }
  if (const auto &partition = q.sqlServerPartitionDdl) {
    using Action = SqlServerPartitionAction;
    constexpr auto function = CatalogObjectKind::PartitionFunction;
    constexpr auto scheme = CatalogObjectKind::PartitionScheme;
    const auto kind = sqlServerPartitionSchemeAction(partition->action) ? scheme : function;
    const auto identity = d->objectKey(kind, q.context, {partition->name}, {});
    const auto previous = d->objects.find(identity);
    const bool known = previous != d->objects.end();
    const bool present = known && previous->second.has_value();
    if (q.kind == StatementKind::Create && present)
      return Diagnostic{DiagnosticCode::DuplicateAlias, partition->nameOrigin,
                        "SQL Server partition object already exists in this script"};
    if (q.kind != StatementKind::Create && known && !present)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                        "SQL Server partition object has already been dropped in this script"};
    if (partition->action == Action::DropScheme) {
      const auto &key = std::get<1>(identity);
      for (const auto &[table, relation] : d->relations)
        if (table.database == key.database && relation.state == State::Present &&
            relation.table.sqlServerPartitionScheme &&
            columnNameEquals(*relation.table.sqlServerPartitionScheme, partition->name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                            "a table in this script still uses this partition scheme"};
    }
    if (partition->action == Action::DropFunction) {
      const auto &key = std::get<1>(identity);
      for (const auto &[dependent, definition] : d->objects)
        if (std::get<0>(dependent) == scheme && std::get<1>(dependent).database == key.database &&
            definition && columnNameEquals(definition->parent, partition->name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->nameOrigin,
                            "a partition scheme in this script still references this function"};
    }
    if (partition->action == Action::CreateScheme) {
      const auto input = d->objects.find(d->objectKey(function, q.context, {*partition->function}, {}));
      if (input != d->objects.end()) {
        if (!input->second)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                            "the partition function referenced by this scheme has been dropped"};
        const auto count = input->second->sqlServerPartitionCount;
        if (!partition->allFilegroups && count && partition->filegroups.size() < *count)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin,
                            "the partition scheme needs at least one filegroup per partition"};
      }
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) +
        2 * partition->name.size() + 2 * q.context.database.size() +
        (partition->function ? partition->function->size() : 0);
    if ((!known && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, partition->origin, "script partition context exceeds its budget"};
    if (q.kind == StatementKind::Drop) {
      d->putObject(identity, {});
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
      d->putObject(identity, std::move(entry));
    } else if (kind == function && present && previous->second->sqlServerPartitionCount) {
      auto entry = *previous->second;
      auto &count = *entry.sqlServerPartitionCount;
      if (partition->action == Action::SplitFunction) {
        if (count == 15000)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function already has 15000 partitions"};
        ++count;
      } else {
        if (count <= 1)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, partition->origin, "partition function has no boundary to merge"};
        --count;
      }
      d->putObject(identity, std::move(entry));
    } else return {};
    d->bytes += charge;
    return {};
  }
  if (q.sqlServerCreateStatistics || !q.sqlServerDropStatistics.empty()) {
    const auto count = q.sqlServerCreateStatistics ? 1 : q.sqlServerDropStatistics.size();
    if (count > 1024 || d->objects.size() > 1024 - count)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds object budget"};
    struct Change {
      Impl::ObjectKey key;
      std::optional<CatalogObjectDefinition> object;
    };
    std::vector<Change> changes;
    std::size_t charge = 0;
    const auto record = [&](const std::vector<std::string> &table, const std::string &name, bool create) {
      auto relation = d->key(q.context, table);
      if (const auto resolved = findTable(q.context, table))
        relation = d->key({resolved->database, resolved->schema, d->dialect}, {resolved->name});
      auto key = d->key({relation.database, relation.schema, d->dialect}, {name});
      constexpr auto kind = CatalogObjectKind::Statistic;
      charge += sizeof(Change) + 2 * (key.database.size() + key.schema.size() + name.size() + relation.name.size());
      Change change{{kind, key, relation.name}, {}};
      if (create)
        change.object = CatalogObjectDefinition{kind, key.database, key.schema, name, relation.name, "script declaration"};
      changes.push_back(std::move(change));
    };
    if (const auto &statistics = q.sqlServerCreateStatistics)
      record(statistics->table, statistics->name, true);
    else
      for (const auto &target : q.sqlServerDropStatistics)
        record(target.table, target.name, false);
    if (charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script statistics context exceeds byte budget"};
    for (auto &change : changes) d->putObject(std::move(change.key), std::move(change.object));
    d->bytes += charge;
    return {};
  }
  if (q.oracleRoutineAlter) {
    const auto &alter = *q.oracleRoutineAlter;
    if (alter.object == OracleRoutineObject::Trigger) return {};
    if (alter.compile && alter.part != OraclePackageCompilePart::Body &&
        (!alter.reuseSettings || std::any_of(alter.settings.begin(), alter.settings.end(), [](const auto &setting) {
          return setting.parameter == "PLSQL_CCFLAGS";
        }))) {
      // A new compiler environment can change conditional declarations.
      const auto identity = std::make_pair(d->key(q.context, alter.name), alter.object);
      if (!d->staleOracleSignatures.count(identity)) {
        const auto &key = identity.first;
        const auto charge = sizeof(identity) + 4 * sizeof(void *) + key.database.size() + key.schema.size() + key.name.size();
        if (d->staleOracleSignatures.size() >= 1024 || charge > 8 * 1024 * 1024 - d->bytes)
          return Diagnostic{DiagnosticCode::ResourceLimit, alter.nameOrigin, "script routine context exceeds its budget"};
        d->staleOracleSignatures.insert(identity);
        d->bytes += charge;
      }
      if (alter.object != OracleRoutineObject::Package) {
        const bool procedure = alter.object == OracleRoutineObject::Procedure;
        d->routines.erase(std::remove_if(d->routines.begin(), d->routines.end(), [&](const auto &routine) {
          if (!routine.packageName.empty() || routine.procedure != procedure) return false;
          const auto key = d->packageKey(routine.database, routine.schema, routine.name);
          const auto &target = identity.first;
          return key.database == target.database && key.schema == target.schema && key.name == target.name;
        }), d->routines.end());
      }
    }
    return {};
  }
  if (q.druidIngestion && q.source && q.targetReference && !q.targetReference->name.empty()) {
    const auto &reference = q.targetReference->name;
    const auto identity = d->key(q.context, reference);
    auto table = d->output(program, q.source);
    const auto previous = findTable(q.context, reference);
    if (previous && previous->kindKnown && previous->kind != ObjectKind::Table)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Druid ingestion target must be a datasource"};
    if (q.druidIngestion->overwrite != DruidOverwriteMode::All) {
      if (previous) {
        std::unordered_set<std::string_view> loaded;
        for (const auto &column : table.columns) loaded.insert(column.name);
        std::vector<ColumnDefinition> retained;
        for (const auto &column : previous->columns)
          if (!loaded.count(column.name)) retained.push_back(column);
        table.columns.insert(table.columns.end(), retained.begin(), retained.end());
        table.complete &= previous->complete;
        table.arityKnown &= previous->arityKnown;
      } else if (!tableLookupComplete(q.context, reference)) {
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
    return d->put(identity, {State::Present, std::move(table)}, q.origin);
  }
  if (!q.ddl)
    return {};
  const auto &ddl = *q.ddl;
  if (d->dialect == Dialect::SQLServer && q.kind == StatementKind::Drop &&
      (ddl.object == ObjectKind::Function || ddl.object == ObjectKind::Procedure)) {
    const auto drop = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto key = d->key(q.context, name);
      RoutineDefinition entry;
      entry.database = key.database;
      entry.schema = key.schema;
      entry.name = key.name;
      entry.procedure = ddl.object == ObjectKind::Procedure;
      return d->recordRoutine(std::move(entry), true, q.origin);
    };
    if (ddl.names.empty()) return drop(ddl.name);
    for (const auto &name : ddl.names)
      if (auto diagnostic = drop(name)) return diagnostic;
    return {};
  }
  if (ddl.mySqlTablespace) return d->observeMySqlTablespace(q);
  if (program.sourceProfile(q) == DialectProfile{Dialect::MySQL} && ddl.object == ObjectKind::Table) {
    const auto checkTablespace = [&](const std::string &name, SourceRange origin) -> std::optional<Diagnostic> {
      const auto existing = d->objects.find(d->objectKey(CatalogObjectKind::Tablespace, q.context, {name}, {}));
      if (existing != d->objects.end() && (!existing->second || existing->second->mySqlUndoActive.has_value()))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "an InnoDB table cannot use a dropped or undo tablespace"};
      return {};
    };
    if (q.kind == StatementKind::Create && !ddl.tablespace.empty())
      if (auto error = checkTablespace(ddl.tablespace, q.origin)) return error;
    for (const auto &action : ddl.actions)
      if (action.kind == AlterKind::MySqlSetTablespace && action.name)
        if (auto error = checkTablespace(*action.name, action.origin)) return error;
  }
  if (ddl.postgresPartitionLink && ddl.postgresPartitionLink->polarSkipConstraintValidation &&
      d->polarEffectiveSkipPartitionValidation == false)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, *ddl.postgresPartitionLink->polarSkipConstraintValidation,
                      "NOCHECK_CONSTRAINT requires polar_enable_skip_partition_constraint_check to be enabled"};
  if (ddl.object == ObjectKind::Type) {
    if (d->dialect != Dialect::SQLServer) return d->observePostgresType(q, *this);
    if (ddl.name.empty() || (q.kind != StatementKind::Create && q.kind != StatementKind::Drop)) return {};
    auto typeContext = q.context;
    if (typeContext.schema.empty()) typeContext.schema = "dbo";
    const bool create = q.kind == StatementKind::Create;
    auto key = d->objectKey(CatalogObjectKind::Type, typeContext, ddl.name, {});
    if (!create)
      if (const auto type = findSqlServerType(typeContext, ddl.name))
        key = d->objectKey(CatalogObjectKind::Type, typeContext, {type->schema, type->name}, {});
    const auto existing = d->objects.find(key);
    if (existing != d->objects.end() && create == existing->second.has_value()) {
      if (!create && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
          create ? "table type already declared in this script" : "type already dropped in this script"};
    }
    const auto charge = sizeof(Impl::Objects::value_type) + 3 * (q.origin.end - q.origin.begin) +
        ddl.definitions.size() * (sizeof(ColumnDefinition) + sizeof(SqlType));
    if ((existing == d->objects.end() && d->objects.size() >= 4096) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table type context exceeds its budget"};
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
    d->putObject(std::move(key), std::move(entry));
    d->bytes += charge;
    return {};
  }
  if (ddl.duckDbMacro) return d->observeDuckDbMacro(program, q);
  constexpr auto tableGroup = CatalogObjectKind::TableGroup;
  if (ddl.object == ObjectKind::TableGroup && !ddl.name.empty()) {
    const auto key = d->objectKey(tableGroup, q.context, ddl.name, {});
    const auto entry = d->objects.find(key);
    const auto known = entry == d->objects.end() ? std::optional<bool>{} :
                                                   std::optional{entry->second.has_value()};
    const bool create = q.kind == StatementKind::Create;
    const bool drop = q.kind == StatementKind::Drop;
    if (create && known == true) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already created in this script"};
    }
    if (!create && known == false) {
      if (drop && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "table group already dropped in this script"};
    }
    for (const auto &member : ddl.oceanBaseTableGroupMembers) {
      const auto relation = findTable(q.context, member.table);
      if (!relation && tableLookupComplete(q.context, member.table))
        return Diagnostic{DiagnosticCode::UnknownTable, member.origin, "table group member does not exist"};
      if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, member.origin, "table group members must be tables"};
    }
    if (!create && !drop) return {};
    const auto &name = ddl.name.back();
    const auto charge = sizeof(key) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((!known.has_value() && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "script table group context exceeds its budget"};
    d->bytes += charge;
    if (create) {
      d->putObject(key, CatalogObjectDefinition{tableGroup, {}, {}, name, {}, "OceanBase table group"});
    } else {
      d->putObject(key, std::nullopt);
    }
    return {};
  }
  for (const auto &option : ddl.distribution) {
    if (option.kind != DistributionOptionKind::TableGroup) continue;
    const auto *name = std::get_if<std::string>(&option.value);
    if (!name || name->empty()) continue;
    const auto entry = d->objects.find(d->objectKey(tableGroup, q.context, {*name}, {}));
    if (entry != d->objects.end() && !entry->second)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, option.origin, "table group already dropped in this script"};
  }
  const bool tableChanged = ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop ||
       q.kind == StatementKind::Truncate || q.kind == StatementKind::Rename);
  if (tableChanged && (program.sourceExtension == SqlExtension::SpannerPostgres || program.sourceExtension == SqlExtension::Spanner))
    if (const auto issue = d->spannerStreamDependency(q)) return issue;
  const bool indexChanged = ddl.object == ObjectKind::Index && !ddl.indexedTable.empty() &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Drop);
  if (!d->mysqlHandlers.empty() && (tableChanged || indexChanged)) {
    for (auto &[alias, handler] : d->mysqlHandlers) {
      (void)alias;
      if (!handler.open) continue;
      const auto source = d->key(q.context, handler.table);
      const auto affects = [&](const auto &target) {
        const auto key = d->key(q.context, target);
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
  if (ddl.athenaPartitionChange) return {};
  if (program.sourceExtension == SqlExtension::Dameng && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Drop || q.kind == StatementKind::Rename ||
       std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
         return action.kind == AlterKind::RenameTable;
       })))
    d->names.damengIdentityInsert.reset();
  if (ddl.definitions.size() > 8192 || ddl.columns.size() > 8192 ||
      ddl.actions.size() > 8192)
    return Diagnostic{DiagnosticCode::ResourceLimit, q.origin,
                      "script declaration column/action budget exceeded"};
  if (d->dialect == Dialect::PostgreSQL &&
      ((usesCoreSqlGrammar(program.sourceExtension) &&
        (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema)) ||
       (program.sourceExtension == SqlExtension::OpenGauss && ddl.object == ObjectKind::Database)) &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop)) {
    if (!ddl.postgresNamespace || ddl.postgresNamespace->elements.empty() || ddl.name.empty())
      return d->observePostgresNamespace(q);
    const auto checkpoint = d->checkpoint();
    const bool standalone = !d->transactionStart;
    if (standalone) d->begin();
    auto error = d->observePostgresNamespace(q);
    for (const auto child : ddl.postgresNamespace->elements) {
      if (error) break;
      error = observe(program, child);
    }
    if (error) d->rewind(checkpoint);
    if (standalone) d->finish();
    return error;
  }
  if (d->dialect == Dialect::MonetDb && q.kind == StatementKind::Drop &&
      ddl.object == ObjectKind::Schema && !q.context.schema.empty() &&
      ((!ddl.name.empty() && d->canonical(ddl.name.back()) == d->canonical(q.context.schema)) ||
       std::any_of(ddl.names.begin(), ddl.names.end(), [&](const auto &name) {
         return !name.empty() && d->canonical(name.back()) == d->canonical(q.context.schema);
       })))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "MonetDB cannot drop the current schema"};
  if (d->dialect == Dialect::H2 && ddl.object == ObjectKind::Schema && !ddl.name.empty()) {
    const auto schema = d->key(q.context, {ddl.name.back(), ""});
    const auto current = d->h2SchemaState(schema);
    const auto identity = d->objectKey(CatalogObjectKind::Schema, q.context, ddl.name, {});
    const bool create = q.kind == StatementKind::Create;
    if (create && current == State::Present) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema is already declared: " + ddl.name.back()};
    }
    if (create && ddl.ifNotExists && current == State::Unknown) return {};
    if (q.kind == StatementKind::Drop && current == State::Absent) {
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 schema was already dropped: " + ddl.name.back()};
    }
    if (!create && q.kind != StatementKind::Drop) return {};
    const auto owns = [&](const Key &object) {
      return object.database == schema.database && object.schema == schema.schema;
    };
    if (!create && ddl.dropBehavior != DropBehavior::Cascade &&
        (std::any_of(d->relations.begin(), d->relations.end(), [&](const auto &relation) {
           return owns(relation.first) && relation.second.state == State::Present;
         }) || std::any_of(d->objects.begin(), d->objects.end(), [&](const auto &object) {
           return owns(std::get<1>(object.first)) && object.second.has_value();
         })))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DROP SCHEMA requires an empty schema or CASCADE"};
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + ddl.name.back().size() * 2;
    if ((current == State::Unknown && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "H2 schema catalog exceeds its budget"};
    d->bytes += charge;
    if (create) {
      d->putObject(identity, CatalogObjectDefinition{CatalogObjectKind::Schema, schema.database, {}, ddl.name.back()});
    } else {
      for (auto &[name, relation] : d->relations)
        if (owns(name)) relation = {State::Absent, {}};
      for (auto &[name, object] : d->objects)
        if (owns(std::get<1>(name))) object.reset();
      d->putObject(identity, std::nullopt);
    }
    return {};
  }
  if (d->dialect == Dialect::CnosDb && ddl.object == ObjectKind::Database && !ddl.name.empty()) {
    using Kind = CnosDbDatabaseOptionKind;
    const auto &name = ddl.name.back();
    const auto identity = d->objectKey(CatalogObjectKind::Database, q.context, {name}, {});
    const auto prior = d->objects.find(identity);
    const bool created = q.kind == StatementKind::Create;
    const bool dropped = q.kind == StatementKind::Drop;
    if (created && prior != d->objects.end() && prior->second) {
      if (ddl.ifNotExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database already exists: " + name};
    }
    if (!created && prior != d->objects.end() && !prior->second) {
      if (dropped && ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB database was dropped: " + name};
    }
    const auto charge = sizeof(identity) + sizeof(CatalogObjectDefinition) + name.size() * 2;
    if ((prior == d->objects.end() && d->objects.size() >= 1024) || charge > 8 * 1024 * 1024 - d->bytes)
      return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database declarations exceed the context budget"};
    if (dropped) {
      std::vector<Key> tables;
      const auto physical = d->canonical(name);
      auto required = charge;
      for (const auto &[key, entry] : d->relations) {
        if (key.database != physical || key.schema != q.context.schema || entry.state != State::Present) continue;
        tables.push_back(key);
        required += d->relationCharge(key, {State::Absent, {}});
      }
      if ((!tables.empty() && d->relations.size() >= 1024) || required > 8 * 1024 * 1024 - d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database drop exceeds the context budget"};
      for (auto &key : tables)
        if (auto error = d->put(std::move(key), {State::Absent, {}}, q.origin)) return error;
      d->bytes += charge;
      d->putObject(identity, std::nullopt);
    } else {
      std::vector<CnosDbDatabaseOption> options;
      if (prior != d->objects.end() && prior->second && prior->second->cnosDbDatabaseOptions)
        options = *prior->second->cnosDbDatabaseOptions;
      for (const auto &option : ddl.cnosDbDatabaseOptions) {
        const auto previous = std::find_if(options.begin(), options.end(),
                                           [&](const auto &other) { return other.kind == option.kind; });
        if (previous == options.end()) options.push_back(option);
        else *previous = option;
      }
      const bool certainCreate = created && (!ddl.ifNotExists || (prior != d->objects.end() && !prior->second));
      if (certainCreate && std::none_of(options.begin(), options.end(),
                                       [](const auto &option) { return option.kind == Kind::Precision; }))
        options.push_back({Kind::Precision, CnosDbPrecision::Nanosecond, {}, {}, {}});
      if (created && !certainCreate) options.clear();
      std::size_t values = 0;
      for (const auto &option : options) {
        values += sizeof(option) + option.spelling.size();
        if (const auto *text = std::get_if<std::string>(&option.value)) values += text->size();
      }
      if (values > 8 * 1024 * 1024 - d->bytes - charge)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "CnosDB database options exceed the context budget"};
      d->bytes += charge + values;
      CatalogObjectDefinition object{CatalogObjectKind::Database, {}, q.context.schema, name};
      object.cnosDbDatabaseOptions = std::make_shared<const std::vector<CnosDbDatabaseOption>>(std::move(options));
      d->putObject(identity, std::move(object));
    }
    return {};
  }
  if (ddl.postgresTablespaceMove) return {}; // Selection can depend on server-side ownership.
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema) {
    if (d->dialect == Dialect::Db2) d->clearDeclarations();
    else invalidate();
    return {};
  }
  if (d->dialect == Dialect::H2 && !ddl.name.empty() && d->h2SchemaState(d->key(q.context,
      ddl.indexedTable.empty() ? ddl.name : ddl.indexedTable)) == State::Absent)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 DDL targets a schema dropped earlier in this script"};
  if (d->dialect == Dialect::Cassandra && ddl.object == ObjectKind::Table &&
      !ddl.name.empty() && d->cqlKeyspaceState(d->key(q.context, ddl.name).schema) == State::Absent)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL table belongs to a dropped keyspace"};
  if (q.context.db2SchemaUnknown) {
    const auto usesCurrent = [](const auto &name) { return name.size() == 1; };
    if (usesCurrent(ddl.name) || usesCurrent(ddl.indexedTable) ||
        std::any_of(ddl.names.begin(), ddl.names.end(), usesCurrent) ||
        std::any_of(ddl.renames.begin(), ddl.renames.end(), [&](const auto &rename) {
          return usesCurrent(rename.first);
        })) {
      d->clearDeclarations();
      return {};
    }
  }
  if (program.sourceExtension == SqlExtension::AuroraDsql && ddl.object == ObjectKind::Table &&
      (q.kind == StatementKind::Create || q.kind == StatementKind::Alter)) {
    const auto reference = [&](const auto &constraint) -> std::optional<Diagnostic> {
      if (constraint.kind != ConstraintKind::ForeignKey) return {};
      const auto child = d->key(q.context, ddl.name);
      const auto parent = d->key(q.context, constraint.referencedTable);
      if (q.kind == StatementKind::Create && !(child < parent) && !(parent < child)) {
        if (!ddl.likeTable.empty()) return {};
        for (const auto &name : constraint.referencedColumns)
          if (std::none_of(ddl.definitions.begin(), ddl.definitions.end(),
                           [&](const auto &column) { return column.name == name; }))
            return Diagnostic{DiagnosticCode::UnknownColumn, constraint.origin, "referenced column does not exist: " + name};
        return {};
      }
      const auto target = findTable(q.context, constraint.referencedTable);
      if (!target) {
        if (tableLookupComplete(q.context, constraint.referencedTable))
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
      if (auto error = reference(constraint)) return error;
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        if (auto error = reference(constraint)) return error;
    for (const auto &action : ddl.actions) {
      if (action.constraint)
        if (auto error = reference(*action.constraint)) return error;
      if (action.column)
        for (const auto &constraint : action.column->constraints)
          if (auto error = reference(constraint)) return error;
    }
  }
  if (ddl.auroraDsqlSequence && ddl.auroraDsqlSequence->ownedBy && !ddl.auroraDsqlSequence->ownedBy->empty()) {
    const auto &owner = *ddl.auroraDsqlSequence->ownedBy;
    const auto origin = ddl.auroraDsqlSequence->origin;
    const std::vector<std::string> tableName(owner.begin(), owner.end() - 1);
    if (const auto table = findTable(q.context, tableName)) {
      if (table->kindKnown && table->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence owner must be a table column"};
      if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
              [&](const auto &column) { return column.name == owner.back(); }))
        return Diagnostic{DiagnosticCode::UnknownColumn, origin, "sequence owner column does not exist: " + owner.back()};
      const auto sequenceSchema = d->key(q.context, ddl.name).schema;
      if (!table->schema.empty() && !sequenceSchema.empty() && table->schema != sequenceSchema)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "sequence and owner table must be in the same schema"};
    } else if (tableLookupComplete(q.context, tableName)) {
      return Diagnostic{DiagnosticCode::UnknownTable, origin, "sequence owner table does not exist"};
    }
  }
  if(ddl.object==ObjectKind::Index || ddl.object==ObjectKind::Sequence) {
    if (ddl.cqlIndex && ddl.name.empty()) return {}; // The server selects the name.
    const auto kind = ddl.object==ObjectKind::Index ?
        CatalogObjectKind::Index : CatalogObjectKind::Sequence;
    const bool mariaSequence = d->dialect == Dialect::MariaDB && ddl.object == ObjectKind::Sequence;
    const bool h2Sequence = d->dialect == Dialect::H2 && ddl.object == ObjectKind::Sequence;
    std::shared_ptr<const SqlType> h2SequenceType;
    if (h2Sequence && q.kind == StatementKind::Create) {
      SqlType type;
      if (ddl.h2SequenceType) {
        const auto &syntax = *ddl.h2SequenceType;
        auto resolved = resolveDeclaredType(syntax, program.sourceProfile(q), TypeUse::Declaration);
        if (!resolved.error.empty())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, std::move(resolved.error)};
        type = std::move(resolved.type);
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Floating &&
              !((type.family == TypeFamily::Numeric || type.family == TypeFamily::Decimal) && type.scale.value_or(0) == 0)))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, syntax.origin, "H2 requires an integral sequence domain"};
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
      const auto key = d->objectKey(kind, q.context, ddl.name, {});
      const auto prior = d->objects.find(key);
      const bool dropped = prior != d->objects.end() && !prior->second;
      if (q.kind == StatementKind::Create && ddl.ifNotExists && !dropped) {
        if (prior != d->objects.end() || findMariaDbSequenceType(q.context, ddl.name)) return {};
        detail.clear();
      } else {
        if (q.kind == StatementKind::Alter && ddl.ifExists &&
            (prior == d->objects.end() || !prior->second) && !findMariaDbSequenceType(q.context, ddl.name)) return {};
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
      const auto &host = owner ? *owner : ddl.indexedTable;
      auto objectContext=q.context;
      if (ddl.object == ObjectKind::Index && name.size() == 1 && !host.empty()) {
        if (auto table = findTable(q.context, host)) {
          objectContext = relationNamespace(q.context, d->dialect, table->database, table->schema);
        } else if (q.context.olapCatalogs) {
          const auto resolved = d->key(q.context, host);
          objectContext = relationNamespace(q.context, d->dialect, resolved.database, resolved.schema);
        } else if (host.size() >= 2) {
          objectContext.schema = host[host.size()-2];
          if ((d->cockroachIndexes || d->olapIndexes) && host.size() == 3) objectContext.database = host.front();
        }
      }
      auto key=d->key(objectContext,name);
      const auto parent = ddl.object == ObjectKind::Index && !host.empty() ? host.back() : std::string{};
      auto objectKey = d->objectKey(kind, objectContext, name, parent);
      std::size_t charge=sizeof(CatalogObjectDefinition)+sizeof(Key)+key.database.size()*2+key.schema.size()*2+key.name.size()*2+parent.size()*2+detail.size();
      std::vector<std::string> keys;
      if (isDorisGrammar(program.sourceExtension) && kind == CatalogObjectKind::Index) {
        // IF NOT EXISTS preserves the original keys. A missing entry in a
        // partial catalog, unlike a script tombstone, does not prove absence.
        const auto prior = d->objects.find(objectKey);
        if (prior != d->objects.end()) {
          if (present && prior->second) {
            if (ddl.ifNotExists) return {};
            return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "当前表已存在索引 " + key.name};
          }
          if (!present && !prior->second && !ddl.ifExists)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "当前表的索引已删除 " + key.name};
        } else if (present && ddl.ifNotExists && !name.empty() && !host.empty() && d->baseCurrent()) {
          const auto wanted = fold(name.back());
          const auto matches = [&](const auto &entry) { return fold(entry) == wanted; };
          if (!matchingTableObjects(q.context, host, kind, 1, matches).empty()) return {};
        }
      }
      if (d->dialect == Dialect::MonetDb && kind == CatalogObjectKind::Index) {
        const auto prior = d->objects.find(objectKey);
        if (present && prior != d->objects.end() && prior->second) {
          if (ddl.ifNotExists) return {};
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "MonetDB index already exists in this schema: " + key.name};
        }
        if (!present && prior != d->objects.end() && !prior->second) {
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
        const auto prior = d->objects.find(objectKey);
        if (present) {
          bool exists = prior != d->objects.end() && prior->second.has_value();
          if (!exists && prior == d->objects.end() && d->baseCurrent() && !d->cqlShadowsBase(key.schema)) {
            const auto original = d->base->listObjects(objectContext, kind, 1024);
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
        } else if (prior != d->objects.end() && !prior->second) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CQL index was dropped earlier in this script: " + key.name};
        }
      }
      FunctionalColumns functional;
      const bool mysqlIndex = kind == CatalogObjectKind::Index && d->dialect == Dialect::MySQL &&
                              program.sourceExtension == SqlExtension::None;
      if (present && mysqlIndex && !ddl.ifNotExists && !ddl.mysqlSpecialIndex) {
        functional = mysqlFunctionalColumns(q, ddl.keys);
        charge += functionalColumnBytes(functional);
      }
      if (renamedKeys) {
        for (const auto &column : *renamedKeys) charge += sizeof(std::string) + column.size();
        keys = *renamedKeys;
      } else if (present && ddl.object == ObjectKind::Index &&
                 (d->dialect == Dialect::SQLServer || d->cockroachIndexes || d->olapIndexes ||
                  (mysqlIndex && !ddl.mysqlSpecialIndex && !ddl.ifNotExists))) {
        for (const auto &entry : ddl.keys) {
          const auto &expression = q.expressions.at(entry.expression);
          if (entry.mysqlExpressionKey || expression.kind != ExprKind::Name || expression.name.size() != 1) { keys.clear(); break; }
          keys.push_back(expression.name.front());
          charge += sizeof(std::string) + keys.back().size();
        }
      }
      if(d->objects.size()>=1024 || charge>8*1024*1024-d->bytes)
        return Diagnostic{DiagnosticCode::ResourceLimit,q.origin,"script object context budget exceeded"};
      d->bytes+=charge;
      if (present) {
        CatalogObjectDefinition object{kind, key.database, key.schema, name.empty() ? std::string{} : name.back(),
                                      parent, detail, std::move(keys)};
        object.mysqlFunctionalColumns = std::move(functional);
        if (h2Sequence) {
          object.schema = std::get<1>(objectKey).schema;
          object.h2SequenceType = h2SequenceType;
        }
        d->putObject(std::move(objectKey), std::move(object));
      } else d->putObject(std::move(objectKey), std::nullopt);
      return {};
    };
    if (h2Sequence) {
      const auto sequence = findH2Sequence(q.context, ddl.name);
      if (q.kind == StatementKind::Create) {
        if (ddl.ifNotExists && !sequence.dropped) return {};
        if (sequence.type)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is already declared"};
      } else if (q.kind == StatementKind::Alter || q.kind == StatementKind::Drop) {
        if (sequence.dropped) {
          if (ddl.ifExists) return {};
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "H2 sequence is absent from the script catalog"};
        }
        if (q.kind == StatementKind::Alter) return {};
      }
    }
    if (d->cockroachIndexes && ddl.object == ObjectKind::Index) {
      if (q.kind == StatementKind::Create) {
        if (ddl.name.empty()) return {}; // Name chosen by the server.
        if (ddl.ifNotExists && !ddl.indexedTable.empty()) {
          const auto matches = [&](const auto &entry) { return entry == ddl.name.back(); };
          if (!matchingTableObjects(q.context, ddl.indexedTable, kind, 1, matches).empty()) return {};
        }
      }
      if (ddl.cockroachIndex && !ddl.cockroachIndex->targets.empty()) {
        const auto &index = *ddl.cockroachIndex;
        const bool drop = q.kind == StatementKind::Drop;
        // Comments and visibility changes preserve the name and key order.
        if (!drop && (q.kind != StatementKind::Alter || !index.renameTo)) return {};
        if (index.targets.size() != (drop ? ddl.names.size() : 1u))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "索引操作的目标数量不一致"};
        // Resolve unqualified names once. Never erase every index of the
        // same name if the table cannot be inferred from the local catalog.
        std::map<Key, std::vector<std::string>> owners;
        if (std::any_of(index.targets.begin(), index.targets.end(), [](const auto &t) { return t.owner.empty(); })) {
          const auto candidates = listObjects(q.context, kind, 1025);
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
        const auto checkpoint = d->checkpoint();
        const bool standalone = !d->transactionStart;
        if (standalone) d->begin();
        std::optional<Diagnostic> error;
        for (std::size_t i = 0; i < index.targets.size() && !error; ++i) {
          const auto &name = drop ? ddl.names[i] : ddl.name;
          if (name.empty()) continue;
          auto owner = index.targets[i].owner;
          if (owner.empty()) {
            const auto known = owners.find(d->key(q.context, name));
            if (known == owners.end() || known->second.empty()) continue;
            owner = known->second;
          }
          std::vector<std::string> previousKeys;
          if (index.renameTo) {
            if (ddl.ifExists) {
              const auto matches = [&](const auto &entry) { return entry == name.back(); };
              if (matchingTableObjects(q.context, owner, kind, 1, matches).empty()) continue;
            }
            previousKeys = tableIndexKeys(q.context, owner, name.back());
          }
          error = put({name.back()}, false, &owner);
          if (!error && index.renameTo) error = put({*index.renameTo}, true, &owner, &previousKeys);
        }
        if (error) d->rewind(checkpoint);
        if (standalone) d->finish();
        return error;
      }
    }
    if(q.kind==StatementKind::Create)return put(ddl.name,true);
    if (q.kind == StatementKind::Alter && ddl.cubridSerialOwner) {
      const auto &owner = *ddl.cubridSerialOwner;
      if (d->key(q.context, ddl.name).schema == d->canonical(owner)) return {};
      const std::vector<std::string> destination{owner, ddl.name.back()};
      if (cubridSerialPresence(q.context, destination) == true)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "CUBRID target schema already has a SERIAL with this name"};
      const auto checkpoint = d->checkpoint();
      const bool standalone = !d->transactionStart;
      if (standalone) d->begin();
      auto error = put(ddl.name, false);
      if (!error) error = put(destination, true);
      if (error) d->rewind(checkpoint);
      if (standalone) d->finish();
      return error;
    }
    if (mariaSequence && q.kind == StatementKind::Alter && ddl.mariaDbSequenceType)
      return put(ddl.name, true);
    if(q.kind==StatementKind::Drop) {
      if(ddl.names.empty())return put(ddl.name,false);
      for(const auto &name:ddl.names)if(auto error=put(name,false))return error;
    }
    return {};
  }
  if (ddl.postgresRefresh) {
    const auto current = findTable(q.context, ddl.name);
    if (!current || current->kind != ObjectKind::MaterializedView) return {};
    auto table = *current;
    table.postgresMaterializedViewPopulated = ddl.postgresRefresh->withData.value_or(true);
    auto identity = d->key(q.context, {table.database, table.schema, table.name});
    const auto prior = d->relations.find(identity);
    const bool inheritsCatalog = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
    return d->put(std::move(identity), {State::Present, std::move(table), inheritsCatalog}, q.origin);
  }
  if (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::View &&
      ddl.object != ObjectKind::MaterializedView && ddl.object != ObjectKind::Projection)
    return {};
  if (q.context.derbySchemaUnknown && ddl.name.size() == 1) return {};
  std::optional<NameResolutionContext> db2iCreateNamespace;
  if (q.context.db2iLibraryLookup && q.kind == StatementKind::Create && ddl.name.size() == 1) {
    if (!q.context.db2iCurrentLibrary) return {};
    db2iCreateNamespace = q.context;
    db2iCreateNamespace->db2iLibraryLookup = false;
    db2iCreateNamespace->schema = *q.context.db2iCurrentLibrary;
  }
  const auto &ddlNames = db2iCreateNamespace ? *db2iCreateNamespace : q.context;
  const auto targetKey = [&](const std::vector<std::string> &name) {
    if (const auto owners = sqlServerOwners(ddlNames, name, false); !owners.empty()) {
      // CREATE declares in the first owner. ALTER and DROP may instead
      // resolve to dbo. Store a single physical key for both spellings.
      if (q.kind != StatementKind::Create) {
        if (const auto target = findTable(ddlNames, name); target && !target->schema.empty())
          return d->relationKey(ddlNames, {target->schema, name.front()});
      }
      return d->relationKey(ddlNames, {owners.front(), name.front()});
    }
    if (ddlNames.db2iLibraryLookup && name.size() == 1)
      if (const auto target = findTable(ddlNames, name))
        return d->relationKey(ddlNames, {target->schema, name.front()});
    return d->relationKey(ddlNames, name);
  };
  auto key = q.kind == StatementKind::Create && d->dialect != Dialect::SQLServer
      ? d->key(ddlNames, ddl.name) : targetKey(ddl.name);
  const bool mysqlTable = d->dialect == Dialect::MySQL && program.sourceExtension == SqlExtension::None &&
                          ddl.object == ObjectKind::Table;
  if (mysqlTable && ddl.temporary) d->mysqlTemporaryLayers = true;
  if (mysqlTable && d->mysqlTemporaryLayers) {
    if (q.kind == StatementKind::Create && ddl.temporary) {
      key.localTemporary = true;
      const auto *local = d->scopedRelation(key, true);
      if (local && local->state == State::Present) {
        if (ddl.ifNotExists) return {};
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "temporary table already declared in this session"};
      }
    } else if (q.kind == StatementKind::Alter) {
      key = d->visibleOwner(key);
    } else if (q.kind == StatementKind::Rename) {
      for (const auto &rename : ddl.renames)
        if (d->visibleOwner(targetKey(rename.first)).localTemporary)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "RENAME TABLE cannot move a temporary table"};
    }
  }
  if (d->dialect == Dialect::SqlAnywhere && !ddl.name.empty() && ddl.object == ObjectKind::Table) {
    const auto *local = d->scopedRelation(key, true);
    const bool localExists = local && local->state == State::Present;
    if (q.kind == StatementKind::Create) {
      key.localTemporary = ddl.sqlAnywhereTemporaryTable && ddl.sqlAnywhereTemporaryTable->local();
      if (!key.localTemporary && localExists)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SQL Anywhere local temporary table already occupies this name in the session"};
      if (key.localTemporary && localExists) {
        if (ddl.ifNotExists) return {};
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "SQL Anywhere local temporary table already exists in this scope"};
      }
    } else if (q.kind == StatementKind::Alter && localExists) {
      key.localTemporary = true;
    }
  }
  if (ddl.derbyTemporaryTable) {
    key.localTemporary = true;
    const auto *local = d->scopedRelation(key, true);
    if (local && local->state == State::Present)
      return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin,
                        "Derby declared temporary table already exists in SESSION"};
  }
  const auto &oracleView = ddl.oracleView;
  if (q.kind == StatementKind::Alter && oracleView) {
    const auto view = findTable(q.context, ddl.name);
    if (!view) {
      if (!ddl.ifExists && tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Oracle view to alter does not exist"};
      return {};
    }
    if (view->kindKnown && view->kind != ddl.object)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle view maintenance targets a different object kind"};
    const auto action = oracleView->action;
    if (action != OracleViewAction::ReadOnly && action != OracleViewAction::ReadWrite) {
      if (action == OracleViewAction::Compile || ddl.object != ObjectKind::View) return {};
      auto definition = *view;
      if (auto diagnostic = alterOracleViewConstraints(definition, *oracleView)) return diagnostic;
      return d->put(std::move(key), {State::Present, std::move(definition)}, q.origin);
    }
    if (view->oracleEditioningView == false)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, oracleView->origin, "only Oracle editioning views can change their read mode"};
    auto definition = *view;
    definition.oracleViewReadOnly = action == OracleViewAction::ReadOnly;
    return d->put(std::move(key), {State::Present, std::move(definition)}, q.origin);
  }
  if (q.kind == StatementKind::Drop && oracleView && oracleView->action == OracleViewAction::PreserveTable) {
    auto view = findTable(q.context, ddl.name);
    if (!view) {
      if (!tableLookupComplete(q.context, ddl.name))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Oracle materialized view to drop does not exist"};
    }
    if (view->kindKnown && view->kind != ObjectKind::MaterializedView) {
      if (ddl.ifExists) return {};
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "PRESERVE TABLE requires an Oracle materialized view"};
    }
    view->kind = ObjectKind::Table;
    view->kindKnown = true;
    return d->put(std::move(key), {State::Present, std::move(*view)}, q.origin);
  }
  const bool explicitPostgresPath = d->dialect == Dialect::PostgreSQL &&
      (q.context.postgresSearchPath || q.context.postgresSearchPathUnknown);
  if (explicitPostgresPath && q.kind == StatementKind::Create && ddl.temporary) key.schema = "pg_temp";
  if (explicitPostgresPath && !ddl.temporary && ddl.name.size() == 1) {
    if (q.kind == StatementKind::Create && key.schema.empty()) return {};
    if (q.kind == StatementKind::Alter) {
      if (!tableLookupComplete(q.context, ddl.name)) return {};
      if (const auto target = findTable(q.context, ddl.name)) key.schema = target->schema;
    }
  }
  const bool spannerViewRules = program.sourceExtension == SqlExtension::Spanner ||
                                program.sourceExtension == SqlExtension::SpannerPostgres;
  if (spannerViewRules) {
    if (q.kind == StatementKind::Drop) {
      const auto &drops = ddl.names.empty() ? std::vector<std::vector<std::string>>{ddl.name} : ddl.names;
      for (const auto &name : drops)
        if (const auto error = d->checkSpannerViewDependencies(q, targetKey(name))) return error;
    }
    if (q.kind == StatementKind::Rename)
      for (const auto &rename : ddl.renames)
        if (const auto error = d->checkSpannerViewDependencies(q, targetKey(rename.first))) return error;
    if (q.kind == StatementKind::Alter)
      for (const auto &action : ddl.actions) {
        const bool relation = action.kind == AlterKind::RenameTable;
        const bool column = action.name && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn);
        if (relation || column)
          if (const auto error = d->checkSpannerViewDependencies(q, key, nullptr, nullptr,
                                                               column ? &*action.name : nullptr, action.origin))
            return error;
      }
  }
  const bool tracksIndexes = (ddl.object == ObjectKind::Table &&
      (hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlAlterIndex) ||
       isDorisGrammar(program.sourceExtension))) ||
      (program.sourceExtension == SqlExtension::StarRocks &&
       (ddl.object == ObjectKind::Table || ddl.object == ObjectKind::MaterializedView));
  const auto putTable = [&](Key identity, TableDefinition table, bool keepIndexes,
                            std::optional<Impl::RelationChange> related = {}) -> std::optional<Diagnostic> {
    Impl::IndexEdits edits;
    if (tracksIndexes && identity.name == key.name)
      if (auto error = d->stageIndexEdits(*this, q, table, keepIndexes, edits))
        return error;
    const auto prior = d->relations.find(key);
    const bool inheritIndexes = keepIndexes &&
        (prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects);
    if (auto error = d->put(std::move(identity), {State::Present, std::move(table), inheritIndexes},
                            q.origin, edits.bytes, std::move(related)))
      return error;
    d->commitIndexEdits(std::move(edits));
    return {};
  };
  if (d->dialect == Dialect::Vertica && q.kind != StatementKind::Create) {
    const bool projectionCommand = ddl.object == ObjectKind::Projection;
    const auto validateProjectionKind = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto relation = findTable(ddlNames, name);
      if (relation && relation->kindKnown &&
          (relation->kind == ObjectKind::Projection ? !projectionCommand :
             projectionCommand && d->relations.count(targetKey(name))))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "this Vertica DDL targets the wrong relation kind: " + name.back()};
      if (projectionCommand && !relation && !ddl.ifExists && d->relations.count(targetKey(name)) &&
          tableLookupComplete(ddlNames, name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "Vertica projection was dropped or renamed earlier: " + name.back()};
      return {};
    };
    if (auto error = validateProjectionKind(ddl.name)) return error;
    for (const auto &name : ddl.names)
      if (auto error = validateProjectionKind(name)) return error;
    if (ddl.verticaProjection && q.kind == StatementKind::Alter) {
      const auto &command = *ddl.verticaProjection;
      auto relation = findTable(ddlNames, ddl.name);
      if (!relation || relation->kind != ObjectKind::Projection) return {};
      using Action = VerticaProjectionAction;
      switch (command.action) {
      case Action::Rename: {
        const std::vector<std::string> destination{key.schema, *command.rename};
        auto context = ddlNames;
        context.database = key.database;
        auto newKey = d->key(context, destination);
        if (!(newKey < key) && !(key < newKey)) return {};
        if (findTable(context, destination))
          return Diagnostic{DiagnosticCode::DuplicateAlias, command.origin, "Vertica projection rename destination already exists"};
        relation->name = *command.rename;
        return putTable(std::move(newKey), std::move(*relation), false,
                        Impl::RelationChange{std::move(key), {State::Absent, {}}});
      }
      case Action::Enable:
      case Action::Disable:
        relation->verticaProjectionEnabled = command.action == Action::Enable;
        break;
      case Action::SetRange:
      case Action::RemoveRange:
        if (relation->verticaProjectionHasRange == false)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, command.origin,
                            "Vertica ALTER PARTITION RANGE requires an existing range projection"};
        relation->verticaProjectionHasRange = command.action == Action::SetRange &&
            (q.expressions.at(command.lower).kind != ExprKind::Null ||
             q.expressions.at(command.upper).kind != ExprKind::Null);
        break;
      default: return {};
      }
      return putTable(std::move(key), std::move(*relation), true);
    }
  }
  if (ddl.snowflakeDynamicTable && q.kind != StatementKind::Create) {
    const auto &dynamic = *ddl.snowflakeDynamicTable;
    const auto checkTarget = [&](const std::vector<std::string> &name) -> std::optional<Diagnostic> {
      const auto relation = findTable(ddlNames, name);
      if (relation && !relation->snowflakeDynamicTable) {
        const auto local = d->relations.find(targetKey(name));
        if ((relation->kindKnown && relation->kind != ObjectKind::Table) ||
            (local != d->relations.end() && local->second.state == State::Present))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                            "Snowflake DYNAMIC TABLE action targets a different relation kind: " + name.back()};
      }
      if (!relation && !ddl.ifExists && tableLookupComplete(ddlNames, name))
        return Diagnostic{DiagnosticCode::UnknownTable, dynamic.origin,
                          "Snowflake dynamic table does not exist: " + name.back()};
      return {};
    };
    if (dynamic.action == SnowflakeDynamicAction::Refresh) {
      if (d->transactionStart)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                          "Snowflake dynamic table refresh cannot run inside a transaction block"};
      std::set<Key> visited;
      for (const auto &name : ddl.names) {
        if (auto error = checkTarget(name)) {
          if (ddl.ifExists) continue;
          return error;
        }
        if (ddl.ifExists && tableLookupComplete(ddlNames, name) && !findTable(ddlNames, name)) continue;
        if (!visited.insert(targetKey(name)).second)
          return Diagnostic{DiagnosticCode::DuplicateAlias, dynamic.origin,
                            "Snowflake dynamic table refresh repeats a target: " + name.back()};
      }
      return {};
    }
    if (auto error = checkTarget(ddl.name)) return error;
    if (q.kind == StatementKind::Alter) {
      auto relation = findTable(ddlNames, ddl.name);
      if (!relation) return {};
      if (dynamic.action == SnowflakeDynamicAction::Rename) {
        const auto &destination = ddl.renames.front().second;
        auto destinationNames = ddlNames;
        destinationNames.database = key.database;
        destinationNames.schema = key.schema;
        auto newKey = d->key(destinationNames, destination);
        if (!(key < newKey) && !(newKey < key)) return {};
        if (findTable(destinationNames, destination))
          return Diagnostic{DiagnosticCode::DuplicateAlias, dynamic.origin,
                            "Snowflake dynamic table rename destination already exists"};
        relation->database = newKey.database;
        relation->schema = newKey.schema;
        relation->name = newKey.name;
        return putTable(std::move(newKey), std::move(*relation), false,
                        Impl::RelationChange{std::move(key), {State::Absent, {}}});
      }
      if (!relation->snowflakeDynamicTable) return {};
      auto catalog = std::make_shared<SnowflakeDynamicTableCatalog>(*relation->snowflakeDynamicTable);
      if (dynamic.action == SnowflakeDynamicAction::Set) {
        if (catalog->transient && dynamic.retentionDays && *dynamic.retentionDays > 1)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                            "Snowflake transient dynamic tables can retain data for at most one day"};
        if (dynamic.lag) {
          catalog->lag = dynamic.lag;
          catalog->schedulerEnabled = true;
        }
        if (dynamic.schedulerEnabled) {
          if (*dynamic.schedulerEnabled && !catalog->lag)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, dynamic.origin,
                              "Snowflake dynamic table scheduling needs TARGET_LAG"};
          catalog->schedulerEnabled = *dynamic.schedulerEnabled;
          if (!catalog->schedulerEnabled) catalog->lag.reset();
        }
        if (dynamic.warehouse) catalog->warehouse = dynamic.warehouse;
      } else {
        catalog->suspended = dynamic.action == SnowflakeDynamicAction::Suspend;
      }
      relation->snowflakeDynamicTable = std::move(catalog);
      return putTable(std::move(key), std::move(*relation), true);
    }
  }
  if (q.kind == StatementKind::Drop) {
    const auto names = ddl.names.empty()
                           ? std::vector<std::vector<std::string>>{ddl.name}
                           : ddl.names;
    if (program.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL} &&
        (ddl.object == ObjectKind::View || ddl.object == ObjectKind::MaterializedView)) {
      // Check every target before recording any removal. IF EXISTS suppresses
      // an absent view, not a table or materialized view with the same name.
      for (const auto &name : names) {
        if (name.empty()) continue;
        const auto target = findTable(q.context, name);
        if (target && target->kindKnown && target->kind != ddl.object)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "删除的视图与现有对象类型不一致：" + name.back()};
        if (!target && !ddl.ifExists && tableLookupComplete(q.context, name))
          return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "要删除的视图不存在：" + name.back()};
      }
    }
    if (d->dialect == Dialect::PostgreSQL && ddl.object == ObjectKind::Table) {
      std::set<std::uint64_t> inheritanceRoots;
      bool mayHaveDescendants = false;
      for (const auto &name : names) {
        const auto current = findTable(q.context, name);
        if (!current) continue;
        if (program.sourceExtension == SqlExtension::None && current->kindKnown &&
            (current->kind == ObjectKind::View || current->kind == ObjectKind::MaterializedView))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "DROP TABLE 不能用于删除视图：" + current->name};
        if (ddl.postgresForeignTable ? !current->postgresForeignServer : current->postgresForeignServer.has_value())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "DROP TABLE and DROP FOREIGN TABLE address different relation kinds"};
        if (current->postgresTableIdentity) {
          inheritanceRoots.insert(current->postgresTableIdentity);
          mayHaveDescendants |= !current->noDescendantsKnown;
        }
      }
      if (ddl.dropBehavior != DropBehavior::Cascade && mayHaveDescendants &&
          !d->postgresInheritanceDescendants(std::move(inheritanceRoots)).empty())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "a PostgreSQL table in this script still inherits the target"};
    }
    if (program.sourceExtension == SqlExtension::Db2ForZos && ddl.object == ObjectKind::Table)
      for (const auto &name : names)
        if (const auto table = findTable(ddlNames, name); table && table->db2zTable &&
            table->db2zTable->restrictOnDrop && table->db2zTable->restrictOnDrop->value)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "Db2 for z/OS table is protected by RESTRICT ON DROP: " + table->name};
    for (const auto &name : names) {
      if (ddlNames.db2iLibraryLookup && name.size() == 1 && !tableLookupComplete(ddlNames, name)) continue;
      auto target = targetKey(name);
      // DROP TEMPORARY never eliminates a permanent declaration, even
      // when IF EXISTS finds no temporary table in this script.
      if (mysqlTable && ddl.temporary) {
        target.localTemporary = true;
      } else if (d->layeredRelation(target) && ddl.object == ObjectKind::Table) {
        if (const auto *local = d->scopedRelation(target, true); local && local->state == State::Present)
          target.localTemporary = true;
      }
      if (explicitPostgresPath && name.size() == 1) {
        if (!tableLookupComplete(q.context, name)) continue;
        const auto table = findTable(q.context, name);
        if (!table) continue;
        target.schema = table->schema;
      }
      if (auto error = d->put(target, {State::Absent, {}}, q.origin))
        return error;
      if (d->dialect == Dialect::MonetDb && ddl.object == ObjectKind::Table)
        d->updateMonetDbIndexParents(target);
      if (d->dialect == Dialect::Cassandra && ddl.object == ObjectKind::Table) {
        for (auto index = d->objects.begin(); index != d->objects.end();) {
          const auto &identity = std::get<1>(index->first);
          if (std::get<0>(index->first) == CatalogObjectKind::Index && index->second &&
              identity.database == target.database && identity.schema == target.schema &&
              index->second->parent == target.name)
            index = d->objects.erase(index);
          else ++index;
        }
      }
    }
    // CASCADE can affect dependent objects outside the declared table itself.
    if (ddl.dropBehavior == DropBehavior::Cascade ||
        ddl.dropBehavior == DropBehavior::CascadeConstraints)
      invalidate();
    return {};
  }
  const bool replacingView = q.kind == StatementKind::Alter && ddl.object == ObjectKind::View && q.source;
  if (q.kind == StatementKind::Create || replacingView) {
    const bool nativeOracleView = program.sourceDialect == Dialect::Oracle &&
        usesCoreSqlGrammar(program.sourceExtension) && ddl.object == ObjectKind::View;
    const bool onPrebuilt = oracleView && oracleView->build == OracleMaterializedBuild::Prebuilt;
    if (ddl.spannerViewSecurity) {
      const auto target = findTable(q.context, ddl.name);
      if (target && (!ddl.orReplace || (target->kindKnown && target->kind != ObjectKind::View)))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "Spanner view name already belongs to a relation"};
    }
    if (replacingView) {
      const auto target = findTable(q.context, ddl.name);
      if (!target && tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "view to alter does not exist"};
      if (target && target->kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "view definition targets a different object kind"};
    }
    std::optional<Impl::RelationChange> db2iReplacement;
    std::shared_ptr<const Db2iObjectOptions> inheritedDb2iNames;
    if (isDb2ForI(program.sourceExtension)) {
      const auto logical = d->relationKey(ddlNames, ddl.name);
      const auto previous = d->relations.find(logical);
      const bool exists = previous != d->relations.end() && previous->second.state == State::Present;
      const auto *system = ddl.db2iObject && ddl.db2iObject->systemName ?
          &*ddl.db2iObject->systemName : nullptr;
      if (exists && logical.name != key.name) {
        if (!ddl.orReplace || system || previous->second.table.kind != ddl.object)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "SQL object name is already used as a Db2 for i system name"};
        key = logical;
        inheritedDb2iNames = previous->second.table.db2iObject;
      }
      if (system) {
        auto physical = ddl.name;
        physical.back() = system->name;
        const auto used = d->relationKey(ddlNames, physical);
        const auto registered = d->relations.find(used);
        const bool systemExists = registered != d->relations.end() && registered->second.state == State::Present;
        if (exists && (!systemExists || used.name != key.name))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                            "SQL object name is already registered with another Db2 for i system name"};
        if (systemExists && used.name != key.name) {
          if (!ddl.orReplace || registered->second.table.kind != ddl.object)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, system->origin,
                              "Db2 for i system object name is already used in this library: " + system->name};
          db2iReplacement = Impl::RelationChange{used, {State::Absent, {}}};
        }
      }
    }
    auto prior = d->relations.find(key);
    if (prior != d->relations.end() && prior->second.state == State::Present &&
        !ddl.ifNotExists && !ddl.orReplace && !ddl.sqlServerCreateOrAlter && !replacingView && !ddl.temporary &&
        !(onPrebuilt && prior->second.table.kind == ObjectKind::Table))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                        "relation is already declared in this script context"};
    if (ddl.ifNotExists && mysqlTable && !key.localTemporary && d->visibleOwner(key).localTemporary) {
      // A permanent CREATE is guarded by the permanent namespace, even
      // though subsequent reads still resolve to the temporary table.
      if (const auto *permanent = d->scopedRelation(key, false)) {
        if (permanent->state != State::Absent) return {};
      } else {
        const auto *base = d->unscopedBaseCatalog();
        if (base && base->findTable(q.context, ddl.name)) return {};
        if (!base || !base->tableLookupComplete(q.context, ddl.name))
          return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      }
    } else if (ddl.ifNotExists && !key.localTemporary) {
      const auto existing = findTable(q.context, ddl.name);
      if (existing && (!onPrebuilt || existing->kind != ObjectKind::Table))
        return {};
      if (!tableLookupComplete(q.context, ddl.name))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
    }
    TableDefinition table;
    if (ddl.snowflakeClone) {
      const auto &clone = *ddl.snowflakeClone;
      const auto source = clone.snapshot ? std::optional<TableDefinition>{} : findTable(q.context, clone.source);
      if (source) table = *source;
      else table.complete = table.arityKnown = false;
    } else if (ddl.virtualTable) {
      table.complete = table.arityKnown = false;
    } else if (ddl.postgresPartitionLink) {
      const auto parent = findTable(q.context, ddl.postgresPartitionLink->relation);
      if (parent) table = *parent;
      else table.complete = table.arityKnown = false;
      table.rowSecurityDisabledKnown = false;
    } else if (!ddl.likeTable.empty()) {
      auto existing = findTable(q.context, ddl.likeTable);
      if (existing)
        table = *existing;
      else if (d->dialect == Dialect::SqlAnywhere && tableLookupComplete(q.context, ddl.likeTable))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "SQL Anywhere LIKE source table does not exist"};
      else
        table.complete = table.arityKnown = false;
    } else if (q.derivedTableDefinition) {
      table = *q.derivedTableDefinition;
    } else if (q.source) {
      table = d->output(program, q.source);
    }
    if (program.sourceExtension == SqlExtension::MySqlNdb && ddl.object == ObjectKind::Table && !ddl.engine.empty())
      table.mysqlNdbEngine = mysqlNdbEngine(ddl.engine);
    if (ddl.db2zTable) {
      if (auto error = d->db2zCatalog().checkTable(*ddl.db2zTable, ddl)) return error;
      const auto &location = ddl.db2zTable->location;
      if (location && location->kind == Db2zTableLocation::Kind::TableSpace)
        for (const auto &[identity, relation] : d->relations) {
          if (relation.state != State::Present || !relation.table.db2zTable) continue;
          const auto &previousLocation = relation.table.db2zTable->location;
          if (previousLocation && previousLocation->kind == Db2zTableLocation::Kind::TableSpace &&
              previousLocation->database->name == location->database->name &&
              previousLocation->target->name == location->target->name)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, location->target->origin,
                              "Db2 for z/OS universal table space already contains a table: " + identity.name};
        }
      table.db2zTable = ddl.db2zTable;
    }
    if (isDb2ForI(program.sourceExtension)) {
      table.db2iObject = ddl.db2iObject;
      if (inheritedDb2iNames && inheritedDb2iNames->systemName) {
        auto names = table.db2iObject ? std::make_shared<Db2iObjectOptions>(*table.db2iObject)
                                    : std::make_shared<Db2iObjectOptions>();
        names->systemName = inheritedDb2iNames->systemName;
        table.db2iObject = std::move(names);
      }
    }
    if (ddl.sapAseTableLock) table.sapAseLockScheme = ddl.sapAseTableLock->scheme;
    if (d->dialect == Dialect::Tdengine && ddl.tdengineSuperTable) {
      table.tdengineTagNames.emplace();
      for (const auto &tag : ddl.tdengineTags) table.tdengineTagNames->push_back(tag.name);
    }
    if (d->dialect == Dialect::QuestDb && ddl.object == ObjectKind::Table)
      table.questDbTimestamp = ddl.questDbTable ? ddl.questDbTable->timestamp.value_or("") : std::string{};
    std::unique_ptr<TableDefinition> mysqlSelect;
    if (q.source && ddl.object == ObjectKind::Table && !ddl.definitions.empty() &&
        program.sourceDialect == Dialect::MySQL &&
        hasFeatureGrammar(program.sourceProfile(q), SqlFeature::MySqlGeneratedColumns)) {
      mysqlSelect = std::make_unique<TableDefinition>();
      mysqlSelect->columns = std::move(table.columns);
      mysqlSelect->complete = table.complete;
      mysqlSelect->arityKnown = table.arityKnown;
    }
    if (!ddl.definitions.empty()) {
      table.columns.clear();
      table.complete = table.arityKnown = true;
      if (program.sourceExtension == SqlExtension::Dameng && ddl.object == ObjectKind::Table)
        table.damengGeneratedColumn.emplace();
      for (const auto &col : ddl.definitions) {
        if (program.sourceExtension == SqlExtension::Vastbase || isFireboltFamily(program.sourceExtension) ||
            program.sourceExtension == SqlExtension::CrateDb || program.sourceExtension == SqlExtension::AlloyDb ||
            isTimesTenFamily(program.sourceExtension) || program.sourceExtension == SqlExtension::Athena ||
            program.sourceExtension == SqlExtension::SapAse || program.sourceExtension == SqlExtension::Yellowbrick ||
            program.sourceExtension == SqlExtension::Babelfish || program.sourceExtension == SqlExtension::SapIq ||
            program.sourceExtension == SqlExtension::AuroraDsql || program.sourceExtension == SqlExtension::MariaDbOracle ||
            program.sourceExtension == SqlExtension::EdbAdvancedServer || program.sourceExtension == SqlExtension::SpannerPostgres ||
            program.sourceExtension == SqlExtension::MySqlNdb || program.sourceExtension == SqlExtension::Redshift ||
            isDorisGrammar(program.sourceExtension) ||
            program.sourceExtension == SqlExtension::Dameng || isDb2ForI(program.sourceExtension) || d->dialect == Dialect::H2)
          table.columns.push_back(declaredColumn(col, program.sourceProfile(q)));
        else table.columns.push_back(declaredColumn(col, d->dialect));
        if (program.sourceExtension == SqlExtension::IvorySql) {
          if (auto native = resolveIvorySqlType(col.type, q.context.ivorySqlMode, TypeUse::Declaration)) {
            if (!native->error.empty())
              return Diagnostic{DiagnosticCode::InvalidQueryShape, col.type.origin, native->error};
            auto &column = table.columns.back();
            native->type.nullability = column.nonNullKnown ? Nullability::NotNull : Nullability::Unknown;
            column.type = valueCategory(native->type);
            column.sqlType = std::make_shared<const SqlType>(std::move(native->type));
          }
        }
        if (table.damengGeneratedColumn && col.identity != IdentityKind::None) {
          *table.damengGeneratedColumn = {col.name, col.identity};
          table.columns.back().nonNullKnown = true;
        }
      }
      if (mysqlSelect) {
        const auto origin = program.queries.at(q.source - 1).origin;
        if (auto error = appendMySqlSelectColumns(table, *mysqlSelect, origin)) return error;
      }
      if (program.sourceExtension == SqlExtension::ManticoreSearch &&
          std::none_of(table.columns.begin(), table.columns.end(), [](const auto &column) {
            return asciiUpper(column.name) == "ID";
          })) {
        BasicColumnSpec<std::string, std::vector<std::string>> idColumn;
        idColumn.name = "id";
        idColumn.type.name = {"BIGINT"};
        idColumn.nullable = false;
        table.columns.insert(table.columns.begin(), declaredColumn(idColumn, d->dialect));
      }
      if (ddl.transwarpLayout)
        for (const auto &partition : ddl.transwarpLayout->partitionColumns)
          table.columns.push_back(declaredColumn(partition, d->dialect));
      if (ddl.tdengineSuperTable)
        for (const auto &tag : ddl.tdengineTags) table.columns.push_back(declaredColumn(tag, d->dialect));
      if (ddl.kwDbTimeSeriesTable)
        for (const auto &tag : ddl.kwDbTimeSeriesTable->tags) table.columns.push_back(declaredColumn(tag, d->dialect));
    } else if (q.source && ddl.object == ObjectKind::Table &&
               (usesPartialCtasNames(program.sourceExtension) || ddl.teradataCtas)) {
      if (!q.tables.empty() && q.tables.front().definition)
        table = *q.tables.front().definition;
    } else if (q.source && q.kind == StatementKind::Create &&
               (ddl.object == ObjectKind::View || ddl.object == ObjectKind::MaterializedView) &&
               program.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL}) {
      // CREATE OR REPLACE resolves in the creation namespace. An unqualified
      // lookup could otherwise pick a view later in search_path or a temp view.
      std::optional<TableDefinition> existing;
      if (ddl.orReplace) {
        if (ddl.name.size() == 1 && !key.schema.empty())
          existing = findTable(q.context, {key.schema, ddl.name.front()});
        else
          existing = findTable(q.context, ddl.name);
      }
      const auto *priorView = existing && ddl.temporary == existing->sessionTemporary ? &*existing : nullptr;
      if (auto error = postgresViewColumns(q, program.queries.at(q.source - 1), table, priorView)) return error;
    } else if (!ddl.columns.empty()) {
      std::vector<ColumnDefinition> columns;
      for (std::size_t i = 0; i < ddl.columns.size(); ++i) {
        columns.push_back({ddl.columns[i], i < table.columns.size()?table.columns[i].type:ValueType::Unknown,
                           i<table.columns.size()?table.columns[i].sqlType:std::shared_ptr<const SqlType>{}});
        if (program.sourceDialect == Dialect::MySQL && ddl.object == ObjectKind::View &&
            table.arityKnown && table.columns.size() == ddl.columns.size())
          columns.back().mysqlGenerated = table.columns[i].mysqlGenerated;
      }
      table.columns = std::move(columns);
      table.complete = table.arityKnown = true;
    }
    if (ddl.trino && !ddl.trino->likes.empty()) {
      std::vector<ColumnDefinition> expanded;
      std::unordered_set<std::string> columnNames;
      std::size_t totalBytes = 0;
      const auto add = [&](ColumnDefinition column, SourceRange origin) -> std::optional<Diagnostic> {
        totalBytes += sizeof(ColumnDefinition) + column.name.size();
        if (totalBytes > 8 * 1024 * 1024)
          return Diagnostic{DiagnosticCode::ResourceLimit, origin, "Trino LIKE columns exceed the script context limit"};
        if (!columnNames.insert(fold(column.name)).second)
          return Diagnostic{DiagnosticCode::DuplicateAlias, origin, "duplicate Trino column: " + column.name};
        expanded.push_back(std::move(column));
        return {};
      };
      table.complete = table.arityKnown = true;
      std::size_t nextLike = 0;
      for (std::size_t i = 0; i <= table.columns.size(); ++i) {
        while (nextLike < ddl.trino->likes.size() && ddl.trino->likes[nextLike].beforeColumn == i) {
          const auto &like = ddl.trino->likes[nextLike++];
          const auto existing = findTable(q.context, like.table);
          if (!existing && tableLookupComplete(q.context, like.table))
            return Diagnostic{DiagnosticCode::UnknownTable, like.origin, "table used by Trino LIKE does not exist"};
          table.complete &= existing && existing->complete;
          table.arityKnown &= existing && existing->arityKnown;
          if (existing)
            for (const auto &column : existing->columns)
              if (auto diagnostic = add(column, like.origin)) return diagnostic;
        }
        if (i < table.columns.size())
          if (auto diagnostic = add(std::move(table.columns[i]), ddl.definitions[i].origin)) return diagnostic;
      }
      table.columns = std::move(expanded);
    }
    if (nativeOracleView && ddl.orReplace) {
      const auto existing = findTable(q.context, ddl.name);
      if (existing && existing->kindKnown && existing->kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle view replacement targets a different object kind"};
      if (existing && existing->oracleEditioningView &&
          *existing->oracleEditioningView != (oracleView && oracleView->editioning))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle cannot replace a view with a different editioning kind"};
    }
    if (nativeOracleView) {
      rememberOracleViewConstraints(table, ddl);
      table.oracleEditioningView = oracleView && oracleView->editioning;
      table.oracleViewReadOnly = oracleView && oracleView->restriction == OracleViewRestriction::ReadOnly;
      if (oracleView) {
        for (const auto &[index, visibility] : oracleView->visibility)
          if (index < table.columns.size()) table.columns[index].hidden = !visibility.visible;
      }
      if (oracleView && !oracleView->deferredDiagnostics.empty()) table.complete = table.arityKnown = false;
    }
    if (onPrebuilt) {
      const auto container = findTable(q.context, ddl.name);
      if (!container && tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "ON PREBUILT TABLE requires an existing container table"};
      if (container && container->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ON PREBUILT TABLE requires a table, not a view"};
      if (container && container->complete && table.complete) {
        std::set<std::string_view> containerColumns;
        for (const auto &column : container->columns) containerColumns.insert(column.name);
        for (const auto &column : table.columns) {
          if (!containerColumns.count(column.name))
            return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                              "Oracle materialized view column is absent from its prebuilt table: " + column.name};
        }
      }
      if (container) table = *container;
    }
    if(q.source && ddl.object==ObjectKind::Table && ddl.definitions.empty() &&
       program.sourceExtension != SqlExtension::FabricWarehouse)for(auto &column:table.columns) {
      // CREATE TABLE ... SELECT materializes values, not source generation
      // rules. CREATE TABLE ... LIKE above deliberately preserves them.
      column.mysqlGenerated = MySqlGeneratedStorage::Ordinary;
      column.mysqlAutoIncrement = false;
      column.nonNullKnown=false;
      if(column.sqlType){auto type=*column.sqlType;type.nullability=Nullability::Unknown;column.sqlType=std::make_shared<const SqlType>(std::move(type));}
    }
    table.database = key.database;
    table.schema = key.schema;
    table.name = ddl.name.back();
    table.kind = ddl.object;
    if (d->dialect == Dialect::CnosDb && table.kind == ObjectKind::Table && !key.database.empty()) {
      const auto database = d->objects.find(d->objectKey(CatalogObjectKind::Database, q.context, {key.database}, {}));
      if (database != d->objects.end() && !database->second)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB table belongs to a dropped database"};
      if (database != d->objects.end() && database->second->cnosDbDatabaseOptions)
        for (const auto &option : *database->second->cnosDbDatabaseOptions) {
          const auto *precision = std::get_if<CnosDbPrecision>(&option.value);
          if (!precision) continue;
          for (auto &column : table.columns)
            if (column.cnosDbRole == CnosDbColumnRole::Time && column.sqlType) {
              auto type = *column.sqlType;
              type.precision = static_cast<int>(*precision);
              column.sqlType = std::make_shared<const SqlType>(std::move(type));
            }
        }
    }
    if (q.spannerViewReferences) {
      table.spannerViewReferences = q.spannerViewReferences;
      const auto priorView = ddl.orReplace ? findTable(q.context, ddl.name) : std::optional<TableDefinition>{};
      if (const auto error = d->checkSpannerViewDependencies(q, key, priorView ? &*priorView : nullptr, &table))
        return error;
    }
    if (d->dialect == Dialect::Db2 && program.sourceExtension == SqlExtension::None &&
        ddl.object == ObjectKind::Table) {
      table.db2BusinessPeriodKnown = true;
      table.db2BusinessPeriod = ddl.db2BusinessPeriod;
    }
    if (d->dialect == Dialect::HsqlDb && table.kind == ObjectKind::Table) {
      auto temporal = std::make_shared<HsqlDbTemporalCatalog>();
      temporal->periodKnown = true;
      if (ddl.hsqlDbTemporal) temporal->period = ddl.hsqlDbTemporal->period;
      temporal->versioned = ddl.hsqlDbTemporal && ddl.hsqlDbTemporal->versioned;
      table.hsqlDbTemporal = std::move(temporal);
    }
    if (program.sourceExtension == SqlExtension::Athena && table.kind == ObjectKind::Table)
      table.athenaLayout = athenaCatalogLayout(q);
    table.sessionTemporary = d->dialect == Dialect::SqlAnywhere ? key.localTemporary : ddl.temporary;
    if (d->dialect == Dialect::SQLServer && key.database == "tempdb" && key.schema == "dbo" &&
        !key.name.empty() && key.name.front() == '#' && ddl.object == ObjectKind::Table)
      table.sessionTemporary = true;
    if (d->dialect == Dialect::Teradata && ddl.globalTemporary) table.sessionTemporary = false;
    if (d->dialect == Dialect::Snowflake) {
      table.snowflakeDynamicTable.reset();
      if (const auto &dynamic = ddl.snowflakeDynamicTable) {
        auto catalog = std::make_shared<SnowflakeDynamicTableCatalog>();
        catalog->lag = dynamic->lag;
        catalog->warehouse = dynamic->warehouse;
        catalog->schedulerEnabled = dynamic->schedulerEnabled.value_or(true);
        catalog->transient = dynamic->transient;
        table.snowflakeDynamicTable = std::move(catalog);
        for (auto &column : table.columns) column.writable = false;
      }
    }
    if (ddl.fabricWarehouseTable) {
      auto native = std::make_shared<FabricWarehouseTableCatalog>();
      native->layout = *ddl.fabricWarehouseTable;
      native->keysComplete = true;
      for (std::size_t i = 0; i < ddl.definitions.size(); ++i) {
        const auto &definition = ddl.definitions[i];
        const bool identity = definition.identity != IdentityKind::None;
        if (identity) native->identity = definition.name;
        auto &column = table.columns[i];
        column.nonNullKnown = identity || definition.nullable == false;
        if (column.sqlType) {
          auto type = *column.sqlType;
          type.nullability = column.nonNullKnown ? Nullability::NotNull : Nullability::Nullable;
          column.sqlType = std::make_shared<const SqlType>(std::move(type));
        }
      }
      table.fabricWarehouse = std::move(native);
    }
    table.sqlAnywhereTemporaryTable = ddl.sqlAnywhereTemporaryTable;
    if (ddl.voltDbTable) {
      auto descriptor = std::make_shared<VoltDbCatalog>();
      descriptor->stream = ddl.voltDbTable->stream;
      descriptor->partition = ddl.voltDbTable->partition;
      descriptor->ttlPresent = ddl.voltDbTable->ttl.has_value();
      const auto addKeys = [&](const auto &constraints, const std::string *column) {
        for (const auto &constraint : constraints) {
          if (constraint.kind != ConstraintKind::Unique && constraint.kind != ConstraintKind::PrimaryKey) continue;
          auto &key = descriptor->keys.emplace_back();
          key.assumed = constraint.voltAssumeUnique;
          key.columns = column ? std::vector<std::string>{*column} : constraint.columns;
        }
      };
      for (const auto &column : ddl.definitions) addKeys(column.constraints, &column.name);
      addKeys(ddl.constraints, nullptr);
      table.voltDb = std::move(descriptor);
    }
    if (ddl.netezzaTable) {
      if (ddl.mppLayout) table.netezzaDistribution = ddl.mppLayout->distributionColumns;
      table.netezzaRetentionDays = ddl.temporary ? std::optional<std::uint64_t>{0} : ddl.netezzaTable->retentionDays;
    }
    if (ddl.ksqlSource) {
      table.ksqlSource = static_cast<const KsqlSourceCatalog &>(*ddl.ksqlSource);
      table.ksqlSource->derived = q.source != 0;
      if (!q.source && ddl.definitions.empty()) table.complete = table.arityKnown = false;
      const auto addMetadataColumn = [&](const char *name, int bits) {
        SqlType type;
        type.family = TypeFamily::Integer;
        type.bits = bits;
        type.nullability = Nullability::NotNull;
        type.unsignedInteger = false;
        table.columns.push_back({name, ValueType::Integer,
            std::make_shared<const SqlType>(std::move(type)), true, true});
        table.columns.back().writable = false;
      };
      addMetadataColumn("ROWTIME", 64);
      addMetadataColumn("ROWPARTITION", 32);
      addMetadataColumn("ROWOFFSET", 64);
      for (std::size_t index = 0; index < ddl.definitions.size(); ++index) {
        const auto &column = ddl.definitions[index];
        if (column.ksqlColumn && (column.ksqlColumn->role == KsqlColumnRole::Header ||
                                  column.ksqlColumn->role == KsqlColumnRole::Headers))
          table.columns[index].writable = false;
      }
    }
    if (program.sourceProfile(q) == DialectProfile{Dialect::MySQL} &&
        ddl.object == ObjectKind::Table && !ddl.tablespace.empty())
      table.mySqlTablespace = ddl.tablespace;
    if (ddl.olap && ddl.olap->view)
      for (const auto &comment : ddl.olap->view->columnComments)
        if (comment.index < table.columns.size()) table.columns[comment.index].comment = comment.text;
    if (ddl.tableComment) table.comment = *ddl.tableComment;
    if (d->dialect == Dialect::PostgreSQL && ddl.object == ObjectKind::MaterializedView)
      table.postgresMaterializedViewPopulated = !ddl.withNoData;
    if (d->dialect == Dialect::Oracle && ddl.object == ObjectKind::Table) {
      table.oraclePartitionMethod = OraclePartitionMethod::Unpartitioned;
      table.oracleSubpartitionMethod = OraclePartitionMethod::Unpartitioned;
      if (ddl.oraclePartition) {
        const auto &partition = *ddl.oraclePartition;
        table.oraclePartitionMethod = partition.key.method;
        table.oraclePartitionArity = partition.key.columns.size();
        table.oracleRangeHasUnboundedEnd = partition.key.method == OraclePartitionMethod::Range &&
            !partition.partitions.empty() && oracleUnboundedRangeEnd(partition.partitions.back());
        if (partition.subpartitionKey) {
          table.oracleSubpartitionMethod = partition.subpartitionKey->method;
          table.oracleSubpartitionArity = partition.subpartitionKey->columns.size();
        }
      }
    }
    if (d->dialect == Dialect::TiDB && ddl.object == ObjectKind::Table) {
      if (ddl.likeTable.empty()) table.tiDbTtlColumn = std::string{};
      if (ddl.tiDbTtl)
        if (auto error = applyTiDbTtl(table, *ddl.tiDbTtl)) return error;
    }
    if ((program.sourceExtension == SqlExtension::SpannerPostgres || program.sourceExtension == SqlExtension::Spanner) &&
        ddl.object == ObjectKind::Table) {
      table.spannerTtlColumn = std::string{};
      if (ddl.spannerTtl && ddl.spannerTtl->column) table.spannerTtlColumn = *ddl.spannerTtl->column;
      if (program.sourceExtension == SqlExtension::SpannerPostgres)
        updateSpannerGeneratedDependencies(table, q);
    }
    if (ddl.postgresForeignTable) {
      const auto &foreign = *ddl.postgresForeignTable;
      if (!foreign.server || d->droppedPostgresForeignServer(q.context, *foreign.server))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "foreign table requires a server that has not been dropped or renamed"};
      table.postgresForeignServer = foreign.server;
      table.rowSecurityDisabledKnown = false;
      if (!foreign.parents.empty()) {
        TableDefinition inheritedColumns;
        std::unordered_map<std::string, std::size_t> positions;
        for (const auto &parent : foreign.parents) {
          const auto declaration = findTable(q.context, parent);
          if (!declaration) {
            inheritedColumns.complete = inheritedColumns.arityKnown = false;
            continue;
          }
          inheritedColumns.complete &= declaration->complete;
          inheritedColumns.arityKnown &= declaration->arityKnown;
          for (const auto &column : declaration->columns) {
            const auto [position, added] = positions.emplace(column.name, inheritedColumns.columns.size());
            if (added) {
              if (inheritedColumns.columns.size() >= 8192)
                return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "foreign table inheritance exceeds the column budget"};
              inheritedColumns.columns.push_back(column);
            } else {
              auto &existing = inheritedColumns.columns[position->second];
              existing.nonNullKnown |= column.nonNullKnown;
              if (existing.type != column.type) {
                existing.type = ValueType::Unknown;
                existing.sqlType.reset();
              }
            }
          }
        }
        for (auto &column : table.columns) {
          const auto [position, added] = positions.emplace(column.name, inheritedColumns.columns.size());
          if (added) {
            if (inheritedColumns.columns.size() >= 8192)
              return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "foreign table inheritance exceeds the column budget"};
            inheritedColumns.columns.push_back(std::move(column));
          } else {
            auto &existing = inheritedColumns.columns[position->second];
            column.nonNullKnown |= existing.nonNullKnown;
            existing = std::move(column);
          }
        }
        table.columns = std::move(inheritedColumns.columns);
        table.complete = inheritedColumns.complete;
        table.arityKnown = inheritedColumns.arityKnown;
      }
    }
    if (d->dialect == Dialect::MonetDb && ddl.object == ObjectKind::Table) {
      table.monetDbTableKind = ddl.monetDbTable ? ddl.monetDbTable->kind : MonetDbTableKind::Regular;
      if (table.monetDbTableKind == MonetDbTableKind::Regular)
        table.monetDbAccessMode = MonetDbAccessMode::ReadWrite;
      table.monetDbPartitionStrategy = ddl.monetDbTable ? ddl.monetDbTable->strategy : MonetDbPartitionStrategy::None;
    }
    if (d->dialect == Dialect::Ydb && ddl.object == ObjectKind::Table)
      declareYdbIndexes(table, ddl);
    if (d->dialect == Dialect::Oracle && ddl.object == ObjectKind::Table &&
        (program.sourceExtension == SqlExtension::None || program.sourceExtension == SqlExtension::Dameng))
      rememberOracleTableConstraints(table, ddl);
    if (program.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL} && ddl.object == ObjectKind::Table)
      table.postgresTableIdentity = ++d->nextPostgresTableIdentity;
    if (ddl.postgresInheritance)
      if (auto error = mergePostgresInheritedColumns(table, *ddl.postgresInheritance, this, q.context)) return error;
    table.noDescendantsKnown = d->dialect == Dialect::PostgreSQL && ddl.object == ObjectKind::Table &&
        !ddl.postgresPartition && !ddl.postgresForeignTable;
    if (program.sourceProfile(q) == DialectProfile{Dialect::SQLServer} && ddl.object == ObjectKind::Table) {
      table.sqlServerPartitionScheme = std::string{};
      if (const auto &placement = ddl.sqlServerTablePlacement; placement && placement->partitionColumn) {
        const auto column = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &def) {
          return columnNameEquals(def.name, *placement->partitionColumn);
        });
        if (table.complete && column == table.columns.end())
          return Diagnostic{DiagnosticCode::UnknownColumn, placement->origin, "partition column is missing from the table definition"};
        const NameResolutionContext database{table.database, {}, Dialect::SQLServer};
        const auto scheme = d->objects.find(d->objectKey(CatalogObjectKind::PartitionScheme, database, {placement->dataSpace}, {}));
        if (scheme != d->objects.end()) {
          if (!scheme->second)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, placement->origin, "the partition scheme has been dropped in this script"};
          const auto function = d->objects.find(
              d->objectKey(CatalogObjectKind::PartitionFunction, database, {scheme->second->parent}, {}));
          if (function != d->objects.end() && function->second && column != table.columns.end() && column->sqlType &&
              function->second->sqlServerPartitionParameterType) {
            const auto &keyType = *column->sqlType;
            const auto &inputType = *function->second->sqlServerPartitionParameterType;
            const auto differs = [](auto a, auto b) { return a && b && a != b; };
            if (keyType.family != TypeFamily::Unknown && inputType.family != TypeFamily::Unknown &&
                (keyType.family != inputType.family || differs(keyType.bits, inputType.bits) ||
                 differs(keyType.length, inputType.length) || differs(keyType.precision, inputType.precision) ||
                 differs(keyType.scale, inputType.scale)))
              return Diagnostic{DiagnosticCode::InvalidQueryShape, placement->origin,
                                "partition column type does not match the partition function parameter type"};
          }
        }
        table.sqlServerPartitionScheme = placement->dataSpace;
      }
    }
    if (d->dialect == Dialect::PostgreSQL && ddl.object == ObjectKind::Table) {
      table.postgresPartitionStrategy = ddl.postgresPartition ? ddl.postgresPartition->strategy : PgPartitionStrategy::Unpartitioned;
      table.postgresPartitionArity = ddl.postgresPartition ? ddl.postgresPartition->keys.size() : 0;
      table.postgresUnlogged = ddl.unlogged;
      table.postgresPartitionChild = ddl.postgresPartitionLink && ddl.postgresPartitionLink->action == PgPartitionLinkAction::CreateChild;
    }
    if (isFireboltFamily(program.sourceExtension) && ddl.object == ObjectKind::Table && ddl.likeTable.empty()) {
      auto &keys = table.fireboltAdvisoryKeys.emplace();
      const auto collect = [&](const auto &constraints) {
        for (const auto &entry : constraints)
          if (entry.kind == ConstraintKind::Unique) keys.push_back(entry.columns);
      };
      collect(ddl.constraints);
      for (const auto &column : ddl.definitions) collect(column.constraints);
    }
    if (ddl.likeTable.empty() && !ddl.virtualTable && !ddl.postgresPartitionLink && !ddl.snowflakeClone) {
      if (d->dialect == Dialect::Cassandra) {
        const auto partition = [&](const auto &constraints) {
          for (const auto &constraint : constraints)
            if (constraint.kind == ConstraintKind::PrimaryKey)
              table.cqlPartitionKeyCount = constraint.cqlPartitionCount;
        };
        for (const auto &column : ddl.definitions) partition(column.constraints);
        partition(ddl.constraints);
      }
      if (d->dialect == Dialect::PostgreSQL && ddl.object == ObjectKind::Table) {
        table.postgresTemporalKeys = declaredPostgresTemporalKeys(ddl);
        table.postgresTemporalKeysComplete = true;
      }
      table.primaryKeyKnown = true;
      table.primaryKey.clear();
      for (const auto &col : ddl.definitions)
        for (const auto &constraint : col.constraints)
          if (constraint.kind == ConstraintKind::PrimaryKey && !constraint.notEnforced &&
              constraint.deferrable != true)
            table.primaryKey.push_back(col.name);
      for (const auto &constraint : ddl.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey && !constraint.notEnforced &&
            constraint.deferrable != true && !postgresWithoutOverlaps(constraint))
          table.primaryKey = constraint.columns;
      if (program.sourceExtension == SqlExtension::Spanner && ddl.object == ObjectKind::Table) {
        auto &directions = table.spannerKeyDescending.emplace(table.primaryKey.size(), false);
        for (const auto &constraint : ddl.constraints)
          if (constraint.kind == ConstraintKind::PrimaryKey)
            for (std::size_t i = 0; i < constraint.spannerKeyDescending.size(); ++i)
              directions[i] = constraint.spannerKeyDescending[i].value_or(false);
        if (table.primaryKey.empty() && std::none_of(ddl.constraints.begin(), ddl.constraints.end(),
            [](const auto &constraint) { return constraint.kind == ConstraintKind::PrimaryKey; })) {
          // An omitted key may be generated by the server. Its identity is not part of this DDL.
          table.primaryKeyKnown = false;
          table.spannerKeyDescending.reset();
        }
      }
      if(d->dialect==Dialect::SQLite && !table.primaryKey.empty()) {
        bool nonNull=true;
        for(const auto &name:table.primaryKey) {
          auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto &c){return columnNameEquals(c.name,name);});
          nonNull &= column!=table.columns.end() && column->nonNullKnown;
        }
        bool rowidAlias=false;
        if(table.primaryKey.size()==1)for(const auto &column:ddl.definitions)
          if(columnNameEquals(column.name,table.primaryKey[0]) && column.type.name.size()==1 &&
             fold(column.type.name[0])=="integer" && column.type.arguments.empty() &&
             (column.type.nameQuoted.empty() || !column.type.nameQuoted[0]))rowidAlias=true;
        // Ordinary SQLite TEXT / INT / composite primary keys can contain NULL.
        // WITHOUT ROWID / STRICT syntax is not covered by this frontend yet.
        if(!nonNull && !rowidAlias)table.primaryKey.clear();
      }
    }
    std::optional<Impl::RelationChange> parentEdit;
    if (ddl.postgresPartitionLink) {
      const auto &link = *ddl.postgresPartitionLink;
      if (auto parent = findTable(q.context, link.relation); parent && parent->noDescendantsKnown) {
        parent->noDescendantsKnown = false;
        const NameResolutionContext actual{parent->database, parent->schema, d->dialect};
        auto parentKey = d->key(actual, {parent->name});
        const auto prior = d->relations.find(parentKey);
        const auto keepsObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
        parentEdit.emplace(std::move(parentKey), DeclaredRelation{State::Present, std::move(*parent), keepsObjects});
      }
    }
    if (ddl.postgresInheritance || (ddl.postgresForeignTable && !ddl.postgresForeignTable->parents.empty())) {
      auto parents = ddl.postgresForeignTable ? ddl.postgresForeignTable->parents : std::vector<std::vector<std::string>>{};
      if (ddl.postgresInheritance)
        for (const auto &parent : ddl.postgresInheritance->parents) parents.push_back(parent.name);
      std::map<Key, DeclaredRelation> ancestors;
      for (const auto &name : parents) {
        if (auto parent = findTable(q.context, name); parent && parent->noDescendantsKnown) {
          parent->noDescendantsKnown = false;
          auto parentKey = d->key({parent->database, parent->schema, d->dialect}, {parent->name});
          const auto prior = d->relations.find(parentKey);
          const auto keepObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
          ancestors.insert_or_assign(std::move(parentKey), DeclaredRelation{State::Present, std::move(*parent), keepObjects});
        }
      }
      std::size_t charge = 0, count = 1;
      for (const auto &[identity, relation] : ancestors) {
        charge += Impl::relationCharge(identity, relation);
        count += !d->relations.count(identity);
      }
      if (d->relations.size() + count > 1024 || charge > 8 * 1024 * 1024 - d->bytes ||
          Impl::relationCharge(key, {State::Present, table, false}) > 8 * 1024 * 1024 - d->bytes - charge)
        return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "PostgreSQL table inheritance exceeds script context limits"};
      if (auto error = putTable(key, std::move(table), false, std::move(parentEdit))) return error;
      for (auto &[identity, relation] : ancestors) {
        if (d->transactionStart) d->remember(d->relations, d->relationUndo, identity);
        d->relations.insert_or_assign(identity, std::move(relation));
      }
      d->bytes += charge;
      return {};
    }
    if (ddl.edbTableRowIds && ddl.edbTableRowIds->enabled) {
      const auto origin = ddl.edbTableRowIds->origin.value_or(q.origin);
      if (std::any_of(table.columns.begin(), table.columns.end(),
                      [](const auto &column) { return column.name == "rowid"; }))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, origin,
                          "EDB table declares a column with the same name as its system ROWID"};
      BasicColumnSpec<std::string, std::vector<std::string>> rowId;
      rowId.name = "rowid";
      rowId.type.name = {"rowid"};
      rowId.nullable = false;
      auto column = declaredColumn(rowId, program.sourceProfile(q));
      column.hidden = true;
      column.edbSystemRowId = true;
      table.columns.push_back(std::move(column));
    }
    if (program.sourceExtension == SqlExtension::AuroraDsql && ddl.object == ObjectKind::Table)
      if (auto error = declareAuroraDsqlConstraints(table, ddl)) return error;
    if (db2iReplacement) return putTable(key, std::move(table), false, std::move(db2iReplacement));
    return putTable(key, std::move(table), false, std::move(parentEdit));
  }
  if (program.sourceExtension == SqlExtension::StarRocks &&
      ddl.object == ObjectKind::MaterializedView && ddl.olap && ddl.olap->view &&
      (q.kind == StatementKind::Alter || q.kind == StatementKind::RefreshMaterializedView)) {
    // Refreshes, property changes and status changes do not change the
    // output shape. Only a rename or atomic swap moves column definitions.
    const auto &view = *ddl.olap->view;
    const bool swap = view.action == StarRocksViewAction::Swap;
    auto source = findTable(q.context, ddl.name);
    if (!source && tableLookupComplete(q.context, ddl.name))
      return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "materialized view does not exist"};
    if (source && source->kindKnown && source->kind != ObjectKind::MaterializedView &&
        tableLookupComplete(q.context, ddl.name))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "expected a materialized view"};
    if (!swap && view.action != StarRocksViewAction::Rename) return {};
    if ((!swap && ddl.renames.size() != 1) || ddl.name.empty()) return {};
    auto target = swap ? view.swapTarget : ddl.renames.front().second;
    if (target.empty()) return {};
    if (target.size() == 1 && ddl.name.size() == 2) target.insert(target.begin(), ddl.name.front());
    auto destination = targetKey(target);
    if (destination.database != key.database || destination.schema != key.schema)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, view.actionOrigin,
                        "materialized views must be in the same database"};
    if (!(key < destination) && !(destination < key))
      return Diagnostic{DiagnosticCode::DuplicateAlias, view.actionOrigin, "materialized view names must differ"};
    auto other = findTable(q.context, target);
    if (swap) {
      if (!other && tableLookupComplete(q.context, target))
        return Diagnostic{DiagnosticCode::UnknownTable, view.actionOrigin, "swap target does not exist"};
      if (other && other->kindKnown && other->kind != ObjectKind::MaterializedView &&
          tableLookupComplete(q.context, target))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, view.actionOrigin, "SWAP WITH requires a materialized view"};
    } else if (other) {
      return Diagnostic{DiagnosticCode::DuplicateAlias, view.actionOrigin, "materialized view rename target already exists"};
    }
    const auto moveShape = [](std::optional<TableDefinition> &table, const std::string &name) -> DeclaredRelation {
      if (!table || (table->kindKnown && table->kind != ObjectKind::MaterializedView))
        return {State::Unknown, {}};
      table->name = name;
      return {State::Present, std::move(*table)};
    };
    // Preserve both sides or neither when the script budget is exhausted.
    auto oldName = swap ? moveShape(other, ddl.name.back()) : DeclaredRelation{State::Absent, {}};
    Impl::IndexEdits edits;
    if (auto error = d->stageViewIndexMove(q, key, destination, target.back(), swap, edits))
      return error;
    if (auto error = d->put(std::move(destination), moveShape(source, target.back()), view.actionOrigin,
                            edits.bytes, Impl::RelationChange{std::move(key), std::move(oldName)}))
      return error;
    d->commitIndexEdits(std::move(edits));
    return {};
  }
  if (q.kind == StatementKind::Alter && ddl.db2zTable) {
    auto found = findTable(q.context, ddl.name);
    if (!found) {
      if (tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "Db2 for z/OS ALTER TABLE target is missing"};
      return {};
    }
    if (found->kind != ObjectKind::Table)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Db2 for z/OS table options require a base table"};
    auto table = found->db2zTable ? std::make_shared<Db2zTableOptions>(*found->db2zTable)
                                 : std::make_shared<Db2zTableOptions>();
    const auto &updated = *ddl.db2zTable;
    if (updated.restrictOnDrop) table->restrictOnDrop = updated.restrictOnDrop;
    if (updated.dataCapture) table->dataCapture = updated.dataCapture;
    if (updated.audit) table->audit = updated.audit;
    if (updated.validationProcedure) table->validationProcedure = updated.validationProcedure;
    if (updated.volatileTable) table->volatileTable = updated.volatileTable;
    if (updated.append) table->append = updated.append;
    if (auto error = d->db2zCatalog().checkTable(*table, ddl)) return error;
    found->db2zTable = std::move(table);
    return putTable(std::move(key), std::move(*found), true);
  }
  if (q.kind == StatementKind::Alter) {
    if (d->dialect == Dialect::MySQL && program.sourceExtension == SqlExtension::None)
      if (auto error = d->checkFunctionalColumnDrop(ddl, key)) return error;
    if (ddl.sqlServerTableSwitch) return {}; // SWITCH moves rows without changing either table's schema.
    auto found = findTable(q.context, ddl.name);
    if (!found) {
      if (tableLookupComplete(q.context, ddl.name)) {
        if (ddl.ifExists)
          return {};
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin,
                          "ALTER target does not exist in this script context"};
      }
      if (!canInferAlterColumns(ddl, program.sourceProfile(q)))
        return d->put(std::move(key), {State::Unknown, {}}, q.origin);
      // Only reached for an indeterminate lookup. Complete catalogs and
      // earlier DROP statements keep their missing-object diagnostics.
      auto &partial = found.emplace();
      partial.database = key.database;
      partial.schema = key.schema;
      partial.name = ddl.name.back();
      partial.kindKnown = partial.complete = partial.arityKnown = false;
    }
    auto table = *found;
    if (ddl.object == ObjectKind::View && program.sourceProfile(q) == DialectProfile{Dialect::PostgreSQL}) {
      if (table.kindKnown && table.kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ALTER VIEW 的目标不是普通视图"};
      if (ddl.postgresViewOptions && ddl.postgresViewOptions->check && table.postgresViewBlocksCheck)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.postgresViewOptions->origin,
                          "不能为不可自动更新的视图设置 check_option"};
      if (ddl.postgresViewOwner || ddl.postgresViewOptions) return {};
      const bool rename = ddl.actions.size() == 1 && ddl.actions.front().kind == AlterKind::RenameTable &&
                          ddl.actions.front().newName;
      if (ddl.postgresViewSchema || rename) {
        if (table.sessionTemporary && ddl.postgresViewSchema)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "临时视图不能移动到其他模式"};
        const auto &schema = ddl.postgresViewSchema ? *ddl.postgresViewSchema :
                             table.schema.empty() ? key.schema : table.schema;
        const auto &name = rename ? *ddl.actions.front().newName : table.name;
        const std::vector<std::string> target{key.database, schema, name};
        auto destination = d->key(q.context, target);
        if (!(key < destination) && !(destination < key)) {
          if (ddl.postgresViewSchema) return {};
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "视图的新名称与现有名称相同"};
        }
        if (findTable(q.context, target))
          return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "目标模式中已存在同名关系：" + name};
        table.name = name;
        table.schema = destination.schema;
        return putTable(std::move(destination), std::move(table), false,
                        Impl::RelationChange{key, {State::Absent, {}}});
      }
      if (ddl.actions.size() == 1 && ddl.actions.front().name) {
        const auto &action = ddl.actions.front();
        if (table.complete && std::none_of(table.columns.begin(), table.columns.end(),
                [&](const auto &column) { return column.name == *action.name; }))
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "视图没有此列：" + *action.name};
        if (action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault) return {};
        if (action.kind == AlterKind::RenameColumn && action.name == action.newName)
          return Diagnostic{DiagnosticCode::DuplicateAlias, action.origin, "列的新名称与现有名称相同"};
      }
    }
    if (program.sourceExtension == SqlExtension::FabricWarehouse) {
      if (auto error = alterFabricWarehouseTable(table, q, *this)) return error;
      return putTable(std::move(key), std::move(table), true);
    }
    if (ddl.voltDbTable) {
      auto descriptor = table.voltDb ? std::make_shared<VoltDbCatalog>(*table.voltDb) : std::make_shared<VoltDbCatalog>();
      if (ddl.voltDbTable->partition) descriptor->partition = ddl.voltDbTable->partition;
      if (ddl.voltDbTable->ttl || ddl.voltDbTable->dropTtl) descriptor->ttlPresent = !ddl.voltDbTable->dropTtl;
      table.voltDb = std::move(descriptor);
    }
    if (ddl.netezzaTable && ddl.netezzaTable->retentionDays) {
      if (table.sessionTemporary)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.netezzaTable->origin,
                          "Netezza temporary tables do not have historical retention"};
      table.netezzaRetentionDays = ddl.netezzaTable->retentionDays;
    }
    if (d->dialect == Dialect::Trino && ddl.object == ObjectKind::MaterializedView) {
      if (ddl.renames.empty()) return {};
      const auto &target = ddl.renames.front().second;
      auto newKey = d->key(q.context, target);
      if (newKey.database != key.database)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "Trino cannot rename a materialized view across catalogs"};
      if (!(key < newKey) && !(newKey < key)) return {};
      if (findTable(q.context, target))
        return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "materialized view rename target already exists"};
      table.database = newKey.database;
      table.schema = newKey.schema;
      table.name = target.back();
      return putTable(std::move(newKey), std::move(table), false,
                      Impl::RelationChange{std::move(key), {State::Absent, {}}});
    }
    if (program.sourceExtension == SqlExtension::SynapseDedicated && ddl.actions.size() == 1 &&
        ddl.actions.front().kind == AlterKind::RenameTable && ddl.actions.front().newName) {
      const auto &rename = ddl.actions.front();
      if (table.kindKnown && table.kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, rename.origin, "Synapse RENAME OBJECT targets a user table"};
      const auto &newName = *rename.newName;
      const std::vector<std::string> target{key.database, key.schema, newName};
      auto newKey = d->key(q.context, target);
      if (!(key < newKey) && !(newKey < key)) return {};
      if (findTable(q.context, target))
        return Diagnostic{DiagnosticCode::DuplicateAlias, rename.origin, "Synapse rename destination already exists"};
      table.name = newName;
      return putTable(std::move(newKey), std::move(table), false,
                      Impl::RelationChange{std::move(key), {State::Absent, {}}});
    }
    if (ddl.postgresForeignTable && !table.postgresForeignServer)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ALTER FOREIGN TABLE targets a local relation"};
    if (const auto &partition = ddl.oraclePartitionOperation; partition && !partition->subpartition) {
      if (partition->kind == OraclePartitionOperationKind::Drop)
        table.oracleRangeHasUnboundedEnd = false; // The selector can include the high partition.
      if (partition->kind == OraclePartitionOperationKind::Add &&
          partition->addMethod == OraclePartitionMethod::Range && !partition->definitions.empty())
        table.oracleRangeHasUnboundedEnd = oracleUnboundedRangeEnd(partition->definitions.back());
      return putTable(key, std::move(table), true);
    }
    if (ddl.postgresPartitionLink) {
      if (d->transactionStart && ddl.postgresPartitionLink->action == PgPartitionLinkAction::DetachConcurrently)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "concurrent partition detach must run outside the active script transaction"};
      table.noDescendantsKnown = false;
      std::optional<Impl::RelationChange> related;
      if (auto child = findTable(q.context, ddl.postgresPartitionLink->relation)) {
        auto childKey = d->key({child->database, child->schema, d->dialect}, {child->name});
        if (!(key < childKey) && !(childKey < key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.postgresPartitionLink->relationOrigin,
                            "a PostgreSQL partition cannot be its own parent"};
        child->postgresPartitionChild = ddl.postgresPartitionLink->action == PgPartitionLinkAction::Attach;
        const auto prior = d->relations.find(childKey);
        const bool inheritsObjects = prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects;
        related = Impl::RelationChange{std::move(childKey), {State::Present, std::move(*child), inheritsObjects}};
      }
      return putTable(key, std::move(table), true, std::move(related));
    }
    if (program.sourceExtension == SqlExtension::SpannerPostgres) {
      for (const auto &action : ddl.actions)
        if (const auto error = checkSpannerGeneratedColumnChange(table, action)) return error;
      updateSpannerGeneratedDependencies(table, q);
    }
    if (table.db2BusinessPeriod)
      for (const auto &action : ddl.actions) {
        auto &period = *table.db2BusinessPeriod;
        if (!action.name || (*action.name != period.start && *action.name != period.end)) continue;
        if (action.kind == AlterKind::RenameColumn && action.newName) {
          (*action.name == period.start ? period.start : period.end) = *action.newName;
        } else if (action.kind == AlterKind::DropColumn || action.kind == AlterKind::AlterType ||
                   action.kind == AlterKind::DropNotNull) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Db2 cannot drop or change a BUSINESS_TIME period boundary"};
        }
      }
    if (auto error = applyTableAlterations(table, ddl, program.sourceProfile(q),
          [this](auto left, auto right) { return columnNameEquals(left, right); }))
      return error;
    if (spannerViewRules && std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AlterType || action.kind == AlterKind::ModifyColumn;
        }))
      if (const auto error = d->checkSpannerViewDependencies(q, key, &*found, &table)) return error;
    if (program.sourceExtension == SqlExtension::MySqlNdb && !ddl.engine.empty())
      table.mysqlNdbEngine = mysqlNdbEngine(ddl.engine);
    if (isFireboltFamily(program.sourceExtension) && !ddl.actions.empty())
      table.fireboltAdvisoryKeys.reset();
    if (program.sourceExtension == SqlExtension::Dameng) {
      auto &generated = table.damengGeneratedColumn;
      const auto touchesGenerated = [&](const auto &name) {
        return generated && generated->kind != IdentityKind::None && name &&
            columnNameEquals(*name, generated->name);
      };
      for (const auto &action : ddl.actions) {
        if (action.column && action.column->identity != IdentityKind::None) {
          if (generated && generated->kind != IdentityKind::None)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                              "Dameng table already has an auto-generated column"};
          if (action.kind == AlterKind::AddColumn || action.kind == AlterKind::ModifyColumn)
            generated = {action.column->name, action.column->identity};
        } else if (action.kind == AlterKind::RenameColumn && action.newName && touchesGenerated(action.name)) {
          generated->name = *action.newName;
        } else if (action.kind == AlterKind::DropColumn && touchesGenerated(action.name)) {
          generated.emplace();
          d->names.damengIdentityInsert.reset();
        } else if (action.kind == AlterKind::ModifyColumn && action.column &&
                   touchesGenerated(std::optional<std::string_view>{action.column->name})) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Dameng cannot modify the definition of an auto-generated column"};
        }
      }
      if (generated && generated->kind != IdentityKind::None)
        for (auto &column : table.columns)
          if (columnNameEquals(column.name, generated->name)) column.nonNullKnown = true;
    }
    auto newKey = key;
    if (table.name != found->name) newKey.name = d->canonical(table.name);
    if (newKey.name != key.name && d->dialect == Dialect::MonetDb) {
      if (findTable(q.context, {newKey.schema, table.name}))
        return Diagnostic{DiagnosticCode::DuplicateAlias, q.origin, "MonetDB table rename target already exists"};
      const auto destination = table.name;
      if (auto error = putTable(std::move(newKey), std::move(table), false,
                               Impl::RelationChange{key, {State::Absent, {}}}))
        return error;
      d->updateMonetDbIndexParents(key, &destination);
      return {};
    }
    if (newKey.name != key.name)
      if (auto error = d->put(key, {State::Absent, {}}, q.origin))
        return error;
    // Adding columns does not remove the existing T-SQL indexes or
    // statistics. Do not resurrect inherited objects after DROP / CREATE.
    const bool sqlServerAdd = d->dialect == Dialect::SQLServer && ddl.object == ObjectKind::Table &&
        !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::AddColumn;
        });
    const bool keepIndexes = (tracksIndexes || sqlServerAdd) && newKey.name == key.name &&
        !ddl.partition && !ddl.partitionOperation &&
        std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return mysqlIndexAlteration(action.kind) || action.kind == AlterKind::AddColumn ||
                 action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault ||
                 action.kind == AlterKind::SetColumnVisibility || action.kind == AlterKind::MySqlSetTablespace;
        });
    const auto inheritanceRoot = table.noDescendantsKnown ? 0 : table.postgresTableIdentity;
    if (inheritanceRoot && !ddl.actions.empty()) {
      const auto &first = ddl.actions.front();
      const bool additions = std::all_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
        return action.kind == AlterKind::AddColumn && action.column;
      });
      const bool rename = ddl.actions.size() == 1 && first.kind == AlterKind::RenameColumn && first.name && first.newName;
      const bool onlyType = ddl.postgresAlterScope == PgAlterTableScope::Only &&
          std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
            return action.kind == AlterKind::AlterType;
          });
      if (additions && table.columns.size() == found->columns.size())
        return putTable(std::move(newKey), std::move(table), keepIndexes); // All additions were guarded no-ops.
      if (additions || rename || onlyType) {
        const auto descendants = d->postgresInheritanceDescendants({inheritanceRoot});
        if (!descendants.empty() && ddl.postgresAlterScope == PgAlterTableScope::Only)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, first.origin,
                            "this ALTER TABLE ONLY operation would leave inherited columns inconsistent"};
        // Each descendant is visited once, including a diamond. Stage all
        // shapes before publishing the parent so a conflict is atomic.
        std::vector<Impl::RelationChange> edits;
        std::size_t charge = 0;
        for (const auto &child : descendants) {
          auto relation = d->relations.at(child);
          auto &shape = relation.table;
          auto error = additions
              ? propagatePostgresColumnAddition(shape, table, found->columns.size(), first.origin)
              : propagatePostgresColumnRename(shape, *first.name, *first.newName, first.origin);
          if (error) return error;
          charge += Impl::relationCharge(child, relation);
          if (shape.columns.size() > 8192 || charge > 8 * 1024 * 1024 - d->bytes)
            return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "PostgreSQL inheritance exceeds script context limits"};
          edits.emplace_back(child, std::move(relation));
        }
        const auto prior = d->relations.find(key);
        const bool inheritObjects = keepIndexes &&
            (prior == d->relations.end() ? d->baseCurrent() : prior->second.retainsCatalogObjects);
        if (auto error = d->put(std::move(newKey), {State::Present, std::move(table), inheritObjects}, q.origin, charge))
          return error;
        for (auto &[child, relation] : edits) {
          if (d->transactionStart) d->remember(d->relations, d->relationUndo, child);
          d->relations.at(child) = std::move(relation);
        }
        return {};
      }
    }
    if (auto error = putTable(std::move(newKey), std::move(table), keepIndexes)) return error;
    if (inheritanceRoot && ddl.postgresAlterScope != PgAlterTableScope::Only &&
        std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          switch (action.kind) {
            case AlterKind::AddColumn: case AlterKind::DropColumn: case AlterKind::RenameColumn:
            case AlterKind::AlterType: case AlterKind::SetNotNull: case AlterKind::DropNotNull:
            case AlterKind::SetGenerationExpression: case AlterKind::DropGenerationExpression:
              return true;
            default:
              return false;
          }
        })) {
      for (const auto &child : d->postgresInheritanceDescendants({inheritanceRoot})) {
        auto &relation = d->relations.at(child);
        if (d->transactionStart) d->relationUndo.emplace_back(child, relation);
        auto &shape = relation.table;
        // PostgreSQL recursively edits inherited columns. When exact local
        // overrides are unavailable, keep relation identity and discard the stale shape.
        shape.columns.clear();
        shape.complete = shape.arityKnown = shape.primaryKeyKnown = false;
        shape.primaryKey.clear();
        shape.strictUniqueKeys.clear();
        shape.postgresTemporalKeys.reset();
        shape.postgresTemporalKeysComplete = false;
      }
    }
    return {};
  }
  if (q.kind == StatementKind::Rename) {
    if (program.sourceExtension == SqlExtension::MySqlNdb && ddl.renames.size() == 1) {
      const auto &[source, destination] = ddl.renames.front();
      if (auto relation = findTable(q.context, source); relation && relation->mysqlNdbEngine.has_value()) {
        if (relation->sessionTemporary)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE cannot move a temporary table"};
        auto renamed = d->key(q.context, destination);
        if (!(key < renamed) && !(renamed < key))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE requires a distinct name"};
        if (findTable(q.context, destination))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "RENAME TABLE destination already exists"};
        relation->name = destination.back();
        relation->database = renamed.database;
        relation->schema = renamed.schema;
        Impl::RelationChange removed{key, {State::Absent, {}}};
        return d->put(std::move(renamed), {State::Present, std::move(*relation)}, q.origin, 0, std::move(removed));
      }
    }
    // A MySQL RENAME TABLE closes handlers on the source tables only.
    auto handlers = std::move(d->mysqlHandlers);
    invalidate();
    d->mysqlHandlers = std::move(handlers);
    return {};
  }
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

std::optional<Diagnostic> applyTableAlterations(
    TableDefinition &table, const ModelDdl &ddl, DialectProfile profile,
    const std::function<bool(std::string_view, std::string_view)> &columnNameEquals) {
  const auto dialect = profile.dialect;
  const auto declarationProfile = profile.extension == SqlExtension::SapAse ||
      profile.extension == SqlExtension::Yellowbrick || profile.extension == SqlExtension::Babelfish ||
      profile.extension == SqlExtension::SapIq || profile.extension == SqlExtension::AuroraDsql ||
      profile.extension == SqlExtension::MariaDbOracle || profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::MySqlNdb || profile.extension == SqlExtension::SpannerPostgres ||
      profile.extension == SqlExtension::Redshift || profile.extension == SqlExtension::Dameng || dialect == Dialect::H2
          ? profile : DialectProfile{dialect};
  if (dialect == Dialect::Ydb)
    if (auto error = applyYdbIndexChanges(table, ddl)) return error;
  if (dialect == Dialect::Oracle && (profile.extension == SqlExtension::None || profile.extension == SqlExtension::Dameng))
    if (auto error = alterOracleTableConstraints(table, ddl, profile.extension == SqlExtension::Dameng)) return error;
  if (dialect == Dialect::CnosDb)
    if (auto error = validateCnosDbTableAlteration(table, ddl)) return error;
  if (profile.extension == SqlExtension::AuroraDsql) {
    if (auto error = applyAuroraDsqlTableChanges(table, ddl)) return error;
    const bool metadataOnly = !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) {
          return action.kind == AlterKind::ValidateConstraint || action.kind == AlterKind::RenameConstraint ||
                 action.kind == AlterKind::SetConstraintTiming || action.kind == AlterKind::SetColumnStorage ||
                 action.kind == AlterKind::AddConstraint;
        });
    if (metadataOnly) return {};
  }
  if (ddl.sapAseTableLock) {
    table.sapAseLockScheme = ddl.sapAseTableLock->scheme;
    if (ddl.actions.empty()) return {};
  }
  if (ddl.monetDbTableAccess) {
    const auto &access = *ddl.monetDbTableAccess;
    if ((table.kindKnown && table.kind != ObjectKind::Table) ||
        (table.monetDbTableKind && *table.monetDbTableKind != MonetDbTableKind::Regular))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, access.origin,
                        "MonetDB table access changes require a regular table"};
    table.monetDbAccessMode = access.mode;
    return {};
  }
  if (dialect == Dialect::HsqlDb && (ddl.hsqlDbTemporal || table.hsqlDbTemporal)) {
    auto temporal = table.hsqlDbTemporal ? std::make_shared<HsqlDbTemporalCatalog>(*table.hsqlDbTemporal)
                                         : std::make_shared<HsqlDbTemporalCatalog>();
    if (ddl.hsqlDbTemporal) {
      const auto &operation = *ddl.hsqlDbTemporal;
      const auto reject = [&](std::string message) {
        return Diagnostic{DiagnosticCode::InvalidQueryShape, operation.origin, std::move(message)};
      };
      switch (operation.operation) {
      case HsqlDbTemporalOperation::AddPeriod:
        if (table.sessionTemporary) return reject("HyperSQL temporary tables cannot have a SYSTEM_TIME period");
        if (temporal->period) return reject("HyperSQL table already has a SYSTEM_TIME period");
        for (const auto &definition : ddl.definitions) {
          if (std::any_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
                return columnNameEquals(definition.name, column.name);
              })) return Diagnostic{DiagnosticCode::InvalidQueryShape, definition.origin,
                                    "HyperSQL ADD PERIOD requires new boundary columns"};
          table.columns.push_back(declaredColumn(definition, profile));
        }
        temporal->periodKnown = true;
        temporal->period = operation.period;
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::DropPeriod:
        if (temporal->versioned == true) return reject("drop SYSTEM VERSIONING before dropping the period");
        if (temporal->periodKnown && !temporal->period)
          return reject("HyperSQL table has no SYSTEM_TIME period");
        if (temporal->period) {
          const auto &period = *temporal->period;
          const auto boundary = [&](std::string_view name) {
            return columnNameEquals(period.start, name) || columnNameEquals(period.end, name);
          };
          table.columns.erase(std::remove_if(table.columns.begin(), table.columns.end(), [&](const auto &column) {
            return boundary(column.name);
          }), table.columns.end());
          if (std::any_of(table.primaryKey.begin(), table.primaryKey.end(), boundary)) {
            table.primaryKeyKnown = false;
            table.primaryKey.clear();
          }
          table.strictUniqueKeys.erase(std::remove_if(table.strictUniqueKeys.begin(), table.strictUniqueKeys.end(),
              [&](const auto &key) { return std::any_of(key.begin(), key.end(), boundary); }), table.strictUniqueKeys.end());
        } else {
          table.complete = table.arityKnown = false;
        }
        temporal->periodKnown = true;
        temporal->period.reset();
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::EnableVersioning:
        if (temporal->versioned == true) return reject("HyperSQL SYSTEM VERSIONING is already enabled");
        if (table.sessionTemporary || (temporal->periodKnown && !temporal->period))
          return reject("HyperSQL SYSTEM VERSIONING requires a SYSTEM_TIME period");
        temporal->versioned = true;
        break;
      case HsqlDbTemporalOperation::DisableVersioning:
        if (temporal->versioned == false) return reject("HyperSQL SYSTEM VERSIONING is not enabled");
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::Define:
        return reject("invalid ALTER TABLE period operation");
      }
      table.hsqlDbTemporal = std::move(temporal);
      return {};
    }
    if (temporal->period) {
      for (const auto &action : ddl.actions) {
        if (!action.name) continue;
        auto &period = *temporal->period;
        const bool isStart = columnNameEquals(*action.name, period.start);
        if (!isStart && !columnNameEquals(*action.name, period.end)) continue;
        if (action.kind == AlterKind::RenameColumn && action.newName) {
          (isStart ? period.start : period.end) = *action.newName;
        } else if (action.kind == AlterKind::DropColumn || action.kind == AlterKind::AlterType ||
                   action.kind == AlterKind::ModifyColumn || action.kind == AlterKind::SetDefault ||
                   action.kind == AlterKind::DropDefault || action.kind == AlterKind::SetNotNull ||
                   action.kind == AlterKind::DropNotNull) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "HyperSQL cannot drop or redefine a SYSTEM_TIME boundary column"};
        }
      }
      table.hsqlDbTemporal = std::move(temporal);
    }
  }
  if (ddl.tiDbTtl) return applyTiDbTtl(table, *ddl.tiDbTtl);
  if (ddl.spannerTtl) {
    if (auto error = checkSpannerTtl(table, *ddl.spannerTtl)) return error;
    table.spannerTtlColumn = ddl.spannerTtl->column.value_or(std::string{});
    return {};
  }
  if (ddl.tableComment) table.comment = *ddl.tableComment;
  const bool ndbOptionsOnly = profile.extension == SqlExtension::MySqlNdb && !ddl.engine.empty();
  if (ddl.actions.empty() && (ndbOptionsOnly || ddl.tableComment || !ddl.mysqlAlterDirectives.empty()) && !ddl.partition && !ddl.partitionOperation)
    return {};
  for (const auto &action : ddl.actions) {
    if (action.kind != AlterKind::PostgresSetLogged && action.kind != AlterKind::PostgresSetUnlogged) continue;
    if (table.sessionTemporary || table.postgresForeignServer ||
        (table.kindKnown && table.kind != ObjectKind::Table) ||
        (table.postgresPartitionStrategy && table.postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                        "SET LOGGED or UNLOGGED requires an ordinary non-temporary table"};
    table.postgresUnlogged = action.kind == AlterKind::PostgresSetUnlogged;
  }
  for (const auto &action : ddl.actions)
    if (action.kind == AlterKind::MySqlSetTablespace && action.name)
      table.mySqlTablespace = action.name;
  if (!ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) {
          return mysqlIndexAlteration(action.kind) || action.kind == AlterKind::MySqlSetCheckEnforcement ||
              action.kind == AlterKind::MySqlSetConstraintEnforcement || action.kind == AlterKind::TableTriggerMode ||
              action.kind == AlterKind::MySqlIndexKeysMode || action.kind == AlterKind::MySqlTableRebuild ||
              action.kind == AlterKind::MySqlSetTablespace ||
              (action.mysqlTableCharacterSet && !action.mysqlTableCharacterSet->convertsColumns) ||
              action.kind == AlterKind::MySqlDropCheck || action.kind == AlterKind::PostgresTriggerMode ||
              action.kind == AlterKind::PostgresRuleMode || action.kind == AlterKind::PostgresReplicaIdentity ||
              action.kind == AlterKind::PostgresClusterIndex ||
              action.kind == AlterKind::PostgresSetAccessMethod || action.kind == AlterKind::PostgresSetTablespace ||
              action.kind == AlterKind::PostgresSetLogged || action.kind == AlterKind::PostgresSetUnlogged ||
              (action.kind == AlterKind::DropConstraint && action.constraint &&
               action.constraint->kind == ConstraintKind::ForeignKey) ||
              action.kind == AlterKind::ValidateConstraint || action.kind == AlterKind::RenameConstraint;
        })) return {};
  // Constraint changes/dependencies need a dedicated key model. Never
  // keep a primary-key exemption after an unmodeled ALTER.
  const bool ydbNonKeyAlter = dialect == Dialect::Ydb && std::all_of(ddl.actions.begin(), ddl.actions.end(),
      [](const auto &action) {
        return action.kind == AlterKind::AddColumn || action.kind == AlterKind::DropColumn || mysqlIndexAlteration(action.kind);
      });
  if (!ydbNonKeyAlter) {
    table.primaryKeyKnown = false;
    table.primaryKey.clear();
  }
  table.spannerKeyDescending.reset();
  if (dialect == Dialect::PostgreSQL) {
    const bool onlyAddedConstraints = !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) { return action.kind == AlterKind::AddConstraint; });
    if (onlyAddedConstraints) {
      if (const auto added = declaredPostgresTemporalKeys(ddl)) {
        auto keys = std::make_shared<std::vector<PostgresTemporalKeyDefinition>>();
        if (table.postgresTemporalKeys) *keys = *table.postgresTemporalKeys;
        keys->insert(keys->end(), added->begin(), added->end());
        table.postgresTemporalKeys = std::move(keys);
      }
    } else {
      table.postgresTemporalKeys.reset();
      table.postgresTemporalKeysComplete = false;
    }
  }
  for(auto &column:table.columns)if(!column.nonNullKnown && column.sqlType && column.sqlType->nullability==Nullability::NotNull) {
    auto type=*column.sqlType;type.nullability=Nullability::Unknown;column.sqlType=std::make_shared<const SqlType>(std::move(type));
  }
  const bool inferRename = !table.complete && canInferAlterColumns(ddl, profile);
  const bool mysqlColumns = hasFeatureGrammar(profile, SqlFeature::MySqlColumnPlacement) &&
      std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) { return mysqlColumnShapeAction(action.kind); });
  if (mysqlColumns)
    if (auto error = applyMySqlColumnChanges(table, ddl, declarationProfile)) return error;
  for (const auto &action : ddl.actions) {
    if (mysqlColumns && mysqlColumnShapeAction(action.kind)) continue;
    // A rollup has its own column list. Never remove or reposition a
    // base column using an index-local ordinal.
    if (action.dorisChange && action.dorisChange->rollup) {
      if (action.kind == AlterKind::AddColumn || action.kind == AlterKind::ModifyColumn)
        table.complete = table.arityKnown = false;
      continue;
    }
    if (action.kind == AlterKind::DorisColumnOrder && action.dorisChange) {
      // The order list describes the full base index, not sort expressions.
      if (!table.complete || !table.arityKnown) continue;
      const auto &order = action.dorisChange->order;
      if (order.size() != table.columns.size())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                          "Doris ALTER TABLE ORDER BY must include all columns"};
      std::unordered_map<std::string, std::size_t> positions;
      for (std::size_t i = 0; i < table.columns.size(); ++i)
        positions.emplace(asciiUpper(table.columns[i].name), i);
      std::vector<std::size_t> ordinals;
      ordinals.reserve(order.size());
      for (const auto &field : order) {
        const auto found = positions.find(asciiUpper(field));
        if (found == positions.end())
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "unknown or repeated Doris ORDER BY column: " + field};
        ordinals.push_back(found->second);
        positions.erase(found);
      }
      std::vector<ColumnDefinition> reordered;
      reordered.reserve(order.size());
      for (const auto ordinal : ordinals) reordered.push_back(std::move(table.columns[ordinal]));
      table.columns = std::move(reordered);
      continue;
    }
    if (mysqlIndexAlteration(action.kind)) continue;
    const auto *name = action.name ? &*action.name : nullptr;
    if (!name && (isMySqlDialect(dialect) || dialect == Dialect::Oracle) &&
        action.kind == AlterKind::ModifyColumn && action.column)
      name = &action.column->name;
    auto column = std::find_if(
        table.columns.begin(), table.columns.end(), [&](const auto &col) {
          return name && columnNameEquals(col.name, *name);
        });
    if (column != table.columns.end() && column->edbSystemRowId &&
        (action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn ||
         action.kind == AlterKind::AlterType)) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "EDB system ROWID cannot be dropped, renamed or retyped"};
    }
    const bool h2NeedsColumn = dialect == Dialect::H2 && (action.kind == AlterKind::AlterType ||
        action.kind == AlterKind::SetNotNull || action.kind == AlterKind::DropNotNull ||
        action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault ||
        action.kind == AlterKind::DropGenerationExpression);
    const bool damengNeedsColumn = profile.extension == SqlExtension::Dameng &&
        (action.kind == AlterKind::SetNotNull || action.kind == AlterKind::DropNotNull ||
         action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault);
    if ((h2NeedsColumn || damengNeedsColumn) && column == table.columns.end() && table.complete) {
      if (action.ifExists) continue;
      return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "ALTER column does not exist in this script context"};
    }
    const bool altersTtlField = dialect == Dialect::TiDB && name &&
        table.tiDbTtlColumn && !table.tiDbTtlColumn->empty() && columnNameEquals(*table.tiDbTtlColumn, *name);
    if (altersTtlField && action.kind == AlterKind::DropColumn)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "remove TTL before dropping its column"};
    if (auto error = checkSpannerTtlColumnChange(table, action, dialect)) return error;
    if (action.kind == AlterKind::PostgresForeignOptions) {
      if (action.name && column == table.columns.end() && table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "foreign table column not found in this script context"};
      continue;
    }
    if (action.kind == AlterKind::AddColumn && action.column) {
      const auto exists = std::any_of(
          table.columns.begin(), table.columns.end(), [&](const auto &col) {
            return columnNameEquals(col.name, action.column->name);
          });
      if (exists && !action.ifNotExists)
        return Diagnostic{
            DiagnosticCode::InvalidQueryShape, action.origin,
            "column is already declared in this script context"};
      if (exists) continue;
      if (action.ifNotExists && !table.complete) {
        // The name exists on either path, its declaration need not match.
        table.columns.push_back({action.column->name});
      } else table.columns.push_back(declaredColumn(*action.column, declarationProfile));
    } else if (action.kind == AlterKind::DropColumn) {
      if (column == table.columns.end() && table.complete && !action.ifExists)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
      if (column != table.columns.end()) {
        if (std::find(table.netezzaDistribution.begin(), table.netezzaDistribution.end(), column->name) !=
            table.netezzaDistribution.end())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Netezza cannot drop a column used as a distribution key"};
        table.columns.erase(column);
      }
    } else if (action.kind == AlterKind::DropConstraint && action.constraint &&
               action.constraint->kind == ConstraintKind::Unique && table.complete) {
      for (const auto &keyColumn : action.constraint->columns) {
        if (std::none_of(table.columns.begin(), table.columns.end(), [&](const auto &member) {
              return columnNameEquals(member.name, keyColumn);
            }))
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "DROP UNIQUE references a column not found in this script context: " + keyColumn};
      }
    } else if (action.kind == AlterKind::RenameColumn && action.newName) {
      if (column == table.columns.end() && table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
      if (std::any_of(table.columns.begin(), table.columns.end(),
                      [&](const auto &other) {
                        return (column == table.columns.end() ||
                                &other != &*column) &&
                               columnNameEquals(other.name, *action.newName);
                      }))
        return Diagnostic{
            DiagnosticCode::InvalidQueryShape, action.origin,
            "renamed column already exists in this script context"};
      if (column != table.columns.end()) {
        std::replace(table.netezzaDistribution.begin(), table.netezzaDistribution.end(), column->name, *action.newName);
        column->name = *action.newName;
      } else if (inferRename && !action.ifExists) {
        table.columns.push_back({*action.newName});
      }
      if (altersTtlField) table.tiDbTtlColumn = *action.newName;
    } else if (action.kind == AlterKind::SetColumnVisibility && action.columnVisibility) {
      if (column != table.columns.end()) column->hidden = !action.columnVisibility->visible;
      else if (table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
    } else if (action.kind == AlterKind::AlterType && action.type) {
      if (column != table.columns.end()) {
        column->type = action.type->arrayDimensions ? ValueType::Unknown : typeCategory(action.type->name,dialect);
        const bool nativeType = profile.extension == SqlExtension::EdbAdvancedServer ||
                                profile.extension == SqlExtension::Dameng || dialect == Dialect::H2;
        auto type = resolveDeclaredType(*action.type, nativeType ? profile : DialectProfile{dialect}).type;
        if (nativeType) column->type = valueCategory(type);
        if(column->sqlType)type.nullability=column->sqlType->nullability;
        column->sqlType=std::make_shared<const SqlType>(std::move(type));
      }
    } else if ((action.kind == AlterKind::ModifyColumn ||
                action.kind == AlterKind::ChangeColumn) &&
               action.column) {
      if (column != table.columns.end()) {
        if (dialect == Dialect::Oracle) {
          const auto &definition = *action.column;
          const bool wasHidden = column->hidden;
          if (!definition.type.name.empty()) {
            auto replacement = declaredColumn(definition, declarationProfile);
            if (!definition.nullable) replacement.nonNullKnown = column->nonNullKnown;
            *column = std::move(replacement);
          } else if (definition.nullable) {
            auto type = column->sqlType ? *column->sqlType : categoryType(column->type);
            type.nullability = *definition.nullable ? Nullability::Nullable : Nullability::NotNull;
            column->sqlType = std::make_shared<const SqlType>(std::move(type));
            column->nonNullKnown = !*definition.nullable;
          }
          column->hidden = definition.visibility ? !definition.visibility->visible : wasHidden;
          if (wasHidden && !column->hidden)
            std::rotate(column, std::next(column), table.columns.end());
        } else {
          *column = declaredColumn(*action.column, declarationProfile);
        }
        if (altersTtlField) {
          if (!possibleTiDbTtlColumn(column->type, column->sqlType.get()))
            return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                              "the TTL column must retain a DATE, DATETIME or TIMESTAMP type"};
          table.tiDbTtlColumn = column->name;
        }
      } else if ((isMySqlDialect(dialect) || dialect == Dialect::Oracle) && name) {
        if (table.complete)
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "ALTER column not found in this script context"};
        table.columns.push_back(declaredColumn(*action.column, declarationProfile));
      } else {
        table.complete = false;
      }
    } else if (dialect == Dialect::PostgreSQL &&
               (action.kind == AlterKind::SetGenerationExpression || action.kind == AlterKind::DropGenerationExpression ||
                action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault)) {
      if (column == table.columns.end()) {
        if (table.complete)
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "ALTER column not found in this script context"};
        continue;
      }
      auto &storage = column->postgresGenerated;
      using Storage = PostgresGeneratedStorage;
      const auto reject = [&](std::string message) {
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, std::move(message)};
      };
      if (action.kind == AlterKind::SetGenerationExpression) {
        if (storage == Storage::Ordinary)
          return reject("SET EXPRESSION requires a generated column");
      } else if (action.kind == AlterKind::DropGenerationExpression) {
        if (storage == Storage::Virtual)
          return reject("DROP EXPRESSION requires a stored generated column");
        if (storage == Storage::Ordinary && !action.ifExists)
          return reject("DROP EXPRESSION requires a generated column");
        storage = Storage::Ordinary;
      } else if (postgresGeneratedColumn(storage)) {
        return reject("generated columns do not have an independent DEFAULT");
      }
    } else if (dialect == Dialect::H2 && action.kind == AlterKind::DropGenerationExpression && column != table.columns.end()) {
      column->writable = true;
    } else if(action.kind==AlterKind::SetNotNull || action.kind==AlterKind::DropNotNull) {
      if(column!=table.columns.end()) {
        auto type=column->sqlType?*column->sqlType:categoryType(column->type);
        type.nullability=action.kind==AlterKind::SetNotNull?Nullability::NotNull:Nullability::Nullable;
        column->nonNullKnown=action.kind==AlterKind::SetNotNull;
        column->sqlType=std::make_shared<const SqlType>(std::move(type));
      }
    } else if (action.kind == AlterKind::EnableRowSecurity ||
               action.kind == AlterKind::DisableRowSecurity) {
      table.rowSecurityDisabledKnown = action.kind == AlterKind::DisableRowSecurity;
    } else if (action.kind == AlterKind::RenameTable && action.newName) {
      table.name = *action.newName;
    }
    if (const auto &change = action.dorisChange; change && action.column && (change->first || change->after)) {
      // ADD can reallocate the column vector. Resolve both iterators against
      // the current definition so AFTER can refer to an earlier ADD.
      auto from = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &item) {
        return columnNameEquals(item.name, action.column->name);
      });
      if (from == table.columns.end()) continue;
      auto to = table.columns.begin();
      if (change->after) {
        to = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &item) {
          return columnNameEquals(item.name, *change->after);
        });
        if (to == table.columns.end()) {
          if (table.complete)
            return Diagnostic{DiagnosticCode::UnknownColumn, change->origin, "Doris AFTER column does not exist"};
          continue;
        }
        ++to;
      }
      if (to < from) std::rotate(to, from, std::next(from));
      else if (to > std::next(from)) std::rotate(from, std::next(from), to);
    }
  }
  if (dialect == Dialect::MySQL && profile.extension == SqlExtension::None) {
    const auto conversion = std::find_if(ddl.actions.rbegin(), ddl.actions.rend(), [](const auto &action) {
      return action.mysqlTableCharacterSet && action.mysqlTableCharacterSet->convertsColumns;
    });
    if (conversion != ddl.actions.rend()) {
      const auto &change = *conversion->mysqlTableCharacterSet;
      for (auto &column : table.columns) {
        if (!column.sqlType || column.type != ValueType::String) continue;
        const auto family = column.sqlType->family;
        if (family != TypeFamily::String && family != TypeFamily::Character && family != TypeFamily::VarCharacter) continue;
        const bool binary = change.characterSet && asciiUpper(*change.characterSet) == "BINARY";
        column.type = binary ? ValueType::Binary : ValueType::String;
        auto type = categoryType(column.type);
        type.nullability = column.sqlType->nullability;
        if (change.characterSet && !binary) type.characterSet.push_back(*change.characterSet);
        if (change.collation && !binary) type.collation.push_back(*change.collation);
        column.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
    }
  }
  if ((dialect == Dialect::Oracle || dialect == Dialect::MySQL || dialect == Dialect::MariaDB) &&
      table.complete && !ddl.actions.empty() &&
      !table.columns.empty() && std::all_of(table.columns.begin(), table.columns.end(),
                                          [](const auto &column) { return column.hidden; }))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.actions.back().origin,
                      "a table must have a visible column"};
  return {};
}
} // namespace quesail::sql::compiler
