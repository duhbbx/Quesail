#pragma once

#include "doris_policy.hpp"
#include "olap_explain.hpp"
#include "postgres_view.hpp"
#include "clickhouse_arrays.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "sqlserver_query_hints.hpp"
#include "quesail/sql/alternative_quote.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "db2_order.hpp"
#include "db2_registers.hpp"
#include "firebird_context.hpp"
#include "firebird_temporal.hpp"
#include "date_function.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include "sqlserver_type_methods.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_dynamic.hpp"
#include "conversion_internal.hpp"
#include "index_hints.hpp"
#include "query_name_rules.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/expected_tokens.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "cockroach_index.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "oracle_sequence.hpp"
#include "completion_recovery.hpp"
#include "polardb_postgres.hpp"
#include "oracle_collection.hpp"
#include "sql_literal.hpp"
#include "sqlserver_keywords.hpp"
#include "sqlserver_session.hpp"
#include "postgres_temporal_constraints.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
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

class Completer {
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
  struct HistoricalObject {
    std::vector<std::string> name;
    std::string database;
    bool databaseObject, truncated;
  };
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
  struct JsonOperatorSite {
    bool active = false;
    bool quotedLiteral = false;
    std::string receiverQualifier;
    std::string receiverColumn;
    std::vector<std::string> path;
  };
  JsonOperatorSite jsonOperatorSite;
  std::optional<SourceRange> jsonKeyLiteral;
  const ModelStatement *usingQuery = nullptr;
  const ModelRelation *usingJoin = nullptr;
  RelationId visibleJoinRoot = 0;
  std::optional<std::size_t> wildcardExclusionStar;
  std::optional<std::size_t> wildcardExclusionOpening;
  enum class DuckDbWildcardKind { Exclude, ReplaceValue, ReplaceTarget, RenameSource, RenameTarget };
  struct DuckDbWildcardSite { std::size_t star; bool open; DuckDbWildcardKind kind; };
  std::optional<SourceRange> duckDbColumnLiteral;
  std::optional<DuckDbWildcardSite> duckDbWildcard;
  std::optional<std::size_t> dorisReplacementStar, dorisReplacementOpening;

  NameCompletionProbe nameSite{0};
  bool projectionStar = false, starSpaceBefore = false, starSpaceAfter = false;
  bool followingDot = false;
  bool followingClause = false;
  bool quotedPrefix = false, parameterPrefix = false, routineHeader = false,castTypeSlot=false;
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
  enum class PivotSite { None, Aggregate, Argument, For, Axis, In };
  PivotSite pivotSite=PivotSite::None;
  std::size_t pivotAxisWidth=1;
  std::optional<std::size_t> windowOpening;
  enum class WindowReference { None, Direct, Copy };
  WindowReference windowReference=WindowReference::None;
  enum class CasePhase { Subject, Condition, Result, Fallback };
  struct CaseFrame {
    std::size_t depth, anchor;
    CasePhase phase=CasePhase::Subject;
    bool pendingBetween=false;
  };
  std::vector<CaseFrame> caseFrames;
  std::vector<const ModelProgram *> programs;
  std::set<std::string> dedup;
  enum class Expect {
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
    Constraint, WriteColumn, ReferenceColumn, ColumnList, JoinColumn, OutputColumn,
    CatalogObject, ObjectDeclaration, InspectionKeyword, FixedKeywords, VariableTarget, SelectContinuation,
    PredicateOperator, CursorName,
    CursorUpdateColumn,
    JoinedUpdateColumn,
    ScalarVariable
  };
  Expect expect = Expect::Expression;
  enum class AliasClause { None, OrderBy, GroupBy, Having, Qualify };
  AliasClause aliasClause = AliasClause::None;
  struct PredicateOperatorChoice {
    std::string label;
    std::string insertText;
    std::string detail;
    CompletionKind kind = CompletionKind::Keyword;
    int priority = 150;
    std::size_t cursor = std::string::npos;
    bool isKeywordPhrase = true;
  };
  std::vector<std::string> inspectionWords, keywordChoices;
  std::vector<PredicateOperatorChoice> predicateOperatorChoices;
  CatalogObjectKind objectKind=CatalogObjectKind::Table;
  std::vector<std::string> columnListTarget, listColumns;
  std::unordered_map<std::string, std::string> listColumnComments;

  void appendCatalogColumn(const ColumnDefinition &column) {
    listColumns.push_back(column.name);
    // The analysis copy used for partial CREATE INDEX can expire before
    // candidates are ranked. Keep only nonempty comments, not table pointers.
    if (!column.comment.empty()) listColumnComments.emplace(column.name, column.comment);
  }
  bool sqlServerLocalWriteTarget = false;
  bool generationExpressionSlot = false;
  bool indexExpressionList = false;
  bool punctuationCompletion = false;
  std::string columnListDetail="column of the indexed table";
  bool mysqlWriteSlot = false;
  std::set<std::string> assignedColumns;
  std::set<std::pair<std::size_t, std::string>> assignedJoinColumns;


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

  // MySQL-family column names fold independently of table and alias names.
  // Match the binder's catalog policy when comparing qualifiers and scopes.
  std::string relationKey(const std::string &name) const {
    return caseSensitiveRelations ? name : key(name);
  }
  std::string quote(const std::string &name, bool preserveOpener = false) const;
  std::string spelling(const std::string &n, bool force = false) const;
  void add(std::string label, std::string insert, std::string detail,
           CompletionKind kind, int priority,
           std::size_t caret = std::string::npos, std::size_t selection = 0,
           SourceRange replacement = {std::size_t(-1), std::size_t(-1)},
           std::string_view filterText = {}, std::string_view comment = {});

  bool opaqueAtCursor(const Token &t) const {
    if (t.kind != TokenKind::String && t.kind != TokenKind::BinaryLiteral && t.kind != TokenKind::Comment)
      return false;
    if (t.range.begin < cursor && cursor < t.range.end)
      return true;
    return t.kind == TokenKind::Comment && t.range.begin < cursor &&
           cursor == t.range.end && source.compare(t.range.begin, 2, "/*") != 0;
  }

  static bool wordAt(const std::vector<Token> &list,std::size_t i,std::string_view spelling) {
    return i<list.size() && list[i].kind==TokenKind::Word && fold(list[i].value)==spelling;
  }

  static bool isSymbol(const Token &token,std::string_view spelling) {
    return token.kind==TokenKind::Symbol && token.value==spelling;
  }
  std::optional<std::size_t> triggerKeyword(const std::vector<Token> &list,std::size_t start) const;
  std::size_t triggerTerminator(const std::vector<Token> &list,std::size_t at);
  bool plainPreludeRead(const std::vector<Token> &list, std::size_t begin, std::size_t end,
                        const Compilation *analyzed = nullptr);
  std::size_t sqlServerImplicitPrelude(const std::string &normalized, const std::vector<Token> &tokens,
                                      std::size_t first, LanguageOptions language);
  // A 64-character variable name, even with multibyte or doubled
  // characters, fits in this bounded prefix probe.
  static constexpr std::size_t maxVariablePrefix = 512;

  // The generic editor treats non-ASCII bytes and # as word characters.
  // In ClickHouse a pasted space, typographic quote or hash comment must
  // survive accepting a candidate, even during incomplete-token recovery.
  bool replacementWordByte(std::size_t pos) const;

  bool quotedUserVariableAt(std::size_t at) const {
    return mysql(dialect) && options.language.extension != SqlExtension::ClickHouse &&
           at + 1 < source.size() && source[at] == '@' &&
           (source[at + 1] == '`' || source[at + 1] == '\'' || source[at + 1] == '"');
  }

  // Only the analysis copy can recover an empty or unfinished variable.
  // Do not replace a previous line or statement when the user moves on.
  std::optional<SourceRange> unfinishedUserVariable(const Diagnostic &error, std::size_t base = 0) const {
    const auto at = base + error.range.begin, end = base + error.range.end;
    if (!quotedUserVariableAt(at) || cursor < at + 2 || cursor > end || cursor - at > maxVariablePrefix)
      return {};
    if (error.message == "invalid quoted MySQL user variable name" && end == at + 3)
      return SourceRange{at, end};
    if (error.message == "unterminated quoted token" &&
        std::string_view(source).substr(at, cursor - at).find_first_of(";\r\n") == std::string_view::npos)
      return SourceRange{at, cursor};
    return {};
  }

  bool recoverableIdentifier(std::size_t start, std::size_t end) const {
    return start < cursor && cursor <= end && cursor - start <= 64 * 1024 &&
           std::string_view(source).substr(start, cursor - start).find_first_of(";\r\n") == std::string_view::npos;
  }
  void scriptPrelude();
  void rememberTiDbHistory(const ModelStatement &statement);
  void tiDbHistoricalNames(TiDbRecoveryAction action);


  bool mysqlPreparedLiterals() const {
    return allowEmbeddedSql && mysql(dialect);
  }

  bool preparedSourcePrefix(const std::vector<Token> &list, std::size_t at) const {
    return at >= 3 && wordAt(list, at-3, "PREPARE") && ident(list[at-2]) &&
           wordAt(list, at-1, "FROM");
  }

  bool tiDbAdvisorSource(const std::vector<Token> &list, std::size_t offset) const {
    if (!allowEmbeddedSql || routineHeader ||
        featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) != FeatureStatus::Available)
      return false;
    const auto pos = std::lower_bound(list.begin(), list.end(), offset,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto index = std::size_t(pos - list.begin());
    return index >= 4 && (index == 4 || isSymbol(list[index - 5], ";")) &&
           wordAt(list, index - 4, "RECOMMEND") && wordAt(list, index - 3, "INDEX") &&
           wordAt(list, index - 2, "RUN") && wordAt(list, index - 1, "FOR");
  }

  bool trinoImmediateSource(const std::vector<Token> &list, const Token &literal) const {
    if (!allowEmbeddedSql || literal.kind != TokenKind::String || !dialectMatches(dialect, DialectCompletionTag::Trino) ||
        featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) != FeatureStatus::Available)
      return false;
    const auto position = std::lower_bound(list.begin(), list.end(), literal.range.begin,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    const auto index = std::size_t(position - list.begin());
    return index >= 2 && wordAt(list, index - 2, "EXECUTE") && wordAt(list, index - 1, "IMMEDIATE");
  }
  bool preparedSource(const std::vector<Token> &list, const Token &literal);
  bool routineDynamicPrefix(const std::vector<Token> &list, std::size_t at) const;
  enum class TsqlLiteralContext { None, Execute, SpExecuteSql };
  TsqlLiteralContext sqlServerDynamicPrefix(const std::vector<Token> &list, std::size_t at) const;
  void completeSqlServerDynamicSource(const std::vector<Token> &list, const Token &literal);

  bool quoteCollision(SourceRange contents, SourceRange replacement,
                      std::string_view insertion, std::string_view delimiter) const {
    if (delimiter.empty() || replacement.begin < contents.begin || replacement.end > contents.end)
      return false;
    const auto overlap = delimiter.size() - 1;
    const auto left = replacement.begin - std::min(overlap, replacement.begin - contents.begin);
    const auto right = replacement.end + std::min(overlap, contents.end - replacement.end);
    std::string edited = source.substr(left, replacement.begin - left);
    edited += insertion;
    edited.append(source, replacement.end, right - replacement.end);
    return edited.find(delimiter) != std::string::npos;
  }

  void completeRoutineDynamicSource(const std::vector<Token> &list, const Token &literal) {
    if (literal.kind != TokenKind::String || !routineDynamicPrefix(list, literal.range.begin)) return;
    RoutineCompletionSite site;
    site.offset = literal.range.begin;
    parseRoutineForCompletion(dialect, source + missingBodyDelimiter, options.language, &site);
    if (!site.dynamicSqlLiteral) return;
    completeSqlLiteral(literal);
  }
  void completeSqlLiteral(const Token &literal, NameCompletionProbe *embeddedScope = nullptr);
  bool duckDbNameListAt(const std::vector<Token> &significant, std::size_t offset) const;

  // A comma can also introduce a function argument or sort key. Only
  // commit a tentative star replacement when the marker itself is a
  // complete projection in the parsed query block, not a nested operand.
  bool projectionStart(std::size_t end) const {
    while (end >= 2 && isSymbol(before[end - 1], ".") && ident(before[end - 2])) end -= 2;
    if (!end) return false;
    if (isSymbol(before[end - 1], ",")) return true;
    if ((dialectMatches(dialect, DialectCompletionTag::SqlServer) || options.language.extension == SqlExtension::Dameng) &&
        (before[end - 1].kind == TokenKind::Number || isSymbol(before[end - 1], ")") ||
         wordAt(before, end - 1, "PERCENT") || wordAt(before, end - 1, "TIES"))) return true;
    if (wordAt(before, end - 1, "DISTINCT") || wordAt(before, end - 1, "ALL") ||
        (dialectMatches(dialect, DialectCompletionTag::Oracle) && wordAt(before, end - 1, "UNIQUE"))) --end;
    return end && wordAt(before, end - 1, "SELECT");
  }

  bool projectionEnd(const Token &token) const {
    return isSymbol(token, ",") || (token.kind == TokenKind::Word && fold(token.value) == "FROM");
  }
  bool projectionMarker();
  void recoverProjectionStar();

  // An unclosed quote hides the rest of the query from the lexer. Recover
  // only lookahead tokens; keep the original left context and byte offsets.
  // This matters for db /*...*/ .schema, calls with an existing argument
  // list, and a FROM already touching the caret.
  void recoverIdentifierLookahead();
  bool scan();

  std::size_t qualifierStart() const {
    // db..name has two qualifier components but only three tokens.
    const auto count = sqlServerSchemaGap() ? 3u : 2 * qualifier.size();
    return count <= before.size() ? before.size() - count : 0;
  }

  std::optional<std::size_t> openColumnList(bool allowQualified = false) const {
    if (parameterPrefix || (!allowQualified && !qualifier.empty()) || before.empty()) return {};
    auto i = qualifierStart();
    while (i >= 2 && before[i - 1].kind == TokenKind::Symbol &&
           before[i - 1].value == "," && ident(before[i - 2]))
      i -= 2;
    if (i && before[i - 1].kind == TokenKind::Symbol && before[i - 1].value == "(")
      return i - 1;
    return {};
  }

  bool joinColumnSlot() const {
    const auto open = openColumnList();
    return open && *open && before[*open - 1].kind == TokenKind::Word &&
           fold(before[*open - 1].value) == "USING";
  }

  bool unpivotNullOptions() const {
    return dialectMatches(dialect, DialectCompletionTag::Oracle) || (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.calciteExtensions);
  }

  bool unpivotOpenAt(std::size_t open) const {
    return open && isSymbol(before[open],"(") &&
        (wordAt(before,open-1,"UNPIVOT") || (unpivotNullOptions() && open>=3 &&
         wordAt(before,open-3,"UNPIVOT") &&
         (wordAt(before,open-2,"INCLUDE") || wordAt(before,open-2,"EXCLUDE")) &&
         wordAt(before,open-1,"NULLS")));
  }

  std::optional<std::size_t> unpivotNameList(std::size_t end) const {
    if (!end) return {};
    auto i=end-1;
    if (ident(before[i])) return i;
    if (!unpivotNullOptions() || !isSymbol(before[i],")")) return {};
    while (i>1 && ident(before[i-1])) {
      i-=2;
      if (isSymbol(before[i],"(")) return i;
      if (!isSymbol(before[i],",")) break;
    }
    return {};
  }

  bool unpivotHasFor(std::size_t forToken) const {
    const auto measures=unpivotNameList(forToken);
    return measures && *measures && unpivotOpenAt(*measures-1);
  }

  bool unpivotHasIn(std::size_t inToken) const {
    const auto labels=unpivotNameList(inToken);
    return labels && *labels && wordAt(before,*labels-1,"FOR") && unpivotHasFor(*labels-1);
  }

  std::size_t unpivotInputDepth() {
    if ((!unpivotNullOptions() && !isDialectFamily(dialect, DialectFamily::SqlServer)) || before.size()<6 ||
        parameterPrefix || !qualifier.empty() ||
        (!isSymbol(before.back(),"(") && !isSymbol(before.back(),","))) return 0;
    const auto open=openColumnList();
    if (!open || !*open) return 0;
    if (wordAt(before,*open-1,"IN") && unpivotHasIn(*open-1)) return 2;
    if (!unpivotNullOptions() || wordAt(before,*open-1,"AS")) return 0;
    const auto outer=openingParenthesis(*open);
    return outer && *outer && wordAt(before,*outer-1,"IN") && unpivotHasIn(*outer-1)?3:0;
  }
  PivotSite pivotCompletionSite();
  std::string pivotCompletionSuffix();

  bool sqlServerNamedWindowCompletion() const {
    return featureStatus(dialect, options.language, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
  }

  bool namedWindowCompletion() const {
    return dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::H2) ||
           dialectMatches(dialect, DialectCompletionTag::Firebird) || dialectMatches(dialect, DialectCompletionTag::Kylin) || (dialectMatches(dialect, DialectCompletionTag::Trino) && options.language.extension != SqlExtension::PrestoSql) ||
           mysql(dialect) || sqlServerNamedWindowCompletion();
  }
  bool namedWindowDefinition(std::size_t opening);

  std::optional<std::size_t> activeWindowOpening() {
    auto opening=openColumnList();
    while (opening && *opening) {
      if (wordAt(before,*opening-1,"OVER") || namedWindowDefinition(*opening)) return opening;
      opening=openingParenthesis(*opening);
    }
    return {};
  }

  // Locate the call before OVER, skipping only the legal navigation suffixes.
  std::optional<std::size_t> windowCallEnd(std::size_t over) const {
    if (!over || !wordAt(before, over, "OVER")) return {};
    auto end = over - 1;
    if (end >= 2 && wordAt(before, end, "NULLS") &&
        (wordAt(before, end - 1, "IGNORE") || wordAt(before, end - 1, "RESPECT")))
      end -= 2;
    if (end >= 2 && (wordAt(before, end, "FIRST") || wordAt(before, end, "LAST")) &&
        wordAt(before, end - 1, "FROM"))
      end -= 2;
    if (!isSymbol(before[end], ")")) return {};
    return end;
  }

  WindowReference windowReferenceAtCursor() {
    if (parameterPrefix || !qualifier.empty() || before.size()<2) return WindowReference::None;
    const auto end = before.size();
    if (windowCallEnd(end - 1)) return WindowReference::Direct;
    if (windowOpening && *windowOpening + 1 == end && *windowOpening &&
        (wordAt(before, *windowOpening - 1, "OVER") ||
         (sqlServerNamedWindowCompletion() && namedWindowDefinition(*windowOpening))))
      return WindowReference::Copy;
    return WindowReference::None;
  }
  std::string expressionSuffix();
  void findCaseFrames();

  std::vector<Token>::const_iterator nextCompletionToken() const {
    const auto start=std::lower_bound(tokens.begin(),tokens.end(),result.replacement.end,
        [](const Token &token,std::size_t at) { return token.range.begin<at; });
    return std::find_if(start,tokens.end(),[](const Token &token) { return token.kind!=TokenKind::Comment; });
  }

  void advanceCompletionToken(std::vector<Token>::const_iterator &it) const {
    if (it != tokens.end()) ++it;
    while (it != tokens.end() && it->kind == TokenKind::Comment) ++it;
  }

  bool completionSymbolFollows(char symbol) const {
    // Look past dialect-specific comments and newlines without extending the
    // replacement into the argument list or qualified name. An unterminated
    // identifier can leave trailing text outside the token stream.
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End)
      return next->kind == TokenKind::Symbol && next->value.size() == 1 && next->value.front() == symbol;
    const auto at = skipHorizontal(result.replacement.end);
    return at < source.size() && source[at] == symbol;
  }

  bool openingParenthesisFollows() const { return completionSymbolFollows('('); }

  const char *qualifierSuffix() const { return followingDot ? "" : "."; }

  std::optional<std::size_t> distinctOnOpening() const {
    if ((!dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !dialectMatches(dialect, DialectCompletionTag::H2)) ||
        options.language.extension != SqlExtension::None) return {};
    const auto opening = openColumnList(true);
    return opening && *opening >= 3 && wordAt(before, *opening - 1, "ON") &&
        wordAt(before, *opening - 2, "DISTINCT") && wordAt(before, *opening - 3, "SELECT")
        ? opening : std::optional<std::size_t>{};
  }

  std::string distinctOnRecoverySuffix() const {
    if (!distinctOnOpening()) return {};
    const auto next = nextCompletionToken();
    if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
      return ") *";
    if (wordAt(tokens, std::size_t(next - tokens.begin()), "FROM"))
      return ") *";
    return {};
  }
  std::string caseRecoverySuffix() const;
  bool postgresOpenSubscriptTarget();
  std::string_view sqlServerOutputSuffix();

  // Preserve both sources of a cross-schema join, even though their
  // implicit short names coincide. Never reinterpret an explicit alias.
  bool distinguishSources(VisibleRelation &previous, VisibleRelation &next) const;
  bool locateDorisStruct(std::size_t probe);
  void scopes();
  std::size_t rowFunctionArgumentClosings();

  const ModelExpression &oracleMacroActual(const ModelStatement &query, ExprId id) const {
    const auto &argument=query.expressions.at(id);
    return argument.kind==ExprKind::NamedArgument ? query.expressions.at(argument.operands.front()) : argument;
  }
  void findOracleMacroOperand(const ModelStatement &query, std::size_t at);
  bool oracleMacroOperandGrammar();
  void recoveredAstScope(const Compilation &compiled, std::size_t at);
  void cstScopeFallback(); void supplementCstScope(); bool classifyClauseFromCst();
  bool windowReferenceGrammar(); bool windowGrammar(); bool fetchGrammar();
  bool selectIntoGrammar();
  bool pgDiagnosticsGrammar();
  bool temporalGrammar();
  std::optional<std::size_t> openingParenthesis(std::size_t beforeEnd);

  std::optional<std::size_t> openColumnList() { return openingParenthesis(before.size()); }
  void excludeEarlierListColumns(std::size_t opening);
  bool conflictColumnGrammar();
  bool conflictAssignmentGrammar();
  bool openGaussDuplicateGrammar();
  bool conflictActionGrammar();
  bool postgresReturningGrammar();
  bool postgresIdentityOverrideGrammar();
  bool postgresCteTraversalGrammar();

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

  std::optional<std::size_t> hintListOpening(std::size_t end) {
    std::size_t depth = 0;
    while (end > 0) {
      if ((end & 63u) == 0) stop();
      --end;
      if (hintSymbol(end, ")")) ++depth;
      else if (hintSymbol(end, "(") && depth && --depth == 0) return end;
    }
    return {};
  }

  std::optional<std::size_t> mysqlIndexHintHeader(std::size_t end) const {
    if (end >= 2 && mysqlIndexHintWord(end - 1) && mysqlIndexHintMethod(end - 2)) return end - 2;
    if (end >= 4 && hintWord(end - 1, "JOIN") && hintWord(end - 2, "FOR") &&
        mysqlIndexHintWord(end - 3) && mysqlIndexHintMethod(end - 4)) return end - 4;
    if (end >= 5 && hintWord(end - 1, "BY") && mysqlIndexHintScoped(end - 2) && hintWord(end - 3, "FOR") &&
        mysqlIndexHintWord(end - 4) && mysqlIndexHintMethod(end - 5)) return end - 5;
    return {};
  }
  std::vector<std::string> hintedTableName(std::size_t end, StatementKind *site = nullptr);
  bool addTableIndexCompletions(const std::vector<std::string> &table,
                               const std::optional<std::size_t> &list,
                               const std::vector<std::string> &excluded = {});

  bool finishHintKeywords(std::vector<std::string> words) {
    if (quotedPrefix) return false;
    keywordChoices = std::move(words);
    expect = Expect::FixedKeywords;
    return true;
  }
  bool sqlServerTableHintGrammar();
  bool tableIndexHintGrammar();
  bool sqliteMaintenanceGrammar();
  bool mysqlPartitionGrammar();
  bool indexColumnGrammar();
  bool constraintColumnGrammar();

  bool sqlServerVariableAt(std::size_t at) const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && at < before.size() &&
           before[at].kind == TokenKind::Parameter && !before[at].value.empty() &&
           before[at].value.front() == '@';
  }
  bool generatedValueSlot(const std::vector<std::string> &target, const std::string &name,
                          std::optional<std::size_t> ordinal = {});


  // Only at the start of a top-level tuple element. Commas in calls,
  // subqueries and string literals must not advance the target column.
  bool mysqlValuesSlot(const std::vector<std::string> &target, std::size_t at);
  bool writeColumnGrammar();
  bool outputIntoGrammar();
  bool referenceColumnGrammar();
  std::shared_ptr<const TableDefinition> sqlServerWriteTable() const;
  // Keep ranking hints separate from resolution. Only physical key facts
  // reported by the bound definition are eligible, never guessed id names.
  std::set<std::string> completionPrimaryKey(const TableDefinition &table) {
    std::set<std::string> fields;
    if (table.primaryKeyKnown) {
      for (const auto &field : table.primaryKey) {
        stop();
        fields.insert(columnKey(field));
      }
    }
    return fields;
  }

  // Metadata is already in memory. For a typed prefix, filter names before
  // copying column details into the candidate buffer. Bound the scan separately
  // so a late column can be found without lifting the popup or storage limits.
  struct ColumnBudget {
    Completer &owner;
    const std::string wanted;
    std::size_t inspected = 0, matched = 0;
    DirectMatchBudget direct;
    DirectMatchBudget spelling{1, 1};
    bool truncated = false;

    explicit ColumnBudget(Completer &c) : owner(c), wanted(c.parameterPrefix ? "" : fold(c.prefix)),
        direct{c.options.maxItems, c.options.maxItems} {}

    bool visit() {
      if ((inspected++ & 127u) == 0) owner.stop();
      const auto &options = owner.options;
      if (inspected <= options.maxCatalogEntries ||
          (!wanted.empty() && inspected <= options.language.limits.inferredColumns)) return true;
      owner.result.truncated = truncated = true;
      return false;
    }

    bool accept(const std::string &name, bool includeAliases = false) {
      if (wanted.empty()) return true;
      if (includeAliases && matched < owner.options.maxCatalogEntries) {
        ++matched;
        return true;
      }
      // The catalog gives us one raw column, not an alias-qualified label.
      const auto score = nameMatch(name, wanted, true, false);
      if (!score) return false;
      if (++matched <= owner.options.maxCatalogEntries) return true;
      owner.result.truncated = truncated = true;
      if (direct.accept(score)) return true;
      return !owner.bindingPrefix.empty() && name.rfind(owner.bindingPrefix, 0) == 0 && spelling.accept(score);
    }
  };
  void targetColumns();
  bool alterTableGrammar();
  bool triggerRowGrammar();


  // Policy names in DDL are identifiers, but references in PROPERTIES
  // are literal payloads. Never reuse database-qualified index spellings.
  void dorisPolicyCandidates(InspectionKind kind, bool literal);
  bool dorisIndexPropertyGrammar();
  bool olapOutputKey();
  bool vendorTableGrammar();
  bool distributionGrammar();
  bool inspectionGrammar();
  bool loadableFunctionGrammar();
  bool mysqlViewHeaderGrammar();
  bool privilegeGrammar();
  bool objectGrammar();
  bool rowFunctionEndsAt(std::size_t end);
  bool rowOrdinalityGrammar();
  bool groupConcatGrammar();
  bool oracleListAggGrammar();

  bool sqlServerExactOrderedSetAt(std::size_t close) {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || close >= before.size() || !isSymbol(before[close], ")"))
      return false;
    const auto ordering = openingParenthesis(close);
    if (!ordering || *ordering < 3 || !wordAt(before, *ordering - 1, "GROUP") ||
        !wordAt(before, *ordering - 2, "WITHIN") || !isSymbol(before[*ordering - 3], ")"))
      return false;
    const auto arguments = openingParenthesis(*ordering - 3);
    return arguments && *arguments && before[*arguments - 1].kind == TokenKind::Word &&
        sqlServerExactPercentile(fold(before[*arguments - 1].value)) &&
        (*arguments < 2 || !isSymbol(before[*arguments - 2], "."));
  }
  bool orderedSetGrammar();
  bool unpivotHeaderGrammar();
  bool unpivotInputGrammar();
  bool pivotGrammar();

  std::optional<std::size_t> wildcardModifierStar(std::size_t modifier,
                                                   std::string_view other = {}) {
    if (modifier && isSymbol(before[modifier - 1], "*")) return modifier - 1;
    if (!modifier || other.empty() || !isSymbol(before[modifier - 1], ")")) return {};
    const auto opening = openingParenthesis(modifier - 1);
    if (opening && *opening >= 2 && wordAt(before, *opening - 1, other) &&
        isSymbol(before[*opening - 2], "*")) return *opening - 2;
    return {};
  }

  void locateDorisReplacement() {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || !qualifier.empty() ||
        before.empty() || !wordAt(before, before.size() - 1, "AS")) return;
    const auto open = openingParenthesis(before.size());
    if (!open || !*open || !wordAt(before, *open - 1, "REPLACE")) return;
    const auto star = wildcardModifierStar(*open - 1, "EXCEPT");
    if (!star) return;
    dorisReplacementOpening = open;
    dorisReplacementStar = star;
  }
  void locateWildcardExclusion();
  void dorisWildcardColumns(const std::vector<std::string> &starRelation);
  void locateDuckDbWildcard();
  std::string duckDbWildcardRecovery() const;
  bool duckDbColumnSelectorGrammar();
  bool duckDbWildcardGrammar();
  bool wildcardExclusionGrammar();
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
  void detectJsonOperatorSite();
  void jsonOperatorChoices();
  void resolveGenericRowCompletion();
  void dorisStructChoices();
  void clickHouseTupleChoices();
  bool clickHouseSettingsGrammar();
  bool predicateOperatorGrammar();
  bool selectContinuationGrammar(bool historicalAlias = false);
  bool dorisWildcardContinuation();
  AliasClause aliasClauseAtCursor();
  bool starRocksQualifyGrammar();
  bool caseGrammar();
  bool namedCallArgumentGrammar();
  bool executeModuleGrammar();
  bool anchoredDeclarationGrammar();
  bool mysqlHandlerGrammar();
  bool postgresJsonPredicateGrammar();
  bool postgresJsonGrammar();
  bool sqlServerReplacementHeader = false;
  bool sqlServerMethodGrammar();
  bool sqlServerTriggerGrammar();
  bool sqlServerFullTextGrammar();
  bool tiDbAdvisorGrammar();
  bool tiDbExplainGrammar();
  bool tiDbSnapshotGrammar();
  bool oracleFlashbackGrammar();
  bool oraclePaginationGrammar();
  bool mySqlJsonMembershipGrammar();
  bool mySqlFullTextGrammar();
  bool mySqlJsonValueGrammar();
  bool mySqlFileOutputGrammar();
  bool mySqlLoadGrammar();
  bool postgresNotificationGrammar();
  bool sqlServerSetGrammar();

  void postgresParameters(bool set, bool system = false) {
    for (const std::string parameter : {"search_path", "application_name", "client_encoding", "datestyle", "enable_seqscan",
         "idle_in_transaction_session_timeout", "jit", "lock_timeout", "standard_conforming_strings", "statement_timeout", "work_mem"})
      add(parameter, parameter + (set ? " TO " : ""), "PostgreSQL run-time parameter", CompletionKind::Keyword, 142);
    if (featureStatus(dialect, options.language, SqlFeature::PolarDbSkipPartitionConstraintValidation) == FeatureStatus::Available) {
      const std::string parameter(polarSkipPartitionValidationParameter);
      add(parameter, parameter + (set ? " TO " : ""), "PolarDB partition constraint validation", CompletionKind::Keyword, 142);
    }
    if (!system)
      add("TIME ZONE", set ? "TIME ZONE " : "TIME ZONE", "PostgreSQL session time zone", CompletionKind::Keyword, 142);
  }
  bool postgresRoleGrammar();
  void oracleDatabaseLinkChoices();
  bool db2OrderGrammar();
  void dorisTypeSuggestions(std::size_t depth);
  bool dorisShowFunctionGrammar();
  void dorisIndexCandidates();
  bool dorisPolicyGrammar();
  bool dorisIndexMaintenanceGrammar();
  bool olapRefreshGrammar(bool star);
  bool olapNamespaceGrammar();
  bool olapNamespaceCandidates(bool catalogOnly, bool qualified, bool allowCatalog = true);
  void grammar();
  void endRoutineBlockCompletion(RoutineEnd end, bool afterEnd);
  void ifStatementCompletion();

  bool sqlServerTriggerBody() const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && routineHeader && !routineSite.triggerRelation &&
           routine.ast.sqlServerTrigger && !routine.ast.sqlServerTrigger->relation.empty();
  }

  std::shared_ptr<const TableDefinition> definition(const VisibleRelation &relation) {
    // The bound model already owns an immutable definition. Do not copy
    // every column and comment just to search for a few candidate names.
    if (relation.table.definition) return relation.table.definition;
    // Recovery can leave a written FROM source without a bound model.
    // OUTPUT pseudo-symbols have their own DML target shape.
    if (sqlServerTriggerBody() && !relation.table.pseudo && !relation.table.query &&
        sqlServerTriggerRowsetName(relation.table.name))
      return routine.ast.sqlServerTrigger->subjectTable;
    auto fallback = lookupDefinition(relation);
    return fallback ? std::make_shared<const TableDefinition>(std::move(*fallback)) : nullptr;
  }
  std::optional<TableDefinition> lookupDefinition(const VisibleRelation &relation);
  struct JoinField {
    const ColumnDefinition *definition;
    std::size_t count;
    bool merged = false;
  };
  using JoinFields = std::map<std::string, JoinField>;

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

  // Reuse the same output shape for USING lists and unqualified references.
  // A name merged lower in the tree may become ambiguous again higher up.
  std::optional<JoinFields> joinFields(const ModelStatement &query, RelationId id,
                                       std::size_t &inspected, std::size_t depth = 0);
  void mergedJoinColumns(const std::set<std::string> &locals);
  void joinColumns();
  void clickHouseInterpolationColumns();

  // Enumerators apply visibility and syntax rules before matches(), so
  // hidden, closed or ineligible names cannot consume the direct-match pass.
  template<class Enumerate>
  auto rankedNames(CompletionKind completion, Enumerate enumerate) {
    auto wanted = fold(prefix);
    if (parameterPrefix && !wanted.empty() && wanted.front() == '@') wanted.erase(0, 1);
    const bool fuzzy = fuzzyIdentifier(completion) && !parameterPrefix;
    const auto collect = [&](std::size_t count, DirectMatchBudget *direct) {
      return enumerate(count, [&](std::string_view candidate) {
        stop();
        if (wanted.empty()) return true;
        if (parameterPrefix && dialectMatches(dialect, DialectCompletionTag::SqlServer) && !candidate.empty() && candidate.front() == '@')
          candidate.remove_prefix(1);
        const auto score = nameMatch(candidate, wanted, fuzzy && !direct);
        return direct ? direct->accept(score) : score.has_value();
      });
    };
    auto hits = collect(options.maxCatalogEntries + 1, nullptr);
    if (hits.size() <= options.maxCatalogEntries) return hits;
    result.truncated = true;
    hits.resize(options.maxCatalogEntries);
    if (wanted.empty()) return hits;
    // Keep room for a late exact match even after exhausting the prefix budget.
    // add() deduplicates the overlap using the final insertion and object detail.
    DirectMatchBudget budget{options.maxItems, options.maxItems};
    auto direct = collect(2 * options.maxItems, &budget);
    hits.insert(hits.end(), std::make_move_iterator(direct.begin()), std::make_move_iterator(direct.end()));
    return hits;
  }
  std::vector<std::string> rankedTableObjects(const std::vector<std::string> &table,
      CatalogObjectKind kind, const TableObjectNameFilter &eligible = {});
  void sqlServerStatisticsNames(const std::vector<std::string> &table) {
    for (const auto &statistic : rankedTableObjects(table, CatalogObjectKind::Statistic)) {
      stop();
      add(statistic, spelling(statistic, quotedPrefix), table.back() + " · statistics",
          CompletionKind::Statistic, 149);
    }
  }
  bool groupingAlias(ExprId root, bool groupKey,
                     const std::set<std::string> &partialSources);
  void exasolLocalAliases();
  void outputAliases();

  std::optional<ProceduralSymbolId> mySqlTransitionQualifier() const {
    if (!routine.ast.mySqlTrigger || qualifier.size() != 1) return {};
    const auto row = fold(qualifier.front());
    if (row == "NEW") return routine.ast.mySqlTrigger->newRow;
    if (row == "OLD") return routine.ast.mySqlTrigger->oldRow;
    return {};
  }
  bool matchesTablePath(const ModelTable &table, const std::string &alias,
                        const std::vector<std::string> &parts, std::size_t count) const;
  void columns();

  std::string relationPrefix(const VisibleRelation &relation, bool quoted = false) const {
    if (relation.owner.empty()) return {};
    if (relation.catalogOwner.empty()) return spelling(relation.owner, quoted) + ".";
    return spelling(relation.catalogOwner, quoted) + "." + spelling(relation.owner) + ".";
  }
  void relationAliases(const VisibleRelation *preferred, bool fullTextColumn);
  // The call already exists to the right of the caret. Only replace the
  // namespace, never the separator, member or argument list.
  struct CallQualifier {
    bool procedure;
    std::optional<std::string> middle; // Oracle package or SQL Server schema (possibly omitted).
    std::string member;
  };
  std::optional<CallQualifier> callQualifier() const;
  void callQualifiers(const CallQualifier &site);
  void routineOwners(const NameResolutionContext &lookup, const CallQualifier &site, bool procedure);

  // Completing the first part of "s|.id" must not insert "s.id.id".
  // Keep the normal expression path when the prefix matches no visible source.
  bool completeExpressionQualifier();

  ProceduralScopeId visibleRoutineScope() const {
    if (routine.ast.scopes.size() < 2)
      return 0;
    ProceduralScopeId scope = 0;
    for (const auto &s : routine.ast.scopes)
      if (s.id && s.origin.begin <= cursor &&
          (s.origin.end <= s.origin.begin || s.origin.end >= cursor))
        if (!scope || s.origin.begin >= routine.ast.scopes[scope].origin.begin)
          scope = s.id;
    return scope;
  }
  void oracleLocalTypeNames();
  void cursorNames(bool includeOracleVariables = false, bool includeImplicitFirebird = false,
                   bool requireStrongOracle = false, bool includeNamed = true);
  void routineRecordFields(ProceduralScopeId scope);
  bool mySqlSessionVariableSite() const;
  const std::vector<MySqlSetTarget> *mySqlSetAtCursor();
  void mySqlSessionVariables();
  std::string sqlServerVariableSpelling(SourceRange origin, const std::string &canonicalName) const;
  void variables(bool cursorOnly = false);

  bool sqlServerSchemaGap() const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && qualifier.size() == 2 && qualifier.back().empty();
  }

  bool includeSchemaGap(SourceRange &replacement) const {
    // Replacing the second dot is safe only if the identifier touches it.
    if (before.empty() || !isSymbol(before.back(), ".") || before.back().range.end != replacement.begin)
      return false;
    replacement.begin = before.back().range.begin;
    return true;
  }

  bool mysqlDatabaseQualifier() const {
    return mysql(dialect) && !names.separateMySqlSchema;
  }
  bool skipOracleMemberScan() const {
    return options.automatic && dialectMatches(dialect, DialectCompletionTag::Oracle) && expect == Expect::Expression &&
           qualifier.size() == 1 && catalog && !catalog->mayListOracleMembers(qualifier.front());
  }

  // Keep explicitly requested lists and owner-qualified lookups exhaustive.
  // Only narrow the automatic row-source popup when we know the active owner.
  bool automaticOracleSource() const {
    if (!dialectMatches(dialect, DialectCompletionTag::Oracle) || options.language.extension != SqlExtension::None ||
        !options.automatic || expect != Expect::Relation || !qualifier.empty() ||
        names.schema.empty() || privilegeRelation) return false;
    if (nameSite.kind == NameCompletionKind::RowSource) return true;
    if (nameSite.kind != NameCompletionKind::None || before.empty()) return false;
    const auto last = before.size() - 1;
    return wordAt(before, last, "FROM") || wordAt(before, last, "JOIN") || isSymbol(before.back(), ",");
  }
  bool catalogQualifierMatches(const std::string &database,const std::string &schema) const;
  NameResolutionContext qualifiedCatalogContext() const;

  bool qualifiesCatalogName(const std::string &schema) const {
    return qualifier.empty() && !schema.empty() && !mysqlDatabaseQualifier() &&
        (key(schema) != key(names.schema) || nameSite.sqlServerSchemaBoundModule ||
         (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !quotedPrefix && prefix.find('.') != std::string::npos));
  }

  std::string catalogLabel(const std::string &schema,const std::string &name) const {
    return qualifiesCatalogName(schema)?schema+"."+name:name;
  }

  bool tempDbTable(const std::string &database, const std::string &table, ObjectKind kind) const {
    return dialectMatches(dialect, DialectCompletionTag::SqlServer) && kind == ObjectKind::Table &&
           !table.empty() && table.front() == '#' && key(database) == "TEMPDB";
  }

  bool physicalTempName(const std::string &database, const std::string &table, ObjectKind kind) const {
    // sys.objects includes a private suffix for each session. Local names
    // cannot exceed 116 characters. Never infer ownership or strip padding:
    // two sessions may use the same name, including trailing underscores.
    if (table.size() <= 116 || !tempDbTable(database, table, kind) || table[1] == '#') return false;
    return std::count_if(table.begin(), table.end(), [](unsigned char c) {
      return (c & 0xc0) != 0x80;
    }) > 116;
  }
  std::vector<TableDefinition> matchingRelations(std::optional<ObjectKind> required,
                                                std::set<std::string> &schemas);
  std::vector<std::string> namespaceNames(const NameResolutionContext &lookup, CatalogObjectKind kind,
                                          std::string_view alreadyOffered = {});

  // An existing separator makes this the owner of a relation, not the
  // relation itself. Offering a complete schema.table here would duplicate
  // the table to the right of the cursor. Never consume that suffix.
  bool relationQualifierSite() const {
    if (!followingDot || parameterPrefix || nameSite.informixRemoteRelation) return false;
    if (expect != Expect::Relation && !(dialectMatches(dialect, DialectCompletionTag::SqlServer) && expect == Expect::ExecuteModule) &&
        !(expect == Expect::CatalogObject && (objectKind == CatalogObjectKind::Table ||
          objectKind == CatalogObjectKind::View || objectKind == CatalogObjectKind::MaterializedView)))
      return false;
    return qualifier.empty() || (qualifier.size() == 1 &&
        (dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Trino)));
  }
  void relationQualifiers();
  void projectionAliasSites();
  void relations();
  void catalogPrefixes();
  void sqlServerFunctionPrefixes();

  void trinoCatalogPrefixes() {
    if (!catalog) return;
    auto lookup = names;
    lookup.database.clear();
    for (const auto &name : namespaceNames(lookup, CatalogObjectKind::Database))
      add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Trino catalog", CompletionKind::Database, 65);
  }
  using ObjectLabel = std::function<std::optional<std::string>(
      const std::string &database, const std::string &schema, const std::string &name, const std::string &parent)>;
  std::vector<CatalogObjectDefinition> rankedObjects(const NameResolutionContext &, CatalogObjectKind,
                                                    CompletionKind, const ObjectLabel & = {});
  void objects(CatalogObjectKind kind, std::optional<bool> tableValued = {},
               const std::set<std::string> *oracleSourceNames = nullptr);
  void oracleSequenceValues();
  enum class Invocation { Expression, Procedure, RowSource, ExecuteScalar, TriggerFunction, EventTriggerFunction };
  bool oracleCollectionMembers(Invocation site);
  bool db2OlapSite();
  void functions(Invocation site = Invocation::Expression);
  CompletionSiteKind currentSiteKind() const noexcept;
  bool runProviderStage(CompletionStage stage, std::set<std::string> *shadowed = nullptr);
  struct ExpectedComparisonType {
    ValueType category = ValueType::Unknown;
    TypeFamily family = TypeFamily::Unknown;
    bool isJson = false;
  };
  std::optional<ExpectedComparisonType> resolvePrecedingColumnType(std::size_t endIdx);
  std::optional<ExpectedComparisonType> expectedComparisonType();
  std::optional<CompletionCstContext> cstContext_;
  const CompletionCstContext &ensureCstContext();
  void grammarKeyword(const std::string &word, const char *detail, int priority);
  void keywords();

  bool cockroachTransactionTimestampSite() const {
    return options.language.extension == SqlExtension::CockroachDb &&
        (wordAt(before, 0, "BEGIN") || wordAt(before, 0, "START") ||
         (wordAt(before, 0, "SET") && wordAt(before, 1, "TRANSACTION")));
  }
  void projectionSnippet();
  void groupingSnippet();
  void postgresDistanceSnippet();
  void snippets(); void suggestStatementTerminator();


public:
  Completer(Dialect d, std::string text, std::size_t at,
            const CatalogSnapshot *c, NameResolutionContext context,
            CompletionOptions o, bool allowEmbedded = true, bool recover = true)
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
  CompletionResult run();
};

} // namespace quesail::sql::compiler::completion_detail
