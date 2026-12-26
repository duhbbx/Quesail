// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_ddl_pg_oracle.hpp"

namespace quesail::sql::compiler {

template<class Name> struct OracleTablePartitionDescriptor : OraclePartitionDescriptor<Name> {
  std::optional<OraclePartitionQuantity<Name>> subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitions;
};
template<class Name> struct OraclePartitionKey {
  OraclePartitionMethod method = OraclePartitionMethod::Range;
  std::vector<Name> columns;
  SourceRange origin;
};
template<class Name> struct BasicOraclePartitionSpec {
  OraclePartitionKey<Name> key;
  std::optional<OraclePartitionKey<Name>> subpartitionKey;
  ExprId interval = 0;
  bool automaticList = false, subpartitionQuantityIsTemplate = false;
  std::vector<Name> tablespaces;
  std::optional<OraclePartitionQuantity<Name>> quantity, subpartitionQuantity;
  std::vector<OraclePartitionDescriptor<Name>> subpartitionTemplate;
  std::vector<OracleTablePartitionDescriptor<Name>> partitions;
  std::optional<bool> rowMovement;
  SourceRange origin;
};
enum class OraclePartitionOperationKind { Add, Drop, Truncate, Exchange, Rename, Move, Split, Merge, Coalesce };
std::string_view oraclePartitionOperationName(OraclePartitionOperationKind);
enum class OraclePartitionStorage { Default, Drop, DropAll, Reuse };
enum class OraclePartitionIndexes { Default, All, Global };
enum class OraclePartitionSplitKind { At, List, Into };
template<class Name> struct OraclePartitionTarget {
  std::optional<Name> name;
  std::vector<OraclePartitionBound> keyValues;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicOraclePartitionOperation {
  OraclePartitionOperationKind kind = OraclePartitionOperationKind::Drop;
  OraclePartitionStorage storage = OraclePartitionStorage::Default;
  OraclePartitionIndexes indexes = OraclePartitionIndexes::Default;
  OraclePartitionSplitKind splitKind = OraclePartitionSplitKind::At;
  std::optional<OraclePartitionMethod> addMethod;
  std::optional<Name> renamed, tablespace;
  std::optional<bool> includeIndexes, validate;
  std::optional<std::uint32_t> parallel;
  Qualified exchangeTable;
  std::vector<OraclePartitionTarget<Name>> targets;
  std::vector<OraclePartitionDescriptor<Name>> definitions;
  std::vector<std::vector<OraclePartitionBound>> splitValues;
  bool subpartition = false, plural = false, mergeThrough = false, splitGroupedValues = false;
  bool cascade = false, online = false;
  SourceRange origin;
};
struct PgRefreshMaterializedViewOptions {
  bool concurrently = false;
  std::optional<bool> withData;
  SourceRange origin;
};
template<class Qualified> struct BasicPgInheritance {
  struct Parent {
    Qualified name;
    SourceRange origin;
  };
  std::vector<Parent> parents;
  SourceRange origin;
};
enum class PgPartitionStrategy { Range, List, Hash, Unpartitioned };
std::string_view pgPartitionStrategyName(PgPartitionStrategy);
template <class Name, class Qualified> struct BasicPgPartitionSpec {
  struct Key {
    std::optional<Name> column;
    ExprId expression = 0;
    Qualified collation, operatorClass;
    SourceRange origin;
  };
  PgPartitionStrategy strategy = PgPartitionStrategy::Range;
  std::vector<Key> keys;
  SourceRange origin;
};
enum class PgPartitionLinkAction { CreateChild, Attach, Detach, DetachConcurrently, FinalizeDetach };
enum class PgPartitionBoundKind { Default, List, Range, Hash };
enum class PgPartitionDatumKind { Expression, Minimum, Maximum };
struct PgPartitionDatum {
  PgPartitionDatumKind kind = PgPartitionDatumKind::Expression;
  ExprId expression = 0;
  SourceRange origin;
};
struct PgPartitionBounds {
  PgPartitionBoundKind kind = PgPartitionBoundKind::Default;
  std::vector<PgPartitionDatum> lower, upper;
  std::uint32_t modulus = 0, remainder = 0;
  SourceRange origin;
};
template<class Qualified> struct BasicPgPartitionLink {
  PgPartitionLinkAction action = PgPartitionLinkAction::CreateChild;
  Qualified relation;
  SourceRange relationOrigin;
  std::optional<PgPartitionBounds> bounds;
  std::optional<SourceRange> polarSkipConstraintValidation;
};
template<class Name, class Qualified> struct BasicDuckDbMacro {
  struct Parameter {
    Name name;
    SourceRange origin;
    std::optional<BasicTypeSpec<std::vector<std::string>>> type;
    ExprId defaultValue = 0;
  };
  std::vector<Parameter> parameters;
  bool table = false;
  bool functionKeyword = false;
};
struct PostgresEnumLabel {
  std::string value;
  SourceRange origin;
};
enum class PgTypeAttributeAction { Add, Drop, Retype, Rename };
template<class Name, class Qualified> struct BasicPgTypeAttributeAlter {
  PgTypeAttributeAction action;
  Name attribute;
  std::optional<Name> newName;
  std::optional<BasicTypeSpec<std::vector<std::string>>> type;
  Qualified collation;
  DropBehavior behavior = DropBehavior::Default;
  bool ifExists = false;
  SourceRange origin, attributeOrigin;
};
enum class PgEnumValueAction { Append, InsertBefore, InsertAfter, Rename };
struct PgEnumAlter {
  PgEnumValueAction action;
  PostgresEnumLabel label; // New label.
  std::optional<PostgresEnumLabel> existing;
  bool ifNotExists = false;
};
template<class Name> struct PgTypeRename { Name newName; };
template<class Name> struct PgTypeSetSchema { Name schema; };
template<class Name, class Qualified>
using BasicPgTypeAlter = std::variant<PgTypeRename<Name>, PgTypeSetSchema<Name>,
    BasicPgRoleReference<Name>, std::vector<BasicPgTypeAttributeAlter<Name, Qualified>>, PgEnumAlter>;
enum class TrinoPrincipalKind { Unspecified, User, Role };
enum class TrinoViewSecurity { Definer, Invoker };
enum class TrinoStaleViewAction { Inline, Fail };
template<class Name> struct BasicTrinoProperty {
  Name name;
  ExprId value = 0; // DEFAULT when no expression is written.
  SourceRange origin;
};
template<class Name> struct BasicAthenaUnload {
  std::string destination;
  SourceRange destinationOrigin, origin;
  std::vector<BasicTrinoProperty<Name>> properties;
};
struct AthenaTextProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
enum class AthenaRowFormat { Default, Delimited, Serde };
enum class AthenaTransformKind { Identity, Year, Month, Day, Hour, Bucket, Truncate };
template<class Name> struct BasicAthenaTable {
  struct Partition {
    Name column;
    AthenaTransformKind transform = AthenaTransformKind::Identity;
    std::optional<std::uint32_t> width;
    SourceRange origin;
  };
  bool external = false;
  std::size_t dataColumns = 0;
  std::vector<Partition> partitions;
  std::vector<Name> bucketColumns;
  std::optional<std::uint32_t> bucketCount;
  AthenaRowFormat rowFormat = AthenaRowFormat::Default;
  std::optional<std::string> serde, storageFormat, inputFormat, outputFormat, location;
  std::vector<AthenaTextProperty> delimiters, serdeProperties, tableProperties;
  SourceRange origin, locationOrigin;
};
enum class AthenaPartitionAction { Add, Drop, Repair };
template<class Name> struct BasicAthenaPartitionChange {
  struct Key {
    Name column;
    ExprId value = 0;
    SourceRange origin;
  };
  struct Partition {
    std::vector<Key> keys;
    std::optional<std::string> location;
    SourceRange origin, locationOrigin;
  };
  AthenaPartitionAction action = AthenaPartitionAction::Add;
  bool guarded = false;
  std::vector<Partition> partitions;
  SourceRange origin;
};
struct AthenaCatalogLayout {
  bool iceberg = false;
  std::vector<std::string> partitionColumns;
};
template<class Qualified> struct BasicTrinoTableLike {
  Qualified table;
  std::size_t beforeColumn = 0;
  std::optional<bool> including;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicTrinoDdl {
  struct Principal {
    TrinoPrincipalKind kind = TrinoPrincipalKind::Unspecified;
    Name name;
  };
  std::optional<Principal> authorization;
  std::optional<TrinoViewSecurity> viewSecurity;
  ExprId gracePeriod = 0;
  std::optional<TrinoStaleViewAction> whenStale;
  std::optional<bool> withData;
  std::vector<BasicTrinoProperty<Name>> properties;
  std::vector<std::pair<std::size_t, std::vector<BasicTrinoProperty<Name>>>> columnProperties;
  std::vector<BasicTrinoTableLike<Qualified>> likes;
};
template <class Qualified> struct BasicTableGroupMember {
  Qualified table;
  SourceRange origin;
};
template <class Name> struct BasicSqlServerLocalIndex {
  struct Column {
    Name name;
    std::optional<bool> descending;
    SourceRange origin;
  };
  Name name;
  PrimaryKeyClustering clustering = PrimaryKeyClustering::Unspecified;
  bool unique = false, explicitKeys = true;
  std::optional<std::size_t> inlineColumn; // Ordinal in the owning table definition.
  std::vector<Column> keys, included;
  std::optional<SqlServerHashBuckets> hashBuckets = {};
  SourceRange origin, nameOrigin;
};
struct SqlServerMemoryOptimization {
  bool enabled = false;
  SourceRange origin;
};
struct TimescaleContinuousAggregate {
  std::optional<bool> materializedOnly;
  std::optional<bool> createGroupIndexes;
  SourceRange origin;
};
enum class RedshiftDistribution { Auto, Even, Key, All };
enum class RedshiftSortStyle { Auto, Compound, Interleaved };
template <class Name> struct BasicRedshiftLayout {
  std::optional<RedshiftDistribution> distribution;
  std::optional<RedshiftSortStyle> sortStyle;
  std::optional<Name> distributionKey;
  std::vector<Name> sortKeys;
  std::optional<bool> backup;
  bool automaticEncoding = false;
  SourceRange origin;
};
template <class Qualified> struct BasicSpannerInterleave {
  Qualified parent;
  bool enforceParent = false;
  std::optional<ReferenceAction> onDelete;
  SourceRange origin;
};
enum class SpannerTtlAction { Create, Add, Alter, Drop };
enum class SpannerStreamAction { Create, Drop, SetTracking, DropTracking, SetOptions, ResetOptions };
enum class SpannerStreamTracking { None, All, Tables };
enum class SpannerStreamOptionKind {
  RetentionPeriod, ValueCaptureType, ExcludeTtlDeletes, ExcludeInsert, ExcludeUpdate, ExcludeDelete, AllowTxnExclusion
};
enum class SpannerStreamCapture { OldAndNewValues, NewRow, NewValues, NewRowAndOldValues };
struct SpannerStreamDuration {
  std::string spelling;
  std::uint32_t seconds = 0;
};
struct SpannerStreamOption {
  SpannerStreamOptionKind kind = SpannerStreamOptionKind::RetentionPeriod;
  std::variant<std::monostate, SpannerStreamDuration, SpannerStreamCapture, bool> value;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicSpannerStream {
  struct Target {
    Qualified table;
    std::optional<std::vector<Name>> columns;
    SourceRange origin;
  };
  SpannerStreamAction action = SpannerStreamAction::Create;
  SpannerStreamTracking tracking = SpannerStreamTracking::None;
  Qualified name;
  std::vector<Target> targets;
  std::vector<SpannerStreamOption> options;
  bool guarded = false;
  SourceRange origin;
};
using SpannerStreamSyntax = BasicSpannerStream<NamePart, QualifiedName>;
using ModelSpannerStream = BasicSpannerStream<std::string, std::vector<std::string>>;
struct SpannerViewReference {
  std::string database, schema, relation;
  std::vector<std::string> columns, projectedColumns;
  SourceRange origin;
};
enum class SpannerViewSecurityMode { Invoker, Definer };
struct SpannerViewSecurity {
  SpannerViewSecurityMode mode = SpannerViewSecurityMode::Invoker;
  bool explicitClause = false;
  std::optional<bool> postgresInvokerOption;
  SourceRange origin;
};
template<class Name> struct BasicSpannerTtl {
  SpannerTtlAction action = SpannerTtlAction::Create;
  std::optional<Name> column;
  std::string interval;
  std::optional<std::int64_t> days;
  SourceRange origin, columnOrigin, intervalOrigin;
};
enum class LakehouseTransform { Identity, Year, Month, Day, Hour, Bucket, Truncate };
enum class LakehouseClustering { Linear, Hilbert };
template <class Name> struct BasicLakehousePartition {
  Name column;
  LakehouseTransform transform = LakehouseTransform::Identity;
  std::optional<std::uint32_t> size;
  SourceRange origin;
};
template <class Name> struct BasicLakehouseLayout {
  std::vector<BasicLakehousePartition<Name>> partitions;
  std::vector<Name> localSort;
  std::vector<ExprId> clustering, partitionExpressions;
  std::optional<LakehouseClustering> clusteringMethod;
  std::string fileFormat;
  std::optional<std::string> location;
  SourceRange origin;
};
enum class HanaTableStore { Row, Column };
enum class HanaLoadUnit { Default, Column, Page };
struct HanaTableStorage {
  std::optional<HanaTableStore> store;
  std::optional<HanaLoadUnit> loadUnit;
};
struct PhoenixTableLayout {
  std::optional<std::uint64_t> saltBuckets;
  std::optional<bool> immutableRows;
  std::vector<ExprId> splitPoints;
  SourceRange origin;
};
enum class QuestDbPartition { None, Hour, Day, Week, Month, Year };
template <class Name> struct BasicQuestDbTable {
  std::optional<Name> timestamp;
  std::optional<QuestDbPartition> partition;
  SourceRange partitionRange;
  SourceRange timestampOrigin = {};
};
enum class TeradataPrimaryIndex { None, NonUnique, Unique };
enum class MppPlacement { Hash, Random, Replicated, Modulo };
template<class Name> struct BasicYellowbrickLayout {
  struct Partition {
    Name column;
    std::optional<std::uint64_t> buckets;
    ExprId start = 0, end = 0, step = 0;
    bool outside = false, nulls = false;
    SourceRange origin;
  };
  std::optional<MppPlacement> placement;
  std::optional<Name> distributionColumn;
  std::vector<Name> orderColumns;
  bool clustered = false;
  std::optional<bool> withData;
  std::vector<Partition> partitions;
  SourceRange distributionOrigin, orderOrigin, partitionOrigin;
};
enum class RisingWaveEmit { OnUpdate, OnWindowClose };
template <class Name> struct BasicRisingWaveWatermark {
  Name column;
  ExprId expression = 0;
  bool withTtl = false;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicMaterializeView {
  std::optional<Name> cluster;
  struct Column {
    Name name;
    SourceRange origin;
  };
  std::vector<Column> assertNotNull, partitionBy;
};
template <class Name, class Qualified> struct BasicMppTableStorage {
  struct ColumnEncoding { Name column; MppColumnEncoding encoding; };
  Qualified accessMethod;
  std::optional<MppStorageOrientation> orientation;
  std::optional<bool> appendOptimized, checksum;
  std::optional<MppColumnEncoding> encoding;
  std::vector<ColumnEncoding> columnEncodings;
  std::vector<typename ConflictTarget<Qualified>::Option> relOptions;
  SourceRange origin;
};
enum class TeradataCtasStatistics { Default, Omit, Copy, EmptyHistograms };
struct TeradataCtas {
  bool tableSource = false;
  TeradataCtasStatistics statistics = TeradataCtasStatistics::Default;
  SourceRange origin, sourceOrigin, dataOrigin, statisticsOrigin;
};
template <class Name> struct BasicMppTableLayout {
  std::vector<Name> distributionColumns, partitionColumns, sortColumns;
  ExprId segmentation = 0;
  bool replicated = false;
  std::optional<TeradataPrimaryIndex> primaryIndex;
  std::optional<MppPlacement> placement;
  std::optional<Name> targetGroup;
  std::vector<Name> targetNodes;
  std::vector<std::vector<Name>> distributionOperatorClasses;
  std::optional<Name> primaryIndexName;
  SourceRange origin;
  std::vector<SourceRange> distributionOrigins = {}, partitionOrigins = {}, sortOrigins = {};
};
template <class Name> struct BasicTdengineSubtable {
  std::vector<Name> columns;
  std::vector<ExprId> values;
  SourceRange origin;
};
enum class IoTDbTtlKind { Default, Milliseconds };
struct IoTDbTtl {
  IoTDbTtlKind kind = IoTDbTtlKind::Default;
  std::uint64_t milliseconds = 0;
  SourceRange origin;
};
struct IgniteCacheOption {
  std::string name, value;
  SourceRange origin;
};
template <class Name> struct BasicIgniteTable {
  std::vector<IgniteCacheOption> cacheOptions;
  std::vector<Name> colocation;
  std::vector<SourceRange> colocationOrigins;
  std::optional<Name> zone;
  std::optional<std::string> storageProfile;
};
enum class IgniteSecondaryIndexKind { Sorted, Hash, Spatial };
struct IgniteSecondaryIndex {
  IgniteSecondaryIndexKind kind = IgniteSecondaryIndexKind::Sorted;
  std::optional<std::uint32_t> inlineSize, parallel;
  SourceRange origin;
};
enum class IgniteZoneParameter { Partitions, Replicas, NodesFilter, ScaleUp, ScaleDown, Consistency, Quorum };
enum class IgniteZoneKeywordValue { All, Off };
const char *igniteZoneParameterName(IgniteZoneParameter);
struct IgniteZoneOption {
  IgniteZoneParameter kind;
  std::variant<std::int64_t, std::string, IgniteZoneKeywordValue> value;
  SourceRange origin;
};
struct IgniteStorageProfile {
  std::string name;
  SourceRange origin;
};
template <class Name> struct BasicIgniteZone {
  std::vector<IgniteZoneOption> options;
  std::vector<IgniteStorageProfile> storageProfiles;
  std::optional<Name> renameTo;
  bool makeDefault = false, legacySyntax = false;
  SourceRange origin;
};
enum class HsqlTableStorage { Memory, Cached, Text };
struct DerbyTemporaryTable {
  // Both clauses delete rows by default. The optional commit value records an explicit clause.
  std::optional<bool> preserveRowsOnCommit;
  bool explicitRollback = false;
  SourceRange origin;
};
enum class YashanTableOrganization { Heap, Tac, Lsc };
enum class YashanMaintenance { Transform, Compact, BuildAc, Mcol };
struct YashanMaintenanceOption {
  YashanMaintenance action;
  bool enable;
  SourceRange origin;
};
template <class Name> struct BasicYashanTable {
  std::optional<YashanTableOrganization> organization;
  SourceRange organizationOrigin;
  std::vector<Name> sortColumns;
  std::vector<SourceRange> sortColumnOrigins;
  std::optional<bool> sortDescending, sortNullsFirst;
  bool sortScol = false;
  SourceRange sortOrigin;
  std::vector<YashanMaintenanceOption> maintenance;
};
enum class KwDbRetentionUnit { Second, Minute, Hour, Day, Week, Month, Year };
struct KwDbRetention {
  std::uint64_t amount;
  KwDbRetentionUnit unit;
  SourceRange origin;
};
struct KwDbTimeSeriesDatabase {
  std::optional<KwDbRetention> retention, partitionInterval;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicKwDbTimeSeriesTable {
  std::vector<BasicColumnSpec<Name, Qualified>> tags;
  std::vector<Name> primaryTags;
  std::vector<SourceRange> primaryTagOrigins;
  std::optional<KwDbRetention> retention;
  std::optional<std::uint64_t> hashSize;
  SourceRange origin;
};
enum class ShardPlacement { Default, Hash, Broadcast, Single, Shard };
template <class Name> struct BasicShardLayout {
  ShardPlacement placement = ShardPlacement::Default;
  std::optional<Name> key, group;
  SourceRange origin, keyOrigin;
};
template <class Name> struct BasicDrdsPartitionRule {
  std::string algorithm;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::optional<std::uint64_t> argument;
  SourceRange origin;
};
template <class Name> struct BasicDrdsLayout {
  std::optional<BasicDrdsPartitionRule<Name>> database, table;
  std::optional<std::uint64_t> tablePartitions;
  std::optional<std::string> locality;
};
template <class Name> struct BasicSingleStoreKey {
  std::optional<Name> name;
  std::vector<Name> columns;
  std::vector<SourceRange> columnOrigins;
  std::vector<std::optional<bool>> descending;
  std::optional<TableIndexMethod> method;
  bool metadataOnly = false;
  SourceRange origin;
};
enum class SingleStoreTableOptionKind { Cardinality, Histogram, Sampling, SqlMode };
struct SingleStoreTableOption {
  SingleStoreTableOptionKind kind;
  std::string value;
  SourceRange origin;
};
template <class Name> struct BasicSingleStoreLayout {
  bool rowstore = false, reference = false;
  SourceRange prefix;
  std::optional<BasicSingleStoreKey<Name>> shard, sort;
  std::optional<Name> columnGroupName;
  std::optional<SourceRange> columnGroup;
  std::vector<SingleStoreTableOption> options;
};
enum class DrillCommandKind { Use, ShowFiles, ShowTables, ShowSchemas, Quoting };
template <class Qualified> struct BasicDrillCommand {
  DrillCommandKind kind = DrillCommandKind::Use;
  Qualified workspace;
  std::optional<std::string> pattern;
  SourceRange origin;
  std::optional<DrillQuotingChange> quoting;
};
enum class FireboltTableKind { Fact, Dimension };
enum class FireboltPrimaryIndexAction { None, Define, Replace, Drop };
struct FireboltTableOption {
  std::string name;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Name> struct BasicFireboltTable {
  FireboltTableKind kind = FireboltTableKind::Fact;
  std::optional<SourceRange> kindOrigin;
  FireboltPrimaryIndexAction primaryIndexAction = FireboltPrimaryIndexAction::None;
  bool clone = false;
  std::vector<Name> primaryIndex;
  std::vector<SourceRange> primaryOrigins;
  std::vector<ExprId> partitions;
  std::vector<FireboltTableOption> options;
  std::optional<SourceRange> primaryOrigin, partitionOrigin, optionsOrigin;
};
enum class SynapseDistribution { Default, RoundRobin, Hash, Replicate };
enum class SynapseStorage { Default, Heap, ClusteredIndex, Columnstore };
template <class Name> struct BasicSynapseIndexKey {
  Name column;
  std::optional<bool> descending;
  SourceRange origin;
};
template <class Name> struct BasicSynapsePartition {
  Name column;
  bool right = false;
  std::vector<ExprId> boundaries;
  SourceRange columnOrigin, origin;
};
template <class Name> struct BasicSynapseTable {
  SynapseDistribution distribution = SynapseDistribution::Default;
  SynapseStorage storage = SynapseStorage::Default;
  std::vector<Name> distributionKeys;
  std::vector<SourceRange> distributionOrigins;
  std::vector<BasicSynapseIndexKey<Name>> indexKeys;
  std::optional<BasicSynapsePartition<Name>> partition;
  std::optional<std::uint32_t> maxDop;
  std::optional<SourceRange> maxDopOrigin;
  SourceRange origin;
};
enum class FabricWarehouseTableStorage { Warehouse, LocalTemporary, DistributedTemporary };
template<class Name> struct BasicFabricWarehouseTable {
  FabricWarehouseTableStorage storage = FabricWarehouseTableStorage::Warehouse;
  std::vector<Name> clusteringColumns;
  std::vector<SourceRange> clusteringOrigins;
  SourceRange options;
  std::optional<SourceRange> selectInto;
};
enum class SqlServerBulkSource { ServerPath, StorageUri, ExternalDataSource };
enum class SqlServerBulkFormat { Text, Csv, Parquet };
enum class SqlServerBulkOptionKind {
  DataSource, CodePage, DataFileType, RowTerminator, FieldTerminator, Format, FieldQuote,
  FirstRow, LastRow, FormatFile, FormatFileDataSource, MaxErrors, ErrorFile, ErrorFileDataSource,
  KeepIdentity, KeepNulls, FireTriggers, CheckConstraints, TableLock, Order, RowsPerBatch,
  KilobytesPerBatch, BatchSize
};
const char *sqlServerBulkOptionName(SqlServerBulkOptionKind);

template<class Name> struct BasicSqlServerBulkOrder {
  Name column;
  bool descending = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkOption {
  SqlServerBulkOptionKind kind;
  std::variant<bool, std::uint64_t, std::string, SqlServerBulkFormat, SourceRange,
               std::vector<BasicSqlServerBulkOrder<Name>>> value;
  bool ignored = false;
  SourceRange origin;
};
template<class Name> struct BasicSqlServerBulkInsert {
  SqlServerBulkSource sourceKind = SqlServerBulkSource::ServerPath;
  SqlServerBulkFormat format = SqlServerBulkFormat::Text;
  SourceRange sourceLocation;
  std::vector<BasicSqlServerBulkOption<Name>> options;
};

enum class FabricCopyFormat { Csv, JsonLines, Parquet };
enum class FabricCopySourceKind { AzureBlob, AzureDataLake, OneLake };
enum class FabricCopyAuthentication { SharedAccessSignature, StorageAccountKey, WorkspaceIdentity };
enum class FabricCopyOptionKind {
  FileType, Credential, ErrorFile, ErrorFileCredential, MaxErrors, Compression,
  FieldQuote, FieldTerminator, RowTerminator, FirstRow, DateFormat, Encoding,
  ParserVersion, MatchColumnCount, IdentityInsert
};
struct FabricCopySource {
  FabricCopySourceKind kind;
  SourceRange origin; // Locations can contain credentials, so the model retains only their ranges.
};
struct FabricCopyOption {
  FabricCopyOptionKind kind;
  std::variant<FabricCopyFormat, FabricCopyAuthentication, std::uint64_t, std::string, bool, SourceRange> value;
  SourceRange origin;
};
const char *fabricCopyOptionName(FabricCopyOptionKind);

template <class Name> struct BasicFabricCopyMapping {
  Name target;
  ExprId defaultValue = 0;
  std::variant<std::monostate, std::uint64_t, std::string> sourceField;
  SourceRange origin;
};
template <class Name> struct BasicFabricCopy {
  FabricCopyFormat format = FabricCopyFormat::Csv;
  std::vector<FabricCopySource> sources;
  std::vector<BasicFabricCopyMapping<Name>> columns;
  std::vector<FabricCopyOption> options;
};

struct FabricWarehouseSnapshot {
  std::string utcTimestamp;
  SourceRange origin, timestampOrigin;
};
struct FabricWarehouseOrderAll {
  std::optional<bool> descending;
  SourceRange origin;
};
struct FabricWarehouseKey {
  ConstraintKind kind;
  std::string name;
  std::vector<std::string> columns, referencedTable, referencedColumns;
};
struct FabricWarehouseTableCatalog {
  BasicFabricWarehouseTable<std::string> layout;
  std::optional<std::string> identity;
  std::vector<FabricWarehouseKey> advisoryKeys;
  bool keysComplete = false;
};
struct SynapseCompatibility {
  std::uint16_t level = 0; // AUTO is stored as zero in the server catalog.
  SourceRange origin;
};
struct PinotTableProperty {
  std::string key, value;
  SourceRange origin, valueOrigin;
};
struct PinotTableSyntax {
  std::optional<PinotTableType> type;
  bool externalOptions = false;
  std::vector<PinotTableProperty> properties;
};
template <class Name> struct BasicDrillTable {
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
};
template <class Qualified> struct BasicYdbDeclaration {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  bool optional = false;
  SourceRange origin, nameOrigin;
};
enum class YdbStorage { Row, Column };
enum class YdbTtlUnit { Seconds, Milliseconds, Microseconds, Nanoseconds };
struct YdbTableSetting {
  std::string name, value;
  std::optional<std::uint64_t> integer;
  std::optional<bool> enabled;
  bool reset = false;
  ExprId expression = 0;
  SourceRange origin;
};
template <class Qualified> struct BasicYdbTtlTier {
  std::string duration;
  std::optional<std::uint64_t> microseconds;
  Qualified externalSource;
  SourceRange origin;
};
template <class Name, class Qualified> struct BasicYdbTtl {
  Name column;
  std::vector<BasicYdbTtlTier<Qualified>> tiers;
  std::optional<YdbTtlUnit> unit;
  SourceRange origin, columnOrigin;
};
template <class Name, class Qualified> struct BasicYdbTable {
  std::optional<YdbStorage> storage;
  std::vector<Name> partitions;
  std::vector<SourceRange> partitionOrigins;
  std::vector<YdbTableSetting> settings;
  std::optional<SourceRange> settingsOrigin;
  std::optional<BasicYdbTtl<Name, Qualified>> ttl;
  bool resetTtl = false;
};
template <class Name> struct BasicCrateColumnPath {
  Name column;
  std::vector<std::string> fields;
  SourceRange origin;
};

} // namespace quesail::sql::compiler
