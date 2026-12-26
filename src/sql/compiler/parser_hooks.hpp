#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {

class Parser;

// RAII backtracking guard that snapshots Parser::cursor_ and any attached
// ParserCstEventRecorder state. Rolls back automatically on scope exit unless
// commit() is called, preventing stale speculative spans in the CST stream.
class ParserCheckpoint {
public:
  explicit ParserCheckpoint(Parser &parser) noexcept;
  ParserCheckpoint(const ParserCheckpoint &) = delete;
  ParserCheckpoint &operator=(const ParserCheckpoint &) = delete;
  ParserCheckpoint(ParserCheckpoint &&other) noexcept;
  ParserCheckpoint &operator=(ParserCheckpoint &&) = delete;
  ~ParserCheckpoint() noexcept;

  void restore() noexcept;
  void commit() noexcept { active_ = false; }
  std::size_t savedCursor() const noexcept { return cursor_; }

private:
  Parser *parser_ = nullptr;
  std::size_t cursor_ = 0;
  std::size_t cstSpanCount_ = 0;
  std::size_t cstMissingCount_ = 0;
  std::size_t cstCompletedCount_ = 0;
  bool active_ = false;
};

struct DialectCapabilities {
  bool nullOrdering = false;
  bool fullJoin = true;
  bool tableAliasWithAS = true;
  bool allowsGlobalTemporaryTables = false;
  bool supportsGeneratedIdentity = false;
};

struct ParserStmtHooks {
  void (*beforeStatementParsed)(Parser &) = nullptr;
  void (*afterStatementParsed)(Parser &, const Statement &) = nullptr;
  void (*finishDialectStatement)(Parser &, Statement &) = nullptr;
  Statement (*inspectionStatement)(Parser &) = nullptr;
  bool (*dialectExplainAhead)(const Parser &) = nullptr;
  Statement (*dialectExplain)(Parser &) = nullptr;
  bool (*dialectPreparedAhead)(const Parser &) = nullptr;
  Statement (*dialectPrepared)(Parser &) = nullptr;
  Statement (*pragmaStatement)(Parser &) = nullptr;
  Statement (*vacuumStatement)(Parser &) = nullptr;
  Statement (*postgresMaintenanceStatement)(Parser &) = nullptr;
  Statement (*postgresPublicationStatement)(Parser &) = nullptr;
  Statement (*postgresSubscriptionStatement)(Parser &) = nullptr;
  Statement (*copyStatement)(Parser &) = nullptr;
  Statement (*triggerStatement)(Parser &) = nullptr;
  Statement (*packageStatement)(Parser &) = nullptr;
  bool (*sessionStatementAhead)(const Parser &) = nullptr;
  Statement (*sessionStatement)(Parser &) = nullptr;
  bool (*privilegeStatementAhead)(const Parser &) = nullptr;
  Statement (*privilegeStatement)(Parser &) = nullptr;
  bool (*callAhead)(const Parser &) = nullptr;
  Statement (*callStatement)(Parser &) = nullptr;
  Statement (*update)(Parser &) = nullptr;
  void (*beforeWriteReturning)(Parser &, Statement &) = nullptr;
  void (*writeStatementTail)(Parser &, Statement &) = nullptr;
  bool (*setTransactionCharacteristicsAhead)(const Parser &) = nullptr;
  bool (*dialectTransactionCharacteristic)(Parser &, TransactionSyntax &) = nullptr;
  void (*noteTransactionOptions)(Parser &, const TransactionSyntax &) = nullptr;
  Statement (*refreshMaterializedView)(Parser &) = nullptr;
  void (*dmlTop)(Parser &, Statement &) = nullptr;
  void (*dialectInsertSourcePrefix)(Parser &, Statement &) = nullptr;
  bool (*dialectInsertValues)(Parser &, Statement &) = nullptr;
  std::optional<NativeUpsertMode> (*nativeUpsertMode)(const Parser &) = nullptr;
  void (*nativeUpsertTail)(Parser &, Statement &) = nullptr;
};

struct ParserQueryHooks {
  bool (*specializedSelect)(Parser &, SelectStatement &) = nullptr;
  void (*selectBeforeQuantifier)(Parser &, SelectStatement &) = nullptr;
  void (*selectAfterProjections)(Parser &, SelectStatement &, bool) = nullptr;
  bool (*customWildcardProjection)(Parser &, ModelProjection &, std::size_t) = nullptr;
  bool (*historicalReadAhead)(const Parser &) = nullptr;
  void (*historicalReadClause)(Parser &, SelectStatement &) = nullptr;
  void (*afterSelectFrom)(Parser &, SelectStatement &) = nullptr;
  bool (*dialectGroupingClause)(Parser &, SelectStatement &) = nullptr;
  void (*beforeSelectHaving)(Parser &, SelectStatement &) = nullptr;
  void (*fromPrimarySuffix)(Parser &, ModelTable &) = nullptr;
  std::optional<JoinKind> (*dialectJoinOperator)(Parser &, Relation &) = nullptr;
  void (*beforeJoinCondition)(Parser &, Relation &) = nullptr;
  bool (*dialectJoinCondition)(Parser &, Relation &) = nullptr;
  void (*hierarchyClause)(Parser &, SelectStatement &) = nullptr;
  void (*rowPreferenceClause)(Parser &, Statement &) = nullptr;
  void (*selectAfterBody)(Parser &, SelectStatement &) = nullptr;
  void (*beforeSelectOrder)(Parser &, SelectStatement &) = nullptr;
  void (*lockingRead)(Parser &, SelectStatement &) = nullptr;
  void (*queryOutputTail)(Parser &, Statement &) = nullptr;
  void (*namedTableReference)(Parser &, ModelTable &, bool, NameCompletionKind) = nullptr;
  void (*tableRevision)(Parser &, ModelTable &, bool) = nullptr;
  void (*tableRevisionAfterAlias)(Parser &, ModelTable &, bool) = nullptr;
  bool (*dialectRowSourceAhead)(const Parser &) = nullptr;
  ModelTable (*dialectRowSource)(Parser &) = nullptr;
  std::optional<ModelTable> (*dialectLateralJoin)(Parser &) = nullptr;
  void (*implicitRowSource)(Parser &, ModelTable &, const std::unordered_set<std::string> &) = nullptr;
  ExprId (*limitValue)(Parser &) = nullptr;
  std::string_view (*requiredFromMessage)(const Parser &) = nullptr;
};

struct ParserExprHooks {
  bool (*functionNameToken)(const Parser &) = nullptr;
  bool (*typeNameToken)(const Parser &) = nullptr;
  bool (*contextualIdentifier)(const Parser &, std::string_view) = nullptr;
  bool (*bareProjectionAliasToken)(const Parser &) = nullptr;
  int (*precedence)(const Parser &, std::string_view) = nullptr;
  ExprId (*dialectPredicate)(Parser &, ExprId, int) = nullptr;
  bool (*scalarWithAhead)(const Parser &) = nullptr;
};

struct ParserDdlHooks {
  void (*createVirtualTable)(Parser &, ModelDdl &) = nullptr;
  bool (*allowsCreateOrReplace)(const Parser &, ObjectKind) = nullptr;
  bool (*customInlineIndexAhead)(const Parser &, std::size_t) = nullptr;
  BasicTableIndex<std::string> (*customInlineIndex)(Parser &, const ModelDdl &) = nullptr;
  void (*customIndexTail)(Parser &, ModelDdl &) = nullptr;
  bool (*customConstraintColumns)(Parser &, BasicConstraint<std::string, std::vector<std::string>> &) = nullptr;
  void (*customConstraintTail)(Parser &, BasicConstraint<std::string, std::vector<std::string>> &) = nullptr;
  bool (*takeGlobalIndexPrefix)(Parser &, ModelDdl &) = nullptr;
  void (*columnTypeOptions)(Parser &, BasicColumnSpec<std::string, std::vector<std::string>> &) = nullptr;
  bool (*customColumnGeneration)(Parser &, BasicColumnSpec<std::string, std::vector<std::string>> &) = nullptr;
  bool (*customColumnType)(Parser &, BasicColumnSpec<std::string, std::vector<std::string>> &) = nullptr;
  bool (*customGeneratedAs)(Parser &, BasicColumnSpec<std::string, std::vector<std::string>> &, IdentityKind) = nullptr;
  bool (*customIdentityOptions)(Parser &, BasicColumnSpec<std::string, std::vector<std::string>> &) = nullptr;
  void (*createTableQueryTail)(Parser &, ModelDdl &) = nullptr;
  void (*materializedViewQueryTail)(Parser &, ModelDdl &) = nullptr;
  void (*layoutKeyColumns)(Parser &, const ModelDdl &, std::vector<std::string> &) = nullptr;
  void (*validateColumnType)(Parser &, const BasicTypeSpec<std::vector<std::string>> &) = nullptr;
  void (*dialectTableHints)(Parser &) = nullptr;
  IndexElement (*mysqlIndexKey)(Parser &, const ModelDdl &, bool, bool, bool) = nullptr;
  bool (*createDialectNamespace)(Parser &, ModelDdl &) = nullptr;
  void (*alterDialectPrefix)(Parser &, ModelDdl &) = nullptr;
  bool (*alterDialectTableAction)(Parser &, const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &) = nullptr;
  bool (*alterDialectTableOption)(Parser &, ModelDdl &) = nullptr;
  bool (*alterColumnTypeOption)(Parser &, BasicAlterAction<std::string, std::vector<std::string>> &) = nullptr;
  void (*materializedViewOptions)(Parser &, ModelDdl &) = nullptr;
  void (*commentDialectTarget)(Parser &, ModelDdl &) = nullptr;
  bool (*dropDialectDdl)(Parser &, ModelDdl &) = nullptr;
  void (*sequenceOptions)(Parser &, ModelDdl &, bool) = nullptr;
};

struct ParserTypeHooks {
  void (*typePrefix)(Parser &, BasicTypeSpec<std::vector<std::string>> &) = nullptr;
  bool (*allowsNumericTypeModifier)(const Parser &, const BasicTypeSpec<std::vector<std::string>> &, std::string_view) = nullptr;
};

struct ParserHooks {
  ParserStmtHooks stmt;
  ParserQueryHooks query;
  ParserExprHooks expr;
  ParserDdlHooks ddl;
  ParserTypeHooks type;
};

struct LookaheadMemoCache {
  enum class ProbeKind : std::uint8_t { QueryAhead = 0, DerivedTableAhead = 1, TypeSpecAhead = 2 };
  struct Entry { bool hit = false; std::size_t endToken = 0; };
  static constexpr std::size_t kMaxEntries = 4096;
  std::unordered_map<std::uint64_t, Entry> entries;
  std::size_t hits = 0;
  static constexpr std::uint64_t makeKey(std::size_t tokenIndex, ProbeKind kind) noexcept {
    return (static_cast<std::uint64_t>(tokenIndex) << 4) | static_cast<std::uint64_t>(kind);
  }
  void clear() { entries.clear(); }
};

namespace detail {
std::size_t dorisCollectionPathLimit();
bool isClickHouseArrayFunction(std::string_view name);
bool isMySqlCanonicalUserVariable(std::string_view name);
bool hasOracleCollectionMethod(std::string_view name);
bool isOracleNullFunction(DialectProfile profile, std::string_view name);
bool isPostgresReservedOrTypeFunctionKeyword(std::string_view upper);
bool isPostgresSimilarMatchOperator(std::string_view op);
bool isSqlServerQuoteChangingSet(const std::vector<Token> &tokens, std::size_t index, Compilation &context);
std::optional<bool> sqlServerQuotedIdentifierChange(const SqlServerSet &syntax);
bool isSqlServerBatchExclusiveDdl(StatementKind kind, ObjectKind object);
std::optional<std::string> parseTrinoBinaryLiteralDigits(std::string_view payload, bool unicodeWhitespace);
} // namespace detail

} // namespace quesail::sql::compiler
