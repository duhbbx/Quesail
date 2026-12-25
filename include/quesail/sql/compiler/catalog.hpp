// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ir_schema.hpp"

namespace quesail::sql::compiler {

enum class ValueType {
  Unknown,
  Null,
  Boolean,
  Integer,
  Decimal,
  String,
  Binary
};
enum class PostgresGeneratedStorage { Unknown, Stored, Virtual, Ordinary };
constexpr bool postgresGeneratedColumn(PostgresGeneratedStorage storage) {
  return storage == PostgresGeneratedStorage::Stored || storage == PostgresGeneratedStorage::Virtual;
}
struct OracleCollectionBinding;
enum class MySqlGeneratedStorage { Ordinary, Virtual, Stored };
struct ColumnDefinition {
  std::string name;
  ValueType type = ValueType::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  // Explicit immediate schema guarantee, independent of soft inferred types.
  bool nonNullKnown=false;
  bool hidden=false; // Explicitly addressable but absent from wildcard expansion.
  PostgresGeneratedStorage postgresGenerated = PostgresGeneratedStorage::Unknown;
  bool derbyGeneratedExpression = false;
  std::shared_ptr<const OracleCollectionBinding> oracleCollection = {};
  bool writable = true;
  bool cqlStatic = false;
  std::shared_ptr<const Db2iPhysicalName> db2iSystemColumn = {};
  bool mysqlNdbBit = false, mysqlNdbVirtual = false, mysqlNdbExplicitDisk = false;
  bool edbSystemRowId = false;
  std::optional<HsqlDbRowBoundary> hsqlDbBoundary;
  bool derbyIdentityAlways = false;
  std::optional<CnosDbColumnRole> cnosDbRole;
  std::string comment;
  // Generated columns occupy a visible VALUES slot, unlike non-writable
  // metadata columns. DEFAULT can be assigned to them explicitly.
  MySqlGeneratedStorage mysqlGenerated = MySqlGeneratedStorage::Ordinary;
  // Explicit declarations/casts distinguish an unbounded type from a
  // catalog entry whose producer omitted its type modifier.
  bool postgresModifiersKnown = false;
  bool mysqlAutoIncrement = false;
  bool sqlServerComputed = false; // Positive evidence of AS (expression), not an identity column.
};
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &,Dialect);
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &, DialectProfile);
struct PostgresTemporalKeyDefinition {
  std::vector<std::string> columns;
  bool primary = false, deferrable = false;
};
struct DamengGeneratedColumn {
  std::string name;
  IdentityKind kind = IdentityKind::None;
};
struct AuroraDsqlConstraintDefinition {
  std::string name;
  ConstraintKind kind = ConstraintKind::Check;
  bool deferrable = false;
  std::optional<bool> validated;
};

struct OracleConstraintDefinition {
  std::optional<std::string> name;
  ConstraintKind kind = ConstraintKind::Check;
  std::vector<std::string> columns;
  bool deferrable = false;
  std::optional<bool> rely = {};
  bool readOnly = false;
};
struct ForeignKeyDefinition {
  std::string name;
  std::vector<std::string> columns;
  std::string refDatabase, refSchema, refTable;
  std::vector<std::string> refColumns;
};

struct TableDefinition {
  std::string database, schema, name;
  std::vector<ColumnDefinition> columns;
  bool complete = true; // false when a derived output includes unresolved '*' /
                        // unnamed expressions.
  bool arityKnown = true;
  ObjectKind kind = ObjectKind::Table;
  // Eligible non-nullable, non-deferrable primary-key knowledge for grouping dependencies.
  // Unknown differs from a known absence of an eligible key.
  bool primaryKeyKnown = false;
  std::vector<std::string> primaryKey;
  std::optional<std::size_t> cqlPartitionKeyCount;
  bool noDescendantsKnown = false; // PostgreSQL table has no inheritance children.
  bool rowSecurityDisabledKnown = false;
  std::vector<std::vector<std::string>> strictUniqueKeys;
  bool sessionTemporary=false;
  std::optional<SqlAnywhereTemporaryTable> sqlAnywhereTemporaryTable;
  std::optional<KsqlSourceCatalog> ksqlSource;
  std::shared_ptr<const VoltDbCatalog> voltDb;
  std::vector<std::string> netezzaDistribution;
  std::optional<std::uint64_t> netezzaRetentionDays;
  // Procedural records may contain record-valued fields. A null entry means
  // the field is a record whose shape is not available at compile time.
  using NestedRecords = std::map<std::string, std::shared_ptr<const TableDefinition>, std::less<>>;
  std::shared_ptr<const NestedRecords> nestedRecords = {};
  // An empty value proves the table has no TTL rule; a disengaged value is unknown.
  std::optional<std::string> tiDbTtlColumn = {};
  // Empty means no policy. A disengaged value means the policy is unknown.
  std::optional<std::string> spannerTtlColumn = {};
  // Bound source columns for Spanner PostgreSQL generated columns defined in the script.
  using SpannerGeneratedDependencies = std::map<std::string, std::vector<std::string>, std::less<>>;
  std::shared_ptr<const SpannerGeneratedDependencies> spannerGeneratedDependencies = {};
  std::shared_ptr<const std::vector<SpannerViewReference>> spannerViewReferences;
  std::optional<OraclePartitionMethod> oraclePartitionMethod = {}, oracleSubpartitionMethod = {};
  std::size_t oraclePartitionArity = 0, oracleSubpartitionArity = 0;
  bool oracleRangeHasUnboundedEnd = false;
  std::shared_ptr<const std::vector<OracleConstraintDefinition>> oracleConstraints;
  bool oracleViewConstraintsComplete = false;
  std::optional<bool> oracleViewEditionable = {};
  std::optional<bool> oracleEditioningView = {}, oracleViewReadOnly = {};
  bool postgresViewBlocksCheck = false; // Proven by the defining query, never assumed for external metadata.
  std::optional<bool> postgresMaterializedViewPopulated = {};
  std::optional<PgPartitionStrategy> postgresPartitionStrategy = {};
  std::size_t postgresPartitionArity = 0;
  std::shared_ptr<const std::vector<PostgresTemporalKeyDefinition>> postgresTemporalKeys = {};
  bool postgresTemporalKeysComplete = false;
  std::shared_ptr<const std::vector<AuroraDsqlConstraintDefinition>> auroraDsqlConstraints;
  bool auroraDsqlConstraintsComplete = false;
  std::optional<bool> postgresUnlogged, postgresPartitionChild;
  std::uint64_t postgresTableIdentity = 0;
  std::shared_ptr<const std::vector<std::uint64_t>> postgresInheritedParents;
  // Empty denotes known unpartitioned storage. Disengaged denotes unknown placement.
  std::optional<std::string> sqlServerPartitionScheme;
  // An empty value identifies a foreign table whose server name is unknown.
  std::optional<std::string> postgresForeignServer;
  // Some servers report materialized views as base tables in the generic catalog.
  bool kindKnown = true;
  // A disengaged value denotes unknown metadata. Kind None proves absence.
  std::optional<DamengGeneratedColumn> damengGeneratedColumn = {};
  // Disengaged means unknown. An empty string means no designated timestamp.
  std::optional<std::string> questDbTimestamp;
  std::optional<std::vector<std::string>> tdengineTagNames;
  // Advisory uniqueness supports foreign-key validation without proving data uniqueness.
  std::optional<std::vector<std::vector<std::string>>> fireboltAdvisoryKeys;
  std::optional<MonetDbTableKind> monetDbTableKind;
  std::optional<MonetDbAccessMode> monetDbAccessMode;
  std::optional<MonetDbPartitionStrategy> monetDbPartitionStrategy;
  // Absent for server metadata without key sort order.
  std::optional<std::vector<bool>> spannerKeyDescending;
  std::shared_ptr<const AthenaCatalogLayout> athenaLayout = {};
  std::optional<SapAseLockScheme> sapAseLockScheme = {};
  std::shared_ptr<const Db2iObjectOptions> db2iObject = {};
  std::shared_ptr<const Db2zTableOptions> db2zTable = {};
  std::shared_ptr<const FabricWarehouseTableCatalog> fabricWarehouse;
  std::shared_ptr<const SnowflakeDynamicTableCatalog> snowflakeDynamicTable;
  std::optional<bool> verticaProjectionEnabled, verticaProjectionHasRange;
  // True for an explicit NDB engine, false for another explicit engine.
  std::optional<bool> mysqlNdbEngine;
  std::optional<std::string> mySqlTablespace;
  bool db2BusinessPeriodKnown = false;
  std::optional<BasicDb2BusinessPeriod<std::string>> db2BusinessPeriod;
  std::shared_ptr<const HsqlDbTemporalCatalog> hsqlDbTemporal;
  // Null means unknown. A present map records exact index names and their key
  // and covering columns as declared in the script.
  using YdbIndexes = std::map<std::string, std::vector<std::string>, std::less<>>;
  std::shared_ptr<const YdbIndexes> ydbIndexes;
  std::string comment;
  // Ephemeral provenance for local navigation. Only meaningful within the
  // supplying catalog snapshot. Synthetic/script declarations have no row.
  std::optional<std::size_t> catalogOrdinal = {};
  std::vector<ForeignKeyDefinition> foreignKeys;
  std::vector<std::vector<std::string>> indexPrefixes;
};
struct ProceduralRecordField {
  std::shared_ptr<const TableDefinition> owner, nested;
  const ColumnDefinition *column = nullptr;
  bool missing = false, record = false;
};
ProceduralRecordField findProceduralRecordField(std::shared_ptr<const TableDefinition>,
    std::vector<std::string>::const_iterator, std::vector<std::string>::const_iterator,
    bool caseInsensitive = false);
ValueType typeCategory(const std::vector<std::string> &,Dialect);
enum class OracleCollectionKind : std::uint8_t { NestedTable, AssociativeArray, Varray };
enum class OracleCollectionMethod : std::uint8_t { Count, Delete, Exists, Extend, First, Last, Limit, Next, Prior, Trim };
struct OracleCollectionProcedure {
  OracleCollectionMethod method;
  std::uint32_t receiver;
};
struct OracleCollectionBinding {
  SqlType index, element;
  std::shared_ptr<const TableDefinition> elementRecord;
  OracleCollectionKind kind = OracleCollectionKind::NestedTable;
  std::shared_ptr<const OracleCollectionBinding> elementCollection = {};
};
struct ExternalSymbol {
  std::vector<std::string> name;
  std::uint32_t symbol = 0;
  ValueType type = ValueType::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  bool record = false;
  std::shared_ptr<const TableDefinition> recordDefinition = {};
  bool preserveUnresolvedSpelling = false;
  bool writable = true;
  std::shared_ptr<const OracleCollectionBinding> oracleCollection = {};
};
enum class RoutineKind { Unknown, Scalar, Aggregate, Window, Procedure, TableFunction, TriggerFunction, EventTriggerFunction };
enum class OracleMacroOperandKind { Scalar, Relation, ColumnNames };
OracleMacroOperandKind oracleMacroOperandKind(const std::vector<std::string> &typeName);
enum class FunctionVolatility { Unknown, Immutable, Stable, Volatile };
struct RoutineFormalParameter {
  std::string name;
  bool hasDefault = false, variadic = false;
  bool defaultKnown = true;
  std::string typeName = {};
  bool outputOnly = false;
  bool notNull = false;
  OracleMacroOperandKind oracleMacroOperand = OracleMacroOperandKind::Scalar;
  bool sqlServerReadOnly = false;
  std::shared_ptr<const TableDefinition> sqlServerTableType = {};
  std::optional<ParameterMode> damengMode = {};
};
struct OracleIteratorCursorBinding {
  std::vector<std::string> name;
  std::uint32_t cursor = 0, variable = 0;
  bool weak = false;
  std::shared_ptr<const TableDefinition> row;
  std::shared_ptr<const std::vector<RoutineFormalParameter>> parameters;
  std::uint32_t recordType = 0;
};
struct RoutineDefinition {
  std::string database, schema, name;
  std::size_t minArguments = 0, maxArguments = 0;
  bool procedure = false, variadic = false;
  ValueType resultType = ValueType::Unknown;
  RoutineKind kind = RoutineKind::Unknown;
  FunctionVolatility volatility = FunctionVolatility::Unknown;
  std::shared_ptr<const SqlType> sqlType = {};
  std::shared_ptr<const TableDefinition> tableResult = {};
  std::shared_ptr<const std::vector<RoutineFormalParameter>> parameters = {};
  std::string packageName;
  std::uint32_t proceduralScope = 0;
  std::uint32_t oracleRecordType = 0;
  std::uint32_t oracleAssociativeType = 0;
  std::shared_ptr<const SqlType> oracleAssociativeIndex = {};
  std::shared_ptr<const OracleCollectionBinding> oracleResultCollection = {};
  std::shared_ptr<const TableDefinition> oracleResultRecord = {};
  std::string proceduralLabel = {};
  bool proceduralUnqualified = true;
  std::optional<OracleSqlMacroKind> oracleSqlMacro;
  std::optional<bool> damengCalculate = {};
  std::string comment;
  std::optional<bool> postgresStrict = {};
};
bool oracleLocalRoutineMatches(const RoutineDefinition &, const std::vector<std::string> &);
enum class SemanticEnvironment { Sql, ProceduralScalar, ProceduralCondition };
enum class TiDbReadContext { Current, InTransaction, NextSnapshot, HistoricalTransaction };
constexpr bool tiDbHistoricalRead(TiDbReadContext state) {
  return state == TiDbReadContext::NextSnapshot || state == TiDbReadContext::HistoricalTransaction;
}
class LocalBindingScope;
enum class DamengTriggerContext { None, Body, Condition };
struct MySqlTriggerRows {
  std::uint32_t oldSymbol = 0, newSymbol = 0;
  std::shared_ptr<const TableDefinition> definition;
  unsigned events = 0;
};
struct NameResolutionContext {
  struct LocalTable {
    std::shared_ptr<const TableDefinition> definition;
    SourceRange origin;
    std::shared_ptr<const TableDefinition> declaredType = {};
    bool readOnly = false;
    std::string variable = {};
    const std::string &name() const { return variable.empty() ? definition->name : variable; }
  };
  using LocalTables = std::vector<LocalTable>;
  std::string database, schema;
  Dialect dialect = Dialect::PostgreSQL;
  std::vector<ExternalSymbol> locals = {}; // Bound by the enclosing procedural scope.
  LocalNamePolicy localPolicy = LocalNamePolicy::PreferLocals;
  std::vector<RoutineDefinition> routines = {};
  std::shared_ptr<const std::vector<OracleIteratorCursorBinding>> oracleIteratorCursors = {};
  SemanticEnvironment environment=SemanticEnvironment::Sql;
  std::shared_ptr<const std::vector<SqlType>> postgresPreparedParameters = {};
  std::shared_ptr<const LocalTables> sqlServerTables = {};
  bool sqlServerTablesComplete = false;
  TiDbReadContext tiDbReadContext = TiDbReadContext::Current;
  std::shared_ptr<const VitessRoutingTarget> vitessTarget = {};
  bool oracleGroupByPositionEnabled = false;
  bool db2SchemaUnknown = false;
  bool derbySchemaUnknown = false;
  InformixDatabaseScope informixDatabaseScope = InformixDatabaseScope::Inherited;
  // In *SYS mode an unset current schema uses the server's ordered library list.
  bool db2iLibraryLookup = false;
  std::shared_ptr<const std::vector<std::string>> db2iLibraryList = {};
  std::optional<std::string> db2iCurrentLibrary = {}, db2iDefaultSchema = {};

  std::optional<Db2Isolation> db2SessionIsolation;
  std::optional<int> db2LockTimeoutSeconds; // Disengaged when effective seconds depend on server settings or a variable.
  FirebirdDecFloatContext firebirdDecFloat;
  std::shared_ptr<const std::string> firebirdTimeZone; // Explicitly established in the current attachment.
  // Written CURRENT PATH entries. SYSIBM is implicit during routine lookup.
  std::shared_ptr<const std::vector<std::string>> db2RoutinePath = {};
  // The written names, excluding PostgreSQL's implicit temporary and system schemas.
  std::shared_ptr<const std::vector<PgSearchPathEntry>> postgresSearchPath = {};
  bool postgresSearchPathUnknown = false;
  std::optional<bool> sqlServerAnsiNulls;
  // An unspecified broker default leaves plan-specific checks provisional.
  std::optional<bool> pinotMultiStage;
  std::shared_ptr<const PinotQueryOptions> pinotRequestOptions;
  // Explicit batch scope. Routine and dynamic SQL entry points have separate scopes.
  std::shared_ptr<const std::vector<SqlServerLocalScalar>> sqlServerScalars = {};
  // Variables follow the instance collation, which can differ from the current database's.
  std::optional<bool> sqlServerScalarCaseSensitive;
  bool sqlServerScalarsComplete = false;
  bool cockroachHistoricalRead = false;
  // A null pointer denotes current data. An empty string denotes a timestamp
  // whose value depends on runtime evaluation.
  std::shared_ptr<const std::string> cockroachTransactionTimestamp = {};
  std::optional<bool> sqlServerQuotedIdentifier;
  std::optional<bool> crateErrorOnUnknownObjectKey;
  // Immutable bindings shared by statements in the same lexical scope.
  std::shared_ptr<const LocalBindingScope> localScope = {};
  bool firebirdPsql = false;
  bool firebirdDmlTrigger = false;
  bool oraclePlSql = false;
  bool edbSpl = false;
  bool edbAutonomous = false;
  bool oracleBulkSelect = false;
  std::optional<bool> synapseMultiColumnDistribution = {};
  std::optional<bool> fabricWarehouseCaseSensitive = {};
  DamengTriggerContext damengTrigger = DamengTriggerContext::None;
  std::shared_ptr<const MySqlTriggerRows> mySqlTriggerRows;
  std::shared_ptr<const TableDefinition> sqlServerTriggerTable = {};
  std::shared_ptr<const std::vector<std::vector<std::string>>> trinoRoutinePath = {};
  // A null pointer means the session setting is unknown.
  std::shared_ptr<const BasicDamengIdentityInsert<std::vector<std::string>>> damengIdentityInsert = {};
  LocalNamePolicy postgresRoutineNamePolicy = LocalNamePolicy::ErrorOnConflict;
  std::optional<bool> polarSkipPartitionValidation;
  IvorySqlMode ivorySqlMode = IvorySqlMode::PostgreSQL;
  std::optional<EdbCompatibility> edbCompatibility;
  std::optional<RedshiftSuperSettings> redshiftSuperSettings;
  bool separateMySqlSchema = false; // A two-part table name selects a schema in the current database.
  bool olapCatalogs = false;
  // Offline query identifiers use the database collation. Do not reuse
  // sqlServerScalarCaseSensitive, which describes the instance instead.
  std::optional<bool> sqlServerQueryCaseSensitive = {};
  void configureSqlServerQueryNames(Dialect engine, const LanguageOptions &options) {
    if (engine == Dialect::SQLServer && options.extension == SqlExtension::None &&
        options.sqlServerCaseSensitiveIdentifiers.has_value())
      sqlServerQueryCaseSensitive = options.sqlServerCaseSensitiveIdentifiers;
  }
  void configureMySqlNamespaces(SqlExtension extension) {
    if (extension == SqlExtension::HighGoMySql) separateMySqlSchema = true;
    if (!isOlapExtension(extension)) return;
    olapCatalogs = true;
    // Older MySQL-compatible snapshots store the same database in both
    // slots. Keep that representation until a catalog is selected.
    if (!database.empty() && !schema.empty() && database != schema) separateMySqlSchema = true;
  }
  const std::vector<ExternalSymbol> &localSymbols() const;
  void clearLocalSymbols();
  // For a script SET search_path. Empty means that no written path can
  // be resolved safely. Session defaults remain the catalog's responsibility.
  std::vector<std::string> postgresRoutinePath() const;
};
bool oraclePackagedRoutineMatches(const NameResolutionContext &, const RoutineDefinition &,
                                  const std::vector<std::string> &);
// Positive, bounded symbol enumeration; separate from DDL grammar kinds and
// negative existence proofs. Entries do not imply a live server connection.
enum class CatalogObjectKind { Database, Schema, Table, View, MaterializedView,
  Index, Sequence, Trigger, Function, Procedure, Type, Synonym, Package, Event, Statistic, Role, MySqlAccount,
  Publication, Subscription, DatabaseLink, ForeignDataWrapper, ForeignServer, EventTrigger, TableGroup, ChangeStream, Projection,
  PartitionFunction, PartitionScheme, Tablespace };
enum class PgPublicationScope { Empty, Explicit, AllTables, AllSequences, AllTablesAndSequences };
struct PgSubscriptionState {
  std::optional<bool> enabled, hasSlot;
  std::shared_ptr<const std::vector<std::string>> publications;
};
struct OracleSynonymReference {
  std::vector<std::string> target;
  bool remote = false;
};
struct OracleDatabaseLinkState {
  OracleDatabaseLinkMode mode = OracleDatabaseLinkMode::ConnectedUser;
  bool shared = false;
  std::string fixedUser, authenticationUser;
};
struct PostgresTypeDefinition {
  std::shared_ptr<const TableDefinition> composite;
  std::shared_ptr<const std::vector<PostgresEnumLabel>> enumeration;
  std::unordered_set<std::string> enumValues;
};
struct CatalogObjectDefinition {
  CatalogObjectKind kind=CatalogObjectKind::Table;
  std::string database,schema,name,parent,detail;
  std::vector<std::string> indexKeys = {};
  std::shared_ptr<const OracleSynonymReference> oracleSynonym = {};
  std::optional<PgPublicationScope> postgresPublicationScope = {};
  std::shared_ptr<const ModelSpannerStream> spannerChangeStream = {};
  std::shared_ptr<const PgSubscriptionState> postgresSubscriptionState = {};
  std::shared_ptr<const OracleDatabaseLinkState> oracleDatabaseLinkState = {};
  std::shared_ptr<const PostgresTypeDefinition> postgresType = {};
  std::shared_ptr<const TableDefinition> sqlServerTableType = {};
  std::shared_ptr<const SqlType> h2SequenceType = {};
  std::shared_ptr<const std::vector<CnosDbDatabaseOption>> cnosDbDatabaseOptions;
  std::string comment;
  std::optional<std::size_t> sqlServerPartitionCount;
  std::shared_ptr<const SqlType> sqlServerPartitionParameterType;
  // A value denotes an InnoDB undo tablespace and whether new undo is enabled.
  std::optional<bool> mySqlUndoActive;
  std::shared_ptr<const std::vector<std::string>> mysqlFunctionalColumns = {};
};
// Providers receive dialect-normalized names. Database-specific catalogue
// matching (e.g. MySQL lower_case_table_names) belongs to the snapshot
// provider.

using TableObjectNameFilter = std::function<bool(const std::string &name)>;
using NamespaceNameFilter = std::function<bool(const std::string &name)>;
using CatalogObjectNameFilter = std::function<bool(const std::string &database, const std::string &schema,
                                                    const std::string &name, const std::string &parent)>;
using RelationNameFilter = std::function<bool(const std::string &database, const std::string &schema,
                                              const std::string &name, ObjectKind kind)>;
using RoutineNameFilter = std::function<bool(const std::string &database, const std::string &schema,
                                            const std::string &packageName, const std::string &name)>;
class CatalogSnapshot {
protected:
  // Resolve via the provider's qualified lookup, including script-local
  // declarations and schema renames. Never recurse with an unqualified name.
  std::vector<RoutineDefinition> postgresPathRoutines(const NameResolutionContext &,
                                                     const std::string &, bool) const;
public:
  // Completion enumeration is bounded and must never perform network I/O.
  virtual std::vector<TableDefinition> listRelations(const NameResolutionContext&,std::size_t) const {return {};}
  virtual std::vector<RoutineDefinition> listRoutines(const NameResolutionContext&,bool,std::size_t) const {return {};}
  // A negative answer skips enumeration only: no currently listed Oracle
  // routine or sequence can start with this qualifier. Never a binding test.
  virtual bool mayListOracleMembers(std::string_view) const { return true; }
  // Advisory names for interactively completing a missing physical source.
  // They carry no type, arity or existence proof. Stop when the visitor returns false.
  virtual void visitCachedColumnNames(const NameResolutionContext &, const std::vector<std::string> &,
                                      const std::function<bool(std::string)> &) const {}
  // These overloads can push an in-memory completion predicate ahead of the result cap.
  virtual std::vector<TableDefinition> matchingRelations(const NameResolutionContext&,std::size_t,
                                                         const RelationNameFilter &) const;
  virtual std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext&,bool,std::size_t,
                                                          const RoutineNameFilter &) const;
  virtual std::vector<PackageVariableDefinition> findEdbPackageVariables(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::vector<PackageTypeDefinition> findEdbPackageTypes(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  // Completion-only database/schema spellings. Providers can filter before
  // the cap without materializing columns or treating inferred names as DDL.
  virtual std::vector<std::string> matchingNamespaces(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const NamespaceNameFilter &) const;
  // Evaluate visibility and spelling before consuming a completion slot.
  // The predicate sees only identity fields, never comments or DDL payloads.
  virtual std::vector<CatalogObjectDefinition> matchingObjects(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const CatalogObjectNameFilter &) const;
  virtual std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const {return {};}
  virtual bool hasSpannerChangeStream(const NameResolutionContext &, const std::vector<std::string> &) const {
    return false;
  }
  virtual std::optional<bool> spannerChangeStreamPresence(const NameResolutionContext &context,
                                                          const std::vector<std::string> &name) const {
    return hasSpannerChangeStream(context, name) ? std::optional<bool>{true} : std::nullopt;
  }
  // Exact schema-qualified synonym lookup. The entry may omit an unknown target.
  virtual std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::optional<CatalogObjectDefinition> findPostgresType(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  virtual std::optional<CatalogObjectDefinition> findSqlServerType(const NameResolutionContext &,
      const std::vector<std::string> &) const;
  virtual std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const { return {}; }
  // Server-wide positive evidence only. An absent policy may live on a
  // remote server whose components have not been loaded.
  virtual std::vector<std::string> listDorisIndexPolicies(InspectionKind, std::size_t) const { return {}; }
  virtual bool dorisIndexPolicyRemoved(std::string_view) const { return false; }
  virtual std::optional<InspectionKind> dorisIndexPolicyKind(std::string_view) const { return {}; }
  // Positive index names for the resolved table, including schema ownership.
  // A missing entry has no meaning when metadata is partial or stale.
  virtual std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const { return {}; }
  // Statistics names that can be managed independently of indexes.
  virtual std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const { return {}; }
  // Resolve the owner first, then filter visible Index or Statistic names
  // before applying the result limit. Never infer absence from a partial list.
  virtual std::vector<std::string> matchingTableObjects(const NameResolutionContext &,
      const std::vector<std::string> &, CatalogObjectKind, std::size_t, const TableObjectNameFilter &) const;
  // Empty means the ordered key is unknown. Included columns are not keys.
  virtual std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const { return {}; }
  // Physical owners for unqualified SQL Server relations, in lookup order.
  // An empty result means that the provider cannot establish the default.
  virtual std::vector<std::string> sqlServerRelationPath(const NameResolutionContext &) const {
    return {};
  }
  virtual bool current() const {return true;}
  virtual ~CatalogSnapshot() = default;
  virtual std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &name) const = 0;
  virtual bool tableLookupComplete(const NameResolutionContext &,
                                   const std::vector<std::string> &) const {
    return true;
  }
  virtual bool relationNameEquals(std::string_view a,
                                  std::string_view b) const {
    return a == b;
  }
  virtual bool columnNameEquals(std::string_view a, std::string_view b) const {
    return a == b;
  }
  virtual std::vector<RoutineDefinition>
  findRoutines(const NameResolutionContext &, const std::vector<std::string> &,
               bool) const {
    return {};
  }
  virtual bool routineLookupComplete(const NameResolutionContext &,
                                     const std::vector<std::string> &,
                                     bool) const {
    return false;
  }
};
class MemoryCatalog final : public CatalogSnapshot {
public:
  std::vector<CatalogObjectDefinition> objects;
  std::vector<std::string> matchingNamespaces(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const NamespaceNameFilter &) const override;
  std::vector<CatalogObjectDefinition> matchingObjects(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const CatalogObjectNameFilter &) const override;
  std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const override;
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> matchingTableObjects(const NameResolutionContext &,
      const std::vector<std::string> &, CatalogObjectKind, std::size_t,
      const TableObjectNameFilter &) const override;
  std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const override;
  std::vector<TableDefinition> listRelations(const NameResolutionContext&,std::size_t) const override;
  std::vector<RoutineDefinition> listRoutines(const NameResolutionContext&,bool,std::size_t) const override;
  std::vector<TableDefinition> matchingRelations(const NameResolutionContext&,std::size_t,
                                                 const RelationNameFilter &) const override;
  std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext&,bool,std::size_t,
                                                  const RoutineNameFilter &) const override;
  std::vector<TableDefinition> tables;
  std::vector<RoutineDefinition> routines;
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &,
                                              const std::vector<std::string> &,
                                              bool) const override;
  std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &name) const override;
};

} // namespace quesail::sql::compiler
