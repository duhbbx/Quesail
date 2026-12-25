// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#define QUESAIL_LEGACY_AST_EXPR_HPP_INCLUDED 1
#include "ast_expr.hpp"

namespace quesail::sql::compiler {

struct NamedWindowDefinition {
  NamePart name;
  WindowSpec specification;
  std::vector<ExprId> keys;
  std::optional<WindowSource> source = {};
};

struct Projection;
struct Expr {
  ExprKind kind = ExprKind::Null;
  SourceRange range;
  std::string value; // Original numeric spelling; decoded string; canonical operator.
  QualifiedName name;
  std::vector<ExprId> operands;
  // MATCH columns followed by the AGAINST search expression.
  std::optional<MySqlFullTextMode> mySqlFullText = {};
  std::optional<PostgresJsonPredicate> postgresJsonPredicate;
  QueryId query = 0;
  std::uint32_t duckDbLambdaSymbol = 0;
  std::uint32_t oracleIteratorSymbol = 0;
  bool distinct = false, explicitElse = false;
  bool duckDbLambdaBodyName = false;
  bool openGaussIncomingValue = false;
  bool h2IncomingValue = false;
  ColdOptional<WindowSpec> window = {};
  // Belongs to this window invocation, independently of any named window.
  ColdOptional<WindowNullTreatmentSyntax> windowNullTreatment = {};
  ColdOptional<WindowValuePositionSyntax> windowValuePosition = {};
  std::shared_ptr<const BasicTypeSpec<QualifiedName>> castType = {};
  std::shared_ptr<const IntervalSpec> interval = {};
  // Last operand is the per-row ordering argument for WITHIN GROUP.
  std::shared_ptr<const WindowOrdering> withinGroup = {};
  // JSON_OBJECT operands alternate key/value; JSON_ARRAY operands are elements.
  // Syntax policy is structured separately from the owning argument expressions.
  ColdOptional<JsonConstructorSpec> jsonConstructor = {};
  ColdOptional<WindowSource> windowSource = {};
  std::shared_ptr<const OracleListAgg> oracleListAgg = {};
  std::shared_ptr<const MySqlGroupConcat> mysqlGroupConcat = {};
  std::shared_ptr<const AggregateInputOrder> aggregateInputOrder = {};
  std::shared_ptr<const SqlServerFullTextPredicate> sqlServerFullText = {};
  std::shared_ptr<const SqlServerTriggerTest> sqlServerTriggerTest = {};
  std::shared_ptr<const DuckDbColumnSelection<Projection>> duckDbColumns = {};
  std::shared_ptr<const std::vector<DuckDbLambdaParameter<NamePart>>> duckDbLambda;
  std::shared_ptr<const MySqlJsonValueSpec> mySqlJsonValue = {};
  std::shared_ptr<const BasicPostgresJsonCall<NamePart>> postgresJson = {};
  std::string mySqlLiteralIntroducer = {};
  std::shared_ptr<const FirebirdLiteralCharset> firebirdLiteralCharset = {};
  std::shared_ptr<const QualifiedName> oracleSequenceDatabaseLink = {};
  std::shared_ptr<const OracleAssociativeIteration> oracleAssociativeIteration = {};
  std::shared_ptr<const OracleIteratorCursorBinding> oracleIteratorCursor = {};
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  ColdOptional<SourceRange> exasolLocalAlias;
  std::shared_ptr<const SqlServerJsonClause> sqlServerJsonClause = {};
  std::shared_ptr<const OracleDatabaseLinkReference> oracleRoutineLink = {};
  std::shared_ptr<const ClickHouseSubstitution> clickHouseSubstitution = {};
};

struct Projection {
  ExprId expression = 0;
  std::optional<NamePart> alias;
  std::vector<QualifiedName> excludedColumns = {};
  SourceRange exclusionKeyword = {};
  std::vector<WildcardReplacement<NamePart>> replacements = {};
  SourceRange replacementKeyword = {};
  std::vector<WildcardRename<QualifiedName, NamePart>> renames = {};
  SourceRange renameKeyword = {};
  std::shared_ptr<const SqlServerScalarAssignment> sqlServerAssignment = {};
  std::vector<NamePart> trinoWildcardAliases;
};

struct TableSource {
  QualifiedName name;
  bool xuguSubpartition = false;
  std::vector<std::size_t> iotDbWildcards;
  bool sqlServerTableVariable = false;
  std::optional<NamePart> alias;
  JoinKind join = JoinKind::First;
  ExprId condition = 0;
  SourceRange range;
  QueryId query = 0;
  RelationId lateralLeft = 0;
  RelationId lateralOuter = 0; // Earlier PostgreSQL FROM list items.
  TableInheritance inheritance = TableInheritance::Default;
  IndirectOptional<TableSampling> sampling = {};
  IndirectOptional<OracleFlashback> oracleFlashback = {};
  IndirectOptional<SqliteJsonWalk> sqliteJsonWalk = {};
  std::optional<TiDbSnapshot> tiDbSnapshot;
  IndirectOptional<NetezzaTimeTravel> netezzaTimeTravel;
  std::shared_ptr<const HsqlDbHistoricalRead> hsqlDbHistory;
  IndirectOptional<SnowflakeTimeTravel> snowflakeTimeTravel;
  IndirectOptional<DoltTableRevision> doltRevision;
  bool finalRead = false;
  IndirectOptional<ClickHouseSampling> clickHouseSampling = {};
  std::optional<ClickHouseMergeSource> clickHouseMerge = {};
  std::shared_ptr<const JsonTableSyntax> jsonTable;
  std::shared_ptr<const PostgresJsonTableSyntax> postgresJsonTable = {};
  std::vector<NamePart> columnAliases = {};
  std::shared_ptr<const PivotSyntax> pivot;
  std::shared_ptr<const UnpivotSyntax> unpivot;
  IndirectOptional<RowMatchSyntax> rowMatch = {};
  PostgresRowFunction postgresFunction=PostgresRowFunction::None;
  std::optional<NamePart> ordinalityColumn = {};
  bool inferredFunctionAlias = false;
  std::size_t functionColumnAliases = 0;
  std::shared_ptr<const SqlServerTableFunctionSyntax> sqlServerFunction;
  std::shared_ptr<const PostgresTableFunctionSyntax> postgresTableFunction;
  std::shared_ptr<const SpannerChangeRead> spannerChangeRead;
  bool sourceLateralKeyword = false;
  IndirectOptional<H2RowFunctionSyntax> h2RowFunction = {};
  std::shared_ptr<const SnowflakeFlattenSyntax> snowflakeFlatten;
  std::shared_ptr<const BasicRedshiftSuperSource<NamePart>> redshiftSuperSource;
  std::vector<NamePart> partitionSelection;
  SourceRange partitionSelectionRange;
  std::vector<BasicIndexHint<NamePart>> indexHints;
  std::shared_ptr<const BasicCockroachTableHints<NamePart>> cockroachHints = {};
  std::vector<BasicSqlServerTableHint<NamePart>> sqlServerHints;
  IndirectOptional<OracleDatabaseLinkReference> oracleDatabaseLink = {};
  std::optional<OracleRowSource> oracleRowSource = {};
  IndirectOptional<TrinoUnnest> trinoUnnest = {};
  std::shared_ptr<const BasicGoogleSqlUnnest<NamePart>> googleSqlUnnest = {};
  std::shared_ptr<const BasicSparkGenerator<QualifiedName>> sparkGenerator = {};
  IndirectOptional<BasicCouchbaseSource<NamePart>> couchbaseSource;
  IndirectOptional<FirebirdProcedureSource> firebirdProcedure = {};
  ExprId derbyTableFunction = 0;
  std::shared_ptr<const DrillFileRead> drillFileRead;
  std::shared_ptr<const BasicInformixRelationLocation<NamePart>> informixLocation;
  IndirectOptional<BasicYdbIndexView<NamePart>> ydbIndexView;
  IndirectOptional<BasicQuestDbTimestampOverride<NamePart>> questDbTimestampOverride;
};

struct CommonTableExpression {
  NamePart name;
  std::vector<NamePart> columns;
  QueryId query = 0;
  SourceRange range;
  CteMaterialization materialization = CteMaterialization::Default;
  std::optional<BasicCteSearch<NamePart>> search;
  std::optional<BasicCteCycle<NamePart>> cycle;
};

} // namespace quesail::sql::compiler
