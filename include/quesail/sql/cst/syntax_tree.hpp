// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace quesail::sql::cst {

class GreenNodeCache;
struct GreenCacheStats;
class CompactGreenStore;
struct CompactBlockStats;

/**
 * Single source of truth for all lossless Concrete Syntax Tree (CST) node and
 * trivia kinds: X(Name, Priority, DefaultBreadcrumbLabel).
 *
 * The first 82 entries preserve their exact historical names, priorities, and
 * default labels. Pure-CST Wave 1 appends fine-grained core query/expression,
 * dialect expression, table/query clause, and specialized statement kinds so
 * model_*.cpp, dump*.cpp, and outline.cpp can consume GreenNode directly
 * without transient parse arenas.
 */
#define QUESAIL_SYNTAX_KINDS(X) \
  /* Trivia leaves (attached to tokens as leading/trailing trivia) */ \
  X(WhitespaceTrivia, 11, "WhitespaceTrivia") \
  X(NewlineTrivia, 11, "NewlineTrivia") \
  X(LineCommentTrivia, 11, "LineCommentTrivia") \
  X(BlockCommentTrivia, 11, "BlockCommentTrivia") \
  X(OpaqueTrivia, 11, "OpaqueTrivia") \
  /* Token leaves */ \
  X(Token, 11, "Token") \
  X(Semicolon, 11, "Semicolon") \
  X(EndOfFile, 11, "EndOfFile") \
  /* Top-level structure */ \
  X(Script, 0, "Script") \
  X(Statement, 0, "Statement") \
  /* Statement specialization wrappers */ \
  X(WithClause, 2, "WITH") \
  X(CteDefinition, 3, "CTE") \
  X(SelectClause, 2, "SELECT") \
  X(FromClause, 2, "FROM") \
  X(JoinClause, 2, "JOIN") \
  X(WhereClause, 2, "WHERE") \
  X(GroupByClause, 2, "GROUP BY") \
  X(HavingClause, 2, "HAVING") \
  X(WindowClause, 2, "WINDOW") \
  X(OrderByClause, 2, "ORDER BY") \
  X(LimitClause, 2, "LIMIT") \
  X(ReturningClause, 2, "RETURNING") \
  X(SetOperationClause, 2, "SET OP") \
  X(InsertClause, 1, "InsertClause") \
  X(UpdateClause, 1, "UpdateClause") \
  X(DeleteClause, 1, "DeleteClause") \
  X(MergeClause, 1, "MergeClause") \
  X(CreateClause, 1, "CreateClause") \
  X(AlterClause, 1, "AlterClause") \
  X(DropClause, 1, "DropClause") \
  X(BeginEndBlock, 1, "BEGIN ... END") \
  X(ParenthesizedGroup, 6, "(...)") \
  X(SubqueryExpression, 6, "(SELECT ...)") \
  /* Expression-level CST nodes */ \
  X(SelectItemList, 4, "SelectItems") \
  X(SelectItem, 5, "SelectItem") \
  X(FunctionCall, 7, "Call") \
  X(ArgumentList, 8, "(args)") \
  X(CaseExpression, 6, "CASE ... END") \
  X(BinaryExpression, 7, "BinaryExpr") \
  X(UnaryExpression, 7, "UnaryExpr") \
  X(QualifiedName, 9, "Name") \
  X(OverClause, 6, "OVER") \
  /* DDL / DML structural CST nodes */ \
  X(ColumnDefList, 3, "(Columns)") \
  X(ColumnDef, 5, "Column") \
  X(ConstraintDef, 5, "Constraint") \
  X(InsertColumnList, 3, "(Columns)") \
  X(ValuesClause, 2, "VALUES") \
  X(SetClause, 2, "SET") \
  X(Assignment, 5, "Assignment") \
  X(CreateTableClause, 1, "CREATE TABLE") \
  X(PartitionClause, 2, "PARTITION") \
  X(StorageClause, 2, "STORAGE") \
  X(IndexDef, 2, "INDEX") \
  X(AlterAction, 2, "ALTER ACTION") \
  X(ViewClause, 1, "VIEW") \
  X(TriggerClause, 1, "TRIGGER") \
  X(PackageSpec, 1, "PACKAGE") \
  /* Routine / Procedural CST nodes */ \
  X(RoutineHeader, 2, "HEADER") \
  X(ParameterList, 3, "(params)") \
  X(DeclareSection, 2, "DECLARE") \
  X(IfStatement, 3, "IF") \
  X(LoopStatement, 3, "LOOP") \
  X(ExceptionBlock, 2, "EXCEPTION") \
  X(CursorDecl, 3, "CURSOR") \
  X(PackageBody, 1, "PACKAGE BODY") \
  /* Universal dialect, command, expression/type, and routine nodes */ \
  X(DialectClause, 2, "DIALECT CLAUSE") \
  X(DialectStatement, 1, "DIALECT STMT") \
  X(TruncateClause, 1, "TRUNCATE") \
  X(TransactionClause, 1, "TRANSACTION") \
  X(ConflictClause, 2, "ON CONFLICT") \
  X(MergeActionClause, 2, "MERGE ACTION") \
  X(OptionClause, 2, "OPTIONS") \
  X(TypeSpec, 6, "TYPE") \
  X(CastExpression, 6, "CAST") \
  X(LiteralExpression, 6, "LITERAL") \
  X(VarDecl, 3, "VAR DECL") \
  X(ReturnStatement, 3, "RETURN") \
  X(AssignStatement, 3, "ASSIGN") \
  X(CallStatement, 3, "CALL") \
  X(EmbeddedSqlStatement, 3, "SQL") \
  /* Recovery & placeholders */ \
  X(ErrorNode, 10, "Error") \
  X(Missing, 11, "Missing") \
  X(MissingToken, 11, "MissingToken") \
  /* === Pure-CST Wave 1: Fine-grained core query clauses & items === */ \
  X(TableSourceNode, 3, "TABLE SOURCE") \
  X(TableAliasClause, 4, "ALIAS") \
  X(OnClause, 4, "ON") \
  X(UsingClause, 4, "USING") \
  X(OrderItem, 5, "ORDER ITEM") \
  X(AliasClause, 5, "AS") \
  X(WhenClause, 5, "WHEN") \
  X(ElseClause, 5, "ELSE") \
  X(WindowFrameClause, 5, "FRAME") \
  X(WindowBoundClause, 5, "BOUND") \
  X(GroupingSetsClause, 3, "GROUPING SETS") \
  X(WildcardModifierClause, 5, "WILDCARD MOD") \
  /* === Pure-CST Wave 1: Fine-grained core expressions === */ \
  X(BetweenExpr, 6, "BETWEEN") \
  X(InExpr, 6, "IN") \
  X(IsNullExpr, 6, "IS NULL") \
  X(ExistsExpr, 6, "EXISTS") \
  X(RowExpr, 6, "ROW") \
  X(QuantifiedExpr, 6, "QUANTIFIED") \
  X(WindowExpr, 6, "WINDOW EXPR") \
  X(AggregateFilterExpr, 6, "FILTER") \
  X(TypedLiteralExpr, 6, "TYPED LITERAL") \
  X(IntervalExpr, 6, "INTERVAL") \
  X(ExtractExpr, 6, "EXTRACT") \
  X(TruthTestExpr, 6, "TRUTH TEST") \
  X(ArrayConstructorExpr, 6, "ARRAY") \
  X(SubscriptExpr, 6, "SUBSCRIPT") \
  X(MergeActionExpr, 6, "MERGE ACTION EXPR") \
  X(LikeEscapeExpr, 6, "LIKE ESCAPE") \
  X(ConvertExpr, 6, "CONVERT") \
  X(CollateExpr, 6, "COLLATE") \
  X(SqlTrimExpr, 6, "TRIM") \
  X(AtTimeZoneExpr, 6, "AT TIME ZONE") \
  X(SequenceValueExpr, 6, "SEQUENCE") \
  X(NamedArgumentExpr, 6, "NAMED ARG") \
  X(OutputArgumentExpr, 6, "OUTPUT ARG") \
  X(DatePartExpr, 6, "DATEPART") \
  X(TypeAnnotationExpr, 6, "TYPE ANNOTATION") \
  X(NameExpr, 8, "NAME") \
  X(NumberLiteral, 8, "NUMBER") \
  X(StringLiteral, 8, "STRING") \
  X(NullLiteral, 8, "NULL") \
  X(BooleanLiteral, 8, "BOOLEAN") \
  X(ParameterExpr, 8, "PARAM") \
  X(StarExpr, 8, "*") \
  X(BinaryLiteralExpr, 8, "BINARY LITERAL") \
  X(DefaultExpr, 8, "DEFAULT") \
  X(VariableExpr, 8, "VARIABLE") \
  /* === Pure-CST Wave 1: Fine-grained dialect expressions === */ \
  X(HierarchyValueExpr, 6, "HIERARCHY") \
  X(OracleCursorAttrExpr, 6, "CURSOR ATTR") \
  X(OracleSequenceValueExpr, 6, "ORACLE SEQ") \
  X(OracleRemoteCallExpr, 6, "REMOTE CALL") \
  X(OracleAssociativeChoiceExpr, 6, "ASSOC CHOICE") \
  X(OracleExceptionStatusExpr, 6, "ERR STATUS") \
  X(OracleRecordFieldExpr, 6, "RECORD FIELD") \
  X(OracleNestedCollectionExpr, 6, "COLLECTION ELEM") \
  X(OracleReturningColumnExpr, 6, "RETURNING COL") \
  X(OracleAssociativeIteratorExpr, 6, "ASSOC ITER") \
  X(OracleIteratorQueryExpr, 6, "ITER QUERY") \
  X(OracleIteratorDynamicQueryExpr, 6, "ITER DYN QUERY") \
  X(OracleIteratorCursorExpr, 6, "ITER CURSOR") \
  X(OracleListAggClause, 6, "LISTAGG") \
  X(PostgresMultiUnnestExpr, 6, "MULTI UNNEST") \
  X(PostgresSubstringExpr, 6, "SUBSTRING") \
  X(PostgresJsonPredicateExpr, 6, "JSON PREDICATE") \
  X(PostgresJsonCallExpr, 6, "JSON CALL") \
  X(PostgresCompositeFieldExpr, 6, "COMPOSITE FIELD") \
  X(PostgresCompositeWildcardExpr, 6, "COMPOSITE *") \
  X(DuckDbLambdaExpr, 6, "LAMBDA") \
  X(DuckDbColumnsExpr, 6, "COLUMNS") \
  X(Db2SpecialRegisterExpr, 6, "SPECIAL REG") \
  X(Db2OrderOfExpr, 6, "ORDER OF") \
  X(Db2iRelativeRecordNumberExpr, 6, "RRN") \
  X(SqlServerTypeMethodExpr, 6, "TYPE METHOD") \
  X(SqlServerPartitionValueExpr, 6, "$PARTITION") \
  X(SqlServerFullTextExpr, 6, "FULLTEXT") \
  X(SqlServerTriggerTestExpr, 6, "TRIGGER TEST") \
  X(SqlServerJsonClauseExpr, 6, "FOR JSON") \
  X(MySqlFullTextExpr, 6, "MATCH AGAINST") \
  X(MySqlGroupConcatClause, 6, "GROUP_CONCAT") \
  X(MySqlUserVarAssignExpr, 6, "USER VAR ASSIGN") \
  X(MySqlJsonValueExpr, 6, "JSON_VALUE") \
  X(MariaDbTriggerPredicateExpr, 6, "TRIGGER PRED") \
  X(CouchbaseMissingExpr, 6, "MISSING") \
  X(CouchbaseObjectExpr, 6, "OBJECT") \
  X(CouchbaseFieldExpr, 6, "FIELD") \
  X(CouchbaseSliceExpr, 6, "SLICE") \
  X(CouchbasePresenceTestExpr, 6, "IS VALUED") \
  X(VitessOffsetExpr, 6, "VITESS OFFSET") \
  X(VitessSequenceValueExpr, 6, "VITESS SEQ") \
  X(TrinoRowFieldExpr, 6, "ROW FIELD") \
  X(TrinoRowWildcardExpr, 6, "ROW *") \
  X(HsqlDbPeriodPredicateExpr, 6, "PERIOD PRED") \
  X(HsqlDbRowOverlapsExpr, 6, "OVERLAPS") \
  X(CubridCollectionExpr, 6, "COLLECTION") \
  X(CubridCollectionPredicateExpr, 6, "COLLECTION PRED") \
  X(CrateObjectExpr, 6, "CRATE OBJECT") \
  X(ClickHouseMapExpr, 6, "MAP") \
  X(ClickHouseTupleElementExpr, 6, "TUPLE ELEM") \
  X(ClickHouseArrayElementExpr, 6, "ARRAY ELEM") \
  X(ClickHouseMapFromArraysExpr, 6, "MAP FROM ARRAYS") \
  X(ClickHouseMapProjectionExpr, 6, "MAP PROJ") \
  X(ClickHouseSubstitutionExpr, 6, "SUBSTITUTION") \
  X(FirebirdLiteralCharsetExpr, 6, "CHARSET LITERAL") \
  X(WithinGroupClause, 6, "WITHIN GROUP") \
  X(AggregateInputOrderClause, 6, "AGG ORDER") \
  /* === Pure-CST Wave 1: Fine-grained TableSource & query dialect clauses === */ \
  X(TableSamplingClause, 3, "TABLESAMPLE") \
  X(PivotClause, 3, "PIVOT") \
  X(UnpivotClause, 3, "UNPIVOT") \
  X(MatchRecognizeClause, 3, "MATCH_RECOGNIZE") \
  X(OracleFlashbackClause, 3, "FLASHBACK") \
  X(SnowflakeTimeTravelClause, 3, "TIME TRAVEL") \
  X(TiDbSnapshotClause, 3, "SNAPSHOT") \
  X(NetezzaTimeTravelClause, 3, "NETEZZA HISTORY") \
  X(HsqlDbHistoricalClause, 3, "SYSTEM VERSIONING") \
  X(DoltRevisionClause, 3, "DOLT REVISION") \
  X(ClickHouseSamplingClause, 3, "SAMPLE") \
  X(ClickHouseMergeSourceClause, 3, "MERGE SOURCE") \
  X(ClickHouseSettingsClause, 2, "SETTINGS") \
  X(ClickHouseFormatClause, 2, "FORMAT") \
  X(ClickHouseInterpolateClause, 2, "INTERPOLATE") \
  X(JsonTableClause, 3, "JSON_TABLE") \
  X(PostgresJsonTableClause, 3, "PG JSON_TABLE") \
  X(SqliteJsonWalkClause, 3, "JSON_EACH") \
  X(SqlServerTableFunctionClause, 3, "TSQL TVF") \
  X(PostgresTableFunctionClause, 3, "PG TVF") \
  X(SpannerChangeReadClause, 3, "CHANGE READ") \
  X(H2RowFunctionClause, 3, "H2 ROW FN") \
  X(SnowflakeFlattenClause, 3, "FLATTEN") \
  X(RedshiftSuperSourceClause, 3, "SUPER SOURCE") \
  X(IndexHintClause, 4, "INDEX HINT") \
  X(TableHintClause, 4, "TABLE HINT") \
  X(OracleDatabaseLinkClause, 4, "DBLINK") \
  X(TrinoUnnestClause, 3, "UNNEST") \
  X(GoogleSqlUnnestClause, 3, "GSQL UNNEST") \
  X(SparkGeneratorClause, 3, "GENERATOR") \
  X(CouchbaseSourceClause, 3, "CB SOURCE") \
  X(FirebirdProcedureSourceClause, 3, "FB PROC") \
  X(DrillFileReadClause, 3, "FILE READ") \
  X(InformixLocationClause, 3, "INFORMIX LOC") \
  X(YdbIndexViewClause, 3, "INDEX VIEW") \
  X(QuestDbClause, 2, "QUESTDB") \
  X(TdengineWindowClause, 2, "TDENGINE WINDOW") \
  X(OracleHierarchyClause, 2, "CONNECT BY") \
  X(TeradataSampleClause, 2, "TD SAMPLE") \
  X(ExasolSkylineClause, 2, "SKYLINE") \
  X(PrewhereClause, 2, "PREWHERE") \
  X(QualifyClause, 2, "QUALIFY") \
  X(LimitByClause, 2, "LIMIT BY") \
  X(DistinctOnClause, 2, "DISTINCT ON") \
  X(RowLockClause, 2, "FOR UPDATE") \
  X(CteSearchCycleClause, 3, "SEARCH/CYCLE") \
  X(OutputIntoClause, 2, "OUTPUT INTO") \
  X(IntoClause, 2, "INTO") \
  X(SqlServerQueryHintClause, 2, "OPTION") \
  X(Db2QueryOptionClause, 2, "DB2 OPTION") \
  X(CqlOptionClause, 2, "CQL OPTION") \
  X(FabricWarehouseClause, 2, "FABRIC") \
  X(SparkPartitioningClause, 2, "PARTITIONING") \
  X(KsqlQueryClause, 2, "KSQL") \
  X(OracleErrorLoggingClause, 2, "LOG ERRORS") \
  /* === Pure-CST Wave 1: Fine-grained specialized statement nodes === */ \
  X(RenameStatement, 1, "RENAME") \
  X(CommentStatement, 1, "COMMENT") \
  X(InspectStatement, 1, "SHOW") \
  X(PreparedStatement, 1, "PREPARE") \
  X(RoleStatement, 1, "ROLE") \
  X(PragmaStatement, 1, "PRAGMA") \
  X(VacuumStatement, 1, "VACUUM") \
  X(TriggerSetStatement, 1, "TRIGGER SET") \
  X(CopyStatement, 1, "COPY") \
  X(SqliteMaintenanceStatement, 1, "MAINTENANCE") \
  X(LockTableStatement, 1, "LOCK TABLES") \
  X(UnlockTablesStatement, 1, "UNLOCK TABLES") \
  X(RowPolicyStatement, 1, "POLICY") \
  X(ExplainStatement, 1, "EXPLAIN") \
  X(CursorStatement, 1, "CURSOR") \
  X(MultiInsertStatement, 1, "INSERT ALL") \
  X(DeclareTableVarStatement, 1, "DECLARE TABLE") \
  X(MySqlHandlerStatement, 1, "HANDLER") \
  X(UpdateStatisticsStatement, 1, "UPDATE STATS") \
  X(CreateStatisticsStatement, 1, "CREATE STATS") \
  X(DropStatisticsStatement, 1, "DROP STATS") \
  X(PostgresStatisticsStatement, 1, "PG STATS") \
  X(TiDbRecoveryStatement, 1, "RECOVERY") \
  X(OracleSessionStatement, 1, "ALTER SESSION") \
  X(TiDbIndexAdvisorStatement, 1, "INDEX ADVISOR") \
  X(Db2SessionStatement, 1, "DB2 SESSION") \
  X(FirebirdSessionStatement, 1, "FB SESSION") \
  X(PostgresSearchPathStatement, 1, "SEARCH_PATH") \
  X(MySqlSetVariablesStatement, 1, "SET VAR") \
  X(MySqlSignalStatement, 1, "SIGNAL") \
  X(RefreshMaterializedViewStatement, 1, "REFRESH MV") \
  X(PostgresExtensionStatement, 1, "EXTENSION") \
  X(PostgresRuntimeSettingStatement, 1, "SET") \
  X(GrantStatement, 1, "GRANT") \
  X(RevokeStatement, 1, "REVOKE") \
  X(DenyStatement, 1, "DENY") \
  X(PostgresRepackStatement, 1, "REPACK") \
  X(PostgresWalWaitStatement, 1, "WAIT WAL") \
  X(SqlServerSetStatement, 1, "TSQL SET") \
  X(PostgresListenStatement, 1, "LISTEN") \
  X(PostgresNotifyStatement, 1, "NOTIFY") \
  X(PostgresUnlistenStatement, 1, "UNLISTEN") \
  X(MySqlLoadDataStatement, 1, "LOAD DATA") \
  X(SqlServerDeclareScalarStatement, 1, "DECLARE") \
  X(SqlServerAssignScalarStatement, 1, "SET") \
  X(PostgresRoleStatement, 1, "PG ROLE") \
  X(OracleSynonymStatement, 1, "SYNONYM") \
  X(MySqlAccountStatement, 1, "ACCOUNT") \
  X(MySqlReplicationStatement, 1, "REPLICATION") \
  X(OracleStorageStatement, 1, "STORAGE") \
  X(PostgresReindexStatement, 1, "REINDEX") \
  X(PostgresPublicationStatement, 1, "PUBLICATION") \
  X(PostgresSubscriptionStatement, 1, "SUBSCRIPTION") \
  X(OracleDatabaseLinkStatement, 1, "DBLINK") \
  X(PostgresForeignDataStatement, 1, "FDW") \
  X(PostgresEventTriggerStatement, 1, "EVENT TRIGGER") \
  X(TrinoSessionStatement, 1, "TRINO SESSION") \
  X(DamengIdentityInsertStatement, 1, "IDENTITY_INSERT") \
  X(MySqlDoStatement, 1, "DO") \
  X(UseSchemaStatement, 1, "USE") \
  X(YdbDeclareStatement, 1, "YDB DECLARE") \
  X(DrillCommandStatement, 1, "DRILL CMD") \
  X(PinotSetOptionStatement, 1, "PINOT OPTION") \
  X(SqlAnywhereSessionStatement, 1, "ASA SESSION") \
  X(NetezzaMaintenanceStatement, 1, "NETEZZA MAINT") \
  X(AthenaCommandStatement, 1, "ATHENA CMD") \
  X(H2SetModeStatement, 1, "H2 MODE") \
  X(MySqlNdbStorageStatement, 1, "NDB STORAGE") \
  X(SpannerChangeStreamStatement, 1, "CHANGE STREAM") \
  X(InformixSessionStatement, 1, "INFORMIX SESSION") \
  X(PostgresAnalyzeStatement, 1, "ANALYZE") \
  X(PostgresCheckpointStatement, 1, "CHECKPOINT") \
  X(PostgresClusterStatement, 1, "CLUSTER") \
  X(ClickHouseSetStatement, 1, "CH SET") \
  X(OlapMetadataRefreshStatement, 1, "REFRESH META") \
  X(DorisIndexStatement, 1, "DORIS INDEX") \
  X(DialectAdminDdlStatement, 1, "DIALECT DDL") \
  X(DialectGrantStatement, 1, "DIALECT GRANT") \
  X(DialectMaintenanceStatement, 1, "DIALECT MAINT") \
  X(DialectSessionStatement, 1, "DIALECT SESSION") \
  X(DialectDataTransferStatement, 1, "DATA TRANSFER") \
  X(DialectDmlStatement, 1, "DIALECT DML") \
  X(DialectDynamicExecStatement, 1, "EXEC IMMEDIATE") \
  X(DialectExplainStatement, 1, "DIALECT EXPLAIN") \
  X(RoutineBlockStatement, 1, "ROUTINE BLOCK")

enum class SyntaxKind : std::uint16_t {
#define QUESAIL_SYNTAX_KIND_ENUM(Name, Priority, Label) Name,
  QUESAIL_SYNTAX_KINDS(QUESAIL_SYNTAX_KIND_ENUM)
#undef QUESAIL_SYNTAX_KIND_ENUM
  Count_
};

constexpr std::size_t kSyntaxKindCount = static_cast<std::size_t>(SyntaxKind::Count_);

inline bool isDialectStatementKind(SyntaxKind kind) noexcept {
  return kind == SyntaxKind::DialectStatement ||
         (kind >= SyntaxKind::RenameStatement && kind <= SyntaxKind::RoutineBlockStatement);
}

const char *syntaxKindName(SyntaxKind kind);

struct GreenTrivia {
  SyntaxKind kind = SyntaxKind::WhitespaceTrivia;
  std::string text;

  std::size_t widthBytes() const { return text.size(); }
};

struct GreenToken {
  SyntaxKind kind = SyntaxKind::Token;
  compiler::TokenKind tokenKind = compiler::TokenKind::Word;
  std::string text;
  std::string value;
  std::vector<GreenTrivia> leadingTrivia;
  std::vector<GreenTrivia> trailingTrivia;
  bool hasError = false;
  std::uint64_t contentHash = 0;
  std::uint32_t textSymbol = 0;
  std::uint32_t valueSymbol = 0;

  static std::shared_ptr<const GreenToken> make(
      SyntaxKind kind,
      compiler::TokenKind tokenKind,
      std::string text,
      std::string value,
      std::vector<GreenTrivia> leadingTrivia = {},
      std::vector<GreenTrivia> trailingTrivia = {},
      bool hasError = false,
      std::uint32_t textSymbol = 0,
      std::uint32_t valueSymbol = 0);

  std::size_t leadingWidthBytes() const;
  std::size_t trailingWidthBytes() const;
  std::size_t widthBytes() const;
  std::string toText() const;
  void appendText(std::string &out) const;
};

struct GreenNode : std::enable_shared_from_this<GreenNode> {
  using Child = std::variant<std::shared_ptr<const GreenToken>, std::shared_ptr<const GreenNode>>;

  SyntaxKind kind = SyntaxKind::Script;
  std::vector<Child> children;
  std::vector<compiler::Diagnostic> diagnostics; // Offset-relative to this node's start
  std::size_t widthBytes = 0;
  std::uint64_t contentHash = 0;
  bool hasErrors = false;
  bool endsWithSemicolon = false;
  bool cleanBoundary = true;

  static std::shared_ptr<const GreenNode> make(
      SyntaxKind kind,
      std::vector<Child> children,
      std::vector<compiler::Diagnostic> diagnostics = {},
      bool hasErrors = false,
      bool endsWithSemicolon = false,
      bool cleanBoundary = true);

  std::string toText() const;
  void appendText(std::string &out) const;
};

struct RedNode : std::enable_shared_from_this<RedNode> {
  std::shared_ptr<const GreenNode> green;
  std::shared_ptr<const GreenToken> token;
  std::shared_ptr<const RedNode> parent;
  std::size_t offset = 0;

  static std::shared_ptr<const RedNode> makeRoot(std::shared_ptr<const GreenNode> root);

  SyntaxKind kind() const;
  std::size_t widthBytes() const;
  compiler::SourceRange fullRange() const;
  compiler::SourceRange textRange() const;
  bool isToken() const { return token != nullptr; }
  bool containsError() const;

  std::vector<std::shared_ptr<const RedNode>> children() const;
  std::shared_ptr<const RedNode> parentNode() const { return parent; }
  std::string toText() const;

  std::shared_ptr<const RedNode> deepestNodeAt(std::size_t byteOffset) const;
  std::shared_ptr<const RedNode> deepestTokenAt(std::size_t byteOffset) const;
};

struct CstParseResult {
  std::shared_ptr<const GreenNode> green;
  std::vector<compiler::Diagnostic> diagnostics;

  std::shared_ptr<const RedNode> redRoot() const {
    return green ? RedNode::makeRoot(green) : nullptr;
  }
};

/**
 * Parses raw SQL text into a completely lossless Green CST and diagnostics.
 * Invariant: result.green->toText() == source for every dialect and input.
 */
CstParseResult parseSqlCst(compiler::Dialect dialect,
                           std::string_view source,
                           compiler::LanguageOptions options = {});

CstParseResult parseSqlCst(compiler::Dialect dialect,
                           std::string_view source,
                           compiler::LanguageOptions options,
                           GreenNodeCache *cache);

struct CstFoldRegion {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range;
  std::string placeholder = "...";
};

struct CstBreadcrumb {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range;
  std::string label;
};

std::vector<CstFoldRegion> computeCstFoldRegions(const RedNode &root, std::string_view source);
std::vector<CstBreadcrumb> computeCstBreadcrumbs(const RedNode &root,
                                                 std::size_t byteOffset,
                                                 std::string_view source);
std::vector<compiler::SourceRange> computeCstSelectionChain(const RedNode &root,
                                                          compiler::SourceRange selection);

struct TextChange {
  compiler::SourceRange range;
  std::string replacement;
};

struct IncrementalCstStats {
  std::size_t totalStatements = 0;
  std::size_t reusedSubtrees = 0;
  std::size_t reparsedSubtrees = 0;
  std::size_t reusedInnerBlocks = 0;
  std::size_t reparsedInnerBlocks = 0;
  std::size_t reusedNodeCount = 0;
  std::size_t totalNodeCount = 0;
};

/**
 * Stateful sub-statement incremental CST session.
 * Maintains an immutable GreenNode root and splices unaffected prefix/suffix
 * Statement subtrees on each edit, falling back cleanly whenever a delimiter,
 * comment, quote, or block boundary spills across statement borders.
 */
class IncrementalCstSession {
public:
  explicit IncrementalCstSession(compiler::Dialect dialect,
                                 std::string initialSql = {},
                                 compiler::LanguageOptions options = {});

  void reset(std::string sql);
  IncrementalCstStats applyEdit(const TextChange &change);

  std::size_t compactColdSubtrees();
  CompactBlockStats compactStats() const;
  std::string reconstructFromCompactStore() const;

  const std::string &text() const { return text_; }
  std::shared_ptr<const GreenNode> greenRoot() const { return green_; }
  std::shared_ptr<const RedNode> redRoot() const { return RedNode::makeRoot(green_); }
  const std::vector<compiler::Diagnostic> &diagnostics() const { return diagnostics_; }
  const IncrementalCstStats &lastStats() const { return stats_; }
  GreenCacheStats cacheStats() const;

private:
  compiler::Dialect dialect_;
  compiler::LanguageOptions options_;
  std::shared_ptr<GreenNodeCache> cache_;
  std::shared_ptr<CompactGreenStore> compactStore_;
  std::vector<std::uint64_t> compactedStatementKeys_;
  std::string text_;
  std::shared_ptr<const GreenNode> green_;
  std::vector<compiler::Diagnostic> diagnostics_;
  IncrementalCstStats stats_;
};

} // namespace quesail::sql::cst
