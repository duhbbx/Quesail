// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "ast_stmt_ddl_dialects_b.hpp"

namespace quesail::sql::compiler {

enum class TypeUse { Declaration, Cast, Catalog, Signature, Literal };
const std::vector<std::string> &mysqlCastTypeNames();
struct TypeResolution { SqlType type; std::string error; };
std::optional<TypeResolution> resolveIvorySqlType(const BasicTypeSpec<std::vector<std::string>> &,
                                                 IvorySqlMode, TypeUse);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, Dialect,
                                   TypeUse = TypeUse::Declaration);
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &, DialectProfile,
                                   TypeUse = TypeUse::Declaration);
std::optional<SqlType> catalogTypeFromText(Dialect,std::string);
std::optional<SqlType> catalogTypeFromText(DialectProfile, std::string);

template<class Qualified,class Column,class OutputProjection> struct BasicOutputInto {
  Qualified table;
  std::string tableVariable;
  std::vector<Column> columns;
  std::vector<OutputProjection> projections;
  SourceRange origin, tableOrigin;
  std::vector<SourceRange> columnOrigins = {};
};
enum class DmlRowVersion { Old, New };
template<class Name> struct PostgresReturning {
  struct Alias {
    DmlRowVersion version;
    Name name;
    SourceRange origin;
  };
  std::vector<Alias> aliases;
  SourceRange origin;
};
enum class SqlServerResultSets { Default, None, Undefined, Defined };
struct SqlServerResultColumn {
  std::string name;
  BasicTypeSpec<std::vector<std::string>> type;
  std::optional<std::string> collation;
  std::optional<bool> nullable;
  SourceRange origin;
};
struct SqlServerResultReference {
  enum class Kind { Object, TableType };
  Kind kind = Kind::Object;
  std::vector<std::string> name;
  SourceRange origin;
};
struct SqlServerResultXml {};
struct SqlServerResultDefinition {
  std::variant<std::vector<SqlServerResultColumn>, SqlServerResultReference, SqlServerResultXml> shape;
  SourceRange origin;
};
enum class SqlServerExecutionPrincipal { None, Login, User };
struct SqlServerDynamicExecute {
  std::vector<ExprId> command;
  SqlServerExecutionPrincipal principalKind = SqlServerExecutionPrincipal::None;
  ExprId principal = 0;
  std::optional<std::string> linkedServer;
};
struct SqlServerDynamicParameter {
  std::string name, typeName;
  std::shared_ptr<const SqlType> type;
  bool output = false, readOnly = false, hasDefault = false;
  SourceRange origin;
  std::vector<std::string> typeParts = {};
};
struct SqlServerDynamicBinding {
  std::size_t parameter = 0; // Index into the formal parameter list.
  ExprId value = 0;
  bool output = false;
};
struct SqlServerSpExecuteSql {
  ExprId statement = 0, declarations = 0;
  std::vector<SqlServerDynamicParameter> parameters;
  std::vector<SqlServerDynamicBinding> bindings;
  bool parametersKnown = false;
};
struct SqlServerBatchAnalysis;
struct BabelfishRowversionSetting {
  BabelfishRowversionMode mode;
  bool serverScope = false;
  SourceRange origin;
};
struct SqlServerExecute {
  ExprId returnStatus = 0, moduleVariable = 0;
  std::optional<SqlServerDynamicExecute> dynamic;
  std::optional<SqlServerSpExecuteSql> spExecuteSql;
  std::optional<BabelfishRowversionSetting> babelfishRowversion;
  bool recompile = false;
  SqlServerResultSets resultSets = SqlServerResultSets::Default;
  std::shared_ptr<const std::vector<SqlServerResultDefinition>> resultDefinitions;
  SourceRange resultSetsOrigin;
  std::shared_ptr<const SqlServerBatchAnalysis> embeddedBatch;
};
enum class TiDbRecoveryAction { RecoverTable, RecoverJob, FlashbackTable, FlashbackDatabase };
const char *tiDbRecoveryName(TiDbRecoveryAction);
template<class Names, class Name> struct BasicTiDbRecovery {
  TiDbRecoveryAction action = TiDbRecoveryAction::RecoverTable;
  Names historicalName;
  std::optional<Name> newName;
  std::optional<std::uint64_t> job; // Job ID after BY JOB, or count after a table name.
  SourceRange origin;
  SourceRange destinationOrigin = {};
};
using ModelTiDbRecovery = BasicTiDbRecovery<std::vector<std::string>, std::string>;
enum class PinotOptionValue { Boolean, Number, String, Legacy };
struct PinotQueryOption {
  std::string name, value;
  PinotOptionValue kind = PinotOptionValue::String;
  SourceRange origin, valueOrigin;
};
using PinotQueryOptions = std::vector<PinotQueryOption>;
enum class NetezzaGroomMode { Default, RecordsReady, RecordsAll, PagesAll, PagesStart, Versions };
enum class NetezzaReclaimMode { None, Default, Named };
template <class Qualified, class Name> struct BasicNetezzaMaintenance {
  Qualified table;
  std::vector<Name> columns;
  std::optional<NetezzaGroomMode> groom;
  std::optional<NetezzaReclaimMode> reclaim;
  std::string backupSet;
  SourceRange origin;
};

QUESAIL_DECLARE_DIALECT_EXT(SynapseCompatibility, "synapse.compatibility", Dialect::SQLServer);
QUESAIL_DECLARE_DIALECT_EXT(PinotQueryOptions, "pinot.options", Dialect::Pinot);
template <>
struct DialectExtTag<BasicNetezzaMaintenance<QualifiedName, NamePart>> {
  static constexpr std::string_view key = "netezza.ast.maintenance";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Netezza;
};
template <>
struct DialectExtTag<BasicAthenaUnload<NamePart>> {
  static constexpr std::string_view key = "athena.ast.unload";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::Trino;
};
template <>
struct DialectExtTag<BasicFabricCopy<NamePart>> {
  static constexpr std::string_view key = "fabric.ast.copy";
  static constexpr std::uint64_t hash = dialectExtHash(key);
  static constexpr Dialect ownerDialect = Dialect::SQLServer;
};

enum class KsqlTimeUnit { Millisecond, Second, Minute, Hour, Day };
struct KsqlDuration {
  std::uint64_t value;
  KsqlTimeUnit unit;
  SourceRange origin;
};
struct KsqlJoinWindow {
  KsqlDuration before, after;
  std::optional<KsqlDuration> grace;
  bool asymmetric = false;
  SourceRange origin;
};
struct KsqlPartition {
  std::vector<ExprId> keys;
  SourceRange origin;
};
enum class KsqlWindowKind { Tumbling, Hopping, Session };
struct KsqlWindow {
  KsqlWindowKind kind;
  std::optional<std::string> name;
  KsqlDuration size;
  std::optional<KsqlDuration> advance, retention, grace;
  SourceRange origin;
};
enum class KsqlEmitMode { Pull, Changes, Final };
struct KsqlQuery {
  std::optional<KsqlWindow> window;
  std::optional<KsqlPartition> partition;
  KsqlEmitMode emission = KsqlEmitMode::Pull;
  SourceRange emitOrigin;
};

enum class SqlAnywhereOptionKind { QuotedIdentifier, ReservedKeywords, NonKeywords };
struct SqlAnywhereSetting {
  SqlAnywhereOptionKind kind;
  bool temporary = false, publicScope = false;
  std::optional<std::string> value;
  SourceRange origin;
};
enum class SqlAnywhereCursorMode { ReadOnly, Update, Lock, Values, Timestamp, Columns };
template<class Name> struct BasicSqlAnywhereCursor {
  SqlAnywhereCursorMode mode;
  std::vector<Name> columns;
  SourceRange origin;
};
enum class SqlAnywhereVariableAction { Create, Drop, Assign };
template<class Qualified> struct BasicSqlAnywhereVariable {
  SqlAnywhereVariableAction action;
  Qualified name;
  std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> type;
  bool database = false, replace = false, existenceGuard = false;
  SourceRange origin, nameOrigin;
};
enum class CubridIndexDisposition { Use, Force, Ignore, NoTableIndex };
enum class CubridIndexMode { Named, None, AllExcept };
template<class Qualified> struct BasicCubridIndexHint {
  Qualified name;
  CubridIndexDisposition disposition = CubridIndexDisposition::Use;
  RowLimit keyLimit;
  SourceRange origin;
};
template<class Qualified> struct BasicCubridIndexHints {
  CubridIndexMode mode = CubridIndexMode::Named;
  std::vector<BasicCubridIndexHint<Qualified>> indexes;
  SourceRange origin;
};
enum class DruidOverwriteMode { Append, All, Filter };
enum class DruidGranularitySyntax { Identifier, Literal, Floor, TimeFloor };
struct DruidTimeInterval {
  std::int64_t startMillis, endMillis;
};
struct DruidIngestion {
  DruidOverwriteMode overwrite = DruidOverwriteMode::Append;
  DruidGranularitySyntax granularitySyntax = DruidGranularitySyntax::Identifier;
  std::string granularity;
  ExprId overwriteWhere = 0;
  std::optional<std::vector<DruidTimeInterval>> overwriteIntervals;
  std::vector<OrderItem> clusteredBy;
  SourceRange origin, partitionOrigin, overwriteOrigin, clusterOrigin;
};
enum class GoogleSqlSelectAs { Struct, Value };
struct GoogleSqlValueTableSyntax {
  GoogleSqlSelectAs mode;
  SourceRange origin;
};
enum class OlapRefreshKind { Table, Database, Catalog };
constexpr const char *olapRefreshObjectName(OlapRefreshKind kind) {
  switch (kind) {
  case OlapRefreshKind::Table: return "TABLE";
  case OlapRefreshKind::Database: return "DATABASE";
  case OlapRefreshKind::Catalog: return "CATALOG";
  }
  return "";
}
struct OlapPartitionName {
  std::string value;
  SourceRange origin;
};
// Each server-wide object has exactly one corresponding SHOW listing.
// A policy reference is a property value, never a database-qualified name.
struct DorisPolicyReference {
  InspectionKind listing;
  std::string name;
  SourceRange origin;
};
template<class Name> struct BasicDorisIndexPolicy {
  InspectionKind listing = InspectionKind::Indexes;
  Name name{};
  bool guarded = false;
  std::vector<std::pair<std::string, std::string>> properties;
  std::vector<SourceRange> propertyRanges;
  SourceRange origin, kindRange, nameRange, propertiesRange;
  bool validFor(StatementKind kind, SqlExtension extension) const {
    if (!isDorisGrammar(extension) || !dorisIndexPolicyListing(listing)) return false;
    if (kind == StatementKind::DorisDropIndexPolicy) return properties.empty();
    return kind == StatementKind::DorisCreateIndexPolicy && !properties.empty();
  }
};
struct ModelDorisIndexPolicy : BasicDorisIndexPolicy<std::string> {
  // Keep filter order and repetitions. Each step consumes the previous step's output.
  std::vector<DorisPolicyReference> references;
};
struct DorisIndexJob {
  std::uint64_t id = 0;
  SourceRange origin;
};
template<class Name> struct BasicDorisIndexBuild {
  std::vector<Name> table;
  std::optional<Name> index;
  std::vector<OlapPartitionName> partitions;
  std::vector<DorisIndexJob> jobs;
  bool temporary = false;
  SourceRange origin, indexRange, tableRange, selectorRange;
  bool validFor(StatementKind kind, SqlExtension extension) const {
    if (!isDorisGrammar(extension) || table.empty() || table.size() > 3) return false;
    if (kind == StatementKind::DorisCancelBuildIndex) return !index && partitions.empty() && !temporary;
    return kind == StatementKind::DorisBuildIndex && jobs.empty() && (!temporary || !partitions.empty());
  }
};
struct ModelDorisIndexBuild : BasicDorisIndexBuild<std::string> {
  std::vector<std::string> keyColumns; // Optional catalog evidence, not printed as SQL.
};
template<class QName> struct BasicOlapRefresh {
  OlapRefreshKind kind = OlapRefreshKind::Table;
  QName target;
  std::vector<OlapPartitionName> partitions;
  std::optional<bool> invalidCache;
  SourceRange origin, policyRange;
  bool validFor(SqlExtension extension) const {
    if (!isOlapExtension(extension) || target.empty()) return false;
    if (kind == OlapRefreshKind::Table)
      return target.size() <= 3 && !invalidCache && (partitions.empty() || extension == SqlExtension::StarRocks);
    return isDorisGrammar(extension) && partitions.empty() &&
           ((kind == OlapRefreshKind::Catalog && target.size() == 1) ||
            (kind == OlapRefreshKind::Database && target.size() <= 2));
  }
};

enum class OlapNamespaceKind { UseDatabase, UseCatalog, SetCatalog, SwitchCatalog };
struct OlapNamespace {
  OlapNamespaceKind kind = OlapNamespaceKind::UseDatabase;
  std::optional<std::string> catalog;
  bool catalogLiteral = false;
  SourceRange origin, catalogRange;
};


} // namespace quesail::sql::compiler
