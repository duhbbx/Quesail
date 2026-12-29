// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cockroach_index.hpp"
#include "completion_recovery.hpp"
#include "conversion_internal.hpp"
#include "date_function.hpp"
#include "db2_order.hpp"
#include "db2_registers.hpp"
#include "doris_policy.hpp"
#include "firebird_context.hpp"
#include "firebird_temporal.hpp"
#include "index_hints.hpp"
#include "olap_explain.hpp"
#include "oracle_collection.hpp"
#include "oracle_sequence.hpp"
#include "parser.hpp"
#include "polardb_postgres.hpp"
#include "postgres_temporal_constraints.hpp"
#include "postgres_vector.hpp"
#include "postgres_view.hpp"
#include "query_name_rules.hpp"
#include "clickhouse_arrays.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/expected_tokens.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/ide_routine_bridge.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include "sql_literal.hpp"
#include "sqlserver_dynamic.hpp"
#include "sqlserver_keywords.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_query_hints.hpp"
#include "sqlserver_session.hpp"
#include "sqlserver_type_methods.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace quesail::sql::compiler::completion_detail {

extern const std::string marker;
bool mysql(Dialect d);
bool wordByte(unsigned char c);
std::string fold(std::string s);
bool fuzzyIdentifier(CompletionKind kind);
int fuzzyPenalty(std::string_view original, std::string candidate, std::string needle);
std::optional<int> nameMatch(std::string_view label, const std::string &wanted, bool fuzzy,
                             bool qualifiedLabel = true);
bool betterCandidate(const CompletionItem &a, const CompletionItem &b);
char identifierOpener(Dialect d, const LanguageOptions &language);
bool escapedIdentifier(Dialect d, const LanguageOptions &language);
bool ident(const Token &t);
const char *valueTypeName(ValueType t);

struct DirectMatchBudget {
  std::size_t exact, prefix;

  bool accept(std::optional<int> score) {
    if (!score || *score < 0) return false;
    auto &remaining = *score > 0 ? exact : prefix;
    if (!remaining) return false;
    --remaining;
    return true;
  }
};

struct VisibleRelation {
  std::string alias;
  ModelTable table;
  bool incomingRow = false;
  std::size_t depth = 0;
  std::string owner = {}; // Needed only for same-name siblings from different namespaces.
  std::string catalogOwner = {};
};

struct CompletionHistoricalObject {
  std::vector<std::string> name;
  std::string database;
  bool databaseObject, truncated;
};

struct CompletionJsonOperatorSite {
  bool active = false;
  bool quotedLiteral = false;
  std::string receiverQualifier;
  std::string receiverColumn;
  std::vector<std::string> path;
};

enum class DuckDbWildcardKind { Exclude, ReplaceValue, ReplaceTarget, RenameSource, RenameTarget };
struct DuckDbWildcardSite { std::size_t star; bool open; DuckDbWildcardKind kind; };

enum class PivotSite { None, Aggregate, Argument, For, Axis, In };
enum class WindowReference { None, Direct, Copy };
enum class CasePhase { Subject, Condition, Result, Fallback };

struct CaseFrame {
  std::size_t depth, anchor;
  CasePhase phase = CasePhase::Subject;
  bool pendingBetween = false;
};

enum class CompletionExpect {
  Statement,
  QueryStart,
  Expression,
  Relation,
  Procedure,
  ExecuteModule,
  TriggerFunction,
  RoutineObject,
  Type,
  CreateObject,
  Constraint,
  WriteColumn,
  ReferenceColumn,
  ColumnList,
  JoinColumn,
  OutputColumn,
  CatalogObject,
  ObjectDeclaration,
  InspectionKeyword,
  FixedKeywords,
  VariableTarget,
  SelectContinuation,
  PredicateOperator,
  CursorName,
  CursorUpdateColumn,
  JoinedUpdateColumn,
  ScalarVariable
};

enum class AliasClause { None, OrderBy, GroupBy, Having, Qualify };

struct PredicateOperatorChoice {
  std::string label;
  std::string insertText;
  std::string detail;
  CompletionKind kind = CompletionKind::Keyword;
  int priority = 150;
  std::size_t cursor = std::string::npos;
  bool isKeywordPhrase = true;
};

enum class TsqlLiteralContext { None, Execute, SpExecuteSql };

struct JoinField {
  const ColumnDefinition *definition;
  std::size_t count;
  bool merged = false;
};
using JoinFields = std::map<std::string, JoinField>;

struct CompletionCallQualifier {
  bool procedure;
  std::optional<std::string> middle; // Oracle package or SQL Server schema (possibly omitted).
  std::string member;
};

enum class CompletionInvocation { Expression, Procedure, RowSource, ExecuteScalar, TriggerFunction, EventTriggerFunction };

struct ExpectedComparisonType {
  ValueType category = ValueType::Unknown;
  TypeFamily family = TypeFamily::Unknown;
  bool isJson = false;
};

// Base state holding dialect-specific flags, token snapshots, and pure
// read-only predicates extracted out of completion_internal.hpp.
struct CompleterDialectState {
  using HistoricalObject = CompletionHistoricalObject;
  using JsonOperatorSite = CompletionJsonOperatorSite;
  using Expect = CompletionExpect;
  using CallQualifier = CompletionCallQualifier;
  using Invocation = CompletionInvocation;

  static constexpr std::size_t maxVariablePrefix = 512;

  Dialect dialect;
  std::string originalSource, source, code, prefix, missingBodyDelimiter, bodyDelimiter;
  std::size_t cursor, base = 0;
  const CatalogSnapshot *catalog;
  NameResolutionContext names;
  std::string oracleSessionOwner;
  CompletionOptions options;
  CompletionResult result;
  bool allowEmbeddedSql, recoverLiteral;
  bool caseSensitiveRelations = false;
  bool sqlServerExactColumns = false;
  std::string bindingPrefix;
  std::vector<SqlServerDynamicParameter> embeddedSqlParameters;
  std::vector<Token> tokens, before;
  std::vector<std::size_t> clientSeparators;
  std::vector<std::string> qualifier;
  std::vector<VisibleRelation> visible;
  std::vector<std::string> ctes;
  std::vector<std::string> clickHouseAliases;
  std::unique_ptr<Compilation> parsed;
  std::optional<ExpectedTokenSet> aliasExpectedTokens;
  std::unique_ptr<ScriptContext> declarations;
  std::vector<HistoricalObject> tiDbHistory;
  std::unique_ptr<ScriptContext> alterActions;
  RoutineCompilation routine;
  RoutineCompletionSite routineSite;
  bool afterRoutineEnd = false;
  bool sqlServerControlBatch = false;
  const NameResolutionContext *routineQueryContext = nullptr;
  bool oracleCollectionIndexSite = false;
  PostgresVectorKind distanceKind = PostgresVectorKind::None;
  std::optional<std::uint64_t> distanceWidth;
  std::vector<std::string> db2OrderDesignators;
  const ModelStatement *cursorQuery = nullptr;
  std::shared_ptr<const StructuredSqlType> trinoRowCompletion;
  bool genericStructCompletion = false;
  std::shared_ptr<const StructuredSqlType> dorisStructCompletion;
  bool dorisKeyArgument = false;
  std::shared_ptr<const StructuredSqlType> clickHouseTupleCompletion;
  bool clickHouseTupleArgument = false;
  JsonOperatorSite jsonOperatorSite;
  std::optional<SourceRange> jsonKeyLiteral;
  const ModelStatement *usingQuery = nullptr;
  const ModelRelation *usingJoin = nullptr;
  RelationId visibleJoinRoot = 0;
  std::optional<std::size_t> wildcardExclusionStar;
  std::optional<std::size_t> wildcardExclusionOpening;
  std::optional<SourceRange> duckDbColumnLiteral;
  std::optional<DuckDbWildcardSite> duckDbWildcard;
  std::optional<std::size_t> dorisReplacementStar, dorisReplacementOpening;
  NameCompletionProbe nameSite{0};
  bool projectionStar = false, starSpaceBefore = false, starSpaceAfter = false;
  bool followingDot = false;
  bool followingClause = false;
  bool quotedPrefix = false, parameterPrefix = false, routineHeader = false, castTypeSlot = false;
  bool rowSourceArgument = false, sqlServerOutput = false, sqlServerSerializationList = false;
  OracleMacroOperandKind oracleMacroOperand = OracleMacroOperandKind::Scalar;
  bool oracleMacroColumnList = false;
  std::vector<const TableDefinition *> oracleMacroInputTables;
  bool postgresMergeReturning = false, privilegeRelation = false;
  bool postgresPageExpression = false;
  bool oracleReturningProjection = false;
  bool expressionSlot = false;
  // Narrow fallback for column spelling only. Do not grant parser-only
  // capabilities (for example, assigning to an UPDATE target) from tokens.
  bool partialSelectExpression = false;
  bool partialOrderOrGroupClause = false;
  std::vector<std::string> partialProjectionNames;
  bool oracleSequenceProjection = false;
  std::size_t oracleSequenceCursor = 0;
  bool compositeFieldSite = false;
  std::optional<SqlServerMethodOwner> sqlServerInstanceMethod;
  std::size_t unpivotInputClosings = 0;
  PivotSite pivotSite = PivotSite::None;
  std::size_t pivotAxisWidth = 1;
  std::optional<std::size_t> windowOpening;
  WindowReference windowReference = WindowReference::None;
  std::vector<CaseFrame> caseFrames;
  std::vector<const ModelProgram *> programs;
  std::set<std::string> dedup;
  Expect expect = Expect::Expression;
  AliasClause aliasClause = AliasClause::None;
  std::vector<std::string> inspectionWords, keywordChoices;
  std::vector<PredicateOperatorChoice> predicateOperatorChoices;
  CatalogObjectKind objectKind = CatalogObjectKind::Table;
  std::vector<std::string> columnListTarget, listColumns;
  std::unordered_map<std::string, std::string> listColumnComments;
  bool sqlServerLocalWriteTarget = false;
  bool generationExpressionSlot = false;
  bool indexExpressionList = false;
  bool punctuationCompletion = false;
  std::string columnListDetail = "column of the indexed table";
  bool mysqlWriteSlot = false;
  std::set<std::string> assignedColumns;
  std::set<std::pair<std::size_t, std::string>> assignedJoinColumns;
  bool sqlServerReplacementHeader = false;
  std::optional<CompletionCstContext> cstContext_;

  CompleterDialectState(Dialect d, std::string text, std::size_t at,
                        const CatalogSnapshot *c, NameResolutionContext context,
                        CompletionOptions o, bool allowEmbedded, bool recover)
      : dialect(d), originalSource(text), source(std::move(text)), cursor(at), catalog(c),
        names(std::move(context)), options(std::move(o)),
        allowEmbeddedSql(allowEmbedded), recoverLiteral(recover) {
    names.dialect = d;
    if (dialectMatches(d, DialectCompletionTag::Oracle) && options.language.extension == SqlExtension::None)
      oracleSessionOwner = names.schema;
    names.configureSqlServerQueryNames(d, options.language);
    names.configureMySqlNamespaces(options.language.extension);
    if (options.language.extension == SqlExtension::SpannerPostgres && names.schema.empty()) names.schema = "public";
    options.maxItems =
        std::max<std::size_t>(1, std::min<std::size_t>(512, options.maxItems));
    options.maxCatalogEntries = std::max<std::size_t>(
        1, std::min<std::size_t>(8192, options.maxCatalogEntries));
  }

  void appendCatalogColumn(const ColumnDefinition &column) {
    listColumns.push_back(column.name);
    // The analysis copy used for partial CREATE INDEX can expire before
    // candidates are ranked. Keep only nonempty comments, not table pointers.
    if (!column.comment.empty()) listColumnComments.emplace(column.name, column.comment);
  }

  void stop() {
    if (options.language.shouldStop && options.language.shouldStop())
      throw CompilationAborted{};
  }

  std::size_t skipHorizontal(std::size_t at) const {
    while (at < source.size() && (source[at] == ' ' || source[at] == '\t'))
      ++at;
    return at;
  }

  std::string canonicalName(const std::string &name, bool quoted) const {
    const bool preserveQuotedCase = quoted &&
        (options.language.extension != SqlExtension::Redshift ||
         (names.redshiftSuperSettings && names.redshiftSuperSettings->caseSensitiveIdentifiers));
    return canonicalIdentifier(dialect, name, preserveQuotedCase);
  }

  std::string canonical(const Token &t) const {
    return canonicalName(t.value, t.kind == TokenKind::Identifier);
  }

  std::string key(const std::string &n) const {
    return mysql(dialect) || isDialectFamily(dialect, DialectFamily::SqlServer) || detail::foldQueryNames(dialect, options.language.extension)
        ? fold(n) : n;
  }

  std::string relationKey(const std::string &name) const {
    return caseSensitiveRelations ? name : key(name);
  }

  static bool wordAt(const std::vector<Token> &list, std::size_t i, std::string_view spelling) {
    return i < list.size() && list[i].kind == TokenKind::Word && fold(list[i].value) == spelling;
  }

  static bool isSymbol(const Token &token, std::string_view spelling) {
    return token.kind == TokenKind::Symbol && token.value == spelling;
  }

  bool hintWord(std::size_t at, std::string_view spelling) const {
    return at < before.size() && wordAt(before, at, spelling);
  }

  bool hintSymbol(std::size_t at, std::string_view spelling) const {
    return at < before.size() && isSymbol(before[at], spelling);
  }

  bool mysqlIndexHintMethod(std::size_t i) const {
    return hintWord(i, "USE") || hintWord(i, "FORCE") || hintWord(i, "IGNORE");
  }

  bool mysqlIndexHintWord(std::size_t i) const { return hintWord(i, "INDEX") || hintWord(i, "KEY"); }

  bool mysqlIndexHintScoped(std::size_t i) const { return hintWord(i, "ORDER") || hintWord(i, "GROUP"); }

  bool sqlServerVariableAt(std::size_t at) const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && at < before.size() &&
           before[at].kind == TokenKind::Parameter && !before[at].value.empty() &&
           before[at].value.front() == '@';
  }

  bool sqlServerNamedWindowCompletion() const {
    return featureStatus(dialect, options.language, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
  }

  bool namedWindowCompletion() const {
    return dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::H2) ||
           dialectMatches(dialect, DialectCompletionTag::Firebird) || dialectMatches(dialect, DialectCompletionTag::Kylin) || (dialectMatches(dialect, DialectCompletionTag::Trino) && options.language.extension != SqlExtension::PrestoSql) ||
           mysql(dialect) || sqlServerNamedWindowCompletion();
  }

  bool sqlServerSchemaGap() const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && qualifier.size() == 2 && qualifier.back().empty();
  }

  bool mysqlDatabaseQualifier() const {
    return mysql(dialect) && !names.separateMySqlSchema;
  }

  bool supportsJsonArrowCompletion() const {
    if (options.language.extension == SqlExtension::ClickHouse) return false;
    return dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Sqlite) ||
           options.language.extension == SqlExtension::DuckDb;
  }

  bool jsonArrowAt(const std::vector<Token> &list, std::size_t offset) const {
    if (!supportsJsonArrowCompletion()) return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    if (pos == list.begin()) return false;
    const auto &prev = *std::prev(pos);
    return prev.kind == TokenKind::Symbol && (prev.value == "->" || prev.value == "->>");
  }

  bool cockroachTransactionTimestampSite() const {
    return options.language.extension == SqlExtension::CockroachDb &&
        (wordAt(before, 0, "BEGIN") || wordAt(before, 0, "START") ||
         (wordAt(before, 0, "SET") && wordAt(before, 1, "TRANSACTION")));
  }

  bool sqlServerTriggerBody() const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && routineHeader && !routineSite.triggerRelation &&
           ideRoutineHasSqlServerTrigger(routine);
  }

  std::string columnKey(const std::string &name) const {
    return sqlServerExactColumns ? name : key(name);
  }

  std::string joinColumnKey(const std::string &name) const {
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && options.language.extension == SqlExtension::None)
      return columnKey(name);
    const bool insensitive = mysql(dialect) || detail::foldQueryNames(dialect, options.language.extension) ||
        (catalog && catalog->columnNameEquals("a", "A"));
    return insensitive ? fold(name) : name;
  }

  bool tempDbTable(const std::string &database, const std::string &table, ObjectKind kind) const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && kind == ObjectKind::Table &&
           !table.empty() && table.front() == '#' && key(database) == "TEMPDB";
  }

  bool physicalTempName(const std::string &database, const std::string &table, ObjectKind kind) const {
    if (table.size() <= 116 || !tempDbTable(database, table, kind) || table[1] == '#') return false;
    return std::count_if(table.begin(), table.end(), [](unsigned char c) {
      return (c & 0xc0) != 0x80;
    }) > 116;
  }
};

} // namespace quesail::sql::compiler::completion_detail
