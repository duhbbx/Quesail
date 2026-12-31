// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_ddl_dialects_a.hpp"
#include "dialect_ext.hpp"
#include "ir_box.hpp"

namespace quesail::sql::compiler {

template <class Name> struct BasicCrateFullText {
  Name name;
  std::vector<BasicCrateColumnPath<Name>> columns;
  std::optional<std::string> analyzer;
  SourceRange nameOrigin, origin;
};
struct CrateTableSetting {
  std::string name;
  ExprId expression = 0;
  bool reset = false;
  SourceRange origin;
};
template <class Name> struct BasicCrateTable {
  std::vector<BasicCrateColumnPath<Name>> partitions;
  std::optional<BasicCrateColumnPath<Name>> routing;
  std::optional<std::uint64_t> shards;
  std::optional<SourceRange> clusterOrigin, settingsOrigin;
  std::vector<BasicCrateFullText<Name>> fullTextIndexes;
  std::vector<CrateTableSetting> settings;
};
enum class MonetDbTableKind { Regular, Merge, Replica };
enum class MonetDbIndexKind { Declared, Imprints, Ordered };
enum class MonetDbAccessMode { ReadWrite, ReadOnly, InsertOnly };
struct MonetDbIndexSyntax {
  MonetDbIndexKind kind = MonetDbIndexKind::Declared;
  // A written UNIQUE marker does not create a SQL uniqueness constraint.
  bool uniqueSpelling = false;
  SourceRange origin, tableOrigin;
};
struct MonetDbTableAccess {
  MonetDbAccessMode mode;
  SourceRange origin;
};
enum class MonetDbPartitionStrategy { None, Range, Values };
enum class MonetDbPartitionBound { None, Range, Values, NullOnly };
enum class MonetDbTableAction { Add, Set, Drop };
struct MonetDbTableLayout {
  MonetDbTableKind kind = MonetDbTableKind::Regular;
  MonetDbPartitionStrategy strategy = MonetDbPartitionStrategy::None;
  ExprId key = 0;
  bool namedColumn = false;
  SourceRange origin;
};
template <class Qualified> struct BasicMonetDbTableLink {
  MonetDbTableAction action = MonetDbTableAction::Add;
  Qualified relation;
  MonetDbPartitionBound bound = MonetDbPartitionBound::None;
  ExprId lower = 0, upper = 0;
  std::vector<ExprId> values;
  bool withNullValues = false, cascade = false, restrict = false;
  SourceRange origin, relationOrigin;
};
enum class HologresPropertyKind {
  Other, Orientation, Distribution, Clustering, EventTime, Bitmap, Dictionary, TableGroup, Ttl, StorageMode
};
enum class HologresColumnMode { Default, Ascending, Descending, On, Off, Auto };
enum class HologresOrientation { Row, Column, Hybrid };
struct HologresPropertyColumn {
  std::string name;
  HologresColumnMode mode = HologresColumnMode::Default;
};
struct HologresProperty {
  HologresPropertyKind kind = HologresPropertyKind::Other;
  std::string name, value;
  SourceRange origin, valueOrigin;
  std::vector<HologresPropertyColumn> columns;
  std::optional<HologresOrientation> orientation;
  std::optional<std::uint64_t> ttlSeconds;
};
enum class PolarDbXDatabaseMode { Auto, Drds };
struct PolarDbXDatabaseOptions {
  std::optional<PolarDbXDatabaseMode> mode;
  std::optional<bool> defaultSingle;
  std::optional<std::string> locality;
  SourceRange modeOrigin, defaultSingleOrigin, localityOrigin;
};
enum class PolarDbXIndexKind { Local, Global, Clustered };
template <class Name> struct BasicPolarDbXIndex {
  PolarDbXIndexKind kind = PolarDbXIndexKind::Local;
  std::vector<Name> coveringColumns;
  std::vector<SourceRange> coveringOrigins;
  std::optional<BasicTablePartition<Name>> partition;
  std::optional<BasicDrdsLayout<Name>> drds;
  SourceRange origin;
};
enum class GBase8sTableKind { Raw, Standard };
enum class GBase8sDatabaseLogging { Unbuffered, Buffered, Ansi };
enum class GBase8sLockMode { Row, Page };
template <class Name> struct BasicGBase8sFragmentEntry {
  std::optional<Name> name;
  Name dbspace;
  ExprId predicate = 0;
  bool remainder = false;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sFragmentation {
  bool roundRobin = false;
  std::vector<BasicGBase8sFragmentEntry<Name>> entries;
  SourceRange origin;
};
template <class Name> struct BasicGBase8sLayout {
  std::optional<GBase8sTableKind> tableKind;
  std::optional<GBase8sDatabaseLogging> logging;
  std::optional<bool> nlsCaseInsensitive;
  std::optional<Name> dbspace;
  std::optional<GBase8sLockMode> lockMode;
  std::optional<BasicGBase8sFragmentation<Name>> fragmentation;
};
template <class Name> struct BasicIoTDbMeasurement {
  Name name;
  std::optional<Name> alias;
  std::string type;
  std::optional<std::string> encoding, compressor;
  std::vector<std::pair<std::string, std::string>> tags, attributes;
  SourceRange origin;
};
template <class Name> struct BasicIoTDbTreeDdl {
  bool aligned = false;
  std::vector<BasicIoTDbMeasurement<Name>> measurements;
};
enum class XuguPartitionBoundary { Values, Maximum, OtherValues };
struct XuguPartitionInterval {
  std::uint64_t amount;
  IntervalUnit unit;
};
template <class Name> struct BasicXuguPartitionEntry {
  std::optional<Name> name;
  XuguPartitionBoundary boundary = XuguPartitionBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLevel {
  PartitionMethod method = PartitionMethod::Hash;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicXuguPartitionEntry<Name>> entries;
  std::optional<std::uint64_t> count;
  std::optional<XuguPartitionInterval> interval;
  SourceRange origin;
};
template <class Name> struct BasicXuguPartitionLayout {
  BasicXuguPartitionLevel<Name> primary;
  std::optional<BasicXuguPartitionLevel<Name>> secondary;
};
enum class GBase8cOrientation { Row, Column };
struct GBase8cStorage {
  std::optional<GBase8cOrientation> orientation;
  std::optional<bool> compressed;
  std::optional<std::uint64_t> fillFactor;
  SourceRange origin;
};
template <class Name> struct BasicGoldenShard {
  Name group;
  bool maximum = false;
  std::vector<ExprId> bound;
  SourceRange origin;
};
template <class Name> struct BasicGoldenDistribution {
  bool range = false;
  std::vector<Name> keys;
  std::vector<SourceRange> keyOrigins;
  std::vector<BasicGoldenShard<Name>> shards;
  SourceRange origin;
};
struct ManticoreTableOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicManticoreQueryOption {
  Name name;
  ExprId value = 0;
  std::vector<std::pair<Name, std::uint64_t>> weights;
  SourceRange origin;
};
struct TranswarpTableProperty {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSort {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template <class Name> struct BasicTranswarpSecondaryIndex {
  Name column;
  bool add = true;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicTranswarpLayout {
  std::optional<std::string> format, location;
  bool external = false;
  std::optional<std::uint64_t> bucketCount;
  std::vector<Name> bucketColumns;
  std::vector<SourceRange> bucketColumnOrigins;
  std::vector<BasicTranswarpSort<Name>> order;
  std::vector<BasicColumnSpec<Name, Qualified>> partitionColumns;
  std::vector<TranswarpTableProperty> properties;
  std::vector<std::string> rowKey;
  SourceRange origin;
};
enum class SunDbPlacement { Cloned, Hash, Range, List, Rebalance };
enum class SunDbBoundary { Values, Maximum, Default };
template <class Name> struct BasicSunDbShard {
  Name name;
  std::optional<Name> group;
  SunDbBoundary boundary = SunDbBoundary::Values;
  std::vector<ExprId> values;
  SourceRange origin;
};
template <class Name> struct BasicSunDbLayout {
  SunDbPlacement placement = SunDbPlacement::Cloned;
  std::vector<Name> keys, groups;
  std::vector<SourceRange> keyOrigins, groupOrigins;
  std::optional<std::uint64_t> count;
  bool clusterWide = false;
  std::vector<BasicSunDbShard<Name>> shards;
  SourceRange origin;
};

enum class TableStorageOrientation { Row, Column };
struct VastbaseStorageParameter {
  std::string name;
  TokenKind kind;
  std::string value;
  SourceRange origin;
};
template<class Name> struct BasicVastbaseLayout {
  std::optional<TableStorageOrientation> orientation;
  std::optional<bool> compressed;
  std::vector<VastbaseStorageParameter> parameters;
  std::vector<Name> clusterKey;
  std::vector<SourceRange> clusterKeyOrigins;
  SourceRange clusterOrigin;
};
struct FlinkTableOption {
  std::string key, value;
  SourceRange origin;
};
template<class Name> struct BasicFlinkLayout {
  struct Watermark {
    Name column;
    ExprId expression;
    SourceRange columnOrigin;
  };
  std::optional<Watermark> watermark;
  std::vector<Name> partitionColumns;
  std::vector<SourceRange> partitionOrigins;
  std::vector<FlinkTableOption> options;
};
struct CqlOptionEntry {
  std::string name;
  Token value;
  SourceRange origin;
};
enum class CqlReplicationStrategy { Default, Simple, NetworkTopology, Local, Custom };
struct CqlReplicationPolicy {
  CqlReplicationStrategy strategy = CqlReplicationStrategy::Default;
  std::optional<std::string> className;
  std::vector<CqlOptionEntry> options;
  SourceRange origin;
};
struct CqlTabletPolicy {
  std::optional<bool> enabled;
  std::optional<std::int64_t> initial;
  SourceRange origin;
};
struct CqlKeyspaceSpec {
  std::optional<CqlReplicationPolicy> replication;
  std::optional<CqlTabletPolicy> tablets;
  std::optional<bool> durableWrites;
  SourceRange origin;
};
enum class CqlIndexSelector { Column, Keys, Values, Entries, Full };
enum class CqlIndexImplementation { Default, LocalTable, StorageAttached, Custom };
template<class Name> struct BasicCqlIndex {
  struct Target { Name column; CqlIndexSelector selector; SourceRange origin; };
  std::vector<Name> localPartition;
  std::vector<Target> targets;
  std::vector<CqlOptionEntry> options;
  std::optional<std::string> className;
  CqlIndexImplementation implementation = CqlIndexImplementation::Default;
  bool custom = false, optionsSpecified = false;
  SourceRange origin;
};
template<class Name> struct BasicCqlLayout {
  struct OrderColumn {
    Name name;
    bool descending;
    SourceRange origin;
  };
  std::vector<OrderColumn> clusteringOrder;
  std::optional<std::uint64_t> defaultTtl;
  SourceRange origin;
};
struct CqlReadOptions {
  ExprId perPartitionLimit = 0;
  bool allowFiltering = false, bypassCache = false;
};
struct CqlWriteOptions {
  ExprId ttl = 0, timestamp = 0;
  ExprId ifCondition = 0;
  std::vector<ExprId> deleteTargets;
  bool ifNotExists = false;
  bool ifExists = false;
};
enum class VoltExportEvent { Insert, Delete, UpdateOld, UpdateNew };
template <class Name> struct BasicVoltRoute {
  Name target;
  bool migrate = false, topic = false;
  std::vector<VoltExportEvent> events;
  std::vector<Name> key, value;
  SourceRange origin;
};
template <class Name> struct BasicVoltTtl {
  Name column;
  std::uint64_t value = 0;
  IntervalUnit unit = IntervalUnit::Second;
  std::optional<std::uint64_t> batchSize, maxFrequency;
  SourceRange origin;
};
template <class Name> struct BasicVoltTable {
  std::optional<Name> partition;
  std::optional<SourceRange> partitionOrigin;
  std::optional<BasicVoltRoute<Name>> route;
  std::optional<BasicVoltTtl<Name>> ttl;
  bool stream = false, dropTtl = false;
  SourceRange origin;
};
struct VoltDbCatalog {
  struct Key {
    std::vector<std::string> columns;
    bool assumed = false;
  };
  std::vector<Key> keys;
  std::optional<std::string> partition;
  std::optional<bool> ttlPresent;
  bool stream = false;
};

enum class NetezzaBackup { On, Off, DataOff };
enum class NetezzaStorage { Block, Object };
enum class TimesTenDistribution { Hash, Reference, Duplicate };
struct TimesTenAgingPeriod {
  std::uint64_t amount = 0;
  IntervalUnit unit = IntervalUnit::None;
  SourceRange origin;
};
template<class Name> struct BasicTimesTenAging {
  std::optional<Name> column;
  std::optional<TimesTenAgingPeriod> lifetime, cycle;
  bool enabled = true;
};
template<class Name> struct BasicTimesTenTable {
  std::vector<Name> hashColumns, distributionColumns;
  std::optional<std::uint64_t> hashPages;
  std::optional<TimesTenDistribution> distribution;
  std::optional<Name> foreignKey;
  std::optional<BasicTimesTenAging<Name>> aging;
  SourceRange origin;
};
struct NetezzaTableOptions {
  std::optional<NetezzaBackup> backup;
  std::optional<NetezzaStorage> storage;
  std::optional<std::uint64_t> retentionDays;
  bool organizeNone = false, rowSecurity = false;
  SourceRange origin;
};

enum class AlloyDbDistance { L2, DotProduct, Cosine };
enum class AlloyDbScannMode { Auto, Manual };
enum class AlloyDbQuantizer { Flat, Sq8, Ah };
enum class AlloyDbScannOptimization { Balanced, Search };
struct AlloyDbScannIndex {
  std::optional<AlloyDbDistance> distance;
  std::optional<AlloyDbScannMode> mode;
  std::optional<AlloyDbQuantizer> quantizer;
  std::optional<AlloyDbScannOptimization> optimization;
  std::optional<std::uint64_t> dimensions, leaves, levels;
  std::optional<bool> pca, autoMaintenance;
  SourceRange origin;
};

enum class KsqlSourceKind { Stream, Table };
struct KsqlSourceCatalog {
  KsqlSourceKind kind = KsqlSourceKind::Stream;
  bool readOnly = false, derived = false;
};
struct KsqlProperty {
  std::string name;
  TokenKind valueKind;
  std::string value;
  SourceRange origin, valueOrigin;
};
struct KsqlSource : KsqlSourceCatalog {
  bool deleteTopic = false;
  std::vector<KsqlProperty> properties;
  SourceRange origin;
};

enum class SqlAnywhereTemporaryScope { Global, Local, DeclaredLocal, HashLocal };
enum class SqlAnywhereCommitRows { Delete, Preserve, NonTransactional };
struct SqlAnywhereTemporaryTable {
  SqlAnywhereTemporaryScope scope;
  std::optional<SqlAnywhereCommitRows> writtenCommit;
  bool shared = false;
  SourceRange origin;
  bool local() const { return scope != SqlAnywhereTemporaryScope::Global; }
  SqlAnywhereCommitRows commitRows() const {
    return writtenCommit.value_or(scope == SqlAnywhereTemporaryScope::HashLocal
        ? SqlAnywhereCommitRows::Preserve : SqlAnywhereCommitRows::Delete);
  }
};
enum class SapIqIndexKind { Compare, Date, DateTime, HighGroup, HighNonGroup, LowFast, Text, Time, Word };
std::string_view sapIqIndexKindName(SapIqIndexKind);
struct SapIqIndex {
  SapIqIndexKind kind = SapIqIndexKind::HighGroup;
  bool explicitKind = false;
  std::optional<std::uint64_t> notifyRows;
  std::optional<std::string> delimiters;
  std::optional<std::uint16_t> wordLimit;
  SourceRange origin;
};

enum class CouchbaseNamespaceObject : std::uint8_t { Scope, Collection };
enum class CouchbaseExistencePlacement : std::uint8_t { None, Prefix, Suffix };
template<class Name>
struct BasicCouchbaseNamespace {
  CouchbaseNamespaceObject object;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  SourceRange nameOrigin, origin;
};
enum class CouchbaseIndexAction : std::uint8_t { Create, Build, Drop };
template<class Name>
struct BasicCouchbaseIndexRequest {
  std::variant<Name, ExprId> value;
  SourceRange origin;
};
template<class Name>
struct BasicCouchbaseIndex {
  CouchbaseIndexAction action;
  CouchbaseIndexEngine engine = CouchbaseIndexEngine::ImplicitGsi;
  CouchbaseExistencePlacement guard = CouchbaseExistencePlacement::None;
  bool primary = false, legacyDropTarget = false;
  std::optional<Name> nameSpace;
  ExprId options = 0;
  std::vector<ExprId> hashPartitionKeys;
  std::vector<BasicCouchbaseIndexRequest<Name>> build;
  std::vector<std::pair<std::size_t, SourceRange>> includeMissing;
  SourceRange origin;
};
enum class SnowflakeDynamicAction { Define, Drop, Suspend, Resume, Refresh, Rename, Set };
enum class SnowflakeDynamicRefresh { Auto, Full, Incremental, Adaptive };
enum class SnowflakeDynamicInitialize { OnCreate, OnSchedule };
struct SnowflakeDynamicLag {
  std::optional<std::uint64_t> seconds; // Empty denotes DOWNSTREAM.
  SourceRange origin;
};
template<class Name> struct BasicSnowflakeDynamicTable {
  SnowflakeDynamicAction action = SnowflakeDynamicAction::Define;
  bool transient = false, copySession = false;
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<Name> warehouse, initializationWarehouse;
  std::optional<SnowflakeDynamicRefresh> refresh;
  std::optional<SnowflakeDynamicInitialize> initialize;
  std::optional<bool> schedulerEnabled;
  std::optional<std::uint64_t> retentionDays, extensionDays;
  std::vector<std::optional<std::string>> columnComments;
  SourceRange origin;
};
struct SnowflakeDynamicTableCatalog {
  std::optional<SnowflakeDynamicLag> lag;
  std::optional<std::string> warehouse;
  bool schedulerEnabled = true, suspended = false, transient = false;
};

struct EdbTableRowIds {
  bool enabled;
  std::optional<SourceRange> origin; // Omitted for a session default in the model.
};

enum class HsqlDbTemporalOperation { Define, AddPeriod, DropPeriod, EnableVersioning, DisableVersioning };
template <class Name> struct BasicHsqlDbPeriod {
  Name start, end;
  SourceRange startOrigin, endOrigin, origin;
};
template <class Name> struct BasicHsqlDbTemporal {
  HsqlDbTemporalOperation operation = HsqlDbTemporalOperation::Define;
  std::optional<BasicHsqlDbPeriod<Name>> period;
  bool versioned = false;
  DropBehavior dropBehavior = DropBehavior::Default;
  SourceRange origin, versioningOrigin;
};
struct HsqlDbTemporalCatalog {
  bool periodKnown = false;
  std::optional<BasicHsqlDbPeriod<std::string>> period;
  std::optional<bool> versioned;
};

enum class VerticaProjectionAction { Create, Drop, Rename, Enable, Disable, SetRange, RemoveRange };
enum class VerticaProjectionKind { Standard, LiveAggregate, TopK };
enum class VerticaSegmentation { Default, Hash, Unsegmented };
template<class Name> struct BasicVerticaProjection {
  struct Column {
    Name name;
    std::optional<std::string> encoding;
    std::optional<std::uint64_t> accessRank;
    std::size_t storageGroup = 0;
    SourceRange origin;
  };
  VerticaProjectionAction action = VerticaProjectionAction::Create;
  VerticaProjectionKind kind = VerticaProjectionKind::Standard;
  VerticaSegmentation segmentation = VerticaSegmentation::Default;
  std::vector<Column> columns;
  std::optional<Name> rename;
  std::optional<std::uint64_t> offset, ksafe;
  bool ksafeWritten = false;
  ExprId lower = 0, upper = 0;
  SourceRange origin;
};

struct MySqlTableStorageOption {
  std::string name;
  TokenKind kind;
  std::string value;
};
enum class CockroachIndexPrefix { Ordinary, Inverted, Vector };
enum class CockroachStoredColumns { None, Storing, Covering, Include };
enum class CockroachVisibility { Default, Visible, NotVisible, Invisible, Fraction };
struct CockroachIndexSyntax {
  CockroachIndexPrefix prefix = CockroachIndexPrefix::Ordinary;
  CockroachStoredColumns stored = CockroachStoredColumns::None;
  CockroachVisibility visibility = CockroachVisibility::Default;
  std::string fraction;
  bool hashSharded = false;
  bool legacyBucketCount = false;
  std::optional<std::uint32_t> bucketCount;
  // Canonical SQL identifiers, never raw SQL. Keep offsets for each prefix mismatch.
  std::vector<std::string> shardColumns;
  std::vector<SourceRange> shardOrigins;
  // One owner slot per DROP name, or one for ALTER. An empty owner
  // denotes a standalone index reference instead of table@index.
  struct Target {
    std::vector<std::string> owner;
    SourceRange origin{};
  };
  std::vector<Target> targets;
  std::optional<std::string> renameTo;
  SourceRange renameOrigin{};
  SourceRange origin{}, hashOrigin{}, bucketOrigin{}, visibilityOrigin{};
};

enum class PgViewOptionKey { Barrier, Invoker, Check };
constexpr std::string_view pgViewOptionName(PgViewOptionKey key) {
  switch (key) {
  case PgViewOptionKey::Barrier: return "security_barrier";
  case PgViewOptionKey::Invoker: return "security_invoker";
  case PgViewOptionKey::Check: return "check_option";
  }
  return {};
}
enum class PgViewCheck { Local, Cascaded };
struct PgViewOptions {
  SourceRange origin{};
  std::optional<bool> securityBarrier, securityInvoker;
  std::vector<PgViewOptionKey> reset;
  std::optional<PgViewCheck> check;
};

QUESAIL_DECLARE_DIALECT_EXT(AlloyDbScannIndex, "ddl.alloydb.scann", Dialect::PostgreSQL);
QUESAIL_DECLARE_DIALECT_EXT(IgniteSecondaryIndex, "ddl.ignite.index", Dialect::Ignite3);
QUESAIL_DECLARE_DIALECT_EXT(KwDbTimeSeriesDatabase, "ddl.kwdb.ts_database", Dialect::PostgreSQL);
QUESAIL_DECLARE_DIALECT_EXT(SpannerViewSecurity, "ddl.spanner.view_security", Dialect::GoogleSql);
QUESAIL_DECLARE_DIALECT_EXT(IoTDbTtl, "ddl.iotdb.ttl", Dialect::IoTDbTable);
QUESAIL_DECLARE_DIALECT_EXT(MonetDbTableAccess, "ddl.monetdb.table_access", Dialect::MonetDb);
QUESAIL_DECLARE_DIALECT_EXT(DerbyTemporaryTable, "ddl.derby.temp_table", Dialect::Derby);
QUESAIL_DECLARE_DIALECT_EXT(MySqlLoadableFunction, "ddl.mysql.loadable_function", Dialect::MySQL);
QUESAIL_DECLARE_DIALECT_EXT(CqlKeyspaceSpec, "ddl.cql.keyspace", Dialect::Cassandra);
QUESAIL_DECLARE_DIALECT_EXT(MonetDbIndexSyntax, "ddl.monetdb.index", Dialect::MonetDb);
QUESAIL_DECLARE_DIALECT_EXT(GBase8cStorage, "ddl.gbase8c.storage", Dialect::PostgreSQL);
QUESAIL_DECLARE_DIALECT_EXT(EdbTableRowIds, "ddl.edb.table_row_ids", Dialect::PostgreSQL);
QUESAIL_DECLARE_DIALECT_EXT(HanaTableStorage, "ddl.hana.storage", Dialect::SapHana);
QUESAIL_DECLARE_DIALECT_EXT(SapAseTableLock, "ddl.sap_ase.table_lock", Dialect::SQLServer);
QUESAIL_DECLARE_DIALECT_EXT(NetezzaTableOptions, "ddl.netezza.table", Dialect::Netezza);

struct DdlParseOrigins {
  SourceRange indexedTable = {}, commentColumn = {};
  std::vector<SourceRange> includeColumns, columns, cnosDbTags;
};
template <class Name, class Qualified> struct BasicDdl {
  ColdOptional<DdlParseOrigins> parseOrigins;
  CopyableBox<DialectExtBag> dialectExts;
  template <class T> const std::decay_t<T> *ext() const noexcept { return dialectExts ? dialectExts->template get<T>() : nullptr; }
  template <class T> const std::decay_t<T> *getExt() const noexcept { return ext<T>(); }
  template <class T> std::decay_t<T> &extMut() { return dialectExts.ensure().template ensure<T>(); }
  template <class T> std::decay_t<T> &ensureExt() { return extMut<T>(); }
  template <class T> void setExt(T value) { dialectExts.ensure().template set<T>(std::move(value)); }
  template <class T, class... Args> std::decay_t<T> &emplaceExt(Args &&...args) { return dialectExts.ensure().template emplace<T>(std::forward<Args>(args)...); }
  template <class T> bool hasExt() const noexcept { return dialectExts && dialectExts->template has<T>(); }
  template <class T> bool eraseExt() noexcept { return dialectExts && dialectExts->template erase<T>(); }
  std::shared_ptr<const BasicHsqlDbTemporal<Name>> hsqlDbTemporal;
  std::shared_ptr<const BasicVerticaProjection<Name>> verticaProjection;
  std::shared_ptr<const BasicSnowflakeDynamicTable<Name>> snowflakeDynamicTable;
  std::shared_ptr<const BasicSnowflakeClone<Qualified>> snowflakeClone;
  std::shared_ptr<const Db2iObjectOptions> db2iObject = {};
  std::shared_ptr<const Db2zTableOptions> db2zTable = {};
  ColdOptional<BasicDb2BusinessPeriod<Name>> db2BusinessPeriod;
  ColdOptional<BasicCouchbaseNamespace<Name>> couchbaseNamespace;
  ColdOptional<BasicCouchbaseIndex<Name>> couchbaseIndex;
  ColdOptional<BasicCqlLayout<Name>> cqlLayout;
  ColdOptional<BasicCqlIndex<Name>> cqlIndex;
  ColdOptional<BasicFlinkLayout<Name>> flinkLayout;
  ColdOptional<BasicVastbaseLayout<Name>> vastbaseLayout;
  ColdOptional<BasicSunDbLayout<Name>> sunDbLayout;
  ColdOptional<BasicTranswarpLayout<Name, Qualified>> transwarpLayout;
  ColdOptional<BasicTranswarpSecondaryIndex<Name>> transwarpSecondaryIndex;
  ColdOptional<BasicGoldenDistribution<Name>> goldenDistribution;
  std::vector<ManticoreTableOption> manticoreTableOptions;
  ColdOptional<BasicXuguPartitionLayout<Name>> xuguPartitions;
  ColdOptional<BasicIoTDbTreeDdl<Name>> iotDbTree;
  ColdOptional<BasicGBase8sLayout<Name>> gbase8sLayout;
  ColdOptional<BasicShardLayout<Name>> sharding;
  ColdOptional<BasicDrdsLayout<Name>> drdsLayout;
  ColdOptional<SourceRange> polarDbXPartitionPrefix;
  std::shared_ptr<const BasicSingleStoreLayout<Name>> singleStoreLayout = {};
  std::shared_ptr<const std::vector<HologresProperty>> hologresProperties = {};
  ColdOptional<BasicYdbTable<Name, Qualified>> ydbTable;
  ColdOptional<BasicDrillTable<Name>> drillTable;
  std::shared_ptr<const PinotTableSyntax> pinotTable;
  ColdOptional<BasicSynapseTable<Name>> synapseTable;
  std::shared_ptr<const BasicFabricWarehouseTable<Name>> fabricWarehouseTable;
  ColdOptional<BasicFireboltTable<Name>> fireboltTable;
  ColdOptional<BasicCrateTable<Name>> crateTable;
  ColdOptional<MonetDbTableLayout> monetDbTable;
  ColdOptional<BasicMonetDbTableLink<Qualified>> monetDbLink;
  std::shared_ptr<const PolarDbXDatabaseOptions> polarDbXDatabase = {};
  std::shared_ptr<const BasicPolarDbXIndex<Name>> polarDbXIndex = {};
  ColdOptional<BasicYashanTable<Name>> yashanTable;
  ColdOptional<BasicKwDbTimeSeriesTable<Name, Qualified>> kwDbTimeSeriesTable;
  ColdOptional<BasicIgniteTable<Name>> igniteTable;
  std::shared_ptr<const BasicIgniteZone<Name>> igniteZone = {};
  std::vector<BasicColumnSpec<Name, Qualified>> tdengineTags;
  ColdOptional<BasicTdengineSubtable<Name>> tdengineSubtable;
  ColdOptional<BasicMppTableLayout<Name>> mppLayout;
  ColdOptional<BasicMppTableStorage<Name, Qualified>> mppStorage;
  ColdOptional<BasicRisingWaveWatermark<Name>> risingWaveWatermark;
  ColdOptional<BasicMaterializeView<Name>> materializeView;
  ColdOptional<BasicQuestDbTable<Name>> questDbTable;
  std::vector<Name> cnosDbTags;
  std::vector<CnosDbDatabaseOption> cnosDbDatabaseOptions = {};
  ColdOptional<TeradataCtas> teradataCtas;
  ColdOptional<SourceRange> informixNoLog;
  ColdOptional<PhoenixTableLayout> phoenixLayout;
  Qualified name, indexedTable, likeTable, indexMethod;
  SourceRange nameOrigin = {};
  std::vector<Qualified> names;
  std::vector<std::pair<Qualified, Qualified>> renames;
  std::vector<Name> columns, includeColumns;
  std::vector<BasicColumnSpec<Name, Qualified>> definitions;
  std::vector<BasicConstraint<Name, Qualified>> constraints;
  std::vector<BasicAlterAction<Name, Qualified>> actions;
  std::vector<MySqlAlterDirective> mysqlAlterDirectives;
  std::vector<StandaloneIndexElement<Qualified>> keys;
  std::vector<typename ConflictTarget<Qualified>::Option> postgresIndexStorage;
  std::shared_ptr<const CockroachIndexSyntax> cockroachIndex;
  std::shared_ptr<const BasicOracleIndex<Name>> oracleIndex = {};
  std::shared_ptr<const BasicOracleDomainIndex<Name, Qualified>> oracleDomainIndex = {};
  ColdOptional<BasicMySqlSpecialIndex<Name>> mysqlSpecialIndex;
  ColdOptional<MySqlIndexVisibility> mysqlIndexVisibility;
  ColdOptional<std::string> mysqlIndexComment;
  std::vector<BasicTableIndex<Name>> tableIndexes;
  std::vector<BasicSqlServerLocalIndex<Name>> sqlServerLocalIndexes;
  ColdOptional<SqlServerMemoryOptimization> sqlServerMemoryOptimization = {};
  std::vector<BasicTruncateTarget<Qualified>> truncateTargets;
  ColdOptional<Name> commentColumn;
  // One signature slot per DROP target, or one for a routine COMMENT target.
  // A missing signature differs from an explicit empty argument list.
  std::vector<std::optional<BasicRoutineIdentity<Name, Qualified>>> routineIdentities;
  std::string engine, characterSet, collation, tablespace, onCommit, viewCheck;
  std::shared_ptr<const BasicPgRoleReference<Name>> postgresViewOwner;
  ColdOptional<Name> postgresViewSchema;
  // The view header supplies an implicit recursive CTE. The source query
  // retains its own WITH clause and only written tokens have source ranges.
  ColdOptional<SourceRange> postgresRecursiveView;
  std::shared_ptr<const PgViewOptions> postgresViewOptions;
  std::string postgresAccessMethod;
  ColdOptional<MySqlViewOptions> mysqlViewOptions;
  std::shared_ptr<const BasicOracleView<Name>> oracleView;
  std::shared_ptr<const TimescaleContinuousAggregate> timescaleContinuousAggregate;
  std::shared_ptr<const BasicPgNamespace<Name>> postgresNamespace;
  std::shared_ptr<const BasicPgTablespaceMove<Name>> postgresTablespaceMove;
  std::shared_ptr<const std::vector<PostgresEnumLabel>> postgresEnumLabels;
  std::shared_ptr<const BasicPgTypeAlter<Name, Qualified>> postgresTypeAlter;
  std::shared_ptr<const BasicPgForeignTable<Name, Qualified>> postgresForeignTable;
  std::shared_ptr<const BasicPgInheritance<Qualified>> postgresInheritance;
  std::vector<SqlServerViewAttribute> sqlServerViewAttributes;
  std::shared_ptr<const BasicDuckDbMacro<Name, Qualified>> duckDbMacro;
  std::vector<MySqlTableStorageOption> mysqlStorageOptions;
  std::optional<std::string> tableComment;
  SourceRange tableCommentOrigin;
  std::shared_ptr<const MySqlNdbTableOptions> mysqlNdbTable;
  std::shared_ptr<const BasicMySqlNdbTableStorage<Name>> mysqlNdbStorage;
  std::shared_ptr<const BasicMySqlInnoDbTablespace<Name>> mySqlTablespace;
  ColdOptional<std::uint64_t> damengAutoIncrementStart = {};
  std::shared_ptr<const BasicDamengStorage<Name>> damengStorage;
  std::shared_ptr<const BasicTrinoDdl<Name, Qualified>> trino;
  std::shared_ptr<const BasicAthenaTable<Name>> athenaTable;
  std::shared_ptr<const BasicAthenaPartitionChange<Name>> athenaPartitionChange;
  ColdOptional<SapIqIndex> sapIqIndex;
  ColdOptional<SourceRange> auroraDsqlAsync;
  ColdOptional<SourceRange> sqlServerSelectInto;
  ColdOptional<BasicSapAseSelectInto<Name>> sapAseSelectInto;
  std::shared_ptr<const BasicYellowbrickLayout<Name>> yellowbrickLayout;
  ColdOptional<BasicOlapLayout<Name>> olap;
  std::shared_ptr<const BasicRedshiftLayout<Name>> redshiftLayout;
  ColdOptional<BasicSpannerInterleave<Qualified>> spannerInterleave, spannerIndexInterleave;
  ColdOptional<BasicSpannerTtl<Name>> spannerTtl;
  ColdOptional<BasicLakehouseLayout<Name>> lakehouseLayout;
  std::vector<YugabyteSplitPoint> yugabyteSplitPoints;
  SourceRange yugabyteSplitOrigin;
  bool yugabyteIndexHasRangePrefix() const {
    return !keys.empty() && (keys.front().yugabyteOrder == YugabyteIndexOrder::Ascending ||
                            keys.front().yugabyteOrder == YugabyteIndexOrder::Descending);
  }
  const BasicConstraint<Name, Qualified> *yugabyteTablePrimaryKey() const {
    for (const auto &constraint : constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    for (const auto &column : definitions)
      for (const auto &constraint : column.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey) return &constraint;
    return nullptr;
  }
  bool yugabyteTableHasRangePrefix() const {
    const auto *primary = yugabyteTablePrimaryKey();
    if (!primary || primary->yugabyteKeyOrder.empty()) return false;
    const auto first = primary->yugabyteKeyOrder.front().order;
    return first == YugabyteIndexOrder::Ascending || first == YugabyteIndexOrder::Descending;
  }
  std::vector<DistributionOption> distribution;
  std::vector<BasicTableGroupMember<Qualified>> oceanBaseTableGroupMembers;
  std::shared_ptr<const BasicTiDbTtl<Name>> tiDbTtl = {};
  ColdOptional<BasicTablePartition<Name>> partition;
  std::shared_ptr<const BasicOraclePartitionSpec<Name>> oraclePartition = {};
  std::shared_ptr<const BasicOraclePartitionOperation<Name, Qualified>> oraclePartitionOperation = {};
  ColdOptional<PgRefreshMaterializedViewOptions> postgresRefresh = {};
  std::shared_ptr<const BasicPgPartitionSpec<Name, Qualified>> postgresPartition = {};
  std::shared_ptr<const BasicPgPartitionLink<Qualified>> postgresPartitionLink = {};
  ColdOptional<BasicPartitionOperation<Name, Qualified>> partitionOperation;
  std::shared_ptr<const BasicVirtualTable<Name>> virtualTable;
  std::shared_ptr<const SqlServerAlterIndex> sqlServerAlterIndex;
  std::shared_ptr<const BasicSqlServerTableSwitch<Qualified>> sqlServerTableSwitch;
  ColdOptional<BasicSqlServerTablePlacement<Name>> sqlServerTablePlacement;
  SequenceOptions sequenceOptions;
  std::string postgresSequenceType;
  bool openGaussLargeSequence = false;
  std::shared_ptr<const BasicAuroraDsqlSequence<Qualified>> auroraDsqlSequence;
  ColdOptional<SourceRange> cubridSerial;
  ColdOptional<Name> cubridSerialOwner;
  ColdOptional<SqlAnywhereTemporaryTable> sqlAnywhereTemporaryTable;
  ColdOptional<KsqlSource> ksqlSource;
  ColdOptional<BasicTimesTenTable<Name>> timesTenTable;
  ColdOptional<BasicVoltTable<Name>> voltDbTable;
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> mariaDbSequenceType = {};
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> h2SequenceType = {};
  std::shared_ptr<const StarRocksIndexOptions> starRocksIndex = {};
  std::shared_ptr<const DorisIndexOptions> dorisIndex = {};
  // Packed small scalars and <=8-byte optionals to minimize trailing padding.
  std::optional<HsqlTableStorage> hsqlTableStorage;
  std::optional<RisingWaveEmit> risingWaveEmit;
  std::optional<DamengIndexKind> damengIndexKind;
  std::optional<std::uint32_t> tabletCount;
  ObjectKind object = ObjectKind::Table;
  PgAlterTableScope postgresAlterScope = PgAlterTableScope::Implicit;
  TableIndexMethod mysqlIndexMethod = TableIndexMethod::Default;
  DropBehavior dropBehavior = DropBehavior::Default;
  IndexScope indexScope = IndexScope::Unspecified;
  ExprId predicate = 0, commentValue = 0;
  std::optional<bool> teradataMultiset, postgresIndexNullsDistinct, restartIdentity, reuseStorage, sapIqRlvStore;
  bool globalIndex = false, tdengineSuperTable = false, risingWaveAppendOnly = false;
  bool postgresIndexConcurrently = false, postgresIndexOnly = false, postgresIndexDescendants = false;
  bool ifExists = false, ifNotExists = false, orReplace = false, temporary = false, globalTemporary = false, unlogged = false, unique = false, withNoData = false;
  bool purge = false, truncateOnly = false, truncateDescendants = false, sqlServerCreateOrAlter = false, yugabyteIndexNonconcurrently = false;
};
using ModelDdl = BasicDdl<std::string, std::vector<std::string>>;

} // namespace quesail::sql::compiler
