// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"
#include <array>

namespace quesail::sql::compiler {

enum class SqlFeature {
  Qualify,
  MySqlDo,
  MySqlValuesRow,
  MySqlSpecialIndex,
  MySqlFullTextSearch,
  MySqlOnlineDdl,
  MySqlAlterIndex,
  MySqlExpressionIndex,
  MySqlIndexVisibility,
  MySqlIntersectExcept,
  MySqlLayeredQueryTail,
  TiDbPartialIndex,
  TiDbTtl,
  TiDbTtlJobInterval,
  TiDbIndexAdvisor,
  OceanBaseTableGroup,
  OceanBaseTableGroupSharding,
  OceanBaseShowTableGroups,
  BoundedRecursiveUnion,
  PostgresJsonOperators,
  PostgresJsonPathOperators,
  PostgresJsonMutationOperators,
  PostgresJsonbSubscripts,
  PostgresGroupingQuantifier,
  PostgresConflictSelect,
  PostgresCopyJson,
  PostgresRepack,
  PostgresWalWait,
  WindowNullTreatment,
  WindowValuePosition,
  DamengIdentity,
  OracleExistenceGuard,
  OracleGroupingAliases,
  OracleGroupingPositions,
  OracleGroupingAll,
  OracleModernSetOperators,
  OracleDirectDelete,
  OracleExtendedRowLockWait,
  SqlServerNamedWindows,
  SqlServerGenerateSeries,
  SqlServerApproxPercentiles,
  SqlServerExactPercentiles,
  SqlServerStringAgg,
  SqlServerSequence,
  SqlServerStringAggOrder,
  SqlServerDistinctComparison,
  SqlServerJsonConstructor,
  SqlServerJsonAggregate,
  SqlServerJsonReturning,
  PostgresStoredGenerated,
  PostgresVirtualGenerated,
  PostgresSetGenerationExpression,
  PostgresDropGenerationExpression,
  PostgresTemporalConstraints,
  MySqlEnhancedRowLocks,
  OceanBaseTableGroupCatalog,
  OceanBaseExplainNative,
  RoutineSqlBody,
  DuckDbMacros,
  StandardTrim,
  PostgresTrimList,
  SqlServerTrimDirection,
  InvisibleColumns,
  OracleTableMacro,
  OracleExplicitMacroKind,
  OracleExtendedIterators,
  OpenGaussDatabaseExistenceGuard,
  OpenGaussDuplicateKey,
  OpenGaussOnConflict,
  CockroachUpsert,
  CockroachReturningNothing,
  CockroachHistoricalRead,
  CockroachExplain,
  CockroachExplainFingerprint,
  YugabyteExplain,
  YugabyteExplainPlanIds,
  PostgresRowLocks,
  PostgresCompositeFields,
  PostgresUserTypes,
  PostgresAlterTypeAttributes,
  PostgresDropTypeAttribute,
  NativeRoutineEmission,
  MariaDbSequences,
  MariaDbTypedSequences,
  MariaDbRowAndAnchoredTypes,
  MariaDbRowAndAnchoredResults,
  MariaDbTriggerUpdateColumns,
  MariaDbTriggerEvents,
  AtTimeZone,
  AtLocalTimeZone,
  MySqlUtcCast,
  TrinoExecuteImmediate,
  TrinoColumnDefault,
  TrinoSetTableProperties,
  TrinoReplaceTable,
  TrinoViewExistenceGuard,
  TrinoMaterializedViews,
  TrinoRenameMaterializedView,
  TrinoMaterializedViewProperties,
  TrinoMaterializedViewGracePeriod,
  TrinoMaterializedViewStaleness,
  TrinoCurrentNamespace,
  TrinoSetTimeZone,
  TrinoRoleCatalog,
  TrinoIntervalPrecision,
  FirebirdExtendedTypes,
  FirebirdWideHexLiteral,
  FirebirdSessionManagement,
  PolarDbSkipPartitionConstraintValidation,
  FirebirdSegmentedStrings,
  FirebirdSkipLocked,
  MonetDbUnicodeQuoted,
  MonetDbIndexExistenceGuard,
  DrillQuotingOptions,
  TrinoUnicodeBinaryWhitespace,
  PolarDbAlterSystemOptions,
  OracleReturningRowVersion,
  OracleMergeReturning,
  EdbGeneralizedHierarchy,
  SqlServerOpenJson,
  SqlServerOpenJsonVariablePath,
  SqlServerStringSplit,
  SqlServerStringSplitOrdinal,
  SqlServerJsonScalar,
  SqlServerJsonVariablePath,
  SqlServerIsJsonConstraint,
  SqlServerJsonPathExists,
  SqlServerJsonPathClauses,
  SqlServerJsonContains,
  MySqlGeneratedColumns,
  MySqlColumnPlacement,
  MySqlColumnReorder,
  OceanBaseBeforeColumn,
  MySqlGuardedColumnReplacement,
  MySqlMultiValuedIndex,
  SqlServerCreateOrAlter,
  OracleSynonym,
  PostgresPaginationScope,
  PostgresFetchWithTies,
  Count
};

enum class FeatureStatus { Unavailable, RequiresNewerVersion, Available };

constexpr SqlFeature oracleMacroFeature(OracleSqlMacroKind kind) {
  return kind == OracleSqlMacroKind::Table ? SqlFeature::OracleTableMacro : SqlFeature::OracleExplicitMacroKind;
}
constexpr std::string_view oracleMacroSpelling(const OracleSqlMacro &macro) {
  if (!macro.explicitKind) return "SQL_MACRO";
  return macro.kind == OracleSqlMacroKind::Table ? "SQL_MACRO(TABLE)" : "SQL_MACRO(SCALAR)";
}
bool oracleMacroResultTypeAllowed(const BasicTypeSpec<std::vector<std::string>> &, const SqlType &);

enum class RowLockTargets { None, Relations, Columns };
enum class RowLockWaitGrammar { Unavailable, Plain, Immediate, Integer, Numeric, NumericWithPlus };
struct RowLockGrammar {
  RowLockTargets targets = RowLockTargets::None;
  RowLockWaitGrammar update = RowLockWaitGrammar::Unavailable;
  RowLockWaitGrammar share = RowLockWaitGrammar::Unavailable;
  RowLockWaitGrammar legacyShare = RowLockWaitGrammar::Unavailable;
  bool keyStrengths = false;
  bool noWaitAlias = false;
  bool multiple = false;
};
RowLockGrammar rowLockGrammar(Dialect, const LanguageOptions &);
bool intersectBindsTighter(Dialect);
bool supportsSetAll(DialectProfile, SetKind);
bool supportsExplicitSetDistinct(DialectProfile, SetKind);

// Grammar shape independent of server version. IR consumers use this with the
// source profile to identify semantics already established by the frontend.
bool hasFeatureGrammar(DialectProfile profile, SqlFeature feature);

// Resolve the feature against the selected server version and compatibility mode.
FeatureStatus featureStatus(Dialect dialect, const LanguageOptions &options, SqlFeature feature);
FeatureStatus sqlServerRowFunctionStatus(SqlServerRowFunction, const LanguageOptions &);
inline constexpr std::array<std::string_view, 3> oceanBaseTableGroupShardingModes{
    "NONE", "PARTITION", "ADAPTIVE"};
bool oracleExistenceGuardObject(ObjectKind);
bool mysqlAlterIndexGuard(Dialect, AlterKind, bool unique = false);
constexpr bool mysqlIndexAlteration(AlterKind kind) {
  return kind == AlterKind::AddIndex || kind == AlterKind::DropIndex || kind == AlterKind::RenameIndex ||
         kind == AlterKind::SetIndexVisibility;
}
bool windowSupportsNullTreatment(Dialect, std::string_view nativeName);
bool windowSupportsIgnoringNulls(Dialect);
bool db2WindowRequiresOrder(std::string_view nativeName);
bool db2WindowForbidsFrame(std::string_view nativeName);
bool db2WindowNullArgument(std::string_view nativeName, std::size_t precedingArguments);
bool windowSupportsLastPosition(Dialect);

enum class PostgresOperatorOperand { KeyOrIndex, Keys, Key, Json, JsonPath };
enum class PostgresOperatorResult { Document, Text, Boolean, Jsonb };

struct PostgresJsonOperator {
  PostgresOperatorOperand right;
  PostgresOperatorResult result;
  bool overloaded;
};

std::optional<PostgresJsonOperator> postgresJsonOperator(std::string_view spelling);

// Includes the pg_catalog-qualified spelling used by server metadata.
bool postgresNativeType(const SqlType &type, std::string_view name);

// JSON_VALUE's RETURNING production is narrower than the set of all CAST targets.
inline constexpr const char *sqlServerJsonValueTypes[] = {
    "TINYINT", "SMALLINT", "INT", "BIGINT", "DECIMAL", "NUMERIC", "FLOAT", "REAL",
    "CHAR", "VARCHAR", "NCHAR", "NVARCHAR", "DATE", "TIME", "DATETIME2", "DATETIMEOFFSET"};
inline bool sqlServerJsonValueType(std::string_view name) {
  for (const auto *type : sqlServerJsonValueTypes)
    if (name == type) return true;
  return false;
}

std::string sqlServerJsonReturnTypeError(const BasicTypeSpec<std::vector<std::string>> &);
bool sqlServerJsonFragmentType(const BasicTypeSpec<std::vector<std::string>> &);

// Arity counts value expressions only. ISJSON type constraints are syntax.
struct SqlServerJsonScalar {
  std::string_view name;
  SqlFeature feature;
  std::size_t minimum, maximum;
  bool integer;
  std::size_t pathIndex; // Zero denotes a function without a path argument.
  constexpr SqlServerJsonScalar(
      std::string_view name, SqlFeature feature,
      std::size_t minimum, std::size_t maximum,
      bool integer, std::size_t pathIndex = 1)
      : name(name), feature(feature), minimum(minimum), maximum(maximum),
        integer(integer), pathIndex(pathIndex) {}
};
inline constexpr SqlServerJsonScalar sqlServerJsonScalars[] = {
    {"ISJSON", SqlFeature::SqlServerJsonScalar, 1, 1, true, 0},
    // The 17.x preview requires an explicit path even though the standard
    // syntax diagram also describes a default root.
    {"JSON_CONTAINS", SqlFeature::SqlServerJsonContains, 3, 4, true, 2},
    {"JSON_VALUE", SqlFeature::SqlServerJsonScalar, 2, 2, false},
    {"JSON_QUERY", SqlFeature::SqlServerJsonScalar, 1, 2, false},
    {"JSON_MODIFY", SqlFeature::SqlServerJsonScalar, 3, 3, false},
    {"JSON_PATH_EXISTS", SqlFeature::SqlServerJsonPathExists, 2, 2, true}};
inline const SqlServerJsonScalar *sqlServerJsonScalar(std::string_view name) {
  for (const auto &function : sqlServerJsonScalars)
    if (function.name == name) return &function;
  return nullptr;
}
struct SqlServerJsonSyntax {
  SqlFeature feature;
  bool object;
};

std::optional<SqlServerJsonSyntax> sqlServerJsonSyntax(std::string_view uppercaseName);
bool sqlServerApproxPercentile(std::string_view uppercaseName);
bool sqlServerExactPercentile(std::string_view uppercaseName);

} // namespace quesail::sql::compiler
