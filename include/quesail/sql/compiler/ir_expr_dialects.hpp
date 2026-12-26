// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
// Dialect-specific IR value types shared by ModelProgram without legacy Parser AST structs.
namespace quesail::sql::compiler {

struct RowNumberRange {
  ExprId first = 0, last = 0;
  SourceRange origin;
};
enum class RowLimitUnit { Rows, Percent };
struct RowLimit {
  ExprId count = 0, offset = 0;
  LimitSyntax syntax = LimitSyntax::None;
  bool withTies = false;
  RowLimitUnit unit = RowLimitUnit::Rows;
  std::optional<RowNumberRange> rowNumberRange;
};
enum class RowLockStrength { Update, Share, NoKeyUpdate, KeyShare };
std::string_view rowLockStrengthName(RowLockStrength);
enum class RowLockWait { Wait, NoWait, SkipLocked, Forever };
std::string_view rowLockWaitName(RowLockWait);
enum class RowLockWaitUnit { Seconds, Milliseconds, Microseconds };
std::string_view rowLockWaitUnitName(RowLockWaitUnit);
struct RowLockDuration {
  std::string interval;
  RowLockWaitUnit unit;
};
template<class Name> struct BasicRowLock {
  RowLockStrength strength = RowLockStrength::Update;
  RowLockWait wait = RowLockWait::Wait;
  std::vector<Name> targets;
  bool legacyShare = false;
  SourceRange origin;
  std::optional<std::string> waitSeconds = {}; // Native numeric spelling, including fractional waits.
  std::optional<RowLockDuration> explicitWait = {};
  bool checkAtCommit = false;
};
using RowLockSyntax = BasicRowLock<QualifiedName>;
using ModelRowLock = BasicRowLock<std::vector<std::string>>;
enum class Db2Isolation { UncommittedRead, CursorStability, ReadStability, RepeatableRead };
enum class Db2KeepLocks { Share, Update, Exclusive };
enum class DerbyCursorMode { ReadOnly, FetchOnly, Update };
template<class Name> struct BasicDerbyCursorClause {
  std::optional<DerbyCursorMode> mode;
  std::optional<Db2Isolation> isolation;
  std::vector<Name> columns;
  SourceRange origin;
};
struct Db2IsolationSetting {
  std::optional<Db2Isolation> level;
  SourceRange origin;
};
struct Db2BusinessPortion {
  ExprId from = 0, to = 0;
  SourceRange origin;
};
template<class Name> struct BasicDb2BusinessPeriod {
  Name start, end;
  SourceRange origin;
  SourceRange startOrigin = {}, endOrigin = {};
};
struct Db2LockTimeoutSetting {
  std::optional<int> seconds; // -1 waits indefinitely, 0 returns immediately.
  std::string hostVariable; // An empty value with no seconds uses the database default.
  SourceRange origin;
};

enum class FirebirdDecFloatRounding { Ceiling, Up, HalfUp, HalfEven, HalfDown, Down, Floor, Reround };
struct FirebirdDecFloatTraps {
  std::uint8_t mask = 0;
};
struct FirebirdSessionReset {};
struct FirebirdTimeZoneSetting {
  std::optional<std::string> zone; // LOCAL restores the attachment's original zone.
  SourceRange origin;
  std::shared_ptr<const FirebirdLiteralCharset> charset;
  bool binary = false;
};
struct FirebirdSessionSyntax {
  std::variant<FirebirdSessionReset, FirebirdDecFloatRounding, FirebirdDecFloatTraps, FirebirdTimeZoneSetting> action;
  SourceRange origin;
};
struct FirebirdDecFloatContext {
  std::optional<FirebirdDecFloatRounding> rounding;
  std::optional<FirebirdDecFloatTraps> traps;
};

struct SapAseIsolation {
  std::uint8_t level = 0;
  bool numeric = false;
  SourceRange origin;
};
enum class SapAseLockScheme { AllPages, DataPages, DataRows };
struct SapAseTableLock {
  SapAseLockScheme scheme;
  SourceRange origin;
};
enum class SapAseDmlLogging { Full, Minimal };
template<class Name> struct BasicSapAseSelectInto {
  std::optional<Name> segment;
  std::optional<SapAseDmlLogging> logging;
  SourceRange origin;
};

struct Db2ReadOptions {
  SourceRange origin;
  std::optional<Db2Isolation> isolation;
  std::optional<Db2KeepLocks> keepLocks;
  std::optional<std::uint32_t> optimizeForRows;
  bool readOnly = false;
};
std::string_view db2IsolationName(Db2Isolation);
std::string_view db2KeepLocksName(Db2KeepLocks);

enum class SqlServerOutputMode { Browse, JsonAuto, JsonPath, XmlRaw, XmlAuto, XmlExplicit, XmlPath };
enum class XmlElementPolicy { None, Default, Absent, XsiNil };
constexpr bool isSqlServerJsonOutput(SqlServerOutputMode mode) {
  return mode == SqlServerOutputMode::JsonAuto || mode == SqlServerOutputMode::JsonPath;
}
std::string_view sqlServerOutputName(SqlServerOutputMode);
enum class ExasolPreferenceKind { Predicate, High, Low, Group, Inverse, Plus, PriorTo };
enum class TeradataSampleAmountKind { Count, Fraction };
struct TeradataSample {
  struct Amount {
    std::string spelling;
    SourceRange origin;
  };
  struct Group {
    ExprId predicate = 0; // Zero identifies an unconditional sample or the ELSE stratum.
    TeradataSampleAmountKind kind = TeradataSampleAmountKind::Count;
    std::vector<Amount> amounts;
    SourceRange origin;
  };
  bool withReplacement = false, randomizedAllocation = false, stratified = false;
  std::vector<Group> groups;
  SourceRange origin;
};

struct ExasolSkyline {
  struct Term {
    ExasolPreferenceKind kind;
    ExprId expression = 0;
    // One-based indices into terms. Children precede the parent.
    std::size_t left = 0, right = 0;
    SourceRange origin;
  };
  std::vector<Term> terms;
  std::vector<ExprId> partitionBy;
  std::size_t root = 0;
  SourceRange origin;
};
struct OracleHierarchy {
  ExprId startWith = 0, connectBy = 0;
  bool noCycle = false;
  SourceRange startWithRange, connectByRange, orderSiblingsRange;
};
struct SqlServerOutput {
  SqlServerOutputMode mode = SqlServerOutputMode::Browse;
  ExprId rowName = 0, rootName = 0, schemaNamespace = 0;
  bool root = false, includeNullValues = false, withoutArrayWrapper = false;
  bool typedXml = false, binaryBase64 = false, xmlData = false, xmlSchema = false;
  XmlElementPolicy elements = XmlElementPolicy::None;
  SourceRange origin;
};
enum class SelectIntoMode { FirstRowOrNull, ExactlyOne, SingleRowOrUnchanged };
struct SelectIntoAssignment {
  SourceRange origin;
  std::vector<std::uint32_t> targets;
  SelectIntoMode mode = SelectIntoMode::FirstRowOrNull;
  bool recordTarget = false;
  struct Field {
    std::size_t target;
    std::vector<std::string> path;
    SourceRange origin;
  };
  std::vector<Field> fields = {};
  bool mariaDbRecordFieldWidth = false; // MariaDB 13.0 checks the parent row width for a sole field destination.
};
enum class CteMaterialization { Default, Materialized, NotMaterialized };
enum class CteSearchOrder { DepthFirst, BreadthFirst };
template<class Name>
struct BasicCteSearch {
  CteSearchOrder order;
  std::vector<Name> keys;
  Name sequenceColumn;
  SourceRange origin;
};
template<class Name>
struct BasicCteCycle {
  std::vector<Name> keys;
  Name markColumn, pathColumn;
  ExprId markValue = 0, defaultValue = 0;
  SourceRange origin;
};
template<class Name> struct BasicClickHouseScalar {
  Name name;
  ExprId expression;
  SourceRange origin;
};
using ClickHouseScalars = std::vector<BasicClickHouseScalar<NamePart>>;
struct ClickHouseScalarReference {
  QueryId scope = 0;
  ExprId expression = 0;
};
enum class VitessDestination : std::uint8_t { Default, Shard, KeyspaceId, KeyRange };
enum class VitessTablet : std::uint8_t { Default, Unknown, Primary, Replica, RdOnly, Spare, Experimental, Backup, Restore, Drained };
struct VitessRoutingTarget {
  std::string written, keyspace;
  VitessDestination destination = VitessDestination::Default;
  std::string shard, keyspaceId, low, high;
  VitessTablet tablet = VitessTablet::Default;
  std::optional<std::string> tabletCell;
  std::uint32_t tabletUid = 0;
  SourceRange origin;
};
enum class VitessVSchemaAction : std::uint8_t {
  CreateVindex, DropVindex, AddTable, DropTable, AddSequence, DropSequence,
  AttachVindex, DetachVindex, AddAutoIncrement, DropAutoIncrement
};
enum class VitessVindexValueKind : std::uint8_t { Identifier, String, Integer };
template<class Name, class Qualified> struct BasicVitessVindexParameter {
  Name name;
  VitessVindexValueKind kind = VitessVindexValueKind::Identifier;
  Qualified identifier;
  std::string literal;
  SourceRange origin;
};
template<class Name, class Qualified> struct BasicVitessVSchema {
  VitessVSchemaAction action = VitessVSchemaAction::AddTable;
  Qualified object, sequence;
  std::optional<Name> indexName, indexType;
  std::vector<std::pair<Name, SourceRange>> columns;
  std::vector<BasicVitessVindexParameter<Name, Qualified>> parameters;
  SourceRange origin;
};
using VitessVSchemaSyntax = BasicVitessVSchema<NamePart, QualifiedName>;
using ModelVitessVSchema = BasicVitessVSchema<std::string, std::vector<std::string>>;
enum class VitessShowKind : std::uint8_t {
  Keyspaces, Shards, Tablets, Target, ReplicationStatus, MetadataVariables,
  VSchemaTables, VSchemaKeyspaces, VSchemaVindexes, Migrations, MigrationLogs,
  ThrottledApps, ThrottlerStatus, GlobalGtid, GlobalVGtid
};
template<class Qualified> struct BasicVitessShow {
  VitessShowKind kind = VitessShowKind::Keyspaces;
  Qualified table;
  std::shared_ptr<const VitessRoutingTarget> route;
  std::optional<std::string> migrationId;
  ExprId pattern = 0, filter = 0;
  bool filterIgnored = false;
  SourceRange origin;
};
using VitessShowSyntax = BasicVitessShow<QualifiedName>;
using ModelVitessShow = BasicVitessShow<std::vector<std::string>>;
enum class VitessExplainMode : std::uint8_t { Plan, Queries, All, Trace, Keys };
struct VitessExplain {
  VitessExplainMode mode = VitessExplainMode::Plan;
  std::optional<SourceRange> executeDmlDirective;
  bool allowDml = false;
  bool executes() const {
    return mode == VitessExplainMode::Queries || mode == VitessExplainMode::All || mode == VitessExplainMode::Trace;
  }
  SourceRange origin;
};
enum class VitessSequenceCache : std::uint8_t { Default, Cache, NoCache };
struct VitessSequenceRead {
  ExprId count = 0;
  VitessSequenceCache cache = VitessSequenceCache::Default;
  bool implicitCount = false, forSpelling = false;
  SourceRange origin;
};

} // namespace quesail::sql::compiler
